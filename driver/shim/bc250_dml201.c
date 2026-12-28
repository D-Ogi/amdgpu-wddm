/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: MIT AND PolyForm-Noncommercial-1.0.0 */
// PROVENANCE: AMD DC (MIT), Linux 7d0a66e4, DML20 and DCN201 resource bounding boxes.
#include "bc250_dml201.h"
#include "dml201/display_mode_lib.h"
#include "dml201/dcn20/display_mode_vba_20.h"
#include "dml201/dcn20/display_rq_dlg_calc_20.h"

/* AMD numerical code is compiled intact. Conversion, signedness and unused
 * diagnostics describe its generated arithmetic, not our adapter boundary. */
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4100 4101 4127 4189 4244 4267 4305 4389 4018 4706)
#endif
#include "dml201/dcn_calc_math.c"
#include "dml201/display_mode_vba.c"
#include "dml201/display_rq_dlg_helpers.c"
#include "dml201/dcn20/display_mode_vba_20.c"
#include "dml201/dcn20/display_rq_dlg_calc_20.c"
#include "dml201/bbox.inc"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

typedef struct BC250_DML201_WORKSPACE {
    struct display_mode_lib Lib;
    struct dal_logger Logger;
    display_e2e_pipe_params_st Pipe[2];
    BC250_DML201_PLAN Plan[2];
} BC250_DML201_WORKSPACE;

size_t Bc250Dml201WorkspaceSize(void) { return sizeof(BC250_DML201_WORKSPACE); }

static int scaled(const BC250_DML201_INPUT *i)
{
    return i->ViewportWidth || i->ViewportHeight || i->RecoutWidth || i->RecoutHeight || i->HTaps || i->VTaps;
}

/* BD-223. The limits are AMD's DCN201 scaler limits as dcn20_validate_bandwidth
 * reaches them: 8 taps at most, 1 tap only for a 1:1 direction, a recout inside
 * the active area. The ratio bounds themselves are the planner's (dcn_plane.c);
 * DML answers only whether the pipe fits the clocks and the return bandwidth. */
static int validScale(const BC250_DML201_INPUT *i)
{
    if (!scaled(i)) return 1;
    if (!i->ViewportWidth || !i->ViewportHeight || !i->RecoutWidth || !i->RecoutHeight ||
        i->RecoutWidth > i->HActive || i->RecoutHeight > i->VActive ||
        i->ViewportWidth > 16384 || i->ViewportHeight > 16384 ||
        i->HTaps < 1 || i->HTaps > 8 || i->VTaps < 1 || i->VTaps > 8 ||
        (i->HTaps == 1 && i->ViewportWidth != i->RecoutWidth) ||
        (i->VTaps == 1 && i->ViewportHeight != i->RecoutHeight))
        return 0;
    return 1;
}

/* BD-177: the vertical blank has no minimum here. dcn201_ip.min_vblank_lines (30) is not a limit upstream:
 * dml20_rq_dlg_get_dlg_params only prints a warning about it, and optc201_validate_timing asks for 3 lines,
 * which Bc250OptcTimingReason checks. The plan itself refuses a blank that the prefetch does not fit in. */
static int validInput(const BC250_DML201_INPUT *i, int single)
{
    unsigned int width, block;
    if (!i || !validScale(i)) return 0;
    /* BD-407. A group has no format of its own: each plane names its storage (groupPipeInput), so a
     * timing that asks for RGB64 there is an error and not a plan for another surface. */
    if (i->SourceFormat > BC250_DML201_SOURCE_RGB64 ||
        (!single && i->SourceFormat != BC250_DML201_SOURCE_RGB32)) return 0;
    /* The pixels of one 256-byte request, which is DML's unit of a linear row (get_blk256_size,
     * display_rq_dlg_calc_20.c): 64 at 4 bytes a pixel, 32 at 8. */
    block = i->SourceFormat == BC250_DML201_SOURCE_RGB64 ? 32u : 64u;
    width = scaled(i) ? i->ViewportWidth : i->HActive;
    if (!i->HActive || !i->VActive || i->HTotal > 8192 || i->VTotal > 8192 ||
        i->HActive >= i->HTotal || i->VActive >= i->VTotal ||
        !i->HFrontPorch || !i->HSyncWidth || !i->VFrontPorch || !i->VSyncWidth ||
        i->HFrontPorch >= i->HTotal - i->HActive ||
        i->HSyncWidth > i->HTotal - i->HActive - i->HFrontPorch ||
        i->VFrontPorch >= i->VTotal - i->VActive ||
        i->VSyncWidth > i->VTotal - i->VActive - i->VFrontPorch ||
        (single && (i->PitchPixels < width || i->PitchPixels > 16384 || (i->PitchPixels & (block - 1u)))) ||
        i->PixelClockKhz < 10000 || i->PixelClockKhz > 1200000 ||
        i->DchubRefClockKhz < 40000 || i->DchubRefClockKhz > 60000 ||
        i->DchubRefClockKhz >= i->PixelClockKhz * 4u ||
        i->DentistVcoKhz < 1000000 || i->DentistVcoKhz > 6000000 ||
        i->Output > BC250_DML201_DP ||
        (i->Output == BC250_DML201_DP && i->DpLanes != 1 && i->DpLanes != 2 && i->DpLanes != 4) ||
        i->CursorWidth > 256 || i->AudioSampleRateKhz > 192 ||
        i->OutputFormat > BC250_DML201_OUT_YCBCR420 ||
        (i->OutputBpc != 0 && i->OutputBpc != 8 && i->OutputBpc != 10) ||
        i->ZeroDownspread > 1)
        return 0;
    return 1;
}

static void pipeInput(const BC250_DML201_INPUT *i, display_e2e_pipe_params_st *p)
{
    display_pipe_source_params_st *s = &p->pipe.src;
    display_pipe_dest_params_st *d = &p->pipe.dest;
    /* dcn20_populate_dml_pipes_from_context, DCN201 progressive RGB branch: dm_444_32 for the 32-bit formats
     * (its default case), dm_444_64 for the four 64-bit ones (ARGB16161616, ABGR16161616 and their float
     * forms). Every other source parameter of that function is the same for both. */
    s->source_format = i->SourceFormat == BC250_DML201_SOURCE_RGB64 ? dm_444_64 : dm_444_32;
    s->source_scan = dm_horz;
    s->source_rotation = dm_rotation_0; s->sw_mode = dm_sw_linear;
    s->macro_tile_size = dm_64k_tile; s->dcc_rate = 1;
    s->viewport_width = s->viewport_width_max = s->surface_width_y = i->HActive;
    s->viewport_height = s->viewport_height_max = s->surface_height_y = i->VActive;
    s->data_pitch = i->PitchPixels;
    s->num_cursors = i->CursorWidth ? 1 : 0;
    s->cur0_src_width = i->CursorWidth; s->cur0_bpp = dm_cur_32bit;
    d->use_maximum_vstartup = 1; /* DCN_VERSION_2_01 */
    d->synchronized_vblank_all_planes = d->synchronize_timings = 1;
    d->hblank_start = i->HTotal - i->HFrontPorch;
    d->hblank_end = d->hblank_start - i->HActive;
    d->vblank_start = i->VTotal - i->VFrontPorch;
    d->vblank_end = d->vblank_start - i->VActive;
    d->htotal = i->HTotal; d->vtotal = d->vtotal_min = d->vtotal_max = i->VTotal;
    d->hactive = d->recout_width = d->full_recout_width = i->HActive;
    d->vactive = d->recout_height = d->full_recout_height = i->VActive;
    d->pixel_rate_mhz = i->PixelClockKhz / 1000.0;
    d->odm_combine = dm_odm_combine_mode_disabled;
    p->pipe.scale_ratio_depth.lb_depth = dm_lb_16;
    p->pipe.scale_ratio_depth.hscl_ratio = p->pipe.scale_ratio_depth.vscl_ratio = 1.0;
    p->pipe.scale_taps.htaps = p->pipe.scale_taps.vtaps = 1;
    if (scaled(i)) {
        /* dcn20_populate_dml_pipes_from_context: viewport and surface from
         * plane_res.scl_data.viewport, recout from scl_data.recout, ratios
         * from scl_data.ratios (source over destination), taps from
         * scl_data.taps. The surface is the viewport: the plane reads its
         * allocation from the origin (dcn_plane.c refuses a crop). For RGB the
         * chroma ratios equal the luma ones, and the chroma taps are the ones
         * dcn_scale.c programs (2, or 1 for a 1:1 direction); DML's 444 path
         * does not read them. */
        s->viewport_width = s->viewport_width_max = s->surface_width_y = i->ViewportWidth;
        s->viewport_height = s->viewport_height_max = s->surface_height_y = i->ViewportHeight;
        d->recout_width = d->full_recout_width = i->RecoutWidth;
        d->recout_height = d->full_recout_height = i->RecoutHeight;
        p->pipe.scale_ratio_depth.hscl_ratio = p->pipe.scale_ratio_depth.hscl_ratio_c =
            (double)i->ViewportWidth / (double)i->RecoutWidth;
        p->pipe.scale_ratio_depth.vscl_ratio = p->pipe.scale_ratio_depth.vscl_ratio_c =
            (double)i->ViewportHeight / (double)i->RecoutHeight;
        p->pipe.scale_ratio_depth.scl_enable =
            i->ViewportWidth != i->RecoutWidth || i->ViewportHeight != i->RecoutHeight;
        p->pipe.scale_taps.htaps = i->HTaps;
        p->pipe.scale_taps.vtaps = i->VTaps;
        p->pipe.scale_taps.htaps_c = i->HTaps == 1 ? 1 : 2;
        p->pipe.scale_taps.vtaps_c = i->VTaps == 1 ? 1 : 2;
    }
    p->clks_cfg.refclk_mhz = i->DchubRefClockKhz / 1000.0;
    p->dout.output_type = i->Output == BC250_DML201_DP ? dm_dp : dm_hdmi;
    {
        unsigned int bpc = (i->OutputBpc == 10u) ? 10u : 8u;
        p->dout.output_bpc = (int)bpc;
        if (i->OutputFormat == BC250_DML201_OUT_YCBCR422) {
            p->dout.output_format = dm_n422;
            p->dout.output_bpp = (double)(bpc * 2u);
        } else if (i->OutputFormat == BC250_DML201_OUT_YCBCR420) {
            p->dout.output_format = dm_420;
            p->dout.output_bpp = (double)(bpc * 3u) / 2.0;
        } else {
            p->dout.output_format = dm_444;
            p->dout.output_bpp = (double)(bpc * 3u);
        }
    }
    p->dout.dp_lanes = (int)i->DpLanes;
    p->dout.dp_rate = dm_dp_rate_na; p->dout.dsc_input_bpc = 12;
    p->dout.max_audio_sample_rate = (int)i->AudioSampleRateKhz;
}

/* Floating conversion is checked before the C cast. NaN and infinities fail. */
static int asUint(double value, unsigned int *out)
{
    if (!(value >= 0.0 && value <= 4294967294.0)) return 0;
    *out = (unsigned int)value;
    return 1;
}
static int ceilUint(double value, unsigned int *out)
{
    unsigned int floorValue;
    if (!asUint(value, &floorValue)) return 0;
    *out = floorValue + (value > (double)floorValue ? 1u : 0u);
    return 1;
}

static int watermarks(struct display_mode_lib *lib, display_e2e_pipe_params_st *p,
                      unsigned int count, BC250_DML201_WATERMARKS *w)
{
    return ceilUint(get_wm_urgent(lib,p,count)*1000.0,&w->UrgentNs) &&
        ceilUint(get_wm_stutter_enter_exit(lib,p,count)*1000.0,&w->StutterEnterExitNs) &&
        ceilUint(get_wm_stutter_exit(lib,p,count)*1000.0,&w->StutterExitNs) &&
        ceilUint(get_wm_dram_clock_change(lib,p,count)*1000.0,&w->DramClockChangeNs) &&
        ceilUint(get_wm_memory_trip(lib,p,count)*1000.0,&w->MemoryTripNs);
}

static int validAxis(const BC250_SCALER_AXIS_PLAN *a, unsigned surface,
                     unsigned active, unsigned source, unsigned taps)
{
    return surface && surface<=16383 && source && source<=surface &&
        a->ViewportSize && a->ViewportBegin<surface &&
        a->ViewportSize<=surface-a->ViewportBegin && a->ViewportSize<=source &&
        a->RecoutSize && a->RecoutBegin<active && a->RecoutSize<=active-a->RecoutBegin &&
        a->Ratio19 && a->Ratio19<(8u<<19) && taps && taps<=8 &&
        (taps!=1 || a->Ratio19==(1u<<19));
}

static int groupPipeInput(const BC250_DML201_INPUT *timing,
                          const BC250_DML201_PLANE_INPUT *i,
                          display_e2e_pipe_params_st *p)
{
    const BC250_SCALER_PREPARED *s=i->Scaler;
    unsigned int nv12=i->Format==BC250_DML201_NV12;
    if (!s || i->Format>BC250_DML201_NV12 ||
        i->StorageBits!=(nv12?8u:32u) || i->PitchPixels<i->SurfaceWidth ||
        i->PitchPixels>16384 || (i->PitchPixels&31) ||
        !validAxis(&s->Geometry.LumaH,i->SurfaceWidth,timing->HActive,i->SourceWidth,s->LumaH.Taps) ||
        !validAxis(&s->Geometry.LumaV,i->SurfaceHeight,timing->VActive,i->SourceHeight,s->LumaV.Taps) ||
        s->Buffer.Config>3 || !s->Buffer.LumaPartitions)
        return 0;
    if (nv12) {
        /* DML's linear 256-byte blocks hold 256 Y samples or 128 UV pairs.
         * Keep allocation geometry separate from destination clipping. */
        if ((i->SurfaceWidth&1) || (i->SurfaceHeight&1) || (i->PitchPixels&255) ||
            i->ChromaPitchSamples<i->SurfaceWidth/2 || i->ChromaPitchSamples>16384 ||
            (i->ChromaPitchSamples&127) || !s->Buffer.ChromaPartitions ||
            !validAxis(&s->Geometry.ChromaH,i->SurfaceWidth/2,timing->HActive,
                i->SourceWidth/2,s->ChromaH.Taps) ||
            !validAxis(&s->Geometry.ChromaV,i->SurfaceHeight/2,timing->VActive,
                i->SourceHeight/2,s->ChromaV.Taps)) return 0;
        const BC250_SCALER_AXIS_PLAN *l[2]={&s->Geometry.LumaH,&s->Geometry.LumaV};
        const BC250_SCALER_AXIS_PLAN *c[2]={&s->Geometry.ChromaH,&s->Geometry.ChromaV};
        for (unsigned int axis=0;axis<2;++axis) {
            /* Exact 8:1 is reduced by one luma LSB by dpp201, while chroma
             * remains exactly 4:1. Otherwise floor(luma/2) is exact. */
            if ((c[axis]->Ratio19!=l[axis]->Ratio19/2 &&
                 !(l[axis]->Ratio19==(8u<<19)-1 && c[axis]->Ratio19==(4u<<19))) ||
                c[axis]->RecoutBegin!=l[axis]->RecoutBegin ||
                c[axis]->RecoutSize!=l[axis]->RecoutSize) return 0;
        }
    } else if (i->ChromaPitchSamples ||
        s->Geometry.ChromaH.Ratio19!=s->Geometry.LumaH.Ratio19 ||
        s->Geometry.ChromaV.Ratio19!=s->Geometry.LumaV.Ratio19) return 0;
    pipeInput(timing,p);
    p->pipe.src.surface_width_y=i->SurfaceWidth;
    p->pipe.src.surface_height_y=i->SurfaceHeight;
    p->pipe.src.viewport_width_max=i->SourceWidth;
    p->pipe.src.viewport_height_max=i->SourceHeight;
    p->pipe.src.viewport_width=s->Geometry.LumaH.ViewportSize;
    p->pipe.src.viewport_height=s->Geometry.LumaV.ViewportSize;
    p->pipe.src.viewport_x_y=s->Geometry.LumaH.ViewportBegin;
    p->pipe.src.viewport_y_y=s->Geometry.LumaV.ViewportBegin;
    p->pipe.src.data_pitch=i->PitchPixels;
    if (nv12) {
        /* dcn20_populate_dml_pipes_from_context: progressive 4:2:0 video. */
        p->pipe.src.source_format=dm_420_8;
        p->pipe.src.surface_width_c=i->SurfaceWidth/2;
        p->pipe.src.surface_height_c=i->SurfaceHeight/2;
        p->pipe.src.viewport_width_c=s->Geometry.ChromaH.ViewportSize;
        p->pipe.src.viewport_height_c=s->Geometry.ChromaV.ViewportSize;
        p->pipe.src.viewport_x_c=s->Geometry.ChromaH.ViewportBegin;
        p->pipe.src.viewport_y_c=s->Geometry.ChromaV.ViewportBegin;
        p->pipe.src.data_pitch_c=i->ChromaPitchSamples;
        p->pipe.src.num_cursors=0;
        p->pipe.src.cur0_src_width=0;
        p->pipe.scale_taps.htaps_c=s->ChromaH.Taps;
        p->pipe.scale_taps.vtaps_c=s->ChromaV.Taps;
    }
    p->pipe.dest.recout_width=p->pipe.dest.full_recout_width=s->Geometry.LumaH.RecoutSize;
    p->pipe.dest.recout_height=p->pipe.dest.full_recout_height=s->Geometry.LumaV.RecoutSize;
    /* Use the same quantized ratios as the hardware geometry/filter plan. */
    p->pipe.scale_ratio_depth.hscl_ratio=s->Geometry.LumaH.Ratio19/524288.0;
    p->pipe.scale_ratio_depth.vscl_ratio=s->Geometry.LumaV.Ratio19/524288.0;
    p->pipe.scale_ratio_depth.hscl_ratio_c=s->Geometry.ChromaH.Ratio19/524288.0;
    p->pipe.scale_ratio_depth.vscl_ratio_c=s->Geometry.ChromaV.Ratio19/524288.0;
    p->pipe.scale_ratio_depth.scl_enable=s->Geometry.LumaH.Ratio19!=(1u<<19) ||
        s->Geometry.LumaV.Ratio19!=(1u<<19) ||
        (nv12 && (s->Geometry.ChromaH.Ratio19!=(1u<<19) ||
                  s->Geometry.ChromaV.Ratio19!=(1u<<19)));
    p->pipe.scale_taps.htaps=s->LumaH.Taps;
    p->pipe.scale_taps.vtaps=s->LumaV.Taps;
    return 1;
}

static unsigned int dentistDidFromClock(unsigned int vcoKhz, unsigned int clockKhz)
{
    unsigned long long divider;
    unsigned int did;
    if (!vcoKhz || !clockKhz) return 0u;
    divider = (4ULL * (unsigned long long)vcoKhz) / (unsigned long long)clockKhz;
    if (divider < 64ULL) {
        did = (divider < 8ULL) ? 0x08u : (0x08u + (unsigned int)(divider - 8ULL));
    } else if (divider < 128ULL) {
        did = 0x40u + (unsigned int)((divider - 64ULL) / 2ULL);
    } else if (divider < 248ULL) {
        did = 0x60u + (unsigned int)((divider - 128ULL) / 4ULL);
    } else {
        unsigned long long step = (divider - 248ULL) / 264ULL;
        did = (step >= 1ULL) ? 0x7Fu : 0x7Eu;
    }
    return did > 0x7Fu ? 0x7Fu : did;
}

/* DML20 chooses a link during support validation. It reloads the supplied
 * tuple during watermark calculation. Keep one independent expectation for
 * both stages. A match here does not establish a trained link. */
typedef struct BC250_DSC_CHECK {
    const BC250_DML201_INPUT *Timing;
    const BC250_DML201_DSC_INPUT *Request;
    enum dm_output_link_dp_rate Rate;
    unsigned int Delay, ClockKhz;
    double ClockMhz;
} BC250_DSC_CHECK;

/* display_mode_vba_20.c, DSC slice count in mode support. The adapter
 * accepts at most 1200 MHz. Higher clock ranges are outside this model. */
unsigned int Bc250Dml201DscSlices(unsigned int pixelClockKhz)
{
    return pixelClockKhz>680000 ? 4u : pixelClockKhz>340000 ? 2u : 1u;
}

/* dscceComputeDelay in display_mode_vba_20.c limits the aggregate RGB
 * width to 5184. Check the progressive OPTC minima even for direct callers.
 * PROVENANCE: AMD DC (MIT), Linux c03c1a14, dc/optc/dcn201/dcn201_optc.c
 * (32 blank pixels, 8 sync pixels and 3 blank lines). */
static int prepareDscCheck(BC250_DSC_CHECK *c, const BC250_DML201_INPUT *i,
                           const BC250_DML201_DSC_INPUT *d)
{
    unsigned int slices, divisor;
    if (!d || !validInput(i,1) || i->Output!=BC250_DML201_DP ||
        i->OutputFormat!=BC250_DML201_OUT_RGB444 || i->SourceFormat!=BC250_DML201_SOURCE_RGB32 ||
        scaled(i) || i->HActive>5184 || i->HTotal-i->HActive<32 || i->HSyncWidth<8 || i->VTotal-i->VActive<3 ||
        !i->OutputBpc || d->InputBpc!=i->OutputBpc || d->EngineCount!=1 ||
        d->TargetBppX16<8*16 || d->TargetBppX16>=3*d->InputBpc*16 ||
        (d->TargetBppX16&15u)) return 0;
    switch (d->LinkRateCode) {
    case 10: c->Rate=dm_dp_rate_hbr; break;
    case 20: c->Rate=dm_dp_rate_hbr2; break;
    case 30: c->Rate=dm_dp_rate_hbr3; break;
    default: return 0;
    }
    slices=Bc250Dml201DscSlices(i->PixelClockKhz);
    if (d->Slices!=slices || i->HActive%slices) return 0;
    c->Timing=i;
    c->Request=d;
    c->Delay=dscceComputeDelay(d->InputBpc,d->TargetBppX16/16.0,
        i->HActive/slices,slices,dm_444)+dscComputeDelay(dm_444);
    /* Match the calculation order in dml20_recalculate. Avoid rounding
     * an integral kHz result up a second time on the public boundary. */
    c->ClockMhz=(i->PixelClockKhz/1000.0)/3.0/
        (1.0-(i->ZeroDownspread ? 0.0 : dcn201_soc.dcn_downspread_percent)/100.0);
    divisor=3u*(i->ZeroDownspread ? 1000u : 997u);
    c->ClockKhz=(i->PixelClockKhz*1000u+divisor-1u)/divisor;
    return 1;
}

static void setDscPipe(BC250_DML201_WORKSPACE *w, const BC250_DSC_CHECK *c)
{
    const BC250_DML201_DSC_INPUT *d=c->Request;
    display_e2e_pipe_params_st *p=w->Pipe;
    w->Lib.ip.num_dsc=d->EngineCount;
    p->dout.dp_rate=c->Rate;
    p->dout.dsc_enable=1;
    p->dout.dsc_input_bpc=d->InputBpc;
    p->dout.output_bpp=d->TargetBppX16/16.0;
    p->dout.dsc_slices=(int)d->Slices;
}

/* The support pass retains the bpp but not the successful rate. Replay
 * its ordered attempts with its own rounding. The pinned model leaves
 * FECOverhead at zero. Retain the same factor as its DP calculation if
 * the model ever sets that field. Transport enforces FEC and slice cost. */
static int dscRateMatches(const struct vba_vars_st *v, unsigned int level,
                          const BC250_DML201_DSC_INPUT *d)
{
    unsigned int rate, bpp;
    for (rate=10;rate<=30 && rate*27u<=v->PHYCLKPerState[level];rate+=10) {
        double available=(1.0-v->Downspreading/100.0)*(1.0-v->FECOverhead/100.0)*
            (rate*27u)*v->OutputLinkDPLanes[0]/v->PixelClockBackEnd[0]*8.0;
        bpp=TruncToValidBPP(available,true,dm_dp,dm_444,d->InputBpc);
        if (bpp!=BPP_INVALID)
            return rate==d->LinkRateCode && bpp*16u==d->TargetBppX16;
    }
    return 0;
}

static int dscPipeMatches(const BC250_DML201_WORKSPACE *w, const BC250_DSC_CHECK *c)
{
    const struct vba_vars_st *v=&w->Lib.vba;
    const display_e2e_pipe_params_st *p=w->Pipe;
    const BC250_DML201_INPUT *i=c->Timing;
    const BC250_DML201_DSC_INPUT *d=c->Request;
    return !w->Logger.Assertions && v->NumberOfActivePlanes==1 && v->NumberOfDSC==1 &&
        v->DPPPerPlane[0]==1 && !v->BlendingAndTiming[0] &&
        v->ODMCombineEnabled[0]==dm_odm_combine_mode_disabled &&
        !v->skip_dio_check[0] && !v->Interlace[0] && v->Output[0]==dm_dp &&
        v->OutputFormat[0]==dm_444 && v->OutputLinkDPLanes[0]==i->DpLanes &&
        p->dout.output_bpc==i->OutputBpc && v->OutputLinkDPRate[0]==c->Rate &&
        v->DSCEnabled[0] && v->DSCInputBitPerComponent[0]==d->InputBpc &&
        v->NumberOfDSCSlices[0]==d->Slices && v->OutputBpp[0]*16.0==d->TargetBppX16 &&
        v->HActive[0]==i->HActive && v->HTotal[0]==i->HTotal &&
        v->VActive[0]==i->VActive && v->VTotal[0]==i->VTotal &&
        v->PixelClock[0]==i->PixelClockKhz/1000.0 && v->PixelClockBackEnd[0]==v->PixelClock[0];
}

static int dscClockLimits(const struct vba_vars_st *v, const display_clocks_and_cfg_st *clock,
                          const BC250_DSC_CHECK *c, unsigned int level)
{
    const voltage_scaling_st *limit=&dcn201_soc.clock_limits[level];
    double vco=c->Timing->DentistVcoKhz/1000.0;
    double spread=c->Timing->ZeroDownspread ? 0.0 : dcn201_soc.dcn_downspread_percent;
    double disp=RoundToDFSGranularityDown(limit->dispclk_mhz,vco);
    double dpp=RoundToDFSGranularityDown(limit->dppclk_mhz,vco);
    /* The support flags use model clocks. Also bound the rounded kHz
     * value returned to the caller against the selected row. */
    return v->DISPCLKDPPCLKVCOSpeed==vco && v->DISPCLKDPPCLKDSCCLKDownSpreading==spread &&
        v->Downspreading==(c->Timing->ZeroDownspread ? 0.0 : dcn201_soc.downspread_percent) &&
        v->MaxDSCCLK[level]==limit->dscclk_mhz &&
        c->ClockKhz<=limit->dscclk_mhz*1000.0 &&
        v->PHYCLKPerState[level]==limit->phyclk_mhz &&
        clock->dispclk_mhz>0.0 && clock->dispclk_mhz<=disp &&
        clock->dppclk_mhz>0.0 && clock->dppclk_mhz<=dpp;
}

static int dscRowMatches(const BC250_DML201_WORKSPACE *w, const BC250_DSC_CHECK *c,
                         unsigned int level)
{
    const struct vba_vars_st *v=&w->Lib.vba;
    const display_clocks_and_cfg_st *clock=&w->Pipe[0].clks_cfg;
    unsigned int s=w->Plan[0].VoltageLevel, j=(unsigned int)v->maxMpcComb;
    if (level>=dcn201_soc.num_states || s>level || j>1 || !dscPipeMatches(w,c)) return 0;
    return v->ModeSupport[level][j] && !v->IsErrorResult[level][j][0] &&
        v->NoOfDPP[level][j][0]==1 && v->MaximumSwathWidth[0]>=v->HActive[0] &&
        v->ODMCombineEnablePerState[level][0]==dm_odm_combine_mode_disabled &&
        v->DIOSupport[level] && v->RequiresDSC[level][0] && v->RequiresFEC[level][0] &&
        !v->NotEnoughDSCUnits[level] && !v->DSCCLKRequiredMoreThanSupported[level] &&
        !v->NonsupportedDSCInputBPC && v->OutputBppPerState[level][0]==v->OutputBpp[0] &&
        /* Prefetch truncates the scaled double to whole pixels. */
        v->DSCDelayPerState[level][0]>=c->Delay && v->DSCDelayPerState[level][0]<c->Delay+1.0 &&
        v->RequiredDISPCLK[s][j]==clock->dispclk_mhz &&
        v->RequiredDPPCLK[s][j][0]==clock->dppclk_mhz &&
        dscClockLimits(v,clock,c,level) && dscRateMatches(v,level,c->Request);
}

/* dml_get_voltage_level compares the bytes of its inputs, padding included, and
 * calculates again after any difference. This is the same question. */
static int sameBytes(const void *a, const void *b, size_t bytes)
{
    return !memcmp(a,b,bytes);
}

/* A getter refreshes the cache whenever any of these inputs changes.
 * Check them before the last read of the sync values (one pipe only). */
static int dscCacheMatches(const BC250_DML201_WORKSPACE *w)
{
    const struct vba_vars_st *v=&w->Lib.vba;
    return v->cache_num_pipes==1 && v->pipe_plane[0]==0 &&
        sameBytes(&w->Lib.ip,&v->ip,sizeof(v->ip)) &&
        sameBytes(&w->Lib.soc,&v->soc,sizeof(v->soc)) &&
        sameBytes(w->Pipe,v->cache_pipes,sizeof(*w->Pipe));
}

/* Check after each cache refresh. DLG can run another calculation when
 * the destination sync fields change, even after A has been restored. */
static int dscResultMatches(const BC250_DML201_WORKSPACE *w, const BC250_DSC_CHECK *c,
                            unsigned int level)
{
    const struct vba_vars_st *v=&w->Lib.vba;
    const display_e2e_pipe_params_st *p=w->Pipe;
    const display_clocks_and_cfg_st *clock=&p->clks_cfg;
    return dscRowMatches(w,c,level) && dscCacheMatches(w) &&
        v->VoltageLevel==(int)level && clock->voltage==(int)level &&
        v->DISPCLK==clock->dispclk_mhz && v->DPPCLK[0]==clock->dppclk_mhz &&
        v->DCFCLK==clock->dcfclk_mhz && v->SOCCLK==clock->socclk_mhz &&
        v->DCFCLK==dcn201_soc.clock_limits[level].dcfclk_mhz &&
        v->SOCCLK==dcn201_soc.clock_limits[level].socclk_mhz &&
        v->DSCCLK_calculated[0]==c->ClockMhz && v->DSCDelay[0]==c->Delay &&
        v->PrefetchModeSupported && !v->ErrorResult[0] &&
        (!p->pipe.src.immediate_flip || v->ImmediateFlipSupported) &&
        v->VStartup[0]>0 && v->VStartup[0]<=v->MaxVStartupLines[0] &&
        v->VStartup[0]<c->Timing->VTotal-c->Timing->VActive;
}

static int selectClocks(BC250_DML201_WORKSPACE *w, unsigned int count, unsigned int *column)
{
    struct display_mode_lib *lib=&w->Lib;
    display_e2e_pipe_params_st *p=w->Pipe;
    BC250_DML201_PLAN *o=w->Plan;
    unsigned int vlevel, comb, n;
    vlevel=dml_get_voltage_level(lib,p,count); comb=lib->vba.maxMpcComb;
    if (vlevel >= lib->soc.num_states || comb > 1 ||
        lib->vba.NumberOfActivePlanes!=count ||
        !lib->vba.ModeSupport[vlevel][comb]) return 0;
    for(n=0;n<count;++n) {
        if (lib->vba.DPPPerPlane[n]!=1 || lib->vba.BlendingAndTiming[n]!=0 ||
            lib->vba.ODMCombineEnabled[n]!=dm_odm_combine_mode_disabled) return 0;
        o[n].VoltageLevel=vlevel; o[n].BboxDefaults=1;
        p[n].clks_cfg.dispclk_mhz=lib->vba.RequiredDISPCLK[vlevel][comb];
        p[n].clks_cfg.dppclk_mhz=lib->vba.RequiredDPPCLK[vlevel][comb][n];
        if (!(p[n].clks_cfg.dispclk_mhz>0.0 && p[n].clks_cfg.dppclk_mhz>0.0)) return 0;
    }
    *column=comb;
    return 1;
}

static int readSync(struct display_mode_lib *lib, display_e2e_pipe_params_st *p,
                    unsigned int count, unsigned int n, BC250_DML201_PLAN *o)
{
    return asUint(get_vstartup(lib,p,count,n),&o->VStartup) &&
        asUint(get_vupdate_offset(lib,p,count,n),&o->VUpdateOffset) &&
        asUint(get_vupdate_width(lib,p,count,n),&o->VUpdateWidth) &&
        asUint(get_vready_offset(lib,p,count,n),&o->VReady);
}

static int calculateWatermarks(BC250_DML201_WORKSPACE *w, unsigned int count,
                               const BC250_DSC_CHECK *dsc)
{
    struct display_mode_lib *lib=&w->Lib;
    display_e2e_pipe_params_st *p=w->Pipe;
    BC250_DML201_PLAN *o=w->Plan;
    unsigned int k, n, level, vlevel=o->VoltageLevel;
    /* AMD computes B,C,D first and restores the selected A state last. */
    for(k=1;k<=4;++k) {
        unsigned int index=k==4?0:k;
        unsigned int clockLevel;
        level=vlevel>index?vlevel:index;
        /* Match dcn20_calculate_wm: state D uses state-2 DCF/SOC clocks
         * when the selected level is below D. DCN201 has equal 2/3 values. */
        clockLevel=index==3 && vlevel<3?2:level;
        p->clks_cfg.voltage=level;
        p->clks_cfg.dcfclk_mhz=lib->soc.clock_limits[clockLevel].dcfclk_mhz;
        p->clks_cfg.socclk_mhz=lib->soc.clock_limits[clockLevel].socclk_mhz;
        if (dsc && !dscRowMatches(w,dsc,level)) return 0;
        if (!watermarks(lib,p,count,&o->Watermarks[index])) return 0;
        if (dsc && (!dscResultMatches(w,dsc,level) || !readSync(lib,p,count,0,o) ||
                    !o->VUpdateWidth)) return 0;
    }
    for(n=0;n<count;++n) {
        if (!dsc && !readSync(lib,p,count,n,&o[n])) return 0;
        p[n].pipe.dest.vstartup_start=o[n].VStartup;
        p[n].pipe.dest.vupdate_offset=o[n].VUpdateOffset;
        p[n].pipe.dest.vupdate_width=o[n].VUpdateWidth;
        p[n].pipe.dest.vready_offset=o[n].VReady;
    }
    return 1;
}

static int finishPipes(BC250_DML201_WORKSPACE *w, const BC250_DML201_INPUT *input,
                       unsigned int count, unsigned int comb)
{
    struct display_mode_lib *lib=&w->Lib;
    display_e2e_pipe_params_st *p=w->Pipe;
    BC250_DML201_PLAN *o=w->Plan;
    unsigned int n, k, vlevel=o->VoltageLevel;
    if (comb>1 || vlevel>=lib->soc.num_states) return 0;
    for(n=0;n<count;++n) {
        o[n].PStateSupported=lib->vba.DRAMClockChangeSupport[vlevel][comb]!=dm_dram_clock_change_unsupported;
        o[n].CStateEnabled=0; /* Explicit AMD DCN201 policy, dcn20_fpu.c:1230. */
        lib->funcs.rq_dlg_get_dlg_reg(lib,&o[n].Dlg,&o[n].Ttu,p,count,n,false,
            (bool)o[n].PStateSupported,false,false,true);
        lib->funcs.rq_dlg_get_rq_reg(lib,&o[n].Rq,&p[n].pipe);
        if (!ceilUint(p[n].clks_cfg.dispclk_mhz*1000,&o[n].DispClockKhz) ||
            !ceilUint(p[n].clks_cfg.dppclk_mhz*1000,&o[n].DppClockKhz) ||
            !ceilUint(lib->vba.DCFCLK*1000,&o[n].DcfClockKhz) ||
            !ceilUint(lib->vba.SOCCLK*1000,&o[n].SocClockKhz) ||
            !ceilUint(lib->vba.DCFCLKDeepSleep*1000,&o[n].DcfDeepSleepKhz) ||
            !ceilUint(lib->vba.FabricClock*1000,&o[n].FabricClockKhz) ||
            !ceilUint(lib->vba.DRAMSpeed*1000/16,&o[n].DramClockKhz)) return 0;
        if (!o[n].VStartup || o[n].VStartup>=input->VTotal-input->VActive ||
            !o[n].VUpdateWidth || !o[n].DispClockKhz || !o[n].DppClockKhz) return 0;
        o[n].Destination=p[n].pipe.dest;
        if (n) memcpy(o[n].Watermarks,o[0].Watermarks,sizeof(o[n].Watermarks));
        o[n].DispClkDid = dentistDidFromClock(input->DentistVcoKhz, o[n].DispClockKhz);
        o[n].DppClkDid = dentistDidFromClock(input->DentistVcoKhz, o[n].DppClockKhz);
        for (k = 0u; k < 4u; ++k) {
            unsigned long long ns = (unsigned long long)o[n].Watermarks[k].DramClockChangeNs;
            unsigned long long refKhz = (unsigned long long)input->DchubRefClockKhz;
            o[n].WmDramRefCycles[k] = (unsigned int)((ns * refKhz + 999999ULL) / 1000000ULL);
        }
    }
    return 1;
}

/* Keep the AMD decoder local. The DCN201 pipe also includes this definition. */
static int dentist_get_divider_from_did(int did);
#include "pipe_did.inc"

/* DML uses quarter steps. DENTIST skips some of them. Check the actual
 * divider against both the rounded request and the selected row limit. */
static int dscDidFits(unsigned int vcoKhz, unsigned int did,
                      unsigned int requestKhz, double limitMhz)
{
    unsigned int limitKhz;
    unsigned long long q, numerator=(unsigned long long)DENTIST_DIVIDER_RANGE_SCALE_FACTOR*vcoKhz;
    if (did<DENTIST_BASE_DID_1 || did>DENTIST_MAX_DID || !requestKhz ||
        !asUint(limitMhz*1000.0,&limitKhz)) return 0;
    q=(unsigned int)dentist_get_divider_from_did((int)did);
    return requestKhz*q<=numerator && numerator<=limitKhz*q;
}

static int dscFinalSync(BC250_DML201_WORKSPACE *w, const BC250_DSC_CHECK *dsc)
{
    BC250_DML201_PLAN *o=w->Plan;
    const display_pipe_dest_params_st *d=&o->Destination;
    const voltage_scaling_st *limit;
    unsigned int vco=dsc->Timing->DentistVcoKhz;
    if (!dscResultMatches(w,dsc,o->VoltageLevel)) return 0;
    limit=&dcn201_soc.clock_limits[o->VoltageLevel];
    return dscDidFits(vco,o->DispClkDid,o->DispClockKhz,limit->dispclk_mhz) &&
        dscDidFits(vco,o->DppClkDid,o->DppClockKhz,limit->dppclk_mhz) &&
        readSync(&w->Lib,w->Pipe,1,0,o) &&
        d->vstartup_start==o->VStartup && d->vupdate_offset==o->VUpdateOffset &&
        d->vupdate_width==o->VUpdateWidth && d->vready_offset==o->VReady;
}

static int planPipes(const BC250_DML201_INPUT *input,
                     const BC250_DML201_PLANE_INPUT *planes, unsigned int count,
                     void *workspace, size_t bytes, BC250_DML201_PLAN *plan,
                     const BC250_DSC_CHECK *dsc)
{
    BC250_DML201_WORKSPACE *w = (BC250_DML201_WORKSPACE *)workspace;
    struct display_mode_lib *lib;
    display_e2e_pipe_params_st *p;
    BC250_DML201_PLAN *o;
    unsigned int n, comb;
    int result = BC250_DML201_UNSUPPORTED;
    if (!plan) return BC250_DML201_INVALID;
    memset(plan,0,count*sizeof(*plan));
    if (!validInput(input,planes==NULL) || !workspace || bytes < sizeof(*w) || ((size_t)workspace & 7u))
        return BC250_DML201_INVALID;
    memset(w,0,sizeof(*w));
    lib=&w->Lib; p=w->Pipe; o=w->Plan;
    lib->logger=&w->Logger; lib->ip=dcn201_ip; lib->soc=dcn201_soc;
    if (input->ZeroDownspread == 1u) {
        lib->soc.downspread_percent = 0.0;
        lib->soc.dcn_downspread_percent = 0.0;
    }
    lib->project=DML_PROJECT_DCN201;
    /* One physical DPP per supplied plane, one shared OTG. No hidden split. */
    lib->ip.max_num_dpp=count; lib->ip.max_num_otg=1;
    lib->soc.dispclk_dppclk_vco_speed_mhz=input->DentistVcoKhz/1000.0;
    lib->funcs.validate=dml20_ModeSupportAndSystemConfigurationFull;
    lib->funcs.recalculate=dml20_recalculate;
    lib->funcs.rq_dlg_get_dlg_reg=dml20_rq_dlg_get_dlg_reg;
    lib->funcs.rq_dlg_get_rq_reg=dml20_rq_dlg_get_rq_reg;
    for(n=0;n<count;++n) {
        if (planes) {
            if (!groupPipeInput(input,&planes[n],&p[n])) return BC250_DML201_INVALID;
            /* AMD budgets a cursor on each RGB pipe. Keep that conservative
             * accounting until the hardware cursor placement is established. */
        } else pipeInput(input,&p[n]);
    }
    if (dsc) setDscPipe(w,dsc);
    if (selectClocks(w,count,&comb) && calculateWatermarks(w,count,dsc) &&
        (!dsc || (unsigned int)lib->vba.maxMpcComb==comb) &&
        finishPipes(w,input,count,comb) && (!dsc || dscFinalSync(w,dsc)))
        result=BC250_DML201_OK;
    if (w->Logger.Assertions) result=BC250_DML201_ASSERTION;
    if (result==BC250_DML201_OK) {
        for(n=0;n<count;++n) o[n].Valid=1;
        memcpy(plan,o,count*sizeof(*plan));
    }
    plan->Assertions=w->Logger.Assertions;
    plan->FirstAssertionLine=w->Logger.FirstLine;
    return result;
}

int Bc250Dml201Plan(const BC250_DML201_INPUT *input, void *workspace,
                   size_t bytes, BC250_DML201_PLAN *plan)
{
    return planPipes(input,NULL,1,workspace,bytes,plan,NULL);
}

int Bc250Dml201PlanDsc(const BC250_DML201_INPUT *input,
                      const BC250_DML201_DSC_INPUT *dsc, void *workspace,
                      size_t bytes, BC250_DML201_DSC_PLAN *plan)
{
    BC250_DSC_CHECK check;
    int status;
    if (!plan) return BC250_DML201_INVALID;
    memset(plan,0,sizeof(*plan));
    if (!prepareDscCheck(&check,input,dsc)) return BC250_DML201_INVALID;
    status=planPipes(input,NULL,1,workspace,bytes,&plan->Pipe,&check);
    if (status==BC250_DML201_OK) {
        plan->DscClockKhz=check.ClockKhz;
        plan->DelayPixels=check.Delay;
    }
    return status;
}

int Bc250Dml201PlanGroup(const BC250_DML201_INPUT *timing,
                        const BC250_DML201_PLANE_INPUT *planes, unsigned int count,
                        void *workspace, size_t bytes, BC250_DML201_GROUP_PLAN *plan)
{
    int status;
    if (!plan) return BC250_DML201_INVALID;
    memset(plan,0,sizeof(*plan));
    if (!planes || count<1 || count>2) return BC250_DML201_INVALID;
    status=planPipes(timing,planes,count,workspace,bytes,plan->Plane,NULL);
    plan->Assertions=plan->Plane[0].Assertions;
    plan->FirstAssertionLine=plan->Plane[0].FirstAssertionLine;
    if (status==BC250_DML201_OK) { plan->Count=count; plan->Valid=1; }
    return status;
}
