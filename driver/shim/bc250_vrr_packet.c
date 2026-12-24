/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Project adapter: PolyForm Noncommercial 1.0.0, see LICENSE.md and NOTICE.
// Pure-C builders for AMD FreeSync SPD InfoFrames, DP Adaptive-Sync SDP,
// and HDMI 2.1 VTEM Extended Metadata Packets.
// Byte layouts verified against Linux v7.3 AMD DC
// (modules/freesync/freesync.c and modules/info_packet/info_packet.c).
#include "bc250_vrr_packet.h"
#include <string.h>

int Bc250VrrBuildFreeSyncSpd(int isDp, unsigned version, unsigned state,
    unsigned minHz, unsigned maxHz, unsigned fixedHz, int packSdpV13,
    BC250_HDR_PACKET* out)
{
    unsigned payloadSize, sum, i, minProgrammed;
    uint8_t flags = 0u;

    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    if (version < 1u || version > 3u) return 0;
    if (state > BC250_VRR_STATE_ACTIVE_FIXED) return 0;
    if (version < 3u) {
        if (minHz > 255u || maxHz > 255u) return 0;
    } else {
        if (minHz > 4095u || maxHz > 4095u || fixedHz > 4095u) return 0;
    }
    if (state >= BC250_VRR_STATE_INACTIVE) {
        if (minHz == 0u || maxHz <= minHz) return 0;
    } else if (maxHz < minHz) {
        return 0;
    }
    if (state == BC250_VRR_STATE_ACTIVE_FIXED) {
        if (version == 3u) {
            if (fixedHz < minHz || fixedHz > maxHz) return 0;
        }
    }

    if (isDp) {
        out->Header[0] = 0x00u;
        out->Header[1] = 0x83u; // SPD InfoFrame type
        out->Header[2] = 0x1Bu; // DP InfoFrame SDP payload size
        out->Header[3] = (uint8_t)((version & 0x3Fu) << 2);
        payloadSize = 0x1Bu;
    } else {
        out->Header[0] = 0x83u;
        out->Header[1] = (uint8_t)version;
        out->Header[2] = (version == 1u) ? 0x08u : (version == 2u) ? 0x09u : 0x10u;
        out->Header[3] = 0x00u;
        payloadSize = out->Header[2];
    }

    // PB1..PB3 = AMD IEEE OUI 00-00-1A (little-endian on wire: 0x1A, 0x00, 0x00).
    out->Payload[1] = 0x1Au;
    out->Payload[2] = 0x00u;
    out->Payload[3] = 0x00u;

    if (state != BC250_VRR_STATE_UNSUPPORTED)
        flags |= 0x01u; // FreeSync Supported
    if (state != BC250_VRR_STATE_DISABLED && state != BC250_VRR_STATE_UNSUPPORTED)
        flags |= 0x02u; // FreeSync Enabled
    if (state == BC250_VRR_STATE_ACTIVE_VARIABLE || state == BC250_VRR_STATE_ACTIVE_FIXED)
        flags |= 0x04u; // FreeSync Active
    out->Payload[6] = flags;

    if (version < 3u) {
        minProgrammed = (state == BC250_VRR_STATE_ACTIVE_VARIABLE ||
                         state == BC250_VRR_STATE_ACTIVE_FIXED) ? minHz : maxHz;
        out->Payload[7] = (uint8_t)(minProgrammed & 0xFFu);
        out->Payload[8] = (uint8_t)(maxHz & 0xFFu);
    } else {
        if (state == BC250_VRR_STATE_ACTIVE_FIXED)
            minProgrammed = fixedHz;
        else if (state == BC250_VRR_STATE_ACTIVE_VARIABLE || state == BC250_VRR_STATE_INACTIVE)
            minProgrammed = minHz;
        else
            minProgrammed = maxHz;
        out->Payload[7] = (uint8_t)(minProgrammed & 0xFFu);
        out->Payload[8] = (uint8_t)(maxHz & 0xFFu);
        out->Payload[11] = (uint8_t)((minProgrammed >> 8) & 0x0Fu);
        out->Payload[12] = (uint8_t)((maxHz >> 8) & 0x0Fu);
        out->Payload[16] = (state == BC250_VRR_STATE_ACTIVE_FIXED) ? 1u : 0u;
    }

    sum = (unsigned)out->Header[0] + (unsigned)out->Header[1] +
          (unsigned)out->Header[2] + (unsigned)out->Header[3];
    for (i = 1u; i <= payloadSize; ++i)
        sum += (unsigned)out->Payload[i];
    out->Payload[0] = (uint8_t)((0x100u - (sum & 0xFFu)) & 0xFFu);

    // Optional DP 1.3 InfoFrame SDP repacking (freesync.c build_vrr_infopacket_sdp_v1_3).
    if (isDp && packSdpV13) {
        uint8_t sdpSize = (version == 1u) ? 0x08u : (version == 3u) ? 0x10u : 0x09u;
        for (i = 0x1Bu; i > 1u; --i)
            out->Payload[i] = out->Payload[i - 1u];
        out->Payload[0] = (uint8_t)((out->Header[3] >> 2) & 0x3Fu);
        out->Payload[1] = sdpSize;
        out->Header[2] = 0x1Du;
        out->Header[3] = 0x4Cu; // SDP v1.3 (0x13 << 2)
    }

    return 1;
}

int Bc250VrrBuildDpAdaptiveSyncSdp(unsigned version, uint32_t vTotal,
    BC250_HDR_PACKET* out)
{
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    if (version == 1u) {
        out->Header[0] = 0x00u;
        out->Header[1] = 0x22u; // DP Adaptive-Sync SDP
        out->Header[2] = 0x01u; // AS_SDP_VER_1
        out->Header[3] = 0x00u;
        return 1;
    }
    if (version == 2u) {
        if (vTotal == 0u || vTotal > 0xFFFFu) return 0;
        out->Header[0] = 0x00u;
        out->Header[1] = 0x22u; // DP Adaptive-Sync SDP
        out->Header[2] = 0x02u; // AS_SDP_VER_2
        out->Header[3] = 0x09u; // AS_DP_SDP_LENGTH
        out->Payload[0] = 0x01u; // Adaptive Video Timing (AVT)
        out->Payload[1] = (uint8_t)(vTotal & 0xFFu);
        out->Payload[2] = (uint8_t)((vTotal >> 8) & 0xFFu);
        return 1;
    }
    return 0;
}

int Bc250VrrBuildHdmiVtem(int vrrEnable, unsigned baseVFront,
    unsigned baseRefreshHz, int reducedBlank, BC250_HDR_PACKET* out)
{
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    if (baseRefreshHz == 0u || baseRefreshHz > 1023u) return 0;

    // HDMI 2.1 Section 10.2.1 / Table 10-4 VTEM EMP header (no CTA checksum).
    out->Header[0] = 0x7Fu; // Extended Metadata Packet (EMP)
    out->Header[1] = 0xC0u; // First = 1, Last = 1
    out->Header[2] = 0x00u; // Sequence_Index = 0
    out->Header[3] = 0x00u;

    out->Payload[0] = 0x86u; // PB0: NEW (0x80) | VFR (0x04) | SYNC (0x02), DS_TYPE = 0
    out->Payload[1] = 0x00u; // PB1: Reserved
    out->Payload[2] = 0x01u; // PB2: Organization_ID = 1 (HDMI Forum)
    out->Payload[3] = 0x00u; // PB3: Data_Set_Tag MSB
    out->Payload[4] = 0x01u; // PB4: Data_Set_Tag LSB (0x0001 = VTEM)
    out->Payload[5] = 0x00u; // PB5: Data_Set_Length MSB
    out->Payload[6] = 0x04u; // PB6: Data_Set_Length LSB (4 bytes MD0..MD3)
    out->Payload[7] = vrrEnable ? 0x01u : 0x00u; // MD0: VRR_EN
    out->Payload[8] = (uint8_t)(baseVFront > 255u ? 255u : baseVFront); // MD1: Base_Vfront
    out->Payload[9] = (uint8_t)(((baseRefreshHz >> 8) & 0x03u) |
                                (reducedBlank ? 0x04u : 0x00u)); // MD2: Base_Refresh_Rate[9:8] | RB
    out->Payload[10] = (uint8_t)(baseRefreshHz & 0xFFu); // MD3: Base_Refresh_Rate[7:0]
    return 1;
}
