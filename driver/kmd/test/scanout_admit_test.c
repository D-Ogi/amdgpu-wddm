/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host test of the production scan-out admission rule: driver/kmd/scanout_admit.h is included, not
// copied, so the function this drives is the one the miniport links. M15.14, gate "scanout-admit".
//
// What it has to prove, in the order the risk runs:
//   1. The surface that reaches HUBP0 is refused unless every clause holds. One wrong address on this
//      part is not recoverable (facts M53), so each clause gets its own refusal and its own case.
//   2. dxgkrnl's own shared primary - the allocation DWM flips today - is admitted by exactly the four
//      checks it was admitted by before this header existed, with no segment, address or pitch
//      granularity requirement added to it. A regression there is a black screen on the lab.
//   3. A refusal never writes *Pitch or *Bytes, so a caller that ignores the status cannot reprogram
//      the plane with a refused layout.
#include <stdio.h>
#include <string.h>
#include "dcn_translate.h"
#include "scanout_admit.h"
#include "display_modes.h"      /* BD-407: the source mode list must follow the format clause */
#include "dcn_plane.h"          /* BD-223: the plane limits that the user-mode MPO caps copy */
#include "../../contract/bc250_scanout_caps.h"   /* M15.14: the caps flag that publishes the new rows */
#include "../../contract/bc250_scanout_primary.h"   /* BD-223: the shells' rule for a primary below the mode */

static unsigned checks, failures;
#define CHECK(x) do { ++checks; if(!(x)){++failures;printf("FAIL line %d: %s\n",__LINE__,#x);} } while(0)

#define POST_WIDTH 1920ul
#define POST_HEIGHT 1200ul
#define POST_PITCH 7680ul                       // DcnPrimaryPitch(1920): 1920 is already a multiple of 64
#define FLIP_SEGMENT 1ul                        // BC250_WDDM_SEGMENT_VRAM, the DirectFlip descriptor's
#define APERTURE_SEGMENT 2ul
#define D3DDDIFMT_A8R8G8B8 21ul
#define D3DDDIFMT_X8R8G8B8 22ul
#define D3DDDIFMT_A8B8G8R8 32ul
#define D3DDDIFMT_A2B10G10R10 31ul
#define D3DDDIFMT_A16B16G16R16F 113ul
#define D3DDDIFMT_A8 28ul

// The scan-out surface an application asks for: POST geometry, BGRA8, a page-aligned VRAM address.
static void Requested(BC250_SCANOUT_CANDIDATE* c)
{
    memset(c, 0, sizeof(*c));
    c->UmdAlloc = 1;
    c->ScanoutRequested = 1;
    c->Scannable = 1;
    c->Width = POST_WIDTH; c->Height = POST_HEIGHT; c->Pitch = POST_PITCH;
    c->Format = D3DDDIFMT_A8R8G8B8;
    c->Size = (unsigned long long)POST_PITCH * POST_HEIGHT;
    c->Segment = FLIP_SEGMENT;
    c->Address = 0x271000000ull;
}

// dxgkrnl's own non-shared VRAM primary: an LB7A allocation that asked for no explicit scan-out,
// placed in display-readable VRAM (Scannable = 1, Segment = FLIP_SEGMENT). Alignment stays unchecked
// for it, while BD-223 enforces Scannable and FLIP_SEGMENT unconditionally for every allocation.
static void Inherited(BC250_SCANOUT_CANDIDATE* c)
{
    Requested(c);
    c->UmdAlloc = 0;
    c->ScanoutRequested = 0;
    c->Scannable = 1;
    c->Segment = FLIP_SEGMENT;
    c->Address = 0x271000123ull;                // not page aligned, still in the scannable flip segment
}

// The shape both shells actually produce: an LB7A type-0 surface whose E26R record carried the
// scan-out bit. UmdAlloc is 0 and ScanoutRequested is 1, and wddm.c takes the geometry from the LB7A
// description rather than from the BC2A scan-out words. The rule must treat it exactly as it treats a
// BC2A request, because it reaches the same plane.
static void Shell(BC250_SCANOUT_CANDIDATE* c)
{
    Requested(c);
    c->UmdAlloc = 0;
}

static int Admit(const BC250_SCANOUT_CANDIDATE* c, unsigned long* pitch, unsigned long long* bytes)
{
    return Bc250ScanoutAdmit(c, POST_WIDTH, POST_HEIGHT, FLIP_SEGMENT, pitch, bytes);
}

int main(void)
{
    BC250_SCANOUT_CANDIDATE c;
    unsigned long pitch;
    unsigned long long bytes;
    unsigned long i;

    // 1. The admitted scan-out surface, and what it publishes.
    Requested(&c); pitch = 0; bytes = 0;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_ADMIT_OK);
    CHECK(pitch == POST_PITCH && bytes == (unsigned long long)POST_PITCH * POST_HEIGHT);

    // 2. No allocation at all, and the arguments a caller must supply.
    pitch = 0xdead; bytes = 0xbeef;
    CHECK(Bc250ScanoutAdmit(NULL, POST_WIDTH, POST_HEIGHT, FLIP_SEGMENT, &pitch, &bytes) ==
          BC250_SCANOUT_NO_ALLOCATION);
    CHECK(pitch == 0xdead && bytes == 0xbeef);
    Requested(&c);
    CHECK(Bc250ScanoutAdmit(&c, POST_WIDTH, POST_HEIGHT, FLIP_SEGMENT, NULL, &bytes) == BC250_SCANOUT_NO_ALLOCATION);
    CHECK(Bc250ScanoutAdmit(&c, POST_WIDTH, POST_HEIGHT, FLIP_SEGMENT, &pitch, NULL) == BC250_SCANOUT_NO_ALLOCATION);

    // 3. The old blanket refusal, narrowed to its honest meaning: an application allocation that never
    //    asked to be scanned out is still refused, whatever else is right about it.
    Requested(&c); c.ScanoutRequested = 0;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_NOT_REQUESTED);

    // 4. Format. Only the table's SCANOUT_PRIMARY rows with a plane encoding of the same size (M15.14,
    //    0.7.216.20: B8G8R8A8, X8, R8G8B8A8, R10G10B10A2). The composed-only rows (A8, the FP16 HDR row) must
    //    never reach the plane, and nor must an unknown number. FP16 is refused at its own 8-byte pitch,
    //    so the refusal is the format clause and not a pitch that happens to be wrong.
    {
        static const unsigned long refused[] = {0ul, D3DDDIFMT_A8, 33ul, 35ul, D3DDDIFMT_A16B16G16R16F,
                                                0xffffffffull & 999ul};
        static const unsigned long admitted[] = {D3DDDIFMT_A8R8G8B8, D3DDDIFMT_X8R8G8B8, D3DDDIFMT_A8B8G8R8,
                                                 D3DDDIFMT_A2B10G10R10};
        for (i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
            const AMDGPU_WDDM_SURFACE_FORMAT* row = amdgpu_wddm_surface_format_by_d3dddi((unsigned int)refused[i]);
            Requested(&c); c.Format = refused[i];
            if (row) { c.Pitch = POST_WIDTH * row->bytes_per_pixel; c.Size = (unsigned long long)c.Pitch * POST_HEIGHT; }
            CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_FORMAT);
        }
        {
            const AMDGPU_WDDM_SURFACE_FORMAT* x8b = amdgpu_wddm_surface_format_by_d3dddi(AMDGPU_WDDM_D3DDDI_X8B8G8R8);
            CHECK(x8b != NULL && x8b->dxgi == 0u && x8b->dxgi_srgb == 0u &&
                  x8b->bytes_per_pixel == 4u && x8b->policy == 0u);
        }
        for (i = 0; i < sizeof(admitted) / sizeof(admitted[0]); i++) {
            Requested(&c); c.Format = admitted[i]; pitch = 0; bytes = 0;
            CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_ADMIT_OK);
            CHECK(pitch == POST_PITCH && bytes == (unsigned long long)POST_PITCH * POST_HEIGHT);
            // Each one at a pitch that is not whole pixels, and one too narrow for the row.
            Requested(&c); c.Format = admitted[i]; c.Pitch = POST_PITCH + 2ul;
            c.Size = (unsigned long long)c.Pitch * POST_HEIGHT;
            CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_PITCH);
            Requested(&c); c.Format = admitted[i]; c.Pitch = POST_PITCH - 4ul;
            CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_PITCH);
        }
    }

    // 4b. The table and the plane encodings agree (M15.14). Every SCANOUT_PRIMARY row has a plane format
    //     whose bytes a pixel are the row's, and every encoding is reached from a SCANOUT_PRIMARY row: a
    //     row added to the table before the driver can program it fails here, not on the lab. The
    //     FIRMWARE_PLANE rows are exactly the ARGB8888 ones, the firmware's own format, and a shell may
    //     offer any other SCANOUT_PRIMARY row only with BC250_SCANOUT_CAPS_PLANE_FORMATS, and the 10-bit row
    //     only with BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT as well (BD-224: dxgkrnl flips a primary at the
    //     committed mode's pixel depth only, so a 10-bit chain under the 8-bit desktop mode stays composed).
    {
        unsigned int count, r;
        unsigned long reached[BC250_PLANE_FORMATS] = {0};
        const unsigned int planes = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_PLANE_FORMATS;
        const unsigned int deep = planes | BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT;
        const AMDGPU_WDDM_SURFACE_FORMAT* rows = amdgpu_wddm_surface_formats(&count);
        for (r = 0; r < count; r++) {
            const unsigned long plane = Bc250PlaneFormatOf(rows[r].d3dddi);
            const int scanout = amdgpu_wddm_surface_admit(&rows[r], AMDGPU_WDDM_SURFACE_SCANOUT_PRIMARY) != 0;
            const int firmware = amdgpu_wddm_surface_admit(&rows[r], AMDGPU_WDDM_SURFACE_FIRMWARE_PLANE) != 0;
            const int tenbit = bc250_scanout_row_is_10bit(&rows[r]);
            if (scanout) {
                CHECK(Bc250PlaneEncoding(plane) != NULL);
                CHECK(Bc250PlaneEncoding(plane) && Bc250PlaneEncoding(plane)->BytesPerPixel == rows[r].bytes_per_pixel);
                CHECK(WddmSurfaceFormatBpp(rows[r].d3dddi, BC250_SURFACE_SCANOUT) == rows[r].bytes_per_pixel);
                if (plane < BC250_PLANE_FORMATS) reached[plane]++;
                CHECK(bc250_scanout_format_admitted(&rows[r], deep));
                CHECK(bc250_scanout_format_admitted(&rows[r], planes) == !tenbit);
                CHECK(bc250_scanout_format_admitted(&rows[r], BC250_SCANOUT_CAPS_DIRECT_FLIP) == firmware);
                CHECK(tenbit == (plane == BC250_PLANE_FORMAT_ABGR2101010));
            } else {
                CHECK(WddmSurfaceFormatBpp(rows[r].d3dddi, BC250_SURFACE_SCANOUT) == 0);
                CHECK(!bc250_scanout_format_admitted(&rows[r], deep));
            }
            CHECK(!firmware || (scanout && plane == BC250_PLANE_FORMAT_ARGB8888));
        }
        for (r = BC250_PLANE_FORMAT_ARGB8888; r < BC250_PLANE_FORMATS; r++) CHECK(reached[r] != 0);
        CHECK(!bc250_scanout_format_admitted(NULL, BC250_SCANOUT_CAPS_PLANE_FORMATS));
        // BD-223 gate 2: the overlay format bit of both shells is the scan-out rule under MPO and DIRECT_FLIP, and
        //     nothing without either of them.
        for (r = 0; r < count; r++) {
            struct bc250_scanout_caps mpo = {BC250_SCANOUT_CAPS_MAGIC, BC250_SCANOUT_CAPS_VERSION,
                                             BC250_SCANOUT_CAPS_BYTES, planes | BC250_SCANOUT_CAPS_MPO, 1920u, 1200u};
            struct bc250_scanout_caps alone = mpo, noflip = mpo, plain = mpo;
            alone.flags = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_MPO;
            noflip.flags = BC250_SCANOUT_CAPS_PLANE_FORMATS | BC250_SCANOUT_CAPS_MPO;
            plain.flags = planes;
            CHECK(bc250_scanout_mpo_format(&mpo, &rows[r]) == bc250_scanout_format_admitted(&rows[r], mpo.flags));
            CHECK(bc250_scanout_mpo_format(&alone, &rows[r]) ==
                  (amdgpu_wddm_surface_admit(&rows[r], AMDGPU_WDDM_SURFACE_FIRMWARE_PLANE) != 0));
            CHECK(!bc250_scanout_mpo_format(&noflip, &rows[r]) && !bc250_scanout_mpo_format(&plain, &rows[r]));
            CHECK(!bc250_scanout_mpo_format(NULL, &rows[r]));
        }
        {
            const struct bc250_scanout_caps mpo = {BC250_SCANOUT_CAPS_MAGIC, BC250_SCANOUT_CAPS_VERSION,
                BC250_SCANOUT_CAPS_BYTES, planes | BC250_SCANOUT_CAPS_MPO, 1920u, 1200u};
            CHECK(!bc250_scanout_mpo_format(&mpo, NULL));
            CHECK(bc250_scanout_mpo_format(&mpo, amdgpu_wddm_surface_format_by_dxgi(87u)));   // B8G8R8A8_UNORM
            CHECK(bc250_scanout_mpo_format(&mpo, amdgpu_wddm_surface_format_by_dxgi(28u)));   // R8G8B8A8_UNORM
            CHECK(!bc250_scanout_mpo_format(&mpo, amdgpu_wddm_surface_format_by_dxgi(24u)));  // R10G10B10A2_UNORM
        }
        // The encodings decode back to themselves, and the names cover every id.
        for (r = 1; r < BC250_PLANE_FORMATS; r++) {
            const BC250_PLANE_ENCODING* e = Bc250PlaneEncoding(r);
            CHECK(e && Bc250PlaneFormatDecode(e->HubpPixelFormat, e->CnvcPixelFormat, e->CrossbarCbB, e->CrossbarCrR) == r);
            CHECK(strcmp(Bc250PlaneFormatText(r), "none") != 0);
        }
        CHECK(Bc250PlaneEncoding(BC250_PLANE_FORMAT_NONE) == NULL && Bc250PlaneEncoding(BC250_PLANE_FORMATS) == NULL);
        CHECK(!strcmp(Bc250PlaneFormatText(BC250_PLANE_FORMATS), "unknown"));
        // AMD's values (hubp1_program_pixel_format, dpp201_cnv_setup): 8 and 10, the ABGR crossbar swap.
        CHECK(Bc250PlaneEncoding(BC250_PLANE_FORMAT_ARGB8888)->CrossbarCrR == 3 &&
              Bc250PlaneEncoding(BC250_PLANE_FORMAT_ARGB8888)->CrossbarCbB == 2);
        CHECK(Bc250PlaneEncoding(BC250_PLANE_FORMAT_ABGR8888)->CrossbarCrR == 2 &&
              Bc250PlaneEncoding(BC250_PLANE_FORMAT_ABGR8888)->HubpPixelFormat == 8);
        CHECK(Bc250PlaneEncoding(BC250_PLANE_FORMAT_ABGR2101010)->HubpPixelFormat == 10 &&
              Bc250PlaneEncoding(BC250_PLANE_FORMAT_ABGR2101010)->CnvcPixelFormat == 10);
        CHECK(Bc250PlaneFormatDecode(24, 25, 3, 2) == BC250_PLANE_FORMAT_NONE);   // FP16: no encoding yet
    }

    // 5. Geometry. One VidPN source mode exists, the POST one, so anything else is refused - including
    //    a 1080p surface, which is what a "fullscreen" game would ask for if the mode list grew.
    Requested(&c); c.Width = 1920ul; c.Height = 1080ul;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_GEOMETRY);
    Requested(&c); c.Width = POST_WIDTH - 1ul;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_GEOMETRY);
    Requested(&c); c.Height = POST_HEIGHT + 1ul;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_GEOMETRY);
    Requested(&c); c.Width = 0; c.Height = 0;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_GEOMETRY);

    // 6. Pitch. No layout at all, a pitch too narrow for the row, and a pitch that is not a whole
    //    number of 4-byte pixels: HUBPREQ0_DCSURF_SURFACE_PITCH holds pitch/4 - 1, so an odd pitch
    //    would be programmed as a different stride than the application drew at. Refused for both
    //    kinds of candidate, because DcnSurfaceBytes is the clause that does it.
    Requested(&c); c.Pitch = 0;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_PITCH);
    Requested(&c); c.Pitch = POST_WIDTH * 4ul - 4ul; c.Size = (unsigned long long)c.Pitch * POST_HEIGHT;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_PITCH);
    Requested(&c); c.Pitch = POST_PITCH + 2ul; c.Size = (unsigned long long)c.Pitch * POST_HEIGHT;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_PITCH);
    // A wider pitch than the rows need is legal and is what gets programmed.
    Requested(&c); c.Pitch = POST_PITCH + 256ul; c.Size = (unsigned long long)c.Pitch * POST_HEIGHT;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_ADMIT_OK);
    CHECK(pitch == POST_PITCH + 256ul && bytes == (unsigned long long)(POST_PITCH + 256ul) * POST_HEIGHT);

    // 7. Size. The rows must fit in the allocation, to the last byte.
    Requested(&c); c.Size -= 1ull;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_SIZE);
    Requested(&c); c.Size = 0;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_SIZE);

    // 8. Address alignment, for a scan-out request only.
    Requested(&c); c.Address = 0x271000001ull;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_ALIGNMENT);
    Requested(&c); c.Address = 0x271000fffull;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_ALIGNMENT);
    Requested(&c); c.Address = 0;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_ADMIT_OK);   // 0 is aligned; dcn.c decides the address

    // 9. Residency and scannability (BD-223). The aperture is not scanned out, and neither is any segment
    //    but the one whose descriptor carries DirectFlip, nor any non-scannable allocation (e.g. an LB7A
    //    aperture surface or GDI texture with AccessedPhysically == 0).
    Requested(&c); c.Segment = APERTURE_SEGMENT;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_SEGMENT);
    Requested(&c); c.Scannable = 0;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_SEGMENT);
    Requested(&c); c.Segment = 0;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_SEGMENT);
    Requested(&c); c.Segment = 3ul;              // the page-table segment
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_SEGMENT);
    Requested(&c);
    CHECK(Bc250ScanoutAdmit(&c, POST_WIDTH, POST_HEIGHT, 0ul, &pitch, &bytes) == BC250_SCANOUT_SEGMENT);

    // 10. A refusal writes neither output. Checked on one clause of each half of the function.
    Requested(&c); c.Format = D3DDDIFMT_A16B16G16R16F; pitch = 0x11111111ul; bytes = 0x2222222222222222ull;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_FORMAT);
    CHECK(pitch == 0x11111111ul && bytes == 0x2222222222222222ull);
    Requested(&c); c.Segment = APERTURE_SEGMENT;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_SEGMENT);
    CHECK(pitch == 0x11111111ul && bytes == 0x2222222222222222ull);

    // 11. DWM's own non-shared VRAM primary (UmdAlloc == 0, ScanoutRequested == 0, Scannable == 1,
    //     Segment == FLIP_SEGMENT): admitted even with an unaligned address, while BD-223 refuses any
    //     non-scannable or non-VRAM LB7A allocation (such as an AppContainer shared surface in aperture).
    Inherited(&c); pitch = 0; bytes = 0;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_ADMIT_OK);
    CHECK(pitch == POST_PITCH && bytes == (unsigned long long)POST_PITCH * POST_HEIGHT);
    Inherited(&c); c.Scannable = 0;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_SEGMENT);
    Inherited(&c); c.Segment = APERTURE_SEGMENT;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_SEGMENT);
    Inherited(&c); c.Scannable = 0; c.Segment = APERTURE_SEGMENT;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_SEGMENT);
    Inherited(&c); c.Segment = 0;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_SEGMENT);
    Inherited(&c); c.Segment = 3ul;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_SEGMENT);
    Inherited(&c); c.Pitch = POST_PITCH + 2ul; c.Size = (unsigned long long)c.Pitch * POST_HEIGHT;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_PITCH);
    // and the four checks it always had still refuse it. From 0.7.216.20 its format clause is the same table
    // rule: an A8B8G8R8 shared primary (an R8G8B8A8 source mode) is a plane format now, FP16 is not.
    Inherited(&c); c.Format = D3DDDIFMT_A8B8G8R8;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_ADMIT_OK);
    Inherited(&c); c.Format = D3DDDIFMT_A16B16G16R16F;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_FORMAT);
    Inherited(&c); c.Height = POST_HEIGHT - 1ul;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_GEOMETRY);
    Inherited(&c); c.Size -= 1ull;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_SIZE);

    // 12. The POST mode is an argument, not a constant: the same candidate is admitted at its own
    //     geometry and refused at another's.
    Requested(&c);
    CHECK(Bc250ScanoutAdmit(&c, 1366ul, 768ul, FLIP_SEGMENT, &pitch, &bytes) == BC250_SCANOUT_GEOMETRY);

    // 12b. The shell's own shape, which is the only one either shell produces today: the request is
    //      what decides, not the provenance, so an LB7A surface that asked for scan-out gets every
    //      clause a BC2A one gets - the alignment and the segment included.
    Shell(&c); pitch = 0; bytes = 0;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_ADMIT_OK);
    CHECK(pitch == POST_PITCH && bytes == (unsigned long long)POST_PITCH * POST_HEIGHT);
    Shell(&c); c.Segment = APERTURE_SEGMENT;     // where an LB7A primary lands unless the bit moved it
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_SEGMENT);
    Shell(&c); c.Address = 0x271000800ull;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_ALIGNMENT);
    Shell(&c); c.Format = D3DDDIFMT_A16B16G16R16F;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_FORMAT);
    Shell(&c); c.Format = D3DDDIFMT_A2B10G10R10;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_ADMIT_OK);
    Shell(&c); c.Height = POST_HEIGHT + 2ul;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_GEOMETRY);
    Shell(&c); c.Size -= 1ull;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_SIZE);
    // BD-223: withdrawing ScanoutRequested still enforces scannability and FLIP_SEGMENT residency; only
    // a scannable VRAM primary (DWM's own) is admitted without the alignment clause, while an aperture-
    // resident LB7A surface is refused with BC250_SCANOUT_SEGMENT.
    Shell(&c); c.ScanoutRequested = 0; c.Scannable = 0; c.Segment = APERTURE_SEGMENT; c.Address = 0x271000800ull;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_SEGMENT);
    Shell(&c); c.ScanoutRequested = 0; c.Scannable = 1; c.Segment = APERTURE_SEGMENT; c.Address = 0x271000800ull;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_SEGMENT);
    Shell(&c); c.ScanoutRequested = 0; c.Scannable = 1; c.Segment = FLIP_SEGMENT; c.Address = 0x271000800ull;
    CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_ADMIT_OK);

    // 13. The status text covers every status and nothing outside the table.
    for (i = 0; i < BC250_SCANOUT_STATUSES; i++) CHECK(Bc250ScanoutStatusText((int)i)[0] != 0);
    CHECK(!strcmp(Bc250ScanoutStatusText(-1), "unknown"));
    CHECK(!strcmp(Bc250ScanoutStatusText(BC250_SCANOUT_STATUSES), "unknown"));
    CHECK(!strcmp(Bc250ScanoutStatusText(BC250_SCANOUT_ADMIT_OK), "ok"));
    CHECK(!strcmp(Bc250ScanoutStatusText(BC250_SCANOUT_SEGMENT), "segment"));

    // 14. The pitch the firmware itself left is the one a POST-geometry surface is expected to carry.
    CHECK(DcnPrimaryPitch(POST_WIDTH) == POST_PITCH);

    // 15. The create-time alignment and the flip-time clause are one number (0.7.209.1). A surface that
    //     asked for scan-out is created on the granularity its own clause demands, so the clause cannot
    //     refuse the transition flip of a correctly described surface - a refusal there blanks the output
    //     instead of falling back to composition. Everything else keeps the 64 bytes it had.
    CHECK(Bc250ScanoutCreateAlignment(1) == BC250_SCANOUT_ADDRESS_ALIGNMENT);
    CHECK(Bc250ScanoutCreateAlignment(1) == 4096ul);
    CHECK(Bc250ScanoutCreateAlignment(0) == 64ul);
    for (i = 0; i < 2; i++) {
        /* Every base the create alignment can produce is a base the clause admits, and the one below it
           is not: the two are the same rule read from both ends. */
        const unsigned long long base = 4ull * 1024ull * 1024ull * 1024ull;
        Shell(&c);
        c.Address = base + (unsigned long long)Bc250ScanoutCreateAlignment(1) * (i + 1u);
        CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_ADMIT_OK);
        Shell(&c);
        c.Address = base + (unsigned long long)Bc250ScanoutCreateAlignment(0) * (i + 1u);
        CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_ALIGNMENT);
    }

    // 16. The BC2A create path (0.7.209.1). An application blob brings its own granularity, and the one
    //     thing it may not bring is less than the flip clause's page once it asked for scan-out.
    CHECK(Bc250ScanoutBlobAlignment(0, 0ull) == 4096ul);            // no request: the old default
    CHECK(Bc250ScanoutBlobAlignment(1, 0ull) == 4096ul);
    CHECK(Bc250ScanoutBlobAlignment(0, 64ull) == 64ul);             // honoured when nothing scans out
    CHECK(Bc250ScanoutBlobAlignment(1, 64ull) == 4096ul);           // the defect: 64 would be refused at flip
    CHECK(Bc250ScanoutBlobAlignment(1, 256ull) == 4096ul);
    CHECK(Bc250ScanoutBlobAlignment(1, 4096ull) == 4096ul);
    CHECK(Bc250ScanoutBlobAlignment(1, 65536ull) == 65536ul);       // a bigger ask is still honoured
    CHECK(Bc250ScanoutBlobAlignment(0, 65536ull) == 65536ul);
    CHECK(Bc250ScanoutBlobAlignment(1, 0x100000ull) == 0x100000ul); // the top of the honoured range
    CHECK(Bc250ScanoutBlobAlignment(0, 0x200000ull) == 4096ul);     // outside it: the default, not the ask
    CHECK(Bc250ScanoutBlobAlignment(0, 96ull) == 4096ul);           // not a power of two: the default
    CHECK(Bc250ScanoutBlobAlignment(0, 32ull) == 4096ul);           // below the range: the default
    CHECK(Bc250ScanoutBlobAlignment(1, 32ull) == 4096ul);
    for (i = 0; i < 2; i++) {
        /* Both create paths are the same number for the same intent, and no blob alignment the rule
           returns for a scan-out surface can land on a base the clause refuses. */
        const unsigned long long base = 4ull * 1024ull * 1024ull * 1024ull;
        const unsigned long long asked[] = { 0ull, 64ull, 96ull, 4096ull, 65536ull, 0x100000ull, 0x200000ull };
        unsigned n;
        CHECK(Bc250ScanoutBlobAlignment(1, (unsigned long long)Bc250ScanoutCreateAlignment(1)) ==
              Bc250ScanoutCreateAlignment(1));
        for (n = 0; n < sizeof(asked) / sizeof(asked[0]); n++) {
            const unsigned long align = Bc250ScanoutBlobAlignment(1, asked[n]);
            CHECK(align >= Bc250ScanoutCreateAlignment(1));
            Shell(&c);
            c.Address = base + (unsigned long long)align * (i + 1u);
            CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_ADMIT_OK);
        }
    }

    // BD-223, docs/design/mpo.md: the user-mode half of the multiplane-overlay contract. With
    // BC250_SCANOUT_CAPS_MPO, a primary that plane 0 can scale to the whole mode is admitted for scan-out
    // although it is not a mode; without the bit, or outside the plane limits, it stays composed. The kernel
    // driver's own flip rule does not change: SetVidPnSourceAddress still refuses that size.
    {
        const unsigned int bgra = AMDGPU_WDDM_DXGI_B8G8R8A8_UNORM;
        struct bc250_scanout_caps mpo = { BC250_SCANOUT_CAPS_MAGIC, BC250_SCANOUT_CAPS_VERSION,
                                          BC250_SCANOUT_CAPS_BYTES, BC250_SCANOUT_CAPS_DIRECT_FLIP |
                                          BC250_SCANOUT_CAPS_MPO, 1920u, 1200u };
        struct bc250_scanout_caps flip = mpo;
        struct bc250_scanout_caps lone = mpo;
        flip.flags = BC250_SCANOUT_CAPS_DIRECT_FLIP;
        lone.flags = BC250_SCANOUT_CAPS_MPO;
        // Compile-time: the bits are new, and the limits are the kernel driver's stage limits (dcn_plane.h,
        // dcn_scale.h), so a change of one without the other fails the build. MAX_SHRINK is 4.0 since stage S2:
        // BC250_PLANE_DOWNSCALE refuses under a quarter, and a source wider than 3840 and than the mode.
        typedef char mpo_bits[(BC250_SCANOUT_CAPS_MPO == 0x8u && BC250_SCANOUT_CAPS_MPO_PLANE1 == 0x10u &&
            !(BC250_SCANOUT_CAPS_MPO & (BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_PLANE_FORMATS |
                                        BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT))) ? 1 : -1];
        typedef char mpo_limits[(BC250_MPO_MAX_STRETCH_MILLI == BC250_PLANE_MAX_UPSCALE_MILLI &&
            BC250_MPO_MIN_DIMENSION == BC250_PLANE_MIN_DIMENSION &&
            BC250_MPO_MAX_SHRINK_MILLI * BC250_PLANE_MAX_DOWNSCALE_MILLI == 1000000u &&
            BC250_MPO_MAX_SHRINK_WIDTH == BC250_PLANE_MAX_DOWNSCALE_SOURCE_WIDTH &&
            BC250_MPO_MAX_DIMENSION == BC250_SCALE_MAX_DIMENSION) ? 1 : -1];
        (void)sizeof(mpo_bits); (void)sizeof(mpo_limits);
        CHECK(bc250_scanout_mpo_geometry(&mpo, 1920u, 1080u));
        CHECK(bc250_scanout_mpo_geometry(&mpo, 1280u, 720u));
        CHECK(bc250_scanout_mpo_geometry(&mpo, 1920u, 1200u));
        CHECK(bc250_scanout_mpo_geometry(&mpo, 120u, 75u));        // exactly 16 times in both directions
        CHECK(!bc250_scanout_mpo_geometry(&mpo, 119u, 75u));       // more than 16 times across
        CHECK(!bc250_scanout_mpo_geometry(&mpo, 120u, 74u));       // more than 16 times down
        CHECK(!bc250_scanout_mpo_geometry(&mpo, 63u, 1200u) && !bc250_scanout_mpo_geometry(&mpo, 1920u, 63u));
        // Larger than the mode (stage S2): down to a quarter in each direction, and a width over the mode's at most
        // 3840 (dpp201 max_downscale_src_width).
        CHECK(bc250_scanout_mpo_geometry(&mpo, 1921u, 1080u) && bc250_scanout_mpo_geometry(&mpo, 1920u, 1201u));
        CHECK(bc250_scanout_mpo_geometry(&mpo, 2560u, 1440u) && bc250_scanout_mpo_geometry(&mpo, 3840u, 2160u));
        CHECK(bc250_scanout_mpo_geometry(&mpo, 3840u, 4800u));     // exactly 4 times down vertically
        CHECK(!bc250_scanout_mpo_geometry(&mpo, 1920u, 4801u));    // more than 4 times down
        CHECK(!bc250_scanout_mpo_geometry(&mpo, 3841u, 1200u));    // wider than 3840 and than the mode
        CHECK(bc250_scanout_mpo_geometry(&mpo, 1280u, 2400u));     // up across, down vertically
        {
            struct bc250_scanout_caps wide = mpo;
            wide.post_width = 7680u; wide.post_height = 4320u;
            CHECK(bc250_scanout_mpo_geometry(&wide, 3840u, 2160u)); // a width up to the mode's needs no 3840 rule
            CHECK(bc250_scanout_mpo_geometry(&wide, 7680u, 4320u));
            wide.post_width = 4096u; wide.post_height = 4096u;
            CHECK(bc250_scanout_mpo_geometry(&wide, 1024u, 16383u) && !bc250_scanout_mpo_geometry(&wide, 1024u, 16384u));
        }
        CHECK(!bc250_scanout_mpo_geometry(&flip, 1920u, 1080u));   // no MPO bit
        CHECK(!bc250_scanout_mpo_geometry(&lone, 1920u, 1080u));   // MPO without DIRECT_FLIP is no trailer
        CHECK(!bc250_scanout_mpo_geometry(NULL, 1920u, 1080u));
        // The plane count of both halves (DXGK_DRIVERCAPS MaxOverlayPlanes and the front's MaxPlanes): 0 without
        // MPO, 1 for plane 0 alone, 2 with the pipe 1 plane. MPO_PLANE1 alone is no multiplane overlay.
        CHECK(bc250_scanout_mpo_planes(0u) == 0u && bc250_scanout_mpo_planes(BC250_SCANOUT_CAPS_DIRECT_FLIP) == 0u);
        CHECK(bc250_scanout_mpo_planes(BC250_SCANOUT_CAPS_MPO_PLANE1 | BC250_SCANOUT_CAPS_DIRECT_FLIP) == 0u);
        CHECK(bc250_scanout_mpo_planes(mpo.flags) == 1u);
        CHECK(bc250_scanout_mpo_planes(mpo.flags | BC250_SCANOUT_CAPS_MPO_PLANE1) == 2u);
        // BD-223 step R3: a displayable surface asks only with DIRECT_FLIP, DISPLAYABLE and MPO together. The other
        // bits do not matter, and a trailer of another magic or version is no trailer.
        {
            unsigned int bits;
            struct bc250_scanout_caps shown = mpo;
            typedef char displayable_bit[(BC250_SCANOUT_CAPS_DISPLAYABLE == 0x20u &&
                BC250_SCANOUT_CAPS_DESKTOP_GPU == 0x40u &&
                !(BC250_SCANOUT_CAPS_DISPLAYABLE & (BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_PLANE_FORMATS |
                    BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT | BC250_SCANOUT_CAPS_MPO | BC250_SCANOUT_CAPS_MPO_PLANE1 |
                    BC250_SCANOUT_CAPS_DESKTOP_GPU)) &&
                !(BC250_SCANOUT_CAPS_DESKTOP_GPU & (BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_PLANE_FORMATS |
                    BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT | BC250_SCANOUT_CAPS_MPO | BC250_SCANOUT_CAPS_MPO_PLANE1 |
                    BC250_SCANOUT_CAPS_DISPLAYABLE)))
                ? 1 : -1];
            (void)sizeof(displayable_bit);
            for (bits = 0u; bits < 0x80u; ++bits) {
                const unsigned int need = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_MPO |
                                          BC250_SCANOUT_CAPS_DISPLAYABLE;
                shown.flags = bits;
                CHECK(bc250_scanout_displayable_open(&shown) == ((bits & need) == need));
                CHECK(bc250_scanout_caps_desktop_gpu(&shown) == ((bits & BC250_SCANOUT_CAPS_DESKTOP_GPU) != 0u));
            }
            shown.flags = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_MPO | BC250_SCANOUT_CAPS_DISPLAYABLE |
                          BC250_SCANOUT_CAPS_DESKTOP_GPU;
            CHECK(bc250_scanout_displayable_open(&shown));
            CHECK(bc250_scanout_caps_desktop_gpu(&shown));
            {
                struct bc250_scanout_caps topo = shown;
                topo.flags = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_MPO | BC250_SCANOUT_CAPS_DISPLAYABLE |
                             bc250_scanout_pack_source_topology(4u, 2u, 0u);
                CHECK(!bc250_scanout_displayable_open(&topo));
                topo.flags = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_MPO | BC250_SCANOUT_CAPS_DISPLAYABLE |
                             bc250_scanout_pack_source_topology(4u, 1u, 1u);
                CHECK(bc250_scanout_displayable_open(&topo));
                topo.flags = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_MPO | BC250_SCANOUT_CAPS_DISPLAYABLE |
                             (1u << BC250_SCANOUT_CAPS_SOURCE_COUNT_SHIFT) |
                             (2u << BC250_SCANOUT_CAPS_SINGLE_ACTIVE_SOURCE_SHIFT);
                CHECK(!bc250_scanout_displayable_open(&topo));
            }
            shown.magic ^= 1u;
            CHECK(!bc250_scanout_displayable_open(&shown) && !bc250_scanout_caps_desktop_gpu(&shown));
            shown.magic ^= 1u; shown.version += 1u;
            CHECK(!bc250_scanout_displayable_open(&shown) && !bc250_scanout_caps_desktop_gpu(&shown));
            shown.version = BC250_SCANOUT_CAPS_VERSION; shown.size -= 1u;
            CHECK(!bc250_scanout_caps_desktop_gpu(&shown));
            shown.size = BC250_SCANOUT_CAPS_BYTES;
            CHECK(!bc250_scanout_displayable_open(NULL) && !bc250_scanout_caps_desktop_gpu(NULL));
            // BD-223: shared AppContainer fallback helpers.
            {
                struct bc250_scanout_caps oldKmd = shown;
                oldKmd.flags &= ~BC250_SCANOUT_CAPS_DESKTOP_GPU;
                // Readable session record always wins over KMD DESKTOP_GPU bit.
                CHECK(bc250_scanout_desktop_gpu_effective(1, 1, &oldKmd) == 1);
                CHECK(bc250_scanout_desktop_gpu_effective(1, 0, &shown) == 0);
                // Unreadable session record falls back to KMD DESKTOP_GPU bit (0 on older KMDs).
                CHECK(bc250_scanout_desktop_gpu_effective(0, 0, &shown) == 1);
                CHECK(bc250_scanout_desktop_gpu_effective(0, 0, &oldKmd) == 0);
                CHECK(bc250_scanout_desktop_gpu_effective(0, 0, NULL) == 0);
                // Access-denied DwmForceCpu clears only when KMD proves DESKTOP_GPU; explicit DwmForceCpu stays.
                CHECK(bc250_scanout_force_cpu_effective(1ul, 1, &shown) == 0ul);
                CHECK(bc250_scanout_force_cpu_effective(1ul, 1, &oldKmd) == 1ul);
                CHECK(bc250_scanout_force_cpu_effective(1ul, 0, &shown) == 1ul);
                CHECK(bc250_scanout_force_cpu_effective(0ul, 0, &oldKmd) == 0ul);
            }
        }
        // The shells' rule: the new geometry turns the geometry clause only, and every other clause stays.
        CHECK(bc250_scanout_primary_rule(&mpo, 0, 1, bgra, 1920u, 1080u, 7680u, 0) ==
              BC250_SCANOUT_PRIMARY_ADMITTED);
        CHECK(bc250_scanout_primary_rule(&mpo, 0, 1, bgra, 1280u, 720u, 5120u, 0) ==
              BC250_SCANOUT_PRIMARY_ADMITTED);
        CHECK(bc250_scanout_primary_rule(&mpo, 0, 1, bgra, 2560u, 1440u, 10240u, 0) ==
              BC250_SCANOUT_PRIMARY_ADMITTED);
        CHECK(bc250_scanout_primary_rule(&flip, 0, 1, bgra, 1920u, 1080u, 7680u, 0) ==
              BC250_SCANOUT_PRIMARY_SOURCE_GEOMETRY);
        CHECK(bc250_scanout_primary_rule(&mpo, 0, 1, bgra, 119u, 75u, 512u, 0) ==
              BC250_SCANOUT_PRIMARY_SOURCE_GEOMETRY);
        CHECK(bc250_scanout_primary_rule(&mpo, 0, 1, bgra, 1280u, 720u, 5376u, 0) == BC250_SCANOUT_PRIMARY_PITCH);
        CHECK(bc250_scanout_primary_rule(&mpo, 0, 1, AMDGPU_WDDM_DXGI_R16G16B16A16_FLOAT, 1280u, 720u, 10240u, 0) ==
              BC250_SCANOUT_PRIMARY_FORMAT);
        CHECK(bc250_scanout_primary_rule(&mpo, 1, 1, bgra, 1280u, 720u, 5120u, 0) ==
              BC250_SCANOUT_PRIMARY_FORCE_CPU);
        CHECK(bc250_scanout_primary_rule(&mpo, 0, 0, bgra, 1280u, 720u, 5120u, 0) ==
              BC250_SCANOUT_PRIMARY_DESKTOP_ROUTE);
        CHECK(bc250_scanout_primary_rule(&lone, 0, 1, bgra, 1280u, 720u, 5120u, 0) ==
              BC250_SCANOUT_PRIMARY_CAPS_CLOSED);
        // The kernel driver's flip rule is unchanged: a requesting 1920x1080 surface on the 1920x1200 mode is
        // refused by SetVidPnSourceAddress, so the scaled shape reaches the plane only through the MPO flip.
        Requested(&c);
        c.Height = 1080ul;
        c.Size = (unsigned long long)POST_PITCH * 1080ull;
        CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_GEOMETRY);
        CHECK(Bc250ScanoutAdmit(&c, c.Width, c.Height, FLIP_SEGMENT, &pitch, &bytes) == BC250_SCANOUT_ADMIT_OK);
    }

    // BD-407: the source mode list follows the format clause. A committed source mode gives its format to
    // dxgkrnl's shared primary and to the primary of a full-screen swap chain, and the first flip of that
    // primary comes here. So each format that display.c offers (display_modes.h), as the primary that asks for
    // nothing at the mode's own stride, must pass. A list with A16B16G16R16F gave a full-screen swap chain of
    // that format a mode and then a refused flip (HLK FSPresentMS, four cases).
    {
        // Each set of plan classes that a start can have (display_modes.h), and the two that no start has yet.
        unsigned long planned;
        for (planned = 0; planned <= (BC250_SOURCE_PLAN_32 | BC250_SOURCE_PLAN_64); planned++) {
            unsigned long formats[BC250_SOURCE_MODE_MAX];
            const unsigned long count = Bc250SourceModeFormats(planned, formats, BC250_SOURCE_MODE_MAX);
            CHECK(count >= 1 && count <= BC250_SOURCE_MODE_MAX);
            for (i = 0; i < count && i < BC250_SOURCE_MODE_MAX; i++) {
                Inherited(&c);
                c.Format = formats[i];
                c.Pitch = Bc250SourceModeStride(formats[i], POST_PITCH);
                c.Size = (unsigned long long)c.Pitch * POST_HEIGHT;
                CHECK(c.Pitch != 0);
                pitch = 0; bytes = 0;
                CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_ADMIT_OK);
                CHECK(pitch == c.Pitch && bytes == c.Size);
            }
        }
        // The same for every format number, in both directions the list can go wrong: no source mode in a format
        // that the clause refuses, and the commit check (Bc250SourceModeAdmitted) gives the answer of the list.
        for (i = 0; i < 256; i++) {
            const AMDGPU_WDDM_SURFACE_FORMAT* row = amdgpu_wddm_surface_format_by_d3dddi((unsigned int)i);
            Inherited(&c);
            c.Format = i;
            if (row) { c.Pitch = POST_WIDTH * row->bytes_per_pixel; c.Size = (unsigned long long)c.Pitch * POST_HEIGHT; }
            for (planned = 0; planned <= (BC250_SOURCE_PLAN_32 | BC250_SOURCE_PLAN_64); planned++) {
                if (Bc250SourceModeAdmitted(planned, i)) CHECK(Admit(&c, &pitch, &bytes) == BC250_SCANOUT_ADMIT_OK);
                if (Admit(&c, &pitch, &bytes) == BC250_SCANOUT_FORMAT) CHECK(!Bc250SourceModeAdmitted(planned, i));
            }
            if (Admit(&c, &pitch, &bytes) == BC250_SCANOUT_FORMAT) CHECK(Bc250SourceModeStride(i, POST_PITCH) == 0);
            // The clause is one function for both sides (plane_format.h): it answers as the admission does.
            CHECK((Bc250PlaneScanoutBytes(i) != 0) == (Admit(&c, &pitch, &bytes) != BC250_SCANOUT_FORMAT));
            if (row && Bc250PlaneScanoutBytes(i)) CHECK(Bc250PlaneScanoutBytes(i) == row->bytes_per_pixel);
        }
    }

    printf("scanout admission: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
