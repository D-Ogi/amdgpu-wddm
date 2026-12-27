/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Host checks of the DCN 3.1.4 handover, scan state and brightness transactions.
 * The runner copies the functions under test from phoenix_dcn314.c. Model
 * the register file, OTG lock acknowledgement and frame count only. This
 * checks order, failure propagation and cleanup, not real display timing.
 */
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <limits.h>
#include <string.h>
#include <stdlib.h>
#include "phoenix_dcn314_regs.h"
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_DEVICE_BUSY -1
#define STATUS_DEVICE_NOT_READY -2
#define STATUS_INVALID_PARAMETER -3
#define STATUS_INVALID_DEVICE_STATE -4
#define STATUS_IO_TIMEOUT -5
#define STATUS_DEVICE_DATA_ERROR -6
#define FAULT -7
#define STATUS_ACCESS_DENIED -8
#define TRUE 1
#define FALSE 0
#define InterlockedIncrement(x) (++*(x))
#define RtlZeroMemory(o, n) memset(o, 0, n)
#define DCN(ID) BC250_PHX_DCN314_##ID
#define VALUE(ID) registers[DCN(ID)]
#define PWM_CNTL DCN(PWRSEQ0_BL_PWM_CNTL)
#define PWM_CNTL2 DCN(PWRSEQ0_BL_PWM_CNTL2)
#define PWM_PERIOD DCN(PWRSEQ0_BL_PWM_PERIOD_CNTL)
#define PWM_GROUP DCN(PWRSEQ0_BL_PWM_GRP1_REG_LOCK)
#define SURFACE DCN(HUBPREQ0_SURFACE_CONTROL)
#define OTG_MASTER DCN(OTG0_MASTER_UPDATE_LOCK)
#define PITCH_REG DCN(HUBPREQ0_SURFACE_PITCH)
#define OTG_LOCK DCN(OTG_MASTER_LOCK_MASK)
#define PWM_LOCK DCN(BL_PWM_GRP1_REG_LOCK_MASK)
#define PWM_PENDING DCN(BL_PWM_GRP1_REG_UPDATE_PENDING)
typedef int32_t NTSTATUS;
/* The scan formats use %u and %X. Match their argument type and the width of a register. */
typedef unsigned int ULONG;
_Static_assert(UINT_MAX == UINT32_MAX, "scan words need a 32-bit unsigned int");
typedef unsigned long long ULONGLONG;
typedef unsigned char BOOLEAN, UCHAR;
typedef struct {
    unsigned DcnLockTimeouts;
    BOOLEAN DcnWriteEnabled;
} BC250_DEVICE;
typedef struct {
    unsigned stub;
} PHOENIX_KMD_STATE;
typedef struct {
    BOOLEAN BacklightSupported, HwAccessLost, BacklightModified, BacklightRestorePending;
    UCHAR CurrentBrightness, SavedBrightness;
    BOOLEAN Initialized, Admitted, Unwound, MonitorPoweredOff, BacklightReadbackStale;
    unsigned BacklightLock;
    ULONG GopBlPwmPeriodCntl, GopBlPwmCntl2, GopBlPwmCntl;
    ULONG DmuSeg2Dw;
} PHOENIX_DCN314_STATE;
static PHOENIX_DCN314_STATE display;
static PHOENIX_KMD_STATE testKmd;
static BC250_DEVICE dev;
/* DMU segment 1 and 2 offsets here are dword indices below 0x3000. */
#define NREG 0x3000u
static ULONG registers[NREG], reads[NREG], attempts[NREG], first[NREG], last[NREG];
static ULONG readCount, lastRead;
/* Faults apply to one numbered access. A dropped write reports success,
 * but the next read returns the old value. */
static ULONG failRead, failWrite, readNumber, writeNumber, dropWrite, nthDrop, corruptRead, nthCorrupt,
    corruptMask;
static unsigned writes, stalls, unlockedPwm, unlockedOtg, lockPending, priorPending, stuckOtg, freezeFrame,
    logs;

/* A count alone would miss a read from the wrong segment or a repeated register.
 * Check the two timing pairs in order and the registers between them as a set. */
#define SCAN_REG(Segment, Id, Sample) {Segment, DCN(Id), #Id, Sample}
static const struct {
    unsigned segment;
    ULONG offset;
    const char *name;
    ULONG sample;
} scanRegs[] = {
    SCAN_REG(2, OTG0_H_TOTAL, 0x80000000u | 1819u),
    SCAN_REG(2, OTG0_V_TOTAL, 0x40000000u | 2689u),
    SCAN_REG(2, HUBP0_DCHUBP_CNTL, 0x00000400u),
    SCAN_REG(2, HUBPREQ0_BLANK_OFFSET_0, 0x0123ABCDu),
    SCAN_REG(2, HUBPREQ0_BLANK_OFFSET_1, 0xCDEF4567u),
    SCAN_REG(2, HUBPREQ0_DCN_GLOBAL_TTU_CNTL, 0x11112222u),
    SCAN_REG(2, DCHUBBUB_GLOBAL_TIMER_CNTL, 0x33334444u),
    SCAN_REG(2, DCHUBBUB_ARB_DRAM_STATE_CNTL, 0x55556666u),
    SCAN_REG(2, DCHUBBUB_ARB_HOSTVM_CNTL, 0x77778888u),
    SCAN_REG(2, DCHUBBUB_CTRL_STATUS, 0x9999AAAAu),
    SCAN_REG(2, DCFCLK_CNTL, 0xBBBBCCCCu),
    SCAN_REG(2, DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_A, 0xA00000A1u),
    SCAN_REG(2, DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_B, 0xB00000B2u),
    SCAN_REG(2, DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_C, 0xC00000C3u),
    SCAN_REG(2, DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_D, 0xD00000D4u),
    SCAN_REG(2, DCHUBBUB_DET0_CTRL, 0xD3000000u),
    SCAN_REG(2, DCHUBBUB_DET1_CTRL, 0xD3000001u),
    SCAN_REG(2, DCHUBBUB_DET2_CTRL, 0xD3000002u),
    SCAN_REG(2, DCHUBBUB_DET3_CTRL, 0xD3000003u),
    SCAN_REG(2, DCHUBBUB_COMPBUF_CTRL, 0xCAFEBABEu),
    SCAN_REG(1, DENTIST_DISPCLK_CNTL, 0x0A0B0C0Du),
    SCAN_REG(1, DP_DTO0_PHASE, 0x10203040u),
    SCAN_REG(1, DP_DTO0_MODULO, 0x50607080u),
    SCAN_REG(1, DCCG_GATE_DISABLE_CNTL, 0x1234ABCDu),
    SCAN_REG(1, DCCG_GATE_DISABLE_CNTL2, 0xFEDCBA98u)
};
#undef SCAN_REG
_Static_assert(sizeof(scanRegs) / sizeof(scanRegs[0]) == 25u, "full scan register count");
static struct {
    const char *phase, *failedReg;
    unsigned irql, limit, count, errorAt, onesAt, changeAt, invalid;
    unsigned seen[sizeof(scanRegs) / sizeof(scanRegs[0])];
    char lines[5][160]; /* BC250_LOG_TEXT includes the terminator. */
} scanMock;

static void GuardLog(const char *format, ...)
{
    int length;
    va_list args;
    ++logs;
    if (!scanMock.phase) return;
    if (logs > sizeof(scanMock.lines) / sizeof(scanMock.lines[0])) {
        ++scanMock.invalid;
        return;
    }
    va_start(args, format);
    length = vsnprintf(scanMock.lines[logs - 1u], sizeof(scanMock.lines[0]), format, args);
    va_end(args);
    if (length < 0 || (size_t)length >= sizeof(scanMock.lines[0])) {
        scanMock.lines[logs - 1u][0] = '\0';
        ++scanMock.invalid;
    }
}

static NTSTATUS scan_read(unsigned segment, ULONG offset, ULONG *out)
{
    unsigned i, pos = scanMock.count++, unique = scanMock.limit - 2u;
    *out = 0u;
    for (i = 0; i < unique; ++i) {
        if (segment == scanRegs[i].segment && offset == scanRegs[i].offset) break;
    }
    if (logs || i == unique || pos >= scanMock.limit || (pos < 2u && i != pos) ||
        (pos >= unique && i != pos - unique) || (pos < unique && scanMock.seen[i])) {
        ++scanMock.invalid;
        return FAULT;
    }
    scanMock.seen[i] = 1u;
    if (scanMock.count == scanMock.errorAt || scanMock.count == scanMock.onesAt)
        scanMock.failedReg = scanRegs[i].name;
    if (scanMock.count == scanMock.errorAt) return FAULT;
    *out = scanMock.count == scanMock.onesAt ? 0xffffffffu : registers[offset];
    if (scanMock.count == scanMock.changeAt) *out ^= 1u;
    return STATUS_SUCCESS;
}

static NTSTATUS PhxDcnReadSeg1(const PHOENIX_KMD_STATE *state, const PHOENIX_DCN314_STATE *dcn,
                               ULONG offset, ULONG *out)
{
    if (!scanMock.phase || state != &testKmd || dcn != &display || offset >= NREG || !out) abort();
    return scan_read(1u, offset, out);
}

static void KeStallExecutionProcessor(ULONG usec)
{
    if (scanMock.phase) ++scanMock.invalid;
    stalls += usec;
    if (stalls > 500000u) {
        abort();
    }
}

static NTSTATUS PhxDcnReadSeg2(const PHOENIX_KMD_STATE *state, const PHOENIX_DCN314_STATE *dcn, ULONG offset,
                               ULONG *out)
{
    if (state != &testKmd || dcn != &display || offset >= NREG || !out) {
        abort();
    }
    if (scanMock.phase) return scan_read(2u, offset, out);
    ++readCount;
    lastRead = offset;
    ++reads[offset];
    if (offset == failRead && readNumber == reads[offset]) {
        return FAULT;
    }
    if (offset == DCN(OTG0_STATUS_FRAME_COUNT) && !freezeFrame) {
        ++registers[offset];
    }
    *out = registers[offset];
    if (offset == OTG_MASTER && (*out & OTG_LOCK) && !stuckOtg) {
        *out |= DCN(OTG_MASTER_LOCK_STATUS_MASK);
    }
    if (offset == PWM_GROUP && attempts[PWM_GROUP] == 0u && priorPending) {
        *out |= PWM_PENDING;
        --priorPending;
    }
    if (offset == PWM_GROUP && attempts[PWM_GROUP] >= 2u && lockPending) {
        *out |= PWM_PENDING;
        --lockPending;
    }
    if (offset == corruptRead && nthCorrupt == reads[offset]) {
        *out ^= corruptMask;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS PhxDcnReadSeg2U32(const PHOENIX_KMD_STATE *state, const PHOENIX_DCN314_STATE *dcn,
                                  ULONG offset, uint32_t *out)
{
    ULONG value = 0u;
    NTSTATUS status = PhxDcnReadSeg2(state, dcn, offset, &value);
    if (NT_SUCCESS(status)) {
        *out = (uint32_t)value;
    }
    return status;
}

static NTSTATUS PhxDcnWriteSeg2(const PHOENIX_KMD_STATE *state, const PHOENIX_DCN314_STATE *dcn, ULONG offset,
                                ULONG value)
{
    if (state != &testKmd || dcn != &display || offset >= NREG) {
        abort();
    }
    if (++attempts[offset] == 1u) {
        first[offset] = writes + 1u;
    }
    last[offset] = ++writes;
    if (offset == failWrite && writeNumber == attempts[offset]) {
        return FAULT;
    }
    if (offset == dropWrite && nthDrop == attempts[offset]) {
        return STATUS_SUCCESS;
    }
    if ((offset == PWM_CNTL || offset == PWM_CNTL2 || offset == PWM_PERIOD) &&
        !(registers[PWM_GROUP] & PWM_LOCK)) {
        ++unlockedPwm;
    }
    if ((offset == SURFACE || offset == PITCH_REG || offset == DCN(DSCL0_SCL_MODE) ||
         offset == DCN(HUBPREQ0_PRI_ADDR)) &&
        !(registers[OTG_MASTER] & OTG_LOCK)) {
        ++unlockedOtg;
    }
    if (offset == DCN(HUBP0_DCHUBP_CNTL)) {
        value &= ~DCN(DCHUBP_CNTL_UNDERFLOW_CLEAR_MASK);
    }
    if (offset == DCN(ODM0_OPTC_INPUT_GLOBAL_CONTROL)) {
        value &= ~DCN(OPTC_UNDERFLOW_CLEAR);
    }
    registers[offset] = value;
    return STATUS_SUCCESS;
}

/* Only model the context and serialization contract for the two callbacks. */
typedef void *PVOID;
typedef UCHAR *PUCHAR;

static NTSTATUS PhxDcnValidateBrightnessContext(PVOID context, BC250_DEVICE **device,
                                                PHOENIX_KMD_STATE **state, PHOENIX_DCN314_STATE **dcn)
{
    if (context != &dev) {
        return STATUS_INVALID_PARAMETER;
    }
    *device = &dev;
    *state = &testKmd;
    *dcn = &display;
    return STATUS_SUCCESS;
}

static void ExAcquireFastMutex(unsigned *lock)
{
    if ((*lock)++ != 0u) {
        abort();
    }
}

static void ExReleaseFastMutex(unsigned *lock)
{
    if ((*lock)-- != 1u) {
        abort();
    }
}

#define APC_LEVEL 1
#define PASSIVE_LEVEL 0
#define KeGetCurrentIrql() scanMock.irql

/* Production pipe and OTG readers use a nonzero segment base. Mirror the
 * sole simulated DMU segment after the first NREG words of the mock BAR. */
static ULONG PhxDcnBar5Dwords(const PHOENIX_KMD_STATE *state)
{
    if (state != &testKmd) abort();
    return 2u * NREG;
}

static NTSTATUS PhxDcnReadRaw32(const PHOENIX_KMD_STATE *state, const PHOENIX_DCN314_STATE *dcn,
                               ULONG offset, ULONG *out)
{
    if (offset < NREG || offset >= 2u * NREG) abort();
    return PhxDcnReadSeg2(state, dcn, offset - NREG, out);
}

#include "phoenix_dcn314_handover_actual.inc"

static PHX_DCN_HOTSWAP_SNAPSHOT snap;
static DCN(BYPASS_PLAN) plan;
static DCN(RQ_DLG_TTU_REGS) req;
static unsigned tests, failed;

static void check(int ok, const char *name)
{
    ++tests;
    if (!ok) {
        printf("FAIL handover: %s\n", name);
        ++failed;
    }
}
/* Both stock handovers had 0x808 in control and a nonzero meta address.
 * Add unrelated high bits to make a whole-register clear fail the test. */
static void reset(void)
{
    memset(&scanMock, 0, sizeof(scanMock));
    memset(registers, 0, sizeof(registers));
    memset(reads, 0, sizeof(reads));
    memset(attempts, 0, sizeof(attempts));
    memset(first, 0, sizeof(first));
    memset(last, 0, sizeof(last));
    memset(&dev, 0, sizeof(dev));
    memset(&display, 0, sizeof(display));
    display.DmuSeg2Dw = NREG;
    readCount = lastRead = 0u;
    memset(&plan, 0, sizeof(plan));
    memset(&req, 0, sizeof(req));
    memset(&snap, 0, sizeof(snap));
    failRead = failWrite = dropWrite = corruptRead = NREG;
    readNumber = writeNumber = nthDrop = nthCorrupt = 1;
    writes = stalls = unlockedPwm = unlockedOtg = lockPending = stuckOtg = freezeFrame = logs = 0u;
    corruptMask = 0u;
    registers[SURFACE] = 0xa0000808u;
    registers[PITCH_REG] = 0x100004bfu;
    VALUE(HUBPREQ0_META_ADDR) = 0x8076d000u;
    VALUE(HUBPREQ0_META_ADDR_HI) = 0xfeu;
    VALUE(DSCL0_SCL_MODE) = 1u;
    VALUE(HUBP0_PRI_VIEWPORT_DIMENSION) = (1920u << 16) | 1200u;
    VALUE(OTG0_GLOBAL_CONTROL0) = DCN(OTG_LOCK_DB_EN_MASK) | 2u;
    VALUE(OTG0_GLOBAL_CONTROL1) = 3u;
    VALUE(OTG0_GLOBAL_CONTROL2) = DCN(OTG_GLOBAL_UPDATE_LOCK_EN_MASK);
    priorPending = 0u;
    display.Admitted = dev.DcnWriteEnabled = TRUE;
    display.BacklightSupported = TRUE;
    registers[PWM_CNTL] = display.GopBlPwmCntl = 0x80007896u;
    registers[PWM_PERIOD] = display.GopBlPwmPeriodCntl = 0x000c0fa0u;
    registers[PWM_CNTL2] = display.GopBlPwmCntl2 = 0u;
    display.CurrentBrightness = display.SavedBrightness = 48u;
    plan.Needed = 1u;
    plan.SurfacePitchVal = 1599u;
    plan.ViewportDimReg = (2560u << 16) | 1600u;
}

static void prepare_scan(const char *phase, BOOLEAN timing)
{
    size_t i;
    reset();
    display.Initialized = TRUE;
    scanMock.phase = phase;
    scanMock.limit = timing ? 9u : 27u;
    for (i = 0; i < sizeof(scanRegs) / sizeof(scanRegs[0]); ++i)
        registers[scanRegs[i].offset] = scanRegs[i].sample;
    if (timing) VALUE(OTG0_V_TOTAL) = 0x40000000u | 6455u;
}

/* Compare every byte, including the phase, field order, padding and letter case.
 * Keep the expected data independent of the production format strings. */
static void check_scan_line(unsigned index, const char *body)
{
    char expected[sizeof(scanMock.lines[0])];
    int length = snprintf(expected, sizeof(expected), "phx-dcn314: scan %s %s", scanMock.phase, body);
    int match;
    if (length < 0 || (size_t)length >= sizeof(expected) ||
        index >= sizeof(scanMock.lines) / sizeof(scanMock.lines[0])) {
        check(0, "valid scan line expectation");
        return;
    }
    match = index < logs && strcmp(scanMock.lines[index], expected) == 0;
    if (!match) printf("scan line %u: expected [%s], got [%s]\n", index, expected, scanMock.lines[index]);
    check(match, "complete scan line");
}

static void check_scan(BOOLEAN timing, unsigned expected, const char *name)
{
    unsigned v = timing ? 6456u : 2690u;
    int skipped = scanMock.errorAt || scanMock.onesAt || scanMock.changeAt;
    PhxDcnLogScanState(&testKmd, &display, scanMock.phase, 1820u, v, timing);
    check(scanMock.count == expected && !scanMock.invalid && !writes && !stalls &&
              logs == (skipped || timing ? 1u : 5u), name);

    if (skipped) {
        char body[sizeof(scanMock.lines[0])];
        int length;
        if (scanMock.changeAt) {
            /* The fault toggles bit zero of one odd, zero-based total. */
            int hChanged = scanMock.changeAt == 1u || scanMock.changeAt == scanMock.limit - 1u;
            unsigned hBad = hChanged ? 1819u : 1820u;
            unsigned vBad = hChanged ? v : v - 1u;
            if (scanMock.changeAt <= 2u)
                length = snprintf(body, sizeof(body), "skip total=%ux%u expected=1820x%u", hBad, vBad, v);
            else
                length = snprintf(body, sizeof(body), "skip total=1820x%u end=%ux%u", v, hBad, vBad);
        } else {
            length = snprintf(body, sizeof(body), "skip %s status=0x%08X ones=%u",
                              scanMock.failedReg ? scanMock.failedReg : "(no fault)",
                              scanMock.errorAt ? (ULONG)FAULT : 0u, scanMock.onesAt ? 1u : 0u);
        }
        if (length < 0 || (size_t)length >= sizeof(body)) {
            check(0, "expected skip text fits");
            return;
        }
        check_scan_line(0u, body);
        return;
    }

    check_scan_line(0u, timing
        ? "timing total=1820x6456 hubp=00000400 blank=0123ABCD/CDEF4567 ttu=11112222 timer=33334444"
        : "timing total=1820x2690 hubp=00000400 blank=0123ABCD/CDEF4567 ttu=11112222 timer=33334444");
    if (timing) return;
    check_scan_line(1u, "hub dram=55556666 hostvm=77778888 ctrl=9999AAAA dcf=BBBBCCCC");
    check_scan_line(2u, "wm abcd=A00000A1/B00000B2/C00000C3/D00000D4");
    check_scan_line(3u, "buf det=D3000000/D3000001/D3000002/D3000003 comp=CAFEBABE");
    check_scan_line(4u, "clk dentist=0A0B0C0D dto=10203040/50607080 gates=1234ABCD/FEDCBA98");
}

static void scan_state(void)
{
    unsigned i;
    BOOLEAN timing;
    prepare_scan("start", FALSE);
    check_scan(FALSE, 27u, "full scan at start");
    prepare_scan("start", FALSE);
    for (i = 2u; i < sizeof(scanRegs) / sizeof(scanRegs[0]); ++i)
        registers[scanRegs[i].offset] = 0u;
    PhxDcnLogScanState(&testKmd, &display, "start", 1820u, 2690u, FALSE);
    check(scanMock.count == 27u && !scanMock.invalid && !writes && !stalls && logs == 5u,
          "zero data are valid register values");
    check_scan_line(0u, "timing total=1820x2690 hubp=00000000 blank=00000000/00000000 ttu=00000000 timer=00000000");
    check_scan_line(2u, "wm abcd=00000000/00000000/00000000/00000000");
    for (timing = FALSE; timing <= TRUE; ++timing) {
        const char *phase = timing ? "mode" : "stop";
        const unsigned limit = timing ? 9u : 27u;
        prepare_scan(phase, timing);
        check_scan(timing, limit, "scan groups and read set");
        for (i = 1u; i <= limit; ++i) {
            prepare_scan(phase, timing);
            scanMock.errorAt = i;
            check_scan(timing, i, "end scan at first read error");
            prepare_scan(phase, timing);
            scanMock.onesAt = i;
            check_scan(timing, i, "reject all ones before decoding");
            if (i <= 2u || i > limit - 2u) {
                prepare_scan(phase, timing);
                scanMock.changeAt = i;
                check_scan(timing, i <= 2u ? 2u : limit, "reject wrong or changed totals");
            }
        }
    }

    prepare_scan("start", FALSE);
    PhxDcnLogScanState(NULL, &display, "start", 1820u, 2690u, FALSE);
    PhxDcnLogScanState(&testKmd, NULL, "start", 1820u, 2690u, FALSE);
    PhxDcnLogScanState(&testKmd, &display, "start", 0u, 2690u, FALSE);
    PhxDcnLogScanState(&testKmd, &display, "start", 1820u, 0u, FALSE);
    scanMock.irql = APC_LEVEL;
    PhxDcnLogScanState(&testKmd, &display, "start", 1820u, 2690u, FALSE);
    scanMock.irql = PASSIVE_LEVEL;
    {
        BOOLEAN *flags[] = {&display.Initialized, &display.Admitted, &display.HwAccessLost,
                            &display.Unwound, &display.MonitorPoweredOff};
        for (i = 0; i < sizeof(flags) / sizeof(flags[0]); ++i) {
            BOOLEAN saved = *flags[i];
            *flags[i] = (BOOLEAN)!saved;
            PhxDcnLogScanState(&testKmd, &display, "start", 1820u, 2690u, FALSE);
            *flags[i] = saved;
        }
    }
    check(!scanMock.count && !writes && !stalls && logs == 0u && !scanMock.invalid,
          "invalid scan context cannot access or report registers");
}

static NTSTATUS run_reset(BOOLEAN *modified)
{
    return PhxDcnResetScalerToNativeBypass(&dev, &testKmd, &display, &plan, &req, &snap, modified);
}
static NTSTATUS take(void)
{
    return PhxDcnCaptureHotswapSnapshot(&testKmd, &display, registers[SURFACE], &snap);
}
static NTSTATUS rollback(void)
{
    return PhxDcnRollbackHotswapSnapshot(&dev, &testKmd, &display, &snap);
}
static void capture(void)
{
    reset();
    if (take() != STATUS_SUCCESS) {
        abort();
    }
}
static NTSTATUS level(UCHAR v)
{
    return PhxDcnSetBacklightLevelHw(&testKmd, &display, v, TRUE);
}

static void panel(void)
{
    NTSTATUS status;

    reset();
    check(level(72) == 0 && display.CurrentBrightness == 72 && display.SavedBrightness == 72 &&
              display.BacklightModified && !unlockedPwm && !(registers[PWM_GROUP] & PWM_LOCK),
          "set full transaction");

    reset();
    check(level(0) == 0 && display.CurrentBrightness == 0 && (registers[PWM_CNTL] & 0xffffu) == 0,
          "keep deliberate zero");

    reset();
    check(PhxDcnSetBacklightLevelHw(&testKmd, &display, 0, FALSE) == 0 && display.SavedBrightness == 48 &&
              display.CurrentBrightness == 48 && display.BacklightModified,
          "standby keeps logical brightness");
    check(PhxDcnSetBacklightLevelHw(&testKmd, &display, display.SavedBrightness, FALSE) == 0 &&
              (registers[PWM_CNTL] & 0xffffu) != 0,
          "resume with saved brightness");

    reset();
    check(level(101) == STATUS_INVALID_PARAMETER && !writes, "reject 101 percent");

    reset();
    display.HwAccessLost = TRUE;
    check(level(10) == STATUS_DEVICE_NOT_READY && !writes, "no access");

    reset();
    registers[PWM_GROUP] = PWM_LOCK;
    check(level(70) == STATUS_DEVICE_BUSY && !writes, "do not steal PWM lock");

    reset();
    registers[PWM_GROUP] = PWM_PENDING;
    check(!NT_SUCCESS(level(70)) && !writes, "do not write on top of pending update");

    reset();
    dropWrite = PWM_GROUP;
    nthDrop = 2u;
    check(level(70) == STATUS_DEVICE_BUSY && display.SavedBrightness == 48 && display.BacklightModified,
          "dropped unlock does not commit brightness");

    reset();
    failRead = PWM_GROUP;
    check(level(70) == FAULT && !writes, "lock read fault");

    reset();
    failWrite = PWM_GROUP;
    check(level(70) == FAULT && attempts[PWM_CNTL] == 0u, "lock write fault");

    reset();
    failWrite = PWM_CNTL;
    check(level(70) == FAULT && !(registers[PWM_GROUP] & PWM_LOCK) && display.SavedBrightness == 48,
          "write fault unlock");

    reset();
    failWrite = PWM_GROUP;
    writeNumber = 2u;
    check(level(70) == FAULT && display.BacklightModified && display.SavedBrightness == 48,
          "unlock fault preserves cache and tracks a write");

    reset();
    failRead = PWM_GROUP;
    readNumber = 2u;
    check(level(70) == FAULT && display.SavedBrightness == 48 && !attempts[PWM_CNTL] &&
              !(registers[PWM_GROUP] & PWM_LOCK),
          "read after lock fails");

    reset();
    failRead = PWM_GROUP;
    readNumber = 3u;
    check(level(70) == FAULT && display.SavedBrightness == 48 && display.BacklightModified &&
              !(registers[PWM_GROUP] & PWM_LOCK),
          "pending read fails");

    reset();
    lockPending = 3u;
    check(level(70) == 0 && stalls == 3u * PHX_DCN_POLL_STEP_US, "short pending");

    reset();
    lockPending = 2000u;
    check(level(70) == STATUS_IO_TIMEOUT && stalls == PHX_DCN_BL_LOCK_POLL_MAX_US &&
              display.SavedBrightness == 48 && display.BacklightModified,
          "stuck pending");

    reset();
    corruptRead = PWM_CNTL;
    nthCorrupt = 2u;
    corruptMask = DCN(BL_PWM_EN_MASK);
    check(level(70) == STATUS_DEVICE_DATA_ERROR && display.SavedBrightness == 48, "lost PWM enable");

    reset();
    corruptRead = PWM_CNTL;
    nthCorrupt = 2u;
    corruptMask = DCN(BL_PWM_FRACTIONAL_EN_MASK);
    check(level(70) == STATUS_DEVICE_DATA_ERROR && display.SavedBrightness == 48, "changed fractional mode");

    reset();
    dropWrite = PWM_CNTL;
    check(level(70) == STATUS_DEVICE_DATA_ERROR && display.SavedBrightness == 48, "lost duty");

    reset();
    failRead = PWM_CNTL;
    readNumber = 2u;
    check(level(70) == FAULT && display.BacklightModified && display.SavedBrightness == 48,
          "duty read fault");

    reset();
    registers[PWM_PERIOD] = 0;
    display.GopBlPwmPeriodCntl = 0;
    check(level(70) == STATUS_DEVICE_NOT_READY && !writes, "no saved period");

    reset();
    registers[PWM_PERIOD] = 0;
    registers[PWM_CNTL] = 0;
    registers[PWM_CNTL2] = 0x10u;
    status = level(70);
    check(status == 0 && !unlockedPwm && registers[PWM_PERIOD] == display.GopBlPwmPeriodCntl &&
              registers[PWM_CNTL2] == display.GopBlPwmCntl2 && (registers[PWM_CNTL] & DCN(BL_PWM_EN_MASK)),
          "restore after power loss in one lock");

    reset();
    registers[PWM_PERIOD] = 0;
    failWrite = PWM_PERIOD;
    check(level(70) == FAULT && attempts[PWM_CNTL] == 0 && !(registers[PWM_GROUP] & PWM_LOCK),
          "failed period stops duty and unlocks");

    reset();
    registers[PWM_PERIOD] = 0;
    dropWrite = PWM_PERIOD;
    check(level(70) == STATUS_DEVICE_DATA_ERROR && display.SavedBrightness == 48, "verify restored period");

    reset();
    registers[PWM_PERIOD] = 0;
    registers[PWM_CNTL2] = 0x10u;
    failWrite = PWM_CNTL2;
    check(level(70) == FAULT && attempts[PWM_CNTL] == 0 && !(registers[PWM_GROUP] & PWM_LOCK),
          "failed auxiliary restore unlocks");
    failWrite = NREG;
    check(level(70) == 0 && registers[PWM_CNTL2] == display.GopBlPwmCntl2,
          "retry restores missed auxiliary value");

    reset();
    registers[PWM_PERIOD] = 0;
    dropWrite = PWM_GROUP;
    check(!NT_SUCCESS(level(70)) && !unlockedPwm && display.SavedBrightness == 48,
          "dropped lock cannot leak an unguarded write");

    reset();
    registers[PWM_PERIOD] = 0;
    registers[PWM_CNTL2] = 0x10u;
    dropWrite = PWM_CNTL2;
    check(!NT_SUCCESS(level(70)) && display.SavedBrightness == 48,
          "missing auxiliary restoration is detected");
    check(level(70) == 0 && registers[PWM_CNTL2] == display.GopBlPwmCntl2,
          "retry detects valid period with stale auxiliary value");

    reset();
    registers[PWM_PERIOD] = 0;
    failRead = PWM_CNTL2;
    check(level(70) == FAULT && display.SavedBrightness == 48 && display.BacklightModified &&
              !(registers[PWM_GROUP] & PWM_LOCK),
          "missing auxiliary readback");

    reset();
    registers[PWM_PERIOD] = 0;
    corruptRead = PWM_CNTL2;
    corruptMask = 0x20000000u;
    check(level(70) == 0 && display.SavedBrightness == 70, "ignore reserved auxiliary bits");

    reset();
    registers[PWM_PERIOD] = 0;
    corruptRead = PWM_PERIOD;
    nthCorrupt = 2u;
    corruptMask = DCN(BL_PWM_PERIOD_BITCNT_MASK);
    check(level(70) == STATUS_DEVICE_DATA_ERROR && display.SavedBrightness == 48,
          "verify restored bit count");

    reset();
    registers[PWM_CNTL2] = 0x20u;
    check(level(70) == 0 && !attempts[PWM_CNTL2] && !attempts[PWM_PERIOD],
          "normal update does not touch the period or CNTL2");

    reset();
    registers[PWM_CNTL] = 0;
    check(level(48) == 0 && (registers[PWM_CNTL] & DCN(BL_PWM_EN_MASK)) && !attempts[PWM_CNTL2] &&
              !attempts[PWM_PERIOD],
          "recover disabled PWM from saved control");

    reset();
    failRead = PWM_PERIOD;
    check(level(70) == FAULT && !writes, "lost period read");

    reset();
    failRead = PWM_CNTL;
    check(level(70) == FAULT && !writes, "lost current duty read");

    reset();
    registers[PWM_PERIOD] = 0;
    failRead = PWM_CNTL;
    check(level(70) == FAULT && !writes, "no partial restore before current duty read");

    reset();
    PhxDcnLogPanelState(&testKmd, &display);
    check(logs == 1u && !writes && reads[DCN(PWRSEQ0_PANEL_PWRSEQ_CNTL)] &&
              reads[DCN(PWRSEQ0_PANEL_PWRSEQ_STATE)],
          "panel telemetry read-only");

    reset();
    failRead = DCN(PWRSEQ0_PANEL_PWRSEQ_CNTL);
    PhxDcnLogPanelState(&testKmd, &display);
    check(logs == 1u && !writes && !reads[DCN(PWRSEQ0_PANEL_PWRSEQ_STATE)],
          "panel telemetry stops at read failure");
}

static void resume(void)
{
    UCHAR value = 0;
    reset();
    priorPending = 3u;
    check(level(48) == 0 && stalls == 3u * PHX_DCN_POLL_STEP_US && !unlockedPwm,
          "pending standby update completes before resume");
    reset();
    priorPending = 3u;
    lockPending = 2000u;
    check(level(48) == STATUS_IO_TIMEOUT && stalls == PHX_DCN_BL_LOCK_POLL_MAX_US,
          "one timeout budget for a previous update and the new one");

    reset();
    check(PhxDcnMonitorBacklight(&dev, &testKmd, &display, TRUE) == 48 &&
              display.MonitorPoweredOff && !(registers[PWM_CNTL] & DCN(BL_ACTIVE_INT_FRAC_CNT_MASK)),
          "blank before resume");
    check(PhxDcnBrightnessSet(&dev, 63) == 0 && attempts[PWM_CNTL] == 1u &&
              PhxDcnBrightnessGet(&dev, &value) == 0 && value == 63,
          "save new level while off");
    failRead = PWM_PERIOD;
    readNumber = reads[PWM_PERIOD] + 1u;
    check(PhxDcnMonitorBacklight(&dev, &testKmd, &display, FALSE) == 63 &&
              display.BacklightReadbackStale && !display.MonitorPoweredOff,
          "resume read fails");
    check(PhxDcnBrightnessGet(&dev, &value) == 0 && value == 63 && display.SavedBrightness == 63,
          "a failed resume cannot replace the saved level with the blank duty");
    check(PhxDcnMonitorBacklight(&dev, &testKmd, &display, FALSE) == 63 &&
              (registers[PWM_CNTL] & DCN(BL_ACTIVE_INT_FRAC_CNT_MASK)) != 0,
          "resume retries the saved level");
    registers[PWM_CNTL] = display.GopBlPwmCntl;
    check(PhxDcnBrightnessGet(&dev, &value) == 0 && value == 48 && !display.BacklightLock,
          "successful resume enables hardware readings again");

    reset();
    check(level(72) == 0 && display.BacklightModified, "duty differs before stop");
    failWrite = PWM_CNTL;
    writeNumber = attempts[PWM_CNTL] + 1u;
    PhxDcnRestoreGopBacklight(&testKmd, &display, FALSE);
    check(display.BacklightModified && !display.BacklightLock, "failed stop keeps the restore request");
    PhxDcnRestoreGopBacklight(&testKmd, &display, TRUE);
    check(!display.BacklightModified && registers[PWM_CNTL] == display.GopBlPwmCntl &&
              display.CurrentBrightness == 48, "serialized stop restores GOP brightness");
}

static void handover(void)
{
    BOOLEAN modified = FALSE;
    NTSTATUS status;

    DCN(PREFLIGHT_PIPE) plane = {0};

    reset();
    check(PhxDcnCaptureHotswapSnapshot(&testKmd, &display, 0u, &snap) == STATUS_DEVICE_DATA_ERROR &&
              !writes, "surface changed between admission and snapshot");
    reset();
    failRead = SURFACE;
    check(take() == FAULT && !writes, "critical snapshot read fails before mutation");

    capture();
    status = run_reset(&modified);
    check(status == 0 && modified && !unlockedOtg && registers[OTG_MASTER] == 0, "scaled reset transaction");
    check(registers[SURFACE] == 0xa0000000u && first[SURFACE] > first[OTG_MASTER] &&
              first[SURFACE] < first[DCN(DSCL0_SCL_MODE)] && first[SURFACE] < first[PITCH_REG] &&
              first[PITCH_REG] < last[OTG_MASTER],
          "clear stale selectors before geometry");
    check(!attempts[DCN(HUBPREQ0_META_ADDR)] && !attempts[DCN(HUBPREQ0_META_ADDR_HI)] &&
              !attempts[DCN(HUBPREQ0_PRI_ADDR)] && !attempts[DCN(HUBPREQ0_PRI_ADDR_HI)],
          "no address changes in scaled handover");
    check((registers[PITCH_REG] & DCN(SURFACE_PITCH_MASK)) == 1599u && VALUE(DSCL0_SCL_MODE) == 0 &&
              VALUE(HUBP0_PRI_VIEWPORT_DIMENSION) == plan.ViewportDimReg,
          "new geometry");
    check(PhxDcnReadNativePlane(&testKmd, &display, snap.SurfaceControl, &plane) == 0 &&
              plane.SurfaceControl == registers[SURFACE] && plane.SurfacePitch == registers[PITCH_REG],
          "post-latch plane readback");
    status = rollback();
    check(status == 0 && !unlockedOtg && !registers[OTG_MASTER] && registers[SURFACE] == 0xa0000808u &&
              attempts[SURFACE] == 2u && registers[PITCH_REG] == 0x100004bfu && VALUE(DSCL0_SCL_MODE) == 1 &&
              VALUE(HUBP0_PRI_VIEWPORT_DIMENSION) == ((1920u << 16) | 1200u) &&
              VALUE(OTG0_GLOBAL_CONTROL0) == (DCN(OTG_LOCK_DB_EN_MASK) | 2u) &&
              VALUE(OTG0_GLOBAL_CONTROL1) == 3u &&
              VALUE(OTG0_GLOBAL_CONTROL2) == DCN(OTG_GLOBAL_UPDATE_LOCK_EN_MASK),
          "exact rollback of surface and geometry");

    reset();
    registers[SURFACE] = 0;
    if (take()) {
        abort();
    }
    check(run_reset(&modified) == 0 && !attempts[SURFACE] && rollback() == 0 && !attempts[SURFACE],
          "clean surface needs no writes");

    capture();
    dropWrite = SURFACE;
    check(run_reset(&modified) == 0 &&
              PhxDcnReadNativePlane(&testKmd, &display, snap.SurfaceControl, &plane) == STATUS_DEVICE_DATA_ERROR,
          "post-latch readback detects dropped selector write");
    check(rollback() == 0 && registers[SURFACE] == snap.SurfaceControl, "recover from dropped selector write");

    capture();
    registers[SURFACE] |= DCN(SURFACE_CONTROL_PRIMARY_DCC_EN);
    check(run_reset(&modified) == STATUS_DEVICE_DATA_ERROR && !attempts[SURFACE] && !attempts[PITCH_REG] &&
              !registers[OTG_MASTER],
          "changed control after snapshot");
    check(rollback() == 0 && !attempts[SURFACE], "do not roll back a control the driver did not touch");

    capture();
    failRead = SURFACE;
    readNumber = 2;
    check(run_reset(&modified) == FAULT && !attempts[SURFACE] && !attempts[PITCH_REG] &&
              !registers[OTG_MASTER],
          "control reread failed");

    capture();
    failWrite = SURFACE;
    check(run_reset(&modified) == FAULT && !attempts[PITCH_REG] && !registers[OTG_MASTER],
          "control write failed");

    capture();
    failWrite = PITCH_REG;
    check(run_reset(&modified) == FAULT && modified && !registers[OTG_MASTER] &&
              registers[SURFACE] == 0xa0000000u,
          "failure after new control");
    check(rollback() == 0 && registers[SURFACE] == 0xa0000808u && !registers[OTG_MASTER],
          "later error rolls back new control");

    capture();
    failWrite = OTG_MASTER;
    writeNumber = 2;
    check(run_reset(&modified) == FAULT && reads[DCN(DSCL0_DSCL_UPDATE)] == 0, "reset unlock fault not lost");

    capture();
    if (run_reset(&modified)) {
        abort();
    }
    failWrite = OTG_MASTER;
    writeNumber = 4;
    check(rollback() == FAULT && reads[DCN(DSCL0_DSCL_UPDATE)] == 1, "rollback unlock fault not lost");

    capture();
    if (run_reset(&modified)) {
        abort();
    }
    dropWrite = SURFACE;
    nthDrop = 2u;
    check(rollback() == STATUS_DEVICE_DATA_ERROR, "detect dropped surface restore");
    check(VALUE(OTG0_GLOBAL_CONTROL0) == (DCN(OTG_LOCK_DB_EN_MASK) | 2u) &&
              VALUE(OTG0_GLOBAL_CONTROL1) == 3u &&
              VALUE(OTG0_GLOBAL_CONTROL2) == DCN(OTG_GLOBAL_UPDATE_LOCK_EN_MASK),
          "restore global lock controls even on a surface readback mismatch");

    capture();
    stuckOtg = 1;
    check(run_reset(&modified) == STATUS_IO_TIMEOUT && dev.DcnLockTimeouts == 1u && !registers[OTG_MASTER] &&
              !attempts[SURFACE],
          "timeout acquiring OTG");

    capture();
    VALUE(DSCL0_DSCL_UPDATE) = DCN(DSCL_UPDATE_PENDING_MASK);
    check(run_reset(&modified) == STATUS_IO_TIMEOUT && !registers[OTG_MASTER], "stuck geometry latch");

    capture();
    freezeFrame = 1;
    check(run_reset(&modified) == STATUS_IO_TIMEOUT && !registers[OTG_MASTER], "stopped frame counter");

    reset();
    VALUE(DSCL0_SCL_MODE) = 0;
    status =
        PhxDcnFlipWriteSequence(&dev, &testKmd, &display, 0x000000fe81234000ull, 6400u, 4u, FALSE, &modified);
    check(status == 0 && modified && !unlockedOtg && registers[OTG_MASTER] == 0 &&
              registers[SURFACE] == 0xa0000000u && first[SURFACE] > first[OTG_MASTER] &&
              first[SURFACE] < first[PITCH_REG] && first[PITCH_REG] < first[DCN(HUBPREQ0_PRI_ADDR_HI)] &&
              first[DCN(HUBPREQ0_PRI_ADDR_HI)] < first[DCN(HUBPREQ0_PRI_ADDR)] &&
              first[DCN(HUBPREQ0_PRI_ADDR)] < last[OTG_MASTER],
          "native first flip ordering and selectors");
    check(VALUE(HUBPREQ0_META_ADDR) == 0x8076d000u && VALUE(HUBPREQ0_META_ADDR_HI) == 0xfeu &&
              !attempts[DCN(HUBPREQ0_META_ADDR)] && !attempts[DCN(HUBPREQ0_META_ADDR_HI)] &&
              !attempts[DCN(DSCL0_SCL_MODE)],
          "native flip preserves metadata, no scaler rewrite");

    reset();
    failRead = SURFACE;
    check(PhxDcnFlipWriteSequence(&dev, &testKmd, &display, 0x000000fe81234000ull, 6400u, 4u, FALSE,
                                  &modified) == FAULT &&
              !attempts[DCN(HUBPREQ0_PRI_ADDR)] && !registers[OTG_MASTER],
          "native control read failure skips address");
}

/* The initial capture precedes changes to the inherited plane. Four OTG
 * controls, eleven timing words and saved keepout must all be readable.
 * Check the position of each required read, including the five optional
 * samples before keepout, to catch a skipped read or a late failure. */
static const struct {
    ULONG offset;
    unsigned order;
} initialRequired[] = {
    {DCN(OTG0_CONTROL), 20u},
    {DCN(OTG0_CONTROL) + DCN(OTG_STRIDE), 40u},
    {DCN(OTG0_CONTROL) + 2u * DCN(OTG_STRIDE), 60u},
    {DCN(OTG0_CONTROL) + 3u * DCN(OTG_STRIDE), 80u},
    {DCN(OTG0_H_TOTAL), 81u},
    {DCN(OTG0_H_BLANK_START_END), 82u},
    {DCN(OTG0_H_SYNC_A), 83u},
    {DCN(OTG0_H_SYNC_A_CNTL), 84u},
    {DCN(OTG0_V_TOTAL), 85u},
    {DCN(OTG0_V_TOTAL_MIN), 86u},
    {DCN(OTG0_V_TOTAL_MAX), 87u},
    {DCN(OTG0_V_TOTAL_CONTROL), 88u},
    {DCN(OTG0_V_BLANK_START_END), 89u},
    {DCN(OTG0_V_SYNC_A), 90u},
    {DCN(OTG0_V_SYNC_A_CNTL), 91u},
    {DCN(OTG0_VUPDATE_KEEPOUT), 97u}
};
static const ULONG initialOptional[] = {
    DCN(OTG0_STATUS_POSITION), DCN(OTG0_STATUS_FRAME_COUNT), DCN(OTG0_DOUBLE_BUFFER_CONTROL),
    DCN(OTG0_GLOBAL_SYNC_STATUS), DCN(OTG0_MASTER_UPDATE_LOCK)
};

static void initial_reset(void)
{
    reset();
    /* 1600 x 2560 inherited timing. Both polarity fields and the disabled
     * variable total limits really can be zero. */
    VALUE(OTG0_CONTROL) = 0x00011301u;
    VALUE(OTG0_H_TOTAL) = 1819u;
    VALUE(OTG0_H_BLANK_START_END) = (160u << 16) | 1760u;
    VALUE(OTG0_H_SYNC_A) = 30u << 16;
    VALUE(OTG0_V_TOTAL) = 2689u;
    VALUE(OTG0_V_BLANK_START_END) = (100u << 16) | 2660u;
    VALUE(OTG0_V_SYNC_A) = 4u << 16;
}

static void initial_success(unsigned h, unsigned v)
{
    BC250_PHX_DCN314_PREFLIGHT_IN input = {0};
    PHX_DCN_INITIAL_OTG otg = {0};
    BC250_PHX_DCN314_OTG_TIMING timing = {0};
    unsigned i;
    NTSTATUS status;

    status = PhxDcnReadInitialDisplay(&testKmd, &display, &input, &otg);
    check(status == STATUS_SUCCESS && writes == 0u && stalls == 0u, "initial capture reads only");
    check(readCount == 97u && lastRead == DCN(OTG0_VUPDATE_KEEPOUT), "complete initial capture");
    for (i = 0u; i < sizeof(initialRequired) / sizeof(initialRequired[0]); ++i) {
        check(reads[initialRequired[i].offset] == 1u, "one read per required word");
    }
    for (i = 0u; i < DCN(OTG_COUNT); ++i) {
        check(input.Pipes[i].OtgControl == registers[initialRequired[i].offset], "initial OTG routing");
    }
    check(otg.Regs.OtgControl == VALUE(OTG0_CONTROL), "initial timing uses pipe zero");
    check(Bc250PhxDcn314DecodeOtgTiming(&otg.Regs, &timing), "decode initial timing");
    check(timing.HActive == 1600u && timing.VActive == 2560u &&
          timing.HTotal == 1820u && timing.VTotal == 2690u, "initial geometry");
    check(timing.HSyncPos == h && timing.VSyncPos == v &&
          timing.HSyncWidth == 30u && timing.VSyncWidth == 4u, "initial sync");
    check(otg.VTotalMin == VALUE(OTG0_V_TOTAL_MIN) && otg.VTotalMax == VALUE(OTG0_V_TOTAL_MAX) &&
          otg.VTotalControl == VALUE(OTG0_V_TOTAL_CONTROL) &&
          otg.Keepout == VALUE(OTG0_VUPDATE_KEEPOUT), "initial restore inputs");
}

static void initial_display(void)
{
    unsigned i, fault;
    BC250_PHX_DCN314_PREFLIGHT_IN input;
    PHX_DCN_INITIAL_OTG otg;
    NTSTATUS status;

    initial_reset();
    initial_success(1u, 1u);
    initial_reset();
    VALUE(OTG0_H_SYNC_A_CNTL) = DCN(OTG_H_SYNC_A_POL_MASK);
    VALUE(OTG0_V_TOTAL_MIN) = 2689u;
    VALUE(OTG0_V_TOTAL_MAX) = 2823u;
    VALUE(OTG0_V_TOTAL_CONTROL) = 1u;
    VALUE(OTG0_VUPDATE_KEEPOUT) = 7u;
    for (i = 1u; i < DCN(OTG_COUNT); ++i) registers[initialRequired[i].offset] = i << 4;
    initial_success(0u, 1u);
    initial_reset();
    VALUE(OTG0_V_SYNC_A_CNTL) = DCN(OTG_V_SYNC_A_POL_MASK);
    initial_success(1u, 0u);

    for (i = 0u; i < sizeof(initialOptional) / sizeof(initialOptional[0]); ++i) {
        initial_reset();
        failRead = initialOptional[i];
        initial_success(1u, 1u);
        check(reads[failRead] == 1u, "status sample remains diagnostic");
    }
    for (i = 0u; i < sizeof(initialRequired) / sizeof(initialRequired[0]); ++i) {
        const ULONG offset = initialRequired[i].offset;
        for (fault = 0u; fault < 2u; ++fault) {
            initial_reset();
            memset(&input, 0, sizeof(input));
            memset(&otg, 0, sizeof(otg));
            if (fault == 0u) failRead = offset;
            else registers[offset] = UINT32_MAX;
            status = PhxDcnReadInitialDisplay(&testKmd, &display, &input, &otg);
            check(status == (fault == 0u ? FAULT : STATUS_DEVICE_DATA_ERROR), "initial read refusal");
            check(reads[offset] == 1u && readCount == initialRequired[i].order &&
                  lastRead == offset && writes == 0u && stalls == 0u, "stop on first invalid OTG sample");
        }
    }
    initial_reset();
    failRead = SURFACE;
    status = PhxDcnReadInitialDisplay(&testKmd, &display, &input, &otg);
    check(status == FAULT && lastRead == SURFACE && !writes, "preserve pipe zero control failure");
    initial_reset();
    display.DmuSeg2Dw = 0u;
    status = PhxDcnReadInitialDisplay(&testKmd, &display, &input, &otg);
    check(status == STATUS_DEVICE_NOT_READY && !readCount && !writes, "missing DMU segment");
    otg.Keepout = UINT32_MAX;
    status = PhxDcnReadInitialOtgWord(&testKmd, &display, 0u, DCN(OTG0_VUPDATE_KEEPOUT), &otg.Keepout);
    check(status == STATUS_DEVICE_NOT_READY && !otg.Keepout && !readCount && !writes, "missing OTG base");
    display.DmuSeg2Dw = PhxDcnBar5Dwords(&testKmd) - DCN(OTG0_VUPDATE_KEEPOUT);
    otg.Keepout = UINT32_MAX;
    status = PhxDcnReadInitialOtgWord(&testKmd, &display, 0u, DCN(OTG0_VUPDATE_KEEPOUT), &otg.Keepout);
    check(status == STATUS_ACCESS_DENIED && !otg.Keepout && !readCount && !writes, "OTG beyond BAR");
}

void PhoenixDcn314TestHandover(unsigned *checks, unsigned *failures)
{
    initial_display();
    scan_state();
    handover();
    panel();
    resume();
    *checks += tests;
    *failures += failed;
}
