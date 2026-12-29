/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Production start admission and debt assignment, no MMIO or driver access. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef unsigned long ULONG;
typedef long LONG;
typedef uint64_t ULONGLONG;
typedef unsigned short USHORT;
typedef unsigned char BOOLEAN;
typedef uintptr_t KSPIN_LOCK;
#define TRUE 1
#define FALSE 0
#include "display_backend.h"
#include "display_lifecycle.h"
#include "dpaudio.h"
#include "dpaudio_seq.h"
#include "regs.generated.h"
#define DPAUDIO_SETTING_CONTAINER L"EnableDpAudioContainerId"
#define RtlZeroMemory(p, n) memset((p), 0, (n))
typedef struct TEST_RUN {unsigned Wrote,StreamWrote;} TEST_RUN;
typedef struct _BC250_DEVICE {
    BC250_DPAUDIO DpAudio;
    BC250_DISPLAY_BACKEND DisplayBackend;
    const BC250_DCN_CAPS* DcnCaps;
    volatile ULONG* Mmio;
} BC250_DEVICE;
typedef unsigned KIRQL;
static unsigned lockDepth,lockCalls,lockFailures;
static unsigned azReads,azWrites,settingCalls;
static ULONG settingValue=1;
static unsigned long azIndex;
static unsigned long azRegs[256];
static void KeAcquireSpinLock(KSPIN_LOCK* lock,KIRQL* old)
{(void)lock;if(lockDepth)++lockFailures;*old=0;lockDepth=1;++lockCalls;}
static void KeReleaseSpinLock(KSPIN_LOCK* lock,KIRQL old)
{(void)lock;if(lockDepth!=1 || old!=0)++lockFailures;lockDepth=0;}
static ULONG GuardReadSetting(const wchar_t* Name,ULONG DefaultValue)
{(void)Name;(void)DefaultValue;++settingCalls;return settingValue;}
static long AzRead(void* Context,unsigned long Offset,unsigned long* Value)
{(void)Context;(void)Offset;++azReads;*Value=azIndex<256u?azRegs[azIndex]:0ul;return 0;}
static long AzWrite(void* Context,unsigned long Offset,unsigned long Value)
{
    (void)Context;++azWrites;
    if(Offset==BC250_REG_DMU_AZF0ENDPOINT0_AZALIA_F0_CODEC_ENDPOINT_INDEX)azIndex=Value;
    else if(azIndex<256u)azRegs[azIndex]=Value;
    return 0;
}
static void IoOpen(BC250_DEVICE* Device,BC250_AZ_IO* Io)
{memset(Io,0,sizeof(*Io));Io->Context=Device;Io->Read=AzRead;Io->Write=AzWrite;}
typedef LONG NTSTATUS;
#define NT_SUCCESS(s) ((s)>=0)
static void GuardLog(const char* fmt,...) {(void)fmt;}
static NTSTATUS writerStatus;
static unsigned writerEnds;
#define BC250_SCANOUT_SOURCE_UNBOUND 0u
static NTSTATUS WddmPrimaryExclusiveEndClaim(BC250_DEVICE* d,const BC250_WRITER_CLAIM* claim,BOOLEAN changed)
{
    if(!d || !claim || claim->SourceId!=BC250_SCANOUT_SOURCE_UNBOUND || claim->Generation!=7 || claim->Epoch!=1ul || changed || lockDepth)++lockFailures;
    ++writerEnds;
    return writerStatus;
}
#include "dpaudio_debt_actual.inc"
static unsigned checks,failures;
#define CHECK(x) do{++checks;if(!(x)){++failures;printf("line%u: %s\n",__LINE__,#x);}}while(0)
int main(void)
{
    BC250_DPAUDIO a,b;TEST_RUN run;unsigned flags,resume;
    BC250_DEVICE device;unsigned before;
    for(flags=0;flags<4;++flags) {
        memset(&device,0,sizeof(device));device.DpAudio.Written=(BOOLEAN)(flags&1);
        device.DpAudio.StreamWritten=(BOOLEAN)((flags>>1)&1);b=device.DpAudio;
        CHECK(DpAudioQuiesced(&device)==(flags==0));
        CHECK(!memcmp(&b,&device.DpAudio,sizeof(b)));
        CHECK(lockCalls==flags+1&&!lockDepth&&!lockFailures);
    }
    /* The same AddDevice object starts again with a running HDMI stream and no VRR.
       A rejected takeover, after the primary writer ends, leaves audio for the mode set. */
    for(flags=0;flags<3;++flags) {
        BC250_EDID_INFO monitor={0};
        const ULONG state=flags==0?BC250_DPAUDIO_STATE_IDLE:
            flags==1?BC250_DPAUDIO_STATE_STOPPED:BC250_DPAUDIO_STATE_REFUSED;
        memset(&device,0,sizeof(device));
        monitor.Reason=BC250_EDID_OK;monitor.Hdmi=1;monitor.SadCount=1;
        monitor.Sads[0].Format=1;monitor.Sads[0].Channels=2;monitor.Sads[0].Rates=4;
        for(resume=0;resume<2;++resume) {
            device.DpAudio.State=state;device.DpAudio.PortId=123;
            /* A previous start left its marker. Even an early return must clear it. */
            device.DpAudio.ModeSetPending=TRUE;
            b=device.DpAudio;b.ModeSetPending=FALSE;before=lockCalls;
            EnterHdmiStart(&device);
            CHECK(!memcmp(&b,&device.DpAudio,sizeof(b)));
            CHECK(lockCalls==before+1 && !lockDepth && !lockFailures);
            before=lockCalls;
            CHECK(!DpAudioAwaitsModeSet(&device,&monitor));
            CHECK(lockCalls==before+1 && !lockDepth && !lockFailures);
            {
                const BC250_WRITER_CLAIM claim={BC250_SCANOUT_SOURCE_UNBOUND,7u,1ul};
                writerStatus=-1;
                CHECK(FinishTakeover(&device,&claim,TRUE,FALSE) && !device.DpAudio.ModeSetPending);
                CHECK(FinishTakeover(&device,&claim,FALSE,FALSE) && !device.DpAudio.ModeSetPending);
                writerStatus=0;
                CHECK(!FinishTakeover(&device,&claim,FALSE,FALSE) && !device.DpAudio.ModeSetPending);
                CHECK(FinishTakeover(&device,&claim,TRUE,TRUE) && !device.DpAudio.ModeSetPending);
                before=lockCalls;
                CHECK(FinishTakeover(&device,&claim,TRUE,FALSE));
            }
            CHECK(lockCalls==before+1 && !lockDepth && !lockFailures);
            b=device.DpAudio;
            monitor.Sads[0].Byte2=0;before=lockCalls;
            CHECK(!DpAudioAwaitsModeSet(&device,&monitor));
            CHECK(lockCalls==before+1 && !lockDepth && !lockFailures);
            monitor.Sads[0].Byte2=1;before=lockCalls;
            CHECK(DpAudioAwaitsModeSet(&device,&monitor));
            CHECK(lockCalls==before+1 && !lockDepth && !lockFailures);
            CHECK(!memcmp(&b,&device.DpAudio,sizeof(b)) && b.State==state && b.PortId==123);
            CHECK(BeginStartLocked(&device.DpAudio,(BOOLEAN)resume,1,1,1,1));
            CHECK(!DpAudioAwaitsModeSet(&device,&monitor));
            CHECK(lockCalls==before+2 && !lockDepth && !lockFailures);
        }
    }
    CHECK(writerEnds==30 && !lockFailures);
    for(flags=1;flags<4;++flags) {
        memset(&device,0,sizeof(device));device.DpAudio.Written=(BOOLEAN)(flags&1);
        device.DpAudio.StreamWritten=(BOOLEAN)(flags>>1);device.DpAudio.TmdsMode=1;
        device.DpAudio.State=BC250_DPAUDIO_STATE_STOPPED;b=device.DpAudio;
        before=lockCalls;
        DpAudioSetModeSetPending(&device,TRUE);
        CHECK(lockCalls==before+1 && !lockDepth && !lockFailures);
        CHECK(!memcmp(&b,&device.DpAudio,sizeof(b)));
    }
    for(flags=1;flags<4;++flags)for(resume=0;resume<2;++resume) {
        memset(&a,0x5a,sizeof(a));a.Written=(BOOLEAN)(flags&1);a.StreamWritten=(BOOLEAN)((flags>>1)&1);
        b=a;CHECK(!BeginStartLocked(&a,(BOOLEAN)resume,0,0,0,0));
        CHECK(!memcmp(&a,&b,sizeof(a))); // original endpoint, protocol and diagnostics unchanged
    }
    memset(&a,0,sizeof(a));a.Endpoint=1;a.Stream=1;a.TmdsMode=1;a.PortId=0x12345678;
    a.Notes=99;a.LastStatus=-1;a.StreamState=9;a.MismatchOffset=123;
    CHECK(BeginStartLocked(&a,FALSE,1,1,1,1));CHECK(a.Starts==1&&!a.Resumes);
    CHECK(!a.Written&&!a.StreamWritten&&a.Endpoint==1&&a.Stream==1&&a.TmdsMode==1);
    CHECK(a.PortId==0x12345678&&a.Notes==0&&a.LastStatus==0&&a.MismatchOffset==0);
    CHECK(a.StreamState==BC250_DPAUDIO_STREAM_OFF&&a.StreamStep==BC250_DPAUDIO_STEP_NONE);
    CHECK(BeginStartLocked(&a,TRUE,0,0,0,0));CHECK(a.Starts==1&&a.Resumes==1);
    for(flags=0;flags<4;++flags) {
        memset(&a,0,sizeof(a));run.Wrote=flags&1;run.StreamWrote=(flags>>1)&1;
        RecordDebtActual(&a,&run,TRUE);
        CHECK(a.Written==(BOOLEAN)run.Wrote&&a.StreamWritten==(BOOLEAN)run.StreamWrote&&a.TmdsMode);
        b=a;CHECK(BeginStartLocked(&a,FALSE,1,1,1,1)==(flags==0));
        if(flags)CHECK(!memcmp(&a,&b,sizeof(a)));
    }
    /* Container-ID slot gate: only display child slot 0 binds DP audio. */
    CHECK(DpAudioContainerAdmitSlot(0));
    CHECK(!DpAudioContainerAdmitSlot(-1));
    CHECK(!DpAudioContainerAdmitSlot(1));
    CHECK(!DpAudioContainerAdmitSlot(2));
    CHECK(!DpAudioContainerAdmitSlot(3));
    {
        volatile ULONG dummyMmio=0;
        const ULONGLONG port0=0x1122334455667788ull;
        const ULONG badUids[]={BC250_DISPLAY_FIRST_UID+1u,0ul,BC250_DISPLAY_FIRST_UID-1u,0xFFFFFFFFul};
        unsigned i;

        memset(&device,0,sizeof(device));
        memset(azRegs,0,sizeof(azRegs));
        azIndex=0;azReads=azWrites=settingCalls=0;settingValue=1;
        device.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;
        device.DcnCaps=&Bc250DcnCaps201;
        device.Mmio=&dummyMmio;
        device.DpAudio.Written=TRUE;
        device.DpAudio.State=BC250_DPAUDIO_STATE_ENABLED;
        before=lockCalls;
        DpAudioContainerId(&device,port0,0x1234u,0x5678u,BC250_DISPLAY_FIRST_UID);
        CHECK(settingCalls==1);
        CHECK(lockCalls==before+1 && !lockDepth && !lockFailures);
        CHECK(device.DpAudio.ContainerCalls==1);
        CHECK(device.DpAudio.SwitchContainerId==1);
        CHECK(device.DpAudio.PortId==port0);
        CHECK(device.DpAudio.PortIdInEld==port0);
        CHECK(device.DpAudio.OsManufacturer==0x1234u);
        CHECK(device.DpAudio.OsProduct==0x5678u);
        CHECK(device.DpAudio.PortIdWrites==1);
        CHECK(device.DpAudio.PortIdCycles==1);
        CHECK(device.DpAudio.PortIdStatus==0);
        CHECK(device.DpAudio.Failures==0);
        CHECK(azReads>0 && azWrites>0);

        for(i=0;i<sizeof(badUids)/sizeof(badUids[0]);++i) {
            b=device.DpAudio;before=lockCalls;azReads=azWrites=settingCalls=0;
            DpAudioContainerId(&device,0xAABBCCDDEEFF0011ull,0x9999u,0x8888u,badUids[i]);
            CHECK(!memcmp(&b,&device.DpAudio,sizeof(b)));
            CHECK(lockCalls==before && !lockDepth && !lockFailures);
            CHECK(azReads==0 && azWrites==0 && settingCalls==0);
        }

        device.DisplayBackend=BC250_DISPLAY_BACKEND_NONE;
        b=device.DpAudio;before=lockCalls;azReads=azWrites=settingCalls=0;
        DpAudioContainerId(&device,0xAABBCCDDEEFF0011ull,0x9999u,0x8888u,BC250_DISPLAY_FIRST_UID);
        CHECK(!memcmp(&b,&device.DpAudio,sizeof(b)));
        CHECK(lockCalls==before && !lockDepth && !lockFailures);
        CHECK(azReads==0 && azWrites==0 && settingCalls==0);

        device.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;
        device.DcnCaps=NULL;
        b=device.DpAudio;before=lockCalls;azReads=azWrites=settingCalls=0;
        DpAudioContainerId(&device,0xAABBCCDDEEFF0011ull,0x9999u,0x8888u,BC250_DISPLAY_FIRST_UID);
        CHECK(!memcmp(&b,&device.DpAudio,sizeof(b)));
        CHECK(lockCalls==before && !lockDepth && !lockFailures);
        CHECK(azReads==0 && azWrites==0 && settingCalls==0);
    }
    printf("audio debt: %u checks, %u failures\n",checks,failures);return failures?1:0;
}
