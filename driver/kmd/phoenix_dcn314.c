/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_dcn314.c - M6a Phoenix (1002:15BF) DCN 3.1.4 native
 * display module (GOP-inherited eDP scanout, OPP DPG0 black-start, DIRQL-safe
 * HUBP0 flips, single-producer OTG0 VUPDATE_NO_LOCK VSync, conditional unwind).
 *
 * Compiled and linked only in lab builds with AMDGPU_WDDM_PHOENIX_KMD enabled.
 * Zero file-scope mutable globals; all per-adapter state lives in
 * PHOENIX_DCN314_STATE embedded inside PHOENIX_KMD_STATE.
 */
#include "bc250kmd.h"
#include "adapter_owner.h"
#include "phoenix_kmd.h"
#include "phoenix_dcn314.h"
#include "plane_format.h"
#include "dcn_translate.h"
#include "dpaux.h"
#include "edid.h"
#include "flip_state.h"
#include "opm_policy.h"

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)

#if defined(__has_include)
#if __has_include("nagi_phx_dcn314_api.h")
#include "nagi_phx_dcn314_api.h"
#define PHX_DCN314_HAS_API_HEADER 1
#endif
#endif

#ifndef PHX_DCN314_HAS_API_HEADER
typedef enum NagiPhxDmubState {
    NAGI_PHX_DMUB_UNINIT = 0,
    NAGI_PHX_DMUB_RESET_DONE = 1,
    NAGI_PHX_DMUB_HW_INIT_DONE = 2,
    NAGI_PHX_DMUB_FW_AND_MAILBOX_READY = 3
} NagiPhxDmubState;

typedef struct NagiPhxDmubWindowInfo {
    uint32_t fb_size;
    uint32_t fb_alignment;
    uint32_t region_count;
    uint32_t inst_const_size;
    uint32_t bss_data_size;
    uint32_t inbox1_offset;
    uint32_t inbox1_size;
} NagiPhxDmubWindowInfo;

typedef struct NagiPhxDmlModeIn {
    uint32_t h_active;
    uint32_t v_active;
    uint32_t h_total;
    uint32_t v_total;
    uint32_t h_blank_start;
    uint32_t h_blank_end;
    uint32_t v_blank_start;
    uint32_t v_blank_end;
    uint32_t h_sync_width;
    uint32_t v_sync_width;
    uint32_t pixel_clock_khz;
    uint32_t pitch_pixels;
    uint32_t bpp;
    uint32_t rotation_deg;
    uint32_t dram_channels;
    uint32_t dram_width_bits;
} NagiPhxDmlModeIn;

typedef struct NagiPhxDmlModeOut {
    uint32_t supported;
    uint32_t voltage_level;
    uint32_t dispclk_khz;
    uint32_t dcfclk_khz;
    uint32_t dppclk_khz;
    uint32_t vactive_margin_us;
} NagiPhxDmlModeOut;

int nagi_phx_dmub_calc_window(const void *fw_blob, uint32_t fw_bytes, NagiPhxDmubWindowInfo *out_info);
NagiPhxDmubState nagi_phx_dmub_classify_hw_state(uint32_t dmub_cntl, uint32_t dmub_scratch0);
size_t nagi_phx_dml314_workspace_size(void);
int nagi_phx_dml314_validate_mode(void *workspace, size_t workspace_bytes,
                                  const NagiPhxDmlModeIn *in_mode,
                                  NagiPhxDmlModeOut *out_result);
#endif

#define PHX_DCN_LOCK_STALL_MAX_US    10u
#define PHX_DCN_BL_LOCK_POLL_MAX_US  10000u   /* 10 ms */
#define PHX_DCN_POLL_STEP_US         100u
#define PHX_DCN_DPG_POLL_MAX_US      50000u   /* 50 ms */
#define PHX_DCN_RESTORE_POLL_MAX_US  50000u   /* 50 ms */
#define PHX_DCN_SMU_STEP_US          10u
#define PHX_DCN_SMU_POLL_MAX_STEPS   2000u    /* 20 ms */
#define PHX_DCN_MIN_PIXEL_HZ         10000000ULL
#define PHX_DCN_MAX_PIXEL_HZ         2000000000ULL
#define PHX_DCN_MC_48BIT_MASK        0x0000FFFFFFFFFFFFULL

/* ---- Per-Adapter State & DIRQL-Safe BAR5 MMIO Helpers --------------------- */

static PHOENIX_KMD_STATE *
PhxDcnKmdState(_In_opt_ const BC250_DEVICE *Device)
{
    if (Device == NULL) {
        return NULL;
    }
    return (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
}

static PHOENIX_DCN314_STATE *
PhxDcnState(_In_opt_ const BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd;

    kmd = PhxDcnKmdState(Device);
    if (kmd == NULL) {
        return NULL;
    }
    return &kmd->Dcn314;
}

static ULONG
PhxDcnBar5Dwords(_In_ const PHOENIX_KMD_STATE *Kmd)
{
    ULONGLONG dwords;

    if (Kmd->Bar5Regs == NULL || Kmd->Bar5Len < sizeof(ULONG)) {
        return 0u;
    }
    dwords = Kmd->Bar5Len / sizeof(ULONG);
    return (dwords > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (ULONG)dwords;
}

/* DIRQL-safe BAR5 MMIO read (no locks, no allocs, no logs). */
static NTSTATUS
PhxDcnReadRaw32(_In_ const PHOENIX_KMD_STATE *Kmd,
                _In_ const PHOENIX_DCN314_STATE *Dcn,
                ULONG DwordOffset,
                _Out_ ULONG *OutVal)
{
    *OutVal = 0u;
    if (Kmd == NULL || Dcn == NULL || Kmd->Bar5Regs == NULL || Dcn->HwAccessLost) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (!Bc250PhxHostMmioBoundsValid(Kmd->Bar5Len, DwordOffset)) {
        return STATUS_ACCESS_DENIED;
    }
    *OutVal = READ_REGISTER_ULONG(Kmd->Bar5Regs + DwordOffset);
    return STATUS_SUCCESS;
}

/* DIRQL-safe BAR5 MMIO write (no locks, no allocs, no logs). */
static NTSTATUS
PhxDcnWriteRaw32(_In_ const PHOENIX_KMD_STATE *Kmd,
                 _In_ const PHOENIX_DCN314_STATE *Dcn,
                 ULONG DwordOffset,
                 ULONG Val)
{
    if (Kmd == NULL || Dcn == NULL || Kmd->Bar5Regs == NULL || Dcn->HwAccessLost) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (!Bc250PhxHostMmioBoundsValid(Kmd->Bar5Len, DwordOffset)) {
        return STATUS_ACCESS_DENIED;
    }
    WRITE_REGISTER_ULONG(Kmd->Bar5Regs + DwordOffset, Val);
    return STATUS_SUCCESS;
}

static NTSTATUS
PhxDcnReadSeg1(_In_ const PHOENIX_KMD_STATE *Kmd,
               _In_ const PHOENIX_DCN314_STATE *Dcn,
               ULONG RegOff,
               _Out_ ULONG *OutVal)
{
    uint32_t dwOff;

    *OutVal = 0u;
    if (Kmd == NULL || Dcn == NULL || Dcn->DmuSeg1Dw == 0u) {
        return STATUS_DEVICE_NOT_READY;
    }
    dwOff = 0u;
    if (!Bc250PhxDcn314SegRegOffset(Dcn->DmuSeg1Dw, RegOff, PhxDcnBar5Dwords(Kmd), &dwOff)) {
        return STATUS_ACCESS_DENIED;
    }
    return PhxDcnReadRaw32(Kmd, Dcn, (ULONG)dwOff, OutVal);
}

static NTSTATUS
PhxDcnReadSeg2(_In_ const PHOENIX_KMD_STATE *Kmd,
               _In_ const PHOENIX_DCN314_STATE *Dcn,
               ULONG RegOff,
               _Out_ ULONG *OutVal)
{
    uint32_t dwOff;

    *OutVal = 0u;
    if (Kmd == NULL || Dcn == NULL || Dcn->DmuSeg2Dw == 0u) {
        return STATUS_DEVICE_NOT_READY;
    }
    dwOff = 0u;
    if (!Bc250PhxDcn314SegRegOffset(Dcn->DmuSeg2Dw, RegOff, PhxDcnBar5Dwords(Kmd), &dwOff)) {
        return STATUS_ACCESS_DENIED;
    }
    return PhxDcnReadRaw32(Kmd, Dcn, (ULONG)dwOff, OutVal);
}

static NTSTATUS
PhxDcnWriteSeg2(_In_ const PHOENIX_KMD_STATE *Kmd,
                _In_ const PHOENIX_DCN314_STATE *Dcn,
                ULONG RegOff,
                ULONG Val)
{
    uint32_t dwOff;

    if (Kmd == NULL || Dcn == NULL || Dcn->DmuSeg2Dw == 0u) {
        return STATUS_DEVICE_NOT_READY;
    }
    dwOff = 0u;
    if (!Bc250PhxDcn314SegRegOffset(Dcn->DmuSeg2Dw, RegOff, PhxDcnBar5Dwords(Kmd), &dwOff)) {
        return STATUS_ACCESS_DENIED;
    }
    return PhxDcnWriteRaw32(Kmd, Dcn, (ULONG)dwOff, Val);
}

static NTSTATUS
PhxDcnReadPipe(_In_ const PHOENIX_KMD_STATE *Kmd,
               _In_ const PHOENIX_DCN314_STATE *Dcn,
               ULONG Pipe,
               ULONG Reg0Off,
               _Out_ ULONG *OutVal)
{
    uint32_t dwOff;

    *OutVal = 0u;
    if (Kmd == NULL || Dcn == NULL || Dcn->DmuSeg2Dw == 0u) {
        return STATUS_DEVICE_NOT_READY;
    }
    dwOff = 0u;
    if (!Bc250PhxDcn314PipeRegOffset(Dcn->DmuSeg2Dw, Pipe, Reg0Off, PhxDcnBar5Dwords(Kmd), &dwOff)) {
        return STATUS_ACCESS_DENIED;
    }
    return PhxDcnReadRaw32(Kmd, Dcn, (ULONG)dwOff, OutVal);
}

static NTSTATUS
PhxDcnReadOtg(_In_ const PHOENIX_KMD_STATE *Kmd,
              _In_ const PHOENIX_DCN314_STATE *Dcn,
              ULONG Otg,
              ULONG Reg0Off,
              _Out_ ULONG *OutVal)
{
    uint32_t dwOff;

    *OutVal = 0u;
    if (Kmd == NULL || Dcn == NULL || Dcn->DmuSeg2Dw == 0u) {
        return STATUS_DEVICE_NOT_READY;
    }
    dwOff = 0u;
    if (!Bc250PhxDcn314OtgRegOffset(Dcn->DmuSeg2Dw, Otg, Reg0Off, PhxDcnBar5Dwords(Kmd), &dwOff)) {
        return STATUS_ACCESS_DENIED;
    }
    return PhxDcnReadRaw32(Kmd, Dcn, (ULONG)dwOff, OutVal);
}

static NTSTATUS
PhxDcnReadSeg2U32(_In_ const PHOENIX_KMD_STATE *Kmd,
                  _In_ const PHOENIX_DCN314_STATE *Dcn,
                  ULONG RegOff,
                  _Out_ uint32_t *OutVal)
{
    ULONG tmp;
    NTSTATUS status;

    tmp = 0u;
    status = PhxDcnReadSeg2(Kmd, Dcn, RegOff, &tmp);
    *OutVal = (uint32_t)tmp;
    return status;
}

static NTSTATUS
PhxDcnReadPipeU32(_In_ const PHOENIX_KMD_STATE *Kmd,
                  _In_ const PHOENIX_DCN314_STATE *Dcn,
                  ULONG Pipe,
                  ULONG Reg0Off,
                  _Out_ uint32_t *OutVal)
{
    ULONG tmp;
    NTSTATUS status;

    tmp = 0u;
    status = PhxDcnReadPipe(Kmd, Dcn, Pipe, Reg0Off, &tmp);
    *OutVal = (uint32_t)tmp;
    return status;
}

static NTSTATUS
PhxDcnReadOtgU32(_In_ const PHOENIX_KMD_STATE *Kmd,
                 _In_ const PHOENIX_DCN314_STATE *Dcn,
                 ULONG Otg,
                 ULONG Reg0Off,
                 _Out_ uint32_t *OutVal)
{
    ULONG tmp;
    NTSTATUS status;

    tmp = 0u;
    status = PhxDcnReadOtg(Kmd, Dcn, Otg, Reg0Off, &tmp);
    *OutVal = (uint32_t)tmp;
    return status;
}

static NTSTATUS
PhxDcnReadMp1(_In_ const PHOENIX_KMD_STATE *Kmd,
              _In_ const PHOENIX_DCN314_STATE *Dcn,
              ULONG RegOff,
              _Out_ ULONG *OutVal)
{
    uint32_t dwOff;

    *OutVal = 0u;
    if (Kmd == NULL || Dcn == NULL || Dcn->Mp1Seg0Dw == 0u) {
        return STATUS_DEVICE_NOT_READY;
    }
    dwOff = 0u;
    if (!Bc250PhxDcn314SegRegOffset(Dcn->Mp1Seg0Dw, RegOff, PhxDcnBar5Dwords(Kmd), &dwOff)) {
        return STATUS_ACCESS_DENIED;
    }
    return PhxDcnReadRaw32(Kmd, Dcn, (ULONG)dwOff, OutVal);
}

static NTSTATUS
PhxDcnWriteMp1(_In_ const PHOENIX_KMD_STATE *Kmd,
               _In_ const PHOENIX_DCN314_STATE *Dcn,
               ULONG RegOff,
               ULONG Val)
{
    uint32_t dwOff;

    if (Kmd == NULL || Dcn == NULL || Dcn->Mp1Seg0Dw == 0u) {
        return STATUS_DEVICE_NOT_READY;
    }
    dwOff = 0u;
    if (!Bc250PhxDcn314SegRegOffset(Dcn->Mp1Seg0Dw, RegOff, PhxDcnBar5Dwords(Kmd), &dwOff)) {
        return STATUS_ACCESS_DENIED;
    }
    return PhxDcnWriteRaw32(Kmd, Dcn, (ULONG)dwOff, Val);
}

/* ---- QPC Timing Helpers (DIRQL-Safe) -------------------------------------- */

static LONG
PhxDcnQpcUs(LONGLONG Ticks, LONGLONG Frequency)
{
    LONGLONG us;

    if (Ticks <= 0 || Frequency <= 0) {
        return 0;
    }
    us = (Ticks * 1000000LL) / Frequency;
    return (us < 0x7FFFFFFFLL) ? (LONG)us : 0x7FFFFFFF;
}

static void
PhxDcnAtomicMax(_Inout_ volatile LONG *Max, LONG Value)
{
    LONG cur;

    for (cur = *Max; Value > cur; cur = *Max) {
        if (InterlockedCompareExchange(Max, Value, cur) == cur) {
            break;
        }
    }
}

/* ---- MP1 VBIOSSMC Z-State Disable (PASSIVE_LEVEL Only) -------------------- */

static NTSTATUS
PhxDcnWaitSmuResponse(_In_ const PHOENIX_KMD_STATE *Kmd,
                      _In_ const PHOENIX_DCN314_STATE *Dcn,
                      _Out_ ULONG *OutResp)
{
    ULONG step;
    ULONG resp;
    NTSTATUS status;

    *OutResp = BC250_PHX_VBIOSSMC_STATUS_BUSY;
    for (step = 0u; step <= PHX_DCN_SMU_POLL_MAX_STEPS; step++) {
        resp = 0u;
        status = PhxDcnReadMp1(Kmd, Dcn, BC250_PHX_MP1_SMN_C2PMSG_91, &resp);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        if (resp != BC250_PHX_VBIOSSMC_STATUS_BUSY) {
            *OutResp = resp;
            return STATUS_SUCCESS;
        }
        if (step < PHX_DCN_SMU_POLL_MAX_STEPS) {
            KeStallExecutionProcessor(PHX_DCN_SMU_STEP_US);
        }
    }
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS
PhxDcnSendSmuAllowZstates(_In_ const PHOENIX_KMD_STATE *Kmd,
                          _Inout_ PHOENIX_DCN314_STATE *Dcn,
                          ULONG Param)
{
    ULONG preResp;
    ULONG postResp;
    ULONG postParam;
    NTSTATUS status;

    preResp = 0u;
    postResp = 0u;
    postParam = 0u;

    status = PhxDcnWaitSmuResponse(Kmd, Dcn, &preResp);
    if (!NT_SUCCESS(status) || preResp == BC250_PHX_VBIOSSMC_STATUS_BUSY) {
        Dcn->SmuZstateResult = preResp;
        GuardLog("phx-dcn314: smu pre-wait failed status=0x%08X resp91=0x%X",
                 (ULONG)status, preResp);
        return NT_SUCCESS(status) ? STATUS_DEVICE_BUSY : status;
    }

    status = PhxDcnWriteMp1(Kmd, Dcn, BC250_PHX_MP1_SMN_C2PMSG_91, BC250_PHX_VBIOSSMC_STATUS_BUSY);
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteMp1(Kmd, Dcn, BC250_PHX_MP1_SMN_C2PMSG_83, Param);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteMp1(Kmd, Dcn, BC250_PHX_MP1_SMN_C2PMSG_67,
                                BC250_PHX_VBIOSSMC_MSG_AllowZstatesEntry);
    }
    if (!NT_SUCCESS(status)) {
        GuardLog("phx-dcn314: smu write failed status=0x%08X", (ULONG)status);
        return status;
    }

    status = PhxDcnWaitSmuResponse(Kmd, Dcn, &postResp);
    (void)PhxDcnReadMp1(Kmd, Dcn, BC250_PHX_MP1_SMN_C2PMSG_83, &postParam);
    Dcn->SmuZstateResult = postResp;
    Dcn->SmuZstateParam = postParam;

    GuardLog("phx-dcn314: smu AllowZstatesEntry(0x15, param=%u) pre91=0x%X resp91=0x%X resp83=0x%X status=0x%08X",
             Param, preResp, postResp, postParam, (ULONG)status);

    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (!Bc250PhxDcn314EvalSmuResponse(postResp, postParam)) {
        return STATUS_DEVICE_NOT_READY;
    }
    return STATUS_SUCCESS;
}

/* ---- Paired EARLIEST_INUSE & PRIMARY Helpers (DIRQL-Safe) ----------------- */

static NTSTATUS
PhxDcnReadPrimaryMc(_In_ const PHOENIX_KMD_STATE *Kmd,
                    _In_ const PHOENIX_DCN314_STATE *Dcn,
                    _Out_ ULONGLONG *OutMcAddr)
{
    ULONG hi;
    ULONG lo;
    NTSTATUS status;

    *OutMcAddr = 0ULL;
    hi = 0u;
    lo = 0u;
    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR_HI, &hi);
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR, &lo);
    }
    if (!NT_SUCCESS(status)) {
        return status;
    }
    *OutMcAddr = (((ULONGLONG)(hi & BC250_PHX_DCN314_PRI_ADDR_HIGH_MASK)) << 32) |
                 (((ULONGLONG)lo) & ~0xFFULL);
    return STATUS_SUCCESS;
}

static NTSTATUS
PhxDcnReadEarliestInuseMc(_In_ const PHOENIX_KMD_STATE *Kmd,
                          _In_ const PHOENIX_DCN314_STATE *Dcn,
                          _Out_ ULONGLONG *OutMcAddr)
{
    ULONG attempt;
    ULONG hi1;
    ULONG lo;
    ULONG hi2;
    uint64_t decoded;
    NTSTATUS status;

    *OutMcAddr = 0ULL;
    for (attempt = 0u; attempt < 3u; attempt++) {
        hi1 = 0u;
        lo = 0u;
        hi2 = 0u;
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI, &hi1);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE, &lo);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI, &hi2);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        decoded = 0ULL;
        if (Bc250PhxDcn314DecodeEarliestInuse(hi1, lo, hi2, 0u, &decoded)) {
            *OutMcAddr = (ULONGLONG)decoded;
            return STATUS_SUCCESS;
        }
    }
    return STATUS_DEVICE_NOT_READY;
}

static ULONGLONG
PhxDcnMcToPhysical(_In_ const BC250_DEVICE *Device, ULONGLONG McAddr)
{
    if (Device != NULL && Device->VramEnabled && Device->VramLength != 0ULL &&
        Device->VramMcBase <= (MAXULONGLONG - Device->VramLength) &&
        McAddr >= Device->VramMcBase && McAddr < (Device->VramMcBase + Device->VramLength)) {
        return (ULONGLONG)Device->VramPhysical.QuadPart + (McAddr - Device->VramMcBase);
    }
    return (Device != NULL) ? (ULONGLONG)Device->Post.PhysicAddress.QuadPart : 0ULL;
}

/* ---- eDP AUX0 EDID Read (reuses dpaux.c; all 8 AUX0/DDC1 offsets & 25 masks
 * match dcn_3_1_4_offset.h bit-for-bit relative to DMU seg2 0x34C0). --------- */

typedef struct _PHX_DCN_AUX0_IO_CTX {
    const PHOENIX_KMD_STATE *Kmd;
    const PHOENIX_DCN314_STATE *Dcn;
} PHX_DCN_AUX0_IO_CTX;

static BOOLEAN
PhxDcnAux0OffsetAllowed(unsigned long ByteOffset)
{
    switch (ByteOffset) {
    case 0x15040ul: /* DP_AUX0_AUX_CONTROL (0x34C0 + 0x1F50) * 4 */
    case 0x15044ul: /* DP_AUX0_AUX_SW_CONTROL (0x1F51) */
    case 0x15048ul: /* DP_AUX0_AUX_ARB_CONTROL (0x1F52) */
    case 0x1504Cul: /* DP_AUX0_AUX_INTERRUPT_CONTROL (0x1F53) */
    case 0x15050ul: /* DP_AUX0_AUX_SW_STATUS (0x1F54) */
    case 0x15058ul: /* DP_AUX0_AUX_SW_DATA (0x1F56) */
    case 0x17640ul: /* DC_GPIO_DDC1_MASK (0x28D0) */
    case 0x17774ul: /* DC_GPIO_AUX_CTRL_5 (0x291D) */
        return TRUE;
    default:
        return FALSE;
    }
}

static long
PhxDcnAux0Read(void *Context, unsigned long ByteOffset, unsigned long *Value)
{
    const PHX_DCN_AUX0_IO_CTX *ctx = (const PHX_DCN_AUX0_IO_CTX *)Context;
    ULONG relDw;
    ULONG val = 0u;
    NTSTATUS status;

    if (Value != NULL) *Value = 0u;
    if (ctx == NULL || Value == NULL || !PhxDcnAux0OffsetAllowed(ByteOffset)) {
        return BC250_DISP_STATUS_ACCESS_DENIED;
    }
    relDw = (ULONG)((ByteOffset / 4ul) - 0x34C0ul);
    status = PhxDcnReadSeg2(ctx->Kmd, ctx->Dcn, relDw, &val);
    if (!NT_SUCCESS(status)) {
        return BC250_DISP_STATUS_DEVICE;
    }
    *Value = (unsigned long)val;
    return 0;
}

static long
PhxDcnAux0Write(void *Context, unsigned long ByteOffset, unsigned long Value)
{
    const PHX_DCN_AUX0_IO_CTX *ctx = (const PHX_DCN_AUX0_IO_CTX *)Context;
    ULONG relDw;
    NTSTATUS status;

    if (ctx == NULL || !PhxDcnAux0OffsetAllowed(ByteOffset)) {
        return BC250_DISP_STATUS_ACCESS_DENIED;
    }
    relDw = (ULONG)((ByteOffset / 4ul) - 0x34C0ul);
    status = PhxDcnWriteSeg2(ctx->Kmd, ctx->Dcn, relDw, (ULONG)Value);
    return NT_SUCCESS(status) ? 0 : BC250_DISP_STATUS_DEVICE;
}

static void
PhxDcnAux0Stall(void *Context, unsigned long Microseconds)
{
    UNREFERENCED_PARAMETER(Context);
    if (Microseconds > 0ul) {
        KeStallExecutionProcessor((ULONG)Microseconds);
    }
}

static void
PhxDcnCaptureAux0Edid(_In_ const PHOENIX_KMD_STATE *Kmd,
                      _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    PHX_DCN_AUX0_IO_CTX ioCtx;
    BC250_DISP_IO io;
    BC250_AUX_SESSION sess;
    BC250_EDID_INFO *edidInfo;
    unsigned long got = 0ul;
    long rc;

    Dcn->EdidValid = FALSE;
    Dcn->EdidBytes = 0u;
    RtlZeroMemory(Dcn->Edid, sizeof(Dcn->Edid));

    ioCtx.Kmd = Kmd;
    ioCtx.Dcn = Dcn;
    RtlZeroMemory(&io, sizeof(io));
    io.Context = &ioCtx;
    io.Read = PhxDcnAux0Read;
    io.Write = PhxDcnAux0Write;
    io.Stall = PhxDcnAux0Stall;
    io.BudgetUs = 80000ul; /* 80 ms bounded budget for up to 3 blocks (384 B) */

    RtlZeroMemory(&sess, sizeof(sess));
    rc = Bc250AuxOpen(&sess, &io);
    if (rc == BC250_DISP_STATUS_MISMATCH) {
        rc = Bc250AuxOpenForDetection(&sess, &io);
    }
    if (rc != 0) {
        GuardLog("phx-dcn314: aux0 open failed rc=%ld (aux_ctl=0x%lX)", rc, sess.AuxControl);
        return;
    }

    rc = Bc250AuxReadEdid(&sess, Dcn->Edid, (unsigned long)sizeof(Dcn->Edid), &got);
    (void)Bc250AuxClose(&sess);

    if (rc != 0 || got < BC250_EDID_BLOCK || got > sizeof(Dcn->Edid)) {
        GuardLog("phx-dcn314: aux0 edid read failed rc=%ld got=%lu tx=%lu nack=%lu to=%lu",
                 rc, got, sess.Transactions, sess.Nacks, sess.Timeouts);
        RtlZeroMemory(Dcn->Edid, sizeof(Dcn->Edid));
        return;
    }

    edidInfo = (BC250_EDID_INFO *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*edidInfo), PHOENIX_KMD_TAG);
    if (edidInfo != NULL) {
        Bc250EdidParse(Dcn->Edid, got, edidInfo);
        if (edidInfo->Reason == BC250_EDID_OK || edidInfo->Reason == BC250_EDID_EXTENSION_DROPPED) {
            Dcn->EdidBytes = (ULONG)got;
            Dcn->EdidValid = TRUE;
            GuardLog("phx-dcn314: aux0 edid captured %lu B (%s) blocks=%lu did=%lu targets=%lu modes=%lu",
                     got, Bc250EdidReasonText(edidInfo->Reason), edidInfo->Blocks,
                     edidInfo->DisplayIdBlocks, edidInfo->TargetCount, edidInfo->ModeCount);
        } else {
            GuardLog("phx-dcn314: aux0 edid rejected (%s) got=%lu",
                     Bc250EdidReasonText(edidInfo->Reason), got);
            RtlZeroMemory(Dcn->Edid, sizeof(Dcn->Edid));
        }
        ExFreePoolWithTag(edidInfo, PHOENIX_KMD_TAG);
    } else if (Bc250EdidHeaderValid(Dcn->Edid) && Bc250EdidChecksumValid(Dcn->Edid)) {
        Dcn->EdidBytes = (ULONG)got;
        Dcn->EdidValid = TRUE;
        GuardLog("phx-dcn314: aux0 edid captured %lu B (base header+sum ok)", got);
    }
}

/* ---- eDP Backlight PWM & OTG0 Vertical Timing Programming Helpers --------- */

static ULONGLONG
PhxDcnComputeBasePixelHz(_In_ const PHOENIX_DCN314_STATE *Dcn,
                         _Out_opt_ BOOLEAN *OutUsedDto)
{
    ULONGLONG totalPixels;
    ULONGLONG pixelHz;
    BOOLEAN usedDto;

    usedDto = FALSE;
    pixelHz = 0ULL;
    totalPixels = (ULONGLONG)Dcn->OtgTiming.HTotal * (ULONGLONG)Dcn->OtgTiming.VTotal;

    if ((Dcn->ClockPixelRateCntl & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) != 0u &&
        Dcn->ClockDpDtoModulo != 0u && Dcn->ClockDpDtoPhase != 0u) {
        ULONGLONG refHz = (ULONGLONG)((Dcn->DprefclkKhz != 0u)
                                          ? Dcn->DprefclkKhz
                                          : BC250_PHX_DCN314_DEFAULT_DPREFCLK_KHZ) * 1000ULL;
        ULONGLONG candidate = (((ULONGLONG)Dcn->ClockDpDtoPhase * refHz) +
                               ((ULONGLONG)Dcn->ClockDpDtoModulo / 2ULL)) /
                              (ULONGLONG)Dcn->ClockDpDtoModulo;
        if (candidate >= PHX_DCN_MIN_PIXEL_HZ && candidate <= PHX_DCN_MAX_PIXEL_HZ) {
            pixelHz = candidate;
            usedDto = TRUE;
        }
    }
    if (!usedDto) {
        pixelHz = totalPixels * 60ULL;
        if (pixelHz == 0ULL || pixelHz >= (ULONGLONG)D3DKMDT_FREQUENCY_NOTSPECIFIED) {
            pixelHz = 336528000ULL;
        }
    }
    if (OutUsedDto != NULL) {
        *OutUsedDto = usedDto;
    }
    return pixelHz;
}

static void
PhxDcnFillRefreshSignal(_In_ const PHOENIX_DCN314_REFRESH_MODE *Mode,
                        _Out_ D3DKMDT_VIDEO_SIGNAL_INFO *Signal)
{
    ULONGLONG totalPixels;

    RtlZeroMemory(Signal, sizeof(*Signal));
    totalPixels = (ULONGLONG)Mode->HTotal * (ULONGLONG)Mode->VTotal;
    Signal->VideoStandard = D3DKMDT_VSS_OTHER;
    Signal->TotalSize.cx = Mode->HTotal;
    Signal->TotalSize.cy = Mode->VTotal;
    Signal->ActiveSize.cx = Mode->HActive;
    Signal->ActiveSize.cy = Mode->VActive;
    Signal->PixelRate = (SIZE_T)Mode->PixelRateHz;
    Signal->HSyncFreq.Numerator = (UINT)Mode->PixelRateHz;
    Signal->HSyncFreq.Denominator = (UINT)Mode->HTotal;
    Signal->VSyncFreq.Numerator = (UINT)Mode->PixelRateHz;
    Signal->VSyncFreq.Denominator = (UINT)totalPixels;
    Signal->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
}

static BOOLEAN
PhxDcnSignalsMatch(_In_ const D3DKMDT_VIDEO_SIGNAL_INFO *A,
                   _In_ const D3DKMDT_VIDEO_SIGNAL_INFO *B)
{
    if (A->ActiveSize.cx != B->ActiveSize.cx || A->ActiveSize.cy != B->ActiveSize.cy) {
        return FALSE;
    }
    if (A->TotalSize.cx != B->TotalSize.cx || A->TotalSize.cy != B->TotalSize.cy) {
        return FALSE;
    }
    if (A->PixelRate != B->PixelRate || A->ScanLineOrdering != B->ScanLineOrdering) {
        return FALSE;
    }
    if (A->HSyncFreq.Denominator == 0u || A->VSyncFreq.Denominator == 0u ||
        B->HSyncFreq.Denominator == 0u || B->VSyncFreq.Denominator == 0u) {
        return FALSE;
    }
    if ((ULONGLONG)A->HSyncFreq.Numerator * (ULONGLONG)B->HSyncFreq.Denominator !=
        (ULONGLONG)B->HSyncFreq.Numerator * (ULONGLONG)A->HSyncFreq.Denominator) {
        return FALSE;
    }
    if ((ULONGLONG)A->VSyncFreq.Numerator * (ULONGLONG)B->VSyncFreq.Denominator !=
        (ULONGLONG)B->VSyncFreq.Numerator * (ULONGLONG)A->VSyncFreq.Denominator) {
        return FALSE;
    }
    return TRUE;
}

static void
PhxDcnPopulateRefreshModes(_Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    ULONGLONG basePixelHz;
    ULONG basePixelKhz;
    PHOENIX_DCN314_REFRESH_MODE *m0;
    BC250_EDID_INFO *edidInfo;
    ULONG i;
    ULONG j;

    Dcn->RefreshModeCount = 0u;
    Dcn->ActiveRefreshIndex = 0u;
    Dcn->SavedRefreshIndex = 0u;
    RtlZeroMemory(Dcn->RefreshTimings, sizeof(Dcn->RefreshTimings));

    if (Dcn->OtgTiming.HActive == 0u || Dcn->OtgTiming.VActive == 0u ||
        Dcn->OtgTiming.HTotal == 0u || Dcn->OtgTiming.VTotal == 0u) {
        return;
    }

    basePixelHz = PhxDcnComputeBasePixelHz(Dcn, NULL);
    basePixelKhz = (ULONG)((basePixelHz + 500ULL) / 1000ULL);

    m0 = &Dcn->RefreshTimings[0];
    m0->HActive = Dcn->OtgTiming.HActive;
    m0->VActive = Dcn->OtgTiming.VActive;
    m0->HTotal = Dcn->OtgTiming.HTotal;
    m0->VTotal = Dcn->OtgTiming.VTotal;
    m0->HBlank = Dcn->OtgTiming.HBlank;
    m0->VBlank = Dcn->OtgTiming.VBlank;
    m0->HSyncOffset = Dcn->OtgTiming.HSyncOffset;
    m0->HSyncWidth = Dcn->OtgTiming.HSyncWidth;
    m0->VSyncOffset = Dcn->OtgTiming.VSyncOffset;
    m0->VSyncWidth = Dcn->OtgTiming.VSyncWidth;
    m0->PixelClockKhz = basePixelKhz;
    m0->PixelRateHz = basePixelHz;
    Dcn->RefreshModeCount = 1u;

    if (!Dcn->EdidValid || Dcn->EdidBytes < BC250_EDID_BLOCK) {
        return;
    }

    edidInfo = (BC250_EDID_INFO *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*edidInfo), PHOENIX_KMD_TAG);
    if (edidInfo == NULL) {
        return;
    }

    Bc250EdidParse(Dcn->Edid, Dcn->EdidBytes, edidInfo);
    if (edidInfo->Reason == BC250_EDID_OK || edidInfo->Reason == BC250_EDID_EXTENSION_DROPPED) {
        for (i = 0u; i < edidInfo->TargetCount && Dcn->RefreshModeCount < PHOENIX_DCN314_MAX_REFRESH_MODES; i++) {
            const BC250_TARGET_TIMING *t = &edidInfo->Targets[i];
            ULONG hTotal = (ULONG)(t->HActive + t->HBlank);
            ULONG vTotal = (ULONG)(t->VActive + t->VBlank);
            BOOLEAN dup = FALSE;

            if (!Bc250PhxDcn314CanVTotalSwitch(
                    &Dcn->OtgTiming,
                    basePixelKhz,
                    (uint32_t)t->HActive,
                    (uint32_t)t->VActive,
                    (uint32_t)hTotal,
                    (uint32_t)vTotal,
                    (uint32_t)t->VBlank,
                    (uint32_t)t->VSyncOffset,
                    (uint32_t)t->VSyncWidth,
                    (uint32_t)t->PixelClockKhz)) {
                continue;
            }
            for (j = 0u; j < Dcn->RefreshModeCount; j++) {
                if (Dcn->RefreshTimings[j].VTotal == vTotal) {
                    dup = TRUE;
                    break;
                }
            }
            if (dup) {
                continue;
            }
            {
                PHOENIX_DCN314_REFRESH_MODE *dst = &Dcn->RefreshTimings[Dcn->RefreshModeCount++];
                dst->HActive = (ULONG)t->HActive;
                dst->VActive = (ULONG)t->VActive;
                dst->HTotal = hTotal;
                dst->VTotal = vTotal;
                dst->HBlank = (ULONG)t->HBlank;
                dst->VBlank = (ULONG)t->VBlank;
                dst->HSyncOffset = (ULONG)t->HSyncOffset;
                dst->HSyncWidth = (ULONG)t->HSyncWidth;
                dst->VSyncOffset = (ULONG)t->VSyncOffset;
                dst->VSyncWidth = (ULONG)t->VSyncWidth;
                dst->PixelClockKhz = basePixelKhz;
                dst->PixelRateHz = basePixelHz;
                GuardLog("phx-dcn314: refresh mode[%u] admitted %ux%u total=%ux%u vblank=%u vsync=%u+%u pclk=%u kHz",
                         Dcn->RefreshModeCount - 1u, dst->HActive, dst->VActive,
                         dst->HTotal, dst->VTotal, dst->VBlank,
                         dst->VSyncOffset, dst->VSyncWidth, dst->PixelClockKhz);
            }
        }
    }

    ExFreePoolWithTag(edidInfo, PHOENIX_KMD_TAG);
}

static NTSTATUS
PhxDcnWriteBacklightReg(_In_ const PHOENIX_KMD_STATE *Kmd,
                        _In_ const PHOENIX_DCN314_STATE *Dcn,
                        ULONG NewPwmCntl,
                        BOOLEAN VerifyDuty)
{
    ULONG lockReg;
    ULONG readBack;
    ULONG waited;
    NTSTATUS status;

    lockReg = 0u;
    (void)PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_GRP1_REG_LOCK, &lockReg);
    (void)PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_GRP1_REG_LOCK,
                          lockReg | BC250_PHX_DCN314_BL_PWM_GRP1_IGNORE_MASTER_LOCK |
                          BC250_PHX_DCN314_BL_PWM_GRP1_REG_LOCK_MASK);

    status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL, NewPwmCntl);

    (void)PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_GRP1_REG_LOCK,
                          (lockReg | BC250_PHX_DCN314_BL_PWM_GRP1_IGNORE_MASTER_LOCK) &
                          ~BC250_PHX_DCN314_BL_PWM_GRP1_REG_LOCK_MASK);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    for (waited = 0u; waited < PHX_DCN_BL_LOCK_POLL_MAX_US; waited += PHX_DCN_POLL_STEP_US) {
        ULONG st = 0u;
        if (!NT_SUCCESS(PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_GRP1_REG_LOCK, &st)) ||
            (st & BC250_PHX_DCN314_BL_PWM_GRP1_REG_UPDATE_PENDING) == 0u) {
            break;
        }
        KeStallExecutionProcessor(PHX_DCN_POLL_STEP_US);
    }

    readBack = 0u;
    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL, &readBack);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (VerifyDuty &&
        (readBack & BC250_PHX_DCN314_BL_ACTIVE_INT_FRAC_CNT_MASK) !=
            (NewPwmCntl & BC250_PHX_DCN314_BL_ACTIVE_INT_FRAC_CNT_MASK)) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
PhxDcnSetBacklightLevelHw(_In_ const PHOENIX_KMD_STATE *Kmd,
                          _Inout_ PHOENIX_DCN314_STATE *Dcn,
                          UCHAR Level,
                          BOOLEAN UpdateLogical)
{
    ULONG curCntl;
    ULONG periodCntl;
    ULONG duty;
    ULONG newCntl;
    NTSTATUS status;

    if (Kmd == NULL || Dcn == NULL || !Dcn->BacklightSupported || Dcn->HwAccessLost) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (Level > 100u) {
        return STATUS_INVALID_PARAMETER;
    }

    curCntl = 0u;
    periodCntl = 0u;
    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_PERIOD_CNTL, &periodCntl);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if ((periodCntl & BC250_PHX_DCN314_BL_PWM_PERIOD_MASK) == 0u &&
        (Dcn->GopBlPwmPeriodCntl & BC250_PHX_DCN314_BL_PWM_PERIOD_MASK) != 0u) {
        /* VBIOS/S0ix resume workaround (dcn301_panel_cntl.c): restore cached PWM period. */
        (void)PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_PERIOD_CNTL, Dcn->GopBlPwmPeriodCntl);
        (void)PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL2, Dcn->GopBlPwmCntl2);
        periodCntl = Dcn->GopBlPwmPeriodCntl;
    }

    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL, &curCntl);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if ((curCntl & BC250_PHX_DCN314_BL_PWM_EN_MASK) == 0u) {
        curCntl = (Dcn->GopBlPwmCntl & ~BC250_PHX_DCN314_BL_ACTIVE_INT_FRAC_CNT_MASK) |
                  BC250_PHX_DCN314_BL_PWM_EN_MASK;
    }

    duty = (ULONG)Bc250PhxDcn314PwmLevelToDuty((uint32_t)Level, (uint32_t)periodCntl, (uint32_t)curCntl);
    newCntl = (curCntl & ~BC250_PHX_DCN314_BL_ACTIVE_INT_FRAC_CNT_MASK) |
              (duty & BC250_PHX_DCN314_BL_ACTIVE_INT_FRAC_CNT_MASK);

    status = PhxDcnWriteBacklightReg(Kmd, Dcn, newCntl, TRUE);
    if (NT_SUCCESS(status)) {
        if (UpdateLogical) {
            Dcn->CurrentBrightness = Level;
            Dcn->SavedBrightness = Level;
        }
        Dcn->BacklightModified = TRUE;
    }
    return status;
}

/* DIRQL-safe OTG0 vertical timing update core (bounded <= 10 us lock poll,
 * 0 alloc, 0 logs, always unlocks OTG0_MASTER_UPDATE_LOCK even on error). */
static NTSTATUS
PhxDcnProgramOtgVTimingCore(_Inout_ BC250_DEVICE *Device,
                            _In_ const PHOENIX_KMD_STATE *Kmd,
                            _In_ const PHOENIX_DCN314_STATE *Dcn,
                            ULONG VTotalReg,
                            ULONG VTotalMinReg,
                            ULONG VTotalMaxReg,
                            ULONG VBlankStartEndReg,
                            ULONG VSyncAReg)
{
    ULONG waited;
    ULONG lockVal;
    ULONG readVTotal;
    NTSTATUS status;

    if (Device == NULL || Kmd == NULL || Dcn == NULL || Dcn->HwAccessLost) {
        return STATUS_DEVICE_NOT_READY;
    }

    status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK,
                             BC250_PHX_DCN314_OTG_MASTER_LOCK_MASK);
    if (NT_SUCCESS(status)) {
        waited = 0u;
        for (;;) {
            lockVal = 0u;
            status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK, &lockVal);
            if (!NT_SUCCESS(status) ||
                (lockVal & BC250_PHX_DCN314_OTG_MASTER_LOCK_STATUS_MASK) != 0u) {
                break;
            }
            if (waited >= PHX_DCN_LOCK_STALL_MAX_US) {
                InterlockedIncrement(&Device->DcnLockTimeouts);
                status = STATUS_IO_TIMEOUT;
                break;
            }
            KeStallExecutionProcessor(1u);
            waited++;
        }
    }

    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_TOTAL, VTotalReg);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_TOTAL_MIN, VTotalMinReg);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_TOTAL_MAX, VTotalMaxReg);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_BLANK_START_END, VBlankStartEndReg);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_SYNC_A, VSyncAReg);
    }

    /* Always unlock OTG0_MASTER_UPDATE_LOCK, even on error. */
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK, 0u);
    } else {
        (void)PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK, 0u);
        return status;
    }

    readVTotal = 0u;
    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_TOTAL, &readVTotal);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if ((readVTotal & BC250_PHX_DCN314_OTG_V_TOTAL_MASK) !=
        (VTotalReg & BC250_PHX_DCN314_OTG_V_TOTAL_MASK)) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    return STATUS_SUCCESS;
}

typedef struct _PHX_DCN_OTG_VTIMING_CTX {
    BC250_DEVICE *Device;
    const PHOENIX_KMD_STATE *Kmd;
    const PHOENIX_DCN314_STATE *Dcn;
    ULONG VTotalReg;
    ULONG VTotalMinReg;
    ULONG VTotalMaxReg;
    ULONG VBlankStartEndReg;
    ULONG VSyncAReg;
    NTSTATUS Status;
} PHX_DCN_OTG_VTIMING_CTX;

static BOOLEAN
PhxDcnProgramOtgVTimingSynchronized(_In_ PVOID Context)
{
    PHX_DCN_OTG_VTIMING_CTX *ctx;

    ctx = (PHX_DCN_OTG_VTIMING_CTX *)Context;
    if (ctx == NULL) {
        return FALSE;
    }
    ctx->Status = PhxDcnProgramOtgVTimingCore(ctx->Device,
                                              ctx->Kmd,
                                              ctx->Dcn,
                                              ctx->VTotalReg,
                                              ctx->VTotalMinReg,
                                              ctx->VTotalMaxReg,
                                              ctx->VBlankStartEndReg,
                                              ctx->VSyncAReg);
    return NT_SUCCESS(ctx->Status) ? TRUE : FALSE;
}

static NTSTATUS
PhxDcnProgramOtgVTiming(_Inout_ BC250_DEVICE *Device,
                        _In_ const PHOENIX_KMD_STATE *Kmd,
                        _In_ const PHOENIX_DCN314_STATE *Dcn,
                        ULONG VTotalReg,
                        ULONG VTotalMinReg,
                        ULONG VTotalMaxReg,
                        ULONG VBlankStartEndReg,
                        ULONG VSyncAReg,
                        BOOLEAN Serialized)
{
    PHX_DCN_OTG_VTIMING_CTX ctx;
    BOOLEAN returned;
    NTSTATUS status;

    if (Device == NULL || Kmd == NULL || Dcn == NULL || Dcn->HwAccessLost) {
        return STATUS_DEVICE_NOT_READY;
    }

    if (!Serialized) {
        if (KeGetCurrentIrql() > DISPATCH_LEVEL ||
            Device->Dxgk.DxgkCbSynchronizeExecution == NULL) {
            return STATUS_DEVICE_NOT_READY;
        }
        ctx.Device = Device;
        ctx.Kmd = Kmd;
        ctx.Dcn = Dcn;
        ctx.VTotalReg = VTotalReg;
        ctx.VTotalMinReg = VTotalMinReg;
        ctx.VTotalMaxReg = VTotalMaxReg;
        ctx.VBlankStartEndReg = VBlankStartEndReg;
        ctx.VSyncAReg = VSyncAReg;
        ctx.Status = STATUS_DEVICE_NOT_READY;
        returned = FALSE;

        status = Device->Dxgk.DxgkCbSynchronizeExecution(
            Device->Dxgk.DeviceHandle,
            PhxDcnProgramOtgVTimingSynchronized,
            &ctx,
            0u,
            &returned);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        if (!returned) {
            return NT_SUCCESS(ctx.Status) ? STATUS_UNSUCCESSFUL : ctx.Status;
        }
        return ctx.Status;
    }

    /* Direct path only for Serialized / StopDevice after VSync is disabled and flips are closed. */
    return PhxDcnProgramOtgVTimingCore(Device,
                                       Kmd,
                                       Dcn,
                                       VTotalReg,
                                       VTotalMinReg,
                                       VTotalMaxReg,
                                       VBlankStartEndReg,
                                       VSyncAReg);
}

/* ---- Core HUBP0 Locked Flip Write Sequence (DIRQL-Safe) ------------------- */

static NTSTATUS
PhxDcnFlipWriteSequence(_Inout_ BC250_DEVICE *Device,
                        _In_ const PHOENIX_KMD_STATE *Kmd,
                        _In_ const PHOENIX_DCN314_STATE *Dcn,
                        ULONGLONG TargetMcAddr,
                        ULONG PitchBytes,
                        ULONG BytesPerPixel,
                        BOOLEAN Immediate)
{
    NTSTATUS status;
    ULONG value;
    ULONG waited;
    ULONG pitchPixelsMinus1;
    ULONG flipVal;
    ULONG vmidVal;
    ULONG ctrlVal;
    ULONG pitchVal;

    if (PitchBytes == 0u || BytesPerPixel == 0u || (PitchBytes % BytesPerPixel) != 0u) {
        return STATUS_INVALID_PARAMETER;
    }
    pitchPixelsMinus1 = (PitchBytes / BytesPerPixel) - 1u;
    if ((pitchPixelsMinus1 & ~BC250_PHX_DCN314_SURFACE_PITCH_MASK) != 0u) {
        return STATUS_INVALID_PARAMETER;
    }

    /* 1. Acquire OTG0_OTG_MASTER_UPDATE_LOCK (bounded poll <= 10 us). */
    status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK,
                             BC250_PHX_DCN314_OTG_MASTER_LOCK_MASK);
    if (NT_SUCCESS(status)) {
        waited = 0u;
        for (;;) {
            value = 0u;
            status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK, &value);
            if (!NT_SUCCESS(status) ||
                (value & BC250_PHX_DCN314_OTG_MASTER_LOCK_STATUS_MASK) != 0u) {
                break;
            }
            if (waited >= PHX_DCN_LOCK_STALL_MAX_US) {
                InterlockedIncrement(&Device->DcnLockTimeouts);
                status = STATUS_IO_TIMEOUT;
                break;
            }
            KeStallExecutionProcessor(1u);
            waited++;
        }
    }

    /* 2. Program SURFACE_FLIP_TYPE and clear stereo sync bits. */
    if (NT_SUCCESS(status)) {
        flipVal = 0u;
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL, &flipVal);
        if (NT_SUCCESS(status)) {
            flipVal &= ~(BC250_PHX_DCN314_FLIP_CONTROL_FLIP_TYPE |
                         BC250_PHX_DCN314_FLIP_CONTROL_STEREO_MODE_MASK |
                         BC250_PHX_DCN314_FLIP_CONTROL_IN_STEREOSYNC);
            if (Immediate) {
                flipVal |= BC250_PHX_DCN314_FLIP_CONTROL_FLIP_TYPE;
            }
            status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL, flipVal);
        }
    }

    /* 3. VMID_SETTINGS_0 (dcn30_hubp.c:80-82): write VMID=0 ONLY when !Immediate;
     * when Immediate, verify current VMID == 0 without mutating the register. */
    if (NT_SUCCESS(status)) {
        vmidVal = 0u;
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_VMID_SETTINGS_0, &vmidVal);
        if (NT_SUCCESS(status)) {
            if (!Immediate) {
                vmidVal &= ~BC250_PHX_DCN314_VMID_SETTINGS_0_VMID_MASK;
                status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_VMID_SETTINGS_0, vmidVal);
            } else if ((vmidVal & BC250_PHX_DCN314_VMID_SETTINGS_0_VMID_MASK) != 0u) {
                status = STATUS_INVALID_DEVICE_STATE;
            }
        }
    }

    /* 4. Clear TMZ and DCC bits in SURFACE_CONTROL. */
    if (NT_SUCCESS(status)) {
        ctrlVal = 0u;
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_SURFACE_CONTROL, &ctrlVal);
        if (NT_SUCCESS(status)) {
            ctrlVal &= ~(BC250_PHX_DCN314_SURFACE_CONTROL_PRIMARY_TMZ |
                         BC250_PHX_DCN314_SURFACE_CONTROL_PRIMARY_DCC_EN |
                         BC250_PHX_DCN314_SURFACE_CONTROL_PRIMARY_META_TMZ);
            status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_SURFACE_CONTROL, ctrlVal);
        }
    }

    /* 5. Update SURFACE_PITCH preserving META_PITCH. */
    if (NT_SUCCESS(status)) {
        pitchVal = 0u;
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_SURFACE_PITCH, &pitchVal);
        if (NT_SUCCESS(status)) {
            pitchVal = (pitchVal & ~BC250_PHX_DCN314_SURFACE_PITCH_MASK) | pitchPixelsMinus1;
            status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_SURFACE_PITCH, pitchVal);
        }
    }

    /* 6. Write PRIMARY_SURFACE_ADDRESS_HIGH then PRIMARY_SURFACE_ADDRESS (order matters). */
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR_HI,
                                 (ULONG)((TargetMcAddr >> 32) & BC250_PHX_DCN314_PRI_ADDR_HIGH_MASK));
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR,
                                 (ULONG)(TargetMcAddr & 0xFFFFFFFFULL));
    }

    /* 7. Always unlock OTG0_OTG_MASTER_UPDATE_LOCK, even on error. */
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK, 0u);
    } else {
        (void)PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK, 0u);
    }
    return status;
}

/* ---- OPP DPG0 Visibility Core (PASSIVE_LEVEL / Serialized Stop) ----------- */

static NTSTATUS
PhxDcnProgramDpg(_In_ const PHOENIX_KMD_STATE *Kmd,
                 _Inout_ PHOENIX_DCN314_STATE *Dcn,
                 BOOLEAN WantBlank,
                 _Inout_opt_ BOOLEAN *Touched)
{
    ULONG width;
    ULONG height;
    ULONG dims;
    ULONG ctrl;
    ULONG waited;
    ULONG dpgCtrl;
    ULONG dpgStatus;
    ULONG dpgDims;
    ULONG dpgR;
    ULONG dpgG;
    ULONG dpgB;
    NTSTATUS status;

    width = Dcn->GopWidth;
    height = Dcn->GopHeight;
    if (WantBlank && (width == 0u || height == 0u)) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    if (WantBlank) {
        dims = ((width & BC250_PHX_DCN314_DPG_DIM_HEIGHT_MASK) << BC250_PHX_DCN314_DPG_DIM_WIDTH_SHIFT) |
               (height & BC250_PHX_DCN314_DPG_DIM_HEIGHT_MASK);
        ctrl = BC250_PHX_DCN314_DPG_CONTROL_EN_MASK |
               (BC250_PHX_DCN314_DPG_MODE_SOLID_HORIZONTALBARS << BC250_PHX_DCN314_DPG_CONTROL_MODE_SHIFT);

        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_COLOUR_B_CB, 0u);
        if (NT_SUCCESS(status)) {
            status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_COLOUR_G_Y, 0u);
        }
        if (NT_SUCCESS(status)) {
            status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_COLOUR_R_CR, 0u);
        }
        if (NT_SUCCESS(status)) {
            status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_RAMP_CONTROL, 0u);
        }
        if (NT_SUCCESS(status)) {
            status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_OFFSET_SEGMENT, 0u);
        }
        if (NT_SUCCESS(status)) {
            status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_DIMENSIONS, dims);
        }
        if (NT_SUCCESS(status)) {
            status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_CONTROL, ctrl);
        }
    } else {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_CONTROL, 0u);
        if (NT_SUCCESS(status)) {
            status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_COLOUR_R_CR, 0u);
        }
        if (NT_SUCCESS(status)) {
            status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_COLOUR_G_Y, 0u);
        }
        if (NT_SUCCESS(status)) {
            status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_COLOUR_B_CB, 0u);
        }
        if (NT_SUCCESS(status)) {
            status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_RAMP_CONTROL, 0u);
        }
    }

    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (Touched != NULL) {
        *Touched = TRUE;
    }
    if (WantBlank) {
        Dcn->Blanked = TRUE;
    }

    /* Poll DPG_DOUBLE_BUFFER_PENDING == 0 up to 50 ms. */
    waited = 0u;
    dpgStatus = 0u;
    for (;;) {
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_STATUS, &dpgStatus);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        if ((dpgStatus & BC250_PHX_DCN314_DPG_STATUS_DBUF_PENDING_MASK) == 0u) {
            break;
        }
        if (waited >= PHX_DCN_DPG_POLL_MAX_US) {
            return STATUS_IO_TIMEOUT;
        }
        KeStallExecutionProcessor(PHX_DCN_POLL_STEP_US);
        waited += PHX_DCN_POLL_STEP_US;
    }

    /* Explicit readback verification of CONTROL, STATUS, DIMENSIONS, COLOUR_*. */
    dpgCtrl = 0u;
    dpgDims = 0u;
    dpgR = 0u;
    dpgG = 0u;
    dpgB = 0u;
    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_CONTROL, &dpgCtrl);
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_STATUS, &dpgStatus);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_DIMENSIONS, &dpgDims);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_COLOUR_R_CR, &dpgR);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_COLOUR_G_Y, &dpgG);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_COLOUR_B_CB, &dpgB);
    }
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if (!Bc250PhxDcn314VerifyDpgBlank(dpgCtrl, dpgStatus, dpgDims, dpgR, dpgG, dpgB,
                                     width, height, WantBlank ? 1 : 0)) {
        return STATUS_DEVICE_DATA_ERROR;
    }

    Dcn->Blanked = WantBlank;
    return STATUS_SUCCESS;
}

static NTSTATUS
PhxDcnSetVisibilityCore(_Inout_ BC250_DEVICE *Device,
                        BOOLEAN Visible,
                        BOOLEAN OsRequest,
                        _Inout_opt_ BOOLEAN *Touched)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    NTSTATUS status;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || !dcn->Admitted || dcn->HwAccessLost ||
        !Device->DcnWriteEnabled) {
        return STATUS_DEVICE_NOT_READY;
    }

    /* Hold start-blank across internal calls until the OS grants visibility,
     * and keep DPG0 blanked while the monitor child is powered off (D3). */
    if ((!OsRequest && InterlockedCompareExchange(&Device->StartVisibilityPending, 0, 0) != 0) ||
        dcn->MonitorPoweredOff) {
        Visible = FALSE;
    }

    status = PhxDcnProgramDpg(kmd, dcn, Visible ? FALSE : TRUE, Touched);
    if (NT_SUCCESS(status)) {
        Device->DcnBlanked = Visible ? FALSE : TRUE;
    } else if (!Visible) {
        Device->DcnBlanked = TRUE;
    }
    return status;
}

/* ---- VSync Synchronize Execution Callback --------------------------------- */

typedef struct _PHX_DCN_VSYNC_CHANGE {
    BC250_DEVICE *Device;
    PHOENIX_KMD_STATE *Kmd;
    PHOENIX_DCN314_STATE *Dcn;
    BOOLEAN On;
    NTSTATUS Status;
} PHX_DCN_VSYNC_CHANGE;

static BOOLEAN
PhxDcnVsyncEnableSynchronized(_In_ PVOID Context)
{
    PHX_DCN_VSYNC_CHANGE *chg;
    ULONG curVal;
    ULONG writeVal;
    ULONG readBack;
    NTSTATUS status;
    BOOLEAN expectedEn;
    BOOLEAN actualEn;

    chg = (PHX_DCN_VSYNC_CHANGE *)Context;
    if (chg == NULL || chg->Kmd == NULL || chg->Dcn == NULL ||
        chg->Dcn->HwAccessLost) {
        if (chg != NULL) {
            chg->Status = STATUS_DEVICE_NOT_READY;
        }
        return FALSE;
    }

    curVal = 0u;
    status = PhxDcnReadSeg2(chg->Kmd, chg->Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS, &curVal);
    if (!NT_SUCCESS(status)) {
        chg->Status = status;
        return FALSE;
    }

    writeVal = Bc250PhxDcn314VsyncAckValue(curVal, chg->On ? 1 : 0);
    status = PhxDcnWriteSeg2(chg->Kmd, chg->Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS, writeVal);
    if (!NT_SUCCESS(status)) {
        chg->Status = status;
        return FALSE;
    }

    readBack = 0u;
    status = PhxDcnReadSeg2(chg->Kmd, chg->Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS, &readBack);
    if (!NT_SUCCESS(status)) {
        chg->Status = status;
        return FALSE;
    }

    expectedEn = chg->On ? TRUE : FALSE;
    actualEn = ((readBack & BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_INT_EN) != 0u) ? TRUE : FALSE;
    if (actualEn != expectedEn) {
        chg->Status = STATUS_DEVICE_DATA_ERROR;
        return FALSE;
    }

    InterlockedExchange(&chg->Dcn->VsyncArmed, chg->On ? 1L : 0L);
    InterlockedExchange(&chg->Device->DcnVsyncArmed, chg->On ? 1L : 0L);
    chg->Status = STATUS_SUCCESS;
    return TRUE;
}

static NTSTATUS
PhxDcnDisableVsyncDirect(_Inout_ BC250_DEVICE *Device,
                         _In_ const PHOENIX_KMD_STATE *Kmd,
                         _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    ULONG curVal;
    ULONG writeVal;
    ULONG readBack;
    NTSTATUS status;

    curVal = 0u;
    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS, &curVal);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    writeVal = Bc250PhxDcn314VsyncAckValue(curVal, 0);
    status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS, writeVal);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    readBack = 0u;
    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS, &readBack);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if ((readBack & BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_INT_EN) != 0u) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    InterlockedExchange(&Dcn->VsyncArmed, 0L);
    InterlockedExchange(&Device->DcnVsyncArmed, 0L);
    return STATUS_SUCCESS;
}

/* ---- Public Entry Points -------------------------------------------------- */

NTSTATUS
PhoenixDcn314Start(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    uint32_t dmuSeg1;
    uint32_t dmuSeg2;
    uint32_t mp1Seg0;
    BC250_PHX_DCN314_PREFLIGHT_IN pfIn;
    BC250_PHX_DCN314_PREFLIGHT_OUT pfOut;
    BC250_PHX_DCN314_OTG_REGS otgRegs;
    BC250_PHX_DCN314_OTG_TIMING otgTiming;
    ULONG pipe;
    ULONG dchubbubHostVm;
    ULONG dchubbubCtrl;
    ULONG otgPos;
    ULONG otgFrame;
    ULONG otgDbuf;
    ULONG otgGss;
    ULONG otgLock;
    ULONG otgKeepout;
    ULONG otgVTotalMin;
    ULONG otgVTotalMax;
    ULONG otgVTotalCtrl;
    ULONG dpgCtrl;
    ULONG dpgRamp;
    ULONG dpgDims;
    ULONG dpgR;
    ULONG dpgG;
    ULONG dpgB;
    ULONG dpgStatus;
    ULONG smu67;
    ULONG smu83;
    ULONG smu91;
    ULONG dmubCntl;
    ULONG dmubScratch0;
    ULONG blPwmCntl;
    ULONG blPwmCntl2;
    ULONG blPwmPeriod;
    LARGE_INTEGER qpcFreq;
    NTSTATUS status;

    if (Device == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || kmd->Bar5Regs == NULL) {
        GuardLog("phx-dcn314: start refused: missing Phoenix KMD state or BAR5 mapping");
        return STATUS_DEVICE_NOT_READY;
    }

    RtlZeroMemory(dcn, sizeof(*dcn));
    ExInitializeFastMutex(&dcn->BacklightLock);
    dcn->DprefclkKhz = BC250_PHX_DCN314_DEFAULT_DPREFCLK_KHZ;

    /* 1. Extract verified IP-discovery bases for DMU seg1/seg2 and MP1 seg0. */
    dmuSeg1 = 0u;
    dmuSeg2 = 0u;
    mp1Seg0 = 0u;
    if (!Bc250PhxDcn314ExtractDmuSeg1(&kmd->CapturedTable, &dmuSeg1) ||
        !Bc250PhxDcn314ExtractDmuSeg2(&kmd->CapturedTable, &dmuSeg2) ||
        !Bc250PhxDcn314ExtractMp1Seg0(&kmd->CapturedTable, &mp1Seg0)) {
        GuardLog("phx-dcn314: base extraction failed (dmu1=0x%X dmu2=0x%X mp1_0=0x%X)",
                 dmuSeg1, dmuSeg2, mp1Seg0);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    dcn->DmuSeg1Dw = (ULONG)dmuSeg1;
    dcn->DmuSeg2Dw = (ULONG)dmuSeg2;
    dcn->Mp1Seg0Dw = (ULONG)mp1Seg0;

    if (Device->DcnQpcFrequency <= 0) {
        qpcFreq.QuadPart = 0;
        (void)KeQueryPerformanceCounter(&qpcFreq);
        Device->DcnQpcFrequency = qpcFreq.QuadPart;
    }

    /* 2. Capture and log complete raw DCN 3.1.4 + MP1 telemetry for live bring-up. */
    RtlZeroMemory(&pfIn, sizeof(pfIn));
    RtlZeroMemory(&pfOut, sizeof(pfOut));
    RtlZeroMemory(&otgRegs, sizeof(otgRegs));
    RtlZeroMemory(&otgTiming, sizeof(otgTiming));

    dchubbubHostVm = 0u;
    dchubbubCtrl = 0u;
    (void)PhxDcnReadSeg2U32(kmd, dcn, BC250_PHX_DCN314_VM_FB_LOCATION_BASE, &pfIn.VmFbLocationBase);
    (void)PhxDcnReadSeg2U32(kmd, dcn, BC250_PHX_DCN314_VM_FB_LOCATION_TOP, &pfIn.VmFbLocationTop);
    (void)PhxDcnReadSeg2U32(kmd, dcn, BC250_PHX_DCN314_VM_FB_OFFSET, &pfIn.VmFbOffset);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_DCHUBBUB_ARB_HOSTVM_CNTL, &dchubbubHostVm);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_DCHUBBUB_CTRL_STATUS, &dchubbubCtrl);

    GuardLog("phx-dcn314: bases dmu1=0x%X dmu2=0x%X mp1=0x%X; fb_base=0x%06X fb_top=0x%06X fb_off=0x%06X hostvm=0x%08X ctrl=0x%08X",
             dcn->DmuSeg1Dw, dcn->DmuSeg2Dw, dcn->Mp1Seg0Dw,
             pfIn.VmFbLocationBase, pfIn.VmFbLocationTop, pfIn.VmFbOffset,
             dchubbubHostVm, dchubbubCtrl);

    for (pipe = 0u; pipe < BC250_PHX_DCN314_HUBP_COUNT; pipe++) {
        BC250_PHX_DCN314_PREFLIGHT_PIPE *p = &pfIn.Pipes[pipe];
        ULONG flipInt = 0u;

        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_HUBP0_DCSURF_SURFACE_CONFIG, &p->SurfaceConfig);
        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_HUBP0_DCSURF_ADDR_CONFIG, &p->AddrConfig);
        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_HUBP0_DCSURF_TILING_CONFIG, &p->TilingConfig);
        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_START, &p->ViewportStart);
        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_DIMENSION, &p->ViewportDim);
        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &p->DchubpCntl);
        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_SURFACE_PITCH, &p->SurfacePitch);
        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_VMID_SETTINGS_0, &p->VmidSettings0);
        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR, &p->PrimaryAddrLo);
        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR_HI, &p->PrimaryAddrHi);
        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_META_ADDR, &p->MetaAddrLo);
        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_META_ADDR_HI, &p->MetaAddrHi);
        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_SURFACE_CONTROL, &p->SurfaceControl);
        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL, &p->FlipControl);
        (void)PhxDcnReadPipe(kmd, dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_SURFACE_FLIP_INTERRUPT, &flipInt);
        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI, &p->EarliestInuseHi1);
        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE, &p->EarliestInuseLo);
        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI, &p->EarliestInuseHi2);
        (void)PhxDcnReadPipeU32(kmd, dcn, pipe, BC250_PHX_DCN314_CURSOR0_0_CURSOR_CONTROL, &p->CursorControl);
        (void)PhxDcnReadOtgU32(kmd, dcn, pipe, BC250_PHX_DCN314_OTG0_CONTROL, &p->OtgControl);

        GuardLog("phx-dcn314: pipe%u cfg=0x%08X addr=0x%08X tile=0x%08X vp=0x%08X/0x%08X cntl=0x%08X pitch=0x%08X vmid=0x%08X",
                 pipe, p->SurfaceConfig, p->AddrConfig, p->TilingConfig,
                 p->ViewportStart, p->ViewportDim, p->DchubpCntl, p->SurfacePitch, p->VmidSettings0);
        GuardLog("phx-dcn314: pipe%u pri=0x%04X_%08X inuse=0x%08X_%08X(hi2=0x%08X) meta=0x%04X_%08X sctrl=0x%08X fctrl=0x%08X fint=0x%08X cur=0x%08X otg=0x%08X",
                 pipe, p->PrimaryAddrHi, p->PrimaryAddrLo, p->EarliestInuseHi1, p->EarliestInuseLo,
                 p->EarliestInuseHi2, p->MetaAddrHi, p->MetaAddrLo, p->SurfaceControl,
                 p->FlipControl, flipInt, p->CursorControl, p->OtgControl);
    }

    /* Read OTG0 timing & status registers. */
    otgRegs.OtgControl = pfIn.Pipes[0].OtgControl;
    otgPos = 0u;
    otgFrame = 0u;
    otgDbuf = 0u;
    otgGss = 0u;
    otgLock = 0u;
    otgKeepout = 0u;
    otgVTotalMin = 0u;
    otgVTotalMax = 0u;
    otgVTotalCtrl = 0u;
    (void)PhxDcnReadSeg2U32(kmd, dcn, BC250_PHX_DCN314_OTG0_H_TOTAL, &otgRegs.HTotal);
    (void)PhxDcnReadSeg2U32(kmd, dcn, BC250_PHX_DCN314_OTG0_H_BLANK_START_END, &otgRegs.HBlankStartEnd);
    (void)PhxDcnReadSeg2U32(kmd, dcn, BC250_PHX_DCN314_OTG0_H_SYNC_A, &otgRegs.HSyncA);
    (void)PhxDcnReadSeg2U32(kmd, dcn, BC250_PHX_DCN314_OTG0_H_SYNC_A_CNTL, &otgRegs.HSyncACntl);
    (void)PhxDcnReadSeg2U32(kmd, dcn, BC250_PHX_DCN314_OTG0_V_TOTAL, &otgRegs.VTotal);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_V_TOTAL_MIN, &otgVTotalMin);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_V_TOTAL_MAX, &otgVTotalMax);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_V_TOTAL_CONTROL, &otgVTotalCtrl);
    (void)PhxDcnReadSeg2U32(kmd, dcn, BC250_PHX_DCN314_OTG0_V_BLANK_START_END, &otgRegs.VBlankStartEnd);
    (void)PhxDcnReadSeg2U32(kmd, dcn, BC250_PHX_DCN314_OTG0_V_SYNC_A, &otgRegs.VSyncA);
    (void)PhxDcnReadSeg2U32(kmd, dcn, BC250_PHX_DCN314_OTG0_V_SYNC_A_CNTL, &otgRegs.VSyncACntl);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_STATUS_POSITION, &otgPos);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_STATUS_FRAME_COUNT, &otgFrame);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_DOUBLE_BUFFER_CONTROL, &otgDbuf);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS, &otgGss);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK, &otgLock);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_VUPDATE_KEEPOUT, &otgKeepout);

    GuardLog("phx-dcn314: otg0 htot=0x%08X hblk=0x%08X hsync=0x%08X/%08X vtot=0x%08X vblk=0x%08X vsync=0x%08X/%08X",
             otgRegs.HTotal, otgRegs.HBlankStartEnd, otgRegs.HSyncA, otgRegs.HSyncACntl,
             otgRegs.VTotal, otgRegs.VBlankStartEnd, otgRegs.VSyncA, otgRegs.VSyncACntl);
    GuardLog("phx-dcn314: otg0 vmin=0x%08X vmax=0x%08X vctrl=0x%08X pos=0x%08X frame=0x%08X dbuf=0x%08X gss=0x%08X lock=0x%08X keepout=0x%08X",
             otgVTotalMin, otgVTotalMax, otgVTotalCtrl, otgPos, otgFrame, otgDbuf, otgGss, otgLock, otgKeepout);

    /* Read DPG0, seg1 clock regs, and raw MP1 mailbox snapshot. */
    dpgCtrl = 0u;
    dpgRamp = 0u;
    dpgDims = 0u;
    dpgR = 0u;
    dpgG = 0u;
    dpgB = 0u;
    dpgStatus = 0u;
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_DPG0_CONTROL, &dpgCtrl);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_DPG0_RAMP_CONTROL, &dpgRamp);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_DPG0_DIMENSIONS, &dpgDims);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_DPG0_COLOUR_R_CR, &dpgR);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_DPG0_COLOUR_G_Y, &dpgG);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_DPG0_COLOUR_B_CB, &dpgB);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_DPG0_STATUS, &dpgStatus);

    (void)PhxDcnReadSeg1(kmd, dcn, BC250_PHX_DCN314_DENTIST_DISPCLK_CNTL, &dcn->ClockDispclkCntl);
    (void)PhxDcnReadSeg1(kmd, dcn, BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL, &dcn->ClockPixelRateCntl);
    (void)PhxDcnReadSeg1(kmd, dcn, BC250_PHX_DCN314_DP_DTO0_PHASE, &dcn->ClockDpDtoPhase);
    (void)PhxDcnReadSeg1(kmd, dcn, BC250_PHX_DCN314_DP_DTO0_MODULO, &dcn->ClockDpDtoModulo);

    smu67 = 0u;
    smu83 = 0u;
    smu91 = 0u;
    (void)PhxDcnReadMp1(kmd, dcn, BC250_PHX_MP1_SMN_C2PMSG_67, &smu67);
    (void)PhxDcnReadMp1(kmd, dcn, BC250_PHX_MP1_SMN_C2PMSG_83, &smu83);
    (void)PhxDcnReadMp1(kmd, dcn, BC250_PHX_MP1_SMN_C2PMSG_91, &smu91);

    GuardLog("phx-dcn314: dpg0 ctrl=0x%08X ramp=0x%08X dims=0x%08X rgb=0x%08X/%08X/%08X st=0x%08X",
             dpgCtrl, dpgRamp, dpgDims, dpgR, dpgG, dpgB, dpgStatus);
    GuardLog("phx-dcn314: clk dentist=0x%08X pixrate=0x%08X dto=%u/%u; mp1 c2p67=0x%08X c2p83=0x%08X c2p91=0x%08X",
             dcn->ClockDispclkCntl, dcn->ClockPixelRateCntl,
             dcn->ClockDpDtoPhase, dcn->ClockDpDtoModulo,
             smu67, smu83, smu91);

    /* Read & classify DMUB state and PWRSEQ0 eDP backlight PWM telemetry. */
    dmubCntl = 0u;
    dmubScratch0 = 0u;
    blPwmCntl = 0u;
    blPwmCntl2 = 0u;
    blPwmPeriod = 0u;
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_DMCUB_CNTL, &dmubCntl);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_DMCUB_SCRATCH0, &dmubScratch0);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL, &blPwmCntl);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL2, &blPwmCntl2);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_PERIOD_CNTL, &blPwmPeriod);

    dcn->DmubCntl = dmubCntl;
    dcn->DmubScratch0 = dmubScratch0;
    dcn->DmubState = (ULONG)nagi_phx_dmub_classify_hw_state((uint32_t)dmubCntl, (uint32_t)dmubScratch0);
    dcn->GopBlPwmCntl = blPwmCntl;
    dcn->GopBlPwmCntl2 = blPwmCntl2;
    dcn->GopBlPwmPeriodCntl = blPwmPeriod;
    dcn->BacklightSupported =
        (((blPwmCntl & BC250_PHX_DCN314_BL_PWM_EN_MASK) != 0u) &&
         ((blPwmPeriod & BC250_PHX_DCN314_BL_PWM_PERIOD_MASK) != 0u)) ? TRUE : FALSE;
    dcn->CurrentBrightness = dcn->BacklightSupported
                                 ? (UCHAR)Bc250PhxDcn314PwmDutyToLevel((uint32_t)blPwmCntl, (uint32_t)blPwmPeriod)
                                 : 100u;
    dcn->SavedBrightness = dcn->CurrentBrightness;
    dcn->BacklightModified = FALSE;
    dcn->SmoothBrightness = FALSE;
    dcn->BacklightOptimization = (ULONG)DxgkBacklightOptimizationDisable;

    GuardLog("phx-dcn314: dmub cntl=0x%08X scratch0=0x%08X state=%u; bl pwm=0x%08X cntl2=0x%08X period=0x%08X sup=%u lvl=%u",
             dmubCntl, dmubScratch0, dcn->DmubState,
             blPwmCntl, blPwmCntl2, blPwmPeriod,
             dcn->BacklightSupported ? 1u : 0u, (ULONG)dcn->CurrentBrightness);

    /* 3. Decode & validate OTG0 timing. */
    if (!Bc250PhxDcn314DecodeOtgTiming(&otgRegs, &otgTiming)) {
        GuardLog("phx-dcn314: OTG0 timing decode failed (otg_ctrl=0x%08X)", otgRegs.OtgControl);
        return STATUS_DEVICE_DATA_ERROR;
    }
    GuardLog("phx-dcn314: otg0 decoded active=%ux%u total=%ux%u blank=%u/%u hsync=%u+%u(pos=%u) vsync=%u+%u(pos=%u)",
             otgTiming.HActive, otgTiming.VActive, otgTiming.HTotal, otgTiming.VTotal,
             otgTiming.HBlank, otgTiming.VBlank,
             otgTiming.HSyncOffset, otgTiming.HSyncWidth, otgTiming.HSyncPos,
             otgTiming.VSyncOffset, otgTiming.VSyncWidth, otgTiming.VSyncPos);

    /* 4. Run full 4-pipe H1 GOP fetch-range preflight validation.
     * If a prior run left HUBP0 fault-blanked (HUBP_BLANK_EN=1) while OTG0 stayed
     * active on a valid GOP pipe, verify every other preflight invariant on a
     * dry-run copy first and unblank HUBP0 (matching dcn.c:1310 hubp1_set_blank(false))
     * only when every non-blank check passes 100%. */
    pfIn.ExpectedWidth = (Device->Post.Width != 0u) ? (uint32_t)Device->Post.Width : otgTiming.HActive;
    pfIn.ExpectedHeight = (Device->Post.Height != 0u) ? (uint32_t)Device->Post.Height : otgTiming.VActive;

    if ((pfIn.Pipes[0].OtgControl & BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK) != 0u &&
        (pfIn.Pipes[0].DchubpCntl & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u) {
        BC250_PHX_DCN314_PREFLIGHT_IN pfDry = pfIn;
        BC250_PHX_DCN314_PREFLIGHT_OUT pfDryOut;

        pfDry.Pipes[0].DchubpCntl &= ~BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN;
        RtlZeroMemory(&pfDryOut, sizeof(pfDryOut));
        if (Bc250PhxDcn314DecodePreflight(
                &pfDry,
                (uint64_t)Device->VramMcBase,
                (uint64_t)Device->VramLength,
                BC250_PHX_DCN314_PREFLIGHT_STRICT_LINEAR | BC250_PHX_DCN314_PREFLIGHT_CHECK_FB_LOC,
                &pfDryOut) &&
            pfDryOut.ViewportXStart == 0u && pfDryOut.ViewportYStart == 0u &&
            pfDryOut.PixelFormat == BC250_PHX_DCN314_PIXEL_FMT_ARGB8888 &&
            (Device->Post.Pitch == 0u || pfDryOut.PitchBytes == Device->Post.Pitch)) {
            ULONG oldCntl = (ULONG)pfIn.Pipes[0].DchubpCntl;
            ULONG newCntl = oldCntl & ~(BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                                        BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE);
            if (NT_SUCCESS(PhxDcnWriteSeg2(kmd, dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, newCntl))) {
                (void)PhxDcnReadPipeU32(kmd, dcn, 0u, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL,
                                        &pfIn.Pipes[0].DchubpCntl);
                GuardLog("phx-dcn314: recovered prior HUBP0 blank (0x%08X -> 0x%08X)",
                         oldCntl, (ULONG)pfIn.Pipes[0].DchubpCntl);
            }
        }
    }

    if (!Bc250PhxDcn314DecodePreflight(
            &pfIn,
            (uint64_t)Device->VramMcBase,
            (uint64_t)Device->VramLength,
            BC250_PHX_DCN314_PREFLIGHT_STRICT_LINEAR | BC250_PHX_DCN314_PREFLIGHT_CHECK_FB_LOC,
            &pfOut)) {
        dcn->PreflightReason = pfOut.Reason;
        GuardLog("phx-dcn314: preflight REFUSED reason=%u pipe=%u fmt=%u rot=%u mir=%u sw=%u dcc=%u vmid=%u vp=%u,%u %ux%u pitch=%u pri=0x%llX inuse=0x%llX span=%llu",
                 pfOut.Reason, pfOut.FailingPipe, pfOut.PixelFormat, pfOut.Rotation,
                 pfOut.HMirror, pfOut.SwMode, pfOut.DccEnabled, pfOut.Vmid,
                 pfOut.ViewportXStart, pfOut.ViewportYStart, pfOut.Width, pfOut.Height,
                 pfOut.PitchBytes, (ULONGLONG)pfOut.PrimaryAddr,
                 (ULONGLONG)pfOut.EarliestInuseAddr, (ULONGLONG)pfOut.FetchSpanBytes);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (pfOut.ViewportXStart != 0u || pfOut.ViewportYStart != 0u) {
        dcn->PreflightReason = BC250_PHX_DCN314_PF_ERR_VIEWPORT;
        GuardLog("phx-dcn314: preflight REFUSED non-zero GOP viewport start (%u,%u)",
                 pfOut.ViewportXStart, pfOut.ViewportYStart);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (pfOut.PixelFormat != BC250_PHX_DCN314_PIXEL_FMT_ARGB8888) {
        dcn->PreflightReason = BC250_PHX_DCN314_PF_ERR_FORMAT;
        GuardLog("phx-dcn314: preflight REFUSED non-ARGB8888 GOP pixel format %u",
                 pfOut.PixelFormat);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (Device->Post.Pitch != 0u && pfOut.PitchBytes != Device->Post.Pitch) {
        dcn->PreflightReason = BC250_PHX_DCN314_PF_ERR_PITCH;
        GuardLog("phx-dcn314: preflight REFUSED GOP pitch mismatch hw=%u post=%u",
                 pfOut.PitchBytes, Device->Post.Pitch);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* 5. Disallow Z-state entry via SMU 0x15 param=0 (must verify C2PMSG_91 == 1). */
    status = PhxDcnSendSmuAllowZstates(kmd, dcn, 0u);
    if (!NT_SUCCESS(status)) {
        GuardLog("phx-dcn314: SMU AllowZstatesEntry(0) refused admission (0x%08X)", (ULONG)status);
        return status;
    }

    /* 6. Save GOP handoff state and publish admission. */
    dcn->GopPrimaryAddr = (ULONGLONG)pfOut.PrimaryAddr;
    dcn->GopPitchBytes = (ULONG)pfOut.PitchBytes;
    dcn->GopWidth = (ULONG)pfOut.Width;
    dcn->GopHeight = (ULONG)pfOut.Height;
    dcn->GopSurfaceConfig = (ULONG)pfIn.Pipes[0].SurfaceConfig;
    dcn->GopSwMode = (ULONG)pfOut.SwMode;
    dcn->GopDpgControl = dpgCtrl;
    dcn->GopDpgDimensions = dpgDims;
    dcn->GopDpgR = dpgR;
    dcn->GopDpgG = dpgG;
    dcn->GopDpgB = dpgB;
    dcn->GopOtgVTotal = otgRegs.VTotal;
    dcn->GopOtgVTotalMin = otgVTotalMin;
    dcn->GopOtgVTotalMax = otgVTotalMax;
    dcn->GopOtgVTotalControl = otgVTotalCtrl;
    dcn->GopOtgVBlankStartEnd = otgRegs.VBlankStartEnd;
    dcn->GopOtgVSyncA = otgRegs.VSyncA;
    dcn->OtgTimingModified = FALSE;
    dcn->OtgTiming = otgTiming;

    dcn->CurrentAddr = dcn->GopPrimaryAddr;
    dcn->CurrentPitchBytes = dcn->GopPitchBytes;
    dcn->CurrentFormat = BC250_PLANE_FORMAT_ARGB8888;
    dcn->PreflightReason = BC250_PHX_DCN314_PF_OK;

    /* Capture real panel EDID over eDP AUX0 (best-effort; falls back cleanly to GOP EDID)
     * and populate admitted VTotal-only refresh timings (e.g., 144 Hz + 60 Hz at 704.99 MHz). */
    PhxDcnCaptureAux0Edid(kmd, dcn);
    PhxDcnPopulateRefreshModes(dcn);

    Device->DcnWriteEnabled = TRUE;
    Device->VidPnFlipEnabled = TRUE;
    Device->DcnFirmwareKnown = TRUE;
    Device->DcnFirmwareAddress = PhxDcnMcToPhysical(Device, dcn->GopPrimaryAddr);
    Device->DcnFirmwarePitch = dcn->GopPitchBytes;
    Device->DcnCurrentAddress = Device->DcnFirmwareAddress;
    Device->DcnCurrentPitch = dcn->GopPitchBytes;
    Device->DcnDiverged = FALSE;
    Device->DcnPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    Device->DcnPlaneFormats = FALSE;
    Device->DcnBlanked = ((dpgCtrl & BC250_PHX_DCN314_DPG_CONTROL_EN_MASK) != 0u) ? TRUE : FALSE;
    dcn->Blanked = Device->DcnBlanked;

    InterlockedExchange(&dcn->VsyncArmed, 0L);
    InterlockedExchange(&dcn->VsyncGen, 0L);
    InterlockedExchange(&dcn->Generation, 1L);
    dcn->Initialized = TRUE;
    dcn->Admitted = TRUE;

    GuardLog("phx-dcn314: ADMITTED gop=0x%llX pitch=%u %ux%u total=%ux%u gen=1",
             dcn->GopPrimaryAddr, dcn->GopPitchBytes, dcn->GopWidth, dcn->GopHeight,
             dcn->OtgTiming.HTotal, dcn->OtgTiming.VTotal);
    return STATUS_SUCCESS;
}

NTSTATUS
PhoenixDcn314PrepareInheritedTiming(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_DCN314_STATE *dcn;
    D3DKMDT_VIDEO_SIGNAL_INFO signal;
    ULONG hActive;
    ULONG vActive;
    ULONG hTotal;
    ULONG vTotal;
    ULONGLONG pixelHz;
    ULONGLONG totalPixels;
    BOOLEAN usedDto;

    if (Device == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }

    Device->InheritedSignalValid = FALSE;
    Device->InheritedTmds = FALSE;
    Device->Modeset.InheritedFixed = FALSE;
    Device->Modeset.InheritedSupport = 0u;

    dcn = PhxDcnState(Device);
    if (dcn == NULL || !dcn->Initialized ||
        dcn->OtgTiming.HActive == 0u || dcn->OtgTiming.VActive == 0u ||
        dcn->OtgTiming.HTotal == 0u || dcn->OtgTiming.VTotal == 0u) {
        return STATUS_DEVICE_NOT_READY;
    }

    hActive = (ULONG)dcn->OtgTiming.HActive;
    vActive = (ULONG)dcn->OtgTiming.VActive;
    hTotal = (ULONG)dcn->OtgTiming.HTotal;
    vTotal = (ULONG)dcn->OtgTiming.VTotal;
    totalPixels = (ULONGLONG)hTotal * (ULONGLONG)vTotal;
    if (totalPixels == 0ULL || totalPixels > 0xFFFFFFFFULL) {
        return STATUS_DEVICE_DATA_ERROR;
    }

    usedDto = FALSE;
    pixelHz = PhxDcnComputeBasePixelHz(dcn, &usedDto);

    RtlZeroMemory(&signal, sizeof(signal));
    signal.VideoStandard = D3DKMDT_VSS_OTHER;
    signal.TotalSize.cx = hTotal;
    signal.TotalSize.cy = vTotal;
    signal.ActiveSize.cx = hActive;
    signal.ActiveSize.cy = vActive;
    signal.PixelRate = (SIZE_T)pixelHz;
    signal.HSyncFreq.Numerator = (UINT)pixelHz;
    signal.HSyncFreq.Denominator = (UINT)hTotal;
    signal.VSyncFreq.Numerator = (UINT)pixelHz;
    signal.VSyncFreq.Denominator = (UINT)totalPixels;
    signal.ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;

    Device->InheritedSignal = signal;
    Device->InheritedSignalValid = TRUE;
    Device->Modeset.InheritedFixed = TRUE;
    Device->Modeset.InheritedSupport = BC250_SCALING_BIT(BC250_SCALING_IDENTITY);

    GuardLog("phx-dcn314: inherited timing %ux%u total=%ux%u pclk=%llu Hz (%s) vsync=%u/%u",
             hActive, vActive, hTotal, vTotal, pixelHz, usedDto ? "dto" : "60hz-fallback",
             signal.VSyncFreq.Numerator, signal.VSyncFreq.Denominator);
    return STATUS_SUCCESS;
}

NTSTATUS
PhoenixDcn314BeginStartVisibility(_Inout_ BC250_DEVICE *Device,
                                  _Out_ BOOLEAN *Touched)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    ULONG otg0;
    ULONG peer;
    ULONG i;
    NTSTATUS status;

    *Touched = FALSE;
    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || !dcn->Admitted || dcn->HwAccessLost ||
        !Device->DcnWriteEnabled) {
        return STATUS_DEVICE_NOT_READY;
    }

    otg0 = 0u;
    status = PhxDcnReadOtg(kmd, dcn, 0u, BC250_PHX_DCN314_OTG0_CONTROL, &otg0);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if ((otg0 & BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK) == 0u) {
        return STATUS_NOT_SUPPORTED;
    }
    for (i = 1u; i < BC250_PHX_DCN314_OTG_COUNT; i++) {
        peer = 0u;
        status = PhxDcnReadOtg(kmd, dcn, i, BC250_PHX_DCN314_OTG0_CONTROL, &peer);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        if ((peer & BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK) != 0u) {
            return STATUS_NOT_SUPPORTED;
        }
    }
    return PhxDcnSetVisibilityCore(Device, FALSE, FALSE, Touched);
}

NTSTATUS
PhoenixDcn314SetVisibility(_Inout_ BC250_DEVICE *Device,
                           BOOLEAN Visible)
{
    return PhxDcnSetVisibilityCore(Device, Visible, FALSE, NULL);
}

NTSTATUS
PhoenixDcn314SetSourceVisibility(_Inout_ BC250_DEVICE *Device,
                                 BOOLEAN Visible)
{
    NTSTATUS status;

    if (Device == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    WddmCommitBlankClear(Device);
    if (Device->DisplayStart == BC250_DISPLAY_START_NO_POST) {
        if (Visible) {
            InterlockedExchange(&Device->StartVisibilityPending, 0L);
        }
        return STATUS_SUCCESS;
    }
    status = PhxDcnSetVisibilityCore(Device, Visible, TRUE, NULL);
    if (NT_SUCCESS(status) && Visible) {
        InterlockedExchange(&Device->StartVisibilityPending, 0L);
    }
    return status;
}

BOOLEAN
PhoenixDcn314FlipIsAddressOnly(_In_ const BC250_DEVICE *Device,
                               _In_opt_ const BC250_SCALER_PLAN *Shape,
                               ULONG Pitch,
                               ULONG PlaneFormat)
{
    const PHOENIX_DCN314_STATE *dcn;
    ULONG currentPitch;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return FALSE;
    }
    dcn = PhxDcnState(Device);
    if (dcn == NULL || !dcn->Admitted || dcn->HwAccessLost) {
        return FALSE;
    }
    if (Shape != NULL || Device->PendingVrrVTotalMin != 0u) {
        return FALSE;
    }
    currentPitch = (dcn->CurrentPitchBytes != 0u) ? dcn->CurrentPitchBytes : dcn->GopPitchBytes;
    return (currentPitch != 0u && Pitch == currentPitch && PlaneFormat == dcn->CurrentFormat)
               ? TRUE
               : FALSE;
}

NTSTATUS
PhoenixDcn314FlipSourceAddressShaped(_Inout_ BC250_DEVICE *Device,
                                     ULONGLONG CardAddress,
                                     ULONG Pitch,
                                     ULONG PlaneFormat,
                                     ULONGLONG AllocationBytes,
                                     BOOLEAN Immediate,
                                     _In_opt_ const BC250_SCALER_PLAN *Shape,
                                     _Out_opt_ ULONGLONG *PhysicalOut,
                                     _Out_ BOOLEAN *Wrote)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    const BC250_PLANE_ENCODING *plane;
    ULONGLONG bytes;
    ULONGLONG vramEnd;
    BOOLEAN addrOk;
    NTSTATUS status;

    *Wrote = FALSE;
    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || !dcn->Admitted || dcn->HwAccessLost ||
        !Device->VidPnFlipEnabled || !Device->DcnWriteEnabled) {
        return STATUS_DEVICE_NOT_READY;
    }

    /* M6a admits native 1:1 uncompressed linear 32-bit ARGB8888 only. */
    if (Shape != NULL || PlaneFormat != BC250_PLANE_FORMAT_ARGB8888) {
        InterlockedIncrement(&Device->DcnFlipRefused);
        return STATUS_NOT_SUPPORTED;
    }
    if (Device->Modeset.InheritedFixed && Pitch != dcn->GopPitchBytes) {
        InterlockedIncrement(&Device->DcnFlipRefused);
        return STATUS_NOT_SUPPORTED;
    }

    plane = Bc250PlaneEncoding(PlaneFormat);
    bytes = 0ULL;
    if (plane == NULL ||
        !DcnLinearSurfaceBytes(dcn->GopWidth, dcn->GopHeight, Pitch, plane->BytesPerPixel, &bytes) ||
        bytes == 0ULL || bytes > AllocationBytes) {
        InterlockedIncrement(&Device->DcnFlipRefused);
        return STATUS_INVALID_PARAMETER;
    }

    /* DCN 3.1.4 HUBP consumes 48-bit GPU MC addresses directly (4 KiB aligned). */
    if ((CardAddress & 0xFFFULL) != 0ULL ||
        (CardAddress & ~PHX_DCN_MC_48BIT_MASK) != 0ULL) {
        InterlockedIncrement(&Device->DcnFlipRefused);
        return STATUS_ACCESS_DENIED;
    }

    addrOk = FALSE;
    if (CardAddress == dcn->GopPrimaryAddr && Pitch == dcn->GopPitchBytes) {
        addrOk = TRUE;
    } else if (Device->VramEnabled && Device->VramLength != 0ULL &&
               Device->VramMcBase <= (MAXULONGLONG - Device->VramLength)) {
        vramEnd = Device->VramMcBase + Device->VramLength;
        if (CardAddress >= Device->VramMcBase && CardAddress < vramEnd &&
            bytes <= (vramEnd - CardAddress)) {
            addrOk = TRUE;
        }
    }
    if (!addrOk) {
        InterlockedIncrement(&Device->DcnFlipRefused);
        return STATUS_ACCESS_DENIED;
    }

    if (PhysicalOut != NULL) {
        *PhysicalOut = CardAddress;
    }

    if (Immediate && !PhoenixDcn314FlipIsAddressOnly(Device, Shape, Pitch, PlaneFormat)) {
        Immediate = FALSE;
    }

    InterlockedIncrement(&Device->DcnSurfaceSequence);
    *Wrote = TRUE;
    status = PhxDcnFlipWriteSequence(Device, kmd, dcn, CardAddress, Pitch,
                                     plane->BytesPerPixel, Immediate);
    if (NT_SUCCESS(status)) {
        if (Immediate) {
            InterlockedIncrement(&Device->DcnImmediateFlips);
        }
        dcn->CurrentAddr = CardAddress;
        dcn->CurrentPitchBytes = Pitch;
        Device->DcnCurrentAddress = PhxDcnMcToPhysical(Device, CardAddress);
        Device->DcnCurrentPitch = Pitch;
        Device->DcnDiverged = (CardAddress != dcn->GopPrimaryAddr ||
                               Pitch != dcn->GopPitchBytes) ? TRUE : FALSE;
        InterlockedIncrement(&dcn->FlipCount);
        InterlockedIncrement(&Device->DcnFlipsHardware);
    } else {
        InterlockedIncrement(&Device->DcnFlipRefused);
    }
    InterlockedIncrement(&Device->DcnSurfaceSequence);
    return status;
}

NTSTATUS
PhoenixDcn314ReadScanoutAddress(_In_ const BC250_DEVICE *Device,
                                _Out_ ULONGLONG *CardAddress)
{
    const PHOENIX_KMD_STATE *kmd;
    const PHOENIX_DCN314_STATE *dcn;
    ULONGLONG mcAddr;
    ULONGLONG vramEnd;
    NTSTATUS status;

    *CardAddress = 0ULL;
    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || !dcn->Initialized || dcn->HwAccessLost) {
        return STATUS_DEVICE_NOT_READY;
    }

    mcAddr = 0ULL;
    status = PhxDcnReadEarliestInuseMc(kmd, dcn, &mcAddr);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if (mcAddr != dcn->GopPrimaryAddr) {
        if (!Device->VramEnabled || Device->VramLength == 0ULL ||
            Device->VramMcBase > (MAXULONGLONG - Device->VramLength)) {
            return STATUS_DEVICE_NOT_READY;
        }
        vramEnd = Device->VramMcBase + Device->VramLength;
        if (mcAddr < Device->VramMcBase || mcAddr >= vramEnd) {
            return STATUS_DEVICE_NOT_READY;
        }
    }

    *CardAddress = mcAddr;
    return STATUS_SUCCESS;
}

BOOLEAN
PhoenixDcn314FlipPending(_In_ const BC250_DEVICE *Device,
                         ULONGLONG RequestedAddress)
{
    const PHOENIX_KMD_STATE *kmd;
    const PHOENIX_DCN314_STATE *dcn;
    ULONG flipCtrl;
    ULONGLONG scanned;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return TRUE;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || !dcn->Admitted || dcn->HwAccessLost) {
        return TRUE;
    }

    flipCtrl = 0u;
    if (!NT_SUCCESS(PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL, &flipCtrl))) {
        return TRUE;
    }
    if ((flipCtrl & BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING) != 0u) {
        return TRUE;
    }

    scanned = 0ULL;
    if (!NT_SUCCESS(PhoenixDcn314ReadScanoutAddress(Device, &scanned))) {
        return TRUE;
    }
    return (scanned != RequestedAddress) ? TRUE : FALSE;
}

ULONG
PhoenixDcn314ImmediateObserve(_Inout_ BC250_DEVICE *Device,
                              ULONGLONG CardAddress,
                              ULONGLONG Physical,
                              LONGLONG ProgramStartQpc,
                              LONGLONG ProgramEndQpc,
                              _In_ volatile LONG *Generation,
                              ULONG ExpectedGeneration,
                              ULONG Flags)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    BC250_DCN_IMMEDIATE_RECORD record;
    BC250_DCN_IMMEDIATE_RECORD *slot;
    LONGLONG frequency;
    ULONGLONG request;
    LARGE_INTEGER now;
    LONG us;
    ULONGLONG primary;
    ULONG value;
    ULONG steps;
    LONG sequence;
    LONG previousFrame;
    BOOLEAN pendingSet;
    NTSTATUS status;

    RtlZeroMemory(&record, sizeof(record));
    request = Physical & PHX_DCN_MC_48BIT_MASK & ~0xFFULL;
    frequency = (Device != NULL) ? Device->DcnQpcFrequency : 0LL;

    record.CardAddress = CardAddress;
    record.Physical = request;
    record.Flags = Flags;
    record.Generation = ExpectedGeneration;
    record.ReadStatus = STATUS_DEVICE_NOT_READY;
    record.FirstUs = -1;
    record.ClearUs = -1;
    record.DoneUs = -1;
    record.EndUs = -1;
    record.ProgramUs = PhxDcnQpcUs(ProgramEndQpc - ProgramStartQpc, frequency);

    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (Device == NULL || kmd == NULL || dcn == NULL ||
        !dcn->Admitted || dcn->HwAccessLost) {
        record.Outcome = BC250_DCN_IMMEDIATE_READ_FAILED;
    } else if ((ULONG)InterlockedCompareExchange(Generation, 0, 0) != ExpectedGeneration) {
        record.Outcome = BC250_DCN_IMMEDIATE_SUPERSEDED;
    } else {
        pendingSet = TRUE;
        (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_STATUS_FRAME_COUNT, &record.Frame);
        (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_STATUS_POSITION, &record.PositionBefore);
        for (steps = 0u;; steps++) {
            now = KeQueryPerformanceCounter(NULL);
            us = PhxDcnQpcUs(now.QuadPart - ProgramStartQpc, frequency);
            if (steps != 0u &&
                ((us - record.ProgramUs) >= (LONG)BC250_DCN_IMMEDIATE_OBSERVE_US ||
                 steps >= BC250_DCN_IMMEDIATE_OBSERVE_US)) {
                break;
            }
            if (steps == 0u) {
                record.FirstUs = us;
            }
            record.Samples++;
            value = 0u;
            primary = 0ULL;
            status = PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL, &value);
            if (NT_SUCCESS(status)) {
                if (steps == 0u) {
                    record.Control = value;
                }
                pendingSet = ((value & BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING) != 0u) ? TRUE : FALSE;
                if (!pendingSet && record.ClearUs < 0) {
                    record.ClearUs = us;
                }
                status = PhxDcnReadPrimaryMc(kmd, dcn, &primary);
            }
            record.ReadStatus = status;
            record.Observed = NT_SUCCESS(status) ? primary : 0ULL;
            if (NT_SUCCESS(status) && !pendingSet && primary == request) {
                record.DoneUs = us;
                break;
            }
            now = KeQueryPerformanceCounter(NULL);
            if ((PhxDcnQpcUs(now.QuadPart - ProgramStartQpc, frequency) - record.ProgramUs) >=
                    (LONG)BC250_DCN_IMMEDIATE_OBSERVE_US ||
                steps >= BC250_DCN_IMMEDIATE_OBSERVE_US) {
                break;
            }
            KeStallExecutionProcessor(1u);
        }

        now = KeQueryPerformanceCounter(NULL);
        record.EndUs = PhxDcnQpcUs(now.QuadPart - ProgramStartQpc, frequency);
        if ((record.EndUs - record.ProgramUs) > (LONG)BC250_DCN_IMMEDIATE_OBSERVE_US) {
            InterlockedIncrement(&Device->DcnImmediateOverruns);
        }
        (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_STATUS_POSITION, &record.PositionAfter);
        if ((ULONG)InterlockedCompareExchange(Generation, 0, 0) != ExpectedGeneration) {
            record.Outcome = BC250_DCN_IMMEDIATE_SUPERSEDED;
        } else if (record.DoneUs >= 0) {
            record.Outcome = ((record.DoneUs - record.ProgramUs) >= (LONG)BC250_DCN_IMMEDIATE_OBSERVE_US)
                                 ? BC250_DCN_IMMEDIATE_DONE_LATE
                                 : BC250_DCN_IMMEDIATE_DONE;
        } else if (!NT_SUCCESS(record.ReadStatus)) {
            record.Outcome = BC250_DCN_IMMEDIATE_READ_FAILED;
        } else if (pendingSet) {
            record.Outcome = BC250_DCN_IMMEDIATE_PENDING;
        } else {
            record.Outcome = BC250_DCN_IMMEDIATE_PRIMARY_OTHER;
        }
    }

    if (Device != NULL) {
        InterlockedIncrement(&Device->DcnImmediateOutcomes[record.Outcome]);
        if (record.Outcome == BC250_DCN_IMMEDIATE_DONE) {
            InterlockedExchangeAdd64(&Device->DcnImmediateDoneSumUs, record.DoneUs);
            PhxDcnAtomicMax(&Device->DcnImmediateDoneMaxUs, record.DoneUs);
        }
        if (record.EndUs >= 0) {
            PhxDcnAtomicMax(&Device->DcnImmediateObserveMaxUs, record.EndUs);
        }
        sequence = InterlockedIncrement(&Device->DcnImmediateRecordNext);
        if (record.Samples != 0u) {
            previousFrame = InterlockedExchange(&Device->DcnImmediateLastFrame, (LONG)record.Frame);
            if (sequence > 1 && previousFrame == (LONG)record.Frame) {
                InterlockedIncrement(&Device->DcnImmediateSameFrame);
            }
        }
        record.Sequence = sequence;
        slot = &Device->DcnImmediateRecords[(ULONG)(sequence - 1) % BC250_DCN_IMMEDIATE_RECORDS];
        InterlockedIncrement(&slot->Version);
        RtlCopyMemory((PUCHAR)slot + FIELD_OFFSET(BC250_DCN_IMMEDIATE_RECORD, Sequence),
                      (const UCHAR *)&record + FIELD_OFFSET(BC250_DCN_IMMEDIATE_RECORD, Sequence),
                      sizeof(record) - FIELD_OFFSET(BC250_DCN_IMMEDIATE_RECORD, Sequence));
        InterlockedIncrement(&slot->Version);
    }
    return record.Outcome;
}

int
PhoenixDcn314PlaneBlanked(_In_ const BC250_DEVICE *Device)
{
    const PHOENIX_KMD_STATE *kmd;
    const PHOENIX_DCN314_STATE *dcn;
    ULONG cntl;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return -1;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || !dcn->Initialized || dcn->HwAccessLost) {
        return -1;
    }

    cntl = 0u;
    if (!NT_SUCCESS(PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &cntl))) {
        return -1;
    }
    return ((cntl & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u) ? 1 : 0;
}

NTSTATUS
PhoenixDcn314ReadScanLine(_In_ const BC250_DEVICE *Device,
                          _Out_ BOOLEAN *InBlank,
                          _Out_ UINT *ScanLine)
{
    const PHOENIX_KMD_STATE *kmd;
    const PHOENIX_DCN314_STATE *dcn;
    ULONG bounds;
    ULONG totalReg;
    ULONG position;
    ULONG start;
    ULONG end;
    ULONG total;
    ULONG line;
    NTSTATUS status;

    *InBlank = FALSE;
    *ScanLine = 0u;
    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || !dcn->Admitted || dcn->HwAccessLost) {
        return STATUS_DEVICE_NOT_READY;
    }

    bounds = 0u;
    totalReg = 0u;
    position = 0u;
    status = PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_V_BLANK_START_END, &bounds);
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_V_TOTAL, &totalReg);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_STATUS_POSITION, &position);
    }
    if (!NT_SUCCESS(status)) {
        return status;
    }

    start = (bounds & BC250_PHX_DCN314_OTG_V_BLANK_START_MASK) >>
            BC250_PHX_DCN314_OTG_V_BLANK_START_SHIFT;
    end = (bounds & BC250_PHX_DCN314_OTG_V_BLANK_END_MASK) >>
          BC250_PHX_DCN314_OTG_V_BLANK_END_SHIFT;
    total = (totalReg & BC250_PHX_DCN314_OTG_V_TOTAL_MASK) + 1u;
    line = (position & BC250_PHX_DCN314_OTG_POS_VERT_MASK) >>
           BC250_PHX_DCN314_OTG_POS_VERT_SHIFT;

    if (total <= 1u || start >= total || end >= total || line >= total || start == end) {
        return STATUS_DEVICE_NOT_READY;
    }

    *InBlank = (start < end)
                   ? ((line >= start && line < end) ? TRUE : FALSE)
                   : ((line >= start || line < end) ? TRUE : FALSE);
    *ScanLine = (*InBlank) ? 0u : (UINT)((line + total - end) % total);
    return STATUS_SUCCESS;
}

NTSTATUS
PhoenixDcn314VsyncEnable(_Inout_ BC250_DEVICE *Device,
                         BOOLEAN On)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    PHX_DCN_VSYNC_CHANGE chg;
    BOOLEAN returned;
    NTSTATUS status;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || !dcn->Initialized || dcn->Unwound ||
        dcn->HwAccessLost || Device->Dxgk.DxgkCbSynchronizeExecution == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (On && !dcn->Admitted) {
        return STATUS_DEVICE_NOT_READY;
    }

    chg.Device = Device;
    chg.Kmd = kmd;
    chg.Dcn = dcn;
    chg.On = On;
    chg.Status = STATUS_DEVICE_NOT_READY;
    returned = FALSE;

    status = Device->Dxgk.DxgkCbSynchronizeExecution(
        Device->Dxgk.DeviceHandle,
        PhxDcnVsyncEnableSynchronized,
        &chg,
        0u,
        &returned);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (!returned) {
        return NT_SUCCESS(chg.Status) ? STATUS_UNSUCCESSFUL : chg.Status;
    }
    return chg.Status;
}

BOOLEAN
PhoenixDcn314VsyncInterrupt(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    ULONG gss;
    ULONG ackVal;
    LONG gen;

    if (Device == NULL) {
        return FALSE;
    }
    InterlockedExchange64(&Device->DcnVsyncEntryTime, (LONG64)KeQueryInterruptTime());
    if (Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return FALSE;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || kmd->Bar5Regs == NULL || dcn->HwAccessLost) {
        InterlockedIncrement(&Device->DcnVsyncNoMmio);
        return FALSE;
    }
    if (!dcn->Admitted || !Device->VidPnFlipEnabled) {
        InterlockedIncrement(&Device->DcnVsyncFlipDisabled);
        return FALSE;
    }
    if (InterlockedCompareExchange(&dcn->VsyncArmed, 0L, 0L) == 0L) {
        InterlockedIncrement(&Device->DcnVsyncUnarmed);
        return FALSE;
    }

    gss = 0u;
    if (!NT_SUCCESS(PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS, &gss))) {
        InterlockedIncrement(&Device->DcnVsyncReadFailed);
        InterlockedIncrement(&Device->DcnVsyncRefused);
        return FALSE;
    }
    InterlockedExchange(&Device->DcnVsyncLastStatus, (LONG)gss);

    if ((gss & BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_OCCURRED) == 0u) {
        InterlockedIncrement(&Device->DcnVsyncNoEvent);
        return FALSE;
    }

    ackVal = Bc250PhxDcn314VsyncAckValue(gss, 1);
    if (!NT_SUCCESS(PhxDcnWriteSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS, ackVal))) {
        InterlockedIncrement(&Device->DcnVsyncAckFailed);
        InterlockedIncrement(&Device->DcnVsyncRefused);
        return FALSE;
    }

    gen = InterlockedCompareExchange(&dcn->Generation, 0L, 0L);
    InterlockedExchange(&dcn->VsyncGen, gen);
    InterlockedExchange64(&Device->DcnVsyncAckTime, (LONG64)KeQueryInterruptTime());
    InterlockedIncrement(&dcn->VsyncCount);
    InterlockedIncrement(&Device->DcnVsyncTicks);
    InterlockedIncrement(&Device->DcnVsyncAcked);
    if (Device->Dxgk.DxgkCbQueueDpc != NULL) {
        Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
    }
    return TRUE;
}

void
PhoenixDcn314CommitBlankLift(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;

    if (Device == NULL || InterlockedCompareExchange(&Device->CommitBlankPending, 0L, 0L) == 0L) {
        return;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (InterlockedCompareExchange(&Device->StartVisibilityPending, 0L, 0L) == 0L &&
        Device->SourceVisible && Device->DcnWriteEnabled &&
        kmd != NULL && dcn != NULL && dcn->Admitted && !dcn->HwAccessLost &&
        !dcn->MonitorPoweredOff) {
        if (NT_SUCCESS(PhxDcnWriteSeg2(kmd, dcn, BC250_PHX_DCN314_DPG0_CONTROL, 0u))) {
            (void)PhxDcnWriteSeg2(kmd, dcn, BC250_PHX_DCN314_DPG0_COLOUR_R_CR, 0u);
            (void)PhxDcnWriteSeg2(kmd, dcn, BC250_PHX_DCN314_DPG0_COLOUR_G_Y, 0u);
            (void)PhxDcnWriteSeg2(kmd, dcn, BC250_PHX_DCN314_DPG0_COLOUR_B_CB, 0u);
            (void)PhxDcnWriteSeg2(kmd, dcn, BC250_PHX_DCN314_DPG0_RAMP_CONTROL, 0u);
            Device->DcnBlanked = FALSE;
            dcn->Blanked = FALSE;
            InterlockedExchange(&Device->CommitBlankPending, 0L);
        }
    } else {
        InterlockedExchange(&Device->CommitBlankPending, 0L);
    }
}

/* ---- Conditional Unwind & Post-Display Restore (H2) ----------------------- */

static void
PhxDcnResumeHubpIfBlanked(_In_ const PHOENIX_KMD_STATE *Kmd,
                          _In_ const PHOENIX_DCN314_STATE *Dcn)
{
    ULONG hubpCntl = 0u;

    if (NT_SUCCESS(PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &hubpCntl)) &&
        (hubpCntl & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u) {
        (void)PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL,
                              hubpCntl & ~(BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                                           BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE));
    }
}

static NTSTATUS
PhxDcnRestoreCore(_Inout_ BC250_DEVICE *Device,
                  BOOLEAN Serialized)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    NTSTATUS status;
    NTSTATUS irqStatus;
    NTSTATUS dpgStatus;
    ULONG waited;
    ULONG flipCtrl;
    ULONGLONG scanned;
    BOOLEAN needFlip;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || !dcn->Initialized) {
        return STATUS_SUCCESS;
    }
    if (dcn->Unwound) {
        return STATUS_SUCCESS;
    }

    /* 1. Close flip admission immediately. */
    dcn->Admitted = FALSE;
    Device->VidPnFlipEnabled = FALSE;

    /* 2. If hardware access is already lost: perform ZERO MMIO. */
    if (dcn->HwAccessLost) {
        InterlockedExchange(&dcn->VsyncArmed, 0L);
        InterlockedExchange(&Device->DcnVsyncArmed, 0L);
        InterlockedExchange(&Device->DcnVsyncAcked, 0L);
        InterlockedIncrement(&dcn->Generation);
        return STATUS_DEVICE_NOT_READY;
    }

    /* 3. Disable & readback-verify VSync IRQ. */
    if (!Serialized && KeGetCurrentIrql() <= DISPATCH_LEVEL &&
        Device->Dxgk.DxgkCbSynchronizeExecution != NULL) {
        irqStatus = PhoenixDcn314VsyncEnable(Device, FALSE);
    } else {
        irqStatus = PhxDcnDisableVsyncDirect(Device, kmd, dcn);
    }

    /* 4. Drain queued DPCs at PASSIVE_LEVEL, then bump Generation & clear latches. */
    if (!Serialized && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        KeFlushQueuedDpcs();
    }
    InterlockedIncrement(&dcn->Generation);
    InterlockedExchange(&Device->DcnVsyncAcked, 0L);

    /* 5. Restore GOP primary surface address/pitch if diverged or pending.
     * Never unblank HUBP0 before PRI_ADDR points back to GopPrimaryAddr. */
    status = STATUS_SUCCESS;
    needFlip = (dcn->CurrentAddr != dcn->GopPrimaryAddr ||
                dcn->CurrentPitchBytes != dcn->GopPitchBytes ||
                Device->DcnDiverged) ? TRUE : FALSE;

    if (!needFlip) {
        ULONGLONG priAddr = 0ULL;
        flipCtrl = 0u;
        scanned = 0ULL;
        if (!NT_SUCCESS(PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL, &flipCtrl)) ||
            (flipCtrl & BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING) != 0u ||
            !NT_SUCCESS(PhxDcnReadPrimaryMc(kmd, dcn, &priAddr)) ||
            priAddr != dcn->GopPrimaryAddr ||
            !NT_SUCCESS(PhxDcnReadEarliestInuseMc(kmd, dcn, &scanned)) ||
            scanned != dcn->GopPrimaryAddr) {
            needFlip = TRUE;
        }
    }

    if (needFlip && dcn->GopPrimaryAddr != 0ULL && dcn->GopPitchBytes != 0u) {
        status = PhxDcnFlipWriteSequence(Device, kmd, dcn,
                                         dcn->GopPrimaryAddr, dcn->GopPitchBytes,
                                         4u, FALSE);
        if (NT_SUCCESS(status)) {
            /* Undo any DcnFaultBlank on HUBP0 ONLY after PRI_ADDR points back to
             * GopPrimaryAddr so DMA fetches never resume on a stale surface. */
            PhxDcnResumeHubpIfBlanked(kmd, dcn);
            waited = 0u;
            for (;;) {
                flipCtrl = 0u;
                scanned = 0ULL;
                status = PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL, &flipCtrl);
                if (!NT_SUCCESS(status)) {
                    break;
                }
                if ((flipCtrl & BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING) == 0u &&
                    NT_SUCCESS(PhxDcnReadEarliestInuseMc(kmd, dcn, &scanned)) &&
                    scanned == dcn->GopPrimaryAddr) {
                    status = STATUS_SUCCESS;
                    break;
                }
                if (waited >= PHX_DCN_RESTORE_POLL_MAX_US) {
                    status = STATUS_IO_TIMEOUT;
                    break;
                }
                KeStallExecutionProcessor(PHX_DCN_POLL_STEP_US);
                waited += PHX_DCN_POLL_STEP_US;
            }
        }
    } else if (!needFlip) {
        /* Verified FLIP_PENDING == 0, PRI_ADDR == GopPrimaryAddr, and
         * EARLIEST_INUSE == GopPrimaryAddr; safe to unblank HUBP0 now. */
        PhxDcnResumeHubpIfBlanked(kmd, dcn);
    }

    /* 5b. Restore GOP OTG0 vertical timing (V_TOTAL/MIN/MAX/BLANK/SYNC) before unblanking if changed.
     * VSync is disabled and flips are closed above, so direct Serialized programming is safe. */
    if (dcn->OtgTimingModified) {
        NTSTATUS otgStatus = PhxDcnProgramOtgVTiming(Device, kmd, dcn,
                                                     dcn->GopOtgVTotal,
                                                     dcn->GopOtgVTotalMin,
                                                     dcn->GopOtgVTotalMax,
                                                     dcn->GopOtgVBlankStartEnd,
                                                     dcn->GopOtgVSyncA,
                                                     TRUE);
        if (NT_SUCCESS(otgStatus)) {
            dcn->OtgTimingModified = FALSE;
            dcn->ActiveRefreshIndex = 0u;
        }
    }

    /* 5c. Restore GOP eDP backlight PWM register if modified.
     * Unconditionally acquire BacklightLock (when !Serialized and <= APC_LEVEL)
     * so any in-flight monitor.sys brightness callback has drained before
     * checking BacklightModified and restoring GopBlPwmCntl. */
    {
        BOOLEAN blLocked = (!Serialized && KeGetCurrentIrql() <= APC_LEVEL) ? TRUE : FALSE;
        if (blLocked) {
            ExAcquireFastMutex(&dcn->BacklightLock);
        }
        if (dcn->BacklightModified && dcn->BacklightSupported) {
            if (NT_SUCCESS(PhxDcnWriteBacklightReg(kmd, dcn, dcn->GopBlPwmCntl, FALSE))) {
                dcn->CurrentBrightness = (UCHAR)Bc250PhxDcn314PwmDutyToLevel(
                    (uint32_t)dcn->GopBlPwmCntl, (uint32_t)dcn->GopBlPwmPeriodCntl);
                dcn->SavedBrightness = dcn->CurrentBrightness;
                dcn->BacklightModified = FALSE;
            }
        }
        if (blLocked) {
            ExReleaseFastMutex(&dcn->BacklightLock);
        }
    }

    /* 6. Unblank OPP DPG0 ONLY after confirming scanout is on the GOP surface. */
    dpgStatus = STATUS_SUCCESS;
    if (NT_SUCCESS(status)) {
        dcn->CurrentAddr = dcn->GopPrimaryAddr;
        dcn->CurrentPitchBytes = dcn->GopPitchBytes;
        Device->DcnCurrentAddress = PhxDcnMcToPhysical(Device, dcn->GopPrimaryAddr);
        Device->DcnCurrentPitch = dcn->GopPitchBytes;
        Device->DcnDiverged = FALSE;

        dpgStatus = PhxDcnProgramDpg(kmd, dcn, FALSE, NULL);
        if (NT_SUCCESS(dpgStatus)) {
            Device->DcnBlanked = FALSE;
        }
    }

    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (!NT_SUCCESS(dpgStatus)) {
        return dpgStatus;
    }
    return irqStatus;
}

NTSTATUS
PhoenixDcn314RestorePostDisplaySerialized(_Inout_ BC250_DEVICE *Device)
{
    return PhxDcnRestoreCore(Device, TRUE);
}

NTSTATUS
PhoenixDcn314Stop(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_DCN314_STATE *dcn;
    NTSTATUS status;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_SUCCESS;
    }
    dcn = PhxDcnState(Device);
    if (dcn == NULL || !dcn->Initialized || dcn->Unwound) {
        return STATUS_SUCCESS;
    }

    if (dcn->HwAccessLost) {
        (void)PhxDcnRestoreCore(Device, FALSE);
        if (KeGetCurrentIrql() <= APC_LEVEL) {
            ExAcquireFastMutex(&dcn->BacklightLock);
            dcn->Admitted = FALSE;
            dcn->Unwound = TRUE;
            Device->DcnWriteEnabled = FALSE;
            ExReleaseFastMutex(&dcn->BacklightLock);
        } else {
            dcn->Admitted = FALSE;
            dcn->Unwound = TRUE;
            Device->DcnWriteEnabled = FALSE;
        }
        GuardLog("phx-dcn314: stop: hw access lost, 0 MMIO performed (flips=%ld vsync=%ld)",
                 InterlockedCompareExchange(&dcn->FlipCount, 0L, 0L),
                 InterlockedCompareExchange(&dcn->VsyncCount, 0L, 0L));
        return STATUS_SUCCESS;
    }

    status = PhxDcnRestoreCore(Device, FALSE);
    if (KeGetCurrentIrql() <= APC_LEVEL) {
        /* Unconditional BacklightLock teardown barrier: ensures any in-flight
         * monitor.sys brightness callback has drained and cannot touch BAR5
         * after PhoenixDcn314Stop returns to PhoenixUnmapBars. */
        ExAcquireFastMutex(&dcn->BacklightLock);
        dcn->Admitted = FALSE;
        dcn->Unwound = TRUE;
        Device->DcnWriteEnabled = FALSE;
        ExReleaseFastMutex(&dcn->BacklightLock);
    } else {
        dcn->Admitted = FALSE;
        dcn->Unwound = TRUE;
        Device->DcnWriteEnabled = FALSE;
    }
    GuardLog("phx-dcn314: stop: restore status=0x%08X gop=0x%llX flips=%ld vsync=%ld",
             (ULONG)status, dcn->GopPrimaryAddr,
             InterlockedCompareExchange(&dcn->FlipCount, 0L, 0L),
             InterlockedCompareExchange(&dcn->VsyncCount, 0L, 0L));
    return status;
}

void
PhoenixDcn314MarkAccessLost(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_DCN314_STATE *dcn;

    if (Device == NULL) {
        return;
    }
    dcn = PhxDcnState(Device);
    if (dcn == NULL) {
        return;
    }
    dcn->HwAccessLost = TRUE;
    dcn->Admitted = FALSE;
    Device->VidPnFlipEnabled = FALSE;
    InterlockedExchange(&dcn->VsyncArmed, 0L);
    InterlockedExchange(&Device->DcnVsyncArmed, 0L);
    InterlockedIncrement(&dcn->Generation);
}

BOOLEAN
PhoenixDcn314IsActive(_In_ const BC250_DEVICE *Device)
{
    const PHOENIX_DCN314_STATE *dcn;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return FALSE;
    }
    dcn = PhxDcnState(Device);
    return (dcn != NULL && dcn->Initialized && dcn->Admitted && !dcn->HwAccessLost) ? TRUE : FALSE;
}

NTSTATUS
PhoenixDcn314QueryEdid(_In_ const BC250_DEVICE *Device,
                       ULONG Offset,
                       _Out_writes_bytes_(Length) PUCHAR Buffer,
                       ULONG Length)
{
    const PHOENIX_DCN314_STATE *dcn;
    ULONG copy;

    if (Device == NULL || Buffer == NULL || Length == 0u) {
        return STATUS_INVALID_PARAMETER;
    }
    dcn = PhxDcnState(Device);
    if (dcn == NULL || !dcn->EdidValid || dcn->EdidBytes < BC250_EDID_BLOCK) {
        return STATUS_MONITOR_NO_DESCRIPTOR;
    }
    if (Offset >= dcn->EdidBytes) {
        return STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
    }
    copy = min(Length, dcn->EdidBytes - Offset);
    RtlCopyMemory(Buffer, dcn->Edid + Offset, copy);
    if (copy < Length) {
        RtlZeroMemory(Buffer + copy, Length - copy);
    }
    return STATUS_SUCCESS;
}

int
PhoenixDcn314HubpDrained(_In_ const BC250_DEVICE *Device)
{
    const PHOENIX_KMD_STATE *kmd;
    const PHOENIX_DCN314_STATE *dcn;
    ULONG cntl = 0u;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return -1;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || !dcn->Initialized || dcn->HwAccessLost) {
        return -1;
    }
    if (!NT_SUCCESS(PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &cntl))) {
        return -1;
    }
    return Bc250FlipDrained(1u,
                            (cntl & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u,
                            (cntl & BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE) != 0u,
                            (cntl & BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ) != 0u) ? 1 : 0;
}

int
PhoenixDcn314OtgRunning(_In_ const BC250_DEVICE *Device)
{
    const PHOENIX_KMD_STATE *kmd;
    const PHOENIX_DCN314_STATE *dcn;
    ULONG otg = 0u;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return -1;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || !dcn->Initialized || dcn->HwAccessLost) {
        return -1;
    }
    if (!NT_SUCCESS(PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_CONTROL, &otg))) {
        return -1;
    }
    return ((otg & BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK) != 0u) ? 1 : 0;
}

NTSTATUS
PhoenixDcn314FaultBlank(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    ULONG cntl = 0u;
    NTSTATUS status;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || !dcn->Initialized || dcn->HwAccessLost || !Device->DcnWriteEnabled) {
        return STATUS_DEVICE_NOT_READY;
    }
    status = PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &cntl);
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteSeg2(kmd, dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL,
                                 cntl | BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                                 BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE);
    }
    return status;
}

NTSTATUS
PhoenixDcn314WriterBridge(_Inout_ BC250_DEVICE *Device,
                          _In_ volatile LONG *Generation,
                          ULONG ExpectedGeneration,
                          _Out_ BOOLEAN *Wrote,
                          _Out_ BC250_DCN_WRITER_BRIDGE *Bridge)
{
    PHOENIX_DCN314_STATE *dcn;
    LARGE_INTEGER start;
    LARGE_INTEGER now;
    ULONGLONG bytes = 0ULL;
    ULONGLONG programmed = 0ULL;
    NTSTATUS status;

    *Wrote = FALSE;
    RtlZeroMemory(Bridge, sizeof(*Bridge));
    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    dcn = PhxDcnState(Device);
    if (dcn == NULL || !dcn->Admitted || dcn->HwAccessLost ||
        !Device->VidPnFlipEnabled || Device->DcnQpcFrequency <= 0 ||
        dcn->GopPrimaryAddr == 0ULL || dcn->GopPitchBytes == 0u) {
        return STATUS_DEVICE_NOT_READY;
    }
    if ((ULONG)InterlockedCompareExchange(Generation, 0, 0) != ExpectedGeneration) {
        return STATUS_DEVICE_BUSY;
    }
    start = KeQueryPerformanceCounter(NULL);
    Bridge->Physical = dcn->GopPrimaryAddr;
    Bridge->Pitch = dcn->GopPitchBytes;

    if (!PhoenixDcn314FlipPending(Device, dcn->GopPrimaryAddr)) {
        now = KeQueryPerformanceCounter(NULL);
        Bridge->ProgramEndQpc = now.QuadPart;
        Bridge->Retired = TRUE;
        return STATUS_SUCCESS;
    }

    if (!DcnLinearSurfaceBytes(dcn->GopWidth, dcn->GopHeight, dcn->GopPitchBytes, 4u, &bytes)) {
        return STATUS_INVALID_PARAMETER;
    }
    status = PhoenixDcn314FlipSourceAddressShaped(
        Device, dcn->GopPrimaryAddr, dcn->GopPitchBytes,
        BC250_PLANE_FORMAT_ARGB8888, bytes, TRUE, NULL, &programmed, Wrote);
    now = KeQueryPerformanceCounter(NULL);
    Bridge->ProgramEndQpc = now.QuadPart;
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (programmed != dcn->GopPrimaryAddr) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (PhxDcnQpcUs(now.QuadPart - start.QuadPart, Device->DcnQpcFrequency) > (LONG)BC250_DCN_IMMEDIATE_OBSERVE_US) {
        InterlockedIncrement(&Device->DcnImmediateOverruns);
        return STATUS_IO_TIMEOUT;
    }
    if ((ULONG)InterlockedCompareExchange(Generation, 0, 0) != ExpectedGeneration) {
        return STATUS_DEVICE_BUSY;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
PhoenixDcn314WriterBridgeRetire(_Inout_ BC250_DEVICE *Device,
                                _In_ volatile LONG *Generation,
                                ULONG ExpectedGeneration,
                                _In_ const BC250_DCN_WRITER_BRIDGE *Bridge)
{
    PHOENIX_DCN314_STATE *dcn;
    LARGE_INTEGER now;
    LONG elapsed;
    ULONG steps;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    dcn = PhxDcnState(Device);
    if (dcn == NULL || !dcn->Initialized || dcn->HwAccessLost ||
        Device->DcnQpcFrequency <= 0 || Bridge->Physical == 0ULL || Bridge->Pitch == 0u) {
        return STATUS_DEVICE_NOT_READY;
    }
    if ((ULONG)InterlockedCompareExchange(Generation, 0, 0) != ExpectedGeneration) {
        return STATUS_DEVICE_BUSY;
    }
    if (Bridge->Retired) {
        return STATUS_SUCCESS;
    }
    for (steps = 0u; steps < (BC250_DCN_WRITER_RETIRE_US / 50u); steps++) {
        BOOLEAN effective;

        now = KeQueryPerformanceCounter(NULL);
        elapsed = PhxDcnQpcUs(now.QuadPart - Bridge->ProgramEndQpc, Device->DcnQpcFrequency);
        if (elapsed < 0 || elapsed >= (LONG)BC250_DCN_WRITER_RETIRE_US) {
            break;
        }
        if ((ULONG)InterlockedCompareExchange(Generation, 0, 0) != ExpectedGeneration) {
            return STATUS_DEVICE_BUSY;
        }
        effective = PhoenixDcn314FlipPending(Device, Bridge->Physical) ? FALSE : TRUE;
        if (effective) {
            return STATUS_SUCCESS;
        }
        KeStallExecutionProcessor((ULONG)(((LONG)BC250_DCN_WRITER_RETIRE_US - elapsed < 50)
                                              ? ((LONG)BC250_DCN_WRITER_RETIRE_US - elapsed)
                                              : 50));
    }
    return STATUS_IO_TIMEOUT;
}

BOOLEAN
PhoenixDcn314ConsumeVsync(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_DCN314_STATE *dcn;
    LONG curGen;
    LONG ackGen;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return FALSE;
    }
    if (InterlockedExchange(&Device->DcnVsyncAcked, 0L) == 0L) {
        return FALSE;
    }
    dcn = PhxDcnState(Device);
    if (dcn == NULL || !dcn->Admitted || dcn->HwAccessLost) {
        return FALSE;
    }
    curGen = InterlockedCompareExchange(&dcn->Generation, 0L, 0L);
    ackGen = InterlockedCompareExchange(&dcn->VsyncGen, 0L, 0L);
    return (curGen > 0L && ackGen == curGen) ? TRUE : FALSE;
}

/* ============================================================================
 * M6b Pillar 2A: eDP Backlight (DXGK_BRIGHTNESS_INTERFACE_2 & v1)
 * ========================================================================== */

static VOID
PhxDcnBrightnessRef(_In_ PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
}

static VOID
PhxDcnBrightnessDeref(_In_ PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
}

static NTSTATUS
PhxDcnValidateBrightnessContext(_In_opt_ PVOID Context,
                                _Outptr_ BC250_DEVICE **OutDevice,
                                _Outptr_ PHOENIX_KMD_STATE **OutKmd,
                                _Outptr_ PHOENIX_DCN314_STATE **OutDcn)
{
    BC250_DEVICE *device;
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;

    *OutDevice = NULL;
    *OutKmd = NULL;
    *OutDcn = NULL;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    device = (BC250_DEVICE *)Context;
    if (device == NULL || !AdapterOwnerIs(device->PhysicalDeviceObject)) {
        return STATUS_DEVICE_NOT_READY;
    }
    kmd = PhxDcnKmdState(device);
    dcn = PhxDcnState(device);
    if (kmd == NULL || dcn == NULL ||
        !dcn->Initialized || !dcn->Admitted || dcn->Unwound || dcn->HwAccessLost ||
        !device->DcnWriteEnabled) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (!dcn->BacklightSupported) {
        return STATUS_NOT_SUPPORTED;
    }

    *OutDevice = device;
    *OutKmd = kmd;
    *OutDcn = dcn;
    return STATUS_SUCCESS;
}

static NTSTATUS
PhxDcnBrightnessGetPossible(_In_ PVOID Context,
                            _In_ ULONG BufferSize,
                            _Out_ PUCHAR LevelCount,
                            _Out_writes_bytes_to_(BufferSize, *LevelCount) PUCHAR BrightnessLevels)
{
    BC250_DEVICE *device;
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    NTSTATUS status;
    ULONG i;

    if (LevelCount == NULL || BrightnessLevels == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    status = PhxDcnValidateBrightnessContext(Context, &device, &kmd, &dcn);
    if (!NT_SUCCESS(status)) {
        *LevelCount = 0u;
        return status;
    }
    if (BufferSize < 101u) {
        *LevelCount = 0u;
        return STATUS_BUFFER_TOO_SMALL;
    }
    for (i = 0u; i <= 100u; i++) {
        BrightnessLevels[i] = (UCHAR)i;
    }
    *LevelCount = 101u;
    return STATUS_SUCCESS;
}

static NTSTATUS
PhxDcnBrightnessSet(_In_ PVOID Context,
                    _In_ UCHAR Brightness)
{
    BC250_DEVICE *device;
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    NTSTATUS status;

    if (Brightness > 100u) {
        return STATUS_INVALID_PARAMETER;
    }
    status = PhxDcnValidateBrightnessContext(Context, &device, &kmd, &dcn);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ExAcquireFastMutex(&dcn->BacklightLock);
    if (!dcn->Admitted || dcn->Unwound || dcn->HwAccessLost || !device->DcnWriteEnabled) {
        status = STATUS_DEVICE_NOT_READY;
    } else if (dcn->MonitorPoweredOff) {
        dcn->SavedBrightness = Brightness;
        dcn->CurrentBrightness = Brightness;
        status = STATUS_SUCCESS;
    } else {
        status = PhxDcnSetBacklightLevelHw(kmd, dcn, Brightness, TRUE);
    }
    ExReleaseFastMutex(&dcn->BacklightLock);
    return status;
}

static NTSTATUS
PhxDcnBrightnessGet(_In_ PVOID Context,
                    _Out_ PUCHAR Brightness)
{
    BC250_DEVICE *device;
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    ULONG pwmCntl;
    ULONG periodCntl;
    NTSTATUS status;

    if (Brightness == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    status = PhxDcnValidateBrightnessContext(Context, &device, &kmd, &dcn);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ExAcquireFastMutex(&dcn->BacklightLock);
    if (!dcn->Admitted || dcn->Unwound || dcn->HwAccessLost || !device->DcnWriteEnabled) {
        ExReleaseFastMutex(&dcn->BacklightLock);
        return STATUS_DEVICE_NOT_READY;
    }
    if (!dcn->MonitorPoweredOff) {
        pwmCntl = 0u;
        periodCntl = 0u;
        if (NT_SUCCESS(PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL, &pwmCntl)) &&
            NT_SUCCESS(PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_PERIOD_CNTL, &periodCntl)) &&
            (periodCntl & BC250_PHX_DCN314_BL_PWM_PERIOD_MASK) != 0u) {
            dcn->CurrentBrightness = (UCHAR)Bc250PhxDcn314PwmDutyToLevel((uint32_t)pwmCntl, (uint32_t)periodCntl);
            dcn->SavedBrightness = dcn->CurrentBrightness;
        }
    }
    *Brightness = dcn->CurrentBrightness;
    ExReleaseFastMutex(&dcn->BacklightLock);
    return STATUS_SUCCESS;
}

static NTSTATUS
PhxDcnBrightnessGetCaps(_In_ PVOID Context,
                        _Out_ DXGK_BRIGHTNESS_CAPS *BrightnessCaps)
{
    BC250_DEVICE *device;
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    NTSTATUS status;

    if (BrightnessCaps == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    status = PhxDcnValidateBrightnessContext(Context, &device, &kmd, &dcn);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    RtlZeroMemory(BrightnessCaps, sizeof(*BrightnessCaps));
    BrightnessCaps->SmoothBrightness = 1u;
    return STATUS_SUCCESS;
}

static NTSTATUS
PhxDcnBrightnessSetState(_In_ PVOID Context,
                         _In_ DXGK_BRIGHTNESS_STATE *BrightnessState)
{
    BC250_DEVICE *device;
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    NTSTATUS status;

    if (BrightnessState == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    status = PhxDcnValidateBrightnessContext(Context, &device, &kmd, &dcn);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    ExAcquireFastMutex(&dcn->BacklightLock);
    if (!dcn->Admitted || dcn->Unwound || dcn->HwAccessLost || !device->DcnWriteEnabled) {
        ExReleaseFastMutex(&dcn->BacklightLock);
        return STATUS_DEVICE_NOT_READY;
    }
    dcn->SmoothBrightness = BrightnessState->SmoothBrightness ? TRUE : FALSE;
    ExReleaseFastMutex(&dcn->BacklightLock);
    return STATUS_SUCCESS;
}

static NTSTATUS
PhxDcnBrightnessSetOptimization(_In_ PVOID Context,
                                _In_ DXGK_BACKLIGHT_OPTIMIZATION_LEVEL OptimizationLevel)
{
    BC250_DEVICE *device;
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    NTSTATUS status;

    status = PhxDcnValidateBrightnessContext(Context, &device, &kmd, &dcn);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    ExAcquireFastMutex(&dcn->BacklightLock);
    if (!dcn->Admitted || dcn->Unwound || dcn->HwAccessLost || !device->DcnWriteEnabled) {
        ExReleaseFastMutex(&dcn->BacklightLock);
        return STATUS_DEVICE_NOT_READY;
    }
    dcn->BacklightOptimization = (ULONG)OptimizationLevel;
    ExReleaseFastMutex(&dcn->BacklightLock);
    return STATUS_SUCCESS;
}

static NTSTATUS
PhxDcnBrightnessGetReduction(_In_ PVOID Context,
                             _Out_ DXGK_BACKLIGHT_INFO *BacklightInfo)
{
    BC250_DEVICE *device;
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    UCHAR currentLevel;
    NTSTATUS status;
    ULONG i;

    if (BacklightInfo == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    status = PhxDcnValidateBrightnessContext(Context, &device, &kmd, &dcn);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    ExAcquireFastMutex(&dcn->BacklightLock);
    if (!dcn->Admitted || dcn->Unwound || dcn->HwAccessLost || !device->DcnWriteEnabled) {
        ExReleaseFastMutex(&dcn->BacklightLock);
        return STATUS_DEVICE_NOT_READY;
    }
    currentLevel = dcn->CurrentBrightness;
    ExReleaseFastMutex(&dcn->BacklightLock);

    RtlZeroMemory(BacklightInfo, sizeof(*BacklightInfo));
    BacklightInfo->BacklightUsersetting = (USHORT)currentLevel;
    BacklightInfo->BacklightEffective = (USHORT)currentLevel;
    for (i = 0u; i < 256u; i++) {
        USHORT val = (USHORT)(i * 257u);
        BacklightInfo->GammaRamp.Red[i] = val;
        BacklightInfo->GammaRamp.Green[i] = val;
        BacklightInfo->GammaRamp.Blue[i] = val;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
PhoenixDcn314QueryBrightnessInterface(_Inout_ BC250_DEVICE *Device,
                                      _Inout_ PQUERY_INTERFACE QueryInterface)
{
    PHOENIX_DCN314_STATE *dcn;

    if (Device == NULL || QueryInterface == NULL ||
        QueryInterface->InterfaceType == NULL || QueryInterface->Interface == NULL) {
        return STATUS_NOT_SUPPORTED;
    }
    if (!PhoenixDcn314IsActive(Device)) {
        return STATUS_NOT_SUPPORTED;
    }
    dcn = PhxDcnState(Device);
    if (dcn == NULL || !dcn->BacklightSupported) {
        return STATUS_NOT_SUPPORTED;
    }

    if (OpmGuidEqual(QueryInterface->InterfaceType, &GUID_DEVINTERFACE_BRIGHTNESS_2)) {
        DXGK_BRIGHTNESS_INTERFACE_2 *iface2;

        if (QueryInterface->Version != DXGK_BRIGHTNESS_INTERFACE_VERSION_2 ||
            QueryInterface->Size < sizeof(DXGK_BRIGHTNESS_INTERFACE_2)) {
            return STATUS_NOT_SUPPORTED;
        }
        iface2 = (DXGK_BRIGHTNESS_INTERFACE_2 *)QueryInterface->Interface;
        RtlZeroMemory(iface2, sizeof(*iface2));
        iface2->Size = sizeof(*iface2);
        iface2->Version = DXGK_BRIGHTNESS_INTERFACE_VERSION_2;
        iface2->Context = Device;
        iface2->InterfaceReference = PhxDcnBrightnessRef;
        iface2->InterfaceDereference = PhxDcnBrightnessDeref;
        iface2->GetPossibleBrightness = PhxDcnBrightnessGetPossible;
        iface2->SetBrightness = PhxDcnBrightnessSet;
        iface2->GetBrightness = PhxDcnBrightnessGet;
        iface2->GetBrightnessCaps = PhxDcnBrightnessGetCaps;
        iface2->SetBrightnessState = PhxDcnBrightnessSetState;
        iface2->SetBacklightOptimization = PhxDcnBrightnessSetOptimization;
        iface2->GetBacklightReduction = PhxDcnBrightnessGetReduction;
        iface2->InterfaceReference(iface2->Context);
        GuardLog("phx-dcn314: brightness v2 interface handed out (lvl=%u)", (ULONG)dcn->CurrentBrightness);
        return STATUS_SUCCESS;
    }

    if (OpmGuidEqual(QueryInterface->InterfaceType, &GUID_DEVINTERFACE_BRIGHTNESS)) {
        DXGK_BRIGHTNESS_INTERFACE *iface1;

        if (QueryInterface->Version != DXGK_BRIGHTNESS_INTERFACE_VERSION_1 ||
            QueryInterface->Size < sizeof(DXGK_BRIGHTNESS_INTERFACE)) {
            return STATUS_NOT_SUPPORTED;
        }
        iface1 = (DXGK_BRIGHTNESS_INTERFACE *)QueryInterface->Interface;
        RtlZeroMemory(iface1, sizeof(*iface1));
        iface1->Size = sizeof(*iface1);
        iface1->Version = DXGK_BRIGHTNESS_INTERFACE_VERSION_1;
        iface1->Context = Device;
        iface1->InterfaceReference = PhxDcnBrightnessRef;
        iface1->InterfaceDereference = PhxDcnBrightnessDeref;
        iface1->GetPossibleBrightness = PhxDcnBrightnessGetPossible;
        iface1->SetBrightness = PhxDcnBrightnessSet;
        iface1->GetBrightness = PhxDcnBrightnessGet;
        iface1->InterfaceReference(iface1->Context);
        GuardLog("phx-dcn314: brightness v1 interface handed out (lvl=%u)", (ULONG)dcn->CurrentBrightness);
        return STATUS_SUCCESS;
    }

    return STATUS_NOT_SUPPORTED;
}

/* ============================================================================
 * M6b Pillar 2B: Seamless 60 <-> 144 Hz Multi-Refresh Modeset (DML314 + OTG0)
 * ========================================================================== */

ULONG
PhoenixDcn314RefreshModeCount(_In_ const BC250_DEVICE *Device)
{
    const PHOENIX_DCN314_STATE *dcn;

    if (!PhoenixDcn314IsActive(Device)) {
        return 0u;
    }
    dcn = PhxDcnState(Device);
    return (dcn != NULL) ? dcn->RefreshModeCount : 0u;
}

NTSTATUS
PhoenixDcn314GetRefreshSignal(_In_ const BC250_DEVICE *Device,
                              ULONG Index,
                              _Out_ D3DKMDT_VIDEO_SIGNAL_INFO *Signal)
{
    const PHOENIX_DCN314_STATE *dcn;

    if (Signal != NULL) {
        RtlZeroMemory(Signal, sizeof(*Signal));
    }
    if (Device == NULL || Signal == NULL || !PhoenixDcn314IsActive(Device)) {
        return STATUS_DEVICE_NOT_READY;
    }
    dcn = PhxDcnState(Device);
    if (dcn == NULL || Index >= dcn->RefreshModeCount) {
        return STATUS_INVALID_PARAMETER;
    }
    PhxDcnFillRefreshSignal(&dcn->RefreshTimings[Index], Signal);
    return STATUS_SUCCESS;
}

BOOLEAN
PhoenixDcn314MatchRefreshSignal(_In_ const BC250_DEVICE *Device,
                                _In_ const D3DKMDT_VIDEO_SIGNAL_INFO *Signal)
{
    const PHOENIX_DCN314_STATE *dcn;
    D3DKMDT_VIDEO_SIGNAL_INFO cand;
    ULONG i;

    if (Device == NULL || Signal == NULL || !PhoenixDcn314IsActive(Device)) {
        return FALSE;
    }
    dcn = PhxDcnState(Device);
    if (dcn == NULL || dcn->RefreshModeCount == 0u) {
        return FALSE;
    }
    for (i = 0u; i < dcn->RefreshModeCount; i++) {
        PhxDcnFillRefreshSignal(&dcn->RefreshTimings[i], &cand);
        if (PhxDcnSignalsMatch(Signal, &cand)) {
            return TRUE;
        }
    }
    return FALSE;
}

NTSTATUS
PhoenixDcn314CommitRefreshMode(_Inout_ BC250_DEVICE *Device,
                               _In_ const D3DKMDT_VIDEO_SIGNAL_INFO *TargetSignal)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    const PHOENIX_DCN314_REFRESH_MODE *mode;
    D3DKMDT_VIDEO_SIGNAL_INFO cand;
    ULONG matchIdx;
    ULONG i;
    uint32_t vTotalReg;
    uint32_t vBlankReg;
    uint32_t vSyncReg;
    NagiPhxDmlModeIn dmlIn;
    NagiPhxDmlModeOut dmlOut;
    size_t wsSize;
    void *ws;
    XSTATE_SAVE xsave;
    NTSTATUS status;
    int dmlRc;

    if (Device == NULL || TargetSignal == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (!PhoenixDcn314IsActive(Device)) {
        return STATUS_DEVICE_NOT_READY;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || dcn->RefreshModeCount == 0u) {
        return STATUS_DEVICE_NOT_READY;
    }

    matchIdx = PHOENIX_DCN314_MAX_REFRESH_MODES;
    for (i = 0u; i < dcn->RefreshModeCount; i++) {
        PhxDcnFillRefreshSignal(&dcn->RefreshTimings[i], &cand);
        if (PhxDcnSignalsMatch(TargetSignal, &cand)) {
            matchIdx = i;
            break;
        }
    }
    if (matchIdx >= dcn->RefreshModeCount) {
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }

    mode = &dcn->RefreshTimings[matchIdx];
    if (matchIdx == dcn->ActiveRefreshIndex &&
        Device->InheritedSignal.TotalSize.cy == mode->VTotal) {
        return STATUS_SUCCESS;
    }

    vTotalReg = 0u;
    vBlankReg = 0u;
    vSyncReg = 0u;
    if (!Bc250PhxDcn314EncodeOtgVTiming(
            (uint32_t)mode->VActive,
            (uint32_t)mode->VTotal,
            (uint32_t)mode->VSyncOffset,
            (uint32_t)mode->VSyncWidth,
            &vTotalReg,
            &vBlankReg,
            &vSyncReg)) {
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }

    /* Validate target mode with MIT DML314 under KeSaveExtendedProcessorState. */
    RtlZeroMemory(&dmlIn, sizeof(dmlIn));
    RtlZeroMemory(&dmlOut, sizeof(dmlOut));
    dmlIn.h_active = (uint32_t)mode->HActive;
    dmlIn.v_active = (uint32_t)mode->VActive;
    dmlIn.h_total = (uint32_t)mode->HTotal;
    dmlIn.v_total = (uint32_t)mode->VTotal;
    dmlIn.h_blank_end = (mode->HBlank >= mode->HSyncOffset && mode->HSyncOffset > 0u)
                            ? (uint32_t)(mode->HBlank - mode->HSyncOffset)
                            : 0u;
    dmlIn.h_blank_start = dmlIn.h_blank_end + dmlIn.h_active;
    dmlIn.v_blank_end = (uint32_t)((vBlankReg & BC250_PHX_DCN314_OTG_V_BLANK_END_MASK) >>
                                   BC250_PHX_DCN314_OTG_V_BLANK_END_SHIFT);
    dmlIn.v_blank_start = (uint32_t)((vBlankReg & BC250_PHX_DCN314_OTG_V_BLANK_START_MASK) >>
                                     BC250_PHX_DCN314_OTG_V_BLANK_START_SHIFT);
    dmlIn.h_sync_width = (uint32_t)mode->HSyncWidth;
    dmlIn.v_sync_width = (uint32_t)mode->VSyncWidth;
    dmlIn.pixel_clock_khz = (uint32_t)mode->PixelClockKhz;
    dmlIn.pitch_pixels = (dcn->GopPitchBytes != 0u) ? (uint32_t)(dcn->GopPitchBytes / 4u) : dmlIn.h_active;
    dmlIn.bpp = 32u;
    dmlIn.rotation_deg = 0u;
    dmlIn.dram_channels = 4u;
    dmlIn.dram_width_bits = 32u;

    wsSize = nagi_phx_dml314_workspace_size();
    if (wsSize == 0u) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    ws = ExAllocatePool2(POOL_FLAG_NON_PAGED, wsSize, PHOENIX_KMD_TAG);
    if (ws == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(&xsave, sizeof(xsave));
    status = KeSaveExtendedProcessorState(XSTATE_MASK_LEGACY_SSE, &xsave);
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(ws, PHOENIX_KMD_TAG);
        GuardLog("phx-dcn314: refresh modeset refused: KeSaveExtendedProcessorState 0x%08X (0 MMIO)",
                 (ULONG)status);
        return status;
    }
    dmlRc = nagi_phx_dml314_validate_mode(ws, wsSize, &dmlIn, &dmlOut);
    KeRestoreExtendedProcessorState(&xsave);
    ExFreePoolWithTag(ws, PHOENIX_KMD_TAG);

    if (dmlRc != 0 || dmlOut.supported == 0u) {
        GuardLog("phx-dcn314: dml314 REFUSED vtotal=%u rc=%d sup=%u lvl=%u disp=%u dcf=%u dpp=%u margin=%u",
                 mode->VTotal, dmlRc, dmlOut.supported, dmlOut.voltage_level,
                 dmlOut.dispclk_khz, dmlOut.dcfclk_khz, dmlOut.dppclk_khz, dmlOut.vactive_margin_us);
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }

    status = PhxDcnProgramOtgVTiming(Device, kmd, dcn,
                                     (ULONG)vTotalReg,
                                     (ULONG)vTotalReg,
                                     (ULONG)vTotalReg,
                                     (ULONG)vBlankReg,
                                     (ULONG)vSyncReg,
                                     FALSE);
    if (!NT_SUCCESS(status)) {
        GuardLog("phx-dcn314: refresh modeset OTG0 write failed vtotal=%u status=0x%08X",
                 mode->VTotal, (ULONG)status);
        return status;
    }

    dcn->ActiveRefreshIndex = matchIdx;
    dcn->SavedRefreshIndex = matchIdx;
    dcn->OtgTimingModified = ((ULONG)vTotalReg != dcn->GopOtgVTotal ||
                              (ULONG)vTotalReg != dcn->GopOtgVTotalMin ||
                              (ULONG)vTotalReg != dcn->GopOtgVTotalMax ||
                              (ULONG)vBlankReg != dcn->GopOtgVBlankStartEnd ||
                              (ULONG)vSyncReg != dcn->GopOtgVSyncA) ? TRUE : FALSE;
    PhxDcnFillRefreshSignal(mode, &Device->InheritedSignal);

    GuardLog("phx-dcn314: refresh modeset OK idx=%u vtotal=%u dml(lvl=%u disp=%u dcf=%u dpp=%u margin=%u us)",
             matchIdx, mode->VTotal, dmlOut.voltage_level,
             dmlOut.dispclk_khz, dmlOut.dcfclk_khz, dmlOut.dppclk_khz, dmlOut.vactive_margin_us);
    return STATUS_SUCCESS;
}

/* ============================================================================
 * M6b Pillar 2C: Power Lifecycle (Monitor DPMS D3/D0; Adapter D3 Honesty)
 * ========================================================================== */

NTSTATUS
PhoenixDcn314SetPowerState(_Inout_ BC250_DEVICE *Device,
                           ULONG DeviceUid,
                           DEVICE_POWER_STATE DevicePowerState,
                           POWER_ACTION ActionType)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;

    if (Device == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || !dcn->Initialized || !dcn->Admitted ||
        dcn->Unwound || !Device->DcnWriteEnabled) {
        return (DeviceUid == DISPLAY_ADAPTER_HW_ID && DevicePowerState != PowerDeviceD0)
                   ? STATUS_DEVICE_BUSY
                   : STATUS_SUCCESS;
    }

    /* Monitor child power state (DPMS / Modern Standby display off/on). */
    if (DeviceUid == BC250_CHILD_UID) {
        if (DevicePowerState != PowerDeviceD0) {
            BOOLEAN blLocked = (KeGetCurrentIrql() <= APC_LEVEL) ? TRUE : FALSE;
            UCHAR savedBl;

            WddmCommitBlankClear(Device);
            if (!dcn->MonitorPoweredOff) {
                BOOLEAN wasVsyncArmed =
                    (InterlockedCompareExchange(&dcn->VsyncArmed, 0L, 0L) != 0L) ? TRUE : FALSE;
                dcn->MonitorSavedVsyncArmed = wasVsyncArmed;
            }
            if (!dcn->HwAccessLost) {
                if (NT_SUCCESS(PhxDcnProgramDpg(kmd, dcn, TRUE, NULL))) {
                    Device->DcnBlanked = TRUE;
                }
                if (KeGetCurrentIrql() <= DISPATCH_LEVEL &&
                    Device->Dxgk.DxgkCbSynchronizeExecution != NULL) {
                    (void)PhoenixDcn314VsyncEnable(Device, FALSE);
                } else {
                    (void)PhxDcnDisableVsyncDirect(Device, kmd, dcn);
                }
            }

            if (blLocked) {
                ExAcquireFastMutex(&dcn->BacklightLock);
            }
            if (!dcn->MonitorPoweredOff) {
                dcn->SavedBrightness = dcn->CurrentBrightness;
            }
            dcn->MonitorPoweredOff = TRUE;
            if (dcn->Admitted && !dcn->Unwound && !dcn->HwAccessLost &&
                Device->DcnWriteEnabled && dcn->BacklightSupported) {
                /* Write hardware duty 0 WITHOUT overwriting logical CurrentBrightness/SavedBrightness. */
                (void)PhxDcnSetBacklightLevelHw(kmd, dcn, 0u, FALSE);
            }
            savedBl = dcn->SavedBrightness;
            if (blLocked) {
                ExReleaseFastMutex(&dcn->BacklightLock);
            }

            GuardLog("phx-dcn314: monitor D%u (action=%u) blanked+bl=0 saved_bl=%u saved_vsync=%u",
                     (ULONG)DevicePowerState, (ULONG)ActionType,
                     (ULONG)savedBl, dcn->MonitorSavedVsyncArmed ? 1u : 0u);
            return STATUS_SUCCESS;
        }

        /* Monitor D0 resume. */
        {
            BOOLEAN blLocked = (KeGetCurrentIrql() <= APC_LEVEL) ? TRUE : FALSE;
            UCHAR restoreBl;
            BOOLEAN unblanked = FALSE;
            BOOLEAN restoredVsync = FALSE;

            if (blLocked) {
                ExAcquireFastMutex(&dcn->BacklightLock);
            }
            dcn->MonitorPoweredOff = FALSE;
            restoreBl = dcn->CurrentBrightness;
            if (dcn->Admitted && !dcn->Unwound && !dcn->HwAccessLost &&
                Device->DcnWriteEnabled && dcn->BacklightSupported) {
                (void)PhxDcnSetBacklightLevelHw(kmd, dcn, restoreBl, FALSE);
            }
            if (blLocked) {
                ExReleaseFastMutex(&dcn->BacklightLock);
            }

            if (!dcn->HwAccessLost) {
                if (Device->SourceVisible &&
                    InterlockedCompareExchange(&Device->StartVisibilityPending, 0L, 0L) == 0L) {
                    if (NT_SUCCESS(PhxDcnProgramDpg(kmd, dcn, FALSE, NULL))) {
                        Device->DcnBlanked = FALSE;
                        unblanked = TRUE;
                    }
                }
                if (dcn->MonitorSavedVsyncArmed) {
                    dcn->MonitorSavedVsyncArmed = FALSE;
                    if (NT_SUCCESS(PhoenixDcn314VsyncEnable(Device, TRUE))) {
                        restoredVsync = TRUE;
                    }
                }
            } else {
                dcn->MonitorSavedVsyncArmed = FALSE;
            }

            GuardLog("phx-dcn314: monitor D0 (action=%u) unblank=%u bl=%u vsync=%u",
                     (ULONG)ActionType, unblanked ? 1u : 0u,
                     (ULONG)restoreBl, restoredVsync ? 1u : 0u);
            return STATUS_SUCCESS;
        }
    }

    /* Adapter D3 suspend/resume is not supported until full GFX/SDMA/MES/PSP D3/D0 lands. */
    if (DeviceUid == DISPLAY_ADAPTER_HW_ID) {
        return (DevicePowerState == PowerDeviceD0) ? STATUS_SUCCESS : STATUS_DEVICE_BUSY;
    }

    return STATUS_NOT_SUPPORTED;
}

#endif /* defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD) */
