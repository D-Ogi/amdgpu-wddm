/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Deterministic mock-DPCD host unit tests for the DP 1.4 -> HDMI 2.1 PCON AUX protocol
// state machine (driver/shim/bc250_dp_pcon.c).
#include <stdio.h>
#include <string.h>
#include "../../shim/bc250_dp_pcon.h"
#include "../../shim/dpcd_constants.inc"

static unsigned g_checks, g_failures;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failures; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

typedef struct MOCK_PCON {
    uint8_t Dpcd[0x3100];
    uint64_t NowUs;
    int Alive;
    int FailReadAddr;
    int FailWriteAddr;
    int CancelOnReadFail;
    unsigned ReadyAfterPolls;
    unsigned ActiveAfterPolls;
    unsigned ReadyPolls;
    unsigned ActivePolls;
    unsigned CancelAfterPolls;
    uint8_t TrainedPostValue;
    int SimulateUpstreamBugPreload; // pre-fill 0x305A with stale rate/concurrent bits
    unsigned WriteLogCount;
    uint32_t WriteLogAddr[32];
    uint8_t  WriteLogVal[32];
} MOCK_PCON;

static int mockCurrent(void *ctx) { return ((MOCK_PCON*)ctx)->Alive; }
static uint64_t mockNow(void *ctx) { return ((MOCK_PCON*)ctx)->NowUs; }
static void mockDelay(void *ctx, uint32_t us) { ((MOCK_PCON*)ctx)->NowUs += us; }

static int mockRead(void *ctx, uint32_t addr, uint8_t *data, uint32_t len)
{
    MOCK_PCON *m = (MOCK_PCON*)ctx;
    uint32_t i;
    if ((int)addr == m->FailReadAddr) {
        if (m->CancelOnReadFail) m->Alive = 0;
        return -1;
    }
    if (addr + len > sizeof(m->Dpcd)) return -1;
    if (addr == DP_PCON_HDMI_TX_LINK_STATUS && len == 1u) {
        if ((m->Dpcd[DP_PCON_HDMI_LINK_CONFIG_1] & DP_PCON_ENABLE_LINK_FRL_MODE) &&
            !(m->Dpcd[DP_PCON_HDMI_LINK_CONFIG_1] & DP_PCON_ENABLE_HDMI_LINK)) {
            m->ReadyPolls++;
            if (m->CancelAfterPolls && m->ReadyPolls >= m->CancelAfterPolls) m->Alive = 0;
            if (m->ReadyAfterPolls && m->ReadyPolls >= m->ReadyAfterPolls)
                m->Dpcd[DP_PCON_HDMI_TX_LINK_STATUS] |= DP_PCON_FRL_READY;
        } else if (m->Dpcd[DP_PCON_HDMI_LINK_CONFIG_1] & DP_PCON_ENABLE_HDMI_LINK) {
            m->ActivePolls++;
            if (m->CancelAfterPolls && m->ActivePolls >= m->CancelAfterPolls) m->Alive = 0;
            if (m->ActiveAfterPolls && m->ActivePolls >= m->ActiveAfterPolls) {
                m->Dpcd[DP_PCON_HDMI_TX_LINK_STATUS] |= DP_PCON_HDMI_TX_LINK_ACTIVE;
                m->Dpcd[DP_PCON_HDMI_POST_FRL_STATUS] = m->TrainedPostValue;
            }
        } else if (m->Dpcd[BC250_DP_PCON_REGULATED_AUTO_DPCD] & BC250_DP_PCON_REGULATED_AUTO_SUPPORTED) {
            m->ActivePolls++;
            if (m->ActiveAfterPolls && m->ActivePolls >= m->ActiveAfterPolls) {
                m->Dpcd[BC250_DP_PCON_REGULATED_AUTO_DPCD] &= (uint8_t)(0xFFu ^ BC250_DP_PCON_FRL_LT_IN_PROGRESS);
                m->Dpcd[DP_PCON_HDMI_TX_LINK_STATUS] |= (DP_PCON_FRL_READY | DP_PCON_HDMI_TX_LINK_ACTIVE);
                m->Dpcd[DP_PCON_HDMI_POST_FRL_STATUS] = m->TrainedPostValue;
            }
        }
    }
    for (i = 0; i < len; ++i) data[i] = m->Dpcd[addr + i];
    return 0;
}

static int mockWrite(void *ctx, uint32_t addr, const uint8_t *data, uint32_t len)
{
    MOCK_PCON *m = (MOCK_PCON*)ctx;
    uint32_t i;
    if ((int)addr == m->FailWriteAddr) return -1;
    if (addr + len > sizeof(m->Dpcd)) return -1;
    for (i = 0; i < len; ++i) {
        m->Dpcd[addr + i] = data[i];
        if (m->WriteLogCount < 32u) {
            m->WriteLogAddr[m->WriteLogCount] = addr + i;
            m->WriteLogVal[m->WriteLogCount] = data[i];
            m->WriteLogCount++;
        }
    }
    if (addr == DP_PCON_HDMI_LINK_CONFIG_1 && len == 1u) {
        if (m->SimulateUpstreamBugPreload &&
            data[0] == (DP_PCON_ENABLE_SOURCE_CTL_MODE | DP_PCON_ENABLE_LINK_FRL_MODE)) {
            // Simulate PCON hardware leaving old max rate 6 (48G) & concurrent bit set before RMW.
            m->Dpcd[DP_PCON_HDMI_LINK_CONFIG_1] |= (DP_PCON_ENABLE_MAX_BW_48GBPS | DP_PCON_ENABLE_CONCURRENT_LINK);
        }
        if ((data[0] & (DP_PCON_ENABLE_SOURCE_CTL_MODE | DP_PCON_ENABLE_LINK_FRL_MODE | DP_PCON_ENABLE_HDMI_LINK)) ==
            (DP_PCON_ENABLE_SOURCE_CTL_MODE | DP_PCON_ENABLE_HDMI_LINK)) {
            // Source switched to TMDS mode.
            m->Dpcd[DP_PCON_HDMI_POST_FRL_STATUS] = DP_PCON_HDMI_MODE_TMDS;
        }
    }
    return 0;
}

static void initMock(MOCK_PCON *m, BC250_DP_PCON_IO *io)
{
    memset(m, 0, sizeof(*m));
    m->Alive = 1;
    m->FailReadAddr = -1;
    m->FailWriteAddr = -1;
    io->Context = m;
    io->Current = mockCurrent;
    io->Read = mockRead;
    io->Write = mockWrite;
    io->NowUs = mockNow;
    io->DelayUs = mockDelay;
}

int main(void)
{
    MOCK_PCON m;
    BC250_DP_PCON_IO io;
    BC250_PCON_PLAN plan;
    BC250_DP_PCON_RESULT res;
    unsigned trained = 0;

    // 1. Source-controlled sequential FRL happy path + RMW clears stale rate & concurrent bits.
    initMock(&m, &io);
    m.ReadyAfterPolls = 3u;
    m.ActiveAfterPolls = 4u;
    m.TrainedPostValue = (uint8_t)(DP_PCON_HDMI_MODE_FRL | DP_PCON_FRL_TRAINED_BW_32GBPS);
    m.SimulateUpstreamBugPreload = 1;
    memset(&plan, 0, sizeof(plan));
    plan.Mode = BC250_PCON_MODE_FRL;
    plan.SourceCtl = 1u;
    plan.MinFrlGbps = 24u;
    plan.MaxFrlGbps = 32u;
    CHECK(Bc250DpPconNegotiate(&io, &plan, &res) == BC250_DP_PCON_OK);
    CHECK(res.LinkMode == 1u && res.TrainedFrlGbps == 32u && !res.AlreadyTrained && res.TouchedConfig);
    CHECK(m.WriteLogCount == 4u);
    CHECK(m.WriteLogAddr[0] == DP_PCON_HDMI_LINK_CONFIG_1 && m.WriteLogVal[0] == 0x28u);
    // RMW cleared stale 48G (6) + CONCURRENT (0x10) and wrote 32G (4) + SEQUENTIAL (0).
    CHECK(m.WriteLogAddr[1] == DP_PCON_HDMI_LINK_CONFIG_1 &&
          (m.WriteLogVal[1] & DP_PCON_ENABLE_MAX_FRL_BW) == DP_PCON_ENABLE_MAX_BW_32GBPS &&
          (m.WriteLogVal[1] & DP_PCON_ENABLE_CONCURRENT_LINK) == 0u);
    CHECK(m.WriteLogAddr[2] == DP_PCON_HDMI_LINK_CONFIG_2 &&
          m.WriteLogVal[2] == (DP_PCON_FRL_BW_MASK_24GBPS | DP_PCON_FRL_BW_MASK_32GBPS));
    CHECK(m.WriteLogAddr[3] == DP_PCON_HDMI_LINK_CONFIG_1 &&
          (m.WriteLogVal[3] & DP_PCON_ENABLE_HDMI_LINK) != 0u);

    // 2. Already-trained fast path makes zero writes to 0x305A/0x305B.
    initMock(&m, &io);
    m.Dpcd[DP_PCON_HDMI_TX_LINK_STATUS] = DP_PCON_HDMI_TX_LINK_ACTIVE;
    m.Dpcd[DP_PCON_HDMI_POST_FRL_STATUS] = (uint8_t)(DP_PCON_HDMI_MODE_FRL | DP_PCON_FRL_TRAINED_BW_24GBPS);
    CHECK(Bc250DpPconNegotiate(&io, &plan, &res) == BC250_DP_PCON_OK);
    CHECK(res.AlreadyTrained == 1u && res.TrainedFrlGbps == 24u && res.Writes == 0u && !res.TouchedConfig);

    // 3. FRL_READY 250 ms timeout: reads lane errors 0x3037..0x303A and resets 0x305A = 0x00.
    initMock(&m, &io);
    m.Dpcd[DP_PCON_HDMI_ERROR_STATUS_LN0] = 0x02u;
    m.Dpcd[DP_PCON_HDMI_ERROR_STATUS_LN1] = 0x04u;
    CHECK(Bc250DpPconNegotiate(&io, &plan, &res) == BC250_DP_PCON_READY_TIMEOUT);
    CHECK(res.WaitUs >= BC250_PCON_FRL_READY_TIMEOUT_US);
    CHECK(res.LaneErrors[0] == 2u && res.LaneErrors[1] == 4u);
    CHECK(m.Dpcd[DP_PCON_HDMI_LINK_CONFIG_1] == 0x00u);

    // 4. ACTIVE 500 ms timeout with TmdsFallbackAllowed=1 switches cleanly to TMDS.
    initMock(&m, &io);
    m.ReadyAfterPolls = 1u;
    m.ActiveAfterPolls = 0u; // never active
    plan.TmdsFallbackAllowed = 1u;
    CHECK(Bc250DpPconNegotiate(&io, &plan, &res) == BC250_DP_PCON_TMDS_FALLBACK);
    CHECK(res.LinkMode == 0u && res.TrainedFrlGbps == 0u);
    CHECK(res.WaitUs >= BC250_PCON_FRL_ACTIVE_TIMEOUT_US);
    plan.TmdsFallbackAllowed = 0u;

    // 5. Insufficient trained FRL rate (asked 24..32G, got 18G) -> rejected and 0x305A reset to 0x00.
    initMock(&m, &io);
    m.ReadyAfterPolls = 1u;
    m.ActiveAfterPolls = 1u;
    m.TrainedPostValue = (uint8_t)(DP_PCON_HDMI_MODE_FRL | DP_PCON_FRL_TRAINED_BW_18GBPS);
    CHECK(Bc250DpPconNegotiate(&io, &plan, &res) == BC250_DP_PCON_FRL_INSUFFICIENT);
    CHECK(res.TrainedFrlGbps == 18u);
    CHECK(m.Dpcd[DP_PCON_HDMI_LINK_CONFIG_1] == 0x00u);

    // 6. Pure autonomous PCON (SourceCtl=0) with AMD FRL_MODE-bit quirk: zero writes!
    initMock(&m, &io);
    m.Dpcd[DP_PCON_HDMI_TX_LINK_STATUS] = DP_PCON_HDMI_TX_LINK_ACTIVE;
    m.Dpcd[DP_PCON_HDMI_POST_FRL_STATUS] = DP_PCON_FRL_TRAINED_BW_40GBPS; // bit 0 cleared quirk!
    plan.SourceCtl = 0u;
    plan.MaxFrlGbps = 40u;
    CHECK(Bc250DpPconNegotiate(&io, &plan, &res) == BC250_DP_PCON_OK);
    CHECK(res.Writes == 0u && res.TrainedFrlGbps == 40u && res.AlreadyTrained == 1u);

    // 7. Regulated autonomous PCON (0x303C[7]=1): polls until LT_IN_PROGRESS clears & FRL_LT_FINISHED sets.
    initMock(&m, &io);
    m.Dpcd[BC250_DP_PCON_REGULATED_AUTO_DPCD] = (uint8_t)(BC250_DP_PCON_REGULATED_AUTO_SUPPORTED | BC250_DP_PCON_FRL_LT_IN_PROGRESS);
    m.ActiveAfterPolls = 3u;
    m.TrainedPostValue = (uint8_t)(BC250_DP_PCON_FRL_LT_FINISHED | DP_PCON_HDMI_MODE_FRL | DP_PCON_FRL_TRAINED_BW_32GBPS);
    CHECK(Bc250DpPconNegotiate(&io, &plan, &res) == BC250_DP_PCON_OK);
    CHECK(res.RegulatedAutonomous == 1u && res.TrainedFrlGbps == 32u && res.Writes == 0u);

    // 8. Mid-poll cancellation aborts immediately without writing 0x305A reset to unplugged sink.
    initMock(&m, &io);
    plan.SourceCtl = 1u;
    m.CancelAfterPolls = 2u;
    CHECK(Bc250DpPconNegotiate(&io, &plan, &res) == BC250_DP_PCON_CANCELLED);
    CHECK(m.WriteLogCount == 1u); // only initial prepare before unplug

    // 9. Color conversion (0x3051[0], 0x3052[6:4]) preserves DSC bits (0x3052[3:1]) & resets cleanly.
    initMock(&m, &io);
    m.Dpcd[DP_PROTOCOL_CONVERTER_CONTROL_1] = 0x0Au; // unrelated bits
    m.Dpcd[DP_PROTOCOL_CONVERTER_CONTROL_2] = 0x05u; // unrelated bits (0x01, 0x04)
    CHECK(Bc250DpPconSetColorConv(&io, BC250_PCON_COLOR_CONV_BT2020_420) == BC250_DP_PCON_OK);
    CHECK(m.Dpcd[DP_PROTOCOL_CONVERTER_CONTROL_1] == 0x0Bu);
    CHECK(m.Dpcd[DP_PROTOCOL_CONVERTER_CONTROL_2] == (uint8_t)(0x05u | DP_CONVERSION_BT2020_RGB_YCBCR_ENABLE));
    CHECK((m.Dpcd[DP_PROTOCOL_CONVERTER_CONTROL_2] & 0x0Eu) == 0x04u); // DSC bits untouched

    m.Dpcd[DP_PCON_HDMI_LINK_CONFIG_1] = 0xACu;
    m.WriteLogCount = 0u;
    CHECK(Bc250DpPconReset(&io, 1, 1) == BC250_DP_PCON_OK);
    CHECK(m.Dpcd[DP_PCON_HDMI_LINK_CONFIG_1] == 0x00u);
    CHECK(m.Dpcd[DP_PROTOCOL_CONVERTER_CONTROL_1] == 0x0Au);
    CHECK(m.Dpcd[DP_PROTOCOL_CONVERTER_CONTROL_2] == 0x05u);
    // Disabling conversion must clear 0x3051[0] BEFORE clearing matrix bits in 0x3052.
    CHECK(m.WriteLogCount == 3u && m.WriteLogAddr[0] == DP_PROTOCOL_CONVERTER_CONTROL_1 &&
          m.WriteLogAddr[1] == DP_PROTOCOL_CONVERTER_CONTROL_2 &&
          m.WriteLogAddr[2] == DP_PCON_HDMI_LINK_CONFIG_1);

    // 10. Short-HPD active check
    initMock(&m, &io);
    m.Dpcd[DP_PCON_HDMI_TX_LINK_STATUS] = DP_PCON_HDMI_TX_LINK_ACTIVE;
    m.Dpcd[DP_PCON_HDMI_POST_FRL_STATUS] = (uint8_t)(DP_PCON_HDMI_MODE_FRL | DP_PCON_FRL_TRAINED_BW_24GBPS);
    CHECK(Bc250DpPconCheckActive(&io, 24u, &trained) == BC250_DP_PCON_OK && trained == 24u);
    CHECK(Bc250DpPconCheckActive(&io, 32u, &trained) == BC250_DP_PCON_FRL_INSUFFICIENT && trained == 24u);
    m.Dpcd[DP_PCON_HDMI_TX_LINK_STATUS] = 0u;
    CHECK(Bc250DpPconCheckActive(&io, 24u, &trained) == BC250_DP_PCON_ACTIVE_TIMEOUT);

    // 11. Mid-transfer cancellation (Alive drops during failing read) returns CANCELLED, not IO_ERROR.
    initMock(&m, &io);
    plan.SourceCtl = 1u;
    m.FailReadAddr = DP_PCON_HDMI_TX_LINK_STATUS;
    m.CancelOnReadFail = 1;
    CHECK(Bc250DpPconNegotiate(&io, &plan, &res) == BC250_DP_PCON_CANCELLED);

    // 12. Regulated autonomous PCON finished LT in TMDS (trained == 0) returns FRL_INSUFFICIENT immediately (WaitUs == 0).
    initMock(&m, &io);
    plan.SourceCtl = 0u;
    m.Dpcd[BC250_DP_PCON_REGULATED_AUTO_DPCD] = BC250_DP_PCON_REGULATED_AUTO_SUPPORTED;
    m.Dpcd[DP_PCON_HDMI_TX_LINK_STATUS] = (uint8_t)(DP_PCON_FRL_READY | DP_PCON_HDMI_TX_LINK_ACTIVE);
    m.Dpcd[DP_PCON_HDMI_POST_FRL_STATUS] = BC250_DP_PCON_FRL_LT_FINISHED; // mode=TMDS, trained=0
    CHECK(Bc250DpPconNegotiate(&io, &plan, &res) == BC250_DP_PCON_FRL_INSUFFICIENT && res.WaitUs == 0ull);

    printf("dp_pcon_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
