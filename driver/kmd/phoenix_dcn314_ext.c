/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* driver/kmd/phoenix_dcn314_ext.c - read-only passive external-port observer
 * for Phoenix DCN 3.1.4. Invoked only after SMU AllowZstatesEntry(0) succeeds. */
#include "bc250kmd.h"
#include "phoenix_kmd.h"

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)

#include "phoenix_dcn314_ext.h"

typedef struct _PHX_EXT_KMD_READ_CTX {
    const PHOENIX_KMD_STATE *Kmd;
    ULONG DmuSeg2Dw;
} PHX_EXT_KMD_READ_CTX;

static int PhxExtKmdReadSeg2(void *Ctx, uint32_t RegOff, uint32_t *OutVal)
{
    const PHX_EXT_KMD_READ_CTX *rd = (const PHX_EXT_KMD_READ_CTX *)Ctx;
    ULONGLONG dwords;
    ULONG bar5Dwords, val;
    uint32_t dwOff = 0u;

    if (OutVal != NULL) *OutVal = 0u;
    if (rd == NULL || rd->Kmd == NULL || OutVal == NULL ||
        rd->Kmd->Bar5Regs == NULL || rd->DmuSeg2Dw == 0u || rd->Kmd->Dcn314.HwAccessLost) return 0;
    dwords = rd->Kmd->Bar5Len / sizeof(ULONG);
    bar5Dwords = (dwords > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (ULONG)dwords;
    if (!Bc250PhxDcn314SegRegOffset(rd->DmuSeg2Dw, RegOff, bar5Dwords, &dwOff) ||
        !Bc250PhxHostMmioBoundsValid(rd->Kmd->Bar5Len, (ULONG)dwOff)) return 0;
    val = READ_REGISTER_ULONG(rd->Kmd->Bar5Regs + dwOff);
    if (val == 0xFFFFFFFFu) return 0;
    *OutVal = val;
    return 1;
}

static void PhxExtLogSnapshotSummary(_In_ const PHX_EXT_SNAPSHOT *s)
{
    if (s == NULL || !s->Valid) {
        GuardLog("phx-ext: passive hw snapshot skipped (DMU seg2 unavailable or lost)");
        return;
    }
    GuardLog("phx-ext: pg=0x%08X/0x%08X/0x%08X/0x%08X compbuf=0x%08X(%u)",
             s->DomainPgStatus[0], s->DomainPgStatus[1], s->DomainPgStatus[2], s->DomainPgStatus[3],
             s->CompbufCtrl, PhxExtDecodeCompbufCurrent(s->CompbufCtrl));
    GuardLog("phx-ext: det=0x%08X(%u)/0x%08X(%u)/0x%08X(%u)/0x%08X(%u)",
             s->DetCtrl[0], PhxExtDecodeDetCurrent(s->DetCtrl[0]), s->DetCtrl[1], PhxExtDecodeDetCurrent(s->DetCtrl[1]),
             s->DetCtrl[2], PhxExtDecodeDetCurrent(s->DetCtrl[2]), s->DetCtrl[3], PhxExtDecodeDetCurrent(s->DetCtrl[3]));
    GuardLog("phx-ext: hpd=0x%08X/0x%08X/0x%08X/0x%08X/0x%08X",
             s->HpdIntStatus[0], s->HpdIntStatus[1], s->HpdIntStatus[2], s->HpdIntStatus[3], s->HpdIntStatus[4]);
    GuardLog("phx-ext: dig=0x%08X/0x%08X/0x%08X/0x%08X/0x%08X",
             s->DigBeEnCntl[0], s->DigBeEnCntl[1], s->DigBeEnCntl[2], s->DigBeEnCntl[3], s->DigBeEnCntl[4]);
    GuardLog("phx-ext: otg=0x%08X/0x%08X/0x%08X/0x%08X hubp0=%u:0x%08X hubp1=%u:0x%08X",
             s->OtgControl[0], s->OtgControl[1], s->OtgControl[2], s->OtgControl[3],
             (unsigned)s->HubpValid[0], s->HubpCntl[0], (unsigned)s->HubpValid[1], s->HubpCntl[1]);
    GuardLog("phx-ext: dmub inbox1=0x%08X/0x%08X/0x%08X/0x%08X cw4=0x%08X/0x%08X/0x%08X/0x%08X",
             s->DmubInbox1[0], s->DmubInbox1[1], s->DmubInbox1[2], s->DmubInbox1[3],
             s->DmubCw4[0], s->DmubCw4[1], s->DmubCw4[2], s->DmubCw4[3]);
}

void PhoenixDcn314ObserveExternalPorts(_In_ const PHOENIX_KMD_STATE *Kmd, _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    PHX_EXT_KMD_READ_CTX ctx;
    PHX_EXT_SNAPSHOT *snap;
    unsigned i;

    if (Kmd == NULL || Dcn == NULL) return;
    snap = &Dcn->ExtSnapshot;
    ctx.Kmd = Kmd;
    ctx.DmuSeg2Dw = (Dcn->DmuSeg2Dw != 0u) ? Dcn->DmuSeg2Dw : Kmd->DmuSeg2Dw;
    (void)PhxExtCaptureSnapshot(PhxExtKmdReadSeg2, &ctx,
        (Kmd->DisplayPortsStatus == BC250_ATOM_OK) ? &Kmd->DisplayPorts : NULL, 1u, snap);

    if (Kmd->DisplayPortsStatus == BC250_ATOM_OK) {
        for (i = 0u; i < snap->PortCount; ++i) {
            const PHX_PORT *p = &Kmd->DisplayPorts.Items[i];
            unsigned usbc = PhxExtPortIsUsbC(p);
            if (snap->RouteResolved[i])
                GuardLog("phx-ext: path %u conn=0x%04X enc=0x%04X caps=0x%08X usbc=%u HPD%u AUX%u hpd=%s",
                         i, (unsigned)p->Connector, (unsigned)p->Encoder, p->EncoderCaps, usbc,
                         snap->Routes[i].HpdEngine, snap->Routes[i].AuxEngine, PhxExtHpdStateName(snap->PortStatus[i].Hpd));
            else
                GuardLog("phx-ext: path %u conn=0x%04X enc=0x%04X caps=0x%08X usbc=%u no-pin-match",
                         i, (unsigned)p->Connector, (unsigned)p->Encoder, p->EncoderCaps, usbc);
        }
    }
    PhxExtLogSnapshotSummary(snap);
}

#endif /* defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD) */
