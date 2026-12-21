// DCN201 DP SST RGB8/RGB10 stream and generic SDP packet programming.
// Caller serializes the link, quiesces flips for stream setup, and serializes
// DP_SEC_CNTL/AFMT_CNTL updates with DP audio.
#pragma once
#include "../kmd/display_io.h"
#include "../kmd/edid.h"
#include "bc250_hdr_packet.h"

// DCN 2.01 AFMT/DP generic packet slot indices (non-colliding with DP audio ASP/ATP/AIP/ACM).
#define BC250_DP_GSP_VSC           0u
#define BC250_DP_GSP_HDR_DRM       3u
#define BC250_DP_GSP_MASK_VSC      (1u << BC250_DP_GSP_VSC)
#define BC250_DP_GSP_MASK_HDR_DRM  (1u << BC250_DP_GSP_HDR_DRM)

long Bc250DpStreamProgram(BC250_DISP_IO* Io,const BC250_TARGET_TIMING* Timing);
// Programs a DP SST stream for RGB 8 or 10 bpc with optional BT.2020 RGB + VSC SDP signaling.
// Bt2020Rgb != 0 requires UseVscSdp != 0.
long Bc250DpStreamProgramEx(BC250_DISP_IO* Io,const BC250_TARGET_TIMING* Timing,
    unsigned Bpc,int Bt2020Rgb,int UseVscSdp);
long Bc250DpStreamBlank(BC250_DISP_IO* Io);
// Rate is the DPCD 8b/10b link rate code (6 = RBR, 10 = HBR, 20 = HBR2, 30 = HBR3).
long Bc250DpStreamUnblank(BC250_DISP_IO* Io,unsigned PixelClockKhz,unsigned Rate);
// Programs AFMT generic packet RAM for Slot (BC250_DP_GSP_VSC or BC250_DP_GSP_HDR_DRM) and
// enables that GSP slot in DP0_DP_SEC_CNTL via RMW without disturbing DP audio bits.
long Bc250DpInfoPacketWrite(BC250_DISP_IO* Io,unsigned Slot,const BC250_HDR_PACKET* Packet);
// Disables the requested GSP slots (subset of BC250_DP_GSP_MASK_VSC | BC250_DP_GSP_MASK_HDR_DRM)
// via RMW without disturbing DP audio bits; clears DP_SEC_STREAM_ENABLE only when no other
// DP_SEC_CNTL consumer bit remains enabled.
long Bc250DpInfoPacketsStop(BC250_DISP_IO* Io,unsigned SlotMask);
