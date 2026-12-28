/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/contract/bc250_shared_resource.h - the one writer and the one reader of a shared resource in the
 * ENGINE LAYOUT form (BD-373 step 3).
 *
 * A shared resource has one of two wire forms:
 *
 *   LINEAR SURFACE  a single-mip, single-layer 2D texture of a composed format, or NV12. LB7A per
 *                   allocation, E26R v3 per resource (bc250_shared_surface.h). DWM, the compositor's UMD,
 *                   the D3D12 shell and the display path of the kernel driver read it. Unchanged.
 *   ENGINE LAYOUT   every other resource that D3D11 lets an application share: buffers, mip chains,
 *                   arrays, formats with no composed row. The memory holds the Vulkan engine's own layout of
 *                   the resource, so only an engine that makes the same layout can read it. On the wire:
 *                     per allocation  BC2A, struct bc250_umd_alloc_private of bc250_umd_submit.h, version 2,
 *                                     VRAM heap, NO_CPU_ACCESS, the BC250_UMD_A_SHARED flag, written by
 *                                     Bc250SharedResourceAllocInit of
 *                                     bc250_shared_resource_alloc.h and by nothing else.
 *                     per resource    BC250_SHARED_RESOURCE, "S26R", version 2, exactly 240 bytes. A reader
 *                                     of version 2 also reads version 1, which has 0 in place of CreatorApi.
 *
 * The kernel driver needs no change for the second form: it admits a BC2A allocation on CreateAllocation and on
 * OpenAllocation, and it reads a resource record without the E26R magic as UMD-private data (no policy, no
 * refusal). It takes placement and the CPU view from the BC2A blob. driver/contract/test/shared-resource-test.cpp
 * holds these statements to the kernel driver's own readers.
 *
 * Versions 1 and 2 use LINEAR textures. The record carries the whole VkImageCreateInfo that the creator's engine gave
 * and a hash of the layout of every subresource. The opener makes its own record from its own engine for the same
 * description and compares the two with Bc250SharedResourceMatchWhy, the one match rule of both shells. The rule
 * compares the layout, not the engine: two engines (DXVK for D3D11, vkd3d-proton for D3D12) give different usage,
 * flags and view formats for one description, and these do not change a LINEAR layout. A LINEAR image has no
 * metadata, so an opener that creates an image of the same layout on the same memory reads the same texels. Version 3 is an
 * opt-in reader for a GPU-only, single-level, single-layer composed window image. The layout build ID
 * names a shared source and settings manifest, including the no-metadata external image policy. Its
 * issuer must first establish the same tiling for both architectures on this adapter. An artifact file
 * hash or the driver UUID alone cannot do this. Require a compatible reader before creating the image.
 * No writer selects this version yet. Do not query linear subresource pitches for OPTIMAL.
 *
 * The rules of which descriptions may have this form follow D3D11 shared resources (direct3d-11-1-features.md,
 * "Extended support for shared Texture2D resources", plus WDDM 2.0 map-on-default textures): DEFAULT usage,
 * valid READ/WRITE CPU access on Texture2D only (none on buffers or heaps), no multisampling, no depth
 * stencil, no cube, no RESOURCE_CLAMP. Bc250SharedResourceDescWhy is that rule; the shells refuse what it refuses.
 *
 * Plain integers and no API headers. The D3D11 and Vulkan numbers below are the wire's; a consumer with the SDK and
 * Vulkan headers static_asserts them. The BC2A writer is in bc250_shared_resource_alloc.h, which needs the amdgpu
 * uapi headers of bc250_umd_submit.h; only the code that allocates or opens the allocation includes it.
 */
#ifndef BC250_SHARED_RESOURCE_H
#define BC250_SHARED_RESOURCE_H

#if defined(__cplusplus)
extern "C" {
#endif

#define BC250_SHARED_RESOURCE_MAGIC    0x52363253u /* "S26R" little endian */
/* Version 2: version 1's bytes with CreatorApi in place of Reserved0, and the match rule
 * Bc250SharedResourceMatchWhy. Default writers and readers stay on versions 1 and 2. */
#define BC250_SHARED_RESOURCE_VERSION    2u
#define BC250_SHARED_RESOURCE_OPTIMAL    3u
#define BC250_SHARED_RESOURCE_VERSION_1  1u
#define BC250_SHARED_RESOURCE_BYTES      240u

/* CreatorApi: the shell that wrote the record. For diagnostics only; the match rule does not compare it. */
#define BC250_SR_CREATOR_NONE   0u /* version 1 */
#define BC250_SR_CREATOR_D3D11  1u
#define BC250_SR_CREATOR_D3D12  2u

#define BC250_SHARED_RESOURCE_BUFFER     1u
#define BC250_SHARED_RESOURCE_TEXTURE2D  2u
#define BC250_SHARED_RESOURCE_HEAP       3u

/* D3D12 shared-heap category bits carried in MiscFlags when Dimension == BC250_SHARED_RESOURCE_HEAP
 * (same bit positions as D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES, _BUFFERS and _RT_DS_TEXTURES). */
#define BC250_SR_HEAP_NON_RT_DS_TEXTURES 0x2u
#define BC250_SR_HEAP_BUFFERS            0x4u
#define BC250_SR_HEAP_RT_DS_TEXTURES     0x20u
#define BC250_SR_HEAP_CATEGORY_MASK      (BC250_SR_HEAP_NON_RT_DS_TEXTURES | BC250_SR_HEAP_BUFFERS | \
                                          BC250_SR_HEAP_RT_DS_TEXTURES)

/* The view formats of a mutable image, as the engine lists them. DXVK lists the formats of one family. */
#define BC250_SHARED_RESOURCE_VIEW_FORMATS 12u

/* The largest memory alignment of this form. The shell maps the allocation at an address that VidMm selects, and
 * VidMm gives 64 KiB alignment (driver/umd/d3d12/paging.h, kMapGranularity). A larger alignment needs a reserved
 * address range; this form refuses it. LINEAR images and buffers ask for much less. */
#define BC250_SHARED_RESOURCE_MAX_ALIGNMENT 65536ull
#define BC250_SHARED_RESOURCE_PAGE          4096ull
/* The largest memory size; the rounding to the alignment stays inside 64 bits. */
#define BC250_SR_MEMORY_MAX                 0xFFFFFFFFFFFF0000ull

/* D3D11 wire numbers (d3d11.h). */
#define BC250_SR_USAGE_DEFAULT            0u
#define BC250_SR_CPU_ACCESS_WRITE         0x10000u
#define BC250_SR_CPU_ACCESS_READ          0x20000u
#define BC250_SR_CPU_ACCESS_MASK          (BC250_SR_CPU_ACCESS_WRITE | BC250_SR_CPU_ACCESS_READ)
#define BC250_SR_BIND_VERTEX_BUFFER       0x1u
#define BC250_SR_BIND_INDEX_BUFFER        0x2u
#define BC250_SR_BIND_CONSTANT_BUFFER     0x4u
#define BC250_SR_BIND_SHADER_RESOURCE     0x8u
#define BC250_SR_BIND_STREAM_OUTPUT       0x10u
#define BC250_SR_BIND_RENDER_TARGET       0x20u
#define BC250_SR_BIND_DEPTH_STENCIL       0x40u
#define BC250_SR_BIND_UNORDERED_ACCESS    0x80u
#define BC250_SR_BIND_DECODER             0x200u
#define BC250_SR_BIND_VIDEO_ENCODER       0x400u
#define BC250_SR_MISC_GENERATE_MIPS       0x1u
#define BC250_SR_MISC_DRAWINDIRECT_ARGS   0x10u
#define BC250_SR_MISC_BUFFER_ALLOW_RAW    0x20u
#define BC250_SR_MISC_BUFFER_STRUCTURED   0x40u
#define BC250_SR_BUFFER_BIND_MASK  (BC250_SR_BIND_VERTEX_BUFFER | BC250_SR_BIND_INDEX_BUFFER | \
                                    BC250_SR_BIND_CONSTANT_BUFFER | BC250_SR_BIND_SHADER_RESOURCE | \
                                    BC250_SR_BIND_STREAM_OUTPUT | BC250_SR_BIND_RENDER_TARGET | \
                                    BC250_SR_BIND_UNORDERED_ACCESS)
#define BC250_SR_BUFFER_MISC_MASK  (BC250_SR_MISC_DRAWINDIRECT_ARGS | BC250_SR_MISC_BUFFER_ALLOW_RAW | \
                                    BC250_SR_MISC_BUFFER_STRUCTURED)
#define BC250_SR_TEXTURE_BIND_MASK (BC250_SR_BIND_SHADER_RESOURCE | BC250_SR_BIND_RENDER_TARGET | \
                                    BC250_SR_BIND_UNORDERED_ACCESS | BC250_SR_BIND_DECODER | \
                                    BC250_SR_BIND_VIDEO_ENCODER)
#define BC250_SR_TEXTURE_MISC_MASK BC250_SR_MISC_GENERATE_MIPS
#define BC250_SR_MAX_EDGE          16384u
#define BC250_SR_MAX_MIPS          15u
#define BC250_SR_MAX_LAYERS        2048u
#define BC250_SR_MAX_STRIDE        2048u

/* Vulkan wire numbers (vulkan_core.h). */
#define BC250_SR_VK_IMAGE_TYPE_2D        1u
#define BC250_SR_VK_TILING_OPTIMAL       0u
#define BC250_SR_VK_TILING_LINEAR        1u
#define BC250_SR_VK_SAMPLE_COUNT_1       1u
#define BC250_SR_VK_SHARING_EXCLUSIVE    0u
#define BC250_SR_VK_LAYOUT_UNDEFINED     0u

/* Why a record or an allocation blob was refused. "record" is the OK value, as in bc250_shared_surface.h. Every
 * string is a literal of this header; the shells print it in their refusal line, so a name is part of the contract
 * and is not renamed silently. */
#define BC250_SR_WHY_OK                 "record"
#define BC250_SR_WHY_ARGUMENTS          "record arguments"
#define BC250_SR_WHY_LENGTH             "record length"
#define BC250_SR_WHY_MAGIC              "record magic"
#define BC250_SR_WHY_VERSION            "record version"
#define BC250_SR_WHY_DIMENSION          "record dimension"
#define BC250_SR_WHY_USAGE              "record usage"
#define BC250_SR_WHY_SAMPLES            "record samples"
#define BC250_SR_WHY_EXTENT             "record extent"
#define BC250_SR_WHY_SUBRESOURCES       "record subresources"
#define BC250_SR_WHY_FORMAT             "record format"
#define BC250_SR_WHY_BIND               "record bind flags"
#define BC250_SR_WHY_MISC               "record misc flags"
#define BC250_SR_WHY_STRIDE             "record stride"
#define BC250_SR_WHY_CREATE_INFO        "record create info"
#define BC250_SR_WHY_VIEW_FORMATS       "record view formats"
#define BC250_SR_WHY_MEMORY             "record memory"
#define BC250_SR_WHY_RESERVED           "record reserved"
#define BC250_SR_WHY_CREATOR            "record creator"
#define BC250_SR_WHY_VK_FORMAT          "record vulkan format"
#define BC250_SR_WHY_DESCRIPTION        "record description"
#define BC250_SR_WHY_LAYOUT             "record layout"
#define BC250_SR_WHY_BUILD              "record layout build"
#define BC250_SR_WHY_IDENTITY           "record identity"
#define BC250_SR_WHY_ALLOCATION_LENGTH  "allocation length"
#define BC250_SR_WHY_ALLOCATION_RECORD  "allocation record"

/* One shared resource of the ENGINE LAYOUT form, as it is on the wire: little endian, no padding. */
typedef struct _BC250_SHARED_RESOURCE {
    unsigned int Magic;               /* BC250_SHARED_RESOURCE_MAGIC */
    unsigned int Version;             /* BC250_SHARED_RESOURCE_VERSION */
    unsigned int Bytes;               /* BC250_SHARED_RESOURCE_BYTES */
    unsigned int Dimension;           /* BC250_SHARED_RESOURCE_BUFFER, _TEXTURE2D or _HEAP */

    /* The D3D11 description (D3D11_BUFFER_DESC or D3D11_TEXTURE2D_DESC1 without the layout), without the
     * sharing flags. A buffer has its ByteWidth in Width, 1 in Height, MipLevels and ArraySize, 0 in Format. */
    unsigned int Width, Height, MipLevels, ArraySize;
    unsigned int Format, SampleCount, SampleQuality, Usage;
    unsigned int BindFlags, CpuAccessFlags, MiscFlags, StructureByteStride;

    /* The engine's create info: VkImageCreateInfo for a texture (and the formats of its
     * VkImageFormatListCreateInfo), VkBufferCreateInfo for a buffer (flags, usage, sharing mode and
     * BufferSize; the image fields are 0). */
    unsigned int CreateFlags, CreateUsage, SharingMode, ImageType;
    unsigned int VkFormat, ExtentWidth, ExtentHeight, ExtentDepth;
    unsigned int VkMipLevels, VkArrayLayers, VkSamples, Tiling;
    unsigned int InitialLayout, ViewFormatCount;
    unsigned int ViewFormats[BC250_SHARED_RESOURCE_VIEW_FORMATS];
    unsigned long long BufferSize;

    /* VkMemoryRequirements of the creator's image or buffer. CreatorApi is BC250_SR_CREATOR_* (version 2) or 0
     * (version 1, where the field was Reserved0). */
    unsigned long long MemorySize, MemoryAlignment;
    unsigned int MemoryTypeBits, CreatorApi;

    /* FNV-1a 64 of four fields of the VkSubresourceLayout of every subresource (not size): start at
     * BC250_SR_FNV_BASIS, then Bc250SharedResourceLayoutAdd for each subresource, layer-major then mip (for each
     * layer, every mip from 0).
     * 0 for a buffer or heap. For version 3 use the nonzero result of Bc250SharedOptimalLayoutHash. */
    unsigned long long LayoutHash;

    /* VkPhysicalDeviceIDProperties of the creator's device. DeviceUuid is the same-adapter check of the match rule.
     * In versions 1 and 2 DriverUuid is for diagnostics only: RADV gives one constant driverUUID for every build, so it does not
     * identify a build. LayoutHash, VkFormat and the memory fit are the proof that two builds are compatible.
     * Version 3 uses those 16 diagnostic bytes for the nonzero layout build ID instead. */
    unsigned char DriverUuid[16], DeviceUuid[16];
} BC250_SHARED_RESOURCE;

#if defined(__cplusplus)
static_assert(sizeof(BC250_SHARED_RESOURCE) == BC250_SHARED_RESOURCE_BYTES, "S26R is 240 bytes");
#else
typedef char Bc250SharedResourceSizeCheck[(sizeof(BC250_SHARED_RESOURCE) == BC250_SHARED_RESOURCE_BYTES) ? 1 : -1];
#endif

#define BC250_SR_FNV_BASIS 1469598103934665603ull
#define BC250_SR_FNV_PRIME 1099511628211ull

/* Adds the eight bytes of Value, low byte first, to Hash (FNV-1a 64). */
static __inline unsigned long long Bc250SharedResourceHash(unsigned long long Hash, unsigned long long Value)
{
    unsigned int i;
    for (i = 0; i < 8; ++i)
        Hash = (Hash ^ ((Value >> (i * 8)) & 0xFFull)) * BC250_SR_FNV_PRIME;
    return Hash;
}

/* Local input only. Read the actual image report on each side before binding memory.
 * Check its revision and size, a 2D image with one level and slice, and a 1 x 1
 * element of four bytes. Pitch and dimensions are in elements. Sizes and offsets
 * are in bytes. Alignment comes from VkMemoryRequirements for this image. */
typedef struct BC250_SR_OPTIMAL_LAYOUT {
    unsigned int Pitch, Height, Depth;
    unsigned int SwizzleMode, EquationIndex, BlockWidth, BlockHeight, BlockSlices;
    unsigned long long SurfaceSize, SliceSize, SurfaceOffset, LevelOffset, MacroBlockOffset;
    unsigned int FirstMipInTail, MipTailOffset, MipTailX, MipTailY, MipTailZ;
    unsigned long long Alignment;
    unsigned int TileSwizzle, Metadata;
} BC250_SR_OPTIMAL_LAYOUT;

/* Hash each value as eight little-endian bytes. Never hash structure padding.
 * Zero means no usable layout. Reject XOR and metadata even if both sides agree. */
static __inline unsigned long long Bc250SharedOptimalLayoutHash(const BC250_SR_OPTIMAL_LAYOUT *L)
{
    unsigned long long hash = BC250_SR_FNV_BASIS;
    if (!L || L->TileSwizzle || L->Metadata || !L->SwizzleMode || L->EquationIndex == 0xffffffffu ||
        !L->BlockWidth || !L->BlockHeight || !L->BlockSlices || !L->Pitch || !L->Height || L->Depth != 1 ||
        !L->SurfaceSize || !L->SliceSize || !L->Alignment || (L->Alignment & (L->Alignment - 1)) ||
        L->FirstMipInTail > 1) return 0;
    hash = Bc250SharedResourceHash(hash, L->Pitch);
    hash = Bc250SharedResourceHash(hash, L->Height);
    hash = Bc250SharedResourceHash(hash, L->Depth);
    hash = Bc250SharedResourceHash(hash, L->SwizzleMode);
    hash = Bc250SharedResourceHash(hash, L->EquationIndex);
    hash = Bc250SharedResourceHash(hash, L->BlockWidth);
    hash = Bc250SharedResourceHash(hash, L->BlockHeight);
    hash = Bc250SharedResourceHash(hash, L->BlockSlices);
    hash = Bc250SharedResourceHash(hash, L->SurfaceSize);
    hash = Bc250SharedResourceHash(hash, L->SliceSize);
    hash = Bc250SharedResourceHash(hash, L->SurfaceOffset);
    hash = Bc250SharedResourceHash(hash, L->LevelOffset);
    hash = Bc250SharedResourceHash(hash, L->MacroBlockOffset);
    hash = Bc250SharedResourceHash(hash, L->FirstMipInTail);
    hash = Bc250SharedResourceHash(hash, L->MipTailOffset);
    hash = Bc250SharedResourceHash(hash, L->MipTailX);
    hash = Bc250SharedResourceHash(hash, L->MipTailY);
    hash = Bc250SharedResourceHash(hash, L->MipTailZ);
    hash = Bc250SharedResourceHash(hash, L->Alignment);
    hash = Bc250SharedResourceHash(hash, L->TileSwizzle);
    hash = Bc250SharedResourceHash(hash, L->Metadata);
    return hash;
}

/* The LINEAR hash step of LayoutHash: adds the VkSubresourceLayout of one subresource, in the order offset, rowPitch,
 * arrayPitch, depthPitch. Every LINEAR writer and opener adds its subresources with this function.
 * VkSubresourceLayout.size is not in the hash. Vulkan defines it as the size of the subresource (Vulkan-Docs
 * 01aaacd, chapters/resources.adoc, VkSubresourceLayout), but RADV gives the size of the whole layer for every mip
 * level of a GFX9 or later image (radv_GetImageSubresourceLayout2, Mesa e52641e85 and upstream b492b11ecf5). The
 * lab measured it on a LINEAR 64x64 image with 7 mips: every mip reported 32512, the memory size, also mip 0 at
 * offset 16128. A value with two meanings cannot be part of the proof that two layouts are equal. The extent of a
 * mip of a LINEAR image follows from its offset, its rowPitch and its row count, and the match rule compares the
 * extent and the mip count. */
static __inline unsigned long long Bc250SharedResourceLayoutAdd(unsigned long long Hash, unsigned long long Offset,
                                                                unsigned long long RowPitch,
                                                                unsigned long long ArrayPitch,
                                                                unsigned long long DepthPitch)
{
    Hash = Bc250SharedResourceHash(Hash, Offset);
    Hash = Bc250SharedResourceHash(Hash, RowPitch);
    Hash = Bc250SharedResourceHash(Hash, ArrayPitch);
    return Bc250SharedResourceHash(Hash, DepthPitch);
}

static __inline int Bc250SharedResourcePowerOfTwo(unsigned long long Value)
{
    return Value && !(Value & (Value - 1));
}

/* True when Why is BC250_SR_WHY_OK. It compares the text: the language does not make two copies of one string
 * literal the same object, so a pointer compare can see a refusal where there is none. */
static __inline int Bc250SharedResourceWhyOk(const char *Why)
{
    const char *ok = BC250_SR_WHY_OK;
    if (!Why) return 0;
    while (*Why && *Why == *ok) { ++Why; ++ok; }
    return *Why == *ok;
}

/* The D3D11 sharing rule for a description of this form. BC250_SR_WHY_OK when the description may be shared in
 * the ENGINE LAYOUT form. The shells refuse what this refuses. Excluded by D3D11: usage other than DEFAULT,
 * CPU access on buffers/heaps or unknown CPU access bits on Texture2D, multisampling, depth stencil, cube,
 * RESOURCE_CLAMP. Excluded by this form: texture dimensions other than 2D (D3D11 shares Texture2D only),
 * GENERATE_MIPS without both shader resource and render target binds. */
static __inline const char *Bc250SharedResourceDescWhy(const BC250_SHARED_RESOURCE *R)
{
    unsigned int edge, chain = 1;
    if (!R) return BC250_SR_WHY_ARGUMENTS;
    if (R->Usage != BC250_SR_USAGE_DEFAULT) return BC250_SR_WHY_USAGE;
    if (R->SampleCount != 1 || R->SampleQuality) return BC250_SR_WHY_SAMPLES;
    if (R->Dimension == BC250_SHARED_RESOURCE_BUFFER) {
        if (R->CpuAccessFlags) return BC250_SR_WHY_USAGE;
        if (!R->Width || R->Height != 1) return BC250_SR_WHY_EXTENT;
        if (R->MipLevels != 1 || R->ArraySize != 1) return BC250_SR_WHY_SUBRESOURCES;
        if (R->Format) return BC250_SR_WHY_FORMAT;
        if (R->BindFlags & ~BC250_SR_BUFFER_BIND_MASK) return BC250_SR_WHY_BIND;
        if (R->MiscFlags & ~BC250_SR_BUFFER_MISC_MASK) return BC250_SR_WHY_MISC;
        if (R->StructureByteStride > BC250_SR_MAX_STRIDE ||
            ((R->MiscFlags & BC250_SR_MISC_BUFFER_STRUCTURED) &&
             (!R->StructureByteStride || (R->StructureByteStride & 3u) || R->Width % R->StructureByteStride)))
            return BC250_SR_WHY_STRIDE;
        return BC250_SR_WHY_OK;
    }
    if (R->Dimension == BC250_SHARED_RESOURCE_HEAP) {
        if (R->CpuAccessFlags) return BC250_SR_WHY_USAGE;
        if (R->Width || R->Height != 1) return BC250_SR_WHY_EXTENT;
        if (R->MipLevels != 1 || R->ArraySize != 1) return BC250_SR_WHY_SUBRESOURCES;
        if (R->Format) return BC250_SR_WHY_FORMAT;
        if (R->BindFlags) return BC250_SR_WHY_BIND;
        if (!R->MiscFlags || (R->MiscFlags & ~BC250_SR_HEAP_CATEGORY_MASK)) return BC250_SR_WHY_MISC;
        if (R->StructureByteStride) return BC250_SR_WHY_STRIDE;
        return BC250_SR_WHY_OK;
    }
    if (R->Dimension != BC250_SHARED_RESOURCE_TEXTURE2D) return BC250_SR_WHY_DIMENSION;
    if (R->CpuAccessFlags & ~BC250_SR_CPU_ACCESS_MASK) return BC250_SR_WHY_USAGE;
    if (!R->Width || !R->Height || R->Width > BC250_SR_MAX_EDGE || R->Height > BC250_SR_MAX_EDGE)
        return BC250_SR_WHY_EXTENT;
    for (edge = R->Width > R->Height ? R->Width : R->Height; edge > 1; edge >>= 1) ++chain;
    if (!R->MipLevels || R->MipLevels > BC250_SR_MAX_MIPS || R->MipLevels > chain ||
        !R->ArraySize || R->ArraySize > BC250_SR_MAX_LAYERS) return BC250_SR_WHY_SUBRESOURCES;
    if (!R->Format) return BC250_SR_WHY_FORMAT;
    if (R->BindFlags & ~BC250_SR_TEXTURE_BIND_MASK) return BC250_SR_WHY_BIND;
    if ((R->MiscFlags & ~BC250_SR_TEXTURE_MISC_MASK) ||
        ((R->MiscFlags & BC250_SR_MISC_GENERATE_MIPS) &&
         (R->BindFlags & (BC250_SR_BIND_SHADER_RESOURCE | BC250_SR_BIND_RENDER_TARGET)) !=
             (BC250_SR_BIND_SHADER_RESOURCE | BC250_SR_BIND_RENDER_TARGET)))
        return BC250_SR_WHY_MISC;
    if (R->StructureByteStride) return BC250_SR_WHY_STRIDE;
    return BC250_SR_WHY_OK;
}

static __inline int Bc250SharedResourceIdPresent(const unsigned char *Id)
{
    unsigned int i;
    for (i = 0; i < 16; ++i)
        if (Id[i]) return 1;
    return 0;
}

/* Only the two confirmed window view families. No list, one base format,
 * or exactly the base and its sRGB view in either order. */
static __inline const char *Bc250SharedOptimalViewsWhy(const BC250_SHARED_RESOURCE *R)
{
    const unsigned int base = R->VkFormat;
    const unsigned int srgb = base == 37 ? 43u : 50u;
    if (!R->ViewFormatCount) return BC250_SR_WHY_OK;
    if (R->ViewFormatCount == 1)
        return R->ViewFormats[0] == base ? BC250_SR_WHY_OK : BC250_SR_WHY_VIEW_FORMATS;
    if (!(R->CreateFlags & 0x8u)) return BC250_SR_WHY_CREATE_INFO;
    if (R->ViewFormatCount == 2 &&
        ((R->ViewFormats[0] == base && R->ViewFormats[1] == srgb) ||
         (R->ViewFormats[0] == srgb && R->ViewFormats[1] == base)))
        return BC250_SR_WHY_OK;
    return BC250_SR_WHY_VIEW_FORMATS;
}

/* Version 3 has no row pitch and cannot be a scan-out allocation. The opener checks
 * the accompanying GPU-only allocation with Bc250SharedResourceAllocWhy. */
static __inline const char *Bc250SharedOptimalWhy(const BC250_SHARED_RESOURCE *R)
{
    if (R->CpuAccessFlags) return BC250_SR_WHY_USAGE;
    if (R->MipLevels != 1 || R->ArraySize != 1) return BC250_SR_WHY_SUBRESOURCES;
    if (R->MiscFlags) return BC250_SR_WHY_MISC;
    if (!(R->BindFlags & BC250_SR_BIND_RENDER_TARGET) ||
        (R->BindFlags & ~(BC250_SR_BIND_SHADER_RESOURCE | BC250_SR_BIND_RENDER_TARGET)))
        return BC250_SR_WHY_BIND;
    /* RGBA8 and BGRA8 UNORM. The engines may add compatible views. */
    if (!((R->Format == 28 && R->VkFormat == 37) || (R->Format == 87 && R->VkFormat == 44)))
        return BC250_SR_WHY_VK_FORMAT;
    /* Mutable format and extended usage only. No sparse or protected images.
     * Require a color attachment, with optional transfer and sampling uses. */
    if ((R->CreateFlags & ~0x108u) || !(R->CreateUsage & 0x10u) || (R->CreateUsage & ~0x17u))
        return BC250_SR_WHY_CREATE_INFO;
    if (R->MemorySize < 4ull * R->Width * R->Height) return BC250_SR_WHY_MEMORY;
    if (!R->LayoutHash) return BC250_SR_WHY_LAYOUT;
    if (!Bc250SharedResourceIdPresent(R->DriverUuid)) return BC250_SR_WHY_BUILD;
    if (!Bc250SharedResourceIdPresent(R->DeviceUuid)) return BC250_SR_WHY_IDENTITY;
    return Bc250SharedOptimalViewsWhy(R);
}

/* The shape rule of a whole record: the header, the description (Bc250SharedResourceDescWhy), and an engine
 * create info and memory that this form can carry. It does not compare the record with any engine; that is the
 * opener's work. */
static __inline const char *Bc250SharedResourceRecordWhy(const BC250_SHARED_RESOURCE *R)
{
    const char *why;
    unsigned int i;
    if (!R) return BC250_SR_WHY_ARGUMENTS;
    if (R->Magic != BC250_SHARED_RESOURCE_MAGIC) return BC250_SR_WHY_MAGIC;
    if (R->Version == BC250_SHARED_RESOURCE_OPTIMAL) {
        if (R->Dimension != BC250_SHARED_RESOURCE_TEXTURE2D || R->Tiling != BC250_SR_VK_TILING_OPTIMAL)
            return BC250_SR_WHY_VERSION;
    } else if (R->Version != BC250_SHARED_RESOURCE_VERSION && R->Version != BC250_SHARED_RESOURCE_VERSION_1)
        return BC250_SR_WHY_VERSION;
    if (R->Bytes != BC250_SHARED_RESOURCE_BYTES) return BC250_SR_WHY_LENGTH;
    why = Bc250SharedResourceDescWhy(R);
    if (!Bc250SharedResourceWhyOk(why)) return why;
    if (R->SharingMode != BC250_SR_VK_SHARING_EXCLUSIVE || !R->CreateUsage) return BC250_SR_WHY_CREATE_INFO;
    if (R->Dimension == BC250_SHARED_RESOURCE_BUFFER) {
        if (R->ImageType || R->VkFormat || R->ExtentWidth || R->ExtentHeight || R->ExtentDepth ||
            R->VkMipLevels || R->VkArrayLayers || R->VkSamples || R->Tiling || R->InitialLayout ||
            R->BufferSize < R->Width) return BC250_SR_WHY_CREATE_INFO;
        if (R->ViewFormatCount) return BC250_SR_WHY_VIEW_FORMATS;
        if (R->LayoutHash) return BC250_SR_WHY_CREATE_INFO;
    } else if (R->Dimension == BC250_SHARED_RESOURCE_HEAP) {
        if (R->Version != BC250_SHARED_RESOURCE_VERSION) return BC250_SR_WHY_VERSION;
        if (R->ImageType || R->VkFormat || R->ExtentWidth || R->ExtentHeight || R->ExtentDepth ||
            R->VkMipLevels || R->VkArrayLayers || R->VkSamples || R->Tiling || R->InitialLayout ||
            !R->BufferSize || R->BufferSize > BC250_SR_MEMORY_MAX) return BC250_SR_WHY_CREATE_INFO;
        if (R->ViewFormatCount) return BC250_SR_WHY_VIEW_FORMATS;
        if (R->LayoutHash) return BC250_SR_WHY_CREATE_INFO;
    } else {
        if (R->ImageType != BC250_SR_VK_IMAGE_TYPE_2D || !R->VkFormat || R->ExtentWidth != R->Width ||
            R->ExtentHeight != R->Height || R->ExtentDepth != 1 || R->VkMipLevels != R->MipLevels ||
            R->VkArrayLayers != R->ArraySize || R->VkSamples != BC250_SR_VK_SAMPLE_COUNT_1 ||
            R->InitialLayout != BC250_SR_VK_LAYOUT_UNDEFINED ||
            R->BufferSize) return BC250_SR_WHY_CREATE_INFO;
        if (R->Version == BC250_SHARED_RESOURCE_OPTIMAL) {
            why = Bc250SharedOptimalWhy(R);
            if (!Bc250SharedResourceWhyOk(why)) return why;
        } else if (R->Tiling != BC250_SR_VK_TILING_LINEAR) return BC250_SR_WHY_CREATE_INFO;
        if (R->ViewFormatCount > BC250_SHARED_RESOURCE_VIEW_FORMATS) return BC250_SR_WHY_VIEW_FORMATS;
    }
    for (i = R->ViewFormatCount; i < BC250_SHARED_RESOURCE_VIEW_FORMATS; ++i)
        if (R->ViewFormats[i]) return BC250_SR_WHY_VIEW_FORMATS;
    for (i = 0; i < R->ViewFormatCount; ++i)
        if (!R->ViewFormats[i]) return BC250_SR_WHY_VIEW_FORMATS;
    if (!R->MemorySize || R->MemorySize > BC250_SR_MEMORY_MAX || !R->MemoryTypeBits ||
        !Bc250SharedResourcePowerOfTwo(R->MemoryAlignment) || R->MemoryAlignment > BC250_SHARED_RESOURCE_MAX_ALIGNMENT ||
        (R->Dimension == BC250_SHARED_RESOURCE_HEAP && R->MemorySize < R->BufferSize))
        return BC250_SR_WHY_MEMORY;
    if (R->Version == BC250_SHARED_RESOURCE_VERSION_1) {
        if (R->CreatorApi != BC250_SR_CREATOR_NONE) return BC250_SR_WHY_RESERVED;
    } else if (R->Dimension == BC250_SHARED_RESOURCE_HEAP) {
        if (R->CreatorApi != BC250_SR_CREATOR_D3D12) return BC250_SR_WHY_CREATOR;
    } else if (R->CreatorApi != BC250_SR_CREATOR_D3D11 && R->CreatorApi != BC250_SR_CREATOR_D3D12) {
        return BC250_SR_WHY_CREATOR;
    }
    return BC250_SR_WHY_OK;
}

/* Reads an unaligned record. Only opt in after the layout build is qualified. Require exactly BC250_SHARED_RESOURCE_BYTES bytes that pass Bc250SharedResourceRecordWhy.
 * *Out is written only on BC250_SR_WHY_OK. Data may be unaligned. */
static __inline const char *Bc250SharedResourceDecodeVersionWhy(const void *Data, unsigned int Bytes,
                                                               BC250_SHARED_RESOURCE *Out, int AllowOptimal)
{
    BC250_SHARED_RESOURCE r;
    const unsigned char *s = (const unsigned char *)Data;
    unsigned char *d = (unsigned char *)&r;
    const char *why;
    unsigned int i;
    if (!Data || !Out) return BC250_SR_WHY_ARGUMENTS;
    if (Bytes != BC250_SHARED_RESOURCE_BYTES) return BC250_SR_WHY_LENGTH;
    for (i = 0; i < BC250_SHARED_RESOURCE_BYTES; ++i) d[i] = s[i];
    if (!AllowOptimal && r.Magic == BC250_SHARED_RESOURCE_MAGIC && r.Version == BC250_SHARED_RESOURCE_OPTIMAL)
        return BC250_SR_WHY_VERSION;
    why = Bc250SharedResourceRecordWhy(&r);
    if (Bc250SharedResourceWhyOk(why)) *Out = r;
    return why;
}

/* The existing shell entry point remains LINEAR only. */
static __inline const char *Bc250SharedResourceDecodeWhy(const void *Data, unsigned int Bytes,
                                                        BC250_SHARED_RESOURCE *Out)
{
    return Bc250SharedResourceDecodeVersionWhy(Data, Bytes, Out, 0);
}

/* Both records already passed the common checks. For OPTIMAL also require
 * equal create fields, ordered formats, layout build and memory requirements. */
static __inline const char *Bc250SharedOptimalMatchWhy(const BC250_SHARED_RESOURCE *A,
                                                      const BC250_SHARED_RESOURCE *B)
{
    unsigned int i;
    if (A->CreateFlags != B->CreateFlags || A->CreateUsage != B->CreateUsage)
        return BC250_SR_WHY_CREATE_INFO;
    if (A->ViewFormatCount > BC250_SHARED_RESOURCE_VIEW_FORMATS || A->ViewFormatCount != B->ViewFormatCount)
        return BC250_SR_WHY_VIEW_FORMATS;
    for (i = 0; i < A->ViewFormatCount; ++i)
        if (A->ViewFormats[i] != B->ViewFormats[i]) return BC250_SR_WHY_VIEW_FORMATS;
    if (A->MemorySize != B->MemorySize || A->MemoryAlignment != B->MemoryAlignment ||
        A->MemoryTypeBits != B->MemoryTypeBits) return BC250_SR_WHY_MEMORY;
    for (i = 0; i < 16; ++i)
        if (A->DriverUuid[i] != B->DriverUuid[i]) return BC250_SR_WHY_BUILD;
    return BC250_SR_WHY_OK;
}

/* THE match rule of the ENGINE LAYOUT form, for every opener of every shell. Received is the decoded record of the
 * creator. Mine is the record that the opener's own engine gives for the same description (the opener's own image
 * or buffer, its own VkMemoryRequirements and its own LayoutHash). AllocBytes is the size of the kernel allocation,
 * from the BC2A check (Bc250SharedResourceAllocWhy). BC250_SR_WHY_OK when the opener may bind its own image or buffer
 * at offset 0 of that allocation and read the creator's content.
 *
 * Compared: the dimension; the D3D11 description (Width to StructureByteStride); VkFormat; the image type, extent,
 * mips, layers, samples and tiling; LayoutHash; the fit of the opener's memory (own MemorySize <= AllocBytes; own
 * MemoryAlignment <= BC250_SHARED_RESOURCE_MAX_ALIGNMENT, from Bc250SharedResourceRecordWhy, and the opener maps the
 * allocation at an address of its own alignment); DeviceUuid.
 * For versions 1 and 2 only, not compared: CreateFlags, CreateUsage, ViewFormatCount and ViewFormats, BufferSize, MemorySize and MemoryAlignment
 * of the creator, MemoryTypeBits, DriverUuid and CreatorApi. They belong to each engine's own image or buffer and do
 * not change a LINEAR layout; a change that does changes LayoutHash or the opener's memory size, which the rule
 * compares. A buffer has no layout: both buffers hold at least Width bytes (Bc250SharedResourceRecordWhy), and the
 * memory fit decides. The fields that are not compared stay in the record for the refusal line and diagnostics. */
static __inline const char *Bc250SharedResourceMatchWhy(const BC250_SHARED_RESOURCE *Received,
                                                       const BC250_SHARED_RESOURCE *Mine, unsigned long long AllocBytes)
{
    const BC250_SHARED_RESOURCE *a = Received, *b = Mine;
    const char *why;
    unsigned int i;
    if (!a || !b) return BC250_SR_WHY_ARGUMENTS;
    why = Bc250SharedResourceRecordWhy(a);
    if (!Bc250SharedResourceWhyOk(why)) return why;
    why = Bc250SharedResourceRecordWhy(b);
    if (!Bc250SharedResourceWhyOk(why)) return why;
    if (a->Dimension != b->Dimension) return BC250_SR_WHY_DIMENSION;
    if (a->Width != b->Width || a->Height != b->Height || a->MipLevels != b->MipLevels || a->ArraySize != b->ArraySize ||
        a->Format != b->Format || a->SampleCount != b->SampleCount || a->SampleQuality != b->SampleQuality ||
        a->Usage != b->Usage || a->BindFlags != b->BindFlags || a->CpuAccessFlags != b->CpuAccessFlags ||
        a->MiscFlags != b->MiscFlags || a->StructureByteStride != b->StructureByteStride)
        return BC250_SR_WHY_DESCRIPTION;
    if (a->VkFormat != b->VkFormat) return BC250_SR_WHY_VK_FORMAT;
    if (a->ImageType != b->ImageType || a->ExtentWidth != b->ExtentWidth || a->ExtentHeight != b->ExtentHeight ||
        a->ExtentDepth != b->ExtentDepth || a->VkMipLevels != b->VkMipLevels || a->VkArrayLayers != b->VkArrayLayers ||
        a->VkSamples != b->VkSamples || a->Tiling != b->Tiling) return BC250_SR_WHY_CREATE_INFO;
    if (a->LayoutHash != b->LayoutHash) return BC250_SR_WHY_LAYOUT;
    if (!AllocBytes || b->MemorySize > AllocBytes) return BC250_SR_WHY_MEMORY;
    for (i = 0; i < 16; ++i)
        if (a->DeviceUuid[i] != b->DeviceUuid[i]) return BC250_SR_WHY_IDENTITY;
    if (a->Version == BC250_SHARED_RESOURCE_OPTIMAL) return Bc250SharedOptimalMatchWhy(a, b);
    return BC250_SR_WHY_OK;
}

#if defined(__cplusplus)
}
#endif

#endif /* BC250_SHARED_RESOURCE_H */
