/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Firmware loading through the PSP (milestone M5 first part, ADR 0002 and 0007). The register work is AMD's own
// psp_v11_0_8.c, unmodified; the command path is driver/shim/bc250_psp.c, which follows amdgpu_psp.c and which a
// host test runs against amdgpu's recorded PSP traffic of unit A (driver/shim/test/replay_psp.c). This file is the
// memory, the firmware files and the command around it.
//
//   <service key>\Parameters
//     EnablePsp   REG_DWORD  1 = allow the PSP command. Needs EnableMmio, EnableVram and EnableGart. Default 0.
//
// Three operations, one escape (BC250_ESCAPE_RUN_PSP):
//   PLAN     read the firmware files, lay the images out, run the ring create against the real registers without
//            executing a write. Returns the register writes and the eleven commands that LOAD would issue.
//            Touches no VRAM and writes no register.
//   LOAD     needs the GART sequence enabled (amdgpu's order: GART, then PSP). Stage the images in VRAM, create the
//            PSP's kernel-mode ring, SETUP_TMR, ten LOAD_IP_FW. Stops at the first command the PSP does not accept.
//   UNLOAD   DESTROY_TMR and ring stop, what amdgpu does in psp_hw_fini(). Also done by the driver itself when the
//            device stops.
//
// Memory, all in the top 8 MB of VRAM, which Windows does not know exists (the carve-out is reserved in the
// firmware's memory map, facts M31), reached by physical address (facts M32), below the last 64 KB:
//   end - 8 MB    TMR, 4 MB      MC 0xF5FF800000 on unit A: where amdgpu had it
//   end - 4 MB    staging, 2 MB  the ten images, each on a page boundary (amdgpu: a GTT buffer, or VRAM with
//                                amdgpu.debug's use_vram_fw_buf; GART-mapped staging comes with the first ring)
//   end - 2 MB    GART table and scratch page (gart.c)
//   end - 0x19000 PSP ring, 4 KB MC 0xF5FFFE7000 on unit A: where amdgpu had it, so C2PMSG_69/70 equal the trace
//   end - 0x18000 command buffer, end - 0x17000 fence page
//
// Registers only through g_MmioPspAllow, generated from amdgpu's own trace of this step: the five PSP mailbox
// registers it used.
#include "bc250kmd.h"
#include "bc250kmd_escape.h"
#include "bc250_gmc.h"
#include "bc250_psp.h"
#include "lab_gate.h"          // BD-167: PspEscape() is the lab-only user entry to the PSP diagnostic
#include "firmware_metadata.h"

#define BC250_PSP_TAG 'pS2B'
#define BC250_PSP_TOP_WINDOW     BC250_VRAM_PSP_BELOW       // the numbers themselves are in the reservation
#define BC250_PSP_TMR_BELOW      BC250_VRAM_PSP_BELOW       // table, bc250kmd.h
#define BC250_PSP_STAGING_BELOW  0x400000ull
#define BC250_PSP_STAGING_LENGTH 0x200000ul
#define BC250_PSP_PAGES_BELOW    0x19000ull         // ring, command buffer, fence: three pages
#define BC250_PSP_PAGES_LENGTH   0x3000ul
#define BC250_PSP_MAX_FILE       0x100000ul         // the largest file is 268592 bytes
// Only the immutable files of this image's signed Driver Store package. The OS
// returns a kernel handle in DriverEntry (a system thread, PASSIVE_LEVEL); no
// caller path, drive letter, registry override or legacy fallback is accepted.
static HANDLE g_FirmwareDirectory;

NTSTATUS PspDriverInit(_In_ PDRIVER_OBJECT DriverObject)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !PsIsSystemThread(PsGetCurrentThread()))
        return STATUS_INVALID_DEVICE_STATE;
    return IoGetDriverDirectory(DriverObject, DriverDirectoryImage, 0, &g_FirmwareDirectory);
}

void PspDriverCleanup(void)
{
    if (g_FirmwareDirectory != NULL) {
        ZwClose(g_FirmwareDirectory);
        g_FirmwareDirectory = NULL;
    }
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
HANDLE PspFirmwareDirectory(void)
{
    return g_FirmwareDirectory;
}
#endif

typedef struct _BC250_PSP {
    BC250_SEQUENCE Sequence;
    struct bc250_psp Context;
    PUCHAR Pages;                   // mapping of ring, command buffer and fence, kept from LOAD to UNLOAD
    BOOLEAN RingUp;                 // the PSP has been told about our ring
    BOOLEAN TmrUp;                  // the PSP has been told about our TMR
    BOOLEAN Loaded;                 // all commands of a LOAD were accepted, and no unload since
    BOOLEAN PowerSuspended;         // retained power transaction, distinct from final owner destruction
    struct _BC250_PSP_FIRMWARE* Retained; // exact nonpaged prepared images, held through D1-D3
    struct bc250_umd_firmware Firmware; // metadata from those exact staged file buffers
    ULONG CommandCount;             // internal command list (>16); escape mirrors first BC250_PSP_MAX_COMMANDS
    BC250_ESCAPE_PSP_COMMAND Commands[32];
} BC250_PSP;

typedef struct _BC250_PSP_FILES {
    PUCHAR Data[BC250_FILE_COUNT];
    ULONG Size[BC250_FILE_COUNT];
} BC250_PSP_FILES;

typedef struct _BC250_PSP_FIRMWARE {
    volatile LONG References;
    BC250_PSP_FILES Files;
    BC250_DEVICE* Owner;
    ULONGLONG VramMcBase,VramLength;
} BC250_PSP_FIRMWARE;

// ---- firmware files, PASSIVE_LEVEL, before any lock is taken ------------------------------------------------------

static void FreeFiles(_Inout_ BC250_PSP_FILES* Files)
{
    ULONG i;

    for (i = 0; i < BC250_FILE_COUNT; i++)
    {
        if (Files->Data[i] != NULL) ExFreePoolWithTag(Files->Data[i], BC250_PSP_TAG);
        Files->Data[i] = NULL;
    }
}

static NTSTATUS ReadOneFile(enum bc250_fw_file Index, _Outptr_ PUCHAR* Data, _Out_ ULONG* Size)
{
    WCHAR path[64];
    const char* name;
    UNICODE_STRING unicode;
    OBJECT_ATTRIBUTES attributes;
    IO_STATUS_BLOCK io;
    FILE_STANDARD_INFORMATION info = {0};
    FILE_ATTRIBUTE_TAG_INFORMATION tag;
    HANDLE file = NULL;
    PUCHAR buffer = NULL;
    NTSTATUS status;
    ULONG i;

    *Data = NULL;
    *Size = 0;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || g_FirmwareDirectory == NULL)
        return STATUS_INVALID_DEVICE_STATE;
    if ((ULONG)Index >= BC250_FILE_COUNT) return STATUS_INVALID_PARAMETER;
    name = bc250_fw_file_name(Index);  // Fixed compiled-in table, not user input.
    for (i = 0; name[i] != 0; i++) {
        if (i + 1 >= RTL_NUMBER_OF(path) || name[i] == '/' || name[i] == '\\' || name[i] == ':')
            return STATUS_OBJECT_NAME_INVALID;
        path[i] = (WCHAR)name[i];
    }
    path[i] = 0;
    RtlInitUnicodeString(&unicode, path);
    InitializeObjectAttributes(&attributes, &unicode, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE,
                               g_FirmwareDirectory, NULL);

    // FileAttributeTagInformation requires FILE_READ_ATTRIBUTES (WDK contract).
    status = ZwCreateFile(&file, FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE, &attributes, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                          FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_OPEN_REPARSE_POINT, NULL, 0);
    if (!NT_SUCCESS(status)) return status;
    status = ZwQueryInformationFile(file, &io, &tag, sizeof(tag), FileAttributeTagInformation);
    if (NT_SUCCESS(status) && (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) status = STATUS_REPARSE_POINT_ENCOUNTERED;
    if (NT_SUCCESS(status)) status = ZwQueryInformationFile(file, &io, &info, sizeof(info), FileStandardInformation);
    if (NT_SUCCESS(status) && (info.EndOfFile.QuadPart <= 0 || info.EndOfFile.QuadPart > BC250_PSP_MAX_FILE)) status = STATUS_FILE_TOO_LARGE;
    if (NT_SUCCESS(status))
    {
        buffer = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, (SIZE_T)info.EndOfFile.QuadPart, BC250_PSP_TAG);
        if (buffer == NULL) status = STATUS_INSUFFICIENT_RESOURCES;
    }
    if (NT_SUCCESS(status))
    {
        status = ZwReadFile(file, NULL, NULL, NULL, &io, buffer, (ULONG)info.EndOfFile.QuadPart, NULL, NULL);
        if (NT_SUCCESS(status) && io.Information != (ULONG_PTR)info.EndOfFile.QuadPart) status = STATUS_END_OF_FILE;
    }
    ZwClose(file);
    if (!NT_SUCCESS(status))
    {
        if (buffer != NULL) ExFreePoolWithTag(buffer, BC250_PSP_TAG);
        return status;
    }
    *Data = buffer;
    *Size = (ULONG)info.EndOfFile.QuadPart;
    return STATUS_SUCCESS;
}

static NTSTATUS ReadFiles(_Out_ BC250_PSP_FILES* Files, _Out_ ULONG* FailedFile)
{
    ULONG i;
    NTSTATUS status;

    RtlZeroMemory(Files, sizeof(*Files));
    *FailedFile = 0;
    for (i = 0; i < BC250_FILE_COUNT; i++)
    {
        status = ReadOneFile((enum bc250_fw_file)i, &Files->Data[i], &Files->Size[i]);
        if (!NT_SUCCESS(status))
        {
            GuardLog("psp: firmware file %s: 0x%08X", bc250_fw_file_name((enum bc250_fw_file)i), status);
            *FailedFile = i;
            FreeFiles(Files);
            return status;
        }
    }
    return STATUS_SUCCESS;
}

// ---- memory -----------------------------------------------------------------------------------------------------------

static PUCHAR MapVram(_In_ const BC250_DEVICE* Device, ULONGLONG BelowEnd, SIZE_T Length)
{
    PHYSICAL_ADDRESS address;

    address.QuadPart = Device->VramPhysical.QuadPart + (LONGLONG)(Device->VramLength - BelowEnd);
    return (PUCHAR)MmMapIoSpaceEx(address, Length, PAGE_READWRITE | PAGE_NOCACHE);
}

// The window must be inside VRAM and above the firmware framebuffer, wherever the firmware says that is.
static NTSTATUS CheckWindow(_In_ const BC250_DEVICE* Device)
{
    if (!Device->VramEnabled ||
        !Bc250VramTailCovers(Device->VramTopReserved, BC250_VRAM_TOP_RESERVED, BC250_PSP_TOP_WINDOW) ||
        Device->VramLength < 2 * BC250_PSP_TOP_WINDOW) return STATUS_DEVICE_NOT_READY;
    // vram.c's range, also the cold scan-out reserve of a start without a firmware display (BD-341).
    return VramFirmwareRangeBelowTop(Device, BC250_PSP_TOP_WINDOW);
}

// ---- the command --------------------------------------------------------------------------------------------------------

static void FillAddresses(_In_ const BC250_DEVICE* Device, _Out_ BC250_ESCAPE_PSP* Data)
{
    ULONGLONG end = Device->VramMcBase + Device->VramLength;

    Data->TmrMc = end - BC250_PSP_TMR_BELOW;
    Data->TmrPhysical = (unsigned long long)Device->VramPhysical.QuadPart + Device->VramLength - BC250_PSP_TMR_BELOW;
    Data->StagingMc = end - BC250_PSP_STAGING_BELOW;
    Data->RingMc = end - BC250_PSP_PAGES_BELOW;
    Data->CommandMc = Data->RingMc + PAGE_SIZE;
    Data->FenceMc = Data->RingMc + 2 * PAGE_SIZE;
}

static int Setup(_Inout_ BC250_PSP* Psp, _In_ struct amdgpu_device* Adev, _In_ const BC250_ESCAPE_PSP* Data, _In_ PUCHAR Pages)
{
    struct bc250_psp_inputs inputs;

    inputs.ring_mem = Pages;                    inputs.ring_mc = Data->RingMc;
    inputs.cmd_buf = Pages + PAGE_SIZE;         inputs.cmd_buf_mc = Data->CommandMc;
    inputs.fence_buf = Pages + 2 * PAGE_SIZE;   inputs.fence_buf_mc = Data->FenceMc;
    inputs.tmr_mc = Data->TmrMc;
    return bc250_psp_setup(Adev, &Psp->Context, &inputs);
}

// Lay the images out the way amdgpu_ucode_init_bo() does. With Staging == NULL nothing is copied (PLAN).
// Uses checked 64-bit page-aligned staging arithmetic and fills the internal command list (>16 slots) while
// mirroring the first BC250_PSP_MAX_COMMANDS (16) entries into the diagnostic escape struct.
static NTSTATUS LayOut(_In_ const BC250_PSP_FILES* Files, _Inout_ BC250_ESCAPE_PSP* Data,
                       _Out_writes_opt_(InternalMax) BC250_ESCAPE_PSP_COMMAND* Internal, ULONG InternalMax,
                       _Out_opt_ ULONG* InternalCount,
                       _Out_writes_bytes_opt_(StagingLength) PUCHAR Staging, ULONG StagingLength)
{
    ULONG i;
    ULONGLONG used = 0;

    if (InternalCount != NULL) *InternalCount = 0;
    if (Internal != NULL && ((ULONG)BC250_FW_COUNT + 1ul) > InternalMax) return STATUS_BUFFER_OVERFLOW;
    for (i = 0; i < BC250_FW_COUNT; i++)
    {
        enum bc250_fw_file file = bc250_fw_file_of((enum bc250_fw_id)i);
        enum psp_gfx_fw_type type;
        u32 offset = 0, size = 0;
        ULONGLONG rounded;
        BC250_ESCAPE_PSP_COMMAND cmd;

        if ((ULONG)file >= BC250_FILE_COUNT) return STATUS_INVALID_PARAMETER;
        if (bc250_fw_locate((enum bc250_fw_id)i, Files->Data[file], Files->Size[file], &offset, &size, &type) != 0)
        {
            GuardLog("psp: %s: header of %s not as expected", bc250_fw_name((enum bc250_fw_id)i), bc250_fw_file_name(file));
            return STATUS_INVALID_IMAGE_FORMAT;
        }
        if (size == 0 || size > 0xFFFFF000ul) return STATUS_BUFFER_OVERFLOW;
        rounded = ((ULONGLONG)size + (ULONGLONG)(PAGE_SIZE - 1)) & ~((ULONGLONG)(PAGE_SIZE - 1));
        if (rounded > (ULONGLONG)StagingLength - used) return STATUS_BUFFER_OVERFLOW;
        if (Staging != NULL)
        {
            RtlCopyMemory(Staging + used, Files->Data[file] + offset, size);
            if (RtlCompareMemory(Staging + used, Files->Data[file] + offset, size) != size) return STATUS_DEVICE_DATA_ERROR;
        }
        RtlZeroMemory(&cmd, sizeof(cmd));
        cmd.CommandId = GFX_CMD_ID_LOAD_IP_FW;
        cmd.FirmwareType = (unsigned long)type;
        cmd.Size = size;
        cmd.McAddress = Data->StagingMc + used;
        if (Internal != NULL) Internal[i + 1] = cmd;
        if (i + 1 < BC250_PSP_MAX_COMMANDS) Data->Commands[i + 1] = cmd;
        used += rounded;
    }
    {
        BC250_ESCAPE_PSP_COMMAND tmr;

        RtlZeroMemory(&tmr, sizeof(tmr));
        tmr.CommandId = GFX_CMD_ID_SETUP_TMR;
        tmr.Size = PSP_TMR_SIZE(0);
        tmr.McAddress = Data->TmrMc;
        if (Internal != NULL) Internal[0] = tmr;
        Data->Commands[0] = tmr;
    }
    if (InternalCount != NULL) *InternalCount = BC250_FW_COUNT + 1;
    Data->CommandCount = BC250_FW_COUNT + 1;
    Data->StagingUsed = (ULONG)used;
    return STATUS_SUCCESS;
}

// amdgpu firmware-info replies use ucode_version and ucode_feature_version
// from the loaded image header (amdgpu_kms.c / amdgpu_rlc.c, Linux v6.18).
// All supported image headers share that prefix. Locate validates its extent.
static NTSTATUS ReadFirmwareMetadata(const BC250_PSP_FILES* Files, struct bc250_umd_firmware* Firmware)
{
    static const enum bc250_fw_id ids[] = {BC250_FW_CP_ME, BC250_FW_CP_PFP, BC250_FW_CP_CE,
        BC250_FW_CP_MEC1, BC250_FW_CP_MEC2, BC250_FW_RLC_G, BC250_FW_SDMA0};
    ULONG i;
    unsigned int* pairs[][2] = {{&Firmware->me_version,&Firmware->me_feature},
        {&Firmware->pfp_version,&Firmware->pfp_feature}, {&Firmware->ce_version,&Firmware->ce_feature},
        {&Firmware->mec_version,&Firmware->mec_feature}, {&Firmware->mec2_version,&Firmware->mec2_feature},
        {&Firmware->rlc_version,&Firmware->rlc_feature}, {&Firmware->sdma_version,&Firmware->sdma_feature}};
    RtlZeroMemory(Firmware,sizeof(*Firmware));
    for(i=0;i<RTL_NUMBER_OF(ids);i++) {
        enum bc250_fw_file file=bc250_fw_file_of(ids[i]);
        enum psp_gfx_fw_type type;
        u32 offset,size;
        const struct gfx_firmware_header_v1_0* header=(const struct gfx_firmware_header_v1_0*)Files->Data[file];
        if(bc250_fw_locate(ids[i],Files->Data[file],Files->Size[file],&offset,&size,&type))
            return STATUS_INVALID_IMAGE_FORMAT;
        *pairs[i][0]=le32_to_cpu(header->header.ucode_version);
        *pairs[i][1]=le32_to_cpu(header->ucode_feature_version);
    }
    return STATUS_SUCCESS;
}

NTSTATUS PspReadFirmware(BC250_DEVICE* Device, struct bc250_umd_firmware* Firmware)
{
    BC250_PSP* psp;
    NTSTATUS status=STATUS_DEVICE_NOT_READY;
    RtlZeroMemory(Firmware,sizeof(*Firmware));
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL)return STATUS_INVALID_DEVICE_STATE;
    ExAcquireFastMutex(&Device->GartLock);
    psp=(BC250_PSP*)Device->Psp;
    if(psp && (psp->Loaded || psp->PowerSuspended) && !Device->GpuStopUnconfirmed) {
        *Firmware=psp->Firmware;
        status=STATUS_SUCCESS;
    }
    ExReleaseFastMutex(&Device->GartLock);
    return status;
}

// Preflight owns the exact file buffers used by a later PSP load. Preparation
// performs no hardware writes or GART setup; loading does not reopen these files.
void PspReleaseFirmware(BC250_PSP_FIRMWARE* Firmware)
{
    if (!Firmware || InterlockedDecrement(&Firmware->References)!=0) return;
    FreeFiles(&Firmware->Files);
    ExFreePoolWithTag(Firmware,BC250_PSP_TAG);
}

NTSTATUS PspPrepareFirmware(BC250_DEVICE* Device, BC250_ESCAPE_PSP* Report,
                           BC250_PSP_FIRMWARE** Firmware)
{
    BC250_PSP_FIRMWARE* prepared=NULL;
    NTSTATUS status;
    ULONG failed=0;
    if (!Firmware) return STATUS_INVALID_PARAMETER;
    *Firmware=NULL;
    if (!Report) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Report,sizeof(*Report));
    Report->Magic=BC250_ESCAPE_MAGIC;Report->Command=BC250_ESCAPE_RUN_PSP;
    Report->Op=BC250_PSP_OP_LOAD;
    if (!Device) status=STATUS_INVALID_PARAMETER;
    else if (KeGetCurrentIrql()!=PASSIVE_LEVEL) status=STATUS_INVALID_DEVICE_STATE;
    else if (Device->GpuStopUnconfirmed) status=STATUS_DEVICE_HARDWARE_ERROR;
    else if (!Device->Psp || !Device->MmioPspEnabled) status=STATUS_DEVICE_NOT_READY;
    else status=CheckWindow(Device);
    if (NT_SUCCESS(status)) {
        prepared=(BC250_PSP_FIRMWARE*)ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(*prepared),BC250_PSP_TAG);
        if (!prepared) status=STATUS_INSUFFICIENT_RESOURCES;
        else prepared->References=1;
    }
    if (NT_SUCCESS(status)) {
        status=ReadFiles(&prepared->Files,&failed);
        Report->Result=(long)failed;
    }
    if (NT_SUCCESS(status)) {
        FillAddresses(Device,Report);
        status=LayOut(&prepared->Files,Report,NULL,0,NULL,NULL,BC250_PSP_STAGING_LENGTH);
    }
    if (NT_SUCCESS(status)) {
        prepared->Owner=Device;prepared->VramMcBase=Device->VramMcBase;prepared->VramLength=Device->VramLength;
        *Firmware=prepared;
    } else PspReleaseFirmware(prepared);
    Report->NtStatus=(unsigned long)status;
    Report->Status=NT_SUCCESS(status)?BC250_ESCAPE_STATUS_DONE:BC250_ESCAPE_STATUS_REFUSED;
    return status;
}

static ULONG Microseconds(LARGE_INTEGER From, LARGE_INTEGER Frequency)
{
    LARGE_INTEGER now = KeQueryPerformanceCounter(NULL);

    return (ULONG)(((now.QuadPart - From.QuadPart) * 1000000ll) / Frequency.QuadPart);
}

// DESTROY_TMR and ring stop, amdgpu's psp_hw_fini() order. Both are tried even if the first fails: a ring the PSP
// still knows points at memory that the next owner of this GPU will want to use.
static NTSTATUS UnloadHardware(_Inout_ BC250_PSP* Psp, _Out_ long* Result, BOOLEAN Retain)
{
    int tmr = 0, ring = 0;

    GfxTraceRlcState(Psp->Sequence.Device,"before-psp-unload");
    Psp->Loaded = FALSE;
    if (!Retain) RtlZeroMemory(&Psp->Firmware,sizeof(Psp->Firmware));
    // DESTROY_TMR travels over the ring: without a ring the PSP knows, there is no way to send it (what is left is a reboot).
    if (Psp->TmrUp && !Psp->RingUp) tmr = -EINVAL;
    else if (Psp->TmrUp) { tmr = bc250_psp_tmr_unload(&Psp->Context); if (tmr == 0) Psp->TmrUp = FALSE; }
    GfxTraceRlcState(Psp->Sequence.Device,"after-tmr-destroy");
    if (Psp->RingUp) { ring = bc250_psp_ring_stop(&Psp->Context); if (ring == 0) Psp->RingUp = FALSE; }
    GfxTraceRlcState(Psp->Sequence.Device,"after-psp-ring-stop");
    *Result = (tmr != 0) ? tmr : ring;
    GuardLog("psp: unload: destroy TMR %d, ring stop %d", tmr, ring);
    if (!Retain && !Psp->TmrUp && !Psp->RingUp && Psp->Pages != NULL)
    {
        MmUnmapIoSpace(Psp->Pages, BC250_PSP_PAGES_LENGTH);
        Psp->Pages = NULL;
        Psp->Context.psp.km_ring.ring_mem = NULL;       // nothing may find the old mapping in the context
        Psp->Context.psp.cmd_buf_mem = NULL;
        Psp->Context.psp.fence_buf = NULL;
    }
    return NT_SUCCESS(Psp->Sequence.Fault) ? ((tmr == 0 && ring == 0) ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR) : Psp->Sequence.Fault;
}

static NTSTATUS Unload(_Inout_ BC250_PSP* Psp, _Out_ long* Result)
{
    Psp->PowerSuspended=FALSE;
    return UnloadHardware(Psp,Result,FALSE);
}

// The immutable image buffers are shared with the caller's preparation object.
// Reference changes occur under GartLock; release never performs file I/O.
static void RetainPrepared(BC250_PSP* Psp, const BC250_PSP_FIRMWARE* Prepared)
{
    BC250_PSP_FIRMWARE* previous;
    if (Psp->Retained==Prepared) return;
    previous=Psp->Retained;
    Psp->Retained=(BC250_PSP_FIRMWARE*)Prepared;
    InterlockedIncrement(&Psp->Retained->References);
    PspReleaseFirmware(previous);
}

NTSTATUS PspSessionAcquire(BC250_DEVICE* Device,ULONG TimeoutUs)
{
    LARGE_INTEGER timeout;
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL)return STATUS_INVALID_DEVICE_STATE;
    timeout.QuadPart=-(LONGLONG)TimeoutUs*10;
    return KeWaitForSingleObject(&Device->PspSessionLock,Executive,KernelMode,FALSE,
        TimeoutUs?&timeout:NULL);
}
void PspSessionRelease(BC250_DEVICE* Device)
{
    KeReleaseMutex(&Device->PspSessionLock,FALSE);
}

static void PspExecutePrepared(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_ESCAPE_PSP* Data,
                               const BC250_PSP_FIRMWARE* Prepared)
{
    BC250_PSP_FILES files;
    struct bc250_umd_firmware firmware;
    BC250_PSP* psp;
    struct amdgpu_device* adev = NULL;
    void* previousBackend = NULL;
    BOOLEAN gartEnabled = FALSE;
    PUCHAR staging = NULL;
    PUCHAR planPages = NULL;
    NTSTATUS status = STATUS_SUCCESS;
    LARGE_INTEGER frequency, start;
    ULONG failedFile = 0, i;
    long result = 0;

    Data->Version = BC250_KMD_VERSION;
    Data->Result = 0;
    Data->FaultOffset = 0;
    Data->WriteCount = 0;
    Data->CommandCount = 0;
    Data->CommandsDone = 0;
    Data->StagingUsed = 0;
    Data->State = 0;
    RtlZeroMemory(Data->Commands, sizeof(Data->Commands));
    RtlZeroMemory(Data->Writes, sizeof(Data->Writes));
    RtlZeroMemory(&files, sizeof(files));
    KeQueryPerformanceCounter(&frequency);

    if (Data->Op > BC250_PSP_OP_UNLOAD) status = STATUS_INVALID_PARAMETER;
    if (NT_SUCCESS(status) && !Device->MmioPspEnabled) status = STATUS_DEVICE_NOT_READY;
    // Files first: file I/O needs PASSIVE_LEVEL, and the lock below raises to APC_LEVEL.
    if (NT_SUCCESS(status) && Prepared) {
        if (Data->Op!=BC250_PSP_OP_LOAD || Prepared->Owner!=Device ||
            Prepared->VramMcBase!=Device->VramMcBase || Prepared->VramLength!=Device->VramLength)
            status=STATUS_INVALID_DEVICE_STATE;
        else files=Prepared->Files; // borrowed; caller releases after execution/unwind
    } else if (NT_SUCCESS(status) && Data->Op != BC250_PSP_OP_UNLOAD) status = ReadFiles(&files, &failedFile);
    if (!NT_SUCCESS(status))
    {
        Data->Result = (long)failedFile;
        Data->NtStatus = (unsigned long)status;
        Data->Status = BC250_ESCAPE_STATUS_REFUSED;
        return;
    }

    status=PspSessionAcquire(Device,0);
    if(status!=STATUS_SUCCESS) {
        if(!Prepared)FreeFiles(&files);
        Data->NtStatus=(ULONG)status;Data->Status=BC250_ESCAPE_STATUS_REFUSED;return;
    }
    ExAcquireFastMutex(&Device->GartLock);
    psp = (BC250_PSP*)Device->Psp;
    if (psp == NULL) status = STATUS_DEVICE_NOT_READY;
    if (NT_SUCCESS(status)) status = CheckWindow(Device);
    if (NT_SUCCESS(status)) status = GartDevice(Device, &adev, &gartEnabled);       // register bases and the VRAM window
    if (NT_SUCCESS(status))
    {
        FillAddresses(Device, Data);
        previousBackend = adev->backend;
        adev->backend = &psp->Sequence;
        SequenceBegin(&psp->Sequence, Device, Data->Op == BC250_PSP_OP_PLAN, Data->Writes, BC250_PSP_MAX_WRITES);

        switch (Data->Op)
        {
        case BC250_PSP_OP_PLAN:
            // A plan is about a PSP we have not talked to. It also points the context at pool pages that go away with
            // this call, which a later UNLOAD must never find there.
            if (psp->RingUp || psp->TmrUp) { status = STATUS_INVALID_DEVICE_STATE; break; }
            status = LayOut(&files, Data, psp->Commands, RTL_NUMBER_OF(psp->Commands), &psp->CommandCount, NULL, BC250_PSP_STAGING_LENGTH);
            if (!NT_SUCCESS(status)) break;
            // The ring create reads C2PMSG_64 for real and would write four registers. It does not touch the ring's
            // memory, but the setup wants pointers and clears the fence page: pool pages stand in for the VRAM ones.
            planPages = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, BC250_PSP_PAGES_LENGTH, BC250_PSP_TAG);
            if (planPages == NULL) { status = STATUS_INSUFFICIENT_RESOURCES; break; }
            if (Setup(psp, adev, Data, planPages) != 0) { status = STATUS_DEVICE_DATA_ERROR; break; }
            result = bc250_psp_ring_create(&psp->Context);
            psp->Context.ring_created = 0;
            break;

        case BC250_PSP_OP_LOAD:
            if (!gartEnabled || psp->RingUp || psp->TmrUp) { status = STATUS_INVALID_DEVICE_STATE; break; }
            staging = MapVram(Device, BC250_PSP_STAGING_BELOW, BC250_PSP_STAGING_LENGTH);
            if (psp->Pages == NULL) psp->Pages = MapVram(Device, BC250_PSP_PAGES_BELOW, BC250_PSP_PAGES_LENGTH);
            if (staging == NULL || psp->Pages == NULL) { status = STATUS_INSUFFICIENT_RESOURCES; break; }
            RtlZeroMemory(psp->Pages, BC250_PSP_PAGES_LENGTH);
            RtlZeroMemory(staging, BC250_PSP_STAGING_LENGTH);
            status = LayOut(&files, Data, psp->Commands, RTL_NUMBER_OF(psp->Commands), &psp->CommandCount, staging, BC250_PSP_STAGING_LENGTH);
            if (!NT_SUCCESS(status)) break;
            status = ReadFirmwareMetadata(&files,&firmware);
            if (!NT_SUCCESS(status)) break;
            if (Setup(psp, adev, Data, psp->Pages) != 0) { status = STATUS_DEVICE_DATA_ERROR; break; }

            psp->RingUp = TRUE;                 // from the first write on, a ring stop is owed
            if (Device->FullWddm) GfxTraceRlcState(Device,"before-psp-ring-create");
            result = bc250_psp_ring_create(&psp->Context);
            if (Device->FullWddm) GfxTraceRlcState(Device,"after-psp-ring-create");
            if (result != 0 || !NT_SUCCESS(psp->Sequence.Fault)) break;
            for (i = 0; i < psp->CommandCount; i++)
            {
                BC250_ESCAPE_PSP_COMMAND* got = &psp->Commands[i];
                struct psp_gfx_resp response;

                RtlZeroMemory(&response, sizeof(response));
                start = KeQueryPerformanceCounter(NULL);
                if (i == 0)
                {
                    psp->TmrUp = TRUE;          // the PSP may know the TMR from here on, even if the command fails
                    got->Result = bc250_psp_tmr_load(&psp->Context);
                }
                else
                {
                    got->Result = bc250_psp_load_ip_fw(&psp->Context, (enum psp_gfx_fw_type)got->FirmwareType, got->McAddress,
                                                       got->Size, &response);
                }
                got->Microseconds = Microseconds(start, frequency);
                got->PspStatus = bc250_psp_last_status(&psp->Context);
                got->TmrAddress = ((unsigned long long)response.fw_addr_hi << 32) | response.fw_addr_lo;
                if (i < BC250_PSP_MAX_COMMANDS) Data->Commands[i] = *got;
                Data->CommandsDone = i + 1;
                GuardLog("psp: command %u (id %u, type %u, %u bytes): rc %d, status 0x%X, %u us, in TMR at 0x%llX", i + 1,
                         got->CommandId, got->FirmwareType, got->Size, got->Result, got->PspStatus, got->Microseconds, got->TmrAddress);
                // M365: compare the state after each identified response. This
                // adds safe reads/latency, not commands or a readiness verdict.
                if (Device->FullWddm) GfxTraceRlcState(Device,"after-psp-command");
                if (got->Result != 0) { result = got->Result; break; }
            }
            psp->Loaded = (result == 0 && Data->CommandsDone == psp->CommandCount && NT_SUCCESS(psp->Sequence.Fault));
            if(psp->Loaded)psp->Firmware=firmware;
            break;

        case BC250_PSP_OP_UNLOAD:
            // amdgpu's order: the engines go before the PSP does (gfx.c's FINI first).
            if ((!psp->RingUp && !psp->TmrUp) || GfxIsActive(Device)) { status = STATUS_INVALID_DEVICE_STATE; break; }
            status = Unload(psp, &result);
            break;
        }
        if (Data->Op==BC250_PSP_OP_LOAD && psp->Loaded && Prepared && NT_SUCCESS(status)) {
            RetainPrepared(psp,Prepared);
            psp->PowerSuspended=FALSE;
        }
        if (NT_SUCCESS(status)) status = psp->Sequence.Fault;
        Data->FaultOffset = psp->Sequence.FaultOffset;
        Data->WriteCount = psp->Sequence.WriteCount;
        Data->State = (psp->RingUp ? BC250_PSP_STATE_RING : 0) | (psp->TmrUp ? BC250_PSP_STATE_TMR : 0) |
                      (gartEnabled ? BC250_PSP_STATE_GART : 0);
        psp->Sequence.Writes = NULL;            // the caller's buffer goes away with this call
        psp->Sequence.MaxWrites = 0;
        adev->backend = previousBackend;
    }
    GuardLog("psp: op %u -> 0x%08X, result %d, %u writes, %u of %u commands", Data->Op, status, result, Data->WriteCount,
             Data->CommandsDone, Data->CommandCount);
    ExReleaseFastMutex(&Device->GartLock);

    if (staging != NULL) MmUnmapIoSpace(staging, BC250_PSP_STAGING_LENGTH);
    if (planPages != NULL) ExFreePoolWithTag(planPages, BC250_PSP_TAG);
    if (!Prepared) FreeFiles(&files);
    Data->Result = result;
    Data->NtStatus = (unsigned long)status;
    Data->Status = (NT_SUCCESS(status) && result == 0) ? BC250_ESCAPE_STATUS_DONE : BC250_ESCAPE_STATUS_REFUSED;
    PspSessionRelease(Device);
}

static void PspExecute(BC250_DEVICE* Device, BC250_ESCAPE_PSP* Data)
{
    PspExecutePrepared(Device,Data,NULL);
}

// Diagnostic commands and device startup share the same implementation.
// BD-167: the user-reachable PSP escape entry exists only in the lab flavour. PspExecute()/PspExecutePrepared()
// stay in every build because PspInitializeHardware and PspSetPowerRetained drive them during bring-up and
// resume; the release removes this user-data entry point (also unreachable: display.c compiles out its arm).
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
void PspEscape(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_ESCAPE_PSP* Data)
{
    PspExecute(Device,Data);
}
#endif

// PASSIVE_LEVEL. Caller owns nonpaged report storage through this synchronous
// call. Keep detailed partial-progress output for the eventual startup unwind.
NTSTATUS PspInitializeHardware(BC250_DEVICE* Device, BC250_ESCAPE_PSP* Report)
{
    NTSTATUS status;
    if (!Report) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Report,sizeof(*Report));
    Report->Magic=BC250_ESCAPE_MAGIC;Report->Command=BC250_ESCAPE_RUN_PSP;
    Report->Op=BC250_PSP_OP_LOAD;
    if (!Device) status=STATUS_INVALID_PARAMETER;
    else if (KeGetCurrentIrql()!=PASSIVE_LEVEL) status=STATUS_INVALID_DEVICE_STATE;
    else if (Device->GpuStopUnconfirmed) status=STATUS_DEVICE_HARDWARE_ERROR;
    else {
        PspExecute(Device,Report);
        status=(NTSTATUS)Report->NtStatus;
        if (NT_SUCCESS(status) && (Report->Status!=BC250_ESCAPE_STATUS_DONE || Report->Result!=0 ||
            (Report->State&(BC250_PSP_STATE_RING|BC250_PSP_STATE_TMR|BC250_PSP_STATE_GART))!=(BC250_PSP_STATE_RING|BC250_PSP_STATE_TMR|BC250_PSP_STATE_GART) || !Report->CommandCount || Report->CommandsDone!=Report->CommandCount)) status=STATUS_IO_DEVICE_ERROR;
    }
    Report->NtStatus=(unsigned long)status;
    Report->Status=NT_SUCCESS(status)?BC250_ESCAPE_STATUS_DONE:BC250_ESCAPE_STATUS_REFUSED;
    return status;
}


// Prepared owns file bytes; this call only borrows them. The coordinator must
// retain and eventually release Prepared even if hardware loading fails.
NTSTATUS PspInitializePrepared(BC250_DEVICE* Device, const BC250_PSP_FIRMWARE* Prepared,
                              BC250_ESCAPE_PSP* Report)
{
    NTSTATUS status;
    if (!Report) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Report,sizeof(*Report));
    Report->Magic=BC250_ESCAPE_MAGIC;Report->Command=BC250_ESCAPE_RUN_PSP;Report->Op=BC250_PSP_OP_LOAD;
    if (!Device || !Prepared) status=STATUS_INVALID_PARAMETER;
    else if (KeGetCurrentIrql()!=PASSIVE_LEVEL) status=STATUS_INVALID_DEVICE_STATE;
    else if (Device->GpuStopUnconfirmed) status=STATUS_DEVICE_HARDWARE_ERROR;
    else {
        PspExecutePrepared(Device,Report,Prepared);
        status=(NTSTATUS)Report->NtStatus;
        if (NT_SUCCESS(status) && (Report->Status!=BC250_ESCAPE_STATUS_DONE || Report->Result!=0 ||
            (Report->State&(BC250_PSP_STATE_RING|BC250_PSP_STATE_TMR|BC250_PSP_STATE_GART))!=(BC250_PSP_STATE_RING|BC250_PSP_STATE_TMR|BC250_PSP_STATE_GART) || !Report->CommandCount ||
            Report->CommandsDone!=Report->CommandCount)) status=STATUS_IO_DEVICE_ERROR;
    }
    Report->NtStatus=(unsigned long)status;
    Report->Status=NT_SUCCESS(status)?BC250_ESCAPE_STATUS_DONE:BC250_ESCAPE_STATUS_REFUSED;
    return status;
}

// PASSIVE, serialized with PnP/power by the coordinator. No storage is freed
// during suspend and no file I/O is allowed during resume. GFX/SDMA consumers
// must be suspended first; GART remains enabled until this call has finished.
NTSTATUS PspSetPowerRetained(BC250_DEVICE* Device, BOOLEAN Resume, BC250_ESCAPE_PSP* Report)
{
    BC250_PSP* psp;
    BC250_PSP_FIRMWARE* prepared=NULL;
    struct amdgpu_device* adev=NULL;
    BOOLEAN enabled=FALSE;
    NTSTATUS status=STATUS_DEVICE_NOT_READY;
    long result=0;
    if (!Device || !Report) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Report,sizeof(*Report));
    Report->Magic=BC250_ESCAPE_MAGIC;Report->Command=BC250_ESCAPE_RUN_PSP;
    Report->Version=BC250_KMD_VERSION;
    Report->Op=Resume ? BC250_PSP_OP_LOAD : BC250_PSP_OP_UNLOAD;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) {status=STATUS_INVALID_DEVICE_STATE;goto Done;}
    status=PspSessionAcquire(Device,0);if(status!=STATUS_SUCCESS)goto Done;
    status=STATUS_DEVICE_NOT_READY;
    ExAcquireFastMutex(&Device->GartLock);
    psp=(BC250_PSP*)Device->Psp;
    if (!psp || !psp->Retained || Device->GpuStopUnconfirmed || !Device->MmioPspEnabled) goto Unlock;
    if (!GfxPowerIsSuspended(Device)) {status=STATUS_INVALID_DEVICE_STATE;goto Unlock;}
    if (Resume) {
        if (!psp->PowerSuspended || psp->RingUp || psp->TmrUp) {status=STATUS_INVALID_DEVICE_STATE;goto Unlock;}
        prepared=psp->Retained;
        InterlockedIncrement(&prepared->References);
        status=STATUS_SUCCESS;
    } else if (psp->PowerSuspended && !psp->RingUp && !psp->TmrUp) {
        status=STATUS_SUCCESS;
    } else {
        status=GartDevice(Device,&adev,&enabled);
        if (NT_SUCCESS(status) && !enabled) status=STATUS_INVALID_DEVICE_STATE;
        if (NT_SUCCESS(status)) {
            void* previous=adev->backend;
            adev->backend=&psp->Sequence;
            SequenceBegin(&psp->Sequence,Device,FALSE,Report->Writes,BC250_PSP_MAX_WRITES);
            status=UnloadHardware(psp,&result,TRUE);
            if (NT_SUCCESS(status)) psp->PowerSuspended=TRUE;
            Report->Result=result;
            Report->WriteCount=psp->Sequence.WriteCount;
            Report->FaultOffset=psp->Sequence.FaultOffset;
            psp->Sequence.Writes=NULL;psp->Sequence.MaxWrites=0;
            adev->backend=previous;
        }
    }
Unlock:
    ExReleaseFastMutex(&Device->GartLock);
    // Resume's load takes the same session in PspExecutePrepared. Do not recurse;
    // the power coordinator keeps display admission closed between these phases.
    PspSessionRelease(Device);
    if (NT_SUCCESS(status) && prepared) {
        status=PspInitializePrepared(Device,prepared,Report);
        PspReleaseFirmware(prepared);
    }
Done:
    Report->NtStatus=(unsigned long)status;
    Report->Status=NT_SUCCESS(status)?BC250_ESCAPE_STATUS_DONE:BC250_ESCAPE_STATUS_REFUSED;
    return status;
}

// BD-188 D-2: the witness proved a power loss, so the PSP knows no ring and no
// TMR, and no firmware is loaded. The software takes the state of a successful retained unload, from which
// PspSetPowerRetained(TRUE) loads the retained images again. Under GartLock, as the unload.
void PspPowerLost(BC250_DEVICE* Device)
{
    BC250_PSP* psp;
    BOOLEAN suspended=FALSE,loaded=FALSE,ringUp=FALSE,tmrUp=FALSE;
    if (!Device || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    ExAcquireFastMutex(&Device->GartLock);
    psp=(BC250_PSP*)Device->Psp;
    if (psp) {
        suspended=psp->PowerSuspended;
        loaded=psp->Loaded;
        ringUp=psp->RingUp;
        tmrUp=psp->TmrUp;
        psp->Loaded=FALSE;
        psp->RingUp=FALSE;
        psp->TmrUp=FALSE;
        psp->PowerSuspended=TRUE;
    }
    ExReleaseFastMutex(&Device->GartLock);
    GuardLog("psp: power lost: suspended %u->1, loaded %u->0, ring %u->0, TMR %u->0",(ULONG)suspended,(ULONG)loaded,
             (ULONG)ringUp,(ULONG)tmrUp);
}

// Cached under GartLock. A suspended flag alone is not proof of hardware stop.
BOOLEAN PspPowerIsSuspended(const BC250_DEVICE* Device)
{
    const BC250_PSP* psp=(const BC250_PSP*)Device->Psp;
    return psp && psp->PowerSuspended && !psp->RingUp && !psp->TmrUp;
}

// With GartLock held. For gfx.c: has this driver instance loaded the firmware?
BOOLEAN PspIsLoaded(_In_ const BC250_DEVICE* Device)
{
    const BC250_PSP* psp = (const BC250_PSP*)Device->Psp;

    return psp != NULL && psp->Loaded;
}

// ---- start and stop -------------------------------------------------------------------------------------------------------

NTSTATUS PspStart(_Inout_ BC250_DEVICE* Device)
{
    BC250_PSP* psp;

    Device->Psp = NULL;
    Device->PspStopQuiet = TRUE;
    if (!Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile) || !Device->MmioPspEnabled ||
        !Device->MmioGartEnabled || !Device->VramEnabled || Device->Gart == NULL) return STATUS_SUCCESS;
    psp = (BC250_PSP*)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*psp), BC250_PSP_TAG);
    if (psp == NULL) return STATUS_SUCCESS;         // never fails the start
    psp->Sequence.Name = "psp";
    psp->Sequence.Read = MmioPspRead;
    psp->Sequence.Write = MmioPspWrite;
    Device->Psp = psp;
    GuardLog("psp: ready");
    return STATUS_SUCCESS;
}

// Called before GartStop, while the registers are mapped and the GART sequence's device is alive. If the PSP was
// told about our ring or our TMR, it is told to forget them, as amdgpu does when it goes.
void PspStop(_Inout_ BC250_DEVICE* Device)
{
    BC250_PSP* psp;
    struct amdgpu_device* adev = NULL;
    BOOLEAN gartEnabled;
    long result = 0;

    if(PspSessionAcquire(Device,0)!=STATUS_SUCCESS) {
        Device->GpuStopUnconfirmed=TRUE;Device->PspStopQuiet=FALSE;return;
    }
    ExAcquireFastMutex(&Device->GartLock);
    psp = (BC250_PSP*)Device->Psp;
    Device->Psp = NULL;
    if (Device->GfxStopQuiet && psp != NULL && (psp->RingUp || psp->TmrUp) && NT_SUCCESS(GartDevice(Device, &adev, &gartEnabled)))
    {
        void* previousBackend = adev->backend;

        adev->backend = &psp->Sequence;
        SequenceBegin(&psp->Sequence, Device, FALSE, NULL, 0);
        Unload(psp, &result);
        adev->backend = previousBackend;
    }
    ExReleaseFastMutex(&Device->GartLock);
    if (psp == NULL) {PspSessionRelease(Device);return;}
    Device->PspStopQuiet=!(psp->RingUp || psp->TmrUp);
    if (!Device->PspStopQuiet)
    {
        // Keep firmware state and its CPU views when a consumer could still run,
        // or when PSP teardown itself failed. Do not dismantle GART afterwards.
        Device->GpuStopUnconfirmed=TRUE;
        GuardLog("psp: stop unconfirmed (gfx quiet %u, ring %u, TMR %u), retaining state",
                 Device->GfxStopQuiet,psp->RingUp,psp->TmrUp);
        PspSessionRelease(Device);
        return;
    }
    if (psp->Pages != NULL) MmUnmapIoSpace(psp->Pages, BC250_PSP_PAGES_LENGTH);
    PspReleaseFirmware(psp->Retained);
    ExFreePoolWithTag(psp, BC250_PSP_TAG);
    PspSessionRelease(Device);
}
