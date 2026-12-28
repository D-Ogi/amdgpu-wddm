/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// SST RGB8 at RBR, HBR, HBR2 and HBR3. The caller owns the PHY and AUX for the entire call.
// Hardware callbacks return zero on success and must each have a finite bound.
#pragma once
#include "bc250_atom_types.h"

enum BC250_DP_TRAIN_STATUS {
    BC250_DP_TRAIN_OK, BC250_DP_TRAIN_ARGUMENT, BC250_DP_TRAIN_UNSUPPORTED,
    BC250_DP_TRAIN_CANCELLED, BC250_DP_TRAIN_TIMEOUT, BC250_DP_TRAIN_IO_ERROR,
    BC250_DP_TRAIN_CR_FAILED, BC250_DP_TRAIN_EQ_FAILED
};
typedef struct BC250_DP_TRAIN_IO {
    void *Context;
    int (*Current)(void *Context); // same connector generation, powered and not stopping
    int (*Read)(void *Context, uint32_t Address, uint8_t *Data, unsigned Length);
    int (*Write)(void *Context, uint32_t Address, const uint8_t *Data, unsigned Length);
    int (*Enable)(void *Context, unsigned Rate, unsigned Lanes, int Enhanced);
    int (*Pattern)(void *Context, unsigned Pattern); // 1 to 4 TPS1 to TPS4, 0 normal symbols
    int (*Drive)(void *Context, unsigned Swing, unsigned PreEmphasis);
    int (*Disable)(void *Context); // unconditional hardware cleanup, even on cancellation
    uint64_t (*NowUs)(void *Context);
    int (*DelayUs)(void *Context, unsigned Us); // passive wait for long delays
} BC250_DP_TRAIN_IO;

// One rate the training tried: its link rate (DPCD LINK_BW_SET), the EQ pattern (2 to 4), the phase it ended in
// (1 CR, 2 EQ) and the AMD link_training_result.
typedef struct BC250_DP_TRAIN_ATTEMPT {
    unsigned Rate, EqPattern, Phase, AmdResult;
} BC250_DP_TRAIN_ATTEMPT;

typedef struct BC250_DP_TRAIN_RESULT {
    enum BC250_DP_TRAIN_STATUS Status;
    unsigned Rate, Lanes, Enhanced, Attempts, Phase, CrSamples, EqSamples;
    unsigned Swing, PreEmphasis, Reads, Writes, WaitUs, AmdResult;
    unsigned CleanupFailed;
    unsigned FirstRate, EqPattern;      // the rate tried first; the EQ pattern of the last attempt
    BC250_DP_TRAIN_ATTEMPT Tried[4];    // Attempts of them, in order; rates only go down
    uint8_t LastStatus[6];
    uint64_t ElapsedUs;
} BC250_DP_TRAIN_RESULT;

// The most any 8b/10b link carries at RGB8: HBR3 x4, 8.1 Gbps x 4 lanes x 8/10 / 24 bits. Above the 655.35 MHz an
// EDID detailed timing can state, and under the 1200 MHz DISPCLK of dcn201_resource.c.
#define BC250_DP_MAX_PIXEL_KHZ 1080000u

// Capabilities are the first 16 DPCD bytes. No inferred EDID bandwidth or rate.
// Exact RGB 8b/10b pixel-clock capacity (kHz) for Bpc in {8, 10}; returns 0 for unsupported Bpc or caps.
uint32_t Bc250DpMaxPixelClockBpc(const uint8_t Caps[16], unsigned Bpc);
// The rate Bc250DpTrain tries first for this pixel clock, 0 when no rate of these caps carries it.
unsigned Bc250DpFirstRate(const uint8_t Caps[16], uint32_t PixelKHz);
unsigned Bc250DpFirstRateBpc(const uint8_t Caps[16], uint32_t PixelKHz, unsigned Bpc);

// GitHub #45 review: the first downstream port of a DP branch device, as Linux get_active_converter_info reads it
// (DPCD 0x005, then the detailed capabilities at 0x080 on DPCD 1.1 and later).
enum BC250_DP_DOWNSTREAM {
    BC250_DP_DOWNSTREAM_NONE,   // no branch device: the receiver is the sink
    BC250_DP_DOWNSTREAM_DP,     // a branch device with a DP port (a hub or a repeater): the DP link is the limit
    BC250_DP_DOWNSTREAM_VGA,    // active converters: they end the DP link and have their own pixel-clock limit
    BC250_DP_DOWNSTREAM_DVI,
    BC250_DP_DOWNSTREAM_HDMI,   // HDMI and DP++ downstream ports (DP 1.4: a DP++ port is an HDMI port)
    BC250_DP_DOWNSTREAM_OTHER   // a type this driver has no limit for
};
// The pixel clock the converter on a converter port takes when it states none, or when it is a type without one.
#define BC250_DP_CONVERTER_DEFAULT_KHZ 300000u
// DPCD DP_DOWNSTREAM_PORT_0, the 16 bytes of detailed capabilities that Port below holds.
#define BC250_DP_DOWNSTREAM_PORT_DPCD 0x80u
// Whether DPCD 0x080 is to be read for these caps: a branch device on DPCD 1.1 or later.
int Bc250DpDownstreamPortReadable(const uint8_t Caps[16]);
// The pixel-clock limit of the converter behind the DP receiver, 0 when there is none (no branch device, or a DP
// downstream port). Port is DPCD 0x080-0x08F, NULL when it was not read. Type receives enum BC250_DP_DOWNSTREAM.
// A DVI or HDMI port with detailed capabilities states its maximum TMDS clock (byte 1, 2.5 MHz units), a VGA port
// its maximum pixel rate (byte 1, 8 MHz units). Without that byte, or at 0, or for another type, the limit is
// BC250_DP_CONVERTER_DEFAULT_KHZ.
uint32_t Bc250DpDownstreamLimit(const uint8_t Caps[16], const uint8_t *Port, unsigned *Type);
// What a DP sink takes: Bc250DpMaxPixelClockBpc at 8 bpc under the converter limit. 0 when the caps are not valid.
uint32_t Bc250DpSinkMaxPixelClock(const uint8_t Caps[16], const uint8_t *Port, unsigned *Type, uint32_t *ConverterKHz);
// RGB 8-bit or 10-bit sink pixel-clock limit (scales active TMDS converter limits by 4/5 at 10 bpc).
uint32_t Bc250DpSinkMaxPixelClockBpc(const uint8_t Caps[16], const uint8_t *Port, unsigned Bpc,
    unsigned *Type, uint32_t *ConverterKHz);

// DP 1.3/1.4 extended receiver, VRR/HDR SDP, FEC, DSC, and autonomous DP->HDMI 2.1 PCON DPCD addresses.
#define BC250_DP_DOWNSPREAD_CTRL_DPCD    0x0107u
#define BC250_DP_MSA_TIMING_PAR_IGNORE_EN 0x80u
#define BC250_DP_EXT_CAP_DPCD            0x2200u
#define BC250_DP_DPRX_FEATURE_DPCD       0x2210u
#define BC250_DP_DPRX_FEATURE_CONT1_DPCD 0x2214u
#define BC250_DP_DSC_SUPPORT_DPCD        0x060u
#define BC250_DP_DSC_BRANCH_DPCD         0x0A0u
#define BC250_DP_FEC_CAP_DPCD            0x090u
#define BC250_DP_PCON_POST_FRL_DPCD      0x3036u
#define BC250_DP_PCON_TX_STATUS_DPCD     0x303Bu

typedef struct BC250_DP_EXT_CAPS {
    unsigned ExtCapsRead;
    unsigned FeatureRead;              // DPCD 0x2210 read succeeded
    unsigned FeatureCont1Read;         // DPCD 0x2214 read succeeded
    unsigned VscSdpColorimetry;        // DPCD 0x2210 bit 3
    unsigned AdaptiveSyncSdp;          // DPCD 0x2214 bit 0
    unsigned IgnoreMsaTiming;          // DPCD 0x0007 (or 0x2207) bit 6
    unsigned FecCapable;               // DPCD 0x0090 bit 0
    unsigned DscDecompression;         // DPCD 0x0060 bit 0
    unsigned DscPassthrough;           // DPCD 0x0060 bit 1
    unsigned PconMaxFrlGbps;           // 0, 9, 18, 24, 32, 40 or 48 Gbps from DPCD 0x082[4:2]
    unsigned PconSourceCtlMode;        // DPCD 0x082 bit 5
    unsigned PconYCbCr420PassThrough;  // DPCD 0x083 bit 2
    unsigned PconYCbCr444To422Conv;    // DPCD 0x083 bit 3
    unsigned PconYCbCr444To420Conv;    // DPCD 0x083 bit 4
    unsigned PconRgbToYCbCrBt601;      // DPCD 0x083 bit 5
    unsigned PconRgbToYCbCrBt709;      // DPCD 0x083 bit 6
    unsigned PconRgbToYCbCrBt2020;     // DPCD 0x083 bit 7
    unsigned PconStatusRead;
    unsigned PconLinkFrl;              // DPCD 0x3036 bit 0 (1 = FRL, 0 = TMDS)
    unsigned PconTrainedFrlGbps;       // 0, 9, 18, 24, 32, 40 or 48 Gbps from DPCD 0x3036[6:1]
    unsigned PconTxLinkActive;         // DPCD 0x303B bit 0
    unsigned PconFrlReady;             // DPCD 0x303B bit 1
} BC250_DP_EXT_CAPS;

// Nonzero when DPCD 0x00E advertises the DP 1.3+ extended receiver capability field at 0x2200.
int Bc250DpExtCapsPresent(const uint8_t Caps[16]);
// Nonzero when ExtCaps is valid to supersede base Caps (ExtCaps[0] >= Caps[0], per Linux drm_dp_read_extended_dpcd_caps).
int Bc250DpExtCapsValid(const uint8_t Caps[16], const uint8_t *ExtCaps);
// Nonzero when the effective DPCD revision (valid ExtCaps[0], else Caps[0]) is at least 1.3 or 1.4.
int Bc250DpRevAtLeast13(const uint8_t Caps[16], const uint8_t *ExtCaps);
int Bc250DpRevAtLeast14(const uint8_t Caps[16], const uint8_t *ExtCaps);
// Maximum HDMI 2.1 FRL bandwidth (Gbps) advertised by a DP 1.4 HDMI (type 3, not DP++) branch port, or 0.
unsigned Bc250DpPconMaxFrlGbps(const uint8_t Caps[16], const uint8_t *Port, unsigned DownstreamType);
// Decodes optional DP 1.3/1.4 extended receiver, FEC, DSC, and PCON capability bytes into Out (zeroed first).
void Bc250DpDecodeExtCaps(const uint8_t Caps[16], const uint8_t *ExtCaps,
    unsigned HasFeat0, uint8_t Feat0, unsigned HasFeatCont1, uint8_t FeatCont1,
    unsigned HasDscByte, uint8_t DscByte, unsigned HasFecByte, uint8_t FecByte,
    const uint8_t *Port, unsigned DownstreamType,
    unsigned HasPconStatus, uint8_t PostFrlStatus, uint8_t TxLinkStatus, BC250_DP_EXT_CAPS *Out);

enum BC250_DP_TRAIN_STATUS Bc250DpTrain(const BC250_DP_TRAIN_IO *Io,
    const uint8_t Caps[16], uint32_t PixelKHz, BC250_DP_TRAIN_RESULT *Result);
enum BC250_DP_TRAIN_STATUS Bc250DpTrainBpc(const BC250_DP_TRAIN_IO *Io,
    const uint8_t Caps[16], uint32_t PixelKHz, unsigned Bpc, BC250_DP_TRAIN_RESULT *Result);

// DP 1.x SST payload after the 8b/10b code, 2.4 percent FEC reserve and optional 0.3 percent spread.
// Round down at each step. The same calculation applies before planning and before training.
static inline uint64_t Bc250DpFecBudgetKbps(unsigned rate,unsigned lanes,unsigned zeroDownspread)
{
    uint64_t kbps;
    if((rate!=6u && rate!=10u && rate!=20u && rate!=30u) ||
       (lanes!=1u && lanes!=2u && lanes!=4u) || zeroDownspread>1u) return 0;
    kbps=(uint64_t)rate*27000u*8u*lanes*976u/1000u;
    return zeroDownspread?kbps:kbps*997u/1000u;
}

typedef struct BC250_DP_DSC_TRAIN {
    unsigned Rate, Lanes, ZeroDownspread;
    uint64_t PayloadKbps, BudgetKbps;
} BC250_DP_DSC_TRAIN;

// Host tests only. No driver caller until the engine, power, reset, running clock and
// receiver are proven and the complete modeset and rollback pass independent review.
// Train one validated external SST transport. The caller owns an unchanged attachment,
// blank video and source configuration. PrepareFec runs once after D0 and its delay.
// Return zero only after confirming FEC READY at the sink and then the source.
// The caller owns cleanup of attempted FEC changes even on failure. Failure requires
// teardown before a new plan. Success only indicates CR and EQ at these exact settings.
enum BC250_DP_TRAIN_STATUS Bc250DpTrainDsc(const BC250_DP_TRAIN_IO *Io,
    const uint8_t Caps[16], const BC250_DP_DSC_TRAIN *Plan,
    int (*PrepareFec)(void *Context), BC250_DP_TRAIN_RESULT *Result);
