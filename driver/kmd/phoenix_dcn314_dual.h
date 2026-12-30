/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_dcn314_dual.h - pure-C DCN 3.1.4 Pipe 1 / OTG 1
 * external DisplayPort bring-up, retained Pipe 0 compatibility gate,
 * transactional rollback with COMPBUF/SMU baseline restore, teardown,
 * and Pipe 1 flip / scanout / pending / scanline hardware helpers.
 *
 * Isolates all Pipe 1 / OTG 1 hardware transitions from Pipe 0 / eDP:
 * zero writes to HUBP0, OTG0, DIG0, DET0, DOMAIN0, or MPCC0/MPC_OUT0.
 * Zero WDK headers so the exact same translation unit runs in WDK /kernel
 * and host real-wiring / mocked-MMIO tests.
 */
#ifndef BC250_PHOENIX_DCN314_DUAL_H
#define BC250_PHOENIX_DCN314_DUAL_H

#include "nagi_phx_dcn314_api.h"
#include "phoenix_dcn314_ext_link.h"
#include "phoenix_dcn314_regs.h"
#include "phoenix_route_alloc.h"

#if defined(__cplusplus)
extern "C" {
#endif

/* Status codes returned by Pipe 1 bring-up, teardown, and readback helpers. */
#define PHX_DUAL_OK                        0
#define PHX_DUAL_ERR_INVALID              (-1)
#define PHX_DUAL_ERR_MMIO                 (-2)
#define PHX_DUAL_ERR_UNBOUNDED            (-3)
#define PHX_DUAL_ERR_ROUTE                (-4)
#define PHX_DUAL_ERR_DML                  (-5)
#define PHX_DUAL_ERR_SMU                  (-6)
#define PHX_DUAL_ERR_POWER_GATE           (-7)
#define PHX_DUAL_ERR_CRB                  (-8)
#define PHX_DUAL_ERR_DP                   (-9)
#define PHX_DUAL_ERR_MPC                  (-10)
#define PHX_DUAL_ERR_OTG                  (-11)
#define PHX_DUAL_ERR_PANEL_INCOMPAT       (-12)
#define PHX_DUAL_ERR_BUSY                 (-13)

/* Linux dcn314_clk_mgr.c:286 minimum global DPPCLK floor (100 MHz). */
#define PHX_DUAL_MIN_DPPCLK_KHZ            100000u

/* Bitmask of hardware stages completed on Pipe 1 (used for reverse rollback). */
#define PHX_DUAL_STAGE_DOMAIN1             0x0001u
#define PHX_DUAL_STAGE_DET1                0x0002u
#define PHX_DUAL_STAGE_DCCG1               0x0004u
#define PHX_DUAL_STAGE_DP_STREAM           0x0008u
#define PHX_DUAL_STAGE_HUBP1               0x0010u
#define PHX_DUAL_STAGE_MPC1                0x0020u
#define PHX_DUAL_STAGE_OTG1                0x0040u
#define PHX_DUAL_STAGE_ROUTE               0x0080u
#define PHX_DUAL_STAGE_SMU_CLOCKS          0x0100u
#define PHX_DUAL_STAGE_COMPBUF             0x0200u

/* Distinct wrapper type for decoded DCHUBBUB DLG reference clock (12/24 MHz).
 * Prevents accidental assignment of DPREFCLK (600 MHz) at compile time. */
typedef struct _PHX_DCHUB_REFCLK_KHZ {
    uint32_t Khz;
} PHX_DCHUB_REFCLK_KHZ;

BC250_PHX_DCN314_INLINE PHX_DCHUB_REFCLK_KHZ
PhxDchubRefclkFromGlobalTimer(uint32_t GlobalTimerCntl)
{
    PHX_DCHUB_REFCLK_KHZ r;
    r.Khz = Bc250PhxDcn314DecodeDchubRefclkKhz(GlobalTimerCntl);
    return r;
}

/* Exact failing check ID reported by Pipe 0 compatibility verification. */
typedef enum _PHX_DUAL_COMPAT_REASON {
    PHX_DUAL_COMPAT_OK = 0,
    PHX_DUAL_COMPAT_DET0_OR_UNBOUNDED = 1,
    PHX_DUAL_COMPAT_HUBP0_CNTL = 2,
    PHX_DUAL_COMPAT_REQ_SIZE = 3,
    PHX_DUAL_COMPAT_VSTARTUP = 4,
    PHX_DUAL_COMPAT_REF_TO_PIX = 5,
    PHX_DUAL_COMPAT_GLOBAL_TTU_VBLANK = 6,
    PHX_DUAL_COMPAT_SURF0_TTU_DELIV = 7,
    PHX_DUAL_COMPAT_WM_INVALID = 8,
    PHX_DUAL_COMPAT_DPPCLK0_DTO_PARAM = 9,
    PHX_DUAL_COMPAT_DPPCLK0_DTO_UNDERCLOCK = 10
} PHX_DUAL_COMPAT_REASON;

typedef struct _PHX_DUAL_COMPAT_DIAG {
    uint32_t Reason;
    uint32_t LiveVal;
    uint32_t ReqVal;
    uint32_t VstartupRaw;
    uint32_t VstartupLive;
    uint32_t VstartupReq;
    uint32_t DtoCtrl;
    uint32_t Dto0Param;
    uint32_t BaseDppclkKhz;
    uint32_t Pipe0DppclkKhz;
    uint32_t WmSel;
    uint32_t UrgWm;
    uint32_t DramWm;
} PHX_DUAL_COMPAT_DIAG;

/* HUBP stores ARGB8888 pitch in pixels minus one. Validate before any
 * clone member writes so the two pipes cannot accept different strides. */
BC250_PHX_DCN314_INLINE int
PhxDualPitchFits(uint32_t Width, uint32_t PitchBytes)
{
    return Width != 0u && Width <= PitchBytes / 4u && (PitchBytes & 0xFFu) == 0u &&
           PitchBytes / 4u <= BC250_PHX_DCN314_SURFACE_PITCH_MASK + 1u;
}

/* Single explicit lifecycle state for Pipe 1 (zero scattered paired booleans). */
typedef enum _PHX_EXT_STATE {
    PHX_EXT_STATE_IDLE = 0,
    PHX_EXT_STATE_CONNECTED = 1,
    PHX_EXT_STATE_ACTIVE = 2,
    PHX_EXT_STATE_FAULT = 3
} PHX_EXT_STATE;

typedef struct _PHX_DUAL_OPS {
    void *Ctx;
    int (*ReadSeg1)(void *Ctx, uint32_t RegOff, uint32_t *OutVal);
    int (*WriteSeg1)(void *Ctx, uint32_t RegOff, uint32_t Val);
    int (*ReadSeg2)(void *Ctx, uint32_t RegOff, uint32_t *OutVal);
    int (*WriteSeg2)(void *Ctx, uint32_t RegOff, uint32_t Val);
    int (*ReadSeg3)(void *Ctx, uint32_t RegOff, uint32_t *OutVal);
    int (*WriteSeg3)(void *Ctx, uint32_t RegOff, uint32_t Val);
    void (*StallUs)(void *Ctx, uint32_t Usec);
    int (*SmuSetClocks)(void *Ctx,
                        uint32_t DispclkKhz,
                        uint32_t DcfclkKhz,
                        uint32_t DppclkKhz,
                        uint32_t *OutActualDispKhz,
                        uint32_t *OutActualDcfKhz,
                        uint32_t *OutActualDppKhz);
    int (*DmlCalcPipesRegs)(void *Ctx,
                            const NagiPhxDmlPipesIn *In,
                            PHX_DCHUB_REFCLK_KHZ DchubRefclk,
                            NagiPhxDmlPipesOut *Out,
                            NagiPhxDmlRqDlgTtu *OutPipeRegs);
    /* Four-call external link boundary (phoenix_dcn314_ext_link.h). */
    PHX_EXT_LINK_OPS LinkOps;
    PHX_EXT_LINK_RESULT (*LinkProbe)(const PHX_EXT_LINK_OPS *Ops,
                                     const PHX_EXT_LINK_PORT *Port,
                                     PHX_EXT_LINK_SINK *OutSink,
                                     BC250_EDID_INFO *OutEdidInfo);
    PHX_EXT_LINK_RESULT (*LinkEnable)(const PHX_EXT_LINK_OPS *Ops,
                                      const PHX_EXT_LINK_PORT *Port,
                                      const PHX_EXT_LINK_SINK *Sink,
                                      const PHX_EXT_LINK_TIMING *Timing,
                                      PHX_EXT_LINK_OTG_READY_FN OnOtgReady,
                                      PHX_EXT_LINK_OTG_STOP_FN OnOtgStop,
                                      void *OtgCtx,
                                      PHX_EXT_LINK_ACTIVE *OutActive);
    PHX_EXT_LINK_RESULT (*LinkDisable)(const PHX_EXT_LINK_OPS *Ops,
                                       const PHX_EXT_LINK_PORT *Port,
                                       PHX_EXT_LINK_OTG_STOP_FN OnOtgStop,
                                       void *OtgStopCtx);
    PHX_EXT_LINK_RESULT (*LinkHandleHpd)(const PHX_EXT_LINK_OPS *Ops,
                                         const PHX_EXT_LINK_PORT *Port,
                                         const PHX_EXT_LINK_SINK *Sink,
                                         const PHX_EXT_LINK_ACTIVE *Active,
                                         PHX_EXT_LINK_HPD_EVENT *OutEvent);
} PHX_DUAL_OPS;

typedef struct _PHX_DUAL_BRINGUP_REQ {
    unsigned long TargetId;
    uint32_t SourceId;
    uint64_t AllocSerial;
    uint64_t PrimaryAddr;
    uint32_t PitchBytes;
    uint32_t Width;
    uint32_t Height;
    uint32_t SkipProbe;
    uint32_t StartBlanked;
    PHX_DCHUB_REFCLK_KHZ DchubRefclk;
    PHX_EXT_LINK_PORT Port;
    PHX_EXT_LINK_SINK Sink;
    PHX_EXT_LINK_TIMING Timing;
    NagiPhxDmlModeIn PanelDml;
    /* Optional caller-allocated EDID parse buffer when SkipProbe == 0. */
    BC250_EDID_INFO *ProbeEdidOut;
} PHX_DUAL_BRINGUP_REQ;

typedef struct _PHX_EXT_PIPE {
    PHX_EXT_STATE State;
    uint32_t ActiveStageMask;
    uint32_t LiveDet0Segments;
    uint32_t Det1Segments;
    uint32_t SavedCompbufSegments;
    uint32_t HasSavedCompbuf;
    uint32_t HasBaselineClocks;
    uint32_t BaselineDispclkKhz;
    uint32_t BaselineDcfclkKhz;
    uint32_t BaselineDppclkKhz;
    uint32_t PanelVTotal;
    uint32_t PanelPixelClockKhz;
    uint32_t LastError;
    uint32_t FailedStep;
    PHX_DUAL_COMPAT_DIAG CompatDiag;
    uint32_t StartBlanked;
    uint32_t ExplicitBlanked;
    uint32_t Pipe1Draining;
    uint32_t Hubp1CntlBase;
    unsigned long TargetId;
    uint32_t SourceId;
    uint64_t CurrentAddr;
    uint32_t CurrentPitchBytes;
    uint32_t Width;
    uint32_t Height;
    uint32_t DispclkKhz;
    uint32_t DppclkKhz;
    uint32_t Pipe1DppclkKhz;
    uint32_t DcfclkKhz;
    PHX_EXT_LINK_PORT Port;
    PHX_EXT_LINK_SINK Sink;
    PHX_EXT_LINK_ACTIVE Link;
    PHX_EXT_LINK_TIMING Timing;
    PHX_EXT_LINK_RESULT LastLinkResult;
    PHX_ROUTE_TABLE Routes;
    uint8_t Edid[BC250_EDID_MAX_BYTES];
    uint32_t EdidBytes;
} PHX_EXT_PIPE;

/* Compute SMU DPPCLK floor as max(100000, dppclk_khz, max_i(pipe_dppclk_khz[i])). */
uint32_t PhxDualComputeSmuDppclkKhz(const NagiPhxDmlPipesOut *DmlOut, uint32_t PipeCount);

/* Compute Pipe 1 DPPCLK DTO phase/modulo pair against global RefDppclkKhz
 * matching Linux dccg31_update_dpp_dto (ceiling ratio, modulo 0xFF). */
uint32_t PhxDualEncodeDppDto(uint32_t PipeDppclkKhz, uint32_t RefDppclkKhz);

/* Check that SMU actual frequency meets requested MHz ceiling. */
int PhxDualSmuClockSatisfies(uint32_t RequestedKhz, uint32_t ActualKhz);

/* Compare two exact validated external stream timings (1 = identical, 0 = differs). */
int PhxDualTimingEquals(const PHX_EXT_LINK_TIMING *A, const PHX_EXT_LINK_TIMING *B);

/* Return a stable ASCII name for a PHX_DUAL_COMPAT_REASON code. */
const char *PhxDualCompatReasonName(uint32_t Reason);

/* Read-only startup probe of live Pipe 0 compatibility against 1-pipe panel
 * DML baseline (zero register writes). Populates OutDiag with live GOP
 * register snapshot (VSTARTUP, DPPCLK0_DTO, ARB WM) and exact failing check. */
int PhxDualProbePipe0Compat(const PHX_DUAL_OPS *Ops,
                            PHX_DCHUB_REFCLK_KHZ DchubRefclk,
                            const NagiPhxDmlModeIn *PanelDml,
                            PHX_DUAL_COMPAT_DIAG *OutDiag);

/* Reset PHX_EXT_PIPE state cleanly. */
void PhxDualPipeInit(PHX_EXT_PIPE *Pipe);

/* Execute Pipe 1 / OTG 1 bring-up with retained Pipe 0 compatibility gate and
 * automatic Pipe-1-only reverse rollback (restoring COMPBUF and SMU baseline)
 * on any step failure. Never writes Pipe 0 / OTG 0 / eDP. */
int PhxDualBringUpPipe1(const PHX_DUAL_OPS *Ops,
                        const PHX_ROUTE_CAPS *Caps,
                        PHX_EXT_PIPE *Pipe,
                        const PHX_DUAL_BRINGUP_REQ *Req);

/* Tear down Pipe 1 / OTG 1 cleanly in reverse order, restoring COMPBUF and
 * single-panel SMU baseline clocks and propagating any stage or restore error.
 * Never writes Pipe 0 / OTG 0 / eDP DIG 0 / DET0 / DOMAIN0 / MPCC0. */
int PhxDualTeardownPipe1(const PHX_DUAL_OPS *Ops, PHX_EXT_PIPE *Pipe);

/* Program a 4 KiB-aligned GPU MC primary address on HUBP1 without touching HUBP0.
 * If Pipe started blanked, the first valid flip also clears HUBP1_BLANK_EN. */
int PhxDualFlipPipe1(const PHX_DUAL_OPS *Ops,
                     PHX_EXT_PIPE *Pipe,
                     uint64_t CardAddress,
                     uint32_t PitchBytes,
                     int Immediate);

/* Blank or unblank HUBP1 without touching Pipe 0 / HUBP0. */
int PhxDualSetBlankPipe1(const PHX_DUAL_OPS *Ops, PHX_EXT_PIPE *Pipe, int Blank);

/* Begin a Pipe 1 DMA drain under DIRQL synchronization: blank HUBP1, disable
 * TTU, increment Pipe1Draining, and clear CurrentAddr so concurrent flips fail
 * closed with PHX_DUAL_ERR_BUSY until PhxDualEndDrainPipe1Locked. */
int PhxDualBeginDrainPipe1Locked(const PHX_DUAL_OPS *Ops,
                                 PHX_EXT_PIPE *Pipe,
                                 int *OutArmed);

/* Poll HUBP1_NO_OUTSTANDING_REQ at PASSIVE_LEVEL (up to 50 ms) using strictly
 * read-only MMIO with zero writes to Pipe or hardware. */
int PhxDualPollDrainPipe1Passive(const PHX_DUAL_OPS *Ops,
                                 const PHX_EXT_PIPE *Pipe);

/* Finish a Pipe 1 DMA drain under DIRQL synchronization by decrementing
 * Pipe1Draining while keeping StartBlanked set until the next valid flip. */
void PhxDualEndDrainPipe1Locked(PHX_EXT_PIPE *Pipe);

/* Read HUBPREQ1 paired EARLIEST_INUSE (VMID == 0, VRAM bounds checked). */
int PhxDualReadScanoutAddressPipe1(const PHX_DUAL_OPS *Ops,
                                   const PHX_EXT_PIPE *Pipe,
                                   uint64_t VramMcBase,
                                   uint64_t VramLength,
                                   uint64_t *OutCardAddress);

/* Return 0 iff HUBPREQ1 FLIP_PENDING == 0 AND EARLIEST_INUSE == RequestedAddress;
 * return 1 if still pending or any read fails. */
int PhxDualFlipPendingPipe1(const PHX_DUAL_OPS *Ops,
                            const PHX_EXT_PIPE *Pipe,
                            uint64_t VramMcBase,
                            uint64_t VramLength,
                            uint64_t RequestedAddress);

/* Return 1 if HUBP1_BLANK_EN is set, 0 if unblanked, -1 if inactive/read error. */
int PhxDualPlaneBlankedPipe1(const PHX_DUAL_OPS *Ops,
                             const PHX_EXT_PIPE *Pipe);

/* Read OTG1 vertical beam position against OTG1 V_TOTAL / V_BLANK_START_END. */
int PhxDualReadScanLinePipe1(const PHX_DUAL_OPS *Ops,
                             const PHX_EXT_PIPE *Pipe,
                             int *OutInBlank,
                             uint32_t *OutScanLine);

#if defined(__cplusplus)
}
#endif

#endif /* BC250_PHOENIX_DCN314_DUAL_H */
