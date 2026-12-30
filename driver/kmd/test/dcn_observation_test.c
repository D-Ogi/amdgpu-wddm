/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Actual-source host controls. This MMIO model proves decoding/publication,
// not physical DCN latching or scan timing.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "regs.generated.h"
#include "dcn_2_0_1_sh_mask.h"
#include "display_backend.h"
typedef int32_t NTSTATUS;
typedef long LONG;
typedef unsigned long ULONG;
typedef unsigned UINT;
typedef uint64_t ULONGLONG;
typedef int64_t LONGLONG;
typedef long long LONG64;
typedef unsigned char BOOLEAN;
typedef void* HANDLE;
typedef UINT D3DDDI_VIDEO_PRESENT_TARGET_ID;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
typedef LARGE_INTEGER PHYSICAL_ADDRESS;
static long InterlockedCompareExchange(volatile long* p,long v,long expected){long o=*p;if(o==expected)*p=v;return o;}
static long InterlockedExchange(volatile long* p,long v){long o=*p;*p=v;return o;}
#define TRUE 1
#define FALSE 0
#include "otg_vsync.h"
/* The per-source scan-out records: the scan line of a second OTG reads the mode of the source that drives it. */
#include "source_scanout.h"
typedef struct {
    UINT VSyncTargetId; LARGE_INTEGER VSyncLast;
    ULONG SourceCount;
    BC250_SOURCE_SCANOUT Source[BC250_SCANOUT_SOURCES];
} BC250_WDDM;
typedef struct {
    void *Mmio;
    BOOLEAN VramEnabled, VidPnFlipEnabled;
    PHYSICAL_ADDRESS VramPhysical;
    ULONGLONG VramMcBase, VramLength;
    struct { LONG SourceHeight; } Modeset;
    struct { UINT Height; } Post,RuntimePost;
    BOOLEAN RuntimePostValid;
    volatile long CommittedVrrActive, CommittedVrrMaxVTotal;
    volatile LONG OtgActiveMask;
    BC250_OTG_VSYNC Otg[BC250_OTG_COUNT];
    BC250_DISPLAY_BACKEND DisplayBackend;
    BC250_WDDM *Wddm;
} BC250_DEVICE;
typedef struct { UINT VidPnTargetId; BOOLEAN InVerticalBlank; UINT ScanLine; } DXGKARG_GETSCANLINE;
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3u)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBu)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000Du)
#define NT_SUCCESS(s) ((s)>=0)
#define BC250_WDDM_VSYNC_MS 16
#define WddmDdiGetScanLine 0
#define GuardLog(...) ((void)0)
static unsigned checks, failures, clock_queries;
#define CHECK(x) do { ++checks; if(!(x)){++failures;printf("FAIL %d: %s\n",__LINE__,#x);} } while(0)
static struct {
    ULONGLONG inuse, next;
    ULONG blank, pending, bounds, total, position;
    unsigned reads, change_on;
    NTSTATUS status;
} model;
static NTSTATUS MmioDcnRead(const BC250_DEVICE *d,ULONG reg,ULONG *value)
{
    (void)d;
    if (++model.reads==model.change_on) model.inuse=model.next;
    if (!NT_SUCCESS(model.status)) return model.status;
    switch(reg){
    case BC250_REG_DMU_HUBP0_DCHUBP_CNTL: *value=model.blank;break;
    case BC250_REG_DMU_HUBPREQ0_DCSURF_SURFACE_EARLIEST_INUSE_HIGH: *value=(ULONG)(model.inuse>>32);break;
    case BC250_REG_DMU_HUBPREQ0_DCSURF_SURFACE_EARLIEST_INUSE: *value=(ULONG)model.inuse;break;
    case BC250_REG_DMU_HUBPREQ0_DCSURF_FLIP_CONTROL: *value=model.pending;break;
    case BC250_REG_DMU_OTG0_OTG_V_BLANK_START_END: *value=model.bounds;break;
    case BC250_REG_DMU_OTG0_OTG_V_TOTAL: *value=model.total;break;
    case BC250_REG_DMU_OTG0_OTG_STATUS_POSITION: *value=model.position;break;
    default:CHECK(0);return STATUS_INVALID_PARAMETER;
    }
    return STATUS_SUCCESS;
}
static BC250_WDDM* WddmOf(HANDLE h){return ((BC250_DEVICE*)h)->Wddm;}
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER *frequency)
{ LARGE_INTEGER now={1000000000};clock_queries++;frequency->QuadPart=1000000;return now; }
static int WddmFirstCalls(BC250_WDDM *w,int call){(void)w;(void)call;return 0;}
/* ACTUAL_SOURCE */
int main(void)
{
    BC250_WDDM w={0};BC250_DEVICE d={0};DXGKARG_GETSCANLINE line={0};
    ULONGLONG observed,old,next;unsigned phase,i;
    w.VSyncTargetId=0;d.Wddm=&w;d.Post.Height=1200;d.VidPnFlipEnabled=1;d.VramEnabled=1;d.Mmio=&model;d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;
    Bc250OtgBind(d.Otg,&d.OtgActiveMask,0u,0u,0u);
    // Exercise 8 and 12 GiB geometry and a high-dword address transition.
    d.VramPhysical.QuadPart=0x400000000ull;d.VramMcBase=0x800000000ull;
    for(i=0;i<2;i++){
        d.VramLength=(8ull+4ull*i)<<30;
        model.inuse=(ULONGLONG)d.VramPhysical.QuadPart+d.VramLength-0x100000;
        observed=0;CHECK(DcnReadScanoutAddress(&d,&observed)==STATUS_SUCCESS);
        CHECK(observed==d.VramMcBase+d.VramLength-0x100000);
        model.pending=0;CHECK(!DcnFlipPending(&d,observed));
        CHECK(DcnFlipPending(&d,observed-0x100000)); // cleared bit, old surface still in use
        model.pending=HUBPREQ0_DCSURF_FLIP_CONTROL__SURFACE_FLIP_PENDING_MASK;
        CHECK(DcnFlipPending(&d,observed));model.pending=0;
    }
    old=0x4fff00000ull;next=0x500100000ull;
    for(phase=1;phase<=3;phase++){
        model.inuse=old;model.next=next;model.reads=0;model.change_on=phase;
        CHECK(DcnReadScanoutAddress(&d,&observed)==STATUS_SUCCESS);
        CHECK(observed==d.VramMcBase+next-(ULONGLONG)d.VramPhysical.QuadPart);
        CHECK(model.reads<=6);
    }
    model.change_on=0;model.inuse=old;model.status=STATUS_DEVICE_NOT_READY;
    CHECK(DcnFlipPending(&d,d.VramMcBase+old-(ULONGLONG)d.VramPhysical.QuadPart));
    model.status=STATUS_SUCCESS;
    // Real geometry: 1235 total, 1200 active, blank wraps through counter zero.
    model.total=1234;model.bounds=(32u<<OTG0_OTG_V_BLANK_START_END__OTG_V_BLANK_END__SHIFT)|1232u;
    for(i=0;i<1235;i++){
        model.position=i;
        CHECK(Bc250WddmGetScanLine(&d,&line)==STATUS_SUCCESS);
        CHECK(line.InVerticalBlank==(i<32 || i>=1232));
        CHECK(line.ScanLine==((i<32 || i>=1232)?0:i-32));
    }
    // A non-wrapping blank interval and active image crossing counter zero.
    model.total=999;model.bounds=(200u<<OTG0_OTG_V_BLANK_START_END__OTG_V_BLANK_END__SHIFT)|100u;
    for(i=0;i<1000;i++){
        model.position=i;
        CHECK(Bc250WddmGetScanLine(&d,&line)==STATUS_SUCCESS);
        CHECK(line.InVerticalBlank==(i>=100 && i<200));
        CHECK(line.ScanLine==((i>=100 && i<200)?0:(i+800)%1000));
    }
    // A blank bound past the total: the registers are not those of a running mode.
    model.position=0;
    model.bounds=(200u<<OTG0_OTG_V_BLANK_START_END__OTG_V_BLANK_END__SHIFT)|1000u;
    CHECK(DcnReadScanLineForOtg(&d,0u,&line.InVerticalBlank,&line.ScanLine)==STATUS_DEVICE_NOT_READY);
    model.bounds=(1000u<<OTG0_OTG_V_BLANK_START_END__OTG_V_BLANK_END__SHIFT)|100u;
    CHECK(DcnReadScanLineForOtg(&d,0u,&line.InVerticalBlank,&line.ScanLine)==STATUS_DEVICE_NOT_READY);
    // Wave D2c: VRR extended front porch (nominal total <= line < CommittedVrrMaxVTotal) reports InBlank=TRUE, ScanLine=0.
    model.total=1124;model.bounds=(41u<<OTG0_OTG_V_BLANK_START_END__OTG_V_BLANK_END__SHIFT)|1121u;
    d.CommittedVrrActive=0;d.CommittedVrrMaxVTotal=0;
    model.position=1125;                                    // the first line past the total
    CHECK(DcnReadScanLineForOtg(&d,0u,&line.InVerticalBlank,&line.ScanLine)==STATUS_DEVICE_NOT_READY);
    d.CommittedVrrActive=1;d.CommittedVrrMaxVTotal=2250;
    for(model.position=1125;model.position<2250;model.position++)
        CHECK(Bc250WddmGetScanLine(&d,&line)==STATUS_SUCCESS && line.InVerticalBlank && line.ScanLine==0);
    model.position=2250;
    CHECK(DcnReadScanLineForOtg(&d,0u,&line.InVerticalBlank,&line.ScanLine)==STATUS_DEVICE_NOT_READY);
    model.position=41;
    CHECK(Bc250WddmGetScanLine(&d,&line)==STATUS_SUCCESS && !line.InVerticalBlank && line.ScanLine==0);
    // The same with a blank that does not wrap: the first line past the total is not an active line.
    model.total=998;model.bounds=(200u<<OTG0_OTG_V_BLANK_START_END__OTG_V_BLANK_END__SHIFT)|100u;
    model.position=998;
    CHECK(Bc250WddmGetScanLine(&d,&line)==STATUS_SUCCESS && !line.InVerticalBlank && line.ScanLine==798);
    model.position=999;
    CHECK(Bc250WddmGetScanLine(&d,&line)==STATUS_SUCCESS && line.InVerticalBlank && line.ScanLine==0);
    d.CommittedVrrActive=0;                                 // the limit counts only while the variable rate is on
    CHECK(DcnReadScanLineForOtg(&d,0u,&line.InVerticalBlank,&line.ScanLine)==STATUS_DEVICE_NOT_READY);
    d.CommittedVrrActive=0;d.CommittedVrrMaxVTotal=0;
    CHECK(clock_queries==0); // Hardware path never derives phase from stale VSyncLast.
    // Runtime height controls the software fallback independently of GOP.
    d.VidPnFlipEnabled=0;d.RuntimePostValid=TRUE;d.RuntimePost.Height=2160;
    w.VSyncLast.QuadPart=1000000000-8000;
    CHECK(Bc250WddmGetScanLine(&d,&line)==STATUS_SUCCESS);
    CHECK(!line.InVerticalBlank && line.ScanLine==1080 && d.Post.Height==1200);
    d.RuntimePostValid=FALSE;
    CHECK(Bc250WddmGetScanLine(&d,&line)==STATUS_SUCCESS && line.ScanLine==600);
    // Per-OTG GetScanLine: two targets carry independent software phases; unknown/unbound targets fail closed;
    // on hardware path OTG > 0 fails closed with STATUS_NOT_SUPPORTED until multi-pipe MMIO is wired.
    {
        DXGKARG_GETSCANLINE l0={0}, l1={0}, bad={0};
        Bc250OtgBind(d.Otg,&d.OtgActiveMask,0u,0x250001u,0u);
        Bc250OtgBind(d.Otg,&d.OtgActiveMask,1u,0x250002u,1u);
        d.Otg[0].SoftwareLastQpc.QuadPart=1000000000-4000;  // 1/4 frame -> line 300
        d.Otg[1].SoftwareLastQpc.QuadPart=1000000000-15600; // > 31/32 frame -> in vertical blank
        l0.VidPnTargetId=0x250001u; l1.VidPnTargetId=0x250002u; bad.VidPnTargetId=0x250099u;
        CHECK(Bc250WddmGetScanLine(&d,&l0)==STATUS_SUCCESS && !l0.InVerticalBlank && l0.ScanLine==300);
        CHECK(Bc250WddmGetScanLine(&d,&l1)==STATUS_SUCCESS && l1.InVerticalBlank);
        CHECK(Bc250WddmGetScanLine(&d,&bad)==STATUS_INVALID_PARAMETER);
        /* A target behind OTG > 0 measures its scan line against the mode of the source that drives it. Without a
           record, and with a record that holds no mode yet, it falls back to the committed source height. */
        d.Otg[1].SoftwareLastQpc.QuadPart=1000000000-4000;  /* 1/4 frame of whichever height applies */
        w.SourceCount=0;w.Source[1].ModeHeight=800;
        CHECK(Bc250WddmGetScanLine(&d,&l1)==STATUS_SUCCESS && !l1.InVerticalBlank && l1.ScanLine==300);
        w.SourceCount=2;
        CHECK(Bc250WddmGetScanLine(&d,&l1)==STATUS_SUCCESS && !l1.InVerticalBlank && l1.ScanLine==200);
        w.Source[1].ModeHeight=0;
        CHECK(Bc250WddmGetScanLine(&d,&l1)==STATUS_SUCCESS && !l1.InVerticalBlank && l1.ScanLine==300);
        w.SourceCount=0;
        d.Otg[1].SoftwareLastQpc.QuadPart=1000000000-15600;
        d.VidPnFlipEnabled=1;
        CHECK(Bc250WddmGetScanLine(&d,&l1)==STATUS_NOT_SUPPORTED);
        CHECK(DcnReadScanLineForOtg(&d,BC250_OTG_COUNT,&l1.InVerticalBlank,&l1.ScanLine)==STATUS_INVALID_PARAMETER);
        Bc250OtgUnbind(d.Otg,&d.OtgActiveMask,1u);
        CHECK(Bc250WddmGetScanLine(&d,&l1)==STATUS_INVALID_PARAMETER);
        d.VidPnFlipEnabled=0;
        Bc250OtgBind(d.Otg,&d.OtgActiveMask,0u,0u,0u);
        line.VidPnTargetId=0u;
    }
    // Per-OTG observation wrappers: OTG 0 delegates directly with identical MMIO read counts;
    // OTG != 0, out-of-range, or NULL arguments fail closed with zero MMIO reads.
    {
        unsigned r0, r_base, r_otg;
        ULONGLONG addr0 = 0, addr_bad = 0xDEADBEEFull;
        ULONGLONG expected_card = d.VramMcBase + old - (ULONGLONG)d.VramPhysical.QuadPart;
        model.inuse = old; model.pending = 0; model.status = STATUS_SUCCESS;
        model.blank = 0;
        r0 = model.reads; CHECK(DcnPlaneBlanked(&d) == 0); r_base = model.reads - r0;
        r0 = model.reads; CHECK(DcnPlaneBlankedForOtg(&d, 0u) == 0); r_otg = model.reads - r0;
        CHECK(r_otg == r_base && r_base == 1u);
        model.blank = HUBP0_DCHUBP_CNTL__HUBP_BLANK_EN_MASK;
        CHECK(DcnPlaneBlankedForOtg(&d, 0u) == 1);
        model.blank = 0;
        r0 = model.reads; CHECK(DcnReadScanoutAddress(&d, &addr0) == STATUS_SUCCESS); r_base = model.reads - r0;
        r0 = model.reads; CHECK(DcnReadScanoutAddressForOtg(&d, 0u, &observed) == STATUS_SUCCESS); r_otg = model.reads - r0;
        CHECK(r_otg == r_base && observed == addr0 && observed == expected_card);
        r0 = model.reads; CHECK(!DcnFlipPending(&d, expected_card)); r_base = model.reads - r0;
        r0 = model.reads; CHECK(!DcnFlipPendingForOtg(&d, 0u, expected_card)); r_otg = model.reads - r0;
        CHECK(r_otg == r_base);
        CHECK(DcnFlipPendingForOtg(&d, 0u, expected_card - 0x1000ull));
        /* Non-zero / out-of-range OTG and NULL pointers fail closed with ZERO MMIO reads. */
        r0 = model.reads;
        CHECK(DcnPlaneBlankedForOtg(&d, 1u) == -1);
        CHECK(DcnPlaneBlankedForOtg(&d, BC250_OTG_COUNT) == -1);
        CHECK(DcnPlaneBlankedForOtg(NULL, 0u) == -1);
        addr_bad = 0xDEADBEEFull;
        CHECK(DcnReadScanoutAddressForOtg(&d, 1u, &addr_bad) == STATUS_NOT_SUPPORTED && addr_bad == 0);
        addr_bad = 0xDEADBEEFull;
        CHECK(DcnReadScanoutAddressForOtg(&d, BC250_OTG_COUNT, &addr_bad) == STATUS_INVALID_PARAMETER && addr_bad == 0);
        addr_bad = 0xDEADBEEFull;
        CHECK(DcnReadScanoutAddressForOtg(NULL, 0u, &addr_bad) == STATUS_INVALID_PARAMETER && addr_bad == 0);
        CHECK(DcnReadScanoutAddressForOtg(&d, 0u, NULL) == STATUS_INVALID_PARAMETER);
        CHECK(DcnFlipPendingForOtg(&d, 1u, expected_card));
        CHECK(DcnFlipPendingForOtg(&d, BC250_OTG_COUNT, expected_card));
        CHECK(DcnFlipPendingForOtg(NULL, 0u, expected_card));
        CHECK(model.reads == r0);
    }
    // Non-DCN-2.01 display backends fail closed with STATUS_NOT_SUPPORTED and zero MMIO reads.
    {
        unsigned reads_before = model.reads, clock_before = clock_queries;
        d.DisplayBackend = BC250_DISPLAY_BACKEND_NONE;
        CHECK(DcnReadScanLineForOtg(&d,0u,&line.InVerticalBlank,&line.ScanLine)==STATUS_NOT_SUPPORTED && model.reads==reads_before);
        CHECK(Bc250WddmGetScanLine(&d,&line)==STATUS_NOT_SUPPORTED && model.reads==reads_before && clock_queries==clock_before);
        CHECK(Bc250WddmGetScanLine(NULL,&line)==STATUS_INVALID_PARAMETER);
        CHECK(Bc250WddmGetScanLine(&d,NULL)==STATUS_INVALID_PARAMETER);
        d.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
        CHECK(DcnReadScanLineForOtg(&d,0u,&line.InVerticalBlank,&line.ScanLine)==STATUS_NOT_SUPPORTED && model.reads==reads_before);
        d.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_2_01;
    }
    printf("DCN observation: %u checks, %u failures\n",checks,failures);
    return failures?1:0;
}
