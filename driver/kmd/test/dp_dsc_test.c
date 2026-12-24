/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host unit tests for DP 1.4a DSC 1.2a DPCD parser, HF-SCDS decoder capability builder,
// and AUX DPCD enable / FEC-ready helpers (driver/shim/bc250_dp_dsc.c).
#include <stdio.h>
#include <string.h>
#include "../../shim/bc250_dp_dsc.h"

static unsigned g_checks, g_failures;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failures; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

typedef struct FAKE_AUX {
    int current;
    int failRead;
    int failWrite;
    int cancelOnWrite;
    uint8_t fecReg;
    uint8_t dscEnableReg;
    unsigned reads;
    unsigned writes;
    uint32_t lastWriteAddr;
    uint8_t lastWriteVal;
} FAKE_AUX;

static int FakeCurrent(void *Ctx) { return ((FAKE_AUX *)Ctx)->current; }

static int FakeRead(void *Ctx, uint32_t Addr, uint8_t *Data, uint32_t Len)
{
    FAKE_AUX *a = (FAKE_AUX *)Ctx;
    a->reads++;
    if (a->failRead || Len != 1u) return -1;
    if (Addr == 0x120u) { *Data = a->fecReg; return 0; }
    if (Addr == 0x160u) { *Data = a->dscEnableReg; return 0; }
    return -1;
}

static int FakeWrite(void *Ctx, uint32_t Addr, const uint8_t *Data, uint32_t Len)
{
    FAKE_AUX *a = (FAKE_AUX *)Ctx;
    a->writes++;
    if (a->cancelOnWrite) { a->current = 0; return -1; }
    if (a->failWrite || Len != 1u) return -1;
    a->lastWriteAddr = Addr;
    a->lastWriteVal = Data[0];
    if (Addr == 0x120u) { a->fecReg = Data[0]; return 0; }
    if (Addr == 0x160u) { a->dscEnableReg = Data[0]; return 0; }
    return -1;
}

static void FillValidDp14DscDpcd(uint8_t Raw[16])
{
    memset(Raw, 0, 16u);
    Raw[0]  = 0x0Du; // Decompress (0) | DynCompToComp (2) | DynUncompToComp (3)
    Raw[1]  = 0x21u; // Major = 1, Minor = 2 (DSC 1.2)
    Raw[2]  = (uint8_t)(0x01u | (5u << 3)); // 4 KiB block + granular +10 MP/s delta
    Raw[3]  = 0x03u; // (3 + 1) * 4 KiB = 16 KiB RC buffer
    Raw[4]  = 0x2Fu; // bits 0,1,2(rsvd),3,5 -> slices 1,2,4,8 (bit 2 ignored)
    Raw[5]  = 0x04u; // 13-bit line buffer
    Raw[6]  = 0x03u; // Block pred + RGB CC bypass
    Raw[7]  = 0x00u; // eDP max bpp low = 0x00
    Raw[8]  = 0xA1u; // bits [1:0]=1 (0x100 = 16.0 bpp); upper eDP 1.5 delta bits [7:5] must be masked out!
    Raw[9]  = 0x1Bu; // RGB | Y444 | N422 | N420
    Raw[10] = 0x0Eu; // 8 | 10 | 12 bpc
    Raw[11] = 0x37u; // Mode 0 = 7 (650 MP/s + 10 = 660 MP/s), Mode 1 = 3 (450 MP/s)
    Raw[12] = 0x08u; // 8 * 320 = 2560 px max slice width
    Raw[13] = 0x01u; // 16 slices
    Raw[15] = 0x00u; // 1/16 bpp increment
}

static void TestDpcdPositiveAndEdgeCases(void)
{
    uint8_t raw[16], br[3];
    BC250_DP_DSC_CAPS c;

    FillValidDp14DscDpcd(raw);
    br[0] = 1u;  // 680 MP/s
    br[1] = 4u;  // 600 + 4*50 = 800 MP/s
    br[2] = 24u; // 24 * 320 = 7680 px
    CHECK(Bc250DpDscParseDpcd(raw, br, &c) == 1);
    CHECK(c.Valid == 1u && c.DecompressionSupported == 1u && c.PassthroughSupported == 0u);
    CHECK(c.DynamicPpsCompToComp == 1u && c.DynamicPpsUncompToComp == 1u);
    CHECK(c.VersionMajor == 1u && c.VersionMinor == 2u);
    CHECK(c.RcBufferBytes == 16384u);
    CHECK(c.SliceCountMask == (BC250_DSC_SLICE_BIT(1u) | BC250_DSC_SLICE_BIT(2u) |
                               BC250_DSC_SLICE_BIT(4u) | BC250_DSC_SLICE_BIT(8u) |
                               BC250_DSC_SLICE_BIT(16u)));
    CHECK((c.SliceCountMask & BC250_DSC_SLICE_BIT(3u)) == 0u); // reserved bit 2 ignored
    CHECK(c.LineBufBitDepth == 13u);
    CHECK(c.BlockPredSupported == 1u && c.RgbColorConvBypass == 1u);
    CHECK(c.EdpMaxBppX16 == 0x100u); // upper bits [7:5] of 0x068 masked off!
    CHECK(c.ColorFormats == (BC250_DSC_FMT_RGB | BC250_DSC_FMT_YCBCR444 |
                             BC250_DSC_FMT_NATIVE_422 | BC250_DSC_FMT_NATIVE_420));
    CHECK(c.ColorDepths == (BC250_DSC_DEPTH_8BPC | BC250_DSC_DEPTH_10BPC | BC250_DSC_DEPTH_12BPC));
    CHECK(c.ThroughputMode0Mps == 660u && c.ThroughputMode1Mps == 450u);
    CHECK(c.MaxSliceWidth == 2560u && c.BppIncrementDiv == 16u);
    CHECK(c.BranchOverallThroughput0Mps == 680u && c.BranchOverallThroughput1Mps == 800u);
    CHECK(c.BranchMaxLineWidth == 7680u);

    // Line buffer code 8 -> 8-bit; code 7 -> 16-bit (DSC 1.2); Mode 0 code 15 -> 170 MP/s + delta.
    raw[5] = 0x08u;
    raw[11] = 0x0Fu; // Mode 0 = 15 (170 + 10 = 180), Mode 1 = 0
    CHECK(Bc250DpDscParseDpcd(raw, NULL, &c) == 1);
    CHECK(c.LineBufBitDepth == 8u && c.ThroughputMode0Mps == 180u && c.ThroughputMode1Mps == 0u);
    raw[5] = 0x07u;
    CHECK(Bc250DpDscParseDpcd(raw, NULL, &c) == 1 && c.LineBufBitDepth == 16u);

    // Mode 0 == 0 with non-zero granular delta MUST stay 0 (never fabricate tiny throughput).
    raw[11] = 0x20u; // Mode 0 = 0 (unsupported), Mode 1 = 2 (400 MP/s)
    CHECK(Bc250DpDscParseDpcd(raw, NULL, &c) == 1);
    CHECK(c.ThroughputMode0Mps == 0u && c.ThroughputMode1Mps == 400u);

    // Passthrough-only branch (0x060 = 0x02) succeeds even with zeroed 0x061..0x06F.
    memset(raw, 0, sizeof(raw));
    raw[0] = 0x02u;
    br[0] = 32u; // 600 + 1600 = 2200 MP/s
    br[1] = 0u;
    br[2] = 24u; // 7680 px
    CHECK(Bc250DpDscParseDpcd(raw, br, &c) == 1);
    CHECK(c.Valid == 1u && c.PassthroughSupported == 1u && c.DecompressionSupported == 0u);
    CHECK(c.BranchOverallThroughput0Mps == 2200u && c.BranchMaxLineWidth == 7680u);
}

static void TestDpcdNegativeControls(void)
{
    uint8_t raw[16];
    BC250_DP_DSC_CAPS c;

    CHECK(Bc250DpDscParseDpcd(NULL, NULL, &c) == 0 && c.Valid == 0u);
    CHECK(Bc250DpDscParseDpcd(raw, NULL, NULL) == 0);

    // 0x060 == 0 (no DSC)
    FillValidDp14DscDpcd(raw);
    raw[0] = 0x00u;
    CHECK(Bc250DpDscParseDpcd(raw, NULL, &c) == 0 && c.Valid == 0u);

    // Invalid version major / minor
    FillValidDp14DscDpcd(raw); raw[1] = 0x22u; // major 2
    CHECK(Bc250DpDscParseDpcd(raw, NULL, &c) == 0);
    FillValidDp14DscDpcd(raw); raw[1] = 0x31u; // minor 3
    CHECK(Bc250DpDscParseDpcd(raw, NULL, &c) == 0);
    FillValidDp14DscDpcd(raw); raw[1] = 0x01u; // minor 0
    CHECK(Bc250DpDscParseDpcd(raw, NULL, &c) == 0);

    // Invalid line buffer bit depth (9..15 raw codes; or 14-bit on DSC 1.1)
    FillValidDp14DscDpcd(raw); raw[5] = 0x09u;
    CHECK(Bc250DpDscParseDpcd(raw, NULL, &c) == 0);
    FillValidDp14DscDpcd(raw); raw[1] = 0x11u; raw[5] = 0x05u; // 14-bit on DSC 1.1 rejected
    CHECK(Bc250DpDscParseDpcd(raw, NULL, &c) == 0);

    // Invalid BPP increment (5..7)
    FillValidDp14DscDpcd(raw); raw[15] = 0x05u;
    CHECK(Bc250DpDscParseDpcd(raw, NULL, &c) == 0);

    // Zero slice mask (only reserved bit 2 set)
    FillValidDp14DscDpcd(raw); raw[4] = 0x04u; raw[13] = 0x00u;
    CHECK(Bc250DpDscParseDpcd(raw, NULL, &c) == 0);

    // MaxSliceWidth < 2560 (e.g. 0 or 7*320=2240)
    FillValidDp14DscDpcd(raw); raw[12] = 0x00u;
    CHECK(Bc250DpDscParseDpcd(raw, NULL, &c) == 0);
    FillValidDp14DscDpcd(raw); raw[12] = 0x07u;
    CHECK(Bc250DpDscParseDpcd(raw, NULL, &c) == 0);

    // Both throughputs 0
    FillValidDp14DscDpcd(raw); raw[11] = 0x00u;
    CHECK(Bc250DpDscParseDpcd(raw, NULL, &c) == 0);
}

static void TestHfScdsAndAuxHelpers(void)
{
    BC250_EDID_INFO info;
    BC250_DP_DSC_CAPS c;
    FAKE_AUX aux;
    BC250_DP_DSC_IO io;
    uint8_t br[3] = { 28u, 0u, 24u }; // 2000 MP/s, 7680 px

    memset(&info, 0, sizeof(info));
    info.HasHfVsdb = 1;
    info.HfDsc1p2 = 1;
    info.HfDscNative420 = 1;
    info.HfDscAllBpp = 1;
    info.HfDscMaxBpc = 10u;
    info.HfDscMaxSlices = 5u; // 1/2/4/8 slices @ 400 MP/s (Mode 1 = 800 MP/s)
    info.HfDscTotalChunkBytes = 32768ul;
    info.CtaSupportFlags = BC250_EDID_CTA_YCBCR444;
    CHECK(Bc250DpDscCapsFromHfScds(&info, br, &c) == 1);
    CHECK(c.Valid == 1u && c.VersionMinor == 2u && c.LineBufBitDepth == 13u);
    CHECK(c.SliceCountMask == (BC250_DSC_SLICE_BIT(1u) | BC250_DSC_SLICE_BIT(2u) |
                               BC250_DSC_SLICE_BIT(4u) | BC250_DSC_SLICE_BIT(8u)));
    CHECK(c.ThroughputMode0Mps == 400u && c.ThroughputMode1Mps == 800u && c.MaxTotalChunkBytes == 32768u);
    CHECK(c.BppIncrementDiv == 16u);
    CHECK(c.BranchOverallThroughput0Mps == 2000u && c.BranchMaxLineWidth == 7680u);
    CHECK((c.ColorDepths & BC250_DSC_DEPTH_10BPC) && !(c.ColorDepths & BC250_DSC_DEPTH_12BPC));

    // DSC_All_bpp == 0 restricts bpp increment to conservative integer steps (1/1 bpp).
    info.HfDscAllBpp = 0;
    CHECK(Bc250DpDscCapsFromHfScds(&info, br, &c) == 1 && c.BppIncrementDiv == 1u);
    info.HfDscAllBpp = 1;

    // Invalid HF-SCDS slice code rejected
    info.HfDscMaxSlices = 0u;
    CHECK(Bc250DpDscCapsFromHfScds(&info, NULL, &c) == 0);
    info.HfDscMaxSlices = 9u;
    CHECK(Bc250DpDscCapsFromHfScds(&info, NULL, &c) == 0);

    // AUX helpers: DPCD 0x160 enable/passthrough/disable + DPCD 0x120 FEC_READY RMW
    memset(&aux, 0, sizeof(aux));
    aux.current = 1;
    aux.fecReg = 0x2Au; // unrelated bits [7:1] must be preserved!
    io.Context = &aux; io.Current = FakeCurrent; io.Read = FakeRead; io.Write = FakeWrite;

    CHECK(Bc250DpDscSetRxEnable(&io, BC250_DP_DSC_RX_DECOMPRESS) == BC250_DP_DSC_OK);
    CHECK(aux.lastWriteAddr == 0x160u && aux.dscEnableReg == 0x01u);
    CHECK(Bc250DpDscSetRxEnable(&io, BC250_DP_DSC_RX_PASSTHROUGH) == BC250_DP_DSC_OK);
    CHECK(aux.lastWriteAddr == 0x160u && aux.dscEnableReg == 0x02u);
    CHECK(Bc250DpDscSetRxEnable(&io, BC250_DP_DSC_RX_DISABLE) == BC250_DP_DSC_OK);
    CHECK(aux.lastWriteAddr == 0x160u && aux.dscEnableReg == 0x00u);
    CHECK(Bc250DpDscSetRxEnable(&io, 99u) == BC250_DP_DSC_ARGUMENT);

    // FEC_READY RMW preserves bits [7:1] and skips redundant write when already set
    CHECK(Bc250DpFecSetReady(&io, 1) == BC250_DP_DSC_OK);
    CHECK(aux.fecReg == 0x2Bu && aux.writes == 4u);
    CHECK(Bc250DpFecSetReady(&io, 1) == BC250_DP_DSC_OK);
    CHECK(aux.writes == 4u); // no redundant write
    CHECK(Bc250DpFecSetReady(&io, 0) == BC250_DP_DSC_OK);
    CHECK(aux.fecReg == 0x2Au && aux.writes == 5u);

    // Error & cancellation paths
    aux.failWrite = 1;
    CHECK(Bc250DpDscSetRxEnable(&io, BC250_DP_DSC_RX_DECOMPRESS) == BC250_DP_DSC_IO_ERROR);
    aux.failWrite = 0; aux.cancelOnWrite = 1;
    CHECK(Bc250DpDscSetRxEnable(&io, BC250_DP_DSC_RX_DECOMPRESS) == BC250_DP_DSC_CANCELLED);
    CHECK(Bc250DpFecSetReady(&io, 1) == BC250_DP_DSC_CANCELLED);
    aux.current = 1; aux.cancelOnWrite = 0; aux.failRead = 1;
    CHECK(Bc250DpFecSetReady(&io, 1) == BC250_DP_DSC_IO_ERROR);
}

int main(void)
{
    TestDpcdPositiveAndEdgeCases();
    TestDpcdNegativeControls();
    TestHfScdsAndAuxHelpers();
    printf("dp_dsc_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
