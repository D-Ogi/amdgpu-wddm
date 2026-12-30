/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The monitor's EDID and the desktop source modes: see edid.h. Plain C, no WDK header, no CRT call, so that the
// miniport and driver\kmd\test\edid_test.c compile the same file.
//
// The byte layout follows the published VESA E-EDID 1.4, CTA-861, and VESA DisplayID 1.2/2.0 standards. No AMD code is
// involved: amdgpu hands the EDID to the DRM core, and this parser is our own, checked against the lab monitor's EDID
// that amdgpu read in the E03 trace (evidence/linux/2026-09-21-E03-init-trace/amdgpu-events.txt) and against
// hand-built samples.
#include "edid.h"

static const unsigned char g_Header[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };

int Bc250EdidHeaderValid(const unsigned char* Block)
{
    unsigned long i;
    for (i = 0; i < 8; i++)
        if (Block[i] != g_Header[i]) return 0;
    return 1;
}

int Bc250EdidChecksumValid(const unsigned char* Block)
{
    unsigned long i;
    unsigned char sum = 0;
    for (i = 0; i < BC250_EDID_BLOCK; i++) sum = (unsigned char)(sum + Block[i]);
    return sum == 0;
}

unsigned long Bc250EdidTotalBytes(const unsigned char* Base)
{
    unsigned long blocks = 1ul + Base[126];
    if (blocks > BC250_EDID_MAX_BLOCKS) blocks = BC250_EDID_MAX_BLOCKS;
    return blocks * BC250_EDID_BLOCK;
}

const char* Bc250EdidReasonText(unsigned long Reason)
{
    switch (Reason) {
    case BC250_EDID_OK: return "ok";
    case BC250_EDID_EXTENSION_DROPPED: return "base block ok, an extension dropped";
    case BC250_EDID_SHORT: return "shorter than one block";
    case BC250_EDID_HEADER: return "bad header";
    case BC250_EDID_CHECKSUM: return "bad base block checksum";
    case BC250_EDID_VERSION: return "not EDID version 1";
    default: return "?";
    }
}

static void AddMode(BC250_EDID_INFO* Info, unsigned long Width, unsigned long Height, unsigned long RefreshHz,
                    unsigned long Source)
{
    unsigned long i;
    if (Width == 0 || Height == 0) return;
    for (i = 0; i < Info->ModeCount; i++) {
        BC250_EDID_MODE* m = &Info->Modes[i];
        if (m->Width == Width && m->Height == Height && m->RefreshHz == RefreshHz) { m->Source |= Source; return; }
    }
    if (Info->ModeCount >= BC250_EDID_MAX_MODES) return;
    Info->Modes[Info->ModeCount].Width = Width;
    Info->Modes[Info->ModeCount].Height = Height;
    Info->Modes[Info->ModeCount].RefreshHz = RefreshHz;
    Info->Modes[Info->ModeCount].Source = Source;
    Info->ModeCount++;
}

// An 18-byte detailed timing descriptor (pixel clock not 0).
static void DecodeDtd(const unsigned char* d, BC250_EDID_TIMING* t)
{
    t->PixelClock10Khz = (unsigned long)d[0] | ((unsigned long)d[1] << 8);
    t->HActive = (unsigned long)d[2] | (((unsigned long)d[4] & 0xF0u) << 4);
    t->HBlank = (unsigned long)d[3] | (((unsigned long)d[4] & 0x0Fu) << 8);
    t->VActive = (unsigned long)d[5] | (((unsigned long)d[7] & 0xF0u) << 4);
    t->VBlank = (unsigned long)d[6] | (((unsigned long)d[7] & 0x0Fu) << 8);
    t->HSyncOffset = (unsigned long)d[8] | (((unsigned long)d[11] & 0xC0u) << 2);
    t->HSyncWidth = (unsigned long)d[9] | (((unsigned long)d[11] & 0x30u) << 4);
    t->VSyncOffset = ((unsigned long)d[10] >> 4) | (((unsigned long)d[11] & 0x0Cu) << 2);
    t->VSyncWidth = ((unsigned long)d[10] & 0x0Fu) | (((unsigned long)d[11] & 0x03u) << 4);
    t->Flags = d[17];
}

int Bc250TargetTimingValid(const BC250_TARGET_TIMING* t)
{
    // Progressive RGB8 scope up to 8192x8192 (matching OPTC and DML active/blanking bounds; callers pass
    // maxWidth and maxHeight to Bc250EdidTargetList* to enforce per-IP ceilings). Restrict components before
    // every addition so totals never overflow; EDID is external input, including when a host client supplies a fixture.
    return t && t->PixelClockKhz >= 25000 && t->PixelClockKhz <= BC250_TARGET_MAX_PIXEL_KHZ &&
        t->HActive >= 640 && t->HActive <= 8192 && t->VActive >= 480 && t->VActive <= 8192 &&
        t->HBlank && t->HBlank <= 8192 && t->VBlank && t->VBlank <= 8192 &&
        t->HSyncOffset && t->HSyncOffset < t->HBlank &&
        t->HSyncWidth && t->HSyncWidth <= t->HBlank-t->HSyncOffset &&
        t->VSyncOffset && t->VSyncOffset < t->VBlank &&
        t->VSyncWidth && t->VSyncWidth <= t->VBlank-t->VSyncOffset &&
        !(t->Flags & 0x80u) && (t->Flags & 0x18u)==0x18u;
}

int Bc250TargetTimingEqual(const BC250_TARGET_TIMING* a, const BC250_TARGET_TIMING* b)
{
    return a->PixelClockKhz==b->PixelClockKhz && a->HActive==b->HActive && a->HBlank==b->HBlank &&
        a->HSyncOffset==b->HSyncOffset && a->HSyncWidth==b->HSyncWidth &&
        a->VActive==b->VActive && a->VBlank==b->VBlank && a->VSyncOffset==b->VSyncOffset &&
        a->VSyncWidth==b->VSyncWidth && (a->Flags & 0x9eu)==(b->Flags & 0x9eu);
}

unsigned long Bc250TargetRefreshMilliHz(const BC250_TARGET_TIMING* t)
{
    unsigned long long total;
    if (!Bc250TargetTimingValid(t)) return 0;
    total=(unsigned long long)(t->HActive+t->HBlank)*(t->VActive+t->VBlank);
    return (unsigned long)(((unsigned long long)t->PixelClockKhz*1000000ull+total/2)/total);
}

// dxgkrnl knows a target mode only by its video signal: display.c's ConnectorSignal derives it from the clock and
// the active and total sizes. Two timings that differ only in sync placement or polarity are one mode there, and
// the second pfnAddMode fails with STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET (BD-189: the Lenovo LT2452pwC lists VIC 31,
// 1080p50 with HSync offset 528, and a DTD of 1080p50 with offset 16; no VidPN could be committed). The first such
// timing stays, in the parse order: base block DTDs, then per CTA block its SVDs, then its DTDs.
static int SameSignal(const BC250_TARGET_TIMING* a, const BC250_TARGET_TIMING* b)
{
    return a->PixelClockKhz==b->PixelClockKhz && a->HActive==b->HActive && a->HBlank==b->HBlank &&
        a->VActive==b->VActive && a->VBlank==b->VBlank;
}

static void AddTarget(BC250_EDID_INFO* info, const BC250_TARGET_TIMING* t)
{
    unsigned long i;
    if (!Bc250TargetTimingValid(t)) return;
    for (i=0;i<info->TargetCount;++i)
        if (SameSignal(t,&info->Targets[i])) return;
    if (info->TargetCount<BC250_EDID_MAX_MODES) info->Targets[info->TargetCount++]=*t;
}

static unsigned long TargetListFiltered(const BC250_EDID_INFO* info, unsigned long clockLimit,
    unsigned long maxWidth, unsigned long maxHeight, BC250_TARGET_TIMING* out, unsigned long capacity,
    int clampTmds)
{
    unsigned long i,n=0;
    if (!info || !out || !clockLimit ||
        (info->Reason!=BC250_EDID_OK && info->Reason!=BC250_EDID_EXTENSION_DROPPED)) return 0;
    if (clampTmds && info->Hdmi && info->MaxTmdsClockKhz && info->MaxTmdsClockKhz<clockLimit)
        clockLimit=info->MaxTmdsClockKhz;
    for (i=0;i<info->TargetCount && i<BC250_EDID_MAX_MODES && n<capacity;++i) {
        const BC250_TARGET_TIMING* t=&info->Targets[i];
        if (Bc250TargetTimingValid(t) && t->PixelClockKhz<=clockLimit &&
            t->HActive<=maxWidth && t->VActive<=maxHeight) out[n++]=*t;
    }
    return n;
}

unsigned long Bc250EdidTargetList(const BC250_EDID_INFO* info, unsigned long clockLimit,
    unsigned long maxWidth, unsigned long maxHeight, BC250_TARGET_TIMING* out, unsigned long capacity)
{
    return TargetListFiltered(info, clockLimit, maxWidth, maxHeight, out, capacity, 1);
}

unsigned long Bc250EdidTargetListUnclamped(const BC250_EDID_INFO* info, unsigned long clockLimit,
    unsigned long maxWidth, unsigned long maxHeight, BC250_TARGET_TIMING* out, unsigned long capacity)
{
    return TargetListFiltered(info, clockLimit, maxWidth, maxHeight, out, capacity, 0);
}

static unsigned long RefreshMilliHz(const BC250_EDID_TIMING* t)
{
    unsigned long long total = (unsigned long long)(t->HActive + t->HBlank) * (t->VActive + t->VBlank);
    if (total == 0) return 0;
    return (unsigned long)(((unsigned long long)t->PixelClock10Khz * 10000ull * 1000ull + total / 2) / total);
}

static void AddDtd(BC250_EDID_INFO* Info, const unsigned char* d, int First)
{
    BC250_EDID_TIMING t;
    BC250_TARGET_TIMING target;
    unsigned long milli;
    DecodeDtd(d, &t);
    if (t.Flags & 0x80u) return;                // interlaced: not a desktop size this driver offers
    target.PixelClockKhz=t.PixelClock10Khz*10;
    target.HActive=t.HActive;target.HBlank=t.HBlank;target.HSyncOffset=t.HSyncOffset;target.HSyncWidth=t.HSyncWidth;
    target.VActive=t.VActive;target.VBlank=t.VBlank;target.VSyncOffset=t.VSyncOffset;target.VSyncWidth=t.VSyncWidth;
    target.Flags=t.Flags;
    AddTarget(Info,&target);
    milli = RefreshMilliHz(&t);
    AddMode(Info, t.HActive, t.VActive, (milli + 500) / 1000, BC250_MODE_SRC_DTD);
    if (First && !Info->HasPreferred) {
        Info->HasPreferred = 1;
        Info->Preferred = t;
        Info->PreferredRefreshMilliHz = milli;
    }
}

// A display descriptor's 13 text bytes: up to the first LF, trailing blanks cut, non-printing bytes as '?'.
static void CopyText(const unsigned char* Text, char* Out)
{
    unsigned long n = 0, i;
    for (i = 0; i < BC250_EDID_NAME_CHARS && Text[i] != 0x0A && Text[i] != 0; i++)
        Out[n++] = (Text[i] >= 0x20 && Text[i] < 0x7F) ? (char)Text[i] : '?';
    while (n > 0 && Out[n - 1] == ' ') n--;
    Out[n] = 0;
}

static void ParseDescriptor(BC250_EDID_INFO* Info, const unsigned char* d)
{
    if (d[0] != 0 || d[1] != 0 || d[2] != 0) return;
    switch (d[3]) {
    case 0xFC:                                  // monitor name
        if (!Info->HasName) { CopyText(d + 5, Info->Name); Info->HasName = Info->Name[0] != 0; }
        break;
    case 0xFD:                                  // range limits (VESA E-EDID 1.4 Table 3.24 byte 4 offset flags)
        Info->HasRange = 1;
        Info->MinVHz = d[5]; Info->MaxVHz = d[6]; Info->MinHKhz = d[7]; Info->MaxHKhz = d[8];
        if (Info->Version == 1 && Info->Revision >= 4) {
            unsigned char vOff = (unsigned char)(d[4] & 0x03u);
            unsigned char hOff = (unsigned char)((d[4] >> 2) & 0x03u);
            if (vOff == 2u) Info->MaxVHz += 255ul;
            else if (vOff == 3u) { Info->MinVHz += 255ul; Info->MaxVHz += 255ul; }
            if (hOff == 2u) Info->MaxHKhz += 255ul;
            else if (hOff == 3u) { Info->MinHKhz += 255ul; Info->MaxHKhz += 255ul; }
            if (d[10] == 0x01u) Info->RangeLimitsOnly = 1;
        }
        Info->MaxPixelClockMhz = (unsigned long)d[9] * 10ul;
        break;
    default:                                    // the serial string (0xFF) and the rest are not used
        break;
    }
}

// VESA established timings I and II (bytes 35 and 36) and the manufacturer's timing bit of byte 37, in bit order
// from bit 7 of byte 35. 1024x768 at 87 Hz is interlaced and left out (width 0).
static const unsigned short g_Established[17][3] = {
    { 720, 400, 70 }, { 720, 400, 88 }, { 640, 480, 60 }, { 640, 480, 67 }, { 640, 480, 72 }, { 640, 480, 75 },
    { 800, 600, 56 }, { 800, 600, 60 }, { 800, 600, 72 }, { 800, 600, 75 }, { 832, 624, 75 }, { 0, 0, 0 },
    { 1024, 768, 60 }, { 1024, 768, 70 }, { 1024, 768, 75 }, { 1280, 1024, 75 }, { 1152, 870, 75 } };

// A standard timing pair (bytes 38-53, and the 0xFA descriptor which this parser does not read). 0x01 0x01 and
// 0x00 0x00 are unused slots.
static void AddStandard(BC250_EDID_INFO* Info, unsigned char b0, unsigned char b1)
{
    unsigned long w, h;
    if ((b0 == 0x01 && b1 == 0x01) || b0 == 0x00) return;
    w = ((unsigned long)b0 + 31ul) * 8ul;
    switch (b1 >> 6) {
    case 0: h = (Info->Version == 1 && Info->Revision < 3) ? w : w * 10ul / 16ul; break;     // 1:1 before 1.3, 16:10
    case 1: h = w * 3ul / 4ul; break;                                                       // 4:3
    case 2: h = w * 4ul / 5ul; break;                                                       // 5:4
    default: h = w * 9ul / 16ul; break;                                                     // 16:9
    }
    AddMode(Info, w, h, (unsigned long)(b1 & 0x3Fu) + 60ul, BC250_MODE_SRC_STD);
}

// CTA-861 video identification codes of progressive, square-pixel formats: VIC, width, height, refresh. Codes that
// are interlaced, pixel-repeated or non-square (720x480, 720x576) are not listed and are skipped.
static const unsigned short g_Vic[][4] = {
    { 1, 640, 480, 60 }, { 4, 1280, 720, 60 }, { 16, 1920, 1080, 60 }, { 19, 1280, 720, 50 }, { 31, 1920, 1080, 50 },
    { 32, 1920, 1080, 24 }, { 33, 1920, 1080, 25 }, { 34, 1920, 1080, 30 }, { 60, 1280, 720, 24 },
    { 61, 1280, 720, 25 }, { 62, 1280, 720, 30 }, { 63, 1920, 1080, 120 }, { 64, 1920, 1080, 100 },
    { 93, 3840, 2160, 24 }, { 94, 3840, 2160, 25 }, { 95, 3840, 2160, 30 }, { 96, 3840, 2160, 50 },
    { 97, 3840, 2160, 60 }, { 98, 4096, 2160, 24 }, { 99, 4096, 2160, 25 }, { 100, 4096, 2160, 30 },
    { 101, 4096, 2160, 50 }, { 102, 4096, 2160, 60 }, { 121, 5120, 2160, 24 }, { 122, 5120, 2160, 25 },
    { 123, 5120, 2160, 30 }, { 124, 5120, 2160, 48 }, { 125, 5120, 2160, 50 }, { 126, 5120, 2160, 60 } };

static const struct { unsigned long Vic; BC250_TARGET_TIMING Timing; } g_CtaTargetModes[] = {
#include "../shim/cta_target_modes.inc"
};

static void AddVic(BC250_EDID_INFO* Info, unsigned long Vic)
{
    unsigned long i;
    for (i=0;i<sizeof(g_CtaTargetModes)/sizeof(g_CtaTargetModes[0]);++i)
        if (g_CtaTargetModes[i].Vic==Vic) { AddTarget(Info,&g_CtaTargetModes[i].Timing);break; }
    for (i = 0; i < sizeof(g_Vic) / sizeof(g_Vic[0]); i++)
        if (g_Vic[i][0] == Vic) { AddMode(Info, g_Vic[i][1], g_Vic[i][2], g_Vic[i][3], BC250_MODE_SRC_VIC); return; }
}

int Bc250EdidTimingAllowsYCbCr420(const BC250_EDID_INFO* Info, const BC250_TARGET_TIMING* Timing)
{
    unsigned long i, vic = 0ul;
    if (!Info || !Timing || !Bc250TargetTimingValid(Timing)) return 0;
    if (Info->Reason != BC250_EDID_OK && Info->Reason != BC250_EDID_EXTENSION_DROPPED) return 0;
    for (i = 0; i < sizeof(g_CtaTargetModes) / sizeof(g_CtaTargetModes[0]); ++i) {
        if (SameSignal(Timing, &g_CtaTargetModes[i].Timing)) { vic = g_CtaTargetModes[i].Vic; break; }
    }
    if (!vic) return 0;
    for (i = 0; i < Info->YCbCr420OnlyCount && i < BC250_EDID_MAX_Y420_VICS; ++i) {
        if ((unsigned long)Info->YCbCr420OnlyVics[i] == vic) return 1;
    }
    if (!Info->HasYCbCr420CapMap) return 0;
    for (i = 0; i < Info->CtaVicCount && i < BC250_EDID_MAX_CTA_VICS; ++i) {
        if ((unsigned long)Info->CtaVics[i] != vic) continue;
        if (Info->YCbCr420CapMapAll) return 1;
        if (i < 64ul && ((Info->YCbCr420CapMapMask >> i) & 1ull) != 0ull) return 1;
    }
    return 0;
}

static unsigned long DecodeFrlGbps(unsigned char RateCode)
{
    static const unsigned char gbps[7] = { 0u, 9u, 18u, 24u, 32u, 40u, 48u };
    return RateCode < 7u ? (unsigned long)gbps[RateCode] : 0ul;
}

// Parses the shared Sink Capability Data Structure payload of HDMI Forum VSDB (payload after 3-byte OUI)
// and HF-SCDB (CTA extended tag 0x79, payload after 1-byte ext tag + 2 reserved bytes per HDMI 2.1 Table 10-7
// and Linux drm_edid.c drm_parse_hdmi_forum_scds). Scds[0] is Version (hf_scds[4] in Linux).
// First valid block wins so duplicate blocks cannot mix fields across different lengths.
static void ParseHfScds(BC250_EDID_INFO* Info, const unsigned char* Scds, unsigned long ScdsLen)
{
    unsigned char frl;
    if (ScdsLen < 4ul || Info->HasHfVsdb) return;
    Info->HasHfVsdb = 1;
    Info->HfVersion = Scds[0];
    if (Scds[1]) Info->HfMaxTmdsClockKhz = (unsigned long)Scds[1] * 5000ul;
    if (Scds[2] & 0x80u) {
        Info->HfScdcPresent = 1;
        if (Scds[2] & 0x40u) Info->HfScdcReadRequest = 1;
        if (Scds[2] & 0x08u) Info->HfLte340Scramble = 1;
    }
    frl = (unsigned char)((Scds[3] >> 4) & 0x0Fu);
    Info->HfMaxFrlRate = frl;
    Info->HfMaxFrlGbps = DecodeFrlGbps(frl);
    Info->HfYCbCr420Dc = (unsigned char)(Scds[3] & 0x07u);
    if (ScdsLen >= 6ul) {
        unsigned long vmin = (unsigned long)(Scds[5] & 0x3Fu);
        unsigned long vmax = 0ul;
        if (ScdsLen >= 7ul)
            vmax = (((unsigned long)(Scds[5] >> 6) & 0x03ul) << 8) | (unsigned long)Scds[6];
        if (vmin > 0ul && vmax > vmin) {
            Info->HfVrrMinHz = vmin;
            Info->HfVrrMaxHz = vmax;
            Info->HfVrrModeBound = 0;
        } else if (vmin > 0ul && vmax == 0ul && (ScdsLen >= 7ul || (Scds[5] & 0xC0u) == 0u)) {
            Info->HfVrrMinHz = vmin;
            Info->HfVrrMaxHz = 0ul;
            Info->HfVrrModeBound = 1;
        }
    }
    if (ScdsLen >= 8ul && (Scds[7] & 0x80u)) {
        Info->HfDsc1p2 = 1;
        Info->HfDscNative420 = (Scds[7] & 0x40u) ? 1 : 0;
        Info->HfDscAllBpp = (Scds[7] & 0x10u) ? 1 : 0;
        if (Scds[7] & 0x04u) Info->HfDscMaxBpc = 16u;
        else if (Scds[7] & 0x02u) Info->HfDscMaxBpc = 12u;
        else if (Scds[7] & 0x01u) Info->HfDscMaxBpc = 10u;
        else Info->HfDscMaxBpc = 8u;
        if (ScdsLen >= 9ul) {
            unsigned char dscFrl = (unsigned char)((Scds[8] >> 4) & 0x0Fu);
            Info->HfDscMaxFrlRate = dscFrl;
            Info->HfDscMaxFrlGbps = DecodeFrlGbps(dscFrl);
            Info->HfDscMaxSlices = (unsigned char)(Scds[8] & 0x0Fu);
        }
        if (ScdsLen >= 10ul) {
            Info->HfDscTotalChunkBytes = ((unsigned long)(Scds[9] & 0x3Fu) + 1ul) * 1024ul;
        }
    }
}

// CTA-861 data block tags, the extended tags (the first payload byte of a block with tag 7), and the three
// organisation identifiers (OUI) that this parser reads.
enum bc250_cta_tag {
    BC250_CTA_TAG_AUDIO = 1,
    BC250_CTA_TAG_VIDEO = 2,
    BC250_CTA_TAG_VENDOR = 3,
    BC250_CTA_TAG_SPEAKER = 4,
    BC250_CTA_TAG_EXTENDED = 7
};
enum bc250_cta_ext_tag {
    BC250_CTA_EXT_COLORIMETRY = 0x05,
    BC250_CTA_EXT_HDR_STATIC = 0x06,
    BC250_CTA_EXT_YCBCR420_VIDEO = 0x0E,
    BC250_CTA_EXT_YCBCR420_CAP_MAP = 0x0F,
    BC250_CTA_EXT_HF_SCDB = 0x79
};
#define BC250_OUI_HDMI 0x000C03ul
#define BC250_OUI_HDMI_FORUM 0xC45DD8ul
#define BC250_OUI_AMD 0x00001Aul

static int ValidCtaVic(unsigned long Vic)
{
    return Vic >= 1ul && Vic <= 219ul && Vic != 128ul;
}

// The VIC of a short video descriptor. Bit 7 means "native" for VIC 1 to 64 only.
static unsigned long SvdVic(unsigned char Svd)
{
    return (Svd >= 129u && Svd <= 192u) ? (Svd & 0x7Ful) : Svd;
}

// The functions below take one CTA-861 data block each: p is its payload, len the length that ParseCta checked.

static void AddAudioDescriptors(BC250_EDID_INFO* Info, const unsigned char* p, unsigned long len)
{
    unsigned long k;
    for (k = 0; k + 3 <= len && Info->SadCount < BC250_EDID_MAX_SADS; k += 3) {
        BC250_EDID_SAD* s = &Info->Sads[Info->SadCount];
        s->Format = (unsigned char)((p[k] >> 3) & 0x0Fu);
        s->Channels = (unsigned char)((p[k] & 0x07u) + 1u);
        s->Rates = (unsigned char)(p[k + 1] & 0x7Fu);
        s->Byte2 = p[k + 2];
        if (s->Format != 0) Info->SadCount++;
    }
}

static void AddVideoDescriptors(BC250_EDID_INFO* Info, const unsigned char* p, unsigned long len)
{
    unsigned long k;
    for (k = 0; k < len; k++) {
        unsigned long vic = SvdVic(p[k]);
        // An invalid VIC keeps its place: the 4:2:0 capability map counts the descriptors.
        if (Info->CtaVicCount < BC250_EDID_MAX_CTA_VICS)
            Info->CtaVics[Info->CtaVicCount++] = (unsigned char)(ValidCtaVic(vic) ? vic : 0ul);
        AddVic(Info, vic);
    }
}

// HDMI 1.4b 8.3.2: the OUI and the 2-byte CEC physical address (p[3..4]) are always there. Optional byte 5 bit 4 is
// DC_30bit (10 bpc deep color), optional byte 6 is Max_TMDS_Clock in units of 5 MHz.
static void ParseHdmiVsdb(BC250_EDID_INFO* Info, const unsigned char* p, unsigned long len)
{
    unsigned short cecPhys = (unsigned short)(((unsigned short)p[3] << 8) | (unsigned short)p[4]);
    Info->Hdmi = 1;
    if (!Info->HasCecPhysAddr && cecPhys != 0xFFFFu) {
        Info->HasCecPhysAddr = 1;
        Info->CecPhysAddr = cecPhys;
    }
    if (len >= 6 && (p[5] & 0x10u)) Info->HdmiDc30bit = 1;
    if (len >= 7 && p[6] && (!Info->MaxTmdsClockKhz || (unsigned long)p[6] * 5000ul < Info->MaxTmdsClockKhz))
        Info->MaxTmdsClockKhz = (unsigned long)p[6] * 5000ul;
}

// AMD FreeSync VSDB v1/v2. Version 3 uses a different payload layout (Linux drm_edid.c amd_vsdb_v3_payload) and does
// not store Hz in bytes 5..6.
static void ParseFreeSyncVsdb(BC250_EDID_INFO* Info, const unsigned char* p)
{
    unsigned char ver = p[3];
    if ((ver != 1u && ver != 2u) || p[5] == 0u || p[6] <= p[5]) return;
    Info->HasFreeSync = 1;
    Info->FreeSyncVersion = ver;
    Info->FreeSyncMinHz = (unsigned long)p[5];
    Info->FreeSyncMaxHz = (unsigned long)p[6];
}

static void ParseVendorBlock(BC250_EDID_INFO* Info, const unsigned char* p, unsigned long len)
{
    unsigned long oui;
    if (len < 5ul) return;
    oui = (unsigned long)p[0] | ((unsigned long)p[1] << 8) | ((unsigned long)p[2] << 16);
    if (oui == BC250_OUI_HDMI) {
        ParseHdmiVsdb(Info, p, len);
    } else if (oui == BC250_OUI_HDMI_FORUM && len >= 7ul) {
        Info->Hdmi = 1;
        ParseHfScds(Info, p + 3, len - 3ul);
    } else if (oui == BC250_OUI_AMD && len >= 7ul) {
        ParseFreeSyncVsdb(Info, p);
    }
}

static void ParseHdrStatic(BC250_EDID_INFO* Info, const unsigned char* p, unsigned long len)
{
    if (len < 3ul || Info->HasHdrStatic) return;
    Info->HasHdrStatic = 1;
    Info->HdrEotf = p[1];
    Info->HdrStaticDescriptors = p[2];
    if (len >= 4ul) Info->HdrMaxLum = p[3];
    if (len >= 5ul) Info->HdrMaxFall = p[4];
    if (len >= 6ul) Info->HdrMinLum = p[5];
}

static void AddYCbCr420Only(BC250_EDID_INFO* Info, unsigned long Vic)
{
    unsigned long j;
    if (!ValidCtaVic(Vic) || Info->YCbCr420OnlyCount >= BC250_EDID_MAX_Y420_VICS) return;
    for (j = 0; j < Info->YCbCr420OnlyCount; j++)
        if (Info->YCbCr420OnlyVics[j] == (unsigned char)Vic) return;
    Info->YCbCr420OnlyVics[Info->YCbCr420OnlyCount++] = (unsigned char)Vic;
}

// No map bytes: all video descriptors of the EDID can use 4:2:0.
static void ParseYCbCr420CapMap(BC250_EDID_INFO* Info, const unsigned char* p, unsigned long len)
{
    unsigned long k;
    Info->HasYCbCr420CapMap = 1;
    if (len == 1ul) Info->YCbCr420CapMapAll = 1;
    for (k = 1; k < len && k <= 8ul; k++)
        Info->YCbCr420CapMapMask |= ((unsigned long long)p[k]) << ((k - 1ul) * 8ul);
}

static void ParseExtendedBlock(BC250_EDID_INFO* Info, const unsigned char* p, unsigned long len)
{
    unsigned long k;
    if (len < 1ul) return;
    switch (p[0]) {
    case BC250_CTA_EXT_COLORIMETRY:
        if (len < 3ul) break;
        Info->HasColorimetry = 1;
        Info->ColorimetryFlags |= p[1];
        Info->ColorimetryExt |= p[2];
        break;
    case BC250_CTA_EXT_HDR_STATIC:
        ParseHdrStatic(Info, p, len);
        break;
    case BC250_CTA_EXT_YCBCR420_VIDEO:
        for (k = 1; k < len; k++) AddYCbCr420Only(Info, SvdVic(p[k]));
        break;
    case BC250_CTA_EXT_YCBCR420_CAP_MAP:
        ParseYCbCr420CapMap(Info, p, len);
        break;
    case BC250_CTA_EXT_HF_SCDB:                 // HDMI 2.1 Table 10-7: p[1..2] reserved, then the payload of the HF-VSDB
        if (len < 7ul) break;
        Info->Hdmi = 1;
        ParseHfScds(Info, p + 3, len - 3ul);
        break;
    default:
        break;
    }
}

static void ParseDataBlock(BC250_EDID_INFO* Info, unsigned long tag, const unsigned char* p, unsigned long len)
{
    switch (tag) {
    case BC250_CTA_TAG_AUDIO: AddAudioDescriptors(Info, p, len); break;
    case BC250_CTA_TAG_VIDEO: AddVideoDescriptors(Info, p, len); break;
    case BC250_CTA_TAG_VENDOR: ParseVendorBlock(Info, p, len); break;
    case BC250_CTA_TAG_SPEAKER:                 // the first block wins
        if (len < 1ul || Info->HasSpeaker) break;
        Info->HasSpeaker = 1;
        Info->Speaker = p[0];
        break;
    case BC250_CTA_TAG_EXTENDED: ParseExtendedBlock(Info, p, len); break;
    default: break;
    }
}

// A CTA extension and a DisplayID CTA block share only the data block collection.
// With no Info, check only the framing. EmbeddedHdr selects DisplayID color data and
// holds the first complete static descriptor until ordinary CTA has been read.
static int WalkCtaCollection(BC250_EDID_INFO* Info, const unsigned char* b, unsigned long size,
                             const unsigned char** EmbeddedHdr)
{
    unsigned long i, len;
    for (i = 0; i < size; i += 1 + len) {
        unsigned long tag = b[i] >> 5;
        const unsigned char* p = b + i + 1;
        len = b[i] & 0x1Fu;
        if (i + 1 + len > size) return 0;
        if (!Info) continue;
        if (!EmbeddedHdr) {
            ParseDataBlock(Info, tag, p, len);
        } else if (tag == BC250_CTA_TAG_EXTENDED && len >= 3ul) {
            // Read only display color capabilities here. Leave mode, audio and link policy alone.
            if (p[0] == BC250_CTA_EXT_COLORIMETRY) ParseExtendedBlock(Info, p, len);
            if (p[0] == BC250_CTA_EXT_HDR_STATIC && !*EmbeddedHdr) *EmbeddedHdr = b + i;
        }
    }
    return 1;
}

static void ParseCta(BC250_EDID_INFO* Info, const unsigned char* b)
{
    unsigned long dtdStart = b[2], i;

    Info->CtaBlocks++;
    if (dtdStart > 127 || (dtdStart != 0 && dtdStart < 4)) return;
    if (b[3] & 0x40u) Info->BasicAudio = 1;
    Info->CtaSupportFlags |= (unsigned char)(b[3] & (BC250_EDID_CTA_YCBCR444 | BC250_EDID_CTA_YCBCR422));
    if (dtdStart == 0) return;                  // no data blocks and no detailed timings
    // Data block collection, revision 3 and later: from byte 4 up to the first detailed timing.
    if (b[1] >= 3) WalkCtaCollection(Info, b + 4, dtdStart - 4, 0);
    // Detailed timings of the extension, up to a pixel clock of 0 or the checksum byte.
    for (i = dtdStart; i + 18 <= 127; i += 18) {
        if (b[i] == 0 && b[i + 1] == 0) break;
        AddDtd(Info, b + i, 0);
    }
}

// A 20-byte VESA DisplayID Detailed Timing Descriptor:
// DisplayID 1.2/1.3 Type I (tag 0x03, Type7 == 0) encodes pixel clock in 10 kHz units.
// DisplayID 2.0 Type VII (tag 0x22, Type7 != 0) encodes pixel clock in 1 kHz units with the same 20-byte geometry.
static void AddDisplayIdDetailed(BC250_EDID_INFO* Info, const unsigned char* d, int Type7)
{
    BC250_TARGET_TIMING target;
    unsigned long pclkRaw, hSyncPos, vSyncPos, milli;

    if ((d[3] & 0x10u) != 0u) return;               // interlaced: skipped, matching AddDtd
    pclkRaw = ((unsigned long)d[0] | ((unsigned long)d[1] << 8) | ((unsigned long)d[2] << 16)) + 1ul;
    target.PixelClockKhz = Type7 ? pclkRaw : (pclkRaw * 10ul);
    target.HActive = ((unsigned long)d[4] | ((unsigned long)d[5] << 8)) + 1ul;
    target.HBlank = ((unsigned long)d[6] | ((unsigned long)d[7] << 8)) + 1ul;
    target.HSyncOffset = ((unsigned long)d[8] | (((unsigned long)d[9] & 0x7Fu) << 8)) + 1ul;
    hSyncPos = (d[9] >> 7) & 1u;
    target.HSyncWidth = ((unsigned long)d[10] | ((unsigned long)d[11] << 8)) + 1ul;
    target.VActive = ((unsigned long)d[12] | ((unsigned long)d[13] << 8)) + 1ul;
    target.VBlank = ((unsigned long)d[14] | ((unsigned long)d[15] << 8)) + 1ul;
    target.VSyncOffset = ((unsigned long)d[16] | (((unsigned long)d[17] & 0x7Fu) << 8)) + 1ul;
    vSyncPos = (d[17] >> 7) & 1u;
    target.VSyncWidth = ((unsigned long)d[18] | ((unsigned long)d[19] << 8)) + 1ul;
    target.Flags = 0x18u | (hSyncPos ? 0x02u : 0u) | (vSyncPos ? 0x04u : 0u);
    if (!Bc250TargetTimingValid(&target)) return;
    AddTarget(Info, &target);
    milli = Bc250TargetRefreshMilliHz(&target);
    AddMode(Info, target.HActive, target.VActive, (milli + 500ul) / 1000ul, BC250_MODE_SRC_DTD);
}

// Returns the Detailed Timing block tag for a supported DisplayID version (0x03 for 1.2/1.3, 0x22 for 2.0), or 0.
static unsigned char DisplayIdTimingTag(unsigned char Version)
{
    if (Version >= 0x12u && Version <= 0x13u) return 0x03u;
    if (Version == 0x20u) return 0x22u;
    return 0u;
}

static void AddDisplayIdTimingBlock(BC250_EDID_INFO* Info, const unsigned char* Payload, unsigned long Length,
                                    int Type7)
{
    unsigned long k;
    if (Length < 20ul || (Length % 20ul) != 0ul) return;
    for (k = 0ul; k + 20ul <= Length; k += 20ul)
        AddDisplayIdDetailed(Info, Payload + k, Type7);
}

// VESA DisplayID 1.2/1.3 and 2.0 inside an E-EDID extension block (extension tag 0x70).
// Byte layout: b[0]=0x70, b[1]=version (0x12..0x13 or 0x20), b[2]=section byte count (<=121),
// b[3]=product type / primary use case, b[4]=extension count, b[5..5+sectionLen-1]=data blocks,
// b[5+sectionLen]=DisplayID section checksum, b[127]=EDID block checksum.
static void ParseDisplayId(BC250_EDID_INFO* Info, const unsigned char* b, const unsigned char** EmbeddedHdr)
{
    const unsigned char timingTag = DisplayIdTimingTag(b[1]);
    unsigned long sectionLen, end, pos, i;
    unsigned char sum = 0;

    if (!timingTag) return;
    sectionLen = b[2];
    if (sectionLen > 121ul) return;
    end = 5ul + sectionLen;
    for (i = 1ul; i <= end; i++) sum = (unsigned char)(sum + b[i]);
    if (sum != 0u) return;

    Info->DisplayIdBlocks++;
    for (pos = 5ul; pos + 3ul <= end; ) {
        unsigned char tag = b[pos];
        unsigned long len = b[pos + 2ul];
        if (tag == 0u && len == 0ul) break;
        if (pos + 3ul + len > end) break;
        if (tag == timingTag) {
            AddDisplayIdTimingBlock(Info, b + pos + 3ul, len, timingTag == 0x22u);
        } else if (tag == 0x81u && b[pos + 1ul] == 0u) {
            // DisplayID CTA Data Block, revision 0. No CTA header, DTDs or separate checksum.
            // Reject a misframed collection as a unit, then continue at the next DisplayID block.
            const unsigned char* data = b + pos + 3ul;
            if (WalkCtaCollection(0, data, len, 0))
                WalkCtaCollection(Info, data, len, EmbeddedHdr);
        }
        pos += 3ul + len;
    }
}

static void ParseExtensions(BC250_EDID_INFO* Info, const unsigned char* Bytes, unsigned long Length)
{
    const unsigned char* embeddedHdr = 0;
    unsigned long ext, blocks;

    Info->ExtensionsDeclared = Bytes[126];
    blocks = 1ul + Info->ExtensionsDeclared;
    if (blocks > BC250_EDID_MAX_BLOCKS) { blocks = BC250_EDID_MAX_BLOCKS; Info->Reason = BC250_EDID_EXTENSION_DROPPED; }
    for (ext = 1; ext < blocks; ext++) {
        const unsigned char* b;
        if ((ext + 1) * BC250_EDID_BLOCK > Length) {
            Info->Reason = BC250_EDID_EXTENSION_DROPPED;
            break;
        }
        b = Bytes + ext * BC250_EDID_BLOCK;
        if (!Bc250EdidChecksumValid(b)) {
            Info->Reason = BC250_EDID_EXTENSION_DROPPED;
            continue;
        }
        Info->Blocks++;
        if (b[0] == 0x02) ParseCta(Info, b);
        else if (b[0] == 0x70) ParseDisplayId(Info, b, &embeddedHdr);
    }
    // Keep the first complete static descriptor from ordinary CTA, even if DisplayID came first.
    // Never combine EOTF, descriptor and luminance bytes from different blocks.
    if (embeddedHdr) ParseHdrStatic(Info, embeddedHdr + 1, embeddedHdr[0] & 0x1Fu);
}

unsigned long Bc250EdidParse(const unsigned char* Bytes, unsigned long Length, BC250_EDID_INFO* Info)
{
    unsigned char* clear = (unsigned char*)Info;
    unsigned long i;

    for (i = 0; i < sizeof(*Info); i++) clear[i] = 0;
    Info->CecPhysAddr = 0xFFFFu;
    if (Bytes == 0 || Length < BC250_EDID_BLOCK) return Info->Reason = BC250_EDID_SHORT;
    if (!Bc250EdidHeaderValid(Bytes)) return Info->Reason = BC250_EDID_HEADER;
    if (!Bc250EdidChecksumValid(Bytes)) return Info->Reason = BC250_EDID_CHECKSUM;
    Info->Version = Bytes[18];
    Info->Revision = Bytes[19];
    if (Info->Version != 1) return Info->Reason = BC250_EDID_VERSION;
    if (Info->Revision >= 4 && (Bytes[24] & 0x01u)) Info->ContinuousFrequency = 1;
    Info->Blocks = 1;
    Info->Reason = BC250_EDID_OK;

    Info->ManufacturerId[0] = Bytes[8];
    Info->ManufacturerId[1] = Bytes[9];
    {
        unsigned long id = ((unsigned long)Bytes[8] << 8) | Bytes[9];
        Info->Vendor[0] = (char)('@' + ((id >> 10) & 0x1Fu));
        Info->Vendor[1] = (char)('@' + ((id >> 5) & 0x1Fu));
        Info->Vendor[2] = (char)('@' + (id & 0x1Fu));
        Info->Vendor[3] = 0;
    }
    Info->ProductCode = (unsigned long)Bytes[10] | ((unsigned long)Bytes[11] << 8);

    // The four 18-byte descriptors (54..125): the first, when it is a timing, is the preferred one (EDID 1.4 makes
    // that mandatory; 1.3 says it in byte 24 bit 1).
    for (i = 0; i < 4; i++) {
        const unsigned char* d = Bytes + 54 + 18 * i;
        if (d[0] != 0 || d[1] != 0) AddDtd(Info, d, i == 0);
        else ParseDescriptor(Info, d);
    }
    for (i = 0; i < 17; i++) {
        unsigned long byte = 35 + i / 8, bit = 7 - (i % 8);
        if ((Bytes[byte] >> bit) & 1u)
            AddMode(Info, g_Established[i][0], g_Established[i][1], g_Established[i][2], BC250_MODE_SRC_EST);
    }
    for (i = 0; i < 8; i++) AddStandard(Info, Bytes[38 + 2 * i], Bytes[39 + 2 * i]);

    ParseExtensions(Info, Bytes, Length);
    return Info->Reason;
}

static int EdidUsable(const BC250_EDID_INFO* Info)
{
    return Info != 0 && (Info->Reason == BC250_EDID_OK || Info->Reason == BC250_EDID_EXTENSION_DROPPED);
}

int Bc250EdidSupportsHdr10(const BC250_EDID_INFO* Info)
{
    if (!EdidUsable(Info) || !Info->HasHdrStatic || !Info->HasColorimetry) return 0;
    if (!(Info->HdrEotf & BC250_EDID_HDR_EOTF_PQ)) return 0;
    if (!(Info->HdrStaticDescriptors & BC250_EDID_HDR_SM_TYPE1)) return 0;
    if (!(Info->ColorimetryFlags & (BC250_EDID_COLOR_BT2020_RGB | BC250_EDID_COLOR_BT2020_YCC))) return 0;
    return 1;
}

int Bc250EdidVrrRange(const BC250_EDID_INFO* Info, unsigned long* MinHz, unsigned long* MaxHz)
{
    unsigned long lo = 0ul, hi = 0ul;
    if (MinHz) *MinHz = 0ul;
    if (MaxHz) *MaxHz = 0ul;
    if (!EdidUsable(Info)) return 0;
    if (Info->HasFreeSync && Info->FreeSyncMinHz > 0ul && Info->FreeSyncMaxHz > Info->FreeSyncMinHz) {
        lo = Info->FreeSyncMinHz;
        hi = Info->FreeSyncMaxHz;
    } else if (Info->HasHfVsdb && Info->HfVrrMinHz > 0ul && Info->HfVrrMaxHz > Info->HfVrrMinHz) {
        lo = Info->HfVrrMinHz;
        hi = Info->HfVrrMaxHz;
    } else {
        return 0;
    }
    if (MinHz) *MinHz = lo;
    if (MaxHz) *MaxHz = hi;
    return 1;
}

// ---- the desktop source modes ------------------------------------------------------------------------------------

// Common desktop sizes, offered when they fit the native mode even when the EDID does not list them: the 16:9,
// 16:10, 4:3 and 5:4 sizes that Windows and games ask for most.
static const unsigned short g_Common[][2] = {
    { 1920, 1080 }, { 1680, 1050 }, { 1600, 900 }, { 1440, 900 }, { 1400, 1050 }, { 1280, 1024 }, { 1280, 960 },
    { 1280, 800 }, { 1280, 720 }, { 1152, 864 }, { 1024, 768 }, { 800, 600 }, { 640, 480 } };

int Bc250ModeListHas(const BC250_MODE_LIST* List, unsigned long Width, unsigned long Height)
{
    unsigned long i;
    for (i = 0; i < List->Count; i++)
        if (List->Modes[i].Width == Width && List->Modes[i].Height == Height) return 1;
    return 0;
}

static void ListAdd(BC250_MODE_LIST* List, unsigned long NativeWidth, unsigned long NativeHeight, unsigned long Width,
                    unsigned long Height, unsigned long RefreshHz, unsigned long Source)
{
    unsigned long i;
    if (Width > NativeWidth || Height > NativeHeight) return;       // downscaling is not offered (edid.h)
    if (Width < BC250_MODE_MIN_WIDTH || Height < BC250_MODE_MIN_HEIGHT) return;
    for (i = 0; i < List->Count; i++)
        if (List->Modes[i].Width == Width && List->Modes[i].Height == Height) { List->Modes[i].Source |= Source; return; }
    if (List->Count >= BC250_MODE_LIST_MAX) return;
    List->Modes[List->Count].Width = Width;
    List->Modes[List->Count].Height = Height;
    List->Modes[List->Count].RefreshHz = RefreshHz;
    List->Modes[List->Count].Source = Source;
    List->Count++;
}

unsigned long Bc250ModeListBuild(unsigned long NativeWidth, unsigned long NativeHeight, const BC250_EDID_INFO* Edid,
                                 unsigned long Level, BC250_MODE_LIST* List)
{
    unsigned long i, j;

    List->Count = 0;
    if (NativeWidth == 0 || NativeHeight == 0) return 0;
    List->Modes[0].Width = NativeWidth;
    List->Modes[0].Height = NativeHeight;
    List->Modes[0].RefreshHz = 0;               // the native timing's refresh is the inherited signal's, not ours
    List->Modes[0].Source = BC250_MODE_SRC_NATIVE;
    List->Count = 1;
    if (Level == BC250_DISPLAY_MODES_OFF) return List->Count;
    if (Edid != 0 && (Edid->Reason == BC250_EDID_OK || Edid->Reason == BC250_EDID_EXTENSION_DROPPED))
        for (i = 0; i < Edid->ModeCount; i++)
            ListAdd(List, NativeWidth, NativeHeight, Edid->Modes[i].Width, Edid->Modes[i].Height,
                    Edid->Modes[i].RefreshHz, Edid->Modes[i].Source);
    for (i = 0; i < sizeof(g_Common) / sizeof(g_Common[0]); i++)
        ListAdd(List, NativeWidth, NativeHeight, g_Common[i][0], g_Common[i][1], 0, BC250_MODE_SRC_COMMON);
    // Insertion sort of the entries after the native one: width, then height, both descending.
    for (i = 2; i < List->Count; i++) {
        BC250_EDID_MODE m = List->Modes[i];
        for (j = i; j > 1 && (List->Modes[j - 1].Width < m.Width ||
                              (List->Modes[j - 1].Width == m.Width && List->Modes[j - 1].Height < m.Height)); j--)
            List->Modes[j] = List->Modes[j - 1];
        List->Modes[j] = m;
    }
    return List->Count;
}
