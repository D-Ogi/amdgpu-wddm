/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The monitor's EDID: the parser, and the list of desktop source modes that display.c offers from it. Plain C and
// plain integers with no WDK header, so that driver\kmd\test\edid_test.c compiles this file as the miniport does.
//
// The layout is VESA E-EDID 1.4 (base block), CTA-861 (extension tag 0x02), and VESA DisplayID 1.2/1.3/2.0
// (extension tag 0x70, Type I and Type VII timings and color capabilities in embedded CTA blocks).
// The parser takes only what the driver uses: the identity (manufacturer, product,
// monitor name), the preferred detailed timing, the sizes of the detailed, standard and established timings and of
// the CTA video data block, the range limits, and the audio data (short audio descriptors and the speaker allocation)
// that DP audio step 4 programs into the Azalia endpoint. modeset.c is the owner in the miniport.
#pragma once

#define BC250_EDID_BLOCK 128ul
#define BC250_EDID_MAX_BLOCKS 4ul                       // the base block and up to three extensions are cached
#define BC250_EDID_MAX_BYTES (BC250_EDID_BLOCK * BC250_EDID_MAX_BLOCKS)
#define BC250_EDID_MAX_MODES 48ul
#define BC250_EDID_MAX_SADS 16ul
#define BC250_EDID_MAX_Y420_VICS 16ul
#define BC250_EDID_MAX_CTA_VICS 64ul
#define BC250_EDID_NAME_CHARS 13ul                      // a display descriptor holds 13 characters

// CTA-861 Colorimetry Data Block (extended tag 0x05) byte 0 bits.
#define BC250_EDID_COLOR_XVYCC601     0x01u
#define BC250_EDID_COLOR_XVYCC709     0x02u
#define BC250_EDID_COLOR_SYCC601      0x04u
#define BC250_EDID_COLOR_OPYCC601     0x08u
#define BC250_EDID_COLOR_OPRGB        0x10u
#define BC250_EDID_COLOR_BT2020_CYCC  0x20u
#define BC250_EDID_COLOR_BT2020_YCC   0x40u
#define BC250_EDID_COLOR_BT2020_RGB   0x80u
// CTA-861 Colorimetry Data Block byte 1 bits.
#define BC250_EDID_COLOR_EXT_DCI_P3   0x80u

// CTA-861.3 HDR Static Metadata Data Block (extended tag 0x06) EOTF bits (byte 0).
#define BC250_EDID_HDR_EOTF_SDR       0x01u
#define BC250_EDID_HDR_EOTF_HDR       0x02u
#define BC250_EDID_HDR_EOTF_PQ        0x04u             // SMPTE ST 2084
#define BC250_EDID_HDR_EOTF_HLG       0x08u
// CTA-861.3 Static Metadata Descriptor IDs (byte 1).
#define BC250_EDID_HDR_SM_TYPE1       0x01u

// CTA-861 header byte 3 support flags.
#define BC250_EDID_CTA_YCBCR444       0x20u
#define BC250_EDID_CTA_YCBCR422       0x10u

// HDMI Forum VSDB/SCDB byte 7 YCbCr 4:2:0 deep-color bits.
#define BC250_EDID_HF_DC_420_10BPC    0x01u
#define BC250_EDID_HF_DC_420_12BPC    0x02u
#define BC250_EDID_HF_DC_420_16BPC    0x04u

// Bc250EdidParse's verdict. OK and EXTENSION_DROPPED leave a usable base block; every other value means no EDID.
enum bc250_edid_reason {
    BC250_EDID_OK = 0,
    BC250_EDID_EXTENSION_DROPPED,       // the base block is good; an extension had a bad checksum or was missing
    BC250_EDID_SHORT,                   // fewer than 128 bytes
    BC250_EDID_HEADER,                  // the 8-byte header is not 00 FF FF FF FF FF FF 00
    BC250_EDID_CHECKSUM,                // the base block does not sum to 0 modulo 256
    BC250_EDID_VERSION,                 // not EDID structure version 1
    BC250_EDID_REASON_COUNT
};

// Where a mode came from: a bit each, because the same size can come from several places.
#define BC250_MODE_SRC_NATIVE 0x01u     // the timing the firmware lit (always the first entry of a mode list)
#define BC250_MODE_SRC_DTD 0x02u        // a detailed timing descriptor (base block, CTA extension, or DisplayID Type I/VII)
#define BC250_MODE_SRC_STD 0x04u        // a standard timing
#define BC250_MODE_SRC_EST 0x08u        // an established timing
#define BC250_MODE_SRC_VIC 0x10u        // a CTA short video descriptor
#define BC250_MODE_SRC_COMMON 0x20u     // the driver's list of common desktop sizes

typedef struct _BC250_EDID_TIMING {
    unsigned long PixelClock10Khz;      // 10 kHz units, as the descriptor holds it
    unsigned long HActive, HBlank, HSyncOffset, HSyncWidth;
    unsigned long VActive, VBlank, VSyncOffset, VSyncWidth;
    unsigned long Flags;                // byte 17 of the descriptor (bit 7: interlaced)
} BC250_EDID_TIMING;

typedef struct _BC250_EDID_MODE {
    unsigned long Width, Height, RefreshHz;
    unsigned long Source;               // BC250_MODE_SRC_*
} BC250_EDID_MODE;

// Full progressive target timing. CTA clocks use 1 kHz precision (25.175 MHz
// must not be rounded to a DTD's 10 kHz unit). Flags retain the EDID separate
// digital sync polarity bits. Source sizes and target timings are distinct.
typedef struct _BC250_TARGET_TIMING {
    unsigned long PixelClockKhz;
    unsigned long HActive, HBlank, HSyncOffset, HSyncWidth;
    unsigned long VActive, VBlank, VSyncOffset, VSyncWidth;
    unsigned long Flags;
} BC250_TARGET_TIMING;

// The fastest target timing the parser keeps: what an HBR3 x4 DisplayPort link carries at RGB8 (BD-139). The link,
// the protocol and the sink set the real limit for each target (connector_link.c Plan); connector_link.c asserts that
// this value equals BC250_DP_MAX_PIXEL_KHZ.
#define BC250_TARGET_MAX_PIXEL_KHZ 1080000ul
// GitHub #45 review: the highest refresh that the OTG measurement of a DP mode above DPREFCLK checks (display_tmds.h
// DisplayMeasureFast), and the most frames per half it takes for that refresh (500 Hz over 60 Hz, rounded up).
#define BC250_REFRESH_MEASURE_MAX_HZ 500u
#define BC250_REFRESH_MEASURE_MAX_HALF 9u

int Bc250TargetTimingValid(const BC250_TARGET_TIMING* Timing);
int Bc250TargetTimingEqual(const BC250_TARGET_TIMING* A, const BC250_TARGET_TIMING* B);
unsigned long Bc250TargetRefreshMilliHz(const BC250_TARGET_TIMING* Timing);

// A CTA-861 short audio descriptor, decoded: format code (1 = LPCM), channels (count, not count - 1), the
// sample-rate bit field (bit 0 = 32 kHz .. bit 6 = 192 kHz) and the third byte (LPCM: the sample-size bits).
typedef struct _BC250_EDID_SAD {
    unsigned char Format, Channels, Rates, Byte2;
} BC250_EDID_SAD;

typedef struct _BC250_EDID_INFO {
    unsigned long Reason;               // enum bc250_edid_reason
    unsigned long Blocks;               // blocks that passed their checks (1 + good extensions)
    unsigned long ExtensionsDeclared;   // byte 126 of the base block
    unsigned long Version, Revision;
    unsigned char ManufacturerId[2];    // bytes 8 and 9 as they are on the wire (PnP ID, big endian, 5 bits a letter)
    char Vendor[4];                     // the three letters of the PnP ID
    unsigned long ProductCode;          // bytes 10 and 11, little endian
    int HasName;
    char Name[BC250_EDID_NAME_CHARS + 1];       // the monitor name descriptor (0xFC), trailing LF and blanks cut
    int HasRange;
    int ContinuousFrequency;            // EDID 1.4+ base byte 24 bit 0 (continuous-frequency display)
    int RangeLimitsOnly;                // 0xFD descriptor byte 10 == 0x01 (VESA Range Limits Only)
    unsigned long MinVHz, MaxVHz, MinHKhz, MaxHKhz, MaxPixelClockMhz;
    int HasPreferred;
    BC250_EDID_TIMING Preferred;        // the first detailed timing of the base block
    unsigned long PreferredRefreshMilliHz;
    unsigned long ModeCount;
    BC250_EDID_MODE Modes[BC250_EDID_MAX_MODES];
    unsigned long TargetCount;
    BC250_TARGET_TIMING Targets[BC250_EDID_MAX_MODES];
    unsigned long CtaBlocks;            // CTA extensions (0x02), excluding collections in DisplayID (0x81)
    unsigned long DisplayIdBlocks;      // valid DisplayID 1.2/1.3/2.0 extension blocks (extension tag 0x70)
    int Hdmi;                          // HDMI Licensing VSDB (OUI 000C03), not merely a CTA block
    int HasCecPhysAddr;                // HDMI VSDB bytes 4-5 carry a valid CEC physical address (!= 0xFFFF)
    unsigned short CecPhysAddr;        // packed A.B.C.D (nibbles [15:12].[11:8].[7:4].[3:0]), 0xFFFF when absent
    int BasicAudio;                    // CTA header bit 6: 2-channel LPCM 32/44.1/48 kHz, 16 bit
    unsigned long MaxTmdsClockKhz;      // HDMI VSDB byte 7, 5 MHz units; 0 means not specified
    int HdmiDc30bit;                    // HDMI 1.4b VSDB payload byte 5 bit 4 (DC_30bit, 10 bpc deep color)
    unsigned long SadCount;
    BC250_EDID_SAD Sads[BC250_EDID_MAX_SADS];
    int HasSpeaker;
    unsigned char Speaker;              // the first byte of the speaker allocation data block (bit 0 = FL/FR)
    // Extended CTA-861 / HDMI Forum / FreeSync display capabilities (pure parsed sink facts).
    unsigned char CtaSupportFlags;      // CTA header byte 3 YCbCr444/YCbCr422 bits
    int HasColorimetry;
    unsigned char ColorimetryFlags;     // CTA ext tag 0x05 byte 0 (BC250_EDID_COLOR_*)
    unsigned char ColorimetryExt;       // CTA ext tag 0x05 byte 1 (BC250_EDID_COLOR_EXT_*)
    int HasHdrStatic;
    unsigned char HdrEotf;              // CTA ext tag 0x06 byte 0 (BC250_EDID_HDR_EOTF_*)
    unsigned char HdrStaticDescriptors; // CTA ext tag 0x06 byte 1 (BC250_EDID_HDR_SM_*)
    unsigned char HdrMaxLum;            // raw CTA-861.3 Desired Content Max Luminance (0 if absent)
    unsigned char HdrMaxFall;           // raw CTA-861.3 Desired Content Max Frame-average Luminance
    unsigned char HdrMinLum;            // raw CTA-861.3 Desired Content Min Luminance
    unsigned long CtaVicCount;
    unsigned char CtaVics[BC250_EDID_MAX_CTA_VICS]; // ordered CTA VDB VICs indexed by YCbCr420CapMapMask bits
    unsigned long YCbCr420OnlyCount;
    unsigned char YCbCr420OnlyVics[BC250_EDID_MAX_Y420_VICS]; // CTA ext tag 0x0E 4:2:0-only VICs
    int HasYCbCr420CapMap;
    int YCbCr420CapMapAll;              // CTA ext tag 0x0F with length 1: all CTA SVDs support 4:2:0
    unsigned long long YCbCr420CapMapMask; // CTA ext tag 0x0F bitmask over first 64 CTA SVDs
    int HasHfVsdb;                      // HDMI Forum VSDB (OUI C4-5D-D8) or HF-SCDB (ext tag 0x79)
    unsigned char HfVersion;
    unsigned long HfMaxTmdsClockKhz;    // HF-SCDS byte 5 * 5 MHz; 0 if unspecified
    int HfScdcPresent;                  // HF-SCDS byte 6 bit 7
    int HfScdcReadRequest;              // HF-SCDS byte 6 bit 6 (requires SCDC)
    int HfLte340Scramble;               // HF-SCDS byte 6 bit 3 (requires SCDC)
    unsigned char HfMaxFrlRate;         // HF-SCDS byte 7 bits 7:4 (0..6)
    unsigned long HfMaxFrlGbps;         // decoded 0, 9, 18, 24, 32, 40 or 48 Gbps
    unsigned char HfYCbCr420Dc;         // HF-SCDS byte 7 bits 2:0 (BC250_EDID_HF_DC_420_*)
    unsigned long HfVrrMinHz;           // HF-SCDS byte 9 bits 5:0 (0 if absent)
    unsigned long HfVrrMaxHz;           // HF-SCDS byte 9[7:6] + byte 10 (0 if absent or mode-bound)
    int HfVrrModeBound;                 // 1 when HF-SCDS carries VRRmin > 0 and VRRmax == 0 (active-mode ceiling)
    int HfDsc1p2;                       // HF-SCDS byte 11 bit 7
    int HfDscNative420;                 // HF-SCDS byte 11 bit 6
    int HfDscAllBpp;                    // HF-SCDS byte 11 bit 4 (DSC_All_bpp)
    unsigned char HfDscMaxBpc;          // 0 if no DSC 1.2, else 8/10/12/16
    unsigned char HfDscMaxFrlRate;      // HF-SCDS byte 12 bits 7:4 (0..6)
    unsigned long HfDscMaxFrlGbps;      // decoded 0, 9, 18, 24, 32, 40 or 48 Gbps
    unsigned char HfDscMaxSlices;       // HF-SCDS byte 12 bits 3:0 (HDMI 2.1a Table 10-7 code 1..7, 0 = none)
    unsigned long HfDscTotalChunkBytes; // HF-SCDS byte 13 bits 5:0: (val + 1) * 1024 bytes (0 if absent)
    int HasFreeSync;                    // AMD FreeSync VSDB v1/v2 (OUI 00-00-1A)
    unsigned char FreeSyncVersion;
    unsigned long FreeSyncMinHz;
    unsigned long FreeSyncMaxHz;
} BC250_EDID_INFO;

// Nonzero when the parsed EDID is valid and advertises HDR10 (SMPTE ST 2084 PQ EOTF, CTA-861.3 Static Metadata
// Type 1, and BT.2020 colorimetry).
int Bc250EdidSupportsHdr10(const BC250_EDID_INFO* Info);
// Extracts the sink's explicit VRR refresh range (FreeSync VSDB or HDMI Forum VRR) from a valid parsed EDID.
// Returns nonzero and writes MinHz/MaxHz when an explicit bounded range (MinHz > 0 && MaxHz > MinHz) exists.
// HDMI 2.1 VRRmax == 0 (mode-dependent ceiling) is intentionally deferred to the VRR timing wave.
int Bc250EdidVrrRange(const BC250_EDID_INFO* Info, unsigned long* MinHz, unsigned long* MaxHz);

int Bc250EdidHeaderValid(const unsigned char* Block);
int Bc250EdidChecksumValid(const unsigned char* Block);
// How many bytes an EDID of this base block occupies, from its extension count and capped at BC250_EDID_MAX_BYTES.
unsigned long Bc250EdidTotalBytes(const unsigned char* Base);
// Parses Length bytes. Info is always filled (zeroed first); the return value is Info->Reason.
unsigned long Bc250EdidParse(const unsigned char* Bytes, unsigned long Length, BC250_EDID_INFO* Info);
const char* Bc250EdidReasonText(unsigned long Reason);
// EDID-derived timings only, within the smaller of the adapter/sink and caller
// clock limits. An unknown (zero) link limit admits no targets. No CVT guesses.
unsigned long Bc250EdidTargetList(const BC250_EDID_INFO* Info, unsigned long ClockLimitKhz,
    unsigned long MaxWidth, unsigned long MaxHeight, BC250_TARGET_TIMING* Out, unsigned long Capacity);
// EDID-derived timings bounded only by ClockLimitKhz (bypasses the HDMI 1.4 VSDB MaxTmdsClockKhz clamp
// when an admitted HDMI 2.1 FRL link carries modes above the legacy TMDS ceiling).
unsigned long Bc250EdidTargetListUnclamped(const BC250_EDID_INFO* Info, unsigned long ClockLimitKhz,
    unsigned long MaxWidth, unsigned long MaxHeight, BC250_TARGET_TIMING* Out, unsigned long Capacity);
// Nonzero when Timing matches a CTA-861 VIC that Info advertises as YCbCr 4:2:0-capable (ext 0x0E or 0x0F).
int Bc250EdidTimingAllowsYCbCr420(const BC250_EDID_INFO* Info, const BC250_TARGET_TIMING* Timing);

// ---- the desktop source modes ------------------------------------------------------------------------------------
//
// Every mode is scanned out at the native timing through the scaler, so a source mode must fit inside the native
// active area: no source mode is wider or taller than the native one (the DCN 2.0.1 scaler can also shrink, but
// downscaling needs a higher DPP clock and other DCHUB request settings, which stage A does not program). A mode is
// at least 640x480. The list holds the native mode first, then the sizes the EDID lists, then the common desktop
// sizes, without duplicates, in descending order of width and then height after the native entry.
#define BC250_MODE_LIST_MAX 24ul
#define BC250_MODE_MIN_WIDTH 640ul
#define BC250_MODE_MIN_HEIGHT 480ul

// The start-latched switch EnableDisplayModes (modeset.c): what each level offers.
#define BC250_DISPLAY_MODES_OFF 0ul     // the driver before this feature: no AUX, no descriptor, one mode
#define BC250_DISPLAY_MODES_CENTERED 1ul// EDID and descriptor; smaller modes centered 1:1 (no scaler ratio)
#define BC250_DISPLAY_MODES_SCALED 2ul  // the default: smaller modes scaled (aspect ratio kept, stretched, centered)

typedef struct _BC250_MODE_LIST {
    unsigned long Count;
    BC250_EDID_MODE Modes[BC250_MODE_LIST_MAX];
} BC250_MODE_LIST;

// Builds the list for a native active size. Edid may be NULL (no EDID read). Level BC250_DISPLAY_MODES_OFF gives the
// native mode alone. Returns List->Count; 0 only for a native size of 0.
unsigned long Bc250ModeListBuild(unsigned long NativeWidth, unsigned long NativeHeight, const BC250_EDID_INFO* Edid,
                                 unsigned long Level, BC250_MODE_LIST* List);
// Nonzero when Width x Height is on the list.
int Bc250ModeListHas(const BC250_MODE_LIST* List, unsigned long Width, unsigned long Height);
