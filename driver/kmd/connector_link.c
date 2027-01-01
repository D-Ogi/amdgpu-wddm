/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// One passive owner for DCN201's physical pipe and connector. Discovery publishes
// immutable capabilities; only a pinned VidPN commit changes timing. No ATOM or
// DML work runs while a spin lock or FAST_MUTEX raises IRQL.
#include "bc250kmd.h"
#include "regs.generated.h"
#include "dcn_2_0_1_sh_mask.h"
#include "atom_firmware.h"
#include "hdmi_link.h"
#include "dcn_translate.h"
#include "connector_surface.h"
#include "plane_format.h"
#include "display_modes.h"      // BD-407: the plan classes of a source mode, and the pitch rule of a primary
#include "dpaux.h"
#include "dcn_caps.h"
#include "hdr10_policy.h"
#include "vrr_policy.h"
#include "pcon_policy.h"
#include "dsc_policy.h"
#include "../shim/bc250_link_atom.h"
#include "../shim/bc250_link_regs.h"
#include "../shim/bc250_hdmi_link.h"
#include "../shim/bc250_dcn201_pipe.h"
#include "../shim/bc250_optc.h"
#include "../shim/bc250_dp_train.h"
#include "../shim/bc250_dp_pcon.h"
#include "../shim/bc250_dp_cec.h"
#include "../shim/bc250_dp_phy.h"
#include "../shim/bc250_dp_stream.h"
#include "../shim/dpcd_constants.inc"
#include "dcn_overlay.h"

// BD-139: the EDID parser keeps exactly the timings the fastest DP route can carry.
C_ASSERT(BC250_TARGET_MAX_PIXEL_KHZ==BC250_DP_MAX_PIXEL_KHZ);

#define LINK_TAG 'kL2B'
#define LINK_WORK_TAG 'wL2B'
#define LINK_DEADLINE_US 2000000ull
#define LINK_CLEANUP_US 300000ull

// BD-177: which check of the plan refused a target. Six of them answer the same STATUS_NOT_SUPPORTED, and the
// ring budget is one line per refused target, so the line has to name the check instead of leaving the reader to
// guess. LINK_PLAN_OPTC carries the term of the OPTC gate and the two numbers it compared.
enum link_plan_check {
    LINK_PLAN_OK = 0,
    LINK_PLAN_TIMING,           // the descriptor itself (Bc250TargetTimingValid)
    LINK_PLAN_CLOCK_FLOOR,      // pixel clock under 25 MHz
    LINK_PLAN_CLOCK_SINK,       // above what this sink says it takes
    LINK_PLAN_CLOCK_CEILING,    // above the validated output range of this driver
    LINK_PLAN_EXTENT,           // active size outside the display IP target extent cap
    LINK_PLAN_PITCH,            // no pitch, or the primary would not fit the framebuffer
    LINK_PLAN_CLOCKS,           // the DCN201 clock read failed
    LINK_PLAN_XSTATE,           // the floating-point state could not be saved for DML
    LINK_PLAN_DML_CALL,         // Bc250Dml201Plan returned a failure
    LINK_PLAN_DML_INVALID,      // it returned without a valid plan
    LINK_PLAN_OPTC,             // the OPTC admission gate (bc250_optc.h names the term)
    LINK_PLAN_SCALER,           // the identity transform was refused
    LINK_PLAN_LINK_RATE,        // BD-139: no DP rate under this sink's ceiling carries it (a faster training failed)
    LINK_PLAN_DTO,              // BD-139: above the DP DTO reference, after a measured refresh there disagreed
    LINK_PLAN_DTO_WINDOW,       // GitHub #45 review: above the DP DTO reference at a refresh no measurement checks
    LINK_PLAN_WIRE_HDR10,       // Wave D1c: 10 bpc / HDR10 wire requested without IP/sink/link support
    LINK_PLAN_PCON_FRL,         // Wave D3: DP->HDMI 2.1 PCON cannot carry mode within TMDS/FRL/4:2:0 limits
    LINK_PLAN_DSC               // Wave D4: DSC 1.2a required but refused (e.g. DscCount == 0 or sink cap)
};
// Which call of the plan refused. The log line spells it out, so the three sites are told apart in the ring.
#define LINK_SITE_TARGET    0u      // a target of the monitor's own list
#define LINK_SITE_INHERITED 1u      // the timing the firmware left running
#define LINK_SITE_COMMIT    2u      // a timing the operating system asked to commit
#define LINK_SITE_CLASS64   3u      // BD-407: a target with a 32-bit plan, in the 64-bit plan class
typedef struct LINK_PLAN_REFUSAL {
    ULONG Check;                // enum link_plan_check
    ULONG Optc;                 // enum bc250_optc_reason, 0 unless Check is LINK_PLAN_OPTC
    ULONG VStartup, VBlank;     // what the OPTC gate compared; VStartup is 0 when DML produced none
} LINK_PLAN_REFUSAL;

// Both inherited states use the firmware clocks. Only the first can offer a mode set.
typedef enum LINK_INHERITANCE {
    LINK_DRIVER_MODE,
    LINK_INHERITED_MODE,
    LINK_RESTORED_MODE
} LINK_INHERITANCE;

typedef struct LINK_MODE {
    BC250_TARGET_TIMING Timing;
    BC250_DML201_PLAN Dml;
    BC250_SCALER_PLAN Scaler;
    BC250_DCN201_CLOCKS Clocks;
    // Pitch is the byte pitch of the surface that the commit itself puts on the plane: the bridge surface of the
    // driver, 4 bytes a pixel in the firmware's format, for each plan class. The recovery replays it.
    ULONG Protocol, Pitch, Lanes, Rate;
    ULONG WireBpc;              // 0 or 8 = RGB 8 bpc; 10 = RGB 10 bpc (Wave D1c)
    ULONG CursorWidth;          // the cursor the DML plan budgeted (dcn_cursor.c): 256, or 0 for no hardware pointer
    ULONG Class;                // BD-407: the plan class of Dml, BC250_SOURCE_PLAN_32 or _64 (display_modes.h)
    LINK_INHERITANCE Inherited;
    BOOLEAN Valid, Hdr10, VrrEligible;
    BC250_VRR_RANGE VrrRange;
    BC250_PCON_PLAN PconPlan;
    BC250_DSC_PLAN DscPlan;
} LINK_MODE;

// BD-407: what one discovery planned in the 64-bit class, for its one log line.
typedef struct LINK_CLASS_COUNT {
    ULONG Tried, Valid;         // targets with a 32-bit plan, and those of them with a 64-bit plan too
    ULONGLONG Us;               // the time of the 64-bit plans
} LINK_CLASS_COUNT;

typedef struct CONNECTOR_LINK {
    BC250_DEVICE* Device;
    PKTHREAD Owner;
    ULONG Generation, Protocol, PixelKhz, Lanes, Rate, TxKhz;
    unsigned CrystalKhz;
    ULONG Attempts, Completed, Refused, KeptOffers, Phase, Step, AtomValid;
    ULONG IoOffset, IoAccess;
    // BD-139: what this attachment of the sink admits, 0 for no limit. A failed training at a rate above HBR lowers
    // RateLimit (DPCD LINK_BW_SET), a disagreeing refresh measurement above the DTO reference sets PixelLimitKhz.
    // Each discovery (ConnectorLinkPrepare) starts without either.
    ULONG RateLimit, PixelLimitKhz;
    ULONG PconFrlLimitGbps, ActivePconFrlGbps, PconGeneration;
    BOOLEAN PconFrlBlocked, UsedPconFrl, UsedPconColorConv;
    BC250_DP_PCON_RESULT PconResult;
    ULONG DscGeneration;
    BOOLEAN UsedDsc;
    NTSTATUS IoStatus;
    BC250_SCALER_RESULT ScalerResult;
    BC250_CONNECTOR_TARGET_DIAG Target;
    BC250_CONNECTOR_FAILURE_DIAG Failure;
    BC250_CONNECTOR_FAILURE_DIAG TrainingCleanup;
    BC250_CONNECTOR_ATOM_WRITE_DIAG AtomWriteDiag;
    BOOLEAN RecoveryVisible, RecoveryModeActive;
    ULONGLONG Deadline;
    BOOLEAN Cleanup, Active, Suspended, NeedsDisable, ClockSession;
    ULONG TrainBpc;             // active DP training wire depth (8 or 10)
    BOOLEAN UsedHdr10;          // sticky once 10 bpc or HDR10 programmed on this link (ensures clean 8-bit reset)
    BOOLEAN UsedDpHdrPackets;   // TRUE once DP GSP VSC/DRM packets were armed on this link
    BOOLEAN UsedVrr;            // TRUE once OPTC DRR / VRR packets were armed on this link
    BOOLEAN UsedDpVrrPackets;   // TRUE once DP GSP SPD / Adaptive-Sync SDP packets were armed
    BOOLEAN UsedDpMsaIgnore;    // TRUE once DPCD 0x0107 bit 7 (IGNORE_MSA_TIMING_PARAM) was set
    BOOLEAN HdrMetaValid;       // TRUE when HdrMeta holds caller-supplied static metadata
    BC250_HDR10_METADATA HdrMeta;
    BOOLEAN Keep;   // BD-195: KeepLog breadcrumbs for this operation (GuardKeepActive at Begin)
    ULONG KeptSteps;  // the steps of this operation already on the disk, one bit per BC250_CONNECTOR_STEP
    BC250_ATOM_FIRMWARE Firmware;
    BC250_LINK_ATOM Atom;
    BC250_ATOM_PLAN AtomPlan;
    BC250_DISP_IO Io;
    BC250_AUX_SESSION Aux;
    BC250_HDMI_LINK Hdmi;
    BC250_DP_TRAIN_RESULT Training;
    BC250_DP_CEC_STATE CecWork;
    LINK_MODE Current, Next, Previous;
    // BD-090: the mode that an OS detach (a commit of an empty topology) took down, and the sink generation it
    // belonged to. The post-display release enables it again (ConnectorLinkHandoff); a physical detach forgets it.
    LINK_MODE Detached;
    ULONG DetachedGeneration;
    BC250_WRITER_CLAIM WriterClaim;
    BC250_TARGET_TIMING AdoptedTiming;
    D3DKMDT_VIDEO_SIGNAL_INFO Signal;
    UCHAR Caps[16];
    void *AtomWorkspace, *DmlWorkspace;
} CONNECTOR_LINK;

// The arguments of one commit. A request without a timing is a detach.
typedef struct LINK_REQUEST {
    const BC250_CONNECTOR_SNAPSHOT* Snapshot;
    const BC250_TARGET_TIMING* Timing;
    ULONG SourceWidth, SourceHeight;
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling;
    ULONG PathFlags;            // BC250_PATH_*
} LINK_REQUEST;

// What an admitted commit does to the link.
typedef enum LINK_ACTION {
    LINK_ACTION_NONE,             // nothing: the answer is complete
    LINK_ACTION_BLANK,            // the mode stays, and the output is black until the OS flips a plane
    LINK_ACTION_OFFER,            // a mode set that the current picture can do without
    LINK_ACTION_CHANGE            // the link goes off, and Next goes on when the request has a timing
} LINK_ACTION;

// Publish these diagnostics only if the failed change is the answer to the request.
typedef struct LINK_ROLLBACK {
    BC250_CONNECTOR_FAILURE_DIAG Original;
    BC250_CONNECTOR_TARGET_DIAG Target;
    NTSTATUS Status;
    BOOLEAN Replay;
    BOOLEAN AudioStopFailed;
} LINK_ROLLBACK;

// A boundary records the original error before any cleanup can change Last.
#define LINK_CALL(c,step,expression) do { LinkStep(c,step,FALSE); \
    status=(expression);if(!NT_SUCCESS(status)) {SaveFailure(c,status);return status;} } while(0)
#define LINK_ATOM(c,step,expression) do { BC250_ATOM_STATUS atomStatus; \
    LinkStep(c,step,TRUE);atomStatus=(expression);(c)->Atom.Last.Status=atomStatus; \
    if(atomStatus) {SaveFailure(c,STATUS_IO_DEVICE_ERROR);return STATUS_IO_DEVICE_ERROR;} } while(0)

static ULONG Protocol(const BC250_SINK* Sink);
static void CursorPipe(CONNECTOR_LINK* c,const LINK_MODE* m,BOOLEAN WriteTtu);
static NTSTATUS CloseAux(CONNECTOR_LINK* c);
static NTSTATUS OpenAuxIfClosed(CONNECTOR_LINK* c,BOOLEAN* Opened);
static ULONGLONG LinkNow(void) { return KeQueryInterruptTime()/10ull; }
static int LinkOwned(void* Context)
{
    CONNECTOR_LINK* c=Context;
    return c->Owner==KeGetCurrentThread() && KeGetCurrentIrql()==PASSIVE_LEVEL &&
        c->Device->Mmio && c->Device->DcnWriteEnabled && LinkNow()<=c->Deadline &&
        (c->Cleanup || ConnectorGenerationCurrent(c->Device,c->Generation));
}
static void Begin(CONNECTOR_LINK* c,ULONG Generation,BOOLEAN Cleanup)
{
    c->Owner=KeGetCurrentThread();c->Generation=Generation;c->Cleanup=Cleanup;
    c->Deadline=LinkNow()+(Cleanup?LINK_CLEANUP_US:LINK_DEADLINE_US);
    c->Io.StalledUs=0;c->Io.BudgetUs=(ULONG)(Cleanup?LINK_CLEANUP_US:LINK_DEADLINE_US);
    c->Keep=GuardKeepActive();c->KeptSteps=0;
}
static void End(CONNECTOR_LINK* c) { c->Owner=NULL;c->Cleanup=FALSE; }
static NTSTATUS ClockSessionEnter(CONNECTOR_LINK* c)
{
    ULONGLONG now=LinkNow(),remaining;NTSTATUS status;
    if(!LinkOwned(c) || now>=c->Deadline)return STATUS_DEVICE_NOT_READY;
    remaining=c->Deadline-now;
    status=PspSessionAcquire(c->Device,(ULONG)remaining);
    if(status!=STATUS_SUCCESS)return status==STATUS_TIMEOUT?STATUS_DEVICE_BUSY:status;
    if(!LinkOwned(c) || !ConnectorGenerationCurrent(c->Device,c->Generation) ||
       !c->Device->Psp || !c->Device->MmioPspEnabled || c->Device->GpuStopUnconfirmed) {
        PspSessionRelease(c->Device);return STATUS_DEVICE_NOT_READY;
    }
    c->ClockSession=TRUE;return STATUS_SUCCESS;
}
static void ClockSessionLeave(CONNECTOR_LINK* c)
{
    if(c->ClockSession) {c->ClockSession=FALSE;PspSessionRelease(c->Device);}
}
static void LinkStep(CONNECTOR_LINK* c,ULONG Step,BOOLEAN Atom)
{
    c->Step=Step;c->AtomValid=Atom;c->IoOffset=0;c->IoAccess=0;c->IoStatus=STATUS_SUCCESS;
    RtlZeroMemory(&c->Atom.Last,sizeof(c->Atom.Last));
    RtlZeroMemory(&c->AtomWriteDiag,sizeof(c->AtomWriteDiag));
    // BD-195 breadcrumb: the first entry of each step per operation goes to the disk before the step runs. Once per
    // step, because training alternates TRAIN and PHY and a flush per AUX transfer would eat the deadline.
    if(c->Keep && Step<32u && !(c->KeptSteps&(1ul<<Step))) {
        c->KeptSteps|=1ul<<Step;
        GuardLog("link: keep step %lu phase %lu generation %lu cleanup %u",Step,c->Phase,c->Generation,
            (unsigned)c->Cleanup);
        GuardLogKeep();
    }
}
static void SaveFailure(CONNECTOR_LINK* c,NTSTATUS Status)
{
    BC250_CONNECTOR_FAILURE_DIAG* d=&c->Failure;
    if(d->Recorded)return;
    d->Recorded=1;d->Phase=c->Phase;d->Step=c->Step;d->Status=Status;
    d->AtomValid=c->AtomValid;d->Atom=c->Atom.Last;
    if(c->AtomValid)d->AtomWrite=c->AtomWriteDiag;
    d->IoOffset=c->IoOffset;d->IoStatus=c->IoStatus;d->IoReads=c->Io.Reads;d->IoWrites=c->Io.Writes;
    d->IoAccess=c->IoAccess;
    // A successful earlier scaler step is not the failing stream boundary.
    if(c->Step==BC250_LINK_SCALER) {
        d->LockStatus=c->ScalerResult.LockStatus;d->LockStatusValid=c->ScalerResult.LockStatusValid;
    }
    if(c->Step==BC250_LINK_HDMI_HANDOFF)HdmiLinkGetRestoreFailure(c->Device,&d->HdmiRestore);
    else if(c->Step==BC250_LINK_HDMI_RESTORE)d->HdmiRestore=c->Hdmi.RestoreFailure;
    if(!c->AtomValid && (c->Step==BC250_LINK_STREAM || c->Step==BC250_LINK_HDMI_MUTE)) {
        d->HdmiStream=c->Hdmi.StreamFailure;d->HdmiStage=c->Hdmi.StreamStage;
    }
    d->Target=c->Target;
}
static void RetainFailure(BC250_DEVICE* Device,const BC250_CONNECTOR_FAILURE_DIAG* Failure)
{
    KIRQL irql;
    KeAcquireSpinLock(&Device->Connector.Lock,&irql);
    if(!Device->Connector.FirstFailure.Recorded)Device->Connector.FirstFailure=*Failure;
    KeReleaseSpinLock(&Device->Connector.Lock,irql);
}
static void PreviousTargetRecord(CONNECTOR_LINK* c,BC250_CONNECTOR_TARGET_DIAG* d)
{
    const BC250_TARGET_TIMING* t=&c->Previous.Timing;
    RtlZeroMemory(d,sizeof(*d));
    if(!c->Previous.Valid)return;
    d->Recorded=1;d->Attempt=c->Attempts;d->Generation=c->Generation;d->Attached=1;
    d->Protocol=c->Previous.Protocol;d->Scaling=D3DKMDT_VPPS_IDENTITY;
    d->SourceWidth=d->Width=t->HActive;d->SourceHeight=d->Height=t->VActive;
    d->HTotal=t->HActive+t->HBlank;d->VTotal=t->VActive+t->VBlank;
    d->PixelKhz=t->PixelClockKhz;d->RefreshNumerator=(ULONGLONG)t->PixelClockKhz*1000;
    d->RefreshDenominator=(ULONGLONG)d->HTotal*d->VTotal;
}
static void RetainRecovery(CONNECTOR_LINK* c,const BC250_CONNECTOR_FAILURE_DIAG* Original,
    const BC250_CONNECTOR_TARGET_DIAG* PreviousTarget,BOOLEAN ReplayAttempted,NTSTATUS Status)
{
    BC250_CONNECTOR_RECOVERY_DIAG d={0};KIRQL irql;
    d.Recorded=1;d.Attempt=c->Attempts;d.PreviousValid=c->Previous.Valid;
    d.GenerationCurrent=ConnectorGenerationCurrent(c->Device,c->Generation);
    d.Active=c->Active;d.Status=Status;d.Original=*Original;d.Failure=c->Failure;
    d.PreviousTarget=*PreviousTarget;d.ReplayAttempted=ReplayAttempted;
    KeAcquireSpinLock(&c->Device->Connector.Lock,&irql);
    if(!c->Device->Connector.FirstRecovery.Recorded)c->Device->Connector.FirstRecovery=d;
    KeReleaseSpinLock(&c->Device->Connector.Lock,irql);
}
static void LogTarget(const BC250_CONNECTOR_TARGET_DIAG* d,const char* When)
{
    if(!d->Recorded)return;
    GuardLog("link: target %s try %lu gen %lu attach %lu proto %lu scaling %lu source %lux%lu",
        When,d->Attempt,d->Generation,d->Attached,d->Protocol,d->Scaling,d->SourceWidth,d->SourceHeight);
    GuardLog("link: timing %lux%lu total %lux%lu pixel %lu kHz refresh %llu/%llu Hz",
        d->Width,d->Height,d->HTotal,d->VTotal,d->PixelKhz,d->RefreshNumerator,d->RefreshDenominator);
}
static void LogFailure(const BC250_CONNECTOR_FAILURE_DIAG* d,const char* When)
{
    if(!d->Recorded)return;
    GuardLog("link: failure %s attempt %lu phase %lu step %lu status %08lX atom-valid %lu",
        When,d->Target.Attempt,d->Phase,d->Step,(ULONG)d->Status,d->AtomValid);
    if(d->AtomValid) {
        GuardLog("link: atom status %u table %u offset %u register-dw %X reads %u writes %u",
            (unsigned)d->Atom.Status,d->Atom.Table,d->Atom.Offset,d->Atom.Register,d->Atom.Reads,d->Atom.Writes);
        GuardLog("link: atom instructions %u delay %u us elapsed %llu us",
            d->Atom.Instructions,d->Atom.DelayUs,d->Atom.ElapsedUs);
    }
    GuardLog("link: io offset %lX status %08lX reads %lu writes %lu scaler-lock %08lX valid %lu",
        d->IoOffset,(ULONG)d->IoStatus,d->IoReads,d->IoWrites,d->LockStatus,d->LockStatusValid);
    if(d->HdmiRestore.Valid) {
        GuardLog("link: hdmi-restore op %u register-dw %X wanted %08X readback %08X mask %08X valid %u",
            d->HdmiRestore.Operation,d->HdmiRestore.Register,d->HdmiRestore.Wanted,
            d->HdmiRestore.Readback,d->HdmiRestore.Mask,d->HdmiRestore.ReadbackValid);
    }
    if(d->HdmiStream.Valid) {
        GuardLog("link: hdmi-stream stage %lu op %u register-dw %X wanted %08X readback %08X mask %08X valid %u",
            d->HdmiStage,d->HdmiStream.Operation,d->HdmiStream.Register,d->HdmiStream.Wanted,
            d->HdmiStream.Readback,d->HdmiStream.Mask,d->HdmiStream.ReadbackValid);
    }
    if(d->AtomWrite.Valid) {
        GuardLog("link: atom-write reason %lu allowed %lu reg-dw %lX before %08lX request %08lX effective %08lX",
            d->AtomWrite.Reason,d->AtomWrite.Allowed,d->AtomWrite.Register,
            d->AtomWrite.Before,d->AtomWrite.Requested,d->AtomWrite.Effective);
    }
    if(d->IoAccess)GuardLog("link: atom-access %s register-dw %lX status %08lX",
        d->IoAccess==2?"write":"read",d->IoOffset/4,(ULONG)d->IoStatus);
}
static void TargetRecord(CONNECTOR_LINK* c,const BC250_CONNECTOR_SNAPSHOT* Snapshot,
    const BC250_TARGET_TIMING* t,ULONG Width,ULONG Height,ULONG Scaling)
{
    BC250_CONNECTOR_TARGET_DIAG* d=&c->Target;KIRQL irql;
    RtlZeroMemory(d,sizeof(*d));d->Recorded=1;d->Attempt=c->Attempts;d->Generation=Snapshot->Generation;
    d->Attached=t!=NULL;d->Protocol=Protocol(&Snapshot->Sink);d->Scaling=Scaling;d->SourceWidth=Width;d->SourceHeight=Height;
    if(t) {
        d->Width=t->HActive;d->Height=t->VActive;d->HTotal=t->HActive+t->HBlank;d->VTotal=t->VActive+t->VBlank;
        d->PixelKhz=t->PixelClockKhz;d->RefreshNumerator=(ULONGLONG)t->PixelClockKhz*1000;
        d->RefreshDenominator=(ULONGLONG)d->HTotal*d->VTotal;
    }
    KeAcquireSpinLock(&c->Device->Connector.Lock,&irql);
    if(!c->Device->Connector.FirstAttempt.Recorded)c->Device->Connector.FirstAttempt=*d;
    KeReleaseSpinLock(&c->Device->Connector.Lock,irql);
    LogTarget(d,"request");
}
static NTSTATUS CloseAux(CONNECTOR_LINK* c)
{
    ULONGLONG deadline=c->Deadline;
    ULONG stalled=c->Io.StalledUs,budget=c->Io.BudgetUs;
    BOOLEAN cleanup=c->Cleanup;
    NTSTATUS status;
    // Cancellation revokes transactions with the sink, not restoration of the
    // AUX controller and GPIO state owned by this passive operation.
    c->Cleanup=TRUE;c->Deadline=LinkNow()+LINK_CLEANUP_US;
    c->Io.StalledUs=0;c->Io.BudgetUs=(ULONG)LINK_CLEANUP_US;
    status=Bc250AuxClose(&c->Aux);
    c->Cleanup=cleanup;c->Deadline=deadline;
    c->Io.StalledUs=stalled;c->Io.BudgetUs=budget;
    return status;
}
// A failed open can leave the controller open when its own cleanup fails.
// Close only a session opened by this step, including that case.
static NTSTATUS OpenAuxIfClosed(CONNECTOR_LINK* c,BOOLEAN* Opened)
{
    const BOOLEAN held=(BOOLEAN)(c->Aux.Open!=0);
    NTSTATUS status=held?STATUS_SUCCESS:Bc250AuxOpenForDetection(&c->Aux,&c->Io);
    *Opened=(BOOLEAN)(!held && c->Aux.Open);
    return status;
}
static int AtomAllowed(void* Context,uint32_t Dword,int Write)
{
    CONNECTOR_LINK* c=Context;
    int allowed=Bc250LinkRegisterAllowed(Dword,Write) ||
        (c->ClockSession && ConnectorGenerationCurrent(c->Device,c->Generation) &&
         Bc250LinkAtomScopedRegister(&c->Atom,Dword,Write));
    if(!allowed && NT_SUCCESS(c->IoStatus)) {
        c->IoOffset=Dword*4u;c->IoAccess=Write?2:1;c->IoStatus=STATUS_ACCESS_DENIED;
    }
    return allowed;
}
static int AtomRead(void* Context,uint32_t Dword,uint32_t* Value)
{
    CONNECTOR_LINK* c=Context;NTSTATUS status=STATUS_SUCCESS;
    if(!LinkOwned(c))status=STATUS_DEVICE_NOT_READY;
    else if(!AtomAllowed(c,Dword,0))status=STATUS_ACCESS_DENIED;
    if(!NT_SUCCESS(status)) {
        if(NT_SUCCESS(c->IoStatus)){c->IoOffset=Dword*4u;c->IoAccess=1;c->IoStatus=status;}
        return -1;
    }
    *Value=READ_REGISTER_ULONG(c->Device->Mmio+Dword);return 0;
}
static int AtomWrite(void* Context,uint32_t Dword,uint32_t Value)
{
    CONNECTOR_LINK* c=Context;uint32_t before=0,effective=Value,reason=0;
    NTSTATUS status=STATUS_SUCCESS;int allowed;
    if(!LinkOwned(c))status=STATUS_DEVICE_NOT_READY;
    else if(!AtomAllowed(c,Dword,1))status=STATUS_ACCESS_DENIED;
    if(!NT_SUCCESS(status)) {
        if(NT_SUCCESS(c->IoStatus)){c->IoOffset=Dword*4u;c->IoAccess=2;c->IoStatus=status;}
        return -1;
    }
    // The clock table can repeat the stopped-pipe disable sequence. Admit only
    // its named control changes; do not grant arbitrary timing/enable writes.
    if(Bc250LinkRegisterWriteNeedsBefore(Dword)) {
        if(AtomRead(c,Dword,&before))return -1;
        allowed=Bc250LinkRegisterPrepareWrite(Dword,before,Value,&effective,&reason);
        // Retain the first normalization, or the refusal that stops this step.
        // A zero effective value in a refused record is not a hardware write.
        if((reason || !allowed) && (!c->AtomWriteDiag.Valid || !allowed)) {
            BC250_CONNECTOR_ATOM_WRITE_DIAG* d=&c->AtomWriteDiag;
            d->Valid=1;d->Allowed=allowed!=0;d->Reason=reason;d->Register=Dword;
            d->Before=before;d->Requested=Value;d->Effective=allowed?effective:0;
        }
        if(!allowed) {
            if(NT_SUCCESS(c->IoStatus)){c->IoOffset=Dword*4u;c->IoAccess=2;c->IoStatus=STATUS_ACCESS_DENIED;}
            return -1;
        }
    }
    WRITE_REGISTER_ULONG(c->Device->Mmio+Dword,effective);return 0;
}
static uint64_t AtomNow(void* Context) { UNREFERENCED_PARAMETER(Context);return LinkNow(); }
static int LinkDelay(void* Context,uint32_t Us)
{
    LARGE_INTEGER delay;
    if(!LinkOwned(Context) || Us>100000u)return -1;
    if(Us<=1000u)KeStallExecutionProcessor(Us);
    else {delay.QuadPart=-(LONGLONG)Us*10;(void)KeDelayExecutionThread(KernelMode,FALSE,&delay);}
    return LinkOwned(Context)?0:-1;
}
static long LinkRead(void* Context,unsigned long Offset,unsigned long* Value)
{
    CONNECTOR_LINK* c=Context;NTSTATUS status=STATUS_SUCCESS;
    if(!LinkOwned(c))status=STATUS_DEVICE_NOT_READY;
    else if(!Bc250DispReadAllowed(Offset))status=STATUS_ACCESS_DENIED;
    else *Value=READ_REGISTER_ULONG(c->Device->Mmio+Offset/4u);
    // A helper can read terminal diagnostics after a failed access. Retain
    // the first failing callback within this boundary, not that later read.
    if(NT_SUCCESS(c->IoStatus)) {c->IoOffset=Offset;c->IoStatus=status;}
    return status;
}
static long LinkWrite(void* Context,unsigned long Offset,unsigned long Value)
{
    CONNECTOR_LINK* c=Context;NTSTATUS status=STATUS_SUCCESS;
    if(!LinkOwned(c))status=STATUS_DEVICE_NOT_READY;
    else if(!Bc250DispWriteAllowed(Offset))status=STATUS_ACCESS_DENIED;
    else WRITE_REGISTER_ULONG(c->Device->Mmio+Offset/4u,Value);
    if(NT_SUCCESS(c->IoStatus)) {c->IoOffset=Offset;c->IoStatus=status;}
    return status;
}
static void LinkStall(void* Context,unsigned long Us)
{ if(LinkOwned(Context) && Us<=2000u)KeStallExecutionProcessor(Us); }
// Checked MMIO accessors for DP generic info-packet writes serialized under Device->DpAudio.Lock
// (DISPATCH_LEVEL leaf spin lock shared with dpaudio.c for DP0_DP_SEC_CNTL / DIG0_AFMT_CNTL).
static long DpInfoRead(void* Context,unsigned long Offset,unsigned long* Value)
{
    const BC250_DEVICE* d=(const BC250_DEVICE*)Context;
    *Value=0;
    if(!d || !d->Mmio || !d->DcnWriteEnabled)return STATUS_DEVICE_NOT_READY;
    if(!Bc250DispReadAllowed(Offset))return STATUS_ACCESS_DENIED;
    *Value=READ_REGISTER_ULONG(d->Mmio+Offset/4u);
    return STATUS_SUCCESS;
}
static long DpInfoWrite(void* Context,unsigned long Offset,unsigned long Value)
{
    const BC250_DEVICE* d=(const BC250_DEVICE*)Context;
    if(!d || !d->Mmio || !d->DcnWriteEnabled)return STATUS_DEVICE_NOT_READY;
    if(!Bc250DispWriteAllowed(Offset))return STATUS_ACCESS_DENIED;
    WRITE_REGISTER_ULONG(d->Mmio+Offset/4u,Value);
    return STATUS_SUCCESS;
}
static void DpInfoStall(void* Context,unsigned long Us)
{
    UNREFERENCED_PARAMETER(Context);
    if(Us<=2000u)KeStallExecutionProcessor(Us);
}
// DISPATCH_LEVEL-safe HDMI info-packet callbacks for live HDR10 DRM updates under leaf Device->DpAudio.Lock.
static int HdmiInfoOwned(void* Context)
{
    CONNECTOR_LINK* c=Context;
    return c && c->Owner==KeGetCurrentThread() && KeGetCurrentIrql()<=DISPATCH_LEVEL &&
        c->Device && c->Device->Mmio && c->Device->DcnWriteEnabled && LinkNow()<=c->Deadline &&
        (c->Cleanup || ConnectorGenerationCurrent(c->Device,c->Generation));
}
static int HdmiInfoRead(void* Context,uint32_t Dword,uint32_t* Value)
{
    CONNECTOR_LINK* c=Context;NTSTATUS status=STATUS_SUCCESS;
    if(!HdmiInfoOwned(c))status=STATUS_DEVICE_NOT_READY;
    else if(!AtomAllowed(c,Dword,0))status=STATUS_ACCESS_DENIED;
    if(!NT_SUCCESS(status)) {
        if(NT_SUCCESS(c->IoStatus)){c->IoOffset=Dword*4u;c->IoAccess=1;c->IoStatus=status;}
        return -1;
    }
    *Value=READ_REGISTER_ULONG(c->Device->Mmio+Dword);return 0;
}
static int HdmiInfoWrite(void* Context,uint32_t Dword,uint32_t Value)
{
    CONNECTOR_LINK* c=Context;NTSTATUS status=STATUS_SUCCESS;
    if(!HdmiInfoOwned(c))status=STATUS_DEVICE_NOT_READY;
    // A write outside the table, and a write that the hardware takes only after a read of its own register, are
    // both refused the same way: the caller learns the offset from IoOffset.
    else if(!AtomAllowed(c,Dword,1) || Bc250LinkRegisterWriteNeedsBefore(Dword))status=STATUS_ACCESS_DENIED;
    if(!NT_SUCCESS(status)) {
        if(NT_SUCCESS(c->IoStatus)){c->IoOffset=Dword*4u;c->IoAccess=2;c->IoStatus=status;}
        return -1;
    }
    WRITE_REGISTER_ULONG(c->Device->Mmio+Dword,Value);return 0;
}
static int HdmiInfoDelay(void* Context,uint32_t Us)
{
    if(!HdmiInfoOwned(Context) || Us>1000u)return -1;
    KeStallExecutionProcessor(Us);
    return HdmiInfoOwned(Context)?0:-1;
}
// Program or stop DP VSC/DRM generic stream packets under the leaf Device->DpAudio.Lock spin lock.
// AFMT_GENERIC_CONFLICT is normally 0 (0 us stall); worst-case poll is bounded to io.BudgetUs (1000 us)
// and kept rare by ConnectorQueueHdrMeta deduplication.
static NTSTATUS DpInfoUpdateLocked(CONNECTOR_LINK* c,int EnableVsc,unsigned Bpc,int EnableDrm,
    const BC250_HDR10_METADATA* Meta)
{
    BC250_HDR_PACKET vsc,drm;
    BC250_DISP_IO io;
    long status=STATUS_SUCCESS;
    KIRQL irql;
    RtlZeroMemory(&vsc,sizeof(vsc));
    RtlZeroMemory(&drm,sizeof(drm));
    if(EnableVsc && !Bc250HdrBuildDpVscSdp(Bpc,BC250_WIRE_COLOR_BT2020_RGB,0,&vsc))
        return STATUS_INVALID_PARAMETER;
    if(EnableDrm && !Bc250HdrBuildDpDrmSdp(BC250_HDR_EOTF_PQ,Meta,&drm))
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(&io,sizeof(io));
    io.Context=c->Device;io.Read=DpInfoRead;io.Write=DpInfoWrite;io.Stall=DpInfoStall;io.BudgetUs=1000u;
    KeAcquireSpinLock(&c->Device->DpAudio.Lock,&irql);
    if(EnableVsc)status=Bc250DpInfoPacketWrite(&io,BC250_DP_GSP_VSC,&vsc);
    else status=Bc250DpInfoPacketsStop(&io,BC250_DP_GSP_MASK_VSC);
    if(status>=0) {
        if(EnableDrm)status=Bc250DpInfoPacketWrite(&io,BC250_DP_GSP_HDR_DRM,&drm);
        else status=Bc250DpInfoPacketsStop(&io,BC250_DP_GSP_MASK_HDR_DRM);
    }
    KeReleaseSpinLock(&c->Device->DpAudio.Lock,irql);
    return (NTSTATUS)status;
}
static NTSTATUS DpVrrPacketUpdateLocked(CONNECTOR_LINK* c,int Enable,const BC250_VRR_RANGE* Range,
    ULONG State,ULONG FixedHz)
{
    BC250_HDR_PACKET spd,asSdp;
    BC250_DISP_IO io;
    BOOLEAN sendSpd=FALSE,sendAs=FALSE;
    long status=STATUS_SUCCESS;
    KIRQL irql;
    RtlZeroMemory(&spd,sizeof(spd));
    RtlZeroMemory(&asSdp,sizeof(asSdp));
    if(Enable && Range!=NULL) {
        if(Range->FreeSyncVersion>0u) {
            unsigned ver=Range->FreeSyncVersion>=2u?2u:1u;
            unsigned minHz=(unsigned)(((uint64_t)Range->MinRefreshUhz+500000ULL)/1000000ULL);
            unsigned maxHz=(unsigned)(((uint64_t)Range->MaxRefreshUhz+500000ULL)/1000000ULL);
            if(!Bc250VrrBuildFreeSyncSpd(1,ver,(unsigned)State,minHz,maxHz,(unsigned)FixedHz,0,&spd))
                return STATUS_INVALID_PARAMETER;
            sendSpd=TRUE;
        }
        if(Range->AdaptiveSyncSdp &&
           (State==BC250_VRR_STATE_ACTIVE_VARIABLE || State==BC250_VRR_STATE_ACTIVE_FIXED)) {
            if(!Bc250VrrBuildDpAdaptiveSyncSdp(1u,0u,&asSdp))
                return STATUS_INVALID_PARAMETER;
            sendAs=TRUE;
        }
    }
    RtlZeroMemory(&io,sizeof(io));
    io.Context=c->Device;io.Read=DpInfoRead;io.Write=DpInfoWrite;io.Stall=DpInfoStall;io.BudgetUs=1000u;
    // Before the first write, as for the HDR packets: a write that fails can leave its packet on for the next mode.
    if(Enable)c->UsedDpVrrPackets=TRUE;
    KeAcquireSpinLock(&c->Device->DpAudio.Lock,&irql);
    if(sendSpd)status=Bc250DpInfoPacketWrite(&io,BC250_DP_GSP_SPD,&spd);
    else status=Bc250DpInfoPacketsStop(&io,BC250_DP_GSP_MASK_SPD);
    if(status>=0) {
        if(sendAs)status=Bc250DpInfoPacketWrite(&io,BC250_DP_GSP_ADAPTIVE_SYNC,&asSdp);
        else status=Bc250DpInfoPacketsStop(&io,BC250_DP_GSP_MASK_ADAPTIVE_SYNC);
    }
    KeReleaseSpinLock(&c->Device->DpAudio.Lock,irql);
    return (NTSTATUS)status;
}
static NTSTATUS HdmiVrrPacketUpdateLocked(CONNECTOR_LINK* c,int Enable,const BC250_VRR_RANGE* Range,
    const BC250_TARGET_TIMING* Timing,ULONG State,ULONG FixedHz)
{
    BC250_HDR_PACKET pkt;
    BC250_ATOM_CALLBACKS savedIo;
    unsigned slot=BC250_HDMI_SLOT_FREESYNC_SPD;
    const BC250_HDR_PACKET* pktPtr=NULL;
    NTSTATUS status=STATUS_SUCCESS;
    KIRQL irql;
    RtlZeroMemory(&pkt,sizeof(pkt));
    if(Range==NULL)return STATUS_INVALID_PARAMETER;
    if(Range->Protocol==BC250_VRR_PROTO_HDMI_VTEM) {
        slot=BC250_HDMI_SLOT_VTEM;
        if(Enable) {
            unsigned baseRefresh=(unsigned)(((uint64_t)Range->NominalRefreshUhz+500000ULL)/1000000ULL);
            unsigned baseVf=Timing?(unsigned)Timing->VSyncOffset:1u;
            int vrrEn=(State==BC250_VRR_STATE_ACTIVE_VARIABLE || State==BC250_VRR_STATE_ACTIVE_FIXED)?1:0;
            if(!Bc250VrrBuildHdmiVtem(vrrEn,baseVf,baseRefresh,0,&pkt))
                return STATUS_INVALID_PARAMETER;
            pktPtr=&pkt;
        }
    } else if(Range->Protocol==BC250_VRR_PROTO_HDMI_FREESYNC) {
        slot=BC250_HDMI_SLOT_FREESYNC_SPD;
        if(Enable) {
            unsigned ver=Range->FreeSyncVersion>=2u?2u:1u;
            unsigned minHz=(unsigned)(((uint64_t)Range->MinRefreshUhz+500000ULL)/1000000ULL);
            unsigned maxHz=(unsigned)(((uint64_t)Range->MaxRefreshUhz+500000ULL)/1000000ULL);
            if(!Bc250VrrBuildFreeSyncSpd(0,ver,(unsigned)State,minHz,maxHz,(unsigned)FixedHz,0,&pkt))
                return STATUS_INVALID_PARAMETER;
            pktPtr=&pkt;
        }
    } else {
        return STATUS_SUCCESS;
    }
    savedIo=c->Hdmi.Io;
    c->Hdmi.Io.Owned=HdmiInfoOwned;
    c->Hdmi.Io.Read=HdmiInfoRead;
    c->Hdmi.Io.Write=HdmiInfoWrite;
    c->Hdmi.Io.DelayUs=HdmiInfoDelay;
    KeAcquireSpinLock(&c->Device->DpAudio.Lock,&irql);
    status=Bc250HdmiStreamUpdateVrr(&c->Hdmi,slot,pktPtr)?STATUS_IO_DEVICE_ERROR:STATUS_SUCCESS;
    KeReleaseSpinLock(&c->Device->DpAudio.Lock,irql);
    c->Hdmi.Io=savedIo;
    return status;
}
static void HdmiVrrStopActiveSlotsLocked(CONNECTOR_LINK* c)
{
    BC250_ATOM_CALLBACKS savedIo;
    KIRQL irql;
    if(!c || !c->Hdmi.Active || (!c->Hdmi.Packet4Dirty && !c->Hdmi.Packet6Dirty))return;
    savedIo=c->Hdmi.Io;
    c->Hdmi.Io.Owned=HdmiInfoOwned;
    c->Hdmi.Io.Read=HdmiInfoRead;
    c->Hdmi.Io.Write=HdmiInfoWrite;
    c->Hdmi.Io.DelayUs=HdmiInfoDelay;
    KeAcquireSpinLock(&c->Device->DpAudio.Lock,&irql);
    if(c->Hdmi.Packet4Dirty)(void)Bc250HdmiStreamUpdateVrr(&c->Hdmi,BC250_HDMI_SLOT_FREESYNC_SPD,NULL);
    if(c->Hdmi.Packet6Dirty)(void)Bc250HdmiStreamUpdateVrr(&c->Hdmi,BC250_HDMI_SLOT_VTEM,NULL);
    KeReleaseSpinLock(&c->Device->DpAudio.Lock,irql);
    c->Hdmi.Io=savedIo;
}
// IGNORE_MSA_TIMING_PARAM of the sink, in an AUX session of its own. A session that an earlier close could not end is
// used again. The close comes also after an opening that failed, because that can leave registers to restore.
static NTSTATUS DpMsaIgnore(CONNECTOR_LINK* c,int Ignore)
{
    NTSTATUS status=STATUS_SUCCESS,close;
    c->UsedDpMsaIgnore=FALSE;
    if(!c->Aux.Open)status=Bc250AuxOpenForDetection(&c->Aux,&c->Io);
    if(NT_SUCCESS(status))status=Bc250AuxDpcdSetIgnoreMsaTiming(&c->Aux,Ignore);
    if(NT_SUCCESS(status) && Ignore)c->UsedDpMsaIgnore=TRUE;
    close=CloseAux(c);
    return NT_SUCCESS(status)?close:status;
}
static void ClearDeviceVrrState(BC250_DEVICE* Device)
{
    if(!Device)return;
    InterlockedExchange(&Device->CommittedVrrActive,0);
    InterlockedExchange(&Device->CommittedVrrMinVTotal,0);
    InterlockedExchange(&Device->CommittedVrrMaxVTotal,0);
    InterlockedExchange(&Device->LastProgrammedVTotalMin,0);
    InterlockedExchange(&Device->LastProgrammedVTotalMax,0);
    Device->PendingVrrVTotalMin=0u;
    Device->PendingVrrVTotalMax=0u;
    RtlZeroMemory(&Device->CommittedVrrRange,sizeof(Device->CommittedVrrRange));
    RtlZeroMemory(&Device->CommittedVrrTiming,sizeof(Device->CommittedVrrTiming));
    ConnectorResetVrrStateCache(Device);
}
// No mode is on the wire: the next one starts with 8 bits, without the metadata of a display and without a refresh
// range. CommittedHdr10 goes first, because a flip at DIRQL reads it before it fills the metadata cache.
static void WireReset(BC250_DEVICE* Device)
{
    CONNECTOR_LINK* c=Device->ConnectorLink;
    if(c)c->HdrMetaValid=FALSE;
    InterlockedExchange(&Device->CommittedWireBpc,8);
    InterlockedExchange(&Device->CommittedHdr10,0);
    ConnectorResetHdrMetaCache(Device);
    ClearDeviceVrrState(Device);
}
// The source has no picture on the screen, and no commit blank waits for a flip.
static void SourceOff(BC250_DEVICE* Device)
{
    InterlockedExchange(&Device->CommitBlankPending,0);
    Device->SourceVisible=FALSE;Device->ModeActive=FALSE;
}
// The container id that Windows gave for the monitor (DpAudioContainerId): the next monitor has another one.
static void AudioSinkForget(BC250_DEVICE* Device)
{
    KIRQL irql;
    KeAcquireSpinLock(&Device->DpAudio.Lock,&irql);
    Device->DpAudio.PortId=0;Device->DpAudio.OsManufacturer=0;Device->DpAudio.OsProduct=0;
    KeReleaseSpinLock(&Device->DpAudio.Lock,irql);
}
// Device and the link c are both required. The hardware half below reads Device->Mmio and the fields of c with no
// guard, and each of the three callers holds a device it has already dereferenced and a link whose UsedVrr it has
// already read. The asserts state that contract: the kernel build defines no DBG, so they leave no code in either
// flavour, and the host harness maps NT_ASSERT to its own CHECK, which makes the contract a test result.
static void ConnectorLinkDisarmVrrLocked(CONNECTOR_LINK* c,BC250_DEVICE* Device,BOOLEAN HardwareAccess)
{
    ULONG vt=0u;
    NT_ASSERT(Device);
    NT_ASSERT(c);
    if(Device->CommittedVrrTiming.VActive && Device->CommittedVrrTiming.VBlank)
        vt=Device->CommittedVrrTiming.VActive+Device->CommittedVrrTiming.VBlank;
    else if(c->Current.Valid)
        vt=c->Current.Timing.VActive+c->Current.Timing.VBlank;
    ClearDeviceVrrState(Device);
    // UsedVrr stays a question about the state of the link: a link that armed no VRR has nothing to disarm.
    if(!c->UsedVrr)return;
    if(HardwareAccess && Device->Mmio && Device->DcnWriteEnabled) {
        if(c->UsedDpVrrPackets) {
            (void)DpVrrPacketUpdateLocked(c,0,NULL,0u,0u);
            c->UsedDpVrrPackets=FALSE;
        }
        if(c->UsedDpMsaIgnore)(void)DpMsaIgnore(c,0);
        HdmiVrrStopActiveSlotsLocked(c);
        (void)Bc250OptcDisableDrr(&c->Io,vt);
    } else {
        c->UsedDpVrrPackets=FALSE;
        c->UsedDpMsaIgnore=FALSE;
    }
    c->UsedVrr=FALSE;
}
static ULONG Protocol(const BC250_SINK* Sink)
{ return Sink->Kind==BC250_SINK_DP?BC250_LINK_DP:Sink->Kind==BC250_SINK_HDMI?BC250_LINK_HDMI:BC250_LINK_DVI; }
static void SignalFor(const BC250_TARGET_TIMING* t,D3DKMDT_VIDEO_SIGNAL_INFO* s)
{
    ULONG ht=t->HActive+t->HBlank,vt=t->VActive+t->VBlank;
    RtlZeroMemory(s,sizeof(*s));s->PixelRate=(ULONGLONG)t->PixelClockKhz*1000;
    s->HSyncFreq.Numerator=(UINT)s->PixelRate;s->HSyncFreq.Denominator=ht;
    s->VSyncFreq.Numerator=(UINT)s->PixelRate;s->VSyncFreq.Denominator=ht*vt;
    s->ActiveSize.cx=t->HActive;s->ActiveSize.cy=t->VActive;
    s->TotalSize.cx=ht;s->TotalSize.cy=vt;s->VideoStandard=D3DKMDT_VSS_OTHER;
    s->ScanLineOrdering=D3DDDI_VSSLO_PROGRESSIVE;
}
// BD-139: the DPCD caps this attachment trains with, the sink's own with MAX_LINK_RATE lowered to the ceiling a
// failed faster training left.
static void LinkCaps(const CONNECTOR_LINK* c,const UCHAR* Dpcd,UCHAR* Caps)
{
    RtlCopyMemory(Caps,Dpcd,16);
    if(c->RateLimit && Caps[DP_MAX_LINK_RATE]>c->RateLimit)Caps[DP_MAX_LINK_RATE]=(UCHAR)c->RateLimit;
}
// The next slower rate a mode above HBR can fall back to, 0 at HBR and below.
static ULONG LowerRate(ULONG Rate)
{ return Rate==DP_LINK_BW_8_1?DP_LINK_BW_5_4:Rate==DP_LINK_BW_5_4?DP_LINK_BW_2_7:0; }
// A link the firmware left running: one of the four 8b/10b symbol clocks the transmitter table takes, on 1, 2 or 4 lanes.
static BOOLEAN LinkSettingsValid(ULONG Rate,ULONG Lanes)
{
    return Rate<=DP_LINK_BW_8_1 && Bc250LinkAtomDpSymbolClock((unsigned)Rate*27000u) &&
        (Lanes==1 || Lanes==2 || Lanes==4);
}

// BD-407: the display plan of one plan class for a mode that Plan admitted. m has the timing, the protocol, the
// lanes, the pitch of the bridge surface and the clocks of that admission. The clocks are read one time for the
// classes of a target. The function writes the plan, its cursor, the scaler plan and the class to m.
// The pitch of the plan is the pitch of the surface that the plane reads in the class. In the 32-bit class that
// is the bridge surface and each primary of 4 bytes a pixel, which have one pitch. In the 64-bit class it is a
// primary of 8 bytes a pixel, with the pitch rule of the primary at that size (bc250_scanout_primary.h).
static NTSTATUS PlanDisplay(CONNECTOR_LINK* c,ULONG Class,LINK_MODE* m,LINK_PLAN_REFUSAL* Refusal)
{
    BC250_DML201_INPUT input={0};XSTATE_SAVE state;NTSTATUS status;int result;
    BC250_OPTC_SYNC sync;const BC250_TARGET_TIMING* t=&m->Timing;
    const ULONG bytes=Bc250SourcePlanBytes(Class);
    const ULONG pitch=Class==BC250_SOURCE_PLAN_32?m->Pitch:bytes?bc250_scanout_primary_pitch(t->HActive,bytes):0;
    m->Valid=FALSE;m->Class=Class;
    if(!bytes || !pitch) {Refusal->Check=LINK_PLAN_PITCH;return STATUS_GRAPHICS_INVALID_STRIDE;}
    input.HActive=t->HActive;input.HTotal=t->HActive+t->HBlank;
    input.HFrontPorch=t->HSyncOffset;input.HSyncWidth=t->HSyncWidth;
    input.VActive=t->VActive;input.VTotal=t->VActive+t->VBlank;
    input.VFrontPorch=t->VSyncOffset;input.VSyncWidth=t->VSyncWidth;
    input.PixelClockKhz=t->PixelClockKhz;input.PitchPixels=pitch/bytes;
    input.SourceFormat=Class==BC250_SOURCE_PLAN_64?BC250_DML201_SOURCE_RGB64:BC250_DML201_SOURCE_RGB32;
    input.Output=m->Protocol==BC250_LINK_DP?BC250_DML201_DP:BC250_DML201_HDMI;
    // The hardware pointer (dcn_cursor.c): AMD's display manager plans every RGB pipe with a 256-wide 32-bit cursor.
    // A timing that DML refuses with that cursor is planned again without one: the mode stays offered and has no
    // hardware pointer (dxgkrnl's pointer then). Without the pointer the width is 0 and the plan is the old one.
    input.DpLanes=m->Lanes;input.CursorWidth=DcnCursorPlanWidth(c->Device);
    input.AudioSampleRateKhz=192; // maximum admitted endpoint rate, not a guessed active stream.
    input.DchubRefClockKhz=m->Clocks.DchubRefClockKhz;input.DentistVcoKhz=m->Clocks.DentistVcoKhz;
    status=KeSaveExtendedProcessorState(XSTATE_MASK_LEGACY,&state);
    if(!NT_SUCCESS(status)) {Refusal->Check=LINK_PLAN_XSTATE;return status;}
    result=Bc250Dml201Plan(&input,c->DmlWorkspace,Bc250Dml201WorkspaceSize(),&m->Dml);
    if((result || !m->Dml.Valid) && input.CursorWidth) {
        input.CursorWidth=0;
        result=Bc250Dml201Plan(&input,c->DmlWorkspace,Bc250Dml201WorkspaceSize(),&m->Dml);
    }
    KeRestoreExtendedProcessorState(&state);
    m->CursorWidth=input.CursorWidth;
    if(result) {Refusal->Check=LINK_PLAN_DML_CALL;return STATUS_NOT_SUPPORTED;}
    if(!m->Dml.Valid) {Refusal->Check=LINK_PLAN_DML_INVALID;return STATUS_NOT_SUPPORTED;}
    sync.VReady=m->Dml.VReady;sync.VStartup=m->Dml.VStartup;
    sync.VUpdateOffset=m->Dml.VUpdateOffset;sync.VUpdateWidth=m->Dml.VUpdateWidth;
    Refusal->VStartup=sync.VStartup;
    result=Bc250OptcTimingReason(t,&sync);
    if(result!=BC250_OPTC_REASON_OK) {
        Refusal->Check=LINK_PLAN_OPTC;Refusal->Optc=(ULONG)result;return STATUS_NOT_SUPPORTED;
    }
    status=Bc250ScalerPlan(t->HActive,t->VActive,t->HActive,t->VActive,BC250_SCALING_IDENTITY,&m->Scaler);
    if(!NT_SUCCESS(status)) {Refusal->Check=LINK_PLAN_SCALER;return status;}
    m->Valid=TRUE;return status;
}

// BD-177: Refusal is optional and says which check refused, so one log line can name it. Nothing else about the
// admission changes: every check, its order and its status are the ones this function already answered.
// BD-407: Class is the plan class of the display plan (PlanDisplay). The checks before it do not read the class.
static NTSTATUS PlanWire(CONNECTOR_LINK* c,const BC250_SINK* Sink,const BC250_TARGET_TIMING* t,ULONG Class,
    ULONG WireBpc,BOOLEAN Hdr10,LINK_MODE* m,LINK_PLAN_REFUSAL* Refusal)
{
    NTSTATUS status;LINK_PLAN_REFUSAL local;ULONG protocol;UCHAR caps[16];
    if(!Refusal)Refusal=&local;
    RtlZeroMemory(Refusal,sizeof(*Refusal));
    RtlZeroMemory(m,sizeof(*m));
    Refusal->VBlank=t?t->VBlank:0;
    if(!Bc250TargetTimingValid(t)) {Refusal->Check=LINK_PLAN_TIMING;return STATUS_NOT_SUPPORTED;}
    if(t->PixelClockKhz<25000) {Refusal->Check=LINK_PLAN_CLOCK_FLOOR;return STATUS_NOT_SUPPORTED;}
    if(t->PixelClockKhz>Sink->MaxPixelClockKhz) {Refusal->Check=LINK_PLAN_CLOCK_SINK;return STATUS_NOT_SUPPORTED;}
    // BD-139: DP up to HBR3 x4 at RGB8, TMDS up to the 300 MHz of the HDMI 1.4 and DVI routes this driver drives.
    protocol=Protocol(Sink);
    if(t->PixelClockKhz>(protocol==BC250_LINK_DP?BC250_DP_MAX_PIXEL_KHZ:300000ul)) {
        Refusal->Check=LINK_PLAN_CLOCK_CEILING;return STATUS_NOT_SUPPORTED;
    }
    const BC250_DCN_CAPS* dcnCaps=c->Device->DcnCaps;
    const int pconAdmitted=(Bc250DcnCapsPcon(dcnCaps) && Bc250PconCapable(Sink))?1:0;
    if(WireBpc!=8u || Hdr10) {
        if(WireBpc!=10u || !Bc250DcnCapsHdr10(dcnCaps) ||
           !Bc250SinkTargetSupports10BitEx(Sink,t,c->PixelLimitKhz,c->RateLimit,
               pconAdmitted,Hdr10?1:0,c->PconFrlLimitGbps,c->PconFrlBlocked?1:0) ||
           (Hdr10 && !Bc250SinkSupportsHdr10Ex(Sink,pconAdmitted))) {
            Refusal->Check=LINK_PLAN_WIRE_HDR10;return STATUS_NOT_SUPPORTED;
        }
    }
    if(pconAdmitted) {
        if(!Bc250PconPlanMode(Sink,t,WireBpc,Hdr10?1:0,c->PconFrlLimitGbps,c->PconFrlBlocked?1:0,&m->PconPlan)) {
            Refusal->Check=LINK_PLAN_PCON_FRL;return STATUS_NOT_SUPPORTED;
        }
    }
    if(protocol==BC250_LINK_DP) {
        LinkCaps(c,Sink->Dpcd,caps);
        if(!(WireBpc==10u ? Bc250DpFirstRateBpc(caps,t->PixelClockKhz,10u) : Bc250DpFirstRate(caps,t->PixelClockKhz))) {
            Refusal->Check=LINK_PLAN_LINK_RATE;return STATUS_NOT_SUPPORTED;
        }
        if(c->PixelLimitKhz && t->PixelClockKhz>c->PixelLimitKhz) {
            Refusal->Check=LINK_PLAN_DTO;return STATUS_NOT_SUPPORTED;
        }
    }
    if(t->HActive>Bc250DcnCapsMaxTargetWidth(dcnCaps) ||
       t->VActive>Bc250DcnCapsMaxTargetHeight(dcnCaps)) {
        Refusal->Check=LINK_PLAN_EXTENT;return STATUS_NOT_SUPPORTED;
    }
    m->Timing=*t;m->Pitch=DcnPrimaryPitch(t->HActive);m->Protocol=protocol;
    m->WireBpc=WireBpc;m->Hdr10=Hdr10;
    m->Lanes=m->Protocol==BC250_LINK_DP?(Sink->Dpcd[DP_MAX_LANE_COUNT]&DP_MAX_LANE_COUNT_MASK):4u;
    if(!m->Pitch || (ULONGLONG)m->Pitch*t->VActive>c->Device->RuntimeFramebufferLength) {
        Refusal->Check=LINK_PLAN_PITCH;return STATUS_GRAPHICS_INVALID_STRIDE;
    }
    status=Bc250Dcn201ReadClocks(&c->Io,c->CrystalKhz,&m->Clocks);
    if(!NT_SUCCESS(status)) {Refusal->Check=LINK_PLAN_CLOCKS;return status;}
    // GitHub #45 review: above DPREFCLK the commit measures the refresh (MeasureDto), and that measurement checks
    // no refresh above BC250_REFRESH_MEASURE_MAX_HZ. Such a mode is refused here, before any hardware step, so a
    // measurement that cannot pass never sets the dto-ref ceiling for the other modes of this sink.
    if(protocol==BC250_LINK_DP && t->PixelClockKhz>m->Clocks.DpRefClockKhz &&
       (ULONGLONG)t->PixelClockKhz*1000u>(ULONGLONG)(t->HActive+t->HBlank)*(t->VActive+t->VBlank)*
       BC250_REFRESH_MEASURE_MAX_HZ) {
        Refusal->Check=LINK_PLAN_DTO_WINDOW;return STATUS_NOT_SUPPORTED;
    }
    status=PlanDisplay(c,Class,m,Refusal);
    if(NT_SUCCESS(status) && Bc250DcnCapsVrr(c->Device->DcnCaps)) {
        if(Bc250VrrComputeRange(Sink,t,BC250_VRR_OPTC2_MAX_VTOTAL,&m->VrrRange))
            m->VrrEligible=TRUE;
    }
    return status;
}

static NTSTATUS Plan(CONNECTOR_LINK* c,const BC250_SINK* Sink,const BC250_TARGET_TIMING* t,ULONG Class,LINK_MODE* m,
    LINK_PLAN_REFUSAL* Refusal)
{
    return PlanWire(c,Sink,t,Class,8u,FALSE,m,Refusal);
}
// The refusal in one greppable line. Every field is always present: the check that refused (the OPTC gate
// names its own term, so "check optc-vstartup-blank" is the whole reason), the status the caller sees, the
// prefetch the display plan asked for (0 when none was produced) and the target's own vertical blanking.
// The site is a literal of the format and not a %s, because a %s costs this line 32 characters of the ring's
// 159 and three of them do not fit (tools/quality/guardlog_width.py). Keep the four formats the same shape.
static void LogPlanRefusal(ULONG Site,const BC250_TARGET_TIMING* t,NTSTATUS Status,const LINK_PLAN_REFUSAL* r)
{
    static const char* const planChecks[]={"none","timing","clock-floor","clock-sink","clock-ceiling","extent",
        "pitch","clocks","xstate","dml-call","dml-invalid","optc","scaler","link-rate","dto-ref","dto-window",
        "wire-hdr10","pcon-frl","dsc"};
    const char* check=r->Check==LINK_PLAN_OPTC?Bc250OptcReasonName((int)r->Optc):
        (r->Check<RTL_NUMBER_OF(planChecks)?planChecks[r->Check]:"invalid");
    switch(Site) {
    case LINK_SITE_INHERITED:
        GuardLog("connector-link: inherited %lux%lu %lu kHz refused %08lX check %s vstartup %lu vblank %lu",
            t->HActive,t->VActive,t->PixelClockKhz,(ULONG)Status,check,r->VStartup,r->VBlank);break;
    case LINK_SITE_COMMIT:
        GuardLog("connector-link: commit %lux%lu %lu kHz refused %08lX check %s vstartup %lu vblank %lu",
            t->HActive,t->VActive,t->PixelClockKhz,(ULONG)Status,check,r->VStartup,r->VBlank);break;
    case LINK_SITE_CLASS64:
        GuardLog("connector-link: class64 %lux%lu %lu kHz refused %08lX check %s vstartup %lu vblank %lu",
            t->HActive,t->VActive,t->PixelClockKhz,(ULONG)Status,check,r->VStartup,r->VBlank);break;
    default:
        GuardLog("connector-link: target %lux%lu %lu kHz refused %08lX check %s vstartup %lu vblank %lu",
            t->HActive,t->VActive,t->PixelClockKhz,(ULONG)Status,check,r->VStartup,r->VBlank);break;
    }
}

// BD-407: the plan classes of a mode that has its 32-bit plan in m. The start says whether the owner of the pipe
// plans the 64-bit class (DcnPrimary64, from the row of the display IP). After the call m has the plan of the
// last class that the function planned, so a caller that needs the 32-bit plan of m gives a copy. The first
// refusal of a discovery gets one log line, and the count line of the discovery has the total.
static ULONG PlanClasses(CONNECTOR_LINK* c,LINK_MODE* m,LINK_CLASS_COUNT* Count)
{
    LINK_PLAN_REFUSAL refusal;NTSTATUS status;ULONGLONG start;
    if(!c->Device->DcnPrimary64)return BC250_SOURCE_PLAN_32;
    RtlZeroMemory(&refusal,sizeof(refusal));refusal.VBlank=m->Timing.VBlank;
    start=LinkNow();
    status=PlanDisplay(c,BC250_SOURCE_PLAN_64,m,&refusal);
    Count->Us+=LinkNow()-start;++Count->Tried;
    if(NT_SUCCESS(status)) {++Count->Valid;return BC250_SOURCE_PLAN_32|BC250_SOURCE_PLAN_64;}
    if(Count->Tried==Count->Valid+1)LogPlanRefusal(LINK_SITE_CLASS64,&m->Timing,status,&refusal);
    return BC250_SOURCE_PLAN_32;
}

static void LogOpenDiagnostic(const BC250_CONNECTOR_OPEN_DIAG* d,const char* When)
{
    static const char* const steps[]={"ready","framebuffer","inherited-pipe","signal","context-pool",
        "atom-pool","dml-pool","firmware","identity","atom-validate","reference-clock"};
    if(!d->Recorded)return;
    GuardLog("link: open %s gen %lu step %lu %s status %08lX atom %lu ready %lX",
        When,d->Generation,d->Step,d->Step<RTL_NUMBER_OF(steps)?steps[d->Step]:"invalid",
        (ULONG)d->Status,d->AtomReason,d->Readiness);
    GuardLog("connector-link: open pipe support %lX status %08lX valid %lX bottom %08lX control %08lX",
        d->Support,(ULONG)d->PipeStatus,d->PipeValid,d->Bottom,d->Control);
}

void ConnectorLinkLogOpen(BC250_DEVICE* Device)
{
    BC250_CONNECTOR_OPEN_DIAG open;
    BC250_CONNECTOR_TARGET_DIAG attempt;
    BC250_CONNECTOR_FAILURE_DIAG failure;
    BC250_CONNECTOR_RECOVERY_DIAG recovery;KIRQL irql;
    // This is also an on-demand summary. Copy retained scalar diagnostics
    // coherently, without waiting for a long hardware operation or reading MMIO.
    KeAcquireSpinLock(&Device->Connector.Lock,&irql);
    open=Device->Connector.FirstOpen;attempt=Device->Connector.FirstAttempt;
    failure=Device->Connector.FirstFailure;recovery=Device->Connector.FirstRecovery;
    KeReleaseSpinLock(&Device->Connector.Lock,irql);
    LogOpenDiagnostic(&open,"retained");LogTarget(&attempt,"first-retained");
    LogFailure(&failure,"first-retained");
    if(failure.Recorded)LogTarget(&failure.Target,"failed-retained");
    if(recovery.Recorded) {
        GuardLog("link: recovery retained attempt %lu status %08lX previous %lu generation-current %lu active %lu",
            recovery.Attempt,(ULONG)recovery.Status,recovery.PreviousValid,recovery.GenerationCurrent,recovery.Active);
        LogTarget(&recovery.Original.Target,"recovery-original");
        GuardLog("link: recovery replay-attempted %lu",recovery.ReplayAttempted);
        LogTarget(&recovery.PreviousTarget,"recovery-previous");
        LogFailure(&recovery.Original,"recovery-original");
        LogFailure(&recovery.Failure,"recovery-retained");
    }
}

static NTSTATUS OpenResult(BC250_DEVICE* Device,ULONG Generation,ULONG Step,NTSTATUS Status,BC250_ATOM_STATUS Reason)
{
    BC250_CONNECTOR_OPEN_DIAG d={0};KIRQL irql;
    d.Recorded=1;d.Generation=Generation;d.Step=Step;d.Status=Status;d.AtomReason=(ULONG)Reason;
    d.Readiness=(Device->RuntimeFramebuffer?1ul:0ul)|(Device->Modeset.InheritedSupport?2ul:0ul)|
        (Device->InheritedSignalValid?4ul:0ul);
    d.Support=Device->Modeset.InheritedSupport;d.PipeStatus=Device->Modeset.InheritedPipeStatus;
    d.PipeValid=Device->Modeset.InheritedPipe.Valid;d.Bottom=Device->Modeset.InheritedPipe.MpccBottom;
    d.Control=Device->Modeset.InheritedPipe.MpccControl;
    // Startup owns this record before worker publication. Later hotplug attempts
    // log their own result but cannot erase the first admission before Stop.
    KeAcquireSpinLock(&Device->Connector.Lock,&irql);
    if(!Device->Connector.FirstOpen.Recorded)Device->Connector.FirstOpen=d;
    KeReleaseSpinLock(&Device->Connector.Lock,irql);
    LogOpenDiagnostic(&d,"result");
    return Status;
}

static NTSTATUS OpenContext(BC250_DEVICE* Device,ULONG Generation,CONNECTOR_LINK** Out)
{
    CONNECTOR_LINK* c;NTSTATUS status=STATUS_INSUFFICIENT_RESOURCES;BC250_ATOM_STATUS reason=BC250_ATOM_OK;
    ULONG step=BC250_OPEN_CONTEXT_POOL;
    *Out=NULL;
    if(!Device->RuntimeFramebuffer)
        return OpenResult(Device,Generation,BC250_OPEN_FRAMEBUFFER,STATUS_NOT_SUPPORTED,reason);
    if(!Device->Modeset.InheritedSupport)
        return OpenResult(Device,Generation,BC250_OPEN_INHERITED_PIPE,STATUS_NOT_SUPPORTED,reason);
    if(!Device->InheritedSignalValid)
        return OpenResult(Device,Generation,BC250_OPEN_SIGNAL,STATUS_NOT_SUPPORTED,reason);
    c=ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(*c),LINK_TAG);
    if(!c)return OpenResult(Device,Generation,step,status,reason);
    c->Device=Device;c->Current.Inherited=LINK_INHERITED_MODE;
    step=BC250_OPEN_ATOM_POOL;
    c->AtomWorkspace=ExAllocatePool2(POOL_FLAG_NON_PAGED,Bc250AtomContextSize(),LINK_WORK_TAG);
    if(!c->AtomWorkspace)goto failed;
    step=BC250_OPEN_DML_POOL;
    c->DmlWorkspace=ExAllocatePool2(POOL_FLAG_NON_PAGED,Bc250Dml201WorkspaceSize(),LINK_WORK_TAG);
    if(!c->DmlWorkspace)goto failed;
    step=BC250_OPEN_FIRMWARE;
    status=AtomFirmwareCapture(Device,&c->Firmware,&reason);
    if(!NT_SUCCESS(status))goto failed;
    step=BC250_OPEN_IDENTITY;
    if(Device->Profile->DisplayRoute!=BC250_DISPLAY_DIRECT_DCN ||
       c->Firmware.Identity.VendorId!=Device->Profile->PciVendor ||
       c->Firmware.Identity.DeviceId!=Device->Profile->PciDevice) {
        status=STATUS_NOT_SUPPORTED;goto failed;
    }
    c->Io.AuxPath=&Device->Modeset.Aux0;
    c->Io.Context=c;c->Io.Read=LinkRead;c->Io.Write=LinkWrite;c->Io.Stall=LinkStall;
    c->Atom.Io.Context=c;c->Atom.Io.Owned=LinkOwned;c->Atom.Io.Allowed=AtomAllowed;
    c->Atom.Io.Read=AtomRead;c->Atom.Io.Write=AtomWrite;c->Atom.Io.DelayUs=LinkDelay;c->Atom.Io.NowUs=AtomNow;
    c->Atom.Image=&c->Firmware.Image;c->Atom.Plan=&c->AtomPlan;
    c->Atom.Workspace=c->AtomWorkspace;c->Atom.WorkspaceSize=Bc250AtomContextSize();
    step=BC250_OPEN_ATOM_VALIDATE;
    reason=Bc250LinkAtomValidate(&c->Atom);
    if(reason) {status=STATUS_NOT_SUPPORTED;goto failed;}
    step=BC250_OPEN_REFERENCE_CLOCK;
    reason=Bc250LinkAtomReferenceClock(&c->Firmware.Image,&c->CrystalKhz);
    if(reason) {status=STATUS_NOT_SUPPORTED;goto failed;}
    Begin(c,Generation,FALSE);*Out=c;
    return OpenResult(Device,Generation,BC250_OPEN_READY,STATUS_SUCCESS,BC250_ATOM_OK);
failed:
    AtomFirmwareRelease(&c->Firmware);
    if(c->AtomWorkspace)ExFreePoolWithTag(c->AtomWorkspace,LINK_WORK_TAG);
    if(c->DmlWorkspace)ExFreePoolWithTag(c->DmlWorkspace,LINK_WORK_TAG);
    ExFreePoolWithTag(c,LINK_TAG);return OpenResult(Device,Generation,step,status,reason);
}

// BD-122 and BD-139: the timing the firmware left running stays on the offered list once this driver owns the link,
// also when the EDID does not state it in the same form (a block this parser does not read, or a pixel clock that
// differs by its rounding). An EDID timing of the same sizes within 0.5% of its pixel clock is that timing already.
static BOOLEAN TimingMatchesInherited(const BC250_TARGET_TIMING* Request,const BC250_TARGET_TIMING* Firmware)
{
    ULONGLONG difference;
    if(Request->HActive!=Firmware->HActive || Request->VActive!=Firmware->VActive ||
       Request->HBlank!=Firmware->HBlank || Request->VBlank!=Firmware->VBlank)return FALSE;
    difference=Request->PixelClockKhz>Firmware->PixelClockKhz?
        Request->PixelClockKhz-Firmware->PixelClockKhz:Firmware->PixelClockKhz-Request->PixelClockKhz;
    return difference*200u<=Firmware->PixelClockKhz;
}
static void InheritedTarget(BC250_SINK* Sink,const BC250_TARGET_TIMING* t)
{
    ULONG i;
    for(i=0;i<Sink->TargetCount;++i) {
        if(TimingMatchesInherited(&Sink->Targets[i],t))return;
    }
    if(Sink->TargetCount>=BC250_EDID_MAX_MODES) {
        GuardLog("connector-link: inherited %lux%lu %lu kHz not offered, the target list is full",
            t->HActive,t->VActive,t->PixelClockKhz);
        return;
    }
    Sink->Targets[Sink->TargetCount++]=*t;
    GuardLog("connector-link: inherited %lux%lu %lu kHz total %lux%lu offered, the EDID does not list it",
        t->HActive,t->VActive,t->PixelClockKhz,t->HActive+t->HBlank,t->VActive+t->VBlank);
}

// A DP branch device names its first downstream port and the converter limit (0 for a DP port) that "limit" in the
// line of the sink is under, so a support report shows why a mode of a converter was not offered.
static void LogDownstream(const BC250_SINK* Sink,ULONG Generation)
{
    static const char* const types[]={"none","dp","vga","dvi","hdmi","other"};
    if(Sink->Kind!=BC250_SINK_DP || Sink->DownstreamType==BC250_DP_DOWNSTREAM_NONE)return;
    GuardLog("connector-link: sink generation %lu downstream %s ports %lu read %u cap %lu kHz",Generation,
        Sink->DownstreamType<RTL_NUMBER_OF(types)?types[Sink->DownstreamType]:"invalid",
        (ULONG)(Sink->Dpcd[DP_DOWN_STREAM_PORT_COUNT]&DP_PORT_COUNT_MASK),Sink->DownstreamRead,
        (ULONG)Sink->DownstreamKhz);
}

NTSTATUS ConnectorLinkPrepare(BC250_DEVICE* Device,BC250_SINK* Sink,ULONG Generation)
{
    CONNECTOR_LINK* c=Device->ConnectorLink;NTSTATUS status=STATUS_SUCCESS;ULONG i,count=0,fastest=0;
    BOOLEAN created=c==NULL;LINK_CLASS_COUNT class64={0};
    if(!Sink || Sink->Kind==BC250_SINK_NONE || Sink->TargetCount>BC250_EDID_MAX_MODES)
        return STATUS_INVALID_PARAMETER;
    // BD-407: the classes are those of this call. A target that the call does not keep has none.
    RtlZeroMemory(Sink->TargetPlans,sizeof(Sink->TargetPlans));
    // This attempt owns the terminal-cleanup result from here on: no earlier
    // attempt's restore failure, and no absence of one, is left to be read as
    // this attempt's (BD-169).
    Device->ConnectorLinkCleanup=STATUS_SUCCESS;
    GuardLog("connector-link: sink generation %lu kind %u adapter %u max %lu kHz limit %lu kHz",
        Generation,(unsigned)Sink->Kind,(unsigned)Sink->Adapter.type,
        (ULONG)Sink->Adapter.max_tmds_khz,(ULONG)Sink->MaxPixelClockKhz);
    LogDownstream(Sink,Generation);
    if(!c) {status=OpenContext(Device,Generation,&c);if(!NT_SUCCESS(status))return status;if(!c)return STATUS_DEVICE_NOT_READY;Device->ConnectorLink=c;}
    Begin(c,Generation,FALSE);
    // BD-139: a new discovery is a new attachment; what a failed training or measurement left does not carry over.
    c->RateLimit=0;c->PixelLimitKhz=0;c->PconFrlLimitGbps=0;c->PconFrlBlocked=FALSE;
    c->ActivePconFrlGbps=0;c->PconGeneration=0;
    RtlZeroMemory(&c->AdoptedTiming,sizeof(c->AdoptedTiming));
    if(c->Aux.Open) {status=CloseAux(c);if(!NT_SUCCESS(status))goto done;}
    for(i=0;i<Sink->TargetCount;++i) {
        LINK_PLAN_REFUSAL refusal;
        status=Plan(c,Sink,&Sink->Targets[i],BC250_SOURCE_PLAN_32,&c->Next,&refusal);
        if(NT_SUCCESS(status)) {
            const BC250_TARGET_TIMING* t=&Sink->Targets[i];
            // BD-139: each timing above the old 300 MHz ceiling says what it was offered with, the others only
            // count in the summary below, so a 48-timing EDID does not fill the ring.
            if(t->PixelClockKhz>300000ul)
                GuardLog("connector-link: target %lux%lu %lu kHz offered rate %lu lanes %lu",t->HActive,t->VActive,
                    t->PixelClockKhz,(ULONG)Bc250DpFirstRate(Sink->Dpcd,t->PixelClockKhz),c->Next.Lanes);
            if(!count || t->PixelClockKhz>Sink->Targets[fastest].PixelClockKhz)fastest=count;
            // BD-407: the classes have the index of the target in the list that this loop keeps. The plan of
            // each class is that of the commit, which runs the same two functions for the class of its source.
            Sink->TargetPlans[count]=(UCHAR)PlanClasses(c,&c->Next,&class64);
            Sink->Targets[count++]=*t;
        }
        else LogPlanRefusal(LINK_SITE_TARGET,&Sink->Targets[i],status,&refusal);
        if(!LinkOwned(c)) {status=STATUS_RETRY;goto done;}
    }
    if(count) {
        const BC250_TARGET_TIMING* t=&Sink->Targets[fastest];
        GuardLog("connector-link: offered %lu of %lu targets fastest %lux%lu %lu kHz rate %lu",count,
            Sink->TargetCount,t->HActive,t->VActive,t->PixelClockKhz,
            Protocol(Sink)==BC250_LINK_DP?(ULONG)Bc250DpFirstRate(Sink->Dpcd,t->PixelClockKhz):0ul);
    }
    Sink->TargetCount=count;if(!count) {status=STATUS_NOT_SUPPORTED;goto done;}
    if(created) {
        BC250_TARGET_TIMING inherited;
        // Recoverable timing comes from the live OTG, not an EDID timing with
        // similar dimensions. Reject before mutation if no complete plan exists.
        LinkStep(c,BC250_LINK_INHERITED_PLAN,FALSE);
        status=Bc250OptcReadTiming(&c->Io,(ULONG)(Device->InheritedSignal.PixelRate/1000),&inherited);
        // GitHub #45: every refusal of the firmware's link names its check, so a support report tells them apart.
        if(!NT_SUCCESS(status)) {
            GuardLog("connector-link: inherited timing %llu Hz refused %08lX check otg-read",
                Device->InheritedSignal.PixelRate,(ULONG)status);
            goto done;
        }
        if(inherited.HActive!=Device->InheritedSignal.ActiveSize.cx ||
           inherited.VActive!=Device->InheritedSignal.ActiveSize.cy ||
           inherited.HActive+inherited.HBlank!=Device->InheritedSignal.TotalSize.cx ||
           inherited.VActive+inherited.VBlank!=Device->InheritedSignal.TotalSize.cy ||
           Device->Post.Width!=inherited.HActive || Device->Post.Height!=inherited.VActive ||
           Device->Post.Pitch!=DcnPrimaryPitch(inherited.HActive)) {
            GuardLog("connector-link: inherited %lux%lu total %lux%lu post %lux%lu pitch %lu refused check post-size",
                inherited.HActive,inherited.VActive,inherited.HActive+inherited.HBlank,inherited.VActive+inherited.VBlank,
                Device->Post.Width,Device->Post.Height,Device->Post.Pitch);
            status=STATUS_NOT_SUPPORTED;goto done;
        }
        // BD-177: the inherited timing is the one refusal a start cannot explain from anywhere else, so it
        // says which check refused it. One line, written only when it refuses.
        {
            LINK_PLAN_REFUSAL refusal;
            status=Plan(c,Sink,&inherited,BC250_SOURCE_PLAN_32,&c->Current,&refusal);
            // Plan initializes the mode. The firmware still owns the clocks on refusal.
            c->Current.Inherited=LINK_INHERITED_MODE;
            if(!NT_SUCCESS(status)) {LogPlanRefusal(LINK_SITE_INHERITED,&inherited,status,&refusal);goto done;}
        }
        i=Sink->TargetCount;
        InheritedTarget(Sink,&inherited);count=Sink->TargetCount;
        // BD-407: a target that the call above added has the classes of its own plans. Its 32-bit plan stays
        // in c->Current, so a start that plans more classes plans them in a copy. A timing that the list had
        // already keeps the classes of the listed target.
        if(count>i) {
            Sink->TargetPlans[i]=(UCHAR)BC250_SOURCE_PLAN_32;
            if(Device->DcnPrimary64) {c->Next=c->Current;Sink->TargetPlans[i]=(UCHAR)PlanClasses(c,&c->Next,&class64);}
        }
        c->Protocol=Protocol(Sink);c->PixelKhz=(ULONG)(Device->InheritedSignal.PixelRate/1000);
        c->Lanes=4;c->Signal=Device->InheritedSignal;
        if(c->Protocol==BC250_LINK_DP) {
            UCHAR settings[2]={0};NTSTATUS close;
            status=Bc250AuxOpenForDetection(&c->Aux,&c->Io);
            if(NT_SUCCESS(status))status=Bc250AuxDpcdRead(&c->Aux,DP_LINK_BW_SET,settings,sizeof(settings));
            close=CloseAux(c);if(NT_SUCCESS(status))status=close;
            if(!NT_SUCCESS(status)) {
                GuardLog("connector-link: inherited link read refused %08lX check link-read",(ULONG)status);
                goto done;
            }
            c->Rate=settings[0];c->Lanes=settings[1]&DP_MAX_LANE_COUNT_MASK;
            // BD-139: HBR2 and HBR3 as well. A 304.25 MHz firmware timing (BD-122) runs on an HBR2 link.
            if(!LinkSettingsValid(c->Rate,c->Lanes)) {
                GuardLog("connector-link: inherited link rate %lu lanes %lu refused check link-settings",c->Rate,c->Lanes);
                status=STATUS_NOT_SUPPORTED;goto done;
            }
        }
        c->Current.Rate=c->Rate;c->Current.Lanes=c->Lanes;
        c->Active=TRUE;c->NeedsDisable=TRUE;RtlCopyMemory(c->Caps,Sink->Dpcd,sizeof(c->Caps));
        // The firmware's pipe, adopted with a complete plan: the hardware pointer gets that plan's cursor TTU.
        CursorPipe(c,&c->Current,TRUE);
    }
    status=STATUS_SUCCESS;
done:
    // BD-407: one line for the 64-bit class of a discovery, also when the discovery fails: the time of the
    // second plans is part of the operation deadline. A start that does not plan the class writes no line.
    if(class64.Tried)
        GuardLog("connector-link: class64 planned %lu of %lu targets in %lu us",class64.Valid,class64.Tried,
            (ULONG)class64.Us);
    GuardLog("connector-link: prepare generation %lu targets %lu status %08lX",Generation,count,(ULONG)status);
    End(c);
    // A retry must re-run cold admission. A half-prepared context must not
    // bypass the inherited recovery contract on the next discovery. The release
    // is terminal: it frees the context and clears Device->ConnectorLink, so the
    // caller's own release can only answer SUCCESS afterwards. Its result is
    // therefore kept on the device, because a failed AUX restore leaves the
    // session open (dpaux.c) and that obligation outlives this context
    // (BD-169 review). The retry contract is unchanged: the release still runs.
    if(created && !NT_SUCCESS(status)) {
        Device->ConnectorLinkCleanup=ConnectorLinkRelease(Device);
        if(!NT_SUCCESS(Device->ConnectorLinkCleanup))
            GuardLog("connector-link: prepare cleanup %08lX outlives this context",
                (ULONG)Device->ConnectorLinkCleanup);
    }
    return status;
}

static int TrainRead(void* Context,uint32_t Address,uint8_t* Data,unsigned Length)
{
    CONNECTOR_LINK* c=Context;NTSTATUS status;
    LinkStep(c,BC250_LINK_TRAIN,FALSE);status=Bc250AuxDpcdRead(&c->Aux,Address,Data,Length);
    if(!NT_SUCCESS(status))SaveFailure(c,status);return NT_SUCCESS(status)?0:-1;
}
static int TrainWrite(void* Context,uint32_t Address,const uint8_t* Data,unsigned Length)
{
    CONNECTOR_LINK* c=Context;ULONG got=0;NTSTATUS status;
    LinkStep(c,BC250_LINK_TRAIN,FALSE);
    status=Bc250AuxTransfer(&c->Aux,BC250_AUX_DP_WRITE,Address,(UCHAR*)Data,Length,&got);
    if(!NT_SUCCESS(status))SaveFailure(c,status);return NT_SUCCESS(status)?0:-1;
}
static int PconCurrent(void* Context)
{
    CONNECTOR_LINK* c=Context;
    return LinkOwned(c) && ConnectorGenerationCurrent(c->Device,c->Generation);
}
static int PconRead(void* Context,uint32_t Address,uint8_t* Data,uint32_t Length)
{
    CONNECTOR_LINK* c=Context;NTSTATUS status;
    LinkStep(c,BC250_LINK_PCON,FALSE);
    status=Bc250AuxDpcdRead(&c->Aux,Address,Data,Length);
    if(!NT_SUCCESS(status))SaveFailure(c,status);
    return NT_SUCCESS(status)?0:-1;
}
static int PconWrite(void* Context,uint32_t Address,const uint8_t* Data,uint32_t Length)
{
    CONNECTOR_LINK* c=Context;ULONG got=0;NTSTATUS status;
    LinkStep(c,BC250_LINK_PCON,FALSE);
    status=Bc250AuxTransfer(&c->Aux,BC250_AUX_DP_WRITE,Address,(UCHAR*)Data,Length,&got);
    if(!NT_SUCCESS(status))SaveFailure(c,status);
    return NT_SUCCESS(status)?0:-1;
}
static void PconDelay(void* Context,uint32_t Us) { (void)LinkDelay(Context,Us); }
static void PconIoInit(CONNECTOR_LINK* c,BC250_DP_PCON_IO* Io)
{
    Io->Context=c;Io->Current=PconCurrent;Io->Read=PconRead;Io->Write=PconWrite;
    Io->NowUs=AtomNow;Io->DelayUs=PconDelay;
}
static void PconLowerCeilingLocked(CONNECTOR_LINK* c,ULONG MinFrlGbps,ULONG TrainedFrlGbps)
{
    ULONG ceiling=(TrainedFrlGbps>0u && TrainedFrlGbps<MinFrlGbps) ?
        TrainedFrlGbps : Bc250PconFrlLowerGbps(MinFrlGbps);
    if(ceiling==0u) {
        c->PconFrlBlocked=TRUE;
        c->PconFrlLimitGbps=0u;
    } else if(!c->PconFrlBlocked && (!c->PconFrlLimitGbps || ceiling<c->PconFrlLimitGbps)) {
        c->PconFrlLimitGbps=ceiling;
    }
}
static void ForgetPconLocked(CONNECTOR_LINK* c)
{
    c->UsedPconFrl=FALSE;c->UsedPconColorConv=FALSE;c->ActivePconFrlGbps=0;c->PconGeneration=0;
}
static void ConnectorLinkDisarmPconLocked(CONNECTOR_LINK* c)
{
    if(!c || (!c->UsedPconFrl && !c->UsedPconColorConv)) return;
    // Guard on c->PconGeneration (the generation that armed PCON), never c->Generation (which
    // ConnectorLinkDisable overwrites with the new generation on hotplug/unplug), and preserve
    // c->Failure / c->Step so best-effort disarm cannot mask a real subsequent Apply failure.
    if(c->PconGeneration!=0u && LinkOwned(c) &&
       ConnectorGenerationCurrent(c->Device,c->PconGeneration)) {
        BC250_CONNECTOR_FAILURE_DIAG savedFailure=c->Failure;
        ULONG savedStep=c->Step;
        BOOLEAN openedHere=FALSE;
        if(NT_SUCCESS(OpenAuxIfClosed(c,&openedHere))) {
            BC250_DP_PCON_IO pconIo;
            PconIoInit(c,&pconIo);
            (void)Bc250DpPconReset(&pconIo,c->UsedPconFrl?1:0,c->UsedPconColorConv?1:0);
        }
        if(openedHere) (void)CloseAux(c);
        c->Failure=savedFailure;
        c->Step=savedStep;
    }
    ForgetPconLocked(c);
}
static int DscRead(void* Context,uint32_t Address,uint8_t* Data,uint32_t Length)
{
    CONNECTOR_LINK* c=Context;NTSTATUS status;
    LinkStep(c,BC250_LINK_DSC,FALSE);
    status=Bc250AuxDpcdRead(&c->Aux,Address,Data,Length);
    if(!NT_SUCCESS(status))SaveFailure(c,status);
    return NT_SUCCESS(status)?0:-1;
}
static int DscWrite(void* Context,uint32_t Address,const uint8_t* Data,uint32_t Length)
{
    CONNECTOR_LINK* c=Context;ULONG got=0;NTSTATUS status;
    LinkStep(c,BC250_LINK_DSC,FALSE);
    status=Bc250AuxTransfer(&c->Aux,BC250_AUX_DP_WRITE,Address,(UCHAR*)Data,Length,&got);
    if(!NT_SUCCESS(status))SaveFailure(c,status);
    return NT_SUCCESS(status)?0:-1;
}
static void DscIoInit(CONNECTOR_LINK* c,BC250_DP_DSC_IO* Io)
{
    Io->Context=c;Io->Current=PconCurrent;Io->Read=DscRead;Io->Write=DscWrite;
}
static NTSTATUS ConnectorLinkDisarmDscLocked(CONNECTOR_LINK* c)
{
    BC250_CONNECTOR_FAILURE_DIAG savedFailure;
    ULONG savedStep;
    BOOLEAN openedHere;
    NTSTATUS status=STATUS_SUCCESS;
    if(!c->UsedDsc)return STATUS_SUCCESS;
    // Do not mistake a power drain for a new receiver. Retire a stale
    // generation only when the replacement generation itself is current.
    if(!LinkOwned(c) || !c->DscGeneration || !ConnectorGenerationCurrent(c->Device,c->Generation))
        return STATUS_RETRY;
    if(c->DscGeneration!=c->Generation) {
        c->UsedDsc=FALSE;c->DscGeneration=0;
        return STATUS_SUCCESS;
    }
    savedFailure=c->Failure;savedStep=c->Step;
    status=OpenAuxIfClosed(c,&openedHere);
    if(NT_SUCCESS(status)) {
        BC250_DP_DSC_IO dscIo;
        DscIoInit(c,&dscIo);
        if(!PconCurrent(c))status=STATUS_RETRY;
        else if(Bc250DpDscSetRxEnable(&dscIo,BC250_DP_DSC_RX_DISABLE)!=BC250_DP_DSC_OK)
            status=PconCurrent(c)?STATUS_IO_DEVICE_ERROR:STATUS_RETRY;
    }
    if(openedHere) {
        NTSTATUS close=CloseAux(c);
        if(NT_SUCCESS(status))status=close;
    }
    c->Failure=savedFailure;c->Step=savedStep;
    if(NT_SUCCESS(status) && !PconCurrent(c))status=STATUS_RETRY;
    if(NT_SUCCESS(status)) {c->UsedDsc=FALSE;c->DscGeneration=0;}
    return status;
}
static int CecRead(void* Context,uint32_t Address,uint8_t* Data,uint32_t Length)
{
    CONNECTOR_LINK* c=Context;NTSTATUS status;
    LinkStep(c,BC250_LINK_CEC,FALSE);
    status=Bc250AuxDpcdRead(&c->Aux,Address,Data,Length);
    return NT_SUCCESS(status)?0:-1;
}
static int CecWrite(void* Context,uint32_t Address,const uint8_t* Data,uint32_t Length)
{
    CONNECTOR_LINK* c=Context;ULONG got=0;NTSTATUS status;
    LinkStep(c,BC250_LINK_CEC,FALSE);
    status=Bc250AuxTransfer(&c->Aux,BC250_AUX_DP_WRITE,Address,(UCHAR*)Data,Length,&got);
    return NT_SUCCESS(status)?0:-1;
}
static void CecDelay(void* Context,uint32_t Us) { (void)LinkDelay(Context,Us); }
static void CecIoInit(CONNECTOR_LINK* c,BC250_DP_CEC_IO* Io)
{
    // LinkOwned enforces ConnectorGenerationCurrent when Cleanup == FALSE and allows
    // best-effort teardown/suspend AUX writes when Cleanup == TRUE.
    Io->Context=c;Io->Current=LinkOwned;Io->Read=CecRead;Io->Write=CecWrite;
    Io->NowUs=AtomNow;Io->DelayUs=CecDelay;
}
static void CecSnapshotBeginLocked(CONNECTOR_LINK* c)
{
    KIRQL irql;
    KeAcquireSpinLock(&c->Device->Connector.CecLock,&irql);
    c->CecWork=c->Device->Connector.Cec;
    KeReleaseSpinLock(&c->Device->Connector.CecLock,irql);
    c->CecWork.RxHead=0u;
    c->CecWork.RxCountQueued=0u;
    c->CecWork.RxRingOverflows=0u;
    c->CecWork.RxHwOverflows=0u;
    c->CecWork.TxCount=0u;
    c->CecWork.RxCount=0u;
    RtlZeroMemory(c->CecWork.RxRing,sizeof(c->CecWork.RxRing));
}
static void CecCommitDeltaLocked(CONNECTOR_LINK* c,ULONG ExpectedGeneration,
    BOOLEAN UpdateConfig,BOOLEAN UpdateSuspend,BOOLEAN UpdateGeneration)
{
    BC250_DP_CEC_STATE* dst=&c->Device->Connector.Cec;
    BC250_DP_CEC_RX_FRAME frame;
    KIRQL irql;
    KeAcquireSpinLock(&c->Device->Connector.CecLock,&irql);
    if(dst->Generation==ExpectedGeneration) {
        if(UpdateGeneration) dst->Generation=c->CecWork.Generation;
        if(UpdateConfig) {
            dst->Enabled=c->CecWork.Enabled;
            dst->Snooping=c->CecWork.Snooping;
            dst->LogicalAddrMask=c->CecWork.LogicalAddrMask;
            dst->DesiredEnabled=c->CecWork.DesiredEnabled;
            dst->DesiredSnooping=c->CecWork.DesiredSnooping;
            dst->DesiredLogicalAddrMask=c->CecWork.DesiredLogicalAddrMask;
            if(!dst->Enabled) {
                dst->RxHead=0u;
                dst->RxCountQueued=0u;
                RtlZeroMemory(dst->RxRing,sizeof(dst->RxRing));
            }
        }
        if(UpdateSuspend) {
            dst->Suspended=c->CecWork.Suspended;
            if(dst->Suspended) {
                dst->RxHead=0u;
                dst->RxCountQueued=0u;
                RtlZeroMemory(dst->RxRing,sizeof(dst->RxRing));
            }
        }
        if(c->CecWork.TxCount>0u) {
            dst->TxCount+=c->CecWork.TxCount;
        }
        dst->RxHwOverflows+=c->CecWork.RxHwOverflows;
        if(c->CecWork.RxRingOverflows>0u) {
            dst->RxRingOverflows+=c->CecWork.RxRingOverflows;
            dst->RxCount+=c->CecWork.RxRingOverflows;
            dst->NextRxSeq+=c->CecWork.RxRingOverflows;
        }
        while(Bc250DpCecPopRx(&c->CecWork,&frame)) {
            Bc250DpCecPushRx(dst,frame.Data,frame.Length,frame.RxInfo,frame.TimestampUs);
        }
    }
    KeReleaseSpinLock(&c->Device->Connector.CecLock,irql);
}
static void CecSuspendLocked(CONNECTOR_LINK* c,BOOLEAN HardwareAccess)
{
    ULONG expectedGen;
    if(!c)return;
    CecSnapshotBeginLocked(c);
    expectedGen=c->CecWork.Generation;
    if(HardwareAccess && c->CecWork.Connected && c->CecWork.Supported && c->CecWork.Enabled &&
       c->Device->Mmio && c->Device->DcnWriteEnabled) {
        BC250_CONNECTOR_FAILURE_DIAG savedFailure=c->Failure;
        ULONG savedStep=c->Step;
        BOOLEAN openedHere=FALSE;
        if(NT_SUCCESS(OpenAuxIfClosed(c,&openedHere))) {
            BC250_DP_CEC_IO cecIo;
            CecIoInit(c,&cecIo);
            (void)Bc250DpCecSuspend(&cecIo,&c->CecWork);
        } else {
            (void)Bc250DpCecSuspend(NULL,&c->CecWork);
        }
        if(openedHere) (void)CloseAux(c);
        c->Failure=savedFailure;
        c->Step=savedStep;
    } else {
        (void)Bc250DpCecSuspend(NULL,&c->CecWork);
    }
    CecCommitDeltaLocked(c,expectedGen,TRUE,TRUE,FALSE);
}
static void CecResumeReapplyAuxLocked(CONNECTOR_LINK* c,ULONG Generation)
{
    ULONG expectedGen;
    if(!c)return;
    CecSnapshotBeginLocked(c);
    expectedGen=c->CecWork.Generation;
    if(c->CecWork.Connected && c->CecWork.Supported && c->CecWork.DesiredEnabled &&
       c->Device->Mmio && c->Device->DcnWriteEnabled) {
        BC250_CONNECTOR_FAILURE_DIAG savedFailure=c->Failure;
        ULONG savedStep=c->Step;
        BOOLEAN openedHere=FALSE;
        if(NT_SUCCESS(OpenAuxIfClosed(c,&openedHere))) {
            BC250_DP_CEC_IO cecIo;
            CecIoInit(c,&cecIo);
            (void)Bc250DpCecResume(&cecIo,&c->CecWork,Generation);
        } else {
            c->CecWork.Generation=Generation;
            c->CecWork.Suspended=0u;
            c->CecWork.Enabled=0u;
            c->CecWork.Snooping=0u;
            c->CecWork.LogicalAddrMask=0u;
        }
        if(openedHere) (void)CloseAux(c);
        c->Failure=savedFailure;
        c->Step=savedStep;
    } else {
        (void)Bc250DpCecResume(NULL,&c->CecWork,Generation);
    }
    CecCommitDeltaLocked(c,expectedGen,TRUE,TRUE,TRUE);
}
static void CecResumeReapplyLocked(CONNECTOR_LINK* c,ULONG Generation)
{
    if(!c)return;
    Begin(c,Generation,FALSE);
    CecResumeReapplyAuxLocked(c,Generation);
    End(c);
}
static void CecDisableOnReleaseLocked(CONNECTOR_LINK* c)
{
    if(!c || !c->Device->Mmio || !c->Device->DcnWriteEnabled)return;
    CecSnapshotBeginLocked(c);
    if(!c->CecWork.Connected || !c->CecWork.Supported || !c->CecWork.Enabled)return;
    Begin(c,c->Generation,TRUE);
    {
        BC250_CONNECTOR_FAILURE_DIAG savedFailure=c->Failure;
        ULONG savedStep=c->Step;
        BOOLEAN openedHere=FALSE;
        if(NT_SUCCESS(OpenAuxIfClosed(c,&openedHere))) {
            BC250_DP_CEC_IO cecIo;
            CecIoInit(c,&cecIo);
            (void)Bc250DpCecSetConfig(&cecIo,&c->CecWork,0,0,0u);
        }
        if(openedHere) (void)CloseAux(c);
        c->Failure=savedFailure;
        c->Step=savedStep;
    }
    End(c);
}
static int TrainEnable(void* Context,unsigned Rate,unsigned Lanes,int Enhanced)
{
    CONNECTOR_LINK* c=Context;NTSTATUS status;
    c->Rate=Rate;c->Lanes=Lanes;c->Protocol=BC250_LINK_DP;c->TxKhz=Rate*27000u;c->NeedsDisable=TRUE;
    LINK_CALL(c,BC250_LINK_PHY,Bc250DpPhyConfigure(&c->Io,Lanes,Enhanced));
    if(c->TrainBpc==10u) {
        LINK_ATOM(c,BC250_LINK_STREAM,Bc250LinkAtomStreamBpc(&c->Atom,BC250_LINK_DP,c->PixelKhz,Lanes,Rate,10u));
    } else {
        LINK_ATOM(c,BC250_LINK_STREAM,Bc250LinkAtomStream(&c->Atom,BC250_LINK_DP,c->PixelKhz,Lanes,Rate));
    }
    LINK_ATOM(c,BC250_LINK_TX_ENABLE,Bc250LinkAtomTransmitter(&c->Atom,BC250_LINK_TX_ON,BC250_LINK_DP,Rate*27000u,Lanes,0,0));
    LINK_CALL(c,BC250_LINK_ROUTE,Bc250Dcn201Route(&c->Io,BC250_LINK_DP,1));
    return 0;
}
static int TrainPattern(void* Context,unsigned Pattern)
{
    CONNECTOR_LINK* c=Context;NTSTATUS status;
    LINK_CALL(c,BC250_LINK_PHY,Bc250DpPhyPattern(&c->Io,Pattern,(int)c->Training.Enhanced));return 0;
}
static int TrainDrive(void* Context,unsigned Swing,unsigned Pre)
{
    CONNECTOR_LINK* c=Context;
    LINK_ATOM(c,BC250_LINK_PHY,Bc250LinkAtomTransmitter(&c->Atom,BC250_LINK_TX_DRIVE,BC250_LINK_DP,
        c->Rate*27000u,c->Lanes,Swing,Pre));return 0;
}
static int TrainDisable(void* Context)
{
    CONNECTOR_LINK* c=Context;BOOLEAN cleanup=c->Cleanup;int result;
    NTSTATUS status;BC250_ATOM_STATUS atomStatus;
    BC250_CONNECTOR_FAILURE_DIAG original=c->Failure;
    // The train helper invokes this on generation cancellation too. The passive
    // operation still owns MMIO; cleanup may disable the old PHY, never new AUX.
    c->Cleanup=TRUE;
    RtlZeroMemory(&c->Failure,sizeof(c->Failure));
    LinkStep(c,BC250_LINK_PHY,FALSE);
    status=Bc250DpPhyDisableTraining(&c->Io);result=!NT_SUCCESS(status);
    if(result)SaveFailure(c,status);
    LinkStep(c,BC250_LINK_TX_DISABLE,TRUE);
    atomStatus=Bc250LinkAtomTransmitter(&c->Atom,BC250_LINK_TX_OFF,BC250_LINK_DP,c->Rate*27000u,c->Lanes,0,0);
    c->Atom.Last.Status=atomStatus;
    if(atomStatus) {SaveFailure(c,STATUS_IO_DEVICE_ERROR);result=1;}
    if(c->Failure.Recorded)c->TrainingCleanup=c->Failure;
    c->Failure=original;
    c->Cleanup=cleanup;if(!result)c->NeedsDisable=FALSE;return result?-1:0;
}

// The hardware pointer on the pipe of m (dcn_cursor.c). WriteTtu: the pipe's requestor is not the plan's (the
// inherited timing), so the cursor writes the plan's two cursor TTU words itself.
static void CursorPipe(CONNECTOR_LINK* c,const LINK_MODE* m,BOOLEAN WriteTtu)
{
    BC250_CURSOR_PIPE pipe;
    RtlZeroMemory(&pipe,sizeof(pipe));
    pipe.RefClockKhz=m->Clocks.DchubRefClockKhz;pipe.PixelClockKhz=m->Timing.PixelClockKhz;
    pipe.CursorWidth=m->Valid?m->CursorWidth:0u;pipe.WriteTtu=WriteTtu;
    pipe.Delivery=m->Dml.Ttu.refcyc_per_req_delivery_cur0;pipe.DeliveryPre=m->Dml.Ttu.refcyc_per_req_delivery_pre_cur0;
    pipe.QosLevelFixed=m->Dml.Ttu.qos_level_fixed_cur0;pipe.QosRampDisable=m->Dml.Ttu.qos_ramp_disable_cur0;
    DcnCursorPipeReady(c->Device,&pipe);
}

// Read live DIG0 transmitter enable and mode through the checked ATOM read gate.
// When !c->NeedsDisable, firmware after an S4 wake can still have DIG0 enabled;
// returning the live DIG_MODE lets DisableOwned run TX_OFF with valid arguments.
static NTSTATUS HardwareTxActive(CONNECTOR_LINK* c,BOOLEAN* Active,ULONG* LiveProtocol)
{
    uint32_t en=0,be=0;ULONG mode;
    *Active=FALSE;*LiveProtocol=c->Protocol;
    if(AtomRead(c,BC250_REG_DMU_DIG0_DIG_BE_EN_CNTL/4u,&en))
        return NT_SUCCESS(c->IoStatus)?STATUS_DEVICE_NOT_READY:c->IoStatus;
    if(!(en&DIG0_DIG_BE_EN_CNTL__DIG_ENABLE_MASK))return STATUS_SUCCESS;
    *Active=TRUE;
    if(AtomRead(c,BC250_REG_DMU_DIG0_DIG_BE_CNTL/4u,&be))
        return NT_SUCCESS(c->IoStatus)?STATUS_DEVICE_NOT_READY:c->IoStatus;
    mode=(ULONG)((be&DIG0_DIG_BE_CNTL__DIG_MODE_MASK)>>DIG0_DIG_BE_CNTL__DIG_MODE__SHIFT);
    if(mode==BC250_LINK_DP || mode==BC250_LINK_DVI || mode==BC250_LINK_HDMI)*LiveProtocol=mode;
    return STATUS_SUCCESS;
}

static NTSTATUS HardwareOutputActive(CONNECTOR_LINK* c,BOOLEAN* Active)
{
    uint32_t dp=0,en=0;
    *Active=FALSE;
    if(AtomRead(c,BC250_REG_DMU_DP0_DP_VID_STREAM_CNTL/4u,&dp))
        return NT_SUCCESS(c->IoStatus)?STATUS_DEVICE_NOT_READY:c->IoStatus;
    if(dp&(DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_ENABLE_MASK|
           DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_STATUS_MASK)) {*Active=TRUE;return STATUS_SUCCESS;}
    if(AtomRead(c,BC250_REG_DMU_DIG0_DIG_BE_EN_CNTL/4u,&en))
        return NT_SUCCESS(c->IoStatus)?STATUS_DEVICE_NOT_READY:c->IoStatus;
    if(en&DIG0_DIG_BE_EN_CNTL__DIG_ENABLE_MASK)*Active=TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS DisableOwned(CONNECTOR_LINK* c)
{
    NTSTATUS status;
    BOOLEAN hwTx=FALSE;
    ULONG txProto=c->Protocol;
    c->Phase=1;
    DcnCursorPipeGone(c->Device);
    // Fail at the first boundary. Recovery gets a separate attempt and cannot
    // replace the failing ATOM result with a later successful TX_OFF.
    if(c->Aux.Open) {LINK_CALL(c,BC250_LINK_AUX_CLOSE,CloseAux(c));}
    LINK_CALL(c,BC250_LINK_PLANE_BLANK,Bc250Dcn201PlaneBlank(&c->Io,1));
    LINK_CALL(c,BC250_LINK_VISIBILITY,DcnSetVisibility(c->Device,FALSE));
    // Quiesce any hardware-active DP video stream before Apply stops OTG0.
    // After an S4 wake while inactive, or a protocol switch, firmware can
    // leave DP0_DP_VID_STREAM_CNTL active while c->NeedsDisable is FALSE;
    // Bc250DpStreamBlank is a single-read no-op when the stream is off.
    if(c->UsedDpHdrPackets) {
        LINK_CALL(c,BC250_LINK_STREAM_BLANK,DpInfoUpdateLocked(c,0,8u,0,NULL));
        c->UsedDpHdrPackets=FALSE;
    }
    if(c->UsedVrr) {
        ConnectorLinkDisarmVrrLocked(c,c->Device,TRUE);
    }
    LINK_CALL(c,BC250_LINK_STREAM_BLANK,Bc250DpStreamBlank(&c->Io));
    if(c->UsedDsc) {
        LINK_CALL(c,BC250_LINK_DSC,ConnectorLinkDisarmDscLocked(c));
    }
    if(c->UsedPconFrl || c->UsedPconColorConv) {
        ConnectorLinkDisarmPconLocked(c);
    }
    c->ActivePconFrlGbps=0;
    if(c->Hdmi.Dirty) {
        LINK_CALL(c,BC250_LINK_HDMI_RESTORE,
            Bc250HdmiLinkRestore(&c->Hdmi)?STATUS_DEVICE_DATA_ERROR:STATUS_SUCCESS);
    }
    if(!c->NeedsDisable) {
        LINK_CALL(c,BC250_LINK_TX_DISABLE,HardwareTxActive(c,&hwTx,&txProto));
    }
    if(c->NeedsDisable || hwTx) {
        ULONG txLanes=c->NeedsDisable?c->Lanes:4u;
        ULONG txKhz;
        if(c->NeedsDisable) {
            txProto=c->Protocol;
            if(c->TxKhz)txKhz=c->TxKhz;
            else txKhz=txProto==BC250_LINK_DP?c->Rate*27000u:c->PixelKhz;
        } else {
            if(txProto!=BC250_LINK_DP && txProto!=BC250_LINK_DVI && txProto!=BC250_LINK_HDMI)
                txProto=BC250_LINK_DP;
            txKhz=txProto==BC250_LINK_DP?10u*27000u:148500u;
        }
        LINK_ATOM(c,BC250_LINK_TX_DISABLE,Bc250LinkAtomTransmitter(&c->Atom,BC250_LINK_TX_OFF,txProto,
            txKhz,txLanes,0,0));
        c->NeedsDisable=FALSE;
        c->TxKhz=0;
    }
    c->Active=FALSE;return STATUS_SUCCESS;
}

NTSTATUS ConnectorLinkDisable(BC250_DEVICE* Device,ULONG Generation)
{
    CONNECTOR_LINK* c=Device->ConnectorLink;BC250_WRITER_CLAIM claim;ULONG sinkGeneration;NTSTATUS status,finish;KIRQL irql;
    if(Device->DisplayBridgeOps!=NULL && Device->DisplayBridgeContext!=NULL) {
        NTSTATUS bridgeStatus=STATUS_SUCCESS;
        DcnCursorPipeGone(Device);
        DpAudioStop(Device);
        if(!DpAudioQuiesced(Device))return STATUS_DEVICE_NOT_READY;
        if(!WddmPrimaryExclusiveBeginClaim(Device,BC250_SCANOUT_SOURCE_UNBOUND,BC250_WRITER_LINK_DISABLE,&claim,NULL))return STATUS_DEVICE_BUSY;
        if(Device->DisplayBridgeOps->BlankOutput!=NULL)
            bridgeStatus=Device->DisplayBridgeOps->BlankOutput(Device,Device->DisplayBridgeContext,TRUE);
        Device->SourceVisible=FALSE;Device->ModeActive=FALSE;
        finish=WddmPrimaryExclusiveEndClaim(Device,&claim,TRUE);
        if(!NT_SUCCESS(finish))bridgeStatus=finish;
        return bridgeStatus;
    }
    if(!c)return STATUS_DEVICE_NOT_READY;
    DcnCursorPipeGone(Device);  // before the early returns: the link is going away, whatever they answer
    DpAudioStop(Device);
    if(!DpAudioQuiesced(Device))return STATUS_DEVICE_NOT_READY;
    // .35's journal belongs to the inherited timing only. Discharge it before
    // this owner changes any clocks; otherwise stop could replay it over HDMI.
    if(!HdmiLinkStop(Device))return STATUS_DEVICE_DATA_ERROR;
    if(!WddmPrimaryExclusiveBeginClaim(Device,BC250_SCANOUT_SOURCE_UNBOUND,BC250_WRITER_LINK_DISABLE,&claim,NULL))return STATUS_DEVICE_BUSY;
    // I3 before the flag below: later writers find this bridge current with HUBP blank.
    DcnLinkSurfaceAdopt(Device);
    // c->Generation is this operation's generation while it runs (LinkOwned), and, after it, the sink generation of
    // the mode that an active link carries (ConnectorLinkCurrentSignal, ConnectorLinkPlaneDml). A disable that fails
    // partway (DisableOwned returns before Active=FALSE) leaves the old sink's mode on the link: it keeps the old
    // sink's generation, so that those readers answer NOT_READY for the new sink and not the old signal. The worker
    // runs the disable again (ConnectorDisableNext, connector.c).
    sinkGeneration=c->Generation;
    Begin(c,Generation,TRUE);status=DisableOwned(c);End(c);
    if(c->Active)c->Generation=sinkGeneration;
    // A detach ends the rollback scope. A later sink, even with the same mode,
    // must never receive the previous monitor's timing as error recovery.
    c->Current.Valid=FALSE;c->Previous.Valid=FALSE;c->Detached.Valid=FALSE;
    WireReset(Device);SourceOff(Device);AudioSinkForget(Device);
    KeAcquireSpinLock(&Device->Connector.CecLock,&irql);
    Bc250DpCecStateDetach(&Device->Connector.Cec);
    KeReleaseSpinLock(&Device->Connector.CecLock,irql);
    InterlockedExchange(&Device->RuntimeDisplayChanged,1);
    InterlockedExchange(&Device->RuntimePostValid,0);
    Bc250PostTargetInvalidateRuntime(&Device->DisplayLifecycle.PostTarget, 1);
    finish=WddmPrimaryExclusiveEndClaim(Device,&claim,TRUE);
    if(!NT_SUCCESS(finish))status=finish;
    return status;
}

NTSTATUS ConnectorLinkCheck(BC250_DEVICE* Device,const BC250_SINK* Sink,ULONG Generation)
{
    CONNECTOR_LINK* c=Device->ConnectorLink;UCHAR linkStatus[6];ULONG lane;NTSTATUS status,close;
    if(!c || Sink->Kind!=BC250_SINK_DP || !c->Active)return STATUS_RETRY;
    Begin(c,Generation,FALSE);
    if(c->Aux.Open) {status=CloseAux(c);if(!NT_SUCCESS(status)) {End(c);return status;}}
    status=Bc250AuxOpenForDetection(&c->Aux,&c->Io);
    if(NT_SUCCESS(status))status=Bc250AuxDpcdRead(&c->Aux,DP_LANE0_1_STATUS,linkStatus,sizeof(linkStatus));
    if(NT_SUCCESS(status)) {
        CecSnapshotBeginLocked(c);
        if(c->CecWork.Connected && c->CecWork.Supported && !c->CecWork.Suspended &&
           c->CecWork.Generation==Generation) {
            BC250_CONNECTOR_FAILURE_DIAG savedFailure=c->Failure;
            ULONG savedStep=c->Step;
            BC250_DP_CEC_IO cecIo;
            int cecHandled=0;
            CecIoInit(c,&cecIo);
            (void)Bc250DpCecHandleIrq(&cecIo,&c->CecWork,&cecHandled);
            CecCommitDeltaLocked(c,Generation,FALSE,FALSE,FALSE);
            c->Failure=savedFailure;
            c->Step=savedStep;
        }
    }
    if(NT_SUCCESS(status) && c->ActivePconFrlGbps>0u &&
       Bc250DcnCapsPcon(Device->DcnCaps)) {
        BC250_DP_PCON_IO pconIo;
        PconIoInit(c,&pconIo);
        if(Bc250DpPconCheckActive(&pconIo,c->Current.PconPlan.MinFrlGbps,NULL)!=BC250_DP_PCON_OK)
            status=STATUS_RETRY;
    }
    close=CloseAux(c);End(c);
    if(!NT_SUCCESS(close))return close;
    if(!NT_SUCCESS(status))return STATUS_RETRY;
    for(lane=0;lane<c->Lanes;++lane) {
        UCHAR nibble=(UCHAR)((linkStatus[lane/2]>>((lane&1u)*4u))&15u);
        if((nibble&(DP_LANE_CR_DONE|DP_LANE_CHANNEL_EQ_DONE|DP_LANE_SYMBOL_LOCKED))!=
            (DP_LANE_CR_DONE|DP_LANE_CHANNEL_EQ_DONE|DP_LANE_SYMBOL_LOCKED))return STATUS_RETRY;
    }
    return (linkStatus[2]&DP_INTERLANE_ALIGN_DONE)?STATUS_SUCCESS:STATUS_RETRY;
}

// BD-139: one line per failed rate and one for the result, so the ring says which rate trained with which pattern.
// A clock recovery or equalization failure at a rate above HBR keeps this attachment below that rate: Plan then
// refuses the modes that need it with check link-rate, before any hardware is touched, and every mode a slower rate
// carries stays as it was. The commit itself fails and recovers the previous mode.
static void TrainingResult(CONNECTOR_LINK* c,ULONG PixelKhz)
{
    const BC250_DP_TRAIN_RESULT* r=&c->Training;ULONG i,lower;
    for(i=0;i<r->Attempts && i<RTL_NUMBER_OF(r->Tried);++i) {
        const BC250_DP_TRAIN_ATTEMPT* a=&r->Tried[i];
        if(i+1u==r->Attempts && r->Status==BC250_DP_TRAIN_OK)break;
        GuardLog("connector-link: dp train try %lu rate %lu lanes %lu tps %lu phase %lu result %lu",
            i+1u,(ULONG)a->Rate,(ULONG)r->Lanes,(ULONG)a->EqPattern,(ULONG)a->Phase,(ULONG)a->AmdResult);
    }
    GuardLog("connector-link: dp trained %lu kHz first %lu rate %lu lanes %lu tps %lu attempts %lu status %lu",
        PixelKhz,(ULONG)r->FirstRate,(ULONG)r->Rate,(ULONG)r->Lanes,(ULONG)r->EqPattern,(ULONG)r->Attempts,
        (ULONG)r->Status);
    if(r->Status!=BC250_DP_TRAIN_CR_FAILED && r->Status!=BC250_DP_TRAIN_EQ_FAILED)return;
    lower=LowerRate(r->FirstRate);
    if(!lower || (c->RateLimit && c->RateLimit<=lower))return;
    c->RateLimit=lower;
    GuardLog("connector-link: dp rate %lu failed for %lu kHz; this sink trains at rate %lu or below until replugged",
        (ULONG)r->FirstRate,PixelKhz,lower);
}

// BD-139: above the DP reference clock (DPREFCLK, 600 MHz on unit A) the unit A VBIOS asks DP_DTO for a phase larger
// than its modulo, as Linux does on this part (dce112_program_pix_clk). No measurement on this part shows yet that
// the output then runs at the pixel rate, so the OTG frame rate is measured before the mode becomes visible: the
// eight-frame method of the inherited TMDS start (display_tmds.h). A rate more than 1% away, or no measurement in
// three tries, fails the commit and keeps this attachment at or under the reference (Plan check dto-ref).
static NTSTATUS MeasureDto(CONNECTOR_LINK* c,const LINK_MODE* m)
{
    const BC250_TARGET_TIMING* t=&m->Timing;
    ULONG ht=t->HActive+t->HBlank,vt=t->VActive+t->VBlank,hz=0,milli=0,tries=0;
    ULONGLONG want=(ULONGLONG)t->PixelClockKhz*1000u,difference;
    NTSTATUS status=STATUS_DEVICE_DATA_ERROR;
    // Each try waits up to 0.5 s. When the transaction ends after a failed try (its 2 s deadline, a new
    // generation), that try still counts: a new discovery clears the ceiling, and a pipe that showed no frame
    // must not be retried on every commit.
    while(tries<3u && !NT_SUCCESS(status) && LinkOwned(c)) {
        ++tries;status=DisplayMeasureRefresh(c->Device,ht,vt,t->PixelClockKhz,&hz,&milli);
    }
    if(!tries)return STATUS_RETRY;
    if(NT_SUCCESS(status)) {
        difference=hz>want?hz-want:want-hz;
        if(difference*100u>want)status=STATUS_DEVICE_DATA_ERROR;
    }
    GuardLog("connector-link: dto check %lu kHz ref %lu kHz measured %lu Hz %lu mHz tries %lu status %08lX",
        t->PixelClockKhz,(ULONG)m->Clocks.DpRefClockKhz,hz,milli,tries,(ULONG)status);
    if(!NT_SUCCESS(status)) {
        c->PixelLimitKhz=m->Clocks.DpRefClockKhz;
        GuardLog("connector-link: dp pixel clock above %lu kHz refused for this sink until replugged",c->PixelLimitKhz);
    }
    return status;
}

static ULONG WireDepth(const LINK_MODE* m) { return m->WireBpc==10u?10u:8u; }

// The steps of Apply. A step returns at its first failure and takes nothing back. Every caller runs DisableOwned with
// success directly before Apply. That clears what an earlier Apply left, also a failed one, so nothing is armed when
// Apply begins: no converter, no packet, no variable refresh rate.
// Depth is the depth that the calls of this mode change name. It is 0 for a link that never had 10 bpc or HDR10: such a
// link keeps the calls without a depth.

// The timing generator is off: the clocks, the pipe, the pixel clock, the timing, the output, the scaler and the route.
static NTSTATUS ApplyPipe(CONNECTOR_LINK* c,LINK_MODE* m,ULONG Depth)
{
    NTSTATUS status;BC250_OPTC_SYNC sync;BC250_DCN201_CLOCKS clocks;
    LINK_CALL(c,BC250_LINK_OTG_DISABLE,Bc250OptcDisable(&c->Io));
    LINK_CALL(c,BC250_LINK_CLOCK_READ,Bc250Dcn201ReadClocks(&c->Io,c->CrystalKhz,&clocks));
    if(clocks.DchubRefClockKhz!=m->Clocks.DchubRefClockKhz ||
       clocks.DentistVcoKhz!=m->Clocks.DentistVcoKhz)return STATUS_DEVICE_DATA_ERROR;
    m->Clocks=clocks;
    LINK_CALL(c,BC250_LINK_PIPE,Bc250Dcn201PipeApply(&c->Io,&m->Dml,&m->Clocks));
    // BD-197: hubp201_program_requestor wrote the plan's DET plane-1 base into HUBPRET_CONTROL; the format
    // registers of every later surface write keep it.
    DcnPipeConnectorPlan(c->Device,m->Dml.Rq.plane1_base_address);
    c->Phase=3;
    if(Depth) {
        LINK_ATOM(c,BC250_LINK_PIXEL_CLOCK,Bc250LinkAtomClockBpc(&c->Atom,m->Protocol,m->Timing.PixelClockKhz,Depth));
        LINK_CALL(c,BC250_LINK_OUTPUT,Bc250Dcn201PhyPllDeepColor(&c->Io,m->Protocol,Depth));
    } else {
        LINK_ATOM(c,BC250_LINK_PIXEL_CLOCK,Bc250LinkAtomClock(&c->Atom,m->Protocol,m->Timing.PixelClockKhz));
    }
    sync.VReady=m->Dml.VReady;sync.VStartup=m->Dml.VStartup;
    sync.VUpdateOffset=m->Dml.VUpdateOffset;sync.VUpdateWidth=m->Dml.VUpdateWidth;
    LINK_CALL(c,BC250_LINK_TIMING,Bc250OptcProgram(&c->Io,&m->Timing,&sync,m->Protocol==BC250_LINK_DP));
    if(Depth) {
        LINK_CALL(c,BC250_LINK_OUTPUT,Bc250Dcn201OutputProgramEx(&c->Io,&m->Dml,Depth,m->Protocol));
        LINK_CALL(c,BC250_LINK_OUTPUT,Bc250Dcn201ColorBypass(&c->Io,0u));
    } else {
        LINK_CALL(c,BC250_LINK_OUTPUT,Bc250Dcn201OutputProgram(&c->Io,&m->Dml));
    }
    DcnPlaneShapeModeset(c->Device,TRUE);    // BD-223: the mode shape replaces the shape of a plane
    LINK_CALL(c,BC250_LINK_SCALER,Bc250ScalerProgramStopped(&c->Io,&m->Scaler,&c->ScalerResult));
    LINK_CALL(c,BC250_LINK_ROUTE,Bc250Dcn201Route(&c->Io,m->Protocol,1));
    return STATUS_SUCCESS;
}

static NTSTATUS PconFailed(CONNECTOR_LINK* c)
{
    LinkStep(c,BC250_LINK_PCON,FALSE);SaveFailure(c,STATUS_IO_DEVICE_ERROR);
    return STATUS_IO_DEVICE_ERROR;
}

// The HDMI side of the converter: trained now when the source controls it, only checked when the converter trains by
// itself. A check writes no register of the converter, so it leaves nothing to take back, and it has no fallback.
static NTSTATUS ApplyPconFrl(CONNECTOR_LINK* c,const LINK_MODE* m,const BC250_DP_PCON_IO* Io)
{
    const enum BC250_DP_PCON_STATUS result=Bc250DpPconNegotiate(Io,&m->PconPlan,&c->PconResult);
    if(result==BC250_DP_PCON_OK || result==BC250_DP_PCON_TMDS_FALLBACK) {
        c->ActivePconFrlGbps=c->PconResult.TrainedFrlGbps;      // 0 after the fallback to TMDS
        if(c->PconResult.TouchedConfig) {c->UsedPconFrl=TRUE;c->PconGeneration=c->Generation;}
        return STATUS_SUCCESS;
    }
    // A negotiation that fails has already cleared the converter. After a cancellation the sink can be another one.
    if(result!=BC250_DP_PCON_CANCELLED)
        PconLowerCeilingLocked(c,m->PconPlan.MinFrlGbps,c->PconResult.TrainedFrlGbps);
    return PconFailed(c);
}

static NTSTATUS ApplyPconColor(CONNECTOR_LINK* c,const LINK_MODE* m,const BC250_DP_PCON_IO* Io)
{
    if(m->PconPlan.ColorConv==BC250_PCON_COLOR_CONV_NONE)return STATUS_SUCCESS;
    // Latch before writing 0x3052/0x3051 so a partial failure still disarms cleanly on rollback.
    c->UsedPconColorConv=TRUE;c->PconGeneration=c->Generation;
    return Bc250DpPconSetColorConv(Io,m->PconPlan.ColorConv)==BC250_DP_PCON_OK?STATUS_SUCCESS:PconFailed(c);
}

static NTSTATUS ApplyTraining(CONNECTOR_LINK* c,const LINK_MODE* m,const UCHAR* Caps,ULONG Depth)
{
    BC250_DP_TRAIN_IO io={c,LinkOwned,TrainRead,TrainWrite,TrainEnable,TrainPattern,TrainDrive,
        TrainDisable,AtomNow,LinkDelay};
    const enum BC250_DP_TRAIN_STATUS result=Depth ?
        Bc250DpTrainBpc(&io,Caps,m->Timing.PixelClockKhz,Depth,&c->Training) :
        Bc250DpTrain(&io,Caps,m->Timing.PixelClockKhz,&c->Training);
    if(result!=BC250_DP_TRAIN_OK) {
        // Training may already have saved a failed I/O before disabling
        // the PHY. A training timeout has no ATOM failure provenance.
        LinkStep(c,BC250_LINK_TRAIN,FALSE);SaveFailure(c,STATUS_IO_DEVICE_ERROR);
    }
    TrainingResult(c,m->Timing.PixelClockKhz);
    return result==BC250_DP_TRAIN_OK?STATUS_SUCCESS:STATUS_IO_DEVICE_ERROR;
}

// The AUX channel is open. A converter that the source controls trains its HDMI side before the DP link, and one that
// trains by itself does it after the DP link.
static NTSTATUS ApplySink(CONNECTOR_LINK* c,const LINK_MODE* m,const UCHAR* Caps,ULONG Depth)
{
    const BOOLEAN pcon=Bc250DcnCapsPcon(c->Device->DcnCaps)?TRUE:FALSE;
    const BOOLEAN frl=m->PconPlan.Mode==BC250_PCON_MODE_FRL;
    BC250_DP_PCON_IO io;NTSTATUS status=STATUS_SUCCESS;
    PconIoInit(c,&io);
    if(pcon && frl && m->PconPlan.SourceCtl)status=ApplyPconFrl(c,m,&io);
    if(NT_SUCCESS(status))status=ApplyTraining(c,m,Caps,Depth);
    if(NT_SUCCESS(status) && pcon && frl && !m->PconPlan.SourceCtl)status=ApplyPconFrl(c,m,&io);
    if(NT_SUCCESS(status) && pcon)status=ApplyPconColor(c,m,&io);
    return status;
}

static NTSTATUS ApplyDp(CONNECTOR_LINK* c,LINK_MODE* m,const UCHAR* Caps,ULONG Depth)
{
    NTSTATUS status,close;
    c->TrainBpc=WireDepth(m);
    if(Depth) {
        LINK_CALL(c,BC250_LINK_STREAM,Bc250DpStreamProgramEx(&c->Io,&m->Timing,Depth,
            m->Hdr10?1:0,m->Hdr10?1:0));
    } else {
        LINK_CALL(c,BC250_LINK_STREAM,Bc250DpStreamProgram(&c->Io,&m->Timing));
    }
    LinkStep(c,BC250_LINK_AUX_OPEN,FALSE);
    status=Bc250AuxOpenForDetection(&c->Aux,&c->Io);
    if(NT_SUCCESS(status))status=ApplySink(c,m,Caps,Depth);
    else SaveFailure(c,status);
    if(NT_SUCCESS(status))RtlZeroMemory(&c->Failure,sizeof(c->Failure));
    else LogFailure(&c->TrainingCleanup,"training-cleanup");
    LinkStep(c,BC250_LINK_AUX_CLOSE,FALSE);
    close=CloseAux(c);if(NT_SUCCESS(status))status=close;
    if(!NT_SUCCESS(status)) {SaveFailure(c,status);return status;}
    m->Rate=c->Training.Rate;m->Lanes=c->Training.Lanes;
    return STATUS_SUCCESS;
}

// The HDMI packets of a stream: with HDR10 the frame that names the transfer function and the metadata of the display.
static NTSTATUS ApplyHdmiStream(CONNECTOR_LINK* c,const LINK_MODE* m,ULONG Depth)
{
    NTSTATUS status;BC250_HDR_PACKET drm;
    const ULONG width=m->Timing.HActive,height=m->Timing.VActive;
    const ULONG total=width+m->Timing.HBlank,lines=height+m->Timing.VBlank;
    if(!Depth) {
        LINK_CALL(c,BC250_LINK_STREAM,Bc250HdmiStreamProgram(&c->Hdmi,&c->Atom.Io,m->Timing.PixelClockKhz,
            width,height,total,lines)?STATUS_IO_DEVICE_ERROR:STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
    if(m->Hdr10 && !Bc250HdrBuildHdmiDrmInfoFrame(BC250_HDR_EOTF_PQ,c->HdrMetaValid?&c->HdrMeta:NULL,&drm))
        return STATUS_INVALID_PARAMETER;
    LINK_CALL(c,BC250_LINK_STREAM,Bc250HdmiStreamProgramEx(&c->Hdmi,&c->Atom.Io,m->Timing.PixelClockKhz,
        width,height,total,lines,Depth,m->Hdr10?1:0,m->Hdr10?&drm:NULL)?STATUS_IO_DEVICE_ERROR:STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static NTSTATUS ApplyTmds(CONNECTOR_LINK* c,const LINK_MODE* m,ULONG Depth)
{
    NTSTATUS status;
    ULONG symbolKhz=m->Timing.PixelClockKhz;
    if(Depth) {
        if(m->Protocol==BC250_LINK_HDMI) {
            const ULONG deep=Bc250LinkAtomHdmiSymbolClock(m->Timing.PixelClockKhz,Depth);
            if(deep)symbolKhz=deep;
        }
        LINK_ATOM(c,BC250_LINK_STREAM,Bc250LinkAtomStreamBpc(&c->Atom,m->Protocol,
            m->Timing.PixelClockKhz,4,0,Depth));
    } else {
        LINK_ATOM(c,BC250_LINK_STREAM,Bc250LinkAtomStream(&c->Atom,m->Protocol,m->Timing.PixelClockKhz,4,0));
    }
    if(m->Protocol==BC250_LINK_HDMI) {
        status=ApplyHdmiStream(c,m,Depth);if(!NT_SUCCESS(status))return status;
    }
    c->TxKhz=symbolKhz;
    c->NeedsDisable=TRUE;
    LINK_ATOM(c,BC250_LINK_TX_ENABLE,Bc250LinkAtomTransmitter(&c->Atom,BC250_LINK_TX_ON,m->Protocol,symbolKhz,4,0,0));
    // Firmware may select DVI during transmitter enable: DC reapplies setup.
    LINK_CALL(c,BC250_LINK_ROUTE,Bc250Dcn201Route(&c->Io,m->Protocol,1));
    return STATUS_SUCCESS;
}

// The timing runs: the surface of the driver on the plane, then the stream and the picture.
static NTSTATUS ApplyPicture(CONNECTOR_LINK* c,const LINK_MODE* m,const BC250_LINK_SURFACE* Restore,
    BOOLEAN BlankUntilPlane,ULONG Depth)
{
    NTSTATUS status;
    BC250_DEVICE* d=c->Device;
    BOOLEAN blank;
    const LONG runtime=Restore && m->Inherited?0:1;
    d->RuntimePost=d->Post;d->RuntimePost.Width=m->Timing.HActive;d->RuntimePost.Height=m->Timing.VActive;
    d->RuntimePost.Pitch=m->Pitch;d->RuntimePost.ColorFormat=D3DDDIFMT_A8R8G8B8;
    d->RuntimePost.PhysicAddress=d->RuntimeFramebufferPhysical;
    d->RuntimePost.TargetId=Bc250PostTargetNormalizeRuntimeUid(
        Bc250DisplayStartInventory(d->DisplayBackend, d->DcnCaps).Children,
        d->DisplayLifecycle.PostTarget.TargetId);
    if (runtime != 0) {
        BC250_POST_TARGET rec;
        RtlZeroMemory(&rec, sizeof(rec));
        rec.Flags = BC250_POST_TARGET_FLAG_RUNTIME |
            (d->RuntimeFramebuffer != NULL ? BC250_POST_TARGET_FLAG_CPU_VERIFIED : 0ul);
        rec.TargetId = d->RuntimePost.TargetId;
        rec.Width = d->RuntimePost.Width;
        rec.Height = d->RuntimePost.Height;
        rec.Pitch = d->RuntimePost.Pitch;
        rec.ColorFormat = (ULONG)d->RuntimePost.ColorFormat;
        rec.PhysicalAddress = (ULONGLONG)d->RuntimePost.PhysicAddress.QuadPart;
        rec.CpuLength = (ULONGLONG)d->RuntimeFramebufferLength;
        (void)Bc250PostTargetRecord(&d->DisplayLifecycle.PostTarget, &rec);
    } else {
        Bc250PostTargetInvalidateRuntime(&d->DisplayLifecycle.PostTarget, 0);
        if (d->Post.Width != 0 && d->Post.Height != 0 && d->Post.Pitch != 0 &&
            d->Post.PhysicAddress.QuadPart != 0) {
            BC250_POST_TARGET fw;
            RtlZeroMemory(&fw, sizeof(fw));
            fw.Flags = (d->Framebuffer != NULL ? BC250_POST_TARGET_FLAG_CPU_VERIFIED : 0ul);
            fw.TargetId = Bc250PostTargetResolveFirmwareUid(
                Bc250DisplayStartInventory(d->DisplayBackend, d->DcnCaps).Children,
                0ul, 0);
            fw.Width = d->Post.Width;
            fw.Height = d->Post.Height;
            fw.Pitch = d->Post.Pitch;
            fw.ColorFormat = (ULONG)d->Post.ColorFormat;
            fw.PhysicalAddress = (ULONGLONG)d->Post.PhysicAddress.QuadPart;
            fw.CpuLength = (ULONGLONG)d->FramebufferLength;
            (void)Bc250PostTargetRecord(&d->DisplayLifecycle.PostTarget, &fw);
        }
    }
    // The reserved buffer was cleared at allocation. Do not erase old pixels
    // during a transaction that may have to return to this same surface.
    InterlockedExchange(&d->RuntimePostValid,runtime);
    InterlockedExchange(&d->RuntimeDisplayChanged,runtime);
    LINK_CALL(c,BC250_LINK_SURFACE_APPLY,
        Restore?DcnLinkSurfaceRestore(d,Restore,&c->WriterClaim):DcnRuntimeSurface(d,!BlankUntilPlane,&c->WriterClaim));
    if(m->Protocol==BC250_LINK_DP) {
        LINK_CALL(c,BC250_LINK_UNBLANK,Bc250DpStreamUnblank(&c->Io,m->Timing.PixelClockKhz,m->Rate));
    }
    if(m->Protocol==BC250_LINK_DP && Depth) {
        if(m->Hdr10)c->UsedDpHdrPackets=TRUE;
        LINK_CALL(c,BC250_LINK_UNBLANK,DpInfoUpdateLocked(c,m->Hdr10?1:0,Depth,m->Hdr10?1:0,
            (m->Hdr10 && c->HdrMetaValid)?&c->HdrMeta:NULL));
    }
    blank=Restore && !Restore->Visible && !BlankUntilPlane &&
        !InterlockedCompareExchange(&d->StartVisibilityPending,0,0);
    LINK_CALL(c,BC250_LINK_UNBLANK,Depth ?
        Bc250Dcn201OutputBlankEx(&c->Io,m->Timing.HActive,m->Timing.VActive,blank,Depth) :
        Bc250Dcn201OutputBlank(&c->Io,m->Timing.HActive,m->Timing.VActive,blank));
    if(m->Protocol==BC250_LINK_HDMI) {
        LINK_CALL(c,BC250_LINK_HDMI_MUTE,Bc250HdmiStreamMute(&c->Hdmi,0)?STATUS_IO_DEVICE_ERROR:STATUS_SUCCESS);
    }
    return STATUS_SUCCESS;
}

// Arms the variable refresh rate at its nominal total. A failure leaves the mode with its fixed rate and does not fail
// Apply.
static void ApplyVrr(CONNECTOR_LINK* c,const LINK_MODE* m)
{
    BC250_DEVICE* d=c->Device;
    const BC250_VRR_RANGE* range=&m->VrrRange;
    const BOOLEAN dp=m->Protocol==BC250_LINK_DP;
    ClearDeviceVrrState(d);
    if(!m->VrrEligible || !Bc250DcnCapsVrr(d->DcnCaps))return;
    if((dp && !NT_SUCCESS(DpMsaIgnore(c,1))) ||
       Bc250OptcSetDrr(&c->Io,range->VTotalNominal,range->VTotalNominal,range->VTotalNominal)!=0) {
        if(c->UsedDpMsaIgnore)(void)DpMsaIgnore(c,0);
        return;
    }
    c->UsedVrr=TRUE;
    if(dp) {
        (void)DpVrrPacketUpdateLocked(c,1,range,BC250_VRR_STATE_INACTIVE,0u);
    } else if(m->Protocol==BC250_LINK_HDMI) {
        const NTSTATUS status=HdmiVrrPacketUpdateLocked(c,1,range,&m->Timing,BC250_VRR_STATE_INACTIVE,0u);
        if(!NT_SUCCESS(status)) {
            GuardLog("connector-link: HDMI VRR packet init failed %08lX; disarming DRR",(ULONG)status);
            (void)Bc250OptcDisableDrr(&c->Io,range->VTotalNominal);
            c->UsedVrr=FALSE;
            return;
        }
    }
    d->CommittedVrrTiming=m->Timing;
    d->CommittedVrrRange=*range;
    InterlockedExchange(&d->CommittedVrrMinVTotal,(LONG)range->VTotalMin);
    InterlockedExchange(&d->CommittedVrrMaxVTotal,(LONG)range->VTotalMax);
    InterlockedExchange(&d->LastProgrammedVTotalMin,(LONG)range->VTotalNominal);
    InterlockedExchange(&d->LastProgrammedVTotalMax,(LONG)range->VTotalNominal);
    InterlockedExchange(&d->CommittedVrrActive,1);
    ConnectorPrimeVrrStateCache(d,BC250_VRR_STATE_INACTIVE,0u);
}

// The mode is on the screen and the sink is still the same one: from here it is the current mode.
static void ApplyCommitted(CONNECTOR_LINK* c,const LINK_MODE* m,const UCHAR* Caps,BOOLEAN Restored,
    BOOLEAN BlankUntilPlane)
{
    BC250_DEVICE* d=c->Device;
    c->Phase=6;c->Active=TRUE;c->Current=*m;
    if(!m->Hdr10)c->HdrMetaValid=FALSE;
    ConnectorResetHdrMetaCache(d);
    InterlockedExchange(&d->CommittedWireBpc,(LONG)WireDepth(m));
    InterlockedExchange(&d->CommittedHdr10,m->Hdr10?1:0);
    RtlCopyMemory(c->Caps,Caps,sizeof(c->Caps));SignalFor(&m->Timing,&c->Signal);
    InterlockedExchange(&d->Modeset.SourceWidth,(LONG)m->Timing.HActive);
    InterlockedExchange(&d->Modeset.SourceHeight,(LONG)m->Timing.VActive);
    d->Modeset.Scaling=BC250_SCALING_IDENTITY;
    InterlockedExchange(&d->CommitBlankPending,BlankUntilPlane?1:0);
    d->SourceVisible=InterlockedCompareExchange(&d->StartVisibilityPending,0,0)?FALSE:
        ((Restored || BlankUntilPlane)?c->RecoveryVisible:TRUE);
    d->ModeActive=Restored?c->RecoveryModeActive:TRUE;
    CursorPipe(c,m,FALSE);      // Bc250Dcn201PipeApply wrote the plan's cursor TTU with the rest of the requestor
    GuardLog("connector-link: enabled generation %lu protocol %lu %lux%lu pitch %lu pixel %lu kHz lanes %lu rate %lu",
        c->Generation,m->Protocol,m->Timing.HActive,m->Timing.VActive,m->Pitch,m->Timing.PixelClockKhz,
        m->Lanes,m->Rate);
}

static NTSTATUS Apply(CONNECTOR_LINK* c,LINK_MODE* m,const UCHAR* Caps,const BC250_LINK_SURFACE* Restore,
    BOOLEAN BlankUntilPlane)
{
    NTSTATUS status;ULONG depth;
    if(c->Aux.Open)return STATUS_INVALID_DEVICE_STATE;
    if(m->DscPlan.Mode!=BC250_DSC_PLAN_NONE) {
        LinkStep(c,BC250_LINK_DSC,FALSE);SaveFailure(c,STATUS_NOT_SUPPORTED);
        return STATUS_NOT_SUPPORTED;
    }
    if(WireDepth(m)==10u || m->Hdr10)c->UsedHdr10=TRUE;
    depth=c->UsedHdr10?WireDepth(m):0u;
    c->Phase=2;
    DcnCursorPipeGone(c->Device);       // the pointer comes back at the end, on the new pipe
    status=ApplyPipe(c,m,depth);if(!NT_SUCCESS(status))return status;
    c->Protocol=m->Protocol;c->PixelKhz=m->Timing.PixelClockKhz;c->Lanes=m->Lanes;c->Rate=m->Rate;
    c->Phase=4;
    status=m->Protocol==BC250_LINK_DP?ApplyDp(c,m,Caps,depth):ApplyTmds(c,m,depth);if(!NT_SUCCESS(status))return status;
    c->Phase=5;
    LINK_CALL(c,BC250_LINK_OTG_ENABLE,Bc250OptcEnable(&c->Io));
    if(m->Protocol==BC250_LINK_DP && m->Timing.PixelClockKhz>m->Clocks.DpRefClockKhz) {
        LINK_CALL(c,BC250_LINK_OTG_ENABLE,MeasureDto(c,m));
    }
    status=ApplyPicture(c,m,Restore,BlankUntilPlane,depth);if(!NT_SUCCESS(status))return status;
    ApplyVrr(c,m);
    LINK_CALL(c,BC250_LINK_GENERATION,LinkOwned(c)?STATUS_SUCCESS:STATUS_RETRY);
    ApplyCommitted(c,m,Caps,Restore!=NULL,BlankUntilPlane);
    return STATUS_SUCCESS;
}

// One commit goes through CommitAdmit, which only reads, and then through CommitBlank or CommitChange inside the primary
// transaction. The outcome in the result is the state of the commit: it stays BC250_PATH_REFUSED until a step has an
// answer, and each later step sets the outcome that is true from there on.
static void PathAnswer(BC250_PATH_RESULT* Out,BC250_PATH_OUTCOME Outcome,BC250_PATH_PICTURE Picture,ULONG Pipes)
{
    Out->Outcome=Outcome;Out->Picture=Picture;Out->PrimaryPipes=Pipes;
}

// The external bridge has the output. It takes the timing, or it goes dark for a detach.
static NTSTATUS CommitBridge(BC250_DEVICE* Device,const LINK_REQUEST* r,BC250_PATH_RESULT* Out)
{
    const BC250_DISPLAY_BRIDGE_OPS* ops=Device->DisplayBridgeOps;
    BC250_WRITER_CLAIM claim;NTSTATUS status,finish;
    if(!WddmPrimaryExclusiveBeginClaim(Device,BC250_SCANOUT_SOURCE_UNBOUND,BC250_WRITER_LINK_COMMIT,&claim,NULL))return STATUS_DEVICE_BUSY;
    if(r->Timing) {
        D3DKMDT_VIDEO_SIGNAL_INFO signal;
        SignalFor(r->Timing,&signal);
        status=ops->CommitMode?ops->CommitMode(Device,Device->DisplayBridgeContext,&signal):STATUS_NOT_SUPPORTED;
        if(NT_SUCCESS(status)) {
            InterlockedExchange(&Device->Modeset.SourceWidth,(LONG)r->SourceWidth);
            InterlockedExchange(&Device->Modeset.SourceHeight,(LONG)r->SourceHeight);
            Device->Modeset.Scaling=(ULONG)r->Scaling;
            Device->ModeActive=TRUE;
            PathAnswer(Out,BC250_PATH_TIMING,BC250_PATH_PICTURE_DRIVER,1);
        }
    } else {
        status=ops->BlankOutput?ops->BlankOutput(Device,Device->DisplayBridgeContext,TRUE):STATUS_SUCCESS;
        Device->SourceVisible=FALSE;Device->ModeActive=FALSE;
        if(NT_SUCCESS(status))PathAnswer(Out,BC250_PATH_OFF,BC250_PATH_PICTURE_OFF,0);
        else PathAnswer(Out,BC250_PATH_DARK,BC250_PATH_PICTURE_UNKNOWN,0);
    }
    finish=WddmPrimaryExclusiveEndClaim(Device,&claim,TRUE);
    if(NT_SUCCESS(finish))return status;
    if(NT_SUCCESS(status))Out->Outcome=BC250_PATH_INCOMPLETE;
    else PathAnswer(Out,BC250_PATH_REFUSED,BC250_PATH_PICTURE_UNKNOWN,0);
    return finish;
}

// The current mode has the depth and the colour of the request, and a converter would convert the colour as it does now.
static BOOLEAN SameWire(const CONNECTOR_LINK* c,const LINK_REQUEST* r,ULONG WireBpc,BOOLEAN Hdr10)
{
    const BC250_SINK* sink=&r->Snapshot->Sink;
    BC250_PCON_PLAN plan;
    if(WireDepth(&c->Current)!=WireBpc || c->Current.Hdr10!=Hdr10)return FALSE;
    if(!c->UsedPconColorConv)return TRUE;
    return Bc250DcnCapsPcon(c->Device->DcnCaps) && Bc250PconCapable(sink) &&
        Bc250PconPlanMode(sink,r->Timing,WireBpc,Hdr10?1:0,c->PconFrlLimitGbps,c->PconFrlBlocked?1:0,&plan) &&
        plan.ColorConv==c->Current.PconPlan.ColorConv;
}

// The timing of the current mode. The mode of the firmware also answers to the timing that a commit adopted for it.
static BOOLEAN TimingOnWire(const CONNECTOR_LINK* c,const BC250_TARGET_TIMING* t)
{
    return Bc250TargetTimingEqual(t,&c->Current.Timing) ||
        (c->Current.Inherited && c->AdoptedTiming.HActive!=0 && Bc250TargetTimingEqual(t,&c->AdoptedTiming));
}

// A start can inherit an HDMI stream that its DVI takeover could not use for sound.
// Check the same refresh capability and timing as PlanWire.
static BOOLEAN InheritedPictureLacks(CONNECTOR_LINK* c,const LINK_REQUEST* r)
{
    const BC250_SINK* sink=&r->Snapshot->Sink;
    BC250_VRR_RANGE range;
    if(c->Current.Inherited!=LINK_INHERITED_MODE)return FALSE;
    if(Bc250DcnCapsVrr(c->Device->DcnCaps) &&
       Bc250VrrComputeRange(sink,r->Timing,BC250_VRR_OPTC2_MAX_VTOTAL,&range))return TRUE;
    return (BOOLEAN)(sink->Kind==BC250_SINK_HDMI && DpAudioAwaitsModeSet(c->Device,&sink->Info));
}

static BOOLEAN PreserveTiming(const CONNECTOR_LINK* c,const LINK_REQUEST* r)
{
    return (BOOLEAN)((r->PathFlags & BC250_PATH_PRESERVE_INHERITED) && c->Current.Inherited &&
        TimingMatchesInherited(r->Timing,&c->Current.Timing));
}

// Answer from the current picture. Only a request for blanking can need the writer here.
static void KeepPicture(CONNECTOR_LINK* c,const LINK_REQUEST* r,BC250_PATH_RESULT* Out,LINK_ACTION* Action)
{
    *Action=LINK_ACTION_NONE;
    if(PreserveTiming(c,r)) {
        c->AdoptedTiming=*r->Timing;
        PathAnswer(Out,BC250_PATH_INHERITED,BC250_PATH_PICTURE_KEPT,1);
    } else if((r->PathFlags & BC250_PATH_BLANK_UNTIL_PLANE) && c->Device->VidPnFlipEnabled) {
        *Action=LINK_ACTION_BLANK;
    } else PathAnswer(Out,BC250_PATH_UNCHANGED,BC250_PATH_PICTURE_KEPT,1);
}

static NTSTATUS AdmitTiming(CONNECTOR_LINK* c,const LINK_REQUEST* r,BC250_PATH_RESULT* Out,LINK_ACTION* Action)
{
    const BC250_SINK* sink=&r->Snapshot->Sink;
    const BC250_TARGET_TIMING* t=r->Timing;
    const ULONG wireBpc=(r->PathFlags & BC250_PATH_WIRE_10BPC)?10u:8u;
    const BOOLEAN hdr10=(r->PathFlags & BC250_PATH_WIRE_HDR10)?TRUE:FALSE;
    LINK_PLAN_REFUSAL refusal;NTSTATUS status;ULONG i;
    if(r->SourceWidth!=t->HActive || r->SourceHeight!=t->VActive || r->Scaling!=D3DKMDT_VPPS_IDENTITY ||
       (hdr10 && wireBpc!=10u))return STATUS_GRAPHICS_INVALID_VIDPN;
    for(i=0;i<sink->TargetCount;++i)if(Bc250TargetTimingEqual(t,&sink->Targets[i]))break;
    if(i==sink->TargetCount)return STATUS_GRAPHICS_INVALID_VIDPN;
    if(c->Active && c->Current.Valid && SameWire(c,r,wireBpc,hdr10) &&
       (PreserveTiming(c,r) || TimingOnWire(c,t))) {
        if(!InheritedPictureLacks(c,r)) {
            KeepPicture(c,r,Out,Action);
            return STATUS_SUCCESS;
        }
        *Action=LINK_ACTION_OFFER;
    }
    LinkStep(c,BC250_LINK_PLAN,FALSE);
    status=PlanWire(c,sink,t,BC250_SOURCE_PLAN_32,wireBpc,hdr10,&c->Next,&refusal);
    if(!NT_SUCCESS(status))LogPlanRefusal(LINK_SITE_COMMIT,t,status,&refusal);
    else if(*Action!=LINK_ACTION_OFFER)*Action=LINK_ACTION_CHANGE;
    return status;
}

// A link that has no mode and owes no disable can still have the output of somebody else on its transmitter.
static NTSTATUS AdmitDetach(CONNECTOR_LINK* c,BC250_PATH_RESULT* Out,LINK_ACTION* Action)
{
    BOOLEAN on=TRUE;
    if(!c->Active && !c->NeedsDisable) {
        const NTSTATUS status=HardwareOutputActive(c,&on);
        if(!NT_SUCCESS(status))return status;
    }
    if(on) {*Action=LINK_ACTION_CHANGE;return STATUS_SUCCESS;}
    c->Current.Valid=FALSE;c->Previous.Valid=FALSE;
    SourceOff(c->Device);
    PathAnswer(Out,BC250_PATH_UNCHANGED,BC250_PATH_PICTURE_OFF,0);
    return STATUS_SUCCESS;
}

static NTSTATUS CommitGuard(CONNECTOR_LINK* c,const LINK_REQUEST* r,BC250_PATH_RESULT* Out)
{
    LinkStep(c,BC250_LINK_GENERATION,FALSE);
    if(!LinkOwned(c)) {
        Out->SinkChanged=!ConnectorGenerationCurrent(c->Device,r->Snapshot->Generation);
        return STATUS_RETRY;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS CommitAdmit(CONNECTOR_LINK* c,const LINK_REQUEST* r,BC250_PATH_RESULT* Out,LINK_ACTION* Action)
{
    NTSTATUS status=CommitGuard(c,r,Out);
    if(!NT_SUCCESS(status))return status;
    status=r->Timing?AdmitTiming(c,r,Out,Action):AdmitDetach(c,Out,Action);
    // An active old link must have a complete recovery plan before mutating it.
    if(NT_SUCCESS(status) && *Action==LINK_ACTION_CHANGE && c->Active && !c->Current.Valid)return STATUS_NOT_SUPPORTED;
    return status;
}

static NTSTATUS CommitBlank(CONNECTOR_LINK* c,BC250_PATH_RESULT* Out)
{
    NTSTATUS status;
    LinkStep(c,BC250_LINK_VISIBILITY,FALSE);
    status=DcnSetVisibility(c->Device,FALSE);
    if(!NT_SUCCESS(status)) {Out->Picture=BC250_PATH_PICTURE_UNKNOWN;return status;}
    InterlockedExchange(&c->Device->CommitBlankPending,1);
    PathAnswer(Out,BC250_PATH_PLANE_PLAN,BC250_PATH_PICTURE_DRIVER,1);
    return STATUS_SUCCESS;
}

// The surface that the recovery shows with the previous mode.
static NTSTATUS CapturePrevious(CONNECTOR_LINK* c,BC250_LINK_SURFACE* Surface)
{
    BC250_DEVICE* d=c->Device;
    const LINK_MODE* m=&c->Previous;
    BC250_LINK_SURFACE bridge={0};
    NTSTATUS status;
    // Begin already retired the application's surface onto the reserved
    // bridge. Rollback needs its mode and visibility, never an application
    // address that an immediate deposit can release while this writer runs.
    LinkStep(c,BC250_LINK_SURFACE_CAPTURE,FALSE);
    status=DcnLinkSurfaceCapture(d,m->Timing.HActive,m->Timing.VActive,&bridge);
    if(!NT_SUCCESS(status))return status;
    Surface->Physical=(ULONGLONG)d->RuntimeFramebufferPhysical.QuadPart;
    Surface->Pitch=m->Pitch;
    Surface->Width=m->Timing.HActive;
    Surface->Height=m->Timing.VActive;
    Surface->Format=BC250_PLANE_FORMAT_ARGB8888;
    // Hardware visibility and the OS logical SourceVisible can differ at
    // an inherited cold start. Restore each to its own saved value.
    Surface->Visible=bridge.Visible;
    return STATUS_SUCCESS;
}

// The first write to the link. From here a failure needs the recovery.
static NTSTATUS CommitSwitch(CONNECTOR_LINK* c,const LINK_REQUEST* r)
{
    BC250_DEVICE* d=c->Device;
    NTSTATUS status;
    // HDMI's inherited journal shares this exact primary transaction. Calling
    // its externally owning wrapper here would wait on our own odd sequence.
    LinkStep(c,BC250_LINK_HDMI_HANDOFF,FALSE);
    if(!HdmiLinkStopOwned(d))return STATUS_DEVICE_DATA_ERROR;
    InterlockedExchange(&d->RuntimeDisplayChanged,1);InterlockedExchange(&d->RuntimePostValid,0);
    Bc250PostTargetInvalidateRuntime(&d->DisplayLifecycle.PostTarget, 1);
    status=DisableOwned(c);
    if(!NT_SUCCESS(status))return status;
    if(r->Timing) {
        UCHAR caps[16];
        // BD-139: Plan admitted this timing under the same ceiling, so a training never tries a rate it refused.
        LinkCaps(c,r->Snapshot->Sink.Dpcd,caps);
        return Apply(c,&c->Next,caps,NULL,(r->PathFlags & BC250_PATH_BLANK_UNTIL_PLANE)!=0 && d->VidPnFlipEnabled);
    }
    // An OS detach is a fallible transaction too. Do not discard its old
    // plan until hardware disable succeeds. Physical HPD detach uses the
    // separate ConnectorLinkDisable path and cannot restore an absent sink.
    // The same sink is still there: the post-display release may need this mode (BD-090).
    if(c->Previous.Valid) {c->Detached=c->Previous;c->DetachedGeneration=r->Snapshot->Generation;}
    c->Current.Valid=FALSE;c->Previous.Valid=FALSE;
    WireReset(d);SourceOff(d);AudioSinkForget(d);
    return STATUS_SUCCESS;
}

// Save the requested mode before the first step of recovery replaces its diagnostics.
static void SaveFailedChange(CONNECTOR_LINK* c,NTSTATUS Status,LINK_ROLLBACK* Back)
{
    SaveFailure(c,Status);
    LogFailure(&c->Failure,"original");
    Back->Original=c->Failure;
    PreviousTargetRecord(c,&Back->Target);
}

// The change failed with Status. The previous mode comes back with its Surface, or the link is dark.
static void CommitRecover(CONNECTOR_LINK* c,ULONG Generation,NTSTATUS Status,const BC250_LINK_SURFACE* Surface,
    BOOLEAN BlankUntilPlane,BC250_PATH_RESULT* Out,LINK_ROLLBACK* Back)
{
    BC250_DEVICE* d=c->Device;
    NTSTATUS status;
    SaveFailedChange(c,Status,Back);
    RtlZeroMemory(&c->Failure,sizeof(c->Failure));
    Begin(c,Generation,TRUE);
    // A partial inherited-journal restore still belongs to the old mode.
    // Discharge it before replaying the previous mode, or stop could later
    // restore stale packet/route state over a successfully recovered link.
    LinkStep(c,BC250_LINK_HDMI_HANDOFF,FALSE);
    status=HdmiLinkStopOwned(d)?STATUS_SUCCESS:STATUS_DEVICE_DATA_ERROR;
    if(!NT_SUCCESS(status))SaveFailure(c,status);
    else status=DisableOwned(c);
    if(NT_SUCCESS(status)) {
        Back->Replay=c->Previous.Valid && ConnectorGenerationCurrent(d,Generation);
        if(Back->Replay) {
            // The original failure retains the failed requested mode. Label
            // callbacks below with the actual prior plan passed to Apply.
            c->Target=Back->Target;
            Begin(c,Generation,FALSE);status=Apply(c,&c->Previous,c->Caps,Surface,BlankUntilPlane);
        } else {
            GuardLog("link: recovery unavailable attempt %lu previous %u generation-current %u",
                c->Attempts,c->Previous.Valid,ConnectorGenerationCurrent(d,Generation));
            status=STATUS_NOT_SUPPORTED;
        }
    }
    LogFailure(&c->Failure,"recovery");
    if(NT_SUCCESS(status)) {
        PathAnswer(Out,BC250_PATH_RECOVERED,BC250_PATH_PICTURE_SYNC_LOST,1);
    } else {
        Begin(c,Generation,TRUE);(void)Bc250Dcn201PlaneBlank(&c->Io,1);
        InterlockedExchange(&d->RuntimePostValid,0);
        Bc250PostTargetInvalidateRuntime(&d->DisplayLifecycle.PostTarget, 1);
        WireReset(d);SourceOff(d);c->Active=FALSE;
        PathAnswer(Out,BC250_PATH_DARK,BC250_PATH_PICTURE_OFF,0);
    }
    Back->Status=status;
    GuardLog("link: attempt %lu original %08lX recovery %08lX active %u",
        c->Attempts,(ULONG)Status,(ULONG)status,c->Active);
}

static NTSTATUS CommitChange(CONNECTOR_LINK* c,const LINK_REQUEST* r,BC250_PATH_RESULT* Out,LINK_ROLLBACK* Back)
{
    BC250_DEVICE* d=c->Device;
    BC250_LINK_SURFACE previous={0};
    BOOLEAN blankPending;NTSTATUS status;
    // I3 for the OS detach and a failed recovery, which leave RuntimeDisplayChanged set without an Apply.
    DcnLinkSurfaceAdopt(d);
    c->Previous=c->Current;c->Previous.Valid=c->Active && c->Current.Valid;
    c->RecoveryVisible=d->SourceVisible;c->RecoveryModeActive=d->ModeActive;
    blankPending=InterlockedCompareExchange(&d->CommitBlankPending,0,0)!=0;
    if(c->Previous.Valid) {
        status=CapturePrevious(c,&previous);if(!NT_SUCCESS(status))return status;
    }
    LinkStep(c,BC250_LINK_AUDIO,FALSE);
    status=ClockSessionEnter(c);if(!NT_SUCCESS(status))return status;
    DpAudioStop(d);
    if(!DpAudioQuiesced(d)) {
        Back->AudioStopFailed=TRUE;
        return STATUS_DEVICE_NOT_READY;
    }
    status=CommitSwitch(c,r);
    if(!NT_SUCCESS(status))CommitRecover(c,r->Snapshot->Generation,status,&previous,blankPending && !previous.Visible,Out,Back);
    else if(r->Timing)PathAnswer(Out,BC250_PATH_TIMING,BC250_PATH_PICTURE_SYNC_LOST,1);
    else PathAnswer(Out,BC250_PATH_OFF,BC250_PATH_PICTURE_OFF,0);
    return status;
}

static NTSTATUS CommitWrite(CONNECTOR_LINK* c,const LINK_REQUEST* r,LINK_ACTION Action,
    BC250_PATH_RESULT* Out,LINK_ROLLBACK* Back,NTSTATUS* Finish)
{
    BC250_DEVICE* d=c->Device;
    NTSTATUS status;
    BOOLEAN untouched;
    if(!WddmPrimaryExclusiveBeginClaim(d,BC250_SCANOUT_SOURCE_UNBOUND,BC250_WRITER_LINK_COMMIT,&c->WriterClaim,&untouched)) {
        // Only a refused optional change may use the kept-picture pass.
        // A requested blank must still acquire the writer and complete.
        if(!untouched)Out->Picture=BC250_PATH_PICTURE_UNKNOWN;
        return STATUS_DEVICE_BUSY;
    }
    status=Action==LINK_ACTION_BLANK?CommitBlank(c,Out):CommitChange(c,r,Out,Back);
    if(!NT_SUCCESS(status) && Out->Outcome==BC250_PATH_REFUSED)SaveFailure(c,status);
    ClockSessionLeave(c);
    // Only End can select the latest application surface under the interrupt lock.
    *Finish=WddmPrimaryExclusiveEndClaim(d,&c->WriterClaim,
        Out->Outcome!=BC250_PATH_REFUSED && Out->Outcome!=BC250_PATH_RECOVERED);
    RtlZeroMemory(&c->WriterClaim,sizeof(c->WriterClaim));
    if(NT_SUCCESS(*Finish))return status;
    if(NT_SUCCESS(status))Out->Outcome=BC250_PATH_INCOMPLETE;
    else if(Out->Outcome==BC250_PATH_REFUSED)Out->Picture=BC250_PATH_PICTURE_UNKNOWN;
    return *Finish;
}

static BOOLEAN CanKeepPicture(CONNECTOR_LINK* c,const LINK_REQUEST* r,const BC250_PATH_RESULT* Out)
{
    // An expired deadline can end the offer. The monitor and register access must still be there.
    return (BOOLEAN)(((Out->Outcome==BC250_PATH_REFUSED && Out->Picture==BC250_PATH_PICTURE_KEPT) ||
        (Out->Outcome==BC250_PATH_RECOVERED && Out->Picture==BC250_PATH_PICTURE_SYNC_LOST)) &&
        c->Active && c->Current.Valid && c->Device->Mmio && c->Device->DcnWriteEnabled &&
        ConnectorGenerationCurrent(c->Device,r->Snapshot->Generation));
}

// ConnectorOperation is still held. Never plan or program another mode here.
static NTSTATUS CommitKept(CONNECTOR_LINK* c,const LINK_REQUEST* r,BC250_PATH_RESULT* Out,
    LINK_ROLLBACK* Back,NTSTATUS* Finish)
{
    LINK_ACTION action;
    NTSTATUS status=STATUS_SUCCESS;
    const BOOLEAN restored=(BOOLEAN)(Out->Outcome==BC250_PATH_RECOVERED);
    // Keep the replay result until a later operation changes the picture.
    if(restored)c->Current.Inherited=LINK_RESTORED_MODE;
    RtlZeroMemory(&c->Failure,sizeof(c->Failure));
    Begin(c,r->Snapshot->Generation,FALSE);
    status=CommitGuard(c,r,Out);
    if(!NT_SUCCESS(status)) {
        if(restored)PathAnswer(Out,BC250_PATH_REFUSED,BC250_PATH_PICTURE_UNKNOWN,0);
        return status;
    }
    KeepPicture(c,r,Out,&action);
    if(action==LINK_ACTION_BLANK)status=CommitWrite(c,r,action,Out,Back,Finish);
    if(restored) {
        if(NT_SUCCESS(status))PathAnswer(Out,BC250_PATH_TIMING,BC250_PATH_PICTURE_SYNC_LOST,1);
        else {
            // A refused writer can leave the replay intact. A failed write cannot prove that.
            if(Out->Picture==BC250_PATH_PICTURE_UNKNOWN)PathAnswer(Out,BC250_PATH_REFUSED,BC250_PATH_PICTURE_UNKNOWN,0);
            SaveFailure(c,status);
        }
    }
    return status;
}

static NTSTATUS CommitLink(CONNECTOR_LINK* c,const LINK_REQUEST* r,BC250_PATH_RESULT* Out)
{
    BC250_DEVICE* d=c->Device;
    LINK_ACTION action=LINK_ACTION_NONE;
    LINK_ROLLBACK back={0};
    NTSTATUS status,finish=STATUS_SUCCESS;
    Begin(c,r->Snapshot->Generation,FALSE);++c->Attempts;c->Phase=0;
    RtlZeroMemory(&c->Failure,sizeof(c->Failure));RtlZeroMemory(&c->ScalerResult,sizeof(c->ScalerResult));
    RtlZeroMemory(&c->TrainingCleanup,sizeof(c->TrainingCleanup));
    TargetRecord(c,r->Snapshot,r->Timing,r->SourceWidth,r->SourceHeight,(ULONG)r->Scaling);
    status=CommitAdmit(c,r,Out,&action);
    if(NT_SUCCESS(status) && action!=LINK_ACTION_NONE)status=CommitWrite(c,r,action,Out,&back,&finish);
    if(action==LINK_ACTION_OFFER && !NT_SUCCESS(status) && !back.AudioStopFailed && NT_SUCCESS(finish) && CanKeepPicture(c,r,Out)) {
        GuardLog("connector-link: the kept picture stays, optional mode set failed %08lX",(ULONG)status);
        status=CommitKept(c,r,Out,&back,&finish);
        if(NT_SUCCESS(status))++c->KeptOffers;
    }
    if(!NT_SUCCESS(status) && Out->Outcome==BC250_PATH_REFUSED) {
        SaveFailure(c,status);
        RetainFailure(d,&c->Failure);
        LogFailure(&c->Failure,"admission");
        if(back.Replay)RetainRecovery(c,&back.Original,&back.Target,back.Replay,back.Status);
    } else if(Out->Outcome==BC250_PATH_RECOVERED || Out->Outcome==BC250_PATH_DARK ||
              (Out->Outcome==BC250_PATH_INCOMPLETE && back.Replay)) {
        RetainFailure(d,&back.Original);
        RetainRecovery(c,&back.Original,&back.Target,back.Replay,back.Status);
    }
    if(NT_SUCCESS(status))++c->Completed;else ++c->Refused;
    GuardLog("connector-link: commit generation %lu attempts %lu completed %lu refused %lu kept %lu active %u status %08lX",
        r->Snapshot->Generation,c->Attempts,c->Completed,c->Refused,c->KeptOffers,c->Active,(ULONG)status);
    End(c);
    // A second admission can lose the monitor or register access after a replay.
    if(NT_SUCCESS(finish) && (Out->Outcome==BC250_PATH_TIMING || Out->Outcome==BC250_PATH_RECOVERED))
        DpAudioStart(d);
    return status;
}

NTSTATUS ConnectorLinkCommitResult(BC250_DEVICE* Device,const BC250_CONNECTOR_SNAPSHOT* Snapshot,
    const BC250_TARGET_TIMING* Timing,ULONG SourceWidth,ULONG SourceHeight,
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling,ULONG PathFlags,BC250_PATH_RESULT* Result)
{
    const LINK_REQUEST request={Snapshot,Timing,SourceWidth,SourceHeight,Scaling,PathFlags};
    BC250_PATH_RESULT local;
    BC250_PATH_RESULT* out=Result?Result:&local;
    RtlZeroMemory(out,sizeof(*out));
    out->Owner=BC250_PATH_OWNER_CONNECTOR;
    PathAnswer(out,BC250_PATH_REFUSED,BC250_PATH_PICTURE_KEPT,0);
    if(!Snapshot || KeGetCurrentIrql()!=PASSIVE_LEVEL) {out->Status=STATUS_INVALID_PARAMETER;return out->Status;}
    ConnectorOperationAcquire(Device);
    if(Device->DisplayBridgeOps!=NULL && Device->DisplayBridgeContext!=NULL) {
        out->Status=CommitBridge(Device,&request,out);
    } else {
        out->Status=Device->ConnectorLink?CommitLink(Device->ConnectorLink,&request,out):STATUS_DEVICE_NOT_READY;
    }
    ConnectorOperationRelease(Device);
    return out->Status;
}

NTSTATUS ConnectorLinkCommit(BC250_DEVICE* Device,const BC250_CONNECTOR_SNAPSHOT* Snapshot,
    const BC250_TARGET_TIMING* Timing,ULONG SourceWidth,ULONG SourceHeight,
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling)
{
    BC250_PATH_RESULT result;
    return ConnectorLinkCommitResult(Device,Snapshot,Timing,SourceWidth,SourceHeight,Scaling,0u,&result);
}

NTSTATUS ConnectorLinkCurrentSignal(BC250_DEVICE* Device,D3DKMDT_VIDEO_SIGNAL_INFO* Signal)
{
    CONNECTOR_LINK* c;NTSTATUS status=STATUS_DEVICE_NOT_READY;
    if(!Signal)return STATUS_INVALID_PARAMETER;
    ConnectorOperationAcquire(Device);c=Device->ConnectorLink;
    if(c && c->Active && !c->Suspended && ConnectorGenerationCurrent(Device,c->Generation)) {
        *Signal=c->Signal;status=STATUS_SUCCESS;
    }
    ConnectorOperationRelease(Device);return status;
}

// BD-223: Plan's display plan for the timing on the cable with a scaled plane 0 in place of the full-size one. The
// inputs are Plan's own for this mode, the plane's fields replace the pipe's size, and the budget is what runs: the
// firmware's clocks on an inherited link, the plan's own on a link this driver applied (Bc250Dcn201PipeApply).
NTSTATUS ConnectorLinkPlaneDml(BC250_DEVICE* Device,const BC250_LINK_PLANE* Plane,BC250_LINK_PLANE_DML* Out,
    BC250_DML201_PLAN* plan)
{
    CONNECTOR_LINK* c;BC250_DML201_INPUT input={0};XSTATE_SAVE state;NTSTATUS status=STATUS_DEVICE_NOT_READY;
    const BC250_TARGET_TIMING* t;
    if(!Plane || !Out || !plan)return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Out,sizeof(*Out));Out->Result=BC250_DML201_INVALID;RtlZeroMemory(plan,sizeof(*plan));
    ConnectorOperationAcquire(Device);c=Device->ConnectorLink;
    if(!c || !c->Active || c->Suspended || !c->Current.Valid || !ConnectorGenerationCurrent(Device,c->Generation) ||
       !c->DmlWorkspace)goto done;
    t=&c->Current.Timing;
    input.HActive=t->HActive;input.HTotal=t->HActive+t->HBlank;
    input.HFrontPorch=t->HSyncOffset;input.HSyncWidth=t->HSyncWidth;
    input.VActive=t->VActive;input.VTotal=t->VActive+t->VBlank;
    input.VFrontPorch=t->VSyncOffset;input.VSyncWidth=t->VSyncWidth;
    input.PixelClockKhz=t->PixelClockKhz;input.PitchPixels=Plane->PitchPixels;
    input.Output=c->Current.Protocol==BC250_LINK_DP?BC250_DML201_DP:BC250_DML201_HDMI;
    input.DpLanes=c->Current.Lanes;input.CursorWidth=c->Current.CursorWidth;input.AudioSampleRateKhz=192;
    input.DchubRefClockKhz=c->Current.Clocks.DchubRefClockKhz;input.DentistVcoKhz=c->Current.Clocks.DentistVcoKhz;
    input.ViewportWidth=Plane->ViewportWidth;input.ViewportHeight=Plane->ViewportHeight;
    input.RecoutWidth=Plane->RecoutWidth;input.RecoutHeight=Plane->RecoutHeight;
    input.HTaps=Plane->HTaps;input.VTaps=Plane->VTaps;
    Out->BudgetDispKhz=c->Current.Inherited?c->Current.Clocks.DispClockKhz:c->Current.Dml.DispClockKhz;
    Out->BudgetDppKhz=c->Current.Inherited?c->Current.Clocks.DppClockKhz:c->Current.Dml.DppClockKhz;
    Out->DchubRefClockKhz=c->Current.Clocks.DchubRefClockKhz;
    status=KeSaveExtendedProcessorState(XSTATE_MASK_LEGACY,&state);
    if(!NT_SUCCESS(status))goto done;
    Out->Result=Bc250Dml201Plan(&input,c->DmlWorkspace,Bc250Dml201WorkspaceSize(),plan);
    KeRestoreExtendedProcessorState(&state);
    Out->Valid=plan->Valid?1ul:0ul;Out->DispClockKhz=plan->DispClockKhz;Out->DppClockKhz=plan->DppClockKhz;
    status=STATUS_SUCCESS;
done:
    ConnectorOperationRelease(Device);return status;
}

NTSTATUS ConnectorLinkOverlayCheck(BC250_DEVICE* Device,
    const BC250_OVERLAY_DESCRIPTION* Description,BC250_LINK_OVERLAY_CHECK* Out)
{
    CONNECTOR_LINK* c;BC250_DML201_INPUT input={0};XSTATE_SAVE state;
    BC250_OVERLAY_PLAN* plan;const BC250_TARGET_TIMING* t;
    NTSTATUS status=STATUS_DEVICE_NOT_READY;
    if (!Device || !Description || !Out || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Out,sizeof(*Out));Out->Result=BC250_OVERLAY_ARGUMENT;
    plan=ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(*plan),LINK_WORK_TAG);
    if (!plan) return STATUS_INSUFFICIENT_RESOURCES;
    ConnectorOperationAcquire(Device);c=Device->ConnectorLink;
    if (!c || !c->Active || c->Suspended || !c->Current.Valid ||
        !ConnectorGenerationCurrent(Device,c->Generation) || !c->DmlWorkspace) goto done;
    t=&c->Current.Timing;
    input.HActive=t->HActive;input.HTotal=t->HActive+t->HBlank;
    input.HFrontPorch=t->HSyncOffset;input.HSyncWidth=t->HSyncWidth;
    input.VActive=t->VActive;input.VTotal=t->VActive+t->VBlank;
    input.VFrontPorch=t->VSyncOffset;input.VSyncWidth=t->VSyncWidth;input.PixelClockKhz=t->PixelClockKhz;
    input.Output=c->Current.Protocol==BC250_LINK_DP?BC250_DML201_DP:BC250_DML201_HDMI;
    input.DpLanes=c->Current.Lanes;input.CursorWidth=c->Current.CursorWidth;input.AudioSampleRateKhz=192;
    input.DchubRefClockKhz=c->Current.Clocks.DchubRefClockKhz;input.DentistVcoKhz=c->Current.Clocks.DentistVcoKhz;
    Out->Generation=c->Generation;
    Out->BudgetDispKhz=c->Current.Inherited?c->Current.Clocks.DispClockKhz:c->Current.Dml.DispClockKhz;
    Out->BudgetDppKhz=c->Current.Inherited?c->Current.Clocks.DppClockKhz:c->Current.Dml.DppClockKhz;
    status=KeSaveExtendedProcessorState(XSTATE_MASK_LEGACY,&state);
    if (!NT_SUCCESS(status)) goto done;
    Out->Result=Bc250OverlayDescribe(Description,
        Device->DcnCaps,
        &input,c->DmlWorkspace,Bc250Dml201WorkspaceSize(),plan);
    KeRestoreExtendedProcessorState(&state);
    Out->Described=plan->Described;
    Out->DispClockKhz=plan->Dml.Plane[0].DispClockKhz;
    Out->DppClockKhz=plan->Dml.Plane[0].DppClockKhz>plan->Dml.Plane[1].DppClockKhz ?
        plan->Dml.Plane[0].DppClockKhz:plan->Dml.Plane[1].DppClockKhz;
    Out->WithinCurrentBudget=Out->Described && Out->BudgetDispKhz && Out->BudgetDppKhz &&
        Out->DispClockKhz<=Out->BudgetDispKhz && Out->DppClockKhz<=Out->BudgetDppKhz;
    // The operation lock keeps Current stable; HPD can still advance its
    // generation at interrupt level while DML runs. Never publish that result.
    if (!ConnectorGenerationCurrent(Device,c->Generation)) {
        RtlZeroMemory(Out,sizeof(*Out));Out->Result=BC250_OVERLAY_TOPOLOGY;status=STATUS_RETRY;
    } else {
        // The answer of the planner is the status too: a caller that reads only the NTSTATUS never takes a refused
        // description for an admitted one.
        status=Out->Result==BC250_OVERLAY_OK ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
    }
done:
    ConnectorOperationRelease(Device);ExFreePoolWithTag(plan,LINK_WORK_TAG);return status;
}

BOOLEAN ConnectorLinkNeedsPowerOn(BC250_DEVICE* Device,BOOLEAN* Active,BOOLEAN* Connected)
{
    CONNECTOR_LINK* c;BOOLEAN needs=FALSE;
    *Active=FALSE;*Connected=ConnectorIsConnected(Device);
    ConnectorOperationAcquire(Device);c=Device->ConnectorLink;
    if(c) {*Active=c->Active;needs=*Connected && !c->Active && !c->Suspended;}
    ConnectorOperationRelease(Device);return needs;
}

BOOLEAN ConnectorLinkUsesDsc(BC250_DEVICE* Device)
{
    CONNECTOR_LINK* c=Device->ConnectorLink;
    return c && c->UsedDsc;
}

static NTSTATUS SuspendStreamLocked(CONNECTOR_LINK* c,BOOLEAN LocalOnly)
{
    NTSTATUS status;
    if(!c->UsedDsc && !c->UsedPconFrl && !c->UsedPconColorConv)return STATUS_SUCCESS;
    LinkStep(c,BC250_LINK_STREAM_BLANK,FALSE);
    status=Bc250DpStreamBlank(&c->Io);
    if(NT_SUCCESS(status) && c->UsedDsc && !LocalOnly) {
        LinkStep(c,BC250_LINK_DSC,FALSE);
        status=ConnectorLinkDisarmDscLocked(c);
    }
    if(!NT_SUCCESS(status)) {
        if(!LocalOnly)SaveFailure(c,status);
        return status;
    }
    if(c->UsedPconFrl || c->UsedPconColorConv) {
        // A local drain revoked the old generation. Only drop its converter
        // state after a confirmed blank. DSC stays pending.
        if(LocalOnly)ForgetPconLocked(c);
        else ConnectorLinkDisarmPconLocked(c);
    }
    return status;
}

static NTSTATUS SuspendLink(BC250_DEVICE* Device,BOOLEAN LocalOnly)
{
    CONNECTOR_LINK* c=Device->ConnectorLink;NTSTATUS status,finish;
    // D3, first: the adapter powers down whatever this returns (power.c), and the pointer comes back with the pipe at
    // the resume. An early return below must not leave the cursor enabled over registers that D0 resets.
    if(!LocalOnly)DcnCursorPipeGone(Device);
    if(!c)return STATUS_SUCCESS;
    // Operation protects the cached mode even if audio or writer acquisition fails.
    if(LocalOnly && c->UsedDsc)c->Current.Valid=FALSE;
    if(!LocalOnly)DpAudioStop(Device);
    if(!DpAudioQuiesced(Device))return STATUS_DEVICE_NOT_READY;
    // A detached link is off and its plane blank: nothing to take or restore (BD-195, I6).
    if(!c->Active && !c->UsedDsc && !c->UsedPconFrl && !c->UsedPconColorConv) {Begin(c,c->Generation,TRUE);CecSuspendLocked(c,(BOOLEAN)!LocalOnly);End(c);c->Suspended=TRUE;return STATUS_SUCCESS;}
    if(!WddmPrimaryExclusiveBeginClaim(Device,BC250_SCANOUT_SOURCE_UNBOUND,BC250_WRITER_LINK_SUSPEND,&c->WriterClaim,NULL))return STATUS_DEVICE_BUSY;
    Begin(c,c->Generation,TRUE);
    if(!LocalOnly && c->UsedVrr) ConnectorLinkDisarmVrrLocked(c,Device,TRUE);
    status=SuspendStreamLocked(c,LocalOnly);
    if(!NT_SUCCESS(status))c->Current.Valid=FALSE;
    CecSuspendLocked(c,(BOOLEAN)!LocalOnly);
    End(c);
    if(NT_SUCCESS(status))status=c->Current.Inherited!=LINK_DRIVER_MODE?DcnRestorePostDisplay(Device,&c->WriterClaim):DcnRuntimeSurface(Device,FALSE,&c->WriterClaim);
    if(NT_SUCCESS(status))status=DcnSetVisibility(Device,FALSE);
    if(NT_SUCCESS(status))Device->SourceVisible=FALSE;
    if(NT_SUCCESS(status))c->Suspended=TRUE;
    finish=WddmPrimaryExclusiveEndClaim(Device,&c->WriterClaim,TRUE);
    RtlZeroMemory(&c->WriterClaim,sizeof(c->WriterClaim));
    return NT_SUCCESS(finish)?status:finish;
}

NTSTATUS ConnectorLinkSuspend(BC250_DEVICE* Device)
{
    return SuspendLink(Device,FALSE);
}

NTSTATUS ConnectorLinkSuspendLocal(BC250_DEVICE* Device)
{
    return SuspendLink(Device,TRUE);
}

NTSTATUS ConnectorLinkResume(BC250_DEVICE* Device,ULONG Generation)
{
    CONNECTOR_LINK* c=Device->ConnectorLink;NTSTATUS status,finish;
    if(!c)return STATUS_DEVICE_NOT_READY;
    if(c->Current.Inherited!=LINK_DRIVER_MODE) {
        c->Suspended=FALSE;
        // The firmware's pipe again: its cursor TTU and the pointer back (D3 may have lost both).
        if(c->Active && c->Current.Valid)CursorPipe(c,&c->Current,TRUE);
        CecResumeReapplyLocked(c,Generation);
        return STATUS_SUCCESS;
    }
    // An inactive link stays off; the next commit, full or power-on, applies a mode (BD-195, I6).
    if(!c->Active) {c->Suspended=FALSE;CecResumeReapplyLocked(c,Generation);return STATUS_SUCCESS;}
    if(!c->Current.Valid)return STATUS_DEVICE_NOT_READY;
    if(!WddmPrimaryExclusiveBeginClaim(Device,BC250_SCANOUT_SOURCE_UNBOUND,BC250_WRITER_LINK_RESUME,&c->WriterClaim,NULL))return STATUS_DEVICE_BUSY;
    Begin(c,Generation,FALSE);c->Next=c->Current;
    status=ClockSessionEnter(c);
    if(!NT_SUCCESS(status)) {
        End(c);finish=WddmPrimaryExclusiveEndClaim(Device,&c->WriterClaim,FALSE);
        RtlZeroMemory(&c->WriterClaim,sizeof(c->WriterClaim));
        return NT_SUCCESS(finish)?status:finish;
    }
    InterlockedExchange(&Device->RuntimePostValid,0);
    Bc250PostTargetInvalidateRuntime(&Device->DisplayLifecycle.PostTarget, 1);
    status=DisableOwned(c);if(NT_SUCCESS(status))status=Apply(c,&c->Next,c->Caps,NULL,FALSE);
    if(NT_SUCCESS(status)) {
        // WddmResumeRetained requires a blank output. Windows restores source
        // visibility after the engines and callbacks become available again.
        status=DcnSetVisibility(Device,FALSE);Device->SourceVisible=FALSE;
    }
    if(NT_SUCCESS(status)) {
        c->Suspended=FALSE;
        CecResumeReapplyAuxLocked(c,Generation);
    } else {
        KIRQL cecIrql;
        Begin(c,Generation,TRUE);(void)DisableOwned(c);
        c->Active=FALSE;Device->SourceVisible=FALSE;
        InterlockedExchange(&Device->RuntimePostValid,0);
        Bc250PostTargetInvalidateRuntime(&Device->DisplayLifecycle.PostTarget, 1);
        WireReset(Device);
        KeAcquireSpinLock(&Device->Connector.CecLock,&cecIrql);
        Bc250DpCecResumeChanged(&Device->Connector.Cec);
        KeReleaseSpinLock(&Device->Connector.CecLock,cecIrql);
    }
    ClockSessionLeave(c);End(c);finish=WddmPrimaryExclusiveEndClaim(Device,&c->WriterClaim,TRUE);
    RtlZeroMemory(&c->WriterClaim,sizeof(c->WriterClaim));
    return NT_SUCCESS(finish)?status:finish;
}

// BD-188 (lab 2026-10-20, 31v3): a resume through the changed-sink branch never called ConnectorLinkResume, so the
// link stayed suspended for the rest of the device start. ConnectorLinkCurrentSignal then answered NOT_READY to
// DescribeAllocation, the cofunctional modes and DP audio ("resume refused: no DP stream encoder has its video
// stream on" after "enabled generation 15 ... active 1"), and the monitor stayed dark until a restart. The link
// leaves the suspended state here without a replay; the worker's ConnectorLinkDisable follows at phase 0.
void ConnectorLinkResumeChanged(BC250_DEVICE* Device)
{
    CONNECTOR_LINK* c=Device->ConnectorLink;
    KIRQL irql;
    if(c)c->Suspended=FALSE;
    KeAcquireSpinLock(&Device->Connector.CecLock,&irql);
    Bc250DpCecResumeChanged(&Device->Connector.Cec);
    KeReleaseSpinLock(&Device->Connector.CecLock,irql);
}

// BD-090. dispmprt.md, DxgkDdiStopDeviceAndReleasePostDisplayOwnership, required steps 2, 5 and 6: a target with no
// display connected answers STATUS_NOT_SUPPORTED; with no target active the driver should enable one, at the current
// resolution if it can, else at the native or another mode of at least 800x600. An OS detach (ConnectorLinkCommit
// with no timing) and a physical one turn this link off and clear RuntimePostValid. A stop after them has no surface
// to hand over: DcnRuntimeSurfaceAuthorized answers STATUS_DEVICE_NOT_READY, the release fails, and Windows has no
// POST display for the next start (Code 43, the zero-size check in pnp.c). First choice: the mode that an OS detach
// of this same sink took down, while the sink still offers it. Second: the first offered timing of at least 800x600,
// the base block's first detailed timing when it fits (edid.c, AddTarget order).
static LONG HandoffTarget(const CONNECTOR_LINK* c,const BC250_CONNECTOR_SNAPSHOT* Snapshot,BOOLEAN* Detached)
{
    ULONG i;
    *Detached=FALSE;
    if(c->Detached.Valid && c->DetachedGeneration==Snapshot->Generation)
        for(i=0;i<Snapshot->Sink.TargetCount;++i)
            if(Bc250TargetTimingEqual(&c->Detached.Timing,&Snapshot->Sink.Targets[i])) {*Detached=TRUE;return (LONG)i;}
    for(i=0;i<Snapshot->Sink.TargetCount;++i)
        if(Snapshot->Sink.Targets[i].HActive>=800 && Snapshot->Sink.Targets[i].VActive>=600)return (LONG)i;
    return -1;
}

NTSTATUS ConnectorLinkHandoff(BC250_DEVICE* Device,BC250_LINK_HANDOFF* Handoff)
{
    BC250_CONNECTOR_SNAPSHOT* snap;CONNECTOR_LINK* c;BC250_TARGET_TIMING timing;
    LONG index=-1;BOOLEAN detached=FALSE,downgrade=FALSE;
    RtlZeroMemory(Handoff,sizeof(*Handoff));
    RtlZeroMemory(&timing,sizeof(timing));
    if(!ConnectorIsEnabled(Device)) {Handoff->Action=BC250_LINK_HANDOFF_STATIC;return Handoff->Status=STATUS_SUCCESS;}
    snap=ConnectorSnapshotAcquire(Device);
    if(!snap || snap->Sink.Kind==BC250_SINK_NONE || snap->Sink.TargetCount>BC250_EDID_MAX_MODES) {
        ConnectorSnapshotRelease(snap);
        Handoff->Action=BC250_LINK_HANDOFF_NO_SINK;return Handoff->Status=STATUS_NOT_SUPPORTED;
    }
    ConnectorOperationAcquire(Device);c=Device->ConnectorLink;
    if(!c || c->Suspended) {Handoff->Action=BC250_LINK_HANDOFF_SUSPENDED;Handoff->Status=STATUS_DEVICE_NOT_READY;}
    else if(c->Active) {
        if(c->Current.Valid && (c->Current.WireBpc==10u || c->Current.Hdr10 || c->UsedPconColorConv || c->UsedDsc)) {
            const BC250_DCN_CAPS* dc=Device->DcnCaps;
            if(Bc250DcnCapsPcon(dc) && Bc250PconCapable(&snap->Sink)) {
                BC250_PCON_PLAN hp;
                ULONG ti;
                BOOLEAN foundRgb=FALSE;
                if(Bc250PconPlanMode(&snap->Sink,&c->Current.Timing,8u,0,
                                     c->PconFrlLimitGbps,c->PconFrlBlocked?1:0,&hp) &&
                   hp.ColorConv==BC250_PCON_COLOR_CONV_NONE) {
                    timing=c->Current.Timing;
                    foundRgb=TRUE;
                } else {
                    for(ti=0;ti<snap->Sink.TargetCount;++ti) {
                        const BC250_TARGET_TIMING* cand=&snap->Sink.Targets[ti];
                        if(cand->HActive<800 || cand->VActive<600) continue;
                        if(Bc250PconPlanMode(&snap->Sink,cand,8u,0,
                                             c->PconFrlLimitGbps,c->PconFrlBlocked?1:0,&hp) &&
                           hp.ColorConv==BC250_PCON_COLOR_CONV_NONE) {
                            timing=*cand;
                            foundRgb=TRUE;
                            break;
                        }
                    }
                }
                if(foundRgb) {
                    downgrade=TRUE;
                } else {
                    Handoff->Action=BC250_LINK_HANDOFF_NO_TARGET;
                    Handoff->Status=STATUS_NOT_SUPPORTED;
                }
            } else if(c->UsedDsc && snap->Sink.Kind==BC250_SINK_DP) {
                const unsigned char* effCaps=Bc250DpExtCapsValid(snap->Sink.Dpcd,snap->Sink.ExtDpcd)
                    ?snap->Sink.ExtDpcd:snap->Sink.Dpcd;
                ULONG max8Khz=Bc250DpMaxPixelClockBpc(effCaps,8u);
                ULONG ti;
                BOOLEAN foundUncomp=FALSE;
                if(snap->Sink.MaxPixelClockKhz && snap->Sink.MaxPixelClockKhz<max8Khz)
                    max8Khz=snap->Sink.MaxPixelClockKhz;
                if(max8Khz && c->Current.Timing.PixelClockKhz<=max8Khz) {
                    timing=c->Current.Timing;
                    foundUncomp=TRUE;
                } else if(max8Khz) {
                    for(ti=0;ti<snap->Sink.TargetCount;++ti) {
                        const BC250_TARGET_TIMING* cand=&snap->Sink.Targets[ti];
                        if(cand->HActive<800 || cand->VActive<600) continue;
                        if(cand->PixelClockKhz<=max8Khz) {
                            timing=*cand;
                            foundUncomp=TRUE;
                            break;
                        }
                    }
                }
                if(foundUncomp) {
                    downgrade=TRUE;
                } else {
                    Handoff->Action=BC250_LINK_HANDOFF_NO_TARGET;
                    Handoff->Status=STATUS_NOT_SUPPORTED;
                }
            } else {
                timing=c->Current.Timing;
                downgrade=TRUE;
            }
        } else {
            Handoff->Action=BC250_LINK_HANDOFF_ACTIVE;Handoff->Status=STATUS_SUCCESS;
        }
    } else {
        index=HandoffTarget(c,snap,&detached);
        if(index<0) {Handoff->Action=BC250_LINK_HANDOFF_NO_TARGET;Handoff->Status=STATUS_NOT_SUPPORTED;}
    }
    ConnectorOperationRelease(Device);
    if(downgrade) {
        // BasicDisplay.sys expects an 8-bit sRGB POST display; downgrade active 10-bit/HDR10 wire to 8-bit SDR.
        Handoff->Width=timing.HActive;Handoff->Height=timing.VActive;
        Handoff->PixelKhz=timing.PixelClockKhz;
        Handoff->Status=ConnectorLinkCommit(Device,snap,&timing,timing.HActive,timing.VActive,D3DKMDT_VPPS_IDENTITY);
        Handoff->Action=NT_SUCCESS(Handoff->Status)?BC250_LINK_HANDOFF_ACTIVE:BC250_LINK_HANDOFF_FAILED;
    } else if(index>=0) {
        timing=snap->Sink.Targets[index];
        Handoff->Detached=detached;Handoff->Width=timing.HActive;Handoff->Height=timing.VActive;
        Handoff->PixelKhz=timing.PixelClockKhz;
        // The plane is blank while the link is off, so the fill shows nothing. The commit below scans this buffer
        // out, and the next owner starts on black (WDDM 1.2, the PnP stop case).
        if(Device->RuntimeFramebuffer && Device->RuntimeFramebufferLength)
            RtlZeroMemory(Device->RuntimeFramebuffer,Device->RuntimeFramebufferLength);
        // An ordinary commit of an offered timing: the same plan, writer and recovery as a VidPN commit. A sink
        // generation that changed in between makes it answer STATUS_RETRY, and the release then fails as before.
        Handoff->Status=ConnectorLinkCommit(Device,snap,&timing,timing.HActive,timing.VActive,D3DKMDT_VPPS_IDENTITY);
        Handoff->Action=NT_SUCCESS(Handoff->Status)?BC250_LINK_HANDOFF_ENABLED:BC250_LINK_HANDOFF_FAILED;
    }
    // BasicDisplay.sys expects fixed-refresh scanout; disarm VRR AFTER any HDR10 downgrade commit,
    // excluding DIRQL flips with WddmPrimaryExclusiveBeginClaim so CommittedVrrRange/PendingVrrVTotal* never race.
    if(NT_SUCCESS(Handoff->Status)) {
        BC250_WRITER_CLAIM claim;
        ConnectorOperationAcquire(Device);
        c=Device->ConnectorLink;
        if((c && c->UsedVrr) || InterlockedCompareExchange(&Device->CommittedVrrActive,0,0)!=0) {
            if(WddmPrimaryExclusiveBeginClaim(Device,BC250_SCANOUT_SOURCE_UNBOUND,BC250_WRITER_LINK_COMMIT,&claim,NULL)) {
                if(c && c->UsedVrr) {
                    Begin(c,c->Generation,TRUE);
                    ConnectorLinkDisarmVrrLocked(c,Device,TRUE);
                    End(c);
                } else {
                    ClearDeviceVrrState(Device);
                }
                (void)WddmPrimaryExclusiveEndClaim(Device,&claim,TRUE);
            } else {
                Handoff->Status=STATUS_DEVICE_BUSY;
                Handoff->Action=BC250_LINK_HANDOFF_FAILED;
            }
        }
        ConnectorOperationRelease(Device);
    }
    ConnectorSnapshotRelease(snap);
    return Handoff->Status;
}

NTSTATUS ConnectorLinkRelease(BC250_DEVICE* Device)
{
    CONNECTOR_LINK* c=Device->ConnectorLink;
    NTSTATUS status=STATUS_SUCCESS;
    // A start refused after the inherited pipe was adopted comes here too (connector.c): the cursor that the adoption
    // made ready goes off, and the caps (DcnCursorCaps, a connector that is not enabled) report no hardware pointer.
    DcnCursorPipeGone(Device);
    WireReset(Device);
    RtlZeroMemory(Device->TargetColor,sizeof(Device->TargetColor));
    if(c) CecDisableOnReleaseLocked(c);
    {
        KIRQL irql;
        KeAcquireSpinLock(&Device->Connector.CecLock,&irql);
        Bc250DpCecStateDetach(&Device->Connector.Cec);
        KeReleaseSpinLock(&Device->Connector.CecLock,irql);
    }
    if(!c)return status;
    // PnP has drained operations. DcnStop adopts the reserved current-mode CPU
    // surface before BAR teardown. Do not restore an old stream over that mode.
    if(c->Aux.Open) {
        Begin(c,c->Generation,TRUE);status=CloseAux(c);End(c);
        GuardLog("connector-link: release AUX restore %08lX",(ULONG)status);
    }
    // This is the last owner before PnP removes MMIO. A failed final restore
    // propagates through StopDevice's post-display status; it is not described
    // as retryable after the journal has been freed.
    Device->ConnectorLink=NULL;AtomFirmwareRelease(&c->Firmware);
    ExFreePoolWithTag(c->AtomWorkspace,LINK_WORK_TAG);ExFreePoolWithTag(c->DmlWorkspace,LINK_WORK_TAG);
    ExFreePoolWithTag(c,LINK_TAG);return status;
}

void ConnectorLinkGetLimits(BC250_DEVICE* Device,ULONG* PixelLimitKhz,ULONG* RateLimit)
{
    CONNECTOR_LINK* c;
    if(PixelLimitKhz)*PixelLimitKhz=0;
    if(RateLimit)*RateLimit=0;
    if(!Device || KeGetCurrentIrql()!=PASSIVE_LEVEL)return;
    ConnectorOperationAcquire(Device);
    c=Device->ConnectorLink;
    if(c) {
        if(PixelLimitKhz)*PixelLimitKhz=c->PixelLimitKhz;
        if(RateLimit)*RateLimit=c->RateLimit;
    }
    ConnectorOperationRelease(Device);
}

void ConnectorLinkGetPconLimits(BC250_DEVICE* Device,ULONG* FrlLimitGbps,BOOLEAN* FrlBlocked)
{
    CONNECTOR_LINK* c;
    if(FrlLimitGbps)*FrlLimitGbps=0;
    if(FrlBlocked)*FrlBlocked=FALSE;
    if(!Device || KeGetCurrentIrql()!=PASSIVE_LEVEL)return;
    ConnectorOperationAcquire(Device);
    c=Device->ConnectorLink;
    if(c) {
        if(FrlLimitGbps)*FrlLimitGbps=c->PconFrlLimitGbps;
        if(FrlBlocked)*FrlBlocked=c->PconFrlBlocked;
    }
    ConnectorOperationRelease(Device);
}

NTSTATUS ConnectorLinkUpdateHdrMeta(BC250_DEVICE* Device,ULONG Generation,
    BOOLEAN HasData,const BC250_HDR10_METADATA* Meta)
{
    CONNECTOR_LINK* c;
    NTSTATUS status=STATUS_SUCCESS;
    if(!Device || KeGetCurrentIrql()!=PASSIVE_LEVEL)return STATUS_INVALID_PARAMETER;
    if(!Bc250DcnCapsHdr10(Device->DcnCaps))return STATUS_NOT_SUPPORTED;
    c=Device->ConnectorLink;
    if(!c || !c->Active || c->Suspended || !c->Current.Valid || !c->Current.Hdr10 ||
       !ConnectorGenerationCurrent(Device,Generation) || c->Generation!=Generation)
        return STATUS_DEVICE_NOT_READY;
    if(HasData && Meta!=NULL) {
        c->HdrMeta=*Meta;
        c->HdrMetaValid=TRUE;
    } else {
        c->HdrMetaValid=FALSE;
        RtlZeroMemory(&c->HdrMeta,sizeof(c->HdrMeta));
    }
    if(c->Current.Protocol==BC250_LINK_DP) {
        c->UsedDpHdrPackets=TRUE;
        status=DpInfoUpdateLocked(c,1,c->Current.WireBpc==10u?10u:8u,1,
            c->HdrMetaValid?&c->HdrMeta:NULL);
    } else if(c->Current.Protocol==BC250_LINK_HDMI) {
        BC250_HDR_PACKET drm;
        BC250_ATOM_CALLBACKS savedIo;
        KIRQL irql;
        if(!Bc250HdrBuildHdmiDrmInfoFrame(BC250_HDR_EOTF_PQ,
            c->HdrMetaValid?&c->HdrMeta:NULL,&drm))
            return STATUS_INVALID_PARAMETER;
        Begin(c,Generation,FALSE);
        savedIo=c->Hdmi.Io;
        c->Hdmi.Io.Owned=HdmiInfoOwned;
        c->Hdmi.Io.Read=HdmiInfoRead;
        c->Hdmi.Io.Write=HdmiInfoWrite;
        c->Hdmi.Io.DelayUs=HdmiInfoDelay;
        // Serialize DIG0_AFMT_CNTL / DIO_MEM_PWR_CTRL RMW with dpaudio.c under leaf DpAudio.Lock
        // (strict lock order: ConnectorOperation -> DpAudio.Lock; HdmiInfo* callbacks are DISPATCH-safe).
        KeAcquireSpinLock(&Device->DpAudio.Lock,&irql);
        status=Bc250HdmiStreamUpdateHdr(&c->Hdmi,&drm)?STATUS_IO_DEVICE_ERROR:STATUS_SUCCESS;
        KeReleaseSpinLock(&Device->DpAudio.Lock,irql);
        c->Hdmi.Io=savedIo;
        End(c);
    } else {
        status=STATUS_NOT_SUPPORTED;
    }
    return status;
}

NTSTATUS ConnectorLinkUpdateVrrState(BC250_DEVICE* Device,ULONG Generation,ULONG State,ULONG FixedHz)
{
    CONNECTOR_LINK* c;
    NTSTATUS status=STATUS_SUCCESS;
    if(!Device || KeGetCurrentIrql()!=PASSIVE_LEVEL)return STATUS_INVALID_PARAMETER;
    if(!Bc250DcnCapsVrr(Device->DcnCaps))return STATUS_NOT_SUPPORTED;
    c=Device->ConnectorLink;
    if(!c || !c->Active || c->Suspended || !c->Current.Valid || !c->Current.VrrEligible || !c->UsedVrr ||
       !ConnectorGenerationCurrent(Device,Generation) || c->Generation!=Generation)
        return STATUS_DEVICE_NOT_READY;
    if(c->Current.Protocol==BC250_LINK_DP) {
        status=DpVrrPacketUpdateLocked(c,1,&c->Current.VrrRange,State,FixedHz);
    } else if(c->Current.Protocol==BC250_LINK_HDMI) {
        Begin(c,Generation,FALSE);
        status=HdmiVrrPacketUpdateLocked(c,1,&c->Current.VrrRange,&c->Current.Timing,State,FixedHz);
        End(c);
    } else {
        status=STATUS_NOT_SUPPORTED;
    }
    return status;
}

static void CecFillReplyFromState(BC250_ESCAPE_CEC* Data,const BC250_DP_CEC_STATE* s)
{
    ULONG flags=0u;
    if(s->Supported) flags|=BC250_CEC_FLAG_SUPPORTED;
    if(s->Enabled) flags|=BC250_CEC_FLAG_ENABLED;
    if(s->CecCaps & BC250_DP_CEC_CAP_SNOOPING) flags|=BC250_CEC_FLAG_SNOOPING_CAP;
    if(s->Snooping) flags|=BC250_CEC_FLAG_SNOOPING_ON;
    if(s->CecCaps & BC250_DP_CEC_CAP_MULTI_LA) flags|=BC250_CEC_FLAG_MULTI_LA_CAP;
    if(s->HasPhysAddr) flags|=BC250_CEC_FLAG_HAS_PHYS_ADDR;
    if(s->Connected) flags|=BC250_CEC_FLAG_CONNECTED;
    if(s->RxCountQueued>0u) flags|=BC250_CEC_FLAG_RX_PENDING;
    if(s->Suspended) flags|=BC250_CEC_FLAG_SUSPENDED;
    Data->Flags=flags;
    Data->Generation=s->Generation;
    Data->CecCapRaw=s->CecCaps;
    Data->PhysAddr=s->HasPhysAddr?(ULONG)s->PhysAddr:BC250_CEC_PHYS_INVALID;
    Data->LogicalAddrMask=s->LogicalAddrMask;
    Data->ConfigFlags=(s->Enabled?BC250_CEC_CFG_ENABLE:0u)|(s->Snooping?BC250_CEC_CFG_SNOOPING:0u);
    Data->RxQueued=s->RxCountQueued;
    Data->RxRingOverflows=s->RxRingOverflows;
    Data->RxHwOverflows=s->RxHwOverflows;
    Data->TxCount=s->TxCount;
    Data->RxCount=s->RxCount;
}

void ConnectorCecRequest(BC250_DEVICE* Device,BC250_ESCAPE_CEC* Data,BOOLEAN Admin,ULONG EscapeFlags)
{
    D3DDDI_ESCAPEFLAGS swFlags={0},hwFlags={0};
    BC250_ESCAPE_CEC reply;
    ULONG abi,op,inLa,inCfg,inRetries,inLen,inRes0,inRes1;
    UCHAR inMsg[BC250_CEC_MAX_MSG_BYTES];
    BOOLEAN isSwOp,isHwOp;
    if(!Data) return;
    abi=Data->AbiVersion;
    op=Data->Op;
    inLa=Data->LogicalAddrMask;
    inCfg=Data->ConfigFlags;
    inRetries=Data->TxRetries;
    inLen=Data->MsgLen;
    inRes0=Data->Reserved[0];
    inRes1=Data->Reserved[1];
    RtlCopyMemory(inMsg,Data->Msg,sizeof(inMsg));

    // Build the full reply in a nonpaged stack local so Data (Escape->pPrivateDriverData,
    // which dxgkrnl may back with PagedPool) is NEVER touched at DISPATCH_LEVEL under CecLock.
    RtlZeroMemory(&reply,sizeof(reply));
    reply.Magic=Data->Magic;
    reply.Command=Data->Command;
    reply.Status=BC250_ESCAPE_STATUS_REFUSED;
    reply.Version=BC250_KMD_VERSION;
    reply.NtStatus=(ULONG)STATUS_INVALID_PARAMETER;
    reply.AbiVersion=BC250_CEC_ABI;
    reply.Op=op;
    reply.PhysAddr=BC250_CEC_PHYS_INVALID;
    reply.TxStatus=BC250_CEC_TX_NONE;

    if(!Device) {*Data=reply;return;}
    if(abi!=BC250_CEC_ABI || (inRes0 | inRes1)!=0u) {*Data=reply;return;}
    isSwOp=(op==BC250_CEC_OP_QUERY_INFO || op==BC250_CEC_OP_POP_RX)?TRUE:FALSE;
    isHwOp=(op==BC250_CEC_OP_SET_CONFIG || op==BC250_CEC_OP_TRANSMIT)?TRUE:FALSE;
    if(!isSwOp && !isHwOp) {*Data=reply;return;}

    swFlags.NoAdapterSynchronization=1;
    hwFlags.HardwareAccess=1;
    if(isSwOp && EscapeFlags!=swFlags.Value) {*Data=reply;return;}
    if(isHwOp && EscapeFlags!=hwFlags.Value) {*Data=reply;return;}

    if(op!=BC250_CEC_OP_QUERY_INFO && !Admin) {
        reply.Status=BC250_ESCAPE_STATUS_NOT_ADMIN;
        reply.NtStatus=(ULONG)STATUS_ACCESS_DENIED;
        *Data=reply;
        return;
    }

    if(isSwOp) {
        BC250_DP_CEC_RX_FRAME frame;
        int popped=0;
        KIRQL irql;
        RtlZeroMemory(&frame,sizeof(frame));
        if(!ExAcquireRundownProtection(&Device->StartHealth.Readers)) {
            reply.NtStatus=(ULONG)STATUS_DEVICE_NOT_READY;
            *Data=reply;
            return;
        }
        KeAcquireSpinLock(&Device->Connector.CecLock,&irql);
        if(op==BC250_CEC_OP_POP_RX) {
            popped=Bc250DpCecPopRx(&Device->Connector.Cec,&frame);
        }
        CecFillReplyFromState(&reply,&Device->Connector.Cec);
        KeReleaseSpinLock(&Device->Connector.CecLock,irql);
        ExReleaseRundownProtection(&Device->StartHealth.Readers);
        if(op==BC250_CEC_OP_POP_RX && popped) {
            RtlCopyMemory(reply.Msg,frame.Data,frame.Length);
            reply.MsgLen=frame.Length;
            reply.RxInfo=frame.RxInfo;
            reply.RxSeq=frame.Seq;
            reply.RxTimestampUs=frame.TimestampUs;
        }
        reply.Status=BC250_ESCAPE_STATUS_DONE;
        reply.NtStatus=(ULONG)STATUS_SUCCESS;
        *Data=reply;
        return;
    }

    if(KeGetCurrentIrql()!=PASSIVE_LEVEL) {*Data=reply;return;}
    if(op==BC250_CEC_OP_SET_CONFIG) {
        if((inCfg & ~(BC250_CEC_CFG_ENABLE | BC250_CEC_CFG_SNOOPING))!=0u || inLa>0xFFFFu) {*Data=reply;return;}
        if(!(inCfg & BC250_CEC_CFG_ENABLE) && (inCfg & BC250_CEC_CFG_SNOOPING)) {*Data=reply;return;}
    } else {
        if(inLen==0u || inLen>BC250_CEC_MAX_MSG_BYTES) {*Data=reply;return;}
    }
    if(!Bc250DisplayBackendAllowsDcn201(Device->DisplayBackend)) {
        reply.NtStatus=(ULONG)STATUS_NOT_SUPPORTED;
        *Data=reply;
        return;
    }

    {
        CONNECTOR_LINK* c;
        ULONG expectedGen=0u;
        enum BC250_DP_CEC_STATUS cecSt=BC250_DP_CEC_UNSUPPORTED;
        enum BC250_DP_CEC_TX_STATUS txSt=BC250_DP_CEC_TX_NONE;
        uint32_t outRetries=0u;
        NTSTATUS auxSt=STATUS_SUCCESS,closeSt=STATUS_SUCCESS;
        BOOLEAN openedHere=FALSE;
        KIRQL irql;

        ConnectorOperationAcquire(Device);
        c=Device->ConnectorLink;
        if(!c || !Device->Mmio || !Device->DcnWriteEnabled || c->Suspended) {
            KeAcquireSpinLock(&Device->Connector.CecLock,&irql);
            CecFillReplyFromState(&reply,&Device->Connector.Cec);
            KeReleaseSpinLock(&Device->Connector.CecLock,irql);
            ConnectorOperationRelease(Device);
            reply.NtStatus=(ULONG)STATUS_DEVICE_NOT_READY;
            *Data=reply;
            return;
        }

        CecSnapshotBeginLocked(c);
        expectedGen=c->CecWork.Generation;
        if(!c->CecWork.Connected || c->CecWork.Suspended ||
           !ConnectorGenerationCurrent(Device,expectedGen)) {
            KeAcquireSpinLock(&Device->Connector.CecLock,&irql);
            CecFillReplyFromState(&reply,&Device->Connector.Cec);
            KeReleaseSpinLock(&Device->Connector.CecLock,irql);
            ConnectorOperationRelease(Device);
            reply.NtStatus=(ULONG)STATUS_DEVICE_NOT_READY;
            *Data=reply;
            return;
        }
        if(!c->CecWork.Supported) {
            KeAcquireSpinLock(&Device->Connector.CecLock,&irql);
            CecFillReplyFromState(&reply,&Device->Connector.Cec);
            KeReleaseSpinLock(&Device->Connector.CecLock,irql);
            ConnectorOperationRelease(Device);
            reply.NtStatus=(ULONG)STATUS_NOT_SUPPORTED;
            *Data=reply;
            return;
        }
        if(op==BC250_CEC_OP_TRANSMIT && !c->CecWork.Enabled) {
            KeAcquireSpinLock(&Device->Connector.CecLock,&irql);
            CecFillReplyFromState(&reply,&Device->Connector.Cec);
            KeReleaseSpinLock(&Device->Connector.CecLock,irql);
            ConnectorOperationRelease(Device);
            reply.NtStatus=(ULONG)STATUS_INVALID_DEVICE_STATE;
            *Data=reply;
            return;
        }

        Begin(c,expectedGen,FALSE);
        {
            BC250_CONNECTOR_FAILURE_DIAG savedFailure=c->Failure;
            ULONG savedStep=c->Step;
            if(c->Aux.Open) {
                auxSt=CloseAux(c);
            }
            if(NT_SUCCESS(auxSt)) {
                auxSt=OpenAuxIfClosed(c,&openedHere);
            }
            if(NT_SUCCESS(auxSt)) {
                BC250_DP_CEC_IO cecIo;
                CecIoInit(c,&cecIo);
                if(op==BC250_CEC_OP_SET_CONFIG) {
                    cecSt=Bc250DpCecSetConfig(&cecIo,&c->CecWork,
                        (inCfg & BC250_CEC_CFG_ENABLE)?1:0,
                        (inCfg & BC250_CEC_CFG_SNOOPING)?1:0,
                        (uint16_t)inLa);
                } else {
                    cecSt=Bc250DpCecTransmit(&cecIo,&c->CecWork,inMsg,inLen,inRetries,&outRetries,&txSt);
                }
            } else {
                cecSt=BC250_DP_CEC_IO_ERROR;
                txSt=BC250_DP_CEC_TX_IO_ERROR;
            }
            if(openedHere) closeSt=CloseAux(c);
            c->Failure=savedFailure;
            c->Step=savedStep;
        }
        End(c);

        if(op==BC250_CEC_OP_SET_CONFIG) {
            if(cecSt==BC250_DP_CEC_OK) {
                CecCommitDeltaLocked(c,expectedGen,TRUE,FALSE,FALSE);
            }
        } else {
            CecCommitDeltaLocked(c,expectedGen,FALSE,FALSE,FALSE);
        }

        KeAcquireSpinLock(&Device->Connector.CecLock,&irql);
        CecFillReplyFromState(&reply,&Device->Connector.Cec);
        KeReleaseSpinLock(&Device->Connector.CecLock,irql);
        ConnectorOperationRelease(Device);

        if(op==BC250_CEC_OP_TRANSMIT) {
            reply.TxRetries=outRetries;
            reply.TxStatus=(ULONG)txSt;
        }

        if(cecSt==BC250_DP_CEC_OK && !NT_SUCCESS(closeSt)) {
            reply.Status=BC250_ESCAPE_STATUS_REFUSED;
            reply.NtStatus=(ULONG)closeSt;
            *Data=reply;
            return;
        }
        switch(cecSt) {
        case BC250_DP_CEC_OK:
            reply.Status=BC250_ESCAPE_STATUS_DONE;
            reply.NtStatus=(ULONG)STATUS_SUCCESS;
            break;
        case BC250_DP_CEC_ARGUMENT:
            reply.Status=BC250_ESCAPE_STATUS_REFUSED;
            reply.NtStatus=(ULONG)STATUS_INVALID_PARAMETER;
            break;
        case BC250_DP_CEC_UNSUPPORTED:
            reply.Status=BC250_ESCAPE_STATUS_REFUSED;
            reply.NtStatus=(ULONG)STATUS_NOT_SUPPORTED;
            break;
        case BC250_DP_CEC_NOT_ENABLED:
            reply.Status=BC250_ESCAPE_STATUS_REFUSED;
            reply.NtStatus=(ULONG)STATUS_INVALID_DEVICE_STATE;
            break;
        case BC250_DP_CEC_CANCELLED:
            reply.Status=BC250_ESCAPE_STATUS_REFUSED;
            reply.NtStatus=(ULONG)STATUS_RETRY;
            break;
        case BC250_DP_CEC_BUSY:
            reply.Status=BC250_ESCAPE_STATUS_REFUSED;
            reply.NtStatus=(ULONG)STATUS_DEVICE_BUSY;
            break;
        case BC250_DP_CEC_IO_ERROR:
        default:
            reply.Status=BC250_ESCAPE_STATUS_REFUSED;
            reply.NtStatus=(ULONG)STATUS_IO_DEVICE_ERROR;
            break;
        }
        *Data=reply;
    }
}
