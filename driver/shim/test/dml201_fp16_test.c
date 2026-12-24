/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* BD-407: the display plan of a 64-bit plane (dm_444_64) next to the 32-bit plan of the same timing.
 * CPU only. A plan here is a computed result of the AMD code: it is no hardware admission, and it says
 * nothing about a lab unit. */
#include "../bc250_dml201.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned int checks,failures;
#define CHECK(x) do {++checks;if(!(x)){++failures;printf("FAIL line %u: %s\n",__LINE__,#x);}} while(0)

/* The numbers of a plan that the tables below hold. */
typedef struct NUMBERS {
    unsigned int Voltage,VStartup,VReady,VUpdateOffset,VUpdateWidth;
    unsigned int DispKhz,DppKhz,DcfKhz,PState,UrgentNs,DramChangeNs;
    unsigned int Chunk,MinChunk,DpteGroup,SwathHeight,PteRowLinear;
    unsigned int LineDelivery,LineDeliveryPre,ReqDelivery,ReqDeliveryPre,MinTtuVblank,DstYPrefetch;
    unsigned int DcfDeepSleepKhz;
} NUMBERS;

static NUMBERS numbers(const BC250_DML201_PLAN *p)
{
    NUMBERS n;
    memset(&n,0,sizeof(n));
    n.Voltage=p->VoltageLevel;n.VStartup=p->VStartup;n.VReady=p->VReady;
    n.VUpdateOffset=p->VUpdateOffset;n.VUpdateWidth=p->VUpdateWidth;
    n.DispKhz=p->DispClockKhz;n.DppKhz=p->DppClockKhz;n.DcfKhz=p->DcfClockKhz;
    n.PState=p->PStateSupported;n.UrgentNs=p->Watermarks[0].UrgentNs;
    n.DramChangeNs=p->Watermarks[0].DramClockChangeNs;
    n.Chunk=p->Rq.rq_regs_l.chunk_size;n.MinChunk=p->Rq.rq_regs_l.min_chunk_size;
    n.DpteGroup=p->Rq.rq_regs_l.dpte_group_size;n.SwathHeight=p->Rq.rq_regs_l.swath_height;
    n.PteRowLinear=p->Rq.rq_regs_l.pte_row_height_linear;
    n.LineDelivery=p->Dlg.refcyc_per_line_delivery_l;n.LineDeliveryPre=p->Dlg.refcyc_per_line_delivery_pre_l;
    n.ReqDelivery=p->Ttu.refcyc_per_req_delivery_l;n.ReqDeliveryPre=p->Ttu.refcyc_per_req_delivery_pre_l;
    n.MinTtuVblank=p->Ttu.min_ttu_vblank;n.DstYPrefetch=p->Dlg.dst_y_prefetch;
    n.DcfDeepSleepKhz=p->DcfDeepSleepKhz;
    return n;
}

/* FNV-1a over every pre-diagnostic byte of a plan (up to DispClkDid): the whole core plan as one number,
 * preserving bit-exact identity against ca95cf88e after trailing diagnostic fields were appended. */
static unsigned long long digest(const BC250_DML201_PLAN *p)
{
    const unsigned char *b=(const unsigned char*)p;
    unsigned long long h=1469598103934665603ull;
    size_t n;
    for(n=0;n<offsetof(BC250_DML201_PLAN,DispClkDid);++n) {h^=b[n];h*=1099511628211ull;}
    return h;
}

static void row(const char *name,const char *format,int status,const BC250_DML201_PLAN *p)
{
    const NUMBERS n=numbers(p);
    printf("%s %s status=%d valid=%u {%u,%u,%u,%u,%u, %u,%u,%u,%u,%u,%u, %u,%u,%u,%u,%u, %u,%u,%u,%u,%u,%u, %u} "
        "digest 0x%016llxull\n",
        name,format,status,p->Valid,n.Voltage,n.VStartup,n.VReady,n.VUpdateOffset,n.VUpdateWidth,
        n.DispKhz,n.DppKhz,n.DcfKhz,n.PState,n.UrgentNs,n.DramChangeNs,
        n.Chunk,n.MinChunk,n.DpteGroup,n.SwathHeight,n.PteRowLinear,
        n.LineDelivery,n.LineDeliveryPre,n.ReqDelivery,n.ReqDeliveryPre,n.MinTtuVblank,n.DstYPrefetch,
        n.DcfDeepSleepKhz,digest(p));
}

typedef struct CASE {
    const char *Name;
    unsigned int HActive,HTotal,HFrontPorch,HSyncWidth,VActive,VTotal,VFrontPorch,VSyncWidth,PixelClockKhz,Output;
    NUMBERS Rgb32,Rgb64;
    /* 1 when the 64-bit plan has the VSTARTUP and the VUPDATE offset of the 32-bit plan. A live update of a
     * running OTG can change neither (Bc250OptcGlobalSyncLocked), so 0 names a timing whose 64-bit plan
     * needs a full program of the pipe. */
    unsigned int SyncSame;
    /* digest() of the whole 32-bit plan, printed by the adapter of ca95cf88e: every byte of the plan of an
     * input that names no format is the byte that the adapter gave before it had SourceFormat. */
    unsigned long long Rgb32Digest;
} CASE;

/* 1920x1080 at 60 Hz is the CEA timing of dml201_test.c. 1920x1200 at 60 Hz is the CVT reduced-blanking timing
 * of the lab's DisplayPort monitor (dml201_test.c, BD-223). 1920x1080 at 75 Hz has the totals and the clock of
 * the second lab monitor (connector_link_test.c: 174500 kHz, 2080 by 1119), with CVT reduced-blanking porches,
 * which are a fixture and not a read of that monitor. 2560x1440 at 60 Hz is the largest timing of
 * dml201_test.c, for the margin above the lab monitors.
 *
 * Rgb32 is the plan of the adapter before it had SourceFormat: the rows were printed by this test over
 * bc250_dml201.c of ca95cf88e, with only the new field in the header. They are what "zero is today's value"
 * means in numbers. Rgb64 is the output of the AMD code for dm_444_64, kept here so that a change of it is
 * seen; it is not a measurement of any hardware. */
static const CASE g_Cases[]={
    {"1920x1080@60",1920,2200,88,44,1080,1125,4,5,148500,BC250_DML201_HDMI,
     {0,20,340,550,255, 150435,148946,1000000,1,5360,280360, 3,3,5,0,4, 620,319,20500,10219,12370,8, 10210},
     {0,20,195,550,153, 150435,148946,1000000,1,5360,255360, 3,3,5,0,4, 620,314,10418,5193,12313,9, 20419},1,
     0x52ef6f198b682848ull},
    {"1920x1200@60",1920,2080,48,32,1200,1235,3,6,154000,BC250_DML201_DP,
     {0,22,340,520,255, 156007,154462,1000000,1,5360,280360, 3,3,5,0,4, 598,308,19767,9854,12366,10, 10588},
     {0,22,195,520,153, 156007,154462,1000000,1,5360,255360, 3,3,5,0,4, 598,303,10045,5007,12311,10, 21175},1,
     0x447954d6c20b2fedull},
    {"1920x1080@75",1920,2080,48,32,1080,1119,3,5,174500,BC250_DML201_HDMI,
     {0,24,340,520,255, 176774,175024,1000000,1,5360,280360, 3,3,5,0,4, 528,272,17445,8696,12353,8, 11997},
     {0,24,195,520,153, 176774,175024,1000000,1,5360,255360, 3,3,5,0,4, 528,267,8865,4419,12305,8, 23994},1,
     0x0cae3c70ccf2dc5eull},
    {"2560x1440@60",2560,2720,48,32,1440,1481,3,5,241500,BC250_DML201_DP,
     {0,26,340,680,255, 244647,242225,1000000,1,5360,255360, 3,3,5,0,4, 508,259,12708,6335,12326,11, 16604},
     {0,25,195,680,153, 244647,242225,1000000,1,5360,255360, 3,3,5,0,4, 508,256,6432,3206,12291,8, 33207},0,
     0x8045e57487122342ull},
};
#define CASES (sizeof(g_Cases)/sizeof(g_Cases[0]))

static BC250_DML201_INPUT input(const CASE *c)
{
    BC250_DML201_INPUT i;
    memset(&i,0,sizeof(i));
    i.HActive=c->HActive;i.HTotal=c->HTotal;i.HFrontPorch=c->HFrontPorch;i.HSyncWidth=c->HSyncWidth;
    i.VActive=c->VActive;i.VTotal=c->VTotal;i.VFrontPorch=c->VFrontPorch;i.VSyncWidth=c->VSyncWidth;
    i.PixelClockKhz=c->PixelClockKhz;i.PitchPixels=c->HActive;i.Output=c->Output;
    i.DpLanes=4;i.CursorWidth=64;i.DchubRefClockKhz=48000;i.DentistVcoKhz=3000000;
    return i;
}

int main(void)
{
    const size_t size=Bc250Dml201WorkspaceSize();
    void *workspace=malloc(size);
    unsigned int k;
    CHECK(workspace!=NULL);if(!workspace)return 1;
    for(k=0;k<CASES;++k) {
        BC250_DML201_INPUT i=input(&g_Cases[k]),named;
        BC250_DML201_PLAN rgb32,rgb64,again;
        int status;
        status=Bc250Dml201Plan(&i,workspace,size,&rgb32);
        row(g_Cases[k].Name,"rgb32",status,&rgb32);
        CHECK(status==BC250_DML201_OK);CHECK(rgb32.Valid==1);CHECK(rgb32.Assertions==0);
        { const NUMBERS n=numbers(&rgb32);CHECK(!memcmp(&n,&g_Cases[k].Rgb32,sizeof(n))); }
        CHECK(digest(&rgb32)==g_Cases[k].Rgb32Digest);
        /* The plan does not depend on bytes that the input does not have: the same input gives it again. */
        named=i;named.SourceFormat=BC250_DML201_SOURCE_RGB32;
        CHECK(Bc250Dml201Plan(&named,workspace,size,&again)==BC250_DML201_OK);
        CHECK(!memcmp(&rgb32,&again,sizeof(rgb32)));
        i.SourceFormat=BC250_DML201_SOURCE_RGB64;
        status=Bc250Dml201Plan(&i,workspace,size,&rgb64);
        row(g_Cases[k].Name,"rgb64",status,&rgb64);
        CHECK(status==BC250_DML201_OK);CHECK(rgb64.Valid==1);CHECK(rgb64.Assertions==0);
        { const NUMBERS n=numbers(&rgb64);CHECK(!memcmp(&n,&g_Cases[k].Rgb64,sizeof(n))); }
        /* A 256-byte request holds 32 pixels of 8 bytes and 64 pixels of 4 bytes, so a line of the 64-bit
         * surface has twice the requests and each one has about half the time (within 5 percent). */
        CHECK(rgb64.Ttu.refcyc_per_req_delivery_l<rgb32.Ttu.refcyc_per_req_delivery_l);
        CHECK(rgb64.Ttu.refcyc_per_req_delivery_l*2u>=rgb32.Ttu.refcyc_per_req_delivery_l);
        CHECK(rgb64.Ttu.refcyc_per_req_delivery_l*2u<=rgb32.Ttu.refcyc_per_req_delivery_l+
              rgb32.Ttu.refcyc_per_req_delivery_l/20u);
        /* The line time, the request sizes and the clocks do not depend on the storage. */
        CHECK(rgb64.Dlg.refcyc_per_htotal==rgb32.Dlg.refcyc_per_htotal);
        CHECK(rgb64.Dlg.refcyc_per_line_delivery_l==rgb32.Dlg.refcyc_per_line_delivery_l);
        CHECK(!memcmp(&rgb64.Rq,&rgb32.Rq,sizeof(rgb32.Rq)));
        CHECK(rgb64.VoltageLevel==rgb32.VoltageLevel);
        CHECK(rgb64.DispClockKhz==rgb32.DispClockKhz);CHECK(rgb64.DppClockKhz==rgb32.DppClockKhz);
        CHECK(rgb64.DcfClockKhz==rgb32.DcfClockKhz);CHECK(rgb64.PStateSupported==rgb32.PStateSupported);
        /* The margin for a DRAM clock change does not grow, and the urgent watermark stays. */
        CHECK(rgb64.Watermarks[0].DramClockChangeNs<=rgb32.Watermarks[0].DramClockChangeNs);
        CHECK(rgb64.Watermarks[0].UrgentNs==rgb32.Watermarks[0].UrgentNs);
        /* The global sync: what a live update can carry (SyncSame). VREADY and the VUPDATE width change. */
        CHECK(rgb64.VUpdateOffset==rgb32.VUpdateOffset);
        CHECK((rgb64.VStartup==rgb32.VStartup)==(g_Cases[k].SyncSame!=0));
        CHECK(rgb64.VReady<rgb32.VReady);CHECK(rgb64.VUpdateWidth<rgb32.VUpdateWidth);
        /* The cause of both: the deep-sleep DCFCLK that the plan asks for is twice as high (the pipe reads
         * twice the bytes), and VREADY and the VUPDATE width are counts of that clock's periods
         * (CalculatePrefetchSchedule, display_mode_vba_20.c). */
        CHECK(rgb64.DcfDeepSleepKhz>=2u*rgb32.DcfDeepSleepKhz-1u);
        CHECK(rgb64.DcfDeepSleepKhz<=2u*rgb32.DcfDeepSleepKhz);
        CHECK(Bc250Dml201Plan(&i,workspace,size,&again)==BC250_DML201_OK);
        CHECK(!memcmp(&rgb64,&again,sizeof(rgb64)));
    }
    {
        /* The pitch. A row of a scan-out surface is a whole number of 256-byte blocks
         * (bc250_scanout_primary_pitch, driver/contract/bc250_scanout_primary.h), and a block is 64 pixels of
         * 4 bytes or 32 pixels of 8. The widths are the source mode widths that a monitor can give. */
        static const unsigned int widths[]={640,800,1024,1280,1366,1440,1600,1680,1920,2560};
        BC250_DML201_PLAN plan;
        BC250_DML201_INPUT i,bad;
        for(k=0;k<sizeof(widths)/sizeof(widths[0]);++k) {
            const unsigned int w=widths[k],lines=w*9u/16u;
            memset(&i,0,sizeof(i));
            i.HActive=w;i.HTotal=w+160;i.HFrontPorch=48;i.HSyncWidth=32;
            i.VActive=lines;i.VTotal=lines+45;i.VFrontPorch=3;i.VSyncWidth=5;
            i.PixelClockKhz=i.HTotal*i.VTotal*60u/1000u;i.Output=BC250_DML201_DP;i.DpLanes=4;
            i.DchubRefClockKhz=48000;i.DentistVcoKhz=3000000;
            i.PitchPixels=((w*4u+255u)&~255u)/4u;
            CHECK((i.PitchPixels&63u)==0);
            CHECK(Bc250Dml201Plan(&i,workspace,size,&plan)==BC250_DML201_OK);
            i.SourceFormat=BC250_DML201_SOURCE_RGB64;i.PitchPixels=((w*8u+255u)&~255u)/8u;
            CHECK((i.PitchPixels&31u)==0);
            CHECK(Bc250Dml201Plan(&i,workspace,size,&plan)==BC250_DML201_OK);
            printf("pitch width=%u rgb64 pitch=%u pixels, a multiple of 64: %u\n",w,i.PitchPixels,
                (i.PitchPixels&63u)==0);
            /* The same pitch is not a row of 4-byte pixels when it is not a multiple of 64. */
            bad=i;bad.SourceFormat=BC250_DML201_SOURCE_RGB32;
            CHECK((Bc250Dml201Plan(&bad,workspace,size,&plan)==BC250_DML201_INVALID)==((i.PitchPixels&63u)!=0));
            /* Half a block more is no row at 8 bytes a pixel, and less than the width is none at all. */
            bad=i;bad.PitchPixels+=16u;
            CHECK(Bc250Dml201Plan(&bad,workspace,size,&plan)==BC250_DML201_INVALID);CHECK(!plan.Valid);
            bad=i;bad.PitchPixels=(w-1u)&~31u;
            CHECK(Bc250Dml201Plan(&bad,workspace,size,&plan)==BC250_DML201_INVALID);
        }
        /* A format that the adapter does not know. */
        bad=i;bad.SourceFormat=BC250_DML201_SOURCE_RGB64+1;
        CHECK(Bc250Dml201Plan(&bad,workspace,size,&plan)==BC250_DML201_INVALID);CHECK(!plan.Valid);
        bad=i;bad.SourceFormat=0xffffffffu;
        CHECK(Bc250Dml201Plan(&bad,workspace,size,&plan)==BC250_DML201_INVALID);
    }
    free(workspace);
    printf("dml201_fp16: %u checks, %u failures; no hardware admission\n",checks,failures);
    return failures?1:0;
}
