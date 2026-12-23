/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Pure DP 1.4 -> HDMI 2.1 PCON AUX protocol state machine (source-controlled sequential FRL,
// pure/regulated autonomous FRL verification, optional RGB->YCbCr 4:2:0 DPCD control, and reset).
// Zero WDK headers and zero MMIO access; all AUX I/O and delays go through caller callbacks.
#pragma once
#include "bc250_atom_types.h"
#include "../kmd/pcon_policy.h"

// DPCD 0x303C (AMD DC dc_dp_types.h: regulated autonomous mode support & FRL LT status).
#define BC250_DP_PCON_REGULATED_AUTO_DPCD       0x303Cu
#define BC250_DP_PCON_FRL_LT_IN_PROGRESS        0x01u
#define BC250_DP_PCON_REGULATED_AUTO_SUPPORTED  0x80u
// DPCD 0x3036 bit 7 (AMD DC dc_dp_types.h: FRL link training finished in regulated autonomous mode).
#define BC250_DP_PCON_FRL_LT_FINISHED           0x80u

// Bounded poll windows and step intervals (total worst-case 750 ms inside 2 s link deadline).
#define BC250_PCON_FRL_READY_TIMEOUT_US         250000ull
#define BC250_PCON_FRL_READY_STEP_US            2000u
#define BC250_PCON_FRL_ACTIVE_TIMEOUT_US        500000ull
#define BC250_PCON_FRL_ACTIVE_STEP_US           5000u
#define BC250_PCON_AUTO_TIMEOUT_US              250000ull
#define BC250_PCON_AUTO_STEP_US                 5000u

enum BC250_DP_PCON_STATUS {
    BC250_DP_PCON_OK               = 0,
    BC250_DP_PCON_ARGUMENT         = 1,
    BC250_DP_PCON_UNSUPPORTED      = 2,
    BC250_DP_PCON_CANCELLED        = 3,
    BC250_DP_PCON_READY_TIMEOUT    = 4,
    BC250_DP_PCON_ACTIVE_TIMEOUT   = 5,
    BC250_DP_PCON_FRL_INSUFFICIENT = 6,
    BC250_DP_PCON_IO_ERROR         = 7,
    BC250_DP_PCON_TMDS_FALLBACK    = 8
};

typedef struct BC250_DP_PCON_IO {
    void *Context;
    int (*Current)(void *Context);
    int (*Read)(void *Context, uint32_t Address, uint8_t *Data, uint32_t Length);
    int (*Write)(void *Context, uint32_t Address, const uint8_t *Data, uint32_t Length);
    uint64_t (*NowUs)(void *Context);
    void (*DelayUs)(void *Context, uint32_t Microseconds);
} BC250_DP_PCON_IO;

typedef struct BC250_DP_PCON_RESULT {
    unsigned Status;              // enum BC250_DP_PCON_STATUS
    unsigned LinkMode;            // 0 = TMDS, 1 = FRL
    unsigned TrainedFrlGbps;      // 0, 9, 18, 24, 32, 40, or 48 Gbps
    unsigned AlreadyTrained;      // 1 when link already met [Min, Max] without re-writing 0x305A
    unsigned TouchedConfig;       // 1 when 0x305A / 0x305B was written
    unsigned TouchedColorConv;    // 1 when 0x3051 / 0x3052 was written
    unsigned RegulatedAutonomous; // 1 when DPCD 0x303C bit 7 reported regulated autonomous mode
    uint8_t  LaneErrors[4];       // diagnostic DPCD 0x3037..0x303A error counts on failure
    unsigned Reads;
    unsigned Writes;
    uint64_t WaitUs;
    uint64_t ElapsedUs;
} BC250_DP_PCON_RESULT;

// Negotiates or verifies the PCON HDMI link for Plan (source-controlled sequential FRL or
// autonomous verification). Does not touch color-conversion registers (use Bc250DpPconSetColorConv).
enum BC250_DP_PCON_STATUS Bc250DpPconNegotiate(const BC250_DP_PCON_IO *Io,
    const BC250_PCON_PLAN *Plan, BC250_DP_PCON_RESULT *Out);

// Programs or clears PCON RGB->YCbCr 4:2:0 color conversion in DPCD 0x3051 / 0x3052 without
// modifying DSC encoder bits (0x3052[3:1]) or unrelated control bits.
enum BC250_DP_PCON_STATUS Bc250DpPconSetColorConv(const BC250_DP_PCON_IO *Io, unsigned ColorConv);

// Resets PCON FRL configuration (0x305A = 0x00) and/or clears PCON color conversion (0x3051[0],
// 0x3052[6:4]) during teardown, suspend, or rollback.
enum BC250_DP_PCON_STATUS Bc250DpPconReset(const BC250_DP_PCON_IO *Io,
    int ResetFrlConfig, int ResetColorConv);

// Short-HPD check: reads DPCD 0x303B and 0x3036 and returns BC250_DP_PCON_OK iff HDMI TX link
// is active and trained FRL bandwidth >= MinFrlGbps.
enum BC250_DP_PCON_STATUS Bc250DpPconCheckActive(const BC250_DP_PCON_IO *Io,
    unsigned MinFrlGbps, unsigned *OutTrainedGbps);
