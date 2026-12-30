/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Random EDID data through the real parser (edid.c). A monitor, a dongle or a damaged cable decides these bytes, and
 * the parser runs in the kernel. edid_test.c holds the known answers; this test holds what is true for every input:
 *   - no access outside the data or the result. The data is a heap block of its exact length, and run_edid_random.ps1
 *     builds with the address and undefined-behaviour sanitizers.
 *   - every count stays in its array, and the reason is one that has a text.
 *   - every target timing is valid, there is no second copy of one, and its refresh rate is the exact quotient.
 *   - the mode list starts with the native mode, goes down in size and holds nothing larger than the native mode.
 *   - the answer depends on the data alone, never on the old content of the result.
 * The generator writes real block structures, because pure noise stops at the first checksum. Seen counts what the
 * parser accepted: a generator that no longer reaches a part of the parser fails the test.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sanitizer/common_interface_defs.h>
#include "edid.h"

#define ROUNDS 150000ul

static unsigned long round_now;
#define NEED(x) do { if (!(x)) { printf("FAIL round %lu line %d: %s\n", round_now, __LINE__, #x); exit(1); } } while (0)

/* A sanitizer ends the program itself. The gate takes only a FAIL line as the verdict of a test. */
static void Stopped(void)
{
    printf("FAIL round %lu: a sanitizer stopped the parser\n", round_now);
    fflush(stdout);
}

static unsigned long long state = 0x9E3779B97F4A7C15ull;

static unsigned int Random(unsigned int below)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return (unsigned int)((state >> 32) % below);
}

static int Often(void) { return Random(8) != 0; }
static unsigned char Byte(void) { return (unsigned char)Random(256); }
static void Fill(unsigned char* p, unsigned int n) { while (n--) *p++ = Byte(); }

/* The last byte of a block, or of a DisplayID section, makes the sum of all its bytes 0. */
static void Seal(unsigned char* first, unsigned char* last)
{
    unsigned int sum = 0;

    while (first < last) sum += *first++;
    *last = (unsigned char)(0u - sum);
}

/* A detailed timing with a blanking that fits its sync, so that most of them are valid. */
static void PutTiming(unsigned char* d)
{
    static const unsigned short active[][2] = { { 1920, 1080 }, { 2560, 1440 }, { 3840, 2160 }, { 1280, 800 }, { 640, 480 } };
    const unsigned int k = Random(5), clock = 2500u + Random(57000u), hblank = 80u + Random(400u), vblank = 20u + Random(80u);
    const unsigned int h = active[k][0], v = active[k][1];

    Fill(d, 18);
    if (!Often()) return;
    d[0] = (unsigned char)clock;
    d[1] = (unsigned char)(clock >> 8);
    d[2] = (unsigned char)h;
    d[3] = (unsigned char)hblank;
    d[4] = (unsigned char)(((h >> 8) << 4) | (hblank >> 8));
    d[5] = (unsigned char)v;
    d[6] = (unsigned char)vblank;
    d[7] = (unsigned char)(((v >> 8) << 4) | (vblank >> 8));
    d[8] = 8;
    d[9] = 32;
    d[10] = 0x35;
    d[11] = 0;
    d[17] = (unsigned char)(0x18u | (Random(4) << 1));
}

static void PutBase(unsigned char* b, unsigned int extensions)
{
    static const unsigned char header[8] = { 0, 255, 255, 255, 255, 255, 255, 0 };
    unsigned int i;

    Fill(b, 128);
    memcpy(b, header, sizeof(header));
    b[18] = 1;
    b[19] = (unsigned char)(3u + Random(2));
    for (i = 54; i < 126; i += 18) {
        if (i == 54 || Random(3) == 0) {
            PutTiming(b + i);
        } else {
            b[i] = b[i + 1] = b[i + 2] = b[i + 4] = 0;
            b[i + 3] = (unsigned char)(Random(4) ? 0xFAu + Random(6) : Byte());
        }
    }
    b[126] = (unsigned char)extensions;
}

/* One CTA-861 data block of at most Room bytes with its header. The result is its length. */
static unsigned int PutDataBlock(unsigned char* b, unsigned int room)
{
    static const unsigned char tag[] = { 1, 2, 2, 3, 3, 3, 4, 7, 7, 7, 7, 7 };
    static const unsigned char oui[][3] = { { 0x03, 0x0C, 0x00 }, { 0xD8, 0x5D, 0xC4 }, { 0x1A, 0x00, 0x00 } };
    static const unsigned char extended[] = { 0x05, 0x06, 0x0E, 0x0F, 0x79 };
    const unsigned int kind = Often() ? tag[Random(sizeof(tag))] : Random(8);
    unsigned int len = Random(Random(4) ? 13 : 32);

    if (len + 1 > room) len = room - 1;
    b[0] = (unsigned char)((kind << 5) | (Often() ? len : Random(32)));      /* or a length that is not true */
    Fill(b + 1, len);
    if (kind == 3 && len >= 3 && Often()) {
        memcpy(b + 1, oui[Random(3)], 3);
        if (len >= 7 && Often()) {
            b[4] = (unsigned char)(1u + Random(3));
            b[6] = (unsigned char)(30u + Random(30));
        }
    }
    if (kind == 7 && len >= 1 && Often()) b[1] = extended[Random(sizeof(extended))];
    return len + 1;
}

static void PutCta(unsigned char* b)
{
    const unsigned int end = Often() ? 4u + Random(124) : Byte();
    unsigned int at = 4;

    Fill(b, 128);
    b[0] = 0x02;
    b[1] = (unsigned char)(Often() ? 3 : Random(4));
    b[2] = (unsigned char)end;
    while (at < end && at < 127) at += PutDataBlock(b + at, 127u - at < 2u ? 1u : 127u - at);
    if (Often()) b[2] = (unsigned char)(at < 127 ? at : end);      /* the last block ends where the timings start */
    for (at = b[2]; at >= 4 && at + 18 <= 127 && Often(); at += 18) PutTiming(b + at);
}

/* Use both known HDR10 data and collections with arbitrary block tags and lengths. */
static void PutDisplayIdCta(unsigned char* b, unsigned int len)
{
    static const unsigned char hdr[] = { 0xE3, 5, 0x80, 0, 0xE3, 6, 5, 1 };
    unsigned int at = 0;
    if (len >= sizeof(hdr) && Random(2)) {
        memcpy(b, hdr, sizeof(hdr));
        at = (unsigned int)sizeof(hdr);
    }
    while (at < len) at += PutDataBlock(b + at, len - at);
}

/* A DisplayID section with timing blocks, CTA collections and unknown blocks. */
static void PutDisplayId(unsigned char* b)
{
    static const unsigned char versions[] = { 0x12, 0x13, 0x20 };
    unsigned int at = 5, end;

    Fill(b, 128);
    b[0] = 0x70;
    b[1] = versions[Random(3)];
    b[2] = (unsigned char)(Often() ? Random(122) : Byte());
    end = 5u + b[2];
    while (end <= 126 && at + 3 <= end) {
        unsigned int len = Random(4) ? 20u * (1u + Random(4)) : Random(64), k;

        if (at + 3 + len > end) len = end - at - 3;
        b[at] = (unsigned char)(Often() ? (b[1] >= 0x20 ? 0x22 : 0x03) : Byte());
        b[at + 2] = (unsigned char)len;
        if (Random(4) == 0) {
            b[at] = 0x81;
            b[at + 1] = 0;
            PutDisplayIdCta(b + at + 3, len);
            at += 3 + len;
            continue;
        }
        for (k = 0; k + 20 <= len; k += 20) {
            static const unsigned char timing[20] = { 0xB3, 0xD0, 0x00, 0x00, 0x7F, 0x07, 0x17, 0x01, 0x57, 0x80,
                                                      0x2B, 0x00, 0x37, 0x04, 0x2C, 0x00, 0x03, 0x80, 0x04, 0x00 };
            memcpy(b + at + 3 + k, timing, sizeof(timing));
            b[at + 3 + k] = Byte();
            if (!Often()) b[at + 3 + k + Random(20)] = Byte();
        }
        at += 3 + len;
    }
    if (end <= 126) Seal(b + 1, b + end);
}

/* What the parser accepted over all rounds. */
static struct {
    unsigned long Usable, Timings, Vics, Audio, Hdmi, HfDsc, HfVrr, FreeSync, Hdr, Speaker, Y420, Map;
    unsigned long DisplayId, EmbeddedHdr, Full, Modes;
} seen;

static void Count(const BC250_EDID_INFO* info, unsigned long displayIdOnly)
{
    seen.Usable += info->Reason == BC250_EDID_OK;
    seen.Timings += info->TargetCount > 1;
    seen.Vics += info->CtaVicCount != 0;
    seen.Audio += info->SadCount != 0;
    seen.Hdmi += info->MaxTmdsClockKhz != 0;
    seen.HfDsc += info->HfDscTotalChunkBytes != 0;
    seen.HfVrr += info->HfVrrMinHz != 0;
    seen.FreeSync += info->HasFreeSync != 0;
    seen.Hdr += info->HasHdrStatic != 0;
    seen.Speaker += info->HasSpeaker != 0;
    seen.Y420 += info->YCbCr420OnlyCount != 0;
    seen.Map += info->YCbCr420CapMapMask != 0;
    seen.DisplayId += displayIdOnly && info->TargetCount > 4;      /* the base block holds 4 at most */
    seen.EmbeddedHdr += displayIdOnly && !info->CtaBlocks && Bc250EdidSupportsHdr10(info);
    seen.Full += info->CtaVicCount == BC250_EDID_MAX_CTA_VICS;
}

static void CheckTimings(const BC250_EDID_INFO* info)
{
    unsigned long i, j;

    for (i = 0; i < info->TargetCount; i++) {
        const BC250_TARGET_TIMING* t = &info->Targets[i];
        unsigned long long total;

        NEED(Bc250TargetTimingValid(t));
        for (j = 0; j < i; j++) {
            const BC250_TARGET_TIMING* u = &info->Targets[j];
            NEED(t->PixelClockKhz != u->PixelClockKhz || t->HActive != u->HActive || t->HBlank != u->HBlank ||
                 t->VActive != u->VActive || t->VBlank != u->VBlank);
        }
        total = (unsigned long long)(t->HActive + t->HBlank) * (t->VActive + t->VBlank);
        NEED(Bc250TargetRefreshMilliHz(t) == ((unsigned long long)t->PixelClockKhz * 1000000ull + total / 2) / total);
    }
}

static void CheckModes(const BC250_EDID_INFO* info)
{
    BC250_MODE_LIST list;
    unsigned long i, n = Bc250ModeListBuild(3840, 2160, info, BC250_DISPLAY_MODES_SCALED, &list);

    NEED(n >= 1 && n <= BC250_MODE_LIST_MAX);
    NEED(list.Modes[0].Width == 3840 && list.Modes[0].Height == 2160);
    for (i = 1; i < n; i++) {
        NEED(list.Modes[i].Width >= BC250_MODE_MIN_WIDTH && list.Modes[i].Width <= 3840);
        NEED(list.Modes[i].Height >= BC250_MODE_MIN_HEIGHT && list.Modes[i].Height <= 2160);
        NEED(i == 1 || list.Modes[i - 1].Width > list.Modes[i].Width ||
             (list.Modes[i - 1].Width == list.Modes[i].Width && list.Modes[i - 1].Height > list.Modes[i].Height));
    }
    seen.Modes += n > 1;
}

static void Round(void)
{
    static unsigned char made[128 * 6];
    BC250_TARGET_TIMING out[BC250_EDID_MAX_MODES];
    BC250_EDID_INFO info, again;
    const unsigned int extensions = Random(5);
    unsigned long i, len = 128ul * (extensions + 1u), lo, hi, displayIdOnly = extensions != 0;
    unsigned char* data;

    PutBase(made, Often() ? extensions : Byte());
    for (i = 1; i <= extensions; i++) {
        unsigned char* b = made + i * 128;
        switch (Random(8)) {
        case 0: Fill(b, 128); displayIdOnly = 0; break;
        case 1: case 2: PutDisplayId(b); break;
        default: PutCta(b); displayIdOnly = 0; break;
        }
    }
    for (i = Random(6); i > 4; i--) made[Random((unsigned int)len)] = Byte();       /* damage before the checksum */
    for (i = 0; i <= extensions; i++)
        if (Random(32)) Seal(made + i * 128, made + i * 128 + 127);
    if (!Random(16)) len = Random((unsigned int)len + 1u);                          /* a read that stopped early */
    data = (unsigned char*)malloc(len ? len : 1);
    NEED(data != NULL);
    memcpy(data, made, len);

    memset(&info, 0xA5, sizeof(info));
    NEED(Bc250EdidParse(data, len, &info) == info.Reason);
    NEED(info.Reason < BC250_EDID_REASON_COUNT && Bc250EdidReasonText(info.Reason) != NULL);
    NEED(info.ModeCount <= BC250_EDID_MAX_MODES && info.TargetCount <= BC250_EDID_MAX_MODES);
    NEED(info.SadCount <= BC250_EDID_MAX_SADS && info.CtaVicCount <= BC250_EDID_MAX_CTA_VICS);
    NEED(info.YCbCr420OnlyCount <= BC250_EDID_MAX_Y420_VICS && info.Blocks <= BC250_EDID_MAX_BLOCKS);
    NEED(info.Name[BC250_EDID_NAME_CHARS] == 0);
    CheckTimings(&info);
    CheckModes(&info);
    NEED(Bc250EdidTargetList(&info, 600000, 4096, 2160, out, 7) <= 7);
    for (i = Bc250EdidTargetListUnclamped(&info, 1080000, 8192, 8192, out, BC250_EDID_MAX_MODES); i-- > 0; )
        (void)Bc250EdidTimingAllowsYCbCr420(&info, &out[i]);
    if (Bc250EdidVrrRange(&info, &lo, &hi)) NEED(lo > 0 && hi > lo);
    Count(&info, displayIdOnly);

    memset(&again, 0x5A, sizeof(again));
    (void)Bc250EdidParse(data, len, &again);
    NEED(memcmp(&info, &again, sizeof(info)) == 0);
    free(data);
}

int main(void)
{
    int blind = 0;

    __sanitizer_set_death_callback(Stopped);
    for (round_now = 0; round_now < ROUNDS; round_now++) Round();
#define REACHED(x) do { printf("%s %lu, ", #x, seen.x); if (seen.x < 100ul) blind = 1; } while (0)
    REACHED(Usable); REACHED(Timings); REACHED(Vics); REACHED(Audio); REACHED(Hdmi); REACHED(HfDsc); REACHED(HfVrr);
    REACHED(FreeSync); REACHED(Hdr); REACHED(Speaker); REACHED(Y420); REACHED(Map); REACHED(DisplayId); REACHED(Full);
    REACHED(EmbeddedHdr); REACHED(Modes);
    printf("\n%s edid random: %lu rounds\n", blind ? "FAIL a part of the parser is not reached," : "PASS", ROUNDS);
    return blind;
}
