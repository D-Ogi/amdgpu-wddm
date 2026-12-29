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

/* Keep the fallback ABI and the encoder mapping together, in DML order.
 * Copy by name so neither structure depends on padding in the other. */
#define PHX_DML_FIELDS(X) \
    X(plane1_base_address, Plane1BaseAddress) \
    X(drq_expansion_mode, DrqExpansionMode) \
    X(prq_expansion_mode, PrqExpansionMode) \
    X(mrq_expansion_mode, MrqExpansionMode) \
    X(crq_expansion_mode, CrqExpansionMode) \
    X(rq_l_chunk_size, RqLChunkSize) \
    X(rq_l_min_chunk_size, RqLMinChunkSize) \
    X(rq_l_meta_chunk_size, RqLMetaChunkSize) \
    X(rq_l_min_meta_chunk_size, RqLMinMetaChunkSize) \
    X(rq_l_dpte_group_size, RqLDpteGroupSize) \
    X(rq_l_mpte_group_size, RqLMpteGroupSize) \
    X(rq_l_swath_height, RqLSwathHeight) \
    X(rq_l_pte_row_height_linear, RqLPteRowHeightLinear) \
    X(rq_c_chunk_size, RqCChunkSize) \
    X(rq_c_min_chunk_size, RqCMinChunkSize) \
    X(rq_c_meta_chunk_size, RqCMetaChunkSize) \
    X(rq_c_min_meta_chunk_size, RqCMinMetaChunkSize) \
    X(rq_c_dpte_group_size, RqCDpteGroupSize) \
    X(rq_c_swath_height, RqCSwathHeight) \
    X(rq_c_pte_row_height_linear, RqCPteRowHeightLinear) \
    X(refcyc_h_blank_end, RefcycHBlankEnd) \
    X(dlg_vblank_end, DlgVblankEnd) \
    X(min_dst_y_next_start, MinDstYNextStart) \
    X(refcyc_per_htotal, RefcycPerHtotal) \
    X(refcyc_x_after_scaler, RefcycXAfterScaler) \
    X(dst_y_after_scaler, DstYAfterScaler) \
    X(ref_freq_to_pix_freq, RefFreqToPixFreq) \
    X(dst_y_prefetch, DstYPrefetch) \
    X(vratio_prefetch, VratioPrefetch) \
    X(vratio_prefetch_c, VratioPrefetchC) \
    X(dst_y_per_vm_vblank, DstYPerVmVblank) \
    X(dst_y_per_row_vblank, DstYPerRowVblank) \
    X(refcyc_per_pte_group_vblank_l, RefcycPerPteGroupVblankL) \
    X(refcyc_per_pte_group_vblank_c, RefcycPerPteGroupVblankC) \
    X(refcyc_per_meta_chunk_vblank_l, RefcycPerMetaChunkVblankL) \
    X(refcyc_per_meta_chunk_vblank_c, RefcycPerMetaChunkVblankC) \
    X(dst_y_per_vm_flip, DstYPerVmFlip) \
    X(dst_y_per_row_flip, DstYPerRowFlip) \
    X(refcyc_per_pte_group_flip_l, RefcycPerPteGroupFlipL) \
    X(refcyc_per_meta_chunk_flip_l, RefcycPerMetaChunkFlipL) \
    X(dst_y_per_pte_row_nom_l, DstYPerPteRowNomL) \
    X(refcyc_per_pte_group_nom_l, RefcycPerPteGroupNomL) \
    X(dst_y_per_pte_row_nom_c, DstYPerPteRowNomC) \
    X(refcyc_per_pte_group_nom_c, RefcycPerPteGroupNomC) \
    X(dst_y_per_meta_row_nom_l, DstYPerMetaRowNomL) \
    X(refcyc_per_meta_chunk_nom_l, RefcycPerMetaChunkNomL) \
    X(dst_y_per_meta_row_nom_c, DstYPerMetaRowNomC) \
    X(refcyc_per_meta_chunk_nom_c, RefcycPerMetaChunkNomC) \
    X(refcyc_per_line_delivery_pre_l, RefcycPerLineDeliveryPreL) \
    X(refcyc_per_line_delivery_pre_c, RefcycPerLineDeliveryPreC) \
    X(refcyc_per_line_delivery_l, RefcycPerLineDeliveryL) \
    X(refcyc_per_line_delivery_c, RefcycPerLineDeliveryC) \
    X(refcyc_per_vm_dmdata, RefcycPerVmDmdata) \
    X(vready_at_or_after_vsync, VreadyAtOrAfterVsync) \
    X(qos_level_low_wm, QosLevelLowWm) \
    X(qos_level_high_wm, QosLevelHighWm) \
    X(min_ttu_vblank, MinTtuVblank) \
    X(qos_level_flip, QosLevelFlip) \
    X(refcyc_per_req_delivery_l, RefcycPerReqDeliveryL) \
    X(refcyc_per_req_delivery_pre_l, RefcycPerReqDeliveryPreL) \
    X(qos_level_fixed_l, QosLevelFixedL) \
    X(qos_ramp_disable_l, QosRampDisableL) \
    X(refcyc_per_req_delivery_c, RefcycPerReqDeliveryC) \
    X(refcyc_per_req_delivery_pre_c, RefcycPerReqDeliveryPreC) \
    X(qos_level_fixed_c, QosLevelFixedC) \
    X(qos_ramp_disable_c, QosRampDisableC) \
    X(refcyc_per_req_delivery_cur0, RefcycPerReqDeliveryCur0) \
    X(refcyc_per_req_delivery_pre_cur0, RefcycPerReqDeliveryPreCur0) \
    X(qos_level_fixed_cur0, QosLevelFixedCur0) \
    X(qos_ramp_disable_cur0, QosRampDisableCur0) \
    X(refcyc_per_req_delivery_pre_cur1, RefcycPerReqDeliveryPreCur1)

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
#define PHX_DML_DECLARE(Member, Field) uint32_t Member;
    PHX_DML_FIELDS(PHX_DML_DECLARE)
#undef PHX_DML_DECLARE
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

static void
PhxDcnCopyDmlRqDlgTtu(_In_ const NagiPhxDmlRqDlgTtu *Src,
                      _Out_ BC250_PHX_DCN314_RQ_DLG_TTU_IN *Dst)
{
    RtlZeroMemory(Dst, sizeof(*Dst));
#define PHX_DML_COPY(Member, Field) Dst->Field = Src->Member;
    PHX_DML_FIELDS(PHX_DML_COPY)
#undef PHX_DML_COPY
}
#undef PHX_DML_FIELDS

#define PHX_DCN_LOCK_STALL_MAX_US    10u
#define PHX_DCN_PASSIVE_LOCK_MAX_US  2000u    /* 2 ms bounded keepout wait at PASSIVE */
#define PHX_DCN_OTG_SAFE_WAIT_MAX_US 50000u   /* 50 ms bounded beam-window wait (covers 1+ frame at >=24 Hz) */
#define PHX_DCN_WRITER_BRIDGE_MAX_US 500u     /* 0.5 ms DIRQL writer-bridge MMIO overrun guard for Phoenix APU */
#define PHX_DCN_DSCL_PWR_POLL_MAX_US 100u     /* 100 us LUT RAM power-on poll */
#define PHX_DCN_BL_LOCK_POLL_MAX_US  10000u   /* 10 ms */
#define PHX_DCN_POLL_STEP_US         100u
#define PHX_DCN_DPG_POLL_MAX_US      50000u   /* 50 ms */
#define PHX_DCN_RESTORE_POLL_MAX_US  50000u   /* 50 ms */
#define PHX_DCN_D0_RETRY_MAX         3u       /* Bounded passive DPMS D0 unblank retries. */
#define PHX_DCN_SMU_STEP_US          10u
#define PHX_DCN_SMU_FAST_POLLS       10u      /* first 100 us use short stall; then yield 1 ms at PASSIVE_LEVEL */
/* Deviation from Linux dcn314_smu.c 2 s udelay loop: bound worst-case wait to
 * ~200 ms (10 fast polls + 200 yielding 1 ms sleeps) so a wedged SMU cannot
 * stall a Windows WDDM DDI thread for 2 s while holding SmuLock. */
#define PHX_DCN_SMU_POLL_MAX_STEPS   210u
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

/* An all-ones control read can mean lost access. It cannot prove the plane
 * or timing state and must never be copied back during fault blanking. */
static NTSTATUS
PhxDcnReadFlipControl(_In_ const PHOENIX_KMD_STATE *Kmd,
                      _In_ const PHOENIX_DCN314_STATE *Dcn,
                      ULONG RegOff,
                      _Out_ ULONG *Value)
{
    NTSTATUS status = PhxDcnReadSeg2(Kmd, Dcn, RegOff, Value);
    if (!NT_SUCCESS(status)) return status;
    return *Value == 0xFFFFFFFFu ? STATUS_DEVICE_DATA_ERROR : STATUS_SUCCESS;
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

/* ---- MP1 VBIOSSMC Mailbox & Display Clocks (PASSIVE_LEVEL Only) ----------- */

typedef struct _PHX_DCN_SMU_CTX {
    const PHOENIX_KMD_STATE *Kmd;
    const PHOENIX_DCN314_STATE *Dcn;
    NTSTATUS LastIoStatus;
    ULONG PollCount;
} PHX_DCN_SMU_CTX;

static int
PhxDcnSmuIoRead(void *Ctx, uint32_t RegOff, uint32_t *OutVal)
{
    PHX_DCN_SMU_CTX *s = (PHX_DCN_SMU_CTX *)Ctx;
    ULONG v = 0u;
    NTSTATUS st;

    st = PhxDcnReadMp1(s->Kmd, s->Dcn, (ULONG)RegOff, &v);
    if (!NT_SUCCESS(st)) {
        s->LastIoStatus = st;
        return -1;
    }
    *OutVal = (uint32_t)v;
    return 0;
}

static int
PhxDcnSmuIoWrite(void *Ctx, uint32_t RegOff, uint32_t Val)
{
    PHX_DCN_SMU_CTX *s = (PHX_DCN_SMU_CTX *)Ctx;
    NTSTATUS st;

    st = PhxDcnWriteMp1(s->Kmd, s->Dcn, (ULONG)RegOff, (ULONG)Val);
    if (!NT_SUCCESS(st)) {
        s->LastIoStatus = st;
        return -1;
    }
    return 0;
}

static void
PhxDcnSmuIoStall(void *Ctx, uint32_t Usec)
{
    PHX_DCN_SMU_CTX *s = (PHX_DCN_SMU_CTX *)Ctx;
    LARGE_INTEGER interval;

    s->PollCount++;
    /* ExAcquireFastMutex(&dcn->SmuLock) runs at APC_LEVEL; WDK allows
     * KeDelayExecutionThread at <= APC_LEVEL. */
    if (s->PollCount <= PHX_DCN_SMU_FAST_POLLS || KeGetCurrentIrql() > APC_LEVEL) {
        KeStallExecutionProcessor((ULONG)Usec);
        return;
    }
    /* Yield CPU in 1 ms steps at <= APC_LEVEL instead of spinning KeStallExecutionProcessor. */
    interval.QuadPart = -10000LL;
    (void)KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

static void
PhxDcnInitSmuIo(_Out_ PHX_DCN_SMU_CTX *Ctx,
                _Out_ BC250_PHX_SMU_IO *Io,
                _In_ const PHOENIX_KMD_STATE *Kmd,
                _In_ const PHOENIX_DCN314_STATE *Dcn)
{
    Ctx->Kmd = Kmd;
    Ctx->Dcn = Dcn;
    Ctx->LastIoStatus = STATUS_SUCCESS;
    Ctx->PollCount = 0u;
    Io->Ctx = Ctx;
    Io->ReadMp1 = PhxDcnSmuIoRead;
    Io->WriteMp1 = PhxDcnSmuIoWrite;
    Io->StallUs = PhxDcnSmuIoStall;
    Io->PollStepUs = PHX_DCN_SMU_STEP_US;
    Io->PollMaxSteps = PHX_DCN_SMU_POLL_MAX_STEPS;
}

static NTSTATUS
PhxDcnMapSmuTxStatus(int TxRc, NTSTATUS LastIoStatus)
{
    if (TxRc == BC250_PHX_SMU_TX_OK) {
        return STATUS_SUCCESS;
    }
    if (TxRc == BC250_PHX_SMU_TX_ERR_IO) {
        return NT_SUCCESS(LastIoStatus) ? STATUS_DEVICE_NOT_READY : LastIoStatus;
    }
    if (TxRc == BC250_PHX_SMU_TX_ERR_BUSY) {
        return STATUS_DEVICE_BUSY;
    }
    if (TxRc == BC250_PHX_SMU_TX_ERR_TIMEOUT) {
        return STATUS_IO_TIMEOUT;
    }
    if (TxRc == BC250_PHX_SMU_TX_ERR_ARGS) {
        return STATUS_INVALID_PARAMETER;
    }
    return STATUS_DEVICE_NOT_READY;
}

static NTSTATUS
PhxDcnSendSmuClock(_In_ const BC250_DEVICE *Device,
                   ULONG MsgId,
                   ULONG RequestedKhz,
                   _Out_opt_ ULONG *ActualKhz)
{
    const PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    PHX_DCN_SMU_CTX ctx;
    BC250_PHX_SMU_IO io;
    BC250_PHX_SMU_REPLY rep;
    uint32_t actual = 0u;
    int rc;

    if (ActualKhz != NULL) {
        *ActualKhz = 0u;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || dcn->Mp1Seg0Dw == 0u || dcn->HwAccessLost ||
        !dcn->SmuLockInitialized) {
        return STATUS_DEVICE_NOT_READY;
    }
    PhxDcnInitSmuIo(&ctx, &io, kmd, dcn);
    ExAcquireFastMutex(&dcn->SmuLock);
    rc = Bc250PhxDcn314SmuSetClockKhz(&io, (uint32_t)MsgId, (uint32_t)RequestedKhz, &actual, &rep);
    ExReleaseFastMutex(&dcn->SmuLock);
    if (rc != BC250_PHX_SMU_TX_OK) {
        GuardLog("phx-dcn314: smu clk msg=0x%X req=%ukHz rc=%d pre91=0x%X resp91=0x%X",
                 MsgId, RequestedKhz, rc, rep.PreResp91, rep.PostResp91);
        return PhxDcnMapSmuTxStatus(rc, ctx.LastIoStatus);
    }
    if (ActualKhz != NULL) {
        *ActualKhz = (ULONG)actual;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
PhxDcnSendSmuSimple(_In_ const BC250_DEVICE *Device,
                    ULONG MsgId,
                    ULONG Param)
{
    const PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    PHX_DCN_SMU_CTX ctx;
    BC250_PHX_SMU_IO io;
    BC250_PHX_SMU_REPLY rep;
    int rc;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || dcn->Mp1Seg0Dw == 0u || dcn->HwAccessLost ||
        !dcn->SmuLockInitialized) {
        return STATUS_DEVICE_NOT_READY;
    }
    PhxDcnInitSmuIo(&ctx, &io, kmd, dcn);
    ExAcquireFastMutex(&dcn->SmuLock);
    rc = Bc250PhxDcn314SmuSendMsg(&io, (uint32_t)MsgId, (uint32_t)Param, &rep);
    ExReleaseFastMutex(&dcn->SmuLock);
    if (rc != BC250_PHX_SMU_TX_OK) {
        GuardLog("phx-dcn314: smu msg=0x%X param=0x%X rc=%d pre91=0x%X resp91=0x%X",
                 MsgId, Param, rc, rep.PreResp91, rep.PostResp91);
        return PhxDcnMapSmuTxStatus(rc, ctx.LastIoStatus);
    }
    return STATUS_SUCCESS;
}

NTSTATUS
PhoenixDcn314SmuSetDispclkKhz(_In_ const BC250_DEVICE *Device,
                              ULONG RequestedKhz,
                              _Out_opt_ ULONG *ActualKhz)
{
    return PhxDcnSendSmuClock(Device, BC250_PHX_VBIOSSMC_MSG_SetDispclkFreq,
                              RequestedKhz, ActualKhz);
}

/* Enforce Linux dcn314_clk_mgr.c:286-288 100 MHz minimum DPPCLK floor.
 * Callers lowering global DPPCLK while Pipe 0 eDP is active must raise
 * DPPCLK0_DTO_PARAM before calling this helper (dcn314_clk_mgr.c:314-325)
 * so Pipe 0 is never transiently underclocked on secondary pipe teardown. */
NTSTATUS
PhoenixDcn314SmuSetDppclkKhz(_In_ const BC250_DEVICE *Device,
                             ULONG RequestedKhz,
                             _Out_opt_ ULONG *ActualKhz)
{
    ULONG effKhz = (RequestedKhz < BC250_PHX_DCN314_MIN_DPPCLK_KHZ)
                       ? BC250_PHX_DCN314_MIN_DPPCLK_KHZ
                       : RequestedKhz;
    return PhxDcnSendSmuClock(Device, BC250_PHX_VBIOSSMC_MSG_SetDppclkFreq,
                              effKhz, ActualKhz);
}

NTSTATUS
PhoenixDcn314SmuSetHardMinDcfclkKhz(_In_ const BC250_DEVICE *Device,
                                    ULONG RequestedKhz,
                                    _Out_opt_ ULONG *ActualKhz)
{
    return PhxDcnSendSmuClock(Device, BC250_PHX_VBIOSSMC_MSG_SetHardMinDcfclkByFreq,
                              RequestedKhz, ActualKhz);
}

NTSTATUS
PhoenixDcn314SmuSetDisplayIdleOpt(_In_ const BC250_DEVICE *Device,
                                  ULONG IdleInfo)
{
    return PhxDcnSendSmuSimple(Device, BC250_PHX_VBIOSSMC_MSG_SetDisplayIdleOptimizations,
                               IdleInfo);
}

NTSTATUS
PhoenixDcn314SmuDisallowZstates(_In_ const BC250_DEVICE *Device)
{
    return PhxDcnSendSmuSimple(Device, BC250_PHX_VBIOSSMC_MSG_AllowZstatesEntry, 0u);
}

NTSTATUS
PhoenixDcn314SmuSetDtbClk(_In_ const BC250_DEVICE *Device,
                          BOOLEAN Enable)
{
    return PhxDcnSendSmuSimple(Device, BC250_PHX_VBIOSSMC_MSG_SetDtbClk,
                               Enable ? 1u : 0u);
}

static NTSTATUS
PhxDcnSendSmuAllowZstates(_In_ const PHOENIX_KMD_STATE *Kmd,
                          _Inout_ PHOENIX_DCN314_STATE *Dcn,
                          ULONG Param)
{
    PHX_DCN_SMU_CTX ctx;
    BC250_PHX_SMU_IO io;
    BC250_PHX_SMU_REPLY rep;
    NTSTATUS status;
    int rc;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    PhxDcnInitSmuIo(&ctx, &io, Kmd, Dcn);
    if (Dcn->SmuLockInitialized) {
        ExAcquireFastMutex(&Dcn->SmuLock);
    }
    rc = Bc250PhxDcn314SmuSendMsg(&io, BC250_PHX_VBIOSSMC_MSG_AllowZstatesEntry,
                                  (uint32_t)Param, &rep);
    if (Dcn->SmuLockInitialized) {
        ExReleaseFastMutex(&Dcn->SmuLock);
    }
    Dcn->SmuZstateResult = (rc == BC250_PHX_SMU_TX_ERR_BUSY) ? rep.PreResp91 : rep.PostResp91;
    Dcn->SmuZstateParam = rep.Resp83;
    status = PhxDcnMapSmuTxStatus(rc, ctx.LastIoStatus);

    GuardLog("phx-dcn314: smu AllowZstatesEntry(0x15, param=%u) pre91=0x%X resp91=0x%X resp83=0x%X status=0x%08X",
             Param, rep.PreResp91, rep.PostResp91, rep.Resp83, (ULONG)status);
    return status;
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
    io.AuxPath = &Dcn->AuxPaths[0];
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
        GuardLog("phx-dcn314: aux0 open failed rc=%ld restore=%ld (aux_ctl=0x%lX)",
                 rc, sess.CleanupStatus, sess.AuxControl);
        return;
    }

    rc = Bc250AuxReadEdid(&sess, Dcn->Edid, (unsigned long)sizeof(Dcn->Edid), &got);
    // Keep a validated EDID even if the channel could not be restored.
    if (Bc250AuxClose(&sess) < 0 || sess.ReleaseStatus < 0) {
        GuardLog("phx-dcn314: aux0 read=%ld release=%ld restore=%ld",
                 rc, sess.ReleaseStatus, sess.CleanupStatus);
    }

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

static BOOLEAN
PhxDcnMonitorOff(_In_ const PHOENIX_DCN314_STATE *Dcn)
{
    PHX_DCN_PWM_WAKE wake = Dcn->PwmWake;

    return wake == PhxPwmSuspendedBlank || wake == PhxPwmSuspendedTarget;
}

static BOOLEAN
PhxDcnPwmModified(_In_ const PHOENIX_DCN314_STATE *Dcn)
{
    return Dcn->PwmSource == PhxPwmUnverified || Dcn->PwmSource == PhxPwmVerified;
}

static BOOLEAN
PhxDcnPwmStale(_In_ const PHOENIX_DCN314_STATE *Dcn)
{
    return Dcn->PwmSource == PhxPwmOriginalStale || Dcn->PwmSource == PhxPwmUnverified;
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
        PhxDcnMonitorOff(Dcn) || ExpectedH == 0u || ExpectedV == 0u) {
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
    Dcn->PwmProfile =
        (NT_SUCCESS(blStatus) && ((blPwmCntl & BC250_PHX_DCN314_BL_PWM_EN_MASK) != 0u) &&
         ((blPwmPeriod & BC250_PHX_DCN314_BL_PWM_PERIOD_MASK) != 0u)) ? PhxPwmGeneric : PhxPwmUnavailable;
    Dcn->CurrentBrightness = Dcn->PwmProfile != PhxPwmUnavailable
                                 ? (UCHAR)Bc250PhxDcn314PwmDutyToLevel((uint32_t)blPwmCntl, (uint32_t)blPwmPeriod)
                                 : 100u;
    Dcn->SavedBrightness = Dcn->CurrentBrightness;
    Dcn->PwmSource = PhxPwmOriginal;
    Dcn->BacklightRestorePending = FALSE;
    Dcn->PwmWake = PhxPwmIdle;
    Dcn->PanelScaleCount = 0u;
    Dcn->SmoothBrightness = FALSE;
    Dcn->BacklightOptimization = (ULONG)DxgkBacklightOptimizationDisable;

    GuardLog("phx-dcn314: dmub cntl=0x%08X scratch0=0x%08X state=%u; bl pwm=0x%08X cntl2=0x%08X period=0x%08X sup=%u lvl=%u",
             dmubCntl, dmubScratch0, Dcn->DmubState,
             blPwmCntl, blPwmCntl2, blPwmPeriod,
             Dcn->PwmProfile != PhxPwmUnavailable ? 1u : 0u, (ULONG)Dcn->CurrentBrightness);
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

/* The group lock must be released even if an accepted write fails
 * verification. Record the first possible hardware change immediately. */
static void
PhxDcnMarkPwmWrite(_Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    Dcn->PwmSource = PhxPwmUnverified;
}

static NTSTATUS
PhxDcnWritePwmLocked(_In_ const PHOENIX_KMD_STATE *Kmd,
                     _Inout_ PHOENIX_DCN314_STATE *Dcn,
                     ULONG NewPwmCntl,
                     BOOLEAN RestorePeriod)
{
    ULONG readBack;
    NTSTATUS status;
    const ULONG busy = BC250_PHX_DCN314_BL_PWM_GRP1_REG_LOCK_MASK |
                       BC250_PHX_DCN314_BL_PWM_GRP1_REG_UPDATE_PENDING;

    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_GRP1_REG_LOCK, &readBack);
    if (NT_SUCCESS(status) &&
        (readBack & busy) != BC250_PHX_DCN314_BL_PWM_GRP1_REG_LOCK_MASK) {
        status = STATUS_DEVICE_DATA_ERROR;
    }
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (RestorePeriod) {
        /* dce_panel_cntl.c restores CNTL2 before PERIOD_CNTL. A valid
         * period alone cannot confirm that both registers took effect. */
        Dcn->BacklightRestorePending = TRUE;
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL2, Dcn->GopBlPwmCntl2);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        PhxDcnMarkPwmWrite(Dcn);
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_PERIOD_CNTL,
                                 Dcn->GopBlPwmPeriodCntl);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }
    status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL, NewPwmCntl);
    if (NT_SUCCESS(status)) {
        PhxDcnMarkPwmWrite(Dcn);
    }
    return status;
}

static NTSTATUS
PhxDcnVerifyPwmReg(_In_ const PHOENIX_KMD_STATE *Kmd,
                   _In_ const PHOENIX_DCN314_STATE *Dcn,
                   ULONG Register,
                   ULONG Expected,
                   ULONG Mask)
{
    ULONG value;
    NTSTATUS status = PhxDcnReadSeg2(Kmd, Dcn, Register, &value);

    if (!NT_SUCCESS(status)) {
        return status;
    }
    if ((Dcn->PwmProfile == PhxPwmLen0001 && value == 0xffffffffu) ||
        ((value ^ Expected) & Mask) != 0u) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
PhxDcnWriteBacklightReg(_In_ const PHOENIX_KMD_STATE *Kmd,
                        _Inout_ PHOENIX_DCN314_STATE *Dcn,
                        ULONG NewPwmCntl,
                        BOOLEAN RestorePeriod)
{
    ULONG lockReg;
    ULONG waited = 0u;
    NTSTATUS status;
    NTSTATUS unlockStatus;

    status = PhxDcnWaitBacklightUpdate(Kmd, Dcn, &waited, &lockReg);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* Follow dce_panel_cntl.c for the PWM group lock. */
    lockReg |= BC250_PHX_DCN314_BL_PWM_GRP1_IGNORE_MASTER_LOCK;
    status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_GRP1_REG_LOCK,
                             lockReg | BC250_PHX_DCN314_BL_PWM_GRP1_REG_LOCK_MASK);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = PhxDcnWritePwmLocked(Kmd, Dcn, NewPwmCntl, RestorePeriod);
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
        status = PhxDcnVerifyPwmReg(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL2,
                                    Dcn->GopBlPwmCntl2, BC250_PHX_DCN314_BL_PWM_CNTL2_FIELDS_MASK);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        status = PhxDcnVerifyPwmReg(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_PERIOD_CNTL,
                                    Dcn->GopBlPwmPeriodCntl, BC250_PHX_DCN314_BL_PWM_PERIOD_MASK |
                                    BC250_PHX_DCN314_BL_PWM_PERIOD_BITCNT_MASK);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    status = PhxDcnVerifyPwmReg(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL, NewPwmCntl,
                                BC250_PHX_DCN314_BL_ACTIVE_INT_FRAC_CNT_MASK |
                                BC250_PHX_DCN314_BL_PWM_FRACTIONAL_EN_MASK |
                                BC250_PHX_DCN314_BL_PWM_EN_MASK);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    Dcn->BacklightRestorePending = FALSE;
    return STATUS_SUCCESS;
}

/* The low segment reaches the native curve as soon as every logical
 * step fits. Use effective counts, not the unmasked period register. */
typedef struct _PHX_DCN_PWM_SCALE {
    ULONG Quantum;
    ULONG Full;
    ULONG Minimum;
    ULONG Join;
    ULONG Span;
} PHX_DCN_PWM_SCALE;

static NTSTATUS
PhxDcnPanelPwmScale(ULONG Period, ULONG Pwm, PHX_DCN_PWM_SCALE *Scale)
{
    ULONG bits = (Period & BC250_PHX_DCN314_BL_PWM_PERIOD_BITCNT_MASK) >>
                 BC250_PHX_DCN314_BL_PWM_PERIOD_BITCNT_SHIFT;
    ULONG join;

    if (Period == 0xffffffffu || Pwm == 0xffffffffu ||
        (Pwm & BC250_PHX_DCN314_BL_PWM_EN_MASK) == 0u) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    Scale->Quantum = bits && !(Pwm & BC250_PHX_DCN314_BL_PWM_FRACTIONAL_EN_MASK)
                         ? 1u << (16u - bits) : 1u;
    Scale->Full = Bc250PhxDcn314PwmLevelToDuty(100u, Period, Pwm) / Scale->Quantum;
    if (!Scale->Full) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    /* The first positive LEN0001 firmware level is 2. This is a duty
     * policy, not a measured luminance or a ramp capability. */
    Scale->Minimum = Bc250PhxDcn314PwmLevelToDuty(2u, Period, Pwm) / Scale->Quantum;
    Scale->Span = Scale->Join = 0u;
    if (Scale->Full - Scale->Minimum >= 100u) {
        for (join = 4u; join <= 100u; ++join) {
            ULONG end = (join * Scale->Full + 50u) / 100u;
            if (end >= Scale->Minimum + join) {
                Scale->Join = join;
                Scale->Span = end - Scale->Minimum;
                break;
            }
        }
    }
    return STATUS_SUCCESS;
}

/* Short periods retain the native upper range. Requests can share a
 * physical step. Enumeration returns one representative per step. */
static ULONG
PhxDcnActivePwmDuty(const PHX_DCN_PWM_SCALE *Scale, UCHAR Level)
{
    ULONG units;

    if (Level < Scale->Join) {
        units = Scale->Minimum + (Level * Scale->Span + Scale->Join / 2u) / Scale->Join;
    } else {
        units = (Level * Scale->Full + 50u) / 100u;
        if (units < Scale->Minimum) {
            units = Scale->Minimum;
        }
    }
    return units * Scale->Quantum;
}

static UCHAR
PhxDcnLogicalBrightness(const PHX_DCN_PWM_SCALE *Scale, ULONG Units)
{
    if (Units == Scale->Full) {
        return 100u;
    }
    if (Units <= Scale->Minimum) {
        return 0u;
    }
    if (Units < Scale->Minimum + Scale->Span) {
        return (UCHAR)(((Units - Scale->Minimum) * Scale->Join + Scale->Span / 2u) / Scale->Span);
    }
    return (UCHAR)((Units * 100u + Scale->Full / 2u) / Scale->Full);
}

static void
PhxDcnSelectPanelBrightness(_In_ const BC250_DEVICE *Device, _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    PHX_DCN_PWM_SCALE scale;
    ULONG units;

    if (Dcn->PwmProfile == PhxPwmUnavailable || !PhoenixKmdIsTargetProfile(Device) ||
        !Dcn->EdidValid || Dcn->EdidBytes < BC250_EDID_BLOCK ||
        Dcn->Edid[8] != 0x30u || Dcn->Edid[9] != 0xaeu ||
        Dcn->Edid[10] != 0x01u || Dcn->Edid[11] != 0x00u) {
        return;
    }
    if (Dcn->GopBlPwmCntl2 == 0xffffffffu ||
        !NT_SUCCESS(PhxDcnPanelPwmScale(Dcn->GopBlPwmPeriodCntl, Dcn->GopBlPwmCntl, &scale))) {
        Dcn->PwmProfile = PhxPwmUnavailable;
        return;
    }
    units = (Dcn->GopBlPwmCntl & BC250_PHX_DCN314_BL_ACTIVE_INT_FRAC_CNT_MASK) / scale.Quantum;
    if (units > scale.Full) {
        Dcn->PwmProfile = PhxPwmUnavailable;
        return;
    }
    Dcn->PwmProfile = PhxPwmLen0001;
    Dcn->PanelScaleCount = scale.Full;
    if (!units) {
        /* Do not interpret a firmware blank as a user request. */
        Dcn->PwmWake = PhxPwmFirmwareBlank;
        return;
    }
    Dcn->SavedBrightness = Dcn->CurrentBrightness = PhxDcnLogicalBrightness(&scale, units);
}

static NTSTATUS
PhxDcnReadPanelPwm(_In_ const PHOENIX_KMD_STATE *Kmd, _In_ const PHOENIX_DCN314_STATE *Dcn,
                   PHX_DCN_PWM_SCALE *Scale, ULONG *Units)
{
    ULONG period;
    ULONG pwm;
    NTSTATUS status;

    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_PERIOD_CNTL, &period);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL, &pwm);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = PhxDcnPanelPwmScale(period, pwm, Scale);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    *Units = (pwm & BC250_PHX_DCN314_BL_ACTIVE_INT_FRAC_CNT_MASK) / Scale->Quantum;
    if (*Units > Scale->Full) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    return status;
}

/* An inherited zero is ambiguous. Require a completed panel sequence
 * and its effective light-on indication. Do not modify the sequencer. */
static NTSTATUS
PhxDcnCheckPanelOn(_In_ const PHOENIX_KMD_STATE *Kmd, _In_ const PHOENIX_DCN314_STATE *Dcn)
{
    ULONG ctrl;
    ULONG state;
    NTSTATUS status;

    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_PANEL_PWRSEQ_CNTL, &ctrl);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_PANEL_PWRSEQ_STATE, &state);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (ctrl == 0xffffffffu || state == 0xffffffffu ||
        !(state & BC250_PHX_DCN314_PANEL_PWRSEQ_DONE_MASK)) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (ctrl & BC250_PHX_DCN314_PANEL_BLON_OVERRIDE_MASK) {
        return (ctrl & BC250_PHX_DCN314_PANEL_BLON_MASK) ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
    }
    return (state & BC250_PHX_DCN314_PANEL_PWRSEQ_BLON_MASK) ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
}

/* Compute the next write from live timing. A zero period can be
 * restored only from the same adapter's saved pre-sleep timing. */
typedef struct _PHX_DCN_PWM_WRITE {
    ULONG Period;
    ULONG Control;
    BOOLEAN Restore;
} PHX_DCN_PWM_WRITE;

static NTSTATUS
PhxDcnPreparePwmWrite(_In_ const PHOENIX_KMD_STATE *Kmd,
                      _In_ const PHOENIX_DCN314_STATE *Dcn,
                      BOOLEAN Inherited,
                      PHX_DCN_PWM_WRITE *Write)
{
    NTSTATUS status;

    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_PERIOD_CNTL, &Write->Period);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (Dcn->PwmProfile == PhxPwmLen0001 && Write->Period == 0xffffffffu) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    Write->Restore = (Dcn->BacklightRestorePending ||
                     (Write->Period & BC250_PHX_DCN314_BL_PWM_PERIOD_MASK) == 0u) ? TRUE : FALSE;
    if (Write->Restore) {
        Write->Period = Dcn->GopBlPwmPeriodCntl;
        if ((Write->Period & BC250_PHX_DCN314_BL_PWM_PERIOD_MASK) == 0u) {
            return STATUS_DEVICE_NOT_READY;
        }
    }

    status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL, &Write->Control);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (Dcn->PwmProfile == PhxPwmLen0001 && Write->Control == 0xffffffffu) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    if (Inherited && (Write->Restore || !(Write->Control & BC250_PHX_DCN314_BL_PWM_EN_MASK))) {
        return STATUS_DEVICE_NOT_READY;
    }
    if ((Write->Control & BC250_PHX_DCN314_BL_PWM_EN_MASK) == 0u) {
        Write->Control = (Dcn->GopBlPwmCntl & ~BC250_PHX_DCN314_BL_ACTIVE_INT_FRAC_CNT_MASK) |
                  BC250_PHX_DCN314_BL_PWM_EN_MASK;
    }
    return STATUS_SUCCESS;
}

/* A firmware blank may have ended while Windows acquired the source.
 * If firmware already lit the panel, keep its live duty. */
static NTSTATUS
PhxDcnCheckInheritedPwm(_In_ const PHOENIX_KMD_STATE *Kmd,
                        _Inout_ PHOENIX_DCN314_STATE *Dcn,
                        _In_ const PHX_DCN_PWM_SCALE *Scale,
                        ULONG Control)
{
    ULONG units = (Control & BC250_PHX_DCN314_BL_ACTIVE_INT_FRAC_CNT_MASK) / Scale->Quantum;

    if (units > Scale->Full) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    if (Dcn->PwmSource == PhxPwmVerified) {
        /* In FirmwareBlank the only verified write was the standby zero.
         * Confirm both the level and its scale before adopting a firmware
         * change or writing the floor. Keep the original GOP obligation. */
        const ULONG busy = BC250_PHX_DCN314_BL_PWM_GRP1_REG_LOCK_MASK |
                           BC250_PHX_DCN314_BL_PWM_GRP1_REG_UPDATE_PENDING;
        const ULONG group = BC250_PHX_DCN314_PWRSEQ0_BL_PWM_GRP1_REG_LOCK;
        PHX_DCN_PWM_SCALE sample;
        ULONG confirmed;
        NTSTATUS status = PhxDcnCheckPanelOn(Kmd, Dcn);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        status = PhxDcnVerifyPwmReg(Kmd, Dcn, group, 0u, busy);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        status = PhxDcnReadPanelPwm(Kmd, Dcn, &sample, &confirmed);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        if (sample.Quantum != Scale->Quantum || sample.Full != Scale->Full || confirmed != units) {
            return STATUS_DEVICE_DATA_ERROR;
        }
        status = PhxDcnVerifyPwmReg(Kmd, Dcn, group, 0u, busy);
        if (!NT_SUCCESS(status) || !units) {
            return status;
        }
    } else if (!units || PhxDcnPwmStale(Dcn)) {
        return PhxDcnCheckPanelOn(Kmd, Dcn);
    }
    Dcn->CurrentBrightness = Dcn->SavedBrightness = PhxDcnLogicalBrightness(Scale, units);
    Dcn->PanelScaleCount = Scale->Full;
    Dcn->PwmWake = PhxPwmIdle;
    return STATUS_SUCCESS;
}

static void
PhxDcnCommitPwmLevel(_Inout_ PHOENIX_DCN314_STATE *Dcn,
                     ULONG Full,
                     UCHAR Level,
                     BOOLEAN UpdateLogical)
{
    Dcn->PwmSource = PhxPwmVerified;
    if (Dcn->PwmProfile == PhxPwmLen0001) {
        Dcn->PanelScaleCount = Full;
        if (!PhxDcnMonitorOff(Dcn)) {
            Dcn->PwmWake = PhxPwmIdle;
        }
    }
    if (UpdateLogical) {
        Dcn->CurrentBrightness = Dcn->SavedBrightness = Level;
    }
}

static NTSTATUS
PhxDcnApplyBacklight(_In_ const PHOENIX_KMD_STATE *Kmd,
                          _Inout_ PHOENIX_DCN314_STATE *Dcn,
                          UCHAR Level,
                          BOOLEAN UpdateLogical,
                          BOOLEAN ForceDark)
{
    PHX_DCN_PWM_SCALE scale = {0};
    PHX_DCN_PWM_WRITE write = {0};
    BOOLEAN inherited;
    ULONG duty;
    ULONG newCntl;
    NTSTATUS status;

    if (Kmd == NULL || Dcn == NULL || Dcn->PwmProfile == PhxPwmUnavailable || Dcn->HwAccessLost) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (Level > 100u) {
        return STATUS_INVALID_PARAMETER;
    }

    /* Keep the last target on error. A D3 zero is not a measured D0 level. */
    inherited = !ForceDark && Dcn->PwmWake == PhxPwmFirmwareBlank && !UpdateLogical && !PhxDcnMonitorOff(Dcn);
    if (Dcn->PwmProfile != PhxPwmLen0001) {
        Dcn->PwmSource = PhxDcnPwmModified(Dcn) ? PhxPwmUnverified : PhxPwmOriginalStale;
    }
    status = PhxDcnPreparePwmWrite(Kmd, Dcn, inherited, &write);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (Dcn->PwmProfile == PhxPwmLen0001) {
        status = PhxDcnPanelPwmScale(write.Period, write.Control, &scale);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        if (inherited) {
            status = PhxDcnCheckInheritedPwm(Kmd, Dcn, &scale, write.Control);
            if (!NT_SUCCESS(status) || Dcn->PwmWake == PhxPwmIdle) {
                return status;
            }
        }
        duty = (ForceDark || PhxDcnMonitorOff(Dcn)) ? 0u : PhxDcnActivePwmDuty(&scale, Level);
    } else {
        duty = Bc250PhxDcn314PwmLevelToDuty(Level, write.Period, write.Control);
    }
    newCntl = (write.Control & ~BC250_PHX_DCN314_BL_ACTIVE_INT_FRAC_CNT_MASK) |
              (duty & BC250_PHX_DCN314_BL_ACTIVE_INT_FRAC_CNT_MASK);

    status = PhxDcnWriteBacklightReg(Kmd, Dcn, newCntl, write.Restore);
    if (NT_SUCCESS(status)) {
        PhxDcnCommitPwmLevel(Dcn, scale.Full, Level, UpdateLogical);
    } else if (Dcn->PwmProfile == PhxPwmLen0001 && !PhxDcnMonitorOff(Dcn) &&
               PhxDcnPwmStale(Dcn) && Dcn->PwmWake == PhxPwmIdle) {
        /* Retry the previous target. Keep the firmware guard for an
         * inherited blank until its first verified wake. */
        Dcn->PwmWake = PhxPwmApplyTarget;
    }
    return status;
}

static NTSTATUS
PhxDcnSetBacklightLevelHw(_In_ const PHOENIX_KMD_STATE *Kmd,
                          _Inout_ PHOENIX_DCN314_STATE *Dcn,
                          UCHAR Level,
                          BOOLEAN UpdateLogical)
{
    return PhxDcnApplyBacklight(Kmd, Dcn, Level, UpdateLogical, FALSE);
}

/* A confirmed OS visibility grant is published to SourceVisible only
 * after the display backend returns. The caller has either that grant
 * or a successful D0 unblank of an already visible source. */
static NTSTATUS
PhxDcnWakeVisiblePanelStatus(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_DCN314_STATE *dcn = PhxDcnState(Device);
    PHOENIX_KMD_STATE *kmd = PhxDcnKmdState(Device);
    NTSTATUS status = STATUS_SUCCESS;

    if (!dcn || !kmd || dcn->PwmProfile != PhxPwmLen0001 || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_SUCCESS;
    }
    ExAcquireFastMutex(&dcn->BacklightLock);
    if (dcn->PwmWake != PhxPwmIdle && dcn->Initialized && dcn->Admitted && !dcn->Unwound &&
        !dcn->HwAccessLost && dcn->PwmProfile != PhxPwmUnavailable && Device->DcnWriteEnabled &&
        !PhxDcnMonitorOff(dcn) && !dcn->Blanked && !Device->DcnBlanked &&
        Device->DisplayStart != BC250_DISPLAY_START_NO_POST &&
        InterlockedCompareExchange(&Device->StartVisibilityPending, 0L, 0L) == 0L) {
        status = PhxDcnSetBacklightLevelHw(kmd, dcn, dcn->CurrentBrightness, FALSE);
        if (!NT_SUCCESS(status)) {
            GuardLog("phx-dcn314: visible PWM restore pending target=%u status=0x%08X",
                     (ULONG)dcn->CurrentBrightness, (ULONG)status);
        }
    }
    ExReleaseFastMutex(&dcn->BacklightLock);
    return status;
}

static void
PhxDcnWakeVisiblePanel(_Inout_ BC250_DEVICE *Device)
{
    (void)PhxDcnWakeVisiblePanelStatus(Device);
}

/* Serialize the monitor transition with brightness callbacks. Standby uses
 * a temporary zero duty. Only the user's requested level survives D3. */
static NTSTATUS
PhxDcnMonitorBacklightStatus(_In_ const BC250_DEVICE *Device,
                             _In_ const PHOENIX_KMD_STATE *Kmd,
                             _Inout_ PHOENIX_DCN314_STATE *Dcn,
                             BOOLEAN Off,
                             _Out_opt_ UCHAR *OutLevel)
{
    const BOOLEAN locked = (BOOLEAN)(KeGetCurrentIrql() <= APC_LEVEL);
    NTSTATUS status = STATUS_SUCCESS;
    UCHAR level;

    if (locked) {
        ExAcquireFastMutex(&Dcn->BacklightLock);
    }
    level = Dcn->CurrentBrightness;
    if (Off) {
        if (!PhxDcnMonitorOff(Dcn)) {
            Dcn->SavedBrightness = level;
            Dcn->PwmWake = Dcn->PwmWake == PhxPwmFirmwareBlank
                ? PhxPwmSuspendedBlank : PhxPwmSuspendedTarget;
        }
    } else if (Dcn->PwmProfile == PhxPwmLen0001) {
        /* Do not light a blanked source. D0 attempts the write after DPG. */
        Dcn->PwmWake = Dcn->PwmWake == PhxPwmSuspendedBlank || Dcn->PwmWake == PhxPwmFirmwareBlank
            ? PhxPwmFirmwareBlank : PhxPwmApplyTarget;
    } else {
        Dcn->PwmWake = PhxPwmApplyTarget;
    }

    if ((Off || Dcn->PwmProfile != PhxPwmLen0001) &&
        Dcn->Admitted && !Dcn->Unwound && !Dcn->HwAccessLost &&
        Device->DcnWriteEnabled && Dcn->PwmProfile != PhxPwmUnavailable) {
        status = PhxDcnSetBacklightLevelHw(Kmd, Dcn, Off ? 0u : level, FALSE);
        if (!NT_SUCCESS(status)) {
            GuardLog("phx-dcn314: monitor PWM off=%u target=%u failed 0x%08X",
                     (ULONG)Off, (ULONG)level, (ULONG)status);
        }
    }
    if (!Off && Dcn->PwmProfile != PhxPwmLen0001 && NT_SUCCESS(status)) {
        Dcn->PwmWake = PhxPwmIdle;
    }
    if (locked) {
        ExReleaseFastMutex(&Dcn->BacklightLock);
    }
    if (OutLevel != NULL) {
        *OutLevel = level;
    }
    return status;
}

static void
PhxDcnBeginGenericMonitorD0(_Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    const BOOLEAN locked = (BOOLEAN)(KeGetCurrentIrql() <= APC_LEVEL);

    if (locked) {
        ExAcquireFastMutex(&Dcn->BacklightLock);
    }
    if (PhxDcnMonitorOff(Dcn)) {
        Dcn->PwmWake = PhxPwmApplyTarget;
    }
    if (locked) {
        ExReleaseFastMutex(&Dcn->BacklightLock);
    }
}

static UCHAR
PhxDcnMonitorBacklight(_In_ const BC250_DEVICE *Device,
                       _In_ const PHOENIX_KMD_STATE *Kmd,
                       _Inout_ PHOENIX_DCN314_STATE *Dcn,
                       BOOLEAN Off)
{
    UCHAR level = 0u;
    (void)PhxDcnMonitorBacklightStatus(Device, Kmd, Dcn, Off, &level);
    return level;
}

/* A failed read or an absent device must not supply a read-modify-write value. */
static NTSTATUS
PhxDcnReadOtgGlobals(_In_ const PHOENIX_KMD_STATE *Kmd,
                     _In_ const PHOENIX_DCN314_STATE *Dcn,
                     _Out_ uint32_t *G0, _Out_ uint32_t *G1, _Out_ uint32_t *G2)
{
    NTSTATUS status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL0, G0);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL1, G1);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2U32(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL2, G2);
    if (NT_SUCCESS(status) && (*G0 == 0xFFFFFFFFu || *G1 == 0xFFFFFFFFu || *G2 == 0xFFFFFFFFu)) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    return status;
}

/* Confirm only the fields we own. Ignore reserved bits, but do not
 * interpret a disconnected register aperture as a successful readback. */
static NTSTATUS
PhxDcnCheckDisplayReg(_In_ const PHOENIX_KMD_STATE *Kmd,
                      _In_ const PHOENIX_DCN314_STATE *Dcn,
                      ULONG Reg,
                      ULONG Expected,
                      ULONG Mask)
{
    ULONG value = 0u;
    NTSTATUS status = PhxDcnReadSeg2(Kmd, Dcn, Reg, &value);

    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (value == 0xffffffffu || ((value ^ Expected) & Mask) != 0u) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    return STATUS_SUCCESS;
}

/* Once a write was issued, even a failed verification requires recovery. */
static NTSTATUS
PhxDcnWriteOtgLockWord(_In_ const PHOENIX_KMD_STATE *Kmd,
                       _In_ const PHOENIX_DCN314_STATE *Dcn,
                       ULONG Offset, ULONG Value, BOOLEAN Restore, _Inout_opt_ BOOLEAN *Modified)
{
    ULONG mask;
    NTSTATUS status;

    switch (Offset) {
    case BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL0:
        mask = BC250_PHX_DCN314_OTG_LOCK_DB_START_X_MASK | BC250_PHX_DCN314_OTG_LOCK_DB_END_X_MASK |
               BC250_PHX_DCN314_OTG_LOCK_DB_EN_MASK;
        break;
    case BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL1:
        mask = BC250_PHX_DCN314_OTG_LOCK_DB_START_Y_MASK | BC250_PHX_DCN314_OTG_LOCK_DB_END_Y_MASK;
        break;
    case BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL2:
        mask = BC250_PHX_DCN314_OTG_GLOBAL_UPDATE_LOCK_EN_MASK | BC250_PHX_DCN314_OTG_MASTER_LOCK_SEL_MASK;
        break;
    case BC250_PHX_DCN314_OTG0_VUPDATE_KEEPOUT:
        mask = BC250_PHX_DCN314_OTG_VUPDATE_KEEPOUT_EN_MASK;
        break;
    default:
        return STATUS_INVALID_PARAMETER;
    }
    /* Restore only the fields that the acquiring transaction may have cleared. */
    if (Restore) {
        ULONG current = 0u;
        status = PhxDcnReadSeg2(Kmd, Dcn, Offset, &current);
        if (!NT_SUCCESS(status)) return status;
        if (current == 0xffffffffu) return STATUS_DEVICE_DATA_ERROR;
        Value = (current & ~mask) | (Value & mask);
    }
    status = PhxDcnWriteSeg2(Kmd, Dcn, Offset, Value);
    if (!NT_SUCCESS(status)) return status;
    if (Modified != NULL) *Modified = TRUE;
    return PhxDcnCheckDisplayReg(Kmd, Dcn, Offset, Value, mask);
}

/* OTG0 has a request bit, not an owner ID. A request already present
 * on entry is never ours to clear. The acknowledgement can lag release. */
static NTSTATUS
PhxDcnCheckOtgMasterIdle(_In_ const PHOENIX_KMD_STATE *Kmd,
                         _In_ const PHOENIX_DCN314_STATE *Dcn)
{
    ULONG value = 0u;
    NTSTATUS status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK, &value);
    if (!NT_SUCCESS(status)) return status;
    if (value == 0xffffffffu) return STATUS_DEVICE_DATA_ERROR;
    return (value & BC250_PHX_DCN314_OTG_MASTER_LOCK_MASK) ? STATUS_DEVICE_BUSY : STATUS_SUCCESS;
}

/* Clear Stock AMD's leftover OTG0 master-update-lock double-buffer and
 * VUPDATE keepout bits so DIRQL 10 us lock polls never hang or miss when
 * V_TOTAL shrinks from 60 Hz (6456) to 144 Hz (2690). */
static NTSTATUS
PhxDcnClearOtgLockControls(_In_ const PHOENIX_KMD_STATE *Kmd,
                           _In_ const PHOENIX_DCN314_STATE *Dcn,
                           _Inout_opt_ BOOLEAN *OutMutated)
{
    uint32_t g0 = 0u, g1 = 0u, g2 = 0u;
    uint32_t n0 = 0u, n1 = 0u, n2 = 0u;
    ULONG keepout = 0u;
    NTSTATUS status;

    status = PhxDcnCheckOtgMasterIdle(Kmd, Dcn);
    if (!NT_SUCCESS(status)) return status;
    status = PhxDcnReadOtgGlobals(Kmd, Dcn, &g0, &g1, &g2);
    if (NT_SUCCESS(status)) status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_VUPDATE_KEEPOUT, &keepout);
    if (NT_SUCCESS(status) && keepout == 0xFFFFFFFFu) return STATUS_DEVICE_DATA_ERROR;
    if (!NT_SUCCESS(status)) {
        return status;
    }

    Bc250PhxDcn314ClearOtgLockDb(g0, g1, g2, &n0, &n1, &n2);
    if (n0 != g0) {
        status = PhxDcnWriteOtgLockWord(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL0, n0, FALSE, OutMutated);
    }
    if (NT_SUCCESS(status) && n1 != g1) {
        status = PhxDcnWriteOtgLockWord(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL1, n1, FALSE, OutMutated);
    }
    if (NT_SUCCESS(status) && n2 != g2) {
        status = PhxDcnWriteOtgLockWord(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL2, n2, FALSE, OutMutated);
    }
    if (NT_SUCCESS(status) && (keepout & BC250_PHX_DCN314_OTG_VUPDATE_KEEPOUT_EN_MASK) != 0u) {
        status = PhxDcnWriteOtgLockWord(Kmd, Dcn, BC250_PHX_DCN314_OTG0_VUPDATE_KEEPOUT,
                                        keepout & ~BC250_PHX_DCN314_OTG_VUPDATE_KEEPOUT_EN_MASK, FALSE, OutMutated);
    }
    return status;
}

/* Try all three saved global controls and retain the first error. */
static NTSTATUS
PhxDcnRestoreOtgGlobals(_In_ const PHOENIX_KMD_STATE *Kmd,
                        _In_ const PHOENIX_DCN314_STATE *Dcn,
                        ULONG G0, ULONG G1, ULONG G2)
{
    NTSTATUS status = PhxDcnWriteOtgLockWord(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL0, G0, TRUE, NULL);
    NTSTATUS next = PhxDcnWriteOtgLockWord(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL1, G1, TRUE, NULL);
    if (NT_SUCCESS(status)) status = next;
    next = PhxDcnWriteOtgLockWord(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL2, G2, TRUE, NULL);
    return NT_SUCCESS(status) ? next : status;
}

/* Called only after this serialized operation issued the request. Verify
 * release even on failure. Retry once after a fresh, valid read of a held
 * request. Never carry ownership across calls or hide the first error. */
static NTSTATUS
PhxDcnReleaseOtgMaster(_In_ const PHOENIX_KMD_STATE *Kmd,
                       _In_ const PHOENIX_DCN314_STATE *Dcn,
                       NTSTATUS Cause,
                       _Out_opt_ NTSTATUS *Recovery)
{
    const ULONG reg = BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK;
    const ULONG request = BC250_PHX_DCN314_OTG_MASTER_LOCK_MASK;
    NTSTATUS recovery = STATUS_SUCCESS;
    NTSTATUS release = PhxDcnWriteSeg2(Kmd, Dcn, reg, 0u);
    if (NT_SUCCESS(release)) release = PhxDcnCheckDisplayReg(Kmd, Dcn, reg, 0u, request);
    if (!NT_SUCCESS(release)) {
        ULONG value = 0u;
        recovery = PhxDcnReadSeg2(Kmd, Dcn, reg, &value);
        if (NT_SUCCESS(recovery) && value == 0xffffffffu) recovery = STATUS_DEVICE_DATA_ERROR;
        if (NT_SUCCESS(recovery) && (value & request)) {
            recovery = PhxDcnWriteSeg2(Kmd, Dcn, reg, 0u);
            if (NT_SUCCESS(recovery)) recovery = PhxDcnCheckDisplayReg(Kmd, Dcn, reg, 0u, request);
        }
    }
    if (Recovery != NULL) *Recovery = recovery;
    return NT_SUCCESS(Cause) ? release : Cause;
}

static NTSTATUS
PhxDcnCheckOtgTiming(_In_ const PHOENIX_KMD_STATE *Kmd,
                     _In_ const PHOENIX_DCN314_STATE *Dcn,
                     ULONG Total,
                     ULONG Minimum,
                     ULONG Maximum,
                     ULONG Blank,
                     ULONG Sync,
                     BOOLEAN CheckOffset)
{
    NTSTATUS status;
    status = PhxDcnCheckDisplayReg(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_TOTAL,
                                    Total, BC250_PHX_DCN314_OTG_V_TOTAL_MASK);
    if (!NT_SUCCESS(status)) return status;
    status = PhxDcnCheckDisplayReg(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_TOTAL_MIN,
                                    Minimum, BC250_PHX_DCN314_OTG_V_TOTAL_MIN_MASK);
    if (!NT_SUCCESS(status)) return status;
    status = PhxDcnCheckDisplayReg(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_TOTAL_MAX,
                                    Maximum, BC250_PHX_DCN314_OTG_V_TOTAL_MAX_MASK);
    if (!NT_SUCCESS(status)) return status;
    status = PhxDcnCheckDisplayReg(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_BLANK_START_END, Blank,
                                    BC250_PHX_DCN314_OTG_V_BLANK_START_MASK | BC250_PHX_DCN314_OTG_V_BLANK_END_MASK);
    if (!NT_SUCCESS(status)) return status;
    status = PhxDcnCheckDisplayReg(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_SYNC_A, Sync,
                                    BC250_PHX_DCN314_OTG_V_SYNC_A_START_MASK | BC250_PHX_DCN314_OTG_V_SYNC_A_END_MASK);
    if (!NT_SUCCESS(status) || !CheckOffset) return status;
    return PhxDcnCheckDisplayReg(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_BLANK_OFFSET_0,
                                  (ULONG)Bc250PhxDcn314PatchBlankOffset0VBlankEnd(0u, (uint32_t)Blank),
                                  BC250_PHX_DCN314_BLANK_OFF0_V_BLANK_END_MASK);
}

typedef struct _PHX_DCN_OTG_VTIMING_CTX {
    BC250_DEVICE *Device;
    const PHOENIX_KMD_STATE *Kmd;
    PHOENIX_DCN314_STATE *Dcn;
    ULONG VTotalReg;
    ULONG VTotalMinReg;
    ULONG VTotalMaxReg;
    ULONG VBlankStartEndReg;
    ULONG VSyncAReg;
    BOOLEAN PatchBlankOffset0;
    ULONG CurrentLines;
    uint32_t SafeMinLine;
    uint32_t SafeMaxLine;
    uint32_t HardMaxLine;
    BOOLEAN StrictWindow;
    NTSTATUS Status;
} PHX_DCN_OTG_VTIMING_CTX;

/* Check the hard limit even on the serialized path. The earlier wait
 * does not protect against a delay before the interrupt callback. */
static NTSTATUS
PhxDcnCheckOtgBeam(_In_ const PHX_DCN_OTG_VTIMING_CTX *Ctx)
{
    ULONG pos = 0u;
    NTSTATUS status = PhxDcnReadSeg2(Ctx->Kmd, Ctx->Dcn, BC250_PHX_DCN314_OTG0_STATUS_POSITION, &pos);
    if (!NT_SUCCESS(status)) return status;
    pos &= BC250_PHX_DCN314_OTG_POS_VERT_MASK;
    if (pos >= Ctx->HardMaxLine) return STATUS_RETRY;
    if (Ctx->StrictWindow &&
        !Bc250PhxDcn314VCountInSafeWindow((uint32_t)pos, Ctx->SafeMinLine, Ctx->SafeMaxLine)) {
        return STATUS_RETRY;
    }
    return STATUS_SUCCESS;
}

/* Require both our request bit and the acknowledgement. A stale ACK alone
 * cannot authorize a payload. Cap the last passive step at the remaining time. */
static NTSTATUS
PhxDcnWaitOtgMaster(_Inout_ BC250_DEVICE *Device,
                    _In_ const PHOENIX_KMD_STATE *Kmd,
                    _In_ const PHOENIX_DCN314_STATE *Dcn,
                    BOOLEAN Passive)
{
    const ULONG limit = Passive ? PHX_DCN_PASSIVE_LOCK_MAX_US : PHX_DCN_LOCK_STALL_MAX_US;
    const ULONG locked = BC250_PHX_DCN314_OTG_MASTER_LOCK_MASK | BC250_PHX_DCN314_OTG_MASTER_LOCK_STATUS_MASK;
    ULONG waited = 0u;

    for (;;) {
        ULONG value = 0u;
        ULONG step;
        NTSTATUS status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK, &value);
        if (!NT_SUCCESS(status)) return status;
        if (value == 0xffffffffu) return STATUS_DEVICE_DATA_ERROR;
        if ((value & locked) == locked) return STATUS_SUCCESS;
        if (waited >= limit) {
            InterlockedIncrement(&Device->DcnLockTimeouts);
            return STATUS_IO_TIMEOUT;
        }
        step = waited < PHX_DCN_LOCK_STALL_MAX_US ? 1u : 50u;
        if (step > limit - waited) step = limit - waited;
        KeStallExecutionProcessor(step);
        waited += step;
    }
}

/* A rejected write has not issued a request. Once issued, release it
 * even if the bounded acknowledgement poll fails. */
static NTSTATUS
PhxDcnLockOtgMaster(_Inout_ BC250_DEVICE *Device,
                    _In_ const PHOENIX_KMD_STATE *Kmd,
                    _In_ const PHOENIX_DCN314_STATE *Dcn)
{
    NTSTATUS status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK,
                                      BC250_PHX_DCN314_OTG_MASTER_LOCK_MASK);
    if (!NT_SUCCESS(status)) return status;
    status = PhxDcnWaitOtgMaster(Device, Kmd, Dcn, FALSE);
    return NT_SUCCESS(status) ? status : PhxDcnReleaseOtgMaster(Kmd, Dcn, status, NULL);
}

static NTSTATUS
PhxDcnWriteOtgTiming(_In_ const PHX_DCN_OTG_VTIMING_CTX *Ctx)
{
    const PHOENIX_KMD_STATE *Kmd = Ctx->Kmd;
    PHOENIX_DCN314_STATE *Dcn = Ctx->Dcn;
    NTSTATUS status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_TOTAL, Ctx->VTotalReg);
    if (!NT_SUCCESS(status)) return status;

    /* Only a fully verified commit can publish an active mode again.
     * Keep the saved request for resume. Synchronization can itself
     * report an error after this callback has changed the registers. */
    Dcn->ActiveRefreshIndex = PHOENIX_DCN314_MAX_REFRESH_MODES;
    Dcn->OtgTimingModified = TRUE;
    status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_TOTAL_MAX, Ctx->VTotalMaxReg);
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_TOTAL_MIN, Ctx->VTotalMinReg);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_BLANK_START_END, Ctx->VBlankStartEndReg);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_V_SYNC_A, Ctx->VSyncAReg);
    }
    if (NT_SUCCESS(status) && Ctx->PatchBlankOffset0) {
        ULONG bo0 = 0u;
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_BLANK_OFFSET_0, &bo0);
        if (NT_SUCCESS(status) && bo0 == 0xffffffffu) return STATUS_DEVICE_DATA_ERROR;
        if (NT_SUCCESS(status)) {
            ULONG newBo0 = (ULONG)Bc250PhxDcn314PatchBlankOffset0VBlankEnd((uint32_t)bo0,
                                                                          (uint32_t)Ctx->VBlankStartEndReg);
            if (newBo0 != bo0) {
                status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_BLANK_OFFSET_0, newBo0);
            }
        }
    }
    return status;
}

/* The DIRQL path does not sleep, allocate memory or log. */
static NTSTATUS
PhxDcnProgramOtgVTimingCore(_In_ const PHX_DCN_OTG_VTIMING_CTX *Ctx)
{
    BOOLEAN cleared = FALSE;
    NTSTATUS status;

    if (Ctx->Dcn->HwAccessLost) return STATUS_DEVICE_NOT_READY;
    status = PhxDcnCheckOtgBeam(Ctx);
    if (!NT_SUCCESS(status)) return status;

    status = PhxDcnClearOtgLockControls(Ctx->Kmd, Ctx->Dcn, &cleared);
    if (cleared) Ctx->Dcn->OtgLockCtlModified = TRUE;
    if (!NT_SUCCESS(status)) return status;

    status = PhxDcnLockOtgMaster(Ctx->Device, Ctx->Kmd, Ctx->Dcn);
    if (!NT_SUCCESS(status)) return status;
    status = PhxDcnCheckOtgBeam(Ctx);
    if (NT_SUCCESS(status)) status = PhxDcnWriteOtgTiming(Ctx);
    status = PhxDcnReleaseOtgMaster(Ctx->Kmd, Ctx->Dcn, status, NULL);
    if (!NT_SUCCESS(status)) return status;

    return PhxDcnCheckOtgTiming(Ctx->Kmd, Ctx->Dcn, Ctx->VTotalReg, Ctx->VTotalMinReg,
                                Ctx->VTotalMaxReg, Ctx->VBlankStartEndReg, Ctx->VSyncAReg,
                                Ctx->PatchBlankOffset0);
}

static BOOLEAN
PhxDcnProgramOtgVTimingSynchronized(_In_ PVOID Context)
{
    PHX_DCN_OTG_VTIMING_CTX *ctx;

    ctx = (PHX_DCN_OTG_VTIMING_CTX *)Context;
    if (ctx == NULL) {
        return FALSE;
    }
    ctx->Status = PhxDcnProgramOtgVTimingCore(ctx);
    return NT_SUCCESS(ctx->Status) ? TRUE : FALSE;
}

static NTSTATUS
PhxDcnSetOtgWindow(_Inout_ PHX_DCN_OTG_VTIMING_CTX *Ctx)
{
    ULONG total = 0u;
    ULONG blank = 0u;
    ULONG sync = 0u;
    uint32_t strict = 0u;
    NTSTATUS status;

    status = PhxDcnReadSeg2(Ctx->Kmd, Ctx->Dcn, BC250_PHX_DCN314_OTG0_V_TOTAL, &total);
    if (!NT_SUCCESS(status)) return status;
    status = PhxDcnReadSeg2(Ctx->Kmd, Ctx->Dcn, BC250_PHX_DCN314_OTG0_V_BLANK_START_END, &blank);
    if (!NT_SUCCESS(status)) return status;
    status = PhxDcnReadSeg2(Ctx->Kmd, Ctx->Dcn, BC250_PHX_DCN314_OTG0_V_SYNC_A, &sync);
    if (!NT_SUCCESS(status)) return status;
    if (!Bc250PhxDcn314CalcOtgVTimingSafeWindow(total, blank, sync,
                                                Ctx->VTotalReg, Ctx->VBlankStartEndReg, Ctx->VSyncAReg,
                                                &Ctx->SafeMinLine, &Ctx->SafeMaxLine,
                                                &Ctx->HardMaxLine, &strict)) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    Ctx->StrictWindow = strict != 0u ? TRUE : FALSE;
    Ctx->CurrentLines = (total & BC250_PHX_DCN314_OTG_V_TOTAL_MASK) + 1u;
    return STATUS_SUCCESS;
}

/* At PASSIVE_LEVEL prefer the common blank interval. An unchanged
 * performance counter must not prevent a timeout. */
static NTSTATUS
PhxDcnWaitOtgSafeBeamWindowPassive(_In_ const PHX_DCN_OTG_VTIMING_CTX *Ctx)
{
    const BC250_DEVICE *device = Ctx->Device;
    ULONG winMin = Ctx->StrictWindow ? Ctx->SafeMinLine : 0u;
    ULONG winMax = Ctx->StrictWindow ? Ctx->SafeMaxLine : Ctx->HardMaxLine;
    LARGE_INTEGER startQpc = KeQueryPerformanceCounter(NULL);
    ULONG waited = 0u;

    while (waited < PHX_DCN_OTG_SAFE_WAIT_MAX_US) {
        ULONG pos = 0u;
        ULONG lines;
        NTSTATUS status = PhxDcnReadSeg2(Ctx->Kmd, Ctx->Dcn, BC250_PHX_DCN314_OTG0_STATUS_POSITION, &pos);
        if (!NT_SUCCESS(status)) return status;
        pos &= BC250_PHX_DCN314_OTG_POS_VERT_MASK;
        if (Bc250PhxDcn314VCountInSafeWindow(pos, winMin, winMax)) return STATUS_SUCCESS;

        if (device->DcnQpcFrequency > 0) {
            LARGE_INTEGER now = KeQueryPerformanceCounter(NULL);
            LONG us = PhxDcnQpcUs(now.QuadPart - startQpc.QuadPart, device->DcnQpcFrequency);
            if (us >= (LONG)PHX_DCN_OTG_SAFE_WAIT_MAX_US) break;
        }
        lines = (pos < winMin) ? winMin - pos :
                ((pos < Ctx->CurrentLines) ? Ctx->CurrentLines - pos : 0u) + winMin;
        if (lines > 1000u && PHX_DCN_OTG_SAFE_WAIT_MAX_US - waited >= 1000u) {
            LARGE_INTEGER delay;
            delay.QuadPart = -10000LL;
            (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
            waited += 1000u;
        } else {
            KeStallExecutionProcessor(10u);
            waited += 10u;
        }
    }
    return STATUS_RETRY;
}

static NTSTATUS
PhxDcnRestoreOtgSerialized(_Inout_ PHX_DCN_OTG_VTIMING_CTX *Ctx)
{
    NTSTATUS status;
    if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
        status = PhxDcnWaitOtgSafeBeamWindowPassive(Ctx);
        if (status == STATUS_RETRY && !Ctx->StrictWindow) return STATUS_IO_TIMEOUT;
        if (!NT_SUCCESS(status) && status != STATUS_RETRY) return status;
        Ctx->StrictWindow = FALSE;
    } else {
        ULONG waited = 0u;
        Ctx->StrictWindow = FALSE;
        for (;;) {
            status = PhxDcnCheckOtgBeam(Ctx);
            if (status != STATUS_RETRY) break;
            if (waited >= PHX_DCN_RESTORE_POLL_MAX_US) return STATUS_IO_TIMEOUT;
            KeStallExecutionProcessor(50u);
            waited += 50u;
        }
        if (!NT_SUCCESS(status)) return status;
    }
    return PhxDcnProgramOtgVTimingCore(Ctx);
}

static NTSTATUS
PhxDcnCommitOtgSynchronized(_Inout_ PHX_DCN_OTG_VTIMING_CTX *Ctx)
{
    BC250_DEVICE *device = Ctx->Device;
    ULONG attempt;

    for (attempt = 0u; attempt < 3u; ++attempt) {
        NTSTATUS status;
        BOOLEAN returned = FALSE;

        /* Allow the wider window on the last attempt only. */
        if (attempt == 2u) Ctx->StrictWindow = FALSE;
        status = PhxDcnWaitOtgSafeBeamWindowPassive(Ctx);
        if (status == STATUS_RETRY) {
            if (Ctx->StrictWindow) continue;
            return STATUS_IO_TIMEOUT;
        }
        if (!NT_SUCCESS(status)) return status;
        Ctx->Status = STATUS_DEVICE_NOT_READY;
        status = device->Dxgk.DxgkCbSynchronizeExecution(
            device->Dxgk.DeviceHandle, PhxDcnProgramOtgVTimingSynchronized, Ctx, 0u, &returned);
        if (!NT_SUCCESS(status)) return status;
        if (returned) return Ctx->Status;
        if (NT_SUCCESS(Ctx->Status)) return STATUS_UNSUCCESSFUL;
        if (Ctx->Status != STATUS_RETRY) return Ctx->Status;
    }
    return STATUS_RETRY;
}

static NTSTATUS
PhxDcnProgramOtgVTiming(_Inout_ BC250_DEVICE *Device,
                        _In_ const PHOENIX_KMD_STATE *Kmd,
                        _Inout_ PHOENIX_DCN314_STATE *Dcn,
                        ULONG VTotalReg,
                        ULONG VTotalMinReg,
                        ULONG VTotalMaxReg,
                        ULONG VBlankStartEndReg,
                        ULONG VSyncAReg,
                        BOOLEAN Serialized)
{
    PHX_DCN_OTG_VTIMING_CTX ctx;
    NTSTATUS status;

    if (Device == NULL || Kmd == NULL || Dcn == NULL || Dcn->HwAccessLost) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (!Serialized && (KeGetCurrentIrql() != PASSIVE_LEVEL || Device->Dxgk.DxgkCbSynchronizeExecution == NULL)) {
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
        ctx.PatchBlankOffset0 = TRUE;
    ctx.Status = STATUS_DEVICE_NOT_READY;
    status = PhxDcnSetOtgWindow(&ctx);
    if (!NT_SUCCESS(status)) return status;
    return Serialized ? PhxDcnRestoreOtgSerialized(&ctx) : PhxDcnCommitOtgSynchronized(&ctx);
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
    status = PhxDcnCheckOtgMasterIdle(Kmd, Dcn);
    if (!NT_SUCCESS(status)) return status;
    status = PhxDcnLockOtgMaster(Device, Kmd, Dcn);
    if (!NT_SUCCESS(status)) return status;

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

    return PhxDcnReleaseOtgMaster(Kmd, Dcn, status, NULL);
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
    BOOLEAN LockControlsWritten;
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
    status = PhxDcnReadOtgGlobals(Kmd, Dcn, &Snap->GlobalCtrl0, &Snap->GlobalCtrl1, &Snap->GlobalCtrl2);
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

/* An unconfirmed release at startup forbids fallback to the inherited display. */
static NTSTATUS
PhxDcnReleaseHotswapMaster(_In_ const PHOENIX_KMD_STATE *Kmd,
                           _Inout_ PHOENIX_DCN314_STATE *Dcn,
                           NTSTATUS Cause)
{
    NTSTATUS recovery;
    NTSTATUS release = PhxDcnReleaseOtgMaster(Kmd, Dcn, STATUS_SUCCESS, &recovery);
    if (!NT_SUCCESS(recovery)) {
        Dcn->FatalStartMutation = TRUE;
        Dcn->HwAccessLost = TRUE;
        GuardLog("phx-dcn314: FATAL master release 0x%08X recovery 0x%08X after 0x%08X",
                 (ULONG)release, (ULONG)recovery, (ULONG)Cause);
    }
    return NT_SUCCESS(Cause) ? release : Cause;
}

/* Disable OTG0 master-update-lock double-buffer mode (Linux optc3_lock_doublebuffer_disable)
 * and acquire OTG0_MASTER_UPDATE_LOCK with bounded PASSIVE_LEVEL keepout retry. */
static NTSTATUS
PhxDcnAcquireOtg0LockPassive(_Inout_ BC250_DEVICE *Device,
                             _In_ const PHOENIX_KMD_STATE *Kmd,
                             _Inout_ PHOENIX_DCN314_STATE *Dcn,
                             _Out_ BOOLEAN *OutMutated)
{
    uint32_t g0 = 0u, g1 = 0u, g2 = 0u;
    uint32_t n0 = 0u, n1 = 0u, n2 = 0u;
    NTSTATUS status;

    *OutMutated = FALSE;
    if (Dcn->HwAccessLost) return STATUS_DEVICE_NOT_READY;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    status = PhxDcnCheckOtgMasterIdle(Kmd, Dcn);
    if (!NT_SUCCESS(status)) return status;
    status = PhxDcnReadOtgGlobals(Kmd, Dcn, &g0, &g1, &g2);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    Bc250PhxDcn314ClearOtgLockDb(g0, g1, g2, &n0, &n1, &n2);
    if (n0 != g0) {
        status = PhxDcnWriteOtgLockWord(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL0, n0, FALSE, OutMutated);
    }
    if (NT_SUCCESS(status) && n1 != g1) {
        status = PhxDcnWriteOtgLockWord(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL1, n1, FALSE, OutMutated);
    }
    if (NT_SUCCESS(status) && n2 != g2) {
        status = PhxDcnWriteOtgLockWord(Kmd, Dcn, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL2, n2, FALSE, OutMutated);
    }
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK,
                             BC250_PHX_DCN314_OTG_MASTER_LOCK_MASK);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = PhxDcnWaitOtgMaster(Device, Kmd, Dcn, TRUE);
    return NT_SUCCESS(status) ? status : PhxDcnReleaseHotswapMaster(Kmd, Dcn, status);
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
                          _Inout_ PHOENIX_DCN314_STATE *Dcn,
                          NTSTATUS WriteStatus)
{
    NTSTATUS status = PhxDcnReleaseHotswapMaster(Kmd, Dcn, WriteStatus);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    return PhxDcnWaitDsclLatch(Kmd, Dcn);
}

static NTSTATUS
PhxDcnClearUnderflow(_In_ const PHOENIX_KMD_STATE *Kmd,
                     _In_ const PHOENIX_DCN314_STATE *Dcn,
                     ULONG Reg, ULONG Clear)
{
    ULONG value = 0u;
    NTSTATUS status = PhxDcnReadSeg2(Kmd, Dcn, Reg, &value);
    if (!NT_SUCCESS(status)) return status;
    if (value == 0xffffffffu) return STATUS_DEVICE_DATA_ERROR;
    return PhxDcnWriteSeg2(Kmd, Dcn, Reg, value | Clear);
}

/* After a passive update or rollback, wait for a new frame before
 * trusting reads of the buffered registers. */
static NTSTATUS
PhxDcnWaitHotswapFrame(_In_ const PHOENIX_KMD_STATE *Kmd,
                        _In_ const PHOENIX_DCN314_STATE *Dcn)
{
    const ULONG reg = BC250_PHX_DCN314_OTG0_STATUS_FRAME_COUNT;
    const ULONG mask = BC250_PHX_DCN314_OTG_FRAME_COUNT_MASK;
    ULONG firstFrame = 0u;
    ULONG waited = 0u;
    NTSTATUS status = PhxDcnReadSeg2(Kmd, Dcn, reg, &firstFrame);
    if (!NT_SUCCESS(status)) return status;
    if (firstFrame == 0xffffffffu) return STATUS_DEVICE_DATA_ERROR;

    for (;;) {
        ULONG now = 0u;
        status = PhxDcnReadSeg2(Kmd, Dcn, reg, &now);
        if (!NT_SUCCESS(status)) return status;
        if (now == 0xffffffffu) return STATUS_DEVICE_DATA_ERROR;
        if (((firstFrame ^ now) & mask) != 0u) return STATUS_SUCCESS;
        if (waited >= PHX_DCN_RESTORE_POLL_MAX_US) return STATUS_IO_TIMEOUT;
        KeStallExecutionProcessor(PHX_DCN_POLL_STEP_US);
        waited += PHX_DCN_POLL_STEP_US;
    }
}

/* DCN 3.1.4 register fields in the saved payload. Do not compare reserved
 * bits, self-clearing commands, live partition counts or the current bank.
 * Keep the list in read-only storage, off the kernel stack. */
static NTSTATUS
PhxDcnCheckRollbackWords(_In_ const PHOENIX_KMD_STATE *Kmd,
                         _In_ const PHOENIX_DCN314_STATE *Dcn,
                         _In_ const PHX_DCN_HOTSWAP_SNAPSHOT *Snap)
{
#define PHX_SAVED_WORD(Reg, Member, Mask) \
    { BC250_PHX_DCN314_##Reg, FIELD_OFFSET(PHX_DCN_HOTSWAP_SNAPSHOT, Member), Mask }
    static const struct { ULONG Reg, Offset, Mask; } words[] = {
        PHX_SAVED_WORD(DSCL0_SCL_MODE, Dscl0.SclMode, 0x01110107u),
        PHX_SAVED_WORD(DSCL0_DSCL_CONTROL, Dscl0.DsclControl, 0x00000001u),
        PHX_SAVED_WORD(DSCL0_DSCL_AUTOCAL, Dscl0.DsclAutocal, 0x00003303u),
        PHX_SAVED_WORD(DSCL0_RECOUT_START, Dscl0.RecoutStart, 0x1fff1fffu),
        PHX_SAVED_WORD(DSCL0_RECOUT_SIZE, Dscl0.RecoutSize, 0x3fff3fffu),
        PHX_SAVED_WORD(DSCL0_MPC_SIZE, Dscl0.MpcSize, 0x3fff3fffu),
        PHX_SAVED_WORD(DSCL0_LB_DATA_FORMAT, Dscl0.LbDataFormat, 0x00000011u),
        PHX_SAVED_WORD(DSCL0_LB_MEMORY_CTRL, Dscl0.LbMemoryCtrl, 0x00003f03u),
        PHX_SAVED_WORD(DSCL0_DSCL_MEM_PWR_CTRL, Dscl0.MemPwrCtrl, 0x17777777u),
        PHX_SAVED_WORD(HUBP0_PRI_VIEWPORT_DIMENSION, PriVpDim, 0x3fff3fffu),
        PHX_SAVED_WORD(HUBP0_PRI_VIEWPORT_START, PriVpStart, 0x3fff3fffu),
        PHX_SAVED_WORD(HUBP0_SEC_VIEWPORT_DIMENSION, SecVpDim, 0x3fff3fffu),
        PHX_SAVED_WORD(HUBP0_SEC_VIEWPORT_START, SecVpStart, 0x3fff3fffu),
        PHX_SAVED_WORD(HUBP0_PRI_VIEWPORT_DIMENSION_C, PriVpDimC, 0x3fff3fffu),
        PHX_SAVED_WORD(HUBP0_PRI_VIEWPORT_START_C, PriVpStartC, 0x3fff3fffu),
        PHX_SAVED_WORD(HUBP0_SEC_VIEWPORT_DIMENSION_C, SecVpDimC, 0x3fff3fffu),
        PHX_SAVED_WORD(HUBP0_SEC_VIEWPORT_START_C, SecVpStartC, 0x3fff3fffu),
        PHX_SAVED_WORD(HUBPREQ0_SURFACE_PITCH, SurfacePitch, 0x3fff3fffu),
        PHX_SAVED_WORD(HUBPREQ0_SURFACE_CONTROL, SurfaceControl, 0x000f7f7fu),
        PHX_SAVED_WORD(HUBP0_DCHUBP_CNTL, DchubpCntl, 0x0b00f7f5u),
        PHX_SAVED_WORD(HUBP0_HUBPREQ_DEBUG_DB, HubpreqDebugDb, 0xffffffffu),
        PHX_SAVED_WORD(HUBPRET0_HUBPRET_CONTROL, HubpretControl, 0x00ff9ff0u),
        PHX_SAVED_WORD(HUBPREQ0_DCN_DMDATA_VM_CNTL, DmdataVmCntl, 0x0000ffffu),
        PHX_SAVED_WORD(HUBP0_DCHUBP_REQ_SIZE_CONFIG, RqDlgTtu.ReqSizeConfig, 0x077f1f77u),
        PHX_SAVED_WORD(HUBP0_DCHUBP_REQ_SIZE_CONFIG_C, RqDlgTtu.ReqSizeConfigC, 0x007f1f77u),
        PHX_SAVED_WORD(HUBPREQ0_DCN_EXPANSION_MODE, RqDlgTtu.ExpansionMode, 0x000000ffu),
        PHX_SAVED_WORD(HUBPREQ0_BLANK_OFFSET_0, RqDlgTtu.BlankOffset0, 0x7fff1fffu),
        PHX_SAVED_WORD(HUBPREQ0_BLANK_OFFSET_1, RqDlgTtu.BlankOffset1, 0x0003ffffu),
        PHX_SAVED_WORD(HUBPREQ0_DST_DIMENSIONS, RqDlgTtu.DstDimensions, 0x001fffffu),
        PHX_SAVED_WORD(HUBPREQ0_DST_AFTER_SCALER, RqDlgTtu.DstAfterScaler, 0x00071fffu),
        PHX_SAVED_WORD(HUBPREQ0_PREFETCH_SETTINGS, RqDlgTtu.PrefetchSettings, 0xff3fffffu),
        PHX_SAVED_WORD(HUBPREQ0_PREFETCH_SETTINGS_C, RqDlgTtu.PrefetchSettingsC, 0x003fffffu),
        PHX_SAVED_WORD(HUBPREQ0_VBLANK_PARAMETERS_0, RqDlgTtu.VblankParams0, 0x00003f7fu),
        PHX_SAVED_WORD(HUBPREQ0_VBLANK_PARAMETERS_1, RqDlgTtu.VblankParams1, 0x007fffffu),
        PHX_SAVED_WORD(HUBPREQ0_VBLANK_PARAMETERS_2, RqDlgTtu.VblankParams2, 0x007fffffu),
        PHX_SAVED_WORD(HUBPREQ0_VBLANK_PARAMETERS_3, RqDlgTtu.VblankParams3, 0x007fffffu),
        PHX_SAVED_WORD(HUBPREQ0_VBLANK_PARAMETERS_4, RqDlgTtu.VblankParams4, 0x007fffffu),
        PHX_SAVED_WORD(HUBPREQ0_FLIP_PARAMETERS_0, RqDlgTtu.FlipParams0, 0x00003f7fu),
        PHX_SAVED_WORD(HUBPREQ0_FLIP_PARAMETERS_1, RqDlgTtu.FlipParams1, 0x007fffffu),
        PHX_SAVED_WORD(HUBPREQ0_FLIP_PARAMETERS_2, RqDlgTtu.FlipParams2, 0x007fffffu),
        PHX_SAVED_WORD(HUBPREQ0_NOM_PARAMETERS_0, RqDlgTtu.NomParams0, 0x0001ffffu),
        PHX_SAVED_WORD(HUBPREQ0_NOM_PARAMETERS_1, RqDlgTtu.NomParams1, 0x007fffffu),
        PHX_SAVED_WORD(HUBPREQ0_NOM_PARAMETERS_2, RqDlgTtu.NomParams2, 0x0001ffffu),
        PHX_SAVED_WORD(HUBPREQ0_NOM_PARAMETERS_3, RqDlgTtu.NomParams3, 0x007fffffu),
        PHX_SAVED_WORD(HUBPREQ0_NOM_PARAMETERS_4, RqDlgTtu.NomParams4, 0x0001ffffu),
        PHX_SAVED_WORD(HUBPREQ0_NOM_PARAMETERS_5, RqDlgTtu.NomParams5, 0x007fffffu),
        PHX_SAVED_WORD(HUBPREQ0_NOM_PARAMETERS_6, RqDlgTtu.NomParams6, 0x0001ffffu),
        PHX_SAVED_WORD(HUBPREQ0_NOM_PARAMETERS_7, RqDlgTtu.NomParams7, 0x007fffffu),
        PHX_SAVED_WORD(HUBPREQ0_PER_LINE_DELIVERY_PRE, RqDlgTtu.PerLineDeliveryPre, 0x1fff1fffu),
        PHX_SAVED_WORD(HUBPREQ0_PER_LINE_DELIVERY, RqDlgTtu.PerLineDelivery, 0x1fff1fffu),
        PHX_SAVED_WORD(HUBPREQ0_REF_FREQ_TO_PIX_FREQ, RqDlgTtu.RefFreqToPixFreq, 0x001fffffu),
        PHX_SAVED_WORD(HUBPREQ0_DCN_TTU_QOS_WM, RqDlgTtu.TtuQosWm, 0x3fff3fffu),
        PHX_SAVED_WORD(HUBPREQ0_DCN_GLOBAL_TTU_CNTL, RqDlgTtu.GlobalTtuCntl, 0xfbffffffu),
        PHX_SAVED_WORD(HUBPREQ0_DCN_SURF0_TTU_CNTL0, RqDlgTtu.Surf0TtuCntl0, 0x1f7fffffu),
        PHX_SAVED_WORD(HUBPREQ0_DCN_SURF0_TTU_CNTL1, RqDlgTtu.Surf0TtuCntl1, 0x007fffffu),
        PHX_SAVED_WORD(HUBPREQ0_DCN_SURF1_TTU_CNTL0, RqDlgTtu.Surf1TtuCntl0, 0x1f7fffffu),
        PHX_SAVED_WORD(HUBPREQ0_DCN_SURF1_TTU_CNTL1, RqDlgTtu.Surf1TtuCntl1, 0x007fffffu),
        PHX_SAVED_WORD(HUBPREQ0_DCN_CUR0_TTU_CNTL0, RqDlgTtu.Cur0TtuCntl0, 0x1f7fffffu),
        PHX_SAVED_WORD(HUBPREQ0_DCN_CUR0_TTU_CNTL1, RqDlgTtu.Cur0TtuCntl1, 0x007fffffu),
        PHX_SAVED_WORD(HUBPREQ0_DCN_CUR1_TTU_CNTL1, RqDlgTtu.Cur1TtuCntl1, 0x007fffffu),
    };
#undef PHX_SAVED_WORD
    size_t i;
    for (i = 0u; i < sizeof(words) / sizeof(words[0]); ++i) {
        uint32_t expected;
        NTSTATUS status;
        if (words[i].Reg == BC250_PHX_DCN314_HUBPREQ0_SURFACE_CONTROL && !Snap->SurfaceControlWritten) {
            continue;
        }
        RtlCopyMemory(&expected, (const UCHAR *)Snap + words[i].Offset, sizeof(expected));
        status = PhxDcnCheckDisplayReg(Kmd, Dcn, words[i].Reg, expected, words[i].Mask);
        if (!NT_SUCCESS(status)) {
            GuardLog("phx-dcn314: rollback register 0x%X failed 0x%08X", words[i].Reg, (ULONG)status);
            return status;
        }
    }
    return STATUS_SUCCESS;
}

/* Recheck the latch after readback. A stopped pipe, a pending transfer or
 * an underflow cannot confirm that the inherited display can be used. */
static NTSTATUS
PhxDcnCheckRollbackScanout(_In_ const PHOENIX_KMD_STATE *Kmd,
                           _In_ const PHOENIX_DCN314_STATE *Dcn)
{
    static const struct { ULONG Reg, Expected, Mask; } checks[] = {
        { BC250_PHX_DCN314_OTG0_CONTROL, BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK,
          BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK },
        { BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK, 0u,
          BC250_PHX_DCN314_OTG_MASTER_LOCK_MASK | BC250_PHX_DCN314_OTG_MASTER_LOCK_STATUS_MASK },
        { BC250_PHX_DCN314_OTG0_DOUBLE_BUFFER_CONTROL, 0u, BC250_PHX_DCN314_OTG_DBUF_UPDATE_PENDING_MASK },
        { BC250_PHX_DCN314_DSCL0_DSCL_UPDATE, 0u, BC250_PHX_DCN314_DSCL_UPDATE_PENDING_MASK },
        { BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL, 0u,
          BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING | BC250_PHX_DCN314_FLIP_CONTROL_UPDATE_LOCK },
        { BC250_PHX_DCN314_ODM0_OPTC_INPUT_GLOBAL_CONTROL, 0u,
          BC250_PHX_DCN314_OPTC_UNDERFLOW_OCCURRED_STATUS | BC250_PHX_DCN314_OPTC_UNDERFLOW_OCCURRED_CURRENT },
        { BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, 0u,
          BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN | BC250_PHX_DCN314_DCHUBP_CNTL_SOFT_RESET |
          BC250_PHX_DCN314_DCHUBP_CNTL_VTG_SEL_MASK | BC250_PHX_DCN314_DCHUBP_CNTL_SEG_ALLOC_ERR_STATUS |
          BC250_PHX_DCN314_DCHUBP_CNTL_UNDERFLOW_STATUS_MASK },
    };
    size_t i;
    for (i = 0u; i < sizeof(checks) / sizeof(checks[0]); ++i) {
        NTSTATUS status = PhxDcnCheckDisplayReg(Kmd, Dcn, checks[i].Reg, checks[i].Expected, checks[i].Mask);
        if (!NT_SUCCESS(status)) return status;
    }
    return STATUS_SUCCESS;
}

/* Atomically roll back DSCL0, HUBP0, HUBPREQ0/HUBPRET0, and OTG0 global lock
 * registers from pre-reset snapshot under OTG0_MASTER_UPDATE_LOCK. */
static NTSTATUS
PhxDcnRollbackHotswapSnapshot(_Inout_ BC250_DEVICE *Device,
                              _In_ const PHOENIX_KMD_STATE *Kmd,
                              _Inout_ PHOENIX_DCN314_STATE *Dcn,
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
    if (NT_SUCCESS(status) && (Snap->LockControlsWritten || lockMut)) {
        status = PhxDcnRestoreOtgGlobals(Kmd, Dcn, Snap->GlobalCtrl0, Snap->GlobalCtrl1, Snap->GlobalCtrl2);
    }
    if (NT_SUCCESS(status)) status = PhxDcnWaitHotswapFrame(Kmd, Dcn);
    if (NT_SUCCESS(status)) status = PhxDcnCheckRollbackWords(Kmd, Dcn, Snap);
    if (NT_SUCCESS(status)) status = PhxDcnCheckRollbackScanout(Kmd, Dcn);
    return status;
}

/* Keep the original error. Failure to confirm recovery also rules out
 * fallback to the inherited display and any further register access. */
static NTSTATUS
PhxDcnRecoverHotswap(_Inout_ BC250_DEVICE *Device,
                     _In_ const PHOENIX_KMD_STATE *Kmd,
                     _Inout_ PHOENIX_DCN314_STATE *Dcn,
                     _In_ const PHX_DCN_HOTSWAP_SNAPSHOT *Snap,
                     BOOLEAN Mutated,
                     NTSTATUS Cause)
{
    NTSTATUS status;
    if (!Mutated || Dcn->HwAccessLost) return Cause;

    status = PhxDcnRollbackHotswapSnapshot(Device, Kmd, Dcn, Snap);
    if (!NT_SUCCESS(status)) {
        Dcn->FatalStartMutation = TRUE;
        Dcn->HwAccessLost = TRUE;
        GuardLog("phx-dcn314: FATAL hot-swap rollback failed (0x%08X) after err 0x%08X",
                 (ULONG)status, (ULONG)Cause);
    } else {
        GuardLog("phx-dcn314: hot-swap failed (0x%08X), restored the inherited display", (ULONG)Cause);
    }
    return Cause;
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
                                _Inout_ PHOENIX_DCN314_STATE *Dcn,
                                _In_ const BC250_PHX_DCN314_BYPASS_PLAN *Plan,
                                _In_ const BC250_PHX_DCN314_RQ_DLG_TTU_REGS *RqDlgTtu,
                                _Inout_ PHX_DCN_HOTSWAP_SNAPSHOT *Snap,
                                _Out_ BOOLEAN *OutHwMutated)
{
    NTSTATUS status;
    ULONG pitchVal;
    ULONG optcCtrl;
    ULONG hubpCntl;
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
        /* Check before the first write. The lock acquisition checks again after power-up. */
        status = PhxDcnCheckOtgMasterIdle(Kmd, Dcn);
        if (!NT_SUCCESS(status)) return status;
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
    Snap->LockControlsWritten = lockMut;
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

    /* Clear sticky flags before unlock. Preserve the first failed access. */
    if (NT_SUCCESS(status)) {
        status = PhxDcnClearUnderflow(Kmd, Dcn, BC250_PHX_DCN314_ODM0_OPTC_INPUT_GLOBAL_CONTROL,
                                      BC250_PHX_DCN314_OPTC_UNDERFLOW_CLEAR);
    }
    if (NT_SUCCESS(status)) {
        status = PhxDcnClearUnderflow(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL,
                                      BC250_PHX_DCN314_DCHUBP_CNTL_UNDERFLOW_CLEAR_MASK);
    }

    /* 5-6. Release the lock and wait for DSCL0 and HUBP0 to latch. */
    status = PhxDcnFinishHotswapUpdate(Kmd, Dcn, status);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* 7. Wait for one active frame boundary after latch and verify zero OPTC/HUBP underflow. */
    status = PhxDcnWaitHotswapFrame(Kmd, Dcn);
    if (!NT_SUCCESS(status)) return status;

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
        status = PhxDcnRecoverHotswap(Device, Kmd, Dcn, &work->Snap, hwMutated, status);
        ExFreePoolWithTag(pfCheck, PHOENIX_KMD_TAG);
        ExFreePoolWithTag(work, PHOENIX_KMD_TAG);
        return status;
    }

    /* A no-op or a plane-only reset does not own the inherited OTG controls. */
    Dcn->OtgLockCtlModified = work->Snap.LockControlsWritten;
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
        /* An uncertain blank blocks brightness writes. A settled video
         * readback instead proves that the blank did not take effect. */
        if (WantBlank && (dpgCtrl & BC250_PHX_DCN314_DPG_CONTROL_EN_MASK) == 0u &&
            (dpgStatus & BC250_PHX_DCN314_DPG_STATUS_DBUF_PENDING_MASK) == 0u) {
            Dcn->Blanked = FALSE;
        }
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
     * and keep DPG0 blanked while the monitor child is powered off (D3) or
     * its D0 unblank retry is exhausted. */
    if ((!OsRequest && InterlockedCompareExchange(&Device->StartVisibilityPending, 0, 0) != 0) ||
        PhxDcnMonitorOff(dcn) ||
        InterlockedCompareExchange(&dcn->MonitorD0RetryState, 0L, 0L) == 2L) {
        Visible = FALSE;
    }

    status = PhxDcnProgramDpg(kmd, dcn, Visible ? FALSE : TRUE, Touched);
    Device->DcnBlanked = dcn->Blanked;
    return status;
}

/* Both owners use the same DPG state, including an unconfirmed blank. */
static NTSTATUS
PhxDcnSetMonitorBlankStatus(_Inout_ BC250_DEVICE *Device,
                            _In_ const PHOENIX_KMD_STATE *Kmd,
                            _Inout_ PHOENIX_DCN314_STATE *Dcn,
                            BOOLEAN Blank)
{
    NTSTATUS status = PhxDcnProgramDpg(Kmd, Dcn, Blank, NULL);

    Device->DcnBlanked = Dcn->Blanked;
    return status;
}

/* ---- VSync Synchronize Execution Callback --------------------------------- */

typedef struct _PHX_DCN_VSYNC_CHANGE {
    BC250_DEVICE *Device;
    PHOENIX_KMD_STATE *Kmd;
    PHOENIX_DCN314_STATE *Dcn;
    BOOLEAN On;
    BOOLEAN Reconcile;
    NTSTATUS Status;
} PHX_DCN_VSYNC_CHANGE;

static BOOLEAN
PhxDcnOtg0Active(_In_ const BC250_DEVICE *Device)
{
    if (Bc250OtgIsRunning(&Device->Otg[0])) {
        return TRUE;
    }
    return (Device->Otg[0].State == BC250_OTG_UNBOUND &&
            Device->Otg[0].RouteGen == 0 &&
            Device->Otg[0].TargetId == 0u &&
            !Bc250OtgIsBound(&Device->Otg[1]))
               ? TRUE
               : FALSE;
}

static BOOLEAN
PhxDcnTarget0CloneRunning(_In_ const BC250_DEVICE *Device)
{
    return (Bc250OtgIsRunning(&Device->Otg[0]) &&
            Bc250OtgRunningCloneCount(Device->Otg, Device->Otg[0].SourceId) > 1u)
               ? TRUE
               : FALSE;
}

static BOOLEAN
PhxDcnSourceVisible(_In_ const BC250_DEVICE *Device, ULONG SourceId)
{
    if (SourceId < (ULONG)BC250_SCANOUT_SOURCES && SourceId < 32u &&
        (Device->DisplayLifecycle.TargetVisibleMask & (1ul << SourceId)) != 0ul) {
        return TRUE;
    }
    return (SourceId == 0u) ? Device->SourceVisible : FALSE;
}

static BOOLEAN
PhxDcnVsyncOtgDpmsOff(_In_ const BC250_DEVICE *Device, ULONG OtgIndex)
{
    ULONG slot = OtgIndex;

    if (OtgIndex < (ULONG)BC250_OTG_COUNT && Bc250OtgIsRunning(&Device->Otg[OtgIndex])) {
        int childSlot = Bc250DisplayChildIndex(BC250_DISPLAY_BACKEND_DCN_3_1_4,
                                               Device->DcnCaps,
                                               Device->Otg[OtgIndex].TargetId);
        if (childSlot >= 0) {
            slot = (ULONG)childSlot;
        }
    }
    return (Bc250DisplayTargetIsDpmsOff(&Device->DisplayLifecycle, slot) != 0) ? TRUE : FALSE;
}

static BOOLEAN
PhxDcnVsyncWantOtg(_In_ const BC250_DEVICE *Device,
                   ULONG OtgMask,
                   ULONG OtgIndex)
{
    const ULONG bit = 1ul << OtgIndex;

    if (OtgIndex == 0u) {
        const BOOLEAN active = ((OtgMask & 1ul) != 0ul ||
            (OtgMask == 0ul && Device->Otg[0].RouteGen == 0 &&
             !Bc250OtgIsBound(&Device->Otg[0]) && !Bc250OtgIsBound(&Device->Otg[1])))
            ? TRUE : FALSE;
        if (!active) {
            return FALSE;
        }
        if (PhxDcnVsyncOtgDpmsOff(Device, 0u)) {
            /* Keep OTG0 VSync armed while a running non-DPMS-off clone shares
             * OTG0's source so WddmNotifyCloneGateLocked never stalls OTG1. */
            return (PhxDcnTarget0CloneRunning(Device) && !PhxDcnVsyncOtgDpmsOff(Device, 1u))
                       ? TRUE
                       : FALSE;
        }
        return TRUE;
    }
    if ((OtgMask & bit) == 0ul || !Bc250OtgIsRunning(&Device->Otg[OtgIndex])) {
        return FALSE;
    }
    return PhxDcnVsyncOtgDpmsOff(Device, OtgIndex) ? FALSE : TRUE;
}

static BOOLEAN
PhxDcnVsyncResolveTarget(_In_ const PHX_DCN_VSYNC_CHANGE *Chg,
                         ULONG OtgMask,
                         ULONG ArmedMask,
                         ULONG OtgIndex,
                         _Out_ BOOLEAN *OutExpectedEn)
{
    const ULONG bit = 1ul << OtgIndex;

    if (!Chg->On) {
        *OutExpectedEn = FALSE;
        if (Chg->Reconcile) {
            return ((ArmedMask & bit) != 0ul) ? TRUE : FALSE;
        }
        return (OtgIndex == 0u || (ArmedMask & bit) != 0ul) ? TRUE : FALSE;
    }
    if (PhxDcnVsyncWantOtg(Chg->Device, OtgMask, OtgIndex)) {
        *OutExpectedEn = TRUE;
        return TRUE;
    }
    *OutExpectedEn = FALSE;
    return ((ArmedMask & bit) != 0ul) ? TRUE : FALSE;
}

static NTSTATUS
PhxDcnVsyncProgramOne(_In_ const PHOENIX_KMD_STATE *Kmd,
                      _In_ const PHOENIX_DCN314_STATE *Dcn,
                      ULONG OtgIndex,
                      BOOLEAN ExpectedEn,
                      BOOLEAN SkipWriteIfEnabled,
                      _Out_opt_ BOOLEAN *OutAttemptedEnableWrite)
{
    const ULONG gssReg = BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS +
                         OtgIndex * BC250_PHX_DCN314_OTG_STRIDE;
    ULONG curVal = 0u;
    ULONG readBack = 0u;
    BOOLEAN actualEn;
    NTSTATUS st;

    if (OutAttemptedEnableWrite != NULL) {
        *OutAttemptedEnableWrite = FALSE;
    }
    st = PhxDcnReadSeg2(Kmd, Dcn, gssReg, &curVal);
    if (!NT_SUCCESS(st) || curVal == 0xFFFFFFFFu) {
        return NT_SUCCESS(st) ? STATUS_DEVICE_DATA_ERROR : st;
    }
    if (SkipWriteIfEnabled && ExpectedEn &&
        (curVal & BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_INT_EN) != 0u) {
        return STATUS_SUCCESS;
    }
    if (ExpectedEn && OutAttemptedEnableWrite != NULL) {
        *OutAttemptedEnableWrite = TRUE;
    }
    st = PhxDcnWriteSeg2(Kmd, Dcn, gssReg,
                         Bc250PhxDcn314VsyncAckValue(curVal, ExpectedEn ? 1 : 0));
    if (!NT_SUCCESS(st)) {
        return st;
    }
    st = PhxDcnReadSeg2(Kmd, Dcn, gssReg, &readBack);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    actualEn = ((readBack & BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_INT_EN) != 0u) ? TRUE : FALSE;
    if (readBack == 0xFFFFFFFFu || actualEn != ExpectedEn) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    return STATUS_SUCCESS;
}

static void
PhxDcnVsyncPublishArmed(_In_ const PHX_DCN_VSYNC_CHANGE *Chg,
                        ULONG ArmedMask)
{
    Chg->Device->DisplayLifecycle.VsyncArmedMask = ArmedMask;
    InterlockedExchange(&Chg->Dcn->VsyncArmed, ((ArmedMask & 1ul) != 0ul) ? 1L : 0L);
    InterlockedExchange(&Chg->Device->DcnVsyncArmed, (ArmedMask != 0ul) ? 1L : 0L);
}

static void
PhxDcnVsyncHandleError(_Inout_ PHX_DCN_VSYNC_CHANGE *Chg,
                       ULONG MaxOtg,
                       ULONG NewlyArmed,
                       ULONG ArmedMask,
                       NTSTATUS Status)
{
    ULONG k;

    if (Chg->On && NewlyArmed != 0ul) {
        for (k = 0u; k < MaxOtg; k++) {
            const ULONG gssReg = BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS +
                                 k * BC250_PHX_DCN314_OTG_STRIDE;
            ULONG curVal = 0u;
            if ((NewlyArmed & (1ul << k)) == 0ul) {
                continue;
            }
            if (NT_SUCCESS(PhxDcnReadSeg2(Chg->Kmd, Chg->Dcn, gssReg, &curVal)) &&
                curVal != 0xFFFFFFFFu) {
                (void)PhxDcnWriteSeg2(Chg->Kmd, Chg->Dcn, gssReg,
                                      Bc250PhxDcn314VsyncAckValue(curVal, 0));
            }
            ArmedMask = Bc250DisplayLifecycleApplyVsyncBit(ArmedMask, k, 0);
        }
    }
    PhxDcnVsyncPublishArmed(Chg, ArmedMask);
    Chg->Status = Status;
}

static int
PhxDcnVsyncPrepareSynchronized(_Inout_ PHX_DCN_VSYNC_CHANGE *Chg,
                               _Out_ ULONG *OutOtgMask)
{
    *OutOtgMask = 0ul;
    if (Chg == NULL || Chg->Kmd == NULL || Chg->Dcn == NULL || Chg->Dcn->HwAccessLost) {
        if (Chg != NULL) {
            Chg->Status = STATUS_DEVICE_NOT_READY;
        }
        return -1;
    }
    if (Chg->Reconcile) {
        Chg->On = Chg->Dcn->OsVsyncWanted;
        if (!Chg->On &&
            Chg->Device->DisplayLifecycle.VsyncArmedMask == 0ul &&
            InterlockedCompareExchange(&Chg->Device->DcnVsyncArmed, 0L, 0L) == 0L) {
            Chg->Status = STATUS_SUCCESS;
            return 1;
        }
        if (Chg->On && !Chg->Dcn->Admitted) {
            Chg->Status = STATUS_DEVICE_NOT_READY;
            return -1;
        }
    } else if (!Chg->On) {
        Chg->Dcn->OsVsyncWanted = FALSE;
    } else if (!Chg->Dcn->Admitted) {
        Chg->Status = STATUS_DEVICE_NOT_READY;
        return -1;
    }
    *OutOtgMask = (ULONG)InterlockedCompareExchange(&Chg->Device->OtgActiveMask, 0, 0);
    return 0;
}

static BOOLEAN
PhxDcnVsyncEnableSynchronized(_In_ PVOID Context)
{
    PHX_DCN_VSYNC_CHANGE *chg = (PHX_DCN_VSYNC_CHANGE *)Context;
    ULONG otgMask = 0ul, armedMask, prevArmedMask, newlyArmed = 0ul, k;
    int prep;
    NTSTATUS status = STATUS_SUCCESS;

    prep = PhxDcnVsyncPrepareSynchronized(chg, &otgMask);
    if (prep != 0) {
        return (BOOLEAN)(prep > 0);
    }
    if (chg->On) {
        Bc250OtgFlushPendingLocked(chg->Device->Otg);
    }

    armedMask = chg->Device->DisplayLifecycle.VsyncArmedMask;
    prevArmedMask = armedMask;

    for (k = 0u; k < 2u; k++) {
        BOOLEAN expectedEn = FALSE;
        BOOLEAN attemptedEnableWrite = FALSE;
        const ULONG bit = 1ul << k;
        const BOOLEAN wasArmed = (BOOLEAN)((prevArmedMask & bit) != 0ul);
        BOOLEAN skipWrite;

        if (!PhxDcnVsyncResolveTarget(chg, otgMask, armedMask, k, &expectedEn)) {
            continue;
        }
        skipWrite = (BOOLEAN)(chg->On && expectedEn && wasArmed);
        status = PhxDcnVsyncProgramOne(chg->Kmd, chg->Dcn, k, expectedEn,
                                       skipWrite, &attemptedEnableWrite);
        if (!NT_SUCCESS(status)) {
            if (expectedEn && attemptedEnableWrite && !wasArmed) {
                newlyArmed |= bit;
            }
            break;
        }
        armedMask = Bc250DisplayLifecycleApplyVsyncBit(armedMask, k, (int)(expectedEn != FALSE));
        if (expectedEn && !wasArmed) {
            newlyArmed |= bit;
        }
    }

    if (!NT_SUCCESS(status)) {
        PhxDcnVsyncHandleError(chg, 2u, newlyArmed, armedMask, status);
        return FALSE;
    }

    if (!chg->Reconcile && chg->On) {
        chg->Dcn->OsVsyncWanted = TRUE;
    }
    PhxDcnVsyncPublishArmed(chg, armedMask);
    chg->Status = STATUS_SUCCESS;
    return TRUE;
}

static NTSTATUS
PhxDcnDisableVsyncDirect(_Inout_ BC250_DEVICE *Device,
                         _In_ const PHOENIX_KMD_STATE *Kmd,
                         _Inout_ PHOENIX_DCN314_STATE *Dcn,
                         ULONG MaxOtg)
{
    ULONG k;
    NTSTATUS firstErr = STATUS_SUCCESS;

    for (k = 0u; k < MaxOtg; k++) {
        const ULONG gssReg = BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS +
                             k * BC250_PHX_DCN314_OTG_STRIDE;
        ULONG curVal = 0u;
        ULONG writeVal;
        ULONG readBack = 0u;
        NTSTATUS status;

        if (k > 0u && (Device->DisplayLifecycle.VsyncArmedMask & (1ul << k)) == 0ul) {
            continue;
        }
        status = PhxDcnReadSeg2(Kmd, Dcn, gssReg, &curVal);
        if (!NT_SUCCESS(status)) {
            if (NT_SUCCESS(firstErr)) firstErr = status;
            continue;
        }
        if (curVal == 0xFFFFFFFFu) {
            if (NT_SUCCESS(firstErr)) firstErr = STATUS_DEVICE_DATA_ERROR;
            continue;
        }
        writeVal = Bc250PhxDcn314VsyncAckValue(curVal, 0);
        status = PhxDcnWriteSeg2(Kmd, Dcn, gssReg, writeVal);
        if (!NT_SUCCESS(status)) {
            if (NT_SUCCESS(firstErr)) firstErr = status;
            continue;
        }
        status = PhxDcnReadSeg2(Kmd, Dcn, gssReg, &readBack);
        if (!NT_SUCCESS(status) ||
            (readBack & BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_INT_EN) != 0u) {
            if (NT_SUCCESS(firstErr)) {
                firstErr = NT_SUCCESS(status) ? STATUS_DEVICE_DATA_ERROR : status;
            }
            continue;
        }
        Device->DisplayLifecycle.VsyncArmedMask =
            Bc250DisplayLifecycleApplyVsyncBit(Device->DisplayLifecycle.VsyncArmedMask, k, 0);
    }
    InterlockedExchange(&Dcn->VsyncArmed,
                        ((Device->DisplayLifecycle.VsyncArmedMask & 1ul) != 0ul) ? 1L : 0L);
    InterlockedExchange(&Device->DcnVsyncArmed,
                        (Device->DisplayLifecycle.VsyncArmedMask != 0ul) ? 1L : 0L);
    return firstErr;
}

/* ---- Public Entry Points -------------------------------------------------- */

BOOLEAN
PhoenixDcn314HasFatalMutation(_In_ const BC250_DEVICE *Device)
{
    const PHOENIX_DCN314_STATE *dcn = PhxDcnState(Device);
    return (dcn != NULL && (dcn->FatalStartMutation || dcn->InitialResumePending)) ? TRUE : FALSE;
}

/* These ranges were excluded before the alias probe and all allocations.
 * A kernel high water mark also covers kernel buffers and cannot replace them. */
static BOOLEAN
PhxDcnInitialRangeCovers(_In_ const PHOENIX_KMD_STATE *Kmd,
                         uint64_t Address, uint64_t Bytes)
{
    ULONG i;

    if (Bytes == 0ULL) return FALSE;
    for (i = 0u; i < 2u; ++i) {
        const NagiPhxRange *range = &Kmd->InitialScanout[i];

        if (range->size < Bytes || Address < range->start ||
            range->size > (~(uint64_t)0ULL - range->start)) {
            continue;
        }
        if (Address - range->start <= range->size - Bytes) {
            return TRUE;
        }
    }
    return FALSE;
}

/* Phase 1 can keep this CPU mapping even when the display checks fail.
 * Prove coverage before the first mapping, independently of those checks. */
BOOLEAN
PhoenixDcn314InitialPostCovered(_In_ const BC250_DEVICE *Device)
{
    const PHOENIX_KMD_STATE *kmd = PhxDcnKmdState(Device);
    uint64_t postMc = 0ULL;
    uint64_t bytes;

    if (!kmd || !Device->VramEnabled || !Device->Post.PhysicAddress.QuadPart ||
        !Device->Post.Width || Device->Post.Width > Device->Post.Pitch / 4u) {
        return FALSE;
    }
    bytes = (uint64_t)Device->Post.Pitch * Device->Post.Height;
    return Bc250PhxDcn314CheckPostPhysNativeClear(
               (uint64_t)Device->Post.PhysicAddress.QuadPart,
               (uint64_t)Device->Bar0Physical.QuadPart, Device->Bar0Length,
               (uint64_t)Device->VramPhysical.QuadPart,
               Device->VramMcBase, Device->VramLength, Device->VramTopReserved,
               bytes, bytes, NULL, 0u, NULL, 0u, &postMc) &&
           PhxDcnInitialRangeCovers(kmd, postMc, bytes);
}

/* Keep the later inventory and live BO checks on expansion. */
static BOOLEAN
PhxDcnInitialFetchCovered(_In_ const BC250_DEVICE *Device,
                          _In_ const PHOENIX_KMD_STATE *Kmd,
                          _In_ const BC250_PHX_DCN314_PREFLIGHT_OUT *Fetch,
                          _In_ const BC250_PHX_DCN314_BYPASS_PLAN *Plan)
{
    BC250_PHX_DCN314_MC_SPAN reserved[2] = {0};
    uint32_t count = 0u;
    uint64_t postMc = 0ULL;
    uint64_t span = Fetch->FetchSpanBytes;
    uint64_t postBytes = (uint64_t)Device->Post.Pitch * Device->Post.Height;

    if (!Fetch->Valid || !span || !Device->VramEnabled || !postBytes ||
        !Device->Post.PhysicAddress.QuadPart || (Plan->Needed && !Plan->FetchSpanBytes)) {
        return FALSE;
    }
    if (Plan->Needed) {
        /* Apply the same exact self-reservation rule as the native reset.
         * A wider low-memory reservation is not an exact match there. */
        for (count = 0u; count < 2u; ++count) {
            reserved[count].Start = Kmd->InitialScanout[count].start;
            reserved[count].Size = Kmd->InitialScanout[count].size;
        }
        if (Plan->FetchSpanBytes > span) span = Plan->FetchSpanBytes;
    }
    if (!PhxDcnInitialRangeCovers(Kmd, Fetch->EarliestInuseAddr, span) ||
        !Bc250PhxDcn314CheckNativeSpanClear(Fetch->EarliestInuseAddr, Fetch->FetchSpanBytes, span,
                                            Device->VramMcBase, Device->VramLength, Device->VramTopReserved,
                                            reserved, count, NULL, 0u)) {
        return FALSE;
    }
    if (postBytes < span) postBytes = span;
    return PhxDcnInitialRangeCovers(Kmd, Fetch->PrimaryAddr, postBytes) &&
           Bc250PhxDcn314CheckPostPhysNativeClear(
               (uint64_t)Device->Post.PhysicAddress.QuadPart,
               (uint64_t)Device->Bar0Physical.QuadPart, Device->Bar0Length,
               (uint64_t)Device->VramPhysical.QuadPart,
               Device->VramMcBase, Device->VramLength, Device->VramTopReserved,
               Fetch->FetchSpanBytes, postBytes, reserved, count, NULL, 0u, &postMc) &&
           postMc == Fetch->PrimaryAddr;
}

/* A failed write can still have changed the hardware. Refuse fallback until
 * the complete display start succeeds. Leave unrelated fatal flags intact. */
static NTSTATUS
PhxDcnResumeInitialPlane(_In_ const PHOENIX_KMD_STATE *Kmd,
                         _Inout_ PHOENIX_DCN314_STATE *Dcn,
                         _Inout_ BC250_PHX_DCN314_PREFLIGHT_PIPE *Pipe)
{
    const ULONG mask = BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                       BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE;
    ULONG old = Pipe->DchubpCntl;
    ULONG requested = old & ~(mask | BC250_PHX_DCN314_DCHUBP_CNTL_UNDERFLOW_CLEAR_MASK);
    uint32_t observed = 0u;
    NTSTATUS status;

    if (old == 0xFFFFFFFFu) return STATUS_DEVICE_DATA_ERROR;
    Dcn->InitialResumePending = TRUE;
    status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, requested);
    if (!NT_SUCCESS(status)) return status;
    status = PhxDcnReadPipeU32(Kmd, Dcn, 0u, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &observed);
    if (!NT_SUCCESS(status)) return status;
    if ((observed & (mask | BC250_PHX_DCN314_DCHUBP_CNTL_VTG_SEL_MASK)) != 0u) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    Pipe->DchubpCntl = observed;
    GuardLog("phx-dcn314: recovered prior HUBP0 blank (0x%08X -> 0x%08X)", old, (ULONG)observed);
    return STATUS_SUCCESS;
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
    uint32_t GlobalCtrl0, GlobalCtrl1, GlobalCtrl2;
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
        {BC250_PHX_DCN314_OTG0_V_SYNC_A_CNTL, &Otg->Regs.VSyncACntl},
        {BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL0, &Otg->GlobalCtrl0},
        {BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL1, &Otg->GlobalCtrl1},
        {BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL2, &Otg->GlobalCtrl2}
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
        uint32_t flipInt = 0u;
        const BOOLEAN primary = (pipe == 0u) ? TRUE : FALSE;
        const struct {
            uint32_t *Word;
            ULONG Reg;
            BOOLEAN Required;
        } fields[] = {
            {&p->SurfaceConfig, BC250_PHX_DCN314_HUBP0_DCSURF_SURFACE_CONFIG, primary},
            {&p->AddrConfig, BC250_PHX_DCN314_HUBP0_DCSURF_ADDR_CONFIG, FALSE},
            {&p->TilingConfig, BC250_PHX_DCN314_HUBP0_DCSURF_TILING_CONFIG, primary},
            {&p->ViewportStart, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_START, primary},
            {&p->ViewportDim, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_DIMENSION, primary},
            {&p->DchubpCntl, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, TRUE},
            {&p->SurfacePitch, BC250_PHX_DCN314_HUBPREQ0_SURFACE_PITCH, primary},
            {&p->VmidSettings0, BC250_PHX_DCN314_HUBPREQ0_VMID_SETTINGS_0, primary},
            {&p->PrimaryAddrLo, BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR, primary},
            {&p->PrimaryAddrHi, BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR_HI, primary},
            {&p->MetaAddrLo, BC250_PHX_DCN314_HUBPREQ0_META_ADDR, FALSE},
            {&p->MetaAddrHi, BC250_PHX_DCN314_HUBPREQ0_META_ADDR_HI, FALSE},
            {&p->SurfaceControl, BC250_PHX_DCN314_HUBPREQ0_SURFACE_CONTROL, primary},
            {&p->FlipControl, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL, primary},
            {&flipInt, BC250_PHX_DCN314_HUBPREQ0_SURFACE_FLIP_INTERRUPT, FALSE},
            {&p->EarliestInuseHi1, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI, primary},
            {&p->EarliestInuseLo, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE, primary},
            {&p->EarliestInuseHi2, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI, primary},
            {&p->CursorControl, BC250_PHX_DCN314_CURSOR0_0_CURSOR_CONTROL, TRUE}
        };
        ULONG i;

        /* All pipes supply blank and cursor state. Only pipe 0 supplies the
         * layout and address pair. Keep the two high reads around the low. */
        for (i = 0u; i < sizeof(fields) / sizeof(fields[0]); ++i) {
            status = PhxDcnReadPipeU32(Kmd, Dcn, pipe, fields[i].Reg, fields[i].Word);
            if (!fields[i].Required) continue;
            if (NT_SUCCESS(status) && *fields[i].Word == 0xFFFFFFFFu) {
                status = STATUS_DEVICE_DATA_ERROR;
            }
            if (!NT_SUCCESS(status)) {
                GuardLog("phx-dcn314: start refused: pipe%u register=0x%X status=0x%08X",
                         pipe, fields[i].Reg, (ULONG)status);
                return status;
            }
        }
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
                 pipe, p->SurfaceControl, p->FlipControl, (ULONG)flipInt, p->CursorControl, p->OtgControl);
    }
    Otg->Regs.OtgControl = Input->Pipes[0].OtgControl;
    return PhxDcnReadInitialTiming(Kmd, Dcn, Otg);
}

/* Attempt every control even if an earlier word failed. Clear the flag after verification. */
static NTSTATUS
PhxDcnRestoreOtgLockControls(_In_ const PHOENIX_KMD_STATE *Kmd,
                            _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    NTSTATUS status, keepout;

    if (!Dcn->OtgLockCtlModified) return STATUS_SUCCESS;
    status = PhxDcnCheckOtgMasterIdle(Kmd, Dcn);
    if (!NT_SUCCESS(status)) return status;
    status = PhxDcnRestoreOtgGlobals(Kmd, Dcn, Dcn->GopOtgGlobalCtrl0, Dcn->GopOtgGlobalCtrl1, Dcn->GopOtgGlobalCtrl2);
    keepout = PhxDcnWriteOtgLockWord(Kmd, Dcn, BC250_PHX_DCN314_OTG0_VUPDATE_KEEPOUT, Dcn->GopOtgVupdateKeepout, TRUE, NULL);
    if (NT_SUCCESS(status)) status = keepout;
    if (NT_SUCCESS(status)) Dcn->OtgLockCtlModified = FALSE;
    return status;
}

/* Stop cannot clean up a device for which Start never published admission. */
static NTSTATUS
PhxDcnAbortOtgStart(_In_ const PHOENIX_KMD_STATE *Kmd,
                    _Inout_ PHOENIX_DCN314_STATE *Dcn,
                    NTSTATUS Cause)
{
    NTSTATUS rollback = PhxDcnRestoreOtgLockControls(Kmd, Dcn);
    if (!NT_SUCCESS(rollback)) {
        Dcn->FatalStartMutation = TRUE;
        Dcn->HwAccessLost = TRUE;
        GuardLog("phx-dcn314: FATAL OTG control restore failed 0x%08X after 0x%08X",
                 (ULONG)rollback, (ULONG)Cause);
    }
    return Cause;
}

static void
PhxDcnAdmitDisplay(_Inout_ BC250_DEVICE *Device,
                   _Inout_ PHOENIX_DCN314_STATE *Dcn,
                   ULONG DpgCtrl)
{
    Bc250OtgInvalidateEpoch(Device->Otg, 0u);
    Device->DcnWriteEnabled = TRUE;
    Device->VidPnFlipEnabled = TRUE;
    Device->DcnFirmwareKnown = TRUE;
    Device->DcnFirmwareAddress = PhxDcnMcToPhysical(Device, Dcn->GopPrimaryAddr);
    Device->DcnFirmwarePitch = Dcn->GopPitchBytes;
    Device->DcnCurrentAddress = Device->DcnFirmwareAddress;
    Device->DcnCurrentPitch = Dcn->GopPitchBytes;
    Device->DcnDiverged = FALSE;
    Device->DcnPlaneFormat = BC250_PLANE_FORMAT_ARGB8888;
    Device->DcnPlaneFormats = FALSE;
    Device->DcnBlanked = ((DpgCtrl & BC250_PHX_DCN314_DPG_CONTROL_EN_MASK) != 0u) ? TRUE : FALSE;
    Dcn->Blanked = Device->DcnBlanked;

    InterlockedExchange(&Dcn->VsyncArmed, 0L);
    InterlockedExchange(&Dcn->Generation, 1L);
    Dcn->GopRestoreStatus = STATUS_DEVICE_NOT_READY;
    Dcn->Initialized = TRUE;
    Dcn->Admitted = TRUE;

    /* Hardware OTG0 scanout is verified: record BC250_DISPLAY_FIRST_UID as the
     * confirmed POST handover target (required for multi-child DCN 3.1.4). */
    if (Device->Post.Width != 0u && Device->Post.Height != 0u &&
        Device->Post.Pitch != 0u && Device->Post.PhysicAddress.QuadPart != 0) {
        BC250_POST_TARGET rec;
        RtlZeroMemory(&rec, sizeof(rec));
        rec.Flags = (Device->Framebuffer != NULL) ? BC250_POST_TARGET_FLAG_CPU_VERIFIED : 0ul;
        rec.TargetId = BC250_DISPLAY_FIRST_UID;
        rec.Width = Device->Post.Width;
        rec.Height = Device->Post.Height;
        rec.Pitch = Device->Post.Pitch;
        rec.ColorFormat = (ULONG)Device->Post.ColorFormat;
        rec.PhysicalAddress = (ULONGLONG)Device->Post.PhysicAddress.QuadPart;
        rec.CpuLength = (ULONGLONG)Device->FramebufferLength;
        (void)Bc250PostTargetRecord(&Device->DisplayLifecycle.PostTarget, &rec);
    }
}

/* Preserve synchronization objects initialized in PhoenixKmdCaptureInventory
 * so concurrent DPC/HPD/SMU callers never see zeroed locks or events. */
C_ASSERT(FIELD_OFFSET(PHOENIX_DCN314_STATE, BacklightLock) <
         FIELD_OFFSET(PHOENIX_DCN314_STATE, SmuLock));
C_ASSERT(FIELD_OFFSET(PHOENIX_DCN314_STATE, SmuLockInitialized) +
             sizeof(((PHOENIX_DCN314_STATE *)0)->SmuLockInitialized) <=
         FIELD_OFFSET(PHOENIX_DCN314_STATE, GopBlPwmCntl));
C_ASSERT(FIELD_OFFSET(PHOENIX_DCN314_STATE, GopBlPwmCntl) <=
         FIELD_OFFSET(PHOENIX_DCN314_STATE, ExtPipeLock));

static void
PhxDcnResetStatePreserveLocks(_Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    const SIZE_T beforeBl = FIELD_OFFSET(PHOENIX_DCN314_STATE, BacklightLock);
    const SIZE_T afterLocksOff = FIELD_OFFSET(PHOENIX_DCN314_STATE, GopBlPwmCntl);
    const SIZE_T extLockOff = FIELD_OFFSET(PHOENIX_DCN314_STATE, ExtPipeLock);
    KIRQL hpdIrql;

    RtlZeroMemory(Dcn, beforeBl);
    (void)KeWaitForSingleObject(&Dcn->ExtPipeLock, Executive, KernelMode, FALSE, NULL);
    if (extLockOff > afterLocksOff) {
        RtlZeroMemory((PUCHAR)Dcn + afterLocksOff, extLockOff - afterLocksOff);
    }
    if (!Dcn->SmuLockInitialized) {
        ExInitializeFastMutex(&Dcn->SmuLock);
        Dcn->SmuLockInitialized = TRUE;
    }
    PhxDualPipeInit(&Dcn->ExtPipe);
    Dcn->HpdIrqEnabled = FALSE;
    KeReleaseMutex(&Dcn->ExtPipeLock, FALSE);

    KeAcquireSpinLock(&Dcn->HpdQueueLock, &hpdIrql);
    InterlockedExchange(&Dcn->HpdClosing, 1L);
    InterlockedExchange(&Dcn->PendingHpdLongMask, 0L);
    InterlockedExchange(&Dcn->PendingHpdRxMask, 0L);
    if (Dcn->HpdWorkItem == NULL) {
        Dcn->HpdWorkState = (LONG)PhxHpdWorkClosed;
    }
    KeReleaseSpinLock(&Dcn->HpdQueueLock, hpdIrql);

    InterlockedExchange(&Dcn->ExtRouteGen, 0L);
    Dcn->DprefclkKhz = BC250_PHX_DCN314_DEFAULT_DPREFCLK_KHZ;
}

NTSTATUS
PhoenixDcn314Start(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    PHX_DCN_START_SCRATCH *scratch;
    uint32_t dmuSeg1;
    uint32_t dmuSeg2;
    uint32_t dmuSeg3;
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
    NTSTATUS dsclStatus;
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
    if (dcn->HwAccessLost) {
        GuardLog("phx-dcn314: start refused: hardware access already lost");
        return STATUS_DEVICE_NOT_READY;
    }

    PhxDcnResetStatePreserveLocks(dcn);

    /* 1. Extract verified IP-discovery bases for DMU seg1/seg2/seg3 and MP1 seg0. */
    dmuSeg1 = 0u;
    dmuSeg2 = 0u;
    dmuSeg3 = 0u;
    mp1Seg0 = 0u;
    if (!Bc250PhxDcn314ExtractDmuSeg1(&kmd->CapturedTable, &dmuSeg1) ||
        !Bc250PhxDcn314ExtractDmuSeg2(&kmd->CapturedTable, &dmuSeg2) ||
        !Bc250PhxDcn314ExtractMp1Seg0(&kmd->CapturedTable, &mp1Seg0)) {
        GuardLog("phx-dcn314: base extraction failed (dmu1=0x%X dmu2=0x%X mp1_0=0x%X)",
                 dmuSeg1, dmuSeg2, mp1Seg0);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    (void)Bc250PhxDcn314ExtractDmuSeg3(&kmd->CapturedTable, &dmuSeg3);
    dcn->DmuSeg1Dw = (ULONG)dmuSeg1;
    dcn->DmuSeg2Dw = (ULONG)dmuSeg2;
    dcn->DmuSeg3Dw = (ULONG)dmuSeg3;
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

    dsclStatus = PhxDcnReadDscl0Regs(kmd, dcn, &dscl0);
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
            BC250_PHX_DCN314_BYPASS_PLAN plan;
            if (!NT_SUCCESS(dsclStatus) ||
                !Bc250PhxDcn314PlanNativeBypass(&scratch->PfTmp.Pipes[0], &dscl0, &otgTiming,
                                                Device->VramMcBase, Device->VramLength,
                                                Device->VramTopReserved, &plan) ||
                !PhxDcnInitialFetchCovered(Device, kmd, &scratch->PfTmpOut, &plan)) {
                GuardLog("phx-dcn314: initial display range unconfirmed, leaving HUBP0 blank");
                ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            }
            status = PhxDcnResumeInitialPlane(kmd, dcn, &scratch->PfIn.Pipes[0]);
            if (!NT_SUCCESS(status)) {
                ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
                return status;
            }
        }
    }

    /* Preserve the values from before a possible scaler reset. */
    dcn->GopOtgGlobalCtrl0 = otg.GlobalCtrl0;
    dcn->GopOtgGlobalCtrl1 = otg.GlobalCtrl1;
    dcn->GopOtgGlobalCtrl2 = otg.GlobalCtrl2;
    dcn->GopOtgVupdateKeepout = otg.Keepout;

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
        return PhxDcnAbortOtgStart(kmd, dcn, STATUS_DEVICE_CONFIGURATION_ERROR);
    }

    if (scratch->PfOut.ViewportXStart != 0u || scratch->PfOut.ViewportYStart != 0u) {
        dcn->PreflightReason = BC250_PHX_DCN314_PF_ERR_VIEWPORT;
        GuardLog("phx-dcn314: preflight REFUSED non-zero GOP viewport start (%u,%u)",
                 scratch->PfOut.ViewportXStart, scratch->PfOut.ViewportYStart);
        ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
        return PhxDcnAbortOtgStart(kmd, dcn, STATUS_DEVICE_CONFIGURATION_ERROR);
    }

    if (scratch->PfOut.PixelFormat != BC250_PHX_DCN314_PIXEL_FMT_ARGB8888) {
        dcn->PreflightReason = BC250_PHX_DCN314_PF_ERR_FORMAT;
        GuardLog("phx-dcn314: preflight REFUSED non-ARGB8888 GOP pixel format %u",
                 scratch->PfOut.PixelFormat);
        ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
        return PhxDcnAbortOtgStart(kmd, dcn, STATUS_DEVICE_CONFIGURATION_ERROR);
    }

    if (Device->Post.Pitch != 0u && scratch->PfOut.PitchBytes != Device->Post.Pitch) {
        dcn->PreflightReason = BC250_PHX_DCN314_PF_ERR_PITCH;
        GuardLog("phx-dcn314: preflight REFUSED GOP pitch mismatch hw=%u post=%u",
                 scratch->PfOut.PitchBytes, Device->Post.Pitch);
        ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
        return PhxDcnAbortOtgStart(kmd, dcn, STATUS_DEVICE_CONFIGURATION_ERROR);
    }

    /* Verify the lock setup before making a request to the SMU. */
    status = PhxDcnClearOtgLockControls(kmd, dcn, &dcn->OtgLockCtlModified);
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
        return PhxDcnAbortOtgStart(kmd, dcn, status);
    }

    /* 5. Disallow Z-state entry via SMU 0x15 param=0 (must verify C2PMSG_91 == 1). */
    status = PhxDcnSendSmuAllowZstates(kmd, dcn, 0u);
    if (!NT_SUCCESS(status)) {
        GuardLog("phx-dcn314: SMU AllowZstatesEntry(0) refused admission (0x%08X)", (ULONG)status);
        ExFreePoolWithTag(scratch, PHOENIX_KMD_TAG);
        return PhxDcnAbortOtgStart(kmd, dcn, status);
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
    dcn->OtgTimingModified = FALSE;
    if (dcn->OtgLockCtlModified) {
        GuardLog("phx-dcn314: cleared inherited OTG0 lock-db/keepout g0=0x%08X g2=0x%08X keepout=0x%08X",
                 dcn->GopOtgGlobalCtrl0, dcn->GopOtgGlobalCtrl2, dcn->GopOtgVupdateKeepout);
    }
    dcn->OtgTiming = otgTiming;

    dcn->CurrentAddr = dcn->GopPrimaryAddr;
    dcn->CurrentPitchBytes = dcn->GopPitchBytes;
    dcn->CurrentFormat = BC250_PLANE_FORMAT_ARGB8888;
    dcn->PreflightReason = BC250_PHX_DCN314_PF_OK;

    /* A real AUX EDID selects the PWM profile. Refresh timings also allow a GOP fallback. */
    PhxDcnCaptureAux0Edid(kmd, dcn);
    PhxDcnSelectPanelBrightness(Device, dcn);
    PhxDcnPopulateRefreshModes(dcn);

    dcn->InitialResumePending = FALSE;
    PhxDcnAdmitDisplay(Device, dcn, dpgCtrl);

    PhoenixDcn314ObserveExternalPorts(kmd, dcn);
    PhoenixDcn314LogNoCableProbe(Device);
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

static BOOLEAN
PhxDcnRestoreMonitorVsync(_Inout_ BC250_DEVICE *Device,
                          _Inout_ PHOENIX_DCN314_STATE *Dcn);

static void
PhxDcnFinishVisibleMonitorWake(_Inout_ BC250_DEVICE *Device,
                               _In_opt_ PHOENIX_DCN314_STATE *Dcn)
{
    const PHOENIX_KMD_STATE *kmd = PhxDcnKmdState(Device);
    LONG retryState;
    NTSTATUS pwmStatus;

    InterlockedExchange(&Device->StartVisibilityPending, 0L);
    if (Dcn == NULL || !Dcn->Initialized || !Dcn->Admitted || Dcn->Unwound ||
        Dcn->HwAccessLost || !Device->DcnWriteEnabled) {
        return;
    }
    retryState = InterlockedCompareExchange(&Dcn->MonitorD0RetryState, 0L, 0L);
    if (PhxDcnMonitorOff(Dcn) || Dcn->Blanked || Device->DcnBlanked || retryState == 2L) {
        return;
    }
    if (Dcn->PwmProfile == PhxPwmLen0001) {
        pwmStatus = PhxDcnWakeVisiblePanelStatus(Device);
    } else if (retryState == 1L && kmd != NULL) {
        pwmStatus = PhxDcnMonitorBacklightStatus(Device, kmd, Dcn, FALSE, NULL);
    } else {
        return;
    }
    if (NT_SUCCESS(pwmStatus)) {
        if (retryState == 1L && Dcn->PwmWake == PhxPwmIdle) {
            InterlockedExchange(&Dcn->MonitorD0RetryState, 0L);
            Dcn->MonitorD0LastError = STATUS_SUCCESS;
            Bc250DisplayTargetSetDpms(&Device->DisplayLifecycle, 0ul, 1);
            (void)PhxDcnRestoreMonitorVsync(Device, Dcn);
        }
    } else if (!(retryState == 0L && Dcn->PwmWake == PhxPwmFirmwareBlank &&
                 pwmStatus == STATUS_DEVICE_NOT_READY)) {
        Bc250DisplayTargetSetDpms(&Device->DisplayLifecycle, 0ul, 0);
        Dcn->MonitorD0LastError = (ULONG)pwmStatus;
        InterlockedExchange(&Dcn->MonitorD0RetryState, 1L);
        (void)PhoenixDcn314VsyncReconcile(Device);
    }
}

NTSTATUS
PhoenixDcn314SetSourceVisibility(_Inout_ BC250_DEVICE *Device,
                                 BOOLEAN Visible)
{
    PHOENIX_DCN314_STATE *dcn;
    NTSTATUS status;

    if (Device == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    dcn = PhxDcnState(Device);
    if (Visible &&
        Device->DisplayLifecycle.AccessLostFence == BC250_DISPLAY_FENCE_NONE &&
        Device->DisplayLifecycle.WriterGate.AdmissionClosed == BC250_WRITER_BARRIER_NONE &&
        InterlockedCompareExchange(&Device->RetainedPowerPhase, 0, 0) == BC250_POWER_ACTIVE &&
        (Bc250WriterGateIsSyncUncertain(&Device->DisplayLifecycle.WriterGate) ||
         Bc250OtgAnyInvalidationPending(Device->Otg))) {
        (void)WddmRecoverTransientSync(Device);
    }
    if (Visible && !Bc250DisplayReadyPictureAllowed(&Device->DisplayLifecycle)) {
        Device->SourceVisible = TRUE;
        InterlockedExchange(&Device->StartVisibilityPending, 0L);
        InterlockedExchange(&Device->CommitBlankPending, 1L);
        WddmLogReadyPictureBlockedOnce(Device, "phx-vis");
        return STATUS_SUCCESS;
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
        PhxDcnFinishVisibleMonitorWake(Device, dcn);
    }
    return status;
}

static BOOLEAN
PhxDcnRequeuePendingD0(_Inout_ PHOENIX_KMD_STATE *Kmd,
                       _Inout_ volatile LONG *RetryState)
{
    if (InterlockedCompareExchange(RetryState, 0L, 0L) != 1L) {
        return FALSE;
    }
    PhoenixPanelQueueRequest(Kmd);
    return TRUE;
}

/* Called by DisplayUpdateSourceVisible after SourceVisible and TargetVisibleMask
 * are published under StartHealth. Rearms any pending D0 retry for the bound
 * target(s) without waking idle, exhausted, monitor-off, or unrelated targets. */
void
PhoenixDcn314NotifySourceVisible(_Inout_ BC250_DEVICE *Device,
                                 ULONG SourceId)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    BOOLEAN hit0, hit1, queued = FALSE;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || !dcn->Initialized || !dcn->Admitted ||
        dcn->Unwound || dcn->HwAccessLost || !Device->DcnWriteEnabled) {
        return;
    }
    hit1 = (Bc250OtgIsBound(&Device->Otg[1]) && Device->Otg[1].SourceId == SourceId &&
            dcn->ExtPipe.State == PHX_EXT_STATE_ACTIVE) ? TRUE : FALSE;
    hit0 = ((Bc250OtgIsBound(&Device->Otg[0]) && Device->Otg[0].SourceId == SourceId) ||
            (!hit1 && !Bc250OtgIsBound(&Device->Otg[0]) &&
             Device->Otg[0].RouteGen == 0u && SourceId == 0u)) ? TRUE : FALSE;

    if (hit0 && !PhxDcnMonitorOff(dcn)) {
        queued = PhxDcnRequeuePendingD0(kmd, &dcn->MonitorD0RetryState);
    }
    if (hit1 && !queued) {
        (void)PhxDcnRequeuePendingD0(kmd, &dcn->ExtD0RetryState);
    }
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
    if (!NT_SUCCESS(PhxDcnReadFlipControl(kmd, dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &cntl))) {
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

static NTSTATUS
PhxDcnChangeVsync(_Inout_ BC250_DEVICE *Device,
                  BOOLEAN On,
                  BOOLEAN Reconcile)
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
    if (On && !Reconcile && !dcn->Admitted) {
        return STATUS_DEVICE_NOT_READY;
    }

    chg.Device = Device;
    chg.Kmd = kmd;
    chg.Dcn = dcn;
    chg.On = On;
    chg.Reconcile = Reconcile;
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

NTSTATUS
PhoenixDcn314VsyncEnable(_Inout_ BC250_DEVICE *Device,
                         BOOLEAN On)
{
    return PhxDcnChangeVsync(Device, On, FALSE);
}

NTSTATUS
PhoenixDcn314VsyncReconcile(_Inout_ BC250_DEVICE *Device)
{
    return PhxDcnChangeVsync(Device, TRUE, TRUE);
}

BOOLEAN
PhoenixDcn314VsyncInterrupt(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    ULONG otgMask;
    ULONG k;
    BOOLEAN anyAck = FALSE;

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
    if (InterlockedCompareExchange(&dcn->VsyncArmed, 0L, 0L) == 0L &&
        InterlockedCompareExchange(&Device->DcnVsyncArmed, 0L, 0L) == 0L) {
        InterlockedIncrement(&Device->DcnVsyncUnarmed);
        return FALSE;
    }

    otgMask = (ULONG)InterlockedCompareExchange(&Device->OtgActiveMask, 0, 0);
    for (k = 0u; k < 2u; k++) {
        const ULONG gssReg = BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS +
                             k * BC250_PHX_DCN314_OTG_STRIDE;
        ULONG gss = 0u;
        ULONG ackVal;

        if ((otgMask & (1ul << k)) == 0ul ||
            (Device->DisplayLifecycle.VsyncArmedMask & (1ul << k)) == 0ul ||
            !Bc250OtgIsRunning(&Device->Otg[k])) {
            continue;
        }
        if (!NT_SUCCESS(PhxDcnReadSeg2(kmd, dcn, gssReg, &gss))) {
            InterlockedIncrement(&Device->DcnVsyncReadFailed);
            InterlockedIncrement(&Device->DcnVsyncRefused);
            continue;
        }
        InterlockedExchange(&Device->DcnVsyncLastStatus, (LONG)gss);
        if ((gss & BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_OCCURRED) == 0u) {
            continue;
        }
        ackVal = Bc250PhxDcn314VsyncAckValue(gss, 1);
        if (!NT_SUCCESS(PhxDcnWriteSeg2(kmd, dcn, gssReg, ackVal))) {
            InterlockedIncrement(&Device->DcnVsyncAckFailed);
            InterlockedIncrement(&Device->DcnVsyncRefused);
            continue;
        }
        if (Bc250OtgAckIsr(&Device->Otg[k])) {
            anyAck = TRUE;
        }
    }
    if (!anyAck) {
        InterlockedIncrement(&Device->DcnVsyncNoEvent);
        return FALSE;
    }
    InterlockedExchange64(&Device->DcnVsyncAckTime, (LONG64)KeQueryInterruptTime());
    InterlockedIncrement(&dcn->VsyncCount);
    InterlockedIncrement(&Device->DcnVsyncTicks);
    if (Device->Dxgk.DxgkCbQueueDpc != NULL) {
        Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
    }
    return TRUE;
}

/* CommitBlankPending is shared with the generic commit path. It arms 1
 * under StartHealth. Only a hardware flip can change 1 to 2. State 3
 * keeps the hold after the retry budget until the next grant or commit. */
void
PhoenixDcn314CommitBlankLift(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd;

    if (!Device || !Device->VidPnFlipEnabled || !Device->DcnWriteEnabled ||
        Device->DisplayLifecycle.AccessLostFence != BC250_DISPLAY_FENCE_NONE ||
        InterlockedCompareExchange(&Device->DisplayLifecycle.WriterGate.ScanoutSyncUncertain, 0L, 0L) != 0L) {
        return;
    }
    kmd = PhxDcnKmdState(Device);
    if (kmd && InterlockedCompareExchange(&Device->CommitBlankPending, 2L, 1L) == 1L) {
        PhoenixPanelQueueRequest(kmd);
    }
}

/* Do not keep writing the double buffer while a pending update waits
 * for the next frame. Confirm both bits again after the write. */
static NTSTATUS
PhxDcnConfirmPlane(_In_ const PHOENIX_KMD_STATE *Kmd,
                   _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    ULONG ctrl;
    ULONG latch;
    ULONG pass;
    NTSTATUS status;

    for (pass = 0u; pass < 2u; ++pass) {
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_CONTROL, &ctrl);
        if (!NT_SUCCESS(status)) return status;
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_STATUS, &latch);
        if (!NT_SUCCESS(status)) return status;
        if (ctrl == 0xffffffffu || latch == 0xffffffffu) return STATUS_DEVICE_DATA_ERROR;
        if (latch & BC250_PHX_DCN314_DPG_STATUS_DBUF_PENDING_MASK) return STATUS_IO_TIMEOUT;
        /* Video mode needs only CONTROL and STATUS. */
        if (Bc250PhxDcn314VerifyDpgBlank(ctrl, latch, 0u, 0u, 0u, 0u, 0u, 0u, 0)) {
            return STATUS_SUCCESS;
        }
        if (pass) break;
        status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_DPG0_CONTROL, 0u);
        if (!NT_SUCCESS(status)) return status;
    }
    return STATUS_DEVICE_DATA_ERROR;
}

static BOOLEAN
PhxDcnPlaneReady(_In_ BC250_DEVICE *Device, _In_ PHOENIX_DCN314_STATE *Dcn)
{
    return Device->SourceVisible && Device->VidPnFlipEnabled && Device->DcnWriteEnabled &&
           Device->DisplayStart != BC250_DISPLAY_START_NO_POST && Dcn->Initialized &&
           Dcn->Admitted && !Dcn->Unwound && !Dcn->HwAccessLost && !PhxDcnMonitorOff(Dcn) &&
           InterlockedCompareExchange(&Device->StartVisibilityPending, 0L, 0L) == 0L &&
           InterlockedCompareExchange(&Device->CommitBlankPending, 0L, 0L) == 2L &&
           Device->DisplayLifecycle.AccessLostFence == BC250_DISPLAY_FENCE_NONE &&
           InterlockedCompareExchange(&Device->DisplayLifecycle.WriterGate.ScanoutSyncUncertain, 0L, 0L) == 0L;
}

static void
PhxDcnPlaneFailed(_Inout_ BC250_DEVICE *Device,
                  _In_ const PHOENIX_KMD_STATE *Kmd,
                  _Inout_ PHOENIX_DCN314_STATE *Dcn,
                  NTSTATUS Error)
{
    NTSTATUS off = STATUS_SUCCESS;

    if (InterlockedCompareExchange(&Device->CommitBlankPending, 3L, 2L) != 2L) return;
    if (Dcn->PwmProfile == PhxPwmLen0001) {
        ExAcquireFastMutex(&Dcn->BacklightLock);
        if (!Dcn->HwAccessLost) {
            PHX_DCN_PWM_SCALE scale;
            ULONG units;
            PHX_DCN_PWM_WAKE wake = Dcn->PwmWake;
            off = PhxDcnReadPanelPwm(Kmd, Dcn, &scale, &units);
            if (NT_SUCCESS(off) && units != 0u) {
                /* A zero slider value still lights the panel. Keep its
                 * target and the firmware guard across a physical zero. */
                off = PhxDcnApplyBacklight(Kmd, Dcn, 0u, FALSE, TRUE);
            }
            Dcn->PwmWake = wake == PhxPwmFirmwareBlank ? wake : PhxPwmApplyTarget;
        }
        ExReleaseFastMutex(&Dcn->BacklightLock);
    }
    GuardLog("phx-dcn314: first plane held after 3 tries status=0x%08X PWM-off=0x%08X",
             (ULONG)Error, (ULONG)off);
}

static void
PhxDcnReportPwmError(_Inout_opt_ PHOENIX_KMD_STATE *Kmd)
{
    LONG error;

    if (!Kmd || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    error = InterlockedExchange(&Kmd->PendingSerializedPwmError, 0L);
    if (error != 0L) {
        GuardLog("phx-dcn314: serialized GOP PWM restore failed 0x%08X", (ULONG)error);
    }
}

static BOOLEAN
PhxDcnMonitorD0RetryReady(_In_ BC250_DEVICE *Device,
                          _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    const BOOLEAN otg0Active = PhxDcnOtg0Active(Device);
    const ULONG otg0Source = Bc250OtgIsRunning(&Device->Otg[0]) ? Device->Otg[0].SourceId : 0u;
    const BOOLEAN otg0Visible = (otg0Active &&
        PhxDcnSourceVisible(Device, otg0Source)) ? TRUE : FALSE;

    if (InterlockedCompareExchange(&Dcn->MonitorD0RetryState, 0L, 0L) != 1L) {
        return FALSE;
    }
    if (!Dcn->Initialized || !Dcn->Admitted || Dcn->Unwound || Dcn->HwAccessLost ||
        !Device->DcnWriteEnabled || !otg0Visible) {
        return FALSE;
    }
    if (PhxDcnMonitorOff(Dcn)) {
        return FALSE;
    }
    return (Bc250DisplayReadyPictureAllowed(&Device->DisplayLifecycle) &&
            InterlockedCompareExchange(&Device->StartVisibilityPending, 0L, 0L) == 0L &&
            InterlockedCompareExchange(&Device->CommitBlankPending, 0L, 0L) == 0L)
               ? TRUE
               : FALSE;
}

static NTSTATUS
PhxDcnAttemptMonitorD0Once(_Inout_ BC250_DEVICE *Device,
                           _In_ const PHOENIX_KMD_STATE *Kmd,
                           _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    NTSTATUS status = STATUS_SUCCESS;

    if (Dcn->Blanked || Device->DcnBlanked) {
        status = PhxDcnSetMonitorBlankStatus(Device, Kmd, Dcn, FALSE);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }
    if (Dcn->PwmProfile == PhxPwmLen0001) {
        return PhxDcnWakeVisiblePanelStatus(Device);
    }
    return PhxDcnMonitorBacklightStatus(Device, Kmd, Dcn, FALSE, NULL);
}

static void
PhxDcnPanelRetryMonitorD0(_Inout_ BC250_DEVICE *Device,
                          _In_ const PHOENIX_KMD_STATE *Kmd,
                          _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    LARGE_INTEGER delay;
    NTSTATUS status;
    ULONG attempt;

    delay.QuadPart = -200000LL; /* 20 ms, at least one 60 Hz frame. */
    for (attempt = 0u; attempt < PHX_DCN_D0_RETRY_MAX && PhxDcnMonitorD0RetryReady(Device, Dcn); ++attempt) {
        status = PhxDcnAttemptMonitorD0Once(Device, Kmd, Dcn);
        if (NT_SUCCESS(status)) {
            InterlockedExchange(&Dcn->MonitorD0RetryState, 0L);
            Dcn->MonitorD0LastError = STATUS_SUCCESS;
            Bc250DisplayTargetSetDpms(&Device->DisplayLifecycle, 0ul, 1);
            (void)PhxDcnRestoreMonitorVsync(Device, Dcn);
            GuardLog("phx-dcn314: monitor D0 retry recovered on try %u", attempt + 1u);
            return;
        }
        Dcn->MonitorD0LastError = (ULONG)status;
        if (attempt + 1u >= PHX_DCN_D0_RETRY_MAX) {
            (void)InterlockedCompareExchange(&Dcn->MonitorD0RetryState, 2L, 1L);
            if (!Dcn->Blanked || !Device->DcnBlanked) {
                (void)PhxDcnSetMonitorBlankStatus(Device, Kmd, Dcn, TRUE);
            }
            GuardLog("phx-dcn314: monitor D0 retry exhausted after %u tries status=0x%08X",
                     PHX_DCN_D0_RETRY_MAX, (ULONG)status);
            return;
        }
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
}

static BOOLEAN
PhxDcnExternalD0WantUnblank(_In_ const BC250_DEVICE *Device)
{
    if (Bc250OtgIsBound(&Device->Otg[1])) {
        return PhxDcnSourceVisible(Device, Device->Otg[1].SourceId);
    }
    return TRUE;
}

static BOOLEAN
PhxDcnExternalD0RetryReady(_In_ const BC250_DEVICE *Device,
                           _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    if (InterlockedCompareExchange(&Dcn->ExtD0RetryState, 0L, 0L) != 1L) {
        return FALSE;
    }
    if (!Dcn->Initialized || !Dcn->Admitted || Dcn->Unwound || Dcn->HwAccessLost ||
        !Device->DcnWriteEnabled || !PhxDcnExternalD0WantUnblank(Device)) {
        return FALSE;
    }
    return TRUE;
}

static void
PhxDcnPanelRetryExternalD0(_Inout_ BC250_DEVICE *Device,
                           _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    LARGE_INTEGER delay;
    ULONG attempt;

    delay.QuadPart = -200000LL; /* 20 ms, at least one 60 Hz frame. */
    for (attempt = 0u; attempt < PHX_DCN_D0_RETRY_MAX && PhxDcnExternalD0RetryReady(Device, Dcn); ++attempt) {
        const BOOLEAN isLast = ((attempt + 1u) >= PHX_DCN_D0_RETRY_MAX) ? TRUE : FALSE;
        NTSTATUS status = STATUS_SUCCESS;
        const PHX_EXT_D0_RETRY_STEP step =
            PhoenixDcn314ExternalD0RetryStep(Device, isLast, &status);

        if (step == PhxExtD0StepRecovered) {
            (void)PhoenixDcn314VsyncReconcile(Device);
            GuardLog("phx-dcn314: external D0 retry recovered on try %u", attempt + 1u);
            return;
        }
        if (step == PhxExtD0StepFault) {
            GuardLog("phx-dcn314: external D0 retry aborted in fault state");
            return;
        }
        if (step != PhxExtD0StepFailed) {
            return;
        }
        if (isLast) {
            GuardLog("phx-dcn314: external D0 retry exhausted after %u tries status=0x%08X",
                     PHX_DCN_D0_RETRY_MAX, (ULONG)status);
            return;
        }
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
}

/* No historical brightness or plane travels through the queue. Serialize
 * the complete decision with OS visibility, monitor power and commits. */
void
PhoenixDcn314PanelWake(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd = PhxDcnKmdState(Device);
    PHOENIX_DCN314_STATE *dcn = PhxDcnState(Device);
    LARGE_INTEGER delay;
    NTSTATUS status;
    ULONG attempt;

    if (!kmd || !dcn || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    PhxDcnReportPwmError(kmd);
    delay.QuadPart = -200000LL; /* 20 ms, at least one 60 Hz frame. */
    StartHealthEnter(Device);
    for (attempt = 0u; attempt < 3u && PhxDcnPlaneReady(Device, dcn); ++attempt) {
        status = PhxDcnConfirmPlane(kmd, dcn);
        if (!PhxDcnPlaneReady(Device, dcn)) {
            GuardLog("phx-dcn314: panel wake skipped after plane check status=0x%08X", (ULONG)status);
            break;
        }
        if (NT_SUCCESS(status)) {
            BOOLEAN ready;
            ExAcquireFastMutex(&dcn->BacklightLock);
            ready = PhxDcnPlaneReady(Device, dcn);
            if (ready) {
                if (dcn->PwmProfile == PhxPwmLen0001 && dcn->PwmWake != PhxPwmIdle) {
                    status = PhxDcnSetBacklightLevelHw(kmd, dcn, dcn->CurrentBrightness, FALSE);
                }
                if (NT_SUCCESS(status) &&
                    InterlockedCompareExchange(&Device->CommitBlankPending, 0L, 2L) == 2L) {
                    Device->DcnBlanked = FALSE;
                    dcn->Blanked = FALSE;
                }
            }
            ExReleaseFastMutex(&dcn->BacklightLock);
            if (!ready) {
                GuardLog("phx-dcn314: panel wake skipped at backlight recheck");
            }
            if (NT_SUCCESS(status)) break;
        }
        if (attempt == 2u) {
            PhxDcnPlaneFailed(Device, kmd, dcn, status);
            break;
        }
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    PhxDcnPanelRetryMonitorD0(Device, kmd, dcn);
    PhxDcnPanelRetryExternalD0(Device, dcn);
    StartHealthLeave(Device);
}

/* ---- Conditional Unwind & Post-Display Restore (H2) ----------------------- */

static NTSTATUS
PhxDcnResumeHubpIfBlanked(_In_ const PHOENIX_KMD_STATE *Kmd,
                          _In_ const PHOENIX_DCN314_STATE *Dcn)
{
    const ULONG mask = BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN | BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE;
    ULONG ctrl = 0u;
    NTSTATUS status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &ctrl);

    if (!NT_SUCCESS(status) || !(ctrl & mask)) {
        return status;
    }
    if (ctrl == 0xffffffffu) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    status = PhxDcnWriteSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, ctrl & ~mask);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    return PhxDcnCheckDisplayReg(Kmd, Dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, 0u, mask);
}

/* The firmware duty is only valid with its original timing. The Lenovo
 * panel can resume with a different period even after a successful D0. */
static NTSTATUS
PhxDcnRestorePwmRegs(_In_ const PHOENIX_KMD_STATE *Kmd,
                     _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    BOOLEAN restore = Dcn->BacklightRestorePending;

    if (!restore && Dcn->PwmProfile == PhxPwmLen0001) {
        ULONG period = 0u;
        ULONG cntl2 = 0u;
        NTSTATUS status;

        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_PERIOD_CNTL, &period);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL2, &cntl2);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        if (period == 0xffffffffu || cntl2 == 0xffffffffu) {
            return STATUS_DEVICE_DATA_ERROR;
        }
        if (((period ^ Dcn->GopBlPwmPeriodCntl) & (BC250_PHX_DCN314_BL_PWM_PERIOD_MASK |
                                                   BC250_PHX_DCN314_BL_PWM_PERIOD_BITCNT_MASK)) != 0u ||
            ((cntl2 ^ Dcn->GopBlPwmCntl2) & BC250_PHX_DCN314_BL_PWM_CNTL2_FIELDS_MASK) != 0u) {
            restore = TRUE;
        }
    }
    return PhxDcnWriteBacklightReg(Kmd, Dcn, Dcn->GopBlPwmCntl, restore);
}

/* Drain in-flight callbacks before checking the PWM source. The serialized
 * stop path already excludes callbacks and cannot take a fast mutex. */
static NTSTATUS
PhxDcnRestoreGopBacklight(_Inout_ PHOENIX_KMD_STATE *Kmd,
                         _Inout_ PHOENIX_DCN314_STATE *Dcn,
                         BOOLEAN Serialized)
{
    BOOLEAN blLocked = (!Serialized && KeGetCurrentIrql() <= APC_LEVEL) ? TRUE : FALSE;
    NTSTATUS blStatus = STATUS_SUCCESS;
    if (blLocked) {
        ExAcquireFastMutex(&Dcn->BacklightLock);
    }
    if (PhxDcnPwmModified(Dcn) && Dcn->PwmProfile != PhxPwmUnavailable) {
        blStatus = PhxDcnRestorePwmRegs(Kmd, Dcn);
        if (NT_SUCCESS(blStatus)) {
            Dcn->CurrentBrightness = (UCHAR)Bc250PhxDcn314PwmDutyToLevel(
                (uint32_t)Dcn->GopBlPwmCntl, (uint32_t)Dcn->GopBlPwmPeriodCntl);
            Dcn->SavedBrightness = Dcn->CurrentBrightness;
            Dcn->PwmSource = PhxPwmOriginal;
        } else if (Serialized) {
            /* The system display path can run above DISPATCH_LEVEL. Keep
             * the last failure even if a later restore succeeds. */
            InterlockedExchange(&Kmd->PendingSerializedPwmError, (LONG)blStatus);
        } else {
            GuardLog("phx-dcn314: GOP PWM restore failed 0x%08X", (ULONG)blStatus);
        }
    }
    if (blLocked) {
        ExReleaseFastMutex(&Dcn->BacklightLock);
    }
    return blStatus;
}

static NTSTATUS
PhxDcnWaitGopScanout(_In_ const PHOENIX_KMD_STATE *Kmd,
                     _In_ const PHOENIX_DCN314_STATE *Dcn)
{
    ULONG waited = 0u;
    for (;;) {
        ULONG flipCtrl = 0u;
        ULONGLONG scanned = 0ULL;
        NTSTATUS status = PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL, &flipCtrl);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        if ((flipCtrl & BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING) == 0u &&
            NT_SUCCESS(PhxDcnReadEarliestInuseMc(Kmd, Dcn, &scanned)) &&
            scanned == Dcn->GopPrimaryAddr) {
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
PhxDcnCheckGopPrimary(_In_ const PHOENIX_KMD_STATE *Kmd,
                       _In_ const PHOENIX_DCN314_STATE *Dcn)
{
    ULONGLONG primary = 0ULL;
    NTSTATUS status = PhxDcnReadPrimaryMc(Kmd, Dcn, &primary);

    if (!NT_SUCCESS(status)) return status;
    if (primary != Dcn->GopPrimaryAddr) return STATUS_DEVICE_DATA_ERROR;
    status = PhxDcnCheckDisplayReg(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_SURFACE_PITCH,
                                  Dcn->GopPitchBytes / 4u - 1u, BC250_PHX_DCN314_SURFACE_PITCH_MASK);
    if (!NT_SUCCESS(status)) return status;
    return PhxDcnCheckDisplayReg(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_VMID_SETTINGS_0,
                                  0u, BC250_PHX_DCN314_VMID_SETTINGS_0_VMID_MASK);
}

static NTSTATUS
PhxDcnRestoreGopSurface(_Inout_ BC250_DEVICE *Device,
                        _In_ const PHOENIX_KMD_STATE *Kmd,
                        _In_ const PHOENIX_DCN314_STATE *Dcn)
{
    ULONG flipCtrl = 0u;
    ULONGLONG scanned = 0ULL;
    NTSTATUS status;

    if (!Dcn->GopPrimaryAddr || !Dcn->GopPitchBytes || (Dcn->GopPitchBytes & 3u) ||
        Dcn->GopPitchBytes / 4u - 1u > BC250_PHX_DCN314_SURFACE_PITCH_MASK) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (!Device->DcnDiverged && Dcn->CurrentAddr == Dcn->GopPrimaryAddr &&
        Dcn->CurrentPitchBytes == Dcn->GopPitchBytes &&
        NT_SUCCESS(PhxDcnReadSeg2(Kmd, Dcn, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL, &flipCtrl)) &&
        (flipCtrl & BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING) == 0u &&
        NT_SUCCESS(PhxDcnCheckGopPrimary(Kmd, Dcn)) &&
        NT_SUCCESS(PhxDcnReadEarliestInuseMc(Kmd, Dcn, &scanned)) && scanned == Dcn->GopPrimaryAddr) {
        /* Matching addresses can be buffered behind an unresolved request. */
        status = PhxDcnCheckOtgMasterIdle(Kmd, Dcn);
        if (!NT_SUCCESS(status)) return status;
        return PhxDcnResumeHubpIfBlanked(Kmd, Dcn);
    }
    status = PhxDcnFlipWriteSequence(Device, Kmd, Dcn, Dcn->GopPrimaryAddr, Dcn->GopPitchBytes,
                                     4u, FALSE, NULL);
    if (!NT_SUCCESS(status)) return status;
    /* Check the programmed surface before allowing DMA. The in-use address may
     * still describe the previous frame until HUBP resumes and the flip latches. */
    status = PhxDcnCheckGopPrimary(Kmd, Dcn);
    if (!NT_SUCCESS(status)) return status;
    status = PhxDcnResumeHubpIfBlanked(Kmd, Dcn);
    if (!NT_SUCCESS(status)) return status;
    status = PhxDcnWaitGopScanout(Kmd, Dcn);
    if (!NT_SUCCESS(status)) return status;
    return PhxDcnCheckGopPrimary(Kmd, Dcn);
}

/* Run all cleanup steps. Preserve the first failure in handoff priority order. */
static NTSTATUS
PhxDcnFirstError(NTSTATUS First, NTSTATUS Next)
{
    return NT_SUCCESS(First) ? Next : First;
}

static NTSTATUS
PhxDcnRestoreGopTiming(_Inout_ BC250_DEVICE *Device,
                       _In_ const PHOENIX_KMD_STATE *Kmd,
                       _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    NTSTATUS status = STATUS_SUCCESS;

    if (Dcn->OtgTimingModified) {
        status = PhxDcnProgramOtgVTiming(Device, Kmd, Dcn,
                                         Dcn->GopOtgVTotal, Dcn->GopOtgVTotalMin, Dcn->GopOtgVTotalMax,
                                         Dcn->GopOtgVBlankStartEnd, Dcn->GopOtgVSyncA, TRUE);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        Dcn->OtgTimingModified = FALSE;
        Dcn->ActiveRefreshIndex = 0u;
    }
    return PhxDcnRestoreOtgLockControls(Kmd, Dcn);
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
    NTSTATUS timingStatus;
    NTSTATUS blStatus;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    kmd = PhxDcnKmdState(Device);
    dcn = PhxDcnState(Device);
    if (kmd == NULL || dcn == NULL || !dcn->Initialized) {
        return STATUS_SUCCESS;
    }
    if (dcn->Unwound) {
        return dcn->HwAccessLost ? STATUS_DEVICE_NOT_READY : dcn->GopRestoreStatus;
    }
    if (Serialized && !dcn->Admitted && !dcn->HwAccessLost &&
        (NT_SUCCESS(dcn->GopRestoreStatus) || !Device->DcnWriteEnabled)) {
        return dcn->GopRestoreStatus;
    }
    dcn->GopRestoreStatus = STATUS_DEVICE_NOT_READY;

    /* 1. Close flip admission immediately. */
    dcn->Admitted = FALSE;
    Device->VidPnFlipEnabled = FALSE;

    /* 2. If hardware access is already lost: perform ZERO MMIO. */
    if (dcn->HwAccessLost) {
        dcn->OsVsyncWanted = FALSE;
        Device->DisplayLifecycle.VsyncArmedMask = 0ul;
        InterlockedExchange(&dcn->VsyncArmed, 0L);
        InterlockedExchange(&Device->DcnVsyncArmed, 0L);
        InterlockedIncrement(&dcn->Generation);
        if (!Serialized) WddmOtgInvalidateAllEpochs(Device);
        else Bc250OtgInvalidateAll(Device->Otg);
        return STATUS_DEVICE_NOT_READY;
    }

    /* 3. Disable & readback-verify VSync IRQ (adapter-wide teardown clears VsyncArmedMask). */
    if (!Serialized && KeGetCurrentIrql() <= DISPATCH_LEVEL &&
        Device->Dxgk.DxgkCbSynchronizeExecution != NULL) {
        irqStatus = PhoenixDcn314VsyncEnable(Device, FALSE);
    } else {
        dcn->OsVsyncWanted = FALSE;
        irqStatus = PhxDcnDisableVsyncDirect(Device, kmd, dcn, 2u);
    }
    dcn->OsVsyncWanted = FALSE;
    Device->DisplayLifecycle.VsyncArmedMask = 0ul;
    InterlockedExchange(&Device->DcnVsyncArmed, 0L);

    /* 4. Drain queued DPCs at PASSIVE_LEVEL, then bump Generation & clear latches. */
    if (!Serialized && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        KeFlushQueuedDpcs();
    }
    InterlockedIncrement(&dcn->Generation);
    if (!Serialized) WddmOtgInvalidateAllEpochs(Device);
    else Bc250OtgInvalidateAll(Device->Otg);

    /* 5. Restore the firmware scanout, timing and backlight independently. */
    status = PhxDcnRestoreGopSurface(Device, kmd, dcn);
    timingStatus = PhxDcnRestoreGopTiming(Device, kmd, dcn);
    blStatus = PhxDcnRestoreGopBacklight(kmd, dcn, Serialized);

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

    status = PhxDcnFirstError(status, dpgStatus);
    status = PhxDcnFirstError(status, irqStatus);
    status = PhxDcnFirstError(status, timingStatus);
    dcn->GopRestoreStatus = PhxDcnFirstError(status, blStatus);
    return dcn->GopRestoreStatus;
}

NTSTATUS
PhoenixDcn314RestorePostDisplaySerialized(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd = PhxDcnKmdState(Device);
    /* Serialized ownership can arrive above DISPATCH_LEVEL. A passive
     * transaction already in progress must finish before a later retry. */
    if (kmd && !PhoenixPanelQueueClose(kmd)) return STATUS_DEVICE_BUSY;
    return PhxDcnRestoreCore(Device, TRUE);
}

NTSTATUS
PhoenixDcn314Stop(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_DCN314_STATE *dcn;
    NTSTATUS status;

    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_SUCCESS;
    }
    PhxDcnReportPwmError(PhxDcnKmdState(Device));
    dcn = PhxDcnState(Device);
    if (dcn == NULL || !dcn->Initialized) {
        return STATUS_SUCCESS;
    }
    if (dcn->Unwound) {
        return dcn->HwAccessLost ? STATUS_DEVICE_NOT_READY : dcn->GopRestoreStatus;
    }

    PhoenixDcn314HpdClose(Device);
    (void)PhoenixDcn314TeardownExternalPath(Device);
    InterlockedExchange(&dcn->MonitorD0RetryState, 0L);
    InterlockedExchange(&dcn->ExtD0RetryState, 0L);
    PhoenixPanelQueueDrain(PhxDcnKmdState(Device));
    /* Sample the active mode before restoring the inherited GOP timing. */
    if (!dcn->HwAccessLost && dcn->ActiveRefreshIndex < dcn->RefreshModeCount &&
        dcn->ActiveRefreshIndex < PHOENIX_DCN314_MAX_REFRESH_MODES) {
        const PHOENIX_DCN314_REFRESH_MODE *mode = &dcn->RefreshTimings[dcn->ActiveRefreshIndex];
        PhxDcnLogScanState(PhxDcnKmdState(Device), dcn, "stop", mode->HTotal, mode->VTotal, FALSE);
    }
    status = PhxDcnRestoreCore(Device, FALSE);
    /* Wait for any monitor.sys brightness callback before BAR5 is unmapped. */
    ExAcquireFastMutex(&dcn->BacklightLock);
    dcn->Admitted = FALSE;
    dcn->Unwound = TRUE;
    Device->DcnWriteEnabled = FALSE;
    ExReleaseFastMutex(&dcn->BacklightLock);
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
    (void)PhoenixPanelQueueClose(PhxDcnKmdState(Device));
    /* May run at DIRQL: never acquire KSPIN_LOCK HpdQueueLock here. */
    InterlockedExchange(&dcn->HpdClosing, 1L);
    InterlockedExchange(&dcn->PendingHpdLongMask, 0L);
    InterlockedExchange(&dcn->PendingHpdRxMask, 0L);
    InterlockedExchange(&dcn->MonitorD0RetryState, 0L);
    InterlockedExchange(&dcn->ExtD0RetryState, 0L);
    dcn->OsVsyncWanted = FALSE;
    dcn->HwAccessLost = TRUE;
    dcn->Admitted = FALSE;
    Device->VidPnFlipEnabled = FALSE;
    Bc250DisplayLifecycleSetFence(&Device->DisplayLifecycle, BC250_DISPLAY_FENCE_ACCESS_LOST);
    InterlockedExchange(&dcn->VsyncArmed, 0L);
    InterlockedExchange(&Device->DcnVsyncArmed, 0L);
    InterlockedIncrement(&dcn->Generation);
    WddmOtgInvalidateAllEpochs(Device);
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

static NTSTATUS
PhxDcnCopyEdidSlice(_In_reads_bytes_(SrcBytes) const UCHAR *SrcEdid,
                    ULONG SrcBytes,
                    ULONG Offset,
                    _Out_writes_bytes_(Length) PUCHAR Buffer,
                    ULONG Length)
{
    ULONG copy;

    if (Offset >= SrcBytes) {
        return STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
    }
    copy = min(Length, SrcBytes - Offset);
    RtlCopyMemory(Buffer, SrcEdid + Offset, copy);
    if (copy < Length) {
        RtlZeroMemory(Buffer + copy, Length - copy);
    }
    return STATUS_SUCCESS;
}

NTSTATUS
PhoenixDcn314QueryEdid(_In_ const BC250_DEVICE *Device,
                       ULONG ChildUid,
                       ULONG Offset,
                       _Out_writes_bytes_(Length) PUCHAR Buffer,
                       ULONG Length)
{
    PHOENIX_DCN314_STATE *dcn;

    if (Device == NULL || Buffer == NULL || Length == 0u) {
        return STATUS_INVALID_PARAMETER;
    }
    dcn = PhxDcnState(Device);
    if (dcn == NULL || !dcn->Initialized) {
        return STATUS_MONITOR_NO_DESCRIPTOR;
    }
    if (ChildUid == BC250_DISPLAY_FIRST_UID) {
        if (!dcn->EdidValid || dcn->EdidBytes < BC250_EDID_BLOCK) {
            return STATUS_MONITOR_NO_DESCRIPTOR;
        }
        return PhxDcnCopyEdidSlice(dcn->Edid, dcn->EdidBytes, Offset, Buffer, Length);
    }
    if (ChildUid == (BC250_DISPLAY_FIRST_UID + 1u)) {
        NTSTATUS status;
        if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
            return STATUS_MONITOR_NO_DESCRIPTOR;
        }
        (void)KeWaitForSingleObject(&dcn->ExtPipeLock, Executive, KernelMode, FALSE, NULL);
        if ((dcn->ExtPipe.State != PHX_EXT_STATE_CONNECTED &&
             dcn->ExtPipe.State != PHX_EXT_STATE_ACTIVE) ||
            dcn->ExtPipe.EdidBytes < BC250_EDID_BLOCK ||
            dcn->ExtPipe.EdidBytes > sizeof(dcn->ExtPipe.Edid)) {
            status = STATUS_MONITOR_NO_DESCRIPTOR;
        } else {
            status = PhxDcnCopyEdidSlice(dcn->ExtPipe.Edid, dcn->ExtPipe.EdidBytes,
                                         Offset, Buffer, Length);
        }
        KeReleaseMutex(&dcn->ExtPipeLock, FALSE);
        return status;
    }
    return STATUS_INVALID_PARAMETER;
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
    if (!NT_SUCCESS(PhxDcnReadFlipControl(kmd, dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &cntl))) {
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
    if (!NT_SUCCESS(PhxDcnReadFlipControl(kmd, dcn, BC250_PHX_DCN314_OTG0_CONTROL, &otg))) {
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
    status = PhxDcnReadFlipControl(kmd, dcn, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &cntl);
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
    if (dcn->PwmProfile == PhxPwmUnavailable) {
        return STATUS_NOT_SUPPORTED;
    }

    *OutDevice = device;
    *OutKmd = kmd;
    *OutDcn = dcn;
    return STATUS_SUCCESS;
}

/* One logical representative per distinct positive duty. Keep 0..100
 * when all settings fit. Sleep has no live PWM sample to consult. */
static NTSTATUS
PhxDcnPanelLevels(_In_ const BC250_DEVICE *Device, _In_ const PHOENIX_KMD_STATE *Kmd,
                  _Inout_ PHOENIX_DCN314_STATE *Dcn, ULONG BufferSize,
                  PUCHAR LevelCount, PUCHAR BrightnessLevels)
{
    PHX_DCN_PWM_SCALE scale;
    ULONG units;
    UCHAR levels[101];
    ULONG count = 0u;
    ULONG previous = 0u;
    ULONG i;
    NTSTATUS status;

    *LevelCount = 0u;
    ExAcquireFastMutex(&Dcn->BacklightLock);
    if (!Dcn->Admitted || Dcn->Unwound || Dcn->HwAccessLost || !Device->DcnWriteEnabled) {
        status = STATUS_DEVICE_NOT_READY;
    } else if (PhxDcnMonitorOff(Dcn)) {
        /* Recreate the last valid range in whole counts. */
        status = PhxDcnPanelPwmScale(Dcn->PanelScaleCount, BC250_PHX_DCN314_BL_PWM_EN_MASK, &scale);
    } else {
        status = PhxDcnReadPanelPwm(Kmd, Dcn, &scale, &units);
        if (NT_SUCCESS(status)) {
            Dcn->PanelScaleCount = scale.Full;
        }
    }
    ExReleaseFastMutex(&Dcn->BacklightLock);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    for (i = 0u; i <= 100u; ++i) {
        ULONG duty = PhxDcnActivePwmDuty(&scale, (UCHAR)i);
        if (duty != previous) {
            levels[count++] = PhxDcnLogicalBrightness(&scale, duty / scale.Quantum);
            previous = duty;
        }
    }
    if (BufferSize < count) {
        return STATUS_BUFFER_TOO_SMALL;
    }
    for (i = 0u; i < count; ++i) {
        BrightnessLevels[i] = levels[i];
    }
    *LevelCount = (UCHAR)count;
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
    if (dcn->PwmProfile == PhxPwmLen0001) {
        return PhxDcnPanelLevels(device, kmd, dcn, BufferSize, LevelCount, BrightnessLevels);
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
PhxDcnSetBrightnessLocked(_In_ BC250_DEVICE *Device,
                          _In_ const PHOENIX_KMD_STATE *Kmd,
                          _Inout_ PHOENIX_DCN314_STATE *Dcn,
                          UCHAR Brightness)
{
    BOOLEAN panel = Dcn->PwmProfile == PhxPwmLen0001;
    BOOLEAN off = PhxDcnMonitorOff(Dcn);

    if (!Dcn->Admitted || Dcn->Unwound || Dcn->HwAccessLost || !Device->DcnWriteEnabled ||
        (panel && Device->DisplayStart == BC250_DISPLAY_START_NO_POST)) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (off || (panel && InterlockedCompareExchange(&Device->StartVisibilityPending, 0L, 0L) != 0L)) {
        /* D0 and the first OS visibility grant consume these requests. */
        Dcn->PwmWake = off ? PhxPwmSuspendedTarget : PhxPwmApplyTarget;
        Dcn->CurrentBrightness = Dcn->SavedBrightness = Brightness;
        return STATUS_SUCCESS;
    }
    if (InterlockedCompareExchange(&Dcn->MonitorD0RetryState, 0L, 0L) != 0L ||
        Bc250DisplayTargetIsDpmsOff(&Device->DisplayLifecycle, 0ul) != 0) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (panel && (!Device->SourceVisible || Device->DcnBlanked || Dcn->Blanked ||
                  InterlockedCompareExchange(&Device->CommitBlankPending, 0L, 0L) != 0L)) {
        /* An internal blank can end at interrupt level, where PWM cannot run. */
        return STATUS_DEVICE_NOT_READY;
    }
    return PhxDcnSetBacklightLevelHw(Kmd, Dcn, Brightness, TRUE);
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
    status = PhxDcnSetBrightnessLocked(device, kmd, dcn, Brightness);
    ExReleaseFastMutex(&dcn->BacklightLock);
    return status;
}

/* Caller holds BacklightLock. Do not mask a failed restore with its target. */
static NTSTATUS
PhxDcnSamplePanelLevel(_In_ const PHOENIX_KMD_STATE *Kmd, _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    PHX_DCN_PWM_SCALE scale;
    ULONG units;
    NTSTATUS status;

    if (PhxDcnPwmStale(Dcn) || Dcn->PwmWake != PhxPwmIdle) {
        return STATUS_DEVICE_NOT_READY;
    }
    status = PhxDcnReadPanelPwm(Kmd, Dcn, &scale, &units);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (!units) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    /* Preserve a quantized request only while the live duty agrees. */
    if (units * scale.Quantum != PhxDcnActivePwmDuty(&scale, Dcn->CurrentBrightness)) {
        Dcn->CurrentBrightness = PhxDcnLogicalBrightness(&scale, units);
        Dcn->SavedBrightness = Dcn->CurrentBrightness;
    }
    Dcn->PanelScaleCount = scale.Full;
    return STATUS_SUCCESS;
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
    if (dcn->PwmProfile == PhxPwmLen0001 && !PhxDcnMonitorOff(dcn)) {
        status = PhxDcnSamplePanelLevel(kmd, dcn);
    } else if (!PhxDcnMonitorOff(dcn) && !PhxDcnPwmStale(dcn) && dcn->PwmWake == PhxPwmIdle) {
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
    *Brightness = NT_SUCCESS(status) ? dcn->CurrentBrightness : 0u;
    ExReleaseFastMutex(&dcn->BacklightLock);
    return status;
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
    BrightnessCaps->SmoothBrightness = dcn->PwmProfile == PhxPwmLen0001 ? 0u : 1u;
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
    if (dcn->PwmProfile == PhxPwmLen0001 && BrightnessState->SmoothBrightness) {
        ExReleaseFastMutex(&dcn->BacklightLock);
        return STATUS_NOT_SUPPORTED;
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
    if (dcn->PwmProfile == PhxPwmLen0001 && !PhxDcnMonitorOff(dcn)) {
        status = PhxDcnSamplePanelLevel(kmd, dcn);
        if (!NT_SUCCESS(status)) {
            ExReleaseFastMutex(&dcn->BacklightLock);
            return status;
        }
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
    if (dcn == NULL || dcn->PwmProfile == PhxPwmUnavailable) {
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

static void
PhxDcnSuspendMonitor(_Inout_ BC250_DEVICE *Device,
                     _In_ PHOENIX_KMD_STATE *Kmd,
                     _Inout_ PHOENIX_DCN314_STATE *Dcn,
                     DEVICE_POWER_STATE DevicePowerState,
                     POWER_ACTION ActionType)
{
    BOOLEAN keepCloneVsync;
    UCHAR savedBl;

    InterlockedExchange(&Dcn->MonitorD0RetryState, 0L);
    Dcn->MonitorD0LastError = STATUS_SUCCESS;
    Bc250DisplayTargetSetDpms(&Device->DisplayLifecycle, 0ul, 0);
    /* Keep OTG0 VSync armed while a running non-DPMS-off clone shares OTG0's
     * source so WddmNotifyCloneGateLocked never stalls OTG1. */
    keepCloneVsync = (PhxDcnTarget0CloneRunning(Device) &&
                      Bc250DisplayTargetIsDpmsOff(&Device->DisplayLifecycle, 1ul) == 0)
                         ? TRUE
                         : FALSE;
    if (!Dcn->HwAccessLost) {
        (void)PhxDcnSetMonitorBlankStatus(Device, Kmd, Dcn, TRUE);
    }
    if (!Dcn->HwAccessLost && !keepCloneVsync) {
        if (KeGetCurrentIrql() <= DISPATCH_LEVEL &&
            Device->Dxgk.DxgkCbSynchronizeExecution != NULL) {
            (void)PhxDcnChangeVsync(Device, FALSE, TRUE);
        } else {
            (void)PhxDcnDisableVsyncDirect(Device, Kmd, Dcn, 1u);
        }
    }

    savedBl = PhxDcnMonitorBacklight(Device, Kmd, Dcn, TRUE);

    GuardLog("phx-dcn314: monitor D%u (action=%u) blank requested saved_bl=%u os_vsync=%u clone_keep=%u",
             (ULONG)DevicePowerState, (ULONG)ActionType,
             (ULONG)savedBl, Dcn->OsVsyncWanted ? 1u : 0u,
             keepCloneVsync ? 1u : 0u);
}

/* Reconcile VSync against OsVsyncWanted after monitor D0 or panel recovery. */
static BOOLEAN
PhxDcnRestoreMonitorVsync(_Inout_ BC250_DEVICE *Device, _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    if (Dcn->HwAccessLost) {
        Dcn->OsVsyncWanted = FALSE;
        return FALSE;
    }
    if (!NT_SUCCESS(PhxDcnChangeVsync(Device, TRUE, TRUE))) {
        return FALSE;
    }
    return (InterlockedCompareExchange(&Dcn->VsyncArmed, 0L, 0L) != 0L) ? TRUE : FALSE;
}

static BOOLEAN
PhxDcnCanImmediateMonitorD0(_In_ BC250_DEVICE *Device,
                            _In_ const PHOENIX_DCN314_STATE *Dcn,
                            BOOLEAN Otg0Visible)
{
    return (!Dcn->HwAccessLost && Otg0Visible &&
            Bc250DisplayReadyPictureAllowed(&Device->DisplayLifecycle) &&
            InterlockedCompareExchange(&Device->StartVisibilityPending, 0L, 0L) == 0L &&
            InterlockedCompareExchange(&Device->CommitBlankPending, 0L, 0L) == 0L)
               ? TRUE
               : FALSE;
}

static BOOLEAN
PhxDcnRunImmediateMonitorD0(_Inout_ BC250_DEVICE *Device,
                            _In_ PHOENIX_KMD_STATE *Kmd,
                            _Inout_ PHOENIX_DCN314_STATE *Dcn,
                            _Inout_ UCHAR *RestoreBl)
{
    NTSTATUS status;
    BOOLEAN unblanked = FALSE;

    status = PhxDcnSetMonitorBlankStatus(Device, Kmd, Dcn, FALSE);
    if (NT_SUCCESS(status)) {
        unblanked = TRUE;
        if (Dcn->PwmProfile == PhxPwmLen0001) {
            status = PhxDcnWakeVisiblePanelStatus(Device);
        } else {
            status = PhxDcnMonitorBacklightStatus(Device, Kmd, Dcn, FALSE, RestoreBl);
        }
    }
    if (!NT_SUCCESS(status)) {
        Bc250DisplayTargetSetDpms(&Device->DisplayLifecycle, 0ul, 0);
        Dcn->MonitorD0LastError = (ULONG)status;
        InterlockedExchange(&Dcn->MonitorD0RetryState, 1L);
        PhoenixPanelQueueRequest(Kmd);
        GuardLog("phx-dcn314: monitor D0 unblank failed status=0x%08X queued retry",
                 (ULONG)status);
    }
    return unblanked;
}

static void
PhxDcnResumeMonitor(_Inout_ BC250_DEVICE *Device,
                    _In_ PHOENIX_KMD_STATE *Kmd,
                    _Inout_ PHOENIX_DCN314_STATE *Dcn,
                    POWER_ACTION ActionType)
{
    const BOOLEAN otg0Active = PhxDcnOtg0Active(Device);
    const ULONG otg0Source = Bc250OtgIsRunning(&Device->Otg[0]) ? Device->Otg[0].SourceId : 0u;
    const BOOLEAN otg0Visible = (otg0Active &&
        PhxDcnSourceVisible(Device, otg0Source)) ? TRUE : FALSE;
    UCHAR restoreBl = Dcn->CurrentBrightness;
    BOOLEAN immediate;
    BOOLEAN unblanked = FALSE;
    BOOLEAN restoredVsync;

    InterlockedExchange(&Dcn->MonitorD0RetryState, 0L);
    Dcn->MonitorD0LastError = STATUS_SUCCESS;
    Bc250DisplayTargetSetDpms(&Device->DisplayLifecycle, 0ul, 1);

    if (!Dcn->HwAccessLost &&
        Device->DisplayLifecycle.AccessLostFence == BC250_DISPLAY_FENCE_NONE &&
        Device->DisplayLifecycle.WriterGate.AdmissionClosed == BC250_WRITER_BARRIER_NONE &&
        (Bc250WriterGateIsSyncUncertain(&Device->DisplayLifecycle.WriterGate) ||
         Bc250OtgAnyInvalidationPending(Device->Otg))) {
        (void)WddmRecoverTransientSync(Device);
    }

    immediate = PhxDcnCanImmediateMonitorD0(Device, Dcn, otg0Visible);
    if (Dcn->PwmProfile == PhxPwmLen0001 || !immediate) {
        NTSTATUS blStatus = PhxDcnMonitorBacklightStatus(Device, Kmd, Dcn, FALSE, &restoreBl);
        if (!immediate && !Dcn->HwAccessLost && !NT_SUCCESS(blStatus)) {
            Bc250DisplayTargetSetDpms(&Device->DisplayLifecycle, 0ul, 0);
            Dcn->MonitorD0LastError = (ULONG)blStatus;
            InterlockedExchange(&Dcn->MonitorD0RetryState, 1L);
            GuardLog("phx-dcn314: hidden monitor D0 PWM failed status=0x%08X armed retry",
                     (ULONG)blStatus);
        }
    } else {
        PhxDcnBeginGenericMonitorD0(Dcn);
    }

    /* D0 cannot release the first-plane hold or unblank a detached pipe. */
    if (!Dcn->HwAccessLost && otg0Visible &&
        !Bc250DisplayReadyPictureAllowed(&Device->DisplayLifecycle)) {
        InterlockedExchange(&Device->CommitBlankPending, 1L);
        WddmLogReadyPictureBlockedOnce(Device, "phx-mon-wake");
    } else if (immediate) {
        unblanked = PhxDcnRunImmediateMonitorD0(Device, Kmd, Dcn, &restoreBl);
    }
    /* The plane may have arrived in D3, or D3 may have won the race
     * with the passive callback. Only a hardware flip can publish 2. */
    if (!Dcn->HwAccessLost && otg0Active &&
        Bc250DisplayReadyPictureAllowed(&Device->DisplayLifecycle) &&
        InterlockedCompareExchange(&Device->CommitBlankPending, 0L, 0L) == 2L) {
        PhoenixPanelQueueRequest(Kmd);
    }
    restoredVsync = PhxDcnRestoreMonitorVsync(Device, Dcn);

    if (Dcn->Admitted && !Dcn->Unwound && !Dcn->HwAccessLost) {
        PhxDcnLogPanelState(Kmd, Dcn);
    }
    GuardLog("phx-dcn314: monitor D0 (action=%u) unblank=%u target_bl=%u vsync=%u",
             (ULONG)ActionType, unblanked ? 1u : 0u,
             (ULONG)restoreBl, restoredVsync ? 1u : 0u);
}

static NTSTATUS
PhxDcnSetExternalPowerState(_Inout_ BC250_DEVICE *Device,
                            _In_ PHOENIX_KMD_STATE *Kmd,
                            _Inout_ PHOENIX_DCN314_STATE *Dcn,
                            DEVICE_POWER_STATE DevicePowerState)
{
    BOOLEAN sourceVisible;
    BOOLEAN wantBlank;
    BOOLEAN queuedRetry = FALSE;
    NTSTATUS blankStatus;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    StartHealthEnter(Device);
    if (Bc250OtgIsBound(&Device->Otg[1])) {
        sourceVisible = PhxDcnSourceVisible(Device, Device->Otg[1].SourceId);
    } else {
        sourceVisible = (DevicePowerState == PowerDeviceD0) ? TRUE : FALSE;
    }
    wantBlank = ((DevicePowerState != PowerDeviceD0) || !sourceVisible) ? TRUE : FALSE;
    blankStatus = PhoenixDcn314ApplyExternalPowerState(
        Device, (DevicePowerState == PowerDeviceD0) ? TRUE : FALSE, wantBlank, &queuedRetry);
    if (queuedRetry) {
        PhoenixPanelQueueRequest(Kmd);
        GuardLog("phx-dcn314: external D0 unblank failed status=0x%08X queued retry",
                 (ULONG)blankStatus);
    }
    if (!Dcn->HwAccessLost) {
        (void)PhoenixDcn314VsyncReconcile(Device);
    }
    StartHealthLeave(Device);
    return STATUS_SUCCESS;
}

/* WDDM DxgkDdiSetPowerState (dispmprt.h) contract: returns STATUS_SUCCESS if it
 * succeeds; it should never fail, and must return an NTSTATUS passing NT_SUCCESS.
 * Transient child D0 unblank failures therefore roll back logical DPMS, record
 * the hardware NTSTATUS, and queue bounded passive recovery on the existing
 * panel worker while returning STATUS_SUCCESS to Dxgkrnl. */
NTSTATUS
PhoenixDcn314SetPowerState(_Inout_ BC250_DEVICE *Device,
                           ULONG DeviceUid,
                           DEVICE_POWER_STATE DevicePowerState,
                           POWER_ACTION ActionType)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    int targetSlot;

    if (Device == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    kmd = PhxDcnKmdState(Device);
    PhxDcnReportPwmError(kmd);
    dcn = PhxDcnState(Device);

    /* Pre-existing unsupported limitation: active adapter D3 is not implemented yet (WDDM SetPowerState expects
     * NT_SUCCESS; full adapter D3 is deferred to follow-up work). Returning STATUS_DEVICE_BUSY here leaves
     * routing, DPMS, and VSync state unchanged. */
    if (DeviceUid == DISPLAY_ADAPTER_HW_ID) {
        return (DevicePowerState == PowerDeviceD0) ? STATUS_SUCCESS : STATUS_DEVICE_BUSY;
    }

    targetSlot = Bc250DisplayChildIndex(BC250_DISPLAY_BACKEND_DCN_3_1_4, Device->DcnCaps, DeviceUid);
    if (targetSlot < 0) {
        return STATUS_NOT_SUPPORTED;
    }

    if (kmd == NULL || dcn == NULL || !dcn->Initialized || !dcn->Admitted ||
        dcn->Unwound || !Device->DcnWriteEnabled) {
        Bc250DisplayTargetSetDpms(&Device->DisplayLifecycle, (unsigned long)targetSlot,
                                  (DevicePowerState == PowerDeviceD0) ? 1 : 0);
        return STATUS_SUCCESS;
    }

    /* Monitor child power state (DPMS / Modern Standby display off/on at Adapter D0). */
    if (targetSlot == 0) {
        /* DxgkDdiSetPowerState runs at PASSIVE_LEVEL. LEN0001 serializes
         * DPG, VSync and PWM under the lifecycle mutex. Reject an invalid
         * caller before changing any of them so a later passive call sees
         * the original power state and interrupt request. */
        if (dcn->PwmProfile == PhxPwmLen0001 && KeGetCurrentIrql() != PASSIVE_LEVEL) {
            return STATUS_INVALID_DEVICE_STATE;
        }
        if (KeGetCurrentIrql() == PASSIVE_LEVEL) StartHealthEnter(Device);
        if (DevicePowerState == PowerDeviceD0) {
            PhxDcnResumeMonitor(Device, kmd, dcn, ActionType);
        } else {
            PhxDcnSuspendMonitor(Device, kmd, dcn, DevicePowerState, ActionType);
        }
        if (KeGetCurrentIrql() == PASSIVE_LEVEL) StartHealthLeave(Device);
        return STATUS_SUCCESS;
    }

    /* Secondary child DPMS at Adapter D0 blanks/unblanks Pipe 1 when active
     * and updates target slot 1 without disturbing target 0 or Adapter D3. */
    if (targetSlot == 1) {
        return PhxDcnSetExternalPowerState(Device, kmd, dcn, DevicePowerState);
    }
    Bc250DisplayTargetSetDpms(&Device->DisplayLifecycle, (unsigned long)targetSlot,
                              (DevicePowerState == PowerDeviceD0) ? 1 : 0);
    return STATUS_SUCCESS;
}

#endif /* defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD) */
