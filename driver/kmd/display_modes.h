#ifndef BC250_DISPLAY_MODES_H
#define BC250_DISPLAY_MODES_H
#include "surface_format.h"
#include "plane_format.h"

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
//   2. with Composed, the COMPOSED rows that DXGI can name of 4 bytes a pixel or more: RGBA8 and RGB10A2.
// Each row must also pass the format clause of the flip admission (Bc250PlaneScanoutBytes, plane_format.h, which
// scanout_admit.h calls). A committed source mode gives its format to the primary of the source: dxgkrnl's
// shared primary, and the primary of a full-screen swap chain. The first flip of that primary goes through the
// admission, so a mode in a format that the clause refuses is a mode whose flip fails. From 0.7.201 until the
// fix of BD-407 the list held A16B16G16R16F on these terms: DXGI gave a full-screen R16G16B16A16_FLOAT swap
// chain that mode, and SetFullscreenState failed (HLK FSPresentMS). RGBA16F is a COMPOSED row only, so it has
// no source mode now, and such a buffer is presented through composition as before. It gets a source mode when
// the plane can show it: a SCANOUT_PRIMARY row, a plane encoding, and the display plan of
// docs/design/fp16-scanout.md. The clause is necessary for a mode and is not the whole rule: it does not ask
// whether this start programs a plane format at all (dcn.c DcnPlaneFormatsOpen), which that design page names
// as an open point for RGBA8 and RGB10A2.
// The size bound keeps the atlas rows out of the display mode list. A source mode's Stride scales the
// firmware's 4-byte pitch (Bc250SourceModeStride below), and A8, the 1-byte DirectComposition and XAML
// glyph and mask format, is never a swap-chain format (driver/contract/amdgpu_wddm_surface_format.h), so a
// display mode of it would name geometry no swap chain can ask for. COMPOSED names every surface the
// compositor opens, and since 0.7.207 that includes the A8 atlases DirectComposition shares. A8 is no scan-out
// row either, so the format clause keeps it out as well.
// The first entry is the GDI format, so a consumer that takes the first mode gets the desktop's format.
// Composed is FALSE for the display-only table, which copies 4-byte pixels by CPU (display.c CopyRect).
#define BC250_SOURCE_MODE_MAX 8ul

static __inline unsigned long Bc250SourceModeFormats(int Composed, unsigned long* Formats, unsigned long Max)
{
    unsigned int count, i, pass;
    unsigned long n = 0;
    const AMDGPU_WDDM_SURFACE_FORMAT* rows = amdgpu_wddm_surface_formats(&count);
    for (pass = 0; pass < 2; ++pass) {
        if (pass == 1 && !Composed) break;
        for (i = 0; i < count; ++i) {
            // FIRMWARE_PLANE and not SCANOUT_PRIMARY for the first pass: from 0.7.216.20 RGBA8 and RGB10A2 are
            // scan-out rows too (the flip programs the plane's format), but the display-only table copies
            // 4-byte BGRA pixels by CPU and its desktop stays in the firmware's format.
            const int firmware = amdgpu_wddm_surface_admit(&rows[i], AMDGPU_WDDM_SURFACE_FIRMWARE_PLANE) != 0;
            const int composed = amdgpu_wddm_surface_admit(&rows[i], AMDGPU_WDDM_SURFACE_COMPOSED) != 0;
            if (!rows[i].dxgi || rows[i].bytes_per_pixel < 4) continue;
            if (!Bc250PlaneScanoutBytes(rows[i].d3dddi)) continue;
            if (pass == 0 ? !firmware : (firmware || !composed)) continue;
            if (n < Max) Formats[n] = rows[i].d3dddi;
            ++n;
        }
    }
    return n;
}

// Nonzero when a source mode of Format is one that Bc250SourceModeFormats offers.
static __inline int Bc250SourceModeAdmitted(int Composed, unsigned long Format)
{
    unsigned long formats[BC250_SOURCE_MODE_MAX], n, i;
    n = Bc250SourceModeFormats(Composed, formats, BC250_SOURCE_MODE_MAX);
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

#endif
