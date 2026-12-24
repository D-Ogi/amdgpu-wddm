/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#ifndef BC250_DISPLAY_MODES_H
#define BC250_DISPLAY_MODES_H
#include "surface_format.h"
#include "plane_format.h"
#include "../contract/bc250_scanout_primary.h"   // the pitch rule of a scan-out primary, by pixel size

// The pixel formats of the VidPN source modes that display.c offers for the one inherited geometry. Plain
// integers, so driver\kmd\test\display_modes_test.c compiles this without a WDK header.
//
// dxgkrnl builds D3DKMTGetDisplayModeList from the source mode sets, one entry per source mode and target mode,
// each with the source mode's D3DDDIFORMAT (D3DKMT_DISPLAYMODE.Format, d3dkmthk.h). We expect DXGI's
// GetDisplayModeList(Format) to return the entries with the D3DDDIFORMAT of Format (R8G8B8A8_UNORM is A8B8G8R8,
// R10G10B10A2_UNORM is A2B10G10R10; amdgpu_wddm_surface_format.h). This is not measured yet: tools\win\dxgimodes
// prints both lists side by side. Up to 0.7.200.1 the set held A8R8G8B8 only, and 3DMark Steel Nomad stopped
// with "Display mode list not found for given format" (lab session native-caps349). The record does not name
// the format that it asked for.
//
// The list comes from the shared table, never from a second whitelist:
//   1. the FIRMWARE_PLANE rows that DXGI can name (dxgi != 0): the plane the firmware left, BGRA8;
//   2. the COMPOSED rows that DXGI can name of 4 bytes a pixel or more, when the owner of the pipe can plan a
//      plane of the row's pixel size (Planned, below): RGBA8 and RGB10A2.
// Each row must also pass the format clause of the flip admission (Bc250PlaneScanoutBytes, plane_format.h, which
// scanout_admit.h calls). A committed source mode gives its format to the primary of the source: dxgkrnl's
// shared primary, and the primary of a full-screen swap chain. The first flip of that primary goes through the
// admission, so a mode in a format that the flip refuses is a mode whose flip fails. From 0.7.201 until the
// fix of BD-407 the list held A16B16G16R16F on these terms: DXGI gave a full-screen R16G16B16A16_FLOAT swap
// chain that mode, and SetFullscreenState failed (HLK FSPresentMS). RGBA16F is a COMPOSED row only, so it has
// no source mode now, and such a buffer is presented through composition as before. It gets a source mode when
// the plane can show it: a SCANOUT_PRIMARY row, a plane encoding, and the 64-bit plan class from the display
// plan of docs/archive/design/fp16-scanout.md.
//
// The plan classes. The display plan of a pipe depends on the pixel size of its plane and not on the format:
// AMD's bandwidth model has dm_444_32 for each format of 4 bytes a pixel and dm_444_64 for 8 bytes
// (plane_format.h, the same-size rule). Planned names the classes that the owner of the pipe can plan for a
// source mode in a format other than the firmware's. The owner is the retained pipe of the firmware on the
// static route and the connector commit on the connector route. The firmware's own format needs no class: each
// owner shows it. Bc250SourcePlanClasses gives the classes of a start from the plane format rule of the flip
// (plane_format.h Bc250PlaneFormatsOffered), so a start whose flip keeps the firmware's format has that format
// alone in its list. Until this rule the list of such a start held RGBA8 and RGB10A2, and the flip refused them:
// the static route by selection, a start that did not decode the firmware's format, and
// EnableScanoutPlaneFormats 0. No owner plans the 64-bit class yet.
// The size bound keeps the atlas rows out of the display mode list. A source mode's Stride scales the
// firmware's 4-byte pitch (Bc250SourceModeStride below), and A8, the 1-byte DirectComposition and XAML
// glyph and mask format, is never a swap-chain format (driver/contract/amdgpu_wddm_surface_format.h), so a
// display mode of it would name geometry no swap chain can ask for. COMPOSED names every surface the
// compositor opens, and since 0.7.207 that includes the A8 atlases DirectComposition shares. A8 is no scan-out
// row either, so the format clause keeps it out as well.
// The first entry is the GDI format, so a consumer that takes the first mode gets the desktop's format.
#define BC250_SOURCE_MODE_MAX 8ul

#define BC250_SOURCE_PLAN_32 1ul    // a plane of 4 bytes a pixel in a format other than the firmware's
#define BC250_SOURCE_PLAN_64 2ul    // a plane of 8 bytes a pixel

// The pixel size of the planes of one plan class, 0 for a value that is not one class.
static __inline unsigned long Bc250SourcePlanBytes(unsigned long Class)
{
    return Class == BC250_SOURCE_PLAN_32 ? 4ul : Class == BC250_SOURCE_PLAN_64 ? 8ul : 0ul;
}

// Nonzero when Planned has the plan class of a row of BytesPerPixel. A pixel size with no class has no plan.
static __inline int Bc250SourcePlanHas(unsigned long Planned, unsigned long BytesPerPixel)
{
    if (BytesPerPixel == 4) return (Planned & BC250_SOURCE_PLAN_32) != 0;
    if (BytesPerPixel == 8) return (Planned & BC250_SOURCE_PLAN_64) != 0;
    return 0;
}

// The plan classes of the source modes of a start. Composed is the full table with the OfferComposedSourceModes
// switch on; it is FALSE for the display-only table, which copies 4-byte BGRA pixels by CPU (display.c
// CopyRect). Decoded and FixedPipe are the two start inputs of the plane format rule (plane_format.h). The
// 64-bit class is not in the answer: the retained pipe keeps the firmware's 32-bit plan, and on the connector
// route the class is one of a target timing (Bc250SourceTargetClasses below), which no start gives yet.
static __inline unsigned long Bc250SourcePlanClasses(int Composed, int Decoded, int FixedPipe)
{
    if (!Composed) return 0;
    return Bc250PlaneFormatsOffered(Decoded, FixedPipe) ? BC250_SOURCE_PLAN_32 : 0ul;
}

// The plan classes of the source modes of one target timing of the connector route. Start is the answer of
// Bc250SourcePlanClasses for the start, and Target is the classes of the display plans of the target
// (BC250_SINK.TargetPlans, connector_link.c ConnectorLinkPrepare). A start with no class keeps the firmware's
// format on the plane, so a target has no class there. On another start the target decides: a target can have a
// valid plan for a plane of 4 bytes a pixel and none for a plane of 8 bytes. The static route has one plan,
// that of the retained pipe, so it reads the classes of the start alone.
static __inline unsigned long Bc250SourceTargetClasses(unsigned long Start, unsigned long Target)
{
    return Start ? (Target & (BC250_SOURCE_PLAN_32 | BC250_SOURCE_PLAN_64)) : 0ul;
}

static __inline unsigned long Bc250SourceModeFormats(unsigned long Planned, unsigned long* Formats,
                                                     unsigned long Max)
{
    unsigned int count, i, pass;
    unsigned long n = 0;
    const AMDGPU_WDDM_SURFACE_FORMAT* rows = amdgpu_wddm_surface_formats(&count);
    for (pass = 0; pass < 2; ++pass) {
        if (pass == 1 && !Planned) break;
        for (i = 0; i < count; ++i) {
            // FIRMWARE_PLANE and not SCANOUT_PRIMARY for the first pass: from 0.7.216.20 RGBA8 and RGB10A2 are
            // scan-out rows too (the flip programs the plane's format), but the display-only table copies
            // 4-byte BGRA pixels by CPU and its desktop stays in the firmware's format.
            const int firmware = amdgpu_wddm_surface_admit(&rows[i], AMDGPU_WDDM_SURFACE_FIRMWARE_PLANE) != 0;
            const int composed = amdgpu_wddm_surface_admit(&rows[i], AMDGPU_WDDM_SURFACE_COMPOSED) != 0;
            if (!rows[i].dxgi || rows[i].bytes_per_pixel < 4) continue;
            if (!Bc250PlaneScanoutBytes(rows[i].d3dddi)) continue;
            if (pass == 0 ? !firmware : (firmware || !composed)) continue;
            if (pass == 1 && !Bc250SourcePlanHas(Planned, rows[i].bytes_per_pixel)) continue;
            if (n < Max) Formats[n] = rows[i].d3dddi;
            ++n;
        }
    }
    return n;
}

// Nonzero when a source mode of Format is one that Bc250SourceModeFormats offers for the same Planned.
static __inline int Bc250SourceModeAdmitted(unsigned long Planned, unsigned long Format)
{
    unsigned long formats[BC250_SOURCE_MODE_MAX], n, i;
    n = Bc250SourceModeFormats(Planned, formats, BC250_SOURCE_MODE_MAX);
    for (i = 0; i < n && i < BC250_SOURCE_MODE_MAX; ++i)
        if (formats[i] == Format) return 1;
    return 0;
}

// The Stride of a source mode of Format: the firmware's pitch scaled from 4 bytes a pixel to the row's size, so
// the padding of the inherited plane is kept. 0 when the format is no source mode of the table, or when the
// pitch does not divide or fit. The size bound and the format clause are the same ones Bc250SourceModeFormats
// applies, and they are here as well as there: the two answers must agree for every format, or a caller that
// asks for a stride before it asks for the format gets a row size for a mode the plane cannot show instead of
// the 0 that means "no mode". X8R8G8B8 is the one row with a stride and no mode: it passes the clause, and
// DXGI has no display format for it.
static __inline unsigned long Bc250SourceModeStride(unsigned long Format, unsigned long PostPitch)
{
    const AMDGPU_WDDM_SURFACE_FORMAT* row = amdgpu_wddm_surface_format_by_d3dddi((unsigned int)Format);
    const unsigned long bytes = Bc250PlaneScanoutBytes(Format);
    unsigned long pixels;
    if (!row || row->bytes_per_pixel < 4 || !bytes || PostPitch == 0 || (PostPitch & 3ul)) return 0;
    pixels = PostPitch / 4ul;
    if (pixels > 0xfffffffful / bytes) return 0;
    return pixels * bytes;
}

// The Stride of a source mode of Format on the connector route, for a target of Width pixels: the pitch of the
// scan-out primary of that mode. The shells and the router make each primary with bc250_scanout_primary_pitch
// (driver/contract/bc250_scanout_primary.h), which rounds a row of the format's pixel size up to 256 bytes.
// For a row of 4 bytes the value is the one that Bc250SourceModeStride gives for DcnPrimaryPitch(Width)
// (dcn_translate.c), which was the stride of this route before BD-407. A row of 8 bytes does not get its pitch
// from a scaled 4-byte pitch: at 1366 pixels the 4-byte pitch has 1408 pixels and the 8-byte pitch has 1376.
// The size bound and the format clause are those of Bc250SourceModeStride, so the two functions give 0 for the
// same formats. 0 also for a width that has no pitch.
static __inline unsigned long Bc250SourceModePrimaryStride(unsigned long Format, unsigned long Width)
{
    const AMDGPU_WDDM_SURFACE_FORMAT* row = amdgpu_wddm_surface_format_by_d3dddi((unsigned int)Format);
    const unsigned long bytes = Bc250PlaneScanoutBytes(Format);
    if (!row || row->bytes_per_pixel < 4 || !bytes) return 0;
    return bc250_scanout_primary_pitch((unsigned int)Width, (unsigned int)bytes);
}

#endif
