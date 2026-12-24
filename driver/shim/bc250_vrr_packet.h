/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Project adapter: PolyForm Noncommercial 1.0.0, see LICENSE.md and NOTICE.
// Pure-C builders for VRR / Adaptive-Sync wire packets:
// - AMD FreeSync SPD InfoFrame v1/v2/v3 (HDMI and DP SDP v1.2 / v1.3)
// - DisplayPort Adaptive-Sync SDP v1/v2 (HB1 = 0x22)
// - HDMI 2.1 Video Timing Extended Metadata (VTEM) EMP (HB0 = 0x7F)
// Plain C, no WDK header, no floating point, host-testable identically to the KMD.
#pragma once
#include "bc250_hdr_packet.h"

enum BC250_VRR_STATE {
    BC250_VRR_STATE_UNSUPPORTED     = 0u,
    BC250_VRR_STATE_DISABLED        = 1u,
    BC250_VRR_STATE_INACTIVE        = 2u,
    BC250_VRR_STATE_ACTIVE_VARIABLE = 3u,
    BC250_VRR_STATE_ACTIVE_FIXED    = 4u,
};

// Builds an AMD FreeSync Source Product Descriptor InfoFrame (OUI 00-00-1A) for HDMI
// or DisplayPort SDP. Mirrors Linux AMD DC modules/freesync/freesync.c
// build_vrr_infopacket_v1/v2/v3 and build_vrr_infopacket_sdp_v1_3.
// Version must be 1, 2, or 3. PackSdpV13 applies only when IsDp is nonzero.
// Returns 1 on success, 0 on invalid arguments (Out is zeroed on failure if non-NULL).
int Bc250VrrBuildFreeSyncSpd(int IsDp, unsigned Version, unsigned State,
    unsigned MinHz, unsigned MaxHz, unsigned FixedHz, int PackSdpV13,
    BC250_HDR_PACKET* Out);

// Builds a DisplayPort Adaptive-Sync SDP (HB1 = 0x22) v1 or v2 (AVT mode).
// Mirrors Linux AMD DC modules/info_packet/info_packet.c
// mod_build_adaptive_sync_infopacket_v1/v2.
// Version 1 ignores VTotal; Version 2 requires 0 < VTotal <= 0xFFFF.
// Returns 1 on success, 0 on invalid arguments.
int Bc250VrrBuildDpAdaptiveSyncSdp(unsigned Version, uint32_t VTotal,
    BC250_HDR_PACKET* Out);

// Builds an HDMI 2.1 Video Timing Extended Metadata (VTEM) Extended Metadata Packet
// (HB0 = 0x7F, OrgID = 1, DataSetTag = 1, Length = 4). BaseRefreshHz must be 1..1023.
// BaseVFront is clamped to 255 on the wire per HDMI 2.1 Table 10-4.
// Returns 1 on success, 0 on invalid arguments.
int Bc250VrrBuildHdmiVtem(int VrrEnable, unsigned BaseVFront,
    unsigned BaseRefreshHz, int ReducedBlank, BC250_HDR_PACKET* Out);
