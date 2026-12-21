// Pure HDMI-CEC tunneling over DP AUX protocol implementation (VESA DP 1.4a DPCD 0x3000-0x302F).
// Clean-room implementation using extracted MIT DPCD constants from dpcd_constants.inc.
#include "bc250_dp_cec.h"
#include "bc250_dp_train.h"
#include "dpcd_constants.inc"
#include <string.h>

static int IoValid(const BC250_DP_CEC_IO *Io)
{
    return Io != NULL && Io->Current != NULL && Io->Read != NULL && Io->Write != NULL;
}

static uint64_t ReadNowUs(const BC250_DP_CEC_IO *Io)
{
    return (Io != NULL && Io->NowUs != NULL) ? Io->NowUs(Io->Context) : 0ull;
}

static unsigned Popcount15(uint16_t Mask)
{
    unsigned v = (unsigned)(Mask & 0x7FFFu);
    unsigned count = 0u;
    while (v != 0u) {
        count += v & 1u;
        v >>= 1u;
    }
    return count;
}

static void ClearRxRing(BC250_DP_CEC_STATE *State)
{
    State->RxHead = 0u;
    State->RxCountQueued = 0u;
    memset(State->RxRing, 0, sizeof(State->RxRing));
}

void Bc250DpCecPushRx(BC250_DP_CEC_STATE *State, const uint8_t *Data, uint8_t Length,
    uint8_t RxInfo, uint64_t TimestampUs)
{
    uint32_t slot;
    BC250_DP_CEC_RX_FRAME *f;
    if (!State || !Data || Length == 0u || Length > BC250_DP_CEC_MAX_MSG_BYTES) return;
    if (State->RxCountQueued >= BC250_DP_CEC_RX_RING_SLOTS) {
        // Drop oldest frame so newest remote/TV command is preserved; monotonic Seq reveals gap.
        State->RxHead = (uint8_t)((State->RxHead + 1u) % BC250_DP_CEC_RX_RING_SLOTS);
        State->RxCountQueued = (uint8_t)(BC250_DP_CEC_RX_RING_SLOTS - 1u);
        State->RxRingOverflows++;
    }
    slot = (uint32_t)((State->RxHead + State->RxCountQueued) % BC250_DP_CEC_RX_RING_SLOTS);
    f = &State->RxRing[slot];
    memset(f, 0, sizeof(*f));
    if (State->NextRxSeq == 0ull) State->NextRxSeq = 1ull;
    f->Seq = State->NextRxSeq++;
    f->TimestampUs = TimestampUs;
    memcpy(f->Data, Data, Length);
    f->Length = Length;
    f->RxInfo = RxInfo;
    State->RxCountQueued++;
    State->RxCount++;
}

// Harvest RX frame and overflow count from already-read DPCD 0x3004 flags BEFORE W1C clear.
static enum BC250_DP_CEC_STATUS HarvestRxLocked(const BC250_DP_CEC_IO *Io, BC250_DP_CEC_STATE *State,
    uint8_t IrqFlags)
{
    if (IrqFlags & DP_CEC_RX_MESSAGE_OVERFLOW) {
        State->RxHwOverflows++;
    }
    if (IrqFlags & DP_CEC_RX_MESSAGE_INFO_VALID) {
        uint8_t rxInfo = 0u;
        uint8_t buf[BC250_DP_CEC_MAX_MSG_BYTES];
        uint32_t len;
        if (!Io->Current(Io->Context)) return BC250_DP_CEC_CANCELLED;
        if (Io->Read(Io->Context, DP_CEC_RX_MESSAGE_INFO, &rxInfo, 1u) != 0)
            return BC250_DP_CEC_IO_ERROR;
        len = (uint32_t)((rxInfo & DP_CEC_RX_MESSAGE_LEN_MASK) >> DP_CEC_RX_MESSAGE_LEN_SHIFT) + 1u;
        if (len > BC250_DP_CEC_MAX_MSG_BYTES) len = BC250_DP_CEC_MAX_MSG_BYTES;
        memset(buf, 0, sizeof(buf));
        if (!Io->Current(Io->Context)) return BC250_DP_CEC_CANCELLED;
        if (Io->Read(Io->Context, DP_CEC_RX_MESSAGE_BUFFER, buf, len) != 0)
            return BC250_DP_CEC_IO_ERROR;
        Bc250DpCecPushRx(State, buf, (uint8_t)len, rxInfo, ReadNowUs(Io));
    }
    return BC250_DP_CEC_OK;
}

static enum BC250_DP_CEC_STATUS WriteIrqClear(const BC250_DP_CEC_IO *Io, uint8_t IrqFlags,
    int ClearEsi1)
{
    if (IrqFlags != 0u) {
        if (!Io->Current(Io->Context)) return BC250_DP_CEC_CANCELLED;
        if (Io->Write(Io->Context, DP_CEC_TUNNELING_IRQ_FLAGS, &IrqFlags, 1u) != 0)
            return BC250_DP_CEC_IO_ERROR;
    }
    if (ClearEsi1) {
        uint8_t esiClear = DP_CEC_IRQ;
        if (!Io->Current(Io->Context)) return BC250_DP_CEC_CANCELLED;
        if (Io->Write(Io->Context, DP_DEVICE_SERVICE_IRQ_VECTOR_ESI1, &esiClear, 1u) != 0)
            return BC250_DP_CEC_IO_ERROR;
    }
    return BC250_DP_CEC_OK;
}

static enum BC250_DP_CEC_TX_STATUS DecodeTxFlags(uint8_t IrqFlags)
{
    // Prioritize explicit error bits if hardware reports multiple flags simultaneously.
    if (IrqFlags & DP_CEC_TX_LINE_ERROR) return BC250_DP_CEC_TX_LINE_ERROR;
    if (IrqFlags & DP_CEC_TX_ADDRESS_NACK_ERROR) return BC250_DP_CEC_TX_ADDR_NACK;
    if (IrqFlags & DP_CEC_TX_DATA_NACK_ERROR) return BC250_DP_CEC_TX_DATA_NACK;
    if (IrqFlags & DP_CEC_TX_MESSAGE_SENT) return BC250_DP_CEC_TX_OK;
    return BC250_DP_CEC_TX_NONE;
}

int Bc250DpCecProbeEligible(const uint8_t *Dpcd, const uint8_t *ExtDpcd)
{
    if (!Dpcd) return 0;
    if (Bc250DpRevAtLeast14(Dpcd, ExtDpcd)) return 1;
    if ((Dpcd[DP_DOWNSTREAMPORT_PRESENT] & DP_DWN_STRM_PORT_PRESENT) != 0u) return 1;
    return 0;
}

void Bc250DpCecStateInit(BC250_DP_CEC_STATE *State)
{
    if (!State) return;
    memset(State, 0, sizeof(*State));
    State->PhysAddr = BC250_DP_CEC_PHYS_INVALID;
    State->NextRxSeq = 1ull;
}

void Bc250DpCecStateAttach(BC250_DP_CEC_STATE *State, uint32_t Generation, int IsDpSink,
    int CecCapsRead, uint8_t CecCaps, int HasPhysAddr, uint16_t PhysAddr)
{
    uint64_t nextSeq;
    uint32_t rxRingOv, rxHwOv, txCount, rxCount;
    if (!State) return;
    nextSeq = State->NextRxSeq ? State->NextRxSeq : 1ull;
    rxRingOv = State->RxRingOverflows;
    rxHwOv = State->RxHwOverflows;
    txCount = State->TxCount;
    rxCount = State->RxCount;
    memset(State, 0, sizeof(*State));
    State->Generation = Generation;
    State->NextRxSeq = nextSeq;
    State->RxRingOverflows = rxRingOv;
    State->RxHwOverflows = rxHwOv;
    State->TxCount = txCount;
    State->RxCount = rxCount;
    State->Connected = IsDpSink ? 1u : 0u;
    if (IsDpSink && CecCapsRead && (CecCaps & DP_CEC_TUNNELING_CAPABLE)) {
        State->CecCaps = CecCaps;
        State->Supported = 1u;
    } else {
        State->CecCaps = (IsDpSink && CecCapsRead) ? CecCaps : 0u;
        State->Supported = 0u;
    }
    if (IsDpSink && HasPhysAddr && PhysAddr != BC250_DP_CEC_PHYS_INVALID) {
        State->HasPhysAddr = 1u;
        State->PhysAddr = PhysAddr;
    } else {
        State->HasPhysAddr = 0u;
        State->PhysAddr = BC250_DP_CEC_PHYS_INVALID;
    }
}

void Bc250DpCecStateDetach(BC250_DP_CEC_STATE *State)
{
    if (!State) return;
    State->Connected = 0u;
    State->Supported = 0u;
    State->CecCaps = 0u;
    State->Enabled = 0u;
    State->Snooping = 0u;
    State->LogicalAddrMask = 0u;
    State->DesiredEnabled = 0u;
    State->DesiredSnooping = 0u;
    State->DesiredLogicalAddrMask = 0u;
    State->Suspended = 0u;
    State->HasPhysAddr = 0u;
    State->PhysAddr = BC250_DP_CEC_PHYS_INVALID;
    State->LastTxIrqFlags = 0u;
    ClearRxRing(State);
}

int Bc250DpCecPopRx(BC250_DP_CEC_STATE *State, BC250_DP_CEC_RX_FRAME *OutFrame)
{
    if (!State || !OutFrame) return 0;
    if (State->RxCountQueued == 0u) {
        memset(OutFrame, 0, sizeof(*OutFrame));
        return 0;
    }
    *OutFrame = State->RxRing[State->RxHead];
    memset(&State->RxRing[State->RxHead], 0, sizeof(State->RxRing[State->RxHead]));
    State->RxHead = (uint8_t)((State->RxHead + 1u) % BC250_DP_CEC_RX_RING_SLOTS);
    State->RxCountQueued--;
    return 1;
}

enum BC250_DP_CEC_STATUS Bc250DpCecSetConfig(const BC250_DP_CEC_IO *Io, BC250_DP_CEC_STATE *State,
    int Enable, int Snooping, uint16_t LogicalAddrMask)
{
    uint8_t ctrl = 0u;
    uint8_t laBytes[2] = { 0u, 0u };
    if (!IoValid(Io) || !State) return BC250_DP_CEC_ARGUMENT;
    if (!State->Connected || !State->Supported || State->Suspended) return BC250_DP_CEC_UNSUPPORTED;
    if (!Io->Current(Io->Context)) return BC250_DP_CEC_CANCELLED;

    if (!Enable) {
        if (Snooping) return BC250_DP_CEC_ARGUMENT;
        if (Io->Write(Io->Context, DP_CEC_TUNNELING_CONTROL, &ctrl, 1u) != 0)
            return BC250_DP_CEC_IO_ERROR;
        if (!Io->Current(Io->Context)) return BC250_DP_CEC_CANCELLED;
        if (Io->Write(Io->Context, DP_CEC_LOGICAL_ADDRESS_MASK, laBytes, 2u) != 0)
            return BC250_DP_CEC_IO_ERROR;
        State->Enabled = 0u;
        State->Snooping = 0u;
        State->LogicalAddrMask = 0u;
        State->DesiredEnabled = 0u;
        State->DesiredSnooping = 0u;
        State->DesiredLogicalAddrMask = 0u;
        ClearRxRing(State);
        return BC250_DP_CEC_OK;
    }

    if (Snooping && !(State->CecCaps & DP_CEC_SNOOPING_CAPABLE))
        return BC250_DP_CEC_UNSUPPORTED;
    if (!(State->CecCaps & DP_CEC_MULTIPLE_LA_CAPABLE) && Popcount15(LogicalAddrMask) > 1u)
        return BC250_DP_CEC_UNSUPPORTED;

    laBytes[0] = (uint8_t)(LogicalAddrMask & 0xFFu);
    laBytes[1] = (uint8_t)((LogicalAddrMask >> 8) & 0xFFu);
    ctrl = (uint8_t)(DP_CEC_TUNNELING_ENABLE | (Snooping ? DP_CEC_SNOOPING_ENABLE : 0u));

    // Write logical address mask BEFORE enabling tunneling so no frame arrives under a stale mask.
    if (Io->Write(Io->Context, DP_CEC_LOGICAL_ADDRESS_MASK, laBytes, 2u) != 0)
        return BC250_DP_CEC_IO_ERROR;
    if (!Io->Current(Io->Context)) return BC250_DP_CEC_CANCELLED;
    if (Io->Write(Io->Context, DP_CEC_TUNNELING_CONTROL, &ctrl, 1u) != 0)
        return BC250_DP_CEC_IO_ERROR;

    State->Enabled = 1u;
    State->Snooping = Snooping ? 1u : 0u;
    State->LogicalAddrMask = LogicalAddrMask;
    State->DesiredEnabled = 1u;
    State->DesiredSnooping = Snooping ? 1u : 0u;
    State->DesiredLogicalAddrMask = LogicalAddrMask;
    return BC250_DP_CEC_OK;
}

enum BC250_DP_CEC_STATUS Bc250DpCecTransmit(const BC250_DP_CEC_IO *Io, BC250_DP_CEC_STATE *State,
    const uint8_t *Msg, uint32_t MsgLen, uint32_t Retries,
    uint32_t *OutRetries, enum BC250_DP_CEC_TX_STATUS *OutTxStatus)
{
    uint32_t clampedRetries;
    uint8_t txInfo = 0u, irqFlags = 0u, txCmd;
    uint64_t startUs;
    enum BC250_DP_CEC_STATUS st;
    enum BC250_DP_CEC_TX_STATUS txSt = BC250_DP_CEC_TX_NONE;
    const uint8_t txMask = (uint8_t)(DP_CEC_TX_MESSAGE_SENT | DP_CEC_TX_LINE_ERROR |
        DP_CEC_TX_ADDRESS_NACK_ERROR | DP_CEC_TX_DATA_NACK_ERROR);

    if (OutTxStatus) *OutTxStatus = BC250_DP_CEC_TX_NONE;
    if (OutRetries) *OutRetries = 0u;
    if (!IoValid(Io) || !Io->NowUs || !Io->DelayUs || !State || !Msg ||
        MsgLen == 0u || MsgLen > BC250_DP_CEC_MAX_MSG_BYTES) {
        return BC250_DP_CEC_ARGUMENT;
    }
    clampedRetries = Retries > BC250_DP_CEC_MAX_RETRIES ? BC250_DP_CEC_MAX_RETRIES : Retries;
    if (OutRetries) *OutRetries = clampedRetries;

    if (!State->Connected || !State->Supported || State->Suspended) return BC250_DP_CEC_UNSUPPORTED;
    if (!State->Enabled) return BC250_DP_CEC_NOT_ENABLED;
    if (!Io->Current(Io->Context)) {
        if (OutTxStatus) *OutTxStatus = BC250_DP_CEC_TX_ABORTED;
        return BC250_DP_CEC_CANCELLED;
    }

    // Refuse if a previous TX is still marked active in hardware.
    if (Io->Read(Io->Context, DP_CEC_TX_MESSAGE_INFO, &txInfo, 1u) != 0) {
        if (OutTxStatus) *OutTxStatus = BC250_DP_CEC_TX_IO_ERROR;
        return BC250_DP_CEC_IO_ERROR;
    }
    if (txInfo & DP_CEC_TX_MESSAGE_SEND) {
        if (OutTxStatus) *OutTxStatus = BC250_DP_CEC_TX_BUSY;
        return BC250_DP_CEC_BUSY;
    }

    // Drain any pre-existing RX/TX IRQ flags before arming TX so we never confuse an old TX bit.
    if (!Io->Current(Io->Context)) {
        if (OutTxStatus) *OutTxStatus = BC250_DP_CEC_TX_ABORTED;
        return BC250_DP_CEC_CANCELLED;
    }
    if (Io->Read(Io->Context, DP_CEC_TUNNELING_IRQ_FLAGS, &irqFlags, 1u) != 0) {
        if (OutTxStatus) *OutTxStatus = BC250_DP_CEC_TX_IO_ERROR;
        return BC250_DP_CEC_IO_ERROR;
    }
    if (irqFlags != 0u) {
        st = HarvestRxLocked(Io, State, irqFlags);
        if (st != BC250_DP_CEC_OK) {
            if (OutTxStatus) *OutTxStatus = (st == BC250_DP_CEC_CANCELLED) ?
                BC250_DP_CEC_TX_ABORTED : BC250_DP_CEC_TX_IO_ERROR;
            return st;
        }
        st = WriteIrqClear(Io, irqFlags, 0);
        if (st != BC250_DP_CEC_OK) {
            if (OutTxStatus) *OutTxStatus = (st == BC250_DP_CEC_CANCELLED) ?
                BC250_DP_CEC_TX_ABORTED : BC250_DP_CEC_TX_IO_ERROR;
            return st;
        }
    }

    // Write TX payload (0x3020) BEFORE writing TX command (0x3003).
    if (!Io->Current(Io->Context)) {
        if (OutTxStatus) *OutTxStatus = BC250_DP_CEC_TX_ABORTED;
        return BC250_DP_CEC_CANCELLED;
    }
    if (Io->Write(Io->Context, DP_CEC_TX_MESSAGE_BUFFER, Msg, MsgLen) != 0) {
        if (OutTxStatus) *OutTxStatus = BC250_DP_CEC_TX_IO_ERROR;
        return BC250_DP_CEC_IO_ERROR;
    }
    txCmd = (uint8_t)((((MsgLen - 1u) << DP_CEC_TX_MESSAGE_LEN_SHIFT) & DP_CEC_TX_MESSAGE_LEN_MASK) |
                      ((clampedRetries << DP_CEC_TX_RETRY_COUNT_SHIFT) & DP_CEC_TX_RETRY_COUNT_MASK) |
                      DP_CEC_TX_MESSAGE_SEND);
    if (!Io->Current(Io->Context)) {
        if (OutTxStatus) *OutTxStatus = BC250_DP_CEC_TX_ABORTED;
        return BC250_DP_CEC_CANCELLED;
    }
    if (Io->Write(Io->Context, DP_CEC_TX_MESSAGE_INFO, &txCmd, 1u) != 0) {
        if (OutTxStatus) *OutTxStatus = BC250_DP_CEC_TX_IO_ERROR;
        return BC250_DP_CEC_IO_ERROR;
    }

    startUs = Io->NowUs(Io->Context);
    for (;;) {
        if (!Io->Current(Io->Context)) {
            if (OutTxStatus) *OutTxStatus = BC250_DP_CEC_TX_ABORTED;
            return BC250_DP_CEC_CANCELLED;
        }
        irqFlags = 0u;
        if (Io->Read(Io->Context, DP_CEC_TUNNELING_IRQ_FLAGS, &irqFlags, 1u) != 0) {
            if (OutTxStatus) *OutTxStatus = BC250_DP_CEC_TX_IO_ERROR;
            return BC250_DP_CEC_IO_ERROR;
        }
        if (irqFlags != 0u) {
            st = HarvestRxLocked(Io, State, irqFlags);
            if (st != BC250_DP_CEC_OK) {
                if (OutTxStatus) *OutTxStatus = (st == BC250_DP_CEC_CANCELLED) ?
                    BC250_DP_CEC_TX_ABORTED : BC250_DP_CEC_TX_IO_ERROR;
                return st;
            }
            st = WriteIrqClear(Io, irqFlags, 1);
            if (st != BC250_DP_CEC_OK) {
                if (OutTxStatus) *OutTxStatus = (st == BC250_DP_CEC_CANCELLED) ?
                    BC250_DP_CEC_TX_ABORTED : BC250_DP_CEC_TX_IO_ERROR;
                return st;
            }
            if (irqFlags & txMask) {
                txSt = DecodeTxFlags(irqFlags);
                State->LastTxIrqFlags = irqFlags;
                State->TxCount++;
                if (OutTxStatus) *OutTxStatus = txSt;
                return BC250_DP_CEC_OK;
            }
        }
        if ((Io->NowUs(Io->Context) - startUs) >= BC250_DP_CEC_TX_TIMEOUT_US) {
            State->LastTxIrqFlags = 0u;
            if (OutTxStatus) *OutTxStatus = BC250_DP_CEC_TX_TIMEOUT;
            return BC250_DP_CEC_OK;
        }
        Io->DelayUs(Io->Context, BC250_DP_CEC_TX_STEP_US);
    }
}

enum BC250_DP_CEC_STATUS Bc250DpCecHandleIrq(const BC250_DP_CEC_IO *Io, BC250_DP_CEC_STATE *State,
    int *OutHandled)
{
    uint8_t esi1 = 0u, irqFlags = 0u;
    enum BC250_DP_CEC_STATUS st;
    if (OutHandled) *OutHandled = 0;
    if (!IoValid(Io) || !State) return BC250_DP_CEC_ARGUMENT;
    if (!State->Connected || !State->Supported || State->Suspended) return BC250_DP_CEC_OK;
    if (!Io->Current(Io->Context)) return BC250_DP_CEC_CANCELLED;

    if (Io->Read(Io->Context, DP_DEVICE_SERVICE_IRQ_VECTOR_ESI1, &esi1, 1u) != 0)
        return BC250_DP_CEC_IO_ERROR;
    if ((esi1 & DP_CEC_IRQ) == 0u) return BC250_DP_CEC_OK;
    if (OutHandled) *OutHandled = 1;

    if (!Io->Current(Io->Context)) return BC250_DP_CEC_CANCELLED;
    if (Io->Read(Io->Context, DP_CEC_TUNNELING_IRQ_FLAGS, &irqFlags, 1u) != 0)
        return BC250_DP_CEC_IO_ERROR;

    st = HarvestRxLocked(Io, State, irqFlags);
    if (st != BC250_DP_CEC_OK) return st;

    // Mandatory W1C order: clear 0x3004 FIRST, then clear ONLY DP_CEC_IRQ in 0x2004 SECOND.
    return WriteIrqClear(Io, irqFlags, 1);
}

enum BC250_DP_CEC_STATUS Bc250DpCecSuspend(const BC250_DP_CEC_IO *Io, BC250_DP_CEC_STATE *State)
{
    enum BC250_DP_CEC_STATUS st = BC250_DP_CEC_OK;
    if (!State) return BC250_DP_CEC_ARGUMENT;
    if (State->Connected && State->Supported && State->Enabled && IoValid(Io) &&
        Io->Current(Io->Context)) {
        uint8_t ctrl = 0u;
        if (Io->Write(Io->Context, DP_CEC_TUNNELING_CONTROL, &ctrl, 1u) != 0)
            st = BC250_DP_CEC_IO_ERROR;
    }
    State->Enabled = 0u;
    State->Snooping = 0u;
    State->LogicalAddrMask = 0u;
    State->Suspended = 1u;
    ClearRxRing(State);
    return st;
}

enum BC250_DP_CEC_STATUS Bc250DpCecResume(const BC250_DP_CEC_IO *Io, BC250_DP_CEC_STATE *State,
    uint32_t NewGeneration)
{
    uint8_t irqFlags = 0u;
    enum BC250_DP_CEC_STATUS st;
    if (!State) return BC250_DP_CEC_ARGUMENT;
    State->Generation = NewGeneration;
    State->Suspended = 0u;
    if (!State->Connected || !State->Supported || !State->DesiredEnabled) {
        State->Enabled = 0u;
        State->Snooping = 0u;
        State->LogicalAddrMask = 0u;
        return BC250_DP_CEC_OK;
    }
    if (!IoValid(Io)) return BC250_DP_CEC_ARGUMENT;
    if (!Io->Current(Io->Context)) return BC250_DP_CEC_CANCELLED;

    // Best-effort clear any stale IRQ flags from before sleep before re-arming.
    if (Io->Read(Io->Context, DP_CEC_TUNNELING_IRQ_FLAGS, &irqFlags, 1u) == 0 && irqFlags != 0u) {
        (void)WriteIrqClear(Io, irqFlags, 1);
    } else {
        (void)WriteIrqClear(Io, 0u, 1);
    }

    st = Bc250DpCecSetConfig(Io, State, 1, State->DesiredSnooping ? 1 : 0,
        State->DesiredLogicalAddrMask);
    if (st != BC250_DP_CEC_OK) {
        State->Enabled = 0u;
        State->Snooping = 0u;
        State->LogicalAddrMask = 0u;
    }
    return st;
}

void Bc250DpCecResumeChanged(BC250_DP_CEC_STATE *State)
{
    Bc250DpCecStateDetach(State);
}
