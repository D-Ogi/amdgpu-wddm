/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_dcn314_dp.c - Phoenix DCN 3.1.4 external DisplayPort and
 * USB-C DP Alt-Mode implementation behind the four-call phoenix_dcn314_ext_link.h
 * boundary (PhxExtLinkProbe, PhxExtLinkEnable, PhxExtLinkDisable, PhxExtLinkHandleHpd).
 *
 * Matches Linux v7.3 (c03c1a14507dfaf8b856c2608f9ac216021fc222) order and
 * register programming across:
 *   - dce_clock_source.c (dcn31_program_pix_clk DP_DTO on OTG1..3)
 *   - dcn314_hwseq.c / dcn314_dccg.c (OTG_PIXEL_RATE_DIV K1/K2)
 *   - dcn10_link_encoder.c (enc1_configure_encoder, passthrough mode)
 *   - dcn314_dio_stream_encoder.c / dcn10_stream_encoder.c (MSA, blank/unblank, FIFO)
 *   - link_dp_capability.c (LTTPR 0xF0000 probe first, 0x2200 ext caps, SINK_COUNT, PCON)
 *   - link_dp_training.c / link_dp_training_8b_10b.c (maximize_lane_settings, atomic
 *     0x102..0x106 write, CR/EQ waits, 5 ms post-idle verify, bw-descending fallbacks)
 *   - link_dp_irq_handler.c (DPCD 1.4 ESI, D3 check, CP_IRQ W1C with zero HDCP access)
 *
 * Compiles identically in both WDK /kernel (lab + Phoenix builds only) and
 * host unit tests (MSVC + clang-cl /W4 /WX). Zero file-scope mutable globals.
 */
#include "phoenix_dcn314_dp.h"
#include "regs.generated.h"

#include <string.h>

/* Compile-time verification against AtomBIOS and generated AUX0 register table. */
BC250_PHX_DCN314_STATIC_ASSERT(PHX_ATOM_ENC_MODE_DP == 0x00u, atom_dp_sst_mode_zero);
BC250_PHX_DCN314_STATIC_ASSERT(
    BC250_REG_DMU_DP_AUX0_AUX_CONTROL ==
    (4ul * (BC250_PHX_DCN314_DMU_SEG2_DEFAULT + BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL)),
    dp_aux0_control_gen_parity);
BC250_PHX_DCN314_STATIC_ASSERT(
    BC250_REG_DMU_DC_GPIO_DDC1_MASK ==
    (4ul * (BC250_PHX_DCN314_DMU_SEG2_DEFAULT + BC250_PHX_DCN314_DC_GPIO_DDC1_MASK)),
    ddc1_mask_gen_parity);
BC250_PHX_DCN314_STATIC_ASSERT(
    BC250_REG_DMU_DC_GPIO_AUX_CTRL_5 ==
    (4ul * (BC250_PHX_DCN314_DMU_SEG2_DEFAULT + BC250_PHX_DCN314_DC_GPIO_AUX_CTRL_5)),
    aux_ctrl_5_gen_parity);

#define PHX_DP_AUX_BUDGET_DEFAULT     80000ul
#define PHX_DP_UNBLANK_POLL_US        50000u   /* Linux REG_WAIT(10, 5000) = 50 ms */
#define PHX_DP_BLANK_POLL_US          102000u  /* Linux DP_BLANK_MAX_RETRY * 501 * 10us = 102 ms */
#define PHX_DP_FIFO_POLL_US           50000u   /* Linux REG_WAIT(10, 5000) = 50 ms */
#define PHX_DP_POLL_FAST_ITERS        10u      /* First 100 us short stall; then yield 1 ms */
#define PHX_DP_POLL_STEP_US           10u
#define PHX_DP_POLL_YIELD_US          1000u
#define PHX_DP_CR_MAX_SAME_VS         5u
#define PHX_DP_CR_MAX_LOOPS           10u
#define PHX_DP_EQ_MAX_LOOPS           6u
#define PHX_DP_MAX_PIXEL_CLK_KHZ      1080000u /* Safe uint32_t *1000 bound (1.08 GHz) */
#define PHX_DP_MAX_DPREFCLK_KHZ       2000000u
#define PHX_DP_LTTPR_AUX_TIMEOUT_US   3200u    /* Linux 3.2 ms AUX timeout for LTTPR probe */

/* Linux dce_aux.c AUX_DPHY_RX_CONTROL1 encoding for 3.2 ms (3200 us):
 * multiplier = 2 (32 us units), length = 100 (100 * 32 us = 3200 us). */
#define PHX_DP_AUX_TIMEOUT_3200US_MUL 2u
#define PHX_DP_AUX_TIMEOUT_3200US_LEN 100u

/* Bandwidth-descending 8b/10b fallback table matching Linux link_dp_training.c
 * dp_lt_fallbacks[] (DP 1.4 normative policy: always pick next-highest BW). */
typedef struct _PHX_DP_LINK_PAIR {
    uint8_t Lanes;
    uint8_t Rate;
} PHX_DP_LINK_PAIR;

static const PHX_DP_LINK_PAIR kPhxDpFallbacks[] = {
    { 4u, PHX_DP_RATE_HBR3 }, /* 32.40 Gbps */
    { 4u, PHX_DP_RATE_HBR2 }, /* 21.60 Gbps */
    { 2u, PHX_DP_RATE_HBR3 }, /* 16.20 Gbps */
    { 2u, PHX_DP_RATE_HBR2 }, /* 10.80 Gbps */
    { 4u, PHX_DP_RATE_HBR  }, /* 10.80 Gbps */
    { 1u, PHX_DP_RATE_HBR3 }, /*  8.10 Gbps */
    { 4u, PHX_DP_RATE_RBR  }, /*  6.48 Gbps */
    { 1u, PHX_DP_RATE_HBR2 }, /*  5.40 Gbps */
    { 2u, PHX_DP_RATE_HBR  }, /*  5.40 Gbps */
    { 2u, PHX_DP_RATE_RBR  }, /*  3.24 Gbps */
    { 1u, PHX_DP_RATE_HBR  }, /*  2.70 Gbps */
    { 1u, PHX_DP_RATE_RBR  }  /*  1.62 Gbps */
};

static PHX_EXT_LINK_RESULT phx_dp_res(int Status, PHX_EXT_LINK_STAGE Stage, uint32_t Detail)
{
    PHX_EXT_LINK_RESULT r;
    r.Status = Status;
    r.Stage = Stage;
    r.Detail = Detail;
    return r;
}

static void phx_dp_wait_us(const PHX_EXT_LINK_OPS *Ops, uint32_t Usec)
{
    if (Ops == NULL || Usec == 0u) {
        return;
    }
    /* Deviation from Linux udelay()/usleep_range(): in Windows KMD at PASSIVE_LEVEL,
     * route >= 1 ms waits through Ops->SleepUs (KeDelayExecutionThread) when supplied
     * so multi-ms training and VBlank polls never spin KeStallExecutionProcessor. */
    if (Usec >= 1000u && Ops->SleepUs != NULL) {
        Ops->SleepUs(Ops->Ctx, Usec);
        return;
    }
    if (Ops->StallUs != NULL) {
        Ops->StallUs(Ops->Ctx, Usec);
    } else if (Ops->SleepUs != NULL) {
        Ops->SleepUs(Ops->Ctx, Usec);
    }
}

static int phx_dp_validate_port(const PHX_EXT_LINK_PORT *Port)
{
    if (Port == NULL) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    /* USB4 DPIA tunneling (PhyId > 4 or explicit flag) is out of scope; fail closed. */
    if (Port->IsUsb4Dpia != 0u || Port->PhyId >= BC250_PHX_DCN314_DIG_COUNT) {
        return PHX_EXT_LINK_ERR_DPIA_UNSUP;
    }
    /* Strictly protect internal eDP Pipe 0 (OTG0 / DIG0 / AUX0 / HPD0 / UNIPHYA). */
    if (Port->AuxEngine == 0u ||
        Port->PhyId == 0u ||
        Port->DigBeIndex == 0u ||
        Port->StreamEncIndex == 0u ||
        Port->HpdEngine == 0u ||
        Port->OtgIndex == 0u) {
        return PHX_EXT_LINK_ERR_PIPE0_FORBIDDEN;
    }
    if (Port->AuxEngine >= BC250_PHX_DCN314_AUX_COUNT ||
        Port->DigBeIndex >= BC250_PHX_DCN314_DIG_COUNT ||
        Port->StreamEncIndex >= BC250_PHX_DCN314_DIG_COUNT ||
        Port->HpdEngine >= BC250_PHX_DCN314_HPD_COUNT ||
        Port->OtgIndex >= BC250_PHX_DCN314_OTG_COUNT) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    return PHX_EXT_LINK_OK;
}

static int phx_dp_reg1_update(const PHX_EXT_LINK_OPS *Ops,
                              uint32_t RegOff,
                              uint32_t Mask,
                              uint32_t Value)
{
    uint32_t cur = 0u;
    uint32_t next;

    if (Ops == NULL || Ops->ReadSeg1 == NULL || Ops->WriteSeg1 == NULL) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    if (Ops->ReadSeg1(Ops->Ctx, RegOff, &cur) != 0) {
        return PHX_EXT_LINK_ERR_IO;
    }
    next = (cur & ~Mask) | (Value & Mask);
    if (Ops->WriteSeg1(Ops->Ctx, RegOff, next) != 0) {
        return PHX_EXT_LINK_ERR_IO;
    }
    return PHX_EXT_LINK_OK;
}

static int phx_dp_reg2_update(const PHX_EXT_LINK_OPS *Ops,
                              uint32_t RegOff,
                              uint32_t Mask,
                              uint32_t Value)
{
    uint32_t cur = 0u;
    uint32_t next;

    if (Ops == NULL || Ops->ReadSeg2 == NULL || Ops->WriteSeg2 == NULL) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    if (Ops->ReadSeg2(Ops->Ctx, RegOff, &cur) != 0) {
        return PHX_EXT_LINK_ERR_IO;
    }
    next = (cur & ~Mask) | (Value & Mask);
    if (Ops->WriteSeg2(Ops->Ctx, RegOff, next) != 0) {
        return PHX_EXT_LINK_ERR_IO;
    }
    return PHX_EXT_LINK_OK;
}

static uint32_t phx_dp_dig_reg(uint32_t Index, uint32_t Reg0)
{
    return Reg0 + (Index * BC250_PHX_DCN314_DIG_STRIDE);
}

static uint32_t phx_dp_aux_reg(uint32_t AuxEngine, uint32_t Reg0)
{
    return Reg0 + (AuxEngine * BC250_PHX_DCN314_AUX_STRIDE);
}

/* ============================================================================
 * 1. Multi-Engine AUX0..4 Offset Translation & Shared DC_GPIO_AUX_CTRL_5 RMW
 * ========================================================================== */

static int phx_dp_aux_map_offset(uint32_t AuxEngine,
                                 unsigned long VirtualByteOff,
                                 uint32_t *OutSeg2Off,
                                 int *OutIsSharedCtrl5)
{
    unsigned long auxRelDw;

    *OutSeg2Off = 0u;
    *OutIsSharedCtrl5 = 0;
    if (AuxEngine >= BC250_PHX_DCN314_AUX_COUNT) {
        return 0;
    }
    if (VirtualByteOff == BC250_REG_DMU_DC_GPIO_DDC1_MASK) {
        *OutSeg2Off = BC250_PHX_DCN314_DC_GPIO_DDC1_MASK +
                      (AuxEngine * BC250_PHX_DCN314_DDC_GPIO_STRIDE);
        return 1;
    }
    if (VirtualByteOff == BC250_REG_DMU_DC_GPIO_AUX_CTRL_5) {
        *OutSeg2Off = BC250_PHX_DCN314_DC_GPIO_AUX_CTRL_5;
        *OutIsSharedCtrl5 = 1;
        return 1;
    }
    switch (VirtualByteOff) {
    case BC250_REG_DMU_DP_AUX0_AUX_CONTROL:
    case BC250_REG_DMU_DP_AUX0_AUX_SW_CONTROL:
    case BC250_REG_DMU_DP_AUX0_AUX_ARB_CONTROL:
    case BC250_REG_DMU_DP_AUX0_AUX_INTERRUPT_CONTROL:
    case BC250_REG_DMU_DP_AUX0_AUX_SW_STATUS:
    case BC250_REG_DMU_DP_AUX0_AUX_SW_DATA:
        auxRelDw = (VirtualByteOff - BC250_REG_DMU_DP_AUX0_AUX_CONTROL) / 4ul;
        *OutSeg2Off = BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL +
                      (AuxEngine * BC250_PHX_DCN314_AUX_STRIDE) +
                      (uint32_t)auxRelDw;
        return 1;
    default:
        return 0;
    }
}

int PhxDpAuxTranslateRead(const PHX_EXT_LINK_OPS *Ops,
                          uint32_t AuxEngine,
                          unsigned long VirtualByteOff,
                          unsigned long *OutVal)
{
    uint32_t regOff = 0u;
    uint32_t raw = 0u;
    int isShared = 0;

    if (OutVal != NULL) {
        *OutVal = 0ul;
    }
    if (Ops == NULL || Ops->ReadSeg2 == NULL || OutVal == NULL) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    if (!phx_dp_aux_map_offset(AuxEngine, VirtualByteOff, &regOff, &isShared)) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    if (Ops->ReadSeg2(Ops->Ctx, regOff, &raw) != 0) {
        return PHX_EXT_LINK_ERR_IO;
    }
    if (isShared != 0) {
        /* Shift the requested AUX engine's pad bit (12 + AuxEngine) onto bit 12
         * so dpaux.c (which always inspects bit 12 for DDC1/AUX0) observes only
         * this pad's state without seeing eDP bit 12 or sibling pads. */
        uint32_t padBit = BC250_PHX_DCN314_AUX_CTRL_5_DDC_PAD_I2CMODE(AuxEngine);
        uint32_t shifted = ((raw & padBit) != 0u) ? BC250_PHX_DCN314_AUX_CTRL_5_DDC_PAD_I2CMODE(0u) : 0u;
        *OutVal = (unsigned long)shifted;
        return PHX_EXT_LINK_OK;
    }
    *OutVal = (unsigned long)raw;
    return PHX_EXT_LINK_OK;
}

int PhxDpAuxTranslateWrite(const PHX_EXT_LINK_OPS *Ops,
                           uint32_t AuxEngine,
                           unsigned long VirtualByteOff,
                           unsigned long Val)
{
    uint32_t regOff = 0u;
    int isShared = 0;

    if (Ops == NULL || Ops->ReadSeg2 == NULL || Ops->WriteSeg2 == NULL) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    if (!phx_dp_aux_map_offset(AuxEngine, VirtualByteOff, &regOff, &isShared)) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    if (isShared != 0) {
        /* dpaux.c writes bit 12 (DDC_PAD1_I2CMODE) as the pad mode toggle.
         * Translate bit 12 into a masked single-bit RMW on bit (12 + AuxEngine)
         * so AUX1..4 traffic never alters eDP bit 12 or any other pad bit. */
        uint32_t padMask = BC250_PHX_DCN314_AUX_CTRL_5_DDC_PAD_I2CMODE(AuxEngine);
        uint32_t bit0Mask = BC250_PHX_DCN314_AUX_CTRL_5_DDC_PAD_I2CMODE(0u);
        uint32_t desired = (((uint32_t)Val & bit0Mask) != 0u) ? padMask : 0u;
        return phx_dp_reg2_update(Ops, regOff, padMask, desired);
    }
    if (Ops->WriteSeg2(Ops->Ctx, regOff, (uint32_t)Val) != 0) {
        return PHX_EXT_LINK_ERR_IO;
    }
    return PHX_EXT_LINK_OK;
}

static long phx_dp_disp_read(void *Ctx, unsigned long Offset, unsigned long *Value)
{
    const PHX_DP_AUX_CTX *a = (const PHX_DP_AUX_CTX *)Ctx;
    int rc;

    if (a == NULL) {
        return BC250_DISP_STATUS_INVALID;
    }
    rc = PhxDpAuxTranslateRead(a->Ops, a->AuxEngine, Offset, Value);
    if (rc == PHX_EXT_LINK_OK) {
        return BC250_DISP_STATUS_SUCCESS;
    }
    return (rc == PHX_EXT_LINK_ERR_ARGS) ? BC250_DISP_STATUS_ACCESS_DENIED : BC250_DISP_STATUS_DEVICE;
}

static long phx_dp_disp_write(void *Ctx, unsigned long Offset, unsigned long Value)
{
    const PHX_DP_AUX_CTX *a = (const PHX_DP_AUX_CTX *)Ctx;
    int rc;

    if (a == NULL) {
        return BC250_DISP_STATUS_INVALID;
    }
    rc = PhxDpAuxTranslateWrite(a->Ops, a->AuxEngine, Offset, Value);
    if (rc == PHX_EXT_LINK_OK) {
        return BC250_DISP_STATUS_SUCCESS;
    }
    return (rc == PHX_EXT_LINK_ERR_ARGS) ? BC250_DISP_STATUS_ACCESS_DENIED : BC250_DISP_STATUS_DEVICE;
}

static void phx_dp_disp_stall(void *Ctx, unsigned long Microseconds)
{
    const PHX_DP_AUX_CTX *a = (const PHX_DP_AUX_CTX *)Ctx;
    if (a != NULL && a->Ops != NULL && Microseconds > 0ul) {
        phx_dp_wait_us(a->Ops, (uint32_t)Microseconds);
    }
}

void PhxDpAuxInitIo(PHX_DP_AUX_CTX *AuxCtx,
                    BC250_DISP_IO *OutIo,
                    const PHX_EXT_LINK_OPS *Ops,
                    uint32_t AuxEngine,
                    unsigned long BudgetUs)
{
    if (AuxCtx == NULL || OutIo == NULL) {
        return;
    }
    AuxCtx->Ops = Ops;
    AuxCtx->AuxEngine = AuxEngine;
    memset(OutIo, 0, sizeof(*OutIo));
    OutIo->Context = AuxCtx;
    OutIo->Read = phx_dp_disp_read;
    OutIo->Write = phx_dp_disp_write;
    OutIo->Stall = phx_dp_disp_stall;
    OutIo->BudgetUs = (BudgetUs != 0ul) ? BudgetUs : PHX_DP_AUX_BUDGET_DEFAULT;
    OutIo->AuxPath = (Ops != NULL) ? Ops->AuxPath : NULL;
}

/* ============================================================================
 * 2. Session-Scoped Guarded DPCD Access (Zero HDCP 0x68000..0x69FFF Access)
 * ========================================================================== */

typedef struct _PHX_DP_AUX_SCOPE {
    const PHX_EXT_LINK_OPS *Ops;
    uint32_t AuxEngine;
    PHX_DP_AUX_CTX AuxCtx;
    BC250_DISP_IO Io;
    BC250_AUX_SESSION Sess;
    int SessionOpen;
} PHX_DP_AUX_SCOPE;

static int phx_dp_addr_touches_hdcp(uint32_t Addr, uint32_t Len)
{
    uint32_t end;
    if (Len == 0u || Addr > (0xFFFFFu - Len + 1u)) {
        return 1;
    }
    end = Addr + Len - 1u;
    return (Addr <= PHX_DPCD_HDCP_RANGE_END && end >= PHX_DPCD_HDCP_RANGE_START) ? 1 : 0;
}

static int phx_dp_aux_scope_open(PHX_DP_AUX_SCOPE *Scope,
                                 const PHX_EXT_LINK_OPS *Ops,
                                 uint32_t AuxEngine)
{
    long rc;

    memset(Scope, 0, sizeof(*Scope));
    Scope->Ops = Ops;
    Scope->AuxEngine = AuxEngine;
    if (Ops == NULL) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    if (Ops->DpcdRead != NULL && Ops->DpcdWrite != NULL) {
        return PHX_EXT_LINK_OK;
    }
    if (Ops->ReadSeg2 == NULL || Ops->WriteSeg2 == NULL) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    PhxDpAuxInitIo(&Scope->AuxCtx, &Scope->Io, Ops, AuxEngine, PHX_DP_AUX_BUDGET_DEFAULT);
    rc = Bc250AuxOpen(&Scope->Sess, &Scope->Io);
    if (rc == BC250_DISP_STATUS_MISMATCH) {
        rc = Bc250AuxOpenForDetection(&Scope->Sess, &Scope->Io);
    }
    if (rc != BC250_DISP_STATUS_SUCCESS) {
        return PHX_EXT_LINK_ERR_AUX;
    }
    Scope->SessionOpen = 1;
    return PHX_EXT_LINK_OK;
}

static void phx_dp_aux_scope_close(PHX_DP_AUX_SCOPE *Scope)
{
    if (Scope != NULL && Scope->SessionOpen != 0) {
        (void)Bc250AuxClose(&Scope->Sess);
        Scope->SessionOpen = 0;
    }
}

static int phx_dp_dpcd_read(PHX_DP_AUX_SCOPE *Scope,
                            uint32_t Addr,
                            uint8_t *Buf,
                            uint32_t Len)
{
    long rc;

    if (Scope == NULL || Scope->Ops == NULL || Buf == NULL || Len == 0u ||
        phx_dp_addr_touches_hdcp(Addr, Len)) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    if (Scope->Ops->DpcdRead != NULL) {
        return (Scope->Ops->DpcdRead(Scope->Ops->Ctx, Addr, Buf, Len) == 0)
                   ? PHX_EXT_LINK_OK
                   : PHX_EXT_LINK_ERR_AUX;
    }
    if (Scope->SessionOpen == 0) {
        return PHX_EXT_LINK_ERR_AUX;
    }
    rc = Bc250AuxDpcdRead(&Scope->Sess, (unsigned long)Addr, Buf, (unsigned long)Len);
    return (rc == BC250_DISP_STATUS_SUCCESS) ? PHX_EXT_LINK_OK : PHX_EXT_LINK_ERR_AUX;
}

static int phx_dp_dpcd_write(PHX_DP_AUX_SCOPE *Scope,
                             uint32_t Addr,
                             const uint8_t *Buf,
                             uint32_t Len)
{
    uint32_t off;
    uint8_t chunk[BC250_AUX_MAX_PAYLOAD];
    unsigned long got = 0ul;
    long rc = BC250_DISP_STATUS_SUCCESS;

    if (Scope == NULL || Scope->Ops == NULL || Buf == NULL || Len == 0u ||
        phx_dp_addr_touches_hdcp(Addr, Len)) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    if (Scope->Ops->DpcdWrite != NULL) {
        return (Scope->Ops->DpcdWrite(Scope->Ops->Ctx, Addr, Buf, Len) == 0)
                   ? PHX_EXT_LINK_OK
                   : PHX_EXT_LINK_ERR_AUX;
    }
    if (Scope->SessionOpen == 0) {
        return PHX_EXT_LINK_ERR_AUX;
    }
    for (off = 0u; off < Len; off += BC250_AUX_MAX_PAYLOAD) {
        uint32_t n = Len - off;
        if (n > BC250_AUX_MAX_PAYLOAD) {
            n = BC250_AUX_MAX_PAYLOAD;
        }
        memcpy(chunk, Buf + off, n);
        got = 0ul;
        rc = Bc250AuxTransfer(&Scope->Sess, BC250_AUX_DP_WRITE,
                              (unsigned long)Addr + (unsigned long)off,
                              chunk, (unsigned long)n, &got);
        /* Per DP 1.4 Section 2.7.7.1.3 and dpaux.c:342-350, a full Native AUX
         * write ACK carries 1 reply byte (0x00) => got == 0; any non-zero got
         * (e.g., got == 1 carrying partial byte count M) indicates a short or
         * unexpected write reply and must fail closed. */
        if (rc != BC250_DISP_STATUS_SUCCESS || got != 0ul) {
            return PHX_EXT_LINK_ERR_AUX;
        }
    }
    return PHX_EXT_LINK_OK;
}

/* ============================================================================
 * 3. Pure Protocol Helpers (LTTPR One-Hot, Bandwidth, Uniform VS/PE)
 * ========================================================================== */

/* Exact Linux link_dp_capability.c:136 dp_parse_lttpr_repeater_count one-hot
 * decoding (0x80=1 .. 0x01=8; any other bit pattern returns 0 / invalid). */
uint8_t PhxDpParseLttprRepeaterCount(uint8_t Raw)
{
    switch (Raw) {
    case 0x80u: return 1u;
    case 0x40u: return 2u;
    case 0x20u: return 3u;
    case 0x10u: return 4u;
    case 0x08u: return 5u;
    case 0x04u: return 6u;
    case 0x02u: return 7u;
    case 0x01u: return 8u;
    default:    return 0u;
    }
}

int PhxDpBandwidthSufficient(uint8_t LinkRateCode,
                             uint8_t LaneCount,
                             uint32_t PixelClockKhz,
                             uint32_t Bpc)
{
    uint64_t availKbps;
    uint64_t reqKbps;
    uint32_t effBpc = (Bpc != 0u) ? Bpc : 8u;

    if (LinkRateCode == 0u || (LaneCount != 1u && LaneCount != 2u && LaneCount != 4u)) {
        return 0;
    }
    if (PixelClockKhz == 0u || PixelClockKhz > PHX_DP_MAX_PIXEL_CLK_KHZ ||
        effBpc < 6u || effBpc > 16u) {
        return 0;
    }
    /* 8b/10b usable payload: LinkRateCode * 27000 kSym/s * 8 bits/sym * LaneCount. */
    availKbps = (uint64_t)LinkRateCode * 27000ULL * 8ULL * (uint64_t)LaneCount;
    reqKbps = (uint64_t)PixelClockKhz * 3ULL * (uint64_t)effBpc;
    return (availKbps >= reqKbps) ? 1 : 0;
}

/* Exact Linux link_dp_training.c:289-330 maximize_lane_settings:
 * pick max(reqVs), max(reqPe) across active lanes and clamp PE <= 3 - maxVs
 * so DMUB SETUP_VSEMPH and DPCD 0x103..0x106 always program the exact same
 * uniform drive settings across all active lanes. */
void PhxDpMaximizeLaneSettings(const uint8_t ReqVs[4],
                               const uint8_t ReqPe[4],
                               uint8_t LaneCount,
                               uint8_t *OutVs,
                               uint8_t *OutPe)
{
    uint8_t maxVs = 0u;
    uint8_t maxPe = 0u;
    uint8_t capPe;
    uint8_t i;

    for (i = 0u; i < LaneCount && i < 4u; i++) {
        uint8_t v = (ReqVs[i] > 3u) ? 3u : ReqVs[i];
        uint8_t p = (ReqPe[i] > 3u) ? 3u : ReqPe[i];
        if (v > maxVs) {
            maxVs = v;
        }
        if (p > maxPe) {
            maxPe = p;
        }
    }
    capPe = (uint8_t)(3u - maxVs);
    if (maxPe > capPe) {
        maxPe = capPe;
    }
    if (OutVs != NULL) {
        *OutVs = maxVs;
    }
    if (OutPe != NULL) {
        *OutPe = maxPe;
    }
}

static uint8_t phx_dp_decode_sink_count(uint8_t Raw)
{
    return (uint8_t)((Raw & 0x3Fu) | ((Raw & 0x80u) >> 1u));
}

static uint8_t phx_dp_translate_pcon_max_bpc(uint8_t RawBits)
{
    switch (RawBits & 0x03u) {
    case 0u: return 8u;
    case 1u: return 10u;
    case 2u: return 12u;
    case 3u: return 16u;
    default: return 0u;
    }
}

static uint32_t phx_dp_symclk_10khz(uint8_t LinkRateCode)
{
    return (uint32_t)LinkRateCode * 2700u;
}

static uint32_t phx_dp_cr_wait_us(const PHX_EXT_LINK_SINK *Sink)
{
    /* Matches Linux link_dp_training_8b_10b.c:55-74 dp_get_cr_wait_time. */
    if (Sink == NULL) {
        return 100u;
    }
    if (Sink->DpcdRev >= 0x12u) {
        if (Sink->TrainingRdInterval != 0u) {
            return (uint32_t)Sink->TrainingRdInterval * 4000u;
        }
        if (Sink->LttprCount != 0u) {
            return 400u;
        }
    } else if (Sink->LttprCount != 0u) {
        return 400u;
    }
    return 100u;
}

static uint32_t phx_dp_eq_wait_us(uint8_t TrainingRdInterval)
{
    /* Matches DP 1.4 Table 2-153 / Linux link_dp_training_8b_10b.c (0..6 -> 400 us .. 64 ms). */
    switch (TrainingRdInterval) {
    case 0u: return 400u;
    case 1u: return 4000u;
    case 2u: return 8000u;
    case 3u: return 12000u;
    case 4u: return 16000u;
    case 5u: return 32000u;
    default: return 64000u;
    }
}

static uint8_t phx_dp_encode_lane_set(uint8_t Vs, uint8_t Pe)
{
    uint8_t v = (Vs > 3u) ? 3u : Vs;
    uint8_t maxPe = (uint8_t)(3u - v);
    uint8_t p = (Pe > maxPe) ? maxPe : Pe;
    uint8_t b = (uint8_t)(v | (p << 3u));
    if (v == 3u) {
        b |= 0x04u;
    }
    if (p == maxPe) {
        b |= 0x20u;
    }
    return b;
}

static int phx_dp_lanes_cr_done(const uint8_t Status[3], uint8_t LaneCount)
{
    uint8_t i;
    for (i = 0u; i < LaneCount; i++) {
        uint8_t nib = (uint8_t)((Status[i >> 1u] >> ((i & 1u) * 4u)) & 0x0Fu);
        if ((nib & 0x01u) == 0u) {
            return 0;
        }
    }
    return 1;
}

static int phx_dp_lanes_eq_done(const uint8_t Status[3], uint8_t LaneCount)
{
    uint8_t i;
    if ((Status[2] & 0x01u) == 0u) {
        return 0;
    }
    for (i = 0u; i < LaneCount; i++) {
        uint8_t nib = (uint8_t)((Status[i >> 1u] >> ((i & 1u) * 4u)) & 0x0Fu);
        if ((nib & 0x07u) != 0x07u) {
            return 0;
        }
    }
    return 1;
}

static void phx_dp_decode_adjust_req(const uint8_t Adj[2],
                                     uint8_t LaneCount,
                                     uint8_t OutVs[4],
                                     uint8_t OutPe[4])
{
    uint8_t i;
    memset(OutVs, 0, 4u);
    memset(OutPe, 0, 4u);
    for (i = 0u; i < LaneCount && i < 4u; i++) {
        uint8_t nib = (uint8_t)((Adj[i >> 1u] >> ((i & 1u) * 4u)) & 0x0Fu);
        OutVs[i] = nib & 0x03u;
        OutPe[i] = (nib >> 2u) & 0x03u;
    }
}

static uint8_t phx_dp_clamp_rate(uint32_t MaxA, uint8_t MaxB)
{
    uint8_t a = (MaxA != 0u) ? (uint8_t)MaxA : PHX_DP_RATE_HBR3;
    uint8_t r = (MaxB < a) ? MaxB : a;
    if (r >= PHX_DP_RATE_HBR3) {
        return PHX_DP_RATE_HBR3;
    }
    if (r >= PHX_DP_RATE_HBR2) {
        return PHX_DP_RATE_HBR2;
    }
    if (r >= PHX_DP_RATE_HBR) {
        return PHX_DP_RATE_HBR;
    }
    return (r >= PHX_DP_RATE_RBR) ? PHX_DP_RATE_RBR : 0u;
}

static uint8_t phx_dp_clamp_lanes(uint32_t MaxA, uint8_t MaxB)
{
    uint8_t l = (MaxB < (uint8_t)MaxA) ? MaxB : (uint8_t)MaxA;
    if (l >= 4u) {
        return 4u;
    }
    if (l >= 2u) {
        return 2u;
    }
    return (l >= 1u) ? 1u : 0u;
}

/* Lightweight base EDID header + checksum check used when caller passes
 * OutEdidInfo == NULL so kernel stack never allocates a >3 KiB BC250_EDID_INFO. */
static int phx_dp_edid_base_block_valid(const uint8_t *Edid, uint32_t Len)
{
    static const uint8_t kEdidHeader[8] = {
        0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u
    };
    uint32_t i;
    uint32_t sum = 0u;

    if (Edid == NULL || Len < BC250_EDID_BLOCK) {
        return 0;
    }
    if (memcmp(Edid, kEdidHeader, sizeof(kEdidHeader)) != 0) {
        return 0;
    }
    for (i = 0u; i < BC250_EDID_BLOCK; i++) {
        sum += Edid[i];
    }
    return ((sum & 0xFFu) == 0u) ? 1 : 0;
}

/* ============================================================================
 * 4. Call 1: PhxExtLinkProbe (USB-C Alt -> LTTPR -> DPCD/0x2200 -> SINK_COUNT
 *            -> HDMI PCON 0x0080 -> EDID, session-scoped AUX, zero stack bloat)
 * ========================================================================== */

static int phx_dp_query_usbc_alt(const PHX_EXT_LINK_OPS *Ops,
                                 const PHX_EXT_LINK_PORT *Port,
                                 PHX_EXT_LINK_ALT_INFO *OutAlt)
{
    NagiPhxDmubQueryDpAltReply rep;
    uint32_t maxLanes;

    memset(OutAlt, 0, sizeof(*OutAlt));
    maxLanes = (Port->MaxLanes == 1u || Port->MaxLanes == 2u || Port->MaxLanes == 4u)
                   ? Port->MaxLanes
                   : 4u;
    OutAlt->ClampedMaxLanes = maxLanes;

    if ((Port->EncoderCaps & PHX_PORT_USB_C) == 0u) {
        return PHX_EXT_LINK_OK;
    }
    if (Ops->DmubQueryDpAlt == NULL) {
        return PHX_EXT_LINK_ERR_DMUB;
    }

    memset(&rep, 0, sizeof(rep));
    if (Ops->DmubQueryDpAlt(Ops->Ctx, (uint8_t)Port->PhyId, &rep) != 0) {
        return PHX_EXT_LINK_ERR_DMUB;
    }

    OutAlt->Queried = 1u;
    OutAlt->IsUsb = rep.is_usb ? 1u : 0u;
    OutAlt->IsDpAltDisable = rep.is_dp_alt_disable ? 1u : 0u;
    OutAlt->IsDp4 = rep.is_dp4 ? 1u : 0u;

    if (OutAlt->IsDpAltDisable != 0u) {
        OutAlt->ClampedMaxLanes = 0u;
        return PHX_EXT_LINK_ERR_NOT_DP_ALT;
    }
    /* Pin Assignment D (2 lanes DP + 2 lanes USB3): clamp to 2 lanes. */
    if (OutAlt->IsUsb != 0u && OutAlt->IsDp4 == 0u && OutAlt->ClampedMaxLanes > 2u) {
        OutAlt->ClampedMaxLanes = 2u;
    }
    return PHX_EXT_LINK_OK;
}

static void phx_dp_parse_rx_cap_block(const uint8_t Block[16], PHX_EXT_LINK_SINK *OutSink)
{
    OutSink->DpcdRev = Block[0];
    OutSink->MaxLinkRate = Block[1];
    OutSink->MaxLaneCount = Block[2] & 0x1Fu;
    OutSink->EnhancedFraming = (Block[2] & 0x80u) ? 1u : 0u;
    OutSink->Tps3Supported = (Block[2] & 0x40u) ? 1u : 0u;
    OutSink->Tps4Supported = (Block[3] & 0x80u) ? 1u : 0u;
    OutSink->TrainingRdInterval = Block[14] & 0x7Fu;
}

PHX_EXT_LINK_RESULT PhxExtLinkProbe(const PHX_EXT_LINK_OPS *Ops,
                                    const PHX_EXT_LINK_PORT *Port,
                                    PHX_EXT_LINK_SINK *OutSink,
                                    BC250_EDID_INFO *OutEdidInfo)
{
    PHX_DP_AUX_SCOPE aux;
    uint8_t lttpr[6];
    uint8_t lttprCount = 0u;
    uint8_t lttprMaxRate = 0u;
    uint8_t lttprMaxLanes = 0u;
    uint8_t pwrD0 = 0x01u;
    uint8_t rxCaps[16];
    uint8_t extCaps[16];
    uint8_t sinkCountRaw = 0u;
    uint8_t detCaps[4];
    uint32_t rxCtrl1Reg;
    uint32_t savedRxCtrl1 = 0u;
    int rxCtrl1Saved = 0;
    int portRc;
    int rc;

    if (OutSink != NULL) {
        memset(OutSink, 0, sizeof(*OutSink));
    }
    if (OutEdidInfo != NULL) {
        memset(OutEdidInfo, 0, sizeof(*OutEdidInfo));
    }
    if (Ops == NULL || OutSink == NULL) {
        return phx_dp_res(PHX_EXT_LINK_ERR_ARGS, PHX_EXT_STAGE_VALIDATE_PORT, 0u);
    }
    portRc = phx_dp_validate_port(Port);
    if (portRc != PHX_EXT_LINK_OK) {
        return phx_dp_res(portRc, PHX_EXT_STAGE_VALIDATE_PORT, 0u);
    }

    /* 1. USB-C DP Alt-Mode query before touching AUX/PHY. */
    rc = phx_dp_query_usbc_alt(Ops, Port, &OutSink->AltInfo);
    if (rc != PHX_EXT_LINK_OK) {
        return phx_dp_res(rc, PHX_EXT_STAGE_USBC_ALT_QUERY, 0u);
    }

    /* 2. Open single AUX session for the entire probe sequence. */
    rc = phx_dp_aux_scope_open(&aux, Ops, Port->AuxEngine);
    if (rc != PHX_EXT_LINK_OK) {
        return phx_dp_res(rc, PHX_EXT_STAGE_LTTPR_CONFIG, 0u);
    }

    /* 3. DP 1.4a LTTPR: save AUX_DPHY_RX_CONTROL1, configure 3.2 ms AUX RX timeout,
     *    and read 0xF0000..0xF0005 STRICTLY BEFORE reading sink DPCD 0x00000
     *    (Linux link_dp_capability.c). Restore saved value if no LTTPR is present. */
    rxCtrl1Reg = phx_dp_aux_reg(Port->AuxEngine, BC250_PHX_DCN314_DP_AUX0_AUX_DPHY_RX_CONTROL1);
    if (Ops->ReadSeg2 != NULL && Ops->WriteSeg2 != NULL &&
        Ops->ReadSeg2(Ops->Ctx, rxCtrl1Reg, &savedRxCtrl1) == 0) {
        uint32_t rxMask = BC250_PHX_DCN314_AUX_RX_TIMEOUT_LEN_MASK |
                          BC250_PHX_DCN314_AUX_RX_TIMEOUT_LEN_MUL_MASK;
        uint32_t rxVal = (PHX_DP_AUX_TIMEOUT_3200US_LEN << BC250_PHX_DCN314_AUX_RX_TIMEOUT_LEN_SHIFT) |
                         (PHX_DP_AUX_TIMEOUT_3200US_MUL << BC250_PHX_DCN314_AUX_RX_TIMEOUT_LEN_MUL_SHIFT);
        if (Ops->WriteSeg2(Ops->Ctx, rxCtrl1Reg, (savedRxCtrl1 & ~rxMask) | (rxVal & rxMask)) == 0) {
            rxCtrl1Saved = 1;
        }
    }
    memset(lttpr, 0, sizeof(lttpr));
    if (phx_dp_dpcd_read(&aux, PHX_DPCD_LTTPR_REV, lttpr, sizeof(lttpr)) == PHX_EXT_LINK_OK) {
        OutSink->LttprRev = lttpr[0];
        if (lttpr[0] >= 0x14u) {
            lttprCount = PhxDpParseLttprRepeaterCount(lttpr[2]);
        }
        OutSink->LttprCount = lttprCount;
        if (lttprCount != 0u) {
            uint8_t mode = PHX_DPCD_LTTPR_MODE_TRANSPARENT;
            lttprMaxRate = lttpr[1];
            lttprMaxLanes = lttpr[4] & 0x1Fu;
            if (phx_dp_dpcd_write(&aux, PHX_DPCD_LTTPR_MODE, &mode, 1u) == PHX_EXT_LINK_OK) {
                OutSink->LttprTransparentSet = 1u;
                /* Matches Linux link_dp_capability.c:1798-1803: echo raw
                 * PHY_REPEATER_CNT to DP_TOTAL_LTTPR_CNT (0xF000A, never
                 * read-only 0xF0002). */
                (void)phx_dp_dpcd_write(&aux, PHX_DPCD_TOTAL_LTTPR_CNT, &lttpr[2], 1u);
            }
        }
    }
    if (rxCtrl1Saved != 0 && OutSink->LttprCount == 0u) {
        (void)Ops->WriteSeg2(Ops->Ctx, rxCtrl1Reg, savedRxCtrl1);
    }

    /* 4. Wake sink to D0 (tolerating NACK on legacy sinks that omit 0x600) and
     *    read base DPCD 0x00000..0x0000F + extended 0x02200..0x0220F when flagged. */
    (void)phx_dp_dpcd_write(&aux, PHX_DPCD_SET_POWER, &pwrD0, 1u);

    memset(rxCaps, 0, sizeof(rxCaps));
    rc = phx_dp_dpcd_read(&aux, PHX_DPCD_REV, rxCaps, sizeof(rxCaps));
    if (rc != PHX_EXT_LINK_OK || rxCaps[0] < 0x10u || rxCaps[1] == 0u || (rxCaps[2] & 0x1Fu) == 0u) {
        phx_dp_aux_scope_close(&aux);
        return phx_dp_res(PHX_EXT_LINK_ERR_NO_SINK, PHX_EXT_STAGE_DPCD_PROBE, rxCaps[0]);
    }

    phx_dp_parse_rx_cap_block(rxCaps, OutSink);
    OutSink->ExtendedRxCap = (rxCaps[14] & 0x80u) ? 1u : 0u;
    OutSink->IsBranch = (rxCaps[5] & 0x01u) ? 1u : 0u;

    if (OutSink->ExtendedRxCap != 0u) {
        memset(extCaps, 0, sizeof(extCaps));
        if (phx_dp_dpcd_read(&aux, PHX_DPCD_EXTENDED_CAP_START, extCaps, sizeof(extCaps)) == PHX_EXT_LINK_OK &&
            extCaps[0] >= 0x10u && extCaps[1] != 0u && (extCaps[2] & 0x1Fu) != 0u) {
            memcpy(rxCaps, extCaps, sizeof(rxCaps));
            phx_dp_parse_rx_cap_block(rxCaps, OutSink);
            OutSink->IsBranch = (rxCaps[5] & 0x01u) ? 1u : 0u;
        }
    }

    /* Clamp sink caps to LTTPR repeater caps (when present) and USB-C Alt lane budget. */
    if (lttprCount != 0u) {
        if (lttprMaxRate != 0u && lttprMaxRate < OutSink->MaxLinkRate) {
            OutSink->MaxLinkRate = lttprMaxRate;
        }
        if (lttprMaxLanes != 0u && lttprMaxLanes < OutSink->MaxLaneCount) {
            OutSink->MaxLaneCount = lttprMaxLanes;
        }
    }
    if (OutSink->AltInfo.ClampedMaxLanes != 0u &&
        OutSink->MaxLaneCount > (uint8_t)OutSink->AltInfo.ClampedMaxLanes) {
        OutSink->MaxLaneCount = (uint8_t)OutSink->AltInfo.ClampedMaxLanes;
    }

    /* 5. SINK_COUNT (DPCD 0x0200): fail closed if branch device has 0 downstream sinks. */
    rc = phx_dp_dpcd_read(&aux, PHX_DPCD_SINK_COUNT, &sinkCountRaw, 1u);
    if (rc == PHX_EXT_LINK_OK) {
        OutSink->SinkCount = phx_dp_decode_sink_count(sinkCountRaw);
    }
    if (OutSink->IsBranch != 0u && OutSink->SinkCount == 0u) {
        phx_dp_aux_scope_close(&aux);
        return phx_dp_res(PHX_EXT_LINK_ERR_NO_SINK, PHX_EXT_STAGE_SINK_COUNT, sinkCountRaw);
    }

    /* 6. Active branch / HDMI PCON / DP++ / DVI detailed caps at DPCD 0x00080
     *    (DP 1.4 & Linux dc_dp_types.h:383-411, link_dp_capability.c:1214-1255):
     *    DPCD 0x00005 bit 0 (0x01) = DWN_STRM_PORT_PRESENT,
     *    bit 4 (0x10) = DETAILED_CAP_INFO_AVAILABLE.
     *    detCaps[0] & 0x07: 2 = DVI, 3 = HDMI, 5 = DP++ (DP_DUALMODE). */
    if ((rxCaps[5] & 0x11u) == 0x11u) {
        memset(detCaps, 0, sizeof(detCaps));
        if (phx_dp_dpcd_read(&aux, PHX_DPCD_DOWNSTREAM_PORT_0, detCaps, sizeof(detCaps)) == PHX_EXT_LINK_OK) {
            uint8_t portType = detCaps[0] & 0x07u;
            if (portType == 3u || portType == 5u) { /* HDMI or DP++ (DP_DUALMODE) */
                OutSink->BranchMaxTmdsClockKhz = (uint32_t)detCaps[1] * 2500u;
                OutSink->BranchMaxBpc = phx_dp_translate_pcon_max_bpc(detCaps[2]);
            } else if (portType == 2u) { /* DVI: TMDS clock only, never HDMI BPC */
                if (detCaps[1] != 0u) {
                    OutSink->BranchMaxTmdsClockKhz = (uint32_t)detCaps[1] * 2500u;
                }
            }
        }
    }

    /* 7. EDID capture using the already-open hardware AUX session (zero >3 KiB stack local). */
    if (aux.SessionOpen != 0) {
        unsigned long edidLen = 0ul;
        (void)Bc250AuxReadEdid(&aux.Sess, OutSink->Edid, BC250_EDID_MAX_BYTES, &edidLen);
        if (edidLen >= BC250_EDID_BLOCK) {
            OutSink->EdidBytes = (uint32_t)edidLen;
            if (OutEdidInfo != NULL) {
                unsigned long reason = Bc250EdidParse(OutSink->Edid, edidLen, OutEdidInfo);
                if (reason == BC250_EDID_OK || reason == BC250_EDID_EXTENSION_DROPPED) {
                    OutSink->EdidValid = 1u;
                }
            } else if (phx_dp_edid_base_block_valid(OutSink->Edid, (uint32_t)edidLen)) {
                OutSink->EdidValid = 1u;
            }
        }
    }

    phx_dp_aux_scope_close(&aux);
    return phx_dp_res(PHX_EXT_LINK_OK, PHX_EXT_STAGE_COMPLETE, 0u);
}

/* ============================================================================
 * 5. DCCG DP_DTO Pixel Clock, Encoder/PHY Programming, CR/EQ Training, Stream
 * ========================================================================== */

static int phx_dp_validate_timing(const PHX_EXT_LINK_TIMING *Timing)
{
    if (Timing == NULL) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    if (Timing->PixelClockKhz == 0u || Timing->PixelClockKhz > PHX_DP_MAX_PIXEL_CLK_KHZ) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    if (Timing->DpDtoRefclkKhz > PHX_DP_MAX_DPREFCLK_KHZ) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    if (Timing->Bpc != 0u && Timing->Bpc != 8u && Timing->Bpc != 10u) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    if (Timing->HActive == 0u || Timing->VActive == 0u ||
        Timing->HTotal <= Timing->HActive || Timing->VTotal <= Timing->VActive ||
        Timing->HTotal > 0xFFFFu || Timing->VTotal > 0xFFFFu) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    if (Timing->HBlankEnd == 0u || Timing->HBlankEnd > Timing->HTotal ||
        Timing->VBlankEnd == 0u || Timing->VBlankEnd > Timing->VTotal ||
        Timing->HSyncWidth == 0u || Timing->HSyncWidth > Timing->HBlankEnd ||
        Timing->VSyncWidth == 0u || Timing->VSyncWidth > Timing->VBlankEnd) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    return PHX_EXT_LINK_OK;
}

/* Program real DCN 3.1.4 DCCG DP_DTO pixel clock on OTG1..3 (DMU seg1),
 * matching Linux dce_clock_source.c:983-1015 + dcn314_hwseq.c:348-358 +
 * dcn314_dccg.c:101-147. Never touches OTG0 (Pipe 0 eDP). */
static int phx_dp_program_dp_dto(const PHX_EXT_LINK_OPS *Ops,
                                 const PHX_EXT_LINK_PORT *Port,
                                 const PHX_EXT_LINK_TIMING *Timing)
{
    uint32_t otg = Port->OtgIndex;
    uint32_t stride = otg * BC250_PHX_DCN314_DCCG_OTG_STRIDE;
    uint32_t refKhz = (Timing->DpDtoRefclkKhz != 0u)
                          ? Timing->DpDtoRefclkKhz
                          : BC250_PHX_DCN314_DEFAULT_DPREFCLK_KHZ;
    uint32_t phaseHz = Timing->PixelClockKhz * 1000u;
    uint32_t moduloHz = refKhz * 1000u;
    uint32_t k1 = BC250_PHX_DCN314_PIXEL_RATE_DIV_BY_1;
    uint32_t k2 = (Timing->OdmCombine != 0u)
                      ? BC250_PHX_DCN314_PIXEL_RATE_DIV_BY_2
                      : BC250_PHX_DCN314_PIXEL_RATE_DIV_BY_4;
    uint32_t divMask = BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV_K1_MASK(otg) |
                       BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV_K2_MASK(otg);
    uint32_t divVal = (k1 << BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV_K1_SHIFT(otg)) |
                      (k2 << BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV_K2_SHIFT(otg));
    int rc;

    if (Ops->ReadSeg1 == NULL || Ops->WriteSeg1 == NULL) {
        return PHX_EXT_LINK_ERR_ARGS;
    }
    if (Ops->WriteSeg1(Ops->Ctx, BC250_PHX_DCN314_DP_DTO0_PHASE + stride, phaseHz) != 0 ||
        Ops->WriteSeg1(Ops->Ctx, BC250_PHX_DCN314_DP_DTO0_MODULO + stride, moduloHz) != 0) {
        return PHX_EXT_LINK_ERR_IO;
    }
    rc = phx_dp_reg1_update(Ops, BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL + stride,
                            BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN |
                            BC250_PHX_DCN314_PIXRATE_PIPE0_DTO_SRC_MASK,
                            BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN |
                            (1u << BC250_PHX_DCN314_PIXRATE_PIPE0_DTO_SRC_SHIFT));
    if (rc != PHX_EXT_LINK_OK) {
        return rc;
    }
    return phx_dp_reg1_update(Ops, BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV, divMask, divVal);
}

static int phx_dp_disable_dp_dto(const PHX_EXT_LINK_OPS *Ops,
                                 const PHX_EXT_LINK_PORT *Port)
{
    uint32_t stride = Port->OtgIndex * BC250_PHX_DCN314_DCCG_OTG_STRIDE;

    if (Ops->ReadSeg1 == NULL || Ops->WriteSeg1 == NULL) {
        return PHX_EXT_LINK_OK;
    }
    return phx_dp_reg1_update(Ops, BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL + stride,
                              BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN, 0u);
}

/* Matches Linux dcn10_link_encoder.c:489-499 enc1_configure_encoder. */
static int phx_dp_configure_link_encoder(const PHX_EXT_LINK_OPS *Ops,
                                         const PHX_EXT_LINK_PORT *Port,
                                         uint8_t LaneCount)
{
    uint32_t d = Port->DigBeIndex;
    uint32_t udiLanes = (LaneCount > 0u) ? ((uint32_t)(LaneCount - 1u) & BC250_PHX_DCN314_DP_CONFIG_UDI_LANES_MASK) : 0u;
    int rc;

    if (Ops->WriteSeg2(Ops->Ctx, phx_dp_dig_reg(d, BC250_PHX_DCN314_DP0_DP_CONFIG), udiLanes) != 0) {
        return PHX_EXT_LINK_ERR_IO;
    }
    rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(d, BC250_PHX_DCN314_DP0_DP_DPHY_SCRAM_CNTL),
                            BC250_PHX_DCN314_DP_DPHY_SCRAMBLER_ADVANCE_MASK,
                            BC250_PHX_DCN314_DP_DPHY_SCRAMBLER_ADVANCE_MASK);
    return rc;
}

/* Matches Linux dcn10_link_encoder.c:398-423 set_dp_phy_pattern_passthrough_mode
 * and set_dp_phy_pattern_training_pattern. */
static int phx_dp_set_hw_tps(const PHX_EXT_LINK_OPS *Ops,
                             const PHX_EXT_LINK_PORT *Port,
                             uint8_t Tps,
                             uint8_t EnhancedFraming)
{
    uint32_t d = Port->DigBeIndex;
    uint32_t sel;
    int rc;

    if (Tps == PHX_DP_TPS_NONE) {
        uint32_t framingMask = BC250_PHX_DCN314_DP_IDLE_BS_INTERVAL_MASK |
                               BC250_PHX_DCN314_DP_VBID_DISABLE_MASK |
                               BC250_PHX_DCN314_DP_VID_ENHANCED_FRAME_MODE_MASK;
        uint32_t framingVal = (0x2000u << BC250_PHX_DCN314_DP_IDLE_BS_INTERVAL_SHIFT) |
                              (EnhancedFraming ? BC250_PHX_DCN314_DP_VID_ENHANCED_FRAME_MODE_MASK : 0u);

        rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(d, BC250_PHX_DCN314_DP0_DP_LINK_FRAMING_CNTL),
                                framingMask, framingVal);
        if (rc == PHX_EXT_LINK_OK) {
            rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(d, BC250_PHX_DCN314_DP0_DP_DPHY_SCRAM_CNTL),
                                    BC250_PHX_DCN314_DP_DPHY_SCRAMBLER_DIS_MASK |
                                    BC250_PHX_DCN314_DP_DPHY_SCRAMBLER_BS_COUNT_MASK,
                                    (0x1FFu << BC250_PHX_DCN314_DP_DPHY_SCRAMBLER_BS_COUNT_SHIFT));
        }
        if (rc == PHX_EXT_LINK_OK &&
            Ops->WriteSeg2(Ops->Ctx, phx_dp_dig_reg(d, BC250_PHX_DCN314_DP0_DP_DPHY_INTERNAL_CTRL), 0u) != 0) {
            rc = PHX_EXT_LINK_ERR_IO;
        }
        if (rc == PHX_EXT_LINK_OK &&
            Ops->WriteSeg2(Ops->Ctx, phx_dp_dig_reg(d, BC250_PHX_DCN314_DP0_DP_DPHY_TRAINING_PATTERN_SEL), 0u) != 0) {
            rc = PHX_EXT_LINK_ERR_IO;
        }
        if (rc == PHX_EXT_LINK_OK) {
            rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(d, BC250_PHX_DCN314_DP0_DP_LINK_CNTL),
                                    BC250_PHX_DCN314_DP_LINK_TRAINING_COMPLETE_MASK,
                                    BC250_PHX_DCN314_DP_LINK_TRAINING_COMPLETE_MASK);
        }
        if (rc == PHX_EXT_LINK_OK) {
            rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(d, BC250_PHX_DCN314_DP0_DP_DPHY_CNTL),
                                    BC250_PHX_DCN314_DP_DPHY_BYPASS_MASK, 0u);
        }
        if (rc == PHX_EXT_LINK_OK) {
            rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(d, BC250_PHX_DCN314_DP0_DP_DPHY_PRBS_CNTL),
                                    BC250_PHX_DCN314_DP_DPHY_PRBS_EN_MASK, 0u);
        }
        return rc;
    }

    sel = (uint32_t)(Tps - 1u) & BC250_PHX_DCN314_DP_DPHY_TRAINING_PAT_SEL_MASK;
    if (Ops->WriteSeg2(Ops->Ctx, phx_dp_dig_reg(d, BC250_PHX_DCN314_DP0_DP_DPHY_TRAINING_PATTERN_SEL), sel) != 0) {
        return PHX_EXT_LINK_ERR_IO;
    }
    rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(d, BC250_PHX_DCN314_DP0_DP_LINK_CNTL),
                            BC250_PHX_DCN314_DP_LINK_TRAINING_COMPLETE_MASK, 0u);
    if (rc == PHX_EXT_LINK_OK) {
        rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(d, BC250_PHX_DCN314_DP0_DP_DPHY_CNTL),
                                BC250_PHX_DCN314_DP_DPHY_BYPASS_MASK, 0u);
    }
    if (rc == PHX_EXT_LINK_OK) {
        rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(d, BC250_PHX_DCN314_DP0_DP_DPHY_PRBS_CNTL),
                                BC250_PHX_DCN314_DP_DPHY_PRBS_EN_MASK, 0u);
    }
    return rc;
}

/* Linux command_table_helper2_dce112.c:93-101 passes digfe_sel = 0 and sends
 * ONLY ENABLE (1), DISABLE (0), and SETUP_VSEMPH (11) for DP SST. */
static int phx_dp_enable_phy_dmub(const PHX_EXT_LINK_OPS *Ops,
                                  const PHX_EXT_LINK_PORT *Port,
                                  uint8_t LinkRate,
                                  uint8_t LaneCount)
{
    NagiPhxDmubDig1TransmitterCmd tx;

    if (Ops->DmubDig1Transmitter == NULL) {
        return PHX_EXT_LINK_ERR_DMUB;
    }
    memset(&tx, 0, sizeof(tx));
    tx.phy_id = (uint8_t)Port->PhyId;
    tx.action = PHX_ATOM_TX_ACTION_ENABLE;
    tx.mode_or_laneset = PHX_ATOM_ENC_MODE_DP;
    tx.lane_num = LaneCount;
    tx.symclk_10khz = phx_dp_symclk_10khz(LinkRate);
    tx.hpd_sel = (uint8_t)(Port->HpdEngine + 1u);
    tx.digfe_sel = 0u;
    tx.connobj_id = (uint8_t)Port->ConnectorObjId;
    return (Ops->DmubDig1Transmitter(Ops->Ctx, &tx) == 0)
               ? PHX_EXT_LINK_OK
               : PHX_EXT_LINK_ERR_DMUB;
}

static int phx_dp_disable_phy_dmub(const PHX_EXT_LINK_OPS *Ops,
                                    const PHX_EXT_LINK_PORT *Port)
{
    NagiPhxDmubDig1TransmitterCmd tx;

    if (Ops->DmubDig1Transmitter == NULL) {
        return PHX_EXT_LINK_ERR_DMUB;
    }
    memset(&tx, 0, sizeof(tx));
    tx.phy_id = (uint8_t)Port->PhyId;
    tx.action = PHX_ATOM_TX_ACTION_DISABLE;
    tx.mode_or_laneset = PHX_ATOM_ENC_MODE_DP;
    tx.hpd_sel = (uint8_t)(Port->HpdEngine + 1u);
    tx.digfe_sel = 0u;
    tx.connobj_id = (uint8_t)Port->ConnectorObjId;
    return Ops->DmubDig1Transmitter(Ops->Ctx, &tx) == 0 ? PHX_EXT_LINK_OK : PHX_EXT_LINK_ERR_DMUB;
}

static int phx_dp_apply_vsemph(const PHX_EXT_LINK_OPS *Ops,
                               const PHX_EXT_LINK_PORT *Port,
                               PHX_DP_AUX_SCOPE *Aux,
                               uint8_t LinkRate,
                               uint8_t LaneCount,
                               uint8_t UniformVs,
                               uint8_t UniformPe,
                               int WithPatternBurst,
                               uint8_t DpcdTpsByte)
{
    uint8_t laneByte = phx_dp_encode_lane_set(UniformVs, UniformPe);
    uint8_t burst[5];
    uint8_t i;
    NagiPhxDmubDig1TransmitterCmd tx;

    if (Ops->DmubDig1Transmitter != NULL) {
        memset(&tx, 0, sizeof(tx));
        tx.phy_id = (uint8_t)Port->PhyId;
        tx.action = PHX_ATOM_TX_ACTION_SETUP_VSEMPH;
        /* Linux atomfirmware.h:4425-4439 & dcn10_link_encoder.c:1126-1143:
         * DMUB SETUP_VSEMPH accepts ONLY VS [1:0] and PE [4:3] (mask 0x1B);
         * keep DPCD MAX_SWING_REACHED (0x04) and MAX_PRE_EMPHASIS_REACHED (0x20)
         * on DPCD 0x103..0x106 only. */
        tx.mode_or_laneset = (uint8_t)(laneByte & 0x1Bu);
        tx.lane_num = LaneCount;
        tx.symclk_10khz = phx_dp_symclk_10khz(LinkRate);
        tx.hpd_sel = (uint8_t)(Port->HpdEngine + 1u);
        tx.digfe_sel = 0u;
        tx.connobj_id = (uint8_t)Port->ConnectorObjId;
        if (Ops->DmubDig1Transmitter(Ops->Ctx, &tx) != 0) {
            return PHX_EXT_LINK_ERR_DMUB;
        }
    }

    if (WithPatternBurst != 0) {
        /* Linux EPR #361076: atomic (1 + LaneCount)-byte write to DPCD 0x102.. on 1st iter. */
        burst[0] = DpcdTpsByte;
        for (i = 0u; i < LaneCount && i < 4u; i++) {
            burst[1u + i] = laneByte;
        }
        return phx_dp_dpcd_write(Aux, PHX_DPCD_TRAINING_PATTERN_SET, burst, 1u + (uint32_t)LaneCount);
    }

    for (i = 0u; i < LaneCount && i < 4u; i++) {
        burst[i] = laneByte;
    }
    return phx_dp_dpcd_write(Aux, PHX_DPCD_TRAINING_LANE0_SET, burst, LaneCount);
}

/* Linux 7.3 link_dp_phy.c:69: wake sink to D0 after PHY enable and before
 * training AUX writes; ignore NACK as in PhxExtLinkProbe (D3 sink may not reply). */
static int phx_dp_wake_and_program_link_cfg(const PHX_EXT_LINK_OPS *Ops,
                                            PHX_DP_AUX_SCOPE *Aux,
                                            const PHX_EXT_LINK_SINK *Sink,
                                            uint8_t Rate,
                                            uint8_t Lanes)
{
    uint8_t pwrD0 = 0x01u;
    uint8_t linkCfg[2];
    uint8_t downspread = 0x00u;
    uint8_t coding8b10b = 0x01u;
    int rc;

    /* DPCD 1.0 has no SET_POWER; drm_dp_link_power_up skips it there too. */
    if (Sink->DpcdRev >= 0x11u) {
        (void)phx_dp_dpcd_write(Aux, PHX_DPCD_SET_POWER, &pwrD0, 1u);
        phx_dp_wait_us(Ops, 1000u);
    }

    linkCfg[0] = Rate;
    linkCfg[1] = (uint8_t)(Lanes | (Sink->EnhancedFraming ? 0x80u : 0x00u));
    rc = phx_dp_dpcd_write(Aux, PHX_DPCD_LINK_BW_SET, linkCfg, 2u);
    if (rc == PHX_EXT_LINK_OK) {
        rc = phx_dp_dpcd_write(Aux, PHX_DPCD_DOWNSPREAD_CTRL, &downspread, 1u);
    }
    if (rc == PHX_EXT_LINK_OK) {
        rc = phx_dp_dpcd_write(Aux, PHX_DPCD_MAIN_LINK_CHANNEL_CODING, &coding8b10b, 1u);
    }
    return rc;
}

static PHX_EXT_LINK_RESULT phx_dp_try_train_config(const PHX_EXT_LINK_OPS *Ops,
                                                   const PHX_EXT_LINK_PORT *Port,
                                                   const PHX_EXT_LINK_SINK *Sink,
                                                   PHX_DP_AUX_SCOPE *Aux,
                                                   uint8_t Rate,
                                                   uint8_t Lanes,
                                                   uint32_t Fallbacks,
                                                   PHX_EXT_LINK_ACTIVE *OutActive)
{
    uint8_t statusBuf[6];
    uint8_t reqVs[4];
    uint8_t reqPe[4];
    uint8_t curVs = 0u;
    uint8_t curPe = 0u;
    uint8_t nextVs = 0u;
    uint8_t nextPe = 0u;
    uint8_t zero = 0x00u;
    uint8_t tps;
    uint8_t dpcdTps;
    uint32_t crWaitUs;
    uint32_t eqWaitUs;
    uint32_t sameVsCount = 0u;
    uint32_t loop;
    int crOk = 0;
    int eqOk = 0;
    int rc;

    memset(OutActive, 0, sizeof(*OutActive));
    OutActive->LinkRate = Rate;
    OutActive->LaneCount = Lanes;
    OutActive->EnhancedFraming = Sink->EnhancedFraming;
    OutActive->FallbackSteps = Fallbacks;

    /* 1. Configure DP_CONFIG.DP_UDI_LANES + scrambler advance, then enable PHY. */
    rc = phx_dp_configure_link_encoder(Ops, Port, Lanes);
    if (rc != PHX_EXT_LINK_OK) {
        return phx_dp_res(rc, PHX_EXT_STAGE_PHY_ENABLE, 0u);
    }
    rc = phx_dp_enable_phy_dmub(Ops, Port, Rate, Lanes);
    if (rc != PHX_EXT_LINK_OK) {
        return phx_dp_res(rc, PHX_EXT_STAGE_PHY_ENABLE, 0u);
    }

    /* 2. Wake sink to D0 and program DPCD 0x100..0x101 (rate, lanes), 0x107, 0x108. */
    rc = phx_dp_wake_and_program_link_cfg(Ops, Aux, Sink, Rate, Lanes);
    if (rc != PHX_EXT_LINK_OK) {
        return phx_dp_res(rc, PHX_EXT_STAGE_TRAIN_CR, 0u);
    }

    /* 3. Clock Recovery (TPS1 + atomic 0x102..0x106 on iter 0, uniform VS/PE). */
    rc = phx_dp_set_hw_tps(Ops, Port, PHX_DP_TPS1, Sink->EnhancedFraming);
    if (rc != PHX_EXT_LINK_OK) {
        return phx_dp_res(rc, PHX_EXT_STAGE_TRAIN_CR, 0u);
    }
    crWaitUs = phx_dp_cr_wait_us(Sink);

    for (loop = 0u; loop < PHX_DP_CR_MAX_LOOPS; loop++) {
        rc = phx_dp_apply_vsemph(Ops, Port, Aux, Rate, Lanes, curVs, curPe,
                                 (loop == 0u) ? 1 : 0, 0x21u);
        if (rc != PHX_EXT_LINK_OK) {
            (void)phx_dp_dpcd_write(Aux, PHX_DPCD_TRAINING_PATTERN_SET, &zero, 1u);
            return phx_dp_res(rc, PHX_EXT_STAGE_TRAIN_CR, loop);
        }
        phx_dp_wait_us(Ops, crWaitUs);

        memset(statusBuf, 0, sizeof(statusBuf));
        rc = phx_dp_dpcd_read(Aux, PHX_DPCD_LANE0_1_STATUS, statusBuf, 6u);
        if (rc != PHX_EXT_LINK_OK) {
            (void)phx_dp_dpcd_write(Aux, PHX_DPCD_TRAINING_PATTERN_SET, &zero, 1u);
            return phx_dp_res(rc, PHX_EXT_STAGE_TRAIN_CR, loop);
        }
        OutActive->CrRetries = loop + 1u;
        if (phx_dp_lanes_cr_done(statusBuf, Lanes)) {
            crOk = 1;
            break;
        }
        /* Linux link_dp_training_8b_10b.c:304-307: exit CR immediately when max VS already driven. */
        if (curVs >= 3u) {
            break;
        }
        phx_dp_decode_adjust_req(&statusBuf[4], Lanes, reqVs, reqPe);
        PhxDpMaximizeLaneSettings(reqVs, reqPe, Lanes, &nextVs, &nextPe);
        if (nextVs == curVs) {
            sameVsCount++;
            if (sameVsCount >= PHX_DP_CR_MAX_SAME_VS) {
                break;
            }
        } else {
            sameVsCount = 0u;
        }
        curVs = nextVs;
        curPe = nextPe;
    }
    if (!crOk) {
        (void)phx_dp_dpcd_write(Aux, PHX_DPCD_TRAINING_PATTERN_SET, &zero, 1u);
        return phx_dp_res(PHX_EXT_LINK_ERR_TRAIN_CR, PHX_EXT_STAGE_TRAIN_CR, OutActive->CrRetries);
    }

    /* 4. Channel Equalization (TPS4 / TPS3 / TPS2, atomic 0x102..0x106 on iter 0). */
    if (Sink->Tps4Supported != 0u && Rate >= PHX_DP_RATE_HBR3) {
        tps = PHX_DP_TPS4;
        dpcdTps = 0x07u;
    } else if (Sink->Tps3Supported != 0u && Rate >= PHX_DP_RATE_HBR2) {
        tps = PHX_DP_TPS3;
        dpcdTps = 0x23u;
    } else {
        tps = PHX_DP_TPS2;
        dpcdTps = 0x22u;
    }
    OutActive->UsedTps = tps;

    rc = phx_dp_set_hw_tps(Ops, Port, tps, Sink->EnhancedFraming);
    if (rc != PHX_EXT_LINK_OK) {
        (void)phx_dp_dpcd_write(Aux, PHX_DPCD_TRAINING_PATTERN_SET, &zero, 1u);
        return phx_dp_res(rc, PHX_EXT_STAGE_TRAIN_EQ, 0u);
    }
    eqWaitUs = phx_dp_eq_wait_us(Sink->TrainingRdInterval);

    for (loop = 0u; loop < PHX_DP_EQ_MAX_LOOPS; loop++) {
        rc = phx_dp_apply_vsemph(Ops, Port, Aux, Rate, Lanes, curVs, curPe,
                                 (loop == 0u) ? 1 : 0, dpcdTps);
        if (rc != PHX_EXT_LINK_OK) {
            (void)phx_dp_dpcd_write(Aux, PHX_DPCD_TRAINING_PATTERN_SET, &zero, 1u);
            return phx_dp_res(rc, PHX_EXT_STAGE_TRAIN_EQ, loop);
        }
        phx_dp_wait_us(Ops, eqWaitUs);

        memset(statusBuf, 0, sizeof(statusBuf));
        rc = phx_dp_dpcd_read(Aux, PHX_DPCD_LANE0_1_STATUS, statusBuf, 6u);
        if (rc != PHX_EXT_LINK_OK) {
            (void)phx_dp_dpcd_write(Aux, PHX_DPCD_TRAINING_PATTERN_SET, &zero, 1u);
            return phx_dp_res(rc, PHX_EXT_STAGE_TRAIN_EQ, loop);
        }
        OutActive->EqRetries = loop + 1u;
        if (!phx_dp_lanes_cr_done(statusBuf, Lanes)) {
            (void)phx_dp_dpcd_write(Aux, PHX_DPCD_TRAINING_PATTERN_SET, &zero, 1u);
            return phx_dp_res(PHX_EXT_LINK_ERR_TRAIN_CR, PHX_EXT_STAGE_TRAIN_EQ, loop);
        }
        if (phx_dp_lanes_eq_done(statusBuf, Lanes)) {
            eqOk = 1;
            break;
        }
        phx_dp_decode_adjust_req(&statusBuf[4], Lanes, reqVs, reqPe);
        PhxDpMaximizeLaneSettings(reqVs, reqPe, Lanes, &curVs, &curPe);
    }
    if (!eqOk) {
        (void)phx_dp_dpcd_write(Aux, PHX_DPCD_TRAINING_PATTERN_SET, &zero, 1u);
        return phx_dp_res(PHX_EXT_LINK_ERR_TRAIN_EQ, PHX_EXT_STAGE_TRAIN_EQ, OutActive->EqRetries);
    }

    OutActive->UniformVoltSwing = curVs;
    OutActive->UniformPreEmph = curPe;

    /* 5. Video-idle passthrough -> DPCD 0x102 = 0 -> 5 ms post-idle link check
     *    (Linux link_dp_training.c:1519-1536). */
    rc = phx_dp_set_hw_tps(Ops, Port, PHX_DP_TPS_NONE, Sink->EnhancedFraming);
    if (rc != PHX_EXT_LINK_OK) {
        (void)phx_dp_dpcd_write(Aux, PHX_DPCD_TRAINING_PATTERN_SET, &zero, 1u);
        return phx_dp_res(rc, PHX_EXT_STAGE_TRAIN_PASSTHROUGH, 0u);
    }
    rc = phx_dp_dpcd_write(Aux, PHX_DPCD_TRAINING_PATTERN_SET, &zero, 1u);
    if (rc != PHX_EXT_LINK_OK) {
        return phx_dp_res(rc, PHX_EXT_STAGE_TRAIN_PASSTHROUGH, 0u);
    }
    phx_dp_wait_us(Ops, 5000u);
    memset(statusBuf, 0, sizeof(statusBuf));
    rc = phx_dp_dpcd_read(Aux, PHX_DPCD_LANE0_1_STATUS, statusBuf, 6u);
    if (rc != PHX_EXT_LINK_OK) {
        return phx_dp_res(rc, PHX_EXT_STAGE_TRAIN_PASSTHROUGH, 0u);
    }
    if (!phx_dp_lanes_eq_done(statusBuf, Lanes)) {
        return phx_dp_res(PHX_EXT_LINK_ERR_LINK_LOSS, PHX_EXT_STAGE_TRAIN_PASSTHROUGH, statusBuf[0]);
    }
    return phx_dp_res(PHX_EXT_LINK_OK, PHX_EXT_STAGE_TRAIN_PASSTHROUGH, 0u);
}

static int phx_dp_poll_reg2_bit(const PHX_EXT_LINK_OPS *Ops,
                                uint32_t RegOff,
                                uint32_t Mask,
                                uint32_t WantVal,
                                uint32_t TimeoutUs)
{
    uint32_t elapsed = 0u;
    uint32_t iter = 0u;
    uint32_t v = 0u;

    for (;;) {
        if (Ops->ReadSeg2(Ops->Ctx, RegOff, &v) != 0) {
            return PHX_EXT_LINK_ERR_IO;
        }
        if ((v & Mask) == WantVal) {
            return PHX_EXT_LINK_OK;
        }
        if (elapsed >= TimeoutUs) {
            return PHX_EXT_LINK_ERR_TIMEOUT;
        }
        iter++;
        if (iter <= PHX_DP_POLL_FAST_ITERS) {
            uint32_t step = PHX_DP_POLL_STEP_US;
            if (step > (TimeoutUs - elapsed)) {
                step = TimeoutUs - elapsed;
            }
            phx_dp_wait_us(Ops, step);
            elapsed += step;
        } else {
            uint32_t step = (Ops->SleepUs != NULL) ? PHX_DP_POLL_YIELD_US : PHX_DP_POLL_STEP_US;
            if (step > (TimeoutUs - elapsed)) {
                step = TimeoutUs - elapsed;
            }
            phx_dp_wait_us(Ops, step);
            elapsed += step;
        }
    }
}

static int phx_dp_reset_dig_fifo(const PHX_EXT_LINK_OPS *Ops,
                                 uint32_t StreamEncIndex,
                                 int Reset)
{
    uint32_t fifoReg = phx_dp_dig_reg(StreamEncIndex, BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0);
    uint32_t feReg = phx_dp_dig_reg(StreamEncIndex, BC250_PHX_DCN314_DIG0_DIG_FE_CNTL);
    uint32_t feVal = 0u;
    uint32_t resetBit = Reset ? BC250_PHX_DCN314_DIG_FIFO_RESET_MASK : 0u;
    uint32_t doneBit = Reset ? BC250_PHX_DCN314_DIG_FIFO_RESET_DONE_MASK : 0u;
    int rc;

    rc = phx_dp_reg2_update(Ops, fifoReg, BC250_PHX_DCN314_DIG_FIFO_RESET_MASK, resetBit);
    if (rc != PHX_EXT_LINK_OK) {
        return rc;
    }
    if (Ops->ReadSeg2(Ops->Ctx, feReg, &feVal) != 0) {
        return PHX_EXT_LINK_ERR_IO;
    }
    if ((feVal & BC250_PHX_DCN314_DIG_FE_SYMCLK_FE_ON_MASK) != 0u) {
        return phx_dp_poll_reg2_bit(Ops, fifoReg,
                                    BC250_PHX_DCN314_DIG_FIFO_RESET_DONE_MASK,
                                    doneBit, PHX_DP_FIFO_POLL_US);
    }
    phx_dp_wait_us(Ops, 10u);
    return PHX_EXT_LINK_OK;
}

static int phx_dp_enable_dig_fifo(const PHX_EXT_LINK_OPS *Ops, uint32_t StreamEncIndex)
{
    uint32_t fifoReg = phx_dp_dig_reg(StreamEncIndex, BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0);
    int rc;

    rc = phx_dp_reg2_update(Ops, fifoReg,
                            BC250_PHX_DCN314_DIG_FIFO_READ_START_LEVEL_MASK,
                            (7u << BC250_PHX_DCN314_DIG_FIFO_READ_START_LEVEL_SHIFT));
    if (rc == PHX_EXT_LINK_OK) {
        rc = phx_dp_reset_dig_fifo(Ops, StreamEncIndex, 1);
    }
    if (rc == PHX_EXT_LINK_OK) {
        rc = phx_dp_reset_dig_fifo(Ops, StreamEncIndex, 0);
    }
    if (rc == PHX_EXT_LINK_OK) {
        rc = phx_dp_reg2_update(Ops, fifoReg,
                                BC250_PHX_DCN314_DIG_FIFO_ENABLE_MASK,
                                BC250_PHX_DCN314_DIG_FIFO_ENABLE_MASK);
    }
    return rc;
}

static int phx_dp_program_stream_attrs(const PHX_EXT_LINK_OPS *Ops,
                                       const PHX_EXT_LINK_PORT *Port,
                                       const PHX_EXT_LINK_ACTIVE *Link,
                                       const PHX_EXT_LINK_TIMING *Timing)
{
    uint32_t se = Port->StreamEncIndex;
    uint32_t be = Port->DigBeIndex;
    uint32_t compDepth;
    uint32_t misc0;
    uint32_t tp1;
    uint32_t tp2;
    uint32_t tp3;
    uint32_t tp4;
    uint64_t mVid;
    uint32_t linkKhz;
    int rc;

    /* 1. Route DIG FE -> OTG and DIG BE -> FE + DP SST mode (0) + 0-based HPD. */
    rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(se, BC250_PHX_DCN314_DIG0_DIG_FE_CNTL),
                            BC250_PHX_DCN314_DIG_FE_SOURCE_SELECT_MASK,
                            Port->OtgIndex & BC250_PHX_DCN314_DIG_FE_SOURCE_SELECT_MASK);
    if (rc != PHX_EXT_LINK_OK) {
        return rc;
    }
    rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(be, BC250_PHX_DCN314_DIG0_DIG_BE_CNTL),
                            BC250_PHX_DCN314_DIG_BE_FE_SOURCE_SELECT_MASK |
                            BC250_PHX_DCN314_DIG_BE_MODE_MASK |
                            BC250_PHX_DCN314_DIG_BE_HPD_SELECT_MASK,
                            ((1u << se) << BC250_PHX_DCN314_DIG_BE_FE_SOURCE_SELECT_SHIFT) |
                            (0u << BC250_PHX_DCN314_DIG_BE_MODE_SHIFT) |
                            ((Port->HpdEngine & 0x7u) << BC250_PHX_DCN314_DIG_BE_HPD_SELECT_SHIFT));
    if (rc != PHX_EXT_LINK_OK) {
        return rc;
    }
    /* Linux enc314_set_dig_input_mode: DIG_FIFO_OUTPUT_PIXEL_MODE = 1 for 2-pix/container (ODM). */
    rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(se, BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0),
                            BC250_PHX_DCN314_DIG_FIFO_OUTPUT_PIXEL_MODE_MASK,
                            Timing->OdmCombine ? BC250_PHX_DCN314_DIG_FIFO_OUTPUT_PIXEL_MODE_MASK : 0u);
    if (rc != PHX_EXT_LINK_OK) {
        return rc;
    }

    /* 2. Pixel format & MSA colorimetry: asynchronous clock (bit 0 = 0!) because
     *    DP_DTO runs from DPREFCLK independent of link symbol clock:
     *    8 bpc RGB = 0x20, 10 bpc RGB = 0x40. */
    compDepth = (Timing->Bpc == 10u) ? 2u : 1u;
    misc0 = (Timing->Bpc == 10u) ? 0x40u : 0x20u;
    rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_PIXEL_FORMAT),
                            BC250_PHX_DCN314_DP_PIXEL_ENCODING_MASK |
                            BC250_PHX_DCN314_DP_COMPONENT_DEPTH_MASK |
                            BC250_PHX_DCN314_DP_PIXEL_PER_CYCLE_MODE_MASK,
                            (compDepth << BC250_PHX_DCN314_DP_COMPONENT_DEPTH_SHIFT) |
                            (Timing->OdmCombine ? BC250_PHX_DCN314_DP_PIXEL_PER_CYCLE_MODE_MASK : 0u));
    if (rc == PHX_EXT_LINK_OK) {
        rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_MSA_COLORIMETRY),
                                BC250_PHX_DCN314_DP_MSA_MISC0_MASK,
                                misc0 << BC250_PHX_DCN314_DP_MSA_MISC0_SHIFT);
    }
    if (rc == PHX_EXT_LINK_OK &&
        Ops->WriteSeg2(Ops->Ctx, phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_MSA_MISC), 0u) != 0) {
        rc = PHX_EXT_LINK_ERR_IO;
    }
    if (rc != PHX_EXT_LINK_OK) {
        return rc;
    }

    /* 3. MSA timing parameters 1..4 and DP_SEC_CNTL = 0 (no active secondary packets). */
    tp1 = (Timing->VTotal & 0xFFFFu) | ((Timing->HTotal & 0xFFFFu) << 16u);
    tp2 = (Timing->VBlankEnd & 0xFFFFu) | ((Timing->HBlankEnd & 0xFFFFu) << 16u);
    tp3 = (Timing->VSyncWidth & 0x7FFFu) |
          (Timing->VSyncPolNeg ? BC250_PHX_DCN314_DP_MSA_VSYNCPOL_MASK : 0u) |
          ((Timing->HSyncWidth & 0x7FFFu) << 16u) |
          (Timing->HSyncPolNeg ? BC250_PHX_DCN314_DP_MSA_HSYNCPOL_MASK : 0u);
    tp4 = (Timing->VActive & 0xFFFFu) | ((Timing->HActive & 0xFFFFu) << 16u);

    if (Ops->WriteSeg2(Ops->Ctx, phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_MSA_TIMING_PARAM1), tp1) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_MSA_TIMING_PARAM2), tp2) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_MSA_TIMING_PARAM3), tp3) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_MSA_TIMING_PARAM4), tp4) != 0 ||
        Ops->WriteSeg2(Ops->Ctx, phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_SEC_CNTL), 0u) != 0) {
        return PHX_EXT_LINK_ERR_IO;
    }

    /* 4. Initial Mvid / Nvid + auto M/N generator enable (Linux enc314_stream_encoder_dp_unblank). */
    linkKhz = (uint32_t)Link->LinkRate * 27000u;
    mVid = (0x8000ULL * (uint64_t)Timing->PixelClockKhz) / (uint64_t)linkKhz;
    rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_VID_TIMING),
                            BC250_PHX_DCN314_DP_VID_M_N_GEN_EN_MASK, 0u);
    if (rc == PHX_EXT_LINK_OK &&
        (Ops->WriteSeg2(Ops->Ctx, phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_VID_N), 0x8000u) != 0 ||
         Ops->WriteSeg2(Ops->Ctx, phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_VID_M),
                        (uint32_t)mVid & BC250_PHX_DCN314_DP_VID_M_MASK) != 0)) {
        rc = PHX_EXT_LINK_ERR_IO;
    }
    if (rc == PHX_EXT_LINK_OK) {
        rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_VID_TIMING),
                                BC250_PHX_DCN314_DP_VID_M_N_GEN_EN_MASK | BC250_PHX_DCN314_DP_VID_N_MUL_MASK,
                                BC250_PHX_DCN314_DP_VID_M_N_GEN_EN_MASK |
                                (Timing->OdmCombine ? (1u << BC250_PHX_DCN314_DP_VID_N_MUL_SHIFT) : 0u));
    }
    return rc;
}

static int phx_dp_rollback_enable(const PHX_EXT_LINK_OPS *Ops,
                                  const PHX_EXT_LINK_PORT *Port,
                                  int DisconnectFeBe,
                                  int DisablePhy,
                                  int DisableDto,
                                  int OtgReadyInvoked,
                                  PHX_EXT_LINK_OTG_STOP_FN OnOtgStop,
                                  void *OtgCtx,
                                  int *OutOtgStopRc)
{
    uint32_t se = Port->StreamEncIndex;
    uint32_t be = Port->DigBeIndex;
    int otgStopFailed = 0;

    if (OutOtgStopRc != NULL) {
        *OutOtgStopRc = 0;
    }

    /* Stop stream + DIG FIFO first while OTG and DP_DTO are still active. */
    if (DisconnectFeBe != 0) {
        uint32_t vidReg = phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL);
        if (phx_dp_reg2_update(Ops, vidReg,
                               BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK, 0u) == PHX_EXT_LINK_OK) {
            (void)phx_dp_poll_reg2_bit(Ops, vidReg,
                                       BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK,
                                       0u, PHX_DP_BLANK_POLL_US);
        }
        (void)phx_dp_reg2_update(Ops, phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_STEER_FIFO),
                                 BC250_PHX_DCN314_DP_STEER_FIFO_RESET_MASK,
                                 BC250_PHX_DCN314_DP_STEER_FIFO_RESET_MASK);
        (void)phx_dp_reg2_update(Ops, phx_dp_dig_reg(se, BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0),
                                 BC250_PHX_DCN314_DIG_FIFO_ENABLE_MASK, 0u);
    }

    /* Invoke OnOtgStop iff OnOtgReady was invoked (including when OnOtgReady
     * itself returned non-zero), strictly while DP_DTO is still enabled. */
    if (OtgReadyInvoked != 0 && OnOtgStop != NULL) {
        int stopRc = OnOtgStop(OtgCtx);
        if (stopRc != 0) {
            otgStopFailed = 1;
            if (OutOtgStopRc != NULL) {
                *OutOtgStopRc = stopRc;
            }
        }
    }

    /* Disable PHY before disconnecting FE/BE (Linux link_dpms.c:2468-2475). */
    if (DisablePhy != 0) {
        (void)phx_dp_disable_phy_dmub(Ops, Port);
        (void)phx_dp_reg2_update(Ops, phx_dp_dig_reg(be, BC250_PHX_DCN314_DP0_DP_LINK_CNTL),
                                 BC250_PHX_DCN314_DP_LINK_TRAINING_COMPLETE_MASK, 0u);
    }
    if (DisconnectFeBe != 0) {
        (void)phx_dp_reg2_update(Ops, phx_dp_dig_reg(be, BC250_PHX_DCN314_DIG0_DIG_BE_CNTL),
                                 ((1u << se) << BC250_PHX_DCN314_DIG_BE_FE_SOURCE_SELECT_SHIFT), 0u);
    }

    /* Never gate DP_DTO under a live OTG if OnOtgStop failed. */
    if (DisableDto != 0 && otgStopFailed == 0) {
        (void)phx_dp_disable_dp_dto(Ops, Port);
    }
    return otgStopFailed;
}

/* VID_STREAM=0 -> STATUS==0 (50 ms) -> STEER_FIFO reset (10 us + 100 us) -> VID_STREAM=1. */
static int phx_dp_unblank_stream(const PHX_EXT_LINK_OPS *Ops, uint32_t se)
{
    uint32_t vidReg = phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL);
    uint32_t steerReg = phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_STEER_FIFO);
    int rc = phx_dp_reg2_update(Ops, vidReg, BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK, 0u);
    if (rc == PHX_EXT_LINK_OK) {
        rc = phx_dp_poll_reg2_bit(Ops, vidReg, BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK,
                                  0u, PHX_DP_UNBLANK_POLL_US);
    }
    if (rc == PHX_EXT_LINK_OK) {
        rc = phx_dp_reg2_update(Ops, steerReg, BC250_PHX_DCN314_DP_STEER_FIFO_RESET_MASK,
                                BC250_PHX_DCN314_DP_STEER_FIFO_RESET_MASK);
    }
    if (rc == PHX_EXT_LINK_OK) {
        phx_dp_wait_us(Ops, 10u);
        rc = phx_dp_reg2_update(Ops, steerReg, BC250_PHX_DCN314_DP_STEER_FIFO_RESET_MASK, 0u);
    }
    if (rc == PHX_EXT_LINK_OK) {
        phx_dp_wait_us(Ops, 100u);
        rc = phx_dp_reg2_update(Ops, vidReg, BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK,
                                BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK);
    }
    return rc;
}

/* ============================================================================
 * 6. Call 2: PhxExtLinkEnable
 * ========================================================================== */

PHX_EXT_LINK_RESULT PhxExtLinkEnable(const PHX_EXT_LINK_OPS *Ops,
                                     const PHX_EXT_LINK_PORT *Port,
                                     const PHX_EXT_LINK_SINK *Sink,
                                     const PHX_EXT_LINK_TIMING *Timing,
                                     PHX_EXT_LINK_OTG_READY_FN OnOtgReady,
                                     PHX_EXT_LINK_OTG_STOP_FN OnOtgStop,
                                     void *OtgCtx,
                                     PHX_EXT_LINK_ACTIVE *OutActive)
{
    PHX_DP_AUX_SCOPE aux;
    PHX_EXT_LINK_RESULT trainRes;
    uint32_t effBpc;
    uint32_t portMaxLanes;
    uint8_t maxRate;
    uint8_t maxLanes;
    uint32_t i;
    uint32_t fallbacks = 0u;
    int anyAdmitted = 0;
    int trained = 0;
    int otgReadyInvoked = 0;
    int otgStopRc = 0;
    int rc;

    if (OutActive != NULL) {
        memset(OutActive, 0, sizeof(*OutActive));
    }
    if (Ops == NULL || Ops->ReadSeg2 == NULL || Ops->WriteSeg2 == NULL ||
        Sink == NULL || OutActive == NULL ||
        (OnOtgReady != NULL && OnOtgStop == NULL)) {
        return phx_dp_res(PHX_EXT_LINK_ERR_ARGS, PHX_EXT_STAGE_VALIDATE_PORT, 0u);
    }
    rc = phx_dp_validate_port(Port);
    if (rc != PHX_EXT_LINK_OK) {
        return phx_dp_res(rc, PHX_EXT_STAGE_VALIDATE_PORT, 0u);
    }
    rc = phx_dp_validate_timing(Timing);
    if (rc != PHX_EXT_LINK_OK) {
        return phx_dp_res(rc, PHX_EXT_STAGE_VALIDATE_PORT, Timing ? Timing->PixelClockKhz : 0u);
    }

    /* 1. Bandwidth & PCON / USB-C Alt-Mode admission before touching hardware. */
    if (Sink->AltInfo.IsDpAltDisable != 0u) {
        return phx_dp_res(PHX_EXT_LINK_ERR_NOT_DP_ALT, PHX_EXT_STAGE_USBC_ALT_QUERY, 0u);
    }
    effBpc = (Timing->Bpc != 0u) ? Timing->Bpc : 8u;
    if (Sink->BranchMaxTmdsClockKhz != 0u && Timing->PixelClockKhz > Sink->BranchMaxTmdsClockKhz) {
        return phx_dp_res(PHX_EXT_LINK_ERR_PCON_LIMIT, PHX_EXT_STAGE_BW_ADMISSION, Sink->BranchMaxTmdsClockKhz);
    }
    if (Sink->BranchMaxBpc != 0u && effBpc > Sink->BranchMaxBpc) {
        return phx_dp_res(PHX_EXT_LINK_ERR_PCON_LIMIT, PHX_EXT_STAGE_BW_ADMISSION, Sink->BranchMaxBpc);
    }

    portMaxLanes = (Port->MaxLanes == 1u || Port->MaxLanes == 2u || Port->MaxLanes == 4u)
                       ? Port->MaxLanes
                       : 4u;
    if (Sink->AltInfo.Queried != 0u && Sink->AltInfo.ClampedMaxLanes < portMaxLanes) {
        portMaxLanes = Sink->AltInfo.ClampedMaxLanes;
    }
    maxRate = phx_dp_clamp_rate(Port->MaxLinkRate, Sink->MaxLinkRate);
    maxLanes = phx_dp_clamp_lanes(portMaxLanes, Sink->MaxLaneCount);
    if (maxRate == 0u || maxLanes == 0u) {
        return phx_dp_res(PHX_EXT_LINK_ERR_BANDWIDTH, PHX_EXT_STAGE_BW_ADMISSION, 0u);
    }
    for (i = 0u; i < (uint32_t)(sizeof(kPhxDpFallbacks) / sizeof(kPhxDpFallbacks[0])); i++) {
        if (kPhxDpFallbacks[i].Lanes <= maxLanes &&
            kPhxDpFallbacks[i].Rate <= maxRate &&
            PhxDpBandwidthSufficient(kPhxDpFallbacks[i].Rate, kPhxDpFallbacks[i].Lanes,
                                     Timing->PixelClockKhz, effBpc) != 0) {
            anyAdmitted = 1;
            break;
        }
    }
    if (!anyAdmitted) {
        return phx_dp_res(PHX_EXT_LINK_ERR_BANDWIDTH, PHX_EXT_STAGE_BW_ADMISSION, Timing->PixelClockKhz);
    }

    /* 2. Program DCCG DP_DTO pixel clock on OTG1..3 (DMU seg1). */
    rc = phx_dp_program_dp_dto(Ops, Port, Timing);
    if (rc != PHX_EXT_LINK_OK) {
        return phx_dp_res(rc, PHX_EXT_STAGE_PIXCLK_DP_DTO, Port->OtgIndex);
    }

    /* 3. Open single AUX session and train link in bandwidth-descending fallback order. */
    rc = phx_dp_aux_scope_open(&aux, Ops, Port->AuxEngine);
    if (rc != PHX_EXT_LINK_OK) {
        (void)phx_dp_rollback_enable(Ops, Port, 0, 0, 1, 0, NULL, NULL, NULL);
        return phx_dp_res(rc, PHX_EXT_STAGE_PHY_ENABLE, 0u);
    }

    trainRes = phx_dp_res(PHX_EXT_LINK_ERR_BANDWIDTH, PHX_EXT_STAGE_BW_ADMISSION, 0u);
    for (i = 0u; i < (uint32_t)(sizeof(kPhxDpFallbacks) / sizeof(kPhxDpFallbacks[0])); i++) {
        uint8_t tryLanes = kPhxDpFallbacks[i].Lanes;
        uint8_t tryRate = kPhxDpFallbacks[i].Rate;
        if (tryLanes > maxLanes || tryRate > maxRate) {
            continue;
        }
        if (!PhxDpBandwidthSufficient(tryRate, tryLanes, Timing->PixelClockKhz, effBpc)) {
            /* Table is monotonically descending in bandwidth: no later entry can fit. */
            break;
        }
        if (fallbacks != 0u) {
            /* Linux link_dp_training.c:1753: disable PHY and clear
             * DP_LINK_TRAINING_COMPLETE before trying the next fallback pair. */
            rc = phx_dp_disable_phy_dmub(Ops, Port);
            if (rc != PHX_EXT_LINK_OK) {
                trainRes = phx_dp_res(rc, PHX_EXT_STAGE_PHY_DISABLE, 0u);
                break;
            }
            (void)phx_dp_reg2_update(Ops,
                                     phx_dp_dig_reg(Port->DigBeIndex, BC250_PHX_DCN314_DP0_DP_LINK_CNTL),
                                     BC250_PHX_DCN314_DP_LINK_TRAINING_COMPLETE_MASK, 0u);
        }
        trainRes = phx_dp_try_train_config(Ops, Port, Sink, &aux, tryRate, tryLanes, fallbacks, OutActive);
        if (trainRes.Status == PHX_EXT_LINK_OK) {
            trained = 1;
            break;
        }
        fallbacks++;
    }
    phx_dp_aux_scope_close(&aux);

    if (!trained) {
        memset(OutActive, 0, sizeof(*OutActive));
        (void)phx_dp_rollback_enable(Ops, Port, 0, (fallbacks != 0u) ? 1 : 0, 1,
                                     0, NULL, NULL, NULL);
        return trainRes;
    }

    /* 4. Program DP stream attributes (DIG FE/BE, DIG_FIFO_OUTPUT_PIXEL_MODE,
     *    async DP_MSA_MISC0, MSA timing params, DP_SEC_CNTL=0, Mvid/Nvid). */
    rc = phx_dp_program_stream_attrs(Ops, Port, OutActive, Timing);
    if (rc != PHX_EXT_LINK_OK) {
        memset(OutActive, 0, sizeof(*OutActive));
        (void)phx_dp_rollback_enable(Ops, Port, 1, 1, 1, 0, NULL, NULL, NULL);
        return phx_dp_res(rc, PHX_EXT_STAGE_STREAM_ATTRS, 0u);
    }

    /* 5. Optional OTG/pipe bring-up callback BEFORE stream unblank + DIG FIFO enable. */
    if (OnOtgReady != NULL) {
        int cbRc;
        otgReadyInvoked = 1;
        cbRc = OnOtgReady(OtgCtx);
        if (cbRc != 0) {
            memset(OutActive, 0, sizeof(*OutActive));
            if (phx_dp_rollback_enable(Ops, Port, 1, 1, 1, otgReadyInvoked,
                                       OnOtgStop, OtgCtx, &otgStopRc) != 0) {
                return phx_dp_res(PHX_EXT_LINK_ERR_OTG_CALLBACK,
                                  PHX_EXT_STAGE_OTG_STOP_CB, (uint32_t)otgStopRc);
            }
            return phx_dp_res(PHX_EXT_LINK_ERR_OTG_CALLBACK,
                              PHX_EXT_STAGE_OTG_READY_CB, (uint32_t)cbRc);
        }
    }

    /* 6. Unblank DP stream -> enc314_enable_fifo (50 ms poll). */
    {
        uint32_t se = Port->StreamEncIndex;

        rc = phx_dp_unblank_stream(Ops, se);
        if (rc != PHX_EXT_LINK_OK) {
            memset(OutActive, 0, sizeof(*OutActive));
            if (phx_dp_rollback_enable(Ops, Port, 1, 1, 1, otgReadyInvoked,
                                       OnOtgStop, OtgCtx, &otgStopRc) != 0) {
                return phx_dp_res(PHX_EXT_LINK_ERR_OTG_CALLBACK,
                                  PHX_EXT_STAGE_OTG_STOP_CB, (uint32_t)otgStopRc);
            }
            return phx_dp_res(rc, PHX_EXT_STAGE_STREAM_UNBLANK, 0u);
        }

        /* Mandatory DCN 3.1.4 DIG resync FIFO enable strictly AFTER DP_VID_STREAM_ENABLE. */
        rc = phx_dp_enable_dig_fifo(Ops, se);
        if (rc != PHX_EXT_LINK_OK) {
            memset(OutActive, 0, sizeof(*OutActive));
            if (phx_dp_rollback_enable(Ops, Port, 1, 1, 1, otgReadyInvoked,
                                       OnOtgStop, OtgCtx, &otgStopRc) != 0) {
                return phx_dp_res(PHX_EXT_LINK_ERR_OTG_CALLBACK,
                                  PHX_EXT_STAGE_OTG_STOP_CB, (uint32_t)otgStopRc);
            }
            return phx_dp_res(rc, PHX_EXT_STAGE_DIG_FIFO_ENABLE, 0u);
        }
    }

    return phx_dp_res(PHX_EXT_LINK_OK, PHX_EXT_STAGE_COMPLETE, 0u);
}

/* ============================================================================
 * 7. Call 3: PhxExtLinkDisable (Linux v7.3 link_dpms.c:2430,2465-2481 &
 *            dcn31_hwseq.c:562-563 & dce110_hwseq.c:1235 order)
 * ========================================================================== */

PHX_EXT_LINK_RESULT PhxExtLinkDisable(const PHX_EXT_LINK_OPS *Ops,
                                      const PHX_EXT_LINK_PORT *Port,
                                      PHX_EXT_LINK_OTG_STOP_FN OnOtgStop,
                                      void *OtgStopCtx)
{
    uint32_t se;
    uint32_t be;
    uint32_t vidReg;
    uint32_t fifoReg;
    uint32_t steerReg;
    PHX_EXT_LINK_RESULT firstErr;
    PHX_EXT_LINK_RESULT otgStopErr;
    PHX_DP_AUX_SCOPE aux;
    uint8_t pwrD3 = 0x02u;
    int otgStopFailed = 0;
    int rc;

    if (Ops == NULL || Ops->ReadSeg2 == NULL || Ops->WriteSeg2 == NULL ||
        OnOtgStop == NULL) {
        return phx_dp_res(PHX_EXT_LINK_ERR_ARGS, PHX_EXT_STAGE_VALIDATE_PORT, 0u);
    }
    rc = phx_dp_validate_port(Port);
    if (rc != PHX_EXT_LINK_OK) {
        return phx_dp_res(rc, PHX_EXT_STAGE_VALIDATE_PORT, 0u);
    }

    firstErr = phx_dp_res(PHX_EXT_LINK_OK, PHX_EXT_STAGE_COMPLETE, 0u);
    otgStopErr = phx_dp_res(PHX_EXT_LINK_OK, PHX_EXT_STAGE_COMPLETE, 0u);
    se = Port->StreamEncIndex;
    be = Port->DigBeIndex;
    vidReg = phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL);
    fifoReg = phx_dp_dig_reg(se, BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0);
    steerReg = phx_dp_dig_reg(se, BC250_PHX_DCN314_DP0_DP_STEER_FIFO);

    /* (a) Blank stream at next VBlank (DP_VID_STREAM_DIS_DEFER = 2, 102 ms max
     *     wait matching Linux enc1_stream_encoder_dp_blank), reset STEER_FIFO,
     *     and disable DIG_FIFO_ENABLE while OTG and DP_DTO are still ticking. */
    rc = phx_dp_reg2_update(Ops, vidReg, BC250_PHX_DCN314_DP_VID_STREAM_DIS_DEFER_MASK,
                            (2u << BC250_PHX_DCN314_DP_VID_STREAM_DIS_DEFER_SHIFT));
    if (rc == PHX_EXT_LINK_OK) {
        rc = phx_dp_reg2_update(Ops, vidReg, BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK, 0u);
    }
    if (rc == PHX_EXT_LINK_OK) {
        rc = phx_dp_poll_reg2_bit(Ops, vidReg, BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK,
                                  0u, PHX_DP_BLANK_POLL_US);
    }
    if (rc != PHX_EXT_LINK_OK && firstErr.Status == PHX_EXT_LINK_OK) {
        firstErr = phx_dp_res(rc, PHX_EXT_STAGE_STREAM_BLANK, 0u);
    }

    rc = phx_dp_reg2_update(Ops, steerReg, BC250_PHX_DCN314_DP_STEER_FIFO_RESET_MASK,
                            BC250_PHX_DCN314_DP_STEER_FIFO_RESET_MASK);
    if (rc == PHX_EXT_LINK_OK) {
        rc = phx_dp_reg2_update(Ops, fifoReg, BC250_PHX_DCN314_DIG_FIFO_ENABLE_MASK, 0u);
    }
    if (rc != PHX_EXT_LINK_OK && firstErr.Status == PHX_EXT_LINK_OK) {
        firstErr = phx_dp_res(rc, PHX_EXT_STAGE_DIG_FIFO_DISABLE, 0u);
    }

    /* (b) Stop OTG via caller-owned OnOtgStop strictly while DP_DTO is still
     *     enabled (Linux dcn31_hwseq.c:562-563). If OnOtgStop fails, keep
     *     DP_DTO enabled so the caller never gates pixel clock under a live OTG. */
    if (OnOtgStop != NULL) {
        int cbRc = OnOtgStop(OtgStopCtx);
        if (cbRc != 0) {
            otgStopFailed = 1;
            otgStopErr = phx_dp_res(PHX_EXT_LINK_ERR_OTG_CALLBACK,
                                    PHX_EXT_STAGE_OTG_STOP_CB, (uint32_t)cbRc);
        }
    }

    /* (c) DPCD D3 (tolerate AUX NACK on hot-unplug) + PHY disable via DMUB +
     *     clear DP_LINK_TRAINING_COMPLETE BEFORE disconnecting FE/BE so DP 1.x
     *     SST never exposes TPS1 to the sink (Linux link_dpms.c:2468-2475). */
    if (phx_dp_aux_scope_open(&aux, Ops, Port->AuxEngine) == PHX_EXT_LINK_OK) {
        (void)phx_dp_dpcd_write(&aux, PHX_DPCD_SET_POWER, &pwrD3, 1u);
        phx_dp_aux_scope_close(&aux);
    }
    rc = phx_dp_disable_phy_dmub(Ops, Port);
    if (rc != PHX_EXT_LINK_OK && firstErr.Status == PHX_EXT_LINK_OK) {
        firstErr = phx_dp_res(rc, PHX_EXT_STAGE_PHY_DISABLE, 0u);
    }
    rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(be, BC250_PHX_DCN314_DP0_DP_LINK_CNTL),
                            BC250_PHX_DCN314_DP_LINK_TRAINING_COMPLETE_MASK, 0u);
    if (rc != PHX_EXT_LINK_OK && firstErr.Status == PHX_EXT_LINK_OK) {
        firstErr = phx_dp_res(rc, PHX_EXT_STAGE_PHY_DISABLE, 0u);
    }

    /* (d) Disconnect DIG FE from BE (Linux dce110_hwseq.c:1235). */
    rc = phx_dp_reg2_update(Ops, phx_dp_dig_reg(be, BC250_PHX_DCN314_DIG0_DIG_BE_CNTL),
                            ((1u << se) << BC250_PHX_DCN314_DIG_BE_FE_SOURCE_SELECT_SHIFT), 0u);
    if (rc != PHX_EXT_LINK_OK && firstErr.Status == PHX_EXT_LINK_OK) {
        firstErr = phx_dp_res(rc, PHX_EXT_STAGE_DISCONNECT_FE_BE, 0u);
    }

    /* (e) Disable DP_DTO on OTG1..3 (DMU seg1; never Pipe 0) ONLY after
     *     OnOtgStop succeeded. */
    if (otgStopFailed == 0) {
        rc = phx_dp_disable_dp_dto(Ops, Port);
        if (rc != PHX_EXT_LINK_OK && firstErr.Status == PHX_EXT_LINK_OK) {
            firstErr = phx_dp_res(rc, PHX_EXT_STAGE_PIXCLK_DISABLE, Port->OtgIndex);
        }
    }

    return (otgStopFailed != 0) ? otgStopErr : firstErr;
}

/* ============================================================================
 * 8. Call 4: PhxExtLinkHandleHpd (ESI DPCD >= 1.4, SINK_COUNT, D3, CP_IRQ W1C)
 * ========================================================================== */

PHX_EXT_LINK_RESULT PhxExtLinkHandleHpd(const PHX_EXT_LINK_OPS *Ops,
                                        const PHX_EXT_LINK_PORT *Port,
                                        const PHX_EXT_LINK_SINK *Sink,
                                        const PHX_EXT_LINK_ACTIVE *Active,
                                        PHX_EXT_LINK_HPD_EVENT *OutEvent)
{
    PHX_DP_AUX_SCOPE aux;
    uint8_t buf[14];
    uint8_t powerState = 0x01u;
    uint8_t sinkCount;
    uint8_t irqVec;
    uint8_t laneStatus[3];
    int useEsi;
    int rc;

    if (OutEvent != NULL) {
        memset(OutEvent, 0, sizeof(*OutEvent));
    }
    if (Ops == NULL || Sink == NULL || Active == NULL || OutEvent == NULL ||
        Active->LaneCount == 0u || Active->LaneCount > 4u) {
        return phx_dp_res(PHX_EXT_LINK_ERR_ARGS, PHX_EXT_STAGE_VALIDATE_PORT, 0u);
    }
    rc = phx_dp_validate_port(Port);
    if (rc != PHX_EXT_LINK_OK) {
        return phx_dp_res(rc, PHX_EXT_STAGE_VALIDATE_PORT, 0u);
    }

    rc = phx_dp_aux_scope_open(&aux, Ops, Port->AuxEngine);
    if (rc != PHX_EXT_LINK_OK) {
        return phx_dp_res(rc, PHX_EXT_STAGE_HPD_READ_STATUS, 0u);
    }

    /* Matches Linux link_dp_irq_handler.c:408: read 0x2002..0x200F iff DPCD >= 1.4. */
    useEsi = (Sink->DpcdRev >= 0x14u) ? 1 : 0;
    memset(buf, 0, sizeof(buf));
    if (useEsi != 0) {
        rc = phx_dp_dpcd_read(&aux, PHX_DPCD_SINK_COUNT_ESI, buf, 14u);
        if (rc != PHX_EXT_LINK_OK) {
            phx_dp_aux_scope_close(&aux);
            return phx_dp_res(rc, PHX_EXT_STAGE_HPD_READ_STATUS, 0u);
        }
        sinkCount = phx_dp_decode_sink_count(buf[0]);
        irqVec = buf[1];
        laneStatus[0] = buf[10];
        laneStatus[1] = buf[11];
        laneStatus[2] = buf[12];
    } else {
        rc = phx_dp_dpcd_read(&aux, PHX_DPCD_SINK_COUNT, buf, 6u);
        if (rc != PHX_EXT_LINK_OK) {
            phx_dp_aux_scope_close(&aux);
            return phx_dp_res(rc, PHX_EXT_STAGE_HPD_READ_STATUS, 0u);
        }
        sinkCount = phx_dp_decode_sink_count(buf[0]);
        irqVec = buf[1];
        laneStatus[0] = buf[2];
        laneStatus[1] = buf[3];
        laneStatus[2] = buf[4];
    }

    /* Check sink power state (DPCD 0x600; Linux link_dp_irq_handler.c:106-117).
     * Legacy sinks that NACK 0x600 are treated as D0 (0x01). */
    (void)phx_dp_dpcd_read(&aux, PHX_DPCD_SET_POWER, &powerState, 1u);

    OutEvent->SinkCount = sinkCount;
    OutEvent->IrqVector = irqVec;
    OutEvent->LaneStatus[0] = laneStatus[0];
    OutEvent->LaneStatus[1] = laneStatus[1];
    OutEvent->LaneStatus[2] = laneStatus[2];
    OutEvent->PowerState = powerState;

    if (Sink->IsBranch != 0u && sinkCount != Sink->SinkCount) {
        OutEvent->Action = PHX_EXT_HPD_SINK_COUNT_CHANGED;
    } else if ((powerState & 0x07u) != 0x01u) {
        OutEvent->Action = PHX_EXT_HPD_SINK_ASLEEP;
    } else if (!phx_dp_lanes_eq_done(laneStatus, Active->LaneCount)) {
        OutEvent->Action = PHX_EXT_HPD_RETRAIN_NEEDED;
    } else if ((irqVec & 0x04u) != 0u) {
        /* W1C-clear CP_IRQ on locked lanes without touching HDCP DPCD (0x68000..0x69FFF). */
        uint8_t cpBit = 0x04u;
        uint32_t irqAddr = (useEsi != 0)
                               ? PHX_DPCD_DEVICE_SERVICE_IRQ_ESI0
                               : PHX_DPCD_DEVICE_SERVICE_IRQ_VECTOR;
        (void)phx_dp_dpcd_write(&aux, irqAddr, &cpBit, 1u);
        OutEvent->Action = PHX_EXT_HPD_CP_IGNORED;
    } else {
        OutEvent->Action = PHX_EXT_HPD_NONE;
    }

    phx_dp_aux_scope_close(&aux);
    return phx_dp_res(PHX_EXT_LINK_OK, PHX_EXT_STAGE_COMPLETE, (uint32_t)OutEvent->Action);
}
