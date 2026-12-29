/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host unit tests for pure HDMI-CEC tunneling over DP AUX protocol (driver/shim/bc250_dp_cec.c).
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "../bc250kmd_escape.h"
#include "../../shim/bc250_dp_cec.h"
#include "../../shim/dpcd_constants.inc"

static unsigned g_checks, g_failures;
static void CheckImpl(int ok, unsigned line, const char *expr)
{
    ++g_checks;
    if (!ok) {
        ++g_failures;
        printf("FAIL line %u: %s\n", line, expr);
    }
}
#define CHECK(x) CheckImpl(!!(x), (unsigned)__LINE__, #x)

typedef struct CEC_OP_LOG {
    int Write;
    uint32_t Address;
    uint32_t Length;
    uint8_t Data[16];
} CEC_OP_LOG;

typedef struct CEC_MOCK {
    int Current;
    int CancelAfterOps;
    int FailReadAddr;
    int FailWriteAddr;
    uint64_t NowUs;
    uint32_t DelayCalls;
    uint8_t Esi1;
    uint8_t TxInfo;
    uint8_t IrqFlags;
    uint8_t IrqSchedule[8];
    uint32_t IrqScheduleLen;
    uint32_t IrqReadIdx;
    uint8_t RxInfo;
    uint8_t RxBuf[16];
    uint8_t TxBuf[16];
    uint32_t TxBufLen;
    uint8_t Control;
    uint8_t LaMask[2];
    CEC_OP_LOG Log[128];
    uint32_t LogCount;
} CEC_MOCK;

static void MockReset(CEC_MOCK *m)
{
    memset(m, 0, sizeof(*m));
    m->Current = 1;
    m->FailReadAddr = -1;
    m->FailWriteAddr = -1;
}

static void MockRecord(CEC_MOCK *m, int write, uint32_t addr, const uint8_t *data, uint32_t len)
{
    if (m->LogCount < 128u) {
        CEC_OP_LOG *e = &m->Log[m->LogCount++];
        e->Write = write;
        e->Address = addr;
        e->Length = len;
        if (len > 16u) len = 16u;
        if (data && len) memcpy(e->Data, data, len);
    }
    if (m->CancelAfterOps > 0 && (int)m->LogCount >= m->CancelAfterOps) {
        m->Current = 0;
    }
}

static int MockCurrent(void *ctx)
{
    return ((CEC_MOCK *)ctx)->Current;
}

static uint64_t MockNowUs(void *ctx)
{
    return ((CEC_MOCK *)ctx)->NowUs;
}

static void MockDelayUs(void *ctx, uint32_t us)
{
    CEC_MOCK *m = (CEC_MOCK *)ctx;
    m->NowUs += us;
    m->DelayCalls++;
}

static int MockRead(void *ctx, uint32_t addr, uint8_t *data, uint32_t len)
{
    CEC_MOCK *m = (CEC_MOCK *)ctx;
    if (m->FailReadAddr >= 0 && (uint32_t)m->FailReadAddr == addr) {
        MockRecord(m, 0, addr, NULL, len);
        return -1;
    }
    memset(data, 0, len);
    if (addr == DP_DEVICE_SERVICE_IRQ_VECTOR_ESI1 && len == 1u) {
        data[0] = m->Esi1;
    } else if (addr == DP_CEC_TUNNELING_CONTROL && len == 1u) {
        data[0] = m->Control;
    } else if (addr == DP_CEC_RX_MESSAGE_INFO && len == 1u) {
        data[0] = m->RxInfo;
    } else if (addr == DP_CEC_TX_MESSAGE_INFO && len == 1u) {
        data[0] = m->TxInfo;
    } else if (addr == DP_CEC_TUNNELING_IRQ_FLAGS && len == 1u) {
        if (m->IrqScheduleLen > 0u) {
            uint32_t idx = m->IrqReadIdx < m->IrqScheduleLen ? m->IrqReadIdx : (m->IrqScheduleLen - 1u);
            data[0] = m->IrqSchedule[idx];
            m->IrqReadIdx++;
        } else {
            data[0] = m->IrqFlags;
        }
    } else if (addr == DP_CEC_RX_MESSAGE_BUFFER && len <= 16u) {
        memcpy(data, m->RxBuf, len);
    } else {
        return -1;
    }
    MockRecord(m, 0, addr, data, len);
    return 0;
}

static int MockWrite(void *ctx, uint32_t addr, const uint8_t *data, uint32_t len)
{
    CEC_MOCK *m = (CEC_MOCK *)ctx;
    MockRecord(m, 1, addr, data, len);
    if (m->FailWriteAddr >= 0 && (uint32_t)m->FailWriteAddr == addr) {
        return -1;
    }
    if (addr == DP_DEVICE_SERVICE_IRQ_VECTOR_ESI1 && len == 1u) {
        m->Esi1 &= (uint8_t)~data[0];
        return 0;
    }
    if (addr == DP_CEC_TUNNELING_CONTROL && len == 1u) {
        m->Control = data[0];
        return 0;
    }
    if (addr == DP_CEC_LOGICAL_ADDRESS_MASK && len == 2u) {
        m->LaMask[0] = data[0];
        m->LaMask[1] = data[1];
        return 0;
    }
    if (addr == DP_CEC_TX_MESSAGE_BUFFER && len <= 16u) {
        memcpy(m->TxBuf, data, len);
        m->TxBufLen = len;
        return 0;
    }
    if (addr == DP_CEC_TX_MESSAGE_INFO && len == 1u) {
        m->TxInfo = data[0];
        return 0;
    }
    if (addr == DP_CEC_TUNNELING_IRQ_FLAGS && len == 1u) {
        m->IrqFlags &= (uint8_t)~data[0];
        return 0;
    }
    return -1;
}

static BC250_DP_CEC_IO MockIo(CEC_MOCK *m)
{
    BC250_DP_CEC_IO io;
    io.Context = m;
    io.Current = MockCurrent;
    io.Read = MockRead;
    io.Write = MockWrite;
    io.NowUs = MockNowUs;
    io.DelayUs = MockDelayUs;
    return io;
}

static void TestProbeAndAttach(void)
{
    uint8_t dpcd[16] = { 0 };
    uint8_t ext[16] = { 0 };
    BC250_DP_CEC_STATE st;

    CHECK(Bc250DpCecProbeEligible(NULL, NULL) == 0);
    dpcd[0] = 0x12u; dpcd[5] = 0x00u;
    CHECK(Bc250DpCecProbeEligible(dpcd, NULL) == 0);
    dpcd[5] = DP_DWN_STRM_PORT_PRESENT;
    CHECK(Bc250DpCecProbeEligible(dpcd, NULL) == 1);
    dpcd[5] = 0x00u; dpcd[0] = 0x14u;
    CHECK(Bc250DpCecProbeEligible(dpcd, NULL) == 1);
    dpcd[0] = 0x12u; dpcd[14] = DP_EXTENDED_RECEIVER_CAP_FIELD_PRESENT; ext[0] = 0x14u;
    CHECK(Bc250DpCecProbeEligible(dpcd, ext) == 1);

    Bc250DpCecStateInit(&st);
    CHECK(st.PhysAddr == BC250_DP_CEC_PHYS_INVALID && st.NextRxSeq == 1ull && !st.Supported && !st.Connected);

    // Non-DP sink (HDMI/DVI) fails closed.
    Bc250DpCecStateAttach(&st, 2u, 0, 1, 0x07u, 1, 0x1000u);
    CHECK(!st.Connected && !st.Supported && !st.HasPhysAddr && st.PhysAddr == BC250_DP_CEC_PHYS_INVALID);

    // DP sink without DPCD 0x3000 read or without tunneling bit fails closed.
    Bc250DpCecStateAttach(&st, 3u, 1, 0, 0x07u, 1, 0x1000u);
    CHECK(st.Connected && !st.Supported && st.HasPhysAddr && st.PhysAddr == 0x1000u);
    Bc250DpCecStateAttach(&st, 4u, 1, 1, 0x06u, 1, 0xFFFFu);
    CHECK(st.Connected && !st.Supported && !st.HasPhysAddr && st.PhysAddr == BC250_DP_CEC_PHYS_INVALID);

    // Capable DP sink with valid physical address.
    Bc250DpCecStateAttach(&st, 5u, 1, 1, 0x07u, 1, 0x2345u);
    CHECK(st.Generation == 5u && st.Connected && st.Supported && st.CecCaps == 0x07u);
    CHECK(st.HasPhysAddr && st.PhysAddr == 0x2345u);

    // Push a frame, then detach and verify NextRxSeq stays monotonic while ring & caps clear.
    {
        uint8_t f[2] = { 0x40u, 0x04u };
        Bc250DpCecPushRx(&st, f, 2u, 0x01u, 100ull);
        CHECK(st.RxCountQueued == 1u && st.NextRxSeq == 2ull);
    }
    Bc250DpCecStateDetach(&st);
    CHECK(!st.Connected && !st.Supported && !st.Enabled && !st.DesiredEnabled);
    CHECK(st.PhysAddr == BC250_DP_CEC_PHYS_INVALID && st.RxCountQueued == 0u && st.NextRxSeq == 2ull);
}

static void TestSetConfig(void)
{
    CEC_MOCK m;
    BC250_DP_CEC_IO io = MockIo(&m);
    BC250_DP_CEC_STATE st;

    Bc250DpCecStateInit(&st);
    MockReset(&m);

    // Unsupported sink refuses without AUX traffic.
    Bc250DpCecStateAttach(&st, 1u, 1, 1, 0x00u, 1, 0x1000u);
    CHECK(Bc250DpCecSetConfig(&io, &st, 1, 0, 0x8010u) == BC250_DP_CEC_UNSUPPORTED);
    CHECK(m.LogCount == 0u);

    // Tunneling only (no snooping, no multi-LA).
    Bc250DpCecStateAttach(&st, 2u, 1, 1, DP_CEC_TUNNELING_CAPABLE, 1, 0x1000u);
    CHECK(Bc250DpCecSetConfig(&io, &st, 1, 1, 0x8010u) == BC250_DP_CEC_UNSUPPORTED);
    CHECK(Bc250DpCecSetConfig(&io, &st, 1, 0, 0x0018u) == BC250_DP_CEC_UNSUPPORTED);
    CHECK(m.LogCount == 0u);

    // Broadcast bit 15 + 1 LA (0x8010) is valid without multi-LA.
    CHECK(Bc250DpCecSetConfig(&io, &st, 1, 0, 0x8010u) == BC250_DP_CEC_OK);
    CHECK(st.Enabled && !st.Snooping && st.LogicalAddrMask == 0x8010u && st.DesiredEnabled);
    CHECK(m.LogCount == 2u);
    // Strict order: 0x300E..0x300F BEFORE 0x3001.
    CHECK(m.Log[0].Write && m.Log[0].Address == DP_CEC_LOGICAL_ADDRESS_MASK && m.Log[0].Length == 2u);
    CHECK(m.Log[0].Data[0] == 0x10u && m.Log[0].Data[1] == 0x80u);
    CHECK(m.Log[1].Write && m.Log[1].Address == DP_CEC_TUNNELING_CONTROL && m.Log[1].Data[0] == DP_CEC_TUNNELING_ENABLE);

    // Disable with snooping=1 is rejected.
    CHECK(Bc250DpCecSetConfig(&io, &st, 0, 1, 0u) == BC250_DP_CEC_ARGUMENT);

    // Enqueue a frame, then disable: 0x3001=0 BEFORE 0x300E..0x300F=0, clears ring.
    {
        uint8_t msg[2] = { 0x04u, 0x8Fu };
        Bc250DpCecPushRx(&st, msg, 2u, 0x01u, 10ull);
        CHECK(st.RxCountQueued == 1u);
    }
    MockReset(&m);
    CHECK(Bc250DpCecSetConfig(&io, &st, 0, 0, 0u) == BC250_DP_CEC_OK);
    CHECK(!st.Enabled && !st.DesiredEnabled && st.LogicalAddrMask == 0u && st.RxCountQueued == 0u);
    CHECK(m.LogCount == 2u);
    CHECK(m.Log[0].Write && m.Log[0].Address == DP_CEC_TUNNELING_CONTROL && m.Log[0].Data[0] == 0u);
    CHECK(m.Log[1].Write && m.Log[1].Address == DP_CEC_LOGICAL_ADDRESS_MASK &&
          m.Log[1].Data[0] == 0u && m.Log[1].Data[1] == 0u);

    // Full caps (tunneling + snooping + multi-LA).
    MockReset(&m);
    Bc250DpCecStateAttach(&st, 3u, 1, 1, 0x07u, 1, 0x1000u);
    CHECK(Bc250DpCecSetConfig(&io, &st, 1, 1, 0x8018u) == BC250_DP_CEC_OK);
    CHECK(st.Enabled && st.Snooping && st.LogicalAddrMask == 0x8018u);
    CHECK(m.Control == (DP_CEC_TUNNELING_ENABLE | DP_CEC_SNOOPING_ENABLE));

    // Mid-config cancellation does not update Enabled.
    MockReset(&m);
    Bc250DpCecStateAttach(&st, 4u, 1, 1, 0x07u, 1, 0x1000u);
    m.CancelAfterOps = 1;
    CHECK(Bc250DpCecSetConfig(&io, &st, 1, 0, 0x8010u) == BC250_DP_CEC_CANCELLED);
    CHECK(!st.Enabled && !st.DesiredEnabled);
}

static void TestTransmit(void)
{
    CEC_MOCK m;
    BC250_DP_CEC_IO io = MockIo(&m);
    BC250_DP_CEC_STATE st;
    uint32_t retries = 99u;
    enum BC250_DP_CEC_TX_STATUS txSt = BC250_DP_CEC_TX_NONE;
    uint8_t msg[16];
    uint32_t i;

    for (i = 0u; i < 16u; ++i) msg[i] = (uint8_t)(0x40u + i);

    Bc250DpCecStateInit(&st);
    Bc250DpCecStateAttach(&st, 1u, 1, 1, 0x07u, 1, 0x1000u);
    MockReset(&m);

    // Bad lengths and disabled state.
    CHECK(Bc250DpCecTransmit(&io, &st, msg, 0u, 2u, &retries, &txSt) == BC250_DP_CEC_ARGUMENT);
    CHECK(Bc250DpCecTransmit(&io, &st, msg, 17u, 2u, &retries, &txSt) == BC250_DP_CEC_ARGUMENT);
    CHECK(Bc250DpCecTransmit(&io, &st, msg, 2u, 2u, &retries, &txSt) == BC250_DP_CEC_NOT_ENABLED);
    CHECK(m.LogCount == 0u);

    CHECK(Bc250DpCecSetConfig(&io, &st, 1, 0, 0x8010u) == BC250_DP_CEC_OK);

    // Busy hardware (0x3003 bit 7 already set).
    MockReset(&m);
    m.TxInfo = DP_CEC_TX_MESSAGE_SEND;
    CHECK(Bc250DpCecTransmit(&io, &st, msg, 2u, 1u, &retries, &txSt) == BC250_DP_CEC_BUSY);
    CHECK(txSt == BC250_DP_CEC_TX_BUSY);

    // Successful 16-byte TX with retries clamped from 9 -> 5, concurrent RX frame harvested during poll.
    MockReset(&m);
    m.IrqSchedule[0] = 0u; // pre-drain read
    m.IrqSchedule[1] = 0u; // poll 1: still running
    m.IrqSchedule[2] = (uint8_t)(DP_CEC_TX_MESSAGE_SENT | DP_CEC_RX_MESSAGE_INFO_VALID);
    m.IrqScheduleLen = 3u;
    m.RxInfo = 0x02u; // 3 bytes
    m.RxBuf[0] = 0x04u; m.RxBuf[1] = 0x83u; m.RxBuf[2] = 0x99u;
    CHECK(Bc250DpCecTransmit(&io, &st, msg, 16u, 9u, &retries, &txSt) == BC250_DP_CEC_OK);
    CHECK(retries == 5u && txSt == BC250_DP_CEC_TX_OK && st.TxCount == 1u);
    CHECK(m.TxBufLen == 16u && memcmp(m.TxBuf, msg, 16u) == 0);
    CHECK(m.TxInfo == (uint8_t)(15u | (5u << 4) | DP_CEC_TX_MESSAGE_SEND));
    // Verify 0x3020 written strictly before 0x3003.
    {
        int idxBuf = -1, idxCmd = -1;
        for (i = 0u; i < m.LogCount; ++i) {
            if (m.Log[i].Write && m.Log[i].Address == DP_CEC_TX_MESSAGE_BUFFER && idxBuf < 0) idxBuf = (int)i;
            if (m.Log[i].Write && m.Log[i].Address == DP_CEC_TX_MESSAGE_INFO && idxCmd < 0) idxCmd = (int)i;
        }
        CHECK(idxBuf >= 0 && idxCmd > idxBuf);
    }
    // Verify concurrent RX frame was harvested into ring.
    {
        BC250_DP_CEC_RX_FRAME f = { 0 };
        CHECK(st.RxCountQueued == 1u && Bc250DpCecPopRx(&st, &f) == 1);
        CHECK(f.Length == 3u && f.Data[0] == 0x04u && f.Data[1] == 0x83u && f.Data[2] == 0x99u);
    }

    // Outcome codes: ADDR_NACK, DATA_NACK, LINE_ERROR (and error precedence over SENT).
    {
        const uint8_t flagsList[4] = {
            DP_CEC_TX_ADDRESS_NACK_ERROR,
            DP_CEC_TX_DATA_NACK_ERROR,
            DP_CEC_TX_LINE_ERROR,
            (uint8_t)(DP_CEC_TX_MESSAGE_SENT | DP_CEC_TX_LINE_ERROR)
        };
        const enum BC250_DP_CEC_TX_STATUS expect[4] = {
            BC250_DP_CEC_TX_ADDR_NACK,
            BC250_DP_CEC_TX_DATA_NACK,
            BC250_DP_CEC_TX_LINE_ERROR,
            BC250_DP_CEC_TX_LINE_ERROR
        };
        for (i = 0u; i < 4u; ++i) {
            MockReset(&m);
            m.IrqSchedule[0] = 0u;
            m.IrqSchedule[1] = flagsList[i];
            m.IrqScheduleLen = 2u;
            CHECK(Bc250DpCecTransmit(&io, &st, msg, 1u, 0u, &retries, &txSt) == BC250_DP_CEC_OK);
            CHECK(retries == 0u && txSt == expect[i]);
        }
    }

    // Timeout after 800 ms.
    MockReset(&m);
    CHECK(Bc250DpCecTransmit(&io, &st, msg, 1u, 2u, &retries, &txSt) == BC250_DP_CEC_OK);
    CHECK(txSt == BC250_DP_CEC_TX_TIMEOUT && m.NowUs >= BC250_DP_CEC_TX_TIMEOUT_US && m.DelayCalls > 0u);

    // Mid-poll cancellation -> CANCELLED / TX_ABORTED.
    MockReset(&m);
    m.CancelAfterOps = 5;
    CHECK(Bc250DpCecTransmit(&io, &st, msg, 2u, 2u, &retries, &txSt) == BC250_DP_CEC_CANCELLED);
    CHECK(txSt == BC250_DP_CEC_TX_ABORTED);
}

static void TestIrqAndRing(void)
{
    CEC_MOCK m;
    BC250_DP_CEC_IO io = MockIo(&m);
    BC250_DP_CEC_STATE st;
    int handled = 0;
    BC250_DP_CEC_RX_FRAME f = { 0 };
    uint32_t i;

    Bc250DpCecStateInit(&st);
    Bc250DpCecStateAttach(&st, 1u, 1, 1, 0x07u, 1, 0x1000u);

    // Disabled CEC must still W1C-clear stale 0x3004 then DP_CEC_IRQ in 0x2004 without buffering RX frames.
    MockReset(&m);
    m.Esi1 = (uint8_t)(DP_CEC_IRQ | 0x09u);
    m.IrqFlags = (uint8_t)(DP_CEC_RX_MESSAGE_INFO_VALID | DP_CEC_RX_MESSAGE_OVERFLOW);
    m.RxInfo = 0x03u;
    CHECK(Bc250DpCecHandleIrq(&io, &st, &handled) == BC250_DP_CEC_OK);
    CHECK(handled == 1 && st.RxCountQueued == 0u && st.RxHwOverflows == 0u && st.RxCount == 0u);
    CHECK(m.Esi1 == 0x09u && m.IrqFlags == 0u);

    // Enable CEC for normal IRQ RX harvest tests.
    MockReset(&m);
    CHECK(Bc250DpCecSetConfig(&io, &st, 1, 0, 0x8010u) == BC250_DP_CEC_OK);

    // Unrelated 0x2004 IRQ bits without DP_CEC_IRQ must not touch 0x3000..0x302F.
    MockReset(&m);
    m.Esi1 = 0x03u;
    CHECK(Bc250DpCecHandleIrq(&io, &st, &handled) == BC250_DP_CEC_OK);
    CHECK(handled == 0 && m.LogCount == 1u && m.Log[0].Address == DP_DEVICE_SERVICE_IRQ_VECTOR_ESI1);

    // DP_CEC_IRQ set alongside unrelated bits 0x09: strict 0x3004 W1C BEFORE 0x2004 W1C of ONLY DP_CEC_IRQ.
    MockReset(&m);
    m.Esi1 = (uint8_t)(DP_CEC_IRQ | 0x09u);
    m.IrqFlags = (uint8_t)(DP_CEC_RX_MESSAGE_INFO_VALID | DP_CEC_RX_MESSAGE_OVERFLOW);
    m.RxInfo = 0x03u; // 4 bytes
    m.RxBuf[0] = 0x0Fu; m.RxBuf[1] = 0x82u; m.RxBuf[2] = 0x10u; m.RxBuf[3] = 0x00u;
    m.NowUs = 424242ull;
    CHECK(Bc250DpCecHandleIrq(&io, &st, &handled) == BC250_DP_CEC_OK);
    CHECK(handled == 1 && st.RxHwOverflows == 1u && st.RxCountQueued == 1u);
    // Unrelated bits 0x09 in 0x2004 MUST survive untouched.
    CHECK(m.Esi1 == 0x09u && m.IrqFlags == 0u);
    {
        int idxClr3004 = -1, idxClr2004 = -1;
        for (i = 0u; i < m.LogCount; ++i) {
            if (m.Log[i].Write && m.Log[i].Address == DP_CEC_TUNNELING_IRQ_FLAGS) idxClr3004 = (int)i;
            if (m.Log[i].Write && m.Log[i].Address == DP_DEVICE_SERVICE_IRQ_VECTOR_ESI1) {
                idxClr2004 = (int)i;
                CHECK(m.Log[i].Data[0] == DP_CEC_IRQ);
            }
        }
        CHECK(idxClr3004 >= 0 && idxClr2004 > idxClr3004);
    }
    CHECK(Bc250DpCecPopRx(&st, &f) == 1);
    CHECK(f.Seq == 1ull && f.TimestampUs == 424242ull && f.Length == 4u && f.RxInfo == 0x03u);
    CHECK(f.Data[0] == 0x0Fu && f.Data[1] == 0x82u && f.Data[2] == 0x10u && f.Data[3] == 0x00u);
    CHECK(Bc250DpCecPopRx(&st, &f) == 0);

    // 8-slot ring FIFO wrap & monotonic Seq.
    Bc250DpCecStateInit(&st);
    for (i = 0u; i < 10u; ++i) {
        uint8_t b[2] = { (uint8_t)(0xA0u + i), (uint8_t)i };
        Bc250DpCecPushRx(&st, b, 2u, 0x01u, 1000ull + i);
    }
    CHECK(st.RxCountQueued == BC250_DP_CEC_RX_RING_SLOTS && st.RxRingOverflows == 2u && st.RxCount == 10u);
    for (i = 2u; i < 10u; ++i) {
        CHECK(Bc250DpCecPopRx(&st, &f) == 1);
        CHECK(f.Seq == (uint64_t)(i + 1u) && f.Data[0] == (uint8_t)(0xA0u + i) && f.Data[1] == (uint8_t)i);
    }
    CHECK(Bc250DpCecPopRx(&st, &f) == 0);
}

static void TestSuspendResume(void)
{
    CEC_MOCK m;
    BC250_DP_CEC_IO io = MockIo(&m);
    BC250_DP_CEC_STATE st;
    uint8_t b[2] = { 0x04u, 0x8Fu };

    Bc250DpCecStateInit(&st);
    Bc250DpCecStateAttach(&st, 1u, 1, 1, 0x07u, 1, 0x1000u);
    MockReset(&m);
    CHECK(Bc250DpCecSetConfig(&io, &st, 1, 1, 0x8010u) == BC250_DP_CEC_OK);
    Bc250DpCecPushRx(&st, b, 2u, 0x01u, 55ull);

    // Suspend clears hardware enable & RX ring while retaining Desired*.
    MockReset(&m);
    CHECK(Bc250DpCecSuspend(&io, &st) == BC250_DP_CEC_OK);
    CHECK(!st.Enabled && st.Suspended && st.RxCountQueued == 0u);
    CHECK(st.DesiredEnabled && st.DesiredSnooping && st.DesiredLogicalAddrMask == 0x8010u);
    CHECK(m.LogCount == 1u && m.Log[0].Write && m.Log[0].Address == DP_CEC_TUNNELING_CONTROL && m.Log[0].Data[0] == 0u);

    // Same-sink resume clears stale IRQs and reapplies mask + control.
    MockReset(&m);
    m.IrqFlags = DP_CEC_RX_MESSAGE_INFO_VALID;
    CHECK(Bc250DpCecResume(&io, &st, 7u) == BC250_DP_CEC_OK);
    CHECK(st.Generation == 7u && !st.Suspended && st.Enabled && st.Snooping && st.LogicalAddrMask == 0x8010u);
    CHECK(m.Control == (DP_CEC_TUNNELING_ENABLE | DP_CEC_SNOOPING_ENABLE));
    CHECK(m.LaMask[0] == 0x10u && m.LaMask[1] == 0x80u);

    // Resume AUX failure leaves Enabled = 0 cleanly.
    MockReset(&m);
    CHECK(Bc250DpCecSuspend(&io, &st) == BC250_DP_CEC_OK);
    MockReset(&m);
    m.FailWriteAddr = DP_CEC_TUNNELING_CONTROL;
    CHECK(Bc250DpCecResume(&io, &st, 8u) == BC250_DP_CEC_IO_ERROR);
    CHECK(st.Generation == 8u && !st.Suspended && !st.Enabled);

    // Changed-sink resume drops all retained desired config.
    Bc250DpCecResumeChanged(&st);
    CHECK(!st.Connected && !st.Supported && !st.DesiredEnabled && st.PhysAddr == BC250_DP_CEC_PHYS_INVALID);
}

static void TestAbiLayout(void)
{
    CHECK(sizeof(BC250_ESCAPE_CEC) == 128u);
    CHECK(BC250_DP_CEC_TX_NONE == BC250_CEC_TX_NONE);
    CHECK(BC250_DP_CEC_TX_OK == BC250_CEC_TX_OK);
    CHECK(BC250_DP_CEC_TX_ADDR_NACK == BC250_CEC_TX_ADDR_NACK);
    CHECK(BC250_DP_CEC_TX_DATA_NACK == BC250_CEC_TX_DATA_NACK);
    CHECK(BC250_DP_CEC_TX_LINE_ERROR == BC250_CEC_TX_LINE_ERROR);
    CHECK(BC250_DP_CEC_TX_TIMEOUT == BC250_CEC_TX_TIMEOUT);
    CHECK(BC250_DP_CEC_TX_BUSY == BC250_CEC_TX_BUSY);
    CHECK(BC250_DP_CEC_TX_ABORTED == BC250_CEC_TX_ABORTED);
    CHECK(BC250_DP_CEC_TX_IO_ERROR == BC250_CEC_TX_IO_ERROR);
    CHECK(BC250_DP_CEC_CAP_TUNNELING == DP_CEC_TUNNELING_CAPABLE);
    CHECK(BC250_DP_CEC_CAP_SNOOPING == DP_CEC_SNOOPING_CAPABLE);
    CHECK(BC250_DP_CEC_CAP_MULTI_LA == DP_CEC_MULTIPLE_LA_CAPABLE);
}

typedef struct TRACE_MOCK {
    int Dump;
    uint64_t Hash;
    uint32_t CurrentCalls;
    uint32_t FailCurrentOnCall; // 1-based; 0 = never
    uint32_t ReadCalls;
    uint32_t FailReadOnCall;    // 1-based; 0 = never
    uint32_t WriteCalls;
    uint32_t FailWriteOnCall;   // 1-based; 0 = never
    uint64_t NowUs;
    uint64_t NowSchedule[8];
    uint32_t NowScheduleLen;
    uint32_t NowIdx;
    uint32_t DelayCalls;
    uint8_t TxInfo;
    uint8_t IrqSchedule[8];
    uint32_t IrqScheduleLen;
    uint32_t IrqIdx;
    uint8_t RxInfo;
    uint8_t RxBuf[16];
    uint8_t TxBuf[16];
    uint32_t TxBufLen;
    uint8_t TxCmdWritten;
    int TxCmdSeen;
} TRACE_MOCK;

static void TraceHashBytes(uint64_t *hash, const char *s)
{
    while (*s) {
        *hash ^= (uint8_t)(*s++);
        *hash *= 1099511628211ull;
    }
}

static void TraceLine(TRACE_MOCK *t, const char *line)
{
    TraceHashBytes(&t->Hash, line);
    TraceHashBytes(&t->Hash, "\n");
    if (t->Dump) printf("%s\n", line);
}

static void TraceReset(TRACE_MOCK *t, int dump, uint64_t *sharedHash)
{
    uint64_t h = sharedHash ? *sharedHash : 14695981039346656037ull;
    memset(t, 0, sizeof(*t));
    t->Dump = dump;
    t->Hash = h;
}

static int TraceCurrent(void *ctx)
{
    TRACE_MOCK *t = (TRACE_MOCK *)ctx;
    char buf[64];
    int ok;
    t->CurrentCalls++;
    ok = (t->FailCurrentOnCall == 0u || t->CurrentCalls != t->FailCurrentOnCall) ? 1 : 0;
    snprintf(buf, sizeof(buf), "  CUR #%u -> %d", t->CurrentCalls, ok);
    TraceLine(t, buf);
    return ok;
}

static uint64_t TraceNowUs(void *ctx)
{
    TRACE_MOCK *t = (TRACE_MOCK *)ctx;
    char buf[64];
    uint64_t v = t->NowUs;
    if (t->NowIdx < t->NowScheduleLen) {
        v = t->NowSchedule[t->NowIdx++];
        t->NowUs = v;
    }
    snprintf(buf, sizeof(buf), "  NOW -> %llu", (unsigned long long)v);
    TraceLine(t, buf);
    return v;
}

static void TraceDelayUs(void *ctx, uint32_t us)
{
    TRACE_MOCK *t = (TRACE_MOCK *)ctx;
    char buf[64];
    t->DelayCalls++;
    t->NowUs += us;
    snprintf(buf, sizeof(buf), "  DLY %u -> now=%llu", us, (unsigned long long)t->NowUs);
    TraceLine(t, buf);
}

static void FormatHex(char *dst, size_t dstSz, const uint8_t *data, uint32_t len)
{
    size_t pos = 0u;
    uint32_t i;
    if (dstSz == 0u) return;
    dst[0] = '\0';
    for (i = 0u; i < len && pos + 3u < dstSz; ++i) {
        pos += (size_t)snprintf(dst + pos, dstSz - pos, "%02X", data[i]);
    }
}

static int TraceRead(void *ctx, uint32_t addr, uint8_t *data, uint32_t len)
{
    TRACE_MOCK *t = (TRACE_MOCK *)ctx;
    char hex[40], buf[128];
    t->ReadCalls++;
    if (t->FailReadOnCall != 0u && t->ReadCalls == t->FailReadOnCall) {
        snprintf(buf, sizeof(buf), "  RD 0x%04X len=%u -> ERR", addr, len);
        TraceLine(t, buf);
        return -1;
    }
    memset(data, 0, len);
    if (addr == DP_CEC_TX_MESSAGE_INFO && len == 1u) {
        data[0] = t->TxInfo;
    } else if (addr == DP_CEC_TUNNELING_IRQ_FLAGS && len == 1u) {
        if (t->IrqScheduleLen > 0u) {
            uint32_t idx = t->IrqIdx < t->IrqScheduleLen ? t->IrqIdx : (t->IrqScheduleLen - 1u);
            data[0] = t->IrqSchedule[idx];
            t->IrqIdx++;
        }
    } else if (addr == DP_CEC_RX_MESSAGE_INFO && len == 1u) {
        data[0] = t->RxInfo;
    } else if (addr == DP_CEC_RX_MESSAGE_BUFFER && len <= 16u) {
        memcpy(data, t->RxBuf, len);
    } else {
        snprintf(buf, sizeof(buf), "  RD 0x%04X len=%u -> UNEXP", addr, len);
        TraceLine(t, buf);
        return -1;
    }
    FormatHex(hex, sizeof(hex), data, len);
    snprintf(buf, sizeof(buf), "  RD 0x%04X len=%u -> OK [%s]", addr, len, hex);
    TraceLine(t, buf);
    return 0;
}

static int TraceWrite(void *ctx, uint32_t addr, const uint8_t *data, uint32_t len)
{
    TRACE_MOCK *t = (TRACE_MOCK *)ctx;
    char hex[40], buf[128];
    t->WriteCalls++;
    FormatHex(hex, sizeof(hex), data, len);
    if (t->FailWriteOnCall != 0u && t->WriteCalls == t->FailWriteOnCall) {
        snprintf(buf, sizeof(buf), "  WR 0x%04X len=%u [%s] -> ERR", addr, len, hex);
        TraceLine(t, buf);
        return -1;
    }
    if (addr == DP_CEC_TX_MESSAGE_BUFFER && len <= 16u) {
        memcpy(t->TxBuf, data, len);
        t->TxBufLen = len;
    } else if (addr == DP_CEC_TX_MESSAGE_INFO && len == 1u) {
        t->TxCmdWritten = data[0];
        t->TxCmdSeen = 1;
    }
    snprintf(buf, sizeof(buf), "  WR 0x%04X len=%u [%s] -> OK", addr, len, hex);
    TraceLine(t, buf);
    return 0;
}

static BC250_DP_CEC_IO TraceIo(TRACE_MOCK *t)
{
    BC250_DP_CEC_IO io;
    io.Context = t;
    io.Current = TraceCurrent;
    io.Read = TraceRead;
    io.Write = TraceWrite;
    io.NowUs = TraceNowUs;
    io.DelayUs = TraceDelayUs;
    return io;
}

static void InitEnabledState(BC250_DP_CEC_STATE *st)
{
    Bc250DpCecStateInit(st);
    Bc250DpCecStateAttach(st, 1u, 1, 1, 0x07u, 1, 0x1000u);
    st->Enabled = 1u;
    st->LogicalAddrMask = 0x8010u;
    st->DesiredEnabled = 1u;
    st->DesiredLogicalAddrMask = 0x8010u;
}

static void TraceResult(TRACE_MOCK *t, const char *name, enum BC250_DP_CEC_STATUS st,
    uint32_t retries, enum BC250_DP_CEC_TX_STATUS txSt, const BC250_DP_CEC_STATE *s)
{
    char buf[160];
    snprintf(buf, sizeof(buf), "END %s: st=%d ret=%u tx=%d txCnt=%u rxCnt=%u rxQ=%u rxHwOv=%u dly=%u",
        name, (int)st, retries, (int)txSt,
        s ? s->TxCount : 0u, s ? s->RxCount : 0u, s ? s->RxCountQueued : 0u,
        s ? s->RxHwOverflows : 0u, t->DelayCalls);
    TraceLine(t, buf);
}

static uint64_t TestTransmitExhaustiveTrace(int dumpTrace)
{
    TRACE_MOCK t;
    BC250_DP_CEC_IO io;
    BC250_DP_CEC_STATE st;
    uint8_t msg[16];
    uint32_t retries, i;
    enum BC250_DP_CEC_TX_STATUS txSt;
    enum BC250_DP_CEC_STATUS rc;
    uint64_t hash = 14695981039346656037ull;

    for (i = 0u; i < 16u; ++i) msg[i] = (uint8_t)(0x30u + i);

    // 1. Argument validation matrix (every missing callback / NULL / bad length).
    {
        for (i = 0u; i < 10u; ++i) {
            char name[32];
            TraceReset(&t, dumpTrace, &hash);
            io = TraceIo(&t);
            InitEnabledState(&st);
            retries = 77u;
            txSt = BC250_DP_CEC_TX_OK;
            snprintf(name, sizeof(name), "arg_%u", i);
            TraceLine(&t, name);
            if (i == 0u) rc = Bc250DpCecTransmit(NULL, &st, msg, 2u, 9u, &retries, &txSt);
            else if (i == 1u) { io.Current = NULL; rc = Bc250DpCecTransmit(&io, &st, msg, 2u, 9u, &retries, &txSt); }
            else if (i == 2u) { io.Read = NULL; rc = Bc250DpCecTransmit(&io, &st, msg, 2u, 9u, &retries, &txSt); }
            else if (i == 3u) { io.Write = NULL; rc = Bc250DpCecTransmit(&io, &st, msg, 2u, 9u, &retries, &txSt); }
            else if (i == 4u) { io.NowUs = NULL; rc = Bc250DpCecTransmit(&io, &st, msg, 2u, 9u, &retries, &txSt); }
            else if (i == 5u) { io.DelayUs = NULL; rc = Bc250DpCecTransmit(&io, &st, msg, 2u, 9u, &retries, &txSt); }
            else if (i == 6u) rc = Bc250DpCecTransmit(&io, NULL, msg, 2u, 9u, &retries, &txSt);
            else if (i == 7u) rc = Bc250DpCecTransmit(&io, &st, NULL, 2u, 9u, &retries, &txSt);
            else if (i == 8u) rc = Bc250DpCecTransmit(&io, &st, msg, 0u, 9u, &retries, &txSt);
            else rc = Bc250DpCecTransmit(&io, &st, msg, 17u, 9u, &retries, &txSt);
            CHECK(rc == BC250_DP_CEC_ARGUMENT && retries == 0u && txSt == BC250_DP_CEC_TX_NONE);
            CHECK(t.CurrentCalls == 0u && t.ReadCalls == 0u && t.WriteCalls == 0u);
            TraceResult(&t, name, rc, retries, txSt, &st);
            hash = t.Hash;
        }
    }

    // 2. State gating: retries still clamped before state checks, zero callbacks.
    {
        for (i = 0u; i < 4u; ++i) {
            char name[32];
            enum BC250_DP_CEC_STATUS expRc = (i < 3u) ? BC250_DP_CEC_UNSUPPORTED : BC250_DP_CEC_NOT_ENABLED;
            TraceReset(&t, dumpTrace, &hash);
            io = TraceIo(&t);
            InitEnabledState(&st);
            if (i == 0u) st.Connected = 0u;
            else if (i == 1u) st.Supported = 0u;
            else if (i == 2u) st.Suspended = 1u;
            else st.Enabled = 0u;
            retries = 99u;
            txSt = BC250_DP_CEC_TX_OK;
            snprintf(name, sizeof(name), "state_%u", i);
            TraceLine(&t, name);
            rc = Bc250DpCecTransmit(&io, &st, msg, 3u, 9u, &retries, &txSt);
            CHECK(rc == expRc && retries == 5u && txSt == BC250_DP_CEC_TX_NONE);
            CHECK(t.CurrentCalls == 0u && t.ReadCalls == 0u && t.WriteCalls == 0u);
            TraceResult(&t, name, rc, retries, txSt, &st);
            hash = t.Hash;
        }
    }

    // 3. Busy check: active SEND bit refuses; non-SEND bits (0x7F) proceed.
    {
        TraceReset(&t, dumpTrace, &hash);
        io = TraceIo(&t);
        InitEnabledState(&st);
        t.TxInfo = DP_CEC_TX_MESSAGE_SEND;
        TraceLine(&t, "busy_active");
        rc = Bc250DpCecTransmit(&io, &st, msg, 2u, 3u, &retries, &txSt);
        CHECK(rc == BC250_DP_CEC_BUSY && txSt == BC250_DP_CEC_TX_BUSY && retries == 3u && t.WriteCalls == 0u);
        TraceResult(&t, "busy_active", rc, retries, txSt, &st);
        hash = t.Hash;

        TraceReset(&t, dumpTrace, &hash);
        io = TraceIo(&t);
        InitEnabledState(&st);
        t.TxInfo = 0x7Fu;
        t.IrqSchedule[0] = 0u;
        t.IrqSchedule[1] = DP_CEC_TX_MESSAGE_SENT;
        t.IrqScheduleLen = 2u;
        TraceLine(&t, "busy_non_send_bits_ok");
        rc = Bc250DpCecTransmit(&io, &st, msg, 1u, 0u, &retries, &txSt);
        CHECK(rc == BC250_DP_CEC_OK && txSt == BC250_DP_CEC_TX_OK && st.TxCount == 1u);
        CHECK(t.TxCmdSeen && t.TxCmdWritten == (uint8_t)DP_CEC_TX_MESSAGE_SEND);
        TraceResult(&t, "busy_non_send_bits_ok", rc, retries, txSt, &st);
        hash = t.Hash;
    }

    // 4. Stale pre-drain IRQ with TX_SENT + RX_VALID + RX_OVERFLOW + RX-only poll then real TX completion.
    {
        BC250_DP_CEC_RX_FRAME f = { 0 };
        TraceReset(&t, dumpTrace, &hash);
        io = TraceIo(&t);
        InitEnabledState(&st);
        t.NowUs = 1000ull;
        t.RxInfo = 0x01u; // 2 bytes
        t.RxBuf[0] = 0x4Fu; t.RxBuf[1] = 0x82u;
        t.IrqSchedule[0] = (uint8_t)(DP_CEC_TX_MESSAGE_SENT | DP_CEC_RX_MESSAGE_INFO_VALID | DP_CEC_RX_MESSAGE_OVERFLOW);
        t.IrqSchedule[1] = (uint8_t)(DP_CEC_RX_MESSAGE_INFO_VALID | DP_CEC_RX_MESSAGE_OVERFLOW); // poll 1: RX only
        t.IrqSchedule[2] = (uint8_t)(DP_CEC_TX_ADDRESS_NACK_ERROR | DP_CEC_TX_DATA_NACK_ERROR | DP_CEC_TX_MESSAGE_SENT);
        t.IrqScheduleLen = 3u;
        TraceLine(&t, "predrain_stale_and_poll_rx");
        rc = Bc250DpCecTransmit(&io, &st, msg, 4u, 9u, &retries, &txSt);
        CHECK(rc == BC250_DP_CEC_OK && txSt == BC250_DP_CEC_TX_ADDR_NACK && retries == 5u);
        CHECK(st.TxCount == 1u && st.RxCount == 2u && st.RxCountQueued == 2u && st.RxHwOverflows == 2u);
        CHECK(t.DelayCalls == 1u);
        CHECK(t.TxCmdSeen && t.TxCmdWritten == (uint8_t)(3u | (5u << 4) | DP_CEC_TX_MESSAGE_SEND));
        CHECK(Bc250DpCecPopRx(&st, &f) == 1 && f.Seq == 1ull && f.Length == 2u && f.Data[0] == 0x4Fu);
        CHECK(Bc250DpCecPopRx(&st, &f) == 1 && f.Seq == 2ull && f.Length == 2u && f.Data[1] == 0x82u);
        TraceResult(&t, "predrain_stale_and_poll_rx", rc, retries, txSt, &st);
        hash = t.Hash;
    }

    // 5. Exhaustive Current() cancellation at every single check point (calls 1..16) on full pre-drain + poll path.
    {
        for (i = 1u; i <= 16u; ++i) {
            char name[32];
            TraceReset(&t, dumpTrace, &hash);
            io = TraceIo(&t);
            InitEnabledState(&st);
            t.RxInfo = 0x00u; // 1 byte
            t.RxBuf[0] = 0x55u;
            t.IrqSchedule[0] = DP_CEC_RX_MESSAGE_INFO_VALID; // pre-drain RX
            t.IrqSchedule[1] = DP_CEC_RX_MESSAGE_INFO_VALID; // poll 1 RX only
            t.IrqSchedule[2] = DP_CEC_TX_MESSAGE_SENT;       // poll 2 TX ok
            t.IrqScheduleLen = 3u;
            t.FailCurrentOnCall = i;
            snprintf(name, sizeof(name), "cancel_at_%u", i);
            TraceLine(&t, name);
            rc = Bc250DpCecTransmit(&io, &st, msg, 2u, 1u, &retries, &txSt);
            CHECK(rc == BC250_DP_CEC_CANCELLED && txSt == BC250_DP_CEC_TX_ABORTED && retries == 1u);
            CHECK(st.TxCount == 0u);
            if (i >= 15u) {
                CHECK(st.RxCount == 2u && st.RxCountQueued == 2u);
            }
            TraceResult(&t, name, rc, retries, txSt, &st);
            hash = t.Hash;
        }
    }

    // 6. Exhaustive Read() failure at every read point (calls 1..8) on pre-drain + poll RX path.
    {
        for (i = 1u; i <= 8u; ++i) {
            char name[32];
            TraceReset(&t, dumpTrace, &hash);
            io = TraceIo(&t);
            InitEnabledState(&st);
            t.RxInfo = 0x00u;
            t.RxBuf[0] = 0x66u;
            t.IrqSchedule[0] = DP_CEC_RX_MESSAGE_INFO_VALID;
            t.IrqSchedule[1] = DP_CEC_RX_MESSAGE_INFO_VALID;
            t.IrqSchedule[2] = DP_CEC_TX_MESSAGE_SENT;
            t.IrqScheduleLen = 3u;
            t.FailReadOnCall = i;
            snprintf(name, sizeof(name), "read_err_at_%u", i);
            TraceLine(&t, name);
            rc = Bc250DpCecTransmit(&io, &st, msg, 2u, 1u, &retries, &txSt);
            CHECK(rc == BC250_DP_CEC_IO_ERROR && txSt == BC250_DP_CEC_TX_IO_ERROR && retries == 1u);
            CHECK(st.TxCount == 0u);
            TraceResult(&t, name, rc, retries, txSt, &st);
            hash = t.Hash;
        }
    }

    // 7. Exhaustive Write() failure at every write point (calls 1..6) on pre-drain + arm + poll path.
    {
        for (i = 1u; i <= 6u; ++i) {
            char name[32];
            TraceReset(&t, dumpTrace, &hash);
            io = TraceIo(&t);
            InitEnabledState(&st);
            t.RxInfo = 0x00u;
            t.RxBuf[0] = 0x77u;
            t.IrqSchedule[0] = DP_CEC_RX_MESSAGE_INFO_VALID; // writes 1(3004), 2(2004)
            t.IrqSchedule[1] = DP_CEC_TX_MESSAGE_SENT;       // arm writes 3(3020), 4(3003); poll writes 5(3004), 6(2004)
            t.IrqScheduleLen = 2u;
            t.FailWriteOnCall = i;
            snprintf(name, sizeof(name), "write_err_at_%u", i);
            TraceLine(&t, name);
            rc = Bc250DpCecTransmit(&io, &st, msg, 2u, 1u, &retries, &txSt);
            CHECK(rc == BC250_DP_CEC_IO_ERROR && txSt == BC250_DP_CEC_TX_IO_ERROR && retries == 1u);
            CHECK(st.TxCount == 0u);
            TraceResult(&t, name, rc, retries, txSt, &st);
            hash = t.Hash;
        }
    }

    // 8. Exact timeout boundaries: 799999 continues, 800000 stops without extra DelayUs, wrap-around safe.
    {
        TraceReset(&t, dumpTrace, &hash);
        io = TraceIo(&t);
        InitEnabledState(&st);
        t.NowSchedule[0] = 1000ull;                                // startUs
        t.NowSchedule[1] = 1000ull + BC250_DP_CEC_TX_TIMEOUT_US - 1ull; // 799999 -> must DelayUs
        t.NowSchedule[2] = 1000ull + BC250_DP_CEC_TX_TIMEOUT_US;        // 800000 -> timeout
        t.NowScheduleLen = 3u;
        TraceLine(&t, "timeout_boundary_exact");
        rc = Bc250DpCecTransmit(&io, &st, msg, 2u, 2u, &retries, &txSt);
        CHECK(rc == BC250_DP_CEC_OK && txSt == BC250_DP_CEC_TX_TIMEOUT && t.DelayCalls == 1u && st.TxCount == 0u);
        TraceResult(&t, "timeout_boundary_exact", rc, retries, txSt, &st);
        hash = t.Hash;

        TraceReset(&t, dumpTrace, &hash);
        io = TraceIo(&t);
        InitEnabledState(&st);
        t.NowSchedule[0] = 0xFFFFFFFFFFFF0000ull;                  // startUs near UINT64_MAX
        t.NowSchedule[1] = 0xFFFFFFFFFFFF0000ull + BC250_DP_CEC_TX_TIMEOUT_US; // wraps unsigned cleanly
        t.NowScheduleLen = 2u;
        TraceLine(&t, "timeout_wrap_immediate");
        rc = Bc250DpCecTransmit(&io, &st, msg, 1u, 0u, &retries, &txSt);
        CHECK(rc == BC250_DP_CEC_OK && txSt == BC250_DP_CEC_TX_TIMEOUT && t.DelayCalls == 0u && st.TxCount == 0u);
        TraceResult(&t, "timeout_wrap_immediate", rc, retries, txSt, &st);
        hash = t.Hash;
    }

    // 9. NULL optional outputs on success, busy, error, and invalid args.
    {
        TraceReset(&t, dumpTrace, &hash);
        io = TraceIo(&t);
        InitEnabledState(&st);
        t.IrqSchedule[0] = 0u;
        t.IrqSchedule[1] = (uint8_t)(DP_CEC_TX_DATA_NACK_ERROR | DP_CEC_TX_MESSAGE_SENT);
        t.IrqScheduleLen = 2u;
        TraceLine(&t, "null_outputs_ok");
        rc = Bc250DpCecTransmit(&io, &st, msg, 16u, 9u, NULL, NULL);
        CHECK(rc == BC250_DP_CEC_OK && st.TxCount == 1u);
        TraceResult(&t, "null_outputs_ok", rc, 0u, BC250_DP_CEC_TX_NONE, &st);
        hash = t.Hash;

        TraceReset(&t, dumpTrace, &hash);
        io = TraceIo(&t);
        InitEnabledState(&st);
        t.TxInfo = DP_CEC_TX_MESSAGE_SEND;
        TraceLine(&t, "null_outputs_busy");
        rc = Bc250DpCecTransmit(&io, &st, msg, 2u, 2u, NULL, NULL);
        CHECK(rc == BC250_DP_CEC_BUSY);
        TraceResult(&t, "null_outputs_busy", rc, 0u, BC250_DP_CEC_TX_NONE, &st);
        hash = t.Hash;
    }

    return hash;
}

int main(int argc, char **argv)
{
    int dumpTrace = (argc > 1 && strcmp(argv[1], "--dump-trace") == 0);
    uint64_t traceHash;
    TestProbeAndAttach();
    TestSetConfig();
    TestTransmit();
    TestIrqAndRing();
    TestSuspendResume();
    TestAbiLayout();
    traceHash = TestTransmitExhaustiveTrace(dumpTrace);
    CHECK(traceHash == 0x34372434FA0F9B47ull);
    printf("dp_cec_test: %u checks, %u failures, trace_hash=0x%016llX\n",
        g_checks, g_failures, (unsigned long long)traceHash);
    return g_failures ? 1 : 0;
}
