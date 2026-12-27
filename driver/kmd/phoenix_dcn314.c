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

typedef struct NagiPhxDmlRqDlgTtu {
    uint32_t plane1_base_address;
    uint32_t drq_expansion_mode;
    uint32_t prq_expansion_mode;
    uint32_t mrq_expansion_mode;
    uint32_t crq_expansion_mode;
    uint32_t rq_l_chunk_size;
    uint32_t rq_l_min_chunk_size;
    uint32_t rq_l_meta_chunk_size;
    uint32_t rq_l_min_meta_chunk_size;
    uint32_t rq_l_dpte_group_size;
    uint32_t rq_l_mpte_group_size;
    uint32_t rq_l_swath_height;
    uint32_t rq_l_pte_row_height_linear;
    uint32_t rq_c_chunk_size;
    uint32_t rq_c_min_chunk_size;
    uint32_t rq_c_meta_chunk_size;
    uint32_t rq_c_min_meta_chunk_size;
    uint32_t rq_c_dpte_group_size;
    uint32_t rq_c_swath_height;
    uint32_t rq_c_pte_row_height_linear;
    uint32_t refcyc_h_blank_end;
    uint32_t dlg_vblank_end;
    uint32_t min_dst_y_next_start;
    uint32_t refcyc_per_htotal;
    uint32_t refcyc_x_after_scaler;
    uint32_t dst_y_after_scaler;
    uint32_t ref_freq_to_pix_freq;
    uint32_t dst_y_prefetch;
    uint32_t vratio_prefetch;
    uint32_t vratio_prefetch_c;
    uint32_t dst_y_per_vm_vblank;
    uint32_t dst_y_per_row_vblank;
    uint32_t refcyc_per_pte_group_vblank_l;
    uint32_t refcyc_per_pte_group_vblank_c;
    uint32_t refcyc_per_meta_chunk_vblank_l;
    uint32_t refcyc_per_meta_chunk_vblank_c;
    uint32_t dst_y_per_vm_flip;
    uint32_t dst_y_per_row_flip;
    uint32_t refcyc_per_pte_group_flip_l;
    uint32_t refcyc_per_meta_chunk_flip_l;
    uint32_t dst_y_per_pte_row_nom_l;
    uint32_t refcyc_per_pte_group_nom_l;
    uint32_t dst_y_per_pte_row_nom_c;
    uint32_t refcyc_per_pte_group_nom_c;
    uint32_t dst_y_per_meta_row_nom_l;
    uint32_t refcyc_per_meta_chunk_nom_l;
    uint32_t dst_y_per_meta_row_nom_c;
    uint32_t refcyc_per_meta_chunk_nom_c;
    uint32_t refcyc_per_line_delivery_pre_l;
    uint32_t refcyc_per_line_delivery_pre_c;
    uint32_t refcyc_per_line_delivery_l;
    uint32_t refcyc_per_line_delivery_c;
    uint32_t refcyc_per_vm_dmdata;
    uint32_t vready_at_or_after_vsync;
    uint32_t qos_level_low_wm;
    uint32_t qos_level_high_wm;
    uint32_t min_ttu_vblank;
    uint32_t qos_level_flip;
    uint32_t refcyc_per_req_delivery_l;
    uint32_t refcyc_per_req_delivery_pre_l;
    uint32_t qos_level_fixed_l;
    uint32_t qos_ramp_disable_l;
    uint32_t refcyc_per_req_delivery_c;
    uint32_t refcyc_per_req_delivery_pre_c;
    uint32_t qos_level_fixed_c;
    uint32_t qos_ramp_disable_c;
    uint32_t refcyc_per_req_delivery_cur0;
    uint32_t refcyc_per_req_delivery_pre_cur0;
    uint32_t qos_level_fixed_cur0;
    uint32_t qos_ramp_disable_cur0;
    uint32_t refcyc_per_req_delivery_pre_cur1;
} NagiPhxDmlRqDlgTtu;

int nagi_phx_dmub_calc_window(const void *fw_blob, uint32_t fw_bytes, NagiPhxDmubWindowInfo *out_info);
NagiPhxDmubState nagi_phx_dmub_classify_hw_state(uint32_t dmub_cntl, uint32_t dmub_scratch0);
size_t nagi_phx_dml314_workspace_size(void);
int nagi_phx_dml314_validate_mode(void *workspace, size_t workspace_bytes,
                                  const NagiPhxDmlModeIn *in_mode,
                                  NagiPhxDmlModeOut *out_result);
int nagi_phx_dml314_calc_rq_dlg_ttu(void *workspace, size_t workspace_bytes,
                                    const NagiPhxDmlModeIn *in_mode,
                                    uint32_t dchub_refclk_khz,
                                    NagiPhxDmlModeOut *out_mode,
                                    NagiPhxDmlRqDlgTtu *out_regs);
#endif

#define PHX_DCN_LOCK_STALL_MAX_US    10u
#define PHX_DCN_PASSIVE_LOCK_MAX_US  2000u    /* 2 ms bounded keepout wait at PASSIVE */
#define PHX_DCN_OTG_SAFE_WAIT_MAX_US 50000u   /* 50 ms bounded beam-window wait (covers 1+ frame at >=24 Hz) */
#define PHX_DCN_WRITER_BRIDGE_MAX_US 500u     /* 0.5 ms DIRQL writer-bridge MMIO overrun guard for Phoenix APU */
#define PHX_DCN_DSCL_PWR_POLL_MAX_US 100u     /* 100 us LUT RAM power-on poll */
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
PhxDcnComputePixelHzFromTiming(_In_ const PHOENIX_DCN314_STATE *Dcn,
                               _In_ const BC250_PHX_DCN314_OTG_TIMING *Otg,
                               _Out_opt_ BOOLEAN *OutUsedDto)
{
    ULONGLONG totalPixels;
    ULONGLONG pixelHz;
    uint64_t dtoHz;
    BOOLEAN usedDto;

    usedDto = FALSE;
    pixelHz = 0ULL;
    dtoHz = 0ULL;
    totalPixels = (ULONGLONG)Otg->HTotal * (ULONGLONG)Otg->VTotal;

    if (Bc250PhxDcn314DecodeDpDtoPixelHz((uint32_t)Dcn->ClockPixelRateCntl,
                                         (uint32_t)Dcn->ClockDpDtoPhase,
                                         (uint32_t)Dcn->ClockDpDtoModulo,
                                         (uint32_t)Dcn->DprefclkKhz,
                                         &dtoHz) &&
        dtoHz >= PHX_DCN_MIN_PIXEL_HZ && dtoHz <= PHX_DCN_MAX_PIXEL_HZ) {
        pixelHz = (ULONGLONG)dtoHz;
        usedDto = TRUE;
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

static ULONGLONG
PhxDcnComputeBasePixelHz(_In_ const PHOENIX_DCN314_STATE *Dcn,
                         _Out_opt_ BOOLEAN *OutUsedDto)
{
    return PhxDcnComputePixelHzFromTiming(Dcn, &Dcn->OtgTiming, OutUsedDto);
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
    ULONGLONG rawPixelHz;
    ULONGLONG basePixelHz;
    ULONG basePixelKhz;
    BOOLEAN usedDto;
    BOOLEAN edidAnchored;
    PHOENIX_DCN314_REFRESH_MODE *m0;
    BC250_EDID_INFO *edidInfo;
    BOOLEAN edidParsed;
    ULONG i;
    ULONG j;

    Dcn->RefreshModeCount = 0u;
    Dcn->ActiveRefreshIndex = 0u;
    Dcn->SavedRefreshIndex = 0u;
    Dcn->BasePixelHz = 0ULL;
    Dcn->BasePixelUsedDto = FALSE;
    Dcn->BasePixelFromEdid = FALSE;
    RtlZeroMemory(Dcn->RefreshTimings, sizeof(Dcn->RefreshTimings));

    if (Dcn->OtgTiming.HActive == 0u || Dcn->OtgTiming.VActive == 0u ||
        Dcn->OtgTiming.HTotal == 0u || Dcn->OtgTiming.VTotal == 0u) {
        return;
    }

    usedDto = FALSE;
    rawPixelHz = PhxDcnComputeBasePixelHz(Dcn, &usedDto);
    basePixelHz = rawPixelHz;
    edidAnchored = FALSE;
    edidInfo = NULL;
    edidParsed = FALSE;

    if (Dcn->EdidValid && Dcn->EdidBytes >= BC250_EDID_BLOCK) {
        edidInfo = (BC250_EDID_INFO *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*edidInfo), PHOENIX_KMD_TAG);
        if (edidInfo != NULL) {
            Bc250EdidParse(Dcn->Edid, Dcn->EdidBytes, edidInfo);
            if (edidInfo->Reason == BC250_EDID_OK || edidInfo->Reason == BC250_EDID_EXTENSION_DROPPED) {
                edidParsed = TRUE;
                /* If the live OTG0 timing matches an EDID target's (HActive, VActive, HTotal, VTotal),
                 * anchor basePixelHz to the canonical EDID clock (absorbs Stock AMD SSC downspread,
                 * rounding, and DTBCLK/divider differences cleanly while refusing mismatched modes). */
                for (i = 0u; i < edidInfo->TargetCount; i++) {
                    const BC250_TARGET_TIMING *t = &edidInfo->Targets[i];
                    uint64_t resolvedHz = 0ULL;
                    if (Bc250PhxDcn314ResolveEdidBasePixelHz(
                            &Dcn->OtgTiming,
                            (uint64_t)rawPixelHz,
                            usedDto ? 1 : 0,
                            (uint32_t)t->HActive,
                            (uint32_t)t->VActive,
                            (uint32_t)(t->HActive + t->HBlank),
                            (uint32_t)(t->VActive + t->VBlank),
                            (uint32_t)t->PixelClockKhz,
                            &resolvedHz)) {
                        basePixelHz = (ULONGLONG)resolvedHz;
                        edidAnchored = TRUE;
                        break;
                    }
                }
            }
        }
    }

    basePixelKhz = (ULONG)((basePixelHz + 500ULL) / 1000ULL);
    Dcn->BasePixelHz = basePixelHz;
    Dcn->BasePixelUsedDto = usedDto;
    Dcn->BasePixelFromEdid = edidAnchored;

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

    if (edidParsed && edidInfo != NULL) {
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
                if ((ULONG)t->HActive == Dcn->OtgTiming.HActive &&
                    (ULONG)t->VActive == Dcn->OtgTiming.VActive) {
                    GuardLog("phx-dcn314: refresh candidate skipped %ux%u total=%ux%u pclk=%lu kHz (base=%u kHz raw=%llu Hz)",
                             (ULONG)t->HActive, (ULONG)t->VActive, hTotal, vTotal,
                             t->PixelClockKhz, basePixelKhz, rawPixelHz);
                }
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

    if (edidInfo != NULL) {
        ExFreePoolWithTag(edidInfo, PHOENIX_KMD_TAG);
    }
}

/* Observe the live timing only after admission. The two OTG samples bracket
 * the reads. A matching pair does not make the sample atomic. In particular,
 * DRAM_STATE_CNTL reports the force controls, not a live P-state grant.
 * The debug selector is shared and selecting its source would require a write. */
static void
PhxDcnLogScanState(_In_ const PHOENIX_KMD_STATE *Kmd,
                   _In_ const PHOENIX_DCN314_STATE *Dcn,
                   _In_ const char *Phase,
                   ULONG ExpectedH,
                   ULONG ExpectedV,
                   BOOLEAN TimingOnly)
{
    ULONG h, v, hEnd, vEnd, hubp, blank0, blank1, ttu, timer;
    ULONG dram = 0, hostvm = 0, ctrl = 0, dcf = 0, comp = 0;
    ULONG dentist = 0, dtoPhase = 0, dtoModulo = 0, gate1 = 0, gate2 = 0;
    ULONG wm[4] = {0}, det[4] = {0};
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || Kmd == NULL || Dcn == NULL ||
        !Dcn->Initialized || !Dcn->Admitted || Dcn->HwAccessLost || Dcn->Unwound ||
        Dcn->MonitorPoweredOff || ExpectedH == 0u || ExpectedV == 0u) {
        return;
    }

    /* Discard the whole sample on the first failed read. Never report a
     * default zero as a measurement or retry a device that returns all ones. */
#define PHX_SCAN_READ(Segment, Reg, Word) do {                                                 \
        status = PhxDcnReadSeg##Segment(Kmd, Dcn, BC250_PHX_DCN314_##Reg, &(Word));            \
        if (!NT_SUCCESS(status) || (Word) == 0xFFFFFFFFu) {                                    \
            GuardLog("phx-dcn314: scan %s skip %s status=0x%08X ones=%u", Phase, #Reg,         \
                     (ULONG)status, NT_SUCCESS(status) ? 1u : 0u);                             \
            return;                                                                            \
        }                                                                                      \
    } while (0)

    PHX_SCAN_READ(2, OTG0_H_TOTAL, h);
    PHX_SCAN_READ(2, OTG0_V_TOTAL, v);
    h = (h & BC250_PHX_DCN314_OTG_H_TOTAL_MASK) + 1u;
    v = (v & BC250_PHX_DCN314_OTG_V_TOTAL_MASK) + 1u;
    if (h != ExpectedH || v != ExpectedV) {
        GuardLog("phx-dcn314: scan %s skip total=%ux%u expected=%ux%u", Phase, h, v, ExpectedH, ExpectedV);
        return;
    }

    PHX_SCAN_READ(2, HUBP0_DCHUBP_CNTL, hubp);
    PHX_SCAN_READ(2, HUBPREQ0_BLANK_OFFSET_0, blank0);
    PHX_SCAN_READ(2, HUBPREQ0_BLANK_OFFSET_1, blank1);
    PHX_SCAN_READ(2, HUBPREQ0_DCN_GLOBAL_TTU_CNTL, ttu);
    PHX_SCAN_READ(2, DCHUBBUB_GLOBAL_TIMER_CNTL, timer);
    if (!TimingOnly) {
        PHX_SCAN_READ(2, DCHUBBUB_ARB_DRAM_STATE_CNTL, dram);
        PHX_SCAN_READ(2, DCHUBBUB_ARB_HOSTVM_CNTL, hostvm);
        PHX_SCAN_READ(2, DCHUBBUB_CTRL_STATUS, ctrl);
        PHX_SCAN_READ(2, DCFCLK_CNTL, dcf);
        PHX_SCAN_READ(2, DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_A, wm[0]);
        PHX_SCAN_READ(2, DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_B, wm[1]);
        PHX_SCAN_READ(2, DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_C, wm[2]);
        PHX_SCAN_READ(2, DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_D, wm[3]);
        PHX_SCAN_READ(2, DCHUBBUB_DET0_CTRL, det[0]);
        PHX_SCAN_READ(2, DCHUBBUB_DET1_CTRL, det[1]);
        PHX_SCAN_READ(2, DCHUBBUB_DET2_CTRL, det[2]);
        PHX_SCAN_READ(2, DCHUBBUB_DET3_CTRL, det[3]);
        PHX_SCAN_READ(2, DCHUBBUB_COMPBUF_CTRL, comp);
        PHX_SCAN_READ(1, DENTIST_DISPCLK_CNTL, dentist);
        PHX_SCAN_READ(1, DP_DTO0_PHASE, dtoPhase);
        PHX_SCAN_READ(1, DP_DTO0_MODULO, dtoModulo);
        PHX_SCAN_READ(1, DCCG_GATE_DISABLE_CNTL, gate1);
        PHX_SCAN_READ(1, DCCG_GATE_DISABLE_CNTL2, gate2);
    }
    PHX_SCAN_READ(2, OTG0_H_TOTAL, hEnd);
    PHX_SCAN_READ(2, OTG0_V_TOTAL, vEnd);
#undef PHX_SCAN_READ
    hEnd = (hEnd & BC250_PHX_DCN314_OTG_H_TOTAL_MASK) + 1u;
    vEnd = (vEnd & BC250_PHX_DCN314_OTG_V_TOTAL_MASK) + 1u;
    if (hEnd != h || vEnd != v) {
        GuardLog("phx-dcn314: scan %s skip total=%ux%u end=%ux%u", Phase, h, v, hEnd, vEnd);
        return;
    }

    GuardLog("phx-dcn314: scan %s timing total=%ux%u hubp=%08X blank=%08X/%08X ttu=%08X timer=%08X",
             Phase, h, v, hubp, blank0, blank1, ttu, timer);
    if (!TimingOnly) {
        GuardLog("phx-dcn314: scan %s hub dram=%08X hostvm=%08X ctrl=%08X dcf=%08X", Phase, dram, hostvm, ctrl, dcf);
        GuardLog("phx-dcn314: scan %s wm abcd=%08X/%08X/%08X/%08X", Phase, wm[0], wm[1], wm[2], wm[3]);
        GuardLog("phx-dcn314: scan %s buf det=%08X/%08X/%08X/%08X comp=%08X",
                 Phase, det[0], det[1], det[2], det[3], comp);
        GuardLog("phx-dcn314: scan %s clk dentist=%08X dto=%08X/%08X gates=%08X/%08X",
                 Phase, dentist, dtoPhase, dtoModulo, gate1, gate2);
    }
}

static void
PhxDcnLogAdmission(_In_ const PHOENIX_KMD_STATE *Kmd,
                   _In_ const PHOENIX_DCN314_STATE *Dcn)
{
    GuardLog("phx-dcn314: ADMITTED gop=0x%llX pitch=%u %ux%u total=%ux%u gen=1",
             Dcn->GopPrimaryAddr, Dcn->GopPitchBytes, Dcn->GopWidth, Dcn->GopHeight,
             Dcn->OtgTiming.HTotal, Dcn->OtgTiming.VTotal);
    PhxDcnLogScanState(Kmd, Dcn, "start", Dcn->OtgTiming.HTotal, Dcn->OtgTiming.VTotal, FALSE);
}

/* The DCN 3.1 panel controller uses DMUB. Do not force PANEL_BLON or
 * its override from a PWM sample. Record both sequencer indications. */
static void
PhxDcnLogPanelState(_In_ const PHOENIX_KMD_STATE *Kmd,
                    _In_ const PHOENIX_DCN314_STATE *Dcn)
{
    ULONG ctrl = 0u;
    ULONG state = 0u;
    NTSTATUS status;

    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_PANEL_PWRSEQ_CNTL, &ctrl);
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_PANEL_PWRSEQ_STATE, &state);
    }
    if (!NT_SUCCESS(status)) {
        GuardLog("phx-dcn314: panel state unavailable 0x%08X", (ULONG)status);
        return;
    }
    GuardLog("phx-dcn314: panel ctrl=%08X state=%08X blon=%u override=%u seq_blon=%u done=%u",
             ctrl, state, (ctrl & BC250_PHX_DCN314_PANEL_BLON_MASK) != 0u ? 1u : 0u,
             (ctrl & BC250_PHX_DCN314_PANEL_BLON_OVERRIDE_MASK) != 0u ? 1u : 0u,
             (state & BC250_PHX_DCN314_PANEL_PWRSEQ_BLON_MASK) != 0u ? 1u : 0u,
             (state & BC250_PHX_DCN314_PANEL_PWRSEQ_DONE_MASK) != 0u ? 1u : 0u);
}

static void
PhxDcnCapturePanelState(_In_ const PHOENIX_KMD_STATE *Kmd,
                        _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    ULONG dmubCntl;
    ULONG dmubScratch0;
    ULONG blPwmCntl;
    ULONG blPwmCntl2;
    ULONG blPwmPeriod;
    NTSTATUS blStatus;

    /* Read & classify DMUB state and PWRSEQ0 eDP backlight PWM telemetry. */
    dmubCntl = 0u;
    dmubScratch0 = 0u;
    blPwmCntl = 0u;
    blPwmCntl2 = 0u;
    blPwmPeriod = 0u;
    (void)PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_DMCUB_CNTL, &dmubCntl);
    (void)PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_DMCUB_SCRATCH0, &dmubScratch0);
    blStatus = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL, &blPwmCntl);
    if (NT_SUCCESS(blStatus)) {
        blStatus = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL2, &blPwmCntl2);
    }
    if (NT_SUCCESS(blStatus)) {
        blStatus = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_PERIOD_CNTL, &blPwmPeriod);
    }
    if (!NT_SUCCESS(blStatus)) {
        GuardLog("phx-dcn314: incomplete PWM snapshot 0x%08X", (ULONG)blStatus);
    }
    PhxDcnLogPanelState(Kmd, Dcn);

    Dcn->DmubCntl = dmubCntl;
    Dcn->DmubScratch0 = dmubScratch0;
    Dcn->DmubState = (ULONG)nagi_phx_dmub_classify_hw_state((uint32_t)dmubCntl, (uint32_t)dmubScratch0);
    Dcn->GopBlPwmCntl = blPwmCntl;
    Dcn->GopBlPwmCntl2 = blPwmCntl2;
    Dcn->GopBlPwmPeriodCntl = blPwmPeriod;
    Dcn->BacklightSupported =
        (NT_SUCCESS(blStatus) && ((blPwmCntl & BC250_PHX_DCN314_BL_PWM_EN_MASK) != 0u) &&
         ((blPwmPeriod & BC250_PHX_DCN314_BL_PWM_PERIOD_MASK) != 0u)) ? TRUE : FALSE;
    Dcn->CurrentBrightness = Dcn->BacklightSupported
                                 ? (UCHAR)Bc250PhxDcn314PwmDutyToLevel((uint32_t)blPwmCntl, (uint32_t)blPwmPeriod)
                                 : 100u;
    Dcn->SavedBrightness = Dcn->CurrentBrightness;
    Dcn->BacklightModified = FALSE;
    Dcn->BacklightRestorePending = FALSE;
    Dcn->BacklightReadbackStale = FALSE;
    Dcn->SmoothBrightness = FALSE;
    Dcn->BacklightOptimization = (ULONG)DxgkBacklightOptimizationDisable;

    GuardLog("phx-dcn314: dmub cntl=0x%08X scratch0=0x%08X state=%u; bl pwm=0x%08X cntl2=0x%08X period=0x%08X sup=%u lvl=%u",
             dmubCntl, dmubScratch0, Dcn->DmubState,
             blPwmCntl, blPwmCntl2, blPwmPeriod,
             Dcn->BacklightSupported ? 1u : 0u, (ULONG)Dcn->CurrentBrightness);
}

/* A short off/on interval can leave the preceding duty update pending.
 * Share one stall budget with the new update. Never take another lock. */
static NTSTATUS
PhxDcnWaitBacklightUpdate(_In_ const PHOENIX_KMD_STATE *Kmd,
                          _In_ const PHOENIX_DCN314_STATE *Dcn,
                          _Inout_ ULONG *Waited,
                          _Out_ ULONG *LockReg)
{
    for (;;) {
        NTSTATUS status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_GRP1_REG_LOCK, LockReg);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        if ((*LockReg & BC250_PHX_DCN314_BL_PWM_GRP1_REG_LOCK_MASK) != 0u) {
            return STATUS_DEVICE_BUSY;
        }
        if ((*LockReg & BC250_PHX_DCN314_BL_PWM_GRP1_REG_UPDATE_PENDING) == 0u) {
            return STATUS_SUCCESS;
        }
        if (*Waited >= PHX_DCN_BL_LOCK_POLL_MAX_US) {
            return STATUS_IO_TIMEOUT;
        }
        KeStallExecutionProcessor(PHX_DCN_POLL_STEP_US);
        *Waited += PHX_DCN_POLL_STEP_US;
    }
}

static NTSTATUS
PhxDcnWriteBacklightReg(_In_ const PHOENIX_KMD_STATE *Kmd,
                        _Inout_ PHOENIX_DCN314_STATE *Dcn,
                        ULONG NewPwmCntl,
                        BOOLEAN RestorePeriod)
{
    ULONG lockReg;
    ULONG readBack;
    ULONG waited = 0u;
    NTSTATUS status;
    NTSTATUS unlockStatus;
    const ULONG busy = BC250_PHX_DCN314_BL_PWM_GRP1_REG_LOCK_MASK |
                       BC250_PHX_DCN314_BL_PWM_GRP1_REG_UPDATE_PENDING;

    status = PhxDcnWaitBacklightUpdate(Kmd, Dcn, &waited, &lockReg);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* Follow dce_panel_cntl.c for the PWM group lock. An accepted MMIO
     * write can still fail verification, so mark it for restoration now. */
    lockReg |= BC250_PHX_DCN314_BL_PWM_GRP1_IGNORE_MASTER_LOCK;
    status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_GRP1_REG_LOCK,
                             lockReg | BC250_PHX_DCN314_BL_PWM_GRP1_REG_LOCK_MASK);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_GRP1_REG_LOCK, &readBack);
    if (NT_SUCCESS(status) &&
        (readBack & busy) != BC250_PHX_DCN314_BL_PWM_GRP1_REG_LOCK_MASK) {
        status = STATUS_DEVICE_DATA_ERROR;
    }
    if (NT_SUCCESS(status) && RestorePeriod) {
        /* dce_panel_cntl.c restores CNTL2 before PERIOD_CNTL. A valid
         * period alone cannot confirm that both registers took effect. */
        Dcn->BacklightRestorePending = TRUE;
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL2, Dcn->GopBlPwmCntl2);
        if (NT_SUCCESS(status)) {
            Dcn->BacklightModified = TRUE;
            status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_PERIOD_CNTL,
                                     Dcn->GopBlPwmPeriodCntl);
        }
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL, NewPwmCntl);
        if (NT_SUCCESS(status)) {
            Dcn->BacklightModified = TRUE;
        }
    }
    unlockStatus = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_GRP1_REG_LOCK, lockReg);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (!NT_SUCCESS(unlockStatus)) {
        return unlockStatus;
    }

    status = PhxDcnWaitBacklightUpdate(Kmd, Dcn, &waited, &lockReg);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (RestorePeriod) {
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL2, &readBack);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        if (((readBack ^ Dcn->GopBlPwmCntl2) & BC250_PHX_DCN314_BL_PWM_CNTL2_FIELDS_MASK) != 0u) {
            return STATUS_DEVICE_DATA_ERROR;
        }
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_PERIOD_CNTL, &readBack);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        if (((readBack ^ Dcn->GopBlPwmPeriodCntl) & (BC250_PHX_DCN314_BL_PWM_PERIOD_MASK |
                                                    BC250_PHX_DCN314_BL_PWM_PERIOD_BITCNT_MASK)) != 0u) {
            return STATUS_DEVICE_DATA_ERROR;
        }
    }

    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL, &readBack);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (((readBack ^ NewPwmCntl) & (BC250_PHX_DCN314_BL_ACTIVE_INT_FRAC_CNT_MASK |
                                     BC250_PHX_DCN314_BL_PWM_FRACTIONAL_EN_MASK |
                                     BC250_PHX_DCN314_BL_PWM_EN_MASK)) != 0u) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    Dcn->BacklightRestorePending = FALSE;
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
    BOOLEAN restorePeriod;
    NTSTATUS status;

    if (Kmd == NULL || Dcn == NULL || !Dcn->BacklightSupported || Dcn->HwAccessLost) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (Level > 100u) {
        return STATUS_INVALID_PARAMETER;
    }

    /* Until a complete write succeeds, Get must keep the requested level.
     * A failed D0 restore can leave the temporary D3 zero in the register. */
    Dcn->BacklightReadbackStale = TRUE;
    curCntl = 0u;
    periodCntl = 0u;
    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_PERIOD_CNTL, &periodCntl);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    restorePeriod = (Dcn->BacklightRestorePending ||
                     (periodCntl & BC250_PHX_DCN314_BL_PWM_PERIOD_MASK) == 0u) ? TRUE : FALSE;
    if (restorePeriod) {
        /* Use only the adapter's own validated pre-sleep timing. */
        periodCntl = Dcn->GopBlPwmPeriodCntl;
        if ((periodCntl & BC250_PHX_DCN314_BL_PWM_PERIOD_MASK) == 0u) {
            return STATUS_DEVICE_NOT_READY;
        }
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

    status = PhxDcnWriteBacklightReg(Kmd, Dcn, newCntl, restorePeriod);
    if (NT_SUCCESS(status)) {
        Dcn->BacklightReadbackStale = FALSE;
        if (UpdateLogical) {
            Dcn->CurrentBrightness = Level;
            Dcn->SavedBrightness = Level;
        }
    }
    return status;
}

/* Serialize the monitor transition with brightness callbacks. Standby uses
 * a temporary zero duty. Only the user's requested level survives D3. */
static UCHAR
PhxDcnMonitorBacklight(_In_ const BC250_DEVICE *Device,
                       _In_ const PHOENIX_KMD_STATE *Kmd,
                       _Inout_ PHOENIX_DCN314_STATE *Dcn,
                       BOOLEAN Off)
{
    BOOLEAN locked = (KeGetCurrentIrql() <= APC_LEVEL) ? TRUE : FALSE;
    UCHAR level;

    if (locked) {
        ExAcquireFastMutex(&Dcn->BacklightLock);
    }
    if (Off && !Dcn->MonitorPoweredOff) {
        Dcn->SavedBrightness = Dcn->CurrentBrightness;
    }
    Dcn->MonitorPoweredOff = Off;
    level = Dcn->CurrentBrightness;
    if (Dcn->Admitted && !Dcn->Unwound && !Dcn->HwAccessLost &&
        Device->DcnWriteEnabled && Dcn->BacklightSupported) {
        NTSTATUS status = PhxDcnSetBacklightLevelHw(Kmd, Dcn, Off ? 0u : level, FALSE);
        if (!NT_SUCCESS(status)) {
            GuardLog("phx-dcn314: monitor PWM off=%u target=%u failed 0x%08X",
                     (ULONG)Off, (ULONG)level, (ULONG)status);
        }
    }
    if (locked) {
        ExReleaseFastMutex(&Dcn->BacklightLock);
    }
    return level;
}

/* Clear Stock AMD's leftover OTG0 master-update-lock double-buffer and
 * VUPDATE keepout bits so DIRQL 10 us lock polls never hang or miss when
 * V_TOTAL shrinks from 60 Hz (6456) to 144 Hz (2690). */
static NTSTATUS
PhxDcnClearOtgLockControls(_In_ const PHOENIX_KMD_STATE *Kmd,
                           _In_ const PHOENIX_DCN314_STATE *Dcn,
                           _Out_opt_ BOOLEAN *OutMutated)
{
    uint32_t g0 = 0u, g1 = 0u, g2 = 0u;
    uint32_t n0 = 0u, n1 = 0u, n2 = 0u;
    ULONG keepout = 0u;
    NTSTATUS status;

    if (OutMutated != NULL) {
        *OutMutated = FALSE;
    }
    status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL0, &g0);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL1, &g1);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL2, &g2);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_VUPDATE_KEEPOUT, &keepout);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    Bc250PhxDcn314ClearOtgLockDb(g0, g1, g2, &n0, &n1, &n2);
    if (n0 != g0) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL0, n0);
        if (NT_SUCCESS(status) && OutMutated != NULL) *OutMutated = TRUE;
    }
    if (NT_SUCCESS(status) && n1 != g1) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL1, n1);
        if (NT_SUCCESS(status) && OutMutated != NULL) *OutMutated = TRUE;
    }
    if (NT_SUCCESS(status) && n2 != g2) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL2, n2);
        if (NT_SUCCESS(status) && OutMutated != NULL) *OutMutated = TRUE;
    }
    if (NT_SUCCESS(status) && (keepout & BC250_PHX_DCN314_OTG_VUPDATE_KEEPOUT_EN_MASK) != 0u) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_VUPDATE_KEEPOUT,
                                 keepout & ~BC250_PHX_DCN314_OTG_VUPDATE_KEEPOUT_EN_MASK);
        if (NT_SUCCESS(status) && OutMutated != NULL) *OutMutated = TRUE;
    }
    return status;
}

/* DIRQL-safe OTG0 vertical timing update core (bounded <= 10 us lock poll,
 * 0 alloc, 0 logs, always unlocks OTG0_MASTER_UPDATE_LOCK even on error).
 * When CheckWindow is TRUE, verifies OTG0_STATUS_POSITION.V_COUNT lies in the
 * safe beam window before touching any register so V_TOTAL shrinks (6456 -> 2690)
 * never trigger a 15-bit OTG vertical counter wrap. */
static NTSTATUS
PhxDcnProgramOtgVTimingCore(_Inout_ BC250_DEVICE *Device,
                            _In_ const PHOENIX_KMD_STATE *Kmd,
                            _In_ const PHOENIX_DCN314_STATE *Dcn,
                            ULONG VTotalReg,
                            ULONG VTotalMinReg,
                            ULONG VTotalMaxReg,
                            ULONG VBlankStartEndReg,
                            ULONG VSyncAReg,
                            BOOLEAN PatchBlankOffset0,
                            BOOLEAN CheckWindow,
                            ULONG SafeMinLine,
                            ULONG SafeMaxLine,
                            ULONG HardMaxLine,
                            BOOLEAN StrictWindow)
{
    ULONG waited;
    ULONG lockVal;
    ULONG readVTotal;
    NTSTATUS status;

    if (Device == NULL || Kmd == NULL || Dcn == NULL || Dcn->HwAccessLost) {
        return STATUS_DEVICE_NOT_READY;
    }

    if (CheckWindow) {
        ULONG otgPos = 0u;
        ULONG vPos;
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_STATUS_POSITION, &otgPos);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        vPos = otgPos & BC250_PHX_DCN314_OTG_POS_VERT_MASK;
        if (vPos >= HardMaxLine) {
            return STATUS_RETRY;
        }
        if (StrictWindow && !Bc250PhxDcn314VCountInSafeWindow((uint32_t)vPos,
                                                              (uint32_t)SafeMinLine,
                                                              (uint32_t)SafeMaxLine)) {
            return STATUS_RETRY;
        }
    }

    status = PhxDcnClearOtgLockControls(Kmd, Dcn, NULL);
    if (!NT_SUCCESS(status)) {
        return status;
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
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_TOTAL_MAX, VTotalMaxReg);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_TOTAL_MIN, VTotalMinReg);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_BLANK_START_END, VBlankStartEndReg);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_SYNC_A, VSyncAReg);
    }
    if (NT_SUCCESS(status) && PatchBlankOffset0) {
        ULONG bo0 = 0u;
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_BLANK_OFFSET_0, &bo0);
        if (NT_SUCCESS(status)) {
            ULONG newBo0 = (ULONG)Bc250PhxDcn314PatchBlankOffset0VBlankEnd((uint32_t)bo0,
                                                                          (uint32_t)VBlankStartEndReg);
            if (newBo0 != bo0) {
                status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_BLANK_OFFSET_0, newBo0);
            }
        }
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
    BOOLEAN PatchBlankOffset0;
    BOOLEAN CheckWindow;
    ULONG SafeMinLine;
    ULONG SafeMaxLine;
    ULONG HardMaxLine;
    BOOLEAN StrictWindow;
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
                                              ctx->VSyncAReg,
                                              ctx->PatchBlankOffset0,
                                              ctx->CheckWindow,
                                              ctx->SafeMinLine,
                                              ctx->SafeMaxLine,
                                              ctx->HardMaxLine,
                                              ctx->StrictWindow);
    return NT_SUCCESS(ctx->Status) ? TRUE : FALSE;
}

static void
PhxDcnWaitOtgSafeBeamWindowPassive(_In_ const BC250_DEVICE *Device,
                                   _In_ const PHOENIX_KMD_STATE *Kmd,
                                   _In_ const PHOENIX_DCN314_STATE *Dcn,
                                   ULONG CurVTotal,
                                   ULONG WinMin,
                                   ULONG WinMax)
{
    LARGE_INTEGER startQpc;
    LARGE_INTEGER nowQpc;
    ULONG elapsedUs = 0u;
    ULONG fallbackUs = 0u;

    if (WinMin >= WinMax || CurVTotal < 16u) {
        return;
    }
    startQpc = KeQueryPerformanceCounter(NULL);
    for (;;) {
        ULONG pos = 0u;
        ULONG vPos;
        ULONG linesToWait;

        if (!NT_SUCCESS(PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_STATUS_POSITION, &pos))) {
            return;
        }
        vPos = pos & BC250_PHX_DCN314_OTG_POS_VERT_MASK;
        if (Bc250PhxDcn314VCountInSafeWindow((uint32_t)vPos, (uint32_t)WinMin, (uint32_t)WinMax)) {
            return;
        }

        if (Device->DcnQpcFrequency > 0) {
            LONG qpcUs;
            nowQpc = KeQueryPerformanceCounter(NULL);
            qpcUs = PhxDcnQpcUs(nowQpc.QuadPart - startQpc.QuadPart, Device->DcnQpcFrequency);
            elapsedUs = (qpcUs > 0) ? (ULONG)qpcUs : 0u;
        } else {
            elapsedUs = fallbackUs;
        }
        if (elapsedUs >= PHX_DCN_OTG_SAFE_WAIT_MAX_US) {
            return;
        }

        linesToWait = (vPos < WinMin)
                          ? (WinMin - vPos)
                          : (((CurVTotal > vPos) ? (CurVTotal - vPos) : 0u) + WinMin);
        if (linesToWait > 1000u) {
            LARGE_INTEGER delay;
            delay.QuadPart = -10000LL; /* 1 ms non-spinning sleep while far from window */
            (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
            fallbackUs += 1000u;
        } else {
            KeStallExecutionProcessor(10u); /* ~3.9 lines/step so 80+ line window is never skipped */
            fallbackUs += 10u;
        }
    }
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
    ULONG curVTotalReg = 0u;
    ULONG curVBlankReg = 0u;
    ULONG curVSyncReg = 0u;
    uint32_t safeMin = 0u;
    uint32_t safeMax = 0u;
    uint32_t hardMax = 0u;
    uint32_t strictWin = 0u;
    BOOLEAN haveWindow = FALSE;
    ULONG curVTotal = 0u;

    if (Device == NULL || Kmd == NULL || Dcn == NULL || Dcn->HwAccessLost) {
        return STATUS_DEVICE_NOT_READY;
    }

    if (NT_SUCCESS(PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_TOTAL, &curVTotalReg)) &&
        NT_SUCCESS(PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_BLANK_START_END, &curVBlankReg)) &&
        NT_SUCCESS(PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_SYNC_A, &curVSyncReg)))
    {
        if (Bc250PhxDcn314CalcOtgVTimingSafeWindow((uint32_t)curVTotalReg,
                                                   (uint32_t)curVBlankReg,
                                                   (uint32_t)curVSyncReg,
                                                   (uint32_t)VTotalReg,
                                                   (uint32_t)VBlankStartEndReg,
                                                   (uint32_t)VSyncAReg,
                                                   &safeMin,
                                                   &safeMax,
                                                   &hardMax,
                                                   &strictWin) != 0) {
            haveWindow = TRUE;
            curVTotal = (curVTotalReg & BC250_PHX_DCN314_OTG_V_TOTAL_MASK) + 1u;
        }
    }

    if (!Serialized) {
        PHX_DCN_OTG_VTIMING_CTX ctx;
        BOOLEAN returned;
        NTSTATUS status = STATUS_RETRY;
        ULONG attempt;

        if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
            Device->Dxgk.DxgkCbSynchronizeExecution == NULL) {
            return STATUS_DEVICE_NOT_READY;
        }

        for (attempt = 0u; attempt < 3u; attempt++) {
            BOOLEAN useStrict = (haveWindow && strictWin != 0u && attempt < 2u) ? TRUE : FALSE;
            ULONG winMin = useStrict ? (ULONG)safeMin : 0u;
            ULONG winMax = useStrict ? (ULONG)safeMax : (ULONG)hardMax;

            if (haveWindow) {
                PhxDcnWaitOtgSafeBeamWindowPassive(Device, Kmd, Dcn, curVTotal, winMin, winMax);
            }

            ctx.Device = Device;
            ctx.Kmd = Kmd;
            ctx.Dcn = Dcn;
            ctx.VTotalReg = VTotalReg;
            ctx.VTotalMinReg = VTotalMinReg;
            ctx.VTotalMaxReg = VTotalMaxReg;
            ctx.VBlankStartEndReg = VBlankStartEndReg;
            ctx.VSyncAReg = VSyncAReg;
            ctx.PatchBlankOffset0 = TRUE;
            ctx.CheckWindow = haveWindow;
            ctx.SafeMinLine = (ULONG)safeMin;
            ctx.SafeMaxLine = (ULONG)safeMax;
            ctx.HardMaxLine = (ULONG)hardMax;
            ctx.StrictWindow = useStrict;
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
            if (returned) {
                return ctx.Status;
            }
            status = NT_SUCCESS(ctx.Status) ? STATUS_UNSUCCESSFUL : ctx.Status;
            if (status != STATUS_RETRY) {
                return status;
            }
        }
        return status;
    }

    /* Direct path only for Serialized / StopDevice after VSync is disabled and flips are closed. */
    if (haveWindow) {
        if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
            PhxDcnWaitOtgSafeBeamWindowPassive(Device, Kmd, Dcn, curVTotal,
                                               (ULONG)safeMin, (ULONG)safeMax);
        } else {
            ULONG waited = 0u;
            while (waited < PHX_DCN_RESTORE_POLL_MAX_US) {
                ULONG pos = 0u;
                if (!NT_SUCCESS(PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_STATUS_POSITION, &pos)) ||
                    (pos & BC250_PHX_DCN314_OTG_POS_VERT_MASK) < (ULONG)hardMax) {
                    break;
                }
                KeStallExecutionProcessor(50u);
                waited += 50u;
            }
        }
    }
    return PhxDcnProgramOtgVTimingCore(Device,
                                       Kmd,
                                       Dcn,
                                       VTotalReg,
                                       VTotalMinReg,
                                       VTotalMaxReg,
                                       VBlankStartEndReg,
                                       VSyncAReg,
                                       TRUE,
                                       FALSE,
                                       0u,
                                       0u,
                                       0u,
                                       FALSE);
}

/* ---- Core HUBP0 Locked Flip Write Sequence (DIRQL-Safe) ------------------- */

static NTSTATUS
PhxDcnFlipWriteSequence(_Inout_ BC250_DEVICE *Device,
                        _In_ const PHOENIX_KMD_STATE *Kmd,
                        _In_ const PHOENIX_DCN314_STATE *Dcn,
                        ULONGLONG TargetMcAddr,
                        ULONG PitchBytes,
                        ULONG BytesPerPixel,
                        BOOLEAN Immediate,
                        _Out_opt_ BOOLEAN *WroteOut)
{
    NTSTATUS status;
    ULONG value;
    ULONG waited;
    ULONG pitchPixelsMinus1;
    ULONG flipVal;
    ULONG vmidVal;
    ULONG ctrlVal;
    ULONG pitchVal;

    if (WroteOut != NULL) {
        *WroteOut = FALSE;
    }
    if (PitchBytes == 0u || BytesPerPixel == 0u || (PitchBytes % BytesPerPixel) != 0u) {
        return STATUS_INVALID_PARAMETER;
    }
    pitchPixelsMinus1 = (PitchBytes / BytesPerPixel) - 1u;
    if ((pitchPixelsMinus1 & ~BC250_PHX_DCN314_SURFACE_PITCH_MASK) != 0u) {
        return STATUS_INVALID_PARAMETER;
    }

    /* 1. Acquire OTG0_OTG_MASTER_UPDATE_LOCK (bounded poll <= 10 us).
     *    Do NOT mark *WroteOut until lock acquisition succeeds so a pre-write
     *    lock timeout returns cleanly without poisoning WDDM Faulting state. */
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
        if (WroteOut != NULL) {
            *WroteOut = TRUE;
        }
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

    /* 4. The first flip can inherit native geometry with stale DCC selectors.
     * Program the same linear layout as the scaled handover. */
    if (NT_SUCCESS(status)) {
        ctrlVal = 0u;
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_SURFACE_CONTROL, &ctrlVal);
        if (NT_SUCCESS(status)) {
            ctrlVal = (ULONG)Bc250PhxDcn314LinearSurfaceControl((uint32_t)ctrlVal);
            ctrlVal &= ~(BC250_PHX_DCN314_SURFACE_CONTROL_PRIMARY_TMZ |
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

/* ---- Hot-Swap DSCL0 1:1 Bypass & Native HUBP0/RQ/DLG/TTU Reset (PASSIVE) -- */

typedef struct _PHX_DCN_HOTSWAP_SNAPSHOT {
    uint32_t GlobalCtrl0;
    uint32_t GlobalCtrl1;
    uint32_t GlobalCtrl2;
    BC250_PHX_DCN314_DSCL_REGS Dscl0;
    uint32_t PriVpDim;
    uint32_t PriVpStart;
    uint32_t SecVpDim;
    uint32_t SecVpStart;
    uint32_t PriVpDimC;
    uint32_t PriVpStartC;
    uint32_t SecVpDimC;
    uint32_t SecVpStartC;
    uint32_t SurfacePitch;
    uint32_t SurfaceControl;
    BOOLEAN SurfaceControlWritten;
    uint32_t DchubpCntl;
    uint32_t HubpreqDebugDb;
    uint32_t HubpretControl;
    uint32_t DmdataVmCntl;
    BC250_PHX_DCN314_RQ_DLG_TTU_REGS RqDlgTtu;
} PHX_DCN_HOTSWAP_SNAPSHOT;

typedef struct _PHX_DCN_HOTSWAP_WORK {
    BC250_PHX_DCN314_BYPASS_PLAN Plan;
    PHX_DCN_HOTSWAP_SNAPSHOT Snap;
    NagiPhxDmlModeIn DmlIn;
    NagiPhxDmlModeOut DmlOut;
    NagiPhxDmlRqDlgTtu DmlRegs;
    BC250_PHX_DCN314_RQ_DLG_TTU_IN EncIn;
    BC250_PHX_DCN314_RQ_DLG_TTU_REGS EncRegs;
    BC250_PHX_DCN314_MC_SPAN ReservedSpans[NAGI_PHX_MAX_RESERVED];
    BC250_PHX_DCN314_MC_SPAN ActiveVramBos[BC250_PHX_HOST_MAX_BOS];
} PHX_DCN_HOTSWAP_WORK;

static NTSTATUS
PhxDcnReadDscl0Regs(_In_ const PHOENIX_KMD_STATE *Kmd,
                    _In_ const PHOENIX_DCN314_STATE *Dcn,
                    _Out_ BC250_PHX_DCN314_DSCL_REGS *Out)
{
    NTSTATUS status;

    RtlZeroMemory(Out, sizeof(*Out));
    status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_SCL_MODE, &Out->SclMode);
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_DSCL_CONTROL, &Out->DsclControl);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_DSCL_AUTOCAL, &Out->DsclAutocal);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_RECOUT_START, &Out->RecoutStart);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_RECOUT_SIZE, &Out->RecoutSize);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_MPC_SIZE, &Out->MpcSize);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_LB_DATA_FORMAT, &Out->LbDataFormat);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_LB_MEMORY_CTRL, &Out->LbMemoryCtrl);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_DSCL_MEM_PWR_CTRL, &Out->MemPwrCtrl);
    }
    return status;
}

static NTSTATUS
PhxDcnCaptureHotswapPlane(_In_ const PHOENIX_KMD_STATE *Kmd,
                          _In_ const PHOENIX_DCN314_STATE *Dcn,
                          uint32_t ExpectedControl,
                          _Inout_ PHX_DCN_HOTSWAP_SNAPSHOT *Snap)
{
    NTSTATUS status;

    status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_DIMENSION, &Snap->PriVpDim);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_START, &Snap->PriVpStart);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_SEC_VIEWPORT_DIMENSION, &Snap->SecVpDim);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_SEC_VIEWPORT_START, &Snap->SecVpStart);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_DIMENSION_C, &Snap->PriVpDimC);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_START_C, &Snap->PriVpStartC);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_SEC_VIEWPORT_DIMENSION_C, &Snap->SecVpDimC);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_SEC_VIEWPORT_START_C, &Snap->SecVpStartC);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_SURFACE_PITCH, &Snap->SurfacePitch);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_SURFACE_CONTROL, &Snap->SurfaceControl);
    if (NT_SUCCESS(status) && Snap->SurfaceControl != ExpectedControl) {
        GuardLog("phx-dcn314: surface changed before native reset (%08X -> %08X)",
                 ExpectedControl, Snap->SurfaceControl);
        return STATUS_DEVICE_DATA_ERROR;
    }
    return status;
}

static NTSTATUS
PhxDcnCaptureHotswapSnapshot(_In_ const PHOENIX_KMD_STATE *Kmd,
                             _In_ const PHOENIX_DCN314_STATE *Dcn,
                             uint32_t ExpectedControl,
                             _Out_ PHX_DCN_HOTSWAP_SNAPSHOT *Snap)
{
    NTSTATUS status;

    RtlZeroMemory(Snap, sizeof(*Snap));
    status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL0, &Snap->GlobalCtrl0);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL1, &Snap->GlobalCtrl1);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL2, &Snap->GlobalCtrl2);
    if (NT_SUCCESS(status)) status = PhxDcnReadDscl0Regs(Kmd, Dcn, &Snap->Dscl0);

    if (NT_SUCCESS(status)) status = PhxDcnCaptureHotswapPlane(Kmd, Dcn, ExpectedControl, Snap);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &Snap->DchubpCntl);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_HUBPREQ_DEBUG_DB, &Snap->HubpreqDebugDb);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPRET0_HUBPRET_CONTROL, &Snap->HubpretControl);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_DMDATA_VM_CNTL, &Snap->DmdataVmCntl);

    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_REQ_SIZE_CONFIG, &Snap->RqDlgTtu.ReqSizeConfig);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_REQ_SIZE_CONFIG_C, &Snap->RqDlgTtu.ReqSizeConfigC);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_EXPANSION_MODE, &Snap->RqDlgTtu.ExpansionMode);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_BLANK_OFFSET_0, &Snap->RqDlgTtu.BlankOffset0);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_BLANK_OFFSET_1, &Snap->RqDlgTtu.BlankOffset1);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DST_DIMENSIONS, &Snap->RqDlgTtu.DstDimensions);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DST_AFTER_SCALER, &Snap->RqDlgTtu.DstAfterScaler);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_PREFETCH_SETTINGS, &Snap->RqDlgTtu.PrefetchSettings);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_PREFETCH_SETTINGS_C, &Snap->RqDlgTtu.PrefetchSettingsC);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_0, &Snap->RqDlgTtu.VblankParams0);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_1, &Snap->RqDlgTtu.VblankParams1);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_2, &Snap->RqDlgTtu.VblankParams2);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_3, &Snap->RqDlgTtu.VblankParams3);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_4, &Snap->RqDlgTtu.VblankParams4);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_FLIP_PARAMETERS_0, &Snap->RqDlgTtu.FlipParams0);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_FLIP_PARAMETERS_1, &Snap->RqDlgTtu.FlipParams1);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_FLIP_PARAMETERS_2, &Snap->RqDlgTtu.FlipParams2);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_0, &Snap->RqDlgTtu.NomParams0);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_1, &Snap->RqDlgTtu.NomParams1);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_2, &Snap->RqDlgTtu.NomParams2);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_3, &Snap->RqDlgTtu.NomParams3);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_4, &Snap->RqDlgTtu.NomParams4);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_5, &Snap->RqDlgTtu.NomParams5);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_6, &Snap->RqDlgTtu.NomParams6);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_7, &Snap->RqDlgTtu.NomParams7);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_PER_LINE_DELIVERY_PRE, &Snap->RqDlgTtu.PerLineDeliveryPre);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_PER_LINE_DELIVERY, &Snap->RqDlgTtu.PerLineDelivery);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_REF_FREQ_TO_PIX_FREQ, &Snap->RqDlgTtu.RefFreqToPixFreq);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_TTU_QOS_WM, &Snap->RqDlgTtu.TtuQosWm);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_GLOBAL_TTU_CNTL, &Snap->RqDlgTtu.GlobalTtuCntl);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_SURF0_TTU_CNTL0, &Snap->RqDlgTtu.Surf0TtuCntl0);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_SURF0_TTU_CNTL1, &Snap->RqDlgTtu.Surf0TtuCntl1);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_SURF1_TTU_CNTL0, &Snap->RqDlgTtu.Surf1TtuCntl0);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_SURF1_TTU_CNTL1, &Snap->RqDlgTtu.Surf1TtuCntl1);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_CUR0_TTU_CNTL0, &Snap->RqDlgTtu.Cur0TtuCntl0);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_CUR0_TTU_CNTL1, &Snap->RqDlgTtu.Cur0TtuCntl1);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_CUR1_TTU_CNTL1, &Snap->RqDlgTtu.Cur1TtuCntl1);
    return status;
}

/* Disable OTG0 master-update-lock double-buffer mode (Linux optc3_lock_doublebuffer_disable)
 * and acquire OTG0_MASTER_UPDATE_LOCK with bounded PASSIVE_LEVEL keepout retry. */
static NTSTATUS
PhxDcnAcquireOtg0LockPassive(_Inout_ BC250_DEVICE *Device,
                             _In_ const PHOENIX_KMD_STATE *Kmd,
                             _In_ const PHOENIX_DCN314_STATE *Dcn,
                             _Out_ BOOLEAN *OutMutated)
{
    uint32_t g0 = 0u, g1 = 0u, g2 = 0u;
    uint32_t n0 = 0u, n1 = 0u, n2 = 0u;
    ULONG waited;
    ULONG lockVal;
    NTSTATUS status;

    *OutMutated = FALSE;
    status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL0, &g0);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL1, &g1);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL2, &g2);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    Bc250PhxDcn314ClearOtgLockDb(g0, g1, g2, &n0, &n1, &n2);
    if (n0 != g0) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL0, n0);
        if (NT_SUCCESS(status)) *OutMutated = TRUE;
    }
    if (NT_SUCCESS(status) && n1 != g1) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL1, n1);
        if (NT_SUCCESS(status)) *OutMutated = TRUE;
    }
    if (NT_SUCCESS(status) && n2 != g2) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL2, n2);
        if (NT_SUCCESS(status)) *OutMutated = TRUE;
    }
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK,
                             BC250_PHX_DCN314_OTG_MASTER_LOCK_MASK);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    waited = 0u;
    for (;;) {
        ULONG stepUs;
        lockVal = 0u;
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK, &lockVal);
        if (!NT_SUCCESS(status)) {
            (void)PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK, 0u);
            return status;
        }
        if ((lockVal & BC250_PHX_DCN314_OTG_MASTER_LOCK_STATUS_MASK) != 0u) {
            return STATUS_SUCCESS;
        }
        if (waited >= PHX_DCN_PASSIVE_LOCK_MAX_US) {
            (void)PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK, 0u);
            InterlockedIncrement(&Device->DcnLockTimeouts);
            return STATUS_IO_TIMEOUT;
        }
        stepUs = (waited < PHX_DCN_LOCK_STALL_MAX_US) ? 1u : 50u;
        KeStallExecutionProcessor(stepUs);
        waited += stepUs;
    }
}

static NTSTATUS
PhxDcnWriteRqDlgTtuRegs(_In_ const PHOENIX_KMD_STATE *Kmd,
                        _In_ const PHOENIX_DCN314_STATE *Dcn,
                        _In_ const BC250_PHX_DCN314_RQ_DLG_TTU_REGS *Regs,
                        uint32_t HubpretOrig,
                        uint32_t DmdataOrig,
                        uint32_t DchubpCntlOrig,
                        BOOLEAN RawRestore)
{
    NTSTATUS status;
    uint32_t hubpretVal;
    uint32_t dmdataVal;
    uint32_t dchubpVal;

    /* Disable DLG DV test mode (dcn20_hubp.c:171), but intentionally preserve live
     * HUBP0_DCHUBP_CNTL.HUBP_VREADY_AT_OR_AFTER_VSYNC unchanged because hot-swap
     * scaler reset does NOT reprogram live OTG0 VSTARTUP/VUPDATE/VREADY timing. */
    if (!RawRestore) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_HUBPREQ_DEBUG_DB,
                                 BC250_PHX_DCN314_HUBPREQ_DEBUG_DB_DISABLE_DV);
        if (!NT_SUCCESS(status)) return status;

        dchubpVal = Bc250PhxDcn314PreserveHubpCntlForBypass(DchubpCntlOrig);
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, dchubpVal);
        if (!NT_SUCCESS(status)) return status;

        hubpretVal = (HubpretOrig & ~BC250_PHX_DCN314_HUBPRET_PLANE1_BASE_MASK) |
                     (Regs->HubpretPlane1BaseField & BC250_PHX_DCN314_HUBPRET_PLANE1_BASE_MASK);
        dmdataVal = (DmdataOrig & ~BC250_PHX_DCN314_DMDATA_REFCYC_PER_VM_MASK) |
                    (Regs->DmdataVmRefcyc & BC250_PHX_DCN314_DMDATA_REFCYC_PER_VM_MASK);
    } else {
        hubpretVal = HubpretOrig;
        dmdataVal = DmdataOrig;
    }

    /* hubp21_program_requestor (dcn21_hubp.c:130-159). */
    status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPRET0_HUBPRET_CONTROL, hubpretVal);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_EXPANSION_MODE, Regs->ExpansionMode);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_REQ_SIZE_CONFIG, Regs->ReqSizeConfig);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_REQ_SIZE_CONFIG_C, Regs->ReqSizeConfigC);

    /* hubp2_program_deadline + hubp3_program_deadline + hubp2_setup_interdependent. */
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_BLANK_OFFSET_0, Regs->BlankOffset0);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_BLANK_OFFSET_1, Regs->BlankOffset1);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DST_DIMENSIONS, Regs->DstDimensions);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DST_AFTER_SCALER, Regs->DstAfterScaler);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_REF_FREQ_TO_PIX_FREQ, Regs->RefFreqToPixFreq);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_PREFETCH_SETTINGS, Regs->PrefetchSettings);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_PREFETCH_SETTINGS_C, Regs->PrefetchSettingsC);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_0, Regs->VblankParams0);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_1, Regs->VblankParams1);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_2, Regs->VblankParams2);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_3, Regs->VblankParams3);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_4, Regs->VblankParams4);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_FLIP_PARAMETERS_0, Regs->FlipParams0);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_FLIP_PARAMETERS_1, Regs->FlipParams1);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_FLIP_PARAMETERS_2, Regs->FlipParams2);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_0, Regs->NomParams0);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_1, Regs->NomParams1);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_2, Regs->NomParams2);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_3, Regs->NomParams3);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_4, Regs->NomParams4);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_5, Regs->NomParams5);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_6, Regs->NomParams6);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_7, Regs->NomParams7);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_PER_LINE_DELIVERY_PRE, Regs->PerLineDeliveryPre);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_PER_LINE_DELIVERY, Regs->PerLineDelivery);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_TTU_QOS_WM, Regs->TtuQosWm);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_GLOBAL_TTU_CNTL, Regs->GlobalTtuCntl);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_SURF0_TTU_CNTL0, Regs->Surf0TtuCntl0);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_SURF0_TTU_CNTL1, Regs->Surf0TtuCntl1);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_SURF1_TTU_CNTL0, Regs->Surf1TtuCntl0);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_SURF1_TTU_CNTL1, Regs->Surf1TtuCntl1);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_CUR0_TTU_CNTL0, Regs->Cur0TtuCntl0);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_CUR0_TTU_CNTL1, Regs->Cur0TtuCntl1);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_CUR1_TTU_CNTL1, Regs->Cur1TtuCntl1);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_DCN_DMDATA_VM_CNTL, dmdataVal);
    return status;
}

static NTSTATUS
PhxDcnWaitDsclLatch(_In_ const PHOENIX_KMD_STATE *Kmd,
                    _In_ const PHOENIX_DCN314_STATE *Dcn)
{
    ULONG waited = 0u;
    for (;;) {
        ULONG upd = 0u;
        NTSTATUS status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_DSCL_UPDATE, &upd);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        if ((upd & BC250_PHX_DCN314_DSCL_UPDATE_PENDING_MASK) == 0u) {
            return STATUS_SUCCESS;
        }
        if (waited >= PHX_DCN_RESTORE_POLL_MAX_US) {
            return STATUS_IO_TIMEOUT;
        }
        KeStallExecutionProcessor(PHX_DCN_POLL_STEP_US);
        waited += PHX_DCN_POLL_STEP_US;
    }
}

static NTSTATUS
PhxDcnRestoreHotswapPlane(_In_ const PHOENIX_KMD_STATE *Kmd,
                          _In_ const PHOENIX_DCN314_STATE *Dcn,
                          _In_ const PHX_DCN_HOTSWAP_SNAPSHOT *Snap)
{
    NTSTATUS status;

    status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_DIMENSION, Snap->PriVpDim);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_START, Snap->PriVpStart);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_SEC_VIEWPORT_DIMENSION, Snap->SecVpDim);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_SEC_VIEWPORT_START, Snap->SecVpStart);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_DIMENSION_C, Snap->PriVpDimC);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_START_C, Snap->PriVpStartC);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_SEC_VIEWPORT_DIMENSION_C, Snap->SecVpDimC);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_SEC_VIEWPORT_START_C, Snap->SecVpStartC);
    if (NT_SUCCESS(status) && Snap->SurfaceControlWritten) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_SURFACE_CONTROL, Snap->SurfaceControl);
    }
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_SURFACE_PITCH, Snap->SurfacePitch);
    return status;
}

/* Always release the lock. A successful latch must not hide a prior error. */
static NTSTATUS
PhxDcnFinishHotswapUpdate(_In_ const PHOENIX_KMD_STATE *Kmd,
                          _In_ const PHOENIX_DCN314_STATE *Dcn,
                          NTSTATUS WriteStatus)
{
    NTSTATUS status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK, 0u);
    if (!NT_SUCCESS(WriteStatus)) {
        return WriteStatus;
    }
    if (!NT_SUCCESS(status)) {
        return status;
    }
    return PhxDcnWaitDsclLatch(Kmd, Dcn);
}

/* Atomically roll back DSCL0, HUBP0, HUBPREQ0/HUBPRET0, and OTG0 global lock
 * registers from pre-reset snapshot under OTG0_MASTER_UPDATE_LOCK. */
static NTSTATUS
PhxDcnRollbackHotswapSnapshot(_Inout_ BC250_DEVICE *Device,
                              _In_ const PHOENIX_KMD_STATE *Kmd,
                              _In_ const PHOENIX_DCN314_STATE *Dcn,
                              _In_ const PHX_DCN_HOTSWAP_SNAPSHOT *Snap)
{
    BOOLEAN lockMut = FALSE;
    NTSTATUS status;

    status = PhxDcnAcquireOtg0LockPassive(Device, Kmd, Dcn, &lockMut);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_DSCL_MEM_PWR_CTRL, Snap->Dscl0.MemPwrCtrl);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_DSCL_AUTOCAL, Snap->Dscl0.DsclAutocal);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_DSCL_CONTROL, Snap->Dscl0.DsclControl);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_RECOUT_START, Snap->Dscl0.RecoutStart);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_RECOUT_SIZE, Snap->Dscl0.RecoutSize);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_MPC_SIZE, Snap->Dscl0.MpcSize);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_SCL_MODE, Snap->Dscl0.SclMode);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_LB_DATA_FORMAT, Snap->Dscl0.LbDataFormat);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_LB_MEMORY_CTRL, Snap->Dscl0.LbMemoryCtrl);

    if (NT_SUCCESS(status)) status = PhxDcnRestoreHotswapPlane(Kmd, Dcn, Snap);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_HUBPREQ_DEBUG_DB, Snap->HubpreqDebugDb);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, Snap->DchubpCntl);
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteRqDlgTtuRegs(Kmd, Dcn, &Snap->RqDlgTtu,
                                         Snap->HubpretControl, Snap->DmdataVmCntl,
                                         Snap->DchubpCntl, TRUE);
    }

    status = PhxDcnFinishHotswapUpdate(Kmd, Dcn, status);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL0, Snap->GlobalCtrl0);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL1, Snap->GlobalCtrl1);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL2, Snap->GlobalCtrl2);
    if (NT_SUCCESS(status) && Snap->SurfaceControlWritten) {
        uint32_t restored;
        status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_SURFACE_CONTROL, &restored);
        if (NT_SUCCESS(status) && restored != Snap->SurfaceControl) {
            status = STATUS_DEVICE_DATA_ERROR;
        }
    }
    return status;
}

/* The inherited address stays live. Under the OTG lock, only change
 * selectors on the uncompressed surface that passed preflight. */
static NTSTATUS
PhxDcnSetHotswapSurface(_In_ const PHOENIX_KMD_STATE *Kmd,
                        _In_ const PHOENIX_DCN314_STATE *Dcn,
                        _Inout_ PHX_DCN_HOTSWAP_SNAPSHOT *Snap)
{
    uint32_t live;
    uint32_t linear;
    NTSTATUS status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_SURFACE_CONTROL, &live);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (live != Snap->SurfaceControl) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    linear = Bc250PhxDcn314LinearSurfaceControl(live);
    if (live != linear) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_SURFACE_CONTROL, linear);
        Snap->SurfaceControlWritten = NT_SUCCESS(status) ? TRUE : FALSE;
    }
    return status;
}

/* Atomically reset DPP0/DSCL0 to 1:1 bypass and reprogram HUBP0 viewport, pitch,
 * and native DML314 RQ/DLG/TTU registers under OTG0_MASTER_UPDATE_LOCK, then
 * verify VUPDATE latch + 1 active frame scanout with zero OPTC/HUBP underflow. */
static NTSTATUS
PhxDcnResetScalerToNativeBypass(_Inout_ BC250_DEVICE *Device,
                                _In_ const PHOENIX_KMD_STATE *Kmd,
                                _In_ const PHOENIX_DCN314_STATE *Dcn,
                                _In_ const BC250_PHX_DCN314_BYPASS_PLAN *Plan,
                                _In_ const BC250_PHX_DCN314_RQ_DLG_TTU_REGS *RqDlgTtu,
                                _Inout_ PHX_DCN_HOTSWAP_SNAPSHOT *Snap,
                                _Out_ BOOLEAN *OutHwMutated)
{
    NTSTATUS status;
    ULONG pitchVal;
    ULONG optcCtrl;
    ULONG hubpCntl;
    ULONG frameStart;
    ULONG frameNow;
    ULONG waited;
    BOOLEAN lockMut = FALSE;

    *OutHwMutated = FALSE;
    if (Device == NULL || Kmd == NULL || Dcn == NULL || Plan == NULL ||
        RqDlgTtu == NULL || Snap == NULL || Plan->Needed == 0u) {
        return STATUS_INVALID_PARAMETER;
    }

    /* 1. Power on DSCL LUT RAM before leaving full bypass if LUT_MEM_PWR_FORCE was set
     *    (Linux dcn10_dpp_dscl.c: dpp1_power_on_dscl). */
    if (Plan->NeedsDsclMemPowerOn != 0u) {
        ULONG pwrCtrl = Snap->Dscl0.MemPwrCtrl & ~BC250_PHX_DCN314_DSCL_LUT_MEM_PWR_FORCE_MASK;
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_DSCL_MEM_PWR_CTRL, pwrCtrl);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        *OutHwMutated = TRUE;
        waited = 0u;
        for (;;) {
            ULONG pwrSt = 0u;
            status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_DSCL_MEM_PWR_STATUS, &pwrSt);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            if ((pwrSt & BC250_PHX_DCN314_DSCL_LUT_MEM_PWR_STATE_MASK) == 0u) {
                break;
            }
            if (waited >= PHX_DCN_DSCL_PWR_POLL_MAX_US) {
                return STATUS_IO_TIMEOUT;
            }
            KeStallExecutionProcessor(5u);
            waited += 5u;
        }
    }

    /* 2. Disable OTG0 master-update-lock DB mode & acquire lock (bounded keepout retry). */
    status = PhxDcnAcquireOtg0LockPassive(Device, Kmd, Dcn, &lockMut);
    if (lockMut) {
        *OutHwMutated = TRUE;
    }
    if (!NT_SUCCESS(status)) {
        return status;
    }
    *OutHwMutated = TRUE;

    status = PhxDcnSetHotswapSurface(Kmd, Dcn, Snap);

    /* 3. Program DSCL0 1:1 bypass (dcn10_dpp_dscl.c: dpp1_dscl_set_scaler_manual_scale). */
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_DSCL_AUTOCAL, Plan->DsclAutocalReg);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_DSCL_CONTROL, Plan->DsclControlReg);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_RECOUT_START, Plan->RecoutStartReg);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_RECOUT_SIZE, Plan->RecoutSizeReg);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_MPC_SIZE, Plan->MpcSizeReg);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_SCL_MODE, Plan->SclModeVal);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_LB_DATA_FORMAT, Plan->LbDataFormatReg);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DSCL0_LB_MEMORY_CTRL, Plan->LbMemoryCtrlReg);

    /* 4. Program HUBP0 primary/secondary luma+chroma viewports, surface pitch, and
     *    native 1:1 DML314 RQ/DLG/TTU registers inside the same OTG0 lock. */
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_DIMENSION, Plan->ViewportDimReg);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_START, Plan->ViewportStartReg);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_SEC_VIEWPORT_DIMENSION, Plan->ViewportDimReg);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_SEC_VIEWPORT_START, Plan->ViewportStartReg);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_DIMENSION_C, Plan->ViewportDimReg);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_START_C, Plan->ViewportStartReg);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_SEC_VIEWPORT_DIMENSION_C, Plan->ViewportDimReg);
    if (NT_SUCCESS(status)) status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_SEC_VIEWPORT_START_C, Plan->ViewportStartReg);
    if (NT_SUCCESS(status)) {
        pitchVal = (Snap->SurfacePitch & ~BC250_PHX_DCN314_SURFACE_PITCH_MASK) |
                   (Plan->SurfacePitchVal & BC250_PHX_DCN314_SURFACE_PITCH_MASK);
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_SURFACE_PITCH, pitchVal);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteRqDlgTtuRegs(Kmd, Dcn, RqDlgTtu,
                                         Snap->HubpretControl, Snap->DmdataVmCntl,
                                         Snap->DchubpCntl, FALSE);
    }

    /* Clear sticky OPTC/HUBP underflow flags just before unlock so post-latch
     * verification detects any underflow induced by the expanded native bandwidth. */
    if (NT_SUCCESS(status)) {
        optcCtrl = 0u;
        if (NT_SUCCESS(PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_ODM0_OPTC_INPUT_GLOBAL_CONTROL, &optcCtrl))) {
            (void)PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_ODM0_OPTC_INPUT_GLOBAL_CONTROL,
                                  optcCtrl | BC250_PHX_DCN314_OPTC_UNDERFLOW_CLEAR);
        }
        hubpCntl = 0u;
        if (NT_SUCCESS(PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &hubpCntl))) {
            (void)PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL,
                                  hubpCntl | BC250_PHX_DCN314_DCHUBP_CNTL_UNDERFLOW_CLEAR_MASK);
        }
    }

    /* 5-6. Release the lock and wait for DSCL0 and HUBP0 to latch. */
    status = PhxDcnFinishHotswapUpdate(Kmd, Dcn, status);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* 7. Wait for one active frame boundary after latch and verify zero OPTC/HUBP underflow. */
    frameStart = 0u;
    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_STATUS_FRAME_COUNT, &frameStart);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    frameStart &= BC250_PHX_DCN314_OTG_FRAME_COUNT_MASK;
    waited = 0u;
    for (;;) {
        frameNow = 0u;
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_STATUS_FRAME_COUNT, &frameNow);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        if ((frameNow & BC250_PHX_DCN314_OTG_FRAME_COUNT_MASK) != frameStart) {
            break;
        }
        if (waited >= PHX_DCN_RESTORE_POLL_MAX_US) {
            return STATUS_IO_TIMEOUT;
        }
        KeStallExecutionProcessor(PHX_DCN_POLL_STEP_US);
        waited += PHX_DCN_POLL_STEP_US;
    }

    optcCtrl = 0u;
    hubpCntl = 0u;
    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_ODM0_OPTC_INPUT_GLOBAL_CONTROL, &optcCtrl);
    if (NT_SUCCESS(status)) {
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &hubpCntl);
    }
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if ((optcCtrl & (BC250_PHX_DCN314_OPTC_UNDERFLOW_OCCURRED_STATUS |
                     BC250_PHX_DCN314_OPTC_UNDERFLOW_OCCURRED_CURRENT)) != 0u ||
        (hubpCntl & BC250_PHX_DCN314_DCHUBP_CNTL_UNDERFLOW_STATUS_MASK) != 0u) {
        GuardLog("phx-dcn314: hot-swap post-latch UNDERFLOW detected optc=0x%08X hubp=0x%08X",
                 optcCtrl, hubpCntl);
        return STATUS_DEVICE_DATA_ERROR;
    }
    return STATUS_SUCCESS;
}

static void
PhxDcnCopyDmlRqDlgTtu(_In_ const NagiPhxDmlRqDlgTtu *Src,
                      _Out_ BC250_PHX_DCN314_RQ_DLG_TTU_IN *Dst)
{
    RtlZeroMemory(Dst, sizeof(*Dst));
    Dst->Plane1BaseAddress = Src->plane1_base_address;
    Dst->DrqExpansionMode = Src->drq_expansion_mode;
    Dst->PrqExpansionMode = Src->prq_expansion_mode;
    Dst->MrqExpansionMode = Src->mrq_expansion_mode;
    Dst->CrqExpansionMode = Src->crq_expansion_mode;
    Dst->RqLChunkSize = Src->rq_l_chunk_size;
    Dst->RqLMinChunkSize = Src->rq_l_min_chunk_size;
    Dst->RqLMetaChunkSize = Src->rq_l_meta_chunk_size;
    Dst->RqLMinMetaChunkSize = Src->rq_l_min_meta_chunk_size;
    Dst->RqLDpteGroupSize = Src->rq_l_dpte_group_size;
    Dst->RqLMpteGroupSize = Src->rq_l_mpte_group_size;
    Dst->RqLSwathHeight = Src->rq_l_swath_height;
    Dst->RqLPteRowHeightLinear = Src->rq_l_pte_row_height_linear;
    Dst->RqCChunkSize = Src->rq_c_chunk_size;
    Dst->RqCMinChunkSize = Src->rq_c_min_chunk_size;
    Dst->RqCMetaChunkSize = Src->rq_c_meta_chunk_size;
    Dst->RqCMinMetaChunkSize = Src->rq_c_min_meta_chunk_size;
    Dst->RqCDpteGroupSize = Src->rq_c_dpte_group_size;
    Dst->RqCSwathHeight = Src->rq_c_swath_height;
    Dst->RqCPteRowHeightLinear = Src->rq_c_pte_row_height_linear;

    Dst->RefcycHBlankEnd = Src->refcyc_h_blank_end;
    Dst->DlgVblankEnd = Src->dlg_vblank_end;
    Dst->MinDstYNextStart = Src->min_dst_y_next_start;
    Dst->RefcycPerHtotal = Src->refcyc_per_htotal;
    Dst->RefcycXAfterScaler = Src->refcyc_x_after_scaler;
    Dst->DstYAfterScaler = Src->dst_y_after_scaler;
    Dst->RefFreqToPixFreq = Src->ref_freq_to_pix_freq;
    Dst->DstYPrefetch = Src->dst_y_prefetch;
    Dst->VratioPrefetch = Src->vratio_prefetch;
    Dst->VratioPrefetchC = Src->vratio_prefetch_c;
    Dst->DstYPerVmVblank = Src->dst_y_per_vm_vblank;
    Dst->DstYPerRowVblank = Src->dst_y_per_row_vblank;
    Dst->RefcycPerPteGroupVblankL = Src->refcyc_per_pte_group_vblank_l;
    Dst->RefcycPerPteGroupVblankC = Src->refcyc_per_pte_group_vblank_c;
    Dst->RefcycPerMetaChunkVblankL = Src->refcyc_per_meta_chunk_vblank_l;
    Dst->RefcycPerMetaChunkVblankC = Src->refcyc_per_meta_chunk_vblank_c;
    Dst->DstYPerVmFlip = Src->dst_y_per_vm_flip;
    Dst->DstYPerRowFlip = Src->dst_y_per_row_flip;
    Dst->RefcycPerPteGroupFlipL = Src->refcyc_per_pte_group_flip_l;
    Dst->RefcycPerMetaChunkFlipL = Src->refcyc_per_meta_chunk_flip_l;
    Dst->DstYPerPteRowNomL = Src->dst_y_per_pte_row_nom_l;
    Dst->RefcycPerPteGroupNomL = Src->refcyc_per_pte_group_nom_l;
    Dst->DstYPerPteRowNomC = Src->dst_y_per_pte_row_nom_c;
    Dst->RefcycPerPteGroupNomC = Src->refcyc_per_pte_group_nom_c;
    Dst->DstYPerMetaRowNomL = Src->dst_y_per_meta_row_nom_l;
    Dst->RefcycPerMetaChunkNomL = Src->refcyc_per_meta_chunk_nom_l;
    Dst->DstYPerMetaRowNomC = Src->dst_y_per_meta_row_nom_c;
    Dst->RefcycPerMetaChunkNomC = Src->refcyc_per_meta_chunk_nom_c;
    Dst->RefcycPerLineDeliveryPreL = Src->refcyc_per_line_delivery_pre_l;
    Dst->RefcycPerLineDeliveryPreC = Src->refcyc_per_line_delivery_pre_c;
    Dst->RefcycPerLineDeliveryL = Src->refcyc_per_line_delivery_l;
    Dst->RefcycPerLineDeliveryC = Src->refcyc_per_line_delivery_c;
    Dst->RefcycPerVmDmdata = Src->refcyc_per_vm_dmdata;
    Dst->VreadyAtOrAfterVsync = Src->vready_at_or_after_vsync;

    Dst->QosLevelLowWm = Src->qos_level_low_wm;
    Dst->QosLevelHighWm = Src->qos_level_high_wm;
    Dst->MinTtuVblank = Src->min_ttu_vblank;
    Dst->QosLevelFlip = Src->qos_level_flip;
    Dst->RefcycPerReqDeliveryL = Src->refcyc_per_req_delivery_l;
    Dst->RefcycPerReqDeliveryPreL = Src->refcyc_per_req_delivery_pre_l;
    Dst->QosLevelFixedL = Src->qos_level_fixed_l;
    Dst->QosRampDisableL = Src->qos_ramp_disable_l;
    Dst->RefcycPerReqDeliveryC = Src->refcyc_per_req_delivery_c;
    Dst->RefcycPerReqDeliveryPreC = Src->refcyc_per_req_delivery_pre_c;
    Dst->QosLevelFixedC = Src->qos_level_fixed_c;
    Dst->QosRampDisableC = Src->qos_ramp_disable_c;
    Dst->RefcycPerReqDeliveryCur0 = Src->refcyc_per_req_delivery_cur0;
    Dst->RefcycPerReqDeliveryPreCur0 = Src->refcyc_per_req_delivery_pre_cur0;
    Dst->QosLevelFixedCur0 = Src->qos_level_fixed_cur0;
    Dst->QosRampDisableCur0 = Src->qos_ramp_disable_cur0;
    Dst->RefcycPerReqDeliveryPreCur1 = Src->refcyc_per_req_delivery_pre_cur1;
}

static NTSTATUS
PhxDcnReadNativePlane(_In_ const PHOENIX_KMD_STATE *Kmd,
                      _In_ const PHOENIX_DCN314_STATE *Dcn,
                      uint32_t PreviousControl,
                      _Inout_ BC250_PHX_DCN314_PREFLIGHT_PIPE *Pipe)
{
    NTSTATUS status = PhxDcnReadPipeU32(Kmd, Dcn, 0u, BC250_PHX_DCN314_HUBPREQ0_SURFACE_CONTROL,
                                        &Pipe->SurfaceControl);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (Pipe->SurfaceControl != Bc250PhxDcn314LinearSurfaceControl(PreviousControl)) {
        GuardLog("phx-dcn314: native surface readback mismatch (old=%08X read=%08X)",
                 PreviousControl, Pipe->SurfaceControl);
        return STATUS_DEVICE_DATA_ERROR;
    }
    status = PhxDcnReadPipeU32(Kmd, Dcn, 0u, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_START, &Pipe->ViewportStart);
    if (NT_SUCCESS(status)) status = PhxDcnReadPipeU32(Kmd, Dcn, 0u, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_DIMENSION, &Pipe->ViewportDim);
    if (NT_SUCCESS(status)) status = PhxDcnReadPipeU32(Kmd, Dcn, 0u, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &Pipe->DchubpCntl);
    if (NT_SUCCESS(status)) status = PhxDcnReadPipeU32(Kmd, Dcn, 0u, BC250_PHX_DCN314_HUBPREQ0_SURFACE_PITCH, &Pipe->SurfacePitch);
    if (NT_SUCCESS(status)) status = PhxDcnReadPipeU32(Kmd, Dcn, 0u, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL, &Pipe->FlipControl);
    if (NT_SUCCESS(status)) status = PhxDcnReadPipeU32(Kmd, Dcn, 0u, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI, &Pipe->EarliestInuseHi1);
    if (NT_SUCCESS(status)) status = PhxDcnReadPipeU32(Kmd, Dcn, 0u, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE, &Pipe->EarliestInuseLo);
    if (NT_SUCCESS(status)) status = PhxDcnReadPipeU32(Kmd, Dcn, 0u, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI, &Pipe->EarliestInuseHi2);
    return status;
}

static NTSTATUS
PhxDcnPerformHotswapNativeReset(_Inout_ BC250_DEVICE *Device,
                                _Inout_ PHOENIX_KMD_STATE *Kmd,
                                _Inout_ PHOENIX_DCN314_STATE *Dcn,
                                _In_ const BC250_PHX_DCN314_OTG_REGS *OtgRegs,
                                _In_ const BC250_PHX_DCN314_OTG_TIMING *OtgTiming,
                                _In_ const BC250_PHX_DCN314_PREFLIGHT_OUT *InheritedOut,
                                _Inout_ BC250_PHX_DCN314_PREFLIGHT_IN *PfIn,
                                _Inout_ BC250_PHX_DCN314_DSCL_REGS *Dscl0)
{
    PHX_DCN_HOTSWAP_WORK *work;
    BC250_PHX_DCN314_PREFLIGHT_IN *pfCheck = NULL;
    BC250_PHX_DCN314_PREFLIGHT_OUT pfCheckOut;
    uint32_t resCount = 0u;
    uint32_t boCount = 0u;
    uint32_t i;
    ULONG globalTimer = 0u;
    uint32_t dchubRefclkKhz;
    ULONGLONG basePixelHz;
    size_t wsSize;
    void *dmlWs = NULL;
    XSTATE_SAVE xsave;
    int dmlRc;
    BOOLEAN postMismatch;
    PVOID stagedFb = NULL;
    SIZE_T stagedFbLen = 0u;
    ULONG stagedProtect = 0u;
    BOOLEAN hwMutated = FALSE;
    KIRQL boIrql;
    NTSTATUS status;

    work = (PHX_DCN_HOTSWAP_WORK *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*work), PHOENIX_KMD_TAG);
    if (work == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    if (!Bc250PhxDcn314PlanNativeBypass(&PfIn->Pipes[0],
                                        Dscl0,
                                        OtgTiming,
                                        (uint64_t)Device->VramMcBase,
                                        (uint64_t)Device->VramLength,
                                        (uint64_t)Device->VramTopReserved,
                                        &work->Plan)) {
        Dcn->PreflightReason = BC250_PHX_DCN314_PF_ERR_PRIMARY_BOUNDS;
        GuardLog("phx-dcn314: hot-swap native bypass planner refused (usable vram / geometry)");
        ExFreePoolWithTag(work, PHOENIX_KMD_TAG);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (work->Plan.Needed == 0u) {
        ExFreePoolWithTag(work, PHOENIX_KMD_TAG);
        return STATUS_SUCCESS;
    }

    /* C1: Verify zero overlap of BOTH PRIMARY and EARLIEST_INUSE native spans against
     * usable VRAM, ALL active/quarantined VRAM BOs in Kmd->BoLedger, and ALL non-self
     * Kmd->Inventory.reserved_ranges before touching hardware or mapping memory. */
    for (i = 0u; i < Kmd->Inventory.reserved_range_count && i < NAGI_PHX_MAX_RESERVED; i++) {
        work->ReservedSpans[resCount].Start = Kmd->Inventory.reserved_ranges[i].start;
        work->ReservedSpans[resCount].Size = Kmd->Inventory.reserved_ranges[i].size;
        resCount++;
    }
    KeAcquireSpinLock(&Kmd->BoLock, &boIrql);
    for (i = 0u; i < BC250_PHX_HOST_MAX_BOS; i++) {
        const BC250_PHX_HOST_BO_ENTRY *e = &Kmd->BoLedger.Entries[i];
        if (e->State != BC250_PHX_BO_SLOT_FREE &&
            e->Domain == BC250_PHX_DMA_DOMAIN_VRAM &&
            e->Bo.size != 0ULL) {
            work->ActiveVramBos[boCount].Start = e->Bo.gpu_mc_addr;
            work->ActiveVramBos[boCount].Size = e->Bo.size;
            boCount++;
        }
    }
    KeReleaseSpinLock(&Kmd->BoLock, boIrql);

    if (!Bc250PhxDcn314CheckNativeSpanClear(InheritedOut->PrimaryAddr,
                                            InheritedOut->FetchSpanBytes,
                                            work->Plan.FetchSpanBytes,
                                            (uint64_t)Device->VramMcBase,
                                            (uint64_t)Device->VramLength,
                                            (uint64_t)Device->VramTopReserved,
                                            work->ReservedSpans,
                                            resCount,
                                            work->ActiveVramBos,
                                            boCount) ||
        !Bc250PhxDcn314CheckNativeSpanClear(InheritedOut->EarliestInuseAddr,
                                            InheritedOut->FetchSpanBytes,
                                            work->Plan.FetchSpanBytes,
                                            (uint64_t)Device->VramMcBase,
                                            (uint64_t)Device->VramLength,
                                            (uint64_t)Device->VramTopReserved,
                                            work->ReservedSpans,
                                            resCount,
                                            work->ActiveVramBos,
                                            boCount)) {
        Dcn->PreflightReason = BC250_PHX_DCN314_PF_ERR_PRIMARY_BOUNDS;
        GuardLog("phx-dcn314: hot-swap native reset refused (C1 overlap/usable-vram) pri=0x%llX inuse=0x%llX span=0x%llX",
                 (ULONGLONG)InheritedOut->PrimaryAddr, (ULONGLONG)InheritedOut->EarliestInuseAddr,
                 (ULONGLONG)work->Plan.FetchSpanBytes);
        GuardLog("phx-dcn314: hot-swap native reset refused (C1) top_res=0x%llX bos=%u res=%u",
                 (ULONGLONG)Device->VramTopReserved, boCount, resCount);
        ExFreePoolWithTag(work, PHOENIX_KMD_TAG);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    postMismatch = (Device->Post.Width != OtgTiming->HActive ||
                    Device->Post.Height != OtgTiming->VActive ||
                    Device->Post.Pitch != work->Plan.PitchBytes) ? TRUE : FALSE;

    if (postMismatch && Device->Post.PhysicAddress.QuadPart != 0LL) {
        ULONGLONG postPhys = (ULONGLONG)Device->Post.PhysicAddress.QuadPart;
        ULONGLONG bar0Phys = (ULONGLONG)Device->Bar0Physical.QuadPart;
        ULONGLONG bar0Len = (ULONGLONG)Device->Bar0Length;
        ULONGLONG vramPhys = (ULONGLONG)Device->VramPhysical.QuadPart;
        uint64_t postMc = 0ULL;

        if (!Device->VramEnabled ||
            !Bc250PhxDcn314CheckPostPhysNativeClear(postPhys,
                                                    bar0Phys,
                                                    bar0Len,
                                                    vramPhys,
                                                    (uint64_t)Device->VramMcBase,
                                                    (uint64_t)Device->VramLength,
                                                    (uint64_t)Device->VramTopReserved,
                                                    InheritedOut->FetchSpanBytes,
                                                    work->Plan.FetchSpanBytes,
                                                    work->ReservedSpans,
                                                    resCount,
                                                    work->ActiveVramBos,
                                                    boCount,
                                                    &postMc)) {
            Dcn->PreflightReason = BC250_PHX_DCN314_PF_ERR_PRIMARY_BOUNDS;
            GuardLog("phx-dcn314: hot-swap reset refused: POST overlaps/exceeds usable VRAM for %ux%u span=0x%llX",
                     OtgTiming->HActive, OtgTiming->VActive, (ULONGLONG)work->Plan.FetchSpanBytes);
            GuardLog("phx-dcn314: POST phys=0x%llX (bar0=0x%llX/0x%llX vram=0x%llX mc=0x%llX)",
                     postPhys, bar0Phys, bar0Len, vramPhys, (ULONGLONG)postMc);
            ExFreePoolWithTag(work, PHOENIX_KMD_TAG);
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }
    }

    /* H1: Compute native 1:1 DML314 RQ/DLG/TTU register values BEFORE touching HW. */
    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_DCHUBBUB_GLOBAL_TIMER_CNTL, &globalTimer);
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(work, PHOENIX_KMD_TAG);
        return status;
    }
    dchubRefclkKhz = Bc250PhxDcn314DecodeDchubRefclkKhz((uint32_t)globalTimer);
    basePixelHz = PhxDcnComputePixelHzFromTiming(Dcn, OtgTiming, NULL);

    work->DmlIn.h_active = OtgTiming->HActive;
    work->DmlIn.v_active = OtgTiming->VActive;
    work->DmlIn.h_total = OtgTiming->HTotal;
    work->DmlIn.v_total = OtgTiming->VTotal;
    work->DmlIn.h_blank_start = (OtgRegs->HBlankStartEnd & BC250_PHX_DCN314_OTG_H_BLANK_START_MASK) >>
                                BC250_PHX_DCN314_OTG_H_BLANK_START_SHIFT;
    work->DmlIn.h_blank_end = (OtgRegs->HBlankStartEnd & BC250_PHX_DCN314_OTG_H_BLANK_END_MASK) >>
                              BC250_PHX_DCN314_OTG_H_BLANK_END_SHIFT;
    work->DmlIn.v_blank_start = (OtgRegs->VBlankStartEnd & BC250_PHX_DCN314_OTG_V_BLANK_START_MASK) >>
                                BC250_PHX_DCN314_OTG_V_BLANK_START_SHIFT;
    work->DmlIn.v_blank_end = (OtgRegs->VBlankStartEnd & BC250_PHX_DCN314_OTG_V_BLANK_END_MASK) >>
                              BC250_PHX_DCN314_OTG_V_BLANK_END_SHIFT;
    work->DmlIn.h_sync_width = OtgTiming->HSyncWidth;
    work->DmlIn.v_sync_width = OtgTiming->VSyncWidth;
    work->DmlIn.pixel_clock_khz = (uint32_t)((basePixelHz + 500ULL) / 1000ULL);
    work->DmlIn.pitch_pixels = work->Plan.PitchPixels;
    work->DmlIn.bpp = 32u;
    work->DmlIn.rotation_deg = 0u;
    work->DmlIn.dram_channels = 4u;
    work->DmlIn.dram_width_bits = 32u;

    wsSize = nagi_phx_dml314_workspace_size();
    if (wsSize == 0u) {
        ExFreePoolWithTag(work, PHOENIX_KMD_TAG);
        return STATUS_INVALID_DEVICE_STATE;
    }
    dmlWs = ExAllocatePool2(POOL_FLAG_NON_PAGED, wsSize, PHOENIX_KMD_TAG);
    if (dmlWs == NULL) {
        ExFreePoolWithTag(work, PHOENIX_KMD_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(&xsave, sizeof(xsave));
    status = KeSaveExtendedProcessorState(XSTATE_MASK_LEGACY_SSE, &xsave);
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(dmlWs, PHOENIX_KMD_TAG);
        ExFreePoolWithTag(work, PHOENIX_KMD_TAG);
        return status;
    }
    dmlRc = nagi_phx_dml314_calc_rq_dlg_ttu(dmlWs, wsSize, &work->DmlIn, dchubRefclkKhz,
                                            &work->DmlOut, &work->DmlRegs);
    KeRestoreExtendedProcessorState(&xsave);
    ExFreePoolWithTag(dmlWs, PHOENIX_KMD_TAG);
    dmlWs = NULL;

    if (dmlRc != 0 || work->DmlOut.supported == 0u) {
        GuardLog("phx-dcn314: hot-swap dml314 RQ/DLG/TTU refused rc=%d sup=%u pclk=%u ref=%u",
                 dmlRc, work->DmlOut.supported, work->DmlIn.pixel_clock_khz, dchubRefclkKhz);
        ExFreePoolWithTag(work, PHOENIX_KMD_TAG);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    PhxDcnCopyDmlRqDlgTtu(&work->DmlRegs, &work->EncIn);
    if (!Bc250PhxDcn314EncodeRqDlgTtu(&work->EncIn, &work->EncRegs)) {
        GuardLog("phx-dcn314: hot-swap RQ/DLG/TTU encode refused");
        ExFreePoolWithTag(work, PHOENIX_KMD_TAG);
        return STATUS_DEVICE_DATA_ERROR;
    }

    /* H2: Capture full pre-reset register snapshot BEFORE touching HW. */
    status = PhxDcnCaptureHotswapSnapshot(Kmd, Dcn, PfIn->Pipes[0].SurfaceControl, &work->Snap);
    if (!NT_SUCCESS(status)) {
        GuardLog("phx-dcn314: hot-swap pre-reset snapshot read failed 0x%08X", (ULONG)status);
        ExFreePoolWithTag(work, PHOENIX_KMD_TAG);
        return status;
    }

    /* H2: Pre-stage expanded Framebuffer mapping BEFORE mutating live HW so a
     * mapping failure never mutates HW or leaves Device->Framebuffer == NULL. */
    if (postMismatch && Device->Post.PhysicAddress.QuadPart != 0LL) {
        stagedFbLen = (SIZE_T)work->Plan.PitchBytes * (SIZE_T)OtgTiming->VActive;
        stagedProtect = (Device->FramebufferCacheProtect != 0u)
                            ? Device->FramebufferCacheProtect
                            : PAGE_WRITECOMBINE;
        stagedFb = MmMapIoSpaceEx(Device->Post.PhysicAddress, stagedFbLen,
                                  PAGE_READWRITE | stagedProtect);
        if (stagedFb == NULL) {
            GuardLog("phx-dcn314: hot-swap staged framebuffer map (%llu B, prot=0x%X) failed; zero HW touch",
                     (ULONGLONG)stagedFbLen, stagedProtect);
            ExFreePoolWithTag(work, PHOENIX_KMD_TAG);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    pfCheck = (BC250_PHX_DCN314_PREFLIGHT_IN *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*pfCheck), PHOENIX_KMD_TAG);
    if (pfCheck == NULL) {
        if (stagedFb != NULL) {
            MmUnmapIoSpace(stagedFb, stagedFbLen);
        }
        ExFreePoolWithTag(work, PHOENIX_KMD_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    *pfCheck = *PfIn;

    /* Mutate HW atomically under OTG0_MASTER_UPDATE_LOCK (DSCL0 + HUBP0 + RQ/DLG/TTU). */
    status = PhxDcnResetScalerToNativeBypass(Device, Kmd, Dcn, &work->Plan,
                                             &work->EncRegs, &work->Snap, &hwMutated);

    if (NT_SUCCESS(status)) {
        status = PhxDcnReadNativePlane(Kmd, Dcn, work->Snap.SurfaceControl, &pfCheck->Pipes[0]);
    }
    if (NT_SUCCESS(status)) status = PhxDcnReadDscl0Regs(Kmd, Dcn, Dscl0);

    if (NT_SUCCESS(status)) {
        pfCheck->ExpectedWidth = OtgTiming->HActive;
        pfCheck->ExpectedHeight = OtgTiming->VActive;
        RtlZeroMemory(&pfCheckOut, sizeof(pfCheckOut));
        if (!Bc250PhxDcn314DecodePreflight(
                pfCheck,
                (uint64_t)Device->VramMcBase,
                (uint64_t)Device->VramLength,
                BC250_PHX_DCN314_PREFLIGHT_STRICT_LINEAR | BC250_PHX_DCN314_PREFLIGHT_CHECK_FB_LOC,
                &pfCheckOut) ||
            pfCheckOut.ViewportXStart != 0u || pfCheckOut.ViewportYStart != 0u ||
            pfCheckOut.PixelFormat != BC250_PHX_DCN314_PIXEL_FMT_ARGB8888 ||
            pfCheckOut.PitchBytes != work->Plan.PitchBytes) {
            Dcn->PreflightReason = (pfCheckOut.Reason != 0u) ? pfCheckOut.Reason : BC250_PHX_DCN314_PF_ERR_VIEWPORT;
            GuardLog("phx-dcn314: hot-swap post-reset preflight failed reason=%u %ux%u pitch=%u",
                     Dcn->PreflightReason, pfCheckOut.Width, pfCheckOut.Height, pfCheckOut.PitchBytes);
            status = STATUS_DEVICE_DATA_ERROR;
        }
    }

    if (!NT_SUCCESS(status)) {
        if (stagedFb != NULL) {
            MmUnmapIoSpace(stagedFb, stagedFbLen);
        }
        if (hwMutated) {
            NTSTATUS rbStatus = PhxDcnRollbackHotswapSnapshot(Device, Kmd, Dcn, &work->Snap);
            if (!NT_SUCCESS(rbStatus)) {
                Dcn->FatalStartMutation = TRUE;
                Dcn->HwAccessLost = TRUE;
                GuardLog("phx-dcn314: FATAL hot-swap rollback failed (0x%08X) after err 0x%08X",
                         (ULONG)rbStatus, (ULONG)status);
            } else {
                GuardLog("phx-dcn314: hot-swap failed (0x%08X); hardware rolled back cleanly to pre-reset state",
                         (ULONG)status);
            }
        }
        ExFreePoolWithTag(pfCheck, PHOENIX_KMD_TAG);
        ExFreePoolWithTag(work, PHOENIX_KMD_TAG);
        return status;
    }

    /* Commit verified post-reset state and atomically install staged Framebuffer. */
    *PfIn = *pfCheck;
    ExFreePoolWithTag(pfCheck, PHOENIX_KMD_TAG);

    if (stagedFb != NULL) {
        DXGK_DISPLAY_INFORMATION savedPost = Device->Post;
        DisplayUnmapFramebuffer(Device);
        Device->Framebuffer = stagedFb;
        Device->FramebufferLength = stagedFbLen;
        Device->FramebufferCacheProtect = stagedProtect;
        Device->Post.Width = (UINT)OtgTiming->HActive;
        Device->Post.Height = (UINT)OtgTiming->VActive;
        Device->Post.Pitch = (UINT)work->Plan.PitchBytes;
        GuardLog("phx-dcn314: hot-swap POST geometry synced %ux%u(pitch=%u) -> %ux%u(pitch=%u)",
                 savedPost.Width, savedPost.Height, savedPost.Pitch,
                 Device->Post.Width, Device->Post.Height, Device->Post.Pitch);
    }

    GuardLog("phx-dcn314: hot-swap native reset OK %ux%u(pitch=%u,scl=%u) -> %ux%u(pitch=%u,scl=%u) dml(lvl=%u ref=%u kHz)",
             InheritedOut->Width, InheritedOut->Height, InheritedOut->PitchBytes,
             (ULONG)(work->Snap.Dscl0.SclMode & BC250_PHX_DCN314_DSCL_MODE_MASK),
             OtgTiming->HActive, OtgTiming->VActive, work->Plan.PitchBytes,
             (ULONG)(Dscl0->SclMode & BC250_PHX_DCN314_DSCL_MODE_MASK),
             work->DmlOut.voltage_level, dchubRefclkKhz);

    ExFreePoolWithTag(work, PHOENIX_KMD_TAG);
    return STATUS_SUCCESS;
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

BOOLEAN
PhoenixDcn314HasFatalMutation(_In_ const BC250_DEVICE *Device)
{
    const PHOENIX_DCN314_STATE *dcn = PhxDcnState(Device);
    return (dcn != NULL && dcn->FatalStartMutation) ? TRUE : FALSE;
}

typedef struct _PHX_DCN_START_SCRATCH {
    BC250_PHX_DCN314_PREFLIGHT_IN PfIn;
    BC250_PHX_DCN314_PREFLIGHT_OUT PfOut;
    BC250_PHX_DCN314_PREFLIGHT_IN PfTmp;
    BC250_PHX_DCN314_PREFLIGHT_OUT PfTmpOut;
} PHX_DCN_START_SCRATCH;

typedef struct _PHX_DCN_INITIAL_OTG {
    BC250_PHX_DCN314_OTG_REGS Regs;
    uint32_t VTotalMin;
    uint32_t VTotalMax;
    uint32_t VTotalControl;
    uint32_t Keepout;
} PHX_DCN_INITIAL_OTG;

/* Initial state at PASSIVE_LEVEL only. Polarity and disabled limits can be
 * zero. Reject the all-ones value used by the scan loss check. */
static NTSTATUS
PhxDcnReadInitialOtgWord(_In_ const PHOENIX_KMD_STATE *Kmd,
                         _In_ const PHOENIX_DCN314_STATE *Dcn,
                         ULONG Otg,
                         ULONG Reg0Off,
                         _Out_ uint32_t *Value)
{
    ULONG raw = 0u;
    NTSTATUS status = PhxDcnReadOtg(Kmd, Dcn, Otg, Reg0Off, &raw);

    if (NT_SUCCESS(status) && raw == 0xFFFFFFFFu) {
        status = STATUS_DEVICE_DATA_ERROR;
    }
    if (!NT_SUCCESS(status)) {
        *Value = 0u;
        GuardLog("phx-dcn314: start refused: otg%u register=0x%X status=0x%08X",
                 Otg, Reg0Off, (ULONG)status);
        return status;
    }
    *Value = (uint32_t)raw;
    return STATUS_SUCCESS;
}

static NTSTATUS
PhxDcnReadInitialTiming(_In_ const PHOENIX_KMD_STATE *Kmd,
                        _In_ const PHOENIX_DCN314_STATE *Dcn,
                        _Inout_ PHX_DCN_INITIAL_OTG *Otg)
{
    const struct {
        ULONG Reg;
        uint32_t *Value;
    } required[] = {
        {BC250_PHX_DCN314_OTG0_H_TOTAL, &Otg->Regs.HTotal},
        {BC250_PHX_DCN314_OTG0_H_BLANK_START_END, &Otg->Regs.HBlankStartEnd},
        {BC250_PHX_DCN314_OTG0_H_SYNC_A, &Otg->Regs.HSyncA},
        {BC250_PHX_DCN314_OTG0_H_SYNC_A_CNTL, &Otg->Regs.HSyncACntl},
        {BC250_PHX_DCN314_OTG0_V_TOTAL, &Otg->Regs.VTotal},
        {BC250_PHX_DCN314_OTG0_V_TOTAL_MIN, &Otg->VTotalMin},
        {BC250_PHX_DCN314_OTG0_V_TOTAL_MAX, &Otg->VTotalMax},
        {BC250_PHX_DCN314_OTG0_V_TOTAL_CONTROL, &Otg->VTotalControl},
        {BC250_PHX_DCN314_OTG0_V_BLANK_START_END, &Otg->Regs.VBlankStartEnd},
        {BC250_PHX_DCN314_OTG0_V_SYNC_A, &Otg->Regs.VSyncA},
        {BC250_PHX_DCN314_OTG0_V_SYNC_A_CNTL, &Otg->Regs.VSyncACntl}
    };
    ULONG i;
    ULONG otgPos = 0u, otgFrame = 0u, otgDbuf = 0u, otgGss = 0u, otgLock = 0u;
    NTSTATUS status;

    for (i = 0u; i < sizeof(required) / sizeof(required[0]); ++i) {
        status = PhxDcnReadInitialOtgWord(Kmd, Dcn, 0u, required[i].Reg, required[i].Value);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    /* Only these five samples are diagnostic. Stop can restore the keepout. */
    (void)PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_STATUS_POSITION, &otgPos);
    (void)PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_STATUS_FRAME_COUNT, &otgFrame);
    (void)PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_DOUBLE_BUFFER_CONTROL, &otgDbuf);
    (void)PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS, &otgGss);
    (void)PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK, &otgLock);
    status = PhxDcnReadInitialOtgWord(Kmd, Dcn, 0u, BC250_PHX_DCN314_OTG0_VUPDATE_KEEPOUT, &Otg->Keepout);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    GuardLog("phx-dcn314: otg0 htot=0x%08X hblk=0x%08X hsync=0x%08X/%08X vtot=0x%08X vblk=0x%08X vsync=0x%08X/%08X",
             Otg->Regs.HTotal, Otg->Regs.HBlankStartEnd, Otg->Regs.HSyncA, Otg->Regs.HSyncACntl,
             Otg->Regs.VTotal, Otg->Regs.VBlankStartEnd, Otg->Regs.VSyncA, Otg->Regs.VSyncACntl);
    GuardLog("phx-dcn314: otg0 vmin=0x%08X vmax=0x%08X vctrl=0x%08X pos=0x%08X frame=0x%08X",
             Otg->VTotalMin, Otg->VTotalMax, Otg->VTotalControl, otgPos, otgFrame);
    GuardLog("phx-dcn314: otg0 dbuf=0x%08X gss=0x%08X lock=0x%08X keepout=0x%08X", otgDbuf, otgGss, otgLock, Otg->Keepout);
    return STATUS_SUCCESS;
}

static NTSTATUS
PhxDcnReadInitialDisplay(_In_ const PHOENIX_KMD_STATE *Kmd,
                         _In_ const PHOENIX_DCN314_STATE *Dcn,
                         _Inout_ BC250_PHX_DCN314_PREFLIGHT_IN *Input,
                         _Inout_ PHX_DCN_INITIAL_OTG *Otg)
{
    ULONG pipe;
    NTSTATUS status;

    for (pipe = 0u; pipe < BC250_PHX_DCN314_HUBP_COUNT; pipe++) {
        BC250_PHX_DCN314_PREFLIGHT_PIPE *p = &Input->Pipes[pipe];
        ULONG flipInt = 0u;

        (void)PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBP0_DCSURF_SURFACE_CONFIG, &p->SurfaceConfig);
        (void)PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBP0_DCSURF_ADDR_CONFIG, &p->AddrConfig);
        (void)PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBP0_DCSURF_TILING_CONFIG, &p->TilingConfig);
        (void)PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_START, &p->ViewportStart);
        (void)PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_DIMENSION, &p->ViewportDim);
        (void)PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &p->DchubpCntl);
        (void)PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_SURFACE_PITCH, &p->SurfacePitch);
        (void)PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_VMID_SETTINGS_0, &p->VmidSettings0);
        (void)PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR, &p->PrimaryAddrLo);
        (void)PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR_HI, &p->PrimaryAddrHi);
        (void)PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_META_ADDR, &p->MetaAddrLo);
        (void)PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_META_ADDR_HI, &p->MetaAddrHi);
        status = PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_SURFACE_CONTROL, &p->SurfaceControl);
        if (!NT_SUCCESS(status) && pipe == 0u) {
            return status;
        }
        (void)PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL, &p->FlipControl);
        (void)PhxDcnReadPipe(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_SURFACE_FLIP_INTERRUPT, &flipInt);
        (void)PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI, &p->EarliestInuseHi1);
        (void)PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE, &p->EarliestInuseLo);
        (void)PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI, &p->EarliestInuseHi2);
        (void)PhxDcnReadPipeU32(Kmd, Dcn, pipe, BC250_PHX_DCN314_CURSOR0_0_CURSOR_CONTROL, &p->CursorControl);
        /* An unreadable peer must not look like a disabled OTG. */
        status = PhxDcnReadInitialOtgWord(Kmd, Dcn, pipe, BC250_PHX_DCN314_OTG0_CONTROL, &p->OtgControl);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        GuardLog("phx-dcn314: pipe%u cfg=0x%08X addr=0x%08X tile=0x%08X vp=0x%08X/0x%08X cntl=0x%08X pitch=0x%08X vmid=0x%08X",
                 pipe, p->SurfaceConfig, p->AddrConfig, p->TilingConfig,
                 p->ViewportStart, p->ViewportDim, p->DchubpCntl, p->SurfacePitch, p->VmidSettings0);
        GuardLog("phx-dcn314: pipe%u pri=0x%04X_%08X inuse=0x%08X_%08X(hi2=0x%08X) meta=0x%04X_%08X",
                 pipe, p->PrimaryAddrHi, p->PrimaryAddrLo, p->EarliestInuseHi1, p->EarliestInuseLo,
                 p->EarliestInuseHi2, p->MetaAddrHi, p->MetaAddrLo);
        GuardLog("phx-dcn314: pipe%u sctrl=0x%08X fctrl=0x%08X fint=0x%08X cur=0x%08X otg=0x%08X",
                 pipe, p->SurfaceControl, p->FlipControl, flipInt, p->CursorControl, p->OtgControl);
    }
    Otg->Regs.OtgControl = Input->Pipes[0].OtgControl;
    return PhxDcnReadInitialTiming(Kmd, Dcn, Otg);
}

NTSTATUS
PhoenixDcn314Start(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    PHX_DCN_START_SCRATCH *scratch;
    uint32_t dmuSeg1;
    uint32_t dmuSeg2;
    uint32_t mp1Seg0;
    PHX_DCN_INITIAL_OTG otg;
    BC250_PHX_DCN314_OTG_TIMING otgTiming;
    BC250_PHX_DCN314_DSCL_REGS dscl0;
    ULONG dchubbubHostVm;
    ULONG dchubbubCtrl;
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
    scratch = (PHX_DCN_START_SCRATCH *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*scratch), PHOENIX_KMD_TAG);
    if (scratch == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(&otg, sizeof(otg));
    RtlZeroMemory(&otgTiming, sizeof(otgTiming));
    RtlZeroMemory(&dscl0, sizeof(dscl0));

    dchubbubHostVm = 0u;
    dchubbubCtrl = 0u;
    (void)PhxDcnReadSeg2U32(kmd, dcn, BC250_PHX_DCN314_VM_FB_LOCATION_BASE, &scratch->PfIn.VmFbLocationBase);
    (void)PhxDcnReadSeg2U32(kmd, dcn, BC250_PHX_DCN314_VM_FB_LOCATION_TOP, &scratch->PfIn.VmFbLocationTop);
    (void)PhxDcnReadSeg2U32(kmd, dcn, BC250_PHX_DCN314_VM_FB_OFFSET, &scratch->PfIn.VmFbOffset);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_DCHUBBUB_ARB_HOSTVM_CNTL, &dchubbubHostVm);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_DCHUBBUB_CTRL_STATUS, &dchubbubCtrl);

    GuardLog("phx-dcn314: bases dmu1=0x%X dmu2=0x%X mp1=0x%X; fb_base=0x%06X fb_top=0x%06X fb_off=0x%06X hostvm=0x%08X ctrl=0x%08X",
             dcn->DmuSeg1Dw, dcn->DmuSeg2Dw, dcn->Mp1Seg0Dw,
             scratch->PfIn.VmFbLocationBase, scratch->PfIn.VmFbLocationTop, scratch->PfIn.VmFbOffset,
             dchubbubHostVm, dchubbubCtrl);

    status = PhxDcnReadInitialDisplay(kmd, dcn, &scratch->PfIn, &otg);
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
        return status;
    }

    (void)PhxDcnReadDscl0Regs(kmd, dcn, &dscl0);
    GuardLog("phx-dcn314: dscl0 mode=0x%08X ctrl=0x%08X auto=0x%08X recout=0x%08X/0x%08X mpc=0x%08X lb=0x%08X/0x%08X",
             dscl0.SclMode, dscl0.DsclControl, dscl0.DsclAutocal,
             dscl0.RecoutStart, dscl0.RecoutSize, dscl0.MpcSize,
             dscl0.LbDataFormat, dscl0.LbMemoryCtrl);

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

    PhxDcnCapturePanelState(kmd, dcn);

    /* 3. Decode & validate OTG0 timing. */
    if (!Bc250PhxDcn314DecodeOtgTiming(&otg.Regs, &otgTiming)) {
        GuardLog("phx-dcn314: OTG0 timing decode failed (otg_ctrl=0x%08X)", otg.Regs.OtgControl);
        ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
        return STATUS_DEVICE_DATA_ERROR;
    }
    GuardLog("phx-dcn314: otg0 decoded active=%ux%u total=%ux%u blank=%u/%u hsync=%u+%u(pos=%u) vsync=%u+%u(pos=%u)",
             otgTiming.HActive, otgTiming.VActive, otgTiming.HTotal, otgTiming.VTotal,
             otgTiming.HBlank, otgTiming.VBlank,
             otgTiming.HSyncOffset, otgTiming.HSyncWidth, otgTiming.HSyncPos,
             otgTiming.VSyncOffset, otgTiming.VSyncWidth, otgTiming.VSyncPos);

    /* 4. Run full 4-pipe H1 GOP fetch-range preflight validation.
     * Reuse a single scratch->PfTmp/PfTmpOut pair (L1 stack hygiene). */
    if ((scratch->PfIn.Pipes[0].OtgControl & BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK) != 0u &&
        (scratch->PfIn.Pipes[0].DchubpCntl & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u) {
        scratch->PfTmp = scratch->PfIn;
        scratch->PfTmp.ExpectedWidth = 0u;
        scratch->PfTmp.ExpectedHeight = 0u;
        scratch->PfTmp.Pipes[0].DchubpCntl &= ~BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN;
        RtlZeroMemory(&scratch->PfTmpOut, sizeof(scratch->PfTmpOut));
        if (Bc250PhxDcn314DecodePreflight(
                &scratch->PfTmp,
                (uint64_t)Device->VramMcBase,
                (uint64_t)Device->VramLength,
                BC250_PHX_DCN314_PREFLIGHT_STRICT_LINEAR | BC250_PHX_DCN314_PREFLIGHT_CHECK_FB_LOC,
                &scratch->PfTmpOut) &&
            scratch->PfTmpOut.PixelFormat == BC250_PHX_DCN314_PIXEL_FMT_ARGB8888) {
            ULONG oldCntl = (ULONG)scratch->PfIn.Pipes[0].DchubpCntl;
            ULONG newCntl = oldCntl & ~(BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                                        BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE);
            if (NT_SUCCESS(PhxDcnWriteSeg2(kmd, dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, newCntl))) {
                (void)PhxDcnReadPipeU32(kmd, dcn, 0u, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL,
                                        &scratch->PfIn.Pipes[0].DchubpCntl);
                GuardLog("phx-dcn314: recovered prior HUBP0 blank (0x%08X -> 0x%08X)",
                         oldCntl, (ULONG)scratch->PfIn.Pipes[0].DchubpCntl);
            }
        }
    }

    /* 4b. Hot-swap scaled-mode recovery: if a prior driver (e.g., Stock AMD running
     * 1200x1920 @ 60 Hz scaled via DPP0/DSCL0 onto native 1600x2560 OTG0) left pipe 0
     * with HUBP0 viewport != OTG0 active size or DSCL0 scaling active, validate C1
     * usable-VRAM/BoLedger/reserved ranges, compute native DML314 RQ/DLG/TTU, pre-stage
     * the expanded framebuffer mapping, and atomically reset DSCL0/HUBP0/HUBPREQ0 with
     * full snapshot rollback on failure. */
    scratch->PfTmp = scratch->PfIn;
    scratch->PfTmp.ExpectedWidth = 0u;
    scratch->PfTmp.ExpectedHeight = 0u;
    RtlZeroMemory(&scratch->PfTmpOut, sizeof(scratch->PfTmpOut));
    if (Bc250PhxDcn314DecodePreflight(
            &scratch->PfTmp,
            (uint64_t)Device->VramMcBase,
            (uint64_t)Device->VramLength,
            BC250_PHX_DCN314_PREFLIGHT_STRICT_LINEAR | BC250_PHX_DCN314_PREFLIGHT_CHECK_FB_LOC,
            &scratch->PfTmpOut) &&
        scratch->PfTmpOut.PixelFormat == BC250_PHX_DCN314_PIXEL_FMT_ARGB8888) {
        status = PhxDcnPerformHotswapNativeReset(Device, kmd, dcn,
                                                 &otg.Regs, &otgTiming,
                                                 &scratch->PfTmpOut, &scratch->PfIn, &dscl0);
        if (!NT_SUCCESS(status)) {
            ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
            return status;
        }
    }

    scratch->PfIn.ExpectedWidth = otgTiming.HActive;
    scratch->PfIn.ExpectedHeight = otgTiming.VActive;

    if (!Bc250PhxDcn314DecodePreflight(
            &scratch->PfIn,
            (uint64_t)Device->VramMcBase,
            (uint64_t)Device->VramLength,
            BC250_PHX_DCN314_PREFLIGHT_STRICT_LINEAR | BC250_PHX_DCN314_PREFLIGHT_CHECK_FB_LOC,
            &scratch->PfOut)) {
        dcn->PreflightReason = scratch->PfOut.Reason;
        GuardLog("phx-dcn314: preflight REFUSED reason=%u pipe=%u fmt=%u rot=%u mir=%u sw=%u dcc=%u vmid=%u",
                 scratch->PfOut.Reason, scratch->PfOut.FailingPipe, scratch->PfOut.PixelFormat, scratch->PfOut.Rotation,
                 scratch->PfOut.HMirror, scratch->PfOut.SwMode, scratch->PfOut.DccEnabled, scratch->PfOut.Vmid);
        GuardLog("phx-dcn314: preflight vp=%u,%u %ux%u pitch=%u",
                 scratch->PfOut.ViewportXStart, scratch->PfOut.ViewportYStart, scratch->PfOut.Width, scratch->PfOut.Height,
                 scratch->PfOut.PitchBytes);
        GuardLog("phx-dcn314: preflight pri=0x%llX inuse=0x%llX span=%llu", (ULONGLONG)scratch->PfOut.PrimaryAddr,
                 (ULONGLONG)scratch->PfOut.EarliestInuseAddr, (ULONGLONG)scratch->PfOut.FetchSpanBytes);
        ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (scratch->PfOut.ViewportXStart != 0u || scratch->PfOut.ViewportYStart != 0u) {
        dcn->PreflightReason = BC250_PHX_DCN314_PF_ERR_VIEWPORT;
        GuardLog("phx-dcn314: preflight REFUSED non-zero GOP viewport start (%u,%u)",
                 scratch->PfOut.ViewportXStart, scratch->PfOut.ViewportYStart);
        ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (scratch->PfOut.PixelFormat != BC250_PHX_DCN314_PIXEL_FMT_ARGB8888) {
        dcn->PreflightReason = BC250_PHX_DCN314_PF_ERR_FORMAT;
        GuardLog("phx-dcn314: preflight REFUSED non-ARGB8888 GOP pixel format %u",
                 scratch->PfOut.PixelFormat);
        ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (Device->Post.Pitch != 0u && scratch->PfOut.PitchBytes != Device->Post.Pitch) {
        dcn->PreflightReason = BC250_PHX_DCN314_PF_ERR_PITCH;
        GuardLog("phx-dcn314: preflight REFUSED GOP pitch mismatch hw=%u post=%u",
                 scratch->PfOut.PitchBytes, Device->Post.Pitch);
        ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* 5. Disallow Z-state entry via SMU 0x15 param=0 (must verify C2PMSG_91 == 1). */
    status = PhxDcnSendSmuAllowZstates(kmd, dcn, 0u);
    if (!NT_SUCCESS(status)) {
        GuardLog("phx-dcn314: SMU AllowZstatesEntry(0) refused admission (0x%08X)", (ULONG)status);
        ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
        return status;
    }

    /* 6. Save GOP handoff state and publish admission. */
    dcn->GopPrimaryAddr = (ULONGLONG)scratch->PfOut.PrimaryAddr;
    dcn->GopPitchBytes = (ULONG)scratch->PfOut.PitchBytes;
    dcn->GopWidth = (ULONG)scratch->PfOut.Width;
    dcn->GopHeight = (ULONG)scratch->PfOut.Height;
    dcn->GopSurfaceConfig = (ULONG)scratch->PfIn.Pipes[0].SurfaceConfig;
    dcn->GopSwMode = (ULONG)scratch->PfOut.SwMode;
    ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
    scratch = NULL;
    dcn->GopDpgControl = dpgCtrl;
    dcn->GopDpgDimensions = dpgDims;
    dcn->GopDpgR = dpgR;
    dcn->GopDpgG = dpgG;
    dcn->GopDpgB = dpgB;
    dcn->GopOtgVTotal = otg.Regs.VTotal;
    dcn->GopOtgVTotalMin = otg.VTotalMin;
    dcn->GopOtgVTotalMax = otg.VTotalMax;
    dcn->GopOtgVTotalControl = otg.VTotalControl;
    dcn->GopOtgVBlankStartEnd = otg.Regs.VBlankStartEnd;
    dcn->GopOtgVSyncA = otg.Regs.VSyncA;
    dcn->GopOtgGlobalCtrl0 = 0u;
    dcn->GopOtgGlobalCtrl1 = 0u;
    dcn->GopOtgGlobalCtrl2 = 0u;
    dcn->GopOtgVupdateKeepout = otg.Keepout;
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL0, &dcn->GopOtgGlobalCtrl0);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL1, &dcn->GopOtgGlobalCtrl1);
    (void)PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL2, &dcn->GopOtgGlobalCtrl2);
    dcn->OtgTimingModified = FALSE;
    dcn->OtgLockCtlModified = FALSE;
    {
        BOOLEAN lockCtlCleared = FALSE;
        if (NT_SUCCESS(PhxDcnClearOtgLockControls(kmd, dcn, &lockCtlCleared)) && lockCtlCleared) {
            dcn->OtgLockCtlModified = TRUE;
            GuardLog("phx-dcn314: cleared inherited OTG0 lock-db/keepout g0=0x%08X g2=0x%08X keepout=0x%08X",
                     dcn->GopOtgGlobalCtrl0, dcn->GopOtgGlobalCtrl2, dcn->GopOtgVupdateKeepout);
        }
    }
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

    PhxDcnLogAdmission(kmd, dcn);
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
    if (dcn->BasePixelHz != 0ULL) {
        pixelHz = dcn->BasePixelHz;
        usedDto = dcn->BasePixelUsedDto;
    } else {
        pixelHz = PhxDcnComputeBasePixelHz(dcn, &usedDto);
    }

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

    GuardLog("phx-dcn314: inherited timing %ux%u total=%ux%u pclk=%llu Hz (%s) vsync=%u/%u modes=%u",
             hActive, vActive, hTotal, vTotal, pixelHz,
             dcn->BasePixelFromEdid ? (usedDto ? "edid-dto" : "edid-fallback")
                                    : (usedDto ? "dto" : "60hz-fallback"),
             signal.VSyncFreq.Numerator, signal.VSyncFreq.Denominator,
             dcn->RefreshModeCount);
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
    status = PhxDcnFlipWriteSequence(Device, kmd, dcn, CardAddress, Pitch,
                                     plane->BytesPerPixel, Immediate, Wrote);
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

/* Drain in-flight callbacks before checking BacklightModified. The serialized
 * stop path already excludes callbacks and cannot take a fast mutex. */
static void
PhxDcnRestoreGopBacklight(_In_ const PHOENIX_KMD_STATE *Kmd,
                         _Inout_ PHOENIX_DCN314_STATE *Dcn,
                         BOOLEAN Serialized)
{
    BOOLEAN blLocked = (!Serialized && KeGetCurrentIrql() <= APC_LEVEL) ? TRUE : FALSE;
    if (blLocked) {
        ExAcquireFastMutex(&Dcn->BacklightLock);
    }
    if (Dcn->BacklightModified && Dcn->BacklightSupported) {
        NTSTATUS blStatus = PhxDcnWriteBacklightReg(Kmd, Dcn, Dcn->GopBlPwmCntl,
                                                    Dcn->BacklightRestorePending);
        if (NT_SUCCESS(blStatus)) {
            Dcn->CurrentBrightness = (UCHAR)Bc250PhxDcn314PwmDutyToLevel(
                (uint32_t)Dcn->GopBlPwmCntl, (uint32_t)Dcn->GopBlPwmPeriodCntl);
            Dcn->SavedBrightness = Dcn->CurrentBrightness;
            Dcn->BacklightModified = FALSE;
            Dcn->BacklightReadbackStale = FALSE;
        } else {
            GuardLog("phx-dcn314: GOP PWM restore failed 0x%08X", (ULONG)blStatus);
        }
    }
    if (blLocked) {
        ExReleaseFastMutex(&Dcn->BacklightLock);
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
                                         4u, FALSE, NULL);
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
    if (dcn->OtgLockCtlModified && !dcn->OtgTimingModified) {
        (void)PhxDcnWriteSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL0, dcn->GopOtgGlobalCtrl0);
        (void)PhxDcnWriteSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL1, dcn->GopOtgGlobalCtrl1);
        (void)PhxDcnWriteSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL2, dcn->GopOtgGlobalCtrl2);
        (void)PhxDcnWriteSeg2(kmd, dcn, BC250_PHX_DCN314_OTG0_VUPDATE_KEEPOUT, dcn->GopOtgVupdateKeepout);
        dcn->OtgLockCtlModified = FALSE;
    }

    PhxDcnRestoreGopBacklight(kmd, dcn, Serialized);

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

    /* Sample the active mode before restoring the inherited GOP timing. */
    if (dcn->ActiveRefreshIndex < dcn->RefreshModeCount &&
        dcn->ActiveRefreshIndex < PHOENIX_DCN314_MAX_REFRESH_MODES) {
        const PHOENIX_DCN314_REFRESH_MODE *mode = &dcn->RefreshTimings[dcn->ActiveRefreshIndex];
        PhxDcnLogScanState(PhxDcnKmdState(Device), dcn, "stop", mode->HTotal, mode->VTotal, FALSE);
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
    if (PhxDcnQpcUs(now.QuadPart - start.QuadPart, Device->DcnQpcFrequency) > (LONG)PHX_DCN_WRITER_BRIDGE_MAX_US) {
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
    if (!dcn->MonitorPoweredOff && !dcn->BacklightReadbackStale) {
        pwmCntl = 0u;
        periodCntl = 0u;
        if (NT_SUCCESS(PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL, &pwmCntl)) &&
            NT_SUCCESS(PhxDcnReadSeg2(kmd, dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_PERIOD_CNTL, &periodCntl)) &&
            (pwmCntl & BC250_PHX_DCN314_BL_PWM_EN_MASK) != 0u &&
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

    PhxDcnLogScanState(kmd, dcn, "mode", mode->HTotal, mode->VTotal, TRUE);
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

            savedBl = PhxDcnMonitorBacklight(Device, kmd, dcn, TRUE);

            GuardLog("phx-dcn314: monitor D%u (action=%u) blank requested saved_bl=%u saved_vsync=%u",
                     (ULONG)DevicePowerState, (ULONG)ActionType,
                     (ULONG)savedBl, dcn->MonitorSavedVsyncArmed ? 1u : 0u);
            return STATUS_SUCCESS;
        }

        /* Monitor D0 resume. */
        {
            UCHAR restoreBl;
            BOOLEAN unblanked = FALSE;
            BOOLEAN restoredVsync = FALSE;

            restoreBl = PhxDcnMonitorBacklight(Device, kmd, dcn, FALSE);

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

            if (dcn->Admitted && !dcn->Unwound && !dcn->HwAccessLost) {
                PhxDcnLogPanelState(kmd, dcn);
            }
            GuardLog("phx-dcn314: monitor D0 (action=%u) unblank=%u target_bl=%u vsync=%u",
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
