/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "bc250kmd.h"
#include <bcrypt.h>
#include <intrin.h>
#include <ntstrsafe.h>
#include "phoenix_kmd.h"

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)

#define PHOENIX_BO_HANDLE_MAGIC      0x5048424Fu /* 'PHBO' */
#define PHOENIX_HOST_MAX_BO_BYTES    0x10000000ULL /* 256 MiB per single BO */
#define PHOENIX_HOST_MAX_ALLOC_BYTES 0x10000000u   /* 256 MiB per pool alloc */
#define PHOENIX_HOST_STALL_CHUNK_US  50u
#define PHOENIX_HOST_STALL_CAP_US    100000u
#define PHOENIX_HOST_SLEEP_CAP_MS    60000u
#define PHOENIX_HOST_WORK_DELAY_CAP  5000u
#define PHOENIX_HOST_BO_BATCH        8u
#define PHOENIX_HOST_VRAM_RETRIES    4u

/* GFX11 GART leaf PTE flags: VALID | SYSTEM | SNOOPED | EXECUTABLE | READABLE | WRITEABLE | MTYPE_UC. */
#define PHOENIX_GART_PTE_SYS_FLAGS   0x0003000000000077ULL

/* PCI Command register (offset 0x04) Bus Master Enable bit (bit 2). */
#define PHOENIX_PCI_COMMAND_OFFSET   0x04u
#define PHOENIX_PCI_COMMAND_MASTER   0x0004u

/* Fallback x64 SYNCH_LEVEL (12 = CLOCK_LEVEL - 1) if DeviceDirql is not yet latched. */
#define PHOENIX_HOST_FALLBACK_DIRQL  ((KIRQL)(CLOCK_LEVEL - 1u))

C_ASSERT(sizeof(DXGK_PAGE_NUMBER) == sizeof(uint64_t));

typedef struct _PHOENIX_BO_HANDLE {
    ULONG Magic;
    ULONG Domain;
    BOOLEAN IsSystem;
    BOOLEAN MappedIo;
    BOOLEAN UsedAdl;
    UCHAR Reserved;
    PVOID BackingVa;
    SIZE_T AllocBytes;
    PHYSICAL_ADDRESS PhysAddr;
    ULONGLONG GpuMcAddr;
    HANDLE PhysMemObj;
    HANDLE AdapterMemObj;
    DXGK_ADL *Adl;
} PHOENIX_BO_HANDLE;

/* ---- Fault & Memory Helpers -------------------------------------------------------------------------------- */

static void
PhoenixHostRecordFault(_Inout_opt_ PHOENIX_KMD_STATE *State,
                       _In_z_ const char *OpName,
                       int ErrCode)
{
    int err;

    err = (ErrCode < 0) ? ErrCode : NAGI_PHX_ERR_IO;
    if (State == NULL) {
        return;
    }
    InterlockedCompareExchange(&State->HostFaultCode, (LONG)err, 0L);
    if (State->Adapter != NULL) {
        (void)nagi_phx_report_host_fault(State->Adapter, OpName, err);
    }
}

static void
PhoenixHostZeroUncachedVram(_Out_writes_bytes_(Bytes) PVOID Base, SIZE_T Bytes)
{
    volatile ULONG *p;
    SIZE_T dwords;
    SIZE_T i;

    p = (volatile ULONG *)Base;
    dwords = Bytes / sizeof(ULONG);
    for (i = 0u; i < dwords; i++) {
        p[i] = 0u;
    }
}

/* ---- Direct BAR5 Register Access --------------------------------------------------------------------------- */

NTSTATUS
PhoenixHostReadMmio32(_Inout_ PHOENIX_KMD_STATE *State,
                      ULONG DwordOffset,
                      _Out_ ULONG *OutVal)
{
    if (OutVal != NULL) {
        *OutVal = 0xFFFFFFFFu;
    }
    if (State == NULL || OutVal == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (State->Bar5Regs == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (!Bc250PhxHostMmioBoundsValid(State->Bar5Len, DwordOffset)) {
        return STATUS_ACCESS_DENIED;
    }
    *OutVal = READ_REGISTER_ULONG(State->Bar5Regs + DwordOffset);
    return STATUS_SUCCESS;
}

NTSTATUS
PhoenixHostWriteMmio32(_Inout_ PHOENIX_KMD_STATE *State,
                       ULONG DwordOffset,
                       ULONG Val)
{
    if (State == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (State->Bar5Regs == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (!Bc250PhxHostMmioBoundsValid(State->Bar5Len, DwordOffset)) {
        return STATUS_ACCESS_DENIED;
    }
    WRITE_REGISTER_ULONG(State->Bar5Regs + DwordOffset, Val);
    return STATUS_SUCCESS;
}

NTSTATUS
PhoenixHostReadClockTsc(_Inout_ BC250_DEVICE *Device,
                        _Out_ ULONGLONG *OutTsc)
{
    PHOENIX_KMD_STATE *state;
    ULONG upperDw;
    ULONG lowerDw;
    ULONG hi1;
    ULONG lo;
    ULONG hi2;
    NTSTATUS status;

    if (OutTsc != NULL) {
        *OutTsc = 0ULL;
    }
    if (Device == NULL || OutTsc == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (Device->PhoenixKmd == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    state = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    if (state->Bar5Regs == NULL || state->SmuioSeg1Dw == 0u) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (state->SmuioSeg1Dw > (0xFFFFFFFFu - (ULONG)BC250_SMUIO_13_0_6_GOLDEN_TSC_LOWER_DW)) {
        return STATUS_INTEGER_OVERFLOW;
    }
    upperDw = state->SmuioSeg1Dw + (ULONG)BC250_SMUIO_13_0_6_GOLDEN_TSC_UPPER_DW;
    lowerDw = state->SmuioSeg1Dw + (ULONG)BC250_SMUIO_13_0_6_GOLDEN_TSC_LOWER_DW;

    hi1 = 0u;
    lo = 0u;
    hi2 = 0u;
    status = PhoenixHostReadMmio32(state, upperDw, &hi1);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = PhoenixHostReadMmio32(state, lowerDw, &lo);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = PhoenixHostReadMmio32(state, upperDw, &hi2);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (hi2 != hi1) {
        status = PhoenixHostReadMmio32(state, lowerDw, &lo);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        hi1 = hi2;
    }
    if (hi1 == 0xFFFFFFFFu && lo == 0xFFFFFFFFu) {
        PhoenixDcn314MarkAccessLost(Device);
        return STATUS_IO_DEVICE_ERROR;
    }
    *OutTsc = (((ULONGLONG)hi1) << 32) | (ULONGLONG)lo;
    return STATUS_SUCCESS;
}

/* ---- MMIO, Indirect, PCIe, and Doorbell Callbacks ---------------------------------------------------------- */

static bool
PhxOpAllowMmio(void *ctx, uint32_t dword_off, bool is_write)
{
    PHOENIX_KMD_STATE *state;

    state = (PHOENIX_KMD_STATE *)ctx;
    if (state == NULL || state->Bar5Regs == NULL || state->Bar5Len < 4ULL) {
        return false;
    }
    if (!Bc250PhxHostAllowBar5Offset(&state->Inventory,
                                     state->Bar5Len,
                                     state->DmuSeg2Dw,
                                     dword_off,
                                     is_write ? 1 : 0))
    {
        return false;
    }
    if (is_write) {
        if (InterlockedCompareExchange(&state->Phase, 0L, 0L) == (LONG)PHOENIX_PHASE_STOPPED) {
            return false;
        }
        /* When Adapter != NULL, nagi_phx_svc_mmio_pci enforces nagi_phx_forward_op_blocked()
         * before allow_mmio so forward writes stop on trap while cleanup unwind writes proceed.
         * Before Adapter exists, block writes directly once a host fault is latched. */
        if (state->Adapter == NULL &&
            InterlockedCompareExchange(&state->HostFaultCode, 0L, 0L) != 0L)
        {
            return false;
        }
    }
    return true;
}

static uint32_t
PhxOpRreg32(void *ctx, uint32_t dword_off, uint32_t acc_flags)
{
    PHOENIX_KMD_STATE *state;
    ULONG val;
    NTSTATUS status;

    state = (PHOENIX_KMD_STATE *)ctx;
    val = 0xFFFFFFFFu;
    UNREFERENCED_PARAMETER(acc_flags);
    if (state == NULL || state->Bar5Regs == NULL) {
        PhoenixHostRecordFault(state, "rreg32", NAGI_PHX_ERR_IO);
        return 0xFFFFFFFFu;
    }
    if (!PhxOpAllowMmio(ctx, dword_off, false)) {
        PhoenixHostRecordFault(state, "rreg32", NAGI_PHX_ERR_ALLOWLIST);
        return 0xFFFFFFFFu;
    }
    status = PhoenixHostReadMmio32(state, dword_off, &val);
    if (!NT_SUCCESS(status)) {
        PhoenixHostRecordFault(state, "rreg32", NAGI_PHX_ERR_IO);
        return 0xFFFFFFFFu;
    }
    return (uint32_t)val;
}

static void
PhxOpWreg32(void *ctx, uint32_t dword_off, uint32_t val, uint32_t acc_flags)
{
    PHOENIX_KMD_STATE *state;
    NTSTATUS status;

    state = (PHOENIX_KMD_STATE *)ctx;
    UNREFERENCED_PARAMETER(acc_flags);
    if (state == NULL || state->Bar5Regs == NULL) {
        PhoenixHostRecordFault(state, "wreg32", NAGI_PHX_ERR_IO);
        return;
    }
    if (!PhxOpAllowMmio(ctx, dword_off, true)) {
        PhoenixHostRecordFault(state, "wreg32", NAGI_PHX_ERR_ALLOWLIST);
        return;
    }
    if (state->DmuSeg2Dw != 0u &&
        dword_off == (state->DmuSeg2Dw + BC250_PHX_DMUB_MMHUBBUB_SOFT_RESET_REL))
    {
        ULONG curVal = 0xFFFFFFFFu;
        status = PhoenixHostReadMmio32(state, dword_off, &curVal);
        if (!NT_SUCCESS(status) ||
            !Bc250PhxHostDmubSoftResetWriteAllowed((uint32_t)curVal, val))
        {
            PhoenixHostRecordFault(state, "wreg32", NAGI_PHX_ERR_ALLOWLIST);
            return;
        }
        val = ((uint32_t)curVal & ~BC250_PHX_DMUB_DMUIF_SOFT_RESET_MASK) |
              (val & BC250_PHX_DMUB_DMUIF_SOFT_RESET_MASK);
    }
    status = PhoenixHostWriteMmio32(state, dword_off, val);
    if (!NT_SUCCESS(status)) {
        PhoenixHostRecordFault(state, "wreg32", NAGI_PHX_ERR_IO);
    }
}

static BOOLEAN
PhoenixHostResolveNbioPair(_In_ const PHOENIX_KMD_STATE *State,
                           ULONG BaseDw,
                           ULONG IdxRel,
                           ULONG DataRel,
                           _Out_ ULONG *OutIdxDw,
                           _Out_ ULONG *OutDataDw)
{
    ULONG idxDw;
    ULONG dataDw;

    *OutIdxDw = 0u;
    *OutDataDw = 0u;
    if (State == NULL || State->Bar5Regs == NULL) {
        return FALSE;
    }
    if (IdxRel > (0xFFFFFFFFu - BaseDw) || DataRel > (0xFFFFFFFFu - BaseDw)) {
        return FALSE;
    }
    idxDw = BaseDw + IdxRel;
    dataDw = BaseDw + DataRel;
    if (!Bc250PhxHostMmioBoundsValid(State->Bar5Len, idxDw) ||
        !Bc250PhxHostMmioBoundsValid(State->Bar5Len, dataDw))
    {
        return FALSE;
    }
    *OutIdxDw = idxDw;
    *OutDataDw = dataDw;
    return TRUE;
}

static uint32_t
PhoenixHostIndirectRead32Common(_Inout_opt_ PHOENIX_KMD_STATE *State,
                                ULONG BaseDw,
                                ULONG IdxRel,
                                ULONG DataRel,
                                uint32_t RegAddr,
                                _In_z_ const char *OpName)
{
    ULONG idxDw;
    ULONG dataDw;
    ULONG val;
    KIRQL oldIrql;

    if (State == NULL || State->Bar5Regs == NULL) {
        PhoenixHostRecordFault(State, OpName, NAGI_PHX_ERR_IO);
        return 0xFFFFFFFFu;
    }
    if (KeGetCurrentIrql() > DISPATCH_LEVEL) {
        PhoenixHostRecordFault(State, OpName, NAGI_PHX_ERR_IRQL);
        return 0xFFFFFFFFu;
    }
    if (!Bc250PhxHostAllowSmnAddr(&State->Inventory, RegAddr, 0)) {
        PhoenixHostRecordFault(State, OpName, NAGI_PHX_ERR_ALLOWLIST);
        return 0xFFFFFFFFu;
    }
    if (!PhoenixHostResolveNbioPair(State, BaseDw, IdxRel, DataRel, &idxDw, &dataDw)) {
        PhoenixHostRecordFault(State, OpName, NAGI_PHX_ERR_ALLOWLIST);
        return 0xFFFFFFFFu;
    }
    KeAcquireSpinLock(&State->PcieIndirectLock, &oldIrql);
    WRITE_REGISTER_ULONG(State->Bar5Regs + idxDw, RegAddr);
    (void)READ_REGISTER_ULONG(State->Bar5Regs + idxDw);
    val = READ_REGISTER_ULONG(State->Bar5Regs + dataDw);
    KeReleaseSpinLock(&State->PcieIndirectLock, oldIrql);
    return (uint32_t)val;
}

static void
PhoenixHostIndirectWrite32Common(_Inout_opt_ PHOENIX_KMD_STATE *State,
                                 ULONG BaseDw,
                                 ULONG IdxRel,
                                 ULONG DataRel,
                                 uint32_t RegAddr,
                                 uint32_t Val,
                                 _In_z_ const char *OpName)
{
    ULONG idxDw;
    ULONG dataDw;
    KIRQL oldIrql;

    if (State == NULL || State->Bar5Regs == NULL) {
        PhoenixHostRecordFault(State, OpName, NAGI_PHX_ERR_IO);
        return;
    }
    if (KeGetCurrentIrql() > DISPATCH_LEVEL) {
        PhoenixHostRecordFault(State, OpName, NAGI_PHX_ERR_IRQL);
        return;
    }
    if (!Bc250PhxHostAllowSmnAddr(&State->Inventory, RegAddr, 0)) {
        PhoenixHostRecordFault(State, OpName, NAGI_PHX_ERR_ALLOWLIST);
        return;
    }
    if (!PhoenixHostResolveNbioPair(State, BaseDw, IdxRel, DataRel, &idxDw, &dataDw)) {
        PhoenixHostRecordFault(State, OpName, NAGI_PHX_ERR_ALLOWLIST);
        return;
    }
    KeAcquireSpinLock(&State->PcieIndirectLock, &oldIrql);
    WRITE_REGISTER_ULONG(State->Bar5Regs + idxDw, RegAddr);
    (void)READ_REGISTER_ULONG(State->Bar5Regs + idxDw);
    WRITE_REGISTER_ULONG(State->Bar5Regs + dataDw, Val);
    (void)READ_REGISTER_ULONG(State->Bar5Regs + dataDw);
    KeReleaseSpinLock(&State->PcieIndirectLock, oldIrql);
}

static uint32_t
PhxOpIndirectRreg32(void *ctx, uint32_t reg_addr)
{
    PHOENIX_KMD_STATE *state;

    state = (PHOENIX_KMD_STATE *)ctx;
    return PhoenixHostIndirectRead32Common(state,
                                           (state != NULL) ? state->NbioSeg0Dw : 0u,
                                           BC250_PHX_NBIO770_PCIE_INDEX2,
                                           BC250_PHX_NBIO770_PCIE_DATA2,
                                           reg_addr,
                                           "indirect_rreg32");
}

static void
PhxOpIndirectWreg32(void *ctx, uint32_t reg_addr, uint32_t val)
{
    PHOENIX_KMD_STATE *state;

    state = (PHOENIX_KMD_STATE *)ctx;
    PhoenixHostIndirectWrite32Common(state,
                                     (state != NULL) ? state->NbioSeg0Dw : 0u,
                                     BC250_PHX_NBIO770_PCIE_INDEX2,
                                     BC250_PHX_NBIO770_PCIE_DATA2,
                                     reg_addr,
                                     val,
                                     "indirect_wreg32");
}

static uint64_t
PhxOpIndirectRreg64(void *ctx, uint32_t reg_addr)
{
    PHOENIX_KMD_STATE *state;
    ULONG idxDw;
    ULONG dataDw;
    ULONG lo;
    ULONG hi;
    KIRQL oldIrql;

    state = (PHOENIX_KMD_STATE *)ctx;
    if (state == NULL || state->Bar5Regs == NULL) {
        PhoenixHostRecordFault(state, "indirect_rreg64", NAGI_PHX_ERR_IO);
        return ~0ULL;
    }
    if (KeGetCurrentIrql() > DISPATCH_LEVEL) {
        PhoenixHostRecordFault(state, "indirect_rreg64", NAGI_PHX_ERR_IRQL);
        return ~0ULL;
    }
    if (reg_addr > (0xFFFFFFFFu - 4u)) {
        PhoenixHostRecordFault(state, "indirect_rreg64", NAGI_PHX_ERR_OVERFLOW);
        return ~0ULL;
    }
    if (!Bc250PhxHostAllowSmnAddr(&state->Inventory, reg_addr, 0) ||
        !Bc250PhxHostAllowSmnAddr(&state->Inventory, reg_addr + 4u, 0))
    {
        PhoenixHostRecordFault(state, "indirect_rreg64", NAGI_PHX_ERR_ALLOWLIST);
        return ~0ULL;
    }
    if (!PhoenixHostResolveNbioPair(state, state->NbioSeg0Dw,
                                    BC250_PHX_NBIO770_PCIE_INDEX2,
                                    BC250_PHX_NBIO770_PCIE_DATA2,
                                    &idxDw, &dataDw))
    {
        PhoenixHostRecordFault(state, "indirect_rreg64", NAGI_PHX_ERR_ALLOWLIST);
        return ~0ULL;
    }
    KeAcquireSpinLock(&state->PcieIndirectLock, &oldIrql);
    WRITE_REGISTER_ULONG(state->Bar5Regs + idxDw, reg_addr);
    (void)READ_REGISTER_ULONG(state->Bar5Regs + idxDw);
    lo = READ_REGISTER_ULONG(state->Bar5Regs + dataDw);
    WRITE_REGISTER_ULONG(state->Bar5Regs + idxDw, reg_addr + 4u);
    (void)READ_REGISTER_ULONG(state->Bar5Regs + idxDw);
    hi = READ_REGISTER_ULONG(state->Bar5Regs + dataDw);
    KeReleaseSpinLock(&state->PcieIndirectLock, oldIrql);
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static void
PhxOpIndirectWreg64(void *ctx, uint32_t reg_addr, uint64_t val)
{
    PHOENIX_KMD_STATE *state;
    ULONG idxDw;
    ULONG dataDw;
    KIRQL oldIrql;

    state = (PHOENIX_KMD_STATE *)ctx;
    if (state == NULL || state->Bar5Regs == NULL) {
        PhoenixHostRecordFault(state, "indirect_wreg64", NAGI_PHX_ERR_IO);
        return;
    }
    if (KeGetCurrentIrql() > DISPATCH_LEVEL) {
        PhoenixHostRecordFault(state, "indirect_wreg64", NAGI_PHX_ERR_IRQL);
        return;
    }
    if (reg_addr > (0xFFFFFFFFu - 4u)) {
        PhoenixHostRecordFault(state, "indirect_wreg64", NAGI_PHX_ERR_OVERFLOW);
        return;
    }
    if (!Bc250PhxHostAllowSmnAddr(&state->Inventory, reg_addr, 0) ||
        !Bc250PhxHostAllowSmnAddr(&state->Inventory, reg_addr + 4u, 0))
    {
        PhoenixHostRecordFault(state, "indirect_wreg64", NAGI_PHX_ERR_ALLOWLIST);
        return;
    }
    if (!PhoenixHostResolveNbioPair(state, state->NbioSeg0Dw,
                                    BC250_PHX_NBIO770_PCIE_INDEX2,
                                    BC250_PHX_NBIO770_PCIE_DATA2,
                                    &idxDw, &dataDw))
    {
        PhoenixHostRecordFault(state, "indirect_wreg64", NAGI_PHX_ERR_ALLOWLIST);
        return;
    }
    KeAcquireSpinLock(&state->PcieIndirectLock, &oldIrql);
    WRITE_REGISTER_ULONG(state->Bar5Regs + idxDw, reg_addr);
    (void)READ_REGISTER_ULONG(state->Bar5Regs + idxDw);
    WRITE_REGISTER_ULONG(state->Bar5Regs + dataDw, (ULONG)(val & 0xFFFFFFFFULL));
    (void)READ_REGISTER_ULONG(state->Bar5Regs + dataDw);
    WRITE_REGISTER_ULONG(state->Bar5Regs + idxDw, reg_addr + 4u);
    (void)READ_REGISTER_ULONG(state->Bar5Regs + idxDw);
    WRITE_REGISTER_ULONG(state->Bar5Regs + dataDw, (ULONG)(val >> 32));
    (void)READ_REGISTER_ULONG(state->Bar5Regs + dataDw);
    KeReleaseSpinLock(&state->PcieIndirectLock, oldIrql);
}

static uint32_t
PhxOpPcieRreg32(void *ctx, uint32_t reg_addr)
{
    PHOENIX_KMD_STATE *state;

    state = (PHOENIX_KMD_STATE *)ctx;
    return PhoenixHostIndirectRead32Common(state,
                                           (state != NULL) ? state->NbioSeg0Dw : 0u,
                                           BC250_PHX_NBIO770_PCIE_INDEX2,
                                           BC250_PHX_NBIO770_PCIE_DATA2,
                                           reg_addr,
                                           "pcie_rreg32");
}

static void
PhxOpPcieWreg32(void *ctx, uint32_t reg_addr, uint32_t val)
{
    PHOENIX_KMD_STATE *state;

    state = (PHOENIX_KMD_STATE *)ctx;
    PhoenixHostIndirectWrite32Common(state,
                                     (state != NULL) ? state->NbioSeg0Dw : 0u,
                                     BC250_PHX_NBIO770_PCIE_INDEX2,
                                     BC250_PHX_NBIO770_PCIE_DATA2,
                                     reg_addr,
                                     val,
                                     "pcie_wreg32");
}

static uint32_t
PhxOpPciepRreg32(void *ctx, uint32_t reg_addr)
{
    PHOENIX_KMD_STATE *state;

    state = (PHOENIX_KMD_STATE *)ctx;
    if (state == NULL || state->Bar5Regs == NULL) {
        PhoenixHostRecordFault(state, "pciep_rreg32", NAGI_PHX_ERR_IO);
        return 0xFFFFFFFFu;
    }
    if (reg_addr > 0x3FFFFFFFu) {
        PhoenixHostRecordFault(state, "pciep_rreg32", NAGI_PHX_ERR_OVERFLOW);
        return 0xFFFFFFFFu;
    }
    if (!Bc250PhxHostAllowSmnAddr(&state->Inventory, reg_addr, 1)) {
        PhoenixHostRecordFault(state, "pciep_rreg32", NAGI_PHX_ERR_ALLOWLIST);
        return 0xFFFFFFFFu;
    }
    return PhoenixHostIndirectRead32Common(state,
                                           state->NbioSeg1Dw,
                                           BC250_PHX_NBIO770_RSMU_INDEX,
                                           BC250_PHX_NBIO770_RSMU_DATA,
                                           reg_addr * 4u,
                                           "pciep_rreg32");
}

static void
PhxOpPciepWreg32(void *ctx, uint32_t reg_addr, uint32_t val)
{
    PHOENIX_KMD_STATE *state;

    state = (PHOENIX_KMD_STATE *)ctx;
    if (state == NULL || state->Bar5Regs == NULL) {
        PhoenixHostRecordFault(state, "pciep_wreg32", NAGI_PHX_ERR_IO);
        return;
    }
    if (reg_addr > 0x3FFFFFFFu) {
        PhoenixHostRecordFault(state, "pciep_wreg32", NAGI_PHX_ERR_OVERFLOW);
        return;
    }
    if (!Bc250PhxHostAllowSmnAddr(&state->Inventory, reg_addr, 1)) {
        PhoenixHostRecordFault(state, "pciep_wreg32", NAGI_PHX_ERR_ALLOWLIST);
        return;
    }
    PhoenixHostIndirectWrite32Common(state,
                                     state->NbioSeg1Dw,
                                     BC250_PHX_NBIO770_RSMU_INDEX,
                                     BC250_PHX_NBIO770_RSMU_DATA,
                                     reg_addr * 4u,
                                     val,
                                     "pciep_wreg32");
}

static void
PhxOpWdoorbell32(void *ctx, uint32_t index, uint32_t val)
{
    PHOENIX_KMD_STATE *state;

    state = (PHOENIX_KMD_STATE *)ctx;
    if (state == NULL || state->Bar2Doorbell == NULL) {
        PhoenixHostRecordFault(state, "wdoorbell32", NAGI_PHX_ERR_IO);
        return;
    }
    if (!Bc250PhxHostDoorbell32Valid(state->Bar2Len, 0u, index)) {
        PhoenixHostRecordFault(state, "wdoorbell32", NAGI_PHX_ERR_ALLOWLIST);
        return;
    }
    WRITE_REGISTER_ULONG(state->Bar2Doorbell + index, val);
}

static void
PhxOpWdoorbell64(void *ctx, uint32_t index, uint64_t val)
{
    PHOENIX_KMD_STATE *state;

    state = (PHOENIX_KMD_STATE *)ctx;
    if (state == NULL || state->Bar2Doorbell == NULL) {
        PhoenixHostRecordFault(state, "wdoorbell64", NAGI_PHX_ERR_IO);
        return;
    }
    if (!Bc250PhxHostDoorbell64Valid(state->Bar2Len, 0u, index)) {
        PhoenixHostRecordFault(state, "wdoorbell64", NAGI_PHX_ERR_ALLOWLIST);
        return;
    }
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)(state->Bar2Doorbell + index), (ULONG64)val);
}

/* ---- PCI Config Space Callbacks ---------------------------------------------------------------------------- */

static int
PhxOpPciReadConfig32(void *ctx, int where, uint32_t *out_val)
{
    PHOENIX_KMD_STATE *state;
    ULONG val;
    ULONG bytesRead;
    NTSTATUS status;

    state = (PHOENIX_KMD_STATE *)ctx;
    val = 0u;
    bytesRead = 0u;
    if (out_val != NULL) {
        *out_val = 0u;
    }
    if (state == NULL || out_val == NULL || where < 0 || (where & 3) != 0 || where > 0xFFFC) {
        PhoenixHostRecordFault(state, "pci_read_config32", NAGI_PHX_ERR_INVALID);
        return NAGI_PHX_ERR_INVALID;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        PhoenixHostRecordFault(state, "pci_read_config32", NAGI_PHX_ERR_IRQL);
        return NAGI_PHX_ERR_IRQL;
    }
    if (state->Device == NULL || state->Device->Dxgk.DxgkCbReadDeviceSpace == NULL) {
        PhoenixHostRecordFault(state, "pci_read_config32", NAGI_PHX_ERR_IO);
        return NAGI_PHX_ERR_IO;
    }
    status = state->Device->Dxgk.DxgkCbReadDeviceSpace(
        state->Device->Dxgk.DeviceHandle,
        DXGK_WHICHSPACE_CONFIG,
        &val,
        (ULONG)where,
        sizeof(val),
        &bytesRead);
    if (!NT_SUCCESS(status) || bytesRead != sizeof(val)) {
        PhoenixHostRecordFault(state, "pci_read_config32", NAGI_PHX_ERR_IO);
        return NAGI_PHX_ERR_IO;
    }
    *out_val = (uint32_t)val;
    return NAGI_PHX_OK;
}

static void
PhxOpPciSetMaster(void *ctx)
{
    PHOENIX_KMD_STATE *state;
    USHORT cmd;
    ULONG bytesRead;
    NTSTATUS status;

    state = (PHOENIX_KMD_STATE *)ctx;
    cmd = 0u;
    bytesRead = 0u;
    if (state == NULL || state->Device == NULL ||
        state->Device->Dxgk.DxgkCbReadDeviceSpace == NULL)
    {
        PhoenixHostRecordFault(state, "pci_set_master", NAGI_PHX_ERR_IO);
        return;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        PhoenixHostRecordFault(state, "pci_set_master", NAGI_PHX_ERR_IRQL);
        return;
    }
    status = state->Device->Dxgk.DxgkCbReadDeviceSpace(
        state->Device->Dxgk.DeviceHandle,
        DXGK_WHICHSPACE_CONFIG,
        &cmd,
        PHOENIX_PCI_COMMAND_OFFSET,
        sizeof(cmd),
        &bytesRead);
    if (!NT_SUCCESS(status) || bytesRead != sizeof(cmd) ||
        (cmd & PHOENIX_PCI_COMMAND_MASTER) == 0u)
    {
        PhoenixHostRecordFault(state, "pci_set_master", NAGI_PHX_ERR_IO);
        return;
    }
}

/* ---- Pool Memory Callbacks --------------------------------------------------------------------------------- */

static void *
PhxOpAllocZero(void *ctx, size_t bytes)
{
    UNREFERENCED_PARAMETER(ctx);
    if (bytes == 0u || bytes > (size_t)PHOENIX_HOST_MAX_ALLOC_BYTES) {
        return NULL;
    }
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, bytes, PHOENIX_KMD_TAG);
}

static void
PhxOpFreeMem(void *ctx, void *ptr)
{
    UNREFERENCED_PARAMETER(ctx);
    if (ptr != NULL) {
        ExFreePoolWithTag(ptr, PHOENIX_KMD_TAG);
    }
}

/* ---- DMA BO Allocator, GART PTE Binding, and Quarantine Ledger --------------------------------------------- */

static BOOLEAN
PhoenixHostAlignUpU64(ULONGLONG Val, ULONGLONG Align, _Out_ ULONGLONG *OutAligned)
{
    ULONGLONG mask;

    *OutAligned = 0ULL;
    if (Align == 0ULL || (Align & (Align - 1ULL)) != 0ULL) {
        return FALSE;
    }
    mask = Align - 1ULL;
    if (Val > (~0ULL - mask)) {
        return FALSE;
    }
    *OutAligned = (Val + mask) & ~mask;
    return TRUE;
}

static BOOLEAN
PhoenixHostFindFreeRangeLocked(_In_ const PHOENIX_KMD_STATE *State,
                               ULONGLONG WinStart,
                               ULONGLONG WinSize,
                               ULONGLONG AllocBytes,
                               ULONGLONG EffAlign,
                               _Out_ ULONGLONG *OutAddr)
{
    ULONGLONG winEnd;
    ULONGLONG cand;
    ULONG iter;
    ULONG maxIter;
    ULONG i;

    *OutAddr = 0ULL;
    if (State == NULL || WinSize == 0ULL || AllocBytes == 0ULL || AllocBytes > WinSize) {
        return FALSE;
    }
    if (WinStart > (~0ULL - WinSize)) {
        return FALSE;
    }
    winEnd = WinStart + WinSize;
    if (!PhoenixHostAlignUpU64(WinStart, EffAlign, &cand)) {
        return FALSE;
    }

    maxIter = NAGI_PHX_MAX_RESERVED + BC250_PHX_HOST_MAX_BOS + 2u;
    for (iter = 0u; iter < maxIter; iter++) {
        BOOLEAN bumped;

        if (cand >= winEnd || AllocBytes > (winEnd - cand)) {
            return FALSE;
        }
        bumped = FALSE;

        for (i = 0u; i < State->Inventory.reserved_range_count && i < NAGI_PHX_MAX_RESERVED; i++) {
            ULONGLONG rStart;
            ULONGLONG rSize;
            ULONGLONG nextCand;

            rStart = State->Inventory.reserved_ranges[i].start;
            rSize = State->Inventory.reserved_ranges[i].size;
            if (rSize == 0ULL || rStart > (~0ULL - rSize)) {
                return FALSE;
            }
            if (Bc250PhxHostU64RangesOverlap(cand, AllocBytes, rStart, rSize)) {
                if (!PhoenixHostAlignUpU64(rStart + rSize, EffAlign, &nextCand) ||
                    nextCand <= cand)
                {
                    return FALSE;
                }
                cand = nextCand;
                bumped = TRUE;
                break;
            }
        }
        if (bumped) {
            continue;
        }

        for (i = 0u; i < BC250_PHX_HOST_MAX_BOS; i++) {
            const BC250_PHX_HOST_BO_ENTRY *e;
            ULONGLONG eStart;
            ULONGLONG eSize;
            ULONGLONG nextCand;

            e = &State->BoLedger.Entries[i];
            if (e->State == BC250_PHX_BO_SLOT_FREE) {
                continue;
            }
            eStart = e->Bo.gpu_mc_addr;
            eSize = e->Bo.size;
            if (eSize == 0ULL || eStart > (~0ULL - eSize)) {
                continue;
            }
            if (Bc250PhxHostU64RangesOverlap(cand, AllocBytes, eStart, eSize)) {
                if (!PhoenixHostAlignUpU64(eStart + eSize, EffAlign, &nextCand) ||
                    nextCand <= cand)
                {
                    return FALSE;
                }
                cand = nextCand;
                bumped = TRUE;
                break;
            }
        }
        if (!bumped) {
            *OutAddr = cand;
            return TRUE;
        }
    }
    return FALSE;
}

void
PhoenixHostFlushCacheLines(_In_reads_bytes_(Bytes) const void *Base, SIZE_T Bytes)
{
    ULONG_PTR startLine;
    ULONG_PTR endLine;
    SIZE_T lineCount;
    SIZE_T i;

    if (Base == NULL || Bytes == 0u) {
        return;
    }
    startLine = ((ULONG_PTR)Base) & ~(ULONG_PTR)63u;
    endLine = (((ULONG_PTR)Base) + (Bytes - 1u)) & ~(ULONG_PTR)63u;
    lineCount = ((SIZE_T)(endLine - startLine) >> 6) + 1u;
    for (i = 0u; i < lineCount; i++) {
        _mm_clflush((const void *)(startLine + (i << 6)));
    }
    _mm_mfence();
}

static void
PhoenixHostWriteGartPtesLocked(_Inout_ PHOENIX_KMD_STATE *State,
                               _In_ const NagiPhxDmaBo *Bo,
                               BOOLEAN UnmapToDummy,
                               BOOLEAN FlushCache)
{
    volatile ULONGLONG *ptes;
    ULONGLONG totalPages;
    ULONGLONG firstPage;
    ULONGLONG pageCount;
    ULONGLONG p;
    ULONGLONG dummyPte;

    if (State == NULL || Bo == NULL || !Bo->in_system) {
        return;
    }
    if (State->GartPdBo.cpu_va == NULL || Bo->handle == State->GartPdBo.handle) {
        return;
    }
    if (State->Inventory.gart_size == 0ULL ||
        Bo->gpu_mc_addr < State->Inventory.gart_start ||
        Bo->size == 0ULL)
    {
        return;
    }
    totalPages = State->Inventory.gart_size >> 12;
    if (State->GartPdBo.size < (totalPages * sizeof(ULONGLONG))) {
        return;
    }
    if (State->OsApertureGartOffset != 0ULL &&
        (State->OsApertureGartOffset >> 12) < totalPages)
    {
        totalPages = State->OsApertureGartOffset >> 12;
    }
    firstPage = (Bo->gpu_mc_addr - State->Inventory.gart_start) >> 12;
    pageCount = Bo->size >> 12;
    if (pageCount == 0ULL || firstPage >= totalPages || pageCount > (totalPages - firstPage)) {
        return;
    }
    ptes = (volatile ULONGLONG *)State->GartPdBo.cpu_va;
    {
        ULONGLONG dummyPa;

        dummyPa = (State->DummyBo.phys_addr != 0ULL)
                      ? State->DummyBo.phys_addr
                      : State->Inventory.dummy_page_pa;
        dummyPte = (dummyPa != 0ULL)
                       ? ((dummyPa & ~0xFFFULL) | PHOENIX_GART_PTE_SYS_FLAGS)
                       : 0ULL;
    }
    for (p = 0ULL; p < pageCount; p++) {
        if (UnmapToDummy) {
            ptes[firstPage + p] = dummyPte;
        } else {
            ULONGLONG pagePa;
            pagePa = (Bo->phys_addr & ~0xFFFULL) + (p << 12);
            ptes[firstPage + p] = pagePa | PHOENIX_GART_PTE_SYS_FLAGS;
        }
    }
    /* Evict modified GART PTE cache lines out of CPU cache to DRAM before TLB flush:
     * GFXHUB 3.0 GART table walker may not snoop dirty CPU WB cache lines on Phoenix. */
    if (FlushCache) {
        PhoenixHostFlushCacheLines((const void *)&ptes[firstPage],
                                   (SIZE_T)(pageCount * sizeof(ULONGLONG)));
    }
    KeMemoryBarrier();
}

static IO_WORKITEM_ROUTINE PhoenixGfxOffHysteresisWork;
static KDEFERRED_ROUTINE PhoenixGfxOffHysteresisDpc;

static void
PhoenixGfxOffHysteresisArmTimerLocked(_Inout_ PHOENIX_KMD_STATE *State,
                                      ULONGLONG Delay100ns)
{
    LARGE_INTEGER due;
    ULONGLONG clamped;

    clamped = Delay100ns;
    if (clamped < 10000ULL) {
        clamped = 10000ULL; /* >= 1 ms floor */
    } else if (clamped > BC250_PHX_GFXOFF_DELAY_100NS) {
        clamped = BC250_PHX_GFXOFF_DELAY_100NS;
    }
    due.QuadPart = -(LONGLONG)clamped;
    (void)KeSetTimer(&State->GfxOffHysteresisTimer, due, &State->GfxOffHysteresisDpc);
}

static void
PhoenixGfxOffHysteresisDpc(_In_ PKDPC Dpc,
                           _In_opt_ PVOID DeferredContext,
                           _In_opt_ PVOID SystemArgument1,
                           _In_opt_ PVOID SystemArgument2)
{
    PHOENIX_KMD_STATE *state;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    state = (PHOENIX_KMD_STATE *)DeferredContext;
    if (state == NULL || state->GfxOffHysteresisWorkItem == NULL) {
        return;
    }
    if (!ExAcquireRundownProtection(&state->GfxOffHysteresisRundown)) {
        return;
    }
    if (InterlockedCompareExchange(&state->GfxOffHysteresisWorkQueued, 1L, 0L) != 0L) {
        ExReleaseRundownProtection(&state->GfxOffHysteresisRundown);
        return;
    }
    IoQueueWorkItem(state->GfxOffHysteresisWorkItem,
                    PhoenixGfxOffHysteresisWork,
                    DelayedWorkQueue,
                    state);
}

#define PHOENIX_GFXOFF_HYST_MAX_RETRIES 5u

static void
PhoenixGfxOffHysteresisWork(_In_ PDEVICE_OBJECT DeviceObject,
                            _In_opt_ PVOID Context)
{
    PHOENIX_KMD_STATE *state;
    uint64_t remaining100ns = 0ULL;
    uint32_t action;
    BOOLEAN logStop = FALSE;
    int stopRc = NAGI_PHX_OK;
    ULONG stopRetries = 0u;

    UNREFERENCED_PARAMETER(DeviceObject);

    state = (PHOENIX_KMD_STATE *)Context;
    if (state == NULL) {
        return;
    }

    (void)KeWaitForSingleObject(&state->GfxOffHysteresisMutex, Executive, KernelMode, FALSE, NULL);
    if (state->GfxOffHyst.Closing == 0u &&
        state->RuntimeGfxOffAllowed &&
        state->Adapter != NULL &&
        InterlockedCompareExchange(&state->Phase, 0L, 0L) == (LONG)PHOENIX_PHASE_STARTED)
    {
        action = Bc250PhxGfxOffHystEvalTimer(&state->GfxOffHyst,
                                             (uint64_t)KeQueryInterruptTime(),
                                             &remaining100ns);
        if (action == BC250_PHX_HYST_ACTION_RELEASE) {
            int relRc = nagi_phx_gfx_off_control(state->Adapter, true);
            if (relRc == NAGI_PHX_OK) {
                Bc250PhxGfxOffHystCommitRelease(&state->GfxOffHyst);
                state->GfxOffHysteresisRetryCount = 0u;
                (void)InterlockedExchange(&state->GfxOffHysteresisWorkQueued, 0L);
            } else if (state->GfxOffHyst.Closing == 0u &&
                       (relRc == NAGI_PHX_ERR_BUSY || relRc == NAGI_PHX_ERR_TIMEOUT) &&
                       state->GfxOffHysteresisRetryCount < PHOENIX_GFXOFF_HYST_MAX_RETRIES) {
                /* Bounded retry for transient SMU busy/timeout so the hold is released cleanly
                 * without spinning indefinitely on a permanent failure. */
                state->GfxOffHysteresisRetryCount++;
                state->GfxOffHyst.TimerArmed = 1u;
                (void)InterlockedExchange(&state->GfxOffHysteresisWorkQueued, 0L);
                PhoenixGfxOffHysteresisArmTimerLocked(state, BC250_PHX_GFXOFF_DELAY_100NS);
            } else {
                state->GfxOffHyst.TimerArmed = 0u;
                stopRc = relRc;
                stopRetries = state->GfxOffHysteresisRetryCount;
                logStop = (state->GfxOffHyst.Closing == 0u) ? TRUE : FALSE;
                (void)InterlockedExchange(&state->GfxOffHysteresisWorkQueued, 0L);
            }
        } else if (action == BC250_PHX_HYST_ACTION_REARM) {
            (void)InterlockedExchange(&state->GfxOffHysteresisWorkQueued, 0L);
            PhoenixGfxOffHysteresisArmTimerLocked(state, remaining100ns);
        } else {
            (void)InterlockedExchange(&state->GfxOffHysteresisWorkQueued, 0L);
        }
    } else {
        state->GfxOffHyst.TimerArmed = 0u;
        (void)InterlockedExchange(&state->GfxOffHysteresisWorkQueued, 0L);
    }
    KeReleaseMutex(&state->GfxOffHysteresisMutex, FALSE);
    if (logStop) {
        GuardLog("phx: gfxoff hysteresis release stopped rc=%d retries=%lu", stopRc, stopRetries);
    }
    ExReleaseRundownProtection(&state->GfxOffHysteresisRundown);
}

void
PhoenixGfxOffHysteresisInit(_Inout_ PHOENIX_KMD_STATE *State)
{
    if (State == NULL) {
        return;
    }
    KeInitializeMutex(&State->GfxOffHysteresisMutex, 0u);
    KeInitializeTimer(&State->GfxOffHysteresisTimer);
    KeInitializeDpc(&State->GfxOffHysteresisDpc, PhoenixGfxOffHysteresisDpc, State);
    ExInitializeRundownProtection(&State->GfxOffHysteresisRundown);
    ExRundownCompleted(&State->GfxOffHysteresisRundown);
    State->GfxOffHysteresisRundownActive = FALSE;
    State->GfxOffHysteresisWorkQueued = 0L;
    State->GfxOffHysteresisRetryCount = 0u;
    Bc250PhxGfxOffHystInit(&State->GfxOffHyst);
    Bc250PhxGfxOffHystBeginClose(&State->GfxOffHyst);
    State->GfxOffHysteresisWorkItem =
        (State->Device != NULL && State->Device->PhysicalDeviceObject != NULL)
            ? IoAllocateWorkItem(State->Device->PhysicalDeviceObject)
            : NULL;
}

void
PhoenixGfxOffHysteresisFree(_Inout_ PHOENIX_KMD_STATE *State)
{
    if (State == NULL) {
        return;
    }
    if (State->GfxOffHysteresisWorkItem != NULL) {
        IoFreeWorkItem(State->GfxOffHysteresisWorkItem);
        State->GfxOffHysteresisWorkItem = NULL;
    }
}

void
PhoenixGfxOffHysteresisOpen(_Inout_ PHOENIX_KMD_STATE *State)
{
    if (State == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    (void)KeWaitForSingleObject(&State->GfxOffHysteresisMutex, Executive, KernelMode, FALSE, NULL);
    Bc250PhxGfxOffHystInit(&State->GfxOffHyst);
    State->GfxOffHysteresisRetryCount = 0u;
    (void)InterlockedExchange(&State->GfxOffHysteresisWorkQueued, 0L);
    ExReInitializeRundownProtection(&State->GfxOffHysteresisRundown);
    State->GfxOffHysteresisRundownActive = TRUE;
    KeReleaseMutex(&State->GfxOffHysteresisMutex, FALSE);
}

void
PhoenixGfxOffHysteresisFlushAndRelease(_Inout_ PHOENIX_KMD_STATE *State,
                                       BOOLEAN ReleaseHold)
{
    uint32_t wasHeld = 0u;

    if (State == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }

    /* 1. Close state machine under mutex so no caller or workitem arms a new timer. */
    (void)KeWaitForSingleObject(&State->GfxOffHysteresisMutex, Executive, KernelMode, FALSE, NULL);
    Bc250PhxGfxOffHystBeginClose(&State->GfxOffHyst);
    KeReleaseMutex(&State->GfxOffHysteresisMutex, FALSE);

    /* 2. Cancel pending timer, flush in-flight DPCs, and drain active flushes + workitem. */
    (void)KeCancelTimer(&State->GfxOffHysteresisTimer);
    KeFlushQueuedDpcs();
    if (State->GfxOffHysteresisRundownActive) {
        ExWaitForRundownProtectionRelease(&State->GfxOffHysteresisRundown);
        State->GfxOffHysteresisRundownActive = FALSE;
    }
    (void)InterlockedExchange(&State->GfxOffHysteresisWorkQueued, 0L);

    /* 3. Clear held flag and optionally release the GFXOFF refcount back to SMU. */
    (void)KeWaitForSingleObject(&State->GfxOffHysteresisMutex, Executive, KernelMode, FALSE, NULL);
    Bc250PhxGfxOffHystFinishClose(&State->GfxOffHyst, &wasHeld);
    if (ReleaseHold && wasHeld != 0u && State->Adapter != NULL) {
        (void)nagi_phx_gfx_off_control(State->Adapter, true);
    }
    KeReleaseMutex(&State->GfxOffHysteresisMutex, FALSE);
}

int
PhoenixHostFlushGartTlb(_Inout_ PHOENIX_KMD_STATE *State)
{
    int mmRc;
    int gfxRc;

    if (State == NULL || State->Adapter == NULL) {
        return NAGI_PHX_OK;
    }
    if (InterlockedCompareExchange(&State->Phase, 0L, 0L) != (LONG)PHOENIX_PHASE_STARTED) {
        return NAGI_PHX_OK;
    }
    mmRc = nagi_phx_addr_flush_gpu_tlb(State->Adapter, 0u, NAGI_PHX_HUB_MM0, 17u);
    if (State->RuntimeGfxOffAllowed) {
        if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
            return (mmRc != NAGI_PHX_OK) ? mmRc : NAGI_PHX_ERR_IRQL;
        }
        if (!ExAcquireRundownProtection(&State->GfxOffHysteresisRundown)) {
            if (InterlockedCompareExchange(&State->Phase, 0L, 0L) != (LONG)PHOENIX_PHASE_STARTED) {
                return mmRc;
            }
            return (mmRc != NAGI_PHX_OK) ? mmRc : NAGI_PHX_ERR_NOT_READY;
        }

        /* Fast path: 100 ms Linux-style GFXOFF hysteresis (AMD_GFX_OFF_DELAY_MS).
         * Active GART TLB flush bursts acquire DisallowGfxOff once, keep ZERO SMU
         * mailbox traffic while active, and release via deferred workitem after 100 ms quiet. */
        if (State->GfxOffHysteresisWorkItem != NULL) {
            uint32_t needAcquire = 0u;
            uint32_t needArmTimer = 0u;
            int hystRc;

            (void)KeWaitForSingleObject(&State->GfxOffHysteresisMutex, Executive, KernelMode, FALSE, NULL);
            if (!State->RuntimeGfxOffAllowed ||
                State->Adapter == NULL ||
                InterlockedCompareExchange(&State->Phase, 0L, 0L) != (LONG)PHOENIX_PHASE_STARTED)
            {
                KeReleaseMutex(&State->GfxOffHysteresisMutex, FALSE);
                ExReleaseRundownProtection(&State->GfxOffHysteresisRundown);
                return mmRc;
            }

            hystRc = Bc250PhxGfxOffHystBegin(&State->GfxOffHyst,
                                             (uint64_t)KeQueryInterruptTime(),
                                             &needAcquire,
                                             &needArmTimer);
            if (hystRc != BC250_PHX_POWER_OK) {
                KeReleaseMutex(&State->GfxOffHysteresisMutex, FALSE);
                ExReleaseRundownProtection(&State->GfxOffHysteresisRundown);
                return (mmRc != NAGI_PHX_OK) ? mmRc : NAGI_PHX_ERR_NOT_READY;
            }

            if (needAcquire != 0u) {
                int disRc = nagi_phx_gfx_off_control(State->Adapter, false);
                if (disRc != NAGI_PHX_OK) {
                    KeReleaseMutex(&State->GfxOffHysteresisMutex, FALSE);
                    ExReleaseRundownProtection(&State->GfxOffHysteresisRundown);
                    return (mmRc != NAGI_PHX_OK) ? mmRc : disRc;
                }
                Bc250PhxGfxOffHystCommitAcquire(&State->GfxOffHyst);
            }
            State->GfxOffHysteresisRetryCount = 0u;
            if (needArmTimer != 0u) {
                PhoenixGfxOffHysteresisArmTimerLocked(State, BC250_PHX_GFXOFF_DELAY_100NS);
            }

            /* Run GFXHUB0 VMID0 ENG17 flush while holding GfxOffHysteresisMutex so the
             * deferred workitem cannot release GFXOFF while this GC MMIO flush is in flight. */
            gfxRc = nagi_phx_addr_flush_gpu_tlb(State->Adapter, 0u, NAGI_PHX_HUB_GFX0, 17u);
            KeReleaseMutex(&State->GfxOffHysteresisMutex, FALSE);
            ExReleaseRundownProtection(&State->GfxOffHysteresisRundown);
            return (mmRc != NAGI_PHX_OK) ? mmRc : gfxRc;
        }

        /* Fallback if pre-allocated workitem was unavailable: rundown-protected synchronous bracket. */
        {
            int disRc;
            int relRc;

            (void)KeWaitForSingleObject(&State->GfxOffHysteresisMutex, Executive, KernelMode, FALSE, NULL);
            if (!State->RuntimeGfxOffAllowed ||
                State->Adapter == NULL ||
                State->GfxOffHyst.Closing != 0u ||
                InterlockedCompareExchange(&State->Phase, 0L, 0L) != (LONG)PHOENIX_PHASE_STARTED)
            {
                KeReleaseMutex(&State->GfxOffHysteresisMutex, FALSE);
                ExReleaseRundownProtection(&State->GfxOffHysteresisRundown);
                return mmRc;
            }

            disRc = nagi_phx_gfx_off_control(State->Adapter, false);
            if (disRc != NAGI_PHX_OK) {
                KeReleaseMutex(&State->GfxOffHysteresisMutex, FALSE);
                ExReleaseRundownProtection(&State->GfxOffHysteresisRundown);
                return (mmRc != NAGI_PHX_OK) ? mmRc : disRc;
            }
            gfxRc = nagi_phx_addr_flush_gpu_tlb(State->Adapter, 0u, NAGI_PHX_HUB_GFX0, 17u);
            relRc = nagi_phx_gfx_off_control(State->Adapter, true);
            KeReleaseMutex(&State->GfxOffHysteresisMutex, FALSE);
            ExReleaseRundownProtection(&State->GfxOffHysteresisRundown);
            if (mmRc != NAGI_PHX_OK) {
                return mmRc;
            }
            if (gfxRc != NAGI_PHX_OK) {
                return gfxRc;
            }
            return relRc;
        }
    }
    gfxRc = nagi_phx_addr_flush_gpu_tlb(State->Adapter, 0u, NAGI_PHX_HUB_GFX0, 17u);
    if (mmRc != NAGI_PHX_OK) {
        return mmRc;
    }
    if (gfxRc != NAGI_PHX_OK && gfxRc != NAGI_PHX_ERR_NOT_READY) {
        return gfxRc;
    }
    return NAGI_PHX_OK;
}

NTSTATUS
PhoenixHostMapOsAperture(_Inout_ PHOENIX_KMD_STATE *State,
                         SIZE_T OffsetInPages,
                         SIZE_T NumberOfPages,
                         _In_opt_ const MDL *Mdl,
                         SIZE_T MdlOffsetInPages,
                         BOOLEAN Unmap)
{
    ULONGLONG totalGartPages;
    SIZE_T aperturePages;
    ULONGLONG basePage;
    const PFN_NUMBER *pfns;
    volatile ULONGLONG *ptes;
    ULONGLONG dummyPa;
    ULONGLONG dummyPte;
    SIZE_T i;
    KIRQL oldIrql;
    int flushRc;

    if (State == NULL || NumberOfPages == 0u) {
        return STATUS_INVALID_PARAMETER;
    }
    if (State->OsApertureGartOffset == 0ULL ||
        State->OsApertureBytes == 0ULL ||
        State->Inventory.gart_size == 0ULL)
    {
        return STATUS_INVALID_DEVICE_STATE;
    }
    aperturePages = (SIZE_T)(State->OsApertureBytes >> 12);
    if (OffsetInPages >= aperturePages || NumberOfPages > (aperturePages - OffsetInPages)) {
        return STATUS_INVALID_PARAMETER;
    }
    totalGartPages = State->Inventory.gart_size >> 12;
    basePage = (State->OsApertureGartOffset >> 12) + (ULONGLONG)OffsetInPages;
    if (basePage >= totalGartPages || (ULONGLONG)NumberOfPages > (totalGartPages - basePage)) {
        return STATUS_INVALID_PARAMETER;
    }

    pfns = NULL;
    if (!Unmap) {
        PMDL rawMdl;
        SIZE_T mdlPages;

        if (Mdl == NULL) {
            return STATUS_INVALID_PARAMETER;
        }
        rawMdl = (PMDL)(ULONG_PTR)Mdl;
        mdlPages = (SIZE_T)ADDRESS_AND_SIZE_TO_SPAN_PAGES(MmGetMdlVirtualAddress(rawMdl),
                                                          MmGetMdlByteCount(rawMdl));
        if (MdlOffsetInPages >= mdlPages || NumberOfPages > (mdlPages - MdlOffsetInPages)) {
            return STATUS_INVALID_PARAMETER;
        }
        pfns = MmGetMdlPfnArray(rawMdl);
        if (pfns == NULL) {
            return STATUS_INVALID_PARAMETER;
        }
        for (i = 0u; i < NumberOfPages; i++) {
            ULONGLONG pfn = (ULONGLONG)pfns[MdlOffsetInPages + i];
            if (pfn == 0ULL || pfn >= (BC250_PHX_DMA_PA_LIMIT >> 12)) {
                return STATUS_ACCESS_DENIED;
            }
        }
    }

    KeAcquireSpinLock(&State->BoLock, &oldIrql);
    if (State->GartPdBo.cpu_va == NULL ||
        State->GartPdBo.size < (totalGartPages * sizeof(ULONGLONG)))
    {
        KeReleaseSpinLock(&State->BoLock, oldIrql);
        return STATUS_DEVICE_NOT_READY;
    }
    ptes = (volatile ULONGLONG *)State->GartPdBo.cpu_va;

    if (Unmap) {
        dummyPa = (State->DummyBo.phys_addr != 0ULL)
                      ? State->DummyBo.phys_addr
                      : State->Inventory.dummy_page_pa;
        if (dummyPa == 0ULL) {
            KeReleaseSpinLock(&State->BoLock, oldIrql);
            return STATUS_DEVICE_NOT_READY;
        }
        dummyPte = (dummyPa & ~0xFFFULL) | PHOENIX_GART_PTE_SYS_FLAGS;
        for (i = 0u; i < NumberOfPages; i++) {
            ptes[basePage + i] = dummyPte;
        }
    } else {
        for (i = 0u; i < NumberOfPages; i++) {
            ULONGLONG pagePa = ((ULONGLONG)pfns[MdlOffsetInPages + i]) << 12;
            ptes[basePage + i] = (pagePa & ~0xFFFULL) | PHOENIX_GART_PTE_SYS_FLAGS;
        }
    }

    PhoenixHostFlushCacheLines((const void *)&ptes[basePage],
                               NumberOfPages * sizeof(ULONGLONG));
    KeMemoryBarrier();
    KeReleaseSpinLock(&State->BoLock, oldIrql);

    flushRc = PhoenixHostFlushGartTlb(State);
    if (flushRc != NAGI_PHX_OK) {
        return (NTSTATUS)Bc250PhxErrorToNtStatus(flushRc);
    }
    return STATUS_SUCCESS;
}

NTSTATUS
PhoenixHostProgramOsAperturePages(_Inout_ PHOENIX_KMD_STATE *State,
                                  SIZE_T OffsetInPages,
                                  SIZE_T NumberOfPages,
                                  _In_reads_opt_(NumberOfPages) const uint64_t *PagePas,
                                  ULONGLONG DummyPagePa,
                                  BOOLEAN CacheCoherent,
                                  BOOLEAN IsUnmap)
{
    ULONGLONG totalGartPages;
    SIZE_T aperturePages;
    ULONGLONG basePage;
    volatile ULONGLONG *ptes;
    ULONGLONG dummyPa;
    ULONGLONG dummyPte;
    SIZE_T i;
    KIRQL oldIrql;
    int flushRc;

    UNREFERENCED_PARAMETER(CacheCoherent);

    if (State == NULL || NumberOfPages == 0u) {
        return STATUS_INVALID_PARAMETER;
    }
    if (State->OsApertureGartOffset == 0ULL ||
        State->OsApertureBytes == 0ULL ||
        State->Inventory.gart_size == 0ULL)
    {
        return STATUS_INVALID_DEVICE_STATE;
    }
    aperturePages = (SIZE_T)(State->OsApertureBytes >> 12);
    if (OffsetInPages >= aperturePages || NumberOfPages > (aperturePages - OffsetInPages)) {
        return STATUS_INVALID_PARAMETER;
    }
    totalGartPages = State->Inventory.gart_size >> 12;
    basePage = (State->OsApertureGartOffset >> 12) + (ULONGLONG)OffsetInPages;
    if (basePage >= totalGartPages || (ULONGLONG)NumberOfPages > (totalGartPages - basePage)) {
        return STATUS_INVALID_PARAMETER;
    }

    if (IsUnmap) {
        if (DummyPagePa != 0ULL &&
            ((DummyPagePa & 0xFFFULL) != 0ULL || DummyPagePa >= BC250_PHX_DMA_PA_LIMIT))
        {
            return STATUS_ACCESS_DENIED;
        }
    } else {
        if (PagePas == NULL) {
            return STATUS_INVALID_PARAMETER;
        }
        for (i = 0u; i < NumberOfPages; i++) {
            uint64_t pa = PagePas[i];
            if (pa == 0ULL || (pa & 0xFFFULL) != 0ULL || pa >= BC250_PHX_DMA_PA_LIMIT) {
                return STATUS_ACCESS_DENIED;
            }
        }
    }

    KeAcquireSpinLock(&State->BoLock, &oldIrql);
    if (State->GartPdBo.cpu_va == NULL ||
        State->GartPdBo.size < (totalGartPages * sizeof(ULONGLONG)))
    {
        KeReleaseSpinLock(&State->BoLock, oldIrql);
        return STATUS_DEVICE_NOT_READY;
    }
    ptes = (volatile ULONGLONG *)State->GartPdBo.cpu_va;

    if (IsUnmap) {
        dummyPa = (State->DummyBo.phys_addr != 0ULL)
                      ? State->DummyBo.phys_addr
                      : ((State->Inventory.dummy_page_pa != 0ULL)
                             ? State->Inventory.dummy_page_pa
                             : DummyPagePa);
        if (dummyPa == 0ULL) {
            KeReleaseSpinLock(&State->BoLock, oldIrql);
            return STATUS_DEVICE_NOT_READY;
        }
        dummyPte = (dummyPa & ~0xFFFULL) | PHOENIX_GART_PTE_SYS_FLAGS;
        for (i = 0u; i < NumberOfPages; i++) {
            ptes[basePage + i] = dummyPte;
        }
    } else {
        for (i = 0u; i < NumberOfPages; i++) {
            ptes[basePage + i] = (PagePas[i] & ~0xFFFULL) | PHOENIX_GART_PTE_SYS_FLAGS;
        }
    }

    PhoenixHostFlushCacheLines((const void *)&ptes[basePage],
                               NumberOfPages * sizeof(ULONGLONG));
    KeMemoryBarrier();
    KeReleaseSpinLock(&State->BoLock, oldIrql);

    flushRc = PhoenixHostFlushGartTlb(State);
    if (flushRc != NAGI_PHX_OK) {
        return (NTSTATUS)Bc250PhxErrorToNtStatus(flushRc);
    }
    return STATUS_SUCCESS;
}

static BOOLEAN
PhoenixHostHasAdlCallbacks(_In_opt_ const BC250_DEVICE *Device)
{
    if (Device == NULL) {
        return FALSE;
    }
    if (Device->Dxgk.Size < RTL_SIZEOF_THROUGH_FIELD(DXGKRNL_INTERFACE, DxgkCbFreeAdl)) {
        return FALSE;
    }
    return (Device->Dxgk.DxgkCbCreatePhysicalMemoryObject != NULL &&
            Device->Dxgk.DxgkCbDestroyPhysicalMemoryObject != NULL &&
            Device->Dxgk.DxgkCbMapPhysicalMemory != NULL &&
            Device->Dxgk.DxgkCbUnmapPhysicalMemory != NULL &&
            Device->Dxgk.DxgkCbAllocateAdl != NULL &&
            Device->Dxgk.DxgkCbFreeAdl != NULL)
               ? TRUE
               : FALSE;
}

static void
PhoenixHostReleaseAdlBacking(_In_opt_ const BC250_DEVICE *Device,
                             _In_opt_ HANDLE PhysMemObj,
                             _In_opt_ HANDLE AdapterMemObj,
                             _In_opt_ DXGK_ADL *Adl,
                             _In_opt_ PVOID MappedVa,
                             SIZE_T AllocBytes)
{
    if (Device == NULL) {
        return;
    }
    if (Adl != NULL && AdapterMemObj != NULL && Device->Dxgk.DxgkCbFreeAdl != NULL) {
        DXGKARGCB_FREE_ADL freeAdlArgs;

        RtlZeroMemory(&freeAdlArgs, sizeof(freeAdlArgs));
        freeAdlArgs.hAdapterMemoryObject = AdapterMemObj;
        freeAdlArgs.pAdl = Adl;
        Device->Dxgk.DxgkCbFreeAdl(&freeAdlArgs);
    }
    if (MappedVa != NULL && PhysMemObj != NULL && AllocBytes > 0u &&
        Device->Dxgk.DxgkCbUnmapPhysicalMemory != NULL)
    {
        DXGKARGCB_UNMAP_PHYSICAL_MEMORY unmapArgs;

        RtlZeroMemory(&unmapArgs, sizeof(unmapArgs));
        unmapArgs.hPhysicalMemoryObject = PhysMemObj;
        unmapArgs.pBaseAddress = MappedVa;
        unmapArgs.Size = AllocBytes;
        Device->Dxgk.DxgkCbUnmapPhysicalMemory(&unmapArgs);
    }
    if (PhysMemObj != NULL && Device->Dxgk.DxgkCbDestroyPhysicalMemoryObject != NULL) {
        DXGKARGCB_DESTROY_PHYSICAL_MEMORY_OBJECT destroyArgs;

        RtlZeroMemory(&destroyArgs, sizeof(destroyArgs));
        destroyArgs.hPhysicalMemoryObject = PhysMemObj;
        destroyArgs.hAdapterMemoryObject = AdapterMemObj;
        Device->Dxgk.DxgkCbDestroyPhysicalMemoryObject(&destroyArgs);
    }
}

static void
PhoenixHostFreeBoBacking(_Inout_opt_ PHOENIX_KMD_STATE *State,
                         _In_ const NagiPhxDmaBo *Bo,
                         BOOLEAN AlreadyFlushed)
{
    PHOENIX_BO_HANDLE *hdr;
    BOOLEAN needTlbFlush;
    KIRQL oldIrql;

    if (Bo == NULL || Bo->handle == NULL) {
        return;
    }
    needTlbFlush = FALSE;
    if (State != NULL) {
        KeAcquireSpinLock(&State->BoLock, &oldIrql);
        if (Bo->handle == State->GartPdBo.handle) {
            State->GartPdBo.cpu_va = NULL;
            State->GartPdBo.handle = NULL;
        } else if (Bo->in_system && !AlreadyFlushed) {
            PhoenixHostWriteGartPtesLocked(State, Bo, TRUE, TRUE);
            needTlbFlush = TRUE;
        }
        KeReleaseSpinLock(&State->BoLock, oldIrql);
        if (Bo->in_system &&
            needTlbFlush &&
            InterlockedCompareExchange(&State->Phase, 0L, 0L) == (LONG)PHOENIX_PHASE_STARTED)
        {
            int flushRc;

            flushRc = PhoenixHostFlushGartTlb(State);
            if (flushRc != NAGI_PHX_OK) {
                KeAcquireSpinLock(&State->BoLock, &oldIrql);
                (void)Bc250PhxHostBoLedgerSetQuarantine(&State->BoLedger, 1);
                KeReleaseSpinLock(&State->BoLock, oldIrql);
                PhoenixHostRecordFault(State, "flush_gart_tlb", flushRc);
                /* Do not free physical pages back to Windows while GPU TLBs may still
                 * reference them; quarantine/leak backing safely until reset/reboot. */
                return;
            }
        }
    }

    hdr = (PHOENIX_BO_HANDLE *)Bo->handle;
    if (hdr->Magic != PHOENIX_BO_HANDLE_MAGIC) {
        return;
    }
    hdr->Magic = 0u;
    if (hdr->IsSystem) {
        if (hdr->UsedAdl && State != NULL && State->Device != NULL) {
            PhoenixHostReleaseAdlBacking(State->Device,
                                         hdr->PhysMemObj,
                                         hdr->AdapterMemObj,
                                         hdr->Adl,
                                         hdr->BackingVa,
                                         hdr->AllocBytes);
        }
    } else if (hdr->MappedIo && hdr->BackingVa != NULL && hdr->AllocBytes > 0u) {
        MmUnmapIoSpace(hdr->BackingVa, hdr->AllocBytes);
    }
    ExFreePoolWithTag(hdr, PHOENIX_KMD_TAG);
}

static int
PhoenixHostAllocSystemBo(_Inout_ PHOENIX_KMD_STATE *State,
                         uint64_t ReqSize,
                         ULONGLONG AllocBytes,
                         uint32_t Align,
                         ULONGLONG EffAlign,
                         uint32_t Domain,
                         _Out_ NagiPhxDmaBo *OutBo)
{
    PHOENIX_BO_HANDLE *hdr;
    DXGKARGCB_CREATE_PHYSICAL_MEMORY_OBJECT createArgs;
    DXGKARGCB_MAP_PHYSICAL_MEMORY mapArgs;
    DXGKARGCB_ALLOCATE_ADL adlArgs;
    NTSTATUS st;
    HANDLE physMemObj;
    HANDLE adapterMemObj;
    DXGK_ADL *adl;
    PVOID cpuVa;
    ULONGLONG dmaAddr;
    ULONGLONG gpuMc;
    NagiPhxDmaBo bo;
    KIRQL oldIrql;
    int rc;

    RtlZeroMemory(OutBo, sizeof(*OutBo));
    if (!PhoenixHostHasAdlCallbacks(State->Device)) {
        GuardLog("phx: sys bo refused: no WDDM 2.9 ADL callbacks");
        return NAGI_PHX_ERR_NOTSUPP;
    }

    physMemObj = NULL;
    adapterMemObj = NULL;
    adl = NULL;
    cpuVa = NULL;

    hdr = (PHOENIX_BO_HANDLE *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                               sizeof(*hdr),
                                               PHOENIX_KMD_TAG);
    if (hdr == NULL) {
        return NAGI_PHX_ERR_NOMEM;
    }

    RtlZeroMemory(&createArgs, sizeof(createArgs));
    createArgs.hAdapter = State->Device->Dxgk.DeviceHandle;
    createArgs.Size = (SIZE_T)AllocBytes;
    createArgs.Type = DXGK_PHYSICAL_MEMORY_TYPE_CONTIGUOUS_MEMORY;
    createArgs.CacheType = DXGK_MEMORY_CACHING_TYPE_CACHED;
    createArgs.ContiguousMemory.LowestAcceptableAddress.QuadPart = 0;
    createArgs.ContiguousMemory.HighestAcceptableAddress.QuadPart = (LONGLONG)(BC250_PHX_DMA_PA_LIMIT - 1ULL);
    createArgs.ContiguousMemory.BoundaryAddressMultiple.QuadPart = 0;

    st = State->Device->Dxgk.DxgkCbCreatePhysicalMemoryObject(&createArgs);
    if (!NT_SUCCESS(st) ||
        createArgs.hPhysicalMemoryObject == NULL ||
        createArgs.hAdapterMemoryObject == NULL)
    {
        if (createArgs.hPhysicalMemoryObject != NULL) {
            PhoenixHostReleaseAdlBacking(State->Device,
                                         createArgs.hPhysicalMemoryObject,
                                         createArgs.hAdapterMemoryObject,
                                         NULL,
                                         NULL,
                                         0u);
        }
        ExFreePoolWithTag(hdr, PHOENIX_KMD_TAG);
        return NAGI_PHX_ERR_NOMEM;
    }
    physMemObj = createArgs.hPhysicalMemoryObject;
    adapterMemObj = createArgs.hAdapterMemoryObject;

    RtlZeroMemory(&mapArgs, sizeof(mapArgs));
    mapArgs.hPhysicalMemoryObject = physMemObj;
    mapArgs.AccessMode = DXGK_ACCESS_MODE_KERNEL_MODE;
    mapArgs.Offset = 0u;
    mapArgs.Size = (SIZE_T)AllocBytes;
    st = State->Device->Dxgk.DxgkCbMapPhysicalMemory(&mapArgs);
    if (!NT_SUCCESS(st) || mapArgs.pMappedAddress == NULL) {
        PhoenixHostReleaseAdlBacking(State->Device,
                                     physMemObj,
                                     adapterMemObj,
                                     NULL,
                                     NULL,
                                     0u);
        ExFreePoolWithTag(hdr, PHOENIX_KMD_TAG);
        return NAGI_PHX_ERR_NOMEM;
    }
    cpuVa = mapArgs.pMappedAddress;

    RtlZeroMemory(&adlArgs, sizeof(adlArgs));
    adlArgs.hAdapterMemoryObject = adapterMemObj;
    adlArgs.Offset = 0u;
    adlArgs.Size = (SIZE_T)AllocBytes;
    adlArgs.Flags.RequireContiguous = 1u;
    st = State->Device->Dxgk.DxgkCbAllocateAdl(&adlArgs);
    if (!NT_SUCCESS(st) || adlArgs.pAdl == NULL) {
        PhoenixHostReleaseAdlBacking(State->Device,
                                     physMemObj,
                                     adapterMemObj,
                                     NULL,
                                     cpuVa,
                                     (SIZE_T)AllocBytes);
        ExFreePoolWithTag(hdr, PHOENIX_KMD_TAG);
        return NAGI_PHX_ERR_NOMEM;
    }
    adl = adlArgs.pAdl;

    if (adl->Flags.Reserved != 0u ||
        adl->PageCount == 0u ||
        ((ULONGLONG)adl->PageCount * BC250_PHX_DMA_PAGE_BYTES) < AllocBytes)
    {
        PhoenixHostReleaseAdlBacking(State->Device,
                                     physMemObj,
                                     adapterMemObj,
                                     adl,
                                     cpuVa,
                                     (SIZE_T)AllocBytes);
        ExFreePoolWithTag(hdr, PHOENIX_KMD_TAG);
        return NAGI_PHX_ERR_NOMEM;
    }

    if (adl->Flags.Contiguous != 0u) {
        if (adl->BasePageNumber == 0u ||
            (ULONGLONG)adl->BasePageNumber >= (BC250_PHX_DMA_PA_LIMIT >> 12))
        {
            PhoenixHostReleaseAdlBacking(State->Device,
                                         physMemObj,
                                         adapterMemObj,
                                         adl,
                                         cpuVa,
                                         (SIZE_T)AllocBytes);
            ExFreePoolWithTag(hdr, PHOENIX_KMD_TAG);
            return NAGI_PHX_ERR_NOMEM;
        }
        dmaAddr = ((ULONGLONG)adl->BasePageNumber) << 12;
    } else {
        uint64_t validatedPa;

        validatedPa = 0ULL;
        if (adl->Pages == NULL ||
            nagi_phx_addr_validate_contiguous_dma_pages((const uint64_t *)adl->Pages,
                                                        adl->PageCount,
                                                        0u,
                                                        AllocBytes,
                                                        &validatedPa) != NAGI_PHX_OK)
        {
            PhoenixHostReleaseAdlBacking(State->Device,
                                         physMemObj,
                                         adapterMemObj,
                                         adl,
                                         cpuVa,
                                         (SIZE_T)AllocBytes);
            ExFreePoolWithTag(hdr, PHOENIX_KMD_TAG);
            return NAGI_PHX_ERR_NOMEM;
        }
        dmaAddr = (ULONGLONG)validatedPa;
    }

    if (dmaAddr == 0ULL ||
        (dmaAddr & (BC250_PHX_DMA_PAGE_BYTES - 1ULL)) != 0ULL ||
        dmaAddr >= BC250_PHX_DMA_PA_LIMIT ||
        AllocBytes > (BC250_PHX_DMA_PA_LIMIT - dmaAddr))
    {
        PhoenixHostReleaseAdlBacking(State->Device,
                                     physMemObj,
                                     adapterMemObj,
                                     adl,
                                     cpuVa,
                                     (SIZE_T)AllocBytes);
        ExFreePoolWithTag(hdr, PHOENIX_KMD_TAG);
        return NAGI_PHX_ERR_NOMEM;
    }

    RtlZeroMemory(cpuVa, (SIZE_T)AllocBytes);

    hdr->Magic = PHOENIX_BO_HANDLE_MAGIC;
    hdr->Domain = Domain;
    hdr->IsSystem = TRUE;
    hdr->MappedIo = FALSE;
    hdr->UsedAdl = TRUE;
    hdr->BackingVa = cpuVa;
    hdr->AllocBytes = (SIZE_T)AllocBytes;
    hdr->PhysAddr.QuadPart = (LONGLONG)dmaAddr;
    hdr->PhysMemObj = physMemObj;
    hdr->AdapterMemObj = adapterMemObj;
    hdr->Adl = adl;

    {
        ULONGLONG kernelGartSize;

        kernelGartSize = State->Inventory.gart_size;
        if (State->OsApertureGartOffset != 0ULL && State->OsApertureGartOffset < kernelGartSize) {
            kernelGartSize = State->OsApertureGartOffset;
        }
        KeAcquireSpinLock(&State->BoLock, &oldIrql);
        if (!PhoenixHostFindFreeRangeLocked(State,
                                            State->Inventory.gart_start,
                                            kernelGartSize,
                                            AllocBytes,
                                            EffAlign,
                                            &gpuMc))
        {
            KeReleaseSpinLock(&State->BoLock, oldIrql);
            PhoenixHostReleaseAdlBacking(State->Device,
                                         physMemObj,
                                         adapterMemObj,
                                         adl,
                                         cpuVa,
                                         (SIZE_T)AllocBytes);
            ExFreePoolWithTag(hdr, PHOENIX_KMD_TAG);
            return NAGI_PHX_ERR_NOMEM;
        }
    }
    hdr->GpuMcAddr = gpuMc;

    RtlZeroMemory(&bo, sizeof(bo));
    bo.handle = hdr;
    bo.cpu_va = cpuVa;
    bo.gpu_mc_addr = gpuMc;
    bo.phys_addr = (uint64_t)dmaAddr;
    bo.size = AllocBytes;
    bo.in_system = true;

    rc = Bc250PhxHostBoLedgerTrackAlloc(&State->BoLedger,
                                        &State->Inventory,
                                        ReqSize,
                                        Align,
                                        Domain,
                                        &bo);
    if (rc == BC250_PHX_HOST_OK) {
        PhoenixHostWriteGartPtesLocked(State, &bo, FALSE, TRUE);
    }
    KeReleaseSpinLock(&State->BoLock, oldIrql);

    if (rc != BC250_PHX_HOST_OK) {
        PhoenixHostReleaseAdlBacking(State->Device,
                                     physMemObj,
                                     adapterMemObj,
                                     adl,
                                     cpuVa,
                                     (SIZE_T)AllocBytes);
        ExFreePoolWithTag(hdr, PHOENIX_KMD_TAG);
        return (rc == BC250_PHX_HOST_ERR_CONFLICT) ? NAGI_PHX_ERR_BUSY : NAGI_PHX_ERR_NOMEM;
    }

    if (InterlockedCompareExchange(&State->Phase, 0L, 0L) == (LONG)PHOENIX_PHASE_STARTED) {
        int flushRc;

        flushRc = PhoenixHostFlushGartTlb(State);
        if (flushRc != NAGI_PHX_OK) {
            NagiPhxDmaBo unusedBo;
            uint32_t action;

            RtlZeroMemory(&unusedBo, sizeof(unusedBo));
            action = BC250_PHX_BO_ACTION_NONE;
            KeAcquireSpinLock(&State->BoLock, &oldIrql);
            PhoenixHostWriteGartPtesLocked(State, &bo, TRUE, TRUE);
            (void)Bc250PhxHostBoLedgerSetQuarantine(&State->BoLedger, 1);
            (void)Bc250PhxHostBoLedgerRequestFree(&State->BoLedger, bo.handle, &unusedBo, &action);
            KeReleaseSpinLock(&State->BoLock, oldIrql);
            PhoenixHostRecordFault(State, "flush_gart_tlb", flushRc);
            return flushRc;
        }
    }

    *OutBo = bo;
    return NAGI_PHX_OK;
}

static int
PhoenixHostAllocVramBo(_Inout_ PHOENIX_KMD_STATE *State,
                       uint64_t ReqSize,
                       ULONGLONG AllocBytes,
                       uint32_t Align,
                       ULONGLONG EffAlign,
                       uint32_t Domain,
                       _Out_ NagiPhxDmaBo *OutBo)
{
    ULONGLONG topReserve;
    ULONGLONG usableVram;
    ULONG attempt;

    if (State->Inventory.vram_size == 0ULL) {
        return NAGI_PHX_ERR_NOMEM;
    }
    topReserve = State->UmaTopReserved;
    if (topReserve < BC250_PHX_UMA_MIN_TOP_RESERVED) {
        topReserve = BC250_PHX_UMA_MIN_TOP_RESERVED;
    }
    if (State->Inventory.vram_size <= topReserve) {
        return NAGI_PHX_ERR_NOMEM;
    }
    usableVram = State->Inventory.vram_size - topReserve;
    if (State->UmaCpuVisibleBytes > 0ULL && State->UmaCpuVisibleBytes < usableVram) {
        usableVram = State->UmaCpuVisibleBytes;
    }
    if (State->UmaVerdict != BC250_PHX_UMA_VERDICT_FULL_CARVEOUT_3SEG &&
        State->Bar0Len > 0ULL &&
        State->Bar0Len < usableVram)
    {
        usableVram = State->Bar0Len;
    }
    /* Once WDDM is live, VidMm owns [DisplayReservationEnd, VramLength - VramTopReserved);
     * never allow a post-start kernel VRAM allocation to intrude past DisplayReservationEnd. */
    if (State->LiveWddmActive &&
        State->Device != NULL &&
        State->Device->DisplayReservationEnd < usableVram)
    {
        usableVram = State->Device->DisplayReservationEnd;
    }

    for (attempt = 0u; attempt < PHOENIX_HOST_VRAM_RETRIES; attempt++) {
        PHOENIX_BO_HANDLE *hdr;
        PHYSICAL_ADDRESS cpuPa;
        ULONGLONG gpuMc;
        ULONGLONG vramOff;
        ULONGLONG vramPa;
        PVOID cpuVa;
        NagiPhxDmaBo bo;
        KIRQL oldIrql;
        int rc;

        KeAcquireSpinLock(&State->BoLock, &oldIrql);
        if (!PhoenixHostFindFreeRangeLocked(State,
                                            State->Inventory.vram_start,
                                            usableVram,
                                            AllocBytes,
                                            EffAlign,
                                            &gpuMc))
        {
            KeReleaseSpinLock(&State->BoLock, oldIrql);
            return NAGI_PHX_ERR_NOMEM;
        }
        KeReleaseSpinLock(&State->BoLock, oldIrql);

        vramOff = gpuMc - State->Inventory.vram_start;
        vramPa = 0ULL;
        if (State->Inventory.vram_base_offset != 0ULL) {
            if (vramOff > (~0ULL - State->Inventory.vram_base_offset)) {
                return NAGI_PHX_ERR_OVERFLOW;
            }
            vramPa = State->Inventory.vram_base_offset + vramOff;
        }

        if (State->Bar0Phys.QuadPart != 0 &&
            vramOff <= State->Bar0Len &&
            AllocBytes <= (State->Bar0Len - vramOff) &&
            (State->UmaVerdict != BC250_PHX_UMA_VERDICT_FULL_CARVEOUT_3SEG || vramPa == 0ULL))
        {
            cpuPa.QuadPart = State->Bar0Phys.QuadPart + (LONGLONG)vramOff;
        } else if (vramPa != 0ULL) {
            cpuPa.QuadPart = (LONGLONG)vramPa;
        } else {
            return NAGI_PHX_ERR_NOMEM;
        }

        hdr = (PHOENIX_BO_HANDLE *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                                   sizeof(*hdr),
                                                   PHOENIX_KMD_TAG);
        if (hdr == NULL) {
            return NAGI_PHX_ERR_NOMEM;
        }

        cpuVa = MmMapIoSpaceEx(cpuPa, (SIZE_T)AllocBytes, PAGE_READWRITE | PAGE_NOCACHE);
        if (cpuVa == NULL) {
            ExFreePoolWithTag(hdr, PHOENIX_KMD_TAG);
            return NAGI_PHX_ERR_NOMEM;
        }
        PhoenixHostZeroUncachedVram(cpuVa, (SIZE_T)AllocBytes);

        hdr->Magic = PHOENIX_BO_HANDLE_MAGIC;
        hdr->Domain = Domain;
        hdr->IsSystem = FALSE;
        hdr->MappedIo = TRUE;
        hdr->BackingVa = cpuVa;
        hdr->AllocBytes = (SIZE_T)AllocBytes;
        hdr->PhysAddr = cpuPa;
        hdr->GpuMcAddr = gpuMc;

        RtlZeroMemory(&bo, sizeof(bo));
        bo.handle = hdr;
        bo.cpu_va = cpuVa;
        bo.gpu_mc_addr = gpuMc;
        bo.phys_addr = (vramPa != 0ULL && vramPa < BC250_PHX_VRAM_PA_LIMIT &&
                        AllocBytes <= (BC250_PHX_VRAM_PA_LIMIT - vramPa))
                           ? vramPa
                           : 0ULL;
        bo.size = AllocBytes;
        bo.in_system = false;

        KeAcquireSpinLock(&State->BoLock, &oldIrql);
        rc = Bc250PhxHostBoLedgerTrackAlloc(&State->BoLedger,
                                            &State->Inventory,
                                            ReqSize,
                                            Align,
                                            Domain,
                                            &bo);
        if (rc == BC250_PHX_HOST_OK &&
            bo.gpu_mc_addr >= State->Inventory.vram_start)
        {
            ULONGLONG relStart = bo.gpu_mc_addr - State->Inventory.vram_start;
            if (bo.size <= (~0ULL - relStart)) {
                ULONGLONG relEnd = relStart + bo.size;
                if (relEnd > State->MaxKernelVramEnd) {
                    State->MaxKernelVramEnd = relEnd;
                }
            }
        }
        KeReleaseSpinLock(&State->BoLock, oldIrql);

        if (rc == BC250_PHX_HOST_OK) {
            *OutBo = bo;
            return NAGI_PHX_OK;
        }

        MmUnmapIoSpace(cpuVa, (SIZE_T)AllocBytes);
        ExFreePoolWithTag(hdr, PHOENIX_KMD_TAG);
        if (rc != BC250_PHX_HOST_ERR_CONFLICT) {
            return NAGI_PHX_ERR_NOMEM;
        }
    }

    return NAGI_PHX_ERR_BUSY;
}

int
PhoenixHostAllocDmaBo(_Inout_ PHOENIX_KMD_STATE *State,
                      uint64_t Size,
                      uint32_t Align,
                      uint32_t Domain,
                      _Out_ NagiPhxDmaBo *OutBo)
{
    ULONGLONG effAlign;
    ULONGLONG allocBytes;

    if (OutBo != NULL) {
        RtlZeroMemory(OutBo, sizeof(*OutBo));
    }
    if (State == NULL || OutBo == NULL || Size == 0ULL) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (Domain == 0u ||
        (Domain & ~(BC250_PHX_DMA_DOMAIN_GTT | BC250_PHX_DMA_DOMAIN_VRAM)) != 0u)
    {
        return NAGI_PHX_ERR_INVALID;
    }
    if (Align == 0u) {
        effAlign = BC250_PHX_DMA_PAGE_BYTES;
    } else if (Align < (uint32_t)BC250_PHX_DMA_PAGE_BYTES || (Align & (Align - 1u)) != 0u) {
        return NAGI_PHX_ERR_INVALID;
    } else {
        effAlign = (ULONGLONG)Align;
    }
    if (Size > (PHOENIX_HOST_MAX_BO_BYTES - BC250_PHX_DMA_PAGE_BYTES)) {
        return NAGI_PHX_ERR_NOMEM;
    }
    if (!PhoenixHostAlignUpU64(Size, BC250_PHX_DMA_PAGE_BYTES, &allocBytes)) {
        return NAGI_PHX_ERR_OVERFLOW;
    }

    if ((Domain & BC250_PHX_DMA_DOMAIN_GTT) != 0u) {
        return PhoenixHostAllocSystemBo(State, Size, allocBytes, Align, effAlign, Domain, OutBo);
    }
    return PhoenixHostAllocVramBo(State, Size, allocBytes, Align, effAlign, Domain, OutBo);
}

void
PhoenixHostFreeDmaBo(_Inout_ PHOENIX_KMD_STATE *State,
                     _In_ const NagiPhxDmaBo *Bo)
{
    NagiPhxDmaBo toFree;
    uint32_t action;
    KIRQL curIrql;
    BOOLEAN unsafeIrql;
    BOOLEAN didUnmapAndFlush;
    int flushRc;
    KIRQL oldIrql;
    int rc;

    if (State == NULL || Bo == NULL || Bo->handle == NULL) {
        return;
    }
    RtlZeroMemory(&toFree, sizeof(toFree));
    action = BC250_PHX_BO_ACTION_NONE;
    didUnmapAndFlush = FALSE;
    flushRc = NAGI_PHX_OK;
    curIrql = KeGetCurrentIrql();
    unsafeIrql = (curIrql > APC_LEVEL ||
                  (curIrql > PASSIVE_LEVEL &&
                   (Bo->in_system || PhoenixHostHasAdlCallbacks(State->Device))))
                     ? TRUE
                     : FALSE;

    if (!unsafeIrql &&
        Bo->in_system &&
        InterlockedCompareExchange(&State->Phase, 0L, 0L) == (LONG)PHOENIX_PHASE_STARTED)
    {
        BOOLEAN needFlush;
        ULONG i;

        needFlush = FALSE;
        KeAcquireSpinLock(&State->BoLock, &oldIrql);
        if (Bo->handle != State->GartPdBo.handle) {
            for (i = 0u; i < BC250_PHX_HOST_MAX_BOS; i++) {
                const BC250_PHX_HOST_BO_ENTRY *e;

                e = &State->BoLedger.Entries[i];
                if (e->State == BC250_PHX_BO_SLOT_LIVE && e->Bo.handle == Bo->handle) {
                    PhoenixHostWriteGartPtesLocked(State, &e->Bo, TRUE, TRUE);
                    needFlush = TRUE;
                    break;
                }
            }
        }
        KeReleaseSpinLock(&State->BoLock, oldIrql);

        if (needFlush) {
            flushRc = PhoenixHostFlushGartTlb(State);
            if (flushRc == NAGI_PHX_OK) {
                didUnmapAndFlush = TRUE;
            }
        }
    }

    KeAcquireSpinLock(&State->BoLock, &oldIrql);
    if (unsafeIrql || flushRc != NAGI_PHX_OK) {
        /* Refuse immediate backing release above safe IRQL or after a failed GART TLB
         * flush; arm quarantine so teardown waits until GPU halt is confirmed. */
        (void)Bc250PhxHostBoLedgerSetQuarantine(&State->BoLedger, 1);
    }
    rc = Bc250PhxHostBoLedgerRequestFree(&State->BoLedger, Bo->handle, &toFree, &action);
    KeReleaseSpinLock(&State->BoLock, oldIrql);

    if (unsafeIrql) {
        PhoenixHostRecordFault(State, "free_dma_bo", NAGI_PHX_ERR_IRQL);
        return;
    }
    if (flushRc != NAGI_PHX_OK) {
        PhoenixHostRecordFault(State, "flush_gart_tlb", flushRc);
        return;
    }
    if (rc == BC250_PHX_HOST_OK && action == BC250_PHX_BO_ACTION_FREE_NOW) {
        PhoenixHostFreeBoBacking(State, &toFree, didUnmapAndFlush);
    }
}

void
PhoenixHostReleaseTrackedBos(_Inout_ PHOENIX_KMD_STATE *State,
                             BOOLEAN GpuHaltConfirmed)
{
    NagiPhxDmaBo batch[PHOENIX_HOST_BO_BATCH];
    KIRQL oldIrql;

    if (State == NULL) {
        return;
    }
    KeAcquireSpinLock(&State->BoLock, &oldIrql);
    if (GpuHaltConfirmed) {
        (void)Bc250PhxHostBoLedgerConfirmGpuHalt(&State->BoLedger);
    } else {
        (void)Bc250PhxHostBoLedgerSetQuarantine(&State->BoLedger, 1);
    }
    KeReleaseSpinLock(&State->BoLock, oldIrql);

    for (;;) {
        uint32_t freedCount;
        uint32_t quarNow;
        uint32_t remLive;
        uint32_t i;
        int rc;

        freedCount = 0u;
        quarNow = 0u;
        remLive = 0u;
        KeAcquireSpinLock(&State->BoLock, &oldIrql);
        rc = Bc250PhxHostBoLedgerReleaseAll(&State->BoLedger,
                                           batch,
                                           PHOENIX_HOST_BO_BATCH,
                                           &freedCount,
                                           &quarNow,
                                           &remLive);
        KeReleaseSpinLock(&State->BoLock, oldIrql);
        if (rc != BC250_PHX_HOST_OK) {
            break;
        }
        for (i = 0u; i < freedCount; i++) {
            PhoenixHostFreeBoBacking(State, &batch[i], FALSE);
        }
        if (remLive == 0u || (freedCount == 0u && quarNow == 0u)) {
            break;
        }
    }

    if (GpuHaltConfirmed) {
        for (;;) {
            uint32_t drained;
            uint32_t remQuar;
            uint32_t i;
            int rc;

            drained = 0u;
            remQuar = 0u;
            KeAcquireSpinLock(&State->BoLock, &oldIrql);
            rc = Bc250PhxHostBoLedgerDrainQuarantined(&State->BoLedger,
                                                     batch,
                                                     PHOENIX_HOST_BO_BATCH,
                                                     &drained,
                                                     &remQuar);
            KeReleaseSpinLock(&State->BoLock, oldIrql);
            if (rc != BC250_PHX_HOST_OK) {
                break;
            }
            for (i = 0u; i < drained; i++) {
                PhoenixHostFreeBoBacking(State, &batch[i], FALSE);
            }
            if (remQuar == 0u || drained == 0u) {
                break;
            }
        }
    }
}

static int
PhxOpAllocDmaBo(void *ctx, uint64_t size, uint32_t align, uint32_t domain, NagiPhxDmaBo *out_bo)
{
    PHOENIX_KMD_STATE *state;

    state = (PHOENIX_KMD_STATE *)ctx;
    return PhoenixHostAllocDmaBo(state, size, align, domain, out_bo);
}

static void
PhxOpFreeDmaBo(void *ctx, const NagiPhxDmaBo *bo)
{
    PHOENIX_KMD_STATE *state;

    state = (PHOENIX_KMD_STATE *)ctx;
    PhoenixHostFreeDmaBo(state, bo);
}

static int
PhxOpRecoverGart(void *ctx, uint32_t *out_restored_count)
{
    PHOENIX_KMD_STATE *state;
    volatile ULONGLONG *ptes;
    ULONGLONG totalPtes;
    ULONGLONG recoverPtes;
    ULONGLONG recoverBytes;
    ULONGLONG dummyPte;
    ULONGLONG p;
    uint32_t restored;
    KIRQL oldIrql;
    uint32_t i;

    state = (PHOENIX_KMD_STATE *)ctx;
    restored = 0u;
    if (out_restored_count != NULL) {
        *out_restored_count = 0u;
    }
    if (state == NULL) {
        return NAGI_PHX_ERR_INVALID;
    }
    KeAcquireSpinLock(&state->BoLock, &oldIrql);
    if (state->GartPdBo.cpu_va == NULL ||
        state->DummyBo.phys_addr == 0ULL ||
        state->Inventory.gart_size == 0ULL)
    {
        KeReleaseSpinLock(&state->BoLock, oldIrql);
        return NAGI_PHX_ERR_GART_LOSS;
    }
    totalPtes = state->Inventory.gart_size >> 12;
    if (totalPtes == 0ULL || state->GartPdBo.size < (totalPtes * sizeof(ULONGLONG))) {
        KeReleaseSpinLock(&state->BoLock, oldIrql);
        return NAGI_PHX_ERR_GART_LOSS;
    }
    recoverBytes = state->Inventory.gart_size;
    if (state->OsApertureGartOffset != 0ULL && state->OsApertureGartOffset < recoverBytes) {
        recoverBytes = state->OsApertureGartOffset;
    }
    recoverPtes = recoverBytes >> 12;
    if (recoverPtes == 0ULL) {
        KeReleaseSpinLock(&state->BoLock, oldIrql);
        return NAGI_PHX_ERR_GART_LOSS;
    }

    ptes = (volatile ULONGLONG *)state->GartPdBo.cpu_va;
    dummyPte = (state->DummyBo.phys_addr & ~0xFFFULL) | PHOENIX_GART_PTE_SYS_FLAGS;
    for (p = 0ULL; p < recoverPtes; p++) {
        ptes[p] = dummyPte;
    }

    for (i = 0u; i < BC250_PHX_HOST_MAX_BOS; i++) {
        const BC250_PHX_HOST_BO_ENTRY *e;

        e = &state->BoLedger.Entries[i];
        if (e->State == BC250_PHX_BO_SLOT_LIVE &&
            e->Bo.in_system &&
            e->Bo.handle != state->GartPdBo.handle &&
            e->Bo.gpu_mc_addr >= state->Inventory.gart_start &&
            (e->Bo.gpu_mc_addr - state->Inventory.gart_start) < recoverBytes &&
            e->Bo.size <= (recoverBytes - (e->Bo.gpu_mc_addr - state->Inventory.gart_start)))
        {
            PhoenixHostWriteGartPtesLocked(state, &e->Bo, FALSE, FALSE);
            restored++;
        }
    }
    PhoenixHostFlushCacheLines((const void *)&ptes[0],
                               (SIZE_T)(recoverPtes * sizeof(ULONGLONG)));
    KeMemoryBarrier();
    KeReleaseSpinLock(&state->BoLock, oldIrql);
    if (out_restored_count != NULL) {
        *out_restored_count = restored;
    }
    return NAGI_PHX_OK;
}

static void
PhxOpReleaseAllBos(void *ctx)
{
    PHOENIX_KMD_STATE *state;

    state = (PHOENIX_KMD_STATE *)ctx;
    PhoenixHostReleaseTrackedBos(state, FALSE);
}

/* ---- IRQL, Spinlocks, Thread Identity, and Time Callbacks -------------------------------------------------- */

static uint32_t
PhxOpCurrentIrql(void *ctx)
{
    KIRQL irql;

    UNREFERENCED_PARAMETER(ctx);
    irql = KeGetCurrentIrql();
    if (irql == PASSIVE_LEVEL) {
        return NAGI_PHX_IRQL_PASSIVE;
    }
    if (irql == APC_LEVEL) {
        return NAGI_PHX_IRQL_APC;
    }
    if (irql == DISPATCH_LEVEL) {
        return NAGI_PHX_IRQL_DISPATCH;
    }
    return NAGI_PHX_IRQL_DIRQL;
}

static uint64_t
PhxOpLockAcquire(void *ctx, uint32_t *lock_word, bool irq_safe)
{
    const PHOENIX_KMD_STATE *state;
    KIRQL targetIrql;
    KIRQL curIrql;
    KIRQL oldIrql;

    state = (const PHOENIX_KMD_STATE *)ctx;
    if (irq_safe) {
        if (state != NULL &&
            state->DeviceDirql > DISPATCH_LEVEL &&
            state->DeviceDirql < HIGH_LEVEL)
        {
            targetIrql = state->DeviceDirql;
        } else {
            targetIrql = PHOENIX_HOST_FALLBACK_DIRQL;
        }
    } else {
        targetIrql = DISPATCH_LEVEL;
    }
    curIrql = KeGetCurrentIrql();
    if (curIrql < targetIrql) {
        KeRaiseIrql(targetIrql, &oldIrql);
    } else {
        oldIrql = curIrql;
    }
    if (lock_word != NULL) {
        while (InterlockedCompareExchange((volatile LONG *)lock_word, 1L, 0L) != 0L) {
            YieldProcessor();
        }
    }
    return (uint64_t)oldIrql;
}

static void
PhxOpLockRelease(void *ctx, uint32_t *lock_word, uint64_t token, bool irq_safe)
{
    KIRQL oldIrql;

    UNREFERENCED_PARAMETER(ctx);
    UNREFERENCED_PARAMETER(irq_safe);
    if (lock_word != NULL) {
        InterlockedExchange((volatile LONG *)lock_word, 0L);
    }
    oldIrql = (KIRQL)(token & 0xFFu);
    if (oldIrql <= KeGetCurrentIrql()) {
        KeLowerIrql(oldIrql);
    }
}

static uint64_t
PhxOpCurrentThreadId(void)
{
    ULONG_PTR tid;

    tid = (ULONG_PTR)PsGetCurrentThreadId();
    if (tid == 0u) {
        tid = (ULONG_PTR)PsGetCurrentThread();
    }
    return (uint64_t)tid;
}

static void
PhxOpStallUs(void *ctx, uint32_t usec)
{
    uint32_t rem;

    UNREFERENCED_PARAMETER(ctx);
    rem = (usec > PHOENIX_HOST_STALL_CAP_US) ? PHOENIX_HOST_STALL_CAP_US : usec;
    while (rem > 0u) {
        ULONG chunk;

        chunk = (rem > PHOENIX_HOST_STALL_CHUNK_US) ? PHOENIX_HOST_STALL_CHUNK_US : (ULONG)rem;
        KeStallExecutionProcessor(chunk);
        rem -= (uint32_t)chunk;
    }
}

static void
PhxOpSleepMs(void *ctx, uint32_t msec)
{
    PHOENIX_KMD_STATE *state;
    KIRQL irql;
    LARGE_INTEGER interval;
    ULONG clampedMs;

    state = (PHOENIX_KMD_STATE *)ctx;
    irql = KeGetCurrentIrql();
    clampedMs = (msec == 0u) ? 1u : ((msec > PHOENIX_HOST_SLEEP_CAP_MS) ? PHOENIX_HOST_SLEEP_CAP_MS : msec);
    if (irql == PASSIVE_LEVEL) {
        interval.QuadPart = -((LONGLONG)clampedMs * 10000LL);
        (void)KeDelayExecutionThread(KernelMode, FALSE, &interval);
        return;
    }
    if (irql > APC_LEVEL) {
        PhoenixHostRecordFault(state, "sleep_ms", NAGI_PHX_ERR_IRQL);
        KeStallExecutionProcessor(PHOENIX_HOST_STALL_CHUNK_US);
        return;
    }
    PhxOpStallUs(ctx, (clampedMs > 10u) ? 10000u : (clampedMs * 1000u));
}

static uint64_t
PhxOpMonotonicNs(void *ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    return (uint64_t)KeQueryInterruptTime() * 100ULL;
}

/* ---- Workitems --------------------------------------------------------------------------------------------- */

static void
PhoenixHostWorkRoutine(_In_ PDEVICE_OBJECT DeviceObject, _In_opt_ PVOID Context)
{
    PHOENIX_WORK_SLOT *slot;
    PHOENIX_KMD_STATE *state;
    PIO_WORKITEM ioWorkItem;
    void (*fn)(void *);
    void *arg;
    ULONG delayMs;
    BOOLEAN cancelled;
    KIRQL oldIrql;

    UNREFERENCED_PARAMETER(DeviceObject);
    slot = (PHOENIX_WORK_SLOT *)Context;
    if (slot == NULL) {
        return;
    }
    state = slot->State;
    ioWorkItem = slot->Item;
    fn = slot->Fn;
    arg = slot->Arg;
    delayMs = slot->DelayMs;
    cancelled = FALSE;

    if (ioWorkItem != NULL) {
        IoFreeWorkItem(ioWorkItem);
    }

    if (delayMs > 0u && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        LARGE_INTEGER delay;
        ULONG clamped;
        NTSTATUS waitStatus;

        clamped = (delayMs > PHOENIX_HOST_WORK_DELAY_CAP) ? PHOENIX_HOST_WORK_DELAY_CAP : delayMs;
        delay.QuadPart = -((LONGLONG)clamped * 10000LL);
        waitStatus = KeWaitForSingleObject(&slot->CancelEvent,
                                           Executive,
                                           KernelMode,
                                           FALSE,
                                           &delay);
        if (waitStatus == STATUS_SUCCESS) {
            cancelled = TRUE;
        }
    } else if (KeReadStateEvent(&slot->CancelEvent) != 0) {
        cancelled = TRUE;
    }

    if (!cancelled && fn != NULL) {
        fn(arg);
    }

    if (state != NULL) {
        KeAcquireSpinLock(&state->WorkLock, &oldIrql);
        slot->Item = NULL;
        slot->Fn = NULL;
        slot->Arg = NULL;
        slot->DelayMs = 0u;
        slot->Done = TRUE;
        slot->InUse = FALSE;
        KeSetEvent(&slot->DoneEvent, IO_NO_INCREMENT, FALSE);
        if (state->WorkPendingCount > 0L) {
            state->WorkPendingCount--;
        }
        if (state->WorkPendingCount == 0L) {
            KeSetEvent(&state->WorkDrainedEvent, IO_NO_INCREMENT, FALSE);
        }
        KeReleaseSpinLock(&state->WorkLock, oldIrql);
    }
}

static bool
PhxOpScheduleWork(void *ctx, void (*fn)(void *), void *arg, uint32_t delay_ms)
{
    PHOENIX_KMD_STATE *state;
    PIO_WORKITEM ioWorkItem;
    PHOENIX_WORK_SLOT *chosen;
    ULONG i;
    KIRQL oldIrql;

    state = (PHOENIX_KMD_STATE *)ctx;
    if (state == NULL || state->Device == NULL ||
        state->Device->PhysicalDeviceObject == NULL || fn == NULL)
    {
        return false;
    }
    if (KeGetCurrentIrql() > DISPATCH_LEVEL) {
        return false;
    }
    if (InterlockedCompareExchange(&state->Phase, 0L, 0L) == (LONG)PHOENIX_PHASE_STOPPED) {
        return false;
    }

    ioWorkItem = IoAllocateWorkItem(state->Device->PhysicalDeviceObject);
    if (ioWorkItem == NULL) {
        return false;
    }

    chosen = NULL;
    KeAcquireSpinLock(&state->WorkLock, &oldIrql);
    for (i = 0u; i < PHOENIX_WORK_SLOTS; i++) {
        PHOENIX_WORK_SLOT *slot;

        slot = &state->WorkSlots[i];
        if (!slot->InUse && slot->Waiters == 0u) {
            slot->State = state;
            slot->Item = ioWorkItem;
            slot->Fn = fn;
            slot->Arg = arg;
            slot->DelayMs = delay_ms;
            slot->InUse = TRUE;
            slot->Done = FALSE;
            KeClearEvent(&slot->DoneEvent);
            KeClearEvent(&slot->CancelEvent);
            state->WorkPendingCount++;
            KeClearEvent(&state->WorkDrainedEvent);
            chosen = slot;
            break;
        }
    }
    KeReleaseSpinLock(&state->WorkLock, oldIrql);

    if (chosen == NULL) {
        IoFreeWorkItem(ioWorkItem);
        return false;
    }

    IoQueueWorkItem(ioWorkItem, PhoenixHostWorkRoutine, DelayedWorkQueue, chosen);
    return true;
}

static bool
PhxOpCancelWorkSync(void *ctx, void *arg)
{
    PHOENIX_KMD_STATE *state;
    BOOLEAN waitedAny;

    state = (PHOENIX_KMD_STATE *)ctx;
    waitedAny = FALSE;
    if (state == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return false;
    }

    for (;;) {
        ULONG matchIdx;
        ULONG i;
        KIRQL oldIrql;

        matchIdx = PHOENIX_WORK_SLOTS;
        KeAcquireSpinLock(&state->WorkLock, &oldIrql);
        for (i = 0u; i < PHOENIX_WORK_SLOTS; i++) {
            PHOENIX_WORK_SLOT *slot;

            slot = &state->WorkSlots[i];
            if (slot->InUse && !slot->Done && slot->Arg == arg) {
                KeSetEvent(&slot->CancelEvent, IO_NO_INCREMENT, FALSE);
                slot->Waiters++;
                matchIdx = i;
                break;
            }
        }
        KeReleaseSpinLock(&state->WorkLock, oldIrql);

        if (matchIdx >= PHOENIX_WORK_SLOTS) {
            break;
        }
        (void)KeWaitForSingleObject(&state->WorkSlots[matchIdx].DoneEvent,
                                    Executive,
                                    KernelMode,
                                    FALSE,
                                    NULL);
        KeAcquireSpinLock(&state->WorkLock, &oldIrql);
        if (state->WorkSlots[matchIdx].Waiters > 0u) {
            state->WorkSlots[matchIdx].Waiters--;
        }
        KeReleaseSpinLock(&state->WorkLock, oldIrql);
        waitedAny = TRUE;
    }

    return waitedAny ? true : false;
}

void
PhoenixHostDrainWork(_Inout_ PHOENIX_KMD_STATE *State)
{
    LONG pending;
    ULONG i;
    KIRQL oldIrql;

    if (State == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    KeAcquireSpinLock(&State->WorkLock, &oldIrql);
    for (i = 0u; i < PHOENIX_WORK_SLOTS; i++) {
        if (State->WorkSlots[i].InUse && !State->WorkSlots[i].Done) {
            KeSetEvent(&State->WorkSlots[i].CancelEvent, IO_NO_INCREMENT, FALSE);
        }
    }
    KeReleaseSpinLock(&State->WorkLock, oldIrql);

    for (;;) {
        KeAcquireSpinLock(&State->WorkLock, &oldIrql);
        pending = State->WorkPendingCount;
        KeReleaseSpinLock(&State->WorkLock, oldIrql);
        if (pending <= 0L) {
            break;
        }
        (void)KeWaitForSingleObject(&State->WorkDrainedEvent,
                                    Executive,
                                    KernelMode,
                                    FALSE,
                                    NULL);
    }
}

/* ---- DriverStore Firmware Loader (Pinned Size + SHA-256) --------------------------------------------------- */

static int
PhxOpLoadFirmware(void *ctx, const char *name, const uint8_t **out_data, size_t *out_size)
{
    PHOENIX_KMD_STATE *state;
    uint32_t expectedBytes;
    const uint8_t *expectedSha256;
    HANDLE fwDir;
    WCHAR wname[BC250_PHX_FW_NAME_MAX];
    UNICODE_STRING unicode;
    OBJECT_ATTRIBUTES attrs;
    IO_STATUS_BLOCK io;
    FILE_ATTRIBUTE_TAG_INFORMATION tag;
    FILE_STANDARD_INFORMATION info;
    HANDLE file;
    PUCHAR buffer;
    UCHAR digest[BC250_PHX_FW_SHA256_BYTES];
    BCRYPT_ALG_HANDLE alg;
    NTSTATUS status;
    NTSTATUS closeStatus;
    ULONG i;
    UCHAR diff;

    state = (PHOENIX_KMD_STATE *)ctx;
    expectedBytes = 0u;
    expectedSha256 = NULL;
    file = NULL;
    buffer = NULL;
    alg = NULL;

    if (out_data != NULL) {
        *out_data = NULL;
    }
    if (out_size != NULL) {
        *out_size = 0u;
    }
    if (state == NULL || name == NULL || out_data == NULL || out_size == NULL) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (!Bc250PhxHostFwNameAllowed(name, state->VcnPresent ? 1 : 0) ||
        !Bc250PhxFwManifestLookup(name, &expectedBytes, &expectedSha256) ||
        expectedBytes == 0u ||
        expectedSha256 == NULL)
    {
        GuardLog("phx: fw reject %.40s", name);
        return NAGI_PHX_ERR_ALLOWLIST;
    }

    fwDir = PspFirmwareDirectory();
    if (fwDir == NULL) {
        return NAGI_PHX_ERR_NODEV;
    }

    for (i = 0u; name[i] != '\0'; i++) {
        if ((i + 1u) >= RTL_NUMBER_OF(wname)) {
            return NAGI_PHX_ERR_ALLOWLIST;
        }
        wname[i] = (WCHAR)(UCHAR)name[i];
    }
    wname[i] = L'\0';

    RtlInitUnicodeString(&unicode, wname);
    InitializeObjectAttributes(&attrs,
                               &unicode,
                               OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE,
                               fwDir,
                               NULL);
    RtlZeroMemory(&io, sizeof(io));
    RtlZeroMemory(&tag, sizeof(tag));
    RtlZeroMemory(&info, sizeof(info));

    status = ZwCreateFile(&file,
                          FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                          &attrs,
                          &io,
                          NULL,
                          FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ,
                          FILE_OPEN,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_OPEN_REPARSE_POINT,
                          NULL,
                          0);
    if (!NT_SUCCESS(status)) {
        GuardLog("phx: fw open %.40s 0x%08X", name, (ULONG)status);
        return NAGI_PHX_ERR_NODEV;
    }

    status = ZwQueryInformationFile(file, &io, &tag, sizeof(tag), FileAttributeTagInformation);
    if (!NT_SUCCESS(status) || (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0u) {
        ZwClose(file);
        return NAGI_PHX_ERR_ALLOWLIST;
    }

    status = ZwQueryInformationFile(file, &io, &info, sizeof(info), FileStandardInformation);
    if (!NT_SUCCESS(status) || info.EndOfFile.QuadPart != (LONGLONG)expectedBytes) {
        GuardLog("phx: fw size %.40s got %llu exp %u",
                 name,
                 (unsigned long long)info.EndOfFile.QuadPart,
                 expectedBytes);
        ZwClose(file);
        return NAGI_PHX_ERR_IO;
    }

    buffer = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                     (SIZE_T)expectedBytes,
                                     PHOENIX_KMD_TAG);
    if (buffer == NULL) {
        ZwClose(file);
        return NAGI_PHX_ERR_NOMEM;
    }

    status = ZwReadFile(file,
                        NULL,
                        NULL,
                        NULL,
                        &io,
                        buffer,
                        (ULONG)expectedBytes,
                        NULL,
                        NULL);
    ZwClose(file);
    if (!NT_SUCCESS(status) || io.Information != (ULONG_PTR)expectedBytes) {
        ExFreePoolWithTag(buffer, PHOENIX_KMD_TAG);
        return NAGI_PHX_ERR_IO;
    }

    RtlZeroMemory(digest, sizeof(digest));
    status = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0);
    if (NT_SUCCESS(status)) {
        status = BCryptHash(alg,
                            NULL,
                            0,
                            buffer,
                            (ULONG)expectedBytes,
                            digest,
                            (ULONG)sizeof(digest));
        closeStatus = BCryptCloseAlgorithmProvider(alg, 0);
        if (NT_SUCCESS(status) && !NT_SUCCESS(closeStatus)) {
            status = closeStatus;
        }
    }
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(buffer, PHOENIX_KMD_TAG);
        return NAGI_PHX_ERR_IO;
    }

    diff = 0u;
    for (i = 0u; i < BC250_PHX_FW_SHA256_BYTES; i++) {
        diff |= (UCHAR)(digest[i] ^ expectedSha256[i]);
    }
    if (diff != 0u) {
        GuardLog("phx: fw sha256 mismatch %.40s", name);
        ExFreePoolWithTag(buffer, PHOENIX_KMD_TAG);
        return NAGI_PHX_ERR_ALLOWLIST;
    }

    *out_data = (const uint8_t *)buffer;
    *out_size = (size_t)expectedBytes;
    return NAGI_PHX_OK;
}

static void
PhxOpReleaseFirmware(void *ctx, const uint8_t *data)
{
    UNREFERENCED_PARAMETER(ctx);
    if (data != NULL) {
        ExFreePoolWithTag((PVOID)(ULONG_PTR)data, PHOENIX_KMD_TAG);
    }
}

static int
PhxOpReadVfct(void *ctx, uint8_t *out_buf, size_t buf_len, size_t *out_len)
{
    const PHOENIX_KMD_STATE *state = (const PHOENIX_KMD_STATE *)ctx;
    const BC250_ATOM_IMAGE *rom;

    if (!out_len) return NAGI_PHX_ERR_INVALID;
    *out_len = 0u;
    if (!state || !out_buf) return NAGI_PHX_ERR_INVALID;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return NAGI_PHX_ERR_IRQL;
    /* The consumer requests the selected PCI ROM, not the ACPI envelope. */
    rom = &state->DisplayRom.Image;
    if (!rom->Bytes || !rom->Length || rom->Length > NAGI_PHX_DMUB_MAX_VBIOS_BYTES) {
        return NAGI_PHX_ERR_NOTSUPP;
    }
    if (buf_len < rom->Length) return NAGI_PHX_ERR_NOSPC;
    RtlCopyMemory(out_buf, rom->Bytes, rom->Length);
    *out_len = rom->Length;
    return NAGI_PHX_OK;
}

/* ---- Logging & Trap Notification --------------------------------------------------------------------------- */

static void
PhxOpLogMsg(void *ctx, uint32_t level, const char *msg)
{
    UNREFERENCED_PARAMETER(ctx);
    if (KeGetCurrentIrql() <= DISPATCH_LEVEL) {
        GuardLog("phx[%u]: %.110s", level, (msg != NULL) ? msg : "");
    }
}

static void
PhxOpOnTrap(void *ctx, const char *symbol_name, uint32_t irql, int error_code)
{
    PHOENIX_KMD_STATE *state;

    state = (PHOENIX_KMD_STATE *)ctx;
    if (state != NULL) {
        InterlockedCompareExchange(&state->HostFaultCode, (LONG)error_code, 0L);
        if (state->Device != NULL &&
            (error_code == NAGI_PHX_ERR_NODEV ||
             error_code == NAGI_PHX_ERR_IO ||
             error_code == NAGI_PHX_ERR_GART_LOSS)) {
            PhoenixDcn314MarkAccessLost(state->Device);
        }
    }
    if (KeGetCurrentIrql() <= DISPATCH_LEVEL) {
        GuardLog("phx: trap %s irql %u err %d",
                 (symbol_name != NULL) ? symbol_name : "?",
                 irql,
                 error_code);
    }
}

/* ---- Host Ops Table Initialization ------------------------------------------------------------------------- */

void
PhoenixHostInitOps(_Inout_ PHOENIX_KMD_STATE *State)
{
    ULONG i;

    if (State == NULL) {
        return;
    }
    for (i = 0u; i < PHOENIX_WORK_SLOTS; i++) {
        PHOENIX_WORK_SLOT *slot;

        slot = &State->WorkSlots[i];
        slot->State = State;
        slot->Item = NULL;
        slot->Fn = NULL;
        slot->Arg = NULL;
        slot->DelayMs = 0u;
        slot->Waiters = 0u;
        slot->InUse = FALSE;
        slot->Done = TRUE;
        KeInitializeEvent(&slot->DoneEvent, NotificationEvent, TRUE);
        KeInitializeEvent(&slot->CancelEvent, NotificationEvent, FALSE);
    }

    RtlZeroMemory(&State->Ops, sizeof(State->Ops));
    State->Ops.ctx = State;

    State->Ops.rreg32 = PhxOpRreg32;
    State->Ops.wreg32 = PhxOpWreg32;
    State->Ops.indirect_rreg32 = PhxOpIndirectRreg32;
    State->Ops.indirect_wreg32 = PhxOpIndirectWreg32;
    State->Ops.indirect_rreg64 = PhxOpIndirectRreg64;
    State->Ops.indirect_wreg64 = PhxOpIndirectWreg64;
    State->Ops.pcie_rreg32 = PhxOpPcieRreg32;
    State->Ops.pcie_wreg32 = PhxOpPcieWreg32;
    State->Ops.pciep_rreg32 = PhxOpPciepRreg32;
    State->Ops.pciep_wreg32 = PhxOpPciepWreg32;
    State->Ops.wdoorbell32 = PhxOpWdoorbell32;
    State->Ops.wdoorbell64 = PhxOpWdoorbell64;
    State->Ops.allow_mmio = PhxOpAllowMmio;

    State->Ops.pci_read_config32 = PhxOpPciReadConfig32;
    State->Ops.pci_set_master = PhxOpPciSetMaster;

    State->Ops.alloc_zero = PhxOpAllocZero;
    State->Ops.free_mem = PhxOpFreeMem;

    State->Ops.alloc_dma_bo = PhxOpAllocDmaBo;
    State->Ops.free_dma_bo = PhxOpFreeDmaBo;
    State->Ops.recover_gart = PhxOpRecoverGart;
    State->Ops.release_all_bos = PhxOpReleaseAllBos;

    State->Ops.current_irql = PhxOpCurrentIrql;
    State->Ops.lock_acquire = PhxOpLockAcquire;
    State->Ops.lock_release = PhxOpLockRelease;
    State->Ops.current_thread_id = PhxOpCurrentThreadId;
    State->Ops.stall_us = PhxOpStallUs;
    State->Ops.sleep_ms = PhxOpSleepMs;
    State->Ops.monotonic_ns = PhxOpMonotonicNs;
    State->Ops.schedule_work = PhxOpScheduleWork;
    State->Ops.cancel_work_sync = PhxOpCancelWorkSync;

    State->Ops.load_firmware = PhxOpLoadFirmware;
    State->Ops.release_firmware = PhxOpReleaseFirmware;
    State->Ops.read_vfct = PhxOpReadVfct;

    State->Ops.log_msg = PhxOpLogMsg;
    State->Ops.on_trap = PhxOpOnTrap;
}

#else
typedef int phoenix_host_disabled_tu_t;
#endif /* defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD) */
