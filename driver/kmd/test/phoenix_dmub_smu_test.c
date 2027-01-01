/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Mocked-MMIO host test suite for Phoenix DCN 3.1.4 dual-display foundations:
 *   1. DMUB Inbox1 (CW4 = 0x64000000) 64-byte packet encoding for the 4 VBIOS
 *      commands (DIGX_ENCODER_CONTROL, DIG1_TRANSMITTER_CONTROL,
 *      SET_PIXEL_CLOCK, TRANSMITTER_QUERY_DP_ALT) and CLK_MGR_NOTIFY_CLOCKS.
 *   2. Strict ordering trace: VRAM ring write -> VRAM read-back flush ->
 *      DMCUB_INBOX1_WPTR write -> bounded RPTR catch-up poll -> reply readback.
 *   3. Ring wrap-around, ring-full refusal, invalid CW4/geometry refusal,
 *      timeout / RPTR stall refusal, and HwAccessLost / I/O error propagation.
 *   4. MP1 VBIOSSMC display clock helpers on allow-listed opcodes
 *      (SetDispclkFreq 0x04, SetDppclkFreq 0x06, SetHardMinDcfclkByFreq 0x07,
 *      SetDisplayIdleOptimizations 0x12, AllowZstatesEntry 0x15,
 *      SetDtbClk 0x17) plus zero-MMIO refusal of 0x09 and 0x16, kHz->MHz
 *      ceiling rounding, busy/timeout, FAILED latch recovery, and
 *      rejected/IO error propagation.
 *   5. Multi-pipe DCN 3.1.4 register offset/stride/IH checks verified directly
 *      against Linux v7.3 headers (dcn_3_1_4_offset.h, dcn_3_1_4_sh_mask.h,
 *      irqsrcs_dcn_1_0.h) plus DMU seg3 extractor checks.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define LITTLEENDIAN_CPU
#define __packed
#define __counted_by(member)
#define DECLARE_FLEX_ARRAY(type, name) type name[1]
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable: 4200 4201 4214)
#endif
#include "discovery.h"
#include "soc15_hw_ip.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "phoenix_dcn314_regs.h"
#include "nagi_phx_dcn314_api.h"

#if defined(PHX_CHECK_LINUX_HEADERS)
#include "dcn/dcn_3_1_4_offset.h"
#include "dcn/dcn_3_1_4_sh_mask.h"
#include "mp/mp_13_0_5_offset.h"
#include "../ivsrcid/dcn/irqsrcs_dcn_1_0.h"
#endif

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

static uint32_t rd32_le(const uint8_t *p)
{
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* ============================================================================
 * 1. Mocked DMUB Inbox1 (CW4) Hardware Fixture & Trace Recorder
 * ========================================================================== */

enum DmubTraceOp {
    TRACE_REG_READ = 1,
    TRACE_REG_WRITE = 2,
    TRACE_RING_WRITE = 3,
    TRACE_RING_READ = 4,
    TRACE_STALL = 5
};

typedef struct DmubTraceEntry {
    int op;
    uint32_t addr;
    uint32_t val;
} DmubTraceEntry;

typedef struct MockDmubHw {
    uint32_t cntl;
    uint32_t scratch0;
    uint32_t cw4_base;
    uint32_t cw4_top;
    uint32_t inbox1_base;
    uint32_t inbox1_size;
    uint32_t rptr;
    uint32_t wptr;
    uint8_t ring[NAGI_PHX_DMUB_RB_MAX_SIZE];

    /* Behavior knobs for deterministic firmware & fault simulation. */
    int auto_advance_polls;     /* >=0: RPTR catches up on this poll index; <0: never (stall) */
    int poll_counter;
    int inject_dp_alt_reply;
    uint8_t dp_alt_is_usb;
    uint8_t dp_alt_disable;
    uint8_t dp_alt_is_dp4;
    int corrupt_reply_subtype;
    int fail_reg_read_at;       /* >0: fail Nth reg_read */
    int fail_reg_write_at;      /* >0: fail Nth reg_write */
    int fail_ring_write_at;     /* >0: fail Nth ring_write */
    int fail_ring_read_at;      /* >0: fail Nth ring_read */
    int reg_reads;
    int reg_writes;
    int ring_writes;
    int ring_reads;
    int stall_calls;

    DmubTraceEntry trace[256];
    uint32_t trace_count;
} MockDmubHw;

static void mock_dmub_trace(MockDmubHw *hw, int op, uint32_t addr, uint32_t val)
{
    if (hw->trace_count < 256u) {
        hw->trace[hw->trace_count].op = op;
        hw->trace[hw->trace_count].addr = addr;
        hw->trace[hw->trace_count].val = val;
        hw->trace_count++;
    }
}

static void mock_dmub_init(MockDmubHw *hw, uint32_t ring_size)
{
    uint32_t cw4_base_29 = BC250_PHX_DCN314_DMCUB_CW4_BASE &
                           BC250_PHX_DCN314_DMCUB_CW4_TOP_ADDRESS_MASK;
    memset(hw, 0, sizeof(*hw));
    hw->cntl = NAGI_PHX_DMCUB_CNTL_ENABLE_MASK;
    hw->scratch0 = NAGI_PHX_DMCUB_SCRATCH0_DAL_FW_MASK | NAGI_PHX_DMCUB_SCRATCH0_MAILBOX_MASK;
    /* Real silicon CW4_BASE_ADDRESS is 29 bits wide (0x04000000 for 0x64000000). */
    hw->cw4_base = cw4_base_29;
    hw->cw4_top = BC250_PHX_DCN314_DMCUB_CW4_ENABLE_MASK |
                  ((cw4_base_29 + (ring_size * 2u)) &
                   BC250_PHX_DCN314_DMCUB_CW4_TOP_ADDRESS_MASK);
    hw->inbox1_base = BC250_PHX_DCN314_DMCUB_CW4_BASE;
    hw->inbox1_size = ring_size;
    hw->auto_advance_polls = 1;
}

static int mock_dmub_reg_read(void *ctx, uint32_t off, uint32_t *out_val)
{
    MockDmubHw *hw = (MockDmubHw *)ctx;
    uint32_t v = 0u;

    hw->reg_reads++;
    if (hw->fail_reg_read_at > 0 && hw->reg_reads == hw->fail_reg_read_at) {
        return NAGI_PHX_ERR_NODEV;
    }

    if (off == BC250_PHX_DCN314_DMCUB_CNTL) {
        v = hw->cntl;
    } else if (off == BC250_PHX_DCN314_DMCUB_SCRATCH0) {
        v = hw->scratch0;
    } else if (off == BC250_PHX_DCN314_DMCUB_REGION3_CW4_BASE_ADDRESS) {
        v = hw->cw4_base;
    } else if (off == BC250_PHX_DCN314_DMCUB_REGION3_CW4_TOP_ADDRESS) {
        v = hw->cw4_top;
    } else if (off == BC250_PHX_DCN314_DMCUB_INBOX1_BASE_ADDRESS) {
        v = hw->inbox1_base;
    } else if (off == BC250_PHX_DCN314_DMCUB_INBOX1_SIZE) {
        v = hw->inbox1_size;
    } else if (off == BC250_PHX_DCN314_DMCUB_INBOX1_WPTR) {
        v = hw->wptr;
    } else if (off == BC250_PHX_DCN314_DMCUB_INBOX1_RPTR) {
        if (hw->rptr != hw->wptr && hw->auto_advance_polls >= 0) {
            if (hw->poll_counter >= hw->auto_advance_polls) {
                uint32_t slot = hw->rptr;
                if (hw->inject_dp_alt_reply != 0 &&
                    hw->ring[slot + 0u] == NAGI_PHX_DMUB_CMD_VBIOS &&
                    hw->ring[slot + 1u] == NAGI_PHX_DMUB_VBIOS_TRANSMITTER_QUERY_DP_ALT) {
                    if (hw->corrupt_reply_subtype != 0) {
                        hw->ring[slot + 1u] = 99u;
                    }
                    hw->ring[slot + 5u] = hw->dp_alt_is_usb;
                    hw->ring[slot + 6u] = hw->dp_alt_disable;
                    hw->ring[slot + 7u] = hw->dp_alt_is_dp4;
                }
                hw->rptr = hw->wptr;
            } else {
                hw->poll_counter++;
            }
        }
        v = hw->rptr;
    }

    *out_val = v;
    mock_dmub_trace(hw, TRACE_REG_READ, off, v);
    return NAGI_PHX_OK;
}

static int mock_dmub_reg_write(void *ctx, uint32_t off, uint32_t val)
{
    MockDmubHw *hw = (MockDmubHw *)ctx;

    hw->reg_writes++;
    if (hw->fail_reg_write_at > 0 && hw->reg_writes == hw->fail_reg_write_at) {
        return NAGI_PHX_ERR_NODEV;
    }
    mock_dmub_trace(hw, TRACE_REG_WRITE, off, val);
    if (off == BC250_PHX_DCN314_DMCUB_INBOX1_WPTR) {
        hw->wptr = val;
        hw->poll_counter = 0;
    }
    return NAGI_PHX_OK;
}

static int mock_dmub_ring_write64(void *ctx, uint32_t byte_off, const uint8_t cmd[64])
{
    MockDmubHw *hw = (MockDmubHw *)ctx;

    hw->ring_writes++;
    if (hw->fail_ring_write_at > 0 && hw->ring_writes == hw->fail_ring_write_at) {
        return NAGI_PHX_ERR_NODEV;
    }
    if (byte_off + 64u > sizeof(hw->ring)) {
        return NAGI_PHX_ERR_INVALID;
    }
    memcpy(hw->ring + byte_off, cmd, 64u);
    mock_dmub_trace(hw, TRACE_RING_WRITE, byte_off, rd32_le(cmd));
    return NAGI_PHX_OK;
}

static int mock_dmub_ring_read64(void *ctx, uint32_t byte_off, uint8_t out_cmd[64])
{
    MockDmubHw *hw = (MockDmubHw *)ctx;

    hw->ring_reads++;
    if (hw->fail_ring_read_at > 0 && hw->ring_reads == hw->fail_ring_read_at) {
        return NAGI_PHX_ERR_NODEV;
    }
    if (byte_off + 64u > sizeof(hw->ring)) {
        return NAGI_PHX_ERR_INVALID;
    }
    memcpy(out_cmd, hw->ring + byte_off, 64u);
    mock_dmub_trace(hw, TRACE_RING_READ, byte_off, rd32_le(out_cmd));
    return NAGI_PHX_OK;
}

static void mock_dmub_stall(void *ctx, uint32_t usec)
{
    MockDmubHw *hw = (MockDmubHw *)ctx;
    hw->stall_calls++;
    mock_dmub_trace(hw, TRACE_STALL, 0u, usec);
}

static NagiPhxDmubInboxIo make_dmub_io(MockDmubHw *hw)
{
    NagiPhxDmubInboxIo io;
    io.ctx = hw;
    io.reg_read32 = mock_dmub_reg_read;
    io.reg_write32 = mock_dmub_reg_write;
    io.ring_write64 = mock_dmub_ring_write64;
    io.ring_read64 = mock_dmub_ring_read64;
    io.stall_us = mock_dmub_stall;
    return io;
}

static void test_dmub_packet_encoding(void)
{
    uint8_t cmd[64];
    NagiPhxDmubDigxEncoderCmd digx;
    NagiPhxDmubDig1TransmitterCmd tx;
    NagiPhxDmubSetPixelClockCmd pclk;
    int rc;

    /* 1. DIGX_ENCODER_CONTROL (subtype 0, payload_bytes = 12, DP SST mode = 0x00). */
    memset(&digx, 0, sizeof(digx));
    digx.dig_id = 2u;
    digx.action = 0x0Fu;
    digx.dig_mode = 0x00u;
    digx.lane_num = 4u;
    digx.pclk_10khz = 59400u;
    digx.bit_per_color = 3u;
    digx.dp_link_rate_270mhz = 20u;
    rc = nagi_phx_dmub_encode_digx_encoder(&digx, cmd);
    CHECK(rc == NAGI_PHX_OK, "DMUB_ENC_DIGX_OK");
    CHECK(cmd[0] == NAGI_PHX_DMUB_CMD_VBIOS, "DMUB_ENC_DIGX_TYPE_128");
    CHECK(cmd[1] == NAGI_PHX_DMUB_VBIOS_DIGX_ENCODER_CONTROL, "DMUB_ENC_DIGX_SUBTYPE_0");
    CHECK((cmd[3] & 0x3Fu) == 12u, "DMUB_ENC_DIGX_PAYLOAD_BYTES_12");
    CHECK(cmd[4] == 2u && cmd[5] == 0x0Fu && cmd[6] == 0x00u && cmd[7] == 4u, "DMUB_ENC_DIGX_FIELDS_LO");
    CHECK(rd32_le(cmd + 8u) == 59400u, "DMUB_ENC_DIGX_PCLK_10KHZ");
    CHECK(cmd[12] == 3u && cmd[13] == 20u, "DMUB_ENC_DIGX_BPC_RATE");

    /* 2. DIG1_TRANSMITTER_CONTROL (subtype 1, payload_bytes = 60, DP SST mode = 0x00). */
    memset(&tx, 0, sizeof(tx));
    tx.phy_id = 1u;
    tx.action = 1u;
    tx.mode_or_laneset = 0x00u;
    tx.lane_num = 4u;
    tx.symclk_10khz = 54000u;
    tx.hpd_sel = 2u;
    tx.digfe_sel = 0x00u;
    tx.connobj_id = 0x13u;
    tx.hpo_instance = 1u;
    tx.txffe_lane_sel = 0x0Fu;
    tx.skip_phy_ssc_reduction = 1u;
    rc = nagi_phx_dmub_encode_dig1_transmitter(&tx, cmd);
    CHECK(rc == NAGI_PHX_OK, "DMUB_ENC_DIG1_TX_OK");
    CHECK(cmd[0] == NAGI_PHX_DMUB_CMD_VBIOS, "DMUB_ENC_DIG1_TX_TYPE_128");
    CHECK(cmd[1] == NAGI_PHX_DMUB_VBIOS_DIG1_TRANSMITTER_CONTROL, "DMUB_ENC_DIG1_TX_SUBTYPE_1");
    CHECK((cmd[3] & 0x3Fu) == 60u, "DMUB_ENC_DIG1_TX_PAYLOAD_BYTES_60");
    CHECK(cmd[4] == 1u && cmd[5] == 1u && cmd[6] == 0x00u && cmd[7] == 4u, "DMUB_ENC_DIG1_TX_HDR_FIELDS");
    CHECK(rd32_le(cmd + 8u) == 54000u, "DMUB_ENC_DIG1_TX_SYMCLK");
    CHECK(cmd[12] == 2u && cmd[13] == 0x00u && cmd[14] == 0x13u, "DMUB_ENC_DIG1_TX_SEL_CONN");
    CHECK(cmd[15] == 1u && cmd[16] == 0x0Fu && cmd[17] == 1u, "DMUB_ENC_DIG1_TX_V17_FIELDS");

    /* 3. SET_PIXEL_CLOCK (subtype 2, payload_bytes = 16). */
    memset(&pclk, 0, sizeof(pclk));
    pclk.pixclk_100hz = 1485000u;
    pclk.pll_id = 0u;
    pclk.encoder_obj_id = 0x22u;
    pclk.encoder_mode = 0x00u;
    pclk.misc_info = 0x02u;
    pclk.crtc_id = 1u;
    pclk.deep_color_ratio = 0u;
    rc = nagi_phx_dmub_encode_set_pixel_clock(&pclk, cmd);
    CHECK(rc == NAGI_PHX_OK, "DMUB_ENC_SET_PCLK_OK");
    CHECK(cmd[0] == NAGI_PHX_DMUB_CMD_VBIOS, "DMUB_ENC_SET_PCLK_TYPE_128");
    CHECK(cmd[1] == NAGI_PHX_DMUB_VBIOS_SET_PIXEL_CLOCK, "DMUB_ENC_SET_PCLK_SUBTYPE_2");
    CHECK((cmd[3] & 0x3Fu) == 16u, "DMUB_ENC_SET_PCLK_PAYLOAD_BYTES_16");
    CHECK(rd32_le(cmd + 4u) == 1485000u, "DMUB_ENC_SET_PCLK_100HZ");
    CHECK(cmd[8] == 0u && cmd[9] == 0x22u && cmd[10] == 0x00u &&
          cmd[11] == 0x02u && cmd[12] == 1u && cmd[13] == 0u,
          "DMUB_ENC_SET_PCLK_FIELDS");

    /* 4. TRANSMITTER_QUERY_DP_ALT (subtype 26, payload_bytes = 4). */
    rc = nagi_phx_dmub_encode_query_dp_alt(3u, cmd);
    CHECK(rc == NAGI_PHX_OK, "DMUB_ENC_DP_ALT_OK");
    CHECK(cmd[0] == NAGI_PHX_DMUB_CMD_VBIOS, "DMUB_ENC_DP_ALT_TYPE_128");
    CHECK(cmd[1] == NAGI_PHX_DMUB_VBIOS_TRANSMITTER_QUERY_DP_ALT, "DMUB_ENC_DP_ALT_SUBTYPE_26");
    CHECK((cmd[3] & 0x3Fu) == 4u, "DMUB_ENC_DP_ALT_PAYLOAD_BYTES_4");
    CHECK(cmd[4] == 3u && cmd[5] == 0u && cmd[6] == 0u && cmd[7] == 0u, "DMUB_ENC_DP_ALT_PHY_ID");

    /* 5. CLK_MGR_NOTIFY_CLOCKS (type 73, subtype 0, payload_bytes = 16). */
    {
        NagiPhxDmubNotifyClocksCmd nclk;
        memset(&nclk, 0, sizeof(nclk));
        nclk.dispclk_khz = 720000u;
        nclk.dppclk_khz = 709000u;
        nclk.dcfclk_khz = 400000u;
        nclk.dcfclk_deep_sleep_khz = 100000u;
        rc = nagi_phx_dmub_encode_clk_mgr_notify_clocks(&nclk, cmd);
        CHECK(rc == NAGI_PHX_OK, "DMUB_ENC_NOTIFY_CLKS_OK");
        CHECK(cmd[0] == NAGI_PHX_DMUB_CMD_CLK_MGR, "DMUB_ENC_NOTIFY_CLKS_TYPE_73");
        CHECK(cmd[1] == NAGI_PHX_DMUB_CLK_MGR_NOTIFY_CLOCKS, "DMUB_ENC_NOTIFY_CLKS_SUBTYPE_0");
        CHECK((cmd[3] & 0x3Fu) == 16u, "DMUB_ENC_NOTIFY_CLKS_PAYLOAD_16");
        CHECK(rd32_le(cmd + 4u) == 720000u && rd32_le(cmd + 8u) == 709000u &&
              rd32_le(cmd + 12u) == 400000u && rd32_le(cmd + 16u) == 100000u,
              "DMUB_ENC_NOTIFY_CLKS_VALUES");
    }

    /* NULL argument rejection. */
    CHECK(nagi_phx_dmub_encode_digx_encoder(NULL, cmd) == NAGI_PHX_ERR_INVALID, "DMUB_ENC_DIGX_NULL");
    CHECK(nagi_phx_dmub_encode_dig1_transmitter(NULL, cmd) == NAGI_PHX_ERR_INVALID, "DMUB_ENC_TX_NULL");
    CHECK(nagi_phx_dmub_encode_set_pixel_clock(NULL, cmd) == NAGI_PHX_ERR_INVALID, "DMUB_ENC_PCLK_NULL");
    CHECK(nagi_phx_dmub_encode_query_dp_alt(0u, NULL) == NAGI_PHX_ERR_INVALID, "DMUB_ENC_DP_ALT_NULL");
    CHECK(nagi_phx_dmub_encode_clk_mgr_notify_clocks(NULL, cmd) == NAGI_PHX_ERR_INVALID, "DMUB_ENC_NOTIFY_CLKS_NULL");
}

static void test_dmub_ordering_wrap_reply_and_faults(void)
{
    MockDmubHw hw;
    NagiPhxDmubInboxIo io;
    NagiPhxDmubInbox1 ring;
    NagiPhxDmubDigxEncoderCmd digx;
    NagiPhxDmubDig1TransmitterCmd tx;
    NagiPhxDmubSetPixelClockCmd pclk;
    NagiPhxDmubQueryDpAltReply reply;
    uint32_t i;
    int idx_write;
    int idx_flush;
    int idx_wptr;
    int idx_rptr_poll;
    int idx_reply_read;
    int rc;

    /* 1. Strict ordering trace: ring_write64 -> ring_read64 (flush) -> WPTR -> RPTR poll. */
    mock_dmub_init(&hw, 256u);
    io = make_dmub_io(&hw);
    rc = nagi_phx_dmub_inbox1_attach(&ring, &io, 10u, 100u);
    CHECK(rc == NAGI_PHX_OK && ring.initialized == 1u && ring.size_bytes == 256u, "DMUB_ATTACH_256B_OK");

    hw.trace_count = 0u;
    memset(&digx, 0, sizeof(digx));
    digx.dig_id = 1u;
    digx.action = 0x0Fu;
    rc = nagi_phx_dmub_vbios_digx_encoder_control(&ring, &io, &digx);
    CHECK(rc == NAGI_PHX_OK && ring.last_wptr == 64u && ring.last_rptr == 64u, "DMUB_SUBMIT_DIGX_OK");

    idx_write = -1;
    idx_flush = -1;
    idx_wptr = -1;
    idx_rptr_poll = -1;
    for (i = 0u; i < hw.trace_count; i++) {
        if (hw.trace[i].op == TRACE_RING_WRITE && idx_write < 0) {
            idx_write = (int)i;
        } else if (hw.trace[i].op == TRACE_RING_READ && idx_write >= 0 && idx_flush < 0) {
            idx_flush = (int)i;
        } else if (hw.trace[i].op == TRACE_REG_WRITE &&
                   hw.trace[i].addr == BC250_PHX_DCN314_DMCUB_INBOX1_WPTR && idx_wptr < 0) {
            idx_wptr = (int)i;
        } else if (hw.trace[i].op == TRACE_REG_READ &&
                   hw.trace[i].addr == BC250_PHX_DCN314_DMCUB_INBOX1_RPTR && idx_wptr >= 0 && idx_rptr_poll < 0) {
            idx_rptr_poll = (int)i;
        }
    }
    CHECK(idx_write >= 0 && idx_flush > idx_write && idx_wptr > idx_flush && idx_rptr_poll > idx_wptr,
          "DMUB_STRICT_ORDER_WRITE_FLUSH_WPTR_POLL");
    CHECK(hw.trace[idx_write].addr == 0u && hw.trace[idx_flush].addr == 0u && hw.trace[idx_wptr].val == 64u,
          "DMUB_FLUSH_SAME_SLOT_AS_WRITE");

    /* 2. Ring wrap-around at end of 256-byte CW4 buffer (slot 192 -> next_wptr 0). */
    hw.rptr = 192u;
    hw.wptr = 192u;
    hw.trace_count = 0u;
    memset(&tx, 0, sizeof(tx));
    tx.phy_id = 2u;
    tx.action = 1u;
    rc = nagi_phx_dmub_vbios_dig1_transmitter_control(&ring, &io, &tx);
    CHECK(rc == NAGI_PHX_OK && ring.last_wptr == 0u && ring.last_rptr == 0u, "DMUB_WRAP_192_TO_0_OK");

    /* 3. WAIT_WITH_REPLY on TRANSMITTER_QUERY_DP_ALT across wrap boundary (slot 192 -> 0). */
    hw.rptr = 192u;
    hw.wptr = 192u;
    hw.inject_dp_alt_reply = 1;
    hw.dp_alt_is_usb = 1u;
    hw.dp_alt_disable = 0u;
    hw.dp_alt_is_dp4 = 1u;
    hw.trace_count = 0u;
    memset(&reply, 0, sizeof(reply));
    rc = nagi_phx_dmub_vbios_query_dp_alt(&ring, &io, 2u, &reply);
    CHECK(rc == NAGI_PHX_OK &&
          reply.phy_id == 2u && reply.is_usb == 1u &&
          reply.is_dp_alt_disable == 0u && reply.is_dp4 == 1u,
          "DMUB_QUERY_DP_ALT_WRAP_REPLY_OK");

    idx_wptr = -1;
    idx_reply_read = -1;
    for (i = 0u; i < hw.trace_count; i++) {
        if (hw.trace[i].op == TRACE_REG_WRITE &&
            hw.trace[i].addr == BC250_PHX_DCN314_DMCUB_INBOX1_WPTR) {
            idx_wptr = (int)i;
        } else if (hw.trace[i].op == TRACE_RING_READ && idx_wptr >= 0) {
            idx_reply_read = (int)i;
        }
    }
    CHECK(idx_wptr >= 0 && idx_reply_read > idx_wptr && hw.trace[idx_reply_read].addr == 192u,
          "DMUB_QUERY_DP_ALT_READS_BACK_SUBMITTED_SLOT");

    /* Corrupted reply subtype must be rejected and zero reply. */
    hw.corrupt_reply_subtype = 1;
    memset(&reply, 0xAA, sizeof(reply));
    rc = nagi_phx_dmub_vbios_query_dp_alt(&ring, &io, 2u, &reply);
    CHECK(rc == NAGI_PHX_ERR_IO && reply.phy_id == 0u && reply.is_usb == 0u,
          "DMUB_QUERY_DP_ALT_CORRUPT_REPLY_REJECTED");
    hw.corrupt_reply_subtype = 0;

    /* 4. SET_PIXEL_CLOCK wrapper end-to-end. */
    memset(&pclk, 0, sizeof(pclk));
    pclk.pixclk_100hz = 2970000u;
    pclk.crtc_id = 1u;
    rc = nagi_phx_dmub_vbios_set_pixel_clock(&ring, &io, &pclk);
    CHECK(rc == NAGI_PHX_OK, "DMUB_SET_PIXEL_CLOCK_SUBMIT_OK");

    /* 5. Ring-full rejection: next_wptr == rptr while firmware is busy -> NAGI_PHX_ERR_NOSPC (zero ring write!). */
    hw.rptr = 0u;
    hw.wptr = 192u;
    hw.auto_advance_polls = -1;
    hw.ring_writes = 0;
    rc = nagi_phx_dmub_vbios_set_pixel_clock(&ring, &io, &pclk);
    CHECK(rc == NAGI_PHX_ERR_NOSPC && hw.ring_writes == 0, "DMUB_RING_FULL_REJECTED_NO_WRITE");

    /* 6. Timeout / RPTR stall refusal (bounded poll count, returns NAGI_PHX_ERR_TIMEOUT). */
    hw.rptr = 0u;
    hw.wptr = 0u;
    hw.auto_advance_polls = -1;
    hw.stall_calls = 0;
    rc = nagi_phx_dmub_vbios_set_pixel_clock(&ring, &io, &pclk);
    CHECK(rc == NAGI_PHX_ERR_TIMEOUT && hw.stall_calls == 10, "DMUB_RPTR_STALL_BOUNDED_TIMEOUT");

    /* 7. HwAccessLost / I/O error propagation on ring write, flush read, WPTR write, RPTR read. */
    mock_dmub_init(&hw, 256u);
    hw.fail_ring_write_at = 1;
    rc = nagi_phx_dmub_vbios_set_pixel_clock(&ring, &io, &pclk);
    CHECK(rc == NAGI_PHX_ERR_NODEV && hw.reg_writes == 0, "DMUB_RING_WRITE_FAULT_NO_WPTR");

    mock_dmub_init(&hw, 256u);
    hw.fail_ring_read_at = 1;
    rc = nagi_phx_dmub_vbios_set_pixel_clock(&ring, &io, &pclk);
    CHECK(rc == NAGI_PHX_ERR_NODEV && hw.reg_writes == 0, "DMUB_FLUSH_READ_FAULT_NO_WPTR");

    mock_dmub_init(&hw, 256u);
    hw.fail_reg_write_at = 1;
    rc = nagi_phx_dmub_vbios_set_pixel_clock(&ring, &io, &pclk);
    CHECK(rc == NAGI_PHX_ERR_NODEV, "DMUB_WPTR_WRITE_FAULT_PROPAGATED");

    /* 8. Uninitialized ring & bad CW4/geometry refusals. */
    memset(&ring, 0, sizeof(ring));
    rc = nagi_phx_dmub_vbios_set_pixel_clock(&ring, &io, &pclk);
    CHECK(rc == NAGI_PHX_ERR_NOT_READY, "DMUB_UNINIT_RING_REJECTED");

    /* CW3 base (0x63000000) instead of CW4 (0x64000000) MUST be rejected. */
    mock_dmub_init(&hw, 8192u);
    hw.inbox1_base = 0x63000000u;
    rc = nagi_phx_dmub_inbox1_attach(&ring, &io, 10u, 100u);
    CHECK(rc == NAGI_PHX_ERR_INVALID && ring.initialized == 0u, "DMUB_CW3_BASE_REJECTED");

    /* Non-power-of-two ring size MUST be rejected. */
    mock_dmub_init(&hw, 8192u);
    hw.inbox1_size = 384u;
    rc = nagi_phx_dmub_inbox1_attach(&ring, &io, 10u, 100u);
    CHECK(rc == NAGI_PHX_ERR_INVALID, "DMUB_NON_POW2_SIZE_REJECTED");

    /* CW4 disabled MUST be rejected. */
    mock_dmub_init(&hw, 8192u);
    hw.cw4_top &= ~BC250_PHX_DCN314_DMCUB_CW4_ENABLE_MASK;
    rc = nagi_phx_dmub_inbox1_attach(&ring, &io, 10u, 100u);
    CHECK(rc == NAGI_PHX_ERR_NOT_READY, "DMUB_CW4_DISABLED_REJECTED");

    /* Undersized CW4 top window (0x04001000 - 0x04000000 = 4 KiB < 8 KiB) MUST be rejected. */
    mock_dmub_init(&hw, 8192u);
    hw.cw4_top = BC250_PHX_DCN314_DMCUB_CW4_ENABLE_MASK | 0x04001000u;
    rc = nagi_phx_dmub_inbox1_attach(&ring, &io, 10u, 100u);
    CHECK(rc == NAGI_PHX_ERR_INVALID, "DMUB_CW4_UNDERSIZED_TOP_REJECTED");

    /* CW4 top below base MUST be rejected. */
    mock_dmub_init(&hw, 8192u);
    hw.cw4_top = BC250_PHX_DCN314_DMCUB_CW4_ENABLE_MASK | 0x03FFFFFFu;
    rc = nagi_phx_dmub_inbox1_attach(&ring, &io, 10u, 100u);
    CHECK(rc == NAGI_PHX_ERR_INVALID, "DMUB_CW4_TOP_BELOW_BASE_REJECTED");

    /* Real 29-bit CW4 base (0x04000000) + 0x04004000 top attaches cleanly, preserves 32-bit 0x64000000,
     * and computes exact GPU MC address via nagi_phx_dmub_inbox1_mc_addr without adding 0x64000000. */
    mock_dmub_init(&hw, 8192u);
    hw.cw4_base = 0x04000000u;
    hw.cw4_top = BC250_PHX_DCN314_DMCUB_CW4_ENABLE_MASK | 0x04004000u;
    rc = nagi_phx_dmub_inbox1_attach(&ring, &io, 10u, 100u);
    CHECK(rc == NAGI_PHX_OK && ring.dmcub_inbox1_base == 0x64000000u && ring.cw4_base_29 == 0x04000000u,
          "DMUB_CW4_29BIT_SILICON_ATTACH_OK");
    CHECK(nagi_phx_dmub_inbox1_mc_addr(0xF400000000ULL, &ring) == 0xF400000000ULL,
          "DMUB_CW4_MC_ADDR_EXACT_ZERO_DELTA");
    {
        NagiPhxDmubInbox1 shifted = ring;
        shifted.dmcub_inbox1_base = 0x64002000u;
        CHECK(nagi_phx_dmub_inbox1_mc_addr(0xF400000000ULL, &shifted) == 0xF400002000ULL,
              "DMUB_CW4_MC_ADDR_NONZERO_DELTA");
        shifted.initialized = 0u;
        CHECK(nagi_phx_dmub_inbox1_mc_addr(0xF400000000ULL, &shifted) == 0ULL,
              "DMUB_CW4_MC_ADDR_UNINIT_ZERO");
        CHECK(nagi_phx_dmub_inbox1_mc_addr(0xF400000000ULL, NULL) == 0ULL,
              "DMUB_CW4_MC_ADDR_NULL_ZERO");
    }

    /* CLK_MGR_NOTIFY_CLOCKS submit end-to-end. */
    {
        NagiPhxDmubNotifyClocksCmd nclk;
        memset(&nclk, 0, sizeof(nclk));
        nclk.dispclk_khz = 720000u;
        nclk.dppclk_khz = 709000u;
        nclk.dcfclk_khz = 400000u;
        rc = nagi_phx_dmub_clk_mgr_notify_clocks(&ring, &io, &nclk);
        CHECK(rc == NAGI_PHX_OK && hw.ring[0] == NAGI_PHX_DMUB_CMD_CLK_MGR &&
              hw.ring[1] == NAGI_PHX_DMUB_CLK_MGR_NOTIFY_CLOCKS,
              "DMUB_CLK_MGR_NOTIFY_CLOCKS_SUBMIT_OK");
    }

    /* Misaligned RPTR MUST be rejected. */
    mock_dmub_init(&hw, 8192u);
    hw.rptr = 32u;
    rc = nagi_phx_dmub_inbox1_attach(&ring, &io, 10u, 100u);
    CHECK(rc == NAGI_PHX_ERR_IO, "DMUB_MISALIGNED_RPTR_REJECTED");
}

/* ============================================================================
 * 2. Mocked MP1 VBIOSSMC Hardware Fixture & Display Clock Tests
 * ========================================================================== */

typedef struct MockSmuHw {
    uint32_t c2p67;
    uint32_t c2p83;
    uint32_t c2p91;
    uint32_t last_msg_id;
    uint32_t last_param;
    uint32_t next_result_91;
    uint32_t next_reply_83;
    int busy_pre_reads;
    int busy_post_reads;
    int fail_read_at;
    int fail_write_at;
    int read_count;
    int write_count;
    int stall_count;
    uint32_t write_order[16];
    uint32_t write_order_count;
} MockSmuHw;

static void mock_smu_init(MockSmuHw *s)
{
    memset(s, 0, sizeof(*s));
    s->c2p91 = BC250_PHX_VBIOSSMC_RESULT_OK;
    s->next_result_91 = BC250_PHX_VBIOSSMC_RESULT_OK;
}

static int mock_smu_read(void *ctx, uint32_t reg_off, uint32_t *out_val)
{
    MockSmuHw *s = (MockSmuHw *)ctx;

    s->read_count++;
    if (s->fail_read_at > 0 && s->read_count == s->fail_read_at) {
        return -1;
    }
    if (reg_off == BC250_PHX_MP1_SMN_C2PMSG_91) {
        if (s->busy_pre_reads > 0) {
            s->busy_pre_reads--;
            *out_val = BC250_PHX_VBIOSSMC_STATUS_BUSY;
            return 0;
        }
        if (s->c2p91 == BC250_PHX_VBIOSSMC_STATUS_BUSY) {
            if (s->busy_post_reads > 0) {
                s->busy_post_reads--;
                *out_val = BC250_PHX_VBIOSSMC_STATUS_BUSY;
                return 0;
            }
            s->c2p91 = s->next_result_91;
            s->c2p83 = s->next_reply_83;
        }
        *out_val = s->c2p91;
        return 0;
    }
    if (reg_off == BC250_PHX_MP1_SMN_C2PMSG_83) {
        *out_val = s->c2p83;
        return 0;
    }
    if (reg_off == BC250_PHX_MP1_SMN_C2PMSG_67) {
        *out_val = s->c2p67;
        return 0;
    }
    *out_val = 0u;
    return 0;
}

static int mock_smu_write(void *ctx, uint32_t reg_off, uint32_t val)
{
    MockSmuHw *s = (MockSmuHw *)ctx;

    s->write_count++;
    if (s->fail_write_at > 0 && s->write_count == s->fail_write_at) {
        return -1;
    }
    if (s->write_order_count < 16u) {
        s->write_order[s->write_order_count++] = reg_off;
    }
    if (reg_off == BC250_PHX_MP1_SMN_C2PMSG_91) {
        s->c2p91 = val;
    } else if (reg_off == BC250_PHX_MP1_SMN_C2PMSG_83) {
        s->c2p83 = val;
        s->last_param = val;
    } else if (reg_off == BC250_PHX_MP1_SMN_C2PMSG_67) {
        s->c2p67 = val;
        s->last_msg_id = val;
    }
    return 0;
}

static void mock_smu_stall(void *ctx, uint32_t usec)
{
    MockSmuHw *s = (MockSmuHw *)ctx;
    (void)usec;
    s->stall_count++;
}

static BC250_PHX_SMU_IO make_smu_io(MockSmuHw *s, uint32_t max_steps)
{
    BC250_PHX_SMU_IO io;
    io.Ctx = s;
    io.ReadMp1 = mock_smu_read;
    io.WriteMp1 = mock_smu_write;
    io.StallUs = mock_smu_stall;
    io.PollStepUs = 10u;
    io.PollMaxSteps = max_steps;
    return io;
}

static void test_smu_display_clocks(void)
{
    MockSmuHw s;
    BC250_PHX_SMU_IO io;
    BC250_PHX_SMU_REPLY rep;
    uint32_t actual_khz = 0u;
    int rc;

    /* Unit conversion checks matching Linux khz_to_mhz_ceil. */
    CHECK(Bc250PhxDcn314KhzToMhzCeil(0u) == 0u, "SMU_KHZ_TO_MHZ_0");
    CHECK(Bc250PhxDcn314KhzToMhzCeil(600000u) == 600u, "SMU_KHZ_TO_MHZ_EXACT");
    CHECK(Bc250PhxDcn314KhzToMhzCeil(600001u) == 601u, "SMU_KHZ_TO_MHZ_CEIL");
    CHECK(Bc250PhxDcn314KhzToMhzCeil(704990u) == 705u, "SMU_KHZ_TO_MHZ_704990");
    CHECK(Bc250PhxDcn314KhzToMhzCeil(0xFFFFFFFFu) == 4294968u, "SMU_KHZ_TO_MHZ_NO_OVERFLOW");

    /* 1. SetDispclkFreq (0x04): 715600 kHz -> 716 MHz, reply 720 MHz -> 720000 kHz, exact write order. */
    mock_smu_init(&s);
    s.next_reply_83 = 720u;
    io = make_smu_io(&s, 5u);
    rc = Bc250PhxDcn314SmuSetDispclkKhz(&io, 715600u, &actual_khz, &rep);
    CHECK(rc == BC250_PHX_SMU_TX_OK &&
          s.last_msg_id == 0x04u && s.last_param == 716u &&
          actual_khz == 720000u && rep.PostResp91 == 1u,
          "SMU_SET_DISPCLK_0X04_OK");
    CHECK(s.write_order_count == 3u &&
          s.write_order[0] == BC250_PHX_MP1_SMN_C2PMSG_91 &&
          s.write_order[1] == BC250_PHX_MP1_SMN_C2PMSG_83 &&
          s.write_order[2] == BC250_PHX_MP1_SMN_C2PMSG_67,
          "SMU_WRITE_ORDER_91_83_67");

    /* 2. SetDppclkFreq (0x06): 708515 kHz -> 709 MHz, and 50000 kHz clamps to 100 MHz floor! */
    mock_smu_init(&s);
    s.next_reply_83 = 709u;
    rc = Bc250PhxDcn314SmuSetDppclkKhz(&io, 708515u, &actual_khz, &rep);
    CHECK(rc == BC250_PHX_SMU_TX_OK &&
          s.last_msg_id == 0x06u && s.last_param == 709u && actual_khz == 709000u,
          "SMU_SET_DPPCLK_0X06_OK");

    mock_smu_init(&s);
    s.next_reply_83 = 100u;
    rc = Bc250PhxDcn314SmuSetDppclkKhz(&io, 50000u, &actual_khz, &rep);
    CHECK(rc == BC250_PHX_SMU_TX_OK &&
          s.last_msg_id == 0x06u && s.last_param == 100u && actual_khz == 100000u,
          "SMU_SET_DPPCLK_100MHZ_FLOOR");

    /* 3. SetHardMinDcfclkByFreq (0x07): 400000 kHz -> 400 MHz, reply 400 MHz -> 400000 kHz. */
    mock_smu_init(&s);
    s.next_reply_83 = 400u;
    rc = Bc250PhxDcn314SmuSetHardMinDcfclkKhz(&io, 400000u, &actual_khz, &rep);
    CHECK(rc == BC250_PHX_SMU_TX_OK &&
          s.last_msg_id == 0x07u && s.last_param == 400u && actual_khz == 400000u,
          "SMU_SET_DCFCLK_0X07_OK");

    /* 4. Explicit VBIOSSMC allowlist gate: admits ONLY 0x04,0x06,0x07,0x12,0x13,0x15,0x17;
     *    refuses 0x09 (SetPhyclkVoltageByFreq) and 0x16 (DisallowZstatesEntry) with ZERO MMIO! */
    CHECK(Bc250PhxDcn314SmuMsgAllowed(0x04u) == 1 &&
          Bc250PhxDcn314SmuMsgAllowed(0x06u) == 1 &&
          Bc250PhxDcn314SmuMsgAllowed(0x07u) == 1 &&
          Bc250PhxDcn314SmuMsgAllowed(0x12u) == 1 &&
          Bc250PhxDcn314SmuMsgAllowed(0x13u) == 1 &&
          Bc250PhxDcn314SmuMsgAllowed(0x15u) == 1 &&
          Bc250PhxDcn314SmuMsgAllowed(0x17u) == 1,
          "SMU_ALLOWLIST_ADMITS_SEVEN_VERIFIED_OPCODES");
    CHECK(Bc250PhxDcn314SmuMsgAllowed(0x00u) == 0 &&
          Bc250PhxDcn314SmuMsgAllowed(0x01u) == 0 &&
          Bc250PhxDcn314SmuMsgAllowed(0x09u) == 0 &&
          Bc250PhxDcn314SmuMsgAllowed(0x16u) == 0 &&
          Bc250PhxDcn314SmuMsgAllowed(0xFFu) == 0,
          "SMU_ALLOWLIST_REFUSES_UNAPPROVED_OPCODES");

    mock_smu_init(&s);
    rc = Bc250PhxDcn314SmuSendMsg(&io, 0x09u, 810u, &rep);
    CHECK(rc == BC250_PHX_SMU_TX_ERR_ARGS && s.read_count == 0 && s.write_count == 0,
          "SMU_OPCODE_0X09_REFUSED_ZERO_MMIO");

    mock_smu_init(&s);
    rc = Bc250PhxDcn314SmuSendMsg(&io, 0x16u, 0u, &rep);
    CHECK(rc == BC250_PHX_SMU_TX_ERR_ARGS && s.read_count == 0 && s.write_count == 0,
          "SMU_OPCODE_0X16_REFUSED_ZERO_MMIO");

    /* 5. SetDisplayIdleOptimizations (0x12), DisallowZstates -> AllowZstatesEntry(0x15, param=0), SetDtbClk (0x17). */
    mock_smu_init(&s);
    rc = Bc250PhxDcn314SmuSetDisplayIdleOpt(&io, 0u, &rep);
    CHECK(rc == BC250_PHX_SMU_TX_OK && s.last_msg_id == 0x12u && s.last_param == 0u,
          "SMU_SET_IDLE_OPT_0X12_OK");

    mock_smu_init(&s);
    rc = Bc250PhxDcn314SmuDisallowZstates(&io, &rep);
    CHECK(rc == BC250_PHX_SMU_TX_OK && s.last_msg_id == 0x15u && s.last_param == 0u,
          "SMU_DISALLOW_ZSTATES_ROUTES_TO_0X15_PARAM0");

    mock_smu_init(&s);
    rc = Bc250PhxDcn314SmuSetDtbClk(&io, 1, &rep);
    CHECK(rc == BC250_PHX_SMU_TX_OK && s.last_msg_id == 0x17u && s.last_param == 1u,
          "SMU_SET_DTBCLK_0X17_OK");

    /* 6. Pre-wait busy timeout -> ERR_BUSY, zero mailbox writes. */
    mock_smu_init(&s);
    s.busy_pre_reads = 100;
    rc = Bc250PhxDcn314SmuSetDispclkKhz(&io, 600000u, &actual_khz, &rep);
    CHECK(rc == BC250_PHX_SMU_TX_ERR_BUSY && s.write_count == 0 && actual_khz == 0u,
          "SMU_PREWAIT_BUSY_NO_WRITES");

    /* 7. Post-wait timeout -> ERR_TIMEOUT, bounded stalls. */
    mock_smu_init(&s);
    s.busy_post_reads = 100;
    rc = Bc250PhxDcn314SmuSetDispclkKhz(&io, 600000u, &actual_khz, &rep);
    CHECK(rc == BC250_PHX_SMU_TX_ERR_TIMEOUT && s.stall_count == 5 && actual_khz == 0u,
          "SMU_POSTWAIT_BOUNDED_TIMEOUT");

    /* 8. RESULT_FAILED (0xFF) clears C2PMSG_91 back to RESULT_OK (1) matching dcn314_smu.c:150. */
    mock_smu_init(&s);
    s.next_result_91 = BC250_PHX_VBIOSSMC_RESULT_FAILED;
    s.next_reply_83 = 700u;
    rc = Bc250PhxDcn314SmuSetHardMinDcfclkKhz(&io, 400000u, &actual_khz, &rep);
    CHECK(rc == BC250_PHX_SMU_TX_ERR_REJECTED &&
          rep.PostResp91 == BC250_PHX_VBIOSSMC_RESULT_FAILED &&
          s.c2p91 == BC250_PHX_VBIOSSMC_RESULT_OK &&
          actual_khz == 0u,
          "SMU_RESULT_FAILED_RESETS_LATCH_TO_OK");

    /* 9. REJECTED_PREREQ (0xFD) fails closed even if C2PMSG_83 looks valid. */
    mock_smu_init(&s);
    s.next_result_91 = BC250_PHX_VBIOSSMC_RESULT_REJECTED_PREREQ;
    s.next_reply_83 = 720u;
    rc = Bc250PhxDcn314SmuSetDispclkKhz(&io, 720000u, &actual_khz, &rep);
    CHECK(rc == BC250_PHX_SMU_TX_ERR_REJECTED && actual_khz == 0u,
          "SMU_REJECTED_PREREQ_FAILS_CLOSED");

    /* 10. I/O error propagation. */
    mock_smu_init(&s);
    s.fail_write_at = 2;
    rc = Bc250PhxDcn314SmuSetDispclkKhz(&io, 600000u, &actual_khz, &rep);
    CHECK(rc == BC250_PHX_SMU_TX_ERR_IO && actual_khz == 0u, "SMU_IO_ERROR_PROPAGATED");
}

/* ============================================================================
 * 3. Multi-Pipe DCN 3.1.4 Register Macro & Seg3 Extractor Spot-Checks
 * ========================================================================== */

static void test_multipipe_regs_and_seg3(void)
{
    uint32_t off = 0u;
    const uint32_t seg1 = BC250_PHX_DCN314_DMU_SEG1_DEFAULT;
    const uint32_t seg2 = BC250_PHX_DCN314_DMU_SEG2_DEFAULT;
    const uint32_t seg3 = BC250_PHX_DCN314_DMU_SEG3_DEFAULT;
    const uint32_t bar5 = 0x20000u;

    /* Spot-check pipe 0..3 / DIG 0..4 / HPD 0..4 / AUX 0..4 / MPC / DCCG against Linux offsets. */
#if defined(PHX_CHECK_LINUX_HEADERS)
    CHECK(Bc250PhxDcn314PipeRegOffset(seg2, 3u, BC250_PHX_DCN314_HUBP0_SURFACE_CONFIG, bar5, &off) &&
          off == (seg2 + regHUBP3_DCSURF_SURFACE_CONFIG), "REG_HUBP3_SPOTCHECK");
    CHECK(Bc250PhxDcn314PipeRegOffset(seg2, 1u, BC250_PHX_DCN314_HUBP0_HUBP_CLK_CNTL, bar5, &off) &&
          off == (seg2 + regHUBP1_HUBP_CLK_CNTL) &&
          BC250_PHX_DCN314_HUBP_CLK_CNTL_CLOCK_ENABLE_MASK == HUBP0_HUBP_CLK_CNTL__HUBP_CLOCK_ENABLE_MASK,
          "REG_HUBP1_CLK_CNTL_SPOTCHECK");
    CHECK(Bc250PhxDcn314DppRegOffset(seg2, 1u, BC250_PHX_DCN314_DPP_TOP0_DPP_CONTROL, bar5, &off) &&
          off == (seg2 + regDPP_TOP1_DPP_CONTROL) &&
          BC250_PHX_DCN314_DPP_CONTROL_CLOCK_ENABLE_MASK == DPP_TOP0_DPP_CONTROL__DPP_CLOCK_ENABLE_MASK,
          "REG_DPP1_CONTROL_SPOTCHECK");
    CHECK(Bc250PhxDcn314OtgRegOffset(seg2, 1u, BC250_PHX_DCN314_OTG0_VSTARTUP_PARAM, bar5, &off) &&
          off == (seg2 + regOTG1_OTG_VSTARTUP_PARAM) &&
          BC250_PHX_DCN314_OTG_VSTARTUP_START_MASK == OTG0_OTG_VSTARTUP_PARAM__VSTARTUP_START_MASK,
          "REG_OTG1_VSTARTUP_SPOTCHECK");
    CHECK(Bc250PhxDcn314OtgRegOffset(seg2, 1u, BC250_PHX_DCN314_OTG0_VUPDATE_PARAM, bar5, &off) &&
          off == (seg2 + regOTG1_OTG_VUPDATE_PARAM) &&
          BC250_PHX_DCN314_OTG_VUPDATE_OFFSET_MASK == OTG0_OTG_VUPDATE_PARAM__VUPDATE_OFFSET_MASK &&
          BC250_PHX_DCN314_OTG_VUPDATE_WIDTH_MASK == OTG0_OTG_VUPDATE_PARAM__VUPDATE_WIDTH_MASK,
          "REG_OTG1_VUPDATE_SPOTCHECK");
    CHECK(Bc250PhxDcn314OtgRegOffset(seg2, 1u, BC250_PHX_DCN314_OTG0_VREADY_PARAM, bar5, &off) &&
          off == (seg2 + regOTG1_OTG_VREADY_PARAM) &&
          BC250_PHX_DCN314_OTG_VREADY_OFFSET_MASK == OTG0_OTG_VREADY_PARAM__VREADY_OFFSET_MASK,
          "REG_OTG1_VREADY_SPOTCHECK");
    CHECK(Bc250PhxDcn314OtgRegOffset(seg2, 2u, BC250_PHX_DCN314_OTG0_H_TOTAL, bar5, &off) &&
          off == (seg2 + regOTG2_OTG_H_TOTAL), "REG_OTG2_SPOTCHECK");
    CHECK(Bc250PhxDcn314OdmRegOffset(seg2, 3u, BC250_PHX_DCN314_ODM0_OPTC_DATA_SOURCE_SELECT, bar5, &off) &&
          off == (seg2 + regODM3_OPTC_DATA_SOURCE_SELECT), "REG_ODM3_SPOTCHECK");
    CHECK(Bc250PhxDcn314DppRegOffset(seg2, 3u, BC250_PHX_DCN314_DSCL0_SCL_MODE, bar5, &off) &&
          off == (seg2 + regDSCL3_SCL_MODE), "REG_DSCL3_SPOTCHECK");
    CHECK(Bc250PhxDcn314OppRegOffset(seg2, 3u, BC250_PHX_DCN314_DPG0_CONTROL, bar5, &off) &&
          off == (seg2 + regDPG3_DPG_CONTROL), "REG_DPG3_SPOTCHECK");
    CHECK(Bc250PhxDcn314DigRegOffset(seg2, 4u, BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0, bar5, &off) &&
          off == (seg2 + regDIG4_DIG_FIFO_CTRL0), "REG_DIG4_FIFO_SPOTCHECK");
    CHECK(Bc250PhxDcn314DigRegOffset(seg2, 4u, BC250_PHX_DCN314_DP0_DP_VID_STREAM_CNTL, bar5, &off) &&
          off == (seg2 + regDP4_DP_VID_STREAM_CNTL), "REG_DP4_VID_STREAM_SPOTCHECK");
    CHECK(Bc250PhxDcn314DigRegOffset(seg2, 4u, BC250_PHX_DCN314_DP0_DP_STEER_FIFO, bar5, &off) &&
          off == (seg2 + regDP4_DP_STEER_FIFO), "REG_DP4_STEER_FIFO_SPOTCHECK");
    CHECK(Bc250PhxDcn314HpdRegOffset(seg2, 4u, BC250_PHX_DCN314_HPD0_DC_HPD_CONTROL, bar5, &off) &&
          off == (seg2 + regHPD4_DC_HPD_CONTROL), "REG_HPD4_SPOTCHECK");
    CHECK(Bc250PhxDcn314AuxRegOffset(seg2, 4u, BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL, bar5, &off) &&
          off == (seg2 + regDP_AUX4_AUX_CONTROL), "REG_AUX4_SPOTCHECK");
    CHECK(Bc250PhxDcn314DdcGpioRegOffset(seg2, 4u, BC250_PHX_DCN314_DC_GPIO_DDC1_MASK, bar5, &off) &&
          off == (seg2 + regDC_GPIO_DDC5_MASK), "REG_DDC5_GPIO_SPOTCHECK");
    CHECK(Bc250PhxDcn314DomainPgRegOffset(seg2, 3u, BC250_PHX_DCN314_DOMAIN0_PG_STATUS, bar5, &off) &&
          off == (seg2 + regDOMAIN3_PG_STATUS), "REG_DOMAIN3_PG_SPOTCHECK");
    CHECK(Bc250PhxDcn314MpccRegOffset(seg3, 1u, BC250_PHX_DCN314_MPCC0_TOP_SEL, bar5, &off) &&
          off == (seg3 + regMPCC1_MPCC_TOP_SEL), "REG_MPCC1_SEG3_SPOTCHECK");
    CHECK(Bc250PhxDcn314MpccRegOffset(seg3, 3u, BC250_PHX_DCN314_MPCC0_STATUS, bar5, &off) &&
          off == (seg3 + regMPCC3_MPCC_STATUS), "REG_MPCC3_SEG3_SPOTCHECK");
    CHECK(Bc250PhxDcn314MpcOutRegOffset(seg3, 1u, bar5, &off) &&
          off == (seg3 + regMPC_OUT1_MUX), "REG_MPC_OUT1_SEG3_SPOTCHECK");
    CHECK(Bc250PhxDcn314DccgOtgRegOffset(seg1, 3u, BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL, bar5, &off) &&
          off == (seg1 + regOTG3_PIXEL_RATE_CNTL), "REG_DCCG_OTG3_SEG1_SPOTCHECK");
#else
    CHECK(Bc250PhxDcn314DigRegOffset(seg2, 4u, BC250_PHX_DCN314_DIG0_DIG_FIFO_CTRL0, bar5, &off) &&
          off == (seg2 + 0x2491u), "REG_DIG4_FIFO_LITERAL");
    CHECK(Bc250PhxDcn314MpccRegOffset(seg3, 1u, BC250_PHX_DCN314_MPCC0_TOP_SEL, bar5, &off) &&
          off == (seg3 + 0x0020u), "REG_MPCC1_SEG3_LITERAL");
#endif

    /* Out-of-range instance & BAR5 bounds refusals. */
    CHECK(!Bc250PhxDcn314OdmRegOffset(seg2, 4u, BC250_PHX_DCN314_ODM0_OPTC_DATA_SOURCE_SELECT, bar5, &off),
          "REG_ODM4_OOB_REJECTED");
    CHECK(!Bc250PhxDcn314DigRegOffset(seg2, 5u, BC250_PHX_DCN314_DIG0_DIG_BE_CNTL, bar5, &off),
          "REG_DIG5_OOB_REJECTED");
    CHECK(!Bc250PhxDcn314MpccRegOffset(seg3, 4u, BC250_PHX_DCN314_MPCC0_TOP_SEL, bar5, &off),
          "REG_MPCC4_OOB_REJECTED");
    CHECK(!Bc250PhxDcn314AuxRegOffset(seg2, 0u, BC250_PHX_DCN314_DP_AUX0_AUX_CONTROL, 0x100u, &off),
          "REG_AUX0_BAR5_OOB_REJECTED");

    /* Shared DC_GPIO_AUX_CTRL_5 per-pad bit isolation (pad 0 = eDP bit 12; pads 1..4 = bits 13..16). */
    CHECK(BC250_PHX_DCN314_AUX_CTRL_5_DDC_PAD_I2CMODE(0u) == 0x00001000u &&
          BC250_PHX_DCN314_AUX_CTRL_5_DDC_PAD_I2CMODE(1u) == 0x00002000u &&
          BC250_PHX_DCN314_AUX_CTRL_5_DDC_PAD_I2CMODE(2u) == 0x00004000u &&
          BC250_PHX_DCN314_AUX_CTRL_5_DDC_PAD_I2CMODE(3u) == 0x00008000u &&
          BC250_PHX_DCN314_AUX_CTRL_5_DDC_PAD_I2CMODE(4u) == 0x00010000u,
          "REG_DDC_PAD_I2CMODE_PER_PAD_BITS");
}

int main(void)
{
    printf("=== Phoenix DCN 3.1.4 DMUB / SMU / Multi-Pipe Regs Host Test Suite ===\n");
    test_dmub_packet_encoding();
    test_dmub_ordering_wrap_reply_and_faults();
    test_smu_display_clocks();
    test_multipipe_regs_and_seg3();
    printf("PHX_DMUB_SMU_SUMMARY: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
