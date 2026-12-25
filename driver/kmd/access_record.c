/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The recorder of hardware accesses (access_record.h). Lab flavour only: in the release flavour this file is empty.
//
// access_hook.h sends each access of the driver through a function here. The table of a lab image names the Access*
// entries at the end of this file in place of the ones of pnp.c. Each PnP entry opens a recording, calls the entry of
// pnp.c, and writes what it did to a file in the Logs folder of the driver (guard.c GuardKeepBinary).
// One device life leaves the files add, start, stop and remove. A failed start that stops the device, and a remove
// that does so, have the stop in their own file. While one recording is open, another entry gets no file, and its
// accesses are in the open one. The log then has a line about it.
//
// LabAccessRecord (REG_DWORD, Parameters, read at DriverEntry): 1 records. Any other value: no file is written, and an
// access only passes through. A mapping does more: it takes the lock and its place in the table in both cases. It is a
// switch for one trial, and the trial takes the files away.
//
// What it cannot see: a plain store through a mapped pointer, so no ring packet, no queue descriptor and no page
// table. The mapping itself is in the recording, so a reader knows which device memory the entry could reach.
#include "bc250kmd.h"

#ifdef AMDGPU_WDDM_LAB_FLAVOUR
#include <intrin.h>
#include <ntimage.h>
#include <ntstrsafe.h>
#include "access_record.h"
#include "adapter_owner.h"

#pragma intrinsic(_ReturnAddress)
extern const UCHAR __ImageBase[];

typedef struct { ULONG_PTR Base; ULONGLONG Physical; ULONGLONG Bytes; } ACCESS_MAP;
typedef struct { ULONGLONG Physical; ULONGLONG Bytes; } ACCESS_RANGE;

static struct {
    BC250_ACCESS_RECORD* Records;       // of the open recording
    PVOID volatile StartThread;         // only while this start owns a recording
    BOOLEAN InventorySaved;             // only the owning start reads and writes this flag
    volatile LONG Busy;                 // an entry owns the buffer
    volatile LONG Gate;                 // is a recording open, and how many accesses go on now (AccessEnter)
    volatile LONG Next;                 // the next free record
    volatile LONG Lost;
    LONGLONG Begin, Counter, Frequency; // system time and performance counter at the begin
    ACCESS_MAP Map[BC250_ACCESS_MAPS];  // the mappings that live now, also while no recording is open
    volatile LONG MapsLost;             // since the load of the driver: the ones that found no place in Map, and the
                                        // ones that dxgkrnl did not unmap
    ULONG MapsMissing;                  // MapsLost when the entry of the recording begins
    ACCESS_RANGE Range[BC250_ACCESS_RANGES];    // the memory ranges of the device, from its last start
    ULONG Ranges;
    KSPIN_LOCK MapLock;                 // Map, Range, and the moment in which a recording takes them over
    DXGKRNL_INTERFACE Given;            // the copy of the interface that the driver gets, with five calls of ours.
                                        // One copy: the driver has one adapter at a time (adapter_owner.h)
    DXGKCB_GET_DEVICE_INFORMATION GetInformation;
    DXGKCB_READ_DEVICE_SPACE ReadSpace;
    DXGKCB_WRITE_DEVICE_SPACE WriteSpace;
    DXGKCB_MAP_MEMORY MapMemory;
    DXGKCB_UNMAP_MEMORY UnmapMemory;
} g_Access;
static ULONG g_LabAccessRecord;         // the switch, set once in DriverEntry

// Any IRQL: no lock, no wait. An interrupt calls neither PsGetCurrentThreadId, whose limit in ntddk.h is DISPATCH_LEVEL,
// nor KeIsExecutingDpc, which has this level in its reference page. KeQueryPerformanceCounter and
// KeGetCurrentProcessorNumberEx have no limit in the headers. Only while the buffer lives: for an access that is
// GATE_IN, and in RecordingBegin.
static void Put(UCHAR Kind, ULONG Width, ULONGLONG Address, ULONGLONG Value, const void* Caller, KIRQL Irql)
{
    LARGE_INTEGER now;
    BC250_ACCESS_RECORD* record;
    LONG at = ReadNoFence(&g_Access.Next);

    if (at < (LONG)BC250_ACCESS_CAPACITY) at = InterlockedIncrement(&g_Access.Next) - 1;
    if (at >= (LONG)BC250_ACCESS_CAPACITY) { InterlockedIncrement(&g_Access.Lost); return; }
    now = KeQueryPerformanceCounter(NULL);
    record = &g_Access.Records[at];
    // An interrupt and a DPC borrow the thread that they find on their processor: its number would say nothing.
    record->Thread = Irql > DISPATCH_LEVEL || (Irql == DISPATCH_LEVEL && KeIsExecutingDpc())
                         ? 0 : HandleToULong(PsGetCurrentThreadId());
    record->Width = Width <= 8 ? (UCHAR)Width : 0;
    record->Irql = Irql;
    record->Processor = (UCHAR)KeGetCurrentProcessorNumberEx(NULL);
    record->Time = (ULONG)((now.QuadPart - g_Access.Counter) * 1000000 / g_Access.Frequency);
    record->Site = (ULONG)((const UCHAR*)Caller - __ImageBase);
    record->Address = Address;
    record->Value = Value;
    WriteUCharRelease(&record->Kind, Kind);     // last: the buffer begins as zeros, so Kind 0 is a record without its values
}

// The gate is one word, so an access finds out in one step if a recording is open, and counts itself. GATE_IN: one was
// open at its begin. The access has a record there, and the end of the recording waits for it. GATE_OUT: none was open.
// The access has no record, and the next recording waits for it before its entry runs. So each access that the driver
// makes while the entry runs has a record, or Lost says that one can be missing.
// EX_RUNDOWN_REF does only the half of this, and its wait has no limit: a PnP call could hang here. The two counts have
// 15 bits each, and only the threads and the processors that are in an access at the same time count.
#define GATE_OPEN 0x40000000l
#define GATE_IN 0x8000l                 // one access. All of them: GATE_ALL_IN
#define GATE_OUT 1l
#define GATE_ALL_IN 0x3FFF8000l
#define GATE_ALL_OUT 0x7FFFl

// Before the access touches the device. Any IRQL: no lock and no wait. The loop repeats only when another access changed
// the word in this moment. 0 with the switch off.
static LONG AccessEnter(void)
{
    LONG seen, before, one;

    if (!g_LabAccessRecord) return 0;
    for (seen = ReadNoFence(&g_Access.Gate);; seen = before) {
        one = (seen & GATE_OPEN) != 0 ? GATE_IN : GATE_OUT;
        before = InterlockedCompareExchange(&g_Access.Gate, seen + one, seen);
        if (before == seen) return one;
    }
}
// After the access is done and has its record.
static void AccessLeave(LONG One)
{
    if (One != 0) InterlockedExchangeAdd(&g_Access.Gate, -One);
}
static void AccessAdd(LONG One, UCHAR Kind, ULONG Width, ULONGLONG Address, ULONGLONG Value, const void* Caller)
{
    if (One == GATE_IN) Put(Kind, Width, Address, Value, Caller, KeGetCurrentIrql());
}

// The value of an access to a space: of its Bytes, the ones that Came, as a number. An access of more than eight bytes
// has its byte count here, also when it failed: the reader needs the extent of each one.
static ULONGLONG ValueOf(_In_reads_bytes_(Bytes) const void* Data, ULONG Bytes, ULONG Came)
{
    ULONGLONG value = 0;
    if (Bytes > sizeof(value)) return Bytes;
    RtlCopyMemory(&value, Data, min(Came, Bytes));
    return value;
}

// ---- the functions that access_hook.h names ------------------------------------------------------------------------
// DECLSPEC_NOINLINE: the return address is the place in the driver that made the access.

DECLSPEC_NOINLINE UCHAR AccessReadUchar(volatile UCHAR* Register)
{
    LONG one = AccessEnter();
    UCHAR value = (READ_REGISTER_UCHAR)(Register);
    AccessAdd(one, BC250_ACCESS_READ, 1, (ULONG_PTR)Register, value, _ReturnAddress());
    AccessLeave(one);
    return value;
}
DECLSPEC_NOINLINE ULONG AccessReadUlong(volatile ULONG* Register)
{
    LONG one = AccessEnter();
    ULONG value = (READ_REGISTER_ULONG)(Register);
    AccessAdd(one, BC250_ACCESS_READ, 4, (ULONG_PTR)Register, value, _ReturnAddress());
    AccessLeave(one);
    return value;
}
DECLSPEC_NOINLINE ULONG64 AccessReadUlong64(volatile ULONG64* Register)
{
    LONG one = AccessEnter();
    ULONG64 value = (READ_REGISTER_ULONG64)(Register);
    AccessAdd(one, BC250_ACCESS_READ, 8, (ULONG_PTR)Register, value, _ReturnAddress());
    AccessLeave(one);
    return value;
}
DECLSPEC_NOINLINE void AccessWriteUchar(volatile UCHAR* Register, UCHAR Value)
{
    LONG one = AccessEnter();
    AccessAdd(one, BC250_ACCESS_WRITE, 1, (ULONG_PTR)Register, Value, _ReturnAddress());
    (WRITE_REGISTER_UCHAR)(Register, Value);
    AccessLeave(one);
}
DECLSPEC_NOINLINE void AccessWriteUlong(volatile ULONG* Register, ULONG Value)
{
    LONG one = AccessEnter();
    AccessAdd(one, BC250_ACCESS_WRITE, 4, (ULONG_PTR)Register, Value, _ReturnAddress());
    (WRITE_REGISTER_ULONG)(Register, Value);
    AccessLeave(one);
}
DECLSPEC_NOINLINE void AccessWriteUlong64(volatile ULONG64* Register, ULONG64 Value)
{
    LONG one = AccessEnter();
    AccessAdd(one, BC250_ACCESS_WRITE, 8, (ULONG_PTR)Register, Value, _ReturnAddress());
    (WRITE_REGISTER_ULONG64)(Register, Value);
    AccessLeave(one);
}
DECLSPEC_NOINLINE UCHAR AccessReadPort(PUCHAR Port)
{
    LONG one = AccessEnter();
    UCHAR value = (READ_PORT_UCHAR)(Port);
    AccessAdd(one, BC250_ACCESS_PORT_READ, 1, (ULONG_PTR)Port, value, _ReturnAddress());
    AccessLeave(one);
    return value;
}
DECLSPEC_NOINLINE void AccessWritePort(PUCHAR Port, UCHAR Value)
{
    LONG one = AccessEnter();
    AccessAdd(one, BC250_ACCESS_PORT_WRITE, 1, (ULONG_PTR)Port, Value, _ReturnAddress());
    (WRITE_PORT_UCHAR)(Port, Value);
    AccessLeave(one);
}

// Under the lock of the mappings, which a recording takes to begin. When it began after AccessEnter, a new mapping is not
// among its older ones, and a mapping that goes away now is. So it has to have both calls. The access counts all the
// time: the recording waits for it, and cannot be over before it is in.
static LONG AccessEnterAgain(LONG One)
{
    LONG again;

    if (One != GATE_OUT) return One;
    again = AccessEnter();
    AccessLeave(One);
    return again;
}

// A mapping begins and ends, <= DISPATCH_LEVEL. A recording has each mapping one time: as an older one, or as a call of
// its own with both of its records. One changes when the recording began after AccessEnter. Base NULL: no mapping came.
static void MapBegins(_Inout_ LONG* One, PVOID Base, ULONGLONG Physical, ULONGLONG Bytes, const void* Caller)
{
    KIRQL irql;
    ULONG i;

    KeAcquireSpinLock(&g_Access.MapLock, &irql);
    *One = AccessEnterAgain(*One);
    if (Base != NULL) {
        for (i = 0; i < BC250_ACCESS_MAPS && g_Access.Map[i].Base != 0; i++) { }
        if (i < BC250_ACCESS_MAPS) {
            g_Access.Map[i].Base = (ULONG_PTR)Base;
            g_Access.Map[i].Physical = Physical;
            g_Access.Map[i].Bytes = Bytes;
        } else InterlockedIncrement(&g_Access.MapsLost);
    }
    if (*One == GATE_IN) {
        Put(BC250_ACCESS_MAP, 0, (ULONG_PTR)Base, Physical, Caller, irql);
        Put(BC250_ACCESS_MAP_BYTES, 0, (ULONG_PTR)Base, Bytes, Caller, irql);
    }
    KeReleaseSpinLock(&g_Access.MapLock, irql);
}
// Before the mapping goes: a moment after it, the address can belong to another one. Bytes 0: the call gives no length,
// and the table has it. FALSE: the address is not in the table.
static BOOLEAN MapEnds(_Inout_ LONG* One, PVOID Base, ULONGLONG Bytes, const void* Caller)
{
    BOOLEAN known;
    KIRQL irql;
    ULONG i;

    KeAcquireSpinLock(&g_Access.MapLock, &irql);
    *One = AccessEnterAgain(*One);
    for (i = 0; i < BC250_ACCESS_MAPS && g_Access.Map[i].Base != (ULONG_PTR)Base; i++) { }
    known = (BOOLEAN)(Base != NULL && i < BC250_ACCESS_MAPS);
    // An address that is not in the table takes nothing off MapsLost. It can be one of the mappings without a place, and
    // it can be a second unmap, and a recording must not say that it is complete when a mapping can be missing.
    if (known) {
        if (Bytes == 0) Bytes = g_Access.Map[i].Bytes;
        g_Access.Map[i].Base = 0;
    }
    if (*One == GATE_IN) Put(BC250_ACCESS_UNMAP, 0, (ULONG_PTR)Base, Bytes, Caller, irql);
    KeReleaseSpinLock(&g_Access.MapLock, irql);
    return known;
}

DECLSPEC_NOINLINE PVOID AccessMap(PHYSICAL_ADDRESS Physical, SIZE_T Bytes, ULONG Protect)
{
    LONG one = AccessEnter();
    PVOID base = (MmMapIoSpaceEx)(Physical, Bytes, Protect);

    MapBegins(&one, base, (ULONGLONG)Physical.QuadPart, Bytes, _ReturnAddress());
    AccessLeave(one);
    return base;
}
DECLSPEC_NOINLINE void AccessUnmap(PVOID Base, SIZE_T Bytes)
{
    LONG one = AccessEnter();

    (void)MapEnds(&one, Base, Bytes, _ReturnAddress());
    (MmUnmapIoSpace)(Base, Bytes);
    AccessLeave(one);
}

#pragma warning(push)
#pragma warning(disable:4996)           // ntddk.h: "Obsolete except for BusDataType==Cmos", and the driver reads the CMOS
DECLSPEC_NOINLINE ULONG AccessBusData(BUS_DATA_TYPE Type, ULONG Bus, ULONG Slot, PVOID Buffer, ULONG Offset, ULONG Length)
{
    LONG one = AccessEnter();
    ULONG count = (HalGetBusDataByOffset)(Type, Bus, Slot, Buffer, Offset, Length);
    ULONGLONG place = (ULONGLONG)Type << 48 | (ULONGLONG)min(Bus, 0xFFFFu) << 32 |
                      (ULONGLONG)min(Slot, 0xFFFFu) << 16 | min(Offset, 0xFFFFu);
    AccessAdd(one, BC250_ACCESS_BUS_DATA, Length, place, ValueOf(Buffer, Length, count), _ReturnAddress());
    AccessLeave(one);
    return count;
}
#pragma warning(pop)
DECLSPEC_NOINLINE NTSTATUS AccessPhysicalCopy(PVOID Target, MM_COPY_ADDRESS Source, SIZE_T Bytes, ULONG Flags, PSIZE_T Copied)
{
    LONG one = AccessEnter();
    NTSTATUS status = (MmCopyMemory)(Target, Source, Bytes, Flags, Copied);
    if ((Flags & MM_COPY_MEMORY_PHYSICAL) != 0)
        AccessAdd(one, BC250_ACCESS_PHYSICAL_COPY, 0, (ULONGLONG)Source.PhysicalAddress.QuadPart, Bytes, _ReturnAddress());
    AccessLeave(one);
    return status;
}
// A wait does not touch the device, so the end of a recording waits for its record only.
DECLSPEC_NOINLINE void AccessStall(ULONG Microseconds)
{
    LONG one = AccessEnter();
    AccessAdd(one, BC250_ACCESS_STALL, 0, 0, Microseconds, _ReturnAddress());
    AccessLeave(one);
    (KeStallExecutionProcessor)(Microseconds);
}
DECLSPEC_NOINLINE NTSTATUS AccessSleep(KPROCESSOR_MODE Mode, BOOLEAN Alertable, PLARGE_INTEGER Interval)
{
    LONG one = AccessEnter();
    AccessAdd(one, BC250_ACCESS_SLEEP, 0, 0, (ULONGLONG)Interval->QuadPart, _ReturnAddress());
    AccessLeave(one);
    return (KeDelayExecutionThread)(Mode, Alertable, Interval);
}

// The configuration space goes through dxgkrnl. PASSIVE_LEVEL.
static NTSTATUS APIENTRY SpaceRead(HANDLE Device, ULONG Type, PVOID Buffer, ULONG Offset, ULONG Length, PULONG Read)
{
    LONG one = AccessEnter();
    NTSTATUS status = g_Access.ReadSpace(Device, Type, Buffer, Offset, Length, Read);
    AccessAdd(one, BC250_ACCESS_CONFIG_READ, Length, (ULONGLONG)Type << 32 | Offset,
              ValueOf(Buffer, Length, NT_SUCCESS(status) ? *Read : 0), _ReturnAddress());
    AccessLeave(one);
    return status;
}
static NTSTATUS APIENTRY SpaceWrite(HANDLE Device, ULONG Type, PVOID Buffer, ULONG Offset, ULONG Length, PULONG Written)
{
    LONG one = AccessEnter();
    NTSTATUS status;
    AccessAdd(one, BC250_ACCESS_CONFIG_WRITE, Length, (ULONGLONG)Type << 32 | Offset, ValueOf(Buffer, Length, Length),
              _ReturnAddress());
    status = g_Access.WriteSpace(Device, Type, Buffer, Offset, Length, Written);
    AccessLeave(one);
    return status;
}
// The memory of the device goes through dxgkrnl too (mmio.c MmioMap). PASSIVE_LEVEL.
static NTSTATUS APIENTRY MemoryMap(HANDLE Device, PHYSICAL_ADDRESS Physical, ULONG Bytes, BOOLEAN InIoSpace,
                                   BOOLEAN MapToUserMode, MEMORY_CACHING_TYPE Cache, PVOID* Base)
{
    LONG one = AccessEnter();
    NTSTATUS status = g_Access.MapMemory(Device, Physical, Bytes, InIoSpace, MapToUserMode, Cache, Base);

    MapBegins(&one, NT_SUCCESS(status) ? *Base : NULL, (ULONGLONG)Physical.QuadPart, Bytes, _ReturnAddress());
    if (!NT_SUCCESS(status)) AccessAdd(one, BC250_ACCESS_FAILED, 0, 0, (ULONG)status, _ReturnAddress());
    AccessLeave(one);
    return status;
}
static NTSTATUS APIENTRY MemoryUnmap(HANDLE Device, PVOID Base)
{
    LONG one = AccessEnter();
    BOOLEAN known = MapEnds(&one, Base, 0, _ReturnAddress());
    NTSTATUS status = g_Access.UnmapMemory(Device, Base);

    if (!NT_SUCCESS(status)) {
        // Its contract does not say if the mapping still lives. A recording that begins from now on does not have it, so
        // it must say that a mapping can be missing.
        if (known) InterlockedIncrement(&g_Access.MapsLost);
        AccessAdd(one, BC250_ACCESS_FAILED, 0, 0, (ULONG)status, _ReturnAddress());
    }
    AccessLeave(one);
    return status;
}
// The memory ranges of the device, in the order of its base address registers. Only a start asks for them (pnp.c), and
// each start has its own recording. So no recording begins between AccessEnter and MapLock here, and the second entry
// that MapBegins makes under the lock is not needed. The ranges stay for the recordings after the start, because the
// addresses in the file of a stop have the same ranges.
static NTSTATUS APIENTRY DeviceInformation(HANDLE Device, PDXGK_DEVICE_INFO Info)
{
    LONG one = AccessEnter();
    NTSTATUS status = g_Access.GetInformation(Device, Info);
    PCM_RESOURCE_LIST list = NT_SUCCESS(status) ? Info->TranslatedResourceList : NULL;
    ACCESS_RANGE range[BC250_ACCESS_RANGES];
    ULONG i, count = 0;
    KIRQL irql;

    for (i = 0; list != NULL && list->Count != 0 && i < list->List[0].PartialResourceList.Count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &list->List[0].PartialResourceList.PartialDescriptors[i];
        ULONGLONG start = 0, bytes;
        if (d->Type != CmResourceTypeMemory && d->Type != CmResourceTypeMemoryLarge) continue;
        bytes = RtlCmDecodeMemIoResource(d, &start);
        AccessAdd(one, BC250_ACCESS_RANGE, 0, start, bytes, _ReturnAddress());
        if (count == BC250_ACCESS_RANGES) continue;
        range[count].Physical = start;
        range[count++].Bytes = bytes;
    }
    if (list != NULL) {
        KeAcquireSpinLock(&g_Access.MapLock, &irql);
        RtlCopyMemory(g_Access.Range, range, count * sizeof(range[0]));
        g_Access.Ranges = count;
        KeReleaseSpinLock(&g_Access.MapLock, irql);
    }
    AccessLeave(one);
    return status;
}

// ---- one recording -------------------------------------------------------------------------------------------------

// The first call of DriverEntry, and tools/quality/access_forms.py checks that: each mapping of the driver takes this
// lock, also while the switch is off.
void AccessRecordInit(void)
{
    KeInitializeSpinLock(&g_Access.MapLock);
}

void AccessRecordEnable(ULONG Value)
{
    g_LabAccessRecord = Value == 1;
}

// The part of the gate for these accesses, when they do not end in a second or more. 0: all of them are done.
static LONG StillGoingOn(LONG Kinds)
{
    LARGE_INTEGER wait;
    LONG rest;
    ULONG i;

    wait.QuadPart = -10000;             // 1 ms, which Windows makes longer when its clock is slow
    for (i = 0; (rest = InterlockedCompareExchange(&g_Access.Gate, 0, 0) & Kinds) != 0 && i < 1000; i++)
        (void)(KeDelayExecutionThread)(KernelMode, FALSE, &wait);
    return rest;
}

// TRUE: this entry owns the recording and must end it. With the switch on, an entry without a file has a line in the log.
static BOOLEAN RecordingBegin(const char* Entry)
{
    LARGE_INTEGER frequency, now;
    KIRQL irql;
    ULONG i;

    if (!g_LabAccessRecord) return FALSE;
    if (InterlockedCompareExchange(&g_Access.Busy, 1, 0) != 0) {
        GuardLog("access: no recording of %s, another one has the buffer", Entry);
        return FALSE;
    }
    g_Access.Records = (BC250_ACCESS_RECORD*)ExAllocatePool2(POOL_FLAG_NON_PAGED,
        (SIZE_T)BC250_ACCESS_CAPACITY * sizeof(BC250_ACCESS_RECORD), BC250_TAG);
    if (g_Access.Records == NULL) {
        InterlockedExchange(&g_Access.Busy, 0);
        GuardLog("access: no recording of %s, no memory for it", Entry);
        return FALSE;
    }
    g_Access.Next = g_Access.Lost = 0;
    g_Access.Counter = KeQueryPerformanceCounter(&frequency).QuadPart;
    g_Access.Frequency = frequency.QuadPart;
    KeQuerySystemTime(&now);
    g_Access.Begin = now.QuadPart;
    // The memory ranges of the last start and the mappings that are older than this recording first, so that each address
    // in it has its physical one and its place in the device. No code of the driver made them now, so their place in the
    // image is 0 (__ImageBase).
    KeAcquireSpinLock(&g_Access.MapLock, &irql);
    for (i = 0; i < g_Access.Ranges; i++)
        Put(BC250_ACCESS_RANGE, 0, g_Access.Range[i].Physical, g_Access.Range[i].Bytes, __ImageBase, irql);
    for (i = 0; i < BC250_ACCESS_MAPS; i++) {
        if (g_Access.Map[i].Base == 0) continue;
        Put(BC250_ACCESS_MAP, 0, g_Access.Map[i].Base, g_Access.Map[i].Physical, __ImageBase, irql);
        Put(BC250_ACCESS_MAP_BYTES, 0, g_Access.Map[i].Base, g_Access.Map[i].Bytes, __ImageBase, irql);
    }
    InterlockedOr(&g_Access.Gate, GATE_OPEN);
    KeReleaseSpinLock(&g_Access.MapLock, irql);
    // The entry runs when the accesses from before this moment are done. One that takes longer than the wait can still
    // reach the device, and no record says so.
    InterlockedExchangeAdd(&g_Access.Lost, StillGoingOn(GATE_ALL_OUT) / GATE_OUT);
    g_Access.MapsMissing = (ULONG)g_Access.MapsLost;    // after them: one can be an unmap that dxgkrnl refuses
    return TRUE;
}

// A concurrent add or stop can own the recording. Only the start that opened
// one can use its number in the inventory report. Called at PASSIVE_LEVEL.
ULONGLONG AccessAttempt(void)
{
    if (InterlockedCompareExchangePointer(&g_Access.StartThread, NULL, NULL) != PsGetCurrentThreadId()) return 0;
    if ((InterlockedCompareExchange(&g_Access.Gate, 0, 0) & GATE_OPEN) == 0) return 0;
    return (ULONGLONG)g_Access.Begin;
}

// The recording and the inventory report must belong to this start. Only its thread can set the flag.
BOOLEAN AccessInventorySaved(ULONGLONG Attempt)
{
    if (!Attempt || Attempt != AccessAttempt()) return FALSE;
    g_Access.InventorySaved = TRUE;
    return TRUE;
}

void AccessImage(ULONG* Stamp, ULONG* Bytes)
{
    const IMAGE_NT_HEADERS* nt =
        (const IMAGE_NT_HEADERS*)(__ImageBase + ((const IMAGE_DOS_HEADER*)__ImageBase)->e_lfanew);

    *Stamp = nt->FileHeader.TimeDateStamp;
    *Bytes = nt->OptionalHeader.SizeOfImage;
}

static NTSTATUS RecordingEnd(const char* Entry, NTSTATUS Status)
{
    BC250_ACCESS_HEADER header = {0};
    NTSTATUS written;
    LONG inside;
    ULONG stamp, bytes;

    InterlockedAnd(&g_Access.Gate, ~GATE_OPEN);         // needs no lock: a mapping leaves with both of its records
    inside = StillGoingOn(GATE_ALL_IN) / GATE_IN;
    header.Magic = BC250_ACCESS_MAGIC;
    header.Version = BC250_ACCESS_VERSION;
    header.RecordBytes = sizeof(BC250_ACCESS_RECORD);
    header.Records = min((ULONG)g_Access.Next, BC250_ACCESS_CAPACITY);
    header.Lost = (ULONG)(g_Access.Lost + inside);      // an access that still goes on did not finish its record
    header.MapsLost = g_Access.MapsMissing;
    header.Status = (ULONG)Status;
    header.DriverVersion = BC250_KMD_VERSION;
    AccessImage(&stamp, &bytes);
    header.ImageStamp = stamp;
    header.ImageBytes = bytes;
    header.Begin = (ULONGLONG)g_Access.Begin;
    (void)RtlStringCbCopyA(header.Entry, sizeof(header.Entry), Entry);
    written = GuardKeepBinary("access", Entry, &header, sizeof(header), g_Access.Records,
                              header.Records * sizeof(BC250_ACCESS_RECORD));
    GuardLog("access: %s 0x%08X, %lu records, %lu lost, %lu mappings without a place, file 0x%08X", Entry, Status,
             header.Records, header.Lost, header.MapsLost, written);
    // An access that still goes on has the address of the buffer. The buffer then stays until the unload of the driver,
    // and with it the ownership: no later entry records.
    if ((InterlockedCompareExchange(&g_Access.Gate, 0, 0) & GATE_ALL_IN) != 0) {
        GuardLog("access: a thread stays in the recorder, no more recordings until the driver is loaded again");
        return written;
    }
    ExFreePoolWithTag(g_Access.Records, BC250_TAG);
    g_Access.Records = NULL;
    InterlockedExchange(&g_Access.Busy, 0);
    return written;
}

// ---- the PnP entries of a lab image ----------------------------------------------------------------------------------

NTSTATUS AccessAddDevice(_In_ const PDEVICE_OBJECT PhysicalDeviceObject, _Outptr_ PVOID* MiniportDeviceContext)
{
    BOOLEAN opened = RecordingBegin("add");
    NTSTATUS status;

    status = Bc250AddDevice(PhysicalDeviceObject, MiniportDeviceContext);
    if (opened) RecordingEnd("add", status);
    return status;
}

NTSTATUS AccessStartDevice(_In_ const PVOID MiniportDeviceContext, _In_ PDXGK_START_INFO DxgkStartInfo,
                           _In_ PDXGKRNL_INTERFACE DxgkInterface, _Out_ PULONG NumberOfVideoPresentSources,
                           _Out_ PULONG NumberOfChildren)
{
    const BC250_DEVICE* device = (const BC250_DEVICE*)MiniportDeviceContext;
    NTSTATUS status;
    BOOLEAN opened;

    // Only for the adapter that owns this image. pnp.c refuses the start of any other device object, and the copy that
    // the running adapter has must not change under it.
    if (g_LabAccessRecord && device != NULL && AdapterOwnerIs(device->PhysicalDeviceObject)) {
        RtlZeroMemory(&g_Access.Given, sizeof(g_Access.Given));
        RtlCopyMemory(&g_Access.Given, DxgkInterface, min((SIZE_T)DxgkInterface->Size, sizeof(g_Access.Given)));
        g_Access.GetInformation = g_Access.Given.DxgkCbGetDeviceInformation;
        g_Access.ReadSpace = g_Access.Given.DxgkCbReadDeviceSpace;
        g_Access.WriteSpace = g_Access.Given.DxgkCbWriteDeviceSpace;
        g_Access.Given.DxgkCbGetDeviceInformation = DeviceInformation;
        g_Access.Given.DxgkCbReadDeviceSpace = SpaceRead;
        g_Access.Given.DxgkCbWriteDeviceSpace = SpaceWrite;
        g_Access.MapMemory = g_Access.Given.DxgkCbMapMemory;
        g_Access.UnmapMemory = g_Access.Given.DxgkCbUnmapMemory;
        g_Access.Given.DxgkCbMapMemory = MemoryMap;
        g_Access.Given.DxgkCbUnmapMemory = MemoryUnmap;
        DxgkInterface = &g_Access.Given;
    }
    opened = RecordingBegin("start");
    if (opened) {
        g_Access.InventorySaved = FALSE;
        InterlockedExchangePointer(&g_Access.StartThread, PsGetCurrentThreadId());
    }
    status = Bc250StartDevice(MiniportDeviceContext, DxgkStartInfo, DxgkInterface, NumberOfVideoPresentSources,
                              NumberOfChildren);
    if (opened) {
        // Save both fields before RecordingEnd releases the buffer for the next start.
        ULONGLONG attempt = AccessAttempt();
        BOOLEAN saved = g_Access.InventorySaved;
        NTSTATUS written;

        InterlockedExchangePointer(&g_Access.StartThread, NULL);
        written = RecordingEnd("start", status);
        // A refusal before the inventory can have the same status. Only a saved report means a planned stop.
        if (saved && status == STATUS_REQUEST_ABORTED && written != STATUS_SUCCESS)
            status = STATUS_CANNOT_MAKE;
        GuardLog("access: start return 0x%08X, attempt %llu, file 0x%08X", status, attempt, written);
        GuardLogKeepRecording();
    }
    return status;
}

NTSTATUS AccessStopDevice(_In_ const PVOID MiniportDeviceContext)
{
    BOOLEAN opened = RecordingBegin("stop");
    NTSTATUS status;

    status = Bc250StopDevice(MiniportDeviceContext);
    if (opened) RecordingEnd("stop", status);
    return status;
}

NTSTATUS AccessRemoveDevice(_In_ const PVOID MiniportDeviceContext)
{
    BOOLEAN opened = RecordingBegin("remove");
    NTSTATUS status;

    status = Bc250RemoveDevice(MiniportDeviceContext);
    if (opened) {
        RecordingEnd("remove", status);
        GuardLogKeepRecording();
    }
    return status;
}

NTSTATUS AccessStopDeviceAndReleasePostDisplayOwnership(_In_ PVOID MiniportDeviceContext,
                                                        _In_ D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
                                                        _Out_ PDXGK_DISPLAY_INFORMATION DisplayInfo)
{
    BOOLEAN opened = RecordingBegin("release");
    NTSTATUS status;

    status = Bc250StopDeviceAndReleasePostDisplayOwnership(MiniportDeviceContext, TargetId, DisplayInfo);
    if (opened) RecordingEnd("release", status);
    return status;
}

// Behind this call the image goes away, so no thread may still be inside it. Bc250Unload joins the threads of the
// driver. An access in a thread of Windows waits for nothing in the recorder, so it leaves as soon as it runs. This wait
// has no limit, like the ones for the other threads. Then the buffer that RecordingEnd left to an access is free.
void AccessUnload(void)
{
    Bc250Unload();
    while (StillGoingOn(GATE_ALL_IN | GATE_ALL_OUT) != 0) {}
    if (g_Access.Records != NULL) {
        ExFreePoolWithTag(g_Access.Records, BC250_TAG);
        g_Access.Records = NULL;
    }
}
#endif
