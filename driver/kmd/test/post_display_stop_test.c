/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include <stdint.h>
#include "display_start.h"     /* BD-341: the display-start state */
#include <stddef.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
/* Plain integers, and the runner's include path holds driver\kmd: the count of the refusal
 * classes that the extracted WddmStop walks. */
#include "gdi_render.h"
#include "device_profile.h"
#include "display_backend.h"
#include "display_lifecycle.h"
#include "display_rotation.h"
#include "gpu_clock.h"
#include "wddm29_iommu_bridge.h"
typedef int32_t NTSTATUS;
typedef long LONG;
typedef unsigned long ULONG;
typedef unsigned UINT;
typedef unsigned long long ULONGLONG;
typedef size_t SIZE_T;
typedef int BOOLEAN;
typedef void* PVOID;
typedef int KIRQL;
typedef struct {int64_t QuadPart;} LARGE_INTEGER;
typedef unsigned D3DDDI_VIDEO_PRESENT_TARGET_ID;
typedef unsigned D3DDDIFORMAT;
typedef struct {unsigned Flags;} DXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS, *PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS;
#ifndef _In_
#define _In_
#endif
#ifndef _Out_
#define _Out_
#endif
#ifndef _Inout_
#define _Inout_
#endif
#define TRUE 1
#define FALSE 0
#define D3DDDIFMT_UNKNOWN 0u
#define D3DDDIFMT_A8R8G8B8 21u
#define D3DDDIFMT_X8R8G8B8 22u
#define D3DKMDT_VPPR_IDENTITY 1u
#define PAGE_READWRITE 0x04u
#define PAGE_NOCACHE 0x200u
#define PAGE_WRITECOMBINE 0x400u
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000Du)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009Au)
#define STATUS_GRAPHICS_INVALID_PIXELFORMAT ((NTSTATUS)0xC01E0300u)
#define STATUS_GRAPHICS_INVALID_STRIDE ((NTSTATUS)0xC01E0301u)
static LONG InterlockedExchange(volatile LONG*p,LONG v);
LONG InterlockedCompareExchange(volatile LONG*p,LONG v,LONG c);
#include "otg_vsync.h"
typedef struct {unsigned Width,Height,Pitch,ColorFormat,TargetId;LARGE_INTEGER PhysicAddress;} DXGK_DISPLAY_INFORMATION,*PDXGK_DISPLAY_INFORMATION;
typedef struct LIST_ENTRY {struct LIST_ENTRY *Flink,*Blink;} LIST_ENTRY;
typedef struct BC250_PAGING_JOB {struct BC250_PAGING_JOB*Next;} BC250_PAGING_JOB;
typedef struct {LIST_ENTRY Link;} BC250_WDDM_OBJECT;
/* OcTier/WideUv: the board unbind resets them. PassiveClock as well (smu.h): it says that the clock of this start
   is observed and never written, and a stopped device holds no such state. */
typedef struct {BOOLEAN BoardAllowed; volatile long OcTier; volatile long WideUv; volatile long PassiveClock;} BOARD_BLOCK;
/* The ring channel of one IB node, as much of wddm.c's BC250_WDDM_RING as the stop reaches: the completion queue,
 * whose Count is "a job is on this ring", and the timer with its DPC. The stop's own drain loops are what read it. */
typedef struct {unsigned Count;} BC250_GFX_COMPLETION_QUEUE;
typedef struct {BC250_GFX_COMPLETION_QUEUE Pending;BOOLEAN TimerArmed;int Timer,Dpc;} BC250_WDDM_RING;
#define BC250_WDDM_NODE_3D 0u
#define BC250_WDDM_NODE_COMPUTE 2u
typedef struct {
    BC250_WDDM_RING Gfx,Compute;        /* node 2: compute-node.md */
    int PagingHwPending,Lock,Stopping,VSyncArmed,VSyncTimer,PagingSubmitTimer,PagingDrainTimer;
    int PagingSubmitDpc,PagingDrainDpc,VSyncDpc,ReportDpc;
    long LastCompletedFence,VSyncTicks;
    BC250_PAGING_JOB *PagingHead,*PagingTail;
    LIST_ENTRY Objects;
    struct {void *Buckets;} ObjectIndex;
    /* The GDI totals the real WddmStop writes to the log. The count of the refusal classes comes
     * from the shipping header, so a new class reaches this harness by itself. */
    long long GdiRenderCalls,GdiRenderCommands,GdiRenderItems,GdiRenderDwords;
    long long GdiRenderRefusedCall,GdiRenderMalformed,GdiRenderOutside,GdiRenderEmpty;
    long long GdiRenderOverflow,GdiRenderItemRefused,GdiRenderColorFillRedFirst;
    long long GdiRenderKmCalls;
    long long GdiRenderSameSkip,GdiRenderSameOrdered,GdiRenderSameReordered,GdiRenderSameUnordered;
    long long GdiRenderBatchRefused,GdiRenderFallback;
    long long GdiRenderPeakSubRects,GdiRenderPeakDwords;
    long long GdiRenderRefused[Bc250GdiRefusals];
    /* The capacity, scope and DMA-placement counters of the stop's later GDI lines. */
    long long GdiRenderDwordsCommitted,GdiRenderCapacityShort,GdiRenderPeakCommandLength,GdiRenderOmittedSubRects;
    long long GdiRenderIbFull,GdiRenderIbOverflow,GdiRenderDmaShort,GdiRenderAboveProducer,GdiRenderScopeRefused;
    long long GdiRenderDmaAppend,GdiRenderDmaSubmitted,GdiRenderDmaRaced;
    long long GdiRenderDmaUnknown,GdiRenderDmaFull,GdiRenderDmaSmall,GdiRenderDmaLost;
    long GdiCmdBytesWanted;
} BC250_WDDM;
struct _BC250_DEVICE;
typedef struct _BC250_DISPLAY_BRIDGE_OPS {
    void (*Stop)(struct _BC250_DEVICE* Device, PVOID Context);
} BC250_DISPLAY_BRIDGE_OPS;
typedef struct _BC250_DEVICE {
    BC250_WDDM *Wddm;
    void* PhysicalDeviceObject;
    const BC250_DISPLAY_BRIDGE_OPS* DisplayBridgeOps;
    PVOID DisplayBridgeContext;
    BOARD_BLOCK Smu,Hwmon;
    unsigned long OcTier;
    int Started,ModeActive,SourceVisible,CommitSeen,PresentSeen,FullWddm,SystemDisplayReady;
    volatile long DcnVsyncArmed;
    volatile long StartVisibilityPending;
    volatile long CommitBlankPending;
    BOOLEAN InheritedSignalValid;
    BOOLEAN PostDisplayStopAttempted;
    NTSTATUS PostDisplayStopStatus;
    BOOLEAN StopDone;
    BOOLEAN DmaRemappingActive;
    int IommuLock;
    BC250_WDDM29_IOMMU_STATE Iommu;
    volatile long IommuExclusiveBlocking;
    ULONG GpuCounterFreqKhz;
    BC250_CLOCK_TSC_DESC ClockTsc;
    ULONGLONG VramTopReserved;
    void* PhoenixCaps;
    void *Framebuffer;
    size_t FramebufferLength;
    ULONG FramebufferCacheProtect;
    DXGK_DISPLAY_INFORMATION Post;
    DXGK_DISPLAY_INFORMATION RuntimePost;
    volatile long RuntimePostValid, RuntimeDisplayChanged;
    volatile long RetainedPowerPhase;
    BOOLEAN VidPnFlipEnabled;
    ULONG Rotation;
    volatile long OtgActiveMask;
    BC250_OTG_VSYNC Otg[BC250_OTG_COUNT];
    ULONG TargetColor[BC250_DISPLAY_MAX_TARGETS];
    ULONG CommittedSourceFormat, CommittedSourceWidth, CommittedSourceHeight;
    volatile long CommittedWireBpc, CommittedHdr10, CommittedVrrActive;
    volatile long CommittedVrrMinVTotal, CommittedVrrMaxVTotal;
    volatile long LastProgrammedVTotalMin, LastProgrammedVTotalMax;
    ULONG PendingVrrVTotalMin, PendingVrrVTotalMax;
    ULONG CommittedVrrRange, CommittedVrrTiming;
    BC250_DISPLAY_LIFECYCLE DisplayLifecycle;
    unsigned long DisplayStart;      /* BD-341: display_start.h */
    void* RuntimeFramebuffer;
    size_t RuntimeFramebufferLength;
    LARGE_INTEGER RuntimeFramebufferPhysical;
    volatile long ApertureOffered;
    const BC250_DEVICE_PROFILE* Profile;
    BC250_DISPLAY_BACKEND DisplayBackend;
    const BC250_DCN_CAPS* DcnCaps;
} BC250_DEVICE;
#include "connector_handoff.h"
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3u)
#define STATUS_IO_TIMEOUT ((NTSTATUS)0xC00000B5u)
#define STATUS_DEVICE_DATA_ERROR ((NTSTATUS)0xC000009Cu)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBu)
#define STATUS_IO_DEVICE_ERROR ((NTSTATUS)0xC0000185u)
#define NT_SUCCESS(s) ((s)>=0)
#define BC250_CHILD_UID 0x250001u
#define D3DDDI_ID_UNINITIALIZED 0xffffffffu
#define BC250_WDDM_STOP_DRAIN_MS 1          // BD-114: the stop drain has its own bound now, not the watchdog budget
#define BC250_WDDM_TAG 1
#define BC250_TAG 2
#define KernelMode 0
#define StageStopEnter 70
#define StageStopDone 79
#define RtlZeroMemory(p,n) memset(p,0,n)
#define CONTAINING_RECORD(p,t,f) ((t*)((char*)(p)-offsetof(t,f)))
static unsigned checks,failures;
#define CHECK(x) do {++checks;if(!(x)){++failures;printf("FAIL %d: %s\n",__LINE__,#x);}}while(0)
/* BD-090: the lines the stop and the release write, as the ring holds them, so that the self-check is tested too. */
static char logLines[128][256];
static unsigned logCount,keptThrough;
static void GuardLog(const char* format,...)
{ va_list a;va_start(a,format);vsnprintf(logLines[logCount%128],sizeof(logLines[0]),format,a);va_end(a);logCount++; }
static int logged(const char* line)
{ unsigned i;for(i=0;i<logCount && i<128;i++)if(strcmp(logLines[i],line)==0)return 1;return 0; }
static int ownedPdo,foreignPdo;
static void* ownerIdentity;
static void DriverStateSetBoardAllowed(BOOLEAN allowed) { (void)allowed; }
static int AdapterOwnerIs(void* identity){return identity && identity==ownerIdentity;}
/* Reset by init(), so these are "in this run", unlike the totals the stubs below count. */
static struct {unsigned joined,smu,restores,vidmm,objects,unmaps,dpm,hdmiStops,connectorStops,rlcTraces,bridgeStops;NTSTATUS result,hdmiResult;} model;
static void MockBridgeStop(BC250_DEVICE* d, PVOID ctx) { (void)d; (void)ctx; model.bridgeStops++; }
static const BC250_DISPLAY_BRIDGE_OPS mockBridgeOps = { MockBridgeStop };
static void WddmGpuFence(BC250_DEVICE*d){(void)d;}
static void WddmGpuFencePaging(BC250_DEVICE*d){(void)d;}
static void WddmGpuFenceCompute(BC250_DEVICE*d){(void)d;}
static void WddmGpuFencesFromDpc(BC250_DEVICE*d){(void)d;}
static void KeDelayExecutionThread(int k,int a,LARGE_INTEGER*t){(void)k;(void)a;(void)t;}
static void KeAcquireSpinLock(int*l,KIRQL*i){(void)l;*i=0;}
static void KeReleaseSpinLock(int*l,KIRQL i){(void)l;(void)i;}
static void ExAcquireFastMutex(int*l){CHECK(*l==0);*l=1;}
static void ExReleaseFastMutex(int*l){CHECK(*l==1);*l=0;}
static void KeCancelTimer(int*t){(void)t;}
static void KeRemoveQueueDpc(int*d){(void)d;}
static LONG InterlockedExchange(volatile LONG*p,LONG v){LONG old=*p;*p=v;return old;}
/* Not static: the release of 8869edf5 (the base peel) calls none of these, and a static one it never calls would not
   build under /W4 /WX. */
LONG InterlockedCompareExchange(volatile LONG*p,LONG v,LONG c){LONG old=*p;if(old==c)*p=v;return old;}
static unsigned char mappedFb[128];
static PVOID MmMapIoSpaceEx(LARGE_INTEGER phys, SIZE_T len, ULONG prot)
{ (void)phys;(void)len;(void)prot;return mappedFb; }
static void DcnCursorOffQuiet(BC250_DEVICE*d){(void)d;}
static NTSTATUS DcnRestorePostDisplaySerialized(BC250_DEVICE*d){(void)d;return STATUS_SUCCESS;}
static void ModesetRestoreQuiet(BC250_DEVICE*d){(void)d;}
static unsigned healthLocks;
void StartHealthEnter(BC250_DEVICE*d){(void)d;CHECK(!healthLocks);healthLocks++;}
void StartHealthLeave(BC250_DEVICE*d){(void)d;CHECK(healthLocks==1);healthLocks--;}
static void InterlockedExchangePointer(BC250_WDDM**p,void*v){*p=v;}
static NTSTATUS DcnVsyncEnable(BC250_DEVICE*d,BOOLEAN on){(void)d;CHECK(!on);return STATUS_SUCCESS;}
static void KeFlushQueuedDpcs(void){model.joined++;}
/* dcn.c's DcnRestorePostDisplaySerialized: once a detach or a runtime mode set RuntimeDisplayChanged, only a valid
   RuntimePost on the reserved buffer can be restored (DcnRuntimeSurfaceAuthorized). */
static NTSTATUS DcnStop(BC250_DEVICE*d)
{
    CHECK(d->StartVisibilityPending==0);CHECK(model.smu && (d->Framebuffer || !Bc250DisplayBackendHasDisplay(d->DisplayBackend)));CHECK(!d->Smu.BoardAllowed && !d->Hwmon.BoardAllowed);CHECK(model.objects==0 && model.vidmm==0);model.restores++;
    if(d->RuntimeDisplayChanged && (!d->RuntimePostValid || d->RuntimePost.PhysicAddress.QuadPart!=d->RuntimeFramebufferPhysical.QuadPart))
        return STATUS_DEVICE_NOT_READY;
    return model.result;
}
/* connector_link.c's ConnectorLinkHandoff (connector_link_test runs the real one). The model gives its answer; an
   ENABLED answer leaves what a successful commit onto the reserved buffer leaves (Apply). */
static struct {unsigned calls;ULONG action;NTSTATUS status;} handoffModel;
NTSTATUS ConnectorLinkHandoff(BC250_DEVICE*d,BC250_LINK_HANDOFF*h)
{
    CHECK(healthLocks==1 && d->StartVisibilityPending==0);
    CHECK(model.smu==0 && model.restores==0 && model.dpm==0 && model.unmaps==0);   /* before any teardown */
    memset(h,0,sizeof(*h));handoffModel.calls++;h->Action=handoffModel.action;h->Status=handoffModel.status;
    if(h->Action==BC250_LINK_HANDOFF_ENABLED || h->Action==BC250_LINK_HANDOFF_FAILED) {
        h->Detached=1;h->Width=1920;h->Height=1200;h->PixelKhz=154000;
    }
    if(h->Action==BC250_LINK_HANDOFF_ENABLED) {
        d->RuntimePost=d->Post;d->RuntimePost.Width=h->Width;d->RuntimePost.Height=h->Height;
        d->RuntimePost.Pitch=7680;d->RuntimePost.PhysicAddress=d->RuntimeFramebufferPhysical;
        d->RuntimePostValid=1;d->RuntimeDisplayChanged=1;
    }
    return h->Status;
}
static void VidMmStop(BC250_DEVICE*d){(void)d;CHECK(model.joined && model.restores==1);model.vidmm++;}
static void WddmSummaryOf(BC250_WDDM*w){(void)w;}
static void WddmUnbindAllOtgs(BC250_DEVICE*d){(void)d;}
static int IsListEmpty(LIST_ENTRY*h){return h->Flink==h;}
static LIST_ENTRY*RemoveHeadList(LIST_ENTRY*h){LIST_ENTRY*e=h->Flink;h->Flink=e->Flink;h->Flink->Blink=h;return e;}
static void WddmReleaseCaptures(BC250_WDDM_OBJECT*o){(void)o;CHECK(model.restores==1);}
static void*freedOrder[4];
static void ExFreePoolWithTag(void*p,int tag){(void)tag;CHECK(model.restores==1 && model.vidmm==1);if(model.objects<4)freedOrder[model.objects]=p;model.objects++;}
static void HangDetectorStop(BC250_DEVICE* d){(void)d;CHECK(model.smu==0 && model.restores==0);}   /* KMD172: before any teardown */
/* dcn_cursor.c: the hardware pointer goes off first, before any owner below changes the pipe or unmaps BAR5. The
   release turns it off before its handoff and the teardown it runs turns it off once more: two calls. */
static unsigned cursorStops;
static void DcnCursorStop(BC250_DEVICE*d){(void)d;CHECK(model.smu==0 && model.restores==0 && model.unmaps==0);cursorStops++;}
static void StartHealthClose(BC250_DEVICE*d){(void)d;}
static void GuardRecordStopBegin(BC250_DEVICE*d){StartHealthClose(d);CHECK(model.unmaps==0);}
static void GuardRecordStopDone(BC250_DEVICE*d){(void)d;CHECK(model.unmaps==1);}
/* board_memory_service.c, board_memory_identity.c: the stop path ends the board memory operation and
   drops the captured identity. Neither one is what this test is about. */
static void BoardMemoryStop(BC250_DEVICE*d){(void)d;}
static NTSTATUS ConnectorStop(BC250_DEVICE*d){CHECK(d->StartVisibilityPending==0);CHECK(model.smu==0 && model.unmaps==0);model.connectorStops++;return STATUS_SUCCESS;}
static void ConnectorBufferRelease(BC250_DEVICE*d){CHECK(model.restores==1);d->RuntimeFramebuffer=NULL;}
static void BoardMemoryIdentityClear(BC250_DEVICE*d){CHECK(!d->Smu.BoardAllowed && !d->Hwmon.BoardAllowed);}
static void GuardStage(int s){(void)s;}
static void GuardLogKeep(void){keptThrough=logCount;}
/* BD-090: the give-back runs once per stop of a started device, after the last block is down. */
static unsigned releases;
static void GuardReleaseStart(BC250_DEVICE* d){(void)d;CHECK(model.unmaps==1);releases++;}
/* One kept log file per device stop (0.7.216.10), named before any teardown, so that the stop's own lines land in it. */
static unsigned stopEpisodes;
static void GuardLogKeepEpisode(const wchar_t*label)
{CHECK(wcscmp(label,L"stop")==0);CHECK(model.smu==0 && model.restores==0);stopEpisodes++;}
static unsigned dpmStops;
static int cpuStopped;          /* within one scenario: CpuStop ran; init clears it */
/* KMD175: the DPM governor puts the floor back while the SMU owner is still online, before any teardown. */
static void DpmStop(BC250_DEVICE*d){(void)d;CHECK(model.smu==0 && model.restores==0 && cpuStopped);model.dpm++;dpmStops++;}
static unsigned cpuStops;
/* The CPU trial is reverted while the SMU owner is still online and before the DPM governor stops, so
 * that a CPU sequence can never run while the governor is putting the floor back. */
static void CpuStop(BC250_DEVICE*d){(void)d;CHECK(model.smu==0 && model.restores==0 && !cpuStopped);cpuStopped=1;cpuStops++;}
static unsigned metricsStops;
/* KMD 0.7.215: the SMU metrics page is unmapped after DpmStop has joined the governor thread (the one reader of
   the page), before the case fan goes back to the board and while the SMU owner is still online. */
static void SmuMetricsStop(BC250_DEVICE*d){(void)d;CHECK(model.dpm==1 && model.smu==0 && model.restores==0);metricsStops++;}
static unsigned hwmonStops;
/* The governor thread is what samples the board's hardware monitor, so the reader closes after
   DpmStop has joined that thread, and before the SMU owner goes offline. */
static void HwmonStop(BOARD_BLOCK*h){CHECK(h->BoardAllowed && model.dpm==1 && model.smu==0);hwmonStops++;}
/* The case fan goes back to the board after DpmStop (no fan step runs any more) and before the reader it
   reads its inputs from closes, while the SMU owner is still online (fan.c, docs/archive/design/fan.md Part B). */
#define BC250_FAN_REASON_STOP 2u
static unsigned fanStops;
static void FanStop(BC250_DEVICE*d,unsigned r){(void)d;CHECK(r==BC250_FAN_REASON_STOP && model.dpm==1 && model.smu==0 && hwmonStops==fanStops && metricsStops==fanStops+1);fanStops++;}
static unsigned dpaudioStops;
/* DP audio: AUDIO_ENABLED goes to 0 while BAR5 and the display block are still ours, before the SMU owner goes
   offline and before WddmStop/DcnStop restore the surface. */
static void DpAudioStop(BC250_DEVICE*d){(void)d;CHECK(model.dpm==1 && model.smu==0 && model.restores==0);dpaudioStops++;}
static BOOLEAN HdmiLinkStop(BC250_DEVICE*d)
{(void)d;CHECK(model.dpm==1 && model.smu==0 && model.restores==0 && dpaudioStops);model.hdmiStops++;return TRUE;}
static NTSTATUS HdmiLinkRelease(BC250_DEVICE*d)
{(void)d;CHECK(model.hdmiStops==1 && model.restores==1 && model.unmaps==0);return model.hdmiResult;}
static void SmuOwnerStop(BOARD_BLOCK*s){CHECK(s->BoardAllowed && model.dpm==1 && cpuStopped);model.smu++;}
static unsigned interopStops, journalDetaches;
/* KMD181: the interop session marker goes after WddmStop (DDI devices are gone), registry only. */
static void InteropStop(BC250_DEVICE*d){(void)d;CHECK(model.smu==1);interopStops++;}
static void PagingJournalDetachAdapter(const void*d){(void)d;CHECK(model.smu==1);journalDetaches++;}
#define STOP_STUB(n) static void n(BC250_DEVICE*d){(void)d;CHECK(model.smu && model.restores==1);}
STOP_STUB(IhStop)
STOP_STUB(GfxPrepareStop)
STOP_STUB(PspStop)
STOP_STUB(GartPrepareStop)
STOP_STUB(GfxStop)
STOP_STUB(GartStop)
STOP_STUB(VramStop)
STOP_STUB(MmioStop)
static void GfxTraceRlcState(BC250_DEVICE*d,const char*s){(void)d;(void)s;model.rlcTraces++;}
static void DisplayUnmapFramebuffer(BC250_DEVICE*d){CHECK(model.restores==1);d->Framebuffer=NULL;model.unmaps++;}
static unsigned retireSignals;
/* KMD196: a held submission is woken after Stopping is set and before anything it could touch is detached or freed. */
static void GfxRetireSignal(BC250_DEVICE*d)
{ CHECK(d->Wddm && d->Wddm->Stopping && !d->Wddm->VSyncArmed);CHECK(model.joined==0 && model.restores==0 && model.vidmm==0 && model.objects==0);retireSignals++; }
/* ACTUAL_SOURCE */
static char buckets[16];
static unsigned char post[64];  /* the POST framebuffer the release fills with black */
static int postIs(unsigned char v){size_t i;for(i=0;i<sizeof(post);i++)if(post[i]!=v)return 0;return 1;}
static const BC250_DEVICE_PROFILE g_phoenixProfile = {
    BC250_PCI_VENDOR_AMD, 0x15BFu, "Phoenix", "gc_11_0_1",
    BC250_IP_VERSION(11, 0, 1), BC250_IP_VERSION(6, 0, 1), BC250_DCN_NONE,
    1u, 1u, 6u, 12u, 12u, BC250_PLATFORM_GENERIC_AMD, BC250_DISPLAY_NONE,
    BC250_BUDGET_UMA_UNIFIED, BC250_CU_UNLOCK_NONE, 0u, 0x8000ul, 0u, 0u, 0u, BC250_INVENTORY_TABLE, 44u, 1u
};
static void init(BC250_DEVICE*d,BC250_WDDM*w,BC250_WDDM_OBJECT*o)
{
    memset(d,0,sizeof(*d));memset(w,0,sizeof(*w));memset(o,0,sizeof(*o));memset(&model,0,sizeof(model));retireSignals=0;cpuStopped=0;
    memset(freedOrder,0,sizeof(freedOrder));w->ObjectIndex.Buckets=buckets;releases=0;cursorStops=0;memset(post,0xab,sizeof(post));
    memset(&handoffModel,0,sizeof(handoffModel));memset(logLines,0,sizeof(logLines));logCount=keptThrough=healthLocks=0;
    d->Wddm=w;d->Framebuffer=post;d->FramebufferLength=sizeof(post);d->FullWddm=1;d->DcnVsyncArmed=1;w->VSyncArmed=1;d->Started=1;
    d->StartVisibilityPending=1;
    d->Profile=&g_Bc250DeviceProfiles[0];
    (void)Bc250Wddm29IommuInit(&d->Iommu, Bc250DeviceProfileDmaAddressBits(d->Profile));
    (void)Bc250Wddm29SetAdapterStarted(&d->Iommu, 1u);
    d->IommuExclusiveBlocking=0;
    d->DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;d->DcnCaps=&Bc250DcnCaps201;
    d->GpuCounterFreqKhz=99810u;d->ClockTsc.FrequencyHz=99810000ull;d->ClockTsc.UpperByteOffset=0x5A8B4ul;
    d->ClockTsc.LowerByteOffset=0x5A8B8ul;d->ClockTsc.MmioValid=1u;d->VramTopReserved=64ull<<20;
    ownerIdentity=&ownedPdo;d->PhysicalDeviceObject=&ownedPdo;d->Smu.BoardAllowed=d->Hwmon.BoardAllowed=TRUE;
    /* A start that observes the clock passively, and the two tiers it may hold: the unbind clears all three. */
    d->Smu.PassiveClock=1;d->Smu.OcTier=2;d->Smu.WideUv=1;d->OcTier=2;
    d->Post.Width=1920;d->Post.Height=1200;d->Post.Pitch=7680;d->Post.PhysicAddress.QuadPart=0x470000000ll;
    d->RuntimeFramebufferPhysical.QuadPart=0x480000000ll;
    w->Objects.Flink=w->Objects.Blink=&o->Link;o->Link.Flink=o->Link.Blink=&w->Objects;
}
int main(void)
{
    BC250_DEVICE d;BC250_WDDM w;BC250_WDDM_OBJECT o;DXGK_DISPLAY_INFORMATION info;
    init(&d,&w,&o);
    CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d,BC250_CHILD_UID,&info)==STATUS_SUCCESS);
    /* Three pool blocks: the one object, the object index's buckets (KMD 0.7.192) and the adapter state. */
    CHECK(model.smu==1 && model.joined==1 && model.restores==1 && model.objects==3 && model.unmaps==1 && dpmStops==1 && interopStops==1 && cpuStops==1);
    CHECK(hwmonStops==1 && fanStops==1 && dpaudioStops==1 && metricsStops==1 && cursorStops==2);
    /* The board unbind leaves no clock decision of this start behind: the passive latch and the two tiers are 0.
       A stop that keeps the passive latch would let the next start observe a clock it never measured. */
    CHECK(!d.Smu.PassiveClock && !d.Smu.OcTier && !d.Smu.WideUv && !d.OcTier);
    /* The list owns every object, the index only points into it: the objects go first, the index after the last
       of them, the adapter state last of all (WddmStop's drain). */
    CHECK(freedOrder[0]==&o && freedOrder[1]==buckets && freedOrder[2]==&w);
    CHECK(retireSignals==1);
    CHECK(info.Width==1920 && info.Height==1200 && info.Pitch==7680 && info.PhysicAddress.QuadPart==d.Post.PhysicAddress.QuadPart && info.TargetId==BC250_CHILD_UID);
    CHECK(d.PostDisplayStopAttempted && d.PostDisplayStopStatus==STATUS_SUCCESS);
    CHECK(postIs(0) && releases==1 && d.StopDone);  /* WDDM 1.2: black before the visible handover; BD-090 give-back */
    CHECK(d.DisplayBackend == BC250_DISPLAY_BACKEND_NONE && d.DcnCaps == NULL);
    CHECK(d.GpuCounterFreqKhz == 0 && d.ClockTsc.FrequencyHz == 0 && d.ClockTsc.UpperByteOffset == 0 &&
          d.ClockTsc.LowerByteOffset == 0 && d.ClockTsc.MmioValid == 0 && d.VramTopReserved == 0);
    CHECK(d.Iommu.AdapterStarted == 0u && d.Iommu.State == BC250_WDDM29_EXCL_NORMAL && d.IommuExclusiveBlocking == 0 && d.IommuLock == 0);
    /* BD-090, the self-check: the release names what it handed back, and the stop keeps that line too. */
    CHECK(handoffModel.calls==1 && healthLocks==0);
    CHECK(logged("post-display release: target 2424833 started 1 runtime changed 0 valid 0"));
    CHECK(logged("post-display release: link static detached-mode 0 timing 0x0 0 kHz status 00000000"));
    CHECK(logged("stop: display handoff restore 00000000 hdmi 00000000 connector 00000000 result 00000000"));
    CHECK(logged("post-display release: handed back firmware 1920x1200 pitch 7680 address 470000000 target 2424833"));
    CHECK(keptThrough==logCount);
    /* BD-341: a start without a firmware display hands back no display, not a display of 0x0. The teardown is the
       same; only the answer differs, and dxgkrnl then calls StopDevice, which finds the teardown done. */
    init(&d,&w,&o);d.DisplayStart=BC250_DISPLAY_START_NO_POST;memset(&d.Post,0,sizeof(d.Post));memset(&info,0xcc,sizeof(info));
    CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d,BC250_CHILD_UID,&info)==STATUS_NOT_SUPPORTED);
    CHECK(info.Width==0 && info.Height==0 && info.Pitch==0 && info.PhysicAddress.QuadPart==0);
    CHECK(model.restores==1 && model.unmaps==1 && d.StopDone && d.PostDisplayStopStatus==STATUS_SUCCESS);
    CHECK(logged("post-display release: handed back nothing, status C00000BB: the start had no firmware display"));
    /* With a runtime mode on the reserved buffer, that mode is what the next owner gets. */
    init(&d,&w,&o);d.DisplayStart=BC250_DISPLAY_START_NO_POST;memset(&d.Post,0,sizeof(d.Post));handoffModel.action=BC250_LINK_HANDOFF_ENABLED;
    d.RuntimeFramebufferPhysical.QuadPart=0x490000000ll;
    CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d,BC250_CHILD_UID,&info)==STATUS_SUCCESS);
    CHECK(info.Pitch==7680 && info.PhysicAddress.QuadPart==0x490000000ll);
    init(&d,&w,&o);model.result=STATUS_IO_TIMEOUT;memset(&info,0xcc,sizeof(info));
    CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d,BC250_CHILD_UID,&info)==STATUS_IO_TIMEOUT);
    CHECK(info.Width==0 && info.Height==0 && info.Pitch==0 && info.PhysicAddress.QuadPart==0);
    CHECK(model.restores==1 && model.unmaps==1 && d.PostDisplayStopStatus==STATUS_IO_TIMEOUT);
    CHECK(logged("stop: display handoff restore C00000B5 hdmi 00000000 connector 00000000 result C00000B5"));
    CHECK(logged("post-display release: handed back nothing, status C00000B5: the display restore failed, see stop: display handoff"));
    CHECK(keptThrough==logCount);
    /* BD-090: dxgkrnl follows a failed release with StopDevice. The teardown already ran: nothing runs twice. */
    {unsigned cpu=cpuStops,dpm=dpmStops,interop=interopStops,fan=fanStops,audio=dpaudioStops;
     CHECK(Bc250StopDevice(&d)==STATUS_SUCCESS);
     CHECK(model.restores==1 && model.unmaps==1 && model.smu==1 && model.vidmm==1 && releases==1);
     CHECK(cpuStops==cpu && dpmStops==dpm && interopStops==interop && fanStops==fan && dpaudioStops==audio && cursorStops==2);
     CHECK(d.PostDisplayStopStatus==STATUS_IO_TIMEOUT);}
    // Ordinary stop remains successful even when display restoration failed.
    init(&d,&w,&o);model.result=STATUS_IO_TIMEOUT;
    CHECK(Bc250StopDevice(&d)==STATUS_SUCCESS);CHECK(d.PostDisplayStopStatus==STATUS_IO_TIMEOUT);
    CHECK(postIs(0xab) && releases==1 && cursorStops==1);  /* the black fill belongs to the release only */
    /* A start that failed and stops itself (pnp.c's StartDevice error paths) has Started FALSE: it keeps its count. */
    init(&d,&w,&o);d.Started=0;
    CHECK(Bc250StopDevice(&d)==STATUS_SUCCESS && releases==0 && d.StopDone);
    // No WDDM instance: PnP performs the restore itself before MMIO teardown.
    init(&d,&w,&o);d.Wddm=NULL;
    CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d,D3DDDI_ID_UNINITIALIZED,&info)==STATUS_SUCCESS);
    CHECK(model.joined==0 && model.restores==1 && model.vidmm==0 && info.TargetId==BC250_CHILD_UID);
    CHECK(retireSignals==0);   /* no WDDM state, no held submission to wake */
    /* One per stop that tears down (seven here), and the post-display stop goes through the ordinary one. The BD-090
       repeat after a failed release returns before the episode: a stop that does nothing keeps no file. */
    CHECK(stopEpisodes==7);
    /* Stop of a different PDO must not tear down this image's current owner or
     * publish its framebuffer. This also checks the absent-owner/null cases. */
    {unsigned i;for(i=0;i<4;i++){
        init(&d,&w,&o);
        if(i==0)d.PhysicalDeviceObject=&foreignPdo;
        if(i==1)d.PhysicalDeviceObject=NULL;
        if(i==2)ownerIdentity=NULL;
        CHECK(Bc250StopDevice(i==3?NULL:&d)==STATUS_SUCCESS);
        memset(&info,0xcc,sizeof(info));
        CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(i==3?NULL:&d,BC250_CHILD_UID,&info)==STATUS_DEVICE_NOT_READY);
        CHECK(model.smu==0 && model.joined==0 && model.restores==0 && model.unmaps==0 && model.objects==0 && model.hdmiStops==0);
        CHECK(d.Started && !d.StopDone && d.StartVisibilityPending==1 && d.Smu.BoardAllowed && d.Hwmon.BoardAllowed && postIs(0xab));
        CHECK(d.DisplayBackend == BC250_DISPLAY_BACKEND_DCN_2_01 && d.DcnCaps == &Bc250DcnCaps201);
        CHECK(info.Width==0 && info.Height==0 && info.Pitch==0 && info.PhysicAddress.QuadPart==0 && stopEpisodes==7);
        CHECK(handoffModel.calls==0 && logCount==0);   /* not this driver's device: no link touched, no line */
    }}
    // A final failed encoder restore cannot be reported as a successful handoff.
    init(&d,&w,&o);model.hdmiResult=STATUS_DEVICE_DATA_ERROR;memset(&info,0xcc,sizeof(info));
    CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d,BC250_CHILD_UID,&info)==STATUS_DEVICE_DATA_ERROR);
    CHECK(info.Width==0 && info.Height==0 && info.Pitch==0 && info.PhysicAddress.QuadPart==0);
    CHECK(model.unmaps==1 && d.PostDisplayStopStatus==STATUS_DEVICE_DATA_ERROR);
    CHECK(logged("stop: display handoff restore 00000000 hdmi C000009C connector 00000000 result C000009C"));
    // The active handoff surface is distinct from GOP and must be black before
    // release, while its returned geometry survives the CPU mapping teardown.
    {
        unsigned char runtime[48];unsigned i;
        init(&d,&w,&o);memset(runtime,0xcd,sizeof(runtime));
        d.RuntimePost=d.Post;d.RuntimePost.Width=1280;d.RuntimePost.Height=720;
        d.RuntimePost.Pitch=5120;d.RuntimePost.PhysicAddress.QuadPart=0x480000000ll;
        d.RuntimePostValid=TRUE;d.RuntimeFramebuffer=runtime;d.RuntimeFramebufferLength=sizeof(runtime);
        CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d,BC250_CHILD_UID,&info)==STATUS_SUCCESS);
        CHECK(info.Width==1280 && info.Height==720 && info.Pitch==5120 && info.PhysicAddress.QuadPart==0x480000000ll);
        CHECK(d.RuntimeFramebuffer==NULL && d.RuntimePostValid && postIs(0));
        for(i=0;i<sizeof(runtime);++i)CHECK(runtime[i]==0);
        CHECK(logged("post-display release: handed back runtime 1280x720 pitch 5120 address 480000000 target 2424833"));
    }
    /* BD-090 regression (31 line, 6de376e5 and f50880f4): an OS detach (an empty-topology commit) or a physical one
       turned the DP link off before the release, so RuntimeDisplayChanged is 1 and RuntimePostValid 0. The restore
       had nothing to put back, the release failed, and the next start got a POST display of zero size (Code 43).
       The release enables a target again (dispmprt.md, required steps 5 and 6) and hands that mode back. */
    {
        unsigned char runtime[48];unsigned i;
        init(&d,&w,&o);memset(runtime,0xcd,sizeof(runtime));
        d.RuntimeDisplayChanged=1;d.RuntimePostValid=0;d.RuntimeFramebuffer=runtime;d.RuntimeFramebufferLength=sizeof(runtime);
        d.RuntimePost=d.Post;d.RuntimePost.PhysicAddress=d.RuntimeFramebufferPhysical;   /* DcnLinkSurfaceAdopt */
        handoffModel.action=BC250_LINK_HANDOFF_ENABLED;memset(&info,0xcc,sizeof(info));
        CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d,BC250_CHILD_UID,&info)==STATUS_SUCCESS);
        CHECK(info.Width==1920 && info.Height==1200 && info.Pitch==7680);
        CHECK(info.PhysicAddress.QuadPart==0x480000000ll && info.TargetId==BC250_CHILD_UID);
        CHECK(handoffModel.calls==1 && model.restores==1 && model.unmaps==1 && d.StopDone && releases==1);
        for(i=0;i<sizeof(runtime);++i)CHECK(runtime[i]==0);
        CHECK(logged("post-display release: target 2424833 started 1 runtime changed 1 valid 0"));
        CHECK(logged("post-display release: link enabled detached-mode 1 timing 1920x1200 154000 kHz status 00000000"));
        CHECK(logged("post-display release: handed back runtime 1920x1200 pitch 7680 address 480000000 target 2424833"));
        CHECK(keptThrough==logCount);
    }
    /* The same detach with the enable refused: the release fails as before, and its line says why. */
    init(&d,&w,&o);d.RuntimeDisplayChanged=1;d.RuntimePostValid=0;
    handoffModel.action=BC250_LINK_HANDOFF_FAILED;handoffModel.status=STATUS_IO_DEVICE_ERROR;memset(&info,0xcc,sizeof(info));
    CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d,BC250_CHILD_UID,&info)==STATUS_DEVICE_NOT_READY);
    CHECK(info.Width==0 && info.Height==0 && info.Pitch==0 && info.PhysicAddress.QuadPart==0);
    CHECK(model.unmaps==1 && d.StopDone);
    CHECK(logged("post-display release: link enable-failed detached-mode 1 timing 1920x1200 154000 kHz status C0000185"));
    CHECK(logged("stop: display handoff restore C00000A3 hdmi 00000000 connector 00000000 result C00000A3"));
    CHECK(logged("post-display release: handed back nothing, status C00000A3: the target enable failed"));
    /* dispmprt.md, required step 2: no display connected. The stop still completes; the answer is
       STATUS_NOT_SUPPORTED, and dxgkrnl's StopDevice after it finds the teardown done. */
    init(&d,&w,&o);handoffModel.action=BC250_LINK_HANDOFF_NO_SINK;handoffModel.status=STATUS_NOT_SUPPORTED;memset(&info,0xcc,sizeof(info));
    CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d,BC250_CHILD_UID,&info)==STATUS_NOT_SUPPORTED);
    CHECK(info.Width==0 && info.Height==0 && info.Pitch==0 && info.PhysicAddress.QuadPart==0);
    CHECK(model.restores==1 && model.unmaps==1 && d.StopDone && releases==1);
    CHECK(logged("post-display release: link no-sink detached-mode 0 timing 0x0 0 kHz status C00000BB"));
    CHECK(logged("post-display release: handed back nothing, status C00000BB: no display connected"));
    CHECK(Bc250StopDevice(&d)==STATUS_SUCCESS && model.restores==1 && releases==1);
    /* Render-only Phoenix (GC 11.0.1, DisplayBackend == NONE): StopDeviceAndReleasePostDisplayOwnership tears down
       cleanly, returns STATUS_NOT_SUPPORTED with zeroed DisplayInfo, never touches DCN 2.01 cursor/connector/audio/
       HDMI/handoff or Cyan Skillfish RLC trace, and never zeroes an unowned framebuffer. */
    {
        unsigned preAudio = dpaudioStops;
        init(&d,&w,&o);d.Profile=&g_phoenixProfile;d.DisplayBackend=BC250_DISPLAY_BACKEND_NONE;d.DcnCaps=NULL;
        memset(&info,0xcc,sizeof(info));
        CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d,BC250_CHILD_UID,&info)==STATUS_NOT_SUPPORTED);
        CHECK(info.Width==0 && info.Height==0 && info.Pitch==0 && info.PhysicAddress.QuadPart==0);
        CHECK(d.StopDone && model.unmaps==1 && releases==1 && postIs(0xab));
        CHECK(cursorStops==0 && handoffModel.calls==0 && model.connectorStops==0 && dpaudioStops==preAudio &&
              model.hdmiStops==0 && model.rlcTraces==0);
        CHECK(logged("post-display release: skipped (display backend none)"));
        CHECK(Bc250StopDevice(&d)==STATUS_SUCCESS && model.unmaps==1 && releases==1);
    }
    /* Ordinary StopDevice on render-only Phoenix skips all DCN 2.01 and Cyan Skillfish RLC paths,
       while still unwinding any bound DisplayBridgeOps cleanly. */
    {
        unsigned preAudio = dpaudioStops;
        init(&d,&w,&o);d.Profile=&g_phoenixProfile;d.DisplayBackend=BC250_DISPLAY_BACKEND_NONE;d.DcnCaps=NULL;
        d.DisplayBridgeOps=&mockBridgeOps;d.DisplayBridgeContext=&d;
        d.Framebuffer=NULL;d.FramebufferLength=0;
        CHECK(Bc250StopDevice(&d)==STATUS_SUCCESS && d.StopDone && model.unmaps==1 && releases==1);
        CHECK(cursorStops==0 && model.connectorStops==0 && dpaudioStops==preAudio &&
              model.hdmiStops==0 && model.rlcTraces==0 && model.bridgeStops==1 &&
              d.DisplayBridgeOps==NULL && d.DisplayBridgeContext==NULL);
        CHECK(d.Iommu.AdapterStarted == 0u && d.Iommu.State == BC250_WDDM29_EXCL_NORMAL && d.IommuExclusiveBlocking == 0 && d.IommuLock == 0);
    }
    /* Forced StopDevice on a started adapter while IOMMU exclusive access is ACTIVE transitions cleanly to
       NORMAL / stopped while advancing DomainEpoch monotonically (1 -> 2) and preserving BeginCount. */
    {
        unsigned q = 0u;
        init(&d,&w,&o);d.Profile=&g_phoenixProfile;d.DisplayBackend=BC250_DISPLAY_BACKEND_NONE;d.DcnCaps=NULL;
        d.Framebuffer=NULL;d.FramebufferLength=0;
        CHECK(Bc250Wddm29IommuInit(&d.Iommu,44u)==BC250_WDDM29_OK);
        CHECK(Bc250Wddm29SetAdapterStarted(&d.Iommu,1u)==BC250_WDDM29_OK);
        CHECK(Bc250Wddm29BeginExclusiveStart(&d.Iommu,&q)==BC250_WDDM29_OK && q==1u);
        CHECK(Bc250Wddm29BeginExclusiveCommit(&d.Iommu,1)==BC250_WDDM29_OK);
        d.IommuExclusiveBlocking=1;
        CHECK(Bc250StopDevice(&d)==STATUS_SUCCESS && d.StopDone);
        CHECK(d.Iommu.AdapterStarted == 0u && d.Iommu.State == BC250_WDDM29_EXCL_NORMAL &&
              d.Iommu.DmaAddressBits == 44u && d.Iommu.DomainEpoch == 2ULL && d.Iommu.BeginCount == 1ULL &&
              d.IommuExclusiveBlocking == 0 && d.IommuLock == 0);
        CHECK(logged("stop: IOMMU exclusive state 2 (started 1) handled on stop (rc -4)"));
    }
    /* StopDevice during a pre-start ACTIVE exclusive window (AdapterStarted == 0) must PRESERVE the
       OS-held exclusive window (State == ACTIVE, DomainEpoch, BeginCount, IommuExclusiveBlocking == 1). */
    {
        unsigned q = 0u;
        init(&d,&w,&o);d.Profile=&g_phoenixProfile;d.DisplayBackend=BC250_DISPLAY_BACKEND_NONE;d.DcnCaps=NULL;
        d.Framebuffer=NULL;d.FramebufferLength=0;
        CHECK(Bc250Wddm29IommuInit(&d.Iommu,44u)==BC250_WDDM29_OK);
        CHECK(Bc250Wddm29BeginExclusiveStart(&d.Iommu,&q)==BC250_WDDM29_OK && q==0u);
        d.IommuExclusiveBlocking=1;
        CHECK(Bc250StopDevice(&d)==STATUS_SUCCESS && d.StopDone);
        CHECK(d.Iommu.AdapterStarted == 0u && d.Iommu.State == BC250_WDDM29_EXCL_ACTIVE &&
              d.Iommu.DomainEpoch == 1ULL && d.Iommu.BeginCount == 1ULL &&
              d.IommuExclusiveBlocking == 1 && d.IommuLock == 0);
        CHECK(logged("stop: IOMMU exclusive state 2 (started 0) handled on stop (rc -4)"));
    }
    /* Verified target-1 POST handover (0x250002), inherited restore format check, and post-stop fence. */
    {
        BC250_POST_TARGET rec, fw;
        init(&d,&w,&o);
        memset(&rec,0,sizeof(rec));
        rec.Flags=BC250_POST_TARGET_FLAG_CPU_VERIFIED;
        rec.TargetId=0x250002ul;
        rec.SourceId=1ul;
        rec.OtgIndex=1ul;
        rec.Width=d.Post.Width;
        rec.Height=d.Post.Height;
        rec.Pitch=d.Post.Pitch;
        rec.PhysicalAddress=(ULONGLONG)d.Post.PhysicAddress.QuadPart;
        rec.CpuLength=(ULONGLONG)d.Post.Pitch*(ULONGLONG)d.Post.Height;
        CHECK(Bc250PostTargetRecord(&d.DisplayLifecycle.PostTarget,&rec)==1);
        CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d,0x250002u,&info)==STATUS_SUCCESS);
        CHECK(info.TargetId==0x250002u && d.StopDone &&
              (d.DisplayLifecycle.AccessLostFence & BC250_DISPLAY_FENCE_STOPPED)!=0ul);
        /* UNINITIALIZED resolves to verified target 1 (0x250002). */
        init(&d,&w,&o);
        CHECK(Bc250PostTargetRecord(&d.DisplayLifecycle.PostTarget,&rec)==1);
        CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d,D3DDDI_ID_UNINITIALIZED,&info)==STATUS_SUCCESS);
        CHECK(info.TargetId==0x250002u && d.StopDone &&
              (d.DisplayLifecycle.AccessLostFence & BC250_DISPLAY_FENCE_STOPPED)!=0ul);
        /* Requesting target 0 when target 1 owns POST fails cleanly with zeroed info while completing stop. */
        init(&d,&w,&o);
        CHECK(Bc250PostTargetRecord(&d.DisplayLifecycle.PostTarget,&rec)==1);
        memset(&info,0xcc,sizeof(info));
        CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d,BC250_CHILD_UID,&info)==STATUS_NOT_SUPPORTED);
        CHECK(info.Width==0 && info.Height==0 && info.Pitch==0 && info.TargetId==0 && info.PhysicAddress.QuadPart==0);
        CHECK(d.StopDone && (d.DisplayLifecycle.AccessLostFence & BC250_DISPLAY_FENCE_STOPPED)!=0ul);
        CHECK(logged("post-display release: handed back nothing, status C00000BB: the requested target does not own POST"));
        /* GOP X8R8G8B8 -> runtime A8R8G8B8 -> restore inherited (invalidate runtime + re-record GOP) -> handover succeeds with X8R8G8B8. */
        init(&d,&w,&o);
        d.Post.ColorFormat=22u; /* X8R8G8B8 */
        memset(&rec,0,sizeof(rec));
        rec.Flags=BC250_POST_TARGET_FLAG_RUNTIME;
        rec.TargetId=BC250_CHILD_UID;
        rec.Width=1280ul;rec.Height=720ul;rec.Pitch=5120ul;rec.ColorFormat=21u; /* A8R8G8B8 */
        rec.PhysicalAddress=(ULONGLONG)d.RuntimeFramebufferPhysical.QuadPart;
        CHECK(Bc250PostTargetRecord(&d.DisplayLifecycle.PostTarget,&rec)==1);
        Bc250PostTargetInvalidateRuntime(&d.DisplayLifecycle.PostTarget,0);
        memset(&fw,0,sizeof(fw));
        fw.Flags=BC250_POST_TARGET_FLAG_CPU_VERIFIED;
        fw.TargetId=BC250_CHILD_UID;
        fw.Width=d.Post.Width;fw.Height=d.Post.Height;fw.Pitch=d.Post.Pitch;fw.ColorFormat=22u;
        fw.PhysicalAddress=(ULONGLONG)d.Post.PhysicAddress.QuadPart;
        fw.CpuLength=(ULONGLONG)d.Post.Pitch*(ULONGLONG)d.Post.Height;
        CHECK(Bc250PostTargetRecord(&d.DisplayLifecycle.PostTarget,&fw)==1);
        CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d,BC250_CHILD_UID,&info)==STATUS_SUCCESS);
        CHECK(info.ColorFormat==22u && info.TargetId==BC250_CHILD_UID && d.StopDone);
    }
    /* End-to-end previous-owner firmware TargetId mapping through real DisplayLifecycleStartReset ->
       DisplayMapFramebuffer -> Bc250SystemDisplayEnable -> Bc250StopDeviceAndReleasePostDisplayOwnership.
       Single-child DCN 2.01 maps any foreign TargetId automatically; multi-child DCN 3.1.4 refuses to
       guess a target until hardware admission identifies OTG0 or the backend falls back to GOP. */
    {
        static const ULONG foreignTargets[] = {
            0u, 1u, 0x250000u, 0x250001u, 0x250002u, 0x250005u, 0x450000u, D3DDDI_ID_UNINITIALIZED
        };
        unsigned t, gopOnly;
        for (t = 0u; t < sizeof(foreignTargets) / sizeof(foreignTargets[0]); t++) {
            UINT sysW = 0u, sysH = 0u;
            D3DDDIFORMAT sysFmt = D3DDDIFMT_UNKNOWN;
            DXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS sysFlags = {0};

            init(&d, &w, &o);
            d.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_2_01;
            d.DcnCaps = &Bc250DcnCaps201;
            d.VidPnFlipEnabled = FALSE;
            DisplayLifecycleStartReset(&d);
            d.Post.Width = 4u;
            d.Post.Height = 4u;
            d.Post.Pitch = 16u;
            d.Post.ColorFormat = D3DDDIFMT_X8R8G8B8;
            d.Post.PhysicAddress.QuadPart = 0x470000000ll;
            d.Post.TargetId = foreignTargets[t];
            CHECK(DisplayMapFramebuffer(&d) == STATUS_SUCCESS);
            CHECK(d.DisplayLifecycle.PostTarget.TargetId == BC250_CHILD_UID);
            CHECK(Bc250SystemDisplayEnable(&d, BC250_CHILD_UID, &sysFlags, &sysW, &sysH, &sysFmt) == STATUS_SUCCESS);
            CHECK(sysW == 4u && sysH == 4u && sysFmt == D3DDDIFMT_X8R8G8B8 && d.SystemDisplayReady);
            CHECK(Bc250SystemDisplayEnable(&d, D3DDDI_ID_UNINITIALIZED, &sysFlags, &sysW, &sysH, &sysFmt) == STATUS_SUCCESS);
            CHECK(Bc250SystemDisplayEnable(&d, 0x250002u, &sysFlags, &sysW, &sysH, &sysFmt) == STATUS_NOT_SUPPORTED);
            memset(&info, 0xcc, sizeof(info));
            CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d, BC250_CHILD_UID, &info) == STATUS_SUCCESS);
            CHECK(info.TargetId == BC250_CHILD_UID && info.Width == 4u && info.Height == 4u && info.ColorFormat == D3DDDIFMT_X8R8G8B8);

            /* Second start cycle taking over from another driver with a different foreign TargetId, releasing via UNINITIALIZED. */
            init(&d, &w, &o);
            d.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_2_01;
            d.DcnCaps = &Bc250DcnCaps201;
            d.VidPnFlipEnabled = FALSE;
            DisplayLifecycleStartReset(&d);
            d.Post.Width = 4u;
            d.Post.Height = 4u;
            d.Post.Pitch = 16u;
            d.Post.ColorFormat = D3DDDIFMT_X8R8G8B8;
            d.Post.PhysicAddress.QuadPart = 0x470000000ll;
            d.Post.TargetId = foreignTargets[(t + 3u) % (sizeof(foreignTargets) / sizeof(foreignTargets[0]))];
            CHECK(DisplayMapFramebuffer(&d) == STATUS_SUCCESS);
            CHECK(d.DisplayLifecycle.PostTarget.TargetId == BC250_CHILD_UID);
            CHECK(Bc250SystemDisplayEnable(&d, BC250_CHILD_UID, &sysFlags, &sysW, &sysH, &sysFmt) == STATUS_SUCCESS);
            memset(&info, 0xcc, sizeof(info));
            CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d, D3DDDI_ID_UNINITIALIZED, &info) == STATUS_SUCCESS);
            CHECK(info.TargetId == BC250_CHILD_UID && info.Width == 4u && info.Height == 4u);

            /* Start with multiple children. Either admit hardware or keep only the inherited GOP. */
            for (gopOnly = 0u; gopOnly <= 1u; ++gopOnly) {
                init(&d, &w, &o);
                d.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
                d.DcnCaps = NULL;
                d.VidPnFlipEnabled = FALSE;
                DisplayLifecycleStartReset(&d);
                d.Post.Width = 4u;
                d.Post.Height = 4u;
                d.Post.Pitch = 16u;
                d.Post.ColorFormat = D3DDDIFMT_X8R8G8B8;
                d.Post.PhysicAddress.QuadPart = 0x470000000ll;
                d.Post.TargetId = foreignTargets[t];
                CHECK(DisplayMapFramebuffer(&d) == STATUS_SUCCESS);
                CHECK(d.DisplayLifecycle.PostTarget.TargetId == 0u);
                if (gopOnly) {
                    d.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4_GOP;
                    CHECK(DisplayRecordFirmwarePost(&d));
                    CHECK(d.DisplayLifecycle.PostTarget.TargetId == BC250_CHILD_UID);
                    CHECK(Bc250SystemDisplayEnable(&d, BC250_CHILD_UID + 1u, &sysFlags, &sysW, &sysH, &sysFmt) == STATUS_NOT_SUPPORTED);
                } else {
                    BC250_POST_TARGET hwRec;
                    memset(&hwRec, 0, sizeof(hwRec));
                    hwRec.Flags = BC250_POST_TARGET_FLAG_CPU_VERIFIED;
                    hwRec.TargetId = BC250_CHILD_UID;
                    hwRec.Width = d.Post.Width;
                    hwRec.Height = d.Post.Height;
                    hwRec.Pitch = d.Post.Pitch;
                    hwRec.ColorFormat = (unsigned long)d.Post.ColorFormat;
                    hwRec.PhysicalAddress = (ULONGLONG)d.Post.PhysicAddress.QuadPart;
                    hwRec.CpuLength = (ULONGLONG)d.Post.Pitch * (ULONGLONG)d.Post.Height;
                    CHECK(Bc250PostTargetRecord(&d.DisplayLifecycle.PostTarget, &hwRec) == 1);
                }
                CHECK(Bc250SystemDisplayEnable(&d, BC250_CHILD_UID, &sysFlags, &sysW, &sysH, &sysFmt) == STATUS_SUCCESS);
                CHECK(sysW == 4u && sysH == 4u && sysFmt == D3DDDIFMT_X8R8G8B8 && d.SystemDisplayReady);
                memset(&info, 0xcc, sizeof(info));
                CHECK(Bc250StopDeviceAndReleasePostDisplayOwnership(&d, D3DDDI_ID_UNINITIALIZED, &info) == STATUS_SUCCESS);
                CHECK(info.TargetId == BC250_CHILD_UID && info.Width == 4u && info.Height == 4u);
            }
        }
    }
    printf("post display stop: %u checks, %u failures\n",checks,failures);return failures?1:0;
}
