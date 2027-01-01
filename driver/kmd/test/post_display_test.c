/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Actual-source restore plus CPU writes. Does not trigger a bugcheck or prove
// hardware idle/reset; models the already-running single DCN pipe only.
#include <stdio.h>
#include "display_start.h"     /* BD-341: the display-start state */
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
/* The generated allow lists, as mmio.c and display_io.c compile them: the register stubs below refuse what the real
 * accessors refuse (BD-090: a write the flip list does not hold failed every firmware restore on the lab and passed
 * here). Their block also holds the DCN name table, whose type is bc250kmd.h's (a kernel header): the same two fields. */
typedef struct _BC250_DCN_REG_INFO { const char* Name; unsigned long Offset; } BC250_DCN_REG_INFO;
#define BC250_REGS_WITH_TABLES
#define BC250_REGS_WITH_DISPLAY_TABLES
#include "regs.generated.h"
#include "dcn_2_0_1_sh_mask.h"
#include "plane_format.h"
#include "display_io.h"
#include "dcn_translate.h"
#include "display_rotation.h"
#include "dcn_scale.h"      /* BD-223: BC250_SCALER_PLAN, the shape argument of the write sequence */
#include "display_backend.h"
#include "display_lifecycle.h"
#ifndef BC250_OTG_COUNT
#define BC250_OTG_COUNT 4u
#endif
typedef int32_t NTSTATUS;
typedef unsigned long ULONG;
typedef long LONG;
typedef unsigned UINT;
typedef uint64_t ULONGLONG;
typedef size_t SIZE_T;
typedef unsigned char UCHAR;
typedef int BOOLEAN;
typedef void* PVOID;
typedef unsigned D3DDDIFORMAT;
typedef unsigned D3DDDI_VIDEO_PRESENT_TARGET_ID;
typedef const void* PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS;
typedef struct { long long QuadPart; } PHYSICAL_ADDRESS;
typedef struct { UINT Width,Height,Pitch; D3DDDIFORMAT ColorFormat; PHYSICAL_ADDRESS PhysicAddress; } DXGK_DISPLAY_INFORMATION;
typedef struct _BC250_DEVICE {
    BOOLEAN VramEnabled;PHYSICAL_ADDRESS VramPhysical;ULONGLONG VramLength,VramMcBase;
    void *Mmio,*Framebuffer;
    SIZE_T FramebufferLength;
    DXGK_DISPLAY_INFORMATION Post,RuntimePost;
    UCHAR* RuntimeFramebuffer;
    SIZE_T RuntimeFramebufferLength;
    PHYSICAL_ADDRESS RuntimeFramebufferPhysical;
    volatile long RuntimeDisplayChanged,RuntimePostValid;
    volatile long StartVisibilityPending;
    volatile long CommitBlankPending;
    BOOLEAN DcnWriteEnabled,DcnFirmwareKnown,DcnDiverged,SystemDisplayReady,DcnBlanked;
    ULONG DcnFirmwarePitch,DcnCurrentPitch;
    ULONGLONG DcnFirmwareAddress,DcnCurrentAddress;
    volatile long DcnLockTimeouts;
    /* M15.14: the plane format state (dcn.c DcnCaptureFirmwareFormat). */
    ULONG DcnFirmwareSurfaceConfig,DcnFirmwareHubpretControl,DcnFirmwareCnvcFormat;
    BOOLEAN DcnPlaneFormats;
    ULONG DcnPlaneFormat;
    /* BD-197: the connector commit's DET plane-1 base, which the format registers keep after a commit. */
    BOOLEAN DcnPipeConnector;
    ULONG DcnPipeDetPlane1;
    ULONG Rotation;                 /* BD-247: the committed path rotation value */
    unsigned long DisplayStart;      /* BD-341: display_start.h */
    volatile long CommittedVrrActive;
    ULONG PendingVrrVTotalMin, PendingVrrVTotalMax;
    BC250_DISPLAY_BACKEND DisplayBackend;
    const BC250_DCN_CAPS* DcnCaps;
    BOOLEAN VidPnFlipEnabled;
    volatile LONG RetainedPowerPhase;
    volatile LONG OtgActiveMask;
    BC250_DISPLAY_LIFECYCLE DisplayLifecycle;
} BC250_DEVICE;
#include "connector_surface.h"
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_DEVICE_BUSY ((NTSTATUS)0x80000011u)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3u)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000Du)
#define STATUS_IO_TIMEOUT ((NTSTATUS)0xC00000B5u)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBu)
#define STATUS_DEVICE_DATA_ERROR ((NTSTATUS)0xC000009Cu)
#define STATUS_ACCESS_DENIED ((NTSTATUS)0xC0000022u)
#define NT_SUCCESS(s) ((s)>=0)
#define BC250_CHILD_UID 0x250001
#define D3DDDI_ID_UNINITIALIZED 0xffffffffu
#define D3DDDIFMT_UNKNOWN 0
#define D3DDDIFMT_X8R8G8B8 22
#define D3DDDIFMT_A8R8G8B8 21
#define BC250_DCNFLIP_POLL_MAX_US 50000ul
#define BC250_DCN_VISIBILITY_POLL_MAX_US 100000ul
#define BC250_DCNFLIP_POLL_STEP_US 100
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define min(a,b) ((a)<(b)?(a):(b))
#define RtlZeroMemory(p,n) memset(p,0,n)
#define RtlCopyMemory(d,s,n) memcpy(d,s,n)
static unsigned checks,failures;
#define CHECK(x) do {++checks;if(!(x)){++failures;printf("FAIL %d: %s\n",__LINE__,#x);}}while(0)
static struct {
    ULONG pitch,flip,surface,high,blank,dbuf,hubp,black,frame;
    unsigned blank_reads,unstable_blank;
    ULONG config,crossbar,cnvc;unsigned format_reads,format_writes;   /* M15.14: the plane format registers */
    ULONGLONG requested,scanned;
    unsigned elapsed,latch_delay,writes;
    int locked,triggered,never_latch;
} model;
static int plane_is_blank;
static long InterlockedIncrement(volatile long *v){return ++*v;}
static long InterlockedCompareExchange(volatile long* v,long n,long old){long r=*v;if(r==old)*v=n;return r;}
static long InterlockedExchange(volatile long* v,long n){long r=*v;*v=n;return r;}
/* The firmware's lit HUBP0 (facts M86, and "display inherited: ... hubp 000F1002" on unit A): NO_OUTSTANDING_REQ,
 * TTU_DISABLE and XRQ_NO_OUTSTANDING_REQ set, HUBP_BLANK_EN clear. Every case starts from it. */
#define FIRMWARE_HUBP (HUBP0_DCHUBP_CNTL__HUBP_NO_OUTSTANDING_REQ_MASK|HUBP0_DCHUBP_CNTL__HUBP_TTU_DISABLE_MASK| \
                       HUBP0_DCHUBP_CNTL__HUBP_XRQ_NO_OUTSTANDING_REQ_MASK)
static unsigned denied_writes,hubp_writes;
static NTSTATUS TestOpsVisUnsupported(BC250_DEVICE*d,BOOLEAN v,BOOLEAN o,BOOLEAN*t)
{(void)d;(void)v;(void)o;if(t)*t=FALSE;return STATUS_NOT_SUPPORTED;}
typedef struct { NTSTATUS (*SetVisibilityCore)(BC250_DEVICE*,BOOLEAN,BOOLEAN,BOOLEAN*); } BC250_DISPLAY_OPS;
static const BC250_DISPLAY_OPS g_test_display_ops={TestOpsVisUnsupported};
static const BC250_DISPLAY_OPS* Bc250DisplayOpsOf(const BC250_DEVICE*d){(void)d;return &g_test_display_ops;}
static int listed(const unsigned long* table,unsigned long count,ULONG reg)
{
    unsigned long i;
    for(i=0;i<count;i++)if(table[i]==reg)return 1;
    return 0;
}
static NTSTATUS ModelRead(const BC250_DEVICE*d,ULONG reg,ULONG*out)
{
    switch(reg){
    case BC250_REG_DMU_OTG0_OTG_BLANK_CONTROL:
        *out=model.blank;
        if(model.unstable_blank && ++model.blank_reads==2)*out^=OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
        break;
    case BC250_REG_DMU_HUBP0_DCHUBP_CNTL:*out=model.hubp;break;
    case BC250_REG_DMU_OTG0_OTG_DOUBLE_BUFFER_CONTROL:*out=model.dbuf;break;
    /* BD-195: a hide reads OTG_MASTER_EN first. The firmware's OTG runs in every case here. */
    case BC250_REG_DMU_OTG0_OTG_CONTROL:*out=OTG0_OTG_CONTROL__OTG_MASTER_EN_MASK;break;
    case BC250_REG_DMU_OTG0_OTG_BLACK_COLOR:*out=model.black;break;
    case BC250_REG_DMU_OTG0_OTG_STATUS_FRAME_COUNT:*out=++model.frame;break;
    case BC250_REG_DMU_FMT0_FMT_CONTROL:*out=0;break;
    case BC250_REG_DMU_MPC_OUT0_CSC_MODE:*out=0;break;
    case BC250_REG_DMU_OTG0_OTG_MASTER_UPDATE_LOCK:*out=model.locked?OTG0_OTG_MASTER_UPDATE_LOCK__UPDATE_LOCK_STATUS_MASK:0;break;
    case BC250_REG_DMU_HUBPREQ0_DCSURF_FLIP_CONTROL:*out=model.flip;break;
    case BC250_REG_DMU_HUBPREQ0_DCSURF_SURFACE_CONTROL:*out=model.surface;break;
    case BC250_REG_DMU_HUBPREQ0_DCSURF_SURFACE_PITCH:*out=model.pitch;break;
    case BC250_REG_DMU_HUBPREQ0_DCSURF_SURFACE_EARLIEST_INUSE:*out=(ULONG)model.scanned;break;
    case BC250_REG_DMU_HUBPREQ0_DCSURF_SURFACE_EARLIEST_INUSE_HIGH:*out=(ULONG)(model.scanned>>32);break;
    /* M15.14: read only when the start captured the firmware's format (d->DcnPlaneFormats). */
    case BC250_REG_DMU_HUBP0_DCSURF_SURFACE_CONFIG:CHECK(d->DcnPlaneFormats);model.format_reads++;*out=model.config;break;
    case BC250_REG_DMU_HUBPRET0_HUBPRET_CONTROL:CHECK(d->DcnPlaneFormats);model.format_reads++;*out=model.crossbar;break;
    case BC250_REG_DMU_CNVC_CFG0_CNVC_SURFACE_PIXEL_FORMAT:CHECK(d->DcnPlaneFormats);model.format_reads++;*out=model.cnvc;break;
    default:CHECK(0);return STATUS_INVALID_PARAMETER;
    }return STATUS_SUCCESS;
}
/* mmio.c MmioDcnRead: g_MmioDcnAllow. */
static NTSTATUS MmioDcnRead(const BC250_DEVICE*d,ULONG reg,ULONG*out)
{
    *out=0;
    if(!d->Mmio)return STATUS_DEVICE_NOT_READY;
    if(!listed(g_MmioDcnAllow,BC250_MMIO_DCN_ALLOW_COUNT,reg))return STATUS_ACCESS_DENIED;
    return ModelRead(d,reg,out);
}
static NTSTATUS ModelWrite(const BC250_DEVICE*d,ULONG reg,ULONG value)
{
    model.writes++;
    switch(reg){
    case BC250_REG_DMU_HUBP0_DCHUBP_CNTL:
        hubp_writes++;model.hubp=value;plane_is_blank=(value&HUBP0_DCHUBP_CNTL__HUBP_BLANK_EN_MASK)!=0;break;
    case BC250_REG_DMU_OTG0_OTG_BLANK_CONTROL:
        model.blank=value&~OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
        if(value&OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK)model.blank|=OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
        break;
    case BC250_REG_DMU_OTG0_OTG_DOUBLE_BUFFER_CONTROL:model.dbuf=value;break;
    case BC250_REG_DMU_OTG0_OTG_BLACK_COLOR:model.black=value;break;
    case BC250_REG_DMU_OTG0_OTG_MASTER_UPDATE_LOCK:model.locked=value!=0;break;
    case BC250_REG_DMU_HUBPREQ0_DCSURF_FLIP_CONTROL:model.flip=value;break;
    case BC250_REG_DMU_HUBPREQ0_DCSURF_SURFACE_CONTROL:model.surface=value;break;
    case BC250_REG_DMU_HUBPREQ0_DCSURF_SURFACE_PITCH:model.pitch=value;break;
    case BC250_REG_DMU_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH:model.high=value;break;
    case BC250_REG_DMU_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS:
        model.requested=((ULONGLONG)model.high<<32)|value;model.flip|=HUBPREQ0_DCSURF_FLIP_CONTROL__SURFACE_FLIP_PENDING_MASK;break;
    case BC250_REG_DMU_OTG0_OTG_TRIGA_MANUAL_TRIG:model.triggered=1;CHECK(!model.locked);break;
    /* M15.14: written inside the lock, and only when the start captured the firmware's format. */
    case BC250_REG_DMU_HUBP0_DCSURF_SURFACE_CONFIG:CHECK(model.locked && d->DcnPlaneFormats);model.format_writes++;model.config=value;break;
    case BC250_REG_DMU_HUBPRET0_HUBPRET_CONTROL:CHECK(model.locked && d->DcnPlaneFormats);model.format_writes++;model.crossbar=value;break;
    case BC250_REG_DMU_CNVC_CFG0_CNVC_SURFACE_PIXEL_FORMAT:CHECK(model.locked && d->DcnPlaneFormats);model.format_writes++;model.cnvc=value;break;
    default:CHECK(0);return STATUS_INVALID_PARAMETER;
    }return STATUS_SUCCESS;
}
/* mmio.c MmioDcnWriteEx: the flip list, g_MmioDcnWriteAllow (M87), and nothing else. */
static NTSTATUS MmioDcnWriteEx(const BC250_DEVICE*d,ULONG reg,ULONG value,BOOLEAN quiet)
{
    CHECK(quiet); // No logging/kernel-lock path is reachable from bugcheck.
    if(!d->Mmio || !d->DcnWriteEnabled)return STATUS_DEVICE_NOT_READY;
    if(!listed(g_MmioDcnWriteAllow,BC250_MMIO_DCN_WRITE_ALLOW_COUNT,reg)){denied_writes++;return STATUS_ACCESS_DENIED;}
    return ModelWrite(d,reg,value);
}
/* Display modes (modeset.c): after the firmware surface is back, the bugcheck screen gets the native viewport.
 * Counted here; the modeset host suite tests what it writes. It must run only after a successful restore. */
static unsigned modeset_restores;
static void ModesetRestoreQuiet(BC250_DEVICE*d){CHECK(!d->DcnDiverged);++modeset_restores;}
/* DcnStop (BD-090): the PnP stop's restore with its self-check lines. ModesetStop and DcnUnmapScanout are counted;
 * GuardLog keeps the lines as the ring gets them. */
static unsigned modeset_stops,scanout_unmaps;
static NTSTATUS modeset_stop_status;    /* the native-shape restore's result (modeset.c ModesetStop) */
static NTSTATUS ModesetStop(BC250_DEVICE*d){(void)d;++modeset_stops;return modeset_stop_status;}
static void DcnUnmapScanout(BC250_DEVICE*d){(void)d;++scanout_unmaps;}
/* dcn_cursor.c (dcn_cursor_test.c tests the cursor itself): the bugcheck screen turns the hardware pointer off before
 * its restore, and DcnStop stops it before the scan-out mapping goes. */
static unsigned cursor_offs,cursor_stops,cursor_stop_unmaps;
static void DcnCursorOffQuiet(BC250_DEVICE*d){(void)d;++cursor_offs;}
static void DcnCursorStop(BC250_DEVICE*d){(void)d;++cursor_stops;cursor_stop_unmaps=scanout_unmaps;}
static char guard_lines[8][192];
static unsigned guard_count;
static void GuardLog(const char* format,...)
{
    va_list args;
    va_start(args,format);
    vsnprintf(guard_lines[guard_count%8],sizeof(guard_lines[0]),format,args);
    va_end(args);
    guard_count++;
}
static int logged(const char* line)
{
    unsigned i;
    for(i=0;i<guard_count && i<8;i++)if(!strcmp(guard_lines[i],line))return 1;
    printf("missing line: %s\n",line);
    for(i=0;i<guard_count && i<8;i++)printf("    have: %s\n",guard_lines[i]);
    return 0;
}
static void KeStallExecutionProcessor(ULONG us)
{
    CHECK(us==1 || us==100);model.elapsed+=us;
    if(model.triggered && !plane_is_blank){
        // The pending bit can clear before the in-use address catches up.
        if(model.elapsed>=100)model.flip&=~HUBPREQ0_DCSURF_FLIP_CONTROL__SURFACE_FLIP_PENDING_MASK;
        if(!model.never_latch && model.elapsed>=model.latch_delay)model.scanned=model.requested;
    }
}
/* dcn.c RuntimeRead and RuntimeWrite: the pipe's own lists, g_MmioDisplayAllow and g_MmioDisplayWriteAllow. */
static long RuntimeRead(void* c,unsigned long o,unsigned long* v)
{
    const BC250_DEVICE* d=c;
    *v=0;
    if(!d->Mmio)return STATUS_DEVICE_NOT_READY;
    if(!listed(g_MmioDisplayAllow,BC250_MMIO_DISPLAY_ALLOW_COUNT,o))return STATUS_ACCESS_DENIED;
    return ModelRead(d,o,v);
}
static long RuntimeWrite(void* c,unsigned long o,unsigned long v)
{
    const BC250_DEVICE* d=c;
    if(!d->Mmio || !d->DcnWriteEnabled)return STATUS_DEVICE_NOT_READY;
    if(!listed(g_MmioDisplayWriteAllow,BC250_MMIO_DISPLAY_WRITE_ALLOW_COUNT,o)){denied_writes++;return STATUS_ACCESS_DENIED;}
    return ModelWrite(d,o,v);
}
static void RuntimeStall(void* c,unsigned long us){(void)c;KeStallExecutionProcessor(us);}
static unsigned plane_blanks,plane_unblanks;
static long Bc250Dcn201PlaneBlank(BC250_DISP_IO* io,int blank)
{
    (void)io;
    plane_is_blank=blank;
    if(blank) ++plane_blanks;
    else { ++plane_unblanks; CHECK(model.blank&OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK); }
    return STATUS_SUCCESS;
}
/* Writer authorization is explicit. Its refusal must precede every write; no application address leaves WDDM. */
static struct {
    NTSTATUS status;
    unsigned resumes,writes_at_resume;
    int blank_at_resume;ULONGLONG requested_at_resume;
} writer;
#ifndef BC250_SCANOUT_SOURCE_UNBOUND
#define BC250_SCANOUT_SOURCE_UNBOUND 0u
#endif
static NTSTATUS WddmWriterResumeClaim(BC250_DEVICE*d,const BC250_WRITER_CLAIM*claim)
{
    (void)d;CHECK(claim!=NULL && claim->Epoch!=0ul);
    ++writer.resumes;writer.blank_at_resume=plane_is_blank;writer.requested_at_resume=model.requested;
    writer.writes_at_resume=model.writes;
    return writer.status;
}
/* BD-223: no write sequence of these paths carries a plane shape, and their pipe is never scaled for a plane, so
 * the shape step writes nothing (dcn.c DcnPlaneShapeLocked with NULL and DcnPlaneScaled FALSE). */
static NTSTATUS DcnPlaneShapeLocked(BC250_DEVICE *d,const BC250_SCALER_PLAN *shape,ULONG pitch)
{(void)d;(void)pitch;return shape?STATUS_INVALID_PARAMETER:STATUS_SUCCESS;}
/* ACTUAL_SOURCE */
static void init(BC250_DEVICE*d,ULONG*fb)
{
    memset(d,0,sizeof(*d));memset(&model,0,sizeof(model));memset(fb,0,96);
    memset(&writer,0,sizeof(writer));plane_is_blank=0;
    model.hubp=FIRMWARE_HUBP;denied_writes=hubp_writes=0;guard_count=0;modeset_stops=scanout_unmaps=0;
    modeset_stop_status=STATUS_SUCCESS;
    cursor_offs=cursor_stops=cursor_stop_unmaps=0;
    d->Mmio=&model;d->Framebuffer=fb;d->FramebufferLength=96;
    d->VramEnabled=TRUE;d->VramPhysical.QuadPart=0x400000000ll;d->VramLength=0x100000000ull;
    d->Post.Width=4;d->Post.Height=3;d->Post.Pitch=32;d->Post.ColorFormat=D3DDDIFMT_X8R8G8B8;
    d->DcnWriteEnabled=1;d->DcnFirmwareKnown=1;d->DcnFirmwarePitch=32;d->DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;d->DcnCaps=&Bc250DcnCaps201;
    d->DcnFirmwareAddress=0x470000000ull;d->DcnCurrentAddress=0x480000000ull;d->DcnDiverged=1;
    model.scanned=d->DcnCurrentAddress;model.pitch=15;model.latch_delay=300;
}
/* The record the DCN 3.1.4 bring-up writes once OTG0 scan-out is verified (phoenix_dcn314.c): the confirmed
   POST handover target of a backend with more than one Windows child. */
static void RecordVerifiedPostTarget(BC250_DEVICE*d)
{
    BC250_POST_TARGET rec;
    memset(&rec,0,sizeof(rec));
    rec.Flags=BC250_POST_TARGET_FLAG_CPU_VERIFIED;
    rec.TargetId=BC250_DISPLAY_FIRST_UID;
    rec.Width=d->Post.Width;rec.Height=d->Post.Height;rec.Pitch=d->Post.Pitch;
    rec.ColorFormat=(ULONG)d->Post.ColorFormat;
    rec.PhysicalAddress=(ULONGLONG)d->Post.PhysicAddress.QuadPart;
    rec.CpuLength=(ULONGLONG)d->FramebufferLength;
    (void)Bc250PostTargetRecord(&d->DisplayLifecycle.PostTarget,&rec);
}
int main(void)
{
    BC250_DEVICE d;ULONG fb[24],src[8]={1,2,3,4,5,6,7,8};UINT width,height;D3DDDIFORMAT fmt;unsigned writes,restores;
    const BC250_WRITER_CLAIM claim={BC250_SCANOUT_SOURCE_UNBOUND,0u,1ul};
    init(&d,fb);
    CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_SUCCESS);
    CHECK(d.SystemDisplayReady && width==4 && height==3 && fmt==D3DDDIFMT_X8R8G8B8);
    CHECK(cursor_offs==1);
    CHECK(model.scanned==d.DcnFirmwareAddress && model.elapsed==300 && !d.DcnDiverged);
    CHECK(d.DcnCurrentAddress==d.DcnFirmwareAddress && d.DcnCurrentPitch==32);
    CHECK(modeset_restores==1);
    Bc250SystemDisplayWrite(&d,src,4,2,16,1,1);
    CHECK(fb[9]==1 && fb[10]==2 && fb[11]==3 && fb[17]==5 && fb[18]==6 && fb[19]==7);
    CHECK(fb[8]==0 && fb[12]==0 && fb[20]==0); // preserve pitch padding and clipped right edge
    writes=model.writes;CHECK(DcnRestorePostDisplay(&d,&claim)==STATUS_SUCCESS);CHECK(model.writes==writes);
    // BD-247: a rotated path. The OS draws the logical screen (3x4 here), and each block turns onto the 4x3
    // firmware surface counter-clockwise: at 90 degrees logical (x,y) is physical (y, 2-x).
    restores=modeset_restores;
    init(&d,fb);d.Rotation=2;
    CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_SUCCESS);
    CHECK(d.SystemDisplayReady && width==3 && height==4 && fmt==D3DDDIFMT_X8R8G8B8);
    Bc250SystemDisplayWrite(&d,src,2,2,8,1,1);
    CHECK(fb[9]==1 && fb[1]==2 && fb[10]==3 && fb[2]==4 && fb[0]==0 && fb[8]==0 && fb[17]==0);
    memset(fb,0,96);Bc250SystemDisplayWrite(&d,src,2,2,8,2,3);     // clipped to x<3 and y<4: one pixel
    CHECK(fb[3]==1 && fb[1]==0 && fb[11]==0);
    memset(fb,0,96);Bc250SystemDisplayWrite(&d,src,2,2,8,3,0);CHECK(fb[0]==0 && fb[16]==0); // past the logical width
    init(&d,fb);d.Rotation=3;
    CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_SUCCESS && width==4 && height==3);
    Bc250SystemDisplayWrite(&d,src,2,1,8,0,0);CHECK(fb[19]==1 && fb[18]==2 && fb[0]==0);
    init(&d,fb);d.Rotation=4;
    CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_SUCCESS && width==3 && height==4);
    Bc250SystemDisplayWrite(&d,src,2,1,8,0,0);CHECK(fb[3]==1 && fb[11]==2 && fb[0]==0);
    init(&d,fb);d.Rotation=6;       // an offset is never committed; the screen stays unrotated
    CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_SUCCESS && width==4 && height==3);
    modeset_restores=restores;      // the counts below are those of the cases without a rotation
    // Mid-publication crash: diverged flag has not been published, cached POST is valid.
    init(&d,fb);d.DcnDiverged=0;
    CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_SUCCESS);
    CHECK(model.scanned==d.DcnFirmwareAddress && model.writes!=0);
    // Late in-use latch never arrives despite pending clear: do not claim restore.
    init(&d,fb);model.never_latch=1;
    CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_IO_TIMEOUT);
    CHECK(!d.SystemDisplayReady && d.DcnDiverged && width==0 && height==0 && fmt==D3DDDIFMT_UNKNOWN);
    CHECK(model.elapsed==50000 && model.scanned!=d.DcnFirmwareAddress);
    CHECK(modeset_restores==2); // a failed restore leaves the scaler alone
    Bc250SystemDisplayWrite(&d,src,4,2,16,0,0);CHECK(fb[0]==0);
    init(&d,fb);d.DcnWriteEnabled=0;
    CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_DEVICE_NOT_READY);
    CHECK(!d.SystemDisplayReady && model.writes==0);
    // A hidden source must become visible for bugcheck and POST handover.
    init(&d,fb);d.DcnBlanked=TRUE;
    model.blank=OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK|OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
    CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_SUCCESS);
    CHECK(d.SystemDisplayReady && !d.DcnBlanked && !(model.blank&OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK));
    CHECK(model.scanned==d.DcnFirmwareAddress);
    // Visibility can change before the first flip; that path must also unblank.
    init(&d,fb);d.DcnFirmwareKnown=FALSE;d.DcnDiverged=FALSE;d.DcnBlanked=TRUE;
    model.blank=OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK|OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
    CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_SUCCESS);
    CHECK(d.SystemDisplayReady && !d.DcnBlanked && model.writes==1);
    // Hardware blank can survive while a new software context starts at false.
    init(&d,fb);d.DcnBlanked=FALSE;
    model.blank=OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK|OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
    CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_SUCCESS);
    CHECK(d.SystemDisplayReady && !d.DcnBlanked && !(model.blank&OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK));
    // Untouched basic-display path needs no MMIO or programming.
    init(&d,fb);d.DcnFirmwareKnown=0;d.DcnDiverged=0;d.Mmio=NULL;
    CHECK(Bc250SystemDisplayEnable(&d,D3DDDI_ID_UNINITIALIZED,NULL,&width,&height,&fmt)==STATUS_SUCCESS);
    CHECK(d.SystemDisplayReady && model.writes==0);
    Bc250SystemDisplayWrite(&d,src,4,1,8,0,0);CHECK(fb[0]==1 && fb[1]==2 && fb[2]==0);
    // M15.14: a plane a client flip left in R8G8B8A8 or R10G10B10A2 goes back to the firmware's format with the
    // firmware's address, in the same locked update, and the bugcheck screen is B8G8R8A8 again.
    {
        static const ULONG cfg[3]={8,8,10},xbar[3]={0x00E40000ul,0x00B40000ul,0x00B40000ul},cnv[3]={8,8,10};
        unsigned i;
        for(i=0;i<3;i++){
            init(&d,fb);
            d.DcnPlaneFormats=TRUE;d.DcnPlaneFormat=i+1;
            d.DcnFirmwareSurfaceConfig=0x308;d.DcnFirmwareHubpretControl=0x00E4000Ful;d.DcnFirmwareCnvcFormat=8;
            model.config=0x300|cfg[i];model.crossbar=0x0000000Ful|xbar[i];model.cnvc=cnv[i];
            CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_SUCCESS);
            CHECK(d.SystemDisplayReady && model.scanned==d.DcnFirmwareAddress && !d.DcnDiverged);
            CHECK(model.config==0x308 && model.crossbar==0x00E4000Ful && model.cnvc==8 && model.format_writes==3);
            CHECK(d.DcnPlaneFormat==BC250_PLANE_FORMAT_ARGB8888);
        }
        // Only the format differs: the address and pitch are the firmware's already, and the check still sees it.
        init(&d,fb);
        d.DcnPlaneFormats=TRUE;d.DcnPlaneFormat=BC250_PLANE_FORMAT_ABGR8888;
        d.DcnFirmwareSurfaceConfig=8;d.DcnFirmwareHubpretControl=0x00E40000ul;d.DcnFirmwareCnvcFormat=8;
        model.scanned=d.DcnFirmwareAddress;model.pitch=7;model.config=8;model.crossbar=0x00B40000ul;model.cnvc=8;
        CHECK(DcnRestorePostDisplay(&d,&claim)==STATUS_SUCCESS);
        CHECK(model.crossbar==0x00E40000ul && model.format_writes==3 && d.DcnPlaneFormat==BC250_PLANE_FORMAT_ARGB8888);
        // Already the firmware's surface in the firmware's format: verified by reads, nothing written.
        writes=model.writes;
        CHECK(DcnRestorePostDisplay(&d,&claim)==STATUS_SUCCESS);CHECK(model.writes==writes && model.format_reads>=6);
    }
    // Changed geometry must never silently fall back to the old GOP mapping.
    init(&d,fb);d.RuntimeDisplayChanged=1;
    CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_DEVICE_NOT_READY);
    CHECK(model.writes==0 && !d.SystemDisplayReady);
    d.SystemDisplayReady=TRUE;Bc250SystemDisplayWrite(&d,src,4,1,16,0,0);CHECK(fb[0]==0);
    // Runtime geometry remains distinct from immutable boot geometry.
    d.RuntimePost=d.Post;d.RuntimePost.Width=2;d.RuntimePost.Height=2;
    d.RuntimeFramebuffer=(UCHAR*)fb;d.RuntimeFramebufferLength=96;
    d.RuntimeFramebufferPhysical.QuadPart=0x490000000ll;
    d.RuntimePost.PhysicAddress=d.RuntimeFramebufferPhysical;d.RuntimePostValid=1;
    d.DcnPlaneFormats=TRUE;d.DcnFirmwareSurfaceConfig=8;
    d.DcnFirmwareHubpretControl=0x00E40000ul;d.DcnFirmwareCnvcFormat=8;
    writes=modeset_restores;
    CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_SUCCESS);
    CHECK(width==2 && height==2 && model.scanned==0x490000000ull && d.Post.Width==4);
    CHECK(modeset_restores==writes && plane_blanks==1 && plane_unblanks==1);
    Bc250SystemDisplayWrite(&d,src,4,1,16,0,0);CHECK(fb[0]==1 && fb[1]==2 && fb[2]==0);
    // Ordinary allocation handoff preserves OTG visibility, but must release
    // HUBP so a later application flip can scan out without a cold unblank.
    // Authorization must precede writes, with no application address exported to this helper.
    model.blank=OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK|OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
    memset(&writer,0,sizeof(writer));model.requested=0x123000;writes=model.writes;
    CHECK(DcnRuntimeSurface(&d,FALSE,&claim)==STATUS_SUCCESS);
    CHECK(plane_unblanks==2 && (model.blank&OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK));
    CHECK(writer.resumes==1 && writer.writes_at_resume==writes && writer.requested_at_resume==0x123000);
    CHECK(model.scanned==0x490000000ull);
    memset(&writer,0,sizeof(writer));
    // Hardware visibility wins over a deliberately stale software cache.
    model.blank=0;d.DcnBlanked=TRUE;model.elapsed=0;model.scanned=0;
    CHECK(DcnRuntimeSurface(&d,FALSE,&claim)==STATUS_SUCCESS);
    CHECK(!d.DcnBlanked && !model.blank && !plane_is_blank);
    model.never_latch=1;model.elapsed=0;model.scanned=0;
    CHECK(DcnRuntimeSurface(&d,TRUE,&claim)==STATUS_IO_TIMEOUT);
    // The surface poll has its original 50 ms bound; initial and cleanup black
    // each observe a full model frame with one 100 us counter poll.
    CHECK(plane_is_blank && plane_unblanks==4 && model.elapsed==50200);
    CHECK(d.DcnBlanked && (model.blank&OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK));
    {
        BC250_LINK_SURFACE saved,refused;
        init(&d,fb);d.VramEnabled=TRUE;d.VramPhysical.QuadPart=0x400000000ll;d.VramLength=0x100000000ull;
        memset(&writer,0,sizeof(writer));
        d.DcnPlaneFormats=TRUE;d.DcnFirmwareSurfaceConfig=8;
        d.DcnFirmwareHubpretControl=0x00E40000;d.DcnFirmwareCnvcFormat=8;
        model.config=8;model.crossbar=0x00E40000;model.cnvc=8;model.pitch=7;
        model.scanned=0x480000000ull;
        CHECK(DcnLinkSurfaceCapture(&d,4,3,&saved)==STATUS_SUCCESS);
        CHECK(saved.Physical==model.scanned && saved.Physical!=d.DcnFirmwareAddress && saved.Pitch==32);
        CHECK(saved.Visible==1);
        CHECK(model.writes==0);
        model.blank=OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK;
        CHECK(DcnLinkSurfaceCapture(&d,4,3,&refused)==STATUS_DEVICE_BUSY && !refused.Physical);
        model.blank=0;model.unstable_blank=1;model.blank_reads=0;
        CHECK(DcnLinkSurfaceCapture(&d,4,3,&refused)==STATUS_DEVICE_BUSY && !refused.Physical);
        model.unstable_blank=0;model.hubp=HUBP0_DCHUBP_CNTL__HUBP_BLANK_EN_MASK;
        CHECK(DcnLinkSurfaceCapture(&d,4,3,&refused)==STATUS_SUCCESS && !refused.Visible);
        model.hubp=0;
        model.blank=OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK|OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
        CHECK(DcnLinkSurfaceCapture(&d,4,3,&refused)==STATUS_SUCCESS && !refused.Visible);
        model.blank=0;
        model.flip=HUBPREQ0_DCSURF_FLIP_CONTROL__SURFACE_FLIP_PENDING_MASK;
        CHECK(DcnLinkSurfaceCapture(&d,4,3,&refused)==STATUS_DEVICE_BUSY && refused.Physical==0);
        model.flip=0;model.scanned=0x500000000ull;
        CHECK(DcnLinkSurfaceCapture(&d,4,3,&refused)==STATUS_INVALID_PARAMETER && refused.Physical==0);
        model.scanned=0x480000000ull;model.config=0xff;
        CHECK(DcnLinkSurfaceCapture(&d,4,3,&refused)==STATUS_INVALID_PARAMETER);
        model.config=8;model.scanned=0x490000000ull;fb[0]=0x12345678;
        d.RuntimeFramebuffer=(UCHAR*)fb;d.RuntimeFramebufferLength=96;
        d.RuntimeFramebufferPhysical.QuadPart=0x490000000ll;
        // A stale application snapshot is never a restore candidate, even if its memory range is valid.
        writes=model.writes;
        CHECK(DcnLinkSurfaceRestore(&d,&saved,&claim)==STATUS_DEVICE_NOT_READY && model.writes==writes);
        saved.Physical=(ULONGLONG)d.RuntimeFramebufferPhysical.QuadPart;
        CHECK(DcnLinkSurfaceRestore(&d,&saved,&claim)==STATUS_SUCCESS);
        CHECK(model.scanned==saved.Physical && !model.blank && !plane_is_blank && fb[0]==0x12345678);
        CHECK(!d.RuntimePostValid); // inherited rollback uses explicit reserved geometry, not RuntimePost.
        saved.Visible=0;
        CHECK(DcnLinkSurfaceRestore(&d,&saved,&claim)==STATUS_SUCCESS);
        CHECK(d.DcnBlanked && plane_is_blank==0);
        model.never_latch=1;model.elapsed=0;model.scanned=0;saved.Visible=1;
        CHECK(DcnLinkSurfaceRestore(&d,&saved,&claim)==STATUS_IO_TIMEOUT);
        CHECK(d.DcnBlanked && plane_is_blank && fb[0]==0x12345678 && writer.resumes==3);
        // Every normal restore entry must abort before writes if Resume cannot acquire its section.
        model.never_latch=0;writer.status=STATUS_DEVICE_NOT_READY;writes=model.writes;
        CHECK(DcnLinkSurfaceRestore(&d,&saved,&claim)==STATUS_DEVICE_NOT_READY && model.writes==writes);
        d.RuntimePost=d.Post;d.RuntimePost.PhysicAddress=d.RuntimeFramebufferPhysical;d.RuntimePostValid=1;
        CHECK(DcnRuntimeSurface(&d,TRUE,&claim)==STATUS_DEVICE_NOT_READY && model.writes==writes);
        d.RuntimeDisplayChanged=0;
        CHECK(DcnRestorePostDisplay(&d,&claim)==STATUS_DEVICE_NOT_READY && model.writes==writes);
        // Only the explicit OS-serialized entry bypasses normal writer authorization.
        model.scanned=d.DcnFirmwareAddress;model.pitch=d.DcnFirmwarePitch/4-1;model.flip=0;
        CHECK(DcnRestorePostDisplaySerialized(&d)==STATUS_SUCCESS);
        CHECK(model.scanned==d.DcnFirmwareAddress);
        writer.status=STATUS_SUCCESS;model.elapsed=0;saved.Physical+=4096;writes=model.writes;
        CHECK(DcnLinkSurfaceRestore(&d,&saved,&claim)==STATUS_DEVICE_NOT_READY && model.writes==writes);

    }
    // BD-197 step 2: a runtime mode takes every plane format, so a client flip can leave its plane in R8G8B8A8.
    // Every exit puts ARGB8888 back in the same locked update as the address: the connector's surface apply
    // (DcnRuntimeSurface TRUE), suspend (FALSE), stop and reset (serialized) and the bugcheck screen, and the D3
    // paths: the connector's suspend (ConnectorLinkSuspend: DcnRuntimeSurface FALSE, or DcnRestorePostDisplay on
    // the inherited pipe) and the inherited pipe's own D3 and viewport grow (modeset.c: DcnFlipToFirmwareSurface).
    // Each keeps the pipe owner's other fields: the firmware's, and the connector commit's DET plane-1 base. The
    // inherited pipe after a commit of its own mode (RuntimeDisplayChanged 0) keeps the commit's DET as well.
    {
        const ULONG det=HUBPRET0_HUBPRET_CONTROL__DET_BUF_PLANE1_BASE_ADDRESS_MASK;
        const ULONG cbcr=HUBPRET0_HUBPRET_CONTROL__CROSSBAR_SRC_CB_B_MASK|HUBPRET0_HUBPRET_CONTROL__CROSSBAR_SRC_CR_R_MASK;
        const ULONG fwCrossbar=0x5AE4100Ful;   /* spare bits, the crossbar, PACK_3TO2 and a DET base of 0x00F */
        const ULONG restored=(fwCrossbar&~det)|0x2A5ul;
        unsigned exit;
        for(exit=0;exit<8;exit++){
            /* 0-3 and 5 on the runtime mode, 4, 6 and 7 on the inherited pipe; 2-4 are the serialized OS callbacks */
            const int runtime=exit<4 || exit==5,serialized=exit>=2 && exit<=4;
            NTSTATUS status;
            init(&d,fb);memset(&writer,0,sizeof(writer));
            d.RuntimeFramebuffer=(UCHAR*)fb;d.RuntimeFramebufferLength=96;
            d.RuntimeFramebufferPhysical.QuadPart=0x490000000ll;
            if(runtime){
                d.RuntimePost=d.Post;d.RuntimePost.Width=2;d.RuntimePost.Height=2;
                d.RuntimePost.PhysicAddress=d.RuntimeFramebufferPhysical;d.RuntimePostValid=1;d.RuntimeDisplayChanged=1;
            }
            d.DcnPlaneFormats=TRUE;d.DcnPlaneFormat=BC250_PLANE_FORMAT_ABGR8888;
            d.DcnFirmwareSurfaceConfig=0x308;d.DcnFirmwareHubpretControl=fwCrossbar;d.DcnFirmwareCnvcFormat=8;
            d.DcnPipeConnector=TRUE;d.DcnPipeDetPlane1=0x2A5;
            model.config=0x308;model.cnvc=8;model.crossbar=(restored&~cbcr)|0x00B00000ul;   /* ABGR8888 */
            if(exit==0)status=DcnRuntimeSurface(&d,TRUE,&claim);
            else if(exit==1)status=DcnRuntimeSurface(&d,FALSE,&claim);
            else if(exit==2)status=DcnRestorePostDisplaySerialized(&d);
            else if(exit<=4)status=Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt);
            else if(exit<=6)status=DcnFlipToFirmwareSurface(&d,&claim);
            else status=DcnRestorePostDisplay(&d,&claim);
            CHECK(status==STATUS_SUCCESS);
            CHECK(model.scanned==(runtime?0x490000000ull:d.DcnFirmwareAddress));
            CHECK(model.config==0x308 && model.cnvc==8 && model.crossbar==restored && model.format_writes==3);
            CHECK(d.DcnPlaneFormat==BC250_PLANE_FORMAT_ARGB8888);
            CHECK(writer.resumes==(serialized?0u:1u));   /* only the serialized OS callbacks skip the writer gate */
            if(!runtime)CHECK(model.hubp==FIRMWARE_HUBP && !hubp_writes && !denied_writes);   /* the firmware's HUBP0 */
        }
    }
    // BD-090 (31 line; unit A 2026-10-21 18:44Z native, 18:48Z 800x600): the PnP stop of a desktop whose flips left
    // the plane on another surface, with no runtime mode (changed 0, valid 0) and the OS's visibility off. DcnStop puts
    // the firmware surface back, shows it, and leaves HUBP0 as the firmware lit it. f50880f4 took the firmware's
    // HUBP_TTU_DISABLE for a blank of its own and wrote DCHUBP_CNTL through the flip list, so every such stop ended
    // "verified firmware scanout status 0xC0000022" and Windows got no POST display. The scaled firmware mode (BD-155)
    // takes the same branch with another pitch.
    {
        static const struct { UINT width,height,pitch; } modes[2]={{4,3,32},{2,3,16}};
        char line[192];
        unsigned i;
        init(&d,fb);
        // The stubs hold the real lists: the flip list refuses DCHUBP_CNTL, the pipe's own list takes it.
        CHECK(MmioDcnWriteEx(&d,BC250_REG_DMU_HUBP0_DCHUBP_CNTL,FIRMWARE_HUBP,TRUE)==STATUS_ACCESS_DENIED);
        CHECK(RuntimeWrite(&d,BC250_REG_DMU_HUBP0_DCHUBP_CNTL,FIRMWARE_HUBP)==STATUS_SUCCESS && model.hubp==FIRMWARE_HUBP);
        for(i=0;i<2;i++){
            init(&d,fb);
            d.Post.Width=modes[i].width;d.Post.Height=modes[i].height;d.Post.Pitch=modes[i].pitch;
            d.DcnFirmwarePitch=modes[i].pitch;d.RuntimeFramebufferPhysical.QuadPart=0x490000000ll;
            d.DcnBlanked=TRUE;
            model.blank=OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK|OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
            CHECK(DcnStop(&d)==STATUS_SUCCESS);
            CHECK(model.scanned==d.DcnFirmwareAddress &&
                  ((model.pitch&HUBPREQ0_DCSURF_SURFACE_PITCH__PITCH_MASK)+1)*4==modes[i].pitch);
            CHECK(!d.DcnDiverged && d.DcnCurrentAddress==d.DcnFirmwareAddress && d.DcnCurrentPitch==modes[i].pitch);
            CHECK(!d.DcnBlanked && !(model.blank&OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK));
            CHECK(model.hubp==FIRMWARE_HUBP && !hubp_writes && !denied_writes);
            CHECK(scanout_unmaps==1 && modeset_stops==1 && writer.resumes==0);
            CHECK(cursor_stops==1 && !cursor_stop_unmaps);
            CHECK(logged("dcnflip: stop: firmware surface changed 0 valid 0 runtime 0 reserved 490000000"));
            snprintf(line,sizeof(line),
                "dcnflip: stop: firmware known 1 diverged 1 address 470000000 pitch %u post pitch %u hubp 000F1002",
                modes[i].pitch,modes[i].pitch);
            CHECK(logged(line));
            CHECK(logged("dcnflip: stop: verified firmware scanout status 0x00000000"));
        }
        // The scan-out is the firmware surface already: verified by reads, the register untouched, the source shown.
        init(&d,fb);d.DcnDiverged=FALSE;model.scanned=d.DcnFirmwareAddress;model.pitch=d.DcnFirmwarePitch/4-1;
        d.DcnBlanked=TRUE;
        model.blank=OTG0_OTG_BLANK_CONTROL__OTG_BLANK_DATA_EN_MASK|OTG0_OTG_BLANK_CONTROL__OTG_CURRENT_BLANK_STATE_MASK;
        CHECK(DcnStop(&d)==STATUS_SUCCESS && !model.triggered);
        CHECK(model.hubp==FIRMWARE_HUBP && !hubp_writes && !denied_writes && !d.DcnBlanked);
        CHECK(logged("dcnflip: stop: verified firmware scanout status 0x00000000"));
        // This driver's own blank (a detach or a fault: HUBP_BLANK_EN with HUBP_TTU_DISABLE) is undone through the
        // pipe's list, as hubp1_set_blank(false) does, and the address latches once the plane fetches again.
        init(&d,fb);model.hubp=FIRMWARE_HUBP|HUBP0_DCHUBP_CNTL__HUBP_BLANK_EN_MASK;plane_is_blank=1;
        CHECK(DcnStop(&d)==STATUS_SUCCESS && model.scanned==d.DcnFirmwareAddress);
        CHECK(model.hubp==(FIRMWARE_HUBP&~HUBP0_DCHUBP_CNTL__HUBP_TTU_DISABLE_MASK) && hubp_writes==1 && !denied_writes);
        CHECK(!plane_is_blank && !d.DcnDiverged);
        CHECK(logged("dcnflip: stop: firmware known 1 diverged 1 address 470000000 pitch 32 post pitch 32 hubp 000F1003"));
        CHECK(logged("dcnflip: stop: verified firmware scanout status 0x00000000"));
        // ISM (verify-15-28, 26): the native-shape restore after the surface. Before, ModesetStop dropped its status
        // and DcnStop answered the surface's alone, so a failed restore reported a successful handoff and the next
        // owner got a scaled pipe. Now a failed shape fails the handoff, and a failed surface stays the first cause.
        init(&d,fb);d.DcnDiverged=FALSE;model.scanned=d.DcnFirmwareAddress;model.pitch=d.DcnFirmwarePitch/4-1;
        modeset_stop_status=STATUS_IO_TIMEOUT;
        CHECK(DcnStop(&d)==STATUS_IO_TIMEOUT && modeset_stops==1);
        CHECK(logged("dcnflip: stop: verified firmware scanout status 0x00000000"));
        CHECK(logged("dcnflip: stop: native shape restore 0xC00000B5 fails the handoff"));
        init(&d,fb);d.DcnFirmwareKnown=0;modeset_stop_status=STATUS_IO_TIMEOUT;
        {
            NTSTATUS stopped=DcnStop(&d);
            CHECK(!NT_SUCCESS(stopped) && stopped!=STATUS_IO_TIMEOUT && modeset_stops==1);
            // The surface's line is the last one: no shape line replaced the first cause.
            CHECK(guard_count && strstr(guard_lines[(guard_count-1)%8],"verified firmware scanout status")!=NULL);
        }
        init(&d,fb);d.DcnDiverged=FALSE;model.scanned=d.DcnFirmwareAddress;model.pitch=d.DcnFirmwarePitch/4-1;
        CHECK(DcnStop(&d)==STATUS_SUCCESS && modeset_stops==1);
        // BD-341: a start without a firmware display has no firmware surface and no native shape to put back. The
        // stop turns the pointer off and unmaps, writes no register and reports success, so that the release can
        // answer "no display" by itself instead of a failed restore.
        init(&d,fb);d.DisplayStart=BC250_DISPLAY_START_NO_POST;memset(&d.Post,0,sizeof(d.Post));d.DcnFirmwareKnown=0;
        {
            unsigned before=model.writes;
            CHECK(DcnStop(&d)==STATUS_SUCCESS && modeset_stops==0 && model.writes==before && !hubp_writes);
            CHECK(scanout_unmaps==1 && cursor_stops==1);
            CHECK(logged("dcnflip: stop: no firmware display to restore"));
        }
        // A runtime mode of such a start is this driver's own surface, and its restore still runs.
        init(&d,fb);d.DisplayStart=BC250_DISPLAY_START_NO_POST;d.RuntimeDisplayChanged=1;
        (void)DcnStop(&d);
        CHECK(modeset_stops==1 && !logged("dcnflip: stop: no firmware display to restore"));
        // Non-DCN-2.01 display backends skip DCN 2.01 MMIO and modeset stop cleanly, and
        // fail closed on DcnRestorePostDisplaySerialized without touching VRR or MMIO.
        {
            unsigned before;
            init(&d,fb);d.DisplayBackend=BC250_DISPLAY_BACKEND_NONE;d.CommittedVrrActive=1;before=model.writes;
            CHECK(DcnRestorePostDisplaySerialized(&d)==STATUS_NOT_SUPPORTED && d.CommittedVrrActive==1 && model.writes==before && !hubp_writes);
            CHECK(DcnStop(&d)==STATUS_SUCCESS && modeset_stops==0 && model.writes==before && !hubp_writes && scanout_unmaps==1 && cursor_stops==0);
            init(&d,fb);d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_3_1_4;d.CommittedVrrActive=1;before=model.writes;
            CHECK(DcnRestorePostDisplaySerialized(&d)==STATUS_NOT_SUPPORTED && d.CommittedVrrActive==1 && model.writes==before && !hubp_writes);
            CHECK(DcnStop(&d)==STATUS_SUCCESS && modeset_stops==0 && model.writes==before && !hubp_writes && scanout_unmaps==1 && cursor_stops==0);
        }
    }
    // Ordinary restore cannot bypass startup blanking, but a validated crash
    // display is an explicit ownership transfer and must remain available.
    init(&d,fb);plane_is_blank=0;d.StartVisibilityPending=1;
    CHECK(DcnRestorePostDisplay(&d,&claim)==STATUS_SUCCESS);
    CHECK(d.StartVisibilityPending && d.DcnBlanked);
    CHECK(Bc250SystemDisplayEnable(&d,3,NULL,&width,&height,&fmt)==STATUS_NOT_SUPPORTED);
    CHECK(d.StartVisibilityPending && d.DcnBlanked);
    CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_SUCCESS);
    CHECK(!d.StartVisibilityPending && !d.DcnBlanked && d.SystemDisplayReady);
    // DCN 3.1.4 on the firmware surface: the scan-out never left it, so the callback succeeds and no DCN 2.01 restore
    // runs. With flips enabled or with a runtime surface the picture is somewhere else, and the callback refuses.
    // The backend carries two Windows children, so the handover needs the confirmed target the bring-up records
    // (phoenix_dcn314.c); the child uid of the inventory is a fallback for a single-child adapter alone.
    {
        unsigned writes_before, restore_before, kind;
        for(kind=0;kind<3;kind++) {
            init(&d,fb);
            d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_3_1_4;
            d.Post.PhysicAddress.QuadPart=(long long)d.DcnFirmwareAddress;
            RecordVerifiedPostTarget(&d);
            if(kind==1) d.VidPnFlipEnabled=TRUE;
            if(kind==2) {
                d.RuntimePost=d.Post;d.RuntimeFramebuffer=d.Framebuffer;d.RuntimeFramebufferLength=d.FramebufferLength;
                d.RuntimePostValid=1;
            }
            writes_before=model.writes; restore_before=modeset_restores;
            width=99;height=88;fmt=D3DDDIFMT_UNKNOWN;
            CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==
                  (kind==0 ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED));
            if(kind==0) CHECK(d.SystemDisplayReady && width==d.Post.Width && height==d.Post.Height && fmt==d.Post.ColorFormat);
            else CHECK(!d.SystemDisplayReady && width==0 && height==0 && fmt==D3DDDIFMT_UNKNOWN);
            CHECK(model.writes==writes_before && modeset_restores==restore_before);
        }
        // Without that confirmed target the multi-child backend refuses rather than guesses which child the
        // firmware lit: the inventory answers no single child, so there is no handover surface to admit.
        init(&d,fb);
        d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_3_1_4;
        writes_before=model.writes; restore_before=modeset_restores;
        width=99;height=88;fmt=D3DDDIFMT_UNKNOWN;
        CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_NOT_SUPPORTED);
        CHECK(!d.SystemDisplayReady && width==0 && height==0 && fmt==D3DDDIFMT_UNKNOWN);
        CHECK(model.writes==writes_before && modeset_restores==restore_before);
    }
    // Render-only adapters fail closed on SystemDisplayEnable without touching DCN/cursor/modeset.
    {
        unsigned writes_before, cursor_before, restore_before;
        init(&d,fb);
        writes_before=model.writes; cursor_before=cursor_stops; restore_before=modeset_restores;
        d.DisplayBackend=BC250_DISPLAY_BACKEND_NONE;
        d.SystemDisplayReady=TRUE;
        width=99;height=88;fmt=D3DDDIFMT_X8R8G8B8;
        CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_NOT_SUPPORTED);
        CHECK(!d.SystemDisplayReady && width==0 && height==0 && fmt==D3DDDIFMT_UNKNOWN);
        CHECK(model.writes==writes_before && cursor_stops==cursor_before && modeset_restores==restore_before);
        CHECK(Bc250SystemDisplayEnable(NULL,BC250_CHILD_UID,NULL,&width,&height,&fmt)==STATUS_INVALID_PARAMETER);
        CHECK(Bc250SystemDisplayEnable(&d,BC250_CHILD_UID,NULL,NULL,&height,&fmt)==STATUS_INVALID_PARAMETER);
        /* SystemDisplayWrite must still refuse on render-only even if SystemDisplayReady were forced TRUE. */
        {
            UCHAR roSrc[4]={0x11,0x22,0x33,0x44};
            d.SystemDisplayReady=TRUE;
            fb[0]=0x5Au;
            Bc250SystemDisplayWrite(NULL,roSrc,1,1,4,0,0);
            Bc250SystemDisplayWrite(&d,roSrc,1,1,4,0,0);
            CHECK(fb[0]==0x5Au);
        }
    }
    printf("post display restore: %u checks, %u failures\n",checks,failures);return failures?1:0;
}
