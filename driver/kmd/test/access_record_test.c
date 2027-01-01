/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test of the recorder of hardware accesses: access_record.c, access_hook.h and the writer of its files in guard.c
 * with stand-ins for the kernel. The runner puts the real source in at ACTUAL_RECORDER and ACTUAL_WRITER. The stand-ins
 * behind the hook hold a small machine: some registers, ports and configuration words, so a wrong value or a wrong
 * order of access and record shows here. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AMDGPU_WDDM_LAB_FLAVOUR 1

/* ---- kernel types ---------------------------------------------------------------------------------------------- */
typedef LONG NTSTATUS;
typedef LARGE_INTEGER PHYSICAL_ADDRESS;
typedef UCHAR KIRQL;
typedef CHAR KPROCESSOR_MODE;
typedef enum { Cmos = 0, PCIConfiguration = 4 } BUS_DATA_TYPE;
#pragma warning(disable:4201)           /* the unnamed union of the kernel's own type */
typedef struct { union { PVOID VirtualAddress; PHYSICAL_ADDRESS PhysicalAddress; }; } MM_COPY_ADDRESS;
typedef void* PDEVICE_OBJECT;
typedef ULONG D3DDDI_VIDEO_PRESENT_TARGET_ID;
typedef struct { ULONG Unused; } DXGK_START_INFO, *PDXGK_START_INFO, DXGK_DISPLAY_INFORMATION, *PDXGK_DISPLAY_INFORMATION;
typedef struct { UCHAR Type; ULONGLONG Start, Length; } CM_PARTIAL_RESOURCE_DESCRIPTOR, *PCM_PARTIAL_RESOURCE_DESCRIPTOR;
typedef struct {
    ULONG Count;
    struct { struct { ULONG Count; CM_PARTIAL_RESOURCE_DESCRIPTOR PartialDescriptors[12]; } PartialResourceList; } List[1];
} CM_RESOURCE_LIST, *PCM_RESOURCE_LIST;
typedef struct { PCM_RESOURCE_LIST TranslatedResourceList; } DXGK_DEVICE_INFO, *PDXGK_DEVICE_INFO;
typedef NTSTATUS (APIENTRY* DXGKCB_GET_DEVICE_INFORMATION)(HANDLE, PDXGK_DEVICE_INFO);
typedef NTSTATUS (APIENTRY* DXGKCB_READ_DEVICE_SPACE)(HANDLE, ULONG, PVOID, ULONG, ULONG, PULONG);
typedef DXGKCB_READ_DEVICE_SPACE DXGKCB_WRITE_DEVICE_SPACE;
typedef enum { MmNonCached = 0, MmWriteCombined = 2 } MEMORY_CACHING_TYPE;
typedef NTSTATUS (APIENTRY* DXGKCB_MAP_MEMORY)(HANDLE, PHYSICAL_ADDRESS, ULONG, BOOLEAN, BOOLEAN, MEMORY_CACHING_TYPE, PVOID*);
typedef NTSTATUS (APIENTRY* DXGKCB_UNMAP_MEMORY)(HANDLE, PVOID);
typedef struct {
    ULONG Size;
    HANDLE DeviceHandle;
    DXGKCB_GET_DEVICE_INFORMATION DxgkCbGetDeviceInformation;
    DXGKCB_READ_DEVICE_SPACE DxgkCbReadDeviceSpace;
    DXGKCB_WRITE_DEVICE_SPACE DxgkCbWriteDeviceSpace;
    DXGKCB_MAP_MEMORY DxgkCbMapMemory;
    DXGKCB_UNMAP_MEMORY DxgkCbUnmapMemory;
    void* Last;
} DXGKRNL_INTERFACE, *PDXGKRNL_INTERFACE;

#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0L
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBL)
#define STATUS_REQUEST_ABORTED ((NTSTATUS)0xC0000240L)
#define STATUS_CANNOT_MAKE ((NTSTATUS)0xC00002EAL)
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001L)
#define KernelMode 0
#define MM_COPY_MEMORY_PHYSICAL 1u
#define MM_COPY_MEMORY_VIRTUAL 2u
#define CmResourceTypeInterrupt 2
#define CmResourceTypeMemory 3
#define CmResourceTypeMemoryLarge 7
#define POOL_FLAG_NON_PAGED 0x40u
#define BC250_TAG 0u
#define BC250_KMD_VERSION 0x00070D8u
#define DISPATCH_LEVEL 2

static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

/* ---- the machine ----------------------------------------------------------------------------------------------- */
static ULONG registers[64];             /* behind a mapping */
static UCHAR ports[256];
static ULONG config[64];
static volatile LONG* recorded;         /* the recorder's count of records, to see the order of record and access */
static LONG recordedAtStore;            /* the count when the last store went out */
static LONG recordedAtLoad;             /* the count when the last read came back */
static unsigned storesTotal;
static volatile LONG clockGate;         /* 1: a caller of the performance counter waits in it */
static volatile LONG clockWaits;
static volatile LONG deviceGate;        /* 1: an access waits at the device */
static volatile LONG deviceWaits;
static BOOL openWhenWaited;             /* the next wait for a lock or in KeDelayExecutionThread opens both gates */
static BOOL atLog;                      /* an access comes to the device with the next line of the log */
static void HoldRead(void);
static volatile LONG* writersInside;    /* the recorder's count of accesses, to see a free under one of them */
static void Waited(void) { if (openWhenWaited) { openWhenWaited = FALSE; clockGate = 0; deviceGate = 0; } }
static void (*atClock)(void);           /* runs with the next record, before the recorder reads the clock for it */
static void (*atLeave)(void);           /* runs when the next access has left the recorder */
static LONG ExchangeAdd(volatile LONG* to, LONG value)
{
    LONG before = InterlockedExchangeAdd(to, value);
    if (atLeave != NULL && value < 0) { void (*body)(void) = atLeave; atLeave = NULL; body(); }
    return before;
}
#undef InterlockedExchangeAdd
#define InterlockedExchangeAdd(to, value) ExchangeAdd(to, value)
static volatile LONG lockWaits;         /* 1: a thread came to a lock that another one has */
static void AtTheDevice(void)
{
    if (!deviceGate) return;
    InterlockedIncrement(&deviceWaits);
    while (deviceGate) Sleep(0);
}

static void Loaded(void) { AtTheDevice(); recordedAtLoad = recorded ? *recorded : 0; }
static UCHAR READ_REGISTER_UCHAR(volatile UCHAR* r) { Loaded(); return *r; }
static ULONG READ_REGISTER_ULONG(volatile ULONG* r) { Loaded(); return *r; }
static ULONG64 READ_REGISTER_ULONG64(volatile ULONG64* r) { Loaded(); return *r; }
static void Stored(void) { AtTheDevice(); storesTotal++; recordedAtStore = recorded ? *recorded : 0; }
static void WRITE_REGISTER_UCHAR(volatile UCHAR* r, UCHAR v) { Stored(); *r = v; }
static void WRITE_REGISTER_ULONG(volatile ULONG* r, ULONG v) { Stored(); *r = v; }
static void WRITE_REGISTER_ULONG64(volatile ULONG64* r, ULONG64 v) { Stored(); *r = v; }
static UCHAR READ_PORT_UCHAR(PUCHAR p) { Loaded(); return ports[(ULONG_PTR)p & 0xFF]; }
static void WRITE_PORT_UCHAR(PUCHAR p, UCHAR v) { Stored(); ports[(ULONG_PTR)p & 0xFF] = v; }
static BOOL mapFails;
static unsigned stalls, sleeps, copies;
static PVOID MmMapIoSpaceEx(PHYSICAL_ADDRESS p, SIZE_T bytes, ULONG protect)
{
    (void)bytes; (void)protect;
    return mapFails ? NULL : (PVOID)((UCHAR*)registers + (p.QuadPart & 0xFF));
}
static void MmUnmapIoSpace(PVOID base, SIZE_T bytes) { (void)base; (void)bytes; }
#define ALL 0xFFFFFFFFu
static ULONG busCount = ALL;            /* the count that the next bus data read answers with, ALL: its length */
static ULONG HalGetBusDataByOffset(BUS_DATA_TYPE type, ULONG bus, ULONG slot, PVOID buffer, ULONG offset, ULONG length)
{
    (void)type; (void)bus; (void)offset;
    Loaded();
    memset(buffer, 0x50 + (int)slot, min(busCount, length));
    return busCount == ALL ? length : busCount;
}
static NTSTATUS copyAnswer;
static NTSTATUS MmCopyMemory(PVOID target, MM_COPY_ADDRESS source, SIZE_T bytes, ULONG flags, PSIZE_T copied)
{ (void)target; (void)source; (void)flags; Loaded(); copies++; *copied = NT_SUCCESS(copyAnswer) ? bytes : 0; return copyAnswer; }
static void KeStallExecutionProcessor(ULONG us) { (void)us; stalls++; }
static NTSTATUS KeDelayExecutionThread(KPROCESSOR_MODE mode, BOOLEAN alertable, PLARGE_INTEGER interval)
{ (void)mode; (void)alertable; (void)interval; sleeps++; Waited(); Sleep(clockGate || deviceGate ? 0 : 1); return STATUS_SUCCESS; }

/* ---- the rest of the kernel ------------------------------------------------------------------------------------- */
static BOOL poolFails;
static unsigned allocations, frees;
static UCHAR* pool;
static size_t poolBytes;
static BOOL freedUnderWriter;
static void* PoolAllocate(size_t bytes)
{
    allocations++;
    if (poolFails) return NULL;
    pool = (UCHAR*)malloc(bytes + 64); poolBytes = bytes;
    if (pool == NULL) abort();
    memset(pool, 0, bytes); memset(pool + bytes, 0xA5, 64);
    return pool;
}
static BOOL PoolEndIntact(void)
{
    size_t i;
    for (i = 0; i < 64; i++) if (pool[poolBytes + i] != 0xA5) return FALSE;
    return TRUE;
}
static BOOL poolEndIntact = TRUE;
static void PoolFree(void* p)
{
    frees++;
    if (writersInside != NULL && *writersInside != 0) { freedUnderWriter = TRUE; return; }  /* the writer still uses it */
    if (!PoolEndIntact()) poolEndIntact = FALSE;
    free(p);
}
#define ExAllocatePool2(flags, bytes, tag) PoolAllocate(bytes)
#define ExFreePoolWithTag(p, tag) PoolFree(p)
static LARGE_INTEGER CounterRead(LARGE_INTEGER* frequency)
{
    LARGE_INTEGER now;
    if (atClock != NULL && frequency == NULL) { void (*body)(void) = atClock; atClock = NULL; body(); }
    if (clockGate && frequency == NULL) {
        InterlockedIncrement(&clockWaits);
        while (clockGate) Sleep(0);
    }
    QueryPerformanceCounter(&now);
    if (frequency) QueryPerformanceFrequency(frequency);
    return now;
}
#define KeQueryPerformanceCounter(f) CounterRead(f)
static LONGLONG systemTime = 0x01DC000000000000ll;
#define KeQuerySystemTime(t) ((t)->QuadPart = systemTime)
#define PsGetCurrentThreadId() ((HANDLE)(ULONG_PTR)GetCurrentThreadId())
#define HandleToULong(h) ((ULONG)(ULONG_PTR)(h))
static UCHAR irqlNow;
static BOOL dpcNow;
#define KeGetCurrentIrql() irqlNow
static unsigned dpcAskedBelow;          /* Microsoft gives DISPATCH_LEVEL for KeIsExecutingDpc */
static BOOL DpcNow(void) { if (irqlNow != DISPATCH_LEVEL) dpcAskedBelow++; return dpcNow; }
#define KeIsExecutingDpc() DpcNow()
#define KeGetCurrentProcessorNumberEx(p) GetCurrentProcessorNumber()
static volatile LONG lockReady, lockTooEarly;       /* a lock that is taken before KeInitializeSpinLock */
#define KeInitializeSpinLock(l) (*(l) = 0, lockReady = 1)
static void LockTake(KSPIN_LOCK* l, KIRQL* old)
{
    if (!lockReady) InterlockedIncrement(&lockTooEarly);
    *old = irqlNow; while (InterlockedExchange((volatile LONG*)l, 1)) { lockWaits = 1; Waited(); YieldProcessor(); }
}
#define KeAcquireSpinLock(l, old) LockTake(l, old)
#define KeReleaseSpinLock(l, old) (void)(old, InterlockedExchange((volatile LONG*)(l), 0))
#define RtlStringCbCopyA(to, bytes, from) strcpy_s(to, bytes, from)
static ULONGLONG RtlCmDecodeMemIoResource(PCM_PARTIAL_RESOURCE_DESCRIPTOR d, PULONGLONG start)
{ *start = d->Start; return d->Length; }

/* Observe the last write, its completion, the report of the file result, the return and the keep.
 * Ordinary log checks still inspect the recorder line, which precedes the final return. */
static char lastLog[256], startReturn[160];
static char fileOrder[12];
static unsigned observed;
static BOOL observeStart, keepEnabled = TRUE;
static void Observe(char step)
{
    if (!observeStart) return;
    if (observed >= sizeof(fileOrder) - 1) { CHECK(FALSE); return; }
    fileOrder[observed++] = step;
    fileOrder[observed] = 0;
}
static void GuardLog(const char* format, ...)
{
    va_list a;
    va_start(a, format);
    if (strstr(format, "access: start return ") == format) {
        vsnprintf(startReturn, sizeof(startReturn), format, a);
        Observe('R');
    } else {
        vsnprintf(lastLog, sizeof(lastLog), format, a);
        if (strstr(lastLog, "access: start 0x") == lastLog) Observe('B');
    }
    va_end(a);
    if (atLog) { atLog = FALSE; HoldRead(); openWhenWaited = FALSE; }
}
static void KeepRing(void) { Observe('K'); }
#include "../state/dword_keys.generated.h"
static const AMDGPU_STATE_SPEC keepSpec = {0};
const AMDGPU_STATE_SPEC *const AmdgpuDword_KeepLog = &keepSpec;
static unsigned keepReads;
static ULONG GuardReadDword(const AMDGPU_STATE_SPEC *key, ULONG fallback)
{
    ++keepReads;
    CHECK(key == &keepSpec && fallback == 0);
    return keepEnabled;
}

#include "access_record.h"
/* ---- the files: the calls of Windows below the writer of guard.c -------------------------------------------------- */
typedef struct { NTSTATUS Status; ULONG_PTR Information; } IO_STATUS_BLOCK;
typedef struct { SHORT Year, Month, Day, Hour, Minute, Second, Milliseconds, Weekday; } TIME_FIELDS;
typedef struct {
    WCHAR Path[80]; char Name[24];      /* of the file, and the entry in it */
    BC250_ACCESS_HEADER Head; BC250_ACCESS_RECORD* Records;
    unsigned Writes; BOOL Flushed;
} SAVED;
#define PASSIVE_LEVEL 0
#define FILE_CREATE 2u
#define STATUS_INVALID_DEVICE_STATE ((NTSTATUS)0xC0000184L)
#define STATUS_UNEXPECTED_IO_ERROR ((NTSTATUS)0xC00000E9L)
#define STATUS_OBJECT_NAME_COLLISION ((NTSTATUS)0xC0000035L)
#define LOGS ((HANDLE)(ULONG_PTR)0x10)
static SAVED files[64];
static unsigned fileCount, creates;     /* the files, and the calls that asked for one */
static int openHandles;
static unsigned keepLogStatuses;        /* writes of KeepStatus, the result of the keep log: never from here */
static NTSTATUS directoryAnswer, createAnswer, flushAnswer;
static unsigned badWrite;               /* 1 the header, 2 the records: this write ends with writeAnswer, */
static NTSTATUS writeAnswer;            /* and with one byte less when that is a success */
static void ForgetFiles(void) { fileCount = 0; }
static NTSTATUS KeepOpenDirectory(HANDLE* directory)
{
    CHECK(irqlNow == PASSIVE_LEVEL);
    if (!NT_SUCCESS(directoryAnswer)) return directoryAnswer;
    *directory = LOGS; openHandles++;
    return STATUS_SUCCESS;
}
static NTSTATUS KeepOpenFile(HANDLE directory, PCWSTR name, ULONG disposition, HANDLE* file)
{
    SAVED* f = &files[fileCount % 64];
    const WCHAR* entry = wcsrchr(name, L'-');
    unsigned i;
    CHECK(directory == LOGS && disposition == FILE_CREATE && entry != NULL);
    creates++; *file = NULL;
    if (!NT_SUCCESS(createAnswer)) return createAnswer;
    for (i = 0; i < min(fileCount, 64); i++) if (wcscmp(files[i].Path, name) == 0) return STATUS_OBJECT_NAME_COLLISION;
    fileCount++; openHandles++;
    free(f->Records); memset(f, 0, sizeof(*f));
    wcscpy_s(f->Path, RTL_NUMBER_OF(f->Path), name);
    if (entry != NULL) sprintf_s(f->Name, sizeof(f->Name), "%.*ls", (int)wcscspn(entry + 1, L"."), entry + 1);
    *file = f;
    return STATUS_SUCCESS;
}
static NTSTATUS ZwWriteFile(HANDLE file, void* event, void* apc, void* apcContext, IO_STATUS_BLOCK* io, PVOID data,
                            ULONG bytes, LARGE_INTEGER* offset, ULONG* key)
{
    SAVED* f = (SAVED*)file;
    BOOL bad = ++f->Writes == badWrite;
    ULONG came = bad ? bytes - 1 : bytes;
    (void)event; (void)apc; (void)apcContext; (void)key;
    if (bad && !NT_SUCCESS(writeAnswer)) return writeAnswer;
    if (f->Writes == 1) {
        CHECK(offset->QuadPart == 0 && bytes == sizeof(f->Head));
        memcpy(&f->Head, data, came);
    } else {
        CHECK(f->Writes == 2 && offset->QuadPart == sizeof(f->Head) && data != NULL);
        CHECK(bytes == f->Head.Records * sizeof(BC250_ACCESS_RECORD));
        f->Records = (BC250_ACCESS_RECORD*)malloc(bytes);
        if (f->Records == NULL) abort();
        if (data != NULL) memcpy(f->Records, data, came);
    }
    io->Status = STATUS_SUCCESS; io->Information = came;
    return STATUS_SUCCESS;
}
static NTSTATUS ZwFlushBuffersFile(HANDLE file, IO_STATUS_BLOCK* io)
{ (void)io; Observe('F'); ((SAVED*)file)->Flushed = NT_SUCCESS(flushAnswer); return flushAnswer; }
static NTSTATUS ZwClose(HANDLE handle)
{
    if (handle != LOGS) Observe('C');
    openHandles--;
    return STATUS_SUCCESS;
}
#define KeepStatus(status) ((void)(status), keepLogStatuses++)
static BOOLEAN apcsOff;
#define KeAreAllApcsDisabled() apcsOff
static void RtlTimeToTimeFields(const LARGE_INTEGER* time, TIME_FIELDS* t)
{
    FILETIME file = {time->LowPart, (DWORD)time->HighPart};
    SYSTEMTIME s;
    CHECK(FileTimeToSystemTime(&file, &s));
    t->Year = (SHORT)s.wYear; t->Month = (SHORT)s.wMonth; t->Day = (SHORT)s.wDay;
    t->Hour = (SHORT)s.wHour; t->Minute = (SHORT)s.wMinute; t->Second = (SHORT)s.wSecond;
    t->Milliseconds = (SHORT)s.wMilliseconds; t->Weekday = (SHORT)s.wDayOfWeek;
}
static NTSTATUS RtlStringCchPrintfW(WCHAR* to, size_t count, const WCHAR* format, ...)
{
    va_list a;
    int n;
    va_start(a, format); n = _vsnwprintf_s(to, count, _TRUNCATE, format, a); va_end(a);
    return n < 0 ? (NTSTATUS)0x80000005L : STATUS_SUCCESS;
}
/* ACTUAL_KEEP_RULES */
/* ACTUAL_WRITER */

/* ---- the driver: entries that a scenario fills -------------------------------------------------------------------- */
typedef void (*BODY)(void);
static BODY addBody, startBody, stopBody, removeBody;
static NTSTATUS addAnswer, startAnswer;
static PDXGKRNL_INTERFACE given;        /* what the start got */
typedef struct { PDEVICE_OBJECT PhysicalDeviceObject; } BC250_DEVICE;
static BC250_DEVICE adapter = {(PDEVICE_OBJECT)1}, foreign = {(PDEVICE_OBJECT)2};
static int AdapterOwnerIs(void* identity) { return identity == adapter.PhysicalDeviceObject; }
static NTSTATUS Bc250AddDevice(const PDEVICE_OBJECT o, PVOID* c) { (void)o; *c = NULL; if (addBody) addBody(); return addAnswer; }
static NTSTATUS Bc250StartDevice(const PVOID c, PDXGK_START_INFO i, PDXGKRNL_INTERFACE d, PULONG s, PULONG n)
{ (void)c; (void)i; *s = *n = 0; given = d; if (startBody) startBody(); return startAnswer; }
static NTSTATUS Bc250StopDevice(const PVOID c) { (void)c; if (stopBody) stopBody(); return STATUS_SUCCESS; }
static NTSTATUS Bc250RemoveDevice(const PVOID c) { (void)c; if (removeBody) removeBody(); return STATUS_SUCCESS; }
static BODY unloadBody;
static unsigned unloads;
static void Bc250Unload(void) { unloads++; if (unloadBody) unloadBody(); }
static NTSTATUS Bc250StopDeviceAndReleasePostDisplayOwnership(PVOID c, D3DDDI_VIDEO_PRESENT_TARGET_ID t,
                                                              PDXGK_DISPLAY_INFORMATION d)
{ (void)t; (void)d; return Bc250StopDevice(c); }

#include "access_hook.h"
/* ACTUAL_RECORDER */

/* The lab recorder switch in DriverEntry. The two handles stand for Parameters and its DefaultsV2 child. */
typedef void* PDRIVER_OBJECT;
typedef struct { PCWSTR Buffer; } UNICODE_STRING;
typedef struct { HANDLE Root; UNICODE_STRING* Name; ULONG Flags; } OBJECT_ATTRIBUTES;
#define DriverRegKeyParameters 1
#define OBJ_CASE_INSENSITIVE 0x40
#define OBJ_KERNEL_HANDLE 0x200
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xC0000034L)
#define STATUS_OBJECT_TYPE_MISMATCH ((NTSTATUS)0xC0000024L)
#define RtlInitUnicodeString(s,n) ((s)->Buffer = (n))
#define InitializeObjectAttributes(a,n,f,r,s) do { (a)->Root = (r); (a)->Name = (n); (a)->Flags = (f); } while (0)
static int rootValue, childValue, childOpens;
enum { Missing = -1, BadType = -2, ReadError = -3, OpenError = -4, ShortData = -5, LongData = -6, Denied = -7, NoChild = -8,
       WideData = -9 };

static NTSTATUS IoOpenDriverRegistryKey(PDRIVER_OBJECT driver, ULONG which, ULONG access, ULONG flags, HANDLE* out)
{
    CHECK(driver == &rootValue && which == DriverRegKeyParameters && access == KEY_QUERY_VALUE && flags == 0);
    if (rootValue == OpenError) return STATUS_UNSUCCESSFUL;
    ++openHandles;
    *out = &rootValue;
    return STATUS_SUCCESS;
}

static NTSTATUS ZwOpenKey(HANDLE* out, ULONG access, OBJECT_ATTRIBUTES* attrs)
{
    CHECK(attrs->Root == &rootValue && access == KEY_QUERY_VALUE && !wcscmp(attrs->Name->Buffer, L"DefaultsV2"));
    CHECK(attrs->Flags == (OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE));
    ++childOpens;
    if (childValue == NoChild) return STATUS_OBJECT_NAME_NOT_FOUND;
    if (childValue == OpenError) return STATUS_UNSUCCESSFUL;
    ++openHandles;
    *out = &childValue;
    return STATUS_SUCCESS;
}

/* A type or a length error can come with bytes that otherwise mean enabled. */
typedef struct {
    ULONG TitleIndex, Type, DataLength;
    UCHAR Data[1];
} KEY_VALUE_PARTIAL_INFORMATION, *PKEY_VALUE_PARTIAL_INFORMATION;
#define KeyValuePartialInformation 2
static NTSTATUS ZwQueryValueKey(HANDLE key, UNICODE_STRING* name, ULONG kind, PKEY_VALUE_PARTIAL_INFORMATION info,
                                 ULONG capacity, ULONG* length)
{
    int setting = key == &rootValue ? rootValue : childValue;
    ULONG data[8] = { setting < 0 ? 1u : (ULONG)setting };
    CHECK((key == &rootValue || key == &childValue) && !wcscmp(name->Buffer, L"LabAccessRecord"));
    CHECK(kind == KeyValuePartialInformation && capacity >= sizeof(*info));
    if (setting == Missing) return STATUS_OBJECT_NAME_NOT_FOUND;
    if (setting == ReadError) return STATUS_UNSUCCESSFUL;
    if (setting == Denied) return (NTSTATUS)0xC0000022L;
    info->Type = setting == BadType ? REG_SZ : REG_DWORD;
    /* WideData fits in the query buffer. Only the exact DWORD length check can reject it. */
    info->DataLength = setting == ShortData ? 2 : setting == WideData ? 8 :
                       setting == LongData ? sizeof(data) : sizeof(data[0]);
    *length = FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + info->DataLength;
    if (capacity < *length) return (NTSTATUS)0x80000005L;
    RtlCopyMemory(info->Data, data, info->DataLength);
    return STATUS_SUCCESS;
}

/* ACTUAL_READER */
/* ACTUAL_SELECTOR */

static void RecorderSetting(int root, int child, ULONG enabled, const char* source, const char* error)
{
    rootValue = root;
    childValue = child;
    childOpens = 0;
    lastLog[0] = 0;
    AccessRecordEnable(!enabled);
    GuardLabReadAccessRecord(&rootValue);
    CHECK(g_LabAccessRecord == enabled);
    CHECK(openHandles == 0 && childOpens == (root == Missing));
    if (source) CHECK(strstr(lastLog, source) != NULL);
    if (error) CHECK(strstr(lastLog, error) != NULL);
}

static void RecorderSettings(void)
{
    RecorderSetting(Missing, 1, 1, "DefaultsV2", NULL);
    RecorderSetting(0, 1, 0, "Parameters", NULL);
    RecorderSetting(1, 0, 1, "Parameters", NULL);
    RecorderSetting(2, 1, 0, "Parameters", NULL);
    RecorderSetting(Missing, 0, 0, "DefaultsV2", NULL);
    RecorderSetting(Missing, 2, 0, "DefaultsV2", NULL);
    RecorderSetting(Missing, Missing, 0, NULL, NULL);
    RecorderSetting(BadType, 1, 0, "Parameters", "C0000024");
    RecorderSetting(Missing, BadType, 0, "DefaultsV2", "C0000024");
    RecorderSetting(ReadError, 1, 0, "Parameters", "C0000001");
    RecorderSetting(Missing, ReadError, 0, "DefaultsV2", "C0000001");
    RecorderSetting(OpenError, 1, 0, "Parameters", "C0000001");
    RecorderSetting(Missing, OpenError, 0, "DefaultsV2", "C0000001");
    RecorderSetting(ShortData, 1, 0, "Parameters", "C0000024");
    RecorderSetting(Missing, ShortData, 0, "DefaultsV2", "C0000024");
    RecorderSetting(WideData, 1, 0, "Parameters", "C0000024");
    RecorderSetting(Missing, WideData, 0, "DefaultsV2", "C0000024");
    RecorderSetting(LongData, 1, 0, "Parameters", "80000005");
    RecorderSetting(Missing, LongData, 0, "DefaultsV2", "80000005");
    RecorderSetting(Denied, 1, 0, "Parameters", "C0000022");
    RecorderSetting(Missing, Denied, 0, "DefaultsV2", "C0000022");
    RecorderSetting(Missing, NoChild, 0, NULL, NULL);
}


/* ---- scenarios ------------------------------------------------------------------------------------------------- */
static const ULONGLONG BAR5 = 0xFE800000ull;
static volatile ULONG* mapped;
static CM_RESOURCE_LIST resources;
static NTSTATUS informationAnswer;
static NTSTATUS APIENTRY RealInformation(HANDLE h, PDXGK_DEVICE_INFO i)
{ (void)h; i->TranslatedResourceList = NT_SUCCESS(informationAnswer) ? &resources : NULL; return informationAnswer; }
static NTSTATUS readAnswer;             /* a failed read leaves the buffer of the caller as it was */
static ULONG readCount = ALL;           /* and a good one can be short */
static NTSTATUS APIENTRY RealRead(HANDLE h, ULONG t, PVOID b, ULONG o, ULONG l, PULONG n)
{
    (void)h; (void)t; *n = 0; Loaded();
    if (readAnswer == STATUS_SUCCESS) { *n = min(readCount, l); memcpy(b, (UCHAR*)config + o, *n); }
    return readAnswer;
}
static NTSTATUS APIENTRY RealWrite(HANDLE h, ULONG t, PVOID b, ULONG o, ULONG l, PULONG n)
{ (void)h; (void)t; Stored(); memcpy((UCHAR*)config + o, b, l); *n = l; return STATUS_SUCCESS; }

static NTSTATUS windowsAnswer;          /* of the map and of the unmap */
static struct { HANDLE Device; LONGLONG Physical; ULONG Bytes; BOOLEAN Io, User; MEMORY_CACHING_TYPE Cache; PVOID Gone; } asked;
static NTSTATUS APIENTRY RealMap(HANDLE h, PHYSICAL_ADDRESS p, ULONG bytes, BOOLEAN io, BOOLEAN user, MEMORY_CACHING_TYPE c,
                                 PVOID* base)
{
    asked.Device = h; asked.Physical = p.QuadPart; asked.Bytes = bytes; asked.Io = io; asked.User = user; asked.Cache = c;
    if (windowsAnswer == STATUS_SUCCESS) *base = (UCHAR*)registers + (p.QuadPart & 0xFF);
    return windowsAnswer;
}
static NTSTATUS APIENTRY RealUnmap(HANDLE h, PVOID base) { AtTheDevice(); asked.Device = h; asked.Gone = base; return windowsAnswer; }

static void MapBar5(void)
{
    PHYSICAL_ADDRESS p;
    p.QuadPart = (LONGLONG)BAR5;
    mapped = (volatile ULONG*)MmMapIoSpaceEx(p, 0x80000, 0);
}
/* The record of a write is there before the store, and the one of a read comes after the read came back. */
#define STORE_CHECK() CHECK(recorded == NULL || recordedAtStore == *recorded)
#define LOAD_CHECK() CHECK(recorded == NULL || recordedAtLoad + 1 == *recorded)
static void EveryForm(void)
{
    LARGE_INTEGER interval;
    MM_COPY_ADDRESS source;
    DXGK_DEVICE_INFO info;
    SIZE_T copied;
    ULONG value = 0x55AA, count = 0;
    UCHAR block[32];

    CHECK(NT_SUCCESS(given->DxgkCbGetDeviceInformation(given->DeviceHandle, &info)));
    CHECK(NT_SUCCESS(given->DxgkCbReadDeviceSpace(given->DeviceHandle, 0, &value, 0x10, 4, &count)) && value == config[4]);
    LOAD_CHECK();
    CHECK(NT_SUCCESS(given->DxgkCbReadDeviceSpace(given->DeviceHandle, 0, block, 0, 32, &count)) && count == 32);
    LOAD_CHECK();
    value = 0x12345678;
    CHECK(NT_SUCCESS(given->DxgkCbWriteDeviceSpace(given->DeviceHandle, 0, &value, 0x20, 4, &count)) && config[8] == value);
    STORE_CHECK();
    MapBar5();
    CHECK(mapped != NULL);
    registers[2] = 0xCAFE0002; registers[4] = 0xCAFE0004; registers[5] = 0xCAFE0005;
    CHECK(READ_REGISTER_ULONG(&mapped[2]) == 0xCAFE0002);
    LOAD_CHECK();
    CHECK(READ_REGISTER_ULONG64((volatile ULONG64*)&mapped[4]) == 0xCAFE0005CAFE0004ull);
    LOAD_CHECK();
    CHECK(READ_REGISTER_UCHAR((volatile UCHAR*)&mapped[2]) == 0x02);
    LOAD_CHECK();
    WRITE_REGISTER_ULONG(&mapped[3], 0xBEEF0003);
    STORE_CHECK();
    CHECK(registers[3] == 0xBEEF0003);
    WRITE_REGISTER_ULONG64((volatile ULONG64*)&mapped[6], 0x1111222233334444ull);
    STORE_CHECK();
    CHECK(registers[6] == 0x33334444 && registers[7] == 0x11112222);
    WRITE_REGISTER_UCHAR((volatile UCHAR*)&mapped[3], 0x77);
    STORE_CHECK();
    CHECK(registers[3] == 0xBEEF0077);
    WRITE_PORT_UCHAR((PUCHAR)(ULONG_PTR)0x2E, 0x87);
    STORE_CHECK();
    CHECK(ports[0x2E] == 0x87 && READ_PORT_UCHAR((PUCHAR)(ULONG_PTR)0x2E) == 0x87);
    LOAD_CHECK();
    block[0] = 0;
    CHECK(HalGetBusDataByOffset(Cmos, 0, 0x0D, block, 0, 1) == 1 && block[0] == 0x5D);
    LOAD_CHECK();
    source.PhysicalAddress.QuadPart = 0x9FC00000;
    CHECK(NT_SUCCESS(MmCopyMemory(block, source, 16, MM_COPY_MEMORY_PHYSICAL, &copied)) && copied == 16);
    LOAD_CHECK();
    source.VirtualAddress = block;
    CHECK(NT_SUCCESS(MmCopyMemory(block, source, 8, MM_COPY_MEMORY_VIRTUAL, &copied)) && copied == 8);
    KeStallExecutionProcessor(50);
    interval.QuadPart = -10000;
    CHECK(NT_SUCCESS(KeDelayExecutionThread(KernelMode, FALSE, &interval)));
}
static void EveryFormAtDispatch(void) { irqlNow = DISPATCH_LEVEL; EveryForm(); irqlNow = PASSIVE_LEVEL; }
static void FailedReads(void)
{
    MM_COPY_ADDRESS source;
    SIZE_T copied = 1;
    ULONG value = 0x55AA, count = 1;
    UCHAR block[32] = {0};

    readAnswer = STATUS_UNSUCCESSFUL;
    CHECK(given->DxgkCbReadDeviceSpace(given->DeviceHandle, 0, &value, 0x10, 4, &count) == STATUS_UNSUCCESSFUL);
    CHECK(value == 0x55AA && count == 0);
    CHECK(given->DxgkCbReadDeviceSpace(given->DeviceHandle, 0, block, 0x20, 32, &count) == STATUS_UNSUCCESSFUL);
    readAnswer = STATUS_SUCCESS;
    value = 0xEEEEEEEE; config[4] = 0xFE80000C; readCount = 2;
    CHECK(given->DxgkCbReadDeviceSpace(given->DeviceHandle, 0, &value, 0x10, 4, &count) == STATUS_SUCCESS);
    CHECK(value == 0xEEEE000C && count == 2);
    readCount = ALL;
    source.PhysicalAddress.QuadPart = 0x9FC00000; copyAnswer = STATUS_UNSUCCESSFUL;
    CHECK(MmCopyMemory(block, source, 16, MM_COPY_MEMORY_PHYSICAL, &copied) == STATUS_UNSUCCESSFUL && copied == 0);
    copyAnswer = STATUS_SUCCESS;
}
/* The count that Windows answers with is not the length of the buffer: 0xEE is memory behind it, or old content. */
static ULONG BusRead(BUS_DATA_TYPE type, ULONG bus, ULONG slot, ULONG offset, ULONG length, ULONG count)
{
    UCHAR block[32];
    ULONG answer;
    memset(block, 0xEE, sizeof(block));
    busCount = count; answer = HalGetBusDataByOffset(type, bus, slot, block, offset, length); busCount = ALL;
    return answer;
}
static void BusReads(void)
{
    CHECK(BusRead(Cmos, 1, 0x90, 0, 28, ALL) == 28 && BusRead(Cmos, 1, 0, 0x90, 28, ALL) == 28);
    CHECK(BusRead(Cmos, 0, 0x0D, 0, 1, 8) == 8 && BusRead(Cmos, 0, 0x0D, 0, 4, 2) == 2 && BusRead(Cmos, 0, 0x0D, 0, 4, 0) == 0);
    CHECK(BusRead(PCIConfiguration, 0x12345, 2, 0x10, 4, ALL) == 4);
}
static void WindowsMaps(void)
{
    PHYSICAL_ADDRESS p;
    PVOID base = NULL;
    NTSTATUS expected = windowsAnswer;

    p.QuadPart = (LONGLONG)BAR5 + 8;
    CHECK(given->DxgkCbMapMemory((HANDLE)3, p, 28, FALSE, TRUE, MmWriteCombined, &base) == expected);
    CHECK(asked.Device == (HANDLE)3 && asked.Physical == p.QuadPart && asked.Bytes == 28 && !asked.Io && asked.User &&
          asked.Cache == MmWriteCombined);
    CHECK(base == (expected == STATUS_SUCCESS ? (PVOID)&registers[2] : NULL));
    if (base != NULL) mapped = (volatile ULONG*)base;
}
static void WindowsUnmaps(void)
{
    NTSTATUS expected = windowsAnswer;
    asked.Gone = NULL;
    CHECK(given->DxgkCbUnmapMemory((HANDLE)4, (PVOID)mapped) == expected);
    CHECK(asked.Device == (HANDLE)4 && asked.Gone == (PVOID)mapped);
}
static BOOL lockHeld;
static void IsLockHeld(void) { lockHeld = g_Access.MapLock != 0; }
static void WindowsMapsAndUnmaps(void)
{
    lockHeld = FALSE; atClock = IsLockHeld; WindowsMaps(); CHECK(lockHeld);     /* the table and the record are one step */
    (void)READ_REGISTER_ULONG(&mapped[1]);
    lockHeld = FALSE; atClock = IsLockHeld; WindowsUnmaps(); CHECK(lockHeld);
    windowsAnswer = (NTSTATUS)0xC000009AL;      /* it refuses a map, and then an unmap */
    WindowsMaps();
    windowsAnswer = STATUS_SUCCESS;
    WindowsMaps();
    windowsAnswer = (NTSTATUS)0xC000000DL;
    WindowsUnmaps();
    windowsAnswer = STATUS_SUCCESS;
}
static void ReadOne(void) { (void)READ_REGISTER_ULONG(&mapped[2]); }
static void Unmap(void) { ReadOne(); MmUnmapIoSpace((PVOID)mapped, 0x80000); }
static void FailedStart(void) { MapBar5(); ReadOne(); Bc250StopDevice(NULL); }
static void RemoveWithStop(void) { Bc250StopDevice(NULL); }
static void EntryInside(void)
{
    MapBar5(); (void)AccessStopDevice(NULL);
    CHECK(strstr(lastLog, "access: no recording of stop") != NULL);
    ReadOne();
}

static DXGKRNL_INTERFACE interfaceOfWindows;
static ULONG sources, children;
static PVOID context;
static NTSTATUS Add(void) { return AccessAddDevice((PDEVICE_OBJECT)1, &context); }
static NTSTATUS Start(void) { return AccessStartDevice(&adapter, NULL, &interfaceOfWindows, &sources, &children); }

static const BC250_ACCESS_RECORD* Record(unsigned file, unsigned index)
{
    static const BC250_ACCESS_RECORD none = {0};
    return file < fileCount && index < files[file].Head.Records ? &files[file].Records[index] : &none;
}
#define IS(file, index, kind, width, address, value) \
    (Record(file, index)->Kind == (kind) && Record(file, index)->Width == (width) && \
     Record(file, index)->Address == (ULONGLONG)(address) && Record(file, index)->Value == (ULONGLONG)(value))

static void SwitchOff(ULONG value)
{
    AccessRecordEnable(value);
    recorded = NULL; allocations = 0; ForgetFiles();
    startBody = EveryForm; startAnswer = STATUS_SUCCESS;
    CHECK(Add() == STATUS_SUCCESS && Start() == STATUS_SUCCESS);
    CHECK(given == &interfaceOfWindows);        /* the driver gets the interface of Windows itself */
    startBody = NULL; stopBody = Unmap; AccessStopDevice(NULL); stopBody = NULL; AccessRemoveDevice(NULL);
    CHECK(allocations == 0 && fileCount == 0 && g_Access.Gate == 0);
}

static ULONGLONG during, otherThread;
static DWORD WINAPI ReadOtherThread(void* unused)
{
    (void)unused;
    otherThread = AccessAttempt();
    if (AccessInventorySaved(during)) otherThread = ~0ULL;
    return 0;
}
static void ReadAttempt(void)
{
    HANDLE worker;
    during = AccessAttempt();
    CHECK(!AccessInventorySaved(during + 1));
    InterlockedAnd(&g_Access.Gate, ~GATE_OPEN);
    CHECK(AccessAttempt() == 0 && !AccessInventorySaved(during));
    InterlockedOr(&g_Access.Gate, GATE_OPEN);
    otherThread = ~0ULL;
    worker = CreateThread(NULL, 0, ReadOtherThread, NULL, 0, NULL);
    CHECK(worker != NULL);
    if (worker) {
        CHECK(WaitForSingleObject(worker, INFINITE) == WAIT_OBJECT_0);
        CHECK(otherThread == 0);
        CloseHandle(worker);
    }
}

static void StartDuringAdd(void)
{
    BC250_ACCESS_RECORD* outer = g_Access.Records;
    CHECK(Start() == STATUS_SUCCESS);
    CHECK(g_Access.Records == outer);
    /* If the nested entry took the buffer, the outer entry cannot finish. */
    if (g_Access.Records != outer) exit(EXIT_FAILURE);
}
static void OtherEntry(void)
{
    ForgetFiles();
    during = ~0ULL;
    startBody = ReadAttempt;
    startAnswer = STATUS_SUCCESS;
    addBody = StartDuringAdd;
    CHECK(Add() == STATUS_SUCCESS);
    CHECK(fileCount == 1 && strcmp(files[0].Head.Entry, "add") == 0);
    CHECK(during == 0);
    startBody = addBody = NULL;
}

static void AttemptNumber(void)
{
    ForgetFiles();
    during = 0;
    startBody = ReadAttempt;
    startAnswer = STATUS_SUCCESS;
    CHECK(AccessAttempt() == 0);
    CHECK(Start() == STATUS_SUCCESS);
    CHECK(fileCount == 1 && during != 0 && during == files[0].Head.Begin);
    CHECK(AccessAttempt() == 0);
    startBody = NULL;
}

static void RefusedAdd(void)
{
    ForgetFiles();
    addAnswer = STATUS_NOT_SUPPORTED;
    CHECK(Add() == STATUS_NOT_SUPPORTED);
    addAnswer = STATUS_SUCCESS;
    CHECK(fileCount == 1 && strcmp(files[0].Name, "add") == 0 && strcmp(files[0].Head.Entry, "add") == 0);
    CHECK(files[0].Head.Records == 0 && files[0].Head.Lost == 0 && files[0].Head.Status == (ULONG)STATUS_NOT_SUPPORTED);
    CHECK(files[0].Head.Magic == BC250_ACCESS_MAGIC && files[0].Head.Version == BC250_ACCESS_VERSION &&
          files[0].Head.RecordBytes == 32 && sizeof(BC250_ACCESS_RECORD) == 32 && sizeof(BC250_ACCESS_HEADER) == 72);
    CHECK(wcscmp(files[0].Path, L"access-20250728-204131-427-add.bin") == 0 && files[0].Flushed);
}

static void EachForm(void)
{
    static const UCHAR* image;
    IMAGE_NT_HEADERS* nt;
    ULONG_PTR base = (ULONG_PTR)registers;
    unsigned i, at = 0, n;

    image = (const UCHAR*)GetModuleHandleA(NULL);
    nt = (IMAGE_NT_HEADERS*)(image + ((IMAGE_DOS_HEADER*)image)->e_lfanew);
    ForgetFiles(); recorded = &g_Access.Next;
    config[4] = 0xFE80000C;
    startBody = EveryFormAtDispatch; startAnswer = STATUS_SUCCESS;
    CHECK(Start() == STATUS_SUCCESS);
    recorded = NULL;
    CHECK(given != &interfaceOfWindows && given->Size == sizeof(DXGKRNL_INTERFACE) && given->Last == (void*)7);
    CHECK(fileCount == 1 && strcmp(files[0].Name, "start") == 0 && files[0].Head.MapsLost == 0);
    CHECK(files[0].Head.ImageStamp == nt->FileHeader.TimeDateStamp && nt->FileHeader.TimeDateStamp != 0);
    CHECK(files[0].Head.ImageBytes == nt->OptionalHeader.SizeOfImage);
    CHECK(IS(0, 0, BC250_ACCESS_RANGE, 0, 0x880000000ull, 0x10000000)); at++;
    CHECK(IS(0, 1, BC250_ACCESS_RANGE, 0, 0xFE600000, 0x200000)); at++;
    CHECK(IS(0, 2, BC250_ACCESS_RANGE, 0, BAR5, 0x80000)); at++;
    CHECK(IS(0, 3, BC250_ACCESS_CONFIG_READ, 4, 0x10, 0xFE80000C)); at++;
    CHECK(IS(0, 4, BC250_ACCESS_CONFIG_READ, 0, 0, 32)); at++;
    CHECK(IS(0, 5, BC250_ACCESS_CONFIG_WRITE, 4, 0x20, 0x12345678)); at++;
    CHECK(IS(0, 6, BC250_ACCESS_MAP, 0, base, BAR5)); at++;
    CHECK(IS(0, 7, BC250_ACCESS_MAP_BYTES, 0, base, 0x80000)); at++;
    CHECK(IS(0, 8, BC250_ACCESS_READ, 4, base + 8, 0xCAFE0002)); at++;
    CHECK(IS(0, 9, BC250_ACCESS_READ, 8, base + 16, 0xCAFE0005CAFE0004ull)); at++;
    CHECK(IS(0, 10, BC250_ACCESS_READ, 1, base + 8, 0x02)); at++;
    CHECK(IS(0, 11, BC250_ACCESS_WRITE, 4, base + 12, 0xBEEF0003)); at++;
    CHECK(IS(0, 12, BC250_ACCESS_WRITE, 8, base + 24, 0x1111222233334444ull)); at++;
    CHECK(IS(0, 13, BC250_ACCESS_WRITE, 1, base + 12, 0x77)); at++;
    CHECK(IS(0, 14, BC250_ACCESS_PORT_WRITE, 1, 0x2E, 0x87)); at++;
    CHECK(IS(0, 15, BC250_ACCESS_PORT_READ, 1, 0x2E, 0x87)); at++;
    CHECK(IS(0, 16, BC250_ACCESS_BUS_DATA, 1, 0x0D0000, 0x5D)); at++;
    CHECK(IS(0, 17, BC250_ACCESS_PHYSICAL_COPY, 0, 0x9FC00000, 16)); at++;     /* the copy from a CPU address is no access */
    CHECK(IS(0, 18, BC250_ACCESS_STALL, 0, 0, 50)); at++;
    CHECK(IS(0, 19, BC250_ACCESS_SLEEP, 0, 0, (ULONGLONG)-10000ll)); at++;
    CHECK(files[0].Head.Records == at);
    n = files[0].Head.Records;
    for (i = 0; i < n; i++) {
        const BC250_ACCESS_RECORD* r = Record(0, i);
        CHECK(r->Thread == GetCurrentThreadId() && r->Irql == DISPATCH_LEVEL);
        CHECK(r->Site != 0 && r->Site < nt->OptionalHeader.SizeOfImage);
        CHECK(i == 0 || r->Time >= Record(0, i - 1)->Time);
    }
    /* Two accesses of one function have two places. */
    CHECK(Record(0, 8)->Site != Record(0, 11)->Site);
    g_Access.Ranges = 0;                            /* RangesOfTheLastStart has the rest about them */
}

/* A stop asks Windows for nothing. Its file begins with the memory ranges of the last start, so that the reader can name
 * its places as in the file of the start. */
static void AskRanges(void)
{
    DXGK_DEVICE_INFO info;
    CHECK(given->DxgkCbGetDeviceInformation(given->DeviceHandle, &info) == informationAnswer);
}
/* Of one file: the records of the three ranges from `at` on, with the third one at `third`. */
static BOOL HasRanges(unsigned file, unsigned at, ULONGLONG third, BOOL older)
{
    unsigned i;
    for (i = at; i < at + 3; i++) if ((Record(file, i)->Site == 0) != older) return FALSE;
    return IS(file, at, BC250_ACCESS_RANGE, 0, 0x880000000ull, 0x10000000) &&
           IS(file, at + 1, BC250_ACCESS_RANGE, 0, 0xFE600000, 0x200000) && IS(file, at + 2, BC250_ACCESS_RANGE, 0, third, 0x80000);
}
static void StartAndStop(BODY body) { startBody = body; CHECK(Start() == STATUS_SUCCESS); startBody = NULL; AccessStopDevice(NULL); }
static void RangesOfTheLastStart(void)
{
    CM_RESOURCE_LIST before = resources;
    CM_PARTIAL_RESOURCE_DESCRIPTOR* d = resources.List[0].PartialResourceList.PartialDescriptors;
    unsigned i;

    ForgetFiles();
    StartAndStop(AskRanges);
    CHECK(files[0].Head.Records == 3 && HasRanges(0, 0, BAR5, FALSE));
    CHECK(files[1].Head.Records == 3 && HasRanges(1, 0, BAR5, TRUE));
    d[3].Start = BAR5 + 0x100000;                   /* Windows moved one of them. The file of the start has both */
    StartAndStop(AskRanges);
    CHECK(files[2].Head.Records == 6 && HasRanges(2, 0, BAR5, TRUE) && HasRanges(2, 3, BAR5 + 0x100000, FALSE));
    CHECK(files[3].Head.Records == 3 && HasRanges(3, 0, BAR5 + 0x100000, TRUE));
    informationAnswer = STATUS_UNSUCCESSFUL;        /* no answer of Windows: the ones from before stay */
    StartAndStop(AskRanges);
    informationAnswer = STATUS_SUCCESS;
    CHECK(files[4].Head.Records == 3 && files[5].Head.Records == 3 && HasRanges(5, 0, BAR5 + 0x100000, TRUE));
    for (i = 0; i < BC250_ACCESS_RANGES + 1; i++) { d[i].Type = CmResourceTypeMemory; d[i].Start = i << 20; d[i].Length = 16; }
    resources.List[0].PartialResourceList.Count = i;    /* one more than the table holds */
    StartAndStop(AskRanges);
    CHECK(files[6].Head.Records == 3 + i && files[7].Head.Records == BC250_ACCESS_RANGES);
    CHECK(IS(7, BC250_ACCESS_RANGES - 1, BC250_ACCESS_RANGE, 0, (BC250_ACCESS_RANGES - 1) << 20, 16));
    resources = before; g_Access.Ranges = 0;
}

/* The maps and unmaps of dxgkrnl are in the recording like the ones of the kernel. The unmap gives no length, and its
 * record has it. A call that failed has its status behind it. */
static void ThroughWindows(void)
{
    ULONG_PTR base = (ULONG_PTR)&registers[2];
    unsigned i;

    ForgetFiles();
    registers[3] = 0xCAFE0003;
    startBody = WindowsMapsAndUnmaps; startAnswer = STATUS_SUCCESS;
    CHECK(Start() == STATUS_SUCCESS && fileCount == 1 && files[0].Head.Records == 11 && files[0].Head.MapsLost == 0);
    CHECK(IS(0, 0, BC250_ACCESS_MAP, 0, base, BAR5 + 8) && IS(0, 1, BC250_ACCESS_MAP_BYTES, 0, base, 28));
    CHECK(IS(0, 2, BC250_ACCESS_READ, 4, base + 4, 0xCAFE0003) && IS(0, 3, BC250_ACCESS_UNMAP, 0, base, 28));
    CHECK(IS(0, 4, BC250_ACCESS_MAP, 0, 0, BAR5 + 8) && IS(0, 5, BC250_ACCESS_MAP_BYTES, 0, 0, 28));
    CHECK(IS(0, 6, BC250_ACCESS_FAILED, 0, 0, 0xC000009A));
    CHECK(IS(0, 7, BC250_ACCESS_MAP, 0, base, BAR5 + 8) && IS(0, 8, BC250_ACCESS_MAP_BYTES, 0, base, 28));
    CHECK(IS(0, 9, BC250_ACCESS_UNMAP, 0, base, 28) && IS(0, 10, BC250_ACCESS_FAILED, 0, 0, 0xC000000D));
    for (i = 0; i < 11; i++) CHECK(Record(0, i)->Site != 0 && Record(0, i)->Thread == GetCurrentThreadId());
    /* Nobody says if the mapping lives after the refused unmap. The next recording does not have it, and must say that one
     * can be missing. A refusal for an address that is not in the table is about no mapping that the recorder knew. */
    ForgetFiles(); startBody = NULL;
    CHECK(Start() == STATUS_SUCCESS && files[0].Head.Records == 0 && files[0].Head.MapsLost == 1);
    windowsAnswer = (NTSTATUS)0xC000000DL; WindowsUnmaps(); mapped = NULL; WindowsUnmaps(); windowsAnswer = STATUS_SUCCESS;
    CHECK(Start() == STATUS_SUCCESS && files[1].Head.Records == 0 && files[1].Head.MapsLost == 1);
    g_Access.MapsLost = 0;                          /* the next load of the driver */
    /* A mapping of one entry and its unmap in a later one. */
    startBody = WindowsMaps;
    CHECK(Start() == STATUS_SUCCESS);
    ForgetFiles();
    startBody = NULL; stopBody = WindowsUnmaps; AccessStopDevice(NULL); stopBody = NULL;
    CHECK(fileCount == 1 && files[0].Head.Records == 3);
    CHECK(IS(0, 0, BC250_ACCESS_MAP, 0, base, BAR5 + 8) && IS(0, 1, BC250_ACCESS_MAP_BYTES, 0, base, 28));
    CHECK(IS(0, 2, BC250_ACCESS_UNMAP, 0, base, 28) && Record(0, 0)->Site == 0 && Record(0, 2)->Site != 0);
}

/* A read that failed or came short keeps its extent, and never the old content of the buffer. */
static void ReadsThatFail(void)
{
    ForgetFiles();
    startBody = FailedReads;
    CHECK(Start() == STATUS_SUCCESS);
    CHECK(fileCount == 1 && files[0].Head.Records == 4);
    CHECK(IS(0, 0, BC250_ACCESS_CONFIG_READ, 4, 0x10, 0) && IS(0, 1, BC250_ACCESS_CONFIG_READ, 0, 0x20, 32));
    CHECK(IS(0, 2, BC250_ACCESS_CONFIG_READ, 4, 0x10, 0x000C) && IS(0, 3, BC250_ACCESS_PHYSICAL_COPY, 0, 0x9FC00000, 16));

    ForgetFiles();
    startBody = BusReads;
    CHECK(Start() == STATUS_SUCCESS);
    startBody = NULL;
    CHECK(fileCount == 1 && files[0].Head.Records == 6);
    /* The bus, the slot and the offset are apart: the first two reads are the two ways to the extended CMOS. */
    CHECK(IS(0, 0, BC250_ACCESS_BUS_DATA, 0, 0x100900000ull, 28) && IS(0, 1, BC250_ACCESS_BUS_DATA, 0, 0x100000090ull, 28));
    CHECK(IS(0, 2, BC250_ACCESS_BUS_DATA, 1, 0x0D0000, 0x5D) && IS(0, 3, BC250_ACCESS_BUS_DATA, 4, 0x0D0000, 0x5D5D));
    CHECK(IS(0, 4, BC250_ACCESS_BUS_DATA, 4, 0x0D0000, 0));
    CHECK(IS(0, 5, BC250_ACCESS_BUS_DATA, 4, 0x0004FFFF00020010ull, 0x52525252));   /* a bus number that does not fit */
}

/* A start for a device object that is not the adapter of this driver ends with a refusal in pnp.c. The interface of the
 * adapter that runs stays as it was. */
static void ForeignStart(void)
{
    PDXGKRNL_INTERFACE own;
    DXGKRNL_INTERFACE other = interfaceOfWindows;
    ULONG value = 0, count = 0;
    other.DxgkCbReadDeviceSpace = NULL; other.Last = NULL;
    startBody = NULL;
    CHECK(Start() == STATUS_SUCCESS); own = given;
    CHECK(AccessStartDevice(&foreign, NULL, &other, &sources, &children) == STATUS_SUCCESS && given == &other);
    CHECK(AccessStartDevice(NULL, NULL, &other, &sources, &children) == STATUS_SUCCESS && given == &other);
    CHECK(own != &interfaceOfWindows && own->Last == (void*)7 && g_Access.ReadSpace == RealRead);
    CHECK(own->DxgkCbReadDeviceSpace(own->DeviceHandle, 0, &value, 0x10, 4, &count) == STATUS_SUCCESS && value == config[4]);
}

/* An interrupt and a DPC run on the thread that they find. Its number is then not in the record, and the IRQL is. */
static void Borrowed(void)
{
    ReadOne();
    irqlNow = DISPATCH_LEVEL; ReadOne();                /* the thread itself, with a spin lock */
    dpcNow = TRUE; ReadOne(); dpcNow = FALSE;
    irqlNow = 11; ReadOne(); irqlNow = 0;
}
static void WithoutThread(void)
{
    static const UCHAR irql[4] = {0, DISPATCH_LEVEL, DISPATCH_LEVEL, 11};
    unsigned i;
    ForgetFiles();
    startBody = Borrowed;
    CHECK(Start() == STATUS_SUCCESS && fileCount == 1 && files[0].Head.Records == 6);
    startBody = NULL;
    for (i = 0; i < 4; i++) {
        CHECK(Record(0, 2 + i)->Kind == BC250_ACCESS_READ && Record(0, 2 + i)->Irql == irql[i]);
        CHECK(Record(0, 2 + i)->Thread == (i < 2 ? GetCurrentThreadId() : 0));
    }
}

/* The mapping of the start is in the recording of the stop, and gone after its unmap. */
static void LiveMappings(void)
{
    ULONG_PTR base = (ULONG_PTR)registers;
    ForgetFiles();
    stopBody = Unmap; AccessStopDevice(NULL); stopBody = NULL;
    AccessRemoveDevice(NULL);
    CHECK(fileCount == 2 && strcmp(files[0].Name, "stop") == 0 && strcmp(files[1].Name, "remove") == 0);
    CHECK(files[0].Head.Records == 4 && files[1].Head.Records == 0);
    CHECK(IS(0, 0, BC250_ACCESS_MAP, 0, base, BAR5) && IS(0, 1, BC250_ACCESS_MAP_BYTES, 0, base, 0x80000));
    CHECK(IS(0, 2, BC250_ACCESS_READ, 4, base + 8, 0xCAFE0002) && IS(0, 3, BC250_ACCESS_UNMAP, 0, base, 0x80000));
    CHECK(Record(0, 0)->Site == 0 && Record(0, 1)->Site == 0 && Record(0, 2)->Site != 0 && Record(0, 3)->Site != 0);
}

/* One file for an entry with another one inside. */
static void Nested(void)
{
    ForgetFiles();
    startBody = FailedStart; stopBody = Unmap; startAnswer = STATUS_UNSUCCESSFUL;
    CHECK(Start() == STATUS_UNSUCCESSFUL);
    CHECK(fileCount == 1 && strcmp(files[0].Name, "start") == 0 && files[0].Head.Status == (ULONG)STATUS_UNSUCCESSFUL);
    CHECK(files[0].Head.Records == 5);
    startAnswer = STATUS_SUCCESS; startBody = MapBar5;
    CHECK(Start() == STATUS_SUCCESS);
    ForgetFiles();
    removeBody = RemoveWithStop; AccessRemoveDevice(NULL); removeBody = NULL; stopBody = NULL;
    CHECK(fileCount == 1 && strcmp(files[0].Name, "remove") == 0 && files[0].Head.Records == 4);
    CHECK(AccessStopDeviceAndReleasePostDisplayOwnership(NULL, 0, NULL) == STATUS_SUCCESS);
    CHECK(fileCount == 2 && strcmp(files[1].Name, "release") == 0);
    /* An entry that comes while another one records: one file, with the accesses of both. */
    ForgetFiles();
    startBody = EntryInside; stopBody = Unmap;
    CHECK(Start() == STATUS_SUCCESS && fileCount == 1 && strcmp(files[0].Name, "start") == 0);
    CHECK(files[0].Head.Records == 5 && Record(0, 4)->Kind == BC250_ACCESS_READ);
    startBody = NULL; stopBody = NULL;
}

static void MapFailure(void) { mapFails = TRUE; MapBar5(); mapFails = FALSE; }
static void Failures(void)
{
    ForgetFiles();
    startBody = MapFailure; startAnswer = STATUS_SUCCESS;
    CHECK(Start() == STATUS_SUCCESS && fileCount == 1);
    CHECK(IS(0, 0, BC250_ACCESS_MAP, 0, 0, BAR5) && files[0].Head.Records == 2);
    /* No memory: the accesses go out, no file, and the next entry records again. */
    ForgetFiles();
    poolFails = TRUE; startBody = EveryForm; storesTotal = 0;
    CHECK(Start() == STATUS_SUCCESS && storesTotal == 5 && fileCount == 0);
    CHECK(strstr(lastLog, "access: no recording of start") != NULL);
    poolFails = FALSE; stopBody = Unmap; AccessStopDevice(NULL); stopBody = NULL;
    CHECK(fileCount == 1 && files[0].Head.Records == 7 && HasRanges(0, 0, BAR5, TRUE));     /* and it knows the ranges */
    g_Access.Ranges = 0;
}

/* The clock of Windows stands still between two of its interrupts, and it stands still here at all times. So the recordings
 * of one entry want the same name, and each of them gets a file of its own. */
static void SameTime(void)
{
    unsigned i;
    ForgetFiles(); startBody = NULL;
    for (i = 0; i < 3; i++) CHECK(Start() == STATUS_SUCCESS && strstr(lastLog, "file 0x00000000") != NULL);
    CHECK(fileCount == 3 && wcscmp(files[0].Path, L"access-20250728-204131-427-start.bin") == 0);
    CHECK(wcscmp(files[1].Path, L"access-20250728-204131-428-start.bin") == 0);
    CHECK(wcscmp(files[2].Path, L"access-20250728-204131-429-start.bin") == 0);
    CHECK(files[0].Head.Begin == files[2].Head.Begin);          /* the header has the time itself */
}

/* A file that is not complete is an error in the log, also when Windows calls the short write a success. It does
 * not change the result of an ordinary start. */
static void Unwritten(NTSTATUS result, unsigned written)
{
    char text[24];
    ForgetFiles();
    startBody = ReadOne;
    CHECK(Start() == STATUS_SUCCESS);
    sprintf_s(text, sizeof(text), "file 0x%08lX", result);
    CHECK(strstr(lastLog, text) != NULL && openHandles == 0);
    CHECK((fileCount == 0 ? 0 : files[0].Writes) == written && (fileCount == 0 || files[0].Flushed == NT_SUCCESS(result)));
    directoryAnswer = createAnswer = flushAnswer = writeAnswer = STATUS_SUCCESS; badWrite = 0; startBody = NULL;
}

/* Only an inventory-only start needs both files for its planned stop. The access header has the inner
 * result. The driver can know the result of the write only after it has sent that header. */
static void InventoryRead(void)
{
    ULONGLONG attempt = AccessAttempt();
    if (!attempt) {
        startAnswer = STATUS_CANNOT_MAKE;
        return;
    }
    ReadOne();
    systemTime += 10000;    /* The file time can differ from the recording number. */
    CHECK(AccessInventorySaved(attempt));
}

static NTSTATUS ObservedStart(NTSTATUS written, const char* order)
{
    NTSTATUS status;
    char expected[160];
    LARGE_INTEGER time;

    KeQuerySystemTime(&time);
    observed = 0;
    fileOrder[0] = startReturn[0] = 0;
    observeStart = TRUE;
    status = Start();
    observeStart = FALSE;
    CHECK(!strcmp(fileOrder, order) && openHandles == 0);
    if (*order) {
        if (fileCount) CHECK(files[0].Head.Begin == (ULONGLONG)time.QuadPart);
        sprintf_s(expected, sizeof(expected), "access: start return 0x%08X, attempt %llu, file 0x%08X",
                  (ULONG)status, (ULONGLONG)time.QuadPart, (ULONG)written);
        CHECK(!strcmp(startReturn, expected));
    } else {
        CHECK(!startReturn[0]);
    }
    return status;
}

static void InventoryFileResults(void)
{
    const NTSTATUS ioError = (NTSTATUS)0xC0000185L;
    mapped = registers;
    startBody = InventoryRead;
    startAnswer = STATUS_REQUEST_ABORTED;

    ForgetFiles();
    CHECK(ObservedStart(STATUS_SUCCESS, "FCBRK") == STATUS_REQUEST_ABORTED && fileCount == 1 && files[0].Flushed);
    CHECK(files[0].Head.Status == (ULONG)STATUS_REQUEST_ABORTED && files[0].Head.Records == 1);

    ForgetFiles(); badWrite = 1;
    CHECK(ObservedStart(STATUS_UNEXPECTED_IO_ERROR, "CBRK") == STATUS_CANNOT_MAKE &&
          fileCount == 1 && files[0].Writes == 1 && !files[0].Flushed);
    ForgetFiles(); badWrite = 2;
    CHECK(ObservedStart(STATUS_UNEXPECTED_IO_ERROR, "CBRK") == STATUS_CANNOT_MAKE &&
          fileCount == 1 && files[0].Writes == 2 && !files[0].Flushed);
    badWrite = 0;
    ForgetFiles(); createAnswer = ioError;
    CHECK(ObservedStart(ioError, "BRK") == STATUS_CANNOT_MAKE && fileCount == 0);
    createAnswer = STATUS_SUCCESS;

    ForgetFiles(); flushAnswer = ioError;
    CHECK(ObservedStart(ioError, "FCBRK") == STATUS_CANNOT_MAKE && fileCount == 1 && files[0].Writes == 2 && !files[0].Flushed);
    CHECK(files[0].Head.Status == (ULONG)STATUS_REQUEST_ABORTED && strstr(lastLog, "file 0xC0000185") != NULL);
    ForgetFiles(); startBody = ReadOne; startAnswer = STATUS_CANNOT_MAKE;
    CHECK(ObservedStart(ioError, "FCBRK") == STATUS_CANNOT_MAKE && fileCount == 1 && !files[0].Flushed);
    CHECK(files[0].Head.Status == (ULONG)STATUS_CANNOT_MAKE && strstr(lastLog, "file 0xC0000185") != NULL);
    ForgetFiles(); startAnswer = STATUS_UNSUCCESSFUL;
    CHECK(ObservedStart(ioError, "FCBRK") == STATUS_UNSUCCESSFUL && fileCount == 1 && !files[0].Flushed);
    ForgetFiles(); startAnswer = STATUS_REQUEST_ABORTED;
    CHECK(ObservedStart(ioError, "FCBRK") == STATUS_REQUEST_ABORTED && fileCount == 1 && !files[0].Flushed);
    ForgetFiles(); startAnswer = STATUS_SUCCESS;
    CHECK(ObservedStart(ioError, "FCBRK") == STATUS_SUCCESS && fileCount == 1 && !files[0].Flushed);
    flushAnswer = STATUS_SUCCESS;

    ForgetFiles(); startBody = InventoryRead; startAnswer = STATUS_REQUEST_ABORTED;
    poolFails = TRUE;
    CHECK(ObservedStart(STATUS_SUCCESS, "") == STATUS_CANNOT_MAKE && fileCount == 0);
    poolFails = FALSE;
    startAnswer = STATUS_REQUEST_ABORTED;
    AccessRecordEnable(0);
    CHECK(ObservedStart(STATUS_SUCCESS, "") == STATUS_CANNOT_MAKE && fileCount == 0);
    AccessRecordEnable(1);
    startAnswer = STATUS_REQUEST_ABORTED;
    CHECK(ObservedStart(STATUS_SUCCESS, "FCBRK") == STATUS_REQUEST_ABORTED && fileCount == 1 && files[0].Flushed);
    /* A state or PnP failure can give the same status before InventoryAdmit. */
    ForgetFiles(); startBody = NULL; flushAnswer = ioError;
    CHECK(ObservedStart(ioError, "FCBRK") == STATUS_REQUEST_ABORTED && fileCount == 1 && !files[0].Flushed);
    flushAnswer = STATUS_SUCCESS;
    ForgetFiles(); AccessRecordEnable(0);
    CHECK(ObservedStart(STATUS_SUCCESS, "") == STATUS_REQUEST_ABORTED && fileCount == 0);
    AccessRecordEnable(1);
    startAnswer = STATUS_SUCCESS; startBody = NULL;
    ForgetFiles();
    CHECK(ObservedStart(STATUS_SUCCESS, "FCBRK") == STATUS_SUCCESS && fileCount == 1 && files[0].Flushed);
    /* A recorded start keeps the result even on the first install, with KeepLog off. */
    ForgetFiles(); keepEnabled = FALSE;
    CHECK(ObservedStart(STATUS_SUCCESS, "FCBRK") == STATUS_SUCCESS && fileCount == 1 && files[0].Flushed);
    ForgetFiles(); startBody = InventoryRead; startAnswer = STATUS_REQUEST_ABORTED;
    CHECK(ObservedStart(STATUS_SUCCESS, "FCBRK") == STATUS_REQUEST_ABORTED && fileCount == 1 && files[0].Flushed);
    ForgetFiles(); flushAnswer = ioError;
    CHECK(ObservedStart(ioError, "FCBRK") == STATUS_CANNOT_MAKE && fileCount == 1 && !files[0].Flushed);
    ForgetFiles(); flushAnswer = STATUS_SUCCESS; createAnswer = ioError;
    CHECK(ObservedStart(ioError, "BRK") == STATUS_CANNOT_MAKE && fileCount == 0);
    createAnswer = STATUS_SUCCESS;
    startBody = NULL; startAnswer = STATUS_SUCCESS;
    AccessRecordEnable(0);
    CHECK(ObservedStart(STATUS_SUCCESS, "") == STATUS_SUCCESS && fileCount == 0);
    AccessRecordEnable(1);
    keepEnabled = TRUE;
    ForgetFiles(); apcsOff = TRUE;
    CHECK(ObservedStart(STATUS_INVALID_DEVICE_STATE, "BR") == STATUS_SUCCESS && fileCount == 0);
    apcsOff = FALSE;
    /* Other callers still use KeepLog. Neither entry may write above PASSIVE_LEVEL. */
    observed = 0;
    fileOrder[0] = 0;
    observeStart = TRUE;
    keepEnabled = FALSE;
    keepReads = 0;
    CHECK(!GuardKeepActive() && keepReads == 1);
    GuardLogKeep();
    CHECK(observed == 0);
    keepEnabled = TRUE;
    keepReads = 0;
    CHECK(GuardKeepActive() && keepReads == 1);
    apcsOff = TRUE;
    CHECK(!GuardKeepActive() && keepReads == 1);
    apcsOff = FALSE;
    irqlNow = DISPATCH_LEVEL;
    CHECK(!GuardKeepActive() && keepReads == 1);
    GuardLogKeep();
    GuardLogKeepRecording();
    CHECK(observed == 0);
    irqlNow = PASSIVE_LEVEL;
    GuardLogKeep();
    CHECK(!strcmp(fileOrder, "K"));
    observeStart = FALSE;
    CHECK(!AccessInventorySaved(0) && !AccessInventorySaved(1));
}

static void FilesThatFail(void)
{
    BC250_ACCESS_HEADER head = {0};
    badWrite = 1; Unwritten(STATUS_UNEXPECTED_IO_ERROR, 1);
    badWrite = 2; Unwritten(STATUS_UNEXPECTED_IO_ERROR, 2);
    badWrite = 1; writeAnswer = (NTSTATUS)0xC000007FL; Unwritten(writeAnswer, 1);       /* STATUS_DISK_FULL */
    badWrite = 2; writeAnswer = (NTSTATUS)0xC000007FL; Unwritten(writeAnswer, 2);
    flushAnswer = (NTSTATUS)0xC0000185L; Unwritten(flushAnswer, 2);                     /* STATUS_IO_DEVICE_ERROR */
    creates = 0; createAnswer = STATUS_OBJECT_NAME_COLLISION; Unwritten(createAnswer, 0);       /* each name is there */
    CHECK(creates > 1 && creates < 100);
    creates = 0; createAnswer = (NTSTATUS)0xC0000022L; Unwritten(createAnswer, 0); CHECK(creates == 1); /* STATUS_ACCESS_DENIED */
    directoryAnswer = STATUS_INVALID_DEVICE_STATE; Unwritten(directoryAnswer, 0);
    Unwritten(STATUS_SUCCESS, 2);
    ForgetFiles(); irqlNow = 1;
    CHECK(GuardKeepBinary("access", "start", &head, sizeof(head), NULL, 0) == STATUS_INVALID_DEVICE_STATE);
    irqlNow = PASSIVE_LEVEL; apcsOff = TRUE;    /* a guarded region: the end of the write would never come */
    CHECK(GuardKeepBinary("access", "start", &head, sizeof(head), NULL, 0) == STATUS_INVALID_DEVICE_STATE);
    apcsOff = FALSE;
    CHECK(fileCount == 0 && openHandles == 0);
}

/* More mappings than the table holds. The count in the header has the older ones that a recording cannot name, and only
 * these: a mapping that comes inside of it has its own records. The count stays until the driver is loaded again: an
 * unmap of an address without a place can be the second one of another mapping. */
enum { MANY = BC250_ACCESS_MAPS + 2 };
static void MapOne(unsigned i) { PHYSICAL_ADDRESS p; p.QuadPart = (LONGLONG)(BAR5 + i); CHECK(MmMapIoSpaceEx(p, 1, 0) != NULL); }
static void UnmapOne(unsigned i) { MmUnmapIoSpace((UCHAR*)registers + i, 1); }
static void MapMany(void) { unsigned i; for (i = 0; i < MANY; i++) MapOne(i); }
static void UnmapLast(void) { UnmapOne(MANY - 1); }
static void MappingsBeyondTheTable(void)
{
    unsigned i;
    ForgetFiles();
    startBody = NULL; CHECK(Start() == STATUS_SUCCESS && files[0].Head.Records == 0 && files[0].Head.MapsLost == 0);
    startBody = MapMany; CHECK(Start() == STATUS_SUCCESS);
    CHECK(files[1].Head.Records == 2 * MANY && files[1].Head.MapsLost == 0);
    startBody = UnmapLast; CHECK(Start() == STATUS_SUCCESS);
    CHECK(files[2].Head.Records == 2 * BC250_ACCESS_MAPS + 1 && files[2].Head.MapsLost == 2);
    startBody = NULL; CHECK(Start() == STATUS_SUCCESS && files[3].Head.MapsLost == 2);
    CHECK(strstr(lastLog, ", 2 mappings without a place, file 0x00000000") != NULL);    /* the log says it too */
    UnmapOne(0); UnmapOne(0); UnmapOne(0);          /* two unmaps too many, and one mapping without a place still lives */
    CHECK(Start() == STATUS_SUCCESS && files[4].Head.Records == 2 * (BC250_ACCESS_MAPS - 1) && files[4].Head.MapsLost == 2);
    for (i = 1; i < MANY - 1; i++) UnmapOne(i);
    CHECK(Start() == STATUS_SUCCESS && files[5].Head.Records == 0 && files[5].Head.MapsLost == 2);
    MapOne(3); CHECK(Start() == STATUS_SUCCESS && files[6].Head.Records == 2 && files[6].Head.MapsLost == 2);
    UnmapOne(3);
    g_Access.MapsLost = 0;                          /* the next load of the driver */
}

static void TooMany(void) { ULONG i; for (i = 0; i < BC250_ACCESS_CAPACITY + 1000; i++) (void)READ_REGISTER_ULONG(&mapped[i & 7]); }
static void Full(void)
{
    ForgetFiles();
    mapped = registers; startBody = TooMany; poolEndIntact = TRUE;
    CHECK(Start() == STATUS_SUCCESS && fileCount == 1);
    CHECK(files[0].Head.Records == BC250_ACCESS_CAPACITY && files[0].Head.Lost == 1000 && poolEndIntact);
    CHECK(strstr(lastLog, " 1000 lost, 0 mappings without a place,") != NULL);
    startBody = NULL;
}

/* Many threads, and the end of the recording while they run. */
static volatile LONG threadsRun, threadsDone;
static DWORD WINAPI Reader(void* p)
{
    ULONG i = 0;
    (void)p;
    while (threadsRun) { (void)READ_REGISTER_ULONG(&mapped[i++ & 7]); WRITE_REGISTER_ULONG(&mapped[9], i); }
    InterlockedIncrement(&threadsDone);
    return 0;
}
static void WaitForSome(void) { while (g_Access.Next < 20000) Sleep(1); }
static void Threads(void)
{
    HANDLE h[8];
    unsigned i, bad = 0, round;
    mapped = registers; threadsRun = 1; threadsDone = 0;
    for (i = 0; i < 8; i++) h[i] = CreateThread(NULL, 0, Reader, NULL, 0, NULL);
    for (round = 0; round < 5; round++) {
        ForgetFiles(); freedUnderWriter = FALSE; writersInside = NULL; startBody = WaitForSome;
        CHECK(Start() == STATUS_SUCCESS && fileCount == 1 && files[0].Head.Records >= 20000);
        for (i = 0; i < files[0].Head.Records; i++) {
            const BC250_ACCESS_RECORD* r = &files[0].Records[i];
            if ((r->Kind != BC250_ACCESS_READ && r->Kind != BC250_ACCESS_WRITE) || r->Width != 4 || r->Thread == 0 ||
                r->Address < (ULONG_PTR)registers || r->Address >= (ULONG_PTR)(registers + 64)) bad++;
        }
    }
    CHECK(bad == 0);
    threadsRun = 0;
    WaitForMultipleObjects(8, h, TRUE, INFINITE);
    for (i = 0; i < 8; i++) CloseHandle(h[i]);
    startBody = NULL;
}

/* Threads that map, read and unmap while recordings begin. Each address of a recording must be known in it: a mapping
 * is there one time, as an older one or as a call of its own, and it is gone when its unmap was before the begin. */
enum { MAPPERS = 8 };
static DWORD WINAPI Mapper(void* p)
{
    PHYSICAL_ADDRESS physical;
    physical.QuadPart = (LONGLONG)(BAR5 + 8 * (ULONG_PTR)p);
    while (threadsRun) {
        volatile ULONG* own = (volatile ULONG*)MmMapIoSpaceEx(physical, 8, 0);
        (void)READ_REGISTER_ULONG(own);
        MmUnmapIoSpace((PVOID)own, 8);
    }
    return 0;
}
static void MappingsAtTheBegin(void)
{
    HANDLE h[MAPPERS];
    unsigned i, round, twice = 0, unknown = 0, older = 0;
    threadsRun = 1; startBody = WaitForSome;
    for (i = 0; i < MAPPERS; i++) h[i] = CreateThread(NULL, 0, Mapper, (void*)(ULONG_PTR)i, 0, NULL);
    for (round = 0; round < 40; round++) {
        BOOL live[MAPPERS] = {0};
        ForgetFiles();
        CHECK(Start() == STATUS_SUCCESS && fileCount == 1);
        for (i = 0; i < files[0].Head.Records; i++) {
            const BC250_ACCESS_RECORD* r = &files[0].Records[i];
            BOOL* state = &live[(r->Address - (ULONG_PTR)registers) / 8 % MAPPERS];
            if (r->Kind == BC250_ACCESS_MAP) { twice += *state; older += r->Site == 0; *state = TRUE; }
            if (r->Kind == BC250_ACCESS_READ || r->Kind == BC250_ACCESS_UNMAP) unknown += !*state;
            if (r->Kind == BC250_ACCESS_UNMAP) *state = FALSE;
        }
    }
    CHECK(twice == 0 && unknown == 0);
    CHECK(older != 0);                          /* the case was there */
    threadsRun = 0; startBody = NULL;
    WaitForMultipleObjects(MAPPERS, h, TRUE, INFINITE);
    for (i = 0; i < MAPPERS; i++) CloseHandle(h[i]);
}

/* Until a thread comes to its gate. When a check above failed, there can be no recording, and it does not come there. */
static void WaitForOne(volatile LONG* waits)
{
    ULONGLONG begin = GetTickCount64();
    while (*waits == 0 && GetTickCount64() - begin < 5000) Sleep(0);
    CHECK(*waits != 0);
}

/* A recording begins with a record of each older mapping, under the lock. A thread that comes with a new mapping or with
 * an unmap waits for this lock then. It was in the recorder before the recording, and its call is in it. */
static HANDLE other;
static DWORD WINAPI Late(void* unmap) { if (unmap) UnmapOne(1); else MapOne(2); return 0; }
static void ComeToTheLock(BOOL unmap)
{
    lockWaits = 0;
    other = CreateThread(NULL, 0, Late, (void*)(ULONG_PTR)unmap, 0, NULL);
    WaitForOne(&lockWaits);
}
static void LateMap(void) { ComeToTheLock(FALSE); }
static void LateUnmap(void) { ComeToTheLock(TRUE); }
static void LetItEnd(void) { WaitForSingleObject(other, INFINITE); CloseHandle(other); }
static void FreeIt(void) { openWhenWaited = FALSE; deviceGate = 0; LetItEnd(); }
static void OpenAtTheEnd(void) { openWhenWaited = TRUE; }
static void MappingOvertaken(void)
{
    MapOne(1);
    ForgetFiles(); atClock = LateMap; startBody = LetItEnd;
    CHECK(Start() == STATUS_SUCCESS && fileCount == 1 && files[0].Head.Records == 4 && files[0].Head.Lost == 0);
    CHECK(IS(0, 0, BC250_ACCESS_MAP, 0, (UCHAR*)registers + 1, BAR5 + 1) && Record(0, 0)->Site == 0);
    CHECK(IS(0, 2, BC250_ACCESS_MAP, 0, (UCHAR*)registers + 2, BAR5 + 2) && Record(0, 2)->Site != 0);
    ForgetFiles(); atClock = LateUnmap;
    CHECK(Start() == STATUS_SUCCESS && fileCount == 1 && files[0].Head.Records == 5 && files[0].Head.Lost == 0);
    CHECK(IS(0, 4, BC250_ACCESS_UNMAP, 0, (UCHAR*)registers + 1, 1) && Record(0, 4)->Site != 0);
    ForgetFiles(); startBody = NULL;
    CHECK(Start() == STATUS_SUCCESS && files[0].Head.Records == 2 && Record(0, 0)->Value == BAR5 + 2);
    /* The thread stands still when it is no longer one from before the recording. The recording is not over without it. */
    ForgetFiles(); atClock = LateMap; atLeave = AtTheDevice; deviceGate = 1; startBody = OpenAtTheEnd;
    CHECK(Start() == STATUS_SUCCESS && !openWhenWaited);
    FreeIt(); startBody = NULL;
    CHECK(fileCount == 1 && files[0].Head.Records == 4 && files[0].Head.Lost == 0 && Record(0, 2)->Site != 0);
    UnmapOne(2); UnmapOne(2);
}

/* A recording that ends while a mapping is between its two records has both of them. The clock holds the mapping in the
 * first one, and the wait at the end of the recording lets it go. */
static HANDLE mapper;
static DWORD WINAPI MapOnce(void* p) { (void)p; MapBar5(); return 0; }
static void LeaveMapper(void)
{
    clockGate = 1; clockWaits = 0;
    mapper = CreateThread(NULL, 0, MapOnce, NULL, 0, NULL);
    WaitForOne(&clockWaits);
    openWhenWaited = TRUE;
}
static void MappingAtTheEnd(void)
{
    ForgetFiles(); startBody = LeaveMapper;
    CHECK(Start() == STATUS_SUCCESS && fileCount == 1);
    startBody = NULL;
    WaitForSingleObject(mapper, INFINITE); CloseHandle(mapper);
    CHECK(!openWhenWaited);                     /* the end did wait */
    CHECK(files[0].Head.Records == 2 && files[0].Head.Lost == 0);
    CHECK(Record(0, 0)->Kind == BC250_ACCESS_MAP && Record(0, 1)->Kind == BC250_ACCESS_MAP_BYTES);
    MmUnmapIoSpace((PVOID)mapped, 0x80000);
}

/* One access in a thread of its own. It stands still at the device until a wait of the recorder lets it go on. */
static DWORD WINAPI Touch(void* write)
{
    if (write) WRITE_REGISTER_ULONG(&mapped[1], 1);
    else (void)READ_REGISTER_ULONG(&mapped[1]);
    return 0;
}
static void HoldAtTheDevice(BOOL write)
{
    deviceGate = 1; deviceWaits = 0; mapped = registers;
    other = CreateThread(NULL, 0, Touch, (void*)(ULONG_PTR)write, 0, NULL);
    WaitForOne(&deviceWaits);
    openWhenWaited = TRUE;
}
static void HoldRead(void) { HoldAtTheDevice(FALSE); }
static void HoldWrite(void) { HoldAtTheDevice(TRUE); }

/* The recording ends while an access is at the device. It began in the recording, so the recording waits for it and has
 * its record, and no access of one recording reaches the device in the next one. */
static void AccessesAtTheEnd(void)
{
    unsigned write;
    for (write = 0; write < 2; write++) {
        ForgetFiles(); startBody = write ? HoldWrite : HoldRead;
        CHECK(Start() == STATUS_SUCCESS && fileCount == 1);
        startBody = NULL;
        CHECK(!openWhenWaited);                     /* the end did wait */
        FreeIt();
        CHECK(files[0].Head.Records == 1 && files[0].Head.Lost == 0);
        CHECK(Record(0, 0)->Kind == (write ? BC250_ACCESS_WRITE : BC250_ACCESS_READ));
    }
}

/* An access that begins after the end of a recording has no record, and the recording gives its buffer back. */
static void AccessAfterTheEnd(void)
{
    ForgetFiles(); frees = 0; atLog = TRUE;
    CHECK(Start() == STATUS_SUCCESS && fileCount == 1 && files[0].Head.Records == 0 && files[0].Head.Lost == 0);
    CHECK(!atLog && frees == 1 && g_Access.Busy == 0 && strstr(lastLog, "no more recordings") == NULL);
    FreeIt();
}

/* An access is at the device when a recording begins. The entry runs when it is done, and the recording does not have it.
 * One that takes longer than this wait can reach the device while the entry runs, so the recording is not complete. */
static BOOL waitedBefore;
static void DidItWait(void) { waitedBefore = !openWhenWaited; }
static void AccessesAtTheBegin(void)
{
    ForgetFiles(); startBody = DidItWait; waitedBefore = FALSE;
    HoldRead();
    CHECK(Start() == STATUS_SUCCESS && fileCount == 1 && waitedBefore);
    FreeIt();
    CHECK(files[0].Head.Records == 0 && files[0].Head.Lost == 0);
    ForgetFiles(); startBody = NULL;
    HoldRead(); openWhenWaited = FALSE;
    CHECK(Start() == STATUS_SUCCESS && fileCount == 1 && files[0].Head.Records == 0 && files[0].Head.Lost == 1);
    CHECK(strstr(lastLog, " 1 lost, ") != NULL);
    FreeIt();
    CHECK(Start() == STATUS_SUCCESS && fileCount == 2 && files[1].Head.Lost == 0);
}

/* An unmap is at Windows when a recording begins, and Windows refuses it. The mapping is not among the older ones of the
 * recording, so the recording must say that one can be missing. */
static DWORD WINAPI UnmapNow(void* p) { (void)p; (void)given->DxgkCbUnmapMemory((HANDLE)4, (PVOID)mapped); return 0; }
static void UnmapRefusedAtTheBegin(void)
{
    startBody = WindowsMaps; CHECK(Start() == STATUS_SUCCESS); startBody = NULL;
    ForgetFiles(); windowsAnswer = (NTSTATUS)0xC000000DL; deviceGate = 1; deviceWaits = 0;
    other = CreateThread(NULL, 0, UnmapNow, NULL, 0, NULL);
    WaitForOne(&deviceWaits);
    openWhenWaited = TRUE;
    CHECK(Start() == STATUS_SUCCESS && fileCount == 1 && !openWhenWaited);
    FreeIt(); windowsAnswer = STATUS_SUCCESS;
    CHECK(files[0].Head.Records == 0 && files[0].Head.Lost == 0 && files[0].Head.MapsLost == 1);
    g_Access.MapsLost = 0;
}

/* A writer that stands still inside the recorder: the recording says that it is not complete, and the buffer stays until
 * the driver is unloaded. */
static DWORD WINAPI Stuck(void* p) { (void)p; (void)READ_REGISTER_ULONG(&mapped[1]); return 0; }
static HANDLE stuck;
static void LeaveStuck(void)
{
    clockGate = 1; clockWaits = 0;
    stuck = CreateThread(NULL, 0, Stuck, NULL, 0, NULL);
    WaitForOne(&clockWaits);
}
static void LetGo(void) { clockGate = 0; WaitForSingleObject(stuck, INFINITE); CloseHandle(stuck); }
static void StuckWriter(void)
{
    ForgetFiles(); frees = 0; freedUnderWriter = FALSE; writersInside = &g_Access.Gate;
    startBody = LeaveStuck;
    CHECK(Start() == STATUS_SUCCESS && fileCount == 1);
    CHECK(files[0].Head.Records == 1 && files[0].Head.Lost == 1 && Record(0, 0)->Kind == 0);
    CHECK(!freedUnderWriter && frees == 0 && strstr(lastLog, "no more recordings") != NULL);
    /* The buffer is still in use, so the next entry must not take it, and an unload must not free it. */
    startBody = NULL;
    CHECK(Start() == STATUS_SUCCESS && fileCount == 1 && strstr(lastLog, "access: no recording of start") != NULL);
    unloadBody = LetGo; AccessUnload(); unloadBody = NULL;      /* pnp.c joins the threads of the driver there */
    CHECK(!freedUnderWriter && frees == 1 && unloads == 1);
    AccessUnload();
    CHECK(frees == 1 && unloads == 2);
}
/* The same writer in a thread that pnp.c does not join, because Windows made it. The unload waits until it left. */
static void StuckInAThreadOfWindows(void)
{
    ForgetFiles(); frees = 0; freedUnderWriter = FALSE;
    AccessRecordEnable(1); g_Access.Busy = 0;
    startBody = LeaveStuck; CHECK(Start() == STATUS_SUCCESS && fileCount == 1 && frees == 0); startBody = NULL;
    openWhenWaited = TRUE; AccessUnload();
    CHECK(!openWhenWaited && g_Access.Gate == 0);               /* it did wait, and no thread is inside the image */
    CHECK(!freedUnderWriter && frees == 1 && unloads == 3);
    LetGo();
    writersInside = NULL;
    AccessUnload();
    CHECK(frees == 1 && unloads == 4);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);           /* a mutation can end in a crash: the failed check is then on the screen */
    interfaceOfWindows.Size = sizeof(interfaceOfWindows);
    interfaceOfWindows.DxgkCbGetDeviceInformation = RealInformation;
    interfaceOfWindows.DxgkCbReadDeviceSpace = RealRead;
    interfaceOfWindows.DxgkCbWriteDeviceSpace = RealWrite;
    interfaceOfWindows.DxgkCbMapMemory = RealMap;
    interfaceOfWindows.DxgkCbUnmapMemory = RealUnmap;
    interfaceOfWindows.Last = (void*)7;
    resources.Count = 1;
    resources.List[0].PartialResourceList.Count = 4;
    resources.List[0].PartialResourceList.PartialDescriptors[0].Type = CmResourceTypeMemoryLarge;
    resources.List[0].PartialResourceList.PartialDescriptors[0].Start = 0x880000000ull;
    resources.List[0].PartialResourceList.PartialDescriptors[0].Length = 0x10000000;
    resources.List[0].PartialResourceList.PartialDescriptors[1].Type = CmResourceTypeMemory;
    resources.List[0].PartialResourceList.PartialDescriptors[1].Start = 0xFE600000;
    resources.List[0].PartialResourceList.PartialDescriptors[1].Length = 0x200000;
    resources.List[0].PartialResourceList.PartialDescriptors[2].Type = CmResourceTypeInterrupt;
    resources.List[0].PartialResourceList.PartialDescriptors[3].Type = CmResourceTypeMemory;
    resources.List[0].PartialResourceList.PartialDescriptors[3].Start = BAR5;
    resources.List[0].PartialResourceList.PartialDescriptors[3].Length = 0x80000;

    AccessRecordInit();
    MapBar5(); MmUnmapIoSpace((PVOID)mapped, 0x80000);      /* before DriverEntry reads the switch */
    RecorderSettings();
    SwitchOff(0);
    SwitchOff(2);
    AccessRecordEnable(1);
    RefusedAdd();
    AttemptNumber();
    OtherEntry();
    EachForm();
    WithoutThread();
    LiveMappings();
    RangesOfTheLastStart();
    ThroughWindows();
    ReadsThatFail();
    ForeignStart();
    Nested();
    Failures();
    SameTime();
    FilesThatFail();
    InventoryFileResults();
    MappingsBeyondTheTable();
    Full();
    Threads();
    MappingsAtTheBegin();
    MappingOvertaken();
    MappingAtTheEnd();
    AccessesAtTheEnd();
    AccessAfterTheEnd();
    AccessesAtTheBegin();
    UnmapRefusedAtTheBegin();
    StuckWriter();
    StuckInAThreadOfWindows();
    CHECK(dpcAskedBelow == 0 && openHandles == 0 && keepLogStatuses == 0 && lockTooEarly == 0);
    printf("%s access_record: %u checks, %u failures\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
