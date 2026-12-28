/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Protocol model only. No GPU, firmware or lab access.
#include "../../shim/bc250_dp_train.h"
#include "../../shim/dpcd_constants.inc"
#include <stdio.h>
#include <string.h>
static unsigned checks,failures;
#define CHECK(x) do { ++checks;if(!(x)) { ++failures;printf("line %u: %s\n",__LINE__,#x); } } while(0)
typedef struct MOCK {
    uint64_t clock;
    unsigned calls,failAt,cancelAt,delayExtra,active,enabled,disables;
    unsigned pattern,rate,lanes,swing,emphasis,reads,writes,drives,starts,stops;
    unsigned failCr,failEq,lostCr,oscillate,adjust,failDisable,requireAdjust;
    unsigned maxSwing,maxEmphasis,rxPattern;
    unsigned failCrRate,eqPatterns,badScramble; // CR fails at this rate; EQ patterns the sink saw; scrambling errors
    uint8_t laneset[4];
} MOCK;
static int step(MOCK *m)
{
    ++m->calls;m->clock+=3;
    if(m->calls==m->cancelAt) m->active=0;
    return m->calls==m->failAt?-1:0;
}
static int Current(void *p) { return (int)((MOCK*)p)->active; }
static uint64_t Now(void *p) { return ((MOCK*)p)->clock; }
static int Delay(void *p,unsigned us)
{ MOCK *m=p;m->clock+=us+m->delayExtra;return step(m); }
static int Write(void *p,uint32_t address,const uint8_t *b,unsigned n)
{
    MOCK *m=p;++m->writes;if(step(m)) return -1;
    if(address==DP_TRAINING_PATTERN_SET) {
        unsigned set=b[0]&15u;
        CHECK(n==1 || n==m->lanes+1);
        CHECK(set==DP_TRAINING_PATTERN_DISABLE || set==DP_TRAINING_PATTERN_1 || set==DP_TRAINING_PATTERN_2 ||
            set==DP_TRAINING_PATTERN_3 || set==DP_TRAINING_PATTERN_4);
        m->rxPattern=set==DP_TRAINING_PATTERN_4?4u:set;
        // DP 1.4: TPS1 to TPS3 are sent with scrambling disabled, TPS4 scrambled.
        if(m->rxPattern && ((b[0]&DP_LINK_SCRAMBLING_DISABLE)!=0)!=(m->rxPattern!=4u)) ++m->badScramble;
        if(m->rxPattern>=2) m->eqPatterns|=1u<<m->rxPattern;
        if(!m->rxPattern) ++m->stops;else ++m->starts;
        if(n>1) memcpy(m->laneset,b+1,n-1);
    } else if(address==DP_TRAINING_LANE0_SET) {
        CHECK(n==m->lanes);memcpy(m->laneset,b,n);
    } else if(address==DP_LINK_BW_SET) {
        CHECK(n==2 && b[0]==m->rate && ((unsigned)b[1]&31u)==m->lanes);
    } else if(address==DP_DOWNSPREAD_CTRL) CHECK(n==2 && b[0]==0 && b[1]==DP_SET_ANSI_8B10B);
    else CHECK(address==DP_SET_POWER && n==1 && b[0]==DP_SET_POWER_D0);
    return 0;
}
static int Read(void *p,uint32_t address,uint8_t *b,unsigned n)
{
    MOCK *m=p;unsigned bits,i;int fail;
    ++m->reads;fail=step(m);
    CHECK(address==DP_LANE0_1_STATUS && n==6 && m->enabled);
    CHECK(m->rxPattern==m->pattern);
    memset(b,0,n);if(fail) return -1;
    bits=m->pattern==1?1u:7u;
    if(m->failCr==2 || (m->failCr && m->rate==10) || (m->failCrRate && m->rate==m->failCrRate) || m->oscillate) bits=0;
    if(m->pattern>=2 && m->lostCr) bits=0;
    if(m->pattern>=2 && m->failEq) bits=1;
    if(m->requireAdjust && m->reads==1) bits=0;
    for(i=0;i<m->lanes;++i) b[i/2]|=(uint8_t)(bits<<((i%2)*4));
    b[2]=m->failEq?0:1;
    if(m->adjust) { b[4]=0x51;b[5]=0x9b; } // max VS3, PE2 -> common VS3/PE0
    if(m->oscillate) b[4]=b[5]=(uint8_t)((m->reads&1)?0x11:0);
    return 0;
}
static int Enable(void *p,unsigned rate,unsigned lanes,int enhanced)
{
    MOCK *m=p;m->enabled=1;m->rate=rate;m->lanes=lanes;
    CHECK(rate==6 || rate==10 || rate==20 || rate==30);CHECK(lanes==1 || lanes==2 || lanes==4);CHECK(enhanced==1);
    return step(m);
}
static int Pattern(void *p,unsigned pattern)
{ MOCK *m=p;m->pattern=pattern;CHECK(pattern<=4);return step(m); }
static int Drive(void *p,unsigned vs,unsigned pe)
{
    MOCK *m=p;++m->drives;m->swing=vs;m->emphasis=pe;
    if(vs>m->maxSwing)m->maxSwing=vs;if(pe>m->maxEmphasis)m->maxEmphasis=pe;
    CHECK(vs+pe<=3);return step(m);
}
static int Disable(void *p)
{ MOCK *m=p;++m->disables;m->enabled=0;return m->failDisable?-1:step(m); }
static void init(MOCK *m,uint8_t caps[16])
{ memset(m,0,sizeof(*m));memset(caps,0,16);m->active=1;caps[0]=0x12;caps[1]=10;caps[2]=0x84; }
static enum BC250_DP_TRAIN_STATUS train(MOCK *m,uint8_t caps[16],uint32_t pixel,BC250_DP_TRAIN_RESULT *r)
{
    BC250_DP_TRAIN_IO io={m,Current,Read,Write,Enable,Pattern,Drive,Disable,Now,Delay};
    return Bc250DpTrain(&io,caps,pixel,r);
}
static enum BC250_DP_TRAIN_STATUS trainBpc(MOCK *m,uint8_t caps[16],uint32_t pixel,unsigned bpc,BC250_DP_TRAIN_RESULT *r)
{
    BC250_DP_TRAIN_IO io={m,Current,Read,Write,Enable,Pattern,Drive,Disable,Now,Delay};
    return Bc250DpTrainBpc(&io,caps,pixel,bpc,r);
}
static int PrepareFec(void *context)
{
    MOCK *m=context;
    CHECK(m->enabled && m->writes==1 && m->clock>=1000 && !m->starts && !m->drives);
    return step(m);
}
static void test_train(void)
{
    MOCK m;
    BC250_DP_TRAIN_IO io={&m,Current,Read,Write,Enable,Pattern,Drive,Disable,Now,Delay};
    BC250_DP_TRAIN_RESULT r;
    const BC250_DP_DSC_TRAIN chosen={10,2,0,4194048,4203671};
    BC250_DP_DSC_TRAIN x;
    uint8_t caps[16];
    unsigned i,ops;
    init(&m,caps);
    caps[0]=0x14;
    caps[1]=30;
    caps[3]=0x80;
    CHECK(Bc250DpTrainDsc(&io,caps,&chosen,NULL,&r)==BC250_DP_TRAIN_ARGUMENT);
    CHECK(!m.calls && !r.Attempts);
    CHECK(Bc250DpTrainDsc(&io,caps,&chosen,PrepareFec,&r)==BC250_DP_TRAIN_OK);
    CHECK(m.enabled && m.rate==10 && m.lanes==2 && r.FirstRate==10 && r.Attempts==1);
    ops=m.calls;
    for(i=1;i<=ops;++i) {
        init(&m,caps);caps[0]=0x14;m.failAt=i;
        CHECK(Bc250DpTrainDsc(&io,caps,&chosen,PrepareFec,&r)==BC250_DP_TRAIN_IO_ERROR);
        CHECK(r.Attempts==1 && !m.enabled && m.disables==1);
        init(&m,caps);caps[0]=0x14;m.cancelAt=i;
        CHECK(Bc250DpTrainDsc(&io,caps,&chosen,PrepareFec,&r)==BC250_DP_TRAIN_CANCELLED);
        CHECK(r.Attempts==1 && !m.enabled && m.disables==1);
    }
    init(&m,caps);caps[0]=0x14;
#define DECLINE(expr) do { x=chosen; expr; \
    CHECK(Bc250DpTrainDsc(&io,caps,&x,PrepareFec,&r)!=BC250_DP_TRAIN_OK); \
    CHECK(!r.Attempts && !m.calls); } while(0)
    DECLINE(x.Lanes=3);
    DECLINE(x.Rate=6);
    DECLINE(x.Rate=20);
    DECLINE(x.PayloadKbps=0);
    DECLINE(x.PayloadKbps=x.BudgetKbps+1);
    DECLINE(x.BudgetKbps++);
    DECLINE(x.ZeroDownspread=2);
    DECLINE(x.ZeroDownspread=1);
    DECLINE(caps[5]=1);caps[5]=0;
    DECLINE(caps[2]=0x81);caps[2]=0x84;
    DECLINE(caps[0]=0x13);caps[0]=0x14;
#undef DECLINE
    x=chosen;
    x.PayloadKbps=x.BudgetKbps;
    CHECK(Bc250DpTrainDsc(&io,caps,&x,PrepareFec,&r)==BC250_DP_TRAIN_OK);
    init(&m,caps);caps[0]=0x14;
    x.ZeroDownspread=1;
    x.PayloadKbps=x.BudgetKbps=4216320;
    CHECK(Bc250DpTrainDsc(&io,caps,&x,PrepareFec,&r)==BC250_DP_TRAIN_OK);
    // Even when a lower rate would fit, do not train it with stale source settings.
    init(&m,caps);caps[0]=0x14;caps[1]=30;caps[3]=0x80;m.failCrRate=30;
    x.Rate=30;x.Lanes=1;x.PayloadKbps=2000000;x.BudgetKbps=6324480;
    CHECK(Bc250DpTrainDsc(&io,caps,&x,PrepareFec,&r)==BC250_DP_TRAIN_CR_FAILED);
    CHECK(!m.enabled && m.disables==1 && r.Attempts==1 && r.FirstRate==30 && r.Rate==30);
    init(&m,caps);caps[0]=0x14;caps[1]=30;caps[3]=0x80;m.failEq=1;
    CHECK(Bc250DpTrainDsc(&io,caps,&x,PrepareFec,&r)==BC250_DP_TRAIN_EQ_FAILED);
    CHECK(!m.enabled && m.disables==1 && r.Attempts==1 && r.EqPattern==4);
    init(&m,caps);caps[0]=0x14;m.failCr=2;m.failDisable=1;
    CHECK(Bc250DpTrainDsc(&io,caps,&chosen,PrepareFec,&r)==BC250_DP_TRAIN_IO_ERROR);
    CHECK(r.CleanupFailed && r.Attempts==1 && m.disables==1);
    init(&m,caps);caps[0]=0x14;m.active=0;
    CHECK(Bc250DpTrainDsc(&io,caps,&chosen,PrepareFec,&r)==BC250_DP_TRAIN_CANCELLED);
    CHECK(!m.calls && !m.disables);
}

int main(void)
{
    MOCK m;uint8_t caps[16];BC250_DP_TRAIN_RESULT r;unsigned i,ops;
    init(&m,caps);CHECK(Bc250DpMaxPixelClockBpc(caps,8u)==360000);
    CHECK(train(&m,caps,154000,&r)==BC250_DP_TRAIN_OK);
    CHECK(r.CrSamples==1 && r.EqSamples==1 && r.Phase==3 && r.Attempts==1);
    CHECK(r.FirstRate==10 && r.EqPattern==2 && m.eqPatterns==(1u<<2) && !m.badScramble);
    CHECK(m.enabled && m.pattern==0 && m.stops==1 && !m.disables);ops=m.calls;
    for(i=1;i<=ops;++i) {
        init(&m,caps);m.failAt=i;
        CHECK(train(&m,caps,154000,&r)==BC250_DP_TRAIN_IO_ERROR);
        CHECK(!m.enabled && m.disables==1 && !r.CleanupFailed);
    }
    for(i=1;i<=ops;++i) {
        init(&m,caps);m.cancelAt=i;
        CHECK(train(&m,caps,154000,&r)==BC250_DP_TRAIN_CANCELLED);
        CHECK(!m.enabled && m.disables==1);
    }
    init(&m,caps);m.active=0;
    CHECK(train(&m,caps,154000,&r)==BC250_DP_TRAIN_CANCELLED);CHECK(!m.calls);
    init(&m,caps);m.delayExtra=2000000;
    CHECK(train(&m,caps,154000,&r)==BC250_DP_TRAIN_TIMEOUT);CHECK(!m.enabled);
    init(&m,caps);m.failCr=1;
    CHECK(train(&m,caps,154000,&r)==BC250_DP_TRAIN_OK);
    CHECK(r.Attempts==2 && r.Rate==6 && m.disables==1 && m.enabled);
    init(&m,caps);m.failCr=2;
    CHECK(train(&m,caps,250000,&r)==BC250_DP_TRAIN_CR_FAILED);
    CHECK(r.Attempts==1 && r.CrSamples==5 && !m.enabled);
    init(&m,caps);m.failEq=1;
    CHECK(train(&m,caps,250000,&r)==BC250_DP_TRAIN_EQ_FAILED);
    CHECK(r.EqSamples==6 && !m.enabled);
    init(&m,caps);m.lostCr=1;
    CHECK(train(&m,caps,250000,&r)==BC250_DP_TRAIN_EQ_FAILED);CHECK(r.EqSamples==1);
    init(&m,caps);m.oscillate=1;
    CHECK(train(&m,caps,250000,&r)==BC250_DP_TRAIN_CR_FAILED);
    CHECK(r.CrSamples==100 && r.ElapsedUs<2000000 && !m.enabled);
    init(&m,caps);m.adjust=1;m.requireAdjust=1;
    CHECK(train(&m,caps,154000,&r)==BC250_DP_TRAIN_OK);
    CHECK(m.maxSwing==3 && m.maxEmphasis==0 && m.laneset[0]==7 && m.laneset[3]==7);
    init(&m,caps);m.failCr=2;m.failDisable=1;
    CHECK(train(&m,caps,154000,&r)==BC250_DP_TRAIN_IO_ERROR);CHECK(r.CleanupFailed && r.Attempts==1);
    for(i=1;i<=4;i*=2) {
        init(&m,caps);caps[2]=(uint8_t)(0x80|i);
        CHECK(train(&m,caps,50000,&r)==BC250_DP_TRAIN_OK);CHECK(r.Lanes==i);
    }
    init(&m,caps);caps[0]=0;
    CHECK(train(&m,caps,154000,&r)==BC250_DP_TRAIN_UNSUPPORTED);CHECK(!m.calls);
    init(&m,caps);caps[1]=0xff;
    CHECK(train(&m,caps,154000,&r)==BC250_DP_TRAIN_UNSUPPORTED);CHECK(!m.calls);
    init(&m,caps);caps[2]=3;
    CHECK(train(&m,caps,154000,&r)==BC250_DP_TRAIN_UNSUPPORTED);CHECK(!m.calls);
    init(&m,caps);caps[14]=127;
    CHECK(train(&m,caps,154000,&r)==BC250_DP_TRAIN_UNSUPPORTED);CHECK(!m.calls);
    init(&m,caps);
    CHECK(train(&m,caps,360001,&r)==BC250_DP_TRAIN_UNSUPPORTED);CHECK(!m.calls);
    // BD-139, the rate ladder. HBR2 x4 with TPS3 and enhanced framing (DPCD 1.2): the least a 2560x1440 165 Hz DP
    // sink must claim. These are model caps; no DPCD dump of the HP X32 of BD-139 exists yet.
    init(&m,caps);caps[1]=0x14;caps[2]=0xc4;
    CHECK(Bc250DpMaxPixelClockBpc(caps,8u)==720000);
    CHECK(Bc250DpFirstRate(caps,154000)==10 && Bc250DpFirstRate(caps,304250)==10 && Bc250DpFirstRate(caps,360000)==10);
    CHECK(Bc250DpFirstRate(caps,360001)==20 && Bc250DpFirstRate(caps,645100)==20 && Bc250DpFirstRate(caps,720000)==20);
    CHECK(Bc250DpFirstRate(caps,720001)==0 && Bc250DpFirstRate(caps,0)==0);
    CHECK(train(&m,caps,645100,&r)==BC250_DP_TRAIN_OK);
    CHECK(r.Rate==20 && r.FirstRate==20 && r.EqPattern==3 && r.Attempts==1 && m.rate==20 && r.Lanes==4);
    CHECK(r.Tried[0].Rate==20 && r.Tried[0].EqPattern==3 && r.Tried[0].Phase==2 && r.Tried[0].AmdResult==0);
    CHECK(m.eqPatterns==(1u<<3) && !m.badScramble && m.enabled && m.pattern==0 && !m.disables);ops=m.calls;
    for(i=1;i<=ops;++i) {
        init(&m,caps);caps[1]=0x14;caps[2]=0xc4;m.failAt=i;
        CHECK(train(&m,caps,645100,&r)==BC250_DP_TRAIN_IO_ERROR);
        CHECK(!m.enabled && m.disables==1 && r.Attempts==1 && r.Rate==20);
    }
    // A mode HBR carries trains on an HBR2 sink exactly as before: HBR first, TPS2, RBR when HBR fails.
    init(&m,caps);caps[1]=0x14;caps[2]=0xc4;
    CHECK(train(&m,caps,304250,&r)==BC250_DP_TRAIN_OK && r.Rate==10 && r.EqPattern==2 && m.eqPatterns==(1u<<2));
    init(&m,caps);caps[1]=0x14;caps[2]=0xc4;m.failCr=1;
    CHECK(train(&m,caps,154000,&r)==BC250_DP_TRAIN_OK && r.Rate==6 && r.Attempts==2);
    CHECK(r.Tried[0].Rate==10 && r.Tried[0].Phase==1 && r.Tried[0].AmdResult!=0 && r.Tried[1].Rate==6);
    // A failed HBR2 training of a mode HBR cannot carry ends there with the PHY off. No slower rate carries the
    // mode; the connector keeps this sink below HBR2 instead (connector_link.c).
    init(&m,caps);caps[1]=0x14;caps[2]=0xc4;m.failCrRate=20;
    CHECK(train(&m,caps,645100,&r)==BC250_DP_TRAIN_CR_FAILED);
    CHECK(r.Attempts==1 && r.FirstRate==20 && r.Tried[0].Rate==20 && r.Tried[0].Phase==1 && !m.enabled && m.disables==1);
    init(&m,caps);caps[1]=0x14;caps[2]=0xc4;m.failEq=1;
    CHECK(train(&m,caps,645100,&r)==BC250_DP_TRAIN_EQ_FAILED);
    CHECK(r.Attempts==1 && r.Tried[0].Phase==2 && r.Tried[0].EqPattern==3 && !m.enabled);
    // No TPS3 bit: TPS2 (Linux decide_eq_training_pattern).
    init(&m,caps);caps[1]=0x14;caps[2]=0x84;
    CHECK(train(&m,caps,645100,&r)==BC250_DP_TRAIN_OK && r.EqPattern==2 && m.eqPatterns==(1u<<2));
    // TPS4 (MAX_DOWNSPREAD bit 7) wins over TPS3 and goes out scrambled.
    init(&m,caps);caps[0]=0x14;caps[1]=0x14;caps[2]=0xc4;caps[3]=0x80;
    CHECK(train(&m,caps,645100,&r)==BC250_DP_TRAIN_OK && r.EqPattern==4 && m.eqPatterns==(1u<<4) && !m.badScramble);
    // HBR3: what HBR2 x4 cannot carry trains at HBR3; the 165 Hz mode still starts at HBR2.
    init(&m,caps);caps[0]=0x14;caps[1]=0x1e;caps[2]=0xc4;caps[3]=0x80;
    CHECK(Bc250DpMaxPixelClockBpc(caps,8u)==1080000 && Bc250DpFirstRate(caps,720001)==30 && Bc250DpFirstRate(caps,1080001)==0);
    CHECK(train(&m,caps,1080000,&r)==BC250_DP_TRAIN_OK && r.Rate==30 && m.rate==30 && r.EqPattern==4);
    init(&m,caps);caps[0]=0x14;caps[1]=0x1e;caps[2]=0xc4;caps[3]=0x80;
    CHECK(train(&m,caps,645100,&r)==BC250_DP_TRAIN_OK && r.Rate==20 && r.Attempts==1);
    init(&m,caps);caps[0]=0x14;caps[1]=0x1e;caps[2]=0xc4;caps[3]=0x80;
    CHECK(train(&m,caps,1080001,&r)==BC250_DP_TRAIN_UNSUPPORTED && !m.calls);
    // Two lanes of HBR2 carry 360 MHz: the 165 Hz mode is refused before any I/O, 75 Hz trains at HBR2.
    init(&m,caps);caps[1]=0x14;caps[2]=0xc2;
    CHECK(Bc250DpMaxPixelClockBpc(caps,8u)==360000 && Bc250DpFirstRate(caps,645100)==0 && Bc250DpFirstRate(caps,304250)==20);
    CHECK(train(&m,caps,645100,&r)==BC250_DP_TRAIN_UNSUPPORTED && !m.calls);
    init(&m,caps);caps[1]=0x14;caps[2]=0xc2;
    CHECK(train(&m,caps,304250,&r)==BC250_DP_TRAIN_OK && r.Rate==20 && r.Lanes==2);
    // RBR-only sink: RBR, as before.
    init(&m,caps);caps[1]=6;
    CHECK(Bc250DpFirstRate(caps,154000)==6 && train(&m,caps,154000,&r)==BC250_DP_TRAIN_OK && r.Rate==6);
    CHECK(Bc250DpTrain(NULL,caps,1,&r)==BC250_DP_TRAIN_ARGUMENT);
    // Wave D0: extended receiver & PCON FRL capability decoder unit checks.
    {
        uint8_t base[16]={0}, ext[16]={0}, badExt[16]={0}, port[16]={0};
        BC250_DP_EXT_CAPS ec;
        base[0]=0x12;base[5]=0x15;base[7]=0x40;base[14]=0x80;
        ext[0]=0x14;ext[5]=0x15;ext[7]=0x40;
        badExt[0]=0x00; // pre-1.3 sink with bogus 0x2200 -> rejected
        CHECK(Bc250DpExtCapsPresent(base) && Bc250DpExtCapsValid(base,ext) && !Bc250DpExtCapsValid(base,badExt));
        CHECK(!Bc250DpRevAtLeast13(base,NULL) && Bc250DpRevAtLeast13(base,ext));
        CHECK(!Bc250DpRevAtLeast14(base,NULL) && Bc250DpRevAtLeast14(base,ext));
        port[0]=3u;port[2]=(4u<<2); // HDMI (type 3) + 32 Gbps FRL
        CHECK(Bc250DpPconMaxFrlGbps(ext,port,BC250_DP_DOWNSTREAM_HDMI)==32u);
        CHECK(Bc250DpPconMaxFrlGbps(base,port,BC250_DP_DOWNSTREAM_HDMI)==0u); // DP 1.2 rejected
        CHECK(Bc250DpPconMaxFrlGbps(ext,port,BC250_DP_DOWNSTREAM_DP)==0u);
        port[0]=5u; // DP++ (type 5) must NOT be treated as HDMI 2.1 FRL PCON
        CHECK(Bc250DpPconMaxFrlGbps(ext,port,BC250_DP_DOWNSTREAM_HDMI)==0u);
        port[0]=3u;
        Bc250DpDecodeExtCaps(base,ext,1,0x08,1,0x01,1,0x01,1,0x01,port,BC250_DP_DOWNSTREAM_HDMI,1,0x01|(1u<<4),0x03,&ec);
        CHECK(ec.ExtCapsRead && ec.FeatureRead && ec.FeatureCont1Read && ec.IgnoreMsaTiming);
        CHECK(ec.VscSdpColorimetry && ec.AdaptiveSyncSdp);
        CHECK(ec.DscDecompression && !ec.DscPassthrough && ec.FecCapable);
        CHECK(ec.PconMaxFrlGbps==32u && ec.PconStatusRead && ec.PconLinkFrl && ec.PconTrainedFrlGbps==32u);
        CHECK(ec.PconTxLinkActive && ec.PconFrlReady);
        // Invalid ExtCaps (ExtCaps[0] < Caps[0]) falls back to base Caps and preserves base IgnoreMsaTiming.
        Bc250DpDecodeExtCaps(base,badExt,1,0x08,0,0,0,0,0,0,port,BC250_DP_DOWNSTREAM_HDMI,0,0,0,&ec);
        CHECK(!ec.ExtCapsRead && ec.IgnoreMsaTiming && ec.FeatureRead && !ec.FeatureCont1Read && ec.VscSdpColorimetry);
        CHECK(ec.PconMaxFrlGbps==0u); // base rev is 1.2
        // TMDS link mode clears PconTrainedFrlGbps even if upper bits are set.
        Bc250DpDecodeExtCaps(base,ext,0,0,0,0,0,0,0,0,port,BC250_DP_DOWNSTREAM_HDMI,1,(1u<<4),0x01,&ec);
        CHECK(ec.PconStatusRead && !ec.PconLinkFrl && ec.PconTrainedFrlGbps==0u && ec.PconTxLinkActive && !ec.PconFrlReady);
        Bc250DpDecodeExtCaps(NULL,NULL,0,0,0,0,0,0,0,0,NULL,0,0,0,0,&ec);
        CHECK(!ec.ExtCapsRead && !ec.PconMaxFrlGbps);
    }
    // Wave D1a: exact RGB 10-bit DP bandwidth, converter 4/5 TMDS scaling, and 10-bit training rate selection.
    {
        uint8_t c[16]={0}, port[16]={0};
        unsigned type=0; uint32_t conv=0;
        c[0]=0x14;c[1]=0x06;c[2]=0x84; // RBR x4
        CHECK(Bc250DpMaxPixelClockBpc(c,8u)==216000u && Bc250DpMaxPixelClockBpc(c,10u)==172800u);
        CHECK(Bc250DpMaxPixelClockBpc(c,12u)==0u && Bc250DpFirstRateBpc(c,148500u,12u)==0u);
        c[1]=0x0a; // HBR x4
        CHECK(Bc250DpMaxPixelClockBpc(c,10u)==288000u && Bc250DpFirstRateBpc(c,241500u,10u)==10u);
        CHECK(Bc250DpFirstRateBpc(c,288001u,10u)==0u);
        c[1]=0x14;c[2]=0xc4; // HBR2 x4: 576 MHz at 10bpc (4K60 CVT-RB 533.25 fits, CTA 594 does not)
        CHECK(Bc250DpMaxPixelClockBpc(c,10u)==576000u);
        CHECK(Bc250DpFirstRateBpc(c,533250u,10u)==20u && Bc250DpFirstRateBpc(c,594000u,10u)==0u);
        c[1]=0x1e;c[3]=0x80; // HBR3 x4: 864 MHz at 10bpc (CTA 594 fits at HBR3)
        CHECK(Bc250DpMaxPixelClockBpc(c,10u)==864000u && Bc250DpFirstRateBpc(c,594000u,10u)==30u);
        // Active HDMI converter with DPCD 0x082[1:0] >= 1 (10+ bpc): 300 MHz TMDS -> 240 MHz at 10 bpc.
        c[5]=0x15;port[0]=3u;port[1]=120u;port[2]=1u; // 300 MHz HDMI, 10 bpc
        CHECK(Bc250DpSinkMaxPixelClockBpc(c,port,8u,&type,&conv)==300000u && conv==300000u);
        CHECK(Bc250DpSinkMaxPixelClockBpc(c,port,10u,&type,&conv)==240000u && conv==240000u && type==BC250_DP_DOWNSTREAM_HDMI);
        // Invalid bpc zeroes *converter instead of leaving stale 8 bpc clock.
        conv=999999u;
        CHECK(Bc250DpSinkMaxPixelClockBpc(c,port,12u,&type,&conv)==0u && conv==0u);
        // 8-bpc-only HDMI bridge (port[2]==0), missing detailed caps, NULL port, DVI, VGA, OTHER all refused at 10 bpc.
        port[2]=0u;conv=999999u;
        CHECK(Bc250DpSinkMaxPixelClockBpc(c,port,10u,&type,&conv)==0u && conv==0u && type==BC250_DP_DOWNSTREAM_HDMI);
        port[2]=1u;c[5]=0x05;conv=999999u; // detailed caps absent
        CHECK(Bc250DpSinkMaxPixelClockBpc(c,port,10u,&type,&conv)==0u && conv==0u && type==BC250_DP_DOWNSTREAM_HDMI);
        c[5]=0x15;conv=999999u;
        CHECK(Bc250DpSinkMaxPixelClockBpc(c,NULL,10u,&type,&conv)==0u && conv==0u && type==BC250_DP_DOWNSTREAM_DVI);
        port[0]=2u;port[1]=120u;port[2]=1u;conv=999999u; // DVI
        CHECK(Bc250DpSinkMaxPixelClockBpc(c,port,10u,&type,&conv)==0u && conv==0u && type==BC250_DP_DOWNSTREAM_DVI);
        port[0]=1u;port[1]=30u;conv=999999u; // 240 MHz VGA
        CHECK(Bc250DpSinkMaxPixelClockBpc(c,port,10u,&type,&conv)==0u && conv==0u && type==BC250_DP_DOWNSTREAM_VGA);
        port[0]=4u;port[1]=120u;port[2]=1u;conv=999999u; // OTHER
        CHECK(Bc250DpSinkMaxPixelClockBpc(c,port,10u,&type,&conv)==0u && conv==0u && type==BC250_DP_DOWNSTREAM_OTHER);
        // Training at 10 bpc selects HBR3 for 594 MHz (whereas 8 bpc uses HBR2) and rejects unsupported bpc/clocks.
        init(&m,caps);caps[0]=0x14;caps[1]=0x1e;caps[2]=0xc4;caps[3]=0x80;
        CHECK(trainBpc(&m,caps,594000u,8u,&r)==BC250_DP_TRAIN_OK && r.Rate==20u);
        init(&m,caps);caps[0]=0x14;caps[1]=0x1e;caps[2]=0xc4;caps[3]=0x80;
        CHECK(trainBpc(&m,caps,594000u,10u,&r)==BC250_DP_TRAIN_OK && r.Rate==30u && r.EqPattern==4u);
        init(&m,caps);caps[0]=0x14;caps[1]=0x1e;caps[2]=0xc4;caps[3]=0x80;
        CHECK(trainBpc(&m,caps,864001u,10u,&r)==BC250_DP_TRAIN_UNSUPPORTED && !m.calls);
        CHECK(trainBpc(&m,caps,148500u,12u,&r)==BC250_DP_TRAIN_ARGUMENT && !m.calls);
    }
    test_train();
    printf("DP training: %u checks, %u failures\n",checks,failures);return failures?1:0;
}
