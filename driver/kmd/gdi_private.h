/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#ifndef BC250_GDI_PRIVATE_H
#define BC250_GDI_PRIVATE_H
#include "dcn_translate.h"
#include "surface_format.h"
#include "surface_resource_private.h"
#include "../contract/bc250_nv12_layout.h"

// Windows ABI: 32-bit unsigned long, 64-bit unsigned long long.
#define BC250_WDDM_ALLOCATION_PRIVATE_MAGIC 0x4137424Cul    // "LB7A"
typedef struct _BC250_WDDM_ALLOCATION_PRIVATE {
    unsigned long Magic;
    unsigned long Version;
    unsigned long Width;
    unsigned long Height;
    unsigned long Pitch;
    unsigned long Format;                       // D3DDDIFORMAT
    unsigned long long Size;
} BC250_WDDM_ALLOCATION_PRIVATE;

// LB7A v2 is exactly one linear NV12 allocation. The v1 RGB prefix is unchanged
// in size but Version prevents an older reader from treating Y as a complete
// image. Offsets and pitches come from the image retained by its producer.
typedef struct _BC250_WDDM_NV12_PRIVATE {
    BC250_WDDM_ALLOCATION_PRIVATE Surface;
    unsigned long ChromaPitch, Layout;
    unsigned long long SurfaceOffset, ChromaOffset;
    unsigned long Alignment, Reserved;
} BC250_WDDM_NV12_PRIVATE;
#define BC250_WDDM_NV12_VERSION 2ul
#define BC250_WDDM_NV12_LINEAR 1ul
static __inline int Bc250Nv12PrivateValid(const void* Data, unsigned int Bytes)
{
    const BC250_WDDM_NV12_PRIVATE* n=(const BC250_WDDM_NV12_PRIVATE*)Data;
    BC250_NV12_STORAGE storage;
    if (!n || Bytes!=sizeof(*n) || n->Surface.Magic!=BC250_WDDM_ALLOCATION_PRIVATE_MAGIC ||
        n->Surface.Version!=BC250_WDDM_NV12_VERSION || n->Surface.Format!=BC250_NV12_D3DDDI_FORMAT ||
        n->Layout!=BC250_WDDM_NV12_LINEAR || n->Reserved || !n->Alignment ||
        (n->Alignment&(n->Alignment-1)) || n->Alignment>0x200000ul || n->Surface.Size>~0ull-4095ull) return 0;
    storage.Width=n->Surface.Width; storage.Height=n->Surface.Height;
    storage.PitchBytes=n->Surface.Pitch; storage.ChromaPitchBytes=n->ChromaPitch;
    storage.AllocationBytes=n->Surface.Size; storage.SurfaceOffset=n->SurfaceOffset; storage.ChromaOffset=n->ChromaOffset;
    return Bc250Nv12StorageIntegrity(&storage);
}

// Optional standard-GDI trailer. Keep the 32-byte LB7A v1 prefix unchanged:
// deployed UMD OpenResource accepts >=32 bytes and consumes only that prefix.
#define BC250_GDI_PRIVATE_MAGIC 0x31494447ul // "GDI1"
typedef struct _BC250_GDI_PRIVATE {
    BC250_WDDM_ALLOCATION_PRIVATE Surface;
    unsigned long Magic, Type, Flags, Reserved;
} BC250_GDI_PRIVATE;

#define BC250_GDISURFACE_TEXTURE_CROSSADAPTER 7ul
#define BC250_GDISURFACE_TEXTURE_CPUVISIBLE_CROSSADAPTER 8ul
#define BC250_CROSS_ADAPTER_MAX_EXTENT 16384ul
#define BC250_CROSS_ADAPTER_PITCH_ALIGN 128ul
#define BC250_CROSS_ADAPTER_HEIGHT_ALIGN 4ul
#define BC250_CROSS_ADAPTER_PAGE_SIZE 4096ull

static __inline int WddmGdiCrossAdapterType(unsigned long Type)
{
    return Type == BC250_GDISURFACE_TEXTURE_CROSSADAPTER ||
           Type == BC250_GDISURFACE_TEXTURE_CPUVISIBLE_CROSSADAPTER;
}

// Allocation admission is narrower than layout arithmetic. Types 5 and 6 (existing
// system memory and redirection bitmaps) and reserved types > 8 stay refused.
// Types 7 and 8 (cross-adapter texture / CPU-visible cross-adapter) live in the
// aperture segment with CpuVisible = 1, AccessedPhysically = 0.
typedef struct _BC250_GDI_ALLOCATION_POLICY {
    int CpuVisible, Aperture, Cached, AccessedPhysically;
} BC250_GDI_ALLOCATION_POLICY;
static __inline int WddmGdiAllocationPolicy(unsigned long Type,int SharedCpu,int CachedCpu,
    BC250_GDI_ALLOCATION_POLICY* Policy)
{
    BC250_GDI_ALLOCATION_POLICY result;
    if (!Policy) return 0;
    if (WddmGdiCrossAdapterType(Type)) {
        result.CpuVisible=1;
        result.Aperture=1;
        result.Cached=(Type==BC250_GDISURFACE_TEXTURE_CPUVISIBLE_CROSSADAPTER);
        result.AccessedPhysically=0;
        *Policy=result;
        return 1;
    }
    if (Type>4) return 0;
    result.CpuVisible=!Type || Type==2;
    result.Aperture=Type ? Type==2 : SharedCpu!=0;
    result.Cached=Type ? Type==2 : (CachedCpu && result.Aperture);
    result.AccessedPhysically=!Type && !result.Aperture;
    *Policy=result;
    return 1;
}

// M15.14: the placement of a surface its creator asked to have scanned out. It overrides the three
// policy bits above, and it is a function and not three assignments at the call site because the
// fourth bit has to move with them: AccessedPhysically is derived from Aperture, so a caller that
// clears Aperture and leaves AccessedPhysically alone declares a VRAM surface that VidMm need not
// back contiguously - and the display core reads it by physical address, with no page walk and no
// second chance (wddm.c's Blt path says the same rule the other way round: "endpoints alone do not
// establish contiguity for allocations without AccessedPhysically").
//   Aperture 0           system memory through the GART is not readable by the display core.
//   CpuVisible 0         VidMm refuses a CpuVisible VRAM-only allocation (K84); nothing maps this one.
//   Cached 0             a primary must not have cached CPU backing, and it has none at all here.
//   AccessedPhysically 1 the physical pages are the contract; this is what asks VidMm for them.
static __inline void WddmGdiScanoutPolicy(BC250_GDI_ALLOCATION_POLICY* Policy)
{
    if (!Policy) return;
    Policy->Aperture=0;
    Policy->CpuVisible=0;
    Policy->Cached=0;
    Policy->AccessedPhysically=1;
}

// M15.14 increment 2: whether the display core can read a surface this policy placed. Aperture is
// system memory through the GART, which the display core does not read at all; AccessedPhysically is
// what asks VidMm for the contiguous physical pages the plane is programmed with. The compositor's own
// primaries satisfy this without asking for scan-out - a type-0 LB7A surface with no shared bit is
// already Aperture 0, AccessedPhysically 1 - and a client's shared swap-chain buffer satisfies it only
// once the SCANOUT bit has moved it out of the aperture.
static __inline int WddmGdiScannable(const BC250_GDI_ALLOCATION_POLICY* Policy)
{
    return Policy && !Policy->Aperture && Policy->AccessedPhysically;
}

// The placement of a type-0 surface as a function of its own E26R record, in one derivation: the
// kernel driver's CreateAllocation calls it to place the allocation, and the compositor's user-mode
// driver calls it to decide whether the display core could read that allocation, so an answer given in
// user mode and the placement given in kernel mode cannot disagree. Type 0 only, because
// ApertureOffered never enters a type-0 policy (gdi_admission.h, Bc250Lb7aAdmit) and a standard GDI
// surface is never a scan-out candidate. 0 means the record was refused; the caller must then refuse
// the allocation rather than place it.
//   This is the PLACEMENT, so it is fail-safe in the kernel driver's direction and not in the
// compositor's: a call with no record at all succeeds, with the plain type-0 VRAM placement a standard
// allocation must get, and WddmGdiScannable of that placement is 1. A user-mode caller deciding whether
// the display core can read a surface must therefore use WddmGdiRecordScannable below, which refuses
// every record it could not read, and never this function with WddmGdiScannable on top of it.
static __inline int WddmGdiRecordPolicy(const void* Record, unsigned int Bytes,
                                        BC250_GDI_ALLOCATION_POLICY* Policy)
{
    int shared = 0, cached = 0;
    if (!Bc250SurfaceResourcePolicy(Record, Bytes, &shared, &cached)) return 0;
    if (!WddmGdiAllocationPolicy(0, shared, cached, Policy)) return 0;
    // Explicit v4 private-group promise, never Access=0 or Shared=0 inference.
    // Placement, physical access and scan-out keep the same derivation.
    if (Bc250SurfaceResourceNoCpuAccess(Record,Bytes)) Policy->CpuVisible=0;
    if (Bc250SurfaceResourceScanout(Record, Bytes)) WddmGdiScanoutPolicy(Policy);
    return 1;
}

// The question the compositor's user-mode driver actually has, which is not the one the kernel driver's
// CreateAllocation has. WddmGdiRecordPolicy is deliberately fail-safe for the placement: a call with no
// record, or with a blob that carries no E26R magic, succeeds and places a plain type-0 VRAM surface,
// because that is what a standard allocation is and the kernel driver must create it. Read as "can the
// display core read this surface", though, the same answer is fail-OPEN: it says yes about a surface
// whose record could not be read, and the shell would then agree to a flip of an aperture-resident
// buffer whose address DcnTranslateCardAddress refuses - after the runtime had stopped copying.
//   So a user-mode caller asks one of the two functions below instead. Both require a record the contract
// can actually have produced - E26R, version 3, exactly BC250_SURFACE_RESOURCE_PRIVATE bytes - so an
// unreadable record is FALSE for both, and both end in the same placement arithmetic as the create path.
// They differ in one clause, because the two sides of a DirectFlip pair are not symmetric:
//
//   WddmGdiCreatedScannable   the surface this process created itself, which for the compositor is its own
//                             front buffer. It is not shared, so its type-0 placement is already VRAM with
//                             AccessedPhysically and the display core has been reading it at 60 Hz all
//                             along; it never asks for scan-out, and demanding the SCANOUT bit of it would
//                             make the DirectFlip rule refuse every pair the OS can pass.
//   WddmGdiRecordScannable    a surface opened from another process, which is the application's buffer in
//                             the compositor's device. A shared record is aperture-resident unless its own
//                             SCANOUT bit moved it, so here the bit is the whole question.
static __inline int WddmGdiCreatedScannable(const void* Record, unsigned int Bytes)
{
    const unsigned long* words=(const unsigned long*)Record;
    BC250_GDI_ALLOCATION_POLICY policy;
    if (!Record || Bytes!=sizeof(BC250_SURFACE_RESOURCE_PRIVATE)) return 0;
    if (words[0]!=BC250_SURFACE_RESOURCE_MAGIC ||
        words[1]!=BC250_SURFACE_RESOURCE_TEXTURE_VERSION) return 0;
    if (!WddmGdiRecordPolicy(Record,Bytes,&policy)) return 0;
    return WddmGdiScannable(&policy);
}

// The opened half of the pair: this record asked for scan-out and the placement it earns is one the
// display core can read. See the two-function note above.
static __inline int WddmGdiRecordScannable(const void* Record, unsigned int Bytes)
{
    const unsigned long* words=(const unsigned long*)Record;
    BC250_GDI_ALLOCATION_POLICY policy;
    if (!Record || Bytes!=sizeof(BC250_SURFACE_RESOURCE_PRIVATE)) return 0;
    if (words[0]!=BC250_SURFACE_RESOURCE_MAGIC ||
        words[1]!=BC250_SURFACE_RESOURCE_TEXTURE_VERSION) return 0;
    if (!Bc250SurfaceResourceScanout(Record,Bytes)) return 0;
    if (!WddmGdiRecordPolicy(Record,Bytes,&policy)) return 0;
    return WddmGdiScannable(&policy);
}

// The four placement bits as one word, for a log line that must fit the driver's 160-byte log text:
// bit 0 CpuVisible, bit 1 Aperture, bit 2 Cached, bit 3 AccessedPhysically, bit 4 scannable.
static __inline unsigned long WddmGdiPolicyBits(const BC250_GDI_ALLOCATION_POLICY* Policy)
{
    if (!Policy) return 0ul;
    return (Policy->CpuVisible ? 1ul : 0ul) | (Policy->Aperture ? 2ul : 0ul) |
           (Policy->Cached ? 4ul : 0ul) | (Policy->AccessedPhysically ? 8ul : 0ul) |
           (WddmGdiScannable(Policy) ? 16ul : 0ul);
}

static __inline int WddmGdiPrivate(const void* Data, unsigned int Bytes, unsigned long* Type)
{
    const BC250_GDI_PRIVATE* gdi=(const BC250_GDI_PRIVATE*)Data;
    if (!Type) return 0;
    *Type=0;
    if (!Data) return 0;
    if (Bc250Nv12PrivateValid(Data,Bytes)) return 1;
    if (Bytes==sizeof(BC250_WDDM_ALLOCATION_PRIVATE)) return 1;
    if (Bytes!=sizeof(*gdi) || gdi->Magic!=BC250_GDI_PRIVATE_MAGIC ||
        gdi->Surface.Version!=1 || !gdi->Type || gdi->Type>8 ||
        gdi->Flags || gdi->Reserved) return 0;
    *Type=gdi->Type;
    return 1;
}

/* WDDM 1.3 cross-adapter 2D texture layout: 128-byte pitch alignment, 4-row height alignment, 4 KiB page size. */
static __inline int WddmCrossAdapterTextureLayout(unsigned long Width, unsigned long Height,
    unsigned long Bpp, unsigned long* Pitch, unsigned long long* Size)
{
    unsigned long pitch, alignedH;
    unsigned long long bytes;
    if (!Pitch || !Size) return 0;
    *Pitch = 0; *Size = 0;
    if (!Width || Width > BC250_CROSS_ADAPTER_MAX_EXTENT ||
        !Height || Height > BC250_CROSS_ADAPTER_MAX_EXTENT) return 0;
    if (Bpp != 1 && Bpp != 2 && Bpp != 4 && Bpp != 8) return 0;
    pitch = (Width * Bpp + (BC250_CROSS_ADAPTER_PITCH_ALIGN - 1ul)) & ~(BC250_CROSS_ADAPTER_PITCH_ALIGN - 1ul);
    alignedH = (Height + (BC250_CROSS_ADAPTER_HEIGHT_ALIGN - 1ul)) & ~(BC250_CROSS_ADAPTER_HEIGHT_ALIGN - 1ul);
    bytes = (unsigned long long)pitch * (unsigned long long)alignedH;
    bytes = (bytes + (BC250_CROSS_ADAPTER_PAGE_SIZE - 1ull)) & ~(BC250_CROSS_ADAPTER_PAGE_SIZE - 1ull);
    *Pitch = pitch;
    *Size = bytes;
    return 1;
}

/* Type values are the WDK GDISURFACETYPE ABI (checked by the kernel caller).
 * A tag describes requested policy, never OS provenance or backing identity. */
static __inline int WddmGdiLayout(unsigned long Width,unsigned long Height,
    unsigned long Type,unsigned long Bpp,unsigned long* Pitch,unsigned long long* Size)
{
    if (WddmGdiCrossAdapterType(Type))
        return WddmCrossAdapterTextureLayout(Width, Height, Bpp, Pitch, Size);
    if (Bpp!=1 && Bpp!=4) return 0;
    if (Type==4) return Bpp==1 && DcnStagingLayout(Width,Height,1,Pitch,Size);
    if (Type==2 || Type==3) return DcnStagingLayout(Width,Height,Bpp,Pitch,Size);
    if (Bpp!=4) return 0;
    if (Type==1) return DcnSharedTextureLayout(Width,Height,Pitch,Size);
    return DcnStagingLayout(Width,Height,4,Pitch,Size);
}

static __inline int WddmSurfaceGeometry(const BC250_WDDM_ALLOCATION_PRIVATE* Surface,
    unsigned long Type,unsigned long Bpp)
{
    unsigned long pitch;
    unsigned long long size;
    if (!Surface || Surface->Magic!=BC250_WDDM_ALLOCATION_PRIVATE_MAGIC ||
        Surface->Version!=1 || Type>8 || Surface->Size>~0ull-4095ull) return 0;
    if (!Type) {
        /* Legacy UMD producers may add pitch/row padding. Bound the footprint,
         * but do not require the standard-GDI producer's exact layout. The
         * bytes of a pixel are the format row's: 4, 8 for an FP16 buffer, 1 for
         * an A8 atlas. */
        return DcnLinearSurfaceBytes(Surface->Width,Surface->Height,Surface->Pitch,Bpp,&size) &&
            Surface->Size>=size;
    }
    return WddmGdiLayout(Surface->Width,Surface->Height,Type,Bpp,&pitch,&size) &&
        Surface->Pitch==pitch && Surface->Size==size;
}

/* The one admission of a received LB7A blob: type 0 is a UMD-described
 * (composed) surface, 1..4 a standard GDI one, 7..8 a cross-adapter buffer
 * (Format == 0, Height == 1, Pitch == 0, Size == Width) or 2D texture. */
static __inline int WddmSurfaceAdmitted(const BC250_WDDM_ALLOCATION_PRIVATE* Surface,unsigned long Type)
{
    if (!Surface) return 0;
    if (WddmGdiCrossAdapterType(Type)) {
        if (Surface->Magic != BC250_WDDM_ALLOCATION_PRIVATE_MAGIC ||
            Surface->Version != 1 || Surface->Size > ~0ull - 4095ull) return 0;
        if (Surface->Format == 0) {
            return Surface->Width >= 1ul && Surface->Width <= 0xFFFFFFFFul &&
                   Surface->Height == 1ul && Surface->Pitch == 0ul &&
                   Surface->Size == (unsigned long long)Surface->Width;
        }
        return WddmSurfaceGeometry(Surface, Type,
            WddmSurfaceFormatBpp(Surface->Format, BC250_SURFACE_CROSS_ADAPTER));
    }
    return WddmSurfaceGeometry(Surface,Type,
        WddmSurfaceFormatBpp(Surface->Format,Type ? BC250_SURFACE_GDI : BC250_SURFACE_COMPOSED));
}
#endif
