/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Pure-C, WDK-free external HDMI transmitter bridge core for PlayStation 5 (Oberon).
 * Operates strictly through injected BC250_PS5_BRIDGE_IO callbacks with zero file-scope
 * mutable state and zero large kernel-stack buffers. */
#include "ps5_bridge.h"
#include <string.h>

#define PS5_WAIT_TIMEOUT_MS 200ul

/* ---- Internal I/O wrappers ---------------------------------------------------------------- */

static long Ps5DelayMs(BC250_PS5_BRIDGE_CORE* Core, unsigned long Ms)
{
    unsigned long budget = Core->Io.BudgetMs ? Core->Io.BudgetMs : BC250_PS5_DEFAULT_BUDGET_MS;
    if (Ms == 0ul) return BC250_DISP_STATUS_SUCCESS;
    if (Core->Io.SpentMs > budget || Ms > budget - Core->Io.SpentMs) {
        return BC250_DISP_STATUS_BUDGET;
    }
    Core->Io.SpentMs += Ms;
    if (Core->Io.DelayMs) {
        return Core->Io.DelayMs(Core->Io.Context, Ms);
    }
    return BC250_DISP_STATUS_SUCCESS;
}

static long Ps5WriteByte(BC250_PS5_BRIDGE_CORE* Core, unsigned short Reg, unsigned char Val)
{
    if (!Core->Io.RegWrite) return BC250_DISP_STATUS_NOT_SUPPORTED;
    return Core->Io.RegWrite(Core->Io.Context, Reg, &Val, 1ul);
}

static long Ps5WriteBytes(BC250_PS5_BRIDGE_CORE* Core, unsigned short Reg,
                          const unsigned char* Data, unsigned long Len)
{
    if (!Core->Io.RegWrite) return BC250_DISP_STATUS_NOT_SUPPORTED;
    return Core->Io.RegWrite(Core->Io.Context, Reg, Data, Len);
}

static long Ps5MaskByte(BC250_PS5_BRIDGE_CORE* Core, unsigned short Reg,
                        unsigned char Val, unsigned char Mask)
{
    if (!Core->Io.RegMask) return BC250_DISP_STATUS_NOT_SUPPORTED;
    return Core->Io.RegMask(Core->Io.Context, Reg, Val, Mask);
}

static long Ps5WaitByte(BC250_PS5_BRIDGE_CORE* Core, unsigned short Reg,
                        unsigned char Mask, int ExpectSet)
{
    if (!Core->Io.RegWait) return BC250_DISP_STATUS_NOT_SUPPORTED;
    return Core->Io.RegWait(Core->Io.Context, Reg, Mask, ExpectSet, PS5_WAIT_TIMEOUT_MS);
}

static long Ps5CtrlCmd(BC250_PS5_BRIDGE_CORE* Core, unsigned char OpCode, unsigned char Val)
{
    if (!Core->Io.CtrlCmd) return BC250_DISP_STATUS_SUCCESS;
    return Core->Io.CtrlCmd(Core->Io.Context, OpCode, Val);
}

static int Ps5DpChSwapValid(unsigned char Swap)
{
    unsigned char seen = 0u;
    unsigned char lane;
    if (Swap == 0xFFu) return 1;
    for (lane = 0u; lane < 4u; lane++) {
        unsigned char idx = (unsigned char)((Swap >> (lane * 2u)) & 0x03u);
        seen = (unsigned char)(seen | (unsigned char)(1u << idx));
    }
    return seen == 0x0Fu;
}

static int Ps5TimingStructValid(const BC250_TARGET_TIMING* t)
{
    unsigned long htotal, vtotal, hsyncStart;
    unsigned long long framePixels, vsyncPixels;
    if (!t) return 0;
    if (t->PixelClockKhz < 25000ul || t->PixelClockKhz > BC250_PS5_MAX_PIXEL_KHZ) return 0;
    if (t->HActive < 640ul || t->HActive > 3840ul) return 0;
    if (t->VActive < 480ul || t->VActive > 2160ul) return 0;
    if (t->HBlank == 0ul || t->HBlank > 4096ul) return 0;
    if (t->VBlank == 0ul || t->VBlank > 4096ul) return 0;
    if (t->HSyncOffset == 0ul || t->HSyncOffset >= t->HBlank) return 0;
    if (t->HSyncWidth == 0ul || t->HSyncWidth > t->HBlank - t->HSyncOffset) return 0;
    if (t->VSyncOffset == 0ul || t->VSyncOffset >= t->VBlank) return 0;
    if (t->VSyncWidth == 0ul || t->VSyncWidth > t->VBlank - t->VSyncOffset) return 0;
    if ((t->Flags & 0x80u) != 0u || (t->Flags & 0x18u) != 0x18u) return 0;

    htotal = t->HActive + t->HBlank;
    vtotal = t->VActive + t->VBlank;
    hsyncStart = t->HActive + t->HSyncOffset;
    if (htotal > 65535ul || vtotal > 65535ul) return 0;
    if (htotal - hsyncStart < 2ul) return 0;
    framePixels = (unsigned long long)htotal * (unsigned long long)vtotal;
    vsyncPixels = (unsigned long long)htotal * (unsigned long long)t->VSyncWidth;
    if (framePixels > 0x100000000ULL || vsyncPixels > 0x1000000ULL) return 0;
    return 1;
}

static int Ps5ClockClose(unsigned long ActualKhz, unsigned long RefKhz)
{
    unsigned long diff = (ActualKhz >= RefKhz) ? (ActualKhz - RefKhz) : (RefKhz - ActualKhz);
    return diff <= 10ul;
}

static int Ps5IsStock1440p60(const BC250_TARGET_TIMING* t)
{
    if (!t) return 0;
    if (t->HActive != 2560ul || t->VActive != 1440ul) return 0;
    return Ps5ClockClose(t->PixelClockKhz, 241500ul) || Ps5ClockClose(t->PixelClockKhz, 241700ul);
}

unsigned char Bc250Ps5MatchCtaVic(const BC250_TARGET_TIMING* Timing)
{
    unsigned long htotal, vtotal;
    if (!Timing) return 0u;
    htotal = Timing->HActive + Timing->HBlank;
    vtotal = Timing->VActive + Timing->VBlank;

    if (Timing->HActive == 1920ul && Timing->VActive == 1080ul &&
        htotal == 2200ul && vtotal == 1125ul) {
        if (Ps5ClockClose(Timing->PixelClockKhz, 148500ul) ||
            Ps5ClockClose(Timing->PixelClockKhz, 148352ul)) {
            return 16u;
        }
        if (Ps5ClockClose(Timing->PixelClockKhz, 297000ul)) {
            return 63u;
        }
    }
    if (Timing->HActive == 3840ul && Timing->VActive == 2160ul && vtotal == 2250ul) {
        if (htotal == 4400ul) {
            if (Ps5ClockClose(Timing->PixelClockKhz, 594000ul) ||
                Ps5ClockClose(Timing->PixelClockKhz, 593407ul)) {
                return 97u;
            }
            if (Ps5ClockClose(Timing->PixelClockKhz, 1188000ul)) {
                return 118u;
            }
        }
        if (htotal == 5280ul && Ps5ClockClose(Timing->PixelClockKhz, 1188000ul)) {
            return 117u;
        }
    }
    return 0u;
}

/* ---- Bridge hardware initialization sequences --------------------------------------------- */

static long Ps5InitFlava3(BC250_PS5_BRIDGE_CORE* Core)
{
    static const unsigned char ff6[6]  = { 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu };
    static const unsigned char ff8[8]  = { 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu };
    static const unsigned char ff2[2]  = { 0xFFu, 0xFFu };
    static const unsigned char r10f0[10] = {
        0xFFu, 0x07u, 0x00u, 0x0Fu, 0x00u, 0x56u, 0x00u, 0x00u, 0xD0u, 0x00u
    };
    static const unsigned char r6220[7] = { 0x40u, 0x00u, 0x80u, 0x00u, 0x00u, 0x01u, 0x02u };
    static const unsigned char r6028[2] = { 0x01u, 0x02u };
    static const unsigned char r6058[4] = { 0x01u, 0x02u, 0x03u, 0x04u };
    static const unsigned char r600c[2] = { 0x01u, 0x00u };
    static const unsigned char r7214[2] = { 0x00u, 0x00u };
    long st;

    st = Ps5CtrlCmd(Core, BC250_PS5_CTRL_HDCP_MODE, 0x03u);
    if (st < 0) return st;

    /* Interrupt and base setup */
    st = Ps5WriteByte(Core, 0x705Fu, 0x12u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x6004u, 0x80u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x6020u, 0x00u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x7007u, 0xFFu); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x100Cu, 0x01u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x6008u, 0xC0u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x6207u, 0x00u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x621Bu, 0x00u); if (st < 0) return st;
    st = Ps5WriteBytes(Core, 0x6080u, ff6, 6ul); if (st < 0) return st;
    st = Ps5WriteBytes(Core, 0x6090u, ff8, 8ul); if (st < 0) return st;
    st = Ps5WriteBytes(Core, 0x10E7u, ff8, 8ul); if (st < 0) return st;
    st = Ps5WriteBytes(Core, 0x10E9u, ff2, 2ul); if (st < 0) return st;
    st = Ps5WriteBytes(Core, 0x10F0u, r10f0, 10ul); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x7018u, (Core->Hw.TmdsPolarity == 1u) ? 0x02u : 0x00u); if (st < 0) return st;
    if (Core->Hw.TmdsChSwap == 1u && Core->Io.RegMask) {
        st = Ps5MaskByte(Core, 0x701Au, 0xB1u, 0xFFu); if (st < 0) return st;
    }

    /* DP receiver init */
    st = Ps5WriteByte(Core, 0x6A03u, 0x04u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x60A2u, 0xF1u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x60BFu, 0x03u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x60C0u, 0xEFu); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x60C3u, 0x4Du); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x60C7u, 0x85u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x60BFu, 0x04u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x60C7u, 0x84u); if (st < 0) return st;
    if (Core->Hw.DpPolarity != 0xFFu) {
        st = Ps5WriteByte(Core, 0x600Eu, (unsigned char)(Core->Hw.DpPolarity << 4)); if (st < 0) return st;
    }
    if (Core->Hw.DpChSwap != 0xFFu) {
        st = Ps5WriteByte(Core, 0x600Bu, Core->Hw.DpChSwap); if (st < 0) return st;
    }
    st = Ps5WriteBytes(Core, 0x6220u, r6220, 7ul); if (st < 0) return st;
    st = Ps5WriteBytes(Core, 0x6028u, r6028, 2ul); if (st < 0) return st;
    st = Ps5WriteBytes(Core, 0x6058u, r6058, 4ul); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x62AFu, 0x01u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x6207u, 0x00u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x621Bu, 0x00u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x60E0u, 0x1Eu); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x603Cu, 0x04u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x100Eu, 0x10u); if (st < 0) return st;
    st = Ps5DelayMs(Core, 2ul); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x6005u, 0x01u); if (st < 0) return st;
    st = Ps5DelayMs(Core, 2ul); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x6008u, 0x00u); if (st < 0) return st;

    /* VSync setup */
    st = Ps5WriteByte(Core, 0x1047u, 0x00u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x6064u, 0x01u); if (st < 0) return st;
    st = Ps5WriteBytes(Core, 0x600Cu, r600c, 2ul); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x6C07u, 0x00u); if (st < 0) return st;
    st = Ps5WriteBytes(Core, 0x7214u, r7214, 2ul); if (st < 0) return st;
    return BC250_DISP_STATUS_SUCCESS;
}

static long Ps5InitVerde(BC250_PS5_BRIDGE_CORE* Core)
{
    static const unsigned char r8000[4] = { 0x00u, 0x01u, 0x07u, 0x00u };
    long st;

    /* Preserve firmware picture by default when AllowVerdeModeset == 0. */
    if (!Core->Policy.AllowVerdeModeset) {
        return BC250_DISP_STATUS_SUCCESS;
    }
    st = Ps5MaskByte(Core, 0x0105u, 0x00u, 0x03u); if (st < 0) return st;
    st = Ps5MaskByte(Core, 0x0104u, 0x00u, 0x02u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x0400u, 0x00u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x3261u, 0x02u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x0011u, 0x03u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x0013u, 0xFFu); if (st < 0) return st;
    st = Ps5WriteBytes(Core, 0x8000u, r8000, 4ul); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x0108u, 0x80u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x9000u, 0x01u); if (st < 0) return st;
    st = Ps5CtrlCmd(Core, BC250_PS5_CTRL_OUTPUT_START, 0x00u); if (st < 0) return st;
    return BC250_DISP_STATUS_SUCCESS;
}

long Bc250Ps5BridgeInit(BC250_PS5_BRIDGE_CORE* Core, const BC250_PS5_BRIDGE_IO* Io,
                        const BC250_PS5_BRIDGE_POLICY* Policy)
{
    long st;
    BC250_PS5_BRIDGE_HW_INFO hw;

    if (!Core || !Io) return BC250_DISP_STATUS_INVALID;
    memset(Core, 0, sizeof(*Core));
    Core->Io = *Io;
    Core->Io.SpentMs = 0ul;
    Core->State = BC250_PS5_BRIDGE_UNINITIALIZED;

    if (Policy) {
        Core->Policy = *Policy;
    } else {
        Core->Policy.AllowFrl = 0;
        Core->Policy.AllowVerdeModeset = 0;
        Core->Policy.AllowExtendedModes = 1;
        Core->Policy.HpdDebounceSamples = 2;
        Core->Policy.HpdDebounceMs = 10ul;
    }
    if (Core->Policy.HpdDebounceSamples < 1) Core->Policy.HpdDebounceSamples = 2;
    if (Core->Policy.HpdDebounceSamples > 8) Core->Policy.HpdDebounceSamples = 8;

    /* Non-destructive probe: zero register writes before identity + wiring check pass. */
    if (!Core->Io.QueryCaps) {
        Core->LastError = BC250_DISP_STATUS_NOT_SUPPORTED;
        return BC250_DISP_STATUS_NOT_SUPPORTED;
    }
    memset(&hw, 0, sizeof(hw));
    st = Core->Io.QueryCaps(Core->Io.Context, &hw);
    if (st < 0) {
        Core->LastError = st;
        return st;
    }
    if ((hw.BridgeType != BC250_PS5_BRIDGE_TYPE_FLAVA3 &&
         hw.BridgeType != BC250_PS5_BRIDGE_TYPE_VERDE) ||
        hw.DigInstance > 1u) {
        Core->LastError = BC250_DISP_STATUS_MISMATCH;
        return BC250_DISP_STATUS_MISMATCH;
    }
    if ((hw.DpPolarity != 0xFFu && hw.DpPolarity > 0x0Fu) ||
        !Ps5DpChSwapValid(hw.DpChSwap)) {
        Core->LastError = BC250_DISP_STATUS_MISMATCH;
        return BC250_DISP_STATUS_MISMATCH;
    }
    Core->Hw = hw;
    if (!Policy && hw.BridgeType == BC250_PS5_BRIDGE_TYPE_VERDE) {
        Core->Policy.AllowExtendedModes = 0;
    }

    if (Core->Io.RegWrite) {
        switch (Core->Hw.BridgeType) {
        case BC250_PS5_BRIDGE_TYPE_FLAVA3:
            st = Ps5InitFlava3(Core);
            break;
        case BC250_PS5_BRIDGE_TYPE_VERDE:
            st = Ps5InitVerde(Core);
            break;
        case BC250_PS5_BRIDGE_TYPE_NONE:
        default:
            st = BC250_DISP_STATUS_MISMATCH;
            break;
        }
        if (st < 0) {
            Core->State = BC250_PS5_BRIDGE_FAULTED;
            Core->LastError = st;
            Core->BusErrors++;
            return st;
        }
    }

    Core->State = BC250_PS5_BRIDGE_PROBED;
    return BC250_DISP_STATUS_SUCCESS;
}

long Bc250Ps5BridgeReinit(BC250_PS5_BRIDGE_CORE* Core)
{
    BC250_PS5_BRIDGE_IO savedIo;
    BC250_PS5_BRIDGE_POLICY savedPolicy;
    int savedConnected;
    unsigned long savedGeneration;
    unsigned long savedBusErrors;
    unsigned long savedRollbacks;
    unsigned long savedEdidRetries;
    long savedLastError;
    long st;

    if (!Core) return BC250_DISP_STATUS_INVALID;
    savedIo = Core->Io;
    savedPolicy = Core->Policy;
    savedConnected = Core->Connected;
    savedGeneration = Core->Generation;
    savedBusErrors = Core->BusErrors;
    savedRollbacks = Core->Rollbacks;
    savedEdidRetries = Core->EdidRetries;
    savedLastError = Core->LastError;

    st = Bc250Ps5BridgeInit(Core, &savedIo, &savedPolicy);
    Core->Generation = savedGeneration;
    Core->BusErrors += savedBusErrors;
    Core->Rollbacks += savedRollbacks;
    Core->EdidRetries += savedEdidRetries;
    if (st >= 0) {
        Core->Connected = savedConnected;
        Core->LastError = savedLastError;
    } else {
        Core->Connected = 0;
        if (savedConnected) {
            Core->Generation++;
        }
    }
    return st;
}

void Bc250Ps5BridgeCleanup(BC250_PS5_BRIDGE_CORE* Core)
{
    if (!Core) return;
    if (Core->State == BC250_PS5_BRIDGE_ACTIVE) {
        if (Core->AudioConfigured && !Core->AudioMuted) {
            BC250_PS5_AUDIO_CONFIG muteCfg;
            memset(&muteCfg, 0, sizeof(muteCfg));
            muteCfg.Muted = 1;
            (void)Bc250Ps5BridgeConfigureAudio(Core, &muteCfg);
        }
        if (Core->ReprogrammedByDriver) {
            (void)Bc250Ps5BridgeBlankOutput(Core, 1);
        }
    }
    Core->State = BC250_PS5_BRIDGE_UNINITIALIZED;
    Core->HasActiveMode = 0;
    Core->HasPreviousMode = 0;
    Core->ReprogrammedByDriver = 0;
    memset(&Core->Io, 0, sizeof(Core->Io));
}

/* ---- EDID read, PS5 quirk normalization & CTA HF-VSDB scan -------------------------------- */

static void Ps5ScanCtaCaps(const unsigned char* Edid, unsigned long Length,
                           int* OutScdc, unsigned char* OutMaxFrl, int* OutYcbcr422,
                           unsigned long* InOutMaxTmdsKhz)
{
    unsigned long blocks = Length / BC250_EDID_BLOCK;
    unsigned long b;
    *OutScdc = 0;
    *OutMaxFrl = 0u;
    *OutYcbcr422 = 0;

    for (b = 1ul; b < blocks; b++) {
        const unsigned char* blk = Edid + b * BC250_EDID_BLOCK;
        unsigned long dtdStart, i;
        if (blk[0] != 0x02u) continue;
        if (blk[3] & 0x10u) *OutYcbcr422 = 1;
        dtdStart = blk[2];
        if (blk[1] < 3u || dtdStart < 4u || dtdStart > 127u) continue;
        for (i = 4ul; i < dtdStart; ) {
            unsigned long tag = blk[i] >> 5;
            unsigned long len = blk[i] & 0x1Fu;
            const unsigned char* p = blk + i + 1;
            if (i + 1ul + len > dtdStart) break;
            /* HDMI Forum VSDB: tag 3, IEEE OUI D8 5D C4 (0xC45DD8). */
            if (tag == 3ul && len >= 5ul &&
                p[0] == 0xD8u && p[1] == 0x5Du && p[2] == 0xC4u) {
                unsigned long tmdsCharKhz = (unsigned long)p[4] * 5000ul;
                int rateOver340 = (tmdsCharKhz > BC250_PS5_TMDS_SCDC_KHZ);
                if (tmdsCharKhz > *InOutMaxTmdsKhz) {
                    *InOutMaxTmdsKhz = tmdsCharKhz;
                }
                if (len >= 6ul) {
                    int scdcPresent = (p[5] & 0x80u) != 0u;
                    if (scdcPresent || rateOver340) {
                        *OutScdc = 1;
                    }
                } else if (rateOver340) {
                    *OutScdc = 1;
                }
                if (len >= 7ul) {
                    unsigned char frl = (unsigned char)((p[6] >> 4) & 0x0Fu);
                    if (frl <= 6u && frl > *OutMaxFrl) {
                        *OutMaxFrl = frl;
                    }
                }
            }
            i += 1ul + len;
        }
    }
}

static long Ps5PublishScratchEdid(BC250_PS5_BRIDGE_CORE* Core, unsigned long Length)
{
    unsigned long validBlocks, b, validLen, reason;
    int scdc = 0, y422 = 0;
    unsigned char maxFrl = 0u;

    if (Length < BC250_EDID_BLOCK) {
        return BC250_DISP_STATUS_INVALID;
    }
    if (Length > BC250_EDID_MAX_BYTES) {
        Length = BC250_EDID_MAX_BYTES;
    }
    validBlocks = Length / BC250_EDID_BLOCK;

    /* Exact PS5 firmware byte-0 quirk: 01 FF FF FF FF FF FF 00 -> 00 FF FF FF FF FF FF 00. */
    if (Core->EdidScratch[0] == 0x01u &&
        Core->EdidScratch[1] == 0xFFu && Core->EdidScratch[2] == 0xFFu &&
        Core->EdidScratch[3] == 0xFFu && Core->EdidScratch[4] == 0xFFu &&
        Core->EdidScratch[5] == 0xFFu && Core->EdidScratch[6] == 0xFFu &&
        Core->EdidScratch[7] == 0x00u) {
        unsigned long i;
        unsigned char sum = 0u;
        Core->EdidScratch[0] = 0x00u;
        for (i = 0ul; i < 127ul; i++) {
            sum = (unsigned char)(sum + Core->EdidScratch[i]);
        }
        Core->EdidScratch[127] = (unsigned char)(0u - sum);
    }

    /* Truncate to contiguous valid blocks (base block must pass checksum). */
    if (!Bc250EdidHeaderValid(Core->EdidScratch) || !Bc250EdidChecksumValid(Core->EdidScratch)) {
        return BC250_DISP_STATUS_MISMATCH;
    }
    for (b = 1ul; b < validBlocks; b++) {
        if (!Bc250EdidChecksumValid(Core->EdidScratch + b * BC250_EDID_BLOCK)) {
            validBlocks = b;
            break;
        }
    }
    validLen = validBlocks * BC250_EDID_BLOCK;

    reason = Bc250EdidParse(Core->EdidScratch, validLen, &Core->EdidScratchInfo);
    if (reason != BC250_EDID_OK && reason != BC250_EDID_EXTENSION_DROPPED) {
        return BC250_DISP_STATUS_MISMATCH;
    }

    Ps5ScanCtaCaps(Core->EdidScratch, validLen, &scdc, &maxFrl, &y422,
                   &Core->EdidScratchInfo.MaxTmdsClockKhz);

    memcpy(Core->EdidRaw, Core->EdidScratch, validLen);
    if (validLen < BC250_EDID_MAX_BYTES) {
        memset(Core->EdidRaw + validLen, 0, BC250_EDID_MAX_BYTES - validLen);
    }
    Core->EdidLength = validLen;
    Core->EdidInfo = Core->EdidScratchInfo;
    Core->SinkScdcScrambling = scdc;
    Core->SinkMaxFrlRate = maxFrl;
    Core->SinkSupports422 = y422;
    Core->EdidValid = 1;
    return BC250_DISP_STATUS_SUCCESS;
}

long Bc250Ps5BridgeIngestEdid(BC250_PS5_BRIDGE_CORE* Core, const unsigned char* RawBytes,
                              unsigned long Length)
{
    unsigned long copyLen;
    if (!Core || !RawBytes || Length < BC250_EDID_BLOCK) {
        return BC250_DISP_STATUS_INVALID;
    }
    copyLen = (Length > BC250_EDID_MAX_BYTES) ? BC250_EDID_MAX_BYTES : Length;
    copyLen = (copyLen / BC250_EDID_BLOCK) * BC250_EDID_BLOCK;
    memcpy(Core->EdidScratch, RawBytes, copyLen);
    return Ps5PublishScratchEdid(Core, copyLen);
}

static long Ps5ReadEdidBlock(BC250_PS5_BRIDGE_CORE* Core, unsigned long BlockIndex,
                             unsigned char* Dst128)
{
    unsigned char segment = (unsigned char)(BlockIndex / 2ul);
    unsigned char baseOffset = (unsigned char)((BlockIndex & 1ul) * 128ul);
    unsigned long chunk;
    long st;

    for (chunk = 0ul; chunk < 8ul; chunk++) {
        unsigned char offset = (unsigned char)(baseOffset + chunk * 16ul);
        unsigned long attempt;
        st = BC250_DISP_STATUS_DEVICE;
        for (attempt = 0ul; attempt < 3ul; attempt++) {
            if (segment > 0u) {
                st = Core->Io.I2cTransfer(Core->Io.Context, BC250_PS5_DDC_SEGMENT_ADDR,
                                          &segment, 1ul, NULL, 0ul);
                if (st != BC250_DISP_STATUS_SUCCESS) {
                    if (st != BC250_DISP_STATUS_DEVICE && st != BC250_DISP_STATUS_TIMEOUT) {
                        goto out;
                    }
                    if (attempt + 1ul < 3ul) {
                        long dst;
                        Core->EdidRetries++;
                        dst = Ps5DelayMs(Core, 5ul);
                        if (dst < 0) {
                            st = dst;
                            goto out;
                        }
                    }
                    continue;
                }
            }
            st = Core->Io.I2cTransfer(Core->Io.Context, BC250_PS5_DDC_EDID_ADDR,
                                      &offset, 1ul, Dst128 + chunk * 16ul, 16ul);
            if (st == BC250_DISP_STATUS_SUCCESS) break;
            if (st != BC250_DISP_STATUS_DEVICE && st != BC250_DISP_STATUS_TIMEOUT) {
                goto out;
            }
            if (attempt + 1ul < 3ul) {
                long dst;
                Core->EdidRetries++;
                dst = Ps5DelayMs(Core, 5ul);
                if (dst < 0) {
                    st = dst;
                    goto out;
                }
            }
        }
        if (st < 0) goto out;
    }
    st = BC250_DISP_STATUS_SUCCESS;

out:
    if (segment > 0u) {
        unsigned char zeroSeg = 0u;
        (void)Core->Io.I2cTransfer(Core->Io.Context, BC250_PS5_DDC_SEGMENT_ADDR,
                                   &zeroSeg, 1ul, NULL, 0ul);
    }
    return st;
}

long Bc250Ps5BridgeReadEdid(BC250_PS5_BRIDGE_CORE* Core, unsigned char* OutBuf,
                            unsigned long Capacity, unsigned long* OutBytes)
{
    unsigned long totalBlocks, b;
    long st;

    if (!Core) return BC250_DISP_STATUS_INVALID;
    if (OutBytes) *OutBytes = 0ul;
    if (!Core->Io.I2cTransfer) return BC250_DISP_STATUS_NOT_SUPPORTED;
    if (OutBuf && Capacity < BC250_EDID_BLOCK) return BC250_DISP_STATUS_INVALID;

    Core->Io.SpentMs = 0ul;

    /* Read base block 0 */
    st = Ps5ReadEdidBlock(Core, 0ul, Core->EdidScratch);
    if (st < 0) {
        Core->BusErrors++;
        Core->LastError = st;
        return st;
    }

    totalBlocks = 1ul + (unsigned long)Core->EdidScratch[126];
    if (totalBlocks > BC250_EDID_MAX_BLOCKS) {
        totalBlocks = BC250_EDID_MAX_BLOCKS;
    }

    for (b = 1ul; b < totalBlocks; b++) {
        unsigned char* dst = Core->EdidScratch + b * BC250_EDID_BLOCK;
        st = Ps5ReadEdidBlock(Core, b, dst);
        if (st < 0 || !Bc250EdidChecksumValid(dst)) {
            totalBlocks = b;
            break;
        }
    }

    st = Ps5PublishScratchEdid(Core, totalBlocks * BC250_EDID_BLOCK);
    if (st < 0) {
        Core->LastError = st;
        return st;
    }

    if (OutBuf) {
        unsigned long copyLen = (Core->EdidLength <= Capacity) ? Core->EdidLength : Capacity;
        memcpy(OutBuf, Core->EdidRaw, copyLen);
        if (OutBytes) *OutBytes = copyLen;
    } else if (OutBytes) {
        *OutBytes = Core->EdidLength;
    }
    return BC250_DISP_STATUS_SUCCESS;
}

/* ---- HPD debounce & state transitions ----------------------------------------------------- */

long Bc250Ps5BridgeQueryHpd(BC250_PS5_BRIDGE_CORE* Core, int* OutConnected,
                            BC250_PS5_HPD_EVENT* OutEvent)
{
    int samplesReq;
    int pass;
    int stableVal = -1;
    long st;

    if (!Core || !OutConnected || !OutEvent) return BC250_DISP_STATUS_INVALID;
    *OutConnected = Core->Connected;
    *OutEvent = BC250_PS5_HPD_UNCHANGED;

    if (!Core->Io.QueryHpd) return BC250_DISP_STATUS_NOT_SUPPORTED;
    Core->Io.SpentMs = 0ul;

    samplesReq = Core->Policy.HpdDebounceSamples;
    if (samplesReq < 1) samplesReq = 1;
    if (samplesReq > 8) samplesReq = 8;

    for (pass = 0; pass < 3; pass++) {
        int first = 0;
        int matched = 1;
        int s;
        for (s = 0; s < samplesReq; s++) {
            int cur = 0;
            st = Core->Io.QueryHpd(Core->Io.Context, &cur);
            if (st < 0) {
                Core->BusErrors++;
                Core->LastError = st;
                *OutConnected = 0;
                *OutEvent = BC250_PS5_HPD_UNCHANGED;
                return st;
            }
            cur = cur ? 1 : 0;
            if (s == 0) {
                first = cur;
            } else if (cur != first) {
                matched = 0;
                break;
            }
            if (s + 1 < samplesReq && Core->Policy.HpdDebounceMs > 0ul) {
                st = Ps5DelayMs(Core, Core->Policy.HpdDebounceMs);
                if (st < 0) return st;
            }
        }
        if (matched) {
            stableVal = first;
            break;
        }
    }

    if (stableVal < 0) {
        *OutConnected = Core->Connected;
        *OutEvent = BC250_PS5_HPD_UNCHANGED;
        return BC250_DISP_STATUS_BUSY;
    }

    if (!Core->Connected && stableVal == 1) {
        Core->Connected = 1;
        Core->Generation++;
        Core->RejectedCount = 0ul;
        *OutConnected = 1;
        *OutEvent = BC250_PS5_HPD_CONNECTED;
    } else if (Core->Connected && stableVal == 0) {
        Core->Connected = 0;
        Core->Generation++;
        Core->EdidValid = 0;
        Core->HasActiveMode = 0;
        Core->HasPreviousMode = 0;
        Core->ScramblingActive = 0;
        Core->RejectedCount = 0ul;
        Core->AudioConfigured = 0;
        *OutConnected = 0;
        *OutEvent = BC250_PS5_HPD_DISCONNECTED;
    } else {
        *OutConnected = Core->Connected;
        *OutEvent = BC250_PS5_HPD_UNCHANGED;
    }
    return BC250_DISP_STATUS_SUCCESS;
}

/* ---- Mode planning & admission ------------------------------------------------------------ */

static int Ps5ModeIsRejected(const BC250_PS5_BRIDGE_CORE* Core, const BC250_TARGET_TIMING* Timing)
{
    unsigned long i;
    for (i = 0ul; i < Core->RejectedCount && i < BC250_PS5_MAX_REJECTED_MODES; i++) {
        if (Bc250TargetTimingEqual(&Core->RejectedModes[i], Timing)) {
            return 1;
        }
    }
    return 0;
}

static void Ps5AddRejectedMode(BC250_PS5_BRIDGE_CORE* Core, const BC250_TARGET_TIMING* Timing)
{
    if (Ps5ModeIsRejected(Core, Timing)) return;
    if (Core->RejectedCount < BC250_PS5_MAX_REJECTED_MODES) {
        Core->RejectedModes[Core->RejectedCount++] = *Timing;
    }
}

long Bc250Ps5BridgePrepareMode(const BC250_PS5_BRIDGE_CORE* Core, const BC250_TARGET_TIMING* Timing,
                               BC250_PS5_MODE_PLAN* OutPlan)
{
    unsigned char vic;
    int isStock1440;
    int isStockMode;
    BC250_PS5_MODE_PLAN plan;

    if (!Core || !Timing || !OutPlan) return BC250_DISP_STATUS_INVALID;
    if (Core->State == BC250_PS5_BRIDGE_UNINITIALIZED || Core->State == BC250_PS5_BRIDGE_FAULTED) {
        return BC250_DISP_STATUS_INVALID;
    }
    if (!Ps5TimingStructValid(Timing)) {
        return BC250_DISP_STATUS_INVALID;
    }
    if (Ps5ModeIsRejected(Core, Timing)) {
        return BC250_DISP_STATUS_NOT_SUPPORTED;
    }

    memset(&plan, 0, sizeof(plan));
    plan.Timing = *Timing;
    vic = Bc250Ps5MatchCtaVic(Timing);
    isStock1440 = Ps5IsStock1440p60(Timing);
    isStockMode = (vic == 16u || vic == 63u || vic == 97u || isStock1440);

    /* FRL Admission: > 600 MHz or VIC 117/118 (4K@100 / 4K@120). */
    if (Timing->PixelClockKhz > BC250_PS5_TMDS_MAX_KHZ || vic == 117u || vic == 118u) {
        unsigned long bpc = 0ul;
        if (Core->Hw.BridgeType != BC250_PS5_BRIDGE_TYPE_FLAVA3 ||
            !Core->Policy.AllowFrl ||
            Core->Hw.MaxFrlRate < 4u ||
            Core->SinkMaxFrlRate < 4u ||
            !Core->SinkSupports422) {
            return BC250_DISP_STATUS_NOT_SUPPORTED;
        }
        /* Internal DP HBR3 x4 payload ceiling: 25.92 Gbps = 25,920,000 kbit/s. */
        if ((unsigned long long)Timing->PixelClockKhz * 10ULL * 2ULL <= 25920000ULL) {
            bpc = 10ul;
        } else if ((unsigned long long)Timing->PixelClockKhz * 8ULL * 2ULL <= 25920000ULL) {
            bpc = 8ul;
        } else {
            return BC250_DISP_STATUS_NOT_SUPPORTED;
        }
        plan.Transport = BC250_PS5_TRANSPORT_FRL;
        plan.ColorFormat = BC250_PS5_COLOR_YCBCR_422;
        plan.BitsPerComponent = bpc;
        plan.CtaVic = vic;
        plan.BridgeSelector = (vic == 117u) ? 10u : ((vic == 118u) ? 11u : 0x05u);
        plan.ManualTiming = (vic == 117u || vic == 118u) ? 0 : 1;
        plan.Scrambling = 0;
        plan.Bt2020 = 0;
        *OutPlan = plan;
        return BC250_DISP_STATUS_SUCCESS;
    }

    /* TMDS Admission (25,000 .. 600,000 kHz). */
    switch (Core->Hw.BridgeType) {
    case BC250_PS5_BRIDGE_TYPE_VERDE:
        if (!Core->Policy.AllowVerdeModeset) {
            return BC250_DISP_STATUS_NOT_SUPPORTED;
        }
        if (!isStockMode && !Core->Policy.AllowExtendedModes) {
            return BC250_DISP_STATUS_NOT_SUPPORTED;
        }
        plan.Transport = BC250_PS5_TRANSPORT_TMDS;
        plan.ColorFormat = BC250_PS5_COLOR_RGB_FULL;
        plan.BitsPerComponent = 8ul;
        plan.CtaVic = vic;
        plan.BridgeSelector = isStock1440 ? 0x04u : (vic ? vic : 0x05u);
        plan.ManualTiming = isStockMode ? 0 : 1;
        plan.Scrambling = (Timing->PixelClockKhz > BC250_PS5_TMDS_SCDC_KHZ) ? 1 : 0;
        plan.Bt2020 = 0;
        *OutPlan = plan;
        return BC250_DISP_STATUS_SUCCESS;

    case BC250_PS5_BRIDGE_TYPE_FLAVA3:
        if (Core->EdidValid) {
            unsigned long sinkMaxTmds = Core->EdidInfo.MaxTmdsClockKhz
                                            ? Core->EdidInfo.MaxTmdsClockKhz
                                            : 165000ul;
            if (Timing->PixelClockKhz > sinkMaxTmds) {
                return BC250_DISP_STATUS_NOT_SUPPORTED;
            }
        } else if (!isStockMode) {
            if (Timing->PixelClockKhz > 165000ul) {
                return BC250_DISP_STATUS_NOT_SUPPORTED;
            }
        }
        if (Timing->PixelClockKhz > BC250_PS5_TMDS_SCDC_KHZ) {
            if (!Core->SinkScdcScrambling) {
                return BC250_DISP_STATUS_NOT_SUPPORTED;
            }
            plan.Scrambling = 1;
        }
        if (!isStockMode) {
            /* Non-stock manual modes require AllowExtendedModes and PHSYNC | NVSYNC (0x02 / ~0x04). */
            if (!Core->Policy.AllowExtendedModes || (Timing->Flags & 0x06u) != 0x02u) {
                return BC250_DISP_STATUS_NOT_SUPPORTED;
            }
            plan.ManualTiming = 1;
            plan.BridgeSelector = 0x05u;
        } else {
            plan.ManualTiming = 0;
            plan.BridgeSelector = isStock1440 ? 0x04u : vic;
        }
        plan.Transport = BC250_PS5_TRANSPORT_TMDS;
        plan.ColorFormat = BC250_PS5_COLOR_RGB_FULL;
        plan.BitsPerComponent = 8ul;
        plan.CtaVic = vic;
        plan.Bt2020 = 0;
        *OutPlan = plan;
        return BC250_DISP_STATUS_SUCCESS;

    case BC250_PS5_BRIDGE_TYPE_NONE:
    default:
        return BC250_DISP_STATUS_NOT_SUPPORTED;
    }
}

/* ---- Mode programming sequences & atomic rollback ----------------------------------------- */

static unsigned char Ps5ColorCode(BC250_PS5_COLOR_FORMAT Fmt)
{
    switch (Fmt) {
    case BC250_PS5_COLOR_RGB_FULL:    return 0x08u;
    case BC250_PS5_COLOR_RGB_LIMITED: return 0x0Au;
    case BC250_PS5_COLOR_YCBCR_422:   return 0x04u;
    case BC250_PS5_COLOR_YCBCR_444:   return 0x06u;
    case BC250_PS5_COLOR_YCBCR_420:   return 0x04u;
    default:                          return 0x08u;
    }
}

static long Ps5ApplyFlava3Tmds(BC250_PS5_BRIDGE_CORE* Core, const BC250_PS5_MODE_PLAN* Plan)
{
    static const unsigned char r6224[2] = { 0x00u, 0x01u };
    static const unsigned char r1050[4] = { 0x00u, 0x00u, 0x00u, 0x00u };
    static const unsigned char r600c[2] = { 0x01u, 0x00u };
    static const unsigned char r6c00[3] = { 0x1Eu, 0x84u, 0x00u };
    static const unsigned char r68a0[2] = { 0x96u, 0x04u };
    static const unsigned char scdcTrigger[4] = { 0xA8u, 0x20u, 0x00u, 0x80u };
    unsigned char selBuf[2];
    unsigned char preset[6];
    unsigned char colorBuf[2];
    unsigned char colorCode;
    unsigned char aviTrigger;
    long st;

    /* Step A: Pre-config & DP HBR3 x4 link training */
    st = Ps5WriteBytes(Core, 0x6224u, r6224, 2ul); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x1047u, 0x00u); if (st < 0) return st;
    st = Ps5WriteBytes(Core, 0x1050u, r1050, 4ul); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x7215u, 0x00u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x7077u, 0x00u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x7079u, 0x80u); if (st < 0) return st;

    st = Ps5WriteBytes(Core, 0x600Cu, r600c, 2ul); if (st < 0) return st;
    st = Ps5WriteBytes(Core, 0x6C00u, r6c00, 3ul); if (st < 0) return st;
    st = Ps5MaskByte(Core, 0x6005u, 0x01u, 0x01u); if (st < 0) return st;
    st = Ps5DelayMs(Core, 2ul); if (st < 0) return st;
    st = Ps5MaskByte(Core, 0x6006u, 0x04u, 0x04u); if (st < 0) return st;
    st = Ps5DelayMs(Core, 2ul); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x6A03u, 0x47u); if (st < 0) return st;
    st = Ps5DelayMs(Core, 10ul); if (st < 0) return st;
    st = Ps5WaitByte(Core, 0x60F8u, 0xFFu, 1); if (st < 0) return st;
    st = Ps5WaitByte(Core, 0x60F9u, 0x01u, 1); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x6A01u, 0x4Du); if (st < 0) return st;
    st = Ps5WaitByte(Core, 0x60F9u, 0x1Au, 1); if (st < 0) return st;
    st = Ps5WaitByte(Core, 0x6083u, 0x02u, 1); if (st < 0) return st;

    /* Step B: Basic video & colorimetry */
    st = Ps5MaskByte(Core, 0x7021u, 0x00u, 0xF0u); if (st < 0) return st;
    st = Ps5DelayMs(Core, 500ul); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x100Cu, 0x01u); if (st < 0) return st;
    st = Ps5WriteBytes(Core, 0x68A0u, r68a0, 2ul); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x7005u, 0x80u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x7019u, 0x00u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x7009u, 0x00u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x7040u, 0x42u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x7225u, 0x28u); if (st < 0) return st;

    selBuf[0] = Plan->BridgeSelector;
    selBuf[1] = 0x00u;
    st = Ps5WriteBytes(Core, 0x7227u, selBuf, 2ul); if (st < 0) return st;

    memset(preset, 0, sizeof(preset));
    if (Plan->CtaVic == 16u || Plan->CtaVic == 63u) {
        preset[0] = Plan->CtaVic;
        preset[1] = Plan->CtaVic;
    } else if (Plan->BridgeSelector == 0x04u) {
        preset[5] = 0xFBu;
    }
    st = Ps5WriteBytes(Core, 0x7070u, preset, 6ul); if (st < 0) return st;

    st = Ps5WriteByte(Core, 0x70C0u, 0xDCu); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x621Bu, 0x00u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x629Au, 0x00u); if (st < 0) return st;
    colorCode = Ps5ColorCode(Plan->ColorFormat);
    colorBuf[0] = colorCode;
    colorBuf[1] = colorCode;
    st = Ps5WriteBytes(Core, 0x70C4u, colorBuf, 2ul); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x70C2u, 0x00u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x70FEu, 0x02u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x70C3u, 0x00u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x7018u, (Core->Hw.TmdsPolarity == 1u) ? 0x02u : 0x00u); if (st < 0) return st;
    if (Core->Hw.TmdsChSwap == 1u) {
        st = Ps5MaskByte(Core, 0x701Au, 0xB1u, 0xFFu); if (st < 0) return st;
    }
    st = Ps5WriteByte(Core, 0x10E7u, 0xFFu); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x7202u, 0x20u); if (st < 0) return st;

    if (Plan->ManualTiming) {
        unsigned long htotal = Plan->Timing.HActive + Plan->Timing.HBlank;
        unsigned long vtotal = Plan->Timing.VActive + Plan->Timing.VBlank;
        unsigned long hstart = (Plan->Timing.HBlank - Plan->Timing.HSyncOffset) - 2ul;
        unsigned long vstart = (Plan->Timing.VBlank - Plan->Timing.VSyncOffset) + 1ul;
        unsigned long width = Plan->Timing.HActive - 1ul;
        unsigned long height = Plan->Timing.VActive - 1ul;
        unsigned long htotalM1 = htotal - 1ul;
        unsigned long hsyncM1 = Plan->Timing.HSyncWidth - 1ul;
        unsigned long frameM1 = (unsigned long)((unsigned long long)htotal * (unsigned long long)vtotal - 1ULL);
        unsigned long vsyncM1 = (unsigned long)((unsigned long long)htotal * (unsigned long long)Plan->Timing.VSyncWidth - 1ULL);
        unsigned long clockMhz = Plan->Timing.PixelClockKhz / 1000ul;
        unsigned char r7042[8];
        unsigned char r7063[11];
        unsigned char r7078[2];

        r7042[0] = (unsigned char)(hstart & 0xFFul);
        r7042[1] = (unsigned char)((hstart >> 8) & 0xFFul);
        r7042[2] = (unsigned char)(vstart & 0xFFul);
        r7042[3] = (unsigned char)((vstart >> 8) & 0xFFul);
        r7042[4] = (unsigned char)(width & 0xFFul);
        r7042[5] = (unsigned char)((width >> 8) & 0xFFul);
        r7042[6] = (unsigned char)(height & 0xFFul);
        r7042[7] = (unsigned char)((height >> 8) & 0xFFul);
        st = Ps5WriteBytes(Core, 0x7042u, r7042, 8ul); if (st < 0) return st;
        st = Ps5WriteByte(Core, 0x704Fu, 0x12u); if (st < 0) return st;

        r7063[0]  = (unsigned char)(htotalM1 & 0xFFul);
        r7063[1]  = (unsigned char)((htotalM1 >> 8) & 0xFFul);
        r7063[2]  = (unsigned char)(hsyncM1 & 0xFFul);
        r7063[3]  = (unsigned char)((hsyncM1 >> 8) & 0xFFul);
        r7063[4]  = (unsigned char)(frameM1 & 0xFFu);
        r7063[5]  = (unsigned char)((frameM1 >> 8) & 0xFFu);
        r7063[6]  = (unsigned char)((frameM1 >> 16) & 0xFFu);
        r7063[7]  = (unsigned char)((frameM1 >> 24) & 0xFFu);
        r7063[8]  = (unsigned char)(vsyncM1 & 0xFFu);
        r7063[9]  = (unsigned char)((vsyncM1 >> 8) & 0xFFu);
        r7063[10] = (unsigned char)((vsyncM1 >> 16) & 0xFFu);
        st = Ps5WriteBytes(Core, 0x7063u, r7063, 11ul); if (st < 0) return st;

        r7078[0] = (unsigned char)(clockMhz & 0xFFul);
        r7078[1] = (unsigned char)(0x80u | ((clockMhz >> 8) & 0x07u));
        st = Ps5WriteBytes(Core, 0x7078u, r7078, 2ul); if (st < 0) return st;
    }

    if (Plan->CtaVic == 97u) {
        st = Ps5WriteByte(Core, 0x7072u, 0x01u); if (st < 0) return st;
        st = Ps5WriteByte(Core, 0x7074u, 0x07u); if (st < 0) return st;
        st = Ps5WriteByte(Core, 0x7206u, 0x80u); if (st < 0) return st;
        st = Ps5WriteByte(Core, 0x7203u, 0x60u); if (st < 0) return st;
        st = Ps5WriteByte(Core, 0x7011u, 0xFFu); if (st < 0) return st;
    } else {
        st = Ps5WriteByte(Core, 0x7203u, 0x60u); if (st < 0) return st;
        st = Ps5WriteByte(Core, 0x7011u, 0xD5u); if (st < 0) return st;
    }
    st = Ps5WaitByte(Core, 0x7011u, 0xFFu, 0); if (st < 0) return st;

    /* Step C: AVI InfoFrame, scrambling / SCDC, unmute */
    st = Ps5WaitByte(Core, 0x10E7u, 0x80u, 1); if (st < 0) return st;
    if (Plan->CtaVic == 97u) {
        st = Ps5MaskByte(Core, 0x7227u, 97u, 0xFFu); if (st < 0) return st;
    }
    {
        int fullRange = (Plan->ColorFormat == BC250_PS5_COLOR_RGB_FULL);
        st = Ps5MaskByte(Core, 0x7226u, fullRange ? 0x08u : 0x04u, 0x0Cu); if (st < 0) return st;
        st = Ps5MaskByte(Core, 0x7228u, fullRange ? 0x40u : 0x00u, 0xC0u); if (st < 0) return st;
        st = Ps5MaskByte(Core, 0x7225u, Plan->Bt2020 ? 0xC0u : 0x00u, 0xC0u); if (st < 0) return st;
        st = Ps5MaskByte(Core, 0x7226u, Plan->Bt2020 ? 0x60u : 0x00u, 0x70u); if (st < 0) return st;
    }

    aviTrigger = Plan->ManualTiming ? 0x41u : 0x40u;
    st = Ps5WriteByte(Core, 0x7204u, aviTrigger); if (st < 0) return st;
    st = Ps5WaitByte(Core, 0x7204u, aviTrigger, 0); if (st < 0) return st;

    st = Ps5WriteByte(Core, 0x7019u, Plan->Scrambling ? 0x01u : 0x00u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x7419u, 0x05u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x740Au, 0xFFu); if (st < 0) return st;
    st = Ps5WaitByte(Core, 0x740Au, 0xFFu, 0); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x7404u, 0x00u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x7A88u, 0xFFu); if (st < 0) return st;
    st = Ps5WaitByte(Core, 0x7A84u, 0x01u, 0); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x7A8Bu, 0x05u); if (st < 0) return st;

    if (Plan->Scrambling || Core->ScramblingActive) {
        st = Ps5WriteByte(Core, 0x7C00u, Plan->Scrambling ? 0x03u : 0x00u); if (st < 0) return st;
        st = Ps5WriteBytes(Core, 0x7A80u, scdcTrigger, 4ul); if (st < 0) return st;
        st = Ps5WaitByte(Core, 0x7A84u, 0x01u, 0); if (st < 0) return st;
    }
    Core->ScramblingActive = Plan->Scrambling ? 1 : 0;

    /* Enable PHY output */
    st = Ps5WriteByte(Core, 0x7021u, 0xFFu); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x700Au, 0x02u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x705Fu, 0x80u); if (st < 0) return st;
    st = Ps5DelayMs(Core, 10ul); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x7A8Bu, 0x00u); if (st < 0) return st;
    st = Ps5CtrlCmd(Core, BC250_PS5_CTRL_OUTPUT_START, 0x01u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x705Fu, 0x00u); if (st < 0) return st;
    return BC250_DISP_STATUS_SUCCESS;
}

static long Ps5ApplyVerdeTmds(BC250_PS5_BRIDGE_CORE* Core, const BC250_PS5_MODE_PLAN* Plan)
{
    static const unsigned char r9003[7] = { 0x1Eu, 0x04u, 0x01u, 0x01u, 0x00u, 0x00u, 0x00u };
    static const unsigned char r9810[7] = { 0x00u, 0x79u, 0x00u, 0x02u, 0x0Bu, 0x00u, 0x00u };
    unsigned char avi[18];
    unsigned short reg;
    long st;

    if (!Core->Policy.AllowVerdeModeset) return BC250_DISP_STATUS_NOT_SUPPORTED;
    st = Ps5MaskByte(Core, 0x0105u, 0x00u, 0x40u); if (st < 0) return st;
    if (Plan->BridgeSelector == 0x04u) {
        st = Ps5WriteByte(Core, 0x0400u, 0x03u); if (st < 0) return st;
    }
    st = Ps5WriteBytes(Core, 0x9003u, r9003, 7ul); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x4002u, 0x03u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x9002u, 0x01u); if (st < 0) return st;
    st = Ps5WaitByte(Core, 0x4001u, 0x02u, 1); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x0011u, 0x01u); if (st < 0) return st;

    st = Ps5WriteByte(Core, 0x9200u, 0x00u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x9800u, 0x00u); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x33B3u, 0x1Au); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x9831u, 0x80u); if (st < 0) return st;
    st = Ps5WriteBytes(Core, 0x9810u, r9810, 7ul); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x9830u, 0x01u); if (st < 0) return st;
    st = Ps5MaskByte(Core, 0x0108u, 0x11u, 0x17u); if (st < 0) return st;
    st = Ps5WaitByte(Core, 0x0013u, 0x40u, 1); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x0013u, 0x40u); if (st < 0) return st;

    memset(avi, 0, sizeof(avi));
    avi[0] = 0x82u; /* CTA-861 AVI InfoFrame type */
    avi[1] = 0x02u; /* version 2 */
    avi[2] = 0x0Du; /* length 13 */
    avi[4] = 0x10u; /* active format info present, RGB */
    avi[5] = 0x28u; /* 16:9 aspect */
    avi[6] = 0x08u; /* RGB full range */
    avi[7] = Plan->CtaVic;
    st = Ps5WriteBytes(Core, 0x3058u, avi, 18ul); if (st < 0) return st;
    st = Ps5WriteByte(Core, 0x300Au, 0x01u); if (st < 0) return st;
    for (reg = 0x300Cu; reg <= 0x3011u; reg++) {
        st = Ps5WaitByte(Core, reg, 0xFFu, 0); if (st < 0) return st;
    }
    st = Ps5WaitByte(Core, 0x0013u, 0x80u, 1); if (st < 0) return st;
    st = Ps5MaskByte(Core, 0x0105u, 0x01u, 0x03u); if (st < 0) return st;
    st = Ps5CtrlCmd(Core, BC250_PS5_CTRL_OUTPUT_START, 0x01u); if (st < 0) return st;
    return BC250_DISP_STATUS_SUCCESS;
}

static long Ps5ApplyPlanOnce(BC250_PS5_BRIDGE_CORE* Core, const BC250_PS5_MODE_PLAN* Plan)
{
    Core->Io.SpentMs = 0ul;
    switch (Core->Hw.BridgeType) {
    case BC250_PS5_BRIDGE_TYPE_FLAVA3:
        if (Plan->Transport == BC250_PS5_TRANSPORT_TMDS) {
            return Ps5ApplyFlava3Tmds(Core, Plan);
        }
        return BC250_DISP_STATUS_NOT_SUPPORTED;
    case BC250_PS5_BRIDGE_TYPE_VERDE:
        if (Plan->Transport == BC250_PS5_TRANSPORT_TMDS && Plan->BitsPerComponent == 8ul) {
            return Ps5ApplyVerdeTmds(Core, Plan);
        }
        return BC250_DISP_STATUS_NOT_SUPPORTED;
    case BC250_PS5_BRIDGE_TYPE_NONE:
    default:
        return BC250_DISP_STATUS_NOT_SUPPORTED;
    }
}

long Bc250Ps5BridgeApplyMode(BC250_PS5_BRIDGE_CORE* Core, const BC250_PS5_MODE_PLAN* Plan)
{
    BC250_PS5_MODE_PLAN checkPlan;
    long st;
    int hadActive;

    if (!Core || !Plan) return BC250_DISP_STATUS_INVALID;
    if (!Core->Io.RegWrite || !Core->Io.RegMask || !Core->Io.RegWait) {
        return BC250_DISP_STATUS_NOT_SUPPORTED;
    }

    /* Enforce bridge-specific bit-depth and transport constraints before touching hardware. */
    if (Core->Hw.BridgeType == BC250_PS5_BRIDGE_TYPE_VERDE &&
        (Plan->BitsPerComponent != 8ul || Plan->Transport != BC250_PS5_TRANSPORT_TMDS)) {
        return BC250_DISP_STATUS_NOT_SUPPORTED;
    }
    if (Plan->Transport == BC250_PS5_TRANSPORT_FRL && !Core->Policy.AllowFrl) {
        return BC250_DISP_STATUS_NOT_SUPPORTED;
    }

    st = Bc250Ps5BridgePrepareMode(Core, &Plan->Timing, &checkPlan);
    if (st < 0) return st;
    if (Plan->Transport != checkPlan.Transport ||
        Plan->Scrambling != checkPlan.Scrambling ||
        Plan->ManualTiming != checkPlan.ManualTiming ||
        Plan->BridgeSelector != checkPlan.BridgeSelector ||
        Plan->CtaVic != checkPlan.CtaVic) {
        return BC250_DISP_STATUS_INVALID;
    }

    hadActive = Core->HasActiveMode;
    st = Ps5ApplyPlanOnce(Core, Plan);
    if (st == BC250_DISP_STATUS_SUCCESS) {
        if (hadActive) {
            Core->PreviousMode = Core->ActiveMode;
            Core->HasPreviousMode = 1;
        }
        Core->ActiveMode = *Plan;
        Core->HasActiveMode = 1;
        Core->ReprogrammedByDriver = 1;
        Core->State = BC250_PS5_BRIDGE_ACTIVE;
        return BC250_DISP_STATUS_SUCCESS;
    }

    /* Deterministic failure rollback: blank immediately, record rejected mode, replay prior once. */
    Core->BusErrors++;
    Core->LastError = st;
    (void)Bc250Ps5BridgeBlankOutput(Core, 1);
    Ps5AddRejectedMode(Core, &Plan->Timing);

    if (hadActive) {
        long rbSt;
        Core->PreviousMode = Core->ActiveMode;
        Core->HasPreviousMode = 1;
        Core->Rollbacks++;
        rbSt = Ps5ApplyPlanOnce(Core, &Core->PreviousMode);
        if (rbSt == BC250_DISP_STATUS_SUCCESS) {
            Core->ActiveMode = Core->PreviousMode;
            Core->HasActiveMode = 1;
            Core->State = BC250_PS5_BRIDGE_ACTIVE;
            return st;
        }
        (void)Bc250Ps5BridgeBlankOutput(Core, 1);
    }

    Core->HasActiveMode = 0;
    Core->State = BC250_PS5_BRIDGE_FAULTED;
    return st;
}

/* ---- Output blanking ---------------------------------------------------------------------- */

long Bc250Ps5BridgeBlankOutput(BC250_PS5_BRIDGE_CORE* Core, int Blank)
{
    long st;
    if (!Core) return BC250_DISP_STATUS_INVALID;
    switch (Core->Hw.BridgeType) {
    case BC250_PS5_BRIDGE_TYPE_FLAVA3:
        if (!Core->Io.RegWrite) return BC250_DISP_STATUS_NOT_SUPPORTED;
        st = Ps5WriteByte(Core, 0x705Fu, Blank ? 0x80u : 0x00u);
        break;
    case BC250_PS5_BRIDGE_TYPE_VERDE:
        if (!Core->Io.RegMask) return BC250_DISP_STATUS_NOT_SUPPORTED;
        st = Ps5MaskByte(Core, 0x0105u, Blank ? 0x00u : 0x01u, 0x03u);
        break;
    case BC250_PS5_BRIDGE_TYPE_NONE:
    default:
        return BC250_DISP_STATUS_NOT_SUPPORTED;
    }
    if (st < 0) {
        Core->BusErrors++;
        Core->LastError = st;
        return st;
    }
    Core->State = Blank ? BC250_PS5_BRIDGE_BLANKED : BC250_PS5_BRIDGE_ACTIVE;
    return BC250_DISP_STATUS_SUCCESS;
}

/* ---- Audio helpers & bridge audio configuration ------------------------------------------- */

unsigned long Bc250Ps5BridgeDpAudioN(const BC250_PS5_BRIDGE_CORE* Core)
{
    if (Core && Core->Hw.BridgeType == BC250_PS5_BRIDGE_TYPE_FLAVA3) {
        return BC250_DPAUDIO_AUD_N_FLAVA3;
    }
    return BC250_DPAUDIO_AUD_N_DEFAULT;
}

typedef struct _PS5_ACR_ENTRY {
    unsigned long SampleRateHz;
    unsigned long PixelClockKhz;
    unsigned long N;
    unsigned long Cts;
} PS5_ACR_ENTRY;

static const PS5_ACR_ENTRY g_Ps5AcrTable[] = {
    /* 32 kHz */
    { 32000ul,  25175ul,  4576ul,  28125ul },
    { 32000ul,  25200ul,  4096ul,  25200ul },
    { 32000ul,  74176ul, 11648ul, 210937ul },
    { 32000ul,  74250ul,  4096ul,  74250ul },
    { 32000ul, 148352ul, 11648ul, 421875ul },
    { 32000ul, 148500ul,  4096ul, 148500ul },
    { 32000ul, 296703ul,  5824ul, 421875ul },
    { 32000ul, 297000ul,  4096ul, 297000ul },
    { 32000ul, 593407ul,  5824ul, 843750ul },
    { 32000ul, 594000ul,  4096ul, 594000ul },
    /* 44.1 kHz */
    { 44100ul,  25175ul,  7007ul,  31250ul },
    { 44100ul,  25200ul,  6272ul,  28000ul },
    { 44100ul,  74176ul, 17836ul, 234375ul },
    { 44100ul,  74250ul,  6272ul,  82500ul },
    { 44100ul, 148352ul,  8918ul, 234375ul },
    { 44100ul, 148500ul,  6272ul, 165000ul },
    { 44100ul, 296703ul,  4459ul, 234375ul },
    { 44100ul, 297000ul,  6272ul, 330000ul },
    { 44100ul, 593407ul,  8918ul, 937500ul },
    { 44100ul, 594000ul,  6272ul, 660000ul },
    /* 48 kHz */
    { 48000ul,  25175ul,  6864ul,  28125ul },
    { 48000ul,  25200ul,  6144ul,  25200ul },
    { 48000ul,  74176ul, 11648ul, 140625ul },
    { 48000ul,  74250ul,  6144ul,  74250ul },
    { 48000ul, 148352ul,  5824ul, 140625ul },
    { 48000ul, 148500ul,  6144ul, 148500ul },
    { 48000ul, 296703ul,  5824ul, 281250ul },
    { 48000ul, 297000ul,  6144ul, 297000ul },
    { 48000ul, 593407ul,  5824ul, 562500ul },
    { 48000ul, 594000ul,  6144ul, 594000ul }
};

static int Ps5RateSupported(unsigned long RateHz)
{
    return RateHz == 32000ul || RateHz == 44100ul || RateHz == 48000ul ||
           RateHz == 88200ul || RateHz == 96000ul || RateHz == 176400ul || RateHz == 192000ul;
}

static int Ps5BitsSupported(unsigned long Bits)
{
    return Bits == 16ul || Bits == 20ul || Bits == 24ul;
}

static unsigned char Ps5Iec60958SampleRateCode(unsigned long SampleRateHz)
{
    switch (SampleRateHz) {
    case 44100ul:  return 0x00u;
    case 48000ul:  return 0x02u;
    case 32000ul:  return 0x03u;
    case 88200ul:  return 0x08u;
    case 96000ul:  return 0x0Au;
    case 176400ul: return 0x0Cu;
    case 192000ul: return 0x0Eu;
    default:       return 0x02u;
    }
}

static unsigned char Ps5Iec60958WordLengthCode(unsigned long BitsPerSample)
{
    switch (BitsPerSample) {
    case 16ul: return 0x02u; /* IEC 60958-3: 16-bit sample (20-bit max) */
    case 20ul: return 0x0Au; /* IEC 60958-3: 20-bit sample (20-bit max) */
    case 24ul: return 0x0Bu; /* IEC 60958-3: 24-bit sample (24-bit max) */
    default:   return 0x02u;
    }
}

long Bc250Ps5BridgeComputeAudioAcr(const BC250_PS5_BRIDGE_CORE* Core, unsigned long Channels,
                                   unsigned long SampleRateHz, unsigned long BitsPerSample,
                                   unsigned long PixelClockKhz, BC250_PS5_AUDIO_ACR* OutAcr)
{
    static const unsigned char caMap[7] = { 0x00u, 0x02u, 0x03u, 0x09u, 0x0Bu, 0x11u, 0x13u };
    unsigned long i;
    int found = 0;

    if (!OutAcr) return BC250_DISP_STATUS_INVALID;
    if (Channels < 2ul || Channels > 8ul) return BC250_DISP_STATUS_INVALID;
    if (!Ps5RateSupported(SampleRateHz) || !Ps5BitsSupported(BitsPerSample)) {
        return BC250_DISP_STATUS_INVALID;
    }
    if (PixelClockKhz < 25000ul || PixelClockKhz > BC250_PS5_MAX_PIXEL_KHZ) {
        return BC250_DISP_STATUS_INVALID;
    }

    memset(OutAcr, 0, sizeof(*OutAcr));
    OutAcr->DpAudN = Bc250Ps5BridgeDpAudioN(Core);
    OutAcr->SpeakerCa = caMap[Channels - 2ul];
    OutAcr->ChannelCount = (unsigned char)Channels;

    for (i = 0ul; i < (unsigned long)(sizeof(g_Ps5AcrTable) / sizeof(g_Ps5AcrTable[0])); i++) {
        if (g_Ps5AcrTable[i].SampleRateHz == SampleRateHz &&
            Ps5ClockClose(PixelClockKhz, g_Ps5AcrTable[i].PixelClockKhz)) {
            OutAcr->AcrN = g_Ps5AcrTable[i].N;
            OutAcr->AcrCts = g_Ps5AcrTable[i].Cts;
            found = 1;
            break;
        }
    }

    if (!found) {
        unsigned long long denom = 128ULL * (unsigned long long)SampleRateHz;
        unsigned long long n = denom / 1000ULL;
        unsigned long long cts = ((unsigned long long)PixelClockKhz * 1000ULL * n + (denom / 2ULL)) / denom;
        OutAcr->AcrN = (unsigned long)n;
        OutAcr->AcrCts = (unsigned long)cts;
    }
    return BC250_DISP_STATUS_SUCCESS;
}

long Bc250Ps5BridgeConfigureAudio(BC250_PS5_BRIDGE_CORE* Core, const BC250_PS5_AUDIO_CONFIG* Cfg)
{
    BC250_PS5_AUDIO_ACR acr;
    unsigned char srCode;
    unsigned char wlCode;
    long st;

    if (!Core || !Cfg) return BC250_DISP_STATUS_INVALID;
    Core->Io.SpentMs = 0ul;

    if (Cfg->Muted) {
        switch (Core->Hw.BridgeType) {
        case BC250_PS5_BRIDGE_TYPE_FLAVA3:
            if (!Core->Io.RegMask) return BC250_DISP_STATUS_NOT_SUPPORTED;
            st = Ps5MaskByte(Core, 0x70A8u, 0x04u, 0x04u);
            break;
        case BC250_PS5_BRIDGE_TYPE_VERDE:
            if (!Core->Io.RegWrite && !Core->Io.CtrlCmd) return BC250_DISP_STATUS_NOT_SUPPORTED;
            st = Ps5CtrlCmd(Core, BC250_PS5_CTRL_AUDIO_MUTE, 0x01u);
            break;
        case BC250_PS5_BRIDGE_TYPE_NONE:
        default:
            return BC250_DISP_STATUS_NOT_SUPPORTED;
        }
        if (st < 0) {
            Core->BusErrors++;
            Core->LastError = st;
            return st;
        }
        Core->AudioMuted = 1;
        return BC250_DISP_STATUS_SUCCESS;
    }

    st = Bc250Ps5BridgeComputeAudioAcr(Core, Cfg->Channels, Cfg->SampleRateHz,
                                       Cfg->BitsPerSample, Cfg->PixelClockKhz, &acr);
    if (st < 0) return st;
    if (!Core->Io.RegWrite || !Core->Io.RegMask || !Core->Io.RegWait) {
        return BC250_DISP_STATUS_NOT_SUPPORTED;
    }
    srCode = Ps5Iec60958SampleRateCode(Cfg->SampleRateHz);
    wlCode = Ps5Iec60958WordLengthCode(Cfg->BitsPerSample);

    switch (Core->Hw.BridgeType) {
    case BC250_PS5_BRIDGE_TYPE_FLAVA3:
        /* Audio FIFO and routing */
        st = Ps5WriteByte(Core, 0x62A0u, 0x06u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x62A7u, 0x13u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x62ACu, 0x82u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x62CBu, 0x02u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x62CBu, 0x03u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x62CBu, 0x00u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x70ADu, 0x00u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x70AFu, 0x07u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x70A9u, 0x5Eu); if (st < 0) goto fail;
        st = Ps5MaskByte(Core, 0x70AFu, 0x06u, 0x06u); if (st < 0) goto fail;
        st = Ps5MaskByte(Core, 0x70B3u, srCode, 0x0Fu); if (st < 0) goto fail;
        st = Ps5MaskByte(Core, 0x70AEu, 0x80u, 0xE0u); if (st < 0) goto fail;
        st = Ps5MaskByte(Core, 0x70AEu, (unsigned char)(Cfg->Channels - 1ul), 0x07u); if (st < 0) goto fail;
        st = Ps5MaskByte(Core, 0x70ACu, 0x01u, 0x21u); if (st < 0) goto fail;
        st = Ps5MaskByte(Core, 0x70ABu, 0x81u, 0x89u); if (st < 0) goto fail;
        st = Ps5MaskByte(Core, 0x70A9u, 0x08u, 0x08u); if (st < 0) goto fail;

        /* IEC 60958 and Audio InfoFrame */
        st = Ps5WriteByte(Core, 0x70B0u, 0x00u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x70B1u, 0x79u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x70B3u, srCode); if (st < 0) goto fail;
        st = Ps5MaskByte(Core, 0x70B4u, wlCode, 0x0Fu); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x70B5u, 0x00u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x70B6u, 0x00u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x10E7u, 0xFFu); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x7011u, 0xA2u); if (st < 0) goto fail;
        st = Ps5WaitByte(Core, 0x10E7u, 0xA2u, 1); if (st < 0) goto fail;
        st = Ps5MaskByte(Core, 0x7267u, acr.SpeakerCa, 0xFFu); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x7204u, 0x10u); if (st < 0) goto fail;
        st = Ps5WaitByte(Core, 0x7204u, 0x10u, 0); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x10E7u, 0xFFu); if (st < 0) goto fail;
        st = Ps5MaskByte(Core, 0x7203u, 0x10u, 0x10u); if (st < 0) goto fail;
        st = Ps5DelayMs(Core, 30ul); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x70A8u, 0xC0u); if (st < 0) goto fail;
        break;

    case BC250_PS5_BRIDGE_TYPE_VERDE:
        if (!Core->Policy.AllowVerdeModeset) {
            return BC250_DISP_STATUS_NOT_SUPPORTED;
        }
        st = Ps5WriteByte(Core, 0x0102u, 0x01u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x00F1u, 0x01u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x00F2u, 0x00u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x0016u, 0x01u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x9800u, 0x00u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x9831u, 0x80u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x307Au, acr.SpeakerCa); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x3000u, 0x01u); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x3005u, (unsigned char)(Cfg->Channels - 1ul)); if (st < 0) goto fail;
        st = Ps5WriteByte(Core, 0x300Au, 0x01u); if (st < 0) goto fail;
        st = Ps5WaitByte(Core, 0x0013u, 0x80u, 1); if (st < 0) goto fail;
        st = Ps5CtrlCmd(Core, BC250_PS5_CTRL_AUDIO_MUTE, 0x00u); if (st < 0) goto fail;
        break;

    case BC250_PS5_BRIDGE_TYPE_NONE:
    default:
        return BC250_DISP_STATUS_NOT_SUPPORTED;
    }

    Core->LastAudio = acr;
    Core->AudioConfigured = 1;
    Core->AudioMuted = 0;
    return BC250_DISP_STATUS_SUCCESS;

fail:
    Core->BusErrors++;
    Core->LastError = st;
    return st;
}
