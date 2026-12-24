/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// VRAM access for the bring-up (ADR 0007, experiment E08). On this APU "VRAM" is a carve-out of system DRAM
// that the firmware hides from the OS; amdgpu reaches it by system physical address (GCMC_VM_FB_OFFSET << 24)
// and so do we. BAR0 shows the first part of the same memory and is the independent second way in.
//
//   <service key>\Parameters
//     EnableVram       REG_DWORD  1 = identify the carve-out at start and allow VRAM_READ. Needs EnableMmio. Default 0.
//     EnableVramWrite  REG_DWORD  1 = also allow VRAM_WRITE, inside the test window only. Default 0.
//
// Nothing is kept mapped: every access maps one page and unmaps it again. The display path never calls in here.
#include "bc250kmd.h"
#include "bc250kmd_escape.h"
#include "memory_limits.h"
#include "regs.generated.h"
#include "lab_gate.h"          // BD-167: Access()/VramEscape() below are the lab-only VRAM read/write escape

#define PCI_BAR0_OFFSET 0x10
// The only place VRAM_WRITE accepts: one page, 240 MB into VRAM. Inside BAR0's 256 MB, so both paths see it,
// and far above the firmware's framebuffer at the bottom of VRAM (checked again at run time).
#define BC250_VRAM_TEST_OFFSET 0x0F000000ull
#define BC250_VRAM_TEST_LENGTH 0x1000ull
// Reads are accepted where BAR0 can confirm them, and in the top 2 MB where amdgpu keeps its GART table on
// this unit (E03) and where M4 will put ours. The rest stays untouched until somebody needs it.
#define BC250_VRAM_TOP_WINDOW BC250_VRAM_GART_BELOW     // the number itself is in the reservation table, bc250kmd.h

static BOOLEAN Overlaps(ULONGLONG StartA, ULONGLONG LengthA, ULONGLONG StartB, ULONGLONG LengthB)
{
    return StartA < StartB + LengthB && StartB < StartA + LengthA;
}

// BAR0 by PCI config space, confirmed by a memory resource at that address in PnP's translated list.
static NTSTATUS FindBar0(_In_ BC250_DEVICE* Device, _Out_ PHYSICAL_ADDRESS* Start, _Out_ ULONGLONG* Length)
{
    ULONG bar[2] = { 0, 0 }, read = 0;
    PCM_RESOURCE_LIST list = Device->DeviceInfo.TranslatedResourceList;
    ULONGLONG address;
    NTSTATUS status;
    ULONG i, j;

    Start->QuadPart = 0;
    *Length = 0;
    status = Device->Dxgk.DxgkCbReadDeviceSpace(Device->Dxgk.DeviceHandle, DXGK_WHICHSPACE_CONFIG, bar, PCI_BAR0_OFFSET,
                                                sizeof(bar), &read);
    if (!NT_SUCCESS(status) || read != sizeof(bar)) return NT_SUCCESS(status) ? STATUS_DEVICE_DATA_ERROR : status;
    if ((bar[0] & 1) != 0 || (bar[0] & 6) != 4) return STATUS_DEVICE_CONFIGURATION_ERROR;      // not a 64-bit memory BAR
    address = ((ULONGLONG)bar[1] << 32) | (bar[0] & ~0xFul);
    if (address == 0 || list == NULL) return STATUS_DEVICE_CONFIGURATION_ERROR;

    for (i = 0; i < list->Count; i++)
    {
        PCM_PARTIAL_RESOURCE_LIST partial = &list->List[i].PartialResourceList;
        for (j = 0; j < partial->Count; j++)
        {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &partial->PartialDescriptors[j];
            if (d->Type == CmResourceTypeMemory && (ULONGLONG)d->u.Memory.Start.QuadPart == address &&
                d->u.Memory.Length >= PAGE_SIZE && (d->u.Memory.Length & (PAGE_SIZE - 1)) == 0)
            {
                *Start = d->u.Memory.Start;
                *Length = d->u.Memory.Length;
                return STATUS_SUCCESS;
            }
        }
    }
    return STATUS_DEVICE_CONFIGURATION_ERROR;
}

// A wrong carve-out address would make VRAM_WRITE a write into somebody's RAM. The OS knows what it owns.
static BOOLEAN IsOutsideOsMemory(ULONGLONG Start, ULONGLONG Length)
{
    PPHYSICAL_MEMORY_RANGE ranges = MmGetPhysicalMemoryRanges();
    BOOLEAN outside = TRUE;
    ULONG i;

    if (ranges == NULL) return FALSE;
    for (i = 0; ranges[i].BaseAddress.QuadPart != 0 || ranges[i].NumberOfBytes.QuadPart != 0; i++)
    {
        if (Overlaps(Start, Length, (ULONGLONG)ranges[i].BaseAddress.QuadPart, (ULONGLONG)ranges[i].NumberOfBytes.QuadPart))
            outside = FALSE;
    }
    ExFreePool(ranges);
    return outside;
}

NTSTATUS VramStart(_Inout_ BC250_DEVICE* Device)
{
    ULONG offset = 0, base = 0, top = 0, memsize = 0;
    ULONGLONG length = 0, physBase = 0, mcBase = 0;
    NTSTATUS status;

    Device->VramEnabled = FALSE;
    Device->VramWriteEnabled = FALSE;
    Device->VramPhysical.QuadPart = 0;
    Device->VramLength = 0;
    Device->VramTopReserved = 0;
    InterlockedExchange64(&Device->UmaActiveBytes, 0);
    Device->VramMcBase = 0;
    Device->Bar0Physical.QuadPart = 0;
    Device->Bar0Length = 0;
    if (GuardReadSetting(L"EnableVram", 0) != 1 || Device->Mmio == NULL) return STATUS_SUCCESS;
    if (!Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile))
    {
        GuardLog("vram: Cyan Skillfish probe skipped on non-GC10.1.3 profile");
        return STATUS_SUCCESS;
    }

    status = MmioRead(Device, BC250_REG_GC_GCMC_VM_FB_OFFSET, &offset);
    if (NT_SUCCESS(status)) status = MmioRead(Device, BC250_REG_GC_GCMC_VM_FB_LOCATION_BASE, &base);
    if (NT_SUCCESS(status)) status = MmioRead(Device, BC250_REG_GC_GCMC_VM_FB_LOCATION_TOP, &top);
    if (NT_SUCCESS(status)) status = MmioRead(Device, BC250_REG_NBIO_RCC_DEV0_EPF0_RCC_CONFIG_MEMSIZE, &memsize);
    if (!NT_SUCCESS(status))
    {
        GuardLog("vram: location registers not readable (0x%08X)", status);
        return STATUS_SUCCESS;
    }
    // Same arithmetic as gfxhub_v2_0_get_fb_location / get_mc_fb_offset and gmc_v10_0_mc_init: units of 16 MB,
    // bounded by the 44-bit hardware GMC physical address format (memory_limits.h).
    if (!Bc250VramRangeValid(offset, base, top, &length, &physBase, &mcBase))
    {
        GuardLog("vram: implausible location: offset 0x%X base 0x%X top 0x%X", offset, base, top);
        return STATUS_SUCCESS;
    }
    // The shim uses NBIO MEMSIZE for GTT/PSP placement. Publish no VRAM unless
    // that independently read size agrees with the complete GC framebuffer range.
    if (length != ((ULONGLONG)memsize << 20))
    {
        GuardLog("vram: GC length 0x%llX disagrees with NBIO MEMSIZE %u MiB", length, memsize);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (!IsOutsideOsMemory(physBase, length))
    {
        GuardLog("vram: 0x%llX + 0x%llX overlaps memory the OS owns, staying away", physBase, length);
        return STATUS_SUCCESS;
    }
    status = FindBar0(Device, &Device->Bar0Physical, &Device->Bar0Length);
    if (!NT_SUCCESS(status)) GuardLog("vram: BAR0 not identified (0x%08X), physical path only", status);

    Device->VramPhysical.QuadPart = (LONGLONG)physBase;
    Device->VramLength = length;
    // VramStart is the single writer of VramTopReserved for this start (cleared in VramStop / Bc250StopDevice).
    Device->VramTopReserved = BC250_VRAM_TOP_RESERVED;
    InterlockedExchange64(&Device->UmaActiveBytes, (LONG64)length);
    Device->VramMcBase = mcBase;
    Device->VramEnabled = TRUE;
    Device->VramWriteEnabled = (GuardReadSetting(L"EnableVramWrite", 0) == 1);
    GuardLog("vram: 0x%llX + 0x%llX, MC 0x%llX, BAR0 0x%llX + 0x%llX, writes %s", Device->VramPhysical.QuadPart, length,
             Device->VramMcBase, Device->Bar0Physical.QuadPart, Device->Bar0Length, Device->VramWriteEnabled ? "allowed" : "off");
    return STATUS_SUCCESS;
}

void VramStop(_Inout_ BC250_DEVICE* Device)
{
    InterlockedExchange64(&Device->UmaActiveBytes, 0);
    Device->VramEnabled = FALSE;
    Device->VramWriteEnabled = FALSE;
    Device->VramTopReserved = 0;
}

// Where in VRAM the firmware's framebuffer is, if its address is inside one of the two views we know. Not static:
// wddm.c carves M7's memory segment clear of it, and that has to be the same answer as this file's.
BOOLEAN VramFramebufferOffset(_In_ const BC250_DEVICE* Device, _Out_ ULONGLONG* Offset)
{
    ULONGLONG fb = (ULONGLONG)Device->Post.PhysicAddress.QuadPart;
    ULONGLONG vram = (ULONGLONG)Device->VramPhysical.QuadPart, bar = (ULONGLONG)Device->Bar0Physical.QuadPart;

    *Offset = 0;
    // BD-341: no firmware display, so no POST address. The range that the firmware can still scan out of is at the
    // bottom of VRAM, where amdgpu_gmc_get_vbios_allocations reserves it (VramFramebufferExtent gives its size).
    if (Device->DisplayStart == BC250_DISPLAY_START_NO_POST) return TRUE;
    if (fb >= vram && fb < vram + Device->VramLength) { *Offset = fb - vram; return TRUE; }
    if (Device->Bar0Length != 0 && fb >= bar && fb < bar + Device->Bar0Length) { *Offset = fb - bar; return TRUE; }
    return FALSE;
}

BOOLEAN VramFramebufferExtent(_In_ const BC250_DEVICE* Device, _Out_ ULONGLONG* Offset, _Out_ ULONGLONG* Bytes)
{
    *Bytes = 0;
    if (!VramFramebufferOffset(Device, Offset)) return FALSE;
    if (Device->DisplayStart == BC250_DISPLAY_START_NO_POST) {
        // amdgpu's size (ModesetReadColdPipe): the VGA allocation when the VGA engine scans out, else the HUBP0
        // viewport height times the pitch, also of a pipe that is off. None when it would leave less than 8 MiB.
        ULONGLONG reserve = Device->ColdScanoutBytes;
        if (reserve > Device->VramLength || Device->VramLength - reserve < BC250_DISPLAY_START_MIN_FREE) reserve = 0;
        *Bytes = reserve;
        return TRUE;
    }
    *Bytes = (ULONGLONG)Device->Post.Pitch * Device->Post.Height;
    return *Bytes != 0;
}

// Whether the firmware range ends at or below the window of TopBytes at the end of VRAM. Every user of the top of
// VRAM asks here: the GART window (gart.c), the PSP window (psp.c), the GPU memory pool (gpumem.c) and the start
// (pnp.c, BD-341). So all of them see the same range, also the cold scan-out reserve of a start without a firmware
// display. For an inherited display the range is Post.Pitch * Post.Height, which is FramebufferLength from the
// framebuffer map to the stop, so those users keep the answer that they had before.
NTSTATUS VramFirmwareRangeBelowTop(_In_ const BC250_DEVICE* Device, ULONGLONG TopBytes)
{
    ULONGLONG offset, bytes, limit;

    if (!VramFramebufferExtent(Device, &offset, &bytes)) return STATUS_DEVICE_CONFIGURATION_ERROR;
    if (TopBytes > Device->VramLength) return STATUS_CONFLICTING_ADDRESSES;
    limit = Device->VramLength - TopBytes;
    if (offset > limit || bytes > limit - offset) return STATUS_CONFLICTING_ADDRESSES;
    return STATUS_SUCCESS;
}

// Match the existing POST mapping at physical-page granularity. Equal VRAM
// offsets in BAR0 and the carve-out are not equal CPU physical addresses.
// PnP serialization must retain Device->Framebuffer throughout the caller.
// This resolves POST aliases only; OS-owned VidMm cache policy remains separate.
ULONG VramMappingProtection(_In_ const BC250_DEVICE* Device, ULONGLONG Physical, SIZE_T Length, ULONG Access)
{
    ULONGLONG post=(ULONGLONG)Device->Post.PhysicAddress.QuadPart;
    ULONGLONG last,postLast;
    if (Length==0 || (ULONGLONG)(Length-1)>MAXULONGLONG-Physical) return 0;
    if (Device->Framebuffer==NULL || Device->FramebufferLength==0) return Access|PAGE_NOCACHE;
    if ((ULONGLONG)(Device->FramebufferLength-1)>MAXULONGLONG-post) return 0;
    last=(Physical+Length-1)>>PAGE_SHIFT;
    postLast=(post+Device->FramebufferLength-1)>>PAGE_SHIFT;
    if ((Physical>>PAGE_SHIFT)<=postLast && (post>>PAGE_SHIFT)<=last) {
        // Do not extend this cache choice onto unrelated physical pages.
        // Callers spanning ownership domains must split their mapping.
        if ((Physical>>PAGE_SHIFT)<(post>>PAGE_SHIFT) || last>postLast) return 0;
        if (Device->FramebufferCacheProtect!=PAGE_NOCACHE &&
            Device->FramebufferCacheProtect!=PAGE_WRITECOMBINE) return 0;
        return Access|Device->FramebufferCacheProtect;
    }
    return Access|PAGE_NOCACHE;
}

// Surface callers retain their existing bounds and lifetime checks. Reject an
// unresolved cache domain before invoking the OS mapper with invalid protection.
PVOID VramMapCpuRange(_In_ const BC250_DEVICE* Device, PHYSICAL_ADDRESS Physical,
                      SIZE_T Length, ULONG Access)
{
    ULONG protection;
    if (Access!=PAGE_READONLY && Access!=PAGE_READWRITE) return NULL;
    protection=VramMappingProtection(Device,(ULONGLONG)Physical.QuadPart,Length,Access);
    if (protection==0) return NULL;
    return MmMapIoSpaceEx(Physical,Length,protection);
}

// BD-167: the raw VRAM read/write-any-offset primitive. It reads and writes the carve-out at a caller-supplied
// offset, so it is the memory read-anything finding (K1) and is compiled only into the lab flavour. The WDDM
// mapping path (VramStart, VramMapCpuRange, VramMappingProtection) above is separate and stays in every build.
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
static NTSTATUS Access(_In_ const BC250_DEVICE* Device, ULONG Path, ULONGLONG Offset, BOOLEAN Write, _Inout_ ULONG* Value)
{
    PHYSICAL_ADDRESS page;
    ULONGLONG fbOffset;
    ULONG index, protection;
    volatile ULONG* map;

    if (!Device->VramEnabled || (Write && !Device->VramWriteEnabled)) return STATUS_DEVICE_NOT_READY;
    if ((Offset & 3) != 0 || Offset >= Device->VramLength) return STATUS_INVALID_PARAMETER;
    if (Path == BC250_VRAM_PATH_BAR0)
    {
        if (Offset >= Device->Bar0Length) return STATUS_INVALID_PARAMETER;
        page.QuadPart = Device->Bar0Physical.QuadPart + (LONGLONG)Offset;
    }
    else if (Path == BC250_VRAM_PATH_PHYSICAL)
    {
        page.QuadPart = Device->VramPhysical.QuadPart + (LONGLONG)Offset;
    }
    else return STATUS_INVALID_PARAMETER;

    if (Write)
    {
        // Under the full table the test window belongs to VidMm's segment like everything else between the
        // framebuffer and the reserved tail: a test write there would land in somebody's allocation.
        if (Device->FullWddm) return STATUS_ACCESS_DENIED;
        if (Offset < BC250_VRAM_TEST_OFFSET || Offset >= BC250_VRAM_TEST_OFFSET + BC250_VRAM_TEST_LENGTH) return STATUS_ACCESS_DENIED;
        if (!VramFramebufferOffset(Device, &fbOffset) ||
            Overlaps(fbOffset, Device->FramebufferLength, BC250_VRAM_TEST_OFFSET, BC250_VRAM_TEST_LENGTH)) return STATUS_ACCESS_DENIED;
    }
    else if (!Device->FullWddm && Offset >= Device->Bar0Length && Offset < Device->VramLength - BC250_VRAM_TOP_WINDOW)
    {
        // "Until somebody needs it" has come for the full table: VidMm puts process page tables at the top of its
        // segment, 8 GB above BAR0's reach, and E18's witness reads them by physical address. Reads only.
        return STATUS_ACCESS_DENIED;
    }

    index = (ULONG)((ULONGLONG)page.QuadPart & (PAGE_SIZE - 1)) / 4;     // from the address, not from the VRAM offset
    page.QuadPart &= ~(LONGLONG)(PAGE_SIZE - 1);
    protection=VramMappingProtection(Device,(ULONGLONG)page.QuadPart,PAGE_SIZE,PAGE_READWRITE);
    if (protection==0) return STATUS_INVALID_PARAMETER;
    map = (volatile ULONG*)MmMapIoSpaceEx(page, PAGE_SIZE, protection);
    if (map == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    if (Write) WRITE_REGISTER_ULONG((PULONG)&map[index], *Value);
    *Value = READ_REGISTER_ULONG((PULONG)&map[index]);
    MmUnmapIoSpace((PVOID)map, PAGE_SIZE);
    return STATUS_SUCCESS;
}

// The caller (display.c) has checked the size, the magic and that the caller is an administrator.
void VramEscape(_In_ const BC250_DEVICE* Device, _Inout_ BC250_ESCAPE_MEMORY* Data)
{
    NTSTATUS status = STATUS_SUCCESS;

    Data->Version = BC250_KMD_VERSION;
    Data->Flags = (Device->Mmio != NULL ? BC250_ESCAPE_FLAG_MMIO_MAPPED : 0) | (Device->MmioWriteEnabled ? BC250_ESCAPE_FLAG_MMIO_WRITE : 0) |
                  (Device->VramEnabled ? BC250_ESCAPE_FLAG_VRAM : 0) | (Device->VramWriteEnabled ? BC250_ESCAPE_FLAG_VRAM_WRITE : 0);
    Data->FramebufferPhysical = (unsigned long long)Device->Post.PhysicAddress.QuadPart;
    Data->FramebufferLength = Device->FramebufferLength;
    Data->Bar0Physical = (unsigned long long)Device->Bar0Physical.QuadPart;
    Data->Bar0Length = Device->Bar0Length;
    Data->VramPhysical = (unsigned long long)Device->VramPhysical.QuadPart;
    Data->VramLength = Device->VramLength;
    Data->VramMcBase = Device->VramMcBase;
    Data->TestOffset = BC250_VRAM_TEST_OFFSET;
    Data->TestLength = BC250_VRAM_TEST_LENGTH;

    if (Data->Command != BC250_ESCAPE_GET_MEMORY)
    {
        ULONG value = Data->Value;
        BOOLEAN write = (Data->Command == BC250_ESCAPE_VRAM_WRITE);

        status = Access(Device, Data->Path, Data->Offset, write, &value);
        if (write) GuardLog("escape: vram write path %u offset 0x%llX = 0x%08X -> 0x%08X", Data->Path, Data->Offset, Data->Value, status);
        Data->Value = NT_SUCCESS(status) ? value : 0;
    }
    Data->NtStatus = (unsigned long)status;
    Data->Status = NT_SUCCESS(status) ? BC250_ESCAPE_STATUS_DONE : BC250_ESCAPE_STATUS_REFUSED;
}
#endif /* AMDGPU_WDDM_LAB_FLAVOUR */
