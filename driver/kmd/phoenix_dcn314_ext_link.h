/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_dcn314_ext_link.h - shared four-call boundary between the
 * Phoenix DCN 3.1.4 external DP / USB-C link+transmitter module and the
 * dual-pipe / VidPN / KMD display module.
 *
 * Pure C, zero WDK headers, zero file-scope mutable globals. Every call
 * returns an explicit PHX_EXT_LINK_RESULT containing both Status and the exact
 * Stage reached (or failed).
 *
 * Companion cross-module contracts (outside the 4 link calls):
 *   1. DMUB CW4 mapping: NagiPhxDmubInbox1 renames cw4_base to
 *      dmcub_inbox1_base and provides nagi_phx_dmub_inbox1_mc_addr(...) so KMD
 *      computes ringMc without adding 0x64000000.
 *   2. DMUB clock notification: nagi_phx_dmub_clk_mgr_notify_clocks(...) sends
 *      DMUB_CMD__CLK_MGR (73) / DMUB_CMD__CLK_MGR_NOTIFY_CLOCKS (0).
 *   3. SMU display clocks: PhoenixDcn314SmuSetHardMinDcfclkKhz (0x07),
 *      PhoenixDcn314SmuSetDispclkKhz (0x04), PhoenixDcn314SmuSetDppclkKhz (0x06)
 *      enforce the explicit allow-list in docs/hardware.md under a per-adapter
 *      PASSIVE_LEVEL lock; opcodes 0x09 and 0x16 are removed.
 */
#ifndef BC250_PHOENIX_DCN314_EXT_LINK_H
#define BC250_PHOENIX_DCN314_EXT_LINK_H

#if defined(_KERNEL_MODE) && defined(_MSC_VER) && !defined(__clang__)
#include <stddef.h>
#else
#include <stddef.h>
#include <stdint.h>
#endif

#include "../phoenix/include/nagi_phx_dcn314_api.h"
#include "display_io.h"
#include "edid.h"
#include "phoenix_ports.h"

#if defined(__cplusplus)
extern "C" {
#endif

/* Status codes returned inside PHX_EXT_LINK_RESULT.Status (0 = success). */
#define PHX_EXT_LINK_OK                  0
#define PHX_EXT_LINK_ERR_ARGS           (-1)
#define PHX_EXT_LINK_ERR_PIPE0_FORBIDDEN (-2)
#define PHX_EXT_LINK_ERR_DPIA_UNSUP     (-3)
#define PHX_EXT_LINK_ERR_IO             (-4)
#define PHX_EXT_LINK_ERR_AUX            (-5)
#define PHX_EXT_LINK_ERR_NOT_DP_ALT     (-6)
#define PHX_EXT_LINK_ERR_NO_SINK        (-7)
#define PHX_EXT_LINK_ERR_BANDWIDTH      (-8)
#define PHX_EXT_LINK_ERR_PCON_LIMIT     (-9)
#define PHX_EXT_LINK_ERR_TRAIN_CR       (-10)
#define PHX_EXT_LINK_ERR_TRAIN_EQ       (-11)
#define PHX_EXT_LINK_ERR_LINK_LOSS      (-12)
#define PHX_EXT_LINK_ERR_TIMEOUT        (-13)
#define PHX_EXT_LINK_ERR_DMUB           (-14)
#define PHX_EXT_LINK_ERR_OTG_CALLBACK   (-15)

/* Exact stage reached (or where failure stopped) across the 4 link calls. */
typedef enum _PHX_EXT_LINK_STAGE {
    PHX_EXT_STAGE_NONE = 0,
    PHX_EXT_STAGE_VALIDATE_PORT = 1,
    PHX_EXT_STAGE_USBC_ALT_QUERY = 2,
    PHX_EXT_STAGE_LTTPR_CONFIG = 3,
    PHX_EXT_STAGE_DPCD_PROBE = 4,
    PHX_EXT_STAGE_SINK_COUNT = 5,
    PHX_EXT_STAGE_PCON_CAPS = 6,
    PHX_EXT_STAGE_EDID_PROBE = 7,
    PHX_EXT_STAGE_BW_ADMISSION = 8,
    PHX_EXT_STAGE_PIXCLK_DP_DTO = 9,
    PHX_EXT_STAGE_PHY_ENABLE = 10,
    PHX_EXT_STAGE_TRAIN_CR = 11,
    PHX_EXT_STAGE_TRAIN_EQ = 12,
    PHX_EXT_STAGE_TRAIN_PASSTHROUGH = 13,
    PHX_EXT_STAGE_STREAM_ATTRS = 14,
    PHX_EXT_STAGE_OTG_READY_CB = 15,
    PHX_EXT_STAGE_STREAM_UNBLANK = 16,
    PHX_EXT_STAGE_DIG_FIFO_ENABLE = 17,
    PHX_EXT_STAGE_STREAM_BLANK = 18,
    PHX_EXT_STAGE_DIG_FIFO_DISABLE = 19,
    PHX_EXT_STAGE_DISCONNECT_FE_BE = 20,
    PHX_EXT_STAGE_SINK_D3 = 21,
    PHX_EXT_STAGE_PHY_DISABLE = 22,
    PHX_EXT_STAGE_PIXCLK_DISABLE = 23,
    PHX_EXT_STAGE_HPD_READ_STATUS = 24,
    PHX_EXT_STAGE_HPD_CLASSIFIED = 25,
    PHX_EXT_STAGE_COMPLETE = 26,
    PHX_EXT_STAGE_OTG_STOP_CB = 27
} PHX_EXT_LINK_STAGE;

typedef struct _PHX_EXT_LINK_RESULT {
    int Status;               /* PHX_EXT_LINK_OK or negative PHX_EXT_LINK_ERR_* */
    PHX_EXT_LINK_STAGE Stage; /* Last stage reached (or failing stage) */
    uint32_t Detail;          /* Optional sub-code (DPCD status / reg / cb rc) */
} PHX_EXT_LINK_RESULT;

/* Short-HPD classification returned by PhxExtLinkHandleHpd. */
typedef enum _PHX_EXT_HPD_ACTION {
    PHX_EXT_HPD_NONE = 0,
    PHX_EXT_HPD_CP_IGNORED = 1,          /* CP_IRQ on locked lanes; zero HDCP DPCD */
    PHX_EXT_HPD_RETRAIN_NEEDED = 2,      /* Lane lock lost while sink in D0 */
    PHX_EXT_HPD_SINK_COUNT_CHANGED = 3,  /* Downstream plug/unplug behind branch */
    PHX_EXT_HPD_SINK_ASLEEP = 4          /* Sink in D3 (DPCD 0x600 != D0) */
} PHX_EXT_HPD_ACTION;

typedef struct _PHX_EXT_LINK_HPD_EVENT {
    PHX_EXT_HPD_ACTION Action;
    uint8_t SinkCount;
    uint8_t IrqVector;
    uint8_t LaneStatus[3];
    uint8_t PowerState;
} PHX_EXT_LINK_HPD_EVENT;

/* Hardware I/O callbacks provided by KMD or host test harness.
 * All calls run at PASSIVE_LEVEL; SleepUs (when non-NULL) yields for >= 1 ms
 * waits so KMD never spins KeStallExecutionProcessor for multi-ms polls. */
typedef struct _PHX_EXT_LINK_OPS {
    void *Ctx;
    int (*ReadSeg1)(void *Ctx, uint32_t RegOff, uint32_t *OutVal);
    int (*WriteSeg1)(void *Ctx, uint32_t RegOff, uint32_t Val);
    int (*ReadSeg2)(void *Ctx, uint32_t RegOff, uint32_t *OutVal);
    int (*WriteSeg2)(void *Ctx, uint32_t RegOff, uint32_t Val);
    void (*StallUs)(void *Ctx, uint32_t Usec);
    void (*SleepUs)(void *Ctx, uint32_t Usec);
    int (*DmubDig1Transmitter)(void *Ctx, const NagiPhxDmubDig1TransmitterCmd *Cmd);
    int (*DmubQueryDpAlt)(void *Ctx, uint8_t PhyId, NagiPhxDmubQueryDpAltReply *OutReply);
    /* Optional direct DPCD transport for unit tests; NULL uses dpaux.c on AuxPath. */
    int (*DpcdRead)(void *Ctx, uint32_t Addr, uint8_t *Buf, uint32_t Len);
    int (*DpcdWrite)(void *Ctx, uint32_t Addr, const uint8_t *Buf, uint32_t Len);
    BC250_AUX_PATH *AuxPath;
} PHX_EXT_LINK_OPS;

/* External port descriptor (strictly Pipe 1+ / UNIPHY B..E; Pipe 0 & DPIA fail closed). */
typedef struct _PHX_EXT_LINK_PORT {
    uint32_t AuxEngine;       /* 1..4 (DP_AUX1..4 / DDC2..5; 0 forbidden) */
    uint32_t PhyId;           /* 1..4 (UNIPHYB..E; 0 forbidden) */
    uint32_t DigBeIndex;      /* 1..4 (DIG1..4 backend; 0 forbidden) */
    uint32_t StreamEncIndex;  /* 1..4 (DIG1..4 frontend / DP1..4; 0 forbidden) */
    uint32_t HpdEngine;       /* 1..4 (HPD1..4; 0 forbidden) */
    uint32_t OtgIndex;        /* 1..3 (OTG1..3; 0 forbidden) */
    uint32_t ConnectorObjId;  /* AtomBIOS connector object ID (low byte) */
    uint32_t EncoderObjId;    /* AtomBIOS encoder object ID (low byte) */
    uint32_t EncoderCaps;     /* PHX_PORT_USB_C etc. */
    uint32_t IsUsb4Dpia;      /* Non-zero => fail closed (PHX_EXT_LINK_ERR_DPIA_UNSUP) */
    uint32_t MaxLanes;        /* 1, 2, or 4 (0 => default 4) */
    uint32_t MaxLinkRate;     /* DP link rate code 0x06/0x0A/0x14/0x1E (0 => HBR3) */
} PHX_EXT_LINK_PORT;

typedef struct _PHX_EXT_LINK_ALT_INFO {
    uint32_t Queried;
    uint32_t IsUsb;
    uint32_t IsDpAltDisable;
    uint32_t IsDp4;
    uint32_t ClampedMaxLanes;
} PHX_EXT_LINK_ALT_INFO;

/* Probed sink / branch / LTTPR / USB-C Alt-Mode capabilities. */
typedef struct _PHX_EXT_LINK_SINK {
    uint8_t DpcdRev;               /* Extended 0x2200 rev when ExtendedRxCap == 1 */
    uint8_t MaxLinkRate;           /* Clamped by LTTPR caps when present */
    uint8_t MaxLaneCount;          /* Clamped by LTTPR and USB-C Alt caps */
    uint8_t EnhancedFraming;
    uint8_t Tps3Supported;
    uint8_t Tps4Supported;
    uint8_t TrainingRdInterval;
    uint8_t ExtendedRxCap;
    uint8_t LttprRev;
    uint8_t LttprCount;            /* Decoded 1..8 from one-hot 0xF0002 (0 = none) */
    uint8_t LttprTransparentSet;
    uint8_t SinkCount;             /* Decoded from DPCD 0x0200 / 0x2002 */
    uint8_t IsBranch;              /* DPCD 0x0005 bit 0 (DOWNSTREAMPORT_PRESENT) */
    uint8_t BranchMaxBpc;          /* 0 = unspecified, else 8/10/12/16 */
    uint8_t EdidValid;
    uint8_t Reserved;
    uint32_t BranchMaxTmdsClockKhz;/* 0 = unspecified, else det_caps[1] * 2500 kHz */
    PHX_EXT_LINK_ALT_INFO AltInfo;
    uint32_t EdidBytes;
    uint8_t Edid[BC250_EDID_MAX_BYTES];
} PHX_EXT_LINK_SINK;

/* Exact validated stream timing (carried unmodified from VidPN validation). */
typedef struct _PHX_EXT_LINK_TIMING {
    uint32_t PixelClockKhz;
    uint32_t DpDtoRefclkKhz;  /* DPREFCLK (SSC-adjusted if SPLL SSC on); 0 => 600000 */
    uint32_t HActive;
    uint32_t HTotal;
    uint32_t HBlankStart;
    uint32_t HBlankEnd;       /* OTG_H_BLANK_END (h_sync_width + h_back_porch) */
    uint32_t HSyncWidth;
    uint32_t HSyncPolNeg;
    uint32_t VActive;
    uint32_t VTotal;
    uint32_t VBlankStart;
    uint32_t VBlankEnd;       /* OTG_V_BLANK_END (v_sync_width + v_back_porch) */
    uint32_t VSyncWidth;
    uint32_t VSyncPolNeg;
    uint32_t Bpc;             /* 8 or 10 (0 => 8; any other value rejected) */
    uint32_t OdmCombine;      /* 0 = 1:1 (K2=DIV_BY_4), 1 = 2:1 ODM (K2=DIV_BY_2) */
} PHX_EXT_LINK_TIMING;

/* Active trained link state returned by PhxExtLinkEnable. */
typedef struct _PHX_EXT_LINK_ACTIVE {
    uint8_t LinkRate;
    uint8_t LaneCount;
    uint8_t EnhancedFraming;
    uint8_t UsedTps;
    uint8_t UniformVoltSwing; /* Uniform VS across all active lanes (maximize_lane_settings) */
    uint8_t UniformPreEmph;   /* Uniform PE across all active lanes (maximize_lane_settings) */
    uint8_t Reserved[2];
    uint32_t CrRetries;
    uint32_t EqRetries;
    uint32_t FallbackSteps;
} PHX_EXT_LINK_ACTIVE;

/* Callback invoked by PhxExtLinkEnable AFTER DP_DTO pixel clock, link training,
 * and DP stream attributes are ready, and BEFORE DP_VID_STREAM_ENABLE /
 * enc314_enable_fifo unblanking. Allows the caller (phoenix_dcn314_dual.c) to
 * bring up HUBP1/MPC1/OTG1 against the live DP_DTO1 clock before unblanking.
 * Return 0 on success; any non-zero code triggers full link rollback. */
typedef int (*PHX_EXT_LINK_OTG_READY_FN)(void *Ctx);

/* Symmetric callback owned by phoenix_dcn314_dual.c to stop OTG1 cleanly while
 * DP_DTO1 is still running (Linux dcn31_hwseq.c:562-563). Must be idempotent:
 * OTG1 is considered already stopped (zero writes) ONLY when BOTH
 * OTG_MASTER_EN == 0 AND OTG_CURRENT_MASTER_EN_STATE == 0. Otherwise (including
 * when OTG_MASTER_EN == 1 while CUR_MASTER_EN == 0 after a timed-out enable),
 * clear OTG_MASTER_EN and wait up to 50 ms (via SleepUs) until BOTH
 * OTG_MASTER_EN == 0 and CUR_MASTER_EN == 0.
 * If OnOtgStop returns non-zero, PhxExtLinkDisable / PhxExtLinkEnable rollback
 * MUST leave DP_DTO enabled and return PHX_EXT_LINK_ERR_OTG_CALLBACK at
 * PHX_EXT_STAGE_OTG_STOP_CB so the caller enters uncertain/fault state. */
typedef int (*PHX_EXT_LINK_OTG_STOP_FN)(void *Ctx);

/* 1. Probe external monitor (USB-C Alt, LTTPR, DPCD + 0x2200, SINK_COUNT, PCON, EDID).
 *    OutEdidInfo must be caller-allocated (heap in KMD) to avoid >3 KiB stack locals. */
PHX_EXT_LINK_RESULT PhxExtLinkProbe(const PHX_EXT_LINK_OPS *Ops,
                                    const PHX_EXT_LINK_PORT *Port,
                                    PHX_EXT_LINK_SINK *OutSink,
                                    BC250_EDID_INFO *OutEdidInfo);

/* 2. Enable external link + stream for exact validated timing (DP_DTO, PHY, CR/EQ
 *    with uniform VS/PE, stream attrs, optional OnOtgReady hook, unblank + DIG FIFO).
 *    Callback pair contract: if OnOtgReady != NULL and OnOtgStop == NULL, reject
 *    upfront with PHX_EXT_LINK_ERR_ARGS at PHX_EXT_STAGE_VALIDATE_PORT before
 *    the first hardware write. Rolls back cleanly on any failure; invokes
 *    OnOtgStop during rollback if and only if OnOtgReady was invoked (including
 *    when OnOtgReady returned non-zero), and leaves DP_DTO enabled if OnOtgStop
 *    fails. */
PHX_EXT_LINK_RESULT PhxExtLinkEnable(const PHX_EXT_LINK_OPS *Ops,
                                     const PHX_EXT_LINK_PORT *Port,
                                     const PHX_EXT_LINK_SINK *Sink,
                                     const PHX_EXT_LINK_TIMING *Timing,
                                     PHX_EXT_LINK_OTG_READY_FN OnOtgReady,
                                     PHX_EXT_LINK_OTG_STOP_FN OnOtgStop,
                                     void *OtgCtx,
                                     PHX_EXT_LINK_ACTIVE *OutActive);

/* 3. Disable external stream + link cleanly in Linux v7.3 order
 *    (link_dpms.c:2430,2465-2481; dcn31_hwseq.c:562-563; dce110_hwseq.c:1235).
 *    OnOtgStop is required: if NULL, fail closed with PHX_EXT_LINK_ERR_ARGS at
 *    PHX_EXT_STAGE_VALIDATE_PORT before the first hardware write.
 *    Order:
 *    (a) DIS_DEFER=2, blank stream, wait DP_VID_STREAM_STATUS==0 (up to 102 ms),
 *        STEER_FIFO reset, DIG_FIFO=0 (while OTG & DP_DTO still run);
 *    (b) OnOtgStop(OtgStopCtx) to stop OTG while DP_DTO still ticks; if
 *        OnOtgStop returns non-zero, leave DP_DTO enabled and return
 *        PHX_EXT_LINK_ERR_OTG_CALLBACK at PHX_EXT_STAGE_OTG_STOP_CB;
 *    (c) DPCD D3 + PHY disable (before disconnecting FE/BE so DP 1.x SST never
 *        exposes TPS1, link_dpms.c:2468-2475);
 *    (d) disconnect FE/BE;
 *    (e) disable DP_DTO pixel clock (only after OnOtgStop succeeded). */
PHX_EXT_LINK_RESULT PhxExtLinkDisable(const PHX_EXT_LINK_OPS *Ops,
                                      const PHX_EXT_LINK_PORT *Port,
                                      PHX_EXT_LINK_OTG_STOP_FN OnOtgStop,
                                      void *OtgStopCtx);

/* 4. Classify short-HPD state (ESI 0x2002 vs 0x0200, SINK_COUNT delta, D0/D3 check,
 *    lane lock check, CP_IRQ ignored with zero HDCP 0x68000..0x69FFF DPCD access). */
PHX_EXT_LINK_RESULT PhxExtLinkHandleHpd(const PHX_EXT_LINK_OPS *Ops,
                                        const PHX_EXT_LINK_PORT *Port,
                                        const PHX_EXT_LINK_SINK *Sink,
                                        const PHX_EXT_LINK_ACTIVE *Active,
                                        PHX_EXT_LINK_HPD_EVENT *OutEvent);

#if defined(__cplusplus)
}
#endif

#endif /* BC250_PHOENIX_DCN314_EXT_LINK_H */
