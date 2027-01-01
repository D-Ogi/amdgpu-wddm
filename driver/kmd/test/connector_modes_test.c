/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Actual display.c selection helpers, with portable DDI value fixtures.
#include <stdio.h>
#include <string.h>
#include <stddef.h>
typedef unsigned long ULONG;
typedef unsigned int UINT;
typedef unsigned long long ULONGLONG;
typedef size_t SIZE_T;
typedef unsigned char BOOLEAN;
typedef long NTSTATUS;
typedef void* HANDLE;
typedef void* D3DKMDT_HVIDPN;
typedef void* D3DKMDT_HVIDPNSOURCEMODESET;
typedef void* D3DKMDT_HVIDPNTARGETMODESET;
typedef unsigned long D3DDDIFORMAT;
typedef unsigned int D3DKMDT_VIDPN_PRESENT_PATH_SCALING;
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
/* The values of the status names are not the values of ntstatus.h. Each has the sign that it has there: the
   two answers of an empty or finished mode set are not errors. */
#define STATUS_SUCCESS 0L
#define STATUS_GRAPHICS_DATASET_IS_EMPTY 1L
#define STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET 2L
#define STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE (-2L)
#define STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET_MODE (-3L)
#define STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET (-4L)
#define STATUS_GRAPHICS_INVALID_FREQUENCY (-5L)
#define STATUS_INVALID_PARAMETER (-6L)
#define STATUS_NOT_SUPPORTED (-7L)
/* d3dkmdt.h of the kit 10.0.26100.0. */
#define D3DKMDT_PVAM_DIRECT 1u
#define D3DKMDT_CB_SCRGB 3u
#define D3DKMDT_MP_PREFERRED 1u
#define D3DKMDT_MP_NOTPREFERRED 2u
#define D3DKMDT_BITS_PER_COMPONENT_08 0x02u
#define D3DKMDT_BITS_PER_COMPONENT_10 0x04u
#define RtlZeroMemory(p,n) memset((p),0,(n))
#define D3DKMDT_VSS_OTHER 255u
#define D3DDDI_VSSLO_PROGRESSIVE 1u
#define D3DKMDT_VPPR_UNINITIALIZED 0u
#define D3DKMDT_VPPR_IDENTITY 1u
#define D3DKMDT_VPPR_UNPINNED 254u
#define D3DKMDT_VPPS_UNINITIALIZED 0u
#define D3DKMDT_VPPS_IDENTITY 1u
#define D3DKMDT_VPPS_UNPINNED 254u
#define D3DKMDT_VPPS_NOTSPECIFIED 255u
#define D3DKMDT_RMT_GRAPHICS 1u
#define D3DDDI_GAMMARAMP_UNINITIALIZED 1u
#define D3DDDI_GAMMARAMP_DEFAULT       2u
#define D3DDDI_GAMMARAMP_RGB256x3x16   3u
#define BC250_CHILD_UID 0x250001u
typedef struct { UINT cx,cy; } REGION;
typedef struct { UINT Numerator,Denominator; } RATIONAL;
typedef struct {
    UINT VideoStandard;
    REGION TotalSize,ActiveSize;
    RATIONAL VSyncFreq,HSyncFreq;
    SIZE_T PixelRate;
    UINT ScanLineOrdering;
} D3DKMDT_VIDEO_SIGNAL_INFO;
typedef struct {
    UINT VidPnSourceId,VidPnTargetId;
    struct { UINT Rotation,Scaling; } ContentTransformation;
    REGION VisibleFromActiveTLOffset,VisibleFromActiveBROffset;
} D3DKMDT_VIDPN_PRESENT_PATH;
typedef struct {
    UINT Type;
    struct { struct { REGION PrimSurfSize,VisibleRegionSize; ULONG PixelFormat,Stride;
        UINT ColorBasis,PixelValueAccessMode; } Graphics; } Format;
} D3DKMDT_VIDPN_SOURCE_MODE;
typedef struct {
    D3DKMDT_VIDEO_SIGNAL_INFO VideoSignalInfo;
    struct { UINT Value,Preference,Rgb; } WireFormatAndPreference;
    RATIONAL MinimumVSyncFreq;
} D3DKMDT_VIDPN_TARGET_MODE;
/* The mode set interfaces of dxgkrnl: the entries that the offers and the pivot of the connector route call. */
typedef struct {
    NTSTATUS (*pfnCreateNewModeInfo)(void*,D3DKMDT_VIDPN_SOURCE_MODE**);
    NTSTATUS (*pfnAddMode)(void*,D3DKMDT_VIDPN_SOURCE_MODE*);
    NTSTATUS (*pfnReleaseModeInfo)(void*,const D3DKMDT_VIDPN_SOURCE_MODE*);
    NTSTATUS (*pfnAcquireFirstModeInfo)(void*,const D3DKMDT_VIDPN_SOURCE_MODE**);
    NTSTATUS (*pfnAcquireNextModeInfo)(void*,const D3DKMDT_VIDPN_SOURCE_MODE*,const D3DKMDT_VIDPN_SOURCE_MODE**);
} DXGK_VIDPNSOURCEMODESET_INTERFACE;
typedef struct {
    NTSTATUS (*pfnCreateNewModeInfo)(void*,D3DKMDT_VIDPN_TARGET_MODE**);
    NTSTATUS (*pfnAddMode)(void*,D3DKMDT_VIDPN_TARGET_MODE*);
    NTSTATUS (*pfnReleaseModeInfo)(void*,const D3DKMDT_VIDPN_TARGET_MODE*);
    NTSTATUS (*pfnAcquireFirstModeInfo)(void*,const D3DKMDT_VIDPN_TARGET_MODE**);
    NTSTATUS (*pfnAcquireNextModeInfo)(void*,const D3DKMDT_VIDPN_TARGET_MODE*,const D3DKMDT_VIDPN_TARGET_MODE**);
} DXGK_VIDPNTARGETMODESET_INTERFACE;
typedef struct {
    NTSTATUS (*pfnCreateNewSourceModeSet)(void*,ULONG,void**,const DXGK_VIDPNSOURCEMODESET_INTERFACE**);
    NTSTATUS (*pfnAssignSourceModeSet)(void*,ULONG,void*);
    NTSTATUS (*pfnAcquireSourceModeSet)(void*,ULONG,void**,const DXGK_VIDPNSOURCEMODESET_INTERFACE**);
    NTSTATUS (*pfnReleaseSourceModeSet)(void*,void*);
    NTSTATUS (*pfnCreateNewTargetModeSet)(void*,ULONG,void**,const DXGK_VIDPNTARGETMODESET_INTERFACE**);
    NTSTATUS (*pfnAssignTargetModeSet)(void*,ULONG,void*);
    NTSTATUS (*pfnAcquireTargetModeSet)(void*,ULONG,void**,const DXGK_VIDPNTARGETMODESET_INTERFACE**);
    NTSTATUS (*pfnReleaseTargetModeSet)(void*,void*);
} DXGK_VIDPN_INTERFACE;
/* d3dkmdt.h, DXGK_MONITORLINKINFO_CAPABILITIES: the three bits that the driver knows, at their places. */
#pragma warning(push)
#pragma warning(disable:4201) /* a structure without a name, as in the header */
typedef struct {
    UINT VideoPresentTargetId;
    struct {
        union {
            struct { UINT Stereo:1,WideColorSpace:1,HighColorSpace:1,Unused:8,VariableRefresh:1,Reserved:20; };
            UINT Value;
        } Capabilities;
        struct { UINT Value[2]; } DitheringSupport;
    } MonitorLinkInfo;
} DXGKARG_UPDATEMONITORLINKINFO;
#pragma warning(pop)
typedef struct {
    UINT TargetId;
    struct { UINT Type; } GammaRamp;
} DXGKARG_SETTARGETGAMMA;
typedef struct {
    UINT RedPoint[2];
    UINT GreenPoint[2];
    UINT BluePoint[2];
    UINT WhitePoint[2];
    UINT MinLuminance;
    UINT MaxLuminance;
    UINT MaxFullFrameLuminance;
    UINT FormatBitDepths;
    UINT StandardColorimetryFlags;
} DXGK_COLORIMETRY;
typedef struct {
    DXGK_COLORIMETRY AdjustedColorimetry;
    UINT SdrWhiteLevel;
} BC250_TARGET_COLOR;
typedef struct {
    UINT TargetId;
    DXGK_COLORIMETRY AdjustedColorimetry;
    UINT SdrWhiteLevel;
} DXGKARG_SETTARGETADJUSTEDCOLORIMETRY2, *PDXGKARG_SETTARGETADJUSTEDCOLORIMETRY2;
#include "edid.h"
#include "dcn_caps.h"
#include "display_backend.h"
#include "wddm_level.h"
/* DcnPlaneFormats and Modeset.InheritedFixed: the two start facts of the plane format rule (plane_format.h). */
typedef struct { int ComposedSourceModes; int FullWddm; int DcnPlaneFormats; ULONG PciId;
    const BC250_DCN_CAPS* DcnCaps;
    BC250_DISPLAY_BACKEND DisplayBackend; ULONG WddmLevel;
    BC250_TARGET_COLOR TargetColor[BC250_DISPLAY_MAX_TARGETS];
    struct { int InheritedFixed; } Modeset; } BC250_DEVICE;
#include "../shim/bc250_sink.h"
#include "vrr_policy.h"
#include "display_modes.h"
#include "dcn_translate.h"
#include "display_rotation.h"
#ifndef FALSE
#define FALSE 0
#endif
static void ConnectorLinkGetLimits(BC250_DEVICE* d, ULONG* pixelLimit, ULONG* rateLimit)
{ (void)d; if (pixelLimit) *pixelLimit = 0; if (rateLimit) *rateLimit = 0; }
static void ConnectorLinkGetPconLimits(BC250_DEVICE* d, ULONG* frlLimit, BOOLEAN* frlBlocked)
{ (void)d; if (frlLimit) *frlLimit = 0; if (frlBlocked) *frlBlocked = FALSE; }
static int Bc250PconCapable(const BC250_SINK* s) { (void)s; return 0; }
/* The answer is for the converter rule of the display row (dcn_caps.h): a question with the other rule gets no HDR10. */
static int hdrSink,hdrPcon;
static int Bc250SinkSupportsHdr10Ex(const BC250_SINK* s, int pcon) { (void)s; return hdrSink && pcon==hdrPcon; }
static int Bc250SinkTargetSupports10BitEx(const BC250_SINK* s, const BC250_TARGET_TIMING* t,
    unsigned long pl, unsigned long rl, int pcon, int hdr10, unsigned frlLim, int frlBlk)
{ (void)s; (void)t; (void)pl; (void)rl; (void)pcon; (void)hdr10; (void)frlLim; (void)frlBlk; return 0; }
unsigned long Bc250TargetRefreshMilliHz(const BC250_TARGET_TIMING* t)
{
    ULONGLONG denom;
    if (!t || !t->PixelClockKhz || !t->HActive || !t->VActive) return 0ul;
    denom = (ULONGLONG)(t->HActive + t->HBlank) * (ULONGLONG)(t->VActive + t->VBlank);
    return denom ? (unsigned long)(((ULONGLONG)t->PixelClockKhz * 1000000ULL) / denom) : 0ul;
}
int Bc250TargetTimingValid(const BC250_TARGET_TIMING* t)
{ return t && t->PixelClockKhz && t->HActive && t->VActive && t->HSyncWidth && t->VSyncWidth; }
/* TargetPlans: the plan classes of each target, as the discovery of the link leaves them (bc250_sink.h). */
typedef struct {
    BC250_SINK Sink;
} BC250_CONNECTOR_SNAPSHOT;
/* The connector of the monitor link test: its snapshot, or none, and the references that are out. */
static BC250_CONNECTOR_SNAPSHOT* linkSnapshot;
static int linkEnabled,linkRefs;
static BOOLEAN ConnectorIsEnabled(BC250_DEVICE* d) { (void)d; return (BOOLEAN)linkEnabled; }
static BC250_CONNECTOR_SNAPSHOT* ConnectorSnapshotAcquire(BC250_DEVICE* d)
{ (void)d; if (linkSnapshot) ++linkRefs; return linkSnapshot; }
static void ConnectorSnapshotRelease(BC250_CONNECTOR_SNAPSHOT* s) { if (s) --linkRefs; }
/* Nonzero overrides child count to exercise multi-target policy before inventory exposes > 1 target. */
static unsigned testChildCount;
static int TestDisplayChildIndex(BC250_DISPLAY_BACKEND Backend, const BC250_DCN_CAPS* Caps, unsigned long Uid)
{
    if (testChildCount != 0u) return Bc250DisplayChildIndexForCount(testChildCount, Uid);
    return Bc250DisplayChildIndex(Backend, Caps, Uid);
}
#define Bc250DisplayChildIndex TestDisplayChildIndex
#include "connector_modes_actual.inc"
#undef Bc250DisplayChildIndex
static unsigned checks,failures;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; printf("FAIL CHECK line %u: %s\n",__LINE__,#x); } } while (0)

/* The mode sets of the VidPN. An offer makes a set and adds its modes to it. A pivot reads the set that the
   test filled. The counts say that each borrowed mode and each set went back or to the VidPN. */
#define SET_MAX 64u
static D3DKMDT_VIDPN_SOURCE_MODE srcNew[SET_MAX],srcSet[SET_MAX];
static D3DKMDT_VIDPN_TARGET_MODE tgtNew[SET_MAX],tgtSet[SET_MAX];
static unsigned srcCreated,srcCount,srcAssigned,tgtCreated,tgtCount,tgtAssigned;
static int srcInfoRefs,srcSetRefs,tgtInfoRefs,tgtSetRefs,setToken;
static ULONG srcSetId,tgtSetId;
static NTSTATUS SrcCreate(void* h,D3DKMDT_VIDPN_SOURCE_MODE** m)
{(void)h;memset(&srcNew[srcCreated],0,sizeof(srcNew[0]));*m=&srcNew[srcCreated++];srcInfoRefs++;return STATUS_SUCCESS;}
static NTSTATUS SrcAdd(void* h,D3DKMDT_VIDPN_SOURCE_MODE* m){(void)h;srcSet[srcCount++]=*m;srcInfoRefs--;return STATUS_SUCCESS;}
static NTSTATUS SrcRelease(void* h,const D3DKMDT_VIDPN_SOURCE_MODE* m){(void)h;(void)m;srcInfoRefs--;return STATUS_SUCCESS;}
static NTSTATUS SrcFirst(void* h,const D3DKMDT_VIDPN_SOURCE_MODE** m)
{(void)h;*m=srcCount?&srcSet[0]:NULL;if(*m)srcInfoRefs++;return *m?STATUS_SUCCESS:STATUS_GRAPHICS_DATASET_IS_EMPTY;}
static NTSTATUS SrcNext(void* h,const D3DKMDT_VIDPN_SOURCE_MODE* m,const D3DKMDT_VIDPN_SOURCE_MODE** next)
{
    const unsigned i=(unsigned)(m-srcSet)+1u;
    (void)h;*next=i<srcCount?&srcSet[i]:NULL;if(*next)srcInfoRefs++;
    return *next?STATUS_SUCCESS:STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;
}
static const DXGK_VIDPNSOURCEMODESET_INTERFACE srcIface={SrcCreate,SrcAdd,SrcRelease,SrcFirst,SrcNext};
/* MinimumVSyncFreq belongs to the virtual refresh rate of WDDM 2.9. dxgkrnl gives a new mode with a mark in the
   field, and for an adapter with no virtual modes it refuses a mode that names a rate there. */
#define NO_RATE 0xFFFFFFFFu
static NTSTATUS TgtCreate(void* h,D3DKMDT_VIDPN_TARGET_MODE** m)
{
    D3DKMDT_VIDPN_TARGET_MODE* mode=&tgtNew[tgtCreated++];
    (void)h;memset(mode,0,sizeof(*mode));
    mode->MinimumVSyncFreq.Numerator=mode->MinimumVSyncFreq.Denominator=NO_RATE;
    *m=mode;tgtInfoRefs++;return STATUS_SUCCESS;
}
static NTSTATUS TgtAdd(void* h,D3DKMDT_VIDPN_TARGET_MODE* m)
{
    (void)h;
    if(m->MinimumVSyncFreq.Numerator!=NO_RATE || m->MinimumVSyncFreq.Denominator!=NO_RATE)
        return STATUS_GRAPHICS_INVALID_FREQUENCY;
    tgtSet[tgtCount++]=*m;tgtInfoRefs--;return STATUS_SUCCESS;
}
static NTSTATUS TgtRelease(void* h,const D3DKMDT_VIDPN_TARGET_MODE* m){(void)h;(void)m;tgtInfoRefs--;return STATUS_SUCCESS;}
static NTSTATUS TgtFirst(void* h,const D3DKMDT_VIDPN_TARGET_MODE** m)
{(void)h;*m=tgtCount?&tgtSet[0]:NULL;if(*m)tgtInfoRefs++;return *m?STATUS_SUCCESS:STATUS_GRAPHICS_DATASET_IS_EMPTY;}
static NTSTATUS TgtNext(void* h,const D3DKMDT_VIDPN_TARGET_MODE* m,const D3DKMDT_VIDPN_TARGET_MODE** next)
{
    const unsigned i=(unsigned)(m-tgtSet)+1u;
    (void)h;*next=i<tgtCount?&tgtSet[i]:NULL;if(*next)tgtInfoRefs++;
    return *next?STATUS_SUCCESS:STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;
}
static const DXGK_VIDPNTARGETMODESET_INTERFACE tgtIface={TgtCreate,TgtAdd,TgtRelease,TgtFirst,TgtNext};
static NTSTATUS VpNewSource(void* h,ULONG id,void** set,const DXGK_VIDPNSOURCEMODESET_INTERFACE** iface)
{(void)h;srcSetId=id;srcCreated=srcCount=0;*set=&setToken;*iface=&srcIface;srcSetRefs++;return STATUS_SUCCESS;}
static NTSTATUS VpAssignSource(void* h,ULONG id,void* set){(void)h;(void)set;srcSetId=id;srcAssigned++;srcSetRefs--;return STATUS_SUCCESS;}
static NTSTATUS VpAcquireSource(void* h,ULONG id,void** set,const DXGK_VIDPNSOURCEMODESET_INTERFACE** iface)
{(void)h;srcSetId=id;*set=&setToken;*iface=&srcIface;srcSetRefs++;return STATUS_SUCCESS;}
static NTSTATUS VpReleaseSource(void* h,void* set){(void)h;(void)set;srcSetRefs--;return STATUS_SUCCESS;}
static NTSTATUS VpNewTarget(void* h,ULONG id,void** set,const DXGK_VIDPNTARGETMODESET_INTERFACE** iface)
{(void)h;tgtSetId=id;tgtCreated=tgtCount=0;*set=&setToken;*iface=&tgtIface;tgtSetRefs++;return STATUS_SUCCESS;}
static NTSTATUS VpAssignTarget(void* h,ULONG id,void* set){(void)h;(void)set;tgtSetId=id;tgtAssigned++;tgtSetRefs--;return STATUS_SUCCESS;}
static NTSTATUS VpAcquireTarget(void* h,ULONG id,void** set,const DXGK_VIDPNTARGETMODESET_INTERFACE** iface)
{(void)h;tgtSetId=id;*set=&setToken;*iface=&tgtIface;tgtSetRefs++;return STATUS_SUCCESS;}
static NTSTATUS VpReleaseTarget(void* h,void* set){(void)h;(void)set;tgtSetRefs--;return STATUS_SUCCESS;}
static const DXGK_VIDPN_INTERFACE vidpn={VpNewSource,VpAssignSource,VpAcquireSource,VpReleaseSource,
    VpNewTarget,VpAssignTarget,VpAcquireTarget,VpReleaseTarget};
static int Balanced(void){return !srcInfoRefs && !srcSetRefs && !tgtInfoRefs && !tgtSetRefs;}

/* A source mode of a size in a format, with the stride of the primary of that format. */
static void SourceOf(D3DKMDT_VIDPN_SOURCE_MODE* m,const BC250_TARGET_TIMING* t,ULONG format)
{
    memset(m,0,sizeof(*m));
    m->Type=D3DKMDT_RMT_GRAPHICS;
    m->Format.Graphics.PrimSurfSize.cx=t->HActive;m->Format.Graphics.PrimSurfSize.cy=t->VActive;
    m->Format.Graphics.VisibleRegionSize=m->Format.Graphics.PrimSurfSize;
    m->Format.Graphics.PixelFormat=format;
    m->Format.Graphics.Stride=Bc250SourceModePrimaryStride(format,t->HActive);
}
/* The count of the source modes of a size in the set of the last offer. Each of them must be complete. */
static unsigned OfferedOfSize(const BC250_TARGET_TIMING* t)
{
    unsigned i,n=0;
    for(i=0;i<srcCount;i++) {
        const D3DKMDT_VIDPN_SOURCE_MODE* m=&srcSet[i];
        if(m->Format.Graphics.PrimSurfSize.cx!=t->HActive || m->Format.Graphics.PrimSurfSize.cy!=t->VActive)continue;
        CHECK(m->Type==D3DKMDT_RMT_GRAPHICS && m->Format.Graphics.VisibleRegionSize.cx==t->HActive &&
              m->Format.Graphics.VisibleRegionSize.cy==t->VActive &&
              m->Format.Graphics.Stride==Bc250SourceModePrimaryStride(m->Format.Graphics.PixelFormat,t->HActive) &&
              m->Format.Graphics.Stride && m->Format.Graphics.ColorBasis==D3DKMDT_CB_SCRGB &&
              m->Format.Graphics.PixelValueAccessMode==D3DKMDT_PVAM_DIRECT);
        n++;
    }
    return n;
}
static int OfferedFormat(const BC250_TARGET_TIMING* t,ULONG format)
{
    unsigned i;
    for(i=0;i<srcCount;i++)
        if(srcSet[i].Format.Graphics.PrimSurfSize.cx==t->HActive && srcSet[i].Format.Graphics.PrimSurfSize.cy==t->VActive &&
           srcSet[i].Format.Graphics.PixelFormat==format)return 1;
    return 0;
}
/* Nonzero when the target set of the last offer has the signal of a timing. */
static int OfferedTarget(const BC250_TARGET_TIMING* t)
{
    unsigned i;
    for(i=0;i<tgtCount;i++)if(ConnectorSignalMatches(&tgtSet[i].VideoSignalInfo,t))return 1;
    return 0;
}

/* BD-407: the plan classes of each target of the sink. A source mode in a format other than the firmware's needs
   a plan of its class for the target, and not only for the start. The 32-bit class stands for each class here:
   no format of 8 bytes a pixel is a source mode yet, so the 64-bit class has no format to give. The discovery
   of today gives the 32-bit class to each target that it keeps; a target with no class is the model of a target
   with no plan of the class of the format. */
static void target_classes(void)
{
    static const struct { ULONG khz,w,hblank,h,vblank; unsigned char plans; } rows[]={
        {148500,1920,280,1080,45,BC250_SOURCE_PLAN_32},     /* 0: 1920x1080 */
        { 74250,1920,280,1080,45,0},                        /* 1: the same size at half the rate, no class */
        { 74250,1280,370, 720,30,0},                        /* 2: 1280x720, no class */
        { 61875,1280,370, 720,30,BC250_SOURCE_PLAN_32},     /* 3: the same size at another rate */
        {241500,2560,160,1440,41,BC250_SOURCE_PLAN_32}      /* 4: 2560x1440 */
    };
    const ULONG ROWS=(ULONG)(sizeof(rows)/sizeof(rows[0]));
    BC250_DEVICE device={0};
    BC250_CONNECTOR_SNAPSHOT s={0};
    const BC250_TARGET_TIMING* t=s.Sink.Targets;
    D3DKMDT_VIDPN_SOURCE_MODE source;
    D3DKMDT_VIDEO_SIGNAL_INFO signal;
    ULONG formats[BC250_SOURCE_MODE_MAX],n0,n32,i;
    ULONGLONG eligible;
    const unsigned begin=checks,bad=failures;
    device.ComposedSourceModes=1;device.DcnPlaneFormats=1;device.FullWddm=1;
    s.Sink.Kind=1;s.Sink.TargetCount=ROWS;
    for(i=0;i<ROWS;i++) {
        BC250_TARGET_TIMING* w=&s.Sink.Targets[i];
        w->PixelClockKhz=rows[i].khz;w->HActive=rows[i].w;w->HBlank=rows[i].hblank;
        w->VActive=rows[i].h;w->VBlank=rows[i].vblank;s.Sink.TargetPlans[i]=rows[i].plans;
    }
    n0=Bc250SourceModeFormats(0,formats,BC250_SOURCE_MODE_MAX);
    n32=Bc250SourceModeFormats(BC250_SOURCE_PLAN_32,formats,BC250_SOURCE_MODE_MAX);
    CHECK(n0==1 && n32==3 && formats[0]==21);

    /* The classes of a target are those of its plans on a start that programs the format, and none on a
       start that keeps the firmware's format. */
    for(i=0;i<ROWS;i++) {
        CHECK(ConnectorTargetPlanned(&device,&s,i)==rows[i].plans);
        device.DcnPlaneFormats=0;CHECK(ConnectorTargetPlanned(&device,&s,i)==0);device.DcnPlaneFormats=1;
        /* The firmware's format is a source mode of each target. Another format needs the class of the target. */
        SourceOf(&source,&t[i],21);CHECK(ConnectorSourceMatches(&device,&s,i,&source));
        SourceOf(&source,&t[i],32);CHECK(ConnectorSourceMatches(&device,&s,i,&source)==(BOOLEAN)(rows[i].plans!=0));
        SourceOf(&source,&t[i],31);CHECK(ConnectorSourceMatches(&device,&s,i,&source)==(BOOLEAN)(rows[i].plans!=0));
    }
    /* The class of another target of the same size does not count. */
    SourceOf(&source,&t[1],32);
    CHECK(ConnectorSourceMatches(&device,&s,0,&source) && !ConnectorSourceMatches(&device,&s,1,&source));

    /* The check and the commit (ConnectorFindTiming): a source mode and a target mode that the target has no
       plan for are not a pair. With no target mode, the search goes to the first target that has the plan. */
    SourceOf(&source,&t[0],32);
    ConnectorSignal(&t[1],&signal);CHECK(!ConnectorFindTiming(&device,&s,&source,&signal));
    ConnectorSignal(&t[0],&signal);CHECK(ConnectorFindTiming(&device,&s,&source,&signal)==&t[0]);
    SourceOf(&source,&t[1],21);
    ConnectorSignal(&t[1],&signal);CHECK(ConnectorFindTiming(&device,&s,&source,&signal)==&t[1]);
    SourceOf(&source,&t[2],32);CHECK(ConnectorFindTiming(&device,&s,&source,NULL)==&t[3]);
    SourceOf(&source,&t[2],21);CHECK(ConnectorFindTiming(&device,&s,&source,NULL)==&t[2]);

    /* The offer of the source modes. A size has the formats of the classes of each of its targets: the size
       of targets 2 and 3 has each format, because target 3 has the plan. One set of modes for one size. */
    CHECK(ConnectorOfferSources(&device,&s,&vidpn,&setToken,NULL,~0ull)==STATUS_SUCCESS && Balanced());
    CHECK(srcAssigned==1 && srcSetId==0 && srcCount==3*n32);
    CHECK(OfferedOfSize(&t[0])==n32 && OfferedOfSize(&t[2])==n32 && OfferedOfSize(&t[4])==n32);
    CHECK(OfferedFormat(&t[0],21) && OfferedFormat(&t[0],32) && OfferedFormat(&t[0],31));
    /* A pinned target mode gives the classes of that target alone. */
    ConnectorSignal(&t[1],&signal);
    CHECK(ConnectorOfferSources(&device,&s,&vidpn,&setToken,&signal,~0ull)==STATUS_SUCCESS && Balanced());
    CHECK(srcCount==n0 && OfferedOfSize(&t[1])==n0 && OfferedFormat(&t[1],21) && !OfferedFormat(&t[1],32));
    ConnectorSignal(&t[3],&signal);
    CHECK(ConnectorOfferSources(&device,&s,&vidpn,&setToken,&signal,~0ull)==STATUS_SUCCESS && Balanced());
    CHECK(srcCount==n32 && OfferedOfSize(&t[3])==n32 && OfferedFormat(&t[3],32));
    /* The eligible targets of a pivot give the classes: two targets with no class, then a size whose first
       target has no class and whose second target has one, then a size with one target of each kind. */
    CHECK(ConnectorOfferSources(&device,&s,&vidpn,&setToken,NULL,(1ull<<1)|(1ull<<2))==STATUS_SUCCESS && Balanced());
    CHECK(srcCount==2*n0 && OfferedOfSize(&t[1])==n0 && OfferedOfSize(&t[2])==n0 && !OfferedFormat(&t[2],32));
    CHECK(ConnectorOfferSources(&device,&s,&vidpn,&setToken,NULL,(1ull<<2)|(1ull<<3))==STATUS_SUCCESS && Balanced());
    CHECK(srcCount==n32 && OfferedOfSize(&t[2])==n32 && OfferedFormat(&t[2],32));
    CHECK(ConnectorOfferSources(&device,&s,&vidpn,&setToken,NULL,(1ull<<0)|(1ull<<1))==STATUS_SUCCESS && Balanced());
    CHECK(srcCount==n32 && OfferedOfSize(&t[0])==n32);
    /* No eligible target: no set for the VidPN. */
    srcAssigned=0;
    CHECK(ConnectorOfferSources(&device,&s,&vidpn,&setToken,NULL,0)==STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE);
    CHECK(Balanced() && !srcAssigned && !srcCount);
    /* A start that keeps the firmware's format: that format alone for each size. */
    device.DcnPlaneFormats=0;
    CHECK(ConnectorOfferSources(&device,&s,&vidpn,&setToken,NULL,~0ull)==STATUS_SUCCESS && Balanced());
    CHECK(srcCount==3*n0 && OfferedOfSize(&t[0])==n0 && OfferedOfSize(&t[2])==n0 && OfferedOfSize(&t[4])==n0);
    device.DcnPlaneFormats=1;

    /* The offer of the target modes for a pinned source mode: the targets of its size that have the plan of
       its format. The first target of the sink is the preferred one. */
    tgtAssigned=0;
    CHECK(ConnectorOfferTargets(&device,&s,&vidpn,&setToken,NULL,~0ull)==STATUS_SUCCESS && Balanced());
    CHECK(tgtAssigned==1 && tgtSetId==BC250_CHILD_UID && tgtCount==ROWS);
    CHECK(tgtSet[0].WireFormatAndPreference.Preference==D3DKMDT_MP_PREFERRED &&
          tgtSet[1].WireFormatAndPreference.Preference==D3DKMDT_MP_NOTPREFERRED &&
          tgtSet[0].WireFormatAndPreference.Rgb==D3DKMDT_BITS_PER_COMPONENT_08);
    SourceOf(&source,&t[0],32);
    CHECK(ConnectorOfferTargets(&device,&s,&vidpn,&setToken,&source,~0ull)==STATUS_SUCCESS && Balanced());
    CHECK(tgtCount==1 && OfferedTarget(&t[0]) && !OfferedTarget(&t[1]));
    SourceOf(&source,&t[0],21);
    CHECK(ConnectorOfferTargets(&device,&s,&vidpn,&setToken,&source,~0ull)==STATUS_SUCCESS && Balanced());
    CHECK(tgtCount==2 && OfferedTarget(&t[0]) && OfferedTarget(&t[1]));
    SourceOf(&source,&t[2],32);
    CHECK(ConnectorOfferTargets(&device,&s,&vidpn,&setToken,&source,~0ull)==STATUS_SUCCESS && Balanced());
    CHECK(tgtCount==1 && OfferedTarget(&t[3]) && !OfferedTarget(&t[2]) &&
          tgtSet[0].WireFormatAndPreference.Preference==D3DKMDT_MP_NOTPREFERRED);
    /* The one eligible target has no plan for the pinned source mode: no set for the VidPN. */
    tgtAssigned=0;
    CHECK(ConnectorOfferTargets(&device,&s,&vidpn,&setToken,&source,1ull<<2)==STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET_MODE);
    CHECK(Balanced() && !tgtAssigned && !tgtCount);

    /* The pivot on the source: the eligible targets of the source modes of the set. */
    srcCount=1;SourceOf(&srcSet[0],&t[0],32);eligible=~0ull;
    CHECK(ConnectorPivotModes(&device,&s,&vidpn,&setToken,1,&eligible)==STATUS_SUCCESS && Balanced() && eligible==1ull);
    SourceOf(&srcSet[0],&t[0],21);
    CHECK(ConnectorPivotModes(&device,&s,&vidpn,&setToken,1,&eligible)==STATUS_SUCCESS && Balanced() && eligible==3ull);
    srcCount=2;SourceOf(&srcSet[0],&t[2],32);SourceOf(&srcSet[1],&t[4],21);
    CHECK(ConnectorPivotModes(&device,&s,&vidpn,&setToken,1,&eligible)==STATUS_SUCCESS && Balanced());
    CHECK(eligible==((1ull<<3)|(1ull<<4)) && srcSetId==0);
    srcCount=0;
    CHECK(ConnectorPivotModes(&device,&s,&vidpn,&setToken,1,&eligible)==STATUS_SUCCESS && Balanced() && !eligible);
    /* The pivot on the target reads no class: the eligible targets are those of the signals of the set. */
    tgtCount=2;memset(tgtSet,0,2*sizeof(tgtSet[0]));
    ConnectorSignal(&t[1],&tgtSet[0].VideoSignalInfo);ConnectorSignal(&t[4],&tgtSet[1].VideoSignalInfo);
    CHECK(ConnectorPivotModes(&device,&s,&vidpn,&setToken,0,&eligible)==STATUS_SUCCESS && Balanced());
    CHECK(eligible==((1ull<<1)|(1ull<<4)) && tgtSetId==BC250_CHILD_UID);
    printf("target classes: %u checks, %u failures\n",checks-begin,failures-bad);
}

/* A monitor with variable refresh, 48 Hz to 100 Hz over HDMI. */
static void VariableRefreshSink(BC250_SINK* sink)
{
    sink->Kind=BC250_SINK_HDMI;sink->Info.Reason=BC250_EDID_OK;sink->Info.Hdmi=1;
    sink->Info.HasFreeSync=1;sink->Info.FreeSyncMinHz=48;sink->Info.FreeSyncMaxHz=100;
}

/* The modes of such a monitor go to the VidPN as the modes of each other monitor do, the one with a range of rates
   (100 Hz) and the one without (50 Hz). Only the lab flavour opens variable refresh, so only there can this test see a
   rate that the driver writes. */
static void variable_refresh_modes(void)
{
    static const struct { ULONG khz,hblank,vblank; } rows[]={ {228800,160,20}, {148500,720,45} };
    BC250_DEVICE device={0};
    BC250_CONNECTOR_SNAPSHOT s={0};
    BC250_VRR_RANGE range;
    ULONG i;
    const unsigned begin=checks,bad=failures;
    device.FullWddm=1;device.PciId=0x13FE1002ul;device.DcnCaps=Bc250DcnCapsForPciId(device.PciId);
    device.WddmLevel=BC250_WDDM_LEVEL_2_9; /* the level of a virtual refresh rate: a write behind it must show too */
    VariableRefreshSink(&s.Sink);
    s.Sink.TargetCount=(ULONG)(sizeof(rows)/sizeof(rows[0]));
    for(i=0;i<s.Sink.TargetCount;i++) {
        BC250_TARGET_TIMING* w=&s.Sink.Targets[i];
        w->PixelClockKhz=rows[i].khz;w->HActive=1920;w->HBlank=rows[i].hblank;w->VActive=1080;w->VBlank=rows[i].vblank;
        w->HSyncWidth=32;w->VSyncWidth=5;
    }
    CHECK(device.DcnCaps!=NULL);
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    CHECK(Bc250DcnCapsVrr(device.DcnCaps));
#else
    CHECK(!Bc250DcnCapsVrr(device.DcnCaps));
#endif
    CHECK(Bc250VrrComputeRange(&s.Sink,&s.Sink.Targets[0],BC250_VRR_OPTC2_MAX_VTOTAL,&range) &&
          range.MinRefreshUhz==48000000u && range.MaxRefreshUhz==100000000u);
    CHECK(!Bc250VrrComputeRange(&s.Sink,&s.Sink.Targets[1],BC250_VRR_OPTC2_MAX_VTOTAL,&range));
    tgtAssigned=0;
    CHECK(ConnectorOfferTargets(&device,&s,&vidpn,&setToken,NULL,~0ull)==STATUS_SUCCESS && Balanced());
    CHECK(tgtAssigned==1 && tgtCount==2 && OfferedTarget(&s.Sink.Targets[0]) && OfferedTarget(&s.Sink.Targets[1]));
    printf("variable refresh modes: %u checks, %u failures\n",checks-begin,failures-bad);
}

/* The link capabilities of the monitor, the place where the driver announces variable refresh and HDR10. The release
   flavour announces none. In the lab flavour the monitor decides, and variable refresh needs WDDM 2.9 too. */
#define LINK_HDR 0x6u
#define LINK_VRR 0x800u
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
#define LINK_ADMITTED 0xFFFFFFFFu
#else
#define LINK_ADMITTED 0u
#endif
static NTSTATUS LinkInfo(BC250_DEVICE* device,UINT* capabilities)
{
    DXGKARG_UPDATEMONITORLINKINFO a;
    NTSTATUS status;
    memset(&a,0xFF,sizeof(a));a.VideoPresentTargetId=BC250_CHILD_UID;
    status=Bc250UpdateMonitorLinkInfo(device,&a);
    *capabilities=a.MonitorLinkInfo.Capabilities.Value;
    CHECK(!linkRefs && (status!=STATUS_SUCCESS || (!a.MonitorLinkInfo.DitheringSupport.Value[0] &&
                                                   !a.MonitorLinkInfo.DitheringSupport.Value[1])));
    return status;
}
static void monitor_link(void)
{
    static const struct { ULONG level; int range,hdr; UINT want; } rows[]={
        { BC250_WDDM_LEVEL_2_9,1,0,LINK_VRR }, { BC250_WDDM_LEVEL_2_9,1,1,LINK_VRR|LINK_HDR },
        { BC250_WDDM_LEVEL_2_9,0,0,0 },        { BC250_WDDM_LEVEL_2_9,0,1,LINK_HDR },
        { BC250_WDDM_LEVEL_2_8,1,0,0 },        { BC250_WDDM_LEVEL_2_8,1,1,LINK_HDR },
        { BC250_WDDM_LEVEL_2_0,1,0,0 },
    };
    BC250_DEVICE device={0};
    BC250_CONNECTOR_SNAPSHOT with={0},without={0};
    DXGKARG_UPDATEMONITORLINKINFO other={0};
    UINT value;
    unsigned i;
    const unsigned begin=checks,bad=failures;
    device.DcnCaps=Bc250DcnCapsForPciId(0x13FE1002ul);device.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;
    VariableRefreshSink(&with.Sink);VariableRefreshSink(&without.Sink);without.Sink.Info.HasFreeSync=0;
    linkEnabled=1;hdrPcon=!!Bc250DcnCapsPcon(device.DcnCaps);
    for(i=0;i<sizeof(rows)/sizeof(rows[0]);i++) {
        device.WddmLevel=rows[i].level;hdrSink=rows[i].hdr;linkSnapshot=rows[i].range?&with:&without;
        CHECK(LinkInfo(&device,&value)==STATUS_SUCCESS && value==(rows[i].want & LINK_ADMITTED));
    }
    /* The best monitor and the highest level from here on: each case takes one other condition away. */
    device.WddmLevel=BC250_WDDM_LEVEL_2_9;hdrSink=1;linkSnapshot=&with;
    linkEnabled=0;CHECK(LinkInfo(&device,&value)==STATUS_SUCCESS && value==0);linkEnabled=1;
    linkSnapshot=NULL;CHECK(LinkInfo(&device,&value)==STATUS_SUCCESS && value==0);linkSnapshot=&with;
    device.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_3_1_4;CHECK(LinkInfo(&device,&value)==STATUS_SUCCESS && value==0);
    device.DisplayBackend=BC250_DISPLAY_BACKEND_NONE;CHECK(LinkInfo(&device,&value)==STATUS_NOT_SUPPORTED);
    device.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;
    other.VideoPresentTargetId=BC250_CHILD_UID+1u;
    CHECK(Bc250UpdateMonitorLinkInfo(&device,&other)==STATUS_INVALID_PARAMETER && !linkRefs);
    CHECK(Bc250UpdateMonitorLinkInfo(&device,NULL)==STATUS_INVALID_PARAMETER);
    CHECK(Bc250UpdateMonitorLinkInfo(NULL,&other)==STATUS_INVALID_PARAMETER);
    hdrSink=0;linkSnapshot=NULL;linkEnabled=0;
    printf("monitor link: %u checks, %u failures\n",checks-begin,failures-bad);
}

static void target_color_gamma_link(void)
{
    const BC250_DCN_CAPS* dcn201 = Bc250DcnCapsForPciId(0x13FE1002ul);
    BC250_DEVICE device = {0};
    BC250_CONNECTOR_SNAPSHOT with = {0};
    DXGKARG_UPDATEMONITORLINKINFO linkArg;
    DXGKARG_SETTARGETADJUSTEDCOLORIMETRY2 col0 = {0}, col1 = {0}, colBad = {0};
    DXGKARG_SETTARGETGAMMA gamma = {0};
    const unsigned begin = checks, bad = failures;

    /* Shared child index helper in display_backend.h. */
    CHECK(Bc250DisplayChildIndex(BC250_DISPLAY_BACKEND_NONE, dcn201, BC250_DISPLAY_FIRST_UID) == -1);
    CHECK(!Bc250DisplayHasChild(BC250_DISPLAY_BACKEND_NONE, dcn201, BC250_DISPLAY_FIRST_UID));
    CHECK(Bc250DisplayChildIndex(BC250_DISPLAY_BACKEND_DCN_2_01, NULL, BC250_DISPLAY_FIRST_UID) == -1);
    CHECK(Bc250DisplayChildIndex(BC250_DISPLAY_BACKEND_DCN_2_01, dcn201, BC250_DISPLAY_FIRST_UID) == 0);
    CHECK(Bc250DisplayHasChild(BC250_DISPLAY_BACKEND_DCN_2_01, dcn201, BC250_DISPLAY_FIRST_UID));
    CHECK(Bc250DisplayChildIndex(BC250_DISPLAY_BACKEND_DCN_2_01, dcn201, BC250_DISPLAY_FIRST_UID + 1u) == -1);
    CHECK(!Bc250DisplayHasChild(BC250_DISPLAY_BACKEND_DCN_2_01, dcn201, BC250_DISPLAY_FIRST_UID + 1u));
    /* DCN 3.1.4 starts with two Windows children: the internal panel and the external route. */
    CHECK(Bc250DisplayChildIndex(BC250_DISPLAY_BACKEND_DCN_3_1_4, NULL, BC250_DISPLAY_FIRST_UID) == 0);
    CHECK(Bc250DisplayChildIndex(BC250_DISPLAY_BACKEND_DCN_3_1_4, NULL, BC250_DISPLAY_FIRST_UID + 1u) == 1);
    CHECK(Bc250DisplayChildIndex(BC250_DISPLAY_BACKEND_DCN_3_1_4, NULL, BC250_DISPLAY_FIRST_UID + 2u) == -1);
    CHECK(Bc250DisplayHasChild(BC250_DISPLAY_BACKEND_DCN_3_1_4, NULL, BC250_DISPLAY_FIRST_UID + 1u));
    CHECK(!Bc250DisplayHasChild(BC250_DISPLAY_BACKEND_DCN_3_1_4, NULL, BC250_DISPLAY_FIRST_UID + 2u));
    CHECK(Bc250DisplayChildIndexForCount(0u, BC250_DISPLAY_FIRST_UID) == -1);
    CHECK(Bc250DisplayChildIndexForCount(2u, BC250_DISPLAY_FIRST_UID - 1u) == -1);
    CHECK(Bc250DisplayChildIndexForCount(2u, BC250_DISPLAY_FIRST_UID) == 0);
    CHECK(Bc250DisplayChildIndexForCount(2u, BC250_DISPLAY_FIRST_UID + 1u) == 1);
    CHECK(Bc250DisplayChildIndexForCount(2u, BC250_DISPLAY_FIRST_UID + 2u) == -1);
    CHECK(Bc250DisplayChildIndexForCount(2u, 0xFFFFFFFFul) == -1);
    CHECK(Bc250DisplayChildIndexForCount(6u, BC250_DISPLAY_FIRST_UID + 3u) == 3);
    CHECK(Bc250DisplayChildIndexForCount(6u, BC250_DISPLAY_FIRST_UID + 4u) == -1);

    /* Multi-target policy with two active children: target 0 vs target 1 isolation. */
    device.DcnCaps = dcn201;
    device.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_2_01;
    device.WddmLevel = BC250_WDDM_LEVEL_2_9;
    VariableRefreshSink(&with.Sink);
    linkEnabled = 1;
    hdrPcon = !!Bc250DcnCapsPcon(device.DcnCaps);
    hdrSink = 1;
    linkSnapshot = &with;
    testChildCount = 2u;

    /* Target 0 reports snapshot caps; target 1 returns zeroed STATUS_SUCCESS (no target-0 bleed). */
    memset(&linkArg, 0xFF, sizeof(linkArg));
    linkArg.VideoPresentTargetId = BC250_CHILD_UID;
    CHECK(Bc250UpdateMonitorLinkInfo(&device, &linkArg) == STATUS_SUCCESS &&
          linkArg.MonitorLinkInfo.Capabilities.Value == ((LINK_VRR | LINK_HDR) & LINK_ADMITTED) && !linkRefs);
    memset(&linkArg, 0xFF, sizeof(linkArg));
    linkArg.VideoPresentTargetId = BC250_CHILD_UID + 1u;
    CHECK(Bc250UpdateMonitorLinkInfo(&device, &linkArg) == STATUS_SUCCESS &&
          linkArg.MonitorLinkInfo.Capabilities.Value == 0u &&
          linkArg.MonitorLinkInfo.DitheringSupport.Value[0] == 0u &&
          linkArg.MonitorLinkInfo.DitheringSupport.Value[1] == 0u && !linkRefs);
    memset(&linkArg, 0, sizeof(linkArg));
    linkArg.VideoPresentTargetId = BC250_CHILD_UID + 2u;
    CHECK(Bc250UpdateMonitorLinkInfo(&device, &linkArg) == STATUS_INVALID_PARAMETER && !linkRefs);
    linkArg.VideoPresentTargetId = BC250_CHILD_UID - 1u;
    CHECK(Bc250UpdateMonitorLinkInfo(&device, &linkArg) == STATUS_INVALID_PARAMETER && !linkRefs);
    linkArg.VideoPresentTargetId = 0u;
    CHECK(Bc250UpdateMonitorLinkInfo(&device, &linkArg) == STATUS_INVALID_PARAMETER && !linkRefs);

    /* Colorimetry isolation across TargetColor[0] and TargetColor[1]. */
    col0.TargetId = BC250_CHILD_UID;
    col0.AdjustedColorimetry.MaxLuminance = 1000u;
    col0.AdjustedColorimetry.MinLuminance = 5u;
    col0.SdrWhiteLevel = 240u;
    CHECK(Bc250SetTargetAdjustedColorimetry2(&device, &col0) == STATUS_SUCCESS);
    CHECK(device.TargetColor[0].AdjustedColorimetry.MaxLuminance == 1000u &&
          device.TargetColor[0].SdrWhiteLevel == 240u);
    CHECK(device.TargetColor[1].AdjustedColorimetry.MaxLuminance == 0u &&
          device.TargetColor[1].SdrWhiteLevel == 0u);

    col1.TargetId = BC250_CHILD_UID + 1u;
    col1.AdjustedColorimetry.MaxLuminance = 400u;
    col1.AdjustedColorimetry.MinLuminance = 20u;
    col1.SdrWhiteLevel = 160u;
    CHECK(Bc250SetTargetAdjustedColorimetry2(&device, &col1) == STATUS_SUCCESS);
    CHECK(device.TargetColor[1].AdjustedColorimetry.MaxLuminance == 400u &&
          device.TargetColor[1].SdrWhiteLevel == 160u);
    CHECK(device.TargetColor[0].AdjustedColorimetry.MaxLuminance == 1000u &&
          device.TargetColor[0].AdjustedColorimetry.MinLuminance == 5u &&
          device.TargetColor[0].SdrWhiteLevel == 240u);

    colBad.TargetId = BC250_CHILD_UID + 2u;
    colBad.AdjustedColorimetry.MaxLuminance = 999u;
    colBad.SdrWhiteLevel = 500u;
    CHECK(Bc250SetTargetAdjustedColorimetry2(&device, &colBad) == STATUS_INVALID_PARAMETER);
    CHECK(device.TargetColor[0].SdrWhiteLevel == 240u && device.TargetColor[1].SdrWhiteLevel == 160u &&
          device.TargetColor[2].SdrWhiteLevel == 0u && device.TargetColor[3].SdrWhiteLevel == 0u);
    CHECK(Bc250SetTargetAdjustedColorimetry2(NULL, &col0) == STATUS_INVALID_PARAMETER);
    CHECK(Bc250SetTargetAdjustedColorimetry2(&device, NULL) == STATUS_INVALID_PARAMETER);
    device.DisplayBackend = BC250_DISPLAY_BACKEND_NONE;
    CHECK(Bc250SetTargetAdjustedColorimetry2(&device, &col0) == STATUS_NOT_SUPPORTED);
    device.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_2_01;

    /* Gamma: valid targets accept default/uninit and refuse custom LUT; invalid target fails with INVALID_PARAMETER. */
    gamma.TargetId = BC250_CHILD_UID;
    gamma.GammaRamp.Type = D3DDDI_GAMMARAMP_DEFAULT;
    CHECK(Bc250SetTargetGamma(&device, &gamma) == STATUS_SUCCESS);
    gamma.GammaRamp.Type = D3DDDI_GAMMARAMP_UNINITIALIZED;
    CHECK(Bc250SetTargetGamma(&device, &gamma) == STATUS_SUCCESS);
    gamma.GammaRamp.Type = D3DDDI_GAMMARAMP_RGB256x3x16;
    CHECK(Bc250SetTargetGamma(&device, &gamma) == STATUS_NOT_SUPPORTED);

    gamma.TargetId = BC250_CHILD_UID + 1u;
    gamma.GammaRamp.Type = D3DDDI_GAMMARAMP_DEFAULT;
    CHECK(Bc250SetTargetGamma(&device, &gamma) == STATUS_SUCCESS);
    gamma.GammaRamp.Type = D3DDDI_GAMMARAMP_UNINITIALIZED;
    CHECK(Bc250SetTargetGamma(&device, &gamma) == STATUS_SUCCESS);
    gamma.GammaRamp.Type = D3DDDI_GAMMARAMP_RGB256x3x16;
    CHECK(Bc250SetTargetGamma(&device, &gamma) == STATUS_NOT_SUPPORTED);

    gamma.GammaRamp.Type = D3DDDI_GAMMARAMP_DEFAULT;
    gamma.TargetId = BC250_CHILD_UID + 2u;
    CHECK(Bc250SetTargetGamma(&device, &gamma) == STATUS_INVALID_PARAMETER);
    gamma.TargetId = BC250_CHILD_UID - 1u;
    CHECK(Bc250SetTargetGamma(&device, &gamma) == STATUS_INVALID_PARAMETER);
    gamma.TargetId = 0u;
    CHECK(Bc250SetTargetGamma(&device, &gamma) == STATUS_INVALID_PARAMETER);
    CHECK(Bc250SetTargetGamma(NULL, &gamma) == STATUS_INVALID_PARAMETER);
    CHECK(Bc250SetTargetGamma(&device, NULL) == STATUS_INVALID_PARAMETER);
    device.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
    gamma.TargetId = BC250_CHILD_UID + 1u;
    gamma.GammaRamp.Type = D3DDDI_GAMMARAMP_RGB256x3x16;
    CHECK(Bc250SetTargetGamma(&device, &gamma) == STATUS_SUCCESS);
    gamma.TargetId = BC250_CHILD_UID + 2u;
    CHECK(Bc250SetTargetGamma(&device, &gamma) == STATUS_INVALID_PARAMETER);
    device.DisplayBackend = BC250_DISPLAY_BACKEND_NONE;
    gamma.TargetId = BC250_CHILD_UID;
    CHECK(Bc250SetTargetGamma(&device, &gamma) == STATUS_NOT_SUPPORTED);

    testChildCount = 0u;
    hdrSink = 0; linkSnapshot = NULL; linkEnabled = 0;
    printf("target color/gamma/link: %u checks, %u failures\n", checks - begin, failures - bad);
}

int main(void)
{
    BC250_DEVICE device = {0};
    BC250_CONNECTOR_SNAPSHOT snapshot = {0};
    BC250_TARGET_TIMING *t = &snapshot.Sink.Targets[0];
    D3DKMDT_VIDEO_SIGNAL_INFO signal,bad;
    D3DKMDT_VIDPN_SOURCE_MODE source = {0};
    D3DKMDT_VIDPN_PRESENT_PATH path = {0};
    ULONG formats[BC250_SOURCE_MODE_MAX];
    snapshot.Sink.Kind = 1; snapshot.Sink.TargetCount = 2;
    t->PixelClockKhz = 148500; t->HActive = 1920; t->HBlank = 280;
    t->VActive = 1080; t->VBlank = 45;
    snapshot.Sink.Targets[1] = *t;
    snapshot.Sink.Targets[1].PixelClockKhz = 74250;
    /* The discovery gives the 32-bit class to each target that it keeps (connector_link.c ConnectorLinkPrepare). */
    snapshot.Sink.TargetPlans[0] = snapshot.Sink.TargetPlans[1] = BC250_SOURCE_PLAN_32;
    ConnectorSignal(t,&signal);
    CHECK(signal.PixelRate == 148500000 && signal.TotalSize.cx == 2200 && signal.TotalSize.cy == 1125);
    CHECK(ConnectorSignalMatches(&signal,t));
    bad = signal; bad.VSyncFreq.Numerator = 60; bad.VSyncFreq.Denominator = 1;
    CHECK(ConnectorSignalMatches(&bad,t));
    bad.PixelRate++; CHECK(!ConnectorSignalMatches(&bad,t));
    bad = signal; bad.TotalSize.cx++; CHECK(!ConnectorSignalMatches(&bad,t));
    bad = signal; bad.HSyncFreq.Denominator = 0; CHECK(!ConnectorSignalMatches(&bad,t));
    bad = signal; bad.ScanLineOrdering = 2; CHECK(!ConnectorSignalMatches(&bad,t));
    bad = signal; bad.VSyncFreq.Numerator++; CHECK(!ConnectorSignalMatches(&bad,t));
    CHECK(Bc250SourceModeFormats(0,formats,BC250_SOURCE_MODE_MAX) != 0);
    source.Type = D3DKMDT_RMT_GRAPHICS;
    source.Format.Graphics.PrimSurfSize = signal.ActiveSize;
    source.Format.Graphics.VisibleRegionSize = signal.ActiveSize;
    source.Format.Graphics.PixelFormat = formats[0];
    source.Format.Graphics.Stride = 7680;
    CHECK(ConnectorSourceMatches(&device,&snapshot,0,&source));
    source.Format.Graphics.PrimSurfSize.cx--; CHECK(!ConnectorSourceMatches(&device,&snapshot,0,&source));
    source.Format.Graphics.PrimSurfSize.cx++;
    source.Format.Graphics.VisibleRegionSize.cy--; CHECK(!ConnectorSourceMatches(&device,&snapshot,0,&source));
    source.Format.Graphics.VisibleRegionSize.cy++;
    source.Format.Graphics.Stride++; CHECK(!ConnectorSourceMatches(&device,&snapshot,0,&source));
    source.Format.Graphics.Stride--;
    source.Format.Graphics.PixelFormat = 0; CHECK(!ConnectorSourceMatches(&device,&snapshot,0,&source));
    source.Format.Graphics.PixelFormat = formats[0];
    CHECK(ConnectorFindTiming(&device,&snapshot,&source,&signal) == t);
    ConnectorSignal(&snapshot.Sink.Targets[1],&bad);
    CHECK(ConnectorFindTiming(&device,&snapshot,&source,&bad) == &snapshot.Sink.Targets[1]);
    snapshot.Sink.Kind = BC250_SINK_NONE; CHECK(!ConnectorFindTiming(&device,&snapshot,NULL,NULL));
    snapshot.Sink.Kind = 1; snapshot.Sink.TargetCount = BC250_EDID_MAX_MODES+1;
    CHECK(!ConnectorFindTiming(&device,&snapshot,NULL,NULL));
    snapshot.Sink.TargetCount = 0; CHECK(!ConnectorFindTiming(&device,&snapshot,NULL,NULL));
    path.VidPnTargetId = BC250_CHILD_UID;
    path.ContentTransformation.Rotation = D3DKMDT_VPPR_IDENTITY;
    path.ContentTransformation.Scaling = D3DKMDT_VPPS_IDENTITY;
    device.FullWddm = 1;
    CHECK(ConnectorPathValid(&device,&path));
    path.VidPnTargetId++; CHECK(!ConnectorPathValid(&device,&path)); path.VidPnTargetId--;
    /* BD-247: the three rotations on the full table, no offset, and the identity alone on the display-only one. */
    path.ContentTransformation.Rotation = 2; CHECK(ConnectorPathValid(&device,&path));
    path.ContentTransformation.Rotation = 3; CHECK(ConnectorPathValid(&device,&path));
    path.ContentTransformation.Rotation = 4; CHECK(ConnectorPathValid(&device,&path));
    path.ContentTransformation.Rotation = 5; CHECK(!ConnectorPathValid(&device,&path));
    path.ContentTransformation.Rotation = 14; CHECK(!ConnectorPathValid(&device,&path));
    path.ContentTransformation.Rotation = D3DKMDT_VPPR_UNPINNED; CHECK(ConnectorPathValid(&device,&path));
    device.FullWddm = 0;
    path.ContentTransformation.Rotation = 2; CHECK(!ConnectorPathValid(&device,&path));
    device.FullWddm = 1;
    path.ContentTransformation.Rotation = D3DKMDT_VPPR_IDENTITY;
    path.ContentTransformation.Scaling = 2; CHECK(!ConnectorPathValid(&device,&path));
    path.ContentTransformation.Scaling = D3DKMDT_VPPS_UNPINNED; CHECK(ConnectorPathValid(&device,&path));
    path.VisibleFromActiveBROffset.cx = 1; CHECK(!ConnectorPathValid(&device,&path));
    /* BD-407: the connector route admits a source format only when the flip of this start programs it. The
       firmware's format (21) passes on each start. A8B8G8R8 (32) and A2B10G10R10 (31) need the composed list
       and the decoded firmware format. A16B16G16R16F (113) has no stride, so it has no mode on any start. */
    {
        static const ULONG other[] = { 32, 31 };
        unsigned composed, decoded, k;
        snapshot.Sink.Kind = 1; snapshot.Sink.TargetCount = 2;
        for (composed = 0; composed <= 1; composed++) for (decoded = 0; decoded <= 1; decoded++) {
            device.ComposedSourceModes = (int)composed; device.DcnPlaneFormats = (int)decoded;
            source.Format.Graphics.PixelFormat = 21; source.Format.Graphics.Stride = 7680;
            CHECK(DisplaySourcePlanned(&device) == Bc250SourcePlanClasses((int)composed,(int)decoded,0));
            CHECK(ConnectorSourceMatches(&device,&snapshot,0,&source));
            for (k = 0; k < 2; k++) {
                source.Format.Graphics.PixelFormat = other[k];
                CHECK(ConnectorSourceMatches(&device,&snapshot,0,&source) == (BOOLEAN)(composed && decoded));
                CHECK((ConnectorFindTiming(&device,&snapshot,&source,&signal) == t) == (composed && decoded));
            }
            source.Format.Graphics.PixelFormat = 113; source.Format.Graphics.Stride = 15360;
            CHECK(!ConnectorSourceMatches(&device,&snapshot,0,&source));
        }
        /* The fixed inherited pipe closes the rule too. No start of the connector route has it (connector.c
           ConnectorNeedsInherited), so this row holds the helper to the rule and not to the route. */
        device.ComposedSourceModes = 1; device.DcnPlaneFormats = 1; device.Modeset.InheritedFixed = 1;
        source.Format.Graphics.PixelFormat = 32; source.Format.Graphics.Stride = 7680;
        CHECK(DisplaySourcePlanned(&device) == 0 && !ConnectorSourceMatches(&device,&snapshot,0,&source));
        device.Modeset.InheritedFixed = 0;
        CHECK(DisplaySourcePlanned(&device) == BC250_SOURCE_PLAN_32 && ConnectorSourceMatches(&device,&snapshot,0,&source));
    }
    target_classes();
    variable_refresh_modes();
    monitor_link();
    target_color_gamma_link();
    printf("connector modes: %u checks, %u failures\n",checks,failures);
    return failures ? 1 : 0;
}
