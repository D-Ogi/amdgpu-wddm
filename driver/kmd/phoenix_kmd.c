/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_kmd.c - Phoenix (GC 11.0.1 / DCN 3.1.4 / MMHUB 3.0.1 /
 * NBIO 7.7.0 / SDMA 6.0.1) bring-up and WDDM runtime orchestration (ADR 0022).
 *
 * Compiled and linked when AMDGPU_WDDM_PHOENIX_KMD is enabled (release and lab).
 */
#include "bc250kmd.h"
#include <ntstrsafe.h>
#include "phoenix_kmd.h"
#include "phoenix_paging.h"
#include "phoenix_caps_bridge.h"

#if defined(AMDGPU_WDDM_PHOENIX_KMD)

#include "phoenix_dcn314_routes.h"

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
#define PHX_VM_MAX_PFN               (1ULL << 36) /* 256 TiB (48-bit GPU VA) */
#define PHX_RMMIO_REMAP_PREF         0x3C000ULL
#define PHX_RMMIO_REMAP_FALLBACK     0x4000ULL
#define PHX_MAX_OS_MEM_RANGES        4096u
#define PHX_SDMA_PROOF_TIMEOUT_MS    1000u
#define PHX_SDMA_OP_COPY_LINEAR      0x00000001u /* SDMA_OP_COPY | SDMA_SUBOP_COPY_LINEAR */
#define PHX_SDMA_COPY_IB_DWORDS      8u /* 7-DW linear copy + 1-DW NOP pad (8-DW aligned) */
#define PHX_GFX11_PACKET3_NOP        0xFFFF1000u /* PACKET3(PACKET3_NOP, 0x3FFF) (nvd.h / gfx_v11_0.c:7075) */
#define PHX_GFX_SELFTEST_IB_DWORDS   8u
#define PHX_GFX_SELFTEST_TIMEOUT_MS  500u
#define PHX_GFX_SELFTEST_SLICE_100NS 500000ULL /* 50 ms wait slice in 100 ns units */
#define PHX_IV_TS_48BIT_MASK         0xFFFFFFFFFFFFULL
#define PHX_OS_APERTURE_OFFSET       0x10000000ULL /* 256 MiB kernel GTT / 256 MiB WDDM Segment 2 */
#define PHX_OS_APERTURE_BYTES        0x10000000ULL /* 256 MiB WDDM Segment 2 */
#define PHX_WDDM_VRAM_512M           0x20000000ULL /* Option A verified CPU+GPU coherent window */
#define PHX_WDDM_VRAM_256M           0x10000000ULL /* Option A fallback CPU-visible window */
#define PHX_WDDM_TABLES_PROBE_BELOW  0x01000000ULL /* 16 MiB below top of 512 MiB window */
#define PHX_WDDM_VRAM_TOP_RESERVED   0x00200000ULL /* 2 MiB top reservation */
#define PHX_WDDM_RES_ALIGN           0x00200000ULL /* 2 MiB low reservation alignment */
#define PHX_GPU_COUNTER_FREQ_KHZ     99810u        /* 99.81 MHz spread-spectrum Phoenix refclk */
#define PHX_GTT_HEAP_BYTES           (8ULL * 1024ULL * 1024ULL * 1024ULL)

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
    NagiPhxGfxConfig            GfxCfg;
    NagiPhxSmuClocks            SmuClocks;
    NagiPhxSmuDpmClocks         SmuDpmClocks;
    NagiPhxSmuMetrics           SmuMetrics;
    BC250_PHX_CAPS_HOST_INFO    CapsHost;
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
    case PHOENIX_PHASE_STOPPING:
        return PHOENIX_PHASE_STOPPING;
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

static void PhoenixUnmapBars(_Inout_ BC250_DEVICE *Device,
                             _Inout_ PHOENIX_KMD_STATE *State)
{
    NTSTATUS status;

    if (State->Bar5Regs != NULL) {
        PhoenixDcn314MarkAccessLost(Device);
    }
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

static NTSTATUS PhoenixReadDcnOtg0Reg(_Inout_ PHOENIX_KMD_STATE *State,
                                      uint32_t Bar5Dwords,
                                      uint32_t Reg0Offset,
                                      _Out_ uint32_t *OutVal)
{
    uint32_t dwOff;
    ULONG rawVal;
    NTSTATUS status;

    *OutVal = 0u;
    dwOff = 0u;
    rawVal = 0u;
    if (!Bc250PhxDcn314OtgRegOffset(State->DmuSeg2Dw, 0u, Reg0Offset, Bar5Dwords, &dwOff)) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    status = PhoenixHostReadMmio32(State, dwOff, &rawVal);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    *OutVal = (uint32_t)rawVal;
    return STATUS_SUCCESS;
}

/* Read the layout before the alias probe and all kernel allocations. */
static NTSTATUS PhoenixReadDcnLayout(_Inout_ PHOENIX_KMD_STATE *State,
                                      uint32_t Bar5Dwords,
                                      _Inout_ BC250_PHX_DCN314_PIPE_REGS *Regs)
{
    NTSTATUS status;
    uint32_t firstHi = 0u;

    /* Check for a change in the high address or VMID across the low read. */
    if (!Bc250PhxDcn314PipeQuiet(Regs->DchubpCntl)) {
        status = PhoenixReadDcnPipeReg(State, Bar5Dwords, Regs->PipeIndex,
                                       BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI, &firstHi);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }
    status = PhoenixReadDcnPipeReg(State, Bar5Dwords, Regs->PipeIndex,
                                   BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE, &Regs->EarliestInuseLo);
    if (NT_SUCCESS(status)) {
        status = PhoenixReadDcnPipeReg(State, Bar5Dwords, Regs->PipeIndex,
                                       BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI, &Regs->EarliestInuseHi);
    }
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (Bc250PhxDcn314PipeQuiet(Regs->DchubpCntl)) {
        return STATUS_SUCCESS;
    }
    if (Regs->EarliestInuseHi != firstHi) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    status = PhoenixReadDcnPipeReg(State, Bar5Dwords, Regs->PipeIndex,
                                   BC250_PHX_DCN314_HUBP0_DCSURF_TILING_CONFIG, &Regs->TilingConfig);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = PhoenixReadDcnPipeReg(State, Bar5Dwords, Regs->PipeIndex,
                                   BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_START, &Regs->ViewportStart);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    return PhoenixReadDcnPipeReg(State, Bar5Dwords, Regs->PipeIndex,
                                 BC250_PHX_DCN314_HUBPREQ0_VMID_SETTINGS_0, &Regs->VmidSettings0);
}

static NTSTATUS PhoenixScanDcnPlanes(_Inout_ PHOENIX_KMD_STATE *State,
                                     _Inout_ PHOENIX_START_SCRATCH *Scratch)
{
    uint32_t bar5Dwords;
    uint32_t pipe;
    ULONG activeCount;
    NagiPhxRange initial[2] = {0};
    NTSTATUS status;

    bar5Dwords = (uint32_t)(State->Bar5Len / 4ULL);
    activeCount = 0u;
    RtlZeroMemory(State->InitialScanout, sizeof(State->InitialScanout));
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
            status = PhoenixReadDcnLayout(State, bar5Dwords, &Scratch->PipeRegs);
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
                GuardLog("phx: dcn pipe=%u unknown/flip-pending scanout, refused (primary VMID %u)",
                         pipe, Scratch->PipeRegs.VmidSettings0 & BC250_PHX_DCN314_VMID_SETTINGS_0_VMID_MASK);
                return STATUS_DEVICE_DATA_ERROR;
            }

            {
                uint64_t priReserveBytes = Scratch->Plane.SurfaceBytes;
                uint64_t inuseReserveBytes = Scratch->Plane.SurfaceBytes;

                /* C1 pre-reservation: if pipe 0 is scanning a scaled/cropped viewport
                 * (e.g. Stock AMD hot-swap 1200x1920 -> 1600x2560), also read OTG0
                 * active geometry and reserve the full native 32-bpp 64-px-aligned
                 * span BEFORE PhoenixHostAllocDmaBo allocates kernel VRAM BOs. */
                if (pipe == 0u && Scratch->Plane.Vmid == 0u && Scratch->Plane.BytesPerPixel == 4u) {
                    BC250_PHX_DCN314_OTG_REGS otgRegs;
                    BC250_PHX_DCN314_OTG_TIMING otgTiming;
                    uint64_t nativeSpanBytes = 0ULL;
                    NTSTATUS otgSt;

                    RtlZeroMemory(&otgRegs, sizeof(otgRegs));
                    RtlZeroMemory(&otgTiming, sizeof(otgTiming));
                    otgSt = PhoenixReadDcnOtg0Reg(State, bar5Dwords, BC250_PHX_DCN314_OTG0_H_TOTAL, &otgRegs.HTotal);
                    if (NT_SUCCESS(otgSt)) {
                        otgSt = PhoenixReadDcnOtg0Reg(State, bar5Dwords, BC250_PHX_DCN314_OTG0_H_BLANK_START_END, &otgRegs.HBlankStartEnd);
                    }
                    if (NT_SUCCESS(otgSt)) {
                        otgSt = PhoenixReadDcnOtg0Reg(State, bar5Dwords, BC250_PHX_DCN314_OTG0_H_SYNC_A, &otgRegs.HSyncA);
                    }
                    if (NT_SUCCESS(otgSt)) {
                        otgSt = PhoenixReadDcnOtg0Reg(State, bar5Dwords, BC250_PHX_DCN314_OTG0_H_SYNC_A_CNTL, &otgRegs.HSyncACntl);
                    }
                    if (NT_SUCCESS(otgSt)) {
                        otgSt = PhoenixReadDcnOtg0Reg(State, bar5Dwords, BC250_PHX_DCN314_OTG0_V_TOTAL, &otgRegs.VTotal);
                    }
                    if (NT_SUCCESS(otgSt)) {
                        otgSt = PhoenixReadDcnOtg0Reg(State, bar5Dwords, BC250_PHX_DCN314_OTG0_V_BLANK_START_END, &otgRegs.VBlankStartEnd);
                    }
                    if (NT_SUCCESS(otgSt)) {
                        otgSt = PhoenixReadDcnOtg0Reg(State, bar5Dwords, BC250_PHX_DCN314_OTG0_V_SYNC_A, &otgRegs.VSyncA);
                    }
                    if (NT_SUCCESS(otgSt)) {
                        otgSt = PhoenixReadDcnOtg0Reg(State, bar5Dwords, BC250_PHX_DCN314_OTG0_V_SYNC_A_CNTL, &otgRegs.VSyncACntl);
                    }
                    if (NT_SUCCESS(otgSt)) {
                        otgSt = PhoenixReadDcnOtg0Reg(State, bar5Dwords, BC250_PHX_DCN314_OTG0_CONTROL, &otgRegs.OtgControl);
                    }
                    if (NT_SUCCESS(otgSt) &&
                        Bc250PhxDcn314DecodeOtgTiming(&otgRegs, &otgTiming) &&
                        Bc250PhxDcn314CalcNativeSpanBytes(&otgTiming, &nativeSpanBytes) &&
                        nativeSpanBytes > Scratch->Plane.SurfaceBytes &&
                        Scratch->Geo.VramLength > PHX_WDDM_VRAM_TOP_RESERVED)
                    {
                        uint64_t usableEnd = Scratch->Geo.VramMcBase +
                                             (Scratch->Geo.VramLength - PHX_WDDM_VRAM_TOP_RESERVED);
                        if (Scratch->Plane.PrimaryAddr >= Scratch->Geo.VramMcBase &&
                            Scratch->Plane.PrimaryAddr < usableEnd &&
                            nativeSpanBytes <= (usableEnd - Scratch->Plane.PrimaryAddr))
                        {
                            priReserveBytes = nativeSpanBytes;
                        }
                        if (Scratch->Plane.EarliestInuseAddr >= Scratch->Geo.VramMcBase &&
                            Scratch->Plane.EarliestInuseAddr < usableEnd &&
                            nativeSpanBytes <= (usableEnd - Scratch->Plane.EarliestInuseAddr))
                        {
                            inuseReserveBytes = nativeSpanBytes;
                        }
                        if (priReserveBytes > Scratch->Plane.SurfaceBytes ||
                            inuseReserveBytes > Scratch->Plane.SurfaceBytes)
                        {
                            GuardLog("phx: dcn pipe=0 scaled %ux%u -> pre-reserved native otg0 %ux%u pri=0x%llX inuse=0x%llX",
                                     Scratch->Plane.Width, Scratch->Plane.Height,
                                     otgTiming.HActive, otgTiming.VActive,
                                     priReserveBytes, inuseReserveBytes);
                        }
                    }
                }

                status = PhoenixAppendReservedPair(Scratch,
                                                   Scratch->Plane.PrimaryAddr,
                                                   priReserveBytes,
                                                   TRUE);
                if (!NT_SUCCESS(status)) {
                    return status;
                }

                if (pipe == 0u && !Scratch->Plane.DccEnabled) {
                    initial[0].start = Scratch->Plane.PrimaryAddr;
                    initial[0].size = priReserveBytes;
                    if (Scratch->Plane.EarliestInuseAddr != 0ULL &&
                        Scratch->Plane.EarliestInuseAddr != Scratch->Plane.PrimaryAddr) {
                        initial[1].start = Scratch->Plane.EarliestInuseAddr;
                        initial[1].size = inuseReserveBytes;
                    }
                }

                if (Scratch->Plane.EarliestInuseAddr != 0ULL &&
                    Scratch->Plane.EarliestInuseAddr != Scratch->Plane.PrimaryAddr)
                {
                    status = PhoenixAppendReservedPair(Scratch,
                                                       Scratch->Plane.EarliestInuseAddr,
                                                       inuseReserveBytes,
                                                       TRUE);
                    if (!NT_SUCCESS(status)) {
                        return status;
                    }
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
            initial[0].start = Scratch->Geo.VramMcBase;
            initial[0].size = gopFloorBytes;
            GuardLog("phx: dcn blanked, reserved low-vram gop floor=0x%llX", gopFloorBytes);
        }
    }

    State->InitialScanout[0] = initial[0];
    State->InitialScanout[1] = initial[1];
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
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    Scratch->HostInput.EnableVcn =
        (State->VcnPresent && GuardLabPhoenixVcn() == 1u) ? 1u : 0u;
#else
    Scratch->HostInput.EnableVcn = 0u;
#endif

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

    /* Pre-initialize the WDDM Segment 2 OS aperture slice [256 MiB .. 512 MiB) to DummyBo
     * once before order_start so unmapped OS aperture pages point safely to DummyBo while
     * PhxOpRecoverGart stays strictly capped to [0 .. 256 MiB). */
    if (State->OsApertureGartOffset != 0ULL && State->OsApertureBytes != 0ULL) {
        NTSTATUS initApSt = PhoenixHostMapOsAperture(State,
                                                     0u,
                                                     (SIZE_T)(State->OsApertureBytes >> 12),
                                                     NULL,
                                                     0u,
                                                     TRUE);
        if (!NT_SUCCESS(initApSt)) {
            GuardLog("phx: os aperture dummy init failed (0x%08X)", initApSt);
            return initApSt;
        }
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

        /* Hot-swap stale top-64-MiB PSP TMR recovery: if OffsetMid passed cleanly and
         * OffsetHi hit the fenced PSP TMR signature (c2g=0, g2c=0, CPU rb=0xFFFFFFFFFFFFFFFF)
         * on >= 1 GiB UMA, retry strictly below a 128 MiB top reservation so VidMm never
         * touches Stock AMD's stale PSP TMR while preserving full ~2.4+ GiB 3-seg VRAM. */
        if (Bc250PhxUmaMatchesStaleTmrSignature(&Scratch->Geo, &Scratch->Plan, &Scratch->Results)) {
            BC250_PHX_UMA_PROBE_PLAN retryPlan;
            int retryPlanRc;

            RtlZeroMemory(&retryPlan, sizeof(retryPlan));
            retryPlanRc = Bc250PhxUmaPlanStaleTmrRetry(&Scratch->Geo,
                                                       Scratch->ProbeReserved,
                                                       Scratch->ProbeReservedCount,
                                                       &retryPlan);
            if (retryPlanRc == BC250_PHX_UMA_OK &&
                retryPlan.RequiresAboveBar0Probe != 0u &&
                retryPlan.OffsetLo == Scratch->Plan.OffsetLo)
            {
                BC250_PHX_UMA_PROBE_RESULTS retryRes = Scratch->Results;

                if (retryPlan.OffsetMid != Scratch->Plan.OffsetMid) {
                    PhoenixProbeCarveoutPageSdma(
                        State,
                        Scratch->Geo.VramPhysical + retryPlan.OffsetMid,
                        Scratch->Geo.VramMcBase + retryPlan.OffsetMid,
                        retryPlan.CanaryCpuToGpu,
                        retryPlan.CanaryGpuToCpu,
                        &retryRes.MidUcMapOk,
                        &retryRes.MidWcMapOk,
                        &retryRes.MidCpuToGpuOk,
                        &retryRes.MidCpuToGpuReadback,
                        &retryRes.MidGpuToCpuOk,
                        &retryRes.MidGpuToCpuReadback);
                }

                PhoenixProbeCarveoutPageSdma(
                    State,
                    Scratch->Geo.VramPhysical + retryPlan.OffsetHi,
                    Scratch->Geo.VramMcBase + retryPlan.OffsetHi,
                    retryPlan.CanaryCpuToGpu,
                    retryPlan.CanaryGpuToCpu,
                    &retryRes.HiUcMapOk,
                    &retryRes.HiWcMapOk,
                    &retryRes.HiCpuToGpuOk,
                    &retryRes.HiCpuToGpuReadback,
                    &retryRes.HiGpuToCpuOk,
                    &retryRes.HiGpuToCpuReadback);

                GuardLog("phx: uma stale-tmr retry off=0x%llX top_res=0x%llX uc=%u wc=%u c2g=%u g2c=%u",
                         retryPlan.OffsetHi,
                         retryPlan.RecommendedVramTopReserved,
                         retryRes.HiUcMapOk, retryRes.HiWcMapOk,
                         retryRes.HiCpuToGpuOk, retryRes.HiGpuToCpuOk);

                if (retryRes.MidUcMapOk == 1u &&
                    retryRes.MidCpuToGpuOk == 1u &&
                    retryRes.MidGpuToCpuOk == 1u &&
                    retryRes.HiUcMapOk == 1u &&
                    retryRes.HiWcMapOk == 1u &&
                    retryRes.HiCpuToGpuOk == 1u &&
                    retryRes.HiGpuToCpuOk == 1u)
                {
                    Scratch->Plan = retryPlan;
                    Scratch->Results = retryRes;
                } else {
                    GuardLog("phx: uma stale-tmr retry FAIL rb c2g=0x%llX g2c=0x%llX",
                             retryRes.HiCpuToGpuReadback,
                             retryRes.HiGpuToCpuReadback);
                }
            } else {
                GuardLog("phx: uma stale-tmr retry plan refused rc=%d", retryPlanRc);
            }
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

static NTSTATUS PhoenixRunGfxComputeSelfTest(_Inout_ PHOENIX_KMD_STATE *State)
{
    static const uint32_t kQueues[2] = { NAGI_PHX_QUEUE_GFX, NAGI_PHX_QUEUE_COMPUTE };
    uint32_t *ib;
    uint32_t i;
    uint32_t qi;
    NagiPhxIbDesc ibDesc;
    uint32_t gfxComp = 0u;
    uint32_t gfxFence = 0u;
    uint32_t compComp = 0u;
    uint32_t compFence = 0u;
    int rc;

    if (State == NULL || State->Adapter == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    if (State->GfxTestIbBo.handle == NULL) {
        rc = PhoenixHostAllocDmaBo(State,
                                   PAGE_SIZE,
                                   PAGE_SIZE,
                                   BC250_PHX_DMA_DOMAIN_GTT,
                                   &State->GfxTestIbBo);
        if (rc != NAGI_PHX_OK || State->GfxTestIbBo.cpu_va == NULL) {
            GuardLog("phx: gfx+compute self-test bo alloc failed rc=%d", rc);
            return (rc != NAGI_PHX_OK)
                       ? (NTSTATUS)Bc250PhxErrorToNtStatus(rc)
                       : STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    rc = PhoenixHostFlushGartTlb(State);
    if (rc != NAGI_PHX_OK) {
        GuardLog("phx: gfx+compute self-test gart tlb flush failed rc=%d", rc);
        return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
    }

    ib = (uint32_t *)State->GfxTestIbBo.cpu_va;
    for (i = 0u; i < PHX_GFX_SELFTEST_IB_DWORDS; i++) {
        ib[i] = PHX_GFX11_PACKET3_NOP;
    }
    KeMemoryBarrier();

    RtlZeroMemory(&ibDesc, sizeof(ibDesc));
    ibDesc.gpu_mc_addr = State->GfxTestIbBo.gpu_mc_addr;
    ibDesc.length_dw = PHX_GFX_SELFTEST_IB_DWORDS;
    ibDesc.flags = 0u;

    for (qi = 0u; qi < RTL_NUMBER_OF(kQueues); qi++) {
        uint32_t q = kQueues[qi];
        LONG beforeEop;
        LONG afterEop;
        uint32_t fenceSeq = 0u;
        uint32_t compSeq = 0u;
        uint32_t subSeq = 0u;
        ULONGLONG startTicks;
        ULONGLONG budgetTicks = (ULONGLONG)PHX_GFX_SELFTEST_TIMEOUT_MS * 10000ULL;
        BOOLEAN passed = FALSE;

        beforeEop = InterlockedCompareExchange(&State->CpEopCount, 0, 0);
        afterEop = beforeEop;
        KeClearEvent(&State->CpEopEvent);

        rc = nagi_phx_queue_submit_ibs(State->Adapter,
                                       q,
                                       0u,
                                       0ULL,
                                       &ibDesc,
                                       1u,
                                       &fenceSeq);
        if (rc == NAGI_PHX_OK) {
            startTicks = KeQueryInterruptTime();
            for (;;) {
                ULONGLONG elapsed;
                ULONGLONG rem;
                LARGE_INTEGER slice;

                KeClearEvent(&State->CpEopEvent);
                (void)nagi_phx_queue_read_fence(State->Adapter, q, &compSeq, &subSeq);
                afterEop = InterlockedCompareExchange(&State->CpEopCount, 0, 0);
                if (compSeq == fenceSeq && afterEop > beforeEop) {
                    passed = TRUE;
                    break;
                }
                elapsed = KeQueryInterruptTime() - startTicks;
                if (elapsed >= budgetTicks) {
                    break;
                }
                rem = budgetTicks - elapsed;
                slice.QuadPart = -((LONGLONG)((rem < PHX_GFX_SELFTEST_SLICE_100NS)
                                                  ? rem
                                                  : PHX_GFX_SELFTEST_SLICE_100NS));
                (void)KeWaitForSingleObject(&State->CpEopEvent,
                                            Executive,
                                            KernelMode,
                                            FALSE,
                                            &slice);
            }
        }

        if (!passed) {
            NagiPhxQueueDiag diag;

            RtlZeroMemory(&diag, sizeof(diag));
            (void)nagi_phx_queue_read_diag(State->Adapter, q, &diag);
            GuardLog("phx: gfx+compute self-test FAIL q=%u rc=%d wb=%u/%u eop=%ld->%ld r=%llu w=%llu ih=%u/%u vmf=%u cpf=%u",
                     q, rc, compSeq, fenceSeq, beforeEop, afterEop,
                     (ULONGLONG)diag.rptr, (ULONGLONG)diag.wptr,
                     diag.ih_rptr, diag.ih_wptr,
                     diag.vm_fault_count, diag.cp_fault_count);
            return STATUS_IO_TIMEOUT;
        }

        if (q == NAGI_PHX_QUEUE_GFX) {
            gfxComp = compSeq;
            gfxFence = fenceSeq;
        } else {
            compComp = compSeq;
            compFence = fenceSeq;
        }
    }

    PhoenixHostFreeDmaBo(State, &State->GfxTestIbBo);
    RtlZeroMemory(&State->GfxTestIbBo, sizeof(State->GfxTestIbBo));

    GuardLog("phx: gfx+compute self-test PASS (gfx wb=%u/%u comp wb=%u/%u eop=%ld)",
             gfxComp, gfxFence, compComp, compFence,
             InterlockedCompareExchange(&State->CpEopCount, 0, 0));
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

BOOLEAN PhoenixKmdIsLiveWddm(_In_ const BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *state;

    if (!PhoenixKmdIsActive(Device)) {
        return FALSE;
    }
    state = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    return state->LiveWddmActive ? TRUE : FALSE;
}

static void PhoenixQueryPciBdf(_In_ const BC250_DEVICE *Device,
                               _Out_ uint32_t *OutBus,
                               _Out_ uint32_t *OutDev,
                               _Out_ uint32_t *OutFunc)
{
    ULONG bus = 0u;
    ULONG addr = 0u;
    ULONG ret = 0u;

    *OutBus = 0u;
    *OutDev = 0u;
    *OutFunc = 0u;
    if (Device == NULL || Device->PhysicalDeviceObject == NULL) {
        return;
    }
    if (NT_SUCCESS(IoGetDeviceProperty(Device->PhysicalDeviceObject,
                                       DevicePropertyBusNumber,
                                       sizeof(bus),
                                       &bus,
                                       &ret)) &&
        ret == sizeof(bus) &&
        bus <= 0xFFu)
    {
        *OutBus = (uint32_t)bus;
    }
    ret = 0u;
    if (NT_SUCCESS(IoGetDeviceProperty(Device->PhysicalDeviceObject,
                                       DevicePropertyAddress,
                                       sizeof(addr),
                                       &addr,
                                       &ret)) &&
        ret == sizeof(addr))
    {
        ULONG dev = (addr >> 16) & 0xFFFFu;
        ULONG func = addr & 0xFFFFu;
        if (dev <= 31u && func <= 7u) {
            *OutDev = (uint32_t)dev;
            *OutFunc = (uint32_t)func;
        }
    }
}

static BOOLEAN PhoenixVerifyTablesReadback(_In_ const PHOENIX_START_SCRATCH *Scratch,
                                             ULONGLONG WindowBytes,
                                             ULONGLONG TopReserved)
{
    PHYSICAL_ADDRESS tblPa;
    PVOID tblVa;
    ULONGLONG usableEnd;
    BOOLEAN tblOk = FALSE;

    if (WindowBytes <= PHX_WDDM_VRAM_256M) {
        return TRUE;
    }
    if (TopReserved >= WindowBytes || (WindowBytes - TopReserved) < PHX_WDDM_TABLES_PROBE_BELOW) {
        return FALSE;
    }
    usableEnd = WindowBytes - TopReserved;
    tblPa.QuadPart = (LONGLONG)(Scratch->Geo.VramPhysical + (usableEnd - PHX_WDDM_TABLES_PROBE_BELOW));
    tblVa = MmMapIoSpaceEx(tblPa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (tblVa != NULL) {
        ULONGLONG sample = READ_REGISTER_ULONG64((volatile ULONG64 *)tblVa);
        if (sample != 0xFFFFFFFFFFFFFFFFULL) {
            tblOk = TRUE;
        }
        MmUnmapIoSpace(tblVa, PAGE_SIZE);
    }
    return tblOk;
}

static void PhoenixLogSmuBootClocks(_In_ const NagiPhxSmuClocks *Clocks, int Result)
{
    GuardLog("phx: smu clocks gfxclk=%u MHz fclk=%u MHz dpm=0x%llX valid=0x%X rc=%d",
             Clocks->gfxclk_mhz,
             Clocks->fclk_mhz,
             (ULONGLONG)Clocks->dpm_enabled_mask,
             Clocks->valid_mask,
             Result);
}

static void PhoenixLogSmuStop(_In_ const PHOENIX_KMD_STATE *State)
{
    GuardLog("phx: smu load telemetry samples=%lu boot=%lu/%lu last=%lu/%lu peak=%lu/%lu min=%lu/%lu MHz (gfx/fclk)",
             State->SmuSampleCount,
             State->SmuBootGfxclkMhz, State->SmuBootFclkMhz,
             State->SmuLastGfxclkMhz, State->SmuLastFclkMhz,
             State->SmuPeakGfxclkMhz, State->SmuPeakFclkMhz,
             State->SmuMinGfxclkMhz, State->SmuMinFclkMhz);
    GuardLog("phx: smu metrics n=%lu throt_or=0x%lX last=0x%lX sock_pk=%lu apu_pk=%lu mW",
             State->SmuMetricsSampleCount,
             State->SmuThrottlerOrMask,
             State->SmuLastThrottlerMask,
             State->SmuPeakSocketPowerMw,
             State->SmuPeakApuPowerMw);
    GuardLog("phx: smu metrics stapm=%lu/%lu/%lu W gfx_t_pk=%lu.%02lu C infra=%lu/%lu MHz act=%lu.%02lu%%",
             State->SmuMinStapmLimitW,
             State->SmuLastStapmLimitW,
             State->SmuStapmOpnLimitW,
             State->SmuPeakGfxTempCentiC / 100u,
             State->SmuPeakGfxTempCentiC % 100u,
             State->SmuMinInfraGfxMaxMhz,
             State->SmuLastInfraGfxMaxMhz,
             State->SmuPeakGfxActivityCenti / 100u,
             State->SmuPeakGfxActivityCenti % 100u);
    GuardLog("phx: smu clocks avg_gfx=%u/%u avg_fclk=%u/%u mem=%u/%u soc=%u/%u MHz (last/pk)",
             State->SmuClockStats.LastAvgGfxclkMhz, State->SmuClockStats.PeakAvgGfxclkMhz,
             State->SmuClockStats.LastAvgFclkMhz, State->SmuClockStats.PeakAvgFclkMhz,
             State->SmuClockStats.LastMemclkMhz, State->SmuClockStats.PeakMemclkMhz,
             State->SmuClockStats.LastSocclkMhz, State->SmuClockStats.PeakSocclkMhz);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    /* A busy WDDM summary and the trace can exceed the rolling log tail.
     * Save the summary first when file logging is active and safe. The
     * normal PnP checkpoint appends the trace and the rest of the stop. */
    if (State->SmuMetricsSampleCount != 0u && GuardKeepActive()) {
        GuardLogKeep();
    }
    Bc250PhxSmuTraceLog(&State->SmuTrace, State->SmuMetricsSampleCount, GuardLog);
#endif
}

static void PhoenixRecordSmuMetricsSample(_Inout_ PHOENIX_KMD_STATE *State,
                                          _In_ const NagiPhxSmuMetrics *M,
                                          _In_opt_ const NagiPhxSmuClocks *Clocks,
                                          char Phase)
{
    if (State == NULL || M == NULL) {
        return;
    }
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    Bc250PhxSmuTraceRecord(&State->SmuTrace, State->SmuMetricsSampleCount,
                           (uint32_t)GuardLogMilliseconds(), Phase, M, Clocks);
#else
    UNREFERENCED_PARAMETER(Clocks);
    UNREFERENCED_PARAMETER(Phase);
#endif
    State->SmuMetricsSampleCount++;
    State->SmuThrottlerOrMask |= (ULONG)M->throttler_status;
    State->SmuLastThrottlerMask = (ULONG)M->throttler_status;
    if ((ULONG)M->current_socket_power_mw > State->SmuPeakSocketPowerMw) {
        State->SmuPeakSocketPowerMw = (ULONG)M->current_socket_power_mw;
    }
    if (M->apu_power_mw > State->SmuPeakApuPowerMw) {
        State->SmuPeakApuPowerMw = M->apu_power_mw;
    }
    if (M->stapm_opn_limit_w > 0u) {
        State->SmuStapmOpnLimitW = (ULONG)M->stapm_opn_limit_w;
    }
    if (M->stapm_current_limit_w > 0u) {
        State->SmuLastStapmLimitW = (ULONG)M->stapm_current_limit_w;
        if (State->SmuMinStapmLimitW == 0u || (ULONG)M->stapm_current_limit_w < State->SmuMinStapmLimitW) {
            State->SmuMinStapmLimitW = (ULONG)M->stapm_current_limit_w;
        }
    }
    if ((ULONG)M->gfx_temp_centi_c > State->SmuPeakGfxTempCentiC) {
        State->SmuPeakGfxTempCentiC = (ULONG)M->gfx_temp_centi_c;
    }
    State->SmuLastGfxTempCentiC = (ULONG)M->gfx_temp_centi_c;
    if ((ULONG)M->gfx_activity_centi > State->SmuPeakGfxActivityCenti) {
        State->SmuPeakGfxActivityCenti = (ULONG)M->gfx_activity_centi;
    }
    if (M->infra_gfx_max_freq_mhz > 0u) {
        State->SmuLastInfraGfxMaxMhz = (ULONG)M->infra_gfx_max_freq_mhz;
        if (State->SmuMinInfraGfxMaxMhz == 0u ||
            (ULONG)M->infra_gfx_max_freq_mhz < State->SmuMinInfraGfxMaxMhz)
        {
            State->SmuMinInfraGfxMaxMhz = (ULONG)M->infra_gfx_max_freq_mhz;
        }
    }
    Bc250PhxSmuClockStatsRecord(&State->SmuClockStats, M);
}

static void PhoenixRecordSmuClockSample(_Inout_ PHOENIX_KMD_STATE *State,
                                        _In_ const NagiPhxSmuClocks *Clk,
                                        BOOLEAN IsBoot)
{
    if (State == NULL || Clk == NULL) {
        return;
    }
    if ((Clk->valid_mask & (NAGI_PHX_SMU_CLK_GFXCLK_VALID | NAGI_PHX_SMU_CLK_FCLK_VALID)) == 0u) {
        return;
    }
    State->SmuSampleCount++;
    if ((Clk->valid_mask & NAGI_PHX_SMU_CLK_GFXCLK_VALID) != 0u) {
        ULONG g = Clk->gfxclk_mhz;
        if (IsBoot && State->SmuBootGfxclkMhz == 0u) {
            State->SmuBootGfxclkMhz = g;
        }
        State->SmuLastGfxclkMhz = g;
        if (g > State->SmuPeakGfxclkMhz) {
            State->SmuPeakGfxclkMhz = g;
        }
        if (g > 0u && (State->SmuMinGfxclkMhz == 0u || g < State->SmuMinGfxclkMhz)) {
            State->SmuMinGfxclkMhz = g;
        }
    }
    if ((Clk->valid_mask & NAGI_PHX_SMU_CLK_FCLK_VALID) != 0u) {
        ULONG f = Clk->fclk_mhz;
        if (IsBoot && State->SmuBootFclkMhz == 0u) {
            State->SmuBootFclkMhz = f;
        }
        State->SmuLastFclkMhz = f;
        if (f > State->SmuPeakFclkMhz) {
            State->SmuPeakFclkMhz = f;
        }
        if (f > 0u && (State->SmuMinFclkMhz == 0u || f < State->SmuMinFclkMhz)) {
            State->SmuMinFclkMhz = f;
        }
    }
}

static uint64_t PhoenixSensorLuid(_In_ const BC250_DEVICE *Device)
{
    return ((uint64_t)(uint32_t)Device->StartInfo.AdapterLuid.HighPart << 32) |
           (uint32_t)Device->StartInfo.AdapterLuid.LowPart;
}

void PhoenixKmdSensorsStart(_Inout_ BC250_DEVICE *Device)
{
    KIRQL irql;
    if (Device->PhoenixSensors == NULL) {
        return;
    }
    KeAcquireSpinLock(&Device->SensorLock, &irql);
    if (Device->Started && PhoenixKmdIsLiveWddm(Device))
        Bc250PhxSensorsOpen(Device->PhoenixSensors, PhoenixSensorLuid(Device), KeQueryInterruptTime());
    KeReleaseSpinLock(&Device->SensorLock, irql);
}

void PhoenixKmdSensorsStop(_Inout_ BC250_DEVICE *Device)
{
    KIRQL irql;
    if (Device->PhoenixSensors == NULL) {
        return;
    }
    KeAcquireSpinLock(&Device->SensorLock, &irql);
    Bc250PhxSensorsClose(Device->PhoenixSensors);
    KeReleaseSpinLock(&Device->SensorLock, irql);
}

uint64_t PhoenixKmdSensorsPause(_Inout_ PHOENIX_KMD_STATE *State)
{
    uint64_t token;
    KIRQL irql;
    if (State->Device->PhoenixSensors == NULL) {
        return 0ULL;
    }
    KeAcquireSpinLock(&State->Device->SensorLock, &irql);
    token = Bc250PhxSensorsPause(State->Device->PhoenixSensors);
    KeReleaseSpinLock(&State->Device->SensorLock, irql);
    return token;
}

void PhoenixKmdSensorsResume(_Inout_ PHOENIX_KMD_STATE *State, uint64_t Token)
{
    KIRQL irql;
    if (State->Device->PhoenixSensors == NULL) {
        return;
    }
    KeAcquireSpinLock(&State->Device->SensorLock, &irql);
    Bc250PhxSensorsResume(State->Device->PhoenixSensors, PhoenixSensorLuid(State->Device), Token, KeQueryInterruptTime());
    KeReleaseSpinLock(&State->Device->SensorLock, irql);
}

static uint64_t PhoenixSensorBegin(_Inout_ BC250_DEVICE *Device, _Out_ uint64_t *Luid)
{
    KIRQL irql;
    uint64_t epoch;
    if (Device->PhoenixSensors == NULL) {
        *Luid = 0ULL;
        return 0ULL;
    }
    KeAcquireSpinLock(&Device->SensorLock, &irql);
    *Luid = Device->PhoenixSensors->Luid;
    epoch = Device->PhoenixSensors->Cache.Active ? Device->PhoenixSensors->Cache.Last.Epoch : 0;
    KeReleaseSpinLock(&Device->SensorLock, irql);
    return epoch;
}

/* Execute one SMU clock + metrics sample under caller-held SmuSampleRundown (or Force at stop). */
static void PhoenixKmdSampleSmuClocksRun(_Inout_ PHOENIX_KMD_STATE *State, BOOLEAN CheckInterval)
{
    NagiPhxAdapter *adapter;
    NagiPhxSmuClocks clk;
    NagiPhxSmuMetrics metrics;
    NagiPhxSmuMetricsFull fullMetrics;
    const NagiPhxSmuClocks *sampled = NULL;
    const NagiPhxSmuMetrics *table = NULL;
    const NagiPhxSmuMetricsFull *fullTable = NULL;
    uint64_t epoch = 0, luid = 0, clockTime = 0, tableTime = 0;
    KIRQL irql;
    char samplePhase;

    if (CheckInterval) {
        samplePhase = 'P';
        if (PhoenixGetPhase(State) != PHOENIX_PHASE_STARTED || !State->LiveWddmActive) {
            return;
        }
    } else {
        PHOENIX_KMD_PHASE phase = PhoenixGetPhase(State);
        samplePhase = 'S';
        if (phase != PHOENIX_PHASE_STARTED && phase != PHOENIX_PHASE_STOPPING) {
            return;
        }
    }
    adapter = State->Adapter;
    if (adapter == NULL) {
        return;
    }

    if (CheckInterval) {
        ULONGLONG nowTicks = KeQueryInterruptTime();
        LONGLONG prevTicks = InterlockedCompareExchange64(&State->SmuLastSampleTicks, 0LL, 0LL);
        if (!Bc250PhxSmuSampleDue(nowTicks, (prevTicks > 0LL) ? (ULONGLONG)prevTicks : 0ULL)) {
            return;
        }
        if (InterlockedCompareExchange(&State->SmuSamplingActive, 1L, 0L) != 0L) {
            return;
        }
        nowTicks = KeQueryInterruptTime();
        prevTicks = InterlockedCompareExchange64(&State->SmuLastSampleTicks, 0LL, 0LL);
        if (!Bc250PhxSmuSampleDue(nowTicks, (prevTicks > 0LL) ? (ULONGLONG)prevTicks : 0ULL)) {
            (void)InterlockedExchange(&State->SmuSamplingActive, 0L);
            return;
        }
        epoch = PhoenixSensorBegin(State->Device, &luid);
        if (!epoch) {
            (void)InterlockedExchange(&State->SmuSamplingActive, 0L);
            return;
        }
    }
    RtlZeroMemory(&clk, sizeof(clk));
    if (nagi_phx_smu_read_clocks_fast(adapter, &clk) == NAGI_PHX_OK) {
        clockTime = KeQueryInterruptTime();
        PhoenixRecordSmuClockSample(State, &clk, FALSE);
        sampled = &clk;
    }
    if (State->SmuTableReady) {
        RtlZeroMemory(&metrics, sizeof(metrics));
        RtlZeroMemory(&fullMetrics, sizeof(fullMetrics));
        if (nagi_phx_smu_read_metrics_full(adapter, &metrics, &fullMetrics) == NAGI_PHX_OK) {
            tableTime = KeQueryInterruptTime();
            table = &metrics;
            fullTable = &fullMetrics;
            PhoenixRecordSmuMetricsSample(State, &metrics, sampled, samplePhase);
        }
    }
    (void)InterlockedExchange64(&State->SmuLastSampleTicks, (LONGLONG)KeQueryInterruptTime());
    if (CheckInterval) {
        BC250_SENSOR_SNAPSHOT sample;
        /* Internal observations only. Do not infer sensor availability
         * from a successful table read. Keep only the update counter. */
        Bc250PhxSensorSample(&sample, luid, epoch,
                             BC250_SENSOR_CLOCK_BITS | BC250_SENSOR_BIT(MetricsCounter),
                             sampled, table);
        if (State->Device->PhoenixSensors != NULL) {
            KeAcquireSpinLock(&State->Device->SensorLock, &irql);
            (void)Bc250PhxSensorsPublish(State->Device->PhoenixSensors, &sample, fullTable, clockTime, tableTime);
            KeReleaseSpinLock(&State->Device->SensorLock, irql);
        }
        (void)InterlockedExchange(&State->SmuSamplingActive, 0L);
    }
}

static IO_WORKITEM_ROUTINE PhoenixKmdSmuSampleWorkRoutine;

static void
PhoenixKmdSmuSampleWorkRoutine(_In_ PDEVICE_OBJECT DeviceObject,
                               _In_opt_ PVOID Context)
{
    PHOENIX_KMD_STATE *state;

    UNREFERENCED_PARAMETER(DeviceObject);
    state = (PHOENIX_KMD_STATE *)Context;
    if (state == NULL) {
        return;
    }
    PhoenixKmdSampleSmuClocksRun(state, TRUE);
    (void)InterlockedExchange(&state->SmuSampleWorkQueued, 0L);
    ExReleaseRundownProtection(&state->SmuSampleRundown);
}

/* Lock-free, non-blocking SMU sample scheduler called from PhoenixWddmSubmitUmd so
 * synchronous SMU mailbox RPCs never stall the VidSch submit worker thread. */
void PhoenixKmdQueueSmuSampleAsync(_Inout_ PHOENIX_KMD_STATE *State)
{
    ULONGLONG nowTicks;
    LONGLONG prevTicks;

    if (State == NULL ||
        State->SmuSampleWorkItem == NULL ||
        !State->LiveWddmActive ||
        PhoenixGetPhase(State) != PHOENIX_PHASE_STARTED)
    {
        return;
    }
    nowTicks = KeQueryInterruptTime();
    prevTicks = InterlockedCompareExchange64(&State->SmuLastSampleTicks, 0LL, 0LL);
    if (!Bc250PhxSmuSampleDue(nowTicks, (prevTicks > 0LL) ? (ULONGLONG)prevTicks : 0ULL)) {
        return;
    }
    if (!ExAcquireRundownProtection(&State->SmuSampleRundown)) {
        return;
    }
    if (!State->LiveWddmActive ||
        PhoenixGetPhase(State) != PHOENIX_PHASE_STARTED ||
        State->Adapter == NULL)
    {
        ExReleaseRundownProtection(&State->SmuSampleRundown);
        return;
    }
    if (InterlockedCompareExchange(&State->SmuSampleWorkQueued, 1L, 0L) != 0L) {
        ExReleaseRundownProtection(&State->SmuSampleRundown);
        return;
    }
    /* Rundown ref transfers to PhoenixKmdSmuSampleWorkRoutine. */
    IoQueueWorkItem(State->SmuSampleWorkItem,
                    PhoenixKmdSmuSampleWorkRoutine,
                    DelayedWorkQueue,
                    State);
}

/* PASSIVE-level throttled SMU 13.0.4 live clock sampler (<= 1 sample per 2 seconds,
 * or forced once at stop after rundown has drained all concurrent samplers and before
 * nagi_phx_order_stop). Never runs at DISPATCH/DIRQL and never blocks concurrent callers. */
void PhoenixKmdSampleSmuClocksThrottled(_Inout_ PHOENIX_KMD_STATE *State, BOOLEAN Force)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || State == NULL) {
        return;
    }

    if (Force) {
        PhoenixKmdSampleSmuClocksRun(State, FALSE);
        return;
    }

    if (!ExAcquireRundownProtection(&State->SmuSampleRundown)) {
        return;
    }
    PhoenixKmdSampleSmuClocksRun(State, TRUE);
    ExReleaseRundownProtection(&State->SmuSampleRundown);
}

static NTSTATUS PhoenixFinishLiveWddmStart(_Inout_ BC250_DEVICE *Device,
                                           _Inout_ PHOENIX_KMD_STATE *State,
                                           _Inout_ PHOENIX_START_SCRATCH *Scratch)
{
    ULONGLONG wddmVramLen;
    ULONGLONG wddmTopRes;
    ULONGLONG max44Len;
    ULONGLONG gopEnd;
    ULONGLONG kernelEndAligned;
    struct bc250_phoenix_caps_input *capsIn;
    uint32_t se;
    uint32_t sa;
    uint32_t smuio1;
    uint32_t compSeq;
    uint32_t subSeq;
    uint32_t ri;
    uint32_t pfpFeat = 0u;
    uint32_t meFeat = 0u;
    uint32_t mecFeat = 0u;
    int rc;

    /* 1. Verify carve-out physical base stays strictly within Phoenix 44-bit DMA limit. */
    if (Scratch->Geo.VramPhysical == 0ULL || Scratch->Geo.VramPhysical >= BC250_PHX_DMA_PA_LIMIT) {
        GuardLog("phx: live wddm refused: vram_pa=0x%llX >= 44-bit limit", Scratch->Geo.VramPhysical);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    max44Len = (BC250_PHX_DMA_PA_LIMIT - Scratch->Geo.VramPhysical) & ~(PHX_WDDM_RES_ALIGN - 1ULL);
    if (max44Len < PHX_WDDM_VRAM_256M) {
        GuardLog("phx: live wddm refused: 44-bit window=0x%llX < 256 MiB", max44Len);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* 2. CPU-visible VRAM window:
     *    - Full verified 3-segment WC carve-out (e.g. 3 GiB) when Stage 3 verdict proved
     *      full CPU<->GPU coherence + WC and window stays within 44-bit DMA PA ceiling.
     *    - Otherwise Option A safe fallback: 512 MiB iff Mid probe passed, else 256 MiB. */
    if (State->UmaVerdict == BC250_PHX_UMA_VERDICT_FULL_CARVEOUT_3SEG &&
        State->UmaCpuVisibleBytes >= Scratch->Geo.VramLength &&
        Scratch->Verdict.WriteCombineVerified != 0u)
    {
        wddmVramLen = State->UmaCpuVisibleBytes;
        if (wddmVramLen > Scratch->Geo.VramLength) {
            wddmVramLen = Scratch->Geo.VramLength;
        }
        if (wddmVramLen > max44Len) {
            wddmVramLen = max44Len;
        }
    } else {
        wddmVramLen = (Scratch->Results.MidCpuToGpuOk != 0u &&
                       Scratch->Results.MidGpuToCpuOk != 0u &&
                       Scratch->Geo.VramLength >= PHX_WDDM_VRAM_512M &&
                       max44Len >= PHX_WDDM_VRAM_512M)
                          ? PHX_WDDM_VRAM_512M
                          : PHX_WDDM_VRAM_256M;
        if (wddmVramLen > Scratch->Geo.VramLength) {
            wddmVramLen = Scratch->Geo.VramLength;
        }
    }

    wddmTopRes = Bc250PhxUmaComputeWindowTopReserved(Scratch->Geo.VramLength,
                                                     State->UmaTopReserved,
                                                     wddmVramLen,
                                                     PHX_WDDM_VRAM_TOP_RESERVED);

    /* One-shot non-destructive CPU readback check at planned upper TABLES region, with
     * tiered fallback (full carve-out -> 512 MiB -> 256 MiB) if readback ever fails. */
    if (wddmVramLen > PHX_WDDM_VRAM_512M) {
        if (!PhoenixVerifyTablesReadback(Scratch, wddmVramLen, wddmTopRes)) {
            GuardLog("phx: live wddm tables readback failed at +0x%llX (top_res=0x%llX), stepping down to 512/256 MiB",
                     (wddmVramLen > wddmTopRes && (wddmVramLen - wddmTopRes) >= PHX_WDDM_TABLES_PROBE_BELOW)
                         ? ((wddmVramLen - wddmTopRes) - PHX_WDDM_TABLES_PROBE_BELOW)
                         : 0ULL,
                     wddmTopRes);
            wddmVramLen = (Scratch->Results.MidCpuToGpuOk != 0u &&
                           Scratch->Results.MidGpuToCpuOk != 0u &&
                           Scratch->Geo.VramLength >= PHX_WDDM_VRAM_512M &&
                           max44Len >= PHX_WDDM_VRAM_512M)
                              ? PHX_WDDM_VRAM_512M
                              : PHX_WDDM_VRAM_256M;
            wddmTopRes = Bc250PhxUmaComputeWindowTopReserved(Scratch->Geo.VramLength,
                                                             State->UmaTopReserved,
                                                             wddmVramLen,
                                                             PHX_WDDM_VRAM_TOP_RESERVED);
            if (wddmVramLen > PHX_WDDM_VRAM_256M &&
                !PhoenixVerifyTablesReadback(Scratch, wddmVramLen, wddmTopRes))
            {
                GuardLog("phx: live wddm tables readback failed at +0x%llX, falling back to 256 MiB",
                         (wddmVramLen > wddmTopRes && (wddmVramLen - wddmTopRes) >= PHX_WDDM_TABLES_PROBE_BELOW)
                             ? ((wddmVramLen - wddmTopRes) - PHX_WDDM_TABLES_PROBE_BELOW)
                             : 0ULL);
                wddmVramLen = PHX_WDDM_VRAM_256M;
                wddmTopRes = Bc250PhxUmaComputeWindowTopReserved(Scratch->Geo.VramLength,
                                                                 State->UmaTopReserved,
                                                                 wddmVramLen,
                                                                 PHX_WDDM_VRAM_TOP_RESERVED);
            }
        }
    } else if (wddmVramLen > PHX_WDDM_VRAM_256M &&
               !PhoenixVerifyTablesReadback(Scratch, wddmVramLen, wddmTopRes))
    {
        GuardLog("phx: live wddm tables readback failed at +0x%llX, falling back to 256 MiB",
                 (wddmVramLen > wddmTopRes && (wddmVramLen - wddmTopRes) >= PHX_WDDM_TABLES_PROBE_BELOW)
                     ? ((wddmVramLen - wddmTopRes) - PHX_WDDM_TABLES_PROBE_BELOW)
                     : 0ULL);
        wddmVramLen = PHX_WDDM_VRAM_256M;
        wddmTopRes = Bc250PhxUmaComputeWindowTopReserved(Scratch->Geo.VramLength,
                                                         State->UmaTopReserved,
                                                         wddmVramLen,
                                                         PHX_WDDM_VRAM_TOP_RESERVED);
    }

    /* 3. Allocate dedicated non-MES GFXHUB invalidation engine for user VMID TLB flushes. */
    {
        uint32_t flushEng = 0u;
        rc = nagi_phx_addr_alloc_vm_inv_eng(State->Adapter, NAGI_PHX_HUB_GFX0, &flushEng);
        if (rc != NAGI_PHX_OK) {
            GuardLog("phx: live wddm alloc_vm_inv_eng failed rc=%d", rc);
            return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
        }
        State->FlushInvEng = (ULONG)flushEng;
    }
    State->FlushInvEngAllocated = TRUE;

    /* 4. Read live NagiPhxGfxConfig and translate into Device->PhoenixCaps (BC250_TAG). */
    RtlZeroMemory(&Scratch->GfxCfg, sizeof(Scratch->GfxCfg));
    rc = nagi_phx_gfx_get_config(State->Adapter, &Scratch->GfxCfg);
    if (rc != NAGI_PHX_OK) {
        GuardLog("phx: live wddm gfx_get_config failed rc=%d", rc);
        return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
    }

    {
        BOOLEAN vcnLive = (State->Inventory.enable_vcn &&
                           Scratch->GfxCfg.vcn_fw_version != 0u) ? TRUE : FALSE;

        if (vcnLive) {
            uint32_t mmhubEng = 0u;
            rc = nagi_phx_addr_alloc_vm_inv_eng(State->Adapter, NAGI_PHX_HUB_MM0, &mmhubEng);
            if (rc != NAGI_PHX_OK) {
                GuardLog("phx: live wddm alloc mmhub vm_inv_eng failed rc=%d", rc);
                return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
            }
            State->MmhubFlushInvEng = (ULONG)mmhubEng;
            State->MmhubFlushInvEngAllocated = TRUE;
        }
        State->VcnLive = vcnLive;
    }

    RtlZeroMemory(&Scratch->CapsHost, sizeof(Scratch->CapsHost));
    Scratch->CapsHost.PciDomain = 0u;
    PhoenixQueryPciBdf(Device,
                       &Scratch->CapsHost.PciBus,
                       &Scratch->CapsHost.PciDev,
                       &Scratch->CapsHost.PciFunc);
    for (se = 0u; se < 4u; se++) {
        for (sa = 0u; sa < 4u; sa++) {
            Scratch->CapsHost.CuBitmap[se][sa] = Scratch->GfxCfg.cu_bitmap[se][sa];
        }
    }
    Scratch->CapsHost.EnabledRbPipesMask = Scratch->GfxCfg.enabled_rb_pipes_mask;
    Scratch->CapsHost.TccDisabledMask = Scratch->GfxCfg.tcc_disabled_mask;
    Scratch->CapsHost.CpuVisibleVramBytes = wddmVramLen;
    Scratch->CapsHost.GttBytes = PHX_GTT_HEAP_BYTES;
    Scratch->CapsHost.GpuCounterFreqKhz = PHX_GPU_COUNTER_FREQ_KHZ;
    Scratch->CapsHost.MinEngineClockKhz = 800000u;
    Scratch->CapsHost.MaxEngineClockKhz = 2700000u;
    Scratch->CapsHost.MinMemoryClockKhz = 800000u;
    Scratch->CapsHost.MaxMemoryClockKhz = 3200000u;
    if (nagi_phx_gfx_get_fw_features(State->Adapter, &pfpFeat, &meFeat, &mecFeat) == NAGI_PHX_OK) {
        Scratch->CapsHost.PfpFeature = pfpFeat;
        Scratch->CapsHost.MeFeature = meFeat;
        Scratch->CapsHost.MecFeature = mecFeat;
    }
    Scratch->CapsHost.SmcVersion = Scratch->GfxCfg.smc_fw_version;
    Scratch->CapsHost.NodeCount = State->VcnLive ? 4u : 3u;
    Scratch->CapsHost.ConformantTruncCoordProven = Scratch->GfxCfg.conformant_trunc_coord ? 1u : 0u;
    Scratch->CapsHost.UseGoldenGbAddrFlag = 0u;
    Scratch->CapsHost.ExposeSdmaIp = 0u;
    Scratch->CapsHost.ExplicitMaxSubmittedIbs = 1u;
    Scratch->CapsHost.ExposeVcnIp = State->VcnLive ? 1u : 0u;

    capsIn = (struct bc250_phoenix_caps_input *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(*capsIn),
        BC250_TAG);
    if (capsIn == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    rc = Bc250PhxCapsTranslate(&Scratch->GfxCfg, &State->Inventory, &Scratch->CapsHost, capsIn);
    if (rc != BC250_PHX_BRIDGE_CAPS_OK) {
        GuardLog("phx: live wddm caps translate failed rc=%d gb=0x%X rev=%u rb=0x%X cu0=%X/%X",
                 rc, Scratch->GfxCfg.gb_addr_config, Scratch->GfxCfg.external_rev,
                 Scratch->GfxCfg.enabled_rb_pipes_mask,
                 Scratch->GfxCfg.cu_bitmap[0][0], Scratch->GfxCfg.cu_bitmap[0][1]);
        ExFreePoolWithTag(capsIn, BC250_TAG);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (Device->PhoenixCaps != NULL) {
        ExFreePoolWithTag(Device->PhoenixCaps, BC250_TAG);
    }
    Device->PhoenixCaps = capsIn;
    Device->GpuCounterFreqKhz = PHX_GPU_COUNTER_FREQ_KHZ;

    /* 5. Initialize WDDM node bridges (0=GFX, 1=PAGING/SDMA, 2=COMPUTE, 3=VCN) and PASSIVE KMUTEXes. */
    State->AdapterId = (ULONGLONG)(ULONG_PTR)Device;
    KeInitializeSpinLock(&State->BridgeLock);
    KeInitializeMutex(&State->GfxSubmitMutex, 0u);
    KeInitializeMutex(&State->ComputeSubmitMutex, 0u);
    KeInitializeMutex(&State->SdmaSubmitMutex, 0u);
    KeInitializeMutex(&State->VcnSubmitMutex, 0u);

    {
        static const uint32_t kNodeToQueue[BC250_PHX_IRQ_QUEUE_COUNT] = {
            NAGI_PHX_QUEUE_GFX,
            NAGI_PHX_QUEUE_SDMA,
            NAGI_PHX_QUEUE_COMPUTE,
            NAGI_PHX_QUEUE_VCN
        };
        uint32_t nodeCount = State->VcnLive ? 4u : 3u;
        uint32_t node;

        for (node = 0u; node < BC250_PHX_IRQ_QUEUE_COUNT; node++) {
            State->UnreportedCompletions[node] = 0u;
            State->BridgeResetFrozen[node] = FALSE;
        }
        for (node = 0u; node < nodeCount; node++) {
            compSeq = 0u;
            subSeq = 0u;
            rc = nagi_phx_queue_read_fence(State->Adapter, kNodeToQueue[node], &compSeq, &subSeq);
            if (rc != NAGI_PHX_OK) {
                GuardLog("phx: live wddm read_fence node=%u q=%u failed rc=%d",
                         node, kNodeToQueue[node], rc);
                return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
            }
            if (Bc250PhxBridgeInit(&State->NodeBridges[node], State->AdapterId, node, 0u) != BC250_PHX_BRIDGE_OK ||
                Bc250PhxBridgeSyncIdleSeq(&State->NodeBridges[node], subSeq) != BC250_PHX_BRIDGE_OK)
            {
                GuardLog("phx: live wddm bridge init failed node=%u sub=%u", node, subSeq);
                return STATUS_INTERNAL_ERROR;
            }
        }
    }

    /* 6. Export VRAM / BAR0 geometry and safe low reservation (above GOP AND kernel VRAM BOs). */
    Device->Bar0Physical = State->Bar0Phys;
    Device->Bar0Length = State->Bar0Len;
    Device->VramPhysical.QuadPart = (LONGLONG)Scratch->Geo.VramPhysical;
    Device->VramMcBase = Scratch->Geo.VramMcBase;
    Device->VramLength = wddmVramLen;
    Device->VramTopReserved = wddmTopRes;

    /*
     * DxgkCbAcquirePostDisplayOwnership runs in pnp.c after PhoenixKmdStart returns, so
     * VramFramebufferExtent cannot observe Device->Post here. Cover the hardware-scanned
     * DCN 3.1.4 GOP planes and kernel VRAM BOs in Device->DisplayReservationEnd now;
     * WddmMemoryLayout later re-applies VramFramebufferExtent from Device->Post and
     * preserves max(Device->DisplayReservationEnd, fbEnd).
     */
    gopEnd = 0ULL;
    for (ri = 0u; ri < Scratch->ProbeReservedCount && ri < NAGI_PHX_MAX_RESERVED; ri++) {
        ULONGLONG rStart = Scratch->ProbeReserved[ri].start;
        ULONGLONG rSize = Scratch->ProbeReserved[ri].size;
        if (rStart >= Scratch->Geo.VramMcBase && rSize > 0ULL) {
            ULONGLONG relStart = rStart - Scratch->Geo.VramMcBase;
            if (relStart < wddmVramLen) {
                ULONGLONG relEnd = (rSize <= (wddmVramLen - relStart))
                                       ? (relStart + rSize)
                                       : wddmVramLen;
                if (relEnd > gopEnd) {
                    gopEnd = relEnd;
                }
            }
        }
    }
    kernelEndAligned = 0ULL;
    if (State->MaxKernelVramEnd > 0ULL && State->MaxKernelVramEnd <= (~0ULL - (PHX_WDDM_RES_ALIGN - 1ULL))) {
        kernelEndAligned = (State->MaxKernelVramEnd + (PHX_WDDM_RES_ALIGN - 1ULL)) & ~(PHX_WDDM_RES_ALIGN - 1ULL);
    }
    Device->DisplayReservationEnd = (kernelEndAligned > gopEnd) ? kernelEndAligned : gopEnd;
    if (Device->VramTopReserved >= wddmVramLen ||
        Device->DisplayReservationEnd >= (wddmVramLen - Device->VramTopReserved))
    {
        GuardLog("phx: live wddm reservation 0x%llX exceeds usable vram (len=0x%llX top_res=0x%llX)",
                 Device->DisplayReservationEnd, wddmVramLen, Device->VramTopReserved);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    Device->VramEnabled = TRUE;
    Device->VramWriteEnabled = TRUE;

    /* 7. Export WDDM Segment 2 aperture geometry [gart_start + 256 MiB .. +512 MiB). */
    Device->WddmAperture.mc = State->Inventory.gart_start + State->OsApertureGartOffset;
    Device->WddmAperture.bytes = State->OsApertureBytes;
    Device->WddmAperture.table = (State->GartPdBo.phys_addr != 0ULL)
        ? (State->GartPdBo.phys_addr + ((State->OsApertureGartOffset >> 12) * sizeof(ULONGLONG)))
        : 0ULL;

    /* 8. Extract SMUIO seg1 base and resolve start-latched Phoenix Golden TSC descriptor. */
    smuio1 = 0u;
    if (Bc250PhxInvExtractSmuioBase1(&State->Inventory, &smuio1) == BC250_PHX_INV_OK && smuio1 != 0u) {
        State->SmuioSeg1Dw = smuio1;
    }
    GpuClockResolveDesc(
        (Device->Profile != NULL) ? Device->Profile->GcVersion : BC250_IP_VERSION(11, 0, 1),
        Device->GpuCounterFreqKhz,
        (State->Bar5Regs != NULL) ? 1 : 0,
        (unsigned long)State->Bar5Len,
        0ul,
        0ul,
        (State->SmuioSeg1Dw != 0u) ? 1 : 0,
        (unsigned long)State->SmuioSeg1Dw,
        &Device->ClockTsc);

    /* 8b. Request FULLSCREEN3D SMU workload profile only if supported (SMU 13.0.4 returns -95). */
    if (!State->SmuWorkload3dUnsupported) {
        int wlRc = nagi_phx_smu_set_workload_3d(State->Adapter, true);
        if (wlRc == NAGI_PHX_OK) {
            State->SmuWorkload3dActive = TRUE;
            GuardLog("phx: smu workload_3d enabled");
        } else if (wlRc == NAGI_PHX_ERR_NOTSUPP) {
            State->SmuWorkload3dActive = FALSE;
            State->SmuWorkload3dUnsupported = TRUE;
        } else {
            State->SmuWorkload3dActive = FALSE;
            GuardLog("phx: smu workload_3d enable rc=%d", wlRc);
        }
    }

    /* 9. Open SMU sampler rundown and publish LiveWddmActive only after every invariant is ready. */
    (void)InterlockedExchange(&State->SmuSampleWorkQueued, 0L);
    ExReInitializeRundownProtection(&State->SmuSampleRundown);
    State->SmuSampleRundownActive = TRUE;
    KeMemoryBarrier();
    State->LiveWddmActive = TRUE;

    GuardLog("phx: live WDDM 2.9 started vram=0x%llX res_end=0x%llX kern_end=0x%llX inv_eng=%u",
             Device->VramLength, Device->DisplayReservationEnd,
             State->MaxKernelVramEnd, State->FlushInvEng);
    if (State->VcnLive) {
        GuardLog("phx: live WDDM video node open, mmhub inv_eng=%u", State->MmhubFlushInvEng);
    }
    GuardLog("phx: live WDDM caps gb=0x%X rev=%u trunc=%u smc=0x%X smuio1=0x%X tsc_ok=%u feat=%u/%u/%u",
             Scratch->GfxCfg.gb_addr_config, Scratch->GfxCfg.external_rev,
             Scratch->GfxCfg.conformant_trunc_coord, Scratch->GfxCfg.smc_fw_version,
             State->SmuioSeg1Dw, (ULONG)Device->ClockTsc.MmioValid,
             Scratch->CapsHost.PfpFeature, Scratch->CapsHost.MeFeature, Scratch->CapsHost.MecFeature);
    return STATUS_SUCCESS;
}

/* The flip path can run at DIRQL. Count producers through DPC insertion.
 * The low bits exclude the passive callback from a serialized handoff.
 * Only the passive lifecycle owner opens, drains or frees the queue. */
#define PHX_PANEL_CLOSED 1L
#define PHX_PANEL_ACTIVE 2L
#define PHX_PANEL_PRODUCER 4L

static IO_WORKITEM_ROUTINE PhoenixPanelWork;
static KDEFERRED_ROUTINE PhoenixPanelDpc;

static LONG
PhoenixPanelGate(_Inout_ PHOENIX_KMD_STATE *State)
{
    return InterlockedCompareExchange(&State->PanelWakeGate, 0L, 0L);
}

static LONG64
PhoenixPanelRequested(_Inout_ PHOENIX_KMD_STATE *State)
{
    return InterlockedCompareExchange64(&State->PanelWakeRequested, 0, 0);
}

static BOOLEAN
PhoenixPanelClaimWork(_Inout_ PHOENIX_KMD_STATE *State)
{
    if ((PhoenixPanelGate(State) & PHX_PANEL_CLOSED) != 0L ||
        PhoenixPanelRequested(State) == InterlockedCompareExchange64(&State->PanelWakeHandled, 0, 0)) {
        return FALSE;
    }
    return InterlockedCompareExchange(&State->PanelWakeQueued, 1L, 0L) == 0L;
}

static BOOLEAN
PhoenixPanelEnter(_Inout_ PHOENIX_KMD_STATE *State)
{
    LONG gate;
    do {
        gate = PhoenixPanelGate(State);
        if ((gate & (PHX_PANEL_CLOSED | PHX_PANEL_ACTIVE)) != 0L) {
            return FALSE;
        }
    } while (InterlockedCompareExchange(&State->PanelWakeGate, gate | PHX_PANEL_ACTIVE, gate) != gate);
    return TRUE;
}

static void
PhoenixPanelWork(_In_ PDEVICE_OBJECT DeviceObject, _In_opt_ PVOID Context)
{
    PHOENIX_KMD_STATE *state = (PHOENIX_KMD_STATE *)Context;
    UNREFERENCED_PARAMETER(DeviceObject);

    do {
        LONG64 goal = PhoenixPanelRequested(state);
        if (goal != InterlockedCompareExchange64(&state->PanelWakeHandled, 0, 0) &&
            PhoenixPanelEnter(state)) {
            PhoenixDcn314PanelWake(state->Device);
            InterlockedExchange64(&state->PanelWakeHandled, goal);
            InterlockedAnd(&state->PanelWakeGate, ~PHX_PANEL_ACTIVE);
        }
        /* Let the next producer enqueue before checking for requests that
         * observed the old owner. Either this worker or a DPC takes them. */
        InterlockedExchange(&state->PanelWakeQueued, 0L);
    } while (PhoenixPanelClaimWork(state));
    ExReleaseRundownProtection(&state->PanelWakeRundown);
}

static void
PhoenixPanelDpc(_In_ PKDPC Dpc, _In_opt_ PVOID DeferredContext,
                _In_opt_ PVOID SystemArgument1, _In_opt_ PVOID SystemArgument2)
{
    PHOENIX_KMD_STATE *state = (PHOENIX_KMD_STATE *)DeferredContext;
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    if (!ExAcquireRundownProtection(&state->PanelWakeRundown)) {
        return;
    }
    if (!PhoenixPanelClaimWork(state)) {
        ExReleaseRundownProtection(&state->PanelWakeRundown);
        return;
    }
    /* Transfer this reference to the passive callback. */
    IoQueueWorkItem(state->PanelWakeItem, PhoenixPanelWork, DelayedWorkQueue, state);
}

static void
PhoenixPanelQueueInit(_Inout_ PHOENIX_KMD_STATE *State)
{
    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    State->PanelWakeGate = PHX_PANEL_CLOSED;
    State->PanelWakeOpen = FALSE;
    State->PanelWakeQueued = 0L;
    State->PanelWakeRequested = 0;
    State->PanelWakeHandled = 0;
    KeInitializeDpc(&State->PanelWakeDpc, PhoenixPanelDpc, State);
    ExInitializeRundownProtection(&State->PanelWakeRundown);
    ExRundownCompleted(&State->PanelWakeRundown);
    State->PanelWakeItem = State->Device->PhysicalDeviceObject != NULL
        ? IoAllocateWorkItem(State->Device->PhysicalDeviceObject) : NULL;
}

BOOLEAN
PhoenixPanelQueueOpen(_Inout_ PHOENIX_KMD_STATE *State)
{
    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    if (State->PanelWakeItem == NULL) {
        return FALSE;
    }
    if (State->PanelWakeOpen) {
        /* A non-waiting close still needs a passive drain. */
        return (PhoenixPanelGate(State) & PHX_PANEL_CLOSED) == 0L;
    }
    ExReInitializeRundownProtection(&State->PanelWakeRundown);
    State->PanelWakeOpen = TRUE;
    InterlockedAnd(&State->PanelWakeGate, ~PHX_PANEL_CLOSED);
    return TRUE;
}

/* The caller holds the adapter context for the duration of this DDI. */
void
PhoenixPanelQueueRequest(_Inout_ PHOENIX_KMD_STATE *State)
{
    LONG gate = InterlockedExchangeAdd(&State->PanelWakeGate, PHX_PANEL_PRODUCER);
    if ((gate & PHX_PANEL_CLOSED) == 0L) {
        InterlockedIncrement64(&State->PanelWakeRequested);
        if (InterlockedCompareExchange(&State->PanelWakeQueued, 0L, 0L) == 0L) {
            (void)KeInsertQueueDpc(&State->PanelWakeDpc, NULL, NULL);
        }
    }
    InterlockedExchangeAdd(&State->PanelWakeGate, -PHX_PANEL_PRODUCER);
}

/* Any IRQL. FALSE denies a concurrent PWM handoff. TRUE excludes new
 * callbacks but does not permit unmapping or freeing the adapter. */
BOOLEAN
PhoenixPanelQueueClose(_Inout_ PHOENIX_KMD_STATE *State)
{
    LONG old = InterlockedOr(&State->PanelWakeGate, PHX_PANEL_CLOSED);
    return (old & PHX_PANEL_ACTIVE) == 0L;
}

/* No display mutex or interrupt lock held. Close producers first, join
 * insertions admitted before close, then join DPCs and passive work. */
void
PhoenixPanelQueueDrain(_Inout_ PHOENIX_KMD_STATE *State)
{
    LARGE_INTEGER delay;
    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    (void)PhoenixPanelQueueClose(State);
    if (!State->PanelWakeOpen) {
        return;
    }
    delay.QuadPart = -10000LL; /* 1 ms, only if a producer was preempted. */
    while ((PhoenixPanelGate(State) & ~(PHX_PANEL_CLOSED | PHX_PANEL_ACTIVE)) != 0L) {
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    (void)KeRemoveQueueDpc(&State->PanelWakeDpc);
    KeFlushQueuedDpcs();
    ExWaitForRundownProtectionRelease(&State->PanelWakeRundown);
    InterlockedExchange64(&State->PanelWakeHandled, PhoenixPanelRequested(State));
    State->PanelWakeOpen = FALSE;
}

static void
PhoenixPanelQueueFree(_Inout_ PHOENIX_KMD_STATE *State)
{
    PhoenixPanelQueueDrain(State);
    if (State->PanelWakeItem != NULL) {
        IoFreeWorkItem(State->PanelWakeItem);
        State->PanelWakeItem = NULL;
    }
}

#undef PHX_PANEL_PRODUCER
#undef PHX_PANEL_ACTIVE
#undef PHX_PANEL_CLOSED

NTSTATUS PhoenixPanelBeginStartup(_Inout_ BC250_DEVICE *Device, _Out_ BOOLEAN *Touched)
{
    NTSTATUS status;

    *Touched = FALSE;
    if (Device->PhoenixKmd == NULL || !PhoenixPanelQueueOpen((PHOENIX_KMD_STATE *)Device->PhoenixKmd)) {
        GuardLog("display: no passive first-plane work item");
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    status = PhoenixDcn314BeginStartVisibility(Device, Touched);
    GuardLog("display: phoenix dcn314 start-blank status 0x%08X touched %u",
             (ULONG)status, *Touched ? 1u : 0u);
    if (!NT_SUCCESS(status)) {
        if (*Touched) return status;
        GuardLog("display: phoenix dcn314 start-blank refused without hw touch; falling back to Phase 1");
        return PhoenixDcn314Stop(Device);
    }
    return PhoenixDcn314HpdOpen(Device);
}

void PhoenixPanelDrainDevice(_Inout_ BC250_DEVICE *Device)
{
    PhoenixDcn314HpdClose(Device);
    if (Device->PhoenixKmd != NULL) {
        PhoenixPanelQueueDrain((PHOENIX_KMD_STATE *)Device->PhoenixKmd);
    }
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
    KeInitializeSpinLock(&state->BridgeLock);
    KeInitializeMutex(&state->GfxSubmitMutex, 0u);
    KeInitializeMutex(&state->ComputeSubmitMutex, 0u);
    KeInitializeMutex(&state->SdmaSubmitMutex, 0u);
    KeInitializeMutex(&state->VcnSubmitMutex, 0u);
    KeInitializeMutex(&state->VcnPowerMutex, 0u);
    KeInitializeMutex(&state->StablePowerMutex, 0u);
    ExInitializeFastMutex(&state->Dcn314.BacklightLock);
    ExInitializeFastMutex(&state->Dcn314.SmuLock);
    state->Dcn314.SmuLockInitialized = TRUE;
    KeInitializeMutex(&state->Dcn314.ExtPipeLock, 0u);
    KeInitializeSpinLock(&state->Dcn314.HpdQueueLock);
    KeInitializeEvent(&state->Dcn314.HpdIdleEvent, NotificationEvent, TRUE);
    state->Dcn314.HpdWorkState = (LONG)PhxHpdWorkClosed;
    InterlockedExchange(&state->Dcn314.HpdClosing, 1L);
    PhxDualPipeInit(&state->Dcn314.ExtPipe);
    PhoenixGfxOffHysteresisInit(state);
    PhoenixPanelQueueInit(state);
    KeInitializeEvent(&state->WorkDrainedEvent, NotificationEvent, TRUE);
    KeInitializeEvent(&state->SdmaTrapEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&state->CpEopEvent, NotificationEvent, FALSE);
    ExInitializeRundownProtection(&state->SmuSampleRundown);
    ExRundownCompleted(&state->SmuSampleRundown);
    state->SmuSampleRundownActive = FALSE;
    state->SmuSampleWorkItem = (Device->PhysicalDeviceObject != NULL)
                                   ? IoAllocateWorkItem(Device->PhysicalDeviceObject)
                                   : NULL;
    state->SmuSampleWorkQueued = 0L;
    Bc250PhxSmuClockStatsInit(&state->SmuClockStats);
    state->HwProgrammed = FALSE;
    state->TdrResetPendingRestart = FALSE;
    state->StablePowerActive = 0L;
    state->CpEopCount = 0L;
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
    (void)InterlockedExchangePointer(&Device->PhoenixKmd, state);
    ExReInitializeRundownProtection(&Device->PhoenixKmdRundown);

    GuardLog("phx: captured blocks=%u vram=%u MiB vcn402=%u ver=0x%08X harv=%u",
             state->CapturedTable.Count, state->VramMib,
             (ULONG)(state->VcnPresent ? 1u : 0u), vcnVer, vcnHarv);
    return STATUS_SUCCESS;
}

/* Inventory is optional. Losing a port description does not disable the boot panel.
 * Retain a valid bounded ACPI VFCT ROM image even if PhxPortsRead fails so DAL DMUB
 * CW3 can consume the captured VBIOS table. */
_IRQL_requires_(PASSIVE_LEVEL)
static void PhoenixReadDisplayPorts(_Inout_ PHOENIX_KMD_STATE *State)
{
    BC250_ATOM_STATUS reason;
    BOOLEAN validRom = FALSE;
    NTSTATUS status = AtomFirmwareCapture(State->Device, &State->DisplayRom, &reason);
    if (NT_SUCCESS(status)) {
        if (State->DisplayRom.Image.Bytes != NULL &&
            State->DisplayRom.Image.Length > 0u &&
            State->DisplayRom.Image.Length <= NAGI_PHX_DMUB_MAX_VBIOS_BYTES)
        {
            validRom = TRUE;
            reason = PhxPortsRead(&State->DisplayRom.Image, &State->DisplayPorts);
        } else {
            GuardLog("phx: vfct rom rejected len=%u (max=%u)",
                     (unsigned)State->DisplayRom.Image.Length,
                     (unsigned)NAGI_PHX_DMUB_MAX_VBIOS_BYTES);
            reason = BC250_ATOM_BOUNDS;
        }
    }
    if (!validRom && State->DisplayRom.Storage) {
        AtomFirmwareRelease(&State->DisplayRom);
    }
    State->DisplayPortsStatus = reason;
    if (reason == BC250_ATOM_OK) {
        unsigned i;
        for (i = 0; i < State->DisplayPorts.Count; ++i) {
            PHX_PORT_ROUTE route;
            if (Phx314ResolvePins(&State->DisplayPorts.Items[i], &route)) {
                GuardLog("phx: display path %u HPD%u AUX%u", i, route.HpdEngine, route.AuxEngine);
            } else {
                GuardLog("phx: display path %u has no pin match", i);
            }
        }
    }
    GuardLog("phx: display inventory status=%u paths=%u vfct=%u",
             (unsigned)reason, State->DisplayPorts.Count,
             validRom ? (unsigned)State->DisplayRom.Image.Length : 0u);
}

static void PhoenixReadDmubPanelRegs(_Inout_ PHOENIX_KMD_STATE *State,
                                     _Out_ ULONG *OutBlPwmCntl,
                                     _Out_ ULONG *OutBlPeriodCntl,
                                     _Out_ ULONG *OutPwrseqState)
{
    *OutBlPwmCntl = 0u;
    *OutBlPeriodCntl = 0u;
    *OutPwrseqState = 0u;
    if (State == NULL || State->DmuSeg2Dw == 0u) {
        return;
    }
    (void)PhoenixHostReadMmio32(State, State->DmuSeg2Dw + BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL, OutBlPwmCntl);
    (void)PhoenixHostReadMmio32(State, State->DmuSeg2Dw + BC250_PHX_DCN314_PWRSEQ0_BL_PWM_PERIOD_CNTL, OutBlPeriodCntl);
    (void)PhoenixHostReadMmio32(State, State->DmuSeg2Dw + BC250_PHX_DCN314_PWRSEQ0_PANEL_PWRSEQ_STATE, OutPwrseqState);
}

static NTSTATUS PhoenixHaltForeignDmub(_Inout_ PHOENIX_KMD_STATE *State)
{
    NagiPhxDmubHaltInfo haltInfo;
    ULONG prePwm = 0u, prePer = 0u, preSeq = 0u;
    ULONG postPwm = 0u, postPer = 0u, postSeq = 0u;
    int rc;

    State->Dcn314.DmubReady = FALSE;
    PhoenixReadDmubPanelRegs(State, &prePwm, &prePer, &preSeq);
    RtlZeroMemory(&haltInfo, sizeof(haltInfo));
    rc = nagi_phx_dmub_halt_foreign(State->Adapter, &haltInfo);
    PhoenixReadDmubPanelRegs(State, &postPwm, &postPer, &postSeq);

    GuardLog("phx: dmub pre-halt pwm=0x%08X per=0x%08X seq=0x%08X cntl=0x%08X s0=0x%08X s14=0x%08X",
             prePwm, prePer, preSeq, haltInfo.pre_cntl, haltInfo.pre_scratch0, haltInfo.pre_scratch14);
    GuardLog("phx: dmub halt rc=%d sup=%u us=%llu post_cntl=0x%08X s0=0x%08X pwm=0x%08X per=0x%08X seq=0x%08X",
             rc, haltInfo.hw_supported, (unsigned long long)haltInfo.duration_us,
             haltInfo.post_cntl, haltInfo.post_scratch0, postPwm, postPer, postSeq);
    if (rc != NAGI_PHX_OK) {
        GuardLog("phx: foreign dmub halt failed rc=%d, aborting start", rc);
        return STATUS_DEVICE_HARDWARE_ERROR;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS PhoenixBootDalDmub(_Inout_ PHOENIX_KMD_STATE *State)
{
    const BC250_ATOM_IMAGE *rom = &State->DisplayRom.Image;
    NagiPhxDmubBootInfo bootInfo;
    NagiPhxStatus st;
    ULONG pwm = 0u, per = 0u, seq = 0u;
    int rc;
    int stRc;
    NTSTATUS failStatus;

    State->Dcn314.DmubReady = FALSE;
    if (rom->Bytes == NULL || rom->Length == 0u || rom->Length > NAGI_PHX_DMUB_MAX_VBIOS_BYTES) {
        GuardLog("phx: dmub skip: invalid vfct len=%u (eDP-only)", (unsigned)rom->Length);
        return STATUS_SUCCESS;
    }

    RtlZeroMemory(&bootInfo, sizeof(bootInfo));
    rc = nagi_phx_dmub_load_and_init(State->Adapter, rom->Bytes, (uint32_t)rom->Length, &bootInfo);
    PhoenixReadDmubPanelRegs(State, &pwm, &per, &seq);

    if (rc == NAGI_PHX_OK && nagi_phx_dmub_is_ready(State->Adapter) != 0) {
        State->Dcn314.DmubReady = TRUE;
        GuardLog("phx: dmub boot ok fw=0x%08X s0=0x%08X s1=0x%08X s14=0x%08X",
                 bootInfo.fw_version, bootInfo.scratch0, bootInfo.scratch1, bootInfo.scratch14);
        GuardLog("phx: dmub boot cw4=0x%llX bo=0x%X pwm=0x%08X per=0x%08X seq=0x%08X",
                 (ULONGLONG)bootInfo.cw4_mc_addr, bootInfo.dmub_bo_size, pwm, per, seq);
        return STATUS_SUCCESS;
    }

    State->Dcn314.DmubReady = FALSE;
    RtlZeroMemory(&st, sizeof(st));
    stRc = nagi_phx_get_status(State->Adapter, &st);
    failStatus = (NTSTATUS)Bc250PhxDmubBootFailureToNtStatus(stRc, &st);
    if (!NT_SUCCESS(failStatus)) {
        GuardLog("phx: dmub boot fatal rc=%d rebind=%u trap=%u pwr=%d, aborting start",
                 rc,
                 (ULONG)(st.same_boot_rebind_forbidden ? 1u : 0u),
                 (ULONG)(st.trapped ? 1u : 0u),
                 (int)st.gfx_power_state);
        return failStatus;
    }
    GuardLog("phx: dmub boot soft-fail rc=%d (eDP-only) pwm=0x%08X per=0x%08X seq=0x%08X",
             rc, pwm, per, seq);
    return STATUS_SUCCESS;
}

NTSTATUS PhoenixKmdStart(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *state;
    PHOENIX_START_SCRATCH *scratch;
    PHOENIX_KMD_PHASE phase;
    const NagiPhxSmuClocks *bootClocks = NULL;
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
    case PHOENIX_PHASE_STOPPING:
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

    state->LiveWddmActive = FALSE;
    state->Dcn314.DmubReady = FALSE;
    state->TdrResetPendingRestart = FALSE;
    state->RuntimeGfxOffAllowed = FALSE;
    state->SmuWorkload3dActive = FALSE;
    state->SmuWorkload3dUnsupported = FALSE;
    state->SmuTableReady = FALSE;
    (void)InterlockedExchange(&state->StablePowerActive, 0L);
    (void)InterlockedExchange64(&state->SmuLastSampleTicks, 0LL);
    (void)InterlockedExchange(&state->SmuSamplingActive, 0L);
    (void)InterlockedExchange(&state->SmuSampleWorkQueued, 0L);
    state->SmuSampleCount = 0u;
    state->SmuBootGfxclkMhz = 0u;
    state->SmuBootFclkMhz = 0u;
    state->SmuLastGfxclkMhz = 0u;
    state->SmuLastFclkMhz = 0u;
    state->SmuPeakGfxclkMhz = 0u;
    state->SmuPeakFclkMhz = 0u;
    state->SmuMinGfxclkMhz = 0u;
    state->SmuMinFclkMhz = 0u;
    state->SmuMetricsSampleCount = 0u;
    state->SmuThrottlerOrMask = 0u;
    state->SmuLastThrottlerMask = 0u;
    state->SmuPeakSocketPowerMw = 0u;
    state->SmuPeakApuPowerMw = 0u;
    state->SmuMinStapmLimitW = 0u;
    state->SmuLastStapmLimitW = 0u;
    state->SmuStapmOpnLimitW = 0u;
    state->SmuPeakGfxTempCentiC = 0u;
    state->SmuLastGfxTempCentiC = 0u;
    state->SmuPeakGfxActivityCenti = 0u;
    state->SmuLastInfraGfxMaxMhz = 0u;
    state->SmuMinInfraGfxMaxMhz = 0u;
    Bc250PhxSmuClockStatsInit(&state->SmuClockStats);
    state->AdapterId = 0ULL;
    state->SmuioSeg1Dw = 0u;
    state->FlushInvEng = 0u;
    state->FlushInvEngAllocated = FALSE;
    state->MaxKernelVramEnd = 0ULL;
    state->OsApertureGartOffset = PHX_OS_APERTURE_OFFSET;
    state->OsApertureBytes = PHX_OS_APERTURE_BYTES;
    state->HwProgrammed = FALSE;
    (void)InterlockedExchange(&state->IrqSeenCount, 0);
    (void)InterlockedExchange(&state->DpcDrainedCount, 0);
    (void)InterlockedExchange(&state->SdmaTrapCount, 0);
    (void)InterlockedExchange(&state->CpEopCount, 0);
    KeClearEvent(&state->CpEopEvent);
    (void)InterlockedExchange64(&state->LastSdmaTrapGen, 0LL);
    (void)InterlockedExchange64(&state->LastIvTimestamp, 0LL);

    GuardLog("phx: live WDDM start begin");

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

    state->DisplayPortsStatus = BC250_ATOM_NOT_FOUND;
    PhoenixReadDisplayPorts(state);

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

    /* Halt any foreign DMCUB instance strictly before VRAM probes or DMUB PSP load. */
    status = PhoenixHaltForeignDmub(state);
    if (!NT_SUCCESS(status)) {
        goto fail;
    }

    /* Load DAL DMUB firmware into driver-owned VRAM BO before UMA probes and WDDM
     * DisplayReservationEnd lock (fail-soft on clean soft error, fail-closed on
     * unhalted DMCUB quarantine, trap, or lost hardware access). */
    status = PhoenixBootDalDmub(state);
    if (!NT_SUCCESS(status)) {
        goto fail;
    }

    /* Read-only SMU 13.0.4 live clock & DPM telemetry (fail-soft: never fails boot). */
    RtlZeroMemory(&scratch->SmuClocks, sizeof(scratch->SmuClocks));
    {
        int smuClkRc = nagi_phx_smu_read_clocks(state->Adapter, &scratch->SmuClocks);
        if (smuClkRc == NAGI_PHX_OK) {
            bootClocks = &scratch->SmuClocks;
            PhoenixRecordSmuClockSample(state, &scratch->SmuClocks, TRUE);
            (void)InterlockedExchange64(&state->SmuLastSampleTicks, (LONGLONG)KeQueryInterruptTime());
        }
        PhoenixLogSmuBootClocks(&scratch->SmuClocks, smuClkRc);
    }

    /* Read-only SMU 13.0.4 DPM clocks + initial metrics table telemetry (fail-soft).
     * Latch SmuTableReady strictly here (before PhoenixFinishLiveWddmStart freezes
     * DisplayReservationEnd) so runtime sampling never lazily allocates VRAM after WDDM start. */
    RtlZeroMemory(&scratch->SmuDpmClocks, sizeof(scratch->SmuDpmClocks));
    RtlZeroMemory(&scratch->SmuMetrics, sizeof(scratch->SmuMetrics));
    {
        int dpmRc = nagi_phx_smu_read_dpm_clocks(state->Adapter, &scratch->SmuDpmClocks);
        int metRc;

        GuardLog("phx: smu dpm_clocks rc=%d min_gfx=%u max_gfx=%u fclk0..3=%u/%u/%u/%u MHz df=%u",
                 dpmRc,
                 scratch->SmuDpmClocks.min_gfxclk_mhz,
                 scratch->SmuDpmClocks.max_gfxclk_mhz,
                 scratch->SmuDpmClocks.fclk_mhz[0],
                 scratch->SmuDpmClocks.fclk_mhz[1],
                 scratch->SmuDpmClocks.fclk_mhz[2],
                 scratch->SmuDpmClocks.fclk_mhz[3],
                 scratch->SmuDpmClocks.num_df_pstates);

        metRc = nagi_phx_smu_read_metrics(state->Adapter, &scratch->SmuMetrics);
        if (metRc == NAGI_PHX_OK) {
            PhoenixRecordSmuMetricsSample(state, &scratch->SmuMetrics, bootClocks, 'B');
        }
        if (dpmRc == NAGI_PHX_OK || metRc == NAGI_PHX_OK) {
            state->SmuTableReady = TRUE;
        }
        if (dpmRc == NAGI_PHX_OK) {
            NagiPhxSmuDpmUnlockResult unlock;
            int unlockRc;
            RtlZeroMemory(&unlock, sizeof(unlock));
            unlockRc = nagi_phx_smu_unlock_auto_dpm(state->Adapter, &unlock);
            GuardLog("phx: smu auto dpm unlock rc=%d mask=0x%X err=%d fclk=%u..%u gfx=%u..%u soc=%u..%u MHz",
                     unlockRc, unlock.unlocked_mask, unlock.first_error,
                     unlock.fclk_min_mhz, unlock.fclk_max_mhz,
                     unlock.gfxclk_min_mhz, unlock.gfxclk_max_mhz,
                     unlock.socclk_min_mhz, unlock.socclk_max_mhz);
        }
        GuardLog("phx: smu metrics boot rc=%d throt=0x%X sock=%u apu=%u mW",
                 metRc,
                 (uint32_t)scratch->SmuMetrics.throttler_status,
                 (uint32_t)scratch->SmuMetrics.current_socket_power_mw,
                 scratch->SmuMetrics.apu_power_mw);
        GuardLog("phx: smu metrics boot stapm=%u/%u W gfx_t=%u.%02u C infra=%u MHz",
                 (uint32_t)scratch->SmuMetrics.stapm_current_limit_w,
                 (uint32_t)scratch->SmuMetrics.stapm_opn_limit_w,
                 (uint32_t)(scratch->SmuMetrics.gfx_temp_centi_c / 100u),
                 (uint32_t)(scratch->SmuMetrics.gfx_temp_centi_c % 100u),
                 (uint32_t)scratch->SmuMetrics.infra_gfx_max_freq_mhz);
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

    status = PhoenixRunGfxComputeSelfTest(state);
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

    status = PhoenixFinishLiveWddmStart(Device, state, scratch);
    if (!NT_SUCCESS(status)) {
        goto fail;
    }
    /* Release boot's STEP_SMU DisallowGfxOff hold (refcount 1 -> 0 -> SMU_MSG_AllowGfxOff)
     * so GC 11.0.1 enters autonomous hardware GFXOFF at idle instead of draining STAPM.
     * Open hysteresis rundown before acquiring StablePowerMutex (strict DAG, zero nesting). */
    {
        int gfxOffRc;
        PhoenixGfxOffHysteresisOpen(state);
        (void)KeWaitForSingleObject(&state->StablePowerMutex, Executive, KernelMode, FALSE, NULL);
        gfxOffRc = nagi_phx_gfx_off_control(state->Adapter, true);
        if (gfxOffRc == NAGI_PHX_OK) {
            state->RuntimeGfxOffAllowed = TRUE;
        }
        KeReleaseMutex(&state->StablePowerMutex, FALSE);
        if (gfxOffRc != NAGI_PHX_OK) {
            PhoenixGfxOffHysteresisFlushAndRelease(state, FALSE);
        }
        GuardLog("phx: runtime gfxoff enabled rc=%d hyst_wi=%u",
                 gfxOffRc, (ULONG)(state->GfxOffHysteresisWorkItem != NULL ? 1u : 0u));
    }
    ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
    return STATUS_SUCCESS;

fail:
    ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
    if (state->Adapter != NULL) {
        (void)PhoenixKmdStop(Device);
    } else {
        PhoenixSetPhase(state, PHOENIX_PHASE_FAILED);
        PhoenixHostDrainWork(state);
        if (state->DisplayRom.Storage) {
            AtomFirmwareRelease(&state->DisplayRom);
        }
        PhoenixHostReleaseTrackedBos(state, TRUE);
        RtlZeroMemory(&state->GfxTestIbBo, sizeof(state->GfxTestIbBo));
        PhoenixUnmapBars(Device, state);
    }
    return status;
}

static __declspec(noinline) void
PhoenixResetNodeBridge(_Inout_ PHOENIX_KMD_STATE *State, UINT NodeOrdinal);

/* Give back the invalidation engines of both hubs. The paging worker must be stopped before this call. */
static void PhoenixFreeFlushEngines(_Inout_ PHOENIX_KMD_STATE *State)
{
    if (State->Adapter == NULL) {
        return;
    }
    if (State->FlushInvEngAllocated) {
        (void)nagi_phx_addr_free_vm_inv_eng(State->Adapter, NAGI_PHX_HUB_GFX0, State->FlushInvEng);
        State->FlushInvEngAllocated = FALSE;
        State->FlushInvEng = 0u;
    }
    if (State->MmhubFlushInvEngAllocated) {
        (void)nagi_phx_addr_free_vm_inv_eng(State->Adapter, NAGI_PHX_HUB_MM0, State->MmhubFlushInvEng);
        State->MmhubFlushInvEngAllocated = FALSE;
        State->MmhubFlushInvEng = 0u;
    }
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
    PhoenixKmdSensorsStop(Device);
    PhoenixPanelQueueDrain(state);
    PhoenixDcn314HpdClose(Device);
    phase = PhoenixGetPhase(state);
    switch (phase) {
    case PHOENIX_PHASE_STOPPING:
        return STATUS_SUCCESS;
    case PHOENIX_PHASE_STOPPED:
        if (state->Adapter == NULL &&
            state->Bar5Regs == NULL &&
            state->Bar2Doorbell == NULL &&
            Device->PhoenixCaps == NULL &&
            state->DeferredPagingBoCount == 0u)
        {
            return STATUS_SUCCESS;
        }
        break;
    case PHOENIX_PHASE_IDLE:
    case PHOENIX_PHASE_CAPTURED:
    case PHOENIX_PHASE_STARTED:
    case PHOENIX_PHASE_FAILED:
    default:
        break;
    }

    gpuHaltOk = TRUE;

    /* Transition out of STARTED before tearing down LiveWddmActive or calling
     * nagi_phx_order_stop so ISR/DPC stop touching state->Adapter and stop self-requeueing,
     * while keeping Phase != STOPPED so PhxOpAllowMmio still permits order_stop teardown
     * MMIO writes. Flush DPCs twice: pass 1 drains any DPC that entered before the phase
     * change (and may have called DxgkCbQueueDpc), pass 2 drains that re-queued DPC. */
    PhoenixSetPhase(state, PHOENIX_PHASE_STOPPING);
    KeFlushQueuedDpcs();
    KeFlushQueuedDpcs();

    (void)KeWaitForSingleObject(&state->VcnPowerMutex, Executive, KernelMode, FALSE, NULL);
    state->LiveWddmActive = FALSE;
    state->VcnLive = FALSE;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    state->VcnContextRefCount = 0u;
#endif
    KeReleaseMutex(&state->VcnPowerMutex, FALSE);
    state->Dcn314.DmubReady = FALSE;
    state->TdrResetPendingRestart = FALSE;
    state->RuntimeGfxOffAllowed = FALSE;

    /* Drain GFXOFF hysteresis timer/DPC/workitem before stopping SMU/HW or destroying Adapter.
     * ReleaseHold=FALSE avoids a redundant AllowGfxOff right before order_stop tears down GC. */
    PhoenixGfxOffHysteresisFlushAndRelease(state, FALSE);

    /* Drain any in-flight PASSIVE-level SMU clock sampler and SetStablePowerState calls
     * before resetting StablePowerActive, reading telemetry, stopping SMU/HW, or destroying Adapter. */
    if (state->SmuSampleRundownActive) {
        ExWaitForRundownProtectionRelease(&state->SmuSampleRundown);
        state->SmuSampleRundownActive = FALSE;
    }
    (void)InterlockedExchange(&state->SmuSampleWorkQueued, 0L);
    (void)InterlockedExchange(&state->StablePowerActive, 0L);

    GuardLog("phx: gfxoff hysteresis acq=%u fast=%u rel=%u rearm=%u",
             state->GfxOffHyst.Acquires, state->GfxOffHyst.FastHits,
             state->GfxOffHyst.Releases, state->GfxOffHyst.Rearms);

    PhoenixFreeFlushEngines(state);

    if (state->Adapter != NULL && state->HwProgrammed) {
        PhoenixKmdSampleSmuClocksThrottled(state, TRUE);
        PhoenixLogSmuStop(state);
        if (state->SmuWorkload3dActive) {
            (void)nagi_phx_smu_set_workload_3d(state->Adapter, false);
            state->SmuWorkload3dActive = FALSE;
        }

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
            PhoenixDcn314MarkAccessLost(Device);
        }
    }

    /* Disable ISR/DPC dispatch and flush any in-flight DPCs before tearing down adapter/mappings. */
    PhoenixSetPhase(state, PHOENIX_PHASE_STOPPED);
    KeFlushQueuedDpcs();
    PhoenixHostDrainWork(state);

    if (state->Adapter != NULL) {
        nagi_phx_adapter_destroy(state->Adapter);
        state->Adapter = NULL;
    }
    if (state->DisplayRom.Storage) {
        AtomFirmwareRelease(&state->DisplayRom);
    }

    if (Device->GpuStopUnconfirmed) {
        gpuHaltOk = FALSE;
    }
    if (gpuHaltOk) {
        PhoenixResetNodeBridge(state, BC250_PHX_NODE_GFX);
        PhoenixResetNodeBridge(state, BC250_PHX_NODE_COMPUTE);
        PhoenixResetNodeBridge(state, BC250_PHX_NODE_VCN);
        PhoenixKmdDrainDeferredPagingBos(state);
        if (state->GfxTestIbBo.handle != NULL) {
            PhoenixHostFreeDmaBo(state, &state->GfxTestIbBo);
        }
    }
    RtlZeroMemory(&state->GfxTestIbBo, sizeof(state->GfxTestIbBo));
    PhoenixHostReleaseTrackedBos(state, gpuHaltOk);
    PhoenixUnmapBars(Device, state);
    if (Device->PhoenixCaps != NULL) {
        ExFreePoolWithTag(Device->PhoenixCaps, BC250_TAG);
        Device->PhoenixCaps = NULL;
    }
    Device->VramEnabled = FALSE;
    Device->VramWriteEnabled = FALSE;
    Device->GpuCounterFreqKhz = 0u;
    RtlZeroMemory(&Device->ClockTsc, sizeof(Device->ClockTsc));
    RtlZeroMemory(&Device->WddmAperture, sizeof(Device->WddmAperture));
    state->SmuioSeg1Dw = 0u;
    state->OsApertureGartOffset = 0ULL;
    state->OsApertureBytes = 0ULL;
    state->MaxKernelVramEnd = 0ULL;
    state->HwProgrammed = FALSE;
    return STATUS_SUCCESS;
}

void PhoenixKmdDeferPagingBo(_Inout_ PHOENIX_KMD_STATE *State,
                             _In_ const NagiPhxDmaBo *Bo)
{
    KIRQL oldIrql;
    BOOLEAN stored = FALSE;

    if (State == NULL || Bo == NULL || Bo->handle == NULL) {
        return;
    }
    KeAcquireSpinLock(&State->BoLock, &oldIrql);
    if (State->DeferredPagingBoCount < (ULONG)RTL_NUMBER_OF(State->DeferredPagingBos)) {
        State->DeferredPagingBos[State->DeferredPagingBoCount++] = *Bo;
        stored = TRUE;
    }
    KeReleaseSpinLock(&State->BoLock, oldIrql);

    if (!stored) {
        GuardLog("phx: deferred paging BO array full (%u), leaving BO in ledger",
                 (ULONG)RTL_NUMBER_OF(State->DeferredPagingBos));
    }
}

void PhoenixKmdDrainDeferredPagingBos(_Inout_ PHOENIX_KMD_STATE *State)
{
    ULONG drained = 0u;

    if (State == NULL) {
        return;
    }
    for (;;) {
        NagiPhxDmaBo bo;
        KIRQL oldIrql;
        BOOLEAN haveBo = FALSE;

        RtlZeroMemory(&bo, sizeof(bo));
        KeAcquireSpinLock(&State->BoLock, &oldIrql);
        if (State->DeferredPagingBoCount > 0u) {
            State->DeferredPagingBoCount--;
            bo = State->DeferredPagingBos[State->DeferredPagingBoCount];
            RtlZeroMemory(&State->DeferredPagingBos[State->DeferredPagingBoCount], sizeof(bo));
            haveBo = TRUE;
        }
        KeReleaseSpinLock(&State->BoLock, oldIrql);

        if (!haveBo) {
            break;
        }
        if (bo.handle != NULL) {
            PhoenixHostFreeDmaBo(State, &bo);
            drained++;
        }
    }
    if (drained > 0u) {
        GuardLog("phx: drained %u deferred paging BO(s)", drained);
    }
}

void PhoenixKmdRemove(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *state;

    if (Device == NULL || Device->PhoenixKmd == NULL) {
        return;
    }
    /* Block new NoAdapterSynchronization readers (Escape 41) and drain any in-flight
     * reader BEFORE stopping, clearing Device->PhoenixKmd, and freeing state/workitem. */
    ExWaitForRundownProtectionRelease(&Device->PhoenixKmdRundown);
    /* Defense-in-depth: stop paging worker/VMID state and unwind DCN 3.1.4
     * before PhoenixKmdStop unmaps BAR5. */
    PhoenixPagingStop(Device);
    PhoenixDcn314HpdClose(Device);
    (void)PhoenixDcn314Stop(Device);
    state = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    (void)PhoenixKmdStop(Device);
    PhoenixPanelQueueFree(state);
    PhoenixGfxOffHysteresisFree(state);
    (void)InterlockedExchangePointer(&Device->PhoenixKmd, NULL);
    if (state->SmuSampleWorkItem != NULL) {
        IoFreeWorkItem(state->SmuSampleWorkItem);
        state->SmuSampleWorkItem = NULL;
    }
    ExFreePoolWithTag(state, PHOENIX_KMD_TAG);
}

BOOLEAN PhoenixKmdInterrupt(_Inout_ BC250_DEVICE *Device, ULONG MessageNumber)
{
    PHOENIX_KMD_STATE *state;
    BOOLEAN vsync;

    UNREFERENCED_PARAMETER(MessageNumber);
    if (Device == NULL || Device->PhoenixKmd == NULL) {
        return FALSE;
    }
    state = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    if (PhoenixGetPhase(state) != PHOENIX_PHASE_STARTED || state->Adapter == NULL) {
        return FALSE;
    }
    /* M6a: single-owner DIRQL VSync ack on OTG0_OTG_GLOBAL_SYNC_STATUS (0x1B89).
     * Never double-acked from IH 6.0 DCN client 0x04 / src 0x57. */
    vsync = PhoenixDcn314VsyncInterrupt(Device);
    (void)InterlockedIncrement(&state->IrqSeenCount);
    if (!vsync) {
        (void)Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
    }
    return TRUE;
}

void PhoenixKmdDpc(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *state;
    NagiPhxIrqDrainStats totalStats;
    KIRQL oldIrql;
    BOOLEAN signalEvent;
    BOOLEAN liveWddm;
    BOOLEAN anyOk;
    BOOLEAN moreRemaining;
    ULONG retireMask;
    ULONG passes;

    if (Device == NULL || Device->PhoenixKmd == NULL) {
        return;
    }
    state = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    if (PhoenixGetPhase(state) != PHOENIX_PHASE_STARTED || state->Adapter == NULL) {
        return;
    }

    liveWddm = state->LiveWddmActive;
    RtlZeroMemory(&totalStats, sizeof(totalStats));
    signalEvent = FALSE;
    anyOk = FALSE;
    moreRemaining = FALSE;
    retireMask = 0u;

    /* Drain up to 4 bursts of 64 IH entries per DPC so high-rate completion traffic
     * never stalls behind a single 64-entry slice. If the 4th pass is still full,
     * re-queue our DPC at the end so no EOP or SDMA_TRAP vector is stranded. */
    for (passes = 0u; passes < 4u; passes++) {
        NagiPhxIrqDrainStats passStats;
        int passRc;

        RtlZeroMemory(&passStats, sizeof(passStats));
        KeAcquireSpinLock(&state->IhDrainLock, &oldIrql);
        passRc = nagi_phx_irq_drain_dpc(state->Adapter, 64u, &passStats);
        if (passRc == NAGI_PHX_OK) {
            anyOk = TRUE;
            if (passStats.drained > 0u) {
                (void)InterlockedExchangeAdd(&state->DpcDrainedCount, (LONG)passStats.drained);
            }
            if (passStats.last_sdma_trap_ts != 0ULL) {
                PhoenixUpdateLastIvTs(state, passStats.last_sdma_trap_ts);
            }
            if (passStats.sdma_trap_recorded > 0u) {
                (void)InterlockedExchange64(&state->LastSdmaTrapGen, (LONG64)passStats.last_sdma_trap_gen);
                (void)InterlockedExchangeAdd(&state->SdmaTrapCount, (LONG)passStats.sdma_trap_recorded);
            }
            if (passStats.sdma_trap_recorded > 0u || passStats.sdma_trap_rejected > 0u) {
                signalEvent = TRUE;
            }
        }
        KeReleaseSpinLock(&state->IhDrainLock, oldIrql);

        if (passRc != NAGI_PHX_OK) {
            moreRemaining = FALSE;
            break;
        }

        totalStats.drained += passStats.drained;
        totalStats.cp_eop_count += passStats.cp_eop_count;
        totalStats.cp_fault_count += passStats.cp_fault_count;
        totalStats.sdma_trap_count += passStats.sdma_trap_count;
        totalStats.sdma_fence_count += passStats.sdma_fence_count;
        totalStats.vcn_unified_count += passStats.vcn_unified_count;
        totalStats.dcn_hpd_long_mask |= passStats.dcn_hpd_long_mask;
        totalStats.dcn_hpd_rx_mask |= passStats.dcn_hpd_rx_mask;
        totalStats.gfxhub_vm_fault_count += passStats.gfxhub_vm_fault_count;
        totalStats.mmhub_vm_fault_count += passStats.mmhub_vm_fault_count;
        totalStats.df_fault_count += passStats.df_fault_count;
        totalStats.unhandled_count += passStats.unhandled_count;
        totalStats.sdma_trap_recorded += passStats.sdma_trap_recorded;
        totalStats.sdma_trap_rejected += passStats.sdma_trap_rejected;
        if (passStats.last_sdma_trap_gen != 0ULL) {
            totalStats.last_sdma_trap_gen = passStats.last_sdma_trap_gen;
        }
        if (passStats.last_sdma_trap_ts != 0ULL) {
            totalStats.last_sdma_trap_ts = passStats.last_sdma_trap_ts;
        }

        moreRemaining = (passStats.drained == 64u) ? TRUE : FALSE;
        if (!moreRemaining) {
            break;
        }
    }

    if (anyOk && totalStats.cp_eop_count > 0u) {
        (void)InterlockedExchangeAdd(&state->CpEopCount, (LONG)totalStats.cp_eop_count);
        (void)KeSetEvent(&state->CpEopEvent, IO_NO_INCREMENT, FALSE);
    }
    if (anyOk && (totalStats.dcn_hpd_long_mask != 0u || totalStats.dcn_hpd_rx_mask != 0u)) {
        PhoenixDcn314QueueHpdWork(Device, totalStats.dcn_hpd_long_mask, totalStats.dcn_hpd_rx_mask);
    }

    if (!liveWddm) {
        if (signalEvent) {
            (void)KeSetEvent(&state->SdmaTrapEvent, IO_NO_INCREMENT, FALSE);
        }
        if (moreRemaining &&
            PhoenixGetPhase(state) == PHOENIX_PHASE_STARTED &&
            Device->Dxgk.DxgkCbQueueDpc != NULL)
        {
            (void)Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
        }
        return;
    }

    /* Live WDDM 2.9 completion routing: sample hardware writebacks and drain NodeBridges
     * under BridgeLock, then notify WDDM completions and wake submitters OUTSIDE all locks. */
    if (signalEvent || (anyOk && (totalStats.sdma_trap_count > 0u || totalStats.sdma_fence_count > 0u))) {
        retireMask |= PHOENIX_RETIRE_SDMA;
    }
    if (anyOk && totalStats.cp_eop_count > 0u) {
        retireMask |= (PHOENIX_RETIRE_GFX | PHOENIX_RETIRE_COMPUTE);
    }
    if (anyOk && totalStats.vcn_unified_count > 0u) {
        retireMask |= PHOENIX_RETIRE_VCN;
    }

    {
        BC250_PHX_COMPLETION_EVENT evBuf[32];
        BC250_PHX_QUEUE_BRIDGE *bridges[BC250_PHX_IRQ_QUEUE_COUNT];
        uint64_t epochs[BC250_PHX_IRQ_QUEUE_COUNT];
        BC250_PHX_QUEUE_FENCE_SNAPSHOT snap;
        BC250_PHX_IRQ_DPC_RESULT dpcRes;
        uint32_t q;
        uint32_t i;
        uint32_t moreMask;
        ULONG drainIter;
        int procRc;

        RtlZeroMemory(&snap, sizeof(snap));
        RtlZeroMemory(&dpcRes, sizeof(dpcRes));

        KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
        bridges[0] = state->BridgeResetFrozen[0] ? NULL : &state->NodeBridges[0];
        bridges[1] = state->BridgeResetFrozen[1] ? NULL : &state->NodeBridges[1];
        bridges[2] = state->BridgeResetFrozen[2] ? NULL : &state->NodeBridges[2];
        bridges[3] = (state->VcnLive && !state->BridgeResetFrozen[3]) ? &state->NodeBridges[3] : NULL;
        epochs[0] = state->NodeBridges[0].ResetEpoch;
        epochs[1] = state->NodeBridges[1].ResetEpoch;
        epochs[2] = state->NodeBridges[2].ResetEpoch;
        epochs[3] = state->NodeBridges[3].ResetEpoch;
        for (q = 0u; q < BC250_PHX_IRQ_QUEUE_COUNT; q++) {
            uint32_t compSeq = 0u;
            uint32_t subSeq = 0u;
            if (q == NAGI_PHX_QUEUE_VCN && !state->VcnLive) {
                continue;
            }
            if (nagi_phx_queue_read_fence(state->Adapter, q, &compSeq, &subSeq) == NAGI_PHX_OK) {
                snap.ValidMask |= (1u << q);
                snap.CompletedSeq[q] = compSeq;
                snap.SubmittedSeq[q] = subSeq;
            }
        }
        procRc = Bc250PhxIrqProcessDpc(state->AdapterId,
                                       epochs,
                                       bridges,
                                       anyOk ? &totalStats : NULL,
                                       &snap,
                                       evBuf,
                                       (uint32_t)RTL_NUMBER_OF(evBuf),
                                       &dpcRes);
        if (procRc == BC250_PHX_IRQ_OK) {
            uint32_t nodeIdx;
            uint32_t nodeCount = state->VcnLive ? 4u : 3u;
            if (dpcRes.EventCount > 0u) {
                for (i = 0u; i < dpcRes.EventCount; i++) {
                    if (evBuf[i].NodeId == BC250_PHX_NODE_PAGING) {
                        (void)VidMmBumpPteGen(Device);
                        break;
                    }
                }
                PhoenixBridgeHoldCompletionsLocked(state, evBuf, dpcRes.EventCount);
            }
            for (nodeIdx = 0u; nodeIdx < nodeCount; nodeIdx++) {
                if (!state->BridgeResetFrozen[nodeIdx] &&
                    state->NodeBridges[nodeIdx].DeferredValid != 0 &&
                    state->NodeBridges[nodeIdx].Pending.Count == 0u &&
                    state->NodeBridges[nodeIdx].ReservedCount == 0u)
                {
                    uint32_t qType = 0u;
                    if (Bc250PhxWddmNodeToQueueType(nodeIdx, &qType) == BC250_PHX_SUBIB_OK) {
                        dpcRes.MoreDataQueueMask |= (1u << qType);
                    }
                }
            }
        }
        KeReleaseSpinLock(&state->BridgeLock, oldIrql);

        if (procRc == BC250_PHX_IRQ_OK) {
            if (dpcRes.FaultMask != 0u || dpcRes.SequenceDesyncMask != 0u) {
                ULONG faultNodeMask = 0u;
                uint32_t knownFaultBits =
                    BC250_PHX_IRQ_FAULT_CP |
                    BC250_PHX_IRQ_FAULT_GFXHUB_VM |
                    BC250_PHX_IRQ_FAULT_MMHUB_VM |
                    BC250_PHX_IRQ_FAULT_DF;

                if ((dpcRes.FaultMask & (BC250_PHX_IRQ_FAULT_CP | BC250_PHX_IRQ_FAULT_GFXHUB_VM)) != 0u) {
                    faultNodeMask |= (1u << BC250_PHX_NODE_GFX) | (1u << BC250_PHX_NODE_COMPUTE);
                }
                if ((dpcRes.FaultMask & (BC250_PHX_IRQ_FAULT_MMHUB_VM | BC250_PHX_IRQ_FAULT_DF)) != 0u) {
                    faultNodeMask |= (1u << BC250_PHX_NODE_GFX) |
                                     (1u << BC250_PHX_NODE_PAGING) |
                                     (1u << BC250_PHX_NODE_COMPUTE) |
                                     (state->VcnLive ? (1u << BC250_PHX_NODE_VCN) : 0u);
                }
                if ((dpcRes.FaultMask & ~knownFaultBits) != 0u) {
                    faultNodeMask |= state->VcnLive ? 0xFu : 0x7u;
                }
                if ((dpcRes.SequenceDesyncMask & (1u << NAGI_PHX_QUEUE_GFX)) != 0u) {
                    faultNodeMask |= (1u << BC250_PHX_NODE_GFX);
                }
                if ((dpcRes.SequenceDesyncMask & (1u << NAGI_PHX_QUEUE_SDMA)) != 0u) {
                    faultNodeMask |= (1u << BC250_PHX_NODE_PAGING);
                }
                if ((dpcRes.SequenceDesyncMask & (1u << NAGI_PHX_QUEUE_COMPUTE)) != 0u) {
                    faultNodeMask |= (1u << BC250_PHX_NODE_COMPUTE);
                }
                if (state->VcnLive && (dpcRes.SequenceDesyncMask & (1u << NAGI_PHX_QUEUE_VCN)) != 0u) {
                    faultNodeMask |= (1u << BC250_PHX_NODE_VCN);
                }
                GuardLog("phx: dpc fault=0x%X desync=0x%X nodes=0x%X",
                         dpcRes.FaultMask, dpcRes.SequenceDesyncMask, faultNodeMask);
                if (faultNodeMask != 0u) {
                    WddmReportPhoenixNodeFault(Device, faultNodeMask, "phoenix-ih-fault");
                }
            }
            for (i = 0u; i < dpcRes.EventCount; i++) {
                HipJournalComplete(evBuf[i].HipJournalId);
                WddmRecordPhoenixCompletion(Device,
                                            evBuf[i].NodeId,
                                            evBuf[i].SubmissionFenceId,
                                            FALSE);
                GfxRetireSignal(Device);
                if (evBuf[i].NodeId == BC250_PHX_NODE_GFX) {
                    retireMask |= PHOENIX_RETIRE_GFX;
                } else if (evBuf[i].NodeId == BC250_PHX_NODE_PAGING) {
                    retireMask |= PHOENIX_RETIRE_SDMA;
                } else if (evBuf[i].NodeId == BC250_PHX_NODE_COMPUTE) {
                    retireMask |= PHOENIX_RETIRE_COMPUTE;
                } else if (evBuf[i].NodeId == BC250_PHX_NODE_VCN) {
                    retireMask |= PHOENIX_RETIRE_VCN;
                }
            }
            if (dpcRes.EventCount > 0u) {
                PhoenixBridgeReleaseCompletions(Device, state, evBuf, dpcRes.EventCount);
            }

            moreMask = dpcRes.MoreDataQueueMask;
            for (drainIter = 0u; moreMask != 0u && drainIter < 16u; drainIter++) {
                uint32_t moreCount = 0u;
                uint32_t nextMoreMask = 0u;
                int drainRc;

                KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
                bridges[0] = state->BridgeResetFrozen[0] ? NULL : &state->NodeBridges[0];
                bridges[1] = state->BridgeResetFrozen[1] ? NULL : &state->NodeBridges[1];
                bridges[2] = state->BridgeResetFrozen[2] ? NULL : &state->NodeBridges[2];
                bridges[3] = (state->VcnLive && !state->BridgeResetFrozen[3]) ? &state->NodeBridges[3] : NULL;
                drainRc = Bc250PhxIrqDrainPending(bridges,
                                                  evBuf,
                                                  (uint32_t)RTL_NUMBER_OF(evBuf),
                                                  &moreCount,
                                                  &nextMoreMask);
                if (drainRc == BC250_PHX_IRQ_OK && moreCount > 0u) {
                    for (i = 0u; i < moreCount; i++) {
                        if (evBuf[i].NodeId == BC250_PHX_NODE_PAGING) {
                            (void)VidMmBumpPteGen(Device);
                            break;
                        }
                    }
                    PhoenixBridgeHoldCompletionsLocked(state, evBuf, moreCount);
                }
                KeReleaseSpinLock(&state->BridgeLock, oldIrql);

                if (drainRc != BC250_PHX_IRQ_OK) {
                    break;
                }
                for (i = 0u; i < moreCount; i++) {
                    HipJournalComplete(evBuf[i].HipJournalId);
                    WddmRecordPhoenixCompletion(Device,
                                                evBuf[i].NodeId,
                                                evBuf[i].SubmissionFenceId,
                                                FALSE);
                    GfxRetireSignal(Device);
                    if (evBuf[i].NodeId == BC250_PHX_NODE_GFX) {
                        retireMask |= PHOENIX_RETIRE_GFX;
                    } else if (evBuf[i].NodeId == BC250_PHX_NODE_PAGING) {
                        retireMask |= PHOENIX_RETIRE_SDMA;
                    } else if (evBuf[i].NodeId == BC250_PHX_NODE_COMPUTE) {
                        retireMask |= PHOENIX_RETIRE_COMPUTE;
                    } else if (evBuf[i].NodeId == BC250_PHX_NODE_VCN) {
                        retireMask |= PHOENIX_RETIRE_VCN;
                    }
                }
                if (moreCount > 0u) {
                    PhoenixBridgeReleaseCompletions(Device, state, evBuf, moreCount);
                }
                moreMask = nextMoreMask;
            }
        }
    }

    if (retireMask != 0u) {
        PhoenixPagingSignalRetire(state, retireMask);
    }

    if (moreRemaining &&
        PhoenixGetPhase(state) == PHOENIX_PHASE_STARTED &&
        state->LiveWddmActive &&
        !PhoenixPagingIsStopping(state) &&
        Device->Dxgk.DxgkCbQueueDpc != NULL)
    {
        (void)Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
    }
}

static __declspec(noinline) void
PhoenixResetNodeBridge(_Inout_ PHOENIX_KMD_STATE *State, UINT NodeOrdinal)
{
    BC250_PHX_COMPLETION_EVENT compBatch[8];
    BC250_PHX_RESUBMIT_ITEM resubBatch[8];
    UINT i;
    ULONG iter;
    KIRQL oldIrql;

    for (iter = 0u; iter < 16u; iter++) {
        unsigned int compCount = 0u;
        unsigned int resubCount = 0u;
        BC250_PHX_BRIDGE_STATUS bst;

        KeAcquireSpinLock(&State->BridgeLock, &oldIrql);
        bst = Bc250PhxBridgeResetEpoch(&State->NodeBridges[NodeOrdinal],
                                       0u,
                                       compBatch,
                                       (unsigned int)RTL_NUMBER_OF(compBatch),
                                       &compCount,
                                       resubBatch,
                                       (unsigned int)RTL_NUMBER_OF(resubBatch),
                                       &resubCount);
        State->UnreportedCompletions[NodeOrdinal] = 0u;
        KeReleaseSpinLock(&State->BridgeLock, oldIrql);

        for (i = 0; i < compCount; ++i)
            HipJournalComplete(compBatch[i].HipJournalId);
        for (i = 0; i < resubCount; ++i)
            HipJournalReset(resubBatch[i].HipJournalId, FALSE);
        if (bst != BC250_PHX_BRIDGE_MORE_DATA) {
            break;
        }
    }
    PhoenixHipResolve(&State->HipRecovery[NodeOrdinal], FALSE);
    if (NodeOrdinal == BC250_PHX_NODE_COMPUTE)
        HipJournalDiscardReplays(State->Device);
    KeAcquireSpinLock(&State->BridgeLock, &oldIrql);
    State->HipRecovery[NodeOrdinal].HeldVmid = 0u;
    State->BridgeResetFrozen[NodeOrdinal] = FALSE;
    KeReleaseSpinLock(&State->BridgeLock, oldIrql);
}

BOOLEAN PhoenixWddmResetFromTimeout(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *state;
    NagiPhxStatus st;
    NagiPhxAcquireJournal jr;
    int mode2Rc;
    int stopRc;
    int statusRc;
    int journalRc;
    int confirmRc;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return FALSE;
    }
    if (Device == NULL || Device->PhoenixKmd == NULL) {
        return FALSE;
    }
    state = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    if (!PhoenixKmdIsLiveWddm(Device) || state->Adapter == NULL) {
        return FALSE;
    }

    PhoenixKmdSensorsStop(Device);
    PhoenixPanelQueueDrain(state);
    PhoenixDcn314HpdClose(Device);
    /* A plane accepted before reset no longer proves scanout readiness. */
    (void)InterlockedCompareExchange(&Device->CommitBlankPending, 1L, 2L);
    PhoenixPagingLogHangDiag(Device, BC250_PHX_NODE_GFX, "tdr-reset");
    PhoenixPagingLogHangDiag(Device, BC250_PHX_NODE_PAGING, "tdr-reset");
    PhoenixPagingLogHangDiag(Device, BC250_PHX_NODE_COMPUTE, "tdr-reset");
    if (state->VcnLive) {
        PhoenixPagingLogHangDiag(Device, BC250_PHX_NODE_VCN, "tdr-reset");
    }

    PhoenixPagingStop(Device);

    PhoenixSetPhase(state, PHOENIX_PHASE_STOPPING);
    KeFlushQueuedDpcs();
    KeFlushQueuedDpcs();
    (void)KeWaitForSingleObject(&state->VcnPowerMutex, Executive, KernelMode, FALSE, NULL);
    state->LiveWddmActive = FALSE;
    KeReleaseMutex(&state->VcnPowerMutex, FALSE);
    state->Dcn314.DmubReady = FALSE;
    state->TdrResetPendingRestart = FALSE;
    state->RuntimeGfxOffAllowed = FALSE;
    state->SmuWorkload3dActive = FALSE;
    state->SmuTableReady = FALSE;

    PhoenixGfxOffHysteresisFlushAndRelease(state, FALSE);

    if (state->SmuSampleRundownActive) {
        ExWaitForRundownProtectionRelease(&state->SmuSampleRundown);
        state->SmuSampleRundownActive = FALSE;
    }
    (void)InterlockedExchange(&state->SmuSampleWorkQueued, 0L);
    (void)InterlockedExchange(&state->StablePowerActive, 0L);

    PhoenixFreeFlushEngines(state);

    mode2Rc = nagi_phx_order_mode2_reset(state->Adapter);
    GuardLog("phx: ResetFromTimeout mode2_reset rc=%d", mode2Rc);

    stopRc = nagi_phx_order_stop(state->Adapter);

    RtlZeroMemory(&st, sizeof(st));
    RtlZeroMemory(&jr, sizeof(jr));
    statusRc = nagi_phx_get_status(state->Adapter, &st);
    journalRc = nagi_phx_get_journal(state->Adapter, &jr);

    if (statusRc == NAGI_PHX_OK &&
        journalRc == NAGI_PHX_OK &&
        stopRc == NAGI_PHX_OK &&
        !st.trapped &&
        !st.same_boot_rebind_forbidden &&
        jr.unwind_failed_mask == 0u)
    {
        confirmRc = nagi_phx_confirm_gpu_halt(state->Adapter);
    } else {
        confirmRc = NAGI_PHX_ERR_IO;
    }

    if (confirmRc == NAGI_PHX_OK) {
        WddmTdrPreserveDisplayState(Device);
        PhoenixKmdDrainDeferredPagingBos(state);
        PhoenixResetNodeBridge(state, BC250_PHX_NODE_GFX);
        PhoenixResetNodeBridge(state, BC250_PHX_NODE_PAGING);
        PhoenixResetNodeBridge(state, BC250_PHX_NODE_COMPUTE);
        if (state->VcnLive) {
            PhoenixResetNodeBridge(state, BC250_PHX_NODE_VCN);
        }
        state->HwProgrammed = FALSE;
        PhoenixSetPhase(state, PHOENIX_PHASE_STOPPED);
        state->TdrResetPendingRestart = TRUE;
        GuardLog("phx: ResetFromTimeout halted GPU cleanly (mode2=%d stop=%d halt=0)",
                 mode2Rc, stopRc);
        return TRUE;
    }

    Device->GpuStopUnconfirmed = TRUE;
    PhoenixDcn314MarkAccessLost(Device);
    state->HwProgrammed = FALSE;
    PhoenixSetPhase(state, PHOENIX_PHASE_FAILED);
    GuardLog("phx: ResetFromTimeout could NOT confirm GPU halt (mode2=%d stop=%d confirm=%d trap=%u rebind=%u unwf=0x%X)",
             mode2Rc, stopRc, confirmRc,
             (ULONG)(st.trapped ? 1u : 0u),
             (ULONG)(st.same_boot_rebind_forbidden ? 1u : 0u),
             jr.unwind_failed_mask);
    return FALSE;
}

static BOOLEAN
PhoenixWddmRestartDcn(_Inout_ BC250_DEVICE *Device,
                      _Inout_ PHOENIX_KMD_STATE *State)
{
    BOOLEAN hpdReporting;
    KIRQL irql;

    if (!PhoenixDcn314IsActive(Device)) {
        return TRUE;
    }
    (void)InterlockedCompareExchange(&Device->CommitBlankPending, 1L, 2L);
    if (!PhoenixPanelQueueOpen(State)) {
        return FALSE;
    }
    if (!NT_SUCCESS(PhoenixDcn314HpdOpen(Device))) {
        PhoenixPanelQueueDrain(State);
        return FALSE;
    }
    KeAcquireSpinLock(&Device->ConnectionChange.Lock, &irql);
    hpdReporting = Device->ConnectionChange.Reporting;
    KeReleaseSpinLock(&Device->ConnectionChange.Lock, irql);
    if (hpdReporting) {
        PhoenixDcn314SetExternalHpdIrq(Device, TRUE);
    }
    return TRUE;
}

BOOLEAN PhoenixWddmRestartFromTimeout(_Inout_ BC250_DEVICE *Device)
{
    static const uint32_t kNodeToQueue[BC250_PHX_IRQ_QUEUE_COUNT] = {
        NAGI_PHX_QUEUE_GFX,
        NAGI_PHX_QUEUE_SDMA,
        NAGI_PHX_QUEUE_COMPUTE,
        NAGI_PHX_QUEUE_VCN
    };
    PHOENIX_KMD_STATE *state;
    NagiPhxStatus st;
    uint32_t flushEng = 0u;
    uint32_t nodeCount;
    uint32_t node;
    KIRQL oldIrql;
    NTSTATUS pgStatus;
    int rc;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return FALSE;
    }
    if (Device == NULL || Device->PhoenixKmd == NULL) {
        return FALSE;
    }
    state = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    if (state->Adapter == NULL || !state->TdrResetPendingRestart) {
        return FALSE;
    }
    state->TdrResetPendingRestart = FALSE;

    RtlZeroMemory(&st, sizeof(st));
    rc = nagi_phx_get_status(state->Adapter, &st);
    if (rc != NAGI_PHX_OK || st.same_boot_rebind_forbidden) {
        GuardLog("phx: RestartFromTimeout refused (rc=%d rebind=%u)",
                 rc, (ULONG)(st.same_boot_rebind_forbidden ? 1u : 0u));
        return FALSE;
    }

    state->HwProgrammed = TRUE;
    PhoenixSetPhase(state, PHOENIX_PHASE_STARTED);

    rc = nagi_phx_order_start(state->Adapter);
    if (rc != NAGI_PHX_OK) {
        goto fail;
    }

    if (state->MaxKernelVramEnd > Device->DisplayReservationEnd) {
        GuardLog("phx: RestartFromTimeout kernel vram end 0x%llX > display reservation 0x%llX, refusing",
                 state->MaxKernelVramEnd, Device->DisplayReservationEnd);
        rc = NAGI_PHX_ERR_NOMEM;
        goto fail;
    }

    /* Resume DAL DMUB using the already-resident VRAM BO and cached firmware image
     * (zero VRAM allocation, zero disk I/O; skip cleanly if boot soft-failed). */
    state->Dcn314.DmubReady = FALSE;
    if (nagi_phx_dmub_has_resident_bo(state->Adapter)) {
        const BC250_ATOM_IMAGE *rom = &state->DisplayRom.Image;
        NagiPhxDmubBootInfo bootInfo;
        int dmubRc;

        RtlZeroMemory(&bootInfo, sizeof(bootInfo));
        if (rom->Bytes != NULL && rom->Length > 0u && rom->Length <= NAGI_PHX_DMUB_MAX_VBIOS_BYTES) {
            dmubRc = nagi_phx_dmub_resume(state->Adapter,
                                          rom->Bytes,
                                          (uint32_t)rom->Length,
                                          &bootInfo);
        } else {
            dmubRc = NAGI_PHX_ERR_NOT_READY;
        }
        state->Dcn314.DmubReady = (nagi_phx_dmub_is_ready(state->Adapter) != 0) ? TRUE : FALSE;
        if (dmubRc == NAGI_PHX_OK && state->Dcn314.DmubReady) {
            GuardLog("phx: tdr dmub resume ok s0=0x%08X s1=0x%08X s14=0x%08X cw4=0x%llX",
                     bootInfo.scratch0, bootInfo.scratch1, bootInfo.scratch14,
                     (ULONGLONG)bootInfo.cw4_mc_addr);
        } else {
            NagiPhxStatus dmubSt;
            int dmubStRc;
            RtlZeroMemory(&dmubSt, sizeof(dmubSt));
            dmubStRc = nagi_phx_get_status(state->Adapter, &dmubSt);
            if (!NT_SUCCESS((NTSTATUS)Bc250PhxDmubBootFailureToNtStatus(dmubStRc, &dmubSt))) {
                GuardLog("phx: tdr dmub resume fatal rc=%d rebind=%u trap=%u, aborting restart",
                         dmubRc,
                         (ULONG)(dmubSt.same_boot_rebind_forbidden ? 1u : 0u),
                         (ULONG)(dmubSt.trapped ? 1u : 0u));
                rc = (dmubRc != NAGI_PHX_OK) ? dmubRc : NAGI_PHX_ERR_IO;
                goto fail;
            }
            GuardLog("phx: tdr dmub resume soft-fail rc=%d (eDP-only)", dmubRc);
        }
    }

    rc = nagi_phx_addr_alloc_vm_inv_eng(state->Adapter, NAGI_PHX_HUB_GFX0, &flushEng);
    if (rc != NAGI_PHX_OK) {
        goto fail;
    }
    state->FlushInvEng = (ULONG)flushEng;
    state->FlushInvEngAllocated = TRUE;

    if (state->VcnLive) {
        uint32_t mmhubEng = 0u;
        rc = nagi_phx_addr_alloc_vm_inv_eng(state->Adapter, NAGI_PHX_HUB_MM0, &mmhubEng);
        if (rc != NAGI_PHX_OK) {
            goto fail;
        }
        state->MmhubFlushInvEng = (ULONG)mmhubEng;
        state->MmhubFlushInvEngAllocated = TRUE;
    }

    nodeCount = state->VcnLive ? 4u : 3u;
    for (node = 0u; node < nodeCount; node++) {
        uint32_t compSeq = 0u;
        uint32_t subSeq = 0u;
        BC250_PHX_BRIDGE_STATUS bst;

        rc = nagi_phx_queue_read_fence(state->Adapter, kNodeToQueue[node], &compSeq, &subSeq);
        if (rc != NAGI_PHX_OK) {
            goto fail;
        }
        KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
        bst = Bc250PhxBridgeSyncIdleSeq(&state->NodeBridges[node], subSeq);
        state->UnreportedCompletions[node] = 0u;
        state->BridgeResetFrozen[node] = FALSE;
        KeReleaseSpinLock(&state->BridgeLock, oldIrql);
        if (bst != BC250_PHX_BRIDGE_OK) {
            rc = NAGI_PHX_ERR_IO;
            goto fail;
        }
    }

    /* Unlock SMU 13.0.4 AUTO DPM frequency ranges (FCLK/GFXCLK/SOCCLK) after TDR restart
     * before enabling runtime GFXOFF or LiveWddmActive (fail-soft). */
    {
        NagiPhxSmuDpmUnlockResult unlock;
        int unlockRc;
        RtlZeroMemory(&unlock, sizeof(unlock));
        unlockRc = nagi_phx_smu_unlock_auto_dpm(state->Adapter, &unlock);
        if (unlockRc == NAGI_PHX_OK) {
            state->SmuTableReady = TRUE;
        }
        GuardLog("phx: smu auto dpm unlock rc=%d mask=0x%X err=%d fclk=%u..%u gfx=%u..%u soc=%u..%u MHz",
                 unlockRc, unlock.unlocked_mask, unlock.first_error,
                 unlock.fclk_min_mhz, unlock.fclk_max_mhz,
                 unlock.gfxclk_min_mhz, unlock.gfxclk_max_mhz,
                 unlock.socclk_min_mhz, unlock.socclk_max_mhz);
    }

    if (!state->SmuWorkload3dUnsupported) {
        int wlRc = nagi_phx_smu_set_workload_3d(state->Adapter, true);
        if (wlRc == NAGI_PHX_OK) {
            state->SmuWorkload3dActive = TRUE;
        } else if (wlRc == NAGI_PHX_ERR_NOTSUPP) {
            state->SmuWorkload3dActive = FALSE;
            state->SmuWorkload3dUnsupported = TRUE;
        } else {
            state->SmuWorkload3dActive = FALSE;
        }
    }

    (void)InterlockedExchange(&state->SmuSampleWorkQueued, 0L);
    ExReInitializeRundownProtection(&state->SmuSampleRundown);
    state->SmuSampleRundownActive = TRUE;

    /* Enable runtime autonomous GFXOFF and open hysteresis rundown BEFORE exposing
     * LiveWddmActive or starting PhoenixPagingStart so no concurrent GART TLB flush
     * can observe POWER_GFXOFF while RuntimeGfxOffAllowed is still FALSE. */
    {
        int gfxOffRc;
        PhoenixGfxOffHysteresisOpen(state);
        (void)KeWaitForSingleObject(&state->StablePowerMutex, Executive, KernelMode, FALSE, NULL);
        gfxOffRc = nagi_phx_gfx_off_control(state->Adapter, true);
        if (gfxOffRc == NAGI_PHX_OK) {
            state->RuntimeGfxOffAllowed = TRUE;
        }
        KeReleaseMutex(&state->StablePowerMutex, FALSE);
        if (gfxOffRc != NAGI_PHX_OK) {
            PhoenixGfxOffHysteresisFlushAndRelease(state, FALSE);
        }
        GuardLog("phx: runtime gfxoff enabled rc=%d hyst_wi=%u",
                 gfxOffRc, (ULONG)(state->GfxOffHysteresisWorkItem != NULL ? 1u : 0u));
    }

    (void)KeWaitForSingleObject(&state->VcnPowerMutex, Executive, KernelMode, FALSE, NULL);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    if (state->VcnLive && state->VcnContextRefCount > 0u) {
        rc = nagi_phx_vcn_context_acquire(state->Adapter);
        if (rc != NAGI_PHX_OK) {
            KeReleaseMutex(&state->VcnPowerMutex, FALSE);
            GuardLog("phx: RestartFromTimeout vcn re-acquire failed rc=%d", rc);
            goto fail;
        }
    }
#endif
    KeMemoryBarrier();
    state->LiveWddmActive = TRUE;
    KeReleaseMutex(&state->VcnPowerMutex, FALSE);

    pgStatus = PhoenixPagingStart(Device);
    if (!NT_SUCCESS(pgStatus)) {
        rc = NAGI_PHX_ERR_IO;
        goto fail;
    }

    if (!PhoenixWddmRestartDcn(Device, state)) {
        rc = NAGI_PHX_ERR_IO;
        goto fail;
    }
    PhoenixKmdSensorsStart(Device);
    GuardLog("phx: RestartFromTimeout succeeded (live recovery)");
    return TRUE;

fail:
    PhoenixPagingStop(Device);
    PhoenixSetPhase(state, PHOENIX_PHASE_STOPPING);
    KeFlushQueuedDpcs();
    KeFlushQueuedDpcs();
    (void)KeWaitForSingleObject(&state->VcnPowerMutex, Executive, KernelMode, FALSE, NULL);
    state->LiveWddmActive = FALSE;
    KeReleaseMutex(&state->VcnPowerMutex, FALSE);
    state->Dcn314.DmubReady = FALSE;
    state->RuntimeGfxOffAllowed = FALSE;
    state->SmuWorkload3dActive = FALSE;
    PhoenixGfxOffHysteresisFlushAndRelease(state, FALSE);
    if (state->SmuSampleRundownActive) {
        ExWaitForRundownProtectionRelease(&state->SmuSampleRundown);
        state->SmuSampleRundownActive = FALSE;
    }
    (void)InterlockedExchange(&state->SmuSampleWorkQueued, 0L);
    (void)InterlockedExchange(&state->StablePowerActive, 0L);

    PhoenixFreeFlushEngines(state);

    {
        NagiPhxAcquireJournal jr;
        int stopRc;

        stopRc = nagi_phx_order_stop(state->Adapter);
        RtlZeroMemory(&st, sizeof(st));
        RtlZeroMemory(&jr, sizeof(jr));
        if (stopRc != NAGI_PHX_OK ||
            nagi_phx_get_status(state->Adapter, &st) != NAGI_PHX_OK ||
            nagi_phx_get_journal(state->Adapter, &jr) != NAGI_PHX_OK ||
            st.trapped ||
            st.same_boot_rebind_forbidden ||
            jr.unwind_failed_mask != 0u ||
            nagi_phx_confirm_gpu_halt(state->Adapter) != NAGI_PHX_OK)
        {
            Device->GpuStopUnconfirmed = TRUE;
            PhoenixDcn314MarkAccessLost(Device);
        } else {
            PhoenixKmdDrainDeferredPagingBos(state);
        }
    }
    state->HwProgrammed = FALSE;
    PhoenixSetPhase(state, PHOENIX_PHASE_STOPPED);
    GuardLog("phx: RestartFromTimeout failed (rc=%d), keeping adapter stopped for Basic Display fallback", rc);
    return FALSE;
}

BOOLEAN PhoenixKmdIsResponsive(_In_ const BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *state;
    NagiPhxStatus st;

    if (!PhoenixKmdIsLiveWddm(Device)) {
        return FALSE;
    }
    state = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    if (state == NULL || state->Adapter == NULL) {
        return FALSE;
    }
    RtlZeroMemory(&st, sizeof(st));
    if (nagi_phx_get_status(state->Adapter, &st) != NAGI_PHX_OK) {
        return FALSE;
    }
    return (st.started && !st.trapped && !st.same_boot_rebind_forbidden) ? TRUE : FALSE;
}

void PhoenixKmdSetStablePowerState(_Inout_ BC250_DEVICE *Device, BOOLEAN Enabled)
{
    PHOENIX_KMD_STATE *state;
    int rc;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || Device == NULL || Device->PhoenixKmd == NULL) {
        return;
    }
    state = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    if (!ExAcquireRundownProtection(&state->SmuSampleRundown)) {
        return;
    }

    /* Serialize Enable/Disable at PASSIVE_LEVEL (KMUTEX preserves PASSIVE IRQL required by
     * nagi_phx_gfx_off_control) and update StablePowerActive only after SMU RPC succeeds. */
    (void)KeWaitForSingleObject(&state->StablePowerMutex, Executive, KernelMode, FALSE, NULL);
    if (state->LiveWddmActive && state->RuntimeGfxOffAllowed && state->Adapter != NULL) {
        if (Enabled) {
            if (InterlockedCompareExchange(&state->StablePowerActive, 0L, 0L) == 0L) {
                rc = nagi_phx_gfx_off_control(state->Adapter, false);
                if (rc == NAGI_PHX_OK) {
                    (void)InterlockedExchange(&state->StablePowerActive, 1L);
                } else {
                    GuardLog("phx: SetStablePowerState(1) failed rc=%d", rc);
                }
            }
        } else {
            if (InterlockedCompareExchange(&state->StablePowerActive, 0L, 0L) != 0L) {
                rc = nagi_phx_gfx_off_control(state->Adapter, true);
                if (rc == NAGI_PHX_OK) {
                    (void)InterlockedExchange(&state->StablePowerActive, 0L);
                } else {
                    GuardLog("phx: SetStablePowerState(0) failed rc=%d", rc);
                }
            }
        }
    }
    KeReleaseMutex(&state->StablePowerMutex, FALSE);
    ExReleaseRundownProtection(&state->SmuSampleRundown);
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
BOOLEAN PhoenixKmdHasVcn(_In_ const BC250_DEVICE *Device)
{
    const PHOENIX_KMD_STATE *state;

    if (Device == NULL || Device->PhoenixKmd == NULL) {
        return FALSE;
    }
    state = (const PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    return (state->LiveWddmActive && state->VcnLive) ? TRUE : FALSE;
}

NTSTATUS PhoenixKmdVcnContextAcquire(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *state;
    NTSTATUS status = STATUS_SUCCESS;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || Device == NULL || Device->PhoenixKmd == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    state = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    (void)KeWaitForSingleObject(&state->VcnPowerMutex, Executive, KernelMode, FALSE, NULL);
    if (!state->LiveWddmActive || !state->VcnLive || state->Adapter == NULL) {
        status = STATUS_DEVICE_NOT_READY;
    } else {
        if (state->VcnContextRefCount == 0u) {
            int rc = nagi_phx_vcn_context_acquire(state->Adapter);
            if (rc != NAGI_PHX_OK) {
                GuardLog("phx: vcn context acquire failed rc=%d", rc);
                status = (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
            }
        }
        if (NT_SUCCESS(status)) {
            state->VcnContextRefCount++;
        }
    }
    KeReleaseMutex(&state->VcnPowerMutex, FALSE);
    return status;
}

void PhoenixKmdVcnContextRelease(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *state;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || Device == NULL || Device->PhoenixKmd == NULL) {
        return;
    }
    state = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    (void)KeWaitForSingleObject(&state->VcnPowerMutex, Executive, KernelMode, FALSE, NULL);
    if (state->VcnContextRefCount > 0u) {
        state->VcnContextRefCount--;
        if (state->VcnContextRefCount == 0u &&
            state->LiveWddmActive &&
            state->VcnLive &&
            state->Adapter != NULL)
        {
            nagi_phx_vcn_context_release(state->Adapter);
        }
    }
    KeReleaseMutex(&state->VcnPowerMutex, FALSE);
}
#endif /* AMDGPU_WDDM_LAB_FLAVOUR */

#endif /* defined(AMDGPU_WDDM_PHOENIX_KMD) */
