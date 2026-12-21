// Project adapter: PolyForm Noncommercial 1.0.0, see LICENSE.md and NOTICE.
// Pure-C WDDM HDR10 and 10-bit wire admission policy (Wave D1c).
// Plain integers and no WDK header, so host unit tests compile the production
// rules identically to the kernel miniport.
#ifndef BC250_HDR10_POLICY_H
#define BC250_HDR10_POLICY_H

#include "wire_format.h"
#include "edid.h"
#include "../shim/bc250_sink.h"
#include "../shim/bc250_dp_train.h"
#include "../shim/bc250_link_atom.h"
#include "../shim/bc250_hdr_packet.h"

// Nonzero when the discovered sink can carry 10 bpc RGB over its physical link.
static __inline int Bc250SinkSupports10Bit(const BC250_SINK* Sink)
{
    if (!Sink) return 0;
    if (Sink->Kind == BC250_SINK_DP) {
        return Bc250DpSinkMaxPixelClockBpc(Sink->Dpcd,
            Sink->DownstreamRead ? Sink->DownstreamPort : 0, 10u, 0, 0) > 0u;
    }
    if (Sink->Kind == BC250_SINK_HDMI) {
        return Sink->Info.Hdmi && Sink->Info.HdmiDc30bit && Sink->MaxPixelClockKhz >= 25000ul;
    }
    return 0;
}

// Nonzero when the discovered sink supports end-to-end 10-bit RGB HDR10 (PQ ST 2084 + BT.2020 RGB).
// Wave D1c strictly transmits RGB wire format, so BT2020_YCC-only sinks are refused.
// DP sinks additionally require DP 1.3+ VSC SDP colorimetry (DPCD 0x2210 bit 3) because
// DP MSA MISC0 cannot signal BT.2020 RGB.
static __inline int Bc250SinkSupportsHdr10(const BC250_SINK* Sink)
{
    if (!Sink || !Bc250SinkSupports10Bit(Sink)) return 0;
    if (!Bc250EdidSupportsHdr10(&Sink->Info)) return 0;
    if (!(Sink->Info.ColorimetryFlags & BC250_EDID_COLOR_BT2020_RGB)) return 0;
    if (Sink->Kind == BC250_SINK_DP && !Sink->ExtCaps.VscSdpColorimetry) return 0;
    return 1;
}

// Nonzero when Timing fits on Sink at 10 bpc RGB under optional link rate and pixel ceilings.
static __inline int Bc250SinkTargetSupports10Bit(const BC250_SINK* Sink,
    const BC250_TARGET_TIMING* Timing, unsigned PixelLimitKhz, unsigned RateLimit)
{
    if (!Sink || !Timing || !Bc250TargetTimingValid(Timing)) return 0;
    if (Timing->PixelClockKhz < 25000ul) return 0;
    if (!Bc250SinkSupports10Bit(Sink)) return 0;
    if (Sink->Kind == BC250_SINK_DP) {
        unsigned char caps[16];
        unsigned i;
        uint32_t max10;
        for (i = 0u; i < 16u; ++i) caps[i] = Sink->Dpcd[i];
        if (RateLimit && caps[1] > (unsigned char)RateLimit) caps[1] = (unsigned char)RateLimit;
        max10 = Bc250DpSinkMaxPixelClockBpc(caps,
            Sink->DownstreamRead ? Sink->DownstreamPort : 0, 10u, 0, 0);
        if (!max10 || Timing->PixelClockKhz > max10) return 0;
        if (!Bc250DpFirstRateBpc(caps, (uint32_t)Timing->PixelClockKhz, 10u)) return 0;
        if (PixelLimitKhz && Timing->PixelClockKhz > PixelLimitKhz) return 0;
        return 1;
    }
    if (Sink->Kind == BC250_SINK_HDMI) {
        unsigned symKhz = Bc250LinkAtomHdmiSymbolClock((unsigned)Timing->PixelClockKhz, 10u);
        if (!symKhz) return 0;
        if (symKhz > Sink->MaxPixelClockKhz || symKhz > 300000u) return 0;
        return 1;
    }
    return 0;
}

// Copy raw D3DDDI_HDR_METADATA_HDR10 fields into BC250_HDR10_METADATA (identical units).
static __inline void Bc250Hdr10MetaFromFields(
    uint16_t RedX, uint16_t RedY, uint16_t GreenX, uint16_t GreenY,
    uint16_t BlueX, uint16_t BlueY, uint16_t WhiteX, uint16_t WhiteY,
    uint32_t MaxMaster, uint32_t MinMaster, uint16_t MaxCll, uint16_t MaxFall,
    BC250_HDR10_METADATA* Out)
{
    if (!Out) return;
    Out->RedPrimaryX = RedX;
    Out->RedPrimaryY = RedY;
    Out->GreenPrimaryX = GreenX;
    Out->GreenPrimaryY = GreenY;
    Out->BluePrimaryX = BlueX;
    Out->BluePrimaryY = BlueY;
    Out->WhitePointX = WhiteX;
    Out->WhitePointY = WhiteY;
    Out->MaxMasteringLuminance = MaxMaster;
    Out->MinMasteringLuminance = MinMaster;
    Out->MaxContentLightLevel = MaxCll;
    Out->MaxFrameAverageLightLevel = MaxFall;
}

#endif // BC250_HDR10_POLICY_H
