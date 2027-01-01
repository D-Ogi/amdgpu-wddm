/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: MIT AND PolyForm-Noncommercial-1.0.0 */
// DisplayPort AUX and the EDID read: see dpaux.h.
//
// PROVENANCE: Linux AMD display code (MIT), v6.18 7d0a66e4bb9081d75c82ec4957c50034cb0ea449: dc/dce/dce_aux.c
// acquire_engine, release_engine, submit_channel_request, get_channel_status, read_channel_reply and the retry
// limits of dce_aux_transfer_with_retries; dc/gpio/hw_ddc.c set_config. Our own code over those sequences, with
// every register named from dcn_2_0_1_offset.h / dcn_2_0_1_sh_mask.h through gen_regs.py.
#include "regs.generated.h"
#include "dcn_2_0_1_sh_mask.h"
#include "dpaux.h"
#include "edid.h"

#define R_CONTROL BC250_REG_DMU_DP_AUX0_AUX_CONTROL
#define R_SW_CONTROL BC250_REG_DMU_DP_AUX0_AUX_SW_CONTROL
#define R_ARB BC250_REG_DMU_DP_AUX0_AUX_ARB_CONTROL
#define R_INT BC250_REG_DMU_DP_AUX0_AUX_INTERRUPT_CONTROL
#define R_STATUS BC250_REG_DMU_DP_AUX0_AUX_SW_STATUS
#define R_DATA BC250_REG_DMU_DP_AUX0_AUX_SW_DATA
#define R_DDC_MASK BC250_REG_DMU_DC_GPIO_DDC1_MASK
#define R_AUX_CTRL5 BC250_REG_DMU_DC_GPIO_AUX_CTRL_5

#define SW_CAN_ACCESS_AUX 1ul                  // dce_aux.c: AUX_REG_RW_CNTL_STATUS values
#define DMCU_CAN_ACCESS_AUX 2ul

#define TRY(x) do { long s_ = (x); if (s_ < 0) return s_; } while (0)

static long WaitControl(BC250_DISP_IO* io, unsigned long mask, unsigned long want,
    unsigned long step, unsigned long count)
{
    unsigned long i,v;
    for (i=0;i<=count;++i) {
        TRY(Bc250DispRead(io,R_CONTROL,&v));
        if (Bc250DispGet(v,mask)==want) return 0;
        if (i<count) { TRY(Bc250DispStall(io,step)); }
    }
    return BC250_DISP_STATUS_TIMEOUT;
}

static long EnableAux(BC250_DISP_IO* io, unsigned long value)
{
    unsigned long field=Bc250DispGet(value,DP_AUX0_AUX_CONTROL__AUX_EN_MASK);
#define REG(r) 1 // DCN201 implements AUX_RESET; the extract only asks this question.
#define set_reg_field_value(v,w,r,f) ((v)=((v)&~DP_AUX0_##r##__##f##_MASK)|Bc250DispField(DP_AUX0_##r##__##f##_MASK,(w)))
#define REG_WRITE(r,v) TRY(Bc250DispWrite(io,BC250_REG_DMU_DP_AUX0_##r,(v)))
#define REG_WAIT(r,f,w,s,n) TRY(WaitControl(io,DP_AUX0_##r##__##f##_MASK,(w),(s),(n)))
#include "../shim/aux_enable.inc"
#undef REG_WAIT
#undef REG_WRITE
#undef set_reg_field_value
#undef REG
    return 0;
}

static long RecoverAux(BC250_DISP_IO* Io);

static long OpenAux(BC250_AUX_SESSION* Session, BC250_DISP_IO* Io, int Enable)
{
    unsigned long v;
    long status;

    Session->Io = Io;
    Session->Open = 0;
    Session->PadModeSet = 0;
    Session->ControlChanged = 0;
    Session->FirstCleanupStatus = 0;
    Session->ReleasePending = 0;
    Session->ReleaseStatus = 0;
    Session->CleanupStatus = 0;
    Session->Transactions = Session->Attempts = Session->Defers = Session->Timeouts = 0;
    Session->Invalid = Session->Nacks = Session->Busy = 0;
    Session->LastStatus = Session->LastReply = Session->LastResult = 0;
    Session->AuxControl = 0;
    if (Io->AuxPath && Io->AuxPath->RestoreFailure < 0) {
        Session->FirstCleanupStatus = Io->AuxPath->RestoreFailure;
        Session->CleanupStatus = RecoverAux(Io);
        if (Session->CleanupStatus < 0) return Session->CleanupStatus;
    }
    Session->Generation = Io->AuxPath ? Io->AuxPath->Generation : 0;
    TRY(Bc250DispRead(Io, R_CONTROL, &Session->AuxControl));
    TRY(Bc250DispRead(Io, R_DDC_MASK, &Session->DdcMaskBefore));
    TRY(Bc250DispRead(Io, R_AUX_CTRL5, &Session->AuxCtrl5Before));
    // Deviation from acquire_engine: an engine the firmware left disabled is not enabled and reset here. The GOP
    // reads the EDID itself, so an enabled engine is the expected state; anything else is a refusal to log.
    if (!(Session->AuxControl & DP_AUX0_AUX_CONTROL__AUX_EN_MASK) && !Enable) return BC250_DISP_STATUS_MISMATCH;
    TRY(Bc250DispRead(Io,R_ARB,&v));
    if (Bc250DispGet(v,DP_AUX0_AUX_ARB_CONTROL__AUX_REG_RW_CNTL_STATUS_MASK)>=DMCU_CAN_ACCESS_AUX)
        return BC250_DISP_STATUS_BUSY;
    // Record the cleanup obligation before the first attempted write. A failed
    // callback can mean a posted write followed by a failed readback.
    Session->Open=1;
    if (!(Session->AuxControl & DP_AUX0_AUX_CONTROL__AUX_EN_MASK)) {
        Session->ControlChanged=1;
        status=EnableAux(Io,Session->AuxControl);
        if (status<0) goto fail;
    }
    // hw_ddc.c set_config, GPIO_DDC_CONFIG_TYPE_MODE_AUX: AUX_PAD1_MODE 1 if it is 0, then DDC_PAD_I2CMODE 0.
    if ((Session->DdcMaskBefore & DC_GPIO_DDC1_MASK__AUX_PAD1_MODE_MASK) == 0) {
        Session->PadModeSet = 1;
        status=Bc250DispWrite(Io,R_DDC_MASK,Session->DdcMaskBefore | DC_GPIO_DDC1_MASK__AUX_PAD1_MODE_MASK);
        if (status<0) goto fail;
    }
    status=Bc250DispRead(Io,R_AUX_CTRL5,&v);
    if (status<0) goto fail;
    status=Bc250DispWrite(Io,R_AUX_CTRL5,v & ~DC_GPIO_AUX_CTRL_5__DDC_PAD1_I2CMODE_MASK);
    if (status<0) goto fail;
    return BC250_DISP_STATUS_SUCCESS;
fail:
    (void)Bc250AuxClose(Session);
    return status;
}

long Bc250AuxOpen(BC250_AUX_SESSION* Session, BC250_DISP_IO* Io)
{ return OpenAux(Session,Io,0); }

long Bc250AuxOpenForDetection(BC250_AUX_SESSION* Session, BC250_DISP_IO* Io)
{ return OpenAux(Session,Io,1); }

// Only a requested software grant can need a release. An unsuccessful write
// may have reached the engine. A retry samples the current owner and request.
static long ReleaseGrant(BC250_DISP_IO* io, int* Pending)
{
    unsigned long v, owner;
    long s;

    if (!*Pending) return BC250_DISP_STATUS_SUCCESS;
    TRY(Bc250DispRead(io, R_ARB, &v));
    owner = Bc250DispGet(v, DP_AUX0_AUX_ARB_CONTROL__AUX_REG_RW_CNTL_STATUS_MASK);
    if (owner >= DMCU_CAN_ACCESS_AUX) return BC250_DISP_STATUS_BUSY;
    if (owner == SW_CAN_ACCESS_AUX || (v & DP_AUX0_AUX_ARB_CONTROL__AUX_SW_USE_AUX_REG_REQ_MASK)) {
        v &= ~DP_AUX0_AUX_ARB_CONTROL__AUX_SW_USE_AUX_REG_REQ_MASK;
        s = Bc250DispWrite(io, R_ARB, v | DP_AUX0_AUX_ARB_CONTROL__AUX_SW_DONE_USING_AUX_REG_MASK);
        if (s < 0) return s;
    }
    *Pending = 0;
    return BC250_DISP_STATUS_SUCCESS;
}

static BC250_AUX_RESTORE SavedState(const BC250_AUX_SESSION* Session)
{
    BC250_AUX_RESTORE state;
    state.AuxCtrl5 = Session->AuxCtrl5Before & DC_GPIO_AUX_CTRL_5__DDC_PAD1_I2CMODE_MASK;
    state.Control = Session->AuxControl & (DP_AUX0_AUX_CONTROL__AUX_EN_MASK | DP_AUX0_AUX_CONTROL__AUX_RESET_MASK);
    state.ReleasePending = Session->ReleasePending;
    state.RestoreI2c = 1;
    state.RestorePad = Session->PadModeSet;
    state.RestoreControl = Session->ControlChanged;
    return state;
}

static void FinishGrant(BC250_AUX_SESSION* Session)
{
    BC250_AUX_PATH* path = Session->Io->AuxPath;
    long s = ReleaseGrant(Session->Io, &Session->ReleasePending);
    if (s >= 0) return;
    if (Session->ReleaseStatus >= 0) Session->ReleaseStatus = s;
    // One immediate retry. A failed transfer must not start another transaction.
    s = ReleaseGrant(Session->Io, &Session->ReleasePending);
    if (s < 0 && path) {
        path->RestoreFailure = Session->ReleaseStatus;
        path->Pending = SavedState(Session);
    }
}

// Read the owner immediately before each write. Do not replay a whole
// register, a completed step or a previous owner's callbacks.
static long RestoreField(BC250_DISP_IO* Io, unsigned long Offset, unsigned long Mask, unsigned long Bits)
{
    unsigned long v, arb;
    TRY(Bc250DispRead(Io, Offset, &v));
    TRY(Bc250DispRead(Io, R_ARB, &arb));
    if (Bc250DispGet(arb, DP_AUX0_AUX_ARB_CONTROL__AUX_REG_RW_CNTL_STATUS_MASK) >= DMCU_CAN_ACCESS_AUX ||
        (arb & DP_AUX0_AUX_ARB_CONTROL__AUX_SW_USE_AUX_REG_REQ_MASK)) return BC250_DISP_STATUS_BUSY;
    return Bc250DispWrite(Io, Offset, (v & ~Mask) | (Bits & Mask));
}

// One bounded pass. A callback can fail after posting a write.
// On retry take a new sample and change only the requested bits.
static long RestoreAux(BC250_DISP_IO* Io, BC250_AUX_RESTORE* State)
{
    TRY(ReleaseGrant(Io, &State->ReleasePending));
    if (State->RestoreI2c) {
        TRY(RestoreField(Io, R_AUX_CTRL5, DC_GPIO_AUX_CTRL_5__DDC_PAD1_I2CMODE_MASK, State->AuxCtrl5));
        State->RestoreI2c = 0;
    }
    if (State->RestorePad) {
        TRY(RestoreField(Io, R_DDC_MASK, DC_GPIO_DDC1_MASK__AUX_PAD1_MODE_MASK, 0));
        State->RestorePad = 0;
    }
    if (State->RestoreControl) {
        TRY(RestoreField(Io, R_CONTROL, DP_AUX0_AUX_CONTROL__AUX_EN_MASK | DP_AUX0_AUX_CONTROL__AUX_RESET_MASK,
                         State->Control));
        State->RestoreControl = 0;
    }
    return BC250_DISP_STATUS_SUCCESS;
}

static long RecoverAux(BC250_DISP_IO* Io)
{
    BC250_AUX_PATH* path = Io->AuxPath;
    if (!path->Pending.RestoreI2c && !path->Pending.RestorePad && !path->Pending.RestoreControl)
        return path->RestoreFailure;
    TRY(RestoreAux(Io, &path->Pending));
    Bc250AuxPathReset(path); // retire the old session even when the next Open fails
    return BC250_DISP_STATUS_SUCCESS;
}

long Bc250AuxClose(BC250_AUX_SESSION* Session)
{
    BC250_DISP_IO* io = Session->Io;
    BC250_AUX_PATH* path;
    long s;

    if (!Session->Open) return Session->CleanupStatus;
    path = io->AuxPath;
    if (path && Session->Generation != path->Generation) {
        // Power loss or recovery by another caller retired this session.
        s = BC250_DISP_STATUS_SUCCESS;
    } else if (path && path->RestoreFailure < 0) {
        s = RecoverAux(io);
        Session->ReleasePending = path->Pending.ReleasePending;
    } else {
        BC250_AUX_RESTORE state = SavedState(Session);
        s = RestoreAux(io, &state);
        Session->ReleasePending = state.ReleasePending;
        if (s < 0 && path) {
            path->RestoreFailure = s;
            path->Pending = state;
        }
    }
    if (s < 0 && Session->FirstCleanupStatus >= 0) Session->FirstCleanupStatus = s;
    Session->CleanupStatus = s;
    if (s >= 0) Session->Open = Session->ReleasePending = 0;
    return s;
}

// acquire_engine without the enable branch (Bc250AuxOpen checked AUX_EN): refuse when the DMCU holds the engine,
// request it for software, and require the grant.
static unsigned long Acquire(BC250_AUX_SESSION* Session)
{
    BC250_DISP_IO* Io = Session->Io;
    unsigned long v;
    if (Bc250DispRead(Io, R_ARB, &v) < 0) return BC250_AUX_REGISTER;
    if (Bc250DispGet(v, DP_AUX0_AUX_ARB_CONTROL__AUX_REG_RW_CNTL_STATUS_MASK) >= DMCU_CAN_ACCESS_AUX)
        return BC250_AUX_ENGINE_BUSY;
    // The request can be posted even if the write or grant readback fails.
    Session->ReleasePending = 1;
    v &= ~DP_AUX0_AUX_ARB_CONTROL__AUX_SW_DONE_USING_AUX_REG_MASK;
    if (Bc250DispWrite(Io, R_ARB, v | DP_AUX0_AUX_ARB_CONTROL__AUX_SW_USE_AUX_REG_REQ_MASK) < 0)
        return BC250_AUX_REGISTER;
    if (Bc250DispRead(Io, R_ARB, &v) < 0) return BC250_AUX_REGISTER;
    return Bc250DispGet(v, DP_AUX0_AUX_ARB_CONTROL__AUX_REG_RW_CNTL_STATUS_MASK) == SW_CAN_ACCESS_AUX
        ? BC250_AUX_OK : BC250_AUX_ENGINE_BUSY;
}

// REG_WAIT(AUX_SW_STATUS, AUX_SW_DONE, Want, 10, ...): poll in BC250_AUX_POLL_US stalls, at most
// BC250_AUX_WAIT_MAX_US. Returns the last status read, or a failure.
static long WaitDone(BC250_DISP_IO* Io, unsigned long Want, unsigned long* Status)
{
    unsigned long waited = 0;
    for (;;) {
        TRY(Bc250DispRead(Io, R_STATUS, Status));
        if (((*Status & DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK) != 0) == (Want != 0)) return BC250_DISP_STATUS_SUCCESS;
        if (waited >= BC250_AUX_WAIT_MAX_US) return BC250_DISP_STATUS_TIMEOUT;
        TRY(Bc250DispStall(Io, BC250_AUX_POLL_US));
        waited += BC250_AUX_POLL_US;
    }
}

// One attempt: submit_channel_request, get_channel_status and read_channel_reply. *Result is the engine's verdict;
// *Reply the reply code when the engine returned one; Data and *Got the reply's data bytes for an ACK.
static long Attempt(BC250_AUX_SESSION* Session, unsigned long Action, unsigned long Address, unsigned char* Data,
                    unsigned long Length, int IsWrite, unsigned long* Result, unsigned long* Reply, unsigned long* Got)
{
    BC250_DISP_IO* io = Session->Io;
    unsigned long v, status, bytes, i, wr;
    long s;

    *Result = BC250_AUX_REGISTER;
    *Reply = 0;
    *Got = 0;
    Session->Attempts++;
    // AUX_SW_DONE_ACK, then wait for SW_DONE to drop.
    TRY(Bc250DispUpdate(io, R_INT, DP_AUX0_AUX_INTERRUPT_CONTROL__AUX_SW_DONE_ACK_MASK,
                        DP_AUX0_AUX_INTERRUPT_CONTROL__AUX_SW_DONE_ACK_MASK));
    s = WaitDone(io, 0, &status);
    if (s == BC250_DISP_STATUS_TIMEOUT) { *Result = BC250_AUX_TIMEOUT; return BC250_DISP_STATUS_SUCCESS; }
    TRY(s);
    // The header (action and the 20-bit address) is 3 bytes, a length byte follows when Length is not 0, and a
    // write carries its payload. START_DELAY 0, as amdgpu's EDID and DPCD requests on unit A.
    wr = (Length ? 4ul : 3ul) + (IsWrite ? Length : 0ul);
    TRY(Bc250DispUpdate(io, R_SW_CONTROL,
                        DP_AUX0_AUX_SW_CONTROL__AUX_SW_START_DELAY_MASK | DP_AUX0_AUX_SW_CONTROL__AUX_SW_WR_BYTES_MASK,
                        Bc250DispField(DP_AUX0_AUX_SW_CONTROL__AUX_SW_WR_BYTES_MASK, wr)));
    // REG_UPDATE_4(AUX_SW_DATA, INDEX 0, DATA_RW 0, AUTOINCREMENT_DISABLE 1, DATA header) sets the index; the
    // REG_SETs after it reuse that value with AUTOINCREMENT_DISABLE 0.
    TRY(Bc250DispRead(io, R_DATA, &v));
    v &= ~(DP_AUX0_AUX_SW_DATA__AUX_SW_INDEX_MASK | DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_RW_MASK |
           DP_AUX0_AUX_SW_DATA__AUX_SW_AUTOINCREMENT_DISABLE_MASK | DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK);
    TRY(Bc250DispWrite(io, R_DATA, v | DP_AUX0_AUX_SW_DATA__AUX_SW_AUTOINCREMENT_DISABLE_MASK |
                       Bc250DispField(DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK, Action | ((Address & 0xF0000ul) >> 16))));
    TRY(Bc250DispWrite(io, R_DATA, v | Bc250DispField(DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK, (Address & 0xFF00ul) >> 8)));
    TRY(Bc250DispWrite(io, R_DATA, v | Bc250DispField(DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK, Address & 0xFFul)));
    if (Length) TRY(Bc250DispWrite(io, R_DATA, v | Bc250DispField(DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK, Length - 1)));
    if (IsWrite)
        for (i = 0; i < Length; i++)
            TRY(Bc250DispWrite(io, R_DATA, v | Bc250DispField(DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK, Data[i])));
    TRY(Bc250DispUpdate(io, R_SW_CONTROL, DP_AUX0_AUX_SW_CONTROL__AUX_SW_GO_MASK, DP_AUX0_AUX_SW_CONTROL__AUX_SW_GO_MASK));

    // get_channel_status.
    s = WaitDone(io, 1, &status);
    Session->LastStatus = status;
    if (s == BC250_DISP_STATUS_TIMEOUT) { *Result = BC250_AUX_TIMEOUT; return BC250_DISP_STATUS_SUCCESS; }
    TRY(s);
    if (status & DP_AUX0_AUX_SW_STATUS__AUX_SW_HPD_DISCON_MASK) { *Result = BC250_AUX_HPD_DISCON; return BC250_DISP_STATUS_SUCCESS; }
    if (status & (DP_AUX0_AUX_SW_STATUS__AUX_SW_RX_TIMEOUT_STATE_MASK | DP_AUX0_AUX_SW_STATUS__AUX_SW_RX_TIMEOUT_MASK)) {
        *Result = BC250_AUX_TIMEOUT;
        return BC250_DISP_STATUS_SUCCESS;
    }
    if (status & (DP_AUX0_AUX_SW_STATUS__AUX_SW_RX_INVALID_STOP_MASK | DP_AUX0_AUX_SW_STATUS__AUX_SW_RX_RECV_NO_DET_MASK |
                  DP_AUX0_AUX_SW_STATUS__AUX_SW_RX_RECV_INVALID_H_MASK |
                  DP_AUX0_AUX_SW_STATUS__AUX_SW_RX_RECV_INVALID_L_MASK)) {
        *Result = BC250_AUX_INVALID_REPLY;
        return BC250_DISP_STATUS_SUCCESS;
    }
    bytes = Bc250DispGet(status, DP_AUX0_AUX_SW_STATUS__AUX_SW_REPLY_BYTE_COUNT_MASK);
    if (bytes == 0) { *Result = BC250_AUX_INVALID_REPLY; return BC250_DISP_STATUS_SUCCESS; }

    // read_channel_reply: REG_UPDATE_SEQ_3(AUX_SW_DATA, INDEX 0, AUTOINCREMENT_DISABLE 1, DATA_RW 1) is one read and
    // three writes, one field each (E03: 0x00000100, 0x80000100, 0x80000101 after a read of 0x00050100).
    TRY(Bc250DispRead(io, R_DATA, &v));
    v &= ~DP_AUX0_AUX_SW_DATA__AUX_SW_INDEX_MASK;
    TRY(Bc250DispWrite(io, R_DATA, v));
    v |= DP_AUX0_AUX_SW_DATA__AUX_SW_AUTOINCREMENT_DISABLE_MASK;
    TRY(Bc250DispWrite(io, R_DATA, v));
    v |= DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_RW_MASK;
    TRY(Bc250DispWrite(io, R_DATA, v));
    TRY(Bc250DispRead(io, R_DATA, &v));
    *Reply = Bc250DispGet(v, DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK) >> 4;
    *Result = BC250_AUX_OK;
    if (*Reply == BC250_AUX_REPLY_ACK) {
        bytes--;                                // the first byte was the reply code
        if (bytes > Length) { *Result = BC250_AUX_INVALID_REPLY; return BC250_DISP_STATUS_SUCCESS; }
        for (i = 0; i < bytes; i++) {
            TRY(Bc250DispRead(io, R_DATA, &v));
            if (!IsWrite) Data[i] = (unsigned char)Bc250DispGet(v, DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_MASK);
        }
        *Got = bytes;
    }
    return BC250_DISP_STATUS_SUCCESS;
}

// A retry needs a fresh grant. A failed acquisition finishes its own cleanup.
static long BeginAttempt(BC250_AUX_SESSION* Session, BC250_DISP_IO* Io)
{
    unsigned long result;
    Session->LastStatus = Session->LastReply = 0;
    Session->LastResult = BC250_AUX_REGISTER;
    if (Session->ReleasePending || Session->CleanupStatus < 0 ||
        (Io->AuxPath && (Io->AuxPath->RestoreFailure < 0 || Session->Generation != Io->AuxPath->Generation)))
        return BC250_DISP_STATUS_DEVICE;
    result = Acquire(Session);
    if (result == BC250_AUX_OK) return BC250_DISP_STATUS_SUCCESS;
    FinishGrant(Session);
    Session->LastReply = 0;
    Session->LastResult = result;
    if (result == BC250_AUX_ENGINE_BUSY) {
        Session->Busy++;
        return BC250_DISP_STATUS_BUSY;
    }
    return BC250_DISP_STATUS_DEVICE;
}

long Bc250AuxTransfer(BC250_AUX_SESSION* Session, unsigned long Action, unsigned long Address, unsigned char* Data,
                      unsigned long Length, unsigned long* Got)
{
    BC250_DISP_IO* io = Session->Io;
    const int isWrite = Action == BC250_AUX_DP_WRITE || Action == BC250_AUX_I2C_WRITE || Action == BC250_AUX_I2C_WRITE_MOT;
    unsigned long defers = 0, timeouts = 0, invalid = 0, result, reply, got;
    long s;

    *Got = 0;
    if (!Session->Open || Length > BC250_AUX_MAX_PAYLOAD || Address > 0xFFFFFul || (Length && Data == 0))
        return BC250_DISP_STATUS_INVALID;
    Session->Transactions++;
    for (;;) {
        TRY(BeginAttempt(Session, io));
        s = Attempt(Session, Action, Address, Data, Length, isWrite, &result, &reply, &got);
        FinishGrant(Session);
        Session->LastResult = s < 0 ? BC250_AUX_REGISTER : result;
        Session->LastReply = reply;
        if (s < 0) return s;
        switch (result) {
        case BC250_AUX_OK:
            if (reply == BC250_AUX_REPLY_ACK) { *Got = got; return BC250_DISP_STATUS_SUCCESS; }
            if (reply == BC250_AUX_REPLY_DEFER || reply == BC250_AUX_REPLY_I2C_DEFER) {
                Session->Defers++;
                if (++defers > BC250_AUX_DEFER_RETRIES) return BC250_DISP_STATUS_DEVICE;
                TRY(Bc250DispStall(io, BC250_AUX_DEFER_US));
                continue;
            }
            Session->Nacks++;                   // NACK, I2C NACK or a reply code nobody defines
            return BC250_DISP_STATUS_DEVICE;
        case BC250_AUX_TIMEOUT:
            Session->Timeouts++;
            if (++timeouts > BC250_AUX_TIMEOUT_RETRIES) return BC250_DISP_STATUS_TIMEOUT;
            continue;
        case BC250_AUX_INVALID_REPLY:
            Session->Invalid++;
            if (++invalid > BC250_AUX_INVALID_RETRIES) return BC250_DISP_STATUS_DEVICE;
            continue;
        default:                                // HPD low: the sink is gone, no retry
            return BC250_DISP_STATUS_DEVICE;
        }
    }
}

long Bc250AuxDpcdRead(BC250_AUX_SESSION* Session, unsigned long Address, unsigned char* Data, unsigned long Length)
{
    unsigned long done = 0, got;
    while (done < Length) {
        unsigned long n = Length - done > BC250_AUX_MAX_PAYLOAD ? BC250_AUX_MAX_PAYLOAD : Length - done;
        TRY(Bc250AuxTransfer(Session, BC250_AUX_DP_READ, Address + done, Data + done, n, &got));
        if (got == 0) {
            Session->LastResult = BC250_AUX_INVALID_REPLY;
            return BC250_DISP_STATUS_DEVICE;
        }
        done += got;                            // a short reply is followed by a request for the rest
    }
    return BC250_DISP_STATUS_SUCCESS;
}

long Bc250AuxDpcdSetIgnoreMsaTiming(BC250_AUX_SESSION* Session, int Enable)
{
    unsigned char cur = 0, next;
    unsigned long got = 0;
    if (!Session || !Session->Open) return BC250_DISP_STATUS_INVALID;
    TRY(Bc250AuxDpcdRead(Session, 0x0107ul, &cur, 1ul));
    next = Enable ? (unsigned char)(cur | 0x80u) : (unsigned char)(cur & ~0x80u);
    if (next == cur) return BC250_DISP_STATUS_SUCCESS;
    TRY(Bc250AuxTransfer(Session, BC250_AUX_DP_WRITE, 0x0107ul, &next, 1ul, &got));
    return BC250_DISP_STATUS_SUCCESS;
}

// One 128-byte block as amdgpu reads it on unit A (E03): the segment pointer when the block is past the first
// segment (not in the trace: unit A's EDID has two blocks), address-only write, the offset write, the read
// restart, 16-byte reads with MOT, and the address-only read without MOT, which is the stop.
static long ReadBlock(BC250_AUX_SESSION* Session, unsigned long Block, unsigned char* Out)
{
    unsigned char offset = (unsigned char)((Block & 1ul) * BC250_EDID_BLOCK);
    unsigned char segment = (unsigned char)(Block / 2ul);
    unsigned long done = 0, got;
    long s;

    if (segment != 0)
        TRY(Bc250AuxTransfer(Session, BC250_AUX_I2C_WRITE_MOT, BC250_AUX_SEGMENT_ADDRESS, &segment, 1, &got));
    TRY(Bc250AuxTransfer(Session, BC250_AUX_I2C_WRITE_MOT, BC250_AUX_EDID_ADDRESS, 0, 0, &got));
    TRY(Bc250AuxTransfer(Session, BC250_AUX_I2C_WRITE_MOT, BC250_AUX_EDID_ADDRESS, &offset, 1, &got));
    TRY(Bc250AuxTransfer(Session, BC250_AUX_I2C_READ_MOT, BC250_AUX_EDID_ADDRESS, 0, 0, &got));
    s = BC250_DISP_STATUS_SUCCESS;
    while (done < BC250_EDID_BLOCK) {
        unsigned long n = BC250_EDID_BLOCK - done > BC250_AUX_MAX_PAYLOAD ? BC250_AUX_MAX_PAYLOAD
                                                                                 : BC250_EDID_BLOCK - done;
        s = Bc250AuxTransfer(Session, BC250_AUX_I2C_READ_MOT, BC250_AUX_EDID_ADDRESS, Out + done, n, &got);
        if (s < 0) break;
        if (got == 0) {
            Session->LastResult = BC250_AUX_INVALID_REPLY;
            s = BC250_DISP_STATUS_DEVICE;
            break;
        }
        done += got;                            // an I2C read may come back short: the next request continues
    }
    // The stop, also after a failed read, so the sink's I2C state machine is not left mid-transfer.
    {
        unsigned long result = Session->LastResult, reply = Session->LastReply, status = Session->LastStatus;
        long stop = Bc250AuxTransfer(Session, BC250_AUX_I2C_READ, BC250_AUX_EDID_ADDRESS, 0, 0, &got);
        if (s >= 0) return stop;
        Session->LastResult = result;
        Session->LastReply = reply;
        Session->LastStatus = status;
    }
    return s;
}

long Bc250AuxReadEdid(BC250_AUX_SESSION* Session, unsigned char* Buffer, unsigned long Capacity, unsigned long* Length)
{
    unsigned long blocks, b;

    *Length = 0;
    if (Capacity < BC250_EDID_BLOCK) return BC250_DISP_STATUS_INVALID;
    TRY(ReadBlock(Session, 0, Buffer));
    *Length = BC250_EDID_BLOCK;
    blocks = 1ul + Buffer[126];
    if (blocks > Capacity / BC250_EDID_BLOCK) blocks = Capacity / BC250_EDID_BLOCK;
    for (b = 1; b < blocks; b++) {
        TRY(ReadBlock(Session, b, Buffer + b * BC250_EDID_BLOCK));
        *Length += BC250_EDID_BLOCK;
    }
    return BC250_DISP_STATUS_SUCCESS;
}
