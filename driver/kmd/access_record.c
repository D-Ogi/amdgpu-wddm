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
// access passes through with one test. Only a mapping does more: it takes the lock and its place in the table in both
// cases. It is a switch for one trial, and the trial takes the files away.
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

static struct {
    BC250_ACCESS_RECORD* Records;       // of the open recording
    volatile LONG Busy;                 // an entry owns the buffer
    volatile LONG On;                   // accesses are recorded
    volatile LONG Writers;              // processors and threads inside AccessAddAt
    volatile LONG Next;                 // the next free record
    volatile LONG Lost;
    LONGLONG Begin, Counter, Frequency; // system time and performance counter at the begin
    ACCESS_MAP Map[BC250_ACCESS_MAPS];  // the mappings that live now, also while no recording is open
    ULONG MapsLost;                     // the ones that found no place in Map, since the load of the driver
    ULONG MapsMissing;                  // MapsLost at the begin of the recording
    KSPIN_LOCK MapLock;                 // Map, MapsLost, and the moments in which a recording begins and ends
    DXGKRNL_INTERFACE Given;            // the copy of the interface that the driver gets, with three calls of ours.
                                        // One copy: the driver has one adapter at a time (adapter_owner.h)
    DXGKCB_GET_DEVICE_INFORMATION GetInformation;
    DXGKCB_READ_DEVICE_SPACE ReadSpace;
    DXGKCB_WRITE_DEVICE_SPACE WriteSpace;
} g_Access;

// Any IRQL: no lock, no wait. An interrupt calls neither PsGetCurrentThreadId, whose limit in ntddk.h is DISPATCH_LEVEL,
// nor KeIsExecutingDpc, which has this level in its reference page. KeQueryPerformanceCounter and
// KeGetCurrentProcessorNumberEx have no limit in the headers. Only while the buffer lives (AccessAddAt and
// RecordingBegin see to that).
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

// The count of writers lets the end of a recording free the buffer: a writer that saw On inside the count is waited
// for. The first test keeps the threads that come after the end out of the count, so that it can reach zero.
static void AccessAddAt(UCHAR Kind, ULONG Width, ULONGLONG Address, ULONGLONG Value, const void* Caller, KIRQL Irql)
{
    if (ReadNoFence(&g_Access.On) == 0) return;
    InterlockedIncrement(&g_Access.Writers);
    if (InterlockedCompareExchange(&g_Access.On, 0, 0) != 0) Put(Kind, Width, Address, Value, Caller, Irql);
    InterlockedDecrement(&g_Access.Writers);
}
static void AccessAdd(UCHAR Kind, ULONG Width, ULONGLONG Address, ULONGLONG Value, const void* Caller)
{
    AccessAddAt(Kind, Width, Address, Value, Caller, KeGetCurrentIrql());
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
    UCHAR value = (READ_REGISTER_UCHAR)(Register);
    AccessAdd(BC250_ACCESS_READ, 1, (ULONG_PTR)Register, value, _ReturnAddress());
    return value;
}
DECLSPEC_NOINLINE ULONG AccessReadUlong(volatile ULONG* Register)
{
    ULONG value = (READ_REGISTER_ULONG)(Register);
    AccessAdd(BC250_ACCESS_READ, 4, (ULONG_PTR)Register, value, _ReturnAddress());
    return value;
}
DECLSPEC_NOINLINE ULONG64 AccessReadUlong64(volatile ULONG64* Register)
{
    ULONG64 value = (READ_REGISTER_ULONG64)(Register);
    AccessAdd(BC250_ACCESS_READ, 8, (ULONG_PTR)Register, value, _ReturnAddress());
    return value;
}
DECLSPEC_NOINLINE void AccessWriteUchar(volatile UCHAR* Register, UCHAR Value)
{
    AccessAdd(BC250_ACCESS_WRITE, 1, (ULONG_PTR)Register, Value, _ReturnAddress());
    (WRITE_REGISTER_UCHAR)(Register, Value);
}
DECLSPEC_NOINLINE void AccessWriteUlong(volatile ULONG* Register, ULONG Value)
{
    AccessAdd(BC250_ACCESS_WRITE, 4, (ULONG_PTR)Register, Value, _ReturnAddress());
    (WRITE_REGISTER_ULONG)(Register, Value);
}
DECLSPEC_NOINLINE void AccessWriteUlong64(volatile ULONG64* Register, ULONG64 Value)
{
    AccessAdd(BC250_ACCESS_WRITE, 8, (ULONG_PTR)Register, Value, _ReturnAddress());
    (WRITE_REGISTER_ULONG64)(Register, Value);
}
DECLSPEC_NOINLINE UCHAR AccessReadPort(PUCHAR Port)
{
    UCHAR value = (READ_PORT_UCHAR)(Port);
    AccessAdd(BC250_ACCESS_PORT_READ, 1, (ULONG_PTR)Port, value, _ReturnAddress());
    return value;
}
DECLSPEC_NOINLINE void AccessWritePort(PUCHAR Port, UCHAR Value)
{
    AccessAdd(BC250_ACCESS_PORT_WRITE, 1, (ULONG_PTR)Port, Value, _ReturnAddress());
    (WRITE_PORT_UCHAR)(Port, Value);
}

// <= DISPATCH_LEVEL, like the functions of Windows behind them. The table and the records change under one lock. So a
// recording that begins in this moment has each mapping one time: as an older one, or as a call of its own. And one that
// ends in this moment has both records of a mapping, or none.
DECLSPEC_NOINLINE PVOID AccessMap(PHYSICAL_ADDRESS Physical, SIZE_T Bytes, ULONG Protect)
{
    PVOID base = (MmMapIoSpaceEx)(Physical, Bytes, Protect);
    KIRQL irql;
    ULONG i;

    KeAcquireSpinLock(&g_Access.MapLock, &irql);
    if (base != NULL) {
        for (i = 0; i < BC250_ACCESS_MAPS && g_Access.Map[i].Base != 0; i++) { }
        if (i < BC250_ACCESS_MAPS) {
            g_Access.Map[i].Base = (ULONG_PTR)base;
            g_Access.Map[i].Physical = (ULONGLONG)Physical.QuadPart;
            g_Access.Map[i].Bytes = Bytes;
        } else g_Access.MapsLost++;
    }
    AccessAddAt(BC250_ACCESS_MAP, 0, (ULONG_PTR)base, (ULONGLONG)Physical.QuadPart, _ReturnAddress(), irql);
    AccessAddAt(BC250_ACCESS_MAP_BYTES, 0, (ULONG_PTR)base, Bytes, _ReturnAddress(), irql);
    KeReleaseSpinLock(&g_Access.MapLock, irql);
    return base;
}
DECLSPEC_NOINLINE void AccessUnmap(PVOID Base, SIZE_T Bytes)
{
    KIRQL irql;
    ULONG i;

    KeAcquireSpinLock(&g_Access.MapLock, &irql);
    AccessAddAt(BC250_ACCESS_UNMAP, 0, (ULONG_PTR)Base, Bytes, _ReturnAddress(), irql);
    for (i = 0; i < BC250_ACCESS_MAPS && g_Access.Map[i].Base != (ULONG_PTR)Base; i++) { }
    // An address that is not in the table takes nothing off MapsLost. It can be one of the mappings without a place, and
    // it can be a second unmap, and a recording must not say that it is complete when a mapping can be missing.
    if (i < BC250_ACCESS_MAPS) g_Access.Map[i].Base = 0;
    KeReleaseSpinLock(&g_Access.MapLock, irql);
    (MmUnmapIoSpace)(Base, Bytes);
}

#pragma warning(push)
#pragma warning(disable:4996)           // ntddk.h: "Obsolete except for BusDataType==Cmos", and the driver reads the CMOS
DECLSPEC_NOINLINE ULONG AccessBusData(BUS_DATA_TYPE Type, ULONG Bus, ULONG Slot, PVOID Buffer, ULONG Offset, ULONG Length)
{
    ULONG count = (HalGetBusDataByOffset)(Type, Bus, Slot, Buffer, Offset, Length);
    ULONGLONG place = (ULONGLONG)Type << 48 | (ULONGLONG)min(Bus, 0xFFFFu) << 32 |
                      (ULONGLONG)min(Slot, 0xFFFFu) << 16 | min(Offset, 0xFFFFu);
    AccessAdd(BC250_ACCESS_BUS_DATA, Length, place, ValueOf(Buffer, Length, count), _ReturnAddress());
    return count;
}
#pragma warning(pop)
DECLSPEC_NOINLINE NTSTATUS AccessPhysicalCopy(PVOID Target, MM_COPY_ADDRESS Source, SIZE_T Bytes, ULONG Flags, PSIZE_T Copied)
{
    NTSTATUS status = (MmCopyMemory)(Target, Source, Bytes, Flags, Copied);
    if ((Flags & MM_COPY_MEMORY_PHYSICAL) != 0)
        AccessAdd(BC250_ACCESS_PHYSICAL_COPY, 0, (ULONGLONG)Source.PhysicalAddress.QuadPart, Bytes, _ReturnAddress());
    return status;
}
DECLSPEC_NOINLINE void AccessStall(ULONG Microseconds)
{
    AccessAdd(BC250_ACCESS_STALL, 0, 0, Microseconds, _ReturnAddress());
    (KeStallExecutionProcessor)(Microseconds);
}
DECLSPEC_NOINLINE NTSTATUS AccessSleep(KPROCESSOR_MODE Mode, BOOLEAN Alertable, PLARGE_INTEGER Interval)
{
    AccessAdd(BC250_ACCESS_SLEEP, 0, 0, (ULONGLONG)Interval->QuadPart, _ReturnAddress());
    return (KeDelayExecutionThread)(Mode, Alertable, Interval);
}

// The configuration space goes through dxgkrnl. PASSIVE_LEVEL.
static NTSTATUS APIENTRY SpaceRead(HANDLE Device, ULONG Type, PVOID Buffer, ULONG Offset, ULONG Length, PULONG Read)
{
    NTSTATUS status = g_Access.ReadSpace(Device, Type, Buffer, Offset, Length, Read);
    AccessAdd(BC250_ACCESS_CONFIG_READ, Length, (ULONGLONG)Type << 32 | Offset,
              ValueOf(Buffer, Length, NT_SUCCESS(status) ? *Read : 0), _ReturnAddress());
    return status;
}
static NTSTATUS APIENTRY SpaceWrite(HANDLE Device, ULONG Type, PVOID Buffer, ULONG Offset, ULONG Length, PULONG Written)
{
    AccessAdd(BC250_ACCESS_CONFIG_WRITE, Length, (ULONGLONG)Type << 32 | Offset, ValueOf(Buffer, Length, Length),
              _ReturnAddress());
    return g_Access.WriteSpace(Device, Type, Buffer, Offset, Length, Written);
}
// The memory ranges of the device, in the order of its base address registers.
static NTSTATUS APIENTRY DeviceInformation(HANDLE Device, PDXGK_DEVICE_INFO Info)
{
    NTSTATUS status = g_Access.GetInformation(Device, Info);
    PCM_RESOURCE_LIST list = NT_SUCCESS(status) ? Info->TranslatedResourceList : NULL;
    ULONG i;

    for (i = 0; list != NULL && list->Count != 0 && i < list->List[0].PartialResourceList.Count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &list->List[0].PartialResourceList.PartialDescriptors[i];
        ULONGLONG start = 0, bytes;
        if (d->Type != CmResourceTypeMemory && d->Type != CmResourceTypeMemoryLarge) continue;
        bytes = RtlCmDecodeMemIoResource(d, &start);
        AccessAdd(BC250_ACCESS_RANGE, 0, start, bytes, _ReturnAddress());
    }
    return status;
}

// ---- one recording -------------------------------------------------------------------------------------------------

static ULONG g_LabAccessRecord;         // the switch, set once in DriverEntry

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
    // The mappings that are older than this recording first, so that each address in it has its physical one. No code
    // of the driver made them now, so their place in the image is 0 (__ImageBase).
    KeAcquireSpinLock(&g_Access.MapLock, &irql);
    for (i = 0; i < BC250_ACCESS_MAPS; i++) {
        if (g_Access.Map[i].Base == 0) continue;
        Put(BC250_ACCESS_MAP, 0, g_Access.Map[i].Base, g_Access.Map[i].Physical, __ImageBase, irql);
        Put(BC250_ACCESS_MAP_BYTES, 0, g_Access.Map[i].Base, g_Access.Map[i].Bytes, __ImageBase, irql);
    }
    g_Access.MapsMissing = g_Access.MapsLost;
    InterlockedExchange(&g_Access.On, 1);
    KeReleaseSpinLock(&g_Access.MapLock, irql);
    return TRUE;
}

void AccessImage(ULONG* Stamp, ULONG* Bytes)
{
    const IMAGE_NT_HEADERS* nt =
        (const IMAGE_NT_HEADERS*)(__ImageBase + ((const IMAGE_DOS_HEADER*)__ImageBase)->e_lfanew);

    *Stamp = nt->FileHeader.TimeDateStamp;
    *Bytes = nt->OptionalHeader.SizeOfImage;
}

// The writers that are still inside when no new one can come to the buffer (On is 0). It waits a second or more for them.
static LONG WritersInside(void)
{
    LARGE_INTEGER wait;
    LONG inside;
    ULONG i;

    wait.QuadPart = -10000;             // 1 ms, which Windows makes longer when its clock is slow
    for (i = 0; (inside = InterlockedCompareExchange(&g_Access.Writers, 0, 0)) != 0 && i < 1000; i++)
        (void)(KeDelayExecutionThread)(KernelMode, FALSE, &wait);
    return inside;
}

static void RecordingEnd(const char* Entry, NTSTATUS Status)
{
    BC250_ACCESS_HEADER header = {0};
    NTSTATUS written;
    LONG inside;
    KIRQL irql;
    ULONG stamp, bytes;

    KeAcquireSpinLock(&g_Access.MapLock, &irql);        // no mapping with one of its two records (AccessMap)
    InterlockedExchange(&g_Access.On, 0);
    KeReleaseSpinLock(&g_Access.MapLock, irql);
    inside = WritersInside();
    header.Magic = BC250_ACCESS_MAGIC;
    header.Version = BC250_ACCESS_VERSION;
    header.RecordBytes = sizeof(BC250_ACCESS_RECORD);
    header.Records = min((ULONG)g_Access.Next, BC250_ACCESS_CAPACITY);
    header.Lost = (ULONG)(g_Access.Lost + inside);      // a writer that is still inside did not finish its record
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
    // A writer that is still inside after all these waits has the address of the buffer. The buffer then stays until
    // the unload of the driver, and with it the ownership: no later entry records. The second wait is for a writer that
    // came after the first one: it saw On before the end, and finds it 0 now.
    if (WritersInside() != 0) {
        GuardLog("access: a thread stays in the recorder, no more recordings until the driver is loaded again");
        return;
    }
    ExFreePoolWithTag(g_Access.Records, BC250_TAG);
    g_Access.Records = NULL;
    InterlockedExchange(&g_Access.Busy, 0);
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
        DxgkInterface = &g_Access.Given;
    }
    opened = RecordingBegin("start");
    status = Bc250StartDevice(MiniportDeviceContext, DxgkStartInfo, DxgkInterface, NumberOfVideoPresentSources,
                              NumberOfChildren);
    if (opened) RecordingEnd("start", status);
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
    if (opened) RecordingEnd("remove", status);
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
// driver. A writer in a thread of Windows waits for nothing in the recorder, so it leaves as soon as it runs. This wait
// has no limit, like the ones for the other threads. Then the buffer that RecordingEnd left to a writer is free.
void AccessUnload(void)
{
    Bc250Unload();
    while (WritersInside() != 0) {}
    if (g_Access.Records != NULL) {
        ExFreePoolWithTag(g_Access.Records, BC250_TAG);
        g_Access.Records = NULL;
    }
}
#endif
