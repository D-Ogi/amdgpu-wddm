/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host test of the monitor's and the application's exports (Bc250Dpm, Bc250VideoMemory, from 0.7.210
// Bc250DpmCurveEx and Bc250Cpu, and Bc250Fan for the case fan control). test-telemetry.ps1 pastes the real block from bc250kmd_cli.c where the marker
// below stands; the adapter-access helpers below replace the D3DKMT calls, so nothing here opens an
// adapter or sends an escape. What the two new exports must get right and this test holds them to: the escape
// flag per operation (a software snapshot for the curve and for a CPU READ, HardwareAccess for a CPU write), the
// generation a write carries, and the refusal of a malformed request before any escape is sent.
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bc250kmd_escape.h"
#include "nagi_telemetry.h"
#ifndef NT_SUCCESS
#define NT_SUCCESS(s) ((LONG)(s)>=0)
#endif
#define BC250_CONTROL_API
#define BC250_DEFAULT_HWID L"fixture"
// The pasted block is one part of bc250kmd_cli.c. Functions outside that part read the name tables of the oc commands
// that it declares, so nothing in this file reads them. clang-cl reports that under /W4, cl does not.
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-const-variable"
#pragma clang diagnostic ignored "-Wunneeded-internal-declaration"
#endif
static int keepLegacy, actionEnds;
static ULONG actionFlag;
#define BeginBoardAction(flag) BoardCapabilityRequired((actionFlag = (flag)))
#define EndControlAction() ((void)++actionEnds)
// ACTUAL_TELEMETRY
#ifdef __clang__
#pragma clang diagnostic pop
#endif
static int escapeMode, escapeCalls, statsMode, statsCalls, adapterMode, curveMode, cpuMode;
static int dpmCalls, hwmonMode, hwmonCalls;
static int escapeHardware = -1;         // the flag the last escape asked for: 0 software, 1 HardwareAccess
static unsigned escapeSize;
static BC250_ESCAPE_DPM sent;
static BC250_ESCAPE_DPM_CURVE sentCurve;
static BC250_ESCAPE_CPU sentCpu;
static BC250_ESCAPE_FAN sentFan;
static NTSTATUS TelemetryTune(BC250_ESCAPE_DPM_TUNE *t, unsigned size);
static NTSTATUS TelemetryGet(void *data, unsigned size);
static NTSTATUS TelemetryHwmon(BC250_ESCAPE_HWMON *h);
static int fanMode;
static BC250_ESCAPE_BOARD_CAPS boardFixture;
static int boardMode, boardCalls;
static WCHAR adapterId[64];
static ULONG segmentCount = 3;
// The lab layout (driver/kmd/wddm.c WddmQuerySegment4): application local, aperture, table local.
static const struct { ULONG Aperture; ULONGLONG Resident, Committed, Limit; } g_Segments[10] = {
    { 0, 300ull << 20, 280ull << 20, 2048ull << 20 },
    { 1, 64ull << 20, 64ull << 20, 256ull << 20 },
    { 0, 16ull << 20, 16ull << 20, 32ull << 20 },
    { 0, 1, 1, 1 }, { 0, 1, 1, 1 }, { 0, 1, 1, 1 }, { 0, 1, 1, 1 }, { 0, 1, 1, 1 },
    { 1, 5, 5, ~0ull }, { 0, 7, 7, 9 },
};
// The curve and the CPU surface, answered like the firmware would: the request as it arrived is kept for the
// assertions, and the reply carries the fields the window reads.
static NTSTATUS TelemetryCurve(BC250_ESCAPE_DPM_CURVE *c)
{
    unsigned i;
    sentCurve = *c;
    if (curveMode == 1) return (NTSTATUS)0xC00000A3;            // a KMD before 0.7.210
    if (curveMode == 2) return 0;                               // untouched: UNKNOWN_COMMAND
    c->Status = BC250_ESCAPE_STATUS_DONE; c->Version = 0x000700D2u;
    c->Flags = BC250_DPM_CURVE_FLAG_VALID | BC250_DPM_CURVE_FLAG_GOVERNING;
    c->FirstMHz = 1000; c->StepMHz = 100; c->Points = BC250_DPM_CURVE_POINTS;
    for (i = 0; i < BC250_DPM_CURVE_POINTS; i++) {
        c->ActiveMv[i] = 820 + i * 10; c->DefaultMv[i] = 820 + i * 18; c->FloorMv[i] = 820 + i * 8;
    }
    c->Serial = 3; c->Level = 5; c->LevelMHz = 1000; c->LevelMv = 820; c->TemperatureMc = 67500;
    if (curveMode == 3) { c->Status = BC250_ESCAPE_STATUS_REFUSED; c->NtStatus = 0xC000000Du; }
    if (curveMode == 4) { c->Status = BC250_ESCAPE_STATUS_REFUSED; c->NtStatus = 0; }
    if (curveMode == 5) c->AbiVersion = 2;
    if (curveMode == 6) c->Op = 9;
    return 0;
}
static NTSTATUS TelemetryCpu(BC250_ESCAPE_CPU *c)
{
    sentCpu = *c;
    if (cpuMode == 1) return (NTSTATUS)0xC00000A3;
    if (cpuMode == 2) return 0;
    c->Status = BC250_ESCAPE_STATUS_DONE; c->Version = 0x000700D2u;
    c->Flags = BC250_CPU_FLAG_VALID | BC250_CPU_FLAG_TUNE_ON | BC250_CPU_FLAG_QUEUE3_PROVEN;
    c->VoltageMv = 1050; c->CapC = 100; c->Cores = 6; c->Threads = 12; c->CoreMask = 0x77;
    c->BaselineMaxMHz = 3600; c->TemperatureMc = 61000;
    if (cpuMode == 3) { c->Status = BC250_ESCAPE_STATUS_REFUSED; c->NtStatus = 0xC0000061u; }
    if (cpuMode == 4) { c->Status = BC250_ESCAPE_STATUS_REFUSED; c->NtStatus = 0; }
    if (cpuMode == 5) c->Command = 21;
    /* A driver of 0.7.212 or older: a KEEP that does not carry HardwareAccess is refused at the gate with
       STATUS_INVALID_PARAMETER and the build in Version; every other operation is answered as above. */
    if (cpuMode == 6 && !escapeHardware && c->Op == BC250_CPU_OP_KEEP) {
        memset(c, 0, sizeof(*c));
        c->Status = BC250_ESCAPE_STATUS_REFUSED; c->NtStatus = 0xC000000Du; c->Version = 0x000700D4u;
    }
    return 0;
}
static NTSTATUS TelemetryFan(BC250_ESCAPE_FAN *f)
{
    sentFan = *f;
    if (fanMode == 1) return (NTSTATUS)0xC00000A3;
    if (fanMode == 2) return 0;                                 // untouched: UNKNOWN_COMMAND
    f->Status = BC250_ESCAPE_STATUS_DONE; f->Version = 0x000700D2u;
    f->Flags = BC250_FAN_FLAG_ENABLED | BC250_FAN_FLAG_CONTROLLING;
    f->State = 2; f->Rpm = 1180; f->Generation = 77;
    if (fanMode == 3) { f->Status = BC250_ESCAPE_STATUS_NOT_ADMIN; f->NtStatus = 0xC0000022u; }
    if (fanMode == 4) { f->Status = BC250_ESCAPE_STATUS_REFUSED; f->NtStatus = 0; }
    if (fanMode == 5) f->AbiVersion = 2;
    if (fanMode == 6) f->Op = 9;
    if (fanMode == 7) { f->Error = 5; f->NtStatus = 0xC000000Du; }
    return 0;
}
// The same shape as the DLL: one function with the flag, and TelemetryEscape as its software-only wrapper, so
// that the test sees exactly which flag each export asked for.
static void UmaMockBlock(unsigned char *b, unsigned long mib)
{
 memset(b,0,28);b[0]=0x41;b[1]=0x50;b[2]=0x43;b[3]=0x42;
 b[26]=(unsigned char)mib;b[27]=(unsigned char)(mib>>8);b[4]=(unsigned char)(b[26]+b[27]);
}
static int umaMode, umaHardwareCalls;
static BC250_ESCAPE_BOARD_MEMORY sentUma;
static NTSTATUS TelemetryUma(BC250_ESCAPE_BOARD_MEMORY* u)
{
 sentUma=*u;if(escapeHardware)umaHardwareCalls++;
 if(u->Op==BC250_BOARD_MEMORY_OP_PROBE){
  BC250_ESCAPE_BOARD_MEMORY_PROBE* p=(BC250_ESCAPE_BOARD_MEMORY_PROBE*)u;
  if(umaMode==1)return 0;
  p->Status=BC250_ESCAPE_STATUS_DONE;p->Reason=BC250_BOARD_MEMORY_REASON_READ;p->Flags=BC250_BOARD_MEMORY_SUPPORTED;
  p->SlotCount=28;p->OffsetCount=0;p->SlotBlock[0]=0x24;p->RtcCount[3]=1;p->RtcValue[3]=0x80;
  if(umaMode==2){p->Status=BC250_ESCAPE_STATUS_REFUSED;p->NtStatus=0xC0000022u;}
  if(umaMode==3)p->Magic=0;
  if(umaMode==4)p->Reserved[2]=1;
  if(umaMode==5){p->Flags=0;p->Reason=BC250_BOARD_MEMORY_REASON_BOARD;p->Status=BC250_ESCAPE_STATUS_REFUSED;p->NtStatus=0xC00000BBu;}
  if(umaMode==6)p->Flags=0;
  return 0;
 }
 if(umaMode==1)return 0;
 if(umaMode==2)return (NTSTATUS)0xC00000A3;
 u->Status=BC250_ESCAPE_STATUS_DONE;u->Flags=BC250_BOARD_MEMORY_ACTIVE_VALID|BC250_BOARD_MEMORY_SUPPORTED;
 u->ProviderId=BC250_BOARD_MEMORY_PROVIDER_BC250_ABL;u->AllowedMiB[0]=8192;u->AllowedMiB[1]=12288;u->NeedsRestart=1;
 u->ActiveBytes=12ull<<30;u->Reason=BC250_BOARD_MEMORY_REASON_NO_TRANSPORT;
 if(umaMode==3)u->Magic^=1;
 if(umaMode==4)u->AbiVersion++;
 if(umaMode==5)u->Op=9;
 if(umaMode==6)u->Flags=32;
 if(umaMode==7)u->Reason=99;
 if(umaMode==8)u->Reserved[7]=1;
 if(umaMode==9){u->Status=BC250_ESCAPE_STATUS_REFUSED;u->NtStatus=0xC0000022u;}
 if(umaMode>=10 && umaMode<=13){u->Reason=BC250_BOARD_MEMORY_REASON_READY;u->Flags|=BC250_BOARD_MEMORY_READ_VALID|BC250_BOARD_MEMORY_WRITE_ALLOWED;u->RequestedMiB=u->Op==BC250_BOARD_MEMORY_OP_SET?sentUma.RequestedMiB:8192;UmaMockBlock(u->ObservedBlock,u->RequestedMiB);}
 if(umaMode==11){u->Flags|=BC250_BOARD_MEMORY_BACKUP_VALID;u->PreviousMiB=8192;}
 if(umaMode==12)u->Reason=BC250_BOARD_MEMORY_REASON_NO_TRANSPORT;
 if(umaMode==13)u->Flags&=~BC250_BOARD_MEMORY_READ_VALID;
 if(umaMode==14) {u->Flags=0;u->ProviderId=0;u->AllowedMiB[0]=u->AllowedMiB[1]=u->NeedsRestart=0;u->ActiveBytes=0;u->Reason=BC250_BOARD_MEMORY_REASON_BOARD;}
 if(umaMode==15)u->ProviderId=0;
 if(umaMode==16)u->ProviderId=2;
 if(umaMode==17)u->AllowedMiB[1]=14336;
 if(umaMode==18)u->NeedsRestart=0;
 if(umaMode==19)u->Flags=BC250_BOARD_MEMORY_READ_VALID|BC250_BOARD_MEMORY_WRITE_ALLOWED;
 if(umaMode==20)u->AbiVersion=1;
 if(umaMode==21)u->Reason=BC250_BOARD_MEMORY_REASON_BOARD;
 if(umaMode>=22 && umaMode<=27){
  u->Reason=BC250_BOARD_MEMORY_REASON_READY;u->Flags|=BC250_BOARD_MEMORY_READ_VALID|BC250_BOARD_MEMORY_WRITE_ALLOWED;
  u->RequestedMiB=u->Op==BC250_BOARD_MEMORY_OP_SET?sentUma.RequestedMiB:8192;
  UmaMockBlock(u->ObservedBlock,u->RequestedMiB);
  if(escapeHardware){
   if(umaMode==22)u->ResultCode=-5;
   if(umaMode==23)u->RequestedMiB=8192;
   if(umaMode==24)u->ObservedBlock[4]++;
   if(umaMode==25){u->ObservedBlock[6]=1;u->ObservedBlock[4]++;}
   if(umaMode==26){u->Flags&=~BC250_BOARD_MEMORY_WRITE_ALLOWED;u->Reason=BC250_BOARD_MEMORY_REASON_UNKNOWN_STATE;u->Status=BC250_ESCAPE_STATUS_REFUSED;u->NtStatus=0xC00000A3u;}
   if(umaMode==27)u->ResultCode=1;
  }
 }
 return 0;
}
static NTSTATUS TelemetryEscapeFlags(void *data, unsigned size, int hardware)
{
    BC250_ESCAPE *head = data;
    BC250_ESCAPE_DPM *d = data;
    if (head->Command == BC250_ESCAPE_RUN_BOARD_CAPS) {
        BC250_ESCAPE_BOARD_CAPS *c = data;
        boardCalls++;
        if ((size != sizeof(*c) && size != BC250_BOARD_CAPS_ABI4_SIZE && size != BC250_BOARD_CAPS_ABI3_SIZE) || hardware)
            return (NTSTATUS)0xC000000D;
        if (boardMode == 1) return 0; /* old driver: unchanged UNKNOWN */
        if (boardMode == 7) { /* a driver older than ABI 2: refuses 1312/1280 B and ABI 3/2, answers ABI 1 */
            unsigned i; ULONG *w = (ULONG *)c;
            if (size != BC250_BOARD_CAPS_ABI3_SIZE) return (NTSTATUS)0xC000000D;
            if (c->AbiVersion != 1) { c->Status = BC250_ESCAPE_STATUS_REFUSED; c->NtStatus = (ULONG)0xC000000D; return 0; }
            memcpy(c, &boardFixture, BC250_BOARD_CAPS_ABI3_SIZE); c->AbiVersion = 1;
            for (i = 139; i < BC250_BOARD_CAPS_ABI3_SIZE / sizeof(ULONG); ++i) w[i] = 0;
            return 0;
        }
        if (boardMode == 8) { memcpy(c, &boardFixture, size); c->OcPoints[1].Mv = 1000; return 0; } /* a falling overclock point */
        if (boardMode == 9) { memcpy(c, &boardFixture, size); c->AbiVersion = 1; return 0; }        /* ABI 1 with overclock words */
        if (boardMode == 10) { /* a driver of ABI 2 (tester.36): refuses 1312/1280 B and ABI 3, answers ABI 2 */
            if (size != BC250_BOARD_CAPS_ABI3_SIZE) return (NTSTATUS)0xC000000D;
            if (c->AbiVersion != 2) { c->Status = BC250_ESCAPE_STATUS_REFUSED; c->NtStatus = (ULONG)0xC000000D; return 0; }
            memcpy(c, &boardFixture, BC250_BOARD_CAPS_ABI3_SIZE); c->AbiVersion = 2; c->CpuDefaultTempC = 0;
            return 0;
        }
        if (boardMode == 11) { memcpy(c, &boardFixture, size); c->CpuDefaultTempC = c->CpuTempMaxC + 1; return 0; } /* out of the band */
        if (boardMode == 12) { memcpy(c, &boardFixture, size); c->AbiVersion = 2; return 0; }       /* ABI 2 with a default cap */
        if (boardMode == 13) { /* a driver of ABI 3 (tester.39v8): refuses 1312/1280 B, answers ABI 3 in 768 B */
            if (size != BC250_BOARD_CAPS_ABI3_SIZE) return (NTSTATUS)0xC000000D;
            memcpy(c, &boardFixture, BC250_BOARD_CAPS_ABI3_SIZE); c->AbiVersion = 3;
            return 0;
        }
        if (boardMode == 14) { memcpy(c, &boardFixture, size); c->FineGpuPoints[1].Mv = 800; return 0; } /* fine point below min */
        if (boardMode == 15) { /* a driver of ABI 4 (Wave 3D): refuses 1312 B, answers ABI 4 in 1280 B */
            if (size != BC250_BOARD_CAPS_ABI4_SIZE) return (NTSTATUS)0xC000000D;
            memcpy(c, &boardFixture, BC250_BOARD_CAPS_ABI4_SIZE); c->AbiVersion = 4;
            return 0;
        }
        if (boardMode == 16) { memcpy(c, &boardFixture, size); c->PowerCapStepW = 7; return 0; } /* bad power-cap step */
        if (boardMode == 17) { memcpy(c, &boardFixture, size); c->WideFlags = 8; return 0; } /* unknown wide flag */
        memcpy(c, &boardFixture, size);
        if (size == BC250_BOARD_CAPS_ABI3_SIZE) c->AbiVersion = 3;
        else if (size == BC250_BOARD_CAPS_ABI4_SIZE) c->AbiVersion = 4;
        if (boardMode == 2) { memset(c, 0, size); c->Magic=BC250_ESCAPE_MAGIC; c->Command=33; c->AbiVersion=1; c->Reason=1; }
        if (boardMode == 3) c->GpuPointCount = 17;
        if (boardMode == 4) c->Reserved[0] = 1;
        if (boardMode == 5) { c->Reason=2; c->Flags=1; }
        if (boardMode == 6) { c->Status=BC250_ESCAPE_STATUS_REFUSED; c->NtStatus=1; }
        return 0;
    }
    escapeHardware = hardware;
    escapeCalls++; escapeSize = size;
    if (head->Command == NAGI_ESCAPE_GET_TELEMETRY) return TelemetryGet(data, size);
    if (head->Command == BC250_ESCAPE_RUN_HWMON) return TelemetryHwmon(data);
    if (head->Command == BC250_ESCAPE_RUN_DPM_TUNE) return TelemetryTune(data, size);
    if (head->Command == BC250_ESCAPE_RUN_DPM_CURVE) return TelemetryCurve(data);
    if (head->Command == BC250_ESCAPE_RUN_CPU) return TelemetryCpu(data);
    if (head->Command == BC250_ESCAPE_RUN_FAN) return TelemetryFan(data);
    if (head->Command == BC250_ESCAPE_RUN_BOARD_MEMORY) return TelemetryUma(data);
    dpmCalls++;
    sent = *d;
    if (escapeMode == 1) return (NTSTATUS)0xC00000A3;          // a KMD before the DPM escape
    if (escapeMode == 2) return 0;                             // untouched: UNKNOWN_COMMAND
    d->Status = BC250_ESCAPE_STATUS_DONE; d->Version = 0x000700B1u;
    d->Flags = BC250_DPM_FLAG_TEMPERATURE | BC250_DPM_FLAG_CLOCK | BC250_DPM_FLAG_HW_BUSY;
    d->TemperatureMc = 67500; d->ObservedMHz = 1000; d->BusyPermille = 910; d->BusyAvgPermille = 880;
    if (size >= BC250_DPM_ABI3_SIZE) {                        // ABI 3+ (0.7.215): the SMU metrics tail
        BC250_ESCAPE_DPM_EX *x = data;
        x->Metrics.MetricsState = BC250_DPM_METRICS_OK; x->Metrics.MetricsReads = 12;
        x->Metrics.SocketPowerMw = 78000; x->Metrics.SocketPowerAvgMw = 77400;
        d->Flags |= BC250_DPM_FLAG_POWER;
    }
    if (size == BC250_DPM_ABI4_SIZE) {                        // ABI 4: software power-cap tail
        BC250_ESCAPE_DPM_V4 *v = data;
        v->PowerCapW = 85; v->PowerCapMHz = 1700; v->PowerSteps = 3; v->PowerReleases = 1;
        d->Flags |= BC250_DPM_FLAG_POWER_CAP;
    }
    if (escapeMode == 3) { d->Status = BC250_ESCAPE_STATUS_REFUSED; d->NtStatus = 0xC000000Du; }
    if (escapeMode == 4) { d->Status = BC250_ESCAPE_STATUS_REFUSED; d->NtStatus = 0; }
    if (escapeMode == 5) d->AbiVersion = 2;
    if (escapeMode == 6) d->Command = 21;
    return 0;
}
static NTSTATUS TelemetryEscape(void *data, unsigned size)
{
    return TelemetryEscapeFlags(data, size, 0);
}
static NTSTATUS TelemetryAdapter(const WCHAR *wantedId, LUID *luid, ULONGLONG *dedicated)
{
    wcsncpy_s(adapterId, 64, wantedId, _TRUNCATE);
    if (adapterMode == 1) return (NTSTATUS)0xC000000E;
    luid->LowPart = 0x032FD8C0u; luid->HighPart = 1;
    if (adapterMode != 2) *dedicated = 2080ull << 20;         // mode 2: GETSEGMENTSIZE refused, stays 0
    return 0;
}
static NTSTATUS TelemetryStatistics(D3DKMT_QUERYSTATISTICS *query)
{
    statsCalls++;
    if (query->AdapterLuid.LowPart != 0x032FD8C0u || query->AdapterLuid.HighPart != 1) return (NTSTATUS)0xC000000D;
    if (query->Type == D3DKMT_QUERYSTATISTICS_ADAPTER) {
        if (statsMode == 1) return (NTSTATUS)0xC0000001;
        query->QueryResult.AdapterInformation.NbSegments = segmentCount;
        return 0;
    }
    if (query->Type != D3DKMT_QUERYSTATISTICS_SEGMENT || query->QuerySegment.SegmentId >= 10) return (NTSTATUS)0xC000000D;
    if (statsMode == 2 && query->QuerySegment.SegmentId == 1) return (NTSTATUS)0xC0000001;
    query->QueryResult.SegmentInformation.Aperture = g_Segments[query->QuerySegment.SegmentId].Aperture;
    query->QueryResult.SegmentInformation.BytesResident = g_Segments[query->QuerySegment.SegmentId].Resident;
    query->QueryResult.SegmentInformation.BytesCommitted = g_Segments[query->QuerySegment.SegmentId].Committed;
    query->QueryResult.SegmentInformation.CommitLimit = g_Segments[query->QuerySegment.SegmentId].Limit;
    return 0;
}
static int checks, failures;
static void Check(int ok, int line, const char *text) { checks++; if (!ok) { failures++; printf("FAIL line %d: %s\n", line, text); } }
#define CHECK(x) Check((x), __LINE__, #x)

// Each transport refusal spoils the buffer. A retry must build a clean request from the caller's fields.
static const unsigned tuneSizes[] = {200, 184, 152, 120};
static unsigned tuneCalls, tuneLimit;
static BC250_ESCAPE_DPM_TUNE tuneInput;
static enum TuneReply {
    TuneOk, TuneUnknown, TuneTransportDenied, TuneDenied, TuneStale, TuneStopped, TuneBadFloor, TuneBadCap,
    TuneBadZone, TuneBadMagic, TuneBadCommand, TuneBadOp, TuneBadAbi
} tuneReply;

static NTSTATUS TelemetryTune(BC250_ESCAPE_DPM_TUNE *t, unsigned size)
{
    unsigned index = tuneCalls++;
    CHECK(index < 4 && size == tuneSizes[index]);
    if (index >= 4 || size != tuneSizes[index]) return (NTSTATUS)0xC00000A3;
    CHECK(escapeHardware == 0 && actionEnds == 0);
    CHECK(boardCalls == (tuneInput.Op != BC250_DPM_TUNE_OP_READ));
    tuneInput.AbiVersion = 4 - index;
    CHECK(memcmp(t, &tuneInput, size) == 0);
    if (size > tuneLimit) {
        memset(t, 0xCC, size);
        return (NTSTATUS)0xC000000D;
    }
    if (tuneReply == TuneTransportDenied) return (NTSTATUS)0xC0000022;
    if (tuneReply == TuneUnknown) return 0;
    t->Status = BC250_ESCAPE_STATUS_DONE;
    t->Version = 0x000700D8u;
    t->Generation = 0x100000042ull;
    switch (tuneReply) {
    case TuneDenied: t->Status = BC250_ESCAPE_STATUS_NOT_ADMIN; t->NtStatus = 0xC0000022u; break;
    case TuneStale: t->Status = BC250_ESCAPE_STATUS_REFUSED; t->NtStatus = 0xC000022Du; break;
    case TuneStopped: t->Status = BC250_ESCAPE_STATUS_REFUSED; t->NtStatus = 0xC0000184u; break;
    case TuneBadFloor: t->Status = BC250_ESCAPE_STATUS_REFUSED; t->NtStatus = 0xC000000Du; t->Error = 6; break;
    case TuneBadCap: t->Status = BC250_ESCAPE_STATUS_REFUSED; t->NtStatus = 0xC000000Du; t->Error = 9; break;
    case TuneBadZone: t->Status = BC250_ESCAPE_STATUS_REFUSED; t->NtStatus = 0xC000000Du; t->Error = 8; break;
    case TuneBadMagic: t->Magic = 0; break;
    case TuneBadCommand: t->Command = 21; break;
    case TuneBadOp: t->Op ^= 1; break;
    case TuneBadAbi: ++t->AbiVersion; break;
    default: break;
    }
    return 0;
}

static LONG TryTune(const BC250_DPM_TUNE_REQUEST *r, unsigned limit, enum TuneReply reply, unsigned attempts)
{
    BC250_ESCAPE_DPM_TUNE out;
    LONG status;
    int write = r->Op != BC250_DPM_TUNE_OP_READ;
    memset(&tuneInput, 0, sizeof(tuneInput));
    tuneInput.Magic = BC250_ESCAPE_MAGIC;
    tuneInput.Command = 26;
    tuneInput.Status = BC250_ESCAPE_STATUS_UNKNOWN_COMMAND;
    tuneInput.Op = r->Op;
    if (write) tuneInput.ExpectedGeneration = r->ExpectedGeneration;
    switch (r->Op) {
    case BC250_DPM_TUNE_OP_THRESHOLDS:
        tuneInput.UpPermille = r->UpPermille; tuneInput.TargetPermille = r->TargetPermille;
        tuneInput.DownPermille = r->DownPermille; tuneInput.DownHoldMs = r->DownHoldMs;
        break;
    case BC250_DPM_TUNE_OP_FLOOR: tuneInput.FloorMHz = r->FloorMHz; break;
    case BC250_DPM_TUNE_OP_THERMAL:
        tuneInput.HotStepMs = r->HotStepMs; tuneInput.SoftReleaseDeltaMc = r->SoftReleaseDeltaMc;
        tuneInput.SoftReleaseStepMs = r->SoftReleaseStepMs;
        tuneInput.ZoneDeltaMc = r->ZoneDeltaMc; tuneInput.ZoneStepMs = r->ZoneStepMs;
        tuneInput.ZoneLeadMs = r->ZoneLeadMs;
        break;
    case BC250_DPM_TUNE_OP_POWER_CAP: tuneInput.PowerCapW = r->PowerCapW; break;
    }
    tuneLimit = limit; tuneReply = reply; tuneCalls = 0;
    boardCalls = escapeCalls = actionEnds = 0; actionFlag = 0;
    memset(&out, 0xA5, sizeof(out));
    status = Bc250DpmTune(r, &out, sizeof(out));
    CHECK(tuneCalls == attempts && escapeCalls == (int)attempts);
    CHECK(boardCalls == write && actionFlag == (write ? BC250_BOARD_CAPS_GPU : 0));
    CHECK(actionEnds == (write && attempts != 0));
    if (reply == TuneBadFloor) CHECK(out.Error == 6);
    if (reply == TuneBadCap) CHECK(out.Error == 9);
    if (reply == TuneBadZone) CHECK(out.Error == 8);
    if (!attempts || reply == TuneTransportDenied || reply >= TuneBadMagic ||
        (reply == TuneOk && attempts <= 4 && tuneSizes[attempts - 1] > limit)) {
        BC250_ESCAPE_DPM_TUNE empty = { 0 };
        CHECK(memcmp(&out, &empty, sizeof(out)) == 0);
    }
    if (status == 0 && attempts && attempts <= 4) {
        unsigned size = tuneSizes[attempts - 1];
        CHECK(out.Generation == 0x100000042ull && out.AbiVersion == 5 - attempts);
        CHECK(memcmp((unsigned char *)&out + size, (unsigned char *)&tuneInput + size, sizeof(out) - size) == 0);
    }
    return status;
}

static void TestDpmTune(void)
{
    const LONG invalid = (LONG)0xC000000D, unsupported = (LONG)0xC00000BB;
    BC250_DPM_TUNE_REQUEST r = {0};
    BC250_ESCAPE_DPM_TUNE out;
    unsigned i;
    CHECK(sizeof(r) == 72 && sizeof(out) == 200);
    CHECK(offsetof(BC250_DPM_TUNE_REQUEST, Size) == 0 && offsetof(BC250_DPM_TUNE_REQUEST, Op) == 4);
    CHECK(offsetof(BC250_DPM_TUNE_REQUEST, UpPermille) == 8 && offsetof(BC250_DPM_TUNE_REQUEST, TargetPermille) == 12);
    CHECK(offsetof(BC250_DPM_TUNE_REQUEST, DownPermille) == 16 && offsetof(BC250_DPM_TUNE_REQUEST, DownHoldMs) == 20);
    CHECK(offsetof(BC250_DPM_TUNE_REQUEST, FloorMHz) == 24 && offsetof(BC250_DPM_TUNE_REQUEST, HotStepMs) == 28);
    CHECK(offsetof(BC250_DPM_TUNE_REQUEST, SoftReleaseDeltaMc) == 32 && offsetof(BC250_DPM_TUNE_REQUEST, SoftReleaseStepMs) == 36);
    CHECK(offsetof(BC250_DPM_TUNE_REQUEST, ZoneDeltaMc) == 40 && offsetof(BC250_DPM_TUNE_REQUEST, ZoneStepMs) == 44);
    CHECK(offsetof(BC250_DPM_TUNE_REQUEST, ZoneLeadMs) == 48 && offsetof(BC250_DPM_TUNE_REQUEST, PowerCapW) == 52);
    CHECK(offsetof(BC250_DPM_TUNE_REQUEST, Reserved) == 56 && offsetof(BC250_DPM_TUNE_REQUEST, ExpectedGeneration) == 64);
    CHECK(offsetof(BC250_ESCAPE_DPM_TUNE, Error) == 52 && offsetof(BC250_ESCAPE_DPM_TUNE, ExpectedGeneration) == 104);
    CHECK(offsetof(BC250_ESCAPE_DPM_TUNE, HotStepMs) == 120 && offsetof(BC250_ESCAPE_DPM_TUNE, ZoneDeltaMc) == 152);
    CHECK(offsetof(BC250_ESCAPE_DPM_TUNE, PowerCapW) == 184);

    boardMode = boardCalls = escapeCalls = actionEnds = 0;
    r.Size = sizeof(r); r.Op = BC250_DPM_TUNE_OP_RESET;
    CHECK(Bc250DpmTune(NULL, &out, sizeof(out)) == invalid);
    CHECK(Bc250DpmTune(&r, NULL, sizeof(out)) == invalid);
    CHECK(Bc250DpmTune(&r, &out, 184) == invalid);
    CHECK(Bc250DpmTune(&r, &out, 201) == invalid);
    r.Size = 71; CHECK(Bc250DpmTune(&r, &out, sizeof(out)) == invalid);
    r.Size = 73; CHECK(Bc250DpmTune(&r, &out, sizeof(out)) == invalid);
    r.Size = sizeof(r);
    for (i = 0; i < 2; ++i) {
        r.Reserved[i] = 1; CHECK(Bc250DpmTune(&r, &out, sizeof(out)) == invalid);
        r.Reserved[i] = 0;
    }
    r.Op = 6; CHECK(Bc250DpmTune(&r, &out, sizeof(out)) == invalid);
    CHECK(!boardCalls && !escapeCalls && !actionEnds);

    // Nonzero values in every group expose any field copied for the wrong operation.
    r.ExpectedGeneration = 0x1234567887654321ull;
    r.UpPermille = 900; r.TargetPermille = 800; r.DownPermille = 650; r.DownHoldMs = 200;
    r.FloorMHz = 1200; r.HotStepMs = 250; r.SoftReleaseDeltaMc = 4000; r.SoftReleaseStepMs = 2000;
    r.ZoneDeltaMc = 1000; r.ZoneStepMs = 750; r.ZoneLeadMs = 15000; r.PowerCapW = 95;
    boardMode = 2;
    r.Op = BC250_DPM_TUNE_OP_READ;
    CHECK(TryTune(&r, 200, TuneOk, 1) == 0);
    for (r.Op = BC250_DPM_TUNE_OP_THRESHOLDS; r.Op <= BC250_DPM_TUNE_OP_POWER_CAP; ++r.Op)
        CHECK(TryTune(&r, 200, TuneOk, 0) == (LONG)0xC00000A3);
    boardMode = 0;
    r.Op = BC250_DPM_TUNE_OP_READ;
    for (i = 0; i < 4; ++i) CHECK(TryTune(&r, tuneSizes[i], TuneOk, i + 1) == 0);
    CHECK(TryTune(&r, 0, TuneOk, 4) == invalid);
    r.Op = BC250_DPM_TUNE_OP_THRESHOLDS;
    CHECK(TryTune(&r, 200, TuneOk, 1) == 0);
    r.Op = BC250_DPM_TUNE_OP_RESET;
    CHECK(TryTune(&r, 200, TuneOk, 1) == 0);
    r.Op = BC250_DPM_TUNE_OP_FLOOR;
    CHECK(TryTune(&r, 120, TuneOk, 4) == 0);
    CHECK(TryTune(&r, 200, TuneUnknown, 1) == unsupported);
    CHECK(TryTune(&r, 184, TuneTransportDenied, 2) == (LONG)0xC0000022);
    CHECK(TryTune(&r, 200, TuneDenied, 1) == (LONG)0xC0000022);
    CHECK(TryTune(&r, 200, TuneStale, 1) == (LONG)0xC000022D);
    CHECK(TryTune(&r, 200, TuneStopped, 1) == (LONG)0xC0000184);
    CHECK(TryTune(&r, 200, TuneBadMagic, 1) == invalid);
    CHECK(TryTune(&r, 200, TuneBadCommand, 1) == invalid);
    CHECK(TryTune(&r, 200, TuneBadOp, 1) == invalid);
    CHECK(TryTune(&r, 184, TuneBadAbi, 2) == invalid);
    // The transport accepted 184 bytes. A refusal in the reply must not send a third request.
    r.FloorMHz = 900; CHECK(TryTune(&r, 184, TuneBadFloor, 2) == invalid);
    r.Op = BC250_DPM_TUNE_OP_POWER_CAP;
    CHECK(TryTune(&r, 200, TuneOk, 1) == 0);
    CHECK(TryTune(&r, 184, TuneOk, 1) == unsupported);
    r.PowerCapW = 151; CHECK(TryTune(&r, 200, TuneBadCap, 1) == invalid);
    r.PowerCapW = 0; CHECK(TryTune(&r, 200, TuneOk, 1) == 0);
    r.Op = BC250_DPM_TUNE_OP_THERMAL;
    CHECK(TryTune(&r, 200, TuneOk, 1) == 0);
    CHECK(TryTune(&r, 184, TuneOk, 2) == 0);
    r.ZoneStepMs = r.ZoneLeadMs = 0;
    CHECK(TryTune(&r, 152, TuneOk, 2) == unsupported);
    r.ZoneDeltaMc = 0; r.ZoneStepMs = 200;
    CHECK(TryTune(&r, 152, TuneOk, 2) == unsupported);
    r.ZoneStepMs = 0; r.ZoneLeadMs = 50;
    CHECK(TryTune(&r, 152, TuneOk, 2) == unsupported);
    r.ZoneLeadMs = 0;
    // ABI 3 and 4 require a valid zone step, even when the zone is off.
    CHECK(TryTune(&r, 200, TuneBadZone, 1) == invalid);
    CHECK(TryTune(&r, 152, TuneOk, 3) == 0);
    CHECK(TryTune(&r, 120, TuneOk, 3) == unsupported);
}

static struct nagi_telemetry_header sentTelemHdr;
static unsigned telemTotal = 4u, telemCalls, telemGrowTotal;
static unsigned telemEmitMemMask;
static int telemInvalidVramTotal;
static enum TelemReply {
    TelemOk, TelemOldKmdNotReady, TelemOldKmdNotReadyNoCopyback, TelemUnknown,
    TelemOldKmdZeroMagicNotSupported,
    TelemNewKmdNotSupported, TelemNewKmdNotSupportedNoCopyback,
    TelemNewKmdRefusedNotSupported, TelemNewKmdStopped,
    TelemTransportAccessDenied, TelemTransportUnsuccessful,
    TelemRefusedNt, TelemRefusedZero, TelemDoneWithNt,
    TelemRefusedPositiveNt, TelemDonePositiveNt,
    TelemGrowFailUnknown,
    TelemBadMagic, TelemBadCommand, TelemBadAbi, TelemBadHeaderBytes, TelemBadEntryBytes,
    TelemBadCapacity, TelemCountOverCapacity, TelemCountOverTotal
} telemReply;

static NTSTATUS TelemetryHwmon(BC250_ESCAPE_HWMON *h)
{
    hwmonCalls++;
    if (hwmonMode == 1) return (NTSTATUS)0xC00000A3;
    if (hwmonMode == 2) return 0; /* UNKNOWN_COMMAND */
    h->Status = BC250_ESCAPE_STATUS_DONE;
    h->Version = 0x000700D5u;
    h->Flags = BC250_HWMON_FLAG_VALID;
    h->FanPresentMask = 1u;
    h->RpmValidMask = 1u;
    h->Rpm[0] = 1200u;
    return 0;
}

static NTSTATUS TelemetryGet(void *data, unsigned size)
{
    struct nagi_telemetry_header *h = (struct nagi_telemetry_header *)data;
    struct nagi_telemetry_writer w;
    unsigned i, targetTotal;
    telemCalls++;
    sentTelemHdr = *h;
    CHECK(escapeHardware == 0);
    CHECK(h->magic == BC250_ESCAPE_MAGIC && h->command == NAGI_ESCAPE_GET_TELEMETRY);
    CHECK(h->status == BC250_ESCAPE_STATUS_UNKNOWN_COMMAND);
    CHECK(h->abi_version == NAGI_TELEMETRY_ABI_VERSION);
    CHECK(h->header_bytes == NAGI_TELEMETRY_HEADER_BYTES);
    CHECK(h->entry_bytes == NAGI_TELEMETRY_ENTRY_BYTES);
    if (telemReply == TelemOldKmdNotReady) {
        /* Real pre-Escape-41 KMD display.c:838: sets Status=REFUSED, leaves nt_status=0, returns DEVICE_NOT_READY. */
        h->status = BC250_ESCAPE_STATUS_REFUSED;
        return (NTSTATUS)0xC00000A3;
    }
    if (telemReply == TelemOldKmdNotReadyNoCopyback) {
        /* Same pre-Escape-41 KMD when dxgkrnl does not copy PrivateDriverData back on error. */
        return (NTSTATUS)0xC00000A3;
    }
    if (telemReply == TelemUnknown) return 0;
    if (telemReply == TelemOldKmdZeroMagicNotSupported) {
        h->magic = 0u;
        return (NTSTATUS)0xC00000BB;
    }
    if (telemReply == TelemNewKmdNotSupported) {
        /* Real new KMD telemetry.c:91-92: TelemetryWriteRefused(..., STATUS_NOT_SUPPORTED) + return STATUS_NOT_SUPPORTED. */
        h->status = BC250_ESCAPE_STATUS_REFUSED;
        h->nt_status = 0xC00000BBu;
        return (NTSTATUS)0xC00000BB;
    }
    if (telemReply == TelemNewKmdNotSupportedNoCopyback) {
        /* Real new KMD telemetry.c:92 when dxgkrnl does not copy PrivateDriverData back on error. */
        return (NTSTATUS)0xC00000BB;
    }
    if (telemReply == TelemTransportAccessDenied) return (NTSTATUS)0xC0000005;
    if (telemReply == TelemTransportUnsuccessful) return (NTSTATUS)0xC0000001;
    if (telemReply == TelemGrowFailUnknown && telemCalls >= 2u) {
        return 0; /* UNKNOWN_COMMAND on grown retry */
    }
    if (!nagi_telemetry_writer_init(&w, data, size)) return (NTSTATUS)0xC000000D;
    w.header->magic = BC250_ESCAPE_MAGIC;
    w.header->status = BC250_ESCAPE_STATUS_DONE;
    w.header->nt_status = 0u;
    w.header->adapter_luid = 0x00000001032FD8C0ull;
    w.header->epoch = 9ull;
    w.header->sequence = 123ull;
    w.header->copy_time_100ns = 987654321ull;
    targetTotal = (telemGrowTotal != 0u && telemCalls >= 2u) ? telemGrowTotal : telemTotal;
    if (telemEmitMemMask != 0u || telemInvalidVramTotal) {
        if (telemInvalidVramTotal) {
            (void)nagi_telemetry_emit_unavailable(&w, NAGI_TELEMETRY_VRAM_TOTAL, 0u,
                                                  NAGI_TELEMETRY_UNIT_BYTES, 0u, NAGI_TELEMETRY_AGE_UNKNOWN);
        } else if (telemEmitMemMask & (1u << 0)) {
            (void)nagi_telemetry_emit(&w, NAGI_TELEMETRY_VRAM_TOTAL, 0u, NAGI_TELEMETRY_UNIT_BYTES,
                                      NAGI_TELEMETRY_VALID, (nagi_telemetry_i64)(12ull << 30), 0u);
        }
        if (telemEmitMemMask & (1u << 1)) {
            (void)nagi_telemetry_emit(&w, NAGI_TELEMETRY_VRAM_USED, 0u, NAGI_TELEMETRY_UNIT_BYTES,
                                      NAGI_TELEMETRY_VALID, (nagi_telemetry_i64)(1024ull << 20), 0u);
        }
        if (telemEmitMemMask & (1u << 2)) {
            (void)nagi_telemetry_emit(&w, NAGI_TELEMETRY_GTT_TOTAL, 0u, NAGI_TELEMETRY_UNIT_BYTES,
                                      NAGI_TELEMETRY_VALID, (nagi_telemetry_i64)(4ull << 30), 0u);
        }
        if (telemEmitMemMask & (1u << 3)) {
            (void)nagi_telemetry_emit(&w, NAGI_TELEMETRY_GTT_USED, 0u, NAGI_TELEMETRY_UNIT_BYTES,
                                      NAGI_TELEMETRY_VALID, (nagi_telemetry_i64)(128ull << 20), 0u);
        }
    } else {
        for (i = 0u; i < targetTotal; i++) {
            if (i == 0u) {
                (void)nagi_telemetry_emit(&w, NAGI_TELEMETRY_GFX_TEMP, 0u, NAGI_TELEMETRY_UNIT_CENTI_C,
                                          NAGI_TELEMETRY_VALID, 6750, 25u);
            } else if (i == 1u) {
                /* Unknown ID + unknown unit must pass through verbatim (forward compatibility). */
                (void)nagi_telemetry_emit(&w, 0xBEEFu, 3u, 99u, NAGI_TELEMETRY_VALID, 123456, 50u);
            } else if (i == 2u) {
                /* Invalid/unavailable entry must pass through with VALID == 0 and value == 0. */
                (void)nagi_telemetry_emit_unavailable(&w, NAGI_TELEMETRY_FAN_RPM, 0u, NAGI_TELEMETRY_UNIT_RPM,
                                                      NAGI_TELEMETRY_STALE, 5500u);
            } else {
                (void)nagi_telemetry_emit(&w, NAGI_TELEMETRY_CORE_CLK, (nagi_telemetry_u16)(i - 3u),
                                          NAGI_TELEMETRY_UNIT_MHZ,
                                          (nagi_telemetry_u16)(NAGI_TELEMETRY_VALID | NAGI_TELEMETRY_DERIVED),
                                          (nagi_telemetry_i64)(3200 + (int)(i % 16u) * 50), 10u);
            }
        }
    }
    (void)nagi_telemetry_writer_finish(&w);
    switch (telemReply) {
    case TelemNewKmdRefusedNotSupported: h->status = BC250_ESCAPE_STATUS_REFUSED; h->nt_status = 0xC00000BBu; break;
    case TelemNewKmdStopped: h->status = BC250_ESCAPE_STATUS_REFUSED; h->nt_status = 0xC00000A3u; break;
    case TelemRefusedNt: h->status = BC250_ESCAPE_STATUS_REFUSED; h->nt_status = 0xC0000022u; break;
    case TelemRefusedZero: h->status = BC250_ESCAPE_STATUS_REFUSED; h->nt_status = 0u; break;
    case TelemDoneWithNt: h->status = BC250_ESCAPE_STATUS_DONE; h->nt_status = 0xC0000001u; break;
    case TelemRefusedPositiveNt: h->status = BC250_ESCAPE_STATUS_REFUSED; h->nt_status = 0x00000103u; h->count = 9999u; break;
    case TelemDonePositiveNt: h->status = BC250_ESCAPE_STATUS_DONE; h->nt_status = 0x00000103u; h->count = 9999u; break;
    case TelemBadMagic: h->magic = 0u; break;
    case TelemBadCommand: h->command = 23u; break;
    case TelemBadAbi: h->abi_version = 2u; break;
    case TelemBadHeaderBytes: h->header_bytes = 72u; break;
    case TelemBadEntryBytes: h->entry_bytes = 32u; break;
    case TelemBadCapacity: h->capacity ^= 1u; break;
    case TelemCountOverCapacity: h->count = h->capacity + 1u; h->total_count = h->count; break;
    case TelemCountOverTotal: h->count = 1u; h->total_count = 0u; break;
    default: break;
    }
    return 0;
}

/* Capture stdout of the real Telemetry() / TelemetryLegacySample() / PrintTelemetryVideoMemory() CLI functions. */
static char cliOut[1 << 17];
static size_t cliOutLen;
static void CliOutReset(void) { cliOutLen = 0; cliOut[0] = '\0'; }
static int CliTestPrintf(const char *fmt, ...)
{
    va_list args;
    int n;
    va_start(args, fmt);
    n = vsnprintf(cliOut + cliOutLen, sizeof(cliOut) - cliOutLen, fmt, args);
    va_end(args);
    if (n > 0) {
        if (cliOutLen + (size_t)n < sizeof(cliOut)) cliOutLen += (size_t)n;
        else cliOutLen = sizeof(cliOut) - 1;
    }
    return n;
}
static void PrintStatus(const char *call, NTSTATUS status)
{
    CliTestPrintf("%s -> 0x%08lX\n", call, (unsigned long)status);
}
static void HwmonLine(const BC250_ESCAPE_HWMON *h)
{
    CliTestPrintf("fan flags=0x%lX rpm0=%lu\n", h->Flags, h->Rpm[0]);
}
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#endif
#define printf CliTestPrintf
#define Sleep(ms) ((void)(ms))
// ACTUAL_TELEMETRY_CLI
#undef Sleep
#undef printf
#ifdef __clang__
#pragma clang diagnostic pop
#endif

static unsigned CountOccurrences(const char *haystack, const char *needle)
{
    unsigned count = 0u;
    size_t nlen = strlen(needle);
    const char *p = haystack;
    if (nlen == 0u) return 0u;
    while ((p = strstr(p, needle)) != NULL) {
        count++;
        p += nlen;
    }
    return count;
}

static void TestNagiTelemetry(void)
{
    const LONG invalid = (LONG)0xC000000D, unsupported = (LONG)0xC00000BB;
    /* Compile-time ABI layout verification on both x64 and x86. */
    typedef char TestTelemAbiCheck[
        (sizeof(struct nagi_telemetry_header) == 80 &&
         offsetof(struct nagi_telemetry_header, magic) == 0 &&
         offsetof(struct nagi_telemetry_header, command) == 4 &&
         offsetof(struct nagi_telemetry_header, status) == 8 &&
         offsetof(struct nagi_telemetry_header, nt_status) == 12 &&
         offsetof(struct nagi_telemetry_header, abi_version) == 16 &&
         offsetof(struct nagi_telemetry_header, header_bytes) == 20 &&
         offsetof(struct nagi_telemetry_header, entry_bytes) == 24 &&
         offsetof(struct nagi_telemetry_header, flags) == 28 &&
         offsetof(struct nagi_telemetry_header, capacity) == 32 &&
         offsetof(struct nagi_telemetry_header, count) == 36 &&
         offsetof(struct nagi_telemetry_header, total_count) == 40 &&
         offsetof(struct nagi_telemetry_header, reserved) == 44 &&
         offsetof(struct nagi_telemetry_header, adapter_luid) == 48 &&
         offsetof(struct nagi_telemetry_header, epoch) == 56 &&
         offsetof(struct nagi_telemetry_header, sequence) == 64 &&
         offsetof(struct nagi_telemetry_header, copy_time_100ns) == 72 &&
         sizeof(struct nagi_telemetry_entry) == 24 &&
         offsetof(struct nagi_telemetry_entry, id) == 0 &&
         offsetof(struct nagi_telemetry_entry, index) == 2 &&
         offsetof(struct nagi_telemetry_entry, unit) == 4 &&
         offsetof(struct nagi_telemetry_entry, flags) == 6 &&
         offsetof(struct nagi_telemetry_entry, value) == 8 &&
         offsetof(struct nagi_telemetry_entry, age_ms) == 16 &&
         offsetof(struct nagi_telemetry_entry, reserved) == 20) ? 1 : -1];
    (void)sizeof(TestTelemAbiCheck);

    /* Malformed sizes and NULL pointer: 0xC000000D with 0 escape calls. */
    {
        union { struct nagi_telemetry_header h; unsigned char raw[NAGI_TELEMETRY_DEFAULT_BYTES + 64]; } buf;
        const ULONG badSizes[] = {
            0u, 1u, 79u, 81u, 103u, 105u, 2383u, 2385u,
            NAGI_TELEMETRY_HEADER_BYTES + 1025u * NAGI_TELEMETRY_ENTRY_BYTES,
            0xFFFFFFF8u, 0xFFFFFFFFu
        };
        unsigned i;
        escapeCalls = 0; escapeHardware = -1;
        CHECK(NagiGetTelemetry(NULL, NAGI_TELEMETRY_HEADER_BYTES) == invalid);
        CHECK(NagiGetTelemetry(NULL, NAGI_TELEMETRY_DEFAULT_BYTES) == invalid);
        for (i = 0u; i < (unsigned)(sizeof(badSizes) / sizeof(badSizes[0])); i++) {
            CHECK(NagiGetTelemetry(&buf.h, badSizes[i]) == invalid);
        }
        CHECK(escapeCalls == 0 && escapeHardware == -1);
    }

    /* Capacity = 0 (80 B size probe): trailing canary bytes must stay untouched. */
    {
        struct { struct nagi_telemetry_header h; unsigned char guard[64]; } probe;
        unsigned i;
        memset(&probe, 0xA5, sizeof(probe));
        telemReply = TelemOk; telemTotal = 12u; escapeCalls = 0; escapeHardware = -1;
        CHECK(NagiGetTelemetry(&probe.h, NAGI_TELEMETRY_HEADER_BYTES) == 0);
        CHECK(escapeCalls == 1 && escapeHardware == 0 && escapeSize == 80u);
        CHECK(sentTelemHdr.capacity == 0u && probe.h.capacity == 0u);
        CHECK(probe.h.count == 0u && probe.h.total_count == 12u);
        CHECK(probe.h.adapter_luid == 0x00000001032FD8C0ull && probe.h.epoch == 9ull && probe.h.sequence == 123ull);
        for (i = 0u; i < sizeof(probe.guard); i++) CHECK(probe.guard[i] == 0xA5u);
    }

    /* Capacity = 1 (104 B): trailing guard canary untouched and truncation succeeds with count == 1. */
    {
        struct {
            struct nagi_telemetry_header h;
            struct nagi_telemetry_entry e[1];
            unsigned char guard[64];
        } one;
        unsigned i;
        memset(&one, 0x5A, sizeof(one));
        telemReply = TelemOk; telemTotal = 12u; escapeCalls = 0; escapeHardware = -1;
        CHECK(NagiGetTelemetry(&one.h, NAGI_TELEMETRY_HEADER_BYTES + NAGI_TELEMETRY_ENTRY_BYTES) == 0);
        CHECK(escapeCalls == 1 && escapeHardware == 0 && escapeSize == 104u);
        CHECK(one.h.capacity == 1u && one.h.count == 1u && one.h.total_count == 12u);
        CHECK(one.e[0].id == NAGI_TELEMETRY_GFX_TEMP && one.e[0].value == 6750 &&
              one.e[0].unit == NAGI_TELEMETRY_UNIT_CENTI_C && one.e[0].flags == NAGI_TELEMETRY_VALID);
        for (i = 0u; i < sizeof(one.guard); i++) CHECK(one.guard[i] == 0x5Au);
    }

    /* Capacity = 96 (2384 B): preserves unknown ID, unknown unit, and VALID == 0 entries verbatim. */
    {
        struct {
            struct nagi_telemetry_header h;
            struct nagi_telemetry_entry e[NAGI_TELEMETRY_DEFAULT_CAPACITY];
            unsigned char guard[32];
        } full;
        unsigned i;
        memset(&full, 0x3C, sizeof(full));
        telemReply = TelemOk; telemTotal = 4u; escapeCalls = 0; escapeHardware = -1;
        CHECK(NagiGetTelemetry(&full.h, NAGI_TELEMETRY_DEFAULT_BYTES) == 0);
        CHECK(escapeCalls == 1 && escapeHardware == 0 && escapeSize == 2384u);
        CHECK(full.h.capacity == 96u && full.h.count == 4u && full.h.total_count == 4u);
        CHECK(full.e[1].id == 0xBEEFu && full.e[1].index == 3u && full.e[1].unit == 99u &&
              full.e[1].flags == NAGI_TELEMETRY_VALID && full.e[1].value == 123456 && full.e[1].age_ms == 50u);
        CHECK(full.e[2].id == NAGI_TELEMETRY_FAN_RPM && (full.e[2].flags & NAGI_TELEMETRY_VALID) == 0u &&
              (full.e[2].flags & NAGI_TELEMETRY_STALE) != 0u && full.e[2].value == 0 && full.e[2].age_ms == 5500u);
        CHECK(full.e[3].id == NAGI_TELEMETRY_CORE_CLK && full.e[3].index == 0u &&
              full.e[3].flags == (NAGI_TELEMETRY_VALID | NAGI_TELEMETRY_DERIVED) && full.e[3].value == 3350);
        for (i = 0u; i < sizeof(full.guard); i++) CHECK(full.guard[i] == 0x3Cu);
    }

    /* Max capacity = 1024 (24656 B). */
    {
        static struct {
            struct nagi_telemetry_header h;
            struct nagi_telemetry_entry e[NAGI_TELEMETRY_MAX_CAPACITY];
        } maxBuf;
        const ULONG maxBytes = NAGI_TELEMETRY_HEADER_BYTES + NAGI_TELEMETRY_MAX_CAPACITY * NAGI_TELEMETRY_ENTRY_BYTES;
        telemReply = TelemOk; telemTotal = 3u; escapeCalls = 0; escapeHardware = -1;
        CHECK(NagiGetTelemetry(&maxBuf.h, maxBytes) == 0);
        CHECK(escapeCalls == 1 && escapeHardware == 0 && escapeSize == maxBytes);
        CHECK(maxBuf.h.capacity == NAGI_TELEMETRY_MAX_CAPACITY && maxBuf.h.count == 3u && maxBuf.h.total_count == 3u);
    }

    /* Transport errors, old-KMD probe disambiguation, new-KMD refusals, and bad envelope replies. */
    {
        struct { struct nagi_telemetry_header h; struct nagi_telemetry_entry e[2]; } buf;
        const ULONG bytes = (ULONG)sizeof(buf);
        telemTotal = 2u;

        /* Case 1: Old KMD returns 0xC00000A3 (with or without copyback) + live Bc250Dpm succeeds -> 0xC00000BB, magic == 0. */
        escapeMode = 0; escapeCalls = 0; dpmCalls = 0;
        telemReply = TelemOldKmdNotReady;
        CHECK(NagiGetTelemetry(&buf.h, bytes) == unsupported && buf.h.magic == 0u &&
              escapeCalls == 2 && dpmCalls == 1 && escapeHardware == 0);
        escapeCalls = 0; dpmCalls = 0;
        telemReply = TelemOldKmdNotReadyNoCopyback;
        CHECK(NagiGetTelemetry(&buf.h, bytes) == unsupported && buf.h.magic == 0u &&
              escapeCalls == 2 && dpmCalls == 1 && escapeHardware == 0);

        /* Case 2: Genuinely not-ready card returns 0xC00000A3 + Bc250Dpm fails -> 0xC00000A3, magic == 0. */
        escapeMode = 1; escapeCalls = 0; dpmCalls = 0;
        telemReply = TelemOldKmdNotReadyNoCopyback;
        CHECK(NagiGetTelemetry(&buf.h, bytes) == (LONG)0xC00000A3 && buf.h.magic == 0u &&
              escapeCalls == 2 && dpmCalls == 1 && escapeHardware == 0);
        escapeMode = 0;

        /* Case 3: New KMD refusal on unsupported card or stopped/D3 -> preserves magic + REFUSED, NO Bc250Dpm probe. */
        escapeCalls = 0; dpmCalls = 0;
        telemReply = TelemNewKmdNotSupported;
        CHECK(NagiGetTelemetry(&buf.h, bytes) == unsupported && buf.h.magic == BC250_ESCAPE_MAGIC &&
              buf.h.status == BC250_ESCAPE_STATUS_REFUSED && buf.h.nt_status == 0xC00000BBu &&
              escapeCalls == 1 && dpmCalls == 0);
        escapeCalls = 0; dpmCalls = 0;
        telemReply = TelemNewKmdNotSupportedNoCopyback;
        CHECK(NagiGetTelemetry(&buf.h, bytes) == unsupported && buf.h.magic == BC250_ESCAPE_MAGIC &&
              buf.h.status == BC250_ESCAPE_STATUS_REFUSED && buf.h.nt_status == 0xC00000BBu &&
              escapeCalls == 1 && dpmCalls == 0);
        escapeCalls = 0; dpmCalls = 0;
        telemReply = TelemNewKmdRefusedNotSupported;
        CHECK(NagiGetTelemetry(&buf.h, bytes) == unsupported && buf.h.magic == BC250_ESCAPE_MAGIC &&
              buf.h.status == BC250_ESCAPE_STATUS_REFUSED && buf.h.nt_status == 0xC00000BBu &&
              escapeCalls == 1 && dpmCalls == 0);
        escapeCalls = 0; dpmCalls = 0;
        telemReply = TelemNewKmdStopped;
        CHECK(NagiGetTelemetry(&buf.h, bytes) == (LONG)0xC00000A3 && buf.h.magic == BC250_ESCAPE_MAGIC &&
              buf.h.status == BC250_ESCAPE_STATUS_REFUSED && buf.h.nt_status == 0xC00000A3u &&
              escapeCalls == 1 && dpmCalls == 0);

        /* Case 4: Real transport errors -> direct status, magic == 0, NO Bc250Dpm probe. */
        escapeCalls = 0; dpmCalls = 0;
        telemReply = TelemTransportUnsuccessful;
        CHECK(NagiGetTelemetry(&buf.h, bytes) == (LONG)0xC0000001 && buf.h.magic == 0u &&
              escapeCalls == 1 && dpmCalls == 0);
        escapeCalls = 0; dpmCalls = 0;
        telemReply = TelemTransportAccessDenied;
        CHECK(NagiGetTelemetry(&buf.h, bytes) == (LONG)0xC0000005 && buf.h.magic == 0u &&
              escapeCalls == 1 && dpmCalls == 0);

        /* Old KMD UNKNOWN_COMMAND or zero-magic 0xC00000BB -> 0xC00000BB with magic == 0. */
        telemReply = TelemUnknown;
        CHECK(NagiGetTelemetry(&buf.h, bytes) == unsupported && buf.h.magic == 0u);
        telemReply = TelemOldKmdZeroMagicNotSupported;
        CHECK(NagiGetTelemetry(&buf.h, bytes) == unsupported && buf.h.magic == 0u);

        telemReply = TelemRefusedNt; CHECK(NagiGetTelemetry(&buf.h, bytes) == (LONG)0xC0000022);
        telemReply = TelemRefusedZero; CHECK(NagiGetTelemetry(&buf.h, bytes) == (LONG)0xC00000A3);
        telemReply = TelemDoneWithNt; CHECK(NagiGetTelemetry(&buf.h, bytes) == (LONG)0xC0000001);
        telemReply = TelemRefusedPositiveNt; CHECK(NagiGetTelemetry(&buf.h, bytes) == (LONG)0xC00000A3);
        telemReply = TelemDonePositiveNt; CHECK(NagiGetTelemetry(&buf.h, bytes) == (LONG)0xC00000A3);
        telemReply = TelemBadMagic; CHECK(NagiGetTelemetry(&buf.h, bytes) == invalid);
        telemReply = TelemBadCommand; CHECK(NagiGetTelemetry(&buf.h, bytes) == invalid);
        telemReply = TelemBadAbi; CHECK(NagiGetTelemetry(&buf.h, bytes) == invalid);
        telemReply = TelemBadHeaderBytes; CHECK(NagiGetTelemetry(&buf.h, bytes) == invalid);
        telemReply = TelemBadEntryBytes; CHECK(NagiGetTelemetry(&buf.h, bytes) == invalid);
        telemReply = TelemBadCapacity; CHECK(NagiGetTelemetry(&buf.h, bytes) == invalid);
        telemReply = TelemCountOverCapacity; CHECK(NagiGetTelemetry(&buf.h, bytes) == invalid);
        telemReply = TelemCountOverTotal; CHECK(NagiGetTelemetry(&buf.h, bytes) == invalid);
        CHECK(escapeHardware == 0);
        telemReply = TelemOk;
    }

    /* Name & unit formatting checks: known IDs (including Phoenix 3c), indexed IDs, unknown IDs/units, flags. */
    {
        char name[48], val[96];
        struct nagi_telemetry_entry e;
        FormatTelemetryName(NAGI_TELEMETRY_GFX_TEMP, 0u, name, sizeof(name)); CHECK(!strcmp(name, "gfx_temp"));
        FormatTelemetryName(NAGI_TELEMETRY_SKIN_TEMP, 0u, name, sizeof(name)); CHECK(!strcmp(name, "skin_temp"));
        FormatTelemetryName(NAGI_TELEMETRY_APU_POWER, 0u, name, sizeof(name)); CHECK(!strcmp(name, "apu_power"));
        FormatTelemetryName(NAGI_TELEMETRY_STAPM_OPN_LIMIT, 0u, name, sizeof(name)); CHECK(!strcmp(name, "stapm_opn_limit"));
        FormatTelemetryName(NAGI_TELEMETRY_STAPM_CURRENT_LIMIT, 0u, name, sizeof(name)); CHECK(!strcmp(name, "stapm_current_limit"));
        FormatTelemetryName(NAGI_TELEMETRY_VDD_TDC_CURRENT, 0u, name, sizeof(name)); CHECK(!strcmp(name, "vdd_tdc_current"));
        FormatTelemetryName(NAGI_TELEMETRY_SOC_EDC_CURRENT, 0u, name, sizeof(name)); CHECK(!strcmp(name, "soc_edc_current"));
        FormatTelemetryName(NAGI_TELEMETRY_GFX_CLK_AVG, 0u, name, sizeof(name)); CHECK(!strcmp(name, "gfx_clk_avg"));
        FormatTelemetryName(NAGI_TELEMETRY_FCLK_AVG, 0u, name, sizeof(name)); CHECK(!strcmp(name, "fclk_avg"));
        FormatTelemetryName(NAGI_TELEMETRY_SOC_CLK_AVG, 0u, name, sizeof(name)); CHECK(!strcmp(name, "soc_clk_avg"));
        FormatTelemetryName(NAGI_TELEMETRY_VCLK_AVG, 0u, name, sizeof(name)); CHECK(!strcmp(name, "vclk_avg"));
        FormatTelemetryName(NAGI_TELEMETRY_VCN_ACTIVITY_AVG, 0u, name, sizeof(name)); CHECK(!strcmp(name, "vcn_activity_avg"));
        FormatTelemetryName(NAGI_TELEMETRY_GFX_ACTIVITY_AVG, 0u, name, sizeof(name)); CHECK(!strcmp(name, "gfx_activity_avg"));
        FormatTelemetryName(NAGI_TELEMETRY_CORE_TEMP, 0u, name, sizeof(name)); CHECK(!strcmp(name, "core_temp[0]"));
        FormatTelemetryName(NAGI_TELEMETRY_CORE_TEMP, 7u, name, sizeof(name)); CHECK(!strcmp(name, "core_temp[7]"));
        FormatTelemetryName(NAGI_TELEMETRY_L3_TEMP, 1u, name, sizeof(name)); CHECK(!strcmp(name, "l3_temp[1]"));
        FormatTelemetryName(NAGI_TELEMETRY_BOARD_TEMP, 2u, name, sizeof(name)); CHECK(!strcmp(name, "board_temp[2]"));
        FormatTelemetryName(NAGI_TELEMETRY_FAN_RPM, 0u, name, sizeof(name)); CHECK(!strcmp(name, "fan_rpm[0]"));
        FormatTelemetryName(NAGI_TELEMETRY_FAN_DUTY, 3u, name, sizeof(name)); CHECK(!strcmp(name, "fan_duty[3]"));
        FormatTelemetryName(999u, 0u, name, sizeof(name)); CHECK(!strcmp(name, "#999"));
        FormatTelemetryName(999u, 2u, name, sizeof(name)); CHECK(!strcmp(name, "#999[2]"));

        /* Exhaustive 58-ID telemetry descriptor & formatting verification. */
        {
            static const struct { nagi_telemetry_u16 id; int indexed; const char *name; } expected[58] = {
                { NAGI_TELEMETRY_GFX_TEMP, 0, "gfx_temp" },
                { NAGI_TELEMETRY_SOC_TEMP, 0, "soc_temp" },
                { NAGI_TELEMETRY_EDGE_TEMP, 0, "edge_temp" },
                { NAGI_TELEMETRY_SKIN_TEMP, 0, "skin_temp" },
                { NAGI_TELEMETRY_TCTL_TEMP, 0, "tctl_temp" },
                { NAGI_TELEMETRY_CPU_TEMP, 0, "cpu_temp" },
                { NAGI_TELEMETRY_CORE_TEMP, 1, "core_temp" },
                { NAGI_TELEMETRY_L3_TEMP, 1, "l3_temp" },
                { NAGI_TELEMETRY_BOARD_TEMP, 1, "board_temp" },
                { NAGI_TELEMETRY_GFX_CLK_DIRECT, 0, "gfx_clk_direct" },
                { NAGI_TELEMETRY_GFX_CLK_TABLE, 0, "gfx_clk_table" },
                { NAGI_TELEMETRY_GFX_CLK_AVG, 0, "gfx_clk_avg" },
                { NAGI_TELEMETRY_GFX_CLK_LIMIT, 0, "gfx_clk_limit" },
                { NAGI_TELEMETRY_FCLK_DIRECT, 0, "fclk_direct" },
                { NAGI_TELEMETRY_FCLK_AVG, 0, "fclk_avg" },
                { NAGI_TELEMETRY_SOC_CLK, 0, "soc_clk" },
                { NAGI_TELEMETRY_MEM_CLK, 0, "mem_clk" },
                { NAGI_TELEMETRY_VCLK, 0, "vclk" },
                { NAGI_TELEMETRY_DCLK, 0, "dclk" },
                { NAGI_TELEMETRY_CPU_CLK, 0, "cpu_clk" },
                { NAGI_TELEMETRY_CPU_CLK_LIMIT, 0, "cpu_clk_limit" },
                { NAGI_TELEMETRY_CORE_CLK, 1, "core_clk" },
                { NAGI_TELEMETRY_L3_CLK, 1, "l3_clk" },
                { NAGI_TELEMETRY_SOC_CLK_AVG, 0, "soc_clk_avg" },
                { NAGI_TELEMETRY_VCLK_AVG, 0, "vclk_avg" },
                { NAGI_TELEMETRY_SOCKET_POWER, 0, "socket_power" },
                { NAGI_TELEMETRY_SOCKET_POWER_AVG, 0, "socket_power_avg" },
                { NAGI_TELEMETRY_APU_POWER, 0, "apu_power" },
                { NAGI_TELEMETRY_STAPM_OPN_LIMIT, 0, "stapm_opn_limit" },
                { NAGI_TELEMETRY_STAPM_CURRENT_LIMIT, 0, "stapm_current_limit" },
                { NAGI_TELEMETRY_GFX_RAIL_POWER, 0, "gfx_rail_power" },
                { NAGI_TELEMETRY_GFX_RAIL_VOLTAGE, 0, "gfx_rail_voltage" },
                { NAGI_TELEMETRY_GFX_RAIL_CURRENT, 0, "gfx_rail_current" },
                { NAGI_TELEMETRY_SOC_RAIL_POWER, 0, "soc_rail_power" },
                { NAGI_TELEMETRY_SOC_RAIL_VOLTAGE, 0, "soc_rail_voltage" },
                { NAGI_TELEMETRY_SOC_RAIL_CURRENT, 0, "soc_rail_current" },
                { NAGI_TELEMETRY_CORE_POWER, 1, "core_power" },
                { NAGI_TELEMETRY_CPU_POWER_AVG, 0, "cpu_power_avg" },
                { NAGI_TELEMETRY_VDD_TDC_CURRENT, 0, "vdd_tdc_current" },
                { NAGI_TELEMETRY_SOC_TDC_CURRENT, 0, "soc_tdc_current" },
                { NAGI_TELEMETRY_VDD_EDC_CURRENT, 0, "vdd_edc_current" },
                { NAGI_TELEMETRY_SOC_EDC_CURRENT, 0, "soc_edc_current" },
                { NAGI_TELEMETRY_GFX_ACTIVITY, 0, "gfx_activity" },
                { NAGI_TELEMETRY_CPU_C0_AVG, 0, "cpu_c0_avg" },
                { NAGI_TELEMETRY_CORE_C0, 1, "core_c0" },
                { NAGI_TELEMETRY_SDMA_ACTIVITY, 0, "sdma_activity" },
                { NAGI_TELEMETRY_SUBMIT_ACTIVITY, 0, "submit_activity" },
                { NAGI_TELEMETRY_VCN_ACTIVITY, 0, "vcn_activity" },
                { NAGI_TELEMETRY_VCN_ACTIVITY_AVG, 0, "vcn_activity_avg" },
                { NAGI_TELEMETRY_GFX_ACTIVITY_AVG, 0, "gfx_activity_avg" },
                { NAGI_TELEMETRY_FAN_RPM, 1, "fan_rpm" },
                { NAGI_TELEMETRY_FAN_DUTY, 1, "fan_duty" },
                { NAGI_TELEMETRY_VRAM_TOTAL, 0, "vram_total" },
                { NAGI_TELEMETRY_VRAM_USED, 0, "vram_used" },
                { NAGI_TELEMETRY_GTT_TOTAL, 0, "gtt_total" },
                { NAGI_TELEMETRY_GTT_USED, 0, "gtt_used" },
                { NAGI_TELEMETRY_THROTTLER_STATUS, 0, "throttler_status" },
                { NAGI_TELEMETRY_METRICS_COUNTER, 0, "metrics_counter" },
            };
            const size_t tableCount = sizeof(g_TelemetryNames) / sizeof(g_TelemetryNames[0]);
            size_t i, j;
            char want0[64], want3[64];
            CHECK(tableCount == 58u);
            for (i = 0u; i < tableCount; i++) {
                CHECK(g_TelemetryNames[i].name != NULL && g_TelemetryNames[i].name[0] != '\0');
                for (j = i + 1u; j < tableCount; j++) {
                    CHECK(g_TelemetryNames[i].id != g_TelemetryNames[j].id);
                    CHECK(strcmp(g_TelemetryNames[i].name, g_TelemetryNames[j].name) != 0);
                }
            }
            for (i = 0u; i < 58u; i++) {
                size_t matches = 0u;
                for (j = 0u; j < tableCount; j++) {
                    if (g_TelemetryNames[j].id == expected[i].id) {
                        matches++;
                        CHECK((int)g_TelemetryNames[j].indexed == expected[i].indexed);
                        CHECK(strcmp(g_TelemetryNames[j].name, expected[i].name) == 0);
                    }
                }
                CHECK(matches == 1u);
                if (expected[i].indexed) snprintf(want0, sizeof(want0), "%s[0]", expected[i].name);
                else snprintf(want0, sizeof(want0), "%s", expected[i].name);
                snprintf(want3, sizeof(want3), "%s[3]", expected[i].name);
                FormatTelemetryName(expected[i].id, 0u, name, sizeof(name));
                CHECK(strcmp(name, want0) == 0);
                FormatTelemetryName(expected[i].id, 3u, name, sizeof(name));
                CHECK(strcmp(name, want3) == 0);
            }
        }

        memset(&e, 0, sizeof(e));
        e.unit = NAGI_TELEMETRY_UNIT_CENTI_C; e.flags = 0u; e.value = 6750;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "unavailable"));
        e.flags = NAGI_TELEMETRY_STALE; e.age_ms = 4500u;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "unavailable [stale age=4500ms]"));
        e.age_ms = NAGI_TELEMETRY_AGE_UNKNOWN;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "unavailable [stale]"));

        e.flags = NAGI_TELEMETRY_VALID; e.value = 6750;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "67.50 C"));
        e.value = -125;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "-1.25 C"));
        e.unit = NAGI_TELEMETRY_UNIT_MILLI_C; e.value = -50;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "-0.050 C"));
        e.unit = NAGI_TELEMETRY_UNIT_MHZ; e.value = 1850; e.flags = NAGI_TELEMETRY_VALID | NAGI_TELEMETRY_DERIVED;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "1850 MHz [derived]"));
        e.unit = NAGI_TELEMETRY_UNIT_MW; e.value = 78450; e.flags = NAGI_TELEMETRY_VALID;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "78.450 W"));
        e.unit = NAGI_TELEMETRY_UNIT_MV; e.value = 925;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "925 mV"));
        e.unit = NAGI_TELEMETRY_UNIT_MA; e.value = 14200;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "14200 mA"));
        e.unit = NAGI_TELEMETRY_UNIT_CENTI_PCT; e.value = 8850;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "88.50%"));
        e.unit = NAGI_TELEMETRY_UNIT_RPM; e.value = 1420;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "1420 RPM"));
        e.unit = NAGI_TELEMETRY_UNIT_BYTES; e.value = (nagi_telemetry_i64)(12ull << 30);
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "12.00 GiB"));
        e.unit = NAGI_TELEMETRY_UNIT_BYTES; e.value = (nagi_telemetry_i64)(300ull << 20);
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "300.0 MiB"));
        e.unit = NAGI_TELEMETRY_UNIT_BYTES; e.value = 1536;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "1.5 KiB"));
        e.unit = NAGI_TELEMETRY_UNIT_BYTES; e.value = 512;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "512 B"));
        e.unit = NAGI_TELEMETRY_UNIT_BYTES; e.value = 0;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "0 B"));
        e.unit = NAGI_TELEMETRY_UNIT_BYTES; e.value = -1024;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "-1024 B"));
        e.unit = NAGI_TELEMETRY_UNIT_NONE; e.flags = NAGI_TELEMETRY_VALID; e.value = 12345;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "12345"));
        e.unit = NAGI_TELEMETRY_UNIT_NONE; e.flags = NAGI_TELEMETRY_VALID | NAGI_TELEMETRY_SIGNED; e.value = -77;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "-77"));
        e.unit = NAGI_TELEMETRY_UNIT_NONE; e.flags = NAGI_TELEMETRY_VALID | NAGI_TELEMETRY_SIGNED; e.value = INT64_MIN;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "-9223372036854775808"));
        e.unit = NAGI_TELEMETRY_UNIT_CENTI_C; e.flags = NAGI_TELEMETRY_VALID | NAGI_TELEMETRY_SIGNED; e.value = INT64_MIN;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "-92233720368547758.08 C"));
        e.unit = NAGI_TELEMETRY_UNIT_MILLI_C; e.flags = NAGI_TELEMETRY_VALID | NAGI_TELEMETRY_SIGNED; e.value = INT64_MIN;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "-9223372036854775.808 C"));
        e.flags = NAGI_TELEMETRY_VALID;
        e.unit = NAGI_TELEMETRY_UNIT_BITMASK; e.value = 0x1A5;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "0x1A5"));
        e.unit = NAGI_TELEMETRY_UNIT_COUNT; e.value = 42;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "42"));
        e.unit = 99u; e.value = -42;
        FormatTelemetryValue(&e, val, sizeof(val)); CHECK(!strcmp(val, "-42 (unit=99)"));
    }

    /* End-to-end CLI tests of Telemetry(), TelemetryLegacySample(), and PrintTelemetryVideoMemory(). */
    {
        wchar_t *argv1[] = { L"bc250kmd_cli", L"telemetry" };
        wchar_t *argv2[] = { L"bc250kmd_cli", L"telemetry", L"2", L"0" };

        /* CLI Case 1A: Old KMD 0xC00000A3 (display.c:838) + live Bc250Dpm -> falls back cleanly, exit 0. */
        CliOutReset(); escapeMode = 0; hwmonMode = 0; statsMode = 0; adapterMode = 0;
        telemCalls = 0; dpmCalls = 0; hwmonCalls = 0; telemGrowTotal = 0; telemEmitMemMask = 0; telemInvalidVramTotal = 0;
        telemReply = TelemOldKmdNotReady;
        CHECK(Telemetry(2, argv1) == 0);
        CHECK(telemCalls == 1 && dpmCalls == 2 && hwmonCalls == 1);
        CHECK(strstr(cliOut, "dpm version=") != NULL && strstr(cliOut, "vram segments=") != NULL);
        CHECK(strstr(cliOut, "telemetry ->") == NULL);

        /* Multi-sample on old KMD: Escape 41 probed once on sample 0, sample 1 stays on legacy. */
        CliOutReset(); telemCalls = 0; dpmCalls = 0; hwmonCalls = 0;
        telemReply = TelemOldKmdNotReadyNoCopyback;
        CHECK(Telemetry(4, argv2) == 0);
        CHECK(telemCalls == 1 && dpmCalls == 3 && hwmonCalls == 2);
        CHECK(CountOccurrences(cliOut, "dpm version=") == 2u);

        /* CLI Case 1A': Old KMD UNKNOWN_COMMAND -> falls back cleanly, exit 0. */
        CliOutReset(); telemCalls = 0; dpmCalls = 0; hwmonCalls = 0;
        telemReply = TelemUnknown;
        CHECK(Telemetry(2, argv1) == 0);
        CHECK(telemCalls == 1 && dpmCalls == 1 && strstr(cliOut, "dpm version=") != NULL);

        /* CLI Case 1B: New KMD Phoenix Release (telemetry.c:92 STATUS_NOT_SUPPORTED, with & without copyback) -> NO fallback. */
        CliOutReset(); telemCalls = 0; dpmCalls = 0; hwmonCalls = 0;
        telemReply = TelemNewKmdNotSupported;
        CHECK(Telemetry(2, argv1) == 1);
        CHECK(telemCalls == 1 && dpmCalls == 0 && hwmonCalls == 0);
        CHECK(strstr(cliOut, "telemetry -> 0xC00000BB") != NULL);
        CHECK(strstr(cliOut, "dpm version=") == NULL && strstr(cliOut, "0.0(stale)") == NULL);

        CliOutReset(); telemCalls = 0; dpmCalls = 0;
        telemReply = TelemNewKmdNotSupportedNoCopyback;
        CHECK(Telemetry(2, argv1) == 1);
        CHECK(telemCalls == 1 && dpmCalls == 0);
        CHECK(strstr(cliOut, "telemetry -> 0xC00000BB") != NULL && strstr(cliOut, "dpm version=") == NULL);

        /* CLI Case 1C: New KMD STATUS_SUCCESS + REFUSED(0xC00000BB) & stopped/D3 REFUSED(0xC00000A3) -> NO fallback. */
        CliOutReset(); telemCalls = 0; dpmCalls = 0;
        telemReply = TelemNewKmdRefusedNotSupported;
        CHECK(Telemetry(2, argv1) == 1 && telemCalls == 1 && dpmCalls == 0);
        CHECK(strstr(cliOut, "telemetry -> 0xC00000BB") != NULL && strstr(cliOut, "dpm version=") == NULL);

        CliOutReset(); telemCalls = 0; dpmCalls = 0;
        telemReply = TelemNewKmdStopped;
        CHECK(Telemetry(2, argv1) == 1 && telemCalls == 1 && dpmCalls == 0);
        CHECK(strstr(cliOut, "telemetry -> 0xC00000A3") != NULL && strstr(cliOut, "dpm version=") == NULL);

        /* CLI Case 1D: Genuinely not-ready card (0xC00000A3 + failing Bc250Dpm) & real transport errors -> NO fallback, exit 1. */
        CliOutReset(); escapeMode = 1; telemCalls = 0; dpmCalls = 0;
        telemReply = TelemOldKmdNotReadyNoCopyback;
        CHECK(Telemetry(2, argv1) == 1 && telemCalls == 1 && dpmCalls == 1);
        CHECK(strstr(cliOut, "telemetry -> 0xC00000A3") != NULL && strstr(cliOut, "dpm version=") == NULL);
        escapeMode = 0;

        CliOutReset(); telemCalls = 0; dpmCalls = 0;
        telemReply = TelemTransportUnsuccessful;
        CHECK(Telemetry(2, argv1) == 1 && telemCalls == 1 && dpmCalls == 0);
        CHECK(strstr(cliOut, "telemetry -> 0xC0000001") != NULL && strstr(cliOut, "dpm version=") == NULL);

        CliOutReset(); telemCalls = 0; dpmCalls = 0;
        telemReply = TelemTransportAccessDenied;
        CHECK(Telemetry(2, argv1) == 1 && telemCalls == 1 && dpmCalls == 0);
        CHECK(strstr(cliOut, "telemetry -> 0xC0000005") != NULL && strstr(cliOut, "dpm version=") == NULL);

        /* CLI Case 2: Memory merge (kmdMemMask) and Bc250VideoMemory failure handling. */
        /* 2a: Valid VRAM_TOTAL skips vram_limit, merges vram_used/vram_committed/gtt_used/gtt_limit. */
        CliOutReset(); telemReply = TelemOk; telemEmitMemMask = 1u << 0; telemInvalidVramTotal = 0;
        CHECK(Telemetry(2, argv1) == 0);
        CHECK(CountOccurrences(cliOut, "vram_total") == 1u && CountOccurrences(cliOut, "vram_limit") == 0u);
        CHECK(CountOccurrences(cliOut, "vram_used") == 1u && CountOccurrences(cliOut, "vram_committed") == 1u);
        CHECK(CountOccurrences(cliOut, "gtt_used") == 1u && CountOccurrences(cliOut, "gtt_limit") == 1u);

        /* 2b: Invalid VRAM_TOTAL (VALID == 0) prints unavailable and STILL emits vram_limit from Bc250VideoMemory. */
        CliOutReset(); telemEmitMemMask = 0u; telemInvalidVramTotal = 1;
        CHECK(Telemetry(2, argv1) == 0);
        CHECK(strstr(cliOut, "vram_total               unavailable") != NULL);
        CHECK(CountOccurrences(cliOut, "vram_limit") == 1u && CountOccurrences(cliOut, "vram_used") == 1u);

        /* 2c: Valid KMD VRAM_TOTAL + VRAM_USED + GTT_TOTAL + GTT_USED -> PrintTelemetryVideoMemory emits ONLY vram_committed. */
        CliOutReset(); telemEmitMemMask = 0xFu; telemInvalidVramTotal = 0;
        CHECK(Telemetry(2, argv1) == 0);
        CHECK(CountOccurrences(cliOut, "vram_total") == 1u && CountOccurrences(cliOut, "vram_limit") == 0u);
        CHECK(CountOccurrences(cliOut, "vram_used") == 1u && CountOccurrences(cliOut, "vram_committed") == 1u);
        CHECK(CountOccurrences(cliOut, "gtt_total") == 1u && CountOccurrences(cliOut, "gtt_limit") == 0u);
        CHECK(CountOccurrences(cliOut, "gtt_used") == 1u);

        /* 2d: Bc250VideoMemory failure prints unavailable (never 0) and sets failed = 1. */
        CliOutReset(); telemEmitMemMask = 1u << 0; statsMode = 1;
        CHECK(Telemetry(2, argv1) == 1);
        CHECK(strstr(cliOut, "vram_used                unavailable") != NULL);
        CHECK(strstr(cliOut, "vram_committed           unavailable") != NULL);
        CHECK(strstr(cliOut, "gtt_used                 unavailable") != NULL);
        CHECK(strstr(cliOut, "gtt_limit                unavailable") != NULL);
        statsMode = 0; telemEmitMemMask = 0u;

        /* CLI Case 3: One-shot buffer growth (L1): 120 -> 120, 1025 -> clamped 1024, oscillating 120 -> 5000, grown-fail. */
        CliOutReset(); telemReply = TelemOk; telemTotal = 120u; telemGrowTotal = 0u; telemCalls = 0;
        CHECK(Telemetry(2, argv1) == 0 && telemCalls == 2u && sentTelemHdr.capacity == 120u);
        CHECK(strstr(cliOut, "entries=120/120 ") != NULL && strstr(cliOut, "(truncated)") == NULL);

        CliOutReset(); telemReply = TelemOk; telemTotal = 1025u; telemGrowTotal = 0u; telemCalls = 0;
        CHECK(Telemetry(2, argv1) == 0 && telemCalls == 2u && sentTelemHdr.capacity == 1024u);
        CHECK(strstr(cliOut, "entries=1024/1025 ") != NULL && strstr(cliOut, "(truncated)") != NULL);

        CliOutReset(); telemReply = TelemOk; telemTotal = 120u; telemGrowTotal = 5000u; telemCalls = 0;
        CHECK(Telemetry(2, argv1) == 0 && telemCalls == 2u && sentTelemHdr.capacity == 120u);
        CHECK(strstr(cliOut, "entries=120/5000 ") != NULL && strstr(cliOut, "(truncated)") != NULL);

        CliOutReset(); telemReply = TelemGrowFailUnknown; telemTotal = 120u; telemGrowTotal = 0u; telemCalls = 0; dpmCalls = 0;
        CHECK(Telemetry(2, argv1) == 1 && telemCalls == 2u && dpmCalls == 0);
        CHECK(strstr(cliOut, "telemetry -> 0xC00000BB") != NULL && strstr(cliOut, "dpm version=") == NULL);

        telemReply = TelemOk; telemTotal = 4u; telemGrowTotal = 0u;
    }
}

int main(int argc, char **argv)
{
    BC250_ESCAPE_DPM d;
    BC250_VIDEO_MEMORY m;
    FILE *fixture = NULL;
    BC250_ESCAPE_BOARD_CAPS caps;
    if (argc != 2 || fopen_s(&fixture, argv[1], "rb") || !fixture) return 2;
    if (fread(&boardFixture, 1, sizeof(boardFixture), fixture) != sizeof(boardFixture)) return 2;
    fclose(fixture);
    CHECK(Bc250BoardCapabilities(&caps, sizeof(caps)) == 0 && caps.Flags == 31 && boardCalls == 1);
    for (boardMode = 1; boardMode <= 6; ++boardMode) {
        BC250_FAN_REQUEST request = {0}; BC250_ESCAPE_FAN fan;
        int before = escapeCalls;
        request.Size = sizeof(request); request.Op = BC250_FAN_OP_BOARD;
        CHECK(Bc250Fan(&request, &fan, sizeof(fan)) < 0 && escapeCalls == before);
        CHECK(BoardCapabilityRequired(BC250_BOARD_CAPS_GPU) < 0);
        { BC250_CPU_REQUEST cpu = {0}; BC250_ESCAPE_CPU reply; BC250_ESCAPE_DPM_CURVE curve;
          BC250_ESCAPE_CU_MODE cu; cpu.Size=sizeof(cpu); cpu.Op=BC250_CPU_OP_RESET;
          CHECK(Bc250Cpu(&cpu, &reply, sizeof(reply)) < 0 && escapeCalls == before);
          CHECK(Bc250DpmCurveEx(BC250_DPM_CURVE_OP_RESET,0,NULL,0,0,0,&curve,sizeof(curve)) < 0 && escapeCalls == before);
          CHECK(Bc250CuMode(BC250_CU_MODE_OP_CONFIRM,0,&cu,sizeof(cu)) < 0 && escapeCalls == before);
        }

    }
    boardMode = 7; boardCalls = 0;
    CHECK(Bc250BoardCapabilities(&caps, sizeof(caps)) == 0 && caps.AbiVersion == 1 && caps.Flags == 31 &&
          boardCalls == 5 && !caps.OcTierCount && !caps.CpuDefaultTempC && !caps.FineGpuPointCount && !caps.GpuWideMinMv);
    boardMode = 10; boardCalls = 0;
    CHECK(Bc250BoardCapabilities(&caps, sizeof(caps)) == 0 && caps.AbiVersion == 2 && caps.Flags == 31 &&
          boardCalls == 4 && caps.OcTierCount == 3 && !caps.CpuDefaultTempC && !caps.FineGpuPointCount && !caps.GpuWideMinMv);
    boardMode = 13; boardCalls = 0;
    CHECK(Bc250BoardCapabilities(&caps, sizeof(caps)) == 0 && caps.AbiVersion == 3 && caps.Flags == 31 &&
          boardCalls == 3 && caps.OcTierCount == 3 && caps.CpuDefaultTempC == 87 && !caps.FineGpuPointCount && !caps.GpuWideMinMv);
    boardMode = 13; boardCalls = 0;
    CHECK(Bc250BoardCapabilities(&caps, BC250_BOARD_CAPS_ABI3_SIZE) == 0 && caps.AbiVersion == 3 && boardCalls == 1);
    boardMode = 15; boardCalls = 0;
    CHECK(Bc250BoardCapabilities(&caps, sizeof(caps)) == 0 && caps.AbiVersion == 4 && caps.Flags == 31 &&
          boardCalls == 2 && caps.FineGpuPointCount == 31 && !caps.GpuWideMinMv && !caps.PowerCapMinW);
    boardMode = 15; boardCalls = 0;
    CHECK(Bc250BoardCapabilities(&caps, BC250_BOARD_CAPS_ABI4_SIZE) == 0 && caps.AbiVersion == 4 && boardCalls == 1);
    boardMode = 11; CHECK(Bc250BoardCapabilities(&caps, sizeof(caps)) < 0);
    boardMode = 12; CHECK(Bc250BoardCapabilities(&caps, sizeof(caps)) < 0);
    boardMode = 14; CHECK(Bc250BoardCapabilities(&caps, sizeof(caps)) < 0);
    boardMode = 16; CHECK(Bc250BoardCapabilities(&caps, sizeof(caps)) < 0);
    boardMode = 17; CHECK(Bc250BoardCapabilities(&caps, sizeof(caps)) < 0);
    boardMode = 8; CHECK(Bc250BoardCapabilities(&caps, sizeof(caps)) < 0);
    boardMode = 9; CHECK(Bc250BoardCapabilities(&caps, sizeof(caps)) < 0);
    boardMode = 0; CHECK(Bc250BoardCapabilities(&caps, sizeof(caps)) == 0 && caps.AbiVersion == 5 && caps.OcTierCount == 3 &&
                         caps.CpuDefaultTempC == 87 && caps.FineGpuStepMHz == 50 && caps.FineGpuPointCount == 31 &&
                         caps.FineOcPointCount == 6 && caps.GpuWideMinMv == 700 && caps.GpuWideUndervoltMv == 300 &&
                         caps.CpuWideUvMaxSteps == 40 && caps.PowerCapMinW == 60 && caps.PowerCapMaxW == 150 &&
                         caps.PowerCapStepW == 5);
    boardMode = 0; escapeCalls = 0;


    /* The deployed callers pass BC250_DPM_ABI1_SIZE, the layout they were built against; RUN_DPM itself grew
     * to 192 bytes with the idle state (0.7.207) and the driver takes either size with its own AbiVersion. */
    CHECK(BC250_DPM_ABI1_SIZE == 160 && sizeof(d) >= 160 && sizeof(m) == 264);
    CHECK(Bc250Dpm(NULL, BC250_DPM_ABI1_SIZE) < 0 && Bc250Dpm(&d, 159) < 0 && escapeCalls == 0);
    CHECK(Bc250Dpm(&d, 161) < 0 && escapeCalls == 0);
    CHECK(Bc250Dpm(&d, BC250_DPM_ABI1_SIZE) == 0 && escapeCalls == 1 && escapeSize == BC250_DPM_ABI1_SIZE);
    CHECK(sent.Magic == BC250_ESCAPE_MAGIC && sent.Command == 23 && sent.AbiVersion == BC250_DPM_ABI_1 && sent.Op == 0);
    CHECK(sent.Status == BC250_ESCAPE_STATUS_UNKNOWN_COMMAND && sent.SubmitBusyPermille == 0 && sent.SdmaBusyPermille == 0);
    CHECK(sent.ExpectedGeneration == 0 && sent.Flags == 0);
    CHECK(d.TemperatureMc == 67500 && d.ObservedMHz == 1000 && d.BusyAvgPermille == 880);
    escapeMode = 1; CHECK(Bc250Dpm(&d, BC250_DPM_ABI1_SIZE) == (LONG)0xC00000A3);
    escapeMode = 2; CHECK(Bc250Dpm(&d, BC250_DPM_ABI1_SIZE) == (LONG)0xC00000BB);
    escapeMode = 3; CHECK(Bc250Dpm(&d, BC250_DPM_ABI1_SIZE) == (LONG)0xC000000D);
    escapeMode = 4; CHECK(Bc250Dpm(&d, BC250_DPM_ABI1_SIZE) == (LONG)0xC00000A3);
    escapeMode = 5; CHECK(Bc250Dpm(&d, BC250_DPM_ABI1_SIZE) == (LONG)0xC000000D);
    escapeMode = 6; CHECK(Bc250Dpm(&d, BC250_DPM_ABI1_SIZE) == (LONG)0xC000000D);
    escapeMode = 0;
    /* A caller rebuilt against this header asks with the whole structure, and then the ABI is 2. */
    escapeCalls = 0;
    CHECK(Bc250Dpm(&d, (ULONG)sizeof(d)) == 0 && escapeCalls == 1 && escapeSize == sizeof(d));
    CHECK(sent.AbiVersion == BC250_DPM_ABI && sent.Command == 23 && sent.Op == 0);
    escapeMode = 5; CHECK(Bc250Dpm(&d, (ULONG)sizeof(d)) == 0);   /* the fixture answers 2, which is the request */
    escapeMode = 0;
    /* ABI 3 (0.7.215): a caller with a BC250_ESCAPE_DPM_EX passes 248 bytes and gets the metrics tail. */
    {
        BC250_ESCAPE_DPM_EX x;
        CHECK(sizeof(x) == BC250_DPM_ABI3_SIZE && sizeof(x.Dpm) == BC250_DPM_ABI2_SIZE && sizeof(x.Metrics) == 56);
        escapeCalls = 0;
        CHECK(Bc250Dpm(&x.Dpm, 247) < 0 && Bc250Dpm(&x.Dpm, 249) < 0 && escapeCalls == 0);
        memset(&x, 0xA5, sizeof(x));
        CHECK(Bc250Dpm(&x.Dpm, BC250_DPM_ABI3_SIZE) == 0 && escapeCalls == 1 && escapeSize == BC250_DPM_ABI3_SIZE);
        CHECK(sent.AbiVersion == BC250_DPM_ABI_3 && sent.Command == 23 && sent.Op == 0 && sent.IdleMHz == 0);
        CHECK((x.Dpm.Flags & BC250_DPM_FLAG_POWER) && x.Metrics.MetricsState == BC250_DPM_METRICS_OK);
        CHECK(x.Metrics.SocketPowerMw == 78000 && x.Metrics.SocketPowerAvgMw == 77400 && x.Metrics.GfxMv == 0);
        /* An answer that carries another AbiVersion is refused, as for the other two sizes. */
        escapeMode = 5; CHECK(Bc250Dpm(&x.Dpm, BC250_DPM_ABI3_SIZE) == (LONG)0xC000000D);
        escapeMode = 0;
    }
    /* ABI 4: a caller with a BC250_ESCAPE_DPM_V4 passes 264 bytes and gets the power-cap tail. */
    {
        BC250_ESCAPE_DPM_V4 v;
        CHECK(sizeof(v) == BC250_DPM_ABI4_SIZE && sizeof(v.Ex) == BC250_DPM_ABI3_SIZE);
        escapeCalls = 0;
        CHECK(Bc250Dpm(&v.Ex.Dpm, 263) < 0 && Bc250Dpm(&v.Ex.Dpm, 265) < 0 && escapeCalls == 0);
        memset(&v, 0xA5, sizeof(v));
        CHECK(Bc250Dpm(&v.Ex.Dpm, BC250_DPM_ABI4_SIZE) == 0 && escapeCalls == 1 && escapeSize == BC250_DPM_ABI4_SIZE);
        CHECK(sent.AbiVersion == BC250_DPM_ABI_4 && (v.Ex.Dpm.Flags & BC250_DPM_FLAG_POWER_CAP));
        CHECK(v.PowerCapW == 85 && v.PowerCapMHz == 1700 && v.PowerSteps == 3 && v.PowerReleases == 1);
        escapeMode = 5; CHECK(Bc250Dpm(&v.Ex.Dpm, BC250_DPM_ABI4_SIZE) == (LONG)0xC000000D);
        escapeMode = 0;
    }

    CHECK(Bc250VideoMemory(NULL, NULL, sizeof(m)) < 0 && Bc250VideoMemory(NULL, &m, 263) < 0 && statsCalls == 0);
    CHECK(Bc250VideoMemory(NULL, &m, sizeof(m)) == 0 && !wcscmp(adapterId, L"fixture"));
    CHECK(m.Size == 264 && m.Segments == 3 && m.ApertureMask == 2 && m.LuidLow == 0x032FD8C0u && m.LuidHigh == 1);
    CHECK(m.LocalResident == (316ull << 20) && m.LocalCommitted == (296ull << 20) && m.LocalLimit == (2080ull << 20));
    CHECK(m.ApertureResident == (64ull << 20) && m.ApertureLimit == (256ull << 20) && m.DedicatedVideoMemory == (2080ull << 20));
    CHECK(m.Resident[0] == (300ull << 20) && m.Limit[1] == (256ull << 20) && m.Committed[2] == (16ull << 20) && m.Resident[3] == 0);
    CHECK(Bc250VideoMemory(L"", &m, sizeof(m)) == 0 && !wcscmp(adapterId, L"fixture"));
    CHECK(Bc250VideoMemory(L"PCI\\VEN_10DE", &m, sizeof(m)) == 0 && !wcscmp(adapterId, L"PCI\\VEN_10DE"));
    segmentCount = 10;
    CHECK(Bc250VideoMemory(NULL, &m, sizeof(m)) == 0 && m.Segments == 10 && m.ApertureMask == 2);
    CHECK(m.ApertureLimit == ~0ull && m.ApertureResident == (64ull << 20) + 5);   // saturates, never wraps
    CHECK(m.LocalResident == (316ull << 20) + 5 + 7 && m.LocalLimit == (2080ull << 20) + 5 + 9);
    segmentCount = 33;
    CHECK(Bc250VideoMemory(NULL, &m, sizeof(m)) == (LONG)0xC000000D);
    segmentCount = 3;
    adapterMode = 1; CHECK(Bc250VideoMemory(NULL, &m, sizeof(m)) == (LONG)0xC000000E);
    adapterMode = 2; CHECK(Bc250VideoMemory(NULL, &m, sizeof(m)) == 0 && m.DedicatedVideoMemory == 0 && m.LocalLimit == (2080ull << 20));
    adapterMode = 0;
    /* ---- the V/F curve and the CPU surface (0.7.210) ------------------------------------------------------ */
    {
        BC250_ESCAPE_DPM_CURVE c;
        BC250_ESCAPE_CPU u;
        BC250_CPU_REQUEST r;
        ULONG mv[BC250_DPM_CURVE_POINTS];
        unsigned i;
        for (i = 0; i < BC250_DPM_CURVE_POINTS; i++) mv[i] = 820 + i * 12;
        CHECK(sizeof(c) == 360 && sizeof(u) == 296 && sizeof(r) == 56 && BC250_DPM_CURVE_POINTS == 11);
        escapeCalls = 0; escapeHardware = -1;
        /* Refused in the DLL, before any escape: no buffer, a wrong size, an operation that does not exist, and a
         * SET without the 11 values. */
        CHECK(Bc250DpmCurveEx(0, 0, NULL, 0, 0, 0, NULL, sizeof(c)) == (LONG)0xC000000D);
        CHECK(Bc250DpmCurveEx(0, 0, NULL, 0, 0, 0, &c, 359) == (LONG)0xC000000D);
        CHECK(Bc250DpmCurveEx(9, 0, NULL, 0, 0, 0, &c, sizeof(c)) == (LONG)0xC000000D);
        CHECK(Bc250DpmCurveEx(BC250_DPM_CURVE_OP_SET, 7, NULL, BC250_DPM_CURVE_POINTS, 0, 0, &c, sizeof(c)) == (LONG)0xC000000D);
        CHECK(Bc250DpmCurveEx(BC250_DPM_CURVE_OP_SET, 7, mv, 10, 0, 0, &c, sizeof(c)) == (LONG)0xC000000D);
        CHECK(escapeCalls == 0 && escapeHardware == -1);
        /* A READ: software state, no generation, and the reply's own fields. */
        CHECK(Bc250DpmCurveEx(BC250_DPM_CURVE_OP_READ, 99, NULL, 0, 0, 7, &c, sizeof(c)) == 0);
        CHECK(escapeCalls == 1 && escapeHardware == 0 && escapeSize == sizeof(c));
        CHECK(sentCurve.Magic == BC250_ESCAPE_MAGIC && sentCurve.Command == BC250_ESCAPE_RUN_DPM_CURVE);
        CHECK(sentCurve.AbiVersion == BC250_DPM_CURVE_ABI && sentCurve.Op == BC250_DPM_CURVE_OP_READ);
        /* Serial is an input of KEEP alone: a READ that carries one sends 0, so no other operation can be judged
           against a trial that the caller named by accident. */
        CHECK(sentCurve.ExpectedGeneration == 0 && sentCurve.TrialMs == 0 && sentCurve.CandidateMv[0] == 0);
        CHECK(sentCurve.Serial == 0);
        CHECK(sentCurve.Status == BC250_ESCAPE_STATUS_UNKNOWN_COMMAND && !sentCurve.Reserved[0] && !sentCurve.Reserved[1]);
        CHECK(c.Points == BC250_DPM_CURVE_POINTS && c.ActiveMv[0] == 820 && c.ActiveMv[10] == 920 && c.Serial == 3);
        /* A SET: the candidate and the window travel, and the generation of the read it is built on. */
        CHECK(Bc250DpmCurveEx(BC250_DPM_CURVE_OP_SET, 4242, mv, BC250_DPM_CURVE_POINTS, 30000, 0, &c, sizeof(c)) == 0);
        CHECK(escapeCalls == 2 && escapeHardware == 0 && sentCurve.Op == BC250_DPM_CURVE_OP_SET);
        CHECK(sentCurve.ExpectedGeneration == 4242 && sentCurve.TrialMs == 30000);
        CHECK(sentCurve.CandidateMv[0] == 820 && sentCurve.CandidateMv[10] == 820 + 120);
        /* KEEP, CANCEL and RESET carry the generation and no candidate. */
        CHECK(Bc250DpmCurveEx(BC250_DPM_CURVE_OP_KEEP, 4242, mv, BC250_DPM_CURVE_POINTS, 30000, 0, &c, sizeof(c)) == 0);
        CHECK(sentCurve.Op == BC250_DPM_CURVE_OP_KEEP && sentCurve.ExpectedGeneration == 4242);
        CHECK(sentCurve.CandidateMv[0] == 0 && sentCurve.TrialMs == 0 && sentCurve.Serial == 0);
        /* A KEEP that names its trial sends the serial, so that the driver can refuse a keep of a curve that
           another writer put on trial after the read the caller showed. */
        CHECK(Bc250DpmCurveEx(BC250_DPM_CURVE_OP_KEEP, 4242, NULL, 0, 0, 11, &c, sizeof(c)) == 0);
        CHECK(sentCurve.Op == BC250_DPM_CURVE_OP_KEEP && sentCurve.Serial == 11);
        CHECK(Bc250DpmCurveEx(BC250_DPM_CURVE_OP_CANCEL, 4242, NULL, 0, 0, 11, &c, sizeof(c)) == 0);
        CHECK(sentCurve.Op == BC250_DPM_CURVE_OP_CANCEL && sentCurve.Serial == 0);
        curveMode = 1; CHECK(Bc250DpmCurveEx(0, 0, NULL, 0, 0, 0, &c, sizeof(c)) == (LONG)0xC00000A3);
        curveMode = 2; CHECK(Bc250DpmCurveEx(0, 0, NULL, 0, 0, 0, &c, sizeof(c)) == (LONG)0xC00000BB);
        curveMode = 3; CHECK(Bc250DpmCurveEx(0, 0, NULL, 0, 0, 0, &c, sizeof(c)) == (LONG)0xC000000D);
        curveMode = 4; CHECK(Bc250DpmCurveEx(0, 0, NULL, 0, 0, 0, &c, sizeof(c)) == (LONG)0xC00000A3);
        curveMode = 5; CHECK(Bc250DpmCurveEx(0, 0, NULL, 0, 0, 0, &c, sizeof(c)) == (LONG)0xC000000D);
        curveMode = 6; CHECK(Bc250DpmCurveEx(0, 0, NULL, 0, 0, 0, &c, sizeof(c)) == (LONG)0xC000000D);
        curveMode = 0;

        memset(&r, 0, sizeof(r));
        escapeCalls = 0; escapeHardware = -1;
        /* The request structure names its own size, so an older caller and a newer DLL refuse each other. */
        CHECK(Bc250Cpu(NULL, &u, sizeof(u)) == (LONG)0xC000000D);
        CHECK(Bc250Cpu(&r, &u, sizeof(u)) == (LONG)0xC000000D);     /* Size 0 */
        r.Size = sizeof(r);
        CHECK(Bc250Cpu(&r, NULL, sizeof(u)) == (LONG)0xC000000D);
        CHECK(Bc250Cpu(&r, &u, 295) == (LONG)0xC000000D);
        r.Op = 9; CHECK(Bc250Cpu(&r, &u, sizeof(u)) == (LONG)0xC000000D);
        CHECK(escapeCalls == 0 && escapeHardware == -1);
        /* READ is the software snapshot: no HardwareAccess, no generation. */
        r.Op = BC250_CPU_OP_READ; r.ExpectedGeneration = 77;
        CHECK(Bc250Cpu(&r, &u, sizeof(u)) == 0 && escapeCalls == 1 && escapeHardware == 0);
        CHECK(sentCpu.Command == BC250_ESCAPE_RUN_CPU && sentCpu.AbiVersion == BC250_CPU_ABI);
        CHECK(sentCpu.Op == BC250_CPU_OP_READ && sentCpu.ExpectedGeneration == 0 && sentCpu.Given == 0);
        CHECK(u.VoltageMv == 1050 && u.Cores == 6 && u.CoreMask == 0x77);
        /* READBACK and every write go with HardwareAccess and the generation. */
        r.Op = BC250_CPU_OP_READBACK;
        CHECK(Bc250Cpu(&r, &u, sizeof(u)) == 0 && escapeHardware == 1 && sentCpu.ExpectedGeneration == 77);
        r.Op = BC250_CPU_OP_SET; r.Given = BC250_CPU_GIVEN_MAX | BC250_CPU_GIVEN_UV;
        r.MaxMHz = 3300; r.UvSteps = 6; r.TempC = 95; r.TrialMs = 40000;
        r.WheaEvents = 2; r.ChecksumErrors = 3; r.Loaded = 1;
        CHECK(Bc250Cpu(&r, &u, sizeof(u)) == 0 && escapeHardware == 1);
        CHECK(sentCpu.Given == (BC250_CPU_GIVEN_MAX | BC250_CPU_GIVEN_UV) && sentCpu.MaxMHz == 3300);
        CHECK(sentCpu.UvSteps == 6 && sentCpu.TempC == 95 && sentCpu.TrialMs == 40000);
        /* The sample the caller alone can see travels on SET and on SEARCH_STEP (0.7.211). */
        CHECK(sentCpu.WheaEvents == 2 && sentCpu.ChecksumErrors == 3 && sentCpu.Loaded == 1);
        r.Op = BC250_CPU_OP_SEARCH_STEP;
        CHECK(Bc250Cpu(&r, &u, sizeof(u)) == 0 && escapeHardware == 1 && sentCpu.Given == 0);
        CHECK(sentCpu.WheaEvents == 2 && sentCpu.ChecksumErrors == 3 && sentCpu.Loaded == 1);
        /* KEEP sends none of the three values: it keeps what the driver already applied, and judges nothing. It
           reaches no mailbox either, so it is the one write that goes with the software flag word (0.7.213). */
        r.Op = BC250_CPU_OP_KEEP;
        CHECK(Bc250Cpu(&r, &u, sizeof(u)) == 0 && escapeHardware == 0 &&
              sentCpu.Given == 0 && sentCpu.MaxMHz == 0 && sentCpu.TrialMs == 0);
        CHECK(sentCpu.WheaEvents == 0 && sentCpu.ChecksumErrors == 0 && sentCpu.Loaded == 0);
        /* Serial is an input of KEEP alone here too: the trial whose settings the caller showed a person. Every
           other operation sends 0, so none of them can be judged against a trial named by accident. */
        r.Serial = 11;
        CHECK(Bc250Cpu(&r, &u, sizeof(u)) == 0 && sentCpu.Op == BC250_CPU_OP_KEEP && sentCpu.Serial == 11);
        r.Op = BC250_CPU_OP_CANCEL;
        CHECK(Bc250Cpu(&r, &u, sizeof(u)) == 0 && sentCpu.Serial == 0);
        r.Op = BC250_CPU_OP_SET;
        CHECK(Bc250Cpu(&r, &u, sizeof(u)) == 0 && sentCpu.Serial == 0);
        r.Serial = 0;
        r.Op = BC250_CPU_OP_SEARCH_BEGIN;
        CHECK(Bc250Cpu(&r, &u, sizeof(u)) == 0 && sentCpu.UvSteps == 6 && sentCpu.TrialMs == 40000 && sentCpu.Given == 0);
        CHECK(sentCpu.WheaEvents == 0 && sentCpu.Loaded == 0);
        r.Op = BC250_CPU_OP_CORES; r.CoreMask = 255;
        CHECK(Bc250Cpu(&r, &u, sizeof(u)) == 0 && sentCpu.CoreMask == 255 && sentCpu.UvSteps == 0);
        r.Op = BC250_CPU_OP_READ;
        cpuMode = 1; CHECK(Bc250Cpu(&r, &u, sizeof(u)) == (LONG)0xC00000A3);
        cpuMode = 2; CHECK(Bc250Cpu(&r, &u, sizeof(u)) == (LONG)0xC00000BB);
        cpuMode = 3; CHECK(Bc250Cpu(&r, &u, sizeof(u)) == (LONG)0xC0000061);
        cpuMode = 4; CHECK(Bc250Cpu(&r, &u, sizeof(u)) == (LONG)0xC00000A3);
        cpuMode = 5; CHECK(Bc250Cpu(&r, &u, sizeof(u)) == (LONG)0xC000000D);
        /* Against a driver of 0.7.212 or older the refused KEEP goes again with the old flag word, with the request
           rebuilt, and every later KEEP of this process goes that way at once. READ keeps the software word. */
        cpuMode = 6; r.Op = BC250_CPU_OP_KEEP; r.ExpectedGeneration = 77; escapeCalls = 0;
        CHECK(Bc250Cpu(&r, &u, sizeof(u)) == 0 && escapeHardware == 1 && escapeCalls == 2 &&
              sentCpu.Op == BC250_CPU_OP_KEEP && sentCpu.ExpectedGeneration == 77);
        escapeCalls = 0;
        CHECK(Bc250Cpu(&r, &u, sizeof(u)) == 0 && escapeHardware == 1 && escapeCalls == 1);
        cpuMode = 0; r.Op = BC250_CPU_OP_READ; escapeCalls = 0;
        CHECK(Bc250Cpu(&r, &u, sizeof(u)) == 0 && escapeHardware == 0 && escapeCalls == 1);
    }
    {
        /* Which refusal STATUS_RETRY is. The driver answers the same status at two gates of one request, and a
           caller holds the numbers of both gates: the generation of its read against the generation that answered,
           and the trial it named against the trial that runs. One case per gate, and the case that is neither. */
        CHECK(TelemetryRetryReason(5, 6, 11, 11) == BC250_RETRY_START);     /* the device restarted */
        CHECK(TelemetryRetryReason(5, 6, 11, 12) == BC250_RETRY_START);     /* a new start brought a new trial */
        CHECK(TelemetryRetryReason(5, 5, 11, 12) == BC250_RETRY_TRIAL);     /* the same start, another trial */
        CHECK(TelemetryRetryReason(5, 5, 11, 11) == BC250_RETRY_UNKNOWN);   /* the same start, the same trial */
        CHECK(TelemetryRetryReason(5, 5, 0, 12) == BC250_RETRY_UNKNOWN);    /* a request that names no trial */
        CHECK(TelemetryRetryReason(0, 0, 0, 0) == BC250_RETRY_UNKNOWN);
        /* The note of each case, with the numbers of that case and of no other: the trial of the read and the trial
           that runs now are two numbers, and a note that prints one of them twice sends a person to a reading that
           is not there. */
        {
            char note[BC250_RETRY_NOTE_BYTES];
            TelemetryRetryNote(note, sizeof(note), 5, 6, 11, 12, NULL);
            CHECK(strstr(note, "generation 5 and generation 6") != NULL && strstr(note, "trial") == NULL);
            TelemetryRetryNote(note, sizeof(note), 5, 5, 11, 12, NULL);
            CHECK(strstr(note, "names trial 11 and trial 12 runs now.") != NULL);
            TelemetryRetryNote(note, sizeof(note), 5, 5, 11, 12, " (a search step)");
            CHECK(strstr(note, "names trial 11 and trial 12 runs now (a search step).") != NULL);
            TelemetryRetryNote(note, sizeof(note), 5, 5, 11, 11, NULL);
            CHECK(strstr(note, "generation 5") != NULL && strstr(note, "serial 11") != NULL);
            /* The case that neither gate explains, for a request that names no trial, which is every operation but
               a keep. There is then no trial of the read, so the note names none: a reply that carries the trial
               which runs must not be printed as the one the caller showed. */
            TelemetryRetryNote(note, sizeof(note), 5, 5, 0, 12, NULL);
            CHECK(strstr(note, "generation 5") != NULL && strstr(note, "names no trial") != NULL);
            CHECK(strstr(note, "12") == NULL);
        }
    }
    {
        /* The fan control (0.7.2xx, RUN_FAN): every operation is a software request, a write carries the generation
           and its fields, a READ carries none of them, and a malformed request sends nothing. */
        BC250_FAN_REQUEST r;
        BC250_ESCAPE_FAN f;
        memset(&r, 0, sizeof(r));
        escapeCalls = 0; escapeHardware = -1;
        CHECK(Bc250Fan(NULL, &f, sizeof(f)) == (LONG)0xC000000D);
        CHECK(Bc250Fan(&r, &f, sizeof(f)) == (LONG)0xC000000D);     /* Size 0 */
        r.Size = sizeof(r);
        CHECK(Bc250Fan(&r, NULL, sizeof(f)) == (LONG)0xC000000D);
        CHECK(Bc250Fan(&r, &f, 271) == (LONG)0xC000000D);
        r.Op = 5; CHECK(Bc250Fan(&r, &f, sizeof(f)) == (LONG)0xC000000D);
        r.Op = BC250_FAN_OP_CURVE; r.Points = 9; CHECK(Bc250Fan(&r, &f, sizeof(f)) == (LONG)0xC000000D);
        r.Points = 0; r.Reserved = 1; CHECK(Bc250Fan(&r, &f, sizeof(f)) == (LONG)0xC000000D);
        r.Reserved = 0;
        CHECK(escapeCalls == 0 && escapeHardware == -1);
        r.Op = BC250_FAN_OP_READ; r.ExpectedGeneration = 77; r.FixedPct = 40; r.Store = 1;
        CHECK(Bc250Fan(&r, &f, sizeof(f)) == 0 && escapeCalls == 1 && escapeHardware == 0);
        CHECK(sentFan.Command == BC250_ESCAPE_RUN_FAN && sentFan.AbiVersion == BC250_FAN_ABI);
        CHECK(sentFan.Op == BC250_FAN_OP_READ && sentFan.ExpectedGeneration == 0 && sentFan.FixedPct == 0 &&
              sentFan.Store == 0);
        CHECK(f.State == 2 && f.Rpm == 1180 && f.Generation == 77);
        r.Op = BC250_FAN_OP_FIXED; r.FixedPct = 40; r.LeaseMs = 30000; r.Store = 0;
        CHECK(Bc250Fan(&r, &f, sizeof(f)) == 0 && escapeHardware == 0);
        CHECK(sentFan.Op == BC250_FAN_OP_FIXED && sentFan.FixedPct == 40 && sentFan.LeaseMs == 30000 &&
              sentFan.ExpectedGeneration == 77);
        r.Op = BC250_FAN_OP_CURVE; r.Profile = 0; r.Points = 2; r.CurveC[0] = 40; r.CurvePct[0] = 30;
        r.CurveC[1] = 80; r.CurvePct[1] = 100; r.CurveC[2] = 90; r.CurvePct[2] = 100; r.LeaseMs = 0; r.Store = 1;
        CHECK(Bc250Fan(&r, &f, sizeof(f)) == 0 && escapeHardware == 0);
        CHECK(sentFan.Points == 2 && sentFan.CurveC[1] == 80 && sentFan.CurvePct[1] == 100 && sentFan.Store == 1);
        CHECK(sentFan.CurveC[2] == 0 && sentFan.CurvePct[2] == 0);    /* nothing past Points travels */
        r.Op = BC250_FAN_OP_READ;
        fanMode = 1; CHECK(Bc250Fan(&r, &f, sizeof(f)) == (LONG)0xC00000A3);
        fanMode = 2; CHECK(Bc250Fan(&r, &f, sizeof(f)) == (LONG)0xC00000BB);
        fanMode = 3; CHECK(Bc250Fan(&r, &f, sizeof(f)) == (LONG)0xC0000022 && f.Error == 0);
        fanMode = 4; CHECK(Bc250Fan(&r, &f, sizeof(f)) == (LONG)0xC00000A3);
        fanMode = 5; CHECK(Bc250Fan(&r, &f, sizeof(f)) == (LONG)0xC000000D);
        fanMode = 6; CHECK(Bc250Fan(&r, &f, sizeof(f)) == (LONG)0xC000000D);
        /* A refused write names the rule in Error even though the call fails. */
        r.Op = BC250_FAN_OP_FIXED; r.FixedPct = 10; r.LeaseMs = 30000;
        fanMode = 7; CHECK(Bc250Fan(&r, &f, sizeof(f)) == (LONG)0xC000000D && f.Error == 5);
        fanMode = 0;
    }
    escapeCalls = 0;
    statsMode = 1; CHECK(Bc250VideoMemory(NULL, &m, sizeof(m)) == (LONG)0xC0000001);
    statsMode = 2; CHECK(Bc250VideoMemory(NULL, &m, sizeof(m)) == (LONG)0xC0000001);
    statsMode = 0;
    {
        BC250_CONTROL_BOARD_MEMORY_REQUEST r; BC250_ESCAPE_BOARD_MEMORY u; unsigned i;
        memset(&r,0,sizeof(r));r.Size=sizeof(r);umaMode=0;umaHardwareCalls=0;escapeCalls=0;
        CHECK(sizeof(r)==48 && offsetof(BC250_CONTROL_BOARD_MEMORY_REQUEST,ExpectedBlock)==16);
        CHECK(offsetof(BC250_CONTROL_BOARD_MEMORY_REQUEST,ReservedEnd)==44);
        CHECK(sizeof(u)==128 && offsetof(BC250_ESCAPE_BOARD_MEMORY,ProviderId)==80 &&
              offsetof(BC250_ESCAPE_BOARD_MEMORY,AllowedMiB)==84 &&
              offsetof(BC250_ESCAPE_BOARD_MEMORY,NeedsRestart)==92 &&
              offsetof(BC250_ESCAPE_BOARD_MEMORY,Reserved)==96);
        CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==0 && escapeCalls==1 && escapeHardware==0);
        CHECK(u.ActiveBytes==(12ull<<30) && u.Flags==(BC250_BOARD_MEMORY_ACTIVE_VALID|BC250_BOARD_MEMORY_SUPPORTED));
        CHECK(sentUma.Status==BC250_ESCAPE_STATUS_UNKNOWN_COMMAND && sentUma.RequestedMiB==0);
        CHECK(Bc250BoardMemory(NULL,sizeof(u),&r)==(LONG)0xC000000D);
        CHECK(Bc250BoardMemory(&u,sizeof(u),NULL)==(LONG)0xC000000D);
        CHECK(Bc250BoardMemory(&u,127,&r)==(LONG)0xC000000D);
        r.Size--;CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC000000D);r.Size++;
        r.Reserved=1;CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC000000D);r.Reserved=0;
        r.ReservedEnd=1;CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC000000D);r.ReservedEnd=0;
        r.Op=3;CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC000000D);r.Op=0;
        r.ExpectedBlock[27]=1;CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC000000D);r.ExpectedBlock[27]=0;
        CHECK(escapeCalls==1);
        umaMode=1;CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC00000BB);
        umaMode=2;CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC00000A3);
        for(i=3;i<=8;i++){umaMode=(int)i;CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC000000D);}
        umaMode=9;CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC0000022);
        for(i=12;i<=13;i++){umaMode=(int)i;CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC000000D);}
        for(i=15;i<=21;i++){umaMode=(int)i;CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC000000D);}
        umaMode=14;CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==0 && u.Flags==0 && u.ProviderId==0);
        r.Op=BC250_BOARD_MEMORY_OP_SET;r.TargetMiB=8192;umaHardwareCalls=0;escapeCalls=0;
        CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC00000BB && escapeCalls==1 && umaHardwareCalls==0);
        umaMode=0;r.Op=BC250_BOARD_MEMORY_OP_SET;r.TargetMiB=8192;escapeCalls=0;
        CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC00000BB && escapeCalls==1 && umaHardwareCalls==0);
        r.TargetMiB=14336;escapeCalls=0;CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC000000D && escapeCalls==0);
        r.TargetMiB=12288;umaMode=10;escapeCalls=0;
        CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC000022D && escapeCalls==1 && umaHardwareCalls==0);
        UmaMockBlock(r.ExpectedBlock,8192);escapeCalls=0;
        CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==0 && escapeCalls==2 && umaHardwareCalls==1 && escapeHardware==1);
        CHECK(sentUma.RequestedMiB==12288 && !memcmp(sentUma.ObservedBlock,r.ExpectedBlock,28));
        r.Op=BC250_BOARD_MEMORY_OP_RESTORE;r.TargetMiB=0;umaHardwareCalls=0;
        CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC00000BB && umaHardwareCalls==0);
        umaMode=11;CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==0 && umaHardwareCalls==1);
        r.Op=BC250_BOARD_MEMORY_OP_SET;r.TargetMiB=12288;
        for(i=22;i<=25;i++){umaMode=(int)i;umaHardwareCalls=0;CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC000000D && umaHardwareCalls==1);}
        umaMode=26;CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==(LONG)0xC00000A3 && u.Reason==6);
        umaMode=27;CHECK(Bc250BoardMemory(&u,sizeof(u),&r)==0 && u.ResultCode==1 && u.RequestedMiB==12288);
        umaMode=0;
    }
    {
        BC250_ESCAPE_BOARD_MEMORY_PROBE p;
        umaMode=0;escapeCalls=0;
        CHECK(Bc250BoardMemoryProbe(NULL,sizeof(p))==(LONG)0xC000000D);
        CHECK(Bc250BoardMemoryProbe(&p,127)==(LONG)0xC000000D && escapeCalls==0);
        CHECK(Bc250BoardMemoryProbe(&p,sizeof(p))==0 && escapeCalls==1 && escapeHardware==1);
        CHECK(p.SlotCount==28 && p.OffsetCount==0 && p.SlotBlock[0]==0x24 && p.RtcValue[3]==0x80);
        umaMode=1;CHECK(Bc250BoardMemoryProbe(&p,sizeof(p))==(LONG)0xC00000BB);
        umaMode=2;CHECK(Bc250BoardMemoryProbe(&p,sizeof(p))==(LONG)0xC0000022);
        umaMode=3;CHECK(Bc250BoardMemoryProbe(&p,sizeof(p))==(LONG)0xC000000D);
        umaMode=4;CHECK(Bc250BoardMemoryProbe(&p,sizeof(p))==(LONG)0xC000000D);
        umaMode=5;CHECK(Bc250BoardMemoryProbe(&p,sizeof(p))==(LONG)0xC00000BB);
        umaMode=6;CHECK(Bc250BoardMemoryProbe(&p,sizeof(p))==(LONG)0xC000000D);
    }
    TestDpmTune();
    TestNagiTelemetry();
    printf("Telemetry exports: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
