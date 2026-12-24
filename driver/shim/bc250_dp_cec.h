/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Pure HDMI-CEC tunneling over DP AUX protocol logic (VESA DP 1.4a DPCD 0x3000-0x302F and
// DP_DEVICE_SERVICE_IRQ_VECTOR_ESI1 0x2004 bit 2). Zero WDK headers and zero MMIO access;
// all DP AUX I/O and delays go through caller callbacks so host tests verify every sequence.
#pragma once
#include "bc250_atom_types.h"

#define BC250_DP_CEC_MAX_MSG_BYTES  16u
#define BC250_DP_CEC_MAX_RETRIES    5u
#define BC250_DP_CEC_PHYS_INVALID   0xFFFFu
#define BC250_DP_CEC_RX_RING_SLOTS  8u
#define BC250_DP_CEC_TX_TIMEOUT_US  800000ull
#define BC250_DP_CEC_TX_STEP_US     10000u

// Capability bits exposed from DPCD 0x3000 (mirrors DP_CEC_*_CAPABLE).
#define BC250_DP_CEC_CAP_TUNNELING  0x01u
#define BC250_DP_CEC_CAP_SNOOPING   0x02u
#define BC250_DP_CEC_CAP_MULTI_LA   0x04u

// Transmit outcome codes (mapped 1:1 to BC250_CEC_TX_* in bc250kmd_escape.h).
enum BC250_DP_CEC_TX_STATUS {
    BC250_DP_CEC_TX_NONE        = 0,
    BC250_DP_CEC_TX_OK          = 1,
    BC250_DP_CEC_TX_ADDR_NACK   = 2,
    BC250_DP_CEC_TX_DATA_NACK   = 3,
    BC250_DP_CEC_TX_LINE_ERROR  = 4,
    BC250_DP_CEC_TX_TIMEOUT     = 5,
    BC250_DP_CEC_TX_BUSY        = 6,
    BC250_DP_CEC_TX_ABORTED     = 7,
    BC250_DP_CEC_TX_IO_ERROR    = 8
};

enum BC250_DP_CEC_STATUS {
    BC250_DP_CEC_OK             = 0,
    BC250_DP_CEC_ARGUMENT       = 1,
    BC250_DP_CEC_UNSUPPORTED    = 2,
    BC250_DP_CEC_NOT_ENABLED    = 3,
    BC250_DP_CEC_CANCELLED      = 4,
    BC250_DP_CEC_BUSY           = 5,
    BC250_DP_CEC_IO_ERROR       = 6
};

typedef struct BC250_DP_CEC_IO {
    void *Context;
    int (*Current)(void *Context);
    int (*Read)(void *Context, uint32_t Address, uint8_t *Data, uint32_t Length);
    int (*Write)(void *Context, uint32_t Address, const uint8_t *Data, uint32_t Length);
    uint64_t (*NowUs)(void *Context);
    void (*DelayUs)(void *Context, uint32_t Microseconds);
} BC250_DP_CEC_IO;

typedef struct BC250_DP_CEC_RX_FRAME {
    uint64_t Seq;
    uint64_t TimestampUs;
    uint8_t  Data[BC250_DP_CEC_MAX_MSG_BYTES];
    uint8_t  Length;    // 1..16
    uint8_t  RxInfo;    // raw DPCD 0x3002
    uint8_t  Reserved[6];
} BC250_DP_CEC_RX_FRAME;

typedef struct BC250_DP_CEC_STATE {
    uint32_t Generation;
    uint16_t PhysAddr;                // 0xFFFF when absent/invalid
    uint16_t LogicalAddrMask;         // active programmed mask (bit 15 = broadcast)
    uint16_t DesiredLogicalAddrMask;  // retained across S3/S4 suspend
    uint8_t  CecCaps;                 // raw DPCD 0x3000
    uint8_t  Supported;
    uint8_t  Enabled;
    uint8_t  Snooping;
    uint8_t  DesiredEnabled;
    uint8_t  DesiredSnooping;
    uint8_t  Suspended;
    uint8_t  HasPhysAddr;
    uint8_t  Connected;
    uint8_t  RxHead;                  // 0..(BC250_DP_CEC_RX_RING_SLOTS - 1)
    uint8_t  RxCountQueued;           // 0..BC250_DP_CEC_RX_RING_SLOTS
    uint8_t  Pad[3];
    uint64_t NextRxSeq;               // monotonic across driver lifetime (starts at 1)
    uint32_t RxRingOverflows;
    uint32_t RxHwOverflows;
    uint32_t TxCount;
    uint32_t RxCount;
    BC250_DP_CEC_RX_FRAME RxRing[BC250_DP_CEC_RX_RING_SLOTS];
} BC250_DP_CEC_STATE;

// True when a DP receiver/branch device should be probed for DPCD 0x3000 (DPCD >= 1.4 or
// downstream branch port present, matching VESA DP 1.4a and active DP-to-HDMI converters).
int Bc250DpCecProbeEligible(const uint8_t *Dpcd, const uint8_t *ExtDpcd);

// Initialize state once at adapter creation (sets PhysAddr = 0xFFFF, NextRxSeq = 1).
void Bc250DpCecStateInit(BC250_DP_CEC_STATE *State);

// Attach a newly published sink snapshot. Resets active and desired CEC config and RX ring
// while preserving NextRxSeq monotonicity.
void Bc250DpCecStateAttach(BC250_DP_CEC_STATE *State, uint32_t Generation, int IsDpSink,
    int CecCapsRead, uint8_t CecCaps, int HasPhysAddr, uint16_t PhysAddr);

// Detach sink on unplug or adapter stop (software only, no AUX I/O). Clears active, desired,
// capabilities, physical address, and RX ring while preserving NextRxSeq monotonicity.
void Bc250DpCecStateDetach(BC250_DP_CEC_STATE *State);

// Push one received frame into State->RxRing (assigning monotonic NextRxSeq and incrementing
// RxCount / RxRingOverflows on wrap). Useful for merging a lock-free AUX harvest batch under lock.
void Bc250DpCecPushRx(BC250_DP_CEC_STATE *State, const uint8_t *Data, uint8_t Length,
    uint8_t RxInfo, uint64_t TimestampUs);

// Pop the oldest queued RX frame from the ring. Returns 1 when a frame was popped, 0 when empty.
int Bc250DpCecPopRx(BC250_DP_CEC_STATE *State, BC250_DP_CEC_RX_FRAME *OutFrame);

// Program enable/snooping and logical address mask (bit 15 = broadcast). Validates capabilities
// (snooping and multi-LA) before touching AUX. On enable, writes 0x300E..0x300F before 0x3001;
// on disable, clears 0x3001 then 0x300E..0x300F and empties the RX ring.
enum BC250_DP_CEC_STATUS Bc250DpCecSetConfig(const BC250_DP_CEC_IO *Io, BC250_DP_CEC_STATE *State,
    int Enable, int Snooping, uint16_t LogicalAddrMask);

// Transmit one CEC frame (1..16 bytes, Retries clamped to 0..5) and poll 0x3004 passively up
// to BC250_DP_CEC_TX_TIMEOUT_US. Any concurrent RX frame seen in 0x3004 is harvested into
// State->RxRing before W1C-clearing 0x3004. Writes the clamped retry count to *OutRetries (if
// non-NULL) and the transmit outcome to *OutTxStatus.
enum BC250_DP_CEC_STATUS Bc250DpCecTransmit(const BC250_DP_CEC_IO *Io, BC250_DP_CEC_STATE *State,
    const uint8_t *Msg, uint32_t MsgLen, uint32_t Retries,
    uint32_t *OutRetries, enum BC250_DP_CEC_TX_STATUS *OutTxStatus);

// Service short-HPD DP_CEC_IRQ (0x2004 bit 2). Reads 0x2004; if bit 2 is clear, returns
// BC250_DP_CEC_OK without touching 0x3000..0x302F. Otherwise reads 0x3004, harvests any RX
// frame (0x3002 + 0x3010[len]), records HW overflow, W1Cs 0x3004 FIRST, then W1Cs ONLY
// DP_CEC_IRQ to 0x2004 SECOND. Sets *OutHandled = 1 when DP_CEC_IRQ was set.
enum BC250_DP_CEC_STATUS Bc250DpCecHandleIrq(const BC250_DP_CEC_IO *Io, BC250_DP_CEC_STATE *State,
    int *OutHandled);

// Best-effort suspend: writes 0x3001 = 0 when active, clears RX ring, marks Suspended = 1,
// and retains DesiredEnabled/DesiredSnooping/DesiredLogicalAddrMask for same-sink resume.
enum BC250_DP_CEC_STATUS Bc250DpCecSuspend(const BC250_DP_CEC_IO *Io, BC250_DP_CEC_STATE *State);

// Same-sink resume: updates Generation, clears Suspended = 0, and if DesiredEnabled was set,
// clears stale IRQ flags and re-applies 0x300E..0x300F then 0x3001. On AUX error, leaves
// Enabled = 0 cleanly.
enum BC250_DP_CEC_STATUS Bc250DpCecResume(const BC250_DP_CEC_IO *Io, BC250_DP_CEC_STATE *State,
    uint32_t NewGeneration);

// Changed-sink resume: drops all retained desired config and active state without AUX I/O.
void Bc250DpCecResumeChanged(BC250_DP_CEC_STATE *State);
