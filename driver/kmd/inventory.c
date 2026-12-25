/* Copyright (c) 2026 D-Ogi */
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The last step of the admission (ADR 0022): are the hardware blocks of this chip the ones that this driver has code
// for? The firmware of the card leaves a list of them in video memory, the IP discovery table. This file copies the
// table one time, compares it and forgets it. The step writes two registers: the index of the video memory and its high
// part.
//
// amdgpu reads the same table at its start (Linux 7.3, amdgpu_discovery.c: amdgpu_discovery_get_tmr_info and
// amdgpu_discovery_read_binary_from_mem, with amdgpu_device_mm_access of amdgpu_device.c). This file differs from it:
//   - It copies the table at once. amdgpu reads the signature alone first, and then the table with it.
//   - It knows one place of the table. amdgpu also takes a place from mmDRIVER_SCRATCH_0..2, or from ACPI. ADR 0022
//     permits no access that the row of the chip does not name.
//   - It has no lock for the index pair. The driver has no other user of the pair, and none of its threads runs yet.
//   - The wait for the firmware ends after two seconds of time. amdgpu counts 2000 delays of 1 ms, and a delay of
//     Windows can last a tick of the system timer (15.6 ms).
#include "bc250kmd.h"
#include <ntstrsafe.h>
#include <stdarg.h>
#include "ip_discovery.h"
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
#include "inventory_report.h"
#include "state_kernel.h"
#ifdef AMDGPU_WDDM_PHOENIX_KMD
#include "phoenix_kmd.h"
#endif
#endif
#include "soc15_hw_ip.h"
#define __maybe_unused                  // an attribute of GCC in the next header
#include "cyan_skillfish_ip_offset.h"
#include "mp_11_0_8_offset.h"
#include "nbio_2_3_offset.h"
#include "nbio_2_3_sh_mask.h"

// The registers of the step, in dwords from the begin of BAR5. They must be known before the table is, so amdgpu has one
// set of numbers for all chips with a table (amdgpu_discovery.c: mmMP0_SMN_C2PMSG_33, mmRCC_CONFIG_MEMSIZE, mmMM_INDEX,
// mmMM_INDEX_HI, mmMM_DATA). The headers of this chip give the same ones.
#define AT_MESSAGE  (MP0_BASE__INST0_SEG0 + mmMP0_SMN_C2PMSG_33)
#define AT_MEMSIZE  (NBIO_BASE__INST0_SEG2 + mmRCC_DEV0_EPF0_RCC_CONFIG_MEMSIZE)
#define AT_INDEX    (NBIO_BASE__INST0_SEG0 + mmBIF_BX_PF_MM_INDEX)
#define AT_INDEX_HI (NBIO_BASE__INST0_SEG0 + mmBIF_BX_PF_MM_INDEX_HI)
#define AT_DATA     (NBIO_BASE__INST0_SEG0 + mmBIF_BX_PF_MM_DATA)
C_ASSERT(mmMP0_SMN_C2PMSG_33_BASE_IDX == 0 && mmRCC_DEV0_EPF0_RCC_CONFIG_MEMSIZE_BASE_IDX == 2 &&
         mmBIF_BX_PF_MM_INDEX_BASE_IDX == 0 && mmBIF_BX_PF_MM_INDEX_HI_BASE_IDX == 0 && mmBIF_BX_PF_MM_DATA_BASE_IDX == 0);
C_ASSERT(AT_MESSAGE == 0x16061 && AT_MEMSIZE == 0xDE3 && AT_INDEX == 0 && AT_INDEX_HI == 6 && AT_DATA == 1);

#define FIRMWARE_READY 0x80000000ul             // bit 31 of the message
#define FIRMWARE_WAIT  (2ull * 1000 * 1000 * 10) // two seconds, in the 100 ns units of the interrupt time

// The blocks whose registers this driver uses: the version that it has code for, and the register bases that it was
// compiled with. The SDMA engines have the bases of GC (cyan_skillfish_reg_init.c of amdgpu does the same), and CLKB has
// the bases of clock instance 4 in AMD's header. The display code for DMU 2.0.3 is DCN 2.01.
typedef struct _KNOWN_BLOCK {
    USHORT HwId;
    PCSTR Name;                         // as amdgpu prints it
    ULONG Version;
    const struct IP_BASE_INSTANCE* Bases;
} KNOWN_BLOCK;
static const KNOWN_BLOCK g_Known[] = {
    { GC_HWID,     "GC",     BC250_IP_VERSION(10, 1, 3), &GC_BASE.instance[0] },
    { SDMA0_HWID,  "SDMA0",  BC250_IP_VERSION(5, 0, 1),  &GC_BASE.instance[0] },
    { SDMA1_HWID,  "SDMA1",  BC250_IP_VERSION(5, 0, 1),  &GC_BASE.instance[0] },
    { MMHUB_HWID,  "MMHUB",  BC250_IP_VERSION(2, 0, 3),  &MMHUB_BASE.instance[0] },
    { OSSSYS_HWID, "OSSSYS", BC250_IP_VERSION(5, 0, 1),  &OSSSYS_BASE.instance[0] },
    { NBIF_HWID,   "NBIF",   BC250_IP_VERSION(2, 1, 1),  &NBIO_BASE.instance[0] },
    { MP0_HWID,    "MP0",    BC250_IP_VERSION(11, 0, 8), &MP0_BASE.instance[0] },
    { MP1_HWID,    "MP1",    BC250_IP_VERSION(11, 0, 8), &MP1_BASE.instance[0] },
    { DMU_HWID,    "DMU",    BC250_IP_VERSION(2, 0, 3),  &DMU_BASE.instance[0] },
    { THM_HWID,    "THM",    BC250_IP_VERSION(11, 0, 1), &THM_BASE.instance[0] },
    { SMUIO_HWID,  "SMUIO",  BC250_IP_VERSION(11, 0, 8), &SMUIO_BASE.instance[0] },
    { CLKB_HWID,   "CLKB",   BC250_IP_VERSION(11, 0, 1), &CLK_BASE.instance[4] },
};

// One line for the log and for the start record (guard.c). The status tells the refusals apart.
static NTSTATUS Refuse(_Inout_opt_ BC250_DEVICE* Device, NTSTATUS Status,
                       _In_z_ _Printf_format_string_ PCSTR Format, ...)
{
    char text[160];
    va_list arguments;

    va_start(arguments, Format);
    (void)RtlStringCbVPrintfA(text, sizeof(text), Format, arguments);
    va_end(arguments);
    GuardLog("inventory: %s, refused (0x%08X)", text, Status);
    GuardStartDetail(Device, L"%hs", text);
    return Status;
}

static NTSTATUS MapRegisters(_In_ const BC250_DEVICE* Device, PHYSICAL_ADDRESS Bar, ULONG First, ULONG Count,
                             _Out_ volatile ULONG** Registers)
{
    Bar.QuadPart += (LONGLONG)First * sizeof(ULONG);
    return MmioMap(Device, Bar, Count * sizeof(ULONG), Registers);
}

// The firmware of the card says that its own start is over, so that the table is in its place. amdgpu says why it waits:
// that start can take two seconds after the power comes, it is long over when an operating system loads, and a card that
// is plugged in later needs the wait. It goes on without the bit after the wait, and so does this driver: the checks of
// the table decide.
static NTSTATUS WaitForFirmware(_In_ const BC250_DEVICE* Device, PHYSICAL_ADDRESS Bar)
{
    const ULONGLONG end = KeQueryInterruptTime() + FIRMWARE_WAIT;
    LARGE_INTEGER delay;
    volatile ULONG* message;
    ULONG value;
    NTSTATUS status = MapRegisters(Device, Bar, AT_MESSAGE, 1, &message);

    if (!NT_SUCCESS(status)) return status;
    delay.QuadPart = -10000;            // 1 ms
    while (value = READ_REGISTER_ULONG(message), (value & FIRMWARE_READY) == 0 && KeQueryInterruptTime() < end)
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    if ((value & FIRMWARE_READY) == 0)
        GuardLog("inventory: the firmware did not say in 2 s that it is ready (mmMP0_SMN_C2PMSG_33 0x%08X)", value);
    return MmioUnmap(Device, message);
}

static NTSTATUS ReadMemorySize(_In_ const BC250_DEVICE* Device, PHYSICAL_ADDRESS Bar, _Out_ ULONG* MiB)
{
    volatile ULONG* size;
    NTSTATUS status = MapRegisters(Device, Bar, AT_MEMSIZE, 1, &size);

    *MiB = 0;
    if (!NT_SUCCESS(status)) return status;
    *MiB = READ_REGISTER_ULONG(size);
    return MmioUnmap(Device, size);
}

// amdgpu_device_mm_access, the reading half: the index selects one dword of video memory, and the data register is it.
static void CopyVideoMemory(_In_ volatile ULONG* Registers, ULONGLONG At, _Out_writes_(Count) ULONG* Out, ULONG Count)
{
    ULONG i, high = ~0ul;               // the high part of no address, so the first dword writes it

    for (i = 0; i < Count; i++, At += sizeof(ULONG)) {
        WRITE_REGISTER_ULONG(&Registers[AT_INDEX], (ULONG)At | BIF_BX_PF_MM_INDEX__MM_APER_MASK);
        if ((ULONG)(At >> 31) != high) {
            high = (ULONG)(At >> 31);
            WRITE_REGISTER_ULONG(&Registers[AT_INDEX_HI], high);
        }
        Out[i] = READ_REGISTER_ULONG(&Registers[AT_DATA]);
    }
}

// Every access of the step, in its order. Each mapping has only the registers of its access, and it ends before the
// next one begins. When an unmap fails, nothing more is mapped, and the step fails.
static NTSTATUS ReadTable(_In_ const BC250_DEVICE* Device, _Out_writes_bytes_(BC250_IP_IMAGE_BYTES) ULONG* Image,
                          _Out_ ULONG* MiB)
{
    PHYSICAL_ADDRESS bar;
    volatile ULONG* registers;
    NTSTATUS status;

    *MiB = 0;
    status = MmioFindRegisterBar(Device, &bar);
    if (NT_SUCCESS(status)) status = WaitForFirmware(Device, bar);
    if (NT_SUCCESS(status)) status = ReadMemorySize(Device, bar, MiB);
    if (!NT_SUCCESS(status)) return status;
    if (*MiB == 0 || *MiB == ~0ul) return STATUS_DEVICE_NOT_READY;      // no video memory, or no answer
    status = MapRegisters(Device, bar, AT_INDEX, AT_INDEX_HI + 1 - AT_INDEX, &registers);
    if (!NT_SUCCESS(status)) return status;
    CopyVideoMemory(registers, ((ULONGLONG)*MiB << 20) - BC250_IP_IMAGE_BELOW_END, Image, BC250_IP_IMAGE_BYTES / sizeof(ULONG));
    return MmioUnmap(Device, registers);
}

// Each known block is in the table one time, at the place, in the version and with the register bases that this driver
// was built for. AMD's header stops at the last base that has a register of the chip, and the table can have more
// behind it. The blocks that the driver does not use have no rule.
static NTSTATUS Compare(_Inout_opt_ BC250_DEVICE* Device, _In_ const BC250_IP_TABLE* Table)
{
    ULONG i, n;

    for (i = 0; i < RTL_NUMBER_OF(g_Known); i++) {
        const KNOWN_BLOCK* known = &g_Known[i];
        const BC250_IP_BLOCK* block = NULL;
        ULONG count = 0, bases = MAX_SEGMENT;

        for (n = 0; n < Table->Count; n++)
            if (Table->Blocks[n].HwId == known->HwId) { block = &Table->Blocks[n]; count++; }
        if (block == NULL || count != 1)
            return Refuse(Device, STATUS_NOT_SUPPORTED, "%s is %u times in the IP table, not one time", known->Name, count);
        if (block->Version != known->Version || block->Die != 0 || block->Instance != 0)
            return Refuse(Device, STATUS_NOT_SUPPORTED, "%s has version 0x%08X on die %u instance %u, this driver has code for 0x%08X",
                          known->Name, block->Version, block->Die, block->Instance, known->Version);
        while (bases > 0 && known->Bases->segment[bases - 1] == 0) bases--;
        for (n = 0; n < bases; n++) {
            unsigned base = 0;
            if (!Bc250IpTableBase(Table, block, n, &base) || base != known->Bases->segment[n])
                return Refuse(Device, STATUS_NOT_SUPPORTED, "%s has register base %u at 0x%08X, this driver has it at 0x%08X",
                              known->Name, n, base, known->Bases->segment[n]);
        }
    }
    return STATUS_SUCCESS;
}

#ifdef AMDGPU_WDDM_LAB_FLAVOUR
// A single WDM full descriptor, as in MmioCheckResources. DeviceSpecificData,
// if present, follows the last partial descriptor (wdm.h). Bound both terms
// before adding them. Preserve every byte of the translated list.
static unsigned ResourceBytes(_In_ const CM_RESOURCE_LIST* List)
{
    const unsigned prefix = sizeof(CM_RESOURCE_LIST) - sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR);
    const unsigned stride = sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR);
    const CM_PARTIAL_RESOURCE_LIST* partial;
    unsigned bytes, i;

    C_ASSERT(sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR) == 20);
    C_ASSERT(sizeof(CM_RESOURCE_LIST) == 40);
    if (!List || List->Count != 1) return 0;
    partial = &List->List[0].PartialResourceList;
    if (!partial->Count || partial->Count > (NAGI_REPORT_MAX_RESOURCES - prefix) / stride) return 0;
    bytes = prefix + partial->Count * stride;
    for (i = 0; i < partial->Count; ++i) {
        const CM_PARTIAL_RESOURCE_DESCRIPTOR* d = &partial->PartialDescriptors[i];
        if (d->Type == CmResourceTypeDeviceSpecific) {
            ULONG extra = d->u.DeviceSpecificData.DataSize;
            if (i + 1 != partial->Count || extra > NAGI_REPORT_MAX_RESOURCES - bytes) return 0;
            bytes += extra;
        }
    }
    return bytes;
}

// Same field limits as the transfer record in driver/state/transfer.c.
static BOOLEAN ProductFields(_In_z_ PCSTR Text, _Out_writes_(4) USHORT* Fields)
{
    unsigned i;
    for (i = 0; i < 4; ++i) {
        unsigned value = 0, digits = 0;
        while (*Text >= '0' && *Text <= '9') {
            if (++digits > 5) return FALSE;
            value = value * 10 + (unsigned)(*Text++ - '0');
        }
        if (!digits || value > 65535 || *Text != (i < 3 ? '.' : '\0')) return FALSE;
        Fields[i] = (USHORT)value;
        ++Text;
    }
    return TRUE;
}

typedef struct _INVENTORY_CAPTURE {
    NAGI_INVENTORY_BLOCK Blocks[BC250_IP_BLOCKS];
    unsigned char Report[NAGI_REPORT_MAX_BYTES];
} INVENTORY_CAPTURE;

// At PASSIVE_LEVEL after ReadTable has closed its last mapping. Use the
// checked copy and the PCI identity from this start. Do no further I/O to
// the device. A recording fault cannot turn a report into a matching pair.
static NTSTATUS Capture(_Inout_ BC250_DEVICE* Device, _In_ const BC250_PCI_IDENTITY* Id,
                        _In_ const BC250_IP_TABLE* Table, ULONG MiB, ULONGLONG Attempt)
{
    NAGI_INVENTORY_INPUT input = {0};
    INVENTORY_CAPTURE* capture;
    LARGE_INTEGER now;
    ULONG stamp, bytes;
    unsigned i, written;
    NAGI_REPORT_RESULT result;
    NTSTATUS status;

    C_ASSERT((unsigned)BC250_IP_UNKNOWN == NAGI_REPORT_UNKNOWN &&
             (unsigned)BC250_IP_PRESENT == NAGI_REPORT_PRESENT &&
             (unsigned)BC250_IP_DISABLED == NAGI_REPORT_HARVESTED);
    input.Resources = Device->DeviceInfo.TranslatedResourceList;
    input.ResourceBytes = ResourceBytes(Device->DeviceInfo.TranslatedResourceList);
    if (!input.ResourceBytes || !ProductFields(DriverStateProductVersion(), input.DriverVersion))
        return Refuse(Device, STATUS_CANNOT_MAKE, "missing resources or package version for the inventory report");
    AccessImage(&stamp, &bytes);
    input.DriverStamp = stamp;
    input.DriverBytes = bytes;
    input.Attempt = Attempt;
    KeQuerySystemTime(&now);
    input.Time100ns = (ULONGLONG)now.QuadPart;
    input.Recorded = 1;
    input.StartStatus = (unsigned)STATUS_REQUEST_ABORTED;
    input.Vendor = (USHORT)Id->Vendor;
    input.Device = (USHORT)Id->Device;
    input.SubVendor = (USHORT)Id->Subsystem;
    input.SubDevice = (USHORT)(Id->Subsystem >> 16);
    input.Revision = (UCHAR)Id->Revision;
    input.MemoryBytes = (ULONGLONG)MiB << 20;
    input.ImageAt = input.MemoryBytes - BC250_IP_IMAGE_BELOW_END;
    input.Image = Table->Image;
    input.ImageBytes = Table->Bytes;
    input.IpVersion = (UCHAR)Table->Version;
    input.BaseBytes = (UCHAR)Table->BaseBytes;
    capture = (INVENTORY_CAPTURE*)ExAllocatePool2(POOL_FLAG_PAGED, sizeof(*capture), BC250_TAG);
    if (!capture) return Refuse(Device, STATUS_CANNOT_MAKE, "no memory for the inventory report");
    input.Blocks = capture->Blocks;
    input.BlockCount = Table->Count;
    for (i = 0; i < Table->Count; ++i) {
        const BC250_IP_BLOCK* b = &Table->Blocks[i];
        NAGI_INVENTORY_BLOCK* row = &capture->Blocks[i];
        row->Version = b->Version;
        row->HwId = b->HwId;
        row->At = b->At;
        row->Die = b->Die;
        row->Instance = b->Instance;
        row->Bases = b->Bases;
        row->Harvest = b->Harvest;
    }
    result = NagiInventoryReportPack(&input, capture->Report, sizeof(capture->Report), &written);
    if (result != NAGI_REPORT_OK) {
        ExFreePoolWithTag(capture, BC250_TAG);
        return Refuse(Device, STATUS_CANNOT_MAKE, "inventory report pack error %u", (unsigned)result);
    }
    status = GuardKeepBinary("inventory", "start", capture->Report, written, NULL, 0);
    ExFreePoolWithTag(capture, BC250_TAG);
    if (status != STATUS_SUCCESS) return Refuse(Device, STATUS_CANNOT_MAKE, "inventory report write failed (0x%08X)", status);
    if (!AccessInventorySaved(Attempt)) return Refuse(Device, STATUS_CANNOT_MAKE, "inventory recording changed");
    GuardLog("inventory: saved %u bytes, attempt %llu, recorded %u, planned stop", written, input.Attempt, input.Recorded);
    GuardStartDetail(Device, L"inventory saved, attempt %llu, planned stop", input.Attempt);
    return STATUS_REQUEST_ABORTED;
}
#endif

NTSTATUS InventoryAdmit(_Inout_ BC250_DEVICE* Device)
{
    BC250_IP_TABLE* table;
    ULONG size;
    NTSTATUS status;

#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    const BOOLEAN capture = Device->Profile->InventoryOnly != 0;
    const ULONGLONG attempt = capture ? AccessAttempt() : 0;
    if (capture && !attempt) return Refuse(Device, STATUS_CANNOT_MAKE, "inventory needs an access recording");
    if (capture && (Device->Profile->InventoryOnly != 1 || Device->Profile->Inventory != BC250_INVENTORY_TABLE))
        return Refuse(Device, STATUS_CANNOT_MAKE, "invalid inventory-only profile");
#endif
    if (Device->Profile->Inventory == BC250_INVENTORY_FIXED) {
        GuardLog("inventory: %s has the versions of its row, and no IP table is read", Device->Profile->ChipName);
        return STATUS_SUCCESS;
    }
    if (GuardReadSetting(L"EnableMmio", 0) != 1) {
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
        if (capture) return Refuse(Device, STATUS_CANNOT_MAKE, "inventory needs register access");
#endif
        return STATUS_SUCCESS;     // this start uses no register at all
    }
    table = (BC250_IP_TABLE*)ExAllocatePool2(POOL_FLAG_PAGED, sizeof(*table), BC250_TAG);
    if (table == NULL) return Refuse(Device, STATUS_INSUFFICIENT_RESOURCES, "no memory for the IP table");
    status = ReadTable(Device, (ULONG*)table->Image, &size);
    if (!NT_SUCCESS(status)) {
        NTSTATUS reason = status;
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
        // A callback can return either reserved status. Only a report can own it.
        if (capture && (status == STATUS_REQUEST_ABORTED || status == STATUS_CANNOT_MAKE))
            reason = STATUS_DEVICE_DATA_ERROR;
#endif
        status = Refuse(Device, reason, "the IP table was not read (0x%08X), video memory 0x%X MiB", status, size);
    } else switch (Bc250IpTableCheck(table)) {
    case BC250_IP_GOOD:
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
        if (Bc250StartProcedureOf(Device->Profile) == BC250_PROCEDURE_GC_11_0_1) {
            status = PhoenixKmdCaptureInventory(Device, table, size);
            break;
        }
#endif
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
        if (capture) {
            status = Capture(Device, &Device->PciIdentity, table, size, attempt);
#ifdef AMDGPU_WDDM_PHOENIX_KMD
            if (status == STATUS_REQUEST_ABORTED && PhoenixKmdIsTargetProfile(Device)) {
                status = PhoenixKmdCaptureInventory(Device, table, size);
            }
#endif
            break;
        }
#endif
        status = Compare(Device, table);
        break;
    case BC250_IP_MISSING:
        status = Refuse(Device, STATUS_NOT_FOUND, "no IP table near the end of 0x%X MiB of video memory, 0x%08X is there", size,
                        *(const ULONG*)table->Image);
        break;
    case BC250_IP_DAMAGED:
    default:
        status = Refuse(Device, STATUS_DATA_ERROR, "the IP table is damaged: %s", table->Fault);
        break;
    }
    if (NT_SUCCESS(status))
        GuardLog("inventory: 0x%X MiB of video memory, %u blocks in the IP table of version %u, the %u of this driver agree",
                 size, table->Count, table->Version, (ULONG)RTL_NUMBER_OF(g_Known));
    ExFreePoolWithTag(table, BC250_TAG);
    return status;
}
