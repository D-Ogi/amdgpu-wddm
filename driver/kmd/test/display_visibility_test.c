/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Deterministic interrupt-lock model, not a hardware/concurrency stress test.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "regs.generated.h"
#include "dcn_2_0_1_sh_mask.h"
#include "display_start.h"
#include "display_backend.h"
#include "display_lifecycle.h"
#include "log_rate.h"
typedef unsigned long ULONG;
typedef long LONG;
typedef int32_t NTSTATUS;
typedef int BOOLEAN;
typedef void* PVOID;
typedef void* HANDLE;
typedef int KIRQL;
typedef int64_t LONGLONG;
typedef int64_t LONG64;
typedef struct {LONGLONG QuadPart;} LARGE_INTEGER;
typedef unsigned int D3DDDI_VIDEO_PRESENT_TARGET_ID;
#define TRUE 1
#define FALSE 0
static long InterlockedExchange(volatile long*p,long v){long old=*p;*p=v;return old;}
static long InterlockedCompareExchange(volatile long*p,long v,long expected){long old=*p;if(old==expected)*p=v;return old;}
static long InterlockedIncrement(volatile long*p){return ++*p;}
#include "otg_vsync.h"
typedef struct {int Lock,Stopping,VSyncArmed,VSyncTimer,VSyncDpc;long VSyncTicks;volatile long VSyncEnabled;} BC250_WDDM;
/* d3dkmddi.h values, SDK 10.0.26100.0: the only two types the DDI answers, plus one it must refuse. */
typedef enum {DXGK_INTERRUPT_DMA_COMPLETED=1,DXGK_INTERRUPT_CRTC_VSYNC=3,
              DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY=7} DXGK_INTERRUPT_TYPE;
typedef enum {DXGK_INTERRUPT_ENABLE=0,DXGK_INTERRUPT_DISABLE=1} DXGK_INTERRUPT_STATE;
typedef enum {DXGK_VSYNC_ENABLE=0,DXGK_VSYNC_DISABLE_KEEP_PHASE=1,DXGK_VSYNC_DISABLE_NO_PHASE=2} DXGK_CRTC_VSYNC_STATE;
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable:4201)
#endif
typedef struct {
    DXGK_INTERRUPT_TYPE InterruptType;
    union {
        DXGK_INTERRUPT_STATE InterruptState;
        DXGK_CRTC_VSYNC_STATE CrtcVsyncState;
    };
} DXGKARG_CONTROLINTERRUPT2;
#ifdef _MSC_VER
#pragma warning(pop)
#endif
typedef struct { unsigned VidPnSourceId;BOOLEAN Visible;} DXGKARG_SETVIDPNSOURCEVISIBILITY;
typedef struct {struct {unsigned PathPowerTransition,PathPoweredOff;} Flags;} DXGKARG_COMMITVIDPN;
/* VISIBILITY_EVENT_TYPE */
typedef struct {
    BC250_WDDM* Wddm;
    BC250_DISPLAY_BACKEND DisplayBackend;
    const BC250_DCN_CAPS* DcnCaps;
    void *Mmio,*Framebuffer;size_t FramebufferLength;
    BOOLEAN DcnWriteEnabled,DcnBlanked,SourceVisible,VidPnFlipEnabled;
    volatile LONG StartVisibilityPending;
    volatile LONG CommitBlankPending;
    volatile LONG RetainedPowerPhase;
    unsigned long DisplayStart;
    volatile LONG RuntimeDisplayChanged;
    volatile LONG VisibilityCalls,CommitPowerCalls,VisibilityLinkOff;
    ULONG VisibilityLastSource;
    BOOLEAN VisibilityLastRequested,CommitLastPowerTransition,CommitLastPoweredOff;
    NTSTATUS VisibilityLastStatus;
    ULONG VisibilityTrueCalls,VisibilityFalseCalls,VisibilityFailures;
    NTSTATUS VisibilityFirstTrueStatus,VisibilityLastTrueStatus;
    BC250_VISIBILITY_EVENT VisibilityHistory[BC250_VISIBILITY_HISTORY_COUNT];
    volatile long DcnVsyncArmed,DcnVsyncRefused,DcnVsyncTicks,DcnVsyncAckNoToken;
    volatile LONG OtgActiveMask;
    BC250_OTG_VSYNC Otg[BC250_OTG_COUNT];
    BC250_DISPLAY_LIFECYCLE DisplayLifecycle;
    volatile LONG64 DcnVsyncEntryTime,DcnVsyncAckTime;
    volatile LONG DcnVsyncNoMmio,DcnVsyncFlipDisabled,DcnVsyncUnarmed;
    volatile LONG DcnVsyncNoEvent,DcnVsyncReadFailed,DcnVsyncAckFailed,DcnVsyncLastStatus;
    struct {
        void* DeviceHandle;
        NTSTATUS (*DxgkCbSynchronizeExecution)(void*,BOOLEAN(*)(void*),void*,ULONG,BOOLEAN*);
        void (*DxgkCbQueueDpc)(void*);
    } Dxgk;
} BC250_DEVICE;
#define BC250_WDDM_VSYNC_MS 16
#define GuardLog(...) ((void)0)
#define NT_SUCCESS(s) ((s)>=0)
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001u)
#define STATUS_NOT_IMPLEMENTED ((NTSTATUS)0xC0000002u)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3u)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000Du)
#define STATUS_IO_TIMEOUT ((NTSTATUS)0xC00000B5u)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBu)
#define STATUS_DEVICE_BUSY ((NTSTATUS)0x80000011u)
#define STATUS_DEVICE_DATA_ERROR ((NTSTATUS)0xC000009Cu)
#define BC250_DCNFLIP_POLL_MAX_US 50000ul
#define BC250_DCN_VISIBILITY_POLL_MAX_US 100000ul
#define BC250_DCNFLIP_POLL_STEP_US 100
#define RtlZeroMemory(p,n) memset(p,0,n)
#define ALL_CLEAR (OTG0_OTG_GLOBAL_SYNC_STATUS__VSTARTUP_EVENT_CLEAR_MASK | OTG0_OTG_GLOBAL_SYNC_STATUS__VUPDATE_EVENT_CLEAR_MASK | OTG0_OTG_GLOBAL_SYNC_STATUS__VUPDATE_NO_LOCK_EVENT_CLEAR_MASK | OTG0_OTG_GLOBAL_SYNC_STATUS__VREADY_EVENT_CLEAR_MASK)
static unsigned checks,failures;
#define CHECK(x) do {++checks;if(!(x)){++failures;printf("FAIL %d: %s\n",__LINE__,#x);}}while(0)
static struct {ULONG sync,blank,dbuf,last_sync;unsigned irq,sync_calls,queues,arms,writes,stalls,hold_blank,ddi_calls;NTSTATUS sync_status;} model;
static LONGLONG TestQpc;
static LONG64 TestInterruptTime;
static int TestReadFail, TestWriteFail, race_flip_on_blank_write;
static int ConnectorHeld;
static struct {
    ULONG mode,format,coefficient_format,words[2][6],black,otg0,otg1,frame,update_lock;
    unsigned freeze_frame,change_mode,mode_reads,readback_bad,fail_after_color,frame_wait,refuse_blank,lock_after_edge,lock_reads;
} color_model;
static void ConnectorOperationAcquire(BC250_DEVICE*d){(void)d;CHECK(!ConnectorHeld);ConnectorHeld=1;}
static void ConnectorOperationRelease(BC250_DEVICE*d){(void)d;CHECK(ConnectorHeld);ConnectorHeld=0;}
static void WddmLogReadyPictureBlockedOnce(BC250_DEVICE*d,const char*w){(void)d;(void)w;}
static BOOLEAN WddmRecoverTransientSync(BC250_DEVICE*d){(void)d;return FALSE;}
static LONG64 KeQueryInterruptTime(void){return ++TestInterruptTime;}
static LONG64 InterlockedExchange64(volatile LONG64*p,LONG64 v){LONG64 old=*p;CHECK(model.irq);*p=v;return old;}
static LONG64 InterlockedCompareExchange64(volatile LONG64*p,LONG64 v,LONG64 c){LONG64 old=*p;if(old==c)*p=v;return old;}
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER*frequency)
{
    LARGE_INTEGER value;
    if(frequency)frequency->QuadPart=10000000;
    value.QuadPart=++TestQpc;return value;
}
typedef BOOLEAN (*PKSYNCHRONIZE_ROUTINE)(PVOID);
#define DISPATCH_LEVEL 2
#define STATUS_INVALID_DEVICE_STATE ((NTSTATUS)0xC0000184u)
static KIRQL KeGetCurrentIrql(void){return model.irq?3:0;}
static NTSTATUS TestOpsVisUnsupported(BC250_DEVICE*d,BOOLEAN v,BOOLEAN o,BOOLEAN*t)
{(void)d;(void)v;(void)o;if(t)*t=FALSE;return STATUS_NOT_SUPPORTED;}
typedef struct { NTSTATUS (*SetVisibilityCore)(BC250_DEVICE*,BOOLEAN,BOOLEAN,BOOLEAN*); } BC250_DISPLAY_OPS;
static const BC250_DISPLAY_OPS g_test_display_ops={TestOpsVisUnsupported};
static const BC250_DISPLAY_OPS* Bc250DisplayOpsOf(const BC250_DEVICE*d){(void)d;return &g_test_display_ops;}
static NTSTATUS DcnVsyncEnable(BC250_DEVICE*,BOOLEAN);
static NTSTATUS MockSync(void*h,BOOLEAN(*f)(void*),void*c,ULONG message,BOOLEAN*out)
{
    (void)h;CHECK(!model.irq && message==0);model.sync_calls++;
    if(!NT_SUCCESS(model.sync_status))return model.sync_status;
    model.irq=1;*out=f(c);model.irq=0;return STATUS_SUCCESS;
}
static void MockQueue(void*h){(void)h;CHECK(model.irq);model.queues++;}
static void KeAcquireSpinLock(int*l,KIRQL*i){(void)l;CHECK(!model.irq);*i=0;model.arms++;}
static void KeReleaseSpinLock(int*l,KIRQL i){(void)l;(void)i;CHECK(!model.irq);}
static void KeSetTimerEx(int*t,LARGE_INTEGER due,unsigned period,int*d){(void)t;(void)due;(void)period;(void)d;}
static void KeCancelTimer(int*t){(void)t;}
static void KeStallExecutionProcessor(ULONG us){CHECK(us==100);model.stalls++;TestQpc+=(LONGLONG)us*10;}
static NTSTATUS MmioDcnRead(const BC250_DEVICE*d,ULONG reg,ULONG*out)
{
    if(!d->Mmio || TestReadFail)return STATUS_DEVICE_NOT_READY;
    if(reg==BC250_REG_DMU_OTG0_OTG_GLOBAL_SYNC_STATUS){CHECK(model.irq);*out=model.sync;}
    else if(reg==BC250_REG_DMU_OTG0_OTG_BLANK_CONTROL)*out=model.blank;
    else if(reg==BC250_REG_DMU_OTG0_OTG_DOUBLE_BUFFER_CONTROL)*out=model.dbuf;
    else if(reg==BC250_REG_DMU_OTG0_OTG_BLACK_COLOR)*out=color_model.black^(color_model.readback_bad?1u:0u);
    else if(reg==BC250_REG_DMU_OTG0_OTG_CONTROL)*out=color_model.otg0;
    else if(reg==BC250_REG_DMU_OTG1_OTG_CONTROL)*out=color_model.otg1;
    else if(reg==BC250_REG_DMU_OTG0_OTG_MASTER_UPDATE_LOCK){
        *out=color_model.update_lock;
        if(color_model.lock_after_edge && ++color_model.lock_reads>1)*out|=OTG0_OTG_MASTER_UPDATE_LOCK__UPDATE_LOCK_STATUS_MASK;
    }
    else if(reg==BC250_REG_DMU_OTG0_OTG_STATUS_FRAME_COUNT){
        if(!color_model.freeze_frame && (!color_model.frame_wait || model.stalls>=color_model.frame_wait))++color_model.frame;
        *out=color_model.frame;
    }
    else if(reg==BC250_REG_DMU_FMT0_FMT_CONTROL)*out=color_model.format;
    else if(reg==BC250_REG_DMU_MPC_OUT0_CSC_MODE){
        *out=color_model.mode;
        if(color_model.change_mode && ++color_model.mode_reads>1)*out^=1;
    }
    else if(reg==BC250_REG_DMU_MPC_OUT_CSC_COEF_FORMAT)*out=color_model.coefficient_format;
    else if(reg>=BC250_REG_DMU_MPC_OUT0_CSC_C11_C12_A && reg<=BC250_REG_DMU_MPC_OUT0_CSC_C33_C34_A)
        *out=color_model.words[0][(reg-BC250_REG_DMU_MPC_OUT0_CSC_C11_C12_A)/4];
    else if(reg>=BC250_REG_DMU_MPC_OUT0_CSC_C11_C12_B && reg<=BC250_REG_DMU_MPC_OUT0_CSC_C33_C34_B)
        *out=color_model.words[1][(reg-BC250_REG_DMU_MPC_OUT0_CSC_C11_C12_B)/4];
    else {CHECK(0);return STATUS_INVALID_PARAMETER;}
    return STATUS_SUCCESS;
}
static NTSTATUS MmioDcnWriteEx(const BC250_DEVICE*d,ULONG reg,ULONG value,BOOLEAN quiet)
{
    CHECK(quiet);
    if(!d->DcnWriteEnabled || TestWriteFail ||
       (color_model.fail_after_color && reg!=BC250_REG_DMU_OTG0_OTG_BLACK_COLOR))return STATUS_DEVICE_NOT_READY;
    model.writes++;
    if(reg==BC250_REG_DMU_OTG0_OTG_GLOBAL_SYNC_STATUS){
        CHECK(model.irq);CHECK((value&ALL_CLEAR)==OTG0_OTG_GLOBAL_SYNC_STATUS__VUPDATE_NO_LOCK_EVENT_CLEAR_MASK);
        model.last_sync=value;model.sync=value&~ALL_CLEAR;
        if(value&OTG0_OTG_GLOBAL_SYNC_STATUS__VUPDATE_NO_LOCK_EVENT_CLEAR_MASK)
            model.sync&=~OTG0_OTG_GLOBAL_SYNC_STATUS__VUPDATE_NO_LOCK_EVENT_OCCURRED_MASK;
    } else if(reg==BC250_REG_DMU_OTG0_OTG_BLANK_CONTROL){
        model.blank=value&~OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
        if(value&OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK)
            model.blank|=OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
        if(model.hold_blank)model.blank|=OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
        if(color_model.refuse_blank)model.blank&=~OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
        if(race_flip_on_blank_write && d->CommitBlankPending && d->SourceVisible){
            /* Simulate a concurrent DIRQL flip lifting CommitBlankPending while DcnSetVisibilityCore(FALSE) runs. */
            model.blank&=~(OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK|
                           OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DE_MODE_MASK|
                           OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK);
        }
    } else if(reg==BC250_REG_DMU_OTG0_OTG_DOUBLE_BUFFER_CONTROL)model.dbuf=value;
    else if(reg==BC250_REG_DMU_OTG0_OTG_BLACK_COLOR)color_model.black=value;
    else {CHECK(0);return STATUS_INVALID_PARAMETER;}
    return STATUS_SUCCESS;
}
/* The DDI entry logs through these two; the log itself is out of scope here, the call count is not. */
typedef enum {WddmDdiControlInterrupt,WddmDdiControlInterrupt2} BC250_WDDM_DDI;
static BC250_WDDM* WddmOf(const HANDLE hAdapter)
{
    const BC250_DEVICE* device=(const BC250_DEVICE*)hAdapter;
    return (device!=NULL)?(BC250_WDDM*)device->Wddm:NULL;
}
static BOOLEAN WddmFirstCalls(BC250_WDDM* wddm,BC250_WDDM_DDI ddi)
{
    (void)ddi;if(wddm==NULL)return FALSE;model.ddi_calls++;return FALSE;
}
/* BD-170: the VSync switch's history is wddm.c's evidence, host-tested in vidpn_flip_test.c. Here only its calls. */
static unsigned controlNotes;
static void WddmVSyncControlNote(BC250_WDDM* wddm,BOOLEAN on){(void)on;CHECK(wddm!=NULL);controlNotes++;}
/* BD-195: the connector's answers for the visibility DDI's link-off note. A hide never asks. */
static BOOLEAN connectorEnabled,linkNeedsPowerOn;
static unsigned linkQueries;
static BOOLEAN ConnectorIsEnabled(BC250_DEVICE*d){(void)d;return connectorEnabled;}
static BOOLEAN ConnectorLinkNeedsPowerOn(BC250_DEVICE*d,BOOLEAN*active,BOOLEAN*connected)
/* connector.h: the production helper takes Connector.Operation itself, so the caller must not hold it. */
{(void)d;CHECK(!model.irq);CHECK(!ConnectorHeld);linkQueries++;*active=!linkNeedsPowerOn;*connected=TRUE;return linkNeedsPowerOn;}
/* ACTUAL_SOURCE */
int main(void)
{
    BC250_DEVICE d={0};BC250_WDDM w={0};DXGKARG_SETVIDPNSOURCEVISIBILITY visible={0};
    ULONG fb[16],before[16];unsigned i,writes,arms;
    const ULONG other=OTG0_OTG_GLOBAL_SYNC_STATUS__VSTARTUP_INT_EN_MASK|OTG0_OTG_GLOBAL_SYNC_STATUS__VREADY_INT_EN_MASK;
    d.Wddm=&w;d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;d.DcnCaps=&Bc250DcnCaps201;d.Mmio=&model;d.Framebuffer=fb;d.FramebufferLength=sizeof(fb);d.DcnWriteEnabled=TRUE;d.VidPnFlipEnabled=TRUE;d.SourceVisible=TRUE;
    Bc250OtgBind(d.Otg,&d.OtgActiveMask,0u,0u,0u);
    d.Dxgk.DxgkCbSynchronizeExecution=MockSync;d.Dxgk.DxgkCbQueueDpc=MockQueue;
    model.sync=other|ALL_CLEAR;
    color_model.otg0=OTG0_OTG_CONTROL__OTG_MASTER_EN_MASK;   // a running OTG unless a case says otherwise (BD-195)
    CHECK(DcnVsyncEnable(&d,TRUE)==STATUS_SUCCESS);
    CHECK(d.DcnVsyncArmed==1 && model.sync_calls==1 && (model.sync&other)==other);
    CHECK(model.sync&OTG0_OTG_GLOBAL_SYNC_STATUS__VUPDATE_NO_LOCK_INT_EN_MASK);
    model.sync|=OTG0_OTG_GLOBAL_SYNC_STATUS__VUPDATE_NO_LOCK_EVENT_OCCURRED_MASK;
    model.irq=1;CHECK(DcnVsyncInterrupt(&d));model.irq=0;
    CHECK(d.DcnVsyncTicks==1 && d.Otg[0].PendingAckGen==d.Otg[0].RouteGen && model.queues==1);
    CHECK((model.sync&other)==other && d.DcnVsyncArmed==1);
    CHECK(d.DcnVsyncEntryTime>0 && d.DcnVsyncAckTime>d.DcnVsyncEntryTime);
    model.irq=1;
    CHECK(!DcnVsyncInterrupt(&d) && d.DcnVsyncNoEvent==1);
    d.Mmio=NULL;CHECK(!DcnVsyncInterrupt(&d) && d.DcnVsyncNoMmio==1);d.Mmio=&model;
    d.VidPnFlipEnabled=FALSE;CHECK(!DcnVsyncInterrupt(&d) && d.DcnVsyncFlipDisabled==1);d.VidPnFlipEnabled=TRUE;
    d.DcnVsyncArmed=0;CHECK(!DcnVsyncInterrupt(&d) && d.DcnVsyncUnarmed==1);d.DcnVsyncArmed=1;
    model.sync|=OTG0_OTG_GLOBAL_SYNC_STATUS__VUPDATE_NO_LOCK_EVENT_OCCURRED_MASK;
    TestReadFail=1;CHECK(!DcnVsyncInterrupt(&d) && d.DcnVsyncReadFailed==1);TestReadFail=0;
    d.DcnWriteEnabled=FALSE;CHECK(!DcnVsyncInterrupt(&d) && d.DcnVsyncAckFailed==1);d.DcnWriteEnabled=TRUE;
    CHECK(d.DcnVsyncTicks==1 && d.Otg[0].PendingAckGen==d.Otg[0].RouteGen && model.queues==1);
    model.irq=0;
    CHECK(DcnVsyncEnable(&d,FALSE)==STATUS_SUCCESS);
    CHECK(d.DcnVsyncArmed==0 && !(model.sync&OTG0_OTG_GLOBAL_SYNC_STATUS__VUPDATE_NO_LOCK_INT_EN_MASK));
    CHECK(DcnVsyncEnable(&d,TRUE)==STATUS_SUCCESS); // gfx rearm uses the same synchronized owner
    writes=model.writes;model.sync_status=STATUS_UNSUCCESSFUL;
    CHECK(DcnVsyncEnable(&d,FALSE)==STATUS_UNSUCCESSFUL);CHECK(model.writes==writes && d.DcnVsyncArmed==1);
    model.sync_status=STATUS_SUCCESS;
    // Preserve source pixels and unrelated control bits across repeated hide/show.
    model.blank=0x40000000u;model.dbuf=0x80000000u|OTG0_OTG_DOUBLE_BUFFER_CONTROL__OTG_BLANK_DATA_DOUBLE_BUFFER_EN_MASK;
    for(i=0;i<16;i++)fb[i]=before[i]=0x12340000u+i;
    for(i=0;i<5;i++){
        visible.Visible=FALSE;arms=model.arms;
        CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_SUCCESS);
        CHECK(!d.SourceVisible && d.DcnBlanked && (model.blank&OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK));
        CHECK(model.arms==arms && d.DcnVsyncArmed==1);
        CHECK((model.blank&0x40000000u)!=0 && model.dbuf==0x80000000u);
        CHECK(memcmp(fb,before,sizeof(fb))==0);
        visible.Visible=TRUE;
        CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_SUCCESS);
        CHECK(d.SourceVisible && !d.DcnBlanked && !(model.blank&OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK));
        CHECK(model.arms==arms+1 && d.DcnVsyncArmed==1);
        CHECK(memcmp(fb,before,sizeof(fb))==0);
    }
    // Reinitialization/inherited hardware: cached false cannot suppress unblank.
    d.DcnBlanked=FALSE;d.SourceVisible=FALSE;visible.Visible=TRUE;
    model.blank|=OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK |
        OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
    writes=model.writes;
    CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_SUCCESS);
    CHECK(model.writes==writes+1 && d.SourceVisible && !d.DcnBlanked);
    CHECK(!(model.blank&(OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK |
        OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK)));
    CHECK(memcmp(fb,before,sizeof(fb))==0);
    // With OTG0 routed to source 1, a source 0 update changes its mask only.
    Bc250OtgBind(&d.Otg[0],&d.OtgActiveMask,0u,0u,1u);
    visible.Visible=FALSE;
    DisplayUpdateSourceVisible(&d,&visible);
    CHECK(d.SourceVisible && !(d.DisplayLifecycle.TargetVisibleMask & 1ul));
    Bc250OtgBind(&d.Otg[0],&d.OtgActiveMask,0u,0u,0u);
    visible.Visible=TRUE;
    DisplayUpdateSourceVisible(&d,&visible);
    // Already-visible positive path samples hardware and avoids redundant writes.
    writes=model.writes;CHECK(DcnSetVisibility(&d,TRUE)==STATUS_SUCCESS);CHECK(model.writes==writes);
    // BD-341: a start without a firmware display has no pipe of its own until a runtime mode exists. The OS request
    // touches no register: a firmware pipe held black at a D0 stays black, and TRUE still ends the startup hold.
    d.DisplayStart=BC250_DISPLAY_START_NO_POST;d.StartVisibilityPending=1;
    model.blank|=OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK|OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
    writes=model.writes;visible.Visible=TRUE;
    CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_SUCCESS && d.SourceVisible && d.StartVisibilityPending==0);
    CHECK(model.writes==writes && (model.blank&OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK));
    visible.Visible=FALSE;
    CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_SUCCESS && !d.SourceVisible && model.writes==writes);
    // With a runtime mode the pipe is this driver's, and the request reaches the hardware as on an inherited start.
    d.RuntimeDisplayChanged=1;visible.Visible=TRUE;
    CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_SUCCESS && model.writes==writes+1 && !d.DcnBlanked);
    CHECK(!(model.blank&(OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK|OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK)));
    d.DisplayStart=BC250_DISPLAY_START_INHERITED;d.RuntimeDisplayChanged=0;
    // Current state can still be blank with the request bit cleared.
    model.blank|=OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
    CHECK(DcnSetVisibility(&d,TRUE)==STATUS_SUCCESS);
    CHECK(!(model.blank&OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK));
    d.DcnWriteEnabled=FALSE;visible.Visible=FALSE;
    CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_DEVICE_NOT_READY);
    CHECK(d.SourceVisible && !d.DcnBlanked && memcmp(fb,before,sizeof(fb))==0);
    // Preserve the inherited no-MMIO display-only show path and its fallback.
    d.VidPnFlipEnabled=FALSE;d.Mmio=NULL;visible.Visible=FALSE;
    CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_SUCCESS && !d.SourceVisible);
    for(i=0;i<16;i++)CHECK(fb[i]==0);
    visible.Visible=TRUE;CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_SUCCESS && d.SourceVisible);
    CHECK(DcnSetVisibility(&d,TRUE)==STATUS_SUCCESS);
    // Last request survives beyond the first32 per-device log calls.
    for(i=0;i<40;i++)CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_SUCCESS);
    CHECK(d.VisibilityCalls>32 && d.VisibilityLastSource==0 && d.VisibilityLastRequested==TRUE && d.VisibilityLastStatus==STATUS_SUCCESS);
    visible.VidPnSourceId=3;visible.Visible=FALSE;
    CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_INVALID_PARAMETER);
    CHECK(d.VisibilityLastSource==3 && !d.VisibilityLastRequested && d.VisibilityLastStatus==STATUS_INVALID_PARAMETER && d.SourceVisible);
    visible.VidPnSourceId=0;d.VidPnFlipEnabled=TRUE;
    CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_DEVICE_NOT_READY);
    CHECK(d.VisibilityLastSource==0 && !d.VisibilityLastRequested && d.VisibilityLastStatus==STATUS_DEVICE_NOT_READY && d.SourceVisible);
    {DXGKARG_COMMITVIDPN commit={{1,1}};DisplayRetainCommitPower(&d,&commit);
     CHECK(d.CommitPowerCalls==1 && d.CommitLastPowerTransition && d.CommitLastPoweredOff);
     commit.Flags.PathPoweredOff=0;DisplayRetainCommitPower(&d,&commit);
     CHECK(d.CommitPowerCalls==2 && d.CommitLastPowerTransition && !d.CommitLastPoweredOff);}
    CHECK(d.VisibilityTrueCalls+d.VisibilityFalseCalls==(ULONG)d.VisibilityCalls);
    CHECK(d.VisibilityFailures==3 && d.VisibilityFirstTrueStatus==STATUS_SUCCESS && d.VisibilityLastTrueStatus==STATUS_SUCCESS);
    for(i=0;i<BC250_VISIBILITY_HISTORY_COUNT;i++){
        ULONG sequence=(ULONG)d.VisibilityCalls-BC250_VISIBILITY_HISTORY_COUNT+i+1;
        BC250_VISIBILITY_EVENT*e=&d.VisibilityHistory[(sequence-1)%BC250_VISIBILITY_HISTORY_COUNT];
        CHECK(e->Call==sequence && e->EndQpc>e->BeginQpc);
        if(sequence==(ULONG)d.VisibilityCalls)CHECK(e->Requested==FALSE && e->Status==STATUS_DEVICE_NOT_READY && e->SourceVisible);
        else if(sequence+1==(ULONG)d.VisibilityCalls)CHECK(e->Source==3 && e->Status==STATUS_INVALID_PARAMETER);
        else CHECK(e->Requested==TRUE && e->Status==STATUS_SUCCESS);
    }
    CHECK(model.stalls==5); // two frame reads per hide enclose a complete frame; one model poll each
    // The diagnostic must retain TRUE timeout even after the next FALSE succeeds.
    d.Mmio=&model;d.DcnWriteEnabled=TRUE;d.DcnBlanked=TRUE;d.SourceVisible=FALSE;
    model.blank=OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK|OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
    model.hold_blank=1;visible.Visible=TRUE;
    CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_IO_TIMEOUT);
    visible.Visible=FALSE;CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_SUCCESS);
    {BC250_VISIBILITY_EVENT*show=&d.VisibilityHistory[((ULONG)d.VisibilityCalls-2)%BC250_VISIBILITY_HISTORY_COUNT];
     BC250_VISIBILITY_EVENT*hide=&d.VisibilityHistory[((ULONG)d.VisibilityCalls-1)%BC250_VISIBILITY_HISTORY_COUNT];
     CHECK(show->Requested && show->Status==STATUS_IO_TIMEOUT && show->EndQpc-show->BeginQpc==500001);
     CHECK(!hide->Requested && hide->Status==STATUS_SUCCESS && hide->Blanked);
     CHECK(d.VisibilityFailures==4 && d.VisibilityLastTrueStatus==STATUS_IO_TIMEOUT && d.VisibilityLastStatus==STATUS_SUCCESS);}
    // BD-195: a show over a connected sink whose link is off is counted whatever its status; a hide never asks, an
    // active link is not counted, and the count goes on past the 32 logged calls.
    CHECK(d.VisibilityCalls>32 && linkQueries==0 && d.VisibilityLinkOff==0);
    connectorEnabled=TRUE;linkNeedsPowerOn=TRUE;model.hold_blank=0;
    visible.Visible=TRUE;(void)Bc250SetVidPnSourceVisibility(&d,&visible);
    CHECK(linkQueries==1 && d.VisibilityLinkOff==1);
    visible.Visible=FALSE;CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_SUCCESS);
    CHECK(linkQueries==1 && d.VisibilityLinkOff==1);
    linkNeedsPowerOn=FALSE;visible.Visible=TRUE;(void)Bc250SetVidPnSourceVisibility(&d,&visible);
    CHECK(linkQueries==2 && d.VisibilityLinkOff==1);
    connectorEnabled=FALSE;
    // The ControlInterrupt DDI on the software-timer path: the VSync switch arms the timer on enable and leaves it
    // armed on disable (the timer keeps its phase, only the report stops), the completed interrupt is accepted and
    // switches nothing, any other type is refused, and no adapter switches nothing at all.
    d.VidPnFlipEnabled=FALSE;w.VSyncArmed=0;w.Stopping=0;w.VSyncEnabled=FALSE;arms=model.arms;
    CHECK(Bc250WddmControlInterrupt(&d,DXGK_INTERRUPT_CRTC_VSYNC,TRUE)==STATUS_SUCCESS);
    CHECK(w.VSyncEnabled && w.VSyncArmed && model.arms==arms+1);
    CHECK(Bc250WddmControlInterrupt(&d,DXGK_INTERRUPT_CRTC_VSYNC,FALSE)==STATUS_SUCCESS);
    CHECK(!w.VSyncEnabled && w.VSyncArmed && model.arms==arms+1);
    CHECK(Bc250WddmControlInterrupt(&d,DXGK_INTERRUPT_DMA_COMPLETED,FALSE)==STATUS_SUCCESS);
    CHECK(!w.VSyncEnabled && w.VSyncArmed && model.arms==arms+1);
    CHECK(Bc250WddmControlInterrupt(&d,DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY,TRUE)==STATUS_NOT_IMPLEMENTED);
    CHECK(!w.VSyncEnabled && model.arms==arms+1);
    CHECK(Bc250WddmControlInterrupt(NULL,DXGK_INTERRUPT_CRTC_VSYNC,TRUE)==STATUS_SUCCESS);
    CHECK(model.arms==arms+1 && model.ddi_calls==4);
    CHECK(controlNotes==2);     // the two CRTC_VSYNC calls with an adapter
    // BD-170 r6: no flip answer of this driver waits for the OS's VSync DPC (no request is ever answered busy,
    // docs/design/vidpn-flip.md section 7.2), so the switch changes the VSync report and the history only.
    CHECK(Bc250WddmControlInterrupt(&d,DXGK_INTERRUPT_CRTC_VSYNC,FALSE)==STATUS_SUCCESS && !w.VSyncEnabled);
    CHECK(Bc250WddmControlInterrupt(&d,DXGK_INTERRUPT_CRTC_VSYNC,TRUE)==STATUS_SUCCESS && w.VSyncEnabled);
    CHECK(Bc250WddmControlInterrupt(&d,DXGK_INTERRUPT_CRTC_VSYNC,FALSE)==STATUS_SUCCESS && !w.VSyncEnabled);
    CHECK(controlNotes==5);
    // BD-439: DxgkDdiControlInterrupt2 on both software-timer and OTG0 hardware VSync paths.
    // Neither DISABLE_KEEP_PHASE nor DISABLE_NO_PHASE disarms OTG0 hardware VSync or the software timer.
    {
        DXGKARG_CONTROLINTERRUPT2 ctrl;
        unsigned notes=controlNotes;
        d.VidPnFlipEnabled=TRUE;d.DcnVsyncArmed=0;w.VSyncEnabled=0;writes=model.writes;
        ctrl.InterruptType=DXGK_INTERRUPT_CRTC_VSYNC;ctrl.CrtcVsyncState=DXGK_VSYNC_ENABLE;
        CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_SUCCESS && w.VSyncEnabled==1 && d.DcnVsyncArmed==1);
        CHECK(controlNotes==notes+1 && model.writes==writes+1);
        ctrl.CrtcVsyncState=DXGK_VSYNC_DISABLE_KEEP_PHASE;
        CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_SUCCESS && w.VSyncEnabled==0 && d.DcnVsyncArmed==1);
        CHECK(controlNotes==notes+2 && model.writes==writes+1);
        ctrl.CrtcVsyncState=DXGK_VSYNC_DISABLE_NO_PHASE;
        CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_SUCCESS && w.VSyncEnabled==0 && d.DcnVsyncArmed==1);
        CHECK(controlNotes==notes+3 && model.writes==writes+1);
        ctrl.CrtcVsyncState=(DXGK_CRTC_VSYNC_STATE)3;
        CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_INVALID_PARAMETER && w.VSyncEnabled==0 && d.DcnVsyncArmed==1);
        CHECK(controlNotes==notes+3);
        ctrl.InterruptType=DXGK_INTERRUPT_DMA_COMPLETED;ctrl.InterruptState=DXGK_INTERRUPT_ENABLE;
        CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_SUCCESS);
        ctrl.InterruptState=DXGK_INTERRUPT_DISABLE;
        CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_SUCCESS);
        ctrl.InterruptState=(DXGK_INTERRUPT_STATE)2;
        CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_INVALID_PARAMETER);
        ctrl.InterruptType=DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY;
        ctrl.CrtcVsyncState=DXGK_VSYNC_DISABLE_NO_PHASE;
        CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_NOT_IMPLEMENTED);
        ctrl.InterruptType=DXGK_INTERRUPT_CRTC_VSYNC;ctrl.CrtcVsyncState=DXGK_VSYNC_ENABLE;
        CHECK(Bc250WddmControlInterrupt2(NULL,ctrl)==STATUS_SUCCESS);
        d.VidPnFlipEnabled=FALSE;
    }
    // Startup is a hardware hold even when the presenting path uses CPU copy.
    // An internal surface restore or flip is not an OS visibility request.
    d.VidPnFlipEnabled=FALSE;d.Mmio=&model;d.DcnWriteEnabled=TRUE;
    d.StartVisibilityPending=1;d.SourceVisible=FALSE;d.DcnBlanked=FALSE;
    memcpy(fb,before,sizeof(fb));
    model.blank=0;model.hold_blank=0;
    CHECK(DcnSetVisibility(&d,FALSE)==STATUS_SUCCESS);
    CHECK(d.DcnBlanked && d.StartVisibilityPending && !d.SourceVisible);
    CHECK(DcnSetVisibility(&d,TRUE)==STATUS_SUCCESS);
    CHECK(d.DcnBlanked && d.StartVisibilityPending && !d.SourceVisible);
    CHECK(memcmp(fb,before,sizeof(fb))==0);
    visible.Visible=TRUE;
    TestReadFail=1;
    CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_DEVICE_NOT_READY);
    CHECK(d.StartVisibilityPending && !d.SourceVisible && d.DcnBlanked && !ConnectorHeld);
    TestReadFail=0;TestWriteFail=1;
    CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_DEVICE_NOT_READY);
    CHECK(d.StartVisibilityPending && !d.SourceVisible && d.DcnBlanked);
    TestWriteFail=0;model.hold_blank=1;
    CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_IO_TIMEOUT);
    CHECK(d.StartVisibilityPending && !d.SourceVisible && d.DcnBlanked);
    model.hold_blank=0;
    CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_SUCCESS);
    CHECK(!d.StartVisibilityPending && d.SourceVisible && !d.DcnBlanked && !ConnectorHeld);
    // No first-flip requirement: explicit OS TRUE released the CPU path.
    // Missing write ownership cannot release an admitted startup hold.
    d.StartVisibilityPending=1;d.SourceVisible=FALSE;d.DcnWriteEnabled=FALSE;d.Mmio=NULL;
    CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_DEVICE_NOT_READY);
    CHECK(d.StartVisibilityPending && !d.SourceVisible && !ConnectorHeld);
    // The initial ownership precheck is read-only on unsupported pipes. No
    // inferred RGB from the framebuffer, and no ignored second active target.
    {
        BOOLEAN touched=TRUE;
        static const ULONG limited[6]={0x00001b67u,0x02010000u,0x1b670000u,0x02010000u,0,0x02011b67u};
        static const ULONG ycbcr601[6]={0xf4440e04u,0x1004fdb9u,0x10160831u,0x02010320u,0xf6b7fb45u,0x10040e04u};
        d.Mmio=&model;d.DcnWriteEnabled=TRUE;model.hold_blank=0;
        memset(&color_model,0,sizeof(color_model));writes=model.writes;
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_NOT_SUPPORTED && !touched && model.writes==writes);
        color_model.otg0=OTG0_OTG_CONTROL__OTG_MASTER_EN_MASK;color_model.otg1=OTG1_OTG_CONTROL__OTG_MASTER_EN_MASK;
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_NOT_SUPPORTED && !touched && model.writes==writes);
        color_model.otg1=0;color_model.black=0xffffffffu;
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_SUCCESS && touched);
        CHECK(color_model.black==0xc0000000u && memcmp(fb,before,sizeof(fb))==0);
        // RGB limited black is 64/64/64 in the 10-bit OTG fields. The stale
        // inactive bank must not cause refusal of a recognized active bank.
        color_model.mode=1;memcpy(color_model.words[0],limited,sizeof(limited));
        memset(color_model.words[1],0xff,sizeof(limited));
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_SUCCESS && touched);
        CHECK(color_model.black==0xc4010040u);
        color_model.mode=2;memcpy(color_model.words[1],ycbcr601,sizeof(ycbcr601));
        memset(color_model.words[0],0xff,sizeof(limited));
        // AMD YCbCr CV black is B/R=0x1f4,Y=0x40; the 420 packing has two Ys.
        for(i=0;i<3;i++) {
            color_model.format=i<<FMT0_FMT_CONTROL__FMT_PIXEL_ENCODING__SHIFT;
            CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_SUCCESS && touched);
            CHECK(color_model.black==(i==2?0xc40101f4u:0xdf4101f4u));
        }
        writes=model.writes;color_model.words[1][0]^=1;
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_NOT_SUPPORTED && !touched && model.writes==writes);
        color_model.words[1][0]^=1;color_model.coefficient_format=MPC_OUT_CSC_COEF_FORMAT__MPC_OCSC0_COEF_FORMAT_MASK;
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_NOT_SUPPORTED && !touched && model.writes==writes);
        color_model.coefficient_format=0;color_model.change_mode=1;color_model.mode_reads=0;
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_DEVICE_BUSY && !touched && model.writes==writes);
        color_model.change_mode=0;color_model.mode=3;
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_NOT_SUPPORTED && !touched && model.writes==writes);
        color_model.mode=0;color_model.format=1u<<FMT0_FMT_CONTROL__FMT_PIXEL_ENCODING__SHIFT;
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_NOT_SUPPORTED && !touched && model.writes==writes);
        color_model.format=0;color_model.freeze_frame=1;model.stalls=0;
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_IO_TIMEOUT && !touched && model.writes==writes);
        CHECK(model.stalls==BC250_DCN_VISIBILITY_POLL_MAX_US/BC250_DCNFLIP_POLL_STEP_US);
        color_model.freeze_frame=0;TestWriteFail=1;
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_DEVICE_NOT_READY && !touched && model.writes==writes);
        TestWriteFail=0;color_model.readback_bad=1;
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_DEVICE_DATA_ERROR && touched && model.writes==writes+1);
        color_model.readback_bad=0;color_model.fail_after_color=1;
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_DEVICE_NOT_READY && touched);
        color_model.fail_after_color=0;color_model.refuse_blank=1;color_model.frame_wait=800;model.stalls=0;
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_IO_TIMEOUT && touched);
        CHECK(model.stalls==1000); // one 100ms budget, including the 80ms color witness
        color_model.refuse_blank=0;color_model.frame_wait=0;color_model.update_lock=OTG0_OTG_MASTER_UPDATE_LOCK__OTG_MASTER_UPDATE_LOCK_MASK;
        writes=model.writes;
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_DEVICE_BUSY && !touched && model.writes==writes);
        color_model.update_lock=OTG0_OTG_MASTER_UPDATE_LOCK__UPDATE_LOCK_STATUS_MASK;
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_DEVICE_BUSY && !touched && model.writes==writes);
        color_model.update_lock=0;color_model.lock_after_edge=1;color_model.lock_reads=0;
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_DEVICE_BUSY && !touched && model.writes==writes);
        color_model.lock_after_edge=0;color_model.frame=OTG0_OTG_STATUS_FRAME_COUNT__OTG_FRAME_COUNT_MASK-1;
        CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_SUCCESS && touched); // counter wrap
    }
    // BD-195 (tester.38 rc1): the link disable's hide (DcnSetVisibility FALSE) with the OTG stopped by a commit whose
    // Apply failed after OTG_DISABLE. No frame counts and the blank state never latches. Before the fix this was
    // STATUS_IO_TIMEOUT after the whole 100 ms budget, on every later commit (`phase 1 step 5 status C00000B5`).
    {
        memset(&color_model,0,sizeof(color_model));color_model.freeze_frame=1;color_model.black=0x12345678u;
        d.Mmio=&model;d.DcnWriteEnabled=TRUE;d.StartVisibilityPending=0;d.DcnBlanked=FALSE;
        model.hold_blank=0;color_model.refuse_blank=1;   // CURRENT_BLANK_STATE never changes on a stopped OTG
        model.blank=0x40000000u;model.dbuf=0x80000000u|OTG0_OTG_DOUBLE_BUFFER_CONTROL__OTG_BLANK_DATA_DOUBLE_BUFFER_EN_MASK;
        model.stalls=0;writes=model.writes;
        CHECK(DcnSetVisibility(&d,FALSE)==STATUS_SUCCESS);
        CHECK(model.stalls==0 && d.DcnBlanked && model.writes==writes+2);
        CHECK((model.blank&OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK) && (model.blank&0x40000000u));
        CHECK(model.dbuf==0x80000000u && color_model.black==0x12345678u);
        // A failed read of OTG_CONTROL writes nothing.
        writes=model.writes;TestReadFail=1;
        CHECK(DcnSetVisibility(&d,FALSE)==STATUS_DEVICE_NOT_READY && model.writes==writes);
        TestReadFail=0;
        // The OTG running again: the hide takes the witnessed black colour and waits for the blank, as before.
        color_model.otg0=OTG0_OTG_CONTROL__OTG_MASTER_EN_MASK;color_model.freeze_frame=0;color_model.refuse_blank=0;
        model.blank=0;model.stalls=0;
        CHECK(DcnSetVisibility(&d,FALSE)==STATUS_SUCCESS && model.stalls>0 && color_model.black==0u);
        // A running OTG whose frame counter is frozen still times out: only a stopped OTG skips the wait.
        color_model.freeze_frame=1;model.stalls=0;
        CHECK(DcnSetVisibility(&d,FALSE)==STATUS_IO_TIMEOUT);
        CHECK(model.stalls==BC250_DCN_VISIBILITY_POLL_MAX_US/BC250_DCNFLIP_POLL_STEP_US);
        color_model.freeze_frame=0;
        // Commit (d): DcnSetSourceVisibility clears CommitBlankPending on both TRUE and FALSE.
        d.CommitBlankPending=1;
        CHECK(DcnSetSourceVisibility(&d,TRUE)==STATUS_SUCCESS && !d.CommitBlankPending);
        d.CommitBlankPending=1;
        CHECK(DcnSetSourceVisibility(&d,FALSE)==STATUS_SUCCESS && !d.CommitBlankPending);
        // Concurrent DIRQL flip must not unblank underneath DcnSetSourceVisibility(FALSE):
        // CommitBlankPending must be cleared under interrupt synchronization before writing OTG_BLANK_CONTROL.
        d.Wddm=&w;d.Dxgk.DxgkCbSynchronizeExecution=MockSync;model.sync_status=STATUS_SUCCESS;
        d.SourceVisible=TRUE;d.CommitBlankPending=1;model.blank=0;model.stalls=0;
        {unsigned syncs_before=model.sync_calls;
        race_flip_on_blank_write=1;
        CHECK(DcnSetSourceVisibility(&d,FALSE)==STATUS_SUCCESS);
        race_flip_on_blank_write=0;
        CHECK(model.sync_calls>syncs_before && !d.CommitBlankPending && d.DcnBlanked);
        CHECK((model.blank & OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK)!=0);}
        // Non-DCN-2.01 display backends fail closed with zero MMIO/sync calls.
        {
            unsigned syncs_before=model.sync_calls, writes_before=model.writes, arms_before=model.arms;
            BOOLEAN touched=TRUE;
            DXGKARG_CONTROLINTERRUPT2 ctrl;
            d.DisplayBackend=BC250_DISPLAY_BACKEND_NONE;
            d.SourceVisible=FALSE;
            w.VSyncEnabled=0;
            w.VSyncArmed=0;
            CHECK(DcnVsyncEnable(&d,TRUE)==STATUS_NOT_SUPPORTED && model.sync_calls==syncs_before && model.writes==writes_before);
            CHECK(DcnSetVisibility(&d,FALSE)==STATUS_NOT_SUPPORTED && model.writes==writes_before);
            CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_NOT_SUPPORTED && !touched && model.writes==writes_before);
            model.irq=1;CHECK(!DcnVsyncInterrupt(&d) && model.writes==writes_before);model.irq=0;
            visible.VidPnSourceId=0;visible.Visible=TRUE;
            connectorEnabled=TRUE;linkNeedsPowerOn=TRUE;
            { unsigned lq_before=linkQueries;
            CHECK(Bc250SetVidPnSourceVisibility(&d,&visible)==STATUS_INVALID_PARAMETER && !d.SourceVisible &&
                  model.arms==arms_before && model.writes==writes_before && linkQueries==lq_before); }
            connectorEnabled=FALSE;linkNeedsPowerOn=FALSE;
            CHECK(Bc250SetVidPnSourceVisibility(NULL,&visible)==STATUS_INVALID_PARAMETER);
            CHECK(Bc250SetVidPnSourceVisibility(&d,NULL)==STATUS_INVALID_PARAMETER);
            WddmVSyncArm(&d,TRUE);
            CHECK(model.arms==arms_before && !w.VSyncArmed);
            CHECK(Bc250WddmControlInterrupt(&d,DXGK_INTERRUPT_CRTC_VSYNC,TRUE)==STATUS_NOT_IMPLEMENTED && !w.VSyncEnabled && model.arms==arms_before);
            CHECK(Bc250WddmControlInterrupt(&d,DXGK_INTERRUPT_DMA_COMPLETED,TRUE)==STATUS_SUCCESS);
            memset(&ctrl,0,sizeof(ctrl));
            ctrl.InterruptType=DXGK_INTERRUPT_CRTC_VSYNC;ctrl.CrtcVsyncState=DXGK_VSYNC_ENABLE;
            CHECK(Bc250WddmControlInterrupt2(&d,ctrl)==STATUS_NOT_IMPLEMENTED && !w.VSyncEnabled && model.arms==arms_before);
            touched=TRUE;
            d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_3_1_4;
            CHECK(DcnVsyncEnable(&d,TRUE)==STATUS_NOT_SUPPORTED && model.sync_calls==syncs_before && model.writes==writes_before);
            CHECK(DcnSetVisibility(&d,FALSE)==STATUS_NOT_SUPPORTED && model.writes==writes_before);
            CHECK(DcnBeginStartVisibility(&d,&touched)==STATUS_NOT_SUPPORTED && !touched && model.writes==writes_before);
            model.irq=1;CHECK(!DcnVsyncInterrupt(&d) && model.writes==writes_before);model.irq=0;
            d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;
        }
        // Fail-closed EpochInvalidationPending handling on DCN 2.01 ISR, DcnVsyncEnable, and WddmVSyncArm.
        {
            LONG oldGen;
            unsigned queuesBefore, writesBefore;
            d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;
            d.Mmio=&model;d.DcnWriteEnabled=TRUE;d.VidPnFlipEnabled=TRUE;d.DcnVsyncArmed=1;
            w.Stopping=0;w.VSyncArmed=0;
            d.Dxgk.DxgkCbSynchronizeExecution=MockSync;model.sync_status=STATUS_SUCCESS;
            Bc250OtgBind(d.Otg,&d.OtgActiveMask,0u,0x250001u,0u);
            oldGen=d.Otg[0].RouteGen;
            // DcnVsyncInterrupt refuses the ACK token while EpochInvalidationPending != 0, yet it dismissed the
            // hardware event, so the shared-line answer is "handled" and only the DPC is suppressed.
            Bc250OtgMarkInvalidationPending(d.Otg,0u);
            model.sync=OTG0_OTG_GLOBAL_SYNC_STATUS__VUPDATE_NO_LOCK_INT_EN_MASK |
                       OTG0_OTG_GLOBAL_SYNC_STATUS__VUPDATE_NO_LOCK_EVENT_OCCURRED_MASK;
            queuesBefore=model.queues;writesBefore=model.writes;
            d.DcnVsyncAckNoToken=0;d.DcnVsyncTicks=0;d.DcnVsyncAckTime=0;
            model.irq=1;CHECK(DcnVsyncInterrupt(&d));model.irq=0;
            CHECK(model.writes==writesBefore+1 && d.Otg[0].PendingAckGen==0 &&
                  model.queues==queuesBefore && d.Otg[0].EpochInvalidationPending==1);
            // The dismissed event leaves its trace: one counted token refusal, no tick, and the ack stamp of
            // the vblank the driver really did claim.
            CHECK(d.DcnVsyncAckNoToken==1 && d.DcnVsyncTicks==0 && d.DcnVsyncAckTime>0);
            // DcnVsyncEnable(TRUE) fails closed on failing sync, preserving pending state.
            d.DcnVsyncArmed=0;
            d.Otg[0].PendingAckGen=oldGen;
            d.Otg[0].LatchedGenToken=5u;
            model.sync_status=STATUS_UNSUCCESSFUL;
            CHECK(DcnVsyncEnable(&d,TRUE)==STATUS_UNSUCCESSFUL);
            CHECK(d.DcnVsyncArmed==0 && d.Otg[0].EpochInvalidationPending==1 &&
                  d.Otg[0].RouteGen==oldGen && d.Otg[0].PendingAckGen==oldGen && d.Otg[0].LatchedGenToken==5u);
            // When sync runs, DcnVsyncEnableSynchronized flushes BEFORE MMIO enable (even if MMIO read fails).
            model.sync_status=STATUS_SUCCESS;
            TestReadFail=1;
            CHECK(DcnVsyncEnable(&d,TRUE)==STATUS_DEVICE_NOT_READY);
            TestReadFail=0;
            CHECK(d.DcnVsyncArmed==0 && d.Otg[0].EpochInvalidationPending==0 &&
                  d.Otg[0].RouteGen!=oldGen && d.Otg[0].PendingAckGen==0 && d.Otg[0].LatchedGenToken==0u);
            // Clean recovery: DcnVsyncEnable(TRUE) flushes pending invalidation and arms hardware VSync.
            oldGen=d.Otg[0].RouteGen;
            d.Otg[0].PendingAckGen=oldGen;
            d.Otg[0].LatchedGenToken=7u;
            Bc250OtgMarkInvalidationPending(d.Otg,0u);
            CHECK(DcnVsyncEnable(&d,TRUE)==STATUS_SUCCESS);
            CHECK(d.DcnVsyncArmed==1 && d.Otg[0].EpochInvalidationPending==0 &&
                  d.Otg[0].RouteGen!=oldGen && d.Otg[0].PendingAckGen==0 && d.Otg[0].LatchedGenToken==0u);
            // WddmVSyncArm(TRUE) retries flush even if DcnVsyncArmed is already 1.
            oldGen=d.Otg[0].RouteGen;
            d.Otg[0].PendingAckGen=oldGen;
            d.Otg[0].LatchedGenToken=9u;
            Bc250OtgMarkInvalidationPending(d.Otg,0u);
            WddmVSyncArm(&d,TRUE);
            CHECK(d.DcnVsyncArmed==1 && d.Otg[0].EpochInvalidationPending==0 &&
                  d.Otg[0].RouteGen!=oldGen && d.Otg[0].PendingAckGen==0 && d.Otg[0].LatchedGenToken==0u);
            // SW timer branch: WddmVSyncArm(TRUE) blocks arming on failing sync and succeeds on recovery.
            d.VidPnFlipEnabled=FALSE;w.VSyncArmed=0;
            oldGen=d.Otg[0].RouteGen;
            d.Otg[0].PendingAckGen=oldGen;
            d.Otg[0].LatchedGenToken=11u;
            Bc250OtgMarkInvalidationPending(d.Otg,0u);
            model.sync_status=STATUS_UNSUCCESSFUL;
            WddmVSyncArm(&d,TRUE);
            CHECK(!w.VSyncArmed && d.Otg[0].EpochInvalidationPending==1 &&
                  d.Otg[0].RouteGen==oldGen && d.Otg[0].PendingAckGen==oldGen && d.Otg[0].LatchedGenToken==11u);
            model.sync_status=STATUS_SUCCESS;
            WddmVSyncArm(&d,TRUE);
            CHECK(w.VSyncArmed && d.Otg[0].EpochInvalidationPending==0 &&
                  d.Otg[0].RouteGen!=oldGen && d.Otg[0].PendingAckGen==0 && d.Otg[0].LatchedGenToken==0u);
        }
    }
    printf("display visibility/sync: %u checks, %u failures\n",checks,failures);return failures?1:0;
}
