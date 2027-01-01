/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The commit of the display path on the connector route, through the DDI entry. The functions of display.c
// are the actual text (run_connector_commit.ps1 extracts them). The stubs are below the two seams of the
// route: the VidPN interface of dxgkrnl and the link commit.
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stddef.h>
#include "display_lifecycle.h"
typedef unsigned long ULONG;
typedef long LONG;
typedef unsigned int UINT;
typedef unsigned long long ULONGLONG;
typedef size_t SIZE_T;
typedef unsigned char BOOLEAN;
typedef long NTSTATUS;
typedef void* HANDLE;
typedef void* D3DKMDT_HVIDPN;
typedef void* D3DKMDT_HVIDPNTOPOLOGY;
typedef void* D3DKMDT_HVIDPNSOURCEMODESET;
typedef void* D3DKMDT_HVIDPNTARGETMODESET;
typedef unsigned long D3DDDI_VIDEO_PRESENT_SOURCE_ID;
typedef unsigned long D3DDDI_VIDEO_PRESENT_TARGET_ID;
typedef unsigned int D3DKMDT_VIDPN_PRESENT_PATH_SCALING;
#define TRUE 1
#define FALSE 0
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define RtlZeroMemory(p,n) memset((p),0,(n))
#define InterlockedIncrement(p) (++*(p))
static LONG InterlockedExchange(volatile LONG* p, LONG v) { LONG old = *p; *p = v; return old; }
/* The values of the status names are not the values of ntstatus.h. Only the sign has a meaning here. */
#define STATUS_SUCCESS 0L
#define STATUS_GRAPHICS_MODE_NOT_PINNED 1L
#define STATUS_INVALID_PARAMETER (-2L)
#define STATUS_GRAPHICS_PATH_NOT_IN_TOPOLOGY ((NTSTATUS)0xC01E0327L)
#define STATUS_GRAPHICS_PATH_CONTENT_GEOMETRY_TRANSFORMATION_NOT_SUPPORTED ((NTSTATUS)0xC01E0346L)
#define STATUS_ACCESS_DENIED (-3L)
#define STATUS_DEVICE_BUSY (-4L)
#define STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED (-5L)
#define STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE (-6L)
#define STATUS_GRAPHICS_INVALID_VIDPN (-7L)
#define STATUS_UNSUCCESSFUL (-8L)
#define STATUS_NOT_SUPPORTED (-9L)
/* d3dkmdt.h and d3dukmdt.h of the kit 10.0.26100.0. */
#define D3DKMDT_VSS_OTHER 255u
#define D3DDDI_VSSLO_PROGRESSIVE 1u
#define D3DKMDT_VPPR_IDENTITY 1u
#define D3DKMDT_VPPR_ROTATE90 2u
#define D3DKMDT_VPPR_UNPINNED 254u
#define D3DKMDT_VPPS_UNINITIALIZED 0u
#define D3DKMDT_VPPS_IDENTITY 1u
#define D3DKMDT_VPPS_CENTERED 2u
#define D3DKMDT_VPPS_STRETCHED 3u
#define D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX 4u
#define D3DKMDT_VPPS_CUSTOM 5u
#define D3DKMDT_VPPS_UNPINNED 254u
#define D3DKMDT_VPPS_NOTSPECIFIED 255u
#define D3DKMDT_RMT_GRAPHICS 1u
#define D3DKMDT_EPT_VIDPNSOURCE 1u
#define D3DKMDT_EPT_VIDPNTARGET 2u
#define D3DKMDT_EPT_SCALING 3u
#define D3DKMDT_EPT_ROTATION 4u
#define D3DDDI_ID_ALL ((UINT)(~2))
#define DXGK_VIDPN_INTERFACE_VERSION_V1 1
#define StageFirstCommitVidPn 1
#define BC250_CHILD_UID 0x250001u
#define BC250_SINK_NONE 0u
#define BC250_DISPLAY_START_NO_POST 1u
#define D3DDDIFMT_A8R8G8B8 21u
typedef struct { UINT cx,cy; } REGION;
typedef struct { UINT Numerator,Denominator; } RATIONAL;
typedef struct {
    UINT VideoStandard;
    REGION TotalSize,ActiveSize;
    RATIONAL VSyncFreq,HSyncFreq;
    SIZE_T PixelRate;
    UINT ScanLineOrdering;
} D3DKMDT_VIDEO_SIGNAL_INFO;
typedef struct { UINT Identity,Centered,Stretched,AspectRatioCenteredMax,Custom; } SCALING_SUPPORT;
typedef struct { UINT Identity,Rotate90,Rotate180,Rotate270,Offset0,Offset90,Offset180,Offset270; } ROTATION_SUPPORT;
typedef struct {
    UINT VidPnSourceId,VidPnTargetId;
    struct { UINT Scaling; SCALING_SUPPORT ScalingSupport; UINT Rotation; ROTATION_SUPPORT RotationSupport; }
        ContentTransformation;
    REGION VisibleFromActiveTLOffset,VisibleFromActiveBROffset;
} D3DKMDT_VIDPN_PRESENT_PATH;
typedef struct {
    UINT Type;
    struct { struct { REGION PrimSurfSize,VisibleRegionSize; ULONG PixelFormat,Stride; } Graphics; } Format;
} D3DKMDT_VIDPN_SOURCE_MODE;
typedef struct { D3DKMDT_VIDEO_SIGNAL_INFO VideoSignalInfo; } D3DKMDT_VIDPN_TARGET_MODE;
typedef struct { D3DKMDT_HVIDPN hConstrainingVidPn; UINT EnumPivotType;
    struct { ULONG VidPnSourceId,VidPnTargetId; } EnumPivot; } DXGKARG_ENUMVIDPNCOFUNCMODALITY;
#define D3DKMDT_MCC_IGNORE 1
#define D3DKMDT_MCC_ENFORCE 2
#define STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY (-32L)
#define STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET ((NTSTATUS)0x401E0302L)
typedef struct { D3DKMDT_HVIDPN hFunctionalVidPn; ULONG AffectedVidPnSourceId,MonitorConnectivityChecks;
    struct { unsigned PathPowerTransition,PathPoweredOff; } Flags; } DXGKARG_COMMITVIDPN;
typedef struct {
    NTSTATUS (*pfnAcquirePinnedModeInfo)(void*,const D3DKMDT_VIDPN_SOURCE_MODE**);
    NTSTATUS (*pfnReleaseModeInfo)(void*,const D3DKMDT_VIDPN_SOURCE_MODE*);
} DXGK_VIDPNSOURCEMODESET_INTERFACE;
typedef struct {
    NTSTATUS (*pfnAcquirePinnedModeInfo)(void*,const D3DKMDT_VIDPN_TARGET_MODE**);
    NTSTATUS (*pfnReleaseModeInfo)(void*,const D3DKMDT_VIDPN_TARGET_MODE*);
} DXGK_VIDPNTARGETMODESET_INTERFACE;
typedef struct {
    NTSTATUS (*pfnGetNumPaths)(void*,SIZE_T*);
    NTSTATUS (*pfnAcquireFirstPathInfo)(void*,const D3DKMDT_VIDPN_PRESENT_PATH**);
    NTSTATUS (*pfnAcquireNextPathInfo)(void*,const D3DKMDT_VIDPN_PRESENT_PATH*,const D3DKMDT_VIDPN_PRESENT_PATH**);
    NTSTATUS (*pfnReleasePathInfo)(void*,const D3DKMDT_VIDPN_PRESENT_PATH*);
    NTSTATUS (*pfnUpdatePathSupportInfo)(void*,const D3DKMDT_VIDPN_PRESENT_PATH*);
} DXGK_VIDPNTOPOLOGY_INTERFACE;
typedef struct {
    NTSTATUS (*pfnGetTopology)(void*,void**,const DXGK_VIDPNTOPOLOGY_INTERFACE**);
    NTSTATUS (*pfnAcquireSourceModeSet)(void*,ULONG,void**,const DXGK_VIDPNSOURCEMODESET_INTERFACE**);
    NTSTATUS (*pfnReleaseSourceModeSet)(void*,void*);
    NTSTATUS (*pfnAcquireTargetModeSet)(void*,ULONG,void**,const DXGK_VIDPNTARGETMODESET_INTERFACE**);
    NTSTATUS (*pfnReleaseTargetModeSet)(void*,void*);
} DXGK_VIDPN_INTERFACE;
#include "dcn_caps.h"
#include "display_backend.h"
#include "log_rate.h"
/* The fields of the device that the commit of the connector route reads or writes. */
typedef struct _BC250_DEVICE {
    struct { NTSTATUS (*DxgkCbQueryVidPnInterface)(D3DKMDT_HVIDPN,unsigned,const DXGK_VIDPN_INTERFACE**); } Dxgk;
    int ComposedSourceModes,FullWddm,DcnPlaneFormats,DcnWriteEnabled,VidPnFlipEnabled;
    struct { int InheritedFixed; ULONG InheritedSupport; BOOLEAN PipeChanged; } Modeset;
    struct { ULONG Width,Height,Pitch; } Post;
    ULONG DisplayStart;
    BOOLEAN CommitSeen,ModeActive,SourceVisible,CommitLastPowerTransition,CommitLastPoweredOff;
    volatile LONG CommitBlankPending;
    LONG CommitPowerOnly,CommitPowerCalls;
    ULONG CommittedSourceFormat,CommittedSourceWidth,CommittedSourceHeight,Rotation,PciId,WddmLevel;
    const BC250_DCN_CAPS* DcnCaps;
    BC250_DISPLAY_BACKEND DisplayBackend;
} BC250_DEVICE;
#include "edid.h"
#include "wire_format.h"
#include "dcn_scale.h"
#include "display_modes.h"
#include "dcn_translate.h"
#include "display_rotation.h"
#include "display_path.h"
#include "flip_state.h"
/* TargetPlans: the plan classes of each target, as the discovery of the link leaves them (bc250_sink.h). */
typedef struct {
    ULONG Generation;
    struct { ULONG Kind,TargetCount; BC250_TARGET_TIMING Targets[BC250_EDID_MAX_MODES];
        unsigned char TargetPlans[BC250_EDID_MAX_MODES]; } Sink;
} BC250_CONNECTOR_SNAPSHOT;

static unsigned checks,failures,unexpected;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; printf("FAIL CHECK line %u: %s\n",__LINE__,#x); } } while (0)

/* The log: the last line, and the count of the lines of the connector route. */
static char lastGuard[512];
static unsigned linkLines,rotationLines;
static void GuardLog(const char* format,...)
{
    va_list a;
    va_start(a,format);vsnprintf(lastGuard,sizeof(lastGuard),format,a);va_end(a);
    if(!strncmp(lastGuard,"link: CommitVidPn affected-source",33))linkLines++;
    if(!strncmp(lastGuard,"display: rotation",17))rotationLines++;
}
static void GuardStage(unsigned stage){(void)stage;}
static void DcnCursorRefresh(BC250_DEVICE* dv){(void)dv;}
static unsigned visCalls;
static int visPrimaryDepth;
static BOOLEAN visLast;
static NTSTATUS visStatus;
static int primaryDepth;
static unsigned primaryBegins,primaryEnds;
static BOOLEAN primaryBeginFail,primaryLastInvalidate;
static NTSTATUS primaryEndStatus;
#ifndef BC250_SCANOUT_SOURCE_UNBOUND
#define BC250_SCANOUT_SOURCE_UNBOUND 0u
#endif
static BOOLEAN WddmPrimaryExclusiveBeginClaim(BC250_DEVICE* dv,ULONG sourceId,ULONG kind,BC250_WRITER_CLAIM* claim,BOOLEAN* untouched)
{
    (void)dv;
    if(untouched)*untouched=FALSE;
    CHECK(claim!=NULL && sourceId==BC250_SCANOUT_SOURCE_UNBOUND && kind==BC250_WRITER_MODESET_COMMIT && !primaryDepth);
    memset(claim,0,sizeof(*claim));
    primaryBegins++;
    if(primaryBeginFail){if(untouched)*untouched=TRUE;return FALSE;}
    primaryDepth++;claim->SourceId=sourceId;claim->Generation=41u;claim->Epoch=1ul;return TRUE;
}
static NTSTATUS WddmPrimaryExclusiveEndClaim(BC250_DEVICE* dv,const BC250_WRITER_CLAIM* claim,BOOLEAN invalidate)
{
    (void)dv;
    CHECK(claim!=NULL && claim->SourceId==BC250_SCANOUT_SOURCE_UNBOUND && primaryDepth==1 && claim->Generation==41u && claim->Epoch==1ul);
    primaryEnds++;primaryLastInvalidate=invalidate;primaryDepth--;
    return primaryEndStatus;
}
static NTSTATUS DcnSetVisibility(BC250_DEVICE* dv,BOOLEAN visible)
{(void)dv;visCalls++;visLast=visible;visPrimaryDepth=primaryDepth;return visStatus;}

/* The start-health section and the audio endpoint: the depth of the section at each call of a seam. */
static int healthDepth,linkHealthDepth,queryHealthDepth;
static unsigned healthDisplays,audioCalls;
static BOOLEAN healthOpen,audioOn;


static void StartHealthDisplayLocked(BC250_DEVICE* dv,BOOLEAN visible,BOOLEAN open)
{(void)dv;(void)visible;healthDisplays++;healthOpen=open;}
static void DpAudioPathPower(BC250_DEVICE* dv,BOOLEAN on){(void)dv;audioCalls++;audioOn=on;}

/* The connector: its snapshot, its generation, and the state of the link for the power rule. */
static BC250_CONNECTOR_SNAPSHOT sink;
static BOOLEAN connectorEnabled,haveSnapshot,generationCurrent,linkActive,sinkConnected;
static unsigned changeOnEnter,changeOnLeave;
static void StartHealthEnter(BC250_DEVICE* dv)
{
    (void)dv;
    healthDepth++;
    if(changeOnEnter) {
        sink.Generation++;
        if(changeOnEnter!=3) {
            sinkConnected=linkActive=FALSE;
            sink.Sink.Kind=BC250_SINK_NONE;
            haveSnapshot=(BOOLEAN)(changeOnEnter==1);
        }
    }
}
static int snapshotRefs;
static void StartHealthLeave(BC250_DEVICE* dv)
{(void)dv;healthDepth--;if(changeOnLeave)sink.Generation++;}
static unsigned snapshotAcquires,generationAsks;
static ULONG generationAsked;
static BOOLEAN ConnectorIsEnabled(BC250_DEVICE* dv){(void)dv;return connectorEnabled;}
static BOOLEAN ConnectorLinkNeedsPowerOn(BC250_DEVICE* dv,BOOLEAN* active,BOOLEAN* connected)
{(void)dv;*active=linkActive;*connected=sinkConnected;return (BOOLEAN)(sinkConnected && !linkActive);}
static BC250_CONNECTOR_SNAPSHOT* ConnectorSnapshotAcquire(BC250_DEVICE* dv)
{(void)dv;snapshotAcquires++;if(!haveSnapshot)return NULL;snapshotRefs++;return &sink;}
static void ConnectorSnapshotRelease(BC250_CONNECTOR_SNAPSHOT* s){if(s)snapshotRefs--;}
static BOOLEAN ConnectorGenerationCurrent(BC250_DEVICE* dv,ULONG generation)
{(void)dv;generationAsks++;generationAsked=generation;return (BOOLEAN)(generationCurrent && generation==sink.Generation);}

/* The link commit: its arguments, its answer, and two effects that the link has (connector_link.c). */
static NTSTATUS ConnectorMonitorStatus(BC250_DEVICE* dv,ULONG* generation)
{
    (void)dv;
    if(!haveSnapshot || !generationCurrent)return STATUS_DEVICE_BUSY;
    if(generation)*generation=sink.Generation;
    return sinkConnected?STATUS_SUCCESS:STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;
}
static unsigned linkCalls;
static const BC250_CONNECTOR_SNAPSHOT* linkSnapshot;
static const BC250_TARGET_TIMING* linkTiming;
static ULONG linkWidth,linkHeight;
static UINT linkScaling;
static NTSTATUS linkStatus;
static BC250_PATH_OUTCOME linkOutcome;
static BC250_PATH_PICTURE linkPicture;
static BOOLEAN linkPlanesChanged,linkSinkChanged;
static ULONG linkPrimaryPipes,linkPathFlags;
static BOOLEAN linkEndsGeneration;      /* the sink changes in the call */
static int linkModeActive;              /* -1: the link leaves the flag; 0 or 1: the link writes it */
static NTSTATUS ConnectorLinkCommitResult(BC250_DEVICE* dv,const BC250_CONNECTOR_SNAPSHOT* s,const BC250_TARGET_TIMING* t,
    ULONG width,ULONG height,D3DKMDT_VIDPN_PRESENT_PATH_SCALING scaling,ULONG pathFlags,BC250_PATH_RESULT* result)
{
    linkCalls++;linkSnapshot=s;linkTiming=t;linkWidth=width;linkHeight=height;linkScaling=scaling;
    linkPathFlags=pathFlags;
    linkHealthDepth=healthDepth;
    if(linkEndsGeneration)generationCurrent=FALSE;
    if(linkModeActive>=0)dv->ModeActive=(BOOLEAN)linkModeActive;
    if(result) {
        result->Status=linkStatus;
        result->Outcome=linkOutcome;
        result->Owner=BC250_PATH_OWNER_CONNECTOR;
        result->Picture=linkPicture;
        result->PlanesChanged=linkPlanesChanged;
        result->SinkChanged=linkSinkChanged;
        result->PrimaryPipes=linkPrimaryPipes;
    }
    return linkStatus;
}

/* Static route stubs: unexpected during connector cases (when allowStatic is 0), driven by commit (b) cases. */
static BOOLEAN allowStatic;
static unsigned staticInheritedCalls,staticModesetCalls;
static NTSTATUS staticInheritedStatus,staticModesetStatus;
static BC250_PATH_OUTCOME staticInheritedOutcome,staticModesetOutcome;
static BC250_PATH_PICTURE staticInheritedPicture,staticModesetPicture;
static ULONG staticInheritedPipes,staticModesetPipes,staticScalingSupport;
static NTSTATUS DisplayInheritedVidPn(BC250_DEVICE* dv,D3DKMDT_HVIDPN h,const DXGKARG_ENUMVIDPNCOFUNCMODALITY* e,
    BOOLEAN commit,BOOLEAN* supported,ULONG pathFlags,BC250_PATH_RESULT* result)
{
    (void)dv;(void)h;(void)e;(void)commit;(void)pathFlags;
    if(!allowStatic){*supported=FALSE;unexpected++;return STATUS_UNSUCCESSFUL;}
    staticInheritedCalls++;*supported=NT_SUCCESS(staticInheritedStatus);
    if(commit)dv->ModeActive=NT_SUCCESS(staticInheritedStatus) && (pathFlags & BC250_PATH_ACTIVE)!=0;
    if(result){
        RtlZeroMemory(result,sizeof(*result));result->Owner=BC250_PATH_OWNER_STATIC;
        result->Status=staticInheritedStatus;result->Outcome=staticInheritedOutcome;
        result->Picture=staticInheritedPicture;result->PrimaryPipes=staticInheritedPipes;
    }
    return staticInheritedStatus;
}
static ULONG ModesetScalingSupport(BC250_DEVICE* dv,ULONG width,ULONG height)
{(void)dv;(void)width;(void)height;if(!allowStatic){unexpected++;return 0;}return staticScalingSupport;}
static NTSTATUS ModesetCommitResult(BC250_DEVICE* dv,ULONG width,ULONG height,ULONG scaling,BC250_PATH_RESULT* result)
{
    (void)dv;(void)width;(void)height;(void)scaling;
    if(!allowStatic){unexpected++;return STATUS_UNSUCCESSFUL;}
    staticModesetCalls++;
    if(result){
        RtlZeroMemory(result,sizeof(*result));result->Owner=BC250_PATH_OWNER_STATIC;
        result->Status=staticModesetStatus;result->Outcome=staticModesetOutcome;
        result->Picture=staticModesetPicture;result->PrimaryPipes=staticModesetPipes;
    }
    return staticModesetStatus;
}
static NTSTATUS ConnectorPivotModes(BC250_DEVICE* dv,const BC250_CONNECTOR_SNAPSHOT* s,const DXGK_VIDPN_INTERFACE* v,
    D3DKMDT_HVIDPN h,BOOLEAN source,ULONGLONG* eligible)
{(void)dv;(void)s;(void)v;(void)h;(void)source;(void)eligible;unexpected++;return STATUS_UNSUCCESSFUL;}
static NTSTATUS ConnectorOfferSources(BC250_DEVICE* dv,const BC250_CONNECTOR_SNAPSHOT* s,const DXGK_VIDPN_INTERFACE* v,
    D3DKMDT_HVIDPN h,const D3DKMDT_VIDEO_SIGNAL_INFO* target,ULONGLONG eligible)
{(void)dv;(void)s;(void)v;(void)h;(void)target;(void)eligible;unexpected++;return STATUS_UNSUCCESSFUL;}
static NTSTATUS ConnectorOfferTargets(BC250_DEVICE* dv,const BC250_CONNECTOR_SNAPSHOT* s,const DXGK_VIDPN_INTERFACE* v,
    D3DKMDT_HVIDPN h,const D3DKMDT_VIDPN_SOURCE_MODE* source,ULONGLONG eligible)
{(void)dv;(void)s;(void)v;(void)h;(void)source;(void)eligible;unexpected++;return STATUS_UNSUCCESSFUL;}

/* The functional VidPN: its paths, its pinned modes, one injected failure, and the count of each borrowed
 * object. vpFail: 1 the interface, 2 the topology, 3 the path count, 4 the path, 5 the source mode set,
 * 6 the target mode set. */
static SIZE_T vpPaths;
static D3DKMDT_VIDPN_PRESENT_PATH vpPath,vpBorrowed;
static D3DKMDT_VIDPN_SOURCE_MODE vpSource;
static D3DKMDT_VIDPN_TARGET_MODE vpTarget;
static BOOLEAN vpSourcePinned,vpTargetPinned,vpNoPath;
static unsigned vpFail,vpQueries,vpSourceSets,vpTargetSets;
static int vpPathRefs,vpSourceSetRefs,vpTargetSetRefs,vpSourceInfoRefs,vpTargetInfoRefs;
static ULONG vpSourceAsked,vpTargetAsked;
static NTSTATUS VpNumPaths(void* h,SIZE_T* count){(void)h;*count=vpPaths;return vpFail==3?STATUS_ACCESS_DENIED:0;}
static NTSTATUS VpFirstPath(void* h,const D3DKMDT_VIDPN_PRESENT_PATH** p)
{(void)h;*p=NULL;if(vpFail==4)return STATUS_ACCESS_DENIED;if(vpNoPath)return 0;
    vpBorrowed=vpPath;*p=&vpBorrowed;vpPathRefs++;return 0;}
static NTSTATUS VpNextPath(void* h,const D3DKMDT_VIDPN_PRESENT_PATH* cur,const D3DKMDT_VIDPN_PRESENT_PATH** next)
{(void)h;(void)cur;*next=NULL;return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;}
static NTSTATUS VpReleasePath(void* h,const D3DKMDT_VIDPN_PRESENT_PATH* p){(void)h;(void)p;vpPathRefs--;return 0;}
static NTSTATUS VpUpdatePath(void* h,const D3DKMDT_VIDPN_PRESENT_PATH* p){(void)h;(void)p;unexpected++;return 0;}
static const DXGK_VIDPNTOPOLOGY_INTERFACE vpTopology={VpNumPaths,VpFirstPath,VpNextPath,VpReleasePath,VpUpdatePath};
static NTSTATUS VpPinnedSource(void* h,const D3DKMDT_VIDPN_SOURCE_MODE** m)
{(void)h;*m=vpSourcePinned?&vpSource:NULL;if(*m)vpSourceInfoRefs++;return vpSourcePinned?0:STATUS_GRAPHICS_MODE_NOT_PINNED;}
static NTSTATUS VpReleaseSourceInfo(void* h,const D3DKMDT_VIDPN_SOURCE_MODE* m){(void)h;(void)m;vpSourceInfoRefs--;return 0;}
static const DXGK_VIDPNSOURCEMODESET_INTERFACE vpSourceSet={VpPinnedSource,VpReleaseSourceInfo};
static NTSTATUS VpPinnedTarget(void* h,const D3DKMDT_VIDPN_TARGET_MODE** m)
{(void)h;*m=vpTargetPinned?&vpTarget:NULL;if(*m)vpTargetInfoRefs++;return vpTargetPinned?0:STATUS_GRAPHICS_MODE_NOT_PINNED;}
static NTSTATUS VpReleaseTargetInfo(void* h,const D3DKMDT_VIDPN_TARGET_MODE* m){(void)h;(void)m;vpTargetInfoRefs--;return 0;}
static const DXGK_VIDPNTARGETMODESET_INTERFACE vpTargetSet={VpPinnedTarget,VpReleaseTargetInfo};
static NTSTATUS VpTopology(void* h,void** topology,const DXGK_VIDPNTOPOLOGY_INTERFACE** iface)
{*topology=h;*iface=&vpTopology;return vpFail==2?STATUS_ACCESS_DENIED:0;}
static NTSTATUS VpAcquireSource(void* h,ULONG id,void** set,const DXGK_VIDPNSOURCEMODESET_INTERFACE** iface)
{(void)h;vpSourceSets++;vpSourceAsked=id;if(vpFail==5)return STATUS_ACCESS_DENIED;
    *set=&vpSource;*iface=&vpSourceSet;vpSourceSetRefs++;return 0;}
static NTSTATUS VpReleaseSource(void* h,void* set){(void)h;(void)set;vpSourceSetRefs--;return 0;}
static NTSTATUS VpAcquireTarget(void* h,ULONG id,void** set,const DXGK_VIDPNTARGETMODESET_INTERFACE** iface)
/* The driver reads version 1 only. dxgkrnl refuses the target modes that a version 2 caller makes (0xC01E030A) when the
 * adapter does not offer virtual modes, and this one does not. */
{(void)h;vpTargetSets++;vpTargetAsked=id;if(vpFail==6)return STATUS_ACCESS_DENIED;
    *set=&vpTarget;*iface=&vpTargetSet;vpTargetSetRefs++;return 0;}
static NTSTATUS VpReleaseTarget(void* h,void* set){(void)h;(void)set;vpTargetSetRefs--;return 0;}
static const DXGK_VIDPN_INTERFACE vpInterface={VpTopology,VpAcquireSource,VpReleaseSource,VpAcquireTarget,VpReleaseTarget};
static NTSTATUS VpQuery(D3DKMDT_HVIDPN h,unsigned version,const DXGK_VIDPN_INTERFACE** iface)
{(void)h;CHECK(version==DXGK_VIDPN_INTERFACE_VERSION_V1);vpQueries++;queryHealthDepth=healthDepth;*iface=&vpInterface;return vpFail==1?STATUS_ACCESS_DENIED:0;}

#include "connector_commit_actual.inc"

static BC250_DEVICE d;
static DXGKARG_COMMITVIDPN call;
static int vidpnHandle;

/* The source mode of the VidPN: the size of a timing in a format, with the stride of the list. */
static void SourceOf(const BC250_TARGET_TIMING* t,ULONG format)
{
    memset(&vpSource,0,sizeof(vpSource));
    vpSource.Type=D3DKMDT_RMT_GRAPHICS;
    vpSource.Format.Graphics.PrimSurfSize.cx=t->HActive;vpSource.Format.Graphics.PrimSurfSize.cy=t->VActive;
    vpSource.Format.Graphics.VisibleRegionSize=vpSource.Format.Graphics.PrimSurfSize;
    vpSource.Format.Graphics.PixelFormat=format;
    vpSource.Format.Graphics.Stride=Bc250SourceModeStride(format,DcnPrimaryPitch(t->HActive));
}

/* A connector route with a sink of two timings, a link that is active, and a VidPN with one path that pins
 * the first timing in the firmware's format. The device has a committed mode of another size. Each timing has
 * the 32-bit plan class, which the discovery gives to each target that it keeps. */
static void Reset(void)
{
    BC250_TARGET_TIMING* t=&sink.Sink.Targets[0];
    memset(&d,0,sizeof(d));memset(&call,0,sizeof(call));memset(&sink,0,sizeof(sink));
    d.Dxgk.DxgkCbQueryVidPnInterface=VpQuery;d.FullWddm=1;d.ComposedSourceModes=1;d.DcnPlaneFormats=1;d.VidPnFlipEnabled=1;
    d.CommittedSourceFormat=21;d.CommittedSourceWidth=640;d.CommittedSourceHeight=480;d.Rotation=D3DKMDT_VPPR_IDENTITY;
    d.DcnCaps=&Bc250DcnCaps201;
    d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;
    call.hFunctionalVidPn=&vidpnHandle;
    changeOnEnter=changeOnLeave=0;sink.Generation=7;sink.Sink.Kind=1;sink.Sink.TargetCount=2;
    t[0].PixelClockKhz=148500;t[0].HActive=1920;t[0].HBlank=280;t[0].VActive=1080;t[0].VBlank=45;
    t[1].PixelClockKhz=74250;t[1].HActive=1280;t[1].HBlank=370;t[1].VActive=720;t[1].VBlank=30;
    sink.Sink.TargetPlans[0]=sink.Sink.TargetPlans[1]=BC250_SOURCE_PLAN_32;
    connectorEnabled=TRUE;haveSnapshot=TRUE;generationCurrent=TRUE;linkActive=TRUE;sinkConnected=TRUE;
    snapshotRefs=0;snapshotAcquires=0;generationAsks=0;generationAsked=0;
    linkCalls=0;linkSnapshot=NULL;linkTiming=NULL;linkWidth=linkHeight=0;linkScaling=0;linkStatus=STATUS_SUCCESS;
    linkOutcome=BC250_PATH_TIMING;linkPicture=BC250_PATH_PICTURE_SYNC_LOST;linkPlanesChanged=FALSE;
    linkSinkChanged=FALSE;linkPrimaryPipes=1;linkPathFlags=0;
    linkEndsGeneration=FALSE;linkModeActive=-1;linkHealthDepth=-1;queryHealthDepth=-1;
    allowStatic=FALSE;staticInheritedCalls=0;staticModesetCalls=0;
    staticInheritedStatus=STATUS_SUCCESS;staticModesetStatus=STATUS_SUCCESS;
    staticInheritedOutcome=BC250_PATH_UNCHANGED;staticModesetOutcome=BC250_PATH_PLANE_PLAN;
    staticInheritedPicture=BC250_PATH_PICTURE_KEPT;staticModesetPicture=BC250_PATH_PICTURE_DRIVER;
    staticInheritedPipes=1;staticModesetPipes=1;staticScalingSupport=BC250_SCALING_BIT(BC250_SCALING_IDENTITY);
    visCalls=0;visLast=TRUE;visStatus=STATUS_SUCCESS;visPrimaryDepth=-1;
    primaryDepth=0;primaryBegins=0;primaryEnds=0;primaryBeginFail=FALSE;primaryLastInvalidate=FALSE;primaryEndStatus=STATUS_SUCCESS;
    healthDepth=0;healthDisplays=0;audioCalls=0;healthOpen=FALSE;audioOn=FALSE;linkLines=0;rotationLines=0;lastGuard[0]=0;
    vpPaths=1;vpSourcePinned=TRUE;vpTargetPinned=TRUE;vpNoPath=FALSE;vpFail=0;vpQueries=0;vpSourceSets=0;vpTargetSets=0;
    vpPathRefs=vpSourceSetRefs=vpTargetSetRefs=vpSourceInfoRefs=vpTargetInfoRefs=0;vpSourceAsked=99;vpTargetAsked=99;
    memset(&vpPath,0,sizeof(vpPath));
    vpPath.VidPnTargetId=BC250_CHILD_UID;
    vpPath.ContentTransformation.Scaling=D3DKMDT_VPPS_IDENTITY;
    vpPath.ContentTransformation.Rotation=D3DKMDT_VPPR_IDENTITY;
    SourceOf(&t[0],21);
    ConnectorSignal(&t[0],&vpTarget.VideoSignalInfo);
}

/* Each call gives back each borrowed object, leaves the start-health section, and reaches no other route. */
static NTSTATUS Commit(void)
{
    const NTSTATUS status=Bc250CommitVidPn(&d,&call);
    CHECK(!vpPathRefs && !vpSourceSetRefs && !vpTargetSetRefs && !vpSourceInfoRefs && !vpTargetInfoRefs);
    CHECK(!snapshotRefs && !healthDepth && !unexpected);
    return status;
}
static NTSTATUS PathCommit(ULONG flags,BC250_PATH_RESULT* result)
{
    BC250_PATH_INPUT in;
    NTSTATUS status;
    memset(&in,0,sizeof(in));
    in.SourceId=0;in.TargetId=BC250_CHILD_UID;in.Flags=flags;
    memset(result,0x5a,sizeof(*result));
    status=DisplayPathCommit(&d,call.hFunctionalVidPn,&in,1,result);
    CHECK(!vpPathRefs && !vpSourceSetRefs && !vpTargetSetRefs && !vpSourceInfoRefs && !vpTargetInfoRefs);
    CHECK(!snapshotRefs && !healthDepth && !unexpected);
    return status;
}
/* The committed source mode and the count of the link commits. */
static BOOLEAN Committed(ULONG width,ULONG height,ULONG format,unsigned links)
{
    return (BOOLEAN)(d.CommittedSourceWidth==width && d.CommittedSourceHeight==height &&
        d.CommittedSourceFormat==format && linkCalls==links);
}

static void ConnectionPolicy(void)
{
    unsigned all,check;
    for(all=0;all<2;++all)for(check=0;check<2;++check) {
        const ULONG source=all?D3DDDI_ID_ALL:0;
        const ULONG policy=check?D3DKMDT_MCC_ENFORCE:D3DKMDT_MCC_IGNORE;
        Reset();call.AffectedVidPnSourceId=source;call.MonitorConnectivityChecks=policy;
        CHECK(Commit()==STATUS_SUCCESS && linkCalls==1 && linkPathFlags==BC250_PATH_ACTIVE);
        Reset();call.AffectedVidPnSourceId=source;call.MonitorConnectivityChecks=policy;
        sink.Sink.Kind=BC250_SINK_NONE;sinkConnected=FALSE;d.ModeActive=TRUE;
        CHECK(Commit()==(check?STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY:STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED));
        CHECK(Committed(640,480,21,0) && d.ModeActive && !audioCalls);
        Reset();call.AffectedVidPnSourceId=source;call.MonitorConnectivityChecks=policy;
        sink.Sink.Kind=BC250_SINK_NONE;sinkConnected=FALSE;vpPaths=0;
        CHECK(Commit()==STATUS_SUCCESS && linkCalls==1 && !linkTiming);
        Reset();call.AffectedVidPnSourceId=source;call.MonitorConnectivityChecks=policy;
        vpPaths=2;d.ModeActive=TRUE;
        CHECK(Commit()==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED && Committed(640,480,21,0) && d.ModeActive);
        Reset();call.AffectedVidPnSourceId=source;call.MonitorConnectivityChecks=policy;
        d.ModeActive=TRUE;haveSnapshot=FALSE;
        CHECK(Commit()==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED && !linkCalls && d.ModeActive);
        Reset();call.AffectedVidPnSourceId=source;call.MonitorConnectivityChecks=policy;
        d.ModeActive=TRUE;generationCurrent=FALSE;
        CHECK(Commit()==STATUS_DEVICE_BUSY && Committed(640,480,21,0));
        Reset();call.AffectedVidPnSourceId=source;call.MonitorConnectivityChecks=policy;
        call.Flags.PathPowerTransition=1;d.ModeActive=TRUE;sinkConnected=FALSE;sink.Sink.Kind=BC250_SINK_NONE;
        CHECK(Commit()==(check?STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY:STATUS_SUCCESS));
        CHECK(!linkCalls && d.ModeActive && audioCalls==(check?0u:1u));
        Reset();call.AffectedVidPnSourceId=source;call.MonitorConnectivityChecks=policy;
        call.Flags.PathPowerTransition=1;vpPaths=0;sinkConnected=FALSE;sink.Sink.Kind=BC250_SINK_NONE;
        CHECK(Commit()==STATUS_SUCCESS && !linkCalls);
        Reset();call.AffectedVidPnSourceId=source;call.MonitorConnectivityChecks=policy;
        vpPaths=0;generationCurrent=FALSE;
        CHECK(Commit()==STATUS_DEVICE_BUSY && !linkCalls);
        Reset();call.AffectedVidPnSourceId=source;call.MonitorConnectivityChecks=policy;
        call.Flags.PathPowerTransition=1;haveSnapshot=FALSE;
        CHECK(Commit()==(check?STATUS_DEVICE_BUSY:STATUS_SUCCESS) && !linkCalls);
        /* A power shortcut must not report success for a second or foreign target,
         * or turn the audio endpoint on for an empty topology. */
        {
            unsigned off,bad;
            for(off=0;off<2;++off)for(bad=0;bad<13;++bad) {
                NTSTATUS status;
                Reset();call.AffectedVidPnSourceId=source;call.MonitorConnectivityChecks=policy;
                d.ModeActive=TRUE;
                call.Flags.PathPowerTransition=1;call.Flags.PathPoweredOff=off;
                switch(bad) {
                case 0: break;
                case 1: vpPaths=2;break;
                case 2: vpPath.VidPnTargetId++;break;
                case 3: vpPath.VidPnSourceId++;break;
                case 4: vpNoPath=TRUE;break;
                case 5: vpFail=3;break;
                case 6: vpFail=4;break;
                case 7: vpPaths=0;break;
                case 8: call.hFunctionalVidPn=NULL;break;
                case 9: case 10: case 11: changeOnEnter=bad-8;break;
                default: changeOnLeave=1;break;
                }
                status=Commit();
                CHECK(Committed(640,480,21,0) && d.ModeActive);
                if(!bad || (bad>8 && !check)) {
                    CHECK(status==STATUS_SUCCESS && audioCalls==1 && audioOn==!off);
                } else {
                    CHECK(!audioCalls);
                    if(bad<5)CHECK(status==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED);
                    else if(bad<7)CHECK(status==STATUS_ACCESS_DENIED);
                    else if(bad>8)CHECK(status==STATUS_DEVICE_BUSY);
                    else CHECK(status==STATUS_SUCCESS);
                }
            }
        }
    }
}
int main(void)
{
    const BC250_TARGET_TIMING* t=&sink.Sink.Targets[0];
    unsigned k;

    ConnectionPolicy();
    /* A full commit of a pinned source and a pinned target: one link commit, in the start-health section,
     * with the timing of the snapshot, the size of the source and the identity. The route then has the
     * committed source mode, and the mode is active. */
    Reset();
    CHECK(Commit()==STATUS_SUCCESS && Committed(1920,1080,21,1) && d.ModeActive && d.CommitSeen);
    CHECK(linkSnapshot==&sink && linkTiming==&t[0] && linkWidth==1920 && linkHeight==1080);
    CHECK(linkScaling==D3DKMDT_VPPS_IDENTITY && linkHealthDepth==1 && queryHealthDepth==1);
    CHECK(vpQueries==1 && snapshotAcquires==1 && vpSourceAsked==0 && vpTargetAsked==BC250_CHILD_UID);
    CHECK(generationAsks==2 && generationAsked==7 && linkLines==1 && healthDisplays==1 && healthOpen && !audioCalls);
    /* The same commit a second time does the same work: the route has no "same mode" exit of its own. */
    CHECK(Commit()==STATUS_SUCCESS && Committed(1920,1080,21,2) && d.ModeActive);

    /* The target mode selects the timing, and the source mode has its size. */
    Reset();SourceOf(&t[1],21);ConnectorSignal(&t[1],&vpTarget.VideoSignalInfo);
    CHECK(Commit()==STATUS_SUCCESS && Committed(1280,720,21,1) && linkTiming==&t[1] && linkWidth==1280 && linkHeight==720);

    /* The format of the source mode is the committed format. The link commit does not get it. */
    Reset();SourceOf(&t[0],32);
    CHECK(Commit()==STATUS_SUCCESS && Committed(1920,1080,32,1) && linkTiming==&t[0]);
    /* A start that does not program the format does not admit it. */
    Reset();SourceOf(&t[0],32);d.DcnPlaneFormats=0;d.ModeActive=TRUE;
    CHECK(Commit()==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED && Committed(640,480,21,0) && d.ModeActive);
    /* BD-407: the plan of the format is that of the target timing. A timing with no plan class has the
     * firmware's format alone, and the class of the other timing of the sink does not count. */
    Reset();SourceOf(&t[0],32);sink.Sink.TargetPlans[0]=0;d.ModeActive=TRUE;
    CHECK(Commit()==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED && Committed(640,480,21,0) && d.ModeActive);
    Reset();sink.Sink.TargetPlans[0]=0;
    CHECK(Commit()==STATUS_SUCCESS && Committed(1920,1080,21,1) && linkTiming==&t[0]);
    Reset();SourceOf(&t[1],32);ConnectorSignal(&t[1],&vpTarget.VideoSignalInfo);sink.Sink.TargetPlans[0]=0;
    CHECK(Commit()==STATUS_SUCCESS && Committed(1280,720,32,1) && linkTiming==&t[1]);
    Reset();SourceOf(&t[1],32);ConnectorSignal(&t[1],&vpTarget.VideoSignalInfo);sink.Sink.TargetPlans[1]=0;
    CHECK(Commit()==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED && !linkCalls);

    /* The source id of the DDI entry selects nothing: the route reads source 0 for each value. */
    Reset();call.AffectedVidPnSourceId=D3DDDI_ID_ALL;
    CHECK(Commit()==STATUS_SUCCESS && Committed(1920,1080,21,1) && vpSourceAsked==0);
    CHECK(!strcmp(lastGuard,"link: CommitVidPn affected-source 4294967293 power-transition 0 powered-off 0"));

    /* The rotation of the path is recorded after a good link commit, and not after a refused one. */
    Reset();vpPath.ContentTransformation.Rotation=D3DKMDT_VPPR_ROTATE90;
    CHECK(Commit()==STATUS_SUCCESS && d.Rotation==D3DKMDT_VPPR_ROTATE90 && rotationLines==1);
    CHECK(!strcmp(lastGuard,"display: rotation 0 -> 90 degrees (connector commit)"));
    Reset();vpPath.ContentTransformation.Rotation=D3DKMDT_VPPR_ROTATE90;linkStatus=STATUS_GRAPHICS_INVALID_VIDPN;
    CHECK(Commit()==STATUS_GRAPHICS_INVALID_VIDPN && d.Rotation==D3DKMDT_VPPR_IDENTITY && !rotationLines);

    /* A VidPN with no path is a detach: a link commit with no timing. The route reads no mode, records no
     * source mode, and does not write the mode-active flag: the link does that. */
    Reset();vpPaths=0;d.ModeActive=TRUE;linkModeActive=0;
    CHECK(Commit()==STATUS_SUCCESS && Committed(640,480,21,1) && !d.ModeActive);
    CHECK(linkSnapshot==&sink && !linkTiming && !linkWidth && !linkHeight && linkScaling==D3DKMDT_VPPS_IDENTITY);
    CHECK(!vpSourceSets && !vpTargetSets && generationAsks==2 && !healthOpen);
    Reset();vpPaths=0;d.ModeActive=TRUE;
    CHECK(Commit()==STATUS_SUCCESS && linkCalls==1 && d.ModeActive);
    /* The detach of a sink that is gone, and a detach that the link refuses. */
    Reset();vpPaths=0;sink.Sink.Kind=BC250_SINK_NONE;
    CHECK(Commit()==STATUS_SUCCESS && linkCalls==1 && !linkTiming);
    Reset();vpPaths=0;linkStatus=STATUS_DEVICE_BUSY;d.ModeActive=TRUE;
    CHECK(Commit()==STATUS_DEVICE_BUSY && linkCalls==1 && d.ModeActive && healthOpen);

    /* The snapshot comes first. With no snapshot, or with a target count over the limit, the route reads
     * nothing of the VidPN. */
    Reset();haveSnapshot=FALSE;d.ModeActive=TRUE;
    CHECK(Commit()==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED && Committed(640,480,21,0) && d.ModeActive);
    CHECK(snapshotAcquires==1 && !vpQueries && !generationAsks);
    Reset();sink.Sink.TargetCount=BC250_EDID_MAX_MODES+1;
    CHECK(Commit()==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED && !linkCalls && !vpQueries && generationAsks==1);

    /* With no query callback, the driver cannot read a nonempty VidPN.
     * Keep the active picture and release the snapshot without a link commit. */
    Reset();d.Dxgk.DxgkCbQueryVidPnInterface=NULL;d.ModeActive=TRUE;
    CHECK(connectorEnabled && call.hFunctionalVidPn!=NULL);
    CHECK(Commit()==STATUS_NOT_SUPPORTED && Committed(640,480,21,0) && d.ModeActive);
    CHECK(snapshotAcquires==1 && !vpQueries && !vpSourceSets && !vpTargetSets && !audioCalls);

    /* A failed read gives its status. The route does no link commit, and it leaves the committed source
     * mode and the mode-active flag. */
    for(k=1;k<=6;k++) {
        Reset();vpFail=k;d.ModeActive=TRUE;
        CHECK(Commit()==STATUS_ACCESS_DENIED && Committed(640,480,21,0) && d.ModeActive && healthOpen);
        Reset();vpFail=k;
        CHECK(Commit()==STATUS_ACCESS_DENIED && Committed(640,480,21,0) && !d.ModeActive && !healthOpen);
    }

    /* A VidPN that the route does not admit: two paths, a sink that is gone, no path object, a path of
     * another target, a scaling, an offset, and a rotation that the display-only table does not have. The
     * route reads no mode of such a VidPN. */
    for(k=0;k<7;k++) {
        Reset();d.ModeActive=TRUE;
        switch(k) {
        case 0: vpPaths=2;break;
        case 1: sink.Sink.Kind=BC250_SINK_NONE;break;
        case 2: vpNoPath=TRUE;break;
        case 3: vpPath.VidPnTargetId=BC250_CHILD_UID+1;break;
        case 4: vpPath.ContentTransformation.Scaling=D3DKMDT_VPPS_STRETCHED;break;
        case 5: vpPath.VisibleFromActiveBROffset.cx=1;break;
        default: vpPath.ContentTransformation.Rotation=D3DKMDT_VPPR_ROTATE90;d.FullWddm=0;break;
        }
        CHECK(Commit()==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED && Committed(640,480,21,0) && d.ModeActive);
        CHECK(!vpSourceSets && !vpTargetSets);
    }

    /* The timing search comes before the pin checks. */
    /* No pinned source mode and a target mode of the sink: a success with no link commit. The route leaves
     * the committed source mode and the mode-active flag. */
    for(k=0;k<2;k++) {
        Reset();vpSourcePinned=FALSE;d.ModeActive=(BOOLEAN)k;
        CHECK(Commit()==STATUS_SUCCESS && Committed(640,480,21,0) && d.ModeActive==(BOOLEAN)k);
    }
    /* No pinned source mode and a target mode that the sink does not have: not a success. */
    Reset();vpSourcePinned=FALSE;vpTarget.VideoSignalInfo.PixelRate++;
    CHECK(Commit()==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED && !linkCalls);
    /* No pinned mode: a success when the sink has a timing, and not a success when it has none. */
    Reset();vpSourcePinned=FALSE;vpTargetPinned=FALSE;
    CHECK(Commit()==STATUS_SUCCESS && !linkCalls);
    Reset();vpSourcePinned=FALSE;vpTargetPinned=FALSE;sink.Sink.TargetCount=0;
    CHECK(Commit()==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED && !linkCalls);
    /* A pinned source mode needs a pinned target mode. */
    Reset();vpTargetPinned=FALSE;d.ModeActive=TRUE;
    CHECK(Commit()==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED && Committed(640,480,21,0) && d.ModeActive);
    /* A source mode that is not the mode of the target timing: its size, its stride, its type. */
    Reset();SourceOf(&t[1],21);
    CHECK(Commit()==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED && !linkCalls);
    Reset();vpSource.Format.Graphics.Stride++;
    CHECK(Commit()==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED && !linkCalls);
    Reset();vpSource.Type=2;
    CHECK(Commit()==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED && !linkCalls);

    /* A link commit that fails gives its status. The route records no source mode and does not write the
     * mode-active flag. */
    for(k=0;k<2;k++) {
        Reset();linkStatus=STATUS_GRAPHICS_INVALID_VIDPN;d.ModeActive=(BOOLEAN)k;
        CHECK(Commit()==STATUS_GRAPHICS_INVALID_VIDPN && Committed(640,480,21,1) && d.ModeActive==(BOOLEAN)k);
    }

    /* A new connector generation in the call: the status is "busy" and the mode is not active. After a
     * good link commit the source mode is the committed one all the same. */
    Reset();linkEndsGeneration=TRUE;
    CHECK(Commit()==STATUS_DEVICE_BUSY && Committed(1920,1080,21,1) && !d.ModeActive && !healthOpen);
    Reset();linkEndsGeneration=TRUE;linkStatus=STATUS_GRAPHICS_INVALID_VIDPN;d.ModeActive=TRUE;
    CHECK(Commit()==STATUS_DEVICE_BUSY && Committed(640,480,21,1) && !d.ModeActive);
    Reset();generationCurrent=FALSE;vpPaths=2;d.ModeActive=TRUE;
    CHECK(Commit()==STATUS_DEVICE_BUSY && !linkCalls && !d.ModeActive);
    Reset();generationCurrent=FALSE;vpSourcePinned=FALSE;d.ModeActive=TRUE;
    CHECK(Commit()==STATUS_DEVICE_BUSY && !linkCalls && !d.ModeActive);
    Reset();generationCurrent=FALSE;vpFail=1;d.ModeActive=TRUE;
    CHECK(Commit()==STATUS_DEVICE_BUSY && !d.ModeActive);

    /* A power-on with the link off and a sink: the same route work, and the audio endpoint gets "on". */
    Reset();call.Flags.PathPowerTransition=1;linkActive=FALSE;
    CHECK(Commit()==STATUS_SUCCESS && Committed(1920,1080,21,1) && linkTiming==&t[0] && d.ModeActive);
    CHECK(audioCalls==1 && audioOn && healthOpen && !d.CommitPowerOnly);
    CHECK(d.CommitLastPowerTransition==1 && d.CommitLastPoweredOff==0 && d.CommitPowerCalls==1);
    /* The new sink does not have the kept mode: a success, with the link off. */
    Reset();call.Flags.PathPowerTransition=1;linkActive=FALSE;vpTarget.VideoSignalInfo.PixelRate++;
    CHECK(Commit()==STATUS_SUCCESS && Committed(640,480,21,0) && !d.ModeActive && audioCalls==1 && audioOn);
    /* Each other status of that power-on stays. */
    Reset();call.Flags.PathPowerTransition=1;linkActive=FALSE;linkStatus=STATUS_DEVICE_BUSY;
    CHECK(Commit()==STATUS_DEVICE_BUSY && linkCalls==1 && !audioCalls);
    /* A power-on with an active link and a power-off read no snapshot and no VidPN. */
    Reset();call.Flags.PathPowerTransition=1;d.ModeActive=TRUE;
    CHECK(Commit()==STATUS_SUCCESS && !linkCalls && !snapshotAcquires && !vpQueries && d.CommitPowerOnly==1);
    CHECK(audioCalls==1 && audioOn && healthOpen && !linkLines);
    Reset();call.Flags.PathPowerTransition=1;call.Flags.PathPoweredOff=1;linkActive=FALSE;d.ModeActive=TRUE;
    CHECK(Commit()==STATUS_SUCCESS && !linkCalls && !snapshotAcquires && !vpQueries && d.ModeActive);
    CHECK(audioCalls==1 && !audioOn && !healthOpen);
    CHECK(d.CommitLastPowerTransition==1 && d.CommitLastPoweredOff==1 && d.CommitPowerCalls==1);

    /* Commit (a): outcome, Picture, SinkChanged and PrimaryPipes on the connector route through
     * ConnectorLinkCommitResult. */
    {
        BC250_PATH_RESULT r;
        /* Full timing change. */
        Reset();
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_SUCCESS);
        CHECK(r.Status==STATUS_SUCCESS && r.Owner==BC250_PATH_OWNER_CONNECTOR);
        CHECK(r.Outcome==BC250_PATH_TIMING && r.Picture==BC250_PATH_PICTURE_SYNC_LOST);
        CHECK(!r.PlanesChanged && !r.SinkChanged && r.PrimaryPipes==1);
        /* Committed timing again (no write). */
        Reset();linkOutcome=BC250_PATH_UNCHANGED;linkPicture=BC250_PATH_PICTURE_KEPT;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_SUCCESS);
        CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_KEPT && r.PrimaryPipes==1);
        /* Detach (0 paths). */
        Reset();vpPaths=0;linkOutcome=BC250_PATH_OFF;linkPicture=BC250_PATH_PICTURE_OFF;linkPrimaryPipes=0;
        CHECK(PathCommit(0,&r)==STATUS_SUCCESS);
        CHECK(r.Outcome==BC250_PATH_OFF && r.Picture==BC250_PATH_PICTURE_OFF && !r.PrimaryPipes);
        /* No pinned source mode: UNCHANGED, Picture KEPT when ModeActive, OFF when link off. */
        Reset();vpSourcePinned=FALSE;d.ModeActive=TRUE;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_SUCCESS);
        CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_KEPT && !r.SinkChanged);
        Reset();vpSourcePinned=FALSE;d.ModeActive=FALSE;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_SUCCESS);
        CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_OFF && !r.SinkChanged);
        /* Refusal before link commit. */
        Reset();haveSnapshot=FALSE;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED);
        CHECK(r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_KEPT && !r.SinkChanged);
        /* Failure outcomes from ConnectorLinkCommitResult propagate unchanged. */
        Reset();linkStatus=STATUS_DEVICE_BUSY;linkOutcome=BC250_PATH_REFUSED;linkPicture=BC250_PATH_PICTURE_UNKNOWN;linkPrimaryPipes=0;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_DEVICE_BUSY);
        CHECK(r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_UNKNOWN);
        Reset();linkStatus=STATUS_UNSUCCESSFUL;linkOutcome=BC250_PATH_RECOVERED;linkPicture=BC250_PATH_PICTURE_SYNC_LOST;linkPrimaryPipes=1;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_UNSUCCESSFUL);
        CHECK(r.Outcome==BC250_PATH_RECOVERED && r.Picture==BC250_PATH_PICTURE_SYNC_LOST && r.PrimaryPipes==1);
        Reset();linkStatus=STATUS_UNSUCCESSFUL;linkOutcome=BC250_PATH_DARK;linkPicture=BC250_PATH_PICTURE_OFF;linkPrimaryPipes=0;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_UNSUCCESSFUL);
        CHECK(r.Outcome==BC250_PATH_DARK && r.Picture==BC250_PATH_PICTURE_OFF && !r.PrimaryPipes);
        Reset();linkStatus=STATUS_DEVICE_BUSY;linkOutcome=BC250_PATH_INCOMPLETE;linkPicture=BC250_PATH_PICTURE_SYNC_LOST;linkPrimaryPipes=1;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_DEVICE_BUSY);
        CHECK(r.Outcome==BC250_PATH_INCOMPLETE && r.Picture==BC250_PATH_PICTURE_SYNC_LOST);
        /* Generation change during call: SinkChanged=TRUE, complete change -> INCOMPLETE, recovery/dark kept,
         * unchanged/refused -> REFUSED. */
        Reset();linkEndsGeneration=TRUE;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_DEVICE_BUSY);
        CHECK(r.SinkChanged && r.Outcome==BC250_PATH_INCOMPLETE && r.Picture==BC250_PATH_PICTURE_SYNC_LOST);
        Reset();vpPaths=0;linkEndsGeneration=TRUE;linkOutcome=BC250_PATH_OFF;linkPicture=BC250_PATH_PICTURE_OFF;linkPrimaryPipes=0;
        CHECK(PathCommit(0,&r)==STATUS_DEVICE_BUSY);
        CHECK(r.SinkChanged && r.Outcome==BC250_PATH_INCOMPLETE && r.Picture==BC250_PATH_PICTURE_OFF);
        Reset();linkEndsGeneration=TRUE;linkStatus=STATUS_UNSUCCESSFUL;linkOutcome=BC250_PATH_RECOVERED;linkPicture=BC250_PATH_PICTURE_SYNC_LOST;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_DEVICE_BUSY);
        CHECK(r.SinkChanged && r.Outcome==BC250_PATH_RECOVERED && r.Picture==BC250_PATH_PICTURE_SYNC_LOST);
        Reset();linkEndsGeneration=TRUE;linkStatus=STATUS_UNSUCCESSFUL;linkOutcome=BC250_PATH_DARK;linkPicture=BC250_PATH_PICTURE_OFF;linkPrimaryPipes=0;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_DEVICE_BUSY);
        CHECK(r.SinkChanged && r.Outcome==BC250_PATH_DARK && r.Picture==BC250_PATH_PICTURE_OFF);
        Reset();linkEndsGeneration=TRUE;linkOutcome=BC250_PATH_UNCHANGED;linkPicture=BC250_PATH_PICTURE_KEPT;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_DEVICE_BUSY);
        CHECK(r.SinkChanged && r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_KEPT);
        Reset();generationCurrent=FALSE;vpPaths=2;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_DEVICE_BUSY);
        CHECK(r.SinkChanged && r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_KEPT);
        /* Power-only transitions: Picture reflects wire state (KEPT when link active, OFF when link off). */
        Reset();linkActive=TRUE;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_POWER_ONLY,&r)==STATUS_SUCCESS);
        CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_KEPT && r.Owner==BC250_PATH_OWNER_CONNECTOR);
        Reset();linkActive=FALSE;sinkConnected=FALSE;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_POWER_ONLY,&r)==STATUS_SUCCESS);
        CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_OFF && r.Owner==BC250_PATH_OWNER_CONNECTOR);
        Reset();linkActive=FALSE;sinkConnected=TRUE;
        CHECK(PathCommit(BC250_PATH_POWER_ONLY,&r)==STATUS_SUCCESS);
        CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_OFF && r.Owner==BC250_PATH_OWNER_CONNECTOR);
        /* BD-195 power-on when new sink does not admit kept mode: SUCCESS, UNCHANGED, Picture OFF. */
        Reset();linkActive=FALSE;sinkConnected=TRUE;vpTarget.VideoSignalInfo.PixelRate++;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_POWER_ONLY,&r)==STATUS_SUCCESS);
        CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_OFF && !r.SinkChanged);
        /* Out-of-bounds call: REFUSED, KEPT, OWNER_NONE. */
        {
            BC250_PATH_INPUT bad;
            memset(&bad,0,sizeof(bad));bad.TargetId=BC250_CHILD_UID+1;bad.Flags=BC250_PATH_ACTIVE;
            memset(&r,0x5a,sizeof(r));
            CHECK(DisplayPathCommit(&d,call.hFunctionalVidPn,&bad,1,&r)==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED);
            CHECK(r.Owner==BC250_PATH_OWNER_NONE && r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_KEPT);
            CHECK(!r.PlanesChanged && !r.SinkChanged && !r.PrimaryPipes);
        }
    }

    /* Commit (b): outcome and Picture of the static routes (fixed pipe and scaler, plus NO_POST). */
    {
        BC250_PATH_RESULT r;
        /* Static fixed pipe: delegates to DisplayInheritedVidPn and returns its outcome. */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.Modeset.InheritedFixed=1;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_SUCCESS && staticInheritedCalls==1);
        CHECK(r.Owner==BC250_PATH_OWNER_STATIC && r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_KEPT && r.PrimaryPipes==1);
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.Modeset.InheritedFixed=1;
        staticInheritedStatus=STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;staticInheritedOutcome=BC250_PATH_REFUSED;staticInheritedPipes=0;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED);
        CHECK(r.Owner==BC250_PATH_OWNER_STATIC && r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_KEPT && !r.PrimaryPipes);
        /* Static scaler: new shape -> PLANE_PLAN/DRIVER, unchanged -> UNCHANGED/KEPT, busy -> REFUSED/UNKNOWN,
         * failed write -> DARK/UNKNOWN. */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_SUCCESS && staticModesetCalls==1 && d.ModeActive);
        CHECK(r.Owner==BC250_PATH_OWNER_STATIC && r.Outcome==BC250_PATH_PLANE_PLAN && r.Picture==BC250_PATH_PICTURE_DRIVER && r.PrimaryPipes==1);
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;
        staticModesetOutcome=BC250_PATH_UNCHANGED;staticModesetPicture=BC250_PATH_PICTURE_KEPT;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_SUCCESS && staticModesetCalls==1 && d.ModeActive);
        CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_KEPT && r.PrimaryPipes==1);
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;
        staticModesetStatus=STATUS_DEVICE_BUSY;staticModesetOutcome=BC250_PATH_REFUSED;staticModesetPicture=BC250_PATH_PICTURE_UNKNOWN;staticModesetPipes=0;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_DEVICE_BUSY && !d.ModeActive);
        CHECK(r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_UNKNOWN && !r.PrimaryPipes);
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;
        staticModesetStatus=STATUS_UNSUCCESSFUL;staticModesetOutcome=BC250_PATH_DARK;staticModesetPicture=BC250_PATH_PICTURE_UNKNOWN;staticModesetPipes=0;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_UNSUCCESSFUL && !d.ModeActive);
        CHECK(r.Outcome==BC250_PATH_DARK && r.Picture==BC250_PATH_PICTURE_UNKNOWN && !r.PrimaryPipes);
        /* Static scaler: detach (0 paths) and unpinned source -> UNCHANGED, Picture KEPT (OFF for NO_POST). */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;vpPaths=0;
        CHECK(PathCommit(0,&r)==STATUS_SUCCESS && !staticModesetCalls && !d.ModeActive);
        CHECK(r.Owner==BC250_PATH_OWNER_STATIC && r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_KEPT);
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;vpPaths=0;d.DisplayStart=BC250_DISPLAY_START_NO_POST;
        CHECK(PathCommit(0,&r)==STATUS_SUCCESS && !staticModesetCalls);
        CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_OFF);
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;vpSourcePinned=FALSE;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_SUCCESS && !staticModesetCalls);
        CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_KEPT);
        /* The static scaler keeps the active mode if the manager reports one path but returns no
         * object, or if any read through acquisition of the first path fails. */
        for(k=0;k<=4;k++) {
            const NTSTATUS want=k?STATUS_ACCESS_DENIED:STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
            Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.ModeActive=TRUE;
            if(k)vpFail=k;else vpNoPath=TRUE;
            CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==want && r.Status==want);
            CHECK(r.Owner==BC250_PATH_OWNER_STATIC && r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_KEPT);
            CHECK(d.ModeActive && Committed(640,480,21,0) && !staticModesetCalls && !vpSourceSets && !vpTargetSets);
            CHECK(healthDisplays==1 && !healthOpen);
        }
        /* Static scaler with an unsupported source mode. */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;staticScalingSupport=0;
        CHECK(PathCommit(BC250_PATH_ACTIVE,&r)==STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE);
        CHECK(r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_KEPT);
        /* Static power-only: UNCHANGED, KEPT (or OFF on NO_POST). */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;
        CHECK(PathCommit(BC250_PATH_POWER_ONLY,&r)==STATUS_SUCCESS);
        CHECK(r.Owner==BC250_PATH_OWNER_STATIC && r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_KEPT);
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.DisplayStart=BC250_DISPLAY_START_NO_POST;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_POWER_ONLY,&r)==STATUS_SUCCESS);
        CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_OFF);
    }

    /* Commit (c): PRESERVE_INHERITED admitted, passed to link on firmware format only, and INHERITED on static
     * scaler at firmware size+format (ordinary write at another size). */
    {
        BC250_PATH_RESULT r;
        /* Connector route: firmware format (ARGB8888=21) passes PRESERVE_INHERITED to ConnectorLinkCommitResult. */
        Reset();linkOutcome=BC250_PATH_INHERITED;linkPicture=BC250_PATH_PICTURE_KEPT;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED,&r)==STATUS_SUCCESS);
        CHECK((linkPathFlags & BC250_PATH_PRESERVE_INHERITED)!=0);
        CHECK(r.Outcome==BC250_PATH_INHERITED && r.Picture==BC250_PATH_PICTURE_KEPT && r.PrimaryPipes==1);
        /* Connector route: non-firmware format (32) strips PRESERVE_INHERITED so it runs as an ordinary commit. */
        Reset();SourceOf(&t[0],32);
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED,&r)==STATUS_SUCCESS);
        CHECK((linkPathFlags & BC250_PATH_PRESERVE_INHERITED)==0);
        CHECK(r.Outcome==BC250_PATH_TIMING && r.Picture==BC250_PATH_PICTURE_SYNC_LOST);
        /* Static scaler: firmware size+format with !PipeChanged and UNCHANGED from ModesetCommitResult -> INHERITED. */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.Post.Width=1920;d.Post.Height=1080;
        staticModesetOutcome=BC250_PATH_UNCHANGED;staticModesetPicture=BC250_PATH_PICTURE_KEPT;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED,&r)==STATUS_SUCCESS);
        CHECK(r.Outcome==BC250_PATH_INHERITED && r.Picture==BC250_PATH_PICTURE_KEPT);
        /* Static scaler: different size with PRESERVE_INHERITED -> ordinary scaler write (PLANE_PLAN/DRIVER). */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.Post.Width=1920;d.Post.Height=1080;
        SourceOf(&t[1],21);
        staticModesetOutcome=BC250_PATH_PLANE_PLAN;staticModesetPicture=BC250_PATH_PICTURE_DRIVER;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED,&r)==STATUS_SUCCESS);
        CHECK(r.Outcome==BC250_PATH_PLANE_PLAN && r.Picture==BC250_PATH_PICTURE_DRIVER);
        /* Static scaler: PipeChanged already set -> stays UNCHANGED, not INHERITED. */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.Post.Width=1920;d.Post.Height=1080;d.Modeset.PipeChanged=TRUE;
        staticModesetOutcome=BC250_PATH_UNCHANGED;staticModesetPicture=BC250_PATH_PICTURE_KEPT;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED,&r)==STATUS_SUCCESS);
        CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_KEPT);
    }

    /* Commit (d): BC250_PATH_BLANK_UNTIL_PLANE blanks output (without pixel writes) until OS flips a plane. */
    {
        BC250_PATH_RESULT r;
        /* Connector route passes BLANK_UNTIL_PLANE through to ConnectorLinkCommitResult; Bc250CommitVidPn does not. */
        Reset();
        CHECK(Commit()==STATUS_SUCCESS && (linkPathFlags & BC250_PATH_BLANK_UNTIL_PLANE)==0);
        Reset();
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_SUCCESS);
        CHECK((linkPathFlags & BC250_PATH_BLANK_UNTIL_PLANE)!=0);
        /* Static scaler with BLANK_UNTIL_PLANE and DcnWriteEnabled: blanks OTG under primary exclusive lock
         * (Invalidate=TRUE), sets CommitBlankPending, promotes UNCHANGED -> PLANE_PLAN/DRIVER. */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.DcnWriteEnabled=1;
        staticModesetOutcome=BC250_PATH_UNCHANGED;staticModesetPicture=BC250_PATH_PICTURE_KEPT;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_SUCCESS);
        CHECK(visCalls==1 && !visLast && d.CommitBlankPending==1);
        CHECK(primaryBegins==1 && primaryEnds==1 && !primaryDepth && visPrimaryDepth==1 && primaryLastInvalidate);
        CHECK(r.Outcome==BC250_PATH_PLANE_PLAN && r.Picture==BC250_PATH_PICTURE_DRIVER);
        /* Static scaler with PRESERVE_INHERITED|BLANK_UNTIL_PLANE at firmware size: INHERITED, no blank! */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.DcnWriteEnabled=1;d.Post.Width=1920;d.Post.Height=1080;
        staticModesetOutcome=BC250_PATH_UNCHANGED;staticModesetPicture=BC250_PATH_PICTURE_KEPT;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_SUCCESS);
        CHECK(!visCalls && !d.CommitBlankPending && !primaryBegins);
        CHECK(r.Outcome==BC250_PATH_INHERITED && r.Picture==BC250_PATH_PICTURE_KEPT);
        /* Static fixed pipe with BLANK_UNTIL_PLANE: blanks OTG under primary exclusive lock unless INHERITED. */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.DcnWriteEnabled=1;d.Modeset.InheritedFixed=1;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_SUCCESS);
        CHECK(visCalls==1 && !visLast && d.CommitBlankPending==1);
        CHECK(primaryBegins==1 && primaryEnds==1 && !primaryDepth && visPrimaryDepth==1 && primaryLastInvalidate);
        CHECK(r.Outcome==BC250_PATH_PLANE_PLAN && r.Picture==BC250_PATH_PICTURE_DRIVER);
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.DcnWriteEnabled=1;d.Modeset.InheritedFixed=1;
        staticInheritedOutcome=BC250_PATH_INHERITED;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_SUCCESS);
        CHECK(!visCalls && !d.CommitBlankPending && !primaryBegins && r.Outcome==BC250_PATH_INHERITED);
        /* Static route when DcnSetVisibility fails with no scaler mutation: REFUSED/UNKNOWN. */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.DcnWriteEnabled=1;visStatus=STATUS_UNSUCCESSFUL;
        staticModesetOutcome=BC250_PATH_UNCHANGED;staticModesetPicture=BC250_PATH_PICTURE_KEPT;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_UNSUCCESSFUL);
        CHECK(!d.ModeActive && !d.CommitBlankPending && r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_UNKNOWN);
        CHECK(primaryBegins==1 && primaryEnds==1 && !primaryDepth);
        /* Static scaler mutated (PLANE_PLAN) then DcnSetVisibility fails: must report INCOMPLETE, not REFUSED. */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.DcnWriteEnabled=1;visStatus=STATUS_UNSUCCESSFUL;
        staticModesetOutcome=BC250_PATH_PLANE_PLAN;staticModesetPicture=BC250_PATH_PICTURE_DRIVER;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_UNSUCCESSFUL);
        CHECK(!d.ModeActive && !d.CommitBlankPending && r.Outcome==BC250_PATH_INCOMPLETE && r.Picture==BC250_PATH_PICTURE_UNKNOWN);
        CHECK(primaryBegins==1 && primaryEnds==1 && !primaryDepth);
        /* Static routes when !VidPnFlipEnabled: BLANK_UNTIL_PLANE does not blank or hold CommitBlankPending. */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.DcnWriteEnabled=1;d.VidPnFlipEnabled=0;
        staticModesetOutcome=BC250_PATH_UNCHANGED;staticModesetPicture=BC250_PATH_PICTURE_KEPT;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_SUCCESS);
        CHECK(!visCalls && !d.CommitBlankPending && !primaryBegins && r.Outcome==BC250_PATH_UNCHANGED);
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.DcnWriteEnabled=1;d.VidPnFlipEnabled=0;d.Modeset.InheritedFixed=1;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_SUCCESS);
        CHECK(!visCalls && !d.CommitBlankPending && !primaryBegins && r.Outcome==BC250_PATH_UNCHANGED);
        /* Static route when WddmPrimaryExclusiveBeginClaim fails or End fails after blanking. */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.DcnWriteEnabled=1;primaryBeginFail=TRUE;
        staticModesetOutcome=BC250_PATH_PLANE_PLAN;staticModesetPicture=BC250_PATH_PICTURE_DRIVER;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_DEVICE_BUSY);
        CHECK(!d.ModeActive && !visCalls && r.Outcome==BC250_PATH_INCOMPLETE && r.Picture==BC250_PATH_PICTURE_UNKNOWN);
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.DcnWriteEnabled=1;primaryEndStatus=STATUS_UNSUCCESSFUL;
        staticModesetOutcome=BC250_PATH_UNCHANGED;staticModesetPicture=BC250_PATH_PICTURE_KEPT;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_UNSUCCESSFUL);
        CHECK(!d.ModeActive && r.Outcome==BC250_PATH_INCOMPLETE);
    }

    /* Commit (e): Active 0 on an added or modified path (no POWER_ONLY) records the modes and drives no signal. */
    {
        BC250_PATH_RESULT r;
        /* Connector route: Active 0 validates modes, calls link with Timing=NULL, records CommittedSource*,
         * ModeActive=FALSE, healthOpen=FALSE. */
        Reset();d.ModeActive=TRUE;linkOutcome=BC250_PATH_OFF;linkPicture=BC250_PATH_PICTURE_OFF;linkPrimaryPipes=0;
        CHECK(PathCommit(0u,&r)==STATUS_SUCCESS);
        CHECK(linkCalls==1 && linkTiming==NULL && !linkWidth && !linkHeight);
        CHECK(d.CommittedSourceWidth==1920 && d.CommittedSourceHeight==1080 && d.CommittedSourceFormat==21);
        CHECK(!d.ModeActive && !healthOpen && r.Outcome==BC250_PATH_OFF && r.Picture==BC250_PATH_PICTURE_OFF);
        /* Connector route: Active 0 with invalid timing still refuses and leaves CommittedSource* untouched. */
        Reset();vpTarget.VideoSignalInfo.PixelRate++;
        CHECK(PathCommit(0u,&r)==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED);
        CHECK(!linkCalls && d.CommittedSourceWidth==640 && d.CommittedSourceHeight==480);
        /* Static scaler: Active 0 validates modes, records CommittedSource*, skips ModesetCommitResult,
         * ModeActive=FALSE, UNCHANGED/PICTURE_OFF. */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.DcnWriteEnabled=1;d.ModeActive=TRUE;
        CHECK(PathCommit(0u,&r)==STATUS_SUCCESS);
        CHECK(!staticModesetCalls && !visCalls && !d.ModeActive && !healthOpen);
        CHECK(d.CommittedSourceWidth==1920 && d.CommittedSourceHeight==1080 && d.CommittedSourceFormat==21);
        CHECK(r.Owner==BC250_PATH_OWNER_STATIC && r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_OFF && !r.PrimaryPipes);
        /* Static scaler: Active 0 with unsupported mode still refuses. */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;staticScalingSupport=0;
        CHECK(PathCommit(0u,&r)==STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE);
        CHECK(!staticModesetCalls && d.CommittedSourceWidth==640 && d.CommittedSourceHeight==480);
        /* Static fixed pipe: Active 0 passes PathFlags without ACTIVE, leaves ModeActive=FALSE and no blank. */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.DcnWriteEnabled=1;d.Modeset.InheritedFixed=1;
        staticInheritedOutcome=BC250_PATH_UNCHANGED;staticInheritedPicture=BC250_PATH_PICTURE_OFF;staticInheritedPipes=0;
        CHECK(PathCommit(0u,&r)==STATUS_SUCCESS && staticInheritedCalls==1 && !visCalls && !d.ModeActive && !healthOpen);
        CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_OFF && !r.PrimaryPipes);
        /* Static scaler: Active 0 followed by POWER_ON (UNMODIFIED + Active 1) must commit and reopen presentation. */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.DcnWriteEnabled=1;d.ModeActive=TRUE;
        CHECK(PathCommit(0u,&r)==STATUS_SUCCESS && !staticModesetCalls && !d.ModeActive && !healthOpen);
        staticModesetOutcome=BC250_PATH_PLANE_PLAN;staticModesetPicture=BC250_PATH_PICTURE_DRIVER;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_POWER_ONLY,&r)==STATUS_SUCCESS);
        CHECK(staticModesetCalls==1 && d.ModeActive && healthOpen && audioCalls==1 && audioOn);
        /* Static fixed pipe: Active 0 followed by POWER_ON must invoke DisplayInheritedVidPn and reopen presentation. */
        Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.DcnWriteEnabled=1;d.Modeset.InheritedFixed=1;d.ModeActive=TRUE;
        staticInheritedOutcome=BC250_PATH_UNCHANGED;staticInheritedPicture=BC250_PATH_PICTURE_OFF;staticInheritedPipes=0;
        CHECK(PathCommit(0u,&r)==STATUS_SUCCESS && staticInheritedCalls==1 && !d.ModeActive && !healthOpen);
        staticInheritedOutcome=BC250_PATH_UNCHANGED;staticInheritedPicture=BC250_PATH_PICTURE_KEPT;staticInheritedPipes=1;
        CHECK(PathCommit(BC250_PATH_ACTIVE|BC250_PATH_POWER_ONLY,&r)==STATUS_SUCCESS);
        CHECK(staticInheritedCalls==2 && d.ModeActive && healthOpen && audioCalls==1 && audioOn);
        /* Empty-path detach with NULL VidPn handle must not call DxgkCbQueryVidPnInterface on connector or static scaler. */
        {
            BC250_PATH_INPUT in={0};
            in.TargetId=BC250_CHILD_UID;
            Reset();d.ModeActive=TRUE;linkOutcome=BC250_PATH_OFF;linkPicture=BC250_PATH_PICTURE_OFF;linkPrimaryPipes=0;
            CHECK(DisplayPathCommit(&d,NULL,&in,1,&r)==STATUS_SUCCESS);
            CHECK(vpQueries==0 && linkCalls==1 && linkTiming==NULL && r.Outcome==BC250_PATH_OFF);
            Reset();connectorEnabled=FALSE;allowStatic=TRUE;d.ModeActive=TRUE;
            CHECK(DisplayPathCommit(&d,NULL,&in,1,&r)==STATUS_SUCCESS);
            CHECK(vpQueries==0 && !d.ModeActive && r.Outcome==BC250_PATH_UNCHANGED);
            /* Render-only adapter: CommitVidPn accepts empty VidPN (NULL or 0 paths) and refuses >=1 path or missing interface; DisplayPathCommit refuses. */
            Reset();d.DisplayBackend=BC250_DISPLAY_BACKEND_NONE;d.ModeActive=TRUE;vpPaths=1;
            CHECK(Bc250CommitVidPn(&d,&call)==STATUS_NOT_SUPPORTED && !d.ModeActive && !linkCalls && vpQueries==1);
            vpPaths=0;d.ModeActive=TRUE;
            CHECK(Bc250CommitVidPn(&d,&call)==STATUS_SUCCESS && !d.ModeActive && !linkCalls && vpQueries==2);
            d.Dxgk.DxgkCbQueryVidPnInterface=NULL;d.ModeActive=TRUE;
            CHECK(Bc250CommitVidPn(&d,&call)==STATUS_NOT_SUPPORTED && !d.ModeActive && !linkCalls);
            call.hFunctionalVidPn=NULL;d.ModeActive=TRUE;
            CHECK(Bc250CommitVidPn(&d,&call)==STATUS_SUCCESS && !d.ModeActive && !linkCalls);
            d.Dxgk.DxgkCbQueryVidPnInterface=VpQuery;
            CHECK(Bc250CommitVidPn(NULL,&call)==STATUS_INVALID_PARAMETER);
            CHECK(Bc250CommitVidPn(&d,NULL)==STATUS_INVALID_PARAMETER);
            CHECK(DisplayPathCommit(&d,&vidpnHandle,&in,1,&r)==STATUS_NOT_SUPPORTED && r.Status==STATUS_NOT_SUPPORTED &&
                  r.Outcome==BC250_PATH_REFUSED && r.Owner==BC250_PATH_OWNER_NONE && !linkCalls && vpQueries==2);
        }
    }

    printf("connector commit: %u checks, %u failures\n",checks,failures);
    return failures ? 1 : 0;
}
