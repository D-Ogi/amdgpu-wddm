/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: MIT AND PolyForm-Noncommercial-1.0.0 */
// PROVENANCE: AMD DC (MIT), Linux 7d0a66e4, dcn10 DP stream methods used by DCN201.
#include "bc250_dp_stream.h"
#include "bc250_optc.h"
#include "bc250_dp_train.h"
#include "bc250_atom_types.h"
#include "../kmd/regs.generated.h"
#include "dcn_2_0_1_sh_mask.h"
#include <stdarg.h>
#include <string.h>
#if defined(BC250_SHIM_KERNEL)
typedef unsigned char bool;
#define true 1
#define false 0
#else
#include <stdbool.h>
#endif
#include "hdmi_link_layouts.inc"
#include "dp_stream_layouts.inc"
#include "dp_stream_registers.inc"

struct dc_crtc_timing {
    uint32_t h_total,h_addressable,h_front_porch,h_sync_width,h_border_left,h_border_right;
    uint32_t v_total,v_addressable,v_front_porch,v_sync_width,v_border_top,v_border_bottom;
    uint32_t pix_clk_100hz;
    enum dc_pixel_encoding pixel_encoding;
    enum dc_color_depth display_color_depth;
    struct { unsigned INTERLACE,Y_ONLY,HSYNC_POSITIVE_POLARITY,VSYNC_POSITIVE_POLARITY; } flags;
};
enum { LINK_RATE_UNKNOWN=0 };
struct dc_link_settings { unsigned link_rate; };
struct encoder_unblank_param { struct dc_crtc_timing timing;struct dc_link_settings link_settings; };
struct stream_encoder { unsigned inst; };
struct dcn10_stream_encoder { struct stream_encoder base;BC250_DISP_IO* io;long status; };
struct dc_link;
struct link_service { void (*dp_trace_source_sequence)(struct dc_link*,enum dpcd_source_sequence); };
struct dc { const struct link_service* link_srv; };
struct dc_link { const struct dc* dc; };
// The original callback writes DPCD debug bytes only with
// enable_driver_sequence_debug. This driver leaves that debug mode disabled.
static void traceDisabled(struct dc_link* link,enum dpcd_source_sequence seq) {(void)link;(void)seq;}
static const struct link_service service={traceDisabled};
static const struct dc dc={&service};
static struct dc_link debugLink={&dc};
#define DCN10STRENC_FROM_STRENC(p) ((struct dcn10_stream_encoder*)(p))
#define REG(r) REG_##r
#define MASK(r,f) MASK_##r##_##f
static uint32_t readReg(struct dcn10_stream_encoder* e,uint32_t r)
{
    unsigned long v=0;
    if(e->status>=0)e->status=Bc250DispRead(e->io,r,&v);
    return (uint32_t)v;
}
static void writeReg(struct dcn10_stream_encoder* e,uint32_t r,uint32_t v)
{ if(e->status>=0)e->status=Bc250DispWrite(e->io,r,v); }
static void fields(struct dcn10_stream_encoder* e,uint32_t r,int fresh,unsigned count,...)
{
    uint32_t v=fresh?0:readReg(e,r);unsigned i;va_list ap;
    va_start(ap,count);
    for(i=0;i<count;++i) {
        uint32_t m=va_arg(ap,uint32_t),x=va_arg(ap,uint32_t);
        v=(v&~m)|(uint32_t)Bc250DispField(m,x);
    }
    va_end(ap);writeReg(e,r,v);
}
static void delay(struct dcn10_stream_encoder* e,unsigned us)
{ if(e->status>=0)e->status=Bc250DispStall(e->io,us); }
static void waitReg(struct dcn10_stream_encoder* e,uint32_t r,uint32_t m,unsigned want,unsigned us,unsigned count)
{
    unsigned i;
    for(i=0;i<=count && e->status>=0;++i) {
        uint32_t v=readReg(e,r);
        if(e->status<0 || Bc250DispGet(v,m)==want)return;
        if(i!=count)delay(e,us);
    }
    if(e->status>=0)e->status=BC250_DISP_STATUS_TIMEOUT;
}
#define PAIR(r,f,v) (uint32_t)MASK(r,f),(uint32_t)(v)
#define REG_READ(r) readReg(enc1,REG(r))
#define REG_WRITE(r,v) writeReg(enc1,REG(r),(v))
#define REG_GET(r,f,p) (*(p)=(uint32_t)Bc250DispGet(REG_READ(r),MASK(r,f)))
#define REG_UPDATE(r,f,v) fields(enc1,REG(r),0,1,PAIR(r,f,v))
#define REG_UPDATE_2(r,f,v,g,w) fields(enc1,REG(r),0,2,PAIR(r,f,v),PAIR(r,g,w))
#define REG_SET(r,init,f,v) fields(enc1,REG(r),1,1,PAIR(r,f,v))
#define REG_SET_2(r,init,f,v,g,w) fields(enc1,REG(r),1,2,PAIR(r,f,v),PAIR(r,g,w))
#define REG_SET_4(r,init,f,v,g,w,h,x,j,y) fields(enc1,REG(r),1,4,PAIR(r,f,v),PAIR(r,g,w),PAIR(r,h,x),PAIR(r,j,y))
#define REG_WAIT(r,f,w,d,n) waitReg(enc1,REG(r),MASK(r,f),w,d,n)
#define udelay(us) delay(enc1,us)
#define div_u64(a,b) ((uint64_t)(a)/(uint32_t)(b))
#pragma warning(push)
#pragma warning(disable:4100) // unchanged AMD code has an unused SDP splitting argument
#include "dp_stream.inc"
#pragma warning(pop)
static int init(struct dcn10_stream_encoder* e,BC250_DISP_IO* io)
{ memset(e,0,sizeof(*e));e->io=io;return io && io->Read && io->Write && io->Stall; }
long Bc250DpStreamProgramEx(BC250_DISP_IO* io,const BC250_TARGET_TIMING* t,
    unsigned bpc,int bt2020Rgb,int useVscSdp)
{
    const BC250_OPTC_SYNC check={0,1,0,0};struct dcn10_stream_encoder e;struct dc_crtc_timing timing;
    if(!init(&e,io) || !Bc250OptcTimingValid(t,&check) || (bpc!=8u && bpc!=10u) || (bt2020Rgb && !useVscSdp))
        return BC250_DISP_STATUS_INVALID;
    if(readReg(&e,REG(DP_VID_STREAM_CNTL))&(DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_ENABLE_MASK|
        DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_STATUS_MASK))return BC250_DISP_STATUS_BUSY;
    if(e.status<0)return e.status;
    memset(&timing,0,sizeof(timing));
    timing.h_total=t->HActive+t->HBlank;timing.h_addressable=t->HActive;
    timing.h_front_porch=t->HSyncOffset;timing.h_sync_width=t->HSyncWidth;
    timing.v_total=t->VActive+t->VBlank;timing.v_addressable=t->VActive;
    timing.v_front_porch=t->VSyncOffset;timing.v_sync_width=t->VSyncWidth;
    timing.pixel_encoding=PIXEL_ENCODING_RGB;
    timing.display_color_depth=(bpc==10u)?COLOR_DEPTH_101010:COLOR_DEPTH_888;
    timing.flags.HSYNC_POSITIVE_POLARITY=(t->Flags&2)!=0;
    timing.flags.VSYNC_POSITIVE_POLARITY=(t->Flags&4)!=0;
    enc1_stream_encoder_dp_set_stream_attribute(&e.base,&timing,
        bt2020Rgb?COLOR_SPACE_2020_RGB_FULLRANGE:COLOR_SPACE_SRGB,useVscSdp!=0,0);
    return e.status;
}
long Bc250DpStreamProgram(BC250_DISP_IO* io,const BC250_TARGET_TIMING* t)
{
    return Bc250DpStreamProgramEx(io,t,8u,0,0);
}
long Bc250DpStreamBlank(BC250_DISP_IO* io)
{
    struct dcn10_stream_encoder e;
    uint32_t cntl,otg;
    if(!init(&e,io))return BC250_DISP_STATUS_INVALID;
    cntl=readReg(&e,REG(DP_VID_STREAM_CNTL));
    if(e.status<0)return e.status;
    if(!(cntl&(DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_ENABLE_MASK|
               DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_STATUS_MASK)))
        return BC250_DISP_STATUS_SUCCESS;
    otg=readReg(&e,BC250_REG_DMU_OTG0_OTG_CONTROL);
    if(e.status<0)return e.status;
    if((cntl&DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_ENABLE_MASK) &&
       (otg&OTG0_OTG_CONTROL__OTG_MASTER_EN_MASK) &&
       (otg&OTG0_OTG_CONTROL__OTG_CURRENT_MASTER_EN_STATE_MASK)) {
        enc1_stream_encoder_dp_blank(&debugLink,&e.base);
        if(e.status!=BC250_DISP_STATUS_TIMEOUT)return e.status;
        // OTG0 reported master-enabled, but no VBLANK cleared STATUS within
        // 100.2 ms (e.g., stopped pixel clock or detached OTG). Fall through
        // to the immediate-disable path within this same call.
        e.status=BC250_DISP_STATUS_SUCCESS;
    }
    // Deviation from Linux enc1_stream_encoder_dp_blank: when OTG0 is not
    // actively producing VBLANK (master off, current state off, or deferred
    // blank timed out) or DP_VID_STREAM_STATUS remained high with ENABLE=0,
    // request immediate disable via DP_VID_STREAM_DIS_NO_DEFER (0) in two
    // sequential writes (DIS_DEFER first, ENABLE=0 second, matching AMD's
    // write order) with a 5 ms poll bound, then reset DP_STEER_FIFO only
    // after STATUS reads 0. Requires hardware verification on unit A.
    fields(&e,REG(DP_VID_STREAM_CNTL),0,1,PAIR(DP_VID_STREAM_CNTL,DP_VID_STREAM_DIS_DEFER,0));
    fields(&e,REG(DP_VID_STREAM_CNTL),0,1,PAIR(DP_VID_STREAM_CNTL,DP_VID_STREAM_ENABLE,0));
    waitReg(&e,REG(DP_VID_STREAM_CNTL),MASK(DP_VID_STREAM_CNTL,DP_VID_STREAM_STATUS),0,10,500);
    fields(&e,REG(DP_STEER_FIFO),0,1,PAIR(DP_STEER_FIFO,DP_STEER_FIFO_RESET,1));
    return e.status;
}
long Bc250DpStreamUnblank(BC250_DISP_IO* io,unsigned khz,unsigned rate)
{
    struct dcn10_stream_encoder e;struct encoder_unblank_param p;
    // BD-139: RBR to HBR3. VID_M is pixel/(rate x 27 MHz) x 0x8000 in 64 bits (enc1_stream_encoder_dp_unblank).
    if(!init(&e,io) || khz<25000 || khz>BC250_DP_MAX_PIXEL_KHZ || (rate!=6 && rate!=10 && rate!=20 && rate!=30))
        return BC250_DISP_STATUS_INVALID;
    memset(&p,0,sizeof(p));p.link_settings.link_rate=rate;p.timing.pix_clk_100hz=khz*10;
    p.timing.pixel_encoding=PIXEL_ENCODING_RGB;
    enc1_stream_encoder_dp_unblank(&debugLink,&e.base,&p);return e.status;
}
static uint32_t packLe32(const uint8_t b[4])
{
    return (uint32_t)b[0] | ((uint32_t)b[1]<<8) | ((uint32_t)b[2]<<16) | ((uint32_t)b[3]<<24);
}
long Bc250DpInfoPacketWrite(BC250_DISP_IO* io,unsigned slot,const BC250_HDR_PACKET* packet)
{
    static const uint32_t payloadRegs[8]={
        BC250_REG_DMU_DIG0_AFMT_GENERIC_0, BC250_REG_DMU_DIG0_AFMT_GENERIC_1,
        BC250_REG_DMU_DIG0_AFMT_GENERIC_2, BC250_REG_DMU_DIG0_AFMT_GENERIC_3,
        BC250_REG_DMU_DIG0_AFMT_GENERIC_4, BC250_REG_DMU_DIG0_AFMT_GENERIC_5,
        BC250_REG_DMU_DIG0_AFMT_GENERIC_6, BC250_REG_DMU_DIG0_AFMT_GENERIC_7
    };
    struct dcn10_stream_encoder e;
    uint32_t immMask,gspMask;
    unsigned i;
    if(!init(&e,io) || !packet)return BC250_DISP_STATUS_INVALID;
    if(slot==BC250_DP_GSP_VSC) {
        immMask=(uint32_t)DIG0_AFMT_VBI_PACKET_CONTROL1__AFMT_GENERIC0_IMMEDIATE_UPDATE_MASK;
        gspMask=(uint32_t)DP0_DP_SEC_CNTL__DP_SEC_GSP0_ENABLE_MASK;
    } else if(slot==BC250_DP_GSP_SPD) {
        immMask=(uint32_t)DIG0_AFMT_VBI_PACKET_CONTROL1__AFMT_GENERIC2_IMMEDIATE_UPDATE_MASK;
        gspMask=(uint32_t)DP0_DP_SEC_CNTL__DP_SEC_GSP2_ENABLE_MASK;
    } else if(slot==BC250_DP_GSP_HDR_DRM) {
        immMask=(uint32_t)DIG0_AFMT_VBI_PACKET_CONTROL1__AFMT_GENERIC3_IMMEDIATE_UPDATE_MASK;
        gspMask=(uint32_t)DP0_DP_SEC_CNTL__DP_SEC_GSP3_ENABLE_MASK;
    } else if(slot==BC250_DP_GSP_ADAPTIVE_SYNC) {
        immMask=(uint32_t)DIG0_AFMT_VBI_PACKET_CONTROL1__AFMT_GENERIC5_IMMEDIATE_UPDATE_MASK;
        gspMask=(uint32_t)DP0_DP_SEC_CNTL__DP_SEC_GSP5_ENABLE_MASK;
    } else {
        return BC250_DISP_STATUS_INVALID;
    }
    // Power AFMT packet RAM and enable AFMT clock (AMD enc1_update_generic_info_packet).
    fields(&e,BC250_REG_DMU_DIO_MEM_PWR_CTRL,0,1,(uint32_t)DIO_MEM_PWR_CTRL__HDMI0_MEM_PWR_FORCE_MASK,0u);
    fields(&e,BC250_REG_DMU_DIG0_AFMT_CNTL,0,1,(uint32_t)DIG0_AFMT_CNTL__AFMT_AUDIO_CLOCK_EN_MASK,1u);
    waitReg(&e,BC250_REG_DMU_DIG0_AFMT_VBI_PACKET_CONTROL,
        (uint32_t)DIG0_AFMT_VBI_PACKET_CONTROL__AFMT_GENERIC_CONFLICT_MASK,0u,10u,50u);
    fields(&e,BC250_REG_DMU_DIG0_AFMT_VBI_PACKET_CONTROL,0,1,
        (uint32_t)DIG0_AFMT_VBI_PACKET_CONTROL__AFMT_GENERIC_CONFLICT_CLR_MASK,1u);
    fields(&e,BC250_REG_DMU_DIG0_AFMT_VBI_PACKET_CONTROL,0,2,
        (uint32_t)DIG0_AFMT_VBI_PACKET_CONTROL__AFMT_GENERIC_CONFLICT_CLR_MASK,0u,
        (uint32_t)DIG0_AFMT_VBI_PACKET_CONTROL__AFMT_GENERIC_INDEX_MASK,slot);
    writeReg(&e,BC250_REG_DMU_DIG0_AFMT_GENERIC_HDR,packLe32(packet->Header));
    for(i=0;i<8u;++i) writeReg(&e,payloadRegs[i],packLe32(packet->Payload+i*4u));
    // AFMT_VBI_PACKET_CONTROL1 holds only write-1 command strobes and RO pending status bits.
    writeReg(&e,BC250_REG_DMU_DIG0_AFMT_VBI_PACKET_CONTROL1,immMask);
    // Audio-preserving RMW on DP0_DP_SEC_CNTL: enable this GSP slot first, then the master
    // stream bit last (matching AMD enc1_stream_encoder_update_dp_info_packets and dpaudio_seq.c).
    fields(&e,BC250_REG_DMU_DP0_DP_SEC_CNTL,0,1,gspMask,1u);
    fields(&e,BC250_REG_DMU_DP0_DP_SEC_CNTL,0,1,
        (uint32_t)DP0_DP_SEC_CNTL__DP_SEC_STREAM_ENABLE_MASK,1u);
    return e.status;
}
long Bc250DpInfoPacketsStop(BC250_DISP_IO* io,unsigned slotMask)
{
    struct dcn10_stream_encoder e;
    uint32_t clearMask=0u,cntl,next;
    if(!init(&e,io) || !slotMask || (slotMask&~BC250_DP_GSP_MASK_ALL))
        return BC250_DISP_STATUS_INVALID;
    if(slotMask&BC250_DP_GSP_MASK_VSC) clearMask|=(uint32_t)DP0_DP_SEC_CNTL__DP_SEC_GSP0_ENABLE_MASK;
    if(slotMask&BC250_DP_GSP_MASK_SPD) clearMask|=(uint32_t)DP0_DP_SEC_CNTL__DP_SEC_GSP2_ENABLE_MASK;
    if(slotMask&BC250_DP_GSP_MASK_HDR_DRM) clearMask|=(uint32_t)DP0_DP_SEC_CNTL__DP_SEC_GSP3_ENABLE_MASK;
    if(slotMask&BC250_DP_GSP_MASK_ADAPTIVE_SYNC) clearMask|=(uint32_t)DP0_DP_SEC_CNTL__DP_SEC_GSP5_ENABLE_MASK;
    // Deviation from Linux enc1_stream_encoder_stop_dp_info_packets: never zero DP_SEC_CNTL
    // wholesale because DP audio (ASP/ATP/AIP/ACM) shares this register. Clear only the
    // requested GSP bits and drop DP_SEC_STREAM_ENABLE only when no other consumer remains.
    cntl=readReg(&e,BC250_REG_DMU_DP0_DP_SEC_CNTL);
    if(e.status<0)return e.status;
    next=cntl&~clearMask;
    if((next&~(uint32_t)DP0_DP_SEC_CNTL__DP_SEC_STREAM_ENABLE_MASK)==0u)
        next&=~(uint32_t)DP0_DP_SEC_CNTL__DP_SEC_STREAM_ENABLE_MASK;
    if(next!=cntl) writeReg(&e,BC250_REG_DMU_DP0_DP_SEC_CNTL,next);
    return e.status;
}
