/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "runtime-surface.h"
#include "runtime-surface-format.h"
#include "../../contract/bc250_direct_flip.h"
namespace bc250::umd {
static_assert(BC250_DIRECT_FLIP_CHECK_IMMEDIATE==D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE);
static_assert(BC250_VIDPN_SOURCE_UNINITIALIZED==D3DDDI_ID_UNINITIALIZED);

// Converts a RuntimeSurface into the shared contract descriptor evaluated by bc250_direct_flip_reason.
inline bc250_direct_flip_resource direct_flip_resource_of(const RuntimeSurface &s) {
    bc250_direct_flip_resource r{};
    r.recorded=(s.phase==SurfacePhase::ready && s.allocation.allocation!=0 &&
                s.form==SurfaceForm::linear) ? 1 : 0;
    r.opened=s.opened ? 1 : 0;
    r.primary=s.primary ? 1 : 0;
    r.shared=s.record.Shared ? 1 : 0;
    r.vidpn_source=s.vidpn_source;
    r.width=s.desc.Width;
    r.height=s.desc.Height;
    r.pitch=s.pitch;
    r.format=UINT(s.desc.Format);
    r.record=s.record;
    return r;
}

// M15.14: app-side CheckDirectFlipSupport for two created primaries on the same device.
inline bc250_direct_flip_refusal direct_flip_reason(const RuntimeSurface *front,const RuntimeSurface *back) {
    if (!front || !back || front==back) return BC250_DIRECT_FLIP_HANDLE;
    if (front->phase!=SurfacePhase::ready || back->phase!=SurfacePhase::ready ||
        !front->allocation.allocation || !back->allocation.allocation) return BC250_DIRECT_FLIP_RECORD;
    if (!front->primary || !back->primary) return BC250_DIRECT_FLIP_PRIMARY;
    if (front->vidpn_source==BC250_VIDPN_SOURCE_UNINITIALIZED ||
        back->vidpn_source==BC250_VIDPN_SOURCE_UNINITIALIZED ||
        front->vidpn_source>=BC250_SCANOUT_CAPS_MAX_SOURCES ||
        front->vidpn_source!=back->vidpn_source) return BC250_DIRECT_FLIP_VIDPN_SOURCE;
    if (!front->scanout) return BC250_DIRECT_FLIP_CLIENT_SCANNABLE;
    if (!back->scanout) return BC250_DIRECT_FLIP_COMPOSITOR_SCANNABLE;
    const auto *row=runtime_scanout_format(front->desc.Format);
    if (!row || row!=runtime_scanout_format(back->desc.Format)) return BC250_DIRECT_FLIP_FORMAT;
    if (front->desc.Width!=back->desc.Width || front->desc.Height!=back->desc.Height)
        return BC250_DIRECT_FLIP_GEOMETRY;
    if (!front->pitch || !back->pitch) return BC250_DIRECT_FLIP_PITCH_UNKNOWN;
    return front->pitch==back->pitch ? BC250_DIRECT_FLIP_OK : BC250_DIRECT_FLIP_PITCH;
}
inline bool direct_flip_supported(const RuntimeSurface *front,const RuntimeSurface *back) {
    return direct_flip_reason(front,back)==BC250_DIRECT_FLIP_OK;
}

// Compositor + app CheckDirectFlipSupport rule:
// - When either surface was opened (compositor device checking client hResource1 against its own
//   created primary hResource2), evaluate the shared asymmetric contract rule in bc250_direct_flip.h
//   against the live bc250_scanout_caps trailer (including K4 IMMEDIATE cross-swizzle refusal).
// - When both surfaces are created primaries on this device, retain the existing app behavior above.
inline bc250_direct_flip_refusal direct_flip_reason(const bc250_scanout_caps &caps,const RuntimeSurface *resource1,
                                  const RuntimeSurface *resource2,UINT checkFlags) {
    if (!resource1 || !resource2 || resource1==resource2) return BC250_DIRECT_FLIP_HANDLE;
    if (resource1->opened || resource2->opened) {
        const bc250_direct_flip_resource client=direct_flip_resource_of(*resource1);
        const bc250_direct_flip_resource compositor=direct_flip_resource_of(*resource2);
        return bc250_direct_flip_reason(&caps,&client,&compositor,checkFlags);
    }
    const bc250_direct_flip_refusal app=direct_flip_reason(resource1,resource2);
    if (app!=BC250_DIRECT_FLIP_OK) return app;
    if (caps.magic==BC250_SCANOUT_CAPS_MAGIC && caps.version==BC250_SCANOUT_CAPS_VERSION) {
        if (resource1->vidpn_source>=bc250_scanout_source_count(&caps))
            return BC250_DIRECT_FLIP_VIDPN_SOURCE;
        if ((caps.flags&BC250_SCANOUT_CAPS_DIRECT_FLIP)!=0u &&
            (!bc250_scanout_single_source(&caps) ||
             resource1->vidpn_source!=bc250_scanout_single_active_source(&caps)))
            return BC250_DIRECT_FLIP_VIDPN_SOURCE;
    }
    return BC250_DIRECT_FLIP_OK;
}
inline bool direct_flip_supported(const bc250_scanout_caps &caps,const RuntimeSurface *resource1,
                                  const RuntimeSurface *resource2,UINT checkFlags) {
    return direct_flip_reason(caps,resource1,resource2,checkFlags)==BC250_DIRECT_FLIP_OK;
}
}
