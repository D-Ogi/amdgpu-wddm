/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// AMD DP MSA vectors and failure injection. MMIO and time are local models.
#include <stdio.h>
#include <string.h>
#include "../regs.generated.h"
#include "dcn_2_0_1_sh_mask.h"
#include "../../shim/bc250_dp_stream.h"
static unsigned checks,failures;
#define CHECK(x) do { ++checks;if(!(x)) {++failures;printf("FAIL %u: %s\n",(unsigned)__LINE__,#x);} } while(0)
#define REG(n) BC250_REG_DMU_##n
typedef struct MODEL { unsigned long reg[65536];unsigned access,failAt,after,writes,stuck,vblankStopped; } MODEL;
static MODEL model;
static long access(MODEL* m)
{ ++m->access;if(m->failAt && m->access>m->failAt)++m->after;return m->access==m->failAt?BC250_DISP_STATUS_DEVICE:0; }
static long Read(void* p,unsigned long r,unsigned long* v)
{ MODEL* m=p;long s=access(m);CHECK(r/4<65536);if(s>=0)*v=m->reg[r/4];return s; }
static long Write(void* p,unsigned long r,unsigned long v)
{
    MODEL* m=p;long s=access(m);CHECK(r/4<65536);
    if(s>=0) {
        if(r==REG(DP0_DP_STEER_FIFO) && (v&DP0_DP_STEER_FIFO__DP_STEER_FIFO_RESET_MASK))
            CHECK(!(m->reg[REG(DP0_DP_VID_STREAM_CNTL)/4]&DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_STATUS_MASK));
        if(r==REG(DP0_DP_VID_STREAM_CNTL)) {
            unsigned long prev=m->reg[r/4];
            unsigned long prevEnable=prev&DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_ENABLE_MASK;
            unsigned long prevDefer=Bc250DispGet(prev,DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_DIS_DEFER_MASK);
            unsigned long newDefer=Bc250DispGet(v,DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_DIS_DEFER_MASK);
            unsigned long newEnable=v&DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_ENABLE_MASK;
            // Two-write order invariant: DIS_DEFER must be written before ENABLE 1->0.
            CHECK(!(prevEnable && !newEnable && prevDefer!=0 && newDefer==0));
            if(!m->stuck) {
                unsigned long prevStatus=prev&DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_STATUS_MASK;
                unsigned long otg=m->reg[REG(OTG0_OTG_CONTROL)/4];
                unsigned otgRunning=!m->vblankStopped &&
                    (otg&OTG0_OTG_CONTROL__OTG_MASTER_EN_MASK) &&
                    (otg&OTG0_OTG_CONTROL__OTG_CURRENT_MASTER_EN_STATE_MASK);
                v&=~DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_STATUS_MASK;
                if(newEnable)
                    v|=DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_STATUS_MASK;
                else if(prevStatus && newDefer!=0 && !otgRunning)
                    v|=DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_STATUS_MASK;
            }
        }
        m->reg[r/4]=v;++m->writes;
    }
    return s;
}
static void Stall(void* p,unsigned long us) {(void)p;(void)us;}
static unsigned long field(unsigned long reg,unsigned long mask)
{ return Bc250DispGet(model.reg[reg/4],mask); }
#define F(r,f) field(REG(DP0_##r),DP0_##r##__##f##_MASK)
#define OTG_ACTIVE (OTG0_OTG_CONTROL__OTG_MASTER_EN_MASK|OTG0_OTG_CONTROL__OTG_CURRENT_MASTER_EN_STATE_MASK)
static const BC250_TARGET_TIMING hd={148500,1920,280,88,44,1080,45,4,5,0x1e};
static const BC250_TARGET_TIMING svga={40000,800,256,40,128,600,28,1,4,0x1e};
static long op(BC250_DISP_IO* io,unsigned n)
{
    if(n==0)return Bc250DpStreamProgram(io,&hd);
    if(n==1 || n==3 || n==4)return Bc250DpStreamBlank(io);
    return Bc250DpStreamUnblank(io,148500,10);
}
static void setup(unsigned op)
{
    memset(&model,0,sizeof(model));
    if(op==1) {
        model.reg[REG(OTG0_OTG_CONTROL)/4]=OTG_ACTIVE;
        model.reg[REG(DP0_DP_VID_STREAM_CNTL)/4]=
            DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_ENABLE_MASK|DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_STATUS_MASK;
    } else if(op==3) {
        // Active DP stream with OTG0 already stopped (no VBLANK will arrive).
        model.reg[REG(DP0_DP_VID_STREAM_CNTL)/4]=
            DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_ENABLE_MASK|DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_STATUS_MASK|
            Bc250DispField(DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_DIS_DEFER_MASK,2);
    } else if(op==4) {
        // ENABLE already cleared but STATUS stuck high under deferred blank.
        model.reg[REG(DP0_DP_VID_STREAM_CNTL)/4]=
            DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_STATUS_MASK|
            Bc250DispField(DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_DIS_DEFER_MASK,2);
    }
}
int main(void)
{
    BC250_DISP_IO io={0};unsigned n,i,total;BC250_TARGET_TIMING bad;
    io.Context=&model;io.Read=Read;io.Write=Write;io.Stall=Stall;io.BudgetUs=110000;
    model.reg[REG(OTG0_OTG_CONTROL)/4]=OTG_ACTIVE;
    CHECK(Bc250DpStreamProgram(&io,&hd)==0);
    CHECK(F(DP_MSA_TIMING_PARAM1,DP_MSA_HTOTAL)==2200 && F(DP_MSA_TIMING_PARAM1,DP_MSA_VTOTAL)==1125);
    CHECK(F(DP_MSA_TIMING_PARAM2,DP_MSA_HSTART)==192 && F(DP_MSA_TIMING_PARAM2,DP_MSA_VSTART)==41);
    CHECK(F(DP_MSA_TIMING_PARAM3,DP_MSA_HSYNCWIDTH)==44 && F(DP_MSA_TIMING_PARAM3,DP_MSA_VSYNCWIDTH)==5);
    CHECK(F(DP_MSA_TIMING_PARAM3,DP_MSA_HSYNCPOLARITY)==0 && F(DP_MSA_TIMING_PARAM3,DP_MSA_VSYNCPOLARITY)==0);
    CHECK(F(DP_MSA_TIMING_PARAM4,DP_MSA_HWIDTH)==1920 && F(DP_MSA_TIMING_PARAM4,DP_MSA_VHEIGHT)==1080);
    CHECK(F(DP_MSA_COLORIMETRY,DP_MSA_MISC0)==0x20);
    CHECK(F(DP_PIXEL_FORMAT,DP_COMPONENT_DEPTH)==1 && F(DP_PIXEL_FORMAT,DP_PIXEL_ENCODING)==0);
    CHECK(Bc250DpStreamUnblank(&io,148500,10)==0);
    CHECK(F(DP_VID_M,DP_VID_M)==18022 && F(DP_VID_N,DP_VID_N)==32768);
    CHECK(F(DP_VID_TIMING,DP_VID_M_N_GEN_EN)==1 && F(DP_VID_STREAM_CNTL,DP_VID_STREAM_ENABLE)==1);
    CHECK(io.StalledUs==100);
    total=model.writes;CHECK(Bc250DpStreamProgram(&io,&svga)==BC250_DISP_STATUS_BUSY && model.writes==total);
    CHECK(Bc250DpStreamBlank(&io)==0);
    CHECK(F(DP_VID_STREAM_CNTL,DP_VID_STREAM_DIS_DEFER)==2);
    CHECK(F(DP_VID_STREAM_CNTL,DP_VID_STREAM_ENABLE)==0 && F(DP_VID_STREAM_CNTL,DP_VID_STREAM_STATUS)==0 &&
          F(DP_STEER_FIFO,DP_STEER_FIFO_RESET)==1);
    CHECK(Bc250DpStreamProgram(&io,&svga)==0);
    CHECK(F(DP_MSA_TIMING_PARAM1,DP_MSA_HTOTAL)==1056 && F(DP_MSA_TIMING_PARAM1,DP_MSA_VTOTAL)==628);
    CHECK(Bc250DpStreamUnblank(&io,40000,6)==0 && F(DP_VID_M,DP_VID_M)==8090);
    // BD-139: HBR2 and HBR3. VID_M is 0x8000 x pixel / (rate x 27 MHz), rounded down (enc1_stream_encoder_dp_unblank).
    CHECK(Bc250DpStreamUnblank(&io,645100,20)==0 && F(DP_VID_M,DP_VID_M)==39145 && F(DP_VID_N,DP_VID_N)==32768);
    CHECK(Bc250DpStreamUnblank(&io,497750,20)==0 && F(DP_VID_M,DP_VID_M)==30204);
    CHECK(Bc250DpStreamUnblank(&io,1080000,30)==0 && F(DP_VID_M,DP_VID_M)==43690);
    // Already-blank stream: single read, zero writes, zero stalls.
    setup(0);io.StalledUs=0;
    CHECK(Bc250DpStreamBlank(&io)==0 && model.access==1 && model.writes==0 && io.StalledUs==0);
    // Negative control for the model: with OTG0 stopped, deferred DIS_DEFER=2 + ENABLE=0 leaves STATUS stuck at 1.
    setup(3);io.StalledUs=0;
    CHECK(Bc250DispUpdate(&io,REG(DP0_DP_VID_STREAM_CNTL),DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_ENABLE_MASK,0)==0);
    CHECK(F(DP_VID_STREAM_CNTL,DP_VID_STREAM_ENABLE)==0 && F(DP_VID_STREAM_CNTL,DP_VID_STREAM_STATUS)==1);
    CHECK(Bc250DpStreamProgram(&io,&svga)==BC250_DISP_STATUS_BUSY);
    // OTG0 stopped while DP stream is enabled: immediate disable (DIS_DEFER=0) clears STATUS and unblocks Program.
    setup(3);io.StalledUs=0;
    CHECK(Bc250DpStreamBlank(&io)==0);
    CHECK(F(DP_VID_STREAM_CNTL,DP_VID_STREAM_DIS_DEFER)==0 && F(DP_VID_STREAM_CNTL,DP_VID_STREAM_ENABLE)==0 &&
          F(DP_VID_STREAM_CNTL,DP_VID_STREAM_STATUS)==0 && F(DP_STEER_FIFO,DP_STEER_FIFO_RESET)==1);
    CHECK(Bc250DpStreamProgram(&io,&svga)==0);
    // OTG_MASTER_EN=1 with OTG_CURRENT_MASTER_EN_STATE=0 takes immediate disable directly.
    setup(3);model.reg[REG(OTG0_OTG_CONTROL)/4]=OTG0_OTG_CONTROL__OTG_MASTER_EN_MASK;io.StalledUs=0;
    CHECK(Bc250DpStreamBlank(&io)==0 && F(DP_VID_STREAM_CNTL,DP_VID_STREAM_DIS_DEFER)==0 &&
          F(DP_VID_STREAM_CNTL,DP_VID_STREAM_STATUS)==0 && F(DP_STEER_FIFO,DP_STEER_FIFO_RESET)==1);
    // OTG active bits set, but VBLANK is not ticking: enc1 times out after 100.2 ms and falls through to DIS_DEFER=0
    // within the same call.
    setup(1);model.vblankStopped=1;io.BudgetUs=200000;io.StalledUs=0;
    CHECK(Bc250DpStreamBlank(&io)==0 && F(DP_VID_STREAM_CNTL,DP_VID_STREAM_DIS_DEFER)==0 &&
          F(DP_VID_STREAM_CNTL,DP_VID_STREAM_STATUS)==0 && F(DP_STEER_FIFO,DP_STEER_FIFO_RESET)==1);
    CHECK(io.StalledUs==100200);
    CHECK(Bc250DpStreamProgram(&io,&svga)==0);
    // ENABLE=1 with STATUS=0 (enable transition before first VBLANK): both OTG-on and OTG-off blank cleanly.
    setup(0);model.reg[REG(OTG0_OTG_CONTROL)/4]=OTG_ACTIVE;
    model.reg[REG(DP0_DP_VID_STREAM_CNTL)/4]=DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_ENABLE_MASK;io.StalledUs=0;
    CHECK(Bc250DpStreamBlank(&io)==0 && F(DP_VID_STREAM_CNTL,DP_VID_STREAM_DIS_DEFER)==2 &&
          F(DP_VID_STREAM_CNTL,DP_VID_STREAM_ENABLE)==0 && F(DP_STEER_FIFO,DP_STEER_FIFO_RESET)==1);
    setup(0);model.reg[REG(DP0_DP_VID_STREAM_CNTL)/4]=DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_ENABLE_MASK;io.StalledUs=0;
    CHECK(Bc250DpStreamBlank(&io)==0 && F(DP_VID_STREAM_CNTL,DP_VID_STREAM_DIS_DEFER)==0 &&
          F(DP_VID_STREAM_CNTL,DP_VID_STREAM_ENABLE)==0 && F(DP_STEER_FIFO,DP_STEER_FIFO_RESET)==1);
    // ENABLE=0 with stuck STATUS=1 (both with OTG0 stopped and OTG0 running): immediate disable clears STATUS.
    setup(4);io.StalledUs=0;
    CHECK(Bc250DpStreamBlank(&io)==0 && F(DP_VID_STREAM_CNTL,DP_VID_STREAM_DIS_DEFER)==0 &&
          F(DP_VID_STREAM_CNTL,DP_VID_STREAM_STATUS)==0 && F(DP_STEER_FIFO,DP_STEER_FIFO_RESET)==1);
    CHECK(Bc250DpStreamProgram(&io,&svga)==0);
    setup(4);model.reg[REG(OTG0_OTG_CONTROL)/4]=OTG_ACTIVE;io.StalledUs=0;
    CHECK(Bc250DpStreamBlank(&io)==0 && F(DP_VID_STREAM_CNTL,DP_VID_STREAM_DIS_DEFER)==0 &&
          F(DP_VID_STREAM_CNTL,DP_VID_STREAM_STATUS)==0 && F(DP_STEER_FIFO,DP_STEER_FIFO_RESET)==1);
    io.BudgetUs=110000;
    for(n=0;n<5;++n) {
        setup(n);io.StalledUs=0;CHECK(op(&io,n)==0);total=model.access;
        for(i=1;i<=total;++i) {
            setup(n);io.StalledUs=0;model.failAt=i;
            CHECK(op(&io,n)==BC250_DISP_STATUS_DEVICE);
            CHECK(model.access==i && !model.after);
        }
    }
    // Immediate-disable path timeout (5 ms bound) with ample budget returns TIMEOUT and leaves DP_STEER_FIFO clear.
    setup(3);model.stuck=1;io.BudgetUs=100000;io.StalledUs=0;
    CHECK(Bc250DpStreamBlank(&io)==BC250_DISP_STATUS_TIMEOUT && io.StalledUs==5000);
    CHECK(!F(DP_STEER_FIFO,DP_STEER_FIFO_RESET));
    setup(1);model.stuck=1;io.BudgetUs=30;io.StalledUs=0;
    CHECK(Bc250DpStreamBlank(&io)==BC250_DISP_STATUS_BUDGET && io.StalledUs==30);
    CHECK(!F(DP_STEER_FIFO,DP_STEER_FIFO_RESET));
    setup(3);model.stuck=1;io.BudgetUs=30;io.StalledUs=0;
    CHECK(Bc250DpStreamBlank(&io)==BC250_DISP_STATUS_BUDGET && io.StalledUs==30);
    CHECK(!F(DP_STEER_FIFO,DP_STEER_FIFO_RESET));
    setup(0);io.BudgetUs=99;io.StalledUs=0;
    CHECK(Bc250DpStreamUnblank(&io,148500,10)==BC250_DISP_STATUS_BUDGET);
    CHECK(!F(DP_VID_STREAM_CNTL,DP_VID_STREAM_ENABLE));
    setup(0);bad=hd;bad.Flags|=0x80;CHECK(Bc250DpStreamProgram(&io,&bad)==BC250_DISP_STATUS_INVALID && !model.access);
    CHECK(Bc250DpStreamUnblank(&io,148500,21)==BC250_DISP_STATUS_INVALID && !model.access);
    CHECK(Bc250DpStreamUnblank(&io,1080001,30)==BC250_DISP_STATUS_INVALID && !model.access);
    CHECK(Bc250DpStreamUnblank(&io,24999,6)==BC250_DISP_STATUS_INVALID && !model.access);
    // Wave D1a: 10 bpc BT.2020 RGB + VSC SDP stream attributes and audio-preserving GSP0/GSP3 packets.
    {
        BC250_HDR_PACKET vsc,drm;
        unsigned long audioBits=DP0_DP_SEC_CNTL__DP_SEC_STREAM_ENABLE_MASK|
            DP0_DP_SEC_CNTL__DP_SEC_ASP_ENABLE_MASK|DP0_DP_SEC_CNTL__DP_SEC_ATP_ENABLE_MASK|
            DP0_DP_SEC_CNTL__DP_SEC_AIP_ENABLE_MASK|DP0_DP_SEC_CNTL__DP_SEC_ACM_ENABLE_MASK;
        const uint32_t pwrSibling=0x6DB6C000ul|DIO_MEM_PWR_CTRL__I2C_LIGHT_SLEEP_FORCE_MASK;
        unsigned failAt,totalOps;
        setup(0);io.BudgetUs=110000;io.StalledUs=0;
        CHECK(Bc250DpStreamProgramEx(&io,&hd,10u,1,1)==0);
        CHECK(F(DP_PIXEL_FORMAT,DP_COMPONENT_DEPTH)==2 && F(DP_PIXEL_FORMAT,DP_PIXEL_ENCODING)==0);
        CHECK(F(DP_MSA_COLORIMETRY,DP_MSA_MISC0)==0x40ul);
        CHECK((model.reg[REG(DP0_DP_MSA_MISC)/4]&0x40ul)!=0ul);
        // Reprogramming with useVscSdp=0 clears DP_MSA_MISC bit 6 (MISC1 VSC SDP indicator).
        CHECK(Bc250DpStreamProgramEx(&io,&hd,8u,0,0)==0);
        CHECK(F(DP_PIXEL_FORMAT,DP_COMPONENT_DEPTH)==1 && F(DP_MSA_COLORIMETRY,DP_MSA_MISC0)==0x20ul);
        CHECK((model.reg[REG(DP0_DP_MSA_MISC)/4]&0x40ul)==0ul);
        // Invalid bpc or BT.2020 without VSC SDP refused before MMIO.
        setup(0);CHECK(Bc250DpStreamProgramEx(&io,&hd,12u,0,0)==BC250_DISP_STATUS_INVALID && !model.access);
        setup(0);CHECK(Bc250DpStreamProgramEx(&io,&hd,10u,1,0)==BC250_DISP_STATUS_INVALID && !model.access);
        // GSP0 (VSC) and GSP3 (DRM) write AFMT RAM, preserve sibling DIO_MEM_PWR_CTRL bits and DP audio bits.
        CHECK(Bc250HdrBuildDpVscSdp(10u,BC250_WIRE_COLOR_BT2020_RGB,0,&vsc)==1);
        CHECK(Bc250HdrBuildDpDrmSdp(BC250_HDR_EOTF_PQ,NULL,&drm)==1);
        setup(0);model.reg[REG(DIO_MEM_PWR_CTRL)/4]=pwrSibling|DIO_MEM_PWR_CTRL__HDMI0_MEM_PWR_FORCE_MASK;
        model.reg[REG(DP0_DP_SEC_CNTL)/4]=audioBits;
        CHECK(Bc250DpInfoPacketWrite(&io,BC250_DP_GSP_VSC,&vsc)==0);
        CHECK(model.reg[REG(DIO_MEM_PWR_CTRL)/4]==pwrSibling);
        CHECK((model.reg[REG(DIG0_AFMT_CNTL)/4]&DIG0_AFMT_CNTL__AFMT_AUDIO_CLOCK_EN_MASK)!=0ul);
        CHECK(field(REG(DIG0_AFMT_VBI_PACKET_CONTROL),DIG0_AFMT_VBI_PACKET_CONTROL__AFMT_GENERIC_INDEX_MASK)==0ul);
        CHECK((model.reg[REG(DIG0_AFMT_VBI_PACKET_CONTROL)/4]&DIG0_AFMT_VBI_PACKET_CONTROL__AFMT_GENERIC_CONFLICT_CLR_MASK)==0ul);
        CHECK(model.reg[REG(DIG0_AFMT_GENERIC_HDR)/4]==0x13050700ul);
        CHECK(model.reg[REG(DIG0_AFMT_GENERIC_4)/4]==0x00000206ul);
        CHECK(model.reg[REG(DIG0_AFMT_VBI_PACKET_CONTROL1)/4]==DIG0_AFMT_VBI_PACKET_CONTROL1__AFMT_GENERIC0_IMMEDIATE_UPDATE_MASK);
        CHECK((model.reg[REG(DP0_DP_SEC_CNTL)/4]&(audioBits|DP0_DP_SEC_CNTL__DP_SEC_GSP0_ENABLE_MASK))==
              (audioBits|DP0_DP_SEC_CNTL__DP_SEC_GSP0_ENABLE_MASK));
        CHECK(Bc250DpInfoPacketWrite(&io,BC250_DP_GSP_HDR_DRM,&drm)==0);
        CHECK(field(REG(DIG0_AFMT_VBI_PACKET_CONTROL),DIG0_AFMT_VBI_PACKET_CONTROL__AFMT_GENERIC_INDEX_MASK)==3ul);
        CHECK(model.reg[REG(DIG0_AFMT_GENERIC_HDR)/4]==0x4C1D8700ul);
        CHECK(model.reg[REG(DIG0_AFMT_GENERIC_0)/4]==0x00021A01ul);
        CHECK(model.reg[REG(DIG0_AFMT_GENERIC_1)/4]==0x39088A48ul);
        CHECK(model.reg[REG(DIG0_AFMT_GENERIC_2)/4]==0x9BAA2134ul);
        CHECK(model.reg[REG(DIG0_AFMT_GENERIC_3)/4]==0x08FC1996ul);
        CHECK(model.reg[REG(DIG0_AFMT_GENERIC_4)/4]==0x40423D13ul);
        CHECK(model.reg[REG(DIG0_AFMT_GENERIC_5)/4]==0x000003E8ul);
        CHECK(model.reg[REG(DIG0_AFMT_GENERIC_6)/4]==0x01F403E8ul);
        CHECK(model.reg[REG(DIG0_AFMT_GENERIC_7)/4]==0x00000000ul);
        CHECK(model.reg[REG(DIG0_AFMT_VBI_PACKET_CONTROL1)/4]==DIG0_AFMT_VBI_PACKET_CONTROL1__AFMT_GENERIC3_IMMEDIATE_UPDATE_MASK);
        CHECK((model.reg[REG(DP0_DP_SEC_CNTL)/4]&(audioBits|DP0_DP_SEC_CNTL__DP_SEC_GSP0_ENABLE_MASK|DP0_DP_SEC_CNTL__DP_SEC_GSP3_ENABLE_MASK))==
              (audioBits|DP0_DP_SEC_CNTL__DP_SEC_GSP0_ENABLE_MASK|DP0_DP_SEC_CNTL__DP_SEC_GSP3_ENABLE_MASK));
        // Stopping GSP0+GSP3 while audio is active preserves ALL audio bits AND DP_SEC_STREAM_ENABLE.
        CHECK(Bc250DpInfoPacketsStop(&io,BC250_DP_GSP_MASK_VSC|BC250_DP_GSP_MASK_HDR_DRM)==0);
        CHECK(model.reg[REG(DP0_DP_SEC_CNTL)/4]==audioBits);
        // Stopping GSP0+GSP3 with no audio clears DP_SEC_STREAM_ENABLE cleanly.
        model.reg[REG(DP0_DP_SEC_CNTL)/4]=DP0_DP_SEC_CNTL__DP_SEC_STREAM_ENABLE_MASK|
            DP0_DP_SEC_CNTL__DP_SEC_GSP0_ENABLE_MASK|DP0_DP_SEC_CNTL__DP_SEC_GSP3_ENABLE_MASK;
        CHECK(Bc250DpInfoPacketsStop(&io,BC250_DP_GSP_MASK_VSC)==0);
        CHECK(model.reg[REG(DP0_DP_SEC_CNTL)/4]==(DP0_DP_SEC_CNTL__DP_SEC_STREAM_ENABLE_MASK|DP0_DP_SEC_CNTL__DP_SEC_GSP3_ENABLE_MASK));
        CHECK(Bc250DpInfoPacketsStop(&io,BC250_DP_GSP_MASK_HDR_DRM)==0);
        CHECK(model.reg[REG(DP0_DP_SEC_CNTL)/4]==0ul);
        // Fault injection across every MMIO access of ProgramEx, InfoPacketWrite, and InfoPacketsStop.
        setup(0);CHECK(Bc250DpStreamProgramEx(&io,&hd,10u,1,1)==0);totalOps=model.access;
        for(failAt=1;failAt<=totalOps;++failAt) {
            setup(0);model.failAt=failAt;
            CHECK(Bc250DpStreamProgramEx(&io,&hd,10u,1,1)==BC250_DISP_STATUS_DEVICE && !model.after);
        }
        setup(0);CHECK(Bc250DpInfoPacketWrite(&io,BC250_DP_GSP_VSC,&vsc)==0);totalOps=model.access;
        for(failAt=1;failAt<=totalOps;++failAt) {
            setup(0);model.failAt=failAt;
            CHECK(Bc250DpInfoPacketWrite(&io,BC250_DP_GSP_VSC,&vsc)==BC250_DISP_STATUS_DEVICE && !model.after);
        }
        setup(0);model.reg[REG(DP0_DP_SEC_CNTL)/4]=DP0_DP_SEC_CNTL__DP_SEC_STREAM_ENABLE_MASK|DP0_DP_SEC_CNTL__DP_SEC_GSP0_ENABLE_MASK;
        CHECK(Bc250DpInfoPacketsStop(&io,BC250_DP_GSP_MASK_VSC)==0);totalOps=model.access;
        for(failAt=1;failAt<=totalOps;++failAt) {
            setup(0);model.reg[REG(DP0_DP_SEC_CNTL)/4]=DP0_DP_SEC_CNTL__DP_SEC_STREAM_ENABLE_MASK|DP0_DP_SEC_CNTL__DP_SEC_GSP0_ENABLE_MASK;
            model.failAt=failAt;
            CHECK(Bc250DpInfoPacketsStop(&io,BC250_DP_GSP_MASK_VSC)==BC250_DISP_STATUS_DEVICE && !model.after);
        }
        // Conflict timeout and invalid slot/mask refusal.
        setup(0);model.reg[REG(DIG0_AFMT_VBI_PACKET_CONTROL)/4]=DIG0_AFMT_VBI_PACKET_CONTROL__AFMT_GENERIC_CONFLICT_MASK;
        CHECK(Bc250DpInfoPacketWrite(&io,BC250_DP_GSP_VSC,&vsc)==BC250_DISP_STATUS_TIMEOUT && io.StalledUs==500);
        CHECK(model.reg[REG(DP0_DP_SEC_CNTL)/4]==0ul);
        setup(0);CHECK(Bc250DpInfoPacketWrite(&io,1u,&vsc)==BC250_DISP_STATUS_INVALID && !model.access);
        CHECK(Bc250DpInfoPacketWrite(&io,BC250_DP_GSP_VSC,NULL)==BC250_DISP_STATUS_INVALID && !model.access);
        CHECK(Bc250DpInfoPacketsStop(&io,0u)==BC250_DISP_STATUS_INVALID && !model.access);
        CHECK(Bc250DpInfoPacketsStop(&io,1u<<1)==BC250_DISP_STATUS_INVALID && !model.access);
        CHECK(Bc250DpInfoPacketsStop(&io,1u<<4)==BC250_DISP_STATUS_INVALID && !model.access);

        // Wave D2b: GSP2 (FreeSync SPD) and GSP5 (Adaptive-Sync SDP) coexist with GSP0/GSP3 and DP audio.
        setup(0);
        model.reg[REG(DP0_DP_SEC_CNTL)/4]=audioBits|DP0_DP_SEC_CNTL__DP_SEC_GSP0_ENABLE_MASK|DP0_DP_SEC_CNTL__DP_SEC_GSP3_ENABLE_MASK;
        CHECK(Bc250DpInfoPacketWrite(&io,BC250_DP_GSP_SPD,&vsc)==0);
        CHECK(field(REG(DIG0_AFMT_VBI_PACKET_CONTROL),DIG0_AFMT_VBI_PACKET_CONTROL__AFMT_GENERIC_INDEX_MASK)==2ul);
        CHECK(model.reg[REG(DIG0_AFMT_VBI_PACKET_CONTROL1)/4]==DIG0_AFMT_VBI_PACKET_CONTROL1__AFMT_GENERIC2_IMMEDIATE_UPDATE_MASK);
        CHECK((model.reg[REG(DP0_DP_SEC_CNTL)/4]&DP0_DP_SEC_CNTL__DP_SEC_GSP2_ENABLE_MASK)!=0ul);
        CHECK(Bc250DpInfoPacketWrite(&io,BC250_DP_GSP_ADAPTIVE_SYNC,&drm)==0);
        CHECK(field(REG(DIG0_AFMT_VBI_PACKET_CONTROL),DIG0_AFMT_VBI_PACKET_CONTROL__AFMT_GENERIC_INDEX_MASK)==5ul);
        CHECK(model.reg[REG(DIG0_AFMT_VBI_PACKET_CONTROL1)/4]==DIG0_AFMT_VBI_PACKET_CONTROL1__AFMT_GENERIC5_IMMEDIATE_UPDATE_MASK);
        CHECK((model.reg[REG(DP0_DP_SEC_CNTL)/4]&(audioBits|DP0_DP_SEC_CNTL__DP_SEC_GSP0_ENABLE_MASK|
              DP0_DP_SEC_CNTL__DP_SEC_GSP2_ENABLE_MASK|DP0_DP_SEC_CNTL__DP_SEC_GSP3_ENABLE_MASK|
              DP0_DP_SEC_CNTL__DP_SEC_GSP5_ENABLE_MASK))==
              (audioBits|DP0_DP_SEC_CNTL__DP_SEC_GSP0_ENABLE_MASK|DP0_DP_SEC_CNTL__DP_SEC_GSP2_ENABLE_MASK|
               DP0_DP_SEC_CNTL__DP_SEC_GSP3_ENABLE_MASK|DP0_DP_SEC_CNTL__DP_SEC_GSP5_ENABLE_MASK));
        // Stopping GSP2+GSP5 leaves audio + GSP0 + GSP3 untouched.
        CHECK(Bc250DpInfoPacketsStop(&io,BC250_DP_GSP_MASK_SPD|BC250_DP_GSP_MASK_ADAPTIVE_SYNC)==0);
        CHECK(model.reg[REG(DP0_DP_SEC_CNTL)/4]==(audioBits|DP0_DP_SEC_CNTL__DP_SEC_GSP0_ENABLE_MASK|DP0_DP_SEC_CNTL__DP_SEC_GSP3_ENABLE_MASK));
        // Stopping all 4 GSP slots without audio clears DP_SEC_STREAM_ENABLE cleanly.
        model.reg[REG(DP0_DP_SEC_CNTL)/4]=DP0_DP_SEC_CNTL__DP_SEC_STREAM_ENABLE_MASK|
            DP0_DP_SEC_CNTL__DP_SEC_GSP0_ENABLE_MASK|DP0_DP_SEC_CNTL__DP_SEC_GSP2_ENABLE_MASK|
            DP0_DP_SEC_CNTL__DP_SEC_GSP3_ENABLE_MASK|DP0_DP_SEC_CNTL__DP_SEC_GSP5_ENABLE_MASK;
        CHECK(Bc250DpInfoPacketsStop(&io,BC250_DP_GSP_MASK_ALL)==0);
        CHECK(model.reg[REG(DP0_DP_SEC_CNTL)/4]==0ul);
    }
    printf("dp_stream_test: %u checks, %u failures\n",checks,failures);
    return failures?1:0;
}
