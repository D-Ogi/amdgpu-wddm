/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_kmd.c - M4 Phoenix (GC 11.0.1 / DCN 3.1.4 / MMHUB 3.0.1 /
 * NBIO 7.7.0 / SDMA 6.0.1) lab bring-up orchestration (ADR 0022).
 *
 * Compiled and linked only in lab builds with AMDGPU_WDDM_PHOENIX_KMD enabled.
 */
#include "bc250kmd.h"
#include <ntstrsafe.h>
#include "phoenix_kmd.h"

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)

#define PHX_PCI_STATUS_OFFSET        0x06u
#define PHX_PCI_STATUS_CAP_LIST      0x0010u
#define PHX_PCI_BAR0_OFFSET          0x10u
#define PHX_PCI_BAR2_OFFSET          0x18u
#define PHX_PCI_BAR5_OFFSET          0x24u
#define PHX_PCI_CAP_PTR_OFFSET       0x34u
#define PHX_PCI_CAP_ID_MSI           0x05u
#define PHX_PCI_CAP_ID_MSIX          0x11u
#define PHX_PCI_CAP_WALK_LIMIT       48u
#define PHX_MSI_CTRL_ENABLE          0x0001u
#define PHX_MSI_CTRL_MMC_SHIFT       1u
#define PHX_MSI_CTRL_MME_SHIFT       4u
#define PHX_MSI_CTRL_MM_MASK         0x0007u
#define PHX_MSIX_CTRL_ENABLE         0x8000u

#define PHX_BAR5_MIN_BYTES           0x80000ULL
#define PHX_BAR5_MAX_BYTES           0x1000000ULL
#define PHX_BAR2_MIN_BYTES           0x3000ULL
#define PHX_GART_SIZE_BYTES          0x20000000ULL /* 512 MiB -> 1 MiB GART PD */
#define PHX_GART_ALIGN_MASK          0x00FFFFFFULL
#define PHX_MC_48BIT_LIMIT           (1ULL << 48)
#define PHX_VM_NUM_LEVEL             0u
#define PHX_VM_BLOCK_SIZE            9u
#define PHX_VM_MAX_PFN               0x100000ULL
#define PHX_RMMIO_REMAP_PREF         0x3C000ULL
#define PHX_RMMIO_REMAP_FALLBACK     0x4000ULL
#define PHX_MAX_OS_MEM_RANGES        4096u
#define PHX_SDMA_PROOF_TIMEOUT_MS    1000u
#define PHX_SDMA_OP_COPY_LINEAR      0x00000001u /* SDMA_OP_COPY | SDMA_SUBOP_COPY_LINEAR */
#define PHX_SDMA_COPY_IB_DWORDS      8u /* 7-DW linear copy + 1-DW NOP pad (8-DW aligned) */
#define PHX_IV_TS_48BIT_MASK         0xFFFFFFFFFFFFULL

typedef struct _PHOENIX_START_SCRATCH {
    uint32_t                    HasGopFb;
    uint32_t                    ReservedPad;
    uint64_t                    GopFbStart;
    uint64_t                    GopFbSize;
    BC250_PHX_UMA_GEO_INPUT     GeoInput;
    BC250_PHX_UMA_GEOMETRY      Geo;
    BC250_PHX_DCN314_PIPE_REGS  PipeRegs;
    BC250_PHX_DCN314_PLANE      Plane;
    NagiPhxRange                ProbeReserved[NAGI_PHX_MAX_RESERVED];
    uint32_t                    ProbeReservedCount;
    NagiPhxRange                ExtraReserved[NAGI_PHX_MAX_RESERVED];
    uint32_t                    ExtraReservedCount;
    BC250_PHX_UMA_PROBE_PLAN    Plan;
    BC250_PHX_UMA_PROBE_RESULTS Results;
    BC250_PHX_UMA_VERDICT       Verdict;
    BC250_PHX_INV_HOST_INPUT    HostInput;
    NagiPhxStatus               Status;
    NagiPhxAcquireJournal       Journal;
} PHOENIX_START_SCRATCH;

typedef struct _PHOENIX_STOP_SCRATCH {
    NagiPhxStatus            Status;
    NagiPhxAcquireJournal    Journal;
    BC250_PHX_ADAPTER_HEALTH Health;
} PHOENIX_STOP_SCRATCH;

static BOOLEAN PhoenixTsAfterU48(ULONGLONG BaseTs, ULONGLONG EvTs)
{
    ULONGLONG diff;

    diff = (EvTs - BaseTs) & PHX_IV_TS_48BIT_MASK;
    return (diff > 0ULL && diff < (1ULL << 47)) ? TRUE : FALSE;
}

static void PhoenixUpdateLastIvTs(_Inout_ PHOENIX_KMD_STATE *State, uint64_t RawTs)
{
    ULONGLONG cand;
    LONG64 cur;
    ULONGLONG curU48;

    cand = ((ULONGLONG)RawTs) & PHX_IV_TS_48BIT_MASK;
    if (cand == 0ULL) {
        return;
    }

    for (;;) {
        cur = InterlockedCompareExchange64(&State->LastIvTimestamp, 0LL, 0LL);
        curU48 = ((ULONGLONG)cur) & PHX_IV_TS_48BIT_MASK;
        if (curU48 != 0ULL && !PhoenixTsAfterU48(curU48, cand)) {
            return;
        }
        if (InterlockedCompareExchange64(&State->LastIvTimestamp, (LONG64)cand, cur) == cur) {
            return;
        }
    }
}

static PHOENIX_KMD_PHASE PhoenixGetPhase(_In_ PHOENIX_KMD_STATE *State)
{
    LONG raw;

    raw = InterlockedCompareExchange(&State->Phase, 0, 0);
    switch ((PHOENIX_KMD_PHASE)raw) {
    case PHOENIX_PHASE_IDLE:
        return PHOENIX_PHASE_IDLE;
    case PHOENIX_PHASE_CAPTURED:
        return PHOENIX_PHASE_CAPTURED;
    case PHOENIX_PHASE_STARTED:
        return PHOENIX_PHASE_STARTED;
    case PHOENIX_PHASE_STOPPED:
        return PHOENIX_PHASE_STOPPED;
    case PHOENIX_PHASE_FAILED:
    default:
        return PHOENIX_PHASE_FAILED;
    }
}

static void PhoenixSetPhase(_Inout_ PHOENIX_KMD_STATE *State, PHOENIX_KMD_PHASE Next)
{
    (void)InterlockedExchange(&State->Phase, (LONG)Next);
}

static NTSTATUS PhoenixReadPciConfig(_In_ const BC250_DEVICE *Device,
                                     ULONG Offset,
                                     ULONG Length,
                                     _Out_writes_bytes_(Length) PVOID Buffer)
{
    ULONG bytesRead;
    NTSTATUS status;

    bytesRead = 0u;
    status = Device->Dxgk.DxgkCbReadDeviceSpace(
        Device->Dxgk.DeviceHandle,
        DXGK_WHICHSPACE_CONFIG,
        Buffer,
        Offset,
        Length,
        &bytesRead);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (bytesRead != Length) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS PhoenixReadBar64(_In_ const BC250_DEVICE *Device,
                                 ULONG Offset,
                                 _Out_ ULONGLONG *OutAddr)
{
    ULONG bar[2];
    NTSTATUS status;

    *OutAddr = 0ULL;
    bar[0] = 0u;
    bar[1] = 0u;
    status = PhoenixReadPciConfig(Device, Offset, (ULONG)sizeof(bar), bar);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if ((bar[0] & 0x1u) != 0u || (bar[0] & 0x6u) != 0x4u) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    *OutAddr = (((ULONGLONG)bar[1]) << 32) | ((ULONGLONG)(bar[0] & ~0xFu));
    if (*OutAddr == 0ULL) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS PhoenixReadBar32(_In_ const BC250_DEVICE *Device,
                                 ULONG Offset,
                                 _Out_ ULONGLONG *OutAddr)
{
    ULONG bar;
    NTSTATUS status;

    *OutAddr = 0ULL;
    bar = 0u;
    status = PhoenixReadPciConfig(Device, Offset, (ULONG)sizeof(bar), &bar);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if ((bar & 0x1u) != 0u || (bar & 0x6u) != 0x0u) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    *OutAddr = (ULONGLONG)(bar & ~0xFu);
    if (*OutAddr == 0ULL) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    return STATUS_SUCCESS;
}

static BOOLEAN PhoenixMsiSyncProbe(_In_ PVOID Context)
{
    PHOENIX_KMD_STATE *state;

    state = (PHOENIX_KMD_STATE *)Context;
    if (state != NULL) {
        state->DeviceDirql = KeGetCurrentIrql();
    }
    return TRUE;
}

static BOOLEAN PhoenixMsiSyncProbeNoop(_In_ PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    return TRUE;
}

static NTSTATUS PhoenixVerifySingleMsiCap(_In_ const BC250_DEVICE *Device,
                                          _Inout_ PHOENIX_KMD_STATE *State,
                                          ULONG IrqVector)
{
    USHORT pciStatus;
    UCHAR capPtr;
    UCHAR visited[32];
    ULONG steps;
    BOOLEAN foundMsi;
    BOOLEAN foundMsix;
    UCHAR msiCapOff;
    USHORT msiCtrl;
    ULONG msiEn;
    ULONG msiMmc;
    ULONG msiMme;
    UCHAR msixCapOff;
    USHORT msixCtrl;
    ULONG msixEn;
    ULONG msixMask;
    BOOLEAN sync0;
    BOOLEAN sync1;
    NTSTATUS st0;
    NTSTATUS st1;
    NTSTATUS status;

    pciStatus = 0u;
    status = PhoenixReadPciConfig(Device, PHX_PCI_STATUS_OFFSET, (ULONG)sizeof(pciStatus), &pciStatus);
    if (!NT_SUCCESS(status) || (pciStatus & PHX_PCI_STATUS_CAP_LIST) == 0u) {
        GuardLog("phx: pci status 0x%04X missing cap list (0x%08X)", (ULONG)pciStatus, status);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    capPtr = 0u;
    status = PhoenixReadPciConfig(Device, PHX_PCI_CAP_PTR_OFFSET, (ULONG)sizeof(capPtr), &capPtr);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    capPtr = (UCHAR)(capPtr & 0xFCu);

    RtlZeroMemory(visited, sizeof(visited));
    foundMsi = FALSE;
    foundMsix = FALSE;
    msiCapOff = 0u;
    msiCtrl = 0u;
    msiEn = 0u;
    msiMmc = 0u;
    msiMme = 0u;
    msixCapOff = 0u;
    msixCtrl = 0u;
    msixEn = 0u;
    msixMask = 0u;

    /* Walk the ENTIRE PCI capability list (up to 48 caps) so both MSI and MSI-X states
     * are recorded before evaluating single-message provenance. */
    for (steps = 0u; steps < PHX_PCI_CAP_WALK_LIMIT && capPtr >= 0x40u; steps++) {
        ULONG capDword;
        UCHAR capId;
        UCHAR nextPtr;
        ULONG byteIdx;
        UCHAR bitMask;

        byteIdx = (ULONG)(capPtr >> 3);
        bitMask = (UCHAR)(1u << (capPtr & 7u));
        if ((visited[byteIdx] & bitMask) != 0u) {
            GuardLog("phx: pci cap list cycle at 0x%02X, refused", (ULONG)capPtr);
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }
        visited[byteIdx] = (UCHAR)(visited[byteIdx] | bitMask);

        capDword = 0u;
        status = PhoenixReadPciConfig(Device, (ULONG)capPtr, (ULONG)sizeof(capDword), &capDword);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        capId = (UCHAR)(capDword & 0xFFu);
        nextPtr = (UCHAR)((capDword >> 8) & 0xFCu);

        if (capId == PHX_PCI_CAP_ID_MSI) {
            foundMsi = TRUE;
            msiCapOff = capPtr;
            msiCtrl = (USHORT)((capDword >> 16) & 0xFFFFu);
            msiEn = ((msiCtrl & PHX_MSI_CTRL_ENABLE) != 0u) ? 1u : 0u;
            msiMmc = ((ULONG)msiCtrl >> PHX_MSI_CTRL_MMC_SHIFT) & PHX_MSI_CTRL_MM_MASK;
            msiMme = ((ULONG)msiCtrl >> PHX_MSI_CTRL_MME_SHIFT) & PHX_MSI_CTRL_MM_MASK;
        } else if (capId == PHX_PCI_CAP_ID_MSIX) {
            foundMsix = TRUE;
            msixCapOff = capPtr;
            msixCtrl = (USHORT)((capDword >> 16) & 0xFFFFu);
            msixEn = ((msixCtrl & PHX_MSIX_CTRL_ENABLE) != 0u) ? 1u : 0u;
            msixMask = ((msixCtrl & 0x4000u) != 0u) ? 1u : 0u;
        }

        if (nextPtr == 0u) {
            break;
        }
        capPtr = nextPtr;
    }

    if (Device->Dxgk.DxgkCbSynchronizeExecution == NULL) {
        GuardLog("phx: DxgkCbSynchronizeExecution missing, refused");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    sync0 = FALSE;
    st0 = Device->Dxgk.DxgkCbSynchronizeExecution(
        Device->Dxgk.DeviceHandle,
        PhoenixMsiSyncProbe,
        State,
        0u,
        &sync0);
    sync1 = FALSE;
    st1 = Device->Dxgk.DxgkCbSynchronizeExecution(
        Device->Dxgk.DeviceHandle,
        PhoenixMsiSyncProbeNoop,
        State,
        1u,
        &sync1);

    GuardLog("phx: irq msi=%u@0x%02X/0x%04X msix=%u@0x%02X/0x%04X vec=0x%X",
             (ULONG)(foundMsi ? 1u : 0u), (ULONG)msiCapOff, (ULONG)msiCtrl,
             (ULONG)(foundMsix ? 1u : 0u), (ULONG)msixCapOff, (ULONG)msixCtrl,
             IrqVector);
    GuardLog("phx: irq sync0=0x%08X(%u) sync1=0x%08X(%u) dirql=%u",
             st0, (ULONG)(sync0 ? 1u : 0u),
             st1, (ULONG)(sync1 ? 1u : 0u),
             (ULONG)State->DeviceDirql);

    /* Require message 0 connected at DIRQL and message 1 absent (strictly 1 OS message). */
    if (!NT_SUCCESS(st0) || !sync0 ||
        State->DeviceDirql <= DISPATCH_LEVEL || State->DeviceDirql >= HIGH_LEVEL)
    {
        GuardLog("phx: irq message 0 not connected at valid dirql=%u, refused",
                 (ULONG)State->DeviceDirql);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (NT_SUCCESS(st1)) {
        GuardLog("phx: irq message 1 connected (multi-message), refused");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* Require exactly one message-signaled capability enabled (single-MSI or single-MSI-X).
     * Windows pci.sys prefers MSI-X (0x11) over MSI (0x05) when both exist even with
     * MessageNumberLimit = 1, delivering a single unmasked MSI-X vector on message 0. */
    if ((msiEn ^ msixEn) != 1u) {
        GuardLog("phx: irq cap state invalid msi_en=%u msix_en=%u, refused", msiEn, msixEn);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (msiEn == 1u && msiMme != 0u) {
        GuardLog("phx: msi multi-message mme=%u mmc=%u, refused", msiMme, msiMmc);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (msixEn == 1u && msixMask != 0u) {
        GuardLog("phx: msix function masked ctrl=0x%04X, refused", (ULONG)msixCtrl);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    GuardLog("phx: irq single-message ok mode=%s dirql=%u",
             (msixEn == 1u) ? "msi-x" : "msi", (ULONG)State->DeviceDirql);
    return STATUS_SUCCESS;
}

static NTSTATUS PhoenixDiscoverResources(_In_ const BC250_DEVICE *Device,
                                         _Inout_ PHOENIX_KMD_STATE *State)
{
    ULONGLONG bar0Addr;
    ULONGLONG bar2Addr;
    ULONGLONG bar5Addr;
    const CM_RESOURCE_LIST *list;
    const CM_PARTIAL_RESOURCE_LIST *partial;
    ULONG i;
    ULONG foundBar0;
    ULONG foundBar2;
    ULONG foundBar5;
    ULONG totalIrq;
    ULONG msiDesc;
    ULONG irqVector;
    KIRQL irqLevel;
    NTSTATUS status;

    bar0Addr = 0ULL;
    bar2Addr = 0ULL;
    bar5Addr = 0ULL;
    foundBar0 = 0u;
    foundBar2 = 0u;
    foundBar5 = 0u;
    totalIrq = 0u;
    msiDesc = 0u;
    irqVector = 0u;
    irqLevel = PASSIVE_LEVEL;

    status = PhoenixReadBar64(Device, PHX_PCI_BAR0_OFFSET, &bar0Addr);
    if (!NT_SUCCESS(status)) {
        GuardLog("phx: bar0 pci read failed (0x%08X)", status);
        return status;
    }
    status = PhoenixReadBar64(Device, PHX_PCI_BAR2_OFFSET, &bar2Addr);
    if (!NT_SUCCESS(status)) {
        GuardLog("phx: bar2 pci read failed (0x%08X)", status);
        return status;
    }
    status = PhoenixReadBar32(Device, PHX_PCI_BAR5_OFFSET, &bar5Addr);
    if (!NT_SUCCESS(status)) {
        GuardLog("phx: bar5 pci read failed (0x%08X)", status);
        return status;
    }

    list = Device->DeviceInfo.TranslatedResourceList;
    if (list == NULL || list->Count != 1u) {
        GuardLog("phx: invalid translated resource list");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    partial = &list->List[0].PartialResourceList;
    for (i = 0u; i < partial->Count; i++) {
        const CM_PARTIAL_RESOURCE_DESCRIPTOR *d;

        d = &partial->PartialDescriptors[i];
        if (d->Type == CmResourceTypeMemory || d->Type == CmResourceTypeMemoryLarge) {
            ULONGLONG start;
            ULONGLONG len;

            start = 0ULL;
            len = RtlCmDecodeMemIoResource((PCM_PARTIAL_RESOURCE_DESCRIPTOR)d, &start);
            if (len == 0ULL) {
                continue;
            }
            if (start == bar0Addr) {
                State->Bar0Phys.QuadPart = (LONGLONG)start;
                State->Bar0Len = len;
                foundBar0++;
            } else if (start == bar2Addr) {
                State->Bar2Phys.QuadPart = (LONGLONG)start;
                State->Bar2Len = len;
                foundBar2++;
            } else if (start == bar5Addr) {
                State->Bar5Phys.QuadPart = (LONGLONG)start;
                State->Bar5Len = len;
                foundBar5++;
            }
        } else if (d->Type == CmResourceTypeInterrupt) {
            totalIrq++;
            if ((d->Flags & CM_RESOURCE_INTERRUPT_MESSAGE) != 0u) {
                msiDesc++;
                irqVector = d->u.MessageInterrupt.Translated.Vector;
                irqLevel = (KIRQL)d->u.MessageInterrupt.Translated.Level;
            }
        }
    }

    if (foundBar0 != 1u || foundBar2 != 1u || foundBar5 != 1u ||
        State->Bar0Len < PAGE_SIZE ||
        State->Bar2Len < PHX_BAR2_MIN_BYTES || State->Bar2Len > 0xFFFFFFFFULL ||
        State->Bar5Phys.HighPart != 0 ||
        State->Bar5Len < PHX_BAR5_MIN_BYTES || State->Bar5Len > PHX_BAR5_MAX_BYTES)
    {
        GuardLog("phx: bar match failed b0=%u b2=%u b5=%u", foundBar0, foundBar2, foundBar5);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (totalIrq != 1u || msiDesc != 1u ||
        irqLevel <= DISPATCH_LEVEL || irqLevel >= HIGH_LEVEL)
    {
        GuardLog("phx: irq refused total=%u msi=%u dirql=%u",
                 totalIrq, msiDesc, (ULONG)irqLevel);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    State->DeviceDirql = irqLevel;

    status = PhoenixVerifySingleMsiCap(Device, State, irqVector);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    GuardLog("phx: bar0=0x%llX+0x%llX bar2=0x%llX+0x%llX",
             (ULONGLONG)State->Bar0Phys.QuadPart, State->Bar0Len,
             (ULONGLONG)State->Bar2Phys.QuadPart, State->Bar2Len);
    GuardLog("phx: bar5=0x%llX+0x%llX", (ULONGLONG)State->Bar5Phys.QuadPart, State->Bar5Len);
    return STATUS_SUCCESS;
}

static NTSTATUS PhoenixMapBars(_In_ const BC250_DEVICE *Device,
                               _Inout_ PHOENIX_KMD_STATE *State)
{
    PVOID map5;
    PVOID map2;
    NTSTATUS status;

    map5 = NULL;
    map2 = NULL;

    status = Device->Dxgk.DxgkCbMapMemory(
        Device->Dxgk.DeviceHandle,
        State->Bar5Phys,
        (ULONG)State->Bar5Len,
        FALSE,
        FALSE,
        MmNonCached,
        &map5);
    if (!NT_SUCCESS(status) || map5 == NULL) {
        GuardLog("phx: bar5 map failed (0x%08X)", status);
        return NT_SUCCESS(status) ? STATUS_INSUFFICIENT_RESOURCES : status;
    }
    State->Bar5Regs = (volatile ULONG *)map5;

    status = Device->Dxgk.DxgkCbMapMemory(
        Device->Dxgk.DeviceHandle,
        State->Bar2Phys,
        (ULONG)State->Bar2Len,
        FALSE,
        FALSE,
        MmNonCached,
        &map2);
    if (!NT_SUCCESS(status) || map2 == NULL) {
        GuardLog("phx: bar2 map failed (0x%08X)", status);
        return NT_SUCCESS(status) ? STATUS_INSUFFICIENT_RESOURCES : status;
    }
    State->Bar2Doorbell = (volatile ULONG *)map2;
    return STATUS_SUCCESS;
}

static void PhoenixUnmapBars(_In_ const BC250_DEVICE *Device,
                             _Inout_ PHOENIX_KMD_STATE *State)
{
    NTSTATUS status;

    if (State->Bar2Doorbell != NULL) {
        status = Device->Dxgk.DxgkCbUnmapMemory(
            Device->Dxgk.DeviceHandle,
            (PVOID)State->Bar2Doorbell);
        if (!NT_SUCCESS(status)) {
            GuardLog("phx: bar2 unmap failed (0x%08X)", status);
        }
        State->Bar2Doorbell = NULL;
    }
    if (State->Bar5Regs != NULL) {
        status = Device->Dxgk.DxgkCbUnmapMemory(
            Device->Dxgk.DeviceHandle,
            (PVOID)State->Bar5Regs);
        if (!NT_SUCCESS(status)) {
            GuardLog("phx: bar5 unmap failed (0x%08X)", status);
        }
        State->Bar5Regs = NULL;
    }
}

static NTSTATUS PhoenixExtractIpBases(_Inout_ PHOENIX_KMD_STATE *State)
{
    uint32_t dmuSeg2;
    uint32_t mmhubSeg1;
    uint32_t nbioSeg0;
    uint32_t nbioSeg1;
    uint32_t nbioSeg2;

    dmuSeg2 = 0u;
    mmhubSeg1 = 0u;
    nbioSeg0 = 0u;
    nbioSeg1 = 0u;
    nbioSeg2 = 0u;

    if (!Bc250PhxDcn314ExtractDmuSeg2(&State->CapturedTable, &dmuSeg2) ||
        !Bc250PhxDcn314ExtractMmhubSeg1(&State->CapturedTable, &mmhubSeg1) ||
        !Bc250PhxDcn314ExtractNbioSegs(&State->CapturedTable, &nbioSeg0, &nbioSeg1) ||
        !Bc250PhxDcn314ExtractNbioSeg2(&State->CapturedTable, &nbioSeg2))
    {
        GuardLog("phx: ip base extraction failed (dmu=0x%X mm=0x%X nb2=0x%X)",
                 dmuSeg2, mmhubSeg1, nbioSeg2);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    State->DmuSeg2Dw = dmuSeg2;
    State->MmhubSeg1Dw = mmhubSeg1;
    State->NbioSeg0Dw = nbioSeg0;
    State->NbioSeg1Dw = nbioSeg1;
    State->NbioSeg2Dw = nbioSeg2;

    GuardLog("phx: bases dmu2=0x%X mm1=0x%X nb0=0x%X nb1=0x%X nb2=0x%X",
             State->DmuSeg2Dw, State->MmhubSeg1Dw,
             State->NbioSeg0Dw, State->NbioSeg1Dw, State->NbioSeg2Dw);
    return STATUS_SUCCESS;
}

static NTSTATUS PhoenixValidateUmaGeometry(_Inout_ PHOENIX_KMD_STATE *State,
                                           _Inout_ PHOENIX_START_SCRATCH *Scratch)
{
    ULONG fbOffset;
    ULONG fbBase;
    ULONG fbTop;
    ULONG nbioMemsize;
    ULONG memsizeDw;
    PPHYSICAL_MEMORY_RANGE osRaw;
    BC250_PHX_UMA_OS_RANGE *osRanges;
    ULONG osCount;
    ULONG i;
    int rc;
    NTSTATUS status;

    fbOffset = 0u;
    fbBase = 0u;
    fbTop = 0u;
    nbioMemsize = 0u;
    osRaw = NULL;
    osRanges = NULL;

    if (State->MmhubSeg1Dw > (0xFFFFFFFFu - BC250_PHX_MMHUB301_FB_LOC_TOP) ||
        State->NbioSeg2Dw > (0xFFFFFFFFu - BC250_PHX_NBIO770_RCC_CONFIG_MEMSIZE_SEG2_OFF))
    {
        return STATUS_INTEGER_OVERFLOW;
    }
    memsizeDw = State->NbioSeg2Dw + BC250_PHX_NBIO770_RCC_CONFIG_MEMSIZE_SEG2_OFF;

    status = PhoenixHostReadMmio32(State, State->MmhubSeg1Dw + BC250_PHX_MMHUB301_FB_OFFSET, &fbOffset);
    if (NT_SUCCESS(status)) {
        status = PhoenixHostReadMmio32(State, State->MmhubSeg1Dw + BC250_PHX_MMHUB301_FB_LOC_BASE, &fbBase);
    }
    if (NT_SUCCESS(status)) {
        status = PhoenixHostReadMmio32(State, State->MmhubSeg1Dw + BC250_PHX_MMHUB301_FB_LOC_TOP, &fbTop);
    }
    if (NT_SUCCESS(status)) {
        status = PhoenixHostReadMmio32(State, memsizeDw, &nbioMemsize);
    }
    if (!NT_SUCCESS(status)) {
        GuardLog("phx: fb reg read failed (0x%08X)", status);
        return status;
    }

    osRaw = MmGetPhysicalMemoryRangesEx2(NULL, 0);
    if (osRaw == NULL) {
        GuardLog("phx: os memory range query failed");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    osCount = 0u;
    while (osRaw[osCount].BaseAddress.QuadPart != 0 || osRaw[osCount].NumberOfBytes.QuadPart != 0) {
        osCount++;
        if (osCount > PHX_MAX_OS_MEM_RANGES) {
            ExFreePool(osRaw);
            GuardLog("phx: os memory range count overflow");
            return STATUS_DEVICE_DATA_ERROR;
        }
    }
    if (osCount == 0u) {
        ExFreePool(osRaw);
        return STATUS_DEVICE_DATA_ERROR;
    }

    osRanges = (BC250_PHX_UMA_OS_RANGE *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        (SIZE_T)osCount * sizeof(*osRanges),
        PHOENIX_KMD_TAG);
    if (osRanges == NULL) {
        ExFreePool(osRaw);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    for (i = 0u; i < osCount; i++) {
        osRanges[i].BaseAddress = (uint64_t)osRaw[i].BaseAddress.QuadPart;
        osRanges[i].NumberOfBytes = (uint64_t)osRaw[i].NumberOfBytes.QuadPart;
    }
    ExFreePool(osRaw);
    osRaw = NULL;

    RtlZeroMemory(&Scratch->GeoInput, sizeof(Scratch->GeoInput));
    Scratch->GeoInput.MmhubFbOffset = fbOffset;
    Scratch->GeoInput.MmhubFbLocationBase = fbBase;
    Scratch->GeoInput.MmhubFbLocationTop = fbTop;
    Scratch->GeoInput.NbioConfigMemsizeMib = nbioMemsize;
    Scratch->GeoInput.Bar0Physical = (uint64_t)State->Bar0Phys.QuadPart;
    Scratch->GeoInput.Bar0Length = State->Bar0Len;

    rc = Bc250PhxUmaValidateGeometry(&Scratch->GeoInput, osRanges, osCount, &Scratch->Geo);
    ExFreePoolWithTag(osRanges, PHOENIX_KMD_TAG);
    osRanges = NULL;

    if (rc != BC250_PHX_UMA_OK) {
        GuardLog("phx: uma geo failed rc=%d off=0x%X b=0x%X t=0x%X mib=%u",
                 rc, fbOffset, fbBase, fbTop, nbioMemsize);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    GuardLog("phx: uma pa=0x%llX len=0x%llX mc=0x%llX",
             Scratch->Geo.VramPhysical, Scratch->Geo.VramLength, Scratch->Geo.VramMcBase);
    GuardLog("phx: uma memsize=%u(dw=0x%X) cap_mib=%u os=%u",
             nbioMemsize, memsizeDw, State->VramMib, osCount);
    return STATUS_SUCCESS;
}

static NTSTATUS PhoenixAppendReservedPair(_Inout_ PHOENIX_START_SCRATCH *Scratch,
                                          uint64_t Start,
                                          uint64_t Size,
                                          BOOLEAN IncludeInExtra)
{
    uint32_t i;
    BOOLEAN dupProbe;
    BOOLEAN dupExtra;

    if (Size == 0ULL || Start > ((~(uint64_t)0ULL) - Size)) {
        return STATUS_DEVICE_DATA_ERROR;
    }

    dupProbe = FALSE;
    for (i = 0u; i < Scratch->ProbeReservedCount; i++) {
        if (Scratch->ProbeReserved[i].start == Start &&
            Scratch->ProbeReserved[i].size == Size)
        {
            dupProbe = TRUE;
            break;
        }
    }
    if (!dupProbe) {
        if (Scratch->ProbeReservedCount >= NAGI_PHX_MAX_RESERVED) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        Scratch->ProbeReserved[Scratch->ProbeReservedCount].start = Start;
        Scratch->ProbeReserved[Scratch->ProbeReservedCount].size = Size;
        Scratch->ProbeReservedCount++;
    }

    if (IncludeInExtra) {
        dupExtra = FALSE;
        for (i = 0u; i < Scratch->ExtraReservedCount; i++) {
            if (Scratch->ExtraReserved[i].start == Start &&
                Scratch->ExtraReserved[i].size == Size)
            {
                dupExtra = TRUE;
                break;
            }
        }
        if (!dupExtra) {
            /* Keep room for GOP (if any), IP discovery TMR, and optional UMA tail reserve. */
            uint32_t reservedSlots = 2u + Scratch->HasGopFb;
            if (Scratch->ExtraReservedCount + reservedSlots >= NAGI_PHX_MAX_RESERVED) {
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            Scratch->ExtraReserved[Scratch->ExtraReservedCount].start = Start;
            Scratch->ExtraReserved[Scratch->ExtraReservedCount].size = Size;
            Scratch->ExtraReservedCount++;
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS PhoenixReadDcnPipeReg(_Inout_ PHOENIX_KMD_STATE *State,
                                      uint32_t Bar5Dwords,
                                      uint32_t Pipe,
                                      uint32_t Reg0Offset,
                                      _Out_ uint32_t *OutVal)
{
    uint32_t dwOff;
    ULONG rawVal;
    NTSTATUS status;

    *OutVal = 0u;
    dwOff = 0u;
    rawVal = 0u;
    if (!Bc250PhxDcn314PipeRegOffset(State->DmuSeg2Dw, Pipe, Reg0Offset, Bar5Dwords, &dwOff)) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    status = PhoenixHostReadMmio32(State, dwOff, &rawVal);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    *OutVal = (uint32_t)rawVal;
    return STATUS_SUCCESS;
}

static NTSTATUS PhoenixScanDcnPlanes(_Inout_ PHOENIX_KMD_STATE *State,
                                     _Inout_ PHOENIX_START_SCRATCH *Scratch)
{
    uint32_t bar5Dwords;
    uint32_t pipe;
    ULONG activeCount;
    NTSTATUS status;

    bar5Dwords = (uint32_t)(State->Bar5Len / 4ULL);
    activeCount = 0u;
    Scratch->HasGopFb = 0u;
    Scratch->GopFbStart = 0ULL;
    Scratch->GopFbSize = 0ULL;
    Scratch->ProbeReservedCount = 0u;
    Scratch->ExtraReservedCount = 0u;
    RtlZeroMemory(Scratch->ProbeReserved, sizeof(Scratch->ProbeReserved));
    RtlZeroMemory(Scratch->ExtraReserved, sizeof(Scratch->ExtraReserved));

    for (pipe = 0u; pipe < BC250_PHX_DCN314_PIPE_COUNT; pipe++) {
        RtlZeroMemory(&Scratch->PipeRegs, sizeof(Scratch->PipeRegs));
        Scratch->PipeRegs.PipeIndex = pipe;

        status = PhoenixReadDcnPipeReg(State, bar5Dwords, pipe, BC250_PHX_DCN314_HUBP0_SURFACE_CONFIG, &Scratch->PipeRegs.SurfaceConfig);
        if (NT_SUCCESS(status)) {
            status = PhoenixReadDcnPipeReg(State, bar5Dwords, pipe, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_DIM, &Scratch->PipeRegs.ViewportDim);
        }
        if (NT_SUCCESS(status)) {
            status = PhoenixReadDcnPipeReg(State, bar5Dwords, pipe, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &Scratch->PipeRegs.DchubpCntl);
        }
        if (NT_SUCCESS(status)) {
            status = PhoenixReadDcnPipeReg(State, bar5Dwords, pipe, BC250_PHX_DCN314_HUBPREQ0_SURFACE_PITCH, &Scratch->PipeRegs.SurfacePitch);
        }
        if (NT_SUCCESS(status)) {
            status = PhoenixReadDcnPipeReg(State, bar5Dwords, pipe, BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR, &Scratch->PipeRegs.PrimaryAddrLo);
        }
        if (NT_SUCCESS(status)) {
            status = PhoenixReadDcnPipeReg(State, bar5Dwords, pipe, BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR_HI, &Scratch->PipeRegs.PrimaryAddrHi);
        }
        if (NT_SUCCESS(status)) {
            status = PhoenixReadDcnPipeReg(State, bar5Dwords, pipe, BC250_PHX_DCN314_HUBPREQ0_META_ADDR, &Scratch->PipeRegs.MetaAddrLo);
        }
        if (NT_SUCCESS(status)) {
            status = PhoenixReadDcnPipeReg(State, bar5Dwords, pipe, BC250_PHX_DCN314_HUBPREQ0_META_ADDR_HI, &Scratch->PipeRegs.MetaAddrHi);
        }
        if (NT_SUCCESS(status)) {
            status = PhoenixReadDcnPipeReg(State, bar5Dwords, pipe, BC250_PHX_DCN314_HUBPREQ0_SURFACE_CONTROL, &Scratch->PipeRegs.SurfaceControl);
        }
        if (NT_SUCCESS(status)) {
            status = PhoenixReadDcnPipeReg(State, bar5Dwords, pipe, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL, &Scratch->PipeRegs.FlipControl);
        }
        if (NT_SUCCESS(status)) {
            status = PhoenixReadDcnPipeReg(State, bar5Dwords, pipe, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE, &Scratch->PipeRegs.EarliestInuseLo);
        }
        if (NT_SUCCESS(status)) {
            status = PhoenixReadDcnPipeReg(State, bar5Dwords, pipe, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI, &Scratch->PipeRegs.EarliestInuseHi);
        }
        if (!NT_SUCCESS(status)) {
            GuardLog("phx: dcn pipe %u read failed (0x%08X)", pipe, status);
            return STATUS_DEVICE_DATA_ERROR;
        }

        if (!Bc250PhxDcn314DecodePipe(&Scratch->PipeRegs,
                                      Scratch->Geo.VramMcBase,
                                      Scratch->Geo.VramLength,
                                      &Scratch->Plane))
        {
            return STATUS_DEVICE_DATA_ERROR;
        }

        if (Scratch->Plane.Active != 0u) {
            activeCount++;
            GuardLog("phx: dcn pipe=%u %ux%u vmid=%u dcc=%u flip=%u unk=%u",
                     pipe, Scratch->Plane.Width, Scratch->Plane.Height,
                     Scratch->Plane.Vmid, Scratch->Plane.DccEnabled,
                     Scratch->Plane.FlipPending, Scratch->Plane.UnknownTranslation);
            GuardLog("phx: dcn pipe=%u pri=0x%llX inuse=0x%llX bytes=0x%llX",
                     pipe, Scratch->Plane.PrimaryAddr,
                     Scratch->Plane.EarliestInuseAddr, Scratch->Plane.SurfaceBytes);

            /* UnknownTranslation includes FlipPending != 0; fail closed immediately. */
            if (Scratch->Plane.UnknownTranslation != 0u || Scratch->Plane.FlipPending != 0u) {
                GuardLog("phx: dcn pipe=%u unknown/flip-pending scanout, refused", pipe);
                return STATUS_DEVICE_DATA_ERROR;
            }

            status = PhoenixAppendReservedPair(Scratch,
                                               Scratch->Plane.PrimaryAddr,
                                               Scratch->Plane.SurfaceBytes,
                                               TRUE);
            if (!NT_SUCCESS(status)) {
                return status;
            }

            if (Scratch->Plane.EarliestInuseAddr != 0ULL &&
                Scratch->Plane.EarliestInuseAddr != Scratch->Plane.PrimaryAddr)
            {
                status = PhoenixAppendReservedPair(Scratch,
                                                   Scratch->Plane.EarliestInuseAddr,
                                                   Scratch->Plane.SurfaceBytes,
                                                   TRUE);
                if (!NT_SUCCESS(status)) {
                    return status;
                }
            }

            if (Scratch->Plane.DccEnabled != 0u) {
                status = PhoenixAppendReservedPair(Scratch,
                                                   Scratch->Plane.MetaAddr,
                                                   Scratch->Plane.MetaBytes,
                                                   TRUE);
                if (!NT_SUCCESS(status)) {
                    return status;
                }
            }
        }
    }

    if (activeCount == 0u) {
        ULONGLONG gopFloorBytes;

        gopFloorBytes = 0x1000000ULL;
        if (Scratch->Geo.VramLength <= 0x2000000ULL) {
            gopFloorBytes = (Scratch->Geo.VramLength / 4ULL) & ~4095ULL;
        }
        if (gopFloorBytes > 0ULL) {
            status = PhoenixAppendReservedPair(Scratch,
                                               Scratch->Geo.VramMcBase,
                                               gopFloorBytes,
                                               TRUE);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            GuardLog("phx: dcn blanked, reserved low-vram gop floor=0x%llX", gopFloorBytes);
        }
    }

    State->ActivePlaneCount = activeCount;
    GuardLog("phx: dcn active=%u probe_res=%u inv_extra=%u gop=%u",
             State->ActivePlaneCount, Scratch->ProbeReservedCount,
             Scratch->ExtraReservedCount, Scratch->HasGopFb);
    return STATUS_SUCCESS;
}

static NTSTATUS PhoenixRunUmaAliasCheck(_Inout_ PHOENIX_KMD_STATE *State,
                                        _Inout_ PHOENIX_START_SCRATCH *Scratch)
{
    PHYSICAL_ADDRESS paBar0;
    PHYSICAL_ADDRESS paVramLo;
    PVOID vaBar0;
    PVOID vaVramLo;
    PVOID vaWc;
    int rc;

    rc = Bc250PhxUmaPlanProbePages(&Scratch->Geo,
                                   Scratch->ProbeReserved,
                                   Scratch->ProbeReservedCount,
                                   &Scratch->Plan);
    if (rc != BC250_PHX_UMA_OK) {
        GuardLog("phx: uma probe plan failed rc=%d", rc);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    State->UmaTopReserved = Scratch->Plan.RecommendedVramTopReserved;
    RtlZeroMemory(&Scratch->Results, sizeof(Scratch->Results));

    /* Step 2: BAR0 vs FB_OFFSET<<24 alias check at OffsetLo (pre-start, 0 GPU writes).
     * Save BOTH origBar0 and origVram BEFORE writing CanaryAlias to vaVramLo, and restore
     * origVram to vaVramLo so an alias mismatch NEVER clobbers vaVramLo with vaBar0's bytes. */
    paBar0.QuadPart = (LONGLONG)(Scratch->Geo.Bar0Physical + Scratch->Plan.OffsetLo);
    paVramLo.QuadPart = (LONGLONG)(Scratch->Geo.VramPhysical + Scratch->Plan.OffsetLo);
    vaBar0 = MmMapIoSpaceEx(paBar0, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    vaVramLo = MmMapIoSpaceEx(paVramLo, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (vaBar0 != NULL && vaVramLo != NULL) {
        ULONGLONG origBar0;
        ULONGLONG origVram;
        ULONGLONG rb;

        Scratch->Results.AliasMapOk = 1u;
        origBar0 = READ_REGISTER_ULONG64((volatile ULONG64 *)vaBar0);
        origVram = READ_REGISTER_ULONG64((volatile ULONG64 *)vaVramLo);
        WRITE_REGISTER_ULONG64((volatile ULONG64 *)vaVramLo, Scratch->Plan.CanaryAlias);
        rb = READ_REGISTER_ULONG64((volatile ULONG64 *)vaBar0);
        WRITE_REGISTER_ULONG64((volatile ULONG64 *)vaVramLo, origVram);
        (void)READ_REGISTER_ULONG64((volatile ULONG64 *)vaVramLo);
        Scratch->Results.AliasReadback = rb;
        if (rb != Scratch->Plan.CanaryAlias) {
            GuardLog("phx: uma alias mismatch orig_b0=0x%llX orig_v=0x%llX",
                     origBar0, origVram);
        }
    }
    if (vaVramLo != NULL) {
        MmUnmapIoSpace(vaVramLo, PAGE_SIZE);
    }
    if (vaBar0 != NULL) {
        MmUnmapIoSpace(vaBar0, PAGE_SIZE);
    }

    /* Probe WC attribute on VramPhys + OffsetLo after UC unmaps (no conflicting PAT aliases). */
    vaWc = MmMapIoSpaceEx(paVramLo, PAGE_SIZE, PAGE_READWRITE | PAGE_WRITECOMBINE);
    if (vaWc != NULL) {
        Scratch->Results.AliasWcMapOk = 1u;
        MmUnmapIoSpace(vaWc, PAGE_SIZE);
    }

    if (Scratch->Results.AliasMapOk == 0u ||
        Scratch->Results.AliasReadback != Scratch->Plan.CanaryAlias)
    {
        GuardLog("phx: uma alias FAIL map=%u rb=0x%llX exp=0x%llX",
                 Scratch->Results.AliasMapOk,
                 Scratch->Results.AliasReadback,
                 Scratch->Plan.CanaryAlias);
        return STATUS_DEVICE_DATA_ERROR;
    }

    GuardLog("phx: uma alias PASS off_lo=0x%llX wc=%u above=%u",
             Scratch->Plan.OffsetLo,
             Scratch->Results.AliasWcMapOk,
             Scratch->Plan.RequiresAboveBar0Probe);
    return STATUS_SUCCESS;
}

static NTSTATUS PhoenixBuildInventoryAndBackings(_In_ const BC250_DEVICE *Device,
                                                 _Inout_ PHOENIX_KMD_STATE *State,
                                                 _Inout_ PHOENIX_START_SCRATCH *Scratch)
{
    ULONGLONG vramStart;
    ULONGLONG vramSize;
    ULONGLONG vramEnd;
    ULONGLONG gartStart;
    ULONGLONG gartPdBytes;
    ULONGLONG remapOffset;
    uint32_t missingOps;
    uint32_t i;
    int rc;

    vramStart = Scratch->Geo.VramMcBase;
    vramSize = Scratch->Geo.VramLength;
    vramEnd = vramStart + vramSize;
    gartStart = (vramEnd + PHX_GART_ALIGN_MASK) & ~PHX_GART_ALIGN_MASK;
    if (gartStart < vramEnd || gartStart > (PHX_MC_48BIT_LIMIT - PHX_GART_SIZE_BYTES)) {
        if (vramStart >= PHX_GART_SIZE_BYTES) {
            gartStart = (vramStart - PHX_GART_SIZE_BYTES) & ~PHX_GART_ALIGN_MASK;
        } else {
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }
    }

    if (State->Bar5Len >= (PHX_RMMIO_REMAP_PREF + 8ULL)) {
        remapOffset = PHX_RMMIO_REMAP_PREF;
    } else if (State->Bar5Len >= (PHX_RMMIO_REMAP_FALLBACK + 8ULL)) {
        remapOffset = PHX_RMMIO_REMAP_FALLBACK;
    } else {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* Protect the recommended top-of-VRAM tail below the 64 KiB IP discovery TMR. */
    if (State->UmaTopReserved > (ULONGLONG)BC250_IP_IMAGE_BELOW_END &&
        State->UmaTopReserved < vramSize &&
        (Scratch->ExtraReservedCount + Scratch->HasGopFb + 2u) <= NAGI_PHX_MAX_RESERVED)
    {
        Scratch->ExtraReserved[Scratch->ExtraReservedCount].start = vramStart + (vramSize - State->UmaTopReserved);
        Scratch->ExtraReserved[Scratch->ExtraReservedCount].size = State->UmaTopReserved - (ULONGLONG)BC250_IP_IMAGE_BELOW_END;
        Scratch->ExtraReservedCount++;
    }

    RtlZeroMemory(&Scratch->HostInput, sizeof(Scratch->HostInput));
    Scratch->HostInput.VendorId = (uint16_t)Device->PciIdentity.Vendor;
    Scratch->HostInput.DeviceId = (uint16_t)Device->PciIdentity.Device;
    Scratch->HostInput.SubsysVendorId = (uint16_t)(Device->PciIdentity.Subsystem & 0xFFFFu);
    Scratch->HostInput.SubsysDeviceId = (uint16_t)((Device->PciIdentity.Subsystem >> 16) & 0xFFFFu);
    Scratch->HostInput.RevisionId = (uint8_t)Device->PciIdentity.Revision;

    Scratch->HostInput.Bar0FbStart = (uint64_t)State->Bar0Phys.QuadPart;
    Scratch->HostInput.Bar0FbLen = State->Bar0Len;
    Scratch->HostInput.Bar2DoorbellStart = (uint64_t)State->Bar2Phys.QuadPart;
    Scratch->HostInput.Bar2DoorbellLen = State->Bar2Len;
    Scratch->HostInput.Bar5MmioStart = (uint64_t)State->Bar5Phys.QuadPart;
    Scratch->HostInput.Bar5MmioLen = State->Bar5Len;

    Scratch->HostInput.MsiCountState = NAGI_PHX_MSI_COUNT_VERIFIED;
    Scratch->HostInput.MsiMessageCount = 1u;
    Scratch->HostInput.MsiMessageNumber = 0u;

    Scratch->HostInput.IsApu = 1u;
    Scratch->HostInput.IsPassthrough = 0u;
    Scratch->HostInput.EnableMes = 1u;
    Scratch->HostInput.EnableUniMes = 0u;
    Scratch->HostInput.EnableUmschMm = 0u;
    Scratch->HostInput.HasDcSupport = 0u;
    Scratch->HostInput.GartPdInSystem = 1u;
    Scratch->HostInput.RequireM4MemoryProof = 0u;
    Scratch->HostInput.EnableM5Runtime = 1u;

    Scratch->HostInput.VramStart = vramStart;
    Scratch->HostInput.VramSize = vramSize;
    Scratch->HostInput.VramBaseOffset = Scratch->Geo.VramPhysical;
    Scratch->HostInput.GartStart = gartStart;
    Scratch->HostInput.GartSize = PHX_GART_SIZE_BYTES;
    Scratch->HostInput.RmmioRemapOffset = remapOffset;
    Scratch->HostInput.VmNumLevel = PHX_VM_NUM_LEVEL;
    Scratch->HostInput.VmBlockSize = PHX_VM_BLOCK_SIZE;
    Scratch->HostInput.VmMaxPfn = PHX_VM_MAX_PFN;

    Scratch->HostInput.HasGopFb = Scratch->HasGopFb;
    Scratch->HostInput.GopFbStart = Scratch->GopFbStart;
    Scratch->HostInput.GopFbSize = Scratch->GopFbSize;
    Scratch->HostInput.ReserveIpDiscoveryTmr = 1u;
    Scratch->HostInput.ExtraReservedCount = Scratch->ExtraReservedCount;
    for (i = 0u; i < Scratch->ExtraReservedCount; i++) {
        Scratch->HostInput.ExtraReserved[i] = Scratch->ExtraReserved[i];
    }

    /* Populate baseline State->Inventory (apertures + reserved ranges) before host BO allocations. */
    rc = Bc250PhxInvBuildFromIpTable(&State->CapturedTable, &Scratch->HostInput, &State->Inventory);
    if (rc != BC250_PHX_INV_OK) {
        GuardLog("phx: baseline inv build failed rc=%d", rc);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    PhoenixHostInitOps(State);

    /* Allocate the 3 M4 owned backings: DummyBo (4 KiB GTT), GartPdBo (1 MiB GTT for 512 MiB GART),
     * and ScratchBo (4 KiB VRAM strictly below VramLength - UmaTopReserved avoiding ExtraReserved). */
    rc = PhoenixHostAllocDmaBo(State, PAGE_SIZE, PAGE_SIZE, BC250_PHX_DMA_DOMAIN_GTT, &State->DummyBo);
    if (rc != NAGI_PHX_OK) {
        GuardLog("phx: dummy bo alloc failed rc=%d", rc);
        return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
    }

    gartPdBytes = (PHX_GART_SIZE_BYTES >> 12) * 8ULL;
    rc = PhoenixHostAllocDmaBo(State, gartPdBytes, PAGE_SIZE, BC250_PHX_DMA_DOMAIN_GTT, &State->GartPdBo);
    if (rc != NAGI_PHX_OK) {
        GuardLog("phx: gart pd bo alloc failed rc=%d", rc);
        return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
    }

    rc = PhoenixHostAllocDmaBo(State, PAGE_SIZE, PAGE_SIZE, BC250_PHX_DMA_DOMAIN_VRAM, &State->ScratchBo);
    if (rc != NAGI_PHX_OK) {
        GuardLog("phx: scratch bo alloc failed rc=%d", rc);
        return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
    }
    if (State->ScratchBo.gpu_mc_addr < vramStart ||
        (State->ScratchBo.gpu_mc_addr - vramStart) >= (vramSize - State->UmaTopReserved) ||
        State->ScratchBo.size > ((vramSize - State->UmaTopReserved) - (State->ScratchBo.gpu_mc_addr - vramStart)))
    {
        GuardLog("phx: scratch bo outside usable vram mc=0x%llX", State->ScratchBo.gpu_mc_addr);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* Rebuild final M4/M5 inventory with all 3 owned backings and RequireM4MemoryProof = 1. */
    Scratch->HostInput.RequireM4MemoryProof = 1u;
    Scratch->HostInput.DummyPagePa = State->DummyBo.phys_addr;
    Scratch->HostInput.DummyPageSize = State->DummyBo.size;
    Scratch->HostInput.GartPdAddr = State->GartPdBo.phys_addr;
    Scratch->HostInput.GartPdSize = State->GartPdBo.size;
    Scratch->HostInput.MemScratchGpuAddr = State->ScratchBo.gpu_mc_addr;
    Scratch->HostInput.MemScratchSize = State->ScratchBo.size;

    rc = Bc250PhxInvBuildFromIpTable(&State->CapturedTable, &Scratch->HostInput, &State->Inventory);
    if (rc != BC250_PHX_INV_OK) {
        GuardLog("phx: m4 inv build failed rc=%d", rc);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    rc = nagi_phx_validate_m4_inventory(&State->Inventory);
    if (rc != NAGI_PHX_OK) {
        GuardLog("phx: m4 inv validate failed rc=%d", rc);
        return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
    }

    missingOps = 0u;
    rc = Bc250PhxHostOpsValidate(&State->Inventory, &State->Ops, &missingOps);
    if (rc != BC250_PHX_HOST_OK) {
        GuardLog("phx: host ops incomplete mask=0x%08X", missingOps);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    GuardLog("phx: inv ok rows=%u res=%u gart=0x%llX",
             State->Inventory.ip_row_count, State->Inventory.reserved_range_count, gartStart);
    return STATUS_SUCCESS;
}

static NTSTATUS PhoenixEnsureSdmaBos(_Inout_ PHOENIX_KMD_STATE *State)
{
    BOOLEAN allocatedAny;
    int rc;

    allocatedAny = FALSE;

    if (State->SdmaSrcBo.handle == NULL) {
        rc = PhoenixHostAllocDmaBo(State, PAGE_SIZE, PAGE_SIZE, BC250_PHX_DMA_DOMAIN_GTT, &State->SdmaSrcBo);
        if (rc != NAGI_PHX_OK) {
            GuardLog("phx: sdma src bo alloc failed rc=%d", rc);
            return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
        }
        allocatedAny = TRUE;
    }
    if (State->SdmaDstBo.handle == NULL) {
        rc = PhoenixHostAllocDmaBo(State, PAGE_SIZE, PAGE_SIZE, BC250_PHX_DMA_DOMAIN_GTT, &State->SdmaDstBo);
        if (rc != NAGI_PHX_OK) {
            GuardLog("phx: sdma dst bo alloc failed rc=%d", rc);
            return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
        }
        allocatedAny = TRUE;
    }
    if (State->SdmaIbBo.handle == NULL) {
        rc = PhoenixHostAllocDmaBo(State, PAGE_SIZE, PAGE_SIZE, BC250_PHX_DMA_DOMAIN_GTT, &State->SdmaIbBo);
        if (rc != NAGI_PHX_OK) {
            GuardLog("phx: sdma ib bo alloc failed rc=%d", rc);
            return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
        }
        allocatedAny = TRUE;
    }

    if (State->SdmaSrcBo.cpu_va == NULL || State->SdmaDstBo.cpu_va == NULL ||
        State->SdmaIbBo.cpu_va == NULL || (State->SdmaIbBo.gpu_mc_addr & 31ULL) != 0ULL)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (allocatedAny) {
        rc = PhoenixHostFlushGartTlb(State);
        if (rc != NAGI_PHX_OK) {
            GuardLog("phx: gart tlb flush failed rc=%d", rc);
            return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS PhoenixRunSdmaCopy(_Inout_ PHOENIX_KMD_STATE *State,
                                   uint64_t SrcMc,
                                   uint64_t DstMc,
                                   uint32_t ByteCount)
{
    uint32_t *ib;
    NagiPhxIrqDrainStats staleStats;
    NagiPhxSdmaCopyBoundary boundary;
    NagiPhxIbDesc ibDesc;
    KIRQL oldIrql;
    uint32_t baseComp;
    uint32_t baseSub;
    uint32_t expectedWb;
    uint32_t fenceSeq;
    uint32_t compSeq;
    uint32_t subSeq;
    uint64_t baseRptr;
    uint64_t baseWptr;
    uint64_t afterRptr;
    uint64_t expectedWptr;
    uint64_t obsRptr;
    uint64_t curWptr;
    uint64_t observedGen;
    LARGE_INTEGER timeout;
    NTSTATUS status;
    NTSTATUS waitStatus;
    int rc;

    if (State == NULL || State->Adapter == NULL ||
        ByteCount == 0u || ByteCount > 0x3FFFFFFFu)
    {
        return STATUS_INVALID_PARAMETER;
    }

    status = PhoenixEnsureSdmaBos(State);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* Emit exact Linux v7.3 sdma_v6_0_emit_copy_buffer 7-DWORD linear copy packet + NOP pad. */
    ib = (uint32_t *)State->SdmaIbBo.cpu_va;
    ib[0] = PHX_SDMA_OP_COPY_LINEAR;
    ib[1] = ByteCount - 1u;
    ib[2] = 0u;
    ib[3] = (uint32_t)(SrcMc & 0xFFFFFFFFULL);
    ib[4] = (uint32_t)(SrcMc >> 32);
    ib[5] = (uint32_t)(DstMc & 0xFFFFFFFFULL);
    ib[6] = (uint32_t)(DstMc >> 32);
    ib[7] = 0u; /* SDMA_OP_NOP padding to 8-DW boundary matching sdma_v6_0_ring_pad_ib */
    KeMemoryBarrier();

    /* Drain any stale IH ring entries under IhDrainLock before arming the copy boundary. */
    RtlZeroMemory(&staleStats, sizeof(staleStats));
    KeAcquireSpinLock(&State->IhDrainLock, &oldIrql);
    (void)nagi_phx_irq_drain_dpc(State->Adapter, 64u, &staleStats);
    if (staleStats.last_sdma_trap_ts != 0ULL) {
        PhoenixUpdateLastIvTs(State, staleStats.last_sdma_trap_ts);
    }
    KeReleaseSpinLock(&State->IhDrainLock, oldIrql);

    baseComp = 0u;
    baseSub = 0u;
    rc = nagi_phx_queue_read_fence(State->Adapter, NAGI_PHX_QUEUE_SDMA, &baseComp, &baseSub);
    if (rc != NAGI_PHX_OK) {
        GuardLog("phx: sdma baseline fence read failed rc=%d", rc);
        return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
    }
    if (baseComp != baseSub) {
        GuardLog("phx: sdma ring busy before copy comp=%u sub=%u", baseComp, baseSub);
        return STATUS_DEVICE_BUSY;
    }

    baseRptr = 0ULL;
    baseWptr = 0ULL;
    rc = nagi_phx_sdma_read_ring_ptrs(State->Adapter, &baseRptr, &baseWptr);
    if (rc != NAGI_PHX_OK) {
        GuardLog("phx: sdma baseline ptr read failed rc=%d", rc);
        return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
    }
    if (baseRptr != baseWptr) {
        GuardLog("phx: sdma ptr busy rptr=%llu wptr=%llu", baseRptr, baseWptr);
        return STATUS_DEVICE_BUSY;
    }

    expectedWb = (baseSub == 0xFFFFFFFFu) ? 1u : (baseSub + 1u);
    RtlZeroMemory(&boundary, sizeof(boundary));
    boundary.rptr = baseRptr;
    boundary.wptr = baseWptr;
    boundary.wb_val = baseComp;
    boundary.expected_wb_val = expectedWb;
    boundary.min_iv_timestamp =
        ((uint64_t)InterlockedCompareExchange64(&State->LastIvTimestamp, 0LL, 0LL)) &
        PHX_IV_TS_48BIT_MASK;

    rc = nagi_phx_sdma_arm_copy_boundary(State->Adapter, &boundary);
    if (rc != NAGI_PHX_OK) {
        GuardLog("phx: sdma arm boundary failed rc=%d", rc);
        return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
    }

    KeClearEvent(&State->SdmaTrapEvent);

    RtlZeroMemory(&ibDesc, sizeof(ibDesc));
    ibDesc.gpu_mc_addr = State->SdmaIbBo.gpu_mc_addr;
    ibDesc.length_dw = PHX_SDMA_COPY_IB_DWORDS;
    ibDesc.flags = 0u;

    fenceSeq = 0u;
    /* Pass vm_pd_addr = 0 on VMID 0: GART PD is already programmed with VALID|SYSTEM|SNOOPED
     * by gfxhub_v3_0_gart_enable and flushed via PhoenixHostFlushGartTlb. */
    rc = nagi_phx_queue_submit_ibs(State->Adapter,
                                   NAGI_PHX_QUEUE_SDMA,
                                   0u,
                                   0ULL,
                                   &ibDesc,
                                   1u,
                                   &fenceSeq);
    if (rc != NAGI_PHX_OK) {
        (void)nagi_phx_sdma_reset_copy_boundary(State->Adapter);
        GuardLog("phx: sdma submit_ibs failed rc=%d", rc);
        return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
    }

    afterRptr = 0ULL;
    expectedWptr = 0ULL;
    rc = nagi_phx_sdma_read_ring_ptrs(State->Adapter, &afterRptr, &expectedWptr);
    if (rc != NAGI_PHX_OK || expectedWptr <= baseWptr) {
        (void)nagi_phx_sdma_reset_copy_boundary(State->Adapter);
        GuardLog("phx: sdma post-submit ptr FAIL rc=%d base=%llu exp=%llu",
                 rc, baseWptr, expectedWptr);
        return (rc != NAGI_PHX_OK)
                   ? (NTSTATUS)Bc250PhxErrorToNtStatus(rc)
                   : STATUS_DEVICE_DATA_ERROR;
    }

    timeout.QuadPart = -((LONGLONG)PHX_SDMA_PROOF_TIMEOUT_MS * 10000LL);
    waitStatus = KeWaitForSingleObject(&State->SdmaTrapEvent,
                                       Executive,
                                       KernelMode,
                                       FALSE,
                                       &timeout);

    compSeq = 0u;
    subSeq = 0u;
    (void)nagi_phx_queue_read_fence(State->Adapter, NAGI_PHX_QUEUE_SDMA, &compSeq, &subSeq);
    obsRptr = 0ULL;
    curWptr = 0ULL;
    (void)nagi_phx_sdma_read_ring_ptrs(State->Adapter, &obsRptr, &curWptr);
    if (waitStatus == STATUS_SUCCESS && obsRptr != expectedWptr) {
        ULONG rptrWait;
        for (rptrWait = 0u; rptrWait < 5u && obsRptr != expectedWptr; rptrWait++) {
            KeStallExecutionProcessor(10u);
            if (nagi_phx_sdma_read_ring_ptrs(State->Adapter, &obsRptr, &curWptr) != NAGI_PHX_OK) {
                break;
            }
        }
        if (obsRptr != expectedWptr && KeGetCurrentIrql() == PASSIVE_LEVEL) {
            LARGE_INTEGER delay1ms;
            delay1ms.QuadPart = -10000LL;
            (void)KeDelayExecutionThread(KernelMode, FALSE, &delay1ms);
            (void)nagi_phx_sdma_read_ring_ptrs(State->Adapter, &obsRptr, &curWptr);
        }
    }
    observedGen = (uint64_t)InterlockedCompareExchange64(&State->LastSdmaTrapGen, 0LL, 0LL);

    /* Mandatory correlated writeback + MSI SDMA_TRAP proof: a 0-IRQ writeback MUST FAIL. */
    rc = nagi_phx_sdma_verify_copy_proof(State->Adapter,
                                         compSeq,
                                         obsRptr,
                                         expectedWptr,
                                         observedGen);
    if (waitStatus != STATUS_SUCCESS || rc != NAGI_PHX_OK) {
        (void)nagi_phx_sdma_reset_copy_boundary(State->Adapter);
        GuardLog("phx: sdma proof FAIL wait=0x%08X rc=%d wb=%u/%u",
                 waitStatus, rc, compSeq, fenceSeq);
        GuardLog("phx: sdma proof FAIL r=%llu w=%llu gen=%llu",
                 obsRptr, expectedWptr, observedGen);
        if (rc != NAGI_PHX_OK) {
            return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
        }
        return STATUS_IO_TIMEOUT;
    }

    return STATUS_SUCCESS;
}

static NTSTATUS PhoenixRunSdma4kProof(_Inout_ PHOENIX_KMD_STATE *State)
{
    uint32_t *src;
    uint32_t i;
    SIZE_T matched;
    NTSTATUS status;

    status = PhoenixEnsureSdmaBos(State);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    src = (uint32_t *)State->SdmaSrcBo.cpu_va;
    for (i = 0u; i < (PAGE_SIZE / sizeof(uint32_t)); i++) {
        src[i] = 0xA55A0000u ^ (i * 0x01010101u);
        ((uint32_t *)State->SdmaDstBo.cpu_va)[i] = 0u;
    }
    KeMemoryBarrier();

    status = PhoenixRunSdmaCopy(State,
                                State->SdmaSrcBo.gpu_mc_addr,
                                State->SdmaDstBo.gpu_mc_addr,
                                PAGE_SIZE);
    GuardLog("phx: sdma 4k copy st=0x%08X irq=%ld dpc=%ld trap=%ld",
             status,
             InterlockedCompareExchange(&State->IrqSeenCount, 0, 0),
             InterlockedCompareExchange(&State->DpcDrainedCount, 0, 0),
             InterlockedCompareExchange(&State->SdmaTrapCount, 0, 0));
    if (!NT_SUCCESS(status)) {
        return status;
    }

    KeMemoryBarrier();
    matched = RtlCompareMemory(State->SdmaSrcBo.cpu_va, State->SdmaDstBo.cpu_va, PAGE_SIZE);
    if (matched != PAGE_SIZE) {
        const volatile uint32_t *dstDw = (const volatile uint32_t *)State->SdmaDstBo.cpu_va;
        const volatile uint64_t *ptes = (const volatile uint64_t *)State->GartPdBo.cpu_va;
        uint64_t maxPtes = State->GartPdBo.size / sizeof(uint64_t);
        uint64_t pteIb = 0ULL;
        uint64_t pteDst = 0ULL;
        uint32_t dummy0 = (State->DummyBo.cpu_va != NULL) ? *(const volatile uint32_t *)State->DummyBo.cpu_va : 0u;
        if (ptes != NULL) {
            if (State->SdmaIbBo.gpu_mc_addr >= State->Inventory.gart_start) {
                uint64_t ibIdx = (State->SdmaIbBo.gpu_mc_addr - State->Inventory.gart_start) >> 12;
                if (ibIdx < maxPtes) {
                    pteIb = ptes[ibIdx];
                }
            }
            if (State->SdmaDstBo.gpu_mc_addr >= State->Inventory.gart_start) {
                uint64_t dstIdx = (State->SdmaDstBo.gpu_mc_addr - State->Inventory.gart_start) >> 12;
                if (dstIdx < maxPtes) {
                    pteDst = ptes[dstIdx];
                }
            }
        }
        GuardLog("phx: sdma 4k verify FAIL matched=%u/%u dst0=0x%08X dst1=0x%08X dummy0=0x%08X",
                 (ULONG)matched, (ULONG)PAGE_SIZE, dstDw[0], dstDw[1], dummy0);
        GuardLog("phx: sdma 4k mc src=0x%llX dst=0x%llX ib=0x%llX",
                 State->SdmaSrcBo.gpu_mc_addr, State->SdmaDstBo.gpu_mc_addr, State->SdmaIbBo.gpu_mc_addr);
        GuardLog("phx: sdma 4k pte ib=0x%llX dst=0x%llX", pteIb, pteDst);
        return STATUS_DEVICE_DATA_ERROR;
    }

    GuardLog("phx: sdma 4k proof PASS (4096/4096 bytes, trap=%ld)",
             InterlockedCompareExchange(&State->SdmaTrapCount, 0, 0));
    return STATUS_SUCCESS;
}

static BOOLEAN PhoenixMcPageConflictsLiveBo(_Inout_ PHOENIX_KMD_STATE *State,
                                            ULONGLONG McAddr)
{
    KIRQL oldIrql;
    uint32_t i;
    BOOLEAN conflict;

    conflict = FALSE;
    KeAcquireSpinLock(&State->BoLock, &oldIrql);
    for (i = 0u; i < BC250_PHX_HOST_MAX_BOS; i++) {
        const BC250_PHX_HOST_BO_ENTRY *e;

        e = &State->BoLedger.Entries[i];
        if (e->State == BC250_PHX_BO_SLOT_FREE) {
            continue;
        }
        if (Bc250PhxHostU64RangesOverlap(McAddr, PAGE_SIZE, e->Bo.gpu_mc_addr, e->Bo.size)) {
            conflict = TRUE;
            break;
        }
    }
    KeReleaseSpinLock(&State->BoLock, oldIrql);
    return conflict;
}

static void PhoenixProbeCarveoutPageSdma(_Inout_ PHOENIX_KMD_STATE *State,
                                         ULONGLONG VramPhysAddr,
                                         ULONGLONG VramMcAddr,
                                         ULONGLONG CanaryCpuToGpu,
                                         ULONGLONG CanaryGpuToCpu,
                                         _Out_ uint32_t *OutUcMapOk,
                                         _Out_ uint32_t *OutWcMapOk,
                                         _Out_ uint32_t *OutCpuToGpuOk,
                                         _Out_ uint64_t *OutCpuToGpuRead,
                                         _Out_ uint32_t *OutGpuToCpuOk,
                                         _Out_ uint64_t *OutGpuToCpuRead)
{
    PHYSICAL_ADDRESS pa;
    PVOID vaUc;
    PVOID vaWc;

    *OutUcMapOk = 0u;
    *OutWcMapOk = 0u;
    *OutCpuToGpuOk = 0u;
    *OutCpuToGpuRead = 0ULL;
    *OutGpuToCpuOk = 0u;
    *OutGpuToCpuRead = 0ULL;

    if (PhoenixMcPageConflictsLiveBo(State, VramMcAddr)) {
        GuardLog("phx: uma probe page mc=0x%llX conflicts live BO, skipped", VramMcAddr);
        return;
    }

    pa.QuadPart = (LONGLONG)VramPhysAddr;
    vaUc = MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (vaUc != NULL) {
        ULONGLONG orig;
        ULONGLONG rb1;
        ULONGLONG rb2;
        NTSTATUS copyStatus;

        *OutUcMapOk = 1u;
        orig = READ_REGISTER_ULONG64((volatile ULONG64 *)vaUc);

        /* Direction 1 (CPU -> GPU): CPU writes CanaryCpuToGpu via UC carve-out map,
         * SDMA copies 8 bytes from VramMcAddr -> SdmaDstBo, CPU verifies SdmaDstBo. */
        WRITE_REGISTER_ULONG64((volatile ULONG64 *)vaUc, CanaryCpuToGpu);
        (void)READ_REGISTER_ULONG64((volatile ULONG64 *)vaUc);
        *(volatile ULONGLONG *)State->SdmaDstBo.cpu_va = 0ULL;
        KeMemoryBarrier();

        copyStatus = PhoenixRunSdmaCopy(State,
                                        VramMcAddr,
                                        State->SdmaDstBo.gpu_mc_addr,
                                        (uint32_t)sizeof(ULONGLONG));
        KeMemoryBarrier();
        if (NT_SUCCESS(copyStatus)) {
            rb1 = *(volatile ULONGLONG *)State->SdmaDstBo.cpu_va;
            *OutCpuToGpuRead = rb1;
            *OutCpuToGpuOk = (rb1 == CanaryCpuToGpu) ? 1u : 0u;
        }

        /* Direction 2 (GPU -> CPU): CPU writes CanaryGpuToCpu to SdmaSrcBo,
         * SDMA copies 8 bytes from SdmaSrcBo -> VramMcAddr, CPU reads back via UC map. */
        *(volatile ULONGLONG *)State->SdmaSrcBo.cpu_va = CanaryGpuToCpu;
        KeMemoryBarrier();

        copyStatus = PhoenixRunSdmaCopy(State,
                                        State->SdmaSrcBo.gpu_mc_addr,
                                        VramMcAddr,
                                        (uint32_t)sizeof(ULONGLONG));
        if (NT_SUCCESS(copyStatus)) {
            rb2 = READ_REGISTER_ULONG64((volatile ULONG64 *)vaUc);
            *OutGpuToCpuRead = rb2;
            *OutGpuToCpuOk = (rb2 == CanaryGpuToCpu) ? 1u : 0u;
        }

        /* Always restore the saved 64-bit QWORD before unmapping. */
        WRITE_REGISTER_ULONG64((volatile ULONG64 *)vaUc, orig);
        (void)READ_REGISTER_ULONG64((volatile ULONG64 *)vaUc);
        MmUnmapIoSpace(vaUc, PAGE_SIZE);
    }

    /* Probe WC attribute after UC mapping is unmapped (zero PAT conflict). */
    vaWc = MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_WRITECOMBINE);
    if (vaWc != NULL) {
        *OutWcMapOk = 1u;
        MmUnmapIoSpace(vaWc, PAGE_SIZE);
    }
}

static NTSTATUS PhoenixRunUmaAboveBar0AndVerdict(_Inout_ PHOENIX_KMD_STATE *State,
                                                 _Inout_ PHOENIX_START_SCRATCH *Scratch)
{
    const char *verdictName;
    int rc;

    /* Steps 3-4: Genuine SDMA CPU<->GPU coherence checks above BAR0 when carve-out > BAR0. */
    if (Scratch->Plan.RequiresAboveBar0Probe != 0u) {
        PhoenixProbeCarveoutPageSdma(
            State,
            Scratch->Geo.VramPhysical + Scratch->Plan.OffsetMid,
            Scratch->Geo.VramMcBase + Scratch->Plan.OffsetMid,
            Scratch->Plan.CanaryCpuToGpu,
            Scratch->Plan.CanaryGpuToCpu,
            &Scratch->Results.MidUcMapOk,
            &Scratch->Results.MidWcMapOk,
            &Scratch->Results.MidCpuToGpuOk,
            &Scratch->Results.MidCpuToGpuReadback,
            &Scratch->Results.MidGpuToCpuOk,
            &Scratch->Results.MidGpuToCpuReadback);

        PhoenixProbeCarveoutPageSdma(
            State,
            Scratch->Geo.VramPhysical + Scratch->Plan.OffsetHi,
            Scratch->Geo.VramMcBase + Scratch->Plan.OffsetHi,
            Scratch->Plan.CanaryCpuToGpu,
            Scratch->Plan.CanaryGpuToCpu,
            &Scratch->Results.HiUcMapOk,
            &Scratch->Results.HiWcMapOk,
            &Scratch->Results.HiCpuToGpuOk,
            &Scratch->Results.HiCpuToGpuReadback,
            &Scratch->Results.HiGpuToCpuOk,
            &Scratch->Results.HiGpuToCpuReadback);

        GuardLog("phx: uma mid off=0x%llX uc=%u wc=%u c2g=%u g2c=%u",
                 Scratch->Plan.OffsetMid,
                 Scratch->Results.MidUcMapOk, Scratch->Results.MidWcMapOk,
                 Scratch->Results.MidCpuToGpuOk, Scratch->Results.MidGpuToCpuOk);
        GuardLog("phx: uma hi  off=0x%llX uc=%u wc=%u c2g=%u g2c=%u",
                 Scratch->Plan.OffsetHi,
                 Scratch->Results.HiUcMapOk, Scratch->Results.HiWcMapOk,
                 Scratch->Results.HiCpuToGpuOk, Scratch->Results.HiGpuToCpuOk);
        if (Scratch->Results.HiCpuToGpuOk == 0u || Scratch->Results.HiGpuToCpuOk == 0u) {
            GuardLog("phx: uma hi rb c2g=0x%llX g2c=0x%llX",
                     Scratch->Results.HiCpuToGpuReadback,
                     Scratch->Results.HiGpuToCpuReadback);
        }
    }

    rc = Bc250PhxUmaEvaluateVerdict(&Scratch->Geo,
                                    &Scratch->Plan,
                                    &Scratch->Results,
                                    &Scratch->Verdict);
    if (rc != BC250_PHX_UMA_OK) {
        GuardLog("phx: uma verdict eval failed rc=%d", rc);
        return STATUS_DEVICE_DATA_ERROR;
    }

    State->UmaVerdict = Scratch->Verdict.Verdict;
    State->UmaCpuVisibleBytes = Scratch->Verdict.CpuVisibleVramBytes;
    State->UmaTopReserved = Scratch->Verdict.VramTopReserved;

    if (State->UmaVerdict == BC250_PHX_UMA_VERDICT_FULL_CARVEOUT_3SEG) {
        verdictName = "3-seg";
    } else if (State->UmaVerdict == BC250_PHX_UMA_VERDICT_BAR0_ONLY_NEEDS_4SEG) {
        verdictName = "4-seg";
    } else {
        verdictName = "reject";
    }

    GuardLog("phx: uma verdict=%s wc=%u fail=0x%X",
             verdictName, Scratch->Verdict.WriteCombineVerified, Scratch->Verdict.FailureMask);
    GuardLog("phx: uma vis=0x%llX top_res=0x%llX",
             State->UmaCpuVisibleBytes, State->UmaTopReserved);

    if (State->UmaVerdict == BC250_PHX_UMA_VERDICT_REJECT_ALIAS_MISMATCH) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    return STATUS_SUCCESS;
}

BOOLEAN PhoenixKmdIsTargetProfile(_In_ const BC250_DEVICE *Device)
{
    ULONG expectedSubsys;

    if (Device == NULL || Device->Profile == NULL) {
        return FALSE;
    }
    expectedSubsys = (((ULONG)NAGI_PHX_PCI_SUBSYS_DEVICE) << 16) | (ULONG)NAGI_PHX_PCI_SUBSYS_VENDOR;
    return (Device->Profile->PciVendor == NAGI_PHX_PCI_VENDOR_AMD &&
            Device->Profile->PciDevice == NAGI_PHX_PCI_DEVICE_PHOENIX &&
            Device->Profile->Subsystem == expectedSubsys &&
            Device->Profile->Revision == NAGI_PHX_PCI_REVISION_LEGION)
               ? TRUE
               : FALSE;
}

BOOLEAN PhoenixKmdIsActive(_In_ const BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *state;

    if (Device == NULL || Device->PhoenixKmd == NULL) {
        return FALSE;
    }
    state = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    return (PhoenixGetPhase(state) == PHOENIX_PHASE_STARTED) ? TRUE : FALSE;
}

NTSTATUS PhoenixKmdCaptureInventory(_Inout_ BC250_DEVICE *Device,
                                    _In_ const BC250_IP_TABLE *Table,
                                    ULONG MiB)
{
    PHOENIX_KMD_STATE *state;
    BOOLEAN vcnFound;
    ULONG vcnVer;
    ULONG vcnHarv;
    unsigned i;

    if (Device == NULL || Table == NULL || MiB == 0u) {
        return STATUS_INVALID_PARAMETER;
    }

    if (Device->PhoenixKmd != NULL) {
        PhoenixKmdRemove(Device);
    }

    state = (PHOENIX_KMD_STATE *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(*state),
        PHOENIX_KMD_TAG);
    if (state == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    state->Device = Device;
    KeInitializeSpinLock(&state->BoLock);
    KeInitializeSpinLock(&state->PcieIndirectLock);
    KeInitializeSpinLock(&state->IhDrainLock);
    KeInitializeSpinLock(&state->WorkLock);
    KeInitializeEvent(&state->WorkDrainedEvent, NotificationEvent, TRUE);
    KeInitializeEvent(&state->SdmaTrapEvent, NotificationEvent, FALSE);
    state->HwProgrammed = FALSE;
    state->LastSdmaTrapGen = 0LL;
    state->LastIvTimestamp = 0LL;
    Bc250PhxHostBoLedgerInit(&state->BoLedger);

    RtlCopyMemory(&state->CapturedTable, Table, sizeof(state->CapturedTable));
    state->VramMib = MiB;

    vcnFound = FALSE;
    vcnVer = 0u;
    vcnHarv = 0u;
    for (i = 0u; i < state->CapturedTable.Count && i < BC250_IP_BLOCKS; i++) {
        const BC250_IP_BLOCK *blk;

        blk = &state->CapturedTable.Blocks[i];
        if (blk->Die == 0u && blk->HwId == NAGI_PHX_HWID_VCN && blk->Instance == 0u) {
            vcnVer = blk->Version;
            vcnHarv = blk->Harvest;
            if (blk->Harvest == BC250_IP_PRESENT &&
                (blk->Version & 0xFFFFFF00u) == BC250_IP_VERSION(4, 0, 2))
            {
                vcnFound = TRUE;
            }
            break;
        }
    }
    state->VcnPresent = vcnFound;

    PhoenixSetPhase(state, PHOENIX_PHASE_CAPTURED);
    Device->PhoenixKmd = state;

    GuardLog("phx: captured blocks=%u vram=%u MiB vcn402=%u ver=0x%08X harv=%u",
             state->CapturedTable.Count, state->VramMib,
             (ULONG)(state->VcnPresent ? 1u : 0u), vcnVer, vcnHarv);
    return STATUS_SUCCESS;
}

NTSTATUS PhoenixKmdStart(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *state;
    PHOENIX_START_SCRATCH *scratch;
    PHOENIX_KMD_PHASE phase;
    int rc;
    NTSTATUS status;

    if (Device == NULL || Device->PhoenixKmd == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    state = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    phase = PhoenixGetPhase(state);
    switch (phase) {
    case PHOENIX_PHASE_CAPTURED:
        break;
    case PHOENIX_PHASE_IDLE:
    case PHOENIX_PHASE_STARTED:
    case PHOENIX_PHASE_STOPPED:
    case PHOENIX_PHASE_FAILED:
    default:
        GuardLog("phx: start refused in phase=%d", (int)phase);
        return STATUS_INVALID_DEVICE_STATE;
    }

    scratch = (PHOENIX_START_SCRATCH *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(*scratch),
        PHOENIX_KMD_TAG);
    if (scratch == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    state->HwProgrammed = FALSE;
    (void)InterlockedExchange(&state->IrqSeenCount, 0);
    (void)InterlockedExchange(&state->DpcDrainedCount, 0);
    (void)InterlockedExchange(&state->SdmaTrapCount, 0);
    (void)InterlockedExchange64(&state->LastSdmaTrapGen, 0LL);
    (void)InterlockedExchange64(&state->LastIvTimestamp, 0LL);

    GuardLog("phx: M4 start begin (pre-bind ACPI thermal < 85 C enforced by bind script)");

    /* Step A: PCI BAR0/BAR2/BAR5 + translated resources + 3-point single-MSI + DeviceDirql. */
    status = PhoenixDiscoverResources(Device, state);
    if (!NT_SUCCESS(status)) {
        goto fail;
    }

    /* Step B: Map BAR5 & BAR2. */
    status = PhoenixMapBars(Device, state);
    if (!NT_SUCCESS(status)) {
        goto fail;
    }

    /* Step C: Extract validated IP discovery bases (DMU 3.1.4, MMHUB 3.0.1, NBIF seg0/1/2). */
    status = PhoenixExtractIpBases(state);
    if (!NT_SUCCESS(status)) {
        goto fail;
    }

    /* Step D: Read MMHUB 3.0.1 FB regs + NBIF seg2 MEMSIZE & validate Stage 1 UMA geometry. */
    status = PhoenixValidateUmaGeometry(state, scratch);
    if (!NT_SUCCESS(status)) {
        goto fail;
    }

    /* Step E: DCN 3.1.4 HUBP0..3 active scanout discovery & low-VRAM GOP floor protection. */
    status = PhoenixScanDcnPlanes(state, scratch);
    if (!NT_SUCCESS(status)) {
        goto fail;
    }

    /* Step F: Pre-start Step 2 BAR0 vs FB_OFFSET<<24 alias safe save/restore check. */
    status = PhoenixRunUmaAliasCheck(state, scratch);
    if (!NT_SUCCESS(status)) {
        goto fail;
    }

    /* Step G: Host ops, 3 M4 owned backings, and validated full-runtime NagiPhxInventory. */
    status = PhoenixBuildInventoryAndBackings(Device, state, scratch);
    if (!NT_SUCCESS(status)) {
        goto fail;
    }

    /* Step H: Adapter create, PCI Bus Master verify, and real 10-step HW bring-up. */
    rc = nagi_phx_adapter_create(&state->Inventory, &state->Ops, &state->Adapter);
    if (rc != NAGI_PHX_OK || state->Adapter == NULL) {
        GuardLog("phx: adapter_create failed rc=%d", rc);
        status = (rc != NAGI_PHX_OK) ? (NTSTATUS)Bc250PhxErrorToNtStatus(rc) : STATUS_INSUFFICIENT_RESOURCES;
        goto fail;
    }

    rc = nagi_phx_check_pci_master(state->Adapter);
    if (rc != NAGI_PHX_OK) {
        GuardLog("phx: check_pci_master failed rc=%d", rc);
        status = (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
        goto fail;
    }

    /* Mark hardware programming begun and enable ISR/DPC dispatch BEFORE order_start. */
    state->HwProgrammed = TRUE;
    PhoenixSetPhase(state, PHOENIX_PHASE_STARTED);

    rc = nagi_phx_order_start(state->Adapter);
    if (rc != NAGI_PHX_OK) {
        uint32_t pspCnt = 0u;
        bool pspAuto = false;
        RtlZeroMemory(&scratch->Status, sizeof(scratch->Status));
        RtlZeroMemory(&scratch->Journal, sizeof(scratch->Journal));
        (void)nagi_phx_get_status(state->Adapter, &scratch->Status);
        (void)nagi_phx_get_journal(state->Adapter, &scratch->Journal);
        (void)nagi_phx_psp_get_load_trace(state->Adapter, NULL, 0u, &pspCnt, &pspAuto);
        GuardLog("phx: order_start failed rc=%d step=%d acq=0x%X trap=%u psp=%u/%u",
                 rc, scratch->Journal.failed_step, scratch->Journal.acquired_mask,
                 (ULONG)(scratch->Status.trapped ? 1u : 0u), pspCnt, (ULONG)(pspAuto ? 1u : 0u));
        status = (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
        goto fail;
    }

    /* Step I: Real single-job SDMA 6.0.1 4 KiB GTT->GTT copy + WB fence + MSI SDMA_TRAP proof. */
    status = PhoenixRunSdma4kProof(state);
    if (!NT_SUCCESS(status)) {
        goto fail;
    }

    /* Step J: Real SDMA Steps 3-4 above-BAR0 UMA carve-out proof & genuine 3-seg/4-seg verdict. */
    status = PhoenixRunUmaAboveBar0AndVerdict(state, scratch);
    if (!NT_SUCCESS(status)) {
        goto fail;
    }

    RtlZeroMemory(&scratch->Status, sizeof(scratch->Status));
    RtlZeroMemory(&scratch->Journal, sizeof(scratch->Journal));
    (void)nagi_phx_get_status(state->Adapter, &scratch->Status);
    (void)nagi_phx_get_journal(state->Adapter, &scratch->Journal);

    GuardLog("phx: status start=%u trap=%u halt=%u live=%u quar=%u",
             (ULONG)(scratch->Status.started ? 1u : 0u),
             (ULONG)(scratch->Status.trapped ? 1u : 0u),
             (ULONG)(scratch->Status.gpu_halt_confirmed ? 1u : 0u),
             scratch->Status.live_resources,
             scratch->Status.quarantined_resources);
    GuardLog("phx: journal acq=0x%X unw=0x%X fail=0x%X err=%d",
             scratch->Journal.acquired_mask,
             scratch->Journal.unwound_mask,
             scratch->Journal.unwind_failed_mask,
             scratch->Journal.last_error);
    GuardLog("phx: M4 proof PASS, planned stop");

    ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
    (void)PhoenixKmdStop(Device);
    return STATUS_REQUEST_ABORTED;

fail:
    ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
    if (state->Adapter != NULL) {
        (void)PhoenixKmdStop(Device);
    } else {
        PhoenixSetPhase(state, PHOENIX_PHASE_FAILED);
        PhoenixHostDrainWork(state);
        PhoenixHostReleaseTrackedBos(state, TRUE);
        PhoenixUnmapBars(Device, state);
    }
    return status;
}

NTSTATUS PhoenixKmdStop(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *state;
    PHOENIX_STOP_SCRATCH *scratch;
    PHOENIX_KMD_PHASE phase;
    int stopRc;
    int statusRc;
    int journalRc;
    int confirmRc;
    BOOLEAN gpuHaltOk;

    if (Device == NULL || Device->PhoenixKmd == NULL) {
        return STATUS_SUCCESS;
    }
    state = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    phase = PhoenixGetPhase(state);
    switch (phase) {
    case PHOENIX_PHASE_STOPPED:
        return STATUS_SUCCESS;
    case PHOENIX_PHASE_IDLE:
    case PHOENIX_PHASE_CAPTURED:
    case PHOENIX_PHASE_STARTED:
    case PHOENIX_PHASE_FAILED:
    default:
        break;
    }

    gpuHaltOk = TRUE;

    if (state->Adapter != NULL && state->HwProgrammed) {
        scratch = (PHOENIX_STOP_SCRATCH *)ExAllocatePool2(
            POOL_FLAG_NON_PAGED,
            sizeof(*scratch),
            PHOENIX_KMD_TAG);

        stopRc = nagi_phx_order_stop(state->Adapter);
        gpuHaltOk = FALSE;

        if (scratch != NULL) {
            statusRc = nagi_phx_get_status(state->Adapter, &scratch->Status);
            journalRc = nagi_phx_get_journal(state->Adapter, &scratch->Journal);
            if (statusRc != NAGI_PHX_OK || journalRc != NAGI_PHX_OK) {
                GuardLog("phx: stop status/journal read failed (%d/%d), stop unconfirmed",
                         statusRc, journalRc);
            } else {
                (void)Bc250PhxEvalAdapterHealth(&scratch->Status, &scratch->Journal, &scratch->Health);
                if (stopRc == NAGI_PHX_OK &&
                    scratch->Journal.unwind_failed_mask == 0u &&
                    !scratch->Status.same_boot_rebind_forbidden &&
                    !scratch->Status.trapped)
                {
                    confirmRc = nagi_phx_confirm_gpu_halt(state->Adapter);
                    if (confirmRc == NAGI_PHX_OK) {
                        gpuHaltOk = TRUE;
                        GuardLog("phx: stop clean halt confirmed acq=0x%X unw=0x%X",
                                 scratch->Journal.acquired_mask,
                                 scratch->Journal.unwound_mask);
                    } else {
                        GuardLog("phx: confirm_gpu_halt failed rc=%d, stop unconfirmed",
                                 confirmRc);
                    }
                } else {
                    GuardLog("phx: stop unconfirmed rc=%d unwf=0x%X rebind=%u trap=%u fl=0x%X",
                             stopRc,
                             scratch->Journal.unwind_failed_mask,
                             (ULONG)(scratch->Status.same_boot_rebind_forbidden ? 1u : 0u),
                             (ULONG)(scratch->Status.trapped ? 1u : 0u),
                             scratch->Health.Flags);
                }
            }
            ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
            scratch = NULL;
        } else {
            GuardLog("phx: stop scratch alloc failed (rc=%d), stop unconfirmed", stopRc);
        }

        if (!gpuHaltOk) {
            Device->GpuStopUnconfirmed = TRUE;
        }
    }

    /* Disable ISR/DPC dispatch before draining work and tearing down adapter/mappings. */
    PhoenixSetPhase(state, PHOENIX_PHASE_STOPPED);
    PhoenixHostDrainWork(state);

    if (state->Adapter != NULL) {
        nagi_phx_adapter_destroy(state->Adapter);
        state->Adapter = NULL;
    }

    if (Device->GpuStopUnconfirmed) {
        gpuHaltOk = FALSE;
    }
    PhoenixHostReleaseTrackedBos(state, gpuHaltOk);
    PhoenixUnmapBars(Device, state);
    state->HwProgrammed = FALSE;
    return STATUS_SUCCESS;
}

void PhoenixKmdRemove(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *state;

    if (Device == NULL || Device->PhoenixKmd == NULL) {
        return;
    }
    state = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    if (PhoenixGetPhase(state) != PHOENIX_PHASE_STOPPED) {
        (void)PhoenixKmdStop(Device);
    }
    Device->PhoenixKmd = NULL;
    ExFreePoolWithTag(state, PHOENIX_KMD_TAG);
}

BOOLEAN PhoenixKmdInterrupt(_Inout_ BC250_DEVICE *Device, ULONG MessageNumber)
{
    PHOENIX_KMD_STATE *state;

    UNREFERENCED_PARAMETER(MessageNumber);
    if (Device == NULL || Device->PhoenixKmd == NULL) {
        return FALSE;
    }
    state = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    if (PhoenixGetPhase(state) != PHOENIX_PHASE_STARTED || state->Adapter == NULL) {
        return FALSE;
    }
    (void)InterlockedIncrement(&state->IrqSeenCount);
    (void)Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
    return TRUE;
}

void PhoenixKmdDpc(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *state;
    NagiPhxIrqDrainStats stats;
    KIRQL oldIrql;
    BOOLEAN signalEvent;
    int rc;

    if (Device == NULL || Device->PhoenixKmd == NULL) {
        return;
    }
    state = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    if (PhoenixGetPhase(state) != PHOENIX_PHASE_STARTED || state->Adapter == NULL) {
        return;
    }

    RtlZeroMemory(&stats, sizeof(stats));
    signalEvent = FALSE;

    KeAcquireSpinLock(&state->IhDrainLock, &oldIrql);
    rc = nagi_phx_irq_drain_dpc(state->Adapter, 64u, &stats);
    if (rc == NAGI_PHX_OK) {
        if (stats.drained > 0u) {
            (void)InterlockedExchangeAdd(&state->DpcDrainedCount, (LONG)stats.drained);
        }
        if (stats.last_sdma_trap_ts != 0ULL) {
            PhoenixUpdateLastIvTs(state, stats.last_sdma_trap_ts);
        }
        if (stats.sdma_trap_recorded > 0u) {
            (void)InterlockedExchange64(&state->LastSdmaTrapGen, (LONG64)stats.last_sdma_trap_gen);
            (void)InterlockedExchangeAdd(&state->SdmaTrapCount, (LONG)stats.sdma_trap_recorded);
        }
        if (stats.sdma_trap_recorded > 0u || stats.sdma_trap_rejected > 0u) {
            signalEvent = TRUE;
        }
    }
    KeReleaseSpinLock(&state->IhDrainLock, oldIrql);

    if (signalEvent) {
        (void)KeSetEvent(&state->SdmaTrapEvent, IO_NO_INCREMENT, FALSE);
    }
}

#endif /* defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD) */
