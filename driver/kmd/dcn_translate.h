/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The VidPn flip's address conversion (ADR 0011 point 3 step 3, facts M85), factored out of dcn.c so it can be
// compiled and tested on the host with no WDK header at all: plain 64-bit integers in, plain integers out.
// dcn.c's DcnFlipSourceAddress is the run-time caller; driver/kmd/test/dcn_translate_test.c is the host one
// (driver/kmd/test/run_dcn_translate.ps1 builds and runs it, then compile-checks this file again with
// driver/kmd/build.ps1's own kernel flags, so a change here cannot pass the host test and fail the real build).
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// CardAddress is what dxgkrnl's DXGKARG_SETVIDPNSOURCEADDRESS.PrimaryAddress carries for this adapter's one
// local memory segment: BaseAddress-relative numbers, i.e. McBase plus an offset into the VRAM carve-out
// (wddm.c's WddmQuerySegment4, Device->VramMcBase) - never the CPU-visible system physical address DCN's
// DCSURF_PRIMARY_SURFACE_ADDRESS wants. *Physical is set to McBase's own carve-out offset added onto VramBase
// (Device->VramPhysical), the same arithmetic facts M85 measured, run from the numbers VramStart identified at
// start (never a literal). Returns 0 (refused, *Physical left 0) when CardAddress falls outside
// [McBase, McBase + VramLength) - outside the one segment this adapter ever declares.
int DcnTranslateCardAddress(unsigned long long CardAddress, unsigned long long McBase, unsigned long long VramBase,
                            unsigned long long VramLength, unsigned long long* Physical);

// The flip target's own rule, mirrored from dcn.c's AddressAllowed in plain integers so both the escape (which
// also allows the firmware's own address, a rule this function does not know about) and the WDDM DDI path share
// one range check: Physical must be 4 KiB aligned, and the whole pitched surface (SurfaceBytes) must fit between
// it and the top of [VramBase, VramBase + VramLength).
int DcnAddressFits(unsigned long long Physical, unsigned long long VramBase, unsigned long long VramLength,
                   unsigned long long SurfaceBytes);

// Linear 32-bit scanout geometry; pitch is in bytes, extent includes row padding.
int DcnSurfaceBytes(unsigned long Width, unsigned long Height, unsigned long Pitch,
                    unsigned long long* Bytes);
// The same for a linear surface of 1-, 2-, 4- or 8-byte pixels (a composed or type-0 cross-adapter surface: an A8
// atlas at 1 byte, R5G6B5 at 2, a swap-chain buffer at 4, FP16 at 8): the pitch is a whole number of pixels and holds
// the row. Since 0.7.216.20 (M15.14) the scan-out admission and the flip use it as well, with the bytes a pixel of the
// plane's format (plane_format.h); DcnSurfaceBytes stays for the firmware's own 4-byte surface.
int DcnLinearSurfaceBytes(unsigned long Width, unsigned long Height, unsigned long Pitch,
                          unsigned long BytesPerPixel, unsigned long long* Bytes);
unsigned long DcnPrimaryPitch(unsigned long Width);

// LB7A shared-texture layout accepted by the DWM UMD's OpenResource checks.
int DcnSharedTextureLayout(unsigned long Width, unsigned long Height,
    unsigned long* Pitch, unsigned long long* Bytes);

// Linear GDI staging; AlignmentShift=2, A8 or 32-bit pixels.
int DcnStagingLayout(unsigned long Width, unsigned long Height,
    unsigned long BytesPerPixel, unsigned long* Pitch, unsigned long long* Bytes);

#ifdef __cplusplus
}
#endif
