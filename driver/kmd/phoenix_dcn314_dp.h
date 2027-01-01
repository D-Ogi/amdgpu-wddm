/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_dcn314_dp.h - internal constants and pure helpers for
 * Phoenix DCN 3.1.4 external DisplayPort and USB-C DP Alt-Mode link bring-up.
 *
 * The four public cross-module entrypoints live in phoenix_dcn314_ext_link.h:
 *   - PhxExtLinkProbe
 *   - PhxExtLinkEnable
 *   - PhxExtLinkDisable
 *   - PhxExtLinkHandleHpd
 */
#ifndef BC250_PHOENIX_DCN314_DP_H
#define BC250_PHOENIX_DCN314_DP_H

#include "phoenix_dcn314_ext_link.h"
#include "phoenix_dcn314_regs.h"
#include "dpaux.h"

#if defined(__cplusplus)
extern "C" {
#endif

/* Standard DP link rate codes (multiples of 270 Mbps per lane). */
#define PHX_DP_RATE_RBR            0x06u /* 1.62 Gbps */
#define PHX_DP_RATE_HBR            0x0Au /* 2.70 Gbps */
#define PHX_DP_RATE_HBR2           0x14u /* 5.40 Gbps */
#define PHX_DP_RATE_HBR3           0x1Eu /* 8.10 Gbps */

/* DPCD addresses (never touching 0x68000..0x69FFF HDCP range). */
#define PHX_DPCD_REV                        0x00000u
#define PHX_DPCD_DOWNSTREAM_PORT_0          0x00080u
#define PHX_DPCD_LINK_BW_SET                0x00100u
#define PHX_DPCD_LANE_COUNT_SET             0x00101u
#define PHX_DPCD_TRAINING_PATTERN_SET       0x00102u
#define PHX_DPCD_TRAINING_LANE0_SET         0x00103u
#define PHX_DPCD_DOWNSPREAD_CTRL            0x00107u
#define PHX_DPCD_MAIN_LINK_CHANNEL_CODING   0x00108u
#define PHX_DPCD_SINK_COUNT                 0x00200u
#define PHX_DPCD_DEVICE_SERVICE_IRQ_VECTOR  0x00201u
#define PHX_DPCD_LANE0_1_STATUS             0x00202u
#define PHX_DPCD_LANE_ALIGN_STATUS_UPDATED  0x00204u
#define PHX_DPCD_ADJUST_REQUEST_LANE0_1     0x00206u
#define PHX_DPCD_SET_POWER                  0x00600u
#define PHX_DPCD_SINK_COUNT_ESI             0x02002u
#define PHX_DPCD_DEVICE_SERVICE_IRQ_ESI0    0x02003u
#define PHX_DPCD_EXTENDED_CAP_START         0x02200u
#define PHX_DPCD_LTTPR_REV                  0xF0000u
#define PHX_DPCD_LTTPR_MODE                 0xF0003u
#define PHX_DPCD_TOTAL_LTTPR_CNT            0xF000Au
#define PHX_DPCD_LTTPR_MODE_TRANSPARENT     0x55u
#define PHX_DPCD_HDCP_RANGE_START           0x68000u
#define PHX_DPCD_HDCP_RANGE_END             0x69FFFu

/* AtomBIOS encoder mode & DIG1_TRANSMITTER_CONTROL actions matching Linux v7.3
 * include/atomfirmware.h:95 (ATOM_ENCODER_MODE_DP_SST == 0x00) and
 * display/dc/bios/command_table2.c (DP SST uses only DISABLE/ENABLE/SETUP_VSEMPH). */
#define PHX_ATOM_ENC_MODE_DP                0x00u
#define PHX_ATOM_TX_ACTION_DISABLE          0x00u
#define PHX_ATOM_TX_ACTION_ENABLE           0x01u
#define PHX_ATOM_TX_ACTION_SETUP_VSEMPH     0x0Bu

/* Training pattern selectors (DP_DPHY_TRAINING_PATTERN_SEL / DPCD 0x102). */
#define PHX_DP_TPS_NONE                     0u
#define PHX_DP_TPS1                         1u
#define PHX_DP_TPS2                         2u
#define PHX_DP_TPS3                         3u
#define PHX_DP_TPS4                         4u

typedef struct _PHX_DP_AUX_CTX {
    const PHX_EXT_LINK_OPS *Ops;
    uint32_t AuxEngine;
} PHX_DP_AUX_CTX;

/* Multi-engine AUX1..4 translation helpers for dpaux.c (strictly preserving
 * eDP bit 12 in shared DC_GPIO_AUX_CTRL_5). */
int PhxDpAuxTranslateRead(const PHX_EXT_LINK_OPS *Ops,
                          uint32_t AuxEngine,
                          unsigned long VirtualByteOff,
                          unsigned long *OutVal);
int PhxDpAuxTranslateWrite(const PHX_EXT_LINK_OPS *Ops,
                           uint32_t AuxEngine,
                           unsigned long VirtualByteOff,
                           unsigned long Val);
void PhxDpAuxInitIo(PHX_DP_AUX_CTX *AuxCtx,
                    BC250_DISP_IO *OutIo,
                    const PHX_EXT_LINK_OPS *Ops,
                    uint32_t AuxEngine,
                    unsigned long BudgetUs);

/* Pure protocol helpers exposed for direct unit testing. */
uint8_t PhxDpParseLttprRepeaterCount(uint8_t Raw);
int PhxDpBandwidthSufficient(uint8_t LinkRateCode,
                             uint8_t LaneCount,
                             uint32_t PixelClockKhz,
                             uint32_t Bpc);
void PhxDpMaximizeLaneSettings(const uint8_t ReqVs[4],
                               const uint8_t ReqPe[4],
                               uint8_t LaneCount,
                               uint8_t *OutVs,
                               uint8_t *OutPe);

#if defined(__cplusplus)
}
#endif

#endif /* BC250_PHOENIX_DCN314_DP_H */
