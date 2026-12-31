/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test of the last step of the admission: driver/kmd/inventory.c with the real reader of the table
 * (ip_discovery.c) and the real register mapping of mmio.c. The stop of that mapping is here too.
 *
 *   inventory_test.exe <ip-discovery.bin of the BC-250>
 *
 * The runner puts the sources in at ACTUAL_MMIO and ACTUAL_INVENTORY. Below them is a small card: a register range of
 * which only the mapped part answers, video memory behind the index pair, and the callbacks of dxgkrnl. It writes down
 * each access, each mapping and each delay, and the test compares the complete list. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* A profile with no optional conditions omits its trailing fields. */
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#endif
#include "device_profile.h"
#ifdef __clang__
#pragma clang diagnostic pop
#undef C_ASSERT
#define C_ASSERT(e) _Static_assert((e), #e)
#endif
#include "test/device_rows.h"
#include "bc250_mmio_bar.h"
#include "ip_discovery.h"

typedef LONG NTSTATUS;
typedef LARGE_INTEGER PHYSICAL_ADDRESS;
typedef enum { MmNonCached = 0, MmCached = 1, MmWriteCombined = 2 } MEMORY_CACHING_TYPE;
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0L
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001L)
#define STATUS_DATA_ERROR ((NTSTATUS)0xC000003EL)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009AL)
#define STATUS_DEVICE_DATA_ERROR ((NTSTATUS)0xC000009CL)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3L)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBL)
#define STATUS_DEVICE_CONFIGURATION_ERROR ((NTSTATUS)0xC0000182L)
#define STATUS_NOT_FOUND ((NTSTATUS)0xC0000225L)
#define DXGK_WHICHSPACE_CONFIG 0u
#define PCI_BAR0_OFFSET 0x10
#define POOL_FLAG_PAGED 0x100u
#define BC250_TAG 0x35324342u
#define KernelMode 0

/* wdm.h: the fields and the values that the driver uses. */
#define CmResourceTypeMemory 3
#define CmResourceTypeDeviceSpecific 5
#define CM_RESOURCE_MEMORY_READ_WRITE 0x0000
#define CM_RESOURCE_MEMORY_WRITEABILITY_MASK 0x0003
#define CM_RESOURCE_MEMORY_COMPAT_FOR_INACCESSIBLE_RANGE 0x0100
#pragma pack(push, 4)
typedef struct {
    UCHAR Type, ShareDisposition;
    USHORT Flags;
    union {
        struct { PHYSICAL_ADDRESS Start; ULONG Length; } Memory;
        struct { ULONG DataSize, Reserved1, Reserved2; } DeviceSpecificData;
        struct { ULONG Level, Vector; ULONGLONG Affinity; } Interrupt;
    } u;
} CM_PARTIAL_RESOURCE_DESCRIPTOR;
#pragma pack(pop)
typedef struct { USHORT Version, Revision; ULONG Count; CM_PARTIAL_RESOURCE_DESCRIPTOR PartialDescriptors[1]; } CM_PARTIAL_RESOURCE_LIST;
typedef struct { int InterfaceType; ULONG BusNumber; CM_PARTIAL_RESOURCE_LIST PartialResourceList; } CM_FULL_RESOURCE_DESCRIPTOR;
typedef struct { ULONG Count; CM_FULL_RESOURCE_DESCRIPTOR List[1]; } CM_RESOURCE_LIST;

typedef struct { unsigned Stopped; } BC250_SMU_OWNER;
typedef struct {
    struct {
        HANDLE DeviceHandle;
        NTSTATUS (*DxgkCbReadDeviceSpace)(HANDLE, ULONG, PVOID, ULONG, ULONG, PULONG);
        NTSTATUS (*DxgkCbMapMemory)(HANDLE, PHYSICAL_ADDRESS, ULONG, BOOLEAN, BOOLEAN, MEMORY_CACHING_TYPE, PVOID*);
        NTSTATUS (*DxgkCbUnmapMemory)(HANDLE, PVOID);
    } Dxgk;
    struct { CM_RESOURCE_LIST* TranslatedResourceList; } DeviceInfo;
    const BC250_DEVICE_PROFILE* Profile;
    BC250_PCI_IDENTITY PciIdentity;
    BC250_SMU_OWNER Smu;
    volatile ULONG* Mmio;
    ULONG MmioLength;
    BOOLEAN MmioWriteEnabled, MmioGartEnabled, MmioPspEnabled, MmioGfxEnabled, MmioIhEnabled, DcnWriteEnabled, VidPnFlipEnabled;
} BC250_DEVICE;

static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

/* ---- the card ----------------------------------------------------------------------------------------------------- */
#define BAR5 0xFE800000ull
#define MESSAGE  0x58184u               /* mmMP0_SMN_C2PMSG_33 */
#define MEMSIZE  0x0378Cu               /* mmRCC_DEV0_EPF0_RCC_CONFIG_MEMSIZE */
#define INDEX    0x0u                   /* mmBIF_BX_PF_MM_INDEX */
#define DATA     0x4u                   /* mmBIF_BX_PF_MM_DATA */
#define INDEX_HI 0x18u                  /* mmBIF_BX_PF_MM_INDEX_HI */
#define DWORDS   (BC250_IP_IMAGE_BYTES / 4u)

typedef struct { char Kind; ULONG At, Value; } EVENT;
static EVENT events[12000];             /* c configuration read, m map, u unmap, r read, w write, s delay */
static unsigned eventCount;
static void Event(char kind, ULONG at, ULONG value)
{
    if (eventCount < RTL_NUMBER_OF(events)) { events[eventCount].Kind = kind; events[eventCount].At = at; events[eventCount].Value = value; }
    eventCount++;
}

static ULONG windows[8][16];            /* the addresses of the mappings: another place each time, so an old one shows */
static struct { ULONG* Base; ULONG At, Bytes; } live;
static unsigned maps, unmaps, mapFailsAt, unmapFailsAt, configFails, liveAtMap;
static NTSTATUS unmapError;
static ULONG bar5Register, memsize, readyAfter, index, indexHigh;
static ULONGLONG now;
static ULONG tick;                      /* how long one delay lasts, in 100 ns */
static UCHAR memory[BC250_IP_IMAGE_BYTES];      /* the video memory where the table is */
static unsigned strange;                /* accesses that no mapping has, writes to another register, other places */

static ULONG Place(volatile ULONG* r)
{
    ULONG_PTR a = (ULONG_PTR)r, base = (ULONG_PTR)live.Base;
    if (live.Base != NULL && a >= base && a + 4 <= base + live.Bytes) return live.At + (ULONG)(a - base);
    strange++;
    return 0xFFFFFFFFu;
}
static ULONG READ_REGISTER_ULONG(volatile ULONG* r)
{
    ULONG at = Place(r), value = 0xFFFFFFFFu;
    now += 10;                          /* one microsecond */
    if (at == MESSAGE) value = readyAfter == 0 ? 0x80000000u : (readyAfter--, 0x00000012u);
    else if (at == MEMSIZE) value = memsize;
    else if (at == DATA) {
        ULONGLONG address = (ULONGLONG)indexHigh << 31 | (index & 0x7FFFFFFFu), first = ((ULONGLONG)memsize << 20) - 65536u;
        if ((index & 0x80000000u) != 0 && address >= first && address + 4 <= first + sizeof(memory))
            memcpy(&value, memory + (address - first), 4);
        else strange++;                 /* a register, or video memory outside of the table */
    } else strange++;
    Event('r', at, value);
    return value;
}
static void WRITE_REGISTER_ULONG(volatile ULONG* r, ULONG value)
{
    ULONG at = Place(r);
    if (at == INDEX) index = value; else if (at == INDEX_HI) indexHigh = value; else strange++;
    Event('w', at, value);
}
static ULONGLONG KeQueryInterruptTime(void) { return now; }
static NTSTATUS KeDelayExecutionThread(int mode, BOOLEAN alertable, PLARGE_INTEGER interval)
{
    if (mode != KernelMode || alertable || interval->QuadPart != -10000) strange++;
    now += tick;
    Event('s', 0, 0);
    return STATUS_SUCCESS;
}

/* ---- dxgkrnl and the kernel --------------------------------------------------------------------------------------- */
static BC250_DEVICE device;
static CM_RESOURCE_LIST resources;
static NTSTATUS ReadSpace(HANDLE handle, ULONG type, PVOID out, ULONG offset, ULONG bytes, PULONG count)
{
    CHECK(handle == (HANDLE)&device && type == DXGK_WHICHSPACE_CONFIG && offset == 0x24 && bytes == 4);
    Event('c', offset, bytes);
    *count = 0;
    if (configFails) return STATUS_UNSUCCESSFUL;
    *count = bytes;
    memcpy(out, &bar5Register, 4);
    return STATUS_SUCCESS;
}
static NTSTATUS MapMemory(HANDLE handle, PHYSICAL_ADDRESS address, ULONG bytes, BOOLEAN io, BOOLEAN user, MEMORY_CACHING_TYPE cache,
                          PVOID* base)
{
    CHECK(handle == (HANDLE)&device && !io && !user && cache == MmNonCached);
    CHECK(address.QuadPart >= (LONGLONG)BAR5 && address.QuadPart + bytes <= (LONGLONG)(BAR5 + BC250_BAR5_LENGTH) &&
          bytes != 0 && bytes <= sizeof(windows[0]));
    if (live.Base != NULL) liveAtMap++;
    Event('m', (ULONG)(address.QuadPart - BAR5), bytes);
    if (++maps == mapFailsAt) return STATUS_INSUFFICIENT_RESOURCES;
    live.Base = windows[maps % RTL_NUMBER_OF(windows)]; live.At = (ULONG)(address.QuadPart - BAR5); live.Bytes = bytes;
    *base = live.Base;
    return STATUS_SUCCESS;
}
static NTSTATUS UnmapMemory(HANDLE handle, PVOID base)
{
    CHECK(handle == (HANDLE)&device && base != NULL && base == (PVOID)live.Base);
    Event('u', live.At, live.Bytes);
    if (++unmaps == unmapFailsAt) return unmapError;
    live.Base = NULL;
    return STATUS_SUCCESS;
}

/* The owner of the SMU has a copy of the address. It lets go while the mapping is still there. */
static void SmuOwnerStop(BC250_SMU_OWNER* owner) { CHECK(owner == &device.Smu && unmaps == 0u); owner->Stopped++; }

static BOOL poolFails, reportPoolFails;
static int blocksLive;
static PVOID ExAllocatePool2(ULONGLONG flags, size_t bytes, ULONG tag)
{
    CHECK(flags == POOL_FLAG_PAGED && tag == BC250_TAG);
    if (poolFails || (reportPoolFails && blocksLive)) return NULL;
    blocksLive++;
    return calloc(1, bytes);
}
static void ExFreePoolWithTag(PVOID p, ULONG tag) { CHECK(p != NULL && tag == BC250_TAG); blocksLive--; free(p); }

static ULONG gate;                      /* the setting EnableMmio */
static ULONG GuardReadSetting(PCWSTR name, ULONG fallback) { CHECK(!wcscmp(name, L"EnableMmio") && fallback == 0); return gate; }
static char lastLog[512];
static WCHAR detail[320];
static unsigned details;
static void GuardLog(const char* format, ...)
{
    va_list a;
    va_start(a, format); vsnprintf(lastLog, sizeof(lastLog), format, a); va_end(a);
}
static void GuardStartDetail(BC250_DEVICE* device, PCWSTR format, ...)
{
    va_list a;
    (void)device;
    va_start(a, format); _vsnwprintf_s(detail, RTL_NUMBER_OF(detail), _TRUNCATE, format, a); va_end(a);
    details++;
}
static NTSTATUS RtlStringCbVPrintfA(char* out, size_t bytes, const char* format, va_list arguments)
{ return _vsnprintf_s(out, bytes, _TRUNCATE, format, arguments) < 0 ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS; }

#ifdef AMDGPU_WDDM_LAB_FLAVOUR
#include "inventory_report.h"
#define STATUS_REQUEST_ABORTED ((NTSTATUS)0xC0000240L)
#define STATUS_CANNOT_MAKE ((NTSTATUS)0xC00002EAL)
#define STATUS_UNEXPECTED_IO_ERROR ((NTSTATUS)0xC00000E9L)

static ULONG imageBytes, savedBytes, writes;
static ULONGLONG attempt;
static NTSTATUS writeStatus;
static PCSTR product;
static unsigned char saved[NAGI_REPORT_MAX_BYTES];

static PCSTR DriverStateProductVersion(void) { return product; }
static ULONGLONG AccessAttempt(void) { return attempt; }
static BOOLEAN recordingChanged, marked;
static BOOLEAN AccessInventorySaved(ULONGLONG number)
{
    CHECK(number == attempt && number != 0 && !marked);
    CHECK(writes == 1 && writeStatus == STATUS_SUCCESS && savedBytes != 0);
    if (recordingChanged) return FALSE;
    marked = TRUE;
    return TRUE;
}
static void AccessImage(ULONG* stamp, ULONG* bytes) { *stamp = 0xfe11ee22; *bytes = imageBytes; }
static void KeQuerySystemTime(LARGE_INTEGER* time) { time->QuadPart = 0x1122334455667788LL; }
static NTSTATUS GuardKeepBinary(PCSTR kind, PCSTR entry, const void* header, ULONG bytes,
                                const void* body, ULONG rest)
{
    CHECK(!strcmp(kind, "inventory") && !strcmp(entry, "start"));
    CHECK(header != NULL && bytes <= sizeof(saved) && !body && rest == 0);
    CHECK(live.Base == NULL && maps == 3 && unmaps == maps && ++writes == 1);
    if (header != NULL && bytes <= sizeof(saved)) memcpy(saved, header, bytes);
    savedBytes = bytes;
    return writeStatus;
}
#endif

/* ACTUAL_MMIO */
/* ACTUAL_INVENTORY */

/* ---- tables ------------------------------------------------------------------------------------------------------- */
typedef struct { unsigned HwId, Instance, Die, Major, Minor, Revision, Bases, Base[8]; } RECORD;
static UCHAR unit[BC250_IP_IMAGE_BYTES];        /* the bytes that Linux copied on one BC-250 */
static RECORD unitRecords[64], records[64];
static unsigned unitCount, recordCount;

static void Put16(UCHAR* p, unsigned v) { p[0] = (UCHAR)v; p[1] = (UCHAR)(v >> 8); }
static void Put32(UCHAR* p, unsigned v) { Put16(p, v); Put16(p + 2, v >> 16); }
static unsigned Sum(const UCHAR* p, unsigned bytes) { unsigned sum = 0; while (bytes--) sum += *p++; return sum & 0xFFFFu; }

/* A good image with `records` on one die or on two. The layout is the one of AMD's header discovery.h. */
static void Build(void)
{
    enum { TABLE = 60, DIES = 2 };
    unsigned at = TABLE + 80u, die, i, k, dies = 1;

    memset(memory, 0, sizeof(memory));
    for (i = 0; i < recordCount; i++) if (records[i].Die != 0) dies = DIES;
    for (die = 0; die < dies; die++) {
        unsigned head = at, count = 0;
        Put16(memory + TABLE + 14u + die * 4u, die); Put16(memory + TABLE + 16u + die * 4u, head);
        at += 4u;
        for (i = 0; i < recordCount; i++) {
            const RECORD* r = &records[i];
            if (r->Die != die) continue;
            Put16(memory + at, r->HwId); memory[at + 2u] = (UCHAR)r->Instance; memory[at + 3u] = (UCHAR)r->Bases;
            memory[at + 4u] = (UCHAR)r->Major; memory[at + 5u] = (UCHAR)r->Minor; memory[at + 6u] = (UCHAR)r->Revision;
            at += 8u; count++;
            for (k = 0; k < r->Bases; k++, at += 4u) Put32(memory + at, r->Base[k]);
        }
        Put16(memory + head, die); Put16(memory + head + 2u, count);
    }
    Put32(memory + TABLE, 0x53445049u); Put16(memory + TABLE + 4u, 2u); Put16(memory + TABLE + 6u, at - TABLE);
    Put16(memory + TABLE + 12u, dies);
    Put32(memory, 0x28211407u); Put16(memory + 10u, at); Put16(memory + 12u, TABLE);
    Put16(memory + 14u, Sum(memory + TABLE, at - TABLE));
    Put16(memory + 8u, Sum(memory + 10u, at - 10u));
}

/* A BC-250 with 8 GiB of video memory, as its firmware leaves it. */
static void Reset(void)
{
    memset(&live, 0, sizeof(live)); memset(&resources, 0, sizeof(resources)); memset(&device, 0, sizeof(device));
    eventCount = maps = unmaps = mapFailsAt = unmapFailsAt = configFails = liveAtMap = strange = details = 0;
    bar5Register = (ULONG)BAR5; memsize = 0x2000u; readyAfter = 0; index = 0x12345678u; indexHigh = 0x77777777u;
    now = 5000000000ull; tick = 156250u; gate = 1; poolFails = FALSE; lastLog[0] = 0; detail[0] = 0;
    unmapError = STATUS_DEVICE_CONFIGURATION_ERROR;
    reportPoolFails = FALSE;
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    product = "0.7.216.65535";
    attempt = 0x100000002ull;
    imageBytes = 0x321000u;
    writes = savedBytes = 0;
    writeStatus = STATUS_SUCCESS;
#endif
    memcpy(memory, unit, sizeof(memory));
    memcpy(records, unitRecords, sizeof(records)); recordCount = unitCount;
    resources.Count = 1; resources.List[0].PartialResourceList.Count = 1;
    resources.List[0].PartialResourceList.PartialDescriptors[0].Type = CmResourceTypeMemory;
    resources.List[0].PartialResourceList.PartialDescriptors[0].u.Memory.Start.QuadPart = (LONGLONG)BAR5;
    resources.List[0].PartialResourceList.PartialDescriptors[0].u.Memory.Length = BC250_BAR5_LENGTH;
    device.Dxgk.DeviceHandle = (HANDLE)&device; device.Dxgk.DxgkCbReadDeviceSpace = ReadSpace;
    device.Dxgk.DxgkCbMapMemory = MapMemory; device.Dxgk.DxgkCbUnmapMemory = UnmapMemory;
    device.DeviceInfo.TranslatedResourceList = &resources;
    device.Profile = DeviceRow(0x1002u, 0x13FEu);
}

/* What is true after every end of the step, and never needs a word in a single case. */
static NTSTATUS Admit(void)
{
    NTSTATUS status = InventoryAdmit(&device);
    CHECK(strange == 0 && liveAtMap == 0 && blocksLive == 0 && eventCount <= RTL_NUMBER_OF(events));
    CHECK(live.Base == NULL || (unmapFailsAt != 0 && unmaps == unmapFailsAt));
    CHECK(details == (NT_SUCCESS(status) ? 0u : 1u));
    #ifdef AMDGPU_WDDM_LAB_FLAVOUR
    if (status == STATUS_REQUEST_ABORTED) CHECK(strstr(lastLog, "planned stop") != NULL);
    else
#endif
    if (!NT_SUCCESS(status)) CHECK(strstr(lastLog, "refused") != NULL && detail[0] != 0);
    return status;
}
static int Detail(const char* text)
{
    char narrow[320];
    size_t n = 0;
    (void)wcstombs_s(&n, narrow, sizeof(narrow), detail, _TRUNCATE);
    if (strstr(narrow, text) != NULL) return 1;
    printf("  detail '%s', expected '%s'\n", narrow, text);
    return 0;
}

/* ---- cases -------------------------------------------------------------------------------------------------------- */
/* The list of accesses that ADR 0022 permits, written down a second time from Linux: amdgpu_device_mm_access for the
 * dwords, and before it one read of the message and one of the size. `polls` is how often the firmware was not ready. */
static int EventsAre(unsigned polls)
{
    static EVENT want[RTL_NUMBER_OF(events)];
    const ULONGLONG first = ((ULONGLONG)memsize << 20) - 65536u;
    unsigned n = 0, i;
#define WANT(k, a, v) do { want[n].Kind = (k); want[n].At = (a); want[n].Value = (v); n++; } while (0)
    WANT('c', 0x24, 4);
    WANT('m', MESSAGE, 4);
    for (i = 0; i < polls; i++) { WANT('r', MESSAGE, 0x12); WANT('s', 0, 0); }
    WANT('r', MESSAGE, readyAfter == 0 ? 0x80000000u : 0x12u);
    WANT('u', MESSAGE, 4);
    WANT('m', MEMSIZE, 4); WANT('r', MEMSIZE, memsize); WANT('u', MEMSIZE, 4);
    WANT('m', INDEX, 28);
    for (i = 0; i < DWORDS; i++) {
        ULONG value;
        memcpy(&value, memory + i * 4u, 4);
        WANT('w', INDEX, (ULONG)(first + i * 4u) | 0x80000000u);
        if (i == 0) WANT('w', INDEX_HI, (ULONG)(first >> 31));
        WANT('r', DATA, value);
    }
    WANT('u', INDEX, 28);
#undef WANT
    if (n == eventCount && memcmp(events, want, n * sizeof(want[0])) == 0) return 1;
    for (i = 0; i < n && i < eventCount && memcmp(&events[i], &want[i], sizeof(want[0])) == 0; i++) { }
    printf("  %u events, %u expected, event %u is %c 0x%lX 0x%lX\n", eventCount, n, i, events[i].Kind, events[i].At, events[i].Value);
    return 0;
}

static void TestGood(void)
{
    static const ULONG sizes[] = { 0x2000u, 0x200u, 0xC00u, 0x4000u, 0x3000u, 0x100u };
    unsigned i;
    for (i = 0; i < RTL_NUMBER_OF(sizes); i++) {
        Reset(); memsize = sizes[i];
        CHECK(Admit() == STATUS_SUCCESS && EventsAre(0));
        CHECK(strstr(lastLog, "38 blocks") && strstr(lastLog, "version 2") && strstr(lastLog, "the 12 of this driver agree"));
    }
    /* The builder of the next cases makes a table that is as good as the one of the card. */
    Reset(); Build(); CHECK(Admit() == STATUS_SUCCESS && EventsAre(0) && strstr(lastLog, "38 blocks"));
}

static void TestFirmware(void)
{
    unsigned sleeps;
    Reset(); readyAfter = 3; CHECK(Admit() == STATUS_SUCCESS && EventsAre(3));
    /* It never says that it is ready: two seconds of time, whatever a delay lasts, and then the table decides. */
    Reset(); readyAfter = 1000000u; CHECK(Admit() == STATUS_SUCCESS);
    sleeps = (eventCount - 1u - 7u - 2u * DWORDS - 3u + 1u) / 2u;
    CHECK(sleeps == 128u && EventsAre(sleeps));
    Reset(); readyAfter = 1000000u; tick = 10000u; CHECK(Admit() == STATUS_SUCCESS);
    sleeps = (eventCount - 1u - 7u - 2u * DWORDS - 3u + 1u) / 2u;
    CHECK(sleeps > 1990u && sleeps <= 2000u && EventsAre(sleeps));
    Reset(); readyAfter = 1000000u; memset(memory, 0, sizeof(memory)); CHECK(Admit() == STATUS_NOT_FOUND);
}

/* Nothing at all may happen: the gate is closed, the chip has a fixed list, or there is no memory for the table. */
static void TestNothing(void)
{
    static const unsigned fixed[] = { 0x13FCu, 0x13DBu, 0x13F9u, 0x13FAu, 0x13FBu };
    unsigned i;
    Reset(); gate = 0; CHECK(Admit() == STATUS_SUCCESS && eventCount == 0);
    Reset(); gate = 2; CHECK(Admit() == STATUS_SUCCESS && eventCount == 0);
    Reset(); poolFails = TRUE; CHECK(Admit() == STATUS_INSUFFICIENT_RESOURCES && eventCount == 0 && Detail("no memory"));
    for (i = 0; i < RTL_NUMBER_OF(fixed); i++) {
        Reset(); device.Profile = DeviceRow(0x1002u, fixed[i]);
        CHECK(device.Profile != NULL && device.Profile->Inventory == BC250_INVENTORY_FIXED);
        CHECK(Admit() == STATUS_SUCCESS && eventCount == 0 && strstr(lastLog, "Oberon") != NULL);
    }
}

/* The transport fails at one place. The step ends there with the status of the call, and nothing more is mapped. */
static void TestTransport(void)
{
    static const unsigned mapAt[4] = { 0, 2, 5, 8 }, unmapAt[3] = { 4, 7, 0 };  /* how many events there are then */
    unsigned i;

    Reset(); configFails = 1; CHECK(Admit() == STATUS_UNSUCCESSFUL && eventCount == 1 && Detail("not read"));
    Reset(); bar5Register = 0xFE900000u; CHECK(Admit() == STATUS_DEVICE_CONFIGURATION_ERROR && eventCount == 1);
    Reset(); resources.List[0].PartialResourceList.Count = 0; CHECK(Admit() == STATUS_DEVICE_CONFIGURATION_ERROR && eventCount == 1);
    for (i = 1; i <= 3; i++) {
        Reset(); mapFailsAt = i;
        CHECK(Admit() == STATUS_INSUFFICIENT_RESOURCES && maps == i && unmaps == i - 1u && eventCount == mapAt[i] && Detail("not read"));
        Reset(); unmapFailsAt = i;
        CHECK(Admit() == STATUS_DEVICE_CONFIGURATION_ERROR && maps == i && unmaps == i && Detail("not read"));
        CHECK(i == 3 || eventCount == unmapAt[i - 1u]);
        CHECK(events[eventCount - 1u].Kind == 'u' && live.Base != NULL);
    }
    /* No video memory, or a function that answers no more: the index pair is never touched. */
    Reset(); memsize = 0; CHECK(Admit() == STATUS_DEVICE_NOT_READY && eventCount == 7 && Detail("0x0 MiB"));
    Reset(); memsize = 0xFFFFFFFFu; CHECK(Admit() == STATUS_DEVICE_NOT_READY && eventCount == 7 && Detail("0xFFFFFFFF MiB"));
}

/* The stop of the driver. It always ends without an address and with each gate closed. After a refused unmap the log says
 * that the mapping can stay, and the next start maps the range again. */
static void TestStop(void)
{
    PHYSICAL_ADDRESS start;
    unsigned refused;
    start.QuadPart = (LONGLONG)BAR5;
    for (refused = 0; refused <= 1u; refused++) {
        Reset(); unmapFailsAt = refused;
        CHECK(MmioMap(&device, start, sizeof(windows[0]), &device.Mmio) == STATUS_SUCCESS && device.Mmio != NULL);
        device.MmioLength = BC250_BAR5_LENGTH;
        device.MmioWriteEnabled = device.MmioGartEnabled = device.MmioPspEnabled = device.MmioGfxEnabled = TRUE;
        device.MmioIhEnabled = device.DcnWriteEnabled = device.VidPnFlipEnabled = TRUE;
        MmioStop(&device);
        CHECK(device.Mmio == NULL && device.MmioLength == 0 && device.Smu.Stopped == 1u && unmaps == 1u);
        CHECK(!device.MmioWriteEnabled && !device.MmioGartEnabled && !device.MmioPspEnabled && !device.MmioGfxEnabled);
        CHECK(!device.MmioIhEnabled && !device.DcnWriteEnabled && !device.VidPnFlipEnabled);
        CHECK((live.Base != NULL) == (refused != 0u) && (strstr(lastLog, "a mapping can stay") != NULL) == (refused != 0u));
        live.Base = NULL;
        CHECK(MmioMap(&device, start, sizeof(windows[0]), &device.Mmio) == STATUS_SUCCESS && maps == 2u && device.Mmio != NULL);
    }
    Reset(); MmioStop(&device); CHECK(eventCount == 0 && device.Smu.Stopped == 1u);      /* nothing was mapped */
}

/* No table, a damaged one and an unknown one are three refusals (ADR 0022). */
static void TestRefusals(void)
{
    Reset(); memset(memory, 0x00, sizeof(memory)); CHECK(Admit() == STATUS_NOT_FOUND && EventsAre(0) && Detail("0x00000000 is there"));
    Reset(); memset(memory, 0xFF, sizeof(memory)); CHECK(Admit() == STATUS_NOT_FOUND && Detail("0xFFFFFFFF is there"));
    Reset(); memory[500] ^= 1u; CHECK(Admit() == STATUS_DATA_ERROR && EventsAre(0) && Detail("the checksum of the image"));
    Reset(); memset(memory + 512, 0, sizeof(memory) - 512); CHECK(Admit() == STATUS_DATA_ERROR && Detail("the checksum of the image"));
    Reset(); recordCount = 0; Build(); CHECK(Admit() == STATUS_NOT_SUPPORTED && Detail("GC is 0 times"));
}

static RECORD* Find(unsigned hwId)
{
    unsigned i;
    for (i = 0; i < recordCount; i++) if (records[i].HwId == hwId) return &records[i];
    CHECK(!"the table of the card has the block");
    return &records[0];
}
static NTSTATUS Changed(void) { Build(); return Admit(); }

static void TestBlocks(void)
{
    /* The blocks of the driver a second time, with the number of register bases that AMD's header has for the chip. */
    static const struct { unsigned HwId; const char* Name; unsigned Bases; } known[] = {
        { 11, "GC ", 2 }, { 42, "SDMA0 ", 2 }, { 43, "SDMA1 ", 2 }, { 34, "MMHUB ", 1 }, { 40, "OSSSYS ", 1 }, { 108, "NBIF ", 4 },
        { 255, "MP0 ", 1 }, { 1, "MP1 ", 1 }, { 271, "DMU ", 4 }, { 3, "THM ", 1 }, { 4, "SMUIO ", 2 }, { 47, "CLKB ", 1 } };
    unsigned i, k, others = 0;

    C_ASSERT(RTL_NUMBER_OF(known) == RTL_NUMBER_OF(g_Known));
    for (i = 0; i < RTL_NUMBER_OF(known); i++) {
        const unsigned id = known[i].HwId;
        RECORD* r;
        Reset(); Find(id)->Major++;    CHECK(Changed() == STATUS_NOT_SUPPORTED && Detail(known[i].Name));
        Reset(); Find(id)->Minor++;    CHECK(Changed() == STATUS_NOT_SUPPORTED && Detail(known[i].Name));
        Reset(); Find(id)->Revision++; CHECK(Changed() == STATUS_NOT_SUPPORTED && Detail(known[i].Name));
        Reset(); Find(id)->Instance = 1; CHECK(Changed() == STATUS_NOT_SUPPORTED && Detail(known[i].Name));
        Reset(); Find(id)->Die = 1;    CHECK(Changed() == STATUS_NOT_SUPPORTED && Detail("on die 1"));
        Reset(); Find(id)->HwId = 0x7FF; CHECK(Changed() == STATUS_NOT_SUPPORTED && Detail(known[i].Name) && Detail("is 0 times"));
        Reset(); r = Find(id); records[recordCount] = *r; records[recordCount++].Instance = 1;      /* a second one */
        CHECK(Changed() == STATUS_NOT_SUPPORTED && Detail(known[i].Name) && Detail("is 2 times"));
        for (k = 0; k < Find(id)->Bases; k++) {
            /* The bases behind the ones of AMD's header have no register of ours, so they have no rule. */
            Reset(); Find(id)->Base[k] ^= 0x100u;
            CHECK(Changed() == (k < known[i].Bases ? STATUS_NOT_SUPPORTED : STATUS_SUCCESS));
            if (k < known[i].Bases) CHECK(Detail(known[i].Name) && Detail("has register base"));
        }
        Reset(); Find(id)->Bases = known[i].Bases;       CHECK(Changed() == STATUS_SUCCESS);
        Reset(); Find(id)->Bases = known[i].Bases - 1u;  CHECK(Changed() == STATUS_NOT_SUPPORTED && Detail("has register base"));
    }
    /* A block that the driver does not use has no rule: another version, a second one, none at all. */
    for (i = 0; i < unitCount; i++) {
        for (k = 0; k < RTL_NUMBER_OF(known) && known[k].HwId != unitRecords[i].HwId; k++) { }
        if (k < RTL_NUMBER_OF(known)) continue;
        others++;
        Reset(); records[i].Major ^= 1u; records[i].Instance ^= 1u; records[i].Base[0] ^= 0x100u; CHECK(Changed() == STATUS_SUCCESS);
        Reset(); records[i] = records[--recordCount]; CHECK(Changed() == STATUS_SUCCESS);
    }
    CHECK(others == unitCount - RTL_NUMBER_OF(known));
}

/* The rows of the driver and the list of inventory.c speak about the same chip. */
static void TestRows(void)
{
    unsigned i, tables = 0;
    for (i = 0; i < RTL_NUMBER_OF(g_Bc250DeviceProfiles); i++) {
        const BC250_DEVICE_PROFILE* row = &g_Bc250DeviceProfiles[i];
        if (Bc250StartProcedureOf(row) != BC250_PROCEDURE_GC_10_1_3) continue;
        CHECK(row->GcVersion == g_Known[0].Version && g_Known[0].HwId == GC_HWID);
        CHECK(row->SdmaVersion == g_Known[1].Version && row->SdmaVersion == g_Known[2].Version && row->DcnVersion == BC250_DCN_2_01);
        tables += row->Inventory == BC250_INVENTORY_TABLE;
        CHECK((row->Inventory == BC250_INVENTORY_TABLE) == (row->PciDevice == 0x13FEu));
    }
    CHECK(tables == 1);
}

#ifdef AMDGPU_WDDM_LAB_FLAVOUR
static void TestInputs(void)
{
    static const char* const bad[] = {
        "", ".1.2.3", "0..2.3", "0.1.2.", "0.1.2", "0.1.2.3.4", "0.1.2.3-tester",
        "0.1.2.65536", "65536.1.2.3", "000000.1.2.3", "0.1.-2.3", " 0.1.2.3"
    };
    struct {
        CM_RESOURCE_LIST List;
        CM_PARTIAL_RESOURCE_DESCRIPTOR Second;
        unsigned char Data[8];
    } sample = {0};
    CM_PARTIAL_RESOURCE_LIST* group = &sample.List.List[0].PartialResourceList;
    USHORT fields[4];
    unsigned i;

    CHECK(ProductFields("65535.0.10.5", fields));
    CHECK(fields[0] == 65535 && !fields[1] && fields[2] == 10 && fields[3] == 5);
    for (i = 0; i < RTL_NUMBER_OF(bad); ++i) CHECK(!ProductFields(bad[i], fields));
    CHECK(!ResourceBytes(NULL) && !ResourceBytes(&sample.List));
    sample.List.Count = 1;
    CHECK(!ResourceBytes(&sample.List));
    group->Count = ~0ul;
    CHECK(!ResourceBytes(&sample.List));
    group->Count = 2;
    group->PartialDescriptors[0].Type = CmResourceTypeDeviceSpecific;
    CHECK(!ResourceBytes(&sample.List));
    group->PartialDescriptors[0].Type = CmResourceTypeMemory;
    sample.Second.Type = CmResourceTypeDeviceSpecific;
    sample.Second.u.DeviceSpecificData.DataSize = ~0ul;
    CHECK(!ResourceBytes(&sample.List));
    sample.Second.u.DeviceSpecificData.DataSize = sizeof(sample.Data);
    CHECK(ResourceBytes(&sample.List) == 68);
    sample.List.Count = 2;
    CHECK(!ResourceBytes(&sample.List));
}

static ULONGLONG Field(unsigned at, unsigned bytes)
{
    ULONGLONG value = 0;
    CHECK(bytes <= sizeof(value) && at + bytes <= savedBytes);
    memcpy(&value, saved + at, bytes);
    return value;
}

static BC250_DEVICE_PROFILE captureProfile;
static struct {
    CM_RESOURCE_LIST List;
    CM_PARTIAL_RESOURCE_DESCRIPTOR Interrupt;
} assigned;

static void CaptureSetup(void)
{
    Reset();
    marked = recordingChanged = FALSE;
    captureProfile = *device.Profile;
    captureProfile.InventoryOnly = 1;
    device.Profile = &captureProfile;
    device.PciIdentity.Vendor = 0x1002;
    device.PciIdentity.Device = 0x13fe;
    device.PciIdentity.Subsystem = 0x12345678;
    device.PciIdentity.Revision = 0xc1;
    assigned.List = resources;
    assigned.List.List[0].PartialResourceList.Count = 2;
    assigned.Interrupt.Type = 2;
    assigned.Interrupt.Flags = 2;
    assigned.Interrupt.u.Interrupt.Level = 5;
    assigned.Interrupt.u.Interrupt.Vector = 49;
    assigned.Interrupt.u.Interrupt.Affinity = 0x8000000000000001ull;
    device.DeviceInfo.TranslatedResourceList = &assigned.List;
}

static void TestCapture(void)
{
    unsigned bytes;
    CaptureSetup();
    CHECK(Admit() == STATUS_REQUEST_ABORTED && writes == 1 && EventsAre(0));
    CHECK(Detail("planned stop") && marked);
    bytes = memory[10] | ((unsigned)memory[11] << 8);
    CHECK(Field(8, 4) == savedBytes && savedBytes == 88 + 60 + bytes + 12 * unitCount + 8);
    CHECK(Field(12, 4) == 60 && Field(16, 4) == bytes && Field(20, 4) == unitCount);
    CHECK(Field(24, 8) == attempt && Field(32, 8) == 0x1122334455667788ull && Field(79, 1) == 1);
    CHECK(Field(40, 8) == 0x200000000ull && Field(48, 8) == 0x1ffff0000ull);
    CHECK(Field(56, 8) == 0xffff00d800070000ull && Field(64, 4) == 0xc0000240u);
    CHECK(Field(68, 8) == 0x1234567813fe1002ull && Field(76, 1) == 0xc1);
    CHECK(Field(80, 4) == 0xfe11ee22 && Field(84, 4) == imageBytes);
    CHECK(!memcmp(saved + 88, &assigned.List, 60));
    CHECK(!memcmp(saved + 148, memory, bytes));
    CHECK(!memcmp(saved + savedBytes - 8, "DONE", 4));
    CaptureSetup(); attempt = 0;
    CHECK(Admit() == STATUS_CANNOT_MAKE && Detail("recording"));
    CHECK(eventCount == 0 && maps == 0 && unmaps == 0 && writes == 0 && savedBytes == 0 && !marked);
    CaptureSetup(); recordingChanged = TRUE;
    CHECK(Admit() == STATUS_CANNOT_MAKE && writes == 1 && !marked);
    CaptureSetup(); writeStatus = STATUS_UNEXPECTED_IO_ERROR;
    CHECK(Admit() == STATUS_CANNOT_MAKE && writes == 1 && !marked && EventsAre(0));
    CaptureSetup(); writeStatus = STATUS_UNSUCCESSFUL;
    CHECK(Admit() == STATUS_CANNOT_MAKE && writes == 1 && Detail("write failed"));
    CaptureSetup(); product = "0.1.2.65536";
    CHECK(Admit() == STATUS_CANNOT_MAKE && !writes);
    CaptureSetup(); imageBytes = 0;
    CHECK(Admit() == STATUS_CANNOT_MAKE && !writes);
    CaptureSetup(); reportPoolFails = TRUE;
    CHECK(Admit() == STATUS_CANNOT_MAKE && !writes);
    CaptureSetup(); assigned.List.Count = 2;
    CHECK(!NT_SUCCESS(Admit()) && !writes && maps == 0);
    CaptureSetup(); captureProfile.Inventory = BC250_INVENTORY_FIXED;
    CHECK(Admit() == STATUS_CANNOT_MAKE && !writes && eventCount == 0);
    CaptureSetup(); captureProfile.InventoryOnly = 2;
    CHECK(Admit() == STATUS_CANNOT_MAKE && !writes && eventCount == 0);
    CaptureSetup(); gate = 0;
    CHECK(Admit() == STATUS_CANNOT_MAKE && !writes && eventCount == 0);
    CaptureSetup(); unmapFailsAt = 3;
    CHECK(Admit() == STATUS_DEVICE_CONFIGURATION_ERROR && !writes);
    CaptureSetup(); unmapFailsAt = 3; unmapError = STATUS_REQUEST_ABORTED;
    CHECK(Admit() == STATUS_DEVICE_DATA_ERROR && !writes && Detail("C0000240"));
    CaptureSetup(); unmapFailsAt = 1; unmapError = STATUS_CANNOT_MAKE;
    CHECK(Admit() == STATUS_DEVICE_DATA_ERROR && !writes && Detail("C00002EA"));
    CaptureSetup(); records[recordCount] = *Find(11); ++recordCount;
    CHECK(Changed() == STATUS_CANNOT_MAKE && !writes);
    CaptureSetup(); records[recordCount] = *Find(11); records[recordCount++].Instance = 1;
    CHECK(Changed() == STATUS_REQUEST_ABORTED && writes == 1);
    CaptureSetup(); records[recordCount] = *Find(11); records[recordCount++].Die = 1;
    CHECK(Changed() == STATUS_REQUEST_ABORTED && writes == 1);
    CaptureSetup(); memory[10] = memory[11] = 0;
    CHECK(Admit() == STATUS_DATA_ERROR && !writes);
    CaptureSetup(); memset(memory, 0, sizeof(memory));
    CHECK(Admit() == STATUS_NOT_FOUND && !writes);
    {
        /* Exercise InventoryAdmit against a synthetic InventoryOnly capture row with Phoenix PCI identity. */
        const BC250_DEVICE_PROFILE* phx = DeviceRow(0x1002u, 0x15BFu);
        CaptureSetup();
        CHECK(phx != NULL);
        if (phx != NULL) {
            BC250_DEVICE_PROFILE phxCapture = *phx;
            phxCapture.GcVersion = 0u;
            phxCapture.SdmaVersion = 0u;
            phxCapture.DcnVersion = BC250_DCN_NONE;
            phxCapture.DisplayRoute = BC250_DISPLAY_NONE;
            phxCapture.InventoryOnly = 1u;
            device.Profile = &phxCapture;
            device.PciIdentity.Vendor = 0x1002u;
            device.PciIdentity.Device = 0x15BFu;
            device.PciIdentity.Subsystem = 0x381217AAu;
            device.PciIdentity.Revision = 0x04u;
            CHECK(Admit() == STATUS_REQUEST_ABORTED && writes == 1 && marked && EventsAre(0));
            CHECK(Field(64, 4) == 0xc0000240u && Field(68, 8) == 0x381217AA15BF1002ull && Field(76, 1) == 0x04u);
        }
    }
}
#endif

int main(int argc, char** argv)
{
    static BC250_IP_TABLE table;
    FILE* f = NULL;
    size_t read = 0;
    unsigned i, k;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc != 2 || fopen_s(&f, argv[1], "rb") != 0 || f == NULL) { printf("FAIL line %d: the table of the card\n", __LINE__); return 2; }
    read = fread(unit, 1, sizeof(unit), f);
    fclose(f);
    memcpy(table.Image, unit, sizeof(unit));
    CHECK(read == sizeof(unit) && Bc250IpTableCheck(&table) == BC250_IP_GOOD);
    unitCount = table.Count;
    for (i = 0; i < unitCount; i++) {
        const BC250_IP_BLOCK* b = &table.Blocks[i];
        RECORD* r = &unitRecords[i];
        r->HwId = b->HwId; r->Instance = b->Instance; r->Die = b->Die; r->Bases = b->Bases;
        r->Major = BC250_IP_MAJOR(b->Version); r->Minor = BC250_IP_MINOR(b->Version); r->Revision = BC250_IP_REVISION(b->Version);
        for (k = 0; k < b->Bases; k++) CHECK(k < RTL_NUMBER_OF(r->Base) && Bc250IpTableBase(&table, b, k, &r->Base[k]));
    }
    TestGood();
    TestFirmware();
    TestNothing();
    TestTransport();
    TestStop();
    TestRefusals();
    TestBlocks();
    TestRows();
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    TestInputs();
    TestCapture();
#endif
    printf("%s inventory: %u checks, %u failures\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
