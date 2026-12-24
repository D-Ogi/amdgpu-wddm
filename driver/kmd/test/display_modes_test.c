/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host test of display_modes.h (0.7.201): the pixel formats of the VidPN source modes display.c offers, the set
// CommitVidPn and IsSupportedVidPn accept, the plan classes of a start, and the stride of each mode. Built with
// no WDK header by run_display_modes.ps1. The D3DDDIFORMAT numbers below are checked against d3dukmdt.h by
// wddm.c's C_ASSERTs on the shared table; here they only name the expected rows.
#include <stdio.h>
#include "../display_modes.h"
#include "../dcn_translate.h"     // DcnPrimaryPitch: the 4-byte pitch that the stride of the connector route had

static int g_failures, g_checks;

#define CHECK(cond) \
    do { g_checks++; if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } } while (0)

#define FMT_A8 28ul
#define FMT_A8R8G8B8 21ul
#define FMT_X8R8G8B8 22ul
#define FMT_A2B10G10R10 31ul
#define FMT_A8B8G8R8 32ul
#define FMT_X8B8G8R8 33ul
#define FMT_A2R10G10B10 35ul
#define FMT_A16B16G16R16F 113ul

int main(void)
{
    unsigned long f[BC250_SOURCE_MODE_MAX];
    unsigned long n, i, j;

    // No plan class (the display-only table, the OfferComposedSourceModes switch at 0, and a start whose flip
    // keeps the firmware's format): the one mode of 0.7.200.1.
    n = Bc250SourceModeFormats(0, f, BC250_SOURCE_MODE_MAX);
    CHECK(n == 1);
    CHECK(f[0] == FMT_A8R8G8B8);

    // The 32-bit plan class: the scan-out format first (the desktop takes the first GDI format), then the
    // composed formats that DXGI names and that a flip can show: R8G8B8A8 and R10G10B10A2. X8R8G8B8 has no DXGI
    // display format and stays out. A8 is COMPOSED and DXGI names it (A8_UNORM), but one byte is not a
    // displayable pixel, so it stays out too. R16G16B16A16_FLOAT is COMPOSED and DXGI names it, but the flip
    // admission refuses it (scanout_admit.h), so it has no source mode (BD-407).
    n = Bc250SourceModeFormats(BC250_SOURCE_PLAN_32, f, BC250_SOURCE_MODE_MAX);
    CHECK(n == 3);
    CHECK(f[0] == FMT_A8R8G8B8);
    CHECK(f[1] == FMT_A8B8G8R8);
    CHECK(f[2] == FMT_A2B10G10R10);
    for (i = 0; i < n && i < BC250_SOURCE_MODE_MAX; ++i)
        for (j = i + 1; j < n && j < BC250_SOURCE_MODE_MAX; ++j) CHECK(f[i] != f[j]);
    for (i = 0; i < n && i < BC250_SOURCE_MODE_MAX; ++i) {
        const AMDGPU_WDDM_SURFACE_FORMAT* row = amdgpu_wddm_surface_format_by_d3dddi((unsigned int)f[i]);
        CHECK(row != 0 && row->dxgi != 0);
        CHECK(row != 0 && (row->policy & (AMDGPU_WDDM_SURFACE_COMPOSED | AMDGPU_WDDM_SURFACE_SCANOUT_PRIMARY)) != 0);
        // Every offered format is a row that SetVidPnSourceAddress admits at 4 bytes a pixel, in each table.
        CHECK(WddmSurfaceFormatBpp(f[i], BC250_SURFACE_SCANOUT) == 4);
    }

    // A short caller buffer: the count is the full count, nothing is written past Max.
    {
        unsigned long two[3] = {0, 0, 0xdeadbeeful};
        CHECK(Bc250SourceModeFormats(BC250_SOURCE_PLAN_32, two, 2) == 3);
        CHECK(two[0] == FMT_A8R8G8B8 && two[1] == FMT_A8B8G8R8 && two[2] == 0xdeadbeeful);
    }

    // The FP16 row stays a composed row of 8 bytes a pixel. It is no scan-out row, so it is no source mode.
    CHECK(WddmSurfaceFormatBpp(FMT_A16B16G16R16F, BC250_SURFACE_COMPOSED) == 8);
    CHECK(WddmSurfaceFormatBpp(FMT_A16B16G16R16F, BC250_SURFACE_SCANOUT) == 0);

    // The 64-bit plan class alone gives no format of 4 bytes: a class is the pixel size of the plan, and RGBA8
    // and RGB10A2 need the 32-bit class. It gives no FP16 mode either while the format clause refuses the row,
    // so the class and the clause are two conditions and neither replaces the other.
    n = Bc250SourceModeFormats(BC250_SOURCE_PLAN_64, f, BC250_SOURCE_MODE_MAX);
    CHECK(n == 1 && f[0] == FMT_A8R8G8B8);
    n = Bc250SourceModeFormats(BC250_SOURCE_PLAN_32 | BC250_SOURCE_PLAN_64, f, BC250_SOURCE_MODE_MAX);
    CHECK(n == 3 && f[0] == FMT_A8R8G8B8 && f[1] == FMT_A8B8G8R8 && f[2] == FMT_A2B10G10R10);
    CHECK(Bc250SourcePlanHas(BC250_SOURCE_PLAN_32, 4) && !Bc250SourcePlanHas(BC250_SOURCE_PLAN_32, 8));
    CHECK(Bc250SourcePlanHas(BC250_SOURCE_PLAN_64, 8) && !Bc250SourcePlanHas(BC250_SOURCE_PLAN_64, 4));
    for (i = 0; i <= 32; ++i) {
        // Only 4 and 8 bytes have a class. 12 and 16 bytes (the 96-bit and 128-bit formats) have none.
        if (i != 4 && i != 8) CHECK(!Bc250SourcePlanHas(BC250_SOURCE_PLAN_32 | BC250_SOURCE_PLAN_64, i));
        CHECK(!Bc250SourcePlanHas(0, i));
    }
    // The pixel size of one class, and the class of that size. A value that is not one class has no size.
    CHECK(Bc250SourcePlanBytes(BC250_SOURCE_PLAN_32) == 4 && Bc250SourcePlanBytes(BC250_SOURCE_PLAN_64) == 8);
    CHECK(Bc250SourcePlanBytes(0) == 0 && Bc250SourcePlanBytes(BC250_SOURCE_PLAN_32 | BC250_SOURCE_PLAN_64) == 0);
    CHECK(Bc250SourcePlanBytes(4) == 0 && Bc250SourcePlanBytes(8) == 0);
    CHECK(Bc250SourcePlanHas(BC250_SOURCE_PLAN_32, Bc250SourcePlanBytes(BC250_SOURCE_PLAN_32)));
    CHECK(Bc250SourcePlanHas(BC250_SOURCE_PLAN_64, Bc250SourcePlanBytes(BC250_SOURCE_PLAN_64)));
    // The plan classes of the source modes of one target of the connector route: those of the plans of the
    // target, on a start that has a class. A start with no class keeps the firmware's format for each target.
    // The class of a start (32-bit) does not give a target a class that its plans do not have, and a target
    // can have the 64-bit class when the start has the 32-bit class alone. A bit that is not a class is not
    // in the answer.
    for (i = 0; i <= 0xff; ++i) {
        const unsigned long both = BC250_SOURCE_PLAN_32 | BC250_SOURCE_PLAN_64;
        CHECK(Bc250SourceTargetClasses(0, i) == 0);
        CHECK(Bc250SourceTargetClasses(BC250_SOURCE_PLAN_32, i) == (i & both));
        CHECK(Bc250SourceTargetClasses(both, i) == (i & both));
    }
    CHECK(Bc250SourceTargetClasses(Bc250SourcePlanClasses(1, 1, 0), BC250_SOURCE_PLAN_32) == BC250_SOURCE_PLAN_32);
    CHECK(Bc250SourceTargetClasses(Bc250SourcePlanClasses(1, 1, 0), 0) == 0);
    CHECK(Bc250SourceTargetClasses(Bc250SourcePlanClasses(1, 1, 1), BC250_SOURCE_PLAN_32) == 0);
    CHECK(Bc250SourceTargetClasses(Bc250SourcePlanClasses(1, 0, 0), BC250_SOURCE_PLAN_32 | BC250_SOURCE_PLAN_64) == 0);
    CHECK(Bc250SourceTargetClasses(Bc250SourcePlanClasses(0, 1, 0), BC250_SOURCE_PLAN_32) == 0);

    // The plan classes of a start follow the plane format rule of the flip (plane_format.h), for each value of
    // its four facts: the firmware's format decoded, the fixed inherited pipe, a runtime mode on screen, and
    // the surface of that mode. The list is asked once and the flips come later, so the invariant is over each
    // steady state of the start (a state with a surface): a format that the list has is a format that the flip
    // programs. The two transitions of a start, the first runtime commit and the restore of the inherited
    // mode, change only the third fact, which the list does not read.
    {
        int decoded, fixed, runtime, composed;
        unsigned open_starts = 0;
        for (composed = 0; composed <= 1; ++composed)
        for (decoded = 0; decoded <= 1; ++decoded)
        for (fixed = 0; fixed <= 1; ++fixed) {
            const unsigned long planned = Bc250SourcePlanClasses(composed, decoded, fixed);
            const int offered = Bc250PlaneFormatsOffered(decoded, fixed);
            n = Bc250SourceModeFormats(planned, f, BC250_SOURCE_MODE_MAX);
            CHECK(planned == (composed && decoded && !fixed ? BC250_SOURCE_PLAN_32 : 0ul));
            CHECK(offered == (decoded && !fixed));
            CHECK(n == (planned ? 3ul : 1ul) && f[0] == FMT_A8R8G8B8);
            for (runtime = 0; runtime <= 1; ++runtime) {
                // The steady states: the inherited mode (no runtime mode; the surface fact is not read), and a
                // runtime mode with its surface.
                const int open = Bc250PlaneFormatsOpen(decoded, fixed, runtime, 1);
                CHECK(open == Bc250PlaneFormatsOpen(decoded, fixed, runtime, runtime ? 1 : 0));
                for (i = 1; i < n && i < BC250_SOURCE_MODE_MAX; ++i) CHECK(open);
                if (offered) CHECK(open);
                // A runtime mode without a surface takes no flip, in each format.
                if (runtime) CHECK(!Bc250PlaneFormatsOpen(decoded, fixed, 1, 0));
            }
            // The rule is exact for the starts that exist: a start that is not offered has a steady state where
            // the flip refuses the format (the inherited mode), so nothing that works is taken from the list.
            if (!offered) CHECK(!Bc250PlaneFormatsOpen(decoded, fixed, 0, 1));
            open_starts += planned ? 1u : 0u;
        }
        CHECK(open_starts == 1);
        // Unit A, and each start of the connector route: the firmware's format decoded, no fixed pipe. The three
        // formats by name, which is the list that Steel Nomad ran with (0.7.201 and later).
        n = Bc250SourceModeFormats(Bc250SourcePlanClasses(1, 1, 0), f, BC250_SOURCE_MODE_MAX);
        CHECK(n == 3 && f[0] == FMT_A8R8G8B8 && f[1] == FMT_A8B8G8R8 && f[2] == FMT_A2B10G10R10);
        // The static route by selection (ConnectorStartInherited sets the fixed pipe), and a start with
        // EnableScanoutPlaneFormats 0 or a firmware format that did not decode.
        n = Bc250SourceModeFormats(Bc250SourcePlanClasses(1, 1, 1), f, BC250_SOURCE_MODE_MAX);
        CHECK(n == 1 && f[0] == FMT_A8R8G8B8);
        n = Bc250SourceModeFormats(Bc250SourcePlanClasses(1, 0, 0), f, BC250_SOURCE_MODE_MAX);
        CHECK(n == 1 && f[0] == FMT_A8R8G8B8);
        CHECK(!Bc250SourceModeAdmitted(Bc250SourcePlanClasses(1, 1, 1), FMT_A8B8G8R8));
        CHECK(!Bc250SourceModeAdmitted(Bc250SourcePlanClasses(1, 0, 0), FMT_A2B10G10R10));
        CHECK(Bc250SourceModeAdmitted(Bc250SourcePlanClasses(1, 1, 0), FMT_A8B8G8R8));
        CHECK(Bc250SourceModeAdmitted(Bc250SourcePlanClasses(1, 1, 0), FMT_A2B10G10R10));
    }

    // What CommitVidPn and IsSupportedVidPn accept follows the offer exactly.
    CHECK(Bc250SourceModeAdmitted(0, FMT_A8R8G8B8));
    CHECK(!Bc250SourceModeAdmitted(0, FMT_A8B8G8R8));
    CHECK(!Bc250SourceModeAdmitted(0, FMT_A2B10G10R10));
    CHECK(!Bc250SourceModeAdmitted(0, FMT_A16B16G16R16F));
    CHECK(Bc250SourceModeAdmitted(BC250_SOURCE_PLAN_32,FMT_A8R8G8B8));
    CHECK(Bc250SourceModeAdmitted(BC250_SOURCE_PLAN_32,FMT_A8B8G8R8));
    CHECK(Bc250SourceModeAdmitted(BC250_SOURCE_PLAN_32,FMT_A2B10G10R10));
    CHECK(!Bc250SourceModeAdmitted(BC250_SOURCE_PLAN_32,FMT_A16B16G16R16F));
    CHECK(!Bc250SourceModeAdmitted(BC250_SOURCE_PLAN_32,FMT_X8R8G8B8));
    CHECK(!Bc250SourceModeAdmitted(BC250_SOURCE_PLAN_32,FMT_X8B8G8R8));
    CHECK(!Bc250SourceModeAdmitted(0, FMT_X8B8G8R8));
    {
        const AMDGPU_WDDM_SURFACE_FORMAT* x8b = amdgpu_wddm_surface_format_by_d3dddi(FMT_X8B8G8R8);
        CHECK(x8b != 0 && x8b->dxgi == 0 && x8b->dxgi_srgb == 0 && x8b->bytes_per_pixel == 4 && x8b->policy == 0);
        CHECK(WddmSurfaceFormatBpp(FMT_X8B8G8R8, BC250_SURFACE_SCANOUT) == 0);
        CHECK(WddmSurfaceFormatBpp(FMT_X8B8G8R8, BC250_SURFACE_COMPOSED) == 4);
        CHECK(WddmSurfaceFormatBpp(FMT_X8B8G8R8, BC250_SURFACE_GDI) == 4);
    }
    CHECK(!Bc250SourceModeAdmitted(BC250_SOURCE_PLAN_32,FMT_A2R10G10B10));
    CHECK(!Bc250SourceModeAdmitted(BC250_SOURCE_PLAN_32,0));
    // The 1-byte composed row (A8, the DirectComposition atlases of 0.7.207) is a shared surface and never a
    // source mode, with the composed table and without it. Its bytes are still 1 at the composed stage.
    CHECK(!Bc250SourceModeAdmitted(0, FMT_A8));
    CHECK(!Bc250SourceModeAdmitted(BC250_SOURCE_PLAN_32,FMT_A8));
    CHECK(WddmSurfaceFormatBpp(FMT_A8, BC250_SURFACE_COMPOSED) == 1);
    CHECK(WddmSurfaceFormatBpp(FMT_A8, BC250_SURFACE_SCANOUT) == 0);
    {
        const AMDGPU_WDDM_SURFACE_FORMAT* row = amdgpu_wddm_surface_format_by_d3dddi(FMT_A8);
        CHECK(row != 0 && row->dxgi != 0 && row->bytes_per_pixel == 1);
        CHECK(row != 0 && amdgpu_wddm_surface_admit(row, AMDGPU_WDDM_SURFACE_COMPOSED) != 0);
    }

    // Stride: the firmware pitch at 4 bytes a pixel, scaled to the row's size. 1920 pixels with the lab's
    // 7680-byte pitch, and a padded pitch of 7936 (1984 pixels).
    CHECK(Bc250SourceModeStride(FMT_A8R8G8B8, 7680) == 7680);
    CHECK(Bc250SourceModeStride(FMT_A8B8G8R8, 7680) == 7680);
    CHECK(Bc250SourceModeStride(FMT_A2B10G10R10, 7680) == 7680);
    CHECK(Bc250SourceModeStride(FMT_A8B8G8R8, 7936) == 7936);
    // A format that the plane cannot show has no stride, so no caller can make a mode of it (BD-407).
    CHECK(Bc250SourceModeStride(FMT_A16B16G16R16F, 7680) == 0);
    CHECK(Bc250SourceModeStride(FMT_A16B16G16R16F, 7936) == 0);
    CHECK(Bc250SourceModeStride(FMT_A8R8G8B8, 0) == 0);
    CHECK(Bc250SourceModeStride(FMT_A8R8G8B8, 7681) == 0);
    CHECK(Bc250SourceModeStride(FMT_A2R10G10B10, 7680) == 0);
    /* A8 is the one row the size bound alone keeps out of the mode list, so it is the one row whose stride could
     * disagree with the offer. It must not: a stride of a format the plane cannot show is a row size a caller
     * would take for a mode. The stride answers for X8R8G8B8 and X8B8G8R8, which are 4-byte rows with no DXGI
     * display format, and that is the offer's own reason for leaving them out, not a size. */
    CHECK(Bc250SourceModeStride(FMT_A8, 7680) == 0);
    CHECK(Bc250SourceModeStride(FMT_A8, 256) == 0);
    for (i = 0; i < 256; ++i) {
        const AMDGPU_WDDM_SURFACE_FORMAT* row = amdgpu_wddm_surface_format_by_d3dddi((unsigned int)i);
        if (Bc250SourceModeStride(i, 7680) != 0) CHECK(row != 0 && row->bytes_per_pixel >= 4);
        if (row != 0 && row->bytes_per_pixel < 4) CHECK(Bc250SourceModeStride(i, 7680) == 0);
        // The stride and the flip admission agree for every number: a stride only for a scan-out row, and a
        // stride for every offered format.
        CHECK((Bc250SourceModeStride(i, 7680) != 0) == (WddmSurfaceFormatBpp(i, BC250_SURFACE_SCANOUT) != 0));
        if (Bc250SourceModeAdmitted(BC250_SOURCE_PLAN_32,i)) CHECK(Bc250SourceModeStride(i, 7680) != 0);
    }
    // The largest pitch of 4-byte pixels keeps its value; the product cannot pass 32 bits at 4 bytes a pixel.
    CHECK(Bc250SourceModeStride(FMT_A8R8G8B8, 0xfffffffcul) == 0xfffffffcul);
    CHECK(Bc250SourceModeStride(FMT_A16B16G16R16F, 0xfffffffcul) == 0);
    CHECK(Bc250SourceModeStride(FMT_A16B16G16R16F, 0x7ffffffcul) == 0);

    // BD-407: the stride of a source mode of the connector route is the pitch of the scan-out primary of the
    // mode. For each 4-byte row it is the value of the rule before the change: the 4-byte pitch of the kernel
    // driver (DcnPrimaryPitch) through Bc250SourceModeStride. The sweep has each width to 16400 pixels and the
    // widths around the largest pitch of 32 bits.
    {
        static const unsigned long four[] = { FMT_A8R8G8B8, FMT_X8R8G8B8, FMT_A8B8G8R8, FMT_A2B10G10R10 };
        static const unsigned long same[] = { 1280, 1920, 2560, 3840 }, other[] = { 800, 1366, 1440, 1680 };
        unsigned long w, differences = 0, pitches = 0;
        for (i = 0; i < 4; ++i) {
            for (w = 0; w <= 16400ul; ++w)
                differences += Bc250SourceModePrimaryStride(four[i], w) != Bc250SourceModeStride(four[i], DcnPrimaryPitch(w));
            for (w = 0x3ffffe00ul; w <= 0x40000200ul; ++w)
                differences += Bc250SourceModePrimaryStride(four[i], w) != Bc250SourceModeStride(four[i], DcnPrimaryPitch(w));
            differences += Bc250SourceModePrimaryStride(four[i], 0xfffffffful) != Bc250SourceModeStride(four[i], DcnPrimaryPitch(0xfffffffful));
        }
        CHECK(differences == 0);
        // The 4-byte pitch of the kernel driver is the contract's pitch at 4 bytes, at each width.
        for (w = 0; w <= 16400ul; ++w) pitches += DcnPrimaryPitch(w) != bc250_scanout_primary_pitch((unsigned int)w, 4);
        for (w = 0x3ffffe00ul; w <= 0x40000200ul; ++w) pitches += DcnPrimaryPitch(w) != bc250_scanout_primary_pitch((unsigned int)w, 4);
        CHECK(pitches == 0);
        CHECK(Bc250SourceModePrimaryStride(FMT_A8R8G8B8, 1920) == 7680);
        CHECK(Bc250SourceModePrimaryStride(FMT_A2B10G10R10, 1366) == 5632);
        CHECK(Bc250SourceModePrimaryStride(FMT_A8R8G8B8, 1) == 256);
        CHECK(Bc250SourceModePrimaryStride(FMT_A8R8G8B8, 0) == 0);
        CHECK(Bc250SourceModePrimaryStride(FMT_A8R8G8B8, 0x3fffffc0ul) == 0xffffff00ul);
        CHECK(Bc250SourceModePrimaryStride(FMT_A8R8G8B8, 0x3fffffc1ul) == 0);
        // The two stride functions give 0 for the same formats, so no caller gets a row size for a mode that
        // the plane cannot show. The FP16 row has no stride on this route either.
        for (i = 0; i < 256; ++i)
            CHECK((Bc250SourceModePrimaryStride(i, 1920) != 0) == (Bc250SourceModeStride(i, 7680) != 0));
        CHECK(Bc250SourceModePrimaryStride(FMT_A16B16G16R16F, 1920) == 0);
        CHECK(Bc250SourceModePrimaryStride(FMT_A8, 1920) == 0);
        // Why the 8-byte stride cannot be the 4-byte pitch times 2: a row is a whole number of 256-byte blocks,
        // which is 64 pixels of 4 bytes and 32 pixels of 8 bytes. The two agree at a width that is a multiple
        // of 64 pixels after rounding to 32, and they differ at four widths of the usual mode lists.
        for (i = 0; i < 4; ++i) {
            CHECK(bc250_scanout_primary_pitch((unsigned int)same[i], 8) == 2ul * DcnPrimaryPitch(same[i]));
            CHECK(bc250_scanout_primary_pitch((unsigned int)other[i], 8) + 256ul == 2ul * DcnPrimaryPitch(other[i]));
        }
        CHECK(bc250_scanout_primary_pitch(1366, 8) == 11008 && 2ul * DcnPrimaryPitch(1366) == 11264);
    }

    printf("display_modes_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
