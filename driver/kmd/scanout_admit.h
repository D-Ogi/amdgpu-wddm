/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#ifndef BC250_SCANOUT_ADMIT_H
#define BC250_SCANOUT_ADMIT_H
#include "dcn_translate.h"
#include "surface_format.h"
#include "plane_format.h"

// M15.14: which allocation SetVidPnSourceAddress may hand to the display pipeline.
//
// Until 0.7.205.1 the answer was a single clause in wddm.c - "not an application allocation" - and it
// was the whole reason an application's own swap-chain buffer could never scan out. The clause was
// right about the risk and wrong about the rule: what must not reach HUBP0 is a surface whose address,
// geometry, pitch, format or segment the driver cannot vouch for, and provenance is only one way of
// not vouching for it. This header is that rule, written out, so that the dangerous edit in the driver
// is one call to a function the host test can drive through every refusal (test/scanout_admit_test.c,
// gate "scanout-admit").
//
// What this is NOT: permission to program the plane. dcn.c's AddressAllowed still holds the address
// itself against the firmware's own plane and the VRAM carve-out, and it is unchanged by this work.
// This decides which allocation is a candidate; that decides which address may be written. Two
// independent refusals in series, on purpose, because the cost of being wrong once is a wrong address
// in HUBP0 on a part with no working GPU reset (facts M53).
//
// Plain integers and no WDK header, like gdi_admission.h, so the host test compiles the production
// rule rather than a copy of it.
//
// A candidate's provenance and intent:
//   UmdAlloc          the object arrived as a BC2A blob (an application allocation), not an LB7A one.
//   ScanoutRequested  its creator asked for scan-out and described the surface: the BC2A
//                     UMD_BLOB_A_SCANOUT flag with its v3 geometry, or an LB7A type-0 surface whose
//                     E26R record carries BC250_SURFACE_RESOURCE_SCANOUT. The kernel driver recorded
//                     the description at CreateAllocation and placed the allocation in the local
//                     segment for it; here it only re-derives whether that description can be scanned
//                     out at all.
// An object that asked for neither (UmdAlloc == 0, ScanoutRequested == 0) is dxgkrnl's own non-shared
// primary, which DWM flips today, or an aperture-resident LB7A surface that never asked for scan-out.
// BD-223: the display core can only read contiguous VRAM allocations (Scannable != 0) resident in
// FlipSegment. Admitting an aperture-resident LB7A surface here caused CheckMultiPlaneOverlaySupport3 to
// return Supported = TRUE and SetVidPnSourceAddressWithMultiPlaneOverlay3 to fail later inside
// DcnTranslateCardAddress with STATUS_ACCESS_DENIED (leaving the flip stuck in FlipWaitToExecute).
// Scannable and FlipSegment residency are therefore enforced unconditionally for every allocation, while
// DWM's own non-shared VRAM primary (Scannable == 1, Segment == FlipSegment) stays admitted without the
// 4 KiB address-alignment clause applied to explicit scan-out requests.
#define BC250_SCANOUT_ADMIT_OK 0
#define BC250_SCANOUT_NO_ALLOCATION 1   // the handle did not resolve to an allocation of this adapter
#define BC250_SCANOUT_NOT_REQUESTED 2   // an application allocation that never asked to be scanned out
#define BC250_SCANOUT_FORMAT 3          // not a SCANOUT_PRIMARY row of the shared format table
#define BC250_SCANOUT_GEOMETRY 4        // not the POST mode's width and height
#define BC250_SCANOUT_PITCH 5           // no row layout, or a pitch the plane cannot express
#define BC250_SCANOUT_SIZE 6            // the rows do not fit in the allocation
#define BC250_SCANOUT_SEGMENT 7         // not resident in the segment whose descriptor says DirectFlip
#define BC250_SCANOUT_ALIGNMENT 8       // the address is not 4 KiB aligned
#define BC250_SCANOUT_GATED 9           // the operator closed the EnableScanoutAdmit gate for this start
#define BC250_SCANOUT_STATUSES 10

// The address granularity the plane's register expresses, and therefore the only base a requesting
// candidate may be flipped from (the ALIGNMENT clause below).
#define BC250_SCANOUT_ADDRESS_ALIGNMENT 4096ul

typedef struct _BC250_SCANOUT_CANDIDATE {
    int UmdAlloc;                       // the object came in as a BC2A blob
    int ScanoutRequested;               // its creator asked for scan-out and described the surface
    int Scannable;                      // create-time placement is display-readable contiguous VRAM
    unsigned long Width, Height, Pitch, Format;  // the description: Format is a D3DDDIFORMAT
    unsigned long long Size;            // the allocation's own byte count
    unsigned long Segment;              // DXGKARG_SETVIDPNSOURCEADDRESS.PrimarySegment
    unsigned long long Address;         // DXGKARG_SETVIDPNSOURCEADDRESS.PrimaryAddress
} BC250_SCANOUT_CANDIDATE;

// *Bytes and *Pitch are written on BC250_SCANOUT_ADMIT_OK only; a refusal leaves both alone, so a
// caller that ignores the status cannot accidentally reprogram the plane with a refused layout.
static __inline int Bc250ScanoutAdmit(const BC250_SCANOUT_CANDIDATE* Candidate,
    unsigned long PostWidth, unsigned long PostHeight, unsigned long FlipSegment,
    unsigned long* Pitch, unsigned long long* Bytes)
{
    unsigned long long bytes;
    unsigned long bpp;
    if (!Candidate || !Pitch || !Bytes) return BC250_SCANOUT_NO_ALLOCATION;
    if (Candidate->UmdAlloc && !Candidate->ScanoutRequested) return BC250_SCANOUT_NOT_REQUESTED;
    // Since 0.7.216.20 the flip programs the plane's pixel format as well as its address and pitch (dcn.c,
    // plane_format.h), so the format clause asks two things: a row the shared table enables for
    // SCANOUT_PRIMARY, and a plane encoding of the same size. The second is the guard against a table that
    // gains a SCANOUT_PRIMARY row before this driver can program it: such a row is refused here, before
    // any register is touched, and scanout_admit_test.c fails the build until both agree. Whether this
    // start may change the plane's format at all (the firmware's registers decoded at start) is dcn.c's
    // question, asked again at the flip; this rule is about the surface only.
    // The clause is Bc250PlaneScanoutBytes (plane_format.h), which the source mode list of display_modes.h
    // calls too: display.c offers no source mode in a format that this line refuses (BD-407).
    bpp = Bc250PlaneScanoutBytes(Candidate->Format);
    if (!bpp) return BC250_SCANOUT_FORMAT;
    // One VidPN source mode exists, the inherited POST one (display.c), so a surface of any other
    // geometry would be scanned out at the wrong stride or past the end of the buffer.
    if (Candidate->Width != PostWidth || Candidate->Height != PostHeight) return BC250_SCANOUT_GEOMETRY;
    // The pitch in the row's own bytes a pixel: a whole number of pixels that holds the row. The plane's
    // pitch field counts pixels of the programmed format (DcnFlipWriteSequence), so nothing here assumes 4.
    if (!DcnLinearSurfaceBytes(Candidate->Width, Candidate->Height, Candidate->Pitch, bpp, &bytes))
        return BC250_SCANOUT_PITCH;
    if (bytes > Candidate->Size) return BC250_SCANOUT_SIZE;
    if (Candidate->ScanoutRequested) {
        // The plane's address field is a 4 KiB page number on this generation; VidMm gives an
        // application allocation page granularity anyway, so a misaligned address means the candidate
        // is not the allocation's base and nothing here describes what the plane would read.
        if (Candidate->Address & (unsigned long long)(BC250_SCANOUT_ADDRESS_ALIGNMENT - 1ul))
            return BC250_SCANOUT_ALIGNMENT;
    }
    // BD-223: scannability and local VRAM residency apply to every allocation unconditionally, not only
    // ScanoutRequested. Segment 1's descriptor is the only one with Flags.DirectFlip (wddm.c); aperture
    // surfaces and non-AccessedPhysically allocations cannot be read by the display core.
    if (!Candidate->Scannable || !FlipSegment || Candidate->Segment != FlipSegment)
        return BC250_SCANOUT_SEGMENT;
    *Pitch = Candidate->Pitch;
    *Bytes = bytes;
    return BC250_SCANOUT_ADMIT_OK;
}

// The base alignment a CreateAllocation must ask VidMm for, as a function of the one intent that needs
// more than the 64 bytes both Microsoft reference drivers ask for. A surface that asked for scan-out is
// refused at flip time unless its address is page aligned (the ALIGNMENT clause above), and VidMm's
// granularity for such an allocation is not promised anywhere we hold: the measured b18r1 arm got 4096
// (ETW ulAlignment of the client's three presented buffers), which is luck and not a contract. Asking
// for it instead is the whole fix, because the refusal it prevents is not a safe no: the OS takes
// SharedPrimaryTransition before this flip and does not seamlessly fall back to composition
// (ref/ddi-display/d3dkmddi.md:12793), so a refused transition flip blanks the output.
//   Nothing else changes: an allocation that never asked for scan-out keeps the 64 bytes exactly, and the
// flip clause is unchanged - this makes the clause satisfiable by construction rather than by luck.
static __inline unsigned long Bc250ScanoutCreateAlignment(int ScanoutRequested)
{
    return ScanoutRequested ? BC250_SCANOUT_ADDRESS_ALIGNMENT : 64ul;
}

// The same rule for the other create path. A BC2A blob (an application allocation) carries the
// granularity its winsys asked for, and the kernel driver honours a power-of-two request from 64 bytes
// to 1 MiB; a request outside that, or none at all, gets 4 KiB. That default is why the measured b18r1
// arm scanned out at all, and it is one UMD change away from 64 bytes, after which the flip clause
// above refuses the surface and the transition flip blanks the output. So a blob that asked for
// scan-out may not be given less than the clause demands, whatever it requested. Nothing else moves:
// a blob that asked for no scan-out keeps the granularity it asked for, up or down.
static __inline unsigned long Bc250ScanoutBlobAlignment(int ScanoutRequested, unsigned long long Requested)
{
    unsigned long align = BC250_SCANOUT_ADDRESS_ALIGNMENT;
    if (Requested >= 64ull && Requested <= 0x100000ull && (Requested & (Requested - 1ull)) == 0ull)
        align = (unsigned long)Requested;
    if (ScanoutRequested && align < Bc250ScanoutCreateAlignment(1)) align = Bc250ScanoutCreateAlignment(1);
    return align;
}

// BC250_SCANOUT_GATED is the one status this header does not decide: wddm.c answers it for a requesting
// candidate before it asks, because the gate is a start-time registry value and not a property of the
// surface. It has a status of its own all the same, so that the counters and the refusal line say "the
// operator turned this off" instead of naming a clause that never ran.
static const char* const g_Bc250ScanoutStatusNames[BC250_SCANOUT_STATUSES] = {
    "ok", "no-allocation", "not-requested", "format", "geometry", "pitch", "size", "segment", "alignment",
    "gated" };

static __inline const char* Bc250ScanoutStatusText(int Status)
{
    return Status >= 0 && Status < BC250_SCANOUT_STATUSES ? g_Bc250ScanoutStatusNames[Status] : "unknown";
}
#endif
