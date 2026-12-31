/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test of the admission that StartDevice makes (ADR 0022): the resources from Windows (mmio.c MmioCheckResources),
 * the identity of the function itself (pnp.c PnpReadIdentity), and the register BAR (mmio.c MmioFindRegisterBar). The
 * runner puts the real functions in at ACTUAL_RESOURCES and ACTUAL_IDENTITY. The one hardware access that exists here
 * is the read of the configuration space, and the test counts each of them with its place and its length. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "device_profile.h"
#include "test/device_rows.h"
#include "bc250_mmio_bar.h"

typedef LONG NTSTATUS;
typedef LARGE_INTEGER PHYSICAL_ADDRESS;
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0L
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001L)
#undef STATUS_INVALID_PARAMETER         /* winnt.h has it as a DWORD */
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_DEVICE_DATA_ERROR ((NTSTATUS)0xC000009CL)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBL)
#define STATUS_DEVICE_CONFIGURATION_ERROR ((NTSTATUS)0xC0000182L)
#define DXGK_WHICHSPACE_CONFIG 0u
#define PCI_BAR0_OFFSET 0x10
#define BC250_DPAUDIO_AUD_N_DEFAULT 0x8000ul

/* wdm.h: the fields and the values that the driver uses. */
#define CmResourceTypePort 1
#define CmResourceTypeInterrupt 2
#define CmResourceTypeMemory 3
#define CmResourceTypeMemoryLarge 7
#define CM_RESOURCE_MEMORY_PREFETCHABLE 0x0004
#define CM_RESOURCE_MEMORY_BAR 0x0080
#pragma pack(push, 4)
typedef struct {
    UCHAR Type, ShareDisposition;
    USHORT Flags;
    union { struct { PHYSICAL_ADDRESS Start; ULONG Length; } Memory; } u;
} CM_PARTIAL_RESOURCE_DESCRIPTOR;
#pragma pack(pop)
typedef struct { USHORT Version, Revision; ULONG Count; CM_PARTIAL_RESOURCE_DESCRIPTOR PartialDescriptors[4]; } CM_PARTIAL_RESOURCE_LIST;
typedef struct { int InterfaceType; ULONG BusNumber; CM_PARTIAL_RESOURCE_LIST PartialResourceList; } CM_FULL_RESOURCE_DESCRIPTOR;
typedef struct { ULONG Count; CM_FULL_RESOURCE_DESCRIPTOR List[1]; } CM_RESOURCE_LIST;

/* wdm.h PCI_COMMON_HEADER up to the subsystem. */
typedef struct {
    USHORT VendorID, DeviceID, Command, Status;
    UCHAR RevisionID, ProgIf, SubClass, BaseClass, CacheLineSize, LatencyTimer, HeaderType, BIST;
    union { struct { ULONG BaseAddresses[6]; ULONG CIS; USHORT SubVendorID, SubSystemID; } type0; } u;
} PCI_COMMON_HEADER;
C_ASSERT(FIELD_OFFSET(PCI_COMMON_HEADER, RevisionID) == 0x08);
C_ASSERT(FIELD_OFFSET(PCI_COMMON_HEADER, u.type0.SubVendorID) == 0x2C);

typedef struct {
    struct {
        HANDLE DeviceHandle;
        NTSTATUS (*DxgkCbReadDeviceSpace)(HANDLE, ULONG, PVOID, ULONG, ULONG, PULONG);
    } Dxgk;
    struct { CM_RESOURCE_LIST* TranslatedResourceList; } DeviceInfo;
    const BC250_DEVICE_PROFILE* Profile;
    ULONG PciId, PowerWitness;
    BC250_PCI_IDENTITY PciIdentity;
    BOOLEAN PowerWitnessArmed;
    struct { ULONG AudN; } DpAudio;
} BC250_DEVICE;

static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

/* ---- the world of the start ------------------------------------------------------------------------------------- */
static UCHAR space[256];                /* the configuration space of the function */
static unsigned reads, failsAt, shortAt;
static struct { ULONG Offset, Bytes; } made[8];
static ULONG gate;                      /* the setting EnableMmio */
static unsigned binds;
static char logged[512];                /* every line of the case */
static CM_RESOURCE_LIST resources;
static BC250_DEVICE device;

static NTSTATUS ReadSpace(HANDLE handle, ULONG type, PVOID out, ULONG offset, ULONG bytes, PULONG count)
{
    CHECK(handle == (HANDLE)&device && type == DXGK_WHICHSPACE_CONFIG && bytes <= 4 && offset + bytes <= sizeof(space));
    if (reads < sizeof(made) / sizeof(made[0])) { made[reads].Offset = offset; made[reads].Bytes = bytes; }
    reads++;
    *count = 0;
    if (reads == failsAt || bytes > 4) return STATUS_UNSUCCESSFUL;     /* the place behind `out` has four bytes */
    *count = reads == shortAt ? bytes - 1u : bytes;
    memcpy(out, space + offset, *count);
    return STATUS_SUCCESS;
}
static ULONG GuardReadSetting(PCWSTR name, ULONG fallback) { CHECK(!wcscmp(name, L"EnableMmio") && fallback == 0); return gate; }
static void GuardLog(const char* format, ...)
{
    const size_t used = strlen(logged);
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(logged + used, sizeof(logged) - used, format, arguments);
    va_end(arguments);
}
static NTSTATUS Ps5PlatformBind(BC250_DEVICE* d) { (void)d; binds++; return STATUS_SUCCESS; }
static ULONG Bc250PowerWitnessOfDevice(ULONG pci) { return pci == 0x13FE1002ul ? 1u : 0u; }

/* ACTUAL_RESOURCES */
/* ACTUAL_IDENTITY */
#pragma warning(push)
#pragma warning(disable: 4459)
static NTSTATUS ProductionPostInventoryProcedureCheck(const BC250_DEVICE* device)
{
    NTSTATUS status = STATUS_SUCCESS;
/* ACTUAL_POST_INVENTORY */
    return status;
failed:
    return status;
}
#pragma warning(pop)

/* ---- cases -------------------------------------------------------------------------------------------------------- */
static void Put32(unsigned at, ULONG value) { memcpy(space + at, &value, sizeof(value)); }
static void Range(unsigned i, UCHAR type, USHORT flags, ULONGLONG start, ULONG length)
{
    CM_PARTIAL_RESOURCE_DESCRIPTOR* d = &resources.List[0].PartialResourceList.PartialDescriptors[i];
    d->Type = type; d->Flags = flags; d->u.Memory.Start.QuadPart = (LONGLONG)start; d->u.Memory.Length = length;
}
/* A BC-250 as Windows describes it: VRAM, doorbells, the register range, an interrupt. */
static void Reset(void)
{
    memset(space, 0, sizeof(space)); memset(&resources, 0, sizeof(resources)); memset(&device, 0, sizeof(device));
    reads = failsAt = shortAt = binds = 0; gate = 1; logged[0] = 0; memset(made, 0xFF, sizeof(made));
    Put32(0x00, 0x13FE1002ul); space[0x08] = 0x00; Put32(0x2C, 0x00001022ul); Put32(0x24, 0xFE800000ul);
    resources.Count = 1; resources.List[0].PartialResourceList.Count = 4;
    Range(0, CmResourceTypeMemory, CM_RESOURCE_MEMORY_PREFETCHABLE | CM_RESOURCE_MEMORY_BAR, 0x7C00000000ull, 0x10000000ul);
    Range(1, CmResourceTypeMemory, CM_RESOURCE_MEMORY_PREFETCHABLE | CM_RESOURCE_MEMORY_BAR, 0x7C10000000ull, 0x200000ul);
    Range(2, CmResourceTypeMemory, CM_RESOURCE_MEMORY_BAR, 0xFE800000ull, BC250_BAR5_LENGTH);
    Range(3, CmResourceTypeInterrupt, 0, 0, 0);
    device.Dxgk.DeviceHandle = (HANDLE)&device; device.Dxgk.DxgkCbReadDeviceSpace = ReadSpace;
    device.DeviceInfo.TranslatedResourceList = &resources;
    device.Profile = DeviceRow(0x1002u, 0x13FEu);
}
static int ReadIs(unsigned i, ULONG offset, ULONG bytes) { return made[i].Offset == offset && made[i].Bytes == bytes; }

/* A refusal of the resources comes before any access: the count of configuration reads stays zero. */
static void ResourcesRefused(unsigned line)
{
    const NTSTATUS status = MmioCheckResources(&device);
    checks++;
    if (status != STATUS_DEVICE_CONFIGURATION_ERROR || reads != 0 || !strstr(logged, "0x80000")) {
        failures++; printf("FAIL line %u: resources answered 0x%08lX after %u reads\n", line, (unsigned long)status, reads);
    }
}
static void TestResources(void)
{
    Reset(); CHECK(MmioCheckResources(&device) == STATUS_SUCCESS && reads == 0 && !logged[0]);
    /* The place in the list has no meaning, and neither have the flags. */
    Reset(); Range(0, CmResourceTypeMemory, 0, 0xFE800000ull, BC250_BAR5_LENGTH); Range(2, CmResourceTypeInterrupt, 0, 0, 0);
    CHECK(MmioCheckResources(&device) == STATUS_SUCCESS && reads == 0);

    Reset(); device.DeviceInfo.TranslatedResourceList = NULL; ResourcesRefused(__LINE__);
    Reset(); resources.Count = 0; ResourcesRefused(__LINE__);
    Reset(); resources.Count = 2; ResourcesRefused(__LINE__);                           /* not a WDM list */
    Reset(); resources.List[0].PartialResourceList.Count = 0; ResourcesRefused(__LINE__);
    Reset(); resources.List[0].PartialResourceList.Count = 2; ResourcesRefused(__LINE__);  /* the range is behind the end */
    Reset(); Range(2, CmResourceTypeMemory, 0, 0xFE800000ull, BC250_BAR5_LENGTH * 2); CHECK(MmioCheckResources(&device) == STATUS_SUCCESS && reads == 0);
    Reset(); Range(2, CmResourceTypeMemory, 0, 0xFE000000ull, BC250_BAR5_MAX_LENGTH); CHECK(MmioCheckResources(&device) == STATUS_SUCCESS && reads == 0);
    Reset(); Range(2, CmResourceTypeMemory, 0, 0xFE800000ull, BC250_BAR5_LENGTH / 2); ResourcesRefused(__LINE__);
    Reset(); Range(2, CmResourceTypeMemory, 0, 0xFE800000ull, BC250_BAR5_LENGTH + 0x10000ul); ResourcesRefused(__LINE__);
    Reset(); Range(2, CmResourceTypeMemory, 0, 0xFC000000ull, BC250_BAR5_MAX_LENGTH * 2); ResourcesRefused(__LINE__);
    Reset(); Range(2, CmResourceTypeMemory, 0, 0xFFFF0000ull, BC250_BAR5_LENGTH); ResourcesRefused(__LINE__);
    Reset(); Range(2, CmResourceTypePort, 0, 0xFE800000ull, BC250_BAR5_LENGTH); ResourcesRefused(__LINE__);
    Reset(); Range(2, CmResourceTypeMemoryLarge, 0, 0xFE800000ull, BC250_BAR5_LENGTH); ResourcesRefused(__LINE__);
    Reset(); Range(2, CmResourceTypeMemory, 0, 0x1FE800000ull, BC250_BAR5_LENGTH); ResourcesRefused(__LINE__);
    Reset(); Range(2, CmResourceTypeMemory, 0, 0, BC250_BAR5_LENGTH); ResourcesRefused(__LINE__);

    /* With a closed gate the driver maps no register, so a device without the range still starts. */
    Reset(); gate = 0; device.DeviceInfo.TranslatedResourceList = NULL;
    CHECK(MmioCheckResources(&device) == STATUS_SUCCESS && reads == 0 && !logged[0]);
}

static void TestRegisterBar(void)
{
    PHYSICAL_ADDRESS start;
    Reset(); start.QuadPart = -1;
    CHECK(MmioFindRegisterBar(&device, &start) == STATUS_SUCCESS && start.QuadPart == 0xFE800000ll && reads == 1 && ReadIs(0, 0x24, 4));
    /* The low four bits of a memory BAR are flags. */
    Reset(); Put32(0x24, 0xFE800008ul); CHECK(MmioFindRegisterBar(&device, &start) == STATUS_SUCCESS && start.QuadPart == 0xFE800000ll);
    /* The function and Windows must name the same place. */
    Reset(); Put32(0x24, 0xFE900000ul); start.QuadPart = -1;
    CHECK(MmioFindRegisterBar(&device, &start) == STATUS_DEVICE_CONFIGURATION_ERROR && start.QuadPart == 0);
    Reset(); Put32(0x24, 0xFE800001ul); CHECK(MmioFindRegisterBar(&device, &start) == STATUS_DEVICE_CONFIGURATION_ERROR && start.QuadPart == 0);
    Reset(); Put32(0x24, 0); CHECK(MmioFindRegisterBar(&device, &start) == STATUS_DEVICE_CONFIGURATION_ERROR && start.QuadPart == 0);
    Reset(); resources.Count = 2; CHECK(MmioFindRegisterBar(&device, &start) == STATUS_DEVICE_CONFIGURATION_ERROR && start.QuadPart == 0);
    Reset(); failsAt = 1; CHECK(MmioFindRegisterBar(&device, &start) == STATUS_UNSUCCESSFUL && start.QuadPart == 0);
    Reset(); shortAt = 1; CHECK(MmioFindRegisterBar(&device, &start) == STATUS_DEVICE_DATA_ERROR && start.QuadPart == 0);
}

/* The line of a refusal has the numbers that the driver read, and no other ones. */
static void IdentityRefused(NTSTATUS expected, unsigned expectedReads, unsigned line)
{
    const NTSTATUS status = PnpReadIdentity(&device);
    const int failed = failsAt != 0 || shortAt != 0, chip = !failed, board = !failed && reads == 3;
    checks++;
    if (status != expected || reads != expectedReads || binds != 0 || !strstr(logged, "refused before any mapping")) {
        failures++; printf("FAIL line %u: identity answered 0x%08lX after %u reads: %s\n", line, (unsigned long)status, reads, logged);
    }
    checks++;
    if (!strstr(logged, "PCI ") != !chip || !strstr(logged, "subsystem ") != !board || !strstr(logged, "revision ") != !board) {
        failures++; printf("FAIL line %u: the line does not have the numbers of %u reads: %s\n", line, reads, logged);
    }
}
static void TestIdentity(void)
{
    /* One board of the chip, as a row of the Legion Go will be. */
    static const BC250_DEVICE_PROFILE board = {
        0x1002u, 0x15BFu, "one board", 0, 0u, 0u, 0u, 1u, 2u, 3u, 12u, 12u, BC250_PLATFORM_GENERIC_AMD, BC250_DISPLAY_NONE,
        BC250_BUDGET_UMA_UNIFIED, BC250_CU_UNLOCK_NONE, 0u, 0ul, BC250_MATCH_SUBSYSTEM | BC250_MATCH_REVISION, 0x381217AAu, 4u };
    ULONG value;
    unsigned i;

    Reset();
    CHECK(PnpReadIdentity(&device) == STATUS_SUCCESS && device.PciId == 0x13FE1002ul && binds == 1);
    CHECK(reads == 3 && ReadIs(0, 0x00, 4) && ReadIs(1, 0x08, 1) && ReadIs(2, 0x2C, 4));
    CHECK(device.PowerWitness == 1 && !device.PowerWitnessArmed && device.DpAudio.AudN == 0x8000ul);
    CHECK(strstr(logged, "1002:13FE") && strstr(logged, "subsystem 00001022") && strstr(logged, "revision 00"));
    /* Any board of the chip, because its row has no condition. */
    Reset(); space[0x08] = 0xC1; Put32(0x2C, 0x12345678ul);
    CHECK(PnpReadIdentity(&device) == STATUS_SUCCESS && strstr(logged, "subsystem 12345678") && strstr(logged, "revision C1"));

    /* Another chip, or a function that is gone: one read, and nothing behind it. */
    Reset(); Put32(0x00, 0x15BF1002ul); IdentityRefused(STATUS_DEVICE_CONFIGURATION_ERROR, 1u, __LINE__); CHECK(device.PciId == 0x15BF1002ul);
    Reset(); Put32(0x00, 0x13FE1022ul); IdentityRefused(STATUS_DEVICE_CONFIGURATION_ERROR, 1u, __LINE__);
    Reset(); memset(space, 0xFF, sizeof(space)); IdentityRefused(STATUS_DEVICE_CONFIGURATION_ERROR, 1u, __LINE__);
    /* A read that fails or gives fewer bytes ends it, whichever of the three it is. */
    for (i = 1; i <= 3; i++) {
        Reset(); failsAt = i; IdentityRefused(STATUS_UNSUCCESSFUL, i, __LINE__);
        Reset(); shortAt = i; IdentityRefused(STATUS_DEVICE_DATA_ERROR, i, __LINE__);
    }
    CHECK(device.PciId == 0x13FE1002ul);
    Reset(); shortAt = 1; IdentityRefused(STATUS_DEVICE_DATA_ERROR, 1u, __LINE__); CHECK(device.PciId == 0);

    /* A field has at most four bytes. A longer one is refused before any read. */
    Reset(); value = 1;
    CHECK(PnpReadConfig(&device, 0x2C, 4, &value) == STATUS_SUCCESS && value == 0x00001022ul && reads == 1);
    CHECK(PnpReadConfig(&device, 0x2C, 5, &value) == STATUS_INVALID_PARAMETER && value == 0 && reads == 1);

    /* The conditions of a row hold for the function and not only for the text of Windows. */
    Reset(); device.Profile = &board; Put32(0x00, 0x15BF1002ul); space[0x08] = 4; Put32(0x2C, 0x381217AAul);
    CHECK(PnpReadIdentity(&device) == STATUS_SUCCESS && reads == 3 && device.PciId == 0x15BF1002ul);
    CHECK(device.PciIdentity.Vendor == 0x1002 && device.PciIdentity.Device == 0x15bf &&
          device.PciIdentity.Revision == 4 && device.PciIdentity.Subsystem == 0x381217aa);
    Reset(); device.Profile = &board; Put32(0x00, 0x15BF1002ul); space[0x08] = 4; Put32(0x2C, 0x381317AAul);
    IdentityRefused(STATUS_DEVICE_CONFIGURATION_ERROR, 3u, __LINE__); CHECK(strstr(logged, "381317AA"));
    Reset(); device.Profile = &board; Put32(0x00, 0x15BF1002ul); space[0x08] = 5; Put32(0x2C, 0x381217AAul);
    IdentityRefused(STATUS_DEVICE_CONFIGURATION_ERROR, 3u, __LINE__); CHECK(strstr(logged, "revision 05"));

    /* Defense-in-depth post-InventoryAdmit check in pnp.c: a row without a start procedure never proceeds. */
    Reset();
    CHECK(ProductionPostInventoryProcedureCheck(&device) == STATUS_SUCCESS);
    Reset(); device.Profile = NULL;
    CHECK(ProductionPostInventoryProcedureCheck(&device) == STATUS_NOT_SUPPORTED && strstr(logged, "unknown"));
    Reset(); device.Profile = &board;
    CHECK(ProductionPostInventoryProcedureCheck(&device) == STATUS_NOT_SUPPORTED && strstr(logged, "no start procedure"));
    Reset(); device.Profile = DeviceRow(0x1002u, 0x15BFu);
    CHECK(device.Profile != NULL && ProductionPostInventoryProcedureCheck(&device) == STATUS_SUCCESS);
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    {
        BC250_DEVICE_PROFILE invOnly = board;
        invOnly.InventoryOnly = 1u;
        Reset(); device.Profile = &invOnly;
        CHECK(ProductionPostInventoryProcedureCheck(&device) == STATUS_NOT_SUPPORTED);
    }
#endif
}

int main(void)
{
    TestResources();
    TestRegisterBar();
    TestIdentity();
    printf("start_admission_test: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
