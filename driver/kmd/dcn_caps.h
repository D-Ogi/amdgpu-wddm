/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Project adapter: PolyForm Noncommercial 1.0.0, see LICENSE.md and NOTICE.
#pragma once

// Per-display-IP plane capabilities (BD-223 Part Y). Shared overlay paths take
// their plane, pipe, scaler and surface limits from this table and never from
// board literals. The key is the DC version that Linux derives from the PCI
// device ID (resource_parse_asic_id, dc/core/dc_resource.c of ref/linux-src
// v6.18 7d0a66e4bb90). A device without a row has no overlay capability: the
// caller answers one plane and refuses every overlay group. It also keeps the
// firmware's plane format: the start decodes no format and the flip programs
// none (dcn.c DcnCaptureFirmwareFormat, BD-407).
//
// The values of a row are imported from that version's resource file. A value
// that our lab measurement has not shown is marked so in the row; the release
// caps answer only what is proven.

enum BC250_DCN_VERSION {
    BC250_DCN_NONE = 0,
    BC250_DCN_2_01 = 201,      // DCN_VERSION_2_01 (Cyan Skillfish)
    BC250_DCN_3_1_4 = 314,     // DCN_VERSION_3_1_4 (Phoenix / Hawk Point)
};

// NV12 as a scanout plane. Linux dcn201 plane_cap lists nv12 false; the DPP
// has the 4:2:0 path. Our lab witness (Y0) decides. Until it passes, the
// overlay planner may describe NV12 for the lab witness, and the release caps
// answer no YUV plane.
enum BC250_DCN_NV12 {
    BC250_DCN_NV12_NONE = 0,   // no NV12 plane at all
    BC250_DCN_NV12_WITNESS,    // planner admits it for the lab witness only
    BC250_DCN_NV12_PROVEN,     // a passed hardware witness: release may answer it
};

// A primary plane in a format other than the firmware's, by the plan class of its pixel size
// (display_modes.h). The state is for the class and not for one format: AMD's bandwidth model has one
// source format for each pixel size (dm_444_32, dm_444_64), and the field values of each format are
// those of plane_format.h. BD-407.
enum BC250_DCN_PRIMARY {
    BC250_DCN_PRIMARY_NONE = 0,   // no owner of the pipe plans it
    BC250_DCN_PRIMARY_WITNESS,    // for the lab witness only (Bc250DcnCapsPrimaryPlanned); no start is one yet
    BC250_DCN_PRIMARY_PROVEN,     // a passed hardware witness: the start may program it and offer its modes
};

// WDDM 2.2 SetTimingsFromVidPn and its connection-change pair (docs/archive/design/set-timings-from-vidpn.md).
// NONE caps a start of that display IP row at WDDM 2.1; WITNESS wires the three DDIs in the lab flavour only;
// PROVEN wires them in both flavours. A device with no display IP row (NULL) is not capped.
enum BC250_DCN_SET_TIMINGS {
    BC250_DCN_SET_TIMINGS_NONE = 0,
    BC250_DCN_SET_TIMINGS_WITNESS,
    BC250_DCN_SET_TIMINGS_PROVEN,
};

// Single-plane scaled scan-out on plane 0 (BD-223 Part S, docs/design/scaled-flip.md).
// NONE refuses scaled plane 0; WITNESS keeps it off by default in both flavours and admits it in
// the lab flavour only when LabScaledPlane opts in; PROVEN enables it by default in both flavours
// (single-plane scaled MPO3 + DISPLAYABLE_SURFACE).
enum BC250_DCN_SCALED_PLANE0 {
    BC250_DCN_SCALED_PLANE0_NONE = 0,
    BC250_DCN_SCALED_PLANE0_WITNESS = 1,
    BC250_DCN_SCALED_PLANE0_PROVEN = 2,
};

// Unified promotion gate for per-IP display features beyond basic SDR scan-out.
// NONE refuses the feature in all flavours; WITNESS admits it in lab flavour only while
// hardware validation is pending; PROVEN enables it in both release and lab flavours.
enum BC250_DCN_FEATURE_STATE {
    BC250_DCN_FEAT_NONE = 0,
    BC250_DCN_FEAT_WITNESS = 1,
    BC250_DCN_FEAT_PROVEN = 2,
};

// Display color pipeline architecture per DCN generation (Linux dcn*_resource.c).
enum BC250_DCN_COLOR_ARCH {
    BC250_DCN_COLOR_NONE = 0,
    BC250_DCN_COLOR_DCN2 = 1,  // dpp.dgam_ram=1, dpp.gamma_corr=0, mpc.ogam_ram=1, mpc.gamut_remap=0
    BC250_DCN_COLOR_DCN3 = 2,  // dpp.dgam_ram=0, dpp.gamma_corr=1, dpp.dgam_rom.pq=1, mpc.gamut_remap=1
};

// Dynamic refresh rate (VRR) timing-generator architecture per DCN generation (Linux dcn*_optc.c).
enum BC250_DCN_DRR_ARCH {
    BC250_DCN_DRR_NONE = 0,
    BC250_DCN_DRR_OPTC2 = 1,   // optc1_set_drr + optc2_setup/program_manual_trigger (DCN 2.x)
    BC250_DCN_DRR_OPTC3 = 2,   // optc3_set_drr_trigger_window + optc31_set_drr (DCN 3.0/3.1x)
    BC250_DCN_DRR_DMUB = 3,    // optc32/35/401 + DMUB manual trigger (DCN 3.2+)
};

// Compile-time summary across the rows of this table for WddmBuildTable (which runs before any device starts).
// Update these macros whenever any row's SetTimings, Hdr10, or Vrr field moves between NONE, WITNESS and PROVEN.
#define BC250_DCN_SET_TIMINGS_ANY_PROVEN  1
#define BC250_DCN_SET_TIMINGS_ANY_WITNESS 0
#define BC250_DCN_HDR10_ANY_PROVEN        0
#define BC250_DCN_HDR10_ANY_WITNESS       1
#define BC250_DCN_VRR_ANY_PROVEN          0
#define BC250_DCN_VRR_ANY_WITNESS         1
#define BC250_DCN_DSC_ANY_PROVEN          0
#define BC250_DCN_DSC_ANY_WITNESS         0

typedef struct BC250_DCN_CAPS {
    unsigned Version;          // enum BC250_DCN_VERSION
    unsigned Pipes;            // pool->base.pipe_count
    unsigned TimingGenerators; // res_cap num_timing_generator
    unsigned MaxSlavePlanes, MaxSlaveRgbPlanes, MaxSlaveYuvPlanes;  // dc->caps
    unsigned MinSurfaceDimension;                   // plane_cap min_width/min_height
    unsigned MaxSurfaceWidth, MaxSurfaceHeight;     // inclusive, pixels
    unsigned MaxTargetWidth, MaxTargetHeight;       // inclusive single-pipe active target extent, pixels
    unsigned PitchAlignBytes, MaxPitchBytes;        // linear RGB surface
    unsigned MaxUpscaleArgb, MaxUpscaleNv12;        // 1/1000 units, 16000 = 16x
    unsigned MaxDownscaleArgb, MaxDownscaleNv12;    // 1/1000 units, 250 = 4x
    unsigned MaxDownscaleSourceWidth;               // debug max_downscale_src_width
    unsigned Nv12;             // enum BC250_DCN_NV12
    unsigned Primary32;        // enum BC250_DCN_PRIMARY: a primary of 4 bytes a pixel
    unsigned Primary64;        // enum BC250_DCN_PRIMARY: a primary of 8 bytes a pixel
    unsigned SetTimings;       // enum BC250_DCN_SET_TIMINGS: WDDM 2.2 SetTimingsFromVidPn trio
    unsigned ScaledPlane0;     // enum BC250_DCN_SCALED_PLANE0: single-plane scaled MPO3
    // Per-IP hardware resource facts (imported from Linux dcn*_resource.c, plus conservative driver ceilings).
    unsigned DscCount;         // res_cap num_dsc (0 on DCN 2.01; 3..6 on DCN 2.0/2.1/3.x+)
    unsigned DscMaxSliceWidth; // max slice width in pixels (0 when DscCount == 0; 5184 on DCN 2.0+)
    unsigned DscLineBufBitDepth; // line buffer bit depth (0 when DscCount == 0; 13 on DCN 2.0+)
    unsigned DscMaxThroughputMps; // single-engine peak throughput in MP/s (0 when DscCount == 0; 1200 on DCN 2.0+)
    unsigned DscSlicesPerEngineMask; // bitmask of supported slice counts per engine (0 when DscCount == 0; bit n for n slices)
    unsigned HpoFrlCount;      // res_cap num_hpo_frl (0 on DCN 2.x/3.01; 1 on DCN 3.0/3.1+)
    unsigned HpoDpLinkCount;   // res_cap num_hpo_dp_link_encoder (0 on DCN <=3.0; 2..4 on 3.1+)
    unsigned ColorArch;        // enum BC250_DCN_COLOR_ARCH
    unsigned DrrArch;          // enum BC250_DCN_DRR_ARCH
    unsigned MaxWireBpc;       // conservative driver wire bpc cap (10 on DCN 2.01; HW max_hdmi_deep_color is 12)
    unsigned SupportsYCbCr420; // OPP FMT420 + DP VSC / HDMI 4:2:0 path (dcn201_resource.c)
    unsigned SupportsDpFec;    // DP 1.4 Forward Error Correction encoder (dcn201_resource.c)
    unsigned SupportsPconFrl;  // DP 1.4 autonomous PCON FRL protocol capability (uncompressed when DscCount == 0; not set in Linux dcn201_resource.c)
    // Per-IP promotion gates (enum BC250_DCN_FEATURE_STATE): start NONE until hardware-verified.
    unsigned Hdr10;            // 10-bit wire + VSC/DRM SDP + ARGB10 HDR10 scan-out
    unsigned HdrFp16;          // FP16 scRGB scan-out (also requires Primary64)
    unsigned Vrr;              // OPTC DRR + Adaptive-Sync/FreeSync SDP + dynamic refresh rate
    unsigned Pcon;             // autonomous DP->HDMI 2.1 PCON FRL + YCbCr 4:2:0
    unsigned Dsc;              // DSC 1.2a (strictly refused whenever DscCount == 0)
} BC250_DCN_CAPS;

// dcn201_resource.c: res_cap_dnc201, plane_cap, debug_defaults_drv and
// dcn201_resource_construct (pipe_count 4, max_slave_*_planes 1). Surface and
// pitch limits are the DCN2 HUBP register field widths that the shared
// contracts already use (bc250_nv12_layout.h, dcn_overlay.c).
// Primary32: the flip programs the 4-byte formats on the firmware's pipe and on
// the pipe of a connector commit (plane_format.h). The witness of the class on
// unit A is an R8G8B8A8 swap chain that the pipe scans out by independent flip:
// docs/facts M844 on the inherited mode, M909 also on a runtime mode.
// Primary64: none. No owner plans a 64-bit plane (docs/archive/design/fp16-scanout.md).
// SetTimings: proven on DCN 2.01 (BD-425, HLK 600982b2).
// ScaledPlane0: proven on DCN 2.01 (BD-223 Part S). DXVK WDDM 2.9 is the default desktop compositor
// and the legacy WDDM 1.3 bc250d3d_zink fallback is permanently BD-198-compliant and MPO-inert, so
// single-plane scaled MPO3 (and SupportMultiPlaneOverlayImmediateFlip) enables by default in both
// flavours from WDDM 2.1+.
// MaxTargetWidth/MaxTargetHeight: 7680x4320 on single-pipe linear RGB 4:4:4 (DCN 2.01 has 14-bit
// HUBP/DSCL/OPP and 15-bit OTG with no ODM combine; actual modes stay bounded by HTotal/VTotal <= 8192,
// DP HBR3x4 1080 MHz, DML 2.01, and RuntimeFramebufferLength).
static const BC250_DCN_CAPS Bc250DcnCaps201 = {
    BC250_DCN_2_01, 4u, 2u, 1u, 1u, 1u,
    64u, 16383u, 16383u, 7680u, 4320u, 256u, 65536u,
    16000u, 16000u, 250u, 250u, 3840u,
    BC250_DCN_NV12_WITNESS,
    BC250_DCN_PRIMARY_PROVEN, BC250_DCN_PRIMARY_NONE,
    BC250_DCN_SET_TIMINGS_PROVEN,
    BC250_DCN_SCALED_PLANE0_PROVEN,
    0u, 0u, 0u, 0u, 0u, 0u, 0u,
    BC250_DCN_COLOR_DCN2, BC250_DCN_DRR_OPTC2,
    10u, 1u, 1u, 1u,
    BC250_DCN_FEAT_WITNESS, BC250_DCN_FEAT_NONE,
    BC250_DCN_FEAT_WITNESS, BC250_DCN_FEAT_WITNESS,
    BC250_DCN_FEAT_NONE,
};

// PCI vendor/device to the DC version, as resource_parse_asic_id does for
// FAMILY_NV. Other devices return NULL until their row is imported.
static inline const BC250_DCN_CAPS* Bc250DcnCapsForPci(unsigned VendorId, unsigned DeviceId)
{
    if (VendorId != 0x1002u) return 0;
    switch (DeviceId) {
    case 0x13FEu: case 0x143Fu: case 0x13F9u: case 0x13FAu:
    case 0x13FBu: case 0x13FCu: case 0x13DBu:
        return &Bc250DcnCaps201;
    default:
        return 0;
    }
}

// The row of PCI configuration dword 0 (vendor in the low word, device in the
// high word), the form in which the device holds its identity. A value that is
// no known device has no row, and 0 is such a value.
static inline const BC250_DCN_CAPS* Bc250DcnCapsForPciId(unsigned long PciId)
{
    return Bc250DcnCapsForPci((unsigned)(PciId & 0xFFFFul), (unsigned)((PciId >> 16) & 0xFFFFul));
}

// Nonzero when a start plans a primary plane of BytesPerPixel in a format
// other than the firmware's: the row proves the plan class, or the row admits
// the class for the lab witness and the start is one of the witness (Witness
// is not 0). A device with no row has none, and so does a pixel size with no
// state. Witness is the lab switch of docs/archive/design/fp16-scanout.md. The release
// flavour has no such switch, so it reads a proven class only.
static inline int Bc250DcnCapsPrimaryPlanned(const BC250_DCN_CAPS* Caps, unsigned BytesPerPixel, int Witness)
{
    unsigned state;
    if (!Caps) return 0;
    if (BytesPerPixel == 4u) state = Caps->Primary32;
    else if (BytesPerPixel == 8u) state = Caps->Primary64;
    else return 0;
    return state == BC250_DCN_PRIMARY_PROVEN || (state == BC250_DCN_PRIMARY_WITNESS && Witness);
}

// Nonzero when the row proves a primary plane of BytesPerPixel in a format
// other than the firmware's: the answer of each start, with no witness.
static inline int Bc250DcnCapsPrimary(const BC250_DCN_CAPS* Caps, unsigned BytesPerPixel)
{
    return Bc250DcnCapsPrimaryPlanned(Caps, BytesPerPixel, 0);
}

// Nonzero when the display IP row explicitly marks SetTimingsFromVidPn NONE and
// therefore caps the start's reported WDDM level at 2.1. A start with no display
// IP row (NULL) is not capped.
static inline int Bc250DcnCapsSetTimingsCap21(const BC250_DCN_CAPS* Caps)
{
    return Caps != 0 && Caps->SetTimings == BC250_DCN_SET_TIMINGS_NONE;
}

// Raw ScaledPlane0 state of the display IP row, or BC250_DCN_SCALED_PLANE0_NONE when NULL.
static inline unsigned Bc250DcnCapsScaledPlane0State(const BC250_DCN_CAPS* Caps)
{
    return Caps ? Caps->ScaledPlane0 : BC250_DCN_SCALED_PLANE0_NONE;
}

// Inclusive maximum single-pipe active target width/height for a display IP row.
// Falls back to the conservative 4096x2160 floor when no row or no target extent is set.
static inline unsigned long Bc250DcnCapsMaxTargetWidth(const BC250_DCN_CAPS* Caps)
{
    return (Caps && Caps->MaxTargetWidth) ? (unsigned long)Caps->MaxTargetWidth : 4096ul;
}

static inline unsigned long Bc250DcnCapsMaxTargetHeight(const BC250_DCN_CAPS* Caps)
{
    return (Caps && Caps->MaxTargetHeight) ? (unsigned long)Caps->MaxTargetHeight : 2160ul;
}

// Nonzero when a promotion gate state is admitted in the current build flavour.
static inline int Bc250DcnCapsFeatureAdmitted(unsigned State)
{
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    return State == BC250_DCN_FEAT_PROVEN || State == BC250_DCN_FEAT_WITNESS;
#else
    return State == BC250_DCN_FEAT_PROVEN;
#endif
}

// Nonzero when the display IP row admits 10-bit HDR10 scan-out and metadata.
static inline int Bc250DcnCapsHdr10(const BC250_DCN_CAPS* Caps)
{
    if (!Caps || Caps->MaxWireBpc < 10u || Caps->ColorArch == BC250_DCN_COLOR_NONE) return 0;
    return Bc250DcnCapsFeatureAdmitted(Caps->Hdr10);
}

// Nonzero when the display IP row admits FP16 scRGB HDR scan-out (requires 64-bit primary too).
static inline int Bc250DcnCapsHdrFp16(const BC250_DCN_CAPS* Caps, int Primary64Witness)
{
    if (!Caps || Caps->MaxWireBpc < 10u || Caps->ColorArch == BC250_DCN_COLOR_NONE) return 0;
    if (!Bc250DcnCapsPrimaryPlanned(Caps, 8u, Primary64Witness)) return 0;
    return Bc250DcnCapsFeatureAdmitted(Caps->HdrFp16);
}

// Nonzero when the display IP row admits variable refresh rate (OPTC DRR + SDP).
static inline int Bc250DcnCapsVrr(const BC250_DCN_CAPS* Caps)
{
    if (!Caps || Caps->DrrArch == BC250_DCN_DRR_NONE) return 0;
    return Bc250DcnCapsFeatureAdmitted(Caps->Vrr);
}

// Nonzero when the display IP row admits autonomous DP->HDMI 2.1 PCON negotiation.
static inline int Bc250DcnCapsPcon(const BC250_DCN_CAPS* Caps)
{
    if (!Caps || !Caps->SupportsPconFrl) return 0;
    return Bc250DcnCapsFeatureAdmitted(Caps->Pcon);
}

// Nonzero when the display IP row has hardware DSC engines AND admits DSC 1.2a.
// Always returns 0 when DscCount == 0 (for example DCN 2.01), regardless of gate state.
static inline int Bc250DcnCapsDsc(const BC250_DCN_CAPS* Caps)
{
    if (!Caps || Caps->DscCount == 0u) return 0;
    return Bc250DcnCapsFeatureAdmitted(Caps->Dsc);
}

// Nonzero when both autonomous DP->HDMI 2.1 PCON and hardware DSC are admitted.
static inline int Bc250DcnCapsPconDsc(const BC250_DCN_CAPS* Caps)
{
    return Bc250DcnCapsPcon(Caps) && Bc250DcnCapsDsc(Caps);
}
