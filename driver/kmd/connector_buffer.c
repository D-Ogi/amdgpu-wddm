/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Reserve a linear handoff surface before QUERYSEGMENT. The surface remains in
// the carved-out VRAM after unmapping: Basic Display can adopt it on driver stop.
#include "bc250kmd.h"

#define CONNECTOR_BUFFER_MIN_BYTES (4096ull * 2160ull * 4ull)
#define CONNECTOR_BUFFER_MID_BYTES (64ull << 20)
#define CONNECTOR_BUFFER_LARGE_BYTES (128ull << 20)
#define CONNECTOR_BUFFER_LARGE_VRAM_MIN (2ull << 30)

// Choose the linear handoff reservation size for the active VRAM carve-out.
// VramMapCpuRange maps system-DRAM carve-out physical addresses directly (independent of BAR0).
// - >= 2 GiB VRAM with >= 128 MiB free: 128 MiB (fits up to 7680x4320x4 = 126.56 MiB).
// - >= 64 MiB free (e.g. 0.5 GiB / 1 GiB carve-out): 64 MiB (fits 5120x2160, 5120x2880, 7680x2160).
// - Tighter ranges fall back to 4096x2160x4 (33.75 MiB), failing STATUS_NO_MEMORY below that floor.
static ULONGLONG ConnectorBufferTargetBytes(ULONGLONG VramLength, ULONGLONG AvailBytes)
{
    if (VramLength >= CONNECTOR_BUFFER_LARGE_VRAM_MIN &&
        AvailBytes >= CONNECTOR_BUFFER_LARGE_BYTES)
        return CONNECTOR_BUFFER_LARGE_BYTES;
    if (AvailBytes >= CONNECTOR_BUFFER_MID_BYTES)
        return CONNECTOR_BUFFER_MID_BYTES;
    if (AvailBytes >= CONNECTOR_BUFFER_MIN_BYTES)
        return CONNECTOR_BUFFER_MIN_BYTES;
    return 0ull;
}

NTSTATUS ConnectorBufferPrepare(BC250_DEVICE* Device)
{
    const ULONGLONG topReserved = Bc250ResolveVramTopReserved(Device->VramTopReserved, BC250_VRAM_TOP_RESERVED);
    ULONGLONG offset, bytes, end, limit, targetBytes;
    PHYSICAL_ADDRESS physical;
    if (Device->DisplayReservationEnd || Device->RuntimeFramebuffer)
        return STATUS_INVALID_DEVICE_STATE;
    if (!WddmFullTableSelected() || !Device->DcnWriteEnabled || !Device->VramEnabled ||
        !Device->VramWriteEnabled || !VramFramebufferOffset(Device,&offset) ||
        Device->VramLength<=topReserved) return STATUS_NOT_SUPPORTED;
    limit=Device->VramLength-topReserved;
    // BD-341: without a firmware display the range is what the firmware can still scan out of at the bottom of VRAM.
    if (!VramFramebufferExtent(Device,&offset,&bytes) || offset>limit || bytes>limit-offset)
        return STATUS_INVALID_PARAMETER;
    end=offset+bytes;
    if (end>MAXULONGLONG-65535ull) return STATUS_INVALID_PARAMETER;
    offset=(end+65535ull)&~65535ull;
    if (offset>limit) return STATUS_NO_MEMORY;
    targetBytes=ConnectorBufferTargetBytes(Device->VramLength,limit-offset);
    if (!targetBytes) return STATUS_NO_MEMORY;
    // PHYSICAL_ADDRESS is signed. Check the entire half-open mapping range
    // before either the unsigned-to-signed conversion or the physical addition.
    if (Device->VramPhysical.QuadPart<0 ||
        offset>(ULONGLONG)MAXLONGLONG-(ULONGLONG)Device->VramPhysical.QuadPart ||
        targetBytes>(ULONGLONG)MAXLONGLONG-
            (ULONGLONG)Device->VramPhysical.QuadPart-offset) return STATUS_INVALID_PARAMETER;
    physical.QuadPart=Device->VramPhysical.QuadPart+(LONGLONG)offset;
    Device->RuntimeFramebuffer=VramMapCpuRange(Device,physical,
        (SIZE_T)targetBytes,PAGE_READWRITE);
    if (!Device->RuntimeFramebuffer) return STATUS_INSUFFICIENT_RESOURCES;
    Device->RuntimeFramebufferPhysical=physical;
    Device->RuntimeFramebufferLength=(SIZE_T)targetBytes;
    Device->DisplayReservationEnd=offset+targetBytes;
    RtlZeroMemory(Device->RuntimeFramebuffer,Device->RuntimeFramebufferLength);
    KeMemoryBarrier();
    GuardLog("connector: reserved linear handoff %llu bytes before the application segment",
        targetBytes);
    return STATUS_SUCCESS;
}

void ConnectorBufferRelease(BC250_DEVICE* Device)
{
    // The hardware pointer's surfaces lie after this buffer in the same reservation (dcn_cursor.c).
    DcnCursorRelease(Device);
    if (Device->RuntimeFramebuffer) {
        MmUnmapIoSpace(Device->RuntimeFramebuffer,Device->RuntimeFramebufferLength);
        Device->RuntimeFramebuffer=NULL;
    }
    // Keep RuntimePost for StopDeviceAndReleasePostDisplayOwnership's reply.
    // A new StartDevice resets this reservation before its first query.
}
