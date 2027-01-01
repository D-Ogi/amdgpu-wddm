/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Actual DCN poll/dispatch and top-level DPC; register delivery is modeled for OTG 0 and OTG 1. */
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include "display_backend.h"
typedef long LONG,NTSTATUS;typedef long long LONG64,LONGLONG;typedef unsigned long ULONG;
typedef unsigned int UINT;typedef UINT D3DDDI_VIDEO_PRESENT_TARGET_ID;
typedef bool BOOLEAN;typedef void *PVOID;typedef unsigned long long ULONGLONG;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
typedef LARGE_INTEGER PHYSICAL_ADDRESS;
#define TRUE true
#define FALSE false
#define NT_SUCCESS(s) ((s)>=0)
#define BC250_REG_DMU_OTG0_OTG_GLOBAL_SYNC_STATUS 0u
#define BC250_TEST_OTG_GLOBAL_SYNC_REG(k) ((k) < 2u ? (ULONG)(k) : 0xFFFFFFFFu)
#define BC250_TEST_OTG_GLOBAL_SYNC_WRITE(d, k, v) MmioDcnWriteEx((d), BC250_TEST_OTG_GLOBAL_SYNC_REG(k), (v), TRUE)
#define OTG0_OTG_GLOBAL_SYNC_STATUS__VUPDATE_NO_LOCK_EVENT_OCCURRED_MASK 0x4000u
#ifndef _Inout_
#define _Inout_
#define _In_
#endif
static LONG InterlockedIncrement(volatile LONG *p){return ++*p;}
static LONG InterlockedExchange(volatile LONG *p,LONG v){LONG old=*p;*p=v;return old;}
static LONG InterlockedCompareExchange(volatile LONG *p,LONG v,LONG exp){LONG old=*p;if(old==exp)*p=v;return old;}
static LONG64 InterlockedExchange64(volatile LONG64 *p,LONG64 v){LONG64 old=*p;*p=v;return old;}
#include "otg_vsync.h"
typedef struct {
 void *Mmio;BOOLEAN VidPnFlipEnabled;BC250_DISPLAY_BACKEND DisplayBackend;
 LONG DcnVsyncArmed,DcnVsyncNoMmio,DcnVsyncFlipDisabled,DcnVsyncUnarmed;
 LONG DcnVsyncReadFailed,DcnVsyncRefused,DcnVsyncLastStatus,DcnVsyncNoEvent;
 LONG DcnVsyncAckFailed,DcnVsyncTicks,DcnVsyncStaleEpoch,DcnVsyncAckNoToken;
 volatile LONG OtgActiveMask;
 BC250_OTG_VSYNC Otg[BC250_OTG_COUNT];
 LONG DcnVsyncDpcPolls,DcnVsyncDpcAcked,DcnVsyncDpcSyncFailures;
 LONG64 DcnVsyncEntryTime,DcnVsyncAckTime;
 struct {void *DeviceHandle;void(*DxgkCbQueueDpc)(void*);
 NTSTATUS(*DxgkCbSynchronizeExecution)(void*,BOOLEAN(*)(PVOID),PVOID,ULONG,BOOLEAN*);} Dxgk;
} BC250_DEVICE;
static int event_pending[2],vector_pending,synchronized,fail_sync,fail_read,fail_write;
static unsigned acks,acks_by_otg[2],reports,reports_by_otg[2],stale_drops,queues,connector_calls,fault_dpcs;
static BC250_DEVICE *connector_device;
static ULONGLONG KeQueryInterruptTime(void){return 1;}
static NTSTATUS MmioDcnRead(BC250_DEVICE*d,ULONG reg,ULONG*v){
 (void)d;if(!synchronized || reg>=2u)return -1;
 *v=event_pending[reg]?0x4000u:0u;return fail_read?-1:0;
}
static ULONG DcnVsyncAckValue(ULONG value){return value;}
static NTSTATUS MmioDcnWriteEx(BC250_DEVICE*d,ULONG reg,ULONG v,BOOLEAN quiet){
 (void)d;(void)v;(void)quiet;if(!synchronized||fail_write||reg>=2u)return -1;
 event_pending[reg]=0;acks++;acks_by_otg[reg]++;return 0;
}
static void queue(void*p){(void)p;queues++;}
static NTSTATUS sync_call(void*d,BOOLEAN(*cb)(PVOID),PVOID ctx,ULONG n,BOOLEAN*ret){(void)d;(void)n;if(fail_sync)return -1;synchronized=1;*ret=cb(ctx);synchronized=0;return 0;}
#include "vsync_vector_actual.inc"
/* hang.c's progress recorders: interlocked stores with no effect on the DPC's control flow. */
#define ProgressEnter(site) ((void)0)
#define ProgressExit(site,value) ((void)(value))
static void IhDpc(BC250_DEVICE*d){(void)d;}
static BOOLEAN IhTakeVsync(BC250_DEVICE*d){int old=vector_pending;(void)d;vector_pending=0;return old!=0;}
static void WddmGpuFence(BC250_DEVICE*d){(void)d;}
static void WddmGpuFencePaging(BC250_DEVICE*d){(void)d;}
static void WddmGpuFenceCompute(BC250_DEVICE*d){(void)d;}
static void WddmGpuFencesFromDpc(BC250_DEVICE*d){(void)d;}
static void WddmDcnVsync(BC250_DEVICE*d){
 ULONG active=(ULONG)InterlockedCompareExchange(&d->OtgActiveMask,0,0),k;
 for(k=0u;k<BC250_OTG_COUNT;k++){
  LONG ackGen;
  if((active&(1u<<k))==0u)continue;
  ackGen=InterlockedExchange(&d->Otg[k].PendingAckGen,0);
  if(ackGen==0)continue;
  if(!Bc250OtgIsRunning(&d->Otg[k]) || InterlockedCompareExchange(&d->Otg[k].RouteGen,0,0)!=ackGen){stale_drops++;continue;}
  reports++;if(k<2u)reports_by_otg[k]++;
 }
}
static unsigned cursor_dpcs;
static void DcnCursorPlaneDpc(BC250_DEVICE*d){(void)d;cursor_dpcs++;}
static void WddmDpc(BC250_DEVICE*d){(void)d;}
/* BD-170 r6: E5's notification runs in every DPC and returns at once unless E5 queued it (wddm.c). */
static void WddmFlipFaultDpc(BC250_DEVICE*d){(void)d;fault_dpcs++;}
static void ConnectorDpc(BC250_DEVICE*d){connector_calls++;connector_device=d;}
#include "vsync_dpc_actual.inc"
static BC250_DEVICE dev;
static void reset(void){
 memset(&dev,0,sizeof(dev));dev.Mmio=&dev;dev.VidPnFlipEnabled=true;
 dev.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;dev.DcnVsyncArmed=1;
 dev.Dxgk.DxgkCbQueueDpc=queue;dev.Dxgk.DxgkCbSynchronizeExecution=sync_call;
 Bc250OtgBind(dev.Otg,&dev.OtgActiveMask,0u,0x250001u,0u);
 event_pending[0]=event_pending[1]=vector_pending=synchronized=fail_sync=fail_read=fail_write=0;
 acks=acks_by_otg[0]=acks_by_otg[1]=reports=reports_by_otg[0]=reports_by_otg[1]=stale_drops=queues=connector_calls=fault_dpcs=0;
 connector_device=NULL;
}
#define CHECK(x) do{if(!(x)){printf("FAIL line%d: %s\n",__LINE__,#x);return 1;}}while(0)
int main(void){
 reset();synchronized=1;CHECK(!DcnVsyncInterrupt(&dev));synchronized=0;
 event_pending[0]=vector_pending=1;Bc250DpcRoutine(&dev);CHECK(acks==1&&reports==1&&dev.DcnVsyncDpcAcked==1&&!event_pending[0]);
 CHECK(connector_calls==1 && connector_device==&dev && fault_dpcs==1 && cursor_dpcs==1);
 Bc250DpcRoutine(&dev);CHECK(acks==1&&reports==1);
 CHECK(connector_calls==2 && connector_device==&dev && fault_dpcs==2 && cursor_dpcs==2);
 reset();event_pending[0]=vector_pending=1;synchronized=1;CHECK(DcnVsyncInterrupt(&dev));synchronized=0;Bc250DpcRoutine(&dev);CHECK(acks==1&&reports==1&&dev.DcnVsyncDpcAcked==0);
 reset();event_pending[0]=vector_pending=1;dev.DcnVsyncArmed=0;Bc250DpcRoutine(&dev);CHECK(acks==0&&reports==0);
 reset();event_pending[0]=vector_pending=1;fail_sync=1;Bc250DpcRoutine(&dev);CHECK(acks==0&&reports==0&&dev.DcnVsyncDpcSyncFailures==1);
 reset();event_pending[0]=vector_pending=1;fail_read=1;Bc250DpcRoutine(&dev);CHECK(acks==0&&reports==0&&dev.DcnVsyncReadFailed==1);
 reset();event_pending[0]=vector_pending=1;fail_write=1;Bc250DpcRoutine(&dev);CHECK(acks==0&&reports==0&&dev.DcnVsyncAckFailed==1);
 reset();event_pending[0]=1;Bc250DpcRoutine(&dev);CHECK(acks==0&&dev.DcnVsyncDpcPolls==0);
 CHECK(connector_calls==1 && connector_device==&dev); // HPD work does not require a VSync vector.
 reset();event_pending[0]=1;vector_pending=1;dev.DisplayBackend=BC250_DISPLAY_BACKEND_NONE;synchronized=1;CHECK(!DcnVsyncInterrupt(&dev) && acks==0 && event_pending[0]==1);synchronized=0;
 {unsigned preCursor=cursor_dpcs;Bc250DpcRoutine(&dev);CHECK(acks==0&&reports==0&&cursor_dpcs==preCursor&&connector_calls==0&&fault_dpcs==1);}
 reset();event_pending[0]=1;vector_pending=1;dev.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_3_1_4;synchronized=1;CHECK(!DcnVsyncInterrupt(&dev) && acks==0 && event_pending[0]==1);synchronized=0;
 {unsigned preCursor=cursor_dpcs;Bc250DpcRoutine(&dev);CHECK(acks==0&&reports==0&&cursor_dpcs==preCursor&&connector_calls==0&&fault_dpcs==1);}
 /* A pending invalidation rejects the token, but the shared interrupt is ours if the ACK succeeded. */
 reset();Bc250OtgMarkInvalidationPending(dev.Otg,0u);
 event_pending[0]=1;synchronized=1;fail_write=1;
 CHECK(!DcnVsyncInterrupt(&dev) && event_pending[0] && acks==0 && queues==0);
 fail_write=0;
 CHECK(DcnVsyncInterrupt(&dev) && !event_pending[0] && acks==1 && queues==0);
 CHECK(dev.DcnVsyncTicks==0 && dev.Otg[0].PendingAckGen==0 && !DcnVsyncInterrupt(&dev));
 synchronized=0;Bc250DpcRoutine(&dev);
 CHECK(reports==0 && queues==0);
 /* A valid sibling still queues exactly one DPC and reports only its own event. */
 Bc250OtgBind(dev.Otg,&dev.OtgActiveMask,1u,0x250002u,1u);
 event_pending[0]=event_pending[1]=1;synchronized=1;
 CHECK(DcnVsyncInterrupt(&dev));synchronized=0;
 CHECK(acks_by_otg[0]==2 && acks_by_otg[1]==1 && queues==1 && dev.DcnVsyncTicks==1);
 Bc250DpcRoutine(&dev);
 CHECK(reports==1 && reports_by_otg[1]==1 && stale_drops==0);
 /* Step 5a: simultaneous OTG 0 and OTG 1 events in one ISR/DPC pass -> both ACKed and both delivered. */
 reset();
 Bc250OtgBind(dev.Otg,&dev.OtgActiveMask,1u,0x250002u,1u);
 event_pending[0]=1;event_pending[1]=1;synchronized=1;
 CHECK(DcnVsyncInterrupt(&dev));synchronized=0;
 CHECK(acks==2 && acks_by_otg[0]==1 && acks_by_otg[1]==1 && queues==1 && !event_pending[0] && !event_pending[1]);
 CHECK(dev.Otg[0].PendingAckGen==dev.Otg[0].RouteGen && dev.Otg[1].PendingAckGen==dev.Otg[1].RouteGen);
 Bc250DpcRoutine(&dev);
 CHECK(reports==2 && reports_by_otg[0]==1 && reports_by_otg[1]==1 && stale_drops==0);
 /* Step 5a: unbound OTG / zero ActiveMask -> zero MMIO and zero reports; strictly monotonic RouteGen never reuses 1 or 0. */
 reset();
 {
  LONG g1=dev.Otg[0].RouteGen;
  Bc250OtgUnbind(dev.Otg,&dev.OtgActiveMask,0u);
  CHECK(!Bc250OtgIsBound(&dev.Otg[0]) && dev.OtgActiveMask==0 && dev.Otg[0].RouteGen!=0 && dev.Otg[0].RouteGen!=g1);
  event_pending[0]=1;synchronized=1;CHECK(!DcnVsyncInterrupt(&dev) && acks==0 && event_pending[0]==1);synchronized=0;
  Bc250OtgBind(dev.Otg,&dev.OtgActiveMask,0u,0x250001u,0u);
  CHECK(Bc250OtgIsRunning(&dev.Otg[0]) && dev.Otg[0].RouteGen!=g1 && dev.Otg[0].RouteGen!=0);
  /* Wrap across 0xFFFFFFFF -> skips 0 and lands on 1; signed-negative tokens remain valid non-zero tokens. */
  dev.Otg[0].RouteGen=(LONG)0xFFFFFFFFu;
  Bc250OtgInvalidateEpoch(dev.Otg,0u);
  CHECK(dev.Otg[0].RouteGen==1);
  dev.Otg[0].RouteGen=(LONG)0x80000000u;
  event_pending[0]=1;synchronized=1;CHECK(DcnVsyncInterrupt(&dev) && dev.Otg[0].PendingAckGen==(LONG)0x80000000u);synchronized=0;
  Bc250DpcRoutine(&dev);CHECK(reports==1);
  /* Stale pre-rebind token in PendingAckGen is dropped after RouteGen advances. */
  dev.Otg[0].PendingAckGen=dev.Otg[0].RouteGen;
  dev.Otg[0].RouteGen=Bc250OtgNextGen(dev.Otg[0].RouteGen);
  Bc250DpcRoutine(&dev);CHECK(reports==1 && stale_drops==1);
 }
 /* Step 5b: STOPPED OTG remains bound in ActiveMask but produces zero MMIO/ACK while sibling RUNNING OTG continues. */
 reset();
 Bc250OtgBind(dev.Otg,&dev.OtgActiveMask,1u,0x250002u,0u);
 Bc250OtgSetRunning(dev.Otg,1u,FALSE);
 CHECK(Bc250OtgIsBound(&dev.Otg[1]) && !Bc250OtgIsRunning(&dev.Otg[1]) && (dev.OtgActiveMask&(1u<<1))!=0u);
 event_pending[0]=1;event_pending[1]=1;synchronized=1;
 CHECK(DcnVsyncInterrupt(&dev));synchronized=0;
 CHECK(acks==1 && acks_by_otg[0]==1 && acks_by_otg[1]==0 && !event_pending[0] && event_pending[1]==1);
 Bc250DpcRoutine(&dev);
 CHECK(reports==1 && reports_by_otg[0]==1 && reports_by_otg[1]==0);
 puts("PASS: connector delegation, coalesced vector, repeated DPC, ISR idempotence, multi-OTG, stopped OTG, monotonic epoch, stale drop");return 0;
}
