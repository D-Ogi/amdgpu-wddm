/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/contract/bc250_direct_flip.h - shared DirectFlip admission rule for the compositor device.
 *
 * Pure C/C++ function of the adapter's scan-out caps trailer (bc250_scanout_caps.h), the two surfaces
 * (opened client buffer and created compositor front buffer), and the check flags. Both the D3D11 DXVK
 * shell (driver/umd/dxvk/ddi-direct-flip.h) and the desktop router front (driver/umd/router/
 * front-direct-flip.h) can evaluate this single source of truth without WDK or SDK headers.
 *
 * The two sides are intentionally asymmetric:
 *   client     (hResource1) an opened shared surface from the application; aperture-resident unless its
 *              own E26R v3 SCANOUT bit moved it to the local segment (WddmGdiRecordScannable).
 *   compositor (hResource2) a primary this device created itself; non-shared type-0 placement is already
 *              VRAM with AccessedPhysically (WddmGdiCreatedScannable).
 *
 * Cross-format pairs (e.g. RGBA8 client over BGRA8 compositor) are admitted when both rows pass
 * bc250_scanout_format_admitted with the trailer's flags and share bytes_per_pixel, EXCEPT when
 * BC250_DIRECT_FLIP_CHECK_IMMEDIATE is set (audit finding K4: the display plane latches pixel format and
 * red/blue crossbar at VUPDATE only).
 */
#ifndef BC250_DIRECT_FLIP_H
#define BC250_DIRECT_FLIP_H

#include "bc250_scanout_caps.h"
#include "amdgpu_wddm_surface_format.h"
#include "../kmd/gdi_private.h"
#include "../kmd/surface_resource_private.h"

#if defined(__cplusplus)
extern "C" {
#endif

/* Mirrors D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE (d3d10umddi.h). Consumers with WDK headers static_assert it. */
#define BC250_DIRECT_FLIP_CHECK_IMMEDIATE 0x00000001u

enum bc250_direct_flip_refusal {
    BC250_DIRECT_FLIP_OK = 0,
    BC250_DIRECT_FLIP_HANDLE = 1,
    BC250_DIRECT_FLIP_GATED = 2,
    BC250_DIRECT_FLIP_RECORD = 3,
    BC250_DIRECT_FLIP_SIDES = 4,
    BC250_DIRECT_FLIP_PRIMARY = 5,
    BC250_DIRECT_FLIP_VIDPN_SOURCE = 6,
    BC250_DIRECT_FLIP_CLIENT_SCANNABLE = 7,
    BC250_DIRECT_FLIP_COMPOSITOR_SCANNABLE = 8,
    BC250_DIRECT_FLIP_FORMAT = 9,
    BC250_DIRECT_FLIP_GEOMETRY = 10,
    BC250_DIRECT_FLIP_SOURCE_GEOMETRY = 11,
    BC250_DIRECT_FLIP_PITCH_UNKNOWN = 12,
    BC250_DIRECT_FLIP_PITCH = 13,
    BC250_DIRECT_FLIP_IMMEDIATE_SWIZZLE = 14,
    BC250_DIRECT_FLIP_RULE_COUNT = 15,
};

struct bc250_direct_flip_resource {
    int recorded;
    int opened;
    int primary;
    int shared;
    unsigned int vidpn_source;
    int vidpn_source_implicit;
    unsigned int width;
    unsigned int height;
    unsigned int pitch;
    unsigned int format; /* DXGI_FORMAT */
    BC250_SURFACE_RESOURCE_PRIVATE record;
};

static __inline const char *bc250_direct_flip_refusal_text(unsigned int reason)
{
    switch (reason) {
    case BC250_DIRECT_FLIP_OK: return "supported";
    case BC250_DIRECT_FLIP_HANDLE: return "handle";
    case BC250_DIRECT_FLIP_GATED: return "gated";
    case BC250_DIRECT_FLIP_RECORD: return "record";
    case BC250_DIRECT_FLIP_SIDES: return "sides";
    case BC250_DIRECT_FLIP_PRIMARY: return "primary";
    case BC250_DIRECT_FLIP_VIDPN_SOURCE: return "vidpn-source";
    case BC250_DIRECT_FLIP_CLIENT_SCANNABLE: return "client-scannable";
    case BC250_DIRECT_FLIP_COMPOSITOR_SCANNABLE: return "compositor-scannable";
    case BC250_DIRECT_FLIP_FORMAT: return "format";
    case BC250_DIRECT_FLIP_GEOMETRY: return "geometry";
    case BC250_DIRECT_FLIP_SOURCE_GEOMETRY: return "source-geometry";
    case BC250_DIRECT_FLIP_PITCH_UNKNOWN: return "pitch-unknown";
    case BC250_DIRECT_FLIP_PITCH: return "pitch";
    case BC250_DIRECT_FLIP_IMMEDIATE_SWIZZLE: return "immediate-swizzle";
    default: return "unknown";
    }
}

/* Storage format or its sRGB view (excluding opaque B8G8R8X8 views); 0 for unknown formats. */
static __inline const AMDGPU_WDDM_SURFACE_FORMAT *bc250_direct_flip_format(unsigned int dxgi)
{
    unsigned int count = 0, i;
    const AMDGPU_WDDM_SURFACE_FORMAT *rows = amdgpu_wddm_surface_formats(&count);
    if (!dxgi)
        return 0;
    for (i = 0; i < count; ++i)
        if (rows[i].dxgi && (dxgi == rows[i].dxgi || (rows[i].dxgi_srgb && dxgi == rows[i].dxgi_srgb)))
            return &rows[i];
    return 0;
}

/* Evaluates the asymmetric compositor DirectFlip rule for client (hResource1) and compositor (hResource2). */
static __inline enum bc250_direct_flip_refusal bc250_direct_flip_reason(
    const struct bc250_scanout_caps *caps,
    const struct bc250_direct_flip_resource *client,
    const struct bc250_direct_flip_resource *compositor,
    unsigned int check_flags)
{
    const AMDGPU_WDDM_SURFACE_FORMAT *row;
    const AMDGPU_WDDM_SURFACE_FORMAT *own;
    if (!client || !compositor || client == compositor)
        return BC250_DIRECT_FLIP_HANDLE;
    if (!caps || caps->magic != BC250_SCANOUT_CAPS_MAGIC ||
        caps->version != BC250_SCANOUT_CAPS_VERSION ||
        !(caps->flags & BC250_SCANOUT_CAPS_DIRECT_FLIP))
        return BC250_DIRECT_FLIP_GATED;
    if (!client->recorded || !compositor->recorded)
        return BC250_DIRECT_FLIP_RECORD;
    if (!client->opened || compositor->opened)
        return BC250_DIRECT_FLIP_SIDES;
    if (!client->primary || !compositor->primary)
        return BC250_DIRECT_FLIP_PRIMARY;
    {
        const int single = bc250_scanout_single_source(caps);
        const unsigned int src_count = bc250_scanout_source_count(caps);
        const unsigned int active_src = bc250_scanout_single_active_source(caps);
        unsigned int comp_source = compositor->vidpn_source;
        if (!single)
            return BC250_DIRECT_FLIP_VIDPN_SOURCE;
        if (comp_source == BC250_VIDPN_SOURCE_UNINITIALIZED &&
            compositor->vidpn_source_implicit)
            comp_source = active_src;
        if (comp_source == BC250_VIDPN_SOURCE_UNINITIALIZED ||
            comp_source >= src_count ||
            comp_source != active_src)
            return BC250_DIRECT_FLIP_VIDPN_SOURCE;
        if (client->vidpn_source != BC250_VIDPN_SOURCE_UNINITIALIZED &&
            (client->vidpn_source >= src_count || client->vidpn_source != comp_source))
            return BC250_DIRECT_FLIP_VIDPN_SOURCE;
    }
    if (!WddmGdiRecordScannable(&client->record, (unsigned int)sizeof(client->record)))
        return BC250_DIRECT_FLIP_CLIENT_SCANNABLE;
    if (!WddmGdiCreatedScannable(&compositor->record, (unsigned int)sizeof(compositor->record)))
        return BC250_DIRECT_FLIP_COMPOSITOR_SCANNABLE;
    row = bc250_direct_flip_format(client->format);
    own = bc250_direct_flip_format(compositor->format);
    if (!bc250_scanout_format_admitted(row, caps->flags) ||
        !bc250_scanout_format_admitted(own, caps->flags) ||
        row->bytes_per_pixel != own->bytes_per_pixel)
        return BC250_DIRECT_FLIP_FORMAT;
    if ((check_flags & BC250_DIRECT_FLIP_CHECK_IMMEDIATE) != 0u && row->d3dddi != own->d3dddi)
        return BC250_DIRECT_FLIP_IMMEDIATE_SWIZZLE;
    if (client->width != compositor->width || client->height != compositor->height)
        return BC250_DIRECT_FLIP_GEOMETRY;
    if (client->width != caps->post_width || client->height != caps->post_height)
        return BC250_DIRECT_FLIP_SOURCE_GEOMETRY;
    if (!client->pitch || !compositor->pitch)
        return BC250_DIRECT_FLIP_PITCH_UNKNOWN;
    if (client->pitch != compositor->pitch)
        return BC250_DIRECT_FLIP_PITCH;
    return BC250_DIRECT_FLIP_OK;
}

static __inline int bc250_direct_flip_supported(
    const struct bc250_scanout_caps *caps,
    const struct bc250_direct_flip_resource *client,
    const struct bc250_direct_flip_resource *compositor,
    unsigned int check_flags)
{
    return bc250_direct_flip_reason(caps, client, compositor, check_flags) == BC250_DIRECT_FLIP_OK;
}

#if defined(__cplusplus)
}
#endif

#endif /* BC250_DIRECT_FLIP_H */
