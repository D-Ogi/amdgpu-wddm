/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Executes the actual settingGate, budget and initial PnP admission functions with a
// registry model that distinguishes cached writes from durable flushes.
#include <stdio.h>
#include "display_start.h"     /* BD-341: the display-start state */
#include <string.h>
#include <stdarg.h>
#include <wchar.h>
typedef unsigned long ULONG;
typedef long NTSTATUS;
typedef unsigned char BOOLEAN;
typedef void* HANDLE;
typedef void* PVOID;
typedef ULONG* PULONG;
typedef const wchar_t* PCWSTR;
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0L
#define STATUS_ACCESS_DENIED (-1L)
#define STATUS_OBJECT_NAME_NOT_FOUND (-2L)
#define STATUS_OBJECT_TYPE_MISMATCH (-3L)
#define STATUS_REGISTRY_IO_FAILED (-4L)
#define STATUS_DEVICE_CONFIGURATION_ERROR (-5L)
#define STATUS_DEVICE_HARDWARE_ERROR (-6L)
#define STATUS_DEVICE_BUSY (-7L)
#define NT_SUCCESS(s) ((s)>=0)
#define PASSIVE_LEVEL 0
#define REG_DWORD 4
#define BC250_MAX_UNCONFIRMED_STARTS 2u
#define StageStartEnter 30u
#define StageStartGuardPassed 31u
#define StageRefusedByGuard 90u
#define StageStartFailed 91u    /* BD-122: an unconfirmed previous stop fails the start and leaves this stage */
typedef struct {BOOLEAN InheritedSignalValid,GpuStopUnconfirmed,StopDone,SourceVisible;void* PhysicalDeviceObject;unsigned long long DisplayReservationEnd,RuntimeFramebufferLength;long RuntimePostValid,RuntimeDisplayChanged,StartVisibilityPending,CommitBlankPending;unsigned long DisplayStart,ColdScanoutBytes;long FirmwarePipesHeld;} BC250_DEVICE;
typedef void* PDXGK_START_INFO;
typedef void* PDXGKRNL_INTERFACE;
static ULONG settingGate,cached,durable;
static NTSTATUS openStatus,readStatus,writeStatus,flushStatus;
static unsigned opens,writes,flushes,closes,admissions,checks,failures,logs,episodes;
static char lastLog[180];
static BOOLEAN g_FullWddm;
static int ownedPdo,foreignPdo;
static void* ownerIdentity;
/* The atomic owner protocol has its own test. Admission here requires the
 * exact non-null PDO retained by AddDevice, not merely an existing device. */
static int AdapterOwnerIs(void* identity){return identity && identity==ownerIdentity;}
/* State activation and its failures have their own actual-source lifecycle test. */
static NTSTATUS DriverStateActivateDevice(void* identity)
{return identity ? STATUS_SUCCESS : STATUS_DEVICE_BUSY;}
static int KeGetCurrentIrql(void){return PASSIVE_LEVEL;}
static NTSTATUS OpenParameters(HANDLE* key){opens++;*key=(HANDLE)1;return openStatus;}
static NTSTATUS ReadDword(HANDLE key,PCWSTR name,ULONG* value)
{(void)key;*value=0;if(!NT_SUCCESS(readStatus))return readStatus;*value=!wcscmp(name,L"EnableFullWddm")?settingGate:cached;return STATUS_SUCCESS;}
static NTSTATUS WriteDword(HANDLE key,PCWSTR name,ULONG value)
{(void)key;writes++;if(!NT_SUCCESS(writeStatus))return writeStatus;if(!wcscmp(name,L"EnableFullWddm"))settingGate=value;else cached=value;return STATUS_SUCCESS;}
static NTSTATUS ZwFlushKey(HANDLE key){(void)key;flushes++;if(NT_SUCCESS(flushStatus))durable=cached;return flushStatus;}
static void ZwClose(HANDLE key){(void)key;closes++;}
static ULONG DriverStateEntryFullWddm(void){return settingGate;}
/* The state adapter has its own raw-type/default tests. Here its durable path
 * uses the same failing registry model as the boot-budget record writer. */
static NTSTATUS DriverStateNumber(PCWSTR child,PCWSTR name,BOOLEAN effective,ULONG* value)
{HANDLE key;NTSTATUS s;(void)child;(void)effective;*value=0;s=OpenParameters(&key);if(!NT_SUCCESS(s))return s;
 s=ReadDword(key,name,value);ZwClose(key);return s;}
static NTSTATUS DriverStateSet(PCWSTR child,PCWSTR name,ULONG type,const void* data,ULONG bytes)
{HANDLE key;NTSTATUS s;(void)child;(void)type;(void)bytes;s=OpenParameters(&key);if(!NT_SUCCESS(s))return s;
 s=WriteDword(key,name,*(const ULONG*)data);if(NT_SUCCESS(s))s=ZwFlushKey(key);ZwClose(key);return s;}
static void GuardLog(const char* format,...){logs++;strcpy_s(lastLog,sizeof(lastLog),format);}
static void GuardStage(ULONG stage){if(stage==StageStartGuardPassed)admissions++;}
/* BD-090: the volatile GuardBoot key, which a reboot drops. */
static ULONG bootMark;
static NTSTATUS volatileStatus;
static NTSTATUS GuardVolatileQuery(PCWSTR k,PCWSTR n,ULONG* v)
{(void)n;*v=0;if(wcscmp(k,L"GuardBoot"))return STATUS_ACCESS_DENIED;if(!bootMark)return STATUS_OBJECT_NAME_NOT_FOUND;*v=bootMark;return volatileStatus;}
static NTSTATUS GuardVolatileStore(PCWSTR k,PCWSTR n,ULONG v){(void)n;if(wcscmp(k,L"GuardBoot"))return STATUS_ACCESS_DENIED;if(NT_SUCCESS(volatileStatus))bootMark=v;return volatileStatus;}
static BOOLEAN g_StartCounted;
// One kept log file per device start: the start names its episode before anything else can log.
static void GuardLogKeepEpisode(PCWSTR label){if(!wcscmp(label,L"start"))episodes++;}
/* BD-122: the start record (guard.c StartRecord) has a test of its own, start_record_test.c, which runs the real
 * writer against a registry model. Here it is only counted: this test measures the guard's budget writes, so a
 * record that opened the key would change every opens/writes/flushes/closes count below. */
static unsigned records,recordAttempts,recordRefusals,recordFailures;
static PCWSTR recordStep;
static void GuardStartStep(PCWSTR step){recordStep=step;}
static void GuardRecordStartAttempt(void){records++;recordAttempts++;recordStep=NULL;}
static void GuardRecordStartRefused(NTSTATUS s){(void)s;records++;recordRefusals++;}
static void GuardRecordStartFailed(NTSTATUS s){(void)s;records++;recordFailures++;}
#include "guard_actual.inc"
#include "release_actual.inc"
#include "gate_actual.inc"
// The start bookkeeping after the guard (start_health.c, cumode.c, board_memory_identity.c) is not what
// this test is about.
static void StartHealthBegin(BC250_DEVICE* d,BOOLEAN full){(void)d;(void)full;}
static void CuModeBegin(BC250_DEVICE* d){(void)d;}
static void ConnectorChildBegin(BC250_DEVICE* d){(void)d;}   /* BD-341: start_record_test.c checks its place */
static void ConnectionChangeStartReset(BC250_DEVICE* d){(void)d;}
static void WddmLevelStart(BC250_DEVICE* d){(void)d;}
static void BoardMemoryIdentityClear(BC250_DEVICE* d){(void)d;}
static void BoardMemoryIdentityCapture(BC250_DEVICE* d){(void)d;}
static void BoardMemoryStart(BC250_DEVICE* d){(void)d;}
static void BoardMemoryStop(BC250_DEVICE* d){(void)d;}
static long InterlockedExchange(long* target,long value){long old=*target;*target=value;return old;}
#include "pnp_actual.inc"
#define CHECK(x) do{checks++;if(!(x)){failures++;printf("FAIL %u: %s\n",__LINE__,#x);}}while(0)
static void Reset(void)
{settingGate=cached=durable=0;openStatus=readStatus=writeStatus=flushStatus=0;opens=writes=flushes=closes=admissions=logs=episodes=0;g_FullWddm=FALSE;lastLog[0]=0;
 bootMark=0;volatileStatus=0;g_StartCounted=FALSE;ownerIdentity=&ownedPdo;
 records=recordAttempts=recordRefusals=recordFailures=0;recordStep=NULL;}
/* The confirmation GuardConfirmStartDurable performs after its durable zero (start_health.c's CONFIRM). */
static void Confirm(void){cached=durable=0;GuardStartConfirmed();}
/* One episode per start, also for the BD-090 cases that start twice in one scenario without a Reset. */
static NTSTATUS Start(void){BC250_DEVICE d={0};ULONG src=99,children=99;unsigned before=episodes;NTSTATUS s;d.PhysicalDeviceObject=&ownedPdo;d.SourceVisible=TRUE;s=Bc250StartDevice(&d,NULL,NULL,&src,&children);CHECK(src==0&&children==0);CHECK(episodes==before+1);if(NT_SUCCESS(s)){CHECK(!d.SourceVisible&&d.StartVisibilityPending==1);}return s;}
int main(void)
{
    unsigned before;
    /* A foreign or absent PDO cannot consume the guard budget or start an
     * episode, even when this driver image selected the full WDDM table. */
    {unsigned i;for(i=0;i<4;i++){
        BC250_DEVICE d={0};ULONG src=99,children=99;
        Reset();g_FullWddm=TRUE;d.PhysicalDeviceObject=&ownedPdo;
        if(i==0)d.PhysicalDeviceObject=&foreignPdo;
        if(i==1)d.PhysicalDeviceObject=NULL;
        if(i==2)ownerIdentity=NULL;
        CHECK(Bc250StartDevice(i==3?NULL:&d,NULL,NULL,&src,&children)==STATUS_DEVICE_BUSY);
        CHECK(src==0&&children==0&&episodes==0&&admissions==0&&opens==0&&writes==0&&flushes==0);
        /* BD-122: a device object this driver does not own leaves no start record either. */
        CHECK(records==0);
    }}
    Reset();settingGate=2;
    CHECK(WddmGateOpen() && settingGate==2 && writes==0 && flushes==0);
    before=opens;CHECK(WddmFullTableSelected()&&opens==before&&writes==0);
    CHECK(Start()==STATUS_SUCCESS&&admissions==1&&cached==1&&durable==1&&flushes==1);
    Reset();settingGate=2;CHECK(WddmGateOpen());readStatus=STATUS_OBJECT_NAME_NOT_FOUND;
    CHECK(Start()==STATUS_SUCCESS&&durable==1&&admissions==1); // absent initial count
    Reset();settingGate=2;CHECK(WddmGateOpen());openStatus=STATUS_ACCESS_DENIED;
    CHECK(Start()==STATUS_ACCESS_DENIED&&admissions==0&&writes==0&&flushes==0);
    Reset();settingGate=2;CHECK(WddmGateOpen());readStatus=STATUS_OBJECT_TYPE_MISMATCH;
    CHECK(Start()==STATUS_OBJECT_TYPE_MISMATCH&&admissions==0&&writes==0&&closes==2);
    Reset();settingGate=2;CHECK(WddmGateOpen());readStatus=STATUS_ACCESS_DENIED;
    CHECK(Start()==STATUS_ACCESS_DENIED&&admissions==0&&writes==0);
    Reset();settingGate=2;CHECK(WddmGateOpen());writeStatus=STATUS_ACCESS_DENIED;
    CHECK(Start()==STATUS_ACCESS_DENIED&&admissions==0&&flushes==0&&durable==0);
    Reset();settingGate=2;CHECK(WddmGateOpen());flushStatus=STATUS_REGISTRY_IO_FAILED;
    CHECK(Start()==STATUS_REGISTRY_IO_FAILED&&admissions==0&&cached==1&&durable==0);
    CHECK(strstr(lastLog,"flush")!=NULL);
    Reset();settingGate=2;CHECK(WddmGateOpen());cached=durable=2;
    CHECK(Start()==STATUS_DEVICE_CONFIGURATION_ERROR&&admissions==0&&writes==0);
    /* BD-122: the guard's refusal is recorded as the guard's, after the attempt record of this start. */
    CHECK(recordAttempts==1&&recordRefusals==1&&recordFailures==0&&recordStep!=NULL&&!wcscmp(recordStep,L"BootLoopGuard"));
    /* BD-185: WddmGateOpen reads the cached entry value without consuming.
       A hand-set 1 opens the gate and is consumed at Start, not at DriverEntry. */
    Reset();settingGate=1;CHECK(WddmGateOpen()&&settingGate==1&&writes==0&&flushes==0);
    before=opens;CHECK(WddmFullTableSelected()&&opens==before);
    CHECK(Start()==STATUS_SUCCESS&&settingGate==0&&admissions==1);
    Reset();openStatus=STATUS_ACCESS_DENIED;CHECK(Start()==STATUS_SUCCESS&&admissions==1);
    Reset();readStatus=STATUS_OBJECT_TYPE_MISMATCH;CHECK(Start()==STATUS_SUCCESS&&admissions==1);
    Reset();writeStatus=STATUS_ACCESS_DENIED;CHECK(Start()==STATUS_SUCCESS&&admissions==1);
    Reset();flushStatus=STATUS_REGISTRY_IO_FAILED;CHECK(Start()==STATUS_SUCCESS&&admissions==1);
    Reset();cached=2;CHECK(Start()==STATUS_DEVICE_CONFIGURATION_ERROR&&admissions==0);

    /* BD-090 (b21 v2-restart): boot start confirmed at logon, then three runtime restarts in the same boot. Each
       orderly stop gives its own count back, so none is refused, and the count never goes below zero. */
    Reset();settingGate=2;CHECK(WddmGateOpen());
    CHECK(Start()==STATUS_SUCCESS&&durable==1&&g_StartCounted);
    Confirm();CHECK(bootMark==1&&!g_StartCounted);
    GuardReleaseStart();CHECK(durable==0); /* the confirmed boot start: nothing to give back */
    {int i;for(i=0;i<3;i++){CHECK(Start()==STATUS_SUCCESS&&durable==1);GuardReleaseStart();CHECK(durable==0&&cached==0&&!g_StartCounted);}}
    CHECK(admissions==4);
    /* A second release of one start gives back nothing more. */
    cached=durable=1;GuardReleaseStart();CHECK(durable==1);
    /* A boot never confirmed (the volatile mark is gone after a reboot): the count stays, the third start is refused. */
    Reset();settingGate=2;CHECK(WddmGateOpen());
    CHECK(Start()==STATUS_SUCCESS);GuardReleaseStart();CHECK(durable==1);
    CHECK(Start()==STATUS_SUCCESS);GuardReleaseStart();CHECK(durable==2);
    CHECK(Start()==STATUS_DEVICE_CONFIGURATION_ERROR&&admissions==2&&!g_StartCounted);
    /* A crash in a confirmed boot never reaches the stop; the reboot drops the mark: the boot-loop budget holds. */
    Reset();settingGate=2;CHECK(WddmGateOpen());
    CHECK(Start()==STATUS_SUCCESS);Confirm();CHECK(Start()==STATUS_SUCCESS&&durable==1);
    bootMark=0;g_StartCounted=FALSE;                       /* crash and reboot: image and volatile key gone */
    CHECK(Start()==STATUS_SUCCESS&&durable==2);GuardReleaseStart();CHECK(durable==2);
    CHECK(Start()==STATUS_DEVICE_CONFIGURATION_ERROR);
    /* A count whose flush failed was not counted: nothing to give back even in a confirmed boot. */
    Reset();bootMark=1;flushStatus=STATUS_REGISTRY_IO_FAILED;
    CHECK(Start()==STATUS_SUCCESS&&!g_StartCounted);       /* display-only keeps its recovery policy */
    flushStatus=0;cached=durable=1;GuardReleaseStart();CHECK(durable==1);
    /* The give-back itself must reach the disk, and a refused flush is only logged. */
    Reset();bootMark=1;CHECK(Start()==STATUS_SUCCESS&&durable==1);flushStatus=STATUS_REGISTRY_IO_FAILED;
    GuardReleaseStart();CHECK(cached==0&&durable==1&&!g_StartCounted);
    /* An unreadable mark is no mark. */
    Reset();bootMark=1;volatileStatus=STATUS_ACCESS_DENIED;CHECK(Start()==STATUS_SUCCESS);GuardReleaseStart();CHECK(durable==1);
    printf("durable start guard: %u checks, %u failures\n",checks,failures);
    return failures?1:0;
}
