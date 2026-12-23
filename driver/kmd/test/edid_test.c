/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host test of edid.c: the EDID parser and the desktop source mode list (display modes, stage A). Built with no WDK
// header by run_modeset.ps1. Positive controls: the lab monitor's EDID (redacted, edid_lab_redacted.h) and a
// hand-built 4K TV EDID with a CTA block of several audio formats. Negative controls: every reason the parser can
// refuse a block, damaged and missing extensions, a data block collection that runs past its end, and a mode list
// that would overflow.
#include <stdio.h>
#include <string.h>
#include "../edid.h"
#include "edid_lab_redacted.h"

static int g_failures, g_checks;

#define CHECK(cond) \
    do { g_checks++; if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } } while (0)

static void FixChecksum(unsigned char* Block)
{
    unsigned long i;
    unsigned char sum = 0;
    for (i = 0; i < 127; i++) sum = (unsigned char)(sum + Block[i]);
    Block[127] = (unsigned char)(0x100u - sum);
}

static const BC250_EDID_MODE* FindMode(const BC250_EDID_INFO* Info, unsigned long W, unsigned long H, unsigned long Hz)
{
    unsigned long i;
    for (i = 0; i < Info->ModeCount; i++)
        if (Info->Modes[i].Width == W && Info->Modes[i].Height == H && Info->Modes[i].RefreshHz == Hz)
            return &Info->Modes[i];
    return 0;
}

static int HasSize(const BC250_EDID_INFO* Info, unsigned long W, unsigned long H)
{
    unsigned long i;
    for (i = 0; i < Info->ModeCount; i++)
        if (Info->Modes[i].Width == W && Info->Modes[i].Height == H) return 1;
    return 0;
}

static void TestLabMonitor(void)
{
    static BC250_EDID_INFO info;
    static BC250_MODE_LIST list;
    static const unsigned short expected[][2] = {
        { 1920, 1200 }, { 1920, 1080 }, { 1680, 1050 }, { 1600, 1200 }, { 1600, 900 }, { 1440, 900 }, { 1400, 1050 },
        { 1280, 1024 }, { 1280, 960 }, { 1280, 800 }, { 1280, 720 }, { 1152, 864 }, { 1024, 768 }, { 800, 600 },
        { 720, 480 }, { 640, 480 } };
    const BC250_EDID_MODE* m;
    unsigned long i;

    CHECK(Bc250EdidHeaderValid(g_LabEdid));
    CHECK(Bc250EdidChecksumValid(g_LabEdid));
    CHECK(Bc250EdidChecksumValid(g_LabEdid + 128));
    CHECK(Bc250EdidTotalBytes(g_LabEdid) == 256);
    CHECK(Bc250EdidParse(g_LabEdid, sizeof(g_LabEdid), &info) == BC250_EDID_OK);
    CHECK(info.Blocks == 2 && info.ExtensionsDeclared == 1 && info.CtaBlocks == 1);
    CHECK(info.Version == 1 && info.Revision == 4);
    CHECK(strcmp(info.Vendor, "LEN") == 0);
    CHECK(info.ManufacturerId[0] == 0x30 && info.ManufacturerId[1] == 0xAE);
    CHECK(info.ProductCode == 0x1144);
    CHECK(info.HasName && strcmp(info.Name, "LEN LT2452pwC") == 0);
    // The serial descriptor is never taken as the name, redacted or not.
    CHECK(strstr(info.Name, "XXX") == 0);
    CHECK(info.HasRange && info.MinVHz == 50 && info.MaxVHz == 75 && info.MinHKhz == 30 && info.MaxHKhz == 75);
    CHECK(info.MaxPixelClockMhz == 170);
    // The preferred timing: 1920x1200, CVT reduced blanking, 154 MHz, the timing the firmware lights.
    CHECK(info.HasPreferred);
    CHECK(info.Preferred.PixelClock10Khz == 15400);
    CHECK(info.Preferred.HActive == 1920 && info.Preferred.HBlank == 160);
    CHECK(info.Preferred.VActive == 1200 && info.Preferred.VBlank == 35);
    CHECK(info.Preferred.HSyncOffset == 48 && info.Preferred.HSyncWidth == 32);
    CHECK(info.Preferred.VSyncOffset == 3 && info.Preferred.VSyncWidth == 6);
    CHECK(info.PreferredRefreshMilliHz == 59950);
    m = FindMode(&info, 1920, 1200, 60);
    CHECK(m != 0 && (m->Source & BC250_MODE_SRC_DTD));
    // Standard timings: 1280x1024 at 60 and 72, 1440x900 (16:10 since EDID 1.3) at 60 and 75, 1680x1050, 1600x1200,
    // 1920x1080 (16:9), and the odd 640x480 at 66 Hz of slot 1.
    CHECK(FindMode(&info, 1280, 1024, 60) != 0 && FindMode(&info, 1280, 1024, 72) != 0);
    CHECK(FindMode(&info, 1440, 900, 60) != 0 && FindMode(&info, 1440, 900, 75) != 0);
    CHECK(FindMode(&info, 1680, 1050, 60) != 0 && FindMode(&info, 1600, 1200, 60) != 0);
    CHECK(FindMode(&info, 640, 480, 66) != 0);
    m = FindMode(&info, 1920, 1080, 60);
    CHECK(m != 0 && (m->Source & BC250_MODE_SRC_STD) && (m->Source & BC250_MODE_SRC_VIC) && (m->Source & BC250_MODE_SRC_DTD));
    // Established timings: 720x400@70, 640x480@60/72/75, 800x600@60/72/75, 1024x768@60/70/75, 1280x1024@75.
    CHECK(FindMode(&info, 720, 400, 70) != 0 && FindMode(&info, 720, 400, 88) == 0);
    CHECK(FindMode(&info, 800, 600, 56) == 0 && FindMode(&info, 800, 600, 75) != 0);
    CHECK(FindMode(&info, 1024, 768, 70) != 0 && FindMode(&info, 1280, 1024, 75) != 0);
    CHECK(FindMode(&info, 832, 624, 75) == 0);
    // CTA: VIC 1, 4, 16 (sent as 144 = native flag), 19, 31; 2, 3, 17, 18 are not square-pixel and are skipped.
    CHECK(FindMode(&info, 1280, 720, 50) != 0 && FindMode(&info, 1920, 1080, 50) != 0);
    CHECK(!HasSize(&info, 720, 576));
    // The extension's detailed timings: 1080p60, 720p60, 480p (720x480) and 1080p50.
    m = FindMode(&info, 720, 480, 60);
    CHECK(m != 0 && m->Source == BC250_MODE_SRC_DTD);
    // Audio: one LPCM descriptor, 2 channels, 32-192 kHz, 16/20/24 bit; speaker allocation FL/FR.
    CHECK(info.SadCount == 1);
    CHECK(info.Sads[0].Format == 1 && info.Sads[0].Channels == 2 && info.Sads[0].Rates == 0x7F && info.Sads[0].Byte2 == 0x07);
    CHECK(info.HasSpeaker && info.Speaker == 0x01);

    // The mode list of the lab's 1920x1200: native first, then descending, nothing larger, nothing below 640x480.
    CHECK(Bc250ModeListBuild(1920, 1200, &info, BC250_DISPLAY_MODES_SCALED, &list) == sizeof(expected) / sizeof(expected[0]));
    for (i = 0; i < list.Count && i < sizeof(expected) / sizeof(expected[0]); i++)
        CHECK(list.Modes[i].Width == expected[i][0] && list.Modes[i].Height == expected[i][1]);
    CHECK(list.Modes[0].Source & BC250_MODE_SRC_NATIVE);
    CHECK(list.Modes[0].Source & BC250_MODE_SRC_DTD);                       // the EDID lists the native size too
    CHECK(Bc250ModeListHas(&list, 1600, 900) && (list.Modes[4].Source == BC250_MODE_SRC_COMMON));
    CHECK(!Bc250ModeListHas(&list, 720, 400));
    // Every size the brief names is on the list.
    CHECK(Bc250ModeListHas(&list, 1920, 1080) && Bc250ModeListHas(&list, 1680, 1050) && Bc250ModeListHas(&list, 1440, 900));
    CHECK(Bc250ModeListHas(&list, 1280, 1024) && Bc250ModeListHas(&list, 1280, 720));
    // Level 1 offers the same sizes (centered); level 0 the native mode alone, as before this feature.
    CHECK(Bc250ModeListBuild(1920, 1200, &info, BC250_DISPLAY_MODES_CENTERED, &list) == 16);
    CHECK(Bc250ModeListBuild(1920, 1200, &info, BC250_DISPLAY_MODES_OFF, &list) == 1);
    CHECK(list.Modes[0].Width == 1920 && list.Modes[0].Height == 1200);
    // A smaller native size drops every larger mode.
    CHECK(Bc250ModeListBuild(1280, 1024, &info, BC250_DISPLAY_MODES_SCALED, &list) > 1);
    for (i = 0; i < list.Count; i++) CHECK(list.Modes[i].Width <= 1280 && list.Modes[i].Height <= 1024);
    CHECK(list.Modes[0].Width == 1280 && list.Modes[0].Height == 1024);
    // No EDID: the native mode and the common sizes that fit.
    CHECK(Bc250ModeListBuild(1920, 1200, 0, BC250_DISPLAY_MODES_SCALED, &list) == 14);
    CHECK(!Bc250ModeListHas(&list, 1600, 1200) && Bc250ModeListHas(&list, 1600, 900));
    CHECK(Bc250ModeListBuild(0, 1200, &info, BC250_DISPLAY_MODES_SCALED, &list) == 0);
}

// A 4K TV, EDID 1.3: preferred 3840x2160@60, a 13-character name without LF, range limits, an interlaced detailed
// timing (skipped), and a CTA block with LPCM 8 channels, AC-3 and a 7-speaker allocation.
static void BuildTv(unsigned char* e)
{
    static const unsigned char header[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    static const unsigned char dtd4k[18] = { 0x08, 0xE8, 0x00, 0x30, 0xF2, 0x70, 0x5A, 0x80, 0xB0, 0x58, 0x8A, 0x00,
                                             0x00, 0x00, 0x00, 0x00, 0x00, 0x1E };
    static const unsigned char dtd1080i[18] = { 0x01, 0x1D, 0x80, 0x18, 0x71, 0x1C, 0x16, 0x20, 0x58, 0x2C, 0x25, 0x00,
                                                0x00, 0x00, 0x00, 0x00, 0x00, 0x9E };
    static const unsigned char dtd720[18] = { 0x01, 0x1D, 0x00, 0x72, 0x51, 0xD0, 0x1E, 0x20, 0x6E, 0x28, 0x55, 0x00,
                                              0x06, 0x44, 0x21, 0x00, 0x00, 0x1E };
    static const unsigned char cta[] = { 0x02, 0x03, 20, 0x70,
                                         0x44, 0x61, 0x90, 0x04, 0x05,                      // video: 97, 16, 4, 5
                                         0x26, 0x0F, 0x7F, 0x07, 0x15, 0x07, 0x50,          // audio: LPCM 8ch, AC-3 6ch
                                         0x83, 0x7F, 0x00, 0x00 };                          // speakers
    unsigned char* d;

    memset(e, 0, 256);
    memcpy(e, header, 8);
    e[8] = 0x52; e[9] = 0x74;                       // "TST"
    e[10] = 0x42; e[11] = 0x00;
    e[18] = 1; e[19] = 3;
    e[35] = 0x20;                                   // 640x480@60
    e[38] = 0xD1; e[39] = 0xC0;                     // 1920x1080@60
    for (d = e + 40; d < e + 54; d++) *d = 0x01;
    memcpy(e + 54, dtd4k, 18);
    d = e + 72; d[3] = 0xFC; memcpy(d + 5, "BC250 TEST TV", 13);
    d = e + 90; d[3] = 0xFD; d[5] = 24; d[6] = 60; d[7] = 15; d[8] = 135; d[9] = 60; d[10] = 0x00; d[11] = 0x0A;
    memcpy(e + 108, dtd1080i, 18);
    e[126] = 1;
    FixChecksum(e);
    memcpy(e + 128, cta, sizeof(cta));
    memcpy(e + 128 + 20, dtd720, 18);
    FixChecksum(e + 128);
}

static void TestTv(void)
{
    static unsigned char e[256];
    static BC250_EDID_INFO info;
    static BC250_MODE_LIST list;
    const BC250_EDID_MODE* m;

    BuildTv(e);
    CHECK(Bc250EdidParse(e, sizeof(e), &info) == BC250_EDID_OK);
    CHECK(strcmp(info.Vendor, "TST") == 0 && info.ProductCode == 0x0042);
    CHECK(info.HasName && strcmp(info.Name, "BC250 TEST TV") == 0);
    CHECK(info.HasPreferred && info.Preferred.HActive == 3840 && info.Preferred.VActive == 2160);
    CHECK(info.PreferredRefreshMilliHz == 60000);
    CHECK(info.HasRange && info.MaxPixelClockMhz == 600);
    CHECK(!HasSize(&info, 1920, 540));                  // the interlaced timing is not a mode
    m = FindMode(&info, 3840, 2160, 60);
    CHECK(m != 0 && (m->Source & BC250_MODE_SRC_DTD) && (m->Source & BC250_MODE_SRC_VIC));
    CHECK(FindMode(&info, 1280, 720, 60) != 0);
    CHECK(info.SadCount == 2);
    CHECK(info.Sads[0].Format == 1 && info.Sads[0].Channels == 8 && info.Sads[0].Rates == 0x7F);
    CHECK(info.Sads[1].Format == 2 && info.Sads[1].Channels == 6 && info.Sads[1].Byte2 == 0x50);
    CHECK(info.HasSpeaker && info.Speaker == 0x7F);
    CHECK(Bc250ModeListBuild(3840, 2160, &info, BC250_DISPLAY_MODES_SCALED, &list) == 14);
    CHECK(list.Modes[0].Width == 3840 && (list.Modes[0].Source & BC250_MODE_SRC_VIC));
    CHECK(list.Modes[1].Width == 1920 && list.Modes[1].Height == 1080);

    // EDID 1.2: a standard timing of aspect code 0 is 1:1, not 16:10.
    e[19] = 2; e[38] = 0x81; e[39] = 0x00;
    FixChecksum(e);
    CHECK(Bc250EdidParse(e, sizeof(e), &info) == BC250_EDID_OK);
    CHECK(FindMode(&info, 1280, 1280, 60) != 0 && !HasSize(&info, 1280, 800));
}

static void TestNegative(void)
{
    static unsigned char e[512];
    static BC250_EDID_INFO info;

    // Too short, no buffer.
    CHECK(Bc250EdidParse(g_LabEdid, 127, &info) == BC250_EDID_SHORT && info.ModeCount == 0);
    CHECK(Bc250EdidParse(0, 256, &info) == BC250_EDID_SHORT);
    // A bad header byte.
    memcpy(e, g_LabEdid, 256); e[7] = 0x01;
    CHECK(Bc250EdidParse(e, 256, &info) == BC250_EDID_HEADER && !info.HasName);
    // A flipped bit anywhere in the base block.
    memcpy(e, g_LabEdid, 256); e[60] ^= 0x10;
    CHECK(Bc250EdidParse(e, 256, &info) == BC250_EDID_CHECKSUM && info.ModeCount == 0);
    // EDID structure version 2 (a valid checksum).
    memcpy(e, g_LabEdid, 256); e[18] = 2; FixChecksum(e);
    CHECK(Bc250EdidParse(e, 256, &info) == BC250_EDID_VERSION && !info.HasPreferred);
    // A damaged extension: the base block stays, the CTA data does not.
    memcpy(e, g_LabEdid, 256); e[200] ^= 0x01;
    CHECK(Bc250EdidParse(e, 256, &info) == BC250_EDID_EXTENSION_DROPPED);
    CHECK(info.Blocks == 1 && info.SadCount == 0 && !info.HasSpeaker && info.CtaBlocks == 0);
    CHECK(info.HasName && info.HasPreferred && !HasSize(&info, 720, 480));
    // An extension announced but not read.
    CHECK(Bc250EdidParse(g_LabEdid, 128, &info) == BC250_EDID_EXTENSION_DROPPED && info.Blocks == 1);
    // More extensions than the cache holds: three are read, the rest dropped.
    memcpy(e, g_LabEdid, 256); e[126] = 5; FixChecksum(e);
    memcpy(e + 256, g_LabEdid + 128, 128); memcpy(e + 384, g_LabEdid + 128, 128);
    CHECK(Bc250EdidTotalBytes(e) == 512);
    CHECK(Bc250EdidParse(e, 512, &info) == BC250_EDID_EXTENSION_DROPPED && info.Blocks == 4 && info.CtaBlocks == 3);
    CHECK(info.SadCount == 3);
    // A data block that claims to run past the collection: parsing stops there, the DTDs still count.
    memcpy(e, g_LabEdid, 256); e[128 + 4] = 0x5F; FixChecksum(e + 128);         // video, 31 bytes
    CHECK(Bc250EdidParse(e, 256, &info) == BC250_EDID_OK && info.SadCount == 0 && FindMode(&info, 720, 480, 60) != 0);
    // A DTD offset past the block: no data blocks, no DTDs, no crash.
    memcpy(e, g_LabEdid, 256); e[128 + 2] = 200; FixChecksum(e + 128);
    CHECK(Bc250EdidParse(e, 256, &info) == BC250_EDID_OK && info.SadCount == 0 && FindMode(&info, 720, 480, 60) == 0);
    // An extension that is not CTA is counted as read and otherwise ignored.
    memcpy(e, g_LabEdid, 256); e[128] = 0x70; FixChecksum(e + 128);
    CHECK(Bc250EdidParse(e, 256, &info) == BC250_EDID_OK && info.Blocks == 2 && info.CtaBlocks == 0);
}

static void TestListOverflow(void)
{
    static BC250_EDID_INFO info;
    static BC250_MODE_LIST list;
    unsigned long i;

    memset(&info, 0, sizeof(info));
    info.Reason = BC250_EDID_OK;
    for (i = 0; i < BC250_EDID_MAX_MODES; i++) {
        info.Modes[i].Width = 700 + 20 * i;
        info.Modes[i].Height = 500 + 10 * i;
        info.Modes[i].Source = BC250_MODE_SRC_STD;
    }
    info.ModeCount = BC250_EDID_MAX_MODES;
    CHECK(Bc250ModeListBuild(3840, 2160, &info, BC250_DISPLAY_MODES_SCALED, &list) == BC250_MODE_LIST_MAX);
    CHECK(list.Modes[0].Width == 3840 && list.Modes[0].Source == BC250_MODE_SRC_NATIVE);
    for (i = 2; i < list.Count; i++)
        CHECK(list.Modes[i - 1].Width > list.Modes[i].Width ||
              (list.Modes[i - 1].Width == list.Modes[i].Width && list.Modes[i - 1].Height > list.Modes[i].Height));
    // An EDID the parser refused gives no modes even when its mode table is filled.
    info.Reason = BC250_EDID_CHECKSUM;
    CHECK(Bc250ModeListBuild(3840, 2160, &info, BC250_DISPLAY_MODES_SCALED, &list) == 14);
}

static void TestTargetTimings(void)
{
    static BC250_EDID_INFO info;
    static BC250_TARGET_TIMING targets[BC250_EDID_MAX_MODES];
    BC250_TARGET_TIMING malformed;
    unsigned long i,j,n,seenVga=0,seen1080=0,seen1080p50=0;
    CHECK(Bc250EdidParse(g_LabEdid,sizeof(g_LabEdid),&info)==BC250_EDID_OK);
    CHECK(info.TargetCount>=6);
    // BD-189: no two targets carry one video signal (clock, active and total size), or dxgkrnl refuses the second
    // mode with STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET and the whole target mode set with it. This EDID lists
    // 1080p50 twice: SVD VIC 31 (HSync offset 528) and a CTA DTD (offset 16). The SVD comes first and stays.
    for (i=0;i<info.TargetCount;++i) {
        const BC250_TARGET_TIMING* a=&info.Targets[i];
        for (j=i+1;j<info.TargetCount;++j) {
            const BC250_TARGET_TIMING* b=&info.Targets[j];
            CHECK(!(a->PixelClockKhz==b->PixelClockKhz && a->HActive==b->HActive && a->HBlank==b->HBlank &&
                    a->VActive==b->VActive && a->VBlank==b->VBlank));
        }
        if (a->HActive==1920 && a->VActive==1080 && a->HBlank==720 && a->PixelClockKhz==148500) {
            ++seen1080p50;
            CHECK(a->HSyncOffset==528);
        }
    }
    CHECK(seen1080p50==1);
    CHECK(info.Targets[0].PixelClockKhz==154000);
    CHECK(Bc250TargetRefreshMilliHz(&info.Targets[0])==59950);
    CHECK(Bc250EdidTargetList(&info,0,1920,1200,targets,48)==0);
    n=Bc250EdidTargetList(&info,150000,1920,1200,targets,48);
    CHECK(n>0 && n<info.TargetCount);
    for (i=0;i<n;++i) {
        CHECK(targets[i].PixelClockKhz<=150000);
        if (targets[i].HActive==640 && targets[i].PixelClockKhz==25175) ++seenVga;
        if (targets[i].HActive==1920 && targets[i].HBlank==280 && targets[i].VActive==1080 &&
            targets[i].PixelClockKhz==148500) ++seen1080;
    }
    CHECK(seenVga==1 && seen1080==1); // exact clock; DTD/CTA duplicate removed
    CHECK(Bc250EdidTargetList(&info,150000,1280,720,targets,1)==1);
    CHECK(targets[0].HActive<=1280 && targets[0].VActive<=720);
    info.Hdmi=1;info.MaxTmdsClockKhz=75000;
    n=Bc250EdidTargetList(&info,300000,1920,1200,targets,48);
    CHECK(n>0);
    for (i=0;i<n;++i) CHECK(targets[i].PixelClockKhz<=75000);
    malformed=info.Targets[0];malformed.HBlank=0xfffffffful;
    CHECK(!Bc250TargetTimingValid(&malformed));
    CHECK(Bc250TargetRefreshMilliHz(&malformed)==0);
    malformed=info.Targets[0];malformed.VSyncWidth=malformed.VBlank;
    CHECK(!Bc250TargetTimingValid(&malformed));
    malformed=info.Targets[0];malformed.Flags|=0x80;
    CHECK(!Bc250TargetTimingValid(&malformed));
    // BD-139: a target may be as fast as HBR3 x4 carries at RGB8, so 2560x1440 at 144 and 165 Hz is a valid timing;
    // the link and the display plan decide whether a sink gets it.
    malformed=info.Targets[0];malformed.PixelClockKhz=645100;
    CHECK(Bc250TargetTimingValid(&malformed));
    malformed.PixelClockKhz=BC250_TARGET_MAX_PIXEL_KHZ;CHECK(Bc250TargetTimingValid(&malformed));
    malformed.PixelClockKhz=BC250_TARGET_MAX_PIXEL_KHZ+1;CHECK(!Bc250TargetTimingValid(&malformed));
    info.Reason=BC250_EDID_CHECKSUM;
    CHECK(Bc250EdidTargetList(&info,300000,1920,1200,targets,48)==0);
}

static void TestExtendedCapabilities(void)
{
    static unsigned char edid[256];
    static BC250_EDID_INFO info;
    unsigned char* cta = edid + 128;
    unsigned long pos = 4, minHz = 0, maxHz = 0;

    // Start from the valid lab base block and build a synthetic CTA-861-G extension with HDR10,
    // YCbCr 4:2:0 VDB/CMDB, HDMI Forum VSDB (48 Gbps FRL, VRR 48..120 Hz, DSC 1.2 10bpc), and FreeSync v2.
    memcpy(edid, g_LabEdid, 128);
    edid[126] = 1;
    FixChecksum(edid);
    memset(cta, 0, 128);
    cta[0] = 0x02; cta[1] = 0x03;
    cta[3] = 0x70; // BasicAudio (0x40) | YCbCr444 (0x20) | YCbCr422 (0x10)

    // Video Data Block (tag 2, len 3): VIC 16 (1080p60), VIC 97 (4K60), VIC 118 (4K120)
    cta[pos++] = (2u << 5) | 3u;
    cta[pos++] = 16u; cta[pos++] = 97u; cta[pos++] = 118u;
    // Colorimetry DB (tag 7, len 3): ext=0x05, BT2020_RGB|BT2020_YCC (0xC0), DCI_P3 (0x80)
    cta[pos++] = (7u << 5) | 3u;
    cta[pos++] = 0x05u; cta[pos++] = 0xC0u; cta[pos++] = 0x80u;
    // Second Colorimetry DB (tag 7, len 3): ORs xvYCC709 (0x02) without wiping BT2020/DCI_P3
    cta[pos++] = (7u << 5) | 3u;
    cta[pos++] = 0x05u; cta[pos++] = 0x02u; cta[pos++] = 0x00u;
    // HDR Static Metadata DB (tag 7, len 6): ext=0x06, SDR|PQ|HLG (0x0D), Type1 (0x01), max=120, fall=100, min=10
    cta[pos++] = (7u << 5) | 6u;
    cta[pos++] = 0x06u; cta[pos++] = 0x0Du; cta[pos++] = 0x01u; cta[pos++] = 120u; cta[pos++] = 100u; cta[pos++] = 10u;
    // Shorter duplicate HDR DB (tag 7, len 3): first-wins keeps original HDR + luminance values intact
    cta[pos++] = (7u << 5) | 3u;
    cta[pos++] = 0x06u; cta[pos++] = 0x01u; cta[pos++] = 0x00u;
    // YCbCr 4:2:0 VDB (tag 7, len 6): ext=0x0E, VIC 97, dup 97, reserved 0/128/220 skipped, VIC 118
    cta[pos++] = (7u << 5) | 6u;
    cta[pos++] = 0x0Eu; cta[pos++] = 97u; cta[pos++] = 97u; cta[pos++] = 128u; cta[pos++] = 220u; cta[pos++] = 118u;
    // YCbCr 4:2:0 CMDB (tag 7, len 2): ext=0x0F, mask 0x06 (CTA VDB indices 1 and 2 -> VIC 97 and VIC 118)
    cta[pos++] = (7u << 5) | 2u;
    cta[pos++] = 0x0Fu; cta[pos++] = 0x06u;
    // HDMI 1.4b VSDB (tag 3, len 7): OUI 03-0C-00, phys 10-00, byte 5 = DC_30bit (0x10), byte 6 = 60 (300 MHz)
    cta[pos++] = (3u << 5) | 7u;
    cta[pos++] = 0x03u; cta[pos++] = 0x0Cu; cta[pos++] = 0x00u;
    cta[pos++] = 0x10u; cta[pos++] = 0x00u; cta[pos++] = 0x10u; cta[pos++] = 60u;
    // HDMI Forum VSDB (tag 3, len 11): OUI D8-5D-C4, ver=1, max_tmds=120 (600 MHz), SCDC+RR+LTE (0xC8),
    // FRL=6 (48 Gbps) | DC420_10+12 (0x63), flags=0, VRRmin=48, VRRmax=120, DSC1.2+Native420+10bpc (0xC1)
    cta[pos++] = (3u << 5) | 11u;
    cta[pos++] = 0xD8u; cta[pos++] = 0x5Du; cta[pos++] = 0xC4u;
    cta[pos++] = 1u; cta[pos++] = 120u; cta[pos++] = 0xC8u; cta[pos++] = 0x63u;
    cta[pos++] = 0u; cta[pos++] = 48u; cta[pos++] = 120u; cta[pos++] = 0xC1u;
    // AMD FreeSync VSDB v2 (tag 3, len 7): OUI 1A-00-00, ver=2, caps=0, min=40, max=144
    cta[pos++] = (3u << 5) | 7u;
    cta[pos++] = 0x1Au; cta[pos++] = 0x00u; cta[pos++] = 0x00u;
    cta[pos++] = 2u; cta[pos++] = 0u; cta[pos++] = 40u; cta[pos++] = 144u;

    cta[2] = (unsigned char)pos;
    FixChecksum(cta);

    CHECK(Bc250EdidParse(edid, sizeof(edid), &info) == BC250_EDID_OK);
    CHECK(info.Hdmi == 1 && info.BasicAudio == 1 && info.HdmiDc30bit == 1 && info.MaxTmdsClockKhz == 300000ul);
    CHECK(info.CtaSupportFlags == (BC250_EDID_CTA_YCBCR444 | BC250_EDID_CTA_YCBCR422));
    CHECK(info.HasColorimetry && info.ColorimetryFlags == 0xC2u && info.ColorimetryExt == 0x80u);
    CHECK(info.HasHdrStatic && info.HdrEotf == 0x0Du && info.HdrStaticDescriptors == 0x01u);
    CHECK(info.HdrMaxLum == 120u && info.HdrMaxFall == 100u && info.HdrMinLum == 10u);
    CHECK(Bc250EdidSupportsHdr10(&info));
    CHECK(info.CtaVicCount == 3ul && info.CtaVics[0] == 16u && info.CtaVics[1] == 97u && info.CtaVics[2] == 118u);
    CHECK(info.YCbCr420OnlyCount == 2ul && info.YCbCr420OnlyVics[0] == 97u && info.YCbCr420OnlyVics[1] == 118u);
    CHECK(info.HasYCbCr420CapMap && !info.YCbCr420CapMapAll && info.YCbCr420CapMapMask == 0x06ull);
    CHECK(info.HasHfVsdb && info.HfVersion == 1u && info.HfMaxTmdsClockKhz == 600000ul);
    CHECK(info.HfScdcPresent && info.HfScdcReadRequest && info.HfLte340Scramble);
    CHECK(info.HfMaxFrlRate == 6u && info.HfMaxFrlGbps == 48ul && info.HfYCbCr420Dc == 0x03u);
    CHECK(info.HfVrrMinHz == 48ul && info.HfVrrMaxHz == 120ul);
    CHECK(info.HfDsc1p2 && info.HfDscNative420 && info.HfDscMaxBpc == 10u);
    CHECK(info.HasFreeSync && info.FreeSyncVersion == 2u && info.FreeSyncMinHz == 40ul && info.FreeSyncMaxHz == 144ul);
    CHECK(Bc250EdidVrrRange(&info, &minHz, &maxHz) && minHz == 40ul && maxHz == 144ul);

    // Negative controls:
    // 1. AMD VSDB v3 must NOT be misread as FreeSync v1/v2 min/max Hz.
    // 2. HF-SCDB (ext tag 0x79, HDMI 2.1 Table 10-7: ext + 2 reserved bytes + SCDS) parses the same SCDS payload,
    //    short HF-SCDB (len < 7) is ignored, and duplicate HF-SCDB keeps first-wins.
    // 3. YCbCr 4:2:0 CMDB with len=1 sets YCbCr420CapMapAll=1.
    // 4. Truncated HDR/Colorimetry blocks (len < 3) are ignored; PQ+BT2020 without SM_TYPE1 is not HDR10.
    // 5. LTE_340Mcsc_scramble without SCDC_Present is gated off; bad Info->Reason fails helpers closed.
    memset(cta, 0, 128);
    cta[0] = 0x02; cta[1] = 0x03; cta[3] = 0x00;
    pos = 4;
    cta[pos++] = (7u << 5) | 2u; cta[pos++] = 0x05u; cta[pos++] = 0xC0u; // truncated Colorimetry (len=2)
    cta[pos++] = (7u << 5) | 2u; cta[pos++] = 0x06u; cta[pos++] = 0x04u; // truncated HDR (len=2)
    cta[pos++] = (7u << 5) | 1u; cta[pos++] = 0x0Fu;                     // 420 CMDB all
    // Short HF-SCDB (tag 7, len 6 < 7): ignored
    cta[pos++] = (7u << 5) | 6u;
    cta[pos++] = 0x79u; cta[pos++] = 0u; cta[pos++] = 0u; cta[pos++] = 1u; cta[pos++] = 120u; cta[pos++] = 0x80u;
    // Valid HF-SCDB (tag 7, len 10): ext=0x79, rsvd=0,0, ver=1, tmds=0, flags=0x08 (LTE without SCDC!), FRL=4 (32 Gbps), f=0,
    // VRRmin=48 | VRRmax[9:8]=1, VRRmax[7:0]=0x04 -> 260 Hz
    cta[pos++] = (7u << 5) | 10u;
    cta[pos++] = 0x79u; cta[pos++] = 0u; cta[pos++] = 0u;
    cta[pos++] = 1u; cta[pos++] = 0u; cta[pos++] = 0x08u;
    cta[pos++] = 0x41u; cta[pos++] = 0u; cta[pos++] = (unsigned char)(48u | (1u << 6)); cta[pos++] = 0x04u;
    // Duplicate HF-SCDB (tag 7, len 7): first-wins must preserve 32 Gbps + VRR 48..260
    cta[pos++] = (7u << 5) | 7u;
    cta[pos++] = 0x79u; cta[pos++] = 0u; cta[pos++] = 0u;
    cta[pos++] = 2u; cta[pos++] = 60u; cta[pos++] = 0x80u; cta[pos++] = 0x10u;
    // 5-byte HDMI 1.4b VSDB (len == 5 < 6) immediately followed by a CTA block header
    // whose byte has bit 4 (0x10) set: must NOT read past the block into p[5] for HdmiDc30bit.
    cta[pos++] = (3u << 5) | 5u;
    cta[pos++] = 0x03u; cta[pos++] = 0x0Cu; cta[pos++] = 0x00u; cta[pos++] = 0x10u; cta[pos++] = 0x00u;
    cta[pos++] = (3u << 5) | 16u; // tag 3, len 16 (byte value 0x70 has bit 4 = 0x10 set!)
    cta[pos++] = 0x1Au; cta[pos++] = 0x00u; cta[pos++] = 0x00u;
    cta[pos++] = 3u; cta[pos++] = 0x40u; cta[pos++] = 48u; cta[pos++] = 144u;
    pos += 9;
    cta[2] = (unsigned char)pos;
    FixChecksum(cta);

    CHECK(Bc250EdidParse(edid, sizeof(edid), &info) == BC250_EDID_OK);
    CHECK(!info.HasColorimetry && !info.HasHdrStatic && !Bc250EdidSupportsHdr10(&info));
    CHECK(!info.HdmiDc30bit);
    CHECK(info.HasYCbCr420CapMap && info.YCbCr420CapMapAll && info.YCbCr420CapMapMask == 0ull);
    CHECK(!info.HasFreeSync);
    CHECK(info.HasHfVsdb && info.HfVersion == 1u && !info.HfScdcPresent && !info.HfLte340Scramble);
    CHECK(info.HfMaxFrlGbps == 32ul && info.HfVrrMinHz == 48ul && info.HfVrrMaxHz == 260ul);
    CHECK(Bc250EdidVrrRange(&info, &minHz, &maxHz) && minHz == 48ul && maxHz == 260ul);
    // HDR10 requires SM_TYPE1, and both helpers refuse unusable Info->Reason.
    info.HasColorimetry = 1; info.ColorimetryFlags = BC250_EDID_COLOR_BT2020_RGB;
    info.HasHdrStatic = 1; info.HdrEotf = BC250_EDID_HDR_EOTF_PQ; info.HdrStaticDescriptors = 0u;
    CHECK(!Bc250EdidSupportsHdr10(&info));
    info.HdrStaticDescriptors = BC250_EDID_HDR_SM_TYPE1;
    CHECK(Bc250EdidSupportsHdr10(&info));
    info.Reason = BC250_EDID_CHECKSUM;
    CHECK(!Bc250EdidSupportsHdr10(&info));
    CHECK(!Bc250EdidVrrRange(&info, &minHz, &maxHz) && minHz == 0 && maxHz == 0);
    CHECK(!Bc250EdidSupportsHdr10(0) && !Bc250EdidVrrRange(0, &minHz, &maxHz) && minHz == 0 && maxHz == 0);

    // Wave D2a: EDID 1.4 range offset flags (VESA E-EDID 1.4 Table 3.24 byte 4) and HDMI 2.1 mode-bound VRRmax == 0.
    // Case A: EDID 1.4 with vertical offset 10b (+255 max -> 48..360 Hz) and horizontal offset 10b (+255 max -> 30..400 kHz).
    BuildTv(edid);
    edid[18] = 1; edid[19] = 4; // EDID 1.4
    edid[90 + 4] = 0x0Au;       // vOff=2 (+255 MaxV), hOff=2 (+255 MaxH)
    edid[90 + 5] = 48u; edid[90 + 6] = 105u; // 48 .. 105+255=360 Hz
    edid[90 + 7] = 30u; edid[90 + 8] = 145u; // 30 .. 145+255=400 kHz
    FixChecksum(edid);
    // CTA HF-VSDB with VRRmin=48, VRRmax=0 (mode-bound HDMI 2.1 VRR).
    cta = edid + 128;
    memset(cta, 0, 128);
    cta[0] = 0x02; cta[1] = 0x03; cta[3] = 0x00;
    pos = 4;
    cta[pos++] = (3u << 5) | 10u;
    cta[pos++] = 0xD8u; cta[pos++] = 0x5Du; cta[pos++] = 0xC4u;
    cta[pos++] = 1u; cta[pos++] = 120u; cta[pos++] = 0x80u; cta[pos++] = 0x60u;
    cta[pos++] = 0u; cta[pos++] = 48u; cta[pos++] = 0u; // VRRmin=48, VRRmax=0
    cta[2] = (unsigned char)pos;
    FixChecksum(cta);
    CHECK(Bc250EdidParse(edid, sizeof(edid), &info) == BC250_EDID_OK);
    CHECK(info.HasRange && info.MinVHz == 48ul && info.MaxVHz == 360ul &&
          info.MinHKhz == 30ul && info.MaxHKhz == 400ul);
    CHECK(info.HasHfVsdb && info.HfVrrMinHz == 48ul && info.HfVrrMaxHz == 0ul && info.HfVrrModeBound == 1);
    // Bc250EdidVrrRange still returns only explicit bounded ranges (VRRmax > VRRmin).
    CHECK(!Bc250EdidVrrRange(&info, &minHz, &maxHz) && minHz == 0 && maxHz == 0);

    // Case B: EDID 1.4 both-offset (0x0F -> +255 min & max) vs reserved 0x05 (ignored) vs EDID 1.3 (ignored).
    edid[90 + 4] = 0x0Fu;
    edid[90 + 5] = 45u; edid[90 + 6] = 105u; // 300..360 Hz
    FixChecksum(edid);
    CHECK(Bc250EdidParse(edid, sizeof(edid), &info) == BC250_EDID_OK);
    CHECK(info.MinVHz == 300ul && info.MaxVHz == 360ul && info.MinHKhz == 285ul && info.MaxHKhz == 400ul);
    edid[90 + 4] = 0x05u; // reserved vOff=1, hOff=1 -> must be ignored
    FixChecksum(edid);
    CHECK(Bc250EdidParse(edid, sizeof(edid), &info) == BC250_EDID_OK);
    CHECK(info.MinVHz == 45ul && info.MaxVHz == 105ul && info.MinHKhz == 30ul && info.MaxHKhz == 145ul);
    edid[19] = 3; edid[90 + 4] = 0x0Au; // EDID 1.3 -> byte 4 offsets must NOT apply
    FixChecksum(edid);
    CHECK(Bc250EdidParse(edid, sizeof(edid), &info) == BC250_EDID_OK);
    CHECK(info.MinVHz == 45ul && info.MaxVHz == 105ul && info.MinHKhz == 30ul && info.MaxHKhz == 145ul);
    CHECK(!info.ContinuousFrequency && !info.RangeLimitsOnly);

    // Case C: EDID 1.4 ContinuousFrequency (byte 24 bit 0), RangeLimitsOnly (0xFD byte 10 == 0x01),
    // and truncated 6-byte HF-SCDS with nonzero VRRmax[9:8] rejected for mode-bound VRR.
    edid[19] = 4;
    edid[24] |= 0x01u;
    edid[90 + 10] = 0x01u;
    FixChecksum(edid);
    cta = edid + 128;
    memset(cta, 0, 128);
    cta[0] = 0x02; cta[1] = 0x03; cta[3] = 0x00;
    pos = 4;
    cta[pos++] = (3u << 5) | 9u; // OUI (3) + 6 bytes SCDS (truncated before VRRmax[7:0])
    cta[pos++] = 0xD8u; cta[pos++] = 0x5Du; cta[pos++] = 0xC4u;
    cta[pos++] = 1u; cta[pos++] = 120u; cta[pos++] = 0x80u; cta[pos++] = 0x60u;
    cta[pos++] = 0u; cta[pos++] = 0x40u | 48u; // VRRmin=48, VRRmax[9:8]=1 (truncated)
    cta[2] = (unsigned char)pos;
    FixChecksum(cta);
    CHECK(Bc250EdidParse(edid, sizeof(edid), &info) == BC250_EDID_OK);
    CHECK(info.ContinuousFrequency == 1 && info.RangeLimitsOnly == 1);
    CHECK(info.HasHfVsdb && info.HfVrrMinHz == 0ul && info.HfVrrMaxHz == 0ul && info.HfVrrModeBound == 0);

    // HDMI 1.4b VSDB CEC physical address (OUI 00-0C-03, bytes 4..5 big-endian A.B.C.D):
    // Case D: Valid physical address 1.0.0.0 (0x1000) and duplicate VSDB first-valid-wins.
    cta = edid + 128;
    memset(cta, 0, 128);
    cta[0] = 0x02; cta[1] = 0x03; cta[3] = 0x00;
    pos = 4;
    cta[pos++] = (3u << 5) | 5u;
    cta[pos++] = 0x03u; cta[pos++] = 0x0Cu; cta[pos++] = 0x00u; cta[pos++] = 0x10u; cta[pos++] = 0x00u;
    cta[pos++] = (3u << 5) | 5u;
    cta[pos++] = 0x03u; cta[pos++] = 0x0Cu; cta[pos++] = 0x00u; cta[pos++] = 0x23u; cta[pos++] = 0x45u;
    cta[2] = (unsigned char)pos;
    FixChecksum(cta);
    CHECK(Bc250EdidParse(edid, sizeof(edid), &info) == BC250_EDID_OK);
    CHECK(info.Hdmi == 1 && info.HasCecPhysAddr == 1 && info.CecPhysAddr == 0x1000u);

    // Case E: Invalid 0xFFFF in first VSDB ignored; second VSDB 2.3.4.5 (0x2345) accepted.
    memset(cta, 0, 128);
    cta[0] = 0x02; cta[1] = 0x03; cta[3] = 0x00;
    pos = 4;
    cta[pos++] = (3u << 5) | 5u;
    cta[pos++] = 0x03u; cta[pos++] = 0x0Cu; cta[pos++] = 0x00u; cta[pos++] = 0xFFu; cta[pos++] = 0xFFu;
    cta[pos++] = (3u << 5) | 5u;
    cta[pos++] = 0x03u; cta[pos++] = 0x0Cu; cta[pos++] = 0x00u; cta[pos++] = 0x23u; cta[pos++] = 0x45u;
    cta[2] = (unsigned char)pos;
    FixChecksum(cta);
    CHECK(Bc250EdidParse(edid, sizeof(edid), &info) == BC250_EDID_OK);
    CHECK(info.Hdmi == 1 && info.HasCecPhysAddr == 1 && info.CecPhysAddr == 0x2345u);

    // Case F: Only 0xFFFF or short 3-byte VSDB -> HasCecPhysAddr == 0, CecPhysAddr == 0xFFFF.
    memset(cta, 0, 128);
    cta[0] = 0x02; cta[1] = 0x03; cta[3] = 0x00;
    pos = 4;
    cta[pos++] = (3u << 5) | 5u;
    cta[pos++] = 0x03u; cta[pos++] = 0x0Cu; cta[pos++] = 0x00u; cta[pos++] = 0xFFu; cta[pos++] = 0xFFu;
    cta[2] = (unsigned char)pos;
    FixChecksum(cta);
    CHECK(Bc250EdidParse(edid, sizeof(edid), &info) == BC250_EDID_OK);
    CHECK(info.Hdmi == 1 && info.HasCecPhysAddr == 0 && info.CecPhysAddr == 0xFFFFu);
    memset(cta, 0, 128);
    cta[0] = 0x02; cta[1] = 0x03; cta[3] = 0x00;
    pos = 4;
    cta[pos++] = (3u << 5) | 3u;
    cta[pos++] = 0x03u; cta[pos++] = 0x0Cu; cta[pos++] = 0x00u;
    cta[2] = (unsigned char)pos;
    FixChecksum(cta);
    CHECK(Bc250EdidParse(edid, sizeof(edid), &info) == BC250_EDID_OK);
    CHECK(info.Hdmi == 0 && info.HasCecPhysAddr == 0 && info.CecPhysAddr == 0xFFFFu);
}

int main(void)
{
    TestLabMonitor();
    TestTv();
    TestNegative();
    TestListOverflow();
    TestTargetTimings();
    TestExtendedCapabilities();
    printf("edid_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
