/* PROVENANCE: AMD MIT clock commit body, Linux v6.18 cyan_skillfish_ppt.c.
 * Shim deviations: per-call/per-device settings instead of Linux's global;
 * owner callbacks instead of smu_cmn, the operating-point table of bc250_clock.h
 * (800-2000 MHz, 820-1000 mV, docs/design/dpm.md; the two points under 1000 MHz are thermal-only and
 * bypass the import's own 1000 MHz bound, see direct_commit), a temperature gate on raises,
 * explicit MHz/VID readback (re-read while a raise ramps) and voltage-up staging before AMD commit.
 * The overclock points above 2000 MHz (include/bc250_oc.h) bypass the import's 2000 MHz bound the same way. */
/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: MIT AND PolyForm-Noncommercial-1.0.0 */
#include <stddef.h>
#include <string.h>
#include "bc250_clock.h"
#include "bc250_oc.h"
#include "smu_v11_8_ppsmc.h"

typedef unsigned int uint32_t;
// Keep imported Linux errno values identical in host and WDK builds.
#undef EINVAL
#undef EOPNOTSUPP
#define EINVAL 22
#define EOPNOTSUPP 95
#define dev_err(...) ((void)0)
/* Local enum only selects branches in the imported function; not a wire ABI. */
enum PP_OD_DPM_TABLE_COMMAND {
    PP_OD_EDIT_VDDC_CURVE, PP_OD_RESTORE_DEFAULT_TABLE, PP_OD_COMMIT_DPM_TABLE
};
#define SMU_MSG_RequestGfxclk PPSMC_MSG_RequestGfxclk
#define SMU_MSG_ForceGfxVid PPSMC_MSG_ForceGfxVid
#define SMU_MSG_UnforceGfxVid PPSMC_MSG_UnforceGfxVid
struct smu_context {
    const struct bc250_clock_io *io;
    struct bc250_clock_report *report;
    struct {uint32_t sclk,vddc;} settings;
    uint32_t default_sclk;
};
static int smu_cmn_send_smc_msg_with_param(struct smu_context *smu,
                                          unsigned int msg,unsigned int param,
                                          unsigned int *out)
{
    unsigned int ignored=0;int result;
    smu->report->messages_attempted++;
    result=smu->io->message(smu->io->context,msg,param,out?out:&ignored);
    if(!result)smu->report->messages_completed++;
    return result;
}
static int smu_cmn_send_smc_msg(struct smu_context *smu,unsigned int msg,unsigned int *out)
{return smu_cmn_send_smc_msg_with_param(smu,msg,0,out);}
#define cyan_skillfish_user_settings (smu->settings)
#define cyan_skillfish_sclk_default (smu->default_sclk)
#include "cyan_skillfish_clock.inc"
#undef cyan_skillfish_user_settings
#undef cyan_skillfish_sclk_default

// The table of bc250_clock.h: from the lab floor up, mV = the anchors' line at that clock, rounded up;
// vid = its encoding. driver/shim/test/dpm_test.c recomputes every row from the three anchors.
// The ten rows below the floor keep the floor's 820 mV / VID 116: a lower clock at the same voltage, no
// undervolt and no extrapolation under the lowest anchor. 950..800 MHz are the thermal cap's (0.7.205+),
// 500 MHz is the idle point (0.7.207); 550..750 MHz only keep the 50 MHz grid whole.
#include "bc250_board_gpu_points.inc"

unsigned int bc250_clock_min_mv(unsigned int mhz)
{
    if(mhz<BC250_CLOCK_MIN_MHZ || mhz>BC250_CLOCK_CEILING_MHZ || (mhz-BC250_CLOCK_MIN_MHZ)%BC250_CLOCK_STEP_MHZ)
        return 0;
    return bc250_clock_points[(mhz-BC250_CLOCK_MIN_MHZ)/BC250_CLOCK_STEP_MHZ].mv;
}
unsigned int bc250_clock_floor_mv_ex(unsigned int mhz,int wide_uv)
{
    unsigned int line=bc250_clock_min_mv(mhz);
    unsigned int floor_mv,depth_mv;
    if(!line)return 0;
    // The bounded undervolt band of 0.7.210 (narrow: 25 mV under line, floor 820 mV) or opt-in wide
    // undervolt (Issue #48: down to CYAN_SKILLFISH_VDDC_MIN = 700 mV across 500..2000 MHz).
    floor_mv=wide_uv ? BC250_CLOCK_WIDE_FLOOR_MV : BC250_CLOCK_FLOOR_MV;
    depth_mv=wide_uv ? BC250_CURVE_WIDE_UNDERVOLT_MV : BC250_CURVE_UNDERVOLT_MV;
    return line>floor_mv+depth_mv ? line-depth_mv : floor_mv;
}
unsigned int bc250_clock_floor_mv(unsigned int mhz)
{
    return bc250_clock_floor_mv_ex(mhz,0);
}
int bc250_clock_point_allowed_ex(unsigned int mhz,unsigned int mv,int wide_uv)
{
    unsigned int least=bc250_clock_floor_mv_ex(mhz,wide_uv);
    return least && mv>=least && mv<=BC250_CLOCK_CEILING_MV;
}
int bc250_clock_point_allowed(unsigned int mhz,unsigned int mv)
{
    return bc250_clock_point_allowed_ex(mhz,mv,0);
}
int bc250_clock_point_allowed_tier_ex(unsigned int tier,unsigned int mhz,unsigned int mv,int wide_uv)
{
    struct bc250_oc_envelope e;
    unsigned int level;
    if(mhz<=BC250_CLOCK_CEILING_MHZ)return bc250_clock_point_allowed_ex(mhz,mv,wide_uv);
    (void)bc250_oc_envelope_of(tier,&e);
    if(mhz>e.gpu_max_mhz || mhz>BC250_CLOCK_OC_CEILING_MHZ || (mhz-BC250_CLOCK_MIN_MHZ)%BC250_CLOCK_STEP_MHZ)return 0;
    level=(mhz-BC250_CLOCK_MIN_MHZ)/BC250_CLOCK_STEP_MHZ;
    // The overclock rows carry one voltage each and no band: no curve reaches them, so a request at another
    // voltage is not a point anybody chose.
    return level<BC250_CLOCK_ALL_LEVELS && mv==bc250_clock_points[level].mv && mv<=e.gpu_max_mv &&
           mv<=BC250_CLOCK_OC_CEILING_MV;
}
int bc250_clock_point_allowed_tier(unsigned int tier,unsigned int mhz,unsigned int mv)
{
    return bc250_clock_point_allowed_tier_ex(tier,mhz,mv,0);
}

// ---- the operator's V/F curve (0.7.210, docs/design/tuner.md, ADR 0020) --------------------------------------
// The clock grid is fixed, so a curve carries the voltage column alone and only from the lab floor up. The rules
// below are the whole policy; bc250_dpm.c owns the trial that applies one and reverts it, and driver/kmd/dpm.c
// owns the one transaction that reaches the hardware.

void bc250_clock_curve_default(struct bc250_clock_curve *curve)
{
    unsigned int i;
    for(i=0;i<BC250_CURVE_POINTS;i++)curve->mv[i]=bc250_clock_points[BC250_CURVE_FIRST_LEVEL+i*BC250_CURVE_STRIDE].mv;
}

unsigned int bc250_clock_curve_mv(const struct bc250_clock_curve *curve,unsigned int level)
{
    unsigned int offset,idx,rem;
    if(level>=BC250_CLOCK_ALL_LEVELS)level=BC250_CLOCK_LEVELS-1u;
    if(level<BC250_CURVE_FIRST_LEVEL) {
        // Below 1000 MHz (thermal floor 800..950 MHz and idle 500 MHz): keep stock 820 mV untouched when the
        // 1000 MHz anchor is at 820 mV, and track curve->mv[0] under opt-in wide undervolt so a thermal
        // downclock from 1000 MHz to 800 MHz at >= 87 C never tries to raise voltage (BC250_CLOCK_TOO_HOT).
        unsigned int tbl=bc250_clock_points[level].mv;
        if(curve && curve->mv[0]>=BC250_CLOCK_WIDE_FLOOR_MV && curve->mv[0]<tbl)return curve->mv[0];
        return tbl;
    }
    if(level>=BC250_CLOCK_LEVELS)return bc250_clock_points[level].mv;
    offset=level-BC250_CURVE_FIRST_LEVEL;
    idx=offset/BC250_CURVE_STRIDE;
    rem=offset%BC250_CURVE_STRIDE;
    if(!rem)return curve->mv[idx];
    {
        unsigned int lo=curve->mv[idx],hi=curve->mv[idx+1u];
        unsigned int mv=(lo*(BC250_CURVE_STRIDE-rem)+hi*rem+BC250_CURVE_STRIDE-1u)/BC250_CURVE_STRIDE;
        // Midpoint interpolation stays bounded inside [lo, hi], preserving monotonicity under both narrow
        // and wide undervolt curves. For every valid narrow curve ceil((floor(lo)+floor(hi))/2) >= floor(mid)
        // because max(820, line - 25) is convex across every adjacent 100 MHz anchor pair.
        if(lo<=hi) {
            if(mv<lo)mv=lo;
            if(mv>hi)mv=hi;
        }
        return mv;
    }
}

enum bc250_clock_curve_error bc250_clock_curve_check_ex(const struct bc250_clock_curve *curve,int wide_uv,
                                                        unsigned int *level)
{
    unsigned int i;
    unsigned int hard_floor=wide_uv ? BC250_CLOCK_WIDE_FLOOR_MV : BC250_CLOCK_FLOOR_MV;
    if(level)*level=BC250_CURVE_FIRST_LEVEL;
    if(!curve)return BC250_CLOCK_CURVE_NULL;
    for(i=0;i<BC250_CURVE_POINTS;i++) {
        unsigned int lvl=BC250_CURVE_FIRST_LEVEL+i*BC250_CURVE_STRIDE;
        unsigned int mv=curve->mv[i];
        if(level)*level=lvl;
        if(mv<hard_floor || mv>BC250_CLOCK_CEILING_MV)return BC250_CLOCK_CURVE_RANGE;
        // Narrow mode pins 1000 MHz to the stock 820 mV floor; wide undervolt admits 700..820 mV at 1000 MHz
        // while still forbidding any overvolt above 820 mV at the floor.
        if(i==0 && (wide_uv ? mv>BC250_CLOCK_FLOOR_MV : mv!=BC250_CLOCK_FLOOR_MV))return BC250_CLOCK_CURVE_FLOOR;
        if(mv<bc250_clock_floor_mv_ex(bc250_clock_points[lvl].mhz,wide_uv))return BC250_CLOCK_CURVE_DEPTH;
        // A curve that dips is a curve with a hole in it: the governor steps one level at a time, and a dip
        // would make a raise lower the voltage. Two neighbours may round to the same VID, never invert.
        if(i && (mv<curve->mv[i-1] || bc250_clock_vid(mv)>bc250_clock_vid(curve->mv[i-1])))
            return BC250_CLOCK_CURVE_ORDER;
    }
    if(level)*level=0;
    return BC250_CLOCK_CURVE_OK;
}

enum bc250_clock_curve_error bc250_clock_curve_check(const struct bc250_clock_curve *curve,unsigned int *level)
{
    return bc250_clock_curve_check_ex(curve,0,level);
}

int bc250_clock_curve_is_wide(const struct bc250_clock_curve *curve)
{
    return bc250_clock_curve_check_ex(curve,1,NULL)==BC250_CLOCK_CURVE_OK &&
           bc250_clock_curve_check_ex(curve,0,NULL)!=BC250_CLOCK_CURVE_OK;
}

int bc250_clock_curve_is_default(const struct bc250_clock_curve *curve)
{
    struct bc250_clock_curve line;
    unsigned int i;
    bc250_clock_curve_default(&line);
    for(i=0;i<BC250_CURVE_POINTS;i++)if(curve->mv[i]!=line.mv[i])return 0;
    return 1;
}

unsigned int bc250_clock_curve_checksum(const struct bc250_clock_curve *curve)
{
    // Fletcher-16 over the 11 values, low byte then high byte of each. Guarded against 0 so even an arbitrary
    // wide-undervolt curve never collides with the "no mark" sentinel 0.
    unsigned int i,a=0xA5u,b=0x5Au,sum;
    for(i=0;i<BC250_CURVE_POINTS;i++) {
        a=(a+(curve->mv[i]&0xFFu))%255u; b=(b+a)%255u;
        a=(a+((curve->mv[i]>>8)&0xFFu))%255u; b=(b+a)%255u;
    }
    sum=((b&0xFFu)<<8)|(a&0xFFu);
    return sum ? sum : 0xFFFFu;
}
int bc250_clock_message_allowed(unsigned int message)
{
    // GetSmuVersion once per owner start; the rest is this file's transaction and its readback.
    // UnforceGfxVid is deliberately absent: the firmware's own voltage for a requested clock is
    // not measured on this part (docs/design/dpm.md), so every clock comes with a forced VID.
    switch(message) {
    case PPSMC_MSG_GetSmuVersion:
    case PPSMC_MSG_RequestGfxclk:
    case PPSMC_MSG_ForceGfxVid:
    case PPSMC_MSG_GetGfxFrequency:
    case PPSMC_MSG_GetGfxVid:
        return 1;
    default:
        return 0;
    }
}

// The imported commit refuses a clock below CYAN_SKILLFISH_SCLK_MIN (1000 MHz, the lowest SCLK level the
// power tables publish and amdgpu's own overdrive bound: facts M47; the firmware itself accepts 800 and
// 900 MHz at VID 116, facts M785). The points under the lab floor (900 and 800 MHz for the thermal cap,
// 0.7.205; 500 MHz for the idle state, 0.7.207) therefore go out from here, as the two messages the imported
// PP_OD_COMMIT_DPM_TABLE sends for a forced voltage, in its order and with its VID encoding, and nothing
// else. The import stays as extracted; this is the one deviation, and it covers only mhz < SCLK_MIN and the
// overclock points above CYAN_SKILLFISH_SCLK_MAX (2000 MHz, include/bc250_oc.h), which the import refuses for the
// same reason: its bounds are amdgpu's overdrive range, not the firmware's. Community kernels that admit clocks up
// to 2230 and 2500 MHz change only that bound and send these same two messages (third-party, not measured here).
static int direct_commit(struct smu_context *smu,unsigned int mhz,unsigned int mv)
{
    int status=smu_cmn_send_smc_msg_with_param(smu,PPSMC_MSG_RequestGfxclk,mhz,NULL);
    if(status)return status;
    return smu_cmn_send_smc_msg_with_param(smu,PPSMC_MSG_ForceGfxVid,bc250_clock_vid(mv),NULL);
}

// A readback between the clock the transaction found and the one it requested, the request itself excluded.
static int on_the_way(unsigned int observed,unsigned int from,unsigned int to)
{
    return from<to ? observed>=from && observed<to : observed<=from && observed>to;
}

int bc250_clock_prepare(const struct bc250_clock_io *io,unsigned int mhz,
                        unsigned int mv,struct bc250_clock_report *report)
{
    return bc250_clock_prepare_ex(io,BC250_OC_TIER_NONE,mhz,mv,0,report);
}

int bc250_clock_prepare_tier(const struct bc250_clock_io *io,unsigned int tier,unsigned int mhz,
                             unsigned int mv,struct bc250_clock_report *report)
{
    return bc250_clock_prepare_ex(io,tier,mhz,mv,0,report);
}

int bc250_clock_prepare_ex(const struct bc250_clock_io *io,unsigned int tier,unsigned int mhz,
                           unsigned int mv,int wide_uv,struct bc250_clock_report *report)
{
    struct smu_context smu={0};long input[3];int status;int direct;
    if(!report)return BC250_CLOCK_INVALID;
    memset(report,0,sizeof(*report));report->status=BC250_CLOCK_INVALID;
    report->requested_mhz=mhz;report->requested_mv=mv;
    // The table is narrower than AMD's voltage range (700-1129 mV), never wider. Its points below the lab floor
    // and the overclock points above 2000 MHz are the two places where it leaves AMD's clock range (direct_commit
    // above), and the second only under a tier that admits the point.
    if(!io || !io->begin || !io->end || !io->temperature || !io->message ||
       mhz<BC250_CLOCK_MIN_MHZ || mhz>BC250_CLOCK_OC_CEILING_MHZ ||
       mv<CYAN_SKILLFISH_VDDC_MIN || mv>CYAN_SKILLFISH_VDDC_MAX ||
       !bc250_clock_point_allowed_tier_ex(tier,mhz,mv,wide_uv))return report->status;
    direct=mhz<CYAN_SKILLFISH_SCLK_MIN || mhz>CYAN_SKILLFISH_SCLK_MAX;
    report->expected_vid=bc250_clock_vid(mv); // same encoded readback as AMD commit
    status=io->begin(io->context);
    if(status){report->status=status;return status;}
    smu.io=io;smu.report=report;
    status=io->temperature(io->context,&report->temperature_mc);
    if(status)goto done;
    if(!direct) {
        input[0]=0;input[1]=(long)mhz;input[2]=(long)mv;
        status=cyan_skillfish_od_edit_dpm_table(&smu,PP_OD_EDIT_VDDC_CURVE,input,3);
        if(status)goto done;
    }
    status=smu_cmn_send_smc_msg(&smu,PPSMC_MSG_GetGfxFrequency,&report->initial_mhz);
    if(status)goto done;
    status=smu_cmn_send_smc_msg(&smu,PPSMC_MSG_GetGfxVid,&report->initial_vid);
    if(status)goto done;
    if(!report->initial_mhz || report->initial_vid>255) {
        status=BC250_CLOCK_STATE_INVALID;goto done;
    }
    // Hot: only a transition that raises neither clock nor voltage (lower VID = higher voltage).
    // Before any request, so a refused raise leaves the operating point as it was.
    // The one exception (0.7.205): a request up to the lab floor that does not raise the voltage. From the two
    // thermal-only points the hardware can now sit below 1000 MHz, and the floor must be reachable from there at
    // any temperature: the fixed start and resume request (SmuPrepareClock, 1000 MHz / 820 mV), the stop and
    // power-down applies and the resync all go to that one point, and failing them while hot would fail the
    // device start or the D0 transition outright. The invariant: the part can always be brought back to the
    // single point it is known to run at. Every request above the floor keeps the gate as it was.
    if(report->temperature_mc>=BC250_CLOCK_HOT_MC &&
       (mhz>report->initial_mhz || report->expected_vid<report->initial_vid) &&
       !(mhz<=BC250_CLOCK_FLOOR_MHZ && report->expected_vid>=report->initial_vid)) {
        status=BC250_CLOCK_TOO_HOT;goto done;
    }
    // WDDM adaptation around the unchanged AMD frequency-first commit: lower
    // VID means higher voltage. If voltage must rise, establish and read it
    // back before any frequency request. Otherwise retain the existing higher
    // voltage until the imported commit has changed frequency. Never roll a
    // failed transition back by raising frequency or lowering staged voltage.
    if(report->expected_vid<report->initial_vid) {
        status=smu_cmn_send_smc_msg_with_param(&smu,PPSMC_MSG_ForceGfxVid,report->expected_vid,NULL);
        if(status)goto done;
        status=smu_cmn_send_smc_msg(&smu,PPSMC_MSG_GetGfxVid,&report->staged_vid);
        if(status)goto done;
        if(report->staged_vid!=report->expected_vid) {status=BC250_CLOCK_MISMATCH;goto done;}
        report->voltage_staged=1;
    }
    status=direct?direct_commit(&smu,mhz,mv)
                   :cyan_skillfish_od_edit_dpm_table(&smu,PP_OD_COMMIT_DPM_TABLE,NULL,0);
    if(status)goto done;
    status=smu_cmn_send_smc_msg(&smu,PPSMC_MSG_GetGfxFrequency,&report->observed_mhz);
    if(status)goto done;
    // A raise ramps (BC250_CLOCK_SETTLE_READS); the voltage for the request is already in place, so every
    // clock on the way is covered. Wait for the exact request, bounded; what does not arrive is MISMATCH below.
    while(report->observed_mhz!=mhz && report->settle_reads<BC250_CLOCK_SETTLE_READS &&
          on_the_way(report->observed_mhz,report->initial_mhz,mhz)) {
        if(io->delay)io->delay(io->context,BC250_CLOCK_SETTLE_US);
        report->settle_reads++;
        status=smu_cmn_send_smc_msg(&smu,PPSMC_MSG_GetGfxFrequency,&report->observed_mhz);
        if(status)goto done;
    }
    status=smu_cmn_send_smc_msg(&smu,PPSMC_MSG_GetGfxVid,&report->observed_vid);
    if(status)goto done;
    if(report->observed_mhz!=mhz || report->observed_vid!=report->expected_vid) {
        status=BC250_CLOCK_MISMATCH;goto done;
    }
    report->ready=1;
done:
    io->end(io->context);report->status=status;return status;
}

int bc250_clock_observe(const struct bc250_clock_io *io,struct bc250_clock_report *report)
{
    struct smu_context smu={0};int status;
    if(!report)return BC250_CLOCK_INVALID;
    memset(report,0,sizeof(*report));report->status=BC250_CLOCK_INVALID;
    if(!io || !io->begin || !io->end || !io->temperature || !io->message)return report->status;
    status=io->begin(io->context);
    if(status){report->status=status;return status;}
    smu.io=io;smu.report=report;
    status=io->temperature(io->context,&report->temperature_mc);
    if(status)goto done;
    status=smu_cmn_send_smc_msg(&smu,PPSMC_MSG_GetGfxFrequency,&report->initial_mhz);
    if(status)goto done;
    status=smu_cmn_send_smc_msg(&smu,PPSMC_MSG_GetGfxVid,&report->initial_vid);
    if(status)goto done;
    if(!report->initial_mhz || report->initial_vid>255u) {
        status=BC250_CLOCK_STATE_INVALID;goto done;
    }
    report->observed_mhz=report->initial_mhz;
    report->observed_vid=report->initial_vid;
    report->expected_vid=report->initial_vid;
    report->ready=1;
done:
    io->end(io->context);report->status=status;return status;
}
