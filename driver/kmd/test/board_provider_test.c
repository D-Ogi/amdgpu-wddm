/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Software-only provider query; actual shipping function and policy tables.
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "bc250kmd_escape.h"
#include "bc250_board_envelope.h"
#include "bc250_clock.h"
#include "bc250_cpu.h"
#include "bc250_dpm.h"
#include "bc250_fan.h"
#define STATUS_SUCCESS 0
#define RtlCompareMemory(a,b,n) (memcmp(a,b,n)==0?(n):0)
typedef union { struct { unsigned HardwareAccess:1,DeviceStatusQuery:1,ChangeFrameLatency:1,NoAdapterSynchronization:1; }; ULONG Value; } D3DDDI_ESCAPEFLAGS;
typedef struct {
    LONG BoardMemoryProviderId,RetainedPowerPhase;
    BOOLEAN Started;
    struct {BOOLEAN BoardAllowed,Online;} Hwmon;
    struct {BOOLEAN BoardAllowed,Online;volatile LONG OcTier;volatile LONG WideUv;volatile LONG PassiveClock;} Smu;
    struct {volatile LONG WideUvActive;} Cpu;
    struct {volatile LONG PowerCapActiveW;} Dpm;
    ULONG OcTier,OcStoredTier,OcReason,OcBoard;
} BC250_DEVICE;
static unsigned checks,failures;
static LONG stateBoardCalls;
static BOOLEAN stateBoardAllowed;
static void DriverStateSetBoardAllowed(BOOLEAN allowed){stateBoardCalls++;stateBoardAllowed=allowed;}
#define CHECK(x) do{++checks;if(!(x)){++failures;printf("FAIL CHECK %u: %s\n",__LINE__,#x);}}while(0)
/* ACTUAL_PROVIDER */
static void query_abi_sized(BC250_DEVICE* device,BC250_ESCAPE_BOARD_CAPS* caps,ULONG bytes,ULONG abi)
{
    D3DDDI_ESCAPEFLAGS flags={0};flags.NoAdapterSynchronization=1;
    memset(caps,0,bytes<sizeof(*caps)?bytes:sizeof(*caps));
    if(bytes<sizeof(*caps)) memset((unsigned char*)caps+bytes,0xA5,sizeof(*caps)-bytes);
    caps->Magic=BC250_ESCAPE_MAGIC;
    caps->Command=BC250_ESCAPE_RUN_BOARD_CAPS;caps->AbiVersion=abi;
    caps->Status=BC250_ESCAPE_STATUS_UNKNOWN_COMMAND;
    BoardProviderCaps(device,caps,bytes,flags.Value);
}
static void query_abi(BC250_DEVICE* device,BC250_ESCAPE_BOARD_CAPS* caps,ULONG abi)
{
    ULONG bytes = (abi >= BC250_BOARD_CAPS_ABI) ? (ULONG)sizeof(*caps) :
                  (abi == BC250_BOARD_CAPS_ABI_V4) ? BC250_BOARD_CAPS_ABI4_SIZE : BC250_BOARD_CAPS_ABI3_SIZE;
    query_abi_sized(device,caps,bytes,abi);
}
static void query(BC250_DEVICE* device,BC250_ESCAPE_BOARD_CAPS* caps){query_abi(device,caps,BC250_BOARD_CAPS_ABI);}
int main(int argc,char** argv)
{
    BC250_DEVICE device={0};BC250_ESCAPE_BOARD_CAPS caps;unsigned i;
    const LONG denied[]={0,2,-1,0x7fffffff};
    for(i=0;i<sizeof(denied)/sizeof(denied[0]);++i){
        device.BoardMemoryProviderId=denied[i];device.Started=TRUE;
        BoardProviderBind(&device);CHECK(!device.Hwmon.BoardAllowed && !device.Smu.BoardAllowed && !stateBoardAllowed);
        query(&device,&caps);CHECK(caps.Status==BC250_ESCAPE_STATUS_DONE);
        CHECK(!caps.ProviderId && !caps.Flags && !caps.GpuPointCount && !caps.FineGpuPointCount && !caps.CpuMaxMHz && !caps.FanPointMax);
    }
    device.BoardMemoryProviderId=1;BoardProviderBind(&device);
    CHECK(device.Hwmon.BoardAllowed && device.Smu.BoardAllowed && stateBoardAllowed && stateBoardCalls>0);
    device.Hwmon.Online=device.Smu.Online=TRUE;
    query(&device,&caps);CHECK(caps.Flags==31 && caps.ProviderId==1);
    CHECK(caps.GpuPointCount==16 && caps.GpuStepMHz==100 && caps.GpuMinMHz==500 && caps.GpuMaxMHz==2000);
    CHECK(caps.GpuPoints[5].MHz==1000 && caps.GpuPoints[5].Mv==820 && caps.GpuPoints[5].Vid==116);
    CHECK(caps.GpuPoints[15].Mv==1000 && caps.GpuDefaultMaxMHz==2000);
    /* ABI 4+: full 50 MHz grid (31 qualified + 6 OC points) appended at offset 768. */
    CHECK(caps.AbiVersion==5 && caps.FineGpuStepMHz==50 && caps.FineGpuPointCount==31 && caps.FineOcPointCount==6 && !caps.FineReserved0);
    CHECK(caps.FineGpuPoints[0].MHz==500 && caps.FineGpuPoints[0].Mv==820 && caps.FineGpuPoints[0].Vid==116);
    CHECK(caps.FineGpuPoints[10].MHz==1000 && caps.FineGpuPoints[10].Mv==820 && caps.FineGpuPoints[10].Vid==116);
    CHECK(caps.FineGpuPoints[11].MHz==1050 && caps.FineGpuPoints[11].Mv==830 && caps.FineGpuPoints[11].Vid==115);
    CHECK(caps.FineGpuPoints[27].MHz==1850 && caps.FineGpuPoints[27].Mv==976 && caps.FineGpuPoints[27].Vid==91);
    CHECK(caps.FineGpuPoints[30].MHz==2000 && caps.FineGpuPoints[30].Mv==1000 && caps.FineGpuPoints[30].Vid==88);
    CHECK(!caps.FineGpuPoints[31].MHz && !caps.FineGpuPoints[31].Mv && !caps.FineGpuPoints[31].Vid);
    CHECK(caps.FineOcPoints[0].MHz==2050 && caps.FineOcPoints[0].Mv==1025 && caps.FineOcPoints[0].Vid==84);
    CHECK(caps.FineOcPoints[3].MHz==2200 && caps.FineOcPoints[3].Mv==1050 && caps.FineOcPoints[3].Vid==80);
    CHECK(caps.FineOcPoints[4].MHz==2250 && caps.FineOcPoints[4].Mv==1063 && caps.FineOcPoints[4].Vid==77);
    CHECK(caps.FineOcPoints[5].MHz==2300 && caps.FineOcPoints[5].Mv==1075 && caps.FineOcPoints[5].Vid==76);
    CHECK(!caps.FineOcPoints[6].MHz && !caps.FineOcPoints[7].MHz);
    for(i=0;i<ARRAYSIZE(caps.ReservedV4);++i)CHECK(!caps.ReservedV4[i]);
    /* ABI 5: opt-in wide-UV and software socket-power ceiling bounds appended at offset 1280. */
    CHECK(caps.GpuWideMinMv==700 && caps.GpuWideUndervoltMv==300 && caps.CpuWideUvMaxSteps==40);
    CHECK(caps.PowerCapMinW==60 && caps.PowerCapMaxW==150 && caps.PowerCapStepW==5);
    CHECK(!caps.WideFlags && !caps.ReservedV5);
    CHECK(caps.CpuStockCoreCount==6 && caps.CpuCoreCount==8 && caps.CpuRefuseMv==1300);
    CHECK(caps.FanPresetCounts[0]==5 && caps.FanPresetCounts[1]==5 && caps.FanPresetCounts[2]==4);
    CHECK(caps.FanPresets[0][3].TempC==76 && caps.FanPresets[0][3].DutyPct==95);
    CHECK(caps.FanPresets[1][4].TempC==85 && caps.FanPresets[2][3].DutyPct==100);
    for(i=0;i<ARRAYSIZE(caps.Reserved);++i)CHECK(!caps.Reserved[i]);
    /* ABI 3+: the default CPU temperature cap (2026-11-04), inside the band the same reply names. */
    CHECK(caps.CpuDefaultTempC==87 && caps.CpuDefaultTempC>=caps.CpuTempMinC &&
          caps.CpuDefaultTempC<=caps.CpuTempMaxC);
    /* ABI 2+: the overclock envelopes, and no tier on a start that decided none. */
    CHECK(caps.OcTierCount==3 && !caps.OcTier && !caps.OcStoredTier && !caps.OcReason && !caps.OcBoard);
    CHECK(caps.OcTiers[0].GpuMaxMHz==2000 && caps.OcTiers[0].GpuMaxMv==1000 && caps.OcTiers[0].CpuMaxMHz==3500 &&
          caps.OcTiers[0].CpuUvMaxSteps==16);
    CHECK(caps.OcTiers[1].GpuMaxMHz==2200 && caps.OcTiers[1].GpuMaxMv==1050 && caps.OcTiers[1].CpuMaxMHz==3900 &&
          caps.OcTiers[1].CpuUvMaxSteps==40);
    CHECK(caps.OcTiers[2].GpuMaxMHz==2300 && caps.OcTiers[2].GpuMaxMv==1075 && caps.OcTiers[2].CpuMaxMHz==4100 &&
          caps.OcTiers[2].CpuUvMaxSteps==40);
    CHECK(caps.OcPoints[0].MHz==2100 && caps.OcPoints[0].Mv==1050 && caps.OcPoints[0].Vid==80);
    CHECK(caps.OcPoints[1].MHz==2200 && caps.OcPoints[1].Mv==1050 && caps.OcPoints[1].Vid==80);
    CHECK(caps.OcPoints[2].MHz==2300 && caps.OcPoints[2].Mv==1075 && caps.OcPoints[2].Vid==76);
    CHECK(caps.OcCpuMinUvSteps[0]==8 && caps.OcCpuMinUvSteps[1]==16 && caps.OcCpuMinUvSteps[4]==36 &&
          caps.OcCpuMinUvSteps[5]==40);
    if(argc==2){FILE* f=NULL;CHECK(fopen_s(&f,argv[1],"wb")==0);if(f){CHECK(fwrite(&caps,1,sizeof(caps),f)==sizeof(caps));CHECK(fclose(f)==0);}}
    /* An older reader asks for ABI 1, 2 or 3 in 768 bytes and gets an untouched tail past 768 bytes (0xA5 sentinel). */
    device.OcTier=2;device.OcStoredTier=2;device.OcReason=1;device.OcBoard=0x1234;
    device.Smu.WideUv=1;device.Cpu.WideUvActive=1;device.Dpm.PowerCapActiveW=85;
    query_abi(&device,&caps,1);CHECK(caps.Status==BC250_ESCAPE_STATUS_DONE && caps.AbiVersion==1 && caps.Flags==31);
    {const ULONG* w=(const ULONG*)&caps;for(i=139;i<192;++i)CHECK(!w[i]);for(i=192;i<328;++i)CHECK(w[i]==0xA5A5A5A5u);}
    query(&device,&caps);CHECK(caps.OcTier==2 && caps.OcStoredTier==2 && caps.OcReason==1 && caps.OcBoard==0x1234 && caps.AbiVersion==5);
    CHECK(caps.WideFlags==(BC250_BOARD_CAPS_WIDE_GPU|BC250_BOARD_CAPS_WIDE_CPU|BC250_BOARD_CAPS_WIDE_POWER_CAP));
    /* An ABI 2 reader (the control application of tester.36) gets the overclock words and no default cap. */
    query_abi(&device,&caps,2);CHECK(caps.Status==BC250_ESCAPE_STATUS_DONE && caps.AbiVersion==2 && caps.Flags==31);
    CHECK(caps.OcTier==2 && caps.OcTierCount==3 && !caps.CpuDefaultTempC);
    {const ULONG* w=(const ULONG*)&caps;for(i=171;i<192;++i)CHECK(!w[i]);for(i=192;i<328;++i)CHECK(w[i]==0xA5A5A5A5u);}
    /* An ABI 3 reader (768 bytes) gets the 100 MHz anchor table + CpuDefaultTempC and leaves bytes 768..1311 untouched. */
    query_abi(&device,&caps,3);CHECK(caps.Status==BC250_ESCAPE_STATUS_DONE && caps.AbiVersion==3 && caps.Flags==31 && caps.CpuDefaultTempC==87);
    {const ULONG* w=(const ULONG*)&caps;for(i=172;i<192;++i)CHECK(!w[i]);for(i=192;i<328;++i)CHECK(w[i]==0xA5A5A5A5u);}
    /* An ABI 4 reader (1280 bytes) gets the 50 MHz fine grid and leaves bytes 1280..1311 untouched. */
    query_abi(&device,&caps,4);CHECK(caps.Status==BC250_ESCAPE_STATUS_DONE && caps.AbiVersion==4 && caps.Flags==31 && caps.FineGpuPointCount==31);
    {const ULONG* w=(const ULONG*)&caps;for(i=320;i<328;++i)CHECK(w[i]==0xA5A5A5A5u);}
    /* Size/ABI mismatches and unknown ABIs are refused (and short refusals never write past their buffer). */
    query_abi_sized(&device,&caps,BC250_BOARD_CAPS_ABI3_SIZE,4);CHECK(caps.Status==BC250_ESCAPE_STATUS_REFUSED);
    {const ULONG* w=(const ULONG*)&caps;for(i=192;i<328;++i)CHECK(w[i]==0xA5A5A5A5u);}
    query_abi_sized(&device,&caps,BC250_BOARD_CAPS_ABI4_SIZE,5);CHECK(caps.Status==BC250_ESCAPE_STATUS_REFUSED);
    {const ULONG* w=(const ULONG*)&caps;for(i=320;i<328;++i)CHECK(w[i]==0xA5A5A5A5u);}
    query_abi_sized(&device,&caps,sizeof(caps),4);CHECK(caps.Status==BC250_ESCAPE_STATUS_REFUSED);
    query_abi_sized(&device,&caps,sizeof(caps),3);CHECK(caps.Status==BC250_ESCAPE_STATUS_REFUSED);
    query_abi(&device,&caps,6);CHECK(caps.Status==BC250_ESCAPE_STATUS_REFUSED);
    device.Hwmon.Online=device.Smu.Online=FALSE;
    query(&device,&caps);CHECK(caps.Flags==31);
    device.RetainedPowerPhase=1;query(&device,&caps);CHECK(caps.Flags==1);
    device.RetainedPowerPhase=0;device.Started=FALSE;query(&device,&caps);CHECK(caps.Flags==1);
    device.Smu.OcTier=2;device.Smu.WideUv=1;
    BoardProviderUnbind(&device);CHECK(!device.Hwmon.BoardAllowed && !device.Smu.BoardAllowed && !stateBoardAllowed);
    CHECK(!device.Smu.OcTier && !device.Smu.WideUv && !device.OcTier);
    memset(&caps,0,sizeof(caps));BoardProviderCaps(&device,&caps,sizeof(caps),0);CHECK(caps.Status==BC250_ESCAPE_STATUS_REFUSED);
    printf("%u checks, %u failures\n",checks,failures);return failures?1:0;
}
