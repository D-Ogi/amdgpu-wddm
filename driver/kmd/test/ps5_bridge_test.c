/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host TDD tests for driver/kmd/ps5_bridge.c (all 12 spec cases). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ps5_bridge.h"

static unsigned g_checks;
static unsigned g_failures;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        printf("FAIL line %d: %s\n", __LINE__, #cond); \
    } \
} while (0)

typedef enum _MOCK_OP_KIND {
    MOCK_OP_REG_WRITE = 1,
    MOCK_OP_REG_READ  = 2,
    MOCK_OP_REG_MASK  = 3,
    MOCK_OP_REG_WAIT  = 4,
    MOCK_OP_CTRL_CMD  = 5,
    MOCK_OP_I2C_XFER  = 6,
    MOCK_OP_DELAY_MS  = 7
} MOCK_OP_KIND;

typedef struct _MOCK_OP {
    MOCK_OP_KIND  Kind;
    unsigned short Reg;
    unsigned char Value;
    unsigned char Mask;
    int           ExpectSet;
    unsigned long Length;
    unsigned char Data[16];
    unsigned char Slave;
    unsigned char WriteByte;
    unsigned long WriteLen;
    unsigned long ReadLen;
} MOCK_OP;

#define MOCK_TRACE_CAP 512u

typedef struct _MOCK_BUS {
    BC250_PS5_BRIDGE_HW_INFO HwInfo;
    long QueryCapsStatus;

    /* Trace ring */
    MOCK_OP Trace[MOCK_TRACE_CAP];
    unsigned long TraceCount;
    unsigned long RegWriteCount;

    /* Fault injection */
    int FailOnRegWrite;
    unsigned short FailRegWriteAddr;
    long FailRegWriteStatus;

    int FailOnRegWait;
    unsigned short FailRegWaitAddr;
    unsigned char FailRegWaitMask;
    int FailRegWaitExpectSet;
    int FailRegWaitCountdown; /* fail when countdown hits 0 (0 = fail immediately) */
    int FailRegWaitAlways;
    long FailRegWaitStatus;

    /* I2C EDID backing store */
    unsigned char EdidStore[BC250_EDID_MAX_BYTES];
    unsigned long EdidStoreLen;
    unsigned char CurrentSegment;
    unsigned long EdidReadCalls;
    unsigned long SegmentWriteCalls;
    int I2cFailChunkIndex;      /* -1 = disabled; 0-based read chunk index on slave 0x50 */
    int I2cFailRemaining;       /* number of consecutive NACKs on that chunk (-1 = always) */
    int I2cFailSegRemaining;    /* number of consecutive NACKs on segment pointer 0x30 write */
    int I2cFailAllReads;

    /* HPD sequence */
    int HpdSamples[32];
    unsigned long HpdSampleCount;
    unsigned long HpdCursor;
    long HpdStatus;
} MOCK_BUS;

static void mock_reset_trace(MOCK_BUS* b)
{
    b->TraceCount = 0;
    b->RegWriteCount = 0;
    b->EdidReadCalls = 0;
    b->SegmentWriteCalls = 0;
}

static void mock_push(MOCK_BUS* b, const MOCK_OP* op)
{
    if (b->TraceCount < MOCK_TRACE_CAP) {
        b->Trace[b->TraceCount++] = *op;
    }
}

static long mock_reg_write(void* ctx, unsigned short reg, const unsigned char* data, unsigned long len)
{
    MOCK_BUS* b = (MOCK_BUS*)ctx;
    MOCK_OP op;
    memset(&op, 0, sizeof(op));
    op.Kind = MOCK_OP_REG_WRITE;
    op.Reg = reg;
    op.Length = len;
    if (data && len > 0) {
        unsigned long n = len < sizeof(op.Data) ? len : (unsigned long)sizeof(op.Data);
        memcpy(op.Data, data, n);
        op.Value = data[0];
    }
    mock_push(b, &op);
    b->RegWriteCount++;
    if (b->FailOnRegWrite && reg == b->FailRegWriteAddr) {
        return b->FailRegWriteStatus;
    }
    return BC250_DISP_STATUS_SUCCESS;
}

static long mock_reg_read(void* ctx, unsigned short reg, unsigned char* data, unsigned long len)
{
    MOCK_BUS* b = (MOCK_BUS*)ctx;
    MOCK_OP op;
    memset(&op, 0, sizeof(op));
    op.Kind = MOCK_OP_REG_READ;
    op.Reg = reg;
    op.Length = len;
    mock_push(b, &op);
    if (data && len > 0) {
        memset(data, 0, len);
    }
    return BC250_DISP_STATUS_SUCCESS;
}

static long mock_reg_mask(void* ctx, unsigned short reg, unsigned char val, unsigned char mask)
{
    MOCK_BUS* b = (MOCK_BUS*)ctx;
    MOCK_OP op;
    memset(&op, 0, sizeof(op));
    op.Kind = MOCK_OP_REG_MASK;
    op.Reg = reg;
    op.Value = val;
    op.Mask = mask;
    mock_push(b, &op);
    b->RegWriteCount++;
    return BC250_DISP_STATUS_SUCCESS;
}

static long mock_reg_wait(void* ctx, unsigned short reg, unsigned char mask, int expectSet, unsigned long timeoutMs)
{
    MOCK_BUS* b = (MOCK_BUS*)ctx;
    MOCK_OP op;
    (void)timeoutMs;
    memset(&op, 0, sizeof(op));
    op.Kind = MOCK_OP_REG_WAIT;
    op.Reg = reg;
    op.Mask = mask;
    op.ExpectSet = expectSet;
    mock_push(b, &op);
    if (b->FailOnRegWait && reg == b->FailRegWaitAddr && mask == b->FailRegWaitMask &&
        expectSet == b->FailRegWaitExpectSet) {
        if (b->FailRegWaitAlways) {
            return b->FailRegWaitStatus;
        }
        if (b->FailRegWaitCountdown > 0) {
            b->FailRegWaitCountdown--;
        } else {
            b->FailOnRegWait = 0;
            return b->FailRegWaitStatus;
        }
    }
    return BC250_DISP_STATUS_SUCCESS;
}

static long mock_ctrl_cmd(void* ctx, unsigned char opcode, unsigned char val)
{
    MOCK_BUS* b = (MOCK_BUS*)ctx;
    MOCK_OP op;
    memset(&op, 0, sizeof(op));
    op.Kind = MOCK_OP_CTRL_CMD;
    op.Reg = opcode;
    op.Value = val;
    mock_push(b, &op);
    return BC250_DISP_STATUS_SUCCESS;
}

static long mock_i2c_xfer(void* ctx, unsigned char slave, const unsigned char* wbuf, unsigned long wlen,
                          unsigned char* rbuf, unsigned long rlen)
{
    MOCK_BUS* b = (MOCK_BUS*)ctx;
    MOCK_OP op;
    memset(&op, 0, sizeof(op));
    op.Kind = MOCK_OP_I2C_XFER;
    op.Slave = slave;
    op.WriteLen = wlen;
    op.ReadLen = rlen;
    if (wbuf && wlen > 0) op.WriteByte = wbuf[0];
    mock_push(b, &op);

    if (slave == BC250_PS5_DDC_SEGMENT_ADDR) {
        b->SegmentWriteCalls++;
        if (b->I2cFailSegRemaining > 0 && wbuf && wlen >= 1 && wbuf[0] > 0u) {
            b->I2cFailSegRemaining--;
            return BC250_DISP_STATUS_DEVICE;
        }
        if (wbuf && wlen >= 1) {
            b->CurrentSegment = wbuf[0];
        }
        return BC250_DISP_STATUS_SUCCESS;
    }
    if (slave == BC250_PS5_DDC_EDID_ADDR) {
        int chunkIdx = (wbuf && wlen >= 1) ? (int)(wbuf[0] / 16u) : 0;
        if (b->I2cFailAllReads) {
            return BC250_DISP_STATUS_DEVICE;
        }
        if (b->I2cFailChunkIndex >= 0 && chunkIdx == b->I2cFailChunkIndex && b->CurrentSegment == 0) {
            if (b->I2cFailRemaining < 0) {
                return BC250_DISP_STATUS_DEVICE;
            }
            if (b->I2cFailRemaining > 0) {
                b->I2cFailRemaining--;
                return BC250_DISP_STATUS_DEVICE;
            }
        }
        b->EdidReadCalls++;
        if (wbuf && wlen >= 1 && rbuf && rlen > 0) {
            unsigned long base = (unsigned long)b->CurrentSegment * 256ul + (unsigned long)wbuf[0];
            if (base + rlen <= b->EdidStoreLen) {
                memcpy(rbuf, b->EdidStore + base, rlen);
                return BC250_DISP_STATUS_SUCCESS;
            }
            return BC250_DISP_STATUS_DEVICE;
        }
    }
    return BC250_DISP_STATUS_DEVICE;
}

static long mock_query_caps(void* ctx, BC250_PS5_BRIDGE_HW_INFO* outInfo)
{
    MOCK_BUS* b = (MOCK_BUS*)ctx;
    if (b->QueryCapsStatus != BC250_DISP_STATUS_SUCCESS) {
        return b->QueryCapsStatus;
    }
    *outInfo = b->HwInfo;
    return BC250_DISP_STATUS_SUCCESS;
}

static long mock_query_hpd(void* ctx, int* outConnected)
{
    MOCK_BUS* b = (MOCK_BUS*)ctx;
    if (b->HpdStatus != BC250_DISP_STATUS_SUCCESS) {
        return b->HpdStatus;
    }
    if (b->HpdSampleCount == 0) {
        *outConnected = 0;
        return BC250_DISP_STATUS_SUCCESS;
    }
    if (b->HpdCursor < b->HpdSampleCount) {
        *outConnected = b->HpdSamples[b->HpdCursor++];
    } else {
        *outConnected = b->HpdSamples[b->HpdSampleCount - 1];
    }
    return BC250_DISP_STATUS_SUCCESS;
}

static long mock_delay_ms(void* ctx, unsigned long ms)
{
    MOCK_BUS* b = (MOCK_BUS*)ctx;
    MOCK_OP op;
    memset(&op, 0, sizeof(op));
    op.Kind = MOCK_OP_DELAY_MS;
    op.Length = ms;
    mock_push(b, &op);
    return BC250_DISP_STATUS_SUCCESS;
}

static void mock_init_bus(MOCK_BUS* b, BC250_PS5_BRIDGE_TYPE type, unsigned char dig)
{
    memset(b, 0, sizeof(*b));
    b->HwInfo.BridgeType = type;
    b->HwInfo.TmdsPolarity = 0;
    b->HwInfo.TmdsChSwap = 0;
    b->HwInfo.DpPolarity = 0xFFu;
    b->HwInfo.DpChSwap = 0xFFu;
    b->HwInfo.DigInstance = dig;
    b->QueryCapsStatus = BC250_DISP_STATUS_SUCCESS;
    b->I2cFailChunkIndex = -1;
}

static void mock_make_io(MOCK_BUS* b, BC250_PS5_BRIDGE_IO* io)
{
    memset(io, 0, sizeof(*io));
    io->Context = b;
    io->RegWrite = mock_reg_write;
    io->RegRead = mock_reg_read;
    io->RegMask = mock_reg_mask;
    io->RegWait = mock_reg_wait;
    io->CtrlCmd = mock_ctrl_cmd;
    io->I2cTransfer = mock_i2c_xfer;
    io->QueryCaps = mock_query_caps;
    io->QueryHpd = mock_query_hpd;
    io->DelayMs = mock_delay_ms;
    io->BudgetMs = 5000ul;
}

/* Trace search helpers */
static int trace_has_reg_write_byte(const MOCK_BUS* b, unsigned short reg, unsigned char val)
{
    unsigned long i;
    for (i = 0; i < b->TraceCount; i++) {
        if (b->Trace[i].Kind == MOCK_OP_REG_WRITE && b->Trace[i].Reg == reg &&
            b->Trace[i].Length >= 1 && b->Trace[i].Data[0] == val) {
            return 1;
        }
    }
    return 0;
}

static int trace_has_reg_write_bytes(const MOCK_BUS* b, unsigned short reg,
                                     const unsigned char* bytes, unsigned long len)
{
    unsigned long i;
    for (i = 0; i < b->TraceCount; i++) {
        if (b->Trace[i].Kind == MOCK_OP_REG_WRITE && b->Trace[i].Reg == reg &&
            b->Trace[i].Length == len && memcmp(b->Trace[i].Data, bytes, len) == 0) {
            return 1;
        }
    }
    return 0;
}

static int trace_has_any_reg_write(const MOCK_BUS* b, unsigned short reg)
{
    unsigned long i;
    for (i = 0; i < b->TraceCount; i++) {
        if (b->Trace[i].Kind == MOCK_OP_REG_WRITE && b->Trace[i].Reg == reg) {
            return 1;
        }
    }
    return 0;
}

static int trace_has_reg_mask(const MOCK_BUS* b, unsigned short reg, unsigned char val, unsigned char mask)
{
    unsigned long i;
    for (i = 0; i < b->TraceCount; i++) {
        if (b->Trace[i].Kind == MOCK_OP_REG_MASK && b->Trace[i].Reg == reg &&
            b->Trace[i].Value == val && b->Trace[i].Mask == mask) {
            return 1;
        }
    }
    return 0;
}

static int trace_has_ctrl(const MOCK_BUS* b, unsigned char opcode, unsigned char val)
{
    unsigned long i;
    for (i = 0; i < b->TraceCount; i++) {
        if (b->Trace[i].Kind == MOCK_OP_CTRL_CMD && b->Trace[i].Reg == opcode &&
            b->Trace[i].Value == val) {
            return 1;
        }
    }
    return 0;
}

static int trace_find_reg_write_byte_from(const MOCK_BUS* b, unsigned long start,
                                          unsigned short reg, unsigned char val)
{
    unsigned long i;
    for (i = start; i < b->TraceCount; i++) {
        if (b->Trace[i].Kind == MOCK_OP_REG_WRITE && b->Trace[i].Reg == reg &&
            b->Trace[i].Length >= 1 && b->Trace[i].Data[0] == val) {
            return (int)i;
        }
    }
    return -1;
}

/* EDID builder helpers */
static void finalize_edid_checksum(unsigned char* block)
{
    unsigned long i;
    unsigned char sum = 0;
    for (i = 0; i < 127; i++) sum = (unsigned char)(sum + block[i]);
    block[127] = (unsigned char)(0u - sum);
}

static void build_base_edid(unsigned char* block, unsigned char extCount)
{
    static const unsigned char hdr[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    memset(block, 0, 128);
    memcpy(block, hdr, 8);
    /* Manufacturer "SNY", product 0x1234 */
    block[8] = 0x4D; block[9] = 0xD9;
    block[10] = 0x34; block[11] = 0x12;
    /* Version 1.4 */
    block[18] = 1; block[19] = 4;
    /* DTD 0: 1920x1080@60 (148.5 MHz = 14850) */
    block[54] = (unsigned char)(14850u & 0xFFu);
    block[55] = (unsigned char)((14850u >> 8) & 0xFFu);
    block[56] = (unsigned char)(1920u & 0xFFu);
    block[57] = (unsigned char)(280u & 0xFFu);
    block[58] = (unsigned char)(((1920u >> 8) << 4) | ((280u >> 8) & 0x0Fu));
    block[59] = (unsigned char)(1080u & 0xFFu);
    block[60] = (unsigned char)(45u & 0xFFu);
    block[61] = (unsigned char)(((1080u >> 8) << 4) | ((45u >> 8) & 0x0Fu));
    block[62] = 88u;
    block[63] = 44u;
    block[64] = (4u << 4) | 5u;
    block[65] = 0u;
    block[71] = 0x1Eu; /* digital separate, PHSYNC | PVSYNC */
    block[126] = extCount;
    finalize_edid_checksum(block);
}

static void build_cta_hfvsdb_block(unsigned char* block, int scdcPresent, unsigned char maxFrlRate,
                                   int ycbcr422, unsigned char maxTmdsChar5Mhz)
{
    unsigned long p = 4;
    memset(block, 0, 128);
    block[0] = 0x02; /* CTA-861 */
    block[1] = 0x03; /* Rev 3 */
    block[3] = (unsigned char)(0x40u | (ycbcr422 ? 0x10u : 0x00u)); /* BasicAudio + optional YCbCr422 */

    /* HDMI 1.4 VSDB (tag=3, len=7, OUI 03 0C 00, MaxTMDS=60 -> 300 MHz) */
    block[p++] = (3u << 5) | 7u;
    block[p++] = 0x03; block[p++] = 0x0C; block[p++] = 0x00;
    block[p++] = 0x10; block[p++] = 0x00;
    block[p++] = 0x00;
    block[p++] = 60u;

    /* HDMI Forum VSDB (tag=3, len=7, OUI D8 5D C4, ver=1) */
    block[p++] = (3u << 5) | 7u;
    block[p++] = 0xD8; block[p++] = 0x5D; block[p++] = 0xC4;
    block[p++] = 0x01;
    block[p++] = maxTmdsChar5Mhz;
    block[p++] = scdcPresent ? 0x88u : 0x00u; /* SCDC_Present | LTE_340Mcsc_scramble */
    block[p++] = (unsigned char)((maxFrlRate & 0x0Fu) << 4);

    block[2] = (unsigned char)p; /* dtdStart */
    finalize_edid_checksum(block);
}

static void build_dummy_cta_block(unsigned char* block)
{
    memset(block, 0, 128);
    block[0] = 0x02;
    block[1] = 0x03;
    block[2] = 4;
    block[3] = 0x00;
    finalize_edid_checksum(block);
}

/* Standard test timings */
static BC250_TARGET_TIMING timing_1080p60(void)
{
    BC250_TARGET_TIMING t = { 148500, 1920, 280, 88, 44, 1080, 45, 4, 5, 0x1Eu };
    return t;
}

static BC250_TARGET_TIMING timing_4k60(void)
{
    BC250_TARGET_TIMING t = { 594000, 3840, 560, 176, 88, 2160, 90, 8, 10, 0x1Eu };
    return t;
}

static BC250_TARGET_TIMING timing_4k120(void)
{
    BC250_TARGET_TIMING t = { 1188000, 3840, 560, 176, 88, 2160, 90, 8, 10, 0x1Eu };
    return t;
}

static BC250_TARGET_TIMING timing_1440p120_manual(void)
{
    /* 2560x1440@120 CVT-RB: HTotal=2720 (HBlank=160, HSyncOffset=48, HSyncWidth=32),
     * VTotal=1525 (VBlank=85, VSyncOffset=3, VSyncWidth=5), PixelClock=497750 kHz, PHSYNC|NVSYNC (0x1A). */
    BC250_TARGET_TIMING t = { 497750, 2560, 160, 48, 32, 1440, 85, 3, 5, 0x1Au };
    return t;
}

/* Case 1: test_init_flava3_and_verde */
static void test_init_flava3_and_verde(void)
{
    MOCK_BUS bus;
    BC250_PS5_BRIDGE_IO io;
    BC250_PS5_BRIDGE_CORE* core = (BC250_PS5_BRIDGE_CORE*)calloc(1, sizeof(*core));
    long st;

    /* FLAVA3 */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    mock_make_io(&bus, &io);
    st = Bc250Ps5BridgeInit(core, &io, NULL);
    CHECK(st == BC250_DISP_STATUS_SUCCESS);
    CHECK(core->State == BC250_PS5_BRIDGE_PROBED);
    CHECK(trace_has_ctrl(&bus, BC250_PS5_CTRL_HDCP_MODE, 0x03u));
    CHECK(trace_has_reg_write_byte(&bus, 0x705Fu, 0x12u));
    CHECK(trace_has_reg_write_byte(&bus, 0x6008u, 0x00u));
    CHECK(Bc250Ps5BridgeDpAudioN(core) == BC250_DPAUDIO_AUD_N_FLAVA3);
    Bc250Ps5BridgeCleanup(core);
    CHECK(core->State == BC250_PS5_BRIDGE_UNINITIALIZED);

    /* VERDE with default AllowVerdeModeset=0: 0 register writes */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_VERDE, 1u);
    mock_make_io(&bus, &io);
    st = Bc250Ps5BridgeInit(core, &io, NULL);
    CHECK(st == BC250_DISP_STATUS_SUCCESS);
    CHECK(core->State == BC250_PS5_BRIDGE_PROBED);
    CHECK(bus.RegWriteCount == 0ul);
    CHECK(Bc250Ps5BridgeDpAudioN(core) == BC250_DPAUDIO_AUD_N_DEFAULT);
    Bc250Ps5BridgeCleanup(core);

    free(core);
}

/* Case 2: test_init_nack_and_invalid_wiring */
static void test_init_nack_and_invalid_wiring(void)
{
    MOCK_BUS bus;
    BC250_PS5_BRIDGE_IO io;
    BC250_PS5_BRIDGE_CORE* core = (BC250_PS5_BRIDGE_CORE*)calloc(1, sizeof(*core));
    long st;

    /* (a) QueryCaps NACK */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    bus.QueryCapsStatus = BC250_DISP_STATUS_DEVICE;
    mock_make_io(&bus, &io);
    st = Bc250Ps5BridgeInit(core, &io, NULL);
    CHECK(st == BC250_DISP_STATUS_DEVICE);
    CHECK(bus.RegWriteCount == 0ul);
    CHECK(core->State == BC250_PS5_BRIDGE_UNINITIALIZED);

    /* (b) QueryCaps == NULL */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    mock_make_io(&bus, &io);
    io.QueryCaps = NULL;
    st = Bc250Ps5BridgeInit(core, &io, NULL);
    CHECK(st == BC250_DISP_STATUS_NOT_SUPPORTED);
    CHECK(bus.RegWriteCount == 0ul);
    CHECK(core->State == BC250_PS5_BRIDGE_UNINITIALIZED);

    /* (c) Invalid DpChSwap = 0x00 (duplicate lane 0) */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    bus.HwInfo.DpChSwap = 0x00u;
    mock_make_io(&bus, &io);
    st = Bc250Ps5BridgeInit(core, &io, NULL);
    CHECK(st == BC250_DISP_STATUS_MISMATCH);
    CHECK(bus.RegWriteCount == 0ul);
    CHECK(core->State == BC250_PS5_BRIDGE_UNINITIALIZED);

    /* Invalid DpPolarity = 0x10 */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    bus.HwInfo.DpPolarity = 0x10u;
    mock_make_io(&bus, &io);
    st = Bc250Ps5BridgeInit(core, &io, NULL);
    CHECK(st == BC250_DISP_STATUS_MISMATCH);
    CHECK(bus.RegWriteCount == 0ul);

    /* (d) Mid-init RegWrite NACK on 0x6A03 */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    bus.FailOnRegWrite = 1;
    bus.FailRegWriteAddr = 0x6A03u;
    bus.FailRegWriteStatus = BC250_DISP_STATUS_DEVICE;
    mock_make_io(&bus, &io);
    st = Bc250Ps5BridgeInit(core, &io, NULL);
    CHECK(st == BC250_DISP_STATUS_DEVICE);
    CHECK(core->State == BC250_PS5_BRIDGE_FAULTED);
    CHECK(core->BusErrors == 1ul);

    free(core);
}

/* Case 3: test_edid_single_block_and_multiblock_segment */
static void test_edid_single_block_and_multiblock_segment(void)
{
    MOCK_BUS bus;
    BC250_PS5_BRIDGE_IO io;
    BC250_PS5_BRIDGE_CORE* core = (BC250_PS5_BRIDGE_CORE*)calloc(1, sizeof(*core));
    unsigned char out[BC250_EDID_MAX_BYTES];
    unsigned long outLen = 0;
    unsigned long i;
    int sawSeg1 = 0, sawOff00InSeg1 = 0, sawOff80InSeg1 = 0;
    unsigned char segSeen = 0;

    /* (a) 128-byte single block */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    build_base_edid(bus.EdidStore, 0u);
    bus.EdidStoreLen = 128;
    mock_make_io(&bus, &io);
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);
    mock_reset_trace(&bus);

    CHECK(Bc250Ps5BridgeReadEdid(core, out, sizeof(out), &outLen) == BC250_DISP_STATUS_SUCCESS);
    CHECK(core->EdidValid == 1);
    CHECK(core->EdidLength == 128ul);
    CHECK(outLen == 128ul);
    CHECK(bus.SegmentWriteCalls == 0ul);
    CHECK(bus.EdidReadCalls == 8ul);

    /* (b) 512-byte 4-block E-DDC with HF-VSDB */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    build_base_edid(bus.EdidStore, 3u);
    build_cta_hfvsdb_block(bus.EdidStore + 128, 1, 4u, 1, 120u);
    build_dummy_cta_block(bus.EdidStore + 256);
    build_dummy_cta_block(bus.EdidStore + 384);
    bus.EdidStoreLen = 512;
    mock_make_io(&bus, &io);
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);
    mock_reset_trace(&bus);

    CHECK(Bc250Ps5BridgeReadEdid(core, out, sizeof(out), &outLen) == BC250_DISP_STATUS_SUCCESS);
    CHECK(core->EdidValid == 1);
    CHECK(core->EdidLength == 512ul);
    CHECK(outLen == 512ul);
    CHECK(bus.SegmentWriteCalls >= 2ul);
    CHECK(core->SinkScdcScrambling == 1);

    /* Verify segment 1 was written before blocks 2 (offset 0x00) and 3 (offset 0x80) */
    for (i = 0; i < bus.TraceCount; i++) {
        if (bus.Trace[i].Kind == MOCK_OP_I2C_XFER) {
            if (bus.Trace[i].Slave == BC250_PS5_DDC_SEGMENT_ADDR) {
                segSeen = bus.Trace[i].WriteByte;
                if (segSeen == 1u) sawSeg1 = 1;
            } else if (bus.Trace[i].Slave == BC250_PS5_DDC_EDID_ADDR && segSeen == 1u) {
                if (bus.Trace[i].WriteByte == 0x00u) sawOff00InSeg1 = 1;
                if (bus.Trace[i].WriteByte == 0x80u) sawOff80InSeg1 = 1;
            }
        }
    }
    CHECK(sawSeg1 == 1);
    CHECK(sawOff00InSeg1 == 1);
    CHECK(sawOff80InSeg1 == 1);
    CHECK(bus.CurrentSegment == 0u);

    /* (c) Small 128-byte OutBuf still reads all blocks into Core so CTA HF-VSDB caps stay intact,
     *     and transient segment pointer NACK retries cleanly. */
    bus.I2cFailSegRemaining = 1;
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgeReadEdid(core, out, 128ul, &outLen) == BC250_DISP_STATUS_SUCCESS);
    CHECK(outLen == 128ul);
    CHECK(core->EdidLength == 512ul);
    CHECK(core->SinkScdcScrambling == 1);
    CHECK(core->EdidRetries >= 1ul);
    CHECK(bus.CurrentSegment == 0u);

    free(core);
}

/* Case 4: test_edid_nack_retry_and_bad_checksum */
static void test_edid_nack_retry_and_bad_checksum(void)
{
    MOCK_BUS bus;
    BC250_PS5_BRIDGE_IO io;
    BC250_PS5_BRIDGE_CORE* core = (BC250_PS5_BRIDGE_CORE*)calloc(1, sizeof(*core));
    unsigned char out[BC250_EDID_MAX_BYTES];
    unsigned long outLen = 0;
    long st;

    /* (a) 2 transient NACKs on chunk 3 of block 0, ACK on 3rd attempt */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    build_base_edid(bus.EdidStore, 0u);
    bus.EdidStoreLen = 128;
    bus.I2cFailChunkIndex = 3;
    bus.I2cFailRemaining = 2;
    mock_make_io(&bus, &io);
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);

    st = Bc250Ps5BridgeReadEdid(core, out, sizeof(out), &outLen);
    CHECK(st == BC250_DISP_STATUS_SUCCESS);
    CHECK(core->EdidRetries == 2ul);
    CHECK(core->EdidValid == 1);

    /* (b) Persistent NACK on block 0: fresh core -> EdidValid == 0; cached core -> cache preserved */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    bus.I2cFailAllReads = 1;
    mock_make_io(&bus, &io);
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);
    st = Bc250Ps5BridgeReadEdid(core, out, sizeof(out), &outLen);
    CHECK(st == BC250_DISP_STATUS_DEVICE);
    CHECK(core->EdidValid == 0);

    /* Now seed valid EDID, then hit persistent NACK -> prior cache untouched */
    build_base_edid(out, 0u);
    CHECK(Bc250Ps5BridgeIngestEdid(core, out, 128) == BC250_DISP_STATUS_SUCCESS);
    CHECK(core->EdidValid == 1);
    st = Bc250Ps5BridgeReadEdid(core, out, sizeof(out), &outLen);
    CHECK(st == BC250_DISP_STATUS_DEVICE);
    CHECK(core->EdidValid == 1);
    CHECK(core->EdidLength == 128ul);

    /* (c) Corrupt base block checksum */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    build_base_edid(bus.EdidStore, 0u);
    bus.EdidStore[127] ^= 0x55u;
    bus.EdidStoreLen = 128;
    mock_make_io(&bus, &io);
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);
    st = Bc250Ps5BridgeReadEdid(core, out, sizeof(out), &outLen);
    CHECK(st == BC250_DISP_STATUS_MISMATCH);
    CHECK(core->EdidValid == 0);

    /* (d) Valid base block + corrupt extension block 1 checksum -> base block only (128 bytes) */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    build_base_edid(bus.EdidStore, 1u);
    build_dummy_cta_block(bus.EdidStore + 128);
    bus.EdidStore[255] ^= 0xFFu;
    bus.EdidStoreLen = 256;
    mock_make_io(&bus, &io);
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);
    st = Bc250Ps5BridgeReadEdid(core, out, sizeof(out), &outLen);
    CHECK(st == BC250_DISP_STATUS_SUCCESS);
    CHECK(core->EdidValid == 1);
    CHECK(core->EdidLength == 128ul);
    CHECK(outLen == 128ul);

    free(core);
}

/* Case 5: test_edid_ps5_byte0_quirk */
static void test_edid_ps5_byte0_quirk(void)
{
    MOCK_BUS bus;
    BC250_PS5_BRIDGE_IO io;
    BC250_PS5_BRIDGE_CORE* core = (BC250_PS5_BRIDGE_CORE*)calloc(1, sizeof(*core));
    unsigned char raw[128];
    long st;

    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    mock_make_io(&bus, &io);
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);

    /* (a) Byte 0 == 0x01 quirk: normalized to 0x00 and checksum recomputed */
    build_base_edid(raw, 0u);
    raw[0] = 0x01u;
    finalize_edid_checksum(raw);
    st = Bc250Ps5BridgeIngestEdid(core, raw, 128);
    CHECK(st == BC250_DISP_STATUS_SUCCESS);
    CHECK(core->EdidValid == 1);
    CHECK(core->EdidRaw[0] == 0x00u);
    CHECK(Bc250EdidChecksumValid(core->EdidRaw) == 1);

    /* (b) Byte 0 == 0x02 (not the quirk): rejected with MISMATCH */
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);
    build_base_edid(raw, 0u);
    raw[0] = 0x02u;
    finalize_edid_checksum(raw);
    st = Bc250Ps5BridgeIngestEdid(core, raw, 128);
    CHECK(st == BC250_DISP_STATUS_MISMATCH);
    CHECK(core->EdidValid == 0);

    free(core);
}

/* Case 6: test_hpd_debounce_and_transitions */
static void test_hpd_debounce_and_transitions(void)
{
    MOCK_BUS bus;
    BC250_PS5_BRIDGE_IO io;
    BC250_PS5_BRIDGE_CORE* core = (BC250_PS5_BRIDGE_CORE*)calloc(1, sizeof(*core));
    unsigned char raw[128];
    int conn = -1;
    BC250_PS5_HPD_EVENT ev = BC250_PS5_HPD_UNCHANGED;
    long st;

    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    mock_make_io(&bus, &io);
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);

    /* 2 stable 1 samples -> CONNECTED, Gen=1 */
    bus.HpdSamples[0] = 1; bus.HpdSamples[1] = 1;
    bus.HpdSampleCount = 2; bus.HpdCursor = 0;
    st = Bc250Ps5BridgeQueryHpd(core, &conn, &ev);
    CHECK(st == BC250_DISP_STATUS_SUCCESS);
    CHECK(conn == 1 && core->Connected == 1);
    CHECK(ev == BC250_PS5_HPD_CONNECTED);
    CHECK(core->Generation == 1ul);

    /* Seed EDID, ActiveMode, RejectedCount to verify disconnect clears them */
    build_base_edid(raw, 0u);
    CHECK(Bc250Ps5BridgeIngestEdid(core, raw, 128) == BC250_DISP_STATUS_SUCCESS);
    core->HasActiveMode = 1;
    core->RejectedCount = 2;

    /* Steady 1 -> UNCHANGED, Gen=1 */
    bus.HpdSamples[0] = 1; bus.HpdSamples[1] = 1;
    bus.HpdSampleCount = 2; bus.HpdCursor = 0;
    st = Bc250Ps5BridgeQueryHpd(core, &conn, &ev);
    CHECK(st == BC250_DISP_STATUS_SUCCESS);
    CHECK(conn == 1 && ev == BC250_PS5_HPD_UNCHANGED && core->Generation == 1ul);

    /* Bouncing 0,1 across all 3 passes -> BUSY, stays connected */
    bus.HpdSamples[0] = 0; bus.HpdSamples[1] = 1;
    bus.HpdSamples[2] = 0; bus.HpdSamples[3] = 1;
    bus.HpdSamples[4] = 0; bus.HpdSamples[5] = 1;
    bus.HpdSampleCount = 6; bus.HpdCursor = 0;
    st = Bc250Ps5BridgeQueryHpd(core, &conn, &ev);
    CHECK(st == BC250_DISP_STATUS_BUSY);
    CHECK(core->Connected == 1);
    CHECK(core->Generation == 1ul);

    /* 2 stable 0 samples -> DISCONNECTED, Gen=2, clears EdidValid/HasActiveMode/RejectedCount */
    bus.HpdSamples[0] = 0; bus.HpdSamples[1] = 0;
    bus.HpdSampleCount = 2; bus.HpdCursor = 0;
    st = Bc250Ps5BridgeQueryHpd(core, &conn, &ev);
    CHECK(st == BC250_DISP_STATUS_SUCCESS);
    CHECK(conn == 0 && core->Connected == 0);
    CHECK(ev == BC250_PS5_HPD_DISCONNECTED);
    CHECK(core->Generation == 2ul);
    CHECK(core->EdidValid == 0);
    CHECK(core->HasActiveMode == 0);
    CHECK(core->RejectedCount == 0ul);

    /* QueryHpd error -> returns error, Connected stays 0 */
    bus.HpdStatus = BC250_DISP_STATUS_DEVICE;
    st = Bc250Ps5BridgeQueryHpd(core, &conn, &ev);
    CHECK(st == BC250_DISP_STATUS_DEVICE);
    CHECK(conn == 0 && core->Connected == 0 && ev == BC250_PS5_HPD_UNCHANGED);

    free(core);
}

/* Case 7: test_mode_flava3_tmds_standard_and_scrambling */
static void test_mode_flava3_tmds_standard_and_scrambling(void)
{
    MOCK_BUS bus;
    BC250_PS5_BRIDGE_IO io;
    BC250_PS5_BRIDGE_CORE* core = (BC250_PS5_BRIDGE_CORE*)calloc(1, sizeof(*core));
    BC250_TARGET_TIMING t1080 = timing_1080p60();
    BC250_TARGET_TIMING t4k = timing_4k60();
    BC250_PS5_MODE_PLAN plan;
    unsigned char edid[256];
    static const unsigned char scdcCmd[4] = { 0xA8u, 0x20u, 0x00u, 0x80u };

    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    mock_make_io(&bus, &io);
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);

    build_base_edid(edid, 1u);
    build_cta_hfvsdb_block(edid + 128, 1, 4u, 1, 120u); /* 600 MHz, SCDC=1 */
    CHECK(Bc250Ps5BridgeIngestEdid(core, edid, 256) == BC250_DISP_STATUS_SUCCESS);

    /* (a) 1080p60 (VIC 16, 148.5 MHz) */
    CHECK(Bc250Ps5BridgePrepareMode(core, &t1080, &plan) == BC250_DISP_STATUS_SUCCESS);
    CHECK(plan.CtaVic == 16u && plan.Scrambling == 0 && plan.ManualTiming == 0);
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgeApplyMode(core, &plan) == BC250_DISP_STATUS_SUCCESS);
    CHECK(trace_has_reg_write_byte(&bus, 0x7019u, 0x00u));
    CHECK(trace_has_reg_write_byte(&bus, 0x7227u, 16u));
    CHECK(trace_has_reg_write_byte(&bus, 0x7011u, 0xD5u));
    CHECK(!trace_has_any_reg_write(&bus, 0x7C00u));
    CHECK(trace_has_reg_write_byte(&bus, 0x705Fu, 0x00u));
    CHECK(core->ScramblingActive == 0);

    /* (b) 4K60 (VIC 97, 594 MHz) with SinkScdcScrambling=1 */
    CHECK(Bc250Ps5BridgePrepareMode(core, &t4k, &plan) == BC250_DISP_STATUS_SUCCESS);
    CHECK(plan.CtaVic == 97u && plan.Scrambling == 1);
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgeApplyMode(core, &plan) == BC250_DISP_STATUS_SUCCESS);
    CHECK(trace_has_reg_write_byte(&bus, 0x7019u, 0x01u));
    CHECK(trace_has_reg_write_byte(&bus, 0x7C00u, 0x03u));
    CHECK(trace_has_reg_write_bytes(&bus, 0x7A80u, scdcCmd, 4u));
    CHECK(trace_has_reg_write_byte(&bus, 0x7011u, 0xFFu));
    CHECK(core->ScramblingActive == 1);

    /* (c) Switch back from 4K60 to 1080p60 -> clears SCDC 0x7C00=0x00 */
    CHECK(Bc250Ps5BridgePrepareMode(core, &t1080, &plan) == BC250_DISP_STATUS_SUCCESS);
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgeApplyMode(core, &plan) == BC250_DISP_STATUS_SUCCESS);
    CHECK(trace_has_reg_write_byte(&bus, 0x7C00u, 0x00u));
    CHECK(core->ScramblingActive == 0);

    /* (d) 4K60 with SinkScdcScrambling=0 -> PrepareMode == NOT_SUPPORTED, 0 writes */
    build_base_edid(edid, 1u);
    build_cta_hfvsdb_block(edid + 128, 0, 0u, 0, 60u); /* 300 MHz, no SCDC */
    CHECK(Bc250Ps5BridgeIngestEdid(core, edid, 256) == BC250_DISP_STATUS_SUCCESS);
    CHECK(core->SinkScdcScrambling == 0);
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgePrepareMode(core, &t4k, &plan) == BC250_DISP_STATUS_NOT_SUPPORTED);
    CHECK(bus.RegWriteCount == 0ul);

    /* (e) ApplyMode validates Plan fields against PrepareMode checkPlan */
    CHECK(Bc250Ps5BridgePrepareMode(core, &t1080, &plan) == BC250_DISP_STATUS_SUCCESS);
    plan.Scrambling = 1;
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgeApplyMode(core, &plan) == BC250_DISP_STATUS_INVALID);
    CHECK(bus.RegWriteCount == 0ul);

    CHECK(Bc250Ps5BridgePrepareMode(core, &t1080, &plan) == BC250_DISP_STATUS_SUCCESS);
    plan.BridgeSelector = 0x99u;
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgeApplyMode(core, &plan) == BC250_DISP_STATUS_INVALID);
    CHECK(bus.RegWriteCount == 0ul);

    free(core);
}

/* Case 8: test_mode_flava3_manual_timing_math */
static void test_mode_flava3_manual_timing_math(void)
{
    MOCK_BUS bus;
    BC250_PS5_BRIDGE_IO io;
    BC250_PS5_BRIDGE_CORE* core = (BC250_PS5_BRIDGE_CORE*)calloc(1, sizeof(*core));
    BC250_TARGET_TIMING t = timing_1440p120_manual();
    BC250_PS5_MODE_PLAN plan;
    unsigned char edid[256];
    /* Expected manual timing math:
     * HTotal = 2560 + 160 = 2720, HSyncStart = 2560 + 48 = 2608
     * VTotal = 1440 + 85 = 1525, VSyncStart = 1440 + 3 = 1443
     * hstart = 2720 - 2608 - 2 = 110 (0x006E)
     * vstart = 1525 - 1443 + 1 = 83 (0x0053)
     * width  = 2560 - 1 = 2559 (0x09FF)
     * height = 1440 - 1 = 1439 (0x059F)
     * htotal = 2719 (0x0A9F)
     * hsync  = 31 (0x001F)
     * frame  = 2720 * 1525 - 1 = 4147999 (0x003F4B1F)
     * vsync  = 2720 * 5 - 1 = 13599 (0x00351F)
     * clock  = 497750 / 1000 = 497 (0x01F1) -> { 0xF1, 0x81 }
     */
    static const unsigned char exp7042[8] = {
        0x6Eu, 0x00u, 0x53u, 0x00u, 0xFFu, 0x09u, 0x9Fu, 0x05u
    };
    static const unsigned char exp7063[11] = {
        0x9Fu, 0x0Au, 0x1Fu, 0x00u, 0x1Fu, 0x4Bu, 0x3Fu, 0x00u, 0x1Fu, 0x35u, 0x00u
    };
    static const unsigned char exp7078[2] = { 0xF1u, 0x81u };

    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    mock_make_io(&bus, &io);
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);

    build_base_edid(edid, 1u);
    build_cta_hfvsdb_block(edid + 128, 1, 0u, 0, 120u); /* 600 MHz, SCDC=1 */
    CHECK(Bc250Ps5BridgeIngestEdid(core, edid, 256) == BC250_DISP_STATUS_SUCCESS);

    CHECK(Bc250Ps5BridgePrepareMode(core, &t, &plan) == BC250_DISP_STATUS_SUCCESS);
    CHECK(plan.ManualTiming == 1);
    CHECK(plan.BridgeSelector == 0x05u);
    CHECK(plan.Scrambling == 1);

    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgeApplyMode(core, &plan) == BC250_DISP_STATUS_SUCCESS);
    CHECK(trace_has_reg_write_bytes(&bus, 0x7042u, exp7042, 8u));
    CHECK(trace_has_reg_write_byte(&bus, 0x704Fu, 0x12u));
    CHECK(trace_has_reg_write_bytes(&bus, 0x7063u, exp7063, 11u));
    CHECK(trace_has_reg_write_bytes(&bus, 0x7078u, exp7078, 2u));

    free(core);
}

/* Case 9: test_mode_frl_and_verde_safety_gates */
static void test_mode_frl_and_verde_safety_gates(void)
{
    MOCK_BUS bus;
    BC250_PS5_BRIDGE_IO io;
    BC250_PS5_BRIDGE_POLICY pol;
    BC250_PS5_BRIDGE_CORE* core = (BC250_PS5_BRIDGE_CORE*)calloc(1, sizeof(*core));
    BC250_TARGET_TIMING t4k120 = timing_4k120();
    BC250_TARGET_TIMING t1080 = timing_1080p60();
    BC250_TARGET_TIMING tManual = timing_1440p120_manual();
    BC250_PS5_MODE_PLAN plan;
    unsigned char edid[256];

    /* (a) 4K@120 (VIC 118, 1188 MHz) has no bridge writer */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    mock_make_io(&bus, &io);
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);
    build_base_edid(edid, 1u);
    build_cta_hfvsdb_block(edid + 128, 1, 4u, 1, 120u);
    CHECK(Bc250Ps5BridgeIngestEdid(core, edid, 256) == BC250_DISP_STATUS_SUCCESS);
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgePrepareMode(core, &t4k120, &plan) == BC250_DISP_STATUS_NOT_SUPPORTED);
    CHECK(bus.RegWriteCount == 0ul);

    /* (b) VERDE with default AllowVerdeModeset=0 requesting 1080p60 */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_VERDE, 1u);
    mock_make_io(&bus, &io);
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgePrepareMode(core, &t1080, &plan) == BC250_DISP_STATUS_NOT_SUPPORTED);
    CHECK(bus.RegWriteCount == 0ul);

    /* (c) VERDE with AllowVerdeModeset=1 requesting non-stock timing or 10 bpc */
    memset(&pol, 0, sizeof(pol));
    pol.AllowVerdeModeset = 1;
    pol.AllowExtendedModes = 0;
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_VERDE, 1u);
    mock_make_io(&bus, &io);
    CHECK(Bc250Ps5BridgeInit(core, &io, &pol) == BC250_DISP_STATUS_SUCCESS);
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgePrepareMode(core, &tManual, &plan) == BC250_DISP_STATUS_NOT_SUPPORTED);
    CHECK(bus.RegWriteCount == 0ul);

    /* Also test ApplyMode rejecting a 10 bpc plan on VERDE */
    CHECK(Bc250Ps5BridgePrepareMode(core, &t1080, &plan) == BC250_DISP_STATUS_SUCCESS);
    plan.BitsPerComponent = 10ul;
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgeApplyMode(core, &plan) == BC250_DISP_STATUS_NOT_SUPPORTED);
    CHECK(bus.RegWriteCount == 0ul);

    free(core);
}

/* Case 10: test_mode_apply_error_and_rollback */
static void test_mode_apply_error_and_rollback(void)
{
    MOCK_BUS bus;
    BC250_PS5_BRIDGE_IO io;
    BC250_PS5_BRIDGE_CORE* core = (BC250_PS5_BRIDGE_CORE*)calloc(1, sizeof(*core));
    BC250_TARGET_TIMING t1080 = timing_1080p60();
    BC250_TARGET_TIMING t4k = timing_4k60();
    BC250_PS5_MODE_PLAN plan1080, plan4k;
    unsigned char edid[256];
    int blankIdx, replayIdx;

    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    mock_make_io(&bus, &io);
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);
    build_base_edid(edid, 1u);
    build_cta_hfvsdb_block(edid + 128, 1, 4u, 1, 120u);
    CHECK(Bc250Ps5BridgeIngestEdid(core, edid, 256) == BC250_DISP_STATUS_SUCCESS);

    /* Apply 1080p60 -> Active */
    CHECK(Bc250Ps5BridgePrepareMode(core, &t1080, &plan1080) == BC250_DISP_STATUS_SUCCESS);
    CHECK(Bc250Ps5BridgeApplyMode(core, &plan1080) == BC250_DISP_STATUS_SUCCESS);
    CHECK(core->State == BC250_PS5_BRIDGE_ACTIVE && core->HasActiveMode == 1);

    /* Apply 4K60 with timeout on RegWait(0x7011, 0xFF, CLEAR) -> rollback to 1080p60 */
    CHECK(Bc250Ps5BridgePrepareMode(core, &t4k, &plan4k) == BC250_DISP_STATUS_SUCCESS);
    mock_reset_trace(&bus);
    bus.FailOnRegWait = 1;
    bus.FailRegWaitAddr = 0x7011u;
    bus.FailRegWaitMask = 0xFFu;
    bus.FailRegWaitExpectSet = 0;
    bus.FailRegWaitCountdown = 0;
    bus.FailRegWaitAlways = 0;
    bus.FailRegWaitStatus = BC250_DISP_STATUS_TIMEOUT;

    CHECK(Bc250Ps5BridgeApplyMode(core, &plan4k) == BC250_DISP_STATUS_TIMEOUT);
    CHECK(core->Rollbacks == 1ul);
    CHECK(core->State == BC250_PS5_BRIDGE_ACTIVE);
    CHECK(core->HasActiveMode == 1 && core->ActiveMode.CtaVic == 16u);
    CHECK(core->RejectedCount == 1ul);

    /* Trace shows blank (0x705F=0x80) followed by replay of 1080p60 (0x7227=16) */
    blankIdx = trace_find_reg_write_byte_from(&bus, 0, 0x705Fu, 0x80u);
    CHECK(blankIdx >= 0);
    replayIdx = (blankIdx >= 0) ? trace_find_reg_write_byte_from(&bus, (unsigned long)blankIdx + 1, 0x7227u, 16u) : -1;
    CHECK(replayIdx > blankIdx);

    /* Subsequent PrepareMode(4K60) refuses immediately without I/O */
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgePrepareMode(core, &t4k, &plan4k) == BC250_DISP_STATUS_NOT_SUPPORTED);
    CHECK(bus.RegWriteCount == 0ul);

    /* Second test: rollback also fails -> FAULTED, HasActiveMode == 0, output blanked */
    core->RejectedCount = 0;
    CHECK(Bc250Ps5BridgePrepareMode(core, &t4k, &plan4k) == BC250_DISP_STATUS_SUCCESS);
    mock_reset_trace(&bus);
    bus.FailOnRegWait = 1;
    bus.FailRegWaitAddr = 0x7011u;
    bus.FailRegWaitMask = 0xFFu;
    bus.FailRegWaitExpectSet = 0;
    bus.FailRegWaitAlways = 1;
    bus.FailRegWaitStatus = BC250_DISP_STATUS_TIMEOUT;

    CHECK(Bc250Ps5BridgeApplyMode(core, &plan4k) == BC250_DISP_STATUS_TIMEOUT);
    CHECK(core->State == BC250_PS5_BRIDGE_FAULTED);
    CHECK(core->HasActiveMode == 0);
    CHECK(trace_has_reg_write_byte(&bus, 0x705Fu, 0x80u));

    free(core);
}

/* Case 11: test_blank_and_audio_acr_and_dp_aud_n */
static void test_blank_and_audio_acr_and_dp_aud_n(void)
{
    MOCK_BUS bus;
    BC250_PS5_BRIDGE_IO io;
    BC250_PS5_BRIDGE_CORE* core = (BC250_PS5_BRIDGE_CORE*)calloc(1, sizeof(*core));
    BC250_PS5_AUDIO_ACR acr;
    BC250_PS5_AUDIO_CONFIG cfg;
    static const unsigned char expCa[7] = { 0x00u, 0x02u, 0x03u, 0x09u, 0x0Bu, 0x11u, 0x13u };
    unsigned long ch;

    /* (a) BlankOutput on FLAVA3 */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    mock_make_io(&bus, &io);
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgeBlankOutput(core, 1) == BC250_DISP_STATUS_SUCCESS);
    CHECK(core->State == BC250_PS5_BRIDGE_BLANKED);
    CHECK(trace_has_reg_write_byte(&bus, 0x705Fu, 0x80u));
    CHECK(Bc250Ps5BridgeBlankOutput(core, 0) == BC250_DISP_STATUS_SUCCESS);
    CHECK(core->State == BC250_PS5_BRIDGE_ACTIVE);
    CHECK(trace_has_reg_write_byte(&bus, 0x705Fu, 0x00u));

    /* (b) ComputeAudioAcr for 32/44.1/48 kHz at 148.5 / 297 / 594 MHz and channels 2..8 + invalid */
    CHECK(Bc250Ps5BridgeComputeAudioAcr(core, 2, 48000, 16, 148500, &acr) == BC250_DISP_STATUS_SUCCESS);
    CHECK(acr.AcrN == 6144ul && acr.AcrCts == 148500ul && acr.DpAudN == BC250_DPAUDIO_AUD_N_FLAVA3);
    CHECK(Bc250Ps5BridgeComputeAudioAcr(core, 2, 48000, 16, 297000, &acr) == BC250_DISP_STATUS_SUCCESS);
    CHECK(acr.AcrN == 6144ul && acr.AcrCts == 297000ul);
    CHECK(Bc250Ps5BridgeComputeAudioAcr(core, 2, 48000, 16, 594000, &acr) == BC250_DISP_STATUS_SUCCESS);
    CHECK(acr.AcrN == 6144ul && acr.AcrCts == 594000ul);

    CHECK(Bc250Ps5BridgeComputeAudioAcr(core, 2, 44100, 16, 148500, &acr) == BC250_DISP_STATUS_SUCCESS);
    CHECK(acr.AcrN == 6272ul && acr.AcrCts == 165000ul);
    CHECK(Bc250Ps5BridgeComputeAudioAcr(core, 2, 44100, 16, 297000, &acr) == BC250_DISP_STATUS_SUCCESS);
    CHECK(acr.AcrN == 6272ul && acr.AcrCts == 330000ul);
    CHECK(Bc250Ps5BridgeComputeAudioAcr(core, 2, 44100, 16, 594000, &acr) == BC250_DISP_STATUS_SUCCESS);
    CHECK(acr.AcrN == 6272ul && acr.AcrCts == 660000ul);

    CHECK(Bc250Ps5BridgeComputeAudioAcr(core, 2, 32000, 16, 148500, &acr) == BC250_DISP_STATUS_SUCCESS);
    CHECK(acr.AcrN == 4096ul && acr.AcrCts == 148500ul);
    CHECK(Bc250Ps5BridgeComputeAudioAcr(core, 2, 32000, 16, 297000, &acr) == BC250_DISP_STATUS_SUCCESS);
    CHECK(acr.AcrN == 4096ul && acr.AcrCts == 297000ul);
    CHECK(Bc250Ps5BridgeComputeAudioAcr(core, 2, 32000, 16, 594000, &acr) == BC250_DISP_STATUS_SUCCESS);
    CHECK(acr.AcrN == 4096ul && acr.AcrCts == 594000ul);

    for (ch = 2; ch <= 8; ch++) {
        CHECK(Bc250Ps5BridgeComputeAudioAcr(core, ch, 48000, 16, 148500, &acr) == BC250_DISP_STATUS_SUCCESS);
        CHECK(acr.SpeakerCa == expCa[ch - 2]);
    }
    CHECK(Bc250Ps5BridgeComputeAudioAcr(core, 1, 48000, 16, 148500, &acr) == BC250_DISP_STATUS_INVALID);
    CHECK(Bc250Ps5BridgeComputeAudioAcr(core, 9, 48000, 16, 148500, &acr) == BC250_DISP_STATUS_INVALID);

    /* (c) ConfigureAudio unmute & mute trace on FLAVA3 (including IEC 60958 rate & word length) */
    memset(&cfg, 0, sizeof(cfg));
    cfg.Channels = 6;
    cfg.SampleRateHz = 48000;
    cfg.BitsPerSample = 16;
    cfg.PixelClockKhz = 148500;
    cfg.Muted = 0;
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgeConfigureAudio(core, &cfg) == BC250_DISP_STATUS_SUCCESS);
    CHECK(trace_has_reg_write_byte(&bus, 0x70B3u, 0x02u));
    CHECK(trace_has_reg_mask(&bus, 0x70B4u, 0x02u, 0x0Fu));
    CHECK(trace_has_reg_mask(&bus, 0x7267u, 0x0Bu, 0xFFu));
    CHECK(trace_has_reg_write_byte(&bus, 0x7204u, 0x10u));
    CHECK(trace_has_reg_write_byte(&bus, 0x70A8u, 0xC0u));
    CHECK(core->AudioConfigured == 1 && core->AudioMuted == 0);

    /* 44.1 kHz / 24-bit -> 0x70B3 = 0x00, 0x70B4 = 0x0B */
    cfg.SampleRateHz = 44100;
    cfg.BitsPerSample = 24;
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgeConfigureAudio(core, &cfg) == BC250_DISP_STATUS_SUCCESS);
    CHECK(trace_has_reg_write_byte(&bus, 0x70B3u, 0x00u));
    CHECK(trace_has_reg_mask(&bus, 0x70B4u, 0x0Bu, 0x0Fu));

    /* 96 kHz / 20-bit -> 0x70B3 = 0x0A, 0x70B4 = 0x0A */
    cfg.SampleRateHz = 96000;
    cfg.BitsPerSample = 20;
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgeConfigureAudio(core, &cfg) == BC250_DISP_STATUS_SUCCESS);
    CHECK(trace_has_reg_write_byte(&bus, 0x70B3u, 0x0Au));
    CHECK(trace_has_reg_mask(&bus, 0x70B4u, 0x0Au, 0x0Fu));

    cfg.Muted = 1;
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgeConfigureAudio(core, &cfg) == BC250_DISP_STATUS_SUCCESS);
    CHECK(trace_has_reg_mask(&bus, 0x70A8u, 0x04u, 0x04u));
    CHECK(core->AudioMuted == 1);

    /* (d) UEFI-only (no bus callbacks) short-circuits cleanly without incrementing BusErrors */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    memset(&io, 0, sizeof(io));
    io.Context = &bus;
    io.QueryCaps = mock_query_caps;
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);
    CHECK(Bc250Ps5BridgeBlankOutput(core, 1) == BC250_DISP_STATUS_NOT_SUPPORTED);
    cfg.Muted = 1;
    CHECK(Bc250Ps5BridgeConfigureAudio(core, &cfg) == BC250_DISP_STATUS_NOT_SUPPORTED);
    cfg.Muted = 0;
    CHECK(Bc250Ps5BridgeConfigureAudio(core, &cfg) == BC250_DISP_STATUS_NOT_SUPPORTED);
    CHECK(core->BusErrors == 0ul);

    /* (e) Reinit preserves Generation, telemetry counters, and Connected state */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    mock_make_io(&bus, &io);
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);
    core->Connected = 1;
    core->Generation = 7ul;
    core->BusErrors = 3ul;
    core->Rollbacks = 2ul;
    core->EdidRetries = 4ul;
    CHECK(Bc250Ps5BridgeReinit(core) == BC250_DISP_STATUS_SUCCESS);
    CHECK(core->Connected == 1 && core->Generation == 7ul);
    CHECK(core->BusErrors == 3ul && core->Rollbacks == 2ul && core->EdidRetries == 4ul);

    /* BlankOutput and DpAudioN on VERDE */
    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_VERDE, 1u);
    mock_make_io(&bus, &io);
    CHECK(Bc250Ps5BridgeInit(core, &io, NULL) == BC250_DISP_STATUS_SUCCESS);
    CHECK(Bc250Ps5BridgeDpAudioN(core) == BC250_DPAUDIO_AUD_N_DEFAULT);
    mock_reset_trace(&bus);
    CHECK(Bc250Ps5BridgeBlankOutput(core, 1) == BC250_DISP_STATUS_SUCCESS);
    CHECK(trace_has_reg_mask(&bus, 0x0105u, 0x00u, 0x03u));
    CHECK(Bc250Ps5BridgeBlankOutput(core, 0) == BC250_DISP_STATUS_SUCCESS);
    CHECK(trace_has_reg_mask(&bus, 0x0105u, 0x01u, 0x03u));

    free(core);
}

/* Case 12: test_two_concurrent_adapters_zero_bleed */
static void test_two_concurrent_adapters_zero_bleed(void)
{
    MOCK_BUS busA, busB;
    BC250_PS5_BRIDGE_IO ioA, ioB;
    BC250_PS5_BRIDGE_POLICY polB;
    BC250_PS5_BRIDGE_CORE* devA = (BC250_PS5_BRIDGE_CORE*)calloc(1, sizeof(*devA));
    BC250_PS5_BRIDGE_CORE* devB = (BC250_PS5_BRIDGE_CORE*)calloc(1, sizeof(*devB));
    BC250_PS5_BRIDGE_CORE* snapA = (BC250_PS5_BRIDGE_CORE*)calloc(1, sizeof(*snapA));
    BC250_TARGET_TIMING t4k = timing_4k60();
    BC250_TARGET_TIMING t1080 = timing_1080p60();
    BC250_PS5_MODE_PLAN planA, planB;
    unsigned char edidA[256], edidB[128], tmp[256];
    unsigned long tmpLen = 0;
    int conn = 0;
    BC250_PS5_HPD_EVENT ev = BC250_PS5_HPD_UNCHANGED;

    /* Setup Dev A: FLAVA3, DIG0, connected, 4K60, EDID A */
    mock_init_bus(&busA, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    mock_make_io(&busA, &ioA);
    CHECK(Bc250Ps5BridgeInit(devA, &ioA, NULL) == BC250_DISP_STATUS_SUCCESS);
    busA.HpdSamples[0] = 1; busA.HpdSamples[1] = 1; busA.HpdSampleCount = 2;
    CHECK(Bc250Ps5BridgeQueryHpd(devA, &conn, &ev) == BC250_DISP_STATUS_SUCCESS);
    build_base_edid(edidA, 1u);
    build_cta_hfvsdb_block(edidA + 128, 1, 4u, 1, 120u);
    CHECK(Bc250Ps5BridgeIngestEdid(devA, edidA, 256) == BC250_DISP_STATUS_SUCCESS);
    CHECK(Bc250Ps5BridgePrepareMode(devA, &t4k, &planA) == BC250_DISP_STATUS_SUCCESS);
    CHECK(Bc250Ps5BridgeApplyMode(devA, &planA) == BC250_DISP_STATUS_SUCCESS);

    /* Setup Dev B: VERDE, DIG1, connected, 1080p60, EDID B */
    mock_init_bus(&busB, BC250_PS5_BRIDGE_TYPE_VERDE, 1u);
    mock_make_io(&busB, &ioB);
    memset(&polB, 0, sizeof(polB));
    polB.AllowVerdeModeset = 1;
    CHECK(Bc250Ps5BridgeInit(devB, &ioB, &polB) == BC250_DISP_STATUS_SUCCESS);
    busB.HpdSamples[0] = 1; busB.HpdSamples[1] = 1; busB.HpdSampleCount = 2;
    CHECK(Bc250Ps5BridgeQueryHpd(devB, &conn, &ev) == BC250_DISP_STATUS_SUCCESS);
    build_base_edid(edidB, 0u);
    edidB[10] = 0x99u; finalize_edid_checksum(edidB);
    CHECK(Bc250Ps5BridgeIngestEdid(devB, edidB, 128) == BC250_DISP_STATUS_SUCCESS);
    CHECK(Bc250Ps5BridgePrepareMode(devB, &t1080, &planB) == BC250_DISP_STATUS_SUCCESS);
    CHECK(Bc250Ps5BridgeApplyMode(devB, &planB) == BC250_DISP_STATUS_SUCCESS);

    /* Snapshot Dev A before mutating Dev B */
    memcpy(snapA, devA, sizeof(*devA));

    /* Trigger HPD disconnect, bus fault, EDID reload, and blank on Dev B */
    busB.HpdSamples[0] = 0; busB.HpdSamples[1] = 0; busB.HpdSampleCount = 2; busB.HpdCursor = 0;
    CHECK(Bc250Ps5BridgeQueryHpd(devB, &conn, &ev) == BC250_DISP_STATUS_SUCCESS);
    busB.I2cFailAllReads = 1;
    CHECK(Bc250Ps5BridgeReadEdid(devB, tmp, sizeof(tmp), &tmpLen) == BC250_DISP_STATUS_DEVICE);
    busB.I2cFailAllReads = 0;
    memcpy(busB.EdidStore, edidB, 128);
    busB.EdidStoreLen = 128;
    CHECK(Bc250Ps5BridgeReadEdid(devB, tmp, sizeof(tmp), &tmpLen) == BC250_DISP_STATUS_SUCCESS);
    CHECK(Bc250Ps5BridgeBlankOutput(devB, 1) == BC250_DISP_STATUS_SUCCESS);

    /* Zero bytes changed in Dev A */
    CHECK(memcmp(snapA, devA, sizeof(*devA)) == 0);
    CHECK(Bc250Ps5BridgeDpAudioN(devA) == BC250_DPAUDIO_AUD_N_FLAVA3);
    CHECK(Bc250Ps5BridgeDpAudioN(devB) == BC250_DPAUDIO_AUD_N_DEFAULT);

    free(snapA);
    free(devB);
    free(devA);
}

static void test_keep_4k60_on_frl_refusal(int failReplay)
{
    MOCK_BUS bus;
    BC250_PS5_BRIDGE_IO io;
    BC250_PS5_BRIDGE_CORE core;
    BC250_TARGET_TIMING lo = timing_4k60(), hi = timing_4k120();
    BC250_PS5_MODE_PLAN active, plan;
    unsigned char edid[256];
    long prep, result;

    mock_init_bus(&bus, BC250_PS5_BRIDGE_TYPE_FLAVA3, 0u);
    mock_make_io(&bus, &io);
    CHECK(!Bc250Ps5BridgeInit(&core, &io, NULL));
    build_base_edid(edid, 1u);
    build_cta_hfvsdb_block(edid + 128, 1, 4u, 1, 120u);
    CHECK(!Bc250Ps5BridgeIngestEdid(&core, edid, 256));
    CHECK(!Bc250Ps5BridgePrepareMode(&core, &lo, &active));
    CHECK(!Bc250Ps5BridgeApplyMode(&core, &active));
    CHECK(core.HasActiveMode && core.ActiveMode.CtaVic == 97u && core.ScramblingActive);
    mock_reset_trace(&bus);
    bus.FailOnRegWait = failReplay;
    bus.FailRegWaitAddr = 0x7011u;
    bus.FailRegWaitMask = 0xffu;
    bus.FailRegWaitExpectSet = 0;
    bus.FailRegWaitAlways = 1;
    bus.FailRegWaitStatus = BC250_DISP_STATUS_TIMEOUT;
    prep = Bc250Ps5BridgePrepareMode(&core, &hi, &plan);
    result = prep;
    if (!prep) result = Bc250Ps5BridgeApplyMode(&core, &plan);
    CHECK(prep == BC250_DISP_STATUS_NOT_SUPPORTED && result == prep);
    CHECK(!bus.TraceCount && !bus.RegWriteCount);
    CHECK(!core.Rollbacks && !core.BusErrors && !core.RejectedCount);
    CHECK(core.State == BC250_PS5_BRIDGE_ACTIVE && core.HasActiveMode &&
          core.ActiveMode.CtaVic == 97u && core.ScramblingActive);
    Bc250Ps5BridgeCleanup(&core);
}

int main(void)
{
    test_init_flava3_and_verde();
    test_init_nack_and_invalid_wiring();
    test_edid_single_block_and_multiblock_segment();
    test_edid_nack_retry_and_bad_checksum();
    test_edid_ps5_byte0_quirk();
    test_hpd_debounce_and_transitions();
    test_mode_flava3_tmds_standard_and_scrambling();
    test_mode_flava3_manual_timing_math();
    test_mode_frl_and_verde_safety_gates();
    test_keep_4k60_on_frl_refusal(0);
    test_keep_4k60_on_frl_refusal(1);
    test_mode_apply_error_and_rollback();
    test_blank_and_audio_acr_and_dp_aud_n();
    test_two_concurrent_adapters_zero_bleed();
    printf("ps5_bridge_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
