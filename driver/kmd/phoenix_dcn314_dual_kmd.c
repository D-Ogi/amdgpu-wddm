/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_dcn314_dual_kmd.c - WDK kernel glue wiring the pure-C
 * Phoenix DCN 3.1.4 external DP / Pipe 1 engine (phoenix_dcn314_dual.c) to
 * live DMUB Inbox1 (CW4 VRAM ring), SMU MP1 display clocks, 2-pipe DML 3.1.4
 * RQ/DLG/TTU, VFCT port routing, AUX1..4, race-free KSPIN_LOCK + KEVENT
 * HPD1..4 worker, VidPN external commit/teardown, and Pipe 1 scanout flips
 * and completion readback.
 *
 * Compiled only in lab builds with AMDGPU_WDDM_PHOENIX_KMD enabled.
 * Lock order: StartHealth.Lifecycle (KMUTEX) -> ExtPipeLock (KMUTEX, PASSIVE)
 *             -> Wddm->Lock / ISR sync; HpdQueueLock is a leaf KSPIN_LOCK.
 */
#include "bc250kmd.h"
#include "phoenix_kmd.h"
#include "phoenix_dcn314.h"

#if defined(AMDGPU_WDDM_PHOENIX_KMD)

#include "nagi_phx_dcn314_api.h"
#include "phoenix_dcn314_routes.h"
#include "phoenix_dcn314_ext_link.h"
#include "plane_format.h"
#include "dcn_translate.h"
#include "edid.h"

#define PHX_DMUB_CW4_OFFSET_MASK                           0x1FFFFFFFu
#define PHX_EXT_STATE_BIT(s)                               (1ul << (ULONG)(s))

typedef struct _PHX_DUAL_KMD_CTX {
    BC250_DEVICE *Device;
    PHOENIX_KMD_STATE *Kmd;
    PHOENIX_DCN314_STATE *Dcn;
} PHX_DUAL_KMD_CTX;

typedef struct _PHX_DMUB_RING_CTX {
    const PHX_DUAL_KMD_CTX *Dual;
    volatile UCHAR *RingCpu;
    ULONG RingBytes;
} PHX_DMUB_RING_CTX;

static void
PhxDualKmdExtLock(_Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    (void)KeWaitForSingleObject(&Dcn->ExtPipeLock, Executive, KernelMode, FALSE, NULL);
}

static void
PhxDualKmdExtUnlock(_Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    KeReleaseMutex(&Dcn->ExtPipeLock, FALSE);
}

static BOOLEAN
PhxDualKmdTransitionStateLocked(_Inout_ PHOENIX_DCN314_STATE *Dcn,
                                ULONG AllowedFromMask,
                                PHX_EXT_STATE NewState)
{
    const PHX_EXT_STATE cur = Dcn->ExtPipe.State;
    if (cur == PHX_EXT_STATE_FAULT) {
        return FALSE;
    }
    if ((AllowedFromMask & PHX_EXT_STATE_BIT(cur)) == 0ul) {
        return FALSE;
    }
    Dcn->ExtPipe.State = NewState;
    return TRUE;
}

static ULONG
PhxDualKmdBar5Dwords(_In_ const PHOENIX_KMD_STATE *Kmd)
{
    ULONGLONG dw;
    if (Kmd == NULL || Kmd->Bar5Regs == NULL || Kmd->Bar5Len < sizeof(ULONG)) {
        return 0u;
    }
    dw = Kmd->Bar5Len / sizeof(ULONG);
    return (dw > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (ULONG)dw;
}

static int
PhxDualKmdReadRaw(_In_ const PHOENIX_KMD_STATE *Kmd,
                  _In_ const PHOENIX_DCN314_STATE *Dcn,
                  ULONG DwOff,
                  _Out_ uint32_t *OutVal)
{
    ULONG v;
    if (OutVal != NULL) {
        *OutVal = 0u;
    }
    if (Kmd == NULL || Dcn == NULL || OutVal == NULL || Kmd->Bar5Regs == NULL ||
        Dcn->HwAccessLost || !Bc250PhxHostMmioBoundsValid(Kmd->Bar5Len, DwOff)) {
        return -1;
    }
    v = READ_REGISTER_ULONG(Kmd->Bar5Regs + DwOff);
    *OutVal = (uint32_t)v;
    return 0;
}

static int
PhxDualKmdWriteRaw(_In_ const PHOENIX_KMD_STATE *Kmd,
                   _In_ const PHOENIX_DCN314_STATE *Dcn,
                   ULONG DwOff,
                   uint32_t Val)
{
    if (Kmd == NULL || Dcn == NULL || Kmd->Bar5Regs == NULL ||
        Dcn->HwAccessLost || !Bc250PhxHostMmioBoundsValid(Kmd->Bar5Len, DwOff)) {
        return -1;
    }
    WRITE_REGISTER_ULONG(Kmd->Bar5Regs + DwOff, (ULONG)Val);
    return 0;
}

static int
PhxDualKmdReadSeg(_In_ const PHX_DUAL_KMD_CTX *Io,
                  ULONG SegBaseDw,
                  uint32_t RegOff,
                  _Out_ uint32_t *OutVal)
{
    uint32_t dwOff = 0u;
    if (Io == NULL || Io->Kmd == NULL || Io->Dcn == NULL || SegBaseDw == 0u) {
        return -1;
    }
    if (!Bc250PhxDcn314SegRegOffset(SegBaseDw, RegOff, PhxDualKmdBar5Dwords(Io->Kmd), &dwOff)) {
        return -1;
    }
    return PhxDualKmdReadRaw(Io->Kmd, Io->Dcn, (ULONG)dwOff, OutVal);
}

static int
PhxDualKmdWriteSeg(_In_ const PHX_DUAL_KMD_CTX *Io,
                   ULONG SegBaseDw,
                   uint32_t RegOff,
                   uint32_t Val)
{
    uint32_t dwOff = 0u;
    if (Io == NULL || Io->Kmd == NULL || Io->Dcn == NULL || SegBaseDw == 0u) {
        return -1;
    }
    if (!Bc250PhxDcn314SegRegOffset(SegBaseDw, RegOff, PhxDualKmdBar5Dwords(Io->Kmd), &dwOff)) {
        return -1;
    }
    return PhxDualKmdWriteRaw(Io->Kmd, Io->Dcn, (ULONG)dwOff, Val);
}

static int PhxDualKmdReadSeg1(void *Ctx, uint32_t RegOff, uint32_t *OutVal)
{
    const PHX_DUAL_KMD_CTX *io = (const PHX_DUAL_KMD_CTX *)Ctx;
    return PhxDualKmdReadSeg(io, io ? io->Dcn->DmuSeg1Dw : 0u, RegOff, OutVal);
}

static int PhxDualKmdWriteSeg1(void *Ctx, uint32_t RegOff, uint32_t Val)
{
    const PHX_DUAL_KMD_CTX *io = (const PHX_DUAL_KMD_CTX *)Ctx;
    return PhxDualKmdWriteSeg(io, io ? io->Dcn->DmuSeg1Dw : 0u, RegOff, Val);
}

static int PhxDualKmdReadSeg2(void *Ctx, uint32_t RegOff, uint32_t *OutVal)
{
    const PHX_DUAL_KMD_CTX *io = (const PHX_DUAL_KMD_CTX *)Ctx;
    return PhxDualKmdReadSeg(io, io ? io->Dcn->DmuSeg2Dw : 0u, RegOff, OutVal);
}

static int PhxDualKmdWriteSeg2(void *Ctx, uint32_t RegOff, uint32_t Val)
{
    const PHX_DUAL_KMD_CTX *io = (const PHX_DUAL_KMD_CTX *)Ctx;
    return PhxDualKmdWriteSeg(io, io ? io->Dcn->DmuSeg2Dw : 0u, RegOff, Val);
}

static int PhxDualKmdReadSeg3(void *Ctx, uint32_t RegOff, uint32_t *OutVal)
{
    const PHX_DUAL_KMD_CTX *io = (const PHX_DUAL_KMD_CTX *)Ctx;
    return PhxDualKmdReadSeg(io, io ? io->Dcn->DmuSeg3Dw : 0u, RegOff, OutVal);
}

static int PhxDualKmdWriteSeg3(void *Ctx, uint32_t RegOff, uint32_t Val)
{
    const PHX_DUAL_KMD_CTX *io = (const PHX_DUAL_KMD_CTX *)Ctx;
    return PhxDualKmdWriteSeg(io, io ? io->Dcn->DmuSeg3Dw : 0u, RegOff, Val);
}

static void PhxDualKmdStallUs(void *Ctx, uint32_t Usec)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Usec > 0u) {
        KeStallExecutionProcessor((ULONG)Usec);
    }
}

static void PhxDualKmdSleepUs(void *Ctx, uint32_t Usec)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Usec == 0u) {
        return;
    }
    if (KeGetCurrentIrql() == PASSIVE_LEVEL && Usec >= 1000u) {
        LARGE_INTEGER delay;
        delay.QuadPart = -((LONGLONG)Usec * 10LL);
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    } else {
        KeStallExecutionProcessor((ULONG)Usec);
    }
}

/* ---- DMUB Inbox1 (CW4 VRAM Ring) Per-Command Mapped Transport ------------- */

static int PhxDmubRingRegRead(void *Ctx, uint32_t RegOff, uint32_t *OutVal)
{
    const PHX_DMUB_RING_CTX *rc = (const PHX_DMUB_RING_CTX *)Ctx;
    return PhxDualKmdReadSeg2((void *)rc->Dual, RegOff, OutVal);
}

static int PhxDmubRingRegWrite(void *Ctx, uint32_t RegOff, uint32_t Val)
{
    const PHX_DMUB_RING_CTX *rc = (const PHX_DMUB_RING_CTX *)Ctx;
    return PhxDualKmdWriteSeg2((void *)rc->Dual, RegOff, Val);
}

static int PhxDmubRingWrite64(void *Ctx, uint32_t RingByteOff, const uint8_t Cmd[NAGI_PHX_DMUB_RB_CMD_SIZE])
{
    const PHX_DMUB_RING_CTX *rc = (const PHX_DMUB_RING_CTX *)Ctx;
    ULONG i;
    if (rc == NULL || rc->RingCpu == NULL || RingByteOff > rc->RingBytes ||
        (rc->RingBytes - RingByteOff) < NAGI_PHX_DMUB_RB_CMD_SIZE || (RingByteOff & 3u) != 0u) {
        return -1;
    }
    for (i = 0u; i < NAGI_PHX_DMUB_RB_CMD_SIZE; i += 4u) {
        ULONG word;
        RtlCopyMemory(&word, Cmd + i, sizeof(word));
        WRITE_REGISTER_ULONG((volatile ULONG *)(rc->RingCpu + RingByteOff + i), word);
    }
    return 0;
}

static int PhxDmubRingRead64(void *Ctx, uint32_t RingByteOff, uint8_t OutCmd[NAGI_PHX_DMUB_RB_CMD_SIZE])
{
    const PHX_DMUB_RING_CTX *rc = (const PHX_DMUB_RING_CTX *)Ctx;
    ULONG i;
    if (rc == NULL || rc->RingCpu == NULL || RingByteOff > rc->RingBytes ||
        (rc->RingBytes - RingByteOff) < NAGI_PHX_DMUB_RB_CMD_SIZE || (RingByteOff & 3u) != 0u) {
        return -1;
    }
    for (i = 0u; i < NAGI_PHX_DMUB_RB_CMD_SIZE; i += 4u) {
        ULONG word = READ_REGISTER_ULONG((volatile ULONG *)(rc->RingCpu + RingByteOff + i));
        RtlCopyMemory(OutCmd + i, &word, sizeof(word));
    }
    return 0;
}

static void PhxDmubRingStall(void *Ctx, uint32_t Usec)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Usec > 0u) {
        KeStallExecutionProcessor((ULONG)Usec);
    }
}

/* Compute GPU MC address of DMCUB Inbox1 from CW4 base/top/offset registers
 * without adding the 0x64000000 DMCUB internal address-space prefix. */
static BOOLEAN
PhxDmubComputeInbox1Mc(_In_ const NagiPhxDmubInbox1 *Ring,
                       uint32_t Cw4BaseReg,
                       uint32_t Cw4TopReg,
                       uint32_t Cw4OffLo,
                       uint32_t Cw4OffHi,
                       _Out_ ULONGLONG *OutRingMc)
{
    ULONGLONG cw4Mc;
    ULONGLONG cw4Base29;
    ULONGLONG cw4Top29;
    ULONGLONG inboxBase29;
    ULONGLONG relOff;
    uint64_t mc;

    *OutRingMc = 0ULL;
    cw4Mc = ((ULONGLONG)Cw4OffHi << 32) | (ULONGLONG)Cw4OffLo;
    cw4Base29 = (ULONGLONG)(Cw4BaseReg & PHX_DMUB_CW4_OFFSET_MASK);
    cw4Top29 = (ULONGLONG)(Cw4TopReg & PHX_DMUB_CW4_OFFSET_MASK);
    inboxBase29 = (ULONGLONG)(Ring->dmcub_inbox1_base & PHX_DMUB_CW4_OFFSET_MASK);
    if (inboxBase29 < cw4Base29 || cw4Top29 < cw4Base29) {
        return FALSE;
    }
    relOff = inboxBase29 - cw4Base29;
    if ((cw4Top29 > cw4Base29) && ((relOff + (ULONGLONG)Ring->size_bytes) > (cw4Top29 - cw4Base29))) {
        return FALSE;
    }
    mc = nagi_phx_dmub_inbox1_mc_addr((uint64_t)cw4Mc, Ring);
    if (mc == 0ULL) {
        return FALSE;
    }
    *OutRingMc = (ULONGLONG)mc;
    return TRUE;
}

/* Open, validate, and map the live CW4 Inbox1 VRAM ring for one PASSIVE call. */
static BOOLEAN
PhxDmubOpenInbox1(_In_ const PHX_DUAL_KMD_CTX *Dual,
                  _Out_ PHX_DMUB_RING_CTX *RingCtx,
                  _Out_ NagiPhxDmubInboxIo *OutIo,
                  _Out_ NagiPhxDmubInbox1 *OutRing)
{
    uint32_t cw4BaseReg = 0u, cw4TopReg = 0u, cw4OffLo = 0u, cw4OffHi = 0u;
    ULONGLONG ringMc = 0ULL, vramEnd, ringEnd;
    PHYSICAL_ADDRESS ringPa;

    RtlZeroMemory(RingCtx, sizeof(*RingCtx));
    RtlZeroMemory(OutIo, sizeof(*OutIo));
    RtlZeroMemory(OutRing, sizeof(*OutRing));
    if (Dual == NULL || Dual->Device == NULL || Dual->Dcn == NULL ||
        !Dual->Dcn->DmubReady || !Dual->Device->VramEnabled ||
        Dual->Device->VramLength == 0ULL) {
        return FALSE;
    }
    RingCtx->Dual = Dual;
    OutIo->ctx = RingCtx;
    OutIo->reg_read32 = PhxDmubRingRegRead;
    OutIo->reg_write32 = PhxDmubRingRegWrite;
    OutIo->ring_write64 = PhxDmubRingWrite64;
    OutIo->ring_read64 = PhxDmubRingRead64;
    OutIo->stall_us = PhxDmubRingStall;

    if (nagi_phx_dmub_inbox1_attach(OutRing, OutIo, 10u, 50000u) != 0) {
        return FALSE;
    }
    if (PhxDualKmdReadSeg2((void *)Dual, BC250_PHX_DCN314_DMCUB_REGION3_CW4_BASE_ADDRESS, &cw4BaseReg) != 0 ||
        PhxDualKmdReadSeg2((void *)Dual, BC250_PHX_DCN314_DMCUB_REGION3_CW4_TOP_ADDRESS, &cw4TopReg) != 0 ||
        PhxDualKmdReadSeg2((void *)Dual, BC250_PHX_DCN314_DMCUB_REGION3_CW4_OFFSET, &cw4OffLo) != 0 ||
        PhxDualKmdReadSeg2((void *)Dual, BC250_PHX_DCN314_DMCUB_REGION3_CW4_OFFSET_HIGH, &cw4OffHi) != 0 ||
        cw4BaseReg == 0xFFFFFFFFu || cw4TopReg == 0xFFFFFFFFu ||
        (cw4OffLo == 0xFFFFFFFFu && cw4OffHi == 0xFFFFFFFFu)) {
        return FALSE;
    }
    if (!PhxDmubComputeInbox1Mc(OutRing, cw4BaseReg, cw4TopReg, cw4OffLo, cw4OffHi, &ringMc)) {
        return FALSE;
    }
    vramEnd = Dual->Device->VramMcBase + Dual->Device->VramLength;
    ringEnd = ringMc + (ULONGLONG)OutRing->size_bytes;
    if (ringEnd < ringMc || ringMc < Dual->Device->VramMcBase || ringEnd > vramEnd) {
        return FALSE;
    }
    ringPa.QuadPart = Dual->Device->VramPhysical.QuadPart + (LONGLONG)(ringMc - Dual->Device->VramMcBase);
    RingCtx->RingCpu = (volatile UCHAR *)MmMapIoSpaceEx(ringPa, OutRing->size_bytes,
                                                        PAGE_READWRITE | PAGE_NOCACHE);
    if (RingCtx->RingCpu == NULL) {
        return FALSE;
    }
    RingCtx->RingBytes = OutRing->size_bytes;
    return TRUE;
}

static void
PhxDmubCloseInbox1(_Inout_ PHX_DMUB_RING_CTX *RingCtx)
{
    if (RingCtx->RingCpu != NULL && RingCtx->RingBytes != 0u) {
        MmUnmapIoSpace((PVOID)RingCtx->RingCpu, RingCtx->RingBytes);
        RingCtx->RingCpu = NULL;
        RingCtx->RingBytes = 0u;
    }
}

#define PHX_PROBE_BIT_DENTIST    (1u << 0)
#define PHX_PROBE_BIT_GTIMER     (1u << 1)
#define PHX_PROBE_BIT_DMCUB_CNTL (1u << 2)
#define PHX_PROBE_BIT_SCRATCH0   (1u << 3)
#define PHX_PROBE_BIT_SCRATCH1   (1u << 4)
#define PHX_PROBE_BIT_SCRATCH14  (1u << 5)
#define PHX_PROBE_BIT_SCRATCH15  (1u << 6)
#define PHX_PROBE_BIT_CW4_BASE   (1u << 7)
#define PHX_PROBE_BIT_CW4_TOP    (1u << 8)
#define PHX_PROBE_BIT_CW4_OFF_LO (1u << 9)
#define PHX_PROBE_BIT_CW4_OFF_HI (1u << 10)
#define PHX_PROBE_BIT_IB1_BASE   (1u << 11)
#define PHX_PROBE_BIT_IB1_SIZE   (1u << 12)
#define PHX_PROBE_BIT_IB1_WPTR   (1u << 13)
#define PHX_PROBE_BIT_IB1_RPTR   (1u << 14)
#define PHX_PROBE_MC_REQ_MASK    (PHX_PROBE_BIT_CW4_BASE | PHX_PROBE_BIT_CW4_TOP | \
                                  PHX_PROBE_BIT_CW4_OFF_LO | PHX_PROBE_BIT_CW4_OFF_HI | \
                                  PHX_PROBE_BIT_IB1_BASE | PHX_PROBE_BIT_IB1_SIZE)

static void
PhxProbeReadOne(_In_ PHX_DUAL_KMD_CTX *IoCtx,
                BOOLEAN Seg1,
                uint32_t RegOff,
                uint32_t Bit,
                _Out_ uint32_t *OutVal,
                _Inout_ uint32_t *ReadOkMask)
{
    uint32_t val = 0u;
    int rc = Seg1 ? PhxDualKmdReadSeg1(IoCtx, RegOff, &val)
                  : PhxDualKmdReadSeg2(IoCtx, RegOff, &val);
    if (rc == 0 && val != 0xFFFFFFFFu) {
        *OutVal = val;
        *ReadOkMask |= Bit;
    } else {
        *OutVal = 0u;
    }
}

/* Read-only startup telemetry: DPREFCLK default, live DISPCLK divider, DCHUB
 * timer/refclk, DMUB state, CW4, and INBOX1 ring registers with per-register
 * read-success bitmask. Performs ZERO register writes. */
void
PhoenixDcn314LogNoCableProbe(_In_ const BC250_DEVICE *Device)
{
    const PHOENIX_KMD_STATE *kmd = (Device != NULL) ? (const PHOENIX_KMD_STATE *)Device->PhoenixKmd : NULL;
    const PHOENIX_DCN314_STATE *dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    PHX_DUAL_KMD_CTX ioCtx;
    uint32_t dentist = 0u, gtimer = 0u, dmubCntl = 0u;
    uint32_t scratch0 = 0u, scratch1 = 0u, scratch14 = 0u, scratch15 = 0u;
    uint32_t cw4Base = 0u, cw4Top = 0u, cw4OffLo = 0u, cw4OffHi = 0u;
    uint32_t ibBase = 0u, ibSize = 0u, ibWptr = 0u, ibRptr = 0u;
    uint32_t readOkMask = 0u;
    PHX_DCHUB_REFCLK_KHZ dchubClk;
    NagiPhxDmubInbox1 tmpRing;
    ULONGLONG ringMc = 0ULL;
    BOOLEAN mcValid = FALSE;

    if (Device == NULL || kmd == NULL || dcn == NULL || dcn->HwAccessLost) {
        return;
    }
    ioCtx.Device = (BC250_DEVICE *)Device;
    ioCtx.Kmd = (PHOENIX_KMD_STATE *)kmd;
    ioCtx.Dcn = (PHOENIX_DCN314_STATE *)dcn;

    PhxProbeReadOne(&ioCtx, TRUE, BC250_PHX_DCN314_DENTIST_DISPCLK_CNTL, PHX_PROBE_BIT_DENTIST, &dentist, &readOkMask);
    PhxProbeReadOne(&ioCtx, FALSE, BC250_PHX_DCN314_DCHUBBUB_GLOBAL_TIMER_CNTL, PHX_PROBE_BIT_GTIMER, &gtimer, &readOkMask);
    PhxProbeReadOne(&ioCtx, FALSE, BC250_PHX_DCN314_DMCUB_CNTL, PHX_PROBE_BIT_DMCUB_CNTL, &dmubCntl, &readOkMask);
    PhxProbeReadOne(&ioCtx, FALSE, BC250_PHX_DCN314_DMCUB_SCRATCH0, PHX_PROBE_BIT_SCRATCH0, &scratch0, &readOkMask);
    PhxProbeReadOne(&ioCtx, FALSE, BC250_PHX_DCN314_DMCUB_SCRATCH1, PHX_PROBE_BIT_SCRATCH1, &scratch1, &readOkMask);
    PhxProbeReadOne(&ioCtx, FALSE, BC250_PHX_DCN314_DMCUB_SCRATCH14, PHX_PROBE_BIT_SCRATCH14, &scratch14, &readOkMask);
    PhxProbeReadOne(&ioCtx, FALSE, BC250_PHX_DCN314_DMCUB_SCRATCH15, PHX_PROBE_BIT_SCRATCH15, &scratch15, &readOkMask);
    PhxProbeReadOne(&ioCtx, FALSE, BC250_PHX_DCN314_DMCUB_REGION3_CW4_BASE_ADDRESS, PHX_PROBE_BIT_CW4_BASE, &cw4Base, &readOkMask);
    PhxProbeReadOne(&ioCtx, FALSE, BC250_PHX_DCN314_DMCUB_REGION3_CW4_TOP_ADDRESS, PHX_PROBE_BIT_CW4_TOP, &cw4Top, &readOkMask);
    PhxProbeReadOne(&ioCtx, FALSE, BC250_PHX_DCN314_DMCUB_REGION3_CW4_OFFSET, PHX_PROBE_BIT_CW4_OFF_LO, &cw4OffLo, &readOkMask);
    PhxProbeReadOne(&ioCtx, FALSE, BC250_PHX_DCN314_DMCUB_REGION3_CW4_OFFSET_HIGH, PHX_PROBE_BIT_CW4_OFF_HI, &cw4OffHi, &readOkMask);
    PhxProbeReadOne(&ioCtx, FALSE, BC250_PHX_DCN314_DMCUB_INBOX1_BASE_ADDRESS, PHX_PROBE_BIT_IB1_BASE, &ibBase, &readOkMask);
    PhxProbeReadOne(&ioCtx, FALSE, BC250_PHX_DCN314_DMCUB_INBOX1_SIZE, PHX_PROBE_BIT_IB1_SIZE, &ibSize, &readOkMask);
    PhxProbeReadOne(&ioCtx, FALSE, BC250_PHX_DCN314_DMCUB_INBOX1_WPTR, PHX_PROBE_BIT_IB1_WPTR, &ibWptr, &readOkMask);
    PhxProbeReadOne(&ioCtx, FALSE, BC250_PHX_DCN314_DMCUB_INBOX1_RPTR, PHX_PROBE_BIT_IB1_RPTR, &ibRptr, &readOkMask);

    dchubClk.Khz = ((readOkMask & PHX_PROBE_BIT_GTIMER) != 0u)
                       ? PhxDchubRefclkFromGlobalTimer(gtimer).Khz
                       : 0u;
    RtlZeroMemory(&tmpRing, sizeof(tmpRing));
    tmpRing.dmcub_inbox1_base = ibBase;
    tmpRing.cw4_base_29 = cw4Base & PHX_DMUB_CW4_OFFSET_MASK;
    tmpRing.size_bytes = ibSize;
    tmpRing.initialized = 1u;
    if ((readOkMask & PHX_PROBE_MC_REQ_MASK) == PHX_PROBE_MC_REQ_MASK &&
        ibSize != 0u &&
        PhxDmubComputeInbox1Mc(&tmpRing, cw4Base, cw4Top, cw4OffLo, cw4OffHi, &ringMc)) {
        if (Device->VramEnabled && Device->VramLength != 0ULL &&
            ringMc >= Device->VramMcBase &&
            (ringMc + ibSize) >= ringMc &&
            (ringMc + ibSize) <= (Device->VramMcBase + Device->VramLength)) {
            mcValid = TRUE;
        }
    }

    GuardLog("phx-ext: probe dpref=%lu(def) dentist=0x%08X dchub=0x%08X (%u kHz) rmask=0x%X",
             dcn->DprefclkKhz, dentist, gtimer, dchubClk.Khz, readOkMask);
    GuardLog("phx-ext: probe dmub=0x%08X s0=0x%08X s1=0x%08X s14=0x%08X s15=0x%08X",
             dmubCntl, scratch0, scratch1, scratch14, scratch15);
    GuardLog("phx-ext: probe cw4 base=0x%08X top=0x%08X off=0x%08X_%08X",
             cw4Base, cw4Top, cw4OffHi, cw4OffLo);
    GuardLog("phx-ext: probe ib1 base=0x%08X sz=0x%X w=%u r=%u mc=0x%llX ok=%u",
             ibBase, ibSize, ibWptr, ibRptr, ringMc, mcValid ? 1u : 0u);
}

static int PhxDualKmdDmubDig1Tx(void *Ctx, const NagiPhxDmubDig1TransmitterCmd *Cmd)
{
    const PHX_DUAL_KMD_CTX *dual = (const PHX_DUAL_KMD_CTX *)Ctx;
    PHX_DMUB_RING_CTX rctx;
    NagiPhxDmubInboxIo io;
    NagiPhxDmubInbox1 ring;
    int rc;
    if (!PhxDmubOpenInbox1(dual, &rctx, &io, &ring)) return -1;
    rc = nagi_phx_dmub_vbios_dig1_transmitter_control(&ring, &io, Cmd);
    PhxDmubCloseInbox1(&rctx);
    return rc;
}

static int PhxDualKmdDmubQueryDpAlt(void *Ctx, uint8_t PhyId, NagiPhxDmubQueryDpAltReply *OutReply)
{
    const PHX_DUAL_KMD_CTX *dual = (const PHX_DUAL_KMD_CTX *)Ctx;
    PHX_DMUB_RING_CTX rctx;
    NagiPhxDmubInboxIo io;
    NagiPhxDmubInbox1 ring;
    int rc;
    if (!PhxDmubOpenInbox1(dual, &rctx, &io, &ring)) return -1;
    rc = nagi_phx_dmub_vbios_query_dp_alt(&ring, &io, PhyId, OutReply);
    PhxDmubCloseInbox1(&rctx);
    return rc;
}


/* ---- SMU MP1 VBIOSSMC Display Clocks & 2-Pipe DML 3.1.4 Callbacks --------- */

/* Program the 3 allow-listed DCN 3.1.4 SMU clocks (0x07 DCFCLK, 0x04 DISPCLK,
 * 0x06 DPPCLK with 100 MHz Linux floor; opcode 0x09 is NOT used) serialized
 * through dcn->SmuLock, notify DMUB CLK_MGR, and return actual MP1 rates so
 * phoenix_dcn314_dual.c can verify them against the DML plan. */
static int PhxDualKmdSmuSetClocks(void *Ctx,
                                  uint32_t DispclkKhz,
                                  uint32_t DcfclkKhz,
                                  uint32_t DppclkKhz,
                                  uint32_t *OutActualDispKhz,
                                  uint32_t *OutActualDcfKhz,
                                  uint32_t *OutActualDppKhz)
{
    const PHX_DUAL_KMD_CTX *dual = (const PHX_DUAL_KMD_CTX *)Ctx;
    ULONG reqDpp = (ULONG)((DppclkKhz < PHX_DUAL_MIN_DPPCLK_KHZ) ? PHX_DUAL_MIN_DPPCLK_KHZ : DppclkKhz);
    ULONG actDcf = 0u, actDisp = 0u, actDpp = 0u;
    PHX_DMUB_RING_CTX rctx;
    NagiPhxDmubInboxIo io;
    NagiPhxDmubInbox1 ring;
    NagiPhxDmubNotifyClocksCmd clkCmd;

    if (OutActualDispKhz != NULL) *OutActualDispKhz = 0u;
    if (OutActualDcfKhz != NULL) *OutActualDcfKhz = 0u;
    if (OutActualDppKhz != NULL) *OutActualDppKhz = 0u;
    if (dual == NULL || dual->Device == NULL) {
        return -1;
    }

    if (!NT_SUCCESS(PhoenixDcn314SmuSetHardMinDcfclkKhz(dual->Device, (ULONG)DcfclkKhz, &actDcf)) ||
        !NT_SUCCESS(PhoenixDcn314SmuSetDispclkKhz(dual->Device, (ULONG)DispclkKhz, &actDisp)) ||
        !NT_SUCCESS(PhoenixDcn314SmuSetDppclkKhz(dual->Device, reqDpp, &actDpp))) {
        return -1;
    }
    if (OutActualDispKhz != NULL) *OutActualDispKhz = (uint32_t)actDisp;
    if (OutActualDcfKhz != NULL) *OutActualDcfKhz = (uint32_t)actDcf;
    if (OutActualDppKhz != NULL) *OutActualDppKhz = (uint32_t)actDpp;

    if (PhxDmubOpenInbox1(dual, &rctx, &io, &ring)) {
        RtlZeroMemory(&clkCmd, sizeof(clkCmd));
        clkCmd.dispclk_khz = (uint32_t)actDisp;
        clkCmd.dppclk_khz = (uint32_t)actDpp;
        clkCmd.dcfclk_khz = (uint32_t)actDcf;
        clkCmd.dcfclk_deep_sleep_khz = (uint32_t)actDcf;
        (void)nagi_phx_dmub_clk_mgr_notify_clocks(&ring, &io, &clkCmd);
        PhxDmubCloseInbox1(&rctx);
    }
    return 0;
}

/* Compute 1-pipe or 2-pipe DML 3.1.4 RQ/DLG/TTU and return ALL pipes' regs
 * (Pipe 0 + Pipe 1) so phoenix_dcn314_dual.c verifies retained Pipe 0 compat. */
static int PhxDualKmdDmlCalcPipesRegs(void *Ctx,
                                      const NagiPhxDmlPipesIn *In,
                                      PHX_DCHUB_REFCLK_KHZ DchubRefclk,
                                      NagiPhxDmlPipesOut *Out,
                                      NagiPhxDmlRqDlgTtu *OutPipeRegs)
{
    size_t wsSize;
    void *ws;
    XSTATE_SAVE xsave;
    NagiPhxDmlRqDlgTtu *regs;
    NTSTATUS st;
    uint32_t i;
    int rc;
    UNREFERENCED_PARAMETER(Ctx);

    wsSize = nagi_phx_dml314_workspace_size();
    if (wsSize == 0u || In == NULL || Out == NULL || OutPipeRegs == NULL ||
        In->pipe_count == 0u || In->pipe_count > NAGI_PHX_DML_MAX_PIPES ||
        DchubRefclk.Khz < 10000u || DchubRefclk.Khz > 100000u) {
        return -1;
    }
    ws = ExAllocatePool2(POOL_FLAG_NON_PAGED, wsSize, PHOENIX_KMD_TAG);
    regs = (NagiPhxDmlRqDlgTtu *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                                 sizeof(*regs) * NAGI_PHX_DML_MAX_PIPES,
                                                 PHOENIX_KMD_TAG);
    if (ws == NULL || regs == NULL) {
        if (ws != NULL) ExFreePoolWithTag(ws, PHOENIX_KMD_TAG);
        if (regs != NULL) ExFreePoolWithTag(regs, PHOENIX_KMD_TAG);
        return -1;
    }
    RtlZeroMemory(&xsave, sizeof(xsave));
    st = KeSaveExtendedProcessorState(XSTATE_MASK_LEGACY_SSE, &xsave);
    if (!NT_SUCCESS(st)) {
        ExFreePoolWithTag(regs, PHOENIX_KMD_TAG);
        ExFreePoolWithTag(ws, PHOENIX_KMD_TAG);
        return -1;
    }
    rc = nagi_phx_dml314_calc_rq_dlg_ttu_pipes(ws, wsSize, In, DchubRefclk.Khz, Out, regs);
    KeRestoreExtendedProcessorState(&xsave);
    if (rc == 0) {
        for (i = 0u; i < In->pipe_count; i++) {
            OutPipeRegs[i] = regs[i];
        }
    }
    ExFreePoolWithTag(regs, PHOENIX_KMD_TAG);
    ExFreePoolWithTag(ws, PHOENIX_KMD_TAG);
    return rc;
}

static void
PhxDualKmdBuildOps(_In_ BC250_DEVICE *Device,
                   _In_ PHOENIX_KMD_STATE *Kmd,
                   _In_ PHOENIX_DCN314_STATE *Dcn,
                   ULONG AuxEngine,
                   _Out_ PHX_DUAL_KMD_CTX *IoCtx,
                   _Out_ PHX_DUAL_OPS *Ops)
{
    IoCtx->Device = Device;
    IoCtx->Kmd = Kmd;
    IoCtx->Dcn = Dcn;
    RtlZeroMemory(Ops, sizeof(*Ops));
    Ops->Ctx = IoCtx;
    Ops->ReadSeg1 = PhxDualKmdReadSeg1;
    Ops->WriteSeg1 = PhxDualKmdWriteSeg1;
    Ops->ReadSeg2 = PhxDualKmdReadSeg2;
    Ops->WriteSeg2 = PhxDualKmdWriteSeg2;
    Ops->ReadSeg3 = PhxDualKmdReadSeg3;
    Ops->WriteSeg3 = PhxDualKmdWriteSeg3;
    Ops->StallUs = PhxDualKmdStallUs;
    Ops->SmuSetClocks = PhxDualKmdSmuSetClocks;
    Ops->DmlCalcPipesRegs = PhxDualKmdDmlCalcPipesRegs;
    Ops->LinkOps.Ctx = IoCtx;
    Ops->LinkOps.ReadSeg1 = PhxDualKmdReadSeg1;
    Ops->LinkOps.WriteSeg1 = PhxDualKmdWriteSeg1;
    Ops->LinkOps.ReadSeg2 = PhxDualKmdReadSeg2;
    Ops->LinkOps.WriteSeg2 = PhxDualKmdWriteSeg2;
    Ops->LinkOps.StallUs = PhxDualKmdStallUs;
    Ops->LinkOps.SleepUs = PhxDualKmdSleepUs;
    Ops->LinkOps.DmubDig1Transmitter = PhxDualKmdDmubDig1Tx;
    Ops->LinkOps.DmubQueryDpAlt = PhxDualKmdDmubQueryDpAlt;
    if (AuxEngine < PHX_DDC_ENGINES) {
        Ops->LinkOps.AuxPath = &Dcn->AuxPaths[AuxEngine];
    }
    Ops->LinkProbe = PhxExtLinkProbe;
    Ops->LinkEnable = PhxExtLinkEnable;
    Ops->LinkDisable = PhxExtLinkDisable;
    Ops->LinkHandleHpd = PhxExtLinkHandleHpd;
}

/* ---- VFCT External Port Mapping & EDID Timing Helpers --------------------- */

/* Map ATOM encoder object ID (Linux link_factory.c:352-377) to UNIPHY index 0..4. */
static BOOLEAN
PhxDualKmdEncoderToPhy(uint16_t EncoderObj, _Out_ uint32_t *OutIdx)
{
    uint32_t objId = (uint32_t)(EncoderObj & 0x00FFu);
    uint32_t enumId = (uint32_t)((EncoderObj >> 8) & 0x0007u);
    if (objId == 0x1Eu && (enumId == 1u || enumId == 2u)) {
        *OutIdx = enumId - 1u; /* UNIPHY_A = 0, UNIPHY_B = 1 */
        return TRUE;
    }
    if (objId == 0x20u && (enumId == 1u || enumId == 2u)) {
        *OutIdx = 2u + (enumId - 1u); /* UNIPHY_C = 2, UNIPHY_D = 3 */
        return TRUE;
    }
    if (objId == 0x21u && enumId == 1u) {
        *OutIdx = 4u; /* UNIPHY_E = 4 */
        return TRUE;
    }
    return FALSE;
}

static BOOLEAN
PhxDualKmdResolvePortByHpd(_In_ const PHOENIX_KMD_STATE *Kmd,
                           ULONG HpdEngine,
                           _Out_ PHX_EXT_LINK_PORT *OutPort)
{
    unsigned i;
    RtlZeroMemory(OutPort, sizeof(*OutPort));
    if (Kmd == NULL || Kmd->DisplayPortsStatus != BC250_ATOM_OK ||
        HpdEngine == 0u || HpdEngine >= PHX_DDC_ENGINES) {
        return FALSE;
    }
    for (i = 1u; i < Kmd->DisplayPorts.Count && i < PHX_DDC_ENGINES; i++) {
        const PHX_PORT *p = &Kmd->DisplayPorts.Items[i];
        PHX_PORT_ROUTE route;
        uint32_t phyIdx = 0u;
        uint32_t encObjId = (uint32_t)(p->Encoder & 0x00FFu);
        uint32_t connObjId = (uint32_t)(p->Connector & 0x00FFu);
        if (!Phx314ResolvePins(p, &route) || route.HpdEngine != HpdEngine) {
            continue;
        }
        /* Fail closed on USB4 DPIA connectors (ATOM encoder 0x24 / connector 0x1B). */
        if (encObjId == 0x24u || connObjId == 0x1Bu) {
            OutPort->IsUsb4Dpia = 1u;
            return FALSE;
        }
        if (!PhxDualKmdEncoderToPhy(p->Encoder, &phyIdx) || phyIdx == 0u ||
            phyIdx >= BC250_PHX_DCN314_DIG_COUNT || route.AuxEngine == 0u ||
            route.AuxEngine >= PHX_DDC_ENGINES) {
            continue;
        }
        OutPort->PhyId = phyIdx;
        OutPort->DigBeIndex = phyIdx;
        OutPort->StreamEncIndex = 1u; /* Dedicated Pipe 1 / OTG 1 stream encoder */
        OutPort->OtgIndex = 1u;
        OutPort->AuxEngine = route.AuxEngine;
        OutPort->HpdEngine = route.HpdEngine;
        OutPort->ConnectorObjId = connObjId;
        OutPort->EncoderObjId = encObjId;
        OutPort->EncoderCaps = p->HasCaps ? p->EncoderCaps : 0u;
        OutPort->IsUsb4Dpia = 0u;
        OutPort->MaxLanes = 4u;
        return TRUE;
    }
    return FALSE;
}

static void
PhxDualKmdFillSignalFromTarget(_In_ const BC250_TARGET_TIMING *T,
                               _Out_ D3DKMDT_VIDEO_SIGNAL_INFO *Sig)
{
    ULONGLONG totalH = (ULONGLONG)T->HActive + (ULONGLONG)T->HBlank;
    ULONGLONG totalV = (ULONGLONG)T->VActive + (ULONGLONG)T->VBlank;
    ULONGLONG pclkHz = (ULONGLONG)T->PixelClockKhz * 1000ULL;

    RtlZeroMemory(Sig, sizeof(*Sig));
    Sig->VideoStandard = D3DKMDT_VSS_OTHER;
    Sig->TotalSize.cx = (UINT)totalH;
    Sig->TotalSize.cy = (UINT)totalV;
    Sig->ActiveSize.cx = (UINT)T->HActive;
    Sig->ActiveSize.cy = (UINT)T->VActive;
    Sig->PixelRate = (SIZE_T)pclkHz;
    Sig->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
    if (totalH > 0ULL && totalV > 0ULL) {
        Sig->HSyncFreq.Numerator = (UINT)min(pclkHz, (ULONGLONG)MAXUINT);
        Sig->HSyncFreq.Denominator = (UINT)totalH;
        Sig->VSyncFreq.Numerator = (UINT)min(pclkHz, (ULONGLONG)MAXUINT);
        Sig->VSyncFreq.Denominator = (UINT)min(totalH * totalV, (ULONGLONG)MAXUINT);
    }
}

static void
PhxDualKmdTargetToExtTiming(_In_ const PHOENIX_DCN314_STATE *Dcn,
                            _In_ const BC250_TARGET_TIMING *T,
                            _Out_ PHX_EXT_LINK_TIMING *Out)
{
    RtlZeroMemory(Out, sizeof(*Out));
    Out->PixelClockKhz = (uint32_t)T->PixelClockKhz;
    Out->DpDtoRefclkKhz = (Dcn != NULL && Dcn->DprefclkKhz != 0u)
                              ? (uint32_t)Dcn->DprefclkKhz
                              : BC250_PHX_DCN314_DEFAULT_DPREFCLK_KHZ;
    Out->HActive = (uint32_t)T->HActive;
    Out->VActive = (uint32_t)T->VActive;
    Out->HTotal = (uint32_t)(T->HActive + T->HBlank);
    Out->VTotal = (uint32_t)(T->VActive + T->VBlank);
    Out->HBlankEnd = (uint32_t)(T->HBlank - T->HSyncOffset);
    Out->HBlankStart = Out->HBlankEnd + Out->HActive;
    Out->VBlankEnd = (uint32_t)(T->VBlank - T->VSyncOffset);
    Out->VBlankStart = Out->VBlankEnd + Out->VActive;
    Out->HSyncWidth = (uint32_t)T->HSyncWidth;
    Out->VSyncWidth = (uint32_t)T->VSyncWidth;
    Out->Bpc = 8u;
    Out->HSyncPolNeg = ((T->Flags & 0x02u) == 0u) ? 1u : 0u;
    Out->VSyncPolNeg = ((T->Flags & 0x04u) == 0u) ? 1u : 0u;
}

static BOOLEAN
PhxDualKmdAckHpdEngine(_In_ const PHX_DUAL_KMD_CTX *Io,
                       ULONG HpdIdx,
                       BOOLEAN LongEvent,
                       BOOLEAN RxEvent,
                       _Out_opt_ BOOLEAN *OutSense)
{
    const ULONG stReg = BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS + HpdIdx * BC250_PHX_DCN314_HPD_STRIDE;
    const ULONG ctlReg = BC250_PHX_DCN314_HPD0_DC_HPD_INT_CONTROL + HpdIdx * BC250_PHX_DCN314_HPD_STRIDE;
    uint32_t stVal = 0u, ctlVal = 0u;
    BOOLEAN sense;

    if (OutSense != NULL) *OutSense = FALSE;
    // A failed sense read is not a disconnect. Never reprogram polarity from an invalid sample.
    if (PhxDualKmdReadSeg2((void *)Io, stReg, &stVal) != 0 || stVal == 0xFFFFFFFFu) return FALSE;
    sense = (stVal & BC250_PHX_DCN314_HPD_SENSE_DELAYED_MASK) != 0u;
    if (OutSense != NULL) *OutSense = sense;
    if (PhxDualKmdReadSeg2((void *)Io, ctlReg, &ctlVal) != 0 || ctlVal == 0xFFFFFFFFu) {
        return FALSE;
    }
    /* Linux irq_service.c:195-215: ack then flip polarity to prevent level IRQ storm. */
    if (LongEvent) {
        (void)PhxDualKmdWriteSeg2((void *)Io, ctlReg, ctlVal | BC250_PHX_DCN314_HPD_INT_ACK_MASK);
        if (PhxDualKmdReadSeg2((void *)Io, ctlReg, &ctlVal) == 0 && ctlVal != 0xFFFFFFFFu) {
            if (sense) {
                ctlVal &= ~BC250_PHX_DCN314_HPD_INT_POLARITY_MASK;
            } else {
                ctlVal |= BC250_PHX_DCN314_HPD_INT_POLARITY_MASK;
            }
            (void)PhxDualKmdWriteSeg2((void *)Io, ctlReg, ctlVal);
        }
    }
    if (RxEvent && PhxDualKmdReadSeg2((void *)Io, ctlReg, &ctlVal) == 0 && ctlVal != 0xFFFFFFFFu) {
        (void)PhxDualKmdWriteSeg2((void *)Io, ctlReg, ctlVal | BC250_PHX_DCN314_HPD_RX_INT_ACK_MASK);
    }
    return TRUE;
}

static BOOLEAN
PhxDualKmdProbeExternalPort(_Inout_ BC250_DEVICE *Device,
                            _In_ PHOENIX_KMD_STATE *Kmd,
                            _Inout_ PHOENIX_DCN314_STATE *Dcn,
                            ULONG HpdEngine)
{
    PHX_EXT_LINK_PORT port;
    PHX_DUAL_KMD_CTX ioCtx;
    PHX_DUAL_OPS ops;
    PHX_EXT_LINK_SINK *sink;
    BC250_EDID_INFO *edidInfo;
    PHX_EXT_LINK_RESULT lres;

    if (!PhxDualKmdResolvePortByHpd(Kmd, HpdEngine, &port)) {
        return FALSE;
    }
    PhxDualKmdBuildOps(Device, Kmd, Dcn, port.AuxEngine, &ioCtx, &ops);
    sink = (PHX_EXT_LINK_SINK *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*sink), PHOENIX_KMD_TAG);
    edidInfo = (BC250_EDID_INFO *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*edidInfo), PHOENIX_KMD_TAG);
    if (sink == NULL || edidInfo == NULL) {
        if (sink != NULL) ExFreePoolWithTag(sink, PHOENIX_KMD_TAG);
        if (edidInfo != NULL) ExFreePoolWithTag(edidInfo, PHOENIX_KMD_TAG);
        return FALSE;
    }
    RtlZeroMemory(sink, sizeof(*sink));
    RtlZeroMemory(edidInfo, sizeof(*edidInfo));

    lres = ops.LinkProbe(&ops.LinkOps, &port, sink, edidInfo);
    if (lres.Status != PHX_EXT_LINK_OK || !sink->EdidValid || edidInfo->TargetCount == 0u) {
        GuardLog("phx-ext: HPD%lu AUX%lu probe failed st=%d stage=%u det=%u edid=%u targets=%lu",
                 HpdEngine, (ULONG)port.AuxEngine, lres.Status, (ULONG)lres.Stage, lres.Detail,
                 sink->EdidValid, edidInfo->TargetCount);
        ExFreePoolWithTag(edidInfo, PHOENIX_KMD_TAG);
        ExFreePoolWithTag(sink, PHOENIX_KMD_TAG);
        return FALSE;
    }
    if (sink->AltInfo.ClampedMaxLanes > 0u && sink->AltInfo.ClampedMaxLanes < port.MaxLanes) {
        port.MaxLanes = sink->AltInfo.ClampedMaxLanes;
    }

    PhxDualKmdExtLock(Dcn);
    if (Dcn->HwAccessLost ||
        InterlockedCompareExchange(&Dcn->HpdClosing, 0L, 0L) != 0L ||
        !PhxDualKmdTransitionStateLocked(Dcn, PHX_EXT_STATE_BIT(PHX_EXT_STATE_IDLE),
                                         PHX_EXT_STATE_CONNECTED)) {
        PhxDualKmdExtUnlock(Dcn);
        ExFreePoolWithTag(edidInfo, PHOENIX_KMD_TAG);
        ExFreePoolWithTag(sink, PHOENIX_KMD_TAG);
        return FALSE;
    }
    Dcn->ExtPipe.Port = port;
    Dcn->ExtPipe.Sink = *sink;
    Dcn->ExtPipe.LastLinkResult = lres;
    Dcn->ExtPipe.EdidBytes = min(sink->EdidBytes, (uint32_t)sizeof(Dcn->ExtPipe.Edid));
    RtlCopyMemory(Dcn->ExtPipe.Edid, sink->Edid, Dcn->ExtPipe.EdidBytes);
    Dcn->ExtEdidInfo = *edidInfo;
    Dcn->ExtEdidParsed = TRUE;
    PhxDualKmdTargetToExtTiming(Dcn, &edidInfo->Targets[0], &Dcn->ExtPipe.Timing);
    InterlockedIncrement(&Dcn->ExtRouteGen);
    PhxDualKmdExtUnlock(Dcn);

    GuardLog("phx-ext: HPD%lu AUX%lu probed DPCD=%02X lanes=%u rate=%u edid=%uB modes=%lu pref=%lux%lu",
             HpdEngine, (ULONG)port.AuxEngine, sink->DpcdRev, sink->MaxLaneCount, sink->MaxLinkRate,
             Dcn->ExtPipe.EdidBytes, edidInfo->TargetCount,
             edidInfo->Targets[0].HActive, edidInfo->Targets[0].VActive);
    ExFreePoolWithTag(edidInfo, PHOENIX_KMD_TAG);
    ExFreePoolWithTag(sink, PHOENIX_KMD_TAG);
    return TRUE;
}

/* ---- Strict Mode Matcher, Panel DML Builder & Shared Locked Teardown ------ */

static BOOLEAN
PhxDualKmdMatchTargetTimingStrict(_In_ const PHOENIX_DCN314_STATE *Dcn,
                                  _In_opt_ const D3DKMDT_VIDEO_SIGNAL_INFO *Signal,
                                  ULONG Width,
                                  ULONG Height,
                                  _Out_ PHX_EXT_LINK_TIMING *OutTiming)
{
    ULONG i;
    RtlZeroMemory(OutTiming, sizeof(*OutTiming));
    if (Dcn == NULL || !Dcn->ExtEdidParsed || Dcn->ExtEdidInfo.TargetCount == 0u) {
        return FALSE;
    }
    for (i = 0u; i < Dcn->ExtEdidInfo.TargetCount; i++) {
        const BC250_TARGET_TIMING *t = &Dcn->ExtEdidInfo.Targets[i];
        const ULONG totH = (ULONG)(t->HActive + t->HBlank);
        const ULONG totV = (ULONG)(t->VActive + t->VBlank);
        const ULONGLONG pclkHz = (ULONGLONG)t->PixelClockKhz * 1000ULL;

        if (Width != 0u && (t->HActive != Width || t->VActive != Height)) {
            continue;
        }
        if (Signal != NULL) {
            if (Signal->ActiveSize.cx != 0u &&
                (Signal->ActiveSize.cx != t->HActive || Signal->ActiveSize.cy != t->VActive)) {
                continue;
            }
            if (Signal->TotalSize.cx != 0u && Signal->TotalSize.cy != 0u &&
                (Signal->TotalSize.cx != totH || Signal->TotalSize.cy != totV)) {
                continue;
            }
            if (Signal->PixelRate != 0u && (ULONGLONG)Signal->PixelRate != pclkHz) {
                continue;
            }
        }
        PhxDualKmdTargetToExtTiming(Dcn, t, OutTiming);
        return TRUE;
    }
    /* Strict H1 rule: NEVER fall back to dimension-only match. */
    return FALSE;
}

static BOOLEAN
PhxDualKmdHasExactTiming(_In_ const PHOENIX_DCN314_STATE *Dcn,
                         _In_ const PHX_EXT_LINK_TIMING *Timing)
{
    ULONG i;
    if (Dcn == NULL || Timing == NULL || !Dcn->ExtEdidParsed) {
        return FALSE;
    }
    for (i = 0u; i < Dcn->ExtEdidInfo.TargetCount; i++) {
        PHX_EXT_LINK_TIMING cand;
        PhxDualKmdTargetToExtTiming(Dcn, &Dcn->ExtEdidInfo.Targets[i], &cand);
        if (PhxDualTimingEquals(&cand, Timing)) {
            return TRUE;
        }
    }
    return FALSE;
}

static void
PhxDualKmdBuildPanelDml(_In_ const PHOENIX_DCN314_STATE *Dcn,
                        _In_ const PHX_DUAL_KMD_CTX *IoCtx,
                        _Out_ NagiPhxDmlModeIn *OutPanel)
{
    uint32_t hBlankReg = 0u, vBlankReg = 0u;
    ULONG pitchBytes;

    RtlZeroMemory(OutPanel, sizeof(*OutPanel));
    if (Dcn->RefreshModeCount > 0u &&
        Dcn->ActiveRefreshIndex < Dcn->RefreshModeCount &&
        Dcn->ActiveRefreshIndex < PHOENIX_DCN314_MAX_REFRESH_MODES) {
        const PHOENIX_DCN314_REFRESH_MODE *m = &Dcn->RefreshTimings[Dcn->ActiveRefreshIndex];
        OutPanel->h_active = (uint32_t)m->HActive;
        OutPanel->v_active = (uint32_t)m->VActive;
        OutPanel->h_total = (uint32_t)m->HTotal;
        OutPanel->v_total = (uint32_t)m->VTotal;
        OutPanel->h_sync_width = (uint32_t)m->HSyncWidth;
        OutPanel->v_sync_width = (uint32_t)m->VSyncWidth;
        OutPanel->pixel_clock_khz = (m->PixelClockKhz != 0u)
                                        ? (uint32_t)m->PixelClockKhz
                                        : (uint32_t)((m->PixelRateHz + 500ULL) / 1000ULL);
        OutPanel->h_blank_end = (m->HBlank >= m->HSyncOffset && m->HSyncOffset > 0u)
                                    ? (uint32_t)(m->HBlank - m->HSyncOffset)
                                    : 0u;
        OutPanel->h_blank_start = OutPanel->h_blank_end + OutPanel->h_active;
        OutPanel->v_blank_end = (m->VBlank >= m->VSyncOffset && m->VSyncOffset > 0u)
                                    ? (uint32_t)(m->VBlank - m->VSyncOffset)
                                    : 0u;
        OutPanel->v_blank_start = OutPanel->v_blank_end + OutPanel->v_active;
    } else {
        OutPanel->h_active = Dcn->OtgTiming.HActive;
        OutPanel->v_active = Dcn->OtgTiming.VActive;
        OutPanel->h_total = Dcn->OtgTiming.HTotal;
        OutPanel->v_total = Dcn->OtgTiming.VTotal;
        OutPanel->h_sync_width = Dcn->OtgTiming.HSyncWidth;
        OutPanel->v_sync_width = Dcn->OtgTiming.VSyncWidth;
        OutPanel->pixel_clock_khz = (uint32_t)((Dcn->BasePixelHz + 500ULL) / 1000ULL);
    }

    /* Prefer live OTG0 blanking bounds when readable (matches phoenix_dcn314.c:3484). */
    if (PhxDualKmdReadSeg2((void *)IoCtx, BC250_PHX_DCN314_OTG0_H_BLANK_START_END, &hBlankReg) == 0 &&
        hBlankReg != 0xFFFFFFFFu &&
        PhxDualKmdReadSeg2((void *)IoCtx, BC250_PHX_DCN314_OTG0_V_BLANK_START_END, &vBlankReg) == 0 &&
        vBlankReg != 0xFFFFFFFFu) {
        OutPanel->h_blank_start = (hBlankReg & BC250_PHX_DCN314_OTG_H_BLANK_START_MASK) >>
                                  BC250_PHX_DCN314_OTG_H_BLANK_START_SHIFT;
        OutPanel->h_blank_end = (hBlankReg & BC250_PHX_DCN314_OTG_H_BLANK_END_MASK) >>
                                BC250_PHX_DCN314_OTG_H_BLANK_END_SHIFT;
        OutPanel->v_blank_start = (vBlankReg & BC250_PHX_DCN314_OTG_V_BLANK_START_MASK) >>
                                  BC250_PHX_DCN314_OTG_V_BLANK_START_SHIFT;
        OutPanel->v_blank_end = (vBlankReg & BC250_PHX_DCN314_OTG_V_BLANK_END_MASK) >>
                                BC250_PHX_DCN314_OTG_V_BLANK_END_SHIFT;
    }

    pitchBytes = (Dcn->CurrentPitchBytes != 0u) ? Dcn->CurrentPitchBytes : Dcn->GopPitchBytes;
    OutPanel->pitch_pixels = (pitchBytes != 0u) ? (uint32_t)(pitchBytes / 4u) : OutPanel->h_active;
    OutPanel->bpp = 32u;
    OutPanel->rotation_deg = 0u;
    OutPanel->dram_channels = 4u;
    OutPanel->dram_width_bits = 32u;
    OutPanel->output_type = NAGI_PHX_DML_OUT_EDP;
}

/* Read-only startup probe of live Pipe 0 GOP-owned registers (VSTARTUP,
 * DPPCLK0_DTO, ARB watermarks) and 1-pipe DML compatibility check. Performs
 * ZERO register writes. */
void
PhoenixDcn314LogPipe0StartupDiag(_In_ const BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd = (Device != NULL) ? (PHOENIX_KMD_STATE *)Device->PhoenixKmd : NULL;
    PHOENIX_DCN314_STATE *dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    PHX_DUAL_KMD_CTX ioCtx;
    PHX_DUAL_OPS ops;
    NagiPhxDmlModeIn panelDml;
    PHX_DUAL_COMPAT_DIAG diag;
    PHX_DCHUB_REFCLK_KHZ dchubClk;
    uint32_t gtimer = 0u;
    int rc;

    if (Device == NULL || kmd == NULL || dcn == NULL || dcn->HwAccessLost) {
        return;
    }
    PhxDualKmdBuildOps((BC250_DEVICE *)Device, kmd, dcn, PHX_DDC_ENGINES, &ioCtx, &ops);
    if (PhxDualKmdReadSeg2(&ioCtx, BC250_PHX_DCN314_DCHUBBUB_GLOBAL_TIMER_CNTL, &gtimer) != 0 ||
        gtimer == 0xFFFFFFFFu) {
        gtimer = 0u;
    }
    dchubClk = PhxDchubRefclkFromGlobalTimer(gtimer);
    PhxDualKmdBuildPanelDml(dcn, &ioCtx, &panelDml);
    rc = PhxDualProbePipe0Compat(&ops, dchubClk, &panelDml, &diag);

    GuardLog("phx-ext: probe pipe0 vstart=0x%08X(%u) dto=0x%08X/0x%08X wm=%u:0x%08X/0x%08X",
             diag.VstartupRaw, diag.VstartupLive, diag.DtoCtrl, diag.Dto0Param,
             diag.WmSel, diag.UrgWm, diag.DramWm);
    GuardLog("phx-ext: probe pipe0 compat rc=%d check=%.24s live=0x%X req=0x%X dpp=%u/%u vstart_req=%u",
             rc, PhxDualCompatReasonName(diag.Reason), diag.LiveVal, diag.ReqVal,
             diag.BaseDppclkKhz, diag.Pipe0DppclkKhz, diag.VstartupReq);
}

static void
PhxDualKmdSeedPanelRoute(_In_ const PHOENIX_DCN314_STATE *Dcn,
                         _In_ const PHX_DUAL_KMD_CTX *IoCtx,
                         _Inout_ PHX_EXT_PIPE *Pipe)
{
    uint32_t det0Reg = 0u, liveDet0 = 3u;
    PHX_ROUTE_DESC panelDesc;

    if (PhxDualKmdReadSeg2((void *)IoCtx, BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL, &det0Reg) == 0 &&
        det0Reg != 0xFFFFFFFFu) {
        uint32_t d = (det0Reg & BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_MASK) >>
                     BC250_PHX_DCN314_DCHUBBUB_DET_SIZE_CURRENT_SHIFT;
        if (d >= 1u && d <= PHX_ROUTE_MAX_PER_PIPE_DET) {
            liveDet0 = d;
        }
    }
    RtlZeroMemory(&Pipe->Routes, sizeof(Pipe->Routes));
    RtlZeroMemory(&panelDesc, sizeof(panelDesc));
    panelDesc.TargetId = BC250_DISPLAY_FIRST_UID;
    panelDesc.SourceId = 0u;
    panelDesc.IsPanel = 1u;
    panelDesc.DetSegments = liveDet0;
    panelDesc.PixelClockKhz = (uint32_t)((Dcn->BasePixelHz + 500ULL) / 1000ULL);
    panelDesc.BandwidthKbps = (uint64_t)panelDesc.PixelClockKhz * 4ULL;
    panelDesc.DioOutputType = PHX_DIO_DIRECT;
    (void)PhxRouteSeedLivePanel(&Pipe->Routes, 0u, &panelDesc, 0u, 0u, 0u);
}

static NTSTATUS
PhxDualKmdTeardownPipe1Hw(_Inout_ BC250_DEVICE *Device,
                          _In_ PHOENIX_KMD_STATE *Kmd,
                          _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    if (Dcn->HwAccessLost) {
        if (PhxDualKmdTransitionStateLocked(Dcn, PHX_EXT_STATE_BIT(PHX_EXT_STATE_ACTIVE),
                                            PHX_EXT_STATE_CONNECTED)) {
            Dcn->ExtPipe.ActiveStageMask = 0u;
        }
        return STATUS_SUCCESS;
    }
    if (Dcn->ExtPipe.State == PHX_EXT_STATE_ACTIVE || Dcn->ExtPipe.ActiveStageMask != 0u) {
        PHX_DUAL_KMD_CTX ioCtx;
        PHX_DUAL_OPS ops;
        PhxDualKmdBuildOps(Device, Kmd, Dcn, Dcn->ExtPipe.Port.AuxEngine, &ioCtx, &ops);
        if (PhxDualTeardownPipe1(&ops, &Dcn->ExtPipe) != PHX_DUAL_OK) {
            return STATUS_DEVICE_HARDWARE_ERROR;
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
PhxDualKmdFirstErr(NTSTATUS Current, NTSTATUS Candidate)
{
    return NT_SUCCESS(Current) ? Candidate : Current;
}

static NTSTATUS
PhxDualKmdStopOtg1ForTeardownLocked(_Inout_ BC250_DEVICE *Device,
                                    BOOLEAN PreserveOtgBinding)
{
    NTSTATUS firstErr = STATUS_SUCCESS;
    if (Bc250OtgIsBound(&Device->Otg[1])) {
        if (PreserveOtgBinding) {
            return WddmOtgPauseForRecommitChecked(Device, 1u, NULL);
        }
        firstErr = PhxDualKmdFirstErr(firstErr, WddmOtgSetRunningChecked(Device, 1u, FALSE, NULL));
        return PhxDualKmdFirstErr(firstErr, WddmDetachOtgChecked(Device, 1u, NULL, NULL));
    }
    (void)InterlockedAnd(&Device->OtgActiveMask, ~2L);
    return STATUS_SUCCESS;
}

/* Clear stale external D0 retry state strictly under ExtPipeLock.
 * Restore Target 1 logical DPMS only when RestoreDriverDpms is TRUE and
 * ExtD0RetryState was non-zero (driver-initiated rollback on failed D0);
 * explicit OS D3 always clears ExtD0RetryState to 0L under ExtPipeLock and
 * is never overridden. */
static void
PhxDualKmdResetExternalD0Retry(_Inout_ BC250_DEVICE *Device,
                               _Inout_ PHOENIX_DCN314_STATE *Dcn,
                               BOOLEAN RestoreDriverDpms)
{
    const LONG prevRetry = InterlockedExchange(&Dcn->ExtD0RetryState, 0L);
    Dcn->ExtD0LastError = STATUS_SUCCESS;
    if (RestoreDriverDpms && prevRetry != 0L) {
        Bc250DisplayTargetSetDpms(&Device->DisplayLifecycle, 1ul, 1);
    }
}

/* Shared teardown executed strictly under ExtPipeLock (PASSIVE_LEVEL).
 * Keeps FAULT terminal with zero hardware MMIO, propagates the first failure
 * from stop / VSync sync / HW teardown / detach, and advances ExtRouteGen. */
static NTSTATUS
PhxDualKmdTeardownLocked(_Inout_ BC250_DEVICE *Device,
                         _In_ PHOENIX_KMD_STATE *Kmd,
                         _Inout_ PHOENIX_DCN314_STATE *Dcn,
                         BOOLEAN ClearConnection,
                         BOOLEAN PreserveOtgBinding)
{
    NTSTATUS firstErr = STATUS_SUCCESS;
    BOOLEAN touched = FALSE;

    if (Dcn->ExtPipe.State == PHX_EXT_STATE_FAULT) {
        if (Bc250OtgIsBound(&Device->Otg[1])) {
            (void)WddmOtgSetRunningChecked(Device, 1u, FALSE, NULL);
            (void)WddmDetachOtgChecked(Device, 1u, NULL, NULL);
        } else {
            (void)InterlockedAnd(&Device->OtgActiveMask, ~2L);
        }
        if (ClearConnection) {
            Dcn->ExtPipe.EdidBytes = 0u;
            Dcn->ExtEdidParsed = FALSE;
        }
        PhxDualKmdResetExternalD0Retry(Device, Dcn, FALSE);
        return STATUS_DEVICE_HARDWARE_ERROR;
    }

    if (Dcn->ExtPipe.State == PHX_EXT_STATE_ACTIVE ||
        Dcn->ExtPipe.ActiveStageMask != 0u ||
        Bc250OtgIsBound(&Device->Otg[1])) {
        touched = TRUE;
        firstErr = PhxDualKmdFirstErr(firstErr,
                                      PhxDualKmdStopOtg1ForTeardownLocked(Device, PreserveOtgBinding));
        /* Reconcile VSync IRQ AFTER OTG1 is stopped/unbound and
         * BEFORE PhxDualTeardownPipe1 stops OTG1 and disables Pipe 1 clocks. */
        if (!Dcn->HwAccessLost) {
            firstErr = PhxDualKmdFirstErr(firstErr, PhoenixDcn314VsyncReconcile(Device));
        }
        firstErr = PhxDualKmdFirstErr(firstErr, PhxDualKmdTeardownPipe1Hw(Device, Kmd, Dcn));
        InterlockedIncrement(&Dcn->ExtRouteGen);
    }

    if (ClearConnection) {
        const ULONG clearMask = PHX_EXT_STATE_BIT(PHX_EXT_STATE_IDLE) |
                                PHX_EXT_STATE_BIT(PHX_EXT_STATE_CONNECTED) |
                                PHX_EXT_STATE_BIT(PHX_EXT_STATE_ACTIVE);
        (void)PhxDualKmdTransitionStateLocked(Dcn, clearMask, PHX_EXT_STATE_IDLE);
        Dcn->ExtPipe.EdidBytes = 0u;
        Dcn->ExtEdidParsed = FALSE;
        InterlockedIncrement(&Dcn->ExtRouteGen);
    }
    if (touched || ClearConnection) {
        PhxDualKmdResetExternalD0Retry(
            Device, Dcn, (Dcn->ExtPipe.State != PHX_EXT_STATE_FAULT) ? TRUE : FALSE);
    }

    if (touched) {
        GuardLog("phx-ext: pipe1 teardown st=0x%08X clear=%u state=%u gen=%ld (pipe0 untouched)",
                 (ULONG)firstErr, ClearConnection ? 1u : 0u, (ULONG)Dcn->ExtPipe.State,
                 InterlockedCompareExchange(&Dcn->ExtRouteGen, 0L, 0L));
    }
    return firstErr;
}

/* ---- Public Entry Points (Query, Commit, Teardown, Flip, Readback, HPD) --- */

BOOLEAN
PhoenixDcn314ExternalConnected(_In_ const BC250_DEVICE *Device)
{
    const PHOENIX_KMD_STATE *kmd = (Device != NULL) ? (const PHOENIX_KMD_STATE *)Device->PhoenixKmd : NULL;
    const PHOENIX_DCN314_STATE *dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    if (dcn == NULL || !dcn->Initialized || dcn->HwAccessLost) {
        return FALSE;
    }
    return (dcn->ExtPipe.State == PHX_EXT_STATE_CONNECTED ||
            dcn->ExtPipe.State == PHX_EXT_STATE_ACTIVE) ? TRUE : FALSE;
}

ULONG
PhoenixDcn314QueryExternalModeCount(_In_ const BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd = (Device != NULL) ? (PHOENIX_KMD_STATE *)Device->PhoenixKmd : NULL;
    PHOENIX_DCN314_STATE *dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    ULONG count = 0u;

    if (dcn == NULL || !dcn->Initialized || dcn->HwAccessLost) {
        return 0u;
    }
    PhxDualKmdExtLock(dcn);
    if (!dcn->HwAccessLost && dcn->ExtEdidParsed &&
        (dcn->ExtPipe.State == PHX_EXT_STATE_CONNECTED || dcn->ExtPipe.State == PHX_EXT_STATE_ACTIVE)) {
        count = (ULONG)dcn->ExtEdidInfo.TargetCount;
    }
    PhxDualKmdExtUnlock(dcn);
    return count;
}

BOOLEAN
PhoenixDcn314QueryExternalMode(_In_ const BC250_DEVICE *Device,
                               ULONG Index,
                               _Out_ D3DKMDT_VIDEO_SIGNAL_INFO *OutSignal,
                               _Out_opt_ ULONG *OutWidth,
                               _Out_opt_ ULONG *OutHeight)
{
    PHOENIX_KMD_STATE *kmd = (Device != NULL) ? (PHOENIX_KMD_STATE *)Device->PhoenixKmd : NULL;
    PHOENIX_DCN314_STATE *dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    BOOLEAN ok = FALSE;

    if (OutSignal == NULL || dcn == NULL || !dcn->Initialized || dcn->HwAccessLost) {
        return FALSE;
    }
    PhxDualKmdExtLock(dcn);
    if (!dcn->HwAccessLost && dcn->ExtEdidParsed &&
        Index < dcn->ExtEdidInfo.TargetCount &&
        (dcn->ExtPipe.State == PHX_EXT_STATE_CONNECTED || dcn->ExtPipe.State == PHX_EXT_STATE_ACTIVE)) {
        const BC250_TARGET_TIMING *t = &dcn->ExtEdidInfo.Targets[Index];
        PhxDualKmdFillSignalFromTarget(t, OutSignal);
        if (OutWidth != NULL) *OutWidth = (ULONG)t->HActive;
        if (OutHeight != NULL) *OutHeight = (ULONG)t->VActive;
        ok = TRUE;
    }
    PhxDualKmdExtUnlock(dcn);
    return ok;
}

BOOLEAN
PhoenixDcn314MatchExternalMode(_In_ const BC250_DEVICE *Device,
                               _In_opt_ const D3DKMDT_VIDEO_SIGNAL_INFO *Signal,
                               ULONG Width,
                               ULONG Height,
                               _Out_ PHX_EXT_LINK_TIMING *OutTiming)
{
    PHOENIX_KMD_STATE *kmd = (Device != NULL) ? (PHOENIX_KMD_STATE *)Device->PhoenixKmd : NULL;
    PHOENIX_DCN314_STATE *dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    BOOLEAN ok = FALSE;

    if (OutTiming != NULL) {
        RtlZeroMemory(OutTiming, sizeof(*OutTiming));
    }
    if (dcn == NULL || !dcn->Initialized || dcn->HwAccessLost || OutTiming == NULL) {
        return FALSE;
    }
    PhxDualKmdExtLock(dcn);
    if (!dcn->HwAccessLost &&
        (dcn->ExtPipe.State == PHX_EXT_STATE_CONNECTED || dcn->ExtPipe.State == PHX_EXT_STATE_ACTIVE)) {
        ok = PhxDualKmdMatchTargetTimingStrict(dcn, Signal, Width, Height, OutTiming);
    }
    PhxDualKmdExtUnlock(dcn);
    return ok;
}

typedef struct _PHX_DUAL_KMD_COMMIT_ARGS {
    ULONG SourceId;
    D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId;
    const D3DKMDT_VIDEO_SIGNAL_INFO *Signal;
    const PHX_EXT_LINK_TIMING *ValidatedTiming;
    ULONG Width;
    ULONG Height;
    BOOLEAN ForceRecommit;
} PHX_DUAL_KMD_COMMIT_ARGS;

static BOOLEAN
PhxDualKmdResolveCommitTiming(_In_ const PHOENIX_DCN314_STATE *Dcn,
                              _In_ const PHX_DUAL_KMD_COMMIT_ARGS *Args,
                              _Out_ PHX_EXT_LINK_TIMING *OutTiming)
{
    if (Args->ValidatedTiming != NULL) {
        if (Args->ValidatedTiming->HActive != Args->Width ||
            Args->ValidatedTiming->VActive != Args->Height ||
            !PhxDualKmdHasExactTiming(Dcn, Args->ValidatedTiming)) {
            return FALSE;
        }
        *OutTiming = *Args->ValidatedTiming;
        return TRUE;
    }
    return PhxDualKmdMatchTargetTimingStrict(Dcn, Args->Signal, Args->Width, Args->Height, OutTiming);
}

typedef struct _PHX_DUAL_KMD_BLANK_CTX {
    BC250_DEVICE *Device;
    PHOENIX_KMD_STATE *Kmd;
    PHOENIX_DCN314_STATE *Dcn;
    BOOLEAN Blank;
    int Rc;
} PHX_DUAL_KMD_BLANK_CTX;

static BOOLEAN
PhxDualKmdSetBlankLocked(_In_ PVOID Context)
{
    PHX_DUAL_KMD_BLANK_CTX *ctx = (PHX_DUAL_KMD_BLANK_CTX *)Context;
    PHX_DUAL_KMD_CTX ioCtx;
    PHX_DUAL_OPS ops;

    ctx->Rc = PHX_DUAL_OK;
    if (ctx->Dcn->HwAccessLost || ctx->Dcn->ExtPipe.State != PHX_EXT_STATE_ACTIVE) {
        return TRUE;
    }
    PhxDualKmdBuildOps(ctx->Device, ctx->Kmd, ctx->Dcn, PHX_DDC_ENGINES, &ioCtx, &ops);
    ctx->Rc = PhxDualSetBlankPipe1(&ops, &ctx->Dcn->ExtPipe, ctx->Blank ? 1 : 0);
    return TRUE;
}

static NTSTATUS
PhxDualKmdSetPipe1BlankUnderExtLock(_Inout_ BC250_DEVICE *Device,
                                    _In_ PHOENIX_KMD_STATE *Kmd,
                                    _Inout_ PHOENIX_DCN314_STATE *Dcn,
                                    BOOLEAN Blank)
{
    PHX_DUAL_KMD_BLANK_CTX ctx;
    NTSTATUS secSt;

    if (Dcn->HwAccessLost || Dcn->ExtPipe.State != PHX_EXT_STATE_ACTIVE) {
        return STATUS_SUCCESS;
    }
    ctx.Device = Device;
    ctx.Kmd = Kmd;
    ctx.Dcn = Dcn;
    ctx.Blank = Blank;
    ctx.Rc = PHX_DUAL_OK;
    secSt = WddmRunSection(Device, PhxDualKmdSetBlankLocked, &ctx);
    if (!NT_SUCCESS(secSt)) {
        return secSt;
    }
    return (ctx.Rc == PHX_DUAL_OK) ? STATUS_SUCCESS : STATUS_DEVICE_HARDWARE_ERROR;
}

static BOOLEAN
PhxDualKmdWantPipe1Blank(_In_ const BC250_DEVICE *Device,
                         ULONG SourceId,
                         int SourceVisibleOverride)
{
    const BOOLEAN dpmsOff =
        (Bc250DisplayTargetIsDpmsOff(&Device->DisplayLifecycle, 1ul) != 0) ? TRUE : FALSE;
    BOOLEAN srcVisible;
    if (SourceVisibleOverride >= 0) {
        srcVisible = (SourceVisibleOverride != 0) ? TRUE : FALSE;
    } else if (SourceId < (ULONG)BC250_SCANOUT_SOURCES &&
               (Device->DisplayLifecycle.TargetVisibleMask & (1ul << SourceId)) != 0ul) {
        srcVisible = TRUE;
    } else {
        srcVisible = (SourceId == 0u && (!Bc250OtgIsBound(&Device->Otg[0]) ||
                                         Device->Otg[0].SourceId == 0u)) ? Device->SourceVisible : FALSE;
    }
    return (dpmsOff || !srcVisible) ? TRUE : FALSE;
}

static BOOLEAN
PhxDualKmdIsCommitFastPath(_In_ const BC250_DEVICE *Device,
                           _In_ const PHOENIX_DCN314_STATE *Dcn,
                           _In_ const PHX_DUAL_KMD_COMMIT_ARGS *Args,
                           _In_ const NagiPhxDmlModeIn *PanelDml,
                           _In_ const PHX_EXT_LINK_TIMING *Timing)
{
    return (!Args->ForceRecommit &&
            Dcn->ExtPipe.State == PHX_EXT_STATE_ACTIVE &&
            PhxDualTimingEquals(&Dcn->ExtPipe.Timing, Timing) &&
            Dcn->ExtPipe.PanelVTotal == PanelDml->v_total &&
            Dcn->ExtPipe.PanelPixelClockKhz == PanelDml->pixel_clock_khz &&
            Dcn->ExtPipe.SourceId == Args->SourceId &&
            Dcn->ExtPipe.TargetId == Args->TargetId &&
            Bc250OtgIsRunning(&Device->Otg[1]))
               ? TRUE
               : FALSE;
}

static NTSTATUS
PhxDualKmdPublishPipe1Locked(_Inout_ BC250_DEVICE *Device,
                             _In_ PHOENIX_KMD_STATE *Kmd,
                             _Inout_ PHOENIX_DCN314_STATE *Dcn,
                             _In_ const PHX_DUAL_KMD_COMMIT_ARGS *Args,
                             BOOLEAN RecommitInPlace)
{
    const BOOLEAN wantBlank = PhxDualKmdWantPipe1Blank(Device, Args->SourceId, -1);
    BOOLEAN boundHere = FALSE;
    NTSTATUS status;

    status = PhxDualKmdSetPipe1BlankUnderExtLock(Device, Kmd, Dcn, wantBlank);
    if (NT_SUCCESS(status)) {
        if (RecommitInPlace) {
            status = WddmOtgResumeAfterRecommitChecked(Device, 1u, NULL);
        } else {
            /* A refused bind leaves Pipe 1 on its previous source, so it must not be started or published.
             * boundHere says whether this call established the binding before the failure, which is what the
             * rollback below and a later reading of the log need to tell the two refusals apart. */
            status = WddmOtgBindStoppedChecked(Device, 1u, Args->TargetId, Args->SourceId, &boundHere);
            if (NT_SUCCESS(status)) {
                status = WddmOtgSetRunningChecked(Device, 1u, TRUE, NULL);
            }
        }
    }
    if (NT_SUCCESS(status)) {
        status = PhoenixDcn314VsyncReconcile(Device);
    }
    if (!NT_SUCCESS(status)) {
        GuardLog("phx-ext: pipe1 publication failed st=0x%08X bound-here %u - rolling back",
                 (ULONG)status, (ULONG)(boundHere ? 1u : 0u));
        (void)PhxDualKmdTeardownLocked(Device, Kmd, Dcn, FALSE, FALSE);
        return status;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
PhxDualKmdBringUpNtStatus(int Rc)
{
    if (Rc == PHX_DUAL_ERR_MMIO || Rc == PHX_DUAL_ERR_SMU ||
        Rc == PHX_DUAL_ERR_POWER_GATE || Rc == PHX_DUAL_ERR_OTG) {
        return STATUS_DEVICE_HARDWARE_ERROR;
    }
    return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
}

static NTSTATUS
PhxDualKmdPrepareCommitLocked(_Inout_ BC250_DEVICE *Device,
                              _In_ PHOENIX_KMD_STATE *Kmd,
                              _Inout_ PHOENIX_DCN314_STATE *Dcn,
                              _In_ const PHX_DUAL_KMD_CTX *IoCtx,
                              BOOLEAN RecommitInPlace,
                              _Out_ uint32_t *OutGlobalTimer)
{
    NTSTATUS status;
    uint32_t globalTimer = 0u;

    *OutGlobalTimer = 0u;
    if (Dcn->ExtPipe.State == PHX_EXT_STATE_ACTIVE || Bc250OtgIsBound(&Device->Otg[1])) {
        status = PhxDualKmdTeardownLocked(Device, Kmd, Dcn, FALSE, RecommitInPlace);
        if (!NT_SUCCESS(status)) {
            goto fail;
        }
    }
    if (Dcn->ExtPipe.State != PHX_EXT_STATE_CONNECTED) {
        status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        goto fail;
    }
    if (PhxDualKmdReadSeg2((void *)IoCtx, BC250_PHX_DCN314_DCHUBBUB_GLOBAL_TIMER_CNTL, &globalTimer) != 0 ||
        globalTimer == 0xFFFFFFFFu) {
        status = STATUS_DEVICE_HARDWARE_ERROR;
        goto fail;
    }
    *OutGlobalTimer = globalTimer;
    return STATUS_SUCCESS;

fail:
    if (RecommitInPlace) {
        (void)PhxDualKmdTeardownLocked(Device, Kmd, Dcn, FALSE, FALSE);
    }
    return status;
}

static NTSTATUS
PhxDualKmdCommitLocked(_Inout_ BC250_DEVICE *Device,
                       _In_ PHOENIX_KMD_STATE *Kmd,
                       _Inout_ PHOENIX_DCN314_STATE *Dcn,
                       _In_ const PHX_DUAL_KMD_COMMIT_ARGS *Args,
                       _Inout_ PHX_DUAL_BRINGUP_REQ *Req,
                       _Inout_opt_ BOOLEAN *Changed)
{
    PHX_DUAL_KMD_CTX ioCtx;
    PHX_DUAL_OPS ops;
    PHX_ROUTE_CAPS caps;
    uint32_t globalTimer = 0u;
    BOOLEAN recommitInPlace;
    NTSTATUS status;
    int rc;

    RtlZeroMemory(Req, sizeof(*Req));
    if (Dcn->HwAccessLost || !Dcn->Admitted) {
        return STATUS_DEVICE_NOT_READY;
    }
    if ((Dcn->ExtPipe.State != PHX_EXT_STATE_CONNECTED &&
         Dcn->ExtPipe.State != PHX_EXT_STATE_ACTIVE) ||
        !PhxDualKmdResolveCommitTiming(Dcn, Args, &Req->Timing)) {
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }

    PhxDualKmdBuildOps(Device, Kmd, Dcn, Dcn->ExtPipe.Port.AuxEngine, &ioCtx, &ops);
    PhxDualKmdBuildPanelDml(Dcn, &ioCtx, &Req->PanelDml);
    if (PhxDualKmdIsCommitFastPath(Device, Dcn, Args, &Req->PanelDml, &Req->Timing)) {
        return STATUS_SUCCESS;
    }

    recommitInPlace = (Dcn->ExtPipe.State == PHX_EXT_STATE_ACTIVE &&
                       Bc250OtgIsBound(&Device->Otg[1]) &&
                       Device->Otg[1].SourceId == Args->SourceId &&
                       Device->Otg[1].TargetId == Args->TargetId &&
                       Dcn->ExtPipe.Width == Args->Width &&
                       Dcn->ExtPipe.Height == Args->Height)
                          ? TRUE
                          : FALSE;

    // A recommit retires the previous picture before reading the global timer.
    if (Changed != NULL && (Dcn->ExtPipe.State == PHX_EXT_STATE_ACTIVE || Bc250OtgIsBound(&Device->Otg[1]))) {
        *Changed = TRUE;
    }
    status = PhxDualKmdPrepareCommitLocked(Device, Kmd, Dcn, &ioCtx, recommitInPlace, &globalTimer);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    Req->DchubRefclk = PhxDchubRefclkFromGlobalTimer(globalTimer);
    Req->TargetId = (unsigned long)Args->TargetId;
    Req->SourceId = Args->SourceId;
    Req->Width = Args->Width;
    Req->Height = Args->Height;
    Req->StartBlanked = 1u;
    Req->SkipProbe = 1u;
    Req->Port = Dcn->ExtPipe.Port;
    Req->Sink = Dcn->ExtPipe.Sink;

    PhxDualKmdSeedPanelRoute(Dcn, &ioCtx, &Dcn->ExtPipe);
    RtlZeroMemory(&caps, sizeof(caps));
    caps.Pipes = BC250_PHX_DCN314_HUBP_COUNT;
    caps.TimingGenerators = BC250_PHX_DCN314_OTG_COUNT;
    caps.TotalCrbSegments = PHX_ROUTE_CRB_TOTAL_SEGMENTS;
    caps.MinCompbufSegments = PHX_ROUTE_MIN_COMPBUF_SEGMENTS;

    // Steps 1 and later can change hardware. Validation and DML run before step 1.
    Dcn->ExtPipe.FailedStep = 0u;
    rc = PhxDualBringUpPipe1(&ops, &caps, &Dcn->ExtPipe, Req);
    if (Changed != NULL && (rc == PHX_DUAL_OK || Dcn->ExtPipe.FailedStep != 0u)) *Changed = TRUE;
    if (rc != PHX_DUAL_OK) {
        GuardLog("phx-ext: pipe1 bring-up refused rc=%d step=%u err=%u dchub=%u kHz (pipe0 untouched)",
                 rc, Dcn->ExtPipe.FailedStep, Dcn->ExtPipe.LastError, Req->DchubRefclk.Khz);
        if (rc == PHX_DUAL_ERR_PANEL_INCOMPAT) {
            const PHX_DUAL_COMPAT_DIAG *cd = &Dcn->ExtPipe.CompatDiag;
            GuardLog("phx-ext: pipe0 incompat check=%.24s live=0x%X req=0x%X vstart=%u/%u",
                     PhxDualCompatReasonName(cd->Reason), cd->LiveVal, cd->ReqVal,
                     cd->VstartupLive, cd->VstartupReq);
            GuardLog("phx-ext: pipe0 snap dto=0x%X/0x%X dpp=%u/%u wm=%u:0x%X/0x%X",
                     cd->DtoCtrl, cd->Dto0Param, cd->BaseDppclkKhz, cd->Pipe0DppclkKhz,
                     cd->WmSel, cd->UrgWm, cd->DramWm);
        }
        if (recommitInPlace) {
            (void)PhxDualKmdTeardownLocked(Device, Kmd, Dcn, FALSE, FALSE);
        }
        return PhxDualKmdBringUpNtStatus(rc);
    }

    PhxDualKmdResetExternalD0Retry(Device, Dcn, TRUE);
    status = PhxDualKmdPublishPipe1Locked(Device, Kmd, Dcn, Args, recommitInPlace);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    InterlockedIncrement(&Dcn->ExtRouteGen);
    GuardLog("phx-ext: pipe1 active %lux%lu pclk=%u kHz dchub=%u kHz det0=%u det1=%u dpp1=%u kHz gen=%ld",
             Args->Width, Args->Height, Dcn->ExtPipe.Timing.PixelClockKhz, Req->DchubRefclk.Khz,
             Dcn->ExtPipe.LiveDet0Segments, Dcn->ExtPipe.Det1Segments,
             Dcn->ExtPipe.Pipe1DppclkKhz,
             InterlockedCompareExchange(&Dcn->ExtRouteGen, 0L, 0L));
    return STATUS_SUCCESS;
}

NTSTATUS
PhoenixDcn314CommitExternalPath(_Inout_ BC250_DEVICE *Device,
                                ULONG SourceId,
                                D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
                                _In_ const D3DKMDT_VIDEO_SIGNAL_INFO *Signal,
                                _In_opt_ const PHX_EXT_LINK_TIMING *ValidatedTiming,
                                ULONG Width,
                                ULONG Height,
                                _Out_opt_ BOOLEAN *Changed)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    PHX_DUAL_BRINGUP_REQ *req;
    PHX_DUAL_KMD_COMMIT_ARGS args;
    NTSTATUS status;

    if (Changed != NULL) *Changed = FALSE;
    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    kmd = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    if (kmd == NULL || dcn == NULL || dcn->HwAccessLost || !dcn->Admitted) {
        return STATUS_DEVICE_NOT_READY;
    }
    req = (PHX_DUAL_BRINGUP_REQ *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*req), PHOENIX_KMD_TAG);
    if (req == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    args.SourceId = SourceId;
    args.TargetId = TargetId;
    args.Signal = Signal;
    args.ValidatedTiming = ValidatedTiming;
    args.Width = Width;
    args.Height = Height;
    args.ForceRecommit = FALSE;
    PhxDualKmdExtLock(dcn);
    status = PhxDualKmdCommitLocked(Device, kmd, dcn, &args, req, Changed);
    PhxDualKmdExtUnlock(dcn);
    ExFreePoolWithTag(req, PHOENIX_KMD_TAG);
    return status;
}

NTSTATUS
PhoenixDcn314RevalidateExternalForPanelRefresh(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    PHX_DUAL_BRINGUP_REQ *req;
    NTSTATUS status = STATUS_SUCCESS;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_SUCCESS;
    }
    kmd = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    if (kmd == NULL || dcn == NULL || !dcn->Initialized || dcn->HwAccessLost || !dcn->Admitted) {
        return STATUS_SUCCESS;
    }
    req = (PHX_DUAL_BRINGUP_REQ *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*req), PHOENIX_KMD_TAG);
    if (req == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    PhxDualKmdExtLock(dcn);
    if (dcn->ExtPipe.State == PHX_EXT_STATE_ACTIVE) {
        const PHX_EXT_LINK_TIMING savedTiming = dcn->ExtPipe.Timing;
        PHX_DUAL_KMD_COMMIT_ARGS args;
        args.SourceId = dcn->ExtPipe.SourceId;
        args.TargetId = (D3DDDI_VIDEO_PRESENT_TARGET_ID)dcn->ExtPipe.TargetId;
        args.Signal = NULL;
        args.ValidatedTiming = &savedTiming;
        args.Width = dcn->ExtPipe.Width;
        args.Height = dcn->ExtPipe.Height;
        args.ForceRecommit = FALSE;
        status = PhxDualKmdCommitLocked(Device, kmd, dcn, &args, req, NULL);
    }
    PhxDualKmdExtUnlock(dcn);
    ExFreePoolWithTag(req, PHOENIX_KMD_TAG);
    return status;
}

NTSTATUS
PhoenixDcn314TeardownExternalPath(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    NTSTATUS status;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_SUCCESS;
    }
    kmd = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    if (kmd == NULL || dcn == NULL || !dcn->Initialized) {
        return STATUS_SUCCESS;
    }
    PhxDualKmdExtLock(dcn);
    status = PhxDualKmdTeardownLocked(Device, kmd, dcn, FALSE, FALSE);
    PhxDualKmdExtUnlock(dcn);
    return status;
}

typedef struct _PHX_DUAL_KMD_DRAIN_CTX {
    BC250_DEVICE *Device;
    PHOENIX_KMD_STATE *Kmd;
    PHOENIX_DCN314_STATE *Dcn;
    int Rc;
    int Armed;
} PHX_DUAL_KMD_DRAIN_CTX;

static BOOLEAN
PhxDualKmdBeginDrainLocked(_In_ PVOID Context)
{
    PHX_DUAL_KMD_DRAIN_CTX *ctx = (PHX_DUAL_KMD_DRAIN_CTX *)Context;
    PHX_DUAL_KMD_CTX ioCtx;
    PHX_DUAL_OPS ops;

    ctx->Rc = PHX_DUAL_OK;
    ctx->Armed = 0;
    if (ctx->Dcn->HwAccessLost || ctx->Dcn->ExtPipe.State != PHX_EXT_STATE_ACTIVE) {
        return TRUE;
    }
    PhxDualKmdBuildOps(ctx->Device, ctx->Kmd, ctx->Dcn, PHX_DDC_ENGINES, &ioCtx, &ops);
    ctx->Rc = PhxDualBeginDrainPipe1Locked(&ops, &ctx->Dcn->ExtPipe, &ctx->Armed);
    return TRUE;
}

static BOOLEAN
PhxDualKmdEndDrainLocked(_In_ PVOID Context)
{
    BC250_DEVICE *device = (BC250_DEVICE *)Context;
    PHOENIX_KMD_STATE *kmd = (device != NULL) ? (PHOENIX_KMD_STATE *)device->PhoenixKmd : NULL;
    PHOENIX_DCN314_STATE *dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    if (dcn != NULL && dcn->Initialized) {
        PhxDualEndDrainPipe1Locked(&dcn->ExtPipe);
    }
    return TRUE;
}

NTSTATUS
PhoenixDcn314DrainPipe1ForDestroy(_Inout_ BC250_DEVICE *Device,
                                  _Out_opt_ BOOLEAN *DrainArmed)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    PHX_DUAL_KMD_DRAIN_CTX ctx;
    PHX_DUAL_KMD_CTX ioCtx;
    PHX_DUAL_OPS ops;
    NTSTATUS secSt;
    int pollRc;

    if (DrainArmed != NULL) {
        *DrainArmed = FALSE;
    }
    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_SUCCESS;
    }
    kmd = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    if (kmd == NULL || dcn == NULL || !dcn->Initialized || dcn->HwAccessLost) {
        return STATUS_SUCCESS;
    }
    RtlZeroMemory(&ctx, sizeof(ctx));
    ctx.Device = Device;
    ctx.Kmd = kmd;
    ctx.Dcn = dcn;

    PhxDualKmdExtLock(dcn);
    if (dcn->HwAccessLost || dcn->ExtPipe.State != PHX_EXT_STATE_ACTIVE) {
        PhxDualKmdExtUnlock(dcn);
        return STATUS_SUCCESS;
    }
    secSt = WddmRunSection(Device, PhxDualKmdBeginDrainLocked, &ctx);
    if (!NT_SUCCESS(secSt) || ctx.Rc != PHX_DUAL_OK) {
        if (ctx.Armed != 0) {
            (void)WddmRunSection(Device, PhxDualKmdEndDrainLocked, Device);
        }
        PhxDualKmdExtUnlock(dcn);
        return STATUS_DEVICE_HARDWARE_ERROR;
    }
    if (ctx.Armed == 0) {
        PhxDualKmdExtUnlock(dcn);
        return STATUS_SUCCESS;
    }
    PhxDualKmdBuildOps(Device, kmd, dcn, PHX_DDC_ENGINES, &ioCtx, &ops);
    pollRc = PhxDualPollDrainPipe1Passive(&ops, &dcn->ExtPipe);
    if (pollRc != PHX_DUAL_OK) {
        (void)WddmRunSection(Device, PhxDualKmdEndDrainLocked, Device);
        PhxDualKmdExtUnlock(dcn);
        return STATUS_DEVICE_HARDWARE_ERROR;
    }
    if (DrainArmed != NULL) {
        *DrainArmed = TRUE;
    }
    PhxDualKmdExtUnlock(dcn);
    return STATUS_SUCCESS;
}

/* Returns after a bring-up or teardown of Pipe 1 that runs now. Both hold ExtPipeLock from their first
 * software step to their last register write. */
void
PhoenixDcn314WaitPipe1Transition(_In_opt_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd;
    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return;
    }
    kmd = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    if (kmd == NULL || !kmd->Dcn314.Initialized) {
        return;
    }
    PhxDualKmdExtLock(&kmd->Dcn314);
    PhxDualKmdExtUnlock(&kmd->Dcn314);
}

void
PhoenixDcn314EndPipe1DrainLocked(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd = (Device != NULL) ? (PHOENIX_KMD_STATE *)Device->PhoenixKmd : NULL;
    PHOENIX_DCN314_STATE *dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    if (dcn != NULL && dcn->Initialized) {
        PhxDualEndDrainPipe1Locked(&dcn->ExtPipe);
    }
}

void
PhoenixDcn314AbortPipe1Drain(_Inout_ BC250_DEVICE *Device)
{
    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return;
    }
    (void)WddmRunSection(Device, PhxDualKmdEndDrainLocked, Device);
}

/* ---- DIRQL-Safe Pipe 1 Flip & Completion Readback Wrappers ---------------- */

static NTSTATUS
PhxDualKmdValidatePipe1Flip(_In_ const BC250_DEVICE *Device,
                            _In_ const PHOENIX_DCN314_STATE *Dcn,
                            _In_ const BC250_FLIP_REQ *Req)
{
    const BC250_PLANE_ENCODING *plane;
    ULONGLONG bytes = 0ULL;
    ULONGLONG vramEnd;

    if (Dcn == NULL || !Dcn->Initialized || Dcn->HwAccessLost ||
        Dcn->ExtPipe.State != PHX_EXT_STATE_ACTIVE ||
        !Device->VidPnFlipEnabled || !Device->DcnWriteEnabled) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (Dcn->ExtPipe.Pipe1Draining != 0u) {
        return STATUS_DEVICE_BUSY;
    }
    if (Req->Shape != NULL || Req->PlaneFormat != BC250_PLANE_FORMAT_ARGB8888) {
        return STATUS_NOT_SUPPORTED;
    }
    if (!PhxDualPitchFits(Dcn->ExtPipe.Width, Req->Pitch) ||
        (Dcn->ExtPipe.StartBlanked == 0u && Req->Pitch != Dcn->ExtPipe.CurrentPitchBytes)) {
        return STATUS_INVALID_PARAMETER;
    }
    plane = Bc250PlaneEncoding(Req->PlaneFormat);
    if (plane == NULL ||
        !DcnLinearSurfaceBytes(Dcn->ExtPipe.Width, Dcn->ExtPipe.Height, Req->Pitch,
                               plane->BytesPerPixel, &bytes) ||
        bytes == 0ULL || bytes > Req->AllocationBytes) {
        return STATUS_INVALID_PARAMETER;
    }
    if ((Req->CardAddress & 0xFFFULL) != 0ULL ||
        (Req->CardAddress & ~0x0000FFFFFFFFFFFFULL) != 0ULL ||
        !Device->VramEnabled || Device->VramLength == 0ULL ||
        Device->VramMcBase > (MAXULONGLONG - Device->VramLength)) {
        return STATUS_ACCESS_DENIED;
    }
    vramEnd = Device->VramMcBase + Device->VramLength;
    if (Req->CardAddress < Device->VramMcBase || Req->CardAddress >= vramEnd ||
        bytes > (vramEnd - Req->CardAddress)) {
        return STATUS_ACCESS_DENIED;
    }
    return STATUS_SUCCESS;
}

BOOLEAN
PhoenixDcn314Pipe1CanAcceptFlip(_In_ const BC250_DEVICE *Device,
                                _In_ const BC250_FLIP_REQ *Req)
{
    const PHOENIX_KMD_STATE *kmd;
    const PHOENIX_DCN314_STATE *dcn;

    if (Device == NULL || Req == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return FALSE;
    }
    kmd = (const PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    return NT_SUCCESS(PhxDualKmdValidatePipe1Flip(Device, dcn, Req)) ? TRUE : FALSE;
}

NTSTATUS
PhoenixDcn314FlipPipe1Ex(_Inout_ BC250_DEVICE *Device,
                         _In_ const BC250_FLIP_REQ *Req,
                         _Out_opt_ ULONGLONG *PhysicalOut,
                         _Out_ BOOLEAN *Wrote)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    PHX_DUAL_KMD_CTX ioCtx;
    PHX_DUAL_OPS ops;
    NTSTATUS checkSt;
    int rc;

    *Wrote = FALSE;
    if (Device == NULL || Req == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    kmd = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    checkSt = PhxDualKmdValidatePipe1Flip(Device, dcn, Req);
    if (!NT_SUCCESS(checkSt)) {
        if (checkSt != STATUS_DEVICE_NOT_READY && checkSt != STATUS_DEVICE_BUSY) {
            InterlockedIncrement(&Device->DcnFlipRefused);
        }
        return checkSt;
    }
    if (PhysicalOut != NULL) {
        *PhysicalOut = Req->CardAddress;
    }
    /* DIRQL-safe MMIO only: flip never touches DMUB/SMU/DML or locks. */
    PhxDualKmdBuildOps(Device, kmd, dcn, PHX_DDC_ENGINES, &ioCtx, &ops);
    rc = PhxDualFlipPipe1(&ops, &dcn->ExtPipe, (uint64_t)Req->CardAddress, (uint32_t)Req->Pitch,
                          Req->Immediate ? 1 : 0);
    if (rc == PHX_DUAL_OK) {
        *Wrote = TRUE;
        InterlockedIncrement(&Device->DcnFlipsHardware);
        return STATUS_SUCCESS;
    }
    if (rc == PHX_DUAL_ERR_BUSY) {
        *Wrote = FALSE;
        return STATUS_DEVICE_BUSY;
    }
    *Wrote = TRUE;
    InterlockedIncrement(&Device->DcnFlipRefused);
    return STATUS_DEVICE_HARDWARE_ERROR;
}

NTSTATUS
PhoenixDcn314ReadScanoutAddressPipe1(_In_ const BC250_DEVICE *Device,
                                     _Out_ ULONGLONG *CardAddress)
{
    const PHOENIX_KMD_STATE *kmd;
    const PHOENIX_DCN314_STATE *dcn;
    PHX_DUAL_KMD_CTX ioCtx;
    PHX_DUAL_OPS ops;
    uint64_t mcAddr = 0ULL;

    if (CardAddress != NULL) {
        *CardAddress = 0ULL;
    }
    if (Device == NULL || CardAddress == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    kmd = (const PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    if (kmd == NULL || dcn == NULL || dcn->HwAccessLost || !dcn->Admitted ||
        dcn->ExtPipe.State != PHX_EXT_STATE_ACTIVE || !Device->VramEnabled || Device->VramLength == 0ULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    PhxDualKmdBuildOps((BC250_DEVICE *)Device, (PHOENIX_KMD_STATE *)kmd,
                       (PHOENIX_DCN314_STATE *)dcn, PHX_DDC_ENGINES, &ioCtx, &ops);
    if (PhxDualReadScanoutAddressPipe1(&ops, &dcn->ExtPipe,
                                       (uint64_t)Device->VramMcBase,
                                       (uint64_t)Device->VramLength,
                                       &mcAddr) != PHX_DUAL_OK) {
        return STATUS_DEVICE_NOT_READY;
    }
    *CardAddress = (ULONGLONG)mcAddr;
    return STATUS_SUCCESS;
}

BOOLEAN
PhoenixDcn314FlipPendingPipe1(_In_ const BC250_DEVICE *Device,
                              ULONGLONG RequestedAddress)
{
    const PHOENIX_KMD_STATE *kmd;
    const PHOENIX_DCN314_STATE *dcn;
    PHX_DUAL_KMD_CTX ioCtx;
    PHX_DUAL_OPS ops;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return TRUE;
    }
    kmd = (const PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    if (kmd == NULL || dcn == NULL || dcn->HwAccessLost || !dcn->Admitted ||
        dcn->ExtPipe.State != PHX_EXT_STATE_ACTIVE || !Device->VramEnabled || Device->VramLength == 0ULL) {
        return TRUE;
    }
    PhxDualKmdBuildOps((BC250_DEVICE *)Device, (PHOENIX_KMD_STATE *)kmd,
                       (PHOENIX_DCN314_STATE *)dcn, PHX_DDC_ENGINES, &ioCtx, &ops);
    return (PhxDualFlipPendingPipe1(&ops, &dcn->ExtPipe,
                                    (uint64_t)Device->VramMcBase,
                                    (uint64_t)Device->VramLength,
                                    (uint64_t)RequestedAddress) != 0)
               ? TRUE
               : FALSE;
}

int
PhoenixDcn314PlaneBlankedPipe1(_In_ const BC250_DEVICE *Device)
{
    const PHOENIX_KMD_STATE *kmd;
    const PHOENIX_DCN314_STATE *dcn;
    PHX_DUAL_KMD_CTX ioCtx;
    PHX_DUAL_OPS ops;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return -1;
    }
    kmd = (const PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    if (kmd == NULL || dcn == NULL || dcn->HwAccessLost || !dcn->Initialized ||
        dcn->ExtPipe.State != PHX_EXT_STATE_ACTIVE) {
        return -1;
    }
    PhxDualKmdBuildOps((BC250_DEVICE *)Device, (PHOENIX_KMD_STATE *)kmd,
                       (PHOENIX_DCN314_STATE *)dcn, PHX_DDC_ENGINES, &ioCtx, &ops);
    return PhxDualPlaneBlankedPipe1(&ops, &dcn->ExtPipe);
}

NTSTATUS
PhoenixDcn314ReadScanLinePipe1(_In_ const BC250_DEVICE *Device,
                               _Out_ BOOLEAN *InBlank,
                               _Out_ UINT *ScanLine)
{
    const PHOENIX_KMD_STATE *kmd;
    const PHOENIX_DCN314_STATE *dcn;
    PHX_DUAL_KMD_CTX ioCtx;
    PHX_DUAL_OPS ops;
    int inBlank = 0;
    uint32_t line = 0u;

    *InBlank = FALSE;
    *ScanLine = 0u;
    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    kmd = (const PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    if (kmd == NULL || dcn == NULL || dcn->HwAccessLost || !dcn->Admitted ||
        dcn->ExtPipe.State != PHX_EXT_STATE_ACTIVE) {
        return STATUS_DEVICE_NOT_READY;
    }
    PhxDualKmdBuildOps((BC250_DEVICE *)Device, (PHOENIX_KMD_STATE *)kmd,
                       (PHOENIX_DCN314_STATE *)dcn, PHX_DDC_ENGINES, &ioCtx, &ops);
    if (PhxDualReadScanLinePipe1(&ops, &dcn->ExtPipe, &inBlank, &line) != PHX_DUAL_OK) {
        return STATUS_DEVICE_NOT_READY;
    }
    *InBlank = (inBlank != 0) ? TRUE : FALSE;
    *ScanLine = (UINT)line;
    return STATUS_SUCCESS;
}

NTSTATUS
PhoenixDcn314SetPipe1Blank(_Inout_ BC250_DEVICE *Device, BOOLEAN Blank)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    NTSTATUS status;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    kmd = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    if (kmd == NULL || dcn == NULL || !dcn->Initialized || dcn->HwAccessLost) {
        return STATUS_DEVICE_NOT_READY;
    }
    PhxDualKmdExtLock(dcn);
    status = PhxDualKmdSetPipe1BlankUnderExtLock(Device, kmd, dcn, Blank);
    PhxDualKmdExtUnlock(dcn);
    return status;
}

NTSTATUS
PhoenixDcn314ApplyExternalPowerState(_Inout_ BC250_DEVICE *Device,
                                     BOOLEAN PowerOn,
                                     BOOLEAN WantBlank,
                                     _Out_ BOOLEAN *OutQueuedRetry)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    NTSTATUS blankStatus = STATUS_SUCCESS;

    *OutQueuedRetry = FALSE;
    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    kmd = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    if (kmd == NULL || dcn == NULL || !dcn->Initialized) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    PhxDualKmdExtLock(dcn);
    InterlockedExchange(&dcn->ExtD0RetryState, 0L);
    dcn->ExtD0LastError = STATUS_SUCCESS;
    Bc250DisplayTargetSetDpms(&Device->DisplayLifecycle, 1ul, PowerOn ? 1 : 0);
    if (dcn->HwAccessLost) {
        blankStatus = STATUS_DEVICE_NOT_READY;
    } else {
        blankStatus = PhxDualKmdSetPipe1BlankUnderExtLock(Device, kmd, dcn, WantBlank);
        if (PowerOn && !WantBlank && !NT_SUCCESS(blankStatus)) {
            Bc250DisplayTargetSetDpms(&Device->DisplayLifecycle, 1ul, 0);
            dcn->ExtD0LastError = (ULONG)blankStatus;
            InterlockedExchange(&dcn->ExtD0RetryState, 1L);
            *OutQueuedRetry = TRUE;
        }
    }
    PhxDualKmdExtUnlock(dcn);
    return blankStatus;
}

PHX_EXT_D0_RETRY_STEP
PhoenixDcn314ExternalD0RetryStep(_Inout_ BC250_DEVICE *Device,
                                 BOOLEAN IsLastAttempt,
                                 _Out_ NTSTATUS *OutStatus)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    PHX_EXT_D0_RETRY_STEP step = PhxExtD0StepIdle;
    NTSTATUS status = STATUS_SUCCESS;

    *OutStatus = STATUS_SUCCESS;
    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        *OutStatus = STATUS_NOT_SUPPORTED;
        return PhxExtD0StepIdle;
    }
    kmd = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    if (kmd == NULL || dcn == NULL || !dcn->Initialized || !dcn->Admitted ||
        dcn->Unwound || dcn->HwAccessLost || !Device->DcnWriteEnabled) {
        *OutStatus = STATUS_DEVICE_NOT_READY;
        return PhxExtD0StepIdle;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        *OutStatus = STATUS_INVALID_DEVICE_STATE;
        return PhxExtD0StepIdle;
    }

    PhxDualKmdExtLock(dcn);
    if (InterlockedCompareExchange(&dcn->ExtD0RetryState, 0L, 0L) != 1L || dcn->HwAccessLost) {
        step = PhxExtD0StepIdle;
    } else if (dcn->ExtPipe.State == PHX_EXT_STATE_FAULT) {
        (void)InterlockedCompareExchange(&dcn->ExtD0RetryState, 2L, 1L);
        Bc250DisplayTargetSetDpms(&Device->DisplayLifecycle, 1ul, 0);
        step = PhxExtD0StepFault;
    } else if (dcn->ExtPipe.State != PHX_EXT_STATE_ACTIVE) {
        InterlockedExchange(&dcn->ExtD0RetryState, 0L);
        dcn->ExtD0LastError = STATUS_SUCCESS;
        step = PhxExtD0StepNotActive;
    } else {
        status = PhxDualKmdSetPipe1BlankUnderExtLock(Device, kmd, dcn, FALSE);
        if (NT_SUCCESS(status)) {
            InterlockedExchange(&dcn->ExtD0RetryState, 0L);
            dcn->ExtD0LastError = STATUS_SUCCESS;
            Bc250DisplayTargetSetDpms(&Device->DisplayLifecycle, 1ul, 1);
            step = PhxExtD0StepRecovered;
        } else {
            dcn->ExtD0LastError = (ULONG)status;
            if (IsLastAttempt) {
                (void)InterlockedCompareExchange(&dcn->ExtD0RetryState, 2L, 1L);
            }
            step = PhxExtD0StepFailed;
        }
    }
    PhxDualKmdExtUnlock(dcn);
    *OutStatus = status;
    return step;
}

NTSTATUS
PhoenixDcn314SetSourceVisibilityForSource(_Inout_ BC250_DEVICE *Device,
                                          ULONG SourceId,
                                          BOOLEAN Visible)
{
    PHOENIX_KMD_STATE *kmd;
    PHOENIX_DCN314_STATE *dcn;
    NTSTATUS status = STATUS_SUCCESS;
    BOOLEAN hit0, hit1;

    if (Device == NULL || Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        return STATUS_NOT_SUPPORTED;
    }
    kmd = (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
    dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    if (kmd == NULL || dcn == NULL || !dcn->Initialized || dcn->HwAccessLost) {
        return STATUS_DEVICE_NOT_READY;
    }
    hit0 = (Bc250OtgIsBound(&Device->Otg[0]) && Device->Otg[0].SourceId == SourceId) ? TRUE : FALSE;
    hit1 = (Bc250OtgIsBound(&Device->Otg[1]) && Device->Otg[1].SourceId == SourceId &&
            dcn->ExtPipe.State == PHX_EXT_STATE_ACTIVE) ? TRUE : FALSE;

    if (hit1) {
        status = PhoenixDcn314SetPipe1Blank(
            Device, PhxDualKmdWantPipe1Blank(Device, SourceId, Visible ? 1 : 0));
    }
    /* Never unblank Pipe 0 after an explicit VidPN detach (RouteGen != 0). */
    if (hit0 || (!hit1 && !Bc250OtgIsBound(&Device->Otg[0]) &&
                 Device->Otg[0].RouteGen == 0u && SourceId == 0u)) {
        NTSTATUS p0 = PhoenixDcn314SetSourceVisibility(Device, Visible);
        if (NT_SUCCESS(status)) {
            status = p0;
        }
    }
    return status;
}

/* ---- Race-Free KSPIN_LOCK + KEVENT HPD1..4 Worker & M2 IRQ Gate ----------- */

/* Sets the interrupt enables of one port. Returns the bit of the port when its cached state needs a refresh. */
static ULONG
PhxDualKmdConfigurePortHpdIrq(_In_ PHX_DUAL_KMD_CTX *IoCtx, uint32_t HpdEngine, BOOLEAN Enable)
{
    ULONG ctlReg, stReg;
    uint32_t ctlVal = 0u, stVal = 0u;
    ULONG refresh = 0u;

    stReg = BC250_PHX_DCN314_HPD0_DC_HPD_INT_STATUS + HpdEngine * BC250_PHX_DCN314_HPD_STRIDE;
    ctlReg = BC250_PHX_DCN314_HPD0_DC_HPD_INT_CONTROL + HpdEngine * BC250_PHX_DCN314_HPD_STRIDE;
    if (PhxDualKmdReadSeg2(IoCtx, ctlReg, &ctlVal) != 0 || ctlVal == 0xFFFFFFFFu) {
        return 0u;
    }
    if (Enable) {
        const BOOLEAN cached = (IoCtx->Dcn->ExtPipe.State == PHX_EXT_STATE_ACTIVE ||
                                IoCtx->Dcn->ExtPipe.State == PHX_EXT_STATE_CONNECTED) &&
                               IoCtx->Dcn->ExtPipe.Port.HpdEngine == HpdEngine;
        BOOLEAN sense;
        if (PhxDualKmdReadSeg2(IoCtx, stReg, &stVal) != 0 || stVal == 0xFFFFFFFFu) return 0u;
        sense = (stVal & BC250_PHX_DCN314_HPD_SENSE_DELAYED_MASK) != 0u;
        // Enabling clears the latched edge. Reconcile missed edges at PASSIVE_LEVEL.
        if (sense != cached || (stVal & BC250_PHX_DCN314_HPD_INT_STATUS_MASK) != 0u) {
            refresh = 1ul << HpdEngine;
        }
        if (sense) {
            ctlVal &= ~BC250_PHX_DCN314_HPD_INT_POLARITY_MASK;
        } else {
            ctlVal |= BC250_PHX_DCN314_HPD_INT_POLARITY_MASK;
        }
        ctlVal |= BC250_PHX_DCN314_HPD_INT_EN_MASK | BC250_PHX_DCN314_HPD_RX_INT_EN_MASK |
                  BC250_PHX_DCN314_HPD_INT_ACK_MASK | BC250_PHX_DCN314_HPD_RX_INT_ACK_MASK;
    } else {
        ctlVal &= ~(BC250_PHX_DCN314_HPD_INT_EN_MASK | BC250_PHX_DCN314_HPD_RX_INT_EN_MASK);
    }
    (void)PhxDualKmdWriteSeg2(IoCtx, ctlReg, ctlVal);
    return refresh;
}

static ULONG
PhxDualKmdConfigureExternalHpdIrq(_In_ BC250_DEVICE *Device,
                                  _In_ PHOENIX_KMD_STATE *Kmd,
                                  _Inout_ PHOENIX_DCN314_STATE *Dcn,
                                  BOOLEAN Enable)
{
    PHX_DUAL_KMD_CTX ioCtx;
    unsigned i;
    ULONG refresh = 0u;

    if (Kmd->DisplayPortsStatus != BC250_ATOM_OK || Dcn->HwAccessLost) {
        if (!Enable) {
            Dcn->HpdIrqEnabled = FALSE;
        }
        return 0u;
    }
    if (!Enable && !Dcn->HpdIrqEnabled) {
        return 0u;
    }
    ioCtx.Device = Device;
    ioCtx.Kmd = Kmd;
    ioCtx.Dcn = Dcn;
    for (i = 1u; i < Kmd->DisplayPorts.Count && i < PHX_DDC_ENGINES; i++) {
        PHX_PORT_ROUTE route;
        if (!Phx314ResolvePins(&Kmd->DisplayPorts.Items[i], &route) ||
            route.HpdEngine == 0u || route.HpdEngine >= PHX_DDC_ENGINES) {
            continue;
        }
        refresh |= PhxDualKmdConfigurePortHpdIrq(&ioCtx, route.HpdEngine, Enable);
    }
    Dcn->HpdIrqEnabled = Enable;
    return refresh;
}

void
PhoenixDcn314SetExternalHpdIrq(_Inout_ BC250_DEVICE *Device, BOOLEAN Enable)
{
    PHOENIX_KMD_STATE *kmd = (Device != NULL) ? (PHOENIX_KMD_STATE *)Device->PhoenixKmd : NULL;
    PHOENIX_DCN314_STATE *dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    ULONG refresh = 0u;
    if (Device == NULL || kmd == NULL || dcn == NULL || !dcn->Initialized) {
        return;
    }
    PhxDualKmdExtLock(dcn);
    if (InterlockedCompareExchange(&dcn->HpdClosing, 0L, 0L) == 0L || !Enable) {
        refresh = PhxDualKmdConfigureExternalHpdIrq(Device, kmd, dcn, Enable);
    }
    PhxDualKmdExtUnlock(dcn);
    if (refresh) PhoenixDcn314QueueHpdWork(Device, refresh, 0u);
}

static void
PhxDualKmdNotifyExternal(_Inout_ BC250_DEVICE *Device,
                         _In_ const PHOENIX_DCN314_STATE *Dcn,
                         BOOLEAN Connected)
{
    if (Dcn != NULL &&
        (InterlockedCompareExchange((volatile LONG *)&Dcn->HpdClosing, 0L, 0L) != 0L ||
         Dcn->HwAccessLost)) {
        return;
    }
    if (ConnectionChangeModelActive(Device)) {
        (void)ConnectionChangeReportMonitor(Device, BC250_DISPLAY_FIRST_UID + 1u,
                                            Connected, (ULONG)D3DKMDT_VOT_DISPLAYPORT_EXTERNAL);
    } else if (Device->Dxgk.DxgkCbIndicateChildStatus != NULL) {
        DXGK_CHILD_STATUS childSt;
        RtlZeroMemory(&childSt, sizeof(childSt));
        childSt.Type = StatusConnection;
        childSt.ChildUid = BC250_DISPLAY_FIRST_UID + 1u;
        childSt.HotPlug.Connected = Connected;
        (void)Device->Dxgk.DxgkCbIndicateChildStatus(Device->Dxgk.DeviceHandle, &childSt);
    }
}

static void
PhxDualKmdRetrainActivePipe1(_Inout_ BC250_DEVICE *Device,
                             _In_ PHOENIX_KMD_STATE *Kmd,
                             _Inout_ PHOENIX_DCN314_STATE *Dcn)
{
    PHX_DUAL_BRINGUP_REQ *req;

    if (InterlockedCompareExchange(&Dcn->HpdClosing, 0L, 0L) != 0L || Dcn->HwAccessLost) {
        return;
    }
    req = (PHX_DUAL_BRINGUP_REQ *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*req), PHOENIX_KMD_TAG);
    if (req == NULL) {
        return;
    }
    PhxDualKmdExtLock(Dcn);
    if (!Dcn->HwAccessLost && Dcn->ExtPipe.State == PHX_EXT_STATE_ACTIVE) {
        const PHX_EXT_LINK_TIMING savedTiming = Dcn->ExtPipe.Timing;
        PHX_DUAL_KMD_COMMIT_ARGS args;
        NTSTATUS reSt;
        args.SourceId = Dcn->ExtPipe.SourceId;
        args.TargetId = (D3DDDI_VIDEO_PRESENT_TARGET_ID)Dcn->ExtPipe.TargetId;
        args.Signal = NULL;
        args.ValidatedTiming = &savedTiming;
        args.Width = Dcn->ExtPipe.Width;
        args.Height = Dcn->ExtPipe.Height;
        args.ForceRecommit = TRUE;
        reSt = PhxDualKmdCommitLocked(Device, Kmd, Dcn, &args, req, NULL);
        if (!NT_SUCCESS(reSt)) {
            GuardLog("phx-ext: short-HPD retrain commit failed st=0x%08X", (ULONG)reSt);
        }
    }
    PhxDualKmdExtUnlock(Dcn);
    ExFreePoolWithTag(req, PHOENIX_KMD_TAG);
}

static ULONG
PhxDualKmdClassifyHpdRxLocked(_Inout_ BC250_DEVICE *Device,
                              _In_ PHOENIX_KMD_STATE *Kmd,
                              _Inout_ PHOENIX_DCN314_STATE *Dcn,
                              ULONG RxMask,
                              _Out_ ULONG *OutReprobeHpd)
{
    PHX_DUAL_KMD_CTX ioCtx;
    PHX_DUAL_OPS ops;
    PHX_EXT_LINK_HPD_EVENT ev;
    PHX_EXT_LINK_ACTIVE activeInfo;
    PHX_EXT_LINK_RESULT lres;
    const PHX_EXT_STATE state = Dcn->ExtPipe.State;

    *OutReprobeHpd = 0u;
    if (Dcn->HwAccessLost || state == PHX_EXT_STATE_FAULT) {
        return 0u;
    }
    if (state == PHX_EXT_STATE_IDLE) {
        return 4u;
    }
    if (Dcn->ExtPipe.Port.HpdEngine >= BC250_PHX_DCN314_HPD_COUNT ||
        (RxMask & (1ul << Dcn->ExtPipe.Port.HpdEngine)) == 0ul) {
        return 0u;
    }
    RtlZeroMemory(&ev, sizeof(ev));
    if (state == PHX_EXT_STATE_ACTIVE) {
        activeInfo = Dcn->ExtPipe.Link;
    } else {
        RtlZeroMemory(&activeInfo, sizeof(activeInfo));
        activeInfo.LaneCount =
            (Dcn->ExtPipe.Sink.MaxLaneCount >= 1u && Dcn->ExtPipe.Sink.MaxLaneCount <= 4u)
                ? Dcn->ExtPipe.Sink.MaxLaneCount
                : 1u;
    }
    PhxDualKmdBuildOps(Device, Kmd, Dcn, Dcn->ExtPipe.Port.AuxEngine, &ioCtx, &ops);
    lres = ops.LinkHandleHpd(&ops.LinkOps, &Dcn->ExtPipe.Port, &Dcn->ExtPipe.Sink,
                             &activeInfo, &ev);
    Dcn->ExtPipe.LastLinkResult = lres;
    if (lres.Status != PHX_EXT_LINK_OK) {
        return 0u;
    }
    if (ev.Action == PHX_EXT_HPD_SINK_COUNT_CHANGED) {
        *OutReprobeHpd = Dcn->ExtPipe.Port.HpdEngine;
        (void)PhxDualKmdTeardownLocked(Device, Kmd, Dcn, TRUE, FALSE);
        return (ev.SinkCount == 0u) ? 1u : 2u;
    }
    if (state == PHX_EXT_STATE_ACTIVE && ev.Action == PHX_EXT_HPD_RETRAIN_NEEDED) {
        return 3u;
    }
    return 0u;
}

static void
PhxDualKmdProbeIdleHpdMask(_Inout_ BC250_DEVICE *Device,
                           _In_ PHOENIX_KMD_STATE *Kmd,
                           _Inout_ PHOENIX_DCN314_STATE *Dcn,
                           ULONG SenseMask)
{
    ULONG hpdIdx;
    if (InterlockedCompareExchange(&Dcn->HpdClosing, 0L, 0L) != 0L || Dcn->HwAccessLost) {
        return;
    }
    for (hpdIdx = 1u; hpdIdx < BC250_PHX_DCN314_HPD_COUNT; hpdIdx++) {
        if ((SenseMask & (1ul << hpdIdx)) == 0ul) {
            continue;
        }
        if (PhxDualKmdProbeExternalPort(Device, Kmd, Dcn, hpdIdx)) {
            PhxDualKmdNotifyExternal(Device, Dcn, TRUE);
            return;
        }
    }
}

static void
PhxDualKmdHandleHpdRx(_Inout_ BC250_DEVICE *Device,
                      _In_ PHOENIX_KMD_STATE *Kmd,
                      _Inout_ PHOENIX_DCN314_STATE *Dcn,
                      ULONG RxMask)
{
    PHX_DUAL_KMD_CTX ioCtx = { Device, Kmd, Dcn };
    ULONG hpdIdx;
    ULONG senseMask = 0u;
    ULONG notifyMode = 0u; /* 0 = none, 1 = disconnect, 2 = reprobe, 3 = retrain, 4 = idle probe */
    ULONG reprobeHpd = 0u;

    if (RxMask == 0u) {
        return;
    }
    for (hpdIdx = 1u; hpdIdx < BC250_PHX_DCN314_HPD_COUNT; hpdIdx++) {
        if ((RxMask & (1ul << hpdIdx)) != 0ul) {
            BOOLEAN sense = FALSE;
            if (PhxDualKmdAckHpdEngine(&ioCtx, hpdIdx, FALSE, TRUE, &sense) && sense) {
                senseMask |= (1ul << hpdIdx);
            }
        }
    }

    PhxDualKmdExtLock(Dcn);
    notifyMode = PhxDualKmdClassifyHpdRxLocked(Device, Kmd, Dcn, RxMask, &reprobeHpd);
    PhxDualKmdExtUnlock(Dcn);

    if (notifyMode == 1u) {
        PhxDualKmdNotifyExternal(Device, Dcn, FALSE);
    } else if (notifyMode == 2u) {
        PhxDualKmdNotifyExternal(Device, Dcn, FALSE);
        if (InterlockedCompareExchange(&Dcn->HpdClosing, 0L, 0L) == 0L &&
            !Dcn->HwAccessLost &&
            PhxDualKmdProbeExternalPort(Device, Kmd, Dcn, reprobeHpd)) {
            PhxDualKmdNotifyExternal(Device, Dcn, TRUE);
        }
    } else if (notifyMode == 3u) {
        PhxDualKmdRetrainActivePipe1(Device, Kmd, Dcn);
    } else if (notifyMode == 4u && senseMask != 0u) {
        PhxDualKmdProbeIdleHpdMask(Device, Kmd, Dcn, senseMask);
    }
}

typedef struct _PHX_DUAL_KMD_REPROBE_BUF {
    PHX_EXT_LINK_SINK NewSink;
    BC250_EDID_INFO NewEdidInfo;
    uint8_t OldEdid[BC250_EDID_MAX_BYTES];
} PHX_DUAL_KMD_REPROBE_BUF;

static ULONG
PhxDualKmdApplyHpdReplugLocked(_Inout_ BC250_DEVICE *Device,
                               _In_ PHOENIX_KMD_STATE *Kmd,
                               _Inout_ PHOENIX_DCN314_STATE *Dcn,
                               ULONG HpdIdx,
                               _In_ const PHX_EXT_LINK_SINK *NewSink,
                               _In_ const PHX_EXT_LINK_RESULT *LinkRes,
                               BOOLEAN ProbeOk,
                               BOOLEAN SameEdid)
{
    if (Dcn->ExtPipe.State == PHX_EXT_STATE_IDLE ||
        Dcn->ExtPipe.State == PHX_EXT_STATE_FAULT ||
        Dcn->ExtPipe.Port.HpdEngine != HpdIdx) {
        return 0u;
    }
    if (!SameEdid) {
        (void)PhxDualKmdTeardownLocked(Device, Kmd, Dcn, TRUE, FALSE);
        return ProbeOk ? 3u : 2u;
    }
    Dcn->ExtPipe.Sink = *NewSink;
    Dcn->ExtPipe.LastLinkResult = *LinkRes;
    Dcn->ExtPipe.Port.MaxLanes =
        (NewSink->AltInfo.ClampedMaxLanes > 0u && NewSink->AltInfo.ClampedMaxLanes < 4u)
            ? NewSink->AltInfo.ClampedMaxLanes
            : 4u;
    return (Dcn->ExtPipe.State == PHX_EXT_STATE_ACTIVE) ? 1u : 0u;
}

static void
PhxDualKmdHandleHpdReplugSamePort(_Inout_ BC250_DEVICE *Device,
                                  _In_ PHOENIX_KMD_STATE *Kmd,
                                  _Inout_ PHOENIX_DCN314_STATE *Dcn,
                                  ULONG HpdIdx)
{
    PHX_DUAL_KMD_REPROBE_BUF *buf;
    PHX_EXT_LINK_PORT port;
    PHX_DUAL_KMD_CTX ioCtx;
    PHX_DUAL_OPS ops;
    PHX_EXT_LINK_RESULT lres;
    uint32_t oldEdidBytes = 0u;
    BOOLEAN probeOk, sameEdid;
    ULONG action; /* 0 = none, 1 = retrain, 2 = disconnect, 3 = disconnect + reprobe */

    buf = (PHX_DUAL_KMD_REPROBE_BUF *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*buf), PHOENIX_KMD_TAG);
    if (buf == NULL) {
        return;
    }
    RtlZeroMemory(buf, sizeof(*buf));
    RtlZeroMemory(&port, sizeof(port));

    PhxDualKmdExtLock(Dcn);
    if (Dcn->HwAccessLost ||
        (Dcn->ExtPipe.State != PHX_EXT_STATE_ACTIVE && Dcn->ExtPipe.State != PHX_EXT_STATE_CONNECTED) ||
        Dcn->ExtPipe.Port.HpdEngine != HpdIdx) {
        PhxDualKmdExtUnlock(Dcn);
        ExFreePoolWithTag(buf, PHOENIX_KMD_TAG);
        return;
    }
    port = Dcn->ExtPipe.Port;
    oldEdidBytes = min(Dcn->ExtPipe.EdidBytes, (uint32_t)sizeof(buf->OldEdid));
    if (oldEdidBytes > 0u) {
        RtlCopyMemory(buf->OldEdid, Dcn->ExtPipe.Edid, oldEdidBytes);
    }
    PhxDualKmdExtUnlock(Dcn);

    PhxDualKmdBuildOps(Device, Kmd, Dcn, port.AuxEngine, &ioCtx, &ops);
    lres = ops.LinkProbe(&ops.LinkOps, &port, &buf->NewSink, &buf->NewEdidInfo);
    probeOk = (lres.Status == PHX_EXT_LINK_OK && buf->NewSink.EdidValid &&
               buf->NewEdidInfo.TargetCount > 0u)
                  ? TRUE
                  : FALSE;
    sameEdid = (probeOk &&
                buf->NewSink.EdidBytes == oldEdidBytes &&
                oldEdidBytes > 0u &&
                RtlCompareMemory(buf->NewSink.Edid, buf->OldEdid, oldEdidBytes) == oldEdidBytes)
                   ? TRUE
                   : FALSE;

    PhxDualKmdExtLock(Dcn);
    action = PhxDualKmdApplyHpdReplugLocked(Device, Kmd, Dcn, HpdIdx,
                                            &buf->NewSink, &lres, probeOk, sameEdid);
    PhxDualKmdExtUnlock(Dcn);
    ExFreePoolWithTag(buf, PHOENIX_KMD_TAG);

    if (action == 1u) {
        PhxDualKmdRetrainActivePipe1(Device, Kmd, Dcn);
    } else if (action == 2u) {
        PhxDualKmdNotifyExternal(Device, Dcn, FALSE);
    } else if (action == 3u) {
        PhxDualKmdNotifyExternal(Device, Dcn, FALSE);
        if (InterlockedCompareExchange(&Dcn->HpdClosing, 0L, 0L) == 0L &&
            !Dcn->HwAccessLost &&
            PhxDualKmdProbeExternalPort(Device, Kmd, Dcn, HpdIdx)) {
            PhxDualKmdNotifyExternal(Device, Dcn, TRUE);
        }
    }
}

static void
PhxDualKmdHandleHpdLongOne(_Inout_ BC250_DEVICE *Device,
                           _In_ PHOENIX_KMD_STATE *Kmd,
                           _Inout_ PHOENIX_DCN314_STATE *Dcn,
                           ULONG HpdIdx)
{
    PHX_DUAL_KMD_CTX ioCtx = { Device, Kmd, Dcn };
    BOOLEAN sense = FALSE;
    PHX_EXT_STATE state;
    BOOLEAN samePort;

    if (!PhxDualKmdAckHpdEngine(&ioCtx, HpdIdx, TRUE, FALSE, &sense)) return;
    if (!sense) {
        BOOLEAN notify = FALSE;
        PhxDualKmdExtLock(Dcn);
        if (Dcn->ExtPipe.State != PHX_EXT_STATE_IDLE &&
            Dcn->ExtPipe.Port.HpdEngine == HpdIdx &&
            (Dcn->ExtPipe.State != PHX_EXT_STATE_FAULT ||
             Dcn->ExtEdidParsed ||
             Bc250OtgIsBound(&Device->Otg[1]))) {
            (void)PhxDualKmdTeardownLocked(Device, Kmd, Dcn, TRUE, FALSE);
            notify = TRUE;
        }
        PhxDualKmdExtUnlock(Dcn);
        if (notify) {
            PhxDualKmdNotifyExternal(Device, Dcn, FALSE);
        }
        return;
    }

    PhxDualKmdExtLock(Dcn);
    state = Dcn->ExtPipe.State;
    samePort = ((state == PHX_EXT_STATE_ACTIVE || state == PHX_EXT_STATE_CONNECTED) &&
                Dcn->ExtPipe.Port.HpdEngine == HpdIdx)
                   ? TRUE
                   : FALSE;
    PhxDualKmdExtUnlock(Dcn);

    if (state == PHX_EXT_STATE_FAULT) {
        return;
    }
    if (state == PHX_EXT_STATE_IDLE) {
        if (InterlockedCompareExchange(&Dcn->HpdClosing, 0L, 0L) == 0L && !Dcn->HwAccessLost &&
            PhxDualKmdProbeExternalPort(Device, Kmd, Dcn, HpdIdx)) {
            PhxDualKmdNotifyExternal(Device, Dcn, TRUE);
        }
        return;
    }
    if (samePort && InterlockedCompareExchange(&Dcn->HpdClosing, 0L, 0L) == 0L && !Dcn->HwAccessLost) {
        PhxDualKmdHandleHpdReplugSamePort(Device, Kmd, Dcn, HpdIdx);
    }
}

static IO_WORKITEM_ROUTINE PhxDualKmdHpdWorkRoutine;
static void
PhxDualKmdHpdWorkRoutine(_In_ PDEVICE_OBJECT DeviceObject, _In_opt_ PVOID Context)
{
    BC250_DEVICE *device = (BC250_DEVICE *)Context;
    PHOENIX_KMD_STATE *kmd = (device != NULL) ? (PHOENIX_KMD_STATE *)device->PhoenixKmd : NULL;
    PHOENIX_DCN314_STATE *dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    UNREFERENCED_PARAMETER(DeviceObject);

    if (device == NULL || kmd == NULL || dcn == NULL) {
        return;
    }
    for (;;) {
        KIRQL irql;
        ULONG longMask = 0u, rxMask = 0u;
        ULONG hpdIdx;

        KeAcquireSpinLock(&dcn->HpdQueueLock, &irql);
        if (InterlockedCompareExchange(&dcn->HpdClosing, 0L, 0L) != 0L || dcn->HwAccessLost) {
            InterlockedExchange(&dcn->PendingHpdLongMask, 0L);
            InterlockedExchange(&dcn->PendingHpdRxMask, 0L);
            dcn->HpdWorkState = (LONG)PhxHpdWorkIdle;
            KeSetEvent(&dcn->HpdIdleEvent, IO_NO_INCREMENT, FALSE);
            KeReleaseSpinLock(&dcn->HpdQueueLock, irql);
            return;
        }
        longMask = (ULONG)InterlockedExchange(&dcn->PendingHpdLongMask, 0L) & 0x1Eu;
        rxMask = (ULONG)InterlockedExchange(&dcn->PendingHpdRxMask, 0L) & 0x1Eu;
        if (longMask == 0u && rxMask == 0u) {
            /* Atomic empty-mask check + idle transition + event signal under HpdQueueLock. */
            dcn->HpdWorkState = (LONG)PhxHpdWorkIdle;
            KeSetEvent(&dcn->HpdIdleEvent, IO_NO_INCREMENT, FALSE);
            KeReleaseSpinLock(&dcn->HpdQueueLock, irql);
            return;
        }
        KeReleaseSpinLock(&dcn->HpdQueueLock, irql);

        PhxDualKmdHandleHpdRx(device, kmd, dcn, rxMask);
        // A monitor can move to a lower-numbered port while reporting is off.
        // Process a departure before probing another port for the sole external pipe.
        PhxDualKmdExtLock(dcn);
        hpdIdx = dcn->ExtPipe.Port.HpdEngine;
        PhxDualKmdExtUnlock(dcn);
        if (hpdIdx < BC250_PHX_DCN314_HPD_COUNT && (longMask & (1ul << hpdIdx)) != 0ul) {
            PhxDualKmdHandleHpdLongOne(device, kmd, dcn, hpdIdx);
            longMask &= ~(1ul << hpdIdx);
        }
        for (hpdIdx = 1u; hpdIdx < BC250_PHX_DCN314_HPD_COUNT; hpdIdx++) {
            if ((longMask & (1ul << hpdIdx)) != 0ul) {
                PhxDualKmdHandleHpdLongOne(device, kmd, dcn, hpdIdx);
            }
        }
    }
}

/* Open the HPD worker and probe any external monitor already connected at boot.
 * M2 rule: performs ZERO MMIO writes when all external ports are HPD_LOW.
 * External HPD interrupts are enabled only when Windows calls ENABLEHPD. */
NTSTATUS
PhoenixDcn314HpdOpen(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd = (Device != NULL) ? (PHOENIX_KMD_STATE *)Device->PhoenixKmd : NULL;
    PHOENIX_DCN314_STATE *dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    KIRQL irql;
    unsigned i;

    if (Device == NULL || kmd == NULL || dcn == NULL || !dcn->Initialized ||
        Device->PhysicalDeviceObject == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (dcn->HpdWorkItem == NULL) {
        dcn->HpdWorkItem = IoAllocateWorkItem(Device->PhysicalDeviceObject);
    }
    if (dcn->HpdWorkItem == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    KeAcquireSpinLock(&dcn->HpdQueueLock, &irql);
    InterlockedExchange(&dcn->HpdClosing, 0L);
    InterlockedExchange(&dcn->PendingHpdLongMask, 0L);
    InterlockedExchange(&dcn->PendingHpdRxMask, 0L);
    dcn->HpdWorkState = (LONG)PhxHpdWorkIdle;
    KeSetEvent(&dcn->HpdIdleEvent, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&dcn->HpdQueueLock, irql);

    /* Probe any external sink already plugged in at boot from passive ExtSnapshot
     * only when Pipe 1 is still IDLE (skip on post-TDR HPD reopen of an active pipe). */
    PhxDualKmdExtLock(dcn);
    if (dcn->ExtPipe.State != PHX_EXT_STATE_IDLE) {
        PhxDualKmdExtUnlock(dcn);
        return STATUS_SUCCESS;
    }
    PhxDualKmdExtUnlock(dcn);
    (void)InterlockedExchange(&Device->PhxExtFaultTeardownLogged, 0L);

    for (i = 1u; dcn->ExtSnapshot.Valid && i < dcn->ExtSnapshot.PortCount && i < PHX_DDC_ENGINES; i++) {
        if (!dcn->ExtSnapshot.RouteResolved[i] ||
            dcn->ExtSnapshot.PortStatus[i].Hpd != PHX_HPD_HIGH ||
            dcn->ExtSnapshot.Routes[i].HpdEngine < 1u) {
            continue;
        }
        if (PhxDualKmdProbeExternalPort(Device, kmd, dcn, dcn->ExtSnapshot.Routes[i].HpdEngine)) {
            break;
        }
    }
    return STATUS_SUCCESS;
}

void
PhoenixDcn314HpdClose(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *kmd = (Device != NULL) ? (PHOENIX_KMD_STATE *)Device->PhoenixKmd : NULL;
    PHOENIX_DCN314_STATE *dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    KIRQL irql;
    BOOLEAN waitNeeded = FALSE;

    if (Device == NULL || kmd == NULL || dcn == NULL || !dcn->Initialized) {
        return;
    }
    /* First prevent new queueing and cancel any unstarted pending masks. */
    KeAcquireSpinLock(&dcn->HpdQueueLock, &irql);
    InterlockedExchange(&dcn->HpdClosing, 1L);
    InterlockedExchange(&dcn->PendingHpdLongMask, 0L);
    InterlockedExchange(&dcn->PendingHpdRxMask, 0L);
    waitNeeded = (dcn->HpdWorkState == (LONG)PhxHpdWorkRunning) ? TRUE : FALSE;
    KeReleaseSpinLock(&dcn->HpdQueueLock, irql);

    /* Wait for any in-flight worker OUTSIDE ExtPipeLock so the worker cannot
     * deadlock waiting on ExtPipeLock while draining. */
    if (waitNeeded) {
        (void)KeWaitForSingleObject(&dcn->HpdIdleEvent, Executive, KernelMode, FALSE, NULL);
    }

    PhxDualKmdExtLock(dcn);
    (void)PhxDualKmdConfigureExternalHpdIrq(Device, kmd, dcn, FALSE);
    PhxDualKmdExtUnlock(dcn);

    KeAcquireSpinLock(&dcn->HpdQueueLock, &irql);
    dcn->HpdWorkState = (LONG)PhxHpdWorkClosed;
    KeReleaseSpinLock(&dcn->HpdQueueLock, irql);

    if (dcn->HpdWorkItem != NULL) {
        IoFreeWorkItem(dcn->HpdWorkItem);
        dcn->HpdWorkItem = NULL;
    }
}

void
PhoenixDcn314QueueHpdWork(_Inout_ BC250_DEVICE *Device,
                          ULONG LongMask,
                          ULONG RxMask)
{
    PHOENIX_KMD_STATE *kmd = (Device != NULL) ? (PHOENIX_KMD_STATE *)Device->PhoenixKmd : NULL;
    PHOENIX_DCN314_STATE *dcn = (kmd != NULL) ? &kmd->Dcn314 : NULL;
    KIRQL irql;
    BOOLEAN shouldQueue = FALSE;

    if (dcn == NULL || !dcn->Initialized || dcn->HwAccessLost) {
        return;
    }
    KeAcquireSpinLock(&dcn->HpdQueueLock, &irql);
    if (InterlockedCompareExchange(&dcn->HpdClosing, 0L, 0L) == 0L &&
        !dcn->HwAccessLost && dcn->HpdWorkItem != NULL &&
        dcn->HpdWorkState != (LONG)PhxHpdWorkClosed &&
        ((LongMask & 0x1Eu) != 0u || (RxMask & 0x1Eu) != 0u)) {
        InterlockedOr(&dcn->PendingHpdLongMask, (LONG)(LongMask & 0x1Eu));
        InterlockedOr(&dcn->PendingHpdRxMask, (LONG)(RxMask & 0x1Eu));
        if (dcn->HpdWorkState == (LONG)PhxHpdWorkIdle) {
            dcn->HpdWorkState = (LONG)PhxHpdWorkRunning;
            KeClearEvent(&dcn->HpdIdleEvent);
            shouldQueue = TRUE;
        }
    }
    KeReleaseSpinLock(&dcn->HpdQueueLock, irql);

    if (shouldQueue) {
        IoQueueWorkItem(dcn->HpdWorkItem, PhxDualKmdHpdWorkRoutine, DelayedWorkQueue, Device);
    }
}

#endif /* defined(AMDGPU_WDDM_PHOENIX_KMD) */
