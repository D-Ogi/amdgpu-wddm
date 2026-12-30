/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * M6b Pillar 1 host test suite for Phoenix DCN 3.1.4 hybrid MIT dmub/ + dml314/.
 *
 * Linked directly against the exact same nagi_phoenix.lib used by bc250kmd.sys.
 * Optional real firmware path: pass as argv[1] or set NAGI_PHX_DMCUB_BIN;
 * defaults to the built-in 350,496 B synthetic fixture.
 *
 * Tests:
 *   1. Real dcn_3_1_4_dmcub.bin (optional via argv[1]/env) or exact 350,496 B
 *      synthetic fixture window calculation + negative controls:
 *      - 1-byte-short, corrupt header, zero inst_const, overflow, bad offset, NULL args
 *      - C1 underflow regression (inst_const_bytes = 1, 256, 511, 575 with bss = 0)
 *      - C1 crafted huge fw_region_size (0xF0000000u) footer rejection (+ valid footer control)
 *   2. All 4 NagiPhxDmubState transitions + all-ones bus-fault fail-closed control.
 *   3. Real dml314 validation of all 3 real Legion Go timings (OTG blank convention)
 *      + OTG fallback convention test (zero blank_start / blank_end).
 *   4. Negative DML314 controls:
 *        - Undersized pitch (< h_active)
 *        - Linear 90 deg and 270 deg rotation (dm_vert + dm_sw_linear must fail)
 *        - M3 sync-width overflow / invalid sync-width (v_sync_width = 0xFFFFFFFFu, 0, >= vblank)
 *        - NULL / undersized / misaligned workspace, NULL mode/out, invalid bpp/rotation
 *   5. 2-adapter isolation proof (4 channels vs 2 channels) proving 0 cross-adapter mutation.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nagi_phoenix_api.h"
#include "nagi_phx_dcn314_api.h"

#define TEST_DMUB_FW_META_MAGIC 0x444D5542u

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, name) do { \
    if (cond) { \
        g_pass++; \
        printf("  PASS: %s\n", (name)); \
    } else { \
        g_fail++; \
        printf("  FAIL: %s (line %d)\n", (name), __LINE__); \
    } \
} while (0)

static void wr32_le(uint8_t *buf, size_t off, uint32_t v)
{
    buf[off + 0u] = (uint8_t)(v & 0xFFu);
    buf[off + 1u] = (uint8_t)((v >> 8) & 0xFFu);
    buf[off + 2u] = (uint8_t)((v >> 16) & 0xFFu);
    buf[off + 3u] = (uint8_t)((v >> 24) & 0xFFu);
}

static void wr16_le(uint8_t *buf, size_t off, uint16_t v)
{
    buf[off + 0u] = (uint8_t)(v & 0xFFu);
    buf[off + 1u] = (uint8_t)((v >> 8) & 0xFFu);
}

static uint8_t *build_synthetic_dmcub(uint32_t inst_bytes, uint32_t bss_bytes, uint32_t *out_total)
{
    uint32_t total = 256u + inst_bytes + bss_bytes;
    uint8_t *buf = (uint8_t *)calloc(1u, total);

    *out_total = 0u;
    if (!buf) {
        return NULL;
    }
    wr32_le(buf, 0u, total);            /* size_bytes */
    wr32_le(buf, 4u, 40u);              /* header_size_bytes */
    wr16_le(buf, 8u, 1u);               /* header_version_major */
    wr16_le(buf, 10u, 0u);              /* header_version_minor */
    wr16_le(buf, 12u, 3u);              /* ip_version_major */
    wr16_le(buf, 14u, 1u);              /* ip_version_minor */
    wr32_le(buf, 16u, 0x08006200u);     /* ucode_version */
    wr32_le(buf, 20u, inst_bytes);      /* ucode_size_bytes */
    wr32_le(buf, 24u, 256u);            /* ucode_array_offset_bytes */
    wr32_le(buf, 28u, 0u);              /* crc32 */
    wr32_le(buf, 32u, inst_bytes);      /* inst_const_bytes */
    wr32_le(buf, 36u, bss_bytes);       /* bss_data_bytes */
    *out_total = total;
    return buf;
}

static uint8_t *load_real_or_fixture_dmcub(const char *opt_path, uint32_t *out_bytes, int *out_from_disk)
{
    uint8_t *buf;

    *out_bytes = 0u;
    *out_from_disk = 0;

    if (opt_path && opt_path[0] != '\0') {
        FILE *fp = fopen(opt_path, "rb");
        if (fp) {
            long sz;
            if (fseek(fp, 0, SEEK_END) == 0) {
                sz = ftell(fp);
                if (sz > 256L && sz < 16L * 1024L * 1024L && fseek(fp, 0, SEEK_SET) == 0) {
                    buf = (uint8_t *)malloc((size_t)sz);
                    if (buf && fread(buf, 1u, (size_t)sz, fp) == (size_t)sz) {
                        fclose(fp);
                        *out_bytes = (uint32_t)sz;
                        *out_from_disk = 1;
                        printf("  INFO: loaded real firmware (%u B)\n", *out_bytes);
                        return buf;
                    }
                    free(buf);
                }
            }
            fclose(fp);
        }
    }

    /* Exact 350,496 B synthetic fixture matching real dcn_3_1_4_dmcub.bin header layout. */
    buf = build_synthetic_dmcub(350240u, 0u, out_bytes);
    if (buf) {
        printf("  INFO: using built-in 350496 B dcn_3_1_4_dmcub.bin synthetic fixture\n");
    }
    return buf;
}

static NagiPhxDmlModeIn make_legion_mode(uint32_t h_total, uint32_t v_total, uint32_t pclk_khz)
{
    NagiPhxDmlModeIn m;
    uint32_t h_blank = h_total - 1600u;
    uint32_t v_blank = v_total - 2560u;
    uint32_t h_front_porch = 48u;
    uint32_t v_front_porch = 16u;

    memset(&m, 0, sizeof(m));
    m.h_active = 1600u;
    m.v_active = 2560u;
    m.h_total = h_total;
    m.v_total = v_total;
    /* OTG register convention: blank_end = blank - front_porch < blank_start = blank_end + active. */
    m.h_blank_end = h_blank - h_front_porch;
    m.h_blank_start = m.h_blank_end + m.h_active;
    m.v_blank_end = v_blank - v_front_porch;
    m.v_blank_start = m.v_blank_end + m.v_active;
    m.h_sync_width = 32u;
    m.v_sync_width = 8u;
    m.pixel_clock_khz = pclk_khz;
    m.pitch_pixels = 1600u;
    m.bpp = 32u;
    m.rotation_deg = 0u;
    m.dram_channels = 4u;
    m.dram_width_bits = 32u;
    return m;
}

static void write_dmub_meta_footer(uint8_t *blob, uint32_t total_bytes, uint32_t fw_region_size,
                                   uint32_t trace_buf_size, uint32_t shared_state_size)
{
    /* Combined inst_const metadata sits 64 B before the 256 B PSP footer at end of inst_const. */
    size_t meta_off = (size_t)total_bytes - 256u - 64u;
    memset(blob + meta_off, 0, 64u);
    wr32_le(blob, meta_off + 0u, TEST_DMUB_FW_META_MAGIC);
    wr32_le(blob, meta_off + 4u, fw_region_size);
    wr32_le(blob, meta_off + 8u, trace_buf_size);
    wr32_le(blob, meta_off + 12u, 0x08006200u);
    blob[meta_off + 16u] = 1u;
    wr32_le(blob, meta_off + 20u, shared_state_size);
}

static void test_dmub_window(const char *opt_fw_path)
{
    uint32_t fw_bytes = 0u;
    int from_disk = 0;
    uint8_t *fw_buf = load_real_or_fixture_dmcub(opt_fw_path, &fw_bytes, &from_disk);
    NagiPhxDmubWindowInfo info;
    NagiPhxDmubWindowInfo bad_info;
    uint8_t *corrupt;
    uint8_t *tiny;
    uint32_t tiny_bytes;
    int rc;

    CHECK(fw_buf != NULL && (from_disk ? (fw_bytes > 256u) : (fw_bytes == 350496u)),
          "DMUB_BLOB_READY_350496B");
    if (!fw_buf) {
        return;
    }

    /* Positive: full real blob (or exact 350,496 B synthetic fixture). */
    memset(&info, 0xA5, sizeof(info));
    rc = nagi_phx_dmub_calc_window(fw_buf, fw_bytes, &info);
    CHECK(rc == 0 &&
          info.fb_size > 0u &&
          info.fb_alignment == (1024u * 1024u) &&
          info.region_count >= 12u &&
          (from_disk ? (info.inst_const_size >= 576u) : (info.inst_const_size == 350240u)) &&
          info.bss_data_size == 0u &&
          info.inbox1_offset > 0u &&
          info.inbox1_size == 8192u,
          "DMUB_CALC_WINDOW_REAL_BLOB_PASS");
    printf("  INFO: dmub window fb_size=%u B align=%u regions=%u inst=%u bss=%u inbox1=(off=%u, sz=%u) disk=%d\n",
           info.fb_size, info.fb_alignment, info.region_count,
           info.inst_const_size, info.bss_data_size,
           info.inbox1_offset, info.inbox1_size, from_disk);

    /* Negative: 1-byte-short truncation must fail and zero out_info. */
    memset(&bad_info, 0xCC, sizeof(bad_info));
    rc = nagi_phx_dmub_calc_window(fw_buf, fw_bytes - 1u, &bad_info);
    CHECK(rc < 0 && bad_info.fb_size == 0u && bad_info.region_count == 0u,
          "DMUB_CALC_WINDOW_1BYTE_SHORT_REJECTED");

    /* Negative: corrupt header_version_major. */
    corrupt = (uint8_t *)malloc(fw_bytes);
    CHECK(corrupt != NULL, "DMUB_CORRUPT_ALLOC");
    if (corrupt) {
        memcpy(corrupt, fw_buf, fw_bytes);
        wr16_le(corrupt, 8u, 99u);
        memset(&bad_info, 0xCC, sizeof(bad_info));
        rc = nagi_phx_dmub_calc_window(corrupt, fw_bytes, &bad_info);
        CHECK(rc < 0 && bad_info.fb_size == 0u, "DMUB_CALC_WINDOW_CORRUPT_HDR_VER_REJECTED");

        /* Negative: zero inst_const_bytes. */
        memcpy(corrupt, fw_buf, fw_bytes);
        wr32_le(corrupt, 32u, 0u);
        memset(&bad_info, 0xCC, sizeof(bad_info));
        rc = nagi_phx_dmub_calc_window(corrupt, fw_bytes, &bad_info);
        CHECK(rc < 0 && bad_info.fb_size == 0u, "DMUB_CALC_WINDOW_ZERO_INST_REJECTED");

        /* Negative: inst_const + bss overflow past 32-bit / fw_bytes. */
        memcpy(corrupt, fw_buf, fw_bytes);
        wr32_le(corrupt, 32u, 0xFFFFFF00u);
        wr32_le(corrupt, 36u, 0x00001000u);
        memset(&bad_info, 0xCC, sizeof(bad_info));
        rc = nagi_phx_dmub_calc_window(corrupt, fw_bytes, &bad_info);
        CHECK(rc < 0 && bad_info.fb_size == 0u, "DMUB_CALC_WINDOW_OVERFLOW_REJECTED");

        /* Negative: bad ucode_array_offset_bytes. */
        memcpy(corrupt, fw_buf, fw_bytes);
        wr32_le(corrupt, 24u, 128u);
        memset(&bad_info, 0xCC, sizeof(bad_info));
        rc = nagi_phx_dmub_calc_window(corrupt, fw_bytes, &bad_info);
        CHECK(rc < 0 && bad_info.fb_size == 0u, "DMUB_CALC_WINDOW_BAD_OFFSET_REJECTED");
        free(corrupt);
    }

    /* C1 Regression: inst_const_bytes = 1, 256, 511, 575 with bss_data_bytes = 0 must reject without underflow. */
    {
        static const uint32_t k_underflow_sizes[4] = { 1u, 256u, 511u, 575u };
        static const char *const k_underflow_names[4] = {
            "DMUB_CALC_WINDOW_C1_UNDERFLOW_INST_1_REJECTED",
            "DMUB_CALC_WINDOW_C1_UNDERFLOW_INST_256_REJECTED",
            "DMUB_CALC_WINDOW_C1_UNDERFLOW_INST_511_REJECTED",
            "DMUB_CALC_WINDOW_C1_UNDERFLOW_INST_575_REJECTED"
        };
        size_t i;
        for (i = 0u; i < 4u; i++) {
            tiny = build_synthetic_dmcub(k_underflow_sizes[i], 0u, &tiny_bytes);
            memset(&bad_info, 0xCC, sizeof(bad_info));
            rc = tiny ? nagi_phx_dmub_calc_window(tiny, tiny_bytes, &bad_info) : 1;
            CHECK(tiny != NULL && rc < 0 && bad_info.fb_size == 0u && bad_info.region_count == 0u,
                  k_underflow_names[i]);
            free(tiny);
        }
    }

    /* C1 Regression: crafted huge fw_region_size (0xF0000000u) footer must be rejected,
     * while an identical blob with a bounded footer succeeds. */
    tiny = build_synthetic_dmcub(4096u, 0u, &tiny_bytes);
    CHECK(tiny != NULL, "DMUB_C1_FOOTER_BLOB_ALLOC");
    if (tiny) {
        NagiPhxDmubWindowInfo valid_footer_info;

        write_dmub_meta_footer(tiny, tiny_bytes, 0x40000u, 0x10000u, 0x10000u);
        memset(&valid_footer_info, 0, sizeof(valid_footer_info));
        rc = nagi_phx_dmub_calc_window(tiny, tiny_bytes, &valid_footer_info);
        CHECK(rc == 0 && valid_footer_info.fb_size > 0u,
              "DMUB_CALC_WINDOW_C1_BOUNDED_FOOTER_PASS");

        write_dmub_meta_footer(tiny, tiny_bytes, 0xF0000000u, 0x10000u, 0x10000u);
        memset(&bad_info, 0xCC, sizeof(bad_info));
        rc = nagi_phx_dmub_calc_window(tiny, tiny_bytes, &bad_info);
        CHECK(rc < 0 && bad_info.fb_size == 0u && bad_info.region_count == 0u,
              "DMUB_CALC_WINDOW_C1_HUGE_FW_REGION_FOOTER_REJECTED");
        free(tiny);
    }

    /* Negative: NULL args & <= 256 B size. */
    memset(&bad_info, 0xCC, sizeof(bad_info));
    CHECK(nagi_phx_dmub_calc_window(NULL, fw_bytes, &bad_info) < 0 && bad_info.fb_size == 0u,
          "DMUB_CALC_WINDOW_NULL_BLOB_REJECTED");
    CHECK(nagi_phx_dmub_calc_window(fw_buf, fw_bytes, NULL) < 0,
          "DMUB_CALC_WINDOW_NULL_OUT_REJECTED");
    CHECK(nagi_phx_dmub_calc_window(fw_buf, 256u, &bad_info) < 0 && bad_info.fb_size == 0u,
          "DMUB_CALC_WINDOW_256B_ONLY_REJECTED");

    free(fw_buf);
}

static void test_dmub_state_classifier(void)
{
    const uint32_t en = NAGI_PHX_DMCUB_CNTL_ENABLE_MASK;
    const uint32_t dal = NAGI_PHX_DMCUB_SCRATCH0_DAL_FW_MASK;
    const uint32_t mbx = NAGI_PHX_DMCUB_SCRATCH0_MAILBOX_MASK;

    CHECK(nagi_phx_dmub_classify_hw_state(0u, 0u) == NAGI_PHX_DMUB_UNINIT,
          "DMUB_STATE_UNINIT_ZERO");
    CHECK(nagi_phx_dmub_classify_hw_state(0u, dal | mbx) == NAGI_PHX_DMUB_UNINIT,
          "DMUB_STATE_UNINIT_WHEN_DISABLED");
    CHECK(nagi_phx_dmub_classify_hw_state(en, 0u) == NAGI_PHX_DMUB_RESET_DONE,
          "DMUB_STATE_RESET_DONE");
    CHECK(nagi_phx_dmub_classify_hw_state(en, mbx) == NAGI_PHX_DMUB_RESET_DONE,
          "DMUB_STATE_RESET_DONE_WITHOUT_DAL_FW");
    CHECK(nagi_phx_dmub_classify_hw_state(en, dal) == NAGI_PHX_DMUB_HW_INIT_DONE,
          "DMUB_STATE_HW_INIT_DONE");
    CHECK(nagi_phx_dmub_classify_hw_state(en, dal | mbx) == NAGI_PHX_DMUB_FW_AND_MAILBOX_READY,
          "DMUB_STATE_FW_AND_MAILBOX_READY");
    CHECK(nagi_phx_dmub_classify_hw_state(0xFFFFFFFFu, 0xFFFFFFFFu) == NAGI_PHX_DMUB_UNINIT,
          "DMUB_STATE_BUS_FAULT_ALL_ONES_UNINIT");
}

static void test_dmub_vbios_encoders(void)
{
    uint8_t cmd[NAGI_PHX_DMUB_RB_CMD_SIZE];
    NagiPhxDmubDigxEncoderCmd digx;
    NagiPhxDmubDig1TransmitterCmd tx;
    NagiPhxDmubSetPixelClockCmd pclk;

    memset(&digx, 0, sizeof(digx));
    digx.dig_id = 1u;
    digx.action = 0x0Fu;
    digx.lane_num = 4u;
    digx.pclk_10khz = 14850u;
    CHECK(nagi_phx_dmub_encode_digx_encoder(&digx, cmd) == 0 &&
          cmd[0] == NAGI_PHX_DMUB_CMD_VBIOS &&
          cmd[1] == NAGI_PHX_DMUB_VBIOS_DIGX_ENCODER_CONTROL &&
          cmd[4] == 1u && cmd[7] == 4u,
          "DMUB_VBIOS_ENCODE_DIGX_PASS");

    memset(&tx, 0, sizeof(tx));
    tx.phy_id = 1u;
    tx.action = 1u;
    tx.lane_num = 4u;
    CHECK(nagi_phx_dmub_encode_dig1_transmitter(&tx, cmd) == 0 &&
          cmd[0] == NAGI_PHX_DMUB_CMD_VBIOS &&
          cmd[1] == NAGI_PHX_DMUB_VBIOS_DIG1_TRANSMITTER_CONTROL &&
          cmd[4] == 1u && cmd[7] == 4u,
          "DMUB_VBIOS_ENCODE_DIG1_TX_PASS");

    memset(&pclk, 0, sizeof(pclk));
    pclk.pixclk_100hz = 1485000u;
    pclk.crtc_id = 1u;
    CHECK(nagi_phx_dmub_encode_set_pixel_clock(&pclk, cmd) == 0 &&
          cmd[0] == NAGI_PHX_DMUB_CMD_VBIOS &&
          cmd[1] == NAGI_PHX_DMUB_VBIOS_SET_PIXEL_CLOCK &&
          cmd[12] == 1u,
          "DMUB_VBIOS_ENCODE_SET_PCLK_PASS");

    CHECK(nagi_phx_dmub_encode_query_dp_alt(2u, cmd) == 0 &&
          cmd[0] == NAGI_PHX_DMUB_CMD_VBIOS &&
          cmd[1] == NAGI_PHX_DMUB_VBIOS_TRANSMITTER_QUERY_DP_ALT &&
          cmd[4] == 2u,
          "DMUB_VBIOS_ENCODE_QUERY_DP_ALT_PASS");

    {
        NagiPhxDmubNotifyClocksCmd nclk;
        NagiPhxDmubInbox1 r;
        memset(&nclk, 0, sizeof(nclk));
        nclk.dispclk_khz = 720000u;
        nclk.dppclk_khz = 709000u;
        nclk.dcfclk_khz = 400000u;
        CHECK(nagi_phx_dmub_encode_clk_mgr_notify_clocks(&nclk, cmd) == 0 &&
              cmd[0] == NAGI_PHX_DMUB_CMD_CLK_MGR &&
              cmd[1] == NAGI_PHX_DMUB_CLK_MGR_NOTIFY_CLOCKS,
              "DMUB_CLK_MGR_ENCODE_NOTIFY_CLOCKS_PASS");

        memset(&r, 0, sizeof(r));
        r.dmcub_inbox1_base = 0x64000000u;
        r.cw4_base_29 = 0x04000000u;
        r.initialized = 1u;
        CHECK(nagi_phx_dmub_inbox1_mc_addr(0xF400000000ULL, &r) == 0xF400000000ULL,
              "DMUB_INBOX1_MC_ADDR_EXACT_PASS");
    }
}

static void test_rx_reject(void *ws, size_t size, const NagiPhxDmlModeIn *mode)
{
    NagiPhxDmlModeOut out, empty;
    NagiPhxDmlRqDlgTtu regs, zero;

    memset(&out, 0xa5, sizeof(out));
    memset(&regs, 0xa5, sizeof(regs));
    memset(&empty, 0, sizeof(empty));
    memset(&zero, 0, sizeof(zero));
    CHECK(nagi_phx_dml314_model_rotated_rx(ws, size, mode, 24000u, &out, &regs) < 0,
          "DML314_RX_INVALID");
    CHECK(!memcmp(&out, &empty, sizeof(out)) && !memcmp(&regs, &zero, sizeof(regs)),
          "DML314_RX_CLEAR_ON_FAILURE");
}

static void test_rx_panel(void *ws, size_t size, uint32_t vtotal, uint32_t vstart)
{
    NagiPhxDmlModeIn mode = make_legion_mode(1820u, vtotal, 704990u);
    NagiPhxDmlModeIn bad;
    NagiPhxDmlModeOut out, check;
    NagiPhxDmlRqDlgTtu regs, other;
    int rc;

    mode.h_blank_start = 1760u;
    mode.h_blank_end = 160u;
    mode.v_blank_start = vstart;
    mode.v_blank_end = vstart - mode.v_active;
    mode.h_sync_width = 30u;
    mode.v_sync_width = 4u;
    mode.rotation_deg = 0u;
    mode.pitch_pixels = 1664u;
    rc = nagi_phx_dml314_model_rotated_rx(ws, size, &mode, 24000u, &out, &regs);
    CHECK(rc == 0 && out.supported && regs.min_ttu_vblank, "DML314_RX_0");
    rc = nagi_phx_dml314_model_rotated_rx(ws, size, &mode, 24000u, &check, NULL);
    CHECK(rc == 0 && !memcmp(&out, &check, sizeof(out)), "DML314_RX_0_VALIDATE");
    bad = mode;
    bad.pitch_pixels = 1600u;
    test_rx_reject(ws, size, &bad);
    bad.pitch_pixels = 1663u;
    test_rx_reject(ws, size, &bad);
    bad.pitch_pixels = 1665u;
    test_rx_reject(ws, size, &bad);
    bad = mode;
    bad.rotation_deg = 90u;
    test_rx_reject(ws, size, &bad);
    bad.rotation_deg = 270u;
    test_rx_reject(ws, size, &bad);

    mode.rotation_deg = 90u;
    mode.pitch_pixels = 2560u;
    rc = nagi_phx_dml314_model_rotated_rx(ws, size, &mode, 24000u, &out, &regs);
    printf("  INFO: rx_90 (vtotal=%u): disp=%u dcf=%u dpp=%u\n",
           vtotal, out.dispclk_khz, out.dcfclk_khz, out.dppclk_khz);
    CHECK(rc == 0 && out.supported && regs.min_ttu_vblank, "DML314_RX_90");
    CHECK(out.dispclk_khz == 738462u && out.dppclk_khz == 709502u &&
          out.dcfclk_khz == 400000u, "DML314_RX_CLOCKS");
    rc = nagi_phx_dml314_model_rotated_rx(ws, size, &mode, 24000u, &check, NULL);
    CHECK(rc == 0 && !memcmp(&out, &check, sizeof(out)), "DML314_RX_VALIDATE");
    rc = nagi_phx_dml314_model_rotated_rx(ws, size, &mode, 0u, &check, &other);
    CHECK(rc == 0 && !memcmp(&out, &check, sizeof(out)) && !memcmp(&regs, &other, sizeof(regs)),
          "DML314_RX_DEFAULT_REFCLK");
    mode.rotation_deg = 270u;
    rc = nagi_phx_dml314_calc_rq_dlg_ttu(ws, size, &mode, 24000u, &check, &other);
    CHECK(rc == 0 && !check.supported, "DML314_RX_LEGACY_LINEAR");
    rc = nagi_phx_dml314_model_rotated_rx(ws, size, &mode, 24000u, &check, &other);
    CHECK(rc == 0 && !memcmp(&out, &check, sizeof(out)) && !memcmp(&regs, &other, sizeof(regs)),
          "DML314_RX_270");

    test_rx_reject(ws, size - 1u, &mode);
    test_rx_reject(ws, size, NULL);
    bad = mode;
    bad.pitch_pixels = 1600u;
    test_rx_reject(ws, size, &bad);
    bad = mode;
    bad.pitch_pixels = 2559u;
    test_rx_reject(ws, size, &bad);
    bad = mode;
    bad.pitch_pixels = 2688u;
    test_rx_reject(ws, size, &bad);
    bad = mode;
    bad.rotation_deg = 0u;
    test_rx_reject(ws, size, &bad);
    bad = mode;
    bad.rotation_deg = 180u;
    test_rx_reject(ws, size, &bad);
    bad = mode;
    bad.rotation_deg = 360u;
    test_rx_reject(ws, size, &bad);
    bad = mode;
    bad.h_active = 1664u;
    test_rx_reject(ws, size, &bad);
    bad = mode;
    bad.bpp = 16u;
    test_rx_reject(ws, size, &bad);
    bad = mode;
    bad.v_total = 6314u;
    test_rx_reject(ws, size, &bad);
    bad = mode;
    bad.v_blank_end = 0u;
    test_rx_reject(ws, size, &bad);
    bad = mode;
    bad.dram_channels = 0u;
    test_rx_reject(ws, size, &bad);
}

static void test_dml314_modes_and_isolation(void)
{
    size_t ws_size = nagi_phx_dml314_workspace_size();
    void *ws_a;
    void *ws_b;
    NagiPhxDmlModeIn m_144;
    NagiPhxDmlModeIn m_144_fallback;
    NagiPhxDmlModeIn m_60_vrr;
    NagiPhxDmlModeIn m_60_edid;
    NagiPhxDmlModeIn m_bad;
    NagiPhxDmlModeOut out_144;
    NagiPhxDmlModeOut out_144_fallback;
    NagiPhxDmlModeOut out_60_vrr;
    NagiPhxDmlModeOut out_60_edid;
    NagiPhxDmlModeOut out_bad;
    NagiPhxDmlModeOut out_4ch_1;
    NagiPhxDmlModeOut out_2ch;
    NagiPhxDmlModeOut out_4ch_2;
    int rc;

    CHECK(ws_size >= 4096u && ws_size < (4u * 1024u * 1024u), "DML314_WORKSPACE_SIZE_SANE");
    printf("  INFO: dml314 workspace_size=%zu B\n", ws_size);

    ws_a = malloc(ws_size);
    ws_b = malloc(ws_size);
    CHECK(ws_a != NULL && ws_b != NULL, "DML314_WORKSPACE_ALLOC");
    if (!ws_a || !ws_b) {
        free(ws_a);
        free(ws_b);
        return;
    }

    test_rx_panel(ws_a, ws_size, 2690u, 2660u);
    test_rx_panel(ws_a, ws_size, 6456u, 2657u);

    /* 1. Legion Go 1600x2560 @ 144 Hz (1820x2690 @ 704990 kHz). */
    m_144 = make_legion_mode(1820u, 2690u, 704990u);
    rc = nagi_phx_dml314_validate_mode(ws_a, ws_size, &m_144, &out_144);
    CHECK(rc == 0 && out_144.supported == 1u && out_144.voltage_level <= 3u &&
          out_144.dispclk_khz > 0u && out_144.dcfclk_khz > 0u && out_144.dppclk_khz > 0u,
          "DML314_LEGION_144HZ_1820x2690_704990KHZ_PASS");
    printf("  INFO: 144Hz (1820x2690@704990kHz): sup=%u vl=%u disp=%u dcf=%u dpp=%u margin=%uus\n",
           out_144.supported, out_144.voltage_level, out_144.dispclk_khz,
           out_144.dcfclk_khz, out_144.dppclk_khz, out_144.vactive_margin_us);
    /* DFS-rounded calculated clocks for 704990 kHz at VCO 2400 MHz:
     * DISPCLK_calculated = 9600 / floor(9600 / (704.99 * 1.005 * 1.01)) = 738462 kHz,
     * DPPCLK_calculated  = 738461.538 * ceil(708.51495 * 255 / 738.461538) / 255 = 709502 kHz. */
    CHECK(out_144.dispclk_khz >= 738462u && out_144.dppclk_khz >= 709502u,
          "DML314_1PIPE_144HZ_EXPORTS_CALC_CLOCKS");

    /* L1 Regression: zero blank_start/blank_end triggers OTG fallback and matches explicit OTG mode. */
    m_144_fallback = m_144;
    m_144_fallback.h_blank_start = 0u;
    m_144_fallback.h_blank_end = 0u;
    m_144_fallback.v_blank_start = 0u;
    m_144_fallback.v_blank_end = 0u;
    rc = nagi_phx_dml314_validate_mode(ws_a, ws_size, &m_144_fallback, &out_144_fallback);
    CHECK(rc == 0 && out_144_fallback.supported == 1u &&
          memcmp(&out_144, &out_144_fallback, sizeof(out_144)) == 0,
          "DML314_L1_OTG_BLANK_FALLBACK_EXACT_MATCH");

    /* 2. Legion Go 1600x2560 @ 60 Hz long-vblank (1820x6456 @ 704990 kHz). */
    m_60_vrr = make_legion_mode(1820u, 6456u, 704990u);
    rc = nagi_phx_dml314_validate_mode(ws_a, ws_size, &m_60_vrr, &out_60_vrr);
    CHECK(rc == 0 && out_60_vrr.supported == 1u && out_60_vrr.voltage_level <= 3u &&
          out_60_vrr.dispclk_khz > 0u && out_60_vrr.dcfclk_khz > 0u && out_60_vrr.dppclk_khz > 0u,
          "DML314_LEGION_60HZ_1820x6456_704990KHZ_PASS");
    printf("  INFO:  60Hz (1820x6456@704990kHz): sup=%u vl=%u disp=%u dcf=%u dpp=%u margin=%uus\n",
           out_60_vrr.supported, out_60_vrr.voltage_level, out_60_vrr.dispclk_khz,
           out_60_vrr.dcfclk_khz, out_60_vrr.dppclk_khz, out_60_vrr.vactive_margin_us);

    /* 3. Legion Go 1600x2560 @ 60 Hz EDID native (1968x2850 @ 336530 kHz). */
    m_60_edid = make_legion_mode(1968u, 2850u, 336530u);
    rc = nagi_phx_dml314_validate_mode(ws_a, ws_size, &m_60_edid, &out_60_edid);
    CHECK(rc == 0 && out_60_edid.supported == 1u && out_60_edid.voltage_level <= 3u &&
          out_60_edid.dispclk_khz > 0u && out_60_edid.dcfclk_khz > 0u && out_60_edid.dppclk_khz > 0u,
          "DML314_LEGION_60HZ_1968x2850_336530KHZ_PASS");
    printf("  INFO:  60Hz (1968x2850@336530kHz): sup=%u vl=%u disp=%u dcf=%u dpp=%u margin=%uus\n",
           out_60_edid.supported, out_60_edid.voltage_level, out_60_edid.dispclk_khz,
           out_60_edid.dcfclk_khz, out_60_edid.dppclk_khz, out_60_edid.vactive_margin_us);
    /* DFS-rounded calculated clocks for 336530 kHz at VCO 2400 MHz:
     * DISPCLK_calculated = 9600 / 28 = 342857 kHz, DPPCLK_calculated = 338824 kHz. */
    CHECK(out_60_edid.dispclk_khz >= 342857u && out_60_edid.dppclk_khz >= 338824u,
          "DML314_1PIPE_60HZ_EDID_EXPORTS_CALC_CLOCKS");

    /* Negative: undersized pitch (< h_active). */
    m_bad = m_144;
    m_bad.pitch_pixels = 1599u;
    rc = nagi_phx_dml314_validate_mode(ws_a, ws_size, &m_bad, &out_bad);
    CHECK(rc == 0 && out_bad.supported == 0u, "DML314_UNDERSIZED_PITCH_REJECTED");

    /* Negative: linear 90 deg rotation (dm_vert + dm_sw_linear must fail in DML314). */
    m_bad = m_144;
    m_bad.rotation_deg = 90u;
    rc = nagi_phx_dml314_validate_mode(ws_a, ws_size, &m_bad, &out_bad);
    CHECK(rc == 0 && out_bad.supported == 0u, "DML314_LINEAR_ROT90_REJECTED");

    /* Negative: linear 270 deg rotation (dm_vert + dm_sw_linear must fail in DML314). */
    m_bad = m_144;
    m_bad.rotation_deg = 270u;
    rc = nagi_phx_dml314_validate_mode(ws_a, ws_size, &m_bad, &out_bad);
    CHECK(rc == 0 && out_bad.supported == 0u, "DML314_LINEAR_ROT270_REJECTED");

    /* M3 Regression: v_sync_width = 0xFFFFFFFFu and out-of-range sync widths cleanly rejected. */
    m_bad = m_144;
    m_bad.v_sync_width = 0xFFFFFFFFu;
    memset(&out_bad, 0xCC, sizeof(out_bad));
    rc = nagi_phx_dml314_validate_mode(ws_a, ws_size, &m_bad, &out_bad);
    CHECK(rc < 0 && out_bad.supported == 0u && out_bad.dispclk_khz == 0u,
          "DML314_M3_VSYNC_0XFFFFFFFF_REJECTED");

    m_bad = m_144;
    m_bad.h_sync_width = 0xFFFFFFFFu;
    memset(&out_bad, 0xCC, sizeof(out_bad));
    rc = nagi_phx_dml314_validate_mode(ws_a, ws_size, &m_bad, &out_bad);
    CHECK(rc < 0 && out_bad.supported == 0u, "DML314_M3_HSYNC_0XFFFFFFFF_REJECTED");

    m_bad = m_144;
    m_bad.v_sync_width = 0u;
    CHECK(nagi_phx_dml314_validate_mode(ws_a, ws_size, &m_bad, &out_bad) < 0,
          "DML314_M3_VSYNC_ZERO_REJECTED");

    m_bad = m_144;
    m_bad.h_sync_width = 0u;
    CHECK(nagi_phx_dml314_validate_mode(ws_a, ws_size, &m_bad, &out_bad) < 0,
          "DML314_M3_HSYNC_ZERO_REJECTED");

    /* Negative: invalid args (NULL workspace, small workspace, NULL mode, NULL out, bad bpp/rot). */
    CHECK(nagi_phx_dml314_validate_mode(NULL, ws_size, &m_144, &out_bad) < 0,
          "DML314_NULL_WORKSPACE_REJECTED");
    CHECK(nagi_phx_dml314_validate_mode(ws_a, ws_size - 1u, &m_144, &out_bad) < 0,
          "DML314_SMALL_WORKSPACE_REJECTED");
    CHECK(nagi_phx_dml314_validate_mode(ws_a, ws_size, NULL, &out_bad) < 0,
          "DML314_NULL_IN_MODE_REJECTED");
    CHECK(nagi_phx_dml314_validate_mode(ws_a, ws_size, &m_144, NULL) < 0,
          "DML314_NULL_OUT_RESULT_REJECTED");
    m_bad = m_144;
    m_bad.bpp = 16u;
    CHECK(nagi_phx_dml314_validate_mode(ws_a, ws_size, &m_bad, &out_bad) < 0,
          "DML314_UNSUPPORTED_BPP_REJECTED");
    m_bad = m_144;
    m_bad.rotation_deg = 45u;
    CHECK(nagi_phx_dml314_validate_mode(ws_a, ws_size, &m_bad, &out_bad) < 0,
          "DML314_INVALID_ROTATION_REJECTED");

    /* 2-adapter isolation proof: 4ch (Adapter A) vs 2ch (Adapter B) then re-run 4ch on A,
     * plus a constrained 1ch x 8-bit adapter C proving DRAM geometry truly feeds DML314
     * with 0 cross-adapter mutation and bit-exact repeatability. */
    {
        NagiPhxDmlModeIn m_4ch = m_144;
        NagiPhxDmlModeIn m_2ch = m_144;
        NagiPhxDmlModeIn m_1ch_narrow = m_144;
        NagiPhxDmlModeOut out_1ch;

        m_4ch.dram_channels = 4u;
        m_2ch.dram_channels = 2u;
        m_1ch_narrow.dram_channels = 1u;
        m_1ch_narrow.dram_width_bits = 8u;

        rc = nagi_phx_dml314_validate_mode(ws_a, ws_size, &m_4ch, &out_4ch_1);
        CHECK(rc == 0 && out_4ch_1.supported == 1u, "DML314_ADAPTER_A_4CH_FIRST");

        rc = nagi_phx_dml314_validate_mode(ws_b, ws_size, &m_2ch, &out_2ch);
        CHECK(rc == 0 && out_2ch.supported == 1u, "DML314_ADAPTER_B_2CH_RUN");

        rc = nagi_phx_dml314_validate_mode(ws_b, ws_size, &m_1ch_narrow, &out_1ch);
        CHECK(rc == 0 && (out_1ch.supported == 0u || out_1ch.voltage_level > out_4ch_1.voltage_level),
              "DML314_DRAM_GEOM_AFFECTS_RESULT");

        rc = nagi_phx_dml314_validate_mode(ws_a, ws_size, &m_4ch, &out_4ch_2);
        CHECK(rc == 0 && memcmp(&out_4ch_1, &out_4ch_2, sizeof(out_4ch_1)) == 0,
              "DML314_2ADAPTER_ZERO_CROSS_MUTATION");
        printf("  INFO: 2-adapter check: 4ch(sup=%u, vl=%u, dcf=%u) vs 2ch(sup=%u, vl=%u, dcf=%u) vs 1chx8b(sup=%u, vl=%u) -> 4ch repeat exact match\n",
               out_4ch_1.supported, out_4ch_1.voltage_level, out_4ch_1.dcfclk_khz,
               out_2ch.supported, out_2ch.voltage_level, out_2ch.dcfclk_khz,
               out_1ch.supported, out_1ch.voltage_level);
    }

    /* Native 1:1 RQ/DLG/TTU register calculation for Legion Go 60 Hz & 144 Hz + negatives. */
    {
        NagiPhxDmlModeOut out_mode_60;
        NagiPhxDmlModeOut out_mode_144;
        NagiPhxDmlRqDlgTtu regs_60;
        NagiPhxDmlRqDlgTtu regs_144;
        NagiPhxDmlRqDlgTtu regs_144_repeat;
        NagiPhxDmlRqDlgTtu regs_bad;
        NagiPhxDmlModeOut out_mode_bad;

        rc = nagi_phx_dml314_calc_rq_dlg_ttu(ws_a, ws_size, &m_60_edid, 24000u,
                                             &out_mode_60, &regs_60);
        CHECK(rc == 0 && out_mode_60.supported == 1u &&
              regs_60.ref_freq_to_pix_freq > 0u &&
              regs_60.refcyc_per_htotal > 0u &&
              regs_60.dst_y_prefetch > 0u &&
              regs_60.vratio_prefetch > 0u &&
              regs_60.refcyc_per_line_delivery_l > 0u &&
              regs_60.refcyc_per_req_delivery_l > 0u &&
              regs_60.min_ttu_vblank > 0u,
              "DML314_RQ_DLG_TTU_LEGION_60HZ_PASS");

        rc = nagi_phx_dml314_calc_rq_dlg_ttu(ws_a, ws_size, &m_144, 24000u,
                                             &out_mode_144, &regs_144);
        CHECK(rc == 0 && out_mode_144.supported == 1u &&
              regs_144.ref_freq_to_pix_freq > 0u &&
              regs_144.ref_freq_to_pix_freq < regs_60.ref_freq_to_pix_freq &&
              regs_144.refcyc_per_htotal > 0u &&
              regs_144.dst_y_prefetch > 0u &&
              regs_144.vratio_prefetch > 0u &&
              regs_144.refcyc_per_line_delivery_l > 0u &&
              regs_144.refcyc_per_line_delivery_l < regs_60.refcyc_per_line_delivery_l &&
              regs_144.refcyc_per_req_delivery_l > 0u &&
              regs_144.refcyc_per_req_delivery_l < regs_60.refcyc_per_req_delivery_l &&
              regs_144.min_ttu_vblank > 0u,
              "DML314_RQ_DLG_TTU_LEGION_144HZ_TIGHTER_DEADLINES");

        /* Deterministic repeatability across calls. */
        rc = nagi_phx_dml314_calc_rq_dlg_ttu(ws_b, ws_size, &m_144, 0u,
                                             &out_mode_bad, &regs_144_repeat);
        CHECK(rc == 0 && memcmp(&regs_144, &regs_144_repeat, sizeof(regs_144)) == 0,
              "DML314_RQ_DLG_TTU_DEFAULT_24MHZ_EXACT_MATCH");

        /* Negative: NULL out_regs, out-of-range refclk_khz, and unsupported mode. */
        CHECK(nagi_phx_dml314_calc_rq_dlg_ttu(ws_a, ws_size, &m_144, 24000u,
                                              &out_mode_bad, NULL) < 0,
              "DML314_RQ_DLG_TTU_NULL_OUT_REJECTED");
        CHECK(nagi_phx_dml314_calc_rq_dlg_ttu(ws_a, ws_size, &m_144, 5000u,
                                              &out_mode_bad, &regs_bad) < 0,
              "DML314_RQ_DLG_TTU_LOW_REFCLK_REJECTED");
        CHECK(nagi_phx_dml314_calc_rq_dlg_ttu(ws_a, ws_size, &m_144, 200000u,
                                              &out_mode_bad, &regs_bad) < 0,
              "DML314_RQ_DLG_TTU_HIGH_REFCLK_REJECTED");

        m_bad = m_144;
        m_bad.pitch_pixels = 1200u;
        memset(&regs_bad, 0xA5, sizeof(regs_bad));
        rc = nagi_phx_dml314_calc_rq_dlg_ttu(ws_a, ws_size, &m_bad, 24000u,
                                             &out_mode_bad, &regs_bad);
        CHECK(rc == 0 && out_mode_bad.supported == 0u && regs_bad.ref_freq_to_pix_freq == 0u,
              "DML314_RQ_DLG_TTU_UNSUPPORTED_ZEROED");
        printf("  INFO: dml314 rq/dlg/ttu 144Hz: ref2pix=0x%X htot_ref=%u dst_y_pre=%u vratio_pre=0x%X line_del_l=%u req_del_l=%u min_ttu=%u vready=%u\n",
               regs_144.ref_freq_to_pix_freq, regs_144.refcyc_per_htotal,
               regs_144.dst_y_prefetch, regs_144.vratio_prefetch,
               regs_144.refcyc_per_line_delivery_l, regs_144.refcyc_per_req_delivery_l,
               regs_144.min_ttu_vblank, regs_144.vready_at_or_after_vsync);

        /* H1-P2: Legion Go VTotal-extended 60 Hz hot-swap timing (1600x2560,
         * HTotal=1852, VTotal=6314, pclk=704990 kHz, v_blank_start=2626,
         * v_blank_end=66, v_sync_width=4). Must derive real vfront_porch=3688
         * and Linux dcn314_fpu vblank_nom (254) so min_dst_y_next_start < VTotal*4. */
        {
            NagiPhxDmlModeIn m_vext60;
            NagiPhxDmlModeOut out_vext60;
            NagiPhxDmlRqDlgTtu regs_vext60;

            memset(&m_vext60, 0, sizeof(m_vext60));
            m_vext60.h_active = 1600u;
            m_vext60.v_active = 2560u;
            m_vext60.h_total = 1852u;
            m_vext60.v_total = 6314u;
            m_vext60.h_blank_end = 192u;
            m_vext60.h_blank_start = 1792u;
            m_vext60.v_blank_end = 66u;
            m_vext60.v_blank_start = 2626u;
            m_vext60.h_sync_width = 30u;
            m_vext60.v_sync_width = 4u;
            m_vext60.pixel_clock_khz = 704990u;
            m_vext60.pitch_pixels = 1600u;
            m_vext60.bpp = 32u;
            m_vext60.rotation_deg = 0u;
            m_vext60.dram_channels = 4u;
            m_vext60.dram_width_bits = 32u;

            rc = nagi_phx_dml314_calc_rq_dlg_ttu(ws_a, ws_size, &m_vext60, 24000u,
                                                 &out_vext60, &regs_vext60);
            CHECK(rc == 0 && out_vext60.supported == 1u &&
                  regs_vext60.min_dst_y_next_start > 0u &&
                  regs_vext60.min_dst_y_next_start < (m_vext60.v_total * 4u) &&
                  regs_vext60.refcyc_per_line_delivery_l > 0u &&
                  regs_vext60.refcyc_per_req_delivery_l > 0u,
                  "DML314_RQ_DLG_TTU_LEGION_VEXT_60HZ_MIN_DST_Y_BOUNDED");
            printf("  INFO: dml314 vext 60Hz (1852x6314): min_dst_y_next_start=%u (lines=%u < vtotal=%u)\n",
                   regs_vext60.min_dst_y_next_start,
                   regs_vext60.min_dst_y_next_start / 4u,
                   m_vext60.v_total);

            /* Negative controls: invalid OTG v_blank_start <= v_blank_end or > v_total. */
            m_bad = m_vext60;
            m_bad.v_blank_start = 66u;
            CHECK(nagi_phx_dml314_calc_rq_dlg_ttu(ws_a, ws_size, &m_bad, 24000u,
                                                  &out_mode_bad, &regs_bad) < 0,
                  "DML314_VBLANK_START_LE_END_REJECTED");
            m_bad = m_vext60;
            m_bad.v_blank_start = m_vext60.v_total + 1u;
            CHECK(nagi_phx_dml314_calc_rq_dlg_ttu(ws_a, ws_size, &m_bad, 24000u,
                                                  &out_mode_bad, &regs_bad) < 0,
                  "DML314_VBLANK_START_GT_VTOTAL_REJECTED");
        }

        /* 2-pipe DCN 3.1.4 validation & RQ/DLG/TTU: Legion Go eDP + 2560x1440@60 external DP
         * across fixed DET0 = 3 (192 KiB), DET0 = 5 (320 KiB), and DET0 = 6 (384 KiB). */
        {
            static const uint32_t det_cases[3] = { 192u, 320u, 384u };
            NagiPhxDmlModeIn ext_2560 = {0};
            NagiPhxDmlPipesIn pin;
            NagiPhxDmlPipesOut pout, pout_val, pout_bad;
            NagiPhxDmlRqDlgTtu regs2[NAGI_PHX_DML_MAX_PIPES];
            uint32_t k;

            ext_2560.h_active = 2560u;
            ext_2560.v_active = 1440u;
            ext_2560.h_total = 2720u;
            ext_2560.v_total = 1481u;
            ext_2560.h_blank_end = 112u;
            ext_2560.h_blank_start = 2672u;
            ext_2560.v_blank_end = 38u;
            ext_2560.v_blank_start = 1478u;
            ext_2560.h_sync_width = 32u;
            ext_2560.v_sync_width = 5u;
            ext_2560.pixel_clock_khz = 241500u;
            ext_2560.pitch_pixels = 2560u;
            ext_2560.bpp = 32u;
            ext_2560.rotation_deg = 0u;
            ext_2560.dram_channels = 4u;
            ext_2560.dram_width_bits = 32u;
            ext_2560.output_type = NAGI_PHX_DML_OUT_DP;

            /* 1-pipe pipes API: exported DISPCLK/DPPCLK match DFS-rounded calculated clocks. */
            memset(&pin, 0, sizeof(pin));
            pin.modes[0] = m_144;
            pin.modes[0].output_type = NAGI_PHX_DML_OUT_EDP;
            pin.pipe_count = 1u;
            pin.det_size_kb = 192u;
            rc = nagi_phx_dml314_validate_pipes(ws_a, ws_size, &pin, &pout);
            printf("  INFO: 1-pipe 144Hz DET=192KiB: sup=%u vl=%u disp=%u dcf=%u dpp=%u(p0=%u) phy=%u\n",
                   pout.supported, pout.voltage_level, pout.dispclk_khz, pout.dcfclk_khz,
                   pout.dppclk_khz, pout.pipe_dppclk_khz[0], pout.phyclk_khz);
            CHECK(rc == 0 && pout.supported == 1u &&
                  pout.dispclk_khz >= 738462u &&
                  pout.dppclk_khz >= pout.pipe_dppclk_khz[0] &&
                  pout.pipe_dppclk_khz[0] >= 709502u,
                  "DML314_1PIPE_PIPES_API_EXPORTS_CALC_CLOCKS");

            /* Pair A: 1600x2560@144 eDP + 2560x1440@60 DP at DET0 = 192, 320, 384 KiB. */
            for (k = 0u; k < 3u; k++) {
                uint32_t det_kb = det_cases[k];
                memset(&pin, 0, sizeof(pin));
                pin.modes[0] = m_144;
                pin.modes[0].output_type = NAGI_PHX_DML_OUT_EDP;
                pin.modes[1] = ext_2560;
                pin.pipe_count = 2u;
                pin.det_size_kb = det_kb;

                rc = nagi_phx_dml314_calc_rq_dlg_ttu_pipes(ws_a, ws_size, &pin, 24000u, &pout, regs2);
                printf("  INFO: 2-pipe 144Hz+1440p60 DET=%uKiB: sup=%u vl=%u disp=%u dcf=%u dpp=%u(p0=%u,p1=%u) phy=%u det=(%u+%u) compbuf=%u unb=%u margin=%uus\n",
                       det_kb, pout.supported, pout.voltage_level, pout.dispclk_khz, pout.dcfclk_khz,
                       pout.dppclk_khz, pout.pipe_dppclk_khz[0], pout.pipe_dppclk_khz[1],
                       pout.phyclk_khz, pout.det_size_kb[0], pout.det_size_kb[1],
                       pout.compbuf_size_kb, pout.unbounded_req_mode, pout.vactive_margin_us);
                CHECK(rc == 0 && pout.supported == 1u && pout.pipe_count == 2u &&
                      pout.unbounded_req_mode == 0u &&
                      pout.det_size_kb[0] == det_kb && pout.det_size_kb[1] == det_kb &&
                      pout.compbuf_size_kb >= NAGI_PHX_DML_MIN_COMPBUF_KB &&
                      (pout.det_size_kb[0] + pout.det_size_kb[1] + pout.compbuf_size_kb) <= NAGI_PHX_DML_CRB_TOTAL_KB &&
                      pout.pipe_dppclk_khz[0] > 650000u &&
                      pout.pipe_dppclk_khz[1] > 200000u && pout.pipe_dppclk_khz[1] < 350000u &&
                      pout.pipe_dppclk_khz[1] < pout.pipe_dppclk_khz[0] &&
                      regs2[0].ref_freq_to_pix_freq > 0u && regs2[0].min_ttu_vblank > 0u &&
                      regs2[1].ref_freq_to_pix_freq > 0u && regs2[1].min_ttu_vblank > 0u &&
                      regs2[0].ref_freq_to_pix_freq != regs2[1].ref_freq_to_pix_freq,
                      "DML314_2PIPE_144HZ_1440P60_FIXED_DET_PASS");
                CHECK(pout.dispclk_khz >= 738462u &&
                      pout.dppclk_khz >= pout.pipe_dppclk_khz[0] &&
                      pout.dppclk_khz >= pout.pipe_dppclk_khz[1] &&
                      pout.pipe_dppclk_khz[0] >= 709502u &&
                      pout.pipe_dppclk_khz[1] >= 243258u,
                      "DML314_2PIPE_144HZ_1440P60_EXPORTS_CALC_CLOCKS");

                rc = nagi_phx_dml314_validate_pipes(ws_b, ws_size, &pin, &pout_val);
                CHECK(rc == 0 && memcmp(&pout_val, &pout, sizeof(pout)) == 0,
                      "DML314_2PIPE_VALIDATE_MATCHES_CALC");
            }

            /* Default det_size_kb == 0 uses 384 KiB (DCN3_14_DEFAULT_DET_SIZE). */
            memset(&pin, 0, sizeof(pin));
            pin.modes[0] = m_60_edid;
            pin.modes[0].output_type = NAGI_PHX_DML_OUT_EDP;
            pin.modes[1] = ext_2560;
            pin.pipe_count = 2u;
            pin.det_size_kb = 0u;
            rc = nagi_phx_dml314_validate_pipes(ws_a, ws_size, &pin, &pout);
            printf("  INFO: 2-pipe 60Hz+1440p60 DET=384KiB: sup=%u vl=%u disp=%u dcf=%u dpp=%u(p0=%u,p1=%u) phy=%u\n",
                   pout.supported, pout.voltage_level, pout.dispclk_khz, pout.dcfclk_khz,
                   pout.dppclk_khz, pout.pipe_dppclk_khz[0], pout.pipe_dppclk_khz[1], pout.phyclk_khz);
            CHECK(rc == 0 && pout.supported == 1u &&
                  pout.det_size_kb[0] == 384u && pout.det_size_kb[1] == 384u &&
                  pout.unbounded_req_mode == 0u,
                  "DML314_2PIPE_DEFAULT_DET_384KB");
            CHECK(pout.dispclk_khz >= 342857u &&
                  pout.dppclk_khz >= pout.pipe_dppclk_khz[0] &&
                  pout.dppclk_khz >= pout.pipe_dppclk_khz[1] &&
                  pout.pipe_dppclk_khz[0] >= 338824u,
                  "DML314_2PIPE_60HZ_1440P60_EXPORTS_CALC_CLOCKS");

            /* Negative controls: bad pipe_count, NULL regs, invalid det_size_kb, invalid output_type. */
            pin.pipe_count = 0u;
            CHECK(nagi_phx_dml314_validate_pipes(ws_a, ws_size, &pin, &pout_bad) < 0,
                  "DML314_2PIPE_COUNT_ZERO_REJECTED");
            pin.pipe_count = 3u;
            CHECK(nagi_phx_dml314_validate_pipes(ws_a, ws_size, &pin, &pout_bad) < 0,
                  "DML314_2PIPE_COUNT_GT2_REJECTED");
            pin.pipe_count = 2u;
            CHECK(nagi_phx_dml314_calc_rq_dlg_ttu_pipes(ws_a, ws_size, &pin, 24000u, &pout_bad, NULL) < 0,
                  "DML314_2PIPE_NULL_REGS_REJECTED");

            pin.det_size_kb = 63u;
            CHECK(nagi_phx_dml314_validate_pipes(ws_a, ws_size, &pin, &pout_bad) < 0,
                  "DML314_2PIPE_DET_63_REJECTED");
            pin.det_size_kb = 448u;
            CHECK(nagi_phx_dml314_validate_pipes(ws_a, ws_size, &pin, &pout_bad) < 0,
                  "DML314_2PIPE_DET_448_REJECTED");
            pin.det_size_kb = 512u;
            CHECK(nagi_phx_dml314_validate_pipes(ws_a, ws_size, &pin, &pout_bad) < 0,
                  "DML314_2PIPE_DET_512_REJECTED");
            pin.det_size_kb = 192u;

            pin.modes[1].output_type = 99u;
            CHECK(nagi_phx_dml314_validate_pipes(ws_a, ws_size, &pin, &pout_bad) < 0,
                  "DML314_2PIPE_BAD_OUTPUT_TYPE_REJECTED");

            /* Multi-DPP / ODM combine external mode (5120x2160@120, 1408 MHz) rejected cleanly. */
            memset(&pin, 0, sizeof(pin));
            pin.modes[0] = m_60_edid;
            pin.modes[1] = ext_2560;
            pin.modes[1].h_active = 5120u;
            pin.modes[1].v_active = 2160u;
            pin.modes[1].h_total = 5280u;
            pin.modes[1].v_total = 2222u;
            pin.modes[1].h_blank_end = 112u;
            pin.modes[1].h_blank_start = 5232u;
            pin.modes[1].v_blank_end = 40u;
            pin.modes[1].v_blank_start = 2200u;
            pin.modes[1].pixel_clock_khz = 1408000u;
            pin.modes[1].pitch_pixels = 5120u;
            pin.pipe_count = 2u;
            pin.det_size_kb = 192u;
            rc = nagi_phx_dml314_validate_pipes(ws_a, ws_size, &pin, &pout_bad);
            CHECK(rc == 0 && pout_bad.supported == 0u, "DML314_2PIPE_MULTI_DPP_ODM_REJECTED");
        }
    }

    free(ws_a);
    free(ws_b);
}

/* ============================================================================
 * DMUB Foreign Halt & Exact Seg2 MMIO Allow-List Tests
 * ========================================================================== */

#define DMUB_TEST_BAR5_DWORDS   0x20000u
#define DMUB_TEST_SEG2_BASE     0x034C0u
#define DMUB_TEST_SEG2_ALT_BASE 0x05000u

typedef struct DmubHaltHost {
    uint32_t bar5[DMUB_TEST_BAR5_DWORDS];
    uint32_t dmu_seg2_base;
    uint32_t irql;
    uint64_t mono_ns;
    uint32_t mmio_reads;
    uint32_t mmio_writes;
    uint32_t trap_count;
    int      last_trap_rc;
    int      sticky_dmcub_enable;
    int      ack_stop_fw;
    int      preserve_soft_reset_bits_ok;
} DmubHaltHost;

static void *dmub_host_alloc(void *ctx, size_t n) { (void)ctx; return calloc(1u, n); }
static void dmub_host_free(void *ctx, void *p) { (void)ctx; free(p); }
static uint32_t dmub_host_irql(void *ctx) { return ((DmubHaltHost *)ctx)->irql; }
static uint64_t dmub_host_lock_acq(void *ctx, uint32_t *w, bool irq) { (void)ctx; (void)irq; *w = 1u; return 0ULL; }
static void dmub_host_lock_rel(void *ctx, uint32_t *w, uint64_t t, bool irq) { (void)ctx; (void)t; (void)irq; *w = 0u; }
static uint64_t dmub_host_tid(void) { return 0x4242ULL; }
static void dmub_host_stall(void *ctx, uint32_t us) { ((DmubHaltHost *)ctx)->mono_ns += (uint64_t)us * 1000ULL; }
static uint64_t dmub_host_mono(void *ctx) { return ((DmubHaltHost *)ctx)->mono_ns; }
static void dmub_host_trap(void *ctx, const char *sym, uint32_t irql, int rc)
{
    DmubHaltHost *h = (DmubHaltHost *)ctx;
    (void)sym;
    (void)irql;
    h->trap_count++;
    h->last_trap_rc = rc;
}

static uint32_t dmub_host_rreg32(void *ctx, uint32_t off, uint32_t flags)
{
    DmubHaltHost *h = (DmubHaltHost *)ctx;
    (void)flags;
    h->mmio_reads++;
    if (off >= DMUB_TEST_BAR5_DWORDS) {
        return 0xFFFFFFFFu;
    }
    return h->bar5[off];
}

static void dmub_host_wreg32(void *ctx, uint32_t off, uint32_t val, uint32_t flags)
{
    DmubHaltHost *h = (DmubHaltHost *)ctx;
    (void)flags;
    h->mmio_writes++;
    if (off >= DMUB_TEST_BAR5_DWORDS) {
        return;
    }
    if (off == h->dmu_seg2_base + 0x0342u) {
        if (((val ^ h->bar5[off]) & ~0x00000100u) != 0u) {
            h->preserve_soft_reset_bits_ok = 0;
        }
    }
    if (off == h->dmu_seg2_base + 0x01F6u && h->sticky_dmcub_enable) {
        val |= NAGI_PHX_DMCUB_CNTL_ENABLE_MASK;
    }
    h->bar5[off] = val;
    /* Simulate responsive DAL firmware acknowledging STOP_FW GPINT immediately. */
    if (h->ack_stop_fw && off == h->dmu_seg2_base + 0x01F8u && (val & 0x00000001u) != 0u) {
        h->bar5[off] = val & ~0x00000001u;
        h->bar5[h->dmu_seg2_base + 0x01EAu] = 0x600DC0DEu; /* DMUB_GPINT__STOP_FW_RESPONSE */
        h->bar5[h->dmu_seg2_base + 0x01F6u] |= (1u << 19); /* DMCUB_PWAIT_MODE_STATUS */
    }
}

static void add_dmub_test_row(NagiPhxInventory *inv, uint16_t hw_id, uint32_t ver,
                              uint8_t base_count, const uint32_t *bases)
{
    NagiPhxIpRow *r = &inv->ip_rows[inv->ip_row_count++];
    uint8_t i;
    memset(r, 0, sizeof(*r));
    r->hw_id = hw_id;
    r->instance = 0u;
    r->harvest = (uint8_t)NAGI_PHX_HARVEST_PRESENT;
    r->version = ver;
    r->base_count = base_count;
    for (i = 0u; i < base_count && i < NAGI_PHX_MAX_BASES; i++) {
        r->bases[i] = bases[i];
    }
}

static void init_dmub_halt_inv(NagiPhxInventory *inv, uint32_t dmu_seg2_base)
{
    static const uint32_t k_gc_b[3]   = { 0x00001260u, 0x0000A000u, 0x0000C000u };
    static const uint32_t k_mm_b[3]   = { 0x00002400u, 0x00002800u, 0x00002C00u };
    static const uint32_t k_hdp_b[2]  = { 0x00000F20u, 0x00000F60u };
    static const uint32_t k_nbio_b[6] = { 0x00000000u, 0x00000014u, 0x00000D20u,
                                          0x00010400u, 0x00024180u, 0x04040000u };
    static const uint32_t k_sdma_b[3] = { 0x00004980u, 0x00005180u, 0x00005980u };
    static const uint32_t k_mp0_b[6]  = { 0x00016000u, 0x00DC0000u, 0x00E00000u,
                                          0x00E40000u, 0x00E80000u, 0x00EC0000u };
    static const uint32_t k_mp1_b[6]  = { 0x00016800u, 0x00F00000u, 0x00F40000u,
                                          0x00F80000u, 0x00FC0000u, 0x01000000u };
    static const uint32_t k_oss_b[2]  = { 0x000010A0u, 0x000010E0u };
    uint32_t dmu_b[5];

    dmu_b[0] = 0x00000012u;
    dmu_b[1] = 0x000000C0u;
    dmu_b[2] = dmu_seg2_base;
    dmu_b[3] = 0x00009000u;
    dmu_b[4] = 0x0002403Cu;

    memset(inv, 0, sizeof(*inv));
    inv->vendor_id = NAGI_PHX_PCI_VENDOR_AMD;
    inv->device_id = NAGI_PHX_PCI_DEVICE_PHOENIX;
    inv->subsys_vendor_id = NAGI_PHX_PCI_SUBSYS_VENDOR;
    inv->subsys_device_id = NAGI_PHX_PCI_SUBSYS_DEVICE;
    inv->revision_id = NAGI_PHX_PCI_REVISION_LEGION;
    add_dmub_test_row(inv, NAGI_PHX_HWID_GC,     NAGI_PHX_IP_VER(11, 0, 1), 3u, k_gc_b);
    add_dmub_test_row(inv, NAGI_PHX_HWID_MMHUB,  NAGI_PHX_IP_VER(3, 0, 1),  3u, k_mm_b);
    add_dmub_test_row(inv, NAGI_PHX_HWID_HDP,    NAGI_PHX_IP_VER(5, 2, 1),  2u, k_hdp_b);
    add_dmub_test_row(inv, NAGI_PHX_HWID_NBIF,   NAGI_PHX_IP_VER(7, 7, 0),  6u, k_nbio_b);
    add_dmub_test_row(inv, NAGI_PHX_HWID_OSSSYS, NAGI_PHX_IP_VER(6, 0, 1),  2u, k_oss_b);
    add_dmub_test_row(inv, NAGI_PHX_HWID_SDMA0,  NAGI_PHX_IP_VER(6, 0, 1),  3u, k_sdma_b);
    add_dmub_test_row(inv, NAGI_PHX_HWID_MP0,    NAGI_PHX_IP_VER(13, 0, 4), 6u, k_mp0_b);
    add_dmub_test_row(inv, NAGI_PHX_HWID_MP1,    NAGI_PHX_IP_VER(13, 0, 4), 6u, k_mp1_b);
    add_dmub_test_row(inv, NAGI_PHX_HWID_DMU,    NAGI_PHX_IP_VER(3, 1, 4),  5u, dmu_b);

    inv->bar0_fb_start = 0x100000000ULL;
    inv->bar0_fb_len = 0x10000000ULL;
    inv->bar2_doorbell_start = 0x110000000ULL;
    inv->bar2_doorbell_len = 0x00200000ULL;
    inv->bar5_mmio_start = 0x120000000ULL;
    inv->bar5_mmio_len = (uint64_t)DMUB_TEST_BAR5_DWORDS * 4ULL;
    inv->msi_count_state = NAGI_PHX_MSI_COUNT_VERIFIED;
    inv->msi_message_count = 1u;
    inv->is_apu = true;
    inv->has_dc_support = true;
    inv->vram_start = 0x0000008000000000ULL;
    inv->vram_size = 0x00000000C0000000ULL;
    inv->vram_base_offset = 0x00000003E0000000ULL;
    inv->gart_start = 0x0000008100000000ULL;
    inv->gart_size = 0x0000000020000000ULL;
    inv->rmmio_remap_offset = 0x4000ULL;
    inv->dummy_page_pa = 0x0000000234567000ULL;
    inv->mem_scratch_gpu_addr = inv->vram_start + 0x00200000ULL;
    inv->gart_pd_addr = 0x0000000800400000ULL;
    inv->vm_num_level = 3u;
    inv->vm_block_size = 9u;
    inv->vm_max_pfn = (1ULL << 36);
}

static void test_dmub_seg2_allowlist_and_halt(void)
{
    static const uint32_t k_rw[] = {
        0x0198u, 0x0199u, 0x01A2u,
        0x01A8u, 0x01A9u, 0x01AAu, 0x01ABu,
        0x01B0u, 0x01B1u, 0x01B2u, 0x01B3u,
        0x01BBu, 0x01BCu, 0x01BDu, 0x01BEu, 0x01BFu, 0x01C0u, 0x01C1u, 0x01C2u,
        0x01D4u, 0x01D5u, 0x01D6u, 0x01D7u, 0x01D8u, 0x01D9u,
        0x01DAu, 0x01DBu, 0x01DCu, 0x01DDu, 0x01DEu, 0x01DFu,
        0x01E3u, 0x01EAu, 0x01F1u, 0x01F2u,
        0x01F6u, 0x01F8u, 0x0200u, 0x0342u
    };
    static const uint32_t k_ro[] = {
        0x00CAu, 0x01E4u, 0x01F9u, 0x01CEu,
        0x01A5u, 0x01A6u, 0x01A7u,
        0x01ADu, 0x01AEu, 0x01AFu,
        0x01B5u, 0x01B6u, 0x01B7u, 0x01B8u, 0x01B9u, 0x01BAu
    };
    static const uint32_t k_deny_wr[] = {
        0x0000u, 0x00CAu, 0x017Au,
        0x017Fu, 0x0180u, 0x0181u, 0x0182u, 0x0183u, 0x0184u, 0x0185u,
        0x01A5u, 0x01A6u, 0x01A7u, 0x01ACu,
        0x01ADu, 0x01AEu, 0x01AFu, 0x01B4u,
        0x01B5u, 0x01B6u, 0x01B7u, 0x01B8u, 0x01B9u, 0x01BAu,
        0x01CEu, 0x01E4u, 0x01F7u, 0x01F9u,
        0x0475u, 0x0476u, 0x0477u, 0x2F15u, 0x2F19u, 0x2F1Bu
    };
    size_t i;
    int all_rw = 1, all_ro = 1, all_deny = 1;
    DmubHaltHost *host;
    NagiPhxInventory inv;
    NagiPhxHostOps ops;
    NagiPhxAdapter *a = NULL;
    NagiPhxDmubHaltInfo hi;
    int rc;

    for (i = 0u; i < sizeof(k_rw) / sizeof(k_rw[0]); i++) {
        if (!nagi_phx_dmub_seg2_reg_allowed(k_rw[i], false) ||
            !nagi_phx_dmub_seg2_reg_allowed(k_rw[i], true)) {
            all_rw = 0;
        }
    }
    for (i = 0u; i < sizeof(k_ro) / sizeof(k_ro[0]); i++) {
        if (!nagi_phx_dmub_seg2_reg_allowed(k_ro[i], false) ||
            nagi_phx_dmub_seg2_reg_allowed(k_ro[i], true)) {
            all_ro = 0;
        }
    }
    for (i = 0u; i < sizeof(k_deny_wr) / sizeof(k_deny_wr[0]); i++) {
        if (nagi_phx_dmub_seg2_reg_allowed(k_deny_wr[i], true)) {
            all_deny = 0;
        }
    }
    CHECK(all_rw && all_ro && all_deny, "DMUB_SEG2_EXACT_ALLOWLIST_RW_RO_DENY");

    host = (DmubHaltHost *)calloc(1u, sizeof(*host));
    CHECK(host != NULL, "DMUB_HALT_HOST_ALLOC");
    if (!host) {
        return;
    }

    /* 1. Happy path on custom DMU seg2 base (proves 0x34C0 -> DmuSeg2Dw translation),
     *    active foreign DMCUB (ENABLE=1, SCRATCH0=0x3, SCRATCH14=0xE2C0) cleanly halted
     *    while preserving non-bit-8 bits of MMHUBBUB_SOFT_RESET (0x0342). */
    host->dmu_seg2_base = DMUB_TEST_SEG2_ALT_BASE;
    host->ack_stop_fw = 1;
    host->preserve_soft_reset_bits_ok = 1;
    host->mono_ns = 1000000ULL;
    host->bar5[DMUB_TEST_SEG2_ALT_BASE + 0x00CAu] = (1u << 16); /* CC_DC_PIPE_DIS.DC_DMCUB_ENABLE */
    host->bar5[DMUB_TEST_SEG2_ALT_BASE + 0x01F6u] = 0x001900C6u; /* DMCUB_CNTL ENABLE=1 */
    host->bar5[DMUB_TEST_SEG2_ALT_BASE + 0x01E3u] = 0x00000003u; /* SCRATCH0 */
    host->bar5[DMUB_TEST_SEG2_ALT_BASE + 0x01F1u] = 0x0000E2C0u; /* SCRATCH14 */
    host->bar5[DMUB_TEST_SEG2_ALT_BASE + 0x0200u] = 0x00000000u; /* DMCUB_CNTL2 SOFT_RESET=0 */
    host->bar5[DMUB_TEST_SEG2_ALT_BASE + 0x0342u] = 0x00000005u; /* non-bit-8 bits set */

    init_dmub_halt_inv(&inv, DMUB_TEST_SEG2_ALT_BASE);
    memset(&ops, 0, sizeof(ops));
    ops.ctx = host;
    ops.alloc_zero = dmub_host_alloc;
    ops.free_mem = dmub_host_free;
    ops.rreg32 = dmub_host_rreg32;
    ops.wreg32 = dmub_host_wreg32;
    ops.current_irql = dmub_host_irql;
    ops.lock_acquire = dmub_host_lock_acq;
    ops.lock_release = dmub_host_lock_rel;
    ops.current_thread_id = dmub_host_tid;
    ops.stall_us = dmub_host_stall;
    ops.monotonic_ns = dmub_host_mono;
    ops.on_trap = dmub_host_trap;

    rc = nagi_phx_adapter_create(&inv, &ops, &a);
    CHECK(rc == NAGI_PHX_OK && a != NULL, "DMUB_HALT_ADAPTER_CREATE");
    CHECK(nagi_phx_dmub_is_ready(NULL) == 0, "DMUB_IS_READY_NULL_ZERO");
    if (a) {
        CHECK(nagi_phx_dmub_is_ready(a) == 0, "DMUB_IS_READY_BEFORE_BOOT_ZERO");
        rc = nagi_phx_dmub_halt_foreign(a, &hi);
        CHECK(rc == NAGI_PHX_OK &&
              nagi_phx_dmub_is_ready(a) == 0 &&
              hi.hw_supported == 1u &&
              hi.pre_cntl == 0x001900C6u &&
              hi.pre_scratch0 == 0x3u &&
              hi.pre_scratch14 == 0xE2C0u &&
              (hi.post_cntl & NAGI_PHX_DMCUB_CNTL_ENABLE_MASK) == 0u &&
              hi.post_scratch0 == 0u &&
              host->bar5[DMUB_TEST_SEG2_ALT_BASE + 0x0200u] == 1u &&
              host->bar5[DMUB_TEST_SEG2_ALT_BASE + 0x0342u] == 0x00000105u &&
              host->preserve_soft_reset_bits_ok == 1 &&
              host->trap_count == 0u,
              "DMUB_HALT_FOREIGN_SUCCESS_AND_SEG2_TRANSLATED");

        /* 2. Negative: sticky DMCUB_ENABLE stays 1 -> hard fail closed! */
        host->sticky_dmcub_enable = 1;
        host->bar5[DMUB_TEST_SEG2_ALT_BASE + 0x01F6u] = 0x001900C6u;
        host->bar5[DMUB_TEST_SEG2_ALT_BASE + 0x0200u] = 0u;
        rc = nagi_phx_dmub_halt_foreign(a, &hi);
        CHECK(rc < 0 && (hi.post_cntl & NAGI_PHX_DMCUB_CNTL_ENABLE_MASK) != 0u,
              "DMUB_HALT_FOREIGN_STICKY_ENABLE_FAILS_CLOSED");

        /* 3. Negative: hw_access_lost (D3) -> refuses with zero MMIO! */
        host->sticky_dmcub_enable = 0;
        {
            uint32_t r0 = host->mmio_reads;
            uint32_t w0 = host->mmio_writes;
            CHECK(nagi_phx_gfx_set_power_state(a, NAGI_PHX_GFX_POWER_D3) == NAGI_PHX_OK,
                  "DMUB_HALT_SET_D3");
            rc = nagi_phx_dmub_halt_foreign(a, &hi);
            CHECK(rc == NAGI_PHX_ERR_NOT_READY &&
                  host->mmio_reads == r0 && host->mmio_writes == w0,
                  "DMUB_HALT_FOREIGN_D3_FAILS_CLOSED_ZERO_MMIO");
        }
        nagi_phx_adapter_destroy(a);
    }
    free(host);
}

int main(int argc, char **argv)
{
    const char *opt_fw_path = NULL;

    if (argc > 1 && argv[1] && argv[1][0] != '\0') {
        opt_fw_path = argv[1];
    } else {
        opt_fw_path = getenv("NAGI_PHX_DMCUB_BIN");
    }

    printf("=== Phoenix M6b Pillar 1 DMUB + DML314 Host Test Suite ===\n");
    test_dmub_window(opt_fw_path);
    test_dmub_state_classifier();
    test_dmub_vbios_encoders();
    test_dml314_modes_and_isolation();
    test_dmub_seg2_allowlist_and_halt();
    printf("M6_DMUB_DML_SUMMARY: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
