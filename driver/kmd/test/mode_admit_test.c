/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// BD-139: the timings of the field report and of the lab monitors through the real admission chain behind
// connector_link.c's Plan: the EDID gate (edid.c), the DP rate ladder (bc250_dp_train.c), the DCN 2.0.1 display plan
// with the input Plan builds (bc250_dml201.c) and the OPTC gate (bc250_optc.c). connector_link_test.c fakes the last
// three; here they run as the miniport compiles them, so each timing either passes or names the term that refuses it.
// The clocks are those of the fixture of dcn201_pipe_test.c: DCHUB reference 48 MHz, DENTIST VCO 3 GHz. Under amdgpu
// the DCHUB reference of unit A is 50 MHz (the DLG rows of evidence/linux/2026-11-01-L1031-visit, fact M955). The
// reference changes the DLG and TTU values of a plan. It does not change the result of this admission, and
// driver/shim/test/dml201_pipe_policy_test.c has the plans of these timings at 50 MHz.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../edid.h"
#include "../../shim/bc250_dml201.h"
#include "../../shim/bc250_optc.h"
#include "../../shim/bc250_dp_train.h"
#include "../../shim/dpcd_constants.inc"
#include "edid_lab_redacted.h"
static unsigned checks,failures;
#define CHECK(x) do { ++checks;if(!(x)) {++failures;printf("FAIL %u: %s\n",(unsigned)__LINE__,#x);} } while(0)
typedef struct RESULT { int Dml,Optc;unsigned Rate;BC250_DML201_PLAN Plan; } RESULT;
static void* workspace;
// The DML input of Plan (connector_link.c), field for field.
static RESULT admit(const BC250_TARGET_TIMING* t,const unsigned char caps[16],int dp)
{
    BC250_DML201_INPUT in;BC250_OPTC_SYNC sync;RESULT r;
    memset(&in,0,sizeof(in));memset(&r,0,sizeof(r));r.Optc=-1;
    CHECK(Bc250TargetTimingValid(t));
    if(dp)r.Rate=Bc250DpFirstRate(caps,t->PixelClockKhz);
    in.HActive=t->HActive;in.HTotal=t->HActive+t->HBlank;in.HFrontPorch=t->HSyncOffset;in.HSyncWidth=t->HSyncWidth;
    in.VActive=t->VActive;in.VTotal=t->VActive+t->VBlank;in.VFrontPorch=t->VSyncOffset;in.VSyncWidth=t->VSyncWidth;
    in.PixelClockKhz=t->PixelClockKhz;in.PitchPixels=((t->HActive*4u+255u)&~255u)/4u;
    in.Output=dp?BC250_DML201_DP:BC250_DML201_HDMI;in.DpLanes=dp?(caps[DP_MAX_LANE_COUNT]&DP_MAX_LANE_COUNT_MASK):4u;
    in.CursorWidth=0;in.AudioSampleRateKhz=192;in.DchubRefClockKhz=48000;in.DentistVcoKhz=3000000;
    r.Dml=Bc250Dml201Plan(&in,workspace,Bc250Dml201WorkspaceSize(),&r.Plan);
    if(!r.Dml && r.Plan.Valid) {
        sync.VReady=r.Plan.VReady;sync.VStartup=r.Plan.VStartup;
        sync.VUpdateOffset=r.Plan.VUpdateOffset;sync.VUpdateWidth=r.Plan.VUpdateWidth;
        r.Optc=Bc250OptcTimingReason(t,&sync);
    }
    printf("  %4lux%-4lu %7lu kHz %s rate %2u dml %d valid %u vstartup %3u vblank %3lu optc %-20s dispclk %7u dppclk %7u level %u\n",
        t->HActive,t->VActive,t->PixelClockKhz,dp?"DP  ":"TMDS",r.Rate,r.Dml,r.Plan.Valid,r.Plan.VStartup,t->VBlank,
        r.Optc<0?"-":Bc250OptcReasonName(r.Optc),r.Plan.DispClockKhz,r.Plan.DppClockKhz,r.Plan.VoltageLevel);
    return r;
}
static int admitted(const RESULT* r)
{
    // PipeApply (bc250_dcn201_pipe.c) takes DISPCLK and DPPCLK up to 1.2 GHz through the DENTIST, no SMU message.
    return !r->Dml && r->Plan.Valid && !r->Plan.Assertions && r->Optc==BC250_OPTC_REASON_OK &&
        r->Plan.DispClockKhz && r->Plan.DispClockKhz<=1200000 && r->Plan.DppClockKhz && r->Plan.DppClockKhz<=1200000;
}
int main(void)
{
    // The HP X32 of the field report (2560x1440, 165 Hz by its maker, on DP directly). 75 Hz is the tester's firmware
    // timing (total 2720x1492, 304.25 MHz, BD-122); 120, 144 and 165 Hz are reduced-blanking reconstructions with the
    // pixel clocks of the report, not that monitor's EDID, which nobody has read yet.
    static const BC250_TARGET_TIMING hpx32[4]={
        {304250,2560,160,48,32,1440,52,3,5,0x1a},{497750,2560,160,48,32,1440,85,3,5,0x1a},
        {586600,2560,80,8,32,1440,103,3,8,0x1a},{645100,2560,80,8,32,1440,41,3,8,0x1a}};
    static const unsigned rates[4]={DP_LINK_BW_2_7,DP_LINK_BW_5_4,DP_LINK_BW_5_4,DP_LINK_BW_5_4};
    // 165 Hz with the full CVT-RB2 vertical blanking (460 us, 119 lines) needs 679.1 MHz: still HBR2 x4.
    static const BC250_TARGET_TIMING rb2={679100,2560,80,8,32,1440,119,105,8,0x1a};
    // Model caps for that sink: DPCD 1.2, HBR2, four lanes, TPS3, enhanced framing. The Lenovo LT2452pwC on unit A's
    // DP reads 0x11 0x0A 0x84 (DPCD 1.1, HBR, four lanes, enhanced framing).
    static const unsigned char hbr2[16]={0x12,DP_LINK_BW_5_4,0xc4,0x01},lenovo[16]={0x11,DP_LINK_BW_2_7,0x84,0x01};
    // The LG FHD behind the passive DP-to-HDMI adapter (TMDS): 174.5 MHz total 2080x1119 sets on unit A (BD-195
    // evidence); 228.8 MHz total 2080x1100 is its preferred 100 Hz timing, refused on unit A up to tester.35 (BD-177).
    // The sync placement is reconstructed; the totals are measured. The refusal was our own input check: the plan
    // refused any vertical blanking under DCN 2.0.1's min_vblank_lines (30). Upstream reads that value only in
    // dml20_rq_dlg_get_dlg_params, which prints a warning and continues, and its timing check
    // (optc201_validate_timing) asks for 3 lines. Without our check the display plan decides: the prefetch fits
    // in the 20 lines, and the OPTC gate passes. lgShort keeps the same geometry with 3 lines of blanking, the
    // OPTC minimum: no prefetch fits there, so the plan itself refuses it before the OPTC gate.
    static const BC250_TARGET_TIMING lg75={174500,1920,160,48,32,1080,39,3,5,0x1a},lg100={228800,1920,160,48,32,1080,20,3,5,0x1a};
    static const BC250_TARGET_TIMING lgShort={225264,1920,160,48,32,1080,3,1,1,0x1a};
    static BC250_EDID_INFO info;static BC250_TARGET_TIMING targets[BC250_EDID_MAX_MODES];
    RESULT r;unsigned i,n,ok;
    workspace=malloc(Bc250Dml201WorkspaceSize());CHECK(workspace!=NULL);if(!workspace)return 1;
    printf("HP X32 (model HBR2 caps)\n");
    for(i=0;i<4;++i) {
        r=admit(&hpx32[i],hbr2,1);
        CHECK(r.Rate==rates[i] && admitted(&r));
        CHECK(r.Plan.VStartup<hpx32[i].VBlank);
    }
    r=admit(&rb2,hbr2,1);CHECK(r.Rate==DP_LINK_BW_5_4 && admitted(&r));
    // A 4-lane HBR2 link carries 720 MHz at RGB8; one pixel more needs HBR3, and two lanes halve it.
    {
        BC250_TARGET_TIMING t=rb2;unsigned char two[16];
        t.PixelClockKhz=720001;CHECK(Bc250DpFirstRate(hbr2,t.PixelClockKhz)==0);
        memcpy(two,hbr2,sizeof(two));two[DP_MAX_LANE_COUNT]=0xc2;
        CHECK(Bc250DpFirstRate(two,360000)==DP_LINK_BW_5_4 && Bc250DpFirstRate(two,360001)==0);
    }
    // The 165 Hz timing on the Lenovo's HBR link: the ladder has no rate for it, which is Plan's check link-rate.
    CHECK(Bc250DpFirstRate(lenovo,645100)==0 && Bc250DpFirstRate(lenovo,304250)==DP_LINK_BW_2_7);
    printf("Lenovo LT2452pwC EDID on DP (HBR x4)\n");
    CHECK(Bc250EdidParse(g_LabEdid,sizeof(g_LabEdid),&info)==BC250_EDID_OK);
    n=Bc250EdidTargetList(&info,Bc250DpMaxPixelClockBpc(lenovo,8u),1920,1200,targets,BC250_EDID_MAX_MODES);
    CHECK(n>0 && Bc250DpMaxPixelClockBpc(lenovo,8u)==360000);
    for(i=ok=0;i<n;++i) {
        r=admit(&targets[i],lenovo,1);CHECK(r.Rate==DP_LINK_BW_2_7);
        if(admitted(&r))++ok;
        // Its preferred 1920x1200 at 154 MHz is the mode the lab sets today, at HBR with TPS2.
        if(!i)CHECK(targets[0].PixelClockKhz==154000 && admitted(&r));
    }
    printf("Lenovo: %u of %u EDID targets admitted\n",ok,n);
    printf("LG FHD behind the passive adapter (TMDS)\n");
    r=admit(&lg75,hbr2,0);CHECK(admitted(&r));
    r=admit(&lg100,hbr2,0);CHECK(admitted(&r));
    CHECK(r.Plan.VStartup<lg100.VBlank && r.Plan.DispClockKhz>=lg100.PixelClockKhz);
    r=admit(&lgShort,hbr2,0);CHECK(r.Optc<0 && !admitted(&r));
    // GitHub #45: the first rate for six pixel clocks on every rate and lane count a sink can name. Each value is
    // the lowest of HBR, HBR2 and HBR3 under the sink's maximum whose capacity (rate x 27 MHz x lanes x 8/10 / 24
    // bits) carries the clock, RBR only on an RBR sink, 0 when none does. Written out by hand, not computed.
    {
        static const unsigned clocks[6]={148500,297000,300000,360000,533250,594000};
        static const unsigned char maxRates[4]={DP_LINK_BW_1_62,DP_LINK_BW_2_7,DP_LINK_BW_5_4,DP_LINK_BW_8_1};
        static const unsigned char laneCounts[3]={1,2,4};
        static const unsigned char expected[4][3][6]={
            {{0,0,0,0,0,0},{0,0,0,0,0,0},{6,0,0,0,0,0}},                         // RBR x1, x2, x4
            {{0,0,0,0,0,0},{10,0,0,0,0,0},{10,10,10,10,0,0}},                    // HBR
            {{20,0,0,0,0,0},{10,20,20,20,0,0},{10,10,10,10,20,20}},              // HBR2
            {{20,0,0,0,0,0},{10,20,20,20,30,0},{10,10,10,10,20,20}}};            // HBR3
        unsigned m,l,k;unsigned char caps[16];
        for(m=0;m<4;++m)for(l=0;l<3;++l) {
            memset(caps,0,sizeof(caps));caps[DP_DPCD_REV]=0x12;caps[DP_MAX_LINK_RATE]=maxRates[m];
            caps[DP_MAX_LANE_COUNT]=(unsigned char)(0x80u|laneCounts[l]);
            for(k=0;k<6;++k)CHECK(Bc250DpFirstRate(caps,clocks[k])==expected[m][l][k]);
            // The mode list ceiling of the sink (connector.c) is the capacity of its own maximum.
            CHECK(Bc250DpMaxPixelClockBpc(caps,8u)==maxRates[m]*27000u*laneCounts[l]/3u);
        }
    }
    // GitHub #45: the Philips 27E1N8900 (DPCD 1.2, HBR2 x4) timings through the real plan: 1080p60 (VIC 16), 4K30
    // (VIC 95), the report's preferred 4K at 59.997 Hz (533.25 MHz, total 4000x2222) and 4K60 (VIC 97, 594 MHz), plus
    // two reduced-blanking 2560x1440 timings at 300 and 360 MHz, the old cap and the edge of HBR x4. DISPCLK and
    // DPPCLK stay under the 1.2 GHz of dcn201_resource.c (states 1 to 3), which PipeApply enforces.
    {
        static const BC250_TARGET_TIMING philips[6]={
            {148500,1920,280,88,44,1080,45,4,5,0x1a},{297000,3840,560,176,88,2160,90,8,10,0x1a},
            {300000,2560,160,48,32,1440,41,3,5,0x1a},{360000,2560,160,48,32,1440,41,3,5,0x1a},
            {533250,3840,160,48,32,2160,62,3,5,0x1a},{594000,3840,560,176,88,2160,90,8,10,0x1a}};
        static const unsigned rate[6]={DP_LINK_BW_2_7,DP_LINK_BW_2_7,DP_LINK_BW_2_7,DP_LINK_BW_2_7,
            DP_LINK_BW_5_4,DP_LINK_BW_5_4};
        printf("Philips 27E1N8900 (DPCD 1.2, HBR2 x4)\n");
        for(i=0;i<6;++i) {
            r=admit(&philips[i],hbr2,1);
            CHECK(r.Rate==rate[i] && admitted(&r));
            CHECK(r.Plan.DispClockKhz>=philips[i].PixelClockKhz);
        }
        // On the Lenovo's HBR x4 the two 4K60 timings have no rate; everything up to 360 MHz keeps HBR.
        for(i=0;i<6;++i)CHECK(Bc250DpFirstRate(lenovo,philips[i].PixelClockKhz)==(i<4?DP_LINK_BW_2_7:0u));
        // TMDS: the display plan itself takes 4K30; the 300 MHz route ceiling is Plan's (connector_link_test.c).
        r=admit(&philips[0],hbr2,0);CHECK(admitted(&r));
        r=admit(&philips[1],hbr2,0);CHECK(admitted(&r));
    }
    // GitHub #45 review: the high-refresh timings of the DTO measurement window (connector_link_test.c dto_window)
    // through the real plan on HBR3 x4 caps: 1080p360 (total 2000x1111) and 1440p240 (2640x1525) at HBR3, 1440p165
    // at HBR2. DISPCLK stays under the 1.2 GHz of dcn201_resource.c.
    {
        static const BC250_TARGET_TIMING fast[3]={
            {799920,1920,80,8,32,1080,31,3,8,0x1a},{966240,2560,80,8,32,1440,85,3,8,0x1a},
            {645100,2560,80,8,32,1440,41,3,8,0x1a}};
        static const unsigned rate[3]={DP_LINK_BW_8_1,DP_LINK_BW_8_1,DP_LINK_BW_5_4};
        unsigned char hbr3[16];
        memcpy(hbr3,hbr2,sizeof(hbr3));hbr3[DP_MAX_LINK_RATE]=DP_LINK_BW_8_1;hbr3[DP_DPCD_REV]=0x14;
        printf("High refresh above DPREFCLK (model HBR3 x4 caps)\n");
        for(i=0;i<3;++i) {
            r=admit(&fast[i],hbr3,1);
            CHECK(r.Rate==rate[i] && admitted(&r));
            CHECK(r.Plan.DispClockKhz>=fast[i].PixelClockKhz && r.Plan.DispClockKhz<=1200000);
        }
    }
    // BD-168 (GitHub #40): the Acer KG271U N3 on DP directly, with the DPCD caps the report read (rev 0x12, HBR2, 0xC4
    // four lanes with TPS3 and enhanced framing, downspread 0x01). 60 Hz is the report's preferred timing (241.5 MHz,
    // CVT reduced blanking, total 2720x1481). The firmware's 120 Hz has no total in the report: 120 and 144 Hz keep
    // the preferred totals, 180 Hz (the rate Linux offers) is a reduced-blanking reconstruction (total 2640x1490).
    // 60 Hz trains at HBR, the others at HBR2; 180 Hz is the edge of HBR2 x4 (720 MHz at RGB8).
    {
        static const BC250_TARGET_TIMING kg271u[4]={
            {241500,2560,160,48,32,1440,41,3,5,0x1a},{483400,2560,160,48,32,1440,41,3,5,0x1a},
            {580080,2560,160,48,32,1440,41,3,5,0x1a},{708048,2560,80,8,32,1440,50,3,8,0x1a}};
        static const unsigned rate[4]={DP_LINK_BW_2_7,DP_LINK_BW_5_4,DP_LINK_BW_5_4,DP_LINK_BW_5_4};
        static const unsigned char acer[16]={0x12,DP_LINK_BW_5_4,0xc4,0x01};
        printf("Acer KG271U N3 (report DPCD: 1.2, HBR2 x4)\n");
        CHECK(Bc250DpMaxPixelClockBpc(acer,8u)==720000);
        for(i=0;i<4;++i) {
            r=admit(&kg271u[i],acer,1);
            CHECK(r.Rate==rate[i] && admitted(&r));
            CHECK(r.Plan.VStartup<kg271u[i].VBlank && r.Plan.DispClockKhz>=kg271u[i].PixelClockKhz);
        }
        // On the Lenovo's HBR x4 only the 60 Hz timing has a rate.
        for(i=0;i<4;++i)CHECK(Bc250DpFirstRate(lenovo,kg271u[i].PixelClockKhz)==(i?0u:DP_LINK_BW_2_7));
    }
    // Ultrawide & high-resolution single-pipe linear RGB 4:4:4 modes on DCN 2.01 (HBR3 x4 caps):
    // 5120x2160@60 CTA VIC 126 (742.5 MHz, HBR3), 5120x2160@60 CVT-RB2 (688.272 MHz, HBR2),
    // 5120x1440@120 CVT-RB2 (937.248 MHz, HBR3), 5120x2880@60 CVT-RB2 (918.840 MHz, HBR3),
    // and 7680x2160@60 CVT-RB2 (1027.114 MHz, HBR3).
    {
        static const BC250_TARGET_TIMING ultrawide[5]={
            {742500,5120,380,164,88,2160,90,8,10,0x1e},
            {688272,5120,80,8,32,2160,46,3,8,0x1a},
            {937248,5120,80,8,32,1440,62,3,8,0x1a},
            {918840,5120,80,8,32,2880,65,3,8,0x1a},
            {1027114,7680,80,8,32,2160,46,3,8,0x1a}};
        static const unsigned rate[5]={DP_LINK_BW_8_1,DP_LINK_BW_5_4,DP_LINK_BW_8_1,DP_LINK_BW_8_1,DP_LINK_BW_8_1};
        static const unsigned char hbr3[16]={0x14,DP_LINK_BW_8_1,0xc4,0x01};
        printf("Ultrawide single-pipe RGB 4:4:4 (model HBR3 x4 caps)\n");
        for(i=0;i<5;++i) {
            r=admit(&ultrawide[i],hbr3,1);
            CHECK(r.Rate==rate[i] && admitted(&r));
            CHECK(r.Plan.VStartup<ultrawide[i].VBlank && r.Plan.DispClockKhz>=ultrawide[i].PixelClockKhz);
        }
    }
    free(workspace);
    printf("mode_admit_test: %u checks, %u failures\n",checks,failures);
    return failures?1:0;
}
