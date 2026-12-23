/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Pure-C, WDK-free external HDMI transmitter bridge core for PlayStation 5 (Oberon).
 * Operates strictly through injected BC250_PS5_BRIDGE_IO callbacks with zero file-scope
 * mutable state so the exact same translation unit compiles in both bc250kmd and host tests. */
#ifndef BC250_PS5_BRIDGE_H
#define BC250_PS5_BRIDGE_H

#include <stddef.h>
#include "display_io.h"
#include "edid.h"
#include "dpaudio_seq.h"
#include "device_profile.h"

#define BC250_PS5_MAX_REJECTED_MODES 16u
#define BC250_PS5_DEFAULT_BUDGET_MS  5000ul
#define BC250_PS5_DDC_EDID_ADDR      0x50u
#define BC250_PS5_DDC_SEGMENT_ADDR   0x30u
#define BC250_PS5_MAX_PIXEL_KHZ      1200000ul
#define BC250_PS5_TMDS_MAX_KHZ       600000ul
#define BC250_PS5_TMDS_SCDC_KHZ      340000ul

/* Abstract bridge control opcodes issued through BC250_PS5_BRIDGE_IO.CtrlCmd. */
#define BC250_PS5_CTRL_HDCP_MODE     0x01u
#define BC250_PS5_CTRL_OUTPUT_START  0x03u
#define BC250_PS5_CTRL_HPD_EVENT     0x04u
#define BC250_PS5_CTRL_AUDIO_MUTE    0x05u

typedef enum _BC250_PS5_BRIDGE_STATE {
    BC250_PS5_BRIDGE_UNINITIALIZED = 0,
    BC250_PS5_BRIDGE_PROBED        = 1, /* Bridge identity verified; video not yet reprogrammed */
    BC250_PS5_BRIDGE_ACTIVE        = 2, /* Mode applied and output unblanked */
    BC250_PS5_BRIDGE_BLANKED       = 3, /* Output muted/blanked cleanly */
    BC250_PS5_BRIDGE_SUSPENDED     = 4, /* Saved across D3; requires Resume before Active */
    BC250_PS5_BRIDGE_FAULTED       = 5  /* Bus error occurred; output forced blank until recovery */
} BC250_PS5_BRIDGE_STATE;

typedef enum _BC250_PS5_BRIDGE_TYPE {
    BC250_PS5_BRIDGE_TYPE_NONE   = 0,
    BC250_PS5_BRIDGE_TYPE_FLAVA3 = 2,   /* Matches BC250_BRIDGE_PS5_FLAVA3 */
    BC250_PS5_BRIDGE_TYPE_VERDE  = 3    /* Matches BC250_BRIDGE_PS5_VERDE */
} BC250_PS5_BRIDGE_TYPE;

typedef enum _BC250_PS5_COLOR_FORMAT {
    BC250_PS5_COLOR_RGB_FULL    = 0,    /* 8 bpc RGB 4:4:4 full range (default) */
    BC250_PS5_COLOR_RGB_LIMITED = 1,    /* RGB 4:4:4 limited range */
    BC250_PS5_COLOR_YCBCR_422   = 2,    /* YCbCr 4:2:2 (8/10 bpc, FRL 4K100/120) */
    BC250_PS5_COLOR_YCBCR_444   = 3,    /* YCbCr 4:4:4 */
    BC250_PS5_COLOR_YCBCR_420   = 4     /* YCbCr 4:2:0 (FRL fallback) */
} BC250_PS5_COLOR_FORMAT;

typedef enum _BC250_PS5_TRANSPORT_MODE {
    BC250_PS5_TRANSPORT_TMDS = 0,       /* HDMI 1.4/2.0 TMDS (<= 600 MHz) */
    BC250_PS5_TRANSPORT_FRL  = 1        /* HDMI 2.1 FRL (gated off by default) */
} BC250_PS5_TRANSPORT_MODE;

typedef enum _BC250_PS5_HPD_EVENT {
    BC250_PS5_HPD_UNCHANGED    = 0,
    BC250_PS5_HPD_CONNECTED    = 1,
    BC250_PS5_HPD_DISCONNECTED = 2,
    BC250_PS5_HPD_REPLUGGED    = 3
} BC250_PS5_HPD_EVENT;

typedef struct _BC250_PS5_BRIDGE_HW_INFO {
    BC250_PS5_BRIDGE_TYPE BridgeType;    /* FLAVA3 (2) or VERDE (3) */
    unsigned char         TmdsPolarity;  /* 0 = normal, 1 = reverse */
    unsigned char         TmdsChSwap;    /* 0 = normal, 1 = swapped */
    unsigned char         DpPolarity;    /* 0x00..0x0F bitmask per lane, or 0xFF = firmware default */
    unsigned char         DpChSwap;      /* 2-bit-per-lane permutation, or 0xFF = firmware default */
    unsigned char         DigInstance;   /* 0 (DIG0/DP0, Fat) or 1 (DIG1/DP1, Slim) */
    unsigned char         MaxFrlRate;    /* 0..4 (bridge-reported trained/supported FRL rate; 0 = TMDS only) */
} BC250_PS5_BRIDGE_HW_INFO;

typedef struct _BC250_PS5_BRIDGE_POLICY {
    int           AllowFrl;           /* Default 0 (disabled until real-board verified) */
    int           AllowVerdeModeset;  /* Default 0 (preserve firmware picture on VERDE) */
    int           AllowExtendedModes; /* Default 1 on FLAVA3 (manual TMDS <= 600 MHz), 0 on VERDE */
    int           HpdDebounceSamples; /* Consecutive matching HPD samples required (default 2, max 8) */
    unsigned long HpdDebounceMs;      /* Delay between debounce samples (default 10 ms) */
} BC250_PS5_BRIDGE_POLICY;

/* Bridge 16-bit internal register operations. */
typedef long (*BC250_PS5_REG_WRITE_FN)(void* Context, unsigned short Reg,
                                       const unsigned char* Data, unsigned long Length);
typedef long (*BC250_PS5_REG_READ_FN)(void* Context, unsigned short Reg,
                                      unsigned char* Data, unsigned long Length);
typedef long (*BC250_PS5_REG_MASK_FN)(void* Context, unsigned short Reg,
                                      unsigned char Value, unsigned char Mask);
typedef long (*BC250_PS5_REG_WAIT_FN)(void* Context, unsigned short Reg,
                                      unsigned char Mask, int ExpectSet, unsigned long TimeoutMs);
typedef long (*BC250_PS5_CTRL_CMD_FN)(void* Context, unsigned char OpCode, unsigned char Value);

/* Standard 7-bit I2C / I2C-over-AUX transfer for DDC EDID (slave 0x50, segment 0x30). */
typedef long (*BC250_PS5_I2C_XFER_FN)(void* Context, unsigned char SlaveAddr7,
                                      const unsigned char* WriteBuf, unsigned long WriteLen,
                                      unsigned char* ReadBuf, unsigned long ReadLen);

/* Platform/firmware queries: bridge identity/wiring, HPD sense, and bounded passive delay. */
typedef long (*BC250_PS5_QUERY_CAPS_FN)(void* Context, BC250_PS5_BRIDGE_HW_INFO* OutInfo);
typedef long (*BC250_PS5_QUERY_HPD_FN)(void* Context, int* OutConnected);
typedef long (*BC250_PS5_DELAY_MS_FN)(void* Context, unsigned long Milliseconds);

typedef struct _BC250_PS5_BRIDGE_IO {
    void*                   Context;
    BC250_PS5_REG_WRITE_FN  RegWrite;    /* Multi-byte write to 16-bit bridge register */
    BC250_PS5_REG_READ_FN   RegRead;     /* Multi-byte read from 16-bit bridge register */
    BC250_PS5_REG_MASK_FN   RegMask;     /* Masked RMW: reg = (reg & ~Mask) | (Value & Mask) */
    BC250_PS5_REG_WAIT_FN   RegWait;     /* Poll until (reg & Mask) == Mask (ExpectSet=1) or == 0 (ExpectSet=0) */
    BC250_PS5_CTRL_CMD_FN   CtrlCmd;     /* Bridge control opcodes */
    BC250_PS5_I2C_XFER_FN   I2cTransfer; /* 7-bit I2C/AUX bus transfer (EDID 0x50 / segment 0x30) */
    BC250_PS5_QUERY_CAPS_FN QueryCaps;   /* Read bridge IC type + lane polarity/swap fuses */
    BC250_PS5_QUERY_HPD_FN  QueryHpd;    /* Read live HPD pin / controller sense */
    BC250_PS5_DELAY_MS_FN   DelayMs;     /* Bounded passive sleep/delay */
    BC250_DISP_IO*          DcnIo;       /* Optional allow-listed DCN 2.01 BAR5 MMIO accessor */
    unsigned long           BudgetMs;    /* Max cumulative delay per operation (0 = default 5000 ms) */
    unsigned long           SpentMs;     /* Cumulative delay spent in current operation */
} BC250_PS5_BRIDGE_IO;

typedef struct _BC250_PS5_MODE_PLAN {
    BC250_TARGET_TIMING      Timing;
    BC250_PS5_TRANSPORT_MODE Transport;
    BC250_PS5_COLOR_FORMAT   ColorFormat;
    unsigned long            BitsPerComponent; /* 8 (default) or 10 (FRL only) */
    unsigned char            CtaVic;           /* 0 for non-CTA manual timing; 16/63/97/117..120 etc. */
    unsigned char            BridgeSelector;   /* FLAVA3 0x7227 selector byte */
    int                      ManualTiming;     /* 1 = write 0x7042..0x7079 manual counters */
    int                      Scrambling;       /* 1 = TMDS > 340 MHz (SCDC bit 0+1) */
    int                      Bt2020;           /* 0 = BT.709 / sRGB (default); 1 = BT.2020 */
} BC250_PS5_MODE_PLAN;

typedef struct _BC250_PS5_AUDIO_ACR {
    unsigned long DpAudN;         /* 0x80000ul (FLAVA3) or 0x8000ul (VERDE) */
    unsigned long AcrN;           /* HDMI Audio Clock Regeneration N */
    unsigned long AcrCts;         /* HDMI Audio Clock Regeneration CTS */
    unsigned char SpeakerCa;      /* CTA-861 Audio InfoFrame Byte 4 Channel Allocation */
    unsigned char ChannelCount;   /* 2..8 */
} BC250_PS5_AUDIO_ACR;

typedef struct _BC250_PS5_AUDIO_CONFIG {
    unsigned long Channels;       /* 2..8 LPCM channels */
    unsigned long SampleRateHz;   /* 32000, 44100, 48000, 88200, 96000, 176400, 192000 */
    unsigned long BitsPerSample;  /* 16, 20, or 24 */
    unsigned long PixelClockKhz;  /* Active video pixel clock in kHz for ACR N/CTS */
    int           Muted;          /* 1 = mute bridge audio output; 0 = configure & unmute */
} BC250_PS5_AUDIO_CONFIG;

typedef struct _BC250_PS5_BRIDGE_CORE {
    BC250_PS5_BRIDGE_STATE   State;
    BC250_PS5_BRIDGE_HW_INFO Hw;
    BC250_PS5_BRIDGE_POLICY  Policy;
    BC250_PS5_BRIDGE_IO      Io;

    /* HPD & connection tracking */
    int           Connected;
    unsigned long Generation;          /* Incremented on every connect/disconnect edge */

    /* Cached validated EDID */
    int             EdidValid;
    unsigned long   EdidLength;
    unsigned char   EdidRaw[BC250_EDID_MAX_BYTES]; /* 512 bytes (up to 4 blocks) */
    BC250_EDID_INFO EdidInfo;
    int             SinkScdcScrambling;/* 1 if CTA HF-VSDB supports >340 MHz scrambling */
    unsigned char   SinkMaxFrlRate;    /* 0..6 from CTA HF-VSDB byte 7 high nibble */
    int             SinkSupports422;   /* 1 if CTA header bit 4 (YCbCr 4:2:2) set */

    /* Heap-resident scratch buffers (kept off the kernel stack for stackbudget compliance). */
    unsigned char   EdidScratch[BC250_EDID_MAX_BYTES];
    BC250_EDID_INFO EdidScratchInfo;

    /* Active & previous mode plans (for deterministic rollback on bus error) */
    int                 HasActiveMode;
    BC250_PS5_MODE_PLAN ActiveMode;
    int                 HasPreviousMode;
    BC250_PS5_MODE_PLAN PreviousMode;
    int                 ScramblingActive; /* Tracks whether SCDC TMDS_Config was written = 0x03 */
    int                 ReprogrammedByDriver; /* 1 after ApplyMode has programmed bridge video */

    /* Per-connection rejected mode table (cleared on HPD generation change) */
    unsigned long       RejectedCount;
    BC250_TARGET_TIMING RejectedModes[BC250_PS5_MAX_REJECTED_MODES];

    /* Audio state */
    int                 AudioConfigured;
    int                 AudioMuted;
    BC250_PS5_AUDIO_ACR LastAudio;

    /* Diagnostic counters */
    unsigned long BusErrors;
    unsigned long Rollbacks;
    unsigned long EdidRetries;
    long          LastError;
} BC250_PS5_BRIDGE_CORE;

/* Lifecycle */
long Bc250Ps5BridgeInit(BC250_PS5_BRIDGE_CORE* Core, const BC250_PS5_BRIDGE_IO* Io,
                        const BC250_PS5_BRIDGE_POLICY* Policy);
long Bc250Ps5BridgeReinit(BC250_PS5_BRIDGE_CORE* Core);
void Bc250Ps5BridgeCleanup(BC250_PS5_BRIDGE_CORE* Core);

/* EDID read & validation */
long Bc250Ps5BridgeReadEdid(BC250_PS5_BRIDGE_CORE* Core, unsigned char* OutBuf,
                            unsigned long Capacity, unsigned long* OutBytes);
long Bc250Ps5BridgeIngestEdid(BC250_PS5_BRIDGE_CORE* Core, const unsigned char* RawBytes,
                              unsigned long Length);

/* HPD debounce & connection tracking */
long Bc250Ps5BridgeQueryHpd(BC250_PS5_BRIDGE_CORE* Core, int* OutConnected,
                            BC250_PS5_HPD_EVENT* OutEvent);

/* Timing classification, mode admission & atomic apply with rollback */
unsigned char Bc250Ps5MatchCtaVic(const BC250_TARGET_TIMING* Timing);
long Bc250Ps5BridgePrepareMode(const BC250_PS5_BRIDGE_CORE* Core, const BC250_TARGET_TIMING* Timing,
                               BC250_PS5_MODE_PLAN* OutPlan);
long Bc250Ps5BridgeApplyMode(BC250_PS5_BRIDGE_CORE* Core, const BC250_PS5_MODE_PLAN* Plan);

/* Output blanking */
long Bc250Ps5BridgeBlankOutput(BC250_PS5_BRIDGE_CORE* Core, int Blank);

/* Audio helpers & configuration */
unsigned long Bc250Ps5BridgeDpAudioN(const BC250_PS5_BRIDGE_CORE* Core);
long Bc250Ps5BridgeComputeAudioAcr(const BC250_PS5_BRIDGE_CORE* Core, unsigned long Channels,
                                   unsigned long SampleRateHz, unsigned long BitsPerSample,
                                   unsigned long PixelClockKhz, BC250_PS5_AUDIO_ACR* OutAcr);
long Bc250Ps5BridgeConfigureAudio(BC250_PS5_BRIDGE_CORE* Core, const BC250_PS5_AUDIO_CONFIG* Cfg);

#endif
