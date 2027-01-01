/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Software transaction tests, not hardware validation. The included functions
 * are extracted unchanged from connector_link.c. Numerical planning and MMIO
 * implementations have separate real-source gates; this model tests ownership,
 * propagation, transaction order, cancellation and recovery at their boundary. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include "../dcn_scale.h"
#include "../dcn_caps.h"
#include "../hdr10_policy.h"
#include "../vrr_policy.h"
#include "../pcon_policy.h"
#include "../dsc_policy.h"
#include "../regs.generated.h"
#include "dcn_2_0_1_sh_mask.h"
#include "../flip_state.h"
#include "../display_lifecycle.h"
#include "../plane_format.h"
#include "../display_modes.h"    /* BD-407: the plan classes, and the pitch rule of a primary by pixel size */
#include "../dpaux.h"
#include "../../shim/bc250_sink.h"
#include "../../shim/bc250_atom_firmware.h"
#include "../../shim/bc250_link_atom.h"
#include "../../shim/bc250_hdmi_link.h"
#include "../../shim/bc250_dcn201_pipe.h"
#include "../../shim/bc250_optc.h"
/* BD-177: BC250_LOG_TEXT, so the refusal line is proved to fit the ring instead of assuming it. */
#include "../bc250kmd_escape.h"
#include "../../shim/bc250_dp_train.h"
#include "../../shim/bc250_dp_pcon.h"
#include "../../shim/bc250_dp_dsc.h"
#include "../../shim/bc250_dp_cec.h"
#include "../../shim/bc250_dp_phy.h"
#include "../../shim/bc250_dp_stream.h"
#include "../../shim/dpcd_constants.inc"

typedef unsigned long ULONG;
typedef long LONG, NTSTATUS;
typedef unsigned UINT;
typedef unsigned char UCHAR, BOOLEAN, KIRQL;
typedef unsigned long long ULONGLONG;
typedef long long LONGLONG;
typedef size_t SIZE_T;
typedef void* PKTHREAD;
typedef int D3DKMDT_VIDPN_PRESENT_PATH_SCALING, XSTATE_SAVE;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct {
    ULONGLONG PixelRate;
    struct { UINT Numerator, Denominator; } HSyncFreq, VSyncFreq;
    struct { ULONG cx, cy; } ActiveSize, TotalSize;
    unsigned VideoStandard, ScanLineOrdering;
} D3DKMDT_VIDEO_SIGNAL_INFO;
typedef struct {
    ULONG Width, Height, Pitch, ColorFormat, TargetId;
    LARGE_INTEGER PhysicAddress;
} TEST_POST;
#pragma warning(push)
#pragma warning(disable: 4201)
typedef union {
    struct {
        ULONG HardwareAccess : 1;
        ULONG DeviceStatusQuery : 1;
        ULONG ChangeFrameLatency : 1;
        ULONG NoAdapterSynchronization : 1;
        ULONG Reserved : 28;
    };
    ULONG Value;
} D3DDDI_ESCAPEFLAGS;
#pragma warning(pop)
#include "../connector_diag.h"
#include "../dcn_cursor_shape.h"
#include "../device_profile.h"
#include "../display_backend.h"
#include "../display_lifecycle.h"
#include "device_rows.h"
#define _NTDDK_ 1
typedef void* PVOID;
#include "../display_bridge.h"
#define RTL_NUMBER_OF(a) (sizeof(a)/sizeof((a)[0]))
typedef struct {
    volatile LONG Running,Enabled,Suspended,Generation;
    unsigned Debounce,Idle;
    struct { unsigned Saved; } Hpd;
    volatile LONG Pending,RxPending,HdrMetaPending,VrrStatePending;
    volatile LONG Interrupts,RxInterrupts,Workers,Discoveries,Stale,Refusals;
    volatile LONG Notifications,NotifyFailures,DiscoveryRetries;
    ULONG StartStatus,StartKind,StartAdapter,StartLimit,StartTargets,StartAccepted;
    unsigned Lock;BC250_CONNECTOR_OPEN_DIAG FirstOpen;BC250_CONNECTOR_TARGET_DIAG FirstAttempt;
        BC250_CONNECTOR_FAILURE_DIAG FirstFailure;BC250_CONNECTOR_RECOVERY_DIAG FirstRecovery;
        unsigned CecLock;BC250_DP_CEC_STATE Cec;} BC250_CONNECTOR;
typedef struct _BC250_DEVICE {
    ULONG* Mmio;
    ULONG PciId;
    const BC250_DCN_CAPS* DcnCaps;
    volatile LONG CommittedWireBpc, CommittedHdr10;
    volatile LONG CommittedVrrActive, CommittedVrrMinVTotal, CommittedVrrMaxVTotal;
    volatile LONG LastProgrammedVTotalMin, LastProgrammedVTotalMax;
    ULONG PendingVrrVTotalMin, PendingVrrVTotalMax;
    BC250_VRR_RANGE CommittedVrrRange;
    BC250_TARGET_TIMING CommittedVrrTiming;
    struct { ULONG AdjustedColorimetry[12]; ULONG SdrWhiteLevel; } TargetColor[BC250_DISPLAY_MAX_TARGETS];
    const BC250_DEVICE_PROFILE* Profile;
    BC250_DISPLAY_BACKEND DisplayBackend;
    const BC250_DISPLAY_BRIDGE_OPS* DisplayBridgeOps;
    PVOID DisplayBridgeContext;
    BOOLEAN DcnWriteEnabled, VidPnFlipEnabled, SourceVisible, ModeActive, InheritedSignalValid;
    volatile LONG StartVisibilityPending;
    volatile LONG CommitBlankPending;
    D3DKMDT_VIDEO_SIGNAL_INFO InheritedSignal;
    void* ConnectorLink;
    NTSTATUS ConnectorLinkCleanup;
    void* HdmiLinkContext;
    void* Psp;
    unsigned PspSessionLock;
    BOOLEAN MmioPspEnabled,GpuStopUnconfirmed;
    BOOLEAN DcnPrimary64;       /* BD-407: the start plans the 64-bit class (dcn.c DcnCaptureFirmwareFormat) */
    void* Framebuffer;
    SIZE_T FramebufferLength;
    unsigned char* RuntimeFramebuffer;
    ULONGLONG RuntimeFramebufferLength;
    LARGE_INTEGER RuntimeFramebufferPhysical;
    TEST_POST Post, RuntimePost;
    volatile LONG RuntimePostValid, RuntimeDisplayChanged;
    BC250_DISPLAY_LIFECYCLE DisplayLifecycle;
    struct { volatile LONG SourceWidth, SourceHeight; ULONG Scaling,InheritedSupport;NTSTATUS InheritedPipeStatus;BC250_INHERITED_PIPE InheritedPipe; BC250_AUX_PATH Aux0; } Modeset;
    BC250_CONNECTOR Connector;
    struct { unsigned DxgkCbSynchronizeExecution; } Dxgk;
    struct { unsigned Lock; ULONG PortId, OsManufacturer, OsProduct; } DpAudio;
    struct { int Readers; } StartHealth;
} BC250_DEVICE;
#include "../connector_surface.h"
#include "../connector_handoff.h"
#include "../display_path.h"
typedef struct { volatile LONG References; ULONG Generation; BC250_SINK Sink; } BC250_CONNECTOR_SNAPSHOT;
#define TRUE 1
#define FALSE 0
#define PASSIVE_LEVEL 0
#define DISPATCH_LEVEL 2
#define KernelMode 0
#define Executive 0
#define STATUS_TIMEOUT ((long)0x102)
#define POOL_FLAG_NON_PAGED 0
#define STATUS_INSUFFICIENT_RESOURCES ((long)0xc000009a)
#define STATUS_ACCESS_DENIED ((long)0xc0000022)
#define STATUS_SUCCESS 0L
#define STATUS_NOT_SUPPORTED ((long)0xc00000bb)
#define STATUS_INVALID_PARAMETER ((long)0xc000000d)
#define STATUS_DEVICE_NOT_READY ((long)0xc00000a3)
#define STATUS_DEVICE_DATA_ERROR ((long)0xc000009c)
#define STATUS_IO_DEVICE_ERROR ((long)0xc0000185)
#define STATUS_DEVICE_BUSY ((long)0x80000011)
#define STATUS_INVALID_DEVICE_STATE ((long)0xc0000184)
#define STATUS_RETRY ((long)0xc000022d)
#define STATUS_GRAPHICS_INVALID_STRIDE ((long)0xc01e033c)
#define STATUS_GRAPHICS_INVALID_VIDPN ((long)0xc01e0303)
#define NT_SUCCESS(s) ((NTSTATUS)(s)>=0)
#define D3DKMDT_VPPS_IDENTITY 1
#define D3DKMDT_VSS_OTHER 0
#define D3DDDI_VSSLO_PROGRESSIVE 0
#define D3DDDIFMT_A8R8G8B8 21
#define BC250_CHILD_UID 1
#define XSTATE_MASK_LEGACY 3
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define RtlZeroMemory(p,n) memset((p),0,(n))
#define RtlCopyMemory(p,s,n) memcpy((p),(s),(n))
#define KeMemoryBarrier() ((void)0)
#include "connector_link_types.inc"
#include "hdmi_stop_types.inc"
static HDMI_LINK_CONTEXT inherited_hdmi;
static unsigned inherited_restores,inherited_frees,nested_primary,hdmi_fail_once;

static unsigned checks, failures, boundary_steps, fail_step, cancel_step, power_step, timeout_step;
static unsigned cancel_after;       /* the sink goes away behind this step, and the step itself is good */
static unsigned operation_locks, primary_locks, spin_locks, fp_saved, fp_saves, fp_restores;
static unsigned primary_enters, primary_exits, audio_starts, audio_stops, plan_calls, logs;
static unsigned primary_end_fail;
static char log_ring[64][512];
static unsigned log_next,diag_locks;
static unsigned char diag_snapshot[sizeof(((BC250_DEVICE*)0)->Connector)];
static int rundown_fail;
static unsigned rundown_refs;
static const BC250_ESCAPE_CEC* cec_guarded_data;
static BC250_ESCAPE_CEC cec_guarded_snap;
static int cec_mock_enabled, cec_mock_fail_aux;
static unsigned char cec_dpcd[0x30];
static unsigned char cec_esi_irq;
static unsigned cec_ctrl_writes, cec_la_writes, cec_tx_submits;
static unsigned char cec_last_ctrl;
static uint16_t cec_last_la;
static unsigned cec_rx_queue_len, cec_rx_queue_head;
static unsigned char cec_rx_queue_data[16][16];
static unsigned char cec_rx_queue_sizes[16];
static unsigned test_irql, fault_blank, acquire_fail, hdmi_stop_fail, save_fail, plan_fail, bad_clocks, clock_reads;
static unsigned plan64_calls, plan64_refuse_khz, plan_last_pitch;   /* BD-407: the 64-bit plan class */
/* BD-177: a display plan that returns no valid plan, and the term the OPTC gate answers with. */
static unsigned plan_invalid, optc_reason;
static unsigned apply_count, tx_enabled, plane_blank, otg_blank, crtc_enabled, output_black, aux_open, dp_stream_active, hw_dig_mode;
static unsigned pipe_programs, pipe_plans;   /* BD-197: successful pipe steps, and their recorded plans */
static unsigned persistent_aux_fail, firmware_frees, pool_frees, audio_debt, audio_untried;
static unsigned observed_generation, fault_triggered, drain_test;
static const char* local_failure;
static unsigned release_on_idle;
static NTSTATUS display_failure;
static unsigned local_errors;
/* 1 = inherited firmware surface; 2 = reserved runtime surface. */
static unsigned scanned_surface, original_surface_restores;
static BC250_TARGET_TIMING inherited_timing;
static unsigned inherited_timing_fail;
static unsigned inherited_rate;     /* BD-139: the LINK_BW_SET the firmware's link reads back with */
static unsigned inherited_lanes;    /* GitHub #45: its LANE_COUNT_SET */
static unsigned tx_off_khz,tx_off_lanes;   /* GitHub #45: the symbol clock and lanes of the last TX_OFF */
static unsigned psp_locks,psp_wait_fail,psp_cancel_on_wait,psp_waits,psp_releases;
static LONGLONG psp_last_timeout;
static unsigned trace_recovery,clock_failures,clock_argument_count,timing_argument_count;
static unsigned clock_arguments[4];
static BC250_TARGET_TIMING timing_argument;
static ULONGLONG clock_us;
static const char* events[1024];
static unsigned event_count;
static BC250_DEVICE device;
static CONNECTOR_LINK link;
static BC250_CONNECTOR_SNAPSHOT snapshot;
static ULONG fake_mmio;
static unsigned char framebuffer[1920*1080*4];
static unsigned char workspace[64];
static unsigned char atom_workspace[64];
static PKTHREAD thread=(PKTHREAD)(uintptr_t)1;
static void check(int yes,unsigned line,const char* expression)
{ ++checks;if(!yes) {++failures;printf("FAIL line %u: %s [step %u, inject %u, phase %lu]\n",line,expression,boundary_steps,fail_step,link.Phase);} }
#define CHECK(x) check(!!(x),(unsigned)__LINE__,#x)
/* A contract that the kernel build states with NT_ASSERT becomes a test result here, as in the other harnesses
   that compile driver code with such a contract (scanout_geometry_test.c, wave_access_test.c). */
#define NT_ASSERT(x) CHECK(x)
static ULONGLONG KeQueryInterruptTime(void) { return clock_us*10ull; }
static PKTHREAD KeGetCurrentThread(void) { return thread; }
static KIRQL KeGetCurrentIrql(void) { return (KIRQL)test_irql; }
static int ConnectorGenerationCurrent(BC250_DEVICE* d,ULONG generation)
{ CHECK(d==&device);return generation==observed_generation && (!drain_test || d->Connector.Running); }
static void ConnectorOperationAcquire(BC250_DEVICE* d)
{ CHECK(d==&device && !operation_locks);++operation_locks; }
static void ConnectorOperationRelease(BC250_DEVICE* d)
{ CHECK(d==&device && operation_locks==1);--operation_locks; }
static int scanout_object=1,last_invalidate;
#ifndef BC250_SCANOUT_SOURCE_UNBOUND
#define BC250_SCANOUT_SOURCE_UNBOUND 0u
#endif
static BOOLEAN WddmPrimaryExclusiveBeginClaim(BC250_DEVICE* d,ULONG sourceId,ULONG k,BC250_WRITER_CLAIM* claim,BOOLEAN* untouched)
{
    CHECK(claim!=NULL && d==&device && sourceId==BC250_SCANOUT_SOURCE_UNBOUND && k>BC250_WRITER_NONE && k<BC250_WRITER_KINDS);
    memset(claim,0,sizeof(*claim));
    if(untouched)*untouched=(BOOLEAN)(acquire_fail && !fault_blank && !primary_locks);
    if(primary_locks){++nested_primary;return 0;}
    if(acquire_fail){if(fault_blank)plane_blank=1;return 0;}
    claim->SourceId=sourceId;claim->Generation=77;claim->Epoch=1ul;
    ++primary_locks;++primary_enters;scanned_surface=2;
    return 1;
}
static NTSTATUS WddmPrimaryExclusiveEndClaim(BC250_DEVICE* d,const BC250_WRITER_CLAIM* claim,BOOLEAN changed)
{
    CHECK(d==&device && claim!=NULL && claim->SourceId==BC250_SCANOUT_SOURCE_UNBOUND && primary_locks==1 && claim->Generation==77 && claim->Epoch==1ul);
    // BD-195, invariant I3: no writer leaves the runtime display flag over an empty RuntimePost.
    CHECK(!d->RuntimeDisplayChanged || d->RuntimePost.Pitch);
    if(primary_end_fail)return STATUS_IO_DEVICE_ERROR;
    last_invalidate=changed;if(changed)scanout_object=0;--primary_locks;++primary_exits;
    return STATUS_SUCCESS;
}
static LONG InterlockedExchange(volatile LONG* p,LONG v) { LONG old=*p;*p=v;return old; }
static LONG InterlockedCompareExchange(volatile LONG* p,LONG v,LONG expected) { LONG old=*p;if(old==expected)*p=v;return old; }
static unsigned hdr_meta_resets, vrr_state_resets, dp_info_writes, dp_info_stops, dp_info_armed, dp_info_fail_write, hdmi_hdr_updates, hdmi_vrr_updates, optc_drr_sets, optc_drr_disables, dp_msa_ignore_writes, last_tx_on_khz;
static int dp_msa_ignore_last;
static void ConnectorResetHdrMetaCache(BC250_DEVICE* d) { (void)d; ++hdr_meta_resets; }
static void ConnectorResetVrrStateCache(BC250_DEVICE* d) { (void)d; ++vrr_state_resets; }
static unsigned vrr_primes, msa_fail, drr_fail, hdmi_vrr_fail, drm_refuse;
static void ConnectorPrimeVrrStateCache(BC250_DEVICE* d, ULONG s, ULONG hz) { CHECK(d==&device && s==BC250_VRR_STATE_INACTIVE && !hz);++vrr_primes; }
static BOOLEAN ExAcquireRundownProtection(int* r)
{ CHECK(r==&device.StartHealth.Readers);if(rundown_fail)return FALSE;++rundown_refs;return TRUE; }
static void ExReleaseRundownProtection(int* r)
{ CHECK(r==&device.StartHealth.Readers && rundown_refs>0u);--rundown_refs; }
static void KeAcquireSpinLock(unsigned* p,KIRQL* old)
{
    CHECK((p==&device.DpAudio.Lock || p==&device.Connector.Lock || p==&device.Connector.CecLock) && !spin_locks);
    if(p==&device.Connector.Lock) {
        CHECK(!memcmp(diag_snapshot,&device.Connector,sizeof(diag_snapshot)));++diag_locks;
    }
    if(p==&device.Connector.CecLock && cec_guarded_data) {
        CHECK(!memcmp(cec_guarded_data,&cec_guarded_snap,sizeof(cec_guarded_snap)));
    }
    *old=(KIRQL)test_irql;test_irql=2;++spin_locks;
}
static void KeReleaseSpinLock(unsigned* p,KIRQL old)
{
    CHECK((p==&device.DpAudio.Lock || p==&device.Connector.Lock || p==&device.Connector.CecLock) && spin_locks==1);
    if(p==&device.Connector.CecLock && cec_guarded_data) {
        /* Prove Data (potentially PagedPool) was NEVER written at DISPATCH_LEVEL under CecLock. */
        CHECK(!memcmp(cec_guarded_data,&cec_guarded_snap,sizeof(cec_guarded_snap)));
    }
    if(p==&device.Connector.Lock || p==&device.Connector.CecLock)memcpy(diag_snapshot,&device.Connector,sizeof(diag_snapshot));
    --spin_locks;test_irql=old;
}
static void KeStallExecutionProcessor(ULONG us) { clock_us+=us; }
static NTSTATUS KeDelayExecutionThread(int mode,BOOLEAN alert,LARGE_INTEGER* delay)
{ CHECK(mode==KernelMode && !alert && delay->QuadPart<0);clock_us+=(ULONGLONG)(-delay->QuadPart)/10;return 0; }
static NTSTATUS KeSaveExtendedProcessorState(unsigned mask,XSTATE_SAVE* saved)
{ CHECK(mask==3 && !fp_saved && !primary_locks && test_irql==0);if(save_fail)return STATUS_NOT_SUPPORTED;*saved=123;++fp_saved;++fp_saves;return 0; }
static void KeRestoreExtendedProcessorState(XSTATE_SAVE* saved)
{ CHECK(*saved==123 && fp_saved==1);--fp_saved;++fp_restores; }
static void DpAudioStop(BC250_DEVICE* d) { CHECK(d==&device);++audio_stops; }
static BOOLEAN DpAudioQuiesced(BC250_DEVICE* d) { CHECK(d==&device && audio_stops);return (BOOLEAN)!audio_debt; }
static void DpAudioStart(BC250_DEVICE* d) { CHECK(d==&device && !link.Owner);++audio_starts;audio_untried=0; }
/* The monitor of an HDMI snapshot can play sound here; what the real function reads is in dpaudio_debt_test.c. */
static __inline BOOLEAN DpAudioAwaitsModeSet(BC250_DEVICE* d,const BC250_EDID_INFO* m) { CHECK(d==&device && m==&snapshot.Sink.Info);return (BOOLEAN)audio_untried; }
/* dcn_cursor.c's hooks (dcn_cursor_test.c tests the cursor itself). cursor_width is the width the hardware pointer
 * asks the plan for; plan_fail_cursor refuses only a plan that has a cursor. The pipe goes away before the OTG goes
 * off, and comes back after the pipe step. */
static unsigned cursor_width, plan_fail_cursor, cursor_gone, cursor_ready, cursor_ready_ttu, cursor_gone_programs;
static BC250_CURSOR_PIPE cursor_pipe;
static ULONG DcnCursorPlanWidth(const BC250_DEVICE* d) { CHECK(d==&device);return cursor_width; }
static void DcnCursorPipeGone(BC250_DEVICE* d) { CHECK(d==&device);++cursor_gone;cursor_gone_programs=pipe_programs; }
static void DcnCursorPipeReady(BC250_DEVICE* d,const BC250_CURSOR_PIPE* p)
{ CHECK(d==&device && p && !test_irql && !spin_locks);++cursor_ready;if(p->WriteTtu)++cursor_ready_ttu;cursor_pipe=*p; }
BOOLEAN HdmiLinkStop(BC250_DEVICE* d);
BOOLEAN HdmiLinkStopOwned(BC250_DEVICE* d);
static ULONG DcnPrimaryPitch(ULONG width) { return (width*4u+255u)&~255u; }
/* BD-195: dcn.c's DcnLinkSurfaceAdopt (dcn_flip_test runs the real one). Inside the writer, before the flag, and a
 * no-op once the flag is set. The sink's connection state for ConnectorLinkNeedsPowerOn. */
static unsigned adopt_calls;
static BOOLEAN sink_connected;
void DcnLinkSurfaceAdopt(BC250_DEVICE* d)
{
    CHECK(d==&device && primary_locks==1);++adopt_calls;
    if(d->RuntimeDisplayChanged || !d->RuntimeFramebuffer || !d->RuntimeFramebufferLength)return;
    d->RuntimePost=d->Post;d->RuntimePost.Pitch=DcnPrimaryPitch(d->Post.Width);
    d->RuntimePost.PhysicAddress=d->RuntimeFramebufferPhysical;
    d->RuntimePost.ColorFormat=D3DDDIFMT_A8R8G8B8;d->RuntimePost.TargetId=BC250_CHILD_UID;
}
void DcnPipeConnectorPlan(BC250_DEVICE* d,ULONG det);   /* BD-197, defined after the pipe step's stub */
/* BD-223: the mode shape replaces the shape of a plane, before the scaler step and with the pipe stopped. */
static unsigned plane_shape_forgets;
static void DcnPlaneShapeModeset(BC250_DEVICE* d,BOOLEAN programmed) { CHECK(d==&device);CHECK(programmed);++plane_shape_forgets; }
static BOOLEAN ConnectorIsConnected(BC250_DEVICE* d) { CHECK(d==&device && !operation_locks);return sink_connected; }
static NTSTATUS DcnSetVisibility(BC250_DEVICE*,BOOLEAN);
static NTSTATUS DcnRuntimeSurface(BC250_DEVICE*,BOOLEAN,const BC250_WRITER_CLAIM*);
NTSTATUS ConnectorLinkRelease(BC250_DEVICE*);
static NTSTATUS DcnRestorePostDisplay(BC250_DEVICE*,const BC250_WRITER_CLAIM*);
static long boundary_step(void*,const char*,int);
static void tell(const char*,...);
static BC250_LINK_SURFACE last_restored;
static ULONG captured_visible;
NTSTATUS DcnLinkSurfaceCapture(BC250_DEVICE* d,ULONG w,ULONG h,BC250_LINK_SURFACE* surface) {
    long status=boundary_step(d->ConnectorLink,"capture-surface",0);
    CHECK(primary_locks && scanned_surface==2 && ((w==1920 && h==1080) || (w==2560 && h==1440) || (w==3840 && h==2160)));
    if(!status) {
        captured_visible=!otg_blank && !plane_blank;
        // Only Visible is consumed. The deliberately different address and
        // layout must never reach the rollback's reserved-buffer operation.
        surface->Physical=0x82000000ull;surface->Pitch=256;
        surface->Format=BC250_PLANE_FORMAT_ABGR2101010;
        surface->Width=w;surface->Height=h;surface->Visible=captured_visible;
    }
    return status;
}
NTSTATUS DcnLinkSurfaceRestore(BC250_DEVICE* d,const BC250_LINK_SURFACE* surface,const BC250_WRITER_CLAIM* claim) {
    long status=boundary_step(d->ConnectorLink,"restore-surface",0);
    CHECK(primary_locks && crtc_enabled && surface!=NULL && claim!=NULL && claim->Epoch==1ul && claim->Generation==77);
    CHECK(pipe_programs && pipe_plans==pipe_programs);   /* BD-197: the format write keeps this pipe's DET */
    CHECK(surface->Physical==(ULONGLONG)d->RuntimeFramebufferPhysical.QuadPart);
    CHECK(surface->Width==link.Previous.Timing.HActive && surface->Height==link.Previous.Timing.VActive);
    CHECK(surface->Pitch==link.Previous.Pitch && surface->Format==BC250_PLANE_FORMAT_ARGB8888);
    CHECK(surface->Visible==captured_visible);
    if(!status) {last_restored=*surface;scanned_surface=2;plane_blank=0;otg_blank=!surface->Visible;++original_surface_restores;}
    return status;
}
static unsigned lose_at_retry;
static void GuardLog(const char* format,...)
{
    va_list args;int n;
    CHECK(format!=NULL && !spin_locks);
    CHECK(!memcmp(diag_snapshot,&device.Connector,sizeof(diag_snapshot)));
    va_start(args,format);n=vsnprintf(log_ring[log_next%64],512,format,args);va_end(args);
    CHECK(n>=0 && n<512);
    /* The optional change failed. The kept path has yet to check its owner again. */
    if(lose_at_retry && strstr(format,"connector-link: the kept picture stays")) {
        if(lose_at_retry==1u)++observed_generation;
        else if(lose_at_retry==2u)device.Mmio=NULL;
        else if(lose_at_retry==3u)acquire_fail=1;
        else if(lose_at_retry==4u)primary_end_fail=1;
        else {acquire_fail=1;fault_blank=1;}
        lose_at_retry=0;
    }
    if(drain_test && strstr(format,"power: display suspend for action")) {
        unsigned long code=0;
        const char* hex=strstr(log_ring[log_next%64],"failed 0x");
        CHECK(hex && sscanf_s(hex,"failed 0x%lx",&code)==1);
        display_failure=(NTSTATUS)code;
    }
    if(drain_test && strstr(format,"connector: local suspend after"))++local_errors;
    ++log_next;++logs;
}
/* BD-195 breadcrumbs: KeepLog is off unless a case sets keep_active; each keep is one append of the ring. */
static int keep_active;static unsigned keeps;
static BOOLEAN GuardKeepActive(void) { return (BOOLEAN)keep_active; }
static void GuardLogKeep(void) { CHECK(keep_active && !spin_locks);++keeps; }
static unsigned cold_allocations,cold_fail_allocation,cold_capture_fail,cold_identity_fail;
static unsigned cold_atom_fail,cold_refclk_fail,cold_live_writes;
static unsigned policy_mode,policy_address_refused,policy_read_refused;
static ULONG policy_before,policy_written;
static ULONG mock_read(ULONG* p)
{
    uintptr_t off=(uintptr_t)p-(uintptr_t)device.Mmio;
    if(off==BC250_REG_DMU_DIG0_DIG_BE_EN_CNTL)
        return tx_enabled?DIG0_DIG_BE_EN_CNTL__DIG_ENABLE_MASK:0u;
    if(off==BC250_REG_DMU_DIG0_DIG_BE_CNTL)
        return (hw_dig_mode<<DIG0_DIG_BE_CNTL__DIG_MODE__SHIFT)&DIG0_DIG_BE_CNTL__DIG_MODE_MASK;
    if(off==BC250_REG_DMU_DP0_DP_VID_STREAM_CNTL)
        return dp_stream_active?(DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_ENABLE_MASK|
                                 DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_STATUS_MASK):0u;
    return policy_before;
}
static void mock_write(ULONG* p,ULONG v) { (void)p;policy_written=v;++cold_live_writes; }
#define READ_REGISTER_ULONG(p) mock_read(p)
#define WRITE_REGISTER_ULONG(p,v) mock_write(p,v)
static int Bc250LinkRegisterAllowed(uint32_t dword,int write)
{ (void)dword;return !policy_address_refused && (write || !policy_read_refused); }
/* Register-value policy has its own real-source gate; this fixture isolates the transaction. */
static int Bc250LinkRegisterWriteNeedsBefore(uint32_t dword) { (void)dword;return policy_mode!=0; }
static int Bc250LinkRegisterPrepareWrite(uint32_t dword,uint32_t before,uint32_t value,
    uint32_t* effective,uint32_t* reason)
{
    (void)dword;*reason=policy_mode;*effective=(before&0xffffff00u)|(value&0xffu);
    return policy_mode!=2;
}
int Bc250LinkAtomScopedRegister(const BC250_LINK_ATOM* a,uint32_t dword,int write)
{ (void)dword;(void)write;return a->ClockScope!=0; }
static NTSTATUS KeWaitForSingleObject(void* mutex,int reason,int mode,int alert,LARGE_INTEGER* timeout)
{
    if(mutex==&device.Connector.Idle) {
        CHECK(!operation_locks && !spin_locks && !timeout && !device.Connector.Running);
        CHECK(event_count<1024);events[event_count++]="wait-idle";
        if(release_on_idle)acquire_fail=0;
        return STATUS_SUCCESS;
    }
    CHECK(mutex==&device.PspSessionLock && !test_irql && !psp_locks);
    CHECK(reason==Executive && mode==KernelMode && !alert);
    ++psp_waits;psp_last_timeout=timeout?timeout->QuadPart:0;
    if(psp_cancel_on_wait)++observed_generation;
    if(psp_wait_fail)return STATUS_TIMEOUT;
    psp_locks=1;return STATUS_SUCCESS;
}
static void KeReleaseMutex(void* mutex,int wait)
{ CHECK(mutex==&device.PspSessionLock && psp_locks==1 && !wait);psp_locks=0;++psp_releases; }
int Bc250DispReadAllowed(unsigned long offset) { (void)offset;return 1; }
int Bc250DispWriteAllowed(unsigned long offset) { (void)offset;return 1; }
static void* ExAllocatePool2(unsigned flags,size_t bytes,ULONG tag) {
    void* p=NULL;(void)flags;++cold_allocations;
    if(cold_allocations==cold_fail_allocation)return NULL;
    if(tag==LINK_TAG) { CHECK(bytes==sizeof(link));p=&link; }
    else if(cold_allocations==2) { CHECK(bytes==sizeof(atom_workspace));p=atom_workspace; }
    else { CHECK(bytes==sizeof(workspace));p=workspace; }
    memset(p,0,bytes);return p;
}
size_t Bc250AtomContextSize(void) { return sizeof(atom_workspace); }
static NTSTATUS AtomFirmwareCapture(BC250_DEVICE* d,BC250_ATOM_FIRMWARE* f,BC250_ATOM_STATUS* why) {
    CHECK(d==&device && f==&link.Firmware);*why=BC250_ATOM_OK;
    f->Identity.VendorId=0x1002;f->Identity.DeviceId=cold_identity_fail?0:0x13fe;
    return cold_capture_fail?STATUS_DEVICE_DATA_ERROR:STATUS_SUCCESS;
}
BC250_ATOM_STATUS Bc250LinkAtomValidate(BC250_LINK_ATOM* a) {
    CHECK(a==&link.Atom && a->Workspace==atom_workspace);
    return cold_atom_fail?BC250_ATOM_IO:BC250_ATOM_OK;
}
BC250_ATOM_STATUS Bc250LinkAtomReferenceClock(const BC250_ATOM_IMAGE* image,unsigned* khz) {
    CHECK(image==&link.Firmware.Image);*khz=27000;
    return cold_refclk_fail?BC250_ATOM_IO:BC250_ATOM_OK;
}
static void AtomFirmwareRelease(BC250_ATOM_FIRMWARE* f)
{ CHECK(f==&link.Firmware);++firmware_frees; }
static void ExFreePoolWithTag(void* p,ULONG tag)
{
    if(p==&inherited_hdmi) {CHECK(tag=='LhAB');++inherited_frees;return;}
    CHECK((p==&link && tag==LINK_TAG) || ((p==workspace || p==atom_workspace) && tag==LINK_WORK_TAG));++pool_frees;
}
#include "hdmi_stop_bodies.inc"
/* BD-090: connector.c's owner and snapshot, for the post-display release's handoff. Neither is taken under
 * Connector.Operation, and every snapshot reference taken is given back. */
static int connector_enabled;
static unsigned snapshot_refs;
static BC250_CONNECTOR_SNAPSHOT* snapshot_given;
static BOOLEAN ConnectorIsEnabled(BC250_DEVICE* d) { CHECK(d==&device && !operation_locks);return (BOOLEAN)connector_enabled; }
static BC250_CONNECTOR_SNAPSHOT* ConnectorSnapshotAcquire(BC250_DEVICE* d)
{ CHECK(d==&device && !operation_locks);if(snapshot_given)++snapshot_refs;return snapshot_given; }
static void ConnectorSnapshotRelease(BC250_CONNECTOR_SNAPSHOT* s)
{ if(!s)return;CHECK(s==snapshot_given && snapshot_refs);--snapshot_refs; }
int Bc250LinkAtomDpSymbolClock(unsigned khz) { return khz==162000 || khz==270000 || khz==540000 || khz==810000; }
/* BD-139: the eight-frame OTG measurement (display_tmds.h, display_timing_test.c runs the real one). The fixture
 * answers measure_hz, or fails measure_fail times first. */
static unsigned measure_calls,measure_fail,measure_expire;
static ULONG measure_hz,measure_pixel_khz;
static NTSTATUS DisplayMeasureRefresh(const BC250_DEVICE* d,ULONG ht,ULONG vt,ULONG pixel_khz,ULONG* hz,ULONG* milli)
{
    /* Before the mode is visible: the OTG runs and the plane is still blank. */
    CHECK(d==&device && crtc_enabled && plane_blank && ht && vt && pixel_khz && primary_locks && !spin_locks);
    ++measure_calls;measure_pixel_khz=pixel_khz;
    *hz=*milli=0;
    /* A try that used the rest of the transaction's deadline without seeing a frame. */
    if(measure_expire) {measure_expire=0;clock_us=link.Deadline+1;return STATUS_DEVICE_DATA_ERROR;}
    if(measure_fail) {--measure_fail;return STATUS_DEVICE_DATA_ERROR;}
    *hz=measure_hz;*milli=(ULONG)((ULONGLONG)measure_hz*1000u/((ULONGLONG)ht*vt));return STATUS_SUCCESS;
}
static ULONG Protocol(const BC250_SINK* Sink);
#include "connector_link_bodies.inc"
/* BD-169 review: connector.c's own decision about a refused start, unchanged. */
static LONG InterlockedIncrement(volatile LONG* p)
{
    CHECK(spin_locks && p==&device.Connector.Generation);
    CHECK(event_count<1024);events[event_count++]="retire";
    return ++*p;
}
static void KeCancelTimer(unsigned* timer)
{ CHECK(spin_locks && timer==&device.Connector.Debounce); ++*timer; }
/* PowerAdapterDown through the actual connector state changes. External
 * effects end at the timer, display I/O and retained engine boundaries. */
typedef unsigned DEVICE_POWER_STATE, POWER_ACTION;
static LONG ReadAtomic(volatile LONG* p) { return InterlockedCompareExchange(p,0,0); }
static NTSTATUS SynchronizeHpd(BC250_DEVICE* d,BOOLEAN start)
{ CHECK(d==&device && !start && !spin_locks && !operation_locks);return STATUS_SUCCESS; }
static void KeFlushQueuedDpcs(void)
{ CHECK(!spin_locks && !operation_locks && !device.Connector.Running); }
static void ConnectorLogChildSummary(BC250_DEVICE* d)
{ CHECK(d==&device && operation_locks==1 && !spin_locks); }
static void ModesetPowerDown(BC250_DEVICE* d) { CHECK(d==&device); }
static unsigned engine_saves;
static NTSTATUS GpuSetPowerRetained(BC250_DEVICE* d,DEVICE_POWER_STATE state,POWER_ACTION action)
{
    CHECK(d==&device && state==4 && action==2 && !spin_locks && !operation_locks);
    CHECK(!d->Connector.Running && d->Connector.Suspended);
    ++engine_saves;
    CHECK(event_count<1024);events[event_count++]="save-engines";
    return STATUS_SUCCESS;
}
#include "connector_decision.inc"

/* Model each hardware boundary as a cancellation-aware call, as the real I/O
 * callbacks require. Failure is one-shot so rollback is independently testable.
 * No address, register, clock or timing correctness is inferred from this model. */
static long boundary_step(void* context,const char* name,int needs_owner)
{
    CONNECTOR_LINK* c=context;
    CHECK(c==&link && test_irql==0 && !spin_locks && !fp_saved);
    CHECK(event_count<sizeof(events)/sizeof(events[0]));events[event_count++]=name;tell("%s ",name);
    ++boundary_steps;
    if(drain_test && !device.Connector.Running) {
        CHECK(!strcmp(name,"dp-blank") || !strcmp(name,"suspend-surface") ||
            !strcmp(name,"original-surface") || !strcmp(name,"visibility-off"));
        if(local_failure && !strcmp(name,local_failure)) return STATUS_DEVICE_NOT_READY;
    }
    if(boundary_steps==cancel_step) { ++observed_generation;fault_triggered=1; }
    if(boundary_steps==power_step) { device.Mmio=NULL;fault_triggered=1; }
    if(boundary_steps==timeout_step) { clock_us=c->Deadline+1;fault_triggered=1; }
    if(needs_owner?!LinkOwned(c):(!device.Mmio || !device.DcnWriteEnabled))return STATUS_DEVICE_NOT_READY;
    if(boundary_steps==fail_step) {
        fault_triggered=1;c->IoOffset=boundary_steps*4u;
        return c->IoStatus=STATUS_IO_DEVICE_ERROR;
    }
    clock_us+=10;
    if(boundary_steps==cancel_after)++observed_generation;
    return 0;
}
static long step(void* context,const char* name) { return boundary_step(context,name,1); }
static long io_step(BC250_DISP_IO* io,const char* name) { return step(io->Context,name); }
/* What a mode change asks for, as one text: the name of each hardware boundary, and before it the arguments that
 * decide the picture. apply_sequence() compares it. */
static int telling;
static char told[2048];
static void tell(const char* format,...)
{
    size_t used=strlen(told);va_list args;int n;
    if(!telling)return;
    va_start(args,format);n=vsnprintf(told+used,sizeof(told)-used,format,args);va_end(args);
    CHECK(n>=0 && (size_t)n<sizeof(told)-used);
}
static int event_index(const char* s,unsigned start)
{ unsigned i;for(i=start;i<event_count;++i)if(!strcmp(events[i],s))return (int)i;return -1; }
static unsigned event_total(const char* s)
{ unsigned i,n=0;for(i=0;i<event_count;++i)if(!strcmp(events[i],s))++n;return n; }
static void before(const char* a,const char* b)
{ int x=event_index(a,0),y=event_index(b,0);CHECK(x>=0 && y>x); }
size_t Bc250Dml201WorkspaceSize(void) { return sizeof(workspace); }
int Bc250Dml201Plan(const BC250_DML201_INPUT* in,void* w,size_t size,BC250_DML201_PLAN* p)
{
    const int wide=in->SourceFormat==BC250_DML201_SOURCE_RGB64;
    ++plan_calls;CHECK(fp_saved==1 && w==workspace && size==sizeof(workspace));
    /* BD-407: the source format is one of the two plan classes, and the pitch is that of the surface of the
     * class: the 4-byte pitch of the kernel driver, or the pitch of a primary of 8 bytes a pixel. The two are
     * the width at 1920, 2560 and 3840 pixels. At 1366 pixels they are 1408 and 1376 pixels. */
    CHECK((in->HActive==1920 || in->HActive==2560 || in->HActive==3840 || in->HActive==5120 || in->HActive==1366) &&
          (wide || in->SourceFormat==BC250_DML201_SOURCE_RGB32) &&
          in->PitchPixels==(wide?bc250_scanout_primary_pitch(in->HActive,8)/8u:((in->HActive+63u)&~63u)) &&
          (in->HActive==1366 || in->PitchPixels==in->HActive));
    if(wide)++plan64_calls;
    plan_last_pitch=in->PitchPixels;
    CHECK(in->DchubRefClockKhz==48000 && (in->DentistVcoKhz==3000000 || bad_clocks==2));
    CHECK((in->CursorWidth==0 || in->CursorWidth==cursor_width) && in->AudioSampleRateKhz==192);
    CHECK(in->Output==(unsigned)(snapshot.Sink.Kind==BC250_SINK_DP?BC250_DML201_DP:BC250_DML201_HDMI));
    memset(p,0,sizeof(*p));if(plan_fail || (plan_fail_cursor && in->CursorWidth))return -1;
    if(plan_invalid)return 0;        /* BD-177: a plan that returns without a valid one is its own refusal. */
    if(wide && plan64_refuse_khz==in->PixelClockKhz)return 0;   /* BD-407: no valid 64-bit plan for one timing */
    p->Valid=1;p->VReady=wide?195:340;p->VStartup=20;p->VUpdateOffset=550;p->VUpdateWidth=wide?153:255;
    if(in->CursorWidth) {p->Ttu.refcyc_per_req_delivery_cur0=77;p->Ttu.refcyc_per_req_delivery_pre_cur0=66;}
    p->Rq.plane1_base_address=0x2A5;   /* BD-197: what the pipe step programs and the surface writes keep */
    return 0;
}
/* BD-177: the plan asks the gate for a term now. optc_reason is the term this fixture answers with. */
int Bc250OptcTimingReason(const BC250_TARGET_TIMING* t,const BC250_OPTC_SYNC* s)
{ CHECK(t!=NULL && s->VStartup==20);return (int)optc_reason; }
int Bc250OptcTimingValid(const BC250_TARGET_TIMING* t,const BC250_OPTC_SYNC* s)
{ return Bc250OptcTimingReason(t,s)==BC250_OPTC_REASON_OK; }
const char* Bc250OptcReasonName(int reason)
{
    /* The spelling is bc250_optc.c's; optc_test.c holds it against the real table. */
    static const char* const names[]={"optc-ok","optc-extent","optc-flags","optc-sync","optc-total",
        "optc-vstartup-blank","optc-vstartup-field","optc-vready-field","optc-vupdate-offset-field",
        "optc-vupdate-width-field"};
    if(reason<0 || (unsigned)reason>=sizeof(names)/sizeof(names[0]))return "optc-invalid";
    return names[reason];
}
long Bc250ScalerPlan(unsigned long sw,unsigned long sh,unsigned long tw,unsigned long th,unsigned long scaling,BC250_SCALER_PLAN* p)
{ CHECK(sw==tw && sh==th && scaling==BC250_SCALING_IDENTITY);memset(p,0,sizeof(*p));p->SourceWidth=sw;p->SourceHeight=sh;return 0; }
long Bc250Dcn201ReadClocks(BC250_DISP_IO* io,unsigned crystal,BC250_DCN201_CLOCKS* c)
{
    long s=io_step(io,"clocks");++clock_reads;if(s)return s;CHECK(crystal==27000);
    memset(c,0,sizeof(*c));c->CrystalClockKhz=crystal;c->DchubRefClockKhz=48000;c->DpRefClockKhz=600000;
    c->DentistVcoKhz=(bad_clocks==1 && clock_reads==2)?2999000:3000000;
    if(bad_clocks==2)c->DentistVcoKhz-=1000*clock_reads;   /* no two reads agree */
    return 0;
}
long Bc250Dcn201PlaneBlank(BC250_DISP_IO* io,int blank)
{ long s=io_step(io,"plane-blank");CHECK(blank==1 && primary_locks==1);if(!s)plane_blank=1;return s; }
static NTSTATUS DcnSetVisibility(BC250_DEVICE* d,BOOLEAN visible)
{ long s=boundary_step(d->ConnectorLink,"visibility-off",0);CHECK(!visible && primary_locks);if(!s)otg_blank=1;return s; }
long Bc250DpStreamBlank(BC250_DISP_IO* io) { long s=io_step(io,"dp-blank");if(!s)dp_stream_active=0;return s; }
int Bc250HdmiLinkRestore(BC250_HDMI_LINK* h)
{
    long s;
    if(h==&inherited_hdmi.Link) {
        CHECK(primary_locks==1 && test_irql==PASSIVE_LEVEL && inherited_hdmi.Owner==thread);
        ++inherited_restores;
        if(hdmi_stop_fail || hdmi_fail_once) {
            hdmi_fail_once=0;
            h->RestoreFailure.Valid=1;h->RestoreFailure.Operation=4;
            h->RestoreFailure.Register=0x123;h->RestoreFailure.Wanted=0x55;
            h->RestoreFailure.Readback=0x44;h->RestoreFailure.Mask=0xff;
            h->RestoreFailure.ReadbackValid=1;return 1;
        }
        h->Dirty=0;return 0;
    }
    s=step(h->Io.Context,"hdmi-restore");if(!s)h->Dirty=0;return s?1:0;
}
BC250_ATOM_STATUS Bc250LinkAtomTransmitter(BC250_LINK_ATOM* a,enum bc250_link_tx_action action,unsigned protocol,unsigned khz,unsigned lanes,unsigned swing,unsigned pre)
{
    long s=step(a->Io.Context,action==BC250_LINK_TX_ON?"tx-on":action==BC250_LINK_TX_OFF?"tx-off":"tx-drive");
    CHECK(protocol==0 || protocol==2 || protocol==3);CHECK(khz && lanes && swing+pre<=3);
    if(action!=BC250_LINK_TX_DRIVE)tell("(%u %u kHz x%u, drive %u.%u) ",protocol,khz,lanes,swing,pre);
    if(action==BC250_LINK_TX_ON)last_tx_on_khz=khz;
    if(action==BC250_LINK_TX_OFF) {tx_off_khz=khz;tx_off_lanes=lanes;}
    if(!s) {if(action==BC250_LINK_TX_ON){tx_enabled=1;hw_dig_mode=protocol;}else if(action==BC250_LINK_TX_OFF)tx_enabled=0;}
    return s?BC250_ATOM_IO:BC250_ATOM_OK;
}
long Bc250OptcReadTiming(BC250_DISP_IO* io,unsigned long pixelKhz,BC250_TARGET_TIMING* timing)
{
    long status=io_step(io,"read-inherited-timing");
    if(status)return status;
    if(inherited_timing_fail)return STATUS_DEVICE_DATA_ERROR;
    CHECK(pixelKhz==inherited_timing.PixelClockKhz);
    *timing=inherited_timing;return STATUS_SUCCESS;
}
long Bc250OptcDisable(BC250_DISP_IO* io)
{ long s=io_step(io,"otg-off");CHECK(plane_blank);if(!s)crtc_enabled=0;return s; }
long Bc250Dcn201PipeApply(BC250_DISP_IO* io,const BC250_DML201_PLAN* p,const BC250_DCN201_CLOCKS* c)
{
    long s=io_step(io,"pipe");CHECK(plane_blank && !crtc_enabled && p->Valid && c->DentistVcoKhz==3000000);++apply_count;
    if(!s)++pipe_programs;
    return s;
}
/* BD-197: dcn.c's DcnPipeConnectorPlan (dcn_flip_test runs the real one). Once per successful pipe step, right after
 * it and before any surface write, with the DET plane-1 base of the plan that step programmed. A failed pipe step
 * records nothing. */
void DcnPipeConnectorPlan(BC250_DEVICE* d,ULONG det)
{ CHECK(d==&device && primary_locks && !crtc_enabled && det==0x2A5 && pipe_plans+1==pipe_programs);++pipe_plans; }
BC250_ATOM_STATUS Bc250LinkAtomClock(BC250_LINK_ATOM* a,unsigned protocol,unsigned khz)
{
    long status;CHECK(protocol==0 || protocol==2 || protocol==3);CHECK(khz);
    CHECK(psp_locks==1 && ((CONNECTOR_LINK*)a->Io.Context)->ClockSession);
    if(trace_recovery) {CHECK(clock_argument_count<4);if(clock_argument_count<4)clock_arguments[clock_argument_count++]=khz;}
    status=step(a->Io.Context,"pixel-clock");tell("(%u %u kHz) ",protocol,khz);
    if(trace_recovery && clock_failures) {--clock_failures;return BC250_ATOM_IO;}
    return status?BC250_ATOM_IO:BC250_ATOM_OK;
}
long Bc250OptcProgram(BC250_DISP_IO* io,const BC250_TARGET_TIMING* t,const BC250_OPTC_SYNC* sync,int dp)
{
    CHECK(t->HActive && sync->VReady==340 && (dp==0 || dp==1));CHECK(!crtc_enabled && plane_blank);
    CHECK(sync->VStartup==20 && sync->VUpdateOffset==550 && sync->VUpdateWidth==255);
    if(trace_recovery) {timing_argument=*t;++timing_argument_count;}
    tell(dp?"dp ":"tmds ");return io_step(io,"otg-program");
}
long Bc250Dcn201OutputProgram(BC250_DISP_IO* io,const BC250_DML201_PLAN* p)
{ long s=io_step(io,"output-program");CHECK(p->Valid && !crtc_enabled && plane_blank);if(!s)output_black=1;return s; }
long Bc250ScalerProgramStopped(BC250_DISP_IO* io,const BC250_SCALER_PLAN* p,BC250_SCALER_RESULT* r)
{ CHECK(p->SourceWidth && plane_blank);memset(r,0,sizeof(*r));return io_step(io,"scaler"); }
long Bc250Dcn201Route(BC250_DISP_IO* io,unsigned mode,int connect)
{ CHECK(connect==1 && (mode==0 || mode==2 || mode==3));tell("%u=",mode);return io_step(io,"route"); }
long Bc250DpStreamProgram(BC250_DISP_IO* io,const BC250_TARGET_TIMING* t)
{ CHECK(t->PixelClockKhz && plane_blank);if(dp_stream_active)return STATUS_DEVICE_BUSY;return io_step(io,"dp-program"); }
long Bc250AuxOpenForDetection(BC250_AUX_SESSION* a,BC250_DISP_IO* io)
{ long s;CHECK(!aux_open);a->Io=io;a->Open=1;aux_open=1;s=io_step(io,"aux-open");return s; }
long Bc250AuxClose(BC250_AUX_SESSION* a)
{ long s;if(!a->Open)return 0;s=io_step(a->Io,"aux-close");if(persistent_aux_fail)s=STATUS_IO_DEVICE_ERROR;a->CleanupStatus=s;if(!s) {a->Open=0;aux_open=0;}return s; }
long Bc250AuxDpcdRead(BC250_AUX_SESSION* a,unsigned long address,unsigned char* data,unsigned long length)
{
    CHECK(aux_open && address && length);
    memset(data,0,length);
    if(cec_mock_enabled && ((address>=0x3000ul && address<0x3030ul) || address==(unsigned long)DP_DEVICE_SERVICE_IRQ_VECTOR_ESI1)) {
        if(drain_test)CHECK(device.Connector.Running);
        if(cec_mock_fail_aux) return STATUS_IO_DEVICE_ERROR;
        if(address==(unsigned long)DP_DEVICE_SERVICE_IRQ_VECTOR_ESI1 && length==1ul) {
            data[0]=cec_esi_irq;
        } else if(address>=0x3000ul && address+length<=0x3030ul) {
            memcpy(data,&cec_dpcd[address-0x3000ul],length);
        }
        return io_step(a->Io,"aux-read");
    }
    if(address==DP_LINK_BW_SET && length==2){data[0]=(unsigned char)inherited_rate;data[1]=(unsigned char)inherited_lanes;}
    else if(address==DP_LANE0_1_STATUS && length>=3){data[0]=0x77u;data[1]=0x77u;data[2]=DP_INTERLANE_ALIGN_DONE;}
    return io_step(a->Io,"aux-read");
}
long Bc250AuxDpcdSetIgnoreMsaTiming(BC250_AUX_SESSION* a,int enable)
{ CHECK(a && aux_open); if(drain_test)CHECK(device.Connector.Running); ++dp_msa_ignore_writes; dp_msa_ignore_last=enable; tell("msa=%d ",enable); return msa_fail?STATUS_IO_DEVICE_ERROR:0; }
long Bc250AuxTransfer(BC250_AUX_SESSION* a,unsigned long action,unsigned long address,unsigned char* data,unsigned long length,unsigned long* got)
{
    CHECK(aux_open && action==BC250_AUX_DP_WRITE && address && data && length);
    *got=length;
    if(cec_mock_enabled && ((address>=0x3000ul && address<0x3030ul) || address==(unsigned long)DP_DEVICE_SERVICE_IRQ_VECTOR_ESI1)) {
        if(drain_test)CHECK(device.Connector.Running);
        if(cec_mock_fail_aux) return STATUS_IO_DEVICE_ERROR;
        if(address==(unsigned long)DP_DEVICE_SERVICE_IRQ_VECTOR_ESI1 && length==1ul) {
            cec_esi_irq=(unsigned char)(cec_esi_irq & ~data[0]);
        } else if(address==DP_CEC_TUNNELING_IRQ_FLAGS && length==1ul) {
            cec_dpcd[0x04]=(unsigned char)(cec_dpcd[0x04] & ~data[0]);
            /* If another RX frame is queued in mock HW, reload it once RX_MSG_INFO is cleared. */
            if((data[0] & DP_CEC_RX_MESSAGE_INFO_VALID) && cec_rx_queue_head < cec_rx_queue_len) {
                unsigned idx=cec_rx_queue_head++;
                unsigned char sz=cec_rx_queue_sizes[idx];
                memcpy(&cec_dpcd[0x10],cec_rx_queue_data[idx],sz);
                cec_dpcd[0x02]=(unsigned char)(((sz-1u)&0x0Fu)|DP_CEC_RX_MESSAGE_ENDED);
                cec_dpcd[0x04]|=DP_CEC_RX_MESSAGE_INFO_VALID;
                cec_esi_irq|=DP_CEC_IRQ;
            }
        } else if(address==DP_CEC_TUNNELING_CONTROL && length==1ul) {
            cec_dpcd[0x01]=data[0];
            cec_last_ctrl=data[0];
            ++cec_ctrl_writes;
        } else if(address==DP_CEC_LOGICAL_ADDRESS_MASK && length==2ul) {
            cec_dpcd[0x0E]=data[0];
            cec_dpcd[0x0F]=data[1];
            cec_last_la=(uint16_t)data[0] | ((uint16_t)data[1]<<8);
            ++cec_la_writes;
        } else if(address==DP_CEC_TX_MESSAGE_INFO && length==1ul) {
            cec_dpcd[0x03]=data[0];
            if(data[0] & DP_CEC_TX_MESSAGE_SEND) {
                ++cec_tx_submits;
                cec_dpcd[0x03]=(unsigned char)(data[0] & ~DP_CEC_TX_MESSAGE_SEND);
                cec_dpcd[0x04]|=DP_CEC_TX_MESSAGE_SENT;
            }
        } else if(address>=0x3000ul && address+length<=0x3030ul) {
            memcpy(&cec_dpcd[address-0x3000ul],data,length);
        }
        return io_step(a->Io,"aux-write");
    }
    return io_step(a->Io,"aux-write");
}
long Bc250DpPhyConfigure(BC250_DISP_IO* io,unsigned lanes,int enhanced)
{ CHECK(lanes==4 && enhanced==1);return io_step(io,"phy"); }
long Bc250DpPhyPattern(BC250_DISP_IO* io,unsigned pattern,int enhanced)
{ CHECK(pattern<=4 && enhanced==1);return io_step(io,"pattern"); }
long Bc250DpPhyDisableTraining(BC250_DISP_IO* io) { return io_step(io,"phy-off"); }
/* BD-139: the model trains at the rate the plan's ladder picks, with TPS3 above HBR; train_fail one-shot ends the
 * next training in a clock recovery failure, as a sink that does not lock at that rate. */
static unsigned train_fail,trained_caps_rate;
enum BC250_DP_TRAIN_STATUS Bc250DpTrain(const BC250_DP_TRAIN_IO* io,const uint8_t caps[16],uint32_t khz,BC250_DP_TRAIN_RESULT* r)
{
    unsigned char data[6]={0};unsigned rate=Bc250DpFirstRate(caps,khz);
    CHECK(aux_open && (caps[DP_MAX_LANE_COUNT]&DP_MAX_LANE_COUNT_MASK)==4 && khz && rate);
    trained_caps_rate=caps[DP_MAX_LINK_RATE];
    memset(r,0,sizeof(*r));r->Rate=r->FirstRate=rate;r->Lanes=4;r->Enhanced=1;r->Attempts=1;
    r->EqPattern=rate>=20?3u:2u;r->Tried[0].Rate=rate;r->Tried[0].EqPattern=r->EqPattern;r->Tried[0].Phase=2;
    if(!io->Current(io->Context) || io->Enable(io->Context,rate,4,1) ||
       io->Write(io->Context,DP_LINK_BW_SET,data,2) || io->Pattern(io->Context,1) ||
       io->Drive(io->Context,0,0) || io->DelayUs(io->Context,400) ||
       io->Read(io->Context,DP_LANE0_1_STATUS,data,6)) {
        (void)io->Disable(io->Context);r->Status=BC250_DP_TRAIN_IO_ERROR;return r->Status;
    }
    if(train_fail) {
        --train_fail;(void)io->Disable(io->Context);
        r->Phase=r->Tried[0].Phase=1;r->AmdResult=r->Tried[0].AmdResult=1;r->Status=BC250_DP_TRAIN_CR_FAILED;
        return r->Status;
    }
    if(io->Pattern(io->Context,r->EqPattern) || io->Pattern(io->Context,0)) {
        (void)io->Disable(io->Context);r->Status=BC250_DP_TRAIN_IO_ERROR;return r->Status;
    }
    r->Phase=3;return BC250_DP_TRAIN_OK;
}
BC250_ATOM_STATUS Bc250LinkAtomStream(BC250_LINK_ATOM* a,unsigned protocol,unsigned khz,unsigned lanes,unsigned rate)
{ CHECK(khz && lanes==4 && (protocol==0?(rate==6 || rate==10 || rate==20 || rate==30):rate==0));
  tell("(%u kHz) %u=",khz,protocol);return step(a->Io.Context,"atom-stream")?BC250_ATOM_IO:BC250_ATOM_OK; }
int Bc250HdmiStreamProgram(BC250_HDMI_LINK* h,const BC250_ATOM_CALLBACKS* io,uint32_t khz,unsigned w,unsigned height,unsigned ht,unsigned vt)
{ long s;h->Io=*io;h->Dirty=1;CHECK(khz && w<ht && height<vt && !tx_enabled && !crtc_enabled);tell("(%u kHz %ux%u of %ux%u) ",khz,w,height,ht,vt);s=step(io->Context,"hdmi-program");return s?1:0; }
long Bc250OptcEnable(BC250_DISP_IO* io)
{ long s=io_step(io,"otg-on");CHECK(plane_blank && output_black && tx_enabled);if(!s)crtc_enabled=1;return s; }
long Bc250OptcSetDrr(BC250_DISP_IO* io,unsigned long minVt,unsigned long maxVt,unsigned long nomVt)
{ CHECK(io && nomVt>=4ul && nomVt<=BC250_VRR_OPTC2_MAX_VTOTAL && minVt>=nomVt && maxVt>=minVt && maxVt<=BC250_VRR_OPTC2_MAX_VTOTAL); ++optc_drr_sets; tell("drr=%lu..%lu ",minVt,maxVt); return drr_fail?STATUS_IO_DEVICE_ERROR:0; }
long Bc250OptcDisableDrr(BC250_DISP_IO* io,unsigned long nomVt)
{ CHECK(io && (nomVt==0ul || (nomVt>=4ul && nomVt<=BC250_VRR_OPTC2_MAX_VTOTAL))); if(drain_test)CHECK(device.Connector.Running); ++optc_drr_disables; tell("drr-off=%lu ",nomVt); return 0; }
static NTSTATUS DcnRuntimeSurface(BC250_DEVICE* d,BOOLEAN unblank,const BC250_WRITER_CLAIM* claim)
{ long s=boundary_step(d->ConnectorLink,unblank?"surface":"suspend-surface",0);CHECK(primary_locks && claim!=NULL && claim->Epoch==1ul && claim->Generation==77);if(unblank)CHECK(crtc_enabled && d->RuntimePostValid);
  CHECK(pipe_plans==pipe_programs);if(unblank)CHECK(pipe_programs);   /* BD-197: the plan before every surface write */
  /* BD-179: an internal unblank cannot lift the startup hold (DcnSetVisibilityCore). */
  if(!s) {scanned_surface=2;plane_blank=0;if(unblank && !d->StartVisibilityPending)otg_blank=0;}return s; }
static NTSTATUS DcnRestorePostDisplay(BC250_DEVICE* d,const BC250_WRITER_CLAIM* claim)
{
    long status=boundary_step(d->ConnectorLink,"original-surface",0);
    CHECK(primary_locks && crtc_enabled && claim!=NULL && claim->Epoch==1ul && claim->Generation==77);
    if(!status) {scanned_surface=1;plane_blank=0;otg_blank=0;++original_surface_restores;}
    return status;
}
long Bc250DpStreamUnblank(BC250_DISP_IO* io,unsigned khz,unsigned rate)
{ long s;CHECK(crtc_enabled && !plane_blank && khz && rate==link.Training.Rate && (rate==10 || rate==20 || rate==30));s=io_step(io,"dp-unblank");if(!s)dp_stream_active=1;return s; }
long Bc250Dcn201OutputBlank(BC250_DISP_IO* io,unsigned w,unsigned h,int blank)
{ long s=io_step(io,"output-video");tell("(%ux%u%s) ",w,h,blank?" black":"");CHECK(w && h && crtc_enabled && !plane_blank);if(!s)output_black=(unsigned)blank;return s; }
int Bc250HdmiStreamMute(BC250_HDMI_LINK* h,int mute)
{ CHECK(!mute && tx_enabled && !plane_blank && (!output_black || !link.RecoveryVisible));return step(h->Io.Context,"hdmi-unmute")?1:0; }
/* Wave D3 PCON protocol stubs (protocol state machine exercised in dp_pcon_test.c). */
static unsigned pcon_neg_calls, pcon_cc_calls, pcon_reset_calls, pcon_check_calls;
static unsigned pcon_cc_last;
static enum BC250_DP_PCON_STATUS pcon_neg_status = BC250_DP_PCON_OK;
static enum BC250_DP_PCON_STATUS pcon_check_status = BC250_DP_PCON_OK;
static unsigned pcon_trained_gbps = 0u;
enum BC250_DP_PCON_STATUS Bc250DpPconNegotiate(const BC250_DP_PCON_IO* io, const BC250_PCON_PLAN* plan, BC250_DP_PCON_RESULT* out)
{
    CHECK(io && io->Context == &link && io->Current && io->Read && io->Write && io->NowUs && io->DelayUs && plan && out && aux_open);
    memset(out, 0, sizeof(*out));
    ++pcon_neg_calls; tell("frl ");
    if (plan->Mode != BC250_PCON_MODE_FRL) return BC250_DP_PCON_OK;
    out->TouchedConfig = plan->SourceCtl ? 1u : 0u;
    out->Status = (unsigned)pcon_neg_status;
    if (pcon_neg_status == BC250_DP_PCON_OK) {
        out->LinkMode = 1u;
        out->TrainedFrlGbps = pcon_trained_gbps ? pcon_trained_gbps : plan->MaxFrlGbps;
    } else if (pcon_neg_status == BC250_DP_PCON_FRL_INSUFFICIENT) {
        out->LinkMode = 1u;
        out->TrainedFrlGbps = pcon_trained_gbps;
    }
    return pcon_neg_status;
}
static enum BC250_DP_PCON_STATUS pcon_cc_status = BC250_DP_PCON_OK;
enum BC250_DP_PCON_STATUS Bc250DpPconSetColorConv(const BC250_DP_PCON_IO* io, unsigned colorConv)
{ CHECK(io && io->Context == &link && io->Current && aux_open); ++pcon_cc_calls; pcon_cc_last = colorConv; tell("color=%u ", colorConv); return pcon_cc_status; }
enum BC250_DP_PCON_STATUS Bc250DpPconReset(const BC250_DP_PCON_IO* io, int resetFrl, int resetCc)
{ CHECK(io && aux_open && (resetFrl || resetCc)); ++pcon_reset_calls; if (resetCc) pcon_cc_last = BC250_PCON_COLOR_CONV_NONE; if(event_count<1024)events[event_count++]="pcon-reset"; return BC250_DP_PCON_OK; }
enum BC250_DP_PCON_STATUS Bc250DpPconCheckActive(const BC250_DP_PCON_IO* io, unsigned minFrl, unsigned* outTrained)
{ CHECK(io && aux_open && minFrl >= 9u); ++pcon_check_calls; if (outTrained) *outTrained = pcon_trained_gbps ? pcon_trained_gbps : minFrl; return pcon_check_status; }
/* Wave D4a DSC protocol stub (protocol state machine exercised in dp_dsc_test.c). */
static unsigned dsc_rx_enable_calls, dsc_rx_enable_last, dsc_rx_fail_write;
enum BC250_DP_DSC_STATUS Bc250DpDscSetRxEnable(const BC250_DP_DSC_IO* io, unsigned rxMode)
{
    CHECK(io && aux_open);
    if(drain_test)CHECK(operation_locks==1 && !spin_locks && device.Connector.Running);
    ++dsc_rx_enable_calls; dsc_rx_enable_last = rxMode;
    if(event_count<1024)events[event_count++]="dsc-rx";
    if(dsc_rx_fail_write==2) {clock_us=link.Deadline+1;return BC250_DP_DSC_IO_ERROR;}
    if(dsc_rx_fail_write && io->Write) { uint8_t z = 0u; (void)io->Write(io->Context, 0x160u, &z, 1u); return BC250_DP_DSC_IO_ERROR; }
    return BC250_DP_DSC_OK;
}
/* Real bc250_dp_cec.c is linked into connector_link_test.exe so ConnectorCecRequest,
 * ConnectorLinkCheck, ConnectorLinkSuspend, ConnectorLinkResume, and ConnectorLinkRelease
 * exercise the real DP-AUX HDMI-CEC state machine end to end. */
unsigned Bc250LinkAtomHdmiSymbolClock(unsigned khz,unsigned bpc)
{ if(khz<25000u)return 0u;if(bpc==8u)return khz<=300000u?khz:0u;if(bpc==10u)return khz<=240000u?(khz*5u)/4u:0u;return 0u; }
BC250_ATOM_STATUS Bc250LinkAtomClockBpc(BC250_LINK_ATOM* a,unsigned p,unsigned khz,unsigned bpc)
{ tell("%u-bit ",bpc);return Bc250LinkAtomClock(a,p,khz); }
BC250_ATOM_STATUS Bc250LinkAtomStreamBpc(BC250_LINK_ATOM* a,unsigned p,unsigned khz,unsigned lanes,unsigned rate,unsigned bpc)
{ tell("%u-bit ",bpc);return Bc250LinkAtomStream(a,p,khz,lanes,rate); }
long Bc250Dcn201PhyPllDeepColor(BC250_DISP_IO* io,unsigned mode,unsigned bpc)
{ tell("%u-bit %u=",bpc,mode);return io_step(io,"phypll-dc"); }
long Bc250Dcn201OutputProgramEx(BC250_DISP_IO* io,const BC250_DML201_PLAN* p,unsigned bpc,unsigned mode)
{ tell("%u-bit %u=",bpc,mode);return Bc250Dcn201OutputProgram(io,p); }
long Bc250Dcn201ColorBypass(BC250_DISP_IO* io,unsigned pipe)
{ CHECK(!pipe);return io_step(io,"color-bypass"); }
long Bc250Dcn201OutputBlankEx(BC250_DISP_IO* io,unsigned w,unsigned h,int blank,unsigned bpc)
{ tell("%u-bit ",bpc);return Bc250Dcn201OutputBlank(io,w,h,blank); }
long Bc250DpStreamProgramEx(BC250_DISP_IO* io,const BC250_TARGET_TIMING* t,unsigned bpc,int bt2020,int vsc)
{ tell("%u-bit bt2020=%d vsc=%d ",bpc,bt2020,vsc);return Bc250DpStreamProgram(io,t); }
enum BC250_DP_TRAIN_STATUS Bc250DpTrainBpc(const BC250_DP_TRAIN_IO* io,const uint8_t caps[16],uint32_t khz,unsigned bpc,BC250_DP_TRAIN_RESULT* r)
{ tell("%u-bit ",bpc);return Bc250DpTrain(io,caps,khz,r); }
int Bc250HdmiStreamProgramEx(BC250_HDMI_LINK* h,const BC250_ATOM_CALLBACKS* io,uint32_t khz,unsigned w,unsigned height,unsigned ht,unsigned vt,unsigned bpc,int bt2020,const BC250_HDR_PACKET* drm)
{ tell("%u-bit bt2020=%d drm=%s ",bpc,bt2020,!drm?"none":drm->Payload[0]?"metadata":"plain");return Bc250HdmiStreamProgram(h,io,khz,w,height,ht,vt); }
int Bc250HdrBuildDpVscSdp(unsigned bpc,unsigned col,int lim,BC250_HDR_PACKET* out)
{ if(!out)return 0;tell("vsc=%u-bit %u.%d ",bpc,col,lim);memset(out,0,sizeof(*out));return 1; }
int Bc250HdrBuildDpDrmSdp(unsigned eotf,const BC250_HDR10_METADATA* m,BC250_HDR_PACKET* out)
{ (void)eotf;if(!out)return 0;tell("drm=%s ",m?"metadata":"plain");memset(out,0,sizeof(*out));return 1; }
int Bc250HdrBuildHdmiDrmInfoFrame(unsigned eotf,const BC250_HDR10_METADATA* m,BC250_HDR_PACKET* out)
{ CHECK(eotf==BC250_HDR_EOTF_PQ);if(!out || drm_refuse)return 0;memset(out,0,sizeof(*out));out->Payload[0]=m!=NULL;return 1; }
int Bc250HdmiStreamUpdateHdr(BC250_HDMI_LINK* h,const BC250_HDR_PACKET* drm)
{
    CHECK(h && drm && spin_locks==1 && test_irql==2);
    CHECK(h->Io.Owned && h->Io.Owned(h->Io.Context));
    CHECK(h->Io.Read && h->Io.Write && h->Io.DelayUs && h->Io.DelayUs(h->Io.Context, 10u) == 0);
    ++hdmi_hdr_updates;
    return 0;
}
int Bc250HdmiStreamUpdateVrr(BC250_HDMI_LINK* h,unsigned slot,const BC250_HDR_PACKET* pkt)
{
    CHECK(h && (slot==BC250_HDMI_SLOT_FREESYNC_SPD || slot==BC250_HDMI_SLOT_VTEM) && spin_locks==1 && test_irql==2);
    CHECK(h->Io.Owned && h->Io.Owned(h->Io.Context));
    CHECK(h->Io.Read && h->Io.Write && h->Io.DelayUs && h->Io.DelayUs(h->Io.Context, 10u) == 0);
    ++hdmi_vrr_updates;tell("hdmi-vrr=%s ",pkt?"on":"off");
    return hdmi_vrr_fail?1:0;
}
int Bc250VrrBuildFreeSyncSpd(int isDp,unsigned ver,unsigned state,unsigned minHz,unsigned maxHz,unsigned fixedHz,int sdp13,BC250_HDR_PACKET* out)
{ (void)ver;(void)minHz;(void)maxHz;(void)sdp13;if(!out)return 0;tell("spd=%d/%u/%u ",isDp,state,fixedHz);memset(out,0,sizeof(*out));return 1; }
int Bc250VrrBuildDpAdaptiveSyncSdp(unsigned ver,uint32_t vt,BC250_HDR_PACKET* out)
{ (void)ver;(void)vt;if(!out)return 0;memset(out,0,sizeof(*out));return 1; }
int Bc250VrrBuildHdmiVtem(int en,unsigned vf,unsigned baseHz,int rb,BC250_HDR_PACKET* out)
{ (void)vf;(void)baseHz;(void)rb;if(!out)return 0;tell("vtem=%d ",en);memset(out,0,sizeof(*out));return 1; }
long Bc250DpInfoPacketWrite(BC250_DISP_IO* io,unsigned slot,const BC250_HDR_PACKET* pkt)
{ CHECK(io && io->Read && io->Write && io->Stall && io->BudgetUs>=1000u && pkt && spin_locks==1); ++dp_info_writes; dp_info_armed|=1u<<slot; tell("packet%u ",slot); return dp_info_writes==dp_info_fail_write?STATUS_IO_DEVICE_ERROR:0; }
long Bc250DpInfoPacketsStop(BC250_DISP_IO* io,unsigned mask)
{ CHECK(io && io->Read && io->Write && io->Stall && io->BudgetUs>=1000u && spin_locks==1); dp_info_armed&=~mask; ++dp_info_stops; tell("stop=%X ",mask); return 0; }

static void reset(unsigned kind)
{
    BC250_TARGET_TIMING t={148500,1920,280,88,44,1080,45,4,5,0x1E};
    memset(&device,0,sizeof(device));memset(&link,0,sizeof(link));memset(&snapshot,0,sizeof(snapshot));
    memset(diag_snapshot,0,sizeof(diag_snapshot));memset(log_ring,0,sizeof(log_ring));log_next=diag_locks=0;
    memset(&inherited_hdmi,0,sizeof(inherited_hdmi));
    inherited_restores=inherited_frees=nested_primary=hdmi_fail_once=0;
    device.Mmio=&fake_mmio;device.PciId=0x13FE1002ul;device.DcnCaps=Bc250DcnCapsForPciId(device.PciId);device.Profile=DeviceRow(0x1002u,0x13FEu);
    device.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;
    hdr_meta_resets=vrr_state_resets=dp_info_writes=dp_info_stops=dp_info_armed=dp_info_fail_write=hdmi_hdr_updates=hdmi_vrr_updates=optc_drr_sets=optc_drr_disables=dp_msa_ignore_writes=last_tx_on_khz=0;
    dp_msa_ignore_last=-1;
    rundown_fail=0;rundown_refs=0;cec_guarded_data=NULL;
    cec_mock_enabled=0;cec_mock_fail_aux=0;memset(cec_dpcd,0,sizeof(cec_dpcd));cec_esi_irq=0;
    cec_ctrl_writes=cec_la_writes=cec_tx_submits=0;cec_last_ctrl=0;cec_last_la=0;
    cec_rx_queue_len=cec_rx_queue_head=0;
    device.DcnWriteEnabled=1;device.VidPnFlipEnabled=1;device.ConnectorLink=&link;
    device.RuntimeFramebuffer=framebuffer;device.RuntimeFramebufferLength=sizeof(framebuffer);
    device.RuntimeFramebufferPhysical.QuadPart=0x100000;device.Post.Width=1920;device.Post.Height=1080;device.Post.Pitch=7680;
    device.SourceVisible=1;device.ModeActive=1;device.RuntimePostValid=1;
    link.Device=&device;link.Io.Context=&link;link.Atom.Io.Context=&link;link.Atom.Io.Owned=LinkOwned;
    link.DmlWorkspace=workspace;link.AtomWorkspace=atom_workspace;link.CrystalKhz=27000;link.Current.Inherited=LINK_INHERITED_MODE;link.Active=0;
    link.Protocol=kind==BC250_SINK_DP?0:kind==BC250_SINK_DVI?2:3;
    hw_dig_mode=link.Protocol;
    link.PixelKhz=148500;link.Rate=10;link.Lanes=4;link.NeedsDisable=1;
    snapshot.Generation=7;snapshot.Sink.Kind=kind;snapshot.Sink.MaxPixelClockKhz=300000;
    snapshot.Sink.TargetCount=1;snapshot.Sink.Targets[0]=t;snapshot.Sink.Dpcd[DP_MAX_LANE_COUNT]=4;
    snapshot.Sink.Dpcd[DP_DPCD_REV]=DP_DPCD_REV_11;snapshot.Sink.Dpcd[DP_MAX_LINK_RATE]=10;inherited_rate=10;inherited_lanes=4;tx_off_khz=tx_off_lanes=0;
    train_fail=trained_caps_rate=measure_calls=measure_fail=measure_expire=0;measure_hz=0;
    device.InheritedSignalValid=1;device.Modeset.InheritedSupport=1;
    device.InheritedSignal.PixelRate=148500000;
    device.InheritedSignal.ActiveSize.cx=1920;device.InheritedSignal.ActiveSize.cy=1080;
    device.InheritedSignal.TotalSize.cx=2200;device.InheritedSignal.TotalSize.cy=1125;
    inherited_timing=t;inherited_timing_fail=0;
    device.Psp=&device;device.MmioPspEnabled=TRUE;
    psp_locks=psp_wait_fail=psp_cancel_on_wait=psp_waits=psp_releases=0;psp_last_timeout=0;
    trace_recovery=clock_failures=clock_argument_count=timing_argument_count=0;
    cold_allocations=cold_fail_allocation=cold_capture_fail=cold_identity_fail=0;
    cold_atom_fail=cold_refclk_fail=cold_live_writes=0;
    policy_mode=policy_address_refused=policy_read_refused=0;policy_before=policy_written=0;
    boundary_steps=fail_step=cancel_step=power_step=timeout_step=cancel_after=0;
    msa_fail=drr_fail=hdmi_vrr_fail=drm_refuse=vrr_primes=0;telling=0;told[0]=0;
    operation_locks=primary_locks=spin_locks=fp_saved=fp_saves=fp_restores=0;
    primary_enters=primary_exits=audio_starts=audio_stops=plan_calls=logs=0;
    primary_end_fail=0;
    test_irql=fault_blank=acquire_fail=hdmi_stop_fail=save_fail=plan_fail=bad_clocks=clock_reads=0;
    plan64_calls=plan64_refuse_khz=plan_last_pitch=0;
    plan_invalid=optc_reason=0;
    cursor_width=plan_fail_cursor=cursor_gone=cursor_ready=cursor_ready_ttu=cursor_gone_programs=0;
    memset(&cursor_pipe,0,sizeof(cursor_pipe));
    apply_count=plane_blank=otg_blank=output_black=aux_open=dp_stream_active=event_count=fault_triggered=0;
    pipe_programs=pipe_plans=0;
    persistent_aux_fail=firmware_frees=pool_frees=audio_debt=audio_untried=0;
    scanned_surface=1;original_surface_restores=0;
    lose_at_retry=0;tx_enabled=crtc_enabled=1;observed_generation=7;clock_us=100;thread=(PKTHREAD)(uintptr_t)1;
    connector_enabled=1;snapshot_given=&snapshot;snapshot_refs=0;
}
static NTSTATUS commit(void)
{ const BC250_TARGET_TIMING* t=&snapshot.Sink.Targets[0];return ConnectorLinkCommit(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY); }
static void balanced(void)
{ CHECK(!operation_locks && !primary_locks && !spin_locks && !fp_saved && !psp_locks && !link.ClockSession);CHECK(!link.Owner && !link.Cleanup);CHECK(primary_enters==primary_exits && fp_saves==fp_restores);CHECK(aux_open==(unsigned)link.Aux.Open);if(device.Mmio && !persistent_aux_fail)CHECK(!aux_open); }
static void success(void)
{
    unsigned kind;
    for(kind=BC250_SINK_DP;kind<=BC250_SINK_DVI;++kind) {
        unsigned old_steps;D3DKMDT_VIDEO_SIGNAL_INFO signal;
        reset(kind);CHECK(commit()==0);balanced();CHECK(link.Active && !link.Current.Inherited && link.Current.Valid);
        CHECK(link.Completed==1 && !link.Refused && link.Phase==6 && audio_starts==1);
        CHECK(device.RuntimePostValid && device.SourceVisible && !plane_blank && !otg_blank && !output_black);
        CHECK(device.RuntimePost.Width==1920 && device.RuntimePost.Pitch==7680);
        CHECK(device.RuntimePost.PhysicAddress.QuadPart==device.RuntimeFramebufferPhysical.QuadPart);
        CHECK(link.Signal.PixelRate==148500000 && link.Signal.TotalSize.cx==2200);
        before("plane-blank","otg-off");before("tx-off","otg-off");before("pipe","pixel-clock");
        before("otg-program","output-program");before("output-program","otg-on");
        before("scaler","route");before("route","tx-on");before("tx-on","otg-on");
        before("otg-on","surface");before("surface","output-video");CHECK(event_total("route")==2);
        if(kind==BC250_SINK_DP) {before("dp-program","aux-open");before("aux-close","otg-on");before("dp-unblank","output-video");}
        if(kind==BC250_SINK_HDMI) {before("hdmi-program","tx-on");before("output-video","hdmi-unmute");}
        CHECK(ConnectorLinkCurrentSignal(&device,&signal)==0 && signal.PixelRate==148500000);
        observed_generation=8;CHECK(ConnectorLinkCurrentSignal(&device,&signal)==STATUS_DEVICE_NOT_READY);observed_generation=7;
        old_steps=boundary_steps;CHECK(commit()==0 && boundary_steps==old_steps && audio_starts==1 && audio_stops==1);balanced();
        /* A descriptor flag that no register takes (bit 0) keeps the running mode. A sync polarity (bit 1) is another mode. */
        snapshot.Sink.Targets[0].Flags=0x1F;CHECK(commit()==0 && boundary_steps==old_steps && link.Current.Timing.Flags==0x1E);balanced();
        snapshot.Sink.Targets[0].Flags=0x1C;CHECK(commit()==0 && boundary_steps>old_steps && link.Current.Timing.Flags==0x1C);balanced();
    }
}
static void refusal(void)
{
    reset(BC250_SINK_HDMI);observed_generation=8;CHECK(commit()==STATUS_RETRY);CHECK(!boundary_steps);balanced();
    reset(BC250_SINK_HDMI);device.Mmio=NULL;CHECK(commit()==STATUS_RETRY);CHECK(!boundary_steps);balanced();
    reset(BC250_SINK_HDMI);device.DcnWriteEnabled=0;CHECK(commit()==STATUS_RETRY);CHECK(!boundary_steps);balanced();
    reset(BC250_SINK_HDMI);test_irql=2;CHECK(commit()==STATUS_INVALID_PARAMETER && !boundary_steps);test_irql=0;balanced();
    reset(BC250_SINK_HDMI);snapshot.Sink.MaxPixelClockKhz=100000;CHECK(commit()==STATUS_NOT_SUPPORTED && !boundary_steps);balanced();
    reset(BC250_SINK_HDMI);device.RuntimeFramebufferLength=1;CHECK(commit()==STATUS_GRAPHICS_INVALID_STRIDE && !boundary_steps);balanced();
    reset(BC250_SINK_HDMI);save_fail=1;CHECK(commit()==STATUS_NOT_SUPPORTED && !primary_enters);balanced();
    reset(BC250_SINK_HDMI);plan_fail=1;CHECK(commit()==STATUS_NOT_SUPPORTED && !primary_enters);balanced();
    reset(BC250_SINK_HDMI);acquire_fail=1;CHECK(commit()==STATUS_DEVICE_BUSY && !primary_enters);balanced();
    reset(BC250_SINK_HDMI);device.HdmiLinkContext=&inherited_hdmi;hdmi_stop_fail=1;CHECK(commit()==STATUS_DEVICE_DATA_ERROR && primary_enters==1);balanced();
    reset(BC250_SINK_HDMI);audio_debt=1;CHECK(commit()==STATUS_DEVICE_NOT_READY && primary_enters==1 && !apply_count);balanced();
    reset(BC250_SINK_HDMI);bad_clocks=1;CHECK(commit()==STATUS_DEVICE_DATA_ERROR && !apply_count);balanced();
    reset(BC250_SINK_HDMI);CHECK(ConnectorLinkCommit(&device,&snapshot,&snapshot.Sink.Targets[0],1000,1080,D3DKMDT_VPPS_IDENTITY)==STATUS_GRAPHICS_INVALID_VIDPN && !boundary_steps);balanced();
    reset(BC250_SINK_HDMI);snapshot.Sink.TargetCount=0;CHECK(commit()==STATUS_GRAPHICS_INVALID_VIDPN && !boundary_steps);balanced();
}
static void failure_sweep(void)
{
    unsigned kind,n,total;
    for(kind=BC250_SINK_DP;kind<=BC250_SINK_DVI;++kind) {
        reset(kind);CHECK(commit()==0);total=boundary_steps;
        for(n=1;n<=total;++n) {
            reset(kind);fail_step=n;CHECK(!NT_SUCCESS(commit()));CHECK(fault_triggered);balanced();
            CHECK(link.Refused==1 && link.Completed==0);
            if(primary_enters)CHECK(!link.Active && !device.RuntimePostValid && !device.SourceVisible && plane_blank);
        }
    }
}
static void rollback(void)
{
    unsigned kind,n,total;
    for(kind=BC250_SINK_DP;kind<=BC250_SINK_DVI;++kind) {
        reset(kind);CHECK(commit()==0);total=boundary_steps;
        for(n=2;n<=total;++n) {
            BC250_TARGET_TIMING previous;
            reset(kind);CHECK(commit()==0);previous=link.Current.Timing;
            snapshot.Sink.Targets[0].PixelClockKhz=148510;boundary_steps=0;event_count=0;fail_step=n;fault_triggered=0;
            CHECK(!NT_SUCCESS(commit()));CHECK(fault_triggered);balanced();
            CHECK(link.Active && device.RuntimePostValid && device.SourceVisible);
            CHECK(Bc250TargetTimingEqual(&link.Current.Timing,&previous));
            CHECK(link.Completed==1 && link.Refused==1 && audio_starts==(event_total("restore-surface")?2u:1u));
        }
    }
}
static void cancellation_and_power(void)
{
    unsigned mode,n,total;
    reset(BC250_SINK_DP);CHECK(commit()==0);total=boundary_steps;
    for(mode=0;mode<3;++mode)for(n=2;n<=total;++n) {
        reset(BC250_SINK_DP);CHECK(commit()==0);snapshot.Sink.Targets[0].PixelClockKhz=148510;
        boundary_steps=0;event_count=0;fault_triggered=0;
        if(mode==0)cancel_step=n;else if(mode==1)power_step=n;else timeout_step=n;
        CHECK(!NT_SUCCESS(commit()));CHECK(fault_triggered);balanced();
        if(mode<2 && n!=2)CHECK(!link.Active && !device.RuntimePostValid && !device.SourceVisible);
        else if(mode<2)CHECK(link.Active && device.RuntimePostValid);
        else CHECK(link.Active && device.RuntimePostValid); // new bounded replay can recover after one expired operation
        if(mode==0)CHECK(event_total("pipe")<=1); // never replay a stale generation
    }
}
static void disable_suspend_resume(void)
{
    D3DKMDT_VIDEO_SIGNAL_INFO s;unsigned next_fail;
    reset(BC250_SINK_HDMI);CHECK(commit()==0);CHECK(ConnectorLinkCommit(&device,&snapshot,NULL,0,0,D3DKMDT_VPPS_IDENTITY)==0);
    balanced();CHECK(!link.Active && !device.RuntimePostValid && !device.SourceVisible && !tx_enabled);
    CHECK(!link.Current.Valid && !link.Previous.Valid);
    CHECK(ConnectorLinkCurrentSignal(&device,&s)==STATUS_DEVICE_NOT_READY);
    /* A prepared inherited link is active (cold_prepare): suspend restores the firmware surface under the writer. */
    reset(BC250_SINK_HDMI);link.Active=1;
    CHECK(ConnectorLinkSuspend(&device)==0 && link.Suspended && primary_enters==1);balanced();
    CHECK(event_total("original-surface")==1 && event_total("visibility-off")==1);
    CHECK(ConnectorLinkResume(&device,7)==0 && !link.Suspended);balanced();
    reset(BC250_SINK_HDMI);CHECK(commit()==0);
    /* Suspend caller owns Connector.Operation. DcnRuntimeSurface's production
     * implementation does not require this transaction's LinkOwned callback. */
    CHECK(ConnectorLinkSuspend(&device)==0 && link.Suspended);balanced();
    CHECK(ConnectorLinkCurrentSignal(&device,&s)==STATUS_DEVICE_NOT_READY);
    CHECK(ConnectorLinkResume(&device,7)==0);balanced();CHECK(link.Active && !link.Suspended && !device.SourceVisible && otg_blank && !plane_blank);
    reset(BC250_SINK_HDMI);CHECK(commit()==0);next_fail=boundary_steps+1;fail_step=next_fail;
    CHECK(!NT_SUCCESS(ConnectorLinkResume(&device,7)));balanced();CHECK(!link.Active && !device.RuntimePostValid);
    reset(BC250_SINK_HDMI);CHECK(commit()==0);device.Mmio=NULL;
    CHECK(!NT_SUCCESS(ConnectorLinkResume(&device,7)));balanced();CHECK(link.Active && device.RuntimePostValid); // refused before mutation
    reset(BC250_SINK_HDMI);audio_debt=1;CHECK(ConnectorLinkDisable(&device,7)==STATUS_DEVICE_NOT_READY && !primary_enters && !boundary_steps);balanced();
    reset(BC250_SINK_HDMI);audio_debt=1;CHECK(ConnectorLinkSuspend(&device)==STATUS_DEVICE_NOT_READY && !primary_enters && !boundary_steps);balanced();
}
/* ISM (verify-15-28, 23): an HPD edge moves the connector to generation 8 while the link carries generation 7's mode.
 * A disable that fails partway leaves the link active with that mode. Before the fix, Begin had written 8 into
 * link.Generation, so ConnectorLinkCurrentSignal gave the old sink's signal to the new generation. The link keeps
 * the old sink's generation now, and answers NOT_READY until the worker's next disable takes the link off. */
static void failed_disable_generation(void)
{
    D3DKMDT_VIDEO_SIGNAL_INFO s;unsigned kind,n,total;
    for(kind=BC250_SINK_DP;kind<=BC250_SINK_DVI;++kind) {
        reset(kind);CHECK(commit()==0);balanced();boundary_steps=0;
        observed_generation=8;CHECK(ConnectorLinkDisable(&device,8)==STATUS_SUCCESS);balanced();total=boundary_steps;
        CHECK(total && !link.Active);
        for(n=1;n<=total;++n) {
            reset(kind);CHECK(commit()==0);balanced();CHECK(link.Generation==7);
            observed_generation=8;boundary_steps=0;event_count=0;fail_step=n;fault_triggered=0;
            CHECK(!NT_SUCCESS(ConnectorLinkDisable(&device,8)));CHECK(fault_triggered);balanced();
            CHECK(link.Active && link.Generation==7);
            CHECK(ConnectorLinkCurrentSignal(&device,&s)==STATUS_DEVICE_NOT_READY);
            /* The worker's re-arm: the next disable of generation 8 takes the link off. */
            fail_step=0;CHECK(ConnectorLinkDisable(&device,8)==STATUS_SUCCESS);balanced();
            CHECK(!link.Active && link.Generation==8);
            CHECK(ConnectorLinkCurrentSignal(&device,&s)==STATUS_DEVICE_NOT_READY);
        }
    }
    /* A disable that succeeds takes the new generation, as before. */
    reset(BC250_SINK_HDMI);CHECK(commit()==0);observed_generation=8;
    CHECK(ConnectorLinkDisable(&device,8)==STATUS_SUCCESS && !link.Active && link.Generation==8);balanced();
    reset(BC250_SINK_HDMI);
}
/* The hardware pointer: the plan budgets its cursor, a timing that DML refuses with
 * the cursor is planned again without it, the cursor goes off before the pipe changes and comes back on the new
 * pipe, and the inherited pipe gets the plan's cursor TTU from the cursor. */
static void hardware_pointer(void)
{
    unsigned base;
    reset(BC250_SINK_DP);CHECK(commit()==0);balanced();base=plan_calls;
    CHECK(link.Current.CursorWidth==0 && cursor_ready==1 && cursor_pipe.CursorWidth==0);
    reset(BC250_SINK_DP);cursor_width=256;CHECK(commit()==0);balanced();
    CHECK(plan_calls==base && link.Current.CursorWidth==256 && cursor_gone && !cursor_gone_programs);
    CHECK(cursor_ready==1 && !cursor_ready_ttu && cursor_pipe.CursorWidth==256 && pipe_programs);
    CHECK(cursor_pipe.RefClockKhz==48000 && cursor_pipe.PixelClockKhz==snapshot.Sink.Targets[0].PixelClockKhz);
    CHECK(cursor_pipe.Delivery==77 && cursor_pipe.DeliveryPre==66);
    /* D3 takes the cursor off; the resume applies the mode again and the cursor comes back. */
    cursor_gone=cursor_ready=0;
    CHECK(ConnectorLinkSuspend(&device)==0 && cursor_gone==1);balanced();
    CHECK(ConnectorLinkResume(&device,7)==0 && cursor_ready==1 && cursor_pipe.CursorWidth==256);balanced();
    /* A detach takes it off. */
    cursor_gone=0;CHECK(ConnectorLinkCommit(&device,&snapshot,NULL,0,0,D3DKMDT_VPPS_IDENTITY)==0);balanced();
    CHECK(cursor_gone>=1);
    /* A timing that has no plan with a cursor: planned again without one, the mode stays, no pointer on it. */
    reset(BC250_SINK_DP);cursor_width=256;plan_fail_cursor=1;CHECK(commit()==0);balanced();
    CHECK(plan_calls==2*base && link.Current.CursorWidth==0 && cursor_ready==1 && cursor_pipe.CursorWidth==0);
    /* A refused suspend or disable still takes the cursor off: the adapter powers down or the link goes away all the
     * same, and a cursor left on would be written again over the registers that D0 resets (review of the pointer). */
    reset(BC250_SINK_HDMI);audio_debt=1;CHECK(ConnectorLinkSuspend(&device)==STATUS_DEVICE_NOT_READY && cursor_gone==1);
    reset(BC250_SINK_HDMI);audio_debt=1;CHECK(ConnectorLinkDisable(&device,7)==STATUS_DEVICE_NOT_READY && cursor_gone==1);
    /* The firmware's pipe: the cursor writes the plan's cursor TTU itself, at the start and at each resume. */
    reset(BC250_SINK_HDMI);device.ConnectorLink=NULL;cursor_width=256;
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS && link.Current.Inherited);
    CHECK(cursor_ready==1 && cursor_ready_ttu==1 && cursor_pipe.CursorWidth==256 && cursor_pipe.Delivery==77);
    CHECK(ConnectorLinkSuspend(&device)==0 && cursor_gone==1);balanced();
    CHECK(ConnectorLinkResume(&device,7)==0 && cursor_ready==2 && cursor_ready_ttu==2);balanced();
    /* The release (also the one of a start refused after this adoption, connector.c) takes the cursor off. */
    cursor_gone=0;CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS && cursor_gone==1);
}
/* BD-188, lab 2026-10-20 (31v3): hibernate with a DP sink on a runtime mode, and the sink compare after D0 differs
 * ("resume discovery generation 15 same 0"). The changed-sink resume replays no timing and writes nothing, but the
 * link leaves its suspended state; the worker's disable and the OS commit follow. Before the fix the link stayed
 * suspended: the commit lit the link ("enabled generation 15 ... active 1"), and ConnectorLinkCurrentSignal still
 * answered NOT_READY to DescribeAllocation and DP audio, so the monitor stayed dark until a restart. */
static void changed_sink_resume(void)
{
    D3DKMDT_VIDEO_SIGNAL_INFO s;unsigned steps,enters;BOOLEAN active,connected;
    reset(BC250_SINK_DP);CHECK(commit()==0);balanced();
    CHECK(ConnectorLinkSuspend(&device)==0 && link.Suspended);balanced();
    steps=boundary_steps;enters=primary_enters;
    ConnectorLinkResumeChanged(&device);
    CHECK(!link.Suspended && boundary_steps==steps && primary_enters==enters);balanced();
    CHECK(ConnectorLinkDisable(&device,7)==0);balanced();CHECK(!link.Active);
    sink_connected=1;
    CHECK(ConnectorLinkNeedsPowerOn(&device,&active,&connected) && !active && connected);balanced();
    sink_connected=0;
    CHECK(commit()==0);balanced();CHECK(link.Active && !link.Suspended);
    CHECK(ConnectorLinkCurrentSignal(&device,&s)==0 && s.PixelRate==148500000);
    /* No link context: nothing to resume, nothing touched. */
    device.ConnectorLink=NULL;ConnectorLinkResumeChanged(&device);
    CHECK(!operation_locks);
}
/* BD-195, 31v2's sequence: the firmware display is inherited and no runtime mode was ever applied (RuntimePost empty,
 * RuntimePostValid 0). The detach adopts the reserved buffer inside its writer before it sets RuntimeDisplayChanged
 * (I3, which the fake End checks for every writer). A re-plug on DP, on HDMI, and from one to the other then commits.
 * While the link is off, suspend and resume take no writer and touch no hardware (I6), even when Begin would refuse. */
static void detach_before_apply(void)
{
    unsigned from,to,steps,enters;BOOLEAN active,connected;
    for(from=BC250_SINK_DP;from<=BC250_SINK_HDMI;++from)for(to=BC250_SINK_DP;to<=BC250_SINK_HDMI;++to) {
        reset(from);link.Active=1;device.RuntimePostValid=0;adopt_calls=0;
        CHECK(ConnectorLinkDisable(&device,7)==STATUS_SUCCESS);balanced();
        CHECK(adopt_calls==1 && device.RuntimeDisplayChanged && !device.RuntimePostValid && !link.Active);
        CHECK(device.RuntimePost.Pitch==7680 && device.RuntimePost.PhysicAddress.QuadPart==0x100000);
        CHECK(!device.SourceVisible && !tx_enabled && plane_blank);
        steps=boundary_steps;enters=primary_enters;acquire_fail=1;
        CHECK(ConnectorLinkSuspend(&device)==STATUS_SUCCESS && link.Suspended);balanced();
        CHECK(ConnectorLinkResume(&device,7)==STATUS_SUCCESS && !link.Suspended);balanced();
        CHECK(boundary_steps==steps && primary_enters==enters && !nested_primary);
        acquire_fail=0;snapshot.Sink.Kind=to;
        CHECK(commit()==STATUS_SUCCESS);balanced();
        CHECK(adopt_calls==2 && link.Active && link.Current.Valid && device.RuntimePostValid);
        CHECK(device.RuntimeDisplayChanged && device.RuntimePost.Pitch==7680 && device.SourceVisible);
        CHECK(link.Protocol==(to==BC250_SINK_DP?0u:3u));
    }
    /* The power-on question of CommitVidPn (display.c): a connected sink with the link off and not suspended. */
    reset(BC250_SINK_DP);sink_connected=1;
    CHECK(ConnectorLinkNeedsPowerOn(&device,&active,&connected) && !active && connected);balanced();
    link.Suspended=1;CHECK(!ConnectorLinkNeedsPowerOn(&device,&active,&connected) && connected);link.Suspended=0;
    link.Active=1;CHECK(!ConnectorLinkNeedsPowerOn(&device,&active,&connected) && active && connected);link.Active=0;
    sink_connected=0;CHECK(!ConnectorLinkNeedsPowerOn(&device,&active,&connected) && !connected);
    sink_connected=1;device.ConnectorLink=NULL;
    CHECK(!ConnectorLinkNeedsPowerOn(&device,&active,&connected) && !active && connected);
    CHECK(!operation_locks && !boundary_steps && !primary_enters);
    sink_connected=0;
}
static void end_failure_propagation(void)
{
    unsigned arm,begin=checks,bad=failures;
    // The production End preserves its writer state when synchronization
    // fails. Each real caller must surface that failure and release only its
    // unrelated PASSIVE locks. It must not start audio after a failed End.
    for(arm=0;arm<6;++arm) {
        reset(BC250_SINK_HDMI);
        // An inactive link suspends without the writer (BD-195), so the suspend arm starts from an active one.
        if(arm==2 || arm==3 || arm==4)CHECK(commit()==STATUS_SUCCESS);
        if(arm==4)psp_wait_fail=1;
        if(arm==5) {
            device.HdmiLinkContext=&inherited_hdmi;
            inherited_hdmi.Device=&device;inherited_hdmi.Link.Dirty=1;
        }
        primary_end_fail=1;
        if(arm==0)CHECK(commit()==STATUS_IO_DEVICE_ERROR && !audio_starts && link.Refused==1);
        if(arm==1)CHECK(ConnectorLinkDisable(&device,7)==STATUS_IO_DEVICE_ERROR);
        if(arm==2)CHECK(ConnectorLinkSuspend(&device)==STATUS_IO_DEVICE_ERROR);
        if(arm==3 || arm==4)CHECK(ConnectorLinkResume(&device,7)==STATUS_IO_DEVICE_ERROR);
        if(arm==5)CHECK(!HdmiLinkStop(&device));
        CHECK(primary_locks==1 && primary_enters==primary_exits+1);
        CHECK(!operation_locks && !spin_locks && !fp_saved && !psp_locks && !link.ClockSession && !link.Owner);
    }
    printf("Connector End failure: %u checks, %u failures; six callers propagate and retain writer ownership\n",checks-begin,failures-bad);
    reset(BC250_SINK_HDMI);
}
static void ownership_and_cleanup(void)
{
    ULONGLONG original_deadline,now_before;
    reset(BC250_SINK_DP);Begin(&link,7,FALSE);
    CHECK(LinkOwned(&link));thread=(PKTHREAD)(uintptr_t)2;CHECK(!LinkOwned(&link));
    CHECK(LinkDelay(&link,1)==-1);thread=(PKTHREAD)(uintptr_t)1;
    now_before=clock_us;CHECK(LinkDelay(&link,100001)==-1 && clock_us==now_before);
    CHECK(LinkDelay(&link,1000)==0 && clock_us==now_before+1000);
    CHECK(LinkDelay(&link,1001)==0 && clock_us==now_before+2001);
    original_deadline=link.Deadline;clock_us=original_deadline+1;observed_generation=8;
    link.Io.BudgetUs=123;link.Io.StalledUs=122;link.Aux.Io=&link.Io;link.Aux.Open=1;aux_open=1;
    CHECK(!LinkOwned(&link));CHECK(CloseAux(&link)==0 && !link.Aux.Open);
    CHECK(link.Deadline==original_deadline && !link.Cleanup && link.Io.BudgetUs==123 && link.Io.StalledUs==122);
    CHECK(!LinkOwned(&link));End(&link);balanced();
    reset(BC250_SINK_DP);Begin(&link,7,FALSE);link.Aux.Io=&link.Io;link.Aux.Open=1;aux_open=1;
    device.Mmio=NULL;CHECK(!NT_SUCCESS(CloseAux(&link)) && link.Aux.Open);
    CHECK(!link.Cleanup);device.Mmio=&fake_mmio;CHECK(CloseAux(&link)==0);End(&link);balanced();
}
static void retained_aux_journal(void)
{
    unsigned old_steps;
    reset(BC250_SINK_DP);CHECK(commit()==0);
    snapshot.Sink.Targets[0].PixelClockKhz=148510;
    /* A prior controller cleanup failed. The journal must survive and a later
     * operation must not overwrite it by opening a fresh AUX session. */
    link.Aux.Open=1;aux_open=1;persistent_aux_fail=1;event_count=0;
    CHECK(!NT_SUCCESS(commit()));balanced();CHECK(link.Aux.Open && aux_open);
    CHECK(!link.Active && !device.RuntimePostValid && !device.SourceVisible);
    CHECK(event_total("aux-open")==0 && event_total("pipe")==0);
    Begin(&link,7,FALSE);old_steps=boundary_steps;
    CHECK(Apply(&link,&link.Current,link.Caps,NULL,FALSE)==STATUS_INVALID_DEVICE_STATE && boundary_steps==old_steps);
    End(&link);
    /* PnP release is terminal. It reports restoration failure, frees the owner
     * and cannot claim to have restored the failed controller state. */
    CHECK(!NT_SUCCESS(ConnectorLinkRelease(&device)));
    CHECK(!device.ConnectorLink && pool_frees==3 && firmware_frees==1 && link.Aux.Open);
    balanced();old_steps=boundary_steps;CHECK(ConnectorLinkRelease(&device)==0 && pool_frees==3 && boundary_steps==old_steps);
    reset(BC250_SINK_DP);link.Aux.Io=&link.Io;link.Aux.Open=1;aux_open=1;
    CHECK(ConnectorLinkRelease(&device)==0);CHECK(!device.ConnectorLink && pool_frees==3 && firmware_frees==1);
    CHECK(!link.Aux.Open);balanced();
}
static void cold_prepare(void)
{
    unsigned kind,fault;
    for(kind=BC250_SINK_DP;kind<=BC250_SINK_DVI;++kind) {
        reset(kind);device.ConnectorLink=NULL;
        CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS);
        CHECK(device.ConnectorLink==&link && snapshot.Sink.TargetCount==1 && plan_calls==2);
        CHECK(cold_allocations==3 && !pool_frees && !cold_live_writes);
        CHECK(link.Active && link.Current.Inherited && !link.Owner && !primary_enters);
        CHECK(!apply_count && !audio_starts && !audio_stops && tx_enabled && crtc_enabled);
        CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);
        CHECK(pool_frees==3 && firmware_frees==1 && !device.ConnectorLink);
        CHECK(device.Connector.FirstOpen.Recorded && device.Connector.FirstOpen.Step==BC250_OPEN_READY);
        device.RuntimeFramebuffer=NULL;
        CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,8)==STATUS_NOT_SUPPORTED);
        CHECK(device.Connector.FirstOpen.Step==BC250_OPEN_READY && device.Connector.FirstOpen.Generation==7);
    }
    for(fault=1;fault<=7;++fault) {
        CONNECTOR_LINK* out=(CONNECTOR_LINK*)(uintptr_t)1;
        reset(BC250_SINK_HDMI);device.ConnectorLink=NULL;
        if(fault<=3)cold_fail_allocation=fault;
        if(fault==4)cold_capture_fail=1;
        if(fault==5)cold_identity_fail=1;
        if(fault==6)cold_atom_fail=1;
        if(fault==7)cold_refclk_fail=1;
        CHECK(!NT_SUCCESS(OpenContext(&device,7,&out)) && out==NULL);
        CHECK(pool_frees==(fault<=3?fault-1:3u));
        CHECK(!cold_live_writes && !apply_count && !device.ConnectorLink);
        CHECK(device.Connector.FirstOpen.Recorded && device.Connector.FirstOpen.Step==fault+3);
        CHECK(device.Connector.FirstOpen.Status<0);
        device.RuntimeFramebuffer=NULL;
        CHECK(OpenContext(&device,8,&out)==STATUS_NOT_SUPPORTED);
        CHECK(device.Connector.FirstOpen.Step==fault+3 && device.Connector.FirstOpen.Generation==7);
    }
    for(fault=1;fault<=3;++fault) {
        reset(BC250_SINK_HDMI);device.ConnectorLink=NULL;
        if(fault==1)device.RuntimeFramebuffer=NULL;
        if(fault==2)device.Modeset.InheritedSupport=0;
        if(fault==3)device.InheritedSignalValid=0;
        CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_NOT_SUPPORTED);
        CHECK(!cold_allocations && !cold_live_writes);
        CHECK(device.Connector.FirstOpen.Step==fault);
    }
    reset(BC250_SINK_HDMI);device.ConnectorLink=NULL;
    device.Profile=DeviceRow(0x1002u,0x13FCu);
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_NOT_SUPPORTED);
    CHECK(pool_frees==3u && !cold_live_writes && !device.ConnectorLink && device.Connector.FirstOpen.Step==BC250_OPEN_IDENTITY);
    reset(BC250_SINK_HDMI);device.ConnectorLink=NULL;
    snapshot.Sink.Targets[1]=snapshot.Sink.Targets[0];snapshot.Sink.TargetCount=2;
    snapshot.Sink.Targets[0].PixelClockKhz=400000;
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS);
    CHECK(snapshot.Sink.TargetCount==1 && snapshot.Sink.Targets[0].PixelClockKhz==148500);
    CHECK(device.ConnectorLink && ((CONNECTOR_LINK*)device.ConnectorLink)->Io.AuxPath==&device.Modeset.Aux0);
    CHECK(!cold_live_writes && !apply_count && !audio_starts);
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS && pool_frees==3);
    reset(BC250_SINK_HDMI);device.ConnectorLink=NULL;plan_fail=1;
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_NOT_SUPPORTED);
    CHECK(snapshot.Sink.TargetCount==0 && !cold_live_writes && !link.Owner && !apply_count);
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS && pool_frees==3);
}
/* A start on a running picture. The caller has set the sink: reset(), and what the EDID says. */
static void adopt_running(unsigned kind)
{
    scanout_object=1;last_invalidate=0;
    device.ConnectorLink=NULL;device.RuntimePostValid=0;device.RuntimeDisplayChanged=0;
    device.SourceVisible=FALSE;device.ModeActive=FALSE;
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS);
    CHECK(link.Current.Valid && link.Current.Inherited && scanned_surface==1);
    if(kind==BC250_SINK_HDMI) {
        inherited_hdmi.Device=&device;inherited_hdmi.Link.Dirty=1;
        device.HdmiLinkContext=&inherited_hdmi;
    }
    boundary_steps=event_count=0;plan_calls=0;clock_reads=0;
}
static void prepare_cold(unsigned kind)
{
    reset(kind);adopt_running(kind);
    snapshot.Sink.Targets[0].PixelClockKhz=148510;
}
static void release_then_fresh_start(void)
{
    unsigned i,old_steps,begin=checks,bad=failures;
    reset(BC250_SINK_HDMI);CHECK(commit()==STATUS_SUCCESS);
    for(i=0;i<3;++i) {
        CHECK(tx_enabled && crtc_enabled && link.Hdmi.Dirty);
        old_steps=boundary_steps;
        CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);
        CHECK(!device.ConnectorLink && boundary_steps==old_steps);
        CHECK(tx_enabled && crtc_enabled); // PnP handoff preserves the picture.
        cold_allocations=0; // fresh allocation sequence, retained hardware state
        inherited_timing=snapshot.Sink.Targets[0];
        device.InheritedSignal.PixelRate=(ULONGLONG)inherited_timing.PixelClockKhz*1000u;
        device.RuntimePostValid=0;device.RuntimeDisplayChanged=0;
        device.SourceVisible=FALSE;device.ModeActive=FALSE;
        snapshot.Generation=++observed_generation;event_count=0;
        CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,snapshot.Generation)==STATUS_SUCCESS);
        CHECK(link.NeedsDisable && !link.Hdmi.Dirty && tx_enabled && crtc_enabled);
        // As in the lab, the selected EDID clock differs from the measured
        // inherited clock; an identical mode would correctly need no modeset.
        snapshot.Sink.Targets[0].PixelClockKhz+=10;
        CHECK(commit()==STATUS_SUCCESS);balanced();
        before("tx-off","otg-off");before("otg-off","hdmi-program");before("hdmi-program","tx-on");
        CHECK(!event_total("hdmi-restore")); // old journal was freed
        CHECK(tx_enabled && crtc_enabled && device.RuntimePostValid && device.SourceVisible);
    }
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);
    printf("Connector fresh start: %u checks, %u failures; release preserves hardware, new owner stops before HDMI\n",checks-begin,failures-bad);
}
static void cold_recovery(void)
{
    unsigned kind,n,total;
    for(kind=BC250_SINK_DP;kind<=BC250_SINK_DVI;++kind) {
        prepare_cold(kind);CHECK(commit()==STATUS_SUCCESS);CHECK(!scanout_object && last_invalidate);total=boundary_steps;
        for(n=1;n<=total;++n) {
            BC250_CONNECTOR_FAILURE_DIAG savedFailure;
            prepare_cold(kind);fail_step=n;
            CHECK(!NT_SUCCESS(commit()) && fault_triggered);balanced();
            CHECK(link.Active && !device.SourceVisible && !device.ModeActive);
            CHECK(scanned_surface==(primary_enters?2u:1u) && !plane_blank);
            CHECK(!otg_blank);
            if(event_total("restore-surface"))CHECK(last_restored.Physical==(ULONGLONG)device.RuntimeFramebufferPhysical.QuadPart);
            CHECK(scanout_object && !last_invalidate);
            CHECK(!device.RuntimeDisplayChanged && !device.RuntimePostValid);
            CHECK(Bc250TargetTimingEqual(&link.Current.Timing,&inherited_timing));
            CHECK(device.Connector.FirstAttempt.Recorded && device.Connector.FirstAttempt.PixelKhz==148510);
            CHECK(device.Connector.FirstFailure.Recorded && device.Connector.FirstFailure.Status<0);
            savedFailure=device.Connector.FirstFailure;
            CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);
            CHECK(!memcmp(&savedFailure,&device.Connector.FirstFailure,sizeof(savedFailure)));
        }
    }
}
static void cold_retry_and_cancel(void)
{
    unsigned n,total,mode;
    reset(BC250_SINK_HDMI);device.ConnectorLink=NULL;inherited_timing_fail=1;
    CHECK(!NT_SUCCESS(ConnectorLinkPrepare(&device,&snapshot.Sink,7)));
    CHECK(device.ConnectorLink==NULL && pool_frees==3 && !cold_live_writes);
    inherited_timing_fail=0;cold_allocations=0;
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS);
    CHECK(link.Current.Valid && link.Current.Inherited && !cold_live_writes);
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);
    prepare_cold(BC250_SINK_DP);CHECK(commit()==STATUS_SUCCESS);total=boundary_steps;
    for(mode=0;mode<2;++mode)for(n=3;n<=total;++n) {
        prepare_cold(BC250_SINK_DP);
        if(mode)power_step=n;else cancel_step=n;
        CHECK(!NT_SUCCESS(commit()) && fault_triggered);balanced();
        CHECK(!link.Active && !device.SourceVisible && !device.RuntimePostValid);
        CHECK(!scanout_object && last_invalidate);
        CHECK(!event_total("restore-surface"));
        CHECK(device.Connector.FirstFailure.Recorded);
    }
}
static void callback_error_retention(void)
{
    ULONG value;
    reset(BC250_SINK_HDMI);Begin(&link,7,FALSE);
    LinkStep(&link,BC250_LINK_SURFACE_CAPTURE,FALSE);observed_generation=8;
    CHECK(LinkRead(&link,4,&value)==STATUS_DEVICE_NOT_READY);
    observed_generation=7;
    CHECK(LinkRead(&link,0,&value)==STATUS_SUCCESS);
    CHECK(link.IoStatus==STATUS_DEVICE_NOT_READY && link.IoOffset==4);
    LinkStep(&link,BC250_LINK_SURFACE_APPLY,FALSE);
    CHECK(link.IoStatus==STATUS_SUCCESS && link.IoOffset==0);
    observed_generation=8;
    CHECK(LinkWrite(&link,8,0)==STATUS_DEVICE_NOT_READY);
    observed_generation=7;
    CHECK(LinkRead(&link,0,&value)==STATUS_SUCCESS);
    CHECK(link.IoStatus==STATUS_DEVICE_NOT_READY && link.IoOffset==8);
    End(&link);
}
static void inherited_journal_controls(void)
{
    BC250_HDMI_RESTORE_DETAIL detail;
    reset(BC250_SINK_HDMI);device.HdmiLinkContext=&inherited_hdmi;
    inherited_hdmi.Device=&device;inherited_hdmi.Link.Dirty=1;
    test_irql=2;CHECK(!HdmiLinkStop(&device) && !inherited_restores && !primary_enters);
    CHECK(!HdmiLinkStopOwned(&device) && !inherited_restores);test_irql=0;
    acquire_fail=1;CHECK(!HdmiLinkStop(&device) && !inherited_restores);acquire_fail=0;
    hdmi_stop_fail=1;
    CHECK(!HdmiLinkStop(&device) && inherited_restores==1 && !inherited_frees);
    CHECK(device.HdmiLinkContext==&inherited_hdmi && !inherited_hdmi.Owner);
    CHECK(primary_enters==1 && primary_exits==1 && !primary_locks);
    HdmiLinkGetRestoreFailure(&device,&detail);
    CHECK(detail.Valid && detail.Register==0x123 && detail.Wanted==0x55 && detail.Readback==0x44);
    hdmi_stop_fail=0;
    CHECK(HdmiLinkStop(&device) && inherited_restores==2 && inherited_frees==1);
    CHECK(!device.HdmiLinkContext && !primary_locks && !inherited_hdmi.Owner);
    HdmiLinkGetRestoreFailure(&device,&detail);CHECK(!detail.Valid && !detail.ReadbackValid);
    device.HdmiLinkContext=&inherited_hdmi;
    {
        BC250_WRITER_CLAIM hdmiClaim;
        CHECK(WddmPrimaryExclusiveBeginClaim(&device,BC250_SCANOUT_SOURCE_UNBOUND,BC250_WRITER_HDMI_STOP,&hdmiClaim,NULL));
        CHECK(HdmiLinkStopOwned(&device) && !nested_primary && inherited_frees==2);
        CHECK(primary_locks==1);WddmPrimaryExclusiveEndClaim(&device,&hdmiClaim,FALSE);
    }
    prepare_cold(BC250_SINK_HDMI);hdmi_fail_once=1;
    CHECK(commit()==STATUS_DEVICE_DATA_ERROR);
    CHECK(!nested_primary && inherited_restores==2 && inherited_frees==1);
    CHECK(link.Active && scanned_surface==2 && !otg_blank && !plane_blank);
    CHECK(!device.SourceVisible && !device.ModeActive && !device.HdmiLinkContext);
    CHECK(device.Connector.FirstFailure.Step==BC250_LINK_HDMI_HANDOFF);
    CHECK(device.Connector.FirstFailure.HdmiRestore.Valid &&
        device.Connector.FirstFailure.HdmiRestore.Wanted==0x55 &&
        device.Connector.FirstFailure.HdmiRestore.Readback==0x44);
    CHECK(commit()==STATUS_SUCCESS && !nested_primary);
    CHECK(ConnectorLinkCommit(&device,&snapshot,NULL,0,0,D3DKMDT_VPPS_IDENTITY)==STATUS_SUCCESS);
    CHECK(!link.Active && !device.ModeActive && !device.SourceVisible);
    CHECK(commit()==STATUS_SUCCESS && !nested_primary);
    prepare_cold(BC250_SINK_HDMI);hdmi_fail_once=1;
    CHECK(ConnectorLinkCommit(&device,&snapshot,NULL,0,0,D3DKMDT_VPPS_IDENTITY)==STATUS_DEVICE_DATA_ERROR);
    CHECK(link.Active && scanned_surface==2 && !otg_blank && !plane_blank);
    CHECK(!device.SourceVisible && !device.ModeActive && !nested_primary);
    CHECK(inherited_restores==2 && inherited_frees==1);
    CHECK(device.Connector.FirstFailure.Step==BC250_LINK_HDMI_HANDOFF &&
        device.Connector.FirstFailure.HdmiRestore.Valid &&
        device.Connector.FirstFailure.HdmiRestore.ReadbackValid);
    CHECK(ConnectorLinkCommit(&device,&snapshot,NULL,0,0,D3DKMDT_VPPS_IDENTITY)==STATUS_SUCCESS);
    CHECK(!link.Active && !device.ModeActive && !device.SourceVisible);
    CHECK(commit()==STATUS_SUCCESS && !nested_primary);
}
static int logged(const char* needle)
{
    unsigned i;for(i=0;i<64;++i)if(strstr(log_ring[i],needle))return 1;return 0;
}
static void diagnostic_wrap_replay(void)
{
    BC250_CONNECTOR_FAILURE_DIAG first;
    BC250_CONNECTOR_RECOVERY_DIAG recovery;
    unsigned i,before;
    prepare_cold(BC250_SINK_HDMI);
    audio_debt=1;CHECK(commit()==STATUS_DEVICE_NOT_READY);audio_debt=0;
    first=device.Connector.FirstFailure;
    CHECK(first.Recorded && first.Step==BC250_LINK_AUDIO);
    hdmi_fail_once=1;CHECK(commit()==STATUS_DEVICE_DATA_ERROR);
    recovery=device.Connector.FirstRecovery;
    CHECK(recovery.Recorded && recovery.Attempt==2 && recovery.PreviousValid && recovery.GenerationCurrent);
    CHECK(recovery.Status==STATUS_SUCCESS && recovery.Active);
    CHECK(recovery.Original.Recorded && recovery.Original.Step==BC250_LINK_HDMI_HANDOFF);
    CHECK(recovery.Original.HdmiRestore.Valid && recovery.Original.HdmiRestore.Wanted==0x55);
    CHECK(!recovery.Failure.Recorded && !memcmp(&first,&device.Connector.FirstFailure,sizeof(first)));
    for(i=0;i<128;++i)GuardLog("unrelated ring overwrite %u",i);
    CHECK(!logged("link: failure") && !logged("hdmi-restore"));
    before=diag_locks;ConnectorLinkLogOpen(&device);
    CHECK(diag_locks>before && logged("first-retained") && logged("hdmi-restore"));
    CHECK(logged("recovery retained attempt 2 status 00000000 previous 1 generation-current 1 active 1"));
    CHECK(!memcmp(&first,&device.Connector.FirstFailure,sizeof(first)));
    CHECK(!memcmp(&recovery,&device.Connector.FirstRecovery,sizeof(recovery)));
    audio_debt=1;CHECK(commit()==STATUS_DEVICE_NOT_READY);audio_debt=0;
    CHECK(!memcmp(&recovery,&device.Connector.FirstRecovery,sizeof(recovery)));
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);
    memset(log_ring,0,sizeof(log_ring));ConnectorLinkLogOpen(&device);
    CHECK(logged("first-retained") && logged("hdmi-restore"));
    CHECK(!memcmp(&recovery,&device.Connector.FirstRecovery,sizeof(recovery)));
}
static void detached_recovery_record(void)
{
    prepare_cold(BC250_SINK_HDMI);
    CHECK(ConnectorLinkCommit(&device,&snapshot,NULL,0,0,D3DKMDT_VPPS_IDENTITY)==STATUS_SUCCESS);
    CHECK(!link.Active && !link.Current.Valid && !link.Previous.Valid);
    bad_clocks=1;clock_reads=0;
    CHECK(commit()==STATUS_DEVICE_DATA_ERROR);
    CHECK(device.Connector.FirstRecovery.Recorded && !device.Connector.FirstRecovery.PreviousValid);
    CHECK(device.Connector.FirstRecovery.Status==STATUS_NOT_SUPPORTED);
    CHECK(!device.Connector.FirstRecovery.Active && device.Connector.FirstRecovery.GenerationCurrent);
    CHECK(device.Connector.FirstRecovery.Original.Recorded && !device.Connector.FirstRecovery.Failure.Recorded);
    memset(log_ring,0,sizeof(log_ring));ConnectorLinkLogOpen(&device);
    CHECK(logged("recovery retained attempt 2 status C00000BB previous 0 generation-current 1 active 0"));
    CHECK(!logged("failure recovery-retained"));
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);
}
static void failure_detail_scope(void)
{
    unsigned atom,step;
    const unsigned steps[]={BC250_LINK_STREAM,BC250_LINK_HDMI_MUTE,BC250_LINK_SCALER};
    for(atom=0;atom<2;++atom)for(step=0;step<3;++step) {
        BC250_CONNECTOR_FAILURE_DIAG saved;
        reset(BC250_SINK_HDMI);
        link.Step=steps[step];link.AtomValid=atom;
        link.ScalerResult.LockStatusValid=1;link.ScalerResult.LockStatus=0x1234;
        link.Hdmi.StreamFailure.Valid=1;link.Hdmi.StreamFailure.Operation=3;
        link.Hdmi.StreamFailure.Register=0x4321;link.Hdmi.StreamFailure.Wanted=0x55;
        link.Hdmi.StreamStage=4;
        SaveFailure(&link,STATUS_IO_DEVICE_ERROR);
        CHECK(link.Failure.Recorded && link.Failure.Status==STATUS_IO_DEVICE_ERROR);
        CHECK(link.Failure.LockStatusValid==(unsigned)(steps[step]==BC250_LINK_SCALER));
        if(steps[step]==BC250_LINK_SCALER)CHECK(link.Failure.LockStatus==0x1234);
        CHECK(link.Failure.HdmiStream.Valid==(unsigned)(!atom && steps[step]!=BC250_LINK_SCALER));
        if(link.Failure.HdmiStream.Valid) {
            CHECK(link.Failure.HdmiStage==4 && link.Failure.HdmiStream.Register==0x4321);
            CHECK(link.Failure.HdmiStream.Wanted==0x55 && link.Failure.HdmiStream.Operation==3);
        }
        saved=link.Failure;link.Hdmi.StreamFailure.Wanted=0x99;
        SaveFailure(&link,STATUS_DEVICE_NOT_READY);
        CHECK(!memcmp(&saved,&link.Failure,sizeof(saved)));
    }
}
static void atom_write_decisions(void)
{
    BC250_CONNECTOR_ATOM_WRITE_DIAG first;
    unsigned writes;
    reset(BC250_SINK_HDMI);Begin(&link,snapshot.Generation,FALSE);
    LinkStep(&link,BC250_LINK_PIXEL_CLOCK,TRUE);
    policy_mode=1;policy_before=0xaabbcc00;
    CHECK(AtomWrite(&link,0,0x77)==0 && policy_written==0xaabbcc77);
    CHECK(cold_live_writes==1 && link.AtomWriteDiag.Valid && link.AtomWriteDiag.Allowed);
    CHECK(link.AtomWriteDiag.Before==policy_before && link.AtomWriteDiag.Requested==0x77);
    CHECK(link.AtomWriteDiag.Effective==0xaabbcc77 && link.AtomWriteDiag.Reason==1);
    first=link.AtomWriteDiag;
    CHECK(AtomWrite(&link,0,0x88)==0 && policy_written==0xaabbcc88);
    CHECK(!memcmp(&first,&link.AtomWriteDiag,sizeof(first)));
    writes=cold_live_writes;policy_mode=2;
    CHECK(AtomWrite(&link,0,0x99)!=0 && cold_live_writes==writes);
    CHECK(!link.AtomWriteDiag.Allowed && link.AtomWriteDiag.Requested==0x99);
    CHECK(link.AtomWriteDiag.Effective==0 && link.IoStatus==STATUS_ACCESS_DENIED);
    SaveFailure(&link,STATUS_IO_DEVICE_ERROR);
    CHECK(link.Failure.AtomWrite.Valid && !link.Failure.AtomWrite.Allowed);
    RetainFailure(&device,&link.Failure);
    memset(log_ring,0,sizeof(log_ring));ConnectorLinkLogOpen(&device);
    CHECK(logged("atom-write") && logged("request 00000099"));
    LinkStep(&link,BC250_LINK_PIXEL_CLOCK,TRUE);
    CHECK(!link.AtomWriteDiag.Valid && link.IoStatus==STATUS_SUCCESS);
    policy_read_refused=1;
    CHECK(AtomWrite(&link,0,0x11)!=0 && cold_live_writes==writes);
    CHECK(!link.AtomWriteDiag.Valid && link.IoStatus==STATUS_ACCESS_DENIED);
    policy_read_refused=0;policy_address_refused=1;
    LinkStep(&link,BC250_LINK_PIXEL_CLOCK,TRUE);
    CHECK(AtomWrite(&link,0,0x11)!=0 && cold_live_writes==writes);
    CHECK(!link.AtomWriteDiag.Valid && link.IoStatus==STATUS_ACCESS_DENIED);
    policy_address_refused=0;End(&link);LinkStep(&link,BC250_LINK_PIXEL_CLOCK,TRUE);
    CHECK(AtomWrite(&link,0,0x11)!=0 && cold_live_writes==writes);
    CHECK(link.IoStatus==STATUS_DEVICE_NOT_READY);
}
static void distinct_recovery_target(void)
{
    unsigned failures_to_inject;
    for(failures_to_inject=1;failures_to_inject<=2;++failures_to_inject) {
        BC250_TARGET_TIMING previous,requested;
        const BC250_CONNECTOR_RECOVERY_DIAG* r=&device.Connector.FirstRecovery;
        reset(BC250_SINK_HDMI);requested=snapshot.Sink.Targets[0];
        previous=requested;previous.PixelClockKhz=174500;previous.HBlank=160;previous.VBlank=39;
        snapshot.Sink.Targets[0]=previous;CHECK(commit()==STATUS_SUCCESS);
        CHECK(link.Current.Timing.PixelClockKhz==174500);
        snapshot.Sink.Targets[0]=requested;trace_recovery=1;clock_failures=failures_to_inject;
        CHECK(commit()==STATUS_IO_DEVICE_ERROR);balanced();
        CHECK(clock_argument_count==2 && clock_arguments[0]==148500 && clock_arguments[1]==174500);
        CHECK(r->Recorded && r->ReplayAttempted && r->PreviousValid);
        CHECK(r->Original.Target.PixelKhz==148500 && r->Original.Target.HTotal==2200);
        CHECK(r->PreviousTarget.PixelKhz==174500 && r->PreviousTarget.HTotal==2080 && r->PreviousTarget.VTotal==1119);
        CHECK(Bc250TargetTimingEqual(&link.Current.Timing,&previous));
        CHECK(!aux_open && !audio_debt);
        if(failures_to_inject==1) {
            CHECK(r->Status==STATUS_SUCCESS && r->Active && !r->Failure.Recorded);
            CHECK(timing_argument_count==1 && Bc250TargetTimingEqual(&timing_argument,&previous));
            CHECK(link.Active && device.RuntimePostValid && device.SourceVisible && device.ModeActive);
            CHECK(!plane_blank && !output_black && tx_enabled && crtc_enabled);
            CHECK(link.Signal.PixelRate==174500000 && link.Signal.TotalSize.cx==2080 && link.Signal.TotalSize.cy==1119);
            CHECK(original_surface_restores==1 && audio_starts==2 && link.Hdmi.Dirty);
        } else {
            CHECK(r->Status==STATUS_IO_DEVICE_ERROR && !r->Active && r->Failure.Recorded);
            CHECK(r->Failure.Target.PixelKhz==174500 && r->Failure.Target.HTotal==2080);
            CHECK(!timing_argument_count && !link.Active && !device.RuntimePostValid && !device.SourceVisible);
            CHECK(plane_blank && !link.Hdmi.Dirty && audio_starts==1);
        }
        memset(log_ring,0,sizeof(log_ring));ConnectorLinkLogOpen(&device);
        CHECK(logged("recovery-original") && logged("recovery-previous") && logged("replay-attempted 1"));
        trace_recovery=0;
    }
}
static void psp_session_controls(void)
{
    unsigned arm,writes,stops;
    for(arm=0;arm<5;++arm) {
        reset(BC250_SINK_HDMI);CHECK(commit()==STATUS_SUCCESS);
        writes=cold_live_writes;stops=audio_stops;
        snapshot.Sink.Targets[0].PixelClockKhz=148510;
        if(arm==0)psp_wait_fail=1;
        if(arm==1)psp_cancel_on_wait=1;
        if(arm==2)device.Psp=NULL;
        if(arm==3)device.MmioPspEnabled=FALSE;
        if(arm==4)device.GpuStopUnconfirmed=TRUE;
        CHECK(!NT_SUCCESS(commit()));balanced();
        CHECK(cold_live_writes==writes && audio_stops==stops && link.Active && device.RuntimePostValid);
        CHECK(psp_last_timeout<0 && psp_last_timeout>=-(LONGLONG)LINK_DEADLINE_US*10);
        CHECK(psp_releases==psp_waits-(arm==0?1u:0u));
    }
    reset(BC250_SINK_HDMI);Begin(&link,7,FALSE);policy_address_refused=1;
    LinkStep(&link,BC250_LINK_PIXEL_CLOCK,TRUE);
    CHECK(!AtomAllowed(&link,0x5e02,0));
    CHECK(link.IoOffset==0x5e02*4u && link.IoAccess==1 && link.IoStatus==STATUS_ACCESS_DENIED);
    link.Atom.ClockScope=1;LinkStep(&link,BC250_LINK_PIXEL_CLOCK,TRUE);
    CHECK(!AtomAllowed(&link,0x5e02,1)); // scope cannot substitute for the session
    CHECK(ClockSessionEnter(&link)==STATUS_SUCCESS);
    LinkStep(&link,BC250_LINK_PIXEL_CLOCK,TRUE);
    CHECK(AtomAllowed(&link,0x5e02,1));
    ++observed_generation;
    CHECK(!AtomAllowed(&link,0x5e02,1) && link.IoAccess==2);
    ClockSessionLeave(&link);End(&link);balanced();
}
static void programmed_clock_bound(void)
{
    LINK_MODE mode;BC250_TARGET_TIMING timing;LINK_PLAN_REFUSAL refusal;
    reset(BC250_SINK_HDMI);snapshot.Sink.MaxPixelClockKhz=600000;
    Begin(&link,snapshot.Generation,FALSE);
    timing=snapshot.Sink.Targets[0];timing.PixelClockKhz=304250;
    CHECK(Plan(&link,&snapshot.Sink,&timing,BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED);
    CHECK(!mode.Valid && !plan_calls && !clock_reads);
    // BD-177: the bound of this driver, not of the sink, and the line says which of the two refused.
    CHECK(refusal.Check==LINK_PLAN_CLOCK_CEILING && refusal.Optc==0);
    timing.PixelClockKhz=300001;
    CHECK(Plan(&link,&snapshot.Sink,&timing,BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED);
    CHECK(!mode.Valid && !plan_calls && !clock_reads);
    CHECK(refusal.Check==LINK_PLAN_CLOCK_CEILING);
    timing.PixelClockKhz=300000;
    CHECK(Plan(&link,&snapshot.Sink,&timing,BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_SUCCESS && mode.Valid);
    CHECK(refusal.Check==LINK_PLAN_OK);
    // A plan with no refusal record at all is still admitted the same way.
    CHECK(Plan(&link,&snapshot.Sink,&timing,BC250_SOURCE_PLAN_32,&mode,NULL)==STATUS_SUCCESS && mode.Valid);
    End(&link);balanced();
}
// BD-177: every check of the plan that answers STATUS_NOT_SUPPORTED names itself, the OPTC term is carried
// through, and the one log line stays inside the ring's text budget. The lab monitor's refused preferred mode
// is the last case: 1920x1080 at 228800 kHz, 20 lines of vertical blanking, prefetch 20.
static void plan_refusal_named(void)
{
    LINK_MODE mode;BC250_TARGET_TIMING timing;LINK_PLAN_REFUSAL refusal;unsigned i;
    static const struct { unsigned long clock; unsigned long width, height; unsigned check; } cases[]={
        {24999,1920,1080,LINK_PLAN_TIMING},     // the descriptor check has the same floor and comes first
        {250000,1920,1080,LINK_PLAN_CLOCK_SINK},
        {150000,8193,1080,LINK_PLAN_TIMING},    // descriptor active limit is 8192
        {150000,7681,1080,LINK_PLAN_EXTENT},    // exceeds DCN 2.01 MaxTargetWidth (7680)
        {150000,1920,4321,LINK_PLAN_EXTENT}     // exceeds DCN 2.01 MaxTargetHeight (4320)
    };
    reset(BC250_SINK_HDMI);snapshot.Sink.MaxPixelClockKhz=240000;
    Begin(&link,snapshot.Generation,FALSE);
    for(i=0;i<RTL_NUMBER_OF(cases);++i) {
        timing=snapshot.Sink.Targets[0];
        timing.PixelClockKhz=cases[i].clock;timing.HActive=cases[i].width;timing.VActive=cases[i].height;
        CHECK(Plan(&link,&snapshot.Sink,&timing,BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED);
        CHECK(refusal.Check==cases[i].check && !mode.Valid && !plan_calls);
    }
    // NULL DcnCaps falls back to conservative 4096x2160 target extent limits.
    device.DcnCaps=NULL;
    timing=snapshot.Sink.Targets[0];timing.PixelClockKhz=150000;timing.HActive=4097;timing.VActive=1080;
    CHECK(Plan(&link,&snapshot.Sink,&timing,BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED);
    CHECK(refusal.Check==LINK_PLAN_EXTENT && !mode.Valid && !plan_calls);
    timing.HActive=1920;timing.VActive=2161;
    CHECK(Plan(&link,&snapshot.Sink,&timing,BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED);
    CHECK(refusal.Check==LINK_PLAN_EXTENT && !mode.Valid && !plan_calls);
    device.DcnCaps=Bc250DcnCapsForPciId(device.PciId);
    // A descriptor the EDID gate itself refuses, before any clock term.
    timing=snapshot.Sink.Targets[0];timing.VSyncWidth=0;
    CHECK(Plan(&link,&snapshot.Sink,&timing,BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED);
    CHECK(refusal.Check==LINK_PLAN_TIMING && refusal.VBlank==snapshot.Sink.Targets[0].VBlank);
    // The two display-plan refusals are told apart.
    snapshot.Sink.MaxPixelClockKhz=300000;timing=snapshot.Sink.Targets[0];
    plan_fail=1;
    CHECK(Plan(&link,&snapshot.Sink,&timing,BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED);
    CHECK(refusal.Check==LINK_PLAN_DML_CALL && refusal.VStartup==0);
    plan_fail=0;plan_invalid=1;
    CHECK(Plan(&link,&snapshot.Sink,&timing,BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED);
    CHECK(refusal.Check==LINK_PLAN_DML_INVALID && refusal.VStartup==0);
    plan_invalid=0;
    // The OPTC gate: the term and the two numbers it compared travel to the line.
    optc_reason=BC250_OPTC_REASON_VSTARTUP_BLANK;
    timing.VBlank=20;
    CHECK(Plan(&link,&snapshot.Sink,&timing,BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED);
    CHECK(refusal.Check==LINK_PLAN_OPTC && refusal.Optc==BC250_OPTC_REASON_VSTARTUP_BLANK);
    CHECK(refusal.VStartup==20 && refusal.VBlank==20);
    memset(log_ring,0,sizeof(log_ring));
    timing.PixelClockKhz=228800;timing.HActive=1920;timing.VActive=1080;
    LogPlanRefusal(LINK_SITE_TARGET,&timing,STATUS_NOT_SUPPORTED,&refusal);
    CHECK(logged("connector-link: target 1920x1080 228800 kHz refused C00000BB "
                 "check optc-vstartup-blank vstartup 20 vblank 20"));
    // The three sites are told apart, and a check outside the OPTC gate names itself.
    memset(log_ring,0,sizeof(log_ring));
    refusal.Check=LINK_PLAN_DML_INVALID;refusal.Optc=0;
    LogPlanRefusal(LINK_SITE_COMMIT,&timing,STATUS_NOT_SUPPORTED,&refusal);
    CHECK(logged("connector-link: commit 1920x1080 228800 kHz refused C00000BB check dml-invalid"));
    // The widest line this form can produce still fits BC250_LOG_TEXT, so the ring never truncates a refusal.
    memset(log_ring,0,sizeof(log_ring));
    refusal.Check=LINK_PLAN_OPTC;refusal.Optc=BC250_OPTC_REASON_VUPDATE_OFFSET_FIELD;
    refusal.VStartup=4095;refusal.VBlank=4095;
    timing.PixelClockKhz=300000;timing.HActive=4096;timing.VActive=2160;
    LogPlanRefusal(LINK_SITE_INHERITED,&timing,STATUS_NOT_SUPPORTED,&refusal);
    CHECK(logged("connector-link: inherited 4096x2160 300000 kHz refused C00000BB "
                 "check optc-vupdate-offset-field vstartup 4095 vblank 4095"));
    CHECK(strlen(log_ring[(log_next-1)%64])<BC250_LOG_TEXT);
    optc_reason=BC250_OPTC_REASON_OK;
    End(&link);balanced();
    // Ultrawide 5120x2160 @ 60 Hz (742.5 MHz, HBR3 x4) admits under DCN 2.01 7680x4320 extent and 64 MiB handoff,
    // and refuses with LINK_PLAN_PITCH when RuntimeFramebufferLength is smaller than 5120*2160*4.
    {
        BC250_TARGET_TIMING uw={742500ul,5120ul,380ul,164ul,88ul,2160ul,90ul,8ul,10ul,0x1Eu};
        reset(BC250_SINK_DP);
        snapshot.Sink.MaxPixelClockKhz=BC250_DP_MAX_PIXEL_KHZ;
        snapshot.Sink.Dpcd[DP_DPCD_REV]=0x14u;
        snapshot.Sink.Dpcd[DP_MAX_LINK_RATE]=DP_LINK_BW_8_1;
        snapshot.Sink.Dpcd[DP_MAX_LANE_COUNT]=0xC4u;
        Begin(&link,snapshot.Generation,FALSE);
        device.RuntimeFramebufferLength=4096ull*2160ull*4ull;
        CHECK(Plan(&link,&snapshot.Sink,&uw,BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_GRAPHICS_INVALID_STRIDE);
        CHECK(refusal.Check==LINK_PLAN_PITCH && !mode.Valid);
        device.RuntimeFramebufferLength=64ull<<20;
        CHECK(Plan(&link,&snapshot.Sink,&uw,BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_SUCCESS);
        CHECK(refusal.Check==LINK_PLAN_OK && mode.Valid && mode.Pitch==5120ul*4ul);
        End(&link);balanced();
    }
}
// BD-169 review: a cold prepare that fails releases its own context, and that
// release is the only one that meets a failed AUX restore: the caller's release
// answers SUCCESS for the freed context, while dpaux.c keeps the session open on
// purpose. The decision a refused start makes must therefore read all three
// results, or it preserves a display over hardware it did not restore.
static void prepare_cleanup_preserved(void)
{
    NTSTATUS prepare,release;unsigned dirty;
    // The control: a cold prepare that restores AUX, released by its caller.
    reset(BC250_SINK_DP);device.ConnectorLink=NULL;
    prepare=ConnectorLinkPrepare(&device,&snapshot.Sink,7);
    CHECK(NT_SUCCESS(prepare) && NT_SUCCESS(device.ConnectorLinkCleanup));
    release=ConnectorLinkRelease(&device);
    CHECK(NT_SUCCESS(release) && !aux_open && !device.ConnectorLink);
    CHECK(ConnectorRefusalPreserved(&device,STATUS_SUCCESS,release));
    // The other two terms still count when the cleanup is clean.
    CHECK(!ConnectorRefusalPreserved(&device,STATUS_DEVICE_NOT_READY,release));
    CHECK(!ConnectorRefusalPreserved(&device,STATUS_SUCCESS,STATUS_DEVICE_NOT_READY));
    balanced();
    // A restore that keeps failing: the prepare fails, its own release cannot
    // close the session either, and the start refuses to call that preserved.
    reset(BC250_SINK_DP);device.ConnectorLink=NULL;persistent_aux_fail=1;
    prepare=ConnectorLinkPrepare(&device,&snapshot.Sink,7);
    dirty=aux_open;
    CHECK(!NT_SUCCESS(prepare) && dirty && !device.ConnectorLink);
    CHECK(device.ConnectorLinkCleanup==STATUS_IO_DEVICE_ERROR);
    release=ConnectorLinkRelease(&device);
    CHECK(NT_SUCCESS(release));     // nothing is left to release: NULL answers success
    CHECK(!ConnectorRefusalPreserved(&device,STATUS_SUCCESS,release));
    balanced();
    // The next attempt owns the result again: no stale obligation of a previous
    // one, and none missing because this one released nothing.
    reset(BC250_SINK_DP);device.ConnectorLink=NULL;
    prepare=ConnectorLinkPrepare(&device,&snapshot.Sink,7);
    release=ConnectorLinkRelease(&device);
    CHECK(NT_SUCCESS(prepare) && ConnectorRefusalPreserved(&device,STATUS_SUCCESS,release));
    balanced();
}
/* BD-195: with KeepLog set, each step of one operation reaches the disk once, before it runs, also while DP
 * training alternates TRAIN and PHY; without KeepLog, never. A detach keeps its own steps again. */
static void keep_breadcrumbs(void)
{
    unsigned on;
    reset(BC250_SINK_DP);keep_active=0;keeps=0;CHECK(commit()==0 && !keeps);
    reset(BC250_SINK_DP);keep_active=1;keeps=0;CHECK(commit()==0);on=keeps;
    CHECK(on>=4 && on<32);
    reset(BC250_SINK_HDMI);link.Active=1;keeps=0;CHECK(ConnectorLinkDisable(&device,7)==STATUS_SUCCESS);balanced();
    CHECK(keeps>=2 && keeps<32);
    keep_active=0;
}
/* BD-090: DxgkDdiStopDeviceAndReleasePostDisplayOwnership on a link that is off (ConnectorLinkHandoff; dispmprt.md,
 * required steps 2, 5 and 6). The stop restores only a link that scans a surface: after an OS detach (an empty-topology
 * commit) or a physical one, the release enables a target first. The mode that the OS detach took down comes first,
 * while the same sink generation offers it; else the first offered timing of at least 800x600. */
static NTSTATUS commit_second(void)
{ const BC250_TARGET_TIMING* t=&snapshot.Sink.Targets[1];return ConnectorLinkCommit(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY); }
static void two_targets(unsigned kind)
{ reset(kind);snapshot.Sink.TargetCount=2;snapshot.Sink.Targets[1]=snapshot.Sink.Targets[0];snapshot.Sink.Targets[1].PixelClockKhz=148510; }
static NTSTATUS os_detach(void) { return ConnectorLinkCommit(&device,&snapshot,NULL,0,0,D3DKMDT_VPPS_IDENTITY); }
static void release_handoff(void)
{
    BC250_LINK_HANDOFF h;unsigned kind,steps,begin=checks,bad=failures;
    BC250_TARGET_TIMING small={25175,640,160,16,96,480,45,10,2,0x18};
    for(kind=BC250_SINK_DP;kind<=BC250_SINK_DVI;++kind) {
        /* The OS detach, then the release: the detached mode again, on the reserved buffer, black and visible. */
        two_targets(kind);CHECK(commit_second()==STATUS_SUCCESS);CHECK(os_detach()==STATUS_SUCCESS);balanced();
        CHECK(!link.Active && device.RuntimeDisplayChanged && !device.RuntimePostValid && !device.SourceVisible);
        framebuffer[0]=0xcd;framebuffer[sizeof(framebuffer)-1]=0xcd;
        CHECK(ConnectorLinkHandoff(&device,&h)==STATUS_SUCCESS);balanced();
        CHECK(h.Action==BC250_LINK_HANDOFF_ENABLED && h.Status==STATUS_SUCCESS && h.Detached==1);
        CHECK(h.Width==1920 && h.Height==1080 && h.PixelKhz==148510);
        CHECK(link.Active && link.Current.Valid && link.Current.Timing.PixelClockKhz==148510 && link.Completed==3);
        CHECK(device.RuntimePostValid && device.RuntimeDisplayChanged && device.SourceVisible && !otg_blank && !plane_blank);
        CHECK(device.RuntimePost.Width==1920 && device.RuntimePost.Height==1080 && device.RuntimePost.Pitch==7680);
        CHECK(device.RuntimePost.PhysicAddress.QuadPart==device.RuntimeFramebufferPhysical.QuadPart);
        CHECK(!framebuffer[0] && !framebuffer[sizeof(framebuffer)-1] && !snapshot_refs);
        /* A link that is on: the stop restores what it scans, and nothing is programmed. */
        steps=boundary_steps;CHECK(ConnectorLinkHandoff(&device,&h)==STATUS_SUCCESS);balanced();
        CHECK(h.Action==BC250_LINK_HANDOFF_ACTIVE && !h.Width && boundary_steps==steps && link.Completed==3 && !snapshot_refs);
        /* A physical detach forgets the mode: a sink offered again before the OS commits gets its first target. */
        two_targets(kind);CHECK(commit_second()==STATUS_SUCCESS);CHECK(ConnectorLinkDisable(&device,7)==STATUS_SUCCESS);
        CHECK(ConnectorLinkHandoff(&device,&h)==STATUS_SUCCESS);balanced();
        CHECK(h.Action==BC250_LINK_HANDOFF_ENABLED && !h.Detached && h.PixelKhz==148500 && link.Active && device.RuntimePostValid);
        /* An OS detach in an older sink generation: its mode is not offered to the new one. */
        two_targets(kind);CHECK(commit_second()==STATUS_SUCCESS);CHECK(os_detach()==STATUS_SUCCESS);
        snapshot.Generation=8;observed_generation=8;
        CHECK(ConnectorLinkHandoff(&device,&h)==STATUS_SUCCESS);balanced();
        CHECK(h.Action==BC250_LINK_HANDOFF_ENABLED && !h.Detached && h.PixelKhz==148500 && link.Active);
        /* The enable fails: the link stays off, and the release fails as before, with this reason. */
        two_targets(kind);CHECK(commit_second()==STATUS_SUCCESS);CHECK(os_detach()==STATUS_SUCCESS);
        fail_step=boundary_steps+1;fault_triggered=0;
        CHECK(!NT_SUCCESS(ConnectorLinkHandoff(&device,&h)));balanced();CHECK(fault_triggered);
        CHECK(h.Action==BC250_LINK_HANDOFF_FAILED && !NT_SUCCESS(h.Status) && h.Detached==1 && h.PixelKhz==148510);
        CHECK(!link.Active && !device.RuntimePostValid && !snapshot_refs);
    }
    /* Required step 2: no display connected. */
    reset(BC250_SINK_DP);snapshot.Sink.Kind=BC250_SINK_NONE;
    CHECK(ConnectorLinkHandoff(&device,&h)==STATUS_NOT_SUPPORTED);balanced();
    CHECK(h.Action==BC250_LINK_HANDOFF_NO_SINK && !boundary_steps && !primary_enters && !snapshot_refs);
    reset(BC250_SINK_DP);snapshot_given=NULL;
    CHECK(ConnectorLinkHandoff(&device,&h)==STATUS_NOT_SUPPORTED && h.Action==BC250_LINK_HANDOFF_NO_SINK);balanced();
    /* Required step 5: no offered timing of at least 800x600, so nothing to enable. */
    reset(BC250_SINK_DP);snapshot.Sink.Targets[0]=small;
    CHECK(ConnectorLinkHandoff(&device,&h)==STATUS_NOT_SUPPORTED);balanced();
    CHECK(h.Action==BC250_LINK_HANDOFF_NO_TARGET && !boundary_steps && !primary_enters && !snapshot_refs);
    /* Suspended, or no link owner: nothing is programmed. */
    reset(BC250_SINK_DP);link.Suspended=1;
    CHECK(ConnectorLinkHandoff(&device,&h)==STATUS_DEVICE_NOT_READY);balanced();
    CHECK(h.Action==BC250_LINK_HANDOFF_SUSPENDED && !boundary_steps && !snapshot_refs);
    reset(BC250_SINK_DP);device.ConnectorLink=NULL;
    CHECK(ConnectorLinkHandoff(&device,&h)==STATUS_DEVICE_NOT_READY && h.Action==BC250_LINK_HANDOFF_SUSPENDED && !snapshot_refs);
    /* The static inherited route (BD-155): no connector owner, and the firmware stream stays as it is. */
    reset(BC250_SINK_DP);connector_enabled=0;
    CHECK(ConnectorLinkHandoff(&device,&h)==STATUS_SUCCESS);balanced();
    CHECK(h.Action==BC250_LINK_HANDOFF_STATIC && !boundary_steps && !primary_enters && !snapshot_refs);
    printf("Post-display handoff: %u checks, %u failures; detached mode, first target, refusals\n",checks-begin,failures-bad);
    reset(BC250_SINK_HDMI);
}
/* BD-139: the HP X32 of the field report (2560x1440, 165 Hz by its maker, on DP directly). The 75 Hz entry is that tester's firmware timing
 * (total 2720x1492, 304.25 MHz); 120, 144 and 165 Hz are reduced-blanking reconstructions, not that monitor's EDID. */
static const BC250_TARGET_TIMING hpx32[4]={
    {304250,2560,160,48,32,1440,52,3,5,0x1a},{497750,2560,160,48,32,1440,85,3,5,0x1a},
    {586600,2560,80,8,32,1440,103,3,8,0x1a},{645100,2560,80,8,32,1440,41,3,8,0x1a}};
/* Model caps for that sink (no DPCD dump of it exists): DPCD 1.2, HBR2, four lanes, TPS3, enhanced framing. */
static void hbr2_sink(unsigned kind)
{
    reset(kind);snapshot.Sink.Dpcd[DP_MAX_LINK_RATE]=0x14;snapshot.Sink.Dpcd[DP_MAX_LANE_COUNT]=0xc4;
    snapshot.Sink.MaxPixelClockKhz=kind==BC250_SINK_DP?720000:300000;
    device.RuntimeFramebufferLength=10240ull*1440u;
}
static NTSTATUS commit_timing(const BC250_TARGET_TIMING* t)
{
    snapshot.Sink.Targets[0]=*t;snapshot.Sink.TargetCount=1;
    return ConnectorLinkCommit(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY);
}
static void hbr2_admission(void)
{
    LINK_MODE mode;LINK_PLAN_REFUSAL refusal;BC250_TARGET_TIMING timing;unsigned i,kind;
    static const unsigned rates[4]={10,20,20,20};
    CHECK(BC250_TARGET_MAX_PIXEL_KHZ==BC250_DP_MAX_PIXEL_KHZ);
    hbr2_sink(BC250_SINK_DP);Begin(&link,snapshot.Generation,FALSE);
    for(i=0;i<4;++i) {
        CHECK(Plan(&link,&snapshot.Sink,&hpx32[i],BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_SUCCESS && mode.Valid);
        CHECK(refusal.Check==LINK_PLAN_OK && mode.Lanes==4 && mode.Protocol==BC250_LINK_DP);
        CHECK(Bc250DpFirstRate(snapshot.Sink.Dpcd,hpx32[i].PixelClockKhz)==rates[i]);
    }
    /* An HBR x4 sink (the Lenovo's caps) keeps 360 MHz: 75 Hz fits, 120 Hz and up are the sink's own refusal. */
    snapshot.Sink.Dpcd[DP_MAX_LINK_RATE]=10;snapshot.Sink.MaxPixelClockKhz=360000;
    CHECK(Plan(&link,&snapshot.Sink,&hpx32[0],BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_SUCCESS);
    for(i=1;i<4;++i)
        CHECK(Plan(&link,&snapshot.Sink,&hpx32[i],BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED && refusal.Check==LINK_PLAN_CLOCK_SINK);
    /* The DP ceiling is HBR3 x4 at RGB8, whatever a sink claims. BC250_TARGET_MAX_PIXEL_KHZ is the same number, so the
     * descriptor check gives the refusal. */
    snapshot.Sink.Dpcd[DP_MAX_LINK_RATE]=0x1e;snapshot.Sink.MaxPixelClockKhz=1200000;timing=hpx32[3];
    timing.PixelClockKhz=1080001;
    CHECK(Plan(&link,&snapshot.Sink,&timing,BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED && refusal.Check==LINK_PLAN_TIMING);
    timing.PixelClockKhz=1080000;
    CHECK(Plan(&link,&snapshot.Sink,&timing,BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_SUCCESS && mode.Valid);
    End(&link);balanced();
    /* TMDS keeps the 300 MHz of its route, also when an adapter claims more (the LG behind the passive adapter). */
    for(kind=BC250_SINK_HDMI;kind<=BC250_SINK_DVI;++kind) {
        hbr2_sink(kind);snapshot.Sink.MaxPixelClockKhz=720000;Begin(&link,snapshot.Generation,FALSE);
        for(i=0;i<4;++i)
            CHECK(Plan(&link,&snapshot.Sink,&hpx32[i],BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED && refusal.Check==LINK_PLAN_CLOCK_CEILING);
        End(&link);balanced();
    }
    /* A discovery of all four names each timing above 300 MHz with its rate, and the fastest. */
    hbr2_sink(BC250_SINK_DP);
    for(i=0;i<4;++i)snapshot.Sink.Targets[i]=hpx32[i];
    snapshot.Sink.TargetCount=4;memset(log_ring,0,sizeof(log_ring));
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS && snapshot.Sink.TargetCount==4);
    CHECK(logged("connector-link: target 2560x1440 304250 kHz offered rate 10 lanes 4"));
    CHECK(logged("connector-link: target 2560x1440 497750 kHz offered rate 20 lanes 4"));
    CHECK(logged("connector-link: target 2560x1440 645100 kHz offered rate 20 lanes 4"));
    CHECK(logged("connector-link: offered 4 of 4 targets fastest 2560x1440 645100 kHz rate 20"));
    balanced();
}
static void hbr2_commit(void)
{
    hbr2_sink(BC250_SINK_DP);CHECK(commit()==STATUS_SUCCESS);balanced();
    CHECK(link.Current.Rate==10 && link.Training.EqPattern==2 && !measure_calls && trained_caps_rate==0x14);
    memset(log_ring,0,sizeof(log_ring));measure_hz=645100000;
    CHECK(commit_timing(&hpx32[3])==STATUS_SUCCESS);balanced();
    CHECK(link.Active && link.Current.Rate==20 && link.Current.Lanes==4 && link.Training.EqPattern==3);
    CHECK(measure_calls==1 && device.SourceVisible && !plane_blank);
    CHECK(logged("connector-link: dp trained 645100 kHz first 20 rate 20 lanes 4 tps 3 attempts 1 status 0"));
    CHECK(logged("connector-link: dto check 645100 kHz ref 600000 kHz measured 645100000 Hz"));
    CHECK(logged("connector-link: enabled generation 7 protocol 0 2560x1440 pitch 10240 pixel 645100 kHz lanes 4 rate 20"));
    /* 144 Hz is under the DTO reference, so nothing is measured; 75 Hz trains at HBR with TPS2 as before. */
    measure_calls=0;
    CHECK(commit_timing(&hpx32[2])==STATUS_SUCCESS && !measure_calls && link.Current.Rate==20);balanced();
    CHECK(commit_timing(&hpx32[0])==STATUS_SUCCESS && link.Current.Rate==10 && link.Training.EqPattern==2);balanced();
}
static void hbr2_training_fallback(void)
{
    BC250_TARGET_TIMING previous;unsigned steps;
    hbr2_sink(BC250_SINK_DP);CHECK(commit()==STATUS_SUCCESS);previous=link.Current.Timing;
    memset(log_ring,0,sizeof(log_ring));train_fail=1;
    CHECK(commit_timing(&hpx32[3])==STATUS_IO_DEVICE_ERROR);balanced();
    /* The previous mode is back at HBR, and this attachment stays below HBR2. */
    CHECK(link.Active && device.RuntimePostValid && Bc250TargetTimingEqual(&link.Current.Timing,&previous));
    CHECK(link.Current.Rate==10 && link.RateLimit==10 && !train_fail && !link.PixelLimitKhz);
    CHECK(logged("connector-link: dp train try 1 rate 20 lanes 4 tps 3 phase 1 result 1"));
    CHECK(logged("connector-link: dp trained 645100 kHz first 20 rate 20 lanes 4 tps 3 attempts 1 status 6"));
    CHECK(logged("connector-link: dp rate 20 failed for 645100 kHz; this sink trains at rate 10 or below until replugged"));
    /* Asked again, the HBR2 timings are refused before any hardware step, and the line names the check. */
    memset(log_ring,0,sizeof(log_ring));steps=boundary_steps;
    CHECK(commit_timing(&hpx32[3])==STATUS_NOT_SUPPORTED && boundary_steps==steps);balanced();
    CHECK(logged("connector-link: commit 2560x1440 645100 kHz refused C00000BB check link-rate"));
    CHECK(commit_timing(&hpx32[1])==STATUS_NOT_SUPPORTED && boundary_steps==steps);balanced();
    /* What HBR carries still sets, and trains with the lowered caps. */
    CHECK(commit_timing(&hpx32[0])==STATUS_SUCCESS && link.Current.Rate==10 && trained_caps_rate==10);balanced();
    /* A new discovery is a new attachment: the ceiling goes and the HBR2 timings are offered again. */
    snapshot.Sink.Targets[0]=hpx32[3];snapshot.Sink.Targets[1]=hpx32[0];snapshot.Sink.TargetCount=2;
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS && snapshot.Sink.TargetCount==2);
    CHECK(!link.RateLimit && !link.PixelLimitKhz);balanced();
    /* A failure at HBR leaves no ceiling, as before: the training itself already tried RBR where RBR carries. */
    reset(BC250_SINK_DP);train_fail=1;
    CHECK(commit()==STATUS_IO_DEVICE_ERROR && !link.RateLimit && link.Training.FirstRate==10);balanced();
}
static void dto_check(void)
{
    BC250_TARGET_TIMING previous;unsigned steps;
    hbr2_sink(BC250_SINK_DP);CHECK(commit()==STATUS_SUCCESS);previous=link.Current.Timing;
    /* A DTO that stops at its reference shows 165 Hz as 153 Hz. */
    memset(log_ring,0,sizeof(log_ring));measure_hz=600000000;
    CHECK(commit_timing(&hpx32[3])==STATUS_DEVICE_DATA_ERROR);balanced();
    CHECK(link.Active && Bc250TargetTimingEqual(&link.Current.Timing,&previous) && link.PixelLimitKhz==600000);
    CHECK(measure_calls==1 && !link.RateLimit);
    CHECK(logged("connector-link: dto check 645100 kHz ref 600000 kHz measured 600000000 Hz"));
    CHECK(logged("tries 1 status C000009C"));
    CHECK(logged("connector-link: dp pixel clock above 600000 kHz refused for this sink until replugged"));
    memset(log_ring,0,sizeof(log_ring));steps=boundary_steps;
    CHECK(commit_timing(&hpx32[3])==STATUS_NOT_SUPPORTED && boundary_steps==steps);balanced();
    CHECK(logged("connector-link: commit 2560x1440 645100 kHz refused C00000BB check dto-ref"));
    /* Everything at or under the reference still sets: 144 Hz is 586.6 MHz. */
    CHECK(commit_timing(&hpx32[2])==STATUS_SUCCESS && link.Current.Rate==20);balanced();
    /* No measurement in three tries fails closed too; one within 1% passes after two failed tries. */
    hbr2_sink(BC250_SINK_DP);CHECK(commit()==STATUS_SUCCESS);measure_fail=3;measure_hz=645100000;
    CHECK(commit_timing(&hpx32[3])==STATUS_DEVICE_DATA_ERROR && measure_calls==3 && link.PixelLimitKhz==600000);balanced();
    hbr2_sink(BC250_SINK_DP);CHECK(commit()==STATUS_SUCCESS);measure_fail=2;measure_hz=648000000;
    CHECK(commit_timing(&hpx32[3])==STATUS_SUCCESS && measure_calls==3 && !link.PixelLimitKhz);balanced();
    /* A failed try that ends the transaction's time still counts: the ceiling is set, the old mode recovered. */
    hbr2_sink(BC250_SINK_DP);CHECK(commit()==STATUS_SUCCESS);previous=link.Current.Timing;
    memset(log_ring,0,sizeof(log_ring));measure_expire=1;measure_hz=645100000;
    CHECK(commit_timing(&hpx32[3])==STATUS_DEVICE_DATA_ERROR && measure_calls==1 && link.PixelLimitKhz==600000);
    CHECK(link.Active && Bc250TargetTimingEqual(&link.Current.Timing,&previous));
    CHECK(logged("measured 0 Hz 0 mHz tries 1 status C000009C"));balanced();
}
/* GitHub #45 review: high refresh above the DTO reference on an HBR3 x4 sink. 1080p360, 1440p240 and 1440p165 are
 * measured, each with the clock it asked for (display_timing_test.c runs the real measurement at these rates).
 * 720p600 is above what the measurement checks: the plan refuses it before any hardware step, it is not measured,
 * and it sets no dto-ref ceiling, so the other modes above the reference still set. */
static const BC250_TARGET_TIMING high_refresh[4]={
    {799920,1920,80,8,32,1080,31,3,8,0x1a},     /* 1080p360, total 2000x1111 */
    {966240,2560,80,8,32,1440,85,3,8,0x1a},     /* 1440p240, total 2640x1525 */
    {645100,2560,80,8,32,1440,41,3,8,0x1a},     /* 1440p165, total 2640x1481 (hpx32[3]) */
    {612000,1280,80,48,32,720,30,3,5,0x1a}};    /* 720p600, total 1360x750 */
static void dto_window(void)
{
    BC250_TARGET_TIMING previous;LINK_MODE mode;LINK_PLAN_REFUSAL refusal;unsigned i;
    static const ULONG hz[3]={799920000,966240000,645100000};
    for(i=0;i<3;++i) {
        hbr2_sink(BC250_SINK_DP);snapshot.Sink.Dpcd[DP_MAX_LINK_RATE]=0x1e;snapshot.Sink.MaxPixelClockKhz=1080000;
        CHECK(commit()==STATUS_SUCCESS);measure_hz=hz[i];measure_pixel_khz=0;
        CHECK(commit_timing(&high_refresh[i])==STATUS_SUCCESS && measure_calls==1);
        CHECK(measure_pixel_khz==high_refresh[i].PixelClockKhz && !link.PixelLimitKhz);
        CHECK(link.Current.Rate==(i==2?20u:30u));balanced();
    }
    hbr2_sink(BC250_SINK_DP);snapshot.Sink.Dpcd[DP_MAX_LINK_RATE]=0x1e;snapshot.Sink.MaxPixelClockKhz=1080000;
    device.RuntimeFramebufferLength=10240ull*1440u;
    Begin(&link,snapshot.Generation,FALSE);
    CHECK(Plan(&link,&snapshot.Sink,&high_refresh[3],BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED);
    CHECK(refusal.Check==LINK_PLAN_DTO_WINDOW);
    End(&link);balanced();
    CHECK(commit()==STATUS_SUCCESS);previous=link.Current.Timing;
    memset(log_ring,0,sizeof(log_ring));
    CHECK(commit_timing(&high_refresh[3])==STATUS_NOT_SUPPORTED && !measure_calls && !link.PixelLimitKhz);
    CHECK(link.Active && Bc250TargetTimingEqual(&link.Current.Timing,&previous));
    CHECK(logged("connector-link: commit 1280x720 612000 kHz refused C00000BB check dto-window"));balanced();
    measure_hz=966240000;
    CHECK(commit_timing(&high_refresh[1])==STATUS_SUCCESS && measure_calls==1 && link.Current.Rate==30);balanced();
}
static void inherited_cold(unsigned kind,unsigned rate,const BC250_TARGET_TIMING* listed)
{
    hbr2_sink(kind);device.ConnectorLink=NULL;inherited_rate=rate;inherited_timing=hpx32[0];
    /* The sink's own caps stay valid; only the rate the firmware's link reads back with varies. */
    snapshot.Sink.Dpcd[DP_MAX_LINK_RATE]=(unsigned char)(rate==0x1e?0x1e:0x14);
    device.InheritedSignal.PixelRate=304250000;
    device.InheritedSignal.ActiveSize.cx=2560;device.InheritedSignal.ActiveSize.cy=1440;
    device.InheritedSignal.TotalSize.cx=2720;device.InheritedSignal.TotalSize.cy=1492;
    device.Post.Width=2560;device.Post.Height=1440;device.Post.Pitch=10240;
    if(listed) {snapshot.Sink.Targets[0]=*listed;snapshot.Sink.TargetCount=1;}
    memset(log_ring,0,sizeof(log_ring));
}
/* GitHub #45: a Philips 27E1N8900 (DPCD 1.2, HBR2 x4, 4K at 60 Hz) behind a firmware 4K at 30 Hz on an HBR2 link.
 * 1080p60, 4K30 and 4K60 are the CTA-861 VIC 16, 95 and 97 timings; 533.25 MHz is the report's preferred timing
 * (3840x2160 at 59.997 Hz, total 4000x2222, CVT reduced blanking). */
static const BC250_TARGET_TIMING philips[4]={
    {148500,1920,280,88,44,1080,45,4,5,0x1a},{297000,3840,560,176,88,2160,90,8,10,0x1a},
    {533250,3840,160,48,32,2160,62,3,5,0x1a},{594000,3840,560,176,88,2160,90,8,10,0x1a}};
static void philips_cold(unsigned lanes)
{
    unsigned i;
    reset(BC250_SINK_DP);device.ConnectorLink=NULL;
    snapshot.Sink.Dpcd[DP_MAX_LINK_RATE]=0x14;snapshot.Sink.Dpcd[DP_MAX_LANE_COUNT]=0xc4;
    /* connector.c: the HBR3 x4 ceiling, then Bc250DpMaxPixelClockBpc of the sink's HBR2 x4. */
    snapshot.Sink.MaxPixelClockKhz=720000;
    for(i=0;i<4;++i)snapshot.Sink.Targets[i]=philips[i];
    snapshot.Sink.TargetCount=4;
    inherited_rate=0x14;inherited_lanes=lanes;inherited_timing=philips[1];
    device.InheritedSignal.PixelRate=297000000;
    device.InheritedSignal.ActiveSize.cx=3840;device.InheritedSignal.ActiveSize.cy=2160;
    device.InheritedSignal.TotalSize.cx=4400;device.InheritedSignal.TotalSize.cy=2250;
    device.Post.Width=3840;device.Post.Height=2160;device.Post.Pitch=15360;
    device.RuntimeFramebufferLength=15360ull*2160u;
    memset(log_ring,0,sizeof(log_ring));
}
static void philips_hbr2(void)
{
    unsigned lanes,steps,begin=checks,bad=failures;LINK_MODE mode;LINK_PLAN_REFUSAL refusal;
    for(lanes=2;lanes<=4;lanes+=2) {
        /* The start owns the firmware's HBR2 link (tester.32 refused it) and offers all four, 4K60 included. */
        philips_cold(lanes);
        CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS);balanced();
        CHECK(snapshot.Sink.TargetCount==4 && link.Current.Valid && link.Current.Inherited);
        CHECK(link.Rate==0x14 && link.Current.Rate==0x14 && link.Lanes==lanes && link.Current.Lanes==lanes);
        CHECK(logged("connector-link: target 3840x2160 533250 kHz offered rate 20 lanes 4"));
        CHECK(logged("connector-link: target 3840x2160 594000 kHz offered rate 20 lanes 4"));
        CHECK(logged("connector-link: offered 4 of 4 targets fastest 3840x2160 594000 kHz rate 20"));
        CHECK(logged("connector-link: prepare generation 7 targets 4 status 00000000"));
        CHECK(!logged("check link-settings"));
        /* 1080p60: the firmware's link goes off at its own symbol clock and lanes, then HBR trains as today. */
        CHECK(commit_timing(&philips[0])==STATUS_SUCCESS);balanced();
        CHECK(tx_off_khz==540000 && tx_off_lanes==lanes);
        CHECK(link.Active && link.Current.Rate==10 && link.Current.Lanes==4 && link.Training.EqPattern==2);
        /* 4K60 at 533.25 MHz: HBR x4 carries 360 MHz, so the lowest rate that carries it is HBR2, with TPS3. */
        CHECK(commit_timing(&philips[2])==STATUS_SUCCESS);balanced();
        CHECK(tx_off_khz==270000 && link.Current.Rate==20 && link.Training.FirstRate==20 && link.Training.EqPattern==3);
        CHECK(logged("connector-link: enabled generation 7 protocol 0 3840x2160 pitch 15360 pixel 533250 kHz lanes 4 rate 20"));
        CHECK(!measure_calls);      /* under the 600 MHz DP DTO reference: no refresh measurement */
        /* 4K30 at 297 MHz fits HBR: it trains at HBR, not at the HBR2 the firmware used. */
        CHECK(commit_timing(&philips[1])==STATUS_SUCCESS && tx_off_khz==540000 && link.Current.Rate==10);balanced();
        CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);balanced();
    }
    /* HBR2 does not lock on the first commit after the start: the firmware's 4K30 comes back at HBR, never black, and
     * the HBR2 timings are refused before any hardware step from then on. What HBR carries still sets. */
    philips_cold(2);
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS);balanced();
    memset(log_ring,0,sizeof(log_ring));train_fail=1;
    CHECK(commit_timing(&philips[2])==STATUS_IO_DEVICE_ERROR);balanced();
    CHECK(link.Active);CHECK(Bc250TargetTimingEqual(&link.Current.Timing,&philips[1]));
    /* The firmware's own surface is scanned again (connector_link.c Apply: no runtime POST for an inherited restore). */
    CHECK(link.Current.Inherited && !device.RuntimePostValid);
    CHECK(link.Current.Rate==10 && link.RateLimit==10 && !train_fail);
    CHECK(logged("connector-link: dp rate 20 failed for 533250 kHz; this sink trains at rate 10 or below until replugged"));
    memset(log_ring,0,sizeof(log_ring));steps=boundary_steps;
    CHECK(commit_timing(&philips[2])==STATUS_NOT_SUPPORTED && boundary_steps==steps);balanced();
    CHECK(logged("connector-link: commit 3840x2160 533250 kHz refused C00000BB check link-rate"));
    CHECK(commit_timing(&philips[3])==STATUS_NOT_SUPPORTED && boundary_steps==steps);balanced();
    CHECK(commit_timing(&philips[0])==STATUS_SUCCESS && link.Current.Rate==10 && trained_caps_rate==10);balanced();
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);balanced();
    /* The same refusal after a mode the driver set: 1080p60 stays on the screen. */
    philips_cold(4);
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS);
    CHECK(commit_timing(&philips[0])==STATUS_SUCCESS);train_fail=1;
    CHECK(commit_timing(&philips[3])==STATUS_IO_DEVICE_ERROR);balanced();
    CHECK(link.Active && Bc250TargetTimingEqual(&link.Current.Timing,&philips[0]) && link.RateLimit==10);
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);balanced();
    /* The same sink behind TMDS keeps the 300 MHz route: 4K30 plans, 4K60 is refused at the ceiling. */
    reset(BC250_SINK_HDMI);snapshot.Sink.MaxPixelClockKhz=300000;device.RuntimeFramebufferLength=15360ull*2160u;
    Begin(&link,snapshot.Generation,FALSE);
    CHECK(Plan(&link,&snapshot.Sink,&philips[0],BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_SUCCESS);
    CHECK(Plan(&link,&snapshot.Sink,&philips[1],BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_SUCCESS);
    CHECK(Plan(&link,&snapshot.Sink,&philips[2],BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED && refusal.Check==LINK_PLAN_CLOCK_SINK);
    snapshot.Sink.MaxPixelClockKhz=600000;   /* an adapter that claims HDMI 2.0: the route still ends at 300 MHz */
    CHECK(Plan(&link,&snapshot.Sink,&philips[2],BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED && refusal.Check==LINK_PLAN_CLOCK_CEILING);
    CHECK(Plan(&link,&snapshot.Sink,&philips[3],BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED && refusal.Check==LINK_PLAN_CLOCK_CEILING);
    End(&link);balanced();
    /* An HBR x4 sink (the Lenovo's caps): 4K30 plans at HBR, 4K60 is the sink's own refusal. */
    reset(BC250_SINK_DP);snapshot.Sink.MaxPixelClockKhz=360000;device.RuntimeFramebufferLength=15360ull*2160u;
    Begin(&link,snapshot.Generation,FALSE);
    CHECK(Plan(&link,&snapshot.Sink,&philips[1],BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_SUCCESS);
    CHECK(Plan(&link,&snapshot.Sink,&philips[2],BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED && refusal.Check==LINK_PLAN_CLOCK_SINK);
    snapshot.Sink.MaxPixelClockKhz=720000;   /* a wrong ceiling still meets the sink's own rate */
    CHECK(Plan(&link,&snapshot.Sink,&philips[2],BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_NOT_SUPPORTED && refusal.Check==LINK_PLAN_LINK_RATE);
    End(&link);balanced();
    /* Each refusal of the firmware's link names its check (tester.32 logged none of them). */
    philips_cold(4);inherited_timing_fail=1;
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_DEVICE_DATA_ERROR && !device.ConnectorLink);
    CHECK(logged("connector-link: inherited timing 297000000 Hz refused C000009C check otg-read"));balanced();
    philips_cold(4);device.Post.Width=800;device.Post.Height=600;device.Post.Pitch=3328;
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_NOT_SUPPORTED && !device.ConnectorLink);
    CHECK(logged("connector-link: inherited 3840x2160 total 4400x2250 post 800x600 pitch 3328 refused check post-size"));
    balanced();
    philips_cold(3);
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_NOT_SUPPORTED && !device.ConnectorLink);
    CHECK(logged("connector-link: inherited link rate 20 lanes 3 refused check link-settings"));balanced();
    /* Review: the same monitor behind an active DP-to-HDMI converter that states 340 MHz (sink_test.c decodes it).
     * The DP link is HBR2 x4, but the converter is the limit: 1080p60 and 4K30 are offered, both 4K60 timings are
     * the sink's refusal, and one line names the port and its cap. A native DP sink writes no such line. */
    philips_cold(4);
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS && !logged("downstream"));
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);balanced();
    philips_cold(4);snapshot.Sink.MaxPixelClockKhz=340000;
    snapshot.Sink.Dpcd[DP_DOWNSTREAMPORT_PRESENT]=0x15;snapshot.Sink.Dpcd[DP_DOWN_STREAM_PORT_COUNT]=1;
    snapshot.Sink.DownstreamRead=1;snapshot.Sink.DownstreamType=BC250_DP_DOWNSTREAM_HDMI;
    snapshot.Sink.DownstreamKhz=340000;
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS && snapshot.Sink.TargetCount==2);
    CHECK(logged("connector-link: sink generation 7 downstream hdmi ports 1 read 1 cap 340000 kHz"));
    CHECK(logged("connector-link: target 3840x2160 533250 kHz refused C00000BB check clock-sink"));
    CHECK(logged("connector-link: target 3840x2160 594000 kHz refused C00000BB check clock-sink"));
    CHECK(link.Current.Inherited && link.Current.Rate==0x14);
    memset(log_ring,0,sizeof(log_ring));steps=boundary_steps;
    CHECK(commit_timing(&philips[2])==STATUS_NOT_SUPPORTED && boundary_steps==steps);balanced();
    CHECK(logged("connector-link: commit 3840x2160 533250 kHz refused C00000BB check clock-sink"));
    CHECK(commit_timing(&philips[0])==STATUS_SUCCESS && link.Current.Rate==10);balanced();
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);balanced();
    /* A hub (DP downstream port) logs its port with no cap. */
    philips_cold(4);snapshot.Sink.Dpcd[DP_DOWNSTREAMPORT_PRESENT]=0x11;snapshot.Sink.Dpcd[DP_DOWN_STREAM_PORT_COUNT]=2;
    snapshot.Sink.DownstreamRead=1;snapshot.Sink.DownstreamType=BC250_DP_DOWNSTREAM_DP;
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS && snapshot.Sink.TargetCount==4);
    CHECK(logged("connector-link: sink generation 7 downstream dp ports 2 read 1 cap 0 kHz"));
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);balanced();
    printf("GitHub #45 Philips 4K on HBR2: %u checks, %u failures; inherited HBR2 x2/x4, 1080p60, 4K60, fallback, TMDS\n",
        checks-begin,failures-bad);
}
static void inherited_hbr2(void)
{
    BC250_TARGET_TIMING near=hpx32[0];
    /* BD-122: the tester's firmware timing on an HBR2 link. The connector owns it, and offers it next to the EDID. */
    inherited_cold(BC250_SINK_DP,0x14,&hpx32[3]);
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS);
    CHECK(link.Current.Valid && link.Current.Inherited && link.Rate==0x14 && link.Current.Rate==0x14 && link.Lanes==4);
    CHECK(snapshot.Sink.TargetCount==2 && Bc250TargetTimingEqual(&snapshot.Sink.Targets[1],&hpx32[0]));
    CHECK(logged("connector-link: inherited 2560x1440 304250 kHz total 2720x1492 offered, the EDID does not list it"));
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);balanced();
    /* The EDID lists it already, here 10 kHz apart: nothing is added. */
    near.PixelClockKhz=304260;inherited_cold(BC250_SINK_DP,0x14,&near);
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS && snapshot.Sink.TargetCount==1);
    CHECK(!logged("offered, the EDID does not list it"));
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);balanced();
    /* An HBR3 link is admitted as well; a rate the transmitter table does not take is refused by name. */
    inherited_cold(BC250_SINK_DP,0x1e,&hpx32[3]);
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS && link.Rate==0x1e);
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);balanced();
    inherited_cold(BC250_SINK_DP,0x15,&hpx32[3]);
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_NOT_SUPPORTED && !device.ConnectorLink);
    CHECK(logged("connector-link: inherited link rate 21 lanes 4 refused check link-settings"));
    balanced();
    /* On TMDS the 304.25 MHz timing stays above the route: the plan names the check, and the start keeps the
     * static inherited path (connector.c), which presents it as tester.30 did. */
    inherited_cold(BC250_SINK_HDMI,0x14,NULL);snapshot.Sink.MaxPixelClockKhz=600000;
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_NOT_SUPPORTED && !device.ConnectorLink);
    CHECK(logged("connector-link: inherited 2560x1440 304250 kHz refused C00000BB check clock-ceiling"));
    balanced();
}
/* BD-168 (GitHub #40): the Acer KG271U N3 on DP directly. The DPCD caps are the report's read (rev 0x12, HBR2, 0xC4:
 * four lanes, TPS3, enhanced framing; downspread 0x01), and so is the preferred timing (2560x1440 at 59.951 Hz,
 * 241.5 MHz: CVT reduced blanking, total 2720x1481). The firmware ran 2560x1440 at 120 Hz, the one rate tester.30
 * offered, but the report has no total for it. So 120 Hz (483.4 MHz) and 144 Hz (580.08 MHz) keep the preferred
 * totals, and 180 Hz (the rate Linux offers) is a reduced-blanking reconstruction (total 2640x1490, 708.048 MHz). */
static const BC250_TARGET_TIMING kg271u[4]={
    {241500,2560,160,48,32,1440,41,3,5,0x1a},{483400,2560,160,48,32,1440,41,3,5,0x1a},
    {580080,2560,160,48,32,1440,41,3,5,0x1a},{708048,2560,80,8,32,1440,50,3,8,0x1a}};
static void acer_cold(void)
{
    reset(BC250_SINK_DP);device.ConnectorLink=NULL;
    snapshot.Sink.Dpcd[DP_DPCD_REV]=0x12;snapshot.Sink.Dpcd[DP_MAX_LINK_RATE]=0x14;
    snapshot.Sink.Dpcd[DP_MAX_LANE_COUNT]=0xc4;snapshot.Sink.Dpcd[DP_MAX_DOWNSPREAD]=0x01;
    snapshot.Sink.MaxPixelClockKhz=720000;
    /* The EDID's 60, 144 and 180 Hz; the firmware's 120 Hz is the inherited timing. */
    snapshot.Sink.Targets[0]=kg271u[0];snapshot.Sink.Targets[1]=kg271u[2];snapshot.Sink.Targets[2]=kg271u[3];
    snapshot.Sink.TargetCount=3;
    inherited_rate=0x14;inherited_lanes=4;inherited_timing=kg271u[1];
    device.InheritedSignal.PixelRate=483400000;
    device.InheritedSignal.ActiveSize.cx=2560;device.InheritedSignal.ActiveSize.cy=1440;
    device.InheritedSignal.TotalSize.cx=2720;device.InheritedSignal.TotalSize.cy=1481;
    device.Post.Width=2560;device.Post.Height=1440;device.Post.Pitch=10240;
    device.RuntimeFramebufferLength=10240ull*1440u;
    memset(log_ring,0,sizeof(log_ring));
}
static void field_dp_monitors(void)
{
    unsigned begin=checks,bad=failures;
    /* tester.30 refused this firmware link (HBR2) and its 483.4 MHz timing (above 300 MHz), so the static inherited
     * path published 120 Hz only. Now the connector owns it and offers the EDID's 144 and 180 Hz next to it. */
    acer_cold();
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS);balanced();
    CHECK(link.Current.Valid && link.Current.Inherited && link.Rate==0x14 && link.Current.Rate==0x14 && link.Lanes==4);
    CHECK(snapshot.Sink.TargetCount==4 && Bc250TargetTimingEqual(&snapshot.Sink.Targets[3],&kg271u[1]));
    CHECK(logged("connector-link: inherited 2560x1440 483400 kHz total 2720x1481 offered, the EDID does not list it"));
    CHECK(logged("connector-link: target 2560x1440 580080 kHz offered rate 20 lanes 4"));
    CHECK(logged("connector-link: target 2560x1440 708048 kHz offered rate 20 lanes 4"));
    CHECK(logged("connector-link: offered 3 of 3 targets fastest 2560x1440 708048 kHz rate 20"));
    CHECK(logged("connector-link: prepare generation 7 targets 4 status 00000000"));
    CHECK(!logged("refused"));
    /* 144 Hz: the firmware's link goes off at its HBR2 symbol clock, HBR2 trains with TPS3, and nothing is measured
     * under the 600 MHz DP DTO reference. */
    CHECK(commit_timing(&kg271u[2])==STATUS_SUCCESS);balanced();
    CHECK(tx_off_khz==540000 && tx_off_lanes==4 && link.Current.Rate==20 && link.Training.EqPattern==3);
    CHECK(!measure_calls && device.SourceVisible && !plane_blank);
    /* 180 Hz is above the reference: the refresh is measured with the clock it asked for. */
    measure_hz=708048000;measure_pixel_khz=0;
    CHECK(commit_timing(&kg271u[3])==STATUS_SUCCESS);balanced();
    CHECK(measure_calls==1 && measure_pixel_khz==708048 && link.Current.Rate==20 && !link.PixelLimitKhz);
    CHECK(logged("connector-link: dto check 708048 kHz ref 600000 kHz measured 708048000 Hz"));
    /* The preferred 60 Hz fits HBR x4: HBR with TPS2, as before. The firmware's 120 Hz sets again at HBR2. */
    CHECK(commit_timing(&kg271u[0])==STATUS_SUCCESS && link.Current.Rate==10 && link.Training.EqPattern==2);balanced();
    CHECK(commit_timing(&kg271u[1])==STATUS_SUCCESS && link.Current.Rate==20 && link.Training.EqPattern==3);balanced();
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);balanced();
    /* BD-139: the HP X32's firmware timing (304.25 MHz) on an HBR x4 link, which carries 360 MHz. tester.31 to .33
     * refused it at the 300 MHz ceiling; now the connector owns it, and 165 Hz trains at HBR2. */
    inherited_cold(BC250_SINK_DP,DP_LINK_BW_2_7,&hpx32[3]);
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS);balanced();
    CHECK(link.Current.Inherited && link.Rate==DP_LINK_BW_2_7 && link.Current.Rate==DP_LINK_BW_2_7);
    CHECK(snapshot.Sink.TargetCount==2 && !logged("refused"));
    measure_hz=645100000;
    CHECK(commit_timing(&hpx32[3])==STATUS_SUCCESS);balanced();
    CHECK(tx_off_khz==270000 && link.Current.Rate==20 && link.Training.EqPattern==3 && measure_calls==1);
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);balanced();
    printf("Field DP monitors: %u checks, %u failures; Acer KG271U N3 inherited 120 Hz on HBR2, 144/180 Hz, HP X32 on HBR\n",
        checks-begin,failures-bad);
}
/* BD-407: the plan classes of each target of a sink. The 32-bit class is the admission of a target, as it was.
 * The start says whether the owner of the pipe plans the 64-bit class too (DcnPrimary64). This fixture refuses
 * the 64-bit plan of one pixel clock, so a target can have a valid plan at 4 bytes a pixel and none at 8. */
static unsigned log_lines(const char* needle)
{
    unsigned i,n=0;for(i=0;i<64;++i)if(strstr(log_ring[i],needle))++n;return n;
}
static void plan_classes(void)
{
    static const BC250_TARGET_TIMING narrow={85500,1366,426,70,143,768,30,3,3,0x1E};
    const unsigned both=BC250_SOURCE_PLAN_32|BC250_SOURCE_PLAN_64;
    BC250_TARGET_TIMING base;unsigned i,begin=checks,bad=failures;LINK_MODE mode;LINK_PLAN_REFUSAL refusal;
    /* A start that does not plan the class: one plan and one clock read for each target, no line, and each
     * target of the list has the 32-bit class. The classes of an earlier discovery do not stay. */
    reset(BC250_SINK_HDMI);base=snapshot.Sink.Targets[0];
    snapshot.Sink.Targets[1]=base;snapshot.Sink.Targets[1].PixelClockKhz=74250;
    snapshot.Sink.Targets[2]=narrow;snapshot.Sink.TargetCount=3;
    memset(snapshot.Sink.TargetPlans,0xff,sizeof(snapshot.Sink.TargetPlans));
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS && snapshot.Sink.TargetCount==3);balanced();
    CHECK(plan_calls==3 && !plan64_calls && clock_reads==3 && !logged("class64"));
    for(i=0;i<BC250_EDID_MAX_MODES;++i)CHECK(snapshot.Sink.TargetPlans[i]==(i<3?BC250_SOURCE_PLAN_32:0));
    CHECK(link.Next.Class==BC250_SOURCE_PLAN_32 && link.Next.Valid && plan_last_pitch==1408);
    /* The start plans the class: a second plan for each target that has the first, with the clocks of the
     * first. The target that the planner refuses at 8 bytes keeps its place in the list with the 32-bit class. */
    reset(BC250_SINK_HDMI);device.DcnPrimary64=1;
    snapshot.Sink.Targets[1]=base;snapshot.Sink.Targets[1].PixelClockKhz=74250;
    snapshot.Sink.Targets[2]=narrow;snapshot.Sink.TargetCount=3;plan64_refuse_khz=74250;
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS && snapshot.Sink.TargetCount==3);balanced();
    CHECK(plan_calls==6 && plan64_calls==3 && clock_reads==3);
    CHECK(snapshot.Sink.TargetPlans[0]==both && snapshot.Sink.TargetPlans[1]==BC250_SOURCE_PLAN_32);
    CHECK(snapshot.Sink.TargetPlans[2]==both && !snapshot.Sink.TargetPlans[3]);
    /* The last plan is the 64-bit one of the 1366-pixel target. Its pitch is that of a primary of 8 bytes a
     * pixel, 1376 pixels, and the bridge surface of the mode keeps the 4-byte pitch of 5632 bytes. */
    CHECK(plan_last_pitch==1376 && link.Next.Class==BC250_SOURCE_PLAN_64 && link.Next.Valid && link.Next.Pitch==5632);
    CHECK(logged("connector-link: class64 1920x1080 74250 kHz refused C00000BB check dml-invalid vstartup 0 vblank 45"));
    CHECK(logged("connector-link: class64 planned 2 of 3 targets in "));
    CHECK(logged("connector-link: prepare generation 7 targets 3 status 00000000"));
    /* The classes have the index of the list that the discovery keeps. The first target has no 32-bit plan
     * (above the sink's clock), so it reads no clock, gets no second plan and leaves the list. Two targets
     * have no 64-bit plan, and the first of them alone gets a line. */
    reset(BC250_SINK_HDMI);device.DcnPrimary64=1;
    snapshot.Sink.Targets[1]=base;snapshot.Sink.Targets[2]=base;snapshot.Sink.Targets[2].PixelClockKhz=74250;
    snapshot.Sink.Targets[3]=snapshot.Sink.Targets[2];snapshot.Sink.Targets[3].VBlank=46;
    snapshot.Sink.Targets[0].PixelClockKhz=400000;snapshot.Sink.TargetCount=4;plan64_refuse_khz=74250;
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS && snapshot.Sink.TargetCount==3);balanced();
    CHECK(snapshot.Sink.Targets[0].PixelClockKhz==148500 && snapshot.Sink.Targets[1].PixelClockKhz==74250 &&
          snapshot.Sink.Targets[2].VBlank==46);
    CHECK(snapshot.Sink.TargetPlans[0]==both && snapshot.Sink.TargetPlans[1]==BC250_SOURCE_PLAN_32 &&
          snapshot.Sink.TargetPlans[2]==BC250_SOURCE_PLAN_32 && !snapshot.Sink.TargetPlans[3]);
    CHECK(plan_calls==6 && plan64_calls==3 && clock_reads==3);
    CHECK(log_lines("connector-link: class64 1920x1080 74250 kHz refused")==1);
    CHECK(logged("connector-link: class64 planned 1 of 3 targets in "));
    /* The same sink in a discovery of a start that does not plan the class: the class goes. */
    device.DcnPrimary64=0;plan_calls=plan64_calls=0;
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS && snapshot.Sink.TargetCount==3);balanced();
    CHECK(plan_calls==3 && !plan64_calls);
    for(i=0;i<4;++i)CHECK(snapshot.Sink.TargetPlans[i]==(i<3?BC250_SOURCE_PLAN_32:0));
    /* The timing of the firmware that the EDID does not list (the Acer case of field_dp_monitors). The cold
     * discovery adds it after the listed targets, and it gets the classes of its own plans: here it is the one
     * target with no 64-bit plan. Its 32-bit plan stays the current mode of the link. */
    acer_cold();device.DcnPrimary64=1;plan64_refuse_khz=483400;
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS);balanced();
    CHECK(snapshot.Sink.TargetCount==4 && Bc250TargetTimingEqual(&snapshot.Sink.Targets[3],&kg271u[1]));
    CHECK(snapshot.Sink.TargetPlans[0]==both && snapshot.Sink.TargetPlans[1]==both && snapshot.Sink.TargetPlans[2]==both);
    CHECK(snapshot.Sink.TargetPlans[3]==BC250_SOURCE_PLAN_32 && !snapshot.Sink.TargetPlans[4]);
    CHECK(plan_calls==8 && plan64_calls==4 && clock_reads==4);
    CHECK(link.Current.Valid && link.Current.Inherited && link.Current.Class==BC250_SOURCE_PLAN_32);
    CHECK(Bc250TargetTimingEqual(&link.Current.Timing,&kg271u[1]));
    CHECK(logged("connector-link: class64 2560x1440 483400 kHz refused C00000BB check dml-invalid vstartup 0 vblank 41"));
    CHECK(logged("connector-link: class64 planned 3 of 4 targets in "));
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);balanced();
    /* The other way: a listed target has no 64-bit plan, and the added timing of the firmware has one. */
    acer_cold();device.DcnPrimary64=1;plan64_refuse_khz=580080;
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS && snapshot.Sink.TargetCount==4);balanced();
    CHECK(snapshot.Sink.TargetPlans[0]==both && snapshot.Sink.TargetPlans[1]==BC250_SOURCE_PLAN_32 &&
          snapshot.Sink.TargetPlans[2]==both && snapshot.Sink.TargetPlans[3]==both);
    CHECK(link.Current.Valid && link.Current.Class==BC250_SOURCE_PLAN_32 && link.Current.Dml.VReady==340);
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);balanced();
    /* The same cold discovery on a start that does not plan the class: the plans and the clock reads of today. */
    acer_cold();
    CHECK(ConnectorLinkPrepare(&device,&snapshot.Sink,7)==STATUS_SUCCESS && snapshot.Sink.TargetCount==4);balanced();
    CHECK(plan_calls==4 && !plan64_calls && clock_reads==4 && !logged("class64"));
    for(i=0;i<5;++i)CHECK(snapshot.Sink.TargetPlans[i]==(i<4?BC250_SOURCE_PLAN_32:0));
    CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);balanced();
    /* The plan function: the class is an input, the result has it, and the pitch of the plan follows it. A
     * value that is not one class has no plan, and the planner does not run for it. */
    reset(BC250_SINK_HDMI);Begin(&link,snapshot.Generation,FALSE);
    CHECK(Plan(&link,&snapshot.Sink,&narrow,BC250_SOURCE_PLAN_64,&mode,&refusal)==STATUS_SUCCESS && mode.Valid);
    CHECK(mode.Class==BC250_SOURCE_PLAN_64 && mode.Pitch==5632 && plan_last_pitch==1376 && plan64_calls==1);
    CHECK(mode.Dml.VReady==195 && mode.Dml.VUpdateWidth==153);
    CHECK(Plan(&link,&snapshot.Sink,&narrow,BC250_SOURCE_PLAN_32,&mode,&refusal)==STATUS_SUCCESS && mode.Valid);
    CHECK(mode.Class==BC250_SOURCE_PLAN_32 && mode.Pitch==5632 && plan_last_pitch==1408 && plan64_calls==1);
    CHECK(mode.Dml.VReady==340 && mode.Dml.VUpdateWidth==255);
    plan_calls=0;
    CHECK(Plan(&link,&snapshot.Sink,&narrow,both,&mode,&refusal)==STATUS_GRAPHICS_INVALID_STRIDE);
    CHECK(!mode.Valid && refusal.Check==LINK_PLAN_PITCH && !plan_calls);
    CHECK(Plan(&link,&snapshot.Sink,&narrow,0,&mode,&refusal)==STATUS_GRAPHICS_INVALID_STRIDE && !mode.Valid && !plan_calls);
    End(&link);balanced();
    /* The commit plans the 32-bit class, as it did: the 64-bit plan is not part of a commit yet. */
    reset(BC250_SINK_HDMI);device.DcnPrimary64=1;
    CHECK(commit()==STATUS_SUCCESS && !plan64_calls && link.Current.Class==BC250_SOURCE_PLAN_32);balanced();
    printf("plan classes: %u checks, %u failures\n",checks-begin,failures-bad);
}
static void commit_result_outcomes(void)
{
    BC250_PATH_RESULT r;
    const BC250_TARGET_TIMING* t;
    /* New timing -> TIMING, SYNC_LOST, PrimaryPipes 1; repeated -> UNCHANGED, KEPT, PrimaryPipes 1. */
    reset(BC250_SINK_HDMI);t=&snapshot.Sink.Targets[0];
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)==STATUS_SUCCESS);
    CHECK(r.Status==STATUS_SUCCESS && r.Owner==BC250_PATH_OWNER_CONNECTOR && r.Outcome==BC250_PATH_TIMING);
    CHECK(r.Picture==BC250_PATH_PICTURE_SYNC_LOST && !r.SinkChanged && r.PrimaryPipes==1);balanced();
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)==STATUS_SUCCESS);
    CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_KEPT && r.PrimaryPipes==1);balanced();
    /* Detach -> OFF, PICTURE_OFF, PrimaryPipes 0; second detach while already off -> UNCHANGED, PICTURE_OFF, no write. */
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,NULL,0,0,D3DKMDT_VPPS_IDENTITY,0,&r)==STATUS_SUCCESS);
    CHECK(r.Outcome==BC250_PATH_OFF && r.Picture==BC250_PATH_PICTURE_OFF && !r.PrimaryPipes);balanced();
    {
        unsigned before=primary_enters;
        CHECK(ConnectorLinkCommitResult(&device,&snapshot,NULL,0,0,D3DKMDT_VPPS_IDENTITY,0,&r)==STATUS_SUCCESS);
        CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_OFF && !r.PrimaryPipes);
        CHECK(primary_enters==before);balanced();
    }
    /* Refusal before primary transaction -> REFUSED, KEPT. */
    reset(BC250_SINK_HDMI);t=&snapshot.Sink.Targets[0];
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,1000,1080,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)==STATUS_GRAPHICS_INVALID_VIDPN);
    CHECK(r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_KEPT && !r.PrimaryPipes);balanced();
    /* A clean refusal keeps the picture. The mandatory change still fails. */
    reset(BC250_SINK_HDMI);acquire_fail=1;t=&snapshot.Sink.Targets[0];
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)==STATUS_DEVICE_BUSY);
    CHECK(r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_KEPT);balanced();
    /* Refusal inside transaction before change (audio debt) -> REFUSED, KEPT. */
    reset(BC250_SINK_HDMI);audio_debt=1;t=&snapshot.Sink.Targets[0];
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)==STATUS_DEVICE_NOT_READY);
    CHECK(r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_KEPT);balanced();
    /* Failed Apply with previous mode -> RECOVERED, SYNC_LOST, PrimaryPipes 1. */
    reset(BC250_SINK_HDMI);CHECK(commit()==STATUS_SUCCESS);
    snapshot.Sink.Targets[0].PixelClockKhz=148510;t=&snapshot.Sink.Targets[0];
    boundary_steps=0;fail_step=8;fault_triggered=0;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)<0);
    CHECK(fault_triggered && r.Outcome==BC250_PATH_RECOVERED && r.Picture==BC250_PATH_PICTURE_SYNC_LOST && r.PrimaryPipes==1);balanced();
    /* Failed Apply with no previous mode -> DARK, PICTURE_OFF, PrimaryPipes 0. */
    reset(BC250_SINK_HDMI);t=&snapshot.Sink.Targets[0];
    boundary_steps=0;fail_step=8;fault_triggered=0;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)<0);
    CHECK(fault_triggered && r.Outcome==BC250_PATH_DARK && r.Picture==BC250_PATH_PICTURE_OFF && !r.PrimaryPipes);balanced();
    /* Failed WddmPrimaryExclusiveEndClaim after complete change -> INCOMPLETE, SYNC_LOST. */
    reset(BC250_SINK_HDMI);primary_end_fail=1;t=&snapshot.Sink.Targets[0];
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)==STATUS_IO_DEVICE_ERROR);
    CHECK(r.Outcome==BC250_PATH_INCOMPLETE && r.Picture==BC250_PATH_PICTURE_SYNC_LOST);
    CHECK(primary_locks==1 && primary_enters==primary_exits+1 && !operation_locks && !spin_locks && !fp_saved);
    reset(BC250_SINK_HDMI);
}
static void preserve_inherited_compare(void)
{
    BC250_PATH_RESULT r;
    BC250_TARGET_TIMING fw,edidNear,edidFar,edidBlank;
    unsigned before;
    reset(BC250_SINK_HDMI);
    fw=snapshot.Sink.Targets[0]; /* 1920x1080, 148500 kHz */
    edidNear=fw;edidNear.PixelClockKhz=fw.PixelClockKhz+742; /* 742*200=148400 <= 148500 (within 0.5%) */
    edidFar=fw;edidFar.PixelClockKhz=fw.PixelClockKhz+743;   /* 743*200=148600 > 148500 (outside 0.5%) */
    edidBlank=fw;edidBlank.HBlank+=8;
    snapshot.Sink.TargetCount=4;
    snapshot.Sink.Targets[0]=fw;snapshot.Sink.Targets[1]=edidNear;
    snapshot.Sink.Targets[2]=edidFar;snapshot.Sink.Targets[3]=edidBlank;
    /* Mark link as active on the firmware's inherited timing. */
    link.Active=TRUE;link.Current.Valid=TRUE;link.Current.Inherited=TRUE;link.Current.Timing=fw;
    /* PRESERVE_INHERITED within 0.5%: INHERITED, KEPT, PrimaryPipes 1, zero writes. */
    before=primary_enters;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,&edidNear,edidNear.HActive,edidNear.VActive,
        D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED,&r)==STATUS_SUCCESS);
    CHECK(r.Outcome==BC250_PATH_INHERITED && r.Picture==BC250_PATH_PICTURE_KEPT && r.PrimaryPipes==1);
    CHECK(primary_enters==before && link.AdoptedTiming.HActive==edidNear.HActive && link.Current.Inherited);balanced();
    /* Subsequent ordinary commit with the adopted EDID timing: UNCHANGED, KEPT, zero writes. */
    before=primary_enters;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,&edidNear,edidNear.HActive,edidNear.VActive,
        D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)==STATUS_SUCCESS);
    CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_KEPT && r.PrimaryPipes==1);
    CHECK(primary_enters==before);balanced();
    /* Different blanking with PRESERVE_INHERITED: not inherited, full commit. */
    before=primary_enters;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,&edidBlank,edidBlank.HActive,edidBlank.VActive,
        D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED,&r)==STATUS_SUCCESS);
    CHECK(r.Outcome==BC250_PATH_TIMING && r.Picture==BC250_PATH_PICTURE_SYNC_LOST && r.PrimaryPipes==1);
    CHECK(primary_enters==before+1 && !link.Current.Inherited);balanced();
    /* Re-arm inherited state and test outside 0.5% -> full commit, clears inherited. */
    reset(BC250_SINK_HDMI);
    snapshot.Sink.TargetCount=3;
    snapshot.Sink.Targets[0]=fw;snapshot.Sink.Targets[1]=edidNear;snapshot.Sink.Targets[2]=edidFar;
    link.Active=TRUE;link.Current.Valid=TRUE;link.Current.Inherited=TRUE;link.Current.Timing=fw;
    before=primary_enters;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,&edidFar,edidFar.HActive,edidFar.VActive,
        D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED,&r)==STATUS_SUCCESS);
    CHECK(r.Outcome==BC250_PATH_TIMING && r.Picture==BC250_PATH_PICTURE_SYNC_LOST && primary_enters==before+1);
    CHECK(!link.Current.Inherited);balanced();
    /* Once driver-owned (!Current.Inherited), PRESERVE_INHERITED with a near timing is NOT inherited. */
    before=primary_enters;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,&edidNear,edidNear.HActive,edidNear.VActive,
        D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED,&r)==STATUS_SUCCESS);
    CHECK(r.Outcome==BC250_PATH_TIMING && r.Picture==BC250_PATH_PICTURE_SYNC_LOST && primary_enters==before+1);balanced();
    /* Exact match when driver-owned returns UNCHANGED, not INHERITED. */
    before=primary_enters;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,&edidNear,edidNear.HActive,edidNear.VActive,
        D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED,&r)==STATUS_SUCCESS);
    CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_KEPT && primary_enters==before);balanced();
}
static void blank_until_plane(void)
{
    BC250_PATH_RESULT r;
    const BC250_TARGET_TIMING* t;
    unsigned before;
    /* Full Apply with BLANK_UNTIL_PLANE: OTG blanked, HUBP unblanked, CommitBlankPending=1, SourceVisible=TRUE. */
    reset(BC250_SINK_HDMI);t=&snapshot.Sink.Targets[0];
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,
        BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_SUCCESS);
    CHECK(r.Outcome==BC250_PATH_TIMING && r.Picture==BC250_PATH_PICTURE_SYNC_LOST && r.PrimaryPipes==1);
    CHECK(otg_blank && !plane_blank && device.CommitBlankPending==1 && device.SourceVisible);balanced();
    /* Same timing with BLANK_UNTIL_PLANE: blanks OTG under primary lock without rewriting timing -> PLANE_PLAN/DRIVER,
     * and invalidates the old primary so WddmWriterEndLocked cannot re-flip and lift CommitBlankPending. */
    otg_blank=0;device.CommitBlankPending=0;before=apply_count;last_invalidate=0;
    {unsigned starts_before=audio_starts;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,
        BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_SUCCESS);
    CHECK(r.Outcome==BC250_PATH_PLANE_PLAN && r.Picture==BC250_PATH_PICTURE_DRIVER && r.PrimaryPipes==1);
    CHECK(otg_blank && device.CommitBlankPending==1 && apply_count==before && last_invalidate==1);
    CHECK(audio_starts==starts_before);balanced();}
    /* Same timing with BLANK_UNTIL_PLANE when WddmPrimaryExclusiveEndClaim fails after blanking -> BC250_PATH_INCOMPLETE. */
    otg_blank=0;device.CommitBlankPending=0;primary_end_fail=1;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,
        BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_IO_DEVICE_ERROR);
    CHECK(r.Outcome==BC250_PATH_INCOMPLETE && r.Picture==BC250_PATH_PICTURE_DRIVER && otg_blank);
    primary_end_fail=0;primary_locks=0;primary_exits=primary_enters;
    /* Ordinary commit without BLANK_UNTIL_PLANE on new timing: OTG not blanked, CommitBlankPending=0. */
    snapshot.Sink.Targets[0].PixelClockKhz=148510;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,
        BC250_PATH_ACTIVE,&r)==STATUS_SUCCESS);
    CHECK(!otg_blank && !device.CommitBlankPending);balanced();
    /* PRESERVE_INHERITED|BLANK_UNTIL_PLANE matching firmware timing: INHERITED, no blank! */
    reset(BC250_SINK_HDMI);t=&snapshot.Sink.Targets[0];
    link.Active=TRUE;link.Current.Valid=TRUE;link.Current.Inherited=TRUE;link.Current.Timing=*t;
    otg_blank=0;device.CommitBlankPending=0;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,
        BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_SUCCESS);
    CHECK(r.Outcome==BC250_PATH_INHERITED && r.Picture==BC250_PATH_PICTURE_KEPT);
    CHECK(!otg_blank && !device.CommitBlankPending);balanced();
    /* Detach clears CommitBlankPending. */
    device.CommitBlankPending=1;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,NULL,0,0,D3DKMDT_VPPS_IDENTITY,0,&r)==STATUS_SUCCESS);
    CHECK(r.Outcome==BC250_PATH_OFF && !device.CommitBlankPending);balanced();
    /* !VidPnFlipEnabled must not hold CommitBlankPending or blank OTG on full Apply or same-timing path. */
    reset(BC250_SINK_HDMI);device.VidPnFlipEnabled=0;t=&snapshot.Sink.Targets[0];
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,
        BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_SUCCESS);
    CHECK(!otg_blank && !device.CommitBlankPending);balanced();
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,
        BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_SUCCESS);
    CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_KEPT && !otg_blank && !device.CommitBlankPending);
    balanced();
    /* Apply with BLANK_UNTIL_PLANE must preserve prior OS SourceVisible=FALSE (StartVisibilityPending=0). */
    reset(BC250_SINK_HDMI);device.StartVisibilityPending=0;device.SourceVisible=FALSE;t=&snapshot.Sink.Targets[0];
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,
        BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_SUCCESS);
    CHECK(otg_blank && !device.SourceVisible);balanced();
    /* Rollback when a second modeset fails while CommitBlankPending==1 must keep CommitBlankPending==1,
     * OTG blanked, DPG off (!output_black), and SourceVisible==TRUE so the next OS flip can unblank. */
    {
        BC250_TARGET_TIMING modeB={148510,1920,280,88,44,1080,45,4,5,0x1E};
        reset(BC250_SINK_HDMI);
        snapshot.Sink.TargetCount=2;snapshot.Sink.Targets[1]=modeB;
        t=&snapshot.Sink.Targets[0];
        CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,
            BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,&r)==STATUS_SUCCESS);
        CHECK(otg_blank && !output_black && device.CommitBlankPending==1 && device.SourceVisible);balanced();
        fail_step=boundary_steps+12; /* fail inside Apply of modeB after DisableOwned so rollback replays modeA */
        CHECK(ConnectorLinkCommitResult(&device,&snapshot,&modeB,modeB.HActive,modeB.VActive,D3DKMDT_VPPS_IDENTITY,
            BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,&r)!=STATUS_SUCCESS);
        fail_step=0;
        CHECK(r.Outcome==BC250_PATH_RECOVERED);
        CHECK(otg_blank && !output_black && device.SourceVisible && device.CommitBlankPending==1);balanced();
    }
}
/* An external bridge owns the output: a commit and a disable go to its two callbacks inside the primary transaction,
 * and the link of the DCN stays as it is. */
static struct { unsigned commits,blanks;NTSTATUS answer;D3DKMDT_VIDEO_SIGNAL_INFO signal; } bridge;
static NTSTATUS BridgeCommitMode(BC250_DEVICE* d,PVOID context,const D3DKMDT_VIDEO_SIGNAL_INFO* s)
{ CHECK(d==&device && context==&bridge && operation_locks==1 && primary_locks==1);++bridge.commits;bridge.signal=*s;return bridge.answer; }
static NTSTATUS BridgeBlankOutput(BC250_DEVICE* d,PVOID context,BOOLEAN blank)
{ CHECK(d==&device && context==&bridge && primary_locks==1 && blank==TRUE);++bridge.blanks;return bridge.answer; }
static void bridge_reset(const BC250_DISPLAY_BRIDGE_OPS* ops,NTSTATUS answer)
{ reset(BC250_SINK_HDMI);memset(&bridge,0,sizeof(bridge));bridge.answer=answer;device.DisplayBridgeOps=ops;device.DisplayBridgeContext=&bridge; }
/* One commit through the bridge, or a detach with attach==0. */
static void bridge_commit(unsigned attach,NTSTATUS status,BC250_PATH_OUTCOME outcome,BC250_PATH_PICTURE picture)
{
    const BC250_TARGET_TIMING* t=&snapshot.Sink.Targets[0];BC250_PATH_RESULT r;CONNECTOR_LINK before=link;
    device.ModeActive=!attach;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,attach?t:NULL,1280,720,3,BC250_PATH_ACTIVE,&r)==status);
    CHECK(r.Status==status && r.Owner==BC250_PATH_OWNER_CONNECTOR && r.Outcome==outcome && r.Picture==picture);
    CHECK(r.PrimaryPipes==(outcome==BC250_PATH_TIMING?1ul:0ul) && !r.SinkChanged && !r.PlanesChanged);
    CHECK(!operation_locks && !boundary_steps && !audio_starts && !memcmp(&before,&link,sizeof(link)));
}
static void bridge_path(void)
{
    static const BC250_DISPLAY_BRIDGE_OPS both={.CommitMode=BridgeCommitMode,.BlankOutput=BridgeBlankOutput},none={0};
    unsigned attach;
    bridge_reset(&both,STATUS_SUCCESS);bridge_commit(1,STATUS_SUCCESS,BC250_PATH_TIMING,BC250_PATH_PICTURE_DRIVER);balanced();
    CHECK(bridge.commits==1 && !bridge.blanks && last_invalidate==1 && device.ModeActive && device.SourceVisible);
    CHECK(device.Modeset.SourceWidth==1280 && device.Modeset.SourceHeight==720 && device.Modeset.Scaling==3);
    CHECK(bridge.signal.PixelRate==148500000 && bridge.signal.ActiveSize.cx==1920 && bridge.signal.TotalSize.cy==1125);
    bridge_reset(&both,STATUS_SUCCESS);bridge_commit(0,STATUS_SUCCESS,BC250_PATH_OFF,BC250_PATH_PICTURE_OFF);balanced();
    CHECK(!bridge.commits && bridge.blanks==1 && last_invalidate==1 && !device.ModeActive && !device.SourceVisible);
    /* The bridge refuses: a mode leaves the state of before the call, and a detach still ends the picture for Windows. */
    bridge_reset(&both,STATUS_IO_DEVICE_ERROR);bridge_commit(1,STATUS_IO_DEVICE_ERROR,BC250_PATH_REFUSED,BC250_PATH_PICTURE_KEPT);balanced();
    CHECK(bridge.commits==1 && !device.ModeActive && !device.Modeset.SourceWidth && !device.Modeset.SourceHeight && !device.Modeset.Scaling);
    bridge_reset(&both,STATUS_IO_DEVICE_ERROR);bridge_commit(0,STATUS_IO_DEVICE_ERROR,BC250_PATH_DARK,BC250_PATH_PICTURE_UNKNOWN);balanced();
    CHECK(bridge.blanks==1 && !device.ModeActive && !device.SourceVisible);
    /* A bridge without the callback. */
    bridge_reset(&none,STATUS_SUCCESS);bridge_commit(1,STATUS_NOT_SUPPORTED,BC250_PATH_REFUSED,BC250_PATH_PICTURE_KEPT);balanced();
    CHECK(!device.ModeActive);
    bridge_reset(&none,STATUS_SUCCESS);bridge_commit(0,STATUS_SUCCESS,BC250_PATH_OFF,BC250_PATH_PICTURE_OFF);balanced();
    CHECK(!device.ModeActive && !device.SourceVisible);
    for(attach=0;attach<2;++attach) {
        /* The primary transaction does not begin, or does not end. */
        bridge_reset(&both,STATUS_SUCCESS);acquire_fail=1;
        bridge_commit(attach,STATUS_DEVICE_BUSY,BC250_PATH_REFUSED,BC250_PATH_PICTURE_KEPT);balanced();
        CHECK(!bridge.commits && !bridge.blanks && device.ModeActive==!attach && device.SourceVisible);
        bridge_reset(&both,STATUS_SUCCESS);primary_end_fail=1;{
            const BC250_TARGET_TIMING* t=attach?&snapshot.Sink.Targets[0]:NULL;BC250_PATH_RESULT r;
            CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,1920,1080,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)==STATUS_IO_DEVICE_ERROR);
            CHECK(r.Status==STATUS_IO_DEVICE_ERROR && r.Outcome==BC250_PATH_INCOMPLETE && !operation_locks);
            CHECK(r.Picture==(attach?BC250_PATH_PICTURE_DRIVER:BC250_PATH_PICTURE_OFF));}
        bridge_reset(&both,STATUS_NOT_SUPPORTED);primary_end_fail=1;
        bridge_commit(attach,STATUS_IO_DEVICE_ERROR,BC250_PATH_REFUSED,BC250_PATH_PICTURE_UNKNOWN);
        /* Callbacks without a context, or a context without callbacks: the link of the DCN has the output. */
        bridge_reset(attach?&both:NULL,STATUS_SUCCESS);if(attach)device.DisplayBridgeContext=NULL;
        CHECK(commit()==STATUS_SUCCESS && link.Active && !bridge.commits);balanced();
        CHECK(ConnectorLinkDisable(&device,7)==STATUS_SUCCESS && !link.Active && !bridge.blanks);balanced();
    }
    /* A hot unplug. */
    bridge_reset(&both,STATUS_SUCCESS);CHECK(ConnectorLinkDisable(&device,7)==STATUS_SUCCESS);balanced();
    CHECK(bridge.blanks==1 && audio_stops==1 && cursor_gone==1 && last_invalidate==1 && !boundary_steps);
    CHECK(!device.ModeActive && !device.SourceVisible);
    bridge_reset(&none,STATUS_SUCCESS);CHECK(ConnectorLinkDisable(&device,7)==STATUS_SUCCESS);balanced();
    CHECK(!device.ModeActive && !device.SourceVisible);
    bridge_reset(&both,STATUS_NOT_SUPPORTED);CHECK(ConnectorLinkDisable(&device,7)==STATUS_NOT_SUPPORTED);balanced();
    CHECK(!device.ModeActive && !device.SourceVisible);
    bridge_reset(&both,STATUS_SUCCESS);audio_debt=1;CHECK(ConnectorLinkDisable(&device,7)==STATUS_DEVICE_NOT_READY);balanced();
    CHECK(!bridge.blanks && device.ModeActive && device.SourceVisible);
    bridge_reset(&both,STATUS_SUCCESS);acquire_fail=1;CHECK(ConnectorLinkDisable(&device,7)==STATUS_DEVICE_BUSY);balanced();
    CHECK(!bridge.blanks && device.ModeActive && device.SourceVisible);
    bridge_reset(&both,STATUS_SUCCESS);primary_end_fail=1;CHECK(ConnectorLinkDisable(&device,7)==STATUS_IO_DEVICE_ERROR);
    reset(BC250_SINK_HDMI);
}
/* Each way that takes the mode away leaves the device with 8 bits, no metadata and no refresh range. */
static void mode_taken_away(void)
{
    unsigned way;
    for(way=0;way<5;++way) {
        BC250_PATH_RESULT r;BC250_TARGET_TIMING other;
        const BC250_TARGET_TIMING* t=&snapshot.Sink.Targets[0];
        reset(BC250_SINK_HDMI);CHECK(commit()==STATUS_SUCCESS);balanced();
        device.CommittedWireBpc=10;device.CommittedHdr10=1;device.CommittedVrrActive=1;device.CommitBlankPending=1;
        device.DpAudio.PortId=1;device.DpAudio.OsManufacturer=2;device.DpAudio.OsProduct=3;
        link.HdrMetaValid=TRUE;hdr_meta_resets=vrr_state_resets=0;device.RuntimeDisplayChanged=0;
        if(way==0) {
            CHECK(ConnectorLinkCommitResult(&device,&snapshot,NULL,0,0,D3DKMDT_VPPS_IDENTITY,0,&r)==STATUS_SUCCESS);
            CHECK(r.Status==STATUS_SUCCESS && !link.Current.Valid && !link.Previous.Valid && link.Detached.Valid);
        } else if(way==1) {
            CHECK(ConnectorLinkDisable(&device,7)==STATUS_SUCCESS);
            CHECK(!link.Current.Valid && !link.Previous.Valid && !link.Detached.Valid);
        } else if(way==2) {
            /* The clocks are wrong for the new mode and for the old one: the link stays dark. */
            other=*t;other.PixelClockKhz=148510;snapshot.Sink.Targets[1]=other;snapshot.Sink.TargetCount=2;bad_clocks=2;
            CHECK(ConnectorLinkCommitResult(&device,&snapshot,&other,1920,1080,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)==STATUS_DEVICE_DATA_ERROR);
            CHECK(r.Status==STATUS_DEVICE_DATA_ERROR && r.Outcome==BC250_PATH_DARK && plane_blank);
        } else if(way==3) {
            CHECK(ConnectorLinkSuspend(&device)==STATUS_SUCCESS);bad_clocks=2;
            CHECK(ConnectorLinkResume(&device,7)==STATUS_DEVICE_DATA_ERROR);
        } else CHECK(ConnectorLinkRelease(&device)==STATUS_SUCCESS);
        CHECK(device.CommittedWireBpc==8 && !device.CommittedHdr10 && !device.CommittedVrrActive);
        CHECK(hdr_meta_resets>=1 && vrr_state_resets>=1);
        if(way<4)CHECK(!link.HdrMetaValid && !link.Active && !device.SourceVisible && !device.RuntimePostValid);
        if(way<3)CHECK(!device.CommitBlankPending && !device.ModeActive && device.RuntimeDisplayChanged);
        if(way<2)CHECK(!device.DpAudio.PortId && !device.DpAudio.OsManufacturer && !device.DpAudio.OsProduct);
    }
}
/* A commit that changes nothing: the answer, the step that the failure record names, and the state of before it. */
static void commit_refused(void)
{
    static const struct { ULONG step;NTSTATUS status;BC250_PATH_PICTURE picture; } answer[]={
        {BC250_LINK_GENERATION,STATUS_RETRY,BC250_PATH_PICTURE_KEPT},           /* the sink has gone */
        {BC250_LINK_GENERATION,STATUS_RETRY,BC250_PATH_PICTURE_KEPT},           /* no registers, the sink is there */
        {BC250_LINK_GENERATION,STATUS_GRAPHICS_INVALID_VIDPN,BC250_PATH_PICTURE_KEPT},   /* another source width */
        {BC250_LINK_GENERATION,STATUS_GRAPHICS_INVALID_VIDPN,BC250_PATH_PICTURE_KEPT},   /* another source height */
        {BC250_LINK_GENERATION,STATUS_GRAPHICS_INVALID_VIDPN,BC250_PATH_PICTURE_KEPT},   /* another scaling */
        {BC250_LINK_GENERATION,STATUS_GRAPHICS_INVALID_VIDPN,BC250_PATH_PICTURE_KEPT},   /* HDR10 with 8 bits */
        {BC250_LINK_GENERATION,STATUS_GRAPHICS_INVALID_VIDPN,BC250_PATH_PICTURE_KEPT},   /* behind the last target */
        {BC250_LINK_PLAN,STATUS_NOT_SUPPORTED,BC250_PATH_PICTURE_KEPT},                  /* no plan */
        {BC250_LINK_PLAN,STATUS_DEVICE_BUSY,BC250_PATH_PICTURE_KEPT},                 /* no primary transaction */
        {BC250_LINK_SURFACE_CAPTURE,STATUS_IO_DEVICE_ERROR,BC250_PATH_PICTURE_KEPT},
        {BC250_LINK_AUDIO,STATUS_DEVICE_BUSY,BC250_PATH_PICTURE_KEPT},                   /* no clock session */
        {BC250_LINK_AUDIO,STATUS_DEVICE_NOT_READY,BC250_PATH_PICTURE_KEPT},              /* the audio does not stop */
        {BC250_LINK_VISIBILITY,STATUS_IO_DEVICE_ERROR,BC250_PATH_PICTURE_UNKNOWN},       /* the blank of the old mode */
        {BC250_LINK_GENERATION,STATUS_DEVICE_BUSY,BC250_PATH_PICTURE_KEPT},           /* the same, no transaction */
        {BC250_LINK_GENERATION,STATUS_GRAPHICS_INVALID_VIDPN,BC250_PATH_PICTURE_KEPT},   /* a timing that no target has */
        {BC250_LINK_PLAN,STATUS_NOT_SUPPORTED,BC250_PATH_PICTURE_KEPT}};                 /* nothing to recover to */
    unsigned n,end;
    for(end=0;end<2;++end)for(n=0;n<sizeof(answer)/sizeof(answer[0]);++n) {
        BC250_PATH_RESULT r;BC250_TARGET_TIMING t;ULONG width=1920,height=1080,flags=BC250_PATH_ACTIVE,starts,completed;
        const unsigned before=failures;D3DKMDT_VIDPN_PRESENT_PATH_SCALING scaling=D3DKMDT_VPPS_IDENTITY;
        reset(BC250_SINK_HDMI);CHECK(commit()==STATUS_SUCCESS);balanced();starts=audio_starts;completed=link.Completed;
        t=snapshot.Sink.Targets[0];
        if(n<12 || n==15) {t.PixelClockKhz=148510;snapshot.Sink.Targets[1]=t;snapshot.Sink.TargetCount=n==6?1:2;}
        if(n==14)t.PixelClockKhz=148530;
        if(n==15)link.Current.Valid=FALSE;
        device.CommitBlankPending=end && n>=9 && n<=11;     /* a refusal leaves the blank of an earlier commit */
        if(n==0)observed_generation=8;
        if(n==1)device.Mmio=NULL;
        if(n==2)width=1280;
        if(n==3)height=720;
        if(n==4)scaling=3;
        if(n==5)flags|=BC250_PATH_WIRE_HDR10;
        if(n==7)plan_fail=1;
        if(n==8 || n==13)acquire_fail=1;
        if(n==9 || n==12)fail_step=boundary_steps+(n==9?2:1);   /* the plan reads the clocks first */
        if(n==10)psp_wait_fail=1;
        if(n==11)audio_debt=1;
        if(n==12 || n==13)flags|=BC250_PATH_BLANK_UNTIL_PLANE;
        if(end && (n<9 || n>12))continue;     /* these do not hold the primary transaction */
        primary_end_fail=end;link.Step=BC250_LINK_STREAM;link.TrainingCleanup.Recorded=1;memset(&r,0xFF,sizeof(r));
        CHECK(ConnectorLinkCommitResult(&device,&snapshot,&t,width,height,scaling,flags,&r)==(end?STATUS_IO_DEVICE_ERROR:answer[n].status));
        CHECK(r.Status==(end?STATUS_IO_DEVICE_ERROR:answer[n].status) && r.Outcome==BC250_PATH_REFUSED);
        CHECK(r.Picture==(end?BC250_PATH_PICTURE_UNKNOWN:answer[n].picture) && !r.PrimaryPipes && !r.PlanesChanged && r.SinkChanged==(n==0));
        CHECK(link.Failure.Recorded && link.Failure.Step==answer[n].step && link.Failure.Status==answer[n].status);
        CHECK(!memcmp(&device.Connector.FirstFailure,&link.Failure,sizeof(link.Failure)) && !link.TrainingCleanup.Recorded);
        CHECK(logged("failure admission") && !logged("failure original"));
        CHECK(link.Refused==1 && link.Completed==completed && audio_starts==starts && !link.Phase);
        CHECK(link.Active && link.Current.Timing.PixelClockKhz==148500 && device.CommitBlankPending==(end && n>=9 && n<=11) && !otg_blank);
        CHECK(device.ModeActive && device.SourceVisible && device.RuntimePostValid && !link.ClockSession && !link.Owner);
        if(!end)balanced();
        if(failures!=before)printf("  refusal %u, end %u\n",n,end);
    }
    /* No snapshot and no link: the answer has the status too. */
    {BC250_PATH_RESULT r;const BC250_TARGET_TIMING* t=&snapshot.Sink.Targets[0];
    reset(BC250_SINK_HDMI);CHECK(ConnectorLinkCommitResult(&device,NULL,t,1920,1080,D3DKMDT_VPPS_IDENTITY,0,&r)==STATUS_INVALID_PARAMETER);
    CHECK(r.Status==STATUS_INVALID_PARAMETER && r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_KEPT);
    device.ConnectorLink=NULL;CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,1920,1080,D3DKMDT_VPPS_IDENTITY,0,&r)==STATUS_DEVICE_NOT_READY);
    CHECK(r.Status==STATUS_DEVICE_NOT_READY && r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_KEPT && !operation_locks);}
    /* The wire of a detach: a read that fails, and an owner that must still disable an output that is off. */
    {BC250_PATH_RESULT r;
    reset(BC250_SINK_HDMI);link.NeedsDisable=0;policy_read_refused=1;
    CHECK(!NT_SUCCESS(ConnectorLinkCommitResult(&device,&snapshot,NULL,0,0,D3DKMDT_VPPS_IDENTITY,0,&r)) && r.Outcome==BC250_PATH_REFUSED);balanced();
    reset(BC250_SINK_HDMI);tx_enabled=crtc_enabled=0;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,NULL,0,0,D3DKMDT_VPPS_IDENTITY,0,&r)==STATUS_SUCCESS && r.Outcome==BC250_PATH_OFF);
    CHECK(primary_enters==1 && !link.NeedsDisable);balanced();
    device.CommitBlankPending=1;device.SourceVisible=device.ModeActive=TRUE;link.Previous.Valid=TRUE;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,NULL,0,0,D3DKMDT_VPPS_IDENTITY,0,&r)==STATUS_SUCCESS && r.Outcome==BC250_PATH_UNCHANGED);
    CHECK(primary_enters==1 && !device.CommitBlankPending && !device.SourceVisible && !device.ModeActive && !link.Previous.Valid);balanced();}
    /* The depth is a part of the mode: the same timing with 10 bits is not the mode of the link. */
    {BC250_PATH_RESULT r;const BC250_TARGET_TIMING* t=&snapshot.Sink.Targets[0];
    reset(BC250_SINK_HDMI);snapshot.Sink.Info.Hdmi=1;snapshot.Sink.Info.HdmiDc30bit=1;CHECK(commit()==STATUS_SUCCESS);
#if !defined(AMDGPU_WDDM_LAB_FLAVOUR)
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,1920,1080,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE|BC250_PATH_WIRE_10BPC,&r)==STATUS_NOT_SUPPORTED);
    CHECK(r.Outcome==BC250_PATH_REFUSED && link.Failure.Step==BC250_LINK_PLAN);balanced();
#else
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,1920,1080,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE|BC250_PATH_WIRE_10BPC,&r)==STATUS_SUCCESS);
    CHECK(r.Outcome==BC250_PATH_TIMING && device.CommittedWireBpc==10);balanced();
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,1920,1080,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE|BC250_PATH_WIRE_10BPC,&r)==STATUS_SUCCESS);
    CHECK(r.Outcome==BC250_PATH_UNCHANGED);balanced();
#endif
    }
}
/* A change that fails: what the records name, what comes back, and what the next commit may bring back. */
static void commit_recovery(void)
{
    BC250_PATH_RESULT r;BC250_TARGET_TIMING next;unsigned seen,held;
    /* The surface of the old mode: visible or not, and held blank until the first plane or not. */
    for(seen=0;seen<2;++seen)for(held=0;held<2;++held) {
        reset(BC250_SINK_HDMI);CHECK(commit()==STATUS_SUCCESS);
        next=snapshot.Sink.Targets[0];next.PixelClockKhz=148510;snapshot.Sink.Targets[1]=next;snapshot.Sink.TargetCount=2;
        otg_blank=!seen;device.CommitBlankPending=held;device.SourceVisible=(BOOLEAN)(seen || held);fail_step=boundary_steps+12;fault_triggered=0;
        CHECK(ConnectorLinkCommitResult(&device,&snapshot,&next,1920,1080,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)==STATUS_IO_DEVICE_ERROR);
        CHECK(fault_triggered && r.Status==STATUS_IO_DEVICE_ERROR && r.Outcome==BC250_PATH_RECOVERED);balanced();
        CHECK(device.CommitBlankPending==(held && !seen) && output_black==(unsigned)(!held && !seen));
        CHECK(link.Current.Timing.PixelClockKhz==148500 && !link.Failure.Recorded);
        CHECK(device.Connector.FirstFailure.Target.PixelKhz==148510 && device.Connector.FirstRecovery.PreviousTarget.PixelKhz==148500);
        CHECK(device.Connector.FirstRecovery.ReplayAttempted && device.Connector.FirstRecovery.Status==STATUS_SUCCESS);
    }
    /* The end of the primary transaction fails too: the outcome stays that of the link. */
    reset(BC250_SINK_HDMI);CHECK(commit()==STATUS_SUCCESS);
    next=snapshot.Sink.Targets[0];next.PixelClockKhz=148510;snapshot.Sink.Targets[1]=next;snapshot.Sink.TargetCount=2;
    fail_step=boundary_steps+12;primary_end_fail=1;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,&next,1920,1080,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)==STATUS_IO_DEVICE_ERROR);
    CHECK(r.Outcome==BC250_PATH_RECOVERED && r.Picture==BC250_PATH_PICTURE_SYNC_LOST && r.PrimaryPipes==1 && audio_starts==1);
    /* The inherited HDMI state does not go back: the change has begun, and the record names that step. */
    reset(BC250_SINK_HDMI);device.HdmiLinkContext=&inherited_hdmi;hdmi_stop_fail=1;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,&snapshot.Sink.Targets[0],1920,1080,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)==STATUS_DEVICE_DATA_ERROR);
    CHECK(r.Outcome==BC250_PATH_DARK && device.Connector.FirstFailure.Step==BC250_LINK_HDMI_HANDOFF && plane_blank);balanced();
    CHECK(logged("failure original") && logged("failure recovery") && !logged("failure admission"));
    CHECK(device.Connector.FirstRecovery.Failure.Step==BC250_LINK_HDMI_HANDOFF && !device.Connector.FirstRecovery.ReplayAttempted);
    /* A dark link has no mode to bring back, also when its last plan is still in the record. */
    reset(BC250_SINK_HDMI);CHECK(commit()==STATUS_SUCCESS);
    next=snapshot.Sink.Targets[0];next.PixelClockKhz=148510;snapshot.Sink.Targets[1]=next;snapshot.Sink.TargetCount=2;bad_clocks=2;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,&next,1920,1080,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)==STATUS_DEVICE_DATA_ERROR);
    CHECK(r.Outcome==BC250_PATH_DARK && !link.Active);balanced();event_count=0;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,&next,1920,1080,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)==STATUS_DEVICE_DATA_ERROR);
    CHECK(r.Outcome==BC250_PATH_DARK && !link.Previous.Valid && !event_total("capture-surface") && event_total("clocks")==2);balanced();   /* the plan and the new mode */
    bad_clocks=0;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,&next,1920,1080,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)==STATUS_SUCCESS);
    CHECK(r.Outcome==BC250_PATH_TIMING && link.Active && !link.Failure.Recorded);balanced();
    /* The timing of the last mode is in the record of a dark link too. It is not on the wire: the commit sets it again. */
    bad_clocks=2;CHECK(commit()==STATUS_DEVICE_DATA_ERROR && !link.Active && link.Current.Valid);bad_clocks=0;
    CHECK(Bc250TargetTimingEqual(&next,&link.Current.Timing));
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,&next,1920,1080,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)==STATUS_SUCCESS);
    CHECK(r.Outcome==BC250_PATH_TIMING && link.Active);balanced();
    /* The sink goes away inside the change: the old mode does not come back for the next sink. */
    reset(BC250_SINK_HDMI);CHECK(commit()==STATUS_SUCCESS);
    next=snapshot.Sink.Targets[0];next.PixelClockKhz=148510;snapshot.Sink.Targets[1]=next;snapshot.Sink.TargetCount=2;
    cancel_after=boundary_steps+12;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,&next,1920,1080,D3DKMDT_VPPS_IDENTITY,BC250_PATH_ACTIVE,&r)==STATUS_DEVICE_NOT_READY);
    CHECK(observed_generation==8 && r.Outcome==BC250_PATH_DARK && !link.Active);balanced();
    CHECK(!device.Connector.FirstRecovery.ReplayAttempted && logged("recovery unavailable"));
}
static void s4_inactive_dp_stream_blank(void)
{
    /* S4 wake with an inactive link (Active == 0, NeedsDisable == 0) where
     * firmware lit both DP0_DP_VID_STREAM_CNTL and DIG0_DIG_BE_EN_CNTL:
     * DisableOwned must blank DP0 AND issue TX_OFF before Apply stops OTG0
     * regardless of prior NeedsDisable or Protocol, for both DP and HDMI
     * commits, empty-topology commits (Timing == NULL), and physical disable. */
    unsigned prevProto[2]={BC250_LINK_DP,BC250_LINK_HDMI};
    unsigned targetKind[2]={BC250_SINK_DP,BC250_SINK_HDMI};
    unsigned i,j,enters;
    BC250_PATH_RESULT r;
    for(i=0;i<2;++i)for(j=0;j<2;++j) {
        reset(targetKind[j]);
        link.Active=0;link.NeedsDisable=0;link.Protocol=prevProto[i];
        hw_dig_mode=prevProto[i];dp_stream_active=1;tx_enabled=1;event_count=0;
        CHECK(commit()==STATUS_SUCCESS);balanced();
        CHECK(link.Active && tx_enabled);
        if(targetKind[j]==BC250_SINK_DP)CHECK(dp_stream_active);
        else CHECK(!dp_stream_active);
        before("dp-blank","otg-off");
        before("tx-off","otg-off");
        if(targetKind[j]==BC250_SINK_DP)before("otg-off","dp-program");
    }
    /* Empty-topology commit (Timing == NULL) after S4 wake with firmware-lit
     * hardware must run DisableOwned to silence DP0 and DIG0, then a second
     * Timing == NULL once hardware is off stays a zero-write UNCHANGED no-op. */
    reset(BC250_SINK_DP);
    link.Active=0;link.NeedsDisable=0;link.Protocol=BC250_LINK_HDMI;
    hw_dig_mode=BC250_LINK_DP;dp_stream_active=1;tx_enabled=1;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,NULL,0,0,D3DKMDT_VPPS_IDENTITY,0,&r)==STATUS_SUCCESS);
    balanced();
    CHECK(r.Outcome==BC250_PATH_OFF && !link.Active && !dp_stream_active && !tx_enabled);
    enters=primary_enters;
    CHECK(ConnectorLinkCommitResult(&device,&snapshot,NULL,0,0,D3DKMDT_VPPS_IDENTITY,0,&r)==STATUS_SUCCESS);
    balanced();
    CHECK(r.Outcome==BC250_PATH_UNCHANGED && primary_enters==enters);
    /* Physical disable on an inactive link also clears firmware-lit DP0 + DIG0. */
    reset(BC250_SINK_DP);
    link.Active=0;link.NeedsDisable=0;link.Protocol=BC250_LINK_HDMI;
    hw_dig_mode=BC250_LINK_DP;dp_stream_active=1;tx_enabled=1;
    CHECK(ConnectorLinkDisable(&device,7)==STATUS_SUCCESS);balanced();
    CHECK(!link.Active && !dp_stream_active && !tx_enabled);
}
static void hdr10_lifecycle(void)
{
    BC250_PATH_RESULT r;
    BC250_HDR10_METADATA meta;
    ULONG pLim = 99u, rLim = 99u;
    memset(&meta, 0, sizeof(meta));
    meta.RedPrimaryX = 35400u; meta.MaxMasteringLuminance = 1000u; meta.MaxContentLightLevel = 400u;

    /* 1. Release flavour refuses 10-bit/HDR10 wire requests & live metadata; lab flavour admits full lifecycle. */
    reset(BC250_SINK_DP);
    snapshot.Sink.Dpcd[0] = 0x14u; snapshot.Sink.Dpcd[1] = 20u; snapshot.Sink.Dpcd[2] = 4u;
    snapshot.Sink.Info.HasColorimetry = 1; snapshot.Sink.Info.ColorimetryFlags = BC250_EDID_COLOR_BT2020_RGB;
    snapshot.Sink.Info.HasHdrStatic = 1; snapshot.Sink.Info.HdrEotf = BC250_EDID_HDR_EOTF_PQ;
    snapshot.Sink.Info.HdrStaticDescriptors = BC250_EDID_HDR_SM_TYPE1;
    snapshot.Sink.ExtCaps.VscSdpColorimetry = 1u;
    snapshot.Sink.Targets[0].Flags = 0x1Eu;
    link.PixelLimitKhz = 500000u; link.RateLimit = 20u;
    ConnectorLinkGetLimits(&device, &pLim, &rLim);
    CHECK(pLim == 500000u && rLim == 20u);
    link.PixelLimitKhz = 0u; link.RateLimit = 0u;

#if !defined(AMDGPU_WDDM_LAB_FLAVOUR)
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &snapshot.Sink.Targets[0], 1920, 1080,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_WIRE_10BPC | BC250_PATH_WIRE_HDR10, &r) == STATUS_NOT_SUPPORTED);
    CHECK(ConnectorLinkUpdateHdrMeta(&device, 7u, TRUE, &meta) == STATUS_NOT_SUPPORTED);
    CHECK(dp_info_writes == 0u && dp_info_stops == 0u && hdmi_hdr_updates == 0u);
#else
    /* DP 10-bit HDR10 commit -> verifies DpInfoUpdateLocked sets io.Stall & io.BudgetUs >= 1000 and holds DpAudio.Lock. */
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &snapshot.Sink.Targets[0], 1920, 1080,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_WIRE_10BPC | BC250_PATH_WIRE_HDR10, &r) == STATUS_SUCCESS);
    balanced();
    CHECK(device.CommittedWireBpc == 10 && device.CommittedHdr10 == 1);
    CHECK(link.UsedHdr10 && link.UsedDpHdrPackets && dp_info_writes == 2u && dp_info_stops == 0u);
    /* HDR10 is a part of the mode: the same timing and depth without it is a change, and back again. */
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &snapshot.Sink.Targets[0], 1920, 1080,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_WIRE_10BPC, &r) == STATUS_SUCCESS);
    CHECK(r.Outcome == BC250_PATH_TIMING && device.CommittedWireBpc == 10 && !device.CommittedHdr10 && dp_info_writes == 2u);
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &snapshot.Sink.Targets[0], 1920, 1080,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_WIRE_10BPC | BC250_PATH_WIRE_HDR10, &r) == STATUS_SUCCESS);
    CHECK(r.Outcome == BC250_PATH_TIMING && device.CommittedHdr10 == 1); balanced();
    dp_info_writes = 2u; dp_info_stops = 0u;
    /* Live metadata update (HDR10 data, then revert to NONE) on active DP HDR10 link. */
    CHECK(ConnectorLinkUpdateHdrMeta(&device, 7u, TRUE, &meta) == STATUS_SUCCESS);
    CHECK(link.HdrMetaValid && link.HdrMeta.MaxMasteringLuminance == 1000u && dp_info_writes == 4u);
    CHECK(ConnectorLinkUpdateHdrMeta(&device, 7u, FALSE, NULL) == STATUS_SUCCESS);
    CHECK(!link.HdrMetaValid && dp_info_writes == 6u);
    /* Handoff from active HDR10 must downgrade to 8-bit SDR for BasicDisplay.sys (M5). */
    {
        BC250_LINK_HANDOFF handoff;
        CHECK(ConnectorLinkHandoff(&device, &handoff) == STATUS_SUCCESS);
        balanced();
        CHECK(handoff.Action == BC250_LINK_HANDOFF_ACTIVE);
    }
    CHECK(device.CommittedWireBpc == 8 && device.CommittedHdr10 == 0 && !link.UsedDpHdrPackets);
    CHECK(dp_info_stops >= 2u);

    /* HDMI 10-bit HDR10 commit -> never touches DP GSP packets (S2), holds DpAudio.Lock on live DRM update,
     * and rolls back with active 10-bit symbol clock (185625 kHz) on post-TX_ENABLE failure (M3). */
    reset(BC250_SINK_HDMI);
    snapshot.Sink.MaxPixelClockKhz = 300000ul;
    snapshot.Sink.Info.Hdmi = 1; snapshot.Sink.Info.HdmiDc30bit = 1;
    snapshot.Sink.Info.HasColorimetry = 1; snapshot.Sink.Info.ColorimetryFlags = BC250_EDID_COLOR_BT2020_RGB;
    snapshot.Sink.Info.HasHdrStatic = 1; snapshot.Sink.Info.HdrEotf = BC250_EDID_HDR_EOTF_PQ;
    snapshot.Sink.Info.HdrStaticDescriptors = BC250_EDID_HDR_SM_TYPE1;
    snapshot.Sink.Targets[0].Flags = 0x1Eu;
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &snapshot.Sink.Targets[0], 1920, 1080,
        D3DKMDT_VPPS_IDENTITY, 0u, &r) == STATUS_SUCCESS);
    balanced();
    CHECK(last_tx_on_khz == 148500u && device.CommittedWireBpc == 8 && device.CommittedHdr10 == 0);
    /* Sweep failure steps during 8-bit -> 10-bit HDMI transition: whenever TX_ENABLE fired at 185625 kHz
     * and a later step failed, rollback TX_OFF must use 185625 kHz (the active 10-bit TX clock, M3). */
    {
        unsigned stepIdx, sawRollback10 = 0u;
        for (stepIdx = 1u; stepIdx <= 35u; ++stepIdx) {
            reset(BC250_SINK_HDMI);
            snapshot.Sink.MaxPixelClockKhz = 300000ul;
            snapshot.Sink.Info.Hdmi = 1; snapshot.Sink.Info.HdmiDc30bit = 1;
            snapshot.Sink.Info.HasColorimetry = 1; snapshot.Sink.Info.ColorimetryFlags = BC250_EDID_COLOR_BT2020_RGB;
            snapshot.Sink.Info.HasHdrStatic = 1; snapshot.Sink.Info.HdrEotf = BC250_EDID_HDR_EOTF_PQ;
            snapshot.Sink.Info.HdrStaticDescriptors = BC250_EDID_HDR_SM_TYPE1;
            snapshot.Sink.Targets[0].Flags = 0x1Eu;
            CHECK(ConnectorLinkCommitResult(&device, &snapshot, &snapshot.Sink.Targets[0], 1920, 1080,
                D3DKMDT_VPPS_IDENTITY, 0u, &r) == STATUS_SUCCESS);
            boundary_steps = 0u; event_count = 0u; tx_off_khz = 0u; last_tx_on_khz = 0u;
            fail_step = stepIdx; fault_triggered = 0;
            if (!NT_SUCCESS(ConnectorLinkCommitResult(&device, &snapshot, &snapshot.Sink.Targets[0], 1920, 1080,
                D3DKMDT_VPPS_IDENTITY, BC250_PATH_WIRE_10BPC | BC250_PATH_WIRE_HDR10, &r))) {
                balanced();
                if (tx_off_khz == 185625u) sawRollback10 = 1u;
                CHECK(dp_info_writes == 0u && dp_info_stops == 0u);
            }
            fail_step = 0u;
        }
        CHECK(sawRollback10 == 1u);
    }
    /* Succeeding HDMI 10-bit HDR10 commit + live HDMI DRM metadata update + disable. */
    reset(BC250_SINK_HDMI);
    snapshot.Sink.MaxPixelClockKhz = 300000ul;
    snapshot.Sink.Info.Hdmi = 1; snapshot.Sink.Info.HdmiDc30bit = 1;
    snapshot.Sink.Info.HasColorimetry = 1; snapshot.Sink.Info.ColorimetryFlags = BC250_EDID_COLOR_BT2020_RGB;
    snapshot.Sink.Info.HasHdrStatic = 1; snapshot.Sink.Info.HdrEotf = BC250_EDID_HDR_EOTF_PQ;
    snapshot.Sink.Info.HdrStaticDescriptors = BC250_EDID_HDR_SM_TYPE1;
    snapshot.Sink.Targets[0].Flags = 0x1Eu;
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &snapshot.Sink.Targets[0], 1920, 1080,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_WIRE_10BPC | BC250_PATH_WIRE_HDR10, &r) == STATUS_SUCCESS);
    balanced();
    CHECK(last_tx_on_khz == 185625u && device.CommittedWireBpc == 10 && device.CommittedHdr10 == 1);
    CHECK(ConnectorLinkUpdateHdrMeta(&device, 7u, TRUE, &meta) == STATUS_SUCCESS);
    CHECK(hdmi_hdr_updates == 1u && dp_info_writes == 0u && dp_info_stops == 0u);
    CHECK(ConnectorLinkDisable(&device, 7u) == STATUS_SUCCESS);
    balanced();
    CHECK(tx_off_khz == 185625u && dp_info_stops == 0u && device.CommittedWireBpc == 8 && device.CommittedHdr10 == 0);
#endif
}

/* DP FreeSync + Adaptive-Sync SDP sink (40..144 Hz sink driven at 1080p60: mode clamps max to 60 Hz). */
static void vrr_dp_sink(void)
{
    reset(BC250_SINK_DP);
    snapshot.Sink.Info.Reason = BC250_EDID_OK;
    snapshot.Sink.ExtCaps.IgnoreMsaTiming = 1;
    snapshot.Sink.ExtCaps.AdaptiveSyncSdp = 1;
    snapshot.Sink.Info.HasFreeSync = 1;
    snapshot.Sink.Info.FreeSyncVersion = 2;
    snapshot.Sink.Info.FreeSyncMinHz = 40ul;
    snapshot.Sink.Info.FreeSyncMaxHz = 144ul;
}

static void vrr_lifecycle(void)
{
    BC250_PATH_RESULT r;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    BC250_LINK_HANDOFF h;
#endif

    vrr_dp_sink();
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &snapshot.Sink.Targets[0], 1920, 1080,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_ACTIVE, &r) == STATUS_SUCCESS);
    balanced();
#if !defined(AMDGPU_WDDM_LAB_FLAVOUR)
    /* Release flavour: VRR gate is WITNESS -> zero DRR/VRR programming. */
    CHECK(device.CommittedVrrActive == 0 && optc_drr_sets == 0u && dp_msa_ignore_writes == 0u);
    CHECK(ConnectorLinkUpdateVrrState(&device, 7u, BC250_VRR_STATE_ACTIVE_VARIABLE, 0u) == STATUS_NOT_SUPPORTED);
#else
    CHECK(device.CommittedVrrActive == 1 && optc_drr_sets == 1u && dp_msa_ignore_writes == 1u && dp_msa_ignore_last == 1);
    CHECK(device.CommittedVrrMinVTotal >= 1125 && device.CommittedVrrMaxVTotal > device.CommittedVrrMinVTotal);
    /* During INACTIVE, DP FreeSync SPD is sent (GSP2) while Adaptive-Sync SDP (GSP5) is stopped. */
    CHECK(dp_info_writes >= 1u && dp_info_stops >= 1u);
    CHECK(ConnectorLinkUpdateVrrState(&device, 7u, BC250_VRR_STATE_ACTIVE_VARIABLE, 0u) == STATUS_SUCCESS);
    CHECK(dp_info_writes >= 3u); /* SPD + Adaptive-Sync SDP both written when active */
    CHECK(ConnectorLinkUpdateVrrState(&device, 7u, BC250_VRR_STATE_ACTIVE_FIXED, 50u) == STATUS_SUCCESS);
    /* Handoff must disarm VRR (DRR off, DPCD 0x0107 cleared, DP VRR packets stopped) under WddmPrimaryExclusiveBeginClaim. */
    CHECK(ConnectorLinkHandoff(&device, &h) == STATUS_SUCCESS);
    balanced();
    CHECK(device.CommittedVrrActive == 0 && optc_drr_disables == 1u && dp_msa_ignore_last == 0);
    CHECK(!dp_info_armed);

    /* A packet write that fails can leave its packet on. The mode still comes up, and the disable stops the packet. */
    vrr_dp_sink();
    dp_info_fail_write = 1u;
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &snapshot.Sink.Targets[0], 1920, 1080,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_ACTIVE, &r) == STATUS_SUCCESS);
    balanced();
    CHECK(device.CommittedVrrActive == 1 && dp_info_armed);
    CHECK(ConnectorLinkDisable(&device, 7u) == STATUS_SUCCESS);
    balanced();
    CHECK(device.CommittedVrrActive == 0 && !dp_info_armed);

    /* HDMI 2.1 VTEM sink: commit arms DRR + VTEM slot 6, live update succeeds under DpAudio.Lock, disable disarms. */
    reset(BC250_SINK_HDMI);
    snapshot.Sink.Info.Reason = BC250_EDID_OK;
    snapshot.Sink.Info.Hdmi = 1;
    snapshot.Sink.Info.HasHfVsdb = 1;
    snapshot.Sink.Info.HfVrrMinHz = 48ul;
    snapshot.Sink.Info.HfVrrMaxHz = 60ul;
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &snapshot.Sink.Targets[0], 1920, 1080,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_ACTIVE, &r) == STATUS_SUCCESS);
    balanced();
    CHECK(device.CommittedVrrActive == 1 && optc_drr_sets == 1u && hdmi_vrr_updates == 1u);
    CHECK(ConnectorLinkUpdateVrrState(&device, 7u, BC250_VRR_STATE_ACTIVE_VARIABLE, 0u) == STATUS_SUCCESS);
    CHECK(hdmi_vrr_updates == 2u);
    CHECK(ConnectorLinkDisable(&device, 7u) == STATUS_SUCCESS);
    balanced();
    CHECK(device.CommittedVrrActive == 0 && optc_drr_disables == 1u);
#endif
}

/* The driver starts on a picture that the firmware or an earlier start of it left. When that picture has the wanted
 * timing, a commit keeps it and writes nothing, so it has no variable refresh. Measured on unit A on 2026-12-23: two
 * starts on the same monitor and mode, and only the one that measured another pixel clock (228820 kHz and not the
 * 228800 kHz of the EDID) made a mode set and armed the range. A mode with a range gets one full mode set. */
static void adopted_picture_vrr(void)
{
    static const unsigned kinds[]={BC250_SINK_HDMI,BC250_SINK_DP};
    static const ULONG flags[]={BC250_PATH_ACTIVE,BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED};
    unsigned kind,flag,range;
    for(kind=0;kind<2;++kind)for(flag=0;flag<2;++flag)for(range=0;range<2;++range) {
        BC250_PATH_RESULT r;
        const BC250_TARGET_TIMING* t=&snapshot.Sink.Targets[0];
        reset(kinds[kind]);
        snapshot.Sink.Info.Reason=BC250_EDID_OK;snapshot.Sink.Info.Hdmi=kinds[kind]==BC250_SINK_HDMI;
        snapshot.Sink.ExtCaps.IgnoreMsaTiming=1;
        if(range) {
            snapshot.Sink.Info.HasFreeSync=1;snapshot.Sink.Info.FreeSyncVersion=1;
            snapshot.Sink.Info.FreeSyncMinHz=48ul;snapshot.Sink.Info.FreeSyncMaxHz=100ul;
        }
        link.Active=TRUE;link.Current.Valid=TRUE;link.Current.Inherited=TRUE;link.Current.Timing=*t;
        CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,flags[flag],&r)==STATUS_SUCCESS);
        balanced();
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        if(range) {
            CHECK(r.Outcome==BC250_PATH_TIMING && r.Picture==BC250_PATH_PICTURE_SYNC_LOST && r.PrimaryPipes==1);
            CHECK(!link.Current.Inherited && device.CommittedVrrActive==1 && optc_drr_sets==1u && audio_starts==1u);
            /* One time only: the picture is ours now, and the next commit of the same mode writes nothing. */
            const unsigned before=boundary_steps;
            CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,flags[flag],&r)==STATUS_SUCCESS);
            CHECK(r.Outcome==BC250_PATH_UNCHANGED && r.Picture==BC250_PATH_PICTURE_KEPT && boundary_steps==before);
            CHECK(device.CommittedVrrActive==1 && optc_drr_sets==1u);balanced();
            continue;
        }
#endif
        /* No range, or a flavour that does not offer variable refresh: the picture stays as it is. */
        CHECK(r.Outcome==((flags[flag]&BC250_PATH_PRESERVE_INHERITED)?BC250_PATH_INHERITED:BC250_PATH_UNCHANGED));
        CHECK(r.Picture==BC250_PATH_PICTURE_KEPT && !primary_enters && !audio_starts);
        CHECK(link.Current.Inherited && !device.CommittedVrrActive && !optc_drr_sets);
    }
}

/* The start takes over the sound of a running HDMI link only when the firmware left it in DVI mode. After an earlier
 * start of the driver the link is in HDMI mode, the takeover refuses, and a commit that keeps the picture starts no
 * sound: on unit A the monitor was silent for 200 s, until the first mode change (2026-12-23). */
static void adopted_picture_sound(void)
{
    static const unsigned kinds[]={BC250_SINK_HDMI,BC250_SINK_DP};
    static const ULONG flags[]={BC250_PATH_ACTIVE,BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED};
    unsigned kind,flag,untried;
    for(kind=0;kind<2;++kind)for(flag=0;flag<2;++flag)for(untried=0;untried<2;++untried) {
        BC250_PATH_RESULT r;
        const BC250_TARGET_TIMING* t=&snapshot.Sink.Targets[0];
        reset(kinds[kind]);audio_untried=untried;
        link.Active=TRUE;link.Current.Valid=TRUE;link.Current.Inherited=TRUE;link.Current.Timing=*t;
        CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,flags[flag],&r)==STATUS_SUCCESS);
        balanced();
        if(untried && kinds[kind]==BC250_SINK_HDMI) {
            unsigned before=boundary_steps;
            CHECK(r.Outcome==BC250_PATH_TIMING && r.Picture==BC250_PATH_PICTURE_SYNC_LOST && r.PrimaryPipes==1);
            CHECK(!link.Current.Inherited && audio_starts==1u);
            CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,flags[flag],&r)==STATUS_SUCCESS);
            CHECK(r.Outcome==BC250_PATH_UNCHANGED && boundary_steps==before && audio_starts==1u);balanced();
        } else {
            CHECK(r.Outcome==((flags[flag]&BC250_PATH_PRESERVE_INHERITED)?BC250_PATH_INHERITED:BC250_PATH_UNCHANGED));
            CHECK(r.Picture==BC250_PATH_PICTURE_KEPT && link.Current.Inherited && !primary_enters && !audio_starts);
        }
        /* A picture that this start set itself is not set again for the sound: one try, no loop. */
        audio_untried=1;link.Current.Inherited=FALSE;link.Current.Timing=*t;
        {unsigned before=boundary_steps;
        CHECK(ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,flags[flag],&r)==STATUS_SUCCESS);
        CHECK(r.Outcome==BC250_PATH_UNCHANGED && boundary_steps==before);balanced();}
    }
}

/* A kept picture that lacks its sound or its variable refresh gets one mode set. That mode set is an offer of the
 * driver and not the request. When it fails and the old picture runs, the commit answers as it did without the offer.
 * Audit of 2026-12-23: a refusal went to Windows as a failed commit, and a picture that came back was set again by
 * each later commit. */
static const ULONG kept_flags[]={BC250_PATH_ACTIVE,BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED,
    BC250_PATH_ACTIVE|BC250_PATH_BLANK_UNTIL_PLANE,
    BC250_PATH_ACTIVE|BC250_PATH_PRESERVE_INHERITED|BC250_PATH_BLANK_UNTIL_PLANE};
/* HDMI lacks the sound in both flavours. DP lacks variable refresh, which only the lab flavour offers. */
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
#define LACKING_FIRST BC250_SINK_DP
#else
#define LACKING_FIRST BC250_SINK_HDMI
#endif
static void prepare_lacking(unsigned kind)
{
    reset(kind);snapshot.Sink.Info.Reason=BC250_EDID_OK;snapshot.Sink.Info.Hdmi=kind==BC250_SINK_HDMI;
    if(kind==BC250_SINK_DP) {
        snapshot.Sink.ExtCaps.IgnoreMsaTiming=1;
        snapshot.Sink.Info.HasFreeSync=1;snapshot.Sink.Info.FreeSyncVersion=1;
        snapshot.Sink.Info.FreeSyncMinHz=48ul;snapshot.Sink.Info.FreeSyncMaxHz=100ul;
    }
    adopt_running(kind);audio_untried=kind==BC250_SINK_HDMI;
    CHECK(Bc250TargetTimingEqual(&snapshot.Sink.Targets[0],&link.Current.Timing));
}
static NTSTATUS commit_flags(ULONG flags,BC250_PATH_RESULT* r)
{
    const BC250_TARGET_TIMING* t=&snapshot.Sink.Targets[0];
    return ConnectorLinkCommitResult(&device,&snapshot,t,t->HActive,t->VActive,D3DKMDT_VPPS_IDENTITY,flags,r);
}
/* The answer of a commit that keeps the picture, and the state of the link after it. */
static void kept_answer(ULONG flags,const BC250_PATH_RESULT* r)
{
    if(flags&BC250_PATH_PRESERVE_INHERITED)
        CHECK(r->Outcome==BC250_PATH_INHERITED && r->Picture==BC250_PATH_PICTURE_KEPT && !device.CommitBlankPending);
    else if(flags&BC250_PATH_BLANK_UNTIL_PLANE)
        CHECK(r->Outcome==BC250_PATH_PLANE_PLAN && r->Picture==BC250_PATH_PICTURE_DRIVER && device.CommitBlankPending==1 && otg_blank);
    else CHECK(r->Outcome==BC250_PATH_UNCHANGED && r->Picture==BC250_PATH_PICTURE_KEPT && !device.CommitBlankPending);
    CHECK(r->Status==STATUS_SUCCESS && r->Owner==BC250_PATH_OWNER_CONNECTOR && r->PrimaryPipes==1);
}
static void old_picture_runs(void)
{
    CHECK(link.Active && link.Current.Valid && link.Current.Inherited && tx_enabled && crtc_enabled);
    CHECK(Bc250TargetTimingEqual(&link.Current.Timing,&inherited_timing));
}
enum { REFUSE_PLAN,REFUSE_STATE,REFUSE_CLOCKS,REFUSE_CAPTURE,REFUSE_SESSION,REFUSE_AUDIO,REFUSE_WRITER,REFUSE_FAULT,REFUSE_LATE,REFUSE_COUNT };
static void refuse(unsigned cause)
{
    plan_fail=cause==REFUSE_PLAN;save_fail=cause==REFUSE_STATE;psp_wait_fail=cause==REFUSE_SESSION;
    audio_debt=cause==REFUSE_AUDIO;fault_blank=cause==REFUSE_FAULT;acquire_fail=fault_blank || cause==REFUSE_WRITER;
    fail_step=cause==REFUSE_CLOCKS?1u:cause==REFUSE_CAPTURE?2u:0u;timeout_step=cause==REFUSE_LATE?2u:0u;
}
/* One request is one attempt with one result and one line in the log, also when a second pass answers it. */
static void one_request(NTSTATUS status)
{
    CHECK(link.Attempts==1u && link.Completed==(NT_SUCCESS(status)?1u:0u) && link.Refused==(NT_SUCCESS(status)?0u:1u));
    CHECK(log_lines("connector-link: commit generation")==1u);
}
/* The line that the second pass writes. Without it, one pass answered. */
static unsigned second_pass(void) { return log_lines("connector-link: the kept picture stays"); }
static void replacement_refused(void)
{
    unsigned kind,flag,cause,begin=checks,bad=failures;
    for(kind=LACKING_FIRST;kind<=BC250_SINK_HDMI;++kind)for(flag=0;flag<4;++flag)for(cause=0;cause<REFUSE_COUNT;++cause) {
        const ULONG flags=kept_flags[flag];
        /* A writer can fail after a bridge timeout has already blanked the plane. */
        const int busy=cause==REFUSE_FAULT;
        const int blankRefused=cause==REFUSE_WRITER && (flags & BC250_PATH_BLANK_UNTIL_PLANE) &&
            !(flags & BC250_PATH_PRESERVE_INHERITED);
        const int debt=cause==REFUSE_AUDIO;
        BC250_PATH_RESULT r;NTSTATUS status;
        prepare_lacking(kind);refuse(cause);plane_blank=0;
        status=commit_flags(flags,&r);balanced();one_request(status);CHECK(second_pass()==(busy || debt?0u:1u));
        CHECK(plane_blank==(cause==REFUSE_FAULT?1u:0u));
        if(cause==REFUSE_CAPTURE)CHECK(event_index("capture-surface",0)==1);
        CHECK(!apply_count && !audio_starts);old_picture_runs();
        if(busy) {
            CHECK(status==STATUS_DEVICE_BUSY && r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_UNKNOWN);
        } else if(blankRefused) {
            CHECK(status==STATUS_DEVICE_BUSY && r.Outcome==BC250_PATH_REFUSED && !r.PrimaryPipes);
            CHECK(r.Picture==BC250_PATH_PICTURE_KEPT && !device.CommitBlankPending);
        } else if(debt) {
            CHECK(status==STATUS_DEVICE_NOT_READY && r.Outcome==BC250_PATH_REFUSED && audio_stops==1 && audio_debt);
        } else {
            CHECK(status==STATUS_SUCCESS && !link.Failure.Recorded);kept_answer(flags,&r);
        }
        CHECK(link.KeptOffers==(NT_SUCCESS(status)?1u:0u));
        CHECK(device.Connector.FirstFailure.Recorded==(busy || debt || blankRefused?1u:0u) && !device.Connector.FirstRecovery.Recorded);
        /* Only retry a refusal that left the hardware alone. */
        if(busy || debt || blankRefused)continue;
        refuse(REFUSE_COUNT);
        CHECK(commit_flags(flags,&r)==STATUS_SUCCESS);balanced();
        CHECK(r.Outcome==BC250_PATH_TIMING && r.Picture==BC250_PATH_PICTURE_SYNC_LOST && r.PrimaryPipes==1);
        CHECK(link.Active && !link.Current.Inherited && apply_count==1u && audio_starts==1u);
    }
    printf("replacement refused: %u checks, %u failures\n",checks-begin,failures-bad);
}
static void replacement_rolled_back(void)
{
    unsigned kind,flag,late,n,total,begin=checks,bad=failures;
    /* late: the step does not fail, but it uses up the time of the mode set. */
    for(kind=LACKING_FIRST;kind<=BC250_SINK_HDMI;++kind)for(flag=0;flag<4;++flag)for(late=0;late<2;++late) {
        const ULONG flags=kept_flags[flag];
        BC250_PATH_RESULT r;unsigned back=0;
        prepare_lacking(kind);CHECK(commit_flags(flags,&r)==STATUS_SUCCESS && r.Outcome==BC250_PATH_TIMING);balanced();
        total=boundary_steps;CHECK(total>8u);
        for(n=3;n<=total;++n) {
            unsigned applied,starts;
            prepare_lacking(kind);if(late)timeout_step=n;else fail_step=n;
            CHECK(commit_flags(flags,&r)==STATUS_SUCCESS && fault_triggered);balanced();one_request(STATUS_SUCCESS);
            CHECK(second_pass()==(link.Current.Inherited?1u:0u));
            CHECK(link.KeptOffers==second_pass());
            /* The wire lost its sync in both cases: the mode set succeeded, or the old mode was set again. */
            CHECK(r.Outcome==BC250_PATH_TIMING && r.Picture==BC250_PATH_PICTURE_SYNC_LOST && r.PrimaryPipes==1);
            CHECK(r.Status==STATUS_SUCCESS && link.Active && tx_enabled && crtc_enabled);
            if(!link.Current.Inherited)continue;    /* a step of the variable refresh may fail: the mode is set without it */
            ++back;old_picture_runs();CHECK(audio_starts==1u && !link.Failure.Recorded);
            CHECK(!device.Connector.FirstFailure.Recorded && !device.Connector.FirstRecovery.Recorded);
            /* One mode set for each picture, also when the sound is still missing after it. */
            applied=apply_count;starts=audio_starts;audio_untried=kind==BC250_SINK_HDMI;fail_step=timeout_step=0;device.CommitBlankPending=0;
            CHECK(commit_flags(flags,&r)==STATUS_SUCCESS);balanced();kept_answer(flags,&r);old_picture_runs();
            CHECK(apply_count==applied && audio_starts==starts);
            /* A request for another mode is not bound by that: it gets its mode set. */
            snapshot.Sink.Targets[0].PixelClockKhz=150000;
            CHECK(commit_flags(flags,&r)==STATUS_SUCCESS && r.Outcome==BC250_PATH_TIMING && !link.Current.Inherited);balanced();
        }
        CHECK(kind==BC250_SINK_HDMI?back==total-2u:back>8u);
    }
    printf("replacement rolled back: %u checks, %u failures\n",checks-begin,failures-bad);
}
static void replacement_retry_lost(void)
{
    unsigned kind,flag,loss,replay,begin=checks,bad=failures;
    for(kind=LACKING_FIRST;kind<=BC250_SINK_HDMI;++kind)for(flag=0;flag<4;++flag)
    for(loss=1;loss<=2;++loss)for(replay=0;replay<2;++replay) {
        BC250_PATH_RESULT r;
        prepare_lacking(kind);
        if(replay)fail_step=8;
        else refuse(REFUSE_CAPTURE);
        lose_at_retry=loss;
        CHECK(commit_flags(kept_flags[flag],&r)==STATUS_RETRY);
        balanced();one_request(r.Status);
        CHECK(!lose_at_retry && second_pass()==1u);
        CHECK(r.Status==STATUS_RETRY && r.SinkChanged==(loss==1u));
        CHECK(r.Outcome==BC250_PATH_REFUSED && !r.PrimaryPipes);
        CHECK(r.Picture==(replay?BC250_PATH_PICTURE_UNKNOWN:BC250_PATH_PICTURE_KEPT));
        CHECK(link.Failure.Recorded && link.Failure.Status==STATUS_RETRY && link.Failure.Step==BC250_LINK_GENERATION);
        CHECK(device.Connector.FirstFailure.Recorded && device.Connector.FirstRecovery.Recorded==replay);
        if(replay) {
            const BC250_CONNECTOR_RECOVERY_DIAG* saved=&device.Connector.FirstRecovery;
            CHECK(saved->ReplayAttempted && saved->Status==STATUS_SUCCESS && saved->Original.Recorded);
            CHECK(saved->PreviousTarget.Recorded && saved->Failure.Recorded && saved->Failure.Status==STATUS_RETRY);
        }
        CHECK(!device.CommitBlankPending);
        CHECK(!audio_starts);
    }
    printf("replacement retry lost: %u checks, %u failures\n",checks-begin,failures-bad);
}
static void replacement_blank_failure(void)
{
    unsigned kind,loss,begin=checks,bad=failures;
    for(kind=LACKING_FIRST;kind<=BC250_SINK_HDMI;++kind)for(loss=3;loss<=5;++loss) {
        BC250_PATH_RESULT r;
        const BC250_CONNECTOR_RECOVERY_DIAG* saved=&device.Connector.FirstRecovery;
        prepare_lacking(kind);fail_step=8;lose_at_retry=loss;
        CHECK(commit_flags(kept_flags[2],&r)==(loss==4?STATUS_IO_DEVICE_ERROR:STATUS_DEVICE_BUSY));
        one_request(r.Status);
        CHECK(!lose_at_retry && second_pass()==1u && !link.KeptOffers && link.Current.Inherited);
        CHECK(device.Connector.FirstFailure.Recorded && saved->Recorded && saved->Original.Recorded);
        CHECK(saved->ReplayAttempted && saved->Status==STATUS_SUCCESS && saved->PreviousTarget.Recorded);
        CHECK(saved->Failure.Recorded && saved->Failure.Status==r.Status);
        if(loss==4) {
            CHECK(r.Outcome==BC250_PATH_INCOMPLETE && device.CommitBlankPending && !audio_starts);
            CHECK(primary_locks==1 && primary_enters==primary_exits+1);
            primary_locks=0;primary_exits=primary_enters;
        } else if(loss==3) {
            CHECK(r.Outcome==BC250_PATH_RECOVERED && r.Picture==BC250_PATH_PICTURE_SYNC_LOST && r.PrimaryPipes==1);
            CHECK(audio_starts==1u && !device.CommitBlankPending);
            old_picture_runs();
        } else {
            CHECK(r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_UNKNOWN && !r.PrimaryPipes);
            CHECK(!audio_starts && !device.CommitBlankPending);
        }
        balanced();
    }
    printf("replacement blank failure: %u checks, %u failures\n",checks-begin,failures-bad);
}
static void replacement_not_kept(void)
{
    unsigned kind,flag,n,total,begin=checks,bad=failures;
    for(kind=LACKING_FIRST;kind<=BC250_SINK_HDMI;++kind)for(flag=0;flag<4;++flag) {
        const ULONG flags=kept_flags[flag];
        BC250_PATH_RESULT r;
        prepare_lacking(kind);CHECK(commit_flags(flags,&r)==STATUS_SUCCESS);total=boundary_steps;
        /* The monitor goes away or the registers go away in the mode set: a failure, and no second pass. */
        for(n=1;n<=total;++n) {
            unsigned mode;
            for(mode=0;mode<2;++mode) {
                prepare_lacking(kind);if(mode)power_step=n;else cancel_step=n;
                CHECK(!NT_SUCCESS(commit_flags(flags,&r)) && fault_triggered && !second_pass());balanced();
                one_request(r.Status);CHECK(!NT_SUCCESS(r.Status) && r.Outcome==(n<3u?BC250_PATH_REFUSED:BC250_PATH_DARK));
                CHECK(device.Connector.FirstFailure.Recorded==1u);
                if(n>=3u) CHECK(device.Connector.FirstRecovery.Recorded==1u);
            }
        }
        /* The writer does not end: the failure goes to the caller, and no second pass runs over it. */
        prepare_lacking(kind);audio_debt=1;primary_end_fail=1;
        CHECK(commit_flags(flags,&r)==STATUS_IO_DEVICE_ERROR && !second_pass());one_request(r.Status);
        CHECK(r.Outcome==BC250_PATH_REFUSED && r.Picture==BC250_PATH_PICTURE_UNKNOWN);
        /* Another mode is a request and not an offer: its refusal and its failure go to the caller. */
        prepare_lacking(kind);snapshot.Sink.Targets[0].PixelClockKhz=150000;plan_fail=1;
        CHECK(commit_flags(flags,&r)==STATUS_NOT_SUPPORTED && r.Outcome==BC250_PATH_REFUSED && !second_pass());balanced();
        one_request(r.Status);CHECK(device.Connector.FirstFailure.Recorded==1u && !device.Connector.FirstRecovery.Recorded);
        prepare_lacking(kind);snapshot.Sink.Targets[0].PixelClockKhz=150000;fail_step=8;
        CHECK(!NT_SUCCESS(commit_flags(flags,&r)) && fault_triggered && r.Outcome==BC250_PATH_RECOVERED && !second_pass());balanced();
        one_request(r.Status);CHECK(device.Connector.FirstFailure.Recorded==1u && device.Connector.FirstRecovery.Recorded==1u);
    }
    reset(BC250_SINK_HDMI);
    printf("replacement not kept: %u checks, %u failures\n",checks-begin,failures-bad);
}

static void pcon_lifecycle(void)
{
    BC250_PATH_RESULT r;
    BC250_TARGET_TIMING t4k60 = { 594000ul, 3840ul, 560ul, 176ul, 88ul, 2160ul, 90ul, 8ul, 10ul, 0x1Eu };

    reset(BC250_SINK_DP);
    device.RuntimeFramebufferLength = 15360ull * 2160u;
    pcon_neg_calls = pcon_cc_calls = pcon_reset_calls = pcon_check_calls = 0u;
    pcon_cc_last = 0u; pcon_neg_status = BC250_DP_PCON_OK; pcon_check_status = BC250_DP_PCON_OK; pcon_trained_gbps = 0u;

    snapshot.Sink.Dpcd[0] = 0x14u; snapshot.Sink.Dpcd[1] = 0x1Eu; snapshot.Sink.Dpcd[2] = 0x84u;
    snapshot.Sink.Dpcd[5] = 0x09u; snapshot.Sink.DownstreamRead = 1u;
    snapshot.Sink.DownstreamType = BC250_DP_DOWNSTREAM_HDMI;
    snapshot.Sink.DownstreamPort[0] = 0x03u; snapshot.Sink.DownstreamPort[1] = 240u;
    snapshot.Sink.DownstreamPort[2] = 0x39u; /* 10bpc + 48G FRL + SourceCtl */
    snapshot.Sink.DownstreamPort[3] = 0xD4u;
    snapshot.Sink.DownstreamKhz = 600000ul;
    snapshot.Sink.MaxPixelClockKhz = 1080000ul;
    snapshot.Sink.ExtCaps.VscSdpColorimetry = 1u;
    snapshot.Sink.ExtCaps.PconMaxFrlGbps = 48u;
    snapshot.Sink.ExtCaps.PconSourceCtlMode = 1u;
    snapshot.Sink.ExtCaps.PconYCbCr444To420Conv = 1u;
    snapshot.Sink.ExtCaps.PconRgbToYCbCrBt2020 = 1u;
    snapshot.Sink.Info.Reason = BC250_EDID_OK;
    snapshot.Sink.Info.Hdmi = 1; snapshot.Sink.Info.HdmiDc30bit = 1;
    snapshot.Sink.Info.HasHfVsdb = 1; snapshot.Sink.Info.HfMaxTmdsClockKhz = 600000ul;
    snapshot.Sink.Info.HfMaxFrlRate = 6u; snapshot.Sink.Info.HfMaxFrlGbps = 48ul;
    snapshot.Sink.Info.HfYCbCr420Dc = BC250_EDID_HF_DC_420_10BPC;
    snapshot.Sink.Info.HasColorimetry = 1; snapshot.Sink.Info.ColorimetryFlags = BC250_EDID_COLOR_BT2020_RGB | BC250_EDID_COLOR_BT2020_YCC;
    snapshot.Sink.Info.HasHdrStatic = 1; snapshot.Sink.Info.HdrEotf = BC250_EDID_HDR_EOTF_PQ;
    snapshot.Sink.Info.HdrStaticDescriptors = BC250_EDID_HDR_SM_TYPE1;
    snapshot.Sink.TargetCount = 2ul;
    snapshot.Sink.Targets[1] = t4k60;

    /* Baseline 1080p SDR TMDS commit first (fits TMDS -> 0 FRL calls in both flavours). */
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &snapshot.Sink.Targets[0], 1920, 1080,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_ACTIVE, &r) == STATUS_SUCCESS);
    balanced();
    CHECK(pcon_neg_calls == 0u && link.ActivePconFrlGbps == 0u);

#if !defined(AMDGPU_WDDM_LAB_FLAVOUR)
    /* Release flavour: Bc250DcnCapsPcon() == 0 -> zero PCON calls, 10-bit HDR10 refused cleanly. */
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &t4k60, 3840, 2160,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_ACTIVE | BC250_PATH_WIRE_10BPC | BC250_PATH_WIRE_HDR10, &r) == STATUS_NOT_SUPPORTED);
    CHECK(pcon_neg_calls == 0u && pcon_cc_calls == 0u && pcon_reset_calls == 0u);
#else
    BC250_LINK_HANDOFF h;
    ULONG frlLim = 0u;
    BOOLEAN frlBlk = FALSE;
    /* Lab flavour: 4K@60 10-bit HDR10 negotiates FRL (24G..48G -> 48G), short-HPD checks PCON, disable resets. */
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &t4k60, 3840, 2160,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_ACTIVE | BC250_PATH_WIRE_10BPC | BC250_PATH_WIRE_HDR10, &r) == STATUS_SUCCESS);
    balanced();
    CHECK(pcon_neg_calls == 1u && link.ActivePconFrlGbps == 48u && link.UsedPconFrl);
    /* Short-HPD healthy -> STATUS_SUCCESS; PCON drop -> STATUS_RETRY. */
    pcon_check_status = BC250_DP_PCON_OK;
    CHECK(ConnectorLinkCheck(&device, &snapshot.Sink, 7u) == STATUS_SUCCESS);
    CHECK(pcon_check_calls == 1u);
    pcon_check_status = BC250_DP_PCON_ACTIVE_TIMEOUT;
    CHECK(ConnectorLinkCheck(&device, &snapshot.Sink, 7u) == STATUS_RETRY);
    CHECK(pcon_check_calls == 2u);
    pcon_check_status = BC250_DP_PCON_OK;

    /* Suspend disarms PCON FRL cleanly. */
    CHECK(ConnectorLinkSuspend(&device) == STATUS_SUCCESS);
    CHECK(pcon_reset_calls == 1u && !link.UsedPconFrl && link.ActivePconFrlGbps == 0u);
    CHECK(ConnectorLinkResume(&device, 7u) == STATUS_SUCCESS);
    CHECK(pcon_neg_calls == 2u && link.ActivePconFrlGbps == 48u);

    /* Handoff from 10-bit HDR10 downgrades cleanly to 8-bit SDR (TMDS for 4K@60 8bpc <= 600 MHz). */
    CHECK(ConnectorLinkHandoff(&device, &h) == STATUS_SUCCESS);
    balanced();
    CHECK(link.Current.WireBpc == 8u && !link.Current.Hdr10 && link.ActivePconFrlGbps == 0u);

    /* FRL negotiation failure lowers PconFrlLimitGbps below MinFrl (24G -> 18G) and rolls back cleanly! */
    pcon_neg_status = BC250_DP_PCON_ACTIVE_TIMEOUT;
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &t4k60, 3840, 2160,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_ACTIVE | BC250_PATH_WIRE_10BPC | BC250_PATH_WIRE_HDR10, &r) != STATUS_SUCCESS);
    balanced();
    ConnectorLinkGetPconLimits(&device, &frlLim, &frlBlk);
    CHECK(frlLim == 18u && !frlBlk);
    /* Subsequent attempt is refused at PlanWire without calling PCON negotiate again. */
    pcon_neg_status = BC250_DP_PCON_OK;
    {
        unsigned beforeNeg = pcon_neg_calls;
        CHECK(ConnectorLinkCommitResult(&device, &snapshot, &t4k60, 3840, 2160,
            D3DKMDT_VPPS_IDENTITY, BC250_PATH_ACTIVE | BC250_PATH_WIRE_10BPC | BC250_PATH_WIRE_HDR10, &r) == STATUS_NOT_SUPPORTED);
        CHECK(pcon_neg_calls == beforeNeg);
    }
    CHECK(ConnectorLinkDisable(&device, 7u) == STATUS_SUCCESS);
    balanced();

    /* BLOCKER #1 regression: hotplug/unplug advances generation (7 -> 8) before ConnectorLinkDisable(8);
     * ConnectorLinkDisarmPconLocked MUST NOT send PCON AUX reset to the replacement/unplugged sink! */
    reset(BC250_SINK_DP);
    device.RuntimeFramebufferLength = 15360ull * 2160u;
    pcon_neg_calls = pcon_cc_calls = pcon_reset_calls = pcon_check_calls = 0u;
    pcon_neg_status = BC250_DP_PCON_OK; pcon_trained_gbps = 0u;
    snapshot.Sink.Dpcd[0] = 0x14u; snapshot.Sink.Dpcd[1] = 0x1Eu; snapshot.Sink.Dpcd[2] = 0x84u;
    snapshot.Sink.Dpcd[5] = 0x09u; snapshot.Sink.DownstreamRead = 1u;
    snapshot.Sink.DownstreamType = BC250_DP_DOWNSTREAM_HDMI;
    snapshot.Sink.DownstreamPort[0] = 0x03u; snapshot.Sink.DownstreamPort[1] = 240u;
    snapshot.Sink.DownstreamPort[2] = 0x39u; snapshot.Sink.DownstreamPort[3] = 0xD4u;
    snapshot.Sink.DownstreamKhz = 600000ul; snapshot.Sink.MaxPixelClockKhz = 1080000ul;
    snapshot.Sink.ExtCaps.VscSdpColorimetry = 1u; snapshot.Sink.ExtCaps.PconMaxFrlGbps = 48u;
    snapshot.Sink.ExtCaps.PconSourceCtlMode = 1u; snapshot.Sink.ExtCaps.PconYCbCr444To420Conv = 1u;
    snapshot.Sink.ExtCaps.PconRgbToYCbCrBt709 = 1u; snapshot.Sink.ExtCaps.PconRgbToYCbCrBt2020 = 1u;
    snapshot.Sink.Info.Reason = BC250_EDID_OK; snapshot.Sink.Info.Hdmi = 1; snapshot.Sink.Info.HdmiDc30bit = 1;
    snapshot.Sink.Info.HasHfVsdb = 1; snapshot.Sink.Info.HfMaxTmdsClockKhz = 600000ul;
    snapshot.Sink.Info.HfMaxFrlRate = 6u; snapshot.Sink.Info.HfMaxFrlGbps = 48ul;
    snapshot.Sink.Info.HfYCbCr420Dc = BC250_EDID_HF_DC_420_10BPC;
    snapshot.Sink.Info.HasColorimetry = 1; snapshot.Sink.Info.ColorimetryFlags = BC250_EDID_COLOR_BT2020_RGB | BC250_EDID_COLOR_BT2020_YCC;
    snapshot.Sink.Info.HasHdrStatic = 1; snapshot.Sink.Info.HdrEotf = BC250_EDID_HDR_EOTF_PQ;
    snapshot.Sink.Info.HdrStaticDescriptors = BC250_EDID_HDR_SM_TYPE1;
    snapshot.Sink.TargetCount = 2ul; snapshot.Sink.Targets[1] = t4k60;
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &t4k60, 3840, 2160,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_ACTIVE | BC250_PATH_WIRE_10BPC | BC250_PATH_WIRE_HDR10, &r) == STATUS_SUCCESS);
    balanced();
    CHECK(link.UsedPconFrl && link.PconGeneration == 7u && pcon_reset_calls == 0u);
    /* The colour conversion of the converter is a part of the mode: the same one keeps the mode, another one does not,
     * and a converter that cannot carry the mode any more gets a refusal and not the mode of before. */
    link.UsedPconColorConv = TRUE;
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &t4k60, 3840, 2160,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_ACTIVE | BC250_PATH_WIRE_10BPC | BC250_PATH_WIRE_HDR10, &r) == STATUS_SUCCESS);
    CHECK(r.Outcome == BC250_PATH_UNCHANGED); balanced();
    link.PconFrlBlocked = TRUE;
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &t4k60, 3840, 2160,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_ACTIVE | BC250_PATH_WIRE_10BPC | BC250_PATH_WIRE_HDR10, &r) == STATUS_NOT_SUPPORTED);
    CHECK(r.Outcome == BC250_PATH_REFUSED); balanced();
    link.PconFrlBlocked = FALSE;
    ++link.Current.PconPlan.ColorConv;
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &t4k60, 3840, 2160,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_ACTIVE | BC250_PATH_WIRE_10BPC | BC250_PATH_WIRE_HDR10, &r) == STATUS_SUCCESS);
    CHECK(r.Outcome == BC250_PATH_TIMING && link.UsedPconFrl && link.PconGeneration == 7u); balanced();
    pcon_reset_calls = 0u;
    observed_generation = 8u; /* Sink A unplugged, Sink B plugged at generation 8 */
    CHECK(ConnectorLinkDisable(&device, 8u) == STATUS_SUCCESS);
    balanced();
    CHECK(pcon_reset_calls == 0u && !link.UsedPconFrl && link.ActivePconFrlGbps == 0u && link.PconGeneration == 0u);

    /* BLOCKER #2 regression: active 8-bit SDR PCON 4:2:0 mode MUST downgrade to RGB 4:4:4 (1080p) on Handoff
     * and clear 0x3051/0x3052 (UsedPconColorConv == FALSE, pcon_cc_last == NONE), never short-circuiting as unchanged! */
    reset(BC250_SINK_DP);
    device.RuntimeFramebufferLength = 15360ull * 2160u;
    pcon_neg_calls = pcon_cc_calls = pcon_reset_calls = pcon_check_calls = 0u;
    pcon_cc_last = 0u; pcon_neg_status = BC250_DP_PCON_OK; pcon_trained_gbps = 0u;
    snapshot.Sink.Dpcd[0] = 0x14u; snapshot.Sink.Dpcd[1] = 0x1Eu; snapshot.Sink.Dpcd[2] = 0x84u;
    snapshot.Sink.Dpcd[5] = 0x09u; snapshot.Sink.DownstreamRead = 1u;
    snapshot.Sink.DownstreamType = BC250_DP_DOWNSTREAM_HDMI;
    snapshot.Sink.DownstreamPort[0] = 0x03u; snapshot.Sink.DownstreamPort[1] = 136u; /* 340 MHz TMDS */
    snapshot.Sink.DownstreamPort[2] = 0x39u; snapshot.Sink.DownstreamPort[3] = 0xD4u;
    snapshot.Sink.DownstreamKhz = 340000ul; snapshot.Sink.MaxPixelClockKhz = 1080000ul;
    snapshot.Sink.ExtCaps.PconMaxFrlGbps = 48u; snapshot.Sink.ExtCaps.PconSourceCtlMode = 1u;
    snapshot.Sink.ExtCaps.PconYCbCr444To420Conv = 1u; snapshot.Sink.ExtCaps.PconRgbToYCbCrBt709 = 1u;
    snapshot.Sink.Info.Reason = BC250_EDID_OK; snapshot.Sink.Info.Hdmi = 1;
    snapshot.Sink.Info.HasHfVsdb = 1; snapshot.Sink.Info.HfMaxTmdsClockKhz = 340000ul;
    snapshot.Sink.Info.HfMaxFrlRate = 6u; snapshot.Sink.Info.HfMaxFrlGbps = 48ul;
    snapshot.Sink.Info.HasYCbCr420CapMap = 1; snapshot.Sink.Info.YCbCr420CapMapAll = 1;
    snapshot.Sink.Info.CtaVicCount = 1ul; snapshot.Sink.Info.CtaVics[0] = 97u; /* the sink lists 4K@60 itself */
    snapshot.Sink.TargetCount = 2ul; snapshot.Sink.Targets[1] = t4k60;
    link.PconFrlBlocked = TRUE; /* force 4K@60 8-bit into TMDS + BT709_420 */
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &t4k60, 3840, 2160,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_ACTIVE, &r) == STATUS_SUCCESS);
    balanced();
    CHECK(link.UsedPconColorConv && pcon_cc_last == BC250_PCON_COLOR_CONV_BT709_420);
    CHECK(ConnectorLinkCommitResult(&device, &snapshot, &t4k60, 3840, 2160,
        D3DKMDT_VPPS_IDENTITY, BC250_PATH_ACTIVE, &r) == STATUS_SUCCESS);
    CHECK(r.Outcome == BC250_PATH_UNCHANGED); balanced();
    CHECK(ConnectorLinkHandoff(&device, &h) == STATUS_SUCCESS);
    balanced();
    CHECK(!link.UsedPconColorConv && pcon_cc_last == BC250_PCON_COLOR_CONV_NONE && link.Current.Timing.HActive == 1920ul);

    /* MUST-FIX #5 regression: monotonic PconFrlLimitGbps never raises an already-lower ceiling. */
    link.PconFrlBlocked = FALSE;
    link.PconFrlLimitGbps = 0u;
    PconLowerCeilingLocked(&link, 32u, 18u);
    CHECK(link.PconFrlLimitGbps == 18u && !link.PconFrlBlocked);
    PconLowerCeilingLocked(&link, 32u, 24u);
    CHECK(link.PconFrlLimitGbps == 18u && !link.PconFrlBlocked); /* stayed at 18G, did not jump up to 24G */
    PconLowerCeilingLocked(&link, 9u, 0u);
    CHECK(link.PconFrlBlocked && link.PconFrlLimitGbps == 0u);
#endif
}

/* A commit without its choice of a mode: the link goes off, then Apply puts m on it. mode_of() sets what Apply gets
 * beside the mode to the values of an ordinary commit. */
static struct {
    const BC250_LINK_SURFACE* restore;
    BOOLEAN blank_until,metadata,was_visible,was_active;
    unsigned fail_at,gone_after;     /* numbers of steps inside Apply */
} show;
static LINK_MODE mode_of(unsigned kind,ULONG bpc,BOOLEAN hdr10)
{
    LINK_MODE m;
    reset(kind);CHECK(commit()==STATUS_SUCCESS);
    memset(&show,0,sizeof(show));show.was_visible=show.was_active=TRUE;
    m=link.Current;m.WireBpc=bpc;m.Hdr10=hdr10;m.Rate=6;m.Lanes=1;m.Clocks.DpRefClockKhz=0;return m;
}
static NTSTATUS put_on(LINK_MODE* m)
{
    NTSTATUS status;
    CHECK(WddmPrimaryExclusiveBeginClaim(&device,BC250_SCANOUT_SOURCE_UNBOUND,BC250_WRITER_LINK_COMMIT,&link.WriterClaim,NULL));Begin(&link,7,FALSE);
    CHECK(ClockSessionEnter(&link)==STATUS_SUCCESS && DisableOwned(&link)==STATUS_SUCCESS);
    link.Previous=*m;link.HdrMetaValid=show.metadata;
    link.RecoveryVisible=show.was_visible;link.RecoveryModeActive=show.was_active;
    memset(&link.Failure,0,sizeof(link.Failure));link.Failure.Recorded=!show.fail_at;   /* a record of an earlier try */
    device.Modeset.SourceWidth=device.Modeset.SourceHeight=0;device.Modeset.Scaling=99;
    device.RuntimePostValid=device.RuntimeDisplayChanged=device.CommitBlankPending=0;device.ModeActive=FALSE;
    memset(&device.RuntimePost,0,sizeof(device.RuntimePost));device.Post.Pitch=4096;link.Lanes=9;
    hdr_meta_resets=vrr_state_resets=vrr_primes=0;
    boundary_steps=event_count=clock_reads=0;fail_step=show.fail_at;cancel_after=show.gone_after;told[0]=0;telling=1;
    status=Apply(&link,m,snapshot.Sink.Dpcd,show.restore,show.blank_until);
    telling=0;fail_step=cancel_after=0;
    if(!NT_SUCCESS(status) && link.Aux.Open)CHECK(CloseAux(&link)==STATUS_SUCCESS);    /* the caller does it in DisableOwned */
    ClockSessionLeave(&link);End(&link);CHECK(WddmPrimaryExclusiveEndClaim(&device,&link.WriterClaim,TRUE)==STATUS_SUCCESS);
    memset(&link.WriterClaim,0,sizeof(link.WriterClaim));
    balanced();
    if(NT_SUCCESS(status)) {
        const BOOLEAN dp=m->Protocol==BC250_LINK_DP;
        CHECK(link.Phase==6 && link.Active && !memcmp(&link.Current,m,sizeof(*m)));
        CHECK(!memcmp(link.Caps,snapshot.Sink.Dpcd,sizeof(link.Caps)));
        CHECK(link.Signal.PixelRate==(ULONGLONG)m->Timing.PixelClockKhz*1000u);
        CHECK(m->Clocks.DpRefClockKhz==600000 && m->Lanes==(dp?4ul:1ul));
        CHECK(m->Rate==(!dp?6ul:m->Timing.PixelClockKhz==600000?20ul:10ul));
        CHECK(!link.Failure.Recorded==dp);       /* a trained link forgets the record */
        CHECK(link.Lanes==m->Lanes && link.PixelKhz==m->Timing.PixelClockKhz && link.Protocol==m->Protocol);
        CHECK(link.HdrMetaValid==(m->Hdr10 && show.metadata) && hdr_meta_resets==1 && vrr_state_resets==1);
        CHECK(device.CommittedWireBpc==(m->WireBpc==10?10:8) && device.CommittedHdr10==(m->Hdr10?1:0));
        CHECK(device.Modeset.SourceWidth==1920 && device.Modeset.SourceHeight==1080);
        CHECK(device.Modeset.Scaling==BC250_SCALING_IDENTITY && device.CommitBlankPending==(LONG)show.blank_until);
        CHECK(device.RuntimePost.Width==1920 && device.RuntimePost.Height==1080 && device.RuntimePost.Pitch==m->Pitch);
        if(!dp)CHECK(link.NeedsDisable && link.TxKhz==last_tx_on_khz);
        if(dp && link.UsedHdr10)CHECK(link.TrainBpc==(m->WireBpc==10?10u:8u));
    } else {
        CHECK(!link.Active && !device.ModeActive && !hdr_meta_resets);
        /* The recovery takes a transmitter down with this record: it stands before the call that turns it on. */
        if(m->Protocol!=BC250_LINK_DP)CHECK(link.NeedsDisable==(event_index("tx-on",0)>=0));
        if(m->Protocol!=BC250_LINK_DP && link.NeedsDisable)CHECK(link.TxKhz==(m->Protocol==BC250_LINK_HDMI && m->WireBpc==10?185625u:148500u));
    }
    return status;
}
static void asked(unsigned line,const char* expected)
{ ++checks;if(strcmp(told,expected)) {++failures;printf("FAIL line %u: the operations are\n  %s\nand not\n  %s\n",line,told,expected);} }
#define ASKED(x) asked((unsigned)__LINE__,x)

/* Every operation of a mode change with its arguments, in its order. */
static void apply_sequence(void)
{
    LINK_MODE m=mode_of(BC250_SINK_DP,8,FALSE);
    CHECK(put_on(&m)==STATUS_SUCCESS);
    ASKED("otg-off clocks pipe pixel-clock (0 148500 kHz) dp otg-program output-program scaler 0=route dp-program "
          "aux-open phy (148500 kHz) 0=atom-stream tx-on (0 270000 kHz x4, drive 0.0) 0=route aux-write pattern "
          "tx-drive aux-read pattern pattern aux-close otg-on surface dp-unblank output-video (1920x1080) ");
    m=mode_of(BC250_SINK_HDMI,8,FALSE);CHECK(put_on(&m)==STATUS_SUCCESS);
    ASKED("otg-off clocks pipe pixel-clock (3 148500 kHz) tmds otg-program output-program scaler 3=route (148500 "
          "kHz) 3=atom-stream (148500 kHz 1920x1080 of 2200x1125) hdmi-program tx-on (3 148500 kHz x4, drive 0.0) "
          "3=route otg-on surface output-video (1920x1080) hdmi-unmute ");
    m=mode_of(BC250_SINK_DVI,8,FALSE);CHECK(put_on(&m)==STATUS_SUCCESS);
    ASKED("otg-off clocks pipe pixel-clock (2 148500 kHz) tmds otg-program output-program scaler 2=route (148500 "
          "kHz) 2=atom-stream tx-on (2 148500 kHz x4, drive 0.0) 2=route otg-on surface output-video (1920x1080) ");
    /* 10 bits and HDR10, with and without the metadata of the display. */
    m=mode_of(BC250_SINK_DP,10,TRUE);show.metadata=TRUE;CHECK(put_on(&m)==STATUS_SUCCESS);
    ASKED("otg-off clocks pipe 10-bit pixel-clock (0 148500 kHz) 10-bit 0=phypll-dc dp otg-program 10-bit "
          "0=output-program color-bypass scaler 0=route 10-bit bt2020=1 vsc=1 dp-program aux-open 10-bit phy 10-bit "
          "(148500 kHz) 0=atom-stream tx-on (0 270000 kHz x4, drive 0.0) 0=route aux-write pattern tx-drive aux-read "
          "pattern pattern aux-close otg-on surface dp-unblank vsc=10-bit 1.0 drm=metadata packet0 packet3 10-bit "
          "output-video (1920x1080) ");
    CHECK(link.UsedDpHdrPackets);
    m=mode_of(BC250_SINK_HDMI,10,TRUE);show.metadata=TRUE;CHECK(put_on(&m)==STATUS_SUCCESS);
    ASKED("otg-off clocks pipe 10-bit pixel-clock (3 148500 kHz) 10-bit 3=phypll-dc tmds otg-program 10-bit "
          "3=output-program color-bypass scaler 3=route 10-bit (148500 kHz) 3=atom-stream 10-bit bt2020=1 "
          "drm=metadata (148500 kHz 1920x1080 of 2200x1125) hdmi-program tx-on (3 185625 kHz x4, drive 0.0) 3=route "
          "otg-on surface 10-bit output-video (1920x1080) hdmi-unmute ");
    m=mode_of(BC250_SINK_DP,10,TRUE);CHECK(put_on(&m)==STATUS_SUCCESS && strstr(told,"drm=plain packet0 packet3 "));
    m=mode_of(BC250_SINK_HDMI,10,TRUE);CHECK(put_on(&m)==STATUS_SUCCESS && strstr(told,"bt2020=1 drm=plain "));
    m=mode_of(BC250_SINK_DP,10,FALSE);show.metadata=TRUE;CHECK(put_on(&m)==STATUS_SUCCESS);
    ASKED("otg-off clocks pipe 10-bit pixel-clock (0 148500 kHz) 10-bit 0=phypll-dc dp otg-program 10-bit "
          "0=output-program color-bypass scaler 0=route 10-bit bt2020=0 vsc=0 dp-program aux-open 10-bit phy 10-bit "
          "(148500 kHz) 0=atom-stream tx-on (0 270000 kHz x4, drive 0.0) 0=route aux-write pattern tx-drive aux-read "
          "pattern pattern aux-close otg-on surface dp-unblank stop=1 stop=8 10-bit output-video (1920x1080) ");
    CHECK(!link.UsedDpHdrPackets);
    m=mode_of(BC250_SINK_HDMI,10,FALSE);CHECK(put_on(&m)==STATUS_SUCCESS && strstr(told,"10-bit bt2020=0 drm=none "));
    /* A link that had 10 bits writes the depth again when it goes back to 8, and HDR10 alone writes it too. */
    m=mode_of(BC250_SINK_DVI,8,FALSE);link.UsedHdr10=TRUE;CHECK(put_on(&m)==STATUS_SUCCESS);
    ASKED("otg-off clocks pipe 8-bit pixel-clock (2 148500 kHz) 8-bit 2=phypll-dc tmds otg-program 8-bit "
          "2=output-program color-bypass scaler 2=route 8-bit (148500 kHz) 2=atom-stream tx-on (2 148500 kHz x4, "
          "drive 0.0) 2=route otg-on surface 8-bit output-video (1920x1080) ");
    m=mode_of(BC250_SINK_HDMI,8,TRUE);CHECK(put_on(&m)==STATUS_SUCCESS && link.UsedHdr10);
    ASKED("otg-off clocks pipe 8-bit pixel-clock (3 148500 kHz) 8-bit 3=phypll-dc tmds otg-program 8-bit "
          "3=output-program color-bypass scaler 3=route 8-bit (148500 kHz) 3=atom-stream 8-bit bt2020=1 drm=plain "
          "(148500 kHz 1920x1080 of 2200x1125) hdmi-program tx-on (3 148500 kHz x4, drive 0.0) 3=route otg-on "
          "surface 8-bit output-video (1920x1080) hdmi-unmute ");
    /* No deep clock for this pixel clock: the transmitter gets the pixel clock. */
    m=mode_of(BC250_SINK_HDMI,10,FALSE);m.Timing.PixelClockKhz=250000;
    CHECK(put_on(&m)==STATUS_SUCCESS && strstr(told,"tx-on (3 250000 kHz x4, drive 0.0) "));
    m=mode_of(BC250_SINK_HDMI,10,TRUE);drm_refuse=1;
    CHECK(put_on(&m)==STATUS_INVALID_PARAMETER && !strstr(told,"hdmi-program") && !strstr(told,"tx-on"));
    /* The refresh is measured above the reference clock, not at it. */
    m=mode_of(BC250_SINK_DP,8,FALSE);m.Timing.PixelClockKhz=600000;snapshot.Sink.Dpcd[1]=20;measure_calls=0;
    CHECK(put_on(&m)==STATUS_SUCCESS && !measure_calls);
    /* The clocks are not those of the plan. */
    m=mode_of(BC250_SINK_DP,8,FALSE);m.Clocks.DchubRefClockKhz=47000;
    CHECK(put_on(&m)==STATUS_DEVICE_DATA_ERROR);ASKED("otg-off clocks ");
    m=mode_of(BC250_SINK_DP,8,FALSE);m.Clocks.DentistVcoKhz=2999000;
    CHECK(put_on(&m)==STATUS_DEVICE_DATA_ERROR);ASKED("otg-off clocks ");
}
/* Each step of a mode change fails one time: the record names the step, and the phase says how far the link came. */
static void apply_failures(void)
{
    static const struct { const char* name;ULONG step; } steps[]={
        {"otg-off",BC250_LINK_OTG_DISABLE},{"clocks",BC250_LINK_CLOCK_READ},{"pipe",BC250_LINK_PIPE},
        {"pixel-clock",BC250_LINK_PIXEL_CLOCK},{"phypll-dc",BC250_LINK_OUTPUT},{"otg-program",BC250_LINK_TIMING},
        {"output-program",BC250_LINK_OUTPUT},{"color-bypass",BC250_LINK_OUTPUT},{"scaler",BC250_LINK_SCALER},
        {"route",BC250_LINK_ROUTE},{"dp-program",BC250_LINK_STREAM},{"aux-open",BC250_LINK_AUX_OPEN},
        {"aux-close",BC250_LINK_AUX_CLOSE},{"atom-stream",BC250_LINK_STREAM},{"hdmi-program",BC250_LINK_STREAM},
        {"tx-on",BC250_LINK_TX_ENABLE},{"otg-on",BC250_LINK_OTG_ENABLE},{"surface",BC250_LINK_SURFACE_APPLY},
        {"dp-unblank",BC250_LINK_UNBLANK},{"output-video",BC250_LINK_UNBLANK},{"hdmi-unmute",BC250_LINK_HDMI_MUTE}};
    unsigned kind,depth,n,i,total;
    for(kind=BC250_SINK_DP;kind<=BC250_SINK_DVI;++kind)for(depth=8;depth<=10;depth+=2) {
        LINK_MODE m=mode_of(kind,depth,FALSE);
        CHECK(put_on(&m)==STATUS_SUCCESS);total=boundary_steps;
        for(n=1;n<=total;++n) {
            const char* name;int pipe,route,opened;BOOLEAN training;ULONG phase;
            m=mode_of(kind,depth,FALSE);show.fail_at=n;CHECK(!NT_SUCCESS(put_on(&m)));
            name=events[n-1];pipe=event_index("pipe",0);route=event_index("route",0);opened=event_index("aux-open",0);
            phase=pipe<0 || (int)n-1<=pipe?2u:route<0 || (int)n-1<=route?3u:event_index("otg-on",0)<0?4u:5u;
            CHECK(link.Phase==phase && link.Failure.Recorded && link.Failure.Status==STATUS_IO_DEVICE_ERROR);
            CHECK(link.Failure.IoOffset==n*4u && link.Failure.IoStatus==STATUS_IO_DEVICE_ERROR);
            training=opened>=0 && (int)n-1>opened && phase==4u && strcmp(name,"aux-close");
            for(i=0;i<sizeof(steps)/sizeof(steps[0]) && strcmp(steps[i].name,name);++i) {}
            CHECK(training || i<sizeof(steps)/sizeof(steps[0]));
            if(!training && i<sizeof(steps)/sizeof(steps[0]))CHECK(link.Failure.Step==steps[i].step);
        }
        /* The sink goes away behind the last step: the mode is on the screen and is not the current mode. */
        m=mode_of(kind,depth,FALSE);show.gone_after=total;
        CHECK(put_on(&m)==STATUS_RETRY && link.Phase==5);
    }
}
/* The surface, the visibility and the flags of the device for each kind of commit and rollback. */
static void apply_visibility(void)
{
    unsigned kind,n;
    for(kind=BC250_SINK_DP;kind<=BC250_SINK_DVI;kind+=BC250_SINK_DVI-BC250_SINK_DP)for(n=0;n<128;++n) {
        const BOOLEAN restored=n&1,seen=n>>1&1,until=n>>2&1,held=n>>3&1,was_visible=n>>4&1,was_active=n>>5&1;
        const BOOLEAN black=restored && !seen && !until && !held;
        BC250_LINK_SURFACE surface={0};LINK_MODE m=mode_of(kind,8,FALSE);
        m.Inherited=n>>6&1;
        surface.Physical=(ULONGLONG)device.RuntimeFramebufferPhysical.QuadPart;surface.Width=1920;surface.Height=1080;
        surface.Pitch=m.Pitch;surface.Format=BC250_PLANE_FORMAT_ARGB8888;surface.Visible=captured_visible=seen;
        show.restore=restored?&surface:NULL;show.blank_until=until;show.was_visible=was_visible;show.was_active=was_active;
        device.StartVisibilityPending=held;
        CHECK(put_on(&m)==STATUS_SUCCESS);
        CHECK(event_total("restore-surface")+event_total("surface")+event_total("suspend-surface")==1);
        CHECK(event_total(restored?"restore-surface":until?"suspend-surface":"surface")==1);
        CHECK(output_black==(unsigned)black && !strstr(told," black")==!black);
        CHECK(device.RuntimePostValid==!(restored && m.Inherited) &&
              device.RuntimeDisplayChanged==!(restored && m.Inherited));
        CHECK(device.SourceVisible==(!held && ((restored || until)?was_visible:TRUE)));
        CHECK(device.ModeActive==(restored?was_active:TRUE));
    }
}
/* The converter and the variable refresh rate. The release flavour has neither. */
static void apply_converter(void)
{
    LINK_MODE m=mode_of(BC250_SINK_DP,8,FALSE);
    m.PconPlan.Mode=BC250_PCON_MODE_FRL;m.PconPlan.SourceCtl=1;m.PconPlan.MinFrlGbps=24;m.PconPlan.MaxFrlGbps=48;
    m.PconPlan.ColorConv=BC250_PCON_COLOR_CONV_BT709_420;
    pcon_neg_status=pcon_cc_status=BC250_DP_PCON_OK;pcon_trained_gbps=0;
#if !defined(AMDGPU_WDDM_LAB_FLAVOUR)
    CHECK(put_on(&m)==STATUS_SUCCESS && !strstr(told,"frl ") && !strstr(told,"color="));
    CHECK(!link.UsedPconFrl && !link.UsedPconColorConv && !link.ActivePconFrlGbps);
#else
    {
        const LINK_MODE source=m;
        /* The source controls the converter: its HDMI side trains before the DP link. */
        CHECK(put_on(&m)==STATUS_SUCCESS);
        ASKED("otg-off clocks pipe pixel-clock (0 148500 kHz) dp otg-program output-program scaler 0=route "
              "dp-program aux-open frl phy (148500 kHz) 0=atom-stream tx-on (0 270000 kHz x4, drive 0.0) 0=route "
              "aux-write pattern tx-drive aux-read pattern pattern color=1 aux-close otg-on surface dp-unblank "
              "output-video (1920x1080) ");
        CHECK(link.UsedPconFrl && link.UsedPconColorConv && link.PconGeneration==7 && link.ActivePconFrlGbps==48);
        /* The converter trains by itself: checked after the DP link, and there is nothing to take back. */
        (void)mode_of(BC250_SINK_DP,8,FALSE);m=source;m.PconPlan.SourceCtl=0;m.PconPlan.ColorConv=BC250_PCON_COLOR_CONV_NONE;
        CHECK(put_on(&m)==STATUS_SUCCESS);
        ASKED("otg-off clocks pipe pixel-clock (0 148500 kHz) dp otg-program output-program scaler 0=route "
              "dp-program aux-open phy (148500 kHz) 0=atom-stream tx-on (0 270000 kHz x4, drive 0.0) 0=route "
              "aux-write pattern tx-drive aux-read pattern pattern frl aux-close otg-on surface dp-unblank "
              "output-video (1920x1080) ");
        CHECK(!link.UsedPconFrl && !link.UsedPconColorConv && !link.PconGeneration && link.ActivePconFrlGbps==48);
        (void)mode_of(BC250_SINK_DP,8,FALSE);m=source;m.PconPlan.SourceCtl=0;train_fail=1;show.fail_at=999;
        CHECK(put_on(&m)==STATUS_IO_DEVICE_ERROR && !strstr(told,"frl ") && !strstr(told,"color="));
        CHECK(link.Failure.Step==BC250_LINK_TRAIN);
        /* Only a colour conversion. */
        (void)mode_of(BC250_SINK_DP,8,FALSE);m=source;m.PconPlan.Mode=BC250_PCON_MODE_TMDS;
        CHECK(put_on(&m)==STATUS_SUCCESS && !strstr(told,"frl ") && strstr(told,"color=1 "));
        CHECK(!link.UsedPconFrl && link.UsedPconColorConv && link.PconGeneration==7 && !link.ActivePconFrlGbps);
        /* The fallback to TMDS keeps the mode. The converter still has the setup of the source. */
        (void)mode_of(BC250_SINK_DP,8,FALSE);m=source;pcon_neg_status=BC250_DP_PCON_TMDS_FALLBACK;
        CHECK(put_on(&m)==STATUS_SUCCESS && link.UsedPconFrl && !link.ActivePconFrlGbps);
        /* A cancelled negotiation says nothing about the converter. Another failure lowers its limit. */
        (void)mode_of(BC250_SINK_DP,8,FALSE);m=source;pcon_neg_status=BC250_DP_PCON_CANCELLED;show.fail_at=999;
        CHECK(put_on(&m)==STATUS_IO_DEVICE_ERROR && link.Failure.Step==BC250_LINK_PCON && link.Failure.Recorded);
        CHECK(!strstr(told,"phy ") && !strstr(told,"color=") && !link.UsedPconFrl && !link.ActivePconFrlGbps);
        CHECK(!link.PconFrlLimitGbps && !link.PconFrlBlocked);
        (void)mode_of(BC250_SINK_DP,8,FALSE);m=source;pcon_neg_status=BC250_DP_PCON_ACTIVE_TIMEOUT;
        CHECK(put_on(&m)==STATUS_IO_DEVICE_ERROR && link.PconFrlLimitGbps==18 && !link.PconFrlBlocked);
        /* A colour conversion that fails can be half written: the next disable takes it back. */
        (void)mode_of(BC250_SINK_DP,8,FALSE);m=source;pcon_neg_status=BC250_DP_PCON_OK;pcon_cc_status=BC250_DP_PCON_IO_ERROR;
        CHECK(put_on(&m)==STATUS_IO_DEVICE_ERROR && link.UsedPconColorConv && link.PconGeneration==7);
        pcon_cc_status=BC250_DP_PCON_OK;pcon_reset_calls=0;CHECK(ConnectorLinkDisable(&device,7u)==STATUS_SUCCESS);
        CHECK(pcon_reset_calls==1 && !link.UsedPconColorConv);
    }
#endif
}
static LINK_MODE vrr_mode(unsigned kind,unsigned protocol)
{
    LINK_MODE m=mode_of(kind,8,FALSE);
    m.VrrEligible=TRUE;m.VrrRange.Protocol=protocol;m.VrrRange.FreeSyncVersion=2;
    m.VrrRange.VTotalNominal=1125;m.VrrRange.VTotalMin=1130;m.VrrRange.VTotalMax=2700;return m;
}
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
/* The disable of a link with a variable refresh rate. The timing generator goes back to the height of the armed mode,
   or else to the one of the link. The two have their own vertical blank here. */
static void vrr_off(unsigned line,unsigned kind,unsigned protocol,ULONG armed,ULONG current,const char* expected)
{
    LINK_MODE m=vrr_mode(kind,protocol);
    CHECK(put_on(&m)==STATUS_SUCCESS && link.UsedVrr);
    device.CommittedVrrTiming.VBlank=armed;link.Current.Timing.VBlank=current;link.Current.Valid=current!=0;
    if(protocol==BC250_VRR_PROTO_HDMI_FREESYNC)link.Hdmi.Active=link.Hdmi.Packet4Dirty=1;
    if(protocol==BC250_VRR_PROTO_HDMI_VTEM)link.Hdmi.Active=link.Hdmi.Packet6Dirty=1;
    told[0]=0;telling=1;CHECK(ConnectorLinkDisable(&device,7u)==STATUS_SUCCESS);telling=0;balanced();
    CHECK(!link.UsedVrr && !link.UsedDpVrrPackets && !link.UsedDpMsaIgnore && !device.CommittedVrrActive);
    CHECK(!device.CommittedVrrTiming.VActive && !device.CommittedVrrMinVTotal);
    asked(line,expected);
}
#endif
static void apply_vrr(void)
{
    LINK_MODE m=vrr_mode(BC250_SINK_DP,BC250_VRR_PROTO_DP);
#if !defined(AMDGPU_WDDM_LAB_FLAVOUR)
    CHECK(put_on(&m)==STATUS_SUCCESS && !strstr(told,"msa=") && !strstr(told,"drr="));
    CHECK(!link.UsedVrr && !link.UsedDpMsaIgnore && !device.CommittedVrrActive);
#else
    unsigned plain,n;
    CHECK(put_on(&m)==STATUS_SUCCESS);
    ASKED("otg-off clocks pipe pixel-clock (0 148500 kHz) dp otg-program output-program scaler 0=route dp-program "
          "aux-open phy (148500 kHz) 0=atom-stream tx-on (0 270000 kHz x4, drive 0.0) 0=route aux-write pattern "
          "tx-drive aux-read pattern pattern aux-close otg-on surface dp-unblank output-video (1920x1080) aux-open "
          "msa=1 aux-close drr=1125..1125 spd=1/2/0 packet2 stop=20 ");
    CHECK(link.UsedVrr && link.UsedDpMsaIgnore && link.UsedDpVrrPackets && vrr_primes==1);
    CHECK(device.CommittedVrrActive==1 && device.CommittedVrrMinVTotal==1130 && device.CommittedVrrMaxVTotal==2700);
    CHECK(device.LastProgrammedVTotalMin==1125 && device.LastProgrammedVTotalMax==1125);
    CHECK(!memcmp(&device.CommittedVrrTiming,&m.Timing,sizeof(m.Timing)) &&
          !memcmp(&device.CommittedVrrRange,&m.VrrRange,sizeof(m.VrrRange)));
    plain=boundary_steps-2;                  /* the session for the MSA bit is the last one */
    m.VrrEligible=FALSE;CHECK(put_on(&m)==STATUS_SUCCESS && !strstr(told,"msa=") && !strstr(told,"drr="));
    CHECK(!device.CommittedVrrActive && boundary_steps==plain);
    /* The disable clears the bit in a session of its own. A session that does not open carries no write. */
    m=vrr_mode(BC250_SINK_DP,BC250_VRR_PROTO_DP);CHECK(put_on(&m)==STATUS_SUCCESS);
    boundary_steps=event_count=0;CHECK(ConnectorLinkDisable(&device,7u)==STATUS_SUCCESS && !dp_msa_ignore_last);
    n=(unsigned)event_index("aux-open",0)+1;balanced();
    m=vrr_mode(BC250_SINK_DP,BC250_VRR_PROTO_DP);CHECK(put_on(&m)==STATUS_SUCCESS);
    boundary_steps=event_count=0;fail_step=n;CHECK(ConnectorLinkDisable(&device,7u)==STATUS_SUCCESS);
    CHECK(fault_triggered && dp_msa_ignore_last==1 && !link.UsedVrr && !link.UsedDpMsaIgnore);balanced();
    /* Each failure leaves the mode with its fixed rate, and the bit is off again. */
    m=vrr_mode(BC250_SINK_DP,BC250_VRR_PROTO_DP);drr_fail=1;
    CHECK(put_on(&m)==STATUS_SUCCESS && strstr(told,"aux-open msa=1 aux-close drr=1125..1125 aux-open msa=0 aux-close "));
    CHECK(!link.UsedVrr && !link.UsedDpMsaIgnore && !link.UsedDpVrrPackets && !device.CommittedVrrActive && !vrr_primes);
    m=vrr_mode(BC250_SINK_DP,BC250_VRR_PROTO_DP);msa_fail=1;
    CHECK(put_on(&m)==STATUS_SUCCESS && strstr(told,"aux-open msa=1 aux-close ") && !strstr(told,"drr="));
    CHECK(!link.UsedVrr && !link.UsedDpMsaIgnore && !device.CommittedVrrActive);
    m=vrr_mode(BC250_SINK_DP,BC250_VRR_PROTO_DP);show.fail_at=plain+1;      /* the opening */
    CHECK(put_on(&m)==STATUS_SUCCESS && !strstr(told,"msa=") && !strstr(told,"drr=") && !link.Aux.Open);
    m=vrr_mode(BC250_SINK_DP,BC250_VRR_PROTO_DP);show.fail_at=plain+2;      /* the close: the next one ends the session */
    CHECK(put_on(&m)==STATUS_SUCCESS && strstr(told,"aux-open msa=1 aux-close msa=0 aux-close ") && !strstr(told,"drr="));
    CHECK(!link.UsedVrr && !link.UsedDpMsaIgnore && !link.Aux.Open);
    m=vrr_mode(BC250_SINK_HDMI,BC250_VRR_PROTO_HDMI_VTEM);
    CHECK(put_on(&m)==STATUS_SUCCESS && strstr(told,"hdmi-unmute drr=1125..1125 vtem=0 hdmi-vrr=on "));
    CHECK(link.UsedVrr && device.CommittedVrrActive==1 && vrr_primes==1);
    CHECK(ConnectorLinkDisable(&device,7u)==STATUS_SUCCESS && !link.UsedVrr && !dp_msa_ignore_writes);balanced();
    m=vrr_mode(BC250_SINK_HDMI,BC250_VRR_PROTO_HDMI_VTEM);hdmi_vrr_fail=1;
    CHECK(put_on(&m)==STATUS_SUCCESS && strstr(told,"hdmi-unmute drr=1125..1125 vtem=0 hdmi-vrr=on drr-off=1125 "));
    CHECK(!link.UsedVrr && !device.CommittedVrrActive && !vrr_primes);
    m=vrr_mode(BC250_SINK_HDMI,BC250_VRR_PROTO_HDMI_FREESYNC);
    CHECK(put_on(&m)==STATUS_SUCCESS && strstr(told,"drr=1125..1125 spd=0/2/0 hdmi-vrr=on ") && link.UsedVrr);
    m=vrr_mode(BC250_SINK_DVI,BC250_VRR_PROTO_NONE);
    CHECK(put_on(&m)==STATUS_SUCCESS && strstr(told,"drr=1125..1125 ") && !strstr(told,"hdmi-vrr=") && link.UsedVrr);
    vrr_off(__LINE__,BC250_SINK_DP,BC250_VRR_PROTO_DP,50,55,"plane-blank visibility-off stop=4 stop=20 aux-open msa=0 "
            "aux-close drr-off=1130 dp-blank tx-off (0 270000 kHz x4, drive 0.0) ");
    vrr_off(__LINE__,BC250_SINK_DP,BC250_VRR_PROTO_DP,0,55,"plane-blank visibility-off stop=4 stop=20 aux-open msa=0 "
            "aux-close drr-off=1135 dp-blank tx-off (0 270000 kHz x4, drive 0.0) ");
    vrr_off(__LINE__,BC250_SINK_DP,BC250_VRR_PROTO_DP,0,0,"plane-blank visibility-off stop=4 stop=20 aux-open msa=0 "
            "aux-close drr-off=0 dp-blank tx-off (0 270000 kHz x4, drive 0.0) ");
    vrr_off(__LINE__,BC250_SINK_HDMI,BC250_VRR_PROTO_HDMI_FREESYNC,50,55,"plane-blank visibility-off hdmi-vrr=off "
            "drr-off=1130 dp-blank hdmi-restore tx-off (3 148500 kHz x1, drive 0.0) ");
    vrr_off(__LINE__,BC250_SINK_HDMI,BC250_VRR_PROTO_HDMI_VTEM,50,55,"plane-blank visibility-off hdmi-vrr=off "
            "drr-off=1130 dp-blank hdmi-restore tx-off (3 148500 kHz x1, drive 0.0) ");
#endif
}

static void cec_setup_connected(ULONG generation, uint8_t caps, uint16_t phys);

/* Exercise each suspend decision without a preceding full power-down.
 * In the local path the previous owner already stopped audio. */
static void dsc_suspend_guards(void)
{
    unsigned scenario;
    for(scenario=0;scenario<5;++scenario) {
        unsigned gone,stops;
        NTSTATUS status;
        reset(BC250_SINK_DP);
        CHECK(commit()==STATUS_SUCCESS && link.Current.Valid && audio_stops);
        link.UsedDsc=TRUE;
        link.DscGeneration=observed_generation;
        gone=cursor_gone;
        stops=audio_stops;
        event_count=boundary_steps=0;
        if(scenario==0) {
            /* The full suspend must retain the mode if audio is busy. */
            audio_debt=1;
            CHECK(ConnectorLinkSuspend(&device)==STATUS_DEVICE_NOT_READY);
            CHECK(link.Current.Valid && link.UsedDsc);
            CHECK(cursor_gone==gone+1 && audio_stops==stops+1);
            balanced();
            continue;
        }
        if(scenario==1) {
            /* The local drain revokes the mode before it checks audio. */
            audio_debt=1;
            status=ConnectorLinkSuspendLocal(&device);
            CHECK(status==STATUS_DEVICE_NOT_READY && !link.Current.Valid);
        } else if(scenario==2) {
            /* A detached link with pending DSC still needs the writer. */
            link.Active=FALSE;
            acquire_fail=1;
            status=ConnectorLinkSuspendLocal(&device);
            CHECK(status==STATUS_DEVICE_BUSY && !link.Suspended && link.UsedDsc);
        } else if(scenario==3) {
            fail_step=1;
            CHECK(!link.Failure.Recorded);
            status=ConnectorLinkSuspendLocal(&device);
            CHECK(status==STATUS_IO_DEVICE_ERROR && event_index("dp-blank",0)==0);
            CHECK(!link.Failure.Recorded && !link.Current.Valid && link.UsedDsc);
        } else {
            /* The detached fast path also drops CEC without a bus call. */
            link.Active=link.UsedDsc=FALSE;
            cec_setup_connected(observed_generation,BC250_DP_CEC_CAP_TUNNELING,0x2000u);
            device.Connector.Cec.Enabled=1u;
            cec_dpcd[1]=DP_CEC_TUNNELING_ENABLE;
            status=ConnectorLinkSuspendLocal(&device);
            CHECK(status==STATUS_SUCCESS && link.Suspended);
            CHECK(!cec_ctrl_writes && event_index("aux-open",0)<0);
        }
        CHECK(cursor_gone==gone && audio_stops==stops);
        balanced();
    }
}

static void dsc_power_down(void)
{
    BC250_DCN_CAPS caps=Bc250DcnCaps201;
    unsigned variant;
    caps.DscCount=1;
    caps.Dsc=BC250_DCN_FEAT_PROVEN;
    for(variant=0;variant<13;++variant) {
        ULONGLONG start;
        int localBlank, idle, save;
        unsigned goneBefore, stopsBefore;
        const char* surface = variant==7 ? "original-surface" : "suspend-surface";
        reset(BC250_SINK_DP);
        CHECK(commit()==STATUS_SUCCESS);
        if(variant!=0)device.DcnCaps=&caps;
        if(variant>=2) {
            link.UsedDsc=TRUE;
            link.DscGeneration=observed_generation;
        }
        /* Variant 2 proves the controls reach the bus before retirement.
         * Variant 11 denies the early owner and permits only local cleanup after idle. */
        if(variant==2 || variant==11) {
            cec_setup_connected(observed_generation,BC250_DP_CEC_CAP_TUNNELING,0x2000u);
            device.Connector.Cec.Enabled=1u;
            cec_dpcd[1]=DP_CEC_TUNNELING_ENABLE;
            link.UsedVrr=link.UsedDpMsaIgnore=TRUE;
            CHECK(device.Connector.Cec.Supported && device.Connector.Cec.Connected &&
                device.Connector.Cec.Generation==observed_generation);
            CHECK(!cec_ctrl_writes && !dp_msa_ignore_writes && !optc_drr_disables);
        }
        goneBefore=cursor_gone;
        stopsBefore=audio_stops;
        drain_test=1;
        device.Connector.Running=1;
        device.Connector.Enabled=1;
        device.Connector.Hpd.Saved=1;
        device.Dxgk.DxgkCbSynchronizeExecution=1;
        device.Connector.Generation=(LONG)observed_generation;
        memcpy(diag_snapshot,&device.Connector,sizeof(diag_snapshot));
        event_count=boundary_steps=dsc_rx_enable_calls=engine_saves=0;
        display_failure=0;
        release_on_idle=local_errors=pcon_reset_calls=0;
        local_failure=NULL;
        if(variant>=3){
            link.UsedPconFrl=link.UsedPconColorConv=TRUE;
            link.PconGeneration=observed_generation;
            link.ActivePconFrlGbps=40;
        }
        if(variant==3)fail_step=1;       /* Failed DP blank */
        if(variant==4)cancel_step=2;     /* HPD during AUX open */
        if(variant==5 || (variant>=7 && variant<=10))dsc_rx_fail_write=1;
        if(variant==7)link.Current.Inherited=LINK_INHERITED_MODE;
        if(variant==8)local_failure="dp-blank";
        if(variant==9)local_failure="suspend-surface";
        if(variant==10)local_failure="visibility-off";
        if(variant==11)acquire_fail=release_on_idle=1;
        if(variant==12)audio_debt=1;
        if(variant==6)dsc_rx_fail_write=2; /* No reply before the link deadline */
        start=clock_us;
        CHECK(PowerAdapterDown(&device,4,2)==STATUS_SUCCESS);
        dsc_rx_fail_write=drain_test=0;
        CHECK(engine_saves==1 && clock_us-start<=2*LINK_CLEANUP_US);
        CHECK(device.Connector.Generation==8 && device.Connector.Suspended && !device.Connector.Running);
        CHECK(device.Connector.Enabled && device.Connector.Debounce==1);
        idle=event_index("wait-idle",0);
        save=event_index("save-engines",0);
        localBlank=event_index("dp-blank",(unsigned)(idle+1));
        CHECK(event_total("dp-blank")==((variant<2 || variant==12)?0u:
            (variant==2 || variant==11)?1u:2u));
        CHECK(!pcon_reset_calls && idle>0 && save>idle);
        if(variant<3)CHECK(display_failure==STATUS_SUCCESS && !local_errors);
        if(variant==2 || variant==11) {
            unsigned early=variant==2?1u:0u;
            CHECK(cursor_gone==goneBefore+2u && audio_stops==stopsBefore+1u);
            CHECK(cec_ctrl_writes==early);
            CHECK(cec_dpcd[1]==(early?0u:DP_CEC_TUNNELING_ENABLE));
            CHECK(dp_msa_ignore_writes==early);
            CHECK(optc_drr_disables==early);
            CHECK(event_index("aux-open",(unsigned)(event_index("retire",0)+1))<0);
        }
        if(variant==2)before("visibility-off","retire");
        before("retire","wait-idle");
        before("wait-idle","save-engines");
        if(variant==2) {
            CHECK(dsc_rx_enable_calls==1 && link.Suspended && !link.UsedDsc);
            before("dp-blank","dsc-rx");
            before("dsc-rx","retire");
        } else if(variant>=3) {
            CHECK(link.UsedDsc && link.DscGeneration==7 && !link.Current.Valid);
            CHECK(dsc_rx_enable_calls==(variant>=5 && variant<=10?1u:0u));
            CHECK(event_index("aux-open",(unsigned)(idle+1))<0);
            CHECK(event_index("dsc-rx",(unsigned)(idle+1))<0);
            CHECK(local_errors==((variant>=8 && variant<=10) || variant==12?1u:0u));
            if(variant==12) {
                CHECK(!link.Suspended && !event_total(surface) && !event_total("visibility-off"));
                CHECK(display_failure==STATUS_DEVICE_NOT_READY);
            } else {
                CHECK(!link.Current.Valid && localBlank>idle && save>localBlank);
                CHECK(event_total(surface)==(variant==8?0u:1u));
                CHECK(event_total("visibility-off")==((variant==8 || variant==9)?0u:1u));
                if(variant!=8) {
                    CHECK(!link.UsedPconFrl && !link.UsedPconColorConv &&
                        !link.PconGeneration && !link.ActivePconFrlGbps);
                    CHECK(localBlank<event_index(surface,0));
                } else CHECK(link.UsedPconFrl && link.PconGeneration==7);
                if(variant==4)CHECK(display_failure==STATUS_RETRY);
                if(variant==11)CHECK(display_failure==STATUS_DEVICE_BUSY);
                if(variant==3 || variant==5 || (variant>=7 && variant<=10))
                    CHECK(display_failure==STATUS_IO_DEVICE_ERROR);
                if(variant==6)CHECK(!NT_SUCCESS(display_failure));
                if(variant<8 || variant==11) {
                    before(surface,"visibility-off");
                    before("visibility-off","save-engines");
                    CHECK(link.Suspended && !device.SourceVisible && otg_blank);
                } else CHECK(!link.Suspended);
            }
            if(variant==4)CHECK(fault_triggered && observed_generation==8 && !event_total("dsc-rx"));
            if(variant==6)CHECK(clock_us-start>=LINK_CLEANUP_US);
        } else {
            CHECK(!dsc_rx_enable_calls && link.Suspended);
            CHECK(!event_total("aux-open") && !event_total("dp-blank"));
        }
        local_failure=NULL;
        release_on_idle=audio_debt=acquire_fail=0;
        balanced();
    }
}

static void dsc_lifecycle(void)
{
    LINK_MODE m;
    /* Wave D4a: DSC disarm lifecycle and fail-closed Apply guard (DCN 2.01 has DscCount == 0). */
    reset(BC250_SINK_DP);
    dsc_rx_enable_calls = 0u; dsc_rx_enable_last = 0xFFu;
    CHECK(commit() == STATUS_SUCCESS);
    balanced();
    CHECK(dsc_rx_enable_calls == 0u && !link.UsedDsc && link.DscGeneration == 0u);

    /* Fail-closed Apply guard: non-NONE DscPlan is rejected before touching OTG or pipe. */
    memset(&m, 0, sizeof(m));
    m.DscPlan.Mode = BC250_DSC_PLAN_DP_SST;
    {
        unsigned beforePipe = pipe_programs;
        CHECK(Apply(&link, &m, snapshot.Sink.Dpcd, NULL, FALSE) == STATUS_NOT_SUPPORTED);
        CHECK(pipe_programs == beforePipe && link.Step == BC250_LINK_DSC && link.Failure.Status == STATUS_NOT_SUPPORTED);
    }

    /* Active DSC generation matching current generation -> Disable disarms RX cleanly (0x160 = 0). */
    link.UsedDsc = TRUE;
    link.DscGeneration = observed_generation;
    event_count=0;
    CHECK(ConnectorLinkDisable(&device, observed_generation) == STATUS_SUCCESS);
    before("dp-blank","dsc-rx");
    balanced();
    CHECK(dsc_rx_enable_calls == 1u && dsc_rx_enable_last == BC250_DP_DSC_RX_DISABLE);
    CHECK(!link.UsedDsc && link.DscGeneration == 0u);

    /* Stale DSC generation (hotplug/unplug advanced generation) -> Disable clears state without writing new sink. */
    reset(BC250_SINK_DP);
    dsc_rx_enable_calls = 0u; dsc_rx_enable_last = 0xFFu;
    CHECK(commit() == STATUS_SUCCESS);
    balanced();
    link.UsedDsc = TRUE;
    link.DscGeneration = 7u;
    observed_generation = 8u;
    CHECK(ConnectorLinkDisable(&device, 8u) == STATUS_SUCCESS);
    balanced();
    CHECK(dsc_rx_enable_calls == 0u && !link.UsedDsc && link.DscGeneration == 0u);

    /* Suspend disarms active DSC cleanly BEFORE PCON FRL when generation is current. */
    reset(BC250_SINK_DP);
    dsc_rx_enable_calls = 0u; dsc_rx_enable_last = 0xFFu; dsc_rx_fail_write = 0u;
    pcon_reset_calls = 0u;
    CHECK(commit() == STATUS_SUCCESS);
    balanced();
    link.UsedDsc = TRUE;
    link.DscGeneration = observed_generation;
    link.UsedPconFrl = TRUE;
    link.PconGeneration = observed_generation;
    event_count = 0u;
    CHECK(ConnectorLinkSuspend(&device) == STATUS_SUCCESS);
    before("dp-blank","dsc-rx");
    balanced();
    CHECK(dsc_rx_enable_calls == 1u && dsc_rx_enable_last == BC250_DP_DSC_RX_DISABLE);
    CHECK(pcon_reset_calls == 1u && !link.UsedDsc && link.DscGeneration == 0u && !link.UsedPconFrl);
    {
        unsigned i, dscIdx = 1024u, pconIdx = 1024u;
        for(i = 0u; i < event_count; ++i) {
            if(!strcmp(events[i], "dsc-rx") && dscIdx == 1024u) dscIdx = i;
            if(!strcmp(events[i], "pcon-reset") && pconIdx == 1024u) pconIdx = i;
        }
        CHECK(dscIdx < pconIdx && pconIdx < 1024u);
    }

    /* Pending DSC cleanup preserves the first error on a failed AUX write and close. */
    reset(BC250_SINK_DP);
    dsc_rx_enable_calls = 0u; dsc_rx_fail_write = 1u;
    CHECK(commit() == STATUS_SUCCESS);
    balanced();
    link.UsedDsc = TRUE;
    link.DscGeneration = observed_generation;
    link.Step = BC250_LINK_PIPE;
    link.Failure.Status = STATUS_DEVICE_DATA_ERROR;
    persistent_aux_fail = 1u;
    Begin(&link, observed_generation, TRUE);
    CHECK(ConnectorLinkDisarmDscLocked(&link)==STATUS_IO_DEVICE_ERROR);
    CHECK(link.Aux.Open);
    End(&link);
    persistent_aux_fail = 0u; dsc_rx_fail_write = 0u;
    CHECK(link.UsedDsc && link.DscGeneration == observed_generation);
    CHECK(link.Step == BC250_LINK_PIPE && link.Failure.Status == STATUS_DEVICE_DATA_ERROR);

    CHECK(ConnectorLinkDisable(&device,observed_generation)==STATUS_SUCCESS);
    CHECK(!link.UsedDsc && !link.DscGeneration);
    balanced();

    /* A failed stream blank cannot authorize receiver or converter teardown. */
    {
        unsigned suspend;
        for(suspend=0;suspend<2;++suspend) {
            reset(BC250_SINK_DP);
            CHECK(commit()==STATUS_SUCCESS);
            balanced();
            dsc_rx_enable_calls=pcon_reset_calls=event_count=boundary_steps=0;
            link.UsedDsc=link.UsedPconFrl=TRUE;
            link.DscGeneration=link.PconGeneration=observed_generation;
            dp_stream_active=1;
            fail_step=suspend?1u:3u;
            CHECK((suspend?ConnectorLinkSuspend(&device):ConnectorLinkDisable(&device,observed_generation))==
                STATUS_IO_DEVICE_ERROR);
            CHECK(fault_triggered && dp_stream_active && event_total("dp-blank")==1);
            CHECK(!dsc_rx_enable_calls && !pcon_reset_calls && link.UsedDsc && link.UsedPconFrl);
            CHECK(!link.Suspended && !link.Current.Valid);
            balanced();
        }
    }
    /* A generation revoked during AUX open cannot receive a DSC write. */
    reset(BC250_SINK_DP);
    CHECK(commit()==STATUS_SUCCESS);
    dsc_rx_enable_calls=pcon_reset_calls=event_count=boundary_steps=0;
    link.UsedDsc=link.UsedPconFrl=TRUE;
    link.DscGeneration=link.PconGeneration=observed_generation;
    cancel_step=2;
    CHECK(ConnectorLinkSuspend(&device)==STATUS_RETRY);
    CHECK(fault_triggered && !dsc_rx_enable_calls && !pcon_reset_calls);
    CHECK(link.UsedDsc && link.UsedPconFrl && !link.Current.Valid);
    CHECK(!link.Suspended && !link.Aux.Open);
    balanced();

    /* Simulate the invalidated generation after draining the connector for D3. */
    reset(BC250_SINK_DP);
    CHECK(commit()==STATUS_SUCCESS);
    dsc_rx_enable_calls=pcon_reset_calls=event_count=0;
    link.UsedDsc=link.UsedPconFrl=TRUE;
    link.DscGeneration=link.PconGeneration=observed_generation;
    ++observed_generation;
    CHECK(ConnectorLinkSuspend(&device)==STATUS_RETRY);
    CHECK(link.UsedDsc && link.DscGeneration!=observed_generation && !link.Current.Valid);
    CHECK(event_total("dp-blank")==1 && !dsc_rx_enable_calls && !pcon_reset_calls);
    balanced();

    /* Keep an unresolved receiver after a write failure. Release the primary writer. */
    reset(BC250_SINK_DP);
    CHECK(commit()==STATUS_SUCCESS);
    link.UsedDsc=link.UsedPconFrl=TRUE;
    link.DscGeneration=link.PconGeneration=observed_generation;
    dsc_rx_enable_calls=pcon_reset_calls=event_count=0;
    dsc_rx_fail_write=1;
    CHECK(ConnectorLinkSuspend(&device)==STATUS_IO_DEVICE_ERROR);
    dsc_rx_fail_write=0;
    CHECK(event_total("dp-blank")==1 && dsc_rx_enable_calls==1 && !pcon_reset_calls);
    CHECK(link.UsedDsc && link.UsedPconFrl && !link.Current.Valid && !link.Suspended);
    balanced();

    /* Direct DP SST Handoff with UsedDsc == TRUE on a DSC-only timing (> 8-bit uncompressed link cap)
     * falls back to the uncompressed 1920x1080 target instead of recommitting the DSC-only timing. */
    {
        BC250_LINK_HANDOFF h;
        reset(BC250_SINK_DP);
        dsc_rx_enable_calls = 0u; dsc_rx_enable_last = 0xFFu;
        CHECK(commit() == STATUS_SUCCESS);
        balanced();
        link.UsedDsc = TRUE;
        link.DscGeneration = observed_generation;
        link.Current.Timing.HActive = 3840ul;
        link.Current.Timing.VActive = 2160ul;
        link.Current.Timing.PixelClockKhz = 1276000ul;
        CHECK(ConnectorLinkHandoff(&device, &h) == STATUS_SUCCESS);
        balanced();
        CHECK(h.Width == 1920ul && h.Height == 1080ul && !link.UsedDsc && dsc_rx_enable_calls == 1u);

        /* When no uncompressed target fits 8-bit link capacity, Handoff refuses cleanly with NO_TARGET. */
        reset(BC250_SINK_DP);
        CHECK(commit() == STATUS_SUCCESS);
        balanced();
        link.UsedDsc = TRUE;
        link.DscGeneration = observed_generation;
        link.Current.Timing.PixelClockKhz = 1276000ul;
        snapshot.Sink.Targets[0].PixelClockKhz = 1276000ul;
        CHECK(ConnectorLinkHandoff(&device, &h) == STATUS_NOT_SUPPORTED);
        CHECK(h.Action == BC250_LINK_HANDOFF_NO_TARGET);
    }
}

static void cec_setup_connected(ULONG generation, uint8_t caps, uint16_t phys)
{
    KIRQL irql;
    cec_mock_enabled = 1;
    cec_mock_fail_aux = 0;
    memset(cec_dpcd, 0, sizeof(cec_dpcd));
    cec_dpcd[0x00] = caps;
    cec_esi_irq = 0u;
    cec_ctrl_writes = cec_la_writes = cec_tx_submits = 0u;
    cec_last_ctrl = 0u;
    cec_last_la = 0u;
    cec_rx_queue_len = cec_rx_queue_head = 0u;
    KeAcquireSpinLock(&device.Connector.CecLock, &irql);
    Bc250DpCecStateInit(&device.Connector.Cec);
    Bc250DpCecStateAttach(&device.Connector.Cec, generation, 1, 1, caps,
        (phys != BC250_DP_CEC_PHYS_INVALID) ? 1 : 0, phys);
    KeReleaseSpinLock(&device.Connector.CecLock, irql);
}

static void cec_queue_rx_frame(const unsigned char* bytes, unsigned char len)
{
    CHECK(len >= 1u && len <= 16u && cec_rx_queue_len < 16u);
    if(!(cec_dpcd[0x04] & DP_CEC_RX_MESSAGE_INFO_VALID)) {
        memcpy(&cec_dpcd[0x10], bytes, len);
        cec_dpcd[0x02] = (unsigned char)(((len - 1u) & 0x0Fu) | DP_CEC_RX_MESSAGE_ENDED);
        cec_dpcd[0x04] |= DP_CEC_RX_MESSAGE_INFO_VALID;
        cec_esi_irq |= DP_CEC_IRQ;
    } else {
        memcpy(cec_rx_queue_data[cec_rx_queue_len], bytes, len);
        cec_rx_queue_sizes[cec_rx_queue_len] = len;
        ++cec_rx_queue_len;
    }
}

static void cec_lifecycle(void)
{
    D3DDDI_ESCAPEFLAGS swFlags = {0}, hwFlags = {0};
    BC250_ESCAPE_CEC req;
    swFlags.NoAdapterSynchronization = 1;
    hwFlags.HardwareAccess = 1;

    /* 1. ConnectorCecRequest ABI, Reserved, EscapeFlags, Admin, Rundown, and no-Data-write-at-DISPATCH checks. */
    reset(BC250_SINK_DP);
    CHECK(commit() == STATUS_SUCCESS);
    balanced();
    cec_setup_connected(observed_generation,
        BC250_DP_CEC_CAP_TUNNELING | BC250_DP_CEC_CAP_SNOOPING | BC250_DP_CEC_CAP_MULTI_LA, 0x1000u);

    /* Bad ABI -> refused. */
    memset(&req, 0, sizeof(req));
    req.Magic = BC250_ESCAPE_MAGIC; req.Command = BC250_ESCAPE_RUN_CEC;
    req.AbiVersion = BC250_CEC_ABI + 1u; req.Op = BC250_CEC_OP_QUERY_INFO;
    ConnectorCecRequest(&device, &req, FALSE, swFlags.Value);
    CHECK(req.Status == BC250_ESCAPE_STATUS_REFUSED && req.NtStatus == (ULONG)STATUS_INVALID_PARAMETER);

    /* Non-zero Reserved[0] or Reserved[1] -> refused. */
    memset(&req, 0, sizeof(req));
    req.Magic = BC250_ESCAPE_MAGIC; req.Command = BC250_ESCAPE_RUN_CEC;
    req.AbiVersion = BC250_CEC_ABI; req.Op = BC250_CEC_OP_QUERY_INFO;
    req.Reserved[0] = 1u;
    ConnectorCecRequest(&device, &req, FALSE, swFlags.Value);
    CHECK(req.Status == BC250_ESCAPE_STATUS_REFUSED && req.NtStatus == (ULONG)STATUS_INVALID_PARAMETER);

    memset(&req, 0, sizeof(req));
    req.Magic = BC250_ESCAPE_MAGIC; req.Command = BC250_ESCAPE_RUN_CEC;
    req.AbiVersion = BC250_CEC_ABI; req.Op = BC250_CEC_OP_QUERY_INFO;
    req.Reserved[1] = 2u;
    ConnectorCecRequest(&device, &req, FALSE, swFlags.Value);
    CHECK(req.Status == BC250_ESCAPE_STATUS_REFUSED && req.NtStatus == (ULONG)STATUS_INVALID_PARAMETER);

    /* Wrong EscapeFlags for SW op vs HW op -> refused. */
    memset(&req, 0, sizeof(req));
    req.Magic = BC250_ESCAPE_MAGIC; req.Command = BC250_ESCAPE_RUN_CEC;
    req.AbiVersion = BC250_CEC_ABI; req.Op = BC250_CEC_OP_QUERY_INFO;
    ConnectorCecRequest(&device, &req, TRUE, hwFlags.Value);
    CHECK(req.Status == BC250_ESCAPE_STATUS_REFUSED && req.NtStatus == (ULONG)STATUS_INVALID_PARAMETER);

    memset(&req, 0, sizeof(req));
    req.Magic = BC250_ESCAPE_MAGIC; req.Command = BC250_ESCAPE_RUN_CEC;
    req.AbiVersion = BC250_CEC_ABI; req.Op = BC250_CEC_OP_SET_CONFIG;
    ConnectorCecRequest(&device, &req, TRUE, swFlags.Value);
    CHECK(req.Status == BC250_ESCAPE_STATUS_REFUSED && req.NtStatus == (ULONG)STATUS_INVALID_PARAMETER);

    /* Non-admin rejected for POP_RX / SET_CONFIG / TRANSMIT, allowed for QUERY_INFO. */
    memset(&req, 0, sizeof(req));
    req.Magic = BC250_ESCAPE_MAGIC; req.Command = BC250_ESCAPE_RUN_CEC;
    req.AbiVersion = BC250_CEC_ABI; req.Op = BC250_CEC_OP_POP_RX;
    ConnectorCecRequest(&device, &req, FALSE, swFlags.Value);
    CHECK(req.Status == BC250_ESCAPE_STATUS_NOT_ADMIN && req.NtStatus == (ULONG)STATUS_ACCESS_DENIED);

    memset(&req, 0, sizeof(req));
    req.Magic = BC250_ESCAPE_MAGIC; req.Command = BC250_ESCAPE_RUN_CEC;
    req.AbiVersion = BC250_CEC_ABI; req.Op = BC250_CEC_OP_SET_CONFIG;
    ConnectorCecRequest(&device, &req, FALSE, hwFlags.Value);
    CHECK(req.Status == BC250_ESCAPE_STATUS_NOT_ADMIN && req.NtStatus == (ULONG)STATUS_ACCESS_DENIED);

    /* Rundown failure on QUERY_INFO returns STATUS_DEVICE_NOT_READY. */
    rundown_fail = 1;
    memset(&req, 0, sizeof(req));
    req.Magic = BC250_ESCAPE_MAGIC; req.Command = BC250_ESCAPE_RUN_CEC;
    req.AbiVersion = BC250_CEC_ABI; req.Op = BC250_CEC_OP_QUERY_INFO;
    ConnectorCecRequest(&device, &req, FALSE, swFlags.Value);
    CHECK(req.Status == BC250_ESCAPE_STATUS_REFUSED && req.NtStatus == (ULONG)STATUS_DEVICE_NOT_READY);
    rundown_fail = 0;

    /* QUERY_INFO succeeds non-admin AND never touches Data at DISPATCH_LEVEL under CecLock. */
    memset(&req, 0, sizeof(req));
    req.Magic = BC250_ESCAPE_MAGIC; req.Command = BC250_ESCAPE_RUN_CEC;
    req.AbiVersion = BC250_CEC_ABI; req.Op = BC250_CEC_OP_QUERY_INFO;
    cec_guarded_data = &req;
    cec_guarded_snap = req;
    ConnectorCecRequest(&device, &req, FALSE, swFlags.Value);
    cec_guarded_data = NULL;
    CHECK(req.Status == BC250_ESCAPE_STATUS_DONE && req.NtStatus == (ULONG)STATUS_SUCCESS);
    CHECK(req.Version == BC250_KMD_VERSION && req.PhysAddr == 0x1000u && req.Generation == observed_generation);
    CHECK((req.Flags & (BC250_CEC_FLAG_SUPPORTED | BC250_CEC_FLAG_CONNECTED | BC250_CEC_FLAG_HAS_PHYS_ADDR |
                        BC250_CEC_FLAG_SNOOPING_CAP | BC250_CEC_FLAG_MULTI_LA_CAP)) ==
          (BC250_CEC_FLAG_SUPPORTED | BC250_CEC_FLAG_CONNECTED | BC250_CEC_FLAG_HAS_PHYS_ADDR |
           BC250_CEC_FLAG_SNOOPING_CAP | BC250_CEC_FLAG_MULTI_LA_CAP));
    CHECK(rundown_refs == 0u);

    /* 2. SET_CONFIG + TRANSMIT (with CecLock guard on Data) + RX overflow propagation via ConnectorLinkCheck. */
    memset(&req, 0, sizeof(req));
    req.Magic = BC250_ESCAPE_MAGIC; req.Command = BC250_ESCAPE_RUN_CEC;
    req.AbiVersion = BC250_CEC_ABI; req.Op = BC250_CEC_OP_SET_CONFIG;
    req.ConfigFlags = BC250_CEC_CFG_ENABLE | BC250_CEC_CFG_SNOOPING;
    req.LogicalAddrMask = 0x0010u;
    cec_guarded_data = &req;
    cec_guarded_snap = req;
    ConnectorCecRequest(&device, &req, TRUE, hwFlags.Value);
    cec_guarded_data = NULL;
    CHECK(req.Status == BC250_ESCAPE_STATUS_DONE && req.NtStatus == (ULONG)STATUS_SUCCESS);
    CHECK((req.Flags & (BC250_CEC_FLAG_ENABLED | BC250_CEC_FLAG_SNOOPING_ON)) ==
          (BC250_CEC_FLAG_ENABLED | BC250_CEC_FLAG_SNOOPING_ON));
    CHECK(req.LogicalAddrMask == 0x0010u && cec_last_la == 0x0010u);
    CHECK(cec_dpcd[0x01] == (DP_CEC_TUNNELING_ENABLE | DP_CEC_SNOOPING_ENABLE));
    balanced();

    /* TRANSMIT 2-byte message. */
    memset(&req, 0, sizeof(req));
    req.Magic = BC250_ESCAPE_MAGIC; req.Command = BC250_ESCAPE_RUN_CEC;
    req.AbiVersion = BC250_CEC_ABI; req.Op = BC250_CEC_OP_TRANSMIT;
    req.MsgLen = 2u; req.Msg[0] = 0x40u; req.Msg[1] = 0x04u; req.TxRetries = 2u;
    cec_guarded_data = &req;
    cec_guarded_snap = req;
    ConnectorCecRequest(&device, &req, TRUE, hwFlags.Value);
    cec_guarded_data = NULL;
    CHECK(req.Status == BC250_ESCAPE_STATUS_DONE && req.NtStatus == (ULONG)STATUS_SUCCESS);
    CHECK(req.TxStatus == BC250_CEC_TX_OK && req.TxCount == 1u && cec_tx_submits == 1u);
    balanced();

    /* Non-DCN-2.01 backends fail closed on hardware CEC ops with zero AUX writes while SW query still works. */
    {
        static const BC250_DISPLAY_BACKEND blockedBackends[2] = {
            BC250_DISPLAY_BACKEND_NONE, BC250_DISPLAY_BACKEND_DCN_3_1_4
        };
        unsigned bi;
        for (bi = 0; bi < 2u; ++bi) {
            unsigned prevCtrl = cec_ctrl_writes, prevTx = cec_tx_submits;
            device.DisplayBackend = blockedBackends[bi];
            memset(&req, 0, sizeof(req));
            req.Magic = BC250_ESCAPE_MAGIC; req.Command = BC250_ESCAPE_RUN_CEC;
            req.AbiVersion = BC250_CEC_ABI; req.Op = BC250_CEC_OP_SET_CONFIG;
            req.ConfigFlags = BC250_CEC_CFG_ENABLE; req.LogicalAddrMask = 0x0010u;
            ConnectorCecRequest(&device, &req, TRUE, hwFlags.Value);
            CHECK(req.Status == BC250_ESCAPE_STATUS_REFUSED && req.NtStatus == (ULONG)STATUS_NOT_SUPPORTED);
            CHECK(cec_ctrl_writes == prevCtrl && cec_tx_submits == prevTx);

            memset(&req, 0, sizeof(req));
            req.Magic = BC250_ESCAPE_MAGIC; req.Command = BC250_ESCAPE_RUN_CEC;
            req.AbiVersion = BC250_CEC_ABI; req.Op = BC250_CEC_OP_TRANSMIT;
            req.MsgLen = 2u; req.Msg[0] = 0x40u; req.Msg[1] = 0x04u;
            ConnectorCecRequest(&device, &req, TRUE, hwFlags.Value);
            CHECK(req.Status == BC250_ESCAPE_STATUS_REFUSED && req.NtStatus == (ULONG)STATUS_NOT_SUPPORTED);
            CHECK(cec_ctrl_writes == prevCtrl && cec_tx_submits == prevTx);

            memset(&req, 0, sizeof(req));
            req.Magic = BC250_ESCAPE_MAGIC; req.Command = BC250_ESCAPE_RUN_CEC;
            req.AbiVersion = BC250_CEC_ABI; req.Op = BC250_CEC_OP_QUERY_INFO;
            ConnectorCecRequest(&device, &req, FALSE, swFlags.Value);
            CHECK(req.Status == BC250_ESCAPE_STATUS_DONE && req.NtStatus == (ULONG)STATUS_SUCCESS);
        }
        device.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_2_01;
        memset(&req, 0, sizeof(req));
        req.Magic = BC250_ESCAPE_MAGIC; req.Command = BC250_ESCAPE_RUN_CEC;
        req.AbiVersion = BC250_CEC_ABI; req.Op = BC250_CEC_OP_QUERY_INFO;
        ConnectorCecRequest(NULL, &req, FALSE, swFlags.Value);
        CHECK(req.Status == BC250_ESCAPE_STATUS_REFUSED && req.NtStatus == (ULONG)STATUS_INVALID_PARAMETER);
        ConnectorCecRequest(&device, NULL, FALSE, swFlags.Value);
        CHECK(rundown_refs == 0u);
    }

    /* Queue 10 RX frames (> 8 ring depth) in mock DPCD, harvest via ConnectorLinkCheck (one frame per IRQ),
     * and verify RxRingOverflows, RxCount, NextRxSeq propagate cleanly without clobbering link.Failure/Step. */
    {
        unsigned i;
        link.Step = BC250_LINK_PIPE;
        link.Failure.Status = STATUS_DEVICE_DATA_ERROR;
        for(i = 0u; i < 10u; ++i) {
            unsigned char frame[2];
            frame[0] = 0x04u;
            frame[1] = (unsigned char)(0xA0u + i);
            cec_queue_rx_frame(frame, 2u);
            event_count = 0u;
            CHECK(ConnectorLinkCheck(&device, &snapshot.Sink, observed_generation) == STATUS_SUCCESS);
        }
        CHECK(link.Step == BC250_LINK_PIPE && link.Failure.Status == STATUS_DEVICE_DATA_ERROR);
        CHECK(device.Connector.Cec.RxCount == 10u && device.Connector.Cec.RxRingOverflows == 2u);
        CHECK(device.Connector.Cec.RxCountQueued == 8u && device.Connector.Cec.NextRxSeq == 11u);
        /* Pop first queued frame -> must be frame index 2 (0xA2, Seq 3) after 2 ring overflows. */
        memset(&req, 0, sizeof(req));
        req.Magic = BC250_ESCAPE_MAGIC; req.Command = BC250_ESCAPE_RUN_CEC;
        req.AbiVersion = BC250_CEC_ABI; req.Op = BC250_CEC_OP_POP_RX;
        ConnectorCecRequest(&device, &req, TRUE, swFlags.Value);
        CHECK(req.Status == BC250_ESCAPE_STATUS_DONE && req.MsgLen == 2u);
        CHECK(req.Msg[0] == 0x04u && req.Msg[1] == 0xA2u && req.RxSeq == 3u);
        CHECK(req.RxQueued == 7u && req.RxRingOverflows == 2u && req.RxCount == 10u);
        /* Direct CecCommitDeltaLocked single-batch overflow propagation (>8 frames in CecWork). */
        CecSnapshotBeginLocked(&link);
        for(i = 0u; i < 10u; ++i) {
            unsigned char frame[2];
            frame[0] = 0x04u;
            frame[1] = (unsigned char)(0xB0u + i);
            Bc250DpCecPushRx(&link.CecWork, frame, 2u, 0x81u, 1000ull + i);
        }
        CHECK(link.CecWork.RxRingOverflows == 2u && link.CecWork.RxCountQueued == 8u);
        CecCommitDeltaLocked(&link, observed_generation, FALSE, FALSE, FALSE);
        /* Previous 7 queued + 8 pushed -> 7 more wraps on dst, plus 2 propagated from CecWork = 2 + 2 + 7 = 11 wraps,
         * RxCount = 10 + 2 + 8 = 20, NextRxSeq = 11 + 2 + 8 = 21. */
        CHECK(device.Connector.Cec.RxCount == 20u && device.Connector.Cec.RxRingOverflows == 11u);
        CHECK(device.Connector.Cec.RxCountQueued == 8u && device.Connector.Cec.NextRxSeq == 21u);
        /* CEC AUX error during ConnectorLinkCheck must NOT turn a healthy DP link check into STATUS_RETRY. */
        cec_mock_fail_aux = 1;
        event_count = 0u;
        CHECK(ConnectorLinkCheck(&device, &snapshot.Sink, observed_generation) == STATUS_SUCCESS);
        CHECK(link.Step == BC250_LINK_PIPE && link.Failure.Status == STATUS_DEVICE_DATA_ERROR);
        cec_mock_fail_aux = 0;
        balanced();
    }

    /* 3. ConnectorLinkSuspend after ConnectorDrain (ConnectorGenerationCurrent == FALSE!):
     * MUST still write DP_CEC_TUNNELING_CONTROL (0x3001) = 0 on ACTIVE link, then Resume restores it. */
    observed_generation = link.Generation + 1u; /* mimic ConnectorDrain advancing Generation */
    cec_ctrl_writes = 0u;
    event_count = 0u;
    CHECK(ConnectorLinkSuspend(&device) == STATUS_SUCCESS);
    balanced();
    CHECK(cec_ctrl_writes >= 1u && cec_dpcd[0x01] == 0u);
    CHECK(device.Connector.Cec.Suspended == 1u && device.Connector.Cec.Enabled == 0u);
    CHECK(device.Connector.Cec.DesiredEnabled == 1u && device.Connector.Cec.DesiredSnooping == 1u);

    /* Resume on same sink generation restores CEC enable, snooping, and LA mask. */
    observed_generation = 9u;
    cec_ctrl_writes = cec_la_writes = 0u;
    event_count = 0u;
    CHECK(ConnectorLinkResume(&device, 9u) == STATUS_SUCCESS);
    balanced();
    CHECK(cec_ctrl_writes >= 1u && cec_la_writes >= 1u);
    CHECK(cec_dpcd[0x01] == (DP_CEC_TUNNELING_ENABLE | DP_CEC_SNOOPING_ENABLE));
    CHECK(cec_last_la == 0x0010u && device.Connector.Cec.Enabled == 1u && device.Connector.Cec.Suspended == 0u);

    /* 4. ConnectorLinkSuspend on an INACTIVE link (!link.Active) with CEC enabled and stale generation:
     * MUST still write 0x3001 = 0 so sink CEC tunneling does not stay active across sleep. */
    link.Active = FALSE;
    observed_generation = link.Generation + 1u;
    cec_ctrl_writes = 0u;
    event_count = 0u;
    CHECK(ConnectorLinkSuspend(&device) == STATUS_SUCCESS);
    balanced();
    CHECK(cec_ctrl_writes >= 1u && cec_dpcd[0x01] == 0u && device.Connector.Cec.Suspended == 1u);

    /* 5. ConnectorLinkRelease MUST disable CEC hardware (0x3001 = 0, LA = 0) BEFORE detaching state. */
    reset(BC250_SINK_DP);
    CHECK(commit() == STATUS_SUCCESS);
    balanced();
    cec_setup_connected(observed_generation,
        BC250_DP_CEC_CAP_TUNNELING | BC250_DP_CEC_CAP_MULTI_LA, 0x2000u);
    memset(&req, 0, sizeof(req));
    req.Magic = BC250_ESCAPE_MAGIC; req.Command = BC250_ESCAPE_RUN_CEC;
    req.AbiVersion = BC250_CEC_ABI; req.Op = BC250_CEC_OP_SET_CONFIG;
    req.ConfigFlags = BC250_CEC_CFG_ENABLE; req.LogicalAddrMask = 0x0040u;
    ConnectorCecRequest(&device, &req, TRUE, hwFlags.Value);
    CHECK(req.Status == BC250_ESCAPE_STATUS_DONE && cec_dpcd[0x01] == DP_CEC_TUNNELING_ENABLE && cec_last_la == 0x0040u);
    cec_ctrl_writes = cec_la_writes = 0u;
    event_count = 0u;
    CHECK(ConnectorLinkRelease(&device) == STATUS_SUCCESS);
    CHECK(cec_ctrl_writes >= 1u && cec_dpcd[0x01] == 0u && cec_last_la == 0u);
    CHECK(device.Connector.Cec.Connected == 0u && device.Connector.Cec.Enabled == 0u &&
          device.Connector.Cec.PhysAddr == BC250_DP_CEC_PHYS_INVALID);
    /* A hot unplug takes the adapter away too. */
    reset(BC250_SINK_DP);
    CHECK(commit() == STATUS_SUCCESS);
    cec_setup_connected(observed_generation, BC250_DP_CEC_CAP_TUNNELING, 0x2000u);
    CHECK(device.Connector.Cec.Connected == 1u);
    CHECK(ConnectorLinkDisable(&device, 7u) == STATUS_SUCCESS);
    balanced();
    CHECK(device.Connector.Cec.Connected == 0u && device.Connector.Cec.PhysAddr == BC250_DP_CEC_PHYS_INVALID);
    cec_mock_enabled = 0;
}

static void failed_aux_open(void)
{
    unsigned begin=checks,bad=failures;
    BC250_ESCAPE_CEC req;

    /* 1. ConnectorLinkDisarmVrrLocked */
    reset(BC250_SINK_DP);
    link.UsedVrr=TRUE;link.UsedDpMsaIgnore=TRUE;
    Begin(&link,observed_generation,TRUE);
    fail_step=boundary_steps+1u;fault_triggered=0;
    ConnectorLinkDisarmVrrLocked(&link,&device,TRUE);
    End(&link);
    CHECK(fault_triggered && !aux_open && !link.Aux.Open && dp_msa_ignore_writes==0u);

    /* 2. ConnectorLinkDisarmPconLocked */
    reset(BC250_SINK_DP);
    pcon_reset_calls=0u;
    link.UsedPconFrl=TRUE;link.PconGeneration=observed_generation;
    Begin(&link,observed_generation,TRUE);
    fail_step=boundary_steps+1u;fault_triggered=0;
    ConnectorLinkDisarmPconLocked(&link);
    End(&link);
    CHECK(fault_triggered && !aux_open && !link.Aux.Open && pcon_reset_calls==0u);

    /* 3. ConnectorLinkDisarmDscLocked */
    reset(BC250_SINK_DP);
    dsc_rx_enable_calls=0u;
    link.UsedDsc=TRUE;link.DscGeneration=observed_generation;
    Begin(&link,observed_generation,TRUE);
    fail_step=boundary_steps+1u;fault_triggered=0;
    ConnectorLinkDisarmDscLocked(&link);
    End(&link);
    CHECK(fault_triggered && !aux_open && !link.Aux.Open && dsc_rx_enable_calls==0u);

    /* 4. CecSuspendLocked */
    reset(BC250_SINK_DP);
    cec_setup_connected(observed_generation,BC250_DP_CEC_CAP_TUNNELING|BC250_DP_CEC_CAP_MULTI_LA,0x2000u);
    device.Connector.Cec.Enabled=1u;device.Connector.Cec.DesiredEnabled=1u;
    Begin(&link,observed_generation,TRUE);
    fail_step=boundary_steps+1u;fault_triggered=0;
    CecSuspendLocked(&link,TRUE);
    End(&link);
    CHECK(fault_triggered && !aux_open && !link.Aux.Open && cec_ctrl_writes==0u);

    /* 5. CecResumeReapplyAuxLocked */
    reset(BC250_SINK_DP);
    cec_setup_connected(observed_generation,BC250_DP_CEC_CAP_TUNNELING|BC250_DP_CEC_CAP_MULTI_LA,0x2000u);
    device.Connector.Cec.DesiredEnabled=1u;device.Connector.Cec.Suspended=1u;
    Begin(&link,observed_generation,TRUE);
    fail_step=boundary_steps+1u;fault_triggered=0;
    CecResumeReapplyAuxLocked(&link,observed_generation);
    End(&link);
    CHECK(fault_triggered && !aux_open && !link.Aux.Open && cec_ctrl_writes==0u);

    /* 6. CecDisableOnReleaseLocked */
    reset(BC250_SINK_DP);
    cec_setup_connected(observed_generation,BC250_DP_CEC_CAP_TUNNELING|BC250_DP_CEC_CAP_MULTI_LA,0x2000u);
    device.Connector.Cec.Enabled=1u;link.Generation=observed_generation;
    fail_step=boundary_steps+1u;fault_triggered=0;
    CecDisableOnReleaseLocked(&link);
    CHECK(fault_triggered && !aux_open && !link.Aux.Open && cec_ctrl_writes==0u);

    /* 7. ConnectorCecRequest */
    {
        D3DDDI_ESCAPEFLAGS hwFlags = {0};
        hwFlags.HardwareAccess = 1;
        reset(BC250_SINK_DP);
        CHECK(commit()==STATUS_SUCCESS);balanced();
        cec_setup_connected(observed_generation,BC250_DP_CEC_CAP_TUNNELING|BC250_DP_CEC_CAP_MULTI_LA,0x2000u);
        memset(&req,0,sizeof(req));
        req.Magic=BC250_ESCAPE_MAGIC;req.Command=BC250_ESCAPE_RUN_CEC;
        req.AbiVersion=BC250_CEC_ABI;req.Op=BC250_CEC_OP_SET_CONFIG;
        req.ConfigFlags=BC250_CEC_CFG_ENABLE;req.LogicalAddrMask=0x0040u;
        fail_step=boundary_steps+1u;fault_triggered=0;
        ConnectorCecRequest(&device,&req,TRUE,hwFlags.Value);
        CHECK(fault_triggered && !aux_open && !link.Aux.Open && cec_ctrl_writes==0u && req.Status!=BC250_ESCAPE_STATUS_DONE);
        cec_mock_enabled=0;
    }

    /* 8. Apply VRR rollback branch when Bc250OptcSetDrr fails and rollback AUX open fails */
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    {
        unsigned k,found=0;
        reset(BC250_SINK_DP);
        snapshot.Sink.Info.Reason=BC250_EDID_OK;
        snapshot.Sink.ExtCaps.IgnoreMsaTiming=1;
        snapshot.Sink.ExtCaps.AdaptiveSyncSdp=1;
        snapshot.Sink.Info.HasFreeSync=1;
        snapshot.Sink.Info.FreeSyncVersion=2;
        snapshot.Sink.Info.FreeSyncMinHz=40ul;
        snapshot.Sink.Info.FreeSyncMaxHz=144ul;
        drr_fail=1;
        CHECK(commit()==STATUS_SUCCESS);balanced();
        CHECK(dp_msa_ignore_writes==2u && !aux_open);
        for(k=boundary_steps;k>=1u;--k) {
            reset(BC250_SINK_DP);
            snapshot.Sink.Info.Reason=BC250_EDID_OK;
            snapshot.Sink.ExtCaps.IgnoreMsaTiming=1;
            snapshot.Sink.ExtCaps.AdaptiveSyncSdp=1;
            snapshot.Sink.Info.HasFreeSync=1;
            snapshot.Sink.Info.FreeSyncVersion=2;
            snapshot.Sink.Info.FreeSyncMinHz=40ul;
            snapshot.Sink.Info.FreeSyncMaxHz=144ul;
            drr_fail=1;fail_step=k;fault_triggered=0;
            if(commit()==STATUS_SUCCESS && fault_triggered && dp_msa_ignore_writes==1u) {
                CHECK(!aux_open && !link.Aux.Open);
                found=1;break;
            }
        }
        CHECK(found==1u);
    }
#endif
    printf("failed aux open: %u checks, %u failures\n",checks-begin,failures-bad);
}

int main(void)
{
    setvbuf(stdout,NULL,_IONBF,0);   /* a FAIL line stays readable when a later case crashes on what it left */
    end_failure_propagation();
    // First mode commit is allowed to program a running pipe and surface, but
    // it neither grants OS visibility nor leaves a second DPG blank behind.
    {unsigned kind;for(kind=BC250_SINK_DP;kind<=BC250_SINK_DVI;++kind) {
        reset(kind);device.StartVisibilityPending=1;device.SourceVisible=FALSE;otg_blank=1;
        CHECK(commit()==STATUS_SUCCESS);balanced();
        CHECK(device.StartVisibilityPending && !device.SourceVisible && otg_blank);
        CHECK(link.Active && device.ModeActive && !plane_blank && !output_black);
    }}
    prepare_cleanup_preserved();
    programmed_clock_bound();
    plan_refusal_named();
    psp_session_controls();
    distinct_recovery_target();
    atom_write_decisions();
    failure_detail_scope();
    detached_recovery_record();
    diagnostic_wrap_replay();
    inherited_journal_controls();
    callback_error_retention();
    cold_retry_and_cancel();
    cold_recovery();
    cold_prepare();
    release_then_fresh_start();
    success();refusal();failure_sweep();rollback();cancellation_and_power();disable_suspend_resume();failed_disable_generation();changed_sink_resume();ownership_and_cleanup();retained_aux_journal();
    detach_before_apply();
    hardware_pointer();
    keep_breadcrumbs();
    release_handoff();
    hbr2_admission();hbr2_commit();hbr2_training_fallback();dto_check();dto_window();inherited_hbr2();
    philips_hbr2();
    field_dp_monitors();
    plan_classes();
    commit_result_outcomes();
    preserve_inherited_compare();
    blank_until_plane();
    bridge_path();
    mode_taken_away();
    commit_refused();
    commit_recovery();
    s4_inactive_dp_stream_blank();
    hdr10_lifecycle();
    vrr_lifecycle();
    adopted_picture_vrr();
    adopted_picture_sound();
    replacement_refused();
    replacement_rolled_back();
    replacement_retry_lost();replacement_blank_failure();replacement_not_kept();
    pcon_lifecycle();
    apply_sequence();
    apply_failures();
    apply_visibility();
    apply_converter();
    apply_vrr();
    dsc_lifecycle();dsc_suspend_guards();dsc_power_down();
    cec_lifecycle();
    failed_aux_open();
    printf("connector transaction: %u checks, %u failures (software boundary model)\n",checks,failures);
    return failures?1:0;
}



