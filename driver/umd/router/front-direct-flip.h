/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// SPDX-License-Identifier: MIT
//
// M15.14: the answer of `pfnCheckDirectFlipSupport`, as a pure function of the adapter's published
// scan-out capabilities and the two surfaces alone, so that a host gate drives the production rule
// instead of a copy of it (tests/test-router.cpp). From increment 2 the entry writes this answer: TRUE
// exactly when every clause below holds (front-device.cpp, CheckDirectFlipSupport).
//
// The runtime asks whether the application's back buffer may take the place of the compositor's front
// buffer with no copy in between. Answering TRUE is not a promise of hardware scan-out: the kernel
// driver's `SetVidPnSourceAddress` still re-derives the POST geometry, the pitch, the 4 KiB address and
// the segment. Answering TRUE wrongly is worse than a lost optimisation. The flip that then fails
// carries `SharedPrimaryTransition`, and the contract says of that case: "the operating system will not
// seamlessly fail back to composition mode, and presentation will be incorrect"
// (ref/ddi-display/d3dkmddi.md:12793). The screen goes black and nothing composes it again. So the rule
// is the narrowest one that can be true of both surfaces, and every clause has a name a trace prints.
//
// THE TWO SIDES ARE NOT SYMMETRIC. Both surfaces must be ones the display core can read, and they earn
// that differently (driver/kmd/gdi_private.h states the pair and the reason):
//
//   the application's   hResource1: a surface opened into the compositor's device
//                       (ref/ddi-display/d3d10umddi.md:8809-8817). Its E26R record travelled with the
//                       handle and says what its creator asked for. A shared surface is aperture
//                       resident unless its own SCANOUT bit moved it to the local segment, so here the
//                       bit is the whole question: `WddmGdiRecordScannable`.
//   the compositor's    hResource2: a surface this device created itself. It is not shared, so its
//                       type-0 placement is already VRAM with AccessedPhysically and the display core
//                       has been reading it at the refresh rate all along. It never asks for scan-out,
//                       and demanding the SCANOUT bit of it would make this rule refuse every pair the
//                       operating system can pass: `WddmGdiCreatedScannable`.
//
// NEVER `WddmGdiScannable(WddmGdiRecordPolicy(record))`. That composition is fail-OPEN by its own
// contract comment: it says yes about a surface whose record could not be read, because the kernel
// driver's CreateAllocation must still place a standard allocation that carries no record at all. Read
// as "can the display core read this", the same answer is a TRUE about an aperture-resident buffer whose
// address `DcnTranslateCardAddress` refuses - after the runtime had stopped copying. Both functions this
// rule uses refuse every record they could not read.
//
// Both derivations end in the kernel driver's own placement arithmetic, called here from user mode, so
// an answer given here and the placement given at `DxgkDdiCreateAllocation` cannot disagree.
//
// IMMEDIATE (`D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE`) says the runtime would present without waiting
// for the vertical blank. For a pair of one and the same swizzle nothing in the rule changes with it:
// the front neither queues the flip nor owns the retire, and refusing the flag would only send an
// immediate present back to a copy.
//
// THE TWO FORMATS MAY DIFFER (0.7.216.20), BUT NOT UNDER IMMEDIATE (0.7.216.26, audit finding K4). The
// contract asks for compatible "swizzle formats" and then says: "If the swizzle can only be changed at
// every VSync interval, ensure that the CheckDirectFlipFlags parameter does not have a value of
// D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE" (ref/ddi-display/d3d10umddi.md:8833-8838). This hardware can
// change the swizzle at VSync and at no other moment: the kernel driver writes the plane's pixel format,
// its red/blue crossbar and the address of every flip in one OTG master-update-lock window, and it
// clears SURFACE_FLIP_TYPE, so both latch at the next VUPDATE (driver/kmd/dcn.c, DcnFlipWriteSequence).
// Latching them together keeps the colours right - no frame shows one buffer's bytes read in the other
// buffer's order - but it does not make the swizzle changeable off the vertical blank, which is the only
// thing the clause asks about. The earlier comment read that atomicity as an exemption; it is not one,
// and an answer of TRUE here is given before the runtime commits to DirectFlip, so later ignoring the
// immediate request cannot repair it.
//
// So: an RGBA8 back buffer may take the place of the compositor's BGRA8 front buffer when both rows pass
// bc250_scanout_format_admitted with the trailer's flags and have the same bytes per pixel, and the
// question is not an IMMEDIATE one (`FlipRefusal::immediate_swizzle` when it is). The kernel driver
// programs the client's format at the flip and the firmware's BGRA8 at the flip back. A pair of the same
// row changes no swizzle at all and keeps the IMMEDIATE answer it had. The day a plane can take a new
// format off the vertical blank, that mechanism - and not this comment - lifts the clause.
//
// SINGLE SOURCE OF TRUTH. The refusal vocabulary, text table and clause order live in
// `driver/contract/bc250_direct_flip.h`, shared with the D3D11 DXVK shell (`driver/umd/dxvk/
// ddi-direct-flip.h`). This header adapts `bc250front::Resource` to `bc250_direct_flip_resource` and
// preserves the typed `FlipRefusal` / `FlipLog` interface for `front-device.cpp` and `test-router.cpp`.
#ifndef BC250_FRONT_DIRECT_FLIP_H
#define BC250_FRONT_DIRECT_FLIP_H

#include "front-resource.h"
#include "front-flip-log.h"
#include <cstdio>
#include "../../contract/bc250_direct_flip.h"

namespace bc250front {

enum class FlipRefusal {
    none = BC250_DIRECT_FLIP_OK,
    handle = BC250_DIRECT_FLIP_HANDLE,              // a null handle, or one surface given twice
    gated = BC250_DIRECT_FLIP_GATED,                // the kernel driver published no DirectFlip admission for this adapter start
    record = BC250_DIRECT_FLIP_RECORD,              // one of the two has no front record: not created or opened through this front
    sides = BC250_DIRECT_FLIP_SIDES,                // hResource1 is not an opened surface, or hResource2 is not one this device created
    primary = BC250_DIRECT_FLIP_PRIMARY,            // one of them is not a primary of a swap chain
    vidpn_source = BC250_DIRECT_FLIP_VIDPN_SOURCE,  // they do not name the one video present source this adapter has
    client_scannable = BC250_DIRECT_FLIP_CLIENT_SCANNABLE,          // the application's record never asked for scan-out, or its placement is unreadable
    compositor_scannable = BC250_DIRECT_FLIP_COMPOSITOR_SCANNABLE,  // the display core cannot read the compositor's own buffer where it is placed
    format = BC250_DIRECT_FLIP_FORMAT,              // a side's row is not admitted for scan-out on this start, or the two rows differ in bytes per pixel
    geometry = BC250_DIRECT_FLIP_GEOMETRY,          // the two differ in width or height
    source_geometry = BC250_DIRECT_FLIP_SOURCE_GEOMETRY,  // or they differ from the source mode the kernel driver admits a flip at now
    pitch_unknown = BC250_DIRECT_FLIP_PITCH_UNKNOWN,      // one side's pitch is not known here
    pitch = BC250_DIRECT_FLIP_PITCH,                // the two differ in pitch
    immediate_swizzle = BC250_DIRECT_FLIP_IMMEDIATE_SWIZZLE,  // the question is IMMEDIATE and the two rows need a VSync-only swizzle change
};

// D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE (d3d10umddi.h). Mirrored in bc250_direct_flip.h so that this rule
// stays a pure function of its arguments; front-device.cpp static_asserts the mirror against the WDK enumeration.
static const unsigned kFlipCheckImmediate = BC250_DIRECT_FLIP_CHECK_IMMEDIATE;

inline const char *FlipRefusalText(FlipRefusal reason)
{
    return bc250_direct_flip_refusal_text(static_cast<unsigned int>(reason));
}

inline bc250_direct_flip_resource DirectFlipResourceOf(const Resource &resource)
{
    bc250_direct_flip_resource out = {};
    out.recorded = resource.recorded ? 1 : 0;
    out.opened = resource.opened ? 1 : 0;
    out.primary = resource.primary ? 1 : 0;
    out.shared = resource.shared ? 1 : 0;
    out.vidpn_source = resource.vidpn_source;
    out.width = resource.width;
    out.height = resource.height;
    out.pitch = resource.pitch;
    out.format = resource.format;
    out.record = resource.record;
    return out;
}

// `client` is hResource1 (the application's buffer, opened into this device) and `compositor` is
// hResource2 (this device's own front buffer). The rule is deliberately not symmetric in that order: a
// pair given the other way round is refused with "sides", which is a fail-safe FALSE and never a flip of
// the wrong buffer. Delegates to the shared contract rule in driver/contract/bc250_direct_flip.h.
inline FlipRefusal FlipReason(const bc250_scanout_caps &caps, const Resource *client,
                              const Resource *compositor, unsigned checkFlags)
{
    if (!client || !compositor || client == compositor) return FlipRefusal::handle;
    const bc250_direct_flip_resource client_desc = DirectFlipResourceOf(*client);
    const bc250_direct_flip_resource compositor_desc = DirectFlipResourceOf(*compositor);
    return static_cast<FlipRefusal>(
        bc250_direct_flip_reason(&caps, &client_desc, &compositor_desc, checkFlags));
}

inline bool FlipSupported(const bc250_scanout_caps &caps, const Resource *client,
                          const Resource *compositor, unsigned checkFlags)
{
    return FlipReason(caps, client, compositor, checkFlags) == FlipRefusal::none;
}

// The log counts every answer per rule (front-flip-log.h), one counter per value of the enum above.
static_assert(BC250_DIRECT_FLIP_RULE_COUNT == kFlipRules,
              "bc250_direct_flip_refusal changed: kFlipRules in front-flip-log.h must count every rule");
static_assert(static_cast<unsigned>(FlipRefusal::immediate_swizzle) + 1 == kFlipRules,
              "FlipRefusal changed: kFlipRules in front-flip-log.h must count every rule");
static_assert(static_cast<unsigned>(FlipRefusal::none) == 0, "rules[0] of the flip log is the TRUE count");

// The rules part of a summary line: "supported:12,gated:3", in the enum's order, rules with a zero count left
// out, "none" when there was no call. Always terminated; a short buffer cuts the list, never the line.
inline void FlipLogRules(const FlipLog *log, char *out, size_t size)
{
    if (!out || !size) return;
    out[0] = 0;
    size_t used = 0;
    for (unsigned i = 0; i < kFlipRules; ++i) {
        const long count = log->rules[i];
        if (!count) continue;
        const int n = _snprintf_s(out + used, size - used, _TRUNCATE, "%s%s:%ld", used ? "," : "",
                                  FlipRefusalText(static_cast<FlipRefusal>(i)), count);
        if (n < 0) return;
        used += (size_t)n;
    }
    if (!used) _snprintf_s(out, size, _TRUNCATE, "none");
}

}  // namespace bc250front

#endif
