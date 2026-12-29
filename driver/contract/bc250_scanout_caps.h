/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
// M15.14 increment 2. Optional trailer that follows the adapter identity trailer, which itself follows
// the unchanged v3 UMDRIVERPRIVATE caps blob. It carries the two start-latched facts the compositor's
// user-mode driver must know before it may answer CheckDirectFlipSupport with TRUE:
//
//   flags  whether this adapter start will admit a client scan-out flip at all. It is the operator's
//          EnableDirectFlipHandshake value ANDed with EnableScanoutAdmit, so a closed kernel gate can
//          never leave the shell agreeing to a flip the kernel driver would refuse.
//   post_* the geometry Bc250ScanoutAdmit admits at the time of the query: the committed video present
//          source mode (display modes, KMD 0.7.216.19), or the POST mode's geometry when no smaller mode
//          is committed. The name keeps "post" for the ABI. A reader that keeps the value from adapter
//          open has the geometry of that moment; the kernel driver's admission is the final check. The
//          shell applies it directly instead of inferring it from the compositor's own chain being the
//          desktop's size.
//
// Read it the way bc250_adapter_identity is read: query a zero-initialized extended buffer and require
// every header field before using the payload. An older kernel driver succeeds and writes only the
// prefix it knows, so the reader sees zeros and must behave exactly as it did before this trailer.
//
// A driver that has this trailer and a closed switch writes nothing here either, rather than a header
// with flags 0: a start with the handshake off is then byte for byte the revision before it, for every
// buffer size, and a reader that keys on the magic and forgets to test the flag cannot act on a closed
// switch nor read a live POST geometry out of a start that offers no flip. "Absent" and "off" are one
// state on the wire, and the only correct reading of both is the behaviour from before M15.14.
//
// The reader must size its query buffer BC250_SCANOUT_CAPS_TOTAL, not BC250_ADAPTER_CAPS_BYTES: the
// driver writes the trailer only when the whole of it fits, so a 1496-byte query can never see it.
#include "bc250_adapter_identity.h"
#include "amdgpu_wddm_surface_format.h"

#define BC250_SCANOUT_CAPS_OFFSET (BC250_ADAPTER_IDENTITY_OFFSET+BC250_ADAPTER_IDENTITY_BYTES) /* 1496 */
#define BC250_SCANOUT_CAPS_MAGIC 0x46533242u   /* B2SF */
#define BC250_SCANOUT_CAPS_VERSION 1u
#define BC250_SCANOUT_CAPS_BYTES 24u
#define BC250_SCANOUT_CAPS_TOTAL (BC250_SCANOUT_CAPS_OFFSET+BC250_SCANOUT_CAPS_BYTES) /* 1520 */
// This start admits a client scan-out flip. Absent, or zero, means the answer stays what 0.7.207.1 gave.
#define BC250_SCANOUT_CAPS_DIRECT_FLIP 0x1u
// This start also programs the plane's pixel format at each flip, for every SCANOUT_PRIMARY row of the
// surface format table (driver/kmd/plane_format.h). The kernel driver sets it from 0.7.216.20, only with
// DIRECT_FLIP, and only when it read the firmware's format registers at start and found the BGRA8 encoding
// it restores to. Without it, a reader admits for scan-out only the rows that carry FIRMWARE_PLANE: a kernel
// driver that does not program the format refuses any other row after the OS has taken
// SharedPrimaryTransition, which blanks the output (ref/ddi-display/d3dkmddi.md:12793).
#define BC250_SCANOUT_CAPS_PLANE_FORMATS 0x2u
// The committed video present source mode is a 10-bit mode (D3DDDIFMT_A2B10G10R10), so a flip of an
// RGB10A2 primary would keep the mode's pixel depth. No kernel driver sets it yet. BD-224, measured on
// Windows 11 23H2 (22631) with this kernel driver: under the 8-bit desktop mode, dxgkrnl sent no flip of a
// 10-bit primary to the kernel driver during the whole session. The compositor enters
// the independent flip transition, leaves it 150 us later with no call to the driver, blanks the source
// (SetVidPnSourceVisibility FALSE), rebuilds its own primaries and shows them again, about twice a second
// while the game presents: the screen is black most of the time (Clair Obscur: Expedition 33, UE5, a
// R10G10B10A2 chain of 1920x1200, lab 2026-10-23). The 8-bit rows RGBA8 and BGRA8 flip under that mode
// (The Witcher 3, Quake II RTX). Whether another OS build or a committed 10-bit mode flips such a primary is
// not measured. So a 10-bit row is admitted only while the kernel driver says the committed mode has the
// same depth, and until a driver measures such a flip end to end the row stays a composed primary.
#define BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT 0x4u
// BD-223 (docs/design/mpo.md, the user-mode contract): this start reports DXGK_DRIVERCAPS
// SupportMultiPlaneOverlay and answers DxgkDdiCheckMultiPlaneOverlaySupport2 and
// DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay2. The kernel driver sets it only with DIRECT_FLIP. The
// compositor's front publishes the WDDM 1.3 interface and the DXGI 1.3 table only while this bit is set, and
// the application shells admit a scan-out primary smaller than the source mode only while it is set
// (bc250_scanout_mpo_geometry). The kernel driver's check is the authority for every plane configuration:
// the user-mode caps below are advisory, and a configuration the kernel driver refuses is composed by DWM.
#define BC250_SCANOUT_CAPS_MPO 0x8u
// The kernel driver reports two planes for the source (DXGK_DRIVERCAPS MaxOverlayPlanes 2), so the user-mode
// MaxPlanes is 2 as well (bc250_scanout_mpo_planes). Without it both counts are 1. The lab kernel driver sets it
// with LabScaledPlane bit 2 as a lab question: its check still refuses a second plane, and DWM composes such a
// set. A release kernel driver sets it only when an overlay plane on a second pipe scans out (MPO step S3).
#define BC250_SCANOUT_CAPS_MPO_PLANE1 0x10u
// BD-223 step R3: the kernel driver admits the E26R scan-out record of a displayable surface, SCANOUT with
// BC250_SURFACE_RESOURCE_DISPLAYABLE in place of PRIMARY (driver/kmd/surface_resource_private.h), and places such
// an allocation as a scan-out surface. It is the version answer of the record parser, so both flavours set it,
// and only with DIRECT_FLIP. A kernel driver without it refuses the record and with it the whole create, so a
// shell writes the record only while the bit is set (bc250_scanout_displayable_open).
#define BC250_SCANOUT_CAPS_DISPLAYABLE 0x20u
// BD-223: sandbox-proof proof from the kernel driver that dwm.exe's authenticated escape
// (BC250_ESCAPE_SET_DESKTOP_COMPOSITOR) reported the GPU desktop compositor in this start and
// DwmForceCpu is off. AppContainer processes cannot open Local\bc250-desktop-route (separate
// object namespace, no AC ACE) and may get ERROR_ACCESS_DENIED on HKLM\SOFTWARE\amdgpu-wddm\DesktopRouter;
// this bit lets application shells admit scan-out primaries in AppContainer while preserving the
// fail-safe stand-down on older kernel drivers where the bit is 0.
#define BC250_SCANOUT_CAPS_DESKTOP_GPU 0x40u
// Set by KMD when the adapter does not have exactly one active video present source
// (0 active sources or >= 2 distinct active sources). When clear on a valid DIRECT_FLIP
// trailer, exactly one active source is confirmed (named by single_active_source below).
#define BC250_SCANOUT_CAPS_MULTI_SOURCE 0x100u
// Packed 4-bit active VidPn source id (bits 9..12, valid 0..14) when MULTI_SOURCE is clear.
#define BC250_SCANOUT_CAPS_SINGLE_ACTIVE_SOURCE_SHIFT 9u
#define BC250_SCANOUT_CAPS_SINGLE_ACTIVE_SOURCE_MASK  0x1E00u
// Packed 4-bit adapter VidPn source count (bits 13..16, 1..15; 0 decodes as legacy 1u).
#define BC250_SCANOUT_CAPS_SOURCE_COUNT_SHIFT 13u
#define BC250_SCANOUT_CAPS_SOURCE_COUNT_MASK  0x1E000u
#define BC250_SCANOUT_CAPS_MAX_SOURCES 15u
typedef char bc250_scanout_caps_topology_bits_check[
    ((0xFu << BC250_SCANOUT_CAPS_SINGLE_ACTIVE_SOURCE_SHIFT) == BC250_SCANOUT_CAPS_SINGLE_ACTIVE_SOURCE_MASK &&
     (0xFu << BC250_SCANOUT_CAPS_SOURCE_COUNT_SHIFT) == BC250_SCANOUT_CAPS_SOURCE_COUNT_MASK &&
     (BC250_SCANOUT_CAPS_SINGLE_ACTIVE_SOURCE_MASK & 0x1FFu) == 0u &&
     (BC250_SCANOUT_CAPS_SOURCE_COUNT_MASK & (0x1FFu | BC250_SCANOUT_CAPS_SINGLE_ACTIVE_SOURCE_MASK)) == 0u)
        ? 1 : -1];

#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
/* A fixed client policy for this driver load. Keep the desktop primary, its
 * mode and plane formats. This bit alone does not identify a compatible reader. */
#define BC250_SCANOUT_CAPS_COMPOSE_WINDOWS 0x80u
static __inline unsigned int bc250_scanout_window_flags(unsigned int flags, int compose, unsigned int scaled)
{
    if (!compose) return flags;
    flags &= ~(BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_DISPLAYABLE |
               BC250_SCANOUT_CAPS_MPO | BC250_SCANOUT_CAPS_MPO_PLANE1 | BC250_SCANOUT_CAPS_COMPOSE_WINDOWS);
    if (!scaled && (flags & BC250_SCANOUT_CAPS_DESKTOP_GPU)) flags |= BC250_SCANOUT_CAPS_COMPOSE_WINDOWS;
    return flags;
}
#endif

// The plane limits that the user-mode multiplane-overlay caps report and that the shells apply to a scan-out
// primary smaller than the source mode. They are the kernel driver's stage limits (driver/kmd/dcn_plane.h):
// the DCN 2.0.1 plane cap of 16 times up (Linux dcn201_resource.c plane_cap max_upscale_factor 16000), 4 times
// down since stage S2 (max_downscale_factor 250, and max_downscale_src_width 3840 for a source wider than the
// mode), the 64-pixel minimum of the same plane cap and the 14-bit viewport fields (BC250_SCALE_MAX_DIMENSION).
// A kernel driver that lifts a limit changes it here in the same commit. A kernel driver before stage S2 refuses
// a downscale in its check, so such a primary stays composed there.
#define BC250_MPO_MAX_STRETCH_MILLI 16000u
#define BC250_MPO_MAX_SHRINK_MILLI 4000u
#define BC250_MPO_MAX_SHRINK_WIDTH 3840u
#define BC250_MPO_MIN_DIMENSION 64u
#define BC250_MPO_MAX_DIMENSION 0x3FFFu

struct bc250_scanout_caps {
    unsigned int magic;
    unsigned int version;
    unsigned int size;
    unsigned int flags;
    unsigned int post_width;
    unsigned int post_height;
};
typedef char bc250_scanout_caps_size_check[
    sizeof(struct bc250_scanout_caps)==BC250_SCANOUT_CAPS_BYTES ? 1 : -1];

// The one user-mode rule for "may a surface of this row be scanned out on this start". The row must be a
// SCANOUT_PRIMARY row of the shared table. A row that is not the firmware's own format also needs
// BC250_SCANOUT_CAPS_PLANE_FORMATS, because only a kernel driver that publishes it programs the plane's
// pixel format. A 10-bit row (RGB10A2) also needs BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT, because on the
// measured configuration dxgkrnl flipped no 10-bit primary under the 8-bit mode (BD-224, above). flags is
// the trailer's flags
// word; a reader without a trailer passes 0. The D3D12 shell (scanout-mode.h), the D3D11 shell
// (runtime-surface-format.h) and the router's front (front-direct-flip.h) all call this, so they cannot
// disagree.
static __inline int bc250_scanout_row_is_10bit(const AMDGPU_WDDM_SURFACE_FORMAT* row)
{
    return row->d3dddi == AMDGPU_WDDM_D3DDDI_A2B10G10R10;
}

static __inline int bc250_scanout_format_admitted(const AMDGPU_WDDM_SURFACE_FORMAT* row, unsigned int flags)
{
    if (!amdgpu_wddm_surface_admit(row, AMDGPU_WDDM_SURFACE_SCANOUT_PRIMARY)) return 0;
    if (row->policy & AMDGPU_WDDM_SURFACE_FIRMWARE_PLANE) return 1;
    if (!(flags & BC250_SCANOUT_CAPS_PLANE_FORMATS)) return 0;
    if (bc250_scanout_row_is_10bit(row) && !(flags & BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT)) return 0;
    return 1;
}

// BD-223: may a scan-out primary of width x height exist although it is not the source mode? Only while the
// kernel driver answers the multiplane-overlay check (BC250_SCANOUT_CAPS_MPO), and only for a surface that
// plane 0 can scale to the whole source mode: in each direction at least BC250_MPO_MIN_DIMENSION, at most
// BC250_MPO_MAX_STRETCH_MILLI / 1000 times up and at most BC250_MPO_MAX_SHRINK_MILLI / 1000 times down, at most
// BC250_MPO_MAX_DIMENSION, and a width larger than the mode's at most BC250_MPO_MAX_SHRINK_WIDTH. Such a primary
// is never flipped by SetVidPnSourceAddress (Bc250ScanoutAdmit refuses a size other than the mode, and the
// front's CheckDirectFlipSupport answers only for the committed geometry): it reaches the plane only through
// SetVidPnSourceAddressWithMultiPlaneOverlay2, after the kernel driver's check approved its shape.
static __inline int bc250_scanout_mpo_side(unsigned int side, unsigned int mode)
{
    return side >= BC250_MPO_MIN_DIMENSION && side <= BC250_MPO_MAX_DIMENSION &&
           (unsigned long long)mode * 1000ull <= (unsigned long long)side * BC250_MPO_MAX_STRETCH_MILLI &&
           (unsigned long long)side * 1000ull <= (unsigned long long)mode * BC250_MPO_MAX_SHRINK_MILLI;
}
static __inline int bc250_scanout_mpo_geometry(const struct bc250_scanout_caps* caps, unsigned int width,
    unsigned int height)
{
    if (!caps || !(caps->flags & BC250_SCANOUT_CAPS_MPO) || !(caps->flags & BC250_SCANOUT_CAPS_DIRECT_FLIP))
        return 0;
    if (!bc250_scanout_mpo_side(width, caps->post_width) || !bc250_scanout_mpo_side(height, caps->post_height))
        return 0;
    return width <= caps->post_width || width <= BC250_MPO_MAX_SHRINK_WIDTH;
}

// BD-223: the planes of the source, one count for both halves of the contract. The kernel driver reports it as
// DXGK_DRIVERCAPS MaxOverlayPlanes, and the compositor's front as MaxPlanes and the group's NumPlanes. 0 without
// BC250_SCANOUT_CAPS_MPO (no multiplane overlay), 2 with BC250_SCANOUT_CAPS_MPO_PLANE1, else 1 (plane 0 alone).
// The lab arms of 2026-10-29 had 2 in the kernel and 1 in the front: the two counts disagreed, and dxgkrnl made
// no check call.
static __inline unsigned int bc250_scanout_mpo_planes(unsigned int flags)
{
    if (!(flags & BC250_SCANOUT_CAPS_MPO)) return 0u;
    return (flags & BC250_SCANOUT_CAPS_MPO_PLANE1) ? 2u : 1u;
}

// BD-223 (docs/design/mpo.md, gate 2): may a format of this row carry the multiplane-overlay format bit on this
// start? The bit is D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY for the compositor's device and
// D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY for a D3D12 device (both 0x8000). Only while the kernel driver answers
// the overlay check (BC250_SCANOUT_CAPS_MPO, which it sets only with DIRECT_FLIP), and only for a row that plane 0
// scans out under this trailer (bc250_scanout_format_admitted). The compositor's front and the D3D12 shell both
// call it, so their format answers cannot disagree. A null caps or row is "no".
static __inline int bc250_scanout_mpo_format(const struct bc250_scanout_caps* caps,
    const AMDGPU_WDDM_SURFACE_FORMAT* row)
{
    if (!caps || !row) return 0;
    if (!(caps->flags & BC250_SCANOUT_CAPS_MPO) || !(caps->flags & BC250_SCANOUT_CAPS_DIRECT_FLIP)) return 0;
    return bc250_scanout_format_admitted(row, caps->flags);
}

// Adapter VidPn source count packed in flags bits 13..16; 0 decodes as legacy 1u.
static __inline unsigned int bc250_scanout_source_count(const struct bc250_scanout_caps* caps)
{
    unsigned int count;
    if (!caps || caps->magic != BC250_SCANOUT_CAPS_MAGIC || caps->version != BC250_SCANOUT_CAPS_VERSION)
        return 1u;
    count = (caps->flags & BC250_SCANOUT_CAPS_SOURCE_COUNT_MASK) >> BC250_SCANOUT_CAPS_SOURCE_COUNT_SHIFT;
    return count ? count : 1u;
}

// Active VidPn source id packed in flags bits 9..12 when a single source is active (0..14).
static __inline unsigned int bc250_scanout_single_active_source(const struct bc250_scanout_caps* caps)
{
    unsigned int src;
    unsigned int count;
    if (!caps || caps->magic != BC250_SCANOUT_CAPS_MAGIC || caps->version != BC250_SCANOUT_CAPS_VERSION)
        return 0u;
    src = (caps->flags & BC250_SCANOUT_CAPS_SINGLE_ACTIVE_SOURCE_MASK) >> BC250_SCANOUT_CAPS_SINGLE_ACTIVE_SOURCE_SHIFT;
    count = bc250_scanout_source_count(caps);
    return src < count ? src : 0u;
}

// Packs live source topology into the v1 trailer flags word without altering the 24-byte ABI.
// Sets MULTI_SOURCE iff active_sources != 1 (0 active or >= 2 distinct active sources).
static __inline unsigned int bc250_scanout_pack_source_topology(
    unsigned int source_count, unsigned int active_sources, unsigned int single_active_source)
{
    unsigned int flags = 0u;
    unsigned int count = source_count <= BC250_SCANOUT_CAPS_MAX_SOURCES
        ? source_count : BC250_SCANOUT_CAPS_MAX_SOURCES;
    if (count > 0u)
        flags |= (count << BC250_SCANOUT_CAPS_SOURCE_COUNT_SHIFT) & BC250_SCANOUT_CAPS_SOURCE_COUNT_MASK;
    if (active_sources == 1u && count > 0u && single_active_source < count &&
        single_active_source < BC250_SCANOUT_CAPS_MAX_SOURCES)
    {
        flags |= (single_active_source << BC250_SCANOUT_CAPS_SINGLE_ACTIVE_SOURCE_SHIFT) &
                 BC250_SCANOUT_CAPS_SINGLE_ACTIVE_SOURCE_MASK;
    }
    else
    {
        flags |= BC250_SCANOUT_CAPS_MULTI_SOURCE;
    }
    return flags;
}

// Confirmed single active source: valid trailer with DIRECT_FLIP, MULTI_SOURCE clear,
// and packed single_active_source strictly below packed source_count.
static __inline int bc250_scanout_single_source(const struct bc250_scanout_caps* caps)
{
    unsigned int src;
    unsigned int count;
    if (!caps || caps->magic != BC250_SCANOUT_CAPS_MAGIC || caps->version != BC250_SCANOUT_CAPS_VERSION ||
        !(caps->flags & BC250_SCANOUT_CAPS_DIRECT_FLIP))
        return 0;
    if ((caps->flags & BC250_SCANOUT_CAPS_MULTI_SOURCE) != 0u)
        return 0;
    src = (caps->flags & BC250_SCANOUT_CAPS_SINGLE_ACTIVE_SOURCE_MASK) >> BC250_SCANOUT_CAPS_SINGLE_ACTIVE_SOURCE_SHIFT;
    count = bc250_scanout_source_count(caps);
    return src < count ? 1 : 0;
}

// BD-223 step R3: may a shell ask for the scan-out placement of a displayable surface with no primary descriptor?
// Three bits, all from this trailer: DIRECT_FLIP (this start flips a client surface at all), DISPLAYABLE (the
// kernel driver's parser admits the record) and MPO (the kernel driver answers the multiplane-overlay check), plus
// confirmed single active source topology (bc250_scanout_single_source). MPO is needed because the overlay present
// is the only route of such a surface to a plane: a DirectFlip pair needs two managed primaries of one video present
// source, and a displayable surface has none. Without MPO the request would cost the surface its aperture placement
// and its CPU mapping, and no flip would follow. The geometry, format and pitch clauses stay the shared rule's
// (bc250_scanout_primary_rule). A null or foreign caps is "no".
static __inline int bc250_scanout_displayable_open(const struct bc250_scanout_caps* caps)
{
    const unsigned int need = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_DISPLAYABLE | BC250_SCANOUT_CAPS_MPO;
    if (!bc250_scanout_single_source(caps)) return 0;
    return (caps->flags & need) == need;
}

// BD-223: whether the scan-out caps trailer carries a valid BC250_SCANOUT_CAPS_DESKTOP_GPU claim from KMD.
static __inline int bc250_scanout_caps_desktop_gpu(const struct bc250_scanout_caps* caps)
{
    if (!caps || caps->magic != BC250_SCANOUT_CAPS_MAGIC || caps->version != BC250_SCANOUT_CAPS_VERSION ||
        caps->size != BC250_SCANOUT_CAPS_BYTES)
        return 0;
    return (caps->flags & BC250_SCANOUT_CAPS_DESKTOP_GPU) != 0u;
}
