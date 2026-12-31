/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Comprehensive mocked-MMIO, mocked-DMUB, and hardware-AUX host test suite for
 * Phoenix DCN 3.1.4 external DisplayPort and USB-C DP Alt-Mode bring-up
 * (phoenix_dcn314_ext_link.h + phoenix_dcn314_dp.{h,c} + dpaux.c + edid.c):
 *   1. Multi-engine AUX1..4 translation + real dpaux.c/edid.c session-scoped
 *      probe, shared DC_GPIO_AUX_CTRL_5 bit-12 (eDP) isolation, short-write
 *      rejection, and stack-safe OutEdidInfo == NULL EDID validation.
 *   2. Pipe 0 / eDP refusal on all indices and USB4 DPIA fail-closed guards.
 *   3. USB-C DP Alt-Mode query (2-lane Pin Assignment D clamp, 4-lane, disable).
 *   4. LTTPR one-hot count decode, 3.2 ms AUX timeout + 0xF0000 probe BEFORE
 *      0x00000, LTTPR cap clamping, extended 0x2200 caps, SINK_COUNT branch
 *      check, and HDMI PCON 0x0080 caps/admission.
 *   5. DCCG DP_DTO pixel clock (OTG1..3 only, OTG0 untouched), uniform VS/PE
 *      maximize_lane_settings, DP_CONFIG/scrambler/framing, 0x107/0x108 +
 *      atomic 5-byte 0x102..0x106, 32/64 ms EQ waits via yielding SleepUs,
 *      CR max-VS exit, 5 ms post-idle link check, bandwidth-descending fallback,
 *      async DP_MSA_MISC0 (0x20/0x40), DP_SEC_CNTL=0, DIG_FIFO_OUTPUT_PIXEL_MODE,
 *      OnOtgReady hook & rollback, and M6 timing/BPC bounds validation.
 *   6. Full teardown ordering (DIS_DEFER=2, 102 ms poll, DIG_FIFO=0, STEER,
 *      FE/BE disconnect, DPCD D3, PHY disable, DP_DTO disable).
 *   7. Short-HPD classification (DPCD >= 1.4 ESI, SINK_COUNT delta, D3 asleep,
 *      lane loss retrain, CP_IRQ W1C clear with zero 0x68000..0x69FFF access).
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "phoenix_dcn314_dp.h"
#include "regs.generated.h"
#include "dcn_2_0_1_sh_mask.h"

/* Linux v7.3 reference constants (derived directly from upstream headers,
 * independent of driver/kmd/phoenix_dcn314_dp.c):
 *   - include/drm/display/drm_dp.h:
 *       DP_DWN_STRM_PORT_PRESENT (0x01), DP_DETAILED_CAP_INFO_AVAILABLE (0x10),
 *       DP_TRAIN_VOLTAGE_SWING_MASK (0x03), DP_TRAIN_MAX_SWING_REACHED (0x04),
 *       DP_TRAIN_PRE_EMPHASIS_MASK (0x18), DP_TRAIN_MAX_PRE_EMPHASIS_REACHED (0x20).
 *   - drivers/gpu/drm/amd/display/dc/dc_dp_types.h:383-411:
 *       enum dpcd_downstream_port_detailed_type (DVI=2, HDMI=3, DP_PLUS_PLUS=5),
 *       union dp_downstream_port_present (PORT_PRESENT=bit0, FMT_CONVERSION=bit3,
 *       DETAILED_CAPS=bit4).
 *   - drivers/gpu/drm/amd/include/atomfirmware.h:4425-4439:
 *       enum atom_dig_transmitter_control_dplaneset (DP_LANE_SET__0DB_0_4V=0x00 ..
 *       DP_LANE_SET__9_5DB_0_4V=0x18; valid bit mask = 0x1B, never 0x04 or 0x20). */
#define LINUX_DP_DWN_STRM_PORT_PRESENT             0x01u
#define LINUX_DP_DWN_STRM_PORT_FMT_CONVERSION      0x08u
#define LINUX_DP_DETAILED_CAP_INFO_AVAILABLE       0x10u
#define LINUX_DOWN_STREAM_DETAILED_DVI             2u
#define LINUX_DOWN_STREAM_DETAILED_HDMI            3u
#define LINUX_DOWN_STREAM_DETAILED_DP_PLUS_PLUS    5u

#define LINUX_DP_TRAIN_VOLTAGE_SWING_MASK          0x03u
#define LINUX_DP_TRAIN_MAX_SWING_REACHED           0x04u
#define LINUX_DP_TRAIN_PRE_EMPHASIS_MASK           0x18u
#define LINUX_DP_TRAIN_MAX_PRE_EMPHASIS_REACHED    0x20u
#define LINUX_ATOM_DPLANESET_VALID_MASK            (LINUX_DP_TRAIN_VOLTAGE_SWING_MASK | LINUX_DP_TRAIN_PRE_EMPHASIS_MASK)
#define LINUX_ATOM_DPLANESET_FORBIDDEN_MAX_FLAGS   (LINUX_DP_TRAIN_MAX_SWING_REACHED | LINUX_DP_TRAIN_MAX_PRE_EMPHASIS_REACHED)
#define LINUX_ATOM_DP_LANE_SET_0DB_1_2V            0x03u
#define LINUX_ATOM_DP_LANE_SET_3_5DB_0_8V          0x0Au

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, name) do { \
    if (cond) { \
        g_pass++; \
    } else { \
        g_fail++; \
        printf("FAIL: %s (line %d)\n", (name), __LINE__); \
    } \
} while (0)

#define MOCK_SEG1_MAX  0x0200u
#define MOCK_SEG2_MAX  0x3000u
#define MOCK_TRACE_MAX 1024u

enum MockTraceOp {
    MTRACE_REG1_WRITE  = 1,
    MTRACE_REG2_WRITE  = 2,
    MTRACE_STALL       = 3,
    MTRACE_SLEEP       = 4,
    MTRACE_DMUB_TX     = 5,
    MTRACE_DMUB_ALT    = 6,
    MTRACE_DPCD_RD     = 7,
    MTRACE_DPCD_WR     = 8,
    MTRACE_OTG_CB      = 9,
    MTRACE_OTG_STOP_CB = 10
};

typedef struct MockTraceEntry {
    int op;
    uint32_t addr;
    uint32_t val;
    uint32_t extra;
} MockTraceEntry;

typedef struct MockAuxEngineHw {
    uint32_t sw_index;
    uint8_t tx_buf[24];
    uint32_t tx_len;
    uint8_t rx_buf[24];
    uint32_t rx_len;
    uint8_t edid_seg;
    uint8_t edid_off;
    uint32_t ddc_open_count;
} MockAuxEngineHw;

typedef struct MockDpHw {
    uint32_t seg1[MOCK_SEG1_MAX];
    uint32_t seg2[MOCK_SEG2_MAX];
    MockAuxEngineHw aux[BC250_PHX_DCN314_AUX_COUNT];
    uint8_t edid[BC250_EDID_BLOCK];

    /* Sink DPCD model. */
    uint8_t dpcd_00[16];
    uint8_t dpcd_80[4];
    uint8_t dpcd_100[16];
    uint8_t dpcd_200[16];
    uint8_t dpcd_2002[16];
    uint8_t dpcd_2200[16];
    uint8_t dpcd_f0000[8];
    uint8_t dpcd_f000a;
    int dpcd_f0002_written;
    uint8_t dpcd_600;
    int nack_dpcd_600;
    int fail_dpcd_00;
    int fail_dpcd_f0000;
    int inject_aux_short_write;

    /* Dynamic link training response model. */
    int use_dynamic_training;
    uint8_t fail_rate_above;
    int fail_cr_for_high_rate;
    int fail_post_idle_once;
    int post_idle_checks;
    uint8_t cr_needed_vs;
    uint8_t cr_needed_pe;
    int asym_lane_adj;             /* Lane0 asks VS=1/PE=2, Lane1 asks VS=2/PE=0 */
    int force_cr_never_lock;
    int eq_passes_on_attempt;
    int eq_attempts_cur;

    /* USB-C DMUB Alt-Mode response. */
    NagiPhxDmubQueryDpAltReply alt_reply;
    int alt_fail;

    /* Counters & safety traps. */
    int hdcp_dpcd_touched;
    int edp_bit12_clobbered;
    int track_edp_bit12;
    int pipe0_touched;
    uint32_t dmub_tx_calls;
    int fail_disable;
    uint32_t dmub_alt_calls;
    uint32_t last_tx_action;
    uint32_t last_tx_mode;
    uint32_t last_tx_digfe_sel;
    uint32_t last_tx_lanes;
    uint32_t last_vsemph_byte;
    uint32_t last_dpcd_102_len;
    uint32_t last_stall_us;
    uint32_t last_sleep_us;
    uint32_t sleep_calls;
    uint32_t total_wait_us;
    int otg_cb_calls;
    int otg_cb_rc;
    int otg_stop_calls;
    int otg_stop_rc;
    uint32_t otg_stop_otg_index;
    int otg_stop_saw_dto_on;
    uint8_t fallback_seq_lanes[16];
    uint8_t fallback_seq_rates[16];
    uint32_t fallback_seq_count;

    /* Hardware poll auto-clear counters. */
    int vid_stream_clear_reads;

    MockTraceEntry trace[MOCK_TRACE_MAX];
    uint32_t trace_count;
} MockDpHw;

static void mock_trace(MockDpHw *hw, int op, uint32_t addr, uint32_t val, uint32_t extra)
{
    if (hw->trace_count < MOCK_TRACE_MAX) {
        hw->trace[hw->trace_count].op = op;
        hw->trace[hw->trace_count].addr = addr;
        hw->trace[hw->trace_count].val = val;
        hw->trace[hw->trace_count].extra = extra;
        hw->trace_count++;
    }
}

static void build_valid_edid_2560x1440(uint8_t edid[BC250_EDID_BLOCK])
{
    uint32_t i;
    uint32_t sum = 0u;
    uint8_t hdr[8] = { 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u };

    memset(edid, 0, BC250_EDID_BLOCK);
    memcpy(edid, hdr, 8u);
    edid[8] = 0x10u; edid[9] = 0xACu; edid[10] = 0x23u; edid[11] = 0x41u;
    edid[18] = 1u; edid[19] = 4u; edid[20] = 0xA5u; edid[21] = 60u; edid[22] = 34u;

    /* 2560x1440@60 (241.50 MHz = 24150 in 10 kHz). */
    edid[54] = (uint8_t)(24150u & 0xFFu);
    edid[55] = (uint8_t)((24150u >> 8u) & 0xFFu);
    edid[56] = 0x00u; edid[57] = 0xA0u; edid[58] = 0xA0u;
    edid[59] = 0xA0u; edid[60] = 0x29u; edid[61] = 0x50u;
    edid[62] = 48u; edid[63] = 32u; edid[64] = (uint8_t)((3u << 4u) | 5u);
    edid[65] = 0x00u; edid[66] = 0x58u; edid[67] = 0x54u; edid[68] = 0x21u; edid[71] = 0x1Eu;

    edid[72] = 0x00u; edid[73] = 0x00u; edid[74] = 0x00u; edid[75] = 0xFCu;
    edid[77] = 'P'; edid[78] = 'H'; edid[79] = 'X'; edid[80] = '-';
    edid[81] = 'E'; edid[82] = 'X'; edid[83] = 'T'; edid[84] = '\n';

    for (i = 0u; i < 127u; i++) {
        sum += edid[i];
    }
    edid[127] = (uint8_t)((256u - (sum & 0xFFu)) & 0xFFu);
}

static void mock_dp_init(MockDpHw *hw)
{
    uint32_t k;

    memset(hw, 0, sizeof(*hw));
    build_valid_edid_2560x1440(hw->edid);

    /* Seed Pipe 0 OTG_PIXEL_RATE_DIV bits [2:0] = K1=0, K2=3 (eDP active). */
    hw->seg1[BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV] = 0x00000006u;

    for (k = 0u; k < BC250_PHX_DCN314_AUX_COUNT; k++) {
        uint32_t auxCtrl = BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL + k * BC250_PHX_DCN314_AUX_STRIDE;
        hw->seg2[auxCtrl] = 0x00000001u;
    }
    hw->seg2[BC250_PHX_DCN314_DC_GPIO_AUX_CTRL_5] = 0xAABB5000u; /* bit 12 (eDP) & bit 14 set */

    /* Default DP 1.4 sink: HBR3, 4 lanes, enhanced framing, TPS3+TPS4, 400 us interval, 1 sink. */
    hw->dpcd_00[0] = 0x14u;
    hw->dpcd_00[1] = PHX_DP_RATE_HBR3;
    hw->dpcd_00[2] = 0xC4u;
    hw->dpcd_00[3] = 0x80u;
    hw->dpcd_00[14] = 0x00u;
    hw->dpcd_200[0] = 0x01u; /* SINK_COUNT = 1 */
    hw->dpcd_2002[0] = 0x01u;
    hw->dpcd_600 = 0x01u; /* D0 */
    hw->eq_passes_on_attempt = 1;
}

static int mock_dpcd_read_inner(MockDpHw *hw, uint32_t addr, uint8_t *buf, uint32_t len)
{
    mock_trace(hw, MTRACE_DPCD_RD, addr, len, 0u);
    if (addr <= PHX_DPCD_HDCP_RANGE_END && (addr + len - 1u) >= PHX_DPCD_HDCP_RANGE_START) {
        hw->hdcp_dpcd_touched = 1;
        return -1;
    }
    if (addr == PHX_DPCD_REV && len <= sizeof(hw->dpcd_00)) {
        if (hw->fail_dpcd_00) {
            return -1;
        }
        memcpy(buf, hw->dpcd_00, len);
        return 0;
    }
    if (addr == PHX_DPCD_EXTENDED_CAP_START && len <= sizeof(hw->dpcd_2200)) {
        memcpy(buf, hw->dpcd_2200, len);
        return 0;
    }
    if (addr == PHX_DPCD_DOWNSTREAM_PORT_0 && len <= sizeof(hw->dpcd_80)) {
        memcpy(buf, hw->dpcd_80, len);
        return 0;
    }
    if (addr == PHX_DPCD_LTTPR_REV && len <= sizeof(hw->dpcd_f0000)) {
        if (hw->fail_dpcd_f0000) {
            return -1;
        }
        memcpy(buf, hw->dpcd_f0000, len);
        return 0;
    }
    if (addr == PHX_DPCD_SET_POWER && len == 1u) {
        if (hw->nack_dpcd_600) {
            return -1;
        }
        buf[0] = hw->dpcd_600;
        return 0;
    }
    if (addr == PHX_DPCD_SINK_COUNT && len <= sizeof(hw->dpcd_200)) {
        memcpy(buf, hw->dpcd_200, len);
        return 0;
    }
    if (addr == PHX_DPCD_SINK_COUNT_ESI && len <= sizeof(hw->dpcd_2002)) {
        memcpy(buf, hw->dpcd_2002, len);
        return 0;
    }
    if (addr == PHX_DPCD_LANE0_1_STATUS && len == 6u) {
        if (hw->use_dynamic_training) {
            uint8_t rate = hw->dpcd_100[0];
            uint8_t lanes = hw->dpcd_100[1] & 0x1Fu;
            uint8_t pat = hw->dpcd_100[2] & 0x0Fu;
            uint8_t vs = hw->dpcd_100[3] & 0x03u;
            uint8_t pe = (hw->dpcd_100[3] >> 3u) & 0x03u;
            uint8_t i;

            memset(buf, 0, 6u);
            if (pat == 0u) {
                /* Post-idle 5 ms link loss verification read. */
                hw->post_idle_checks++;
                if (hw->fail_post_idle_once != 0) {
                    hw->fail_post_idle_once = 0;
                    return 0; /* Lanes dropped -> triggers link-loss fallback! */
                }
                for (i = 0u; i < lanes; i++) {
                    buf[i >> 1u] |= (uint8_t)(0x07u << ((i & 1u) * 4u));
                }
                buf[2] = 0x01u;
                return 0;
            }
            if (pat == 1u) {
                int highFail = (hw->fail_rate_above != 0u && rate > hw->fail_rate_above && hw->fail_cr_for_high_rate);
                if (!hw->force_cr_never_lock && !highFail && vs >= hw->cr_needed_vs && pe >= hw->cr_needed_pe) {
                    for (i = 0u; i < lanes; i++) {
                        buf[i >> 1u] |= (uint8_t)(0x01u << ((i & 1u) * 4u));
                    }
                } else if (hw->asym_lane_adj != 0) {
                    /* Lane 0 requests VS=1, PE=2; Lane 1 requests VS=2, PE=0.
                     * maximize_lane_settings must yield uniform VS=2, PE=min(2, 3-2)=1! */
                    buf[4] = (uint8_t)((1u | (2u << 2u)) | ((2u | (0u << 2u)) << 4u));
                    buf[5] = buf[4];
                } else {
                    uint8_t reqVs = (vs < hw->cr_needed_vs) ? (uint8_t)(vs + 1u) : 3u;
                    uint8_t adjNib = (uint8_t)((reqVs & 0x03u) | ((hw->cr_needed_pe & 0x03u) << 2u));
                    buf[4] = (uint8_t)(adjNib | (adjNib << 4u));
                    buf[5] = (uint8_t)(adjNib | (adjNib << 4u));
                }
            } else {
                int highFail = (hw->fail_rate_above != 0u && rate > hw->fail_rate_above);
                hw->eq_attempts_cur++;
                for (i = 0u; i < lanes; i++) {
                    buf[i >> 1u] |= (uint8_t)(0x01u << ((i & 1u) * 4u));
                }
                if (!highFail && hw->eq_passes_on_attempt > 0 && hw->eq_attempts_cur >= hw->eq_passes_on_attempt) {
                    for (i = 0u; i < lanes; i++) {
                        buf[i >> 1u] |= (uint8_t)(0x07u << ((i & 1u) * 4u));
                    }
                    buf[2] = 0x01u;
                } else {
                    uint8_t adjNib = (uint8_t)((hw->cr_needed_vs & 0x03u) | (1u << 2u));
                    buf[4] = (uint8_t)(adjNib | (adjNib << 4u));
                    buf[5] = (uint8_t)(adjNib | (adjNib << 4u));
                }
            }
            return 0;
        }
        memcpy(buf, &hw->dpcd_200[2], 6u);
        return 0;
    }
    memset(buf, 0, len);
    return 0;
}

static int mock_dpcd_write_inner(MockDpHw *hw, uint32_t addr, const uint8_t *buf, uint32_t len)
{
    mock_trace(hw, MTRACE_DPCD_WR, addr, len, len ? buf[0] : 0u);
    if (addr <= PHX_DPCD_HDCP_RANGE_END && (addr + len - 1u) >= PHX_DPCD_HDCP_RANGE_START) {
        hw->hdcp_dpcd_touched = 1;
        return -1;
    }
    if (addr == PHX_DPCD_SET_POWER && len >= 1u) {
        if (hw->nack_dpcd_600) {
            return -1;
        }
        hw->dpcd_600 = buf[0];
        return 0;
    }
    if (addr >= PHX_DPCD_LINK_BW_SET && (addr - PHX_DPCD_LINK_BW_SET + len) <= sizeof(hw->dpcd_100)) {
        memcpy(&hw->dpcd_100[addr - PHX_DPCD_LINK_BW_SET], buf, len);
        if (addr == PHX_DPCD_TRAINING_PATTERN_SET) {
            hw->last_dpcd_102_len = len;
            hw->eq_attempts_cur = 0;
        }
        return 0;
    }
    if (addr == PHX_DPCD_LTTPR_MODE && len >= 1u) {
        hw->dpcd_f0000[3] = buf[0];
        return 0;
    }
    if (addr == PHX_DPCD_TOTAL_LTTPR_CNT && len >= 1u) {
        hw->dpcd_f000a = buf[0];
        return 0;
    }
    if (addr == (PHX_DPCD_LTTPR_REV + 2u)) {
        hw->dpcd_f0002_written = 1;
        return -1;
    }
    if (addr == PHX_DPCD_DEVICE_SERVICE_IRQ_VECTOR && len == 1u) {
        hw->dpcd_200[1] &= (uint8_t)(~buf[0]);
        return 0;
    }
    if (addr == PHX_DPCD_DEVICE_SERVICE_IRQ_ESI0 && len == 1u) {
        hw->dpcd_2002[1] &= (uint8_t)(~buf[0]);
        return 0;
    }
    return 0;
}

static void mock_aux_execute_tx(MockDpHw *hw, uint32_t k)
{
    MockAuxEngineHw *a = &hw->aux[k];
    uint32_t swStatReg = BC250_PHX_DCN314_DP_AUX0_AUX_SW_STATUS + k * BC250_PHX_DCN314_AUX_STRIDE;
    uint8_t cmd;
    uint32_t addr;
    uint32_t len;
    uint8_t payload[16];

    a->rx_len = 0u;
    if (a->tx_len < 3u) {
        hw->seg2[swStatReg] = 0x80000001u;
        return;
    }
    cmd = (a->tx_buf[0] >> 4u) & 0x0Fu;
    addr = (((uint32_t)a->tx_buf[0] & 0x0Fu) << 16u) |
           ((uint32_t)a->tx_buf[1] << 8u) |
           (uint32_t)a->tx_buf[2];
    len = (a->tx_len >= 4u) ? ((uint32_t)a->tx_buf[3] + 1u) : 0u;

    if (cmd == 0x09u) {
        if (len <= 16u && mock_dpcd_read_inner(hw, addr, payload, len) == 0) {
            a->rx_buf[0] = 0x00u;
            memcpy(&a->rx_buf[1], payload, len);
            a->rx_len = 1u + len;
        } else {
            a->rx_buf[0] = 0x10u;
            a->rx_len = 1u;
        }
    } else if (cmd == 0x08u) {
        if (hw->inject_aux_short_write != 0 && len > 1u) {
            /* Reply ACK + 1-byte M=1 short write count instead of full len! */
            a->rx_buf[0] = 0x00u;
            a->rx_buf[1] = 0x01u;
            a->rx_len = 2u;
        } else if (len <= 16u && a->tx_len >= (4u + len) &&
                   mock_dpcd_write_inner(hw, addr, &a->tx_buf[4], len) == 0) {
            a->rx_buf[0] = 0x00u;
            a->rx_len = 1u;
        } else {
            a->rx_buf[0] = 0x10u;
            a->rx_len = 1u;
        }
    } else {
        int isRead = ((cmd & 0x01u) != 0u);
        if (!isRead && len == 0u) {
            a->rx_buf[0] = 0x00u;
            a->rx_len = 1u;
        } else if (!isRead && addr == 0x30u && a->tx_len >= 5u) {
            a->edid_seg = a->tx_buf[4];
            a->rx_buf[0] = 0x00u;
            a->rx_len = 1u;
        } else if (!isRead && addr == 0x50u && a->tx_len >= 5u) {
            a->edid_off = a->tx_buf[4];
            a->rx_buf[0] = 0x00u;
            a->rx_len = 1u;
        } else if (isRead && addr == 0x50u && len <= 16u) {
            uint32_t i;
            a->rx_buf[0] = 0x00u;
            for (i = 0u; i < len; i++) {
                uint32_t idx = (uint32_t)a->edid_off + i;
                a->rx_buf[1u + i] = (idx < BC250_EDID_BLOCK) ? hw->edid[idx] : 0u;
            }
            a->edid_off = (uint8_t)(a->edid_off + len);
            a->rx_len = 1u + len;
        } else {
            a->rx_buf[0] = 0x40u;
            a->rx_len = 1u;
        }
    }
    hw->seg2[swStatReg] = DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK |
                          Bc250DispField(DP_AUX0_AUX_SW_STATUS__AUX_SW_REPLY_BYTE_COUNT_MASK, a->rx_len);
}

static int mock_reg1_read(void *ctx, uint32_t regOff, uint32_t *outVal)
{
    MockDpHw *hw = (MockDpHw *)ctx;
    if (regOff >= MOCK_SEG1_MAX) {
        return -1;
    }
    *outVal = hw->seg1[regOff];
    return 0;
}

static int mock_reg1_write(void *ctx, uint32_t regOff, uint32_t val)
{
    MockDpHw *hw = (MockDpHw *)ctx;
    if (regOff >= MOCK_SEG1_MAX) {
        return -1;
    }
    /* Trap any accidental write to OTG0 DP_DTO / PIXEL_RATE_CNTL or OTG0 DIV bits [2:0]! */
    if (regOff == BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL ||
        regOff == BC250_PHX_DCN314_DP_DTO0_PHASE ||
        regOff == BC250_PHX_DCN314_DP_DTO0_MODULO) {
        hw->pipe0_touched = 1;
    }
    if (regOff == BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV &&
        ((hw->seg1[regOff] ^ val) & 0x7u) != 0u) {
        hw->pipe0_touched = 1;
    }
    hw->seg1[regOff] = val;
    mock_trace(hw, MTRACE_REG1_WRITE, regOff, val, 0u);
    return 0;
}

static int mock_reg2_read(void *ctx, uint32_t regOff, uint32_t *outVal)
{
    MockDpHw *hw = (MockDpHw *)ctx;
    uint32_t k;

    if (regOff >= MOCK_SEG2_MAX) {
        return -1;
    }
    for (k = 0u; k < BC250_PHX_DCN314_AUX_COUNT; k++) {
        uint32_t base = BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL + k * BC250_PHX_DCN314_AUX_STRIDE;
        if (regOff == base + 6u) {
            MockAuxEngineHw *a = &hw->aux[k];
            uint32_t cur = hw->seg2[regOff];
            if ((cur & DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_RW_MASK) != 0u) {
                uint8_t b = (a->sw_index < a->rx_len) ? a->rx_buf[a->sw_index++] : 0u;
                *outVal = (cur & ~DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK) |
                          Bc250DispField(DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK, b);
            } else {
                *outVal = cur;
            }
            return 0;
        }
    }
    for (k = 0u; k < BC250_PHX_DCN314_DIG_COUNT; k++) {
        uint32_t vidReg = BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL + k * BC250_PHX_DCN314_DIG_STRIDE;
        uint32_t fifoReg = BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0 + k * BC250_PHX_DCN314_DIG_STRIDE;
        if (regOff == vidReg &&
            (hw->seg2[vidReg] & BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK) == 0u &&
            (hw->seg2[vidReg] & BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK) != 0u) {
            if (hw->vid_stream_clear_reads > 0) {
                hw->vid_stream_clear_reads--;
            } else {
                hw->seg2[vidReg] &= ~BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK;
            }
        }
        if (regOff == fifoReg) {
            if ((hw->seg2[fifoReg] & BC250_PHX_DCN314_DIG_FIFO_RESET_MASK) != 0u) {
                hw->seg2[fifoReg] |= BC250_PHX_DCN314_DIG_FIFO_RESET_DONE_MASK;
            } else {
                hw->seg2[fifoReg] &= ~BC250_PHX_DCN314_DIG_FIFO_RESET_DONE_MASK;
            }
        }
    }
    *outVal = hw->seg2[regOff];
    return 0;
}

static int mock_reg2_write(void *ctx, uint32_t regOff, uint32_t val)
{
    MockDpHw *hw = (MockDpHw *)ctx;
    uint32_t k;

    if (regOff >= MOCK_SEG2_MAX) {
        return -1;
    }
    /* Trap any write to Pipe 0 / DIG0 / DP0 / AUX0 registers! */
    if ((regOff >= BC250_PHX_DCN314_DIG0_DIG_FE_CNTL && regOff < (BC250_PHX_DCN314_DIG0_DIG_FE_CNTL + BC250_PHX_DCN314_DIG_STRIDE)) ||
        (regOff >= BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL && regOff < (BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL + BC250_PHX_DCN314_AUX_STRIDE))) {
        hw->pipe0_touched = 1;
    }
    if (regOff == BC250_PHX_DCN314_DC_GPIO_AUX_CTRL_5 && hw->track_edp_bit12 != 0) {
        if (((hw->seg2[regOff] ^ val) & BC250_PHX_DCN314_AUX_CTRL_5_DDC_PAD_I2CMODE(0u)) != 0u) {
            hw->edp_bit12_clobbered = 1;
        }
    }

    hw->seg2[regOff] = val;
    mock_trace(hw, MTRACE_REG2_WRITE, regOff, val, 0u);

    for (k = 0u; k < BC250_PHX_DCN314_DIG_COUNT; k++) {
        uint32_t vidReg = BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL + k * BC250_PHX_DCN314_DIG_STRIDE;
        if (regOff == vidReg && (val & BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK) != 0u) {
            hw->seg2[vidReg] |= BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK;
        }
    }
    for (k = 0u; k < BC250_PHX_DCN314_AUX_COUNT; k++) {
        uint32_t ddcMaskReg = BC250_PHX_DCN314_DC_GPIO_DDC1_MASK + k * BC250_PHX_DCN314_DDC_GPIO_STRIDE;
        if (regOff == ddcMaskReg && (val & BC250_PHX_DCN314_DC_GPIO_DDC_AUX_PAD_MODE_MASK) != 0u) {
            hw->aux[k].ddc_open_count++;
        }
    }
    for (k = 0u; k < BC250_PHX_DCN314_AUX_COUNT; k++) {
        uint32_t base = BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL + k * BC250_PHX_DCN314_AUX_STRIDE;
        if (regOff == base + 2u) {
            if ((val & DP_AUX0_AUX_ARB_CONTROL__AUX_SW_USE_AUX_REG_REQ_MASK) != 0u) {
                hw->seg2[regOff] = (val & ~DP_AUX0_AUX_ARB_CONTROL__AUX_REG_RW_CNTL_STATUS_MASK) |
                                   Bc250DispField(DP_AUX0_AUX_ARB_CONTROL__AUX_REG_RW_CNTL_STATUS_MASK, 1ul);
            } else if ((val & DP_AUX0_AUX_ARB_CONTROL__AUX_SW_DONE_USING_AUX_REG_MASK) != 0u) {
                hw->seg2[regOff] = 0u;
            }
        } else if (regOff == base + 3u) {
            if ((val & DP_AUX0_AUX_INTERRUPT_CONTROL__AUX_SW_DONE_ACK_MASK) != 0u) {
                hw->seg2[base + 4u] &= ~DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK;
            }
        } else if (regOff == base + 6u) {
            MockAuxEngineHw *a = &hw->aux[k];
            if ((val & DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_RW_MASK) != 0u) {
                a->sw_index = (uint32_t)Bc250DispGet(val, DP_AUX0_AUX_SW_DATA__AUX_SW_INDEX_MASK);
            } else {
                if ((val & DP_AUX0_AUX_SW_DATA__AUX_SW_AUTOINCREMENT_DISABLE_MASK) != 0u) {
                    a->tx_len = 0u;
                    a->sw_index = 0u;
                }
                if (a->tx_len < sizeof(a->tx_buf)) {
                    a->tx_buf[a->tx_len++] = (uint8_t)Bc250DispGet(val, DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK);
                }
            }
        } else if (regOff == base + 1u) {
            if ((val & DP_AUX0_AUX_SW_CONTROL__AUX_SW_GO_MASK) != 0u) {
                mock_aux_execute_tx(hw, k);
            }
        }
    }
    return 0;
}

static void mock_stall(void *ctx, uint32_t usec)
{
    MockDpHw *hw = (MockDpHw *)ctx;
    hw->last_stall_us = usec;
    hw->total_wait_us += usec;
    mock_trace(hw, MTRACE_STALL, 0u, usec, 0u);
}

static void mock_sleep(void *ctx, uint32_t usec)
{
    MockDpHw *hw = (MockDpHw *)ctx;
    hw->last_sleep_us = usec;
    hw->sleep_calls++;
    hw->total_wait_us += usec;
    mock_trace(hw, MTRACE_SLEEP, 0u, usec, 0u);
}

static int mock_dmub_tx(void *ctx, const NagiPhxDmubDig1TransmitterCmd *cmd)
{
    MockDpHw *hw = (MockDpHw *)ctx;
    hw->dmub_tx_calls++;
    hw->last_tx_action = cmd->action;
    hw->last_tx_digfe_sel = cmd->digfe_sel;
    if (cmd->action == PHX_ATOM_TX_ACTION_ENABLE) {
        hw->last_tx_mode = cmd->mode_or_laneset;
        hw->last_tx_lanes = cmd->lane_num;
        if (hw->fallback_seq_count < 16u) {
            hw->fallback_seq_lanes[hw->fallback_seq_count] = cmd->lane_num;
            hw->fallback_seq_rates[hw->fallback_seq_count] = (uint8_t)(cmd->symclk_10khz / 2700u);
            hw->fallback_seq_count++;
        }
    } else if (cmd->action == PHX_ATOM_TX_ACTION_SETUP_VSEMPH) {
        hw->last_vsemph_byte = cmd->mode_or_laneset;
    }
    mock_trace(hw, MTRACE_DMUB_TX, cmd->phy_id, cmd->action, cmd->mode_or_laneset);
    return (hw->fail_disable && cmd->action == PHX_ATOM_TX_ACTION_DISABLE) ? -1 : 0;
}

static int mock_dmub_alt(void *ctx, uint8_t phyId, NagiPhxDmubQueryDpAltReply *outRep)
{
    MockDpHw *hw = (MockDpHw *)ctx;
    hw->dmub_alt_calls++;
    mock_trace(hw, MTRACE_DMUB_ALT, phyId, 0u, 0u);
    if (hw->alt_fail) {
        return -1;
    }
    *outRep = hw->alt_reply;
    outRep->phy_id = phyId;
    return 0;
}

static int mock_dpcd_read_cb(void *ctx, uint32_t addr, uint8_t *buf, uint32_t len)
{
    return mock_dpcd_read_inner((MockDpHw *)ctx, addr, buf, len);
}

static int mock_dpcd_write_cb(void *ctx, uint32_t addr, const uint8_t *buf, uint32_t len)
{
    return mock_dpcd_write_inner((MockDpHw *)ctx, addr, buf, len);
}

static int mock_otg_ready_cb(void *ctx)
{
    MockDpHw *hw = (MockDpHw *)ctx;
    hw->otg_cb_calls++;
    mock_trace(hw, MTRACE_OTG_CB, 0u, (uint32_t)hw->otg_cb_rc, 0u);
    return hw->otg_cb_rc;
}

static int mock_otg_stop_cb(void *ctx)
{
    MockDpHw *hw = (MockDpHw *)ctx;
    uint32_t otg = (hw->otg_stop_otg_index != 0u) ? hw->otg_stop_otg_index : 1u;
    uint32_t reg = BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL + otg * BC250_PHX_DCN314_DCCG_OTG_STRIDE;
    int dtoOn = ((hw->seg1[reg] & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) != 0u) ? 1 : 0;

    hw->otg_stop_calls++;
    hw->otg_stop_saw_dto_on = dtoOn;
    mock_trace(hw, MTRACE_OTG_STOP_CB, otg, (uint32_t)dtoOn, (uint32_t)hw->otg_stop_rc);
    if (!dtoOn) {
        return -999; /* Contract violation: DP_DTO disabled before OnOtgStop! */
    }
    return hw->otg_stop_rc;
}

static PHX_EXT_LINK_OPS make_ops(MockDpHw *hw, int directDpcd)
{
    PHX_EXT_LINK_OPS ops;
    memset(&ops, 0, sizeof(ops));
    ops.Ctx = hw;
    ops.ReadSeg1 = mock_reg1_read;
    ops.WriteSeg1 = mock_reg1_write;
    ops.ReadSeg2 = mock_reg2_read;
    ops.WriteSeg2 = mock_reg2_write;
    ops.StallUs = mock_stall;
    ops.SleepUs = mock_sleep;
    ops.DmubDig1Transmitter = mock_dmub_tx;
    ops.DmubQueryDpAlt = mock_dmub_alt;
    if (directDpcd) {
        ops.DpcdRead = mock_dpcd_read_cb;
        ops.DpcdWrite = mock_dpcd_write_cb;
    }
    return ops;
}

static PHX_EXT_LINK_PORT make_port(uint32_t idx, uint32_t caps)
{
    PHX_EXT_LINK_PORT p;
    memset(&p, 0, sizeof(p));
    p.AuxEngine = idx;
    p.PhyId = idx;
    p.DigBeIndex = idx;
    p.StreamEncIndex = idx;
    p.HpdEngine = idx;
    p.OtgIndex = 1u;
    p.ConnectorObjId = 0x13u;
    p.EncoderObjId = 0x22u;
    p.EncoderCaps = caps;
    p.MaxLanes = 4u;
    p.MaxLinkRate = PHX_DP_RATE_HBR3;
    return p;
}

static PHX_EXT_LINK_TIMING make_1440p60(void)
{
    PHX_EXT_LINK_TIMING t;
    memset(&t, 0, sizeof(t));
    t.PixelClockKhz = 241500u;
    t.DpDtoRefclkKhz = 600000u;
    t.HActive = 2560u;
    t.HTotal = 2720u;
    t.HBlankEnd = 112u;
    t.HSyncWidth = 32u;
    t.VActive = 1440u;
    t.VTotal = 1481u;
    t.VBlankEnd = 38u;
    t.VSyncWidth = 5u;
    t.Bpc = 8u;
    return t;
}

/* ============================================================================
 * 1. AUX1..4 Translation, Single-Session AUX, Bit-12 Isolation, Short-Write
 * ========================================================================== */

static void test_aux_isolation_session_and_edid(void)
{
    MockDpHw hw;
    PHX_EXT_LINK_OPS ops;
    PHX_EXT_LINK_PORT port;
    PHX_EXT_LINK_SINK sink;
    BC250_EDID_INFO edidInfo;
    PHX_EXT_LINK_RESULT res;
    unsigned long v = 0ul;
    int rc;

    mock_dp_init(&hw);
    hw.track_edp_bit12 = 1;
    hw.seg2[BC250_PHX_DCN314_DC_GPIO_AUX_CTRL_5] = 0xAABB7000u;
    hw.alt_reply.is_dp4 = 1u;
    hw.dpcd_f0000[0] = 0x14u;
    hw.dpcd_f0000[1] = PHX_DP_RATE_HBR3;
    hw.dpcd_f0000[2] = 0x80u; /* 1 LTTPR (one-hot) */
    hw.dpcd_f0000[4] = 0x04u; /* 4 lanes */
    ops = make_ops(&hw, 0); /* Real hardware AUX path via dpaux.c */
    port = make_port(1u, PHX_PORT_USB_C);

    rc = PhxDpAuxTranslateRead(&ops, 1u, BC250_REG_DMU_DC_GPIO_AUX_CTRL_5, &v);
    CHECK(rc == PHX_EXT_LINK_OK && v == 0x1000ul, "AUX1_CTRL5_READ_SHIFTS_BIT13_TO_BIT12");

    rc = PhxDpAuxTranslateWrite(&ops, 1u, BC250_REG_DMU_DC_GPIO_AUX_CTRL_5, 0x0000ul);
    CHECK(rc == PHX_EXT_LINK_OK &&
          hw.seg2[BC250_PHX_DCN314_DC_GPIO_AUX_CTRL_5] == 0xAABB5000u &&
          hw.edp_bit12_clobbered == 0,
          "AUX_EDP_BIT12_NEVER_CLOBBERED");

    /* Full hardware AUX probe: must open Bc250AuxOpen ONCE (single session)! */
    hw.seg2[BC250_PHX_DCN314_DC_GPIO_AUX_CTRL_5] = 0xAABB7000u;
    res = PhxExtLinkProbe(&ops, &port, &sink, &edidInfo);
    CHECK(res.Status == PHX_EXT_LINK_OK && res.Stage == PHX_EXT_STAGE_COMPLETE, "AUX1_HW_PROBE_OK");
    CHECK(hw.aux[1].ddc_open_count == 1u, "AUX1_SINGLE_SESSION_NO_CHURN");
    CHECK(sink.LttprCount == 1u && sink.LttprTransparentSet == 1u &&
          hw.dpcd_f0000[3] == 0x55u && hw.dpcd_f000a == 0x80u && hw.dpcd_f0002_written == 0,
          "AUX1_LTTPR_ONEHOT_TRANSPARENT_AND_0XF000A_ECHO");
    CHECK(sink.EdidValid == 1u && sink.EdidBytes == BC250_EDID_BLOCK &&
          edidInfo.HasPreferred != 0 && edidInfo.Preferred.HActive == 2560ul &&
          edidInfo.HasName != 0 && strcmp(edidInfo.Name, "PHX-EXT") == 0,
          "AUX1_HW_EDID_PARSED");
    CHECK(hw.edp_bit12_clobbered == 0 && hw.pipe0_touched == 0 &&
          (hw.seg2[BC250_PHX_DCN314_DC_GPIO_AUX_CTRL_5] & 0xFFFF7000u) == 0xAABB7000u,
          "AUX1_PRESERVES_EDP_BIT12_AND_PIPE0");

    /* OutEdidInfo == NULL still validates base EDID header+checksum without 3 KB stack local! */
    res = PhxExtLinkProbe(&ops, &port, &sink, NULL);
    CHECK(res.Status == PHX_EXT_LINK_OK && sink.EdidValid == 1u, "AUX1_NULL_EDID_INFO_VALIDATES_BASE");

    /* Short-write AUX_ACKM (2-byte reply 0x00,0x01 -> got == 1) must fail AUX! */
    hw.inject_aux_short_write = 1;
    {
        PHX_EXT_LINK_TIMING timing = make_1440p60();
        PHX_EXT_LINK_ACTIVE active;
        res = PhxExtLinkEnable(&ops, &port, &sink, &timing, NULL, NULL, NULL, &active);
        CHECK(res.Status == PHX_EXT_LINK_ERR_AUX, "AUX_SHORT_WRITE_REJECTED");
    }
}

/* ============================================================================
 * 2. Pipe 0 Protection & USB4 DPIA Guards
 * ========================================================================== */

static void test_pipe0_and_dpia_guards(void)
{
    MockDpHw hw;
    PHX_EXT_LINK_OPS ops;
    PHX_EXT_LINK_PORT p;
    PHX_EXT_LINK_SINK sink;
    PHX_EXT_LINK_RESULT res;

    mock_dp_init(&hw);
    ops = make_ops(&hw, 1);

    p = make_port(1u, 0u); p.AuxEngine = 0u;
    res = PhxExtLinkProbe(&ops, &p, &sink, NULL);
    CHECK(res.Status == PHX_EXT_LINK_ERR_PIPE0_FORBIDDEN && res.Stage == PHX_EXT_STAGE_VALIDATE_PORT, "PIPE0_AUX0_FORBIDDEN");

    p = make_port(1u, 0u); p.PhyId = 0u;
    res = PhxExtLinkProbe(&ops, &p, &sink, NULL);
    CHECK(res.Status == PHX_EXT_LINK_ERR_PIPE0_FORBIDDEN, "PIPE0_PHY0_FORBIDDEN");

    p = make_port(1u, 0u); p.DigBeIndex = 0u;
    res = PhxExtLinkProbe(&ops, &p, &sink, NULL);
    CHECK(res.Status == PHX_EXT_LINK_ERR_PIPE0_FORBIDDEN, "PIPE0_DIGBE0_FORBIDDEN");

    p = make_port(1u, 0u); p.StreamEncIndex = 0u;
    res = PhxExtLinkProbe(&ops, &p, &sink, NULL);
    CHECK(res.Status == PHX_EXT_LINK_ERR_PIPE0_FORBIDDEN, "PIPE0_STREAMENC0_FORBIDDEN");

    p = make_port(1u, 0u); p.HpdEngine = 0u;
    res = PhxExtLinkProbe(&ops, &p, &sink, NULL);
    CHECK(res.Status == PHX_EXT_LINK_ERR_PIPE0_FORBIDDEN, "PIPE0_HPD0_FORBIDDEN");

    p = make_port(1u, 0u); p.OtgIndex = 0u;
    res = PhxExtLinkProbe(&ops, &p, &sink, NULL);
    CHECK(res.Status == PHX_EXT_LINK_ERR_PIPE0_FORBIDDEN, "PIPE0_OTG0_FORBIDDEN");

    /* USB4 DPIA flag or PhyId > 4 fails closed. */
    p = make_port(1u, PHX_PORT_USB_C); p.IsUsb4Dpia = 1u;
    res = PhxExtLinkProbe(&ops, &p, &sink, NULL);
    CHECK(res.Status == PHX_EXT_LINK_ERR_DPIA_UNSUP, "DPIA_FLAG_REFUSED");

    p = make_port(1u, PHX_PORT_USB_C); p.PhyId = 5u;
    res = PhxExtLinkProbe(&ops, &p, &sink, NULL);
    CHECK(res.Status == PHX_EXT_LINK_ERR_DPIA_UNSUP, "DPIA_PHY5_REFUSED");

    CHECK(hw.trace_count == 0u && hw.pipe0_touched == 0, "PIPE0_DPIA_REFUSALS_ZERO_MMIO");
}

/* ============================================================================
 * 3. LTTPR One-Hot, Probe Order, 0x2200 Ext Caps, SINK_COUNT, HDMI PCON
 * ========================================================================== */

static void test_probe_lttpr_extcap_sinkcount_and_pcon(void)
{
    MockDpHw hw;
    PHX_EXT_LINK_OPS ops;
    PHX_EXT_LINK_PORT port;
    PHX_EXT_LINK_SINK sink;
    PHX_EXT_LINK_TIMING timing;
    PHX_EXT_LINK_ACTIVE active;
    PHX_EXT_LINK_RESULT res;
    uint32_t i;
    int idxRxCtrl1 = -1;
    int idxF0000 = -1;
    int idx00000 = -1;

    /* One-hot LTTPR repeater count exhaustive checks (Linux dp_parse_lttpr_repeater_count). */
    CHECK(PhxDpParseLttprRepeaterCount(0x80u) == 1u &&
          PhxDpParseLttprRepeaterCount(0x40u) == 2u &&
          PhxDpParseLttprRepeaterCount(0x20u) == 3u &&
          PhxDpParseLttprRepeaterCount(0x10u) == 4u &&
          PhxDpParseLttprRepeaterCount(0x08u) == 5u &&
          PhxDpParseLttprRepeaterCount(0x04u) == 6u &&
          PhxDpParseLttprRepeaterCount(0x02u) == 7u &&
          PhxDpParseLttprRepeaterCount(0x01u) == 8u,
          "LTTPR_ONEHOT_1_TO_8_VALID");
    CHECK(PhxDpParseLttprRepeaterCount(0x00u) == 0u &&
          PhxDpParseLttprRepeaterCount(0x03u) == 0u &&
          PhxDpParseLttprRepeaterCount(0xFFu) == 0u &&
          PhxDpParseLttprRepeaterCount(0xC0u) == 0u,
          "LTTPR_INVALID_BITPATTERNS_REJECTED");

    /* Verify: 3.2 ms AUX timeout -> 0xF0000 LTTPR BEFORE 0x00000 -> LTTPR cap clamp -> 0x2200 ext cap! */
    mock_dp_init(&hw);
    ops = make_ops(&hw, 1);
    port = make_port(1u, 0u);
    hw.dpcd_f0000[0] = 0x14u;
    hw.dpcd_f0000[1] = PHX_DP_RATE_HBR2; /* LTTPR caps rate to HBR2! */
    hw.dpcd_f0000[2] = 0x40u;            /* 2 LTTPR repeaters */
    hw.dpcd_f0000[4] = 0x02u;            /* LTTPR caps lanes to 2! */
    hw.dpcd_00[0] = 0x12u;               /* Legacy 0x0000 reports 1.2 / HBR */
    hw.dpcd_00[1] = PHX_DP_RATE_HBR;
    hw.dpcd_00[2] = 0x84u;
    hw.dpcd_00[14] = 0x80u;              /* ExtendedRxCap = 1! */
    /* Extended 0x2200 reports DP 1.4 / HBR3 / 4 lanes / TPS3+4 / 8 ms RD interval. */
    hw.dpcd_2200[0] = 0x14u;
    hw.dpcd_2200[1] = PHX_DP_RATE_HBR3;
    hw.dpcd_2200[2] = 0xC4u;
    hw.dpcd_2200[3] = 0x80u;
    hw.dpcd_2200[14] = 0x02u;

    res = PhxExtLinkProbe(&ops, &port, &sink, NULL);
    CHECK(res.Status == PHX_EXT_LINK_OK, "PROBE_LTTPR_AND_EXTCAP_OK");
    CHECK(sink.DpcdRev == 0x14u && sink.Tps3Supported == 1u && sink.Tps4Supported == 1u &&
          sink.TrainingRdInterval == 2u, "PROBE_EXTCAP_0X2200_APPLIED");
    CHECK(sink.LttprCount == 2u && sink.MaxLinkRate == PHX_DP_RATE_HBR2 && sink.MaxLaneCount == 2u &&
          hw.dpcd_f000a == 0x40u && hw.dpcd_f0002_written == 0,
          "PROBE_LTTPR_CAPS_CLAMPED_SINK");

    {
        uint32_t rxCtrl1Reg = BC250_PHX_DCN314_DP_AUX0_AUX_DPHY_RX_CONTROL1 + BC250_PHX_DCN314_AUX_STRIDE;
        uint32_t v = hw.seg2[rxCtrl1Reg];
        CHECK(((v & BC250_PHX_DCN314_AUX_RX_TIMEOUT_LEN_MASK) >> BC250_PHX_DCN314_AUX_RX_TIMEOUT_LEN_SHIFT) == 100u &&
              ((v & BC250_PHX_DCN314_AUX_RX_TIMEOUT_LEN_MUL_MASK) >> BC250_PHX_DCN314_AUX_RX_TIMEOUT_LEN_MUL_SHIFT) == 2u,
              "PROBE_AUX_3200US_TIMEOUT_PROGRAMMED");
        for (i = 0u; i < hw.trace_count; i++) {
            if (hw.trace[i].op == MTRACE_REG2_WRITE && hw.trace[i].addr == rxCtrl1Reg && idxRxCtrl1 < 0) {
                idxRxCtrl1 = (int)i;
            } else if (hw.trace[i].op == MTRACE_DPCD_RD && hw.trace[i].addr == PHX_DPCD_LTTPR_REV && idxF0000 < 0) {
                idxF0000 = (int)i;
            } else if (hw.trace[i].op == MTRACE_DPCD_RD && hw.trace[i].addr == PHX_DPCD_REV && idx00000 < 0) {
                idx00000 = (int)i;
            }
        }
        CHECK(idxRxCtrl1 >= 0 && idxF0000 > idxRxCtrl1 && idx00000 > idxF0000,
              "PROBE_ORDER_AUX_TIMEOUT_THEN_LTTPR_BEFORE_0X0000");
    }

    /* Invalid LTTPR count (0xFF) must NOT set LttprTransparentSet and MUST restore
     * saved AUX_DPHY_RX_CONTROL1 (L1). */
    mock_dp_init(&hw);
    {
        uint32_t rxCtrl1Reg = BC250_PHX_DCN314_DP_AUX0_AUX_DPHY_RX_CONTROL1 + BC250_PHX_DCN314_AUX_STRIDE;
        hw.seg2[rxCtrl1Reg] = 0x00000123u;
        hw.dpcd_f0000[0] = 0x14u;
        hw.dpcd_f0000[2] = 0xFFu;
        res = PhxExtLinkProbe(&ops, &port, &sink, NULL);
        CHECK(res.Status == PHX_EXT_LINK_OK && sink.LttprCount == 0u && sink.LttprTransparentSet == 0u &&
              hw.seg2[rxCtrl1Reg] == 0x00000123u,
              "PROBE_LTTPR_0XFF_IGNORED_AND_AUX_TIMEOUT_RESTORED");
    }

    /* Pre-1.4 LTTPR revision (< 0x14) with valid one-hot repeater count (0x80) must
     * treat LTTPR as absent (LttprCount == 0), skip transparent mode, avoid clamping
     * sink caps, and restore saved AUX_DPHY_RX_CONTROL1. */
    mock_dp_init(&hw);
    {
        uint32_t rxCtrl1Reg = BC250_PHX_DCN314_DP_AUX0_AUX_DPHY_RX_CONTROL1 + BC250_PHX_DCN314_AUX_STRIDE;
        hw.seg2[rxCtrl1Reg] = 0x00000123u;
        hw.dpcd_f0000[0] = 0x10u;            /* Pre-1.4 LTTPR revision */
        hw.dpcd_f0000[1] = PHX_DP_RATE_HBR;  /* Must not clamp sink HBR3 */
        hw.dpcd_f0000[2] = 0x80u;            /* Valid one-hot count = 1 */
        hw.dpcd_f0000[4] = 0x02u;            /* Must not clamp sink 4 lanes */
        res = PhxExtLinkProbe(&ops, &port, &sink, NULL);
        CHECK(res.Status == PHX_EXT_LINK_OK &&
              sink.LttprRev == 0x10u &&
              sink.LttprCount == 0u &&
              sink.LttprTransparentSet == 0u &&
              hw.dpcd_f0000[3] == 0u &&
              hw.dpcd_f000a == 0u &&
              hw.seg2[rxCtrl1Reg] == 0x00000123u &&
              sink.MaxLinkRate == PHX_DP_RATE_HBR3 &&
              sink.MaxLaneCount == 4u,
              "PROBE_LTTPR_REV_BELOW_14_IGNORED_AND_AUX_TIMEOUT_RESTORED");
    }

    /* Branch device with SINK_COUNT == 0 must fail closed at PHX_EXT_STAGE_SINK_COUNT! */
    mock_dp_init(&hw);
    hw.dpcd_00[5] = 0x01u; /* DOWNSTREAMPORT_PRESENT */
    hw.dpcd_200[0] = 0x00u; /* SINK_COUNT = 0 */
    res = PhxExtLinkProbe(&ops, &port, &sink, NULL);
    CHECK(res.Status == PHX_EXT_LINK_ERR_NO_SINK && res.Stage == PHX_EXT_STAGE_SINK_COUNT,
          "PROBE_BRANCH_ZERO_SINK_COUNT_REFUSED");

    /* Negative control (H2): DPCD 0x00005 = PORT_PRESENT | FMT_CONVERSION (0x09,
     * DETAILED_CAP_INFO_AVAILABLE bit 4 == 0) MUST NOT read DPCD 0x00080! */
    mock_dp_init(&hw);
    hw.dpcd_00[5] = LINUX_DP_DWN_STRM_PORT_PRESENT | LINUX_DP_DWN_STRM_PORT_FMT_CONVERSION;
    hw.dpcd_200[0] = 0x01u;
    hw.dpcd_80[0] = LINUX_DOWN_STREAM_DETAILED_HDMI;
    hw.dpcd_80[1] = 120u;
    hw.dpcd_80[2] = 0x00u;
    res = PhxExtLinkProbe(&ops, &port, &sink, NULL);
    {
        int read0080 = 0;
        for (i = 0u; i < hw.trace_count; i++) {
            if (hw.trace[i].op == MTRACE_DPCD_RD && hw.trace[i].addr == PHX_DPCD_DOWNSTREAM_PORT_0) {
                read0080 = 1;
            }
        }
        CHECK(res.Status == PHX_EXT_LINK_OK && read0080 == 0 &&
              sink.BranchMaxTmdsClockKhz == 0u && sink.BranchMaxBpc == 0u,
              "PROBE_BRANCH_0X09_NO_DETAILED_CAP_SKIPS_0X0080");
    }

    /* DP++ (DOWN_STREAM_DETAILED_DP_PLUS_PLUS == 5) detailed caps at 0x0080:
     * max TMDS = 240 * 2500 = 600000 kHz, max BPC = 10. */
    mock_dp_init(&hw);
    hw.dpcd_00[5] = LINUX_DP_DWN_STRM_PORT_PRESENT | LINUX_DP_DETAILED_CAP_INFO_AVAILABLE;
    hw.dpcd_200[0] = 0x01u;
    hw.dpcd_80[0] = LINUX_DOWN_STREAM_DETAILED_DP_PLUS_PLUS;
    hw.dpcd_80[1] = 240u;  /* 600 MHz */
    hw.dpcd_80[2] = 0x01u; /* 10 bpc max */
    res = PhxExtLinkProbe(&ops, &port, &sink, NULL);
    CHECK(res.Status == PHX_EXT_LINK_OK &&
          sink.IsBranch == 1u && sink.SinkCount == 1u &&
          sink.BranchMaxTmdsClockKhz == 600000u && sink.BranchMaxBpc == 10u,
          "PROBE_DP_PLUSPLUS_0X0080_PARSED");

    /* DVI (DOWN_STREAM_DETAILED_DVI == 2) detailed caps at 0x0080:
     * parses TMDS clock ONLY, never HDMI BPC. */
    mock_dp_init(&hw);
    hw.dpcd_00[5] = LINUX_DP_DWN_STRM_PORT_PRESENT | LINUX_DP_DETAILED_CAP_INFO_AVAILABLE;
    hw.dpcd_200[0] = 0x01u;
    hw.dpcd_80[0] = LINUX_DOWN_STREAM_DETAILED_DVI;
    hw.dpcd_80[1] = 66u;   /* 165 MHz */
    hw.dpcd_80[2] = 0x01u; /* Non-zero byte 2 must NOT be parsed as HDMI BPC */
    res = PhxExtLinkProbe(&ops, &port, &sink, NULL);
    CHECK(res.Status == PHX_EXT_LINK_OK &&
          sink.BranchMaxTmdsClockKhz == 165000u && sink.BranchMaxBpc == 0u,
          "PROBE_DVI_0X0080_TMDS_ONLY_NO_HDMI_BPC");

    /* HDMI PCON (DOWN_STREAM_DETAILED_HDMI == 3) detailed caps at 0x0080:
     * max TMDS = 120 * 2500 = 300000 kHz, max BPC = 8. */
    mock_dp_init(&hw);
    hw.dpcd_00[5] = LINUX_DP_DWN_STRM_PORT_PRESENT | LINUX_DP_DETAILED_CAP_INFO_AVAILABLE;
    hw.dpcd_200[0] = 0x01u;
    hw.dpcd_80[0] = LINUX_DOWN_STREAM_DETAILED_HDMI;
    hw.dpcd_80[1] = 120u;  /* 300 MHz */
    hw.dpcd_80[2] = 0x00u; /* 8 bpc max */
    res = PhxExtLinkProbe(&ops, &port, &sink, NULL);
    CHECK(res.Status == PHX_EXT_LINK_OK &&
          sink.IsBranch == 1u && sink.SinkCount == 1u &&
          sink.BranchMaxTmdsClockKhz == 300000u && sink.BranchMaxBpc == 8u,
          "PROBE_HDMI_PCON_0X0080_PARSED");

    /* Timing exceeding PCON TMDS clock or BPC is refused cleanly before touching HW! */
    timing = make_1440p60();
    timing.PixelClockKhz = 350000u;
    res = PhxExtLinkEnable(&ops, &port, &sink, &timing, NULL, NULL, NULL, &active);
    CHECK(res.Status == PHX_EXT_LINK_ERR_PCON_LIMIT && res.Stage == PHX_EXT_STAGE_BW_ADMISSION,
          "ENABLE_EXCEEDS_PCON_TMDS_REFUSED");

    timing = make_1440p60();
    timing.Bpc = 10u;
    res = PhxExtLinkEnable(&ops, &port, &sink, &timing, NULL, NULL, NULL, &active);
    CHECK(res.Status == PHX_EXT_LINK_ERR_PCON_LIMIT && res.Stage == PHX_EXT_STAGE_BW_ADMISSION,
          "ENABLE_EXCEEDS_PCON_BPC_REFUSED");
}

/* ============================================================================
 * 4. Enable: DP_DTO, Uniform VS/PE, C1/C2/C3/C4/H2/H6/H7, Rollback, M6 Bounds
 * ========================================================================== */

static void test_enable_training_dp_dto_stream_and_rollback(void)
{
    MockDpHw hw;
    PHX_EXT_LINK_OPS ops;
    PHX_EXT_LINK_PORT port;
    PHX_EXT_LINK_SINK sink;
    PHX_EXT_LINK_TIMING timing;
    PHX_EXT_LINK_ACTIVE active;
    PHX_EXT_LINK_RESULT res;
    uint8_t vsOut = 0u;
    uint8_t peOut = 0u;

    /* Pure maximize_lane_settings unit check (C4). */
    {
        uint8_t rv[4] = { 1u, 2u, 0u, 1u };
        uint8_t rp[4] = { 2u, 0u, 1u, 0u };
        PhxDpMaximizeLaneSettings(rv, rp, 4u, &vsOut, &peOut);
        CHECK(vsOut == 2u && peOut == 1u, "MAXIMIZE_LANE_SETTINGS_CLAMPS_PE_TO_3_MINUS_VS");
    }

    /* Full Enable on USB-C 2-lane hub with asymmetric CR adjust, split FE=1/BE=2,
     * OTG1 DP_DTO, 64 ms EQ interval (code 6) via yielding SleepUs, and OnOtgReady hook! */
    mock_dp_init(&hw);
    hw.use_dynamic_training = 1;
    hw.asym_lane_adj = 1;
    hw.cr_needed_vs = 2u;
    hw.cr_needed_pe = 1u;
    hw.eq_passes_on_attempt = 2;
    hw.alt_reply.is_usb = 1u;
    hw.alt_reply.is_dp4 = 0u;
    hw.dpcd_00[14] = 0x06u; /* 64000 us EQ interval */
    ops = make_ops(&hw, 1);
    port = make_port(1u, PHX_PORT_USB_C);
    port.DigBeIndex = 2u;
    port.PhyId = 2u;
    port.HpdEngine = 2u;
    port.OtgIndex = 1u;

    res = PhxExtLinkProbe(&ops, &port, &sink, NULL);
    CHECK(res.Status == PHX_EXT_LINK_OK && sink.AltInfo.ClampedMaxLanes == 2u && sink.MaxLaneCount == 2u,
          "USBC_2LANE_HUB_CLAMP");

    timing = make_1440p60();
    hw.seg2[BC250_PHX_DCN314_DIG0_DIG_FE_CNTL + BC250_PHX_DCN314_DIG_STRIDE] |=
        BC250_PHX_DCN314_DIG_FE_SYMCLK_FE_ON_MASK;
    hw.trace_count = 0u;
    hw.dpcd_600 = 0x02u; /* Recommit after D3, with no second probe. */
    res = PhxExtLinkEnable(&ops, &port, &sink, &timing, mock_otg_ready_cb, mock_otg_stop_cb, &hw, &active);
    CHECK(res.Status == PHX_EXT_LINK_OK && res.Stage == PHX_EXT_STAGE_COMPLETE, "ENABLE_FULL_OK");
    {
        int enable = -1, wake = -1, wait = -1, train = -1;
        uint32_t i;
        for (i = 0u; i < hw.trace_count; ++i) {
            const MockTraceEntry *e = &hw.trace[i];
            if (e->op == MTRACE_DMUB_TX && e->val == PHX_ATOM_TX_ACTION_ENABLE) enable = (int)i;
            if (e->op == MTRACE_DPCD_WR && e->addr == PHX_DPCD_SET_POWER && e->extra == 1u) wake = (int)i;
            if (e->op == MTRACE_SLEEP && e->val >= 1000u) wait = (int)i;
            if (e->op == MTRACE_DPCD_WR && e->addr == PHX_DPCD_LINK_BW_SET) {
                train = (int)i;
                break;
            }
        }
        CHECK(enable >= 0 && wake > enable && wait > wake && train > wait && hw.dpcd_600 == 1u,
              "RECOMMIT_WAKES_D3_SINK_AFTER_PHY_AND_BEFORE_TRAINING");
    }
    CHECK(active.LaneCount == 2u && active.LinkRate == PHX_DP_RATE_HBR3 &&
          active.UniformVoltSwing == 2u && active.UniformPreEmph == 1u,
          "ENABLE_ASYM_CR_MAXIMIZED_UNIFORM_VS2_PE1");
    /* C1, H2 & H3: mode == 0x00, digfe_sel == 0; DPCD 0x103..0x104 carries full
     * laneByte (DP_LANE_SET__3_5DB_0_8V | DP_TRAIN_MAX_PRE_EMPHASIS_REACHED = 0x2A)
     * while DMUB SETUP_VSEMPH carries ONLY atomfirmware.h DP_LANE_SET__3_5DB_0_8V
     * (0x0A == dpcd & 0x1B), never 0x04 or 0x20! */
    CHECK(hw.last_tx_mode == 0x00u && hw.last_tx_digfe_sel == 0u &&
          hw.dpcd_100[3] == hw.dpcd_100[4] &&
          hw.dpcd_100[3] == (LINUX_ATOM_DP_LANE_SET_3_5DB_0_8V | LINUX_DP_TRAIN_MAX_PRE_EMPHASIS_REACHED) &&
          hw.last_vsemph_byte == LINUX_ATOM_DP_LANE_SET_3_5DB_0_8V &&
          hw.last_vsemph_byte == (hw.dpcd_100[3] & LINUX_ATOM_DPLANESET_VALID_MASK) &&
          (hw.last_vsemph_byte & LINUX_ATOM_DPLANESET_FORBIDDEN_MAX_FLAGS) == 0u,
          "ENABLE_C1_MODE0_H2_DIGFESEL0_C4_UNIFORM_DMUB_DPCD");
    /* C2: DP_CONFIG, scrambler BS count 0x1FF, INTERNAL_CTRL=0, FRAMING_CNTL, LT_COMPLETE=1. */
    {
        uint32_t d = 2u * BC250_PHX_DCN314_DIG_STRIDE;
        CHECK((hw.seg2[BC250_PHX_DCN314_DP0_DP_CONFIG + d] & BC250_PHX_DCN314_DP_CONFIG_UDI_LANES_MASK) == 1u,
              "ENABLE_C2_DP_UDI_LANES_2L_IS_1");
        CHECK((hw.seg2[BC250_PHX_DCN314_DP0_DP_DPHY_SCRAM_CNTL + d] &
               (BC250_PHX_DCN314_DP_DPHY_SCRAMBLER_ADVANCE_MASK | BC250_PHX_DCN314_DP_DPHY_SCRAMBLER_BS_COUNT_MASK)) ==
              (BC250_PHX_DCN314_DP_DPHY_SCRAMBLER_ADVANCE_MASK | (0x1FFu << BC250_PHX_DCN314_DP_DPHY_SCRAMBLER_BS_COUNT_SHIFT)),
              "ENABLE_C2_SCRAMBLER_ADVANCE_AND_BS_0X1FF");
        CHECK(hw.seg2[BC250_PHX_DCN314_DP0_DP_DPHY_INTERNAL_CTRL + d] == 0u &&
              hw.seg2[BC250_PHX_DCN314_DP0_DP_DPHY_TRAINING_PATTERN_SEL + d] == 0u &&
              (hw.seg2[BC250_PHX_DCN314_DP0_DP_LINK_FRAMING_CNTL + d] & BC250_PHX_DCN314_DP_IDLE_BS_INTERVAL_MASK) == 0x2000u &&
              (hw.seg2[BC250_PHX_DCN314_DP0_DP_LINK_FRAMING_CNTL + d] & BC250_PHX_DCN314_DP_VID_ENHANCED_FRAME_MODE_MASK) != 0u &&
              (hw.seg2[BC250_PHX_DCN314_DP0_DP_LINK_CNTL + d] & BC250_PHX_DCN314_DP_LINK_TRAINING_COMPLETE_MASK) != 0u,
              "ENABLE_C2_PASSTHROUGH_FRAMING_AND_COMPLETE");
    }
    /* C3: Real DCCG DP_DTO1 programmed, OTG0 bits [2:0] untouched! */
    CHECK(hw.seg1[BC250_PHX_DCN314_DP_DTO0_PHASE + BC250_PHX_DCN314_DCCG_OTG_STRIDE] == 241500000u &&
          hw.seg1[BC250_PHX_DCN314_DP_DTO0_MODULO + BC250_PHX_DCN314_DCCG_OTG_STRIDE] == 600000000u &&
          (hw.seg1[BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL + BC250_PHX_DCN314_DCCG_OTG_STRIDE] &
           (BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN | BC250_PHX_DCN314_PIXRATE_PIPE0_DTO_SRC_MASK)) ==
          (BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN | (1u << BC250_PHX_DCN314_PIXRATE_PIPE0_DTO_SRC_SHIFT)) &&
          (hw.seg1[BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV] & 0x3Fu) == (0x06u | (3u << 4u)) &&
          hw.pipe0_touched == 0,
          "ENABLE_C3_DP_DTO1_AND_PIPE0_UNTOUCHED");
    /* H6: DP_MSA_MISC0 async (0x20, bit 0 == 0), DP_SEC_CNTL == 0, DIG_FIFO_ENABLE after VID_STREAM. */
    {
        uint32_t s = 1u * BC250_PHX_DCN314_DIG_STRIDE;
        uint32_t misc0 = (hw.seg2[BC250_PHX_DCN314_DP0_DP_MSA_COLORIMETRY + s] & BC250_PHX_DCN314_DP_MSA_MISC0_MASK) >>
                         BC250_PHX_DCN314_DP_MSA_MISC0_SHIFT;
        CHECK(misc0 == 0x20u && hw.seg2[BC250_PHX_DCN314_DP0_DP_SEC_CNTL + s] == 0u &&
              (hw.seg2[BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0 + s] & BC250_PHX_DCN314_DIG_FIFO_ENABLE_MASK) != 0u &&
              (hw.seg2[BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0 + s] & BC250_PHX_DCN314_DIG_FIFO_OUTPUT_PIXEL_MODE_MASK) == 0u,
              "ENABLE_H6_ASYNC_MISC0_0X20_SEC0_DIG_FIFO_ON");
    }
    /* H7: 0x107/0x108 written, SleepUs used for 64 ms EQ & 5 ms post-idle, post-idle check ran! */
    CHECK(hw.dpcd_100[7] == 0x00u && hw.dpcd_100[8] == 0x01u &&
          hw.sleep_calls >= 3u && hw.last_sleep_us == 5000u && hw.post_idle_checks == 1,
          "ENABLE_H7_0X107_0X108_SLEEP_POST_IDLE_CHECK");
    /* Verify OnOtgReady callback ran strictly BEFORE DP_VID_STREAM_ENABLE=1 and DIG_FIFO_ENABLE=1! */
    {
        uint32_t i;
        uint32_t vidReg = BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL + BC250_PHX_DCN314_DIG_STRIDE;
        uint32_t fifoReg = BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0 + BC250_PHX_DCN314_DIG_STRIDE;
        int idxCb = -1, idxVidOn = -1, idxFifoOn = -1;
        for (i = 0u; i < hw.trace_count; i++) {
            if (hw.trace[i].op == MTRACE_OTG_CB && idxCb < 0) {
                idxCb = (int)i;
            } else if (hw.trace[i].op == MTRACE_REG2_WRITE && hw.trace[i].addr == vidReg &&
                       (hw.trace[i].val & BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK) != 0u && idxVidOn < 0) {
                idxVidOn = (int)i;
            } else if (hw.trace[i].op == MTRACE_REG2_WRITE && hw.trace[i].addr == fifoReg &&
                       (hw.trace[i].val & BC250_PHX_DCN314_DIG_FIFO_ENABLE_MASK) != 0u && idxFifoOn < 0) {
                idxFifoOn = (int)i;
            }
        }
        CHECK(hw.otg_cb_calls == 1 && idxCb >= 0 && idxVidOn > idxCb && idxFifoOn > idxVidOn,
              "STREAM_UNBLANK_DIG_FIFO_ENABLED_AFTER_VID_STREAM");
    }

    /* Bandwidth-descending fallback order + post-idle link-loss fallback:
     * 4L HBR3 fails post-idle -> disables PHY & clears LT_COMPLETE -> tries 4L HBR2 -> succeeds! */
    mock_dp_init(&hw);
    hw.use_dynamic_training = 1;
    hw.fail_post_idle_once = 1;
    port = make_port(1u, 0u);
    res = PhxExtLinkProbe(&ops, &port, &sink, NULL);
    CHECK(res.Status == PHX_EXT_LINK_OK, "FALLBACK_PROBE_OK");
    hw.trace_count = 0u;
    res = PhxExtLinkEnable(&ops, &port, &sink, &timing, NULL, NULL, NULL, &active);
    CHECK(res.Status == PHX_EXT_LINK_OK && active.FallbackSteps == 1u &&
          active.LaneCount == 4u && active.LinkRate == PHX_DP_RATE_HBR2 &&
          hw.fallback_seq_count == 2u &&
          hw.fallback_seq_lanes[0] == 4u && hw.fallback_seq_rates[0] == PHX_DP_RATE_HBR3 &&
          hw.fallback_seq_lanes[1] == 4u && hw.fallback_seq_rates[1] == PHX_DP_RATE_HBR2,
          "ENABLE_BW_DESCENDING_FALLBACK_ON_POST_IDLE_LOSS");
    {
        uint32_t i;
        uint32_t ltReg = BC250_PHX_DCN314_DP0_DP_LINK_CNTL + BC250_PHX_DCN314_DIG_STRIDE;
        int idxEn0 = -1, idxDis = -1, idxLtClr = -1, idxEn1 = -1;
        for (i = 0u; i < hw.trace_count; i++) {
            if (hw.trace[i].op == MTRACE_DMUB_TX && hw.trace[i].val == PHX_ATOM_TX_ACTION_ENABLE) {
                if (idxEn0 < 0) {
                    idxEn0 = (int)i;
                } else if (idxEn1 < 0) {
                    idxEn1 = (int)i;
                }
            } else if (idxEn0 >= 0 && idxDis < 0 &&
                       hw.trace[i].op == MTRACE_DMUB_TX &&
                       hw.trace[i].val == PHX_ATOM_TX_ACTION_DISABLE) {
                idxDis = (int)i;
            } else if (idxDis >= 0 && idxLtClr < 0 &&
                       hw.trace[i].op == MTRACE_REG2_WRITE && hw.trace[i].addr == ltReg &&
                       (hw.trace[i].val & BC250_PHX_DCN314_DP_LINK_TRAINING_COMPLETE_MASK) == 0u) {
                idxLtClr = (int)i;
            }
        }
        CHECK(idxEn0 >= 0 && idxDis > idxEn0 && idxLtClr > idxDis && idxEn1 > idxLtClr,
              "FALLBACK_DISABLES_PHY_AND_CLEARS_LT_COMPLETE_BETWEEN_ATTEMPTS");
    }

    /* Enable guard: OnOtgReady != NULL && OnOtgStop == NULL fails closed at VALIDATE_PORT
     * with zero hardware writes! */
    mock_dp_init(&hw);
    hw.use_dynamic_training = 1;
    hw.trace_count = 0u;
    res = PhxExtLinkEnable(&ops, &port, &sink, &timing, mock_otg_ready_cb, NULL, &hw, &active);
    CHECK(res.Status == PHX_EXT_LINK_ERR_ARGS && res.Stage == PHX_EXT_STAGE_VALIDATE_PORT &&
          hw.trace_count == 0u && hw.otg_cb_calls == 0,
          "ENABLE_OTG_READY_WITHOUT_STOP_REFUSED_ZERO_MMIO");

    /* Rollback (i): CR failure BEFORE OnOtgReady -> OnOtgStop NOT called, DP_DTO disabled!
     * Also verifies H3 at VS=3/PE=0: DPCD 0x103 carries BOTH 0x04 and 0x20 while DMUB
     * SETUP_VSEMPH strips 0x24 via & 0x1B. */
    mock_dp_init(&hw);
    hw.use_dynamic_training = 1;
    hw.force_cr_never_lock = 1;
    hw.cr_needed_vs = 3u;
    res = PhxExtLinkEnable(&ops, &port, &sink, &timing, mock_otg_ready_cb, mock_otg_stop_cb, &hw, &active);
    CHECK(res.Status == PHX_EXT_LINK_ERR_TRAIN_CR && res.Detail == 4u &&
          hw.otg_cb_calls == 0 && hw.otg_stop_calls == 0 &&
          (hw.seg1[BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL + BC250_PHX_DCN314_DCCG_OTG_STRIDE] &
           BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) == 0u,
          "CR_MAX_VS_IMMEDIATE_EXIT_AND_NO_OTG_STOP");
    CHECK(hw.dpcd_100[3] == (LINUX_ATOM_DP_LANE_SET_0DB_1_2V | LINUX_ATOM_DPLANESET_FORBIDDEN_MAX_FLAGS) &&
          hw.last_vsemph_byte == LINUX_ATOM_DP_LANE_SET_0DB_1_2V &&
          hw.last_vsemph_byte == (hw.dpcd_100[3] & LINUX_ATOM_DPLANESET_VALID_MASK) &&
          (hw.last_vsemph_byte & LINUX_ATOM_DPLANESET_FORBIDDEN_MAX_FLAGS) == 0u,
          "ENABLE_H3_VSEMPH_STRIPS_0X04_AND_0X20_AT_VS3");

    /* Rollback (ii): OnOtgReady failure + OnOtgStop OK -> calls OnOtgStop while DP_DTO ON,
     * then disables PHY, disconnects FE/BE, and disables DP_DTO! */
    mock_dp_init(&hw);
    hw.use_dynamic_training = 1;
    hw.otg_cb_rc = -42;
    hw.otg_stop_rc = 0;
    hw.otg_stop_otg_index = 1u;
    res = PhxExtLinkEnable(&ops, &port, &sink, &timing, mock_otg_ready_cb, mock_otg_stop_cb, &hw, &active);
    CHECK(res.Status == PHX_EXT_LINK_ERR_OTG_CALLBACK && res.Stage == PHX_EXT_STAGE_OTG_READY_CB &&
          hw.otg_cb_calls == 1 && hw.otg_stop_calls == 1 && hw.otg_stop_saw_dto_on == 1 &&
          hw.last_tx_action == PHX_ATOM_TX_ACTION_DISABLE &&
          (hw.seg1[BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL + BC250_PHX_DCN314_DCCG_OTG_STRIDE] &
           BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) == 0u &&
          (hw.seg2[BC250_PHX_DCN314_DP0_DP_LINK_CNTL + BC250_PHX_DCN314_DIG_STRIDE] &
           BC250_PHX_DCN314_DP_LINK_TRAINING_COMPLETE_MASK) == 0u,
          "ENABLE_OTG_CB_FAIL_FULL_ROLLBACK");

    /* Rollback (iii): OnOtgReady failure + OnOtgStop failure -> leaves DP_DTO ENABLED
     * and surfaces PHX_EXT_STAGE_OTG_STOP_CB! */
    mock_dp_init(&hw);
    hw.use_dynamic_training = 1;
    hw.otg_cb_rc = -42;
    hw.otg_stop_rc = -88;
    hw.otg_stop_otg_index = 1u;
    res = PhxExtLinkEnable(&ops, &port, &sink, &timing, mock_otg_ready_cb, mock_otg_stop_cb, &hw, &active);
    CHECK(res.Status == PHX_EXT_LINK_ERR_OTG_CALLBACK && res.Stage == PHX_EXT_STAGE_OTG_STOP_CB &&
          res.Detail == (uint32_t)-88 && hw.otg_stop_calls == 1 && hw.otg_stop_saw_dto_on == 1 &&
          (hw.seg1[BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL + BC250_PHX_DCN314_DCCG_OTG_STRIDE] &
           BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) != 0u,
          "ENABLE_OTG_READY_FAIL_AND_OTG_STOP_FAIL_KEEPS_DP_DTO");

    /* Rollback (iv): OnOtgReady OK + STREAM_UNBLANK timeout + OnOtgStop failure ->
     * invokes OnOtgStop and leaves DP_DTO ENABLED! */
    mock_dp_init(&hw);
    hw.use_dynamic_training = 1;
    hw.otg_cb_rc = 0;
    hw.otg_stop_rc = -99;
    hw.otg_stop_otg_index = 1u;
    hw.seg2[BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL + BC250_PHX_DCN314_DIG_STRIDE] =
        BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK;
    hw.vid_stream_clear_reads = 100000; /* Never clears within 50 ms -> unblank timeout */
    res = PhxExtLinkEnable(&ops, &port, &sink, &timing, mock_otg_ready_cb, mock_otg_stop_cb, &hw, &active);
    CHECK(res.Status == PHX_EXT_LINK_ERR_OTG_CALLBACK && res.Stage == PHX_EXT_STAGE_OTG_STOP_CB &&
          res.Detail == (uint32_t)-99 && hw.otg_cb_calls == 1 && hw.otg_stop_calls == 1 &&
          (hw.seg1[BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL + BC250_PHX_DCN314_DCCG_OTG_STRIDE] &
           BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) != 0u,
          "ENABLE_UNBLANK_FAIL_AND_OTG_STOP_FAIL_KEEPS_DP_DTO");

    /* Rollback (v, L2): rollback polls DP_VID_STREAM_STATUS == 0 BEFORE asserting
     * DP_STEER_FIFO_RESET = 1! */
    mock_dp_init(&hw);
    hw.use_dynamic_training = 1;
    hw.otg_cb_rc = -42;
    hw.otg_stop_rc = 0;
    hw.otg_stop_otg_index = 1u;
    {
        uint32_t i;
        uint32_t vidReg = BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL + BC250_PHX_DCN314_DIG_STRIDE;
        uint32_t steerReg = BC250_PHX_DCN314_DP0_DP_STEER_FIFO + BC250_PHX_DCN314_DIG_STRIDE;
        int idxVidBlank = -1, idxPollWait = -1, idxSteerRst = -1;
        hw.seg2[vidReg] = BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK;
        hw.vid_stream_clear_reads = 3;
        hw.trace_count = 0u;
        res = PhxExtLinkEnable(&ops, &port, &sink, &timing, mock_otg_ready_cb, mock_otg_stop_cb, &hw, &active);
        for (i = 0u; i < hw.trace_count; i++) {
            if (hw.trace[i].op == MTRACE_REG2_WRITE && hw.trace[i].addr == vidReg &&
                (hw.trace[i].val & BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK) == 0u && idxVidBlank < 0) {
                idxVidBlank = (int)i;
            } else if (idxVidBlank >= 0 && idxPollWait < 0 &&
                       (hw.trace[i].op == MTRACE_STALL || hw.trace[i].op == MTRACE_SLEEP)) {
                idxPollWait = (int)i;
            } else if (hw.trace[i].op == MTRACE_REG2_WRITE && hw.trace[i].addr == steerReg &&
                       (hw.trace[i].val & BC250_PHX_DCN314_DP_STEER_FIFO_RESET_MASK) != 0u && idxSteerRst < 0) {
                idxSteerRst = (int)i;
            }
        }
        CHECK(res.Status == PHX_EXT_LINK_ERR_OTG_CALLBACK &&
              hw.vid_stream_clear_reads == 0 &&
              (hw.seg2[vidReg] & BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK) == 0u &&
              idxVidBlank >= 0 && idxPollWait > idxVidBlank && idxSteerRst > idxPollWait,
              "ROLLBACK_POLLS_VID_STREAM_STATUS_BEFORE_STEER_FIFO_RESET");
    }

    /* M6 timing & BPC validation bounds. */
    {
        PHX_EXT_LINK_TIMING bad;
        bad = make_1440p60(); bad.PixelClockKhz = 2000000u;
        CHECK(PhxExtLinkEnable(&ops, &port, &sink, &bad, NULL, NULL, NULL, &active).Status == PHX_EXT_LINK_ERR_ARGS,
              "M6_OVERFLOW_PCLK_REJECTED");
        bad = make_1440p60(); bad.Bpc = 12u;
        CHECK(PhxExtLinkEnable(&ops, &port, &sink, &bad, NULL, NULL, NULL, &active).Status == PHX_EXT_LINK_ERR_ARGS,
              "M6_INVALID_BPC_12_REJECTED");
        bad = make_1440p60(); bad.HBlankEnd = bad.HTotal + 1u;
        CHECK(PhxExtLinkEnable(&ops, &port, &sink, &bad, NULL, NULL, NULL, &active).Status == PHX_EXT_LINK_ERR_ARGS,
              "M6_HBLANK_GT_HTOTAL_REJECTED");
        bad = make_1440p60(); bad.HSyncWidth = bad.HBlankEnd + 1u;
        CHECK(PhxExtLinkEnable(&ops, &port, &sink, &bad, NULL, NULL, NULL, &active).Status == PHX_EXT_LINK_ERR_ARGS,
              "M6_HSYNC_GT_HBLANK_REJECTED");
    }

    /* 10 bpc + ODM 2:1: async MISC0 = 0x40, DIG_FIFO_OUTPUT_PIXEL_MODE = 1, K2 = DIV_BY_2! */
    mock_dp_init(&hw);
    hw.use_dynamic_training = 1;
    timing = make_1440p60();
    timing.Bpc = 10u;
    timing.OdmCombine = 1u;
    res = PhxExtLinkEnable(&ops, &port, &sink, &timing, NULL, NULL, NULL, &active);
    CHECK(res.Status == PHX_EXT_LINK_OK &&
          ((hw.seg2[BC250_PHX_DCN314_DP0_DP_MSA_COLORIMETRY + BC250_PHX_DCN314_DIG_STRIDE] &
            BC250_PHX_DCN314_DP_MSA_MISC0_MASK) >> BC250_PHX_DCN314_DP_MSA_MISC0_SHIFT) == 0x40u &&
          (hw.seg2[BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0 + BC250_PHX_DCN314_DIG_STRIDE] &
           BC250_PHX_DCN314_DIG_FIFO_OUTPUT_PIXEL_MODE_MASK) != 0u &&
          ((hw.seg1[BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV] & BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV_K2_MASK(1u)) >>
           BC250_PHX_DCN314_OTG_PIXEL_RATE_DIV_K2_SHIFT(1u)) == BC250_PHX_DCN314_PIXEL_RATE_DIV_BY_2,
          "ENABLE_10BPC_ODM2_ASYNC_MISC0_0X40_K2_DIV2");
}

/* ============================================================================
 * 5. Call 3: PhxExtLinkDisable Strict Ordering & Full Cleanup
 * ========================================================================== */

static void test_disable_strict_ordering(void)
{
    MockDpHw hw;
    PHX_EXT_LINK_OPS ops;
    PHX_EXT_LINK_PORT port;
    PHX_EXT_LINK_RESULT res;
    uint32_t se = 1u;
    uint32_t vidReg = BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL + se * BC250_PHX_DCN314_DIG_STRIDE;
    uint32_t fifoReg = BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0 + se * BC250_PHX_DCN314_DIG_STRIDE;
    uint32_t steerReg = BC250_PHX_DCN314_DP0_DP_STEER_FIFO + se * BC250_PHX_DCN314_DIG_STRIDE;
    uint32_t ltReg = BC250_PHX_DCN314_DP0_DP_LINK_CNTL + se * BC250_PHX_DCN314_DIG_STRIDE;
    uint32_t beReg = BC250_PHX_DCN314_DIG0_DIG_BE_CNTL + se * BC250_PHX_DCN314_DIG_STRIDE;
    uint32_t dtoReg = BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL + BC250_PHX_DCN314_DCCG_OTG_STRIDE;
    uint32_t i;
    int idxDefer = -1, idxVidOff = -1, idxSteer = -1, idxFifoOff = -1;
    int idxOtgStop = -1, idxD3 = -1, idxPhyDis = -1, idxLtClr = -1, idxBeDisc = -1, idxDtoOff = -1;

    mock_dp_init(&hw);
    ops = make_ops(&hw, 1);
    port = make_port(se, PHX_PORT_USB_C);

    hw.seg2[vidReg] = BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK | BC250_PHX_DCN314_DP_VID_STREAM_STATUS_MASK;
    hw.seg2[fifoReg] = BC250_PHX_DCN314_DIG_FIFO_ENABLE_MASK;
    hw.seg2[ltReg] = BC250_PHX_DCN314_DP_LINK_TRAINING_COMPLETE_MASK;
    hw.seg2[beReg] = (1u << se) << BC250_PHX_DCN314_DIG_BE_FE_SOURCE_SELECT_SHIFT;
    hw.seg1[dtoReg] = BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN;
    hw.vid_stream_clear_reads = 15; /* Forces yielding SleepUs poll after 10 fast stalls! */
    hw.otg_stop_otg_index = 1u;

    res = PhxExtLinkDisable(&ops, &port, mock_otg_stop_cb, &hw);
    CHECK(res.Status == PHX_EXT_LINK_OK && res.Stage == PHX_EXT_STAGE_COMPLETE, "DISABLE_OK");

    for (i = 0u; i < hw.trace_count; i++) {
        if (hw.trace[i].op == MTRACE_REG2_WRITE && hw.trace[i].addr == vidReg) {
            if (((hw.trace[i].val & BC250_PHX_DCN314_DP_VID_STREAM_DIS_DEFER_MASK) >>
                 BC250_PHX_DCN314_DP_VID_STREAM_DIS_DEFER_SHIFT) == 2u && idxDefer < 0) {
                idxDefer = (int)i;
            }
            if ((hw.trace[i].val & BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK) == 0u && idxVidOff < 0) {
                idxVidOff = (int)i;
            }
        } else if (hw.trace[i].op == MTRACE_REG2_WRITE && hw.trace[i].addr == steerReg &&
                   (hw.trace[i].val & BC250_PHX_DCN314_DP_STEER_FIFO_RESET_MASK) != 0u && idxSteer < 0) {
            idxSteer = (int)i;
        } else if (hw.trace[i].op == MTRACE_REG2_WRITE && hw.trace[i].addr == fifoReg &&
                   (hw.trace[i].val & BC250_PHX_DCN314_DIG_FIFO_ENABLE_MASK) == 0u && idxFifoOff < 0) {
            idxFifoOff = (int)i;
        } else if (hw.trace[i].op == MTRACE_OTG_STOP_CB && idxOtgStop < 0) {
            idxOtgStop = (int)i;
        } else if (hw.trace[i].op == MTRACE_DPCD_WR && hw.trace[i].addr == PHX_DPCD_SET_POWER && idxD3 < 0) {
            idxD3 = (int)i;
        } else if (hw.trace[i].op == MTRACE_DMUB_TX && hw.trace[i].val == PHX_ATOM_TX_ACTION_DISABLE && idxPhyDis < 0) {
            idxPhyDis = (int)i;
        } else if (hw.trace[i].op == MTRACE_REG2_WRITE && hw.trace[i].addr == ltReg &&
                   (hw.trace[i].val & BC250_PHX_DCN314_DP_LINK_TRAINING_COMPLETE_MASK) == 0u && idxLtClr < 0) {
            idxLtClr = (int)i;
        } else if (hw.trace[i].op == MTRACE_REG2_WRITE && hw.trace[i].addr == beReg &&
                   (hw.trace[i].val & BC250_PHX_DCN314_DIG_BE_FE_SOURCE_SELECT_MASK) == 0u && idxBeDisc < 0) {
            idxBeDisc = (int)i;
        } else if (hw.trace[i].op == MTRACE_REG1_WRITE && hw.trace[i].addr == dtoReg &&
                   (hw.trace[i].val & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) == 0u && idxDtoOff < 0) {
            idxDtoOff = (int)i;
        }
    }
    CHECK(idxDefer >= 0 && idxVidOff > idxDefer && idxSteer > idxVidOff && idxFifoOff > idxSteer &&
          idxOtgStop > idxFifoOff && idxD3 > idxOtgStop && idxPhyDis > idxD3 &&
          idxLtClr > idxPhyDis && idxBeDisc > idxLtClr && idxDtoOff > idxBeDisc,
          "DISABLE_STRICT_LINUX_ORDER");
    CHECK(hw.otg_stop_calls == 1 && hw.otg_stop_saw_dto_on == 1 &&
          (hw.seg2[ltReg] & BC250_PHX_DCN314_DP_LINK_TRAINING_COMPLETE_MASK) == 0u &&
          (hw.seg2[beReg] & BC250_PHX_DCN314_DIG_BE_FE_SOURCE_SELECT_MASK) == 0u &&
          hw.dpcd_600 == 0x02u &&
          (hw.seg1[dtoReg] & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) == 0u &&
          hw.sleep_calls >= 1u && hw.pipe0_touched == 0 && hw.hdcp_dpcd_touched == 0,
          "DISABLE_CLEARS_LT_FEBE_D3_DTO_YIELDING_NO_PIPE0");

    mock_dp_init(&hw);
    hw.fail_disable = 1;
    hw.seg2[ltReg] = BC250_PHX_DCN314_DP_LINK_TRAINING_COMPLETE_MASK;
    hw.seg1[dtoReg] = BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN;
    res = PhxExtLinkDisable(&ops, &port, mock_otg_stop_cb, &hw);
    CHECK(res.Status == PHX_EXT_LINK_ERR_DMUB && res.Stage == PHX_EXT_STAGE_PHY_DISABLE &&
          !(hw.seg2[ltReg] & BC250_PHX_DCN314_DP_LINK_TRAINING_COMPLETE_MASK) &&
          !(hw.seg1[dtoReg] & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN),
          "DISABLE_REPORTS_DMUB_FAILURE_AND_CONTINUES_CLEANUP");

    /* OnOtgStop failure: MUST leave DP_DTO enabled and return PHX_EXT_STAGE_OTG_STOP_CB! */
    mock_dp_init(&hw);
    hw.seg2[vidReg] = BC250_PHX_DCN314_DP_VID_STREAM_ENABLE_MASK;
    hw.seg1[dtoReg] = BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN;
    hw.otg_stop_otg_index = 1u;
    hw.otg_stop_rc = -77;
    res = PhxExtLinkDisable(&ops, &port, mock_otg_stop_cb, &hw);
    CHECK(res.Status == PHX_EXT_LINK_ERR_OTG_CALLBACK &&
          res.Stage == PHX_EXT_STAGE_OTG_STOP_CB &&
          res.Detail == (uint32_t)-77 &&
          hw.otg_stop_calls == 1 && hw.otg_stop_saw_dto_on == 1 &&
          (hw.seg1[dtoReg] & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) != 0u,
          "DISABLE_OTG_STOP_FAIL_KEEPS_DP_DTO_ENABLED");

    /* Disable guard: OnOtgStop == NULL fails closed at VALIDATE_PORT with zero hardware writes! */
    mock_dp_init(&hw);
    hw.seg1[dtoReg] = BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN;
    hw.trace_count = 0u;
    res = PhxExtLinkDisable(&ops, &port, NULL, NULL);
    CHECK(res.Status == PHX_EXT_LINK_ERR_ARGS && res.Stage == PHX_EXT_STAGE_VALIDATE_PORT &&
          hw.trace_count == 0u &&
          (hw.seg1[dtoReg] & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) != 0u,
          "DISABLE_NULL_OTG_STOP_REFUSED_ZERO_MMIO");
}

/* ============================================================================
 * 5b. Strict DigBeIndex (3) vs StreamEncIndex (1) Register Separation
 * ========================================================================== */

static void test_digbe3_streamenc1_register_separation(void)
{
    MockDpHw hw;
    PHX_EXT_LINK_OPS ops;
    PHX_EXT_LINK_PORT port;
    PHX_EXT_LINK_SINK sink;
    PHX_EXT_LINK_TIMING timing;
    PHX_EXT_LINK_ACTIVE active;
    PHX_EXT_LINK_RESULT res;
    uint32_t i;
    int badInstanceWrite = 0;
    int sawBe3Config = 0, sawBe3Scram = 0, sawBe3Framing = 0, sawBe3Lt = 0, sawBe3DigBe = 0;
    int sawFe1DigFe = 0, sawFe1Fifo = 0, sawFe1Msa = 0, sawFe1Sec = 0, sawFe1Steer = 0, sawFe1Vid = 0;

    mock_dp_init(&hw);
    hw.use_dynamic_training = 1;
    ops = make_ops(&hw, 1);
    port = make_port(2u, PHX_PORT_USB_C);
    port.AuxEngine = 2u;
    port.PhyId = 3u;
    port.DigBeIndex = 3u;
    port.StreamEncIndex = 1u;
    port.HpdEngine = 3u;
    port.OtgIndex = 2u;
    hw.alt_reply.is_dp4 = 1u;
    hw.otg_stop_otg_index = 2u;

    res = PhxExtLinkProbe(&ops, &port, &sink, NULL);
    CHECK(res.Status == PHX_EXT_LINK_OK, "DIGBE3_FE1_PROBE_OK");

    timing = make_1440p60();
    hw.trace_count = 0u;
    res = PhxExtLinkEnable(&ops, &port, &sink, &timing, mock_otg_ready_cb, mock_otg_stop_cb, &hw, &active);
    CHECK(res.Status == PHX_EXT_LINK_OK, "DIGBE3_FE1_ENABLE_OK");

    /* Verify DIG3_DIG_BE_CNTL.DIG_FE_SOURCE_SELECT == (1u << 1). */
    {
        uint32_t be3Reg = BC250_PHX_DCN314_DIG0_DIG_BE_CNTL + 3u * BC250_PHX_DCN314_DIG_STRIDE;
        uint32_t feMask = (hw.seg2[be3Reg] & BC250_PHX_DCN314_DIG_BE_FE_SOURCE_SELECT_MASK) >>
                          BC250_PHX_DCN314_DIG_BE_FE_SOURCE_SELECT_SHIFT;
        CHECK(feMask == (1u << 1u), "DIGBE3_BE_FE_SOURCE_SELECT_IS_BIT1");
    }

    res = PhxExtLinkDisable(&ops, &port, mock_otg_stop_cb, &hw);
    CHECK(res.Status == PHX_EXT_LINK_OK && hw.otg_stop_calls == 1 && hw.otg_stop_saw_dto_on == 1,
          "DIGBE3_FE1_DISABLE_OK");

    /* Audit EVERY DIG/DP seg2 write across Enable + Disable:
     * BE regs MUST hit ONLY instance 3; FE/stream regs MUST hit ONLY instance 1! */
    for (i = 0u; i < hw.trace_count; i++) {
        uint32_t a;
        uint32_t inst;
        uint32_t base;
        if (hw.trace[i].op != MTRACE_REG2_WRITE) {
            continue;
        }
        a = hw.trace[i].addr;
        if (a < BC250_PHX_DCN314_DIG0_DIG_FE_CNTL ||
            a >= (BC250_PHX_DCN314_DIG0_DIG_FE_CNTL + BC250_PHX_DCN314_DIG_COUNT * BC250_PHX_DCN314_DIG_STRIDE)) {
            continue;
        }
        inst = (a - BC250_PHX_DCN314_DIG0_DIG_FE_CNTL) / BC250_PHX_DCN314_DIG_STRIDE;
        base = a - inst * BC250_PHX_DCN314_DIG_STRIDE;

        if (base == BC250_PHX_DCN314_DIG0_DIG_BE_CNTL ||
            base == BC250_PHX_DCN314_DIG0_DIG_BE_EN_CNTL ||
            base == BC250_PHX_DCN314_DP0_DP_CONFIG ||
            base == BC250_PHX_DCN314_DP0_DP_DPHY_INTERNAL_CTRL ||
            base == BC250_PHX_DCN314_DP0_DP_DPHY_CNTL ||
            base == BC250_PHX_DCN314_DP0_DP_DPHY_TRAINING_PATTERN_SEL ||
            base == BC250_PHX_DCN314_DP0_DP_DPHY_PRBS_CNTL ||
            base == BC250_PHX_DCN314_DP0_DP_DPHY_SCRAM_CNTL ||
            base == BC250_PHX_DCN314_DP0_DP_LINK_CNTL ||
            base == BC250_PHX_DCN314_DP0_DP_LINK_FRAMING_CNTL) {
            if (inst != 3u) {
                badInstanceWrite = 1;
            }
            if (base == BC250_PHX_DCN314_DP0_DP_CONFIG) { sawBe3Config = 1; }
            if (base == BC250_PHX_DCN314_DP0_DP_DPHY_SCRAM_CNTL) { sawBe3Scram = 1; }
            if (base == BC250_PHX_DCN314_DP0_DP_LINK_FRAMING_CNTL) { sawBe3Framing = 1; }
            if (base == BC250_PHX_DCN314_DP0_DP_LINK_CNTL) { sawBe3Lt = 1; }
            if (base == BC250_PHX_DCN314_DIG0_DIG_BE_CNTL) { sawBe3DigBe = 1; }
        } else {
            if (inst != 1u) {
                badInstanceWrite = 1;
            }
            if (base == BC250_PHX_DCN314_DIG0_DIG_FE_CNTL) { sawFe1DigFe = 1; }
            if (base == BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0) { sawFe1Fifo = 1; }
            if (base == BC250_PHX_DCN314_DP0_DP_MSA_TIMING_PARAM1) { sawFe1Msa = 1; }
            if (base == BC250_PHX_DCN314_DP0_DP_SEC_CNTL) { sawFe1Sec = 1; }
            if (base == BC250_PHX_DCN314_DP0_DP_STEER_FIFO) { sawFe1Steer = 1; }
            if (base == BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL) { sawFe1Vid = 1; }
        }
    }
    CHECK(badInstanceWrite == 0 && hw.pipe0_touched == 0 &&
          sawBe3Config && sawBe3Scram && sawBe3Framing && sawBe3Lt && sawBe3DigBe &&
          sawFe1DigFe && sawFe1Fifo && sawFe1Msa && sawFe1Sec && sawFe1Steer && sawFe1Vid,
          "DIGBE3_FE1_STRICT_SEPARATION_ZERO_CROSS_HITS");
}

/* ============================================================================
 * 6. Call 4: PhxExtLinkHandleHpd (ESI >= 1.4, SINK_COUNT, D3, CP_IRQ W1C)
 * ========================================================================== */

static void test_short_hpd_classification(void)
{
    MockDpHw hw;
    PHX_EXT_LINK_OPS ops;
    PHX_EXT_LINK_PORT port;
    PHX_EXT_LINK_SINK sink;
    PHX_EXT_LINK_ACTIVE active;
    PHX_EXT_LINK_HPD_EVENT ev;
    PHX_EXT_LINK_RESULT res;

    mock_dp_init(&hw);
    ops = make_ops(&hw, 1);
    port = make_port(1u, PHX_PORT_USB_C);
    memset(&sink, 0, sizeof(sink));
    memset(&active, 0, sizeof(active));
    active.LinkRate = PHX_DP_RATE_HBR2;
    active.LaneCount = 2u;

    /* 1. DPCD 1.2 (even with ExtendedRxCap=1): reads standard 0x0200, W1C-clears CP_IRQ at 0x0201! */
    sink.DpcdRev = 0x12u;
    sink.ExtendedRxCap = 1u;
    hw.dpcd_200[0] = 0x01u;
    hw.dpcd_200[1] = 0x04u; /* CP_IRQ */
    hw.dpcd_200[2] = 0x77u;
    hw.dpcd_200[4] = 0x01u;
    res = PhxExtLinkHandleHpd(&ops, &port, &sink, &active, &ev);
    CHECK(res.Status == PHX_EXT_LINK_OK && ev.Action == PHX_EXT_HPD_CP_IGNORED &&
          (hw.dpcd_200[1] & 0x04u) == 0u && hw.hdcp_dpcd_touched == 0,
          "SHORT_HPD_STD_CP_IRQ_IGNORED");

    /* 2. DPCD 1.4: reads ESI 0x2002, W1C-clears CP_IRQ at 0x2003! */
    sink.DpcdRev = 0x14u;
    hw.dpcd_2002[0] = 0x01u;
    hw.dpcd_2002[1] = 0x04u;
    hw.dpcd_2002[10] = 0x77u;
    hw.dpcd_2002[12] = 0x01u;
    res = PhxExtLinkHandleHpd(&ops, &port, &sink, &active, &ev);
    CHECK(res.Status == PHX_EXT_LINK_OK && ev.Action == PHX_EXT_HPD_CP_IGNORED &&
          (hw.dpcd_2002[1] & 0x04u) == 0u && hw.hdcp_dpcd_touched == 0,
          "SHORT_HPD_ESI_14_CP_IRQ_W1C_CLEARED");

    /* 3. Sink in D3 (DPCD 0x600 == 0x02) -> PHX_EXT_HPD_SINK_ASLEEP (no retrain)! */
    hw.dpcd_600 = 0x02u;
    hw.dpcd_2002[10] = 0x00u;
    res = PhxExtLinkHandleHpd(&ops, &port, &sink, &active, &ev);
    CHECK(res.Status == PHX_EXT_LINK_OK && ev.Action == PHX_EXT_HPD_SINK_ASLEEP,
          "SHORT_HPD_SINK_D3_ASLEEP");

    /* 4. Sink in D0 + lane loss -> PHX_EXT_HPD_RETRAIN_NEEDED! */
    hw.dpcd_600 = 0x01u;
    hw.dpcd_2002[10] = 0x71u;
    res = PhxExtLinkHandleHpd(&ops, &port, &sink, &active, &ev);
    CHECK(res.Status == PHX_EXT_LINK_OK && ev.Action == PHX_EXT_HPD_RETRAIN_NEEDED,
          "SHORT_HPD_LANE_LOSS_RETRAIN");

    /* 5. Branch SINK_COUNT delta (1 -> 0) -> PHX_EXT_HPD_SINK_COUNT_CHANGED! */
    sink.IsBranch = 1u;
    sink.SinkCount = 1u;
    hw.dpcd_2002[0] = 0x00u;
    res = PhxExtLinkHandleHpd(&ops, &port, &sink, &active, &ev);
    CHECK(res.Status == PHX_EXT_LINK_OK && ev.Action == PHX_EXT_HPD_SINK_COUNT_CHANGED && ev.SinkCount == 0u,
          "SHORT_HPD_BRANCH_SINK_COUNT_CHANGED");
}

static void test_enable_wakes_sink_d0_before_link_bw_set(void)
{
    MockDpHw hw;
    PHX_EXT_LINK_OPS ops;
    PHX_EXT_LINK_PORT port;
    PHX_EXT_LINK_SINK sink;
    PHX_EXT_LINK_TIMING timing;
    PHX_EXT_LINK_ACTIVE active;
    PHX_EXT_LINK_RESULT res;
    uint32_t i;
    int idxPhyEn, idxSetPwrD0, idxWait1ms, idxLinkBw;

    /* Populate cached sink caps directly (simulating recommit with SkipProbe=1
     * after PhxExtLinkDisable wrote DPCD 0x600 = D3 (0x02)). */
    memset(&sink, 0, sizeof(sink));
    sink.DpcdRev = 0x14u;
    sink.MaxLinkRate = PHX_DP_RATE_HBR3;
    sink.MaxLaneCount = 4u;
    sink.EnhancedFraming = 1u;
    sink.Tps3Supported = 1u;
    sink.Tps4Supported = 1u;
    sink.SinkCount = 1u;

    /* 1. Recommit without PhxExtLinkProbe: SET_POWER=D0 (0x01) must be written
     *    strictly AFTER PHY_ENABLE and strictly BEFORE LINK_BW_SET (0x100),
     *    followed by the 1 ms wake settle wait. */
    mock_dp_init(&hw);
    hw.use_dynamic_training = 1;
    hw.dpcd_600 = 0x02u; /* Sink asleep in D3 from prior PhxExtLinkDisable. */
    ops = make_ops(&hw, 1);
    port = make_port(1u, 0u);
    timing = make_1440p60();

    res = PhxExtLinkEnable(&ops, &port, &sink, &timing, NULL, NULL, NULL, &active);
    idxPhyEn = -1;
    idxSetPwrD0 = -1;
    idxWait1ms = -1;
    idxLinkBw = -1;
    for (i = 0u; i < hw.trace_count; i++) {
        if (hw.trace[i].op == MTRACE_DMUB_TX &&
            hw.trace[i].val == PHX_ATOM_TX_ACTION_ENABLE && idxPhyEn < 0) {
            idxPhyEn = (int)i;
        } else if (hw.trace[i].op == MTRACE_DPCD_WR &&
                   hw.trace[i].addr == PHX_DPCD_SET_POWER &&
                   hw.trace[i].val == 1u && hw.trace[i].extra == 0x01u &&
                   idxSetPwrD0 < 0) {
            idxSetPwrD0 = (int)i;
        } else if (idxSetPwrD0 >= 0 && idxWait1ms < 0 &&
                   (hw.trace[i].op == MTRACE_SLEEP || hw.trace[i].op == MTRACE_STALL) &&
                   hw.trace[i].val == 1000u) {
            idxWait1ms = (int)i;
        } else if (hw.trace[i].op == MTRACE_DPCD_WR &&
                   hw.trace[i].addr == PHX_DPCD_LINK_BW_SET && idxLinkBw < 0) {
            idxLinkBw = (int)i;
        }
    }
    CHECK(res.Status == PHX_EXT_LINK_OK && hw.dpcd_600 == 0x01u,
          "ENABLE_RECOMMIT_WAKES_D3_SINK_TO_D0");
    CHECK(idxPhyEn >= 0 && idxSetPwrD0 > idxPhyEn &&
          idxWait1ms > idxSetPwrD0 && idxLinkBw > idxWait1ms,
          "ENABLE_SET_POWER_D0_STRICTLY_AFTER_PHY_ENABLE_BEFORE_LINK_BW_SET");

    /* 2. A NACK on DPCD 0x600 SET_POWER=D0 is tolerated (D3 sink may not reply)
     *    and link training still proceeds and succeeds. */
    mock_dp_init(&hw);
    hw.use_dynamic_training = 1;
    hw.dpcd_600 = 0x02u;
    hw.nack_dpcd_600 = 1;
    ops = make_ops(&hw, 1);
    res = PhxExtLinkEnable(&ops, &port, &sink, &timing, NULL, NULL, NULL, &active);
    idxPhyEn = -1;
    idxSetPwrD0 = -1;
    idxLinkBw = -1;
    for (i = 0u; i < hw.trace_count; i++) {
        if (hw.trace[i].op == MTRACE_DMUB_TX &&
            hw.trace[i].val == PHX_ATOM_TX_ACTION_ENABLE && idxPhyEn < 0) {
            idxPhyEn = (int)i;
        } else if (hw.trace[i].op == MTRACE_DPCD_WR &&
                   hw.trace[i].addr == PHX_DPCD_SET_POWER &&
                   hw.trace[i].val == 1u && hw.trace[i].extra == 0x01u &&
                   idxSetPwrD0 < 0) {
            idxSetPwrD0 = (int)i;
        } else if (hw.trace[i].op == MTRACE_DPCD_WR &&
                   hw.trace[i].addr == PHX_DPCD_LINK_BW_SET && idxLinkBw < 0) {
            idxLinkBw = (int)i;
        }
    }
    CHECK(res.Status == PHX_EXT_LINK_OK &&
          idxPhyEn >= 0 && idxSetPwrD0 > idxPhyEn && idxLinkBw > idxSetPwrD0,
          "ENABLE_SET_POWER_D0_NACK_TOLERATED_AND_TRAINING_SUCCEEDS");
}

int main(void)
{
    printf("=== Phoenix DCN 3.1.4 External DP / USB-C Alt-Mode Host Test Suite ===\n");
    test_aux_isolation_session_and_edid();
    test_pipe0_and_dpia_guards();
    test_probe_lttpr_extcap_sinkcount_and_pcon();
    test_enable_training_dp_dto_stream_and_rollback();
    test_enable_wakes_sink_d0_before_link_bw_set();
    test_disable_strict_ordering();
    test_digbe3_streamenc1_register_separation();
    test_short_hpd_classification();
    printf("PHX_DCN314_DP_SUMMARY: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
