/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include <stdio.h>
#include "display_start.h"     /* BD-341: the display-start state */
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include "power_phase.h"
#include "display_io.h"
#include "power_loss.h"
#include "device_profile.h"
#include "display_backend.h"
#include "display_lifecycle.h"
typedef int NTSTATUS,BOOLEAN,DEVICE_POWER_STATE,POWER_ACTION;
typedef long LONG;
typedef unsigned long ULONG;
typedef unsigned long long ULONGLONG;
typedef unsigned int UINT;
#define TRUE 1
#define FALSE 0
#define PASSIVE_LEVEL 0
#define PowerDeviceD0 1
#define PowerDeviceD1 2
#define PowerDeviceD3 4
#define STATUS_SUCCESS 0
#define STATUS_INVALID_DEVICE_STATE -1
#define STATUS_INSUFFICIENT_RESOURCES -2
#define STATUS_DEVICE_NOT_READY -3
#define STATUS_GRAPHICS_INVALID_VIDPN -4
#define STATUS_INVALID_PARAMETER -5
#define STATUS_DEVICE_DATA_ERROR -6
#define STATUS_NOT_SUPPORTED -7
#define STATUS_DEVICE_HARDWARE_ERROR -8
#define NT_SUCCESS(s) ((s)>=0)
#define BC250_POWER_TAG 1
#define POOL_FLAG_NON_PAGED 1
#define RtlZeroMemory(p,n) memset(p,0,n)
typedef struct {int dummy;} BC250_ESCAPE_PSP;
struct bc250_clock_report {int ready;};
typedef struct {unsigned Width,Height,Pitch,ColorFormat;struct {long long QuadPart;}PhysicAddress;} DXGK_DISPLAY_INFORMATION;
struct _BC250_DEVICE;
typedef struct _BC250_DISPLAY_BRIDGE_OPS {
    NTSTATUS (*Suspend)(struct _BC250_DEVICE* Device, void* Context);
    NTSTATUS (*Resume)(struct _BC250_DEVICE* Device, void* Context);
} BC250_DISPLAY_BRIDGE_OPS;
typedef struct {int Online;BOOLEAN BoardAllowed;} BC250_SMU_MOCK;
typedef struct _BC250_DEVICE {
    struct { BC250_AUX_PATH Aux0; } Modeset;
    int Started,FullWddm;const BC250_DEVICE_PROFILE* Profile;BC250_DISPLAY_BACKEND DisplayBackend;const BC250_DISPLAY_BRIDGE_OPS* DisplayBridgeOps;void* DisplayBridgeContext;volatile LONG RetainedPowerPhase,RuntimeDisplayChanged;struct {int Enabled;volatile LONG Pending;} Connector;DEVICE_POWER_STATE RetainedDownState;POWER_ACTION RetainedDownAction;ULONG RetainedDownFailed,PowerWitness;BOOLEAN PowerWitnessArmed;BC250_SMU_MOCK Smu;int PassiveClock;void*Mmio;int GfxTlbBootstrap,ModeActive,SourceVisible;DXGK_DISPLAY_INFORMATION Post;unsigned long DisplayStart;volatile LONG FirmwarePipesHeld;BC250_DISPLAY_LIFECYCLE DisplayLifecycle;struct {void*DeviceHandle;NTSTATUS(*DxgkCbAcquirePostDisplayOwnership)(void*,DXGK_DISPLAY_INFORMATION*);}Dxgk;} BC250_DEVICE;
static unsigned checks,failures;static char trace[128];static unsigned pos;static char failAt;static int postMismatch,allocFail,smuStartCalls;static int d0PostSet;static DXGK_DISPLAY_INFORMATION d0Post;
#define CHECK(x) do{checks++;if(!(x)){failures++;printf("FAIL %u: %s\n",__LINE__,#x);}}while(0)
static NTSTATUS note(char c){trace[pos++]=c;trace[pos]=0;return c==failAt?-9:0;}
static int KeGetCurrentIrql(void){return 0;}
static LONG InterlockedCompareExchange(volatile LONG*p,LONG x,LONG c){LONG old=*p;if(old==c)*p=x;return old;}
static LONG InterlockedExchange(volatile LONG*p,LONG x){LONG old=*p;*p=x;return old;}
static LONG InterlockedIncrement(volatile LONG*p){return ++*p;}
static void*ExAllocatePool2(int f,size_t n,int t){(void)f;(void)t;return allocFail?NULL:malloc(n);}
static void ExFreePoolWithTag(void*p,int t){(void)t;free(p);}
/* A function, not an empty macro: the arguments are evaluated, as in the driver (a parameter used only in a log line is used).
 * The text is kept, so a test can read what the driver would write. One line of the log is one line of logText. */
static char logText[8192];
static void GuardLog(const char*f,...)
{
    va_list a;
    size_t room,n=strlen(logText);
    int wrote;
    room=sizeof(logText)-n;
    if (room<2) return;
    va_start(a,f);
    wrote=vsnprintf(logText+n,room-1,f,a);
    va_end(a);
    if (wrote<0) return;
    n+=(size_t)wrote<room-1?(size_t)wrote:room-2;
    logText[n]='\n';
    logText[n+1]=0;
}
static void resetLog(void){logText[0]=0;}
/* 1 when one line of the log holds both texts: the requirement that they are named together. */
static int oneLineHas(const char*a,const char*b)
{
    const char*p=logText;
    while (*p) {
        const char*end=strchr(p,'\n');
        size_t n=end?(size_t)(end-p):strlen(p);
        char line[512];
        if (n>=sizeof(line)) n=sizeof(line)-1;
        memcpy(line,p,n);
        line[n]=0;
        if (strstr(line,a)&&strstr(line,b)) return 1;
        if (!end) break;
        p=end+1;
    }
    return 0;
}
static void StartHealthClose(BC250_DEVICE*d){(void)d;(void)note('H');}
static void SmuOwnerStop(BC250_SMU_MOCK*s){if(s)s->Online=0;(void)note('S');}
static void CpuResumeAlone(BC250_DEVICE*d){(void)d;(void)note('R');}
static NTSTATUS WddmSuspendRetained(BC250_DEVICE*d){(void)d;return note('W');}
/* BD-188 D-2: X the forced pause, A and Q a witness write and read, y x z u the power-lost state of IH, GFX, PSP
 * and GART. witnessReg is the register: the test sets it to 0 for a power loss between the way down and D0. */
static ULONG witnessReg;
static void WddmPauseForPowerLoss(BC250_DEVICE*d){CHECK(d->RetainedPowerPhase==BC250_POWER_SUSPENDING);(void)note('X');}
static NTSTATUS GfxPowerWitnessWrite(BC250_DEVICE*d,ULONG id,ULONG v){NTSTATUS s;(void)d;CHECK(id==BC250_POWER_WITNESS_GC_SCRATCH_REG1);s=note('A');if(!s)witnessReg=v;return s;}
static NTSTATUS GfxPowerWitnessRead(BC250_DEVICE*d,ULONG id,ULONG*v){NTSTATUS s;(void)d;CHECK(id==BC250_POWER_WITNESS_GC_SCRATCH_REG1);s=note('Q');*v=s?0:witnessReg;return s;}
static void lostCheck(BC250_DEVICE*d){CHECK(d->RetainedPowerPhase==BC250_POWER_RESTORING&&!strchr(trace,'s'));}
static void IhPowerLost(BC250_DEVICE*d){lostCheck(d);(void)note('y');}
static void GfxPowerLost(BC250_DEVICE*d){lostCheck(d);(void)note('x');}
static void PspPowerLost(BC250_DEVICE*d){lostCheck(d);(void)note('z');}
static void GartPowerLost(BC250_DEVICE*d){lostCheck(d);(void)note('u');}
static NTSTATUS IhSetPowerRetained(BC250_DEVICE*d,int resume){(void)d;return note(resume?'i':'I');}
static NTSTATUS GfxSetPowerRetained(BC250_DEVICE*d,int resume){if(resume)d->GfxTlbBootstrap=0;return note(resume?'g':'G');}
static NTSTATUS PspSetPowerRetained(BC250_DEVICE*d,int resume,BC250_ESCAPE_PSP*r){(void)d;CHECK(r!=NULL);return note(resume?'p':'P');}
static NTSTATUS GartSetPowerRetained(BC250_DEVICE*d,int resume){if(resume)d->GfxTlbBootstrap=1;return note(resume?'t':'T');}
static BOOLEAN DpmIsPassive(const BC250_DEVICE* d){return d && d->PassiveClock?TRUE:FALSE;}
static NTSTATUS SmuOwnerStart(BC250_SMU_MOCK*s,void*m){(void)m;smuStartCalls++;if(!s||!s->BoardAllowed)return STATUS_NOT_SUPPORTED;s->Online=1;return note('s');}
static NTSTATUS SmuPrepareClock(BC250_SMU_MOCK*s,struct bc250_clock_report*r){(void)s;r->ready=1;return note('c');}
static NTSTATUS SmuObserveClock(BC250_SMU_MOCK*s,struct bc250_clock_report*r){(void)s;r->ready=1;return note('o');}
static NTSTATUS DcnSetVisibility(BC250_DEVICE*d,int on){CHECK(!on);d->SourceVisible=0;return note('b');}
static NTSTATUS ModesetValidateInherited(BC250_DEVICE*d){(void)d;return note('v');}
static int GfxStartupResources(BC250_DEVICE*d,int on){CHECK(on&&!d->GfxTlbBootstrap);return 1;}
static NTSTATUS WddmResumeRetained(BC250_DEVICE*d){CHECK(!d->SourceVisible && d->DisplayLifecycle.TargetVisibleMask==0ul);return note('w');}
static void StartHealthResumeReady(BC250_DEVICE*d,int mode){CHECK(!d->SourceVisible&&(mode||d->Connector.Pending||!Bc250DisplayBackendAllowsDcn201(d->DisplayBackend)));(void)note('h');}
static NTSTATUS acquire(void*handle,DXGK_DISPLAY_INFORMATION*p){BC250_DEVICE*d=handle;*p=d0PostSet?d0Post:d->Post;p->Width+=(unsigned)postMismatch;return note('d');}
/* k: the start blank on a pipe that the firmware lit at D0 (BD-341). */
static NTSTATUS DcnBeginStartVisibility(BC250_DEVICE*d,BOOLEAN*touched){(void)d;*touched=1;return note('k');}
static BOOLEAN ConnectorIsEnabled(BC250_DEVICE*d){return d->Connector.Enabled;}
/* BD-343: the reported child (connector.c) and the output state the resume sets from it, after StartHealthResumeReady. */
static BOOLEAN ConnectorChildConnected(BC250_DEVICE*d){return d->Connector.Enabled?TRUE:d->DisplayStart!=BC250_DISPLAY_START_NO_POST;}
static int outputCalls,outputAfterReady;static unsigned long outputStart;static BOOLEAN outputConnected;
static void StartHealthOutput(BC250_DEVICE*d,unsigned long s,BOOLEAN c){(void)d;outputCalls++;outputAfterReady=strchr(trace,'h')!=NULL;outputStart=s;outputConnected=c;}
static NTSTATUS ConnectorResumeDisplay(BC250_DEVICE*d)
{CHECK(d->RetainedPowerPhase==3 && strchr(trace,'d')!=NULL);return note('r');}
static NTSTATUS ConnectorResumeNotifications(BC250_DEVICE*d)
{CHECK(d->RetainedPowerPhase==0);CHECK(strchr(trace,'w')!=NULL);return note('n');}
/* The display half of the way down (PowerAdapterDown): C connector, L HDMI link, M modes. */
static NTSTATUS ConnectorSuspend(BC250_DEVICE*d){CHECK(d->RetainedPowerPhase==0);return note('C');}
static BOOLEAN HdmiLinkStop(BC250_DEVICE*d){CHECK(d->RetainedPowerPhase==0);return note('L')==0;}
static void ModesetPowerDown(BC250_DEVICE*d){CHECK(d->RetainedPowerPhase==0);(void)note('M');}
/* K: the hardware pointer off (dcn_cursor.c), first, on the static path too (no connector suspend there). */
static void DcnCursorPipeGone(BC250_DEVICE*d){CHECK(d->RetainedPowerPhase==0 && pos==0);(void)note('K');}
static NTSTATUS BridgeSuspend(BC250_DEVICE*d,void*ctx){(void)d;(void)ctx;return note('B');}
static NTSTATUS BridgeResume(BC250_DEVICE*d,void*ctx){(void)d;(void)ctx;return note('E');}
static const BC250_DISPLAY_BRIDGE_OPS g_bridgeOps={BridgeSuspend,BridgeResume};
/* ACTUAL_SOURCE */
static const BC250_DEVICE_PROFILE g_phoenixProfile = {
    BC250_PCI_VENDOR_AMD, 0x15BFu, "Phoenix", "gc_11_0_1",
    BC250_IP_VERSION(11, 0, 1), BC250_IP_VERSION(6, 0, 1), BC250_DCN_NONE,
    1u, 1u, 6u, 12u, 12u, BC250_PLATFORM_GENERIC_AMD, BC250_DISPLAY_NONE,
    BC250_BUDGET_UMA_UNIFIED, BC250_CU_UNLOCK_NONE, 0u, 0x8000ul, 0u, 0u, 0u, BC250_INVENTORY_TABLE, 44u, 1u
};
static void resetTrace(void){pos=0;trace[0]=0;failAt=0;smuStartCalls=0;}
static void setup(BC250_DEVICE*d){memset(d,0,sizeof(*d));allocFail=0;d->Started=d->FullWddm=d->ModeActive=d->SourceVisible=1;d->DisplayLifecycle.TargetVisibleMask=0x3ul;d->Profile=&g_Bc250DeviceProfiles[0];d->DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;d->Smu.BoardAllowed=TRUE;d->Post.Width=1920;d->Post.Height=1200;d->Post.Pitch=7680;d->Post.PhysicAddress.QuadPart=1234;d->Dxgk.DeviceHandle=d;d->Dxgk.DxgkCbAcquirePostDisplayOwnership=acquire;postMismatch=0;d0PostSet=0;memset(&d0Post,0,sizeof(d0Post));resetTrace();}
int main(void){BC250_DEVICE d;
 setup(&d);
 d.Modeset.Aux0.RestoreFailure=BC250_DISP_STATUS_DEVICE;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0&&!pos);
 CHECK(d.Modeset.Aux0.RestoreFailure==BC250_DISP_STATUS_DEVICE);
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,7)==0&&d.RetainedPowerPhase==2&&d.RetainedDownAction==7);
 CHECK(!strcmp(trace,"HSWIGPT"));resetTrace();
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,8)==0&&!pos&&d.RetainedDownAction==7);
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0&&d.RetainedPowerPhase==0&&d.RetainedDownAction==7);
 CHECK(!strcmp(trace,"scdvbtpigwh"));CHECK(!d.SourceVisible);
 CHECK(d.Modeset.Aux0.RestoreFailure==BC250_DISP_STATUS_DEVICE);
 setup(&d);CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,7)==0);resetTrace();failAt='g';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==-9&&d.RetainedPowerPhase==4);CHECK(!strchr(trace,'w')&&!strchr(trace,'h'));resetTrace();CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==STATUS_INVALID_DEVICE_STATE&&!pos);
 // BD-293: a way down in FAILED is refused too, and stops the owner that the D0 gave to the CPU surface.
 resetTrace();CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,7)==STATUS_INVALID_DEVICE_STATE&&!strcmp(trace,"S")&&d.RetainedPowerPhase==BC250_POWER_FAILED);
 setup(&d);CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,7)==0);resetTrace();postMismatch=1;CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==STATUS_GRAPHICS_INVALID_VIDPN&&!strchr(trace,'t'));
 setup(&d);CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,7)==0);resetTrace();failAt='v';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==-9&&d.RetainedPowerPhase==4);
 CHECK(!strchr(trace,'b')&&!strchr(trace,'t')&&!strchr(trace,'w')&&!strchr(trace,'h'));
 // BD-341: a start without a firmware display has no inherited mode to compare, validate or blank at D0. A changed
 // or failed POST answer is logged only; every engine comes back.
 setup(&d);d.DisplayStart=BC250_DISPLAY_START_NO_POST;memset(&d.Post,0,sizeof(d.Post));CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,7)==0);resetTrace();postMismatch=1;
 outputCalls=outputAfterReady=0;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0&&d.RetainedPowerPhase==0);
 CHECK(strchr(trace,'d')&&!strchr(trace,'v')&&!strchr(trace,'b')&&strchr(trace,'t')&&strchr(trace,'h'));
 /* BD-343: the resume sets the output state again from the reported child, after the witness was reset. */
 CHECK(outputCalls==1&&outputAfterReady&&outputStart==BC250_DISPLAY_START_NO_POST&&!outputConnected);
 setup(&d);d.DisplayStart=BC250_DISPLAY_START_NO_POST;memset(&d.Post,0,sizeof(d.Post));CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,7)==0);resetTrace();failAt='d';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0&&d.RetainedPowerPhase==0&&!strchr(trace,'v')&&!strchr(trace,'b'));
 CHECK(!strchr(trace,'k')&&d.FirmwarePipesHeld==0);
 // BD-341: the firmware lit a pipe while the GPU was in D3 (hibernation or fast startup, monitor now on). It scans out
 // of memory that this start gave away, so it goes black before any engine resumes, the hold is counted, the POST
 // answer is not adopted (no compare, no validate, Post stays zero) and every engine comes back.
 setup(&d);d.DisplayStart=BC250_DISPLAY_START_NO_POST;memset(&d.Post,0,sizeof(d.Post));CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,7)==0);resetTrace();
 d0PostSet=1;d0Post.Width=1920;d0Post.Height=1080;d0Post.Pitch=7680;d0Post.PhysicAddress.QuadPart=0x8000000000ll;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0&&d.RetainedPowerPhase==0&&d.FirmwarePipesHeld==1);
 CHECK(strchr(trace,'k')&&strchr(trace,'k')<strchr(trace,'t')&&strchr(trace,'k')<strchr(trace,'w')&&!strchr(trace,'v')&&!strchr(trace,'b'));
 CHECK(d.Post.Width==0&&d.Post.PhysicAddress.QuadPart==0&&!d.SourceVisible);
 // A failed blank is logged; the D0 still succeeds, the count still says that a firmware display was found.
 setup(&d);d.DisplayStart=BC250_DISPLAY_START_NO_POST;memset(&d.Post,0,sizeof(d.Post));CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,7)==0);resetTrace();
 d0PostSet=1;d0Post.Width=1920;d0Post.Height=1080;d0Post.Pitch=7680;d0Post.PhysicAddress.QuadPart=0x8000000000ll;failAt='k';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0&&d.RetainedPowerPhase==0&&d.FirmwarePipesHeld==1&&strchr(trace,'h'));
 // Runtime geometry bypasses all inherited POST acquisition/scaler paths.
 setup(&d);d.Connector.Enabled=1;d.RuntimeDisplayChanged=1;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,7)==0);resetTrace();postMismatch=1;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0);
 CHECK(!strcmp(trace,"scdrbtpigwhn"));
 // Sink change before first runtime commit also forbids stale POST replay.
 setup(&d);d.Connector.Enabled=1;d.Connector.Pending=1;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,7)==0);resetTrace();
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0 && !strchr(trace,'v') && strchr(trace,'b'));
 setup(&d);d.Connector.Enabled=1;d.Connector.Pending=1;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,7)==0);resetTrace();failAt='b';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==-9 && d.RetainedPowerPhase==4);
 CHECK(!strchr(trace,'t') && !strchr(trace,'w') && !strchr(trace,'n'));
 // BD-188: a refused POST ownership at D0 no longer keeps the engines down on the connector path. The sink is
 // restored or found again (r), the output is black (b), and every engine comes back (t p i g w h n).
 setup(&d);d.Connector.Enabled=1;d.RuntimeDisplayChanged=1;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,7)==0);resetTrace();failAt='d';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0 && d.RetainedPowerPhase==0);
 CHECK(!strcmp(trace,"scdrbtpigwhn") && d.Connector.Pending==1 && !d.ModeActive);
 setup(&d);d.Connector.Enabled=1;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,7)==0);resetTrace();failAt='d';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0 && d.RetainedPowerPhase==0);
 CHECK(!strchr(trace,'v') && strstr(trace,"drb")!=NULL && strchr(trace,'w') && d.Connector.Pending==1);
 // The static inherited path cannot find a sink again: there a refused POST answer still refuses the D0.
 setup(&d);CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,7)==0);resetTrace();failAt='d';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==-9 && d.RetainedPowerPhase==4 && !strchr(trace,'t'));
 resetTrace();CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==STATUS_INVALID_DEVICE_STATE && !pos);
 setup(&d);d.Connector.Enabled=1;d.RuntimeDisplayChanged=1;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,7)==0);resetTrace();failAt='r';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==-9 && d.RetainedPowerPhase==4);
 CHECK(!strchr(trace,'t') && !strchr(trace,'n'));
 setup(&d);d.Connector.Enabled=1;d.RuntimeDisplayChanged=1;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,7)==0);resetTrace();failAt='n';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==-9 && d.RetainedPowerPhase==4);
 CHECK(strstr(trace,"nHS")!=NULL);
 // BD-188, lab 2026-10-19: a failed display step on the way down must not skip the save of the engines. Before the
 // fix Bc250SetPowerState returned after ConnectorSuspend failed, the phase stayed 0, and the D0 after the
 // hibernation restored nothing, so the first paging job went to an SDMA engine without firmware.
 setup(&d);d.Connector.Enabled=1;
 CHECK(PowerAdapterDown(&d,PowerDeviceD3,3)==0 && d.RetainedPowerPhase==2 && d.RetainedDownAction==3);
 CHECK(!strcmp(trace,"KCLMHSWIGPT"));
 setup(&d);d.Connector.Enabled=1;failAt='C';
 CHECK(PowerAdapterDown(&d,PowerDeviceD3,3)==0 && d.RetainedPowerPhase==2);
 CHECK(!strcmp(trace,"KCLMHSWIGPT"));resetTrace();
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0 && d.RetainedPowerPhase==0);
 CHECK(!strcmp(trace,"scdrvbtpigwhn"));
 // The HDMI link restore of the static path: the same rule, and the modes still take their D3 state.
 setup(&d);failAt='L';
 CHECK(PowerAdapterDown(&d,PowerDeviceD3,3)==0 && d.RetainedPowerPhase==2 && !strcmp(trace,"KLMHSWIGPT"));
 // A runtime mode has no inherited link or native shape to restore.
 setup(&d);d.Connector.Enabled=1;d.RuntimeDisplayChanged=1;
 CHECK(PowerAdapterDown(&d,PowerDeviceD3,3)==0 && !strcmp(trace,"KCHSWIGPT"));
 // An engine failure on the way down is still the answer of the call. BD-188 D-2: the power goes (D3), so the later
 // steps still run and the phase is SUSPENDED_UNSAVED; a device without a witness has no proof at D0, so FAILED.
 setup(&d);d.Connector.Enabled=1;failAt='G';
 CHECK(PowerAdapterDown(&d,PowerDeviceD3,3)==-9 && d.RetainedPowerPhase==BC250_POWER_SUSPENDED_UNSAVED);
 CHECK(!strcmp(trace,"KCLMHSWIGPT") && d.RetainedDownFailed==0x4);resetTrace();
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==STATUS_DEVICE_HARDWARE_ERROR && d.RetainedPowerPhase==4);
 CHECK(!strcmp(trace,"HS"));resetTrace();
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==STATUS_INVALID_DEVICE_STATE && !pos);
 // No report memory on the way down (BD-188 D-2): step 4 alone fails. At a hibernate the other steps still run, the
 // phase is SUSPENDED_UNSAVED with the witness armed, and after a power loss the D0 restores in full.
 setup(&d);d.PowerWitness=BC250_POWER_WITNESS_GC_SCRATCH_REG1;allocFail=1;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,3)==STATUS_INSUFFICIENT_RESOURCES&&d.RetainedPowerPhase==BC250_POWER_SUSPENDED_UNSAVED);
 CHECK(!strcmp(trace,"HSWIGTAQ")&&d.RetainedDownFailed==0x8&&d.PowerWitnessArmed);allocFail=0;resetTrace();witnessReg=0;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0&&d.RetainedPowerPhase==0&&!strcmp(trace,"Qyxzuscdvbtpigwh"));
 // Where the power can stay (D1 without a sleep action) it is FAILED at step 4, as at every other step.
 setup(&d);allocFail=1;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD1,0)==STATUS_INSUFFICIENT_RESOURCES&&d.RetainedPowerPhase==4);
 CHECK(!strcmp(trace,"HSWIGHS"));allocFail=0;resetTrace();
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==STATUS_INVALID_DEVICE_STATE&&!pos);
 // A D0 without report memory changes nothing.
 setup(&d);CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,3)==0);resetTrace();allocFail=1;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==STATUS_INSUFFICIENT_RESOURCES&&d.RetainedPowerPhase==2&&!pos);allocFail=0;
 // ---- BD-188 D-2 ------------------------------------------
 // A saved way down to D3 arms the witness as its last act and the D0 only logs it (lab row A3): power kept here.
 setup(&d);d.PowerWitness=BC250_POWER_WITNESS_GC_SCRATCH_REG1;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,3)==0&&d.RetainedPowerPhase==2&&d.PowerWitnessArmed);
 CHECK(!strcmp(trace,"HSWIGPTAQ")&&witnessReg==BC250_POWER_WITNESS_PATTERN);resetTrace();
 d.Modeset.Aux0.RestoreFailure=BC250_DISP_STATUS_DEVICE;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0&&d.RetainedPowerPhase==0&&!d.PowerWitnessArmed);
 CHECK(!strcmp(trace,"QAscdvbtpigwh")&&witnessReg==0);
 CHECK(d.Modeset.Aux0.RestoreFailure==BC250_DISP_STATUS_DEVICE);
 // The same with the power lost: read 0, nothing written, the normal restore.
 setup(&d);d.PowerWitness=BC250_POWER_WITNESS_GC_SCRATCH_REG1;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,3)==0);resetTrace();witnessReg=0;
 d.Modeset.Aux0.RestoreFailure=BC250_DISP_STATUS_DEVICE;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0&&!strcmp(trace,"Qscdvbtpigwh"));
 CHECK(!d.Modeset.Aux0.RestoreFailure && d.Modeset.Aux0.Generation==1);
 // Power kept: step 1 fails at a hibernate, the forced pause and the later steps run, the witness reads the pattern
 // at D0: FAILED, and no block took the power-lost state and no restore step ran.
 setup(&d);d.PowerWitness=BC250_POWER_WITNESS_GC_SCRATCH_REG1;failAt='W';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,3)==-9&&d.RetainedPowerPhase==BC250_POWER_SUSPENDED_UNSAVED);
 CHECK(!strcmp(trace,"HSWXIGPTAQ")&&d.RetainedDownFailed==0x1&&d.PowerWitnessArmed);resetTrace();
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==STATUS_DEVICE_HARDWARE_ERROR&&d.RetainedPowerPhase==4);
 CHECK(!strcmp(trace,"QAHS"));
 // Power lost after the same way down: every block takes its power-on state, then the full restore in order.
 setup(&d);d.PowerWitness=BC250_POWER_WITNESS_GC_SCRATCH_REG1;failAt='W';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,3)==-9);resetTrace();witnessReg=0;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0&&d.RetainedPowerPhase==0);
 CHECK(!strcmp(trace,"Qyxzuscdvbtpigwh"));
 // A failed GFX halt (step 3) at a known S3 with a D1 target: the same, from the sleep action alone.
 setup(&d);d.PowerWitness=BC250_POWER_WITNESS_GC_SCRATCH_REG1;failAt='G';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD1,BC250_POWER_ACTION_SLEEP)==-9&&d.RetainedDownFailed==0x4);
 CHECK(!strcmp(trace,"HSWIGPTAQ"));resetTrace();witnessReg=0;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0&&!strcmp(trace,"Qyxzuscdvbtpigwh"));
 // A failed restore after a power loss stays FAILED, and a later way down and D0 are refused as before.
 setup(&d);d.PowerWitness=BC250_POWER_WITNESS_GC_SCRATCH_REG1;failAt='W';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,3)==-9);resetTrace();witnessReg=0;failAt='g';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==-9&&d.RetainedPowerPhase==4&&!strchr(trace,'w'));resetTrace();
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,3)==STATUS_INVALID_DEVICE_STATE&&!strcmp(trace,"S"));resetTrace();
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==STATUS_INVALID_DEVICE_STATE&&!pos);
 // No proof: a value that is neither 0 nor the pattern, a refused D0 read, a witness never armed. All FAILED.
 setup(&d);d.PowerWitness=BC250_POWER_WITNESS_GC_SCRATCH_REG1;failAt='W';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,3)==-9);resetTrace();witnessReg=0xFFFFFFFFu;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==STATUS_DEVICE_HARDWARE_ERROR&&!strchr(trace,'x'));
 setup(&d);d.PowerWitness=BC250_POWER_WITNESS_GC_SCRATCH_REG1;failAt='W';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,3)==-9);resetTrace();witnessReg=0;failAt='Q';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==STATUS_DEVICE_HARDWARE_ERROR&&!strchr(trace,'x'));
 setup(&d);d.PowerWitness=BC250_POWER_WITNESS_GC_SCRATCH_REG1;failAt='A';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,3)==0&&!d.PowerWitnessArmed);
 setup(&d);failAt='W';     // no witness on this IP: never armed
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,3)==-9&&!d.PowerWitnessArmed);resetTrace();witnessReg=0;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==STATUS_DEVICE_HARDWARE_ERROR&&!strcmp(trace,"HS"));
 // D1 without a sleep action: today's rule, FAILED at the first failed step, no later step, no forced pause.
 setup(&d);d.PowerWitness=BC250_POWER_WITNESS_GC_SCRATCH_REG1;failAt='W';
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD1,0)==-9&&d.RetainedPowerPhase==4&&!strcmp(trace,"HSWHS"));
 // Passive telemetry-only mode (DpmMode=2, start-latched on Device): D3->D0 resume observes SMU clock ('o')
 // and never calls SmuPrepareClock ('c').
 setup(&d);d.PassiveClock=1;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,3)==0&&d.RetainedPowerPhase==2);resetTrace();
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0&&d.RetainedPowerPhase==0);
 CHECK(!strcmp(trace,"sodvbtpigwh")&&strchr(trace,'c')==NULL);
 // Non-passive start (PassiveClock=0): D3->D0 resume uses SmuPrepareClock ('c') and never SmuObserveClock ('o').
 setup(&d);d.PassiveClock=0;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,3)==0&&d.RetainedPowerPhase==2);resetTrace();
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0&&d.RetainedPowerPhase==0);
 CHECK(!strcmp(trace,"scdvbtpigwh")&&strchr(trace,'o')==NULL);
 // The S3 work, row 12: one log line of the resume names the system power action and the witness verdict
 // together, so a log of a sleep reads apart from a log of a hibernation. The action comes from the way down
 // (RetainedDownAction), because the action of the D0 IRP is not authoritative.
 // A sleep whose power went: action 2, verdict 1.
 setup(&d);d.PowerWitness=BC250_POWER_WITNESS_GC_SCRATCH_REG1;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,(POWER_ACTION)BC250_POWER_ACTION_SLEEP)==0&&d.RetainedPowerPhase==2);
 CHECK(d.PowerWitnessArmed&&witnessReg==BC250_POWER_WITNESS_PATTERN);
 resetTrace();resetLog();witnessReg=0;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0&&d.RetainedPowerPhase==0);
 CHECK(oneLineHas("action 2 (sleep)","witness 1 (power lost)"));
 // A hibernation whose power was kept: action 3, verdict 2. The same line, with the other two words.
 setup(&d);d.PowerWitness=BC250_POWER_WITNESS_GC_SCRATCH_REG1;witnessReg=0;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,(POWER_ACTION)BC250_POWER_ACTION_HIBERNATE)==0);
 resetTrace();resetLog();
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0&&d.RetainedPowerPhase==0);
 CHECK(oneLineHas("action 3 (hibernate)","witness 2 (power kept)"));
 // A way down with no witness register at all: the line still names the action, and the verdict is "no proof".
 setup(&d);
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,(POWER_ACTION)BC250_POWER_ACTION_SLEEP)==0&&!d.PowerWitnessArmed);
 resetTrace();resetLog();
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0&&d.RetainedPowerPhase==0);
 CHECK(oneLineHas("action 2 (sleep)","witness 0 (no proof)"));
 // A D1 without a sleep action: the action is named as neither of the two.
 setup(&d);
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD1,0)==0&&d.RetainedPowerPhase==2);
 resetTrace();resetLog();
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==0&&d.RetainedPowerPhase==0);
 CHECK(oneLineHas("action 0 (another action)","witness 0 (no proof)"));
 {
    int state;
    for (state=PowerDeviceD1;state<PowerDeviceD3;state++) {
        setup(&d);
        d.Modeset.Aux0.RestoreFailure=BC250_DISP_STATUS_DEVICE;
        CHECK(!GpuSetPowerRetained(&d,state,0));
        CHECK(!GpuSetPowerRetained(&d,PowerDeviceD0,0));
        CHECK(d.Modeset.Aux0.RestoreFailure==BC250_DISP_STATUS_DEVICE);
    }
 }
 // Multi-GPU guards: Phoenix (GC 11.0.1) and NULL profile fail closed without touching DCN 2.01, bridge, or Cyan Skillfish engines.
 setup(&d);d.Profile=&g_phoenixProfile;d.DisplayBackend=BC250_DISPLAY_BACKEND_NONE;d.Smu.BoardAllowed=FALSE;d.Connector.Enabled=1;
 CHECK(PowerAdapterDown(&d,PowerDeviceD3,3)==STATUS_NOT_SUPPORTED&&pos==0&&d.RetainedPowerPhase==BC250_POWER_ACTIVE);
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD3,3)==STATUS_NOT_SUPPORTED&&pos==0&&d.RetainedPowerPhase==BC250_POWER_ACTIVE);
 d.RetainedPowerPhase=BC250_POWER_SUSPENDED;
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==STATUS_NOT_SUPPORTED&&pos==0&&d.RetainedPowerPhase==BC250_POWER_SUSPENDED);
 // Even if DisplayBackend were DCN 2.01 and an external bridge were bound, non-GC-10.1.3 or NULL profile must not touch display or bridge.
 setup(&d);d.Profile=&g_phoenixProfile;d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;d.DisplayBridgeOps=&g_bridgeOps;d.DisplayBridgeContext=&d;
 CHECK(PowerAdapterDown(&d,PowerDeviceD3,3)==STATUS_NOT_SUPPORTED&&pos==0&&d.RetainedPowerPhase==BC250_POWER_ACTIVE);
 setup(&d);d.Profile=NULL;d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;d.DisplayBridgeOps=&g_bridgeOps;d.DisplayBridgeContext=&d;
 CHECK(PowerAdapterDown(&d,PowerDeviceD3,3)==STATUS_NOT_SUPPORTED&&pos==0&&d.RetainedPowerPhase==BC250_POWER_ACTIVE);
 CHECK(PowerAdapterDown(NULL,PowerDeviceD3,3)==STATUS_INVALID_DEVICE_STATE&&pos==0);
 // Oberon external bridge (GC 10.1.3 + DCN 2.01 + DisplayBridgeOps): symmetric Suspend ('B') on D3 and Resume ('E') on D0.
 setup(&d);d.DisplayBridgeOps=&g_bridgeOps;d.DisplayBridgeContext=&d;
 CHECK(PowerAdapterDown(&d,PowerDeviceD3,3)==STATUS_SUCCESS&&!strcmp(trace,"KLMBHSWIGPT"));resetTrace();
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==STATUS_SUCCESS&&!strcmp(trace,"scdEbtpigwh")&&!d.SourceVisible);
 // Render-only Cyan Skillfish (GC 10.1.3 with DisplayBackend == NONE, realistic ModeActive == 0, bridge & connector defensively set):
 // engines suspend and restore without touching DCN 2.01, external bridge, or ConnectorResumeNotifications.
 setup(&d);d.DisplayBackend=BC250_DISPLAY_BACKEND_NONE;d.DisplayStart=BC250_DISPLAY_START_NO_POST;d.ModeActive=0;d.Connector.Enabled=1;d.DisplayBridgeOps=&g_bridgeOps;d.DisplayBridgeContext=&d;
 CHECK(PowerAdapterDown(&d,PowerDeviceD3,3)==STATUS_SUCCESS&&d.RetainedPowerPhase==BC250_POWER_SUSPENDED);
 CHECK(!strcmp(trace,"HSWIGPT"));resetTrace();
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==STATUS_SUCCESS&&d.RetainedPowerPhase==BC250_POWER_ACTIVE);
 CHECK(!strcmp(trace,"sctpigwh")&&!d.SourceVisible);
 // Non-DCN-2.01 active display backend (DCN 3.1.4) on GC 10.1.3: skips DCN 2.01 on D3 and fails closed on D0 restore.
 setup(&d);d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_3_1_4;
 CHECK(PowerAdapterDown(&d,PowerDeviceD3,3)==STATUS_SUCCESS&&!strcmp(trace,"HSWIGPT"));resetTrace();
 CHECK(GpuSetPowerRetained(&d,PowerDeviceD0,99)==STATUS_NOT_SUPPORTED&&d.RetainedPowerPhase==BC250_POWER_FAILED);
 CHECK(!strcmp(trace,"scHS")&&!strchr(trace,'d')&&!strchr(trace,'b')&&!strchr(trace,'t'));
 // PowerFailedThermal: only runs when BoardAllowed is TRUE and RetainedPowerPhase is FAILED.
 setup(&d);PowerFailedThermal(NULL);CHECK(pos==0&&smuStartCalls==0);
 PowerFailedThermal(&d);CHECK(pos==0&&smuStartCalls==0); // ACTIVE phase -> no-op
 d.RetainedPowerPhase=BC250_POWER_FAILED;d.Smu.BoardAllowed=FALSE;d.Smu.Online=0;resetLog();
 PowerFailedThermal(&d);CHECK(pos==0&&smuStartCalls==0&&logText[0]==0&&!d.Smu.Online);
 d.Smu.BoardAllowed=TRUE;d.Smu.Online=0;
 PowerFailedThermal(&d);CHECK(!strcmp(trace,"sR")&&smuStartCalls==1&&d.Smu.Online);resetTrace();
 PowerFailedThermal(&d);CHECK(!strcmp(trace,"R")&&smuStartCalls==0);
 printf("Power coordinator: %u checks, %u failures\n",checks,failures);return failures?1:0;
}
