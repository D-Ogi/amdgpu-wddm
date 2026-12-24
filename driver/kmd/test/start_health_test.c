/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Actual kernel policy with deterministic registry/lifecycle interleavings.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "bc250kmd_escape.h"
#include "display_start.h"
typedef long LONG,NTSTATUS,LONG32;
typedef long long LONG64,LONGLONG;
typedef unsigned long ULONG;
typedef unsigned long long ULONGLONG;
typedef int BOOLEAN,KIRQL,KMUTEX,KSPIN_LOCK,EX_RUNDOWN_REF;
typedef void* HANDLE;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
typedef union { ULONG Value; struct {ULONG HardwareAccess:1,Unused:2,NoAdapterSynchronization:1;} ; } D3DDDI_ESCAPEFLAGS;
#define TRUE 1
#define FALSE 0
#define Executive 0
#define KernelMode 0
#define PASSIVE_LEVEL 0
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_RETRY ((NTSTATUS)0xC000022D)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000D)
#define STATUS_ACCESS_DENIED ((NTSTATUS)0xC0000022)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3)
#define STATUS_DELETE_PENDING ((NTSTATUS)0xC0000056)
#define STATUS_INVALID_DEVICE_STATE ((NTSTATUS)0xC0000184)
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001)
#define NT_SUCCESS(s) ((s)>=0)
#define GuardLog(...) ((void)0)
#include "start_health_state.inc"
typedef struct {BC250_START_HEALTH_STATE StartHealth;} BC250_DEVICE;
static unsigned checks,failures,spins,mutexes,writes,flushes,closes;
static ULONGLONG clock100ns=10000;
static LONGLONG qpc=100;
static NTSTATUS openStatus,writeStatus,flushStatus;
static int faultDuringFlush;
// BD-120: a node-0 hardware fence timeout and the recovered engine reset that answers it, both while a CONFIRM
// holds Lifecycle and is doing registry I/O - the one interleaving in which a confirmation could certify an
// interval it never measured.
static int recoverDuringFlush;
static BC250_DEVICE* live;
#define CHECK(x) do {++checks;if(!(x)){++failures;printf("FAIL %d: %s\n",__LINE__,#x);}}while(0)
static void KeInitializeMutex(KMUTEX*p,int n){(void)n;*p=0;}
static void KeInitializeSpinLock(KSPIN_LOCK*p){*p=0;}
static void ExInitializeRundownProtection(EX_RUNDOWN_REF*p){*p=0;}
static int KeWaitForSingleObject(KMUTEX*p,int a,int b,int c,void*d){(void)a;(void)b;(void)c;(void)d;CHECK(!*p);*p=1;mutexes++;return 0;}
static void KeReleaseMutex(KMUTEX*p,int a){(void)a;CHECK(*p==1);*p=0;mutexes--;}
static void KeAcquireSpinLock(KSPIN_LOCK*p,KIRQL*i){CHECK(!*p);*p=1;spins++;*i=0;}
static void KeReleaseSpinLock(KSPIN_LOCK*p,KIRQL i){(void)i;CHECK(*p==1);*p=0;spins--;}
static int ExAcquireRundownProtection(EX_RUNDOWN_REF*p){if(*p<0)return 0;(*p)++;return 1;}
static void ExReleaseRundownProtection(EX_RUNDOWN_REF*p){CHECK(*p>0);(*p)--;}
static void ExWaitForRundownProtectionRelease(EX_RUNDOWN_REF*p){CHECK(*p==0);*p=-1;}
static ULONGLONG KeQueryInterruptTime(void){return clock100ns;}
static LARGE_INTEGER KeQueryPerformanceCounter(void*p){LARGE_INTEGER r={0};(void)p;r.QuadPart=qpc;return r;}
static LONGLONG InterlockedCompareExchange64(volatile LONGLONG*p,LONGLONG v,LONGLONG c){LONGLONG old=*p;if(old==c)*p=v;return old;}
void StartHealthFault(BC250_DEVICE*);
void StartHealthFaultPendingReset(BC250_DEVICE*);
void StartHealthCloseKeepPendingReset(BC250_DEVICE*);
void StartHealthOutput(BC250_DEVICE*,ULONG,BOOLEAN);
BC250_START_HEALTH_RECOVERY StartHealthRecovered(BC250_DEVICE*,ULONGLONG*);
static KMUTEX g_GuardBudgetLock;
static int KeGetCurrentIrql(void){return PASSIVE_LEVEL;}
static NTSTATUS OpenParameters(HANDLE*k){*k=(void*)1;return openStatus;}
static NTSTATUS WriteDword(HANDLE k,const unsigned short*n,ULONG v){(void)k;(void)n;CHECK(v==0 && spins==0 && mutexes==2);writes++;return writeStatus;}
static NTSTATUS ZwFlushKey(HANDLE k){(void)k;CHECK(spins==0 && mutexes==2);flushes++;if(faultDuringFlush)StartHealthFault(live);
    // 1 = our latch closed the witness first, 2 = the OS TDR reached ResetEngine first and it was never closed.
    if(recoverDuringFlush==1){ULONGLONG e=0;StartHealthFaultPendingReset(live);
        CHECK(StartHealthRecovered(live,&e)==BC250_START_HEALTH_RECOVERY_REOPENED);}
    if(recoverDuringFlush==2){ULONGLONG e=0;CHECK(StartHealthRecovered(live,&e)==BC250_START_HEALTH_RECOVERY_REARMED);}
    return flushStatus;}
static void ZwClose(HANDLE k){(void)k;closes++;}
#define RtlZeroMemory(p,n) memset((p),0,(n))
// cumode.c: a durable start-health confirmation also confirms a pending 40 CU request, under Lifecycle,
// with no spin lock held (it does registry I/O).
static unsigned cuConfirms;
static NTSTATUS CuModeConfirm(BC250_DEVICE*d,const char*why){(void)d;(void)why;CHECK(spins==0 && mutexes==1);cuConfirms++;return STATUS_SUCCESS;}
// dpm.c: the same for a pending DPM start, right after the CU mode, under the same conditions.
static unsigned dpmConfirms;
static NTSTATUS DpmConfirm(BC250_DEVICE*d,const char*why){(void)d;(void)why;CHECK(spins==0 && mutexes==1);dpmConfirms++;return STATUS_SUCCESS;}
// BD-368: the CPU clock limit, undervolt and core mask (cpu.c).
static unsigned cpuConfirms;
static NTSTATUS CpuConfirm(BC250_DEVICE*d,const char*why){(void)d;(void)why;CHECK(spins==0 && mutexes==1);cpuConfirms++;return STATUS_SUCCESS;}
// BD-343: the curve half of a confirmation without output (dpm.c); its rule is dpm_curve_mark_test.c's.
static unsigned knownCurveConfirms;
static NTSTATUS DpmConfirmKnownCurve(BC250_DEVICE*d,const char*why){(void)d;(void)why;CHECK(spins==0 && mutexes==1);knownCurveConfirms++;return STATUS_SUCCESS;}
// guard.c (BD-090): a durable confirmation marks the boot confirmed in a volatile key, after its flush and under
// Lifecycle, with no spin lock held. Also when a fault during the flush makes the request STATUS_RETRY: the
// interval before it was durably confirmed (start_health.c), so it can outnumber the CU confirmations.
static unsigned bootMarks;
static void GuardStartConfirmed(void){CHECK(spins==0 && mutexes==2 && flushes>0 && writeStatus==0 && flushStatus==0);bootMarks++;}
// wddm.c (QUIET, 0.7.216.104): the last primary generation whose programming succeeded, read under the witness's
// spin lock. wddmPresent 0 is no WDDM state, or a writer between Begin and End: FALSE, never quiet. Every case
// before the QUIET ones runs with it 0, so their flag words are the ones they always were.
static int wddmPresent;static ULONG wddmProgrammed;
static BOOLEAN WddmPrimaryProgrammed(const BC250_DEVICE*d,ULONG*s){(void)d;CHECK(spins==1);*s=wddmPresent?wddmProgrammed:0;return wddmPresent;}
#include "confirm_actual.inc"
#include "start_health_actual.inc"
static BC250_ESCAPE_START_HEALTH query(BC250_DEVICE*d,int confirm)
{
    BC250_ESCAPE_START_HEALTH r={0};
    r.Magic=BC250_ESCAPE_MAGIC;r.Command=BC250_ESCAPE_RUN_START_HEALTH;r.AbiVersion=1;r.Op=(ULONG)confirm;
    r.ExpectedGeneration=d->StartHealth.Generation;r.ExpectedEpoch=d->StartHealth.Epoch;
    // 8 = NoAdapterSynchronization, which both operations take from 0.7.213.
    StartHealthRequest(d,&r,TRUE,8);return r;
}
// Was this flag word admitted at all, or refused at the gate before anything was touched? A gate refusal is the
// only one that leaves REFUSED with STATUS_INVALID_PARAMETER on an otherwise well-formed request.
static int admitted(BC250_DEVICE*d,ULONG op,ULONG flags)
{
    BC250_ESCAPE_START_HEALTH r={0};
    r.Magic=BC250_ESCAPE_MAGIC;r.Command=BC250_ESCAPE_RUN_START_HEALTH;r.AbiVersion=1;r.Op=op;
    r.ExpectedGeneration=d->StartHealth.Generation;r.ExpectedEpoch=d->StartHealth.Epoch;
    StartHealthRequest(d,&r,TRUE,flags);
    return !(r.Status==BC250_ESCAPE_STATUS_REFUSED && r.NtStatus==(ULONG)STATUS_INVALID_PARAMETER);
}
static void ready(BC250_DEVICE*d)
{
    StartHealthBegin(d,TRUE);StartHealthReady(d,TRUE);
    StartHealthEnter(d);StartHealthDisplayLocked(d,TRUE,TRUE);StartHealthLeave(d);
}
static void advance(unsigned ms){clock100ns+=(ULONGLONG)ms*10000;}
static void healthy(BC250_DEVICE*d)
{
    unsigned i;ready(d);
    for(i=1;i<=12;i++){advance(5000);StartHealthCompleted(d,2*i);}
}
int main(void)
{
    // Every flag word this gate is asked about: the two it admits, their union, the bits of the other escapes
    // and nothing at all.
    static const ULONG words[]={0,1,2,3,4,8,9,10,12,16,24};
    BC250_DEVICE d={0};BC250_ESCAPE_START_HEALTH r;ULONGLONG generation,epoch,count,witness;unsigned old,i,cu0,dpm0,cpu0,known0;
    live=&d;StartHealthInitialize(&d);CHECK(sizeof(r)==96);
    r=query(&d,0);CHECK(!(r.Flags&BC250_START_HEALTH_READY));
    healthy(&d);r=query(&d,0);CHECK(r.Flags==7 && r.Completed==12 && r.ReadyAgeMs==60000 && r.LastCompletionAgeMs==0);
    r=query(&d,1);CHECK(r.Status==0 && r.Flags==15 && writes==1 && flushes==1 && cuConfirms==1 && dpmConfirms==1 && cpuConfirms==1);
    CHECK(StartHealthIsReady(&d,&generation) && generation==d.StartHealth.Generation);
    // BD-098: a mode set and a visibility change advance the epoch, and the confirmed start stays confirmed.
    epoch=d.StartHealth.Epoch;old=writes;
    StartHealthEnter(&d);StartHealthDisplayLocked(&d,TRUE,FALSE);StartHealthLeave(&d);
    r=query(&d,0);CHECK(d.StartHealth.Epoch>epoch && (r.Flags&BC250_START_HEALTH_CONFIRMED) && !(r.Flags&BC250_START_HEALTH_VISIBLE));
    StartHealthEnter(&d);StartHealthDisplayLocked(&d,TRUE,TRUE);StartHealthVisibilityLocked(&d,FALSE);StartHealthVisibilityLocked(&d,TRUE);StartHealthLeave(&d);
    r=query(&d,0);CHECK(r.Flags==15 && writes==old);
    StartHealthCompleted(&d,24); // the primary of the new interval, repeated below
    // Unchanged visibility and one repeated primary cannot manufacture progress.
    epoch=d.StartHealth.Epoch;count=d.StartHealth.Completed;
    StartHealthEnter(&d);StartHealthDisplayLocked(&d,TRUE,TRUE);StartHealthLeave(&d);
    StartHealthCompleted(&d,24);CHECK(d.StartHealth.Epoch==epoch && d.StartHealth.Completed==count);
    advance(15001);r=query(&d,1);CHECK(r.NtStatus==(ULONG)STATUS_DEVICE_NOT_READY && writes==1 && cuConfirms==1);
    CHECK(!StartHealthIsReady(&d,&generation)); // stale completions: not the milestone either
    ready(&d);advance(60000);r=query(&d,1);CHECK(r.NtStatus==(ULONG)STATUS_DEVICE_NOT_READY); // no completed primary
    ready(&d);advance(59999);StartHealthCompleted(&d,2);r=query(&d,1);CHECK(r.NtStatus==(ULONG)STATUS_DEVICE_NOT_READY);
    advance(1);r=query(&d,1);CHECK(r.Status==0);
    generation=d.StartHealth.Generation;StartHealthBegin(&d,TRUE);CHECK(d.StartHealth.Generation>generation); // same mocked QPC
    healthy(&d);r=query(&d,0);r.Op=1;r.ExpectedGeneration--;old=writes;StartHealthRequest(&d,&r,TRUE,1);CHECK(r.NtStatus==(ULONG)STATUS_RETRY && writes==old);
    healthy(&d);StartHealthClose(&d);r=query(&d,1);CHECK(!(r.Flags&2) && r.Status==2); // stop/power closes before teardown
    StartHealthReady(&d,TRUE);r=query(&d,0);CHECK(!(r.Flags&2)); // D0 cannot reopen
    healthy(&d);epoch=d.StartHealth.Epoch;StartHealthEnter(&d);StartHealthDisplayLocked(&d,FALSE,TRUE);StartHealthLeave(&d);CHECK(d.StartHealth.Epoch>epoch);r=query(&d,1);CHECK(r.Status==2);
    healthy(&d);StartHealthEnter(&d);StartHealthDisplayLocked(&d,TRUE,FALSE);StartHealthVisibilityLocked(&d,TRUE);StartHealthLeave(&d);
    r=query(&d,1);CHECK(!(r.Flags&4) && r.Status==2); // visibility cannot undo path power-off
    healthy(&d);openStatus=STATUS_ACCESS_DENIED;old=writes;r=query(&d,1);CHECK(r.NtStatus==(ULONG)openStatus && writes==old && !(r.Flags&8));openStatus=0;
    healthy(&d);writeStatus=STATUS_ACCESS_DENIED;old=flushes;r=query(&d,1);CHECK(r.NtStatus==(ULONG)writeStatus && flushes==old && !(r.Flags&8));writeStatus=0;
    old=cuConfirms;healthy(&d);flushStatus=STATUS_UNSUCCESSFUL;r=query(&d,1);CHECK(r.NtStatus==(ULONG)flushStatus && !(r.Flags&8) && cuConfirms==old && dpmConfirms==old && cpuConfirms==old);flushStatus=0;
    healthy(&d);epoch=d.StartHealth.Epoch;faultDuringFlush=1;old=writes;r=query(&d,1);faultDuringFlush=0;
    CHECK(r.NtStatus==(ULONG)STATUS_RETRY && r.Epoch!=epoch && !(r.Flags&(2|8)) && writes==old+1);
    CHECK(d.StartHealth.ConfirmedEpoch==epoch); // old interval only, no compensating counter rewrite
    healthy(&d);r=query(&d,0);r.Op=1;old=writes;StartHealthRequest(&d,&r,FALSE,1);CHECK(r.Status==3 && writes==old);
    r=query(&d,0);r.Op=1;StartHealthRequest(&d,&r,TRUE,9);CHECK(r.NtStatus==(ULONG)STATUS_INVALID_PARAMETER && writes==old);
    r=query(&d,0);r.AbiVersion=2;StartHealthRequest(&d,&r,TRUE,8);CHECK(r.Status==2);
    healthy(&d);r=query(&d,1);CHECK(r.Flags==15);
    // BD-098: a close after a mode set takes CONFIRMED away, although the generation was confirmed.
    StartHealthEnter(&d);StartHealthDisplayLocked(&d,TRUE,FALSE);StartHealthDisplayLocked(&d,TRUE,TRUE);StartHealthLeave(&d);
    StartHealthClose(&d);r=query(&d,0);CHECK(!(r.Flags&BC250_START_HEALTH_CONFIRMED) && !(r.Flags&BC250_START_HEALTH_READY));
    healthy(&d);r=query(&d,1);CHECK(r.Flags==15);
    generation=d.StartHealth.Generation;epoch=d.StartHealth.Epoch;old=writes;
    StartHealthClose(&d);StartHealthResumeReady(&d,TRUE);r=query(&d,0);
    CHECK(r.Generation==generation && r.Epoch>epoch && r.Flags==3 && !r.Completed && writes==old);
    advance(60001);StartHealthCompleted(&d,2);r=query(&d,1);
    CHECK(r.Status==2 && !r.Completed && writes==old); // old progress/hidden time cannot confirm resume
    StartHealthEnter(&d);StartHealthVisibilityLocked(&d,TRUE);StartHealthLeave(&d);
    advance(60000);StartHealthCompleted(&d,2);r=query(&d,1);
    CHECK(r.Status==0 && r.Flags==15 && r.Generation==generation && writes==old+1);
    // The flag contract of BC250_ESCAPE_RUN_START_HEALTH, both operations, admitted and refused (0.7.213): READ
    // takes NoAdapterSynchronization=1 alone; CONFIRM takes that, and for one release the HardwareAccess=1 word
    // the tools sent up to 0.7.212. No other word reaches the snapshot, the mutex or the registry.
    for(i=0;i<sizeof(words)/sizeof(words[0]);i++){
        healthy(&d);CHECK(admitted(&d,BC250_START_HEALTH_READ,words[i])==(words[i]==8));
        healthy(&d);CHECK(admitted(&d,BC250_START_HEALTH_CONFIRM,words[i])==(words[i]==8||words[i]==1));
    }
    old=writes;healthy(&d);CHECK(!admitted(&d,BC250_START_HEALTH_CONFIRM,9) && writes==old);
    // The old flag word end to end, not only past the gate: a CONFIRM from a tool of 0.7.212 or older must still
    // confirm the start. That is the ordinary state of an upgrade - the installer copies this release's tools and
    // defers the device restart, so the logon task, the overlay and the control application all talk to the loaded
    // old driver until the next start - and a confirmation that stops at the gate costs the CU mode and the DPM
    // request, which is 24 CU and the floor clock at the next start (C57).
    healthy(&d);old=writes;cu0=cuConfirms;dpm0=dpmConfirms;cpu0=cpuConfirms;
    r=query(&d,0);r.Op=BC250_START_HEALTH_CONFIRM;StartHealthRequest(&d,&r,TRUE,1);
    CHECK(r.Status==BC250_ESCAPE_STATUS_DONE && r.NtStatus==(ULONG)STATUS_SUCCESS &&
          (r.Flags&BC250_START_HEALTH_CONFIRMED) && r.Flags==15 &&
          writes==old+1 && cuConfirms==cu0+1 && dpmConfirms==dpm0+1 && cpuConfirms==cpu0+1);
    // And the administrator check comes before any of that, on the old word as on the new one.
    healthy(&d);old=writes;cu0=cuConfirms;dpm0=dpmConfirms;cpu0=cpuConfirms;
    r=query(&d,0);r.Op=BC250_START_HEALTH_CONFIRM;StartHealthRequest(&d,&r,FALSE,1);
    CHECK(r.Status==BC250_ESCAPE_STATUS_NOT_ADMIN && r.NtStatus==(ULONG)STATUS_ACCESS_DENIED &&
          !(r.Flags&BC250_START_HEALTH_CONFIRMED) &&
          writes==old && cuConfirms==cu0 && dpmConfirms==dpm0 && cpuConfirms==cpu0);
    healthy(&d);generation=d.StartHealth.Generation;epoch=d.StartHealth.Epoch;
    StartHealthStop(&d,&r);CHECK(r.Flags==7 && r.Generation==generation && r.Epoch==epoch);
    CHECK(d.StartHealth.Closed && !d.StartHealth.Engines && d.StartHealth.Epoch>epoch);
    r=query(&d,1);CHECK(r.Status==BC250_ESCAPE_STATUS_REFUSED);
    healthy(&d);r=query(&d,1);CHECK(r.Flags==15);
    StartHealthStop(&d,&r);CHECK(r.Flags==15 && d.StartHealth.Closed);
    StartHealthBegin(&d,TRUE);StartHealthStop(&d,&r);CHECK(!(r.Flags&8));
    // BD-120 requirement 1: the witness re-arms after a RECOVERED engine reset. On the lab (tester.27, KMD
    // 0.7.216.28) the node-0 hardware fence timeout closed it, "ResetEngine node 0: SOFT RECOVERED" reopened the
    // node, and the witness stayed at flags=1, epoch 14, completed 0, ready_ms 0 for the rest of the boot while
    // the desktop kept flipping in hardware. The two acts below are what wddm.c calls at those two moments.
    healthy(&d);r=query(&d,1);CHECK(r.Flags==15 && r.Status==0);
    generation=d.StartHealth.Generation;epoch=d.StartHealth.Epoch;old=writes;cu0=cuConfirms;dpm0=dpmConfirms;cpu0=cpuConfirms;
    StartHealthFaultPendingReset(&d);           // WddmLatchSubmitTimeoutLocked: the hardware fence timed out
    r=query(&d,0);
    CHECK(r.Flags==BC250_START_HEALTH_FULL && r.Epoch>epoch && !r.Completed && !r.ReadyAgeMs); // the lab's flags=1
    epoch=d.StartHealth.Epoch;
    // The recovered ResetEngine, under wddm->Lock
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_REOPENED && witness>epoch);
    r=query(&d,0);
    CHECK(r.Flags==15 && r.Epoch==witness && r.Generation==generation && !r.Completed && !r.ReadyAgeMs);
    CHECK(!StartHealthIsReady(&d,&generation)); // re-armed is not confirmed-ready: the age and a completion first
    advance((unsigned)BC250_START_HEALTH_MIN_MS-1);StartHealthCompleted(&d,2);r=query(&d,1);
    CHECK(r.Completed==1 && r.NtStatus==(ULONG)STATUS_DEVICE_NOT_READY && writes==old); // completions count again
    advance(1);r=query(&d,1);CHECK(r.Status==0 && r.Flags==15 && r.ReadyAgeMs==BC250_START_HEALTH_MIN_MS && writes==old+1);
    // The desktop confirms again without a restart, and the boot guard is cleared, but the CU-mode and DPM
    // request of a start that needed a GPU reset stay pending: the clock, the voltage or the CU count that hung
    // node 0 must not become the next boot's default. StartHealthIsReady, which is the milestone those two
    // escapes of their own read, says the same. Before the re-arm existed the closed witness did this by itself.
    CHECK(cuConfirms==cu0 && dpmConfirms==dpm0 && cpuConfirms==cpu0 && !StartHealthIsReady(&d,&generation));
    healthy(&d);r=query(&d,1);                  // the next device start confirms all three again
    CHECK(r.Status==0 && cuConfirms==cu0+1 && dpmConfirms==dpm0+1 && cpuConfirms==cpu0+1 && StartHealthIsReady(&d,&generation));
    // A resume invalidates the pre-sleep witness but does not make that request safe; only a new start does.
    generation=d.StartHealth.Generation;cu0=cuConfirms;dpm0=dpmConfirms;cpu0=cpuConfirms;old=writes;
    StartHealthFaultPendingReset(&d);
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_REOPENED);
    StartHealthResumeReady(&d,TRUE);StartHealthEnter(&d);StartHealthVisibilityLocked(&d,TRUE);StartHealthLeave(&d);
    advance(60000);StartHealthCompleted(&d,2);r=query(&d,1);
    CHECK(r.Status==0 && r.Flags==15 && r.Generation==generation && writes==old+1);
    CHECK(cuConfirms==cu0 && dpmConfirms==dpm0 && cpuConfirms==cpu0);
    // The mark is taken over an open witness with its engines up, and nowhere else. A startup engine failure
    // (pnp.c: StartHealthReady with GfxStartupResources FALSE) is sticky for the whole start, so a reset that
    // recovers node 0 afterwards must leave the witness at FULL alone, exactly as it was before this change.
    StartHealthBegin(&d,TRUE);StartHealthReady(&d,FALSE);
    StartHealthEnter(&d);StartHealthDisplayLocked(&d,TRUE,TRUE);StartHealthLeave(&d);
    StartHealthFaultPendingReset(&d);
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_STICKY);
    r=query(&d,0);CHECK(r.Flags==BC250_START_HEALTH_FULL);
    // BD-120 requirement 3: every fault that is not this reset's own close stays sticky, in either order, and
    // the reset reopens nothing. A dispatch failure (WddmFailSubmission), a paging failure, a stop, a power
    // transition, a remove and a refused reset of node 0 all arrive as StartHealthFault or StartHealthClose.
    healthy(&d);StartHealthFault(&d);
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_STICKY);
    r=query(&d,0);CHECK(r.Flags==BC250_START_HEALTH_FULL);
    healthy(&d);StartHealthFaultPendingReset(&d);StartHealthFault(&d);
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_STICKY);
    r=query(&d,0);CHECK(!(r.Flags&BC250_START_HEALTH_READY));
    healthy(&d);StartHealthFault(&d);StartHealthFaultPendingReset(&d);
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_STICKY);
    r=query(&d,0);CHECK(!(r.Flags&BC250_START_HEALTH_READY));
    healthy(&d);StartHealthClose(&d);epoch=d.StartHealth.Epoch;        // a node-0 refusal moves nothing
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_STICKY &&
          witness==epoch && d.StartHealth.Epoch==epoch);
    // BD-120 requirement 2 in its one awkward ordering: a ResetEngine refusal on node 1 closes the witness, as
    // every refusal always did, but node 1 is never soft-recovered by policy, so its refusal says nothing about
    // node 0 and must leave the answer node 0's own reset still owes. Such a close never creates a mark either.
    healthy(&d);StartHealthFaultPendingReset(&d);StartHealthCloseKeepPendingReset(&d);
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_REOPENED);
    r=query(&d,0);CHECK(r.Flags&BC250_START_HEALTH_READY);
    healthy(&d);StartHealthCloseKeepPendingReset(&d);
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_STICKY);
    r=query(&d,0);CHECK(r.Flags==BC250_START_HEALTH_FULL);
    // TDR recovery S1, the tester.34 lab sequence S1-C, in the order wddm.c makes the calls: the OS TDR finds
    // the witness open (BD-152), ResetEngine refuses node 1 twice (the keep-mark close), ResetFromTimeout
    // closes for its duration (WddmAdapterReset step 1) and proves every engine idle, and RestartFromTimeout
    // reopens node 0 (WddmAdapterRestart). The lab saw "stays closed after the adapter reset (epoch 14)".
    healthy(&d);epoch=d.StartHealth.Epoch;
    StartHealthCloseKeepPendingReset(&d);StartHealthCloseKeepPendingReset(&d);
    r=query(&d,0);CHECK(r.Flags==BC250_START_HEALTH_FULL && r.Epoch>epoch);
    StartHealthFaultPendingReset(&d);CHECK(d.StartHealth.PendingReset);
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_REOPENED && witness>epoch);
    r=query(&d,0);CHECK(r.Flags==BC250_START_HEALTH_REQUIRED && r.Epoch==witness && !r.Completed);
    // The S1-E sequence after it: an idle node-0 engine reset that recovers (verdict 7) finds the witness open,
    // so only the interval ends. On the lab it found the S1-C close still standing and said STICKY.
    epoch=d.StartHealth.Epoch;
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_REARMED && witness>epoch);
    r=query(&d,0);CHECK(r.Flags==BC250_START_HEALTH_REQUIRED);
    // The same with a node-0 refusal (AdapterRecoveryMode on), which takes the same keep-mark close.
    healthy(&d);StartHealthCloseKeepPendingReset(&d);StartHealthFaultPendingReset(&d);
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_REOPENED);
    // A node-0 engine reset that recovers between the node-1 refusal and the adapter reset reopens nothing: the
    // node-1 refusal is no evidence about node 0. The adapter reset that follows can still adopt the close.
    healthy(&d);StartHealthCloseKeepPendingReset(&d);
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_STICKY);
    StartHealthFaultPendingReset(&d);
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_REOPENED);
    // Negative control: the adapter reset is refused (busy). ResetFromTimeout fails with the sticky close, and so
    // does RestartFromTimeout outside a window. Any later reset finds the witness sticky.
    healthy(&d);StartHealthCloseKeepPendingReset(&d);StartHealthFaultPendingReset(&d);
    StartHealthClose(&d);StartHealthClose(&d);
    CHECK(!d.StartHealth.PendingReset && !d.StartHealth.RefusedReset);
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_STICKY);
    r=query(&d,0);CHECK(r.Flags==BC250_START_HEALTH_FULL);
    // Negative control: a real fault between the refusal and the adapter reset, and one between the adapter
    // reset's close and the restart. Both stay sticky.
    healthy(&d);StartHealthCloseKeepPendingReset(&d);StartHealthFault(&d);StartHealthFaultPendingReset(&d);
    CHECK(!d.StartHealth.PendingReset && StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_STICKY);
    r=query(&d,0);CHECK(r.Flags==BC250_START_HEALTH_FULL);
    healthy(&d);StartHealthCloseKeepPendingReset(&d);StartHealthFaultPendingReset(&d);StartHealthFault(&d);
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_STICKY);
    r=query(&d,0);CHECK(r.Flags==BC250_START_HEALTH_FULL);
    // Negative control: a real fault before the refusal. The refusal records nothing over a closed witness.
    healthy(&d);StartHealthFault(&d);StartHealthCloseKeepPendingReset(&d);StartHealthFaultPendingReset(&d);
    CHECK(!d.StartHealth.RefusedReset && StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_STICKY);
    // Negative control: a startup engine failure stays sticky through a refusal and an adapter reset.
    StartHealthBegin(&d,TRUE);StartHealthReady(&d,FALSE);
    StartHealthEnter(&d);StartHealthDisplayLocked(&d,TRUE,TRUE);StartHealthLeave(&d);
    StartHealthCloseKeepPendingReset(&d);StartHealthFaultPendingReset(&d);
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_STICKY);
    r=query(&d,0);CHECK(r.Flags==BC250_START_HEALTH_FULL);
    // A stop after the refusal takes the record away, like the mark.
    healthy(&d);StartHealthCloseKeepPendingReset(&d);StartHealthStop(&d,&r);StartHealthFaultPendingReset(&d);
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_STICKY);
    // A new start and a resume take away a refusal record of the interval before them. The start below has an
    // engine failure, so its own refusal records nothing; only a record left over from before the start could
    // make the S1 close take a mark, and RestartFromTimeout would then reopen a failed start.
    healthy(&d);StartHealthCloseKeepPendingReset(&d);CHECK(d.StartHealth.RefusedReset);
    StartHealthBegin(&d,TRUE);StartHealthReady(&d,FALSE);
    StartHealthEnter(&d);StartHealthDisplayLocked(&d,TRUE,TRUE);StartHealthLeave(&d);
    StartHealthCloseKeepPendingReset(&d);StartHealthFaultPendingReset(&d);
    CHECK(!d.StartHealth.PendingReset && StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_STICKY);
    r=query(&d,0);CHECK(r.Flags==BC250_START_HEALTH_FULL);
    healthy(&d);StartHealthCloseKeepPendingReset(&d);CHECK(d.StartHealth.RefusedReset);
    StartHealthResumeReady(&d,TRUE);StartHealthReady(&d,FALSE);
    StartHealthCloseKeepPendingReset(&d);StartHealthFaultPendingReset(&d);
    CHECK(!d.StartHealth.PendingReset && StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_STICKY);
    r=query(&d,0);CHECK(r.Flags==BC250_START_HEALTH_FULL);
    // The other ordering of the hang itself: the OS TDR reaches ResetEngine before our fence timeout latches
    // (Bc250SubmitBudgetMs is never shorter than TdrDelay), so nothing closed the witness. There is no close to
    // undo, but the interval it reports contained a GPU hang, so that interval ends too: a new epoch, no
    // completions, the ready age re-clocked. No measured interval ever spans a hang, in either ordering.
    healthy(&d);epoch=d.StartHealth.Epoch;count=d.StartHealth.Completed;
    CHECK(count==12 && StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_REARMED && witness>epoch);
    r=query(&d,0);
    CHECK(r.Flags==BC250_START_HEALTH_REQUIRED && r.Epoch==witness && !r.Completed && !r.ReadyAgeMs);
    healthy(&d);StartHealthFaultPendingReset(&d);StartHealthBegin(&d,TRUE);  // a new start clears the mark
    CHECK(StartHealthRecovered(&d,&witness)!=BC250_START_HEALTH_RECOVERY_REOPENED);
    healthy(&d);StartHealthFaultPendingReset(&d);StartHealthResumeReady(&d,TRUE); // and so does a resume
    CHECK(StartHealthRecovered(&d,&witness)!=BC250_START_HEALTH_RECOVERY_REOPENED);
    // BD-120 requirement 4: a timeout, a recovery and a CONFIRM interleave. The confirmation measured the
    // interval before the hang, so it stays on that epoch and returns STATUS_RETRY; the new epoch is left for a
    // later CONFIRM to certify. CONFIRMED itself survives the recovery (BD-098: it reports the start).
    healthy(&d);epoch=d.StartHealth.Epoch;old=writes;cu0=cuConfirms;dpm0=dpmConfirms;cpu0=cpuConfirms;recoverDuringFlush=1;
    r=query(&d,1);recoverDuringFlush=0;
    CHECK(r.NtStatus==(ULONG)STATUS_RETRY && r.Epoch>epoch && writes==old+1);
    CHECK(d.StartHealth.ConfirmedEpoch==epoch && d.StartHealth.ConfirmedGeneration==d.StartHealth.Generation);
    CHECK((r.Flags&BC250_START_HEALTH_CONFIRMED) && (r.Flags&BC250_START_HEALTH_READY) && r.Flags==15);
    CHECK(cuConfirms==cu0 && dpmConfirms==dpm0 && cpuConfirms==cpu0); // a retried confirmation confirms nothing
    // The same race in the other ordering: the recovery alone, over a witness no latch had closed. The epoch
    // still moves, so the confirmation still certifies only the interval it measured.
    healthy(&d);epoch=d.StartHealth.Epoch;old=writes;cu0=cuConfirms;dpm0=dpmConfirms;cpu0=cpuConfirms;recoverDuringFlush=2;
    r=query(&d,1);recoverDuringFlush=0;
    CHECK(r.NtStatus==(ULONG)STATUS_RETRY && r.Epoch>epoch && writes==old+1 && r.Flags==15);
    CHECK(d.StartHealth.ConfirmedEpoch==epoch && cuConfirms==cu0 && dpmConfirms==dpm0 && cpuConfirms==cpu0);
    // And the start after it all confirms everything again, so none of the marks outlives its start.
    healthy(&d);cu0=cuConfirms;dpm0=dpmConfirms;cpu0=cpuConfirms;old=writes;r=query(&d,1);
    CHECK(r.Status==0 && r.Flags==15 && writes==old+1 && cuConfirms==cu0+1 && dpmConfirms==dpm0+1 && cpuConfirms==cpu0+1);
    // QUIET (0.7.216.104): an idle GPU desktop. Its last flip is more than a minute old, so freshness alone refuses
    // the start, but the last primary programmed is the one that completed: nothing is owed and the start confirms,
    // its CU mode and DPM with it.
    wddmPresent=1;
    ready(&d);advance(1000);StartHealthCompleted(&d,2);wddmProgrammed=2;advance(70000);
    r=query(&d,0);
    CHECK(r.Flags==(7|BC250_START_HEALTH_QUIET) && r.Completed==1 && r.LastCompletionAgeMs==70000 && r.ReadyAgeMs==71000);
    CHECK(StartHealthIsReady(&d,&generation) && generation==d.StartHealth.Generation);
    cu0=cuConfirms;dpm0=dpmConfirms;cpu0=cpuConfirms;old=writes;r=query(&d,1);
    CHECK(r.Status==0 && (r.Flags&BC250_START_HEALTH_CONFIRMED) && writes==old+1 && cuConfirms==cu0+1 && dpmConfirms==dpm0+1 && cpuConfirms==cpu0+1);
    // A flip programmed and not completed is owed: not quiet, and a stale completion does not confirm.
    ready(&d);advance(1000);StartHealthCompleted(&d,2);wddmProgrammed=4;advance(70000);
    r=query(&d,0);CHECK(r.Flags==7);CHECK(!StartHealthIsReady(&d,&generation));
    old=writes;r=query(&d,1);CHECK(r.NtStatus==(ULONG)STATUS_DEVICE_NOT_READY && writes==old);
    // Once the VSync path sees that flip complete, the start is fresh and quiet, and confirms.
    StartHealthCompleted(&d,4);r=query(&d,1);CHECK(r.Status==0 && r.Flags==(15|BC250_START_HEALTH_QUIET));
    // No WDDM state, or a writer between Begin and End: not quiet, and a stale completion does not confirm.
    ready(&d);advance(1000);StartHealthCompleted(&d,2);wddmProgrammed=2;advance(70000);wddmPresent=0;
    r=query(&d,0);CHECK(r.Flags==7);r=query(&d,1);CHECK(r.NtStatus==(ULONG)STATUS_DEVICE_NOT_READY);
    // No completion in this interval: nothing shows that the path works, so nothing is quiet.
    wddmPresent=1;wddmProgrammed=0;ready(&d);advance(70000);
    r=query(&d,0);CHECK(r.Flags==7 && !r.Completed);r=query(&d,1);CHECK(r.NtStatus==(ULONG)STATUS_DEVICE_NOT_READY);
    // The minute still counts: a quiet interval shorter than MIN_MS does not confirm.
    ready(&d);advance(1000);StartHealthCompleted(&d,2);wddmProgrammed=2;advance(30000);
    r=query(&d,0);CHECK(r.Flags==(7|BC250_START_HEALTH_QUIET));
    r=query(&d,1);CHECK(r.NtStatus==(ULONG)STATUS_DEVICE_NOT_READY);
    // A closed witness is never quiet.
    StartHealthFault(&d);r=query(&d,0);CHECK(r.Flags==BC250_START_HEALTH_FULL);
    wddmPresent=0;wddmProgrammed=0;
    // BD-343: a start without output. The firmware found no monitor at POST (NO_POST) and the connector reports the
    // child as disconnected, so Windows commits no mode and nothing flips. On the lab (unit A, 2026-11-10) the witness
    // stayed at flags 3, completed 0, ready_ms 0, and the guard refused the third such start. The rule for it: FULL,
    // READY and a minute of an open witness, with no completed flip asked for.
    StartHealthBegin(&d,TRUE);StartHealthOutput(&d,BC250_DISPLAY_START_NO_POST,FALSE);StartHealthReady(&d,TRUE);
    r=query(&d,0);CHECK(r.Flags==(3|BC250_START_HEALTH_NO_OUTPUT) && !r.Completed && !r.ReadyAgeMs);
    advance((unsigned)BC250_START_HEALTH_MIN_MS-1);old=writes;
    r=query(&d,1);CHECK(r.NtStatus==(ULONG)STATUS_DEVICE_NOT_READY && writes==old);
    CHECK(!StartHealthIsReady(&d,&generation));
    // The CU mode and DPM milestones (StartHealthIsReady) never take the rule without output: a minute of READY with
    // no workload proves nothing about a requested clock/voltage or CU count. CONFIRM certifies the start for the
    // guard and leaves both requests pending, so the next start falls back as after any unconfirmed start.
    advance(1);CHECK(!StartHealthIsReady(&d,&generation));
    cu0=cuConfirms;dpm0=dpmConfirms;cpu0=cpuConfirms;known0=knownCurveConfirms;r=query(&d,1);
    CHECK(r.Status==0 && r.Flags==(3|BC250_START_HEALTH_NO_OUTPUT|BC250_START_HEALTH_CONFIRMED) &&
          r.ReadyAgeMs==BC250_START_HEALTH_MIN_MS && writes==old+1 && cuConfirms==cu0 && dpmConfirms==dpm0 && cpuConfirms==cpu0);
    // Only the curve half for an already-confirmed curve runs (DpmConfirmKnownCurve), once.
    CHECK(knownCurveConfirms==known0+1);
    advance(60000);CHECK(!StartHealthIsReady(&d,&generation) && cuConfirms==cu0 && dpmConfirms==dpm0 && cpuConfirms==cpu0);
    // A stop takes the output state with the witness, and so does a resume (power.c sets it again from the child).
    StartHealthStop(&d,&r);CHECK((r.Flags&BC250_START_HEALTH_NO_OUTPUT) && !d.StartHealth.NoOutput);
    StartHealthBegin(&d,TRUE);StartHealthOutput(&d,BC250_DISPLAY_START_NO_POST,FALSE);StartHealthReady(&d,TRUE);
    StartHealthResumeReady(&d,FALSE);CHECK(!d.StartHealth.NoOutput);r=query(&d,0);CHECK(r.Flags==3);
    StartHealthOutput(&d,BC250_DISPLAY_START_NO_POST,FALSE);advance(61000);
    r=query(&d,0);CHECK(r.Flags==(3|BC250_START_HEALTH_NO_OUTPUT) && r.ReadyAgeMs==61000);
    // The order of the connector worker: the output state can come after the engines; the minute counts from both.
    StartHealthBegin(&d,TRUE);StartHealthReady(&d,TRUE);advance(30000);
    r=query(&d,0);CHECK(r.Flags==3 && !r.ReadyAgeMs);
    StartHealthOutput(&d,BC250_DISPLAY_START_NO_POST,FALSE);advance(59999);
    r=query(&d,0);CHECK(r.Flags==(3|BC250_START_HEALTH_NO_OUTPUT) && r.ReadyAgeMs==59999);
    old=writes;r=query(&d,1);CHECK(r.NtStatus==(ULONG)STATUS_DEVICE_NOT_READY && writes==old);
    advance(1);r=query(&d,1);CHECK(r.Status==0 && writes==old+1);
    // A start that faults inside the minute (an engine fault, a fence timeout, a stop) stays unconfirmed, and the time
    // after the fault does not count. A start that crashes never answers at all, and keeps its count in the guard.
    StartHealthBegin(&d,TRUE);StartHealthOutput(&d,BC250_DISPLAY_START_NO_POST,FALSE);StartHealthReady(&d,TRUE);
    advance(30000);StartHealthFault(&d);advance(60000);old=writes;
    r=query(&d,0);CHECK(r.Flags==BC250_START_HEALTH_FULL && !r.ReadyAgeMs);
    r=query(&d,1);CHECK(r.Status==BC250_ESCAPE_STATUS_REFUSED && writes==old && !StartHealthIsReady(&d,&generation));
    StartHealthBegin(&d,TRUE);StartHealthOutput(&d,BC250_DISPLAY_START_NO_POST,FALSE);StartHealthReady(&d,TRUE);
    advance(30000);StartHealthFaultPendingReset(&d);
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_REOPENED);
    advance(59999);old=writes;r=query(&d,1);CHECK(r.NtStatus==(ULONG)STATUS_DEVICE_NOT_READY && writes==old);
    // A start that needed a GPU reset confirms for the guard after a new minute, but not even a known curve.
    known0=knownCurveConfirms;advance(1);r=query(&d,1);CHECK(r.Status==0 && writes==old+1 && knownCurveConfirms==known0);
    // A start whose engines did not come up (the ring tests failed) is never confirmed, with or without output.
    StartHealthBegin(&d,TRUE);StartHealthOutput(&d,BC250_DISPLAY_START_NO_POST,FALSE);StartHealthReady(&d,FALSE);
    advance(70000);old=writes;r=query(&d,0);CHECK(!(r.Flags&BC250_START_HEALTH_READY) && !r.ReadyAgeMs);
    r=query(&d,1);CHECK(r.NtStatus==(ULONG)STATUS_DEVICE_NOT_READY && writes==old);
    // The rule is the display-start state's, not the board's: an INHERITED start with no connected child keeps the
    // display rule (its POST lit a monitor, so a missing desktop is a fault), and so does a NO_POST start whose child
    // is connected (a monitor that Windows can light must show a desktop).
    StartHealthBegin(&d,TRUE);StartHealthOutput(&d,BC250_DISPLAY_START_INHERITED,FALSE);StartHealthReady(&d,TRUE);
    advance(70000);old=writes;r=query(&d,0);CHECK(r.Flags==3 && !r.ReadyAgeMs);
    r=query(&d,1);CHECK(r.NtStatus==(ULONG)STATUS_DEVICE_NOT_READY && writes==old);
    StartHealthBegin(&d,TRUE);StartHealthOutput(&d,BC250_DISPLAY_START_NO_POST,TRUE);StartHealthReady(&d,TRUE);
    advance(70000);r=query(&d,0);CHECK(r.Flags==3);r=query(&d,1);CHECK(r.NtStatus==(ULONG)STATUS_DEVICE_NOT_READY);
    StartHealthBegin(&d,TRUE);StartHealthOutput(&d,BC250_DISPLAY_START_UNKNOWN,FALSE);StartHealthReady(&d,TRUE);
    advance(70000);r=query(&d,0);CHECK(r.Flags==3);
    // A monitor arrives inside the minute: a new interval, and from then on the display rule. Without a mode and a
    // completed flip the start is not confirmed; with them it is, as any visible start.
    StartHealthBegin(&d,TRUE);StartHealthOutput(&d,BC250_DISPLAY_START_NO_POST,FALSE);StartHealthReady(&d,TRUE);
    advance(30000);epoch=d.StartHealth.Epoch;StartHealthOutput(&d,BC250_DISPLAY_START_NO_POST,TRUE);
    r=query(&d,0);CHECK(r.Epoch>epoch && r.Flags==3 && !r.ReadyAgeMs);
    advance(70000);old=writes;r=query(&d,1);CHECK(r.NtStatus==(ULONG)STATUS_DEVICE_NOT_READY && writes==old);
    StartHealthEnter(&d);StartHealthDisplayLocked(&d,TRUE,TRUE);StartHealthLeave(&d);
    r=query(&d,0);CHECK(r.Flags==7);
    for(i=1;i<=12;i++){advance(5000);StartHealthCompleted(&d,2*i);}
    known0=knownCurveConfirms;r=query(&d,1);CHECK(r.Status==0 && r.Flags==15 && writes==old+1 && knownCurveConfirms==known0);
    // A visible mode wins over the output state: never NO_OUTPUT and VISIBLE together, and no flip-free rule while a
    // mode is visible.
    StartHealthBegin(&d,TRUE);StartHealthOutput(&d,BC250_DISPLAY_START_NO_POST,FALSE);StartHealthReady(&d,TRUE);
    StartHealthEnter(&d);StartHealthDisplayLocked(&d,TRUE,TRUE);StartHealthLeave(&d);
    advance(70000);old=writes;r=query(&d,0);CHECK(r.Flags==7);
    r=query(&d,1);CHECK(r.NtStatus==(ULONG)STATUS_DEVICE_NOT_READY && writes==old);
    // An unchanged output state moves nothing.
    StartHealthBegin(&d,TRUE);StartHealthOutput(&d,BC250_DISPLAY_START_NO_POST,FALSE);StartHealthReady(&d,TRUE);
    epoch=d.StartHealth.Epoch;advance(30000);StartHealthOutput(&d,BC250_DISPLAY_START_NO_POST,FALSE);
    advance(30000);r=query(&d,1);CHECK(r.Status==0 && r.Epoch==epoch);
    // Port onto BD-124 stage 4 (0.7.216.62): StartHealthStop is a real close of the start. A latch close
    // before the stop leaves no mark for a later reset to undo; the stop still returns the pre-stop snapshot.
    healthy(&d);StartHealthFaultPendingReset(&d);CHECK(d.StartHealth.PendingReset);
    StartHealthStop(&d,&r);
    CHECK(r.Flags==BC250_START_HEALTH_FULL && d.StartHealth.Closed && !d.StartHealth.PendingReset);
    CHECK(StartHealthRecovered(&d,&witness)==BC250_START_HEALTH_RECOVERY_STICKY);
    r=query(&d,0);CHECK(!(r.Flags&BC250_START_HEALTH_READY));
    StartHealthRemove(&d);r=query(&d,0);CHECK(r.NtStatus==(ULONG)STATUS_DELETE_PENDING);
    CHECK(spins==0 && mutexes==0 && closes>0);
    CHECK(bootMarks>=cuConfirms && bootMarks>0); /* every durable confirmation, and only those (stub above) */
    printf("start health actual-source: %u checks, %u failures\n",checks,failures);return failures?1:0;
}
