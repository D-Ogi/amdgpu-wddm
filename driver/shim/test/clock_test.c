/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include <stdio.h>
#include <string.h>
#include "bc250_clock.h"
#include "smu_v11_8_ppsmc.h"
static int checks,failures;
typedef char clock_hot_is_87c[(BC250_CLOCK_HOT_MC==87000)?1:-1]; // since 2026-10-01 (85000 before)
#define CHECK(x) do{checks++;if(!(x)){failures++;printf("FAIL line%d: %s\n",__LINE__,#x);}}while(0)
#define MAXMSG 128u
struct backend {int held,begin_count,end_count,temp_count,fail_begin,fail_temp,fail_message,temp,read_delta;
 unsigned count,mhz,vid,target_mhz,target_vid,initial_vid,bad_read,msg[MAXMSG],param[MAXMSG],voltage_reads_after_force;
 unsigned ramp_reads,ramp_left,ramp_from,requested,post_reads,delays;};
static int begin(void*context){struct backend*b=context;b->begin_count++;if(b->fail_begin)return -71;CHECK(!b->held);b->held=1;return 0;}
static void end(void*context){struct backend*b=context;CHECK(b->held==1);b->held=0;b->end_count++;}
static int temperature(void*context,int*out){struct backend*b=context;CHECK(b->held==1);b->temp_count++;*out=b->temp;return b->fail_temp?-72:0;}
static void delay(void*context,unsigned usec){
 struct backend*b=context;CHECK(b->held==1);CHECK(usec==BC250_CLOCK_SETTLE_US);
 CHECK(b->post_reads==b->delays+1); // one pause before each re-read, none before the first read
 b->delays++;
}
// Ramp model: after a clock request the next ramp_reads frequency reads lie strictly between the old clock and the
// requested one, evenly spaced; then the request.
static unsigned ramp_value(struct backend*b){
 unsigned k=b->ramp_reads-b->ramp_left+1,n=b->ramp_reads+1;
 return b->ramp_from<b->mhz ? b->ramp_from+(b->mhz-b->ramp_from)*k/n : b->ramp_from-(b->ramp_from-b->mhz)*k/n;
}
static int message(void*context,unsigned msg,unsigned param,unsigned*out){
 struct backend*b=context;CHECK(b->held==1);CHECK(b->temp_count==1);CHECK(b->count<MAXMSG);
 if(b->count>=MAXMSG)return -73;
 b->msg[b->count]=msg;b->param[b->count]=param;b->count++;
 if(b->fail_message==(int)b->count)return -74;
 if(msg==PPSMC_MSG_RequestGfxclk){
  // Independent operating-point oracle: a clock request must retain at least
  // the target voltage; a raised voltage must already have been read back.
  CHECK(b->vid<=b->target_vid);
  if(b->initial_vid>b->target_vid)CHECK(b->voltage_reads_after_force>0);
  b->ramp_from=b->mhz;b->ramp_left=b->ramp_reads;b->requested=1;
  b->mhz=param;
 } else if(msg==PPSMC_MSG_ForceGfxVid){
  if(param>b->vid)CHECK(b->mhz==b->target_mhz); // voltage-down after clock
  b->vid=param;
 } else if(msg==PPSMC_MSG_GetGfxFrequency){
  if(b->requested)b->post_reads++;
  if(b->ramp_left){*out=ramp_value(b);b->ramp_left--;}
  else *out=b->mhz;
 } else if(msg==PPSMC_MSG_GetGfxVid){
  *out=b->vid;
  if(b->count>2)b->voltage_reads_after_force++;
 }else{CHECK(0);return -75;}
 if(b->bad_read==b->count)*out+=b->read_delta?(unsigned)b->read_delta:1u;
 return 0;
}
static struct bc250_clock_io io(struct backend*b){struct bc250_clock_io r={b,begin,end,temperature,message,delay};return r;}
static struct backend setup(unsigned old_mhz,unsigned old_vid,unsigned mhz,unsigned mv){
 struct backend b;memset(&b,0,sizeof(b));
 b.temp=67000;b.mhz=old_mhz;b.vid=old_vid;b.initial_vid=old_vid;b.target_mhz=mhz;b.target_vid=(1550-mv)*160/1000;return b;
}
static unsigned tier; // the overclock tier positive() runs its transaction under (include/bc250_oc.h)
static void positive(unsigned old_mhz,unsigned old_vid,unsigned mhz,unsigned mv){
 struct backend b=setup(old_mhz,old_vid,mhz,mv);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);
 unsigned staged=old_vid>b.target_vid,at=staged?4:2;
 CHECK((tier?bc250_clock_prepare_ex(&c,tier,mhz,mv,0,&r):bc250_clock_prepare(&c,mhz,mv,&r))==0);
 CHECK(r.ready==1 && !r.status);
 CHECK(b.begin_count==1 && b.end_count==1 && !b.held && b.temp_count==1);
 CHECK(r.initial_mhz==old_mhz && r.initial_vid==old_vid && r.voltage_staged==staged);
 CHECK(r.messages_attempted==at+4 && r.messages_completed==at+4);
 CHECK(!r.settle_reads && !b.delays && b.post_reads==1);
 CHECK(b.msg[0]==PPSMC_MSG_GetGfxFrequency && !b.param[0]);
 CHECK(b.msg[1]==PPSMC_MSG_GetGfxVid && !b.param[1]);
 if(staged){
  CHECK(b.msg[2]==PPSMC_MSG_ForceGfxVid && b.param[2]==b.target_vid);
  CHECK(b.msg[3]==PPSMC_MSG_GetGfxVid && !b.param[3] && r.staged_vid==b.target_vid);
 }
 CHECK(b.msg[at]==PPSMC_MSG_RequestGfxclk && b.param[at]==mhz);
 CHECK(b.msg[at+1]==PPSMC_MSG_ForceGfxVid && b.param[at+1]==b.target_vid);
 CHECK(b.msg[at+2]==PPSMC_MSG_GetGfxFrequency && b.msg[at+3]==PPSMC_MSG_GetGfxVid);
 CHECK(r.observed_mhz==mhz && r.observed_vid==b.target_vid);
 CHECK(r.requested_mhz==mhz && r.requested_mv==mv && r.temperature_mc==67000);
}
// The clock reads 'reads' times on its way before it arrives. Within the budget the transaction waits for it; past
// the budget it is MISMATCH with the request left standing (no rollback), the last reading on the way.
static void ramp(unsigned old_mhz,unsigned old_vid,unsigned mhz,unsigned mv,unsigned reads,int with_delay){
 struct backend b=setup(old_mhz,old_vid,mhz,mv);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);
 unsigned staged=old_vid>b.target_vid,at=staged?4:2,settled=reads<=BC250_CLOCK_SETTLE_READS,i;
 unsigned n=settled?reads:BC250_CLOCK_SETTLE_READS;
 if(!with_delay)c.delay=NULL;
 b.ramp_reads=reads;
 CHECK(bc250_clock_prepare(&c,mhz,mv,&r)==(settled?0:BC250_CLOCK_MISMATCH));
 CHECK(r.ready==settled && r.settle_reads==n && b.post_reads==n+1 && b.delays==(with_delay?n:0u));
 CHECK(r.messages_attempted==at+4+n && r.messages_completed==r.messages_attempted);
 CHECK(b.msg[at]==PPSMC_MSG_RequestGfxclk && b.msg[at+1]==PPSMC_MSG_ForceGfxVid);
 for(i=0;i<=n;i++)CHECK(b.msg[at+2+i]==PPSMC_MSG_GetGfxFrequency);
 CHECK(b.msg[at+3+n]==PPSMC_MSG_GetGfxVid && r.observed_vid==b.target_vid);
 CHECK(b.mhz==mhz && b.vid==b.target_vid && b.end_count==1 && !b.held);
 if(settled)CHECK(r.observed_mhz==mhz);
 else if(old_mhz<mhz)CHECK(r.observed_mhz>=old_mhz && r.observed_mhz<mhz);
 else CHECK(r.observed_mhz<=old_mhz && r.observed_mhz>mhz);
}
// A point the tier does not admit: refused before the first message, the lock never taken.
static void refused(unsigned t,unsigned mhz,unsigned mv){
 struct backend b=setup(2000,88,mhz,mv);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);
 CHECK(bc250_clock_prepare_ex(&c,t,mhz,mv,0,&r)==BC250_CLOCK_INVALID);
 CHECK(!r.ready && !b.count && !b.begin_count && b.mhz==2000 && b.vid==88);
}
static void test_oc_tiers(void){
 unsigned t,mhz;
 // The overclock rows: fixed voltages, VID by the SVI2 formula, above the plain ceiling and under the absolute cap.
 CHECK(bc250_clock_points[31].mhz==2050 && bc250_clock_points[31].mv==1025 && bc250_clock_points[31].vid==84);
 CHECK(bc250_clock_points[32].mhz==2100 && bc250_clock_points[32].mv==1050 && bc250_clock_points[32].vid==80);
 CHECK(bc250_clock_points[33].mhz==2150 && bc250_clock_points[33].mv==1050 && bc250_clock_points[33].vid==80);
 CHECK(bc250_clock_points[34].mhz==2200 && bc250_clock_points[34].mv==1050 && bc250_clock_points[34].vid==80);
 CHECK(bc250_clock_points[35].mhz==2250 && bc250_clock_points[35].mv==1063 && bc250_clock_points[35].vid==77);
 CHECK(bc250_clock_points[36].mhz==2300 && bc250_clock_points[36].mv==1075 && bc250_clock_points[36].vid==76);
 for(t=BC250_CLOCK_LEVELS;t<BC250_CLOCK_ALL_LEVELS;t++)
  CHECK(bc250_clock_points[t].vid==bc250_clock_vid(bc250_clock_points[t].mv) &&
        bc250_clock_points[t].mv<=BC250_CLOCK_OC_CEILING_MV && bc250_clock_points[t].mv>=bc250_clock_points[t-1].mv);
 // The tier none admits nothing above 2000 MHz, whatever the voltage; the plain table is the same under every tier.
 for(mhz=2000;mhz<=2600;mhz+=25)for(t=0;t<4;t++){
  unsigned mv;
  for(mv=900;mv<=1129;mv++){
   int plain=bc250_clock_point_allowed_ex(mhz,mv,0),ok=bc250_clock_point_allowed_tier_ex(t,mhz,mv,0);
   if(mhz<=2000)CHECK(ok==plain);
   else {
    unsigned top=t==1?2200u:t==2?2300u:2000u;
    int want=mhz<=top && mhz%BC250_CLOCK_STEP_MHZ==0 && mv==bc250_clock_points[(mhz-BC250_CLOCK_MIN_MHZ)/BC250_CLOCK_STEP_MHZ].mv;
    CHECK(ok==want);
   }
  }
 }
 refused(0,2050,1025);
 refused(0,2100,1050);
 refused(7,2100,1050);  // an unknown tier is the tier none
 refused(1,2250,1063);  // air stops at 2200
 refused(1,2300,1075);  // air stops at 2200
 refused(1,2200,1075);  // a point carries its own voltage, never another
 refused(2,2300,1100);
 refused(2,2400,1100);
 // Under a tier the overclock points go through the same transaction, sent without the import (direct_commit):
 // the voltage first, then the clock, and back.
 tier=2;
 positive(2000,88,2050,1025);
 positive(2000,88,2100,1050);
 positive(2000,88,2250,1063);
 positive(2000,88,2300,1075);
 positive(1000,116,2300,1075);
 positive(2300,76,2000,1000);
 positive(2300,76,1000,820);
 positive(2300,76,800,820);   // the thermal cap from the top to the bottom
 positive(1000,116,1550,927); // a plain 50 MHz point under a tier is a plain point
 positive(1000,116,1500,919); // a plain point under a tier is a plain point
 tier=1;
 positive(2000,88,2150,1050);
 positive(2000,88,2200,1050);
 positive(2200,80,2100,1050);
 tier=0;
}
// The voltage of each clock under a curve. The table is the reference here, not the formula: the ten rows between
// two anchors are the middle of their neighbours, rounded up, and were worked out before the formula existed.
static void test_curve_voltages(void){
 struct bc250_clock_curve line,wide,other;unsigned i;
 bc250_clock_curve_default(&line);
 for(i=0;i<BC250_CURVE_POINTS;i++)wide.mv[i]=740u+i*17u; // an odd step, so that each middle is rounded
 for(i=0;i<BC250_CLOCK_LEVELS;i++)CHECK(bc250_clock_curve_mv(&line,i)==bc250_clock_points[i].mv);
 CHECK(bc250_clock_curve_mv(&wide,10)==740u && bc250_clock_curve_mv(&wide,11)==749u && bc250_clock_curve_mv(&wide,12)==757u);
 CHECK(bc250_clock_curve_mv(&wide,29)==902u && bc250_clock_curve_mv(&wide,30)==910u);
 // No curve reaches the overclock rows, and a level outside the table gets the voltage of 2000 MHz.
 for(i=BC250_CLOCK_LEVELS;i<BC250_CLOCK_ALL_LEVELS;i++)CHECK(bc250_clock_curve_mv(&wide,i)==bc250_clock_points[i].mv);
 CHECK(bc250_clock_curve_mv(&wide,BC250_CLOCK_ALL_LEVELS)==910u);
 // Below 1000 MHz: the voltage of the first anchor from 700 mV on, else the 820 mV of the table.
 wide.mv[0]=700u;CHECK(bc250_clock_curve_mv(&wide,9)==700u && bc250_clock_curve_mv(&wide,0)==700u);
 wide.mv[0]=699u;CHECK(bc250_clock_curve_mv(&wide,9)==820u);
 CHECK(bc250_clock_curve_mv(NULL,9)==820u);
 // One millivolt at any anchor makes another curve. The anchor of 1000 MHz can stay at 820 mV in a wide curve.
 CHECK(bc250_clock_curve_is_default(&line));
 for(i=0;i<BC250_CURVE_POINTS;i++){other=line;other.mv[i]--;CHECK(!bc250_clock_curve_is_default(&other));}
 CHECK(bc250_clock_curve_check_ex(&line,1,NULL)==BC250_CLOCK_CURVE_OK);
}
// The checksum of a curve is stored in the registry and is compared after an update of the driver. These values
// come from a separate program, so a change of the algorithm fails here and not on a computer with a stored curve.
static void test_curve_checksum(void){
 // A curve whose two sums are both zero: the answer must not be 0, which means "no mark".
 static const struct bc250_clock_curve zero={{719,724,767,795,848,865,899,960,973,978,997}};
 struct bc250_clock_curve c;unsigned i;
 bc250_clock_curve_default(&c);CHECK(bc250_clock_curve_checksum(&c)==0x3316u);
 c.mv[0]=819u;CHECK(bc250_clock_curve_checksum(&c)==0x1D15u);
 for(i=0;i<BC250_CURVE_POINTS;i++)c.mv[i]=740u+i*16u;
 CHECK(bc250_clock_curve_checksum(&c)==0x2205u);
 for(i=0;i<BC250_CURVE_POINTS;i++)c.mv[i]=700u;
 CHECK(bc250_clock_curve_checksum(&c)==0xDAD7u);
 CHECK(bc250_clock_curve_check_ex(&zero,1,NULL)==BC250_CLOCK_CURVE_OK && bc250_clock_curve_checksum(&zero)==0xFFFFu);
}
// No callback is optional but the delay: a missing one is refused before the lock is taken.
static void test_missing_callbacks(void){
 unsigned i;
 for(i=0;i<5;i++){
  struct backend b=setup(1000,116,1000,820);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);
  if(i==0)c.begin=NULL;
  if(i==1)c.end=NULL;
  if(i==2)c.temperature=NULL;
  if(i==3)c.message=NULL;
  CHECK(bc250_clock_prepare(i<4?&c:NULL,1000,820,&r)==BC250_CLOCK_INVALID && !r.ready);
  CHECK(bc250_clock_observe(i<4?&c:NULL,&r)==BC250_CLOCK_INVALID && !r.ready);
  CHECK(!b.begin_count && !b.temp_count && !b.count);
 }
}
// The first reading after a request can still be the old clock. That is on the way too, up and down.
static void test_clock_not_moved_yet(void){
 unsigned down;
 for(down=0;down<2;down++){
  unsigned from=down?1200u:1000u,to=down?1000u:1200u,mv=down?820u:860u;
  struct backend b=setup(from,down?110:116,to,mv);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);
  b.ramp_reads=1;b.bad_read=down?5:7;b.read_delta=down?100:-100; // the model gives 1100: make it the old clock
  CHECK(bc250_clock_prepare(&c,to,mv,&r)==0);
  CHECK(r.ready && r.settle_reads==1 && b.delays==1 && r.observed_mhz==to);
 }
}
int main(void){
 unsigned path,step;
 test_oc_tiers();
 test_curve_voltages();
 test_curve_checksum();
 test_missing_callbacks();
 test_clock_not_moved_yet();
 positive(1000,116,1500,919); // voltage up, then clock up
 // The points under the lab floor (900 and 800 MHz for the thermal cap, 0.7.205; 500 MHz for the idle
 // state, 0.7.207): the same voltage
 // as the floor, so no staging, and the same two messages, sent without the import (direct_commit).
 positive(1000,116,900,820);   // the lab floor down to 900 MHz
 positive(1000,116,800,820);   // and to 800 MHz
 positive(800,116,1000,820);   // back to the lab floor
 positive(1000,116,500,820);   // the lab floor down to the idle point of 0.7.207
 positive(500,116,1000,820);   // and back up from it
 positive(800,116,500,820);    // between two points under the floor, both at 820 mV
 positive(900,116,800,820);
 positive(800,116,900,820);
 positive(2000,88,800,820);    // the ceiling to the bottom: clock first, then voltage down
 positive(1500,104,1000,820); // clock down, then voltage down
 positive(1000,116,1000,820); // repeated startup
 positive(1000,100,1500,919); // already sufficient voltage
 positive(1000,136,1000,820); // voltage-only increase
 positive(1000,255,1000,820); // the last code of the eight-bit voltage field is still a reading
 positive(1500,116,1000,900); // mixed directions still stages voltage up
 ramp(1000,116,1200,860,3,1);                        // trial 140's raise: 1029 MHz right after the commit
 ramp(1000,116,1200,860,1,0);                        // no delay callback: re-read at once
 ramp(1000,116,2000,1000,BC250_CLOCK_SETTLE_READS,1); // the whole budget, floor to ceiling
 ramp(1000,116,1200,860,BC250_CLOCK_SETTLE_READS+1,1); // never arrives
 ramp(1200,110,1000,820,2,1);                        // a lowering that ramps is waited for the same way
 ramp(1000,116,800,820,2,1);                         // a sub-floor lowering ramps the same way
 ramp(800,116,1000,820,3,1);
 ramp(1200,110,1000,820,BC250_CLOCK_SETTLE_READS+7,0);
 for(path=0;path<2;path++)for(step=1;step<=(path?8u:6u);step++){
  struct backend b=setup(path?1000:1500,path?116:104,path?1500:1000,path?919:820);
  struct bc250_clock_report r;struct bc250_clock_io c=io(&b);b.fail_message=(int)step;
  CHECK(bc250_clock_prepare(&c,b.target_mhz,path?919:820,&r)==-74);CHECK(!r.ready);
  CHECK(r.messages_attempted==step && r.messages_completed==step-1);
  CHECK(b.count==step && b.end_count==1 && !b.held);
  if(path && step<=4)CHECK(b.mhz==1000); // no early frequency request
  if(!path && step==4)CHECK(b.mhz==1000 && b.vid==104); // keep completed downclock
 }
 {struct backend b=setup(1000,116,1200,860);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);
  // A transport failure on a re-read ends the transaction there.
  b.ramp_reads=3;b.fail_message=9;
  CHECK(bc250_clock_prepare(&c,1200,860,&r)==-74);CHECK(!r.ready && r.settle_reads==2 && b.delays==2);
  CHECK(r.messages_attempted==9 && r.messages_completed==8 && b.end_count==1 && !b.held);
 }
 for(step=4;step<=8;step+=2){
  struct backend b=setup(1000,116,1500,919);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);
  b.bad_read=step==6?7:step;
  CHECK(bc250_clock_prepare(&c,1500,919,&r)==BC250_CLOCK_MISMATCH);CHECK(!r.ready && b.end_count==1 && !b.held);
  CHECK(!r.settle_reads && !b.delays); // 1501 is past the request, not on the way: no re-read
  if(step==4)CHECK(b.mhz==1000 && b.count==4);
 }
 {struct backend b=setup(1000,116,1200,860);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);
  // Below where it started is not on the way up either.
  b.bad_read=7;b.read_delta=-201;
  CHECK(bc250_clock_prepare(&c,1200,860,&r)==BC250_CLOCK_MISMATCH);
  CHECK(!r.ready && r.observed_mhz==999 && !r.settle_reads && b.count==8);
 }
 {struct backend b=setup(1000,116,1000,820);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);
  // Nothing is on the way when the clock does not change.
  b.bad_read=5;
  CHECK(bc250_clock_prepare(&c,1000,820,&r)==BC250_CLOCK_MISMATCH);
  CHECK(!r.ready && r.observed_mhz==1001 && !r.settle_reads && b.count==6);
 }
 for(step=0;step<2;step++){
  struct backend b=setup(step?1000:0,step?256:116,1000,820);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);
  CHECK(bc250_clock_prepare(&c,1000,820,&r)==BC250_CLOCK_STATE_INVALID);CHECK(b.count==2 && !r.ready && b.end_count==1);
 }
 // The limit is 87 C (since 2026-10-01; 85 C before; clock_hot_is_87c): refused from 87000 mC on,
 // carried out at 86999.
 {struct backend b=setup(1000,116,1500,919);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);b.temp=87000;
  // Hot: a raise is refused after the two readbacks and before any request.
  CHECK(bc250_clock_prepare(&c,1500,919,&r)==BC250_CLOCK_TOO_HOT);CHECK(!r.ready && b.count==2 && b.end_count==1);
  CHECK(b.mhz==1000 && b.vid==116 && r.initial_mhz==1000 && r.initial_vid==116 && r.temperature_mc==87000);
  b.temp=67000;b.fail_temp=1;CHECK(bc250_clock_prepare(&c,1000,820,&r)==-72);CHECK(!r.ready && b.count==2 && b.end_count==2);
 }
 for(step=0;step<2;step++){
  // One millidegree under the limit, and the old 85 C limit: the same raise goes through, voltage first.
  struct backend b=setup(1000,116,1500,919);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);b.temp=step?85000:86999;
  CHECK(bc250_clock_prepare(&c,1500,919,&r)==0);CHECK(r.ready && b.mhz==1500 && b.vid==b.target_vid && r.voltage_staged);
  CHECK(r.temperature_mc==(step?85000:86999) && b.end_count==1 && !b.held);
 }
 {struct backend b=setup(1000,136,1000,820);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);b.temp=87000;
  // A voltage-only raise is a raise as well, at the limit itself and above it.
  CHECK(bc250_clock_prepare(&c,1000,820,&r)==BC250_CLOCK_TOO_HOT);CHECK(!r.ready && b.count==2 && b.vid==136);
  b.temp=90000;b.count=0;b.temp_count=0;
  CHECK(bc250_clock_prepare(&c,1000,820,&r)==BC250_CLOCK_TOO_HOT);CHECK(!r.ready && b.count==2 && b.vid==136);
 }
 {struct backend b=setup(2000,88,1000,820);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);b.temp=95000;
  // A hot part can always be clocked down: frequency first, then voltage.
  CHECK(bc250_clock_prepare(&c,1000,820,&r)==0);CHECK(r.ready && b.mhz==1000 && b.vid==116 && r.temperature_mc==95000);
  CHECK(b.msg[2]==PPSMC_MSG_RequestGfxclk && b.msg[3]==PPSMC_MSG_ForceGfxVid);
 }
 {struct backend b=setup(2000,88,1500,919);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);b.temp=88000;
  CHECK(bc250_clock_prepare(&c,1500,919,&r)==0);CHECK(r.ready && b.mhz==1500 && b.vid==100);
 }
 {struct backend b=setup(1500,100,1500,919);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);b.temp=88000;
  // The point that already runs is no raise: it can be requested again when the part is hot.
  CHECK(bc250_clock_prepare(&c,1500,919,&r)==0);CHECK(r.ready && b.mhz==1500 && b.vid==100 && !r.voltage_staged);
 }
 {struct backend b=setup(1000,116,800,820);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);b.temp=88000;
  // The reason the sub-floor exists: at 88 C the lab floor goes down to 800 MHz, voltage unchanged.
  CHECK(bc250_clock_prepare(&c,800,820,&r)==0);CHECK(r.ready && b.mhz==800 && b.vid==116 && !r.voltage_staged);
  CHECK(b.msg[2]==PPSMC_MSG_RequestGfxclk && b.param[2]==800 && b.msg[3]==PPSMC_MSG_ForceGfxVid && b.param[3]==116);
  b.temp=95000;b.count=0;b.temp_count=0;
  CHECK(bc250_clock_prepare(&c,800,820,&r)==0);CHECK(r.ready); // 95 C: a lowering to a standing point still goes
 }
 {struct backend b=setup(500,116,1000,820);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);b.temp=95000;
  // The same exception covers the idle point of 0.7.207: 500 -> 1000 MHz at 820 mV is reachable at any
  // temperature, so a GPU that gets work while hot is never stuck at the idle clock.
  CHECK(bc250_clock_prepare(&c,1000,820,&r)==0);CHECK(r.ready && b.mhz==1000 && b.vid==116 && !r.voltage_staged);
 }
 {struct backend b=setup(800,116,1000,820);struct bc250_clock_report r;struct bc250_clock_io c=io(&b);b.temp=87000;
  // Hot, and 800 -> 1000 MHz is a raise, but it is the gate's one exception (0.7.205): a request up to the lab
  // floor that does not raise the voltage goes through at any temperature, so the one point this part is known
  // to run at is always reachable. Without it the fixed start/resume request (SmuPrepareClock), the stop and
  // power-down applies and the resync would all fail from a thermal-only point at a hot part.
  CHECK(bc250_clock_prepare(&c,1000,820,&r)==0);CHECK(r.ready && b.mhz==1000 && b.vid==116 && !r.voltage_staged);
  b.temp=95000;b.count=0;b.temp_count=0;b.mhz=900;b.vid=116;b.target_mhz=1000;b.target_vid=116;
  CHECK(bc250_clock_prepare(&c,1000,820,&r)==0);CHECK(r.ready && b.mhz==1000); // 95 C: still reachable
  // The exception is that narrow: above the floor the gate refuses as before, and so does a voltage raise.
  b.temp=87000;b.count=0;b.temp_count=0;b.mhz=800;b.vid=116;b.target_mhz=1100;b.target_vid=113;
  CHECK(bc250_clock_prepare(&c,1100,840,&r)==BC250_CLOCK_TOO_HOT);CHECK(!r.ready && b.mhz==800 && b.vid==116);
  b.count=0;b.temp_count=0;b.vid=120;b.target_mhz=1000;b.target_vid=116;
  CHECK(bc250_clock_prepare(&c,1000,820,&r)==BC250_CLOCK_TOO_HOT);CHECK(!r.ready && b.mhz==800 && b.vid==120);
 }
 positive(1000,116,2000,1000); // the ceiling from the floor: VID 88 staged before the clock
 positive(2000,88,1000,820);   // and back
 // 0.7.210, the undervolt band: a curve asks for a voltage under the table's line at the same clock, and the
 // transaction is the same one, with the staging rule unchanged (down after the clock, up before it).
 positive(1000,116,2000,bc250_clock_floor_mv_ex(2000,0));
 positive(2000,88,1500,bc250_clock_floor_mv_ex(1500,0));
 positive(1500,bc250_clock_vid(bc250_clock_floor_mv_ex(1500,0)),1500,bc250_clock_min_mv(1500));
 {struct backend b={0};struct bc250_clock_report r;struct bc250_clock_io c=io(&b);b.fail_begin=1;
  CHECK(bc250_clock_prepare(&c,1000,820,&r)==-71);CHECK(!r.ready && !b.end_count && !b.count && !b.temp_count);
 }
 {struct backend b={0};struct bc250_clock_report r;struct bc250_clock_io c=io(&b);
  CHECK(bc250_clock_prepare(&c,1501,820,&r)==BC250_CLOCK_INVALID);    // off the 50 MHz grid
  CHECK(bc250_clock_prepare(&c,2100,1000,&r)==BC250_CLOCK_INVALID);   // above the ceiling clock
  CHECK(bc250_clock_prepare(&c,400,820,&r)==BC250_CLOCK_INVALID);     // below the table's lowest clock
  CHECK(bc250_clock_prepare(&c,450,820,&r)==BC250_CLOCK_INVALID);     // below the table
  CHECK(bc250_clock_prepare(&c,725,820,&r)==BC250_CLOCK_INVALID);     // off the 50 MHz grid, below the floor
  CHECK(bc250_clock_prepare(&c,500,819,&r)==BC250_CLOCK_INVALID);     // no undervolt under the lab floor
  CHECK(bc250_clock_prepare(&c,800,819,&r)==BC250_CLOCK_INVALID);
  CHECK(bc250_clock_prepare(&c,900,819,&r)==BC250_CLOCK_INVALID);
  CHECK(bc250_clock_prepare(&c,1000,1001,&r)==BC250_CLOCK_INVALID);   // above the ceiling voltage
  CHECK(bc250_clock_prepare(&c,1000,819,&r)==BC250_CLOCK_INVALID);    // below the table
  // 0.7.210: from the lab floor up, a point may stand BC250_CURVE_UNDERVOLT_MV under the table's line, so these
  // two are a millivolt deeper than the band admits at their clock (bc250_clock_floor_mv_ex).
  CHECK(bc250_clock_prepare(&c,1500,bc250_clock_floor_mv_ex(1500,0)-1u,&r)==BC250_CLOCK_INVALID);
  CHECK(bc250_clock_prepare(&c,2000,bc250_clock_floor_mv_ex(2000,0)-1u,&r)==BC250_CLOCK_INVALID);
  CHECK(bc250_clock_floor_mv_ex(1500,0)==bc250_clock_min_mv(1500)-BC250_CURVE_UNDERVOLT_MV);
  CHECK(bc250_clock_floor_mv_ex(1000,0)==BC250_CLOCK_FLOOR_MV && bc250_clock_floor_mv_ex(500,0)==BC250_CLOCK_FLOOR_MV);
  // The band's depth as literals (0.7.211). Every assertion above is written in terms of the constant itself,
  // so a mutation of BC250_CURVE_UNDERVOLT_MV was tautological and 301 million checks did not see it. These
  // three are the table's line at those clocks less 25 mV, worked out by hand: 919 - 25 at 1500 MHz, 1000 - 25
  // at 2000 MHz, and the floor at 1000 MHz where no curve may act at all. The absolute 820 mV clamp bounds the
  // damage; this is what bounds the request, so that one typed digit cannot ask for 820 mV at 2000 MHz.
  CHECK(bc250_clock_floor_mv_ex(1500,0)==894u);
  CHECK(bc250_clock_floor_mv_ex(2000,0)==975u);
  CHECK(bc250_clock_floor_mv_ex(1000,0)==820u);
  CHECK(bc250_clock_min_mv(1500)==919u && bc250_clock_min_mv(2000)==1000u);
  CHECK(!b.begin_count && !b.count && !r.ready);
  c.end=NULL;CHECK(bc250_clock_prepare(&c,1000,820,&r)==BC250_CLOCK_INVALID);CHECK(!b.begin_count);
 }
 // Issue #48: opt-in wide GPU undervolt (700..1000 mV), monotonic midpoint interpolation, and hot-gate sub-floor.
 {
  struct bc250_clock_curve narrow, wide;
  unsigned int i, err_lvl = 0;
  // All 10 narrow-floor 50 MHz midpoints still satisfy the floor of their clock with [lo, hi] clamp.
  for(i=0;i<BC250_CURVE_POINTS;i++)
   narrow.mv[i]=bc250_clock_floor_mv_ex(BC250_CLOCK_FLOOR_MHZ+i*BC250_CURVE_STEP_MHZ,0);
  CHECK(bc250_clock_curve_check_ex(&narrow,0,&err_lvl)==BC250_CLOCK_CURVE_OK);
  for(i=0;i<BC250_CLOCK_LEVELS;i++) {
   unsigned int mv=bc250_clock_curve_mv(&narrow,i);
   CHECK(mv>=bc250_clock_floor_mv_ex(bc250_clock_points[i].mhz,0) && mv<=BC250_CLOCK_CEILING_MV);
   if(i<BC250_CURVE_FIRST_LEVEL)CHECK(mv==BC250_CLOCK_FLOOR_MV);
  }
  // Wide curve: 740 mV at 1000 MHz up to 900 mV at 2000 MHz.
  for(i=0;i<BC250_CURVE_POINTS;i++) wide.mv[i]=740u+i*16u;
  CHECK(bc250_clock_curve_check_ex(&wide,0,&err_lvl)!=BC250_CLOCK_CURVE_OK);
  CHECK(bc250_clock_curve_check_ex(&wide,1,&err_lvl)==BC250_CLOCK_CURVE_OK && err_lvl==0);
  CHECK(bc250_clock_curve_checksum(&wide)!=0u);
  // Sub-floor 500..950 MHz tracks curve->mv[0] (740 mV) and 50 MHz midpoints stay monotonic in [lo, hi].
  for(i=0;i<BC250_CURVE_FIRST_LEVEL;i++) CHECK(bc250_clock_curve_mv(&wide,i)==740u);
  for(i=BC250_CURVE_FIRST_LEVEL;i<BC250_CLOCK_LEVELS;i++) {
   unsigned int mv=bc250_clock_curve_mv(&wide,i);
   CHECK(mv>=740u && mv<=900u);
   if(i>BC250_CURVE_FIRST_LEVEL) CHECK(mv>=bc250_clock_curve_mv(&wide,i-1u));
  }
  // Boundary refusals for wide_uv=1: <700 mV, >1000 mV, 1000 MHz > 820 mV, dip in voltage.
  {
   struct bc250_clock_curve bad=wide;
   bad.mv[0]=699u; CHECK(bc250_clock_curve_check_ex(&bad,1,&err_lvl)==BC250_CLOCK_CURVE_RANGE);
   bad=wide; bad.mv[0]=821u; bad.mv[1]=830u;
   CHECK(bc250_clock_curve_check_ex(&bad,1,&err_lvl)==BC250_CLOCK_CURVE_FLOOR);
   bad=wide; bad.mv[5]=bad.mv[4]-1u;
   CHECK(bc250_clock_curve_check_ex(&bad,1,&err_lvl)==BC250_CLOCK_CURVE_ORDER);
   bad=wide; bad.mv[10]=1001u;
   CHECK(bc250_clock_curve_check_ex(&bad,1,&err_lvl)==BC250_CLOCK_CURVE_RANGE);
   // Flat 700 mV curve: valid under wide_uv=1, non-zero checksum.
   for(i=0;i<BC250_CURVE_POINTS;i++) bad.mv[i]=700u;
   CHECK(bc250_clock_curve_check_ex(&bad,1,&err_lvl)==BC250_CLOCK_CURVE_OK);
   CHECK(bc250_clock_curve_checksum(&bad)!=0u);
  }
  // Prepare with wide_uv=1: admits 700..1000 mV and allows thermal downclock at >=87 C without voltage raise.
  {
   struct backend b=setup(1000,bc250_clock_vid(740),800,740);
   struct bc250_clock_report r; struct bc250_clock_io c=io(&b);
   b.temp=88000;
   CHECK(bc250_clock_prepare_ex(&c,BC250_OC_TIER_NONE,800,740,0,&r)==BC250_CLOCK_INVALID);
   CHECK(bc250_clock_prepare_ex(&c,BC250_OC_TIER_NONE,800,740,1,&r)==0);
   CHECK(r.ready && b.mhz==800 && b.vid==bc250_clock_vid(740) && !r.voltage_staged);
   // Return to 1000 MHz at same 740 mV while hot is allowed (floor exception, no voltage raise).
   b.count=0; b.temp_count=0; b.mhz=800; b.vid=bc250_clock_vid(740); b.target_mhz=1000; b.target_vid=bc250_clock_vid(740);
   CHECK(bc250_clock_prepare_ex(&c,BC250_OC_TIER_NONE,1000,740,1,&r)==0 && r.ready);
   // Raising voltage from 740 to 820 mV while hot is still refused (BC250_CLOCK_TOO_HOT).
   b.count=0; b.temp_count=0; b.mhz=1000; b.vid=bc250_clock_vid(740); b.target_mhz=1000; b.target_vid=116;
   CHECK(bc250_clock_prepare_ex(&c,BC250_OC_TIER_NONE,1000,820,1,&r)==BC250_CLOCK_TOO_HOT && !r.ready);
   // Below 700 mV is always refused even with wide_uv=1.
   b.temp=60000; b.count=0;
   CHECK(bc250_clock_prepare_ex(&c,BC250_OC_TIER_NONE,1000,699,1,&r)==BC250_CLOCK_INVALID);
  }
  // Passive telemetry-only observation (BC250_DPM_MODE_PASSIVE): zero SMU clock/voltage writes,
  // accepts arbitrary firmware-governed frequencies and hot die temperatures, fails closed on bad state.
  {
   struct backend b=setup(1735,94,1735,950);
   struct bc250_clock_report r; struct bc250_clock_io c=io(&b);
   b.temp=91000;
   CHECK(bc250_clock_observe(&c,&r)==0 && r.ready);
   CHECK(r.initial_mhz==1735 && r.observed_mhz==1735 && r.initial_vid==94 && r.observed_vid==94 && r.expected_vid==94);
   CHECK(r.requested_mhz==0 && r.requested_mv==0 && !r.voltage_staged && r.temperature_mc==91000);
   CHECK(b.count==2 && b.msg[0]==PPSMC_MSG_GetGfxFrequency && b.msg[1]==PPSMC_MSG_GetGfxVid);
   CHECK(b.begin_count==1 && b.end_count==1 && !b.held);
   // Zero MHz or VID > 255 fails closed (BC250_CLOCK_STATE_INVALID).
   b.count=0; b.temp_count=0; b.mhz=0; b.vid=94;
   CHECK(bc250_clock_observe(&c,&r)==BC250_CLOCK_STATE_INVALID && !r.ready);
   b.count=0; b.temp_count=0; b.mhz=1500; b.vid=256;
   CHECK(bc250_clock_observe(&c,&r)==BC250_CLOCK_STATE_INVALID && !r.ready);
   b.count=0; b.temp_count=0; b.vid=255; // the last code of the eight-bit field is a reading
   CHECK(bc250_clock_observe(&c,&r)==0 && r.ready && r.observed_vid==255);
   // A failed begin fails closed without leaking the lock.
   b.count=0; b.temp_count=0; b.fail_begin=1;
   CHECK(bc250_clock_observe(&c,&r)==-71 && !r.ready && !b.held);
  }
 }
 printf("clock policy: %d checks, %d failures\n",checks,failures);return failures?1:0;
}
