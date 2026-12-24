/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Pure DP 1.4 -> HDMI 2.1 PCON AUX protocol state machine.
// DPCD addresses and bit masks come from Linux v7.3 drm_dp.h via dpcd_constants.inc.
#include "bc250_dp_pcon.h"
#include "dpcd_constants.inc"
#include <string.h>

static int pconIoValid(const BC250_DP_PCON_IO *io)
{
    return io && io->Current && io->Read && io->Write && io->NowUs && io->DelayUs;
}

static int pconReadByte(const BC250_DP_PCON_IO *io, BC250_DP_PCON_RESULT *r, uint32_t addr, uint8_t *val)
{
    if (!io->Current(io->Context)) return -2;
    if (r) r->Reads++;
    if (io->Read(io->Context, addr, val, 1u) != 0)
        return io->Current(io->Context) ? -1 : -2;
    return 0;
}

static int pconWriteByte(const BC250_DP_PCON_IO *io, BC250_DP_PCON_RESULT *r, uint32_t addr, uint8_t val)
{
    if (!io->Current(io->Context)) return -2;
    if (r) r->Writes++;
    if (io->Write(io->Context, addr, &val, 1u) != 0)
        return io->Current(io->Context) ? -1 : -2;
    return 0;
}

static unsigned decodeTrainedFrlGbps(uint8_t postFrl)
{
    uint8_t bw = (uint8_t)(postFrl & DP_PCON_HDMI_FRL_TRAINED_BW);
    if (bw & DP_PCON_FRL_TRAINED_BW_48GBPS) return 48u;
    if (bw & DP_PCON_FRL_TRAINED_BW_40GBPS) return 40u;
    if (bw & DP_PCON_FRL_TRAINED_BW_32GBPS) return 32u;
    if (bw & DP_PCON_FRL_TRAINED_BW_24GBPS) return 24u;
    if (bw & DP_PCON_FRL_TRAINED_BW_18GBPS) return 18u;
    if (bw & DP_PCON_FRL_TRAINED_BW_9GBPS)  return 9u;
    return 0u;
}

static uint8_t frlMaxBwField(unsigned gbps)
{
    switch (gbps) {
    case 9u:  return DP_PCON_ENABLE_MAX_BW_9GBPS;
    case 18u: return DP_PCON_ENABLE_MAX_BW_18GBPS;
    case 24u: return DP_PCON_ENABLE_MAX_BW_24GBPS;
    case 32u: return DP_PCON_ENABLE_MAX_BW_32GBPS;
    case 40u: return DP_PCON_ENABLE_MAX_BW_40GBPS;
    case 48u: return DP_PCON_ENABLE_MAX_BW_48GBPS;
    default:  return DP_PCON_ENABLE_MAX_BW_0GBPS;
    }
}

static void readLaneErrorsBestEffort(const BC250_DP_PCON_IO *io, BC250_DP_PCON_RESULT *r)
{
    uint8_t err[4] = { 0u, 0u, 0u, 0u };
    if (!io->Current(io->Context)) return;
    r->Reads++;
    if (io->Read(io->Context, DP_PCON_HDMI_ERROR_STATUS_LN0, err, 4u) == 0) {
        unsigned i;
        for (i = 0u; i < 4u; ++i)
            r->LaneErrors[i] = (uint8_t)(err[i] & DP_PCON_HDMI_ERROR_COUNT_MASK);
    }
}

static enum BC250_DP_PCON_STATUS tryTmdsFallback(const BC250_DP_PCON_IO *io, BC250_DP_PCON_RESULT *r)
{
    uint8_t post = 0u;
    uint8_t cfg = DP_PCON_ENABLE_SOURCE_CTL_MODE;
    if (pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, cfg) != 0)
        return io->Current(io->Context) ? BC250_DP_PCON_IO_ERROR : BC250_DP_PCON_CANCELLED;
    cfg = (uint8_t)(DP_PCON_ENABLE_SOURCE_CTL_MODE | DP_PCON_ENABLE_HDMI_LINK);
    if (pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, cfg) != 0)
        return io->Current(io->Context) ? BC250_DP_PCON_IO_ERROR : BC250_DP_PCON_CANCELLED;
    if (pconReadByte(io, r, DP_PCON_HDMI_POST_FRL_STATUS, &post) != 0)
        return io->Current(io->Context) ? BC250_DP_PCON_IO_ERROR : BC250_DP_PCON_CANCELLED;
    if ((post & DP_PCON_HDMI_LINK_MODE) == DP_PCON_HDMI_MODE_TMDS) {
        r->LinkMode = 0u;
        r->TrainedFrlGbps = 0u;
        return BC250_DP_PCON_TMDS_FALLBACK;
    }
    (void)pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, 0u);
    return io->Current(io->Context) ? BC250_DP_PCON_IO_ERROR : BC250_DP_PCON_CANCELLED;
}

static enum BC250_DP_PCON_STATUS negotiateSourceControlled(const BC250_DP_PCON_IO *io,
    const BC250_PCON_PLAN *plan, BC250_DP_PCON_RESULT *r)
{
    uint8_t tx = 0u, post = 0u, cfg1 = 0u, cfg2;
    uint64_t pollStart;
    int rc;

    // Fast path: if the PCON already has an active FRL link inside [MinFrlGbps, MaxFrlGbps], keep it.
    rc = pconReadByte(io, r, DP_PCON_HDMI_TX_LINK_STATUS, &tx);
    if (rc == -2) return BC250_DP_PCON_CANCELLED;
    if (rc < 0) return BC250_DP_PCON_IO_ERROR;
    rc = pconReadByte(io, r, DP_PCON_HDMI_POST_FRL_STATUS, &post);
    if (rc == -2) return BC250_DP_PCON_CANCELLED;
    if (rc < 0) return BC250_DP_PCON_IO_ERROR;
    if ((tx & DP_PCON_HDMI_TX_LINK_ACTIVE) &&
        (post & DP_PCON_HDMI_LINK_MODE) == DP_PCON_HDMI_MODE_FRL)
    {
        unsigned cur = decodeTrainedFrlGbps(post);
        if (cur >= plan->MinFrlGbps && cur <= plan->MaxFrlGbps) {
            r->LinkMode = 1u;
            r->TrainedFrlGbps = cur;
            r->AlreadyTrained = 1u;
            return BC250_DP_PCON_OK;
        }
    }

    // 1. Prepare source-controlled FRL (HPD_READY = 0, ENABLE_HDMI_LINK = 0).
    cfg1 = (uint8_t)(DP_PCON_ENABLE_SOURCE_CTL_MODE | DP_PCON_ENABLE_LINK_FRL_MODE);
    rc = pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, cfg1);
    if (rc == -2) return BC250_DP_PCON_CANCELLED;
    if (rc < 0) return BC250_DP_PCON_IO_ERROR;
    r->TouchedConfig = 1u;

    // 2. Wait for PCON FRL_READY (DPCD 0x303B bit 1), bounded to 250 ms.
    pollStart = io->NowUs(io->Context);
    for (;;) {
        rc = pconReadByte(io, r, DP_PCON_HDMI_TX_LINK_STATUS, &tx);
        if (rc == -2) return BC250_DP_PCON_CANCELLED;
        if (rc < 0) {
            (void)pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, 0u);
            return BC250_DP_PCON_IO_ERROR;
        }
        if (tx & DP_PCON_FRL_READY) break;
        if (io->NowUs(io->Context) - pollStart >= BC250_PCON_FRL_READY_TIMEOUT_US) {
            readLaneErrorsBestEffort(io, r);
            if (plan->TmdsFallbackAllowed) return tryTmdsFallback(io, r);
            (void)pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, 0u);
            return BC250_DP_PCON_READY_TIMEOUT;
        }
        io->DelayUs(io->Context, BC250_PCON_FRL_READY_STEP_US);
        r->WaitUs += BC250_PCON_FRL_READY_STEP_US;
    }

    // 3. Configure 1: RMW 0x305A, explicitly clearing MAX_FRL_BW [2:0] and CONCURRENT [4]
    // before setting the target max FRL code and sequential training mode.
    rc = pconReadByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, &cfg1);
    if (rc == -2) return BC250_DP_PCON_CANCELLED;
    if (rc < 0) {
        (void)pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, 0u);
        return BC250_DP_PCON_IO_ERROR;
    }
    cfg1 = (uint8_t)((cfg1 & ~(DP_PCON_ENABLE_MAX_FRL_BW | DP_PCON_ENABLE_CONCURRENT_LINK)) |
                     frlMaxBwField(plan->MaxFrlGbps) |
                     DP_PCON_ENABLE_SOURCE_CTL_MODE |
                     DP_PCON_ENABLE_LINK_FRL_MODE |
                     DP_PCON_ENABLE_SEQUENTIAL_LINK);
    rc = pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, cfg1);
    if (rc == -2) return BC250_DP_PCON_CANCELLED;
    if (rc < 0) {
        (void)pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, 0u);
        return BC250_DP_PCON_IO_ERROR;
    }

    // 4. Configure 2: write allowed FRL rate mask [MinFrlGbps..MaxFrlGbps] with normal training.
    cfg2 = (uint8_t)(Bc250PconFrlMaskRange(plan->MinFrlGbps, plan->MaxFrlGbps) |
                     DP_PCON_FRL_LINK_TRAIN_NORMAL);
    rc = pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_2, cfg2);
    if (rc == -2) return BC250_DP_PCON_CANCELLED;
    if (rc < 0) {
        (void)pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, 0u);
        return BC250_DP_PCON_IO_ERROR;
    }

    // 5. Enable HDMI link (DPCD 0x305A bit 7).
    rc = pconReadByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, &cfg1);
    if (rc == -2) return BC250_DP_PCON_CANCELLED;
    if (rc < 0) {
        (void)pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, 0u);
        return BC250_DP_PCON_IO_ERROR;
    }
    if (!(cfg1 & DP_PCON_ENABLE_SOURCE_CTL_MODE)) {
        (void)pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, 0u);
        return BC250_DP_PCON_IO_ERROR;
    }
    cfg1 = (uint8_t)(cfg1 | DP_PCON_ENABLE_HDMI_LINK);
    rc = pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, cfg1);
    if (rc == -2) return BC250_DP_PCON_CANCELLED;
    if (rc < 0) {
        (void)pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, 0u);
        return BC250_DP_PCON_IO_ERROR;
    }

    // 6. Wait for HDMI_TX_LINK_ACTIVE (0x303B bit 0) and inspect Post-FRL status (0x3036), max 500 ms.
    pollStart = io->NowUs(io->Context);
    for (;;) {
        rc = pconReadByte(io, r, DP_PCON_HDMI_TX_LINK_STATUS, &tx);
        if (rc == -2) return BC250_DP_PCON_CANCELLED;
        if (rc < 0) {
            (void)pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, 0u);
            return BC250_DP_PCON_IO_ERROR;
        }
        if (tx & DP_PCON_HDMI_TX_LINK_ACTIVE) break;
        if (io->NowUs(io->Context) - pollStart >= BC250_PCON_FRL_ACTIVE_TIMEOUT_US) {
            readLaneErrorsBestEffort(io, r);
            if (plan->TmdsFallbackAllowed) return tryTmdsFallback(io, r);
            (void)pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, 0u);
            return BC250_DP_PCON_ACTIVE_TIMEOUT;
        }
        io->DelayUs(io->Context, BC250_PCON_FRL_ACTIVE_STEP_US);
        r->WaitUs += BC250_PCON_FRL_ACTIVE_STEP_US;
    }

    rc = pconReadByte(io, r, DP_PCON_HDMI_POST_FRL_STATUS, &post);
    if (rc == -2) return BC250_DP_PCON_CANCELLED;
    if (rc < 0) {
        (void)pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, 0u);
        return BC250_DP_PCON_IO_ERROR;
    }
    if ((post & DP_PCON_HDMI_LINK_MODE) == DP_PCON_HDMI_MODE_FRL) {
        unsigned trained = decodeTrainedFrlGbps(post);
        r->LinkMode = 1u;
        r->TrainedFrlGbps = trained;
        if (trained >= plan->MinFrlGbps) return BC250_DP_PCON_OK;
    }

    // Trained rate fell short (or PCON dropped back to TMDS).
    readLaneErrorsBestEffort(io, r);
    if (plan->TmdsFallbackAllowed) return tryTmdsFallback(io, r);
    (void)pconWriteByte(io, r, DP_PCON_HDMI_LINK_CONFIG_1, 0u);
    return BC250_DP_PCON_FRL_INSUFFICIENT;
}

static enum BC250_DP_PCON_STATUS verifyAutonomous(const BC250_DP_PCON_IO *io,
    const BC250_PCON_PLAN *plan, BC250_DP_PCON_RESULT *r)
{
    uint8_t regAuto = 0u, tx = 0u, post = 0u;
    uint64_t pollStart;
    int rc;

    // Pure autonomous PCON: never write 0x305A/0x305B. Probe optional 0x303C best-effort.
    if (!io->Current(io->Context)) return BC250_DP_PCON_CANCELLED;
    r->Reads++;
    if (io->Read(io->Context, BC250_DP_PCON_REGULATED_AUTO_DPCD, &regAuto, 1u) == 0 &&
        (regAuto & BC250_DP_PCON_REGULATED_AUTO_SUPPORTED))
        r->RegulatedAutonomous = 1u;

    pollStart = io->NowUs(io->Context);
    for (;;) {
        unsigned trained;
        int ready = 1;
        rc = pconReadByte(io, r, DP_PCON_HDMI_TX_LINK_STATUS, &tx);
        if (rc == -2) return BC250_DP_PCON_CANCELLED;
        if (rc < 0) return BC250_DP_PCON_IO_ERROR;
        rc = pconReadByte(io, r, DP_PCON_HDMI_POST_FRL_STATUS, &post);
        if (rc == -2) return BC250_DP_PCON_CANCELLED;
        if (rc < 0) return BC250_DP_PCON_IO_ERROR;
        if (r->RegulatedAutonomous) {
            uint8_t lt = 0u;
            rc = pconReadByte(io, r, BC250_DP_PCON_REGULATED_AUTO_DPCD, &lt);
            if (rc == -2) return BC250_DP_PCON_CANCELLED;
            if (rc < 0) return BC250_DP_PCON_IO_ERROR;
            if ((lt & BC250_DP_PCON_FRL_LT_IN_PROGRESS) ||
                !(tx & DP_PCON_FRL_READY) ||
                !(post & BC250_DP_PCON_FRL_LT_FINISHED))
                ready = 0;
        }
        trained = decodeTrainedFrlGbps(post);
        if (ready && (tx & DP_PCON_HDMI_TX_LINK_ACTIVE)) {
            // AMD DC autonomous quirk: some autonomous PCONs report trained BW bits in 0x3036[6:1]
            // while clearing 0x3036[0] (FRL_MODE). Accept when HDMI_TX_LINK_ACTIVE and trained >= Min.
            if ((post & DP_PCON_HDMI_LINK_MODE) == DP_PCON_HDMI_MODE_FRL || trained > 0u) {
                r->LinkMode = 1u;
                r->TrainedFrlGbps = trained;
                if (trained >= plan->MinFrlGbps) {
                    r->AlreadyTrained = 1u;
                    return BC250_DP_PCON_OK;
                }
                readLaneErrorsBestEffort(io, r);
                return BC250_DP_PCON_FRL_INSUFFICIENT;
            }
            // Regulated autonomous PCON finished FRL LT and fell back to TMDS (trained == 0): fail immediately.
            if (r->RegulatedAutonomous) {
                readLaneErrorsBestEffort(io, r);
                return BC250_DP_PCON_FRL_INSUFFICIENT;
            }
        }
        if (io->NowUs(io->Context) - pollStart >= BC250_PCON_AUTO_TIMEOUT_US) {
            readLaneErrorsBestEffort(io, r);
            return BC250_DP_PCON_ACTIVE_TIMEOUT;
        }
        io->DelayUs(io->Context, BC250_PCON_AUTO_STEP_US);
        r->WaitUs += BC250_PCON_AUTO_STEP_US;
    }
}

enum BC250_DP_PCON_STATUS Bc250DpPconNegotiate(const BC250_DP_PCON_IO *io,
    const BC250_PCON_PLAN *plan, BC250_DP_PCON_RESULT *out)
{
    uint64_t t0;
    enum BC250_DP_PCON_STATUS st;
    if (!out) return BC250_DP_PCON_ARGUMENT;
    memset(out, 0, sizeof(*out));
    if (!pconIoValid(io) || !plan) {
        out->Status = BC250_DP_PCON_ARGUMENT;
        return BC250_DP_PCON_ARGUMENT;
    }
    if (plan->Mode != BC250_PCON_MODE_FRL) {
        out->Status = BC250_DP_PCON_OK;
        return BC250_DP_PCON_OK;
    }
    if (!Bc250PconFrlCodeFromGbps(plan->MinFrlGbps) ||
        !Bc250PconFrlCodeFromGbps(plan->MaxFrlGbps) ||
        plan->MinFrlGbps > plan->MaxFrlGbps)
    {
        out->Status = BC250_DP_PCON_ARGUMENT;
        return BC250_DP_PCON_ARGUMENT;
    }
    t0 = io->NowUs(io->Context);
    st = plan->SourceCtl ? negotiateSourceControlled(io, plan, out)
                         : verifyAutonomous(io, plan, out);
    out->ElapsedUs = io->NowUs(io->Context) - t0;
    out->Status = (unsigned)st;
    return st;
}

enum BC250_DP_PCON_STATUS Bc250DpPconSetColorConv(const BC250_DP_PCON_IO *io, unsigned colorConv)
{
    uint8_t ctrl1 = 0u, ctrl2 = 0u;
    int rc;
    if (!pconIoValid(io)) return BC250_DP_PCON_ARGUMENT;
    if (colorConv != BC250_PCON_COLOR_CONV_NONE &&
        colorConv != BC250_PCON_COLOR_CONV_BT709_420 &&
        colorConv != BC250_PCON_COLOR_CONV_BT2020_420)
        return BC250_DP_PCON_ARGUMENT;

    rc = pconReadByte(io, NULL, DP_PROTOCOL_CONVERTER_CONTROL_1, &ctrl1);
    if (rc == -2) return BC250_DP_PCON_CANCELLED;
    if (rc < 0) return BC250_DP_PCON_IO_ERROR;
    rc = pconReadByte(io, NULL, DP_PROTOCOL_CONVERTER_CONTROL_2, &ctrl2);
    if (rc == -2) return BC250_DP_PCON_CANCELLED;
    if (rc < 0) return BC250_DP_PCON_IO_ERROR;

    // Clear only YCbCr 4:2:0 enable (0x3051[0]) and RGB->YCbCr matrix bits (0x3052[6:4]);
    // never touch DSC encoder bits (0x3052[3:1]) or unrelated protocol converter bits.
    ctrl1 = (uint8_t)(ctrl1 & ~DP_CONVERSION_TO_YCBCR420_ENABLE);
    ctrl2 = (uint8_t)(ctrl2 & ~DP_CONVERSION_RGB_YCBCR_MASK);
    if (colorConv == BC250_PCON_COLOR_CONV_BT709_420) {
        ctrl1 = (uint8_t)(ctrl1 | DP_CONVERSION_TO_YCBCR420_ENABLE);
        ctrl2 = (uint8_t)(ctrl2 | DP_CONVERSION_BT709_RGB_YCBCR_ENABLE);
    } else if (colorConv == BC250_PCON_COLOR_CONV_BT2020_420) {
        ctrl1 = (uint8_t)(ctrl1 | DP_CONVERSION_TO_YCBCR420_ENABLE);
        ctrl2 = (uint8_t)(ctrl2 | DP_CONVERSION_BT2020_RGB_YCBCR_ENABLE);
    }
    if (colorConv == BC250_PCON_COLOR_CONV_NONE) {
        // When disabling conversion, clear enable bit (0x3051[0]) before clearing matrix bits (0x3052[6:4]).
        rc = pconWriteByte(io, NULL, DP_PROTOCOL_CONVERTER_CONTROL_1, ctrl1);
        if (rc == -2) return BC250_DP_PCON_CANCELLED;
        if (rc < 0) return BC250_DP_PCON_IO_ERROR;
        rc = pconWriteByte(io, NULL, DP_PROTOCOL_CONVERTER_CONTROL_2, ctrl2);
        if (rc == -2) return BC250_DP_PCON_CANCELLED;
        if (rc < 0) return BC250_DP_PCON_IO_ERROR;
    } else {
        // When enabling conversion, program matrix bits (0x3052[6:4]) before setting enable bit (0x3051[0]).
        rc = pconWriteByte(io, NULL, DP_PROTOCOL_CONVERTER_CONTROL_2, ctrl2);
        if (rc == -2) return BC250_DP_PCON_CANCELLED;
        if (rc < 0) return BC250_DP_PCON_IO_ERROR;
        rc = pconWriteByte(io, NULL, DP_PROTOCOL_CONVERTER_CONTROL_1, ctrl1);
        if (rc == -2) return BC250_DP_PCON_CANCELLED;
        if (rc < 0) return BC250_DP_PCON_IO_ERROR;
    }
    return BC250_DP_PCON_OK;
}

enum BC250_DP_PCON_STATUS Bc250DpPconReset(const BC250_DP_PCON_IO *io,
    int resetFrlConfig, int resetColorConv)
{
    enum BC250_DP_PCON_STATUS worst = BC250_DP_PCON_OK;
    if (!pconIoValid(io)) return BC250_DP_PCON_ARGUMENT;
    if (resetColorConv) {
        enum BC250_DP_PCON_STATUS st = Bc250DpPconSetColorConv(io, BC250_PCON_COLOR_CONV_NONE);
        if (st != BC250_DP_PCON_OK) worst = st;
    }
    if (resetFrlConfig) {
        int rc = pconWriteByte(io, NULL, DP_PCON_HDMI_LINK_CONFIG_1, 0u);
        if (rc == -2 && worst == BC250_DP_PCON_OK) worst = BC250_DP_PCON_CANCELLED;
        else if (rc < 0 && worst == BC250_DP_PCON_OK) worst = BC250_DP_PCON_IO_ERROR;
    }
    return worst;
}

enum BC250_DP_PCON_STATUS Bc250DpPconCheckActive(const BC250_DP_PCON_IO *io,
    unsigned minFrlGbps, unsigned *outTrainedGbps)
{
    uint8_t tx = 0u, post = 0u;
    unsigned trained;
    int rc;
    if (outTrainedGbps) *outTrainedGbps = 0u;
    if (!pconIoValid(io) || !Bc250PconFrlCodeFromGbps(minFrlGbps)) return BC250_DP_PCON_ARGUMENT;
    rc = pconReadByte(io, NULL, DP_PCON_HDMI_TX_LINK_STATUS, &tx);
    if (rc == -2) return BC250_DP_PCON_CANCELLED;
    if (rc < 0) return BC250_DP_PCON_IO_ERROR;
    if (!(tx & DP_PCON_HDMI_TX_LINK_ACTIVE)) return BC250_DP_PCON_ACTIVE_TIMEOUT;
    rc = pconReadByte(io, NULL, DP_PCON_HDMI_POST_FRL_STATUS, &post);
    if (rc == -2) return BC250_DP_PCON_CANCELLED;
    if (rc < 0) return BC250_DP_PCON_IO_ERROR;
    trained = decodeTrainedFrlGbps(post);
    if (outTrainedGbps) *outTrainedGbps = trained;
    if (((post & DP_PCON_HDMI_LINK_MODE) == DP_PCON_HDMI_MODE_FRL || trained > 0u) &&
        trained >= minFrlGbps)
        return BC250_DP_PCON_OK;
    return BC250_DP_PCON_FRL_INSUFFICIENT;
}
