/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "ddi-entry.h"
#include "runtime-engine-resource.h"
#include "umd-etw.h"
#include <cstdint>
#include <vector>
namespace bc250::umd {
// The plane a D3D11.1 view create argument names: none. That table has no plane field, so the view
// format is the only thing that can name a chroma plane there, and the engine derives the plane from
// it. The three view implementations take this value instead of a plane and then call the engine
// entry that derives one, because sending plane 0 would make every planar view on that table fail
// (BD-071 review). The WDDM 2.0 table names the plane itself and never sends this value.
constexpr UINT ddi_plane_from_view_format=~0u;
struct DdiResource {
    ID3D11Resource *object;
    D3D10DDIRESOURCE_TYPE dimension;
    // Runtime resource handle (hRTResource) owned by this logical DDI slot.
    // Never rotated: RotateResourceIdentities moves backing allocations while
    // keeping each logical slot's hRTResource fixed (dxgiddi.md).
    HANDLE runtime_resource=nullptr;
    // Borrowed identity supplied by the runtime-allocation owner/importer.
    // Zero for ordinary engine-owned resources. Rotation must move this pair
    // with image storage.
    D3DKMT_HANDLE present_allocation=0;
    UINT present_subresource=0;
    // BD-065: a present buffer that is not shared, not a primary and not displayable. Flip-model buffers are
    // shared with the compositor or are primaries; only a blt-model swap chain presents a buffer like this.
    bool blt_model_buffer=false;
    // BD-407: a multisampled blt-model buffer (multisampled_present_buffer). It is an engine texture without a kernel
    // allocation, because a linear LB7A allocation holds one sample a pixel. present_allocation stays 0, and each
    // Present of it resolves into a present shadow (present_resolve_format).
    bool resolve_on_present=false;
    RuntimeSurface *runtime_surface=nullptr; // DeviceOwner owns; COM object is borrowed.
    // BD-309: the kernel allocations of an engine-private resource from its offer until its reclaim. The engine
    // names at most kEngineOfferCapacity memory objects; a resource with more stays an offer hint.
    static constexpr UINT kEngineOfferCapacity=8;
    D3DKMT_HANDLE engine_offered[kEngineOfferCapacity]{};
    UINT engine_offered_count=0;
    // BD-372: the reclaim of this engine-private resource reported an allocation NOT_COMMITTED. The resource has no
    // backing from then on, and the application must not use it again (DXGI_RECLAIM_RESOURCE_RESULTS): the engine
    // gets no EndOffer (no map of memory without backing), a later offer is a hint, and a later reclaim reports
    // NOT_COMMITTED again without a kernel call.
    bool engine_decommitted=false;
    // WDDM 2.0 resource layout metadata (pfnGetResourceLayout and planar Map/Unmap).
    DXGI_FORMAT format=DXGI_FORMAT_UNKNOWN;
    UINT width=0,height=0,depth=0,mip_levels=0,array_size=0;
    D3D11_USAGE usage=D3D11_USAGE_DEFAULT;
    UINT cpu_access=0;
    UINT bind_flags=0,misc_flags=0;
    bool has_buffer_flags=false;
    D3D11_TEXTURE_LAYOUT texture_layout=D3D11_TEXTURE_LAYOUT_UNDEFINED;
    // Active per-base-subresource planar map tracking (lazily allocated for planar resources only,
    // cleared on last-plane Unmap and in destroy()).
    struct PlanarMapEntry {
        UINT base_subresource=0;
        UINT plane_mask=0;
        void *base_data=nullptr;
    };
    std::vector<PlanarMapEntry> *planar_maps=nullptr;
    // BD-223: a decoder buffer holds its bytes here, in host memory of this shell, and has no engine buffer. The
    // runtime maps the block for the application, and the slice parsing reads it without a readback. The block
    // belongs to this resource and is freed with it. Every other resource leaves it null. A raw block, not a
    // container: the runtime supplies this structure's storage and the shell value-initializes it in place.
    unsigned char *decoder_bytes=nullptr;
    UINT decoder_bytes_size=0;
    // Monotonic non-owning resource identity stamped on every successful create or open and cleared
    // to 0 on destroy or refusal. Consumers that check whether a view still names the same texture
    // compare this value instead of taking an extra COM reference on ID3D11Resource.
    uint64_t identity=0;
};
struct ResourceDescription {
    D3D10DDIRESOURCE_TYPE dimension{};
    D3D11_BUFFER_DESC buffer{};
    D3D11_TEXTURE1D_DESC texture1d{};
    D3D11_TEXTURE2D_DESC texture2d{};
    D3D11_TEXTURE3D_DESC texture3d{};
    D3D11_TEXTURE_LAYOUT texture_layout=D3D11_TEXTURE_LAYOUT_UNDEFINED;
    std::vector<D3D11_SUBRESOURCE_DATA> initial;
};
// The UMD logging mapping of a resource with a runtime surface (umd-etw.h): the hResource of the DDI, which is this
// DdiResource, holds the whole kernel allocation of its surface from offset 0. Only for a resource whose
// runtime_surface is set.
inline UINT64 umd_etw_resource(const DdiResource &resource) noexcept {
    return UINT64(reinterpret_cast<UINT_PTR>(&resource));
}
inline etw::AllocationMapping runtime_surface_mapping(const DdiResource &resource) noexcept {
    const RuntimeSurface &surface=*resource.runtime_surface;
    return {umd_etw_resource(resource),UINT64(surface.allocation.allocation),0,surface.bytes,etw::usage::none,
            etw::AllocationSemantic::none};
}
HRESULT convert_texture_layout(D3DWDDM2_0DDI_TEXTURE_LAYOUT layout,D3D11_TEXTURE_LAYOUT &output);
HRESULT convert_resource(const D3D11DDIARG_CREATERESOURCE &input,ResourceDescription &output,bool wddm2_0=false);
// Pure WDDM 2.0 subresource layout query matching DXVK's linear staging buffer layout for
// MapOnDefaultTextures (pfnGetResourceLayout and planar Map/Unmap).
inline constexpr UINT format_plane_count(DXGI_FORMAT format) noexcept {
    switch (format) {
    case DXGI_FORMAT_NV12: case DXGI_FORMAT_420_OPAQUE:
    case DXGI_FORMAT_P010: case DXGI_FORMAT_P016:
    case DXGI_FORMAT_NV11: case DXGI_FORMAT_P208:
        return 2;
    default:
        return 1;
    }
}
bool compute_subresource_layout(const DdiResource &resource,UINT subresource,
    D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT &output);
void fill_resource_layout(const DdiResource &resource,UINT subresourceCount,D3DKMT_HANDLE *phAllocation,
    D3DWDDM2_0DDI_TEXTURE_LAYOUT *pTextureLayout,UINT *pMipLevelSwizzleTransition,
    D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT *pSubresourceLayout);
// BD-223: true for a resource whose bytes this shell holds in host memory instead of an engine buffer: a buffer
// with D3D11_DDI_BIND_DECODER. Those are the DXVA buffers of one decode (the picture parameters, the slice control,
// the bitstream and the quantization matrices). The runtime writes them on the CPU and the slice parsing reads them
// on the CPU, so an engine buffer would only add a readback. A decoder texture is an engine image and is not one.
bool host_decoder_buffer(const D3D11DDIARG_CREATERESOURCE &desc);
// BD-223: makes the host-memory block of a decoder buffer: `bytes` zeroed bytes, with `initial` copied over them
// when the runtime sent initial data. S_OK sets *block and *size, and the caller then owns the block and frees it
// with delete[]. E_INVALIDARG is a buffer of no bytes, E_OUTOFMEMORY a block this shell cannot make. On a failure
// *block stays null and *size stays 0, so a refused create leaves no partial resource.
HRESULT make_host_decoder_bytes(UINT bytes,const D3D11_SUBRESOURCE_DATA *initial,unsigned char **block,UINT *size);
// BD-223: what ResourceMap answers for a decoder buffer, which is host memory of this shell: the block itself,
// with the size of the block as both pitches. No GPU work can own it, so the answer does not depend on the map
// type or on DO_NOT_WAIT, and there is nothing for ResourceUnmap to do.
D3D10DDI_MAPPED_SUBRESOURCE host_decoder_map(const DdiResource &resource);
// The status that CreateResource reports when it does not complete `desc` after the failure `hr`
// (ddi_create_resource_status): DXGI_DDI_ERR_UNSUPPORTED only for a primary, never device removal for a refusal.
HRESULT create_refusal(const D3D11DDIARG_CREATERESOURCE &desc,HRESULT hr);
// Formats one diagnostic line for a refused non-shared CreateResource call (step "convert" or "engine").
// When converted is non-null (step "engine"), the converted ResourceDescription fields are formatted;
// when null (step "convert"), the raw D3D11DDIARG_CREATERESOURCE fields are formatted (reading TextureLayout
// only when wddm2_0 is true).
int format_create_refused_note(char *out,size_t outSize,const char *step,HRESULT hr,HRESULT reported,bool wddm2_0,
    const D3D11DDIARG_CREATERESOURCE &desc,const ResourceDescription *converted,unsigned long tid) noexcept;
// Emits one bounded diagnostic line through device_life_note while budget > 0.
void create_refused_note(std::atomic_uint &budget,const char *step,HRESULT hr,HRESULT reported,bool wddm2_0,
    const D3D11DDIARG_CREATERESOURCE &desc,const ResourceDescription *converted) noexcept;
// Process-wide budget of non-shared CreateResource refusal lines (16 per process, exposed for host tests).
std::atomic_uint &create_refused_note_budget() noexcept;
struct MemoryBudgetKmt;   // memory-budget.h: the three kernel entries of the memory budget query
struct MemoryBudgets;     // memory-budget.h: the answer of one such query
// Formats the second line of a surface that the kernel refused for lack of memory: the step, the refusal itself,
// what this process uses of the video memory (local) and of the system memory (non-local) with the budget of each
// in bytes, and the status of the query and of the close of the adapter handle. The line of the refused call has a
// budget of its own, so this line names the refusal as well: alone, a query status of zero must not read as a
// successful allocation.
int format_refused_memory_note(char *out,size_t outSize,const char *step,HRESULT hr,HANDLE runtime,
    const MemoryBudgets &budgets,unsigned long tid) noexcept;
// Emits that line for a refusal with E_OUTOFMEMORY, while budget > 0. The slot is taken before the kernel calls,
// so two threads cannot both pass the last slot, and the kernel work has the same bound as the lines. `table` gives
// the kernel entries and is called for an accepted line only, because the entries of this system are read from
// gdi32.dll at the first call. A null table writes nothing and spends nothing.
void refused_memory_note(std::atomic_uint &budget,UINT64 luid,const MemoryBudgetKmt &(*table)(),const char *step,
    HRESULT hr,HANDLE runtime) noexcept;
// Process-wide budget of these lines (16 per process, exposed for host tests).
std::atomic_uint &refused_memory_note_budget() noexcept;
// BD-058: the status that OpenResource reports on refusal (ddi_open_resource_status): preserves
// D3DDDIERR_DEVICEREMOVED and real E_OUTOFMEMORY; maps all other refusals to D3DDDIERR_APPLICATIONERROR.
HRESULT unopenable_resource(HRESULT hr);
// BD-407: a multisampled back buffer of a blt-model swap chain (DXGI_SWAP_EFFECT_DISCARD or SEQUENTIAL with
// SampleDesc.Count above 1): a TEXTURE2D with BIND_PRESENT that is not shared and not displayable, with no primary
// descriptor (windowed) or an optional one (DXGI_DDI_PRIMARY_OPTIONAL, a full-screen back buffer). DXGI moves its
// content with BltDXGI and the Resolve flag, or presents it with the Blt flag (dxgi-presentation-path.md), so it
// does not need a kernel allocation. A front buffer or a proxy (a primary that is not optional) is not one.
bool multisampled_present_buffer(const D3D11DDIARG_CREATERESOURCE &);
// The engine description of such a buffer: the same texture without the present flags. A format without a
// composed row (or A8) is refused, because present_resolve_format has no shadow for it.
HRESULT convert_multisampled_present_buffer(const D3D11DDIARG_CREATERESOURCE &,ResourceDescription &);
// BD-407: the scan-out opt-out of a multisampled primary. The shell cannot scan out a multisampled surface, so it
// sets DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT in the descriptor's DriverFlags. For an optional back buffer, DXGI
// then presents with Blt instead of Flip; with the DXGI_DDI_ERR_UNSUPPORTED refusal of a front buffer or a proxy,
// DXGI puts a single-sample proxy between the buffers and the primary (passing-dxgi-information-at-resource-
// creation-time.md). Returns true when it set the flag. A single-sample primary is not changed.
bool opt_out_multisampled_scanout(const D3D11DDIARG_CREATERESOURCE &);
// True for a create whose E26R record an opener can reach, so a record that the contract's own writer must
// write (driver/contract/bc250_shared_surface.h, Bc250SharedSurfaceResourceEncode). convert_runtime_resource
// branches on this once: such a create is refused when the contract refuses its record, while a private
// create keeps this shell's write and D3D11's wider admission (a tiled texture2d, BD-419).
bool record_may_be_opened(const RuntimeSurfaceRequest &);
// scanout is the device's scan-out source (scanout-primary.h); nullptr asks for no scan-out primary.
HRESULT convert_runtime_resource(const D3D11DDIARG_CREATERESOURCE &,HANDLE,RuntimeSurfaceRequest &,D3D11_TEXTURE2D_DESC1 &,
    const ScanoutSource *scanout=nullptr);
HRESULT decode_open_resource(const D3D10DDIARG_OPENRESOURCE &,BC250_WDDM_ALLOCATION_PRIVATE &,D3D11_TEXTURE2D_DESC1 &,
    BC250_WDDM_NV12_PRIVATE *nv12=nullptr,bool *crossAdapter=nullptr,
    BC250_SURFACE_RESOURCE_PRIVATE *resourceRecord=nullptr,bool *bareOpen=nullptr);
// BD-373 step 3: the form of a shared resource. engine_layout_resource is true for a shared resource that is not a
// primary, a present buffer or displayable and that the LINEAR SURFACE form cannot hold; convert_engine_resource
// makes its engine description (without the sharing flags) or refuses it with *why (a BC250_SR_WHY_* string).
// engine_layout_open is true for an OpenResource whose record is an S26R record (bc250_shared_resource.h).
bool engine_layout_resource(const D3D11DDIARG_CREATERESOURCE &);
void clear_planar_maps(DdiResource &resource) noexcept;
HRESULT convert_engine_resource(const D3D11DDIARG_CREATERESOURCE &,EngineResourceDesc &,ResourceDescription &,
    const char **why,bool wddm2_0=false);
bool engine_layout_open(const D3D10DDIARG_OPENRESOURCE &);
void install_resource_ddi(D3D11_1DDI_DEVICEFUNCS &table);
void install_resource_wddm2_0_ddi(D3DWDDM2_0DDI_DEVICEFUNCS &table);
}
