/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* PROVENANCE: AMD DCN 3.1.4 offset and sh_mask headers in Linux c03c1a14507d (MIT).
 * Pure-C, WDK-free passive external-port hardware observer for Phoenix DCN 3.1.4.
 * Strictly read-only on hardware: reads always-on DMU seg2 telemetry after
 * Z-states are disallowed, rejects 0xFFFFFFFF BAR5 loss reads, and brackets
 * HUBP0..1 reads with DOMAIN0..1_PG_STATUS power-on checks. */
#ifndef BC250_PHOENIX_DCN314_EXT_H
#define BC250_PHOENIX_DCN314_EXT_H

#include <string.h>
#include "phoenix_dcn314_regs.h"
#include "phoenix_dcn314_routes.h"

#if defined(__cplusplus)
extern "C" {
#endif

#define PHX_EXT_DOMAIN_COUNT              4u
#define PHX_EXT_OTG_COUNT                 4u
#define PHX_EXT_DET_COUNT                 4u
#define PHX_EXT_HUBP_SAMPLE_COUNT         2u
/* DMU seg2 (BASE_IDX = 2) offsets and masks not already in phoenix_dcn314_regs.h. */
#define PHX_EXT_REG_DOMAIN0_PG_STATUS     0x0081u
#define PHX_EXT_REG_DOMAIN_STRIDE         0x0002u
#define PHX_EXT_DOMAIN_DESIRED_PWR_MASK   0x10000000u
#define PHX_EXT_DOMAIN_PGFSM_PWR_MASK     0xC0000000u
#define PHX_EXT_DOMAIN_PWR_OFF_MASK       (PHX_EXT_DOMAIN_DESIRED_PWR_MASK | PHX_EXT_DOMAIN_PGFSM_PWR_MASK)
#define PHX_EXT_REG_DMCUB_CW4_BASE        0x01A9u
#define PHX_EXT_REG_DMCUB_CW4_TOP         0x01B1u
#define PHX_EXT_REG_DMCUB_CW4_OFFSET      0x01BDu
#define PHX_EXT_REG_DMCUB_CW4_OFFSET_HIGH 0x01BEu
#define PHX_EXT_REG_DMCUB_INBOX1_BASE     0x01D4u
#define PHX_EXT_REG_DMCUB_INBOX1_SIZE     0x01D5u
#define PHX_EXT_REG_DMCUB_INBOX1_WPTR     0x01D6u
#define PHX_EXT_REG_DMCUB_INBOX1_RPTR     0x01D7u
#define PHX_EXT_COMPBUF_SIZE_CUR_SHIFT    8u
#define PHX_EXT_COMPBUF_SIZE_CUR_MASK     0x00001F00u
#define PHX_EXT_DET_SIZE_CUR_SHIFT        8u
#define PHX_EXT_DET_SIZE_CUR_MASK         0x00000700u
#define PHX_EXT_REG_HPD0_INT_STATUS       0x1F14u
#define PHX_EXT_REG_HPD0_CONTROL          0x1F16u
#define PHX_EXT_REG_HPD_STRIDE            0x0008u
#define PHX_EXT_HPD_SENSE_MASK            0x00000002u
#define PHX_EXT_HPD_SENSE_DELAYED_MASK    0x00000010u
#define PHX_EXT_HPD_RX_IRQ_MASK           0x00000100u
#define PHX_EXT_HPD_EN_MASK               0x10000000u
#define PHX_EXT_REG_DIG0_BE_EN_CNTL       0x20B2u
#define PHX_EXT_REG_DIG_STRIDE            0x0100u

typedef int (*PHX_EXT_READ_SEG2_FN)(void *Ctx, uint32_t RegOff, uint32_t *OutVal);

typedef struct _PHX_EXT_SNAPSHOT {
    uint32_t Generation;
    uint32_t DomainPgStatus[PHX_EXT_DOMAIN_COUNT], OtgControl[PHX_EXT_OTG_COUNT];
    uint32_t HpdIntStatus[PHX_DDC_ENGINES], HpdControl[PHX_DDC_ENGINES], DigBeEnCntl[PHX_DDC_ENGINES];
    uint32_t CompbufCtrl, DetCtrl[PHX_EXT_DET_COUNT];
    uint32_t DmubInbox1[4], DmubCw4[4]; /* INBOX1: BASE/SIZE/WPTR/RPTR; CW4: BASE/TOP/OFFSET/OFFSET_HIGH */
    uint32_t HubpCntl[PHX_EXT_HUBP_SAMPLE_COUNT];
    uint8_t HubpValid[PHX_EXT_HUBP_SAMPLE_COUNT], Valid;
    PHX_PORT_ROUTE Routes[PHX_DDC_ENGINES];
    uint8_t RouteResolved[PHX_DDC_ENGINES];
    PHX_PORT_STATUS PortStatus[PHX_DDC_ENGINES];
    unsigned PortCount;
} PHX_EXT_SNAPSHOT;

/* Require BOTH DOMAIN_PGFSM_PWR_STATUS (31:30) and DOMAIN_DESIRED_PWR_STATE (28) to be 0. */
static inline int PhxExtDomainPoweredOn(uint32_t PgStatus)
{ return (PgStatus & PHX_EXT_DOMAIN_PWR_OFF_MASK) == 0u; }

static inline unsigned PhxExtPortIsUsbC(const PHX_PORT *Port)
{
    if (Port == 0 || Port->HasCaps == 0u) return 0u;
    return (Port->EncoderCaps & PHX_PORT_USB_C) != 0u ? 1u : 0u;
}

static inline const char *PhxExtHpdStateName(PHX_HPD_STATE State)
{
    static const char *const names[4] = {
        [PHX_HPD_UNKNOWN] = "unknown", [PHX_HPD_RECHECK] = "recheck",
        [PHX_HPD_LOW] = "low",         [PHX_HPD_HIGH] = "high"
    };
    return ((unsigned)State < 4u) ? names[(unsigned)State] : names[PHX_HPD_UNKNOWN];
}

static inline unsigned PhxExtDecodeCompbufCurrent(uint32_t v)
{ return (v & PHX_EXT_COMPBUF_SIZE_CUR_MASK) >> PHX_EXT_COMPBUF_SIZE_CUR_SHIFT; }
static inline unsigned PhxExtDecodeDetCurrent(uint32_t v)
{ return (v & PHX_EXT_DET_SIZE_CUR_MASK) >> PHX_EXT_DET_SIZE_CUR_SHIFT; }

/* Reject failed reads and 0xFFFFFFFF BAR5 loss sentinel values. */
static inline int PhxExtReadChecked(PHX_EXT_READ_SEG2_FN ReadSeg2, void *Ctx, uint32_t RegOff, uint32_t *OutVal)
{
    uint32_t val = 0u;
    if (OutVal != 0) *OutVal = 0u;
    if (ReadSeg2 == 0 || OutVal == 0) return 0;
    if (!ReadSeg2(Ctx, RegOff, &val) || val == 0xFFFFFFFFu) return 0;
    *OutVal = val;
    return 1;
}

static inline int PhxExtObservePort(const PHX_PORT *Port, const PHX_EXT_SNAPSHOT *Snap,
                                    PHX_PORT_ROUTE *OutRoute, PHX_PORT_STATUS *OutStatus)
{
    PHX_PORT_SAMPLE s = { 0 };
    uint32_t hpdInt, hpdCtrl;
    unsigned sense, senseDelayed;

    if (OutRoute != 0) memset(OutRoute, 0, sizeof(*OutRoute));
    if (OutStatus != 0) { OutStatus->Hpd = PHX_HPD_UNKNOWN; OutStatus->Aux = PHX_AUX_UNKNOWN; }
    if (Port == 0 || Snap == 0 || OutRoute == 0 || OutStatus == 0 || !Phx314ResolvePins(Port, OutRoute)) return 0;
    if (!Snap->Valid || OutRoute->HpdEngine >= PHX_DDC_ENGINES) return 1;

    hpdInt = Snap->HpdIntStatus[OutRoute->HpdEngine];
    hpdCtrl = Snap->HpdControl[OutRoute->HpdEngine];
    sense = (hpdInt & PHX_EXT_HPD_SENSE_MASK) != 0u ? 1u : 0u;
    senseDelayed = (hpdInt & PHX_EXT_HPD_SENSE_DELAYED_MASK) != 0u ? 1u : 0u;
    /* Linux link_factory.c: hpd_active_high = (hpd_info.hpd_active == 0). */
    if (Port->PlugState != 0u) {
        sense ^= 1u;
        senseDelayed ^= 1u;
    }
    s.Route = *OutRoute; s.Generation = Snap->Generation; s.Physical = 1u; s.Valid = 1u;
    s.HpdEnabled = (hpdCtrl & PHX_EXT_HPD_EN_MASK) != 0u ? 1u : 0u;
    s.Sense = sense; s.SenseDelayed = senseDelayed;
    s.RxIrq = (hpdInt & PHX_EXT_HPD_RX_IRQ_MASK) != 0u ? 1u : 0u;
    *OutStatus = PhxPortObserve(OutRoute, &s, Snap->Generation);
    return 1;
}

static inline int PhxExtReadDmubAndCrbRegs(PHX_EXT_READ_SEG2_FN ReadSeg2, void *Ctx, PHX_EXT_SNAPSHOT *Out)
{
    static const uint32_t inbox[4] = {
        PHX_EXT_REG_DMCUB_INBOX1_BASE, PHX_EXT_REG_DMCUB_INBOX1_SIZE, PHX_EXT_REG_DMCUB_INBOX1_WPTR, PHX_EXT_REG_DMCUB_INBOX1_RPTR };
    static const uint32_t cw4[4] = {
        PHX_EXT_REG_DMCUB_CW4_BASE, PHX_EXT_REG_DMCUB_CW4_TOP, PHX_EXT_REG_DMCUB_CW4_OFFSET, PHX_EXT_REG_DMCUB_CW4_OFFSET_HIGH };
    unsigned i;
    if (!PhxExtReadChecked(ReadSeg2, Ctx, BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL, &Out->CompbufCtrl)) return 0;
    for (i = 0u; i < PHX_EXT_DET_COUNT; i++)
        if (!PhxExtReadChecked(ReadSeg2, Ctx, BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL + i, &Out->DetCtrl[i])) return 0;
    for (i = 0u; i < 4u; i++)
        if (!PhxExtReadChecked(ReadSeg2, Ctx, inbox[i], &Out->DmubInbox1[i]) ||
            !PhxExtReadChecked(ReadSeg2, Ctx, cw4[i], &Out->DmubCw4[i])) return 0;
    return 1;
}

static inline int PhxExtReadAlwaysOnRegs(PHX_EXT_READ_SEG2_FN ReadSeg2, void *Ctx, PHX_EXT_SNAPSHOT *Out)
{
    unsigned i;
    for (i = 0u; i < PHX_EXT_DOMAIN_COUNT; i++)
        if (!PhxExtReadChecked(ReadSeg2, Ctx, PHX_EXT_REG_DOMAIN0_PG_STATUS + i * PHX_EXT_REG_DOMAIN_STRIDE,
                               &Out->DomainPgStatus[i])) return 0;
    for (i = 0u; i < PHX_DDC_ENGINES; i++)
        if (!PhxExtReadChecked(ReadSeg2, Ctx, PHX_EXT_REG_HPD0_INT_STATUS + i * PHX_EXT_REG_HPD_STRIDE, &Out->HpdIntStatus[i]) ||
            !PhxExtReadChecked(ReadSeg2, Ctx, PHX_EXT_REG_HPD0_CONTROL + i * PHX_EXT_REG_HPD_STRIDE, &Out->HpdControl[i]) ||
            !PhxExtReadChecked(ReadSeg2, Ctx, PHX_EXT_REG_DIG0_BE_EN_CNTL + i * PHX_EXT_REG_DIG_STRIDE, &Out->DigBeEnCntl[i])) return 0;
    for (i = 0u; i < PHX_EXT_OTG_COUNT; i++)
        if (!PhxExtReadChecked(ReadSeg2, Ctx, BC250_PHX_DCN314_OTG0_CONTROL + i * BC250_PHX_DCN314_OTG_STRIDE,
                               &Out->OtgControl[i])) return 0;
    return PhxExtReadDmubAndCrbRegs(ReadSeg2, Ctx, Out);
}

/* Bracket each HUBP read tightly with DOMAINx_PG_STATUS before and after so
 * zero unrelated BAR5 reads intervene and a power-gate transition invalidates it. */
static inline void PhxExtReadHubpGuarded(PHX_EXT_READ_SEG2_FN ReadSeg2, void *Ctx, unsigned PipeIdx, PHX_EXT_SNAPSHOT *Out)
{
    uint32_t pgOff, hubpOff, pgBefore = 0u, hubpVal = 0u, pgAfter = 0u;
    if (PipeIdx >= PHX_EXT_HUBP_SAMPLE_COUNT || Out == 0) return;
    pgOff = PHX_EXT_REG_DOMAIN0_PG_STATUS + PipeIdx * PHX_EXT_REG_DOMAIN_STRIDE;
    hubpOff = BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL + PipeIdx * BC250_PHX_DCN314_HUBP_STRIDE;
    if (!PhxExtReadChecked(ReadSeg2, Ctx, pgOff, &pgBefore)) return;
    Out->DomainPgStatus[PipeIdx] = pgBefore;
    if (!PhxExtDomainPoweredOn(pgBefore)) return;
    if (!PhxExtReadChecked(ReadSeg2, Ctx, hubpOff, &hubpVal)) return;
    if (!PhxExtReadChecked(ReadSeg2, Ctx, pgOff, &pgAfter)) return;
    Out->DomainPgStatus[PipeIdx] = pgAfter;
    if (!PhxExtDomainPoweredOn(pgAfter)) return;
    Out->HubpCntl[PipeIdx] = hubpVal;
    Out->HubpValid[PipeIdx] = 1u;
}

static inline int PhxExtCaptureSnapshot(PHX_EXT_READ_SEG2_FN ReadSeg2, void *Ctx, const PHX_PORTS *Ports,
                                        uint32_t Generation, PHX_EXT_SNAPSHOT *Out)
{
    unsigned i;
    if (Out == 0) return 0;
    memset(Out, 0, sizeof(*Out));
    Out->Generation = Generation;
    if (ReadSeg2 != 0 && PhxExtReadAlwaysOnRegs(ReadSeg2, Ctx, Out)) {
        Out->Valid = 1u;
        for (i = 0u; i < PHX_EXT_HUBP_SAMPLE_COUNT; i++) PhxExtReadHubpGuarded(ReadSeg2, Ctx, i, Out);
    }
    if (Ports != 0) {
        Out->PortCount = (Ports->Count > PHX_DDC_ENGINES) ? PHX_DDC_ENGINES : Ports->Count;
        for (i = 0u; i < Out->PortCount; i++)
            Out->RouteResolved[i] = PhxExtObservePort(&Ports->Items[i], Out, &Out->Routes[i], &Out->PortStatus[i]) ? 1u : 0u;
    }
    return Out->Valid != 0u ? 1 : 0;
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
struct _PHOENIX_KMD_STATE;
struct _PHOENIX_DCN314_STATE;
void PhoenixDcn314ObserveExternalPorts(const struct _PHOENIX_KMD_STATE *Kmd, struct _PHOENIX_DCN314_STATE *Dcn);
#endif
#if defined(__cplusplus)
}
#endif
#endif /* BC250_PHOENIX_DCN314_EXT_H */
