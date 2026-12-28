/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host-only admission/lifecycle tests of the actual lab replug request. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "bc250kmd_escape.h"
#include "display_io.h"
#include "display_backend.h"
#include "power_phase.h"
typedef unsigned char BOOLEAN;
typedef unsigned long ULONG;
typedef long LONG, NTSTATUS;
typedef unsigned char KIRQL;
#define FALSE 0
#define TRUE 1
#define PASSIVE_LEVEL 0
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xc00000a3L)
#define STATUS_INVALID_DEVICE_STATE ((NTSTATUS)0xc0000184L)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xc000000dL)
#define STATUS_ACCESS_DENIED ((NTSTATUS)0xc0000022L)
#define STATUS_DEVICE_BUSY ((NTSTATUS)0x80000011L)
#define STATUS_DEVICE_DATA_ERROR ((NTSTATUS)0xc000009cL)
#define STATUS_IO_DEVICE_ERROR ((NTSTATUS)0xc0000185L)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xc00000bbL)
#define NT_SUCCESS(x) ((NTSTATUS)(x) >= 0)
#define RtlZeroMemory(p,n) memset(p,0,n)
#define RTL_NUMBER_OF(a) (sizeof(a)/sizeof((a)[0]))
#define DelayedWorkQueue 1
#define LabEscapeConnectorReplug 11
#define BC250_CHILD_UID 0x250001u
#define BC250_CHILD_EVENT_INDICATE 2u
#define StatusConnection 1u
#define D3DKMDT_VOT_DISPLAYPORT_EXTERNAL 10u
typedef struct {
    ULONG Type, ChildUid;
    struct { BOOLEAN Connected; } HotPlug;
} DXGK_CHILD_STATUS;
#pragma warning(push)
#pragma warning(disable:4201) // Same anonymous bitfield overlay as D3DDDI_ESCAPEFLAGS.
typedef union {
    ULONG Value;
    struct { ULONG HardwareAccess:1, Reserved0:2, NoAdapterSynchronization:1, Reserved1:28; };
} D3DDDI_ESCAPEFLAGS;
#pragma warning(pop)
typedef char REPLUG_SIZE_CHECK[(sizeof(BC250_ESCAPE_CONNECTOR_REPLUG_DATA)==64 && sizeof(BC250_ESCAPE)==64)?1:-1];
typedef struct {
    ULONG Generation;
    volatile LONG References;
    unsigned Edid;
} BC250_CONNECTOR_SNAPSHOT;
typedef struct { unsigned Events; int Sense, Rx; } TEST_HPD;
typedef struct {
    int Lock, Idle;
    TEST_HPD Hpd;
    volatile LONG Refusals, Interrupts, RxInterrupts, Restoring, Publications, Stale;
    ULONG OperationGeneration;
    BC250_CONNECTOR_SNAPSHOT* Snapshot;
    volatile LONG Running, Enabled, Generation, Pending, RxPending, HdrMetaPending, VrrStatePending, Suspended;
    LONG Queued;
    void* WorkItem;
    ULONG DisableGeneration, DisableRearms;   /* BD-195: ConnectorDisableNext */
    volatile LONG DisableSpent, Notifications, NotifyFailures;
} BC250_CONNECTOR;
typedef struct {
    BC250_CONNECTOR Connector;
    BC250_DISPLAY_BACKEND DisplayBackend;
    const BC250_DCN_CAPS* DcnCaps;
    BOOLEAN FullWddm;
    ULONG DisplayStart;
    /* The dispatcher fixture includes this helper fixture and uses these fields. */
    void* Mmio;
    BOOLEAN MmioWriteEnabled,VramEnabled,VramWriteEnabled,MmioGartEnabled,MmioPspEnabled;
    BOOLEAN MmioGfxEnabled,MmioIhEnabled,DcnWriteEnabled;
    int Smu;
    struct { ULONG Width,Height,Pitch,ColorFormat; } Post;
    volatile LONG DisplayOnlyPresents;
    volatile LONG RetainedPowerPhase;
    struct {
        BOOLEAN (*DxgkCbQueueDpc)(void*);
        NTSTATUS (*DxgkCbIndicateChildStatus)(void*,DXGK_CHILD_STATUS*);
        void* DeviceHandle;
    } Dxgk;
} BC250_DEVICE;
static unsigned Checks, Failures, Queues, WorkQueues, Markers, LabChecks;
static unsigned ChildStatusCalls, ConnChangeCalls, ChildEventCalls, HealthOutCalls;
static BOOLEAN ModelLatch, LastChildConnected, LastConnConnected, LastHealthConnected;
static ULONG LastConnTarget, LastConnTech, SnapshotTech;
static KIRQL Irql;
static BOOLEAN Admin, LabEnabled, QueueResult;
static BC250_DEVICE* DeviceSeen;
#define CHECK(x) do { ++Checks; if (!(x)) { ++Failures; printf("FAIL line %u: %s\n",(unsigned)__LINE__,#x); } } while (0)
static KIRQL KeGetCurrentIrql(void) { return Irql; }
static LONG InterlockedCompareExchange(volatile LONG* p,LONG value,LONG compare)
{ LONG old=*p; if(old==compare)*p=value; return old; }
static LONG InterlockedIncrement(volatile LONG* p) { return ++*p; }
static LONG InterlockedExchange(volatile LONG* p,LONG value) { LONG old=*p;*p=value;return old; }
static void KeAcquireSpinLock(int* lock,KIRQL* old) { CHECK(!*lock);*old=Irql;*lock=1;Irql=2; }
static void KeReleaseSpinLock(int* lock,KIRQL old) { CHECK(*lock);*lock=0;Irql=old; }
static void KeClearEvent(int* event) { *event=0; }
static void ConnectorWorker(void* object,void* context) { (void)object;(void)context; }
static void IoQueueWorkItem(void* item,void (*worker)(void*,void*),int kind,void* context)
{
    CHECK(item==DeviceSeen->Connector.WorkItem && worker==ConnectorWorker);
    CHECK(kind==DelayedWorkQueue && context==DeviceSeen && DeviceSeen->Connector.Lock==1);
    ++WorkQueues;
}
static BOOLEAN Queue(void* context)
{
    BC250_DEVICE* d=context;
    CHECK(d==DeviceSeen && d->Connector.Lock==1 && Irql==2);
    CHECK(d->Connector.Pending==1);
    ++Queues; return QueueResult;
}
static BOOLEAN CallerIsAdmin(void) { return Admin; }
static BOOLEAN LabDiagnosticsAllowed(void) { ++LabChecks;return LabEnabled; }
static void LabEscapeAdmitted(int family,const char* marker)
{ CHECK(family==LabEscapeConnectorReplug && !strcmp(marker,"lab:connector-replug"));++Markers; }
static LONG InterlockedDecrement(volatile LONG* p) { return --*p; }
#define CONNECTOR_TAG 1u
static void ExFreePoolWithTag(BC250_CONNECTOR_SNAPSHOT* s,unsigned tag)
{ CHECK(s->References==0 && tag==CONNECTOR_TAG && !DeviceSeen->Connector.Lock); }
static int Bc250HpdInterrupt(TEST_HPD* h,int* sense,int* rx)
{ *sense=h->Sense;*rx=h->Rx;return 1; }
static BOOLEAN HoldDpc(void* context)
{
    CHECK(context==DeviceSeen && !DeviceSeen->Connector.Lock);
    ++Queues;
    return FALSE; /* DPC already queued. Do not start a worker here. */
}
static NTSTATUS MockIndicateChildStatus(void* h,DXGK_CHILD_STATUS* child)
{ CHECK(h==DeviceSeen && child->Type==StatusConnection && child->ChildUid==BC250_CHILD_UID);
  ++ChildStatusCalls; LastChildConnected=child->HotPlug.Connected; return STATUS_SUCCESS; }
static void ConnectorChildRecord(BC250_DEVICE* d,ULONG kind,BOOLEAN connected,LONG sense,NTSTATUS status)
{ (void)d;(void)kind;(void)connected;(void)sense;(void)status;++ChildEventCalls; }
static void StartHealthOutput(BC250_DEVICE* d,ULONG start,BOOLEAN connected)
{ (void)d;(void)start;++HealthOutCalls;LastHealthConnected=connected; }
static BOOLEAN ConnectionChangeModelActive(BC250_DEVICE* d) { (void)d; return ModelLatch; }
static ULONG ConnectorSnapshotLinkType(BC250_DEVICE* d) { (void)d; return SnapshotTech; }
static NTSTATUS ConnectionChangeReportMonitor(BC250_DEVICE* d,ULONG targetId,BOOLEAN connected,ULONG linkTargetType)
{ (void)d;++ConnChangeCalls;LastConnTarget=targetId;LastConnConnected=connected;LastConnTech=linkTargetType;return STATUS_SUCCESS; }
#define GuardLog(...) ((void)0)

/* ACTUAL_SOURCE */

static void Reset(BC250_DEVICE* d,BC250_ESCAPE_CONNECTOR_REPLUG_DATA* p)
{
    memset(d,0,sizeof(*d));memset(p,0,sizeof(*p));
    d->DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;
    d->DcnCaps=&Bc250DcnCaps201;
    d->FullWddm=TRUE;d->Connector.Running=d->Connector.Enabled=1;
    d->Connector.Generation=19;d->Connector.WorkItem=d;d->Connector.Idle=1;
    d->Dxgk.DeviceHandle=d;d->Dxgk.DxgkCbQueueDpc=Queue;d->Dxgk.DxgkCbIndicateChildStatus=MockIndicateChildStatus;
    p->Magic=BC250_ESCAPE_MAGIC;p->Command=BC250_ESCAPE_CONNECTOR_REPLUG;
    p->AbiVersion=BC250_CONNECTOR_REPLUG_ABI;
    Admin=LabEnabled=QueueResult=TRUE;Irql=0;Queues=WorkQueues=Markers=LabChecks=0;DeviceSeen=d;
    ChildStatusCalls=ConnChangeCalls=ChildEventCalls=HealthOutCalls=0;
    ModelLatch=FALSE;LastChildConnected=LastConnConnected=LastHealthConnected=FALSE;
    LastConnTarget=LastConnTech=0;SnapshotTech=D3DKMDT_VOT_DISPLAYPORT_EXTERNAL;
}
static void Refused(BC250_DEVICE* d,BC250_ESCAPE_CONNECTOR_REPLUG_DATA* p,ULONG flags,NTSTATUS want)
{
    ConnectorReplugEscape(d,p,flags);
    CHECK((NTSTATUS)p->NtStatus==want && p->Status!=BC250_ESCAPE_STATUS_DONE);
    CHECK(!Queues && !WorkQueues && !Markers && d->Connector.Generation==19 && !d->Connector.Pending);
    CHECK(!p->Generation && !p->DpcQueued);
}
/* Discovery waits for AUX with the operation mutex held. Deliver events before
 * the DPC can run. Both displays use the same child UID and differ in EDID. */
static void DelayedDiscovery(void)
{
    unsigned model,mode;
    for(model=0;model<2;++model)for(mode=0;mode<4;++mode) {
        BC250_DEVICE d;
        BC250_ESCAPE_CONNECTOR_REPLUG_DATA p;
        BC250_CONNECTOR* c=&d.Connector;
        BC250_CONNECTOR_SNAPSHOT first={19,1,1},late={19,1,1},next={21,1,2};
        BC250_CONNECTOR_SNAPSHOT *held,*read;
        const int edge=(mode&1u)!=0,rx=(mode&2u)!=0;
        Reset(&d,&p);ModelLatch=(BOOLEAN)model;
        d.Dxgk.DxgkCbQueueDpc=HoldDpc;
        c->OperationGeneration=first.Generation;
        CHECK(Publish(&d,&first) && DiscoveryCurrent(&d));
        held=ConnectorSnapshotAcquire(&d);
        CHECK(held==&first && first.References==2);
        if(edge || rx) {
            c->Hpd.Events=edge?1u:0u;c->Hpd.Sense=!edge;c->Hpd.Rx=rx;
            CHECK(ConnectorInterrupt(&d));
            CHECK(c->Generation==(edge?20:19) && c->Pending==edge && c->RxPending==rx);
            CHECK(DiscoveryCurrent(&d)==!edge);
        }
        if(edge) {
            c->Hpd.Sense=1;c->Hpd.Rx=0;
            CHECK(ConnectorInterrupt(&d));
            CHECK(c->Generation==21 && c->Pending && Queues==2 && !WorkQueues);
            CHECK(!DiscoveryCurrent(&d) && !ConnectorSnapshotAcquire(&d));
            CHECK(!Publish(&d,&late) && c->Stale==1 && c->Publications==1);
            CHECK(c->Snapshot==&first && first.References==2);
            Indicate(&d,TRUE,late.Generation);
            CHECK(!ChildStatusCalls && !ConnChangeCalls && !ChildEventCalls);
            ConnectorSnapshotRelease(&late);
            c->OperationGeneration=next.Generation;
            CHECK(Publish(&d,&next) && DiscoveryCurrent(&d));
        } else {
            CHECK(Publish(&d,&late) && !c->Stale && DiscoveryCurrent(&d));
        }
        read=ConnectorSnapshotAcquire(&d);
        CHECK(read==(edge?&next:&late) && read->Edid==(edge?2u:1u));
        CHECK(held==&first && held->Edid==1 && held->References==1);
        Indicate(&d,TRUE,c->OperationGeneration);
        CHECK(ChildStatusCalls==1u-model && ConnChangeCalls==model && ChildEventCalls==1);
        CHECK(!model || LastConnTarget==BC250_CHILD_UID);
        d.DcnCaps=NULL;
        Indicate(&d,FALSE,c->OperationGeneration);
        CHECK(ChildStatusCalls==1u-model && ConnChangeCalls==model && ChildEventCalls==1);
        ConnectorSnapshotRelease(read);
        ConnectorSnapshotRelease(held);
        ConnectorSnapshotRelease(c->Snapshot);
        CHECK(!first.References && !late.References && (!edge || !next.References));
        CHECK(c->Publications==2 && !c->Lock && !WorkQueues && !Irql);
    }
}
int main(void)
{
    BC250_DEVICE d;BC250_ESCAPE_CONNECTOR_REPLUG_DATA p;ULONG generation;BOOLEAN queued;unsigned i;
    D3DDDI_ESCAPEFLAGS flags={0};flags.NoAdapterSynchronization=1;
    Reset(&d,&p);ConnectorReplugEscape(&d,&p,flags.Value);
    CHECK(p.Status==BC250_ESCAPE_STATUS_DONE && p.NtStatus==0 && p.Generation==20 && p.DpcQueued==1);
    CHECK(Queues==1 && !WorkQueues && Markers==1 && d.Connector.Pending==1 && !d.Connector.Queued);
    ConnectorDpc(&d);
    CHECK(WorkQueues==1 && d.Connector.Queued==1 && d.Connector.Idle==0);
    ConnectorDpc(&d);CHECK(WorkQueues==1); // One worker even with repeated DPCs.
    Reset(&d,&p);QueueResult=FALSE;ConnectorReplugEscape(&d,&p,flags.Value);
    CHECK(p.Status==BC250_ESCAPE_STATUS_DONE && p.Generation==20 && !p.DpcQueued && d.Connector.Pending==1);
    ConnectorDpc(&d);CHECK(WorkQueues==1); // An already queued DPC consumes the request.
    Reset(&d,&p);Admin=FALSE;Refused(&d,&p,flags.Value,STATUS_ACCESS_DENIED);CHECK(!LabChecks);
    Reset(&d,&p);LabEnabled=FALSE;Refused(&d,&p,flags.Value,STATUS_ACCESS_DENIED);
    for(i=0;i<32;++i) {
        if(i==flags.Value)continue;
        Reset(&d,&p);Refused(&d,&p,i,STATUS_INVALID_PARAMETER);CHECK(!LabChecks);
    }
    Reset(&d,&p);p.AbiVersion++;Refused(&d,&p,flags.Value,STATUS_INVALID_PARAMETER);
    for(i=0;i<8;++i) { Reset(&d,&p);p.Reserved[i]=1;Refused(&d,&p,flags.Value,STATUS_INVALID_PARAMETER); }
    Reset(&d,&p);Irql=2;Refused(&d,&p,flags.Value,STATUS_INVALID_DEVICE_STATE);CHECK(!LabChecks);
    Reset(&d,&p);d.Connector.Running=0;Refused(&d,&p,flags.Value,STATUS_DEVICE_NOT_READY);
    Reset(&d,&p);d.Connector.Enabled=0;Refused(&d,&p,flags.Value,STATUS_DEVICE_NOT_READY);
    Reset(&d,&p);d.Connector.Suspended=1;Refused(&d,&p,flags.Value,STATUS_DEVICE_NOT_READY);
    Reset(&d,&p);d.Connector.WorkItem=NULL;Refused(&d,&p,flags.Value,STATUS_DEVICE_NOT_READY);
    Reset(&d,&p);d.FullWddm=FALSE;Refused(&d,&p,flags.Value,STATUS_DEVICE_NOT_READY);
    Reset(&d,&p);d.Dxgk.DxgkCbQueueDpc=NULL;Refused(&d,&p,flags.Value,STATUS_DEVICE_NOT_READY);
    for(i=1;i<4;++i) { Reset(&d,&p);d.RetainedPowerPhase=(LONG)i;Refused(&d,&p,flags.Value,STATUS_DEVICE_NOT_READY); }
    Reset(&d,&p);Irql=2;generation=99;queued=TRUE;
    CHECK(ConnectorReplug(&d,&generation,&queued)==STATUS_INVALID_DEVICE_STATE);
    CHECK(!generation && !queued && !Queues);
    /* Non-DCN-2.01 backends and NULL device refuse replug with STATUS_NOT_SUPPORTED and zero DPC queues. */
    Reset(&d,&p);d.DisplayBackend=BC250_DISPLAY_BACKEND_NONE;Refused(&d,&p,flags.Value,STATUS_NOT_SUPPORTED);
    Reset(&d,&p);d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_3_1_4;Refused(&d,&p,flags.Value,STATUS_NOT_SUPPORTED);
    Reset(&d,&p);generation=99;queued=TRUE;
    CHECK(ConnectorReplug(NULL,&generation,&queued)==STATUS_NOT_SUPPORTED);
    CHECK(!generation && !queued && !Queues);
    CHECK(ConnectorReplug(&d,NULL,&queued)==STATUS_INVALID_PARAMETER && !Queues);
    CHECK(ConnectorReplug(&d,&generation,NULL)==STATUS_INVALID_PARAMETER && !Queues);
    Reset(&d,&p);ConnectorReplugEscape(&d,&p,flags.Value);d.Connector.Running=0;ConnectorDpc(&d);
    CHECK(Queues==1 && WorkQueues==0); // Stop wins after the request, before its DPC.
    /* BD-195: a failed disable re-arms the worker at most CONNECTOR_DISABLE_REARMS (3) times for one generation. A new
     * generation starts a new count, and a stopped connector is never re-armed. The literal 3 below holds the bound. */
    Reset(&d,&p);
    for(i=1;i<=CONNECTOR_DISABLE_REARMS;++i) {
        d.Connector.Pending=0;
        CHECK(ConnectorDisableNext(&d.Connector,19,STATUS_DEVICE_BUSY)==CONNECTOR_DISABLE_REARM);
        CHECK(d.Connector.Pending==1 && d.Connector.DisableRearms==i);
    }
    d.Connector.Pending=0;
    CHECK(ConnectorDisableNext(&d.Connector,19,STATUS_DEVICE_BUSY)==CONNECTOR_DISABLE_SPENT);
    CHECK(!d.Connector.Pending && d.Connector.DisableRearms==3 && d.Connector.DisableSpent==1);
    CHECK(ConnectorDisableNext(&d.Connector,20,STATUS_DEVICE_BUSY)==CONNECTOR_DISABLE_REARM && d.Connector.Pending==1);
    CHECK(d.Connector.DisableGeneration==20 && d.Connector.DisableRearms==1);
    d.Connector.Pending=0;d.Connector.Running=0;
    CHECK(ConnectorDisableNext(&d.Connector,21,STATUS_DEVICE_BUSY)==CONNECTOR_DISABLE_STOPPED);
    CHECK(!d.Connector.Pending && d.Connector.DisableRearms==0 && d.Connector.DisableSpent==1);
    /* ISM (verify-15-28, missed state machine): BUSY is not the only failure of a disable. The DP-audio stop debt
     * (NOT_READY), a failed HDMI journal stop (DATA_ERROR) and an I/O or ATOM failure in the disable itself
     * (IO_DEVICE_ERROR) re-arm the same bounded way. Before, they ended the worker with no re-arm, no publish and no
     * Indicate: the snapshot stayed unreadable and each commit answered NOT_READY until a physical re-plug. */
    {
        static const NTSTATUS failures[]={STATUS_DEVICE_NOT_READY,STATUS_DEVICE_DATA_ERROR,STATUS_IO_DEVICE_ERROR};
        unsigned f;
        for(f=0;f<RTL_NUMBER_OF(failures);++f) {
            Reset(&d,&p);
            for(i=1;i<=CONNECTOR_DISABLE_REARMS;++i) {
                d.Connector.Pending=0;
                CHECK(ConnectorDisableNext(&d.Connector,19,failures[f])==CONNECTOR_DISABLE_REARM);
                CHECK(d.Connector.Pending==1 && d.Connector.DisableRearms==i);
            }
            d.Connector.Pending=0;
            CHECK(ConnectorDisableNext(&d.Connector,19,failures[f])==CONNECTOR_DISABLE_SPENT);
            CHECK(!d.Connector.Pending && d.Connector.DisableSpent==1);
        }
        /* Mixed causes of one generation share one count: a BUSY then a NOT_READY are two of the three. */
        Reset(&d,&p);
        CHECK(ConnectorDisableNext(&d.Connector,19,STATUS_DEVICE_BUSY)==CONNECTOR_DISABLE_REARM);
        CHECK(ConnectorDisableNext(&d.Connector,19,STATUS_DEVICE_NOT_READY)==CONNECTOR_DISABLE_REARM);
        CHECK(d.Connector.DisableRearms==2);
    }
    /* A disable that succeeded proceeds and touches neither the count nor Pending. */
    Reset(&d,&p);d.Connector.DisableGeneration=19;d.Connector.DisableRearms=2;
    CHECK(ConnectorDisableNext(&d.Connector,19,STATUS_SUCCESS)==CONNECTOR_DISABLE_PROCEED);
    CHECK(!d.Connector.Pending && d.Connector.DisableRearms==2 && !d.Connector.DisableSpent);
    CHECK(!Queues && !WorkQueues);
    /* BD-195: a DP sink that does not answer AUX yet after HPD (timeout, NACK, spent budget) is discovered again.
     * A failed pad cleanup, a refused register, a busy engine or a sink this driver does not drive is not. */
    CHECK(ConnectorDiscoveryRetryable(BC250_DISP_STATUS_TIMEOUT,0));
    CHECK(ConnectorDiscoveryRetryable(BC250_DISP_STATUS_DEVICE,0));
    CHECK(ConnectorDiscoveryRetryable(BC250_DISP_STATUS_BUDGET,0));
    CHECK(!ConnectorDiscoveryRetryable(BC250_DISP_STATUS_TIMEOUT,BC250_DISP_STATUS_DEVICE));
    CHECK(!ConnectorDiscoveryRetryable(BC250_DISP_STATUS_SUCCESS,0));
    CHECK(!ConnectorDiscoveryRetryable(BC250_DISP_STATUS_ACCESS_DENIED,0));
    CHECK(!ConnectorDiscoveryRetryable(BC250_DISP_STATUS_BUSY,0));
    CHECK(!ConnectorDiscoveryRetryable(BC250_DISP_STATUS_NOT_SUPPORTED,0));
    CHECK(!ConnectorDiscoveryRetryable(BC250_DISP_STATUS_MISMATCH,0));
    CHECK(!ConnectorDiscoveryRetryable(BC250_DISP_STATUS_INVALID,0));
    /* S4 Indicate latch: latch clear calls DxgkCbIndicateChildStatus; latch set calls ConnectionChangeReportMonitor
     * (never DxgkCbIndicateChildStatus) for both disconnect and connect with snapshot LinkTargetType. */
    Reset(&d,&p);ModelLatch=FALSE;
    Indicate(&d,TRUE,19);
    CHECK(ChildStatusCalls==1 && LastChildConnected && !ConnChangeCalls && HealthOutCalls==1 && LastHealthConnected);
    Reset(&d,&p);ModelLatch=TRUE;SnapshotTech=5u;
    Indicate(&d,FALSE,19);
    CHECK(!ChildStatusCalls && ConnChangeCalls==1 && LastConnTarget==BC250_CHILD_UID && !LastConnConnected);
    Indicate(&d,TRUE,19);
    CHECK(!ChildStatusCalls && ConnChangeCalls==2 && LastConnTarget==BC250_CHILD_UID && LastConnConnected && LastConnTech==5u);
    CHECK(HealthOutCalls==2 && LastHealthConnected && ChildEventCalls==2);
    /* Stale generation does nothing under either model. */
    Indicate(&d,FALSE,18);
    CHECK(ConnChangeCalls==2 && !ChildStatusCalls);
    DelayedDiscovery();
    printf("connector replug: %u checks, %u failures\n",Checks,Failures);
    return Failures ? 1 : 0;
}
