/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_dcn314_dual.c - DCN 3.1.4 Pipe 1 / OTG 1 external DP
 * bring-up, retained Pipe 0 compatibility verification, transactional rollback
 * with COMPBUF and single-panel SMU baseline restore, unplug teardown, and
 * Pipe 1 flip / scanout / pending / blank / scanline hardware helpers.
 */
#include "phoenix_dcn314_dual.h"
#include <string.h>

#define PHX_DUAL_POLL_LIMIT                200u
#define PHX_DUAL_POLL_STEP_US              10u
#define PHX_DUAL_OTG_STOP_POLL_LIMIT       50u
#define PHX_DUAL_OTG_STOP_STEP_US          1000u
#define PHX_DUAL_DRAIN_POLL_LIMIT          50u
#define PHX_DUAL_DRAIN_STEP_US             1000u
#define PHX_DUAL_PIPE1_IDX                 1u
#define PHX_DUAL_OTG1_IDX                  1u
#define PHX_DUAL_MPCC_NONE                 0x0000000Fu
#define PHX_DUAL_PG_STATUS_ON              0u
#define PHX_DUAL_MC_48BIT_MASK             0x0000FFFFFFFFFFFFULL
#define PHX_DUAL_DPPCLK0_DTO_ENABLE_MASK   0x00000001u
#define PHX_DUAL_ARB_WM_SELECT_MASK        0x00000003u

static void phx_dual_stall(const PHX_DUAL_OPS *Ops, uint32_t Usec)
{
    if (Ops != NULL && Ops->StallUs != NULL) {
        Ops->StallUs(Ops->Ctx, Usec);
    }
}

static void phx_dual_sleep_us(const PHX_DUAL_OPS *Ops, uint32_t Usec)
{
    if (Ops == NULL || Usec == 0u) {
        return;
    }
    if (Ops->LinkOps.SleepUs != NULL) {
        Ops->LinkOps.SleepUs(Ops->LinkOps.Ctx, Usec);
    } else if (Ops->StallUs != NULL) {
        Ops->StallUs(Ops->Ctx, Usec);
    }
}

static int phx_dual_record_err(int FirstErr, int NextErr)
{
    return (FirstErr != PHX_DUAL_OK) ? FirstErr : NextErr;
}

int PhxDualSmuClockSatisfies(uint32_t RequestedKhz, uint32_t ActualKhz)
{
    uint32_t reqFloorKhz;
    if (RequestedKhz == 0u || ActualKhz == 0u) {
        return 0;
    }
    reqFloorKhz = Bc250PhxDcn314KhzToMhzCeil(RequestedKhz) * 1000u;
    return (ActualKhz >= reqFloorKhz) ? 1 : 0;
}

uint32_t PhxDualComputeSmuDppclkKhz(const NagiPhxDmlPipesOut *DmlOut, uint32_t PipeCount)
{
    uint32_t best;
    uint32_t i;

    if (DmlOut == NULL) {
        return 0u;
    }
    best = DmlOut->dppclk_khz;
    if (PipeCount > NAGI_PHX_DML_MAX_PIPES) {
        PipeCount = NAGI_PHX_DML_MAX_PIPES;
    }
    for (i = 0u; i < PipeCount; i++) {
        if (DmlOut->pipe_dppclk_khz[i] > best) {
            best = DmlOut->pipe_dppclk_khz[i];
        }
    }
    /* Linux dcn314_clk_mgr.c:286 workaround: keep global DPPCLK >= 100 MHz. */
    if (best < PHX_DUAL_MIN_DPPCLK_KHZ) {
        best = PHX_DUAL_MIN_DPPCLK_KHZ;
    }
    return best;
}

uint32_t PhxDualEncodeDppDto(uint32_t PipeDppclkKhz, uint32_t RefDppclkKhz)
{
    uint32_t modulo = 0xFFu;
    uint32_t phase;

    if (RefDppclkKhz == 0u || PipeDppclkKhz == 0u || PipeDppclkKhz >= RefDppclkKhz) {
        phase = modulo;
    } else {
        /* Linux dcn31_dccg.c:66 ceiling ratio: ((modulo * req) + ref - 1) / ref. */
        uint64_t num = ((uint64_t)PipeDppclkKhz * (uint64_t)modulo) + (uint64_t)(RefDppclkKhz - 1u);
        phase = (uint32_t)(num / (uint64_t)RefDppclkKhz);
        if (phase < 1u) {
            phase = 1u;
        }
        if (phase > modulo) {
            phase = modulo;
        }
    }
    return ((modulo << BC250_PHX_DCN314_DPPCLK_DTO_MODULO_SHIFT) &
            BC250_PHX_DCN314_DPPCLK_DTO_MODULO_MASK) |
           (phase & BC250_PHX_DCN314_DPPCLK_DTO_PHASE_MASK);
}

int PhxDualTimingEquals(const PHX_EXT_LINK_TIMING *A, const PHX_EXT_LINK_TIMING *B)
{
    if (A == NULL || B == NULL) {
        return 0;
    }
    return (A->PixelClockKhz == B->PixelClockKhz &&
            A->HActive == B->HActive &&
            A->HTotal == B->HTotal &&
            A->HBlankEnd == B->HBlankEnd &&
            A->HSyncWidth == B->HSyncWidth &&
            A->HSyncPolNeg == B->HSyncPolNeg &&
            A->VActive == B->VActive &&
            A->VTotal == B->VTotal &&
            A->VBlankEnd == B->VBlankEnd &&
            A->VSyncWidth == B->VSyncWidth &&
            A->VSyncPolNeg == B->VSyncPolNeg &&
            ((A->Bpc != 0u ? A->Bpc : 8u) == (B->Bpc != 0u ? B->Bpc : 8u)) &&
            A->OdmCombine == B->OdmCombine) ? 1 : 0;
}

void PhxDualPipeInit(PHX_EXT_PIPE *Pipe)
{
    if (Pipe == NULL) {
        return;
    }
    memset(Pipe, 0, sizeof(*Pipe));
    Pipe->State = PHX_EXT_STATE_IDLE;
}

static int phx_dual_validate_args(const PHX_DUAL_OPS *Ops,
                                  const PHX_ROUTE_CAPS *Caps,
                                  const PHX_EXT_PIPE *Pipe,
                                  const PHX_DUAL_BRINGUP_REQ *Req)
{
    if (Ops == NULL || Caps == NULL || Pipe == NULL || Req == NULL) {
        return PHX_DUAL_ERR_INVALID;
    }
    if (Ops->ReadSeg1 == NULL || Ops->WriteSeg1 == NULL ||
        Ops->ReadSeg2 == NULL || Ops->WriteSeg2 == NULL ||
        Ops->ReadSeg3 == NULL || Ops->WriteSeg3 == NULL ||
        Ops->SmuSetClocks == NULL || Ops->DmlCalcPipesRegs == NULL ||
        Ops->LinkEnable == NULL || Ops->LinkDisable == NULL) {
        return PHX_DUAL_ERR_INVALID;
    }
    if (Req->DchubRefclk.Khz < 10000u || Req->DchubRefclk.Khz > 100000u) {
        return PHX_DUAL_ERR_DML;
    }
    if (Req->TargetId == 0ul || Req->Width == 0u || Req->Height == 0u) {
        return PHX_DUAL_ERR_INVALID;
    }
    if (Req->StartBlanked == 0u) {
        if (Req->PitchBytes < (Req->Width * 4u) || (Req->PitchBytes & 0xFFu) != 0u ||
            Req->PrimaryAddr == 0ULL || (Req->PrimaryAddr & 0xFFFULL) != 0ULL) {
            return PHX_DUAL_ERR_INVALID;
        }
    } else if ((Req->PitchBytes != 0u &&
                (Req->PitchBytes < (Req->Width * 4u) || (Req->PitchBytes & 0xFFu) != 0u)) ||
               (Req->PrimaryAddr != 0ULL && (Req->PrimaryAddr & 0xFFFULL) != 0ULL)) {
        return PHX_DUAL_ERR_INVALID;
    }
    if (Req->Port.IsUsb4Dpia != 0u ||
        Req->Port.OtgIndex != PHX_DUAL_OTG1_IDX ||
        Req->Port.PhyId == 0u || Req->Port.PhyId >= BC250_PHX_DCN314_DIG_COUNT ||
        Req->Port.StreamEncIndex == 0u || Req->Port.StreamEncIndex >= BC250_PHX_DCN314_DIG_COUNT ||
        Req->Port.DigBeIndex == 0u || Req->Port.DigBeIndex >= BC250_PHX_DCN314_DIG_COUNT ||
        Req->Port.AuxEngine == 0u || Req->Port.AuxEngine >= BC250_PHX_DCN314_AUX_COUNT ||
        Req->Port.HpdEngine == 0u || Req->Port.HpdEngine >= BC250_PHX_DCN314_HPD_COUNT) {
        return PHX_DUAL_ERR_INVALID;
    }
    if (Req->Timing.PixelClockKhz == 0u || Req->Timing.HActive != Req->Width ||
        Req->Timing.VActive != Req->Height ||
        Req->Timing.HTotal <= Req->Timing.HActive || Req->Timing.VTotal <= Req->Timing.VActive) {
        return PHX_DUAL_ERR_INVALID;
    }
    return PHX_DUAL_OK;
}

static int phx_dual_apply_smu_clocks(const PHX_DUAL_OPS *Ops,
                                     uint32_t DispKhz,
                                     uint32_t DcfKhz,
                                     uint32_t DppKhz,
                                     uint32_t *OutActDisp,
                                     uint32_t *OutActDcf,
                                     uint32_t *OutActDpp)
{
    uint32_t actDisp = 0u, actDcf = 0u, actDpp = 0u;
    uint32_t reqDpp = (DppKhz < PHX_DUAL_MIN_DPPCLK_KHZ) ? PHX_DUAL_MIN_DPPCLK_KHZ : DppKhz;

    if (Ops->SmuSetClocks(Ops->Ctx, DispKhz, DcfKhz, reqDpp, &actDisp, &actDcf, &actDpp) != 0) {
        return PHX_DUAL_ERR_SMU;
    }
    if (!PhxDualSmuClockSatisfies(DispKhz, actDisp) ||
        !PhxDualSmuClockSatisfies(DcfKhz, actDcf) ||
        !PhxDualSmuClockSatisfies(reqDpp, actDpp)) {
        return PHX_DUAL_ERR_SMU;
    }
    if (OutActDisp != NULL) *OutActDisp = actDisp;
    if (OutActDcf != NULL) *OutActDcf = actDcf;
    if (OutActDpp != NULL) *OutActDpp = actDpp;
    return PHX_DUAL_OK;
}

static int phx_dual_power_on_domain1(const PHX_DUAL_OPS *Ops)
{
    uint32_t origIpReq = 0u;
    uint32_t pgCfg = 0u;
    uint32_t pgSt = 0u;
    uint32_t i;
    const uint32_t cfgReg = BC250_PHX_DCN314_DOMAIN0_PG_CONFIG +
                            PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_DOMAIN_PG_STRIDE;
    const uint32_t stReg = BC250_PHX_DCN314_DOMAIN0_PG_STATUS +
                           PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_DOMAIN_PG_STRIDE;

    if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_DC_IP_REQUEST_CNTL, &origIpReq) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_DC_IP_REQUEST_CNTL,
                       origIpReq | BC250_PHX_DCN314_DC_IP_REQUEST_EN_MASK) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    if (Ops->ReadSeg2(Ops->Ctx, cfgReg, &pgCfg) != 0) {
        (void)Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_DC_IP_REQUEST_CNTL, origIpReq);
        return PHX_DUAL_ERR_MMIO;
    }
    pgCfg = (pgCfg & ~BC250_PHX_DCN314_DOMAIN_PG_POWER_GATE_MASK) |
            BC250_PHX_DCN314_DOMAIN_PG_POWER_FORCEON_MASK;
    if (Ops->WriteSeg2(Ops->Ctx, cfgReg, pgCfg) != 0) {
        (void)Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_DC_IP_REQUEST_CNTL, origIpReq);
        return PHX_DUAL_ERR_MMIO;
    }
    for (i = 0u; i < PHX_DUAL_POLL_LIMIT; i++) {
        if (Ops->ReadSeg2(Ops->Ctx, stReg, &pgSt) != 0) {
            (void)Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_DC_IP_REQUEST_CNTL, origIpReq);
            return PHX_DUAL_ERR_MMIO;
        }
        if (((pgSt & BC250_PHX_DCN314_DOMAIN_PG_PGFSM_PWR_STATUS_MASK) >>
             BC250_PHX_DCN314_DOMAIN_PG_PGFSM_PWR_STATUS_SHIFT) == PHX_DUAL_PG_STATUS_ON) {
            (void)Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_DC_IP_REQUEST_CNTL, origIpReq);
            return PHX_DUAL_OK;
        }
        phx_dual_stall(Ops, PHX_DUAL_POLL_STEP_US);
    }
    (void)Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_DC_IP_REQUEST_CNTL, origIpReq);
    return PHX_DUAL_ERR_POWER_GATE;
}

static int phx_dual_write_compbuf(const PHX_DUAL_OPS *Ops, uint32_t TargetSegments)
{
    uint32_t compVal = 0u;
    uint32_t newComp;
    uint32_t i;

    if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL, &compVal) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    newComp = (compVal & ~BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_MASK) |
              (TargetSegments & BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_MASK);
    if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL, newComp) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    for (i = 0u; i < PHX_DUAL_POLL_LIMIT; i++) {
        if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL, &compVal) != 0) {
            return PHX_DUAL_ERR_MMIO;
        }
        if ((compVal & BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CONFIG_ERROR_MASK) != 0u) {
            return PHX_DUAL_ERR_CRB;
        }
        if (((compVal & BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_MASK) >>
             BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT) == TargetSegments) {
            return PHX_DUAL_OK;
        }
        phx_dual_stall(Ops, PHX_DUAL_POLL_STEP_US);
    }
    return PHX_DUAL_ERR_CRB;
}

static int phx_dual_program_crb_det1(const PHX_DUAL_OPS *Ops,
                                     const PHX_ROUTE_CAPS *Caps,
                                     PHX_EXT_PIPE *Pipe,
                                     uint32_t LiveDet0,
                                     uint32_t Det1New)
{
    uint32_t compVal = 0u;
    uint32_t detVal = 0u;
    uint32_t compCur;
    uint32_t maxComp;
    uint32_t i;

    if (Det1New == 0u || Det1New > PHX_ROUTE_MAX_PER_PIPE_DET ||
        (LiveDet0 + Det1New + PHX_ROUTE_MIN_COMPBUF_SEGMENTS) > Caps->TotalCrbSegments) {
        return PHX_DUAL_ERR_CRB;
    }
    maxComp = Caps->TotalCrbSegments - LiveDet0 - Det1New;
    if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL, &compVal) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    compCur = (compVal & BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_MASK) >>
              BC250_PHX_DCN314_DCHUBBUB_COMPBUF_SIZE_CURRENT_SHIFT;
    Pipe->SavedCompbufSegments = compCur;
    Pipe->HasSavedCompbuf = 1u;

    if (compCur > maxComp) {
        int rc;
        Pipe->ActiveStageMask |= PHX_DUAL_STAGE_COMPBUF;
        rc = phx_dual_write_compbuf(Ops, maxComp);
        if (rc != PHX_DUAL_OK) {
            return rc;
        }
    }
    if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL,
                       Det1New & BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_MASK) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    Pipe->ActiveStageMask |= PHX_DUAL_STAGE_DET1;
    for (i = 0u; i < PHX_DUAL_POLL_LIMIT; i++) {
        if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL, &detVal) != 0) {
            return PHX_DUAL_ERR_MMIO;
        }
        if (((detVal & BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_MASK) >>
             BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_SHIFT) == Det1New) {
            break;
        }
        phx_dual_stall(Ops, PHX_DUAL_POLL_STEP_US);
    }
    if (i >= PHX_DUAL_POLL_LIMIT) {
        return PHX_DUAL_ERR_CRB;
    }
    if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL, &compVal) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    if ((compVal & BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CONFIG_ERROR_MASK) != 0u) {
        return PHX_DUAL_ERR_CRB;
    }
    return PHX_DUAL_OK;
}

static int phx_dual_program_dccg_pipe1(const PHX_DUAL_OPS *Ops,
                                       uint32_t Pipe1DppclkKhz,
                                       uint32_t RefDppclkKhz)
{
    uint32_t dtoCtrl = 0u;
    const uint32_t dtoParam = PhxDualEncodeDppDto(Pipe1DppclkKhz, RefDppclkKhz);

    /* OTG1_PIXEL_RATE_CNTL / DP_DTO1 / OTG_PIXEL_RATE_DIV belong to PhxExtLinkEnable
     * (dcn31_program_pix_clk). Here we only program Pipe 1's DPPCLK1 DTO. */
    if (Ops->WriteSeg1(Ops->Ctx, BC250_PHX_DCN314_DPPCLK0_DTO_PARAM + PHX_DUAL_PIPE1_IDX,
                       dtoParam) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    if (Ops->ReadSeg1(Ops->Ctx, BC250_PHX_DCN314_DPPCLK_DTO_CTRL, &dtoCtrl) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    dtoCtrl |= (BC250_PHX_DCN314_DPPCLK1_DTO_ENABLE_MASK |
                BC250_PHX_DCN314_DPPCLK1_DTO_DB_EN_MASK);
    if (Ops->WriteSeg1(Ops->Ctx, BC250_PHX_DCN314_DPPCLK_DTO_CTRL, dtoCtrl) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    return PHX_DUAL_OK;
}

static void phx_dual_copy_dml_rq_dlg(const NagiPhxDmlRqDlgTtu *Src,
                                     BC250_PHX_DCN314_RQ_DLG_TTU_IN *Dst)
{
    memset(Dst, 0, sizeof(*Dst));
#define PHX_DUAL_DML_COPY(Member, Field) Dst->Field = Src->Member;
    BC250_PHX_DCN314_DML_RQ_DLG_FIELDS(PHX_DUAL_DML_COPY)
#undef PHX_DUAL_DML_COPY
}

static int phx_dual_write_hubp1_rq_dlg(const PHX_DUAL_OPS *Ops,
                                       const BC250_PHX_DCN314_RQ_DLG_TTU_REGS *Regs)
{
    const uint32_t hOff = PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_HUBP_STRIDE;
    const struct { uint32_t reg; uint32_t val; } writes[] = {
        { BC250_PHX_DCN314_HUBP0_HUBPREQ_DEBUG_DB, BC250_PHX_DCN314_HUBPREQ_DEBUG_DB_DISABLE_DV },
        { BC250_PHX_DCN314_HUBPRET0_HUBPRET_CONTROL, Regs->HubpretPlane1BaseField },
        { BC250_PHX_DCN314_HUBPREQ0_DCN_EXPANSION_MODE, Regs->ExpansionMode },
        { BC250_PHX_DCN314_HUBP0_DCHUBP_REQ_SIZE_CONFIG, Regs->ReqSizeConfig },
        { BC250_PHX_DCN314_HUBP0_DCHUBP_REQ_SIZE_CONFIG_C, Regs->ReqSizeConfigC },
        { BC250_PHX_DCN314_HUBPREQ0_BLANK_OFFSET_0, Regs->BlankOffset0 },
        { BC250_PHX_DCN314_HUBPREQ0_BLANK_OFFSET_1, Regs->BlankOffset1 },
        { BC250_PHX_DCN314_HUBPREQ0_DST_DIMENSIONS, Regs->DstDimensions },
        { BC250_PHX_DCN314_HUBPREQ0_DST_AFTER_SCALER, Regs->DstAfterScaler },
        { BC250_PHX_DCN314_HUBPREQ0_REF_FREQ_TO_PIX_FREQ, Regs->RefFreqToPixFreq },
        { BC250_PHX_DCN314_HUBPREQ0_PREFETCH_SETTINGS, Regs->PrefetchSettings },
        { BC250_PHX_DCN314_HUBPREQ0_PREFETCH_SETTINGS_C, Regs->PrefetchSettingsC },
        { BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_0, Regs->VblankParams0 },
        { BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_1, Regs->VblankParams1 },
        { BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_2, Regs->VblankParams2 },
        { BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_3, Regs->VblankParams3 },
        { BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_4, Regs->VblankParams4 },
        { BC250_PHX_DCN314_HUBPREQ0_FLIP_PARAMETERS_0, Regs->FlipParams0 },
        { BC250_PHX_DCN314_HUBPREQ0_FLIP_PARAMETERS_1, Regs->FlipParams1 },
        { BC250_PHX_DCN314_HUBPREQ0_FLIP_PARAMETERS_2, Regs->FlipParams2 },
        { BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_0, Regs->NomParams0 },
        { BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_1, Regs->NomParams1 },
        { BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_2, Regs->NomParams2 },
        { BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_3, Regs->NomParams3 },
        { BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_4, Regs->NomParams4 },
        { BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_5, Regs->NomParams5 },
        { BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_6, Regs->NomParams6 },
        { BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_7, Regs->NomParams7 },
        { BC250_PHX_DCN314_HUBPREQ0_PER_LINE_DELIVERY_PRE, Regs->PerLineDeliveryPre },
        { BC250_PHX_DCN314_HUBPREQ0_PER_LINE_DELIVERY, Regs->PerLineDelivery },
        { BC250_PHX_DCN314_HUBPREQ0_DCN_TTU_QOS_WM, Regs->TtuQosWm },
        { BC250_PHX_DCN314_HUBPREQ0_DCN_GLOBAL_TTU_CNTL, Regs->GlobalTtuCntl },
        { BC250_PHX_DCN314_HUBPREQ0_DCN_SURF0_TTU_CNTL0, Regs->Surf0TtuCntl0 },
        { BC250_PHX_DCN314_HUBPREQ0_DCN_SURF0_TTU_CNTL1, Regs->Surf0TtuCntl1 },
        { BC250_PHX_DCN314_HUBPREQ0_DCN_SURF1_TTU_CNTL0, Regs->Surf1TtuCntl0 },
        { BC250_PHX_DCN314_HUBPREQ0_DCN_SURF1_TTU_CNTL1, Regs->Surf1TtuCntl1 },
        { BC250_PHX_DCN314_HUBPREQ0_DCN_CUR0_TTU_CNTL0, Regs->Cur0TtuCntl0 },
        { BC250_PHX_DCN314_HUBPREQ0_DCN_CUR0_TTU_CNTL1, Regs->Cur0TtuCntl1 },
        { BC250_PHX_DCN314_HUBPREQ0_DCN_CUR1_TTU_CNTL1, Regs->Cur1TtuCntl1 },
        { BC250_PHX_DCN314_HUBPREQ0_DCN_DMDATA_VM_CNTL, Regs->DmdataVmRefcyc }
    };
    uint32_t i;

    for (i = 0u; i < (uint32_t)(sizeof(writes) / sizeof(writes[0])); i++) {
        if (Ops->WriteSeg2(Ops->Ctx, writes[i].reg + hOff, writes[i].val) != 0) {
            return PHX_DUAL_ERR_MMIO;
        }
    }
    return PHX_DUAL_OK;
}

static int phx_dual_program_hubp1_dpp1(const PHX_DUAL_OPS *Ops,
                                       PHX_EXT_PIPE *Pipe,
                                       const PHX_DUAL_BRINGUP_REQ *Req,
                                       const BC250_PHX_DCN314_RQ_DLG_TTU_REGS *RqRegs)
{
    const uint32_t hOff = PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_HUBP_STRIDE;
    const uint32_t dOff = PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_DPP_STRIDE;
    uint32_t addrCfg = 0u;
    uint32_t effPitch = (Req->PitchBytes != 0u) ? Req->PitchBytes : (((Req->Width * 4u) + 255u) & ~255u);
    uint32_t pitchPixels = effPitch / 4u;
    uint32_t vpDim = (Req->Width & BC250_PHX_DCN314_VIEWPORT_WIDTH_MASK) |
                     ((Req->Height & BC250_PHX_DCN314_VIEWPORT_HEIGHT_MASK) <<
                      BC250_PHX_DCN314_VIEWPORT_HEIGHT_SHIFT);
    uint32_t cntlBase = (PHX_DUAL_OTG1_IDX << BC250_PHX_DCN314_DCHUBP_CNTL_VTG_SEL_SHIFT) |
                        ((RqRegs != NULL && RqRegs->VreadyAtOrAfterVsync != 0u)
                             ? BC250_PHX_DCN314_DCHUBP_CNTL_VREADY_AFTER_VSYNC
                             : 0u);
    uint32_t cntlVal = cntlBase | (Req->StartBlanked ? BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN : 0u);

    /* Read-only geometry copy from HUBP0; all writes target HUBP1 / DPP1 only. */
    if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_DCSURF_ADDR_CONFIG, &addrCfg) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_HUBP_CLK_CNTL + hOff,
                       BC250_PHX_DCN314_HUBP_CLK_CNTL_CLOCK_ENABLE_MASK) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_DPP_TOP0_DPP_CONTROL + dOff,
                       BC250_PHX_DCN314_DPP_CONTROL_CLOCK_ENABLE_MASK) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    if (RqRegs != NULL) {
        int rqRc = phx_dual_write_hubp1_rq_dlg(Ops, RqRegs);
        if (rqRc != PHX_DUAL_OK) {
            return rqRc;
        }
    }
    if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_DCSURF_SURFACE_CONFIG + hOff,
                       BC250_PHX_DCN314_PIXEL_FMT_ARGB8888) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_DCSURF_ADDR_CONFIG + hOff, addrCfg) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_DCSURF_TILING_CONFIG + hOff, 0u) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_SURFACE_PITCH + hOff,
                       (pitchPixels - 1u) & BC250_PHX_DCN314_SURFACE_PITCH_MASK) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_START + hOff, 0u) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_DIMENSION + hOff, vpDim) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_SURFACE_CONTROL + hOff, 0u) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR_HI + hOff,
                       (uint32_t)((Req->PrimaryAddr >> 32) & BC250_PHX_DCN314_PRI_ADDR_HIGH_MASK)) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR + hOff,
                       (uint32_t)(Req->PrimaryAddr & ~0xFFULL)) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff, cntlVal) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_DSCL0_SCL_MODE + dOff,
                       BC250_PHX_DCN314_DSCL_MODE_DSCL_BYPASS) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_CM0_CM_CONTROL + dOff, 0u) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    Pipe->Hubp1CntlBase = cntlBase;
    Pipe->StartBlanked = Req->StartBlanked ? 1u : 0u;
    Pipe->ExplicitBlanked = 0u;
    return PHX_DUAL_OK;
}

static int phx_dual_program_mpc1_opp1(const PHX_DUAL_OPS *Ops)
{
    const uint32_t mOff = PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_MPCC_STRIDE;
    const uint32_t oppReg = BC250_PHX_DCN314_OPP_PIPE0_OPP_PIPE_CONTROL +
                            PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_OPP_STRIDE;
    const uint32_t odmReg = BC250_PHX_DCN314_ODM0_OPTC_DATA_SOURCE_SELECT +
                            PHX_DUAL_OTG1_IDX * BC250_PHX_DCN314_ODM_STRIDE;
    uint32_t mpcSt = 0u;
    uint32_t i;

    for (i = 0u; i < PHX_DUAL_POLL_LIMIT; i++) {
        if (Ops->ReadSeg3(Ops->Ctx, BC250_PHX_DCN314_MPCC0_STATUS + mOff, &mpcSt) != 0) {
            return PHX_DUAL_ERR_MMIO;
        }
        if ((mpcSt & BC250_PHX_DCN314_MPCC_STATUS_IDLE_MASK) != 0u) {
            break;
        }
        phx_dual_stall(Ops, PHX_DUAL_POLL_STEP_US);
    }
    if (i >= PHX_DUAL_POLL_LIMIT) {
        return PHX_DUAL_ERR_MPC;
    }
    if (Ops->WriteSeg3(Ops->Ctx, BC250_PHX_DCN314_MPCC0_BOT_SEL + mOff, PHX_DUAL_MPCC_NONE) != 0 ||
        Ops->WriteSeg3(Ops->Ctx, BC250_PHX_DCN314_MPCC0_TOP_SEL + mOff, PHX_DUAL_PIPE1_IDX) != 0 ||
        Ops->WriteSeg3(Ops->Ctx, BC250_PHX_DCN314_MPCC0_OPP_ID + mOff, PHX_DUAL_PIPE1_IDX) != 0 ||
        Ops->WriteSeg3(Ops->Ctx, BC250_PHX_DCN314_MPCC0_CONTROL + mOff, 1u) != 0 ||
        Ops->WriteSeg3(Ops->Ctx,
                       BC250_PHX_DCN314_MPC_OUT0_MUX +
                           PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_MPC_OUT_STRIDE,
                       PHX_DUAL_PIPE1_IDX) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, oppReg, BC250_PHX_DCN314_OPP_PIPE_CLOCK_EN_MASK) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, odmReg,
                       (PHX_DUAL_PIPE1_IDX << BC250_PHX_DCN314_ODM_SEG0_SRC_SEL_SHIFT) &
                           BC250_PHX_DCN314_ODM_SEG0_SRC_SEL_MASK) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    return PHX_DUAL_OK;
}

static int phx_dual_program_otg1(const PHX_DUAL_OPS *Ops,
                                 const PHX_EXT_LINK_TIMING *Timing,
                                 const NagiPhxDmlRqDlgTtu *OtgSync)
{
    const uint32_t oOff = PHX_DUAL_OTG1_IDX * BC250_PHX_DCN314_OTG_STRIDE;
    const uint32_t hBlankStart = Timing->HBlankEnd + Timing->HActive;
    const uint32_t vBlankStart = Timing->VBlankEnd + Timing->VActive;
    const uint32_t hBlankReg = (hBlankStart & BC250_PHX_DCN314_OTG_H_BLANK_START_MASK) |
                               ((Timing->HBlankEnd << BC250_PHX_DCN314_OTG_H_BLANK_END_SHIFT) &
                                BC250_PHX_DCN314_OTG_H_BLANK_END_MASK);
    const uint32_t vBlankReg = (vBlankStart & BC250_PHX_DCN314_OTG_V_BLANK_START_MASK) |
                               ((Timing->VBlankEnd << BC250_PHX_DCN314_OTG_V_BLANK_END_SHIFT) &
                                BC250_PHX_DCN314_OTG_V_BLANK_END_MASK);
    uint32_t ctrl = 0u;
    uint32_t i;

    if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK + oOff,
                       BC250_PHX_DCN314_OTG_MASTER_LOCK_MASK) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_H_TOTAL + oOff,
                       (Timing->HTotal - 1u) & BC250_PHX_DCN314_OTG_H_TOTAL_MASK) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_H_BLANK_START_END + oOff, hBlankReg) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_H_SYNC_A + oOff,
                       (Timing->HSyncWidth << BC250_PHX_DCN314_OTG_H_SYNC_A_END_SHIFT) &
                           BC250_PHX_DCN314_OTG_H_SYNC_A_END_MASK) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_H_SYNC_A_CNTL + oOff,
                       Timing->HSyncPolNeg & BC250_PHX_DCN314_OTG_H_SYNC_A_POL_MASK) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_V_TOTAL + oOff,
                       (Timing->VTotal - 1u) & BC250_PHX_DCN314_OTG_V_TOTAL_MASK) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_V_BLANK_START_END + oOff, vBlankReg) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_V_SYNC_A + oOff,
                       (Timing->VSyncWidth << BC250_PHX_DCN314_OTG_V_SYNC_A_END_SHIFT) &
                           BC250_PHX_DCN314_OTG_V_SYNC_A_END_MASK) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_V_SYNC_A_CNTL + oOff,
                       Timing->VSyncPolNeg & BC250_PHX_DCN314_OTG_V_SYNC_A_POL_MASK) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_GSL_CONTROL + oOff, 0u) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL2 + oOff, 0u) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    if (OtgSync != NULL && OtgSync->vstartup_start != 0u) {
        uint32_t vupReg = (OtgSync->vupdate_offset & BC250_PHX_DCN314_OTG_VUPDATE_OFFSET_MASK) |
                          ((OtgSync->vupdate_width << BC250_PHX_DCN314_OTG_VUPDATE_WIDTH_SHIFT) &
                           BC250_PHX_DCN314_OTG_VUPDATE_WIDTH_MASK);
        if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_VSTARTUP_PARAM + oOff,
                           OtgSync->vstartup_start & BC250_PHX_DCN314_OTG_VSTARTUP_START_MASK) != 0 ||
            Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_VUPDATE_PARAM + oOff, vupReg) != 0 ||
            Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_VREADY_PARAM + oOff,
                           OtgSync->vready_offset & BC250_PHX_DCN314_OTG_VREADY_OFFSET_MASK) != 0) {
            return PHX_DUAL_ERR_MMIO;
        }
    }
    if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK + oOff, 0u) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_CONTROL + oOff,
                       BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    for (i = 0u; i < PHX_DUAL_POLL_LIMIT; i++) {
        if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_CONTROL + oOff, &ctrl) != 0) {
            return PHX_DUAL_ERR_MMIO;
        }
        if ((ctrl & BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK) != 0u) {
            return PHX_DUAL_OK;
        }
        phx_dual_stall(Ops, PHX_DUAL_POLL_STEP_US);
    }
    return PHX_DUAL_ERR_OTG;
}

typedef struct _PHX_DUAL_PLAN_OUT PHX_DUAL_PLAN_OUT;

typedef struct _PHX_DUAL_OTG_CB_CTX {
    const PHX_DUAL_OPS *Ops;
    PHX_EXT_PIPE *Pipe;
    const PHX_DUAL_BRINGUP_REQ *Req;
    const PHX_DUAL_PLAN_OUT *PlanOut;
    int PipeRc;
} PHX_DUAL_OTG_CB_CTX;

/* Symmetric idempotent callback invoked by PhxExtLinkDisable and
 * PhxExtLinkEnable rollback while DP_DTO1 is still running.
 * Returns 0 with zero writes ONLY when both OTG_MASTER_EN == 0 and
 * OTG_CURRENT_MASTER_EN_STATE == 0. Otherwise clears OTG_MASTER_EN and waits
 * up to 50 ms via SleepUs until both bits read 0. */
static int phx_dual_on_otg_stop(void *Ctx)
{
    PHX_DUAL_OTG_CB_CTX *oc = (PHX_DUAL_OTG_CB_CTX *)Ctx;
    const uint32_t oOff = PHX_DUAL_OTG1_IDX * BC250_PHX_DCN314_OTG_STRIDE;
    const uint32_t activeMask = BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK |
                                BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK;
    uint32_t ctrl = 0u;
    uint32_t i;

    if (oc == NULL || oc->Ops == NULL || oc->Pipe == NULL ||
        oc->Ops->ReadSeg2 == NULL || oc->Ops->WriteSeg2 == NULL) {
        return PHX_DUAL_ERR_INVALID;
    }
    if (oc->Ops->ReadSeg2(oc->Ops->Ctx, BC250_PHX_DCN314_OTG0_CONTROL + oOff, &ctrl) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    if ((ctrl & activeMask) == 0u) {
        oc->Pipe->ActiveStageMask &= ~PHX_DUAL_STAGE_OTG1;
        return 0;
    }
    if (oc->Ops->WriteSeg2(oc->Ops->Ctx, BC250_PHX_DCN314_OTG0_CONTROL + oOff,
                           ctrl & ~BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    for (i = 0u; i <= PHX_DUAL_OTG_STOP_POLL_LIMIT; i++) {
        if (oc->Ops->ReadSeg2(oc->Ops->Ctx, BC250_PHX_DCN314_OTG0_CONTROL + oOff, &ctrl) != 0) {
            return PHX_DUAL_ERR_MMIO;
        }
        if ((ctrl & activeMask) == 0u) {
            oc->Pipe->ActiveStageMask &= ~PHX_DUAL_STAGE_OTG1;
            return 0;
        }
        if (i < PHX_DUAL_OTG_STOP_POLL_LIMIT) {
            phx_dual_sleep_us(oc->Ops, PHX_DUAL_OTG_STOP_STEP_US);
        }
    }
    return PHX_DUAL_ERR_OTG;
}

static int phx_dual_teardown_otg_mpc(const PHX_DUAL_OPS *Ops, PHX_EXT_PIPE *Pipe)
{
    const uint32_t oOff = PHX_DUAL_OTG1_IDX * BC250_PHX_DCN314_OTG_STRIDE;
    const uint32_t mOff = PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_MPCC_STRIDE;
    PHX_DUAL_OTG_CB_CTX stopCtx;
    int firstErr = PHX_DUAL_OK;
    int otgWasActive = ((Pipe->ActiveStageMask & PHX_DUAL_STAGE_OTG1) != 0u) ? 1 : 0;
    uint32_t val = 0u;

    memset(&stopCtx, 0, sizeof(stopCtx));
    stopCtx.Ops = Ops;
    stopCtx.Pipe = Pipe;

    if ((Pipe->ActiveStageMask & PHX_DUAL_STAGE_DP_STREAM) != 0u) {
        if (Ops->LinkDisable != NULL) {
            PHX_EXT_LINK_RESULT lres = Ops->LinkDisable(&Ops->LinkOps, &Pipe->Port,
                                                        phx_dual_on_otg_stop, &stopCtx);
            Pipe->LastLinkResult = lres;
            if (lres.Stage == PHX_EXT_STAGE_OTG_STOP_CB) {
                /* OTG1 did not stop and DP_DTO1 stayed ON; lock FAULT state. */
                Pipe->State = PHX_EXT_STATE_FAULT;
                Pipe->LastError = (uint32_t)(-PHX_DUAL_ERR_OTG);
                return PHX_DUAL_ERR_OTG;
            }
            if (lres.Status != PHX_EXT_LINK_OK) {
                firstErr = phx_dual_record_err(firstErr, PHX_DUAL_ERR_DP);
            }
        }
        Pipe->ActiveStageMask &= ~PHX_DUAL_STAGE_DP_STREAM;
    }
    if ((Pipe->ActiveStageMask & PHX_DUAL_STAGE_OTG1) != 0u) {
        int stopRc = phx_dual_on_otg_stop(&stopCtx);
        if (stopRc != 0) {
            Pipe->State = PHX_EXT_STATE_FAULT;
            Pipe->LastError = (uint32_t)(-PHX_DUAL_ERR_OTG);
            return PHX_DUAL_ERR_OTG;
        }
    }
    if (otgWasActive) {
        if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS + oOff, &val) == 0) {
            if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS + oOff,
                               Bc250PhxDcn314VsyncAckValue(val, 0)) != 0) {
                firstErr = phx_dual_record_err(firstErr, PHX_DUAL_ERR_MMIO);
            }
        } else {
            firstErr = phx_dual_record_err(firstErr, PHX_DUAL_ERR_MMIO);
        }
    }
    if ((Pipe->ActiveStageMask & PHX_DUAL_STAGE_MPC1) != 0u) {
        if (Ops->WriteSeg3(Ops->Ctx,
                           BC250_PHX_DCN314_MPC_OUT0_MUX +
                               PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_MPC_OUT_STRIDE,
                           PHX_DUAL_MPCC_NONE) != 0 ||
            Ops->WriteSeg3(Ops->Ctx, BC250_PHX_DCN314_MPCC0_TOP_SEL + mOff, PHX_DUAL_MPCC_NONE) != 0 ||
            Ops->WriteSeg3(Ops->Ctx, BC250_PHX_DCN314_MPCC0_BOT_SEL + mOff, PHX_DUAL_MPCC_NONE) != 0 ||
            Ops->WriteSeg3(Ops->Ctx, BC250_PHX_DCN314_MPCC0_OPP_ID + mOff, PHX_DUAL_MPCC_NONE) != 0 ||
            Ops->WriteSeg2(Ops->Ctx,
                           BC250_PHX_DCN314_OPP_PIPE0_OPP_PIPE_CONTROL +
                               PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_OPP_STRIDE,
                           0u) != 0) {
            firstErr = phx_dual_record_err(firstErr, PHX_DUAL_ERR_MMIO);
        }
        Pipe->ActiveStageMask &= ~PHX_DUAL_STAGE_MPC1;
    }
    return firstErr;
}

static int phx_dual_wait_det1_zero(const PHX_DUAL_OPS *Ops)
{
    uint32_t val = 0u;
    uint32_t i;

    for (i = 0u; i < PHX_DUAL_POLL_LIMIT; i++) {
        if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL, &val) != 0) {
            return PHX_DUAL_ERR_MMIO;
        }
        if (((val & BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_MASK) >>
             BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_SHIFT) == 0u) {
            return PHX_DUAL_OK;
        }
        phx_dual_stall(Ops, PHX_DUAL_POLL_STEP_US);
    }
    return PHX_DUAL_ERR_CRB;
}

static int phx_dual_teardown_det1_and_compbuf(const PHX_DUAL_OPS *Ops, PHX_EXT_PIPE *Pipe)
{
    int firstErr = PHX_DUAL_OK;
    int det1Cleared = 1;

    if ((Pipe->ActiveStageMask & PHX_DUAL_STAGE_DET1) != 0u) {
        det1Cleared = 0;
        if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL, 0u) != 0) {
            firstErr = phx_dual_record_err(firstErr, PHX_DUAL_ERR_MMIO);
        } else {
            int waitRc = phx_dual_wait_det1_zero(Ops);
            if (waitRc == PHX_DUAL_OK) {
                det1Cleared = 1;
            } else {
                firstErr = phx_dual_record_err(firstErr, waitRc);
            }
        }
        Pipe->ActiveStageMask &= ~PHX_DUAL_STAGE_DET1;
    }
    /* Restore COMPBUF strictly AFTER DET1_CURRENT == 0 (Linux dcn31_hubbub.c:140-152). */
    if ((Pipe->ActiveStageMask & PHX_DUAL_STAGE_COMPBUF) != 0u) {
        if (!det1Cleared || Pipe->HasSavedCompbuf == 0u) {
            firstErr = phx_dual_record_err(firstErr, PHX_DUAL_ERR_CRB);
        } else {
            int cbRc = phx_dual_write_compbuf(Ops, Pipe->SavedCompbufSegments);
            if (cbRc != PHX_DUAL_OK) {
                firstErr = phx_dual_record_err(firstErr, cbRc);
            }
        }
        Pipe->ActiveStageMask &= ~PHX_DUAL_STAGE_COMPBUF;
    }
    return firstErr;
}

static int phx_dual_teardown_smu_restore(const PHX_DUAL_OPS *Ops, PHX_EXT_PIPE *Pipe)
{
    uint32_t actDisp = 0u, actDcf = 0u, actDpp = 0u;
    int smuRc;

    if ((Pipe->ActiveStageMask & PHX_DUAL_STAGE_SMU_CLOCKS) == 0u) {
        return PHX_DUAL_OK;
    }
    Pipe->ActiveStageMask &= ~PHX_DUAL_STAGE_SMU_CLOCKS;
    if (Ops->SmuSetClocks == NULL || Pipe->HasBaselineClocks == 0u) {
        return PHX_DUAL_ERR_SMU;
    }
    smuRc = phx_dual_apply_smu_clocks(Ops,
                                      Pipe->BaselineDispclkKhz,
                                      Pipe->BaselineDcfclkKhz,
                                      Pipe->BaselineDppclkKhz,
                                      &actDisp, &actDcf, &actDpp);
    if (smuRc != PHX_DUAL_OK) {
        return smuRc;
    }
    Pipe->DispclkKhz = actDisp;
    Pipe->DcfclkKhz = actDcf;
    Pipe->DppclkKhz = actDpp;
    return PHX_DUAL_OK;
}

static int phx_dual_teardown_hubp_crb_smu(const PHX_DUAL_OPS *Ops, PHX_EXT_PIPE *Pipe)
{
    int firstErr = PHX_DUAL_OK;
    uint32_t val = 0u;

    if ((Pipe->ActiveStageMask & PHX_DUAL_STAGE_HUBP1) != 0u) {
        const uint32_t hOff = PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_HUBP_STRIDE;
        const uint32_t dOff = PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_DPP_STRIDE;
        if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff,
                           BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0 ||
            Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_DPP_TOP0_DPP_CONTROL + dOff, 0u) != 0 ||
            Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_HUBP_CLK_CNTL + hOff, 0u) != 0) {
            firstErr = phx_dual_record_err(firstErr, PHX_DUAL_ERR_MMIO);
        }
        Pipe->ActiveStageMask &= ~PHX_DUAL_STAGE_HUBP1;
    }
    if ((Pipe->ActiveStageMask & PHX_DUAL_STAGE_DCCG1) != 0u) {
        if (Ops->ReadSeg1(Ops->Ctx, BC250_PHX_DCN314_DPPCLK_DTO_CTRL, &val) != 0) {
            firstErr = phx_dual_record_err(firstErr, PHX_DUAL_ERR_MMIO);
        } else {
            val &= ~(BC250_PHX_DCN314_DPPCLK1_DTO_ENABLE_MASK |
                     BC250_PHX_DCN314_DPPCLK1_DTO_DB_EN_MASK);
            if (Ops->WriteSeg1(Ops->Ctx, BC250_PHX_DCN314_DPPCLK_DTO_CTRL, val) != 0) {
                firstErr = phx_dual_record_err(firstErr, PHX_DUAL_ERR_MMIO);
            }
        }
        Pipe->ActiveStageMask &= ~PHX_DUAL_STAGE_DCCG1;
    }
    firstErr = phx_dual_record_err(firstErr, phx_dual_teardown_det1_and_compbuf(Ops, Pipe));
    if ((Pipe->ActiveStageMask & PHX_DUAL_STAGE_DOMAIN1) != 0u) {
        /* Keep DOMAIN1 un-gated per Linux v7.3 dcn314_resource.c:2088-2089
         * (disable_dpp_power_gate = true; disable_hubp_power_gate = true;). */
        Pipe->ActiveStageMask &= ~PHX_DUAL_STAGE_DOMAIN1;
    }
    return phx_dual_record_err(firstErr, phx_dual_teardown_smu_restore(Ops, Pipe));
}

int PhxDualTeardownPipe1(const PHX_DUAL_OPS *Ops, PHX_EXT_PIPE *Pipe)
{
    int firstErr = PHX_DUAL_OK;

    if (Ops == NULL || Pipe == NULL) {
        return PHX_DUAL_ERR_INVALID;
    }
    if (Pipe->State == PHX_EXT_STATE_FAULT) {
        Pipe->LastError = (uint32_t)(-PHX_DUAL_ERR_OTG);
        return PHX_DUAL_ERR_OTG;
    }
    firstErr = phx_dual_record_err(firstErr, phx_dual_teardown_otg_mpc(Ops, Pipe));
    if (Pipe->State == PHX_EXT_STATE_FAULT) {
        /* Keep DOMAIN1/DET1/COMPBUF/SMU untouched while OTG1 state is uncertain. */
        Pipe->LastError = (uint32_t)(-firstErr);
        return firstErr;
    }
    firstErr = phx_dual_record_err(firstErr, phx_dual_teardown_hubp_crb_smu(Ops, Pipe));
    if ((Pipe->ActiveStageMask & PHX_DUAL_STAGE_ROUTE) != 0u) {
        if (!PhxRouteRemoveTarget(&Pipe->Routes, Pipe->TargetId, NULL)) {
            firstErr = phx_dual_record_err(firstErr, PHX_DUAL_ERR_ROUTE);
        }
        Pipe->ActiveStageMask &= ~PHX_DUAL_STAGE_ROUTE;
    }
    Pipe->CurrentAddr = 0ULL;
    Pipe->CurrentPitchBytes = 0u;
    Pipe->Det1Segments = 0u;
    Pipe->Pipe1DppclkKhz = 0u;
    Pipe->StartBlanked = 0u;
    Pipe->ExplicitBlanked = 0u;
    Pipe->Pipe1Draining = 0u;
    Pipe->Hubp1CntlBase = 0u;
    if (firstErr != PHX_DUAL_OK) {
        Pipe->LastError = (uint32_t)(-firstErr);
        Pipe->State = PHX_EXT_STATE_FAULT;
    } else if (Pipe->State == PHX_EXT_STATE_ACTIVE) {
        Pipe->State = PHX_EXT_STATE_CONNECTED;
    }
    return firstErr;
}

struct _PHX_DUAL_PLAN_OUT {
    uint32_t LiveDet0;
    uint32_t BaseDispclkKhz;
    uint32_t BaseDcfclkKhz;
    uint32_t BaseDppclkKhz;
    PHX_ROUTE_ADD_PLAN Plan;
    NagiPhxDmlPipesOut Dml;
    NagiPhxDmlRqDlgTtu PipeRegs[NAGI_PHX_DML_MAX_PIPES];
    BC250_PHX_DCN314_RQ_DLG_TTU_REGS Pipe0Enc;
    BC250_PHX_DCN314_RQ_DLG_TTU_REGS Pipe1Enc;
    PHX_DUAL_COMPAT_DIAG CompatDiag;
};

const char *PhxDualCompatReasonName(uint32_t Reason)
{
    switch (Reason) {
    case PHX_DUAL_COMPAT_OK: return "ok";
    case PHX_DUAL_COMPAT_DET0_OR_UNBOUNDED: return "det0_unbounded";
    case PHX_DUAL_COMPAT_HUBP0_CNTL: return "hubp0_cntl";
    case PHX_DUAL_COMPAT_REQ_SIZE: return "req_size";
    case PHX_DUAL_COMPAT_VSTARTUP: return "vstartup";
    case PHX_DUAL_COMPAT_REF_TO_PIX: return "ref_to_pix";
    case PHX_DUAL_COMPAT_GLOBAL_TTU_VBLANK: return "global_ttu";
    case PHX_DUAL_COMPAT_SURF0_TTU_DELIV: return "surf0_ttu";
    case PHX_DUAL_COMPAT_WM_INVALID: return "wm_invalid";
    case PHX_DUAL_COMPAT_DPPCLK0_DTO_PARAM: return "dppclk0_dto_param";
    case PHX_DUAL_COMPAT_DPPCLK0_DTO_UNDERCLOCK: return "dppclk0_dto_underclock";
    default: return "unknown";
    }
}

static void phx_dual_capture_gop_snapshot(const PHX_DUAL_OPS *Ops,
                                          const PHX_DUAL_PLAN_OUT *PlanOut,
                                          PHX_DUAL_COMPAT_DIAG *Diag)
{
    uint32_t vstartup = 0u, wmSelReg = 0u, dtoCtrl = 0u, dto0 = 0u;
    uint32_t urgWm = 0u, dramWm = 0u, wmSet;

    if (Ops == NULL || Diag == NULL) {
        return;
    }
    if (PlanOut != NULL) {
        Diag->VstartupReq = PlanOut->PipeRegs[0].vstartup_start &
                            BC250_PHX_DCN314_OTG_VSTARTUP_START_MASK;
        Diag->BaseDppclkKhz = PlanOut->BaseDppclkKhz;
        Diag->Pipe0DppclkKhz = PlanOut->Dml.pipe_dppclk_khz[0];
    }
    if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_VSTARTUP_PARAM, &vstartup) == 0) {
        Diag->VstartupRaw = vstartup;
        Diag->VstartupLive = vstartup & BC250_PHX_DCN314_OTG_VSTARTUP_START_MASK;
    }
    if (Ops->ReadSeg1(Ops->Ctx, BC250_PHX_DCN314_DPPCLK_DTO_CTRL, &dtoCtrl) == 0) {
        Diag->DtoCtrl = dtoCtrl;
    }
    if (Ops->ReadSeg1(Ops->Ctx, BC250_PHX_DCN314_DPPCLK0_DTO_PARAM, &dto0) == 0) {
        Diag->Dto0Param = dto0;
    }
    if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_DCHUBBUB_ARB_WATERMARK_CHANGE_CNTL, &wmSelReg) == 0) {
        wmSet = wmSelReg & PHX_DUAL_ARB_WM_SELECT_MASK;
        Diag->WmSel = wmSet;
        if (Ops->ReadSeg2(Ops->Ctx,
                          BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_A +
                              wmSet * BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_STRIDE,
                          &urgWm) == 0) {
            Diag->UrgWm = urgWm;
        }
        if (Ops->ReadSeg2(Ops->Ctx,
                          BC250_PHX_DCN314_DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_A +
                              wmSet * BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_STRIDE,
                          &dramWm) == 0) {
            Diag->DramWm = dramWm;
        }
    }
}

static int phx_dual_fail_compat(const PHX_DUAL_OPS *Ops,
                                PHX_DUAL_PLAN_OUT *PlanOut,
                                uint32_t Reason,
                                uint32_t LiveVal,
                                uint32_t ReqVal)
{
    phx_dual_capture_gop_snapshot(Ops, PlanOut, &PlanOut->CompatDiag);
    PlanOut->CompatDiag.Reason = Reason;
    PlanOut->CompatDiag.LiveVal = LiveVal;
    PlanOut->CompatDiag.ReqVal = ReqVal;
    return PHX_DUAL_ERR_PANEL_INCOMPAT;
}

static int phx_dual_verify_pipe0_wm_dto(const PHX_DUAL_OPS *Ops,
                                        PHX_DUAL_PLAN_OUT *PlanOut,
                                        uint32_t WmSelReg,
                                        uint32_t DtoCtrl)
{
    uint32_t urgWm = 0u;
    uint32_t dramWm = 0u;
    uint32_t wmSet = WmSelReg & PHX_DUAL_ARB_WM_SELECT_MASK;

    if (Ops->ReadSeg2(Ops->Ctx,
                      BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_A +
                          wmSet * BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_STRIDE,
                      &urgWm) != 0 ||
        Ops->ReadSeg2(Ops->Ctx,
                      BC250_PHX_DCN314_DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_A +
                          wmSet * BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_STRIDE,
                      &dramWm) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    if ((urgWm & BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_MASK) == 0u ||
        dramWm == 0xFFFFFFFFu) {
        uint32_t liveWm = (dramWm == 0xFFFFFFFFu)
                              ? dramWm
                              : (urgWm & BC250_PHX_DCN314_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_MASK);
        uint32_t reqWm = (dramWm == 0xFFFFFFFFu) ? 0u : 1u;
        return phx_dual_fail_compat(Ops, PlanOut, PHX_DUAL_COMPAT_WM_INVALID, liveWm, reqWm);
    }
    /* If Pipe 0 uses DPPCLK0_DTO, ensure lowering global DPPCLK back to single-panel
     * baseline on teardown cannot underclock Pipe 0 without modifying Pipe 0 DTO. */
    if ((DtoCtrl & PHX_DUAL_DPPCLK0_DTO_ENABLE_MASK) != 0u) {
        uint32_t dto0 = 0u;
        uint32_t phase, mod;
        if (Ops->ReadSeg1(Ops->Ctx, BC250_PHX_DCN314_DPPCLK0_DTO_PARAM, &dto0) != 0) {
            return PHX_DUAL_ERR_MMIO;
        }
        phase = dto0 & BC250_PHX_DCN314_DPPCLK_DTO_PHASE_MASK;
        mod = (dto0 & BC250_PHX_DCN314_DPPCLK_DTO_MODULO_MASK) >>
              BC250_PHX_DCN314_DPPCLK_DTO_MODULO_SHIFT;
        if (phase == 0u || mod == 0u || phase > mod) {
            return phx_dual_fail_compat(Ops, PlanOut, PHX_DUAL_COMPAT_DPPCLK0_DTO_PARAM,
                                        dto0, (mod << 16u) | mod);
        }
        if (((uint64_t)PlanOut->BaseDppclkKhz * (uint64_t)phase * 102ULL) <
            ((uint64_t)PlanOut->Dml.pipe_dppclk_khz[0] * (uint64_t)mod * 100ULL)) {
            uint32_t restoredKhz =
                (uint32_t)(((uint64_t)PlanOut->BaseDppclkKhz * (uint64_t)phase) / (uint64_t)mod);
            return phx_dual_fail_compat(Ops, PlanOut, PHX_DUAL_COMPAT_DPPCLK0_DTO_UNDERCLOCK,
                                        restoredKhz, PlanOut->Dml.pipe_dppclk_khz[0]);
        }
    }
    return PHX_DUAL_OK;
}

static int phx_dual_verify_pipe0_timing_ttu(const PHX_DUAL_OPS *Ops,
                                            PHX_DUAL_PLAN_OUT *PlanOut,
                                            uint32_t ReqCfg,
                                            uint32_t Vstartup,
                                            uint32_t RefToPix,
                                            uint32_t GlobTtu,
                                            uint32_t Surf0Ttu0)
{
    const uint32_t reqMask = BC250_PHX_DCN314_REQ_SWATH_HEIGHT_MASK |
                             BC250_PHX_DCN314_REQ_CHUNK_SIZE_MASK |
                             BC250_PHX_DCN314_REQ_MIN_CHUNK_SIZE_MASK;
    uint32_t liveVstart, reqVstart, liveRef, reqRef, diff, tol, liveDeliv, reqDeliv;

    if ((ReqCfg & reqMask) != (PlanOut->Pipe0Enc.ReqSizeConfig & reqMask)) {
        return phx_dual_fail_compat(Ops, PlanOut, PHX_DUAL_COMPAT_REQ_SIZE,
                                    ReqCfg & reqMask, PlanOut->Pipe0Enc.ReqSizeConfig & reqMask);
    }
    liveVstart = Vstartup & BC250_PHX_DCN314_OTG_VSTARTUP_START_MASK;
    reqVstart = PlanOut->PipeRegs[0].vstartup_start & BC250_PHX_DCN314_OTG_VSTARTUP_START_MASK;
    if (liveVstart < reqVstart) {
        return phx_dual_fail_compat(Ops, PlanOut, PHX_DUAL_COMPAT_VSTARTUP, liveVstart, reqVstart);
    }
    liveRef = RefToPix & BC250_PHX_DCN314_REF_FREQ_TO_PIX_FREQ_MASK;
    reqRef = PlanOut->Pipe0Enc.RefFreqToPixFreq & BC250_PHX_DCN314_REF_FREQ_TO_PIX_FREQ_MASK;
    diff = (liveRef >= reqRef) ? (liveRef - reqRef) : (reqRef - liveRef);
    tol = (reqRef / 20u) + 1u; /* +-5% clock/rounding margin */
    if (liveRef == 0u || reqRef == 0u || diff > tol) {
        return phx_dual_fail_compat(Ops, PlanOut, PHX_DUAL_COMPAT_REF_TO_PIX, liveRef, reqRef);
    }
    if ((GlobTtu & BC250_PHX_DCN314_GLOBAL_TTU_MIN_VBLANK_MASK) == 0u) {
        return phx_dual_fail_compat(Ops, PlanOut, PHX_DUAL_COMPAT_GLOBAL_TTU_VBLANK,
                                    GlobTtu,
                                    PlanOut->Pipe0Enc.GlobalTtuCntl &
                                        BC250_PHX_DCN314_GLOBAL_TTU_MIN_VBLANK_MASK);
    }
    liveDeliv = Surf0Ttu0 & BC250_PHX_DCN314_TTU_REFCYC_DELIVERY_MASK;
    reqDeliv = PlanOut->Pipe0Enc.Surf0TtuCntl0 & BC250_PHX_DCN314_TTU_REFCYC_DELIVERY_MASK;
    /* Smaller REFCYC_PER_REQ_DELIVERY = stricter urgency; reject looser live TTU. */
    if (liveDeliv == 0u || reqDeliv == 0u || liveDeliv > (reqDeliv + (reqDeliv / 20u) + 1u)) {
        return phx_dual_fail_compat(Ops, PlanOut, PHX_DUAL_COMPAT_SURF0_TTU_DELIV,
                                    liveDeliv, reqDeliv);
    }
    return PHX_DUAL_OK;
}

/* Read-only compatibility check proving retained Pipe 0 (eDP) live registers,
 * shared watermark state, and DPPCLK0_DTO satisfy the 2-pipe DML result and
 * 1-pipe restore baseline BEFORE writing any hardware register. */
static int phx_dual_verify_pipe0_compat(const PHX_DUAL_OPS *Ops,
                                        PHX_DUAL_PLAN_OUT *PlanOut)
{
    uint32_t hubp0Cntl = 0u;
    uint32_t reqCfg = 0u;
    uint32_t refToPix = 0u;
    uint32_t globTtu = 0u;
    uint32_t surf0Ttu0 = 0u;
    uint32_t vstartup = 0u;
    uint32_t wmSelReg = 0u;
    uint32_t dtoCtrl = 0u;
    int rc;

    memset(&PlanOut->CompatDiag, 0, sizeof(PlanOut->CompatDiag));
    if (PlanOut->Dml.unbounded_req_mode != 0u ||
        PlanOut->Dml.det_size_kb[0] != PlanOut->LiveDet0 * NAGI_PHX_DML_DET_SEG_KB) {
        uint32_t liveVal = (PlanOut->Dml.unbounded_req_mode != 0u)
                               ? PlanOut->Dml.unbounded_req_mode
                               : PlanOut->Dml.det_size_kb[0];
        uint32_t reqVal = (PlanOut->Dml.unbounded_req_mode != 0u)
                              ? 0u
                              : (PlanOut->LiveDet0 * NAGI_PHX_DML_DET_SEG_KB);
        return phx_dual_fail_compat(Ops, PlanOut, PHX_DUAL_COMPAT_DET0_OR_UNBOUNDED,
                                    liveVal, reqVal);
    }
    if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &hubp0Cntl) != 0 ||
        Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_DCHUBP_REQ_SIZE_CONFIG, &reqCfg) != 0 ||
        Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_REF_FREQ_TO_PIX_FREQ, &refToPix) != 0 ||
        Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_DCN_GLOBAL_TTU_CNTL, &globTtu) != 0 ||
        Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_DCN_SURF0_TTU_CNTL0, &surf0Ttu0) != 0 ||
        Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_VSTARTUP_PARAM, &vstartup) != 0 ||
        Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_DCHUBBUB_ARB_WATERMARK_CHANGE_CNTL, &wmSelReg) != 0 ||
        Ops->ReadSeg1(Ops->Ctx, BC250_PHX_DCN314_DPPCLK_DTO_CTRL, &dtoCtrl) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    if ((hubp0Cntl & BC250_PHX_DCN314_DCHUBP_CNTL_UNBOUNDED_REQ_MODE) != 0u) {
        return PHX_DUAL_ERR_UNBOUNDED;
    }
    if ((hubp0Cntl & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u ||
        (hubp0Cntl & BC250_PHX_DCN314_DCHUBP_CNTL_SEG_ALLOC_ERR_STATUS) != 0u ||
        ((hubp0Cntl & BC250_PHX_DCN314_DCHUBP_CNTL_VTG_SEL_MASK) >>
         BC250_PHX_DCN314_DCHUBP_CNTL_VTG_SEL_SHIFT) != 0u ||
        (((hubp0Cntl & BC250_PHX_DCN314_DCHUBP_CNTL_VREADY_AFTER_VSYNC) != 0u) ? 1u : 0u) !=
            PlanOut->Pipe0Enc.VreadyAtOrAfterVsync) {
        return phx_dual_fail_compat(Ops, PlanOut, PHX_DUAL_COMPAT_HUBP0_CNTL,
                                    hubp0Cntl, PlanOut->Pipe0Enc.VreadyAtOrAfterVsync);
    }
    rc = phx_dual_verify_pipe0_timing_ttu(Ops, PlanOut, reqCfg, vstartup, refToPix,
                                          globTtu, surf0Ttu0);
    if (rc != PHX_DUAL_OK) {
        return rc;
    }
    return phx_dual_verify_pipe0_wm_dto(Ops, PlanOut, wmSelReg, dtoCtrl);
}

int PhxDualProbePipe0Compat(const PHX_DUAL_OPS *Ops,
                            PHX_DCHUB_REFCLK_KHZ DchubRefclk,
                            const NagiPhxDmlModeIn *PanelDml,
                            PHX_DUAL_COMPAT_DIAG *OutDiag)
{
    uint32_t hubp0Cntl = 0u, det0Reg = 0u, liveDet0;
    NagiPhxDmlPipesIn dmlIn;
    BC250_PHX_DCN314_RQ_DLG_TTU_IN encIn;
    PHX_DUAL_PLAN_OUT planOut;
    int rc;

    if (OutDiag != NULL) {
        memset(OutDiag, 0, sizeof(*OutDiag));
    }
    if (Ops == NULL || PanelDml == NULL || OutDiag == NULL ||
        Ops->ReadSeg1 == NULL || Ops->ReadSeg2 == NULL || Ops->DmlCalcPipesRegs == NULL) {
        return PHX_DUAL_ERR_INVALID;
    }
    phx_dual_capture_gop_snapshot(Ops, NULL, OutDiag);
    if (DchubRefclk.Khz < 10000u || DchubRefclk.Khz > 100000u) {
        return PHX_DUAL_ERR_DML;
    }
    if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &hubp0Cntl) != 0 ||
        Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL, &det0Reg) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    if ((hubp0Cntl & BC250_PHX_DCN314_DCHUBP_CNTL_UNBOUNDED_REQ_MODE) != 0u) {
        return PHX_DUAL_ERR_UNBOUNDED;
    }
    liveDet0 = (det0Reg & BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_MASK) >>
               BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_SHIFT;
    if (liveDet0 == 0u || liveDet0 > PHX_ROUTE_MAX_PER_PIPE_DET) {
        return PHX_DUAL_ERR_CRB;
    }
    memset(&planOut, 0, sizeof(planOut));
    memset(&dmlIn, 0, sizeof(dmlIn));
    dmlIn.pipe_count = 1u;
    dmlIn.det_size_kb = liveDet0 * NAGI_PHX_DML_DET_SEG_KB;
    dmlIn.modes[0] = *PanelDml;
    if (Ops->DmlCalcPipesRegs(Ops->Ctx, &dmlIn, DchubRefclk, &planOut.Dml, planOut.PipeRegs) != 0 ||
        planOut.Dml.supported == 0u || planOut.Dml.dispclk_khz == 0u ||
        planOut.Dml.pipe_dppclk_khz[0] == 0u) {
        return PHX_DUAL_ERR_DML;
    }
    planOut.LiveDet0 = liveDet0;
    planOut.BaseDispclkKhz = planOut.Dml.dispclk_khz;
    planOut.BaseDcfclkKhz = planOut.Dml.dcfclk_khz;
    planOut.BaseDppclkKhz = PhxDualComputeSmuDppclkKhz(&planOut.Dml, 1u);
    phx_dual_copy_dml_rq_dlg(&planOut.PipeRegs[0], &encIn);
    if (!Bc250PhxDcn314EncodeRqDlgTtu(&encIn, &planOut.Pipe0Enc)) {
        return PHX_DUAL_ERR_DML;
    }
    rc = phx_dual_verify_pipe0_compat(Ops, &planOut);
    if (rc == PHX_DUAL_OK) {
        phx_dual_capture_gop_snapshot(Ops, &planOut, &planOut.CompatDiag);
    }
    *OutDiag = planOut.CompatDiag;
    return rc;
}

static int phx_dual_plan_and_dml(const PHX_DUAL_OPS *Ops,
                                 const PHX_ROUTE_CAPS *Caps,
                                 const PHX_EXT_PIPE *Pipe,
                                 const PHX_DUAL_BRINGUP_REQ *Req,
                                 PHX_DUAL_PLAN_OUT *Out)
{
    uint32_t hubp0Cntl = 0u;
    uint32_t det0Reg = 0u;
    uint32_t liveDet0;
    uint32_t effPitch = (Req->PitchBytes != 0u) ? Req->PitchBytes : (((Req->Width * 4u) + 255u) & ~255u);
    PHX_ROUTE_REQUEST routeReq;
    NagiPhxDmlPipesIn dmlIn;
    NagiPhxDmlPipesOut baseOut;
    NagiPhxDmlRqDlgTtu baseRegs[NAGI_PHX_DML_MAX_PIPES];
    BC250_PHX_DCN314_RQ_DLG_TTU_IN encIn;

    memset(Out, 0, sizeof(*Out));
    if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, &hubp0Cntl) != 0 ||
        Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL, &det0Reg) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    if ((hubp0Cntl & BC250_PHX_DCN314_DCHUBP_CNTL_UNBOUNDED_REQ_MODE) != 0u) {
        return PHX_DUAL_ERR_UNBOUNDED;
    }
    liveDet0 = (det0Reg & BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_MASK) >>
               BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_SHIFT;
    if (liveDet0 == 0u || liveDet0 > PHX_ROUTE_MAX_PER_PIPE_DET) {
        return PHX_DUAL_ERR_CRB;
    }

    memset(&routeReq, 0, sizeof(routeReq));
    routeReq.Desc.TargetId = Req->TargetId;
    routeReq.Desc.SourceId = Req->SourceId;
    routeReq.Desc.AllocSerial = Req->AllocSerial;
    routeReq.Desc.IsPanel = 0u;
    routeReq.Desc.DetSegments = liveDet0;
    routeReq.Desc.PixelClockKhz = Req->Timing.PixelClockKhz;
    routeReq.Desc.BandwidthKbps = (uint64_t)Req->Timing.PixelClockKhz * 4ULL;
    routeReq.Desc.DioOutputType = PHX_DIO_DIRECT;
    routeReq.Desc.LinkEncIndex = Req->Port.DigBeIndex;
    routeReq.Desc.StreamEncIndex = Req->Port.StreamEncIndex;
    routeReq.Desc.PhyId = Req->Port.PhyId;
    routeReq.Desc.AuxEngine = Req->Port.AuxEngine;
    routeReq.Desc.HpdEngine = Req->Port.HpdEngine;
    routeReq.PanelDetSegments = liveDet0;
    if (PhxRoutePlanAdd(Caps, &Pipe->Routes, &routeReq, &Out->Plan) != PHX_ROUTE_OK) {
        return PHX_DUAL_ERR_ROUTE;
    }

    /* 1. Compute 1-pipe single-panel baseline clocks (for deterministic restore). */
    memset(&dmlIn, 0, sizeof(dmlIn));
    dmlIn.pipe_count = 1u;
    dmlIn.det_size_kb = liveDet0 * NAGI_PHX_DML_DET_SEG_KB;
    dmlIn.modes[0] = Req->PanelDml;
    memset(&baseOut, 0, sizeof(baseOut));
    memset(baseRegs, 0, sizeof(baseRegs));
    if (Ops->DmlCalcPipesRegs(Ops->Ctx, &dmlIn, Req->DchubRefclk, &baseOut, baseRegs) != 0 ||
        baseOut.supported == 0u || baseOut.dispclk_khz == 0u) {
        return PHX_DUAL_ERR_DML;
    }
    Out->BaseDispclkKhz = baseOut.dispclk_khz;
    Out->BaseDcfclkKhz = baseOut.dcfclk_khz;
    Out->BaseDppclkKhz = PhxDualComputeSmuDppclkKhz(&baseOut, 1u);

    /* 2. Compute 2-pipe DML result for BOTH Pipe 0 and Pipe 1. */
    dmlIn.pipe_count = 2u;
    dmlIn.modes[1].h_active = Req->Timing.HActive;
    dmlIn.modes[1].v_active = Req->Timing.VActive;
    dmlIn.modes[1].h_total = Req->Timing.HTotal;
    dmlIn.modes[1].v_total = Req->Timing.VTotal;
    dmlIn.modes[1].h_blank_end = Req->Timing.HBlankEnd;
    dmlIn.modes[1].h_blank_start = Req->Timing.HBlankEnd + Req->Timing.HActive;
    dmlIn.modes[1].v_blank_end = Req->Timing.VBlankEnd;
    dmlIn.modes[1].v_blank_start = Req->Timing.VBlankEnd + Req->Timing.VActive;
    dmlIn.modes[1].h_sync_width = Req->Timing.HSyncWidth;
    dmlIn.modes[1].v_sync_width = Req->Timing.VSyncWidth;
    dmlIn.modes[1].pixel_clock_khz = Req->Timing.PixelClockKhz;
    dmlIn.modes[1].pitch_pixels = effPitch / 4u;
    dmlIn.modes[1].bpp = 32u;
    dmlIn.modes[1].rotation_deg = 0u;
    dmlIn.modes[1].dram_channels = Req->PanelDml.dram_channels;
    dmlIn.modes[1].dram_width_bits = Req->PanelDml.dram_width_bits;
    dmlIn.modes[1].output_type = NAGI_PHX_DML_OUT_DP;

    if (Ops->DmlCalcPipesRegs(Ops->Ctx, &dmlIn, Req->DchubRefclk, &Out->Dml, Out->PipeRegs) != 0 ||
        Out->Dml.supported == 0u || Out->Dml.dispclk_khz == 0u ||
        Out->Dml.pipe_dppclk_khz[0] == 0u || Out->Dml.pipe_dppclk_khz[1] == 0u) {
        return PHX_DUAL_ERR_DML;
    }
    phx_dual_copy_dml_rq_dlg(&Out->PipeRegs[0], &encIn);
    if (!Bc250PhxDcn314EncodeRqDlgTtu(&encIn, &Out->Pipe0Enc)) {
        return PHX_DUAL_ERR_DML;
    }
    phx_dual_copy_dml_rq_dlg(&Out->PipeRegs[1], &encIn);
    if (!Bc250PhxDcn314EncodeRqDlgTtu(&encIn, &Out->Pipe1Enc)) {
        return PHX_DUAL_ERR_DML;
    }
    Out->LiveDet0 = liveDet0;

    /* 3. Verify live Pipe 0 compatibility BEFORE any hardware write. */
    return phx_dual_verify_pipe0_compat(Ops, Out);
}

/* Invoked by PhxExtLinkEnable AFTER DP_DTO1 pixel clock, link training, and DP
 * stream attributes are ready, and BEFORE DP_VID_STREAM_ENABLE / DIG_FIFO. */
static int phx_dual_on_otg_ready(void *Ctx)
{
    PHX_DUAL_OTG_CB_CTX *oc = (PHX_DUAL_OTG_CB_CTX *)Ctx;
    int rc;

    /* Step 6: Configure HUBP1 + RQ/DLG/TTU + DPP1 bypass. */
    rc = phx_dual_program_hubp1_dpp1(oc->Ops, oc->Pipe, oc->Req, &oc->PlanOut->Pipe1Enc);
    if (rc != PHX_DUAL_OK) {
        oc->Pipe->FailedStep = 6u;
        oc->PipeRc = rc;
        return rc;
    }
    oc->Pipe->ActiveStageMask |= PHX_DUAL_STAGE_HUBP1;

    /* Step 7: Route MPC1 (Seg 3) -> OPP1 -> ODM1 (Seg 2). */
    rc = phx_dual_program_mpc1_opp1(oc->Ops);
    if (rc != PHX_DUAL_OK) {
        oc->Pipe->FailedStep = 7u;
        oc->PipeRc = rc;
        return rc;
    }
    oc->Pipe->ActiveStageMask |= PHX_DUAL_STAGE_MPC1;

    /* Step 8a: Program OTG1 timing + global sync and enable master on live DP_DTO1.
     * Mark PHX_DUAL_STAGE_OTG1 before writing MASTER_EN so a timed-out enable is
     * always cleaned up by phx_dual_on_otg_stop. */
    oc->Pipe->ActiveStageMask |= PHX_DUAL_STAGE_OTG1;
    rc = phx_dual_program_otg1(oc->Ops, &oc->Req->Timing, &oc->PlanOut->PipeRegs[1]);
    if (rc != PHX_DUAL_OK) {
        oc->Pipe->FailedStep = 8u;
        oc->PipeRc = rc;
        return rc;
    }
    oc->PipeRc = PHX_DUAL_OK;
    return 0;
}

static int phx_dual_run_hw_steps(const PHX_DUAL_OPS *Ops,
                                 const PHX_ROUTE_CAPS *Caps,
                                 PHX_EXT_PIPE *Pipe,
                                 const PHX_DUAL_BRINGUP_REQ *Req,
                                 const PHX_DUAL_PLAN_OUT *PlanOut)
{
    PHX_DUAL_OTG_CB_CTX otgCtx;
    PHX_EXT_LINK_RESULT lres;
    int rc;

    /* Step 2: Power on DOMAIN1 with POWER_FORCEON set. */
    rc = phx_dual_power_on_domain1(Ops);
    if (rc != PHX_DUAL_OK) { Pipe->FailedStep = 2u; return rc; }
    Pipe->ActiveStageMask |= PHX_DUAL_STAGE_DOMAIN1;

    /* Step 3: Save COMPBUF, shrink if required, allocate DET1 without writing DET0. */
    rc = phx_dual_program_crb_det1(Ops, Caps, Pipe, PlanOut->LiveDet0, PlanOut->LiveDet0);
    if (rc != PHX_DUAL_OK) { Pipe->FailedStep = 3u; return rc; }

    /* Step 4: Configure DCCG Pipe 1 DPPCLK1 DTO against actual global DPPCLK. */
    rc = phx_dual_program_dccg_pipe1(Ops, PlanOut->Dml.pipe_dppclk_khz[1], Pipe->DppclkKhz);
    if (rc != PHX_DUAL_OK) { Pipe->FailedStep = 4u; return rc; }
    Pipe->ActiveStageMask |= PHX_DUAL_STAGE_DCCG1;

    /* Optional Step 5a: Probe external sink through 4-call boundary if not pre-probed. */
    if (Req->SkipProbe == 0u) {
        if (Ops->LinkProbe == NULL) {
            Pipe->FailedStep = 5u;
            return PHX_DUAL_ERR_INVALID;
        }
        lres = Ops->LinkProbe(&Ops->LinkOps, &Req->Port, &Pipe->Sink, Req->ProbeEdidOut);
        Pipe->LastLinkResult = lres;
        if (lres.Status != PHX_EXT_LINK_OK) {
            Pipe->FailedStep = 5u;
            return PHX_DUAL_ERR_DP;
        }
        if (Pipe->Sink.EdidValid && Pipe->Sink.EdidBytes > 0u) {
            uint32_t copy = Pipe->Sink.EdidBytes;
            if (copy > (uint32_t)sizeof(Pipe->Edid)) copy = (uint32_t)sizeof(Pipe->Edid);
            memcpy(Pipe->Edid, Pipe->Sink.Edid, copy);
            Pipe->EdidBytes = copy;
        }
    } else {
        Pipe->Sink = Req->Sink;
    }

    /* Step 5b + 6-8: Enable link, DP_DTO1, train, stream attrs, callback(HUBP1/MPC1/OTG1),
     * then unblank DP stream + DIG FIFO through the 4-call boundary. */
    otgCtx.Ops = Ops;
    otgCtx.Pipe = Pipe;
    otgCtx.Req = Req;
    otgCtx.PlanOut = PlanOut;
    otgCtx.PipeRc = PHX_DUAL_OK;

    lres = Ops->LinkEnable(&Ops->LinkOps, &Req->Port, &Pipe->Sink, &Req->Timing,
                           phx_dual_on_otg_ready, phx_dual_on_otg_stop, &otgCtx, &Pipe->Link);
    Pipe->LastLinkResult = lres;
    if (lres.Status != PHX_EXT_LINK_OK) {
        if (lres.Stage == PHX_EXT_STAGE_OTG_STOP_CB) {
            /* OTG1 stop failed during LinkEnable rollback; DP_DTO1 stayed ON. */
            Pipe->FailedStep = 8u;
            Pipe->State = PHX_EXT_STATE_FAULT;
            return PHX_DUAL_ERR_OTG;
        }
        if (otgCtx.PipeRc != PHX_DUAL_OK) {
            return otgCtx.PipeRc;
        }
        Pipe->FailedStep = (lres.Stage >= PHX_EXT_STAGE_STREAM_UNBLANK) ? 8u : 5u;
        return PHX_DUAL_ERR_DP;
    }
    Pipe->ActiveStageMask |= PHX_DUAL_STAGE_DP_STREAM;

    if (!PhxRouteCommitAdd(&Pipe->Routes, &PlanOut->Plan)) {
        Pipe->FailedStep = 8u;
        return PHX_DUAL_ERR_ROUTE;
    }
    Pipe->ActiveStageMask |= PHX_DUAL_STAGE_ROUTE;
    return PHX_DUAL_OK;
}

int PhxDualBringUpPipe1(const PHX_DUAL_OPS *Ops,
                        const PHX_ROUTE_CAPS *Caps,
                        PHX_EXT_PIPE *Pipe,
                        const PHX_DUAL_BRINGUP_REQ *Req)
{
    uint32_t smuDppKhz;
    uint32_t actDisp = 0u, actDcf = 0u, actDpp = 0u;
    PHX_DUAL_PLAN_OUT planOut;
    int rc;

    if (Pipe != NULL && Pipe->State == PHX_EXT_STATE_FAULT) {
        Pipe->LastError = (uint32_t)(-PHX_DUAL_ERR_OTG);
        return PHX_DUAL_ERR_OTG;
    }
    rc = phx_dual_validate_args(Ops, Caps, Pipe, Req);
    if (rc != PHX_DUAL_OK) {
        return rc;
    }
    Pipe->FailedStep = 0u;
    Pipe->LastError = 0u;
    memset(&Pipe->CompatDiag, 0, sizeof(Pipe->CompatDiag));
    rc = phx_dual_plan_and_dml(Ops, Caps, Pipe, Req, &planOut);
    Pipe->CompatDiag = planOut.CompatDiag;
    if (rc != PHX_DUAL_OK) {
        Pipe->LastError = (uint32_t)(-rc);
        return rc;
    }

    Pipe->Port = Req->Port;
    Pipe->Timing = Req->Timing;
    Pipe->TargetId = Req->TargetId;
    Pipe->SourceId = Req->SourceId;
    Pipe->LiveDet0Segments = planOut.LiveDet0;
    Pipe->Det1Segments = planOut.LiveDet0;
    Pipe->BaselineDispclkKhz = planOut.BaseDispclkKhz;
    Pipe->BaselineDcfclkKhz = planOut.BaseDcfclkKhz;
    Pipe->BaselineDppclkKhz = planOut.BaseDppclkKhz;
    Pipe->HasBaselineClocks = 1u;
    Pipe->HasSavedCompbuf = 0u;
    Pipe->PanelVTotal = Req->PanelDml.v_total;
    Pipe->PanelPixelClockKhz = Req->PanelDml.pixel_clock_khz;

    /* Step 1: Raise SMU clocks and verify returned actual rates >= MHz ceil.
     * Mark PHX_DUAL_STAGE_SMU_CLOCKS before the call so partial SMU failure or
     * underclock always restores single-panel baseline clocks on rollback. */
    smuDppKhz = PhxDualComputeSmuDppclkKhz(&planOut.Dml, 2u);
    Pipe->ActiveStageMask |= PHX_DUAL_STAGE_SMU_CLOCKS;
    rc = phx_dual_apply_smu_clocks(Ops, planOut.Dml.dispclk_khz, planOut.Dml.dcfclk_khz,
                                   smuDppKhz, &actDisp, &actDcf, &actDpp);
    if (rc != PHX_DUAL_OK) {
        Pipe->FailedStep = 1u;
        goto fail;
    }
    Pipe->DispclkKhz = actDisp;
    Pipe->DcfclkKhz = actDcf;
    Pipe->DppclkKhz = actDpp;
    Pipe->Pipe1DppclkKhz = planOut.Dml.pipe_dppclk_khz[1];

    rc = phx_dual_run_hw_steps(Ops, Caps, Pipe, Req, &planOut);
    if (rc != PHX_DUAL_OK) {
        goto fail;
    }
    Pipe->CurrentAddr = Req->PrimaryAddr;
    Pipe->CurrentPitchBytes = (Req->PitchBytes != 0u) ? Req->PitchBytes : (((Req->Width * 4u) + 255u) & ~255u);
    Pipe->Width = Req->Width;
    Pipe->Height = Req->Height;
    Pipe->State = PHX_EXT_STATE_ACTIVE;
    return PHX_DUAL_OK;

fail:
    Pipe->LastError = (uint32_t)(-rc);
    if (Pipe->State == PHX_EXT_STATE_FAULT) {
        /* Leave DP_DTO1, DOMAIN1, DET1, COMPBUF, and SMU clocks intact in FAULT. */
        return rc;
    }
    (void)PhxDualTeardownPipe1(Ops, Pipe);
    return rc;
}

static int phx_dual_validate_flip_args(const PHX_DUAL_OPS *Ops,
                                       const PHX_EXT_PIPE *Pipe,
                                       uint64_t CardAddress,
                                       uint32_t PitchBytes)
{
    if (Ops == NULL || Pipe == NULL || Ops->ReadSeg2 == NULL || Ops->WriteSeg2 == NULL) {
        return PHX_DUAL_ERR_INVALID;
    }
    if (Pipe->State != PHX_EXT_STATE_ACTIVE ||
        CardAddress == 0ULL || (CardAddress & 0xFFFULL) != 0ULL || PitchBytes == 0u) {
        return PHX_DUAL_ERR_INVALID;
    }
    if (Pipe->StartBlanked == 0u) {
        return (PitchBytes == Pipe->CurrentPitchBytes) ? PHX_DUAL_OK : PHX_DUAL_ERR_INVALID;
    }
    return (PitchBytes >= (Pipe->Width * 4u) && (PitchBytes & 0xFFu) == 0u)
               ? PHX_DUAL_OK
               : PHX_DUAL_ERR_INVALID;
}

int PhxDualFlipPipe1(const PHX_DUAL_OPS *Ops,
                     PHX_EXT_PIPE *Pipe,
                     uint64_t CardAddress,
                     uint32_t PitchBytes,
                     int Immediate)
{
    const uint32_t hOff = PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_HUBP_STRIDE;
    uint32_t flipCtrl = 0u;
    uint32_t hi = (uint32_t)((CardAddress >> 32) & BC250_PHX_DCN314_PRI_ADDR_HIGH_MASK);
    uint32_t lo = (uint32_t)(CardAddress & ~0xFFULL);

    if (Pipe != NULL && Pipe->Pipe1Draining != 0u) {
        return PHX_DUAL_ERR_BUSY;
    }
    if (phx_dual_validate_flip_args(Ops, Pipe, CardAddress, PitchBytes) != PHX_DUAL_OK) {
        return PHX_DUAL_ERR_INVALID;
    }
    if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL + hOff, &flipCtrl) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    flipCtrl = (Immediate != 0)
                   ? (flipCtrl | BC250_PHX_DCN314_FLIP_CONTROL_FLIP_TYPE)
                   : (flipCtrl & ~BC250_PHX_DCN314_FLIP_CONTROL_FLIP_TYPE);
    if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL + hOff,
                       flipCtrl | BC250_PHX_DCN314_FLIP_CONTROL_UPDATE_LOCK) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    if (Pipe->StartBlanked != 0u && PitchBytes != Pipe->CurrentPitchBytes) {
        if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_SURFACE_PITCH + hOff,
                           ((PitchBytes / 4u) - 1u) & BC250_PHX_DCN314_SURFACE_PITCH_MASK) != 0) {
            (void)Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL + hOff,
                                 flipCtrl & ~BC250_PHX_DCN314_FLIP_CONTROL_UPDATE_LOCK);
            return PHX_DUAL_ERR_MMIO;
        }
        Pipe->CurrentPitchBytes = PitchBytes;
    }
    if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR_HI + hOff, hi) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR + hOff, lo) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL + hOff,
                       flipCtrl & ~BC250_PHX_DCN314_FLIP_CONTROL_UPDATE_LOCK) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    if (Pipe->StartBlanked != 0u && Pipe->ExplicitBlanked == 0u) {
        uint32_t cntl = (Pipe->Hubp1CntlBase != 0u)
                            ? Pipe->Hubp1CntlBase
                            : (PHX_DUAL_OTG1_IDX << BC250_PHX_DCN314_DCHUBP_CNTL_VTG_SEL_SHIFT);
        if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff, cntl) != 0) {
            return PHX_DUAL_ERR_MMIO;
        }
    }
    Pipe->StartBlanked = 0u;
    Pipe->CurrentAddr = CardAddress;
    return PHX_DUAL_OK;
}

int PhxDualSetBlankPipe1(const PHX_DUAL_OPS *Ops, PHX_EXT_PIPE *Pipe, int Blank)
{
    const uint32_t hOff = PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_HUBP_STRIDE;
    uint32_t cntl;

    if (Ops == NULL || Pipe == NULL || Ops->WriteSeg2 == NULL ||
        Pipe->State != PHX_EXT_STATE_ACTIVE) {
        return PHX_DUAL_ERR_INVALID;
    }
    Pipe->ExplicitBlanked = (Blank != 0) ? 1u : 0u;
    if (Pipe->Pipe1Draining != 0u) {
        return PHX_DUAL_OK;
    }
    cntl = (Pipe->Hubp1CntlBase != 0u)
               ? Pipe->Hubp1CntlBase
               : (PHX_DUAL_OTG1_IDX << BC250_PHX_DCN314_DCHUBP_CNTL_VTG_SEL_SHIFT);
    if (Blank != 0 || Pipe->StartBlanked != 0u || Pipe->CurrentAddr == 0ULL) {
        cntl |= BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN;
    }
    if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff, cntl) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    return PHX_DUAL_OK;
}

int PhxDualBeginDrainPipe1Locked(const PHX_DUAL_OPS *Ops,
                                 PHX_EXT_PIPE *Pipe,
                                 int *OutArmed)
{
    const uint32_t hOff = PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_HUBP_STRIDE;
    uint32_t cntl;

    if (OutArmed != NULL) {
        *OutArmed = 0;
    }
    if (Ops == NULL || Pipe == NULL || Ops->WriteSeg2 == NULL) {
        return PHX_DUAL_ERR_INVALID;
    }
    if (Pipe->State != PHX_EXT_STATE_ACTIVE) {
        return PHX_DUAL_OK;
    }
    if (Pipe->Pipe1Draining == 0xFFFFFFFFu) {
        return PHX_DUAL_ERR_BUSY;
    }
    cntl = (Pipe->Hubp1CntlBase != 0u)
               ? Pipe->Hubp1CntlBase
               : (PHX_DUAL_OTG1_IDX << BC250_PHX_DCN314_DCHUBP_CNTL_VTG_SEL_SHIFT);
    cntl |= BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
            BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE;
    Pipe->Pipe1Draining++;
    if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff, cntl) != 0) {
        Pipe->Pipe1Draining--;
        return PHX_DUAL_ERR_MMIO;
    }
    Pipe->StartBlanked = 1u;
    Pipe->CurrentAddr = 0ULL;
    if (OutArmed != NULL) {
        *OutArmed = 1;
    }
    return PHX_DUAL_OK;
}

int PhxDualPollDrainPipe1Passive(const PHX_DUAL_OPS *Ops,
                                 const PHX_EXT_PIPE *Pipe)
{
    const uint32_t hOff = PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_HUBP_STRIDE;
    uint32_t val = 0u;
    uint32_t i;

    if (Ops == NULL || Pipe == NULL || Ops->ReadSeg2 == NULL) {
        return PHX_DUAL_ERR_INVALID;
    }
    for (i = 0u; i <= PHX_DUAL_DRAIN_POLL_LIMIT; i++) {
        if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff, &val) != 0) {
            return PHX_DUAL_ERR_MMIO;
        }
        if ((val & BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ) != 0u) {
            return PHX_DUAL_OK;
        }
        if (i < PHX_DUAL_DRAIN_POLL_LIMIT) {
            phx_dual_sleep_us(Ops, PHX_DUAL_DRAIN_STEP_US);
        }
    }
    return PHX_DUAL_ERR_OTG;
}

void PhxDualEndDrainPipe1Locked(PHX_EXT_PIPE *Pipe)
{
    if (Pipe != NULL && Pipe->Pipe1Draining > 0u) {
        Pipe->Pipe1Draining--;
    }
}

int PhxDualReadScanoutAddressPipe1(const PHX_DUAL_OPS *Ops,
                                   const PHX_EXT_PIPE *Pipe,
                                   uint64_t VramMcBase,
                                   uint64_t VramLength,
                                   uint64_t *OutCardAddress)
{
    const uint32_t hOff = PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_HUBP_STRIDE;
    uint32_t hi1 = 0u, lo = 0u, hi2 = 0u;
    uint64_t mcAddr = 0ULL;
    uint64_t vramEnd;
    uint32_t tries;

    if (OutCardAddress != NULL) {
        *OutCardAddress = 0ULL;
    }
    if (Ops == NULL || Pipe == NULL || Ops->ReadSeg2 == NULL || OutCardAddress == NULL ||
        Pipe->State != PHX_EXT_STATE_ACTIVE || VramLength == 0ULL ||
        VramMcBase > ((~(uint64_t)0ULL) - VramLength)) {
        return PHX_DUAL_ERR_INVALID;
    }
    vramEnd = VramMcBase + VramLength;

    for (tries = 0u; tries < 4u; tries++) {
        if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI + hOff, &hi1) != 0 ||
            Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE + hOff, &lo) != 0 ||
            Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI + hOff, &hi2) != 0) {
            return PHX_DUAL_ERR_MMIO;
        }
        if (Bc250PhxDcn314DecodeEarliestInuse(hi1, lo, hi2, 0u, &mcAddr)) {
            if (mcAddr < VramMcBase || mcAddr >= vramEnd) {
                return PHX_DUAL_ERR_INVALID;
            }
            *OutCardAddress = mcAddr;
            return PHX_DUAL_OK;
        }
    }
    return PHX_DUAL_ERR_MMIO;
}

int PhxDualFlipPendingPipe1(const PHX_DUAL_OPS *Ops,
                            const PHX_EXT_PIPE *Pipe,
                            uint64_t VramMcBase,
                            uint64_t VramLength,
                            uint64_t RequestedAddress)
{
    const uint32_t hOff = PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_HUBP_STRIDE;
    uint32_t flipCtrl = 0u;
    uint64_t scanned = 0ULL;
    uint64_t want = RequestedAddress & PHX_DUAL_MC_48BIT_MASK & ~0xFFULL;

    if (Ops == NULL || Pipe == NULL || Ops->ReadSeg2 == NULL ||
        Pipe->State != PHX_EXT_STATE_ACTIVE) {
        return 1;
    }
    if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL + hOff, &flipCtrl) != 0) {
        return 1;
    }
    if ((flipCtrl & BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING) != 0u) {
        return 1;
    }
    if (PhxDualReadScanoutAddressPipe1(Ops, Pipe, VramMcBase, VramLength, &scanned) != PHX_DUAL_OK) {
        return 1;
    }
    return (scanned != want) ? 1 : 0;
}

int PhxDualPlaneBlankedPipe1(const PHX_DUAL_OPS *Ops,
                             const PHX_EXT_PIPE *Pipe)
{
    const uint32_t hOff = PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_HUBP_STRIDE;
    uint32_t cntl = 0u;

    if (Ops == NULL || Pipe == NULL || Ops->ReadSeg2 == NULL ||
        Pipe->State != PHX_EXT_STATE_ACTIVE) {
        return -1;
    }
    if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + hOff, &cntl) != 0) {
        return -1;
    }
    return ((cntl & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u) ? 1 : 0;
}

int PhxDualReadScanLinePipe1(const PHX_DUAL_OPS *Ops,
                             const PHX_EXT_PIPE *Pipe,
                             int *OutInBlank,
                             uint32_t *OutScanLine)
{
    const uint32_t oOff = PHX_DUAL_OTG1_IDX * BC250_PHX_DCN314_OTG_STRIDE;
    uint32_t bounds = 0u, totalReg = 0u, pos = 0u;
    uint32_t start, end, total, line;

    if (OutInBlank != NULL) *OutInBlank = 0;
    if (OutScanLine != NULL) *OutScanLine = 0u;
    if (Ops == NULL || Pipe == NULL || Ops->ReadSeg2 == NULL ||
        OutInBlank == NULL || OutScanLine == NULL ||
        Pipe->State != PHX_EXT_STATE_ACTIVE) {
        return PHX_DUAL_ERR_INVALID;
    }
    if (Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_V_BLANK_START_END + oOff, &bounds) != 0 ||
        Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_V_TOTAL + oOff, &totalReg) != 0 ||
        Ops->ReadSeg2(Ops->Ctx, BC250_PHX_DCN314_OTG0_STATUS_POSITION + oOff, &pos) != 0) {
        return PHX_DUAL_ERR_MMIO;
    }
    start = (bounds & BC250_PHX_DCN314_OTG_V_BLANK_START_MASK) >>
            BC250_PHX_DCN314_OTG_V_BLANK_START_SHIFT;
    end = (bounds & BC250_PHX_DCN314_OTG_V_BLANK_END_MASK) >>
          BC250_PHX_DCN314_OTG_V_BLANK_END_SHIFT;
    total = (totalReg & BC250_PHX_DCN314_OTG_V_TOTAL_MASK) + 1u;
    line = (pos & BC250_PHX_DCN314_OTG_POS_VERT_MASK) >>
           BC250_PHX_DCN314_OTG_POS_VERT_SHIFT;
    if (total <= 1u || start >= total || end >= total || line >= total || start == end) {
        return PHX_DUAL_ERR_OTG;
    }
    *OutInBlank = (start < end)
                      ? ((line >= start && line < end) ? 1 : 0)
                      : ((line >= start || line < end) ? 1 : 0);
    *OutScanLine = (*OutInBlank != 0) ? 0u : ((line + total - end) % total);
    return PHX_DUAL_OK;
}
