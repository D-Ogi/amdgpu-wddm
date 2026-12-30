/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Device life cycle, the one child (the monitor output), power. M3: no MMIO, no interrupt (ADR 0006).
#include "bc250kmd.h"
#include "adapter_owner.h"
#include "atom_firmware.h"
#include "dpaudio_seq.h"
#include "hdmi_link.h"
#include "power_loss.h"
#include "regs.generated.h"
#include "state_kernel.h"
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
#include "phoenix_kmd.h"
#include "phoenix_paging.h"
#include "phoenix_dcn314.h"
#endif

NTSTATUS Bc250AddDevice(_In_ const PDEVICE_OBJECT PhysicalDeviceObject, _Outptr_ PVOID* MiniportDeviceContext)
{
    BC250_DEVICE* device;
    const BC250_DEVICE_PROFILE* profile;
    PCWSTR refusal;
    NTSTATUS stateStatus;

    *MiniportDeviceContext = NULL;
    // Each exit leaves the AddDevice record (guard.c), which DxgkDdiCollectDiagnosticInfo gives to dxgkrnl when the
    // add failed: the call that refused this device object, and the status. The record changes no device state.
    // The admission is first (ADR 0022, step 1). The PCI IDs of the INF are not enough: a test INF or a forced
    // install can bind this driver to any function, and everything below is written for the chips of our table.
    stateStatus=DeviceAdmit(PhysicalDeviceObject, &profile, &refusal);
    if(!NT_SUCCESS(stateStatus)) {
        GuardRecordAddDevice(PhysicalDeviceObject, refusal, stateStatus);
        return stateStatus;
    }
    if (!AdapterOwnerClaim(PhysicalDeviceObject)) {
        GuardRecordAddDevice(PhysicalDeviceObject, L"AdapterOwnerClaim", STATUS_DEVICE_BUSY);
        return STATUS_DEVICE_BUSY;
    }
    stateStatus=DriverStateValidateDevice(PhysicalDeviceObject);
    if(!NT_SUCCESS(stateStatus)) {
        AdapterOwnerRelease(PhysicalDeviceObject, 0);
        GuardRecordAddDevice(PhysicalDeviceObject, L"DriverStateValidateDevice", stateStatus);
        return stateStatus;
    }
    device = (BC250_DEVICE*)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*device), BC250_TAG);
    if (device == NULL) {
        AdapterOwnerRelease(PhysicalDeviceObject, 0);
        GuardRecordAddDevice(PhysicalDeviceObject, L"ExAllocatePool2", STATUS_INSUFFICIENT_RESOURCES);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    GuardStage(StageAddDevice);
    BoardMemoryInitialize(device);
    BoardMemoryIdentityClear(device);
    device->PhysicalDeviceObject = PhysicalDeviceObject;
    device->Profile = profile;
    device->DmaRemappingCapable = Bc250DeviceProfileDmaRemappingCapable(profile) ? TRUE : FALSE;
    ExInitializeFastMutex(&device->IommuLock);
    (void)Bc250Wddm29IommuInit(&device->Iommu, Bc250DeviceProfileDmaAddressBits(profile));
    device->IommuExclusiveBlocking = 0;
    device->VidMmPteGen = 1;
    device->StopDone = TRUE; // No hardware start has been attempted yet.
    device->IhQuiet = TRUE;
    device->GfxStopQuiet = TRUE;
    device->PspStopQuiet = TRUE;
    device->GartStopQuiet = TRUE;
    device->Rotation = D3DKMDT_VPPR_IDENTITY;
    StartHealthInitialize(device);
    CuModeInitialize(device);
    DpmInitialize(device);
    SmuMetricsInitialize(device);
    CpuInitialize(device);
    InteropInitialize(device);
    SmuOwnerInitialize(&device->Smu);
    HwmonInitialize(&device->Hwmon);
    FanInitialize(device);
    DpAudioInitialize(device);
    ModesetInitialize(device);
    ConnectorInitialize(device);
    ConnectionChangeInitialize(device);
    OpmInitialize(device);                // BD-410: the OPM interface's lock
    QueryInterfaceInitialize(device);     // and the DxgkDdiQueryInterface log's
    ExInitializeFastMutex(&device->GartLock);
    KeInitializeMutex(&device->PspSessionLock,0);
    KeInitializeMutex(&device->DcnScanoutLock,0);      // BD-289: the flip target mapping of the CPU present blit
    ExInitializePushLock(&device->GfxPagingLock);
    KeInitializeSpinLock(&device->GfxAccessLock);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    KeInitializeSpinLock(&device->SensorLock);
    ExInitializeRundownProtection(&device->PhoenixKmdRundown);
    ExWaitForRundownProtectionRelease(&device->PhoenixKmdRundown);
#endif
    KeInitializeEvent(&device->GfxAccessDrained, NotificationEvent, TRUE);
    // KMD196: unsignalled, because nothing is held yet; a waiter clears it before every wait anyway.
    KeInitializeEvent(&device->GfxRetireEvent, NotificationEvent, FALSE);
    device->GfxAccessClosed = TRUE;
    *MiniportDeviceContext = device;
    GuardRecordAddDevice(PhysicalDeviceObject, NULL, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

NTSTATUS Bc250RemoveDevice(_In_ const PVOID MiniportDeviceContext)
{
    BC250_DEVICE* device = (BC250_DEVICE*)MiniportDeviceContext;

    if (!device || !AdapterOwnerIs(device->PhysicalDeviceObject)) return STATUS_SUCCESS;
    // Remove may follow a failed start without an ordinary StopDevice.
    if (!device->StopDone) (void)Bc250StopDevice(device);
    BoardMemoryStop(device);
    HangDetectorStop(device);     // idempotent; a remove without a stop still joins the thread and the timer
    CpuStop(device);        // before DpmStop: a trial's revert still needs the mailbox and the governor's busy share
    DpmStop(device);        // idempotent, like the detector: its thread runs this image's code
    SmuMetricsStop(device); // after DpmStop: the governor thread was the one reading the page
    FanStop(device, BC250_FAN_REASON_STOP);    // idempotent; the fan goes back to the board before the memory does
    StartHealthRemove(device);
    InteropRemove(device);  // the power callback must not find the device once its memory goes
    PagingJournalDetachAdapter(device); // clear adapter tags before pool address can be reused
    DisplayUnmapFramebuffer(device);
    IhRemove(device);
    ConnectorDestroy(device);
    // Keep admission closed until every cleanup above has completed. An unconfirmed stop also outlives this image
    // (guard.c GuardMarkStopUnconfirmed): a reload in the same boot must not start over engines nobody halted.
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    PhoenixKmdRemove(device);
#endif
    if (device->GpuStopUnconfirmed) GuardMarkStopUnconfirmed();
    GuardReleaseStartRecord(device->PhysicalDeviceObject);
    AdapterOwnerRelease(device->PhysicalDeviceObject, device->GpuStopUnconfirmed);
    ExFreePoolWithTag(device, BC250_TAG);
    return STATUS_SUCCESS;
}

static void NoteInterruptResource(_Inout_ BC250_DEVICE* Device);

// One field of the PCI configuration header. A longer one than *Value is refused with no read. A read that gives fewer
// bytes is a failure too. *Value is 0 then.
static NTSTATUS PnpReadConfig(_In_ const BC250_DEVICE* Device, ULONG Offset, ULONG Bytes, _Out_ ULONG* Value)
{
    ULONG value = 0, read = 0;
    NTSTATUS status;

    *Value = 0;
    if (Bytes > sizeof(value)) return STATUS_INVALID_PARAMETER;
    status = Device->Dxgk.DxgkCbReadDeviceSpace(Device->Dxgk.DeviceHandle, DXGK_WHICHSPACE_CONFIG, &value, Offset,
                                                Bytes, &read);
    if (NT_SUCCESS(status) && read != Bytes) status = STATUS_DEVICE_DATA_ERROR;
    if (NT_SUCCESS(status)) *Value = value;
    return status;
}

// The PCI id as configuration dword 0 holds it (vendor low, device high), for the per-IP decisions: the queue resets
// (asic_ip.h) and the capability row (gpu_capabilities.h, BD-332) of wddm.c, and the power-loss witness of power.c
// (BD-188 D-2). Before WddmStart, which reads PciId.
//
// The row was chosen at AddDevice from the text of Windows. The function itself must agree with the whole row: a read
// that fails, or one that gives another chip or another board, means that the function behind this device object is
// not the one that was admitted. The start then ends here, with nothing mapped.
static NTSTATUS PnpReadIdentity(_Inout_ BC250_DEVICE* Device)
{
    BC250_PCI_IDENTITY id;
    ULONG revision = 0, subsystem = 0;
    NTSTATUS status = PnpReadConfig(Device, FIELD_OFFSET(PCI_COMMON_HEADER, VendorID), sizeof(ULONG), &Device->PciId);
    const BOOLEAN chip =
        Device->PciId == ((ULONG)Device->Profile->PciVendor | (ULONG)Device->Profile->PciDevice << 16);

    // The rest of the header only of a chip that is the right one.
    if (NT_SUCCESS(status) && chip)
        status = PnpReadConfig(Device, FIELD_OFFSET(PCI_COMMON_HEADER, RevisionID), sizeof(UCHAR), &revision);
    if (NT_SUCCESS(status) && chip)
        status = PnpReadConfig(Device, FIELD_OFFSET(PCI_COMMON_HEADER, u.type0.SubVendorID), sizeof(ULONG), &subsystem);
    // The line of a refusal has the numbers that the function gave, and no zero for one that nobody read.
    if (!NT_SUCCESS(status)) {
        GuardLog("start: a read of the configuration header failed 0x%08X, refused before any mapping", status);
        return status;
    }
    id.Vendor = Device->PciId & 0xFFFFu;
    id.Device = Device->PciId >> 16;
    id.Subsystem = subsystem;
    id.Revision = revision;
    if (!chip) {
        GuardLog("start: PCI %04X:%04X does not match %s, refused before any mapping", id.Vendor, id.Device,
                 Device->Profile->ChipName);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (!Bc250DeviceProfileTakes(Device->Profile, &id)) {
        GuardLog("start: PCI %04X:%04X subsystem %08X revision %02X does not match %s, refused before any mapping",
                 id.Vendor, id.Device, id.Subsystem, id.Revision, Device->Profile->ChipName);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    Device->PciIdentity = id;
#endif
    (void)Ps5PlatformBind(Device);
    Device->DpAudio.AudN = Device->Profile->DefaultDpAudioN != 0ul ? Device->Profile->DefaultDpAudioN
                                                                   : BC250_DPAUDIO_AUD_N_DEFAULT;
    Device->PowerWitness = Bc250PowerWitnessOfDevice(Device->PciId);
    Device->PowerWitnessArmed = FALSE;
    GuardLog("start: PCI %04X:%04X subsystem %08X revision %02X", id.Vendor, id.Device, id.Subsystem, id.Revision);
    GuardLog("start: profile %s p=%lu d=%lu cu=%lu b=%lu w=%lu", Device->Profile->ChipName,
             (ULONG)Device->Profile->PlatformKind, (ULONG)Device->Profile->DisplayRoute,
             (ULONG)Device->Profile->CuUnlockPolicy, (ULONG)Device->Profile->BudgetPolicy, Device->PowerWitness);
    return STATUS_SUCCESS;
}

static void DisplayStartCounts(_In_ const BC250_DEVICE* Device, _Out_ PULONG Sources, _Out_ PULONG Children)
{
    const BC250_DISPLAY_INVENTORY inventory =
        Bc250DisplayStartInventory(Device->DisplayBackend, Device->DcnCaps);
    *Sources = inventory.Sources;
    *Children = inventory.Children;
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
static void PhoenixPublishStart(_Inout_ BC250_DEVICE* Device, _Out_ PULONG Sources, _Out_ PULONG Children)
{
    Device->Started = TRUE;
    PhoenixKmdSensorsStart(Device);
    DisplayStartCounts(Device, Sources, Children);
    StartHealthOutput(Device, Device->DisplayStart, ConnectorChildConnected(Device));
    StartHealthReady(Device, Device->FullWddm);
    (void)GuardConfirmStartDurable();
    GuardStage(StageStartDone);
    GuardRecordStartStarted(Device);
}
#endif

NTSTATUS Bc250StartDevice(_In_ const PVOID MiniportDeviceContext, _In_ PDXGK_START_INFO DxgkStartInfo,
                          _In_ PDXGKRNL_INTERFACE DxgkInterface, _Out_ PULONG NumberOfVideoPresentSources,
                          _Out_ PULONG NumberOfChildren)
{
    BC250_DEVICE* device = (BC250_DEVICE*)MiniportDeviceContext;
    NTSTATUS status;
    BOOLEAN displayBlankOwned = FALSE;

    *NumberOfVideoPresentSources = 0;
    *NumberOfChildren = 0;
    if (!device || !AdapterOwnerIs(device->PhysicalDeviceObject)) return STATUS_DEVICE_BUSY;
    if (InterlockedCompareExchange(&device->IommuExclusiveBlocking, 0, 0) != 0) {
        GuardLog("start: refused while IOMMU exclusive access active");
        return STATUS_DEVICE_BUSY;
    }
    // M455: durable admission belongs to StartDevice, not DriverEntry/AddDevice.
    // A failed commit must leave hardware untouched and the handoff retryable.
    status=DriverStateActivateDevice(device->PhysicalDeviceObject);
    if(!NT_SUCCESS(status))return status;
    WddmGateConsume();
    BoardMemoryIdentityClear(device);
    GuardStage(StageStartEnter);
    // KeepLog saves checkpoints to one file per episode in Logs under the shared directory.
    // In the lab, a recorded start also saves the result in the current episode with KeepLog off.
    // The command bc250kmd_cli state paths shows the directory.
    GuardLogKeepEpisode(L"start");
    // BD-122: from here on the registry record belongs to THIS attempt, whatever an earlier boot left behind, and
    // every exit below that does not reach a started device writes its reason into it (guard.c, StartRecord). The
    // refusal above this line is not one: it is a foreign or absent device object, which this driver does not own
    // and must leave no trace for.
    GuardRecordStartAttempt(device);
    device->InheritedSignalValid=FALSE;
    if (device->GpuStopUnconfirmed) {
        GuardLog("start refused: previous GPU stop is unconfirmed for this device object");
        GuardStartStep(device, L"PreviousStopUnconfirmed");
        // This exit fails the start as surely as the goto failed paths do, so it leaves the stage every reader of
        // LastStage and StageHistory keys off, and the record's documented "Stage 91 for a failure" holds here too.
        GuardStage(StageStartFailed);
        GuardRecordStartFailed(device, STATUS_DEVICE_HARDWARE_ERROR);
        return STATUS_DEVICE_HARDWARE_ERROR;
    }
    if (GuardStopUnconfirmedThisBoot()) {
        GuardLog("start refused: an earlier driver image of this boot left a GPU stop unconfirmed; restart Windows");
        GuardStartStep(device, L"EarlierImageStopUnconfirmed");
        GuardStage(StageStartFailed);
        GuardRecordStartFailed(device, STATUS_DEVICE_HARDWARE_ERROR);
        return STATUS_DEVICE_HARDWARE_ERROR;
    }

    status = GuardCheckAndCountStart(device, WddmFullTableSelected());
    if (!NT_SUCCESS(status))
    {
        GuardStage(StageRefusedByGuard);
        GuardStartStep(device, L"BootLoopGuard");
        GuardRecordStartRefused(device, status);
        return status;
    }
    GuardStage(StageStartGuardPassed);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    // Per-adapter lab paging ring start seed, once per nonce, after the guard counted this start; 0 otherwise.
    device->LabSdmaRingStart = GuardLabCommitPagingRingStart();
#endif
    device->StopDone=FALSE; // Only an admitted start may require hardware unwind.
    device->IhQuiet=TRUE;
    device->GfxStopQuiet=TRUE;
    device->PspStopQuiet=TRUE;
    device->GartStopQuiet=TRUE;
    device->GfxStopPrepared=FALSE;
    device->GartStopPrepared=FALSE;
    device->SourceVisible=FALSE;
    InterlockedExchange(&device->StartVisibilityPending,1);
    InterlockedExchange(&device->CommitBlankPending,0);
    device->DisplayReservationEnd=0;
    device->RuntimeFramebufferLength=0;
    device->RuntimePostValid=0;
    device->RuntimeDisplayChanged=0;
    device->DisplayStart=BC250_DISPLAY_START_UNKNOWN;  // BD-341: the acquire below sets it, before its first reader
    device->ColdScanoutBytes=0;
    device->FirmwarePipesHeld=0;
    ConnectorChildBegin(device);   // BD-341: before dxgkrnl can ask for the child relations of this start
    ConnectionChangeStartReset(device);
    DisplayLifecycleStartReset(device);

    StartHealthBegin(device,WddmFullTableSelected());
    CuModeBegin(device);
    device->StartInfo = *DxgkStartInfo;
    // dxgkrnl hands out the interface at the size of the version we asked for (WIN8), while this structure is
    // compiled at the newest layout: copy what was given, not what we could hold.
    RtlZeroMemory(&device->Dxgk, sizeof(device->Dxgk));
    RtlCopyMemory(&device->Dxgk, DxgkInterface, min((SIZE_T)DxgkInterface->Size, sizeof(device->Dxgk)));
    // The rest of the admission (ADR 0022): the resources from Windows first, because they need no access, then the
    // identity of the function itself, and then its hardware blocks.
    GuardStartStep(device, L"DxgkCbGetDeviceInformation");
    status = device->Dxgk.DxgkCbGetDeviceInformation(device->Dxgk.DeviceHandle, &device->DeviceInfo);
    if (!NT_SUCCESS(status)) goto failed;
    GuardStage(StageStartDeviceInfo);
    GuardStartStep(device, L"DeviceResources");
    status = MmioCheckResources(device);
    if (!NT_SUCCESS(status)) goto failed;
    GuardStartStep(device, L"DeviceIdentity");
    status = PnpReadIdentity(device);
    if (!NT_SUCCESS(status)) goto failed;
    GuardStartStep(device, L"DeviceInventory");
    status = InventoryAdmit(device);
    if (!NT_SUCCESS(status)) goto failed;
    if (Bc250StartProcedureOf(device->Profile) == BC250_PROCEDURE_NONE) {
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
        if (PhoenixKmdIsTargetProfile(device)) { status = PhoenixKmdStart(device); goto failed; }
#endif
        GuardLog("start: %s has no start procedure after inventory, refused",
                 (device->Profile != NULL && device->Profile->ChipName != NULL) ? device->Profile->ChipName : "unknown");
        status = STATUS_NOT_SUPPORTED;
        goto failed;
    }
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (Bc250StartProcedureOf(device->Profile) == BC250_PROCEDURE_GC_11_0_1) {
        LARGE_INTEGER qpcFreq;
        NoteInterruptResource(device);
        GuardStartStep(device, L"PhoenixKmdStart");
        status = PhoenixKmdStart(device);
        if (!NT_SUCCESS(status)) goto failed;
        if (!PhoenixKmdIsLiveWddm(device)) {
            status = STATUS_REQUEST_ABORTED;
            goto failed;
        }
        HardwareInfoWriteExplicit(device,
                                  L"AMD Radeon Graphics",
                                  L"AMD Radeon Graphics (GC 11.0.1)",
                                  L"Nagi (amdgpu-wddm)");
        (void)KeQueryPerformanceCounter(&qpcFreq);
        device->DcnQpcFrequency = qpcFreq.QuadPart;
        device->DisplayBackend = Bc250DisplayBackendSelectForProfile(
            (unsigned)device->Profile->DisplayRoute,
            device->Profile->DcnVersion,
            NULL);
        device->DcnCaps = NULL;
        GuardLog("display: phoenix backend %s (dcn_ver %u, route %u)",
                 Bc250DisplayBackendName(device->DisplayBackend),
                 device->Profile->DcnVersion,
                 (unsigned)device->Profile->DisplayRoute);
        WddmLevelStart(device);

        GuardStartStep(device, L"AcquirePostDisplayOwnership");
        status = device->Dxgk.DxgkCbAcquirePostDisplayOwnership(device->Dxgk.DeviceHandle, &device->Post);
        GuardStartStep(device, L"PostDisplayGeometry");
        GuardLog("post display acquired status 0x%08X %ux%u pitch %u format %u address %llX target %u", status,
                 device->Post.Width, device->Post.Height, device->Post.Pitch, (ULONG)device->Post.ColorFormat,
                 (ULONGLONG)device->Post.PhysicAddress.QuadPart, device->Post.TargetId);
        device->DisplayStart = Bc250DisplayStartClassify(status, device->Post.Width, device->Post.Height,
            device->Post.Pitch, (ULONGLONG)device->Post.PhysicAddress.QuadPart);
        GuardStartDisplay(device, device->DisplayStart);
        if (device->DisplayStart == BC250_DISPLAY_START_NO_POST) {
            RtlZeroMemory(&device->Post, sizeof(device->Post));
            GuardLog("post display: phoenix none (status 0x%08X)", status);
        }
        GuardStage(StageStartPostDisplayAcquired);

        if (device->DisplayStart == BC250_DISPLAY_START_INHERITED) {
            if (!PhoenixDcn314InitialPostCovered(device)) {
                GuardLog("display: Phoenix POST is outside the initial display ranges");
                status = STATUS_DEVICE_CONFIGURATION_ERROR;
                goto failed;
            }
            GuardStartStep(device, L"DisplayMapFramebuffer");
            status = DisplayMapFramebuffer(device);
            if (!NT_SUCCESS(status)) goto failed;
            GuardStage(StageStartFramebufferMapped);

            GuardStartStep(device, L"PhoenixDcn314Start");
            {
                NTSTATUS dcnStatus = PhoenixDcn314Start(device);
                if (NT_SUCCESS(dcnStatus)) {
                    NTSTATUS blankStatus = PhoenixPanelBeginStartup(device, &displayBlankOwned);
                    if (!NT_SUCCESS(blankStatus)) {
                        status = blankStatus;
                        goto failed;
                    }
                } else {
                    if (PhoenixDcn314HasFatalMutation(device)) {
                        GuardLog("display: phoenix dcn314 fatal hw mutation on start failure 0x%08X; refusing Phase 1 fallback",
                                 (ULONG)dcnStatus);
                        status = dcnStatus;
                        goto failed;
                    }
                    GuardLog("display: phoenix dcn314 start skipped/refused 0x%08X; keeping Phase 1 fallback",
                             (ULONG)dcnStatus);
                }
                if (device->DisplayBackend == BC250_DISPLAY_BACKEND_DCN_3_1_4 && !PhoenixDcn314IsActive(device)) {
                    if (displayBlankOwned || PhoenixDcn314HasFatalMutation(device)) {
                        status = STATUS_DEVICE_NOT_READY;
                        goto failed;
                    }
                    // Without DCN admission only the mapped GOP surface is owned. Reduce the
                    // inventory before publishing it or resolving the firmware target identity.
                    device->DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4_GOP;
                    device->VidPnFlipEnabled = FALSE;
                    device->DcnWriteEnabled = FALSE;
                    if (!DisplayRecordFirmwarePost(device)) {
                        status = STATUS_DEVICE_CONFIGURATION_ERROR;
                        goto failed;
                    }
                }
            }
        }

        GuardStartStep(device, L"WddmStart");
        status = WddmStart(device);
        if (!NT_SUCCESS(status)) {
            GuardStartFailureMark(device);
            goto failed;
        }

        GuardStartStep(device, L"PhoenixPagingStart");
        status = PhoenixPagingStart(device);
        if (!NT_SUCCESS(status)) {
            GuardStartFailureMark(device);
            goto failed;
        }

        if (device->DisplayStart == BC250_DISPLAY_START_INHERITED) {
            GuardStartStep(device, L"DisplayPrepareInheritedTiming");
            status = DisplayPrepareInheritedTiming(device);
            if (!NT_SUCCESS(status)) {
                GuardStartFailureMark(device);
                goto failed;
            }
        }
        GuardStage(StageStartMmioDone);

        InterlockedExchange(&device->RetainedPowerPhase, BC250_POWER_ACTIVE);
        {
            int iommuRc;
            ExAcquireFastMutex(&device->IommuLock);
            iommuRc = Bc250Wddm29SetAdapterStarted(&device->Iommu, 1u);
            InterlockedExchange(&device->IommuExclusiveBlocking, Bc250Wddm29ExclusiveBlocking(&device->Iommu));
            ExReleaseFastMutex(&device->IommuLock);
            if (iommuRc != BC250_WDDM29_OK) {
                GuardLog("start: phoenix refused while IOMMU exclusive access active (rc %d)", iommuRc);
                status = STATUS_DEVICE_BUSY;
                goto failed;
            }
        }
        PhoenixPublishStart(device, NumberOfVideoPresentSources, NumberOfChildren);
        return STATUS_SUCCESS;
    }
#endif
    {
        const BC250_DCN_CAPS* rawDcnCaps = Bc250DcnCapsForPciId(device->PciId);
        device->DisplayBackend = Bc250DisplayBackendSelect(
            device->Profile != NULL ? (unsigned)device->Profile->DisplayRoute : 0u,
            rawDcnCaps);
        device->DcnCaps = Bc250DisplayBackendHasDisplay(device->DisplayBackend) ? rawDcnCaps : NULL;
        GuardLog("display: backend %s (dcn_ver %u, route %u)",
                 Bc250DisplayBackendName(device->DisplayBackend),
                 rawDcnCaps != NULL ? rawDcnCaps->Version : 0u,
                 device->Profile != NULL ? (unsigned)device->Profile->DisplayRoute : 0u);
    }
    // The DXGK_DRIVERCAPS.WDDMVersion of this start (ADR 0019 stage B4): fixed before dxgkrnl first asks for it. It
    // needs the display backend and IP row, because an active display IP whose SetTimings state is NONE caps at 2.1.
    WddmLevelStart(device);
    BoardMemoryIdentityCapture(device);
    BoardProviderBind(device);

    // The firmware's mode and framebuffer, when it lit a display. M3 sets no mode of its own, so this is the display
    // the driver keeps. BD-341: a firmware that found no monitor at POST lights nothing, and Windows then hands over
    // no display (a failure or a zero geometry). That is not a reason to fail the start: the GPU is still there, and
    // Windows needs a started adapter to see a monitor that arrives later. The start then continues with no inherited
    // timing and no framebuffer. Render-only adapters (0 sources, 0 children) never take POST display ownership.
    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend))
    {
        RtlZeroMemory(&device->Post, sizeof(device->Post));
        device->DisplayStart = BC250_DISPLAY_START_NO_POST;
        GuardStartDisplay(device, device->DisplayStart);
        GuardLog("post display: skipped (display backend %s)", Bc250DisplayBackendName(device->DisplayBackend));
    }
    else
    {
        GuardStartStep(device, L"AcquirePostDisplayOwnership");
        status = device->Dxgk.DxgkCbAcquirePostDisplayOwnership(device->Dxgk.DeviceHandle, &device->Post);
        // Its own step: the firmware answered, and what it answered may have no display in it. That is a BIOS or
        // seamless-boot question, not a driver one, and the two must not read the same in the record.
        GuardStartStep(device, L"PostDisplayGeometry");
        // BD-090: what Windows handed over, logged before the check, so that the record of a start names it.
        // After a PnP stop this is what the release below returned (pnputil /restart-device), or zeros after it failed.
        GuardLog("post display acquired status 0x%08X %ux%u pitch %u format %u address %llX target %u", status,
                 device->Post.Width, device->Post.Height, device->Post.Pitch, (ULONG)device->Post.ColorFormat,
                 (ULONGLONG)device->Post.PhysicAddress.QuadPart, device->Post.TargetId);
        // BD-341: the one decision about the display side of this start (display_start.h). Everything below, and every
        // part of the driver after it, reads DisplayStart and not the geometry.
        device->DisplayStart = Bc250DisplayStartClassify(status, device->Post.Width, device->Post.Height,
            device->Post.Pitch, (ULONGLONG)device->Post.PhysicAddress.QuadPart);
        GuardStartDisplay(device, device->DisplayStart);
        if (device->DisplayStart == BC250_DISPLAY_START_NO_POST)
        {
            // Nothing of a partial answer is used: every reader of Post sees zeros, and none of them divides by them.
            RtlZeroMemory(&device->Post, sizeof(device->Post));
            GuardLog("post display: none (status 0x%08X); the start continues without an inherited display", status);
        }
        else
            GuardLog("post display %ux%u pitch %u format %u target %u", device->Post.Width, device->Post.Height,
                     device->Post.Pitch, (ULONG)device->Post.ColorFormat, device->Post.TargetId);
    }
    GuardStage(StageStartPostDisplayAcquired);

    if (device->DisplayStart == BC250_DISPLAY_START_INHERITED)
    {
        GuardStartStep(device, L"DisplayMapFramebuffer");
        status = DisplayMapFramebuffer(device);
        if (!NT_SUCCESS(status)) goto failed;
        GuardStage(StageStartFramebufferMapped);
    }

    NoteInterruptResource(device);
    MmioStart(device);      // maps nothing unless the registry gate is open; never fails the start
    GpuClockResolveDesc(
        device->Profile != NULL ? device->Profile->GcVersion : 0u,
        device->GpuCounterFreqKhz,
        device->Mmio != NULL ? 1 : 0,
        device->MmioLength,
        BC250_REG_SMUIO_GOLDEN_TSC_COUNT_UPPER_Cyan_Skillfish,
        BC250_REG_SMUIO_GOLDEN_TSC_COUNT_LOWER_Cyan_Skillfish,
        0,
        0u,
        &device->ClockTsc);
    if (device->DisplayStart == BC250_DISPLAY_START_NO_POST)
    {
        // No pipe of the firmware's to hold black: record what the pipe is instead, for the cold mode set, and
        // how much of the bottom of VRAM the firmware can still scan out of (amdgpu's rule), which the memory layout
        // keeps clear. Reads only, and only through the BAR5 mapping that MmioStart made for this start by its own
        // gate. With no mapping the answer is unknown, and the VGA allocation is kept clear.
        device->ColdScanoutBytes = (device->Mmio != NULL && Bc250DisplayBackendAllowsDcn201(device->DisplayBackend))
            ? ModesetReadColdPipe(device)
            : BC250_DISPLAY_START_VGA_ALLOCATION;
    }
    else
    {
        // WDDM 1.2 PnP start: keep sync, but send black regardless of the firmware surface's pixels.
        // A framebuffer clear cannot enforce that while another owner can still draw into it.
        GuardStartStep(device, L"StartDisplayBlank");
        status=DcnBeginStartVisibility(device,&displayBlankOwned);
        if (!NT_SUCCESS(status)) {
            // A read-only admission refusal must not make stop write to an unsupported firmware pipe.
            // No SMU/GPU/connector owner has started yet. Once a display write succeeds, keep BAR5 for unwind.
            if (!displayBlankOwned) MmioStop(device);
            goto failed;
        }
    }
    HwmonStart(device);     // the board's hardware monitor, read only; same rule, and gated to off
    // Set only after removing the legacy bc250rd mailbox writer. No implicit
    // fallback: full-WDDM startup requires this owner through SmuPrepareClock.
    // On non-BC-250 boards the native BC-250 mailbox owner is skipped cleanly.
    if (!device->Smu.BoardAllowed) {
        GuardLog("smu: native owner start skipped, board provider not admitted");
    } else if (GuardReadSetting(L"EnableNativeSmu",0)==1) {
        // The mailbox is in BAR5, so this owner needs EnableMmio. Without the mapping SmuOwnerStart can only answer
        // STATUS_INVALID_PARAMETER, and until 0.7.216.10 that refusal failed the whole device start: an install that
        // closed EnableMmio and left EnableNativeSmu open (BD-091) gave Code 43 with nothing in the registry naming
        // the cause. Say it in one line instead and start without the owner, which is what a closed EnableNativeSmu
        // does: no clock control and no metrics, and SmuPrepareClock refuses a full WDDM start by itself.
        if (device->Mmio==NULL)
            GuardLog("smu: native owner start skipped, EnableNativeSmu 1 with EnableMmio 0 (no BAR5 mapping)");
        else {
            GuardStartStep(device, L"SmuOwnerStart");
            status=SmuOwnerStart(&device->Smu,device->Mmio);
            GuardLog("smu: native owner start status 0x%08X",status);
            if (!NT_SUCCESS(status)) {
                GuardStartFailureMark(device);        // BD-122: the record's log lines end here, not after the cleanup
                // The common stop must restore visibility before it unmaps BAR5.
                goto failed;
            }
        }
    }
    VramStart(device);      // same rule
    if (device->DisplayStart == BC250_DISPLAY_START_NO_POST && device->VramEnabled)
    {
        // BD-341: the cold scan-out reserve at the bottom of VRAM must stay below the reserved tail at the top (the
        // GART, PSP and pool windows, bc250kmd.h). A stale pipe can give a reserve that reaches into the tail, and the
        // firmware could then scan out of memory that those owners write. Refuse the start, do not pass silently.
        const ULONGLONG topReserved = Bc250ResolveVramTopReserved(device->VramTopReserved, BC250_VRAM_TOP_RESERVED);
        GuardStartStep(device, L"ColdScanoutReserve");
        status = VramFirmwareRangeBelowTop(device, topReserved);
        if (!NT_SUCCESS(status)) {
            GuardLog("vram: cold scan-out reserve 0x%lX in the top 0x%llX of VRAM 0x%llX, status 0x%08X",
                     device->ColdScanoutBytes, topReserved, device->VramLength, (ULONG)status);
            GuardStartFailureMark(device);
            goto failed;
        }
    }
    {
        BC250_ATOM_FIRMWARE fw = {0};
        BC250_ATOM_STATUS fwReason = BC250_ATOM_ARGUMENT;
        if (NT_SUCCESS(AtomFirmwareCapture(device, &fw, &fwReason)))
            HardwareInfoWrite(device, fw.Image.Bytes, fw.Image.Length);
        else
            HardwareInfoWrite(device, NULL, 0);
        AtomFirmwareRelease(&fw);
    }
    if (Bc250DisplayBackendAllowsDcn201(device->DisplayBackend)) {
        status=ConnectorBufferPrepare(device);
        GuardLog("connector: handoff reservation status %08lX",(ULONG)status);
        // The hardware pointer's two surfaces, after the handoff buffer and before WddmStart lays out the segments. Never
        // fails the start (dcn_cursor.c).
        if (NT_SUCCESS(status)) (void)DcnCursorPrepare(device);
    }
    if (Bc250DisplayBackendHasDisplay(device->DisplayBackend)) {
        DisplayLogFramebufferSample(device);   // after VramStart, so the carve-out view exists when that gate is open
        // The sample keeps what firmware left. The logo keeps its default, but is drawn behind the startup blank;
        // only the later OS visibility request may expose a frame. Never fails the start (display.c).
        DisplayDrawBootLogo(device);
    }
    GartStart(device);      // same rule
    PspStart(device);       // same rule
    GpuMemStart(device);    // same rule
    GfxStart(device);       // same rule
    IhStart(device);        // same rule
    // WddmStart and GpuStartupInitialize name their own sub-steps inside this one (GuardStartSubStep).
    GuardStartStep(device, L"WddmStart");
    status = WddmStart(device);
    if (!NT_SUCCESS(status)) {
        // BD-122: the failure point, before the whole device is torn down below. The stop of a GPU that got this
        // far writes dozens of its own log lines, and the record keeps the 64 that lead up to here.
        GuardStartFailureMark(device);
        // The common failure path preserves teardown ordering and retained/quarantined ownership.
        goto failed;
    }
    // Capture once before dxgkrnl can enumerate modes or describe a primary.
    // A single immutable signal keeps those two contracts exactly consistent.
    // BD-341: without a firmware display there is no signal to capture, no mode list to build from it and no stream
    // to add audio to. InheritedSignalValid stays FALSE, and every VidPN path that needs it refuses by itself.
    if (device->DisplayStart == BC250_DISPLAY_START_INHERITED &&
        Bc250DisplayBackendAllowsDcn201(device->DisplayBackend))
    {
        GuardStartStep(device, L"DisplayPrepareInheritedTiming");
        status=DisplayPrepareInheritedTiming(device);
        if (!NT_SUCCESS(status)) {
            GuardStartFailureMark(device);        // BD-122: before the teardown of a GPU that started, as above
            goto failed;
        }
        if (device->DisplayBridgeOps != NULL && device->DisplayBridgeOps->Start != NULL) {
            NTSTATUS bridgeStatus = device->DisplayBridgeOps->Start(device, &device->DisplayBridgeContext);
            if (!NT_SUCCESS(bridgeStatus)) {
                GuardLog("start: external display bridge start 0x%08lX; keeping inherited display",
                         (ULONG)bridgeStatus);
                device->DisplayBridgeContext = NULL;
            }
        }
        // Display modes (modeset.c): the EDID over DP AUX, the monitor descriptor, the source mode list. After the
        // inherited timing, which is the native size, and before DP audio, which programs the EDID's audio data.
        // Never fails the start: without an EDID the driver offers the one inherited mode, as before.
        ModesetStart(device);
        // The seamless-boot point: the firmware's DP stream is now ours, and Linux adds audio to such a stream here
        // (link_dpms.c). Never fails the start; refuses and writes nothing unless its preconditions hold (dpaudio.c).
        HdmiLinkStartAudio(device,FALSE);
    } else if (Bc250DisplayBackendAllowsDcn201(device->DisplayBackend) &&
               device->DisplayBridgeOps != NULL && device->DisplayBridgeOps->Start != NULL) {
        NTSTATUS bridgeStatus = device->DisplayBridgeOps->Start(device, &device->DisplayBridgeContext);
        if (!NT_SUCCESS(bridgeStatus)) {
            GuardLog("start: external display bridge start (no-post) 0x%08lX", (ULONG)bridgeStatus);
            device->DisplayBridgeContext = NULL;
        }
    }
    GuardStage(StageStartMmioDone);

    InterlockedExchange(&device->RetainedPowerPhase,BC250_POWER_ACTIVE);
    // The initial admission keeps the inherited timing, with visibility held false. Subsequent HPD events
    // go through the passive owner and an OS-selected VidPN transaction.
    if (Bc250DisplayBackendAllowsDcn201(device->DisplayBackend)) {
        GuardStartStep(device, L"ConnectorStart");
        status=ConnectorStart(device);
        // A connector that cannot be admitted or planned has programmed nothing, so
        // the firmware's stream is still on the wire and the static inherited path
        // owns the display (connector.c, BD-169). Only a refusal of that path itself
        // leaves nothing to present, and that one still fails the start (#38).
        if (!NT_SUCCESS(status) && ConnectorRefusalKeepsDisplay(device)) {
            GuardLog("connector: start refused 0x%08lX; the static inherited path keeps the firmware stream",
                     (ULONG)status);
            status=STATUS_SUCCESS;
        }
        if (!NT_SUCCESS(status)) goto failed;
    }
    // Connector setup may replace the pipe. Recheck the final output before publishing a successful start.
    // BD-341: a start without a firmware display lit nothing and blanked nothing, so there is nothing to recheck.
    if (device->DisplayStart == BC250_DISPLAY_START_INHERITED)
    {
        GuardStartStep(device, L"StartDisplayBlankConfirm");
        status=DcnSetVisibility(device,FALSE);
        if (!NT_SUCCESS(status)) goto failed;
    }
    {
        int iommuRc;
        ExAcquireFastMutex(&device->IommuLock);
        iommuRc = Bc250Wddm29SetAdapterStarted(&device->Iommu, 1u);
        InterlockedExchange(&device->IommuExclusiveBlocking, Bc250Wddm29ExclusiveBlocking(&device->Iommu));
        ExReleaseFastMutex(&device->IommuLock);
        if (iommuRc != BC250_WDDM29_OK) {
            GuardLog("start: refused while IOMMU exclusive access active (rc %d)", iommuRc);
            status = STATUS_DEVICE_BUSY;
            goto failed;
        }
    }
    device->Started = TRUE;
    DisplayStartCounts(device, NumberOfVideoPresentSources, NumberOfChildren);
    // BD-343: the output state before the engines, so that the ready time of a start without output counts from
    // StartHealthReady, as a visible start's counts from its first visible mode.
    StartHealthOutput(device,device->DisplayStart,ConnectorChildConnected(device));
    StartHealthReady(device,device->FullWddm && GfxStartupResources(device,TRUE));
    // Last: it watches a started device, and it never fails the start (EnableHangBugcheck, hang.c).
    HangDetectorStart(device);
    // Before the governor, whose thread runs its step, and after the last point where the start can fail: it arms a
    // watchdog and a bugcheck callback. Never fails the start (fan.c).
    FanStart(device);
    // Before the governor, whose thread reads the table: the page and the gate (smu_metrics.c). Sends nothing.
    SmuMetricsStart(device);
    // Before the governor and the CPU surface, which take their envelope from it; never fails the start (oc_tier.c).
    OcTierStart(device);
    // After it: the governor starts from the floor the start set, and never fails the start (dpm.c).
    DpmStart(device);
    // After the governor: the CPU surface reads its settings and, if CpuTune is 1, starts its worker (cpu.c).
    CpuStart(device);
    BoardMemoryStart(device); // Read-only self-check; never fails display start.
    GuardStage(StageStartDone);
    GuardRecordStartStarted(device);      // BD-122: this start is not a reason for anything
    return STATUS_SUCCESS;

failed:
    // BD-122, first of all and before the cleanup: the failure point of every step that did not mark one itself.
    GuardLog("start: failing step status 0x%08X before display handoff", status);
    GuardStartFailureMark(device);
    if (!device->StopDone) (void)Bc250StopDevice(device);
    // The PnP start contract requires a usable GOP mode on failure. Do not report an ordinary refusal when
    // we touched display state but failed to return it to the next display driver.
    if (displayBlankOwned && device->PostDisplayStopAttempted && !NT_SUCCESS(device->PostDisplayStopStatus)) {
        GuardLog("start: display handoff failed 0x%08X after start failure 0x%08X",device->PostDisplayStopStatus,status);
        status=STATUS_GRAPHICS_STALE_MODESET;
    }
    BoardMemoryStop(device);
    BoardMemoryIdentityClear(device);
    StartHealthClose(device);
    GuardLog("start failed 0x%08X", status);
    GuardStage(StageStartFailed);
    // BD-122, last and after the existing cleanup, which is unchanged: Stage is then the 91 a tester's
    // start-confirm.log already prints, and the kept ring lines are the ones up to the mark taken above.
    GuardRecordStartFailed(device, status);
    return status;
}

// The IOMMU part of every stop: a refused orderly stop is forced, and the log names the state that refused.
static void IommuAdapterStop(_Inout_ BC250_DEVICE* Device)
{
    unsigned previousState, previousStarted;
    int result;

    ExAcquireFastMutex(&Device->IommuLock);
    previousState = Device->Iommu.State;
    previousStarted = Device->Iommu.AdapterStarted;
    result = Bc250Wddm29SetAdapterStarted(&Device->Iommu, 0u);
    if (result != BC250_WDDM29_OK) {
        (void)Bc250Wddm29ForceStopAdapter(&Device->Iommu, Bc250DeviceProfileDmaAddressBits(Device->Profile));
    }
    InterlockedExchange(&Device->IommuExclusiveBlocking, Bc250Wddm29ExclusiveBlocking(&Device->Iommu));
    ExReleaseFastMutex(&Device->IommuLock);
    if (result != BC250_WDDM29_OK) {
        GuardLog("stop: IOMMU exclusive state %u (started %u) handled on stop (rc %d)", previousState, previousStarted, result);
    }
}

NTSTATUS Bc250StopDevice(_In_ const PVOID MiniportDeviceContext)
{
    BC250_DEVICE* device = (BC250_DEVICE*)MiniportDeviceContext;
    BOOLEAN wasStarted;
    NTSTATUS connectorStatus;

    if (!device || !AdapterOwnerIs(device->PhysicalDeviceObject)) return STATUS_SUCCESS;
    BoardMemoryStop(device);
    // BD-090. When DxgkDdiStopDeviceAndReleasePostDisplayOwnership fails, dxgkrnl calls DxgkDdiStopDevice after it
    // (plug-and-play--pnp--start-and-stop-cases.md, "or after a call to DxgkDdiStopDeviceAndReleasePostDisplay-
    // Ownership fails"). The release already ran this whole teardown; a second pass would restore DCN through an
    // unmapped BAR5 and stop every block twice. The teardown is complete, so the second call only reports success.
    if (device->StopDone) {
        GuardLog("stop: teardown already done by the post-display release");
        return STATUS_SUCCESS;
    }
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (PhoenixKmdIsActive(device) || device->PhoenixKmd != NULL) {
        PhoenixKmdSensorsStop(device);
        PhoenixPanelDrainDevice(device);
        wasStarted = device->Started;
        InterlockedExchange(&device->StartVisibilityPending, 0);
        InterlockedExchange(&device->CommitBlankPending, 0);
        GuardRecordStopBegin(device);
        GuardStage(StageStopEnter);
        GuardLogKeepEpisode(L"stop");
        device->InheritedSignalValid = FALSE;
        device->SystemDisplayReady = FALSE;
        device->Started = FALSE;
        device->ModeActive = FALSE;
        device->SourceVisible = FALSE;
        device->CommitSeen = FALSE;
        device->PresentSeen = FALSE;
        device->PostDisplayStopAttempted = FALSE;
        device->PostDisplayStopStatus = STATUS_SUCCESS;
        if (PhoenixKmdIsLiveWddm(device) || device->Wddm != NULL) {
            PhoenixPagingStop(device);
            WddmStop(device);
            PagingJournalDetachAdapter(device);
            InteropStop(device);
        }
        if (!device->PostDisplayStopAttempted) {
            device->PostDisplayStopStatus = DcnStop(device);
            device->PostDisplayStopAttempted = TRUE;
        }
        DisplayUnmapFramebuffer(device);
        Bc250DisplayLifecycleSetFence(&device->DisplayLifecycle, BC250_DISPLAY_FENCE_STOPPED);
        RtlZeroMemory(&device->WddmAperture, sizeof(device->WddmAperture));
        device->WddmApertureRequest = 0;
        device->VramEnabled = FALSE;
        device->VramWriteEnabled = FALSE;
        device->VramTopReserved = 0;
        device->GpuCounterFreqKhz = 0;
        RtlZeroMemory(&device->ClockTsc, sizeof(device->ClockTsc));
        device->DisplayBackend = BC250_DISPLAY_BACKEND_NONE;
        device->DcnCaps = NULL;
        device->DmaRemappingActive = FALSE;
        IommuAdapterStop(device);
        if (device->PhoenixCaps != NULL) {
            ExFreePoolWithTag(device->PhoenixCaps, BC250_TAG);
            device->PhoenixCaps = NULL;
        }
        (void)PhoenixKmdStop(device);
        device->StopDone = TRUE;
        if (wasStarted) GuardReleaseStart(device);
        GuardStage(StageStopDone);
        GuardRecordStopDone(device);
        GuardLogKeep();
        return STATUS_SUCCESS;
    }
#endif
    // The next display owner needs a visible handoff. This also unwinds a failed start before the first OS TRUE.
    InterlockedExchange(&device->StartVisibilityPending,0);
    InterlockedExchange(&device->CommitBlankPending,0);
    if (Bc250DisplayBackendAllowsDcn201(device->DisplayBackend))
        DcnCursorStop(device);  // the hardware pointer off before any owner below changes the pipe (dcn_cursor.c)
    wasStarted=device->Started;
    HangDetectorStop(device);     // first: a stop may legitimately wait, and the detector must not judge it
    GuardRecordStopBegin(device); // closes health and saves the pre-teardown log without KeepLog
    GuardStage(StageStopEnter);
    // The stop starts a separate episode. With KeepLog off, the only text file for a recorded
    // lab start can belong to the stop that unwinds it.
    GuardLogKeepEpisode(L"stop");
    connectorStatus=Bc250DisplayBackendAllowsDcn201(device->DisplayBackend) ? ConnectorStop(device) : STATUS_SUCCESS; // drains passive work before any MMIO/power teardown
    device->InheritedSignalValid=FALSE;
    CpuStop(device);        // first: a trial's revert needs the mailbox, which SmuOwnerStop below takes away
    DpmStop(device);        // the floor while the owner is still online, then no governor tick
    SmuMetricsStop(device); // after DpmStop: no tick reads the page any more
    FanStop(device, BC250_FAN_REASON_STOP);    // after DpmStop (no step runs), before HwmonStop: the fan to the board
    HwmonStop(&device->Hwmon);  // after DpmStop: the governor thread is the one that samples it
    if (Bc250DisplayBackendAllowsDcn201(device->DisplayBackend))
        DpAudioStop(device);        // before WddmStop/DcnStop, with BAR5 mapped: the next owner inherits AUDIO_ENABLED 0
    if (device->DisplayBridgeOps != NULL && device->DisplayBridgeOps->Stop != NULL) {
        device->DisplayBridgeOps->Stop(device, device->DisplayBridgeContext);
    }
    device->DisplayBridgeContext = NULL;
    device->DisplayBridgeOps = NULL;
    if (Bc250DisplayBackendAllowsDcn201(device->DisplayBackend))
        HdmiLinkStop(device);       // restore the inherited DVI encoder before BAR5 or power goes away
    SmuOwnerStop(&device->Smu); // join clients before any engine/translation teardown
    BoardProviderUnbind(device); // Only after fan hand-back and the final mailbox client.
    BoardMemoryIdentityClear(device);
    device->SystemDisplayReady=FALSE;
    device->PostDisplayStopAttempted=FALSE;
    device->PostDisplayStopStatus=STATUS_DEVICE_NOT_READY;
    device->Started = FALSE;
    device->ModeActive = FALSE;
    device->SourceVisible = FALSE;      // so that the next start writes its own first-commit and first-present breadcrumbs
    device->CommitSeen = FALSE;
    device->PresentSeen = FALSE;
    WddmStop(device);       // first: it logs what dxgkrnl called, and nothing below it is allowed to have run
    PagingJournalDetachAdapter(device); // prevent a later start from stamping pre-stop records
    InteropStop(device);    // an orderly stop ends the GPU DWM session: its marker goes (registry only)
    // Display-only starts have no WDDM object and therefore no WddmStop restore.
    if (!device->PostDisplayStopAttempted) {
        device->PostDisplayStopStatus=DcnStop(device);
        device->PostDisplayStopAttempted=TRUE;
    }
    {
        NTSTATUS displayRestore, encoderRestore;
        displayRestore=device->PostDisplayStopStatus;
        encoderRestore=Bc250DisplayBackendAllowsDcn201(device->DisplayBackend) ? HdmiLinkRelease(device) : STATUS_SUCCESS;
        if (!NT_SUCCESS(encoderRestore)) device->PostDisplayStopStatus=STATUS_DEVICE_DATA_ERROR;
        if (!NT_SUCCESS(connectorStatus)) device->PostDisplayStopStatus=connectorStatus;
        // BD-090: the three results that decide the display handoff, in one line of the stop's kept file.
        GuardLog("stop: display handoff restore %08lX hdmi %08lX connector %08lX result %08lX", (ULONG)displayRestore,
                 (ULONG)encoderRestore, (ULONG)connectorStatus, (ULONG)device->PostDisplayStopStatus);
    }
    IhStop(device);         // no interrupt of ours from here on
    GfxPrepareStop(device); // halt engines, retain storage through firmware/translation retirement
    PspStop(device);
    GartPrepareStop(device);
    GfxStop(device);        // destroy storage while the GART owner/table remain available
    GartStop(device);       // final firmware restore and owner destruction
    if (device->FullWddm && Bc250DeviceProfileHasCyanSkillfishMmio(device->Profile))
        GfxTraceRlcState(device,"after-gart-stop");
    VramStop(device);
    device->DmaRemappingActive = FALSE;
    IommuAdapterStop(device);
    device->GpuCounterFreqKhz = 0;
    RtlZeroMemory(&device->ClockTsc, sizeof(device->ClockTsc));
    device->VramTopReserved = 0;
    device->DisplayBackend = BC250_DISPLAY_BACKEND_NONE;
    device->DcnCaps = NULL;
    if (device->PhoenixCaps != NULL) {
        ExFreePoolWithTag(device->PhoenixCaps, BC250_TAG);
        device->PhoenixCaps = NULL;
    }
    ConnectorBufferRelease(device);
    MmioStop(device);
    DisplayUnmapFramebuffer(device);
    Bc250DisplayLifecycleSetFence(&device->DisplayLifecycle, BC250_DISPLAY_FENCE_STOPPED);
    device->StopDone=TRUE;
    // BD-090: an orderly stop of a start that completed gives its boot-guard count back in a boot that was once
    // confirmed healthy (guard.c). A start that failed calls this function with Started still FALSE: it keeps it.
    if (wasStarted) GuardReleaseStart(device);
    GuardStage(StageStopDone);
    GuardRecordStopDone(device);
    // Last, so that the file holds the stop as well. Does nothing unless KeepLog is 1 (Data key of the active state
    // generation): dxgkrnl may end a full WDDM start by itself and unload the driver after, ring and all (E16 run 1).
    GuardLogKeep();
    return STATUS_SUCCESS;
}

// PnP stop with the screen kept: report the mode we leave behind so that the next owner (Basic Display on a
// rollback, this driver again after pnputil /restart-device) can continue on the same framebuffer.
NTSTATUS Bc250StopDeviceAndReleasePostDisplayOwnership(_In_ PVOID MiniportDeviceContext,
                                                       _In_ D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
                                                       _Out_ PDXGK_DISPLAY_INFORMATION DisplayInfo)
{
    static const char* const linkAction[BC250_LINK_HANDOFF_ACTIONS]={"static","active","no-sink","suspended",
                                                                      "no-target","enabled","enable-failed"};
    BC250_DEVICE* device = (BC250_DEVICE*)MiniportDeviceContext;
    BC250_LINK_HANDOFF handoff;
    ULONG defaultChild;
    NTSTATUS status;

    // TargetId: one active output; the actual id is returned below.
    RtlZeroMemory(DisplayInfo,sizeof(*DisplayInfo));
    if (!device || !AdapterOwnerIs(device->PhysicalDeviceObject)) return STATUS_DEVICE_NOT_READY;
    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) {
        GuardLog("post-display release: skipped (display backend %s)", Bc250DisplayBackendName(device->DisplayBackend));
        (void)Bc250StopDevice(MiniportDeviceContext);
        GuardLogKeep();
        return STATUS_NOT_SUPPORTED;
    }
    defaultChild = Bc250DisplayChildUid(device->DisplayBackend, device->DcnCaps);
    // BD-090: the release's own lines, in the ring and so in the stop's kept file. After a pnputil restart that
    // leaves a black screen, the first question is whether dxgkrnl called this function at all.
    GuardLog("post-display release: target %lu started %u runtime changed %ld valid %ld", (ULONG)TargetId,
             (UINT)device->Started, InterlockedCompareExchange(&device->RuntimeDisplayChanged,0,0),
             InterlockedCompareExchange(&device->RuntimePostValid,0,0));
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    PhoenixPanelDrainDevice(device);
#endif
    // The next owner needs a visible handoff: the startup hold (BD-179) ends here, before the target below.
    InterlockedExchange(&device->StartVisibilityPending,0);
    InterlockedExchange(&device->CommitBlankPending,0);
    RtlZeroMemory(&handoff,sizeof(handoff));
    handoff.Action=BC250_LINK_HANDOFF_STATIC;
    if (Bc250DisplayBackendAllowsDcn201(device->DisplayBackend)) {
        // The next owner gets no hardware pointer of ours, and the link the handoff may enable below does not bring it back.
        DcnCursorStop(device);
        // dispmprt.md, required steps 2, 5 and 6 (connector_link.c, ConnectorLinkHandoff): a target with no display
        // connected answers STATUS_NOT_SUPPORTED, and a link that an OS or a physical detach turned off gets a target
        // again, black, on the reserved buffer. Before the teardown, which takes the writer and BAR5 away.
        StartHealthEnter(device);
        (void)ConnectorLinkHandoff(device,&handoff);
        StartHealthLeave(device);
    }
    GuardLog("post-display release: link %s detached-mode %lu timing %lux%lu %lu kHz status %08lX",
             handoff.Action<BC250_LINK_HANDOFF_ACTIONS?linkAction[handoff.Action]:"?",handoff.Detached,
             handoff.Width,handoff.Height,handoff.PixelKhz,(ULONG)handoff.Status);
    // WDDM 1.2 (plug-and-play--pnp--start-and-stop-cases.md): the surface the pipe scans out when this call returns
    // must be filled with black before source visibility goes TRUE. That surface is the POST framebuffer
    // (DcnRestorePostDisplay below puts the scanout back on it), which the memory segment is carved clear of
    // (VramFramebufferOffset), so nothing of ours lives in it. While DWM's primary is scanned out the fill is not
    // visible; without it the next owner shows whatever picture that surface last held until its first frame.
    if (device->Framebuffer != NULL && device->FramebufferLength != 0)
        RtlZeroMemory(device->Framebuffer, device->FramebufferLength);
    if (device->RuntimePostValid && device->RuntimeFramebuffer != NULL &&
        device->RuntimeFramebufferLength != 0)
        RtlZeroMemory(device->RuntimeFramebuffer,device->RuntimeFramebufferLength);
    // Local dispmprt contract: failure makes dxgkrnl call ordinary StopDevice.
    // Never publish a framebuffer that DCN failed to latch. Ordinary StopDevice
    // still finishes teardown and returns its own completion result.
    status=Bc250StopDevice(MiniportDeviceContext);
    if (NT_SUCCESS(status) && handoff.Action==BC250_LINK_HANDOFF_NO_SINK) status=STATUS_NOT_SUPPORTED;
    else if (NT_SUCCESS(status)) status=device->PostDisplayStopStatus;
    {
        const BOOLEAN useRuntime = device->RuntimePostValid != 0;
        const DXGK_DISPLAY_INFORMATION* srcPost = useRuntime ? &device->RuntimePost : &device->Post;
        BC250_POST_HANDOVER_QUERY query;
        unsigned long verifiedTarget = 0ul;
        int handover = BC250_POST_HANDOVER_OK;

        RtlZeroMemory(&query, sizeof(query));
        query.RequestedTargetId = (ULONG)TargetId;
        query.FallbackTargetId = defaultChild;
        query.HasFirmwarePost = (device->DisplayStart != BC250_DISPLAY_START_NO_POST) ? 1 : 0;
        query.RuntimePostValid = useRuntime ? 1 : 0;
        query.Width = srcPost->Width;
        query.Height = srcPost->Height;
        query.Pitch = srcPost->Pitch;
        query.ColorFormat = (ULONG)srcPost->ColorFormat;
        query.PhysicalAddress = (ULONGLONG)srcPost->PhysicAddress.QuadPart;
        if (NT_SUCCESS(status)) {
            handover = Bc250PostTargetResolveHandover(&device->DisplayLifecycle.PostTarget, &query, &verifiedTarget);
            if (handover != BC250_POST_HANDOVER_OK) status = STATUS_NOT_SUPPORTED;
        }
        if (NT_SUCCESS(status)) {
            *DisplayInfo = *srcPost;
            DisplayInfo->TargetId = verifiedTarget;
            GuardLog("post-display release: handed back %s %ux%u pitch %u address %llX target %u",
                     useRuntime ? "runtime" : "firmware", DisplayInfo->Width, DisplayInfo->Height,
                     DisplayInfo->Pitch, (ULONGLONG)DisplayInfo->PhysicAddress.QuadPart, DisplayInfo->TargetId);
        } else {
            GuardLog("post-display release: handed back nothing, status %08lX: %s", (ULONG)status,
                     Bc250PostHandoverFailureText(handoff.Action, BC250_LINK_HANDOFF_NO_SINK,
                                                  BC250_LINK_HANDOFF_FAILED, handover,
                                                  device->DisplayStart == BC250_DISPLAY_START_NO_POST ? 1 : 0));
        }
    }
    // A second keep of the same stop episode: it appends these lines to the file that the stop above wrote.
    GuardLogKeep();
    return status;
}

void Bc250ResetDevice(_In_ const PVOID MiniportDeviceContext)
{
    // Called at high IRQL on the way to a bugcheck or hibernate. The timing never changes; a smaller source mode
    // (modeset.c) changed the viewport and scaler of pipe 0, so the firmware surface and the native shape go back
    // here, with checked MMIO and bounded stalls only, as SystemDisplayEnable does. The case fan is the other thing
    // this driver takes from the board, so it goes back here too, with port writes only (fan.c).
    BC250_DEVICE* device = (BC250_DEVICE*)MiniportDeviceContext;

    if (device == NULL || !AdapterOwnerIs(device->PhysicalDeviceObject)) return;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (PhoenixKmdIsTargetProfile(device) || device->PhoenixKmd != NULL) {
        if (PhoenixDcn314IsActive(device)) {
            (void)PhoenixDcn314RestorePostDisplaySerialized(device);
        }
        return;
    }
#endif
    if (Bc250DisplayBackendAllowsDcn201(device->DisplayBackend) &&
        !Bc250DisplayZeroMmioBlocked(InterlockedCompareExchange(&device->RetainedPowerPhase, 0, 0),
                                     device->DisplayLifecycle.AccessLostFence, 0)) {
        DcnCursorOffQuiet(device);      // the hardware pointer is ours too: register writes only (dcn_cursor.c)
        if (device->Modeset.PipeChanged || device->RuntimeDisplayChanged)
        {
            (void)DcnRestorePostDisplaySerialized(device);
            ModesetRestoreQuiet(device);
        }
    }
    FanResetDevice(device);
}

NTSTATUS Bc250DispatchIoRequest(_In_ const PVOID MiniportDeviceContext, _In_ ULONG VidPnSourceId,
                                _In_ PVIDEO_REQUEST_PACKET VideoRequestPacket)
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(VidPnSourceId);
    UNREFERENCED_PARAMETER(VideoRequestPacket);
    return STATUS_NOT_SUPPORTED;
}

// What Windows assigned: a message (INF, MessageSignaledInterruptProperties) or the line. For the log and the IH state.
static void NoteInterruptResource(_Inout_ BC250_DEVICE* Device)
{
    PCM_RESOURCE_LIST list = Device->DeviceInfo.TranslatedResourceList;
    ULONG i, j, found = 0;

    InterlockedExchange(&Device->InterruptCount, 0);
    for (i = 0; list != NULL && i < list->Count; i++)
    {
        PCM_PARTIAL_RESOURCE_LIST partial = &list->List[i].PartialResourceList;
        for (j = 0; j < partial->Count; j++)
        {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &partial->PartialDescriptors[j];
            if (d->Type != CmResourceTypeInterrupt) continue;
            found++;
            Device->InterruptIsMessage = (d->Flags & CM_RESOURCE_INTERRUPT_MESSAGE) != 0;
            Device->InterruptVector = Device->InterruptIsMessage ? d->u.MessageInterrupt.Translated.Vector : d->u.Interrupt.Vector;
            GuardLog("interrupt resource %u: %s, vector 0x%X, flags 0x%X", found, Device->InterruptIsMessage ? "message" : "line",
                     Device->InterruptVector, (ULONG)d->Flags);
        }
    }
    if (found == 0) GuardLog("no interrupt resource");
}

// The display path enables no interrupt source; the two this driver ever enables are the IH ring (ih.c, behind
// its gate) and, since 0.7.24 (ADR 0011 point 3 step 3), OTG0's VUPDATE_NO_LOCK (dcn.c's DcnVsyncInterrupt,
// behind EnableVidPnFlip) - independent of each other and of GartLock (dcn.c's registers are not on any
// GART/PSP/GFX/IH sequence's set). Everything else that fires on a shared line is not ours. Both are called on
// every interrupt regardless of what the other found, so neither can suppress the other's ack or DPC request.
BOOLEAN Bc250InterruptRoutine(_In_ const PVOID MiniportDeviceContext, _In_ ULONG MessageNumber)
{
    BC250_DEVICE* device = (BC250_DEVICE*)MiniportDeviceContext;
    BOOLEAN ih, vsync, hpd;

    ProgressEnter(ProgressSiteIsr);     // interlocked stores only (hang.c): allowed at DIRQL
    InterlockedExchange64(&device->InterruptLastTime, (LONG64)KeQueryInterruptTime());
    InterlockedIncrement(&device->InterruptCount);
    InterlockedExchange(&device->LastMessageNumber, (LONG)MessageNumber);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (PhoenixKmdIsActive(device)) {
        BOOLEAN handled = PhoenixKmdInterrupt(device, MessageNumber);
        ProgressExit(ProgressSiteIsr, (LONG)MessageNumber);
        return handled;
    }
#endif
    ih = IhInterrupt(device);
    vsync = DcnVsyncInterrupt(device);
    hpd = ConnectorInterrupt(device);
    ProgressExit(ProgressSiteIsr, (LONG)MessageNumber);
    return ih || vsync || hpd;
}

void Bc250DpcRoutine(_In_ const PVOID MiniportDeviceContext)
{
    ProgressEnter(ProgressSiteDeviceDpc);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    {
        BC250_DEVICE* phxDevice = (BC250_DEVICE*)MiniportDeviceContext;
        if (phxDevice != NULL && (PhoenixKmdIsTargetProfile(phxDevice) || phxDevice->PhoenixKmd != NULL)) {
            if (PhoenixKmdIsActive(phxDevice)) {
                PhoenixKmdDpc(phxDevice);
                if (PhoenixKmdIsLiveWddm(phxDevice)) {
                    WddmDcnVsync(phxDevice);
                    WddmFlipFaultDpc(phxDevice);
                    WddmDpc(phxDevice);
                }
            }
            ProgressExit(ProgressSiteDeviceDpc, 0);
            return;
        }
    }
#endif
    IhDpc((BC250_DEVICE*)MiniportDeviceContext);
    // Wave 7A: poll GFX, Paging, and Compute fences without queueing a second ReportDpc; WddmDpc below publishes
    // pending completions inline and pairs them with a single DxgkCbNotifyDpc in this same DPC pass.
    WddmGpuFencesFromDpc((BC250_DEVICE*)MiniportDeviceContext);
    // ADR 0011 point 3 step 3: the hardware vsync's own report, same shape - a no-op unless Otg[k].PendingAckGen
    // says an interrupt found a real VUPDATE_NO_LOCK event since the last time this ran.
    if (Bc250DisplayBackendAllowsDcn201(((BC250_DEVICE*)MiniportDeviceContext)->DisplayBackend)) {
        if (IhTakeVsync((BC250_DEVICE*)MiniportDeviceContext))
            DcnVsyncFromVector((BC250_DEVICE*)MiniportDeviceContext);
        WddmDcnVsync((BC250_DEVICE*)MiniportDeviceContext);
        DcnCursorPlaneDpc((BC250_DEVICE*)MiniportDeviceContext); // a scaled plane can change under a stationary pointer
    }
    // BD-170 r6: E5's notification and drain record, a no-op unless E5 queued this DPC (wddm.c's WddmFlipFault).
    WddmFlipFaultDpc((BC250_DEVICE*)MiniportDeviceContext);
    WddmDpc((BC250_DEVICE*)MiniportDeviceContext);      // returns at once unless the full table is in use
    if (Bc250DisplayBackendAllowsDcn201(((BC250_DEVICE*)MiniportDeviceContext)->DisplayBackend))
        ConnectorDpc((BC250_DEVICE*)MiniportDeviceContext);
    ProgressExit(ProgressSiteDeviceDpc, 0);
}

NTSTATUS Bc250QueryChildRelations(_In_ const PVOID MiniportDeviceContext,
                                  _Inout_updates_bytes_(ChildRelationsSize) PDXGK_CHILD_DESCRIPTOR ChildRelations,
                                  _In_ ULONG ChildRelationsSize)
{
    BC250_DEVICE* device = (BC250_DEVICE*)MiniportDeviceContext;
    ULONG hpd, children, required, i;
    if (!device || !ChildRelations) return STATUS_INVALID_PARAMETER;
    children = Bc250DisplayStartInventory(device->DisplayBackend, device->DcnCaps).Children;
    // Write only the advertised entries and one zero terminator, even for a reused buffer.
    required = (children + 1u) * (ULONG)sizeof(*ChildRelations);
    if (ChildRelationsSize < required) return STATUS_BUFFER_TOO_SMALL;
    RtlZeroMemory(ChildRelations, required);
    if (!children) return STATUS_SUCCESS;
    hpd = ConnectorChildHpd((BC250_DEVICE*)MiniportDeviceContext);
    for (i = 0u; i < children; i++) {
        ChildRelations[i].ChildDeviceType = TypeVideoOutput;
        ChildRelations[i].ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness = D3DKMDT_MOA_NONE;
        ChildRelations[i].ChildCapabilities.Type.VideoOutput.SupportsSdtvModes = FALSE;
        ChildRelations[i].AcpiUid = i;
        ChildRelations[i].ChildUid = BC250_DISPLAY_FIRST_UID + i;
        if (i == 0u) {
            // The connector owns the answer (ConnectorChildHpd, display_start.h).
            ChildRelations[i].ChildCapabilities.HpdAwareness =
                hpd == BC250_CHILD_HPD_INTERRUPTIBLE ? HpdAwarenessInterruptible :
                hpd == BC250_CHILD_HPD_POLLED ? HpdAwarenessPolled : HpdAwarenessAlwaysConnected;
            ChildRelations[i].ChildCapabilities.Type.VideoOutput.InterfaceTechnology = ConnectorChildTechnology(device);
        } else {
            ChildRelations[i].ChildCapabilities.HpdAwareness = HpdAwarenessInterruptible;
            ChildRelations[i].ChildCapabilities.Type.VideoOutput.InterfaceTechnology = D3DKMDT_VOT_DISPLAYPORT_EXTERNAL;
        }
    }
    if (((BC250_DEVICE*)MiniportDeviceContext)->Modeset.InheritedFixed)
        GuardLog("display: inherited child reported uid %lu count %lu hpd %u interface %u",
            ChildRelations[0].ChildUid, children, (UINT)ChildRelations[0].ChildCapabilities.HpdAwareness,
            (UINT)ChildRelations[0].ChildCapabilities.Type.VideoOutput.InterfaceTechnology);
    ConnectorChildRecord((BC250_DEVICE*)MiniportDeviceContext, BC250_CHILD_EVENT_RELATIONS, FALSE, (LONG)hpd,
        STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

NTSTATUS Bc250QueryChildStatus(_In_ const PVOID MiniportDeviceContext, _Inout_ PDXGK_CHILD_STATUS ChildStatus,
                               _In_ BOOLEAN NonDestructiveOnly)
{
    BC250_DEVICE* device = (BC250_DEVICE*)MiniportDeviceContext;
    UNREFERENCED_PARAMETER(NonDestructiveOnly);

    // This buffer belongs to dxgkrnl and is sized for the version this driver declares, WIN8. DXGK_CHILD_STATUS
    // grows from 12 to 16 bytes at WDDM 1.3 and later, where the union gains its Miracast arm
    // (dispmprt.h:338-343), and this driver's compiled view of the structure is the larger one. So: write only
    // inside the first 12 bytes, which is what the two arms below do, and never zero, copy or assign the whole
    // structure - that would write past the end of what dxgkrnl allocated.
    if (!device || !ChildStatus ||
        !Bc250DisplayHasChild(device->DisplayBackend, device->DcnCaps, ChildStatus->ChildUid))
        return STATUS_INVALID_PARAMETER;
    switch (ChildStatus->Type)
    {
    case StatusConnection:
    {
        // Computed into a local and written once: see the size rule above.
        BOOLEAN connected;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
        if (ChildStatus->ChildUid == (BC250_DISPLAY_FIRST_UID + 1u) &&
            device->DisplayBackend == BC250_DISPLAY_BACKEND_DCN_3_1_4) {
            connected = PhoenixDcn314ExternalConnected(device);
        } else
#endif
        {
            connected = ConnectorChildConnected((BC250_DEVICE*)MiniportDeviceContext);
        }
        ChildStatus->HotPlug.Connected = connected;
        // BD-341: kept and logged, because "Windows has no monitor" starts with this answer.
        ConnectorChildRecord((BC250_DEVICE*)MiniportDeviceContext, BC250_CHILD_EVENT_STATUS, connected, -1,
                             STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
    case StatusRotation:
        ChildStatus->Rotation.Angle = 0;
        return STATUS_SUCCESS;
    case StatusUninitialized:
    case StatusMiracastConnection:
    default:
        return STATUS_NOT_SUPPORTED;
    }
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
// Build a valid 128-byte VESA E-EDID 1.4 base block from the live inherited UEFI GOP geometry so
// Windows Monitor.sys and HLK DisplayGathererOneCore (which dereferences NULL when a connected
// VidPn target has zero EDID blocks) observe a real descriptor before M6 DCN 3.1.4 eDP AUX lands.
static BOOLEAN Bc250BuildInheritedGopEdid(_In_ ULONG Width, _In_ ULONG Height, _In_ USHORT ProductId,
                                          _Out_writes_bytes_(BC250_EDID_BLOCK) UCHAR* OutEdid)
{
    static const UCHAR kHeader[8] = { 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u };
    static const UCHAR kChroma[10] = { 0xEEu, 0x91u, 0xA3u, 0x54u, 0x4Cu, 0x99u, 0x26u, 0x0Fu, 0x50u, 0x54u };
    static const UCHAR kNameDesc[18] = {
        0x00u, 0x00u, 0x00u, 0xFCu, 0x00u,
        'N', 'a', 'g', 'i', ' ', 'G', 'O', 'P', 0x0Au, 0x20u, 0x20u, 0x20u, 0x20u
    };
    static const UCHAR kRangeDesc[18] = {
        0x00u, 0x00u, 0x00u, 0xFDu, 0x00u,
        0x30u, 0x90u, 0x1Eu, 0xA0u, 0x3Cu, 0x00u, 0x0Au, 0x20u, 0x20u, 0x20u, 0x20u, 0x20u, 0x20u
    };
    const ULONG hBlank = 160u;
    const ULONG vBlank = 38u;
    const ULONG hSyncOff = 48u;
    const ULONG hSyncW = 32u;
    const ULONG vSyncOff = 3u;
    const ULONG vSyncW = 6u;
    ULONGLONG pixClk64;
    ULONG pixClk10k;
    ULONG hCm, vCm, hMm, vMm;
    ULONG sum = 0u;
    ULONG i;

    if (!OutEdid || Width < 640u || Height < 480u || Width > 4095u || Height > 4095u) return FALSE;
    RtlZeroMemory(OutEdid, BC250_EDID_BLOCK);

    RtlCopyMemory(OutEdid + 0, kHeader, sizeof(kHeader));
    OutEdid[8] = 0x38u; // PNP ID "NGI"
    OutEdid[9] = 0xE9u;
    OutEdid[10] = (UCHAR)(ProductId & 0xFFu);
    OutEdid[11] = (UCHAR)((ProductId >> 8) & 0xFFu);
    OutEdid[12] = 0x01u;
    OutEdid[16] = 0x01u; // Week 1
    OutEdid[17] = 0x24u; // Year 2026 (1990 + 36)
    OutEdid[18] = 0x01u; // EDID 1.4
    OutEdid[19] = 0x04u;
    OutEdid[20] = 0xA5u; // Digital, 8-bit, DisplayPort
    hCm = (Width + 50u) / 100u;
    vCm = (Height + 50u) / 100u;
    if (hCm < 1u) hCm = 1u;
    if (hCm > 255u) hCm = 255u;
    if (vCm < 1u) vCm = 1u;
    if (vCm > 255u) vCm = 255u;
    hMm = hCm * 10u;
    vMm = vCm * 10u;
    OutEdid[21] = (UCHAR)hCm;
    OutEdid[22] = (UCHAR)vCm;
    OutEdid[23] = 0x78u; // Gamma 2.2
    OutEdid[24] = 0x06u; // RGB 4:4:4 + preferred timing in DTD 1
    RtlCopyMemory(OutEdid + 25, kChroma, sizeof(kChroma));
    for (i = 38u; i < 54u; ++i) OutEdid[i] = 0x01u;

    pixClk64 = ((ULONGLONG)(Width + hBlank) * (ULONGLONG)(Height + vBlank) * 60ull + 5000ull) / 10000ull;
    if (pixClk64 < 1ull) pixClk64 = 1ull;
    if (pixClk64 > 65535ull) pixClk64 = 65535ull;
    pixClk10k = (ULONG)pixClk64;

    OutEdid[54] = (UCHAR)(pixClk10k & 0xFFu);
    OutEdid[55] = (UCHAR)((pixClk10k >> 8) & 0xFFu);
    OutEdid[56] = (UCHAR)(Width & 0xFFu);
    OutEdid[57] = (UCHAR)(hBlank & 0xFFu);
    OutEdid[58] = (UCHAR)(((Width >> 4) & 0xF0u) | ((hBlank >> 8) & 0x0Fu));
    OutEdid[59] = (UCHAR)(Height & 0xFFu);
    OutEdid[60] = (UCHAR)(vBlank & 0xFFu);
    OutEdid[61] = (UCHAR)(((Height >> 4) & 0xF0u) | ((vBlank >> 8) & 0x0Fu));
    OutEdid[62] = (UCHAR)(hSyncOff & 0xFFu);
    OutEdid[63] = (UCHAR)(hSyncW & 0xFFu);
    OutEdid[64] = (UCHAR)(((vSyncOff & 0x0Fu) << 4) | (vSyncW & 0x0Fu));
    OutEdid[65] = (UCHAR)((((hSyncOff >> 8) & 0x03u) << 6) | (((hSyncW >> 8) & 0x03u) << 4) |
                          (((vSyncOff >> 4) & 0x03u) << 2) | ((vSyncW >> 4) & 0x03u));
    OutEdid[66] = (UCHAR)(hMm & 0xFFu);
    OutEdid[67] = (UCHAR)(vMm & 0xFFu);
    OutEdid[68] = (UCHAR)(((hMm >> 4) & 0xF0u) | ((vMm >> 8) & 0x0Fu));
    OutEdid[71] = 0x1Eu; // Non-interlaced, digital separate sync +H +V

    RtlCopyMemory(OutEdid + 72, kNameDesc, sizeof(kNameDesc));
    RtlCopyMemory(OutEdid + 90, kRangeDesc, sizeof(kRangeDesc));
    OutEdid[111] = 0x10u; // Dummy descriptor

    for (i = 0u; i < BC250_EDID_BLOCK - 1u; ++i) sum += (ULONG)OutEdid[i];
    OutEdid[BC250_EDID_BLOCK - 1u] = (UCHAR)((0x100u - (sum & 0xFFu)) & 0xFFu);
    return TRUE;
}
#endif

NTSTATUS Bc250QueryDeviceDescriptor(_In_ const PVOID MiniportDeviceContext, _In_ ULONG ChildUid,
                                    _Inout_ PDXGK_DEVICE_DESCRIPTOR DeviceDescriptor)
{
    BC250_DEVICE* device=MiniportDeviceContext;
    // The EDID of the monitor as modeset.c read it over DP AUX at start (EnableDisplayModes 1 or 2), in the pieces
    // dxgkrnl and Monitor.sys ask for; STATUS_MONITOR_NO_DESCRIPTOR without one, as before display modes.
    if (device == NULL || DeviceDescriptor == NULL) return STATUS_INVALID_PARAMETER;
    if (!Bc250DisplayHasChild(device->DisplayBackend, device->DcnCaps, ChildUid)) return STATUS_INVALID_PARAMETER;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (PhoenixKmdIsLiveWddm(device) && device->DisplayStart == BC250_DISPLAY_START_INHERITED) {
        UCHAR gopEdid[BC250_EDID_BLOCK];
        ULONG offset = DeviceDescriptor->DescriptorOffset;
        ULONG length = DeviceDescriptor->DescriptorLength;
        NTSTATUS edidStatus;
        if (!DeviceDescriptor->DescriptorBuffer || !length) return STATUS_INVALID_PARAMETER;
        edidStatus = PhoenixDcn314QueryEdid(device, ChildUid, offset, (PUCHAR)DeviceDescriptor->DescriptorBuffer, length);
        if (edidStatus != STATUS_MONITOR_NO_DESCRIPTOR) {
            return edidStatus;
        }
        if (ChildUid != BC250_DISPLAY_FIRST_UID) return STATUS_MONITOR_NO_DESCRIPTOR;
        if (offset >= BC250_EDID_BLOCK) return STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
        if (Bc250BuildInheritedGopEdid(device->Post.Width, device->Post.Height, (USHORT)(device->PciId & 0xFFFFu),
                                       gopEdid)) {
            ULONG copy = min(length, BC250_EDID_BLOCK - offset);
            RtlCopyMemory(DeviceDescriptor->DescriptorBuffer, gopEdid + offset, copy);
            if (copy < length) RtlZeroMemory((PUCHAR)DeviceDescriptor->DescriptorBuffer + copy, length - copy);
            GuardLog("edid: phoenix gop edid served %ux%u off=%lu len=%lu",
                     device->Post.Width, device->Post.Height, offset, length);
            return STATUS_SUCCESS;
        }
    }
#endif
    if (ConnectorIsEnabled(device)) {
        BC250_CONNECTOR_SNAPSHOT* snapshot=ConnectorSnapshotAcquire(device);
        NTSTATUS status=STATUS_MONITOR_NO_DESCRIPTOR;
        if (snapshot && snapshot->Sink.Kind!=BC250_SINK_NONE) {
            ULONG offset=DeviceDescriptor->DescriptorOffset;
            ULONG length=DeviceDescriptor->DescriptorLength;
            if (!DeviceDescriptor->DescriptorBuffer || !length) status=STATUS_INVALID_PARAMETER;
            else if (offset>=snapshot->Sink.EdidLength) status=STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
            else {
                ULONG copy=min(length,snapshot->Sink.EdidLength-offset);
                RtlCopyMemory(DeviceDescriptor->DescriptorBuffer,snapshot->Sink.Edid+offset,copy);
                if (copy<length) RtlZeroMemory((PUCHAR)DeviceDescriptor->DescriptorBuffer+copy,length-copy);
                status=ConnectorGenerationCurrent(device,snapshot->Generation) ? STATUS_SUCCESS : STATUS_RETRY;
            }
        }
        ConnectorSnapshotRelease(snapshot);
        return status;
    }
    if (!ConnectorIsEnabled(device) && device->DisplayBridgeOps != NULL &&
        device->DisplayBridgeContext != NULL && device->DisplayBridgeOps->GetEdid != NULL) {
        PUCHAR edidBuf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, BC250_EDID_MAX_BYTES, BC250_PS5_BRIDGE_TAG);
        if (edidBuf != NULL) {
            ULONG edidLen = 0;
            NTSTATUS status = device->DisplayBridgeOps->GetEdid(
                device, device->DisplayBridgeContext, edidBuf, BC250_EDID_MAX_BYTES, &edidLen);
            if (edidLen > BC250_EDID_MAX_BYTES) edidLen = BC250_EDID_MAX_BYTES;
            if (NT_SUCCESS(status) && edidLen >= BC250_EDID_BLOCK) {
                ULONG offset = DeviceDescriptor->DescriptorOffset;
                ULONG length = DeviceDescriptor->DescriptorLength;
                if (!DeviceDescriptor->DescriptorBuffer || !length) status = STATUS_INVALID_PARAMETER;
                else if (offset >= edidLen) status = STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
                else {
                    ULONG copy = min(length, edidLen - offset);
                    RtlCopyMemory(DeviceDescriptor->DescriptorBuffer, edidBuf + offset, copy);
                    if (copy < length) RtlZeroMemory((PUCHAR)DeviceDescriptor->DescriptorBuffer + copy, length - copy);
                    status = STATUS_SUCCESS;
                }
                ExFreePoolWithTag(edidBuf, BC250_PS5_BRIDGE_TAG);
                return status;
            }
            ExFreePoolWithTag(edidBuf, BC250_PS5_BRIDGE_TAG);
        }
    }
    return ModesetQueryDescriptor((BC250_DEVICE*)MiniportDeviceContext, DeviceDescriptor);
}

// The container ID of the one child. dxgkrnl makes a default one out of the EDID that Bc250QueryDeviceDescriptor
// answered and offers it here; the driver keeps it (STATUS_MONITOR_NO_DESCRIPTOR, and the structure is not
// touched, as the DDI reference requires of that answer). The hardware carries no container ID of its own, so
// there is nothing better to put there.
//
// What the driver does take is the EldInfo next to it: the port ID the operating system made for this child and
// the monitor's manufacturer and product. DP audio writes the port ID into the ELD of the Azalia endpoint, so
// that the audio endpoint and the monitor land in one device container.
NTSTATUS Bc250GetChildContainerId(_In_ const PVOID MiniportDeviceContext, _In_ ULONG ChildUid,
                                  _Inout_ PDXGK_CHILD_CONTAINER_ID ContainerId)
{
    BC250_DEVICE* device = (BC250_DEVICE*)MiniportDeviceContext;
    if (!device || !ContainerId || !Bc250DisplayHasChild(device->DisplayBackend, device->DcnCaps, ChildUid))
        return STATUS_INVALID_PARAMETER;
    if (Bc250DisplayBackendAllowsDcn201(device->DisplayBackend)) {
        DpAudioContainerId(device, ContainerId->EldInfo.PortId,
                           ContainerId->EldInfo.ManufacturerName, ContainerId->EldInfo.ProductCode,
                           ChildUid);
    }
    return STATUS_MONITOR_NO_DESCRIPTOR;
}

static NTSTATUS PnpHandleChildPowerState(_Inout_ BC250_DEVICE* Device, ULONG DeviceUid,
                                         DEVICE_POWER_STATE DevicePowerState, POWER_ACTION ActionType)
{
    int targetSlot = Bc250DisplayChildIndex(Device->DisplayBackend, Device->DcnCaps, DeviceUid);
    const int dpmsOn = (DevicePowerState == PowerDeviceD0) ? 1 : 0;
    const unsigned long activeTargets =
        (unsigned long)Bc250OtgRunningTargetSlotMask(Device->Otg, BC250_DISPLAY_FIRST_UID, BC250_DISPLAY_MAX_TARGETS);
    UNREFERENCED_PARAMETER(ActionType);
    if (targetSlot < 0) return STATUS_NOT_SUPPORTED;
    Bc250DisplayTargetSetDpms(&Device->DisplayLifecycle, (unsigned long)targetSlot, dpmsOn);
    if (!dpmsOn) {
        const unsigned long dpmsOffMask = Bc250DisplayTargetDpmsOffMask(&Device->DisplayLifecycle);
        if (Bc250DisplayHasSiblingRunningTarget(activeTargets, dpmsOffMask, (unsigned long)targetSlot)) {
            GuardLog("power: child target 0x%X DPMS off at D0; sibling targets stay active (dpms=0x%lX)",
                     DeviceUid, dpmsOffMask);
        }
    }
    return STATUS_SUCCESS;
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
static void PnpPhoenixPowerTeardown(_Inout_ BC250_DEVICE* Device)
{
    PhoenixKmdSensorsStop(Device);
    PhoenixPanelDrainDevice(Device);
    InterlockedExchange(&Device->StartVisibilityPending, 0);
    InterlockedExchange(&Device->CommitBlankPending, 0);
    Device->InheritedSignalValid = FALSE;
    Device->Started = FALSE;
    Device->ModeActive = FALSE;
    Device->SourceVisible = FALSE;
    if (PhoenixKmdIsLiveWddm(Device) || Device->Wddm != NULL) {
        PhoenixPagingStop(Device);
        WddmStop(Device);
        PagingJournalDetachAdapter(Device);
        InteropStop(Device);
    }
    (void)PhoenixDcn314Stop(Device);
    DisplayUnmapFramebuffer(Device);
    Bc250DisplayLifecycleSetFence(&Device->DisplayLifecycle, BC250_DISPLAY_FENCE_STOPPED);
    IommuAdapterStop(Device);
    (void)PhoenixKmdStop(Device);
    Device->SystemDisplayReady = FALSE;
    Device->StopDone = TRUE;
}

static NTSTATUS PnpPhoenixSetPowerState(_Inout_ BC250_DEVICE* Device, ULONG DeviceUid,
                                        DEVICE_POWER_STATE DevicePowerState, POWER_ACTION ActionType)
{
    const BOOLEAN liveStarted = (PhoenixKmdIsLiveWddm(Device) && Device->Started) ? TRUE : FALSE;
    const BOOLEAN isShutdown =
        (ActionType == PowerActionShutdown ||
         ActionType == PowerActionShutdownReset ||
         ActionType == PowerActionShutdownOff) ? TRUE : FALSE;

    if (DeviceUid != DISPLAY_ADAPTER_HW_ID) {
        if (liveStarted) {
            return PhoenixDcn314SetPowerState(Device, DeviceUid, DevicePowerState, ActionType);
        }
        return PnpHandleChildPowerState(Device, DeviceUid, DevicePowerState, ActionType);
    }
    if (DevicePowerState == PowerDeviceD0) {
        return STATUS_SUCCESS;
    }
    if (liveStarted && !isShutdown) {
        GuardLog("power: phoenix live WDDM adapter D%u (action %u) refused (STATUS_DEVICE_BUSY)",
                 (ULONG)DevicePowerState, (ULONG)ActionType);
        return STATUS_DEVICE_BUSY;
    }
    if (liveStarted || (!Device->StopDone && (Device->Started || Device->Wddm != NULL))) {
        GuardLog("power: phoenix %s teardown state %u action %u live=%u",
                 isShutdown ? "shutdown" : "post-fault D3",
                 (ULONG)DevicePowerState, (ULONG)ActionType, liveStarted ? 1u : 0u);
        PnpPhoenixPowerTeardown(Device);
        return STATUS_SUCCESS;
    }
    (void)PhoenixKmdStop(Device);
    return STATUS_SUCCESS;
}
#endif

NTSTATUS Bc250SetPowerState(_In_ const PVOID MiniportDeviceContext, _In_ ULONG DeviceUid,
                            _In_ DEVICE_POWER_STATE DevicePowerState, _In_ POWER_ACTION ActionType)
{
    BC250_DEVICE* device=(BC250_DEVICE*)MiniportDeviceContext;
    if (!device || !AdapterOwnerIs(device->PhysicalDeviceObject)) return STATUS_DEVICE_NOT_READY;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (PhoenixKmdIsTargetProfile(device) || device->PhoenixKmd != NULL) {
        return PnpPhoenixSetPowerState(device, DeviceUid, DevicePowerState, ActionType);
    }
#endif
    if (DeviceUid != DISPLAY_ADAPTER_HW_ID)
        return PnpHandleChildPowerState(device, DeviceUid, DevicePowerState, ActionType);
    {
        unsigned iommuState;
        int iommuBlocking;
        ExAcquireFastMutex(&device->IommuLock);
        iommuState = device->Iommu.State;
        iommuBlocking = Bc250Wddm29ExclusiveBlocking(&device->Iommu);
        ExReleaseFastMutex(&device->IommuLock);
        if (iommuBlocking != 0) {
            GuardLog("power: adapter state %u refused during IOMMU exclusive access (state %u)",
                     (ULONG)DevicePowerState, iommuState);
            return STATUS_DEVICE_BUSY;
        }
    }
    if (DeviceUid==DISPLAY_ADAPTER_HW_ID && device->FullWddm && device->Started &&
        !Bc250DeviceProfileHasCyanSkillfishMmio(device->Profile)) {
        GuardLog("power: adapter state %u unsupported for non-GC10.1.3 profile",(ULONG)DevicePowerState);
        return STATUS_NOT_SUPPORTED;
    }
    // BD-059: down for a system sleep or shutdown ends the GPU DWM session while the registry is still up (registry
    // only, before any hardware step); the way back to D0 marks it again if devices still use the path.
    if (DeviceUid==DISPLAY_ADAPTER_HW_ID && DevicePowerState!=PowerDeviceD0)
        InteropAdapterPower(device,DevicePowerState,ActionType);
    if (DeviceUid==DISPLAY_ADAPTER_HW_ID && device->FullWddm && device->Started) {
        NTSTATUS status;
        // The hang detector judges a started device in D0 only. A failed transition down leaves it paused:
        // silence is the safe side of a diagnostic that bugchecks.
        // FanPause after DpmPause: no fan step runs while the governor is paused, and the board has the fan out of D0.
        if (DevicePowerState!=PowerDeviceD0) {
            // BD-170 r6: dxgmms2 flushed the flip queue before this call (facts M904), so the power writers below owe
            // no flip (wddm.c's WddmFlipFlushed).
            WddmFlipFlushed(device);
            HangDetectorPause(device); CpuPause(device); DpmPause(device,ActionType); FanPause(device);
            if (Bc250DisplayBackendAllowsDcn201(device->DisplayBackend))
                DpAudioStop(device);    // AUDIO_ENABLED 0 before the display block goes down
            // The display half, then the engines: a failed display step no longer skips the save of the
            // engines (power.c, BD-188).
            status=PowerAdapterDown(device,DevicePowerState,ActionType);
        } else status=GpuSetPowerRetained(device,DevicePowerState,ActionType);
        // After a failed transition down the committed shape goes back at once, or the smaller surface of the desktop
        // would be read through the native viewport while the call returns. The bus takes the power all the same
        // (dispmprt.md), and the phase is FAILED: the pauses above stay until the next start (power_phase.h). The D0
        // after it gives the CPU surface its owner back (PowerFailedThermal, BD-293).
        // BD-188 D-2: no repair after an unsaved way down (Bc250PowerDownRepairsDisplay, power_phase.h).
        if (DevicePowerState!=PowerDeviceD0 && !NT_SUCCESS(status) && !ConnectorIsEnabled(device) &&
            Bc250DisplayBackendAllowsDcn201(device->DisplayBackend) &&
            Bc250PowerDownRepairsDisplay(InterlockedCompareExchange(&device->RetainedPowerPhase,0,0))) {
            ModesetPowerUp(device);
            HdmiLinkStartAudio(device,TRUE);
        }
        if (DevicePowerState==PowerDeviceD0 && !NT_SUCCESS(status)) PowerFailedThermal(device);
        if (DevicePowerState==PowerDeviceD0 && NT_SUCCESS(status)) {
            if (Bc250DisplayBackendAllowsDcn201(device->DisplayBackend) &&
                !InterlockedCompareExchange(&device->RuntimeDisplayChanged,0,0) &&
                !InterlockedCompareExchange(&device->Connector.Pending,0,0)) ModesetPowerUp(device);
            DpmResume(device);
            FanResume(device);
            CpuResume(device);  // nothing of the CPU surface survives D3 in the chip: read it again (0.7.211)
            if (Bc250DisplayBackendAllowsDcn201(device->DisplayBackend)) {
                if (!ConnectorIsEnabled(device)) HdmiLinkStartAudio(device,TRUE);
                else if (!InterlockedCompareExchange(&device->Connector.Pending,0,0)) DpAudioStart(device);
            }
            HangDetectorResume(device);
            InteropAdapterPower(device,DevicePowerState,ActionType);
        }
        return status;
    }
    // Display-only/initial PnP handling retains its existing ownership boundary.
    if (DeviceUid==DISPLAY_ADAPTER_HW_ID && DevicePowerState!=PowerDeviceD0) {
        StartHealthClose(device);
        CpuStop(device);
        DpmStop(device);
        SmuMetricsStop(device);
        FanStop(device, BC250_FAN_REASON_POWER);
        if (Bc250DisplayBackendAllowsDcn201(device->DisplayBackend)) {
            DpAudioStop(device);    // like the governor: stopped here, started again only by the next start
            HdmiLinkStop(device);
        }
        SmuOwnerStop(&device->Smu);
    }
    return STATUS_SUCCESS;
}

void Bc250Unload(void)
{
    HangDetectorDriverUnload();     // its thread and DPC run this image's code: joined before the image goes
    InteropDriverUnload();  // likewise the power callback
    FanDriverUnload();      // likewise the fan watchdog and its bugcheck callback; the fan goes back to the board
    PspDriverCleanup();     // retained images and device workers have drained before driver unload
    GuardCleanup();
}
