// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// engine-ddi: heaps and resources (D59-D61, D57-D58, D74, D75, D84, D0, D1), reserved resources (the creation;
// their tile slots are in tiles.cpp), present_allocation, object_allocation, and the list slots that move data
// between resources (L10, L13, L17).
#include "internal.h"
#include "markers.h"
#include "replay.h"
#include "slab-pool.h"
#include "format-list.h"
#include "tight-alignment.h"
#include "cross-adapter.h"
#include "std-swizzle-cs.h"
#include "../../../contract/amdgpu_wddm_surface_format.h"
#include "../../../contract/bc250_shared_surface.h"
#include "../../../contract/bc250_umd_submit.h"
#include "../present-copy.h"
#include "shared-resource.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <cstdint>
#include <new>
#include <type_traits>

namespace engine_ddi {

// DDI and API enums that are passed through by value.
static_assert(D3D12DDI_RT_BUFFER == static_cast<int>(D3D12_RESOURCE_DIMENSION_BUFFER) &&
              D3D12DDI_RT_TEXTURE1D == static_cast<int>(D3D12_RESOURCE_DIMENSION_TEXTURE1D) &&
              D3D12DDI_RT_TEXTURE2D == static_cast<int>(D3D12_RESOURCE_DIMENSION_TEXTURE2D) &&
              D3D12DDI_RT_TEXTURE3D == static_cast<int>(D3D12_RESOURCE_DIMENSION_TEXTURE3D), "resource dimension");
static_assert(D3D12DDI_TL_UNDEFINED == static_cast<int>(D3D12_TEXTURE_LAYOUT_UNKNOWN) &&
              D3D12DDI_TL_ROW_MAJOR == static_cast<int>(D3D12_TEXTURE_LAYOUT_ROW_MAJOR) &&
              D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE == static_cast<int>(D3D12_TEXTURE_LAYOUT_64KB_UNDEFINED_SWIZZLE) &&
              D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE == static_cast<int>(D3D12_TEXTURE_LAYOUT_64KB_STANDARD_SWIZZLE),
              "texture layout");
// The barrier layouts are swept value by value in the L68 section below (kBarrierLayouts), over the whole range
// UNDEFINED and COMMON to VIDEO_QUEUE_COMMON, which is the range initial_layout below hands to a create as an API
// layout: the static_cast<D3D12_BARRIER_LAYOUT> of a create is therefore an identity the sweep covers, and every
// DDI-only value above that range leaves initial_layout as a legacy state or as E_INVALIDARG, never as a cast.
static_assert(D3D12DDI_RESOURCE_STATE_COMMON == static_cast<int>(D3D12_RESOURCE_STATE_COMMON) &&
              D3D12DDI_RESOURCE_STATE_RENDER_TARGET == static_cast<int>(D3D12_RESOURCE_STATE_RENDER_TARGET) &&
              D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS == static_cast<int>(D3D12_RESOURCE_STATE_UNORDERED_ACCESS) &&
              D3D12DDI_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE == static_cast<int>(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) &&
              D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE == static_cast<int>(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) &&
              D3D12DDI_RESOURCE_STATE_COPY_DEST == static_cast<int>(D3D12_RESOURCE_STATE_COPY_DEST) &&
              D3D12DDI_RESOURCE_STATE_COPY_SOURCE == static_cast<int>(D3D12_RESOURCE_STATE_COPY_SOURCE) &&
              D3D12DDI_RESOURCE_STATE_RESOLVE_SOURCE == static_cast<int>(D3D12_RESOURCE_STATE_RESOLVE_SOURCE) &&
              D3D12DDI_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE ==
                  static_cast<int>(D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE),
              "resource states");
static_assert(sizeof(D3D12DDI_CLEAR_VALUES) == sizeof(D3D12_CLEAR_VALUE) &&
              offsetof(D3D12DDI_CLEAR_VALUES, Color) == offsetof(D3D12_CLEAR_VALUE, Color), "clear value layout");
static_assert(D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY == static_cast<int>(D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY) &&
              D3D12DDI_RESOURCE_BARRIER_FLAG_END_ONLY == static_cast<int>(D3D12_RESOURCE_BARRIER_FLAG_END_ONLY),
              "barrier flags");

namespace {
// A heap ByteSize that names no size. H and DDI-ref give ByteSize as "Size of the heap, in bytes" and define no
// such value; engine-ddi accepts it only together with a resource description, as the size that resource needs
// (INTEGRATION.md, "Heap size left to the resource").
constexpr uint64_t kSizeOfResource = UINT64_MAX;

constexpr uint32_t kCategoryMask =
    D3D12DDI_HEAP_FLAG_BUFFERS | D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES | D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES;

HRESULT to_api_desc(DeviceContext* c, const D3D12DDIARG_CREATERESOURCE_0088& in, D3D12_RESOURCE_DESC1& out) noexcept {
    out = D3D12_RESOURCE_DESC1{};
    if (in.ResourceType < D3D12DDI_RT_BUFFER || in.ResourceType > D3D12DDI_RT_TEXTURE3D) return E_INVALIDARG;
    D3D12_TEXTURE_LAYOUT api_layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if (in.Layout <= D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE) {
        api_layout = static_cast<D3D12_TEXTURE_LAYOUT>(in.Layout);
    } else if (in.ResourceType != D3D12DDI_RT_BUFFER && c && c->surface_layouts.has_layout(in.Layout)) {
        // Device-dependent layout returned by CheckResourceAllocationInfo (V16): the engine chooses the same
        // optimal tiling under D3D12_TEXTURE_LAYOUT_UNKNOWN.
        api_layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    } else {
        return E_INVALIDARG;
    }
    if (in.pRowMajorLayout) {                           // a custom row-major layout has no API form
        const bool xa_row_major = in.ResourceType == D3D12DDI_RT_TEXTURE2D &&
                                  in.Layout == D3D12DDI_TL_ROW_MAJOR &&
                                  (in.Flags & D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER) != 0;
        if (!xa_row_major) {
            // The pointee is not read: it is refused unread, whatever Layout says about its meaning.
            log_line("resource description: row-major layout given (type %d, layout %d): E_NOTIMPL",
                     static_cast<int>(in.ResourceType), static_cast<int>(in.Layout));
            return E_NOTIMPL;
        }
    }
    out.Dimension = static_cast<D3D12_RESOURCE_DIMENSION>(in.ResourceType);
    out.Width = in.Width;
    out.Height = in.Height;
    out.DepthOrArraySize = in.DepthOrArraySize;
    out.MipLevels = in.MipLevels;
    out.Format = in.Format;
    out.SampleDesc = in.SampleDesc;
    out.Layout = api_layout;
    // A packed video format is its storage (internal.h, StoredFormat): a 2D texture of one sample, and of one mip level
    // for a 4:2:2 format, whose mip widths in pixels and in elements part ways (6 pixels are 3 elements, the next
    // level 3 pixels, 2 elements, while the image's next level is 1 element). Sizing and creation both come here.
    // Emulated cross-adapter textures keep their original format and pixel width for cross_adapter::* layout math.
    const bool xa_emu_desc = (in.Flags & D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER) != 0 &&
                             ((in.ResourceType == D3D12DDI_RT_TEXTURE2D && in.Layout == D3D12DDI_TL_ROW_MAJOR) ||
                              ((in.ResourceType == D3D12DDI_RT_TEXTURE2D || in.ResourceType == D3D12DDI_RT_TEXTURE3D) &&
                               in.Layout == D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE));
    if (!xa_emu_desc) {
        if (const StoredFormat* s = stored_format(in.Format)) {
            if (is_copy_stored_format(in.Format)) {
                if ((in.ResourceType != D3D12DDI_RT_TEXTURE2D && in.ResourceType != D3D12DDI_RT_TEXTURE3D) ||
                    in.SampleDesc.Count > 1 || (s->pixels > 1 && (!in.Width || (in.Width % s->pixels) != 0)))
                    return E_INVALIDARG;
            } else {
                if (in.ResourceType != D3D12DDI_RT_TEXTURE2D || in.SampleDesc.Count > 1 ||
                    (s->pixels > 1 && (in.MipLevels != 1 || in.Width % s->pixels)))
                    return E_INVALIDARG;
            }
            out.Format = s->storage;
            out.Width = in.Width / s->pixels;
        }
    }
    const UINT f = in.Flags;
    D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE;
    if (f & D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET) flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (f & D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    if (f & D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS) flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if ((f & D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) && !(f & D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE))
        flags |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
    if (f & D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER) flags |= D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;
    if (f & D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS) flags |= D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
    if (f & D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY) flags |= D3D12_RESOURCE_FLAG_VIDEO_DECODE_REFERENCE_ONLY;
    if (f & D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY) flags |= D3D12_RESOURCE_FLAG_VIDEO_ENCODE_REFERENCE_ONLY;
    if (f & D3D12DDI_RESOURCE_FLAG_0088_RAYTRACING_ACCELERATION_STRUCTURE)
        flags |= D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE;
    out.Flags = flags;
#if defined(D3D12DDI_BUILD_VERSION_0119)
    if (f & D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT) {
        out.Flags |= tight::flag;
        if (!tight::layout_valid(out) || !tight::supported(c->device)) return E_INVALIDARG;
    }
#else
    (void)c;
#endif
    out.SamplerFeedbackMipRegion = {in.SamplerFeedbackMipRegion.Width, in.SamplerFeedbackMipRegion.Height,
                                    in.SamplerFeedbackMipRegion.Depth};
    return S_OK;
}

D3D12_RESOURCE_DESC to_desc0(const D3D12_RESOURCE_DESC1& d) noexcept {
    return {d.Dimension, d.Alignment, d.Width, d.Height, d.DepthOrArraySize, d.MipLevels, d.Format, d.SampleDesc,
            d.Layout, d.Flags};
}

// The engine's size and alignment for desc at the given alignment, with the castable formats of the create. A
// compressed image with unordered access is valid only with an uncompressed castable format (RelaxedFormatCasting,
// which the runtime reports from DDI 0094 on). The engine's GetResourceAllocationInfo takes no castable formats and
// refuses such an image, and Unreal Engine 5 then reports that video memory is exhausted. GetResourceAllocationInfo3
// takes them. Only a description without castable formats goes to the older query: it cannot carry a list, so a list
// without an ID3D12Device12 (or a count without a list) is refused with UINT64_MAX at the default alignment, the
// engine's own refusal shape, and each caller handles it as it handles an engine refusal.
namespace {
#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
std::atomic<uint64_t> legacy_sizing_calls{0}, castable_sizing_calls{0};
std::atomic<int64_t> live_castable_copies{0};
std::atomic<bool> fail_next_castable_copy{false};
#endif
std::atomic<bool> castable_refusal_logged{false};
} // namespace

D3D12_RESOURCE_ALLOCATION_INFO engine_allocation_info(DeviceContext* c, const D3D12_RESOURCE_DESC1& desc,
                                                      uint64_t alignment, UINT castable_count,
                                                      const DXGI_FORMAT* castable) noexcept {
    const bool tight_alignment = tight::enabled(desc);
    D3D12_RESOURCE_ALLOCATION_INFO result{};
    if (castable_count) {
        if (!castable || !c->device12) {
            if (!castable_refusal_logged.exchange(true, std::memory_order_relaxed))
                log_line("allocation info: %u castable formats %s: unsized (UINT64_MAX)", castable_count,
                         castable ? "and the engine has no ID3D12Device12" : "without a list");
            return {UINT64_MAX, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT};
        }
#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
        castable_sizing_calls.fetch_add(1, std::memory_order_relaxed);
#endif
        D3D12_RESOURCE_DESC1 d1 = desc;
        d1.Alignment = tight_alignment ? 0 : alignment;
        const UINT32 count = castable_count;
        result = c->device12->GetResourceAllocationInfo3(0, 1, &d1, &count, &castable, nullptr);
    } else {
#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
    legacy_sizing_calls.fetch_add(1, std::memory_order_relaxed);
#endif
    D3D12_RESOURCE_DESC d0 = to_desc0(desc);
    d0.Alignment = tight_alignment ? 0 : alignment;
    result = c->device->GetResourceAllocationInfo(0, 1, &d0);
    }
    if (!tight::normalize(desc, alignment, result)) return {UINT64_MAX, 0};
    return result;
}

} // namespace

// Declared in internal.h: external linkage, outside the file-local namespace.
HRESULT copy_castable(UINT count, const DXGI_FORMAT* formats, DXGI_FORMAT** out) noexcept {
    *out = nullptr;
    if (!count) return S_OK;
    if (!formats) return E_INVALIDARG;
#if SIZE_MAX < UINT64_MAX
    if (uint64_t{count} * sizeof(DXGI_FORMAT) > SIZE_MAX) return E_OUTOFMEMORY;  // a 32-bit size_t
#endif
#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
    if (fail_next_castable_copy.exchange(false)) return E_OUTOFMEMORY;
#endif
    auto* copy = new (std::nothrow) DXGI_FORMAT[count];
    if (!copy) return E_OUTOFMEMORY;
    std::memcpy(copy, formats, size_t{count} * sizeof(DXGI_FORMAT));
#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
    live_castable_copies.fetch_add(1);
#endif
    *out = copy;
    return S_OK;
}

void free_castable(DXGI_FORMAT* formats) noexcept {
    if (!formats) return;
#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
    live_castable_copies.fetch_sub(1);
#endif
    delete[] formats;
}

// BD-101. The code the create slot reports to the runtime is clamped to E_OUTOFMEMORY (admitted_create_failure), so
// this line must not mislead: it says whether the refusal was an argument refusal (two lab sessions read
// "0x8007000e, out of memory" for a 4 MiB alignment refusal with 8 GB free). BD-430: it prints the request that
// the shell received, with the DDI heap flags, and not the engine's heap description: the engine form of the DDI
// flags 0xae is 0x0 (no DENY flag), so the line printed 0x0 beside the shell's 0xae for one call.
int memory_refusal_text(char* out, size_t size, HRESULT hr, const MemoryRequest& request) noexcept {
    const bool argument = hr == E_INVALIDARG || hr == E_NOTIMPL;
    return std::snprintf(out, size,
                         "heap: the shell refused the memory request: %08lx%s; it is reported as %08lx, the only code "
                         "this slot may report (%llu bytes, alignment %llu, request flags 0x%x, DDI heap flags 0x%x)",
                         static_cast<unsigned long>(hr), argument ? " - an argument refusal, not a memory shortage" : "",
                         static_cast<unsigned long>(admitted_create_failure(hr)),
                         static_cast<unsigned long long>(request.byte_size),
                         static_cast<unsigned long long>(request.alignment), static_cast<unsigned>(request.flags),
                         request.heap ? static_cast<unsigned>(request.heap->Flags) : 0u);
}

#ifdef AMDGPU_WDDM_ENGINE_DDI_HARNESS
void harness_fail_next_castable_copy() noexcept { fail_next_castable_copy.store(true); }
uint64_t harness_legacy_sizing_calls() noexcept { return legacy_sizing_calls.load(); }
uint64_t harness_castable_sizing_calls() noexcept { return castable_sizing_calls.load(); }
int64_t harness_live_castable_copies() noexcept { return live_castable_copies.load(); }
#endif

namespace {

uint32_t category_of(const D3D12_RESOURCE_DESC1& d) noexcept {
    if (d.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) return D3D12DDI_HEAP_FLAG_BUFFERS;
    if (d.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL))
        return D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES;
    return D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
}

HRESULT heap_desc_of(const D3D12DDIARG_CREATEHEAP_0001& in, D3D12_HEAP_DESC& out) noexcept {
    if (in.CPUPageProperty > D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK || in.MemoryPool > D3D12DDI_MEMORY_POOL_L1 ||
        !in.ByteSize || !(in.Flags & kCategoryMask))
        return E_INVALIDARG;
    out = D3D12_HEAP_DESC{};
    out.SizeInBytes = in.ByteSize;
    out.Properties.Type = D3D12_HEAP_TYPE_CUSTOM;
    out.Properties.CPUPageProperty = static_cast<D3D12_CPU_PAGE_PROPERTY>(in.CPUPageProperty + 1);
    out.Properties.MemoryPoolPreference = static_cast<D3D12_MEMORY_POOL>(in.MemoryPool + 1);
    out.Properties.CreationNodeMask = 1;
    out.Properties.VisibleNodeMask = 1;
    // A heap for a resource granted a small placement alignment comes with that alignment (4 KB), which a D3D12 heap
    // description does not take: the engine heap gets the default, a stricter one the heap's offset 0 satisfies.
    out.Alignment = in.Alignment < D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT ? 0 : in.Alignment;
    D3D12_HEAP_FLAGS flags = D3D12_HEAP_FLAG_NONE;
    if (!(in.Flags & D3D12DDI_HEAP_FLAG_BUFFERS)) flags |= D3D12_HEAP_FLAG_DENY_BUFFERS;
    if (!(in.Flags & D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES)) flags |= D3D12_HEAP_FLAG_DENY_RT_DS_TEXTURES;
    if (!(in.Flags & D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES)) flags |= D3D12_HEAP_FLAG_DENY_NON_RT_DS_TEXTURES;
    out.Flags = flags;
    return S_OK;
}

// The initial layout of a create: a buffer's is UNDEFINED, whatever the runtime passed, and the rest is the
// shared rule (internal.h, legacy_initial_state): S_OK and *state for one of the five DDI-only layouts, S_FALSE
// for a layout the engine takes as it is, E_INVALIDARG for a value the DDI does not define. The S_FALSE range is
// the one kBarrierLayouts sweeps, so the caller's static_cast to the API layout is an identity there.
HRESULT initial_layout(const D3D12_RESOURCE_DESC1& desc, D3D12DDI_BARRIER_LAYOUT* layout,
                       D3D12_RESOURCE_STATES* state) noexcept {
    if (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) *layout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
    return legacy_initial_state(*layout, state);
}

const D3D12_CLEAR_VALUE* clear_value(const D3D12_RESOURCE_DESC1& desc, const D3D12DDI_CLEAR_VALUES* clear) noexcept {
    const bool target = desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    return (clear && target) ? reinterpret_cast<const D3D12_CLEAR_VALUE*>(clear) : nullptr;
}

// The engine's placed resource at offset in the backing (engine-ddi.h placement rules, D3D12 part). The DDI
// description carries no alignment: an application that asked for a small one (4 KB, or 64 KB for multisampling)
// and got it from CheckResourceAllocationInfo places the resource at an offset that only that alignment divides.
// The first of default, 64 KB and 4 KB that the engine grants and the offset satisfies is the resource's, and it
// is written back into desc for the record.
HRESULT place(DeviceContext* c, Backing* b, uint64_t offset, D3D12_RESOURCE_DESC1& desc,
              D3D12DDI_BARRIER_LAYOUT layout, const D3D12DDI_CLEAR_VALUES* clear, UINT castable_count,
              const DXGI_FORMAT* castable, ID3D12Resource** out, uint64_t* alloc_size = nullptr) noexcept {
    *out = nullptr;
    if (alloc_size) *alloc_size = 0;
    if (!(b->desc.Flags & category_of(desc))) return E_INVALIDARG;
    D3D12_RESOURCE_DESC d0 = to_desc0(desc);
    D3D12_RESOURCE_ALLOCATION_INFO info{UINT64_MAX, 0};
    const uint64_t requested = d0.Alignment;
    const uint64_t candidates[] = {requested, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT,
                                   D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT};
    bool fits = false;
    for (const uint64_t alignment : candidates) {
        if (alignment && requested && alignment != requested) break;  // an explicit alignment is the only one
        d0.Alignment = alignment;
        info = engine_allocation_info(c, desc, alignment, castable_count, castable);
        if (info.SizeInBytes == UINT64_MAX || !info.Alignment || offset % info.Alignment) continue;
        if (alignment && !tight::enabled(desc) && info.Alignment != alignment) continue; // exact legacy alignment
        if (offset > b->desc.ByteSize || info.SizeInBytes > b->desc.ByteSize - offset) continue;  // a smaller may fit
        fits = true;
        break;
    }
    if (!fits) return E_INVALIDARG;
    desc.Alignment = d0.Alignment;
    D3D12_RESOURCE_DESC1 engine_desc = desc;
    if (tight::enabled(desc)) engine_desc.Alignment = 0; // The DDI floor is checked above; engine owns its alignment.
    // Cross-adapter tier 1: the placed buffer's cross-adapter property is its heap's kernel allocation (cross-adapter.h).
    engine_desc.Flags = cross_adapter::engine_create_flags(desc.Dimension, desc.Flags);
    const D3D12_CLEAR_VALUE* cv = clear_value(desc, clear);
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    const HRESULT legacy = initial_layout(desc, &layout, &state);
    if (FAILED(legacy)) return legacy;
    HRESULT hr = S_OK;
    if (legacy == S_OK) {
        if (castable_count) {                           // CreatePlacedResource1 takes no castable formats
            log_line("placed resource: %u castable formats with a legacy initial state: E_NOTIMPL", castable_count);
            return E_NOTIMPL;
        }
        hr = c->device8->CreatePlacedResource1(b->heap, offset, &engine_desc, state, cv, __uuidof(ID3D12Resource),
                                               reinterpret_cast<void**>(out));
    } else {
        hr = c->device10->CreatePlacedResource2(b->heap, offset, &engine_desc, static_cast<D3D12_BARRIER_LAYOUT>(layout),
                                                cv, castable_count, castable, __uuidof(ID3D12Resource),
                                                reinterpret_cast<void**>(out));
    }
    if (SUCCEEDED(hr) && alloc_size) *alloc_size = info.SizeInBytes;
    return hr;
}

// ---- The linear surface: the primary and the shared resource (engine ABI 1.3 V13) ---------------------------------
// A committed texture a reader outside the engine opens and reads by row pitch has linear tiling. There are two of
// them and they are selected in two different ways:
//   - the primary, which the desktop compositor opens: the heap's D3D12DDI_HEAP_FLAG_PRIMARY at the create and the
//     PRIMARY optimization flag at CheckResourceAllocationInfo say so;
//   - a resource in the shared-capable envelope (BD-075, BD-217): the DDI cannot
//     distinguish an actual shared create, so the shell requests this layout
//     before allocating. See create_heap_and_resource and kMemoryShareable.
// Ordinary textures inside that envelope use the same linear representation.

// Every create this process turned into a shared linear surface. Relaxed: it is read for a report, never for a
// decision, and one retry per shared create is not a hot path.
std::atomic<uint64_t> shared_retries{0};

struct LinearSurface {
    BC250_VKD3D_LINEAR_IMAGE_INFO info;
    uint64_t backing_size;
};

inline constexpr uint32_t kLinearMaxEdge = 8192;
inline constexpr uint64_t kLinearPage = 4096;

// The formats a linear surface may have: a COMPOSED row of the surface format table by its storage format, or by
// the sRGB view that shares that storage and that LB7A format. This is the one lookup the whole stack uses -
// Bc250SharedSurfaceFormat (driver/contract/bc250_shared_surface.h), which the wire's encoder and the D3D11
// shell's runtime_surface_format call as well. It used to be amdgpu_wddm_surface_format_by_dxgi, the storage
// column alone, and that one column narrower than the wire was a gap, not a policy: a D3D11-created
// B8G8R8A8_UNORM_SRGB shared surface decoded here and then died in query_linear_surface with E_NOTIMPL, and an
// sRGB shared create never reached its retry because shared_surface_shape refused the description (BD-075
// review, 2026-10-06). A format the wire admits and this module refuses is unopenable and uncreatable, and
// nothing in either shell said so.
const AMDGPU_WDDM_SURFACE_FORMAT* composed_format(DXGI_FORMAT f) noexcept {
    return Bc250SharedSurfaceFormat(static_cast<unsigned long>(f));
}

// BD-408: the formats a shared surface record may name. They are the composed formats and the X views of a
// storage row (B8G8R8X8_UNORM and its sRGB view over the BGRA8 row), Bc250SharedSurfaceRecordFormat in the
// contract. A D3D9 X8R8G8B8 texture with a shared handle reaches this driver as B8G8R8X8_UNORM. Before this
// lookup it was outside the envelope: it got an ordinary allocation with no record, and the open that
// D3D9On12 makes at once in the same process was refused. A linear primary keeps composed_format.
const AMDGPU_WDDM_SURFACE_FORMAT* shared_record_format(DXGI_FORMAT f) noexcept {
    return Bc250SharedSurfaceRecordFormat(static_cast<unsigned long>(f));
}

// The descriptions a linear surface of row exists for. The engine's image has the format's own compatibility
// list, so a castable format must store the bytes of the same row (its storage format, its sRGB view, or an X
// view of either). A castable format must also be an X view exactly when the description's format is one. A
// cast from an X view to an A view would read the undefined fourth byte as alpha, and the reverse cast would
// give the opener a format that the record does not name.
bool linear_surface_shape(const D3D12_RESOURCE_DESC1& desc, const D3D12DDIARG_CREATERESOURCE_0088& in,
                          const AMDGPU_WDDM_SURFACE_FORMAT* row) noexcept {
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || !row) return false;
    const bool opaque = Bc250SharedSurfaceOpaqueStorage(static_cast<unsigned long>(desc.Format)) != 0;
    if (!desc.Width || desc.Width > kLinearMaxEdge || !desc.Height || desc.Height > kLinearMaxEdge) return false;
    if (desc.DepthOrArraySize != 1 || desc.MipLevels != 1 || desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality)
        return false;
    if (desc.Layout != D3D12_TEXTURE_LAYOUT_UNKNOWN && desc.Layout != D3D12_TEXTURE_LAYOUT_ROW_MAJOR) return false;
    if (desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER |
                      D3D12_RESOURCE_FLAG_VIDEO_DECODE_REFERENCE_ONLY | D3D12_RESOURCE_FLAG_VIDEO_ENCODE_REFERENCE_ONLY |
                      D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE))
        return false;
    for (UINT i = 0; i < in.NumCastableFormats; ++i) {
        const auto castable = static_cast<unsigned long>(in.pCastableFormats[i]);
        if (Bc250SharedSurfaceRecordFormat(castable) != row || (Bc250SharedSurfaceOpaqueStorage(castable) != 0) != opaque)
            return false;
    }
    return true;
}

// The shareable envelope (BD-075, BD-217): permission to request the linear
// shared-capable representation, not proof that the runtime asked for sharing.
// No callback HRESULT identifies sharing: GPU-only BC2A can be accepted too.
// Every retry is counted and named on the debugger channel, and the shell's
// experiment switch shared-create-retry-off
// turns the whole behaviour off for a bisect.
//   - the heap is a GPU-only L1 heap without PRIMARY and without COHERENT_SYSTEMWIDE: a shared surface is nobody's
//     primary, and a CPU-visible or system-wide coherent shared heap needs its own contract;
//   - the resource is one of the shapes a linear surface exists for (linear_surface_shape), so a 3D texture, a mip
//     chain, an array, MSAA, a block-compressed or typeless format and a buffer are all outside it;
//   - the resource may ask for a render target, a shader resource, an unordered access view and simultaneous
//     access, and nothing else (linear_surface_shape already refuses depth-stencil, cross-adapter, the two video
//     reference-only flags and a raytracing acceleration structure).
bool shared_surface_shape(const D3D12DDIARG_CREATEHEAP_0001& heap, const D3D12_RESOURCE_DESC1& desc,
                          const D3D12DDIARG_CREATERESOURCE_0088& in) noexcept {
    if (heap.Flags & (D3D12DDI_HEAP_FLAG_PRIMARY | D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE)) return false;
    if (heap.CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE) return false;
    if (heap.MemoryPool != D3D12DDI_MEMORY_POOL_L1) return false;
    return linear_surface_shape(desc, in, shared_record_format(desc.Format));
}

// The description the engine is asked about and creates: the linear request is the call, not the layout field.
D3D12_RESOURCE_DESC1 linear_desc(D3D12_RESOURCE_DESC1 desc) noexcept {
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Alignment = 0;
    return desc;
}

// What the engine's linear image of desc needs, before any memory exists, and the size of the backing: enough for
// the image's memory requirement and for a reader that takes pitch * (height rounded up to 4) bytes. row is the
// surface format table's row the surface will carry; its bytes a pixel bound the pitch.
HRESULT query_linear_surface(DeviceContext* c, const D3D12_RESOURCE_DESC1& desc,
                             const AMDGPU_WDDM_SURFACE_FORMAT* row, LinearSurface* out) noexcept {
    *out = LinearSurface{};
    if (!c->funcs.QueryLinearImage || !row) return E_NOTIMPL;
    const D3D12_RESOURCE_DESC1 d = linear_desc(desc);
    BC250_VKD3D_LINEAR_IMAGE_INFO info{};
    info.Size = sizeof(info);
    const HRESULT hr = c->funcs.QueryLinearImage(c->device, &d, &info);
    if (FAILED(hr)) {
        log_line("linear surface: the engine has no linear image for format %d, %llux%u: %08lx",
                 static_cast<int>(desc.Format), static_cast<unsigned long long>(desc.Width), desc.Height,
                 static_cast<unsigned long>(hr));
        return hr;
    }
    const uint64_t width4 = (desc.Width + 3) & ~3ull;
    const uint64_t height4 = (static_cast<uint64_t>(desc.Height) + 3) & ~3ull;
    if (info.Offset || !info.RowPitch || info.RowPitch > UINT32_MAX || info.RowPitch % 16 ||
        info.RowPitch < width4 * row->bytes_per_pixel || !info.MemorySize || !info.MemoryAlignment || !info.MemoryTypeBits ||
        info.MemoryAlignment > UINT32_MAX || (info.MemoryAlignment & (info.MemoryAlignment - 1)) ||
        info.LayoutSize > info.MemorySize) {
        log_line("linear surface: layout not usable (offset %llu, pitch %llu, layout %llu, memory %llu, alignment "
                 "%llu, types %08x)",
                 static_cast<unsigned long long>(info.Offset), static_cast<unsigned long long>(info.RowPitch),
                 static_cast<unsigned long long>(info.LayoutSize), static_cast<unsigned long long>(info.MemorySize),
                 static_cast<unsigned long long>(info.MemoryAlignment), info.MemoryTypeBits);
        return E_NOTIMPL;
    }
    // pitch <= UINT32_MAX and height4 <= 8192: the product cannot overflow 64 bits.
    const uint64_t rows = info.RowPitch * height4;
    const uint64_t need = std::max<uint64_t>(rows, info.MemorySize);
    if (need > UINT32_MAX - kLinearPage) return E_NOTIMPL; // the surface description has 32-bit fields
    out->info = info;
    out->backing_size = (need + kLinearPage - 1) & ~(kLinearPage - 1);
    return S_OK;
}

// Every linear surface but the Present copy's: the record row of the description's format. For a linear primary
// that is its composed row, because linear_surface_shape admitted the primary by composed_format.
HRESULT query_linear_surface(DeviceContext* c, const D3D12_RESOURCE_DESC1& desc, LinearSurface* out) noexcept {
    return query_linear_surface(c, desc, shared_record_format(desc.Format), out);
}

// The linear image at offset 0 of the backing. The bound image must be the one the query described: the memory was
// sized, typed and described to the shell from that answer.
HRESULT place_linear_at(DeviceContext* c, Backing* b, const D3D12_RESOURCE_DESC1& desc, D3D12_RESOURCE_STATES state,
                        const D3D12DDI_CLEAR_VALUES* clear, const LinearSurface& surface,
                        ID3D12Resource** out) noexcept {
    *out = nullptr;
    if (!c->funcs.CreateLinearPlacedResource) return E_NOTIMPL;
    const D3D12_RESOURCE_DESC1 d = linear_desc(desc);
    // A barrier layout has no state form here. The engine keeps a linear image in one Vulkan layout whatever
    // the initial state, so COMMON stands for it.
    BC250_VKD3D_LINEAR_IMAGE_INFO bound{};
    bound.Size = sizeof(bound);
    ID3D12Resource* engine = nullptr;
    const HRESULT hr = c->funcs.CreateLinearPlacedResource(c->device, b->heap, 0, &d, static_cast<UINT32>(state),
                                                           clear_value(desc, clear), __uuidof(ID3D12Resource),
                                                           reinterpret_cast<void**>(&engine), &bound);
    if (FAILED(hr)) return hr;
    if (!engine) return E_UNEXPECTED;
    const BC250_VKD3D_LINEAR_IMAGE_INFO& q = surface.info;
    if (bound.Offset != q.Offset || bound.RowPitch != q.RowPitch || bound.LayoutSize != q.LayoutSize ||
        bound.MemorySize != q.MemorySize || bound.MemoryAlignment != q.MemoryAlignment ||
        bound.MemoryTypeBits != q.MemoryTypeBits) {
        log_line("linear surface: the bound image differs from the query (pitch %llu/%llu, layout %llu/%llu, memory "
                 "%llu/%llu)",
                 static_cast<unsigned long long>(bound.RowPitch), static_cast<unsigned long long>(q.RowPitch),
                 static_cast<unsigned long long>(bound.LayoutSize), static_cast<unsigned long long>(q.LayoutSize),
                 static_cast<unsigned long long>(bound.MemorySize), static_cast<unsigned long long>(q.MemorySize));
        engine->Release();
        return E_FAIL;
    }
    *out = engine;
    return S_OK;
}

// The create's form: the initial state comes from the DDI's barrier layout.
HRESULT place_linear(DeviceContext* c, Backing* b, const D3D12_RESOURCE_DESC1& desc, D3D12DDI_BARRIER_LAYOUT layout,
                     const D3D12DDI_CLEAR_VALUES* clear, const LinearSurface& surface, ID3D12Resource** out) noexcept {
    *out = nullptr;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    const HRESULT legacy = initial_layout(desc, &layout, &state);
    if (FAILED(legacy)) return legacy;
    return place_linear_at(c, b, desc, state, clear, surface, out);
}

// BD-373 step 4 / BD-435: the engine's LINEAR image of a texture description, its layouts and its create facts, before
// any memory exists (engine ABI 1.11 QueryLinearImageLayouts). The layouts are in the engine's order, layer-major then
// mip, the order of the contract's LayoutHash.
struct EngineLayoutImage {
    BC250_VKD3D_LINEAR_IMAGE_INFO info;
    BC250_VKD3D_LINEAR_IMAGE_CREATE create;
    BC250_VKD3D_SUBRESOURCE_LAYOUT* layouts = nullptr;
    uint32_t count = 0;
    EngineLayoutImage() noexcept : info{}, create{} {}
    EngineLayoutImage(const EngineLayoutImage&) = delete;
    EngineLayoutImage& operator=(const EngineLayoutImage&) = delete;
    ~EngineLayoutImage() { delete[] layouts; }
};

HRESULT query_engine_layout_image(DeviceContext* c, const D3D12_RESOURCE_DESC1& desc, EngineLayoutImage* out,
                                  EngineLinearImage* image) noexcept {
    *image = EngineLinearImage{};
    if (!c->funcs.QueryLinearImageLayouts || !c->funcs.CreateLinearPlacedResource2) return E_NOTIMPL;
    const uint32_t count = uint32_t{desc.MipLevels} * desc.DepthOrArraySize;
    delete[] out->layouts;
    out->layouts = new (std::nothrow) BC250_VKD3D_SUBRESOURCE_LAYOUT[count]();
    if (!out->layouts) {
        out->count = 0;
        return E_OUTOFMEMORY;
    }
    out->count = count;
    out->info.Size = sizeof(out->info);
    out->create.Size = sizeof(out->create);
    const HRESULT hr = c->funcs.QueryLinearImageLayouts(c->device, &desc, &out->info, &out->create, count, out->layouts);
    if (FAILED(hr)) {
        log_line("engine layout: the engine has no linear image for format %d, %llux%u, %u mips, %u layers: %08lx",
                 static_cast<int>(desc.Format), static_cast<unsigned long long>(desc.Width), desc.Height,
                 unsigned{desc.MipLevels}, unsigned{desc.DepthOrArraySize}, static_cast<unsigned long>(hr));
        return hr;
    }
    uint64_t hash = BC250_SR_FNV_BASIS;
    for (uint32_t i = 0; i < count; ++i) {
        const BC250_VKD3D_SUBRESOURCE_LAYOUT& l = out->layouts[i];
        hash = Bc250SharedResourceLayoutAdd(hash, l.Offset, l.RowPitch, l.ArrayPitch, l.DepthPitch);
    }
    image->vk_format = out->create.VkFormat;
    image->create_flags = out->create.CreateFlags;
    image->create_usage = out->create.CreateUsage;
    image->memory_type_bits = out->info.MemoryTypeBits;
    image->memory_size = out->info.MemorySize;
    image->memory_alignment = out->info.MemoryAlignment;
    image->layout_hash = hash;
    return S_OK;
}

// The engine's LINEAR image at offset 0 of the backing. The bound image must be the one the query described: the
// record and the allocation were built from that answer.
HRESULT place_engine_layout_image(DeviceContext* c, Backing* b, const D3D12_RESOURCE_DESC1& desc,
                                  D3D12_RESOURCE_STATES state, const EngineLayoutImage& queried,
                                  ID3D12Resource** out, const D3D12_CLEAR_VALUE* clear = nullptr) noexcept {
    *out = nullptr;
    EngineLayoutImage bound;
    bound.layouts = new (std::nothrow) BC250_VKD3D_SUBRESOURCE_LAYOUT[queried.count]();
    if (!bound.layouts) return E_OUTOFMEMORY;
    bound.count = queried.count;
    bound.info.Size = sizeof(bound.info);
    bound.create.Size = sizeof(bound.create);
    ID3D12Resource* engine = nullptr;
    HRESULT hr = c->funcs.CreateLinearPlacedResource2(c->device, b->heap, 0, &desc, static_cast<UINT32>(state), clear,
                                                      __uuidof(ID3D12Resource), reinterpret_cast<void**>(&engine),
                                                      &bound.info, &bound.create, bound.count, bound.layouts);
    if (SUCCEEDED(hr) && !engine) hr = E_UNEXPECTED;
    if (FAILED(hr)) {
        log_line("engine layout: the engine refused the linear image on the backing: %08lx",
                 static_cast<unsigned long>(hr));
        return hr;
    }
    if (std::memcmp(&bound.info, &queried.info, sizeof(bound.info)) ||
        std::memcmp(&bound.create, &queried.create, sizeof(bound.create)) ||
        std::memcmp(bound.layouts, queried.layouts, sizeof(*bound.layouts) * bound.count)) {
        log_line("engine layout: the bound linear image differs from the query (memory %llu/%llu, VkFormat %u/%u)",
                 static_cast<unsigned long long>(bound.info.MemorySize),
                 static_cast<unsigned long long>(queried.info.MemorySize), bound.create.VkFormat,
                 queried.create.VkFormat);
        engine->Release();
        return E_FAIL;
    }
    *out = engine;
    return S_OK;
}

HRESULT place_engine_layout_image_initial(DeviceContext* c, Backing* b, const D3D12_RESOURCE_DESC1& desc,
                                          D3D12DDI_BARRIER_LAYOUT layout, const D3D12DDI_CLEAR_VALUES* clear,
                                          const EngineLayoutImage& queried, ID3D12Resource** out) noexcept {
    *out = nullptr;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    const HRESULT legacy = initial_layout(desc, &layout, &state);
    if (FAILED(legacy)) return legacy;
    return place_engine_layout_image(c, b, desc, state, queried, out, clear_value(desc, clear));
}

// BD-435: D3D11 bind flags carried by an S26R texture record, mapped positively from the DDI resource flags.
uint32_t engine_layout_texture_binds(UINT flags) noexcept {
    uint32_t bind = 0;
    if (flags & D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE) bind |= BC250_SR_BIND_SHADER_RESOURCE;
    if (flags & D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET) bind |= BC250_SR_BIND_RENDER_TARGET;
    if (flags & D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS) bind |= BC250_SR_BIND_UNORDERED_ACCESS;
    return bind;
}

// Copy-only depth formats (without ALLOW_DEPTH_STENCIL) cannot be created as VK_IMAGE_TILING_LINEAR depth images
// on AMD GPUs. Back them in engine layout with the same-width linear color format (R32_FLOAT / R16_UNORM) while
// keeping the original API format in S26R.Format and ResourceRecord::desc.Format.
DXGI_FORMAT engine_layout_storage_format(DXGI_FORMAT format) noexcept {
    switch (format) {
    case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_UNORM;
    default: return format;
    }
}

D3D12_RESOURCE_DESC1 engine_layout_storage_desc(D3D12_RESOURCE_DESC1 desc) noexcept {
    if (!(desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
                        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)))
        desc.Format = engine_layout_storage_format(desc.Format);
    return desc;
}

// BD-435: committed 2D textures with simultaneous access outside the LB7A shared surface envelope that may use the
// ENGINE LAYOUT form (S26R + BC2A, bc250_shared_resource.h). Ordinary private textures (without simultaneous access)
// stay outside this path so games keep OPTIMAL tiling and compression.
bool engine_layout_texture_shape(const DeviceContext* c, const D3D12DDIARG_CREATEHEAP_0001& heap,
                                 const D3D12_RESOURCE_DESC1& desc,
                                 const D3D12DDIARG_CREATERESOURCE_0088& in) noexcept {
    if (!c->identity.known || !c->funcs.QueryLinearImageLayouts || !c->funcs.CreateLinearPlacedResource2) return false;
    if (heap.Flags & (D3D12DDI_HEAP_FLAG_PRIMARY | D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE)) return false;
    if (heap.CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE) return false;
    if (heap.MemoryPool != D3D12DDI_MEMORY_POOL_L1) return false;
    if (!(heap.Flags & category_of(desc))) return false;
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) return false;
    if (!(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS)) return false;
    if (desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER |
                      D3D12_RESOURCE_FLAG_VIDEO_DECODE_REFERENCE_ONLY |
                      D3D12_RESOURCE_FLAG_VIDEO_ENCODE_REFERENCE_ONLY |
                      D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE))
        return false;
    if (engine_layout_storage_format(desc.Format) != desc.Format &&
        (desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)))
        return false;
    if (!desc.Width || desc.Width > BC250_SR_MAX_EDGE || !desc.Height || desc.Height > BC250_SR_MAX_EDGE) return false;
    if (!desc.MipLevels || desc.MipLevels > BC250_SR_MAX_MIPS || !desc.DepthOrArraySize ||
        desc.DepthOrArraySize > BC250_SR_MAX_LAYERS)
        return false;
    if (desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality) return false;
    if (desc.Layout != D3D12_TEXTURE_LAYOUT_UNKNOWN && desc.Layout != D3D12_TEXTURE_LAYOUT_ROW_MAJOR) return false;
    if (desc.Format == DXGI_FORMAT_UNKNOWN || desc.Format != in.Format) return false;
    if (in.NumCastableFormats) return false;
    return true;
}

// The engine's reserved (tiled) resource: no memory until UpdateTileMappings maps heap tiles into it (tiles.cpp).
// The engine refuses a reserved texture when its tiled resources tier is 0; a format it cannot make sparse becomes
// its committed fallback, on which tile mappings are ignored (vkd3d-proton d3d12_resource_create_reserved).
HRESULT reserve(DeviceContext* c, const D3D12_RESOURCE_DESC1& desc, D3D12DDI_BARRIER_LAYOUT layout,
                const D3D12DDI_CLEAR_VALUES* clear, UINT castable_count, const DXGI_FORMAT* castable,
                ID3D12Resource** out) noexcept {
    *out = nullptr;
    const D3D12_RESOURCE_DESC d0 = to_desc0(desc);
    const D3D12_CLEAR_VALUE* cv = clear_value(desc, clear);
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    const HRESULT legacy = initial_layout(desc, &layout, &state);
    if (FAILED(legacy)) return legacy;
    if (legacy == S_OK) {
        if (castable_count) {                           // CreateReservedResource1 takes no castable formats
            log_line("reserved resource: %u castable formats with a legacy initial state: E_NOTIMPL", castable_count);
            return E_NOTIMPL;
        }
        return c->device4->CreateReservedResource1(&d0, state, cv, nullptr, __uuidof(ID3D12Resource),
                                                   reinterpret_cast<void**>(out));
    }
    return c->device10->CreateReservedResource2(&d0, static_cast<D3D12_BARRIER_LAYOUT>(layout), cv, nullptr,
                                                castable_count, castable, __uuidof(ID3D12Resource),
                                                reinterpret_cast<void**>(out));
}

uint64_t clamp_placed_size(const Backing* b, uint64_t offset, uint64_t size) noexcept {
    if (!b) return 0;
    const uint64_t backing_bytes = b->imported ? b->memory.byte_size : b->desc.ByteSize;
    if (offset >= backing_bytes) return 0;
    return std::min(size, backing_bytes - offset);
}

// stored_from is the format the application named, kept when desc stores it (internal.h, StoredFormat).
void construct_resource(ResourceRecord* r, DeviceContext* c, ID3D12Resource* engine, Backing* b, uint64_t offset,
                        const D3D12_RESOURCE_DESC1& desc, D3D12DDI_HRTRESOURCE rt, ResourceKind kind,
                        DXGI_FORMAT stored_from, UINT castable_count = 0, DXGI_FORMAT* castable = nullptr,
                        uint64_t alloc_size = 0, bool acquire_backing = true) noexcept {
    if (b && acquire_backing) backing_acquire(b);       // a reserved resource has none; slab suballoc holds via Slab
    if (!stored_format(stored_from)) stored_from = DXGI_FORMAT_UNKNOWN;
    new (r) ResourceRecord{{Tag::Resource, 0, engine, c}, b, offset, desc, rt, kind, kInitNone, nullptr, nullptr,
                           0, 0, stored_from};
    r->castable_count = castable ? castable_count : 0;  // the record owns castable (copy_castable)
    r->castable = castable;
    r->alloc_size = alloc_size;
    c->live.fetch_add(1);
}

D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY calc_heap_and_resource(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATEHEAP_0001*,
                                                                 const D3D12DDIARG_CREATERESOURCE_0088*,
                                                                 D3D12DDI_HPROTECTEDRESOURCESESSION_0030) {
    return {sizeof(HeapRecord), sizeof(ResourceRecord)};
}

void log_untiled_reserved(DeviceContext* c, const D3D12_RESOURCE_DESC1& desc, HRESULT result) noexcept;

HRESULT create_heap_and_resource(DeviceContext* c, const D3D12DDIARG_CREATEHEAP_0001* heap_desc, D3D12DDI_HHEAP hheap,
                                 D3D12DDI_HRTRESOURCE rt, const D3D12DDIARG_CREATERESOURCE_0088* res_desc,
                                 const D3D12DDI_CLEAR_VALUES* clear, D3D12DDI_HRESOURCE hres) noexcept {
    D3D12_RESOURCE_DESC1 desc{};
    if (res_desc) {
        if (!hres.pDrvPrivate) return E_INVALIDARG;
        HRESULT hr = to_api_desc(c, *res_desc, desc);
        if (FAILED(hr)) return hr;
        if (res_desc->NumCastableFormats && !res_desc->pCastableFormats) return E_INVALIDARG;
        if (cross_adapter::create_refused(desc.Dimension, desc.Layout, desc.Flags)) {
            log_refusal("cross-adapter: a texture with CROSS_ADAPTER (type %u, %llux%u, mips %u, format %u, layout %u, "
                        "flags 0x%x) is tier 2, which this driver does not offer; create refused",
                        static_cast<unsigned>(res_desc->ResourceType), static_cast<unsigned long long>(res_desc->Width),
                        res_desc->Height, static_cast<unsigned>(res_desc->MipLevels),
                        static_cast<unsigned>(res_desc->Format), static_cast<unsigned>(res_desc->Layout),
                        static_cast<unsigned>(res_desc->Flags));
            return E_INVALIDARG;
        }
    }
    const bool xa_row_major = res_desc && cross_adapter::is_row_major_2d(desc.Dimension, desc.Layout, desc.Flags);
    const bool xa_std_swz = res_desc && cross_adapter::is_std_swizzle(desc.Dimension, desc.Layout, desc.Flags);
    const auto place_xa_buffer = [&](Backing* b, uint64_t off, uint64_t bytes, bool allow_uav,
                                     ID3D12Resource** out) noexcept -> HRESULT {
        *out = nullptr;
        D3D12_RESOURCE_DESC1 buf{};
        buf.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buf.Alignment = 0;
        buf.Width = bytes;
        buf.Height = 1;
        buf.DepthOrArraySize = 1;
        buf.MipLevels = 1;
        buf.Format = DXGI_FORMAT_UNKNOWN;
        buf.SampleDesc = {1, 0};
        buf.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        buf.Flags = allow_uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
        const HRESULT hr = c->device8->CreatePlacedResource1(b->heap, off, &buf, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                             __uuidof(ID3D12Resource), reinterpret_cast<void**>(out));
        return SUCCEEDED(hr) && !*out ? E_UNEXPECTED : hr;
    };
    // The record's copy of the castable formats, made first: a failed copy fails the create before any engine object
    // or backing reference exists. The guard frees it on every return that does not hand it to construct_resource.
    struct CastableCopy {
        DXGI_FORMAT* formats = nullptr;
        ~CastableCopy() { free_castable(formats); }
        DXGI_FORMAT* take() noexcept { DXGI_FORMAT* f = formats; formats = nullptr; return f; }
    } owned;
    if (res_desc) {
        const HRESULT copied = copy_castable(res_desc->NumCastableFormats, res_desc->pCastableFormats, &owned.formats);
        if (FAILED(copied)) return copied;
    }
    if (!heap_desc) {
        // Placed: the base resource names the heap memory.
        if (!res_desc) return E_INVALIDARG;
        auto* base = record_of<ResourceRecord>(res_desc->ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate,
                                               Tag::Resource, c);
        if (!base) {
            if (res_desc->ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate || hheap.pDrvPrivate)
                return E_INVALIDARG;
            // Reserved: no heap and no base resource (engine-ddi.h, "Reserved resources"). No memory is allocated.
            // Tight ROW_MAJOR reserved buffers are valid. Swizzled tight layouts
            // have already been rejected by to_api_desc; the engine owns sparse sizing.
            struct ReserveCall {
                DeviceContext* c;
                const D3D12_RESOURCE_DESC1* desc;
                D3D12DDI_BARRIER_LAYOUT layout;
                const D3D12DDI_CLEAR_VALUES* clear;
                UINT castable_count;
                const DXGI_FORMAT* castable;
                ID3D12Resource** out;
                static HRESULT APIENTRY run(void* ctx) {
                    auto* call = static_cast<ReserveCall*>(ctx);
                    return reserve(call->c, *call->desc, call->layout, call->clear, call->castable_count,
                                   call->castable, call->out);
                }
            };
            ID3D12Resource* engine = nullptr;
            ReserveCall call{c, &desc, res_desc->InitialBarrierLayout, clear, res_desc->NumCastableFormats,
                             res_desc->pCastableFormats, &engine};
            InternalCapturedAllocation reserved_allocs[kMaxCapturedAllocations]{};
            uint32_t reserved_alloc_count = 0;
            HRESULT hr = capture_internal_allocations(c, ReserveCall::run, &call, reserved_allocs,
                                                      kMaxCapturedAllocations, &reserved_alloc_count);
            log_untiled_reserved(c, desc, hr);
            if (FAILED(hr)) return hr;
            uint64_t reserved_size = 0;
            if (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
                const D3D12_RESOURCE_ALLOCATION_INFO info =
                    engine_allocation_info(c, desc, desc.Alignment, res_desc->NumCastableFormats,
                                           res_desc->pCastableFormats);
                if (info.SizeInBytes != UINT64_MAX && info.SizeInBytes > 0) {
                    reserved_size = info.SizeInBytes;
                } else if (desc.Width > 0 && desc.Width <= UINT64_MAX - 65535ull) {
                    reserved_size = (desc.Width + 65535ull) & ~65535ull;
                }
            }
            auto* record = static_cast<ResourceRecord*>(hres.pDrvPrivate);
            construct_resource(record, c, engine, nullptr, 0, desc, rt,
                               ResourceKind::Reserved, res_desc->Format, res_desc->NumCastableFormats, owned.take(),
                               reserved_size);
            record->reserved_alloc_count = reserved_alloc_count;
            for (uint32_t i = 0; i < reserved_alloc_count; ++i) record->reserved_allocs[i] = reserved_allocs[i];
            return S_OK;
        }
        if (!base->backing) return E_INVALIDARG;        // a reserved resource names no heap memory
        if (base->slab_alloc || base->backing->slab) {
            log_line("placed: the base is a slab-suballocated committed resource");
            return E_INVALIDARG;
        }
        if (base->backing->linear || base->backing->engine_layout) {
            log_line("placed: the base is a linear surface, its memory holds that image alone");
            return E_INVALIDARG;
        }
        // An opened resource's memory is borrowed and holds the creator's resource alone unless the opened heap
        // explicitly admits placed resources (ExistingHeap or cross-adapter heap).
        if (base->backing->adopted && !base->backing->placeable) {
            log_line("placed: the base is an opened shared resource, its memory holds that resource alone");
            return E_INVALIDARG;
        }
        const uint64_t offset = base->offset + res_desc->ReuseBufferGPUVA.BaseAddress.UMD.Offset;
        if (offset < base->offset) return E_INVALIDARG;
        ID3D12Resource* engine = nullptr;
        if (xa_row_major) {
            cross_adapter::RowMajorLayout rm{};
            if (!cross_adapter::compute_row_major_2d(desc, res_desc->pRowMajorLayout, &rm)) return E_INVALIDARG;
            if (!(base->backing->desc.Flags & category_of(desc))) return E_INVALIDARG;
            if ((offset % D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT) != 0 || offset > base->backing->desc.ByteSize ||
                rm.alloc_size > base->backing->desc.ByteSize - offset)
                return E_INVALIDARG;
            const HRESULT hr = place_xa_buffer(base->backing, offset, rm.alloc_size, false, &engine);
            if (FAILED(hr)) return hr;
            auto* record = static_cast<ResourceRecord*>(hres.pDrvPrivate);
            construct_resource(record, c, engine, base->backing, offset, desc, rt, ResourceKind::Placed,
                               res_desc->Format, res_desc->NumCastableFormats, owned.take(),
                               clamp_placed_size(base->backing, offset, rm.alloc_size));
            record->xa_emulation = static_cast<uint32_t>(cross_adapter::Emulation::RowMajor2D);
            record->xa_row_pitch = rm.row_pitch;
            record->xa_alloc_size = rm.alloc_size;
            return S_OK;
        }
        if (xa_std_swz) {
            uint64_t total_size = 0;
            if (!cross_adapter::std_swizzle_layout(desc, 0, nullptr, &total_size)) return E_INVALIDARG;
            if (!(base->backing->desc.Flags & category_of(desc))) return E_INVALIDARG;
            if ((offset % D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT) != 0 || offset > base->backing->desc.ByteSize ||
                total_size > base->backing->desc.ByteSize - offset)
                return E_INVALIDARG;
            const HRESULT hr = place_xa_buffer(base->backing, offset, total_size, true, &engine);
            if (FAILED(hr)) return hr;
            auto* record = static_cast<ResourceRecord*>(hres.pDrvPrivate);
            construct_resource(record, c, engine, base->backing, offset, desc, rt, ResourceKind::Placed,
                               res_desc->Format, res_desc->NumCastableFormats, owned.take(),
                               clamp_placed_size(base->backing, offset, total_size));
            record->xa_emulation = static_cast<uint32_t>(cross_adapter::Emulation::StdSwizzle64KB);
            record->xa_alloc_size = total_size;
            return S_OK;
        }
        if (base->backing->adopted && base->backing->placeable &&
            base->backing->desc.MemoryPool == D3D12DDI_MEMORY_POOL_L0 &&
            desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
            if (!(base->backing->desc.Flags & D3D12DDI_HEAP_FLAG_BUFFERS)) return E_INVALIDARG;
            const uint64_t req_align =
                tight::enabled(desc) ? std::max<uint64_t>(desc.Alignment, 4096)
                                     : uint64_t{D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT};
            if (!desc.Width || (offset % req_align) != 0 || offset > base->backing->desc.ByteSize ||
                desc.Width > base->backing->desc.ByteSize - offset)
                return E_INVALIDARG;
            D3D12_RESOURCE_DESC1 engine_desc = desc;
            engine_desc.Alignment = 0;
            engine_desc.Flags = cross_adapter::engine_create_flags(desc.Dimension, desc.Flags);
            const HRESULT hr = c->device8->CreatePlacedResource1(
                base->backing->heap, offset, &engine_desc, D3D12_RESOURCE_STATE_COMMON, nullptr,
                __uuidof(ID3D12Resource), reinterpret_cast<void**>(&engine));
            if (FAILED(hr)) return hr;
            if (!engine) return E_UNEXPECTED;
            construct_resource(static_cast<ResourceRecord*>(hres.pDrvPrivate), c, engine, base->backing, offset, desc,
                               rt, ResourceKind::Placed, res_desc->Format, res_desc->NumCastableFormats, owned.take(),
                               clamp_placed_size(base->backing, offset, desc.Width));
            return S_OK;
        }
        uint64_t placed_size = 0;
        HRESULT hr = place(c, base->backing, offset, desc, res_desc->InitialBarrierLayout, clear,
                           res_desc->NumCastableFormats, res_desc->pCastableFormats, &engine, &placed_size);
        if (FAILED(hr)) return hr;
        construct_resource(static_cast<ResourceRecord*>(hres.pDrvPrivate), c, engine, base->backing, offset, desc, rt,
                           ResourceKind::Placed, res_desc->Format, res_desc->NumCastableFormats, owned.take(),
                           clamp_placed_size(base->backing, offset, placed_size));
        return S_OK;
    }
    if (!hheap.pDrvPrivate) return E_INVALIDARG;
    // The heap description as engine-ddi uses it from here on: a copy, so that a ByteSize of kSizeOfResource can be
    // replaced by a size. Neither the memory request nor the engine ever sees kSizeOfResource.
    D3D12DDIARG_CREATEHEAP_0001 sized = *heap_desc;
    heap_desc = &sized;
    uint64_t need = 0, align = 0;
    LinearSurface surface{};
    EngineLayoutImage engine_queried;
    BC250_SHARED_RESOURCE engine_record{};
    bool engine_layout = false;
    cross_adapter::RowMajorLayout xa_rm{};
    const bool xa_emulated = xa_row_major || xa_std_swz;
    // The linear primary: a failure of the query fails the create, no other tiling takes its place.
    bool linear = res_desc && !xa_emulated && c->mode == MemoryMode::RuntimeBacked &&
                  (sized.Flags & D3D12DDI_HEAP_FLAG_PRIMARY) &&
                  sized.CPUPageProperty == D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE &&
                  linear_surface_shape(desc, *res_desc, composed_format(desc.Format));
    // BD-075, BD-217: allow the shell to select shared-capable storage for this
    // envelope. The first request has no linear layout; kShareRequired asks for it.
    const bool shareable = res_desc && !linear && !xa_emulated && c->mode == MemoryMode::RuntimeBacked &&
                           shared_surface_shape(sized, desc, *res_desc);
    // BD-435: a simultaneous-access 2D texture outside the LB7A shared surface envelope uses the ENGINE LAYOUT form
    // (S26R + BC2A, BD-373) when the engine has a linear image for it (ABI 1.11 V15) and the device identity is known.
    // A shape the engine cannot make linear (for example a block-compressed format) falls back to the ordinary
    // OPTIMAL create and logs the hint line below.
    if (res_desc && !linear && !shareable && !xa_emulated && c->mode == MemoryMode::RuntimeBacked && sized.ByteSize &&
        engine_layout_texture_shape(c, sized, desc, *res_desc)) {
        const D3D12_RESOURCE_DESC1 d = linear_desc(desc);
        const D3D12_RESOURCE_DESC1 storage = engine_layout_storage_desc(d);
        EngineLinearImage image{};
        if (SUCCEEDED(query_engine_layout_image(c, storage, &engine_queried, &image)) &&
            creator_texture_record(d, engine_layout_texture_binds(res_desc->Flags), c->identity, image,
                                   &engine_record)) {
            const uint64_t el_align = std::max<uint64_t>(kLinearPage, engine_queried.info.MemoryAlignment);
            if (el_align <= BC250_SHARED_RESOURCE_MAX_ALIGNMENT &&
                engine_queried.info.MemorySize <= BC250_SR_MEMORY_MAX) {
                const uint64_t el_need = (engine_queried.info.MemorySize + el_align - 1) & ~(el_align - 1);
                if (el_need >= engine_queried.info.MemorySize && el_need <= BC250_SR_MEMORY_MAX) {
                    engine_layout = true;
                    need = el_need;
                    align = el_align;
                }
            }
        }
    }
    // BD-408: the DDI does not say that a create is shared, so a shared texture outside both envelopes gets an
    // ordinary allocation with no record, and only its open fails, in this process or in another one. The closest
    // signal the DDI gives is simultaneous access: the D3D12 translation layer (D3D9On12, D3D11On12) asks for it on
    // every shared resource it creates (D3D12TranslationLayer Resource.cpp, the compatibility create). Such a
    // texture outside both envelopes gets one line, under the refusal budget, so that the next unshareable shape is
    // visible at its create. The line is a hint, not a refusal: the create continues unchanged.
    if (res_desc && !linear && !shareable && !engine_layout && !xa_emulated && c->mode == MemoryMode::RuntimeBacked &&
        desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
        (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS))
        log_refusal("shared surface: a texture with simultaneous access is outside the shared surface envelope; if it "
                    "is shared, no opener can read it (format %d, %llux%u, %u mips, %u slices, %u samples, %u castable "
                    "formats, heap pool %u, cpu page %u, heap flags 0x%x)",
                    static_cast<int>(desc.Format), static_cast<unsigned long long>(desc.Width), desc.Height,
                    static_cast<unsigned>(desc.MipLevels), static_cast<unsigned>(desc.DepthOrArraySize),
                    desc.SampleDesc.Count, res_desc->NumCastableFormats, static_cast<unsigned>(sized.MemoryPool),
                    static_cast<unsigned>(sized.CPUPageProperty), static_cast<unsigned>(sized.Flags));
    if (res_desc) {
        if (!(sized.Flags & category_of(desc))) return E_INVALIDARG;
        if (xa_row_major) {
            if (!cross_adapter::compute_row_major_2d(desc, res_desc->pRowMajorLayout, &xa_rm)) return E_INVALIDARG;
            need = xa_rm.alloc_size;
            align = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
        } else if (xa_std_swz) {
            if (!cross_adapter::std_swizzle_layout(desc, 0, nullptr, &need)) return E_INVALIDARG;
            align = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
        } else if (linear) {
            const HRESULT query = query_linear_surface(c, desc, &surface);
            if (FAILED(query)) return query;
            need = surface.backing_size;
            align = surface.info.MemoryAlignment;
            if (sized.ByteSize != kSizeOfResource && sized.ByteSize < need)
                log_line("linear surface: the heap has %llu bytes, the surface needs %llu",
                         static_cast<unsigned long long>(sized.ByteSize), static_cast<unsigned long long>(need));
        } else if (engine_layout) {
            // The runtime sized the heap from the tiled query, so the heap becomes this linear image's backing,
            // exactly as a shared surface retry does.
            sized.ByteSize = need;
            sized.Alignment = 0;
        } else {
            // A heap alignment below the default is the small placement alignment the resource was granted: its
            // size is the one for that alignment (a 16 KB texture in a 16 KB heap), and place() picks it again.
            D3D12_RESOURCE_DESC d0 = to_desc0(desc);
            if (sized.Alignment && sized.Alignment < D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT)
                d0.Alignment = sized.Alignment;
#if defined(D3D12DDI_BUILD_VERSION_0119)
            const bool implicit_tight = tight::enabled(desc) && (sized.Flags & D3D12DDI_HEAP_FLAG_0115_IMPLICIT);
            if (implicit_tight) d0.Alignment = std::max<UINT64>(d0.Alignment, 4096);
#endif
            D3D12_RESOURCE_ALLOCATION_INFO info = engine_allocation_info(
                c, desc, d0.Alignment, res_desc->NumCastableFormats, res_desc->pCastableFormats);
            if (info.SizeInBytes == UINT64_MAX && d0.Alignment && !tight::enabled(desc)) {
                d0.Alignment = 0;
                info = engine_allocation_info(c, desc, 0, res_desc->NumCastableFormats, res_desc->pCastableFormats);
            }
            if (info.SizeInBytes == UINT64_MAX || !info.SizeInBytes) return E_INVALIDARG;
            desc.Alignment = d0.Alignment;              // the image is placed with the alignment its memory has
            need = info.SizeInBytes;
            align = info.Alignment;
#if defined(D3D12DDI_BUILD_VERSION_0119)
            // A new backing is a VidMM allocation even before 0115 can identify an implicit heap.
            // Its resource data remains Width bytes; its storage must cover whole 4 KiB pages.
            if (tight::enabled(desc)) {
                if (need > UINT64_MAX - 4095) return E_INVALIDARG;
                need = (need + 4095) & ~UINT64(4095);
                align = std::max<UINT64>(align, 4096);
            }
#endif
        }
        if (sized.ByteSize == kSizeOfResource) {
            sized.ByteSize = need;                      // committed: the heap is as large as its one resource
            log_line("heap: ByteSize left to the resource, %llu bytes", static_cast<unsigned long long>(need));
        }
        if (sized.ByteSize < need) return E_INVALIDARG;
        if (linear) {
            // The heap is the surface: as large as the memory asked of the shell, whatever the runtime gave
            // beyond it, and with the default heap alignment, whatever alignment the runtime handed back.
            if (sized.ByteSize != need || sized.Alignment)
                log_line("linear surface: heap of %llu bytes aligned to %llu becomes %llu bytes, default alignment",
                         static_cast<unsigned long long>(sized.ByteSize),
                         static_cast<unsigned long long>(sized.Alignment), static_cast<unsigned long long>(need));
            sized.ByteSize = need;
            sized.Alignment = 0;
        }
    } else if (sized.ByteSize == kSizeOfResource) {
        log_line("heap: ByteSize left to a resource, but the heap has none");
        return E_INVALIDARG;
    }
    // The heap holds its one linear image at offset 0 and nothing beside it: the engine is told the image's
    // category alone, whatever else the runtime's flags allow. The shell still sees the runtime's. A shared create
    // calls this after its retry, so the lambda exists instead of a second copy of the three lines.
    const auto narrow_heap_to_image = [&](D3D12_HEAP_DESC& hd) noexcept {
        const uint32_t category = category_of(desc);
        hd.Flags = D3D12_HEAP_FLAG_NONE;
        if (category != D3D12DDI_HEAP_FLAG_BUFFERS) hd.Flags |= D3D12_HEAP_FLAG_DENY_BUFFERS;
        if (category != D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES) hd.Flags |= D3D12_HEAP_FLAG_DENY_RT_DS_TEXTURES;
        if (category != D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) hd.Flags |= D3D12_HEAP_FLAG_DENY_NON_RT_DS_TEXTURES;
    };
    D3D12_HEAP_DESC hd{};
    HRESULT hr = heap_desc_of(sized, hd);
    if (FAILED(hr)) return hr;
    if (linear || engine_layout) narrow_heap_to_image(hd);
    if (xa_emulated) {
        // Dedicated cross-adapter emulated textures are backed by a single placed BUFFER on this heap.
        hd.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
    } else if (!res_desc && (sized.Flags & D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE) &&
               (hd.Flags & D3D12_HEAP_FLAG_DENY_BUFFERS)) {
        // Standalone cross-adapter heaps must allow placed BUFFERs even when the runtime advertised
        // NON_RT_DS_TEXTURES; clear all three deny bits rather than leaving a single invalid deny bit.
        hd.Flags &= ~(D3D12_HEAP_FLAG_DENY_BUFFERS | D3D12_HEAP_FLAG_DENY_RT_DS_TEXTURES |
                      D3D12_HEAP_FLAG_DENY_NON_RT_DS_TEXTURES);
    }

    // Wave 9B: suballocate eligible private GPU-only committed resources <= 2 MiB inside 16 MiB 2 MiB-aligned slabs.
    // On slab acquisition, placement fit, or init-pin failure (e.g. VRAM near exhaustion or concurrent slab eviction),
    // fall through cleanly to the dedicated allocation path below so low-memory workloads and edge cases still succeed.
    if (res_desc && slab_pool_eligible(c, sized, desc, linear, shareable, engine_layout, xa_emulated, need, align)) {
        const uint64_t sub_need = std::max(need, sized.ByteSize);
        const uint64_t sub_align = std::max<uint64_t>(kSlabGranularity, std::max<uint64_t>(align, sized.Alignment));
        SlabSuballoc* sa = nullptr;
        bool dirty = false;
        if (SUCCEEDED(slab_pool_acquire(c, sub_need, sub_align, &sa, &dirty))) {
            D3D12_RESOURCE_DESC1 slab_desc = desc;
            ID3D12Resource* engine = nullptr;
            uint64_t placed_size = 0;
            const HRESULT place_hr =
                place(c, sa->slab->backing, sa->offset, slab_desc, res_desc->InitialBarrierLayout, clear,
                      res_desc->NumCastableFormats, res_desc->pCastableFormats, &engine, &placed_size);
            const bool is_rt_ds =
                slab_desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER &&
                (slab_desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) != 0;
            const bool fits_suballoc = SUCCEEDED(place_hr) && engine && placed_size <= sa->size;
            const bool pinned_ok = fits_suballoc && (!(is_rt_ds || dirty) || slab_suballoc_pin_init(sa));
            if (!pinned_ok) {
                if (engine) engine->Release();
                slab_suballoc_abort(sa);
                c->slab_pool->fallback_creates.fetch_add(1, std::memory_order_relaxed);
            } else {
                desc = slab_desc;
                sa->slab->backing->heap->AddRef();
                new (hheap.pDrvPrivate) HeapRecord{{Tag::Heap, 0, sa->slab->backing->heap, c}, sa->slab->backing, sa};
                c->live.fetch_add(1);
                auto* record = static_cast<ResourceRecord*>(hres.pDrvPrivate);
                construct_resource(record, c, engine, sa->slab->backing, sa->offset, desc, rt, ResourceKind::Committed,
                                   res_desc->Format, res_desc->NumCastableFormats, owned.take(), sa->size, false);
                record->slab_alloc = sa;
                record->slab_clear_buf = sa->slab->clear_buf;
                if (is_rt_ds || dirty)
                    queue_initialization(c, record, res_desc->InitialBarrierLayout, is_rt_ds, dirty);
                return S_OK;
            }
        }
    }

    ID3D12Heap* heap = nullptr;
    ImportedMemory memory{};
    bool imported = false;
    if (c->mode == MemoryMode::RuntimeBacked) {
        if (c->lost()) return DXGI_ERROR_DEVICE_REMOVED;
        // One request, filled from the heap description as it stands and from the surface when there is one.
        const auto build_request = [&](bool share) noexcept {
            MemoryRequest request{};
            request.size = sizeof(MemoryRequest);
            request.flags = (res_desc ? kMemoryDedicated : 0u) |
                            ((sized.Flags & D3D12DDI_HEAP_FLAG_PRIMARY) ? kMemoryPrimary : 0u) |
                            (share ? kMemoryShareable : 0u) |
                            (xa_emulated ? kMemoryCrossAdapter : 0u);
            request.rt_owner = rt;
            request.heap = heap_desc;
            request.resource = res_desc;
            request.byte_size = sized.ByteSize;
            request.alignment = std::max<uint64_t>(align, sized.Alignment);
            request.memory_type_bits = 0;               // engine-ddi.h, MemoryRequest: the engine checks the type
            if (linear) {
                request.flags |= kMemoryLinearSurface;
                request.alignment = align;
                request.memory_type_bits = surface.info.MemoryTypeBits;
                request.surface_row_pitch = static_cast<uint32_t>(surface.info.RowPitch);
                request.surface_layout_size = surface.info.LayoutSize;
            } else if (engine_layout) {
                request.flags = kMemoryDedicated | kMemoryEngineLayout;
                request.alignment = align;
                request.memory_type_bits = engine_queried.info.MemoryTypeBits;
                request.engine_layout_record = &engine_record;
                request.engine_layout_bytes = sizeof(engine_record);
            } else if (xa_emulated) {
                request.surface_row_pitch = xa_row_major ? xa_rm.row_pitch : 0u;
                request.surface_layout_size = need;
            }
            return request;
        };
        MemoryRequest request = build_request(shareable);
        hr = import_memory(c, request, &memory);
        if (hr == kShareRequired) {
            // BD-075, BD-217: the shell requests a shared-capable surface before
            // allocating. Obtain the actual linear layout before the retry.
            const HRESULT query = query_linear_surface(c, desc, &surface);
            if (FAILED(query)) {
                log_line("shared surface: the shell requested LB7A but the engine has no linear image "
                         "for this description: %08lx",
                         static_cast<unsigned long>(query));
                return query;
            }
            linear = true;
            need = surface.backing_size;
            align = surface.info.MemoryAlignment;
            // The runtime sized the heap from the tiled answer, so its ByteSize is not compared with the linear
            // need: the heap becomes the surface, exactly as a linear primary's does.
            // Keep the representation choice observable, including private
            // textures inside the shared-capable envelope.
            // It goes to the debugger channel with no trace build, under the refusal budget, and it is counted
            // here so that a trial and a game can both be asked how many retries happened (BD-075 review).
            shared_retries.fetch_add(1, std::memory_order_relaxed);
            log_refusal("shared surface: the shell requested a shareable surface; retrying as a shared "
                        "linear surface (format %d, %llux%u, heap of %llu bytes aligned to %llu becomes %llu bytes, "
                        "default alignment, pitch %llu)",
                        static_cast<int>(desc.Format), static_cast<unsigned long long>(desc.Width), desc.Height,
                        static_cast<unsigned long long>(sized.ByteSize),
                        static_cast<unsigned long long>(sized.Alignment), static_cast<unsigned long long>(need),
                        static_cast<unsigned long long>(surface.info.RowPitch));
            sized.ByteSize = need;
            sized.Alignment = 0;
            hd = D3D12_HEAP_DESC{};
            hr = heap_desc_of(sized, hd);
            if (FAILED(hr)) return hr;
            narrow_heap_to_image(hd);
            request = build_request(true);
            hr = import_memory(c, request, &memory);
        }
        if (FAILED(hr)) {
            // BD-101. The code this slot reports to the runtime is clamped to E_OUTOFMEMORY, because a create
            // function of a user-mode display driver is in the AllowOutOfMemory category and the runtime treats
            // every other code as a critical driver failure: it removes the application's device and sets the
            // removed reason to DXGI_ERROR_DRIVER_INTERNAL_ERROR (windows-driver-docs display
            // handling-errors.md; measured on this slot in BD-075, where E_NOTIMPL cost the device in all 13
            // shared-resource cells). Passing an argument refusal through as E_INVALIDARG would therefore turn
            // a failed create into a lost device, which is worse than the wrong code. The line says which of the
            // two this was (memory_refusal_text), for the request the shell refused; the shell's own "heap import
            // refused" line of the same call names the stage that declined.
            char text[400];
            memory_refusal_text(text, sizeof(text), hr, request);
            log_refusal("%s", text);
            return hr;
        }
        hr = engine_heap_from_memory(c, hd, memory, &heap);
        if (FAILED(hr)) {
            log_line("heap: the engine refused the heap over the supplied memory: %08lx (heap flags %x, %llu bytes, "
                     "alignment %llu, memory of %llu bytes, type %u)",
                     static_cast<unsigned long>(hr), static_cast<unsigned>(hd.Flags),
                     static_cast<unsigned long long>(hd.SizeInBytes), static_cast<unsigned long long>(hd.Alignment),
                     static_cast<unsigned long long>(memory.byte_size), memory.memory_type_index);
            // Nothing uses the memory yet: hand it straight back (engine-ddi.h, exactly once).
            ReleasePayload payload{{nullptr, nullptr}, true, memory, 0};
            run_release(c->hooks, payload);
            return hr;
        }
        imported = true;
    } else {
        if (align > 64 * 1024 && !hd.Alignment) hd.Alignment = align;
        hr = c->device->CreateHeap(&hd, __uuidof(ID3D12Heap), reinterpret_cast<void**>(&heap));
        if (FAILED(hr)) return hr;
    }

    Backing* b = new_backing(c, *heap_desc, heap);
    if (!b) {
        ReleasePayload payload{{heap, nullptr}, imported, memory, 0};
        run_release(c->hooks, payload);
        return E_OUTOFMEMORY;
    }
    b->imported = imported;
    b->memory = memory;
    b->dedicated = res_desc != nullptr;
    b->linear = linear;
    b->engine_layout = engine_layout;

    ID3D12Resource* engine = nullptr;
    if (res_desc) {
        if (xa_emulated) {
            hr = place_xa_buffer(b, 0, need, xa_std_swz, &engine);
        } else {
            hr = linear ? place_linear(c, b, desc, res_desc->InitialBarrierLayout, clear, surface, &engine)
                 : engine_layout
                     ? place_engine_layout_image_initial(c, b, engine_layout_storage_desc(linear_desc(desc)),
                                                         res_desc->InitialBarrierLayout, clear, engine_queried, &engine)
                     : place(c, b, 0, desc, res_desc->InitialBarrierLayout, clear, res_desc->NumCastableFormats,
                             res_desc->pCastableFormats, &engine);
        }
        if (FAILED(hr)) {
            backing_release(b);
            return hr;
        }
    }
    heap->AddRef();
    new (hheap.pDrvPrivate) HeapRecord{{Tag::Heap, 0, heap, c}, b};
    c->live.fetch_add(1);
    if (res_desc) {
        auto* record = static_cast<ResourceRecord*>(hres.pDrvPrivate);
        construct_resource(record, c, engine, b, 0, desc, rt, ResourceKind::Committed, res_desc->Format,
                           res_desc->NumCastableFormats, owned.take(),
                           b->imported ? b->memory.byte_size : b->desc.ByteSize);
        if (linear) {
            record->linear_row_pitch = static_cast<uint32_t>(surface.info.RowPitch);
            record->linear_size = surface.backing_size;
        } else if (engine_layout) {
            record->engine_layout_depth_as_color = engine_layout_storage_format(desc.Format) != desc.Format;
        } else if (xa_row_major) {
            record->xa_emulation = static_cast<uint32_t>(cross_adapter::Emulation::RowMajor2D);
            record->xa_row_pitch = xa_rm.row_pitch;
            record->xa_alloc_size = xa_rm.alloc_size;
        } else if (xa_std_swz) {
            record->xa_emulation = static_cast<uint32_t>(cross_adapter::Emulation::StdSwizzle64KB);
            record->xa_alloc_size = need;
        }
        // A committed render target or depth-stencil texture starts in VK_IMAGE_LAYOUT_UNDEFINED: engine-ddi
        // discards it and transitions it to its initial state before any work of the device runs (queue.cpp,
        // INTEGRATION.md "Committed render targets").
        if (!xa_emulated && desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER &&
            (desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)))
            queue_initialization(c, record, res_desc->InitialBarrierLayout);
    }
    return S_OK;
}

HRESULT APIENTRY create_heap_and_resource_slot(D3D12DDI_HDEVICE device, const D3D12DDIARG_CREATEHEAP_0001* heap_desc,
                                               D3D12DDI_HHEAP hheap, D3D12DDI_HRTRESOURCE rt,
                                               const D3D12DDIARG_CREATERESOURCE_0088* res_desc,
                                               const D3D12DDI_CLEAR_VALUES* clear,
                                               D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session, D3D12DDI_HRESOURCE hres) {
    DeviceContext* c = resolve(device);
    HRESULT hr = E_INVALIDARG;
    if (c) {
        c->retire_at_resource();
        if (session.pDrvPrivate) {                      // protected resource sessions
            log_line("CreateHeapAndResource: protected resource session given: not implemented");
            hr = E_NOTIMPL;
        } else {
            hr = create_heap_and_resource(c, heap_desc, hheap, rt, res_desc, clear, hres);
        }
    }
    if (FAILED(hr)) {
        // A create DDI may only report E_OUTOFMEMORY or D3DDDIERR_DEVICEREMOVED (engine-ddi.h,
        // admitted_create_failure): the refusal below is the driver's answer, not a reason for the runtime to
        // remove the application's device. BD-075. Both codes are on the one line, because a refused create is
        // now survivable: an application may probe by creating and tolerating failure, and the debugger channel
        // costs a raised-and-swallowed exception per line.
        const HRESULT admitted = admitted_create_failure(hr);
        // The call's shape (which of heap only, committed, placed or reserved) and both descriptions: which
        // shape the runtime uses for which API call is otherwise unlogged (engine-ddi.h).
        const D3D12DDIARG_CREATEHEAP_0001 h = heap_desc ? *heap_desc : D3D12DDIARG_CREATEHEAP_0001{};
        const D3D12DDIARG_CREATERESOURCE_0088* r = res_desc;
        log_refusal("CreateHeapAndResource: %08lx reported as %08lx; heap description %s (%llu bytes, "
                    "alignment %llu, flags 0x%x, "
                    "pool %u, cpu page %u), heap handle %s; resource description %s (type %u, %llux%u, depth %u, "
                    "mips %u, format %u, samples %u, layout %u, flags 0x%x, castable %u), base resource %s, "
                    "offset %llu",
                    static_cast<unsigned long>(hr), static_cast<unsigned long>(admitted),
                    heap_desc ? "given" : "none",
                    static_cast<unsigned long long>(h.ByteSize), static_cast<unsigned long long>(h.Alignment),
                    static_cast<unsigned>(h.Flags), static_cast<unsigned>(h.MemoryPool),
                    static_cast<unsigned>(h.CPUPageProperty), hheap.pDrvPrivate ? "given" : "none",
                    r ? "given" : "none", r ? static_cast<unsigned>(r->ResourceType) : 0u,
                    r ? static_cast<unsigned long long>(r->Width) : 0ull, r ? r->Height : 0u,
                    r ? static_cast<unsigned>(r->DepthOrArraySize) : 0u, r ? static_cast<unsigned>(r->MipLevels) : 0u,
                    r ? static_cast<unsigned>(r->Format) : 0u, r ? r->SampleDesc.Count : 0u,
                    r ? static_cast<unsigned>(r->Layout) : 0u, r ? static_cast<unsigned>(r->Flags) : 0u,
                    r ? r->NumCastableFormats : 0u,
                    r && r->ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate ? "given" : "none",
                    r ? static_cast<unsigned long long>(r->ReuseBufferGPUVA.BaseAddress.UMD.Offset) : 0ull);
        return admitted;
    }
    return hr;
}

// ---- D64, D65: OpenSharedHandle of a heap or a resource ----------------------------------------------------------
// BD-075. An opened shared resource is the same thing a shared create makes: a linear 2D image of a COMPOSED
// format at offset 0 of memory a reader outside the engine reads by row pitch. What differs is the ownership of the
// allocation: the runtime opened it, so the shell adopts it (ShellHooks::adopt_memory) and never deallocates it.
// D3D12DDIARG_OPENHEAP_0003 carries no resource description at all, so the two private-data records are the only
// source there is, and they are decoded by the one reader in driver/contract/bc250_shared_surface.h that the D3D11
// shell uses as well. The runtime keeps its own copy of the description for the application's GetDesc; this code
// has to agree with it, not supply it.
// Still refused, each with E_OUTOFMEMORY and a line naming the step that declined: a shared heap with no resource
// (nothing to place and no description to decode), a placed resource on such a heap, anything but exactly one
// allocation, a record the shared decoder declines, and a record whose pitch or size this engine's linear image of
// the same description disagrees with.
// BD-373: a resource record with the S26R magic is the other wire form, ENGINE LAYOUT (open_engine_layout below):
// a buffer or a LINEAR texture of the engine (ABI 1.11, V15) is opened over the adopted allocation.
// Calc answers the private sizes the open constructs, the same records a create builds, so a runtime that calls
// Calc and then Open sees one shape.
D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY calc_opened_heap_and_resource(D3D12DDI_HDEVICE,
                                                                       const D3D12DDIARG_OPENHEAP_0003*,
                                                                       D3D12DDI_HPROTECTEDRESOURCESESSION_0030) {
    return {sizeof(HeapRecord), sizeof(ResourceRecord)};
}

// The first four bytes of a private-data blob, as its writer's magic: 0 when there are not four bytes to read.
uint32_t blob_magic(const void* data, UINT bytes) noexcept {
    uint32_t magic = 0;
    if (data && bytes >= sizeof(magic)) std::memcpy(&magic, data, sizeof(magic));
    return magic;
}

uint32_t blob_version(const void* data, UINT bytes) noexcept {
    uint32_t version = 0;
    if (data && bytes >= 2 * sizeof(version))
        std::memcpy(&version, static_cast<const char*>(data) + sizeof(version), sizeof(version));
    return version;
}

// The D3D12 description of a decoded shared surface: the record's own geometry, one mip, one slice, one sample, an
// unknown layout (the linear request is the call, not the field), and the resource flags the record's D3D11 bind
// flags mean. Without the shader-resource bind flag the image denies shader resources, which is what the creator
// asked for.
D3D12_RESOURCE_DESC1 opened_desc(const BC250_SHARED_SURFACE& surface) noexcept {
    D3D12_RESOURCE_DESC1 desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Alignment = 0;
    desc.Width = surface.Width;
    desc.Height = surface.Height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = static_cast<DXGI_FORMAT>(surface.DxgiFormat);
    desc.SampleDesc = {1, 0};
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags = opened_resource_flags(static_cast<uint32_t>(surface.BindFlags), false);
    return desc;
}

// What both forms of an open need before their own decoder runs: a runtime-backed device, exactly one allocation
// with a handle, and a device that is not lost. *first is that allocation.
HRESULT open_arguments(DeviceContext* c, const D3D12DDIARG_OPENHEAP_0003* args, D3D12DDI_HHEAP hheap,
                       D3D12DDI_HRESOURCE hres, const D3DDDI_OPENALLOCATIONINFO** first) noexcept {
    *first = nullptr;
    if (!c || !args || !hheap.pDrvPrivate || !hres.pDrvPrivate) return E_INVALIDARG;
    if (c->mode != MemoryMode::RuntimeBacked) return E_NOTIMPL;
    if (args->NumAllocations != 1 || !args->pOpenAllocationInfo) return E_INVALIDARG;
    if (!args->pOpenAllocationInfo[0].hAllocation) return E_INVALIDARG;
    if (c->lost()) return DXGI_ERROR_DEVICE_REMOVED;
    *first = &args->pOpenAllocationInfo[0];
    return S_OK;
}

// The open itself. On a refusal nothing is constructed, nothing of the runtime's is kept, and *why names the step
// that declined for the caller's one log line.
HRESULT open_shared_surface(DeviceContext* c, const D3D12DDIARG_OPENHEAP_0003* args, D3D12DDI_HHEAP hheap,
                            D3D12DDI_HRTRESOURCE rt, D3D12DDI_HRESOURCE hres, const char** why) noexcept {
    *why = "arguments";
    const D3DDDI_OPENALLOCATIONINFO* allocation = nullptr;
    HRESULT hr = open_arguments(c, args, hheap, hres, &allocation);
    if (FAILED(hr)) return hr;
    const D3DDDI_OPENALLOCATIONINFO& first = *allocation;

    // The decoder names the check it decided at, and *why is that name: "record" alone covered seventeen checks, and
    // the three cross-API failures of round 1 all declined here. The refusal line below already printed the record's
    // own length and version, so the name puts the reason first rather than adding information (BD-075 round 2,
    // 2026-10-06). The strings are the header's literals, so the pointer outlives this call.
    // BD-408: an empty resource record means that the creator of the allocation gave the runtime none, and then the
    // LB7A blob is the whole description. A D3D9On12 windowed Present opens such a surface: a standard GDI texture
    // that the kernel driver described (48 bytes, LB7A and GDI1). The strict decode declined it at "record length".
    *why = BC250_SHARED_SURFACE_WHY_ARGUMENTS;
    BC250_SHARED_SURFACE shared{};
    const bool bare = args->PrivateDriverDataSize == 0;
    const int decoded =
        bare ? Bc250SharedSurfaceDecodeBareWhy(first.pPrivateDriverData, first.PrivateDriverDataSize, &shared, why)
             : Bc250SharedSurfaceDecodeWhy(args->pPrivateDriverData, args->PrivateDriverDataSize,
                                           first.pPrivateDriverData, first.PrivateDriverDataSize, &shared, why);
    switch (decoded) {
    case BC250_SHARED_SURFACE_OK:
        break;
    case BC250_SHARED_SURFACE_FORMAT:
        return E_NOTIMPL;
    default:
        return E_INVALIDARG;
    }

    // The open's envelope is the decoder's, not linear_surface_shape's, and it is one rule wider on purpose: the
    // decoder bounds an edge at BC250_SHARED_MAX_EDGE (16384), which is what the D3D11 shell creates up to, while
    // a D3D12 shared create stops at kLinearMaxEdge (8192). An opener that refused the larger surface would refuse
    // a surface the other shell legitimately created; the engine's image answers for the rest, and the pitch and
    // size agreement below still has to hold. Every other rule is the same, because the decoder admits one mip,
    // one slice, one sample and a COMPOSED format row only (BD-075 review, 2026-10-06: documented, not changed).
    *why = "engine image";
    const D3D12_RESOURCE_DESC1 desc = opened_desc(shared);
    LinearSurface surface{};
    hr = query_linear_surface(c, desc, &surface);
    if (FAILED(hr)) return hr;
    // The layout agreement, checked and not assumed: two drivers that compute different addresses from the same
    // bytes produce silent corruption, which is worse than a refusal. The producer is usually the same RADV build
    // on the same part, but it does not have to be - the application router's GpuUmdPath may point at a D3D11
    // quartet of its own, with another ICD than the installed D3D12 triplet (the lab's gpu11 arm does exactly
    // that, STATE.md), and a shared surface outlives the build that made it. So this is a cross-build check, not
    // an assertion about our own code, and a divergence names both numbers on one line instead of showing wrong
    // pixels (BD-075 review, 2026-10-06).
    // The bytes that the allocation has. A creator of ours publishes a page-rounded size. The kernel driver
    // publishes a GDI texture's size as the pitch times the height rounded up to four rows (DcnSharedTextureLayout)
    // and creates the allocation with that size rounded up to a page (wddm.c, CreateAllocation, ROUND_TO_PAGES), so a
    // bare record is compared with the page-rounded size. A record with a resource record keeps its own size.
    *why = "layout agreement";
    const uint64_t allocated = bare ? (uint64_t{shared.Size} + kLinearPage - 1) & ~uint64_t{kLinearPage - 1}
                                    : uint64_t{shared.Size};
    if (surface.info.RowPitch != shared.Pitch || surface.backing_size > allocated) {
        log_line("shared open: the engine's linear image of this description has pitch %llu and needs %llu bytes; the "
                 "record says pitch %lu and %llu bytes",
                 static_cast<unsigned long long>(surface.info.RowPitch),
                 static_cast<unsigned long long>(surface.backing_size), shared.Pitch,
                 static_cast<unsigned long long>(shared.Size));
        return E_INVALIDARG;
    }

    *why = "adopt";
    AdoptRequest adopt{};
    adopt.size = sizeof(adopt);
    adopt.flags = kMemoryDedicated | kMemoryShareable | kMemoryLinearSurface;
    adopt.rt_owner = rt;
    adopt.allocation = first.hAllocation;
    adopt.memory_type_bits = surface.info.MemoryTypeBits;
    adopt.byte_size = surface.backing_size;
    adopt.alignment = surface.info.MemoryAlignment;
    ImportedMemory memory{};
    hr = adopt_memory(c, adopt, &memory);
    if (FAILED(hr)) return hr;

    // From here on the import is engine-ddi's and goes back through the release sequence on every path.
    *why = "engine heap";
    D3D12DDIARG_CREATEHEAP_0001 heap_desc{};
    heap_desc.ByteSize = surface.backing_size;
    heap_desc.Alignment = 0;
    heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
    heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
    heap_desc.Flags = static_cast<D3D12DDI_HEAP_FLAGS>(category_of(desc));
    heap_desc.CreationNodeMask = 1;
    heap_desc.VisibleNodeMask = 1;
    D3D12_HEAP_DESC hd{};
    hr = heap_desc_of(heap_desc, hd);
    ID3D12Heap* heap = nullptr;
    if (SUCCEEDED(hr)) hr = engine_heap_from_memory(c, hd, memory, &heap);
    if (FAILED(hr)) {
        log_line("shared open: the engine refused the heap over the adopted memory: %08lx (%llu bytes, type %u)",
                 static_cast<unsigned long>(hr), static_cast<unsigned long long>(memory.byte_size),
                 memory.memory_type_index);
        ReleasePayload payload{{nullptr, nullptr}, true, memory, 0};
        run_release(c->hooks, payload);
        return hr;
    }

    Backing* b = new_backing(c, heap_desc, heap);
    if (!b) {
        ReleasePayload payload{{heap, nullptr}, true, memory, 0};
        run_release(c->hooks, payload);
        return E_OUTOFMEMORY;
    }
    b->imported = true;
    b->memory = memory;
    b->dedicated = true;
    b->linear = true;
    b->adopted = true;

    *why = "engine image placement";
    ID3D12Resource* engine = nullptr;
    hr = place_linear_at(c, b, desc, static_cast<D3D12_RESOURCE_STATES>(args->InitialResourceState), nullptr, surface,
                         &engine);
    if (FAILED(hr)) {
        backing_release(b);
        return hr;
    }
    heap->AddRef();
    new (hheap.pDrvPrivate) HeapRecord{{Tag::Heap, 0, heap, c}, b};
    c->live.fetch_add(1);
    auto* record = static_cast<ResourceRecord*>(hres.pDrvPrivate);
    construct_resource(record, c, engine, b, 0, desc, rt, ResourceKind::Opened, desc.Format, 0, nullptr,
                       b->memory.byte_size);
    record->linear_row_pitch = static_cast<uint32_t>(surface.info.RowPitch);
    record->linear_size = surface.backing_size;
    // No render-target initialisation: the surface already holds its creator's content, and a discard here would
    // throw away the very pixels the application opened it for.
    *why = "";
    return S_OK;
}

// BD-373: the open of the ENGINE LAYOUT form (S26R + BC2A). The adapter (shared-resource.h) decides with the
// contract's rule whether this engine can bind the record's resource on the allocation, and says what to bind; the
// steps here are the engine's, in the order and with the release rules of open_shared_surface. A buffer is an
// ordinary placed buffer at offset 0 of an engine heap over the whole adopted allocation, so its bytes are the
// creator's bytes. A texture is the engine's LINEAR image of the record's description at offset 0 of that heap: the
// engine answers its layouts first, the adapter matches them with the creator's record, and only then is the memory
// adopted.
HRESULT open_heap_arguments(DeviceContext* c, const D3D12DDIARG_OPENHEAP_0003* args, D3D12DDI_HHEAP hheap,
                            const D3DDDI_OPENALLOCATIONINFO** first) noexcept;

HRESULT open_engine_layout(DeviceContext* c, const D3D12DDIARG_OPENHEAP_0003* args, D3D12DDI_HHEAP hheap,
                           D3D12DDI_HRTRESOURCE rt, D3D12DDI_HRESOURCE hres, const char** why) noexcept {
    static_assert(BC250_SR_HEAP_NON_RT_DS_TEXTURES == static_cast<unsigned>(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES) &&
                      BC250_SR_HEAP_BUFFERS == static_cast<unsigned>(D3D12DDI_HEAP_FLAG_BUFFERS) &&
                      BC250_SR_HEAP_RT_DS_TEXTURES == static_cast<unsigned>(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES),
                  "S26R shared-heap category mask matches D3D12DDI_HEAP_FLAGS");
    *why = "arguments";
    const D3DDDI_OPENALLOCATIONINFO* first = nullptr;
    HRESULT hr = open_heap_arguments(c, args, hheap, &first);
    if (FAILED(hr)) return hr;

    // The strings are the contract's and the adapter's literals, so the pointer outlives this call.
    EngineLayoutOpen plan{};
    hr = plan_engine_layout_open(args->pPrivateDriverData, args->PrivateDriverDataSize, first->pPrivateDriverData,
                                 first->PrivateDriverDataSize, c->identity, &plan, why);
    if (FAILED(hr)) return hr;
    if (!plan.heap && !hres.pDrvPrivate) {
        *why = "arguments";
        return E_INVALIDARG;
    }

    EngineLayoutImage queried;
    D3D12_RESOURCE_DESC1 storage_desc{};
    if (plan.texture) {
        *why = kWhyEngineLayoutLinear;
        storage_desc = engine_layout_storage_desc(plan.desc);
        EngineLinearImage image{};
        hr = query_engine_layout_image(c, storage_desc, &queried, &image);
        if (FAILED(hr)) return hr == E_OUTOFMEMORY ? hr : E_NOTIMPL;
        hr = match_engine_layout_texture(&plan, c->identity, image, why);
        if (FAILED(hr)) return hr;
    }

    // A buffer or shared heap: the memory types are not narrowed (0, as a MemoryRequest's), the shell picks a
    // device-local type and CreateHeapFromMemory checks it. A texture: the engine image's types (the match set them).
    *why = "adopt";
    AdoptRequest adopt{};
    adopt.size = sizeof(adopt);
    adopt.flags = plan.heap ? kMemoryShareable
                            : (kMemoryDedicated | kMemoryShareable | (plan.texture ? kMemoryLinearSurface : 0u));
    adopt.rt_owner = rt;
    adopt.allocation = first->hAllocation;
    adopt.memory_type_bits = plan.memory_type_bits;
    adopt.byte_size = plan.allocation_bytes;
    adopt.alignment = plan.address_alignment;
    ImportedMemory memory{};
    hr = adopt_memory(c, adopt, &memory);
    if (FAILED(hr)) return hr;

    // From here on the import is engine-ddi's and goes back through the release sequence on every path.
    *why = "engine heap";
    D3D12DDIARG_CREATEHEAP_0001 heap_desc{};
    heap_desc.ByteSize = plan.allocation_bytes;
    heap_desc.Alignment = plan.heap ? D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT : 0;
    heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
    heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
    heap_desc.Flags = plan.heap ? static_cast<D3D12DDI_HEAP_FLAGS>(plan.heap_categories)
                                : static_cast<D3D12DDI_HEAP_FLAGS>(category_of(plan.desc));
    heap_desc.CreationNodeMask = 1;
    heap_desc.VisibleNodeMask = 1;
    D3D12_HEAP_DESC hd{};
    hr = heap_desc_of(heap_desc, hd);
    ID3D12Heap* heap = nullptr;
    if (SUCCEEDED(hr)) hr = engine_heap_from_memory(c, hd, memory, &heap);
    if (FAILED(hr)) {
        log_line("engine layout open: the engine refused the heap over the adopted memory: %08lx (%llu bytes, type "
                 "%u)",
                 static_cast<unsigned long>(hr), static_cast<unsigned long long>(memory.byte_size),
                 memory.memory_type_index);
        ReleasePayload payload{{nullptr, nullptr}, true, memory, 0};
        run_release(c->hooks, payload);
        return hr;
    }

    Backing* b = new_backing(c, heap_desc, heap);
    if (!b) {
        ReleasePayload payload{{heap, nullptr}, true, memory, 0};
        run_release(c->hooks, payload);
        return E_OUTOFMEMORY;
    }
    b->imported = true;
    b->memory = memory;
    b->dedicated = !plan.heap;
    b->adopted = true;
    b->placeable = plan.heap;

    ID3D12Resource* engine = nullptr;
    if (plan.texture) {
        *why = "engine image placement";
        hr = place_engine_layout_image(c, b, storage_desc, static_cast<D3D12_RESOURCE_STATES>(args->InitialResourceState),
                                       queried, &engine);
        if (FAILED(hr)) {
            backing_release(b);
            return hr;
        }
        heap->AddRef();
        new (hheap.pDrvPrivate) HeapRecord{{Tag::Heap, 0, heap, c}, b};
        c->live.fetch_add(1);
        // No render-target initialisation: the texture holds its creator's content (open_shared_surface).
        auto* record = static_cast<ResourceRecord*>(hres.pDrvPrivate);
        construct_resource(record, c, engine, b, 0, plan.desc, rt,
                           ResourceKind::Opened, plan.desc.Format, 0, nullptr, b->memory.byte_size);
        record->engine_layout_depth_as_color = storage_desc.Format != plan.desc.Format;
        *why = "";
        return S_OK;
    }

    if (plan.heap && !hres.pDrvPrivate) {
        heap->AddRef();
        new (hheap.pDrvPrivate) HeapRecord{{Tag::Heap, 0, heap, c}, b};
        c->live.fetch_add(1);
        *why = "";
        return S_OK;
    }

    // Not place(): its fit check uses the engine's allocation info, which rounds a buffer up to 64 KiB, and the
    // allocation of a shared buffer can be a few pages. The engine's own check is the one that applies: offset 0 +
    // Width <= the heap size (shared-resource.h, kOpenerBufferAlignment), which the match rule already proved.
    // A texture-only shared heap denies buffers, so its base resource record carries no engine buffer.
    if (!plan.heap || (plan.heap_categories & BC250_SR_HEAP_BUFFERS)) {
        *why = "engine buffer placement";
        const D3D12_RESOURCE_STATES state =
            plan.heap ? D3D12_RESOURCE_STATE_COMMON : static_cast<D3D12_RESOURCE_STATES>(args->InitialResourceState);
        hr = c->device8->CreatePlacedResource1(heap, 0, &plan.desc, state, nullptr, __uuidof(ID3D12Resource),
                                               reinterpret_cast<void**>(&engine));
        if (SUCCEEDED(hr) && !engine) hr = E_UNEXPECTED;
        if (FAILED(hr)) {
            log_line("engine layout open: the engine refused the buffer of %llu bytes on a heap of %llu bytes: %08lx",
                     static_cast<unsigned long long>(plan.desc.Width),
                     static_cast<unsigned long long>(plan.allocation_bytes), static_cast<unsigned long>(hr));
            backing_release(b);
            return hr;
        }
    }
    heap->AddRef();
    new (hheap.pDrvPrivate) HeapRecord{{Tag::Heap, 0, heap, c}, b};
    c->live.fetch_add(1);
    construct_resource(static_cast<ResourceRecord*>(hres.pDrvPrivate), c, engine, b, 0, plan.desc, rt,
                       ResourceKind::Opened, DXGI_FORMAT_UNKNOWN, 0, nullptr, b->memory.byte_size);
    *why = "";
    return S_OK;
}

// BD-454 / BD-453: helpers for opening ExistingHeapFrom*, cross-adapter heaps, and cross-adapter textures.
// D3DDDIFMT_A2R10G10B10 (BGRA1010102) has no DXGI equivalent and is refused rather than channel-swapped.
bool xa_dxgi_from_d3dddi(uint32_t d3dddi, DXGI_FORMAT* dxgi, uint32_t* bpp) noexcept {
    switch (d3dddi) {
    case AMDGPU_WDDM_D3DDDI_A8:
        *dxgi = DXGI_FORMAT_A8_UNORM; *bpp = 1; return true;
    case BC250_FORMAT_R5G6B5:
        *dxgi = DXGI_FORMAT_B5G6R5_UNORM; *bpp = 2; return true;
    case AMDGPU_WDDM_D3DDDI_A8R8G8B8:
        *dxgi = DXGI_FORMAT_B8G8R8A8_UNORM; *bpp = 4; return true;
    case AMDGPU_WDDM_D3DDDI_X8R8G8B8:
        *dxgi = DXGI_FORMAT_B8G8R8X8_UNORM; *bpp = 4; return true;
    case AMDGPU_WDDM_D3DDDI_A8B8G8R8:
    case BC250_FORMAT_X8B8G8R8:
        *dxgi = DXGI_FORMAT_R8G8B8A8_UNORM; *bpp = 4; return true;
    case AMDGPU_WDDM_D3DDDI_A2B10G10R10:
        *dxgi = DXGI_FORMAT_R10G10B10A2_UNORM; *bpp = 4; return true;
    case BC250_FORMAT_A2B10G10R10_XR_BIAS:
        *dxgi = DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM; *bpp = 4; return true;
    case AMDGPU_WDDM_D3DDDI_A16B16G16R16F:
        *dxgi = DXGI_FORMAT_R16G16B16A16_FLOAT; *bpp = 8; return true;
    default:
        return false;
    }
}

bool xa_format_matches(uint32_t d3dddi, DXGI_FORMAT dxgi, uint32_t* bpp) noexcept {
    uint32_t expected_d3dddi = 0;
    uint32_t expected_bpp = 0;
    switch (dxgi) {
    case DXGI_FORMAT_A8_UNORM:
        expected_d3dddi = AMDGPU_WDDM_D3DDDI_A8; expected_bpp = 1; break;
    case DXGI_FORMAT_B5G6R5_UNORM:
        expected_d3dddi = BC250_FORMAT_R5G6B5; expected_bpp = 2; break;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        expected_d3dddi = AMDGPU_WDDM_D3DDDI_A8R8G8B8; expected_bpp = 4; break;
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        expected_d3dddi = AMDGPU_WDDM_D3DDDI_X8R8G8B8; expected_bpp = 4; break;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        expected_d3dddi = AMDGPU_WDDM_D3DDDI_A8B8G8R8; expected_bpp = 4; break;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        expected_d3dddi = AMDGPU_WDDM_D3DDDI_A2B10G10R10; expected_bpp = 4; break;
    case DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM:
        expected_d3dddi = BC250_FORMAT_A2B10G10R10_XR_BIAS; expected_bpp = 4; break;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        expected_d3dddi = AMDGPU_WDDM_D3DDDI_A16B16G16R16F; expected_bpp = 8; break;
    default:
        return false;
    }
    if (d3dddi != expected_d3dddi &&
        !(d3dddi == BC250_FORMAT_X8B8G8R8 && dxgi == DXGI_FORMAT_R8G8B8A8_UNORM))
        return false;
    if (bpp) *bpp = expected_bpp;
    return true;
}

bool is_cross_adapter_gdi_blob(const D3DDDI_OPENALLOCATIONINFO* first, BC250_GDI_PRIVATE* out) noexcept {
    if (!first || !first->pPrivateDriverData || first->PrivateDriverDataSize != sizeof(BC250_GDI_PRIVATE))
        return false;
    BC250_GDI_PRIVATE gdi{};
    std::memcpy(&gdi, first->pPrivateDriverData, sizeof(gdi));
    if (gdi.Surface.Magic != BC250_WDDM_ALLOCATION_PRIVATE_MAGIC || gdi.Surface.Version != 1 ||
        gdi.Magic != BC250_GDI_PRIVATE_MAGIC || !WddmGdiCrossAdapterType(gdi.Type) || gdi.Flags || gdi.Reserved)
        return false;
    if (out) *out = gdi;
    return true;
}

bool is_cross_adapter_bc2a_blob(const D3DDDI_OPENALLOCATIONINFO* first, bc250_umd_alloc_private* out) noexcept {
    if (!first || !first->pPrivateDriverData || first->PrivateDriverDataSize != sizeof(bc250_umd_alloc_private))
        return false;
    bc250_umd_alloc_private alloc{};
    std::memcpy(&alloc, first->pPrivateDriverData, sizeof(alloc));
    if (alloc.magic != BC250_UMD_ALLOC_MAGIC || alloc.size != sizeof(alloc)) return false;
    if (out) *out = alloc;
    return true;
}

bool is_cross_adapter_e26r_record(const D3D12DDIARG_OPENHEAP_0003* args, BC250_SURFACE_RESOURCE_PRIVATE* out) noexcept {
    if (!args || !args->pPrivateDriverData || args->PrivateDriverDataSize != sizeof(BC250_SURFACE_RESOURCE_PRIVATE))
        return false;
    BC250_SURFACE_RESOURCE_PRIVATE r{};
    std::memcpy(&r, args->pPrivateDriverData, sizeof(r));
    if (r.Magic != BC250_SURFACE_RESOURCE_MAGIC || r.Version != BC250_SURFACE_RESOURCE_TEXTURE_VERSION ||
        r.Access != BC250_SURFACE_RESOURCE_CROSS_ADAPTER)
        return false;
    if (out) *out = r;
    return true;
}

HRESULT open_heap_arguments(DeviceContext* c, const D3D12DDIARG_OPENHEAP_0003* args, D3D12DDI_HHEAP hheap,
                            const D3DDDI_OPENALLOCATIONINFO** first) noexcept {
    *first = nullptr;
    if (!c || !args || !hheap.pDrvPrivate) return E_INVALIDARG;
    if (c->mode != MemoryMode::RuntimeBacked) return E_NOTIMPL;
    if (args->NumAllocations != 1 || !args->pOpenAllocationInfo) return E_INVALIDARG;
    if (!args->pOpenAllocationInfo[0].hAllocation) return E_INVALIDARG;
    if (c->lost()) return DXGI_ERROR_DEVICE_REMOVED;
    *first = &args->pOpenAllocationInfo[0];
    return S_OK;
}

// Bounded lifecycle lines for adopted heaps (open_placeable_heap / destroy_heap_and_resource), in both release and
// lab flavours, so recordings show open refcounts and whether destroy triggered backing release (d3cc07b7 #3).
constexpr int kAdoptedLifecycleLines = 32;
std::atomic<int> adopted_lifecycle_budget{kAdoptedLifecycleLines};

bool take_adopted_lifecycle_line() noexcept {
    if (!log_line_active()) return false;
    if (adopted_lifecycle_budget.load(std::memory_order_relaxed) < 0) return false;
    const int left = adopted_lifecycle_budget.fetch_sub(1, std::memory_order_relaxed);
    if (left <= 0) {
        if (left == 0)
            log_line("adopted heap lifecycle: %d lines are written; later ones are not", kAdoptedLifecycleLines);
        return false;
    }
    return true;
}

void adopted_open_line(uint64_t id, D3DKMT_HANDLE alloc, bool has_heap, bool has_res, uint64_t byte_size,
                       uint32_t refs) noexcept {
    if (!take_adopted_lifecycle_line()) return;
    log_line("adopted heap open: id=%llu alloc=0x%x hheap=%u hres=%u bytes=%llu refs=%u",
             static_cast<unsigned long long>(id), static_cast<unsigned>(alloc), has_heap ? 1u : 0u,
             has_res ? 1u : 0u, static_cast<unsigned long long>(byte_size), static_cast<unsigned>(refs));
}

void adopted_destroy_line(const char* kind, uint64_t id, bool has_heap, bool has_res, uint32_t post_refs) noexcept {
    if (!take_adopted_lifecycle_line()) return;
    log_line("adopted heap destroy (%s): id=%llu hheap=%u hres=%u refs=%u release=%u", kind,
             static_cast<unsigned long long>(id), has_heap ? 1u : 0u, has_res ? 1u : 0u,
             static_cast<unsigned>(post_refs), post_refs == 0 ? 1u : 0u);
}

// Opens a placeable CPU-visible or cross-adapter heap (ExistingHeapFromAddress/FromFileMapping, WARP-created
// cross-adapter heap via GDI1 Type 7/8 Format=0, or same-adapter BC2A cross-adapter heap).
// Supports both heap-only (hres null) and heap+implicit-buffer (hres non-null).
HRESULT open_placeable_heap(DeviceContext* c, const D3D12DDIARG_OPENHEAP_0003* args, D3D12DDI_HHEAP hheap,
                            D3D12DDI_HRTRESOURCE rt, D3D12DDI_HRESOURCE hres, uint64_t byte_size, bool cpu_visible,
                            D3D12DDI_CPU_PAGE_PROPERTY cpu_page, const char** why) noexcept {
    *why = "arguments";
    const D3DDDI_OPENALLOCATIONINFO* allocation = nullptr;
    HRESULT hr = open_heap_arguments(c, args, hheap, &allocation);
    if (FAILED(hr)) return hr;
    if (!byte_size || byte_size > 0xfffffffffffff000ull) {
        *why = "heap size";
        return E_INVALIDARG;
    }
    const uint64_t alloc_bytes = (byte_size + 4095ull) & ~4095ull;

    *why = "adopt";
    AdoptRequest request{};
    request.size = sizeof(request);
    request.flags = cpu_visible ? (kMemoryShareable | kMemoryCpuVisible) : kMemoryShareable;
    request.rt_owner = rt;
    request.allocation = allocation->hAllocation;
    request.memory_type_bits = 0;
    request.byte_size = alloc_bytes;
    request.alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    ImportedMemory memory{};
    hr = adopt_memory(c, request, &memory);
    if (FAILED(hr)) return hr;

    D3D12DDIARG_CREATEHEAP_0001 heap_desc{};
    heap_desc.ByteSize = alloc_bytes;
    heap_desc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    heap_desc.CPUPageProperty = cpu_page;
    heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
    heap_desc.Flags = static_cast<D3D12DDI_HEAP_FLAGS>(
        D3D12DDI_HEAP_FLAG_BUFFERS | D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES | D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES |
        D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE);
    D3D12_HEAP_DESC hd{};
    hr = heap_desc_of(heap_desc, hd);
    if (FAILED(hr)) {
        ReleasePayload payload{{nullptr, nullptr}, true, memory, 0};
        run_release(c->hooks, payload);
        return hr;
    }
    hd.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;

    *why = "engine heap";
    ID3D12Heap* heap = nullptr;
    hr = engine_heap_from_memory(c, hd, memory, &heap);
    if (FAILED(hr)) {
        ReleasePayload payload{{nullptr, nullptr}, true, memory, 0};
        run_release(c->hooks, payload);
        return hr;
    }

    Backing* b = new_backing(c, heap_desc, heap);
    if (!b) {
        ReleasePayload payload{{heap, nullptr}, true, memory, 0};
        run_release(c->hooks, payload);
        return E_OUTOFMEMORY;
    }
    b->imported = true;
    b->memory = memory;
    b->dedicated = hres.pDrvPrivate != nullptr;
    b->adopted = true;
    b->placeable = true;

    if (hres.pDrvPrivate) {
        *why = "engine buffer placement";
        D3D12_RESOURCE_DESC1 buf{};
        buf.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buf.Alignment = 0;
        buf.Width = byte_size;
        buf.Height = 1;
        buf.DepthOrArraySize = 1;
        buf.MipLevels = 1;
        buf.Format = DXGI_FORMAT_UNKNOWN;
        buf.SampleDesc = {1, 0};
        buf.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        buf.Flags = D3D12_RESOURCE_FLAG_NONE;
        ID3D12Resource* engine = nullptr;
        hr = c->device8->CreatePlacedResource1(heap, 0, &buf, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                               __uuidof(ID3D12Resource), reinterpret_cast<void**>(&engine));
        if (SUCCEEDED(hr) && !engine) hr = E_UNEXPECTED;
        if (FAILED(hr)) {
            backing_release(b);
            return hr;
        }
        heap->AddRef();
        new (hheap.pDrvPrivate) HeapRecord{{Tag::Heap, 0, heap, c}, b};
        c->live.fetch_add(1);
        construct_resource(static_cast<ResourceRecord*>(hres.pDrvPrivate), c, engine, b, 0, buf, rt,
                           ResourceKind::Opened, DXGI_FORMAT_UNKNOWN, 0, nullptr, b->memory.byte_size);
        adopted_open_line(b->id, allocation->hAllocation, hheap.pDrvPrivate != nullptr, true, byte_size,
                          b->refs.load(std::memory_order_relaxed));
        *why = "";
        return S_OK;
    }

    heap->AddRef();
    new (hheap.pDrvPrivate) HeapRecord{{Tag::Heap, 0, heap, c}, b};
    c->live.fetch_add(1);
    adopted_open_line(b->id, allocation->hAllocation, hheap.pDrvPrivate != nullptr, false, byte_size,
                      b->refs.load(std::memory_order_relaxed));
    *why = "";
    return S_OK;
}

HRESULT open_existing_heap(DeviceContext* c, const D3D12DDIARG_OPENHEAP_0003* args, D3D12DDI_HHEAP hheap,
                           D3D12DDI_HRTRESOURCE rt, D3D12DDI_HRESOURCE hres, const BC250_GDI_PRIVATE& gdi,
                           const char** why) noexcept {
    if (gdi.Surface.Format != 0 || gdi.Surface.Height != 1 || !gdi.Surface.Size) {
        *why = "existing heap layout";
        return E_INVALIDARG;
    }
    return open_placeable_heap(c, args, hheap, rt, hres, gdi.Surface.Size, true, D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK,
                               why);
}

HRESULT open_cross_adapter_heap(DeviceContext* c, const D3D12DDIARG_OPENHEAP_0003* args, D3D12DDI_HHEAP hheap,
                                D3D12DDI_HRTRESOURCE rt, D3D12DDI_HRESOURCE hres, const bc250_umd_alloc_private& alloc,
                                const char** why) noexcept {
    if (!(alloc.flags & BC250_UMD_A_SHARED) || !alloc.alloc_size || (alloc.alloc_size & 4095ull) != 0) {
        *why = "cross-adapter heap blob";
        return E_INVALIDARG;
    }
    const bool cpu_vis = alloc.preferred_heap == AMDGPU_GEM_DOMAIN_GTT &&
                         (alloc.gem_flags & AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED) != 0;
    const D3D12DDI_CPU_PAGE_PROPERTY cpu_page =
        !cpu_vis ? D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE
                 : ((alloc.gem_flags & AMDGPU_GEM_CREATE_CPU_GTT_USWC) ? D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE
                                                                       : D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK);
    return open_placeable_heap(c, args, hheap, rt, hres, alloc.alloc_size, cpu_vis, cpu_page, why);
}

// Opens a cross-adapter 2D row-major texture (either bare GDI1 Type 7/8 with Format != 0, or LB7A + E26R with
// Access = BC250_SURFACE_RESOURCE_CROSS_ADAPTER) as a RowMajor2D emulated texture backed by an adopted buffer heap.
HRESULT open_cross_adapter_texture(DeviceContext* c, const D3D12DDIARG_OPENHEAP_0003* args, D3D12DDI_HHEAP hheap,
                                   D3D12DDI_HRTRESOURCE rt, D3D12DDI_HRESOURCE hres,
                                   const BC250_WDDM_ALLOCATION_PRIVATE& surf, DXGI_FORMAT explicit_dxgi,
                                   bool cpu_visible, const char** why) noexcept {
    *why = "arguments";
    const D3DDDI_OPENALLOCATIONINFO* allocation = nullptr;
    HRESULT hr = open_arguments(c, args, hheap, hres, &allocation);
    if (FAILED(hr)) return hr;

    DXGI_FORMAT dxgi = DXGI_FORMAT_UNKNOWN;
    uint32_t bpp = 0;
    if (!xa_dxgi_from_d3dddi(surf.Format, &dxgi, &bpp)) {
        *why = "cross-adapter texture format";
        return E_NOTIMPL;
    }
    if (explicit_dxgi != DXGI_FORMAT_UNKNOWN) {
        uint32_t explicit_bpp = 0;
        if (!xa_format_matches(surf.Format, explicit_dxgi, &explicit_bpp) || explicit_bpp != bpp ||
            cross_adapter::format_info(explicit_dxgi).bpb != bpp) {
            *why = "cross-adapter record format";
            return E_INVALIDARG;
        }
        dxgi = explicit_dxgi;
    }
    if (!surf.Width || surf.Width > BC250_CROSS_ADAPTER_MAX_EXTENT || !surf.Height ||
        surf.Height > BC250_CROSS_ADAPTER_MAX_EXTENT || !surf.Pitch || (surf.Pitch % bpp) != 0 ||
        uint64_t{surf.Width} * bpp > surf.Pitch || !surf.Size || (surf.Size & 4095ull) != 0 ||
        surf.Size < uint64_t{surf.Pitch} * surf.Height) {
        *why = "cross-adapter texture geometry";
        return E_INVALIDARG;
    }

    *why = "adopt";
    AdoptRequest request{};
    request.size = sizeof(request);
    // Dedicated backing for one cross-adapter row-major texture (b->dedicated = true, b->placeable = false):
    // kMemoryDedicated marks it non-placeable in RuntimeHeapImports so borrow_backing refuses sparse tile binding.
    request.flags = cpu_visible ? (kMemoryDedicated | kMemoryShareable | kMemoryCpuVisible)
                                : (kMemoryDedicated | kMemoryShareable);
    request.rt_owner = rt;
    request.allocation = allocation->hAllocation;
    request.memory_type_bits = 0;
    request.byte_size = surf.Size;
    request.alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    ImportedMemory memory{};
    hr = adopt_memory(c, request, &memory);
    if (FAILED(hr)) return hr;

    D3D12DDIARG_CREATEHEAP_0001 heap_desc{};
    heap_desc.ByteSize = surf.Size;
    heap_desc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    heap_desc.CPUPageProperty =
        cpu_visible ? D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK : D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
    heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
    heap_desc.Flags = static_cast<D3D12DDI_HEAP_FLAGS>(
        D3D12DDI_HEAP_FLAG_BUFFERS | D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES | D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE);
    D3D12_HEAP_DESC hd{};
    hr = heap_desc_of(heap_desc, hd);
    if (FAILED(hr)) {
        ReleasePayload payload{{nullptr, nullptr}, true, memory, 0};
        run_release(c->hooks, payload);
        return hr;
    }
    hd.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;

    *why = "engine heap";
    ID3D12Heap* heap = nullptr;
    hr = engine_heap_from_memory(c, hd, memory, &heap);
    if (FAILED(hr)) {
        ReleasePayload payload{{nullptr, nullptr}, true, memory, 0};
        run_release(c->hooks, payload);
        return hr;
    }

    Backing* b = new_backing(c, heap_desc, heap);
    if (!b) {
        ReleasePayload payload{{heap, nullptr}, true, memory, 0};
        run_release(c->hooks, payload);
        return E_OUTOFMEMORY;
    }
    b->imported = true;
    b->memory = memory;
    b->dedicated = true;
    b->adopted = true;

    *why = "engine buffer placement";
    D3D12_RESOURCE_DESC1 buf{};
    buf.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buf.Alignment = 0;
    buf.Width = surf.Size;
    buf.Height = 1;
    buf.DepthOrArraySize = 1;
    buf.MipLevels = 1;
    buf.Format = DXGI_FORMAT_UNKNOWN;
    buf.SampleDesc = {1, 0};
    buf.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    buf.Flags = D3D12_RESOURCE_FLAG_NONE;
    ID3D12Resource* engine = nullptr;
    hr = c->device8->CreatePlacedResource1(heap, 0, &buf, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                           __uuidof(ID3D12Resource), reinterpret_cast<void**>(&engine));
    if (SUCCEEDED(hr) && !engine) hr = E_UNEXPECTED;
    if (FAILED(hr)) {
        backing_release(b);
        return hr;
    }

    D3D12_RESOURCE_DESC1 tex_desc{};
    tex_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    tex_desc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    tex_desc.Width = surf.Width;
    tex_desc.Height = surf.Height;
    tex_desc.DepthOrArraySize = 1;
    tex_desc.MipLevels = 1;
    tex_desc.Format = dxgi;
    tex_desc.SampleDesc = {1, 0};
    tex_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    tex_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;

    heap->AddRef();
    new (hheap.pDrvPrivate) HeapRecord{{Tag::Heap, 0, heap, c}, b};
    c->live.fetch_add(1);
    auto* record = static_cast<ResourceRecord*>(hres.pDrvPrivate);
    construct_resource(record, c, engine, b, 0, tex_desc, rt, ResourceKind::Opened, dxgi, 0, nullptr,
                       b->memory.byte_size);
    record->xa_emulation = static_cast<uint32_t>(cross_adapter::Emulation::RowMajor2D);
    record->xa_row_pitch = surf.Pitch;
    record->xa_alloc_size = surf.Size;
    *why = "";
    return S_OK;
}

HRESULT APIENTRY open_heap_and_resource(D3D12DDI_HDEVICE device, const D3D12DDIARG_OPENHEAP_0003* args,
                                        D3D12DDI_HHEAP hheap, D3D12DDI_HRTRESOURCE rt,
                                        D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session, D3D12DDI_HRESOURCE hres) {
    DeviceContext* c = resolve(device);
    const char* why = "device";
    HRESULT hr = c ? S_OK : E_INVALIDARG;
    if (SUCCEEDED(hr) && session.pDrvPrivate) {
        why = "protected resource session";
        hr = E_NOTIMPL;
    }
    if (SUCCEEDED(hr)) {
        c->retire_at_resource();
        const D3DDDI_OPENALLOCATIONINFO* first =
            args && args->NumAllocations == 1 && args->pOpenAllocationInfo ? &args->pOpenAllocationInfo[0] : nullptr;
        BC250_GDI_PRIVATE gdi{};
        bc250_umd_alloc_private bc2a{};
        BC250_SURFACE_RESOURCE_PRIVATE e26r{};
        // By the magic of the resource/allocation record, before any decoder: ENGINE LAYOUT (S26R), ExistingHeap /
        // cross-adapter GDI 7/8, bare BC2A cross-adapter heap, E26R cross-adapter surface, then LINEAR SURFACE.
        if (args && is_engine_layout_record(args->pPrivateDriverData, args->PrivateDriverDataSize)) {
            hr = open_engine_layout(c, args, hheap, rt, hres, &why);
        } else if (args && args->PrivateDriverDataSize == 0 && is_cross_adapter_gdi_blob(first, &gdi)) {
            hr = (gdi.Surface.Format == 0 && gdi.Surface.Height == 1)
                     ? open_existing_heap(c, args, hheap, rt, hres, gdi, &why)
                     : open_cross_adapter_texture(c, args, hheap, rt, hres, gdi.Surface, DXGI_FORMAT_UNKNOWN,
                                                  gdi.Type == BC250_GDISURFACE_TEXTURE_CPUVISIBLE_CROSSADAPTER, &why);
        } else if (args && args->PrivateDriverDataSize == 0 && is_cross_adapter_bc2a_blob(first, &bc2a)) {
            hr = open_cross_adapter_heap(c, args, hheap, rt, hres, bc2a, &why);
        } else if (is_cross_adapter_e26r_record(args, &e26r) && first && first->pPrivateDriverData &&
                   first->PrivateDriverDataSize == sizeof(BC250_WDDM_ALLOCATION_PRIVATE)) {
            BC250_WDDM_ALLOCATION_PRIVATE surf{};
            std::memcpy(&surf, first->pPrivateDriverData, sizeof(surf));
            int shared = 0, cached = 0;
            if (Bc250SurfaceResourcePolicy(&e26r, sizeof(e26r), &shared, &cached) && shared &&
                surf.Magic == BC250_WDDM_ALLOCATION_PRIVATE_MAGIC && surf.Version == 1 &&
                surf.Width == e26r.Width && surf.Height == e26r.Height &&
                e26r.MipLevels == 1 && e26r.ArraySize == 1 && e26r.SampleCount == 1 && !e26r.SampleQuality &&
                e26r.Usage == BC250_SHARED_USAGE_DEFAULT && !e26r.CpuAccessFlags &&
                e26r.TextureLayout == BC250_SHARED_LAYOUT_UNDEFINED &&
                (e26r.BindFlags & ~BC250_SHARED_BIND_MASK) == 0 && (e26r.MiscFlags & ~BC250_SHARED_MISC_MASK) == 0 &&
                e26r.Format != DXGI_FORMAT_UNKNOWN) {
                hr = open_cross_adapter_texture(c, args, hheap, rt, hres, surf, static_cast<DXGI_FORMAT>(e26r.Format),
                                                false, &why);
            } else {
                why = "cross-adapter record";
                hr = E_INVALIDARG;
            }
        } else {
            hr = open_shared_surface(c, args, hheap, rt, hres, &why);
        }
    }
    if (SUCCEEDED(hr)) return hr;
    // Same rule as the create slot: the open of a shared handle fails, the device lives (BD-075).
    const HRESULT admitted = admitted_create_failure(hr);
    const UINT count = args ? args->NumAllocations : 0u;
    const D3DDDI_OPENALLOCATIONINFO* first =
        args && args->pOpenAllocationInfo && count ? &args->pOpenAllocationInfo[0] : nullptr;
    log_refusal("OpenHeapAndResource: %08lx reported as %08lx, declined at %s; %u allocation(s), "
                "kernel resource %s, "
                "resource private data %u bytes (magic 0x%08x, version %u), first allocation private data %u bytes "
                "(magic 0x%08x, version %u), allocation handle %s, initial state 0x%x, heap handle %s, "
                "resource handle %s",
                static_cast<unsigned long>(hr), static_cast<unsigned long>(admitted), why, count,
                args && args->hKMResource.handle ? "given" : "none", args ? args->PrivateDriverDataSize : 0u,
                blob_magic(args ? args->pPrivateDriverData : nullptr, args ? args->PrivateDriverDataSize : 0u),
                blob_version(args ? args->pPrivateDriverData : nullptr, args ? args->PrivateDriverDataSize : 0u),
                first ? first->PrivateDriverDataSize : 0u,
                blob_magic(first ? first->pPrivateDriverData : nullptr, first ? first->PrivateDriverDataSize : 0u),
                blob_version(first ? first->pPrivateDriverData : nullptr, first ? first->PrivateDriverDataSize : 0u),
                first && first->hAllocation ? "given" : "none",
                args ? static_cast<unsigned>(args->InitialResourceState) : 0u,
                hheap.pDrvPrivate ? "given" : "none", hres.pDrvPrivate ? "given" : "none");
    return admitted;
}

void APIENTRY destroy_heap_and_resource(D3D12DDI_HDEVICE device, D3D12DDI_HHEAP hheap, D3D12DDI_HRESOURCE hres) {
    DeviceContext* c = resolve(device);
    if (!c) return;
    ResourceRecord* r = nullptr;
    bool bad_res = false;
    if (hres.pDrvPrivate) {
        r = record_of<ResourceRecord>(hres.pDrvPrivate, Tag::Resource, c);
        bad_res = !r;
    }
    HeapRecord* h = nullptr;
    bool bad_heap = false;
    if (hheap.pDrvPrivate) {
        h = record_of<HeapRecord>(hheap.pDrvPrivate, Tag::Heap, c);
        bad_heap = !h;
    }
    // Adopted/linear backings and presented sources must retire inside this DDI call (runtime destroys adopted
    // allocations upon return; present copies are inspected immediately). Ordinary non-adopted resources and heaps
    // defer COM + backing release behind active replay ring watermarks to avoid stalling on unrelated recording rings.
    const bool sync_drain = (r && (r->present_copy != nullptr ||
                                   (r->backing && (r->backing->adopted || r->backing->linear)))) ||
                            (h && h->backing && (h->backing->adopted || h->backing->linear));
    if (sync_drain) drain_all(c, Drain::Destroy);

    IUnknown* res_engine = nullptr;
    Backing* res_backing = nullptr;
    SlabSuballoc* res_slab = nullptr;
    IUnknown* res_slab_engine = nullptr;
    if (r) {
        Backing* b = r->backing;
        SlabSuballoc* sa = r->slab_alloc;
        const bool adopted = b && b->adopted;
        const uint64_t bid = adopted ? b->id : 0;
        // BD-133: the copy surfaces of a presented source go with the source, those the shell proved idle;
        // the others are kept (release_present_copy). sync_drain above has already drained every ring when
        // present_copy is non-null, so no recorded copy still names the image of one that goes.
        if (sync_drain) release_present_copy(c, r);
        if (sa) {
            // Slab suballocations always retire r->h.engine through the suballocation's own two-phase PendingRelease
            // (covering any recorded init_batch too) instead of overwriting the shared slab Backing::retained slot.
            (void)cancel_initialization(c, r);
            res_slab = sa;
            res_slab_engine = r->h.engine;
            r->h.engine = nullptr;
            r->slab_alloc = nullptr;
            r->slab_clear_buf = nullptr;
            r->slab_needs_zero = false;
            r->init_needs_discard = false;
            free_castable(r->castable);
            r->castable = nullptr;
            r->castable_count = 0;
            r->reserved_alloc_count = 0;
            poison(r->h);
            c->live.fetch_sub(1);
        } else {
            if (r->kind == ResourceKind::Committed && cancel_initialization(c, r) && b && !b->retained) {
                b->retained = r->h.engine;              // an initialization batch names it: see Backing::retained
                r->h.engine = nullptr;
            }
            res_engine = r->h.engine;
            r->h.engine = nullptr;
            free_castable(r->castable);
            r->castable = nullptr;
            r->castable_count = 0;
            r->reserved_alloc_count = 0;
            poison(r->h);
            c->live.fetch_sub(1);
            if (sync_drain) {
                if (res_engine) {
                    res_engine->Release();
                    res_engine = nullptr;
                }
                if (b) {
                    const uint32_t post_refs = backing_release(b);
                    if (adopted) adopted_destroy_line("res", bid, hheap.pDrvPrivate != nullptr, true, post_refs);
                }
            } else {
                res_backing = b;
            }
        }
    } else if (bad_res) {
        c->report(E_INVALIDARG);
    }

    IUnknown* heap_engine = nullptr;
    Backing* heap_backing = nullptr;
    SlabSuballoc* heap_slab = nullptr;
    IUnknown* heap_slab_engine = nullptr;
    if (h) {
        Backing* b = h->backing;
        SlabSuballoc* sa = h->slab_alloc;
        const bool adopted = b && b->adopted;
        const uint64_t bid = adopted ? b->id : 0;
        if (sa) {
            heap_slab = sa;
            heap_slab_engine = h->h.engine;
            h->h.engine = nullptr;
            h->slab_alloc = nullptr;
            poison(h->h);
            c->live.fetch_sub(1);
        } else {
            heap_engine = h->h.engine;
            h->h.engine = nullptr;
            poison(h->h);
            c->live.fetch_sub(1);
            if (sync_drain) {
                if (heap_engine) {
                    heap_engine->Release();
                    heap_engine = nullptr;
                }
                if (b) {
                    const uint32_t post_refs = backing_release(b);
                    if (adopted) adopted_destroy_line("heap", bid, true, hres.pDrvPrivate != nullptr, post_refs);
                }
            } else {
                heap_backing = b;
            }
        }
    } else if (bad_heap) {
        c->report(E_INVALIDARG);
    }

    bool reaped_replay = sync_drain;
    if (res_slab && slab_suballoc_release_owner(c, res_slab, res_slab_engine, nullptr, sync_drain))
        reaped_replay = true;
    if (heap_slab && slab_suballoc_release_owner(c, heap_slab, nullptr, heap_slab_engine, sync_drain))
        reaped_replay = true;
    if (!sync_drain && (res_engine || heap_engine || res_backing || heap_backing)) {
        replay_defer_release(c, res_engine, heap_engine, res_backing, heap_backing);
        reaped_replay = true;
    }
    c->retire_at_resource(!reaped_replay);
}

HRESULT APIENTRY map_heap(D3D12DDI_HDEVICE device, D3D12DDI_HHEAP hheap, void** data) {
    DeviceContext* c = resolve(device);
    if (!c || !data) return E_INVALIDARG;
    *data = nullptr;
    auto* h = record_of<HeapRecord>(hheap.pDrvPrivate, Tag::Heap, c);
    if (!h || h->slab_alloc) return E_INVALIDARG;
    // Engine ABI 1.2 V10: the CPU address of heap offset 0 of a CPU-visible heap that allows buffers, over imported
    // memory or the engine's own; calls are counted and the address stays valid until the heap is destroyed.
    void* cpu = nullptr;
    const HRESULT hr = c->funcs.MapHeap(h->backing->heap, &cpu);
    if (SUCCEEDED(hr)) *data = cpu;
    return hr;
}

void APIENTRY unmap_heap(D3D12DDI_HDEVICE device, D3D12DDI_HHEAP hheap) {
    DeviceContext* c = resolve(device);
    if (!c) return;
    auto* h = record_of<HeapRecord>(hheap.pDrvPrivate, Tag::Heap, c);
    const HRESULT hr = (h && !h->slab_alloc) ? c->funcs.UnmapHeap(h->backing->heap) : E_INVALIDARG;
    if (FAILED(hr)) c->report(hr);
}

D3D12DDI_GPU_VIRTUAL_ADDRESS APIENTRY check_resource_virtual_address(D3D12DDI_HDEVICE device, D3D12DDI_HRESOURCE hres) {
    DeviceContext* c = resolve(device);
    if (!c) return 0;
    auto* r = record_of<ResourceRecord>(hres.pDrvPrivate, Tag::Resource, c);
    if (!r) {
        c->report(E_INVALIDARG);
        return 0;
    }
    if (r->desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER) return 0;
    if (!r->h.engine) return 0;
    if (r->backing && r->backing->imported && !r->backing->memory.gpu_va) {
        c->report(E_INVALIDARG);                        // no completed mapping (engine-ddi.h, gpu_va)
        return 0;
    }
    return static_cast<ID3D12Resource*>(r->h.engine)->GetGPUVirtualAddress();
}

// No additional data: engine-ddi keeps none next to a resource. Its alignments still name a power of two, the
// resource's own: the runtime aligns its API answer up to them, and a zero wraps it (GetResourceAllocationInfo
// answered 0xFFFFFFFFFFFF0000 for every description while CreateCommittedResource, which does not, worked).
void no_additional_data(D3D12DDI_RESOURCE_ALLOCATION_INFO_0022* out) noexcept {
    out->AdditionalDataHeaderSize = 0;
    out->AdditionalDataSize = 0;
    out->AdditionalDataHeaderAlignment = out->ResourceDataAlignment;
    out->AdditionalDataAlignment = out->ResourceDataAlignment;
}

// Queries 1..BC250_VKD3D_SURFACE_MAX_PLANES surface descriptors via ABI 1.14 QueryImagePlanes when present,
// falling back to ABI 1.12 QueryImageSurface on older engines.
bool query_image_planes(DeviceContext* c, const D3D12_RESOURCE_DESC1& desc,
                        BC250_VKD3D_IMAGE_SURFACE (&planes)[BC250_VKD3D_SURFACE_MAX_PLANES],
                        uint32_t& plane_count) noexcept {
    plane_count = 0;
    for (BC250_VKD3D_IMAGE_SURFACE& p : planes) {
        p = BC250_VKD3D_IMAGE_SURFACE{};
        p.Size = sizeof(p);
        p.Revision = BC250_VKD3D_SURFACE_REVISION;
    }
    if (c->funcs.QueryImagePlanes) {
        UINT32 count = 0;
        const HRESULT hr = c->funcs.QueryImagePlanes(c->device, &desc, BC250_VKD3D_SURFACE_MAX_PLANES, &count, planes);
        if (hr == S_OK && count >= 1u && count <= BC250_VKD3D_SURFACE_MAX_PLANES) {
            plane_count = count;
            return true;
        }
        return false;
    }
    if (c->funcs.QueryImageSurface && c->funcs.QueryImageSurface(c->device, &desc, &planes[0]) == S_OK) {
        plane_count = 1u;
        return true;
    }
    return false;
}

// The engine's size and alignment for desc and its castable formats, with desc.Alignment first and 0 if the engine
// refuses that (a small-alignment request). For a single-sample colour texture with an unresolved layout when the
// adapter exposes surface equations (V16, ABI 1.12/1.14), resolves the device-dependent layout from QueryImagePlanes
// (or QueryImageSurface on ABI 1.12/1.13).
HRESULT allocation_info(DeviceContext* c, D3D12_RESOURCE_DESC1 desc, D3D12DDI_RESOURCE_ALLOCATION_INFO_0022* out,
                        UINT castable_count = 0, const DXGI_FORMAT* castable = nullptr) noexcept {
    D3D12_RESOURCE_ALLOCATION_INFO info = engine_allocation_info(c, desc, desc.Alignment, castable_count, castable);
    if (info.SizeInBytes == UINT64_MAX && desc.Alignment && !tight::enabled(desc)) {
        desc.Alignment = 0;
        info = engine_allocation_info(c, desc, 0, castable_count, castable);
    }
    if (info.SizeInBytes == UINT64_MAX || info.Alignment > UINT32_MAX) return E_INVALIDARG;
    out->ResourceDataSize = info.SizeInBytes;
    out->ResourceDataAlignment = static_cast<UINT32>(info.Alignment);
    if (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        out->Layout = D3D12DDI_TL_ROW_MAJOR;
    } else {
        out->Layout = static_cast<D3D12DDI_TEXTURE_LAYOUT>(desc.Layout);
        if (!castable_count && desc.Layout == D3D12_TEXTURE_LAYOUT_UNKNOWN && desc.SampleDesc.Count <= 1 &&
            (c->funcs.QueryImagePlanes || c->funcs.QueryImageSurface) && !c->surface_layouts.empty()) {
            BC250_VKD3D_IMAGE_SURFACE planes[BC250_VKD3D_SURFACE_MAX_PLANES]{};
            uint32_t plane_count = 0;
            D3D12DDI_TEXTURE_LAYOUT resolved = D3D12DDI_TL_UNDEFINED;
            uint8_t plane_transitions[2]{UINT8_MAX, UINT8_MAX};
            if (query_image_planes(c, desc, planes, plane_count) &&
                c->surface_layouts.resolve_planes_layout(planes, plane_count, &resolved, plane_transitions)) {
                out->Layout = resolved;
                std::memset(out->MipLevelSwizzleTransition, UINT8_MAX, sizeof(out->MipLevelSwizzleTransition));
                out->PlaneSliceSwizzleTransition[0] = plane_transitions[0];
                out->PlaneSliceSwizzleTransition[1] = plane_transitions[1];
            }
        }
    }
    no_additional_data(out);
    return S_OK;
}

// The answer for the linear primary: the backing's size. The alignment is a heap alignment of D3D12, which the
// runtime may hand back as the heap's: the image's own, smaller one goes to the shell with the memory request.
HRESULT linear_allocation_info(DeviceContext* c, const D3D12_RESOURCE_DESC1& desc,
                               D3D12DDI_RESOURCE_ALLOCATION_INFO_0022* out) noexcept {
    LinearSurface surface{};
    const HRESULT hr = query_linear_surface(c, desc, &surface);
    if (FAILED(hr)) return hr;
    out->ResourceDataSize = surface.backing_size;
    out->ResourceDataAlignment = static_cast<UINT32>(
        std::max<uint64_t>(surface.info.MemoryAlignment, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT));
    out->Layout = static_cast<D3D12DDI_TEXTURE_LAYOUT>(desc.Layout);
    no_additional_data(out);
    return S_OK;
}

// The answer for a description that cannot be sized: ResourceDataSize UINT64_MAX, the API's own error answer
// (GetResourceAllocationInfo: "If an error occurs, then SizeInBytes equals UINT64_MAX"), with the default placement
// alignment for its sample count, as the engine answers such a description itself. No code goes to the device error
// callback: the DDI reference allows this slot none, and the runtime takes an error a function does not allow as
// critical and removes the device ("Handling Errors"). An application may ask about any description; creating the
// resource is refused by CreateHeapAndResource, which returns its HRESULT.
void unsized(const D3D12DDIARG_CREATERESOURCE_0088& in, D3D12DDI_RESOURCE_ALLOCATION_INFO_0022* out) noexcept {
    *out = D3D12DDI_RESOURCE_ALLOCATION_INFO_0022{};
    out->ResourceDataSize = UINT64_MAX;
    out->ResourceDataAlignment = in.SampleDesc.Count > 1 ? D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT
                                                         : D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    out->Layout = in.ResourceType == D3D12DDI_RT_BUFFER ? D3D12DDI_TL_ROW_MAJOR : in.Layout;
    no_additional_data(out);
}

// The first refusal of each format, with its description and why it was refused. Once per format, at most 257 lines
// a process.
FormatSet g_allocation_refusals;
// The first image of each format whose memory layout check_subresource_info does not know. The same bound.
FormatSet g_subresource_info_refusals;

void APIENTRY check_resource_allocation_info(D3D12DDI_HDEVICE device, const D3D12DDIARG_CREATERESOURCE_0088* in,
                                             D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS optimization,
                                             UINT32 alignment_restriction, UINT,
                                             D3D12DDI_RESOURCE_ALLOCATION_INFO_0022* out) {
    if (out) *out = D3D12DDI_RESOURCE_ALLOCATION_INFO_0022{};
    DeviceContext* c = resolve(device);
    if (!c) return;
    if (!in || !out || (in->NumCastableFormats && !in->pCastableFormats)) {
        c->report(E_INVALIDARG);                        // a malformed call, not a question about a description
        return;
    }
    D3D12_RESOURCE_DESC1 desc{};
    HRESULT hr = to_api_desc(c, *in, desc);
    if (SUCCEEDED(hr)) {
        if (cross_adapter::is_row_major_2d(desc.Dimension, desc.Layout, desc.Flags)) {
            cross_adapter::RowMajorLayout rm{};
            if (cross_adapter::compute_row_major_2d(desc, in->pRowMajorLayout, &rm)) {
                out->ResourceDataSize = rm.alloc_size;
                out->ResourceDataAlignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
                out->Layout = D3D12DDI_TL_ROW_MAJOR;
                no_additional_data(out);
                hr = S_OK;
            } else {
                hr = E_INVALIDARG;
            }
        } else if (cross_adapter::is_std_swizzle(desc.Dimension, desc.Layout, desc.Flags)) {
            uint64_t total_size = 0;
            if (cross_adapter::std_swizzle_layout(desc, 0, nullptr, &total_size)) {
                out->ResourceDataSize = total_size;
                out->ResourceDataAlignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
                out->Layout = D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE;
                no_additional_data(out);
                hr = S_OK;
            } else {
                hr = E_INVALIDARG;
            }
        } else if (c->mode == MemoryMode::RuntimeBacked &&
                   (optimization & D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_PRIMARY) &&
                   linear_surface_shape(desc, *in, composed_format(desc.Format))) {
            hr = linear_allocation_info(c, desc, out);
        } else {
            desc.Alignment = alignment_restriction;
            hr = allocation_info(c, desc, out, in->NumCastableFormats, in->pCastableFormats);
        }
    }
    if (FAILED(hr)) {
        unsized(*in, out);
        if (g_allocation_refusals.insert(static_cast<uint32_t>(in->Format)))
            log_refusal("CheckResourceAllocationInfo: UINT64_MAX answered for the first refusal of format %u (%08lx): "
                        "type %u, %llu x %u, depth or array %u, mips %u, samples %u, flags 0x%x, layout %u, "
                        "castable %u, alignment %u, optimization 0x%x",
                        static_cast<unsigned>(in->Format), static_cast<unsigned long>(hr),
                        static_cast<unsigned>(in->ResourceType), static_cast<unsigned long long>(in->Width), in->Height,
                        static_cast<unsigned>(in->DepthOrArraySize), static_cast<unsigned>(in->MipLevels),
                        in->SampleDesc.Count, static_cast<unsigned>(in->Flags), static_cast<unsigned>(in->Layout),
                        in->NumCastableFormats, alignment_restriction, static_cast<unsigned>(optimization));
    }
}

// D76. Where a subresource lies in its resource's own memory, asked after MapHeap. The answer comes from the
// description the resource was created with (the record's desc) and, for an image, from the row pitch its linear
// surface was created with; no engine call is made, because this slot is a query and the engine has no entry that
// describes an image's memory layout.
//
// Two shapes are answered, the two that can reach a CPU-visible heap here:
//   - a buffer, which is one row from its first byte: offset 0, both strides its width, nothing swizzled. The
//     strides are inferred; the header does not define them for a buffer (H:603-611).
//   - the linear primary, the one image whose layout is known: offset 0, the row pitch of its linear surface as
//     the row stride, a plane of Height rows as the depth stride, nothing swizzled. linear_surface_shape admits
//     one mip, one array slice and one sample, so it too has exactly one subresource.
// Any other image gets the zeroed answer and one log line, and no error code. The rule this slot follows is to
// report only when it has no answer to give, because the reference documents no error category for it
// (ref\ddi-display, PFND3D12DDI_CHECK_SUBRESOURCE_INFO: a declaration and one line of description) and the
// runtime takes an error a function does not allow as critical and removes the device ("Handling Errors"), which
// is what BD-075 measured on pfnOpenHeapAndResource. An image whose layout is not known has an answer - zeros,
// the honest form of "nothing is known", not a layout claim - so the former E_NOTIMPL there was a device the slot
// could lose for nothing. The engine creates no ROW_MAJOR image (INTEGRATION.md, 1060) and the swizzle of a 64 KiB
// image is not described anywhere here, so the case is unreachable through the heaps this driver creates.
// A malformed call is the other half of the rule and keeps E_INVALIDARG - an unknown handle, no out structure, or
// a subresource index the resource does not have - because there is no answer to give for it and because the
// runtime makes no such call: it owns the handle it passes and knows the resource's subresource count. The same
// E_INVALIDARG stands in the neighbouring void query of this module (check_existing_resource_allocation_info) and
// is what the debug layer reads; native-policy-test holds every one of these shapes as a host witness.
void APIENTRY check_subresource_info(D3D12DDI_HDEVICE device, D3D12DDI_HRESOURCE hres, UINT subresource,
                                     D3D12DDI_SUBRESOURCE_INFO* out) {
    if (out) *out = D3D12DDI_SUBRESOURCE_INFO{};
    DeviceContext* c = resolve(device);
    if (!c) return;
    auto* r = record_of<ResourceRecord>(hres.pDrvPrivate, Tag::Resource, c);
    if (!r || !out) return c->report(E_INVALIDARG);
    if (r->xa_emulation == static_cast<uint32_t>(cross_adapter::Emulation::RowMajor2D)) {
        if (subresource != 0) return c->report(E_INVALIDARG);
        const cross_adapter::FormatInfo fi = cross_adapter::format_info(r->desc.Format);
        const uint64_t by = fi.block_h ? (r->desc.Height + fi.block_h - 1u) / fi.block_h : r->desc.Height;
        out->Offset = 0;
        out->RowStride = r->xa_row_pitch;
        out->DepthStride = uint64_t{r->xa_row_pitch} * by;
        return;
    }
    if (r->xa_emulation == static_cast<uint32_t>(cross_adapter::Emulation::StdSwizzle64KB)) {
        cross_adapter::SwizzleSubresource sub{};
        if (!cross_adapter::std_swizzle_layout(r->desc, subresource, &sub, nullptr)) return c->report(E_INVALIDARG);
        out->Offset = sub.offset;
        out->RowStride = 0;
        out->DepthStride = 0;
        return;
    }
    const bool buffer = r->desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER;
    const bool linear = !buffer && r->linear_row_pitch != 0;
    if (buffer) {
        if (subresource != 0) return c->report(E_INVALIDARG);
        out->RowStride = r->desc.Width;
        out->DepthStride = r->desc.Width;
        return;
    }
    if (linear) {
        if (subresource != 0) return c->report(E_INVALIDARG);
        out->RowStride = r->linear_row_pitch;
        out->DepthStride = uint64_t{r->linear_row_pitch} * r->desc.Height;
        return;
    }
    if (!r->castable_count && r->desc.Layout == D3D12_TEXTURE_LAYOUT_UNKNOWN &&
        r->desc.SampleDesc.Count <= 1 && (c->funcs.QueryImagePlanes || c->funcs.QueryImageSurface) &&
        !c->surface_layouts.empty()) {
        BC250_VKD3D_IMAGE_SURFACE planes[BC250_VKD3D_SURFACE_MAX_PLANES]{};
        uint32_t plane_count = 0;
        if (query_image_planes(c, r->desc, planes, plane_count)) {
            bool oob = false;
            if (c->surface_layouts.planes_subresource_info(planes, plane_count, subresource, out, &oob)) return;
            if (oob) return c->report(E_INVALIDARG);
        }
    }
    if (g_subresource_info_refusals.insert(static_cast<uint32_t>(r->desc.Format)))
        log_refusal("CheckSubresourceInfo: the zeroed answer for the first image of format %u with no known "
                    "layout: dimension %u, %llu x %u, depth or array %u, mips %u, samples %u, layout %u",
                    static_cast<unsigned>(r->desc.Format), static_cast<unsigned>(r->desc.Dimension),
                    static_cast<unsigned long long>(r->desc.Width), r->desc.Height,
                    static_cast<unsigned>(r->desc.DepthOrArraySize), static_cast<unsigned>(r->desc.MipLevels),
                    r->desc.SampleDesc.Count, static_cast<unsigned>(r->desc.Layout));
}

// The same answer for a resource that exists, from the description it was created with (the record's desc,
// Alignment 0 as at creation). A reserved resource gets the answer for its description too, although it holds no
// memory of its own.
void APIENTRY check_existing_resource_allocation_info(D3D12DDI_HDEVICE device, D3D12DDI_HRESOURCE hres,
                                                      D3D12DDI_RESOURCE_ALLOCATION_INFO_0022* out) {
    if (out) *out = D3D12DDI_RESOURCE_ALLOCATION_INFO_0022{};
    DeviceContext* c = resolve(device);
    if (!c) return;
    auto* r = record_of<ResourceRecord>(hres.pDrvPrivate, Tag::Resource, c);
    HRESULT hr = E_INVALIDARG;
    if (r && out) {
        if (r->xa_emulation == static_cast<uint32_t>(cross_adapter::Emulation::RowMajor2D)) {
            out->ResourceDataSize = r->xa_alloc_size;
            out->ResourceDataAlignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
            out->Layout = D3D12DDI_TL_ROW_MAJOR;
            no_additional_data(out);
            hr = S_OK;
        } else if (r->xa_emulation == static_cast<uint32_t>(cross_adapter::Emulation::StdSwizzle64KB)) {
            out->ResourceDataSize = r->xa_alloc_size;
            out->ResourceDataAlignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
            out->Layout = D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE;
            no_additional_data(out);
            hr = S_OK;
        } else {
            hr = r->linear_row_pitch
                     ? linear_allocation_info(c, r->desc, out)
                     : allocation_info(c, r->desc, out, r->castable_count, r->castable);
        }
    }
    if (FAILED(hr)) {
        if (out) *out = D3D12DDI_RESOURCE_ALLOCATION_INFO_0022{};
        c->report(hr);
    }
}

// ---- Format queries (D0, D1) --------------------------------------------------------------------------------------
// The typeless parents: the formats a resource of a cast family is created with. A multisample resource may have one
// (D3D11.3 functional spec 19.2.2), so its quality levels are the family's although its own support answer is empty.
bool is_typeless_parent(DXGI_FORMAT f) noexcept {
    switch (f) {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: case DXGI_FORMAT_R32G32B32_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: case DXGI_FORMAT_R32G32_TYPELESS: case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R16G16_TYPELESS:
    case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_R8G8_TYPELESS:
    case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_R8_TYPELESS: case DXGI_FORMAT_BC1_TYPELESS:
    case DXGI_FORMAT_BC2_TYPELESS: case DXGI_FORMAT_BC3_TYPELESS: case DXGI_FORMAT_BC4_TYPELESS:
    case DXGI_FORMAT_BC5_TYPELESS: case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8X8_TYPELESS:
    case DXGI_FORMAT_BC6H_TYPELESS: case DXGI_FORMAT_BC7_TYPELESS:
        return true;
    default:
        return false;
    }
}

// The engine's D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS answer, 0 when the engine refuses the question.
UINT engine_quality_levels(DeviceContext* c, DXGI_FORMAT format, UINT sample_count,
                           D3D12_MULTISAMPLE_QUALITY_LEVEL_FLAGS flags) noexcept {
    D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS q{format, sample_count, flags, 0};
    return SUCCEEDED(c->device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &q, sizeof(q)))
               ? q.NumQualityLevels
               : 0;
}

// The D3D12DDI_FORMAT_SUPPORT bits the format list allows for format (format-list.h), 0 for a value it does not
// list: R1_UNORM, P208, V208, V408, the sampler feedback formats and anything past the enum.
// The generated list includes the VulkanOn12 A4B4G4R4_UNORM extension to the original D3D11.3 table.
UINT format_list_allowed(DXGI_FORMAT format) noexcept {
    for (const FormatListEntry& e : kFormatList)
        if (e.format == format) return e.allowed;
    return 0;
}

// The engine's D3D12_FEATURE_FORMAT_SUPPORT answer for format, *hr its result; no support bits when it refuses.
D3D12_FEATURE_DATA_FORMAT_SUPPORT engine_format(DeviceContext* c, DXGI_FORMAT format, HRESULT* hr) noexcept {
    D3D12_FEATURE_DATA_FORMAT_SUPPORT s{format};
    *hr = c->device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &s, sizeof(s));
    if (FAILED(*hr)) s = D3D12_FEATURE_DATA_FORMAT_SUPPORT{format};
    return s;
}

// The engine's D3D12_FEATURE_FORMAT_SUPPORT answer as D3D12DDI_FORMAT_SUPPORT bits, limited to the bits the D3D11.3
// format list allows for the format (an engine answer beyond it, such as SHADER_GATHER on a stencil view, or DISPLAY,
// which the DDI defines only from version 107 on, is dropped); 0 (no optional capability) when the engine refuses
// the format, which is never a device error. BLENDABLE needs RENDERTARGET (d3d12umddi.h), and so does the output
// merger's logic op. MULTISAMPLE_RENDERTARGET means a render target or depth-stencil target with some sample count
// above 1 (d3d12umddi.h), so it stays only while the engine reports quality levels for such a count: then this
// answer and CheckMultisampleQualityLevels agree.
UINT ddi_format_support(DeviceContext* c, const D3D12_FEATURE_DATA_FORMAT_SUPPORT& s) noexcept {
    const DXGI_FORMAT format = s.Format;
    struct Bit { UINT api; UINT ddi; };
    static const Bit one[] = {
        {D3D12_FORMAT_SUPPORT1_BUFFER, D3D12DDI_FORMAT_SUPPORT_BUFFER},
        {D3D12_FORMAT_SUPPORT1_IA_VERTEX_BUFFER, D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER},
        {D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE, D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE},
        {D3D12_FORMAT_SUPPORT1_RENDER_TARGET, D3D12DDI_FORMAT_SUPPORT_RENDERTARGET},
        {D3D12_FORMAT_SUPPORT1_BLENDABLE, D3D12DDI_FORMAT_SUPPORT_BLENDABLE},
        {D3D12_FORMAT_SUPPORT1_DISPLAY, D3D12DDI_FORMAT_SUPPORT_DISPLAY},
        {D3D12_FORMAT_SUPPORT1_SHADER_GATHER, D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER},
        {D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RENDERTARGET, D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET},
        {D3D12_FORMAT_SUPPORT1_MULTISAMPLE_LOAD, D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD},
        {D3D12_FORMAT_SUPPORT1_DECODER_OUTPUT, D3D12DDI_FORMAT_SUPPORT_DECODER_OUTPUT},
        {D3D12_FORMAT_SUPPORT1_VIDEO_PROCESSOR_OUTPUT, D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT},
        {D3D12_FORMAT_SUPPORT1_VIDEO_PROCESSOR_INPUT, D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT},
        {D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW, D3D12DDI_FORMAT_SUPPORT_UAV_WRITES},
        {D3D12_FORMAT_SUPPORT1_VIDEO_ENCODER, D3D12DDI_FORMAT_SUPPORT_VIDEO_ENCODER},
    };
    static const Bit two[] = {
        {D3D12_FORMAT_SUPPORT2_OUTPUT_MERGER_LOGIC_OP, D3D12DDI_FORMAT_SUPPORT_OUTPUT_MERGER_LOGIC_OP},
        {D3D12_FORMAT_SUPPORT2_TILED, D3D12DDI_FORMAT_SUPPORT_TILED},
        {D3D12_FORMAT_SUPPORT2_MULTIPLANE_OVERLAY, D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY},
        {D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD, D3D12DDI_FORMAT_SUPPORT_UAV_READS},
    };
    UINT bits = 0;
    for (const Bit& b : one) bits |= (s.Support1 & b.api) ? b.ddi : 0;
    for (const Bit& b : two) bits |= (s.Support2 & b.api) ? b.ddi : 0;
    bits &= format_list_allowed(format);
    if (!(bits & D3D12DDI_FORMAT_SUPPORT_RENDERTARGET))
        bits &= ~static_cast<UINT>(D3D12DDI_FORMAT_SUPPORT_BLENDABLE | D3D12DDI_FORMAT_SUPPORT_OUTPUT_MERGER_LOGIC_OP);
    if (bits & D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET) {
        bool any = false;
        for (UINT n = 2; n <= D3D12_MAX_MULTISAMPLE_SAMPLE_COUNT && !any; n *= 2)
            any = engine_quality_levels(c, format, n, D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE) != 0;
        if (!any) bits &= ~static_cast<UINT>(D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET);
    }
    return bits;
}

UINT engine_format_support(DeviceContext* c, DXGI_FORMAT format) noexcept {
    HRESULT hr = S_OK;
    return ddi_format_support(c, engine_format(c, format, &hr));
}

// The first reserved 2D texture the engine reports no tiled support for, logged once a process with what the slot
// returned for it. The engine makes a reserved texture of a single-aspect format it cannot make sparse its committed
// fallback, on which tile mappings are ignored, and refuses one of two aspects (vkd3d-proton
// d3d12_resource_create_reserved). The runtime asks CheckFormatSupport (CheckMultisampleQualityLevels with
// TILED_RESOURCE above 1 sample) about the resource's format, while the engine makes a texture with
// ALLOW_DEPTH_STENCIL of the depth format its table pairs with that format (vkd3d_depth_stencil_formats); the
// question here is about the format the engine makes. Until the line is written, a single-sample reserved texture
// asks the engine once per format and a multisample one each time; after it, nothing is asked.
LogOnce g_untiled_reserved;
FormatSet g_tiled_formats;

DXGI_FORMAT engine_depth_format(DXGI_FORMAT format) noexcept {
    switch (format) {
    case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_UINT: case DXGI_FORMAT_R16_SINT: return DXGI_FORMAT_D16_UNORM;
    case DXGI_FORMAT_R24G8_TYPELESS: return DXGI_FORMAT_D24_UNORM_S8_UINT;
    case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_R32_FLOAT: return DXGI_FORMAT_D32_FLOAT;
    case DXGI_FORMAT_R32G8X24_TYPELESS: return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    default: return format;
    }
}

void log_untiled_reserved(DeviceContext* c, const D3D12_RESOURCE_DESC1& desc, HRESULT result) noexcept {
    if (g_untiled_reserved.done() || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) return;
    const DXGI_FORMAT f =
        (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) ? engine_depth_format(desc.Format) : desc.Format;
    const UINT samples = desc.SampleDesc.Count;
    bool tiled = false;
    if (samples <= 1) {
        if (g_tiled_formats.contains(static_cast<uint32_t>(f))) return;
        HRESULT hr = S_OK;
        tiled = (engine_format(c, f, &hr).Support2 & D3D12_FORMAT_SUPPORT2_TILED) != 0;
        if (tiled) g_tiled_formats.insert(static_cast<uint32_t>(f));
    } else {
        tiled = engine_quality_levels(c, f, samples, D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_TILED_RESOURCE) != 0;
    }
    if (tiled || !g_untiled_reserved.first()) return;
    log_refusal("CreateHeapAndResource: first reserved texture the engine reports no tiled support for: format %u "
                "(asked as %u), %llu x %u, array %u, mips %u, samples %u, flags 0x%x, result %08lx",
                static_cast<unsigned>(desc.Format), static_cast<unsigned>(f),
                static_cast<unsigned long long>(desc.Width), desc.Height, static_cast<unsigned>(desc.DepthOrArraySize),
                static_cast<unsigned>(desc.MipLevels), samples, static_cast<unsigned>(desc.Flags),
                static_cast<unsigned long>(result));
}

// The engine's D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS answer for Flags NONE and TILED_RESOURCE (the values are
// equal) for a format that can itself be multisampled: one whose CheckFormatSupport answer carries
// MULTISAMPLE_RENDERTARGET, or a typeless parent, which shares its family's quality levels (D3D11.3 functional spec
// 19.2.3 (1)). Any other format is 0 levels above 1 sample whatever the engine says: a view-only sibling such as
// R32_FLOAT_X8X24_TYPELESS answers MULTISAMPLE_LOAD (an SRV of a multisample resource) but is never a multisample
// resource or target itself (D3D11.3 format list 19.1.4: no 4x, 8x or other-count multisample RenderTarget), while
// the engine answers it from its depth-stencil family. The format argument is a render-target format (WDK
// d3d10umddi pfnd3dwddm1_3ddi_checkmultisamplequalitylevels). A format or sample count the engine refuses is 0
// levels, as for CheckFormatSupport; so is an unknown flag.
void APIENTRY check_multisample_quality_levels(D3D12DDI_HDEVICE device, DXGI_FORMAT format, UINT sample_count,
                                               D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAGS flags, UINT* out) {
    static_assert(D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_TILED_RESOURCE ==
                      static_cast<int>(D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_TILED_RESOURCE), "MSAA flags");
    if (out) *out = 0;
    DeviceContext* c = resolve(device);
    if (!c) return;
    if (!out) {
        c->report(E_INVALIDARG);
        return;
    }
    if (flags & ~D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_TILED_RESOURCE) return;
    if (sample_count > 1 && !is_typeless_parent(format) &&
        !(engine_format_support(c, format) & D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET))
        return;
    // A stored video format, one sample here (the engine knows no such format, so no multisample target above), has
    // its view format's levels.
    if (const StoredFormat* stored = stored_format(format)) format = stored->view;
    *out = engine_quality_levels(c, format, sample_count, static_cast<D3D12_MULTISAMPLE_QUALITY_LEVEL_FLAGS>(flags));
}

D3DKMT_HANDLE APIENTRY check_resource_allocation_handle(D3D12DDI_HDEVICE device, D3D10DDI_HRESOURCE hres) {
    DeviceContext* c = resolve(device);
    if (!c) return 0;
    auto* r = record_of<ResourceRecord>(hres.pDrvPrivate, Tag::Resource, c);
    if (!r) {
        c->report(E_INVALIDARG);
        return 0;
    }
    return (r->backing && r->backing->imported) ? r->backing->memory.allocation : 0;
}

// The first answer for each format value, logged with the engine's own: what the runtime was told and from which
// engine answer. Once per format, so at most 257 lines a process.
FormatSet g_format_answers;

// The 13 optional formats for which the D3D10/D3D12 DDI accepts D3D12DDI_FORMAT_SUPPORT_NOT_SUPPORTED
// (PFND3D10DDI_CHECKFORMATSUPPORT remarks: R10G10B10_XR_BIAS_A2_UNORM plus the 12 FL11_1 optional video
// formats). Answered 0 when the engine makes no 2D texture of one of these formats, the runtime still applies
// FL11_1 baseline texture/display bits (266 for XR_BIAS; BD-445 for NV11 in e86becaa WGF11 Resource Formats)
// and hands callers a format whose resource creation then fails with E_OUTOFMEMORY. Returning NOT_SUPPORTED
// (as its only bit) tells the runtime the format is unsupported on this device while still advertising it
// automatically if a future engine/GPU exposes 2D texture support for it.
bool may_report_not_supported(DXGI_FORMAT format) noexcept {
    switch (format) {
    case DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM:
    case DXGI_FORMAT_AYUV:
    case DXGI_FORMAT_Y410:
    case DXGI_FORMAT_Y416:
    case DXGI_FORMAT_P010:
    case DXGI_FORMAT_P016:
    case DXGI_FORMAT_Y210:
    case DXGI_FORMAT_Y216:
    case DXGI_FORMAT_NV11:
    case DXGI_FORMAT_AI44:
    case DXGI_FORMAT_IA44:
    case DXGI_FORMAT_P8:
    case DXGI_FORMAT_A8P8:
        return true;
    default:
        return false;
    }
}

void APIENTRY check_format_support(D3D12DDI_HDEVICE device, DXGI_FORMAT format, UINT* out) {
    DeviceContext* c = resolve(device);
    if (!c) return;
    if (!out) {
        c->report(E_INVALIDARG);
        return;
    }
    HRESULT hr = S_OK;
    // A stored video format is answered from its view format (internal.h, StoredFormat), limited to the bits the list
    // allows the video format; neither allows a multisample target. Copy-only stored formats (XR_BIAS) keep their
    // original CheckFormatSupport advertisement.
    const StoredFormat* stored = is_copy_stored_format(format) ? nullptr : stored_format(format);
    D3D12_FEATURE_DATA_FORMAT_SUPPORT s = engine_format(c, stored ? stored->view : format, &hr);
    s.Format = format;
    *out = ddi_format_support(c, s);
    if (may_report_not_supported(format) && !(s.Support1 & D3D12_FORMAT_SUPPORT1_TEXTURE2D))
        *out = D3D12DDI_FORMAT_SUPPORT_NOT_SUPPORTED;
    // BD-223 R1: the multiplane-overlay bit is the shell's (set_overlay_format_hook), outside the format list, and
    // only on an answer that already has support bits.
    else if (*out && c->overlay_format && c->overlay_format(c->hooks.shell, format))
        *out |= D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY;
    if (g_format_answers.insert(static_cast<uint32_t>(format))) {
        // A stored format's line names the view format the engine was asked about.
        char view[32] = "";
        if (stored) std::snprintf(view, sizeof(view), " view format %u,", static_cast<unsigned>(stored->view));
        log_refusal("CheckFormatSupport: format %u:%s engine %08lx, Support1 %#x, Support2 %#x; answer %#x",
                    static_cast<unsigned>(format), view, static_cast<unsigned long>(hr),
                    static_cast<unsigned>(s.Support1), static_cast<unsigned>(s.Support2), *out);
    }
}

// ---- Command-list slots -------------------------------------------------------------------------------------------
ID3D12Resource* engine_resource(CommandListRecord* l, D3D12DDI_HRESOURCE h) noexcept {
    auto* r = record_of<ResourceRecord>(h.pDrvPrivate, Tag::Resource, l->h.device);
    return r ? static_cast<ID3D12Resource*>(r->h.engine) : nullptr;
}

void APIENTRY copy_buffer_region(D3D12DDI_HCOMMANDLIST hlist, D3D12DDIARG_BUFFER_PLACEMENT dst,
                                 D3D12DDIARG_BUFFER_PLACEMENT src, UINT64 bytes) {
    CommandListRecord* l = list_of(hlist, "CopyBufferRegion");
    if (!l) return;
    ID3D12Resource* d = engine_resource(l, dst.BaseAddress.UMD.hResource);
    ID3D12Resource* s = engine_resource(l, src.BaseAddress.UMD.hResource);
    if (!d || !s) {
        l->h.device->report_list(l->rt, E_INVALIDARG);
        return;
    }
    const UINT64 dst_offset = dst.BaseAddress.UMD.Offset, src_offset = src.BaseAddress.UMD.Offset;
    markers_before_gpu_op(l);
    record(l, [=](ID3D12GraphicsCommandList* e) { e->CopyBufferRegion(d, dst_offset, s, src_offset, bytes); });
}

// L51 pfnAtomicCopyBufferRegion (PFND3D12DDI_COPYBUFFERREGION_0003). The runtime lowers
// AtomicCopyBufferUINT / AtomicCopyBufferUINT64 to a 4- or 8-byte call surrounded by RANGED barriers
// (with D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ATOMIC_COPY or D3D12DDI_RANGED_BARRIER_FLAG_*_0094).
void APIENTRY atomic_copy_buffer_region(D3D12DDI_HCOMMANDLIST hlist, D3D12DDIARG_BUFFER_PLACEMENT dst,
                                        D3D12DDIARG_BUFFER_PLACEMENT src, UINT64 bytes) {
    CommandListRecord* l = list_of(hlist, "AtomicCopyBufferRegion");
    if (!l) return;
    ID3D12Resource* d = engine_resource(l, dst.BaseAddress.UMD.hResource);
    ID3D12Resource* s = engine_resource(l, src.BaseAddress.UMD.hResource);
    const UINT64 dst_offset = dst.BaseAddress.UMD.Offset, src_offset = src.BaseAddress.UMD.Offset;
    if (!d || !s || (bytes != 4 && bytes != 8) || (dst_offset & (bytes - 1)) != 0 ||
        (src_offset & (bytes - 1)) != 0 || dst_offset > UINT64_MAX - bytes || src_offset > UINT64_MAX - bytes) {
        l->h.device->report_list(l->rt, E_INVALIDARG);
        return;
    }
    auto* l1 = list_as<ID3D12GraphicsCommandList1>(l);
    if (!l1) return;                                    // reported as E_NOINTERFACE by list_as
    markers_before_gpu_op(l);
    record(l, [=](ID3D12GraphicsCommandList*) {
        if (bytes == 4)
            l1->AtomicCopyBufferUINT(d, dst_offset, s, src_offset, 0, nullptr, nullptr);
        else
            l1->AtomicCopyBufferUINT64(d, dst_offset, s, src_offset, 0, nullptr, nullptr);
        l1->Release();
    });
}

UINT block_size(DXGI_FORMAT f) noexcept {
    return ((f >= DXGI_FORMAT_BC1_TYPELESS && f <= DXGI_FORMAT_BC5_SNORM) ||
            (f >= DXGI_FORMAT_BC6H_TYPELESS && f <= DXGI_FORMAT_BC7_UNORM_SRGB))
               ? 4u
               : 1u;
}

// D3D12's placed footprint has no slice pitch: the engine derives it as the row pitch times the footprint's rows of
// blocks. The runtime's pitched layouts do carry one, and a placement of several slices whose slice pitch differs
// from the derived one cannot be stated as a footprint. Such a placement is answered with split_pitch = its slice
// pitch, and copy_texture_region copies it one slice at a time, slice n at Offset + n x SlicePitch. A slice pitch
// below the derived one would overlap the slices and stays refused (272 and 273: The Ascent lost its device to that
// E_NOTIMPL for a BC1 volume, the derived pitch taken from its texel height as if it counted rows of blocks). The
// first of each kind is logged on the debugger's output too (a game's stderr goes nowhere): two lines a process at
// most.
HRESULT pitched_slices(const char* kind, DXGI_FORMAT format, UINT width, UINT height, UINT depth, UINT pitch,
                       UINT slice_pitch, UINT rows, UINT64& split_pitch) noexcept {
    const uint64_t derived = static_cast<uint64_t>(pitch) * rows;
    if (depth <= 1 || slice_pitch == derived) return S_OK;
    const bool split = slice_pitch > derived;
    static std::atomic<bool> once_split{false}, once_refused{false};
    if (!(split ? once_split : once_refused).exchange(true))
        log_refusal("CopyTextureRegion: %s placement format %u, %u x %u x %u, pitch %u, slice pitch %u, "
                    "derived %llu: %s",
                    kind, static_cast<unsigned>(format), width, height, depth, pitch, slice_pitch,
                    static_cast<unsigned long long>(derived),
                    split ? "copied one slice at a time" : "refused (E_NOTIMPL)");
    if (!split) return E_NOTIMPL;
    split_pitch = slice_pitch;
    return S_OK;
}

HRESULT copy_location(CommandListRecord* l, const D3D12DDIARG_BUFFER_PLACEMENT* p, const D3D12DDIARG_PLACED_RESOURCE& r,
                      D3D12_TEXTURE_COPY_LOCATION& out, UINT64& split_pitch, const char** why = nullptr) noexcept {
    auto fail = [why](const char* reason, HRESULT hr) noexcept {
        if (why) *why = reason;
        return hr;
    };
    split_pitch = 0;
    if (!p) return fail("null placement", E_INVALIDARG);
    out = D3D12_TEXTURE_COPY_LOCATION{};
    out.pResource = engine_resource(l, p->BaseAddress.UMD.hResource);
    if (!out.pResource) return fail("invalid resource", E_INVALIDARG);
    switch (r.Layout) {
    case D3D12DDI_RL_SELECT_SUBRESOURCE:
        if (p->BaseAddress.UMD.Offset > UINT32_MAX) return fail("subresource index overflow", E_INVALIDARG);
        out.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        out.SubresourceIndex = static_cast<UINT>(p->BaseAddress.UMD.Offset);
        return S_OK;
    case D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED: {
        // The physical size is in texels, rounded up to whole blocks (d3d12umddi.h's "Block dimensions"), not in
        // blocks: 273's BC1 volume came as 32 x 32 x 32, pitch 256, slice pitch 2048 = 8 rows of blocks, which only
        // texels explain (32 blocks a row would need 32 rows, 8192 bytes a slice). Multiplied by the block size it
        // was a footprint four times too wide and too high: clamped to the image in 2D, a fourfold slice pitch in 3D.
        const auto* f = static_cast<const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT*>(r.pLayout);
        if (!f) return fail("null physical layout", E_INVALIDARG);
        const UINT bs = block_size(f->Format);
        HRESULT hr = pitched_slices("physical", f->Format, f->PhysicalWidth, f->PhysicalHeight, f->PhysicalDepth,
                                    f->Pitch, f->SlicePitch, (f->PhysicalHeight + bs - 1) / bs, split_pitch);
        if (FAILED(hr)) return fail("physical pitched_slices", hr);
        out.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        out.PlacedFootprint.Offset = p->BaseAddress.UMD.Offset;
        out.PlacedFootprint.Footprint = {f->Format, f->PhysicalWidth, f->PhysicalHeight, f->PhysicalDepth, f->Pitch};
        return S_OK;
    }
    case D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED: {
        const auto* f = static_cast<const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT*>(r.pLayout);
        if (!f) return fail("null virtual layout", E_INVALIDARG);
        // The footprint is the virtual size; the engine's rows of blocks follow from its height.
        const UINT bs = block_size(f->Format);
        HRESULT hr = pitched_slices("virtual", f->Format, f->VirtualWidth, f->VirtualHeight, f->VirtualDepth,
                                    f->Pitch, f->SlicePitch, (f->VirtualHeight + bs - 1) / bs, split_pitch);
        if (FAILED(hr)) return fail("virtual pitched_slices", hr);
        out.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        out.PlacedFootprint.Offset = p->BaseAddress.UMD.Offset;
        out.PlacedFootprint.Footprint = {f->Format, f->VirtualWidth, f->VirtualHeight, f->VirtualDepth, f->Pitch};
        return S_OK;
    }
    default:
        return fail("unknown placement layout", E_INVALIDARG);
    }
}

// The first virtual placement of a process, as the slot received it. The engine's footprint takes the virtual size;
// the line shows the physical size, both pitches, the offset and the box that came with it.
LogOnce g_virtual_placement;

void log_virtual_placement(const char* side, const D3D12DDIARG_BUFFER_PLACEMENT* p,
                           const D3D12DDIARG_PLACED_RESOURCE& r, const D3D12DDI_BOX* box) noexcept {
    if (r.Layout != D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED || g_virtual_placement.done()) return;
    const auto* f = static_cast<const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT*>(r.pLayout);
    if (!p || !f || !g_virtual_placement.first()) return;
    char b[96] = "none";
    if (box)
        std::snprintf(b, sizeof(b), "(%ld, %ld, %ld) to (%ld, %ld, %ld)", box->Left, box->Top, box->Front, box->Right,
                      box->Bottom, box->Back);
    log_refusal("CopyTextureRegion: first virtual placement, %s: format %u, virtual %u x %u x %u, physical %u x %u x "
                "%u, pitch %u, slice pitch %u, offset %llu, box %s",
                side, static_cast<unsigned>(f->Format), f->VirtualWidth, f->VirtualHeight, f->VirtualDepth,
                f->PhysicalWidth, f->PhysicalHeight, f->PhysicalDepth, f->Pitch, f->SlicePitch,
                static_cast<unsigned long long>(p->BaseAddress.UMD.Offset), b);
}

// Copies between a footprint and a depth-stencil texture: Vulkan wants a multiple of 4 as the buffer offset of a
// depth or stencil aspect, and the engine states no restriction (UnrestrictedBufferTextureCopyPitchSupported). The
// first such copy of a process is logged, and the first whose footprint offset is not a multiple of 4: two lines at
// most, the same one when the first copy is that. Once the first is written, only a footprint at an offset not a
// multiple of 4 makes a copy read the texture's record; once both are, a copy costs two relaxed loads.
LogOnce g_depth_copy, g_depth_copy_unaligned;

bool depth_stencil_texture(const D3D12_RESOURCE_DESC1& desc) noexcept {
    switch (desc.Format) {
    case DXGI_FORMAT_D16_UNORM: case DXGI_FORMAT_D24_UNORM_S8_UINT: case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        return true;
    default:
        return (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0;
    }
}

void log_depth_copy(CommandListRecord* l, const D3D12DDIARG_BUFFER_PLACEMENT* pdst,
                    const D3D12_TEXTURE_COPY_LOCATION& d, const D3D12DDIARG_BUFFER_PLACEMENT* psrc,
                    const D3D12_TEXTURE_COPY_LOCATION& s) noexcept {
    if (g_depth_copy.done() && g_depth_copy_unaligned.done()) return;
    constexpr auto kIndex = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    constexpr auto kFootprint = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    const bool up = d.Type == kIndex && s.Type == kFootprint;
    if (!up && !(d.Type == kFootprint && s.Type == kIndex)) return;
    const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& f = (up ? s : d).PlacedFootprint;
    if (g_depth_copy.done() && f.Offset % 4 == 0) return;
    const auto* r = record_of<ResourceRecord>((up ? pdst : psrc)->BaseAddress.UMD.hResource.pDrvPrivate, Tag::Resource,
                                              l->h.device);
    if (!r || !depth_stencil_texture(r->desc)) return;
    const UINT subresource = (up ? d : s).SubresourceIndex;
    const bool first = g_depth_copy.first();
    const bool first_unaligned = f.Offset % 4 != 0 && g_depth_copy_unaligned.first();
    if (!first && !first_unaligned) return;
    const UINT mips = r->desc.MipLevels ? r->desc.MipLevels : 1;
    const UINT layers =
        r->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1 : std::max<UINT>(1, r->desc.DepthOrArraySize);
    log_refusal("CopyTextureRegion: first depth-stencil copy%s, %s a footprint: resource format %u, subresource %u, "
                "plane %u, footprint format %u, offset %llu (%% 4 = %u, %% 512 = %u), pitch %u",
                first_unaligned ? " with an offset not a multiple of 4" : "", up ? "from" : "to",
                static_cast<unsigned>(r->desc.Format), subresource, subresource / (mips * layers),
                static_cast<unsigned>(f.Footprint.Format), static_cast<unsigned long long>(f.Offset),
                static_cast<unsigned>(f.Offset % 4), static_cast<unsigned>(f.Offset % 512), f.Footprint.RowPitch);
}

// One CopyTextureRegion of a split placement as one engine copy per slice. Handles footprint <-> subresource as well as
// 3D footprint -> footprint copies where either or both sides carry an explicit slice pitch. Source slices come from
// the box (or the whole source footprint / source subresource); destination slices start at z.
HRESULT copy_slices(CommandListRecord* l, const D3D12_TEXTURE_COPY_LOCATION& d, UINT64 dpitch, UINT x, UINT y, UINT z,
                    const D3D12_TEXTURE_COPY_LOCATION& s, UINT64 spitch, const ResourceRecord* src, bool has_box,
                    const D3D12_BOX& b, const char** why = nullptr) noexcept {
    auto fail = [why](const char* reason, HRESULT hr) noexcept {
        if (why) *why = reason;
        return hr;
    };
    const bool dst_fp = d.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    const bool src_fp = s.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    if ((dpitch && !dst_fp) || (spitch && !src_fp)) return fail("split pitch on non-footprint", E_INVALIDARG);
    if ((!dst_fp && d.Type != D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX) ||
        (!src_fp && s.Type != D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX))
        return fail("invalid copy location type", E_INVALIDARG);
    const bool fp_to_fp = dst_fp && src_fp;
    const bool src_split = spitch != 0;
    D3D12_BOX area = b;
    if (!has_box) {
        if (src_fp) {
            const D3D12_SUBRESOURCE_FOOTPRINT& f = s.PlacedFootprint.Footprint;
            area = {0, 0, 0, f.Width, f.Height, f.Depth};
        } else {
            if (!src) return fail("null source record", E_INVALIDARG);
            const D3D12_RESOURCE_DESC1& desc = src->desc;
            const UINT mips = desc.MipLevels ? desc.MipLevels : 1;
            const UINT mip = s.SubresourceIndex % mips;
            const UINT depth = desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? desc.DepthOrArraySize : 1;
            area = {0, 0, 0, static_cast<UINT>(std::max<UINT64>(1, desc.Width >> mip)),
                    std::max(1u, desc.Height >> mip), std::max(1u, depth >> mip)};
        }
    }
    if (area.back <= area.front) return S_OK;
    auto derived_slice_pitch = [](const D3D12_SUBRESOURCE_FOOTPRINT& f) noexcept -> UINT64 {
        const UINT bs = block_size(f.Format);
        const UINT64 rows = (static_cast<UINT64>(f.Height) + bs - 1ull) / bs;
        return static_cast<UINT64>(f.RowPitch) * rows;
    };
    const UINT64 slices = static_cast<UINT64>(area.back) - area.front;
    if (static_cast<UINT64>(z) + (slices - 1ull) > UINT32_MAX) return fail("dst z overflow", E_INVALIDARG);
    const UINT64 last_src = static_cast<UINT64>(area.back) - 1ull;
    const UINT64 last_dst = static_cast<UINT64>(z) + (slices - 1ull);
    const UINT64 eff_spitch =
        fp_to_fp ? (spitch ? spitch : derived_slice_pitch(s.PlacedFootprint.Footprint)) : spitch;
    const UINT64 eff_dpitch =
        fp_to_fp ? (dpitch ? dpitch : derived_slice_pitch(d.PlacedFootprint.Footprint)) : dpitch;
    if (eff_spitch && last_src > (UINT64_MAX - s.PlacedFootprint.Offset) / eff_spitch)
        return fail("src slice offset overflow", E_INVALIDARG);
    if (eff_dpitch && last_dst > (UINT64_MAX - d.PlacedFootprint.Offset) / eff_dpitch)
        return fail("dst slice offset overflow", E_INVALIDARG);
    record(l, [=](ID3D12GraphicsCommandList* e) {
        for (UINT n = area.front; n < area.back; ++n) {
            D3D12_TEXTURE_COPY_LOCATION dn = d, sn = s;
            D3D12_BOX bn = area;
            UINT zn = z + (n - area.front);
            if (fp_to_fp) {
                // Both sides are placed footprints: advance each slice offset and collapse Depth to 1.
                sn.PlacedFootprint.Offset += static_cast<UINT64>(n) * eff_spitch;
                sn.PlacedFootprint.Footprint.Depth = 1;
                dn.PlacedFootprint.Offset += static_cast<UINT64>(zn) * eff_dpitch;
                dn.PlacedFootprint.Footprint.Depth = 1;
                bn.front = 0;
                bn.back = 1;
                zn = 0;
            } else if (src_split) {
                // Slice n of the source footprint, one slice deep, to destination slice z + (n - front).
                sn.PlacedFootprint.Offset += static_cast<UINT64>(n) * eff_spitch;
                sn.PlacedFootprint.Footprint.Depth = 1;
                bn.front = 0;
                bn.back = 1;
            } else {
                // Source slice n to footprint slice zn, each slice its own one-slice-deep footprint.
                dn.PlacedFootprint.Offset += static_cast<UINT64>(zn) * eff_dpitch;
                dn.PlacedFootprint.Footprint.Depth = 1;
                bn.front = n;
                bn.back = n + 1;
                zn = 0;
            }
            e->CopyTextureRegion(&dn, x, y, zn, &sn, &bn);
        }
    });
    return S_OK;
}

// One side of a copy in the engine's elements (internal.h, StoredFormat): a footprint of a stored video format becomes
// one of its storage, as many elements wide as its pixels fill. The answer is the side's pixels per element, from the
// footprint's format or from the record of the subresource's resource; x and the box are the caller's to divide.
UINT stored_side(CommandListRecord* l, const D3D12DDIARG_BUFFER_PLACEMENT* p,
                 D3D12_TEXTURE_COPY_LOCATION& loc) noexcept {
    if (loc.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT) {
        D3D12_SUBRESOURCE_FOOTPRINT& f = loc.PlacedFootprint.Footprint;
        const StoredFormat* s = stored_format(f.Format);
        if (!s) return 1;
        f.Format = s->storage;
        f.Width = (f.Width + s->pixels - 1) / s->pixels;
        return s->pixels;
    }
    const auto* r = record_of<ResourceRecord>(p->BaseAddress.UMD.hResource.pDrvPrivate, Tag::Resource, l->h.device);
    const StoredFormat* s = r ? stored_format(r->stored_from) : nullptr;
    return s ? s->pixels : 1;
}

// ---- BD-453: cross-adapter emulated texture copy & barrier helpers ----------------------------------------------
HRESULT ensure_xa_swizzle_pipeline(DeviceContext* c) noexcept {
    AcquireSRWLockExclusive(&c->xa_lock);
    if (c->xa_swizzle_rs && c->xa_swizzle_pso) {
        ReleaseSRWLockExclusive(&c->xa_lock);
        return S_OK;
    }
    D3D12DDI_ROOT_PARAMETER_0013 params[3]{};
    params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_SRV;
    params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
    params[0].Descriptor = {0, 0, D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_DATA_VOLATILE};
    params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
    params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
    params[1].Descriptor = {0, 0, D3D12DDI_ROOT_DESCRIPTOR_FLAG_0013_DATA_VOLATILE};
    params[2].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[2].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
    params[2].Constants = {0, 0, 18};
    const D3D12DDI_ROOT_SIGNATURE_0013 rs_desc{3, params, 0, nullptr, D3D12DDI_ROOT_SIGNATURE_FLAG_NONE};
    std::vector<uint8_t> blob;
    HRESULT hr = serialize_root_signature(&rs_desc, blob);
    ID3D12RootSignature* rs = nullptr;
    ID3D12PipelineState* pso = nullptr;
    if (SUCCEEDED(hr))
        hr = c->device->CreateRootSignature(0, blob.data(), blob.size(), __uuidof(ID3D12RootSignature),
                                            reinterpret_cast<void**>(&rs));
    if (SUCCEEDED(hr)) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc{};
        pso_desc.pRootSignature = rs;
        pso_desc.CS = {cross_adapter::g_std_swizzle_cs, sizeof(cross_adapter::g_std_swizzle_cs)};
        hr = c->device->CreateComputePipelineState(&pso_desc, __uuidof(ID3D12PipelineState),
                                                   reinterpret_cast<void**>(&pso));
    }
    if (SUCCEEDED(hr) && rs && pso) {
        c->xa_swizzle_rs = rs;
        c->xa_swizzle_pso = pso;
    } else {
        if (pso) pso->Release();
        if (rs) rs->Release();
        if (SUCCEEDED(hr)) hr = E_UNEXPECTED;
    }
    ReleaseSRWLockExclusive(&c->xa_lock);
    return hr;
}

HRESULT ensure_xa_scratch(CommandListRecord* l, uint64_t bytes, ID3D12Resource** out) noexcept {
    *out = nullptr;
    if (!bytes) return S_OK;
    auto* pool = record_of<CommandPoolRecord>(l->pool, Tag::CommandPool, l->h.device);
    if (!pool) return E_INVALIDARG;
    if (bytes > UINT64_MAX - 65535ull) return E_OUTOFMEMORY;
    const uint64_t need = (bytes + 65535ull) & ~65535ull;
    if (pool->xa_scratch && pool->xa_scratch_size >= need) {
        *out = pool->xa_scratch;
        return S_OK;
    }
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Alignment = 0;
    rd.Width = need;
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc = {1, 0};
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ID3D12Resource* buf = nullptr;
    HRESULT hr = S_OK;
    {
        PoolTagScope tag_scope(l->h.device, pool->alloc_tag);
        hr = l->h.device->device->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, __uuidof(ID3D12Resource),
            reinterpret_cast<void**>(&buf));
    }
    if (FAILED(hr) || !buf) return FAILED(hr) ? hr : E_UNEXPECTED;
    if (pool->xa_scratch) {
        auto* node = make_new<CommandPoolRecord::XaScratchNode>(pool->xa_scratch, pool->xa_scratch_retired);
        if (!node) {
            buf->Release();
            return E_OUTOFMEMORY;
        }
        pool->xa_scratch_retired = node;
    }
    pool->xa_scratch = buf;
    pool->xa_scratch_size = need;
    *out = buf;
    return S_OK;
}

D3D12_TEXTURE_COPY_LOCATION xa_row_major_footprint(const ResourceRecord* r) noexcept {
    D3D12_TEXTURE_COPY_LOCATION loc{};
    loc.pResource = static_cast<ID3D12Resource*>(r->h.engine);
    loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    loc.PlacedFootprint.Offset = 0;
    // vkd3d-proton has no vkd3d_formats[] entry for R10G10B10_XR_BIAS_A2_UNORM; remap to bit-compatible 32-bit
    // R10G10B10A2_UNORM so RowMajor2D <-> SUBRESOURCE_INDEX copies preserve all 32 bits losslessly.
    loc.PlacedFootprint.Footprint.Format =
        r->desc.Format == DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM ? DXGI_FORMAT_R10G10B10A2_UNORM : r->desc.Format;
    loc.PlacedFootprint.Footprint.Width = static_cast<UINT>(r->desc.Width);
    loc.PlacedFootprint.Footprint.Height = r->desc.Height;
    loc.PlacedFootprint.Footprint.Depth = 1;
    loc.PlacedFootprint.Footprint.RowPitch = r->xa_row_pitch;
    return loc;
}

void xa_emit_buffer_rows(ID3D12GraphicsCommandList* e, ID3D12Resource* dst_buf, uint64_t dst_base, uint64_t dst_row_pitch,
                         uint64_t dst_slice_pitch, ID3D12Resource* src_buf, uint64_t src_base, uint64_t src_row_pitch,
                         uint64_t src_slice_pitch, uint32_t row_bytes, uint32_t rows, uint32_t slices) noexcept {
    for (uint32_t dz = 0; dz < slices; ++dz) {
        for (uint32_t dy = 0; dy < rows; ++dy) {
            e->CopyBufferRegion(dst_buf, dst_base + uint64_t(dz) * dst_slice_pitch + uint64_t(dy) * dst_row_pitch,
                                src_buf, src_base + uint64_t(dz) * src_slice_pitch + uint64_t(dy) * src_row_pitch,
                                row_bytes);
        }
    }
}

void xa_emit_swizzle_copy_queue(ID3D12GraphicsCommandList* e, ID3D12Resource* swz_buf,
                                const cross_adapter::SwizzleSpec& spec, const cross_adapter::SwizzleSubresource& sub,
                                uint32_t swz_ox, uint32_t swz_oy, uint32_t swz_oz, ID3D12Resource* lin_buf,
                                uint64_t lin_base, uint64_t lin_row_pitch, uint64_t lin_slice_pitch, uint32_t copy_bx,
                                uint32_t copy_by, uint32_t copy_d, bool encode) noexcept {
    // In every 2D and 3D standard-swizzle pattern, x_mask & 0xF == 0xF, so each 16-byte aligned span along X
    // inside a tile is contiguous.
    const uint32_t span_elems = 16u / spec.bpe;
    for (uint32_t dz = 0; dz < copy_d; ++dz) {
        const uint32_t sz = swz_oz + dz;
        const uint32_t tz = sz / spec.tile_d;
        const uint32_t lz = sz & (spec.tile_d - 1u);
        for (uint32_t dy = 0; dy < copy_by; ++dy) {
            const uint32_t sy = swz_oy + dy;
            const uint32_t ty = sy / spec.tile_h;
            const uint32_t ly = sy & (spec.tile_h - 1u);
            const uint64_t lin_row = lin_base + uint64_t(dz) * lin_slice_pitch + uint64_t(dy) * lin_row_pitch;
            for (uint32_t dx = 0; dx < copy_bx;) {
                const uint32_t sx = swz_ox + dx;
                const uint32_t tx = sx / spec.tile_w;
                const uint32_t lx = sx & (spec.tile_w - 1u);
                const uint32_t to_16b = span_elems - (lx & (span_elems - 1u));
                const uint32_t to_end = copy_bx - dx;
                const uint32_t run = to_16b < to_end ? to_16b : to_end;
                const uint64_t tile_idx = (uint64_t(tz) * sub.tiles_y + ty) * sub.tiles_x + tx;
                const uint64_t swz_addr =
                    sub.offset + (tile_idx << 16) + cross_adapter::swizzle_tile_offset(lx, ly, lz, spec);
                const uint64_t lin_addr = lin_row + uint64_t(dx) * spec.bpe;
                const uint64_t bytes = uint64_t(run) * spec.bpe;
                if (encode) e->CopyBufferRegion(swz_buf, swz_addr, lin_buf, lin_addr, bytes);
                else e->CopyBufferRegion(lin_buf, lin_addr, swz_buf, swz_addr, bytes);
                dx += run;
            }
        }
    }
}

struct XaSwizzleDispatchParams {
    uint32_t copyW, copyH, copyD, bpe;
    uint32_t linBase, linRowPitch, linSlicePitch;
    uint32_t swzBase, swzTilesX, swzTilesY;
    uint32_t tileW, tileH, tileD;
    uint32_t xMask, yMask, zMask;
    uint32_t swzOriginXY, swzOriginZDir;
};
static_assert(sizeof(XaSwizzleDispatchParams) == 18 * sizeof(uint32_t));

// Stages a 12-bpp (R32G32B32_*) CopyTextureRegion between a PLACED_FOOTPRINT whose RowPitch is not a multiple of 12
// and a SUBRESOURCE_INDEX texture through xa_scratch at LCM(256, 12) = 768-byte pitch so Vulkan's bufferRowLength
// (RowPitch / 12) is exact. Handles both emulated RowMajor2D cross-adapter footprints and ordinary UPLOAD/READBACK
// footprints on any command list type.
HRESULT copy_12bpp_unaligned_footprint(CommandListRecord* l, const ResourceRecord* dst_rec,
                                       const D3D12_TEXTURE_COPY_LOCATION& d, UINT64 dpitch, UINT x, UINT y, UINT z,
                                       const ResourceRecord* src_rec, const D3D12_TEXTURE_COPY_LOCATION& s,
                                       UINT64 spitch, bool has_box, const D3D12_BOX& box_in) noexcept {
    const bool to_fp = d.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT &&
                       s.Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    const bool from_fp = d.Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX &&
                         s.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    if (!to_fp && !from_fp) return E_INVALIDARG;

    const D3D12_TEXTURE_COPY_LOCATION& fp_loc = to_fp ? d : s;
    const D3D12_SUBRESOURCE_FOOTPRINT& fp = fp_loc.PlacedFootprint.Footprint;
    const uint64_t pitch = fp.RowPitch;
    const uint64_t base_off = fp_loc.PlacedFootprint.Offset;
    if (!pitch || !fp.Width || !fp.Height || !fp.Depth) return E_INVALIDARG;
    const uint64_t split_pitch = to_fp ? dpitch : spitch;
    if (!split_pitch && fp.Height > UINT64_MAX / pitch) return E_INVALIDARG;
    const uint64_t slice_pitch = split_pitch ? split_pitch : pitch * uint64_t{fp.Height};

    D3D12_BOX b = box_in;
    if (!has_box) {
        if (to_fp) {
            if (!src_rec) return E_INVALIDARG;
            const UINT mips = src_rec->desc.MipLevels ? src_rec->desc.MipLevels : 1u;
            const UINT mip = s.SubresourceIndex % mips;
            const UINT depth = src_rec->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D
                                   ? src_rec->desc.DepthOrArraySize
                                   : 1u;
            b = {0, 0, 0, static_cast<UINT>(std::max<UINT64>(1, src_rec->desc.Width >> mip)),
                 std::max(1u, src_rec->desc.Height >> mip), std::max(1u, depth >> mip)};
        } else {
            b = {0, 0, 0, fp.Width, fp.Height, fp.Depth};
        }
    }
    if (b.right <= b.left || b.bottom <= b.top || b.back <= b.front) return S_OK;
    const uint64_t copy_w = uint64_t{b.right} - b.left;
    const uint64_t copy_h = uint64_t{b.bottom} - b.top;
    const uint64_t copy_d = uint64_t{b.back} - b.front;

    const uint64_t fp_x = to_fp ? uint64_t{x} : uint64_t{b.left};
    const uint64_t fp_y = to_fp ? uint64_t{y} : uint64_t{b.top};
    const uint64_t fp_z = to_fp ? uint64_t{z} : uint64_t{b.front};
    if (fp_x + copy_w > fp.Width || fp_y + copy_h > fp.Height || fp_z + copy_d > fp.Depth) return E_INVALIDARG;
    if (from_fp && dst_rec) {
        const UINT dmips = dst_rec->desc.MipLevels ? dst_rec->desc.MipLevels : 1u;
        const UINT dmip = d.SubresourceIndex % dmips;
        const uint64_t dst_w = std::max<uint64_t>(1, dst_rec->desc.Width >> dmip);
        const uint64_t dst_h = std::max<uint64_t>(1, dst_rec->desc.Height >> dmip);
        const uint64_t dst_d = dst_rec->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D
                                   ? std::max<uint64_t>(1, dst_rec->desc.DepthOrArraySize >> dmip)
                                   : 1ull;
        if (uint64_t{x} + copy_w > dst_w || uint64_t{y} + copy_h > dst_h || uint64_t{z} + copy_d > dst_d)
            return E_INVALIDARG;
    }

    const ResourceRecord* fp_rec = to_fp ? dst_rec : src_rec;
    const uint64_t fp_limit =
        fp_rec ? (fp_rec->xa_emulation ? fp_rec->xa_alloc_size : fp_rec->desc.Width) : UINT64_MAX;
    const uint64_t last_slice = fp_z + copy_d - 1ull;
    const uint64_t last_row = fp_y + copy_h - 1ull;
    const uint64_t last_row_bytes = (fp_x + copy_w) * 12ull;
    if ((last_slice && last_slice > (UINT64_MAX - base_off) / slice_pitch) ||
        base_off + last_slice * slice_pitch > fp_limit)
        return E_INVALIDARG;
    const uint64_t last_slice_off = base_off + last_slice * slice_pitch;
    if ((last_row && last_row > (UINT64_MAX - last_slice_off) / pitch) ||
        last_slice_off + last_row * pitch > fp_limit ||
        last_row_bytes > fp_limit - (last_slice_off + last_row * pitch))
        return E_INVALIDARG;

    if (copy_w > 0xFFFFFFFFull / 12ull) return E_OUTOFMEMORY;
    const uint64_t row_bytes64 = copy_w * 12ull;
    const uint64_t scratch_pitch64 = ((row_bytes64 + 767ull) / 768ull) * 768ull;
    if (scratch_pitch64 > 0xFFFFFFFFull || copy_h > 0xFFFFFFFFull / scratch_pitch64) return E_OUTOFMEMORY;
    const uint64_t scratch_slice64 = scratch_pitch64 * copy_h;
    if (copy_d > 0xFFFFFFFFull / scratch_slice64) return E_OUTOFMEMORY;
    const uint64_t scratch_bytes = scratch_slice64 * copy_d;
    ID3D12Resource* scratch = nullptr;
    const HRESULT hr_sc = ensure_xa_scratch(l, scratch_bytes, &scratch);
    if (FAILED(hr_sc)) return hr_sc;

    D3D12_TEXTURE_COPY_LOCATION sc_loc{};
    sc_loc.pResource = scratch;
    sc_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    sc_loc.PlacedFootprint.Offset = 0;
    sc_loc.PlacedFootprint.Footprint.Format = fp.Format;
    sc_loc.PlacedFootprint.Footprint.Width = static_cast<UINT>(copy_w);
    sc_loc.PlacedFootprint.Footprint.Height = static_cast<UINT>(copy_h);
    sc_loc.PlacedFootprint.Footprint.Depth = static_cast<UINT>(copy_d);
    sc_loc.PlacedFootprint.Footprint.RowPitch = static_cast<UINT>(scratch_pitch64);

    const uint64_t fp_base = base_off + fp_z * slice_pitch + fp_y * pitch + fp_x * 12ull;
    const uint32_t row_bytes = static_cast<uint32_t>(row_bytes64);
    const uint32_t copy_h_u32 = static_cast<uint32_t>(copy_h);
    const uint32_t copy_d_u32 = static_cast<uint32_t>(copy_d);
    ID3D12Resource* fp_buf = fp_loc.pResource;
    const bool use_compute_barriers =
        l->type == D3D12_COMMAND_LIST_TYPE_DIRECT || l->type == D3D12_COMMAND_LIST_TYPE_COMPUTE;
    const D3D12_RESOURCE_STATES scratch_read_all =
        use_compute_barriers
            ? (D3D12_RESOURCE_STATE_COPY_SOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
            : D3D12_RESOURCE_STATE_COPY_SOURCE;

    record(l, [=](ID3D12GraphicsCommandList* e) {
        const auto tr = [](ID3D12GraphicsCommandList* cl, ID3D12Resource* res, D3D12_RESOURCE_STATES before,
                           D3D12_RESOURCE_STATES after) noexcept {
            D3D12_RESOURCE_BARRIER rb{};
            rb.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            rb.Transition.pResource = res;
            rb.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            rb.Transition.StateBefore = before;
            rb.Transition.StateAfter = after;
            cl->ResourceBarrier(1, &rb);
        };
        tr(e, scratch, scratch_read_all, D3D12_RESOURCE_STATE_COPY_DEST);
        if (to_fp) {
            D3D12_TEXTURE_COPY_LOCATION dloc = sc_loc;
            D3D12_TEXTURE_COPY_LOCATION sloc = s;
            D3D12_BOX sb = b;
            e->CopyTextureRegion(&dloc, 0, 0, 0, &sloc, has_box ? &sb : nullptr);
            tr(e, scratch, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
            xa_emit_buffer_rows(e, fp_buf, fp_base, pitch, slice_pitch, scratch, 0, scratch_pitch64, scratch_slice64,
                                row_bytes, copy_h_u32, copy_d_u32);
        } else {
            xa_emit_buffer_rows(e, scratch, 0, scratch_pitch64, scratch_slice64, fp_buf, fp_base, pitch, slice_pitch,
                                row_bytes, copy_h_u32, copy_d_u32);
            tr(e, scratch, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
            D3D12_TEXTURE_COPY_LOCATION dloc = d;
            D3D12_TEXTURE_COPY_LOCATION sloc = sc_loc;
            e->CopyTextureRegion(&dloc, x, y, z, &sloc, nullptr);
        }
    });
    return S_OK;
}

// Emulates CopyTextureRegion when dst_rec and/or src_rec uses cross-adapter emulation (RowMajor2D or StdSwizzle64KB).
HRESULT xa_copy_texture_region(CommandListRecord* l, const ResourceRecord* dst_rec,
                               const D3D12_TEXTURE_COPY_LOCATION& d_in, UINT64 dpitch, UINT x, UINT y, UINT z,
                               const ResourceRecord* src_rec, const D3D12_TEXTURE_COPY_LOCATION& s_in, UINT64 spitch,
                               bool has_box, const D3D12_BOX& box_in) noexcept {
    const auto dst_emu = dst_rec ? static_cast<cross_adapter::Emulation>(dst_rec->xa_emulation)
                                 : cross_adapter::Emulation::None;
    const auto src_emu = src_rec ? static_cast<cross_adapter::Emulation>(src_rec->xa_emulation)
                                 : cross_adapter::Emulation::None;
    const bool dst_rm = dst_emu == cross_adapter::Emulation::RowMajor2D;
    const bool src_rm = src_emu == cross_adapter::Emulation::RowMajor2D;
    const bool dst_swz = dst_emu == cross_adapter::Emulation::StdSwizzle64KB;
    const bool src_swz = src_emu == cross_adapter::Emulation::StdSwizzle64KB;

    const auto transition = [](ID3D12GraphicsCommandList* e, ID3D12Resource* res, D3D12_RESOURCE_STATES before,
                               D3D12_RESOURCE_STATES after) noexcept {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = res;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = before;
        b.Transition.StateAfter = after;
        e->ResourceBarrier(1, &b);
    };
    const bool xa_use_compute_barriers =
        l->type == D3D12_COMMAND_LIST_TYPE_DIRECT || l->type == D3D12_COMMAND_LIST_TYPE_COMPUTE;
    const D3D12_RESOURCE_STATES scratch_read_all =
        xa_use_compute_barriers
            ? (D3D12_RESOURCE_STATE_COPY_SOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
            : D3D12_RESOURCE_STATE_COPY_SOURCE;

    // Case 1: RowMajor2D <-> normal SUBRESOURCE_INDEX texture (single native CopyTextureRegion with PLACED_FOOTPRINT).
    if (!dst_swz && !src_swz) {
        if (dst_rm && !src_rm && s_in.Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX) {
            D3D12_TEXTURE_COPY_LOCATION d = xa_row_major_footprint(dst_rec);
            D3D12_TEXTURE_COPY_LOCATION s = s_in;
            D3D12_BOX b = box_in;
            UINT dst_x = x;
            if (const StoredFormat* sf = src_rec ? stored_format(src_rec->stored_from) : nullptr) {
                d.PlacedFootprint.Footprint.Format = sf->view;
                if (sf->pixels > 1) {
                    d.PlacedFootprint.Footprint.Width = (d.PlacedFootprint.Footprint.Width + sf->pixels - 1u) / sf->pixels;
                    dst_x /= sf->pixels;
                    if (has_box) {
                        b.left /= sf->pixels;
                        b.right = (b.right + sf->pixels - 1u) / sf->pixels;
                    }
                }
            }
            const cross_adapter::FormatInfo fi = cross_adapter::format_info(dst_rec->desc.Format);
            if (fi.bpb == 12 && (d.PlacedFootprint.Footprint.RowPitch % 12u) != 0)
                return copy_12bpp_unaligned_footprint(l, dst_rec, d, dpitch, dst_x, y, z, src_rec, s, spitch, has_box, b);
            record(l, [=](ID3D12GraphicsCommandList* e) { e->CopyTextureRegion(&d, dst_x, y, z, &s, has_box ? &b : nullptr); });
            return S_OK;
        }
        if (src_rm && !dst_rm && d_in.Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX) {
            D3D12_TEXTURE_COPY_LOCATION d = d_in;
            D3D12_TEXTURE_COPY_LOCATION s = xa_row_major_footprint(src_rec);
            D3D12_BOX b = box_in;
            UINT dst_x = x;
            if (const StoredFormat* sf = dst_rec ? stored_format(dst_rec->stored_from) : nullptr) {
                s.PlacedFootprint.Footprint.Format = sf->view;
                if (sf->pixels > 1) {
                    s.PlacedFootprint.Footprint.Width = (s.PlacedFootprint.Footprint.Width + sf->pixels - 1u) / sf->pixels;
                    dst_x /= sf->pixels;
                    if (has_box) {
                        b.left /= sf->pixels;
                        b.right = (b.right + sf->pixels - 1u) / sf->pixels;
                    }
                }
            }
            const cross_adapter::FormatInfo fi = cross_adapter::format_info(src_rec->desc.Format);
            if (fi.bpb == 12 && (s.PlacedFootprint.Footprint.RowPitch % 12u) != 0)
                return copy_12bpp_unaligned_footprint(l, dst_rec, d, dpitch, dst_x, y, z, src_rec, s, spitch, has_box, b);
            record(l, [=](ID3D12GraphicsCommandList* e) { e->CopyTextureRegion(&d, dst_x, y, z, &s, has_box ? &b : nullptr); });
            return S_OK;
        }
        // RowMajor2D <-> PLACED_FOOTPRINT or RowMajor2D: both sides are linear buffers.
        const D3D12_TEXTURE_COPY_LOCATION d_fp = dst_rm ? xa_row_major_footprint(dst_rec) : d_in;
        const D3D12_TEXTURE_COPY_LOCATION s_fp = src_rm ? xa_row_major_footprint(src_rec) : s_in;
        if (d_fp.Type != D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT ||
            s_fp.Type != D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT)
            return E_INVALIDARG;
        const cross_adapter::FormatInfo fi = cross_adapter::format_info(s_fp.PlacedFootprint.Footprint.Format);
        if (!fi.bpb) return E_INVALIDARG;
        D3D12_BOX b = has_box ? box_in
                              : D3D12_BOX{0, 0, 0, s_fp.PlacedFootprint.Footprint.Width,
                                          s_fp.PlacedFootprint.Footprint.Height, s_fp.PlacedFootprint.Footprint.Depth};
        if (b.right <= b.left || b.bottom <= b.top || b.back <= b.front) return S_OK;
        const uint64_t copy_bx64 = (uint64_t{b.right} - b.left + fi.block_w - 1ull) / fi.block_w;
        const uint64_t copy_by64 = (uint64_t{b.bottom} - b.top + fi.block_h - 1ull) / fi.block_h;
        const uint32_t copy_d = b.back - b.front;
        if (copy_bx64 > 0xFFFFFFFFull / fi.bpb || copy_by64 > 0xFFFFFFFFull) return E_INVALIDARG;
        const uint32_t copy_bx = static_cast<uint32_t>(copy_bx64);
        const uint32_t copy_by = static_cast<uint32_t>(copy_by64);
        const uint32_t dst_bx0 = x / fi.block_w, dst_by0 = y / fi.block_h;
        const uint32_t src_bx0 = b.left / fi.block_w, src_by0 = b.top / fi.block_h;
        const uint64_t d_row = d_fp.PlacedFootprint.Footprint.RowPitch;
        const uint64_t s_row = s_fp.PlacedFootprint.Footprint.RowPitch;
        const uint64_t d_slice =
            dpitch ? dpitch : d_row * ((uint64_t{d_fp.PlacedFootprint.Footprint.Height} + fi.block_h - 1ull) / fi.block_h);
        const uint64_t s_slice =
            spitch ? spitch : s_row * ((uint64_t{s_fp.PlacedFootprint.Footprint.Height} + fi.block_h - 1ull) / fi.block_h);
        const uint64_t dst_base =
            d_fp.PlacedFootprint.Offset + uint64_t(z) * d_slice + uint64_t(dst_by0) * d_row + uint64_t(dst_bx0) * fi.bpb;
        const uint64_t src_base = s_fp.PlacedFootprint.Offset + uint64_t(b.front) * s_slice +
                                  uint64_t(src_by0) * s_row + uint64_t(src_bx0) * fi.bpb;
        const uint32_t row_bytes = copy_bx * fi.bpb;
        ID3D12Resource* db = d_fp.pResource;
        ID3D12Resource* sb = s_fp.pResource;
        record(l, [=](ID3D12GraphicsCommandList* e) {
            xa_emit_buffer_rows(e, db, dst_base, d_row, d_slice, sb, src_base, s_row, s_slice, row_bytes, copy_by,
                                copy_d);
        });
        return S_OK;
    }

    // Case 2: StdSwizzle64KB on dst, src, or both.
    cross_adapter::SwizzleSpec dst_spec{}, src_spec{};
    cross_adapter::SwizzleSubresource dst_sub{}, src_sub{};
    if (dst_swz) {
        if (d_in.Type != D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX ||
            !cross_adapter::std_swizzle_spec(dst_rec->desc.Dimension, dst_rec->desc.Format, &dst_spec) ||
            !cross_adapter::std_swizzle_layout(dst_rec->desc, d_in.SubresourceIndex, &dst_sub, nullptr))
            return E_INVALIDARG;
    }
    if (src_swz) {
        if (s_in.Type != D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX ||
            !cross_adapter::std_swizzle_spec(src_rec->desc.Dimension, src_rec->desc.Format, &src_spec) ||
            !cross_adapter::std_swizzle_layout(src_rec->desc, s_in.SubresourceIndex, &src_sub, nullptr))
            return E_INVALIDARG;
    }

    // Resolve source and destination format block dimensions independently so BC <-> uncompressed copies of equal
    // bytes-per-element/block convert src box coordinates with src_fi and dst origin with dst_fi.
    DXGI_FORMAT src_fmt = DXGI_FORMAT_UNKNOWN;
    cross_adapter::FormatInfo src_fi{};
    if (src_swz) {
        src_fmt = src_rec->desc.Format;
        src_fi = {src_spec.bpe, src_spec.block_w, src_spec.block_h};
    } else if (src_rm) {
        src_fmt = src_rec->desc.Format;
        src_fi = cross_adapter::format_info(src_fmt);
    } else if (s_in.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT) {
        src_fmt = s_in.PlacedFootprint.Footprint.Format;
        src_fi = cross_adapter::format_info(src_fmt);
    } else {
        if (!src_rec) return E_INVALIDARG;
        src_fmt = src_rec->desc.Format;
        src_fi = cross_adapter::format_info(src_fmt);
    }
    if (!src_fi.bpb) return E_INVALIDARG;

    DXGI_FORMAT dst_fmt = DXGI_FORMAT_UNKNOWN;
    cross_adapter::FormatInfo dst_fi{};
    if (dst_swz) {
        dst_fmt = dst_rec->desc.Format;
        dst_fi = {dst_spec.bpe, dst_spec.block_w, dst_spec.block_h};
    } else if (dst_rm) {
        dst_fmt = dst_rec->desc.Format;
        dst_fi = cross_adapter::format_info(dst_fmt);
    } else if (d_in.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT) {
        dst_fmt = d_in.PlacedFootprint.Footprint.Format;
        dst_fi = cross_adapter::format_info(dst_fmt);
    } else {
        if (!dst_rec) return E_INVALIDARG;
        dst_fmt = dst_rec->desc.Format;
        dst_fi = cross_adapter::format_info(dst_fmt);
    }
    if (!dst_fi.bpb || dst_fi.bpb != src_fi.bpb) return E_INVALIDARG;

    // Resolve source copy box (in source texels/slices; for a non-emulated 2x1 stored format, in stored elements).
    const StoredFormat* src_stored =
        (!src_swz && !src_rm && s_in.Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX && src_rec)
            ? stored_format(src_rec->stored_from)
            : nullptr;
    const StoredFormat* dst_stored =
        (!dst_swz && !dst_rm && d_in.Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX && dst_rec)
            ? stored_format(dst_rec->stored_from)
            : nullptr;
    D3D12_BOX box = box_in;
    if (has_box && src_stored && src_stored->pixels > 1) {
        box.left /= src_stored->pixels;
        box.right = (box.right + src_stored->pixels - 1u) / src_stored->pixels;
    }
    const UINT dst_copy_x = (dst_stored && dst_stored->pixels > 1) ? (x / dst_stored->pixels) : x;
    if (!has_box) {
        if (src_swz) {
            box = {0, 0, 0, src_sub.mip_w, src_sub.mip_h, src_sub.mip_d};
        } else if (src_rm) {
            box = {0, 0, 0, static_cast<UINT>(src_rec->desc.Width), src_rec->desc.Height, 1};
        } else if (s_in.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT) {
            const auto& f = s_in.PlacedFootprint.Footprint;
            box = {0, 0, 0, f.Width, f.Height, f.Depth};
        } else {
            if (!src_rec) return E_INVALIDARG;
            const UINT mips = src_rec->desc.MipLevels ? src_rec->desc.MipLevels : 1;
            const UINT mip = s_in.SubresourceIndex % mips;
            const UINT depth =
                src_rec->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? src_rec->desc.DepthOrArraySize : 1;
            box = {0, 0, 0, static_cast<UINT>(std::max<UINT64>(1, src_rec->desc.Width >> mip)),
                   std::max(1u, src_rec->desc.Height >> mip), std::max(1u, depth >> mip)};
        }
    }
    if (box.right <= box.left || box.bottom <= box.top || box.back <= box.front) return S_OK;

    const uint64_t copy_w_px = uint64_t{box.right} - box.left;
    const uint64_t copy_h_px = uint64_t{box.bottom} - box.top;
    const uint64_t copy_bx64 = (copy_w_px + src_fi.block_w - 1ull) / src_fi.block_w;
    const uint64_t copy_by64 = (copy_h_px + src_fi.block_h - 1ull) / src_fi.block_h;
    const uint64_t copy_d64 = uint64_t{box.back} - box.front;
    if (!copy_bx64 || !copy_by64 || !copy_d64 || copy_bx64 > 0xFFFFu || copy_by64 > 0xFFFFu || copy_d64 > 0xFFFFu)
        return E_INVALIDARG;
    const uint32_t copy_bx = static_cast<uint32_t>(copy_bx64);
    const uint32_t copy_by = static_cast<uint32_t>(copy_by64);
    const uint32_t copy_d = static_cast<uint32_t>(copy_d64);

    // Overflow-checked bounds validation against emulated standard-swizzle subresource extents.
    uint32_t src_ox = 0, src_oy = 0, src_oz = 0;
    if (src_swz) {
        if ((box.left % src_spec.block_w) != 0 || (box.top % src_spec.block_h) != 0) return E_INVALIDARG;
        src_ox = box.left / src_spec.block_w;
        src_oy = box.top / src_spec.block_h;
        src_oz = box.front;
        if (uint64_t{src_ox} + copy_bx > src_sub.blocks_x ||
            uint64_t{src_oy} + copy_by > src_sub.blocks_y ||
            uint64_t{src_oz} + copy_d > src_sub.mip_d)
            return E_INVALIDARG;
    }
    uint32_t dst_ox = 0, dst_oy = 0, dst_oz = 0;
    if (dst_swz) {
        if ((x % dst_spec.block_w) != 0 || (y % dst_spec.block_h) != 0) return E_INVALIDARG;
        dst_ox = x / dst_spec.block_w;
        dst_oy = y / dst_spec.block_h;
        dst_oz = z;
        if (uint64_t{dst_ox} + copy_bx > dst_sub.blocks_x ||
            uint64_t{dst_oy} + copy_by > dst_sub.blocks_y ||
            uint64_t{dst_oz} + copy_d > dst_sub.mip_d)
            return E_INVALIDARG;
    }

    const uint64_t row_bytes64 = uint64_t{copy_bx} * src_fi.bpb;
    const uint64_t scratch_row_pitch64 = (row_bytes64 + 255ull) & ~255ull;
    const uint64_t scratch_slice_pitch = scratch_row_pitch64 * copy_by;
    const uint64_t scratch_bytes = scratch_slice_pitch * copy_d;
    if (!scratch_bytes || scratch_row_pitch64 > 0xffffffffull || scratch_slice_pitch > 0xffffffffull ||
        scratch_bytes > 0xffffffffull)
        return E_OUTOFMEMORY;
    const uint32_t row_bytes = static_cast<uint32_t>(row_bytes64);
    const uint32_t scratch_row_pitch = static_cast<uint32_t>(scratch_row_pitch64);

    const bool use_compute =
        l->type == D3D12_COMMAND_LIST_TYPE_DIRECT || l->type == D3D12_COMMAND_LIST_TYPE_COMPUTE;
    if (use_compute) {
        const HRESULT hr = ensure_xa_swizzle_pipeline(l->h.device);
        if (FAILED(hr)) return hr;
    }
    ID3D12Resource* scratch = nullptr;
    const HRESULT hr_scratch = ensure_xa_scratch(l, scratch_bytes, &scratch);
    if (FAILED(hr_scratch)) return hr_scratch;

    ID3D12RootSignature* swz_rs = use_compute ? l->h.device->xa_swizzle_rs : nullptr;
    ID3D12PipelineState* swz_pso = use_compute ? l->h.device->xa_swizzle_pso : nullptr;
    ID3D12RootSignature* prev_rs = nullptr;
    if (use_compute && l->root_signatures[0]) {
        if (auto* rsr = record_of<RootSignatureRecord>(l->root_signatures[0], Tag::RootSignature, l->h.device))
            prev_rs = static_cast<ID3D12RootSignature*>(rsr->h.engine);
    }
    ID3D12PipelineState* prev_pso = use_compute ? l->current_pso : nullptr;

    D3D12_TEXTURE_COPY_LOCATION scratch_loc_src{};
    scratch_loc_src.pResource = scratch;
    scratch_loc_src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    scratch_loc_src.PlacedFootprint.Offset = 0;
    scratch_loc_src.PlacedFootprint.Footprint.Format = src_stored ? src_stored->view : src_fmt;
    scratch_loc_src.PlacedFootprint.Footprint.Width = copy_bx * src_fi.block_w;
    scratch_loc_src.PlacedFootprint.Footprint.Height = copy_by * src_fi.block_h;
    scratch_loc_src.PlacedFootprint.Footprint.Depth = copy_d;
    scratch_loc_src.PlacedFootprint.Footprint.RowPitch = scratch_row_pitch;

    D3D12_TEXTURE_COPY_LOCATION scratch_loc_dst = scratch_loc_src;
    scratch_loc_dst.PlacedFootprint.Footprint.Format = dst_stored ? dst_stored->view : dst_fmt;
    scratch_loc_dst.PlacedFootprint.Footprint.Width = copy_bx * dst_fi.block_w;
    scratch_loc_dst.PlacedFootprint.Footprint.Height = copy_by * dst_fi.block_h;

    // Precompute source linear location if src is RowMajor2D or PLACED_FOOTPRINT.
    const bool src_is_linear = src_rm || s_in.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    const D3D12_TEXTURE_COPY_LOCATION s_fp = src_rm ? xa_row_major_footprint(src_rec) : s_in;
    const uint64_t s_row = src_is_linear ? s_fp.PlacedFootprint.Footprint.RowPitch : 0;
    const uint64_t s_slice =
        src_is_linear
            ? (spitch ? spitch : s_row * ((uint64_t{s_fp.PlacedFootprint.Footprint.Height} + src_fi.block_h - 1ull) / src_fi.block_h))
            : 0;
    const uint64_t s_base =
        src_is_linear ? (s_fp.PlacedFootprint.Offset + uint64_t(box.front) * s_slice +
                         uint64_t(box.top / src_fi.block_h) * s_row + uint64_t(box.left / src_fi.block_w) * src_fi.bpb)
                      : 0;

    // Precompute destination linear location if dst is RowMajor2D or PLACED_FOOTPRINT.
    const bool dst_is_linear = dst_rm || d_in.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    const D3D12_TEXTURE_COPY_LOCATION d_fp = dst_rm ? xa_row_major_footprint(dst_rec) : d_in;
    const uint64_t d_row = dst_is_linear ? d_fp.PlacedFootprint.Footprint.RowPitch : 0;
    const uint64_t d_slice =
        dst_is_linear
            ? (dpitch ? dpitch : d_row * ((uint64_t{d_fp.PlacedFootprint.Footprint.Height} + dst_fi.block_h - 1ull) / dst_fi.block_h))
            : 0;
    const uint64_t d_base =
        dst_is_linear ? (d_fp.PlacedFootprint.Offset + uint64_t(z) * d_slice +
                         uint64_t(y / dst_fi.block_h) * d_row + uint64_t(x / dst_fi.block_w) * dst_fi.bpb)
                      : 0;

    ID3D12Resource* src_res = src_rec ? static_cast<ID3D12Resource*>(src_rec->h.engine) : s_in.pResource;
    ID3D12Resource* dst_res = dst_rec ? static_cast<ID3D12Resource*>(dst_rec->h.engine) : d_in.pResource;

    record(l, [=](ID3D12GraphicsCommandList* e) {
        bool touched_compute = false;
        // Step 1: Populate linear xa_scratch from src (leaves xa_scratch in scratch_state).
        // Always emit a real write-after-read barrier before overwriting xa_scratch so consecutive subresource
        // copies on the same command list (e.g. CopyResource) cannot overlap on the shared staging buffer.
        D3D12_RESOURCE_STATES scratch_state = D3D12_RESOURCE_STATE_COPY_DEST;
        if (src_swz) {
            if (use_compute) {
                transition(e, src_res, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                transition(e, scratch, scratch_read_all, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                XaSwizzleDispatchParams p{};
                p.copyW = copy_bx;
                p.copyH = copy_by;
                p.copyD = copy_d;
                p.bpe = src_spec.bpe;
                p.linBase = 0;
                p.linRowPitch = scratch_row_pitch;
                p.linSlicePitch = static_cast<uint32_t>(scratch_slice_pitch);
                p.swzBase = 0;
                p.swzTilesX = src_sub.tiles_x;
                p.swzTilesY = src_sub.tiles_y;
                p.tileW = src_spec.tile_w;
                p.tileH = src_spec.tile_h;
                p.tileD = src_spec.tile_d;
                p.xMask = src_spec.x_mask;
                p.yMask = src_spec.y_mask;
                p.zMask = src_spec.z_mask;
                p.swzOriginXY = (src_ox & 0xFFFFu) | (src_oy << 16);
                p.swzOriginZDir = (src_oz & 0xFFFFu); // encode = 0
                e->SetComputeRootSignature(swz_rs);
                e->SetPipelineState(swz_pso);
                e->SetComputeRootShaderResourceView(0, src_res->GetGPUVirtualAddress() + src_sub.offset);
                e->SetComputeRootUnorderedAccessView(1, scratch->GetGPUVirtualAddress());
                e->SetComputeRoot32BitConstants(2, 18, &p, 0);
                e->Dispatch((copy_bx + 7u) / 8u, (copy_by + 7u) / 8u, copy_d);
                transition(e, src_res, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
                scratch_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                touched_compute = true;
            } else {
                transition(e, scratch, scratch_read_all, D3D12_RESOURCE_STATE_COPY_DEST);
                xa_emit_swizzle_copy_queue(e, src_res, src_spec, src_sub, src_ox, src_oy, src_oz, scratch, 0,
                                           scratch_row_pitch, scratch_slice_pitch, copy_bx, copy_by, copy_d, false);
                scratch_state = D3D12_RESOURCE_STATE_COPY_DEST;
            }
        } else if (src_is_linear) {
            transition(e, scratch, scratch_read_all, D3D12_RESOURCE_STATE_COPY_DEST);
            xa_emit_buffer_rows(e, scratch, 0, scratch_row_pitch, scratch_slice_pitch, s_fp.pResource, s_base, s_row,
                                s_slice, row_bytes, copy_by, copy_d);
            scratch_state = D3D12_RESOURCE_STATE_COPY_DEST;
        } else {
            transition(e, scratch, scratch_read_all, D3D12_RESOURCE_STATE_COPY_DEST);
            D3D12_TEXTURE_COPY_LOCATION dloc = scratch_loc_src;
            D3D12_TEXTURE_COPY_LOCATION sloc = s_in;
            D3D12_BOX sb = box;
            e->CopyTextureRegion(&dloc, 0, 0, 0, &sloc, has_box ? &sb : nullptr);
            scratch_state = D3D12_RESOURCE_STATE_COPY_DEST;
        }

        // Step 2: Drain linear xa_scratch into dst (leaves xa_scratch in a read state covered by scratch_read_all).
        if (dst_swz) {
            if (use_compute) {
                transition(e, scratch, scratch_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                transition(e, dst_res, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                XaSwizzleDispatchParams p{};
                p.copyW = copy_bx;
                p.copyH = copy_by;
                p.copyD = copy_d;
                p.bpe = dst_spec.bpe;
                p.linBase = 0;
                p.linRowPitch = scratch_row_pitch;
                p.linSlicePitch = static_cast<uint32_t>(scratch_slice_pitch);
                p.swzBase = 0;
                p.swzTilesX = dst_sub.tiles_x;
                p.swzTilesY = dst_sub.tiles_y;
                p.tileW = dst_spec.tile_w;
                p.tileH = dst_spec.tile_h;
                p.tileD = dst_spec.tile_d;
                p.xMask = dst_spec.x_mask;
                p.yMask = dst_spec.y_mask;
                p.zMask = dst_spec.z_mask;
                p.swzOriginXY = (dst_ox & 0xFFFFu) | (dst_oy << 16);
                p.swzOriginZDir = (dst_oz & 0xFFFFu) | (1u << 16); // encode = 1
                e->SetComputeRootSignature(swz_rs);
                e->SetPipelineState(swz_pso);
                e->SetComputeRootShaderResourceView(0, scratch->GetGPUVirtualAddress());
                e->SetComputeRootUnorderedAccessView(1, dst_res->GetGPUVirtualAddress() + dst_sub.offset);
                e->SetComputeRoot32BitConstants(2, 18, &p, 0);
                e->Dispatch((copy_bx + 7u) / 8u, (copy_by + 7u) / 8u, copy_d);
                transition(e, dst_res, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
                touched_compute = true;
            } else {
                if (scratch_state != D3D12_RESOURCE_STATE_COPY_SOURCE)
                    transition(e, scratch, scratch_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
                xa_emit_swizzle_copy_queue(e, dst_res, dst_spec, dst_sub, dst_ox, dst_oy, dst_oz, scratch, 0,
                                           scratch_row_pitch, scratch_slice_pitch, copy_bx, copy_by, copy_d, true);
            }
        } else if (dst_is_linear) {
            if (scratch_state != D3D12_RESOURCE_STATE_COPY_SOURCE)
                transition(e, scratch, scratch_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            xa_emit_buffer_rows(e, d_fp.pResource, d_base, d_row, d_slice, scratch, 0, scratch_row_pitch,
                                scratch_slice_pitch, row_bytes, copy_by, copy_d);
        } else {
            if (scratch_state != D3D12_RESOURCE_STATE_COPY_SOURCE)
                transition(e, scratch, scratch_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            D3D12_TEXTURE_COPY_LOCATION dloc = d_in;
            D3D12_TEXTURE_COPY_LOCATION sloc = scratch_loc_dst;
            e->CopyTextureRegion(&dloc, dst_copy_x, y, z, &sloc, nullptr);
        }

        if (touched_compute) {
            if (prev_rs) e->SetComputeRootSignature(prev_rs);
            if (prev_pso) e->SetPipelineState(prev_pso);
        }
    });
    return S_OK;
}

void log_copy_texture_refusal(CommandListRecord* l, const char* side, const char* why, HRESULT hr,
                              const D3D12DDIARG_BUFFER_PLACEMENT* pdst, const D3D12DDIARG_PLACED_RESOURCE& dst,
                              const D3D12DDIARG_BUFFER_PLACEMENT* psrc, const D3D12DDIARG_PLACED_RESOURCE& src) noexcept {
    static std::atomic<int> budget{32};
    if (budget.load(std::memory_order_relaxed) <= 0 || budget.fetch_sub(1, std::memory_order_relaxed) <= 0) return;
    const auto* dr =
        pdst ? record_of<ResourceRecord>(pdst->BaseAddress.UMD.hResource.pDrvPrivate, Tag::Resource, l->h.device)
             : nullptr;
    const auto* sr =
        psrc ? record_of<ResourceRecord>(psrc->BaseAddress.UMD.hResource.pDrvPrivate, Tag::Resource, l->h.device)
             : nullptr;
    char reason[96];
    if (side)
        std::snprintf(reason, sizeof(reason), "%s: %s", side, why ? why : "unknown");
    else
        std::snprintf(reason, sizeof(reason), "%s", why ? why : "unknown");
    log_refusal("CopyTextureRegion refused (%s): hr=%08lx list_type=%u dst(layout=%u dim=%u fmt=%u flags=0x%x) "
                "src(layout=%u dim=%u fmt=%u flags=0x%x)",
                reason, static_cast<unsigned long>(hr), static_cast<unsigned>(l->type),
                static_cast<unsigned>(dst.Layout), dr ? static_cast<unsigned>(dr->desc.Dimension) : 0u,
                dr ? static_cast<unsigned>(dr->desc.Format) : 0u, dr ? static_cast<unsigned>(dr->desc.Flags) : 0u,
                static_cast<unsigned>(src.Layout), sr ? static_cast<unsigned>(sr->desc.Dimension) : 0u,
                sr ? static_cast<unsigned>(sr->desc.Format) : 0u, sr ? static_cast<unsigned>(sr->desc.Flags) : 0u);
}

void log_copy_slices_refusal(CommandListRecord* l, const char* why, HRESULT hr, const D3D12_TEXTURE_COPY_LOCATION& d,
                             UINT64 dpitch, const D3D12_TEXTURE_COPY_LOCATION& s, UINT64 spitch,
                             const ResourceRecord* sr, UINT z) noexcept {
    static std::atomic<int> budget{32};
    if (budget.load(std::memory_order_relaxed) <= 0 || budget.fetch_sub(1, std::memory_order_relaxed) <= 0) return;
    log_refusal("CopyTextureRegion copy_slices refused (%s): hr=%08lx list_type=%u dst_type=%u dpitch=%llu "
                "src_type=%u spitch=%llu src_dim=%u z=%u",
                why ? why : "unknown", static_cast<unsigned long>(hr), static_cast<unsigned>(l->type),
                static_cast<unsigned>(d.Type), static_cast<unsigned long long>(dpitch), static_cast<unsigned>(s.Type),
                static_cast<unsigned long long>(spitch), sr ? static_cast<unsigned>(sr->desc.Dimension) : 0u, z);
}

void APIENTRY copy_texture_region(D3D12DDI_HCOMMANDLIST hlist, const D3D12DDIARG_BUFFER_PLACEMENT* pdst,
                                  D3D12DDIARG_PLACED_RESOURCE dst, UINT x, UINT y, UINT z,
                                  const D3D12DDIARG_BUFFER_PLACEMENT* psrc, D3D12DDIARG_PLACED_RESOURCE src,
                                  const D3D12DDI_BOX* box) {
    CommandListRecord* l = list_of(hlist, "CopyTextureRegion");
    if (!l) return;
    D3D12_TEXTURE_COPY_LOCATION d{}, s{};
    UINT64 dpitch = 0, spitch = 0;
    const char* side = nullptr;
    const char* why = nullptr;
    HRESULT hr = copy_location(l, pdst, dst, d, dpitch, &why);
    if (FAILED(hr)) {
        side = "dst";
    } else {
        hr = copy_location(l, psrc, src, s, spitch, &why);
        if (FAILED(hr)) side = "src";
    }
    if (SUCCEEDED(hr)) {
        // Diagnostic lines, before the box is checked: they describe the call as the slot received it.
        log_virtual_placement("destination", pdst, dst, box);
        log_virtual_placement("source", psrc, src, box);
        log_depth_copy(l, pdst, d, psrc, s);
    }
    if (SUCCEEDED(hr) && box && (box->Left < 0 || box->Top < 0 || box->Front < 0 || box->Right < box->Left ||
                                 box->Bottom < box->Top || box->Back < box->Front)) {
        hr = E_INVALIDARG;
        why = "invalid box";
    }
    if (FAILED(hr)) {
        log_copy_texture_refusal(l, side, why, hr, pdst, dst, psrc, src);
        l->h.device->report_list(l->rt, hr);
        return;
    }
    D3D12_BOX b{};
    if (box)
        b = {static_cast<UINT>(box->Left), static_cast<UINT>(box->Top), static_cast<UINT>(box->Front),
             static_cast<UINT>(box->Right), static_cast<UINT>(box->Bottom), static_cast<UINT>(box->Back)};
    const bool has_box = box != nullptr;
    const auto* dr =
        record_of<ResourceRecord>(pdst->BaseAddress.UMD.hResource.pDrvPrivate, Tag::Resource, l->h.device);
    const auto* sr =
        record_of<ResourceRecord>(psrc->BaseAddress.UMD.hResource.pDrvPrivate, Tag::Resource, l->h.device);
    // Copy-only D32_FLOAT/D16_UNORM engine-layout textures are backed by linear R32_FLOAT/R16_UNORM images;
    // rewrite a paired PLACED_FOOTPRINT so the engine sees matching color-aspect formats on both sides.
    if (dr && dr->engine_layout_depth_as_color && s.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT)
        s.PlacedFootprint.Footprint.Format = engine_layout_storage_format(s.PlacedFootprint.Footprint.Format);
    if (sr && sr->engine_layout_depth_as_color && d.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT)
        d.PlacedFootprint.Footprint.Format = engine_layout_storage_format(d.PlacedFootprint.Footprint.Format);
    markers_before_gpu_op(l);
    if ((dr && dr->xa_emulation) || (sr && sr->xa_emulation)) {
        hr = xa_copy_texture_region(l, dr, d, dpitch, x, y, z, sr, s, spitch, has_box, b);
        if (FAILED(hr)) {
            log_copy_texture_refusal(l, nullptr, "xa_copy_texture_region", hr, pdst, dst, psrc, src);
            l->h.device->report_list(l->rt, hr);
        }
        return;
    }
    // A 4:2:2 copy starts on an even pixel (the format's 2 x 1 block); a source box ending on an odd one, at the
    // edge of an odd-width footprint, takes its last element whole.
    const UINT dst_pixels = stored_side(l, pdst, d), src_pixels = stored_side(l, psrc, s);
    x /= dst_pixels;
    b.left /= src_pixels;
    b.right = (b.right + src_pixels - 1) / src_pixels;
    // A 12-bpp (R32G32B32_*) footprint whose D3D12 256-byte RowPitch is not divisible by 12 cannot be handed straight
    // to Vulkan (bufferRowLength = RowPitch / 12 truncates); stage through xa_scratch at 768-byte pitch.
    const bool dst_12_unaligned =
        d.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT && s.Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX &&
        cross_adapter::format_info(d.PlacedFootprint.Footprint.Format).bpb == 12 &&
        (d.PlacedFootprint.Footprint.RowPitch % 12u) != 0;
    const bool src_12_unaligned =
        s.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT && d.Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX &&
        cross_adapter::format_info(s.PlacedFootprint.Footprint.Format).bpb == 12 &&
        (s.PlacedFootprint.Footprint.RowPitch % 12u) != 0;
    if (dst_12_unaligned || src_12_unaligned) {
        hr = copy_12bpp_unaligned_footprint(l, dr, d, dpitch, x, y, z, sr, s, spitch, has_box, b);
        if (FAILED(hr)) {
            log_copy_texture_refusal(l, nullptr, "copy_12bpp_unaligned_footprint", hr, pdst, dst, psrc, src);
            l->h.device->report_list(l->rt, hr);
        }
        return;
    }
    if (dpitch || spitch) {
        const char* slice_why = nullptr;
        hr = copy_slices(l, d, dpitch, x, y, z, s, spitch, sr, has_box, b, &slice_why);
        if (FAILED(hr)) {
            log_copy_slices_refusal(l, slice_why, hr, d, dpitch, s, spitch, sr, z);
            l->h.device->report_list(l->rt, hr);
        }
        return;
    }
    record(l, [=](ID3D12GraphicsCommandList* e) { e->CopyTextureRegion(&d, x, y, z, &s, has_box ? &b : nullptr); });
}

void APIENTRY resource_copy(D3D12DDI_HCOMMANDLIST hlist, D3D12DDI_HRESOURCE dst, D3D12DDI_HRESOURCE src) {
    CommandListRecord* l = list_of(hlist, "ResourceCopy");
    if (!l) return;
    auto* dr = record_of<ResourceRecord>(dst.pDrvPrivate, Tag::Resource, l->h.device);
    auto* sr = record_of<ResourceRecord>(src.pDrvPrivate, Tag::Resource, l->h.device);
    ID3D12Resource* d = dr ? static_cast<ID3D12Resource*>(dr->h.engine) : nullptr;
    ID3D12Resource* s = sr ? static_cast<ID3D12Resource*>(sr->h.engine) : nullptr;
    if (!d || !s) {
        l->h.device->report_list(l->rt, E_INVALIDARG);
        return;
    }
    markers_before_gpu_op(l);
    if (dr->xa_emulation || sr->xa_emulation) {
        const D3D12_RESOURCE_DESC1& ref = dr->xa_emulation ? dr->desc : sr->desc;
        const UINT mips = ref.MipLevels ? ref.MipLevels : 1u;
        const UINT slices = ref.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1u : std::max<UINT>(1u, ref.DepthOrArraySize);
        const UINT total_subs = mips * slices;
        for (UINT sub = 0; sub < total_subs; ++sub) {
            D3D12_TEXTURE_COPY_LOCATION dl{};
            dl.pResource = d;
            dl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dl.SubresourceIndex = sub;
            D3D12_TEXTURE_COPY_LOCATION sl{};
            sl.pResource = s;
            sl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            sl.SubresourceIndex = sub;
            const HRESULT hr = xa_copy_texture_region(l, dr, dl, 0, 0, 0, 0, sr, sl, 0, false, {});
            if (FAILED(hr)) {
                l->h.device->report_list(l->rt, hr);
                return;
            }
        }
        return;
    }
    record(l, [=](ID3D12GraphicsCommandList* e) { e->CopyResource(d, s); });
}

// No argument structure means the whole resource.
void APIENTRY discard_resource(D3D12DDI_HCOMMANDLIST hlist, D3D12DDI_HRESOURCE resource,
                               const D3D12DDIARG_DISCARD_RESOURCE_0003* args) {
    CommandListRecord* l = list_of(hlist, "DiscardResource");
    if (!l) return;
    ID3D12Resource* r = engine_resource(l, resource);
    if (!r || (args && args->NumRects && !args->pRects)) {
        l->h.device->report_list(l->rt, E_INVALIDARG);
        return;
    }
    markers_before_gpu_op(l);
    if (!args) {
        record(l, [=](ID3D12GraphicsCommandList* e) { e->DiscardResource(r, nullptr); });
        return;
    }
    const UINT rects = args->NumRects, first = args->FirstSubresource, subresources = args->NumSubresources;
    record(l,
           [=](ID3D12GraphicsCommandList* e, const D3D12_RECT* p) {
               const D3D12_DISCARD_REGION region{rects, p, first, subresources};
               e->DiscardResource(r, &region);
           },
           in(args->pRects, rects));
}

constexpr D3D12_RESOURCE_STATES sanitize_xa_buffer_state(D3D12_RESOURCE_STATES s) noexcept {
    constexpr UINT buffer_valid = static_cast<UINT>(D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_INDEX_BUFFER) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_UNORDERED_ACCESS) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_STREAM_OUT) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_COPY_DEST) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_COPY_SOURCE) |
                                  static_cast<UINT>(D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    return static_cast<D3D12_RESOURCE_STATES>(static_cast<UINT>(s) & buffer_valid);
}

constexpr D3D12_BARRIER_ACCESS sanitize_xa_barrier_access(D3D12_BARRIER_ACCESS a) noexcept {
    if (a == D3D12_BARRIER_ACCESS_NO_ACCESS) return a;
    constexpr UINT texture_only = static_cast<UINT>(D3D12_BARRIER_ACCESS_RENDER_TARGET) |
                                  static_cast<UINT>(D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE) |
                                  static_cast<UINT>(D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ) |
                                  static_cast<UINT>(D3D12_BARRIER_ACCESS_RESOLVE_DEST) |
                                  static_cast<UINT>(D3D12_BARRIER_ACCESS_RESOLVE_SOURCE) |
                                  static_cast<UINT>(D3D12_BARRIER_ACCESS_SHADING_RATE_SOURCE);
    return static_cast<D3D12_BARRIER_ACCESS>(static_cast<UINT>(a) & ~texture_only);
}

} // namespace

// Translates one legacy DDI barrier. Returns false on invalid arguments (caller reports E_INVALIDARG).
// Routes D3D12DDI_RESOURCE_BARRIER_TYPE_ALIASING and RANGED with FLAG_0022_ALIASING to batched legacy
// D3D12_RESOURCE_BARRIER_TYPE_ALIASING (BD-574). Sets is_ranged_global for non-aliasing RANGED barriers
// (ATOMIC_COPY or plain ranged, across BEGIN_ONLY/END_ONLY/NONE, BD-500). Sets skip for a no-op cross-adapter
// emulation transition.
bool translate_legacy_barrier(CommandListRecord* l, const D3D12DDIARG_RESOURCE_BARRIER_0022& b,
                              D3D12_RESOURCE_BARRIER& a, bool& skip, bool& is_ranged_global,
                              const char** why) noexcept {
    auto fail = [why](const char* reason) noexcept {
        if (why) *why = reason;
        return false;
    };
    skip = false;
    is_ranged_global = false;
    a = D3D12_RESOURCE_BARRIER{};
    a.Flags = static_cast<D3D12_RESOURCE_BARRIER_FLAGS>(
        b.Flags & (D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY | D3D12DDI_RESOURCE_BARRIER_FLAG_END_ONLY));
    switch (b.Type) {
    case D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION: {
        auto* rec = record_of<ResourceRecord>(b.Transition.hResource.pDrvPrivate, Tag::Resource, l->h.device);
        a.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        a.Transition.pResource = rec ? static_cast<ID3D12Resource*>(rec->h.engine) : nullptr;
        a.Transition.Subresource = b.Transition.Subresource;
        a.Transition.StateBefore = static_cast<D3D12_RESOURCE_STATES>(b.Transition.StateBefore);
        a.Transition.StateAfter = static_cast<D3D12_RESOURCE_STATES>(b.Transition.StateAfter);
        if (!a.Transition.pResource) return fail("transition invalid resource");
        if (rec->xa_emulation) {
            a.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            a.Transition.StateBefore = sanitize_xa_buffer_state(a.Transition.StateBefore);
            a.Transition.StateAfter = sanitize_xa_buffer_state(a.Transition.StateAfter);
            if (a.Transition.StateBefore == a.Transition.StateAfter) skip = true;
        }
        return true;
    }
    case D3D12DDI_RESOURCE_BARRIER_TYPE_UAV:
        a.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        a.UAV.pResource = b.UAV.hResource.pDrvPrivate ? engine_resource(l, b.UAV.hResource) : nullptr;
        return (!b.UAV.hResource.pDrvPrivate || a.UAV.pResource != nullptr) ? true : fail("uav invalid resource");
    case D3D12DDI_RESOURCE_BARRIER_TYPE_ALIASING:
    case D3D12DDI_RESOURCE_BARRIER_TYPE_0022_RANGED: {
        // RANGED with the aliasing flag, or the legacy aliasing type: translate to a batched
        // D3D12_RESOURCE_BARRIER_TYPE_ALIASING (preserving BEGIN_ONLY/END_ONLY Flags) so aliasing stays
        // batched with adjacent transitions and UAV barriers without escalating to enhanced GLOBAL
        // SYNC_ALL/ACCESS_COMMON (which triggers HOST_BIT in RADV, BD-574). Non-aliasing RANGED barriers
        // (ATOMIC_COPY or plain ranged, across BEGIN_ONLY/END_ONLY/NONE) stay routed to enhanced
        // D3D12_GLOBAL_BARRIER(SYNC_ALL, ACCESS_COMMON) so BD-500 remains intact.
        ID3D12Resource* r = b.Ranged.hResource.pDrvPrivate ? engine_resource(l, b.Ranged.hResource) : nullptr;
        if (b.Ranged.hResource.pDrvPrivate && !r) return fail("ranged/aliasing invalid resource");
        if (b.Type == D3D12DDI_RESOURCE_BARRIER_TYPE_ALIASING ||
            (b.Flags & D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ALIASING)) {
            a.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
            a.Aliasing.pResourceBefore = nullptr;
            a.Aliasing.pResourceAfter = r;
        } else {
            is_ranged_global = true;
        }
        return true;
    }
    default:
        return fail("unknown barrier type");
    }
}

namespace {
void log_barrier_refusal(CommandListRecord* l, const char* why, HRESULT hr, UINT index, UINT count,
                         const D3D12DDIARG_RESOURCE_BARRIER_0022* b) noexcept {
    static std::atomic<int> budget{32};
    if (budget.load(std::memory_order_relaxed) <= 0 || budget.fetch_sub(1, std::memory_order_relaxed) <= 0) return;
    if (!b) {
        log_refusal("ResourceBarrier refused (%s): hr=%08lx count=%u list_type=%u", why ? why : "unknown",
                    static_cast<unsigned long>(hr), count, static_cast<unsigned>(l->type));
        return;
    }
    const bool trans = b->Type == D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION;
    log_refusal("ResourceBarrier refused (%s): hr=%08lx index=%u/%u type=%u flags=0x%x list_type=%u before=0x%x "
                "after=0x%x sub=%u",
                why ? why : "unknown", static_cast<unsigned long>(hr), index, count, static_cast<unsigned>(b->Type),
                static_cast<unsigned>(b->Flags), static_cast<unsigned>(l->type),
                trans ? static_cast<unsigned>(b->Transition.StateBefore) : 0u,
                trans ? static_cast<unsigned>(b->Transition.StateAfter) : 0u,
                trans ? static_cast<unsigned>(b->Transition.Subresource) : 0u);
}

void APIENTRY resource_barrier(D3D12DDI_HCOMMANDLIST hlist, UINT count, const D3D12DDIARG_RESOURCE_BARRIER_0022* ddi) {
    CommandListRecord* l = list_of(hlist, "ResourceBarrier");
    if (!l) return;
    if (count && !ddi) {
        log_barrier_refusal(l, "null barrier array", E_INVALIDARG, 0, count, nullptr);
        l->h.device->report_list(l->rt, E_INVALIDARG);
        return;
    }
    if (!count) return;
    InlineArray<D3D12_RESOURCE_BARRIER, 64> out;
    if (!out.reserve(count)) {
        log_barrier_refusal(l, "out array allocation failed", E_OUTOFMEMORY, 0, count, nullptr);
        l->h.device->report_list(l->rt, E_OUTOFMEMORY);
        return;
    }
    UINT out_count = 0;
    UINT first_ranged = count;
    for (UINT i = 0; i < count; ++i) {
        D3D12_RESOURCE_BARRIER a{};
        bool skip = false, is_ranged = false;
        const char* why = nullptr;
        if (!translate_legacy_barrier(l, ddi[i], a, skip, is_ranged, &why)) {
            log_barrier_refusal(l, why, E_INVALIDARG, i, count, &ddi[i]);
            l->h.device->report_list(l->rt, E_INVALIDARG);
            return;
        }
        if (is_ranged) {
            first_ranged = i;
            break;
        }
        if (!skip) out.data()[out_count++] = a;
    }
    if (first_ranged == count) {
        if (out_count) {
            markers_before_gpu_op(l);
            record(l,
                   [=](ID3D12GraphicsCommandList* e, const D3D12_RESOURCE_BARRIER* b) {
                       e->ResourceBarrier(out_count, b);
                   },
                   in(out.data(), out_count));
        }
        return;
    }
    // At least one RANGED or ALIASING barrier is present. Validate and translate the entire array before recording
    // any engine call, recording each ranged/aliasing barrier's position relative to the legacy barrier array so
    // ordering is strictly preserved when legacy and enhanced global barriers are interleaved.
    InlineArray<UINT, 64> ranged_at;
    if (!ranged_at.reserve(count - first_ranged)) {
        log_barrier_refusal(l, "ranged index array allocation failed", E_OUTOFMEMORY, first_ranged, count, nullptr);
        l->h.device->report_list(l->rt, E_OUTOFMEMORY);
        return;
    }
    UINT ranged_count = 0;
    ranged_at.data()[ranged_count++] = out_count;
    for (UINT i = first_ranged + 1; i < count; ++i) {
        D3D12_RESOURCE_BARRIER a{};
        bool skip = false, is_ranged = false;
        const char* why = nullptr;
        if (!translate_legacy_barrier(l, ddi[i], a, skip, is_ranged, &why)) {
            log_barrier_refusal(l, why, E_INVALIDARG, i, count, &ddi[i]);
            l->h.device->report_list(l->rt, E_INVALIDARG);
            return;
        }
        if (is_ranged) {
            // Adjacent ranged/aliasing barriers with no intervening legacy barrier share one global barrier.
            if (ranged_at.data()[ranged_count - 1] != out_count) ranged_at.data()[ranged_count++] = out_count;
        } else if (!skip) {
            out.data()[out_count++] = a;
        }
    }
    const auto l7 = list_as7(l);
    if (!l7.ptr) return;                                // reported as E_NOINTERFACE by list_as7
    markers_before_gpu_op(l);
    record(l,
           [=](ID3D12GraphicsCommandList* e, const D3D12_RESOURCE_BARRIER* b, const UINT* at) {
               D3D12_GLOBAL_BARRIER global{};
               global.SyncBefore = D3D12_BARRIER_SYNC_ALL;
               global.SyncAfter = D3D12_BARRIER_SYNC_ALL;
               global.AccessBefore = D3D12_BARRIER_ACCESS_COMMON;
               global.AccessAfter = D3D12_BARRIER_ACCESS_COMMON;
               D3D12_BARRIER_GROUP group{};
               group.Type = D3D12_BARRIER_TYPE_GLOBAL;
               group.NumBarriers = 1;
               group.pGlobalBarriers = &global;
               UINT emitted = 0;
               for (UINT r = 0; r < ranged_count; ++r) {
                   const UINT pos = at[r];
                   if (b && pos > emitted) {
                       e->ResourceBarrier(pos - emitted, b + emitted);
                       emitted = pos;
                   }
                   l7.ptr->Barrier(1, &group);
               }
               if (b && out_count > emitted) e->ResourceBarrier(out_count - emitted, b + emitted);
               l7.release();
           },
           in(out_count ? out.data() : nullptr, out_count), in(ranged_at.data(), ranged_count));
}

// ---- L68 pfnBarrier: enhanced barriers --------------------------------------------------------------------------
// PFND3D12DDI_BARRIER_0088 (H:10785-10788; the slot of the 0092 command list table at H:11241) takes one flat array
// of tagged barriers, D3D12DDIARG_BARRIER_0088 (H:10772-10783). The engine's
// ID3D12GraphicsCommandList7::Barrier takes groups instead, each group one type with an array of its own (d3d12.h,
// D3D12_BARRIER_GROUP), so this slot has to group what the runtime flattened. The order of the DDI array is the
// order the barriers must be queued in: "Barriers are queued in forward order (API-call order,
// barrier-group-index, barrier-array-index). Multiple barriers on the same subresource must function as though the
// barriers complete in queued order" (DirectX-Specs d3d/D3D12EnhancedBarriers.md, "Barrier Ordering"). Each
// maximal run of one type therefore becomes one group, in place, so a call whose barriers are all of one type -
// the common shape - is one group and one engine call. A call with more runs than kBarrierGroups is split into
// several Barrier calls in order, which the same rule admits: API-call order is its outermost key.
//
// Why the slot is filled now: 1006 EnhancedBarriersSupported (caps.cpp) reports the engine's own OPTIONS12 answer,
// and the reference states that "drivers that report support for enhanced barriers must implement this function",
// and that such a driver "must expect that legacy ResourceBarrier calls will also use the pfnBarrier function"
// (ref\ddi-display d3d12umddi.md, PFND3D12DDI_BARRIER_0088 Remarks). pfnResourceBarrier above stays filled; which
// of the two the runtime uses is the runtime's decision, and both reach the engine's own implementation of that
// barrier model (vkd3d-proton command.c, d3d12_command_list_ResourceBarrier and d3d12_command_list_Barrier). The
// three other callbacks the feature asks for - CreateHeapAndResource, CalcPrivateHeapAndResourceSizes and
// CheckResourceAllocationInfo at 0088 (windows-driver-docs display\enhanced-barriers.md) - are this module's slots
// already, with the initial barrier layout each of them takes.
//
// The engine owns every rule about a barrier's contents: a split barrier, a texture barrier naming a buffer, a
// layout a queue type may not use. This slot translates and refuses only what it cannot express at all.
constexpr EnumPair kBarrierLayouts[] = {
    {D3D12DDI_BARRIER_LAYOUT_UNDEFINED, D3D12_BARRIER_LAYOUT_UNDEFINED},
    {D3D12DDI_BARRIER_LAYOUT_COMMON, D3D12_BARRIER_LAYOUT_COMMON},
    {D3D12DDI_BARRIER_LAYOUT_PRESENT, D3D12_BARRIER_LAYOUT_PRESENT},
    {D3D12DDI_BARRIER_LAYOUT_GENERIC_READ, D3D12_BARRIER_LAYOUT_GENERIC_READ},
    {D3D12DDI_BARRIER_LAYOUT_RENDER_TARGET, D3D12_BARRIER_LAYOUT_RENDER_TARGET},
    {D3D12DDI_BARRIER_LAYOUT_UNORDERED_ACCESS, D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS},
    {D3D12DDI_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE, D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE},
    {D3D12DDI_BARRIER_LAYOUT_DEPTH_STENCIL_READ, D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_READ},
    {D3D12DDI_BARRIER_LAYOUT_SHADER_RESOURCE, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE},
    {D3D12DDI_BARRIER_LAYOUT_COPY_SOURCE, D3D12_BARRIER_LAYOUT_COPY_SOURCE},
    {D3D12DDI_BARRIER_LAYOUT_COPY_DEST, D3D12_BARRIER_LAYOUT_COPY_DEST},
    {D3D12DDI_BARRIER_LAYOUT_RESOLVE_SOURCE, D3D12_BARRIER_LAYOUT_RESOLVE_SOURCE},
    {D3D12DDI_BARRIER_LAYOUT_RESOLVE_DEST, D3D12_BARRIER_LAYOUT_RESOLVE_DEST},
    {D3D12DDI_BARRIER_LAYOUT_SHADING_RATE_SOURCE, D3D12_BARRIER_LAYOUT_SHADING_RATE_SOURCE},
    {D3D12DDI_BARRIER_LAYOUT_VIDEO_DECODE_READ, D3D12_BARRIER_LAYOUT_VIDEO_DECODE_READ},
    {D3D12DDI_BARRIER_LAYOUT_VIDEO_DECODE_WRITE, D3D12_BARRIER_LAYOUT_VIDEO_DECODE_WRITE},
    {D3D12DDI_BARRIER_LAYOUT_VIDEO_PROCESS_READ, D3D12_BARRIER_LAYOUT_VIDEO_PROCESS_READ},
    {D3D12DDI_BARRIER_LAYOUT_VIDEO_PROCESS_WRITE, D3D12_BARRIER_LAYOUT_VIDEO_PROCESS_WRITE},
    {D3D12DDI_BARRIER_LAYOUT_VIDEO_ENCODE_READ, D3D12_BARRIER_LAYOUT_VIDEO_ENCODE_READ},
    {D3D12DDI_BARRIER_LAYOUT_VIDEO_ENCODE_WRITE, D3D12_BARRIER_LAYOUT_VIDEO_ENCODE_WRITE},
    {D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_COMMON, D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COMMON},
    {D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ, D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ},
    {D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_UNORDERED_ACCESS, D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_UNORDERED_ACCESS},
    {D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_SHADER_RESOURCE, D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_SHADER_RESOURCE},
    {D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_SOURCE, D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_SOURCE},
    {D3D12DDI_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_DEST, D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_DEST},
    {D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_COMMON, D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_COMMON},
    {D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_GENERIC_READ, D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_GENERIC_READ},
    {D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_UNORDERED_ACCESS, D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_UNORDERED_ACCESS},
    {D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_SHADER_RESOURCE, D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_SHADER_RESOURCE},
    {D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_COPY_SOURCE, D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_COPY_SOURCE},
    {D3D12DDI_BARRIER_LAYOUT_COMPUTE_QUEUE_COPY_DEST, D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_COPY_DEST},
    // SDK 26100 and the pinned engine vkd3d_d3d12.idl retain VIDEO_QUEUE_COMMON=30.
    // Agility 1.619 removes its API spelling; preserve the existing engine wire contract.
    {D3D12DDI_BARRIER_LAYOUT_VIDEO_QUEUE_COMMON, static_cast<D3D12_BARRIER_LAYOUT>(30)},
};
static_assert(agree(kBarrierLayouts), "barrier layouts");
// VIDEO_QUEUE_COMMON is the last layout the API has, and the DDI's first own layout is the next value
// (H:10629-10630). api_barrier_layout below passes everything up to that boundary through and maps the five DDI
// layouts above it, which have no API value at all.
static_assert(static_cast<unsigned>(D3D12DDI_BARRIER_LAYOUT_LEGACY_DIRECT_QUEUE_GENERIC_READ_COMPUTE_QUEUE_ACCESSIBLE) ==
                  static_cast<unsigned>(D3D12DDI_BARRIER_LAYOUT_VIDEO_QUEUE_COMMON) + 1,
              "the DDI-only barrier layouts start one past the last shared layout");
// The sweep leaves no value of that range unchecked: one row per value from COMMON to VIDEO_QUEUE_COMMON, plus
// UNDEFINED and the PRESENT second name of COMMON. initial_layout hands exactly this range to a create as an API
// layout, and this count is what says the cast there is covered value by value.
static_assert(std::size(kBarrierLayouts) == static_cast<size_t>(D3D12DDI_BARRIER_LAYOUT_VIDEO_QUEUE_COMMON) + 3,
              "the barrier layout sweep covers every value a create may cast");

// The synchronisation scopes (H:10638-10665) and the access types (H:10668-10696), bit for bit the API's, so both
// pass by value. The DDI's INPUT_ASSEMBLER and PREDICATION are second names of INDEX_INPUT and EXECUTE_INDIRECT,
// as they are in the API.
constexpr EnumPair kBarrierSync[] = {
    {D3D12DDI_BARRIER_SYNC_NONE, D3D12_BARRIER_SYNC_NONE},
    {D3D12DDI_BARRIER_SYNC_ALL, D3D12_BARRIER_SYNC_ALL},
    {D3D12DDI_BARRIER_SYNC_DRAW, D3D12_BARRIER_SYNC_DRAW},
    {D3D12DDI_BARRIER_SYNC_INPUT_ASSEMBLER, D3D12_BARRIER_SYNC_INDEX_INPUT},
    {D3D12DDI_BARRIER_SYNC_INDEX_INPUT, D3D12_BARRIER_SYNC_INDEX_INPUT},
    {D3D12DDI_BARRIER_SYNC_VERTEX_SHADING, D3D12_BARRIER_SYNC_VERTEX_SHADING},
    {D3D12DDI_BARRIER_SYNC_PIXEL_SHADING, D3D12_BARRIER_SYNC_PIXEL_SHADING},
    {D3D12DDI_BARRIER_SYNC_DEPTH_STENCIL, D3D12_BARRIER_SYNC_DEPTH_STENCIL},
    {D3D12DDI_BARRIER_SYNC_RENDER_TARGET, D3D12_BARRIER_SYNC_RENDER_TARGET},
    {D3D12DDI_BARRIER_SYNC_COMPUTE_SHADING, D3D12_BARRIER_SYNC_COMPUTE_SHADING},
    {D3D12DDI_BARRIER_SYNC_RAYTRACING, D3D12_BARRIER_SYNC_RAYTRACING},
    {D3D12DDI_BARRIER_SYNC_COPY, D3D12_BARRIER_SYNC_COPY},
    {D3D12DDI_BARRIER_SYNC_RESOLVE, D3D12_BARRIER_SYNC_RESOLVE},
    {D3D12DDI_BARRIER_SYNC_EXECUTE_INDIRECT, D3D12_BARRIER_SYNC_EXECUTE_INDIRECT},
    {D3D12DDI_BARRIER_SYNC_PREDICATION, D3D12_BARRIER_SYNC_PREDICATION},
    {D3D12DDI_BARRIER_SYNC_ALL_SHADING, D3D12_BARRIER_SYNC_ALL_SHADING},
    {D3D12DDI_BARRIER_SYNC_NON_PIXEL_SHADING, D3D12_BARRIER_SYNC_NON_PIXEL_SHADING},
    {D3D12DDI_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO,
     D3D12_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO},
    {D3D12DDI_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW, D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW},
    {D3D12DDI_BARRIER_SYNC_VIDEO_DECODE, D3D12_BARRIER_SYNC_VIDEO_DECODE},
    {D3D12DDI_BARRIER_SYNC_VIDEO_PROCESS, D3D12_BARRIER_SYNC_VIDEO_PROCESS},
    {D3D12DDI_BARRIER_SYNC_VIDEO_ENCODE, D3D12_BARRIER_SYNC_VIDEO_ENCODE},
    {D3D12DDI_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE,
     D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE},
    {D3D12DDI_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE,
     D3D12_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE},
    {D3D12DDI_BARRIER_SYNC_SPLIT, D3D12_BARRIER_SYNC_SPLIT},
};
static_assert(agree(kBarrierSync), "barrier synchronisation scopes");
constexpr EnumPair kBarrierAccess[] = {
    {D3D12DDI_BARRIER_ACCESS_COMMON, D3D12_BARRIER_ACCESS_COMMON},
    {D3D12DDI_BARRIER_ACCESS_VERTEX_BUFFER, D3D12_BARRIER_ACCESS_VERTEX_BUFFER},
    {D3D12DDI_BARRIER_ACCESS_CONSTANT_BUFFER, D3D12_BARRIER_ACCESS_CONSTANT_BUFFER},
    {D3D12DDI_BARRIER_ACCESS_INDEX_BUFFER, D3D12_BARRIER_ACCESS_INDEX_BUFFER},
    {D3D12DDI_BARRIER_ACCESS_RENDER_TARGET, D3D12_BARRIER_ACCESS_RENDER_TARGET},
    {D3D12DDI_BARRIER_ACCESS_UNORDERED_ACCESS, D3D12_BARRIER_ACCESS_UNORDERED_ACCESS},
    {D3D12DDI_BARRIER_ACCESS_DEPTH_STENCIL_WRITE, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE},
    {D3D12DDI_BARRIER_ACCESS_DEPTH_STENCIL_READ, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ},
    {D3D12DDI_BARRIER_ACCESS_SHADER_RESOURCE, D3D12_BARRIER_ACCESS_SHADER_RESOURCE},
    {D3D12DDI_BARRIER_ACCESS_STREAM_OUTPUT, D3D12_BARRIER_ACCESS_STREAM_OUTPUT},
    {D3D12DDI_BARRIER_ACCESS_INDIRECT_ARGUMENT, D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT},
    {D3D12DDI_BARRIER_ACCESS_PREDICATION, D3D12_BARRIER_ACCESS_PREDICATION},
    {D3D12DDI_BARRIER_ACCESS_COPY_DEST, D3D12_BARRIER_ACCESS_COPY_DEST},
    {D3D12DDI_BARRIER_ACCESS_COPY_SOURCE, D3D12_BARRIER_ACCESS_COPY_SOURCE},
    {D3D12DDI_BARRIER_ACCESS_RESOLVE_DEST, D3D12_BARRIER_ACCESS_RESOLVE_DEST},
    {D3D12DDI_BARRIER_ACCESS_RESOLVE_SOURCE, D3D12_BARRIER_ACCESS_RESOLVE_SOURCE},
    {D3D12DDI_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ,
     D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ},
    {D3D12DDI_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE,
     D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE},
    {D3D12DDI_BARRIER_ACCESS_SHADING_RATE_SOURCE, D3D12_BARRIER_ACCESS_SHADING_RATE_SOURCE},
    {D3D12DDI_BARRIER_ACCESS_VIDEO_DECODE_READ, D3D12_BARRIER_ACCESS_VIDEO_DECODE_READ},
    {D3D12DDI_BARRIER_ACCESS_VIDEO_DECODE_WRITE, D3D12_BARRIER_ACCESS_VIDEO_DECODE_WRITE},
    {D3D12DDI_BARRIER_ACCESS_VIDEO_PROCESS_READ, D3D12_BARRIER_ACCESS_VIDEO_PROCESS_READ},
    {D3D12DDI_BARRIER_ACCESS_VIDEO_PROCESS_WRITE, D3D12_BARRIER_ACCESS_VIDEO_PROCESS_WRITE},
    {D3D12DDI_BARRIER_ACCESS_VIDEO_ENCODE_READ, D3D12_BARRIER_ACCESS_VIDEO_ENCODE_READ},
    {D3D12DDI_BARRIER_ACCESS_VIDEO_ENCODE_WRITE, D3D12_BARRIER_ACCESS_VIDEO_ENCODE_WRITE},
    {D3D12DDI_BARRIER_ACCESS_NO_ACCESS, D3D12_BARRIER_ACCESS_NO_ACCESS},
};
static_assert(agree(kBarrierAccess), "barrier access types");
// The three barrier types the API has (H:10709-10715; d3d12.h, D3D12_BARRIER_TYPE). RANGED is the DDI's fourth and
// has no API value, which is why api_barrier_type maps it instead of passing it through.
constexpr EnumPair kBarrierTypes[] = {
    {D3D12DDI_BARRIER_TYPE_GLOBAL, D3D12_BARRIER_TYPE_GLOBAL},
    {D3D12DDI_BARRIER_TYPE_TEXTURE, D3D12_BARRIER_TYPE_TEXTURE},
    {D3D12DDI_BARRIER_TYPE_BUFFER, D3D12_BARRIER_TYPE_BUFFER},
};
static_assert(agree(kBarrierTypes), "barrier types");
constexpr EnumPair kTextureBarrierFlags[] = {
    {D3D12DDI_TEXTURE_BARRIER_FLAG_NONE, D3D12_TEXTURE_BARRIER_FLAG_NONE},
    {D3D12DDI_TEXTURE_BARRIER_FLAG_DISCARD, D3D12_TEXTURE_BARRIER_FLAG_DISCARD},
};
static_assert(agree(kTextureBarrierFlags), "texture barrier flags");
// The subresource range (H:10699-10707) is the API's structure, so it is copied whole. The global barrier is the
// API's structure as well. The texture barrier shares the API's layout, the resource field included, because a DDI
// handle and a resource pointer are both one pointer - the fields are still assigned one by one below, since the
// handle has to be resolved. The buffer barrier is the API's first five fields and nothing else: the API's Offset
// and Size have no DDI counterpart.
static_assert(sizeof(D3D12DDI_BARRIER_SUBRESOURCE_RANGE_0088) == sizeof(D3D12_BARRIER_SUBRESOURCE_RANGE) &&
                  offsetof(D3D12DDI_BARRIER_SUBRESOURCE_RANGE_0088, NumMipLevels) ==
                      offsetof(D3D12_BARRIER_SUBRESOURCE_RANGE, NumMipLevels) &&
                  offsetof(D3D12DDI_BARRIER_SUBRESOURCE_RANGE_0088, FirstArraySlice) ==
                      offsetof(D3D12_BARRIER_SUBRESOURCE_RANGE, FirstArraySlice) &&
                  offsetof(D3D12DDI_BARRIER_SUBRESOURCE_RANGE_0088, NumArraySlices) ==
                      offsetof(D3D12_BARRIER_SUBRESOURCE_RANGE, NumArraySlices) &&
                  offsetof(D3D12DDI_BARRIER_SUBRESOURCE_RANGE_0088, FirstPlane) ==
                      offsetof(D3D12_BARRIER_SUBRESOURCE_RANGE, FirstPlane) &&
                  offsetof(D3D12DDI_BARRIER_SUBRESOURCE_RANGE_0088, NumPlanes) ==
                      offsetof(D3D12_BARRIER_SUBRESOURCE_RANGE, NumPlanes),
              "barrier subresource range layout");
static_assert(sizeof(D3D12DDI_GLOBAL_BARRIER_0088) == sizeof(D3D12_GLOBAL_BARRIER) &&
                  offsetof(D3D12DDI_GLOBAL_BARRIER_0088, SyncAfter) == offsetof(D3D12_GLOBAL_BARRIER, SyncAfter) &&
                  offsetof(D3D12DDI_GLOBAL_BARRIER_0088, AccessBefore) ==
                      offsetof(D3D12_GLOBAL_BARRIER, AccessBefore) &&
                  offsetof(D3D12DDI_GLOBAL_BARRIER_0088, AccessAfter) == offsetof(D3D12_GLOBAL_BARRIER, AccessAfter),
              "global barrier layout");
static_assert(sizeof(D3D12DDI_TEXTURE_BARRIER_0088) == sizeof(D3D12_TEXTURE_BARRIER) &&
                  offsetof(D3D12DDI_TEXTURE_BARRIER_0088, LayoutBefore) ==
                      offsetof(D3D12_TEXTURE_BARRIER, LayoutBefore) &&
                  offsetof(D3D12DDI_TEXTURE_BARRIER_0088, LayoutAfter) ==
                      offsetof(D3D12_TEXTURE_BARRIER, LayoutAfter) &&
                  offsetof(D3D12DDI_TEXTURE_BARRIER_0088, hResource) == offsetof(D3D12_TEXTURE_BARRIER, pResource) &&
                  offsetof(D3D12DDI_TEXTURE_BARRIER_0088, Subresources) ==
                      offsetof(D3D12_TEXTURE_BARRIER, Subresources) &&
                  offsetof(D3D12DDI_TEXTURE_BARRIER_0088, Flags) == offsetof(D3D12_TEXTURE_BARRIER, Flags),
              "texture barrier layout");
static_assert(offsetof(D3D12DDI_BUFFER_BARRIER_0088, SyncAfter) == offsetof(D3D12_BUFFER_BARRIER, SyncAfter) &&
                  offsetof(D3D12DDI_BUFFER_BARRIER_0088, AccessBefore) ==
                      offsetof(D3D12_BUFFER_BARRIER, AccessBefore) &&
                  offsetof(D3D12DDI_BUFFER_BARRIER_0088, AccessAfter) == offsetof(D3D12_BUFFER_BARRIER, AccessAfter) &&
                  offsetof(D3D12DDI_BUFFER_BARRIER_0088, hResource) == offsetof(D3D12_BUFFER_BARRIER, pResource) &&
                  sizeof(D3D12DDI_BUFFER_BARRIER_0088) < sizeof(D3D12_BUFFER_BARRIER),
              "buffer barrier layout");

// Barriers of one type, before the heap. A call with more of a type than this allocates once for that type, as
// resource_barrier does. BarrierRun and kBarrierGroups are declared in internal.h so DirectTable shares them.
constexpr size_t kInlineBarriers = 32;

// The API layout of a DDI barrier layout. Everything up to VIDEO_QUEUE_COMMON, and UNDEFINED, is the API's own
// value (kBarrierLayouts). The five DDI-only layouts above that boundary (H:10630-10635) name a layout a legacy
// resource state asked for, and each maps to the queue-agnostic API layout that admits the same access: the
// queue-specific API layouts would be refused on a command list of another type, so they are not used here.
// false for a value the DDI does not define at all.
bool api_barrier_layout(D3D12DDI_BARRIER_LAYOUT in, D3D12_BARRIER_LAYOUT* out) noexcept {
    if (in == D3D12DDI_BARRIER_LAYOUT_UNDEFINED ||
        static_cast<unsigned>(in) <= static_cast<unsigned>(D3D12DDI_BARRIER_LAYOUT_VIDEO_QUEUE_COMMON)) {
        *out = static_cast<D3D12_BARRIER_LAYOUT>(in);
        return true;
    }
    switch (in) {
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_DIRECT_QUEUE_GENERIC_READ_COMPUTE_QUEUE_ACCESSIBLE:
        *out = D3D12_BARRIER_LAYOUT_GENERIC_READ;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_SOURCE:
        *out = D3D12_BARRIER_LAYOUT_COPY_SOURCE;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_COPY_DEST:
        *out = D3D12_BARRIER_LAYOUT_COPY_DEST;
        return true;
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_SHADER_RESOURCE:
    case D3D12DDI_BARRIER_LAYOUT_LEGACY_PIXEL_SHADER_RESOURCE:
        *out = D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
        return true;
    default:
        return false;
    }
}

// The API barrier type a DDI barrier becomes. A RANGED barrier becomes a global barrier: the API has no ranged
// barrier, and at 0088 a ranged barrier carries no layout and only the ATOMIC_COPY flag (H:10753-10770), so it
// names a cache flush and a synchronisation over one memory range of one resource. A global barrier is the same
// flush and synchronisation at the scope of the whole queue, a superset of that range, and it changes no layout
// either. It is therefore a conservative answer and not a refusal, which matters because this slot also receives
// the runtime's translation of legacy ResourceBarrier calls: refusing would cost an application its device the
// first time a ranged barrier arrived. false for a type the DDI does not define.
bool api_barrier_type(D3D12DDI_BARRIER_TYPE in, D3D12_BARRIER_TYPE* out) noexcept {
    switch (in) {
    case D3D12DDI_BARRIER_TYPE_GLOBAL:
    case D3D12DDI_BARRIER_TYPE_RANGED:
        *out = D3D12_BARRIER_TYPE_GLOBAL;
        return true;
    case D3D12DDI_BARRIER_TYPE_TEXTURE:
        *out = D3D12_BARRIER_TYPE_TEXTURE;
        return true;
    case D3D12DDI_BARRIER_TYPE_BUFFER:
        *out = D3D12_BARRIER_TYPE_BUFFER;
        return true;
    default:
        return false;
    }
}

// At 0094 the slot takes D3D12DDIARG_BARRIER_0094 (H:11285-11301). Its global, texture and buffer members are the
// 0088 types; its ranged member, D3D12DDI_RANGED_BARRIER_0094 (H:11268-11283), is new: a resource, a subresource, a
// range and one flag of NONE, ATOMIC_COPY, ACQUIRE and RELEASE (the last two acquire or release a buffer range for
// an atomic copy), and no synchronisation or access scopes. The 0088 ranged member is the largest of its union and
// the 0094 one is not, so the array stride is not the same (x64: 80 bytes at 0088, 72 at 0094; x86: 72 and 64), and
// each build has its own entry over this one implementation.
// A 0094 ranged barrier becomes a global barrier of the widest scopes: SYNC_ALL before and after, ACCESS_COMMON
// before and after, which the engine makes a dependency of all commands on all memory reads and writes
// (vkd3d-proton command.c, d3d12_command_list_process_enhanced_barrier_global), including on Copy queues. That
// over-synchronises a range conservatively so acquire/release atomic-copy barriers never drop visibility.
static_assert(offsetof(D3D12DDIARG_BARRIER_0094, GlobalBarrier) == offsetof(D3D12DDIARG_BARRIER_0088, GlobalBarrier) &&
                  offsetof(D3D12DDIARG_BARRIER_0094, TextureBarrier) ==
                      offsetof(D3D12DDIARG_BARRIER_0088, TextureBarrier) &&
                  offsetof(D3D12DDIARG_BARRIER_0094, BufferBarrier) == offsetof(D3D12DDIARG_BARRIER_0088, BufferBarrier),
              "0094 keeps the 0088 global, texture and buffer members at the same place");
#if defined(_WIN64)
static_assert(sizeof(D3D12DDIARG_BARRIER_0088) == 80 && sizeof(D3D12DDIARG_BARRIER_0094) == 72,
              "x64 strides of the two argument layouts");
#else
static_assert(sizeof(D3D12DDIARG_BARRIER_0088) == 72 && sizeof(D3D12DDIARG_BARRIER_0094) == 64,
              "x86 strides of the two argument layouts");
#endif

template <class Arg> void barrier_of(D3D12DDI_HCOMMANDLIST hlist, UINT32 count, const Arg* ddi) {
    static_assert(std::is_same_v<Arg, D3D12DDIARG_BARRIER_0088> || std::is_same_v<Arg, D3D12DDIARG_BARRIER_0094>);
    CommandListRecord* l = list_of(hlist, "Barrier");
    if (!l) return;
    if (count && !ddi) {
        l->h.device->report_list(l->rt, E_INVALIDARG);
        return;
    }
    if (!count) return;                 // no barrier, no engine call: what the engine answers to no groups
    // First pass: the API type of each barrier, how many of each type, and how many runs the array falls into.
    // Each array is then reserved for exactly what it holds.
    UINT32 per_type[3] = {0, 0, 0};     // by D3D12_BARRIER_TYPE
    UINT32 runs = 0;
    int last = -1;
    for (UINT32 i = 0; i < count; ++i) {
        D3D12_BARRIER_TYPE type{};
        if (!api_barrier_type(ddi[i].Type, &type)) {
            log_refusal("Barrier: barrier %u of %u has type %u", i, count, static_cast<unsigned>(ddi[i].Type));
            l->h.device->report_list(l->rt, E_INVALIDARG);
            return;
        }
        if (type == D3D12_BARRIER_TYPE_TEXTURE) {
            auto* rec = record_of<ResourceRecord>(ddi[i].TextureBarrier.hResource.pDrvPrivate, Tag::Resource,
                                                  l->h.device);
            if (rec && rec->xa_emulation) type = D3D12_BARRIER_TYPE_BUFFER;
        }
        ++per_type[static_cast<size_t>(type)];
        if (static_cast<int>(type) != last) ++runs;
        last = static_cast<int>(type);
    }
    InlineArray<D3D12_GLOBAL_BARRIER, kInlineBarriers> globals;
    InlineArray<D3D12_TEXTURE_BARRIER, kInlineBarriers> textures;
    InlineArray<D3D12_BUFFER_BARRIER, kInlineBarriers> buffers;
    InlineArray<BarrierRun, kInlineBarriers> table;
    const UINT32 global_count = per_type[static_cast<size_t>(D3D12_BARRIER_TYPE_GLOBAL)];
    const UINT32 texture_count = per_type[static_cast<size_t>(D3D12_BARRIER_TYPE_TEXTURE)];
    const UINT32 buffer_count = per_type[static_cast<size_t>(D3D12_BARRIER_TYPE_BUFFER)];
    if (!globals.reserve(global_count) || !textures.reserve(texture_count) || !buffers.reserve(buffer_count) ||
        !table.reserve(runs)) {
        l->h.device->report_list(l->rt, E_OUTOFMEMORY);
        return;
    }
    D3D12_GLOBAL_BARRIER* global = globals.data();
    D3D12_TEXTURE_BARRIER* texture = textures.data();
    D3D12_BUFFER_BARRIER* buffer = buffers.data();
    BarrierRun* run = table.data();
    UINT32 filled[3] = {0, 0, 0};
    UINT32 groups = 0;
    // Second pass: translate in place, and start a new run wherever the type changes.
    for (UINT32 i = 0; i < count; ++i) {
        const Arg& b = ddi[i];
        D3D12_BARRIER_TYPE type{};
        api_barrier_type(b.Type, &type);                // checked in the first pass
        bool xa_tex_as_buf = false;
        if (type == D3D12_BARRIER_TYPE_TEXTURE) {
            auto* rec = record_of<ResourceRecord>(b.TextureBarrier.hResource.pDrvPrivate, Tag::Resource, l->h.device);
            if (rec && rec->xa_emulation) {
                type = D3D12_BARRIER_TYPE_BUFFER;
                xa_tex_as_buf = true;
            }
        }
        const auto kind = static_cast<size_t>(type);
        if (!groups || run[groups - 1].type != type) {
            run[groups] = BarrierRun{type, filled[kind], 0};
            ++groups;
        }
        ++run[groups - 1].count;
        ++filled[kind];
        switch (type) {
        case D3D12_BARRIER_TYPE_GLOBAL: {
            const bool ranged = b.Type == D3D12DDI_BARRIER_TYPE_RANGED;
            D3D12_GLOBAL_BARRIER& out = *global++;
            if (!ranged) {
                out.SyncBefore = static_cast<D3D12_BARRIER_SYNC>(b.GlobalBarrier.SyncBefore);
                out.SyncAfter = static_cast<D3D12_BARRIER_SYNC>(b.GlobalBarrier.SyncAfter);
                out.AccessBefore = static_cast<D3D12_BARRIER_ACCESS>(b.GlobalBarrier.AccessBefore);
                out.AccessAfter = static_cast<D3D12_BARRIER_ACCESS>(b.GlobalBarrier.AccessAfter);
                break;
            }
            static std::atomic<bool> once{false};
            if constexpr (std::is_same_v<Arg, D3D12DDIARG_BARRIER_0088>) {
                // At 0088 the four scopes of a ranged barrier are the same four values under another member.
                out.SyncBefore = static_cast<D3D12_BARRIER_SYNC>(b.RangedBarrier.SyncBefore);
                out.SyncAfter = static_cast<D3D12_BARRIER_SYNC>(b.RangedBarrier.SyncAfter);
                out.AccessBefore = static_cast<D3D12_BARRIER_ACCESS>(b.RangedBarrier.AccessBefore);
                out.AccessAfter = static_cast<D3D12_BARRIER_ACCESS>(b.RangedBarrier.AccessAfter);
                if (!once.exchange(true))
                    log_line("Barrier: a ranged barrier (flags %#x) is made a global barrier of the same scopes",
                             static_cast<unsigned>(b.RangedBarrier.Flags));
            } else {
                out.SyncBefore = D3D12_BARRIER_SYNC_ALL;
                out.SyncAfter = D3D12_BARRIER_SYNC_ALL;
                out.AccessBefore = D3D12_BARRIER_ACCESS_COMMON;
                out.AccessAfter = D3D12_BARRIER_ACCESS_COMMON;
                if (!once.exchange(true))
                    log_line("Barrier: a 0094 ranged barrier (flags %#x, resource %p) is made a global barrier "
                             "SYNC_ALL, ACCESS_COMMON",
                             static_cast<unsigned>(b.RangedBarrier.Flags), b.RangedBarrier.hResource.pDrvPrivate);
            }
            break;
        }
        case D3D12_BARRIER_TYPE_TEXTURE: {
            const D3D12DDI_TEXTURE_BARRIER_0088& t = b.TextureBarrier;
            D3D12_TEXTURE_BARRIER& out = *texture++;
            out.SyncBefore = static_cast<D3D12_BARRIER_SYNC>(t.SyncBefore);
            out.SyncAfter = static_cast<D3D12_BARRIER_SYNC>(t.SyncAfter);
            out.AccessBefore = static_cast<D3D12_BARRIER_ACCESS>(t.AccessBefore);
            out.AccessAfter = static_cast<D3D12_BARRIER_ACCESS>(t.AccessAfter);
            out.pResource = engine_resource(l, t.hResource);
            std::memcpy(&out.Subresources, &t.Subresources, sizeof(out.Subresources));
            out.Flags = static_cast<D3D12_TEXTURE_BARRIER_FLAGS>(t.Flags);
            // "Must provide a valid, non-NULL resource pointer" (windows-driver-docs display\enhanced-barriers.md,
            // texture barriers), so an unresolvable or absent handle is this slot's refusal, not the engine's.
            if (!out.pResource || !api_barrier_layout(t.LayoutBefore, &out.LayoutBefore) ||
                !api_barrier_layout(t.LayoutAfter, &out.LayoutAfter)) {
                log_refusal("Barrier: texture barrier %u of %u, resource %p, layouts %#x to %#x", i, count,
                            t.hResource.pDrvPrivate, static_cast<unsigned>(t.LayoutBefore),
                            static_cast<unsigned>(t.LayoutAfter));
                l->h.device->report_list(l->rt, E_INVALIDARG);
                return;
            }
            break;
        }
        default: {
            D3D12_BUFFER_BARRIER& out = *buffer++;
            if (xa_tex_as_buf) {
                const D3D12DDI_TEXTURE_BARRIER_0088& t = b.TextureBarrier;
                out.SyncBefore = static_cast<D3D12_BARRIER_SYNC>(t.SyncBefore);
                out.SyncAfter = static_cast<D3D12_BARRIER_SYNC>(t.SyncAfter);
                out.AccessBefore = sanitize_xa_barrier_access(static_cast<D3D12_BARRIER_ACCESS>(t.AccessBefore));
                out.AccessAfter = sanitize_xa_barrier_access(static_cast<D3D12_BARRIER_ACCESS>(t.AccessAfter));
                out.pResource = engine_resource(l, t.hResource);
                out.Offset = 0;
                out.Size = UINT64_MAX;
                if (!out.pResource) {
                    l->h.device->report_list(l->rt, E_INVALIDARG);
                    return;
                }
                break;
            }
            const D3D12DDI_BUFFER_BARRIER_0088& f = b.BufferBarrier;
            out.SyncBefore = static_cast<D3D12_BARRIER_SYNC>(f.SyncBefore);
            out.SyncAfter = static_cast<D3D12_BARRIER_SYNC>(f.SyncAfter);
            out.AccessBefore = static_cast<D3D12_BARRIER_ACCESS>(f.AccessBefore);
            out.AccessAfter = static_cast<D3D12_BARRIER_ACCESS>(f.AccessAfter);
            out.pResource = engine_resource(l, f.hResource);
            // The DDI has no Offset and no Size, and the API reserves both: "Offset must be zero and Size must be
            // either the buffer size in bytes or UINT64_MAX ... The current enhanced buffer barrier DDI's do not
            // use Offset or Size" (DirectX-Specs d3d/D3D12EnhancedBarriers.md). The engine reads neither
            // (vkd3d-proton command.c, d3d12_command_list_process_enhanced_barrier_buffer).
            out.Offset = 0;
            out.Size = UINT64_MAX;
            if (!out.pResource) {
                log_refusal("Barrier: buffer barrier %u of %u, resource %p", i, count, f.hResource.pDrvPrivate);
                l->h.device->report_list(l->rt, E_INVALIDARG);
                return;
            }
            break;
        }
        }
    }
    const auto l7 = list_as7(l);
    if (!l7.ptr) return;                                // reported as E_NOINTERFACE by list_as7
    markers_before_gpu_op(l);
    record(l,
           [=](ID3D12GraphicsCommandList*, const BarrierRun* r, const D3D12_GLOBAL_BARRIER* g,
               const D3D12_TEXTURE_BARRIER* t, const D3D12_BUFFER_BARRIER* f) {
               D3D12_BARRIER_GROUP group[kBarrierGroups];
               for (UINT32 done = 0; done < groups;) {
                   const UINT32 n = groups - done < kBarrierGroups ? groups - done : kBarrierGroups;
                   for (UINT32 k = 0; k < n; ++k) {
                       const BarrierRun& one = r[done + k];
                       group[k].Type = one.type;
                       group[k].NumBarriers = one.count;
                       switch (one.type) {
                       case D3D12_BARRIER_TYPE_GLOBAL: group[k].pGlobalBarriers = g + one.first; break;
                       case D3D12_BARRIER_TYPE_TEXTURE: group[k].pTextureBarriers = t + one.first; break;
                       default: group[k].pBufferBarriers = f + one.first; break;
                       }
                   }
                   l7.ptr->Barrier(n, group);
                   done += n;
               }
               l7.release();
           },
           in(table.data(), groups), in(globals.data(), global_count), in(textures.data(), texture_count),
           in(buffers.data(), buffer_count));
}

template <class Arg>
bool translate_enhanced_barriers_small_impl(CommandListRecord* l, UINT32 count, const Arg* ddi,
                                            SmallEnhancedBarriers& out) noexcept {
    if (!count || count > kDirectSmallBarriers || !ddi) return false;
    out.global_count = 0;
    out.texture_count = 0;
    out.buffer_count = 0;
    out.groups = 0;
    for (UINT32 i = 0; i < count; ++i) {
        const Arg& b = ddi[i];
        if (b.Type == D3D12DDI_BARRIER_TYPE_RANGED) return false;
        D3D12_BARRIER_TYPE type{};
        if (!api_barrier_type(b.Type, &type)) return false;
        bool xa_tex_as_buf = false;
        if (type == D3D12_BARRIER_TYPE_TEXTURE) {
            auto* rec = record_of<ResourceRecord>(b.TextureBarrier.hResource.pDrvPrivate, Tag::Resource, l->h.device);
            if (!rec) return false;
            if (rec->xa_emulation) {
                type = D3D12_BARRIER_TYPE_BUFFER;
                xa_tex_as_buf = true;
            }
        }
        UINT32 first = 0;
        switch (type) {
        case D3D12_BARRIER_TYPE_GLOBAL: {
            first = out.global_count++;
            D3D12_GLOBAL_BARRIER& dst = out.globals[first];
            dst.SyncBefore = static_cast<D3D12_BARRIER_SYNC>(b.GlobalBarrier.SyncBefore);
            dst.SyncAfter = static_cast<D3D12_BARRIER_SYNC>(b.GlobalBarrier.SyncAfter);
            dst.AccessBefore = static_cast<D3D12_BARRIER_ACCESS>(b.GlobalBarrier.AccessBefore);
            dst.AccessAfter = static_cast<D3D12_BARRIER_ACCESS>(b.GlobalBarrier.AccessAfter);
            break;
        }
        case D3D12_BARRIER_TYPE_TEXTURE: {
            const D3D12DDI_TEXTURE_BARRIER_0088& t = b.TextureBarrier;
            first = out.texture_count++;
            D3D12_TEXTURE_BARRIER& dst = out.textures[first];
            dst.SyncBefore = static_cast<D3D12_BARRIER_SYNC>(t.SyncBefore);
            dst.SyncAfter = static_cast<D3D12_BARRIER_SYNC>(t.SyncAfter);
            dst.AccessBefore = static_cast<D3D12_BARRIER_ACCESS>(t.AccessBefore);
            dst.AccessAfter = static_cast<D3D12_BARRIER_ACCESS>(t.AccessAfter);
            dst.pResource = engine_resource(l, t.hResource);
            std::memcpy(&dst.Subresources, &t.Subresources, sizeof(dst.Subresources));
            dst.Flags = static_cast<D3D12_TEXTURE_BARRIER_FLAGS>(t.Flags);
            if (!dst.pResource || !api_barrier_layout(t.LayoutBefore, &dst.LayoutBefore) ||
                !api_barrier_layout(t.LayoutAfter, &dst.LayoutAfter))
                return false;
            break;
        }
        default: {
            first = out.buffer_count++;
            D3D12_BUFFER_BARRIER& dst = out.buffers[first];
            if (xa_tex_as_buf) {
                const D3D12DDI_TEXTURE_BARRIER_0088& t = b.TextureBarrier;
                dst.SyncBefore = static_cast<D3D12_BARRIER_SYNC>(t.SyncBefore);
                dst.SyncAfter = static_cast<D3D12_BARRIER_SYNC>(t.SyncAfter);
                dst.AccessBefore = sanitize_xa_barrier_access(static_cast<D3D12_BARRIER_ACCESS>(t.AccessBefore));
                dst.AccessAfter = sanitize_xa_barrier_access(static_cast<D3D12_BARRIER_ACCESS>(t.AccessAfter));
                dst.pResource = engine_resource(l, t.hResource);
                dst.Offset = 0;
                dst.Size = UINT64_MAX;
                if (!dst.pResource) return false;
            } else {
                const D3D12DDI_BUFFER_BARRIER_0088& f = b.BufferBarrier;
                dst.SyncBefore = static_cast<D3D12_BARRIER_SYNC>(f.SyncBefore);
                dst.SyncAfter = static_cast<D3D12_BARRIER_SYNC>(f.SyncAfter);
                dst.AccessBefore = static_cast<D3D12_BARRIER_ACCESS>(f.AccessBefore);
                dst.AccessAfter = static_cast<D3D12_BARRIER_ACCESS>(f.AccessAfter);
                dst.pResource = engine_resource(l, f.hResource);
                dst.Offset = 0;
                dst.Size = UINT64_MAX;
                if (!dst.pResource) return false;
            }
            break;
        }
        }
        if (!out.groups || out.runs[out.groups - 1].type != type) {
            out.runs[out.groups++] = BarrierRun{type, first, 1};
        } else {
            ++out.runs[out.groups - 1].count;
        }
    }
    return true;
}

void APIENTRY barrier(D3D12DDI_HCOMMANDLIST hlist, UINT32 count, const D3D12DDIARG_BARRIER_0088* ddi) {
    barrier_of(hlist, count, ddi);
}
void APIENTRY barrier_0094(D3D12DDI_HCOMMANDLIST hlist, UINT32 count, const D3D12DDIARG_BARRIER_0094* ddi) {
    barrier_of(hlist, count, ddi);
}
} // namespace

bool translate_enhanced_barriers_small(CommandListRecord* l, UINT32 count, const D3D12DDIARG_BARRIER_0088* ddi,
                                       SmallEnhancedBarriers& out) noexcept {
    return translate_enhanced_barriers_small_impl(l, count, ddi, out);
}
bool translate_enhanced_barriers_small(CommandListRecord* l, UINT32 count, const D3D12DDIARG_BARRIER_0094* ddi,
                                       SmallEnhancedBarriers& out) noexcept {
    return translate_enhanced_barriers_small_impl(l, count, ddi, out);
}

// ---- Backing lifetime -------------------------------------------------------------------------------------------
// The backing and its release record, allocated together while the create can still fail (internal.h,
// PendingRelease).
Backing* new_backing(DeviceContext* c, const D3D12DDIARG_CREATEHEAP_0001& desc, ID3D12Heap* heap) noexcept {
    auto* node = make_new<PendingRelease>();
    if (!node) return nullptr;
    auto* b = make_new<Backing>();
    if (!b) {
        delete node;
        return nullptr;
    }
    b->release_node = node;
    b->refs.store(1);
    b->device = c;
    b->heap = heap;
    b->desc = desc;
    b->id = c->next_id.fetch_add(1);
    return b;
}

// An engine heap over the shell's memory (engine ABI 1.2 V10). The memory stays the shell's: the engine never
// frees, clears or maps it beyond the one mapping of a CPU-visible heap, and CreateHeapFromMemory refuses (with
// E_INVALIDARG, creating nothing) a memory type the engine would not pick for this heap. allocate_memory allocates
// with VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT always (engine-ddi.h, ImportedMemory), hence the flag.
HRESULT engine_heap_from_memory(DeviceContext* c, const D3D12_HEAP_DESC& desc, const ImportedMemory& m,
                                ID3D12Heap** heap) noexcept {
    *heap = nullptr;
    BC250_VKD3D_IMPORTED_MEMORY imported{};
    imported.Size = sizeof(imported);
    imported.Memory = m.memory;
    imported.AllocationSize = m.byte_size;
    imported.MemoryTypeIndex = m.memory_type_index;
    imported.Flags = BC250_VKD3D_IMPORTED_MEMORY_FLAG_DEVICE_ADDRESS;
    return c->funcs.CreateHeapFromMemory(c->device, &imported, &desc, __uuidof(ID3D12Heap),
                                         reinterpret_cast<void**>(heap));
}

void backing_acquire(Backing* b) noexcept { b->refs.fetch_add(1); }

uint32_t backing_release(Backing* b) noexcept {
    const uint32_t prev = b->refs.fetch_sub(1);
    if (prev != 1) return prev - 1;
    DeviceContext* c = b->device;
    PendingRelease* node = b->release_node;
    // in_ddi: a linear surface's memory, and borrowed memory of either kind (BD-075), is released inside the destroy
    // that ends it. For an adopted allocation that is not a preference but the contract: the runtime destroys the
    // allocation as soon as pfnDestroyHeapAndResource returns, so a release recorded for later would unmap a handle
    // that is no longer ours.
    node->payload = ReleasePayload{{b->retained, b->heap}, b->imported, b->memory, b->id,
                                   b->linear || b->adopted, b->adopted};        // resource first
    delete b;
    c->release(node);
    return 0;
}

// ---- RuntimeBacked import (engine-ddi.h: memory request and validation) -----------------------------------------
HRESULT validate_import(const MemoryRequest& request, const ImportedMemory& m) noexcept {
    if (m.size != sizeof(ImportedMemory) || m.reserved || m.memory == VK_NULL_HANDLE || !m.allocation) return E_INVALIDARG;
    if (m.byte_size < request.byte_size) return E_INVALIDARG;
    // memory_type_bits is 0 in r3: the type is checked by CreateHeapFromMemory (engine-ddi.h, MemoryRequest).
    if (request.memory_type_bits && (m.memory_type_index >= 32 || !(request.memory_type_bits & (1u << m.memory_type_index))))
        return E_INVALIDARG;
    if (!m.gpu_va) return E_INVALIDARG;                 // no completed mapping
    if (request.alignment && m.gpu_va % request.alignment) return E_INVALIDARG;
    return S_OK;
}

HRESULT import_memory(DeviceContext* c, const MemoryRequest& request, ImportedMemory* out) noexcept {
    *out = ImportedMemory{};
    ImportedMemory m{};
    HRESULT hr = c->hooks.allocate_memory(c->hooks.shell, &request, &m);
    if (FAILED(hr)) return hr;                          // on failure engine-ddi owns nothing
    hr = validate_import(request, m);
    if (FAILED(hr)) {
        ReleasePayload payload{{nullptr, nullptr}, true, m, 0};
        run_release(c->hooks, payload);                 // exactly once; a failure is reported there
        return hr;
    }
    *out = m;
    return S_OK;
}

// BD-075: the borrowed memory of an opened shared resource. The validation is the import's, written against a
// MemoryRequest, so the adopt request is translated into the three fields it reads; the handle itself must be the
// one the runtime opened, because the shell made no allocation of its own.
HRESULT adopt_memory(DeviceContext* c, const AdoptRequest& request, ImportedMemory* out) noexcept {
    *out = ImportedMemory{};
    if (!c->hooks.adopt_memory) return E_NOTIMPL;       // the shell serves no shared open
    ImportedMemory m{};
    HRESULT hr = c->hooks.adopt_memory(c->hooks.shell, &request, &m);
    if (FAILED(hr)) return hr;                          // on failure engine-ddi owns nothing
    MemoryRequest checked{};
    checked.size = sizeof(checked);
    checked.flags = request.flags;
    checked.byte_size = request.byte_size;
    checked.alignment = request.alignment;
    checked.memory_type_bits = request.memory_type_bits;
    hr = validate_import(checked, m);
    if (SUCCEEDED(hr) && m.allocation != request.allocation) hr = E_INVALIDARG;
    if (FAILED(hr)) {
        ReleasePayload payload{{nullptr, nullptr}, true, m, 0};
        run_release(c->hooks, payload);                 // exactly once; a failure is reported there
        return hr;
    }
    *out = m;
    return S_OK;
}

// One rule, two admitted kinds. `opened` is the destination form: see engine-ddi.h for why the two questions
// must not share an answer.
HRESULT linear_surface_allocation(DeviceContext* c, D3D12DDI_HRESOURCE hres, bool opened,
                                 D3DKMT_HANDLE* allocation) noexcept {
    if (!allocation) return E_INVALIDARG;
    *allocation = 0;
    if (!c) return E_INVALIDARG;
    auto* r = record_of<ResourceRecord>(hres.pDrvPrivate, Tag::Resource, c);
    const bool kind = r && (r->kind == ResourceKind::Committed || (opened && r->kind == ResourceKind::Opened));
    if (!r || !kind || c->mode != MemoryMode::RuntimeBacked || !r->backing || !r->backing->imported ||
        !r->backing->linear || r->offset || !r->linear_row_pitch || !r->backing->memory.allocation)
        return E_INVALIDARG;
    *allocation = r->backing->memory.allocation;
    return S_OK;
}

HRESULT present_allocation(DeviceContext* c, D3D12DDI_HRESOURCE hres, D3DKMT_HANDLE* allocation) noexcept {
    return linear_surface_allocation(c, hres, false, allocation);
}

HRESULT present_destination_allocation(DeviceContext* c, D3D12DDI_HRESOURCE hres, D3DKMT_HANDLE* allocation) noexcept {
    return linear_surface_allocation(c, hres, true, allocation);
}

HRESULT destroy_owner_allocation(DeviceContext* c, D3D12DDI_HHEAP hheap, D3D12DDI_HRESOURCE hres,
                                 D3DKMT_HANDLE* allocation, void** cookie) noexcept {
    if (!allocation || !cookie) return E_INVALIDARG;
    *allocation = 0;
    *cookie = nullptr;
    if (!c) return E_INVALIDARG;
    if (c->mode != MemoryMode::RuntimeBacked) return S_FALSE;
    Backing* b = nullptr;
    if (hres.pDrvPrivate) {
        if (auto* r = record_of<ResourceRecord>(hres.pDrvPrivate, Tag::Resource, c)) {
            if (r->backing && r->backing->imported && r->backing->memory.allocation) {
                if (r->backing->adopted) {
                    b = r->backing;
                } else if (r->kind == ResourceKind::Committed && r->backing->linear && !r->offset &&
                           r->linear_row_pitch) {
                    b = r->backing;
                }
            }
        }
    }
    if (!b && hheap.pDrvPrivate) {
        if (auto* h = record_of<HeapRecord>(hheap.pDrvPrivate, Tag::Heap, c)) {
            if (h->backing && h->backing->imported && h->backing->adopted && h->backing->memory.allocation) {
                b = h->backing;
            }
        }
    }
    if (!b) return S_FALSE;
    *allocation = b->memory.allocation;
    *cookie = b->memory.cookie;
    return S_OK;
}

// ---- BD-133: the Present copy ------------------------------------------------------------------------------------
// present_allocation above answers for the one source the kernel present can read without help. This is the other
// source: an ordinary texture of this device, which is what a D3D9On12 back buffer is. engine-ddi.h states the
// contract; present-copy.h states the rule and why the kernel needs a surface of this kind, with the kernel's own
// checks by file and line; present-copy-sync.h states what orders the copy and the kernel present that reads it.
namespace {
std::atomic<uint64_t> present_copy_count{0}, present_copy_surface_count{0}, present_copy_reuse_count{0},
    present_copy_refusal_count{0}, present_copy_kept_count{0};
// context.cpp has the same one-liner for its own release lines; it is file-local there.
bool present_copy_doubling(uint64_t n) noexcept { return n && !(n & (n - 1)); }
// One line per refusal reason per process: a refused present repeats every frame, and the reason does not change.
LogOnce present_copy_refused[static_cast<size_t>(native12::PresentCopy::Count)];
// Its own slot, not one of the reasons above: a source with no memory of its own is refused by this function and
// not by the rule, and sharing a slot would let whichever fired first silence the other (review finding 7).
LogOnce present_copy_no_memory;
// One line per format whose copy the kernel driver's GPU present could not blit.
FormatSet present_copy_unblittable;
LogOnce present_copy_first;
// The shape-changed backstop below, which no path reaches today.
LogOnce present_copy_reshaped;
// A fence that read UINT64_MAX: the device is removed, and the read is no witness of a retired surface.
LogOnce present_copy_removed;

// One more copy destination for a source resource, at the end of its pool. Everything here is the create path's own
// machinery (query_linear_surface, import_memory, engine_heap_from_memory, new_backing, place_linear_at), asked for
// the one shape the shell admits for a linear surface that is nobody's primary. *over_budget: the device's copy
// surfaces would pass kPresentCopyDeviceBytes with this one, so nothing was asked of the memory at all.
HRESULT make_present_copy(DeviceContext* c, ResourceRecord* r, const native12::PresentCopyShape& shape,
                          bool primary, bool* over_budget) noexcept {
    native12::PresentCopyRequest request{};
    native12::present_copy_description(shape, &request);
    if (primary) native12::present_copy_as_primary(&request);
    D3D12_RESOURCE_DESC1 desc{};
    HRESULT hr = to_api_desc(c, request.resource, desc);
    if (FAILED(hr)) return hr;
    LinearSurface surface{};
    // The copy's own row (present-copy.h, present_copy_format): the composed row of every other linear surface,
    // and for a D3D9 X8R8G8B8 back buffer (88 or 93) the A8R8G8B8 row, the A tag of the same bytes, which the
    // kernel present needs to match the A8R8G8B8 redirection surface it blits into (present_copy_alpha_tag).
    hr = query_linear_surface(c, desc, native12::present_copy_format(static_cast<uint32_t>(shape.format)), &surface);
    if (FAILED(hr)) return hr;
    if (!native12::present_copy_within_budget(c->present_copy_bytes.load(std::memory_order_relaxed),
                                              surface.backing_size)) {
        *over_budget = true;
        return E_OUTOFMEMORY;
    }
    request.heap.ByteSize = surface.backing_size;
    MemoryRequest ask{};
    ask.size = sizeof(ask);
    // The shared linear surface of BD-075, with one difference: rt_owner stays empty, because this surface is the
    // driver's own and no runtime resource owns its allocation. The shell releases such a surface by handle
    // instead of by its runtime resource inside that resource's DDI (heap-import.h, driver_surface).
    ask.flags = kMemoryDedicated | kMemoryLinearSurface | (primary ? kMemoryPrimary : kMemoryShareable);
    ask.heap = &request.heap;
    ask.resource = &request.resource;
    ask.byte_size = surface.backing_size;
    ask.alignment = surface.info.MemoryAlignment;
    ask.memory_type_bits = surface.info.MemoryTypeBits;
    ask.surface_row_pitch = static_cast<uint32_t>(surface.info.RowPitch);
    ask.surface_layout_size = surface.info.LayoutSize;
    ImportedMemory memory{};
    hr = import_memory(c, ask, &memory);
    if (FAILED(hr)) return hr;                  // on a failure the shell owns nothing (engine-ddi.h)
    D3D12_HEAP_DESC hd{};
    hr = heap_desc_of(request.heap, hd);
    ID3D12Heap* heap = nullptr;
    if (SUCCEEDED(hr)) hr = engine_heap_from_memory(c, hd, memory, &heap);
    if (FAILED(hr)) {
        ReleasePayload payload{{nullptr, nullptr}, true, memory, 0};
        run_release(c->hooks, payload);         // exactly once; nothing used the memory yet
        return hr;
    }
    Backing* b = new_backing(c, request.heap, heap);
    if (!b) {
        ReleasePayload payload{{heap, nullptr}, true, memory, 0};
        run_release(c->hooks, payload);
        return E_OUTOFMEMORY;
    }
    b->imported = true;
    b->memory = memory;
    b->dedicated = true;
    // Deliberately not linear. Backing::linear is what makes a release run inside the DDI that ends it, because a
    // linear primary's allocation is destroyed by the runtime as soon as pfnDestroyHeapAndResource returns
    // (heap-import.h, in_ddi). This allocation has no runtime resource, so nothing destroys it behind us and its
    // release waits for retirement like every other heap's - which is what the copies that named it need.
    b->linear = false;
    ID3D12Resource* engine = nullptr;
    hr = place_linear_at(c, b, desc, D3D12_RESOURCE_STATE_COMMON, nullptr, surface, &engine);
    if (FAILED(hr)) {
        backing_release(b);                     // takes the heap and the memory with it
        return hr;
    }
    auto* s = make_new<PresentCopySurface>();
    if (!s) {
        engine->Release();
        backing_release(b);
        return E_OUTOFMEMORY;
    }
    s->backing = b;                             // the reference new_backing made; released in release_present_copy
    s->engine = engine;
    s->allocation = memory.allocation;
    s->width = shape.width;
    s->height = shape.height;
    s->row_pitch = static_cast<uint32_t>(surface.info.RowPitch);
    s->format = shape.format;
    s->d3dddi = shape.d3dddi;
    s->kernel_blt_format = shape.kernel_blt_format;
    s->bytes = surface.backing_size;
    s->next = nullptr;
    PresentCopySurface** tail = &r->present_copy;
    while (*tail) tail = &(*tail)->next;
    *tail = s;
    const uint64_t bytes = c->present_copy_bytes.fetch_add(s->bytes, std::memory_order_relaxed) + s->bytes;
    // Not counted in DeviceContext::live: this surface is reachable only from its source resource's record, the
    // runtime destroys every resource before the device, and the release this destroy starts counts itself.
    const uint64_t made = present_copy_surface_count.fetch_add(1, std::memory_order_relaxed) + 1;
    // log_line, not log_refusal: this is a surface that was created, and log_refusal's own contract puts its text
    // on the debugger channel as a refusal (internal.h), where a successful create does not belong.
    log_line("present copy: surface %llu created for a source the kernel present cannot read directly: "
                "%s form, format %d, %ux%u, pitch %u, %llu bytes (%llu of the device's %llu), LB7A format %u%s",
                static_cast<unsigned long long>(made), primary ? "primary" : "shared",
                static_cast<int>(shape.format), shape.width, shape.height,
                s->row_pitch, static_cast<unsigned long long>(surface.backing_size),
                static_cast<unsigned long long>(bytes),
                static_cast<unsigned long long>(native12::kPresentCopyDeviceBytes), shape.d3dddi,
                shape.kernel_blt_format ? "" : " (the kernel driver's GPU present cannot blit this format)");
    return S_OK;
}

// Both forms of the surface, in order, because neither is proven for an allocation with no runtime resource and
// the two differ in exactly the fields a runtime refusal could be about. The shared form goes first: it is what
// the surface is (nobody's primary, of no video present source) and it carries the 64-byte E26R v3 record the
// wire defines for a surface another component opens. The primary form is the fallback: the same LB7A
// description under a 12-byte E26R v1 record, with the PRIMARY allocation flag, which is the shape the runtime
// takes for every swap-chain buffer this driver has ever allocated - with a runtime resource, which is the one
// difference left. A composed primary's format comes from the storage column alone (heap-import.cpp, "primary
// format"), so the sRGB view of a composed row has no primary form and the fallback is skipped for it with a line;
// the X8 pair of the D3D9 back buffer has both forms (present-copy.h, present_copy_primary_form). A refusal of the
// budget is the same for both forms, so it is not asked twice.
HRESULT make_present_copy_either(DeviceContext* c, ResourceRecord* r, const native12::PresentCopyShape& shape,
                                 bool* over_budget) noexcept {
    const HRESULT shared = make_present_copy(c, r, shape, false, over_budget);
    if (SUCCEEDED(shared) || *over_budget) return shared;
    if (!native12::present_copy_primary_form(static_cast<uint32_t>(shape.format))) {
        log_refusal("present copy: the shared surface form was refused (%08lx) and format %d is a view of a "
                    "storage format, which has no primary form",
                    static_cast<unsigned long>(shared), static_cast<int>(shape.format));
        return shared;
    }
    log_refusal("present copy: the shared surface form was refused (%08lx); asking for the primary form of the "
                "same linear surface",
                static_cast<unsigned long>(shared));
    const HRESULT as_primary = make_present_copy(c, r, shape, true, over_budget);
    return SUCCEEDED(as_primary) ? as_primary : shared;
}

// A present that found no surface to take: one line at each power of two of these refusals, which are counted.
void present_copy_refuse(const char* why, const native12::PresentCopyShape& shape, unsigned surfaces,
                         uint64_t bytes, HRESULT hr) noexcept {
    const uint64_t n = present_copy_refusal_count.fetch_add(1, std::memory_order_relaxed) + 1;
    if (present_copy_doubling(n))
        log_refusal("present copy: no copy surface of the source is reusable (its last copy or its last reader is "
                    "still outstanding) and %s (format %d, %ux%u, %u surfaces of %u for the source, %llu of %llu "
                    "bytes for the device, %08lx; %llu such refusals): the present is refused before its copy is "
                    "recorded or any wait is queued, and because pfnPresent names no status the runtime removes the "
                    "device",
                    why, static_cast<int>(shape.format), shape.width, shape.height, surfaces,
                    native12::kPresentCopySurfacesPerSource, static_cast<unsigned long long>(bytes),
                    static_cast<unsigned long long>(native12::kPresentCopyDeviceBytes),
                    static_cast<unsigned long>(hr), static_cast<unsigned long long>(n));
}
} // namespace

void release_present_copy(DeviceContext* c, ResourceRecord* r) noexcept {
    PresentCopySurface* s = r ? r->present_copy : nullptr;
    if (!s) return;
    r->present_copy = nullptr;
    while (s) {
        PresentCopySurface* next = s->next;
        s->next = nullptr;
        if (s->slot.fence || s->slot.retained.load(std::memory_order_acquire)) {
            // Not proven idle (PresentContext::retire): a kernel present may still read it, or wait for its fence.
            // Its memory, image and fence stay with the device until the OS tears it down.
            const uint64_t kept = present_copy_kept_count.fetch_add(1, std::memory_order_relaxed) + 1;
            if (present_copy_doubling(kept))
                log_refusal("present copy: a copy surface of a destroyed source is kept, because its retirement was "
                            "not proven (%llu kept, %llu bytes): its memory, its image and its fence go with the "
                            "device's OS teardown",
                            static_cast<unsigned long long>(kept), static_cast<unsigned long long>(s->bytes));
        } else {
            if (s->engine) s->engine->Release();
            if (s->backing) backing_release(s->backing);
            if (c) c->present_copy_bytes.fetch_sub(s->bytes, std::memory_order_relaxed);
            delete s;
        }
        s = next;
    }
}

HRESULT present_copy_allocation(DeviceContext* c, D3D12DDI_HCOMMANDLIST hlist, D3D12DDI_HRESOURCE hres,
                                const native12::PresentCopyPick& pick, native12::PresentCopySlot** slot,
                                D3DKMT_HANDLE* allocation) noexcept {
    if (!allocation || !slot) return E_INVALIDARG;
    *allocation = 0;
    *slot = nullptr;
    if (!c || !pick.prepare) return E_INVALIDARG;
    // Only the runtime-backed shell has LB7A surface memory; the engine-private test mode allocates nothing the
    // kernel knows about.
    if (c->mode != MemoryMode::RuntimeBacked) return E_INVALIDARG;
    CommandListRecord* l = list_of(hlist, "Present");
    if (!l || l->h.device != c || !l->h.engine) return E_INVALIDARG;
    auto* r = record_of<ResourceRecord>(hres.pDrvPrivate, Tag::Resource, c);
    if (!r || !r->h.engine) return E_INVALIDARG;
    if (r->kind == ResourceKind::Reserved || !r->backing) {
        if (present_copy_no_memory.first())
            log_refusal("present copy: the source has no memory of its own (kind %u): the present is not made, "
                        "and because pfnPresent names no status the runtime loses the device "
                        "(handling-errors.md: an error the DDI does not allow is critical)",
                        static_cast<unsigned>(r->kind));
        return E_INVALIDARG;
    }
    native12::PresentCopyShape shape{};
    const native12::PresentCopy why = native12::present_copy_admit(r->desc, &shape);
    if (why != native12::PresentCopy::Admitted) {
        if (present_copy_refused[static_cast<size_t>(why)].first())
            // What the refusal costs, named as it is: pfnPresent returns void and may report no status of its
            // own, so the caller's report_device_error reaches pfnSetErrorCb with a code this DDI does not
            // allow, and "the runtime ... will then lose the device on purpose"
            // (ref\windows-driver-docs\windows-driver-docs-pr\display\handling-errors.md:15 and :17). There is
            // no softer answer at this DDI: fill_present has none for a present with no source.
            log_refusal("present copy: the source cannot be copied into a linear surface (%s): format %d, "
                        "%llux%u, %u slices, %u mips, %u samples, flags 0x%x; the present is not made, and "
                        "because pfnPresent names no status the runtime loses the device",
                        native12::present_copy_text(why), static_cast<int>(r->desc.Format),
                        static_cast<unsigned long long>(r->desc.Width), r->desc.Height,
                        static_cast<unsigned>(r->desc.DepthOrArraySize), static_cast<unsigned>(r->desc.MipLevels),
                        r->desc.SampleDesc.Count, static_cast<unsigned>(r->desc.Flags));
        return E_INVALIDARG;
    }
    if (c->lost()) return DXGI_ERROR_DEVICE_REMOVED;
    // The source's pool, in the order its surfaces were made.
    PresentCopySurface* pool[native12::kPresentCopySurfacesPerSource]{};
    const native12::PresentCopySlot* slots[native12::kPresentCopySurfacesPerSource]{};
    unsigned count = 0;
    for (PresentCopySurface* s = r->present_copy; s; s = s->next) {
        if (s->width != shape.width || s->height != shape.height || s->format != shape.format) {
            // A resource's description cannot change; this is the backstop for one that did, and never a resize
            // path (a resize destroys the chain's resources and creates new ones, each with a pool of its own).
            // Refused, not remade: a surface of the old shape may still be read by a kernel present.
            if (present_copy_reshaped.first())
                log_refusal("present copy: the source's shape changed under its copy surface (%ux%u format %d became "
                            "%ux%u format %d): the present is not made",
                            s->width, s->height, static_cast<int>(s->format), shape.width, shape.height,
                            static_cast<int>(shape.format));
            return E_UNEXPECTED;
        }
        if (count == native12::kPresentCopySurfacesPerSource) return E_UNEXPECTED;    // never made: the cap holds
        pool[count] = s;
        slots[count] = &s->slot;
        ++count;
    }
    unsigned index = 0;
    const native12::PresentCopyChoice choice = native12::present_copy_choose(slots, count, pick.present_cpu, &index);
    PresentCopySurface* s = nullptr;
    switch (choice) {
    case native12::PresentCopyChoice::Reuse:
        s = pool[index];
        present_copy_reuse_count.fetch_add(1, std::memory_order_relaxed);
        break;
    case native12::PresentCopyChoice::Grow: {
        bool over_budget = false;
        const HRESULT made = make_present_copy_either(c, r, shape, &over_budget);
        if (FAILED(made)) {
            present_copy_refuse(over_budget ? "the device's copy surfaces have no room for another one"
                                            : "another one could not be made",
                                shape, count, c->present_copy_bytes.load(std::memory_order_relaxed), made);
            return over_budget ? E_OUTOFMEMORY : made;
        }
        s = r->present_copy;
        while (s && s->next) s = s->next;
        break;
    }
    case native12::PresentCopyChoice::Budget:
        present_copy_refuse("the source has its whole pool", shape, count,
                            c->present_copy_bytes.load(std::memory_order_relaxed), E_OUTOFMEMORY);
        return E_OUTOFMEMORY;
    case native12::PresentCopyChoice::Removed:
    default:
        if (present_copy_removed.first())
            log_refusal("present copy: a fence of the copy reads UINT64_MAX, the value of a removed device: the "
                        "present is not made");
        return DXGI_ERROR_DEVICE_REMOVED;
    }
    // A made surface is recorded on its resource; this says so to the reader and to /analyze, and is the one
    // place that would catch a maker that answered S_OK and left nothing behind.
    if (!s || !s->engine) return E_UNEXPECTED;
    // The surface's completion fence, before anything is recorded: a failure here leaves the list untouched, and a
    // new surface stays in the pool, unused, for the next present.
    HRESULT hr = pick.prepare(pick.state, s->slot);
    if (hr != S_OK) return FAILED(hr) ? hr : E_UNEXPECTED;
    auto* source = static_cast<ID3D12Resource*>(r->h.engine);
    ID3D12Resource* destination = s->engine;
    // The source is the presented back buffer, which the runtime's own rule leaves in
    // D3D12_RESOURCE_STATE_PRESENT - the same value as COMMON (d3d12.h: both are 0) - and the destination was
    // created in COMMON and is touched by nothing but this copy. Both pairs are balanced, so the list leaves the
    // state of both resources exactly as it found it and no later call of the application sees a state this
    // driver invented.
    struct Barriers {
        D3D12_RESOURCE_BARRIER b[2];
    } before{}, after{};
    for (unsigned i = 0; i < 2; ++i) {
        ID3D12Resource* resource = i ? destination : source;
        const D3D12_RESOURCE_STATES state = i ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE;
        before.b[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        before.b[i].Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        before.b[i].Transition.pResource = resource;
        before.b[i].Transition.Subresource = 0;
        before.b[i].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
        before.b[i].Transition.StateAfter = state;
        after.b[i] = before.b[i];
        after.b[i].Transition.StateBefore = state;
        after.b[i].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
    }
    // One entry each, in this order, on the list the runtime handed to pfnPresent and closes and executes right
    // afterwards. record() makes the engine call here, or writes the entry for the list's replay worker; either
    // way the order within the list is this order (replay.h, R1 and R2).
    record(l, [=](ID3D12GraphicsCommandList* e) { e->ResourceBarrier(2, before.b); });
    record(l, [=](ID3D12GraphicsCommandList* e) { e->CopyResource(destination, source); });
    record(l, [=](ID3D12GraphicsCommandList* e) { e->ResourceBarrier(2, after.b); });
    *allocation = s->allocation;
    *slot = &s->slot;
    ++s->presents;
    const uint64_t calls = present_copy_count.fetch_add(1, std::memory_order_relaxed) + 1;
    if (present_copy_first.first())
        log_refusal("present copy: the first present of a source that is not a linear primary is served by a copy "
                    "(format %d, %ux%u, pitch %u, allocation %#x)",
                    static_cast<int>(shape.format), shape.width, shape.height, s->row_pitch,
                    static_cast<unsigned>(s->allocation));
    if (!s->kernel_blt_format && present_copy_unblittable.insert(static_cast<uint32_t>(shape.format)))
        log_refusal("present copy: format %d is copied into LB7A format %u, which the kernel driver's GPU present "
                    "cannot blit (driver\\kmd\\wddm.c WddmLinearColorFormat): the present is legal and the frame "
                    "may stay unpainted",
                    static_cast<int>(shape.format), shape.d3dddi);
    if (present_copy_doubling(calls))
        log_line("present copy: %llu presents copied (%llu through this surface, %ux%u, pitch %u; %llu surfaces "
                 "made, %llu reuses, %llu refusals)",
                 static_cast<unsigned long long>(calls), static_cast<unsigned long long>(s->presents), s->width,
                 s->height, s->row_pitch,
                 static_cast<unsigned long long>(present_copy_surface_count.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(present_copy_reuse_count.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(present_copy_refusal_count.load(std::memory_order_relaxed)));
    return S_OK;
}

HRESULT present_copy_list_mark(DeviceContext* c, D3D12DDI_HCOMMANDLIST hlist,
                               native12::PresentCopyListMark** mark) noexcept {
    if (!mark) return E_INVALIDARG;
    *mark = nullptr;
    if (!c) return E_INVALIDARG;
    auto* l = record_of<CommandListRecord>(hlist.pDrvPrivate, Tag::CommandList, c);
    if (!l) return E_INVALIDARG;
    *mark = &l->present_copy;
    return S_OK;
}

HRESULT present_copy_slots(DeviceContext* c, D3D12DDI_HRESOURCE hres, native12::PresentCopySlot** slots,
                           unsigned capacity, unsigned* count) noexcept {
    if (!count) return E_INVALIDARG;
    *count = 0;
    if (!c || (capacity && !slots)) return E_INVALIDARG;
    auto* r = record_of<ResourceRecord>(hres.pDrvPrivate, Tag::Resource, c);
    if (!r) return E_INVALIDARG;
    if (!r->present_copy) return S_FALSE;
    unsigned n = 0;
    for (PresentCopySurface* s = r->present_copy; s; s = s->next) {
        if (n == capacity) return E_UNEXPECTED;
        slots[n++] = &s->slot;
    }
    *count = n;
    return S_OK;
}

HRESULT present_copy_surface_format(DeviceContext* c, D3D12DDI_HRESOURCE hres, uint32_t* lb7a) noexcept {
    if (!lb7a) return E_INVALIDARG;
    *lb7a = 0;
    if (!c) return E_INVALIDARG;
    auto* r = record_of<ResourceRecord>(hres.pDrvPrivate, Tag::Resource, c);
    if (!r) return E_INVALIDARG;
    if (!r->present_copy) return S_FALSE;
    *lb7a = r->present_copy->d3dddi;
    return S_OK;
}

HRESULT present_destination_format(DeviceContext* c, D3D12DDI_HRESOURCE hres, uint32_t* dxgi, uint32_t* lb7a) noexcept {
    if (!dxgi || !lb7a) return E_INVALIDARG;
    *dxgi = 0;
    *lb7a = 0;
    if (!c) return E_INVALIDARG;
    auto* r = record_of<ResourceRecord>(hres.pDrvPrivate, Tag::Resource, c);
    if (!r) return E_INVALIDARG;
    *dxgi = static_cast<uint32_t>(r->desc.Format);
    if (const AMDGPU_WDDM_SURFACE_FORMAT* row = native12::present_copy_format(*dxgi)) *lb7a = row->d3dddi;
    return S_OK;
}

uint64_t present_copies() noexcept { return present_copy_count.load(std::memory_order_relaxed); }
uint64_t present_copy_surfaces() noexcept { return present_copy_surface_count.load(std::memory_order_relaxed); }
uint64_t present_copy_reuses() noexcept { return present_copy_reuse_count.load(std::memory_order_relaxed); }

uint64_t shared_surface_retries() noexcept { return shared_retries.load(std::memory_order_relaxed); }

HRESULT object_allocation(DeviceContext* c, D3D12DDI_HANDLE_AND_TYPE object, D3DKMT_HANDLE* allocation) noexcept {
    if (!allocation) return E_INVALIDARG;
    *allocation = 0;
    if (!c) return E_INVALIDARG;
    const Backing* b = nullptr;
    switch (object.Type) {
    case D3D12DDI_HT_HEAP:
        if (auto* h = record_of<HeapRecord>(object.Handle, Tag::Heap, c)) {
            b = h->backing;
            break;
        }
        return E_INVALIDARG;
    case D3D12DDI_HT_0012_RESOURCE:
        if (auto* r = record_of<ResourceRecord>(object.Handle, Tag::Resource, c)) {
            // A reserved resource has no memory of its own: its tiles live in heaps, which are resident as heaps.
            if (r->kind == ResourceKind::Reserved) return S_FALSE;
            b = r->backing;                             // a placed resource shares its heap's backing
            break;
        }
        return E_INVALIDARG;
    case D3D12DDI_HT_DESCRIPTOR_HEAP:
        return record_of<DescriptorHeapRecord>(object.Handle, Tag::DescriptorHeap, c) ? S_FALSE : E_INVALIDARG;
    case D3D12DDI_HT_QUERY_HEAP:
        return record_of<QueryHeapRecord>(object.Handle, Tag::QueryHeap, c) ? S_FALSE : E_INVALIDARG;
    default:
        return E_INVALIDARG;
    }
    if (!b) return E_INVALIDARG;                        // no heap memory
    if (!b->imported) return S_FALSE;                   // EnginePrivateTest memory: no runtime allocation
    *allocation = b->memory.allocation;
    return S_OK;
}

HRESULT object_offer_allocation(DeviceContext* c, D3D12DDI_HANDLE_AND_TYPE object,
                                D3DKMT_HANDLE* allocation) noexcept {
    if (!allocation) return E_INVALIDARG;
    *allocation = 0;
    if (!c) return E_INVALIDARG;
    if (slab_suballoc_of(c, object)) return S_FALSE;    // never offer a shared slab under live siblings
    return object_allocation(c, object, allocation);
}

HRESULT object_debug_allocation_info(DeviceContext* c, D3D12DDI_HANDLE_AND_TYPE object,
                                     ObjectDebugAllocationInfo* out) noexcept {
    if (!out) return E_INVALIDARG;
    *out = {};
    if (!c) return E_INVALIDARG;
    const auto add_va = [out](D3DGPU_VIRTUAL_ADDRESS start, uint64_t size) noexcept {
        if (out->va_count < kMaxDebugAllocations && start != 0 && size > 0 && size <= UINT64_MAX - start) {
            out->va[out->va_count++] = {start, start + size};
        }
    };
    const auto add_kmt = [out](D3DKMT_HANDLE allocation, uint64_t offset, uint64_t size) noexcept {
        if (out->kmt_count < kMaxDebugAllocations && allocation != 0) {
            out->kmt[out->kmt_count++] = {allocation, 0u, offset, size};
        }
    };
    const auto fill_backing = [&](const Backing* b) noexcept -> HRESULT {
        if (!b) return E_INVALIDARG;
        if (!b->imported || b->memory.allocation == 0) return S_FALSE;
        add_kmt(b->memory.allocation, 0, b->memory.byte_size);
        add_va(b->memory.gpu_va, b->memory.byte_size);
        return S_OK;
    };
    const auto fill_internal = [&](const InternalCapturedAllocation* allocs, uint32_t count) noexcept -> HRESULT {
        const uint32_t n = std::min(count, kMaxDebugAllocations);
        for (uint32_t i = 0; i < n; ++i) {
            const auto& a = allocs[i];
            add_kmt(a.allocation, 0, a.byte_size);
            add_va(a.gpu_va, a.byte_size);
        }
        return (out->kmt_count > 0 || out->va_count > 0) ? S_OK : S_FALSE;
    };
    switch (object.Type) {
    case D3D12DDI_HT_HEAP: {
        auto* h = record_of<HeapRecord>(object.Handle, Tag::Heap, c);
        if (!h) return E_INVALIDARG;
        if (h->slab_alloc) {
            const Backing* b = h->backing;
            if (!b) return E_INVALIDARG;
            if (!b->imported || b->memory.allocation == 0) return S_FALSE;
            const uint64_t off = h->slab_alloc->offset;
            const uint64_t sz = h->slab_alloc->size;
            add_kmt(b->memory.allocation, off, sz);
            if (b->memory.gpu_va != 0 && off <= UINT64_MAX - b->memory.gpu_va)
                add_va(b->memory.gpu_va + off, sz);
            return S_OK;
        }
        return fill_backing(h->backing);
    }
    case D3D12DDI_HT_0012_RESOURCE: {
        auto* r = record_of<ResourceRecord>(object.Handle, Tag::Resource, c);
        if (!r) return E_INVALIDARG;
        switch (r->kind) {
        case ResourceKind::Committed:
            if (r->slab_alloc) {
                const Backing* b = r->backing;
                if (!b) return E_INVALIDARG;
                if (!b->imported || b->memory.allocation == 0) return S_FALSE;
                add_kmt(b->memory.allocation, r->offset, r->alloc_size);
                if (b->memory.gpu_va != 0 && r->offset <= UINT64_MAX - b->memory.gpu_va)
                    add_va(b->memory.gpu_va + r->offset, r->alloc_size);
                return S_OK;
            }
            return fill_backing(r->backing);
        case ResourceKind::Opened:
            return fill_backing(r->backing);
        case ResourceKind::Placed: {
            const Backing* b = r->backing;
            if (!b) return E_INVALIDARG;
            if (!b->imported) return S_FALSE;
            if (b->memory.gpu_va != 0 && r->offset < b->memory.byte_size &&
                r->offset <= UINT64_MAX - b->memory.gpu_va) {
                const uint64_t size = std::min(r->alloc_size, b->memory.byte_size - r->offset);
                const D3DGPU_VIRTUAL_ADDRESS start = b->memory.gpu_va + r->offset;
                add_va(start, size);
                if (out->va_count > 0) return S_OK;
            }
            return S_FALSE;
        }
        case ResourceKind::Reserved: {
            const uint32_t n = std::min(r->reserved_alloc_count, kMaxCapturedAllocations);
            // Pass 1: emit captured VA reservations (allocation == 0), skipping any device-global internal BO
            // lazily created on the first sparse resource (e.g. RADV's null_prt.bo).
            for (uint32_t i = 0; i < n; ++i) {
                const auto& a = r->reserved_allocs[i];
                if (a.allocation == 0) add_va(a.gpu_va, a.byte_size);
            }
            // Pass 2: reserved buffer fallback when no reservation was captured (e.g. offline tests with no
            // capture hook).
            if (out->va_count == 0 && r->desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && r->h.engine &&
                r->alloc_size > 0) {
                const D3DGPU_VIRTUAL_ADDRESS va =
                    static_cast<ID3D12Resource*>(r->h.engine)->GetGPUVirtualAddress();
                add_va(va, r->alloc_size);
            }
            // Pass 3: vkd3d-proton committed fallback for non-sparse reserved texture formats (no VA reservation
            // issued, only a dedicated internal BO mapping); still report VA ranges only (kmt_count stays 0).
            if (out->va_count == 0) {
                for (uint32_t i = 0; i < n; ++i) {
                    const auto& a = r->reserved_allocs[i];
                    if (a.allocation != 0) add_va(a.gpu_va, a.byte_size);
                }
            }
            return out->va_count > 0 ? S_OK : S_FALSE;
        }
        default:
            return E_INVALIDARG;
        }
    }
    case D3D12DDI_HT_DESCRIPTOR_HEAP: {
        auto* dh = record_of<DescriptorHeapRecord>(object.Handle, Tag::DescriptorHeap, c);
        if (!dh) return E_INVALIDARG;
        return fill_internal(dh->allocs, std::min(dh->alloc_count, kMaxCapturedAllocations));
    }
    case D3D12DDI_HT_QUERY_HEAP: {
        auto* qh = record_of<QueryHeapRecord>(object.Handle, Tag::QueryHeap, c);
        if (!qh) return E_INVALIDARG;
        return fill_internal(qh->allocs, std::min(qh->alloc_count, kMaxCapturedAllocations));
    }
    case D3D12DDI_HT_0040_COMMAND_POOL:
    case D3D12DDI_HT_COMMAND_ALLOCATOR: {
        auto* p = record_of<CommandPoolRecord>(object.Handle, Tag::CommandPool, c);
        if (!p) return E_INVALIDARG;
        if (Replay* rp = c->replay) replay_wait_pool_quiet(rp, p);
        if (!c->alloc_tag_query || !p->alloc_tag) return S_FALSE;
        InternalCapturedAllocation allocs[kMaxDebugAllocations]{};
        const uint32_t count = c->alloc_tag_query(c->alloc_tag_ctx, p->alloc_tag, allocs, kMaxDebugAllocations);
        return fill_internal(allocs, std::min(count, kMaxDebugAllocations));
    }
    default:
        return S_FALSE;
    }
}

void fill_core_resources(D3D12DDI_DEVICE_FUNCS_CORE_0088* t) noexcept {
    t->pfnCheckFormatSupport = check_format_support;
    t->pfnCheckMultisampleQualityLevels = check_multisample_quality_levels;
    t->pfnCalcPrivateHeapAndResourceSizes = calc_heap_and_resource;
    t->pfnCreateHeapAndResource = create_heap_and_resource_slot;
    t->pfnDestroyHeapAndResource = destroy_heap_and_resource;
    // D64 and D65 are this module's slots, not fail-safes: a fail-safe answers E_NOTIMPL, which the runtime takes
    // as a critical driver failure and pays for with the application's device (BD-075). D65 opens a shared surface
    // now; what it declines, it declines in a code the runtime survives.
    t->pfnCalcPrivateOpenedHeapAndResourceSizes = calc_opened_heap_and_resource;
    t->pfnOpenHeapAndResource = open_heap_and_resource;
    t->pfnMapHeap = map_heap;
    t->pfnUnmapHeap = unmap_heap;
    t->pfnCheckResourceVirtualAddress = check_resource_virtual_address;
    t->pfnCheckResourceAllocationInfo = check_resource_allocation_info;
    t->pfnCheckExistingResourceAllocationInfo = check_existing_resource_allocation_info;
    t->pfnCheckSubresourceInfo = check_subresource_info;
    t->pfnCheckResourceAllocationHandle = check_resource_allocation_handle;
}

void fill_list_resources(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* t, uint32_t) noexcept {
    t->pfnCopyBufferRegion = copy_buffer_region;
    t->pfnAtomicCopyBufferRegion = atomic_copy_buffer_region;
    t->pfnCopyTextureRegion = copy_texture_region;
    t->pfnResourceCopy = resource_copy;
    t->pfnDiscardResource = discard_resource;
    t->pfnResourceBarrier = resource_barrier;
    // L68 is in both tables: a compute list needs barriers as much as a 3D list does, and the runtime may send
    // legacy ResourceBarrier calls through this slot on either (ref\ddi-display d3d12umddi.md,
    // PFND3D12DDI_BARRIER_0088 Remarks). A bundle reaches it too; the engine drops a barrier recorded in a bundle,
    // which is what D3D12 says of one (vkd3d-proton bundle.c, d3d12_bundle_Barrier).
    t->pfnBarrier = barrier;
}

bool select_barrier(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* t, uint32_t ddi_build) noexcept {
    if (!t) return false;
    if (ddi_build == D3D12DDI_BUILD_VERSION_0092 || ddi_build == D3D12DDI_BUILD_VERSION_0093) {
        t->pfnBarrier = barrier;
        return true;
    }
    log_refusal("Barrier: no 0092-layout L68 entry for DDI build %u", static_cast<unsigned>(ddi_build));
    return false;
}

bool make_list_0094(const D3D12DDI_COMMAND_LIST_FUNCS_3D_0092& from, D3D12DDI_COMMAND_LIST_FUNCS_3D_0094* to) noexcept {
    // D3D12DDI_COMMAND_LIST_FUNCS_3D_0094 (H:11303-11382) is the 0092 table with PFND3D12DDI_BARRIER_0094 in L68:
    // the same 70 members in the same order, and every member other than L68 has the same type in both. Those are
    // copied as they are; L68 is written with the 0094 entry under its own type, and the 0088 entry of from is not
    // carried over.
    using T92 = D3D12DDI_COMMAND_LIST_FUNCS_3D_0092;
    using T94 = D3D12DDI_COMMAND_LIST_FUNCS_3D_0094;
    static_assert(sizeof(T94) == sizeof(T92) && offsetof(T94, pfnBarrier) == offsetof(T92, pfnBarrier) &&
                  offsetof(T94, pfnDispatchMesh) == offsetof(T92, pfnDispatchMesh) &&
                  offsetof(T94, pfnOmSetAlphaBlendFactor) == offsetof(T92, pfnOmSetAlphaBlendFactor) &&
                  std::is_same_v<decltype(T94::pfnDispatchMesh), decltype(T92::pfnDispatchMesh)> &&
                  std::is_same_v<decltype(T94::pfnOmSetAlphaBlendFactor), decltype(T92::pfnOmSetAlphaBlendFactor)>);
    if (!to) return false;
    std::memcpy(to, &from, sizeof(*to));
    to->pfnBarrier = barrier_0094;
    return true;
}

} // namespace engine_ddi
