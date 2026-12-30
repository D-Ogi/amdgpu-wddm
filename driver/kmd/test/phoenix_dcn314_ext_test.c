/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test for phoenix_dcn314_ext.h: passive seg2 snapshot, Linux offset +
 * BASE_IDX == 2 + mask _Static_asserts, 0xFFFFFFFF rejection, TOCTOU PG guard. */
#include <stdio.h>
#include <string.h>
#include "phoenix_dcn314_ext.h"

#ifdef PHX_CHECK_LINUX_HEADERS
#include "dcn/dcn_3_1_4_offset.h"
#include "dcn/dcn_3_1_4_sh_mask.h"
#define CHECK_SEG2_REG(ours, regname) _Static_assert((ours) == reg##regname && reg##regname##_BASE_IDX == 2, #regname)
CHECK_SEG2_REG(PHX_EXT_REG_DOMAIN0_PG_STATUS + 0u * PHX_EXT_REG_DOMAIN_STRIDE, DOMAIN0_PG_STATUS);
CHECK_SEG2_REG(PHX_EXT_REG_DOMAIN0_PG_STATUS + 1u * PHX_EXT_REG_DOMAIN_STRIDE, DOMAIN1_PG_STATUS);
CHECK_SEG2_REG(PHX_EXT_REG_DOMAIN0_PG_STATUS + 2u * PHX_EXT_REG_DOMAIN_STRIDE, DOMAIN2_PG_STATUS);
CHECK_SEG2_REG(PHX_EXT_REG_DOMAIN0_PG_STATUS + 3u * PHX_EXT_REG_DOMAIN_STRIDE, DOMAIN3_PG_STATUS);
CHECK_SEG2_REG(PHX_EXT_REG_DMCUB_CW4_BASE,        DMCUB_REGION3_CW4_BASE_ADDRESS);
CHECK_SEG2_REG(PHX_EXT_REG_DMCUB_CW4_TOP,         DMCUB_REGION3_CW4_TOP_ADDRESS);
CHECK_SEG2_REG(PHX_EXT_REG_DMCUB_CW4_OFFSET,      DMCUB_REGION3_CW4_OFFSET);
CHECK_SEG2_REG(PHX_EXT_REG_DMCUB_CW4_OFFSET_HIGH, DMCUB_REGION3_CW4_OFFSET_HIGH);
CHECK_SEG2_REG(PHX_EXT_REG_DMCUB_INBOX1_BASE,     DMCUB_INBOX1_BASE_ADDRESS);
CHECK_SEG2_REG(PHX_EXT_REG_DMCUB_INBOX1_SIZE,     DMCUB_INBOX1_SIZE);
CHECK_SEG2_REG(PHX_EXT_REG_DMCUB_INBOX1_WPTR,     DMCUB_INBOX1_WPTR);
CHECK_SEG2_REG(PHX_EXT_REG_DMCUB_INBOX1_RPTR,     DMCUB_INBOX1_RPTR);
CHECK_SEG2_REG(BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL, DCHUBBUB_COMPBUF_CTRL);
CHECK_SEG2_REG(BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL + 0u, DCHUBBUB_DET0_CTRL);
CHECK_SEG2_REG(BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL + 1u, DCHUBBUB_DET1_CTRL);
CHECK_SEG2_REG(BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL + 2u, DCHUBBUB_DET2_CTRL);
CHECK_SEG2_REG(BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL + 3u, DCHUBBUB_DET3_CTRL);
CHECK_SEG2_REG(BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + 0u * BC250_PHX_DCN314_HUBP_STRIDE, HUBP0_DCHUBP_CNTL);
CHECK_SEG2_REG(BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + 1u * BC250_PHX_DCN314_HUBP_STRIDE, HUBP1_DCHUBP_CNTL);
CHECK_SEG2_REG(BC250_PHX_DCN314_OTG0_CONTROL + 0u * BC250_PHX_DCN314_OTG_STRIDE, OTG0_OTG_CONTROL);
CHECK_SEG2_REG(BC250_PHX_DCN314_OTG0_CONTROL + 1u * BC250_PHX_DCN314_OTG_STRIDE, OTG1_OTG_CONTROL);
CHECK_SEG2_REG(BC250_PHX_DCN314_OTG0_CONTROL + 2u * BC250_PHX_DCN314_OTG_STRIDE, OTG2_OTG_CONTROL);
CHECK_SEG2_REG(BC250_PHX_DCN314_OTG0_CONTROL + 3u * BC250_PHX_DCN314_OTG_STRIDE, OTG3_OTG_CONTROL);
CHECK_SEG2_REG(PHX_EXT_REG_HPD0_INT_STATUS + 0u * PHX_EXT_REG_HPD_STRIDE, HPD0_DC_HPD_INT_STATUS);
CHECK_SEG2_REG(PHX_EXT_REG_HPD0_INT_STATUS + 1u * PHX_EXT_REG_HPD_STRIDE, HPD1_DC_HPD_INT_STATUS);
CHECK_SEG2_REG(PHX_EXT_REG_HPD0_INT_STATUS + 2u * PHX_EXT_REG_HPD_STRIDE, HPD2_DC_HPD_INT_STATUS);
CHECK_SEG2_REG(PHX_EXT_REG_HPD0_INT_STATUS + 3u * PHX_EXT_REG_HPD_STRIDE, HPD3_DC_HPD_INT_STATUS);
CHECK_SEG2_REG(PHX_EXT_REG_HPD0_INT_STATUS + 4u * PHX_EXT_REG_HPD_STRIDE, HPD4_DC_HPD_INT_STATUS);
CHECK_SEG2_REG(PHX_EXT_REG_HPD0_CONTROL + 0u * PHX_EXT_REG_HPD_STRIDE, HPD0_DC_HPD_CONTROL);
CHECK_SEG2_REG(PHX_EXT_REG_HPD0_CONTROL + 1u * PHX_EXT_REG_HPD_STRIDE, HPD1_DC_HPD_CONTROL);
CHECK_SEG2_REG(PHX_EXT_REG_HPD0_CONTROL + 2u * PHX_EXT_REG_HPD_STRIDE, HPD2_DC_HPD_CONTROL);
CHECK_SEG2_REG(PHX_EXT_REG_HPD0_CONTROL + 3u * PHX_EXT_REG_HPD_STRIDE, HPD3_DC_HPD_CONTROL);
CHECK_SEG2_REG(PHX_EXT_REG_HPD0_CONTROL + 4u * PHX_EXT_REG_HPD_STRIDE, HPD4_DC_HPD_CONTROL);
CHECK_SEG2_REG(PHX_EXT_REG_DIG0_BE_EN_CNTL + 0u * PHX_EXT_REG_DIG_STRIDE, DIG0_DIG_BE_EN_CNTL);
CHECK_SEG2_REG(PHX_EXT_REG_DIG0_BE_EN_CNTL + 1u * PHX_EXT_REG_DIG_STRIDE, DIG1_DIG_BE_EN_CNTL);
CHECK_SEG2_REG(PHX_EXT_REG_DIG0_BE_EN_CNTL + 2u * PHX_EXT_REG_DIG_STRIDE, DIG2_DIG_BE_EN_CNTL);
CHECK_SEG2_REG(PHX_EXT_REG_DIG0_BE_EN_CNTL + 3u * PHX_EXT_REG_DIG_STRIDE, DIG3_DIG_BE_EN_CNTL);
CHECK_SEG2_REG(PHX_EXT_REG_DIG0_BE_EN_CNTL + 4u * PHX_EXT_REG_DIG_STRIDE, DIG4_DIG_BE_EN_CNTL);
_Static_assert(PHX_EXT_DOMAIN_DESIRED_PWR_MASK == (uint32_t)DOMAIN0_PG_STATUS__DOMAIN_DESIRED_PWR_STATE_MASK, "DESIRED_PWR");
_Static_assert(PHX_EXT_DOMAIN_PGFSM_PWR_MASK == (uint32_t)DOMAIN0_PG_STATUS__DOMAIN_PGFSM_PWR_STATUS_MASK, "PGFSM_PWR");
_Static_assert(PHX_EXT_COMPBUF_SIZE_CUR_SHIFT == DCHUBBUB_COMPBUF_CTRL__COMPBUF_SIZE_CURRENT__SHIFT, "COMPBUF_SHIFT");
_Static_assert(PHX_EXT_COMPBUF_SIZE_CUR_MASK == (uint32_t)DCHUBBUB_COMPBUF_CTRL__COMPBUF_SIZE_CURRENT_MASK, "COMPBUF_MASK");
_Static_assert(PHX_EXT_DET_SIZE_CUR_SHIFT == DCHUBBUB_DET0_CTRL__DET0_SIZE_CURRENT__SHIFT, "DET_SHIFT");
_Static_assert(PHX_EXT_DET_SIZE_CUR_MASK == (uint32_t)DCHUBBUB_DET0_CTRL__DET0_SIZE_CURRENT_MASK, "DET_MASK");
_Static_assert(BC250_PHX_DCN314_DCHUBP_CNTL_UNBOUNDED_REQ_MODE == (uint32_t)HUBP0_DCHUBP_CNTL__HUBP_UNBOUNDED_REQ_MODE_MASK, "UNBOUNDED");
_Static_assert(PHX_EXT_HPD_SENSE_MASK == (uint32_t)HPD0_DC_HPD_INT_STATUS__DC_HPD_SENSE_MASK, "HPD_SENSE");
_Static_assert(PHX_EXT_HPD_SENSE_DELAYED_MASK == (uint32_t)HPD0_DC_HPD_INT_STATUS__DC_HPD_SENSE_DELAYED_MASK, "HPD_DELAYED");
_Static_assert(PHX_EXT_HPD_RX_IRQ_MASK == (uint32_t)HPD0_DC_HPD_INT_STATUS__DC_HPD_RX_INT_STATUS_MASK, "HPD_RX_IRQ");
_Static_assert(PHX_EXT_HPD_EN_MASK == (uint32_t)HPD0_DC_HPD_CONTROL__DC_HPD_EN_MASK, "HPD_EN");
#endif

static unsigned g_checks = 0u, g_failures = 0u;
#define CHECK(expr) do { g_checks++; if (!(expr)) { g_failures++; printf("FAIL line %u: %s\n", (unsigned)__LINE__, #expr); } } while (0)

typedef struct { uint32_t RegOff, Val; } FAKE_REG_ENTRY;
typedef struct {
    FAKE_REG_ENTRY Regs[64];
    unsigned Count, ReadCount;
    uint32_t ReadLog[128], FlipAfterReg, FlipTargetReg, FlipNewVal;
    int FlipActive;
} FAKE_SEG2;

static void fake_set(FAKE_SEG2 *f, uint32_t regOff, uint32_t val)
{
    unsigned i;
    for (i = 0u; i < f->Count; i++) if (f->Regs[i].RegOff == regOff) { f->Regs[i].Val = val; return; }
    if (f->Count < 64u) { f->Regs[f->Count].RegOff = regOff; f->Regs[f->Count++].Val = val; }
}

static int fake_was_read(const FAKE_SEG2 *f, uint32_t regOff)
{
    unsigned i;
    for (i = 0u; i < f->ReadCount; i++) if (f->ReadLog[i] == regOff) return 1;
    return 0;
}

static int fake_find_subseq3(const FAKE_SEG2 *f, uint32_t a, uint32_t b, uint32_t c)
{
    unsigned i;
    for (i = 0u; i + 2u < f->ReadCount; i++)
        if (f->ReadLog[i] == a && f->ReadLog[i + 1u] == b && f->ReadLog[i + 2u] == c) return 1;
    return 0;
}

static int fake_read_seg2(void *ctx, uint32_t regOff, uint32_t *outVal)
{
    FAKE_SEG2 *f = (FAKE_SEG2 *)ctx;
    unsigned i;
    if (f->ReadCount < 128u) f->ReadLog[f->ReadCount++] = regOff;
    *outVal = 0u;
    for (i = 0u; i < f->Count; i++) if (f->Regs[i].RegOff == regOff) { *outVal = f->Regs[i].Val; break; }
    if (f->FlipActive && regOff == f->FlipAfterReg) { fake_set(f, f->FlipTargetReg, f->FlipNewVal); f->FlipActive = 0; }
    return 1;
}

static void populate_baseline_regs(FAKE_SEG2 *f)
{
    static const FAKE_REG_ENTRY kBase[] = {
        { PHX_EXT_REG_DOMAIN0_PG_STATUS + 0u * PHX_EXT_REG_DOMAIN_STRIDE, 0x00000000u },
        { PHX_EXT_REG_DOMAIN0_PG_STATUS + 1u * PHX_EXT_REG_DOMAIN_STRIDE, 0x80000000u },
        { PHX_EXT_REG_DOMAIN0_PG_STATUS + 2u * PHX_EXT_REG_DOMAIN_STRIDE, 0x80000000u },
        { PHX_EXT_REG_DOMAIN0_PG_STATUS + 3u * PHX_EXT_REG_DOMAIN_STRIDE, 0xC0000000u },
        { PHX_EXT_REG_HPD0_INT_STATUS + 0u * PHX_EXT_REG_HPD_STRIDE, PHX_EXT_HPD_SENSE_MASK | PHX_EXT_HPD_SENSE_DELAYED_MASK },
        { PHX_EXT_REG_HPD0_INT_STATUS + 1u * PHX_EXT_REG_HPD_STRIDE, PHX_EXT_HPD_SENSE_MASK | PHX_EXT_HPD_SENSE_DELAYED_MASK },
        { PHX_EXT_REG_HPD0_INT_STATUS + 3u * PHX_EXT_REG_HPD_STRIDE, PHX_EXT_HPD_RX_IRQ_MASK },
        { BC250_PHX_DCN314_OTG0_CONTROL, 0x1u }, { BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL, 0x00000202u },
        { BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL, 0x00000303u },
        { PHX_EXT_REG_DMCUB_INBOX1_BASE, 0x00A00000u }, { PHX_EXT_REG_DMCUB_INBOX1_SIZE, 0x00001000u },
        { PHX_EXT_REG_DMCUB_INBOX1_WPTR, 0x00000040u }, { PHX_EXT_REG_DMCUB_INBOX1_RPTR, 0x00000040u },
        { PHX_EXT_REG_DMCUB_CW4_BASE, 0x00A00000u },    { PHX_EXT_REG_DMCUB_CW4_TOP, 0x00A0FFFFu },
        { PHX_EXT_REG_DMCUB_CW4_OFFSET, 0x01000000u },  { PHX_EXT_REG_DMCUB_CW4_OFFSET_HIGH, 0x00000080u },
        { BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL, BC250_PHX_DCN314_DCHUBP_CNTL_UNBOUNDED_REQ_MODE | 0x100u },
        { BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + BC250_PHX_DCN314_HUBP_STRIDE, 0x12345678u }
    };
    unsigned i;
    memset(f, 0, sizeof(*f));
    for (i = 0u; i < PHX_DDC_ENGINES; i++) {
        fake_set(f, PHX_EXT_REG_HPD0_CONTROL + i * PHX_EXT_REG_HPD_STRIDE, PHX_EXT_HPD_EN_MASK);
        fake_set(f, PHX_EXT_REG_DIG0_BE_EN_CNTL + i * PHX_EXT_REG_DIG_STRIDE, 0x100u + i);
    }
    for (i = 0u; i < (unsigned)(sizeof(kBase) / sizeof(kBase[0])); i++) fake_set(f, kBase[i].RegOff, kBase[i].Val);
}

static PHX_PORTS make_five_phx_ports(void)
{
    static const PHX_PIN kHpd[5] = { {0x5db5u,1,0,0}, {0x5db5u,2,8,8}, {0x5db5u,3,16,16}, {0x5db5u,4,24,20}, {0x5db5u,5,26,24} };
    static const PHX_PIN kAux[5] = { {0x5d91u,0x90,8,8}, {0x5d95u,0x91,8,8}, {0x5d99u,0x92,8,8}, {0x5d9du,0x93,8,8}, {0x5da1u,0x94,8,8} };
    static const uint32_t kCaps[5] = { 0u, PHX_PORT_USB_C, 0x2000u, PHX_PORT_USB_C | 0x4u, PHX_PORT_USB_C };
    PHX_PORTS p = { 0 };
    unsigned i;
    p.Count = 5u;
    for (i = 0u; i < 5u; i++) {
        p.Items[i].Path = (uint8_t)i;
        p.Items[i].Connector = (uint16_t)(i == 0u ? 0x3114u : (0x3013u + (i << 8)));
        p.Items[i].Encoder = (uint16_t)(0x2120u + (i << 8));
        p.Items[i].DeviceTag = (uint16_t)(1u << i);
        p.Items[i].Hpd = kHpd[i]; p.Items[i].Aux = kAux[i];
        p.Items[i].PlugState = (i == 4u) ? 1u : 0u;
        p.Items[i].HasCaps = (i == 4u) ? 0u : 1u;
        p.Items[i].EncoderCaps = kCaps[i];
    }
    return p;
}

static void test_baseline_crb_dmub_and_ports(void)
{
    FAKE_SEG2 regs;
    PHX_PORTS ports = make_five_phx_ports();
    PHX_EXT_SNAPSHOT snap;
    const uint32_t pg0 = PHX_EXT_REG_DOMAIN0_PG_STATUS;
    const uint32_t hubp0 = BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL;
    const uint32_t hubp1 = BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + BC250_PHX_DCN314_HUBP_STRIDE;

    populate_baseline_regs(&regs);
    CHECK(PhxExtCaptureSnapshot(fake_read_seg2, &regs, &ports, 1u, &snap) == 1);
    CHECK(snap.Valid == 1u && snap.Generation == 1u);
    CHECK(snap.HubpValid[0] == 1u && snap.HubpCntl[0] == (BC250_PHX_DCN314_DCHUBP_CNTL_UNBOUNDED_REQ_MODE | 0x100u));
    CHECK(fake_find_subseq3(&regs, pg0, hubp0, pg0) == 1);
    CHECK(snap.HubpValid[1] == 0u && snap.HubpCntl[1] == 0u); CHECK(fake_was_read(&regs, hubp1) == 0);
    CHECK(snap.CompbufCtrl == 0x00000202u && PhxExtDecodeCompbufCurrent(snap.CompbufCtrl) == 2u);
    CHECK(snap.DetCtrl[0] == 0x00000303u && PhxExtDecodeDetCurrent(snap.DetCtrl[0]) == 3u);
    CHECK(PhxExtDecodeDetCurrent(snap.DetCtrl[1]) == 0u && snap.DetCtrl[2] == 0u && snap.DetCtrl[3] == 0u);
    CHECK(snap.DmubInbox1[0] == 0x00A00000u && snap.DmubInbox1[1] == 0x00001000u &&
          snap.DmubInbox1[2] == 0x00000040u && snap.DmubInbox1[3] == 0x00000040u);
    CHECK(snap.DmubCw4[0] == 0x00A00000u && snap.DmubCw4[1] == 0x00A0FFFFu &&
          snap.DmubCw4[2] == 0x01000000u && snap.DmubCw4[3] == 0x00000080u);
    CHECK(PhxExtPortIsUsbC(&ports.Items[0]) == 0u); CHECK(PhxExtPortIsUsbC(&ports.Items[1]) == 1u);
    CHECK(PhxExtPortIsUsbC(&ports.Items[2]) == 0u); CHECK(PhxExtPortIsUsbC(&ports.Items[3]) == 1u);
    CHECK(PhxExtPortIsUsbC(&ports.Items[4]) == 0u); CHECK(snap.PortCount == 5u);
    CHECK(snap.RouteResolved[0] == 1u && snap.Routes[0].HpdEngine == 0u && snap.PortStatus[0].Hpd == PHX_HPD_HIGH);
    CHECK(snap.RouteResolved[1] == 1u && snap.Routes[1].HpdEngine == 1u && snap.PortStatus[1].Hpd == PHX_HPD_HIGH);
    CHECK(snap.RouteResolved[2] == 1u && snap.Routes[2].HpdEngine == 2u && snap.PortStatus[2].Hpd == PHX_HPD_LOW);
    CHECK(snap.RouteResolved[3] == 1u && snap.Routes[3].HpdEngine == 3u && snap.PortStatus[3].Hpd == PHX_HPD_RECHECK);
    CHECK(snap.RouteResolved[4] == 1u && snap.Routes[4].HpdEngine == 4u && snap.PortStatus[4].Hpd == PHX_HPD_HIGH);
    CHECK(strcmp(PhxExtHpdStateName(PHX_HPD_HIGH), "high") == 0); CHECK(strcmp(PhxExtHpdStateName(PHX_HPD_LOW), "low") == 0);
    CHECK(strcmp(PhxExtHpdStateName(PHX_HPD_RECHECK), "recheck") == 0);
    CHECK(strcmp(PhxExtHpdStateName(PHX_HPD_UNKNOWN), "unknown") == 0);
    CHECK(strcmp(PhxExtHpdStateName((PHX_HPD_STATE)99), "unknown") == 0);
}

static void test_bar5_loss_desired_pwr_and_toctou(void)
{
    FAKE_SEG2 regs;
    PHX_PORTS ports = make_five_phx_ports();
    PHX_EXT_SNAPSHOT snap;
    const uint32_t pg1 = PHX_EXT_REG_DOMAIN0_PG_STATUS + PHX_EXT_REG_DOMAIN_STRIDE;
    const uint32_t hubp0 = BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL;
    const uint32_t hubp1 = BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + BC250_PHX_DCN314_HUBP_STRIDE;
    unsigned readsBefore;

    populate_baseline_regs(&regs); fake_set(&regs, BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL, 0xFFFFFFFFu);
    CHECK(PhxExtCaptureSnapshot(fake_read_seg2, &regs, &ports, 2u, &snap) == 0);
    CHECK(snap.Valid == 0u && snap.HubpValid[0] == 0u && snap.HubpValid[1] == 0u);
    CHECK(fake_was_read(&regs, hubp0) == 0 && fake_was_read(&regs, hubp1) == 0);
    CHECK(snap.PortStatus[0].Hpd == PHX_HPD_UNKNOWN && snap.PortStatus[3].Hpd == PHX_HPD_UNKNOWN);

    populate_baseline_regs(&regs); fake_set(&regs, PHX_EXT_REG_HPD0_INT_STATUS, 0xFFFFFFFFu);
    CHECK(PhxExtCaptureSnapshot(fake_read_seg2, &regs, &ports, 3u, &snap) == 0);
    CHECK(snap.Valid == 0u && snap.PortStatus[0].Hpd == PHX_HPD_UNKNOWN);

    populate_baseline_regs(&regs); fake_set(&regs, pg1, PHX_EXT_DOMAIN_DESIRED_PWR_MASK);
    CHECK(PhxExtCaptureSnapshot(fake_read_seg2, &regs, &ports, 4u, &snap) == 1);
    CHECK(snap.HubpValid[1] == 0u && snap.HubpCntl[1] == 0u); CHECK(fake_was_read(&regs, hubp1) == 0);

    populate_baseline_regs(&regs); fake_set(&regs, pg1, 0x00000000u);
    CHECK(PhxExtCaptureSnapshot(fake_read_seg2, &regs, &ports, 5u, &snap) == 1);
    CHECK(snap.HubpValid[1] == 1u && snap.HubpCntl[1] == 0x12345678u); CHECK(fake_find_subseq3(&regs, pg1, hubp1, pg1) == 1);

    populate_baseline_regs(&regs); fake_set(&regs, pg1, 0x00000000u);
    regs.FlipActive = 1; regs.FlipAfterReg = hubp1; regs.FlipTargetReg = pg1; regs.FlipNewVal = PHX_EXT_DOMAIN_DESIRED_PWR_MASK;
    CHECK(PhxExtCaptureSnapshot(fake_read_seg2, &regs, &ports, 6u, &snap) == 1);
    CHECK(fake_find_subseq3(&regs, pg1, hubp1, pg1) == 1);
    CHECK(snap.HubpValid[1] == 0u && snap.HubpCntl[1] == 0u && snap.DomainPgStatus[1] == PHX_EXT_DOMAIN_DESIRED_PWR_MASK);

    populate_baseline_regs(&regs); fake_set(&regs, pg1, 0x00000000u); fake_set(&regs, hubp1, 0xFFFFFFFFu);
    CHECK(PhxExtCaptureSnapshot(fake_read_seg2, &regs, &ports, 7u, &snap) == 1);
    CHECK(snap.HubpValid[1] == 0u && snap.HubpCntl[1] == 0u);

    readsBefore = regs.ReadCount;
    PhxExtReadHubpGuarded(fake_read_seg2, &regs, PHX_EXT_HUBP_SAMPLE_COUNT, &snap);
    PhxExtReadHubpGuarded(fake_read_seg2, &regs, 0u, NULL);
    CHECK(regs.ReadCount == readsBefore);
}

static void test_active_high_five_path_hpd_polarity(void)
{
    static const uint32_t kRawHpdStatus[PHX_DDC_ENGINES] = {
        0x12u, 0x00u, 0x00u, 0x12u, 0x00u
    };
    FAKE_SEG2 regs;
    PHX_PORTS ports = make_five_phx_ports();
    PHX_EXT_SNAPSHOT snap;
    unsigned i;

    populate_baseline_regs(&regs);
    for (i = 0u; i < PHX_DDC_ENGINES; i++) {
        ports.Items[i].PlugState = 0u;
        fake_set(&regs, PHX_EXT_REG_HPD0_INT_STATUS + i * PHX_EXT_REG_HPD_STRIDE, kRawHpdStatus[i]);
        fake_set(&regs, PHX_EXT_REG_HPD0_CONTROL + i * PHX_EXT_REG_HPD_STRIDE, PHX_EXT_HPD_EN_MASK);
    }

    CHECK(PhxExtCaptureSnapshot(fake_read_seg2, &regs, &ports, 8u, &snap) == 1);
    CHECK(snap.Valid == 1u && snap.PortCount == 5u);
    CHECK(snap.RouteResolved[0] == 1u && snap.Routes[0].HpdEngine == 0u && snap.PortStatus[0].Hpd == PHX_HPD_HIGH);
    CHECK(snap.RouteResolved[1] == 1u && snap.Routes[1].HpdEngine == 1u && snap.PortStatus[1].Hpd == PHX_HPD_LOW);
    CHECK(snap.RouteResolved[2] == 1u && snap.Routes[2].HpdEngine == 2u && snap.PortStatus[2].Hpd == PHX_HPD_LOW);
    CHECK(snap.RouteResolved[3] == 1u && snap.Routes[3].HpdEngine == 3u && snap.PortStatus[3].Hpd == PHX_HPD_HIGH);
    CHECK(snap.RouteResolved[4] == 1u && snap.Routes[4].HpdEngine == 4u && snap.PortStatus[4].Hpd == PHX_HPD_LOW);

    /* PlugState != 0 means active-low: 0x12 inverts to LOW, 0x00 inverts to HIGH. */
    ports.Items[3].PlugState = 1u;
    ports.Items[4].PlugState = 1u;
    CHECK(PhxExtCaptureSnapshot(fake_read_seg2, &regs, &ports, 9u, &snap) == 1);
    CHECK(snap.PortStatus[3].Hpd == PHX_HPD_LOW);
    CHECK(snap.PortStatus[4].Hpd == PHX_HPD_HIGH);
}

int main(void)
{
    test_baseline_crb_dmub_and_ports();
    test_bar5_loss_desired_pwr_and_toctou();
    test_active_high_five_path_hpd_polarity();
    printf("phoenix dcn314 ext: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
