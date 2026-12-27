/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* diag_collect_test.c - DxgkDdiCollectDiagnosticInfo as the kernel runs it (driver/kmd/diag_collect.c), on the host.
 *
 * run_diag_collect.ps1 takes DiagSnapshot and Bc250CollectDiagnosticInfo out of diag_collect.c as they are and puts
 * them where ACTUAL_COLLECT stands, with the real builder (diag_info.c) beside them. The mocks below stand in for
 * the kernel and for the image statics: the owner of adapter_owner.c, the records of guard.c, the guard log, and
 * DiagReadDevice (tier 2), which counts its calls. So this test holds the part that the builder test cannot: which
 * caller gets tier 2 and the start record, the flags of the box, BufferSizeOut, the answer to NULL arguments, and
 * the log lines of the first calls. docs/design/collect-diagnostic-info.md is the design.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "power_phase.h"
#include "log_rate.h"
#include "display_start.h"
#include "diag_info.h"

typedef long LONG;
typedef unsigned long ULONG;
typedef void* HANDLE;
typedef void* PVOID;
typedef void* PDEVICE_OBJECT;
typedef LONG NTSTATUS;
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define BC250_KMD_VERSION 0x000700D8u
#define DXGKDDI_INTERFACE_VERSION 0xE003
#define RtlZeroMemory(d, n) memset((d), 0, (n))

static LONG InterlockedIncrement(volatile LONG* Value) { return ++*Value; }

/* The fields of BC250_DEVICE that diag_collect.c reads outside/inside DiagReadDevice. */
typedef struct BC250_DEVICE {
    PDEVICE_OBJECT PhysicalDeviceObject;
    BC250_START_RECORD_VIEW StartRecord;
} BC250_DEVICE;

/* dispmprt.h 2654-2667, the same members in the same order. */
typedef struct DXGKARG_COLLECTDIAGNOSTICINFO {
    HANDLE hAdapter;
    unsigned Type;
    char BucketingString[BC250_DIAG_BUCKET_CHARS];
    char DescriptionString[BC250_DIAG_DESCRIPTION_CHARS];
    PVOID pReserved;
    unsigned BufferSizeIn;
    unsigned BufferSizeOut;
    PVOID pBuffer;
} DXGKARG_COLLECTDIAGNOSTICINFO;

/* adapter_owner.c: up to two co-resident owners in this test; NULL is never an owner. */
static void* owner;
static void* owner2;
static int AdapterOwnerIs(void* Identity)
{ return Identity != NULL && (Identity == owner || Identity == owner2); }

/* guard.c */
static ULONG lastStage = 39;
static unsigned stageReads, startReads;
static void* startPdoA;
static void* startPdoB;
static BC250_START_RECORD_VIEW startViewA, startViewB;
static void* addPdo;
static BC250_ADD_RECORD_VIEW addView;
static ULONG GuardLastStage(void) { stageReads++; return lastStage; }
static void GuardStartRecordView(void* Pdo, BC250_START_RECORD_VIEW* View)
{
    startReads++;
    if (Pdo != NULL && Pdo == startPdoA) *View = startViewA;
    else if (Pdo != NULL && Pdo == startPdoB) *View = startViewB;
    else memset(View, 0, sizeof(*View));
}
static void GuardAddRecordView(void* Pdo, BC250_ADD_RECORD_VIEW* View)
{
    if (Pdo != NULL && Pdo == addPdo) *View = addView;
    else memset(View, 0, sizeof(*View));
}
static unsigned logs;
static char firstLog[256], lastLog[256];
static void GuardLog(const char* Format, ...)
{
    va_list a;
    va_start(a, Format);
    vsnprintf(lastLog, sizeof(lastLog), Format, a);
    va_end(a);
    if (logs++ == 0) memcpy(firstLog, lastLog, sizeof(firstLog));
}

/* Tier 2: the real one reads the device block. This one counts the calls and fills a lit, started adapter. */
static unsigned reads;
static ULONG phase = BC250_POWER_ACTIVE;
static void DiagReadDevice(BC250_DEVICE* Device, BC250_DIAG_SNAPSHOT* Snapshot)
{
    reads++;
    Snapshot->Adapter.Started = 1;
    Snapshot->Adapter.PowerPhase = phase;
    Snapshot->Display.DisplayStart = BC250_DISPLAY_START_INHERITED;
    Snapshot->Display.SourceVisible = 1;
    Snapshot->Display.CommitSeen = 1;
    Snapshot->Display.PresentSeen = 1;
    Snapshot->Start = Device->StartRecord;
}

/* ACTUAL_COLLECT */

static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL line %u: %s\n", (unsigned)__LINE__, #x); } } while (0)

static int pdoA, pdoB;
static unsigned char buffer[512];
static int reserved;

static NTSTATUS Ask(void* Pdo, BC250_DEVICE* Device, unsigned Type, void* Buffer, unsigned Bytes,
                    DXGKARG_COLLECTDIAGNOSTICINFO* Args)
{
    memset(Args, 0, sizeof(*Args));
    memset(Args->BucketingString, 'X', sizeof(Args->BucketingString));
    memset(Args->DescriptionString, 'X', sizeof(Args->DescriptionString));
    memset(buffer, 0xA5, sizeof(buffer));
    Args->hAdapter = Device;
    Args->Type = Type;
    Args->pReserved = &reserved;
    Args->BufferSizeIn = Bytes;
    Args->BufferSizeOut = 0xDEADBEEFu;
    Args->pBuffer = Buffer;
    return Bc250CollectDiagnosticInfo(Pdo, Args);
}

/* The flags of the box header (offset 16), or ~0 when there is no box. */
static ULONG Flags(const DXGKARG_COLLECTDIAGNOSTICINFO* Args)
{
    if (Args->BufferSizeOut < BC250_DIAG_HEADER_BYTES) return ~0ul;
    return (ULONG)buffer[16] | ((ULONG)buffer[17] << 8) | ((ULONG)buffer[18] << 16) | ((ULONG)buffer[19] << 24);
}

int main(void)
{
    DXGKARG_COLLECTDIAGNOSTICINFO a;
    BC250_DEVICE devA, devB;
    unsigned before, i;

    memset(&devA, 0, sizeof(devA));
    memset(&devB, 0, sizeof(devB));
    devA.PhysicalDeviceObject = &pdoA;
    devB.PhysicalDeviceObject = &pdoB;
    devA.StartRecord.Result = BC250_START_RESULT_STARTED;
    devA.StartRecord.DisplayStart = BC250_DISPLAY_START_INHERITED;
    owner = &pdoA;
    owner2 = NULL;
    startPdoA = &pdoA;
    startViewA = devA.StartRecord;
    addPdo = &pdoA;
    addView.Result = BC250_ADD_RESULT_ADDED;

    /* No arguments: STATUS_INVALID_PARAMETER, and the call is not a call of the DDI (no count, no log line). */
    CHECK(Bc250CollectDiagnosticInfo(&pdoA, NULL) == STATUS_INVALID_PARAMETER);
    CHECK(g_DiagCalls == 0 && logs == 0 && reads == 0);

    /* The owner, with its own block: tier 2 reads devA->StartRecord directly (no mirror lookup needed). */
    CHECK(Ask(&pdoA, &devA, BC250_DIAG_TYPE_BLACKSCREEN, buffer, sizeof(buffer), &a) == STATUS_SUCCESS);
    CHECK(reads == 1 && startReads == 0 && stageReads == 1);
    CHECK(a.BufferSizeOut == BC250_DIAG_MAX_BYTES && Flags(&a) == BC250_DIAG_FLAG_ADAPTER);
    CHECK(!strcmp(a.BucketingString, "bc250kmd_black_display_active"));
    CHECK(a.pReserved == &reserved);
    CHECK(!strcmp(firstLog, "diag: #1 type 3 in 512 hadapter set out 292 -> 0x00000000 bc250kmd_black_display_active"));

    /* The owner in D3: the same box, the power phase in the bucket, STATUS_SUCCESS (the design, "Powered off"). */
    phase = BC250_POWER_SUSPENDED;
    CHECK(Ask(&pdoA, &devA, BC250_DIAG_TYPE_BLACKSCREEN, buffer, sizeof(buffer), &a) == STATUS_SUCCESS);
    CHECK(a.BufferSizeOut == BC250_DIAG_MAX_BYTES && !strcmp(a.BucketingString, "bc250kmd_black_power_suspended"));
    phase = BC250_POWER_ACTIVE;

    /* hAdapter NULL: no tier 2, flag bit 1, the PDO-keyed start record of the owner all the same. */
    before = reads;
    CHECK(Ask(&pdoA, NULL, BC250_DIAG_TYPE_BLACKSCREEN, buffer, sizeof(buffer), &a) == STATUS_SUCCESS);
    CHECK(reads == before && startReads == 1 && Flags(&a) == BC250_DIAG_FLAG_HADAPTER_NULL);
    CHECK(!strcmp(a.BucketingString, "bc250kmd_black_no_adapter"));
    CHECK(Ask(&pdoA, NULL, BC250_DIAG_TYPE_STARTDEVICE, buffer, sizeof(buffer), &a) == STATUS_SUCCESS);
    CHECK(startReads == 2 && !strcmp(a.BucketingString, "bc250kmd_start_started"));

    /* A device object that does not own the image, with a block that names it: no tier 2, no start record. */
    before = reads; i = startReads;
    CHECK(Ask(&pdoB, &devB, BC250_DIAG_TYPE_STARTDEVICE, buffer, sizeof(buffer), &a) == STATUS_SUCCESS);
    CHECK(reads == before && startReads == i && Flags(&a) == BC250_DIAG_FLAG_HADAPTER_UNUSED);
    CHECK(!strcmp(a.BucketingString, "bc250kmd_start_no_record"));
    CHECK(Ask(&pdoB, &devB, BC250_DIAG_TYPE_ADDDEVICE, buffer, sizeof(buffer), &a) == STATUS_SUCCESS);
    CHECK(reads == before && !strcmp(a.BucketingString, "bc250kmd_add_no_record"));

    /* The owner with a block of another device object: no tier 2. */
    CHECK(Ask(&pdoA, &devB, BC250_DIAG_TYPE_BLACKSCREEN, buffer, sizeof(buffer), &a) == STATUS_SUCCESS);
    CHECK(reads == before && Flags(&a) == BC250_DIAG_FLAG_HADAPTER_UNUSED);

    /* No device object: not the owner, flag bit 3, and the handle is not used. */
    CHECK(Ask(NULL, &devA, BC250_DIAG_TYPE_BLACKSCREEN, buffer, sizeof(buffer), &a) == STATUS_SUCCESS);
    CHECK(reads == before && Flags(&a) == (BC250_DIAG_FLAG_PDO_NULL | BC250_DIAG_FLAG_HADAPTER_UNUSED));

    /* An unknown type: STATUS_NOT_SUPPORTED, BufferSizeOut 0, the strings written. */
    CHECK(Ask(&pdoA, &devA, 7, buffer, sizeof(buffer), &a) == (NTSTATUS)BC250_DIAG_STATUS_NOT_SUPPORTED);
    CHECK(a.BufferSizeOut == 0 && !strcmp(a.BucketingString, "bc250kmd_unsupported_type"));

    /* No buffer, or a buffer of 0 bytes: BufferSizeOut 0, STATUS_SUCCESS, the strings written. */
    CHECK(Ask(&pdoA, &devA, BC250_DIAG_TYPE_ADDDEVICE, NULL, 4096, &a) == STATUS_SUCCESS);
    CHECK(a.BufferSizeOut == 0 && !strcmp(a.BucketingString, "bc250kmd_add_added"));
    CHECK(Ask(&pdoA, &devA, BC250_DIAG_TYPE_ADDDEVICE, buffer, 0, &a) == STATUS_SUCCESS && a.BufferSizeOut == 0);

    /* Unowned PDO with hAdapter NULL and with live owned devA: no tier 2, no start record, zero leakage. */
    {
        static int pdoC;
        before = reads; i = startReads;
        CHECK(Ask(&pdoB, NULL, BC250_DIAG_TYPE_STARTDEVICE, buffer, sizeof(buffer), &a) == STATUS_SUCCESS);
        CHECK(reads == before && startReads == i && Flags(&a) == BC250_DIAG_FLAG_HADAPTER_NULL);
        CHECK(!strcmp(a.BucketingString, "bc250kmd_start_no_record"));
        CHECK(Ask(&pdoC, &devA, BC250_DIAG_TYPE_STARTDEVICE, buffer, sizeof(buffer), &a) == STATUS_SUCCESS);
        CHECK(reads == before && startReads == i && Flags(&a) == BC250_DIAG_FLAG_HADAPTER_UNUSED);
        CHECK(!strcmp(a.BucketingString, "bc250kmd_start_no_record"));
    }

    /* Co-resident two-adapter diagnostic isolation: pdoA (Tier-2 STARTED vs distinct mirror DeviceInventory) and
       pdoB (FAILED WddmStart/gfx-initialize) both own slots in adapter_owner; matching hAdapter uses Tier-2
       Device->StartRecord directly (distinct from mirror), NULL hAdapter uses PDO-keyed mirror, and mismatched
       hAdapter in both directions never leaks the sibling's record. */
    {
        static const unsigned short stepWddm[] = L"WddmStart";
        static const unsigned short subGfx[] = L"gfx-initialize";
        static const unsigned short stepInv[] = L"DeviceInventory";
        BC250_START_RECORD_VIEW savedViewA = startViewA;
        owner2 = &pdoB;
        startPdoB = &pdoB;
        /* Make mirror startViewA distinct from devA.StartRecord to prove Tier-2 precedence on matching hAdapter. */
        startViewA.Result = BC250_START_RESULT_FAILED;
        startViewA.Status = (long)0xC000000DL;
        startViewA.DisplayStart = BC250_DISPLAY_START_NO_POST;
        startViewA.Step = stepInv;
        startViewA.SubStep = NULL;

        devB.StartRecord.Result = BC250_START_RESULT_FAILED;
        devB.StartRecord.Status = (long)0xC0000022UL;
        devB.StartRecord.DisplayStart = BC250_DISPLAY_START_NO_POST;
        devB.StartRecord.Step = stepWddm;
        devB.StartRecord.SubStep = subGfx;
        startViewB = devB.StartRecord;

        i = startReads;
        CHECK(Ask(&pdoA, &devA, BC250_DIAG_TYPE_STARTDEVICE, buffer, sizeof(buffer), &a) == STATUS_SUCCESS);
        CHECK(startReads == i && !strcmp(a.BucketingString, "bc250kmd_start_started"));
        CHECK(Ask(&pdoB, &devB, BC250_DIAG_TYPE_STARTDEVICE, buffer, sizeof(buffer), &a) == STATUS_SUCCESS);
        CHECK(startReads == i && !strcmp(a.BucketingString, "bc250kmd_start_WddmStart_gfx-initialize"));

        CHECK(Ask(&pdoA, NULL, BC250_DIAG_TYPE_STARTDEVICE, buffer, sizeof(buffer), &a) == STATUS_SUCCESS);
        CHECK(startReads == i + 1 && !strcmp(a.BucketingString, "bc250kmd_start_DeviceInventory"));
        CHECK(Ask(&pdoB, NULL, BC250_DIAG_TYPE_STARTDEVICE, buffer, sizeof(buffer), &a) == STATUS_SUCCESS);
        CHECK(startReads == i + 2 && !strcmp(a.BucketingString, "bc250kmd_start_WddmStart_gfx-initialize"));

        before = reads;
        CHECK(Ask(&pdoA, &devB, BC250_DIAG_TYPE_STARTDEVICE, buffer, sizeof(buffer), &a) == STATUS_SUCCESS);
        CHECK(reads == before && Flags(&a) == BC250_DIAG_FLAG_HADAPTER_UNUSED &&
              !strcmp(a.BucketingString, "bc250kmd_start_DeviceInventory"));
        CHECK(Ask(&pdoB, &devA, BC250_DIAG_TYPE_STARTDEVICE, buffer, sizeof(buffer), &a) == STATUS_SUCCESS);
        CHECK(reads == before && Flags(&a) == BC250_DIAG_FLAG_HADAPTER_UNUSED &&
              !strcmp(a.BucketingString, "bc250kmd_start_WddmStart_gfx-initialize"));
        startViewA = savedViewA;
        owner2 = NULL;
    }

    /* The first 16 calls of a load are logged, and no later one. */
    while (g_DiagCalls < 20) (void)Ask(&pdoA, &devA, BC250_DIAG_TYPE_STARTDEVICE, buffer, sizeof(buffer), &a);
    CHECK(logs == 16 && !strncmp(lastLog, "diag: #16 type ", 15));

    printf("diag collect: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
