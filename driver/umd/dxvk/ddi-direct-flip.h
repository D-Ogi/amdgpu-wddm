/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// SPDX-License-Identifier: MIT
#pragma once
#include "runtime-surface.h"
#include "runtime-surface-format.h"
#include "../../contract/bc250_direct_flip.h"
namespace bc250::umd {
static_assert(BC250_DIRECT_FLIP_CHECK_IMMEDIATE==D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE);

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
inline bool direct_flip_supported(const RuntimeSurface *front,const RuntimeSurface *back) {
    if (!front || !back || front==back) return false;
    if (front->phase!=SurfacePhase::ready || back->phase!=SurfacePhase::ready) return false;
    if (!front->allocation.allocation || !back->allocation.allocation) return false;
    if (!front->primary || !back->primary || front->vidpn_source!=back->vidpn_source) return false;
    if (!front->scanout || !back->scanout) return false;
    const auto *row=runtime_scanout_format(front->desc.Format);
    if (!row || row!=runtime_scanout_format(back->desc.Format)) return false;
    return front->desc.Width==back->desc.Width && front->desc.Height==back->desc.Height &&
        front->pitch==back->pitch && front->pitch!=0;
}

// Compositor + app CheckDirectFlipSupport rule:
// - When either surface was opened (compositor device checking client hResource1 against its own
//   created primary hResource2), evaluate the shared asymmetric contract rule in bc250_direct_flip.h
//   against the live bc250_scanout_caps trailer (including K4 IMMEDIATE cross-swizzle refusal).
// - When both surfaces are created primaries on this device, retain the existing app behavior above.
inline bool direct_flip_supported(const bc250_scanout_caps &caps,const RuntimeSurface *resource1,
                                  const RuntimeSurface *resource2,UINT checkFlags) {
    if (!resource1 || !resource2 || resource1==resource2) return false;
    if (resource1->opened || resource2->opened) {
        const bc250_direct_flip_resource client=direct_flip_resource_of(*resource1);
        const bc250_direct_flip_resource compositor=direct_flip_resource_of(*resource2);
        return bc250_direct_flip_supported(&caps,&client,&compositor,checkFlags)!=0;
    }
    return direct_flip_supported(resource1,resource2);
}
}
