/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* BD-407: one pipe or two for one plane on DCN 2.0.1. Host only, no MMIO.
 *
 * The test includes the adapter as one unit (as dml201_mpo_test.c does). So it calls AMD's DML with the pipe
 * input of the adapter (pipeInput) and with the pool of amdgpu: dcn201_resource.c sets max_num_dpp to the pipe
 * count 4 and max_num_otg to 2. The adapter itself gives DML one DPP for each plane.
 *
 * 1. The control. On unit A amdgpu had one plane on two pipes at 1920x1200 at 60 Hz, for an XRGB8888 and for
 *    an XBGR16161616F framebuffer (fact M955, evidence/linux/2026-11-01-L1031-visit). The steps of its validate
 *    path, with the pipe input of the adapter, give the values of that visit for the two formats. The unsplit
 *    plan of the driver does not give them, so the control can fail.
 * 2. The policy. For each timing, the mode-support pass of AMD supports one DPP at the voltage level at which
 *    it supports two. It selects two because nothing sets WhenToDoMPCCombine, and the zero value of that input
 *    is dm_mpc_always_when_possible (display_mode_vba_20.c, the selection of MaximumMPCCombine).
 *
 * A plan here is a computed result of the AMD code. It is no hardware admission. */
#include "../bc250_dml201.c"
#include <stdio.h>
#include <stdlib.h>

static unsigned checks, failures;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; \
    printf("FAIL line %u: %s\n", __LINE__, #x); } } while (0)

/* The DCHUB reference of unit A under amdgpu. Two register values of the DTN logs give it: refcyc_per_htotal
 * 0x2A353 is 256 * 2080 * reference / 154000, and ref_freq_to_pix_freq 0x298EF is 2^19 * reference / 154000.
 * The global sync values do not depend on the reference. The DLG and TTU values do. */
#define REFERENCE_KHZ 50000u
/* dcn20_populate_dml_pipes_from_context gives each RGB pipe a cursor of this width. */
#define CURSOR_WIDTH 256u

typedef struct TIMING {
    const char *Name;
    unsigned Clock, HActive, HBlank, HFront, HSync, VActive, VBlank, VFront, VSync, Dp;
    /* The plan of the driver (one pipe) and the two-pipe plan, 32-bit then 64-bit where the two differ. */
    unsigned Level, VStartupOne32, VStartupOne64, PStateOne, VStartupTwo, PStateTwo;
} TIMING;

static BC250_DML201_INPUT inputOf(const TIMING *t, unsigned format)
{
    BC250_DML201_INPUT i;
    memset(&i, 0, sizeof(i));
    i.HActive = t->HActive; i.HTotal = t->HActive + t->HBlank; i.HFrontPorch = t->HFront; i.HSyncWidth = t->HSync;
    i.VActive = t->VActive; i.VTotal = t->VActive + t->VBlank; i.VFrontPorch = t->VFront; i.VSyncWidth = t->VSync;
    i.PixelClockKhz = t->Clock;
    /* A row is a whole number of 256-byte blocks (bc250_scanout_primary_pitch). */
    i.PitchPixels = format == BC250_DML201_SOURCE_RGB64 ? ((t->HActive * 8u + 255u) & ~255u) / 8u
                                                        : ((t->HActive * 4u + 255u) & ~255u) / 4u;
    i.Output = t->Dp ? BC250_DML201_DP : BC250_DML201_HDMI; i.DpLanes = 4;
    i.CursorWidth = CURSOR_WIDTH; i.AudioSampleRateKhz = 192;
    i.DchubRefClockKhz = REFERENCE_KHZ; i.DentistVcoKhz = 3000000; i.SourceFormat = format;
    return i;
}

/* The library as planPipes prepares it, with the DPP and OTG counts of the caller. */
static void poolInit(BC250_DML201_WORKSPACE *w, const BC250_DML201_INPUT *in, unsigned dpps, unsigned otgs)
{
    struct display_mode_lib *lib = &w->Lib;
    memset(w, 0, sizeof(*w));
    lib->logger = &w->Logger; lib->ip = dcn201_ip; lib->soc = dcn201_soc;
    lib->project = DML_PROJECT_DCN201;
    lib->ip.max_num_dpp = dpps; lib->ip.max_num_otg = otgs;
    lib->soc.dispclk_dppclk_vco_speed_mhz = in->DentistVcoKhz / 1000.0;
    lib->funcs.validate = dml20_ModeSupportAndSystemConfigurationFull;
    lib->funcs.recalculate = dml20_recalculate;
    lib->funcs.rq_dlg_get_dlg_reg = dml20_rq_dlg_get_dlg_reg;
    lib->funcs.rq_dlg_get_rq_reg = dml20_rq_dlg_get_rq_reg;
    pipeInput(in, &w->Pipe[0]);
}

typedef struct SUPPORT {
    unsigned Level, Comb;
    int Supported[2];     /* ModeSupport[Level][0] (no MPC combine) and [1] (MPC combine) */
    unsigned Dpps[2];     /* NoOfDPP[Level][0][0] and [1][0] */
    unsigned AvoidLevel;  /* the lowest level with support and one DPP: the search of the avoid-split loop */
    double Swath, MaxSwath, DetTerm, DetRaw, LineBufferTerm, DispClk[2], DppClk[2], MaxDisp, MaxDpp;
} SUPPORT;

/* dcn20_fast_validate_bw up to the split decision: the mode-support pass over one unsplit pipe. */
static int support(BC250_DML201_WORKSPACE *w, SUPPORT *s)
{
    struct display_mode_lib *lib = &w->Lib;
    unsigned i;
    memset(s, 0, sizeof(*s));
    s->Level = dml_get_voltage_level(lib, w->Pipe, 1); s->Comb = lib->vba.maxMpcComb;
    s->AvoidLevel = lib->soc.num_states;
    if (s->Level >= lib->soc.num_states || s->Comb > 1) return 0;
    s->Swath = lib->vba.SwathWidthYSingleDPP[0]; s->MaxSwath = lib->vba.MaximumSwathWidth[0];
    /* One plane, so the two terms of the last plane are those of plane 0. */
    s->DetTerm = lib->vba.MaximumSwathWidthInDETBuffer; s->LineBufferTerm = lib->vba.MaximumSwathWidthInLineBuffer;
    s->DetRaw = lib->vba.DETBufferSizeInKByte[0] * 1024.0 / 2.0 /
        (lib->vba.BytePerPixelInDETY[0] * lib->vba.MinSwathHeightY[0]);
    for (i = 0; i < 2; ++i) {
        s->Supported[i] = lib->vba.ModeSupport[s->Level][i];
        s->Dpps[i] = (unsigned)lib->vba.NoOfDPP[s->Level][i][0];
        s->DispClk[i] = lib->vba.RequiredDISPCLK[s->Level][i];
        s->DppClk[i] = lib->vba.RequiredDPPCLK[s->Level][i][0];
    }
    s->MaxDisp = lib->vba.MaxDispclk[s->Level]; s->MaxDpp = lib->vba.MaxDppclk[s->Level];
    for (i = s->Level; i < lib->soc.num_states; ++i)
        if (lib->vba.NoOfDPP[i][0][0] == 1 && lib->vba.ModeSupport[i][0]) { s->AvoidLevel = i; break; }
    return 1;
}

/* dcn20_split_stream_for_mpc with resource_build_scaling_params for a plane with no scaling: two pipes of one
 * plane, each with one half of the viewport and of the recout, in one split group. */
static void split(BC250_DML201_WORKSPACE *w, const BC250_DML201_INPUT *in)
{
    display_e2e_pipe_params_st *p = w->Pipe;
    unsigned n;
    pipeInput(in, &p[1]);
    for (n = 0; n < 2; ++n) {
        p[n].pipe.src.viewport_width = in->HActive / 2u;
        p[n].pipe.src.viewport_x_y = n * (in->HActive / 2u);
        p[n].pipe.dest.recout_width = in->HActive / 2u;
        p[n].pipe.dest.full_recout_width = in->HActive;
        p[n].pipe.src.is_hsplit = 1;
        p[n].pipe.src.hsplit_grp = 0;
    }
}

typedef struct TWO {
    unsigned PState, Assertions;
    unsigned Urgent[4], DramChange[4], MemoryTrip[4];   /* sets A to D, in cycles of the reference */
    unsigned VStartup[2], VReady[2], VUpdateOffset[2], VUpdateWidth[2];
    display_rq_regs_st Rq[2]; display_dlg_regs_st Dlg[2]; display_ttu_regs_st Ttu[2];
    unsigned DispKhz, DppKhz, DcfKhz, DeepSleepKhz, FabricKhz, SocKhz;
} TWO;

/* hubbub1 writes a watermark as cycles of the reference: nanoseconds * MHz / 1000, in integers. */
static unsigned cycles(double ns) { return (unsigned)ns * (REFERENCE_KHZ / 1000u) / 1000u; }

/* dcn20_calculate_wm and dcn20_calculate_dlg_params over the two pipes of the plane. */
static void twoPipes(BC250_DML201_WORKSPACE *w, const SUPPORT *s, TWO *r)
{
    struct display_mode_lib *lib = &w->Lib;
    display_e2e_pipe_params_st *p = w->Pipe;
    unsigned k, n;
    memset(r, 0, sizeof(*r));
    for (n = 0; n < 2; ++n) {
        p[n].clks_cfg.dispclk_mhz = lib->vba.RequiredDISPCLK[s->Level][s->Comb];
        p[n].clks_cfg.dppclk_mhz = lib->vba.RequiredDPPCLK[s->Level][s->Comb][0];
    }
    r->DispKhz = (unsigned)(p[0].clks_cfg.dispclk_mhz * 1000.0);
    r->DppKhz = (unsigned)(p[0].clks_cfg.dppclk_mhz * 1000.0);
    r->PState = lib->vba.DRAMClockChangeSupport[s->Level][s->Comb] != dm_dram_clock_change_unsupported;
    for (k = 1; k <= 4; ++k) {
        const unsigned index = k == 4 ? 0 : k;
        const unsigned state = s->Level > index ? s->Level : index;
        const unsigned clockLevel = index == 3 && s->Level < 3 ? 2 : state;
        p->clks_cfg.voltage = state;
        p->clks_cfg.dcfclk_mhz = lib->soc.clock_limits[clockLevel].dcfclk_mhz;
        p->clks_cfg.socclk_mhz = lib->soc.clock_limits[clockLevel].socclk_mhz;
        r->Urgent[index] = cycles(get_wm_urgent(lib, p, 2) * 1000.0);
        r->DramChange[index] = cycles(get_wm_dram_clock_change(lib, p, 2) * 1000.0);
        r->MemoryTrip[index] = cycles(get_wm_memory_trip(lib, p, 2) * 1000.0);
    }
    for (n = 0; n < 2; ++n) {
        r->VStartup[n] = (unsigned)get_vstartup(lib, p, 2, n);
        r->VUpdateOffset[n] = (unsigned)get_vupdate_offset(lib, p, 2, n);
        r->VUpdateWidth[n] = (unsigned)get_vupdate_width(lib, p, 2, n);
        r->VReady[n] = (unsigned)get_vready_offset(lib, p, 2, n);
        p[n].pipe.dest.vstartup_start = r->VStartup[n];
        p[n].pipe.dest.vupdate_offset = r->VUpdateOffset[n];
        p[n].pipe.dest.vupdate_width = r->VUpdateWidth[n];
        p[n].pipe.dest.vready_offset = r->VReady[n];
    }
    for (n = 0; n < 2; ++n) {
        lib->funcs.rq_dlg_get_dlg_reg(lib, &r->Dlg[n], &r->Ttu[n], p, 2, n, false, (bool)r->PState,
                                      false, false, true);
        lib->funcs.rq_dlg_get_rq_reg(lib, &r->Rq[n], &p[n].pipe);
    }
    r->DcfKhz = (unsigned)(lib->vba.DCFCLK * 1000.0);
    r->DeepSleepKhz = (unsigned)(lib->vba.DCFCLKDeepSleep * 1000.0);
    r->FabricKhz = (unsigned)(lib->vba.FabricClock * 1000.0);
    r->SocKhz = (unsigned)(lib->vba.SOCCLK * 1000.0);
    r->Assertions = w->Logger.Assertions;
}

/* The values of unit A under amdgpu that depend on the format. The rows of HUBP 0 and HUBP 3 are equal.
 * Source: out/batch-1031/l44-dtn-XR24.txt and l44-dtn-XB4H.txt (the DLG and TTU rows and the clock line) and
 * l44-regs-XR24.txt and l44-regs-XB4H.txt (OTG0_OTG_VREADY_PARAM, OTG0_OTG_VUPDATE_PARAM). */
typedef struct LINUX {
    const char *Name;
    unsigned Format, PteGroupVblank, LineDeliveryPre, MinTtuVblank, ReqDeliveryPre, ReqDelivery;
    unsigned DeepSleepKhz, VReady, VUpdateWidth;
} LINUX;

static void control(BC250_DML201_WORKSPACE *w, void *workspace, const LINUX *x)
{
    static const TIMING lab = {"1920x1200@60", 154000, 1920, 160, 48, 32, 1200, 35, 3, 6, 1, 0, 0, 0, 0, 0, 0};
    /* WM_Set[0] to WM_Set[3] of the two DTN logs. The log prints the register value divided by the reference
     * in MHz (print_microsec): 6.160, 5.760, 4.680 and 5.760 microseconds are 308, 288, 234 and 288 cycles. */
    static const unsigned urgent[4] = {308, 288, 234, 288}, dram[4] = {14058, 14038, 13984, 14038};
    const BC250_DML201_INPUT in = inputOf(&lab, x->Format);
    BC250_DML201_PLAN one;
    SUPPORT s; TWO r;
    unsigned k;
    poolInit(w, &in, 4, 2);
    CHECK(support(w, &s));
    /* Nothing asks for the split: one DPP is supported at the level, the swath is under its limit, and the
     * DPPCLK of one DPP is under the limit of the level. The pass selects the split as its default. */
    CHECK(s.Level == 0 && s.Comb == 1 && s.Supported[0] && s.Supported[1]);
    CHECK(s.Dpps[0] == 1 && s.Dpps[1] == 2 && s.AvoidLevel == 0);
    CHECK(s.Swath == 1920.0 && s.MaxSwath == 8192.0);
    CHECK(s.DppClk[0] < s.MaxDpp && s.DispClk[0] == s.DispClk[1]);
    split(w, &in);
    twoPipes(w, &s, &r);
    CHECK(r.Assertions == 0);
    for (k = 0; k < 4; ++k) {
        CHECK(r.Urgent[k] == urgent[k]); CHECK(r.DramChange[k] == dram[k]); CHECK(r.MemoryTrip[k] == 200);
    }
    /* "CALCULATED Clocks" of the DTN logs. */
    CHECK(r.DispKhz == 156006); CHECK(r.DppKhz == 77231); CHECK(r.DcfKhz == 1000000);
    CHECK(r.DeepSleepKhz == x->DeepSleepKhz); CHECK(r.FabricKhz == 200000); CHECK(r.SocKhz == 1254000);
    for (k = 0; k < 2; ++k) {
        const display_rq_regs_st *rq = &r.Rq[k];
        const display_dlg_regs_st *d = &r.Dlg[k];
        const display_ttu_regs_st *t = &r.Ttu[k];
        /* OTG0_OTG_VSTARTUP_PARAM 0x17, OTG0_OTG_VUPDATE_PARAM offset 0x208. */
        CHECK(r.VStartup[k] == 23); CHECK(r.VUpdateOffset[k] == 520);
        CHECK(r.VReady[k] == x->VReady); CHECK(r.VUpdateWidth[k] == x->VUpdateWidth);
        /* The RQ row. hubp201_program_requestor does not write the PTE fields (dpte_group_size,
         * pte_row_height_linear), so the log has 0 there and the test does not compare them. */
        CHECK(rq->drq_expansion_mode == 2 && rq->prq_expansion_mode == 1);
        CHECK(rq->mrq_expansion_mode == 1 && rq->crq_expansion_mode == 1);
        CHECK(rq->rq_regs_l.chunk_size == 3 && rq->rq_regs_l.min_chunk_size == 3);
        CHECK(rq->rq_regs_l.meta_chunk_size == 1 && rq->rq_regs_l.min_meta_chunk_size == 3);
        CHECK(rq->rq_regs_l.swath_height == 0);
        /* The DLG row. */
        CHECK(d->refcyc_h_blank_end == 0x24); CHECK(d->dlg_vblank_end == 0x20);
        CHECK(d->min_dst_y_next_start == 0x1340); CHECK(d->refcyc_per_htotal == 0x2a353);
        CHECK(d->refcyc_x_after_scaler == 0x198); CHECK(d->dst_y_after_scaler == 0);
        CHECK(d->dst_y_prefetch == 0xb); CHECK(d->dst_y_per_vm_vblank == 1);
        CHECK(d->dst_y_per_row_vblank == 3); CHECK(d->ref_freq_to_pix_freq == 0x298ef);
        CHECK(d->vratio_prefetch == 0x92492);
        CHECK(d->refcyc_per_pte_group_vblank_l == x->PteGroupVblank);
        CHECK(d->refcyc_per_meta_chunk_vblank_l == 0x1fa);
        CHECK(d->dst_y_per_meta_row_nom_l == 0x20); CHECK(d->refcyc_per_meta_chunk_nom_l == 0x151a);
        CHECK(d->refcyc_per_line_delivery_pre_l == x->LineDeliveryPre);
        CHECK(d->refcyc_per_line_delivery_l == 0x26f);
        /* The TTU row. */
        CHECK(t->qos_level_low_wm == 0); CHECK(t->qos_level_high_wm == 0xa8d);
        CHECK(t->min_ttu_vblank == x->MinTtuVblank); CHECK(t->qos_level_flip == 0xe);
        CHECK(t->refcyc_per_req_delivery_pre_l == x->ReqDeliveryPre);
        CHECK(t->refcyc_per_req_delivery_l == x->ReqDelivery);
        CHECK(t->qos_level_fixed_l == 8); CHECK(t->qos_ramp_disable_l == 0);
    }
    /* The plan of the driver for the same input has one pipe, and it is not the plan of that visit. */
    CHECK(Bc250Dml201Plan(&in, workspace, Bc250Dml201WorkspaceSize(), &one) == BC250_DML201_OK && one.Valid);
    CHECK(one.VStartup == 22 && one.VUpdateOffset == 520);
    CHECK(one.VReady != x->VReady && one.VUpdateWidth != x->VUpdateWidth);
    CHECK(one.DppClockKhz == 154462 && one.DispClockKhz == 156007);
    CHECK(one.Ttu.refcyc_per_req_delivery_l != x->ReqDelivery);
    printf("control %s: two pipes VSTARTUP %u VREADY %u VUPDATE %u+%u DPPCLK %u, one pipe VSTARTUP %u VREADY %u "
           "VUPDATE %u+%u DPPCLK %u\n", x->Name, r.VStartup[0], r.VReady[0], r.VUpdateOffset[0], r.VUpdateWidth[0],
           r.DppKhz, one.VStartup, one.VReady, one.VUpdateOffset, one.VUpdateWidth, one.DppClockKhz);
}

static void policy(BC250_DML201_WORKSPACE *w, void *workspace, const TIMING *t, unsigned format)
{
    const BC250_DML201_INPUT in = inputOf(t, format);
    BC250_DML201_PLAN one;
    SUPPORT s; TWO r;
    int status;
    /* The plan of the driver: one pipe, with the cursor. */
    status = Bc250Dml201Plan(&in, workspace, Bc250Dml201WorkspaceSize(), &one);
    CHECK(status == BC250_DML201_OK && one.Valid == 1 && one.Assertions == 0);
    CHECK(one.VoltageLevel == t->Level);
    CHECK(one.VStartup == (format == BC250_DML201_SOURCE_RGB64 ? t->VStartupOne64 : t->VStartupOne32));
    CHECK(one.PStateSupported == t->PStateOne);
    /* The pool of amdgpu. One DPP and two DPPs are supported at one level, which is the level of the driver's
     * plan: the split does not lower the level. DISPCLK is the same, and DPPCLK is half. */
    poolInit(w, &in, 4, 2);
    CHECK(support(w, &s));
    CHECK(s.Level == t->Level && s.AvoidLevel == t->Level);
    CHECK(s.Supported[0] && s.Supported[1] && s.Dpps[0] == 1 && s.Dpps[1] == 2);
    CHECK(s.Comb == 1);
    CHECK(s.DispClk[0] == s.DispClk[1] && s.DppClk[0] == 2.0 * s.DppClk[1]);
    CHECK(s.DppClk[0] <= s.MaxDpp && s.DispClk[0] <= s.MaxDisp);
    /* The swath of one pipe. A linear surface has the limit 8192 in the DET term. The DET itself holds more:
     * 164 KB / 2 / the bytes of a pixel. The line buffer term is 789504 bits / 48 bits for each pixel. */
    CHECK(s.Swath == (double)t->HActive && s.Swath <= s.MaxSwath);
    CHECK(s.DetTerm == 8192.0 && s.LineBufferTerm == 16448.0 && s.MaxSwath == 8192.0);
    CHECK(s.DetRaw == (format == BC250_DML201_SOURCE_RGB64 ? 10496.0 : 20992.0));
    split(w, &in);
    twoPipes(w, &s, &r);
    CHECK(r.Assertions == 0);
    CHECK(r.VStartup[0] == t->VStartupTwo && r.VStartup[1] == t->VStartupTwo);
    CHECK(r.VUpdateOffset[0] == one.VUpdateOffset);
    CHECK(r.PState == t->PStateTwo);
    printf("policy %-14s %s %s %7u kHz level %u | one pipe VSTARTUP %2u VUPDATE %4u+%3u VREADY %3u pstate %u "
           "DISPCLK %7u DPPCLK %7u | two pipes VSTARTUP %2u VUPDATE %4u+%3u VREADY %3u pstate %u DPPCLK %7u\n",
           t->Name, format ? "rgb64" : "rgb32", t->Dp ? "DP  " : "TMDS", t->Clock, one.VoltageLevel,
           one.VStartup, one.VUpdateOffset, one.VUpdateWidth, one.VReady, one.PStateSupported,
           one.DispClockKhz, one.DppClockKhz, r.VStartup[0], r.VUpdateOffset[0], r.VUpdateWidth[0], r.VReady[0],
           r.PState, r.DppKhz);
}

int main(void)
{
    static const LINUX xr24 = {"XRGB8888", BC250_DML201_SOURCE_RGB32, 0x1fa, 0x14b, 0x3284, 0x4db0, 0x9bd8,
                               9625, 0x18b, 0x12f};
    static const LINUX xb4h = {"XBGR16161616F", BC250_DML201_SOURCE_RGB64, 0xfd, 0x141, 0x3279, 0x2818, 0x506f,
                               10587, 0x16e, 0x11b};
    /* The timings. CEA-861 timings are those of edid_cea_modes_1 in drm_edid.c of the reference tree (VIC 4,
     * 16, 95, 97, 100, 102). The others are the fixtures of driver/kmd/test/mode_admit_test.c and of
     * dml201_fp16_test.c. The last row is no timing of a monitor: it is the corner of the admission of Plan
     * (connector_link.c), the extent 4096x2160 at BC250_DP_MAX_PIXEL_KHZ.
     * Two rows are from drm_dmt_modes of the same file. 640x480@60 is the lowest timing over the clock floor
     * of Plan (25000 kHz). 1366x768@60 has a width that is no whole number of 256-byte blocks, so the pitch is
     * wider than the width: 1408 pixels at 4 bytes and 1376 at 8 (main checks the two values).
     * The six numbers at the end of a row are the output of the AMD code, kept here so that a change is seen. */
    static const TIMING t[] = {
        {"640x480@60",      25175,  640, 160,  16, 96,  480,  45, 10, 2, 0,  0, 13, 13, 1, 13, 1},
        {"1280x720@60",     74250, 1280, 370, 110, 40,  720,  30, 5,  5, 0,  0, 15, 14, 1, 15, 1},
        {"1366x768@60",     85500, 1366, 426,  70, 143, 768,  30, 3,  3, 0,  0, 15, 15, 1, 16, 1},
        {"1920x1080@60",   148500, 1920, 280,  88, 44, 1080,  45, 4,  5, 0,  0, 20, 20, 1, 21, 1},
        {"1920x1200@60",   154000, 1920, 160,  48, 32, 1200,  35, 3,  6, 1,  0, 22, 22, 1, 23, 1},
        {"1920x1080@75",   174500, 1920, 160,  48, 32, 1080,  39, 3,  5, 0,  0, 24, 24, 1, 25, 1},
        {"1920x1080@100",  228800, 1920, 160,  48, 32, 1080,  20, 3,  5, 0,  0, 13, 13, 0, 13, 1},
        {"2560x1440@60",   241500, 2560, 160,  48, 32, 1440,  41, 3,  5, 1,  0, 26, 25, 1, 26, 1},
        {"3840x2160@30",   297000, 3840, 560, 176, 88, 2160,  90, 8, 10, 0,  1, 20, 20, 1, 21, 1},
        {"4096x2160@30",   297000, 4096, 304,  88, 88, 2160,  90, 8, 10, 0,  1, 20, 20, 1, 21, 1},
        {"2560x1440@75",   304250, 2560, 160,  48, 32, 1440,  52, 3,  5, 1,  1, 31, 31, 1, 32, 1},
        {"2560x1440@120",  497750, 2560, 160,  48, 32, 1440,  85, 3,  5, 1,  1, 50, 49, 1, 50, 1},
        {"3840x2160@60rb", 533250, 3840, 160,  48, 32, 2160,  62, 3,  5, 1,  1, 37, 37, 1, 37, 1},
        {"2560x1440@144",  586600, 2560,  80,   8, 32, 1440, 103, 3,  8, 1,  1, 59, 59, 1, 60, 1},
        {"3840x2160@60",   594000, 3840, 560, 176, 88, 2160,  90, 8, 10, 1,  1, 37, 37, 1, 38, 1},
        {"4096x2160@60",   594000, 4096, 304,  88, 88, 2160,  90, 8, 10, 1,  1, 37, 37, 1, 38, 1},
        {"2560x1440@165",  645100, 2560,  80,   8, 32, 1440,  41, 3,  8, 1,  1, 13, 13, 0, 13, 1},
        {"2560x1440@180",  708048, 2560,  80,   8, 32, 1440,  50, 3,  8, 1,  1, 13, 13, 0, 13, 1},
        {"1920x1080@360",  799920, 1920,  80,   8, 32, 1080,  31, 3,  8, 1,  1, 13, 13, 0, 13, 1},
        {"2560x1440@240",  966240, 2560,  80,   8, 32, 1440,  85, 3,  8, 1,  1, 13, 13, 0, 13, 1},
        {"4096x2160 max", 1080000, 4096, 160,  48, 32, 2160,  62, 3,  5, 1,  1, 13, 13, 0, 13, 1},
    };
    BC250_DML201_WORKSPACE *w = (BC250_DML201_WORKSPACE *)malloc(sizeof(*w));
    void *workspace = malloc(Bc250Dml201WorkspaceSize());
    unsigned k;
    CHECK(w != NULL && workspace != NULL);
    if (!w || !workspace) return 1;
    control(w, workspace, &xr24);
    control(w, workspace, &xb4h);
    /* The row with a pitch wider than the width, and a row with a pitch equal to it. The planner gets the pitch
     * in pixels; the swath of the plan is the viewport, which policy() holds to the width. */
    CHECK(inputOf(&t[2], BC250_DML201_SOURCE_RGB32).PitchPixels == 1408 &&
          inputOf(&t[2], BC250_DML201_SOURCE_RGB64).PitchPixels == 1376 && t[2].HActive == 1366);
    CHECK(inputOf(&t[1], BC250_DML201_SOURCE_RGB32).PitchPixels == 1280 &&
          inputOf(&t[1], BC250_DML201_SOURCE_RGB64).PitchPixels == 1280);
    CHECK(t[0].Clock >= 25000 && t[0].Clock < t[1].Clock);
    for (k = 0; k < sizeof(t) / sizeof(t[0]); ++k) {
        policy(w, workspace, &t[k], BC250_DML201_SOURCE_RGB32);
        policy(w, workspace, &t[k], BC250_DML201_SOURCE_RGB64);
    }
    free(w); free(workspace);
    printf("dml201_pipe_policy: %u checks, %u failures; no hardware admission\n", checks, failures);
    return failures ? 1 : 0;
}
