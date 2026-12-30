/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host controls for actual inherited timing decoder and FillSignalInfo.
// Totals 2080x1235 are M86; the clock/blank fixtures are synthetic reference inputs,
// not an assertion that DPREFCLK/DTO have already been measured on the lab.
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdarg.h>
#include <wchar.h>
typedef unsigned long ULONG;
typedef unsigned int UINT;
typedef unsigned long long ULONGLONG;
typedef size_t SIZE_T;
typedef long NTSTATUS;
typedef void* HANDLE;
typedef unsigned char BOOLEAN;
typedef struct {long long QuadPart;} LARGE_INTEGER;
#define FALSE 0
#define TRUE 1
#define STATUS_INVALID_PARAMETER (-7L)
#define D3DDDI_ROTATION_IDENTITY 1u
#define BC250_WDDM_MAGIC_ALLOCATION 1u
#define BC250_CHILD_UID 0x250001ul
#define BC250_DISPLAY_START_NO_POST 1u
#define WddmDdiDescribeAllocation 1u
static unsigned guardLines;
static char lastGuard[512];
// BD-169: more lines follow the gate line, so keep that one too: it is the line a field support file is read
// against, and its gate number, name and word are asserted here.
static char inheritedLine[512];
static void GuardLog(const char* fmt,...)
{va_list args;va_start(args,fmt);vsnprintf(lastGuard,sizeof(lastGuard),fmt,args);va_end(args);guardLines++;
 if(!strncmp(lastGuard,"inherited gate: ",16))memcpy(inheritedLine,lastGuard,sizeof(inheritedLine));}
#define STATUS_SUCCESS 0L
#define STATUS_NOT_SUPPORTED (-1L)
#define STATUS_DEVICE_DATA_ERROR (-2L)
#define STATUS_INVALID_DEVICE_STATE (-3L)
#define STATUS_DEVICE_NOT_READY (-4L)
#define STATUS_DEVICE_BUSY (-5L)
#define STATUS_GRAPHICS_PATH_NOT_IN_TOPOLOGY ((NTSTATUS)0xC01E0327L)
#define STATUS_GRAPHICS_PATH_CONTENT_GEOMETRY_TRANSFORMATION_NOT_SUPPORTED ((NTSTATUS)0xC01E0346L)
#define STATUS_ACCESS_DENIED (-6L)
#define NT_SUCCESS(s) ((s)>=0)
#define MAXULONG 0xFFFFFFFFul
#define MAXULONGLONG 0xFFFFFFFFFFFFFFFFull
#define PASSIVE_LEVEL 0
#define RTL_NUMBER_OF(a) (sizeof(a)/sizeof((a)[0]))
#define RtlZeroMemory(p,n) memset(p,0,n)
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define D3DKMDT_FREQUENCY_NOTSPECIFIED 0xFFFFFFFEu
#define D3DKMDT_VSS_OTHER 255u
#define D3DDDI_VSSLO_PROGRESSIVE 1u
typedef struct {UINT cx,cy;} REGION;
typedef struct {UINT Numerator,Denominator;} RATIONAL;
typedef struct {UINT VideoStandard;REGION TotalSize,ActiveSize;RATIONAL VSyncFreq,HSyncFreq;SIZE_T PixelRate;UINT ScanLineOrdering;} D3DKMDT_VIDEO_SIGNAL_INFO;
struct TEST_VIDPN_INTERFACE;
#include "dcn_scale.h"
#include "display_rotation.h"
#include "flip_state.h"
#include "log_rate.h"
#include "edid.h"
#include "../shim/bc250_ddc.h"
/* The commit path extracted below decodes the wire format of the path against
   the HDR10 admission of the display IP row. Both headers are the production
   ones and have no includes of their own, so the harness judges the real
   decision instead of a stand-in of it. */
#include "../dcn_caps.h"
#include "../display_backend.h"
#include "../wire_format.h"
typedef struct {BC250_INHERITED_PIPE InheritedPipe;NTSTATUS InheritedPipeStatus;
    ULONG InheritedSupport;BOOLEAN InheritedFixed;ULONG InheritedGate,InheritedGateWord;
    volatile long InheritedSupportCalls,InheritedCofuncCalls,InheritedCommitCalls;
    ULONG Requested;BOOLEAN EdidValid,DpcdValid;BC250_DUAL_MODE_ADAPTER Adapter;
    ULONG Level,Refusals,Commits,Changes,Busy,Scaling;
    NTSTATUS LastStatus;BOOLEAN Suspended,PipeChanged;int Lock;
    long SourceWidth,SourceHeight;BC250_MODE_LIST Modes;
    BC250_SCALER_PLAN Plan;BC250_SCALER_RESULT LastResult;} BC250_MODESET;
typedef struct {void* Mmio;int FullWddm,ComposedSourceModes,DcnWriteEnabled,VidPnFlipEnabled;struct {ULONG Width,Height,Pitch;} Post;
    /* PCI configuration dword 0, read once at start (pnp.c). The commit path
       looks up the display IP row with it, and 0 matches no row, so 0 is a
       device whose wire stays 8 bpc SDR. */
    ULONG PciId;
    const BC250_DCN_CAPS* DcnCaps;
    BC250_DISPLAY_BACKEND DisplayBackend;
    D3DKMDT_VIDEO_SIGNAL_INFO InheritedSignal;BOOLEAN InheritedSignalValid,InheritedTmds;BC250_MODESET Modeset;
    ULONG DisplayStart;
    BOOLEAN ModeActive,CommitSeen,SourceVisible; ULONG CommittedSourceWidth,CommittedSourceHeight,CommittedSourceFormat;
    volatile long CommitBlankPending;
    ULONG Rotation;                     /* BD-247: the committed path rotation value */
    BOOLEAN DcnPlaneFormats;            /* BD-407: the start decoded the firmware's plane format (plane_format.h) */
    volatile long CommitPowerOnly;      /* BD-195: power transitions answered without programming */
    struct {ULONG StartAccepted,StartPreserved;} Connector;
    struct {NTSTATUS (*DxgkCbQueryVidPnInterface)(void*,unsigned,const struct TEST_VIDPN_INTERFACE**);
        void *DxgkCbSynchronizeExecution,*DxgkCbQueueDpc,*DxgkCbIndicateChildStatus;} Dxgk;
} BC250_DEVICE;

// This gate retains the inherited route. Dynamic selection has its own actual
// helper gate; these transport seams must never be reached here.
static volatile int unexpectedConnector = 1;
static void UnexpectedConnector(void){if(unexpectedConnector) abort();}
static BOOLEAN testConnectorEnabled;
static D3DKMDT_VIDEO_SIGNAL_INFO testConnectorSignal;
static NTSTATUS testConnectorStatus;
static BOOLEAN ConnectorIsEnabled(const BC250_DEVICE* d){(void)d;return testConnectorEnabled;}
static NTSTATUS ConnectorLinkCurrentSignal(BC250_DEVICE* d,D3DKMDT_VIDEO_SIGNAL_INFO* s)
{(void)d;if(!testConnectorEnabled)UnexpectedConnector();*s=testConnectorSignal;return testConnectorStatus;}
/* BD-195: the link state that a path power transition asks about, and the connector commit it may then make. */
static BOOLEAN testLinkActive,testSinkConnected;
static unsigned testPowerQueries,testConnectorCommits;
/* The path flags of the last connector commit, the wire flags of the decode among them. */
static ULONG testConnectorCommitFlags;
static NTSTATUS testConnectorCommitStatus;
static NTSTATUS DcnSetVisibility(BC250_DEVICE* d,BOOLEAN visible){(void)d;(void)visible;return STATUS_SUCCESS;}
/* The seams below the commit entry of the DDI (Bc250CommitVidPn): the start-health section and the audio endpoint.
 * Each stub keeps its arguments, the depth of the section at the call and the order of the calls. */
static int healthDepth,healthDisplayDepth,audioDepth,powerQueryDepth,connectorCommitDepth;
static unsigned healthEnters,healthLeaves,healthDisplays,audioCalls,commitSequence,healthDisplayAt,healthLeaveAt,audioAt;
static BOOLEAN healthVisible,healthOpen,audioOn;
static void StartHealthEnter(BC250_DEVICE* d){(void)d;healthEnters++;healthDepth++;}
static void StartHealthLeave(BC250_DEVICE* d){(void)d;healthLeaves++;healthDepth--;healthLeaveAt=++commitSequence;}
static void StartHealthDisplayLocked(BC250_DEVICE* d,BOOLEAN visible,BOOLEAN open)
{(void)d;healthDisplays++;healthVisible=visible;healthOpen=open;healthDisplayDepth=healthDepth;healthDisplayAt=++commitSequence;}
static void DpAudioPathPower(BC250_DEVICE* d,BOOLEAN on)
{(void)d;audioCalls++;audioOn=on;audioDepth=healthDepth;audioAt=++commitSequence;}
static BOOLEAN ConnectorLinkNeedsPowerOn(BC250_DEVICE* d,BOOLEAN* active,BOOLEAN* connected)
{(void)d;if(!testConnectorEnabled)UnexpectedConnector();testPowerQueries++;powerQueryDepth=healthDepth;*active=testLinkActive;
 *connected=testSinkConnected;return testSinkConnected && !testLinkActive;}
typedef UINT D3DDDIFORMAT;
typedef UINT D3DDDI_ROTATION;
/* UmdAlloc, ScanoutRequested, UmdBytes, CrossAdapter and GdiType are the fields that the cross-adapter route of wddm.c reads. */
typedef struct {struct {UINT Width,Height,Format;ULONGLONG Size;} Allocation;BOOLEAN UmdAlloc,ScanoutRequested;ULONGLONG UmdBytes;BOOLEAN CrossAdapter;ULONG GdiType;} BC250_WDDM_OBJECT;
static __inline int WddmGdiCrossAdapterType(unsigned long Type){return Type==7ul || Type==8ul;}
typedef struct {HANDLE hAllocation;UINT Width,Height;D3DDDIFORMAT Format;
    struct {UINT NumSamples,NumQualityLevels;} MultisampleMethod;RATIONAL RefreshRate;
    UINT PrivateDriverFormatAttribute,Rotation;} DXGKARG_DESCRIBEALLOCATION;
static BC250_WDDM_OBJECT* WddmObject(HANDLE h,UINT magic){(void)magic;return (BC250_WDDM_OBJECT*)h;}
/* The describe counters of BC250_WDDM (wddm.c), one adapter. */
#define D3DDDIFMT_UNKNOWN 0u
#define BC250_WDDM_LOG_CALLS 8
typedef struct {volatile long DescribeSurface,DescribeBuffer,DescribeRefused;} TEST_WDDM;
static TEST_WDDM testWddm;
static TEST_WDDM* WddmOf(HANDLE h){(void)h;return &testWddm;}
static int WddmFirstCalls(void* w,UINT call){(void)w;(void)call;return 0;}
static int irql;
static int KeGetCurrentIrql(void){return irql;}
static NTSTATUS MmioDcnRead(const BC250_DEVICE*,ULONG,ULONG*);
static NTSTATUS MmioRead(const BC250_DEVICE*,ULONG,ULONG*);
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER*);
static void KeStallExecutionProcessor(ULONG);
#include "../display_timing.h"
// BD-122 (#38): the real refusal logger under its own name; the decoder under test calls the counting stub, so the
// read counts of the decoder checks below stay the decoder's own.
static wchar_t detail[400];
static void GuardStartDetail(BC250_DEVICE* d, const wchar_t* format,...){va_list a;(void)d;va_start(a,format);vswprintf(detail,400,format,a);va_end(a);}
#define DisplayLogRefusedTiming RealDisplayLogRefusedTiming
#include "display_timing_refused.h"
#undef DisplayLogRefusedTiming
static unsigned refusedLogs;static NTSTATUS lastRefusal;
static void DisplayLogRefusedTiming(BC250_DEVICE* d,NTSTATUS s){(void)d;refusedLogs++;lastRefusal=s;}
NTSTATUS DisplayValidateInheritedSignal(BC250_DEVICE*);
/* dcn_cursor.c: a change of rotation places the hardware pointer again (dcn_cursor_test.c tests the turn). */
static unsigned cursorRefreshes;static ULONG cursorRefreshRotation;
static void DcnCursorRefresh(BC250_DEVICE* d){cursorRefreshes++;cursorRefreshRotation=d->Rotation;}
#include "../display_path.h"
#include "inherited_timing_fixture.h"
#include "inherited_commit_fixture.h"
#include "display_modes.h"          /* BD-407: DisplaySourcePlanned of display.c reads the plan classes */
#include "inherited_actual.inc"
#include "display_timing_actual.inc"
#include "../cross_adapter.h"
#include "describe_timing_actual.inc"
#include "inherited_vidpn_fixture.h"
#include "inherited_vidpn_actual.inc"
static BOOLEAN DisplayInheritedModeMatches(const BC250_DEVICE* Device,
    const D3DKMDT_VIDPN_SOURCE_MODE* Mode, const D3DKMDT_VIDPN_PRESENT_PATH* Path,
    const D3DKMDT_VIDEO_SIGNAL_INFO* Target)
{
    return DisplayInheritedModeRefusal(Device, Mode, Path, Target) == NULL;
}
#include "inherited_negotiation_fixture.h"
static NTSTATUS ConnectorMonitorStatus(BC250_DEVICE* d,ULONG* generation)
{(void)d;if(generation)*generation=1;return testSinkConnected?STATUS_SUCCESS:STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;}
#include "inherited_negotiation_actual.inc"
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
// Enable the refresh step of the inherited commit only. Inject its result below the path owner.
#define AMDGPU_WDDM_PHOENIX_KMD 1
static unsigned refreshCalls;
static NTSTATUS refreshStatus;
static BOOLEAN PhoenixDcn314IsActive(const BC250_DEVICE* d)
{return d->DisplayBackend==BC250_DISPLAY_BACKEND_DCN_3_1_4;}
static ULONG PhoenixDcn314RefreshModeCount(const BC250_DEVICE* d)
{return PhoenixDcn314IsActive(d)?2u:0u;}
static NTSTATUS PhoenixDcn314CommitRefreshMode(BC250_DEVICE* d,const D3DKMDT_VIDEO_SIGNAL_INFO* signal)
{(void)d;(void)signal;refreshCalls++;return refreshStatus;}
#endif
#include "display_inherited_vidpn.h"
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
#undef AMDGPU_WDDM_PHOENIX_KMD
#endif
#include "inherited_ddi_actual.inc"
#include "inherited_vidpn_commit_actual.inc"
static NTSTATUS TestFillSignalInfo(BC250_DEVICE* d,D3DKMDT_VIDEO_SIGNAL_INFO* s)
{
    NTSTATUS result=DisplayPrepareInheritedTiming(d);
    if(!NT_SUCCESS(result)){memset(s,0,sizeof(*s));s->PixelRate=D3DKMDT_FREQUENCY_NOTSPECIFIED;return result;}
    return FillSignalInfo(d,s);
}
static ULONG values[TimingCount];
static unsigned checks,failures,reads,tear,readFailure;static ULONG otg1Value;
static ULONG routes[TmdsRouteCount],frameBase;
static ULONGLONG qpc,period=200000;
static int stopped,unstable,routeTear,modeTear,skipEdge,frozenQpc;
static ULONGLONG stallExtra;   /* QPC ticks a poll takes beyond its 10 us stall */
static unsigned polls;
#define CHECK(x) do{checks++;if(!(x)){failures++;printf("FAIL %u: %s\n",__LINE__,#x);}}while(0)
static NTSTATUS ReadValue(ULONG offset,ULONG* value)
{
    static const ULONG offsets[]={BC250_REG_DMU_OTG0_OTG_CONTROL,BC250_REG_DMU_OTG0_OTG_H_TOTAL,
        BC250_REG_DMU_OTG0_OTG_V_TOTAL,BC250_REG_DMU_OTG0_OTG_H_BLANK_START_END,
        BC250_REG_DMU_OTG0_OTG_V_BLANK_START_END,BC250_REG_DMU_OTG0_PIXEL_RATE_CNTL,
        BC250_REG_DMU_DP_DTO0_PHASE,BC250_REG_DMU_DP_DTO0_MODULO,
        BC250_REG_DMU_OTG0_OTG_INTERLACE_CONTROL,BC250_REG_DMU_OTG0_OTG_V_TOTAL_CONTROL,
        BC250_REG_CLK_CLK4_0_CLK4_CLK2_CURRENT_CNT};
    unsigned i;reads++;
    if(readFailure && reads==readFailure)return STATUS_ACCESS_DENIED;
    if(offset==BC250_REG_DMU_OTG0_OTG_STATUS_FRAME_COUNT) {
        ULONGLONG frame=qpc/period;
        if(unstable && frame>=5)frame=5+(qpc-5*period)/(period+period/5);
        if(skipEdge && frame>=4)frame++;
        *value=(frameBase+(stopped?0:(ULONG)frame))&OTG0_OTG_STATUS_FRAME_COUNT__OTG_FRAME_COUNT_MASK;
        return STATUS_SUCCESS;
    }
    {
        static const ULONG routeOffsets[]={BC250_REG_DMU_DIG0_DIG_FE_CNTL,BC250_REG_DMU_DIG1_DIG_FE_CNTL,
            BC250_REG_DMU_DIG0_DIG_BE_CNTL,BC250_REG_DMU_DIG1_DIG_BE_CNTL,
            BC250_REG_DMU_DIG0_DIG_BE_EN_CNTL,BC250_REG_DMU_DIG1_DIG_BE_EN_CNTL};
        for(i=0;i<TmdsRouteCount;i++)if(offset==routeOffsets[i]) {
            *value=routes[i];if(routeTear && qpc>period*8 && i==TmdsFe0)*value=1;
            return STATUS_SUCCESS;
        }
    }
    if(offset==BC250_REG_DMU_OTG1_OTG_CONTROL){*value=otg1Value;return STATUS_SUCCESS;}
    for(i=0;i<RTL_NUMBER_OF(offsets);i++)if(offsets[i]==offset){*value=values[i];
        if(tear && reads>TimingCount && i==TimingPhase)(*value)++;
        if(modeTear && qpc>period*8 && i==TimingHTotal)(*value)++;
        return STATUS_SUCCESS;}
    CHECK(0);return STATUS_ACCESS_DENIED;
}
static NTSTATUS MmioDcnRead(const BC250_DEVICE* d,ULONG offset,ULONG* value)
{(void)d;CHECK(offset!=BC250_REG_CLK_CLK4_0_CLK4_CLK2_CURRENT_CNT);return ReadValue(offset,value);}
static NTSTATUS MmioRead(const BC250_DEVICE* d,ULONG offset,ULONG* value)
{(void)d;CHECK(offset==BC250_REG_CLK_CLK4_0_CLK4_CLK2_CURRENT_CNT);return ReadValue(offset,value);}
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER* frequency)
{LARGE_INTEGER result;if(frequency)frequency->QuadPart=12000000;result.QuadPart=(long long)qpc;return result;}
static void KeStallExecutionProcessor(ULONG us)
{polls++;if(!frozenQpc)qpc+=(ULONGLONG)us*12+stallExtra;}
static void Mode(BC250_DEVICE* d,ULONG w,ULONG h,ULONG ht,ULONG vt,ULONG pixel)
{
    memset(values,0,sizeof(values));reads=tear=readFailure=0;
    qpc=0;polls=0;period=200000;frameBase=0;
    stopped=unstable=routeTear=modeTear=skipEdge=frozenQpc=0;stallExtra=0;
    memset(routes,0,sizeof(routes));d->InheritedTmds=FALSE;
    /* pnp.c pairs the backend with the display IP row of the identity, so DCN 2.01 never runs with a NULL row. */
    d->Mmio=d;d->FullWddm=1;d->DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;d->DcnCaps=&Bc250DcnCaps201;
    d->Post.Width=w;d->Post.Height=h;
    d->Post.Pitch=w*4;PipeFixture(w,h,w,h);
    values[TimingControl]=OTG0_OTG_CONTROL__OTG_MASTER_EN_MASK;
    values[TimingPixelControl]=OTG0_PIXEL_RATE_CNTL__DP_DTO0_ENABLE_MASK;
    values[TimingHTotal]=ht-1;values[TimingVTotal]=vt-1;
    values[TimingHBlank]=((ht-w-1)<<OTG0_OTG_H_BLANK_START_END__OTG_H_BLANK_END__SHIFT)|(ht-1);
    values[TimingVBlank]=((vt-h-1)<<OTG0_OTG_V_BLANK_START_END__OTG_V_BLANK_END__SHIFT)|(vt-1);
    values[TimingPhase]=pixel;values[TimingModulo]=600000000u;values[TimingReference]=6000;
}
static void Adapter(BC250_DEVICE* d)
{
    Mode(d,1920,1080,2080,1119,0);d->Post.Pitch=7680;
    // Exact tuple saved in issue #38's unit-A adapter start record.
    values[TimingControl]=0x80011311;values[TimingHBlank]=0x007007F0;values[TimingVBlank]=0x0024045C;
    values[TimingPixelControl]=0;
    routes[TmdsFe1]=1; // inactive encoder keeps an OTG1 selection
    routes[TmdsBe0]=(1ul<<DIG0_DIG_BE_CNTL__DIG_FE_SOURCE_SELECT__SHIFT)|(3ul<<DIG0_DIG_BE_CNTL__DIG_MODE__SHIFT);
    routes[TmdsEnable0]=DIG0_DIG_BE_EN_CNTL__DIG_ENABLE_MASK;
}
static unsigned long PipeSupport(const BC250_INHERITED_PIPE* p,unsigned long w,unsigned long h,unsigned long pitch,
    unsigned long tw,unsigned long th)
{
    BC250_INHERITED_PIPE_REASON reason;
    return Bc250InheritedPipeSupportEx(p,w,h,pitch,tw,th,&reason);
}
#include "inherited_pipe_cases.h"
#include "inherited_vidpn_cases.h"
#include "inherited_field38_cases.h"
#include "inherited_start_cases.h"
#include "inherited_negotiation_cases.h"
#include "inherited_bd169_cases.h"
#include "display_commit_cases.h"
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
static void InheritedRefreshResultCases(void)
{
    BC250_DEVICE d;
    BC250_PATH_INPUT input={0};
    BC250_PATH_RESULT r;
    DXGKARG_ENUMVIDPNCOFUNCMODALITY cofunc={&d,D3DKMDT_EPT_NOPIVOT,{0,BC250_CHILD_UID}};
    NegotiationReset(&d,1024,768,4096);
    CHECK(Bc250EnumVidPnCofuncModality(&d,&cofunc)==STATUS_SUCCESS && sourceCount && targetCount);
    commitSource=offeredSources[0];commitTarget=offeredTarget.VideoSignalInfo;
    sourceIsPinned=targetIsPinned=TRUE;
    commitPath.ContentTransformation.Scaling=D3DKMDT_VPPS_CUSTOM;
    commitPath.ContentTransformation.Rotation=D3DKMDT_VPPR_IDENTITY;
    d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_3_1_4;
    input.TargetId=BC250_CHILD_UID;input.Flags=BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED;
    refreshCalls=0;refreshStatus=STATUS_DEVICE_BUSY;
    CHECK(DisplayPathCommit(&d,&d,&input,1,&r)==STATUS_DEVICE_BUSY && r.Status==STATUS_DEVICE_BUSY);
    CHECK(refreshCalls==1 && !d.ModeActive && r.Owner==BC250_PATH_OWNER_STATIC);
    CHECK(r.Outcome==BC250_PATH_INCOMPLETE && r.Picture==BC250_PATH_PICTURE_UNKNOWN && !r.PrimaryPipes);
    refreshStatus=STATUS_SUCCESS;
    CHECK(DisplayPathCommit(&d,&d,&input,1,&r)==STATUS_SUCCESS && r.Status==STATUS_SUCCESS);
    CHECK(refreshCalls==2 && d.ModeActive && r.Outcome==BC250_PATH_INHERITED);
    CHECK(r.Picture==BC250_PATH_PICTURE_KEPT && r.PrimaryPipes==1);
    CHECK(!pathRefs && !sourceRefs && !targetRefs && !sourceInfoRefs && !targetInfoRefs);
}
#endif
int main(int argc,char** argv)
{
    BC250_DEVICE d={0};D3DKMDT_VIDEO_SIGNAL_INFO s;unsigned before;
    if(argc!=1) {
        NTSTATUS result;unsigned i;char* end;
        if(argc!=15 || strcmp(argv[1],"--snapshot")) {
            puts("usage: timing_test --snapshot width height control htotal vtotal hblank vblank pixelcontrol phase modulo interlace vtotalcontrol reference");
            return 2;
        }
        d.Mmio=&d;d.FullWddm=1;
        d.Post.Width=strtoul(argv[2],&end,0);if(*end)return 2;
        d.Post.Height=strtoul(argv[3],&end,0);if(*end)return 2;
        for(i=0;i<TimingCount;i++){values[i]=strtoul(argv[4+i],&end,0);if(*end)return 2;}
        result=TestFillSignalInfo(&d,&s);
        printf("decode status %ld, reads %u\n",result,reads);
        if(result==STATUS_SUCCESS)printf("active %ux%u total %ux%u pixel %llu Hz hsync %u/%u Hz vsync %u/%u Hz (%.9f)\n",
            s.ActiveSize.cx,s.ActiveSize.cy,s.TotalSize.cx,s.TotalSize.cy,(ULONGLONG)s.PixelRate,
            s.HSyncFreq.Numerator,s.HSyncFreq.Denominator,s.VSyncFreq.Numerator,s.VSyncFreq.Denominator,
            (double)s.VSyncFreq.Numerator/s.VSyncFreq.Denominator);
        return result==STATUS_SUCCESS?0:1;
    }
    InheritedPipeCases();
    InheritedVidpnCases();
    InheritedField38Cases();refusedLogs=0;
    InheritedStartCases();refusedLogs=0;
    NegotiationCases();refusedLogs=0;
    Bd169Cases();refusedLogs=0;
    DisplayCommitCases();
    DisplayPathEntryCases();
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    InheritedRefreshResultCases();
#endif
    Mode(&d,1920,1200,2080,1235,154000000);
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_SUCCESS && reads==2*TimingCount && refusedLogs==0);
    CHECK(s.TotalSize.cx==2080 && s.TotalSize.cy==1235 && s.ActiveSize.cx==1920 && s.ActiveSize.cy==1200);
    CHECK(s.PixelRate==154000000 && s.HSyncFreq.Numerator==154000000 && s.HSyncFreq.Denominator==2080);
    CHECK(s.VSyncFreq.Numerator==154000000 && s.VSyncFreq.Denominator==2568800);
    CHECK(s.ScanLineOrdering==D3DDDI_VSSLO_PROGRESSIVE);
    {
        BC250_WDDM_OBJECT allocation={{1920,1200,21}};
        DXGKARG_DESCRIBEALLOCATION description={0};
        description.hAllocation=&allocation;
        before=reads;
        CHECK(Bc250WddmDescribeAllocation(&d,&description)==STATUS_SUCCESS);
        CHECK(description.RefreshRate.Numerator==s.VSyncFreq.Numerator &&
              description.RefreshRate.Denominator==s.VSyncFreq.Denominator);
        CHECK((ULONGLONG)description.RefreshRate.Numerator*1000u !=
              (ULONGLONG)60000u*description.RefreshRate.Denominator); // old60Hz must differ
        CHECK(reads==before); // allocation description never queries MMIO
        // BD-247: the primary states the rotation of the committed path; an unset path is IDENTITY.
        CHECK(d.Rotation==0u && description.Rotation==D3DDDI_ROTATION_IDENTITY);
        {
            static const ULONG paths[]={BC250_VPPR_IDENTITY,BC250_VPPR_ROTATE90,BC250_VPPR_ROTATE180,BC250_VPPR_ROTATE270};
            static const UINT stated[]={1u,2u,3u,4u}; // D3DDDI_ROTATION_IDENTITY, _90, _180, _270 (d3dukmdt.h)
            unsigned i;
            for (i=0;i<RTL_NUMBER_OF(paths);i++) {
                d.Rotation=paths[i];
                CHECK(Bc250WddmDescribeAllocation(&d,&description)==STATUS_SUCCESS && description.Rotation==stated[i] &&
                      description.Width==1920 && description.Height==1200);
            }
            d.Rotation=0u;
            // The hardware pointer turns with a change of rotation, and only with a change.
            cursorRefreshes=0;DisplayRecordRotation(&d,90u,"test");
            CHECK(cursorRefreshes==1 && cursorRefreshRotation==BC250_VPPR_ROTATE90);
            DisplayRecordRotation(&d,90u,"test");CHECK(cursorRefreshes==1);
            d.Rotation=0u;
        }
        values[TimingPhase]++; // subsequent reads must retain the published mode
        CHECK(FillSignalInfo(&d,&s)==STATUS_SUCCESS && reads==before && s.PixelRate==154000000);
        CHECK(Bc250WddmDescribeAllocation(&d,&description)==STATUS_SUCCESS && reads==before &&
              description.RefreshRate.Numerator==s.VSyncFreq.Numerator &&
              description.RefreshRate.Denominator==s.VSyncFreq.Denominator);
        d.InheritedSignalValid=FALSE; // StopDevice invalidation
        CHECK(FillSignalInfo(&d,&s)==STATUS_DEVICE_NOT_READY);
        CHECK(Bc250WddmDescribeAllocation(&d,&description)==STATUS_DEVICE_NOT_READY);
    }
    {
        // Cross-adapter route (cross_adapter.h): a UMD allocation without scan-out is one row of its byte count,
        // format 0, with no display signal, so it is described also while the signal is invalid.
        BC250_WDDM_OBJECT buffer={{0,0,0},TRUE,FALSE,65536u};
        DXGKARG_DESCRIBEALLOCATION description={0};
        long surfaces=testWddm.DescribeSurface,buffers=testWddm.DescribeBuffer,refused=testWddm.DescribeRefused;
        description.hAllocation=&buffer;
        before=reads;
        CHECK(!d.InheritedSignalValid);
        CHECK(Bc250WddmDescribeAllocation(&d,&description)==STATUS_SUCCESS && reads==before);
        CHECK(description.Width==65536u && description.Height==1u && description.Format==D3DDDIFMT_UNKNOWN);
        CHECK(description.MultisampleMethod.NumSamples==0u && description.MultisampleMethod.NumQualityLevels==0u);
        CHECK(description.RefreshRate.Numerator==0u && description.RefreshRate.Denominator==0u);
        CHECK(description.PrivateDriverFormatAttribute==0u && description.Rotation==D3DDDI_ROTATION_IDENTITY);
        CHECK(testWddm.DescribeBuffer==buffers+1 && testWddm.DescribeSurface==surfaces);
        buffer.UmdBytes=0x100000000ull; // no 32-bit width
        CHECK(Bc250WddmDescribeAllocation(&d,&description)==STATUS_INVALID_PARAMETER);
        buffer.UmdBytes=0u;
        CHECK(Bc250WddmDescribeAllocation(&d,&description)==STATUS_INVALID_PARAMETER);
        CHECK(testWddm.DescribeRefused==refused+2 && testWddm.DescribeBuffer==buffers+1);
        // Scan-out keeps the answer of the primary: with the signal invalid, that answer is not ready.
        buffer.UmdBytes=65536u;buffer.ScanoutRequested=TRUE;
        CHECK(Bc250WddmDescribeAllocation(&d,&description)==STATUS_DEVICE_NOT_READY);
        CHECK(testWddm.DescribeSurface==surfaces+1 && testWddm.DescribeBuffer==buffers+1);
    }
    Mode(&d,1366,768,1500,800,72000000);
    values[TimingReference]=7000;values[TimingModulo]=350000000;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_SUCCESS && s.PixelRate==144000000);
    CHECK(s.VSyncFreq.Numerator==144000000 && s.VSyncFreq.Denominator==1200000);
    Mode(&d,1920,1080,2200,1125,148500000);
    values[TimingModulo]=600600000;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_SUCCESS && s.PixelRate==148351648);
    CHECK(s.VSyncFreq.Numerator==148351648 && s.VSyncFreq.Denominator==2475000);
    tear=1;reads=0;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_DEVICE_BUSY && s.PixelRate==D3DKMDT_FREQUENCY_NOTSPECIFIED);
    CHECK(refusedLogs==1 && lastRefusal==STATUS_DEVICE_BUSY); // every refusal names its registers once
    tear=0;values[TimingReference]=0;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_DEVICE_DATA_ERROR && s.PixelRate==D3DKMDT_FREQUENCY_NOTSPECIFIED);
    CHECK(refusedLogs==2 && lastRefusal==STATUS_DEVICE_DATA_ERROR);
    values[TimingReference]=6000;values[TimingInterlace]=OTG0_OTG_INTERLACE_CONTROL__OTG_INTERLACE_ENABLE_MASK;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_NOT_SUPPORTED);
    values[TimingInterlace]=0;values[TimingVTotalControl]=OTG0_OTG_V_TOTAL_CONTROL__OTG_V_TOTAL_MIN_SEL_MASK;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_NOT_SUPPORTED);
    values[TimingVTotalControl]=0;d.Post.Width++;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_NOT_SUPPORTED); // geometry decoded; inconsistent viewport refused
    d.Post.Width--;reads=0;readFailure=3;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_ACCESS_DENIED && reads==3);
    readFailure=0;before=reads;irql=1;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_INVALID_DEVICE_STATE && reads==before);
    irql=0;d.Mmio=NULL;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_DEVICE_NOT_READY && reads==before);
    d.FullWddm=0;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_SUCCESS && reads==before && s.PixelRate==D3DKMDT_FREQUENCY_NOTSPECIFIED);
    // BD-122 (#38): the real logger. #38's case: a POST of 800x600, OTG0 not enabled, the firmware drove OTG1.
    d.FullWddm=1;Mode(&d,800,600,1056,628,40000000);d.Post.Pitch=3328;
    values[TimingControl]=0;otg1Value=OTG0_OTG_CONTROL__OTG_MASTER_EN_MASK;before=reads;
    RealDisplayLogRefusedTiming(&d,STATUS_NOT_SUPPORTED);
    CHECK(reads==before+TimingCount+1);
    CHECK(wcsstr(detail,L"post 800x600 pitch 3328 otg0 ctl 00000000 ht 0000041F vt 00000273")!=NULL);
    CHECK(wcsstr(detail,L"otg1 ctl 00000001")!=NULL && wcsstr(detail,L"timing 0xFFFFFFFF ")==detail);
    d.Mmio=NULL;detail[0]=0;before=reads;
    RealDisplayLogRefusedTiming(&d,STATUS_DEVICE_DATA_ERROR);
    CHECK(reads==before && wcsstr(detail,L"post 800x600 registers not read 0xFFFFFFFC")!=NULL);
    d.Mmio=&d;irql=1;detail[0]=0;
    RealDisplayLogRefusedTiming(&d,STATUS_DEVICE_DATA_ERROR);
    CHECK(reads==before && wcsstr(detail,L"registers not read")!=NULL);irql=0;
    readFailure=reads+2;detail[0]=0;
    RealDisplayLogRefusedTiming(&d,STATUS_NOT_SUPPORTED);
    CHECK(wcsstr(detail,L"registers not read 0xFFFFFFFA")!=NULL);readFailure=0;
    Adapter(&d);
    // The field #38 class: GOP 1024x768 feeding a 1920x1080 TMDS target.
    // No clock is inferred from these dimensions; the same QPC/frame-counter
    // model as the adapter control supplies the measured target refresh.
    d.Post.Width=1024;d.Post.Height=768;d.Post.Pitch=4096;
    PipeFixture(1024,768,1920,1080);
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_SUCCESS && d.Modeset.InheritedFixed);
    CHECK(s.ActiveSize.cx==1920 && s.ActiveSize.cy==1080 && s.PixelRate==139650000);
    CHECK(d.Modeset.InheritedSupport==BC250_SCALING_BIT(BC250_SCALING_STRETCHED));
    CHECK(pipeReads==2*BC250_INHERITED_PIPE_READS && pipeWrites==0);
    {
        unsigned n;
        for(n=1;n<=2*BC250_INHERITED_PIPE_READS;n++) {
            PipeFixture(1024,768,1920,1080);pipeReadFailure=n;
            CHECK(TestFillSignalInfo(&d,&s)==STATUS_ACCESS_DENIED && !d.InheritedSignalValid);
            CHECK(!d.Modeset.InheritedSupport && pipeWrites==0);
        }
        PipeFixture(1024,768,1920,1080);pipeTear=1;
        CHECK(TestFillSignalInfo(&d,&s)==STATUS_DEVICE_BUSY && !d.InheritedSignalValid && pipeWrites==0);
        PipeFixture(1024,768,1920,1080);
        pipeRegisters[BC250_REG_DMU_MPCC0_MPCC_TOP_SEL/4]=1;
        CHECK(TestFillSignalInfo(&d,&s)==STATUS_NOT_SUPPORTED && !d.InheritedSignalValid && pipeWrites==0);
    }
    Adapter(&d);
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_SUCCESS && d.InheritedTmds && d.InheritedSignalValid);
    CHECK(s.TotalSize.cx==2080 && s.TotalSize.cy==1119 && s.PixelRate==139650000);
    CHECK(s.VSyncFreq.Numerator==139650000 && s.VSyncFreq.Denominator==2327520);
    CHECK(polls>0 && qpc<=6000000 && polls<50000);
    before=reads;CHECK(FillSignalInfo(&d,&s)==STATUS_SUCCESS && reads==before);
    {
        BC250_WDDM_OBJECT allocation={{1920,1080,21}};
        DXGKARG_DESCRIBEALLOCATION description={0};
        BC250_EDID_TIMING dtd={0};
        description.hAllocation=&allocation;
        CHECK(Bc250WddmDescribeAllocation(&d,&description)==STATUS_SUCCESS && reads==before);
        CHECK(description.RefreshRate.Numerator==s.VSyncFreq.Numerator && description.RefreshRate.Denominator==s.VSyncFreq.Denominator);
        dtd.HActive=1920;dtd.HBlank=160;dtd.VActive=1080;dtd.VBlank=20;dtd.PixelClock10Khz=22880;
        CHECK(DisplayTmdsPixel(228800001,1920,1080,2080,1119,&dtd)==228800000); // measured rounds independently
        CHECK(DisplayTmdsPixel(228123456,1920,1080,2080,1119,&dtd)==228120000); // LG DTD must NOT be selected
        CHECK(DisplayTmdsPixel(228123456,1920,1080,2080,1100,&dtd)==228800000); // matching geometry and clock
        CHECK(DisplayTmdsPixel(139651200,1920,1080,2080,1100,&dtd)==139650000); // wrong clock refused
        dtd.Flags=0x80;CHECK(DisplayTmdsPixel(228123456,1920,1080,2080,1100,&dtd)==228120000);
    }
    Adapter(&d);routes[TmdsBe0]=1ul<<DIG0_DIG_BE_CNTL__DIG_FE_SOURCE_SELECT__SHIFT; // DP, DTO off is not TMDS
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_NOT_SUPPORTED && !d.InheritedTmds && !d.InheritedSignalValid && polls==0);
    Adapter(&d);routes[TmdsEnable0]=0;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_NOT_SUPPORTED && polls==0);
    Adapter(&d);routes[TmdsFe0]=1;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_NOT_SUPPORTED && polls==0);
    Adapter(&d);routes[TmdsBe0]|=DIG0_DIG_BE_CNTL__DIG_DUAL_LINK_ENABLE_MASK;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_NOT_SUPPORTED && polls==0);
    Adapter(&d);routes[TmdsBe0]|=2ul<<DIG0_DIG_BE_CNTL__DIG_FE_SOURCE_SELECT__SHIFT;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_NOT_SUPPORTED && polls==0);
    Adapter(&d);routes[TmdsEnable1]=1;routes[TmdsBe1]=routes[TmdsBe0];
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_NOT_SUPPORTED && polls==0);
    Adapter(&d);routes[TmdsBe0]=(2ul<<DIG0_DIG_BE_CNTL__DIG_FE_SOURCE_SELECT__SHIFT)|(2ul<<DIG0_DIG_BE_CNTL__DIG_MODE__SHIFT);
    routes[TmdsFe0]=1;routes[TmdsFe1]=0;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_SUCCESS && d.InheritedTmds); // DVI, front end 1
    Adapter(&d);frameBase=0x00FFFFFC;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_SUCCESS && d.InheritedTmds); // real 24-bit rollover
    Adapter(&d);stopped=1;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_DEVICE_DATA_ERROR && !d.InheritedSignalValid && polls==50000);
    Adapter(&d);frozenQpc=1;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_DEVICE_DATA_ERROR && polls==50000);
    Adapter(&d);unstable=1;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_DEVICE_DATA_ERROR && !d.InheritedTmds);
    Adapter(&d);skipEdge=1;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_DEVICE_DATA_ERROR && !d.InheritedTmds);
    Adapter(&d);routeTear=1;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_NOT_SUPPORTED && !d.InheritedTmds);
    Adapter(&d);modeTear=1;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_DEVICE_BUSY && !d.InheritedTmds);
    Adapter(&d);period=60000; // 200 Hz
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_SUCCESS && s.PixelRate==465500000);
    Adapter(&d);period=40000; // 300 Hz
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_NOT_SUPPORTED && !d.InheritedSignalValid);
    Adapter(&d);period=600000; // 20 Hz
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_NOT_SUPPORTED && !d.InheritedSignalValid);
    Adapter(&d);values[TimingInterlace]=OTG0_OTG_INTERLACE_CONTROL__OTG_INTERLACE_ENABLE_MASK;
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_NOT_SUPPORTED && polls==0);
    Mode(&d,1920,1200,2080,1235,154000000);
    CHECK(TestFillSignalInfo(&d,&s)==STATUS_SUCCESS && !d.InheritedTmds && s.PixelRate==154000000 && polls==0);
    {
        BC250_WDDM_OBJECT allocation={{1280,720,21}};
        DXGKARG_DESCRIBEALLOCATION description={0};
        description.hAllocation=&allocation;
        testConnectorEnabled=TRUE;testConnectorStatus=STATUS_SUCCESS;
        d.InheritedSignal.VSyncFreq.Numerator=60;d.InheritedSignal.VSyncFreq.Denominator=1;
        testConnectorSignal.VSyncFreq.Numerator=75;testConnectorSignal.VSyncFreq.Denominator=1;
        CHECK(Bc250WddmDescribeAllocation(&d,&description)==STATUS_SUCCESS);
        CHECK(description.RefreshRate.Numerator==75 && description.RefreshRate.Denominator==1);
        testConnectorSignal.VSyncFreq.Numerator=60000;testConnectorSignal.VSyncFreq.Denominator=1001;
        CHECK(Bc250WddmDescribeAllocation(&d,&description)==STATUS_SUCCESS);
        CHECK(description.RefreshRate.Numerator==60000 && description.RefreshRate.Denominator==1001);
        testConnectorStatus=STATUS_DEVICE_NOT_READY;
        CHECK(Bc250WddmDescribeAllocation(&d,&description)==STATUS_DEVICE_NOT_READY);
        testConnectorEnabled=FALSE;
    }
    {
        /* BD-195: a path power transition (d3dkmddi.md:31540). Power-off, the inherited route, an active link and an
         * absent sink answer power-only, with one line that names the link state. A power-on over a connected sink
         * whose link is off (31v2 after the detach) programs the kept path through the connector commit. A kept path
         * that the new sink does not offer is still a successful transition, and other failures stay failures. */
        DXGKARG_COMMITVIDPN power={0};
        power.hFunctionalVidPn=&power;power.Flags.PathPowerTransition=1;power.Flags.PathPoweredOff=0;
        d.ModeActive=TRUE;d.CommitPowerOnly=0;testPowerQueries=testConnectorCommits=0;testConnectorCommitStatus=STATUS_SUCCESS;
        CHECK(Bc250CommitVidPn(&d,&power)==STATUS_SUCCESS && d.CommitPowerOnly==1 && !testPowerQueries);
        CHECK(!strcmp(lastGuard,"link: CommitVidPn power-transition only powered-off 0 connector 0 link-active 0 connected 0"));
        testConnectorEnabled=TRUE;testSinkConnected=TRUE;testLinkActive=FALSE;power.Flags.PathPoweredOff=1;
        CHECK(Bc250CommitVidPn(&d,&power)==STATUS_SUCCESS && d.CommitPowerOnly==2 && !testConnectorCommits);
        CHECK(!strcmp(lastGuard,"link: CommitVidPn power-transition only powered-off 1 connector 1 link-active 0 connected 1"));
        power.Flags.PathPoweredOff=0;testLinkActive=TRUE;
        CHECK(Bc250CommitVidPn(&d,&power)==STATUS_SUCCESS && d.CommitPowerOnly==3 && !testConnectorCommits);
        CHECK(!strcmp(lastGuard,"link: CommitVidPn power-transition only powered-off 0 connector 1 link-active 1 connected 1"));
        testLinkActive=FALSE;testSinkConnected=FALSE;
        CHECK(Bc250CommitVidPn(&d,&power)==STATUS_SUCCESS && d.CommitPowerOnly==4 && !testConnectorCommits);
        testSinkConnected=TRUE;
        CHECK(Bc250CommitVidPn(&d,&power)==STATUS_SUCCESS && d.CommitPowerOnly==4 && testConnectorCommits==1);
        CHECK(!strcmp(lastGuard,"link: CommitVidPn affected-source 0 power-transition 1 powered-off 0"));
        testConnectorCommitStatus=STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        CHECK(Bc250CommitVidPn(&d,&power)==STATUS_SUCCESS && testConnectorCommits==2);
        testConnectorCommitStatus=STATUS_DEVICE_BUSY;
        CHECK(Bc250CommitVidPn(&d,&power)==STATUS_DEVICE_BUSY && testConnectorCommits==3);
        /* A full commit keeps its refusal; only the power-on maps the missing mode to success. */
        power.Flags.PathPowerTransition=0;testConnectorCommitStatus=STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        CHECK(Bc250CommitVidPn(&d,&power)==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED && testConnectorCommits==4);
        /* Counted past the first 16 lines, never logged past them. */
        power.Flags.PathPowerTransition=1;power.Flags.PathPoweredOff=1;d.CommitPowerOnly=16;before=guardLines;
        CHECK(Bc250CommitVidPn(&d,&power)==STATUS_SUCCESS && d.CommitPowerOnly==17 && guardLines==before);
        testConnectorEnabled=FALSE;testSinkConnected=FALSE;testConnectorCommitStatus=STATUS_SUCCESS;
    }
    {
        /* The wire format of a path (wire_format.h) against the HDR10 state of the display IP row. The decode is
         * the production one and the row comes from the device identity, so this block judges the real decision.
         * The BC-250 row carries Hdr10 as a witness state, which only the lab flavour admits, so the release
         * flavour refuses every 10 bpc request here and the admitted tuple is 8 bpc SDR alone. */
        BC250_PATH_INPUT wire;BC250_PATH_RESULT wireResult;
        DXGKARG_COMMITVIDPN wireCommit={0};
        wireCommit.hFunctionalVidPn=&wireCommit;
        const int capable=Bc250DcnCapsHdr10(Bc250DcnCapsForPciId(0x13FE1002ul));
        unsigned bpc=0u;int hdr=0;
        /* The decode itself, in both directions. A row that admits HDR10 takes the two 10 bpc tuples and no
         * other; a row that does not takes 8 bpc SDR alone. */
        CHECK(Bc250PathWireDecode(1,BC250_WIRE_FMT_DEFAULT,BC250_WIRE_CS_SDR,&bpc,&hdr) && bpc==8u && !hdr);
        CHECK(Bc250PathWireDecode(1,BC250_WIRE_FMT_RGB10,BC250_WIRE_CS_SDR,&bpc,&hdr) && bpc==10u && !hdr);
        CHECK(Bc250PathWireDecode(1,BC250_WIRE_FMT_RGB10,BC250_WIRE_CS_HDR10,&bpc,&hdr) && bpc==10u && hdr);
        CHECK(!Bc250PathWireDecode(1,BC250_WIRE_FMT_DEFAULT,BC250_WIRE_CS_HDR10,&bpc,&hdr) && bpc==8u && !hdr);
        CHECK(!Bc250PathWireDecode(0,BC250_WIRE_FMT_RGB10,BC250_WIRE_CS_SDR,&bpc,&hdr) && bpc==8u && !hdr);
        CHECK(!Bc250PathWireDecode(0,BC250_WIRE_FMT_RGB10,BC250_WIRE_CS_HDR10,&bpc,&hdr) && bpc==8u && !hdr);
        CHECK(Bc250PathWireDecode(0,BC250_WIRE_FMT_DEFAULT,BC250_WIRE_CS_SDR,&bpc,&hdr) && bpc==8u && !hdr);
        /* And the commit that carries it. The identity decides: an id that matches no row, 0 below, admits no
         * HDR10, whatever the row of this board says. */
        d.PciId=0x13FE1002ul;d.DcnCaps=Bc250DcnCapsForPciId(d.PciId);
        RtlZeroMemory(&wire,sizeof(wire));
        wire.TargetId=BC250_CHILD_UID;wire.Flags=BC250_PATH_ACTIVE;
        testConnectorEnabled=TRUE;testSinkConnected=TRUE;testConnectorCommitStatus=STATUS_SUCCESS;
        testConnectorCommits=0;testConnectorCommitFlags=0xFFFFFFFFul;
        CHECK(DisplayPathCommit(&d,wireCommit.hFunctionalVidPn,&wire,1,&wireResult)==STATUS_SUCCESS && testConnectorCommits==1);
        /* 8 bpc SDR asks for neither wire flag. A commit that sets them without the decode fails here. */
        CHECK(!(testConnectorCommitFlags & (BC250_PATH_WIRE_10BPC|BC250_PATH_WIRE_HDR10)));
        wire.WireFormat=BC250_WIRE_FMT_RGB10;wire.OutputColorSpace=BC250_WIRE_CS_HDR10;
        testConnectorCommits=0;testConnectorCommitFlags=0xFFFFFFFFul;
        if(capable) {
            CHECK(DisplayPathCommit(&d,wireCommit.hFunctionalVidPn,&wire,1,&wireResult)==STATUS_SUCCESS && testConnectorCommits==1);
            CHECK((testConnectorCommitFlags & BC250_PATH_WIRE_10BPC) &&
                (testConnectorCommitFlags & BC250_PATH_WIRE_HDR10));
            /* The 10 bpc wire needs the dynamic connector: without it the commit is refused. */
            testConnectorEnabled=FALSE;
            CHECK(DisplayPathCommit(&d,wireCommit.hFunctionalVidPn,&wire,1,&wireResult)==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED);
            testConnectorEnabled=TRUE;
        } else {
            /* Refused before any connector call: the row does not admit it. */
            CHECK(DisplayPathCommit(&d,wireCommit.hFunctionalVidPn,&wire,1,&wireResult)==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED);
            CHECK(!testConnectorCommits && testConnectorCommitFlags==0xFFFFFFFFul);
            CHECK(wireResult.Outcome==BC250_PATH_REFUSED && wireResult.Owner==BC250_PATH_OWNER_NONE);
            wire.OutputColorSpace=BC250_WIRE_CS_SDR;
            CHECK(DisplayPathCommit(&d,wireCommit.hFunctionalVidPn,&wire,1,&wireResult)==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED);
        }
        /* An identity that no row matches leaves no display backend at all: pnp.c asks the production selector for
         * the pair, and that selector answers NONE for a NULL row. So such a board carries no path, above 8 bpc
         * SDR or not, and the commit refuses before the wire decode. */
        d.PciId=0;d.DcnCaps=Bc250DcnCapsForPciId(d.PciId);
        d.DisplayBackend=Bc250DisplayBackendSelect(1u,d.DcnCaps);
        CHECK(d.DisplayBackend==BC250_DISPLAY_BACKEND_NONE && d.DcnCaps==NULL);
        wire.WireFormat=BC250_WIRE_FMT_RGB10;wire.OutputColorSpace=BC250_WIRE_CS_HDR10;
        testConnectorCommits=0;
        CHECK(DisplayPathCommit(&d,wireCommit.hFunctionalVidPn,&wire,1,&wireResult)==STATUS_NOT_SUPPORTED);
        wire.WireFormat=BC250_WIRE_FMT_DEFAULT;wire.OutputColorSpace=BC250_WIRE_CS_SDR;
        CHECK(DisplayPathCommit(&d,wireCommit.hFunctionalVidPn,&wire,1,&wireResult)==STATUS_NOT_SUPPORTED);
        CHECK(!testConnectorCommits);
        /* Back on the board's own row: the plain tuple commits, and the target and the count are refused before the
         * wire decode reaches the connector. */
        d.PciId=0x13FE1002ul;d.DcnCaps=Bc250DcnCapsForPciId(d.PciId);
        d.DisplayBackend=Bc250DisplayBackendSelect(1u,d.DcnCaps);
        CHECK(d.DisplayBackend==BC250_DISPLAY_BACKEND_DCN_2_01);
        testConnectorCommitFlags=0xFFFFFFFFul;
        CHECK(DisplayPathCommit(&d,wireCommit.hFunctionalVidPn,&wire,1,&wireResult)==STATUS_SUCCESS && testConnectorCommits==1);
        CHECK(!(testConnectorCommitFlags & (BC250_PATH_WIRE_10BPC|BC250_PATH_WIRE_HDR10)));
        wire.TargetId=BC250_CHILD_UID+1u;testConnectorCommits=0;
        CHECK(DisplayPathCommit(&d,wireCommit.hFunctionalVidPn,&wire,1,&wireResult)==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED);
        wire.TargetId=BC250_CHILD_UID;
        CHECK(DisplayPathCommit(&d,wireCommit.hFunctionalVidPn,&wire,0,&wireResult)==STATUS_INVALID_PARAMETER);
        CHECK(!testConnectorCommits);
        testConnectorEnabled=FALSE;testSinkConnected=FALSE;testConnectorCommitStatus=STATUS_SUCCESS;
    }
    {
        /* GitHub #45 review: the measurement of a DP mode above DPREFCLK has its own window, 23 to 500 Hz, and
         * halves of the expected refresh over 60 Hz frames (at least 4). The fake QPC runs at 12 MHz; period is in
         * its ticks. */
        ULONG pixel,milli;ULONGLONG want,diff;
        static const struct {ULONG w,h,ht,vt,khz;ULONGLONG period;} fast[4]={
            {1920,1080,2000,1111,799920,33333},     /* 1080p360 */
            {2560,1440,2640,1525,966240,50000},     /* 1440p240 */
            {2560,1440,2640,1481,645100,72727},     /* 1440p165 (BD-139, HP X32) */
            {2560,1440,2640,1490,708048,66667}};    /* 1440p180 (BD-168, Acer KG271U N3) */
        unsigned i;
        for(i=0;i<4;++i) {
            Mode(&d,fast[i].w,fast[i].h,fast[i].ht,fast[i].vt,0);period=fast[i].period;
            CHECK(DisplayMeasureFast(&d,fast[i].ht,fast[i].vt,fast[i].khz,&pixel,&milli)==STATUS_SUCCESS);
            want=(ULONGLONG)fast[i].khz*1000u;diff=pixel>want?pixel-want:want-pixel;
            CHECK(diff*1000u<=want);    /* within 0.1%: each edge is known to one poll */
            want=12000000000ull/fast[i].period;diff=milli>want?milli-want:want-milli;CHECK(diff*1000u<=want);
        }
        /* The TMDS start keeps its 240 Hz: 1080p360 is outside its window. */
        Mode(&d,1920,1080,2000,1111,0);period=33333;
        CHECK(DisplayMeasureTmds(&d,2000,1111,&pixel,&milli)==STATUS_NOT_SUPPORTED);
        /* 500 Hz with a 13 us poll: nine frames per half meet the 0.25% bound, the four of the TMDS start do not. */
        Mode(&d,1280,720,1360,750,0);period=24000;stallExtra=36;
        CHECK(DisplayMeasureFast(&d,1360,750,510000,&pixel,&milli)==STATUS_SUCCESS);
        CHECK(pixel>=509490000 && pixel<=510510000 && milli>=499500 && milli<=500500);
        Mode(&d,1280,720,1360,750,0);period=24000;stallExtra=36;
        CHECK(DisplayMeasureFrames(&d,1360,750,4,23,500,&pixel,&milli)==STATUS_DEVICE_DATA_ERROR);
        /* Above 500 Hz: an asked clock is refused without a poll, a measured refresh fails the window. */
        Mode(&d,1280,720,1360,750,0);period=20000;
        CHECK(DisplayMeasureFast(&d,1360,750,612000,&pixel,&milli)==STATUS_NOT_SUPPORTED && !polls && !pixel);
        Mode(&d,1920,1080,2000,1111,0);period=20000;
        CHECK(DisplayMeasureFast(&d,2000,1111,799920,&pixel,&milli)==STATUS_NOT_SUPPORTED && !pixel);
        /* The checks of the TMDS start stay: a skipped edge and a stopped counter fail closed. */
        Mode(&d,1920,1080,2000,1111,0);period=33333;skipEdge=1;
        CHECK(DisplayMeasureFast(&d,2000,1111,799920,&pixel,&milli)==STATUS_DEVICE_DATA_ERROR);
        Mode(&d,1920,1080,2000,1111,0);stopped=1;
        CHECK(DisplayMeasureFast(&d,2000,1111,799920,&pixel,&milli)==STATUS_DEVICE_DATA_ERROR && polls==50000);
        Mode(&d,1920,1080,2000,1111,0);
        CHECK(DisplayMeasureFast(&d,0,1111,799920,&pixel,&milli)==STATUS_INVALID_PARAMETER && !polls);
        CHECK(DisplayMeasureFrames(&d,2000,1111,BC250_REFRESH_MEASURE_MAX_HALF+1,23,500,&pixel,&milli)==
            STATUS_INVALID_PARAMETER && !polls);
    }
    printf("inherited timing: %u checks, %u failures\n",checks,failures);return failures?1:0;
}
