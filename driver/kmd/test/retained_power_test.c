/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Actual-source retained-owner tests. Kernel operations are ordered mock events.
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "plane_format.h"   /* M15.14: BC250_PLANE_FORMAT_* */
#ifndef _Inout_
#define _Inout_
#endif
#ifndef _In_
#define _In_
#endif
#ifndef _Out_opt_
#define _Out_opt_
#endif
#define RtlZeroMemory(p,n) memset((p),0,(n))
#include "power_drain.h"    /* BD-188: the bounded wait of the way down */
#include "flip_state.h"
#include "display_lifecycle.h"
typedef int BOOLEAN, NTSTATUS, KIRQL;
typedef unsigned UINT;
typedef unsigned long ULONG;
typedef unsigned long long ULONGLONG;
typedef long long LONGLONG;
typedef void* PVOID;
typedef BOOLEAN (*PKSYNCHRONIZE_ROUTINE)(PVOID);
typedef unsigned int D3DDDI_VIDEO_PRESENT_TARGET_ID;
#define KernelMode 0
typedef struct {long long QuadPart;} LARGE_INTEGER, PHYSICAL_ADDRESS;
typedef long LONG;
typedef long long LONG64;
#include "source_scanout.h"
#define TRUE 1
#define FALSE 0
#define PASSIVE_LEVEL 0
#define DISPATCH_LEVEL 2
#define STATUS_SUCCESS 0
#define STATUS_INVALID_DEVICE_STATE -1
#define STATUS_DEVICE_NOT_READY -2
#define STATUS_DEVICE_BUSY -3
#define STATUS_UNSUCCESSFUL -4
#define NT_SUCCESS(x) ((x)>=0)
static long InterlockedIncrement(volatile long*p){return ++*p;}
static long InterlockedExchange(volatile long*p,long v){long old=*p;*p=v;return old;}
static long InterlockedCompareExchange(volatile long*p,long v,long c){long old=*p;if(old==c)*p=v;return old;}
#include "otg_vsync.h"
#define BC250_WDDM_NODE_COUNT_MAX 3
#define BC250_WDDM_NODE_3D 0
#define BC250_WDDM_NODE_COMPUTE 2
#define BC250_WDDM_VSYNC_MS 16
/* The ring channel of one IB node, as much of wddm.c's BC250_WDDM_RING as these functions reach: the completion
 * queue, whose Count is "a job is on this ring", the held software fence, and the timer with its DPC. The queue
 * holds one entry because the only entry these functions read is the newest one. */
typedef struct {ULONG Seq;} BC250_GFX_COMPLETION;
typedef struct {int Count;BC250_GFX_COMPLETION Items[1];} BC250_GFX_COMPLETION_QUEUE;
typedef struct {
 BC250_GFX_COMPLETION_QUEUE Pending;
 int DeferredValid,TimerArmed,Timer,Dpc;
} BC250_WDDM_RING;
typedef struct {
 int Lock,Stopping,RetainedPowerPause,PagingHwPending;
 /* The two IB nodes (node 2: compute-node.md): a job on a ring or a fence held for it is outstanding work. */
 BC250_WDDM_RING Gfx,Compute;
 void *PagingHead,*PagingTail;
 int ReportActive,ReportAgain;
 int ActiveSubmissions[3],CompletionPending[3],PreemptionPending[3];
 int RefusalPending[3],RejectedPending[3],WatchdogFaulted[3];
 ULONG SourceCount;
 BC250_SOURCE_SCANOUT Source[BC250_SCANOUT_SOURCES];
 /* BD-188 D-2: the forced pause's record of lost work (before Objects: it may change, the fields after it may not). */
 ULONG PowerLostSeq[3],PowerLostWork;
 int VSyncArmed,VSyncTimer,PagingSubmitTimer,PagingDrainTimer;
 volatile long VSyncEnabled,WriterSyncFailed,FlipFlushes;
 int PagingSubmitDpc,PagingDrainDpc,VSyncDpc,ReportDpc;
 LARGE_INTEGER VSyncLast,VSyncFrequency;
 // Independent owner identities and fence history must survive byte for byte.
 void *Objects,*Aperture,*CaptureOwner;
 unsigned SubmittedFence[2],LastReportedFence[2],LastCompletedFence;
} BC250_WDDM;
typedef struct {
 BC250_WDDM *Wddm;
 int DcnVsyncArmed,SourceVisible,DcnBlanked,VidPnFlipEnabled;
 /* M15.14 (0.7.216.20): the plane format state; the retained pause makes the current format unknown. */
 int DcnPlaneFormats;unsigned long DcnPlaneFormat;
 volatile LONG OtgActiveMask,CommitBlankPending;
 BC250_OTG_VSYNC Otg[BC250_OTG_COUNT];
 BC250_DISPLAY_LIFECYCLE DisplayLifecycle;
 struct {
  void* DeviceHandle;
  NTSTATUS (*DxgkCbSynchronizeExecution)(void*,BOOLEAN(*)(void*),void*,ULONG,BOOLEAN*);
 } Dxgk;
} BC250_DEVICE;
static BC250_WDDM* WddmOf(BC250_DEVICE*d){return d?d->Wddm:NULL;}
static unsigned checks,failures,flushes,cancels,removes,arms,mmio,syncCalls,syncFailOnCall,syncFailFromCall,syncReturnFalseFromCall;
static int currentIrql,lockHeld,gfxReady=1,pagingReady=1,enableStatus,syncStatus,syncReturnFalse;
static BC250_WDDM *observed;
#define CHECK(x) do {checks++;if(!(x)){failures++;printf("FAIL %u: %s\n",__LINE__,#x);}}while(0)
static int KeGetCurrentIrql(void){return currentIrql;}
static void KeAcquireSpinLock(int*l,int*i){(void)l;CHECK(!lockHeld);lockHeld=1;*i=0;}
static void KeReleaseSpinLock(int*l,int i){(void)l;(void)i;CHECK(lockHeld);lockHeld=0;}
static void KeFlushQueuedDpcs(void){CHECK(!lockHeld);flushes++;}
static void KeCancelTimer(int*t){(void)t;CHECK(lockHeld);cancels++;}
static void KeRemoveQueueDpc(int*d){(void)d;CHECK(!lockHeld && observed->Stopping);removes++;}
static void KeSetTimerEx(int*t,LARGE_INTEGER d,int ms,int*k){(void)t;(void)k;CHECK(lockHeld && !observed->Stopping && d.QuadPart==-160000 && ms==16);arms++;}
static NTSTATUS MockSync(void*h,BOOLEAN(*f)(void*),void*c,ULONG msg,BOOLEAN*ret){
 (void)h;(void)msg;syncCalls++;
 if(syncFailOnCall && syncCalls==syncFailOnCall){*ret=FALSE;return STATUS_DEVICE_NOT_READY;}
 if(syncFailFromCall && syncCalls>=syncFailFromCall){*ret=FALSE;return STATUS_DEVICE_NOT_READY;}
 if(syncReturnFalseFromCall && syncCalls>=syncReturnFalseFromCall){*ret=FALSE;return 0;}
 if(syncStatus){*ret=FALSE;return syncStatus;}
 if(syncReturnFalse){*ret=FALSE;return 0;}
 *ret=f(c);return 0;
}
static BOOLEAN MockDcnVsyncOnLocked(PVOID ctx){
 BC250_DEVICE*d=(BC250_DEVICE*)ctx;
 Bc250OtgFlushPendingLocked(d->Otg);
 return TRUE;
}
static NTSTATUS DcnVsyncEnable(BC250_DEVICE*d,int on){
 CHECK(lockHeld);mmio++;
 if(enableStatus)return enableStatus;
 if(on){
  BOOLEAN ret=FALSE;NTSTATUS st;
  if(d->Dxgk.DxgkCbSynchronizeExecution==NULL)return STATUS_DEVICE_NOT_READY;
  st=d->Dxgk.DxgkCbSynchronizeExecution(d->Dxgk.DeviceHandle,MockDcnVsyncOnLocked,d,0,&ret);
  if(!NT_SUCCESS(st) || !ret)return NT_SUCCESS(st)?STATUS_DEVICE_NOT_READY:st;
 }
 d->DcnVsyncArmed=on;return 0;
}
static int GfxSubmitReady(BC250_DEVICE*d){(void)d;CHECK(!lockHeld);return gfxReady;}
static int GfxPagingSubmitReady(BC250_DEVICE*d){(void)d;CHECK(!lockHeld);return pagingReady;}
static LONGLONG InterlockedExchange64(volatile LONGLONG*p,LONGLONG v){LONGLONG old=*p;CHECK(lockHeld);*p=v;return old;}
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER*f){LARGE_INTEGER n={1234};f->QuadPart=1000000;return n;}
/* BD-188 drain model: the interrupt clock moves only in the delay. stepTicks is how far one 1 ms delay really moves
 * it (the timer resolution can make it 15.6 ms). completeAfter > 0: the pending job completes on its normal path
 * (here: the gfx queue empties) in that delay. delays stops at a hard limit so that an unbounded wait ends the test. */
static ULONGLONG interruptTime=0,stepTicks=10000;
static unsigned delays,completeAfter,logs,delayLimitHit,completeWriterAfter;
static ULONGLONG KeQueryInterruptTime(void){return interruptTime;}
static NTSTATUS KeDelayExecutionThread(int mode,int alertable,LARGE_INTEGER*interval){
 (void)mode;(void)alertable;CHECK(!lockHeld && interval->QuadPart==-10000);
 delays++;interruptTime+=stepTicks;
 if(completeAfter && delays==completeAfter) observed->Gfx.Pending.Count=0;
 if(completeWriterAfter && delays==completeWriterAfter) observed->Source[1].WriterActive=FALSE;
 if(delays>=100000){delayLimitHit=1;observed->Gfx.Pending.Count=0;observed->WatchdogFaulted[0]=0;observed->Source[1].WriterActive=FALSE;}
 return 0;}
static void GuardLog(const char*f,...){(void)f;logs++;}
/* BD-188 D-2: the newest job of each ring queue (an empty queue: none), and the restore answer with lost work. */
static int restoredLost=1;
static unsigned inserts,requeues;
/* The ring selectors of wddm.c, stubbed on this harness's own two rings. The pending answer is the production
 * one - the node's completion queue is not empty - with this harness's rule that the caller holds the lock. */
static const BC250_WDDM_RING*WddmRingRead(const BC250_WDDM*w,UINT n){return n==BC250_WDDM_NODE_COMPUTE?&w->Compute:&w->Gfx;}
static BC250_GFX_COMPLETION_QUEUE*WddmRingQueue(BC250_WDDM*w,UINT n){return (BC250_GFX_COMPLETION_QUEUE*)&WddmRingRead(w,n)->Pending;}
static int WddmRingPendingLocked(const BC250_WDDM*w,UINT n){CHECK(lockHeld);return WddmRingRead(w,n)->Pending.Count!=0;}
static BC250_GFX_COMPLETION*Bc250GfxQueueTail(BC250_GFX_COMPLETION_QUEUE*q){return q->Count?&q->Items[0]:NULL;}
static int GfxSubmitRestoredWithLostWork(BC250_DEVICE*d){(void)d;CHECK(!lockHeld);return restoredLost;}
static int KeInsertQueueDpc(int*k,void*a,void*b){(void)k;(void)a;(void)b;CHECK(lockHeld&&!observed->Stopping);inserts++;return 1;}
static void WddmRequeuePagingDrain(BC250_WDDM*w){(void)w;CHECK(!lockHeld&&!observed->Stopping);requeues++;}
static void WddmWuCloseEpochRetiredLocked(const BC250_DEVICE*d,BC250_WDDM*w,const BC250_SOURCE_SCANOUT*s,ULONG g){(void)d;(void)w;(void)s;(void)g;}
/* ACTUAL_SOURCE */
static void setup(BC250_DEVICE*d,BC250_WDDM*w){
 memset(w,0,sizeof(*w));memset(d,0,sizeof(*d));d->Wddm=w;observed=w;
 d->DcnBlanked=1;d->VidPnFlipEnabled=1;d->DcnVsyncArmed=1;
 d->Dxgk.DeviceHandle=d;d->Dxgk.DxgkCbSynchronizeExecution=MockSync;
 w->SourceCount=1u;
 w->VSyncEnabled=1;w->Objects=d;w->Aperture=&w->Lock;w->CaptureOwner=&w->Objects;
 w->SubmittedFence[0]=123;w->SubmittedFence[1]=456;
 w->LastReportedFence[0]=123;w->LastReportedFence[1]=456;w->LastCompletedFence=456;
 flushes=cancels=removes=arms=mmio=syncCalls=syncFailOnCall=syncFailFromCall=syncReturnFalseFromCall=0;currentIrql=enableStatus=syncStatus=syncReturnFalse=0;gfxReady=pagingReady=1;
 delays=completeAfter=completeWriterAfter=logs=delayLimitHit=0;stepTicks=10000;
 Bc250DisplayLifecycleReset(&d->DisplayLifecycle);
 inserts=requeues=0;restoredLost=1;
}
static void retained(BC250_WDDM*w,const BC250_WDDM*before){
 size_t off=offsetof(BC250_WDDM,Objects);
 CHECK(memcmp((char*)w+off,(const char*)before+off,sizeof(*w)-off)==0);
}
int main(void){
 BC250_DEVICE d;BC250_WDDM w,before;unsigned i;
 const size_t scalar[]={offsetof(BC250_WDDM,Gfx.Pending.Count),offsetof(BC250_WDDM,Gfx.DeferredValid),offsetof(BC250_WDDM,PagingHwPending),offsetof(BC250_WDDM,ReportActive),offsetof(BC250_WDDM,ReportAgain),
                         offsetof(BC250_WDDM,Compute.Pending.Count),offsetof(BC250_WDDM,Compute.DeferredValid)};
 const size_t arrays[]={offsetof(BC250_WDDM,ActiveSubmissions),offsetof(BC250_WDDM,CompletionPending),offsetof(BC250_WDDM,PreemptionPending),offsetof(BC250_WDDM,RefusalPending),offsetof(BC250_WDDM,RejectedPending),offsetof(BC250_WDDM,WatchdogFaulted)};
 setup(&d,&w);before=w;
 d.DcnPlaneFormats=1;d.DcnPlaneFormat=BC250_PLANE_FORMAT_ABGR8888;
 CHECK(WddmSuspendRetained(&d)==0 && w.Stopping && w.RetainedPowerPause && w.Source[0].PrimaryNeedsRestore);
 /* M15.14: the format registers may change with the address over power loss, so the next flip writes them. */
 CHECK(d.DcnPlaneFormat==BC250_PLANE_FORMAT_NONE);
 // KMD172: + paging drain timer; the compute node: + its poll timer and DPC.
 CHECK(d.Wddm==&w && !d.DcnVsyncArmed && flushes==2 && cancels==5 && removes==6);
 retained(&w,&before);
 CHECK(WddmSuspendRetained(&d)==0 && cancels==5 && removes==6);
 gfxReady=0;CHECK(WddmResumeRetained(&d)==STATUS_DEVICE_NOT_READY && w.Stopping);gfxReady=1;
 pagingReady=0;CHECK(WddmResumeRetained(&d)==STATUS_DEVICE_NOT_READY && w.Stopping);pagingReady=1;
 d.SourceVisible=1;CHECK(WddmResumeRetained(&d)==STATUS_DEVICE_NOT_READY);d.SourceVisible=0;
 d.DcnBlanked=0;CHECK(WddmResumeRetained(&d)==STATUS_DEVICE_NOT_READY);d.DcnBlanked=1;
 enableStatus=-9;CHECK(WddmResumeRetained(&d)==-9 && w.Stopping && w.RetainedPowerPause);enableStatus=0;
 CHECK(WddmResumeRetained(&d)==0 && !w.Stopping && !w.RetainedPowerPause && d.DcnVsyncArmed);
 CHECK(!d.SourceVisible && d.DcnBlanked && d.Wddm==&w);retained(&w,&before);
 CHECK(WddmResumeRetained(&d)==STATUS_INVALID_DEVICE_STATE);
 // Every independent outstanding-work shape must prevent suspend, unchanged.
 for(i=0;i<sizeof(scalar)/sizeof(scalar[0]);i++){
  setup(&d,&w);*(int*)((char*)&w+scalar[i])=1;before=w;
  CHECK(WddmSuspendRetained(&d)==STATUS_DEVICE_BUSY);CHECK(!memcmp(&w,&before,sizeof(w)) && !cancels && !mmio);
 }
 for(i=0;i<sizeof(arrays)/sizeof(arrays[0]);i++){unsigned n;for(n=0;n<3;n++){
  setup(&d,&w);((int*)((char*)&w+arrays[i]))[n]=1;before=w;
  CHECK(WddmSuspendRetained(&d)==STATUS_DEVICE_BUSY);CHECK(!memcmp(&w,&before,sizeof(w)) && !removes);
 }}
 setup(&d,&w);w.PagingHead=&d;before=w;CHECK(WddmSuspendRetained(&d)==STATUS_DEVICE_BUSY);CHECK(!memcmp(&w,&before,sizeof(w)));
 setup(&d,&w);w.PagingTail=&d;CHECK(WddmSuspendRetained(&d)==STATUS_DEVICE_BUSY);
 setup(&d,&w);enableStatus=-9;before=w;CHECK(WddmSuspendRetained(&d)==-9);CHECK(!memcmp(&w,&before,sizeof(w)) && !cancels);
 setup(&d,&w);d.VidPnFlipEnabled=0;d.DcnVsyncArmed=0;w.VSyncArmed=1;before=w;
 CHECK(WddmSuspendRetained(&d)==0 && !w.VSyncArmed);CHECK(WddmResumeRetained(&d)==0 && w.VSyncArmed && arms==1 && !mmio);retained(&w,&before);
 setup(&d,&w);w.VSyncEnabled=0;CHECK(WddmSuspendRetained(&d)==0);CHECK(WddmResumeRetained(&d)==0 && !d.DcnVsyncArmed && !arms);
 // BD-439: an owed next-VSync flip surviving suspend/power-loss must re-arm VSync on resume even when VSyncEnabled == 0.
 setup(&d,&w);w.VSyncEnabled=0;w.Source[0].DesiredOwed=TRUE;CHECK(WddmSuspendRetained(&d)==0);
 CHECK(WddmResumeRetained(&d)==0 && d.DcnVsyncArmed && !arms);
 setup(&d,&w);d.VidPnFlipEnabled=0;d.DcnVsyncArmed=0;w.VSyncArmed=1;w.VSyncEnabled=0;w.Source[0].DesiredOwed=TRUE;
 CHECK(WddmSuspendRetained(&d)==0 && !w.VSyncArmed);CHECK(WddmResumeRetained(&d)==0 && w.VSyncArmed && arms==1 && !mmio);
 setup(&d,&w);w.VSyncEnabled=0;w.Source[0].RetireOwed=TRUE;CHECK(WddmSuspendRetained(&d)==0);
 CHECK(WddmResumeRetained(&d)==0 && d.DcnVsyncArmed && !arms);
 setup(&d,&w);w.VSyncEnabled=0;w.Source[0].Mpo3.PendingValid=1u;CHECK(WddmSuspendRetained(&d)==0);
 CHECK(WddmResumeRetained(&d)==0 && d.DcnVsyncArmed && !arms);
 // Two active sources: retained pause marks every active source needing restore, and an owed flip on source 1
 // alone still re-arms VSync on resume when VSyncEnabled == 0.
 setup(&d,&w);w.SourceCount=2u;w.VSyncEnabled=0;w.Source[1].DesiredOwed=TRUE;
 CHECK(WddmSuspendRetained(&d)==0 && w.Source[0].PrimaryNeedsRestore && w.Source[1].PrimaryNeedsRestore);
 CHECK(WddmResumeRetained(&d)==0 && d.DcnVsyncArmed && !arms);
 setup(&d,&w);w.SourceCount=2u;w.VSyncEnabled=0;w.Source[1].RetireOwed=TRUE;
 CHECK(WddmSuspendRetained(&d)==0);CHECK(WddmResumeRetained(&d)==0 && d.DcnVsyncArmed && !arms);
 setup(&d,&w);w.SourceCount=2u;w.VSyncEnabled=0;w.Source[1].Mpo3.PendingValid=1u;
 CHECK(WddmSuspendRetained(&d)==0);CHECK(WddmResumeRetained(&d)==0 && d.DcnVsyncArmed && !arms);
 setup(&d,&w);currentIrql=2;CHECK(WddmSuspendRetained(&d)==STATUS_INVALID_DEVICE_STATE && !flushes);CHECK(WddmResumeRetained(&d)==STATUS_INVALID_DEVICE_STATE);currentIrql=0;
 d.Wddm=NULL;CHECK(WddmSuspendRetained(&d)==STATUS_DEVICE_NOT_READY);CHECK(WddmResumeRetained(&d)==STATUS_DEVICE_NOT_READY);
 // BD-188 drain: a job that completes on its normal path inside the bound lets the way down go on.
 setup(&d,&w);w.Gfx.Pending.Count=1;completeAfter=3;
 CHECK(WddmSuspendRetained(&d)==0 && w.RetainedPowerPause && w.Stopping && delays==3 && flushes==5 && logs==1);
 // The same with a coarse timer: the bound is elapsed time, so 15.6 ms steps still complete at the third delay.
 setup(&d,&w);w.Gfx.Pending.Count=1;completeAfter=3;stepTicks=156250;
 CHECK(WddmSuspendRetained(&d)==0 && delays==3);
 // Work that does not complete: refused after the bound, the state unchanged, nothing cancelled.
 setup(&d,&w);w.Gfx.Pending.Count=1;before=w;
 CHECK(WddmSuspendRetained(&d)==STATUS_DEVICE_BUSY);
 CHECK(!memcmp(&w,&before,sizeof(w)) && !cancels && !removes && !mmio && !delayLimitHit);
 CHECK(delays==BC250_WDDM_SUSPEND_DRAIN_MS && interruptTime>=(ULONGLONG)BC250_WDDM_SUSPEND_DRAIN_MS*10000u && logs==1);
 // With 15.6 ms steps the bound is reached after 32 delays (500 ms), not after 500 delays (7.8 s).
 setup(&d,&w);interruptTime=0;w.PagingHwPending=1;stepTicks=156250;
 CHECK(WddmSuspendRetained(&d)==STATUS_DEVICE_BUSY && delays==32 && !delayLimitHit);
 // A watchdog fault or a started stop can end only by a reset or the stop itself: no wait at all.
 setup(&d,&w);w.WatchdogFaulted[1]=1;before=w;
 CHECK(WddmSuspendRetained(&d)==STATUS_DEVICE_BUSY && delays==0 && !memcmp(&w,&before,sizeof(w)) && logs==1);
 setup(&d,&w);w.Gfx.Pending.Count=1;w.WatchdogFaulted[0]=1;CHECK(WddmSuspendRetained(&d)==STATUS_DEVICE_BUSY && delays==0);
 setup(&d,&w);w.Stopping=1;before=w;CHECK(WddmSuspendRetained(&d)==STATUS_DEVICE_BUSY && delays==0 && !memcmp(&w,&before,sizeof(w)));
 // The busy mask names each shape. Under the lock, like its callers: the ring answer it asks for is a read of the
 // state the lock protects.
 setup(&d,&w);
 {KIRQL held;KeAcquireSpinLock(&w.Lock,&held);
  CHECK(WddmPowerBusyLocked(&w)==0);
  w.Gfx.Pending.Count=1;w.PagingHead=&d;w.RefusalPending[2]=1;
  CHECK(WddmPowerBusyLocked(&w)==(BC250_POWER_BUSY_GFX_HW|BC250_POWER_BUSY_PAGING_QUEUED|BC250_POWER_BUSY_REFUSAL));
  KeReleaseSpinLock(&w.Lock,held);}
 CHECK(Bc250PowerDrainWorthWaiting(BC250_POWER_BUSY_GFX_HW) && !Bc250PowerDrainWorthWaiting(0) &&
       !Bc250PowerDrainWorthWaiting(BC250_POWER_BUSY_GFX_HW|BC250_POWER_BUSY_WATCHDOG) &&
       !Bc250PowerDrainWorthWaiting(BC250_POWER_BUSY_STOPPING));
 // BD-188 D-2: the forced pause keeps every pending record and every fence, records the sequence that was on the
 // ring, and the resume accepts exactly the work that the pause recorded.
 setup(&d,&w);w.Gfx.Pending.Count=1;w.Gfx.Pending.Items[0].Seq=77;w.CompletionPending[0]=1;before=w;
 WddmPauseForPowerLoss(&d);
 CHECK(w.Stopping&&w.RetainedPowerPause&&w.Gfx.Pending.Count&&w.CompletionPending[0]&&w.PowerLostSeq[0]==77&&w.PowerLostSeq[2]==0);
 CHECK(w.PowerLostWork==(BC250_POWER_BUSY_GFX_HW|BC250_POWER_BUSY_COMPLETION)&&cancels==5&&removes==6&&!d.DcnVsyncArmed);
 retained(&w,&before);
 gfxReady=pagingReady=0;     // the lost job keeps the normal answer false
 restoredLost=0;CHECK(WddmResumeRetained(&d)==STATUS_DEVICE_NOT_READY&&w.Stopping);restoredLost=1;
 w.Gfx.Pending.Count=0;CHECK(WddmResumeRetained(&d)==STATUS_INVALID_DEVICE_STATE&&w.Stopping);w.Gfx.Pending.Count=1;
 CHECK(WddmResumeRetained(&d)==0&&!w.Stopping&&!w.RetainedPowerPause&&w.PowerLostWork==0&&w.PowerLostSeq[0]==77);
 CHECK(w.Gfx.Pending.Count&&w.CompletionPending[0]&&inserts==1&&!requeues);retained(&w,&before);
 // A compute job and a queued paging job: both recorded, and the paging drain is armed again at D0.
 setup(&d,&w);w.Compute.Pending.Count=1;w.Compute.Pending.Items[0].Seq=9;w.PagingHead=&d;WddmPauseForPowerLoss(&d);
 CHECK(w.PowerLostSeq[2]==9&&w.PowerLostSeq[0]==0&&w.PowerLostWork==(BC250_POWER_BUSY_COMPUTE_HW|BC250_POWER_BUSY_PAGING_QUEUED));
 CHECK(WddmResumeRetained(&d)==0&&requeues==1&&!inserts);
 // A pause that already ran: the forced form changes nothing.
 setup(&d,&w);CHECK(WddmSuspendRetained(&d)==0);before=w;cancels=0;WddmPauseForPowerLoss(&d);
 CHECK(!memcmp(&w,&before,sizeof(w))&&!cancels);
 // Caller 1 (WddmRetainedPauseTail -> WddmOtgInvalidateAll): failed sync latches EpochInvalidationPending,
 // WddmResumeRetained fails closed on HW VSync, SW timer, and !armVsync paths, and recovers when sync returns.
 {
  unsigned path, forced;
  for(forced=0u; forced<2u; forced++){
   for(path=0u; path<3u; path++){
    LONG oldGen;
    setup(&d,&w);
    Bc250OtgBind(d.Otg,&d.OtgActiveMask,0u,0x250001u,0u);
    oldGen=d.Otg[0].RouteGen;
    d.Otg[0].PendingAckGen=oldGen;
    d.Otg[0].LatchedGenToken=5u;
    if(path==1u){ d.VidPnFlipEnabled=0; d.DcnVsyncArmed=0; w.VSyncArmed=1; }
    else if(path==2u){ w.VSyncEnabled=0; }
    if(forced){ w.Gfx.Pending.Count=1; w.Gfx.Pending.Items[0].Seq=42; syncStatus=STATUS_DEVICE_NOT_READY; }
    else { syncFailFromCall=2u; } /* call 1 (Close) succeeds; tail calls (ClearStoppedRoutes/Epoch/Otg) fail */
    if(forced) WddmPauseForPowerLoss(&d);
    else CHECK(WddmSuspendRetained(&d)==0);
    CHECK(w.Stopping && w.RetainedPowerPause);
    CHECK(d.Otg[0].EpochInvalidationPending==1 && d.Otg[0].RouteGen==oldGen &&
          d.Otg[0].PendingAckGen==oldGen && d.Otg[0].LatchedGenToken==5u);
    CHECK((WddmSyncUncertainBits(&d) & BC250_SYNC_UNCERTAIN_EPOCH_PENDING)!=0ul);
    // Resume fails closed while sync is unavailable.
    syncStatus=STATUS_DEVICE_NOT_READY;
    CHECK(WddmResumeRetained(&d)==STATUS_DEVICE_NOT_READY);
    CHECK(w.Stopping && w.RetainedPowerPause && !d.DcnVsyncArmed && !w.VSyncArmed && arms==0);
    CHECK(d.Otg[0].EpochInvalidationPending==1 && d.Otg[0].RouteGen==oldGen &&
          d.Otg[0].PendingAckGen==oldGen && d.Otg[0].LatchedGenToken==5u);
    // Sync recovers: resume flushes pending invalidations + deferred epoch advance under L and re-arms VSync.
    syncStatus=0; syncFailFromCall=0u;
    CHECK(WddmResumeRetained(&d)==0 && !w.Stopping && !w.RetainedPowerPause);
    CHECK(!WddmSyncUncertainAny(&d));
    CHECK(d.Otg[0].EpochInvalidationPending==0 && !Bc250OtgAnyInvalidationPending(d.Otg));
    CHECK(d.Otg[0].RouteGen!=oldGen && d.Otg[0].PendingAckGen==0 && d.Otg[0].LatchedGenToken==0u);
    if(path==0u) CHECK(d.DcnVsyncArmed && !w.VSyncArmed && arms==0);
    else if(path==1u) CHECK(!d.DcnVsyncArmed && w.VSyncArmed && arms==1);
    else CHECK(!d.DcnVsyncArmed && !w.VSyncArmed && arms==0);
   }
  }
 }
 // WddmClearStoppedRoutes: normal sync clears under L without logging; failed NTSTATUS or returned==FALSE
 // logs the sync failure and still clears StoppedRouteEpoch as a fail-safe fallback.
 {
  setup(&d,&w);w.SourceCount=2u;w.Source[0].StoppedRouteEpoch=5u;w.Source[1].StoppedRouteEpoch=7u;
  CHECK(WddmSuspendRetained(&d)==0 && w.Source[0].StoppedRouteEpoch==0u && w.Source[1].StoppedRouteEpoch==0u && logs==0);

  setup(&d,&w);w.SourceCount=2u;w.Source[0].StoppedRouteEpoch=9u;w.Source[1].StoppedRouteEpoch=11u;
  syncFailFromCall=2u; /* call 1 (Close) succeeds; call 2 (WddmClearStoppedRoutes) fails */
  CHECK(WddmSuspendRetained(&d)==0 && w.Source[0].StoppedRouteEpoch==0u && w.Source[1].StoppedRouteEpoch==0u && logs==1);

  setup(&d,&w);w.SourceCount=2u;w.Source[0].StoppedRouteEpoch=13u;w.Source[1].StoppedRouteEpoch=15u;
  syncReturnFalseFromCall=2u;
  CHECK(WddmSuspendRetained(&d)==0 && w.Source[0].StoppedRouteEpoch==0u && w.Source[1].StoppedRouteEpoch==0u && logs==1);
 }
 /* WddmPrimaryRetireOwed scans all active sources 0..SourceCount-1. */
 {
  setup(&d,&w);
  w.SourceCount=2u;
  w.Source[0].RetireOwed=FALSE;
  w.Source[1].RetireOwed=TRUE;
  CHECK(WddmPrimaryRetireOwed(&w)==TRUE);
  w.Source[1].RetireOwed=FALSE;
  CHECK(WddmPrimaryRetireOwed(&w)==FALSE);
  w.SourceCount=1u;
  w.Source[1].RetireOwed=TRUE;
  CHECK(WddmPrimaryRetireOwed(&w)==FALSE);
  w.Source[0].RetireOwed=TRUE;
  CHECK(WddmPrimaryRetireOwed(&w)==TRUE);
 }
 /* Writer gate pause/resume in retained power:
  * - Close sync refusal fails WddmSuspendRetained closed without entering drain/pause.
  * - Active writer drains under WddmSuspendRetained; barrier closes before drain, reopens on refusal/resume.
  * - Case A: prior flush sync uncertainty recovers cleanly on healthy D0 wake with PrimaryNeedsRestore = TRUE.
  * - Case B: AccessLostFence or live D0 sync failure (flush or writer-gate open) fails closed with zero
  *   unsynchronized fallback mutation and rolls back VSync if just armed. */
 {
  unsigned long epochBefore;
  /* Fail closed when initial admission Close refuses sync. */
  setup(&d,&w);
  syncStatus=STATUS_DEVICE_NOT_READY;
  CHECK(WddmSuspendRetained(&d)==STATUS_DEVICE_NOT_READY && !w.Stopping && !w.RetainedPowerPause &&
        cancels==0u && WddmSyncUncertainAny(&d));

  setup(&d,&w);
  w.SourceCount=2u;
  w.Source[1].WriterActive=TRUE;
  completeWriterAfter=2u;
  epochBefore=Bc250WriterGateEpoch(&d.DisplayLifecycle.WriterGate);
  CHECK(WddmSuspendRetained(&d)==0 && w.RetainedPowerPause && delays==2u);
  CHECK((d.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_D3)!=0ul);
  CHECK(Bc250WriterGateEpoch(&d.DisplayLifecycle.WriterGate)!=epochBefore);
  /* Multi-source blanking guard: source 1 still visible blocks resume even when scalar SourceVisible is 0. */
  Bc250DisplaySetSourceVisible(&d.DisplayLifecycle,1ul,1);
  CHECK(WddmResumeRetained(&d)==STATUS_DEVICE_NOT_READY && w.RetainedPowerPause);
  Bc250DisplaySetSourceVisible(&d.DisplayLifecycle,1ul,0);
  /* Case B1: AccessLostFence blocks D0 resume closed. */
  Bc250DisplayLifecycleSetFence(&d.DisplayLifecycle,BC250_DISPLAY_FENCE_ACCESS_LOST);
  CHECK(WddmResumeRetained(&d)==STATUS_DEVICE_NOT_READY && w.RetainedPowerPause);
  d.DisplayLifecycle.AccessLostFence=BC250_DISPLAY_FENCE_NONE;
  /* Case A: prior flush sync uncertainty recovers cleanly on healthy D0 wake with forced full restore. */
  w.Source[0].PrimaryNeedsRestore=FALSE; w.Source[1].PrimaryNeedsRestore=FALSE;
  w.Source[0].DesiredOwed=TRUE;
  d.DcnPlaneFormats=1; d.DcnPlaneFormat=BC250_PLANE_FORMAT_ARGB8888; d.CommitBlankPending=2L;
  Bc250WriterGateSetSyncUncertain(&d.DisplayLifecycle.WriterGate,
                                  BC250_SYNC_UNCERTAIN_BEFORE_CB|BC250_SYNC_UNCERTAIN_AFTER_CB);
  CHECK(WddmResumeRetained(&d)==0 && !w.RetainedPowerPause && !w.Stopping &&
        !WddmSyncUncertainAny(&d) &&
        w.Source[0].PrimaryNeedsRestore && w.Source[1].PrimaryNeedsRestore &&
        !w.Source[0].DesiredOwed && d.DcnPlaneFormat==BC250_PLANE_FORMAT_NONE &&
        d.CommitBlankPending==1L &&
        (d.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_D3)==0ul);

  /* Timed-out writer drain refuses suspend and reopens D3 writer admission barrier cleanly. */
  setup(&d,&w);
  w.SourceCount=2u;
  w.Source[1].WriterActive=TRUE;
  CHECK(WddmSuspendRetained(&d)==STATUS_DEVICE_BUSY &&
        (d.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_D3)==0ul);

  /* Failed DcnVsyncEnable during suspend reopens D3 writer admission barrier cleanly. */
  setup(&d,&w);
  enableStatus=-9;
  CHECK(WddmSuspendRetained(&d)==-9 &&
        (d.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_D3)==0ul);

  /* Forced power-loss pause with an active writer retires the stale writer under L via AdvanceEpoch,
   * sets PrimaryNeedsRestore, and does not record BC250_POWER_BUSY_WRITER in PowerLostWork. */
  setup(&d,&w);
  w.SourceCount=2u;
  w.Source[1].PrimarySequence=3;
  w.Source[1].WriterActive=TRUE;
  WddmPauseForPowerLoss(&d);
  CHECK(w.RetainedPowerPause && w.PowerLostWork==0u && !w.Source[1].WriterActive &&
        w.Source[1].PrimarySequence==4 && w.Source[1].PrimaryNeedsRestore);
  gfxReady=0;
  CHECK(WddmResumeRetained(&d)==STATUS_DEVICE_NOT_READY && w.RetainedPowerPause);
  gfxReady=1;
  CHECK(WddmResumeRetained(&d)==0 && !w.RetainedPowerPause &&
        (d.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_D3)==0ul);

  /* SourceCount == 0 still scans slot 0 WriterActive in WddmPowerBusyLocked. */
  setup(&d,&w);
  w.SourceCount=0u;
  w.Source[0].WriterActive=TRUE;
  {
   KIRQL held=0;
   KeAcquireSpinLock(&w.Lock,&held);
   CHECK((WddmPowerBusyLocked(&w) & BC250_POWER_BUSY_WRITER)!=0u);
   KeReleaseSpinLock(&w.Lock,held);
  }

  /* Case B2: live D0 sync failure on WddmWriterGateResume rolls back VSync, keeps RetainedPowerPause &
   * BC250_WRITER_BARRIER_D3 closed (zero unsynchronized fallback mutation!), then recovers once sync returns. */
  setup(&d,&w);
  CHECK(WddmSuspendRetained(&d)==0 && (d.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_D3)!=0ul);
  syncCalls=0u;
  syncFailOnCall=2u; /* call 1: DcnVsyncEnable(TRUE) succeeds; call 2: WddmWriterGateResume fails */
  CHECK(WddmResumeRetained(&d)==STATUS_DEVICE_NOT_READY && w.RetainedPowerPause && w.Stopping &&
        !d.DcnVsyncArmed &&
        (d.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_D3)!=0ul &&
        WddmSyncUncertainAny(&d));
  syncFailOnCall=0u;
  CHECK(WddmResumeRetained(&d)==0 && !w.RetainedPowerPause && !w.Stopping && d.DcnVsyncArmed &&
        !WddmSyncUncertainAny(&d) &&
        (d.DisplayLifecycle.WriterGate.AdmissionClosed & BC250_WRITER_BARRIER_D3)==0ul);
 }
 printf("Retained WDDM power: %u checks, %u failures\n",checks,failures);return failures?1:0;
}

