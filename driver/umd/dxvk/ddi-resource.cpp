// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ddi-resource.h"
#include "diagnostics.h"
#include "memory-budget.h"
#include "runtime-surface-format.h"
#include <algorithm>
#include <utility>
#include <cstring>
#include <new>
namespace bc250::umd {
namespace {
// One line for every change of the scan-out answer, as the D3D12 shell writes it (heap-import.cpp,
// scanout_note): a trial must be able to read which clause decided each chain a game made. A game that
// recreates the same chain at the same mode adds nothing; the budget bounds a game that alternates forever,
// and the last line of the budget says that it ran out. mode is the primary descriptor's ModeDesc (0x0
// without a descriptor).
void scanout_primary_note(const ScanoutPrimaryDecision &decision,const ScanoutSource *source,bool displayable,
    UINT vidpn_source,unsigned dxgi,unsigned width,unsigned height,unsigned pitch,unsigned mode_width,
    unsigned mode_height) noexcept {
    const unsigned long force_cpu=source ? source->force_cpu : 0;
    // The compositor's record as this decision read it; "not-read" when an earlier clause decided first.
    const char *desktop=decision.desktop_read ?
        bc250_desktop_route_text(decision.desktop_status,decision.desktop.route) : "not-read";
    const unsigned long long words[]={unsigned(decision.reason),unsigned(decision.switch_state),width,height,pitch,
        dxgi,decision.caps.flags,decision.caps.post_width,decision.caps.post_height,force_cpu,displayable ? 1u : 0u,
        vidpn_source,decision.desktop.pid,mode_width,mode_height};
    unsigned long long key=1469598103934665603ull;                    // FNV-1a over the fields the line prints
    for (const unsigned long long word:words)
        for (unsigned i=0;i<8;++i) key=(key^((word>>(i*8))&0xFFu))*1099511628211ull;
    for (const char *c=desktop;*c;++c) key=(key^static_cast<unsigned char>(*c))*1099511628211ull;
    static std::atomic<unsigned long long> last{0};
    static std::atomic_int budget{64};
    if (last.exchange(key,std::memory_order_relaxed)==key) return;
    const int left=budget.fetch_sub(1,std::memory_order_relaxed);
    if (left<=0) return;
    char text[320];
    std::snprintf(text,sizeof(text),
        "M15.14 d3d11 scanout %s switch=%s chain=%ux%u pitch=%u format=%u displayable=%u vidpn=%u caps=%08X "
        "source=%ux%u mode=%ux%u forcecpu=%lu desktop=%s desktop_pid=%u%s\n",
        scanout_primary_reason_text(decision.reason),scanout_primary_switch_text(decision.switch_state),width,
        height,pitch,dxgi,displayable ? 1u : 0u,vidpn_source,decision.caps.flags,decision.caps.post_width,
        decision.caps.post_height,mode_width,mode_height,force_cpu,desktop,decision.desktop.pid,
        left==1 ? " budget-spent" : "");
    OutputDebugStringA(text);
    amdgpu_wddm_log::print("%s",text);
}
// UMD logging of a resource whose memory the engine owns (BD-373, engine ABI 1.8): the engine keeps its memory and
// writes its events (engine-memory-log.h), with the hResource as the cookie, as the shell's own table has it. Cookie
// 0 ends tracking, before the last release. Logging is optional: a failure leaves the resource complete.
void track_engine_memory(DeviceOwner &owner,const DdiResource &s,bool track) noexcept {
#if BC250_DXVK_ENGINE_ABI_MINOR>=8
    if (s.object) (void)owner.memory_log().track(s.object,track ? umd_etw_resource(s) : 0);
#else
    (void)owner; (void)s; (void)track;
#endif
}
uint64_t next_resource_identity() noexcept {
    static std::atomic_uint64_t counter{0};
    return counter.fetch_add(1,std::memory_order_relaxed)+1;
}
}
HRESULT convert_texture_layout(D3DWDDM2_0DDI_TEXTURE_LAYOUT layout,D3D11_TEXTURE_LAYOUT &out) {
    switch (layout) {
    case D3DWDDM2_0DDI_TL_UNDEFINED:
        out=D3D11_TEXTURE_LAYOUT_UNDEFINED; return S_OK;
    case D3DWDDM2_0DDI_TL_ROW_MAJOR:
        out=D3D11_TEXTURE_LAYOUT_ROW_MAJOR; return S_OK;
    // Adapter GetCaps reports Supports64KStandardSwizzle = FALSE and 0 device-dependent layouts.
    case D3DWDDM2_0DDI_TL_STANDARD_SWIZZLE_64K_TILE:
    default:
        return DXGI_DDI_ERR_UNSUPPORTED;
    }
}
HRESULT convert_resource(const D3D11DDIARG_CREATERESOURCE &s,ResourceDescription &out,bool wddm2_0) {
    // Shared/primary ownership belongs to the runtime allocation/import path.
    // Never silently create an engine-private replacement for these resources.
    if (s.pPrimaryDesc || (s.BindFlags & D3D10_DDI_BIND_PRESENT) ||
        (s.MiscFlags & (D3D10_DDI_RESOURCE_MISC_SHARED|D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE))) return E_NOTIMPL;
    if (!s.pMipInfoList || !s.MipLevels || !s.ArraySize) return E_INVALIDARG;
    D3D11_USAGE usage;
    switch(s.Usage) {
    case D3D10_DDI_USAGE_DEFAULT: usage=D3D11_USAGE_DEFAULT; break;
    case D3D10_DDI_USAGE_IMMUTABLE: usage=D3D11_USAGE_IMMUTABLE; break;
    case D3D10_DDI_USAGE_DYNAMIC: usage=D3D11_USAGE_DYNAMIC; break;
    case D3D10_DDI_USAGE_STAGING: usage=D3D11_USAGE_STAGING; break;
    default: return E_INVALIDARG;
    }
    if (usage==D3D11_USAGE_IMMUTABLE && !s.pInitialDataUP) return E_INVALIDARG;
    UINT bind=0,remaining=s.BindFlags;
#define BIND(ddi,api) if (remaining & ddi) { bind|=api; remaining&=~UINT(ddi); }
    BIND(D3D10_DDI_BIND_VERTEX_BUFFER,D3D11_BIND_VERTEX_BUFFER);
    BIND(D3D10_DDI_BIND_INDEX_BUFFER,D3D11_BIND_INDEX_BUFFER);
    BIND(D3D10_DDI_BIND_CONSTANT_BUFFER,D3D11_BIND_CONSTANT_BUFFER);
    BIND(D3D10_DDI_BIND_SHADER_RESOURCE,D3D11_BIND_SHADER_RESOURCE);
    BIND(D3D10_DDI_BIND_STREAM_OUTPUT,D3D11_BIND_STREAM_OUTPUT);
    BIND(D3D10_DDI_BIND_RENDER_TARGET,D3D11_BIND_RENDER_TARGET);
    BIND(D3D10_DDI_BIND_DEPTH_STENCIL,D3D11_BIND_DEPTH_STENCIL);
    BIND(D3D11_DDI_BIND_UNORDERED_ACCESS,D3D11_BIND_UNORDERED_ACCESS);
    // The video bind flags. DECODER and VIDEO_ENCODER have the same value in the DDI and in the API,
    // and the engine carries them without a usage of their own, so a planar image is still sampled
    // and written the way its other bind flags ask. The media pipeline asks for NV12 with
    // SHADER_RESOURCE|DECODER, and E_NOTIMPL for that costs the device, because CreateResource may
    // not report it (BD-071). D3D11_DDI_BIND_CAPTURE has no API flag at all, so the engine cannot be
    // asked for a capture-capable resource: the request falls through to the answer below, which
    // fails that one call. Consuming the bit would hand the video capture engine a resource it cannot
    // write (BD-071 review). This driver reports no CAPTURE format support, so the runtime does not
    // ask.
    BIND(D3D11_DDI_BIND_DECODER,D3D11_BIND_DECODER);
    BIND(D3D11_DDI_BIND_VIDEO_ENCODER,D3D11_BIND_VIDEO_ENCODER);
#undef BIND
    // A bind flag this driver does not know is a request it cannot serve, which is what
    // DXGI_DDI_ERR_UNSUPPORTED says. The runtime then fails the caller instead of losing the device.
    if (remaining) return DXGI_DDI_ERR_UNSUPPORTED;
    if (s.MapFlags & ~UINT(D3D10_DDI_CPU_ACCESS_MASK)) return E_INVALIDARG;
    UINT cpu=0;
    if (s.MapFlags & D3D10_DDI_CPU_ACCESS_READ) cpu|=D3D11_CPU_ACCESS_READ;
    if (s.MapFlags & D3D10_DDI_CPU_ACCESS_WRITE) cpu|=D3D11_CPU_ACCESS_WRITE;
    UINT misc=0; remaining=s.MiscFlags;
#define MISC(ddi,api) if (remaining & ddi) { misc|=api; remaining&=~UINT(ddi); }
    MISC(D3D10_DDI_RESOURCE_AUTO_GEN_MIP_MAP,D3D11_RESOURCE_MISC_GENERATE_MIPS);
    // A present hint with no API flag of its own. The present path above answers E_NOTIMPL before
    // this loop, so the bit only arrives here without BIND_PRESENT, and then it asks for nothing.
    MISC(D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT,0u);
    MISC(D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS,D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS);
    MISC(D3D11_DDI_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS,D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS);
    MISC(D3D11_DDI_RESOURCE_MISC_BUFFER_STRUCTURED,D3D11_RESOURCE_MISC_BUFFER_STRUCTURED);
    MISC(D3D11_DDI_RESOURCE_MISC_RESOURCE_CLAMP,D3D11_RESOURCE_MISC_RESOURCE_CLAMP);
    // Tiled resources (WDDM 1.3 flags, sent only once an FL12 adapter reports tiled tiers).
    MISC(D3DWDDM1_3DDI_RESOURCE_MISC_TILED,D3D11_RESOURCE_MISC_TILED);
    MISC(D3DWDDM1_3DDI_RESOURCE_MISC_TILE_POOL,D3D11_RESOURCE_MISC_TILE_POOL);
#undef MISC
    if (remaining) return DXGI_DDI_ERR_UNSUPPORTED;
    ResourceDescription d; d.dimension=s.ResourceDimension;
    const auto &m=s.pMipInfoList[0];
    if (!m.TexelWidth) return E_INVALIDARG;
    const bool buffer=s.ResourceDimension==D3D10DDIRESOURCE_BUFFER || s.ResourceDimension==D3D11DDIRESOURCE_BUFFEREX;
    UINT subresources=1;
    if (buffer) {
        if (s.MipLevels!=1 || s.ArraySize!=1) return E_INVALIDARG;
        d.buffer={m.TexelWidth,usage,bind,cpu,misc,s.ByteStride};
    } else {
        // DDI supplies logical texels and padded physical dimensions. COM wants
        // logical dimensions; padding belongs to the backend allocation.
        if (s.MipLevels>D3D11_REQ_MIP_LEVELS || s.ArraySize>D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION) return E_INVALIDARG;
        subresources=s.MipLevels*s.ArraySize;
        switch(s.ResourceDimension) {
        case D3D10DDIRESOURCE_TEXTURE1D:
            d.texture1d={m.TexelWidth,s.MipLevels,s.ArraySize,s.Format,usage,bind,cpu,misc}; break;
        case D3D10DDIRESOURCE_TEXTURECUBE:
            if (s.ArraySize%6 || m.TexelWidth!=m.TexelHeight) return E_INVALIDARG;
            misc|=D3D11_RESOURCE_MISC_TEXTURECUBE;
            [[fallthrough]];
        case D3D10DDIRESOURCE_TEXTURE2D:
            if (!m.TexelHeight) return E_INVALIDARG;
            d.texture2d={m.TexelWidth,m.TexelHeight,s.MipLevels,s.ArraySize,s.Format,s.SampleDesc,usage,bind,cpu,misc}; break;
        case D3D10DDIRESOURCE_TEXTURE3D:
            if (s.ArraySize!=1 || !m.TexelHeight || !m.TexelDepth) return E_INVALIDARG;
            d.texture3d={m.TexelWidth,m.TexelHeight,m.TexelDepth,s.MipLevels,s.Format,usage,bind,cpu,misc}; break;
        default: return E_INVALIDARG;
        }
        for (UINT level=1;level<s.MipLevels;++level) {
            const auto &a=s.pMipInfoList[level-1]; const auto &b=s.pMipInfoList[level];
            if (b.TexelWidth!=std::max(1u,a.TexelWidth/2)) return E_INVALIDARG;
            if (s.ResourceDimension!=D3D10DDIRESOURCE_TEXTURE1D && b.TexelHeight!=std::max(1u,a.TexelHeight/2)) return E_INVALIDARG;
            if (s.ResourceDimension==D3D10DDIRESOURCE_TEXTURE3D && b.TexelDepth!=std::max(1u,a.TexelDepth/2)) return E_INVALIDARG;
        }
    }
    if (s.pInitialDataUP) {
        d.initial.reserve(subresources);
        for (UINT i=0;i<subresources;++i) {
            const auto &a=s.pInitialDataUP[i];
            if (!a.pSysMem) return E_INVALIDARG;
            d.initial.push_back({a.pSysMem,a.SysMemPitch,a.SysMemSlicePitch});
        }
    }
    // D3D11.1 callers allocate a shorter struct without TextureLayout; only read
    // TextureLayout on WDDM 2.0+ tables where the field is present.
    d.texture_layout=D3D11_TEXTURE_LAYOUT_UNDEFINED;
    if (wddm2_0 && !buffer && s.ResourceDimension!=D3D10DDIRESOURCE_TEXTURE1D) {
        const HRESULT layoutHr=convert_texture_layout(s.TextureLayout,d.texture_layout);
        if (FAILED(layoutHr)) return layoutHr;
    }
    out=std::move(d); return S_OK;
}
namespace {
struct DxgiLayoutMetrics {
    UINT block_w;
    UINT block_h;
    UINT block_bytes;
};
// Matches DXVK D3D11CommonTexture::DetermineSubresourceLayout for linear staging buffers.
bool dxgi_plane_metrics(DXGI_FORMAT format,UINT plane,DxgiLayoutMetrics &out,UINT &sub_x,UINT &sub_y) {
    sub_x=1; sub_y=1;
    switch (format) {
    case DXGI_FORMAT_NV12: case DXGI_FORMAT_420_OPAQUE:
        if (plane==0) { out={1,1,1}; return true; }
        if (plane==1) { out={1,1,2}; sub_x=2; sub_y=2; return true; }
        return false;
    case DXGI_FORMAT_P010: case DXGI_FORMAT_P016:
        if (plane==0) { out={1,1,2}; return true; }
        if (plane==1) { out={1,1,4}; sub_x=2; sub_y=2; return true; }
        return false;
    case DXGI_FORMAT_NV11:
        if (plane==0) { out={1,1,1}; return true; }
        if (plane==1) { out={1,1,2}; sub_x=4; sub_y=1; return true; }
        return false;
    case DXGI_FORMAT_P208:
        if (plane==0) { out={1,1,1}; return true; }
        if (plane==1) { out={1,1,2}; sub_x=2; sub_y=1; return true; }
        return false;
    default: break;
    }
    if (plane!=0) return false;
    switch (format) {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_UINT: case DXGI_FORMAT_R32G32B32A32_SINT:
        out={1,1,16}; return true;
    case DXGI_FORMAT_R32G32B32_TYPELESS: case DXGI_FORMAT_R32G32B32_FLOAT:
    case DXGI_FORMAT_R32G32B32_UINT: case DXGI_FORMAT_R32G32B32_SINT:
        out={1,1,12}; return true;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SNORM: case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R32G32_TYPELESS: case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R32G32_UINT: case DXGI_FORMAT_R32G32_SINT:
    case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS: case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
    case DXGI_FORMAT_Y416:
        out={1,1,8}; return true;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_UINT: case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8B8A8_UINT:
    case DXGI_FORMAT_R8G8B8A8_SNORM: case DXGI_FORMAT_R8G8B8A8_SINT:
    case DXGI_FORMAT_R16G16_TYPELESS: case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16G16_UNORM: case DXGI_FORMAT_R16G16_UINT:
    case DXGI_FORMAT_R16G16_SNORM: case DXGI_FORMAT_R16G16_SINT:
    case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_FLOAT: case DXGI_FORMAT_R32_UINT: case DXGI_FORMAT_R32_SINT:
    case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
    case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    case DXGI_FORMAT_AYUV: case DXGI_FORMAT_Y410:
        out={1,1,4}; return true;
    case DXGI_FORMAT_R8G8_TYPELESS: case DXGI_FORMAT_R8G8_UNORM:
    case DXGI_FORMAT_R8G8_UINT: case DXGI_FORMAT_R8G8_SNORM: case DXGI_FORMAT_R8G8_SINT:
    case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16_SNORM: case DXGI_FORMAT_R16_SINT:
    case DXGI_FORMAT_B5G6R5_UNORM: case DXGI_FORMAT_B5G5R5A1_UNORM:
    case DXGI_FORMAT_B4G4R4A4_UNORM: case DXGI_FORMAT_A4B4G4R4_UNORM:
    case DXGI_FORMAT_A8P8:
        out={1,1,2}; return true;
    case DXGI_FORMAT_R8_TYPELESS: case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8_UINT: case DXGI_FORMAT_R8_SNORM: case DXGI_FORMAT_R8_SINT:
    case DXGI_FORMAT_A8_UNORM: case DXGI_FORMAT_AI44: case DXGI_FORMAT_IA44: case DXGI_FORMAT_P8:
        out={1,1,1}; return true;
    case DXGI_FORMAT_R1_UNORM:
        out={8,1,1}; return true;
    case DXGI_FORMAT_R8G8_B8G8_UNORM: case DXGI_FORMAT_G8R8_G8B8_UNORM: case DXGI_FORMAT_YUY2:
        out={2,1,4}; return true;
    case DXGI_FORMAT_Y210: case DXGI_FORMAT_Y216:
        out={2,1,8}; return true;
    case DXGI_FORMAT_BC1_TYPELESS: case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC4_TYPELESS: case DXGI_FORMAT_BC4_UNORM: case DXGI_FORMAT_BC4_SNORM:
        out={4,4,8}; return true;
    case DXGI_FORMAT_BC2_TYPELESS: case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_TYPELESS: case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC5_TYPELESS: case DXGI_FORMAT_BC5_UNORM: case DXGI_FORMAT_BC5_SNORM:
    case DXGI_FORMAT_BC6H_TYPELESS: case DXGI_FORMAT_BC6H_UF16: case DXGI_FORMAT_BC6H_SF16:
    case DXGI_FORMAT_BC7_TYPELESS: case DXGI_FORMAT_BC7_UNORM: case DXGI_FORMAT_BC7_UNORM_SRGB:
        out={4,4,16}; return true;
    default: return false;
    }
}
}
void clear_planar_maps(DdiResource &resource) noexcept {
    delete resource.planar_maps;
    resource.planar_maps=nullptr;
}
namespace {
void set_layout_from_desc(DdiResource &s,const ResourceDescription &d) noexcept {
    s.texture_layout=d.texture_layout;
    s.bind_flags=0; s.misc_flags=0; s.has_buffer_flags=false;
    switch (d.dimension) {
    case D3D10DDIRESOURCE_BUFFER: case D3D11DDIRESOURCE_BUFFEREX:
        s.format=DXGI_FORMAT_UNKNOWN; s.width=d.buffer.ByteWidth; s.height=1; s.depth=1;
        s.mip_levels=1; s.array_size=1; s.usage=d.buffer.Usage; s.cpu_access=d.buffer.CPUAccessFlags;
        s.bind_flags=d.buffer.BindFlags; s.misc_flags=d.buffer.MiscFlags;
        s.has_buffer_flags=(d.buffer.MiscFlags & D3D11_RESOURCE_MISC_TILE_POOL)==0; break;
    case D3D10DDIRESOURCE_TEXTURE1D:
        s.format=d.texture1d.Format; s.width=d.texture1d.Width; s.height=1; s.depth=1;
        s.mip_levels=d.texture1d.MipLevels; s.array_size=d.texture1d.ArraySize;
        s.usage=d.texture1d.Usage; s.cpu_access=d.texture1d.CPUAccessFlags; break;
    case D3D10DDIRESOURCE_TEXTURE2D: case D3D10DDIRESOURCE_TEXTURECUBE:
        s.format=d.texture2d.Format; s.width=d.texture2d.Width; s.height=d.texture2d.Height; s.depth=1;
        s.mip_levels=d.texture2d.MipLevels; s.array_size=d.texture2d.ArraySize;
        s.usage=d.texture2d.Usage; s.cpu_access=d.texture2d.CPUAccessFlags; break;
    case D3D10DDIRESOURCE_TEXTURE3D:
        s.format=d.texture3d.Format; s.width=d.texture3d.Width; s.height=d.texture3d.Height;
        s.depth=d.texture3d.Depth; s.mip_levels=d.texture3d.MipLevels; s.array_size=1;
        s.usage=d.texture3d.Usage; s.cpu_access=d.texture3d.CPUAccessFlags; break;
    default: break;
    }
}
void set_layout_from_surface(DdiResource &s,const RuntimeSurface &surface) noexcept {
    s.format=surface.desc.Format; s.width=surface.desc.Width; s.height=surface.desc.Height;
    s.depth=1; s.mip_levels=surface.desc.MipLevels ? surface.desc.MipLevels : 1u;
    s.array_size=surface.desc.ArraySize ? surface.desc.ArraySize : 1u;
    s.usage=surface.desc.Usage; s.cpu_access=surface.desc.CPUAccessFlags;
    s.bind_flags=0; s.misc_flags=0; s.has_buffer_flags=false;
    s.texture_layout=surface.desc.TextureLayout;
}
void set_layout_from_shared_record(DdiResource &s,const BC250_SHARED_RESOURCE &record) noexcept {
    if (record.Dimension==BC250_SHARED_RESOURCE_BUFFER) {
        s.format=DXGI_FORMAT_UNKNOWN; s.width=record.Width; s.height=1; s.depth=1;
        s.mip_levels=1; s.array_size=1;
    } else {
        s.format=static_cast<DXGI_FORMAT>(record.Format); s.width=record.Width; s.height=record.Height;
        s.depth=1; s.mip_levels=record.MipLevels ? record.MipLevels : 1u;
        s.array_size=record.ArraySize ? record.ArraySize : 1u;
    }
    s.usage=static_cast<D3D11_USAGE>(record.Usage);
    s.cpu_access=record.CpuAccessFlags;
    s.bind_flags=0; s.misc_flags=0; s.has_buffer_flags=false;
    s.texture_layout=D3D11_TEXTURE_LAYOUT_UNDEFINED;
}
}
bool compute_subresource_layout(const DdiResource &resource,UINT subresource,
    D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT &out) {
    out={};
    if (resource.runtime_surface) {
        const RuntimeSurface &rs=*resource.runtime_surface;
        if (rs.nv12.Surface.Version==BC250_WDDM_NV12_VERSION) {
            if (!rs.nv12.Surface.Pitch || !rs.nv12.ChromaPitch || !rs.nv12.Surface.Height) return false;
            if (subresource==0) {
                out.BaseOffset=rs.nv12.SurfaceOffset;
                out.RowPitch=rs.nv12.Surface.Pitch;
                out.DepthPitch=UINT64(rs.nv12.Surface.Pitch)*rs.nv12.Surface.Height;
                return true;
            }
            if (subresource==1) {
                out.BaseOffset=rs.nv12.ChromaOffset;
                out.RowPitch=rs.nv12.ChromaPitch;
                out.DepthPitch=UINT64(rs.nv12.ChromaPitch)*(rs.nv12.Surface.Height/2u);
                return true;
            }
            return false;
        }
        if (rs.pitch) {
            if (subresource!=0 || !rs.desc.Height) return false;
            out.BaseOffset=0;
            out.RowPitch=rs.pitch;
            out.DepthPitch=UINT64(rs.pitch)*rs.desc.Height;
            return true;
        }
    }
    const bool isBuffer=resource.dimension==D3D10DDIRESOURCE_BUFFER || resource.dimension==D3D11DDIRESOURCE_BUFFEREX;
    if (isBuffer) {
        if (subresource!=0 || !resource.width) return false;
        out.BaseOffset=0;
        out.RowPitch=resource.width;
        out.DepthPitch=resource.width;
        return true;
    }
    if (!resource.width || !resource.mip_levels || !resource.array_size) return false;
    const UINT planes=format_plane_count(resource.format);
    const UINT64 planeStride=UINT64(resource.mip_levels)*resource.array_size;
    if (!planeStride || UINT64(subresource)>=planeStride*planes) return false;
    const UINT plane=UINT(subresource/planeStride);
    const UINT baseSub=UINT(subresource%planeStride);
    const UINT mip=baseSub%resource.mip_levels;
    if (mip>=32u) return false;
    const UINT mipW=std::max(1u,resource.width>>mip);
    const UINT mipH=resource.dimension==D3D10DDIRESOURCE_TEXTURE1D ? 1u : std::max(1u,resource.height>>mip);
    const UINT mipD=resource.dimension==D3D10DDIRESOURCE_TEXTURE3D ? std::max(1u,resource.depth>>mip) : 1u;
    UINT64 offset=0;
    for (UINT p=0;p<=plane;++p) {
        DxgiLayoutMetrics m{}; UINT subX=1,subY=1;
        if (!dxgi_plane_metrics(resource.format,p,m,subX,subY)) return false;
        const UINT pw=std::max(1u,(mipW+subX-1u)/subX);
        const UINT ph=std::max(1u,(mipH+subY-1u)/subY);
        const UINT64 bx=(UINT64(pw)+m.block_w-1u)/m.block_w;
        const UINT64 by=(UINT64(ph)+m.block_h-1u)/m.block_h;
        const UINT64 rowPitch=bx*m.block_bytes;
        const UINT64 depthPitch=rowPitch*by;
        if (p==plane) {
            out.BaseOffset=offset;
            out.RowPitch=rowPitch;
            out.DepthPitch=depthPitch;
            return true;
        }
        offset+=depthPitch*mipD;
    }
    return false;
}
void fill_resource_layout(const DdiResource &resource,UINT subresourceCount,D3DKMT_HANDLE *phAllocation,
    D3DWDDM2_0DDI_TEXTURE_LAYOUT *pTextureLayout,UINT *pMipLevelSwizzleTransition,
    D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT *pSubresourceLayout) {
    if (phAllocation) *phAllocation=0;
    if (pTextureLayout) *pTextureLayout=D3DWDDM2_0DDI_TL_UNDEFINED;
    if (pMipLevelSwizzleTransition) *pMipLevelSwizzleTransition=0;
    if (pSubresourceLayout && subresourceCount)
        std::memset(pSubresourceLayout,0,sizeof(*pSubresourceLayout)*subresourceCount);
    const bool linearRuntime=resource.runtime_surface &&
        (resource.runtime_surface->pitch!=0 ||
         resource.runtime_surface->nv12.Surface.Version==BC250_WDDM_NV12_VERSION);
    if (linearRuntime) {
        if (phAllocation) *phAllocation=resource.present_allocation;
        bool ok=true;
        for (UINT i=0;i<subresourceCount;++i) {
            D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT tmp{};
            if (!compute_subresource_layout(resource,i,tmp)) { ok=false; break; }
            if (pSubresourceLayout) pSubresourceLayout[i]=tmp;
        }
        if (ok) {
            if (pTextureLayout) *pTextureLayout=D3DWDDM2_0DDI_TL_ROW_MAJOR;
        } else if (pSubresourceLayout && subresourceCount) {
            std::memset(pSubresourceLayout,0,sizeof(*pSubresourceLayout)*subresourceCount);
        }
        return;
    }
    const bool isBuffer=resource.dimension==D3D10DDIRESOURCE_BUFFER || resource.dimension==D3D11DDIRESOURCE_BUFFEREX;
    const bool linearMapped=isBuffer || resource.texture_layout==D3D11_TEXTURE_LAYOUT_ROW_MAJOR ||
        resource.usage==D3D11_USAGE_STAGING ||
        (resource.usage==D3D11_USAGE_DEFAULT && resource.cpu_access!=0);
    if (!linearMapped) return;
    bool ok=true;
    for (UINT i=0;i<subresourceCount;++i) {
        D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT tmp{};
        if (!compute_subresource_layout(resource,i,tmp)) { ok=false; break; }
        if (pSubresourceLayout) pSubresourceLayout[i]=tmp;
    }
    if (ok) {
        if (pTextureLayout) *pTextureLayout=D3DWDDM2_0DDI_TL_ROW_MAJOR;
    } else if (pSubresourceLayout && subresourceCount) {
        std::memset(pSubresourceLayout,0,sizeof(*pSubresourceLayout)*subresourceCount);
    }
}
bool host_decoder_buffer(const D3D11DDIARG_CREATERESOURCE &desc) {
#if AMDGPU_WDDM_LAB_FLAVOUR
    const bool buffer=desc.ResourceDimension==D3D10DDIRESOURCE_BUFFER ||
        desc.ResourceDimension==D3D11DDIRESOURCE_BUFFEREX;
    return buffer && (desc.BindFlags & UINT(D3D11_DDI_BIND_DECODER))!=0;
#else
    (void)desc;
    return false;
#endif
}
HRESULT make_host_decoder_bytes(UINT bytes,const D3D11_SUBRESOURCE_DATA *initial,unsigned char **block,UINT *size) {
    *block=nullptr; *size=0;
    if (!bytes) return E_INVALIDARG;
    auto *made=new(std::nothrow) unsigned char[bytes]();
    if (!made) return E_OUTOFMEMORY;
    if (initial && initial->pSysMem) std::memcpy(made,initial->pSysMem,bytes);
    *block=made; *size=bytes; return S_OK;
}
D3D10DDI_MAPPED_SUBRESOURCE host_decoder_map(const DdiResource &resource) {
    D3D10DDI_MAPPED_SUBRESOURCE mapped{};
    mapped.pData=resource.decoder_bytes;
    mapped.RowPitch=resource.decoder_bytes_size;
    mapped.DepthPitch=resource.decoder_bytes_size;
    return mapped;
}
// BD-373 step 3: the LINEAR SURFACE shape (convert_runtime_resource): a single-mip, single-layer, single-sample 2D
// texture of DEFAULT usage without CPU access, in a composed format or NV12. A shared resource of another shape takes
// the ENGINE LAYOUT form. Primaries, present buffers and displayable surfaces always take the LINEAR SURFACE path,
// which refuses what it cannot make: DWM and the display path read them.
bool engine_layout_resource(const D3D11DDIARG_CREATERESOURCE &s) {
    if (s.pPrimaryDesc || (s.BindFlags&D3D10_DDI_BIND_PRESENT) ||
        (s.MiscFlags&D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE) ||
        (s.MiscFlags&D3DWDDM1_3DDI_RESOURCE_MISC_CROSS_ADAPTER) ||
        !(s.MiscFlags&D3D10_DDI_RESOURCE_MISC_SHARED))
        return false;
    const bool linear=s.ResourceDimension==D3D10DDIRESOURCE_TEXTURE2D && s.MipLevels==1 && s.ArraySize==1 &&
        s.SampleDesc.Count==1 && !s.SampleDesc.Quality && s.Usage==D3D10_DDI_USAGE_DEFAULT && !s.MapFlags &&
        (s.Format==DXGI_FORMAT_NV12 || runtime_surface_format(s.Format)!=nullptr);
    return !linear;
}
HRESULT convert_engine_resource(const D3D11DDIARG_CREATERESOURCE &input,EngineResourceDesc &out,
    ResourceDescription &converted,const char **why,bool wddm2_0) {
    const char *ignored=nullptr; if (!why) why=&ignored;
    *why=BC250_SR_WHY_DIMENSION;
    const bool buffer=input.ResourceDimension==D3D10DDIRESOURCE_BUFFER || input.ResourceDimension==D3D11DDIRESOURCE_BUFFEREX;
    // D3D11 shares buffers (the runtime passes them) and Texture2D; 1D, 3D and cube textures are not shareable.
    if (!buffer && input.ResourceDimension!=D3D10DDIRESOURCE_TEXTURE2D) return E_NOTIMPL;
    // The sharing flags are the runtime allocation's, not the engine's. RESTRICT_SHARED_RESOURCE_DRIVER limits the
    // openers to this driver, which is already the only reader of this form. RESTRICTED_CONTENT stays and is refused
    // by convert_resource: this driver has no protected content.
    auto ordinary=input;
    ordinary.MiscFlags&=~UINT(D3D10_DDI_RESOURCE_MISC_SHARED|D3D11_1DDI_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE_DRIVER);
    HRESULT hr=convert_resource(ordinary,converted,wddm2_0);
    if (FAILED(hr)) { *why=BC250_SR_WHY_DESCRIPTION; return hr; }
    EngineResourceDesc d{};
    if (buffer) {
        d.buffer=true; d.buffer_desc=converted.buffer;
    } else {
        const auto &t=converted.texture2d;
        d.texture={t.Width,t.Height,t.MipLevels,t.ArraySize,t.Format,t.SampleDesc,t.Usage,t.BindFlags,t.CPUAccessFlags,
            t.MiscFlags,converted.texture_layout};
    }
    BC250_SHARED_RESOURCE record{};
    *why=engine_resource_desc_why(d,record);
    if (!Bc250SharedResourceWhyOk(*why)) return E_NOTIMPL;
    out=d; return S_OK;
}
bool multisampled_present_buffer(const D3D11DDIARG_CREATERESOURCE &s) {
    if (s.ResourceDimension!=D3D10DDIRESOURCE_TEXTURE2D || !(s.BindFlags&D3D10_DDI_BIND_PRESENT) ||
        s.SampleDesc.Count<2 ||
        (s.MiscFlags&(D3D10_DDI_RESOURCE_MISC_SHARED|D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE))) return false;
    return !s.pPrimaryDesc || (s.pPrimaryDesc->Flags&DXGI_DDI_PRIMARY_OPTIONAL);
}
HRESULT convert_multisampled_present_buffer(const D3D11DDIARG_CREATERESOURCE &input,ResourceDescription &out) {
    if (!multisampled_present_buffer(input)) return E_INVALIDARG;
    const auto *row=runtime_surface_format(input.Format);
    if (!row || row->dxgi==AMDGPU_WDDM_DXGI_A8_UNORM) return E_NOTIMPL;
    // The present flags are the runtime's; the engine gets an ordinary multisampled texture.
    auto ordinary=input; ordinary.pPrimaryDesc=nullptr;
    ordinary.BindFlags&=~UINT(D3D10_DDI_BIND_PRESENT);
    ordinary.MiscFlags&=~UINT(D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT);
    ResourceDescription d;
    HRESULT hr=convert_resource(ordinary,d);
    if (FAILED(hr)) return hr;
    // Every resolve samples the buffer (the engine's Blt draws from a multisampled source). Without the bind the engine
    // adds the usage at the first resolve by moving that one image to new storage, and the next
    // RotateResourceIdentities then refuses buffers whose usage differs.
    d.texture2d.BindFlags|=D3D11_BIND_SHADER_RESOURCE;
    out=std::move(d); return S_OK;
}
bool opt_out_multisampled_scanout(const D3D11DDIARG_CREATERESOURCE &s) {
    if (!s.pPrimaryDesc || s.SampleDesc.Count<2) return false;
    s.pPrimaryDesc->DriverFlags|=DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT;
    return true;
}
bool engine_layout_open(const D3D10DDIARG_OPENRESOURCE &args) {
    UINT magic=0;
    if (!args.pPrivateDriverData || args.PrivateDriverDataSize<sizeof(magic)) return false;
    std::memcpy(&magic,args.pPrivateDriverData,sizeof(magic));
    return magic==BC250_SHARED_RESOURCE_MAGIC;
}
// Which creates hand their E26R record to the contract's writer, and which keep this shell's own write.
// A shared, primary or displayable create is one an opener can reach: the record leaves this process through
// the open-resource DDI, to the other shell or to the compositor, so it must satisfy the contract's rules and
// not only this shell's. Every other create is private, its record never leaves the process, and this shell
// writes it, because D3D11 admits more here than a shared linear surface may carry: a tiled texture2d is the
// case that matters, since this driver reports tiled resources tier 3 (BD-419).
bool record_may_be_opened(const RuntimeSurfaceRequest &request) {
    return request.shared || request.primary || request.displayable;
}
HRESULT convert_runtime_resource(const D3D11DDIARG_CREATERESOURCE &input,HANDLE runtimeHandle,
    RuntimeSurfaceRequest &request,D3D11_TEXTURE2D_DESC1 &desc,const ScanoutSource *scanout) {
    if (!runtimeHandle || input.ResourceDimension!=D3D10DDIRESOURCE_TEXTURE2D ||
        input.MipLevels!=1 || input.ArraySize!=1 || input.SampleDesc.Count!=1 || input.SampleDesc.Quality ||
        input.Usage!=D3D10_DDI_USAGE_DEFAULT || input.MapFlags) return E_NOTIMPL;
    const bool crossAdapter=(input.MiscFlags&D3DWDDM1_3DDI_RESOURCE_MISC_CROSS_ADAPTER)!=0;
    if (crossAdapter && (input.pPrimaryDesc || !(input.MiscFlags&D3D10_DDI_RESOURCE_MISC_SHARED)))
        return DXGI_DDI_ERR_UNSUPPORTED;
    auto ordinary=input; ordinary.pPrimaryDesc=nullptr;
    ordinary.BindFlags&=~UINT(D3D10_DDI_BIND_PRESENT);
    // DISPLAYABLE is runtime allocation intent, not a COM texture misc flag.
    // LB7A runtime surfaces already use linear, 256-byte-pitch scanout storage.
    // A window buffer with no primary descriptor is not a VidPn primary.
    // RESTRICT_SHARED_RESOURCE_DRIVER limits openers to this driver, which is already the
    // only reader of LB7A/E26R records (matching convert_engine_resource in BD-373).
    // BD-453: CROSS_ADAPTER is WDDM 1.3 shared aperture allocation intent, stripped before convert_resource.
    // Protected-content flags stay untouched and are refused by convert_resource.
    ordinary.MiscFlags&=~UINT(D3D10_DDI_RESOURCE_MISC_SHARED|D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT|
        D3D11_1DDI_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE_DRIVER|
        D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE|
        (crossAdapter ? UINT(D3DWDDM1_3DDI_RESOURCE_MISC_CROSS_ADAPTER) : 0u));
    ResourceDescription converted;
    HRESULT hr=convert_resource(ordinary,converted);
    if (FAILED(hr)) return hr;
    const auto &d=converted.texture2d;
    if (d.Width>16384 || d.Height>16384) return E_INVALIDARG;
    if (crossAdapter) {
        CrossAdapterSurfaceFormat ca{};
        if (!runtime_cross_adapter_format(d.Format,ca)) return E_NOTIMPL;
        RuntimeSurfaceRequest r{};
        r.runtime_resource=runtimeHandle;
        r.shared=true;
        r.cross_adapter=true;
        const UINT pitch=runtime_cross_adapter_pitch(d.Width,ca.bytes_per_pixel);
        const UINT64 bytes=(UINT64(pitch)*((d.Height+3u)&~3u)+4095ull)&~UINT64(4095);
        r.surface={BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,1ul,d.Width,d.Height,pitch,ca.d3dddi,bytes};
        D3D11_TEXTURE2D_DESC1 result{d.Width,d.Height,d.MipLevels,d.ArraySize,d.Format,d.SampleDesc,
            d.Usage,d.BindFlags,d.CPUAccessFlags,d.MiscFlags,D3D11_TEXTURE_LAYOUT_UNDEFINED};
        if (Bc250SharedSurfaceResourceEncode(UINT(result.Format),result.Width,result.Height,result.BindFlags,
            result.MiscFlags,1ul,BC250_SURFACE_RESOURCE_CROSS_ADAPTER,&r.texture)!=BC250_SHARED_SURFACE_OK)
            return E_INVALIDARG;
        request=r; desc=result; return S_OK;
    }
    // The storage formats the kernel driver and the compositor's UMD admit by the same table: BGRA8
    // and RGBA8 with their sRGB views, RGB10A2, RGBA16F, and A8 for the atlases DirectComposition
    // shares (M14.1: Task Manager's 32x32 A8 render target). A primary is the buffer of a flip-model
    // or fullscreen swap chain; A8 is never one. Every primary keeps the descriptor's VidPn source:
    // dxgkrnl refused an RGB10A2 primary allocation with D3DDDI_ID_UNINITIALIZED (343: AllocateCb
    // E_INVALIDARG, the kernel driver saw no request). Admission as a primary is not permission to
    // scan out: the kernel driver's SetVidPnSourceAddress still takes only the SCANOUT_PRIMARY rows
    // (BGRA8, and RGBA8 and RGB10A2 from 0.7.216.20 when its trailer carries PLANE_FORMATS), and direct
    // scan-out of RGBA16F stays unsupported. The Ascent's UE 4.26
    // borderless swap chain is RGB10A2 with a primary descriptor; refusing it removed the device at
    // startup (339-342).
    const auto *row=runtime_surface_format(d.Format);
    const bool planar=d.Format==DXGI_FORMAT_NV12;
    if ((!row && !planar) || (input.pPrimaryDesc && row && row->dxgi==AMDGPU_WDDM_DXGI_A8_UNORM)) return E_NOTIMPL;
    if (planar && ((!d.Width || !d.Height) || ((d.Width|d.Height)&1u) || d.Width>16383u || d.Height>16383u)) return E_INVALIDARG;
    RuntimeSurfaceRequest r{};
    r.runtime_resource=runtimeHandle; r.primary=input.pPrimaryDesc!=nullptr;
    r.displayable=(input.MiscFlags&D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE)!=0;
    r.shared=(input.MiscFlags&D3D10_DDI_RESOURCE_MISC_SHARED)!=0;
    if (input.pPrimaryDesc) r.vidpn_source=input.pPrimaryDesc->VidPnSourceId;
    const UINT pitch=planar ? 0u : runtime_surface_pitch(d.Width,row->bytes_per_pixel);
    const UINT64 bytes=(UINT64(pitch)*((d.Height+3)&~3u)+4095)&~UINT64(4095);
    r.surface={BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,planar ? BC250_WDDM_NV12_VERSION : 1ul,d.Width,d.Height,pitch,
        planar ? BC250_NV12_D3DDDI_FORMAT : row->d3dddi,bytes};
    // NV12 is a pending description, not an allocation. begin_surface queries
    // both planes of its retained image before filling the exact LB7A v2 record.
    D3D11_TEXTURE2D_DESC1 result{d.Width,d.Height,d.MipLevels,d.ArraySize,d.Format,d.SampleDesc,
        d.Usage,d.BindFlags,d.CPUAccessFlags,d.MiscFlags,D3D11_TEXTURE_LAYOUT_UNDEFINED};
    // The access word is complete before the record is written. The contract's writer checks the record as a
    // whole, the kernel driver's own parser included, and a bit added to Access after that write would never
    // be checked by anything.
    UINT access=r.primary ? 1u : 0u;
    // M15.14 increment 3: a swap-chain buffer asks for scan-out when every clause of scanout-primary.h holds.
    // The LB7A description does not change: its pitch is already the scan-out pitch for a 4-byte row
    // (runtime_surface_pitch rounds a row up to 256 bytes, as bc250_scanout_primary_pitch does), and the
    // rule checks that equality instead of assuming it. Only the record's SCANOUT bit is added, which moves
    // the allocation to the local segment; every other answer keeps the composed primary.
    // C71: the mode the descriptor names, which the runtime sets after this create (scanout-primary.h).
    if (!planar && (r.primary || r.displayable)) {
        const UINT mode_width=input.pPrimaryDesc ? input.pPrimaryDesc->ModeDesc.Width : 0;
        const UINT mode_height=input.pPrimaryDesc ? input.pPrimaryDesc->ModeDesc.Height : 0;
        // BD-223 step R3: a displayable buffer with no descriptor is decided too, while the trailer opens it; an
        // admitted one gets SCANOUT | DISPLAYABLE and keeps Access without PRIMARY.
        // On rotated display paths where KMD clears DIRECT_FLIP (BD-247), dwm.exe's own primary still needs
        // local-VRAM scan-out placement so KMD MPO3 flips do not fail with BC250_SCANOUT_SEGMENT.
        const bool compositor=amdgpu_wddm::app_settings::is_compositor_process();
        const ScanoutPrimaryDecision decision=scanout_primary_decide(scanout,r.primary,r.vidpn_source,
            UINT(d.Format),d.Width,d.Height,pitch,mode_width,mode_height,r.displayable,compositor);
        if (decision.admitted) { r.scanout=true; access|=UINT(scanout_primary_record_access(decision)); }
        scanout_primary_note(decision,scanout,r.displayable,r.vidpn_source,UINT(d.Format),d.Width,d.Height,pitch,
                             mode_width,mode_height);
    }
    if (record_may_be_opened(r)) {
        if (Bc250SharedSurfaceResourceEncode(UINT(result.Format),result.Width,result.Height,result.BindFlags,
            result.MiscFlags,r.shared ? 1ul : 0ul,access,&r.texture)!=BC250_SHARED_SURFACE_OK) return E_INVALIDARG;
    } else {
        // The same fields the contract fixes, from a description that already holds one subresource, one
        // sample, the default usage and no CPU access (the create refuses anything else above).
        r.texture={BC250_SURFACE_RESOURCE_MAGIC,BC250_SURFACE_RESOURCE_TEXTURE_VERSION,UINT(r.shared),access,
            result.Width,result.Height,result.MipLevels,result.ArraySize,UINT(result.Format),result.SampleDesc.Count,
            result.SampleDesc.Quality,UINT(result.Usage),result.BindFlags,result.CPUAccessFlags,result.MiscFlags,UINT(result.TextureLayout)};
    }
    request=r; desc=result; return S_OK;
}
// The shared-surface wire format has one reader (driver/contract/bc250_shared_surface.h); this is the
// D3D11 half of it, which maps the neutral record to a D3D11_TEXTURE2D_DESC1 and nothing more.
// BD-075: the D3D12 shell maps the same neutral record to a D3D12_RESOURCE_DESC1, so a surface either
// shell creates is one either shell opens, and the admission rules exist once.
// The admission policy here is this shell's own and is wider than the D3D12 one on purpose: a D3D11
// opener is handed the compositor's own buffers, which are primaries (E26R Access PRIMARY) and may ask
// for a cached CPU mapping (CPU_READ), and refusing those would close the desktop route. Which access
// bits are coherent at all is still the kernel driver's parser's answer, inside the decode.
static_assert(BC250_SHARED_LAYOUT_UNDEFINED==D3D11_TEXTURE_LAYOUT_UNDEFINED);
// BD-253: a shared surface with no resource record. Its creator gave no E26R blob to the runtime, so the only
// description is the LB7A blob that the kernel driver keeps for the allocation: a standard GDI surface that the
// kernel driver described (GetStandardAllocationDriverData, 48 bytes: LB7A and the GDI1 trailer), or the
// compositor's hosted driver's own surface (32 bytes, LB7A only; driver/umd/router/front-resource.h says the
// desktop's live surfaces are such blobs). Qt's backing store opens one right after it makes its swap chain, and
// a refusal of that open removed every device of Galaxy and of its Notifications Renderer. The description
// that follows from the blob: the storage format of the LB7A format's COMPOSED row, one mip, one array slice,
// no multisampling, DEFAULT usage, shader resource and render target binding, no misc flags. Only a GDI texture
// (D3DKMDT_GDISURFACE_TEXTURE, 1) is a GPU texture; the staging and lookup-table types are refused. The
// geometry rule is the one of every other opened surface (Bc250SharedSurfaceGeometry).
static HRESULT decode_bare_allocation(const D3DDDI_OPENALLOCATIONINFO2 &a,BC250_WDDM_ALLOCATION_PRIVATE &metadata,
    D3D11_TEXTURE2D_DESC1 &desc,bool *crossAdapter,bool allowCrossAdapter=true) {
    constexpr unsigned long gdi_texture=1; // D3DKMDT_GDISURFACE_TEXTURE (d3dkmdt.h)
    BC250_GDI_PRIVATE blob{};
    bool xa=false;
    if (!a.pPrivateDriverData) return E_INVALIDARG;
    if (a.PrivateDriverDataSize==sizeof(BC250_GDI_PRIVATE)) {
        std::memcpy(&blob,a.pPrivateDriverData,sizeof(blob));
        if (blob.Magic!=BC250_GDI_PRIVATE_MAGIC || blob.Flags || blob.Reserved) return E_INVALIDARG;
        if (WddmGdiCrossAdapterType(blob.Type)) {
            if (!allowCrossAdapter) return E_INVALIDARG;
            xa=true;
        } else if (blob.Type!=gdi_texture) return E_INVALIDARG;
    } else if (a.PrivateDriverDataSize==sizeof(BC250_WDDM_ALLOCATION_PRIVATE)) {
        std::memcpy(&blob.Surface,a.pPrivateDriverData,sizeof(blob.Surface));
    } else return E_INVALIDARG;
    const auto &s=blob.Surface;
    if (s.Magic!=BC250_WDDM_ALLOCATION_PRIVATE_MAGIC || s.Version!=1) return E_INVALIDARG;
    if (xa) {
        if (!s.Format) return E_INVALIDARG; // ExistingHeap buffer (Format 0), not a 2D texture
        CrossAdapterSurfaceFormat ca{};
        if (!runtime_cross_adapter_format_by_d3dddi(unsigned(s.Format),ca)) return E_NOTIMPL;
        if (!s.Width || !s.Height || s.Width>BC250_SHARED_MAX_EDGE || s.Height>BC250_SHARED_MAX_EDGE ||
            !Bc250SharedSurfaceGeometry(&s,ca.bytes_per_pixel)) return E_INVALIDARG;
        metadata=s;
        desc=D3D11_TEXTURE2D_DESC1{UINT(s.Width),UINT(s.Height),1,1,DXGI_FORMAT(ca.dxgi),{1,0},D3D11_USAGE_DEFAULT,
            0,0,0,D3D11_TEXTURE_LAYOUT_UNDEFINED};
        if (crossAdapter) *crossAdapter=true;
        return S_OK;
    }
    const auto *row=amdgpu_wddm_surface_admit(amdgpu_wddm_surface_format_by_d3dddi(unsigned(s.Format)),
        AMDGPU_WDDM_SURFACE_COMPOSED);
    DXGI_FORMAT dxgi=row && row->dxgi ? DXGI_FORMAT(row->dxgi) : DXGI_FORMAT_UNKNOWN;
    UINT bpp=row ? row->bytes_per_pixel : 0u;
    if (dxgi==DXGI_FORMAT_UNKNOWN && unsigned(s.Format)==AMDGPU_WDDM_D3DDDI_X8R8G8B8) {
        dxgi=DXGI_FORMAT_B8G8R8X8_UNORM;
        bpp=4u;
    }
    if (dxgi==DXGI_FORMAT_UNKNOWN) return E_NOTIMPL;
    if (!s.Width || !s.Height || s.Width>BC250_SHARED_MAX_EDGE || s.Height>BC250_SHARED_MAX_EDGE ||
        !Bc250SharedSurfaceGeometry(&s,bpp)) return E_INVALIDARG;
    metadata=s;
    desc=D3D11_TEXTURE2D_DESC1{UINT(s.Width),UINT(s.Height),1,1,dxgi,{1,0},D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET,0,0,D3D11_TEXTURE_LAYOUT_UNDEFINED};
    return S_OK;
}
// Legacy E26R v1 (12 bytes) or v2 (16 bytes) resource-group header written by the CPU-UMD path
// (PickerHost, SearchHost, winlogon, RenderOnCpu=1) without serialized texture fields. Validates the
// policy header and normalizes Magic/Version/Shared/Access so the caller can derive texture fields from
// the accompanying LB7A v1 allocation blob while keeping v1/v2 distinct from v3 for DirectFlip checks.
static bool decode_legacy_e26r(const void *data,UINT bytes,BC250_SURFACE_RESOURCE_PRIVATE &recordOut) {
    recordOut={};
    if (!data || (bytes!=3*sizeof(unsigned long) && bytes!=4*sizeof(unsigned long))) return false;
    unsigned long words[4]{};
    std::memcpy(words,data,bytes);
    if (words[0]!=BC250_SURFACE_RESOURCE_MAGIC) return false;
    if (!((words[1]==1ul && bytes==3*sizeof(unsigned long)) ||
          (words[1]==2ul && bytes==4*sizeof(unsigned long))))
        return false;
    if (bytes==4*sizeof(unsigned long) && (words[3]&BC250_SURFACE_RESOURCE_CROSS_ADAPTER)) return false;
    int shared=0,cached=0;
    if (!Bc250SurfaceResourcePolicy(words,bytes,&shared,&cached)) return false;
    recordOut.Magic=words[0];
    recordOut.Version=words[1];
    recordOut.Shared=words[2];
    recordOut.Access=bytes==4*sizeof(unsigned long) ? words[3] : 0ul;
    return true;
}
HRESULT decode_open_resource(const D3D10DDIARG_OPENRESOURCE &input,BC250_WDDM_ALLOCATION_PRIVATE &metadata,
    D3D11_TEXTURE2D_DESC1 &desc,BC250_WDDM_NV12_PRIVATE *nv12,bool *crossAdapter,
    BC250_SURFACE_RESOURCE_PRIVATE *resourceRecord,bool *bareOpen) {
    if (nv12) *nv12={};
    if (crossAdapter) *crossAdapter=false;
    if (resourceRecord) *resourceRecord={};
    if (bareOpen) *bareOpen=false;
    if (input.NumAllocations!=1 || !input.pOpenAllocationInfo2) return E_NOTIMPL;
    const auto &a=input.pOpenAllocationInfo2[0];
    if (!a.hAllocation) return E_INVALIDARG;
    if (a.PrivateDriverDataSize==sizeof(BC250_WDDM_NV12_PRIVATE)) {
        BC250_WDDM_NV12_PRIVATE n{}; BC250_SURFACE_RESOURCE_PRIVATE r{};
        if (!nv12 || !a.pPrivateDriverData || !input.pPrivateDriverData || input.PrivateDriverDataSize!=sizeof(r))
            return E_INVALIDARG;
        std::memcpy(&n,a.pPrivateDriverData,sizeof(n)); std::memcpy(&r,input.pPrivateDriverData,sizeof(r));
        int shared=0,cached=0;
        if (!Bc250Nv12PrivateValid(&n,sizeof(n)) || r.Magic!=BC250_SURFACE_RESOURCE_MAGIC ||
            r.Version!=BC250_SURFACE_RESOURCE_TEXTURE_VERSION || !Bc250SurfaceResourcePolicy(&r,sizeof(r),&shared,&cached) ||
            r.Width!=n.Surface.Width || r.Height!=n.Surface.Height || r.Format!=DXGI_FORMAT_NV12 ||
            r.MipLevels!=1 || r.ArraySize!=1 || r.SampleCount!=1 || r.SampleQuality || r.Usage!=D3D11_USAGE_DEFAULT ||
            r.CpuAccessFlags || r.TextureLayout!=D3D11_TEXTURE_LAYOUT_UNDEFINED ||
            (r.BindFlags&~BC250_SHARED_BIND_MASK) || (r.MiscFlags&~BC250_SHARED_MISC_MASK) ||
            (r.Access&(BC250_SURFACE_RESOURCE_CPU_READ|BC250_SURFACE_RESOURCE_SCANOUT))) return E_INVALIDARG;
        metadata=n.Surface; *nv12=n;
        desc={r.Width,r.Height,1,1,DXGI_FORMAT_NV12,{1,0},D3D11_USAGE_DEFAULT,r.BindFlags,0,r.MiscFlags,D3D11_TEXTURE_LAYOUT_UNDEFINED};
        if (resourceRecord) *resourceRecord=r;
        return S_OK;
    }
    if (!input.PrivateDriverDataSize) {
        const HRESULT hr=decode_bare_allocation(a,metadata,desc,crossAdapter);
        if (SUCCEEDED(hr) && bareOpen) *bareOpen=true;
        return hr;
    }
    BC250_SURFACE_RESOURCE_PRIVATE legacyRecord{};
    if (decode_legacy_e26r(input.pPrivateDriverData,input.PrivateDriverDataSize,legacyRecord)) {
        const HRESULT hr=decode_bare_allocation(a,metadata,desc,crossAdapter,false);
        if (SUCCEEDED(hr)) {
            if (resourceRecord) *resourceRecord=legacyRecord;
            if (bareOpen) *bareOpen=true;
        }
        return hr;
    }
    if (input.PrivateDriverDataSize==sizeof(BC250_SURFACE_RESOURCE_PRIVATE) &&
        a.PrivateDriverDataSize==sizeof(BC250_WDDM_ALLOCATION_PRIVATE) &&
        input.pPrivateDriverData && a.pPrivateDriverData) {
        BC250_SURFACE_RESOURCE_PRIVATE r{}; BC250_WDDM_ALLOCATION_PRIVATE s{};
        std::memcpy(&r,input.pPrivateDriverData,sizeof(r)); std::memcpy(&s,a.pPrivateDriverData,sizeof(s));
        if (r.Magic==BC250_SURFACE_RESOURCE_MAGIC && r.Version==BC250_SURFACE_RESOURCE_TEXTURE_VERSION &&
            r.Access==BC250_SURFACE_RESOURCE_CROSS_ADAPTER) {
            int shared=0,cached=0;
            CrossAdapterSurfaceFormat ca{};
            if (!Bc250SurfaceResourcePolicy(&r,sizeof(r),&shared,&cached) || !shared ||
                s.Magic!=BC250_WDDM_ALLOCATION_PRIVATE_MAGIC || s.Version!=1 ||
                r.Width!=s.Width || r.Height!=s.Height || !r.Width || !r.Height ||
                r.Width>BC250_SHARED_MAX_EDGE || r.Height>BC250_SHARED_MAX_EDGE ||
                r.MipLevels!=1 || r.ArraySize!=1 || r.SampleCount!=1 || r.SampleQuality ||
                r.Usage!=D3D11_USAGE_DEFAULT || r.CpuAccessFlags || r.TextureLayout!=D3D11_TEXTURE_LAYOUT_UNDEFINED ||
                (r.BindFlags&~BC250_SHARED_BIND_MASK) || (r.MiscFlags&~BC250_SHARED_MISC_MASK))
                return E_INVALIDARG;
            if (!runtime_cross_adapter_format(unsigned(s.Format),DXGI_FORMAT(r.Format),ca)) return E_NOTIMPL;
            if (!Bc250SharedSurfaceGeometry(&s,ca.bytes_per_pixel)) return E_INVALIDARG;
            metadata=s;
            desc=D3D11_TEXTURE2D_DESC1{r.Width,r.Height,1,1,DXGI_FORMAT(r.Format),{1,0},D3D11_USAGE_DEFAULT,
                r.BindFlags,0,r.MiscFlags,D3D11_TEXTURE_LAYOUT_UNDEFINED};
            if (crossAdapter) *crossAdapter=true;
            if (resourceRecord) *resourceRecord=r;
            return S_OK;
        }
    }
    BC250_SHARED_SURFACE_ADMIT admit{};
    admit.RequireShared=0;
    admit.AccessMask=BC250_SURFACE_RESOURCE_ACCESS_MASK;
    BC250_SHARED_SURFACE surface{};
    switch (Bc250SharedSurfaceDecodeAdmitted(input.pPrivateDriverData,input.PrivateDriverDataSize,
                                             a.pPrivateDriverData,a.PrivateDriverDataSize,&admit,&surface)) {
    case BC250_SHARED_SURFACE_OK: break;
    case BC250_SHARED_SURFACE_FORMAT: return E_NOTIMPL;
    default: return E_INVALIDARG;
    }
    BC250_WDDM_ALLOCATION_PRIVATE m{BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,1,surface.Width,surface.Height,
        surface.Pitch,surface.D3dDdiFormat,surface.Size};
    D3D11_TEXTURE2D_DESC1 d{surface.Width,surface.Height,1,1,DXGI_FORMAT(surface.DxgiFormat),{1,0},
        D3D11_USAGE_DEFAULT,surface.BindFlags,0,surface.MiscFlags,D3D11_TEXTURE_LAYOUT_UNDEFINED};
    metadata=m; desc=d;
    if (resourceRecord) std::memcpy(resourceRecord,input.pPrivateDriverData,sizeof(*resourceRecord));
    return S_OK;
}
// BD-058: map non-kernel/non-OOM OpenResource refusals to D3DDDIERR_APPLICATIONERROR instead of
// E_OUTOFMEMORY. In dwm.exe, dwmcore.dll fail-fasts with 0xC00001AD on E_OUTOFMEMORY from OpenResource,
// whereas D3DDDIERR_APPLICATIONERROR fails the single open cleanly. Real E_OUTOFMEMORY and
// D3DDDIERR_DEVICEREMOVED stay unchanged.
HRESULT unopenable_resource(HRESULT hr) {
    return ddi_open_resource_status(hr);
}
// Every CreateResource that this shell does not complete reports through this one rule (ddi_create_resource_status):
// DXGI_DDI_ERR_UNSUPPORTED for a primary, which the runtime then makes in another way (the Ascent's RGB10A2 primary,
// 339-342), and E_OUTOFMEMORY for every other resource. Neither status ends the device. The failed step does not
// matter: descriptor conversion, the engine create and the runtime surface all report through this rule.
HRESULT create_refusal(const D3D11DDIARG_CREATERESOURCE &desc,HRESULT hr) {
    return ddi_create_resource_status(hr,desc.pPrimaryDesc && (desc.BindFlags&D3D10_DDI_BIND_PRESENT));
}
int format_create_refused_note(char *out,size_t outSize,const char *step,HRESULT hr,HRESULT reported,bool wddm2_0,
    const D3D11DDIARG_CREATERESOURCE &desc,const ResourceDescription *converted,unsigned long tid) noexcept {
    if (!out || !outSize) return 0;
    UINT dimension=unsigned(desc.ResourceDimension);
    UINT format=unsigned(desc.Format);
    const auto *m=desc.pMipInfoList;
    UINT width=m ? m->TexelWidth : 0u;
    UINT height=m ? m->TexelHeight : 0u;
    UINT depth=m ? m->TexelDepth : 0u;
    UINT mips=desc.MipLevels;
    UINT array=desc.ArraySize;
    UINT sampleCount=desc.SampleDesc.Count;
    UINT sampleQuality=desc.SampleDesc.Quality;
    UINT usage=unsigned(desc.Usage);
    UINT bind=desc.BindFlags;
    UINT cpu=desc.MapFlags;
    UINT misc=desc.MiscFlags;
    // D3D11.1 callers allocate a shorter D3D11DDIARG_CREATERESOURCE without TextureLayout;
    // only read desc.TextureLayout when wddm2_0 is true.
    UINT layout=wddm2_0 ? unsigned(desc.TextureLayout) : 0u;
    if (converted) {
        dimension=unsigned(converted->dimension);
        layout=unsigned(converted->texture_layout);
        switch (converted->dimension) {
        case D3D10DDIRESOURCE_BUFFER:
        case D3D11DDIRESOURCE_BUFFEREX:
            format=unsigned(DXGI_FORMAT_UNKNOWN);
            width=converted->buffer.ByteWidth;
            height=1u;
            depth=1u;
            mips=1u;
            array=1u;
            sampleCount=1u;
            sampleQuality=0u;
            usage=unsigned(converted->buffer.Usage);
            bind=converted->buffer.BindFlags;
            cpu=converted->buffer.CPUAccessFlags;
            misc=converted->buffer.MiscFlags;
            break;
        case D3D10DDIRESOURCE_TEXTURE1D:
            format=unsigned(converted->texture1d.Format);
            width=converted->texture1d.Width;
            height=1u;
            depth=1u;
            mips=converted->texture1d.MipLevels;
            array=converted->texture1d.ArraySize;
            sampleCount=1u;
            sampleQuality=0u;
            usage=unsigned(converted->texture1d.Usage);
            bind=converted->texture1d.BindFlags;
            cpu=converted->texture1d.CPUAccessFlags;
            misc=converted->texture1d.MiscFlags;
            break;
        case D3D10DDIRESOURCE_TEXTURE2D:
        case D3D10DDIRESOURCE_TEXTURECUBE:
            format=unsigned(converted->texture2d.Format);
            width=converted->texture2d.Width;
            height=converted->texture2d.Height;
            depth=1u;
            mips=converted->texture2d.MipLevels;
            array=converted->texture2d.ArraySize;
            sampleCount=converted->texture2d.SampleDesc.Count;
            sampleQuality=converted->texture2d.SampleDesc.Quality;
            usage=unsigned(converted->texture2d.Usage);
            bind=converted->texture2d.BindFlags;
            cpu=converted->texture2d.CPUAccessFlags;
            misc=converted->texture2d.MiscFlags;
            break;
        case D3D10DDIRESOURCE_TEXTURE3D:
            format=unsigned(converted->texture3d.Format);
            width=converted->texture3d.Width;
            height=converted->texture3d.Height;
            depth=converted->texture3d.Depth;
            mips=converted->texture3d.MipLevels;
            array=1u;
            sampleCount=1u;
            sampleQuality=0u;
            usage=unsigned(converted->texture3d.Usage);
            bind=converted->texture3d.BindFlags;
            cpu=converted->texture3d.CPUAccessFlags;
            misc=converted->texture3d.MiscFlags;
            break;
        default:
            break;
        }
    }
    const bool isBuffer=dimension==unsigned(D3D10DDIRESOURCE_BUFFER) || dimension==unsigned(D3D11DDIRESOURCE_BUFFEREX);
    if (isBuffer) {
        return std::snprintf(out,outSize,
            "BC250: CreateResource refused: step=%s hr=%08X reported=%08X wddm2_0=%u dimension=%u format=%u "
            "byteWidth=%u mips=%u array=%u samples=%u/%u usage=%u bind=%08X cpu=%08X misc=%08X layout=%u tid=%lu\n",
            step ? step : "-",unsigned(hr),unsigned(reported),wddm2_0 ? 1u : 0u,dimension,format,width,mips,array,
            sampleCount,sampleQuality,usage,bind,cpu,misc,layout,tid);
    }
    return std::snprintf(out,outSize,
        "BC250: CreateResource refused: step=%s hr=%08X reported=%08X wddm2_0=%u dimension=%u format=%u "
        "%ux%ux%u mips=%u array=%u samples=%u/%u usage=%u bind=%08X cpu=%08X misc=%08X layout=%u tid=%lu\n",
        step ? step : "-",unsigned(hr),unsigned(reported),wddm2_0 ? 1u : 0u,dimension,format,width,height,depth,
        mips,array,sampleCount,sampleQuality,usage,bind,cpu,misc,layout,tid);
}
void create_refused_note(std::atomic_uint &budget,const char *step,HRESULT hr,HRESULT reported,bool wddm2_0,
    const D3D11DDIARG_CREATERESOURCE &desc,const ResourceDescription *converted) noexcept {
    if (!budget.load(std::memory_order_relaxed)) return;
    char text[640];
    format_create_refused_note(text,sizeof(text),step,hr,reported,wddm2_0,desc,converted,
        static_cast<unsigned long>(GetCurrentThreadId()));
    device_life_note(budget,"%s",text);
}
std::atomic_uint &create_refused_note_budget() noexcept {
    static std::atomic_uint notes{16};
    return notes;
}
int format_refused_memory_note(char *out,size_t outSize,const char *step,HRESULT hr,HANDLE runtime,
    const MemoryBudgets &budgets,unsigned long tid) noexcept {
    return std::snprintf(out,outSize,"BC250: memory at a refused surface: step=%s failure=%08X runtime=%p "
        "local=%llu/%llu non-local=%llu/%llu query=%08X close=%08X open-handle=%u tid=%lu\n",step ? step : "-",
        unsigned(hr),runtime,(unsigned long long)budgets.local.used,(unsigned long long)budgets.local.budget,
        (unsigned long long)budgets.system.used,(unsigned long long)budgets.system.budget,
        unsigned(budgets.status),unsigned(budgets.close_status),unsigned(budgets.unresolved),tid);
}
void refused_memory_note(std::atomic_uint &budget,UINT64 luid,const MemoryBudgetKmt &(*table)(),const char *step,
    HRESULT hr,HANDLE runtime) noexcept {
    // The slot comes before the kernel entries and before the kernel calls. A budget that two threads read first,
    // and spend after their queries, lets them both pass the last slot: the kernel then does the work of one more
    // line than the process writes. The entries of this system are read from gdi32.dll at the first call, so a
    // refusal of another kind, and a spent budget, must not reach the table either.
    if (hr!=E_OUTOFMEMORY || !table || !take_note_slot(budget)) return;
    const MemoryBudgets now=query_memory_budgets(luid,table());
    char text[320];
    format_refused_memory_note(text,sizeof(text),step,hr,runtime,now,
        static_cast<unsigned long>(GetCurrentThreadId()));
    device_life_text(text);
}
std::atomic_uint &refused_memory_note_budget() noexcept {
    static std::atomic_uint notes{16};
    return notes;
}
namespace {
// BD-168: one line for each OpenResource that this shell refuses, in both flavours, at most 16 for each process. Every
// non-OOM, non-device-lost refusal reaches the runtime as D3DDDIERR_APPLICATIONERROR (unopenable_resource, BD-058),
// so only this line tells the internal reasons apart: the step (decode, adopt, wait), the status of that step, the status that
// the runtime gets, and the allocation the open named with its LB7A description (magic and version, size, pitch,
// D3DDDIFORMAT, bytes) and the GDI1 type when the blob has the trailer.
void open_refused_note(const D3D10DDIARG_OPENRESOURCE &args,HANDLE runtime,const char *step,HRESULT hr) noexcept {
    static std::atomic_uint notes{16};
    const D3DDDI_OPENALLOCATIONINFO2 none{};
    const auto &info=args.NumAllocations && args.pOpenAllocationInfo2 ? args.pOpenAllocationInfo2[0] : none;
    unsigned long w[10]{};
    if (info.pPrivateDriverData)
        std::memcpy(w,info.pPrivateDriverData,std::min<size_t>(info.PrivateDriverDataSize,sizeof(w)));
    device_life_note(notes,"BC250 BD-168: OpenResource refused: step=%s hr=%08X reported=%08X runtime=%p allocations=%u "
        "allocation=%u km-resource=%u private=%u allocation-private=%u lb7a=%08lX/%lu %lux%lu pitch=%lu d3dddi=%lu "
        "bytes=%llu gdi=%08lX/%lu thread=%lu\n",step,unsigned(hr),unsigned(unopenable_resource(hr)),runtime,
        args.NumAllocations,unsigned(info.hAllocation),unsigned(args.hKMResource.handle),args.PrivateDriverDataSize,
        info.PrivateDriverDataSize,w[0],w[1],w[2],w[3],w[4],w[5],(unsigned long long)w[7]<<32|w[6],w[8],w[9],
        (unsigned long)GetCurrentThreadId());
}
// The second line of a surface that this device could not get for lack of memory: the budgets of the process on the
// adapter of this device, at most 16 lines for each process. Create and Open report the same steps.
void note_device_memory(DeviceOwner &owner,const char *step,HRESULT hr) noexcept {
    refused_memory_note(refused_memory_note_budget(),owner.bridge().adapter_luid,&system_memory_budget_kmt,step,hr,
        owner.runtime().hDevice);
}
// BD-168: one line for each runtime surface (a swap-chain buffer, a shared or displayable texture) whose creation
// failed after its descriptor was admitted, in both flavours, at most 16 for each process: the step, the status, the
// surface that was asked for, and the allocation when the kernel had made one.
void surface_failed_note(const char *step,HRESULT hr,const RuntimeSurfaceRequest &request,
    const RuntimeSurface *surface,HANDLE runtime) noexcept {
    static std::atomic_uint notes{16};
    device_life_note(notes,"BC250 BD-168: runtime surface not created: step=%s hr=%08X runtime=%p primary=%u shared=%u "
        "displayable=%u scanout=%u d3dddi=%u %ux%u pitch=%u bytes=%llu allocation=%u thread=%lu\n",step,unsigned(hr),
        runtime,unsigned(request.primary),unsigned(request.shared),unsigned(request.displayable),unsigned(request.scanout),
        unsigned(request.surface.Format),unsigned(request.surface.Width),unsigned(request.surface.Height),
        unsigned(request.surface.Pitch),(unsigned long long)request.surface.Size,
        surface ? unsigned(surface->allocation.allocation) : 0u,(unsigned long)GetCurrentThreadId());
}
// BD-373 step 3: one line for each shared resource of the ENGINE LAYOUT form that this shell refuses to create or to
// open, in both flavours, at most 32 for each process. The status the runtime gets (reported) is the only one the DDI
// page allows for a refusal that keeps the device, so this line is what tells a refused description, a refused record
// and a real allocation failure apart: the step, the reason (a BC250_SR_WHY_* string of
// driver/contract/bc250_shared_resource.h or a reason of runtime-engine-resource.cpp) and the description.
void engine_layout_note(const char *entry,const char *step,const char *why,HRESULT hr,HRESULT reported,UINT dimension,
    UINT format,UINT width,UINT height,UINT mips,UINT array,UINT bind,UINT misc,UINT usage) noexcept {
    static std::atomic_uint notes{32};
    device_life_note(notes,"BC250 BD-373: shared resource %s refused: step=%s why=%s hr=%08X reported=%08X dimension=%u "
        "format=%u %ux%u mips=%u array=%u bind=%08X misc=%08X usage=%u thread=%lu\n",entry,step,why ? why : "-",
        unsigned(hr),unsigned(reported),dimension,format,width,height,mips,array,bind,misc,usage,
        (unsigned long)GetCurrentThreadId());
}
// One line for each non-shared CreateResource that fails descriptor conversion (step=convert) or engine
// creation (step=engine), in both flavours, at most 16 for each process. create_refusal maps non-primary
// refusals such as E_INVALIDARG to E_OUTOFMEMORY, so only this line records the raw status and description.
void resource_create_refused_note(const char *step,HRESULT hr,HRESULT reported,bool wddm2_0,
    const D3D11DDIARG_CREATERESOURCE &desc,const ResourceDescription *converted) noexcept {
    create_refused_note(create_refused_note_budget(),step,hr,reported,wddm2_0,desc,converted);
}
void create_engine_layout(DeviceOwner &owner,const D3D11DDIARG_CREATERESOURCE &desc,HANDLE runtime,DdiResource &s,
    bool wddm2_0) {
    const auto *m=desc.pMipInfoList;
    auto refuse=[&](const char *step,const char *why,HRESULT hr) {
        const HRESULT reported=FAILED(hr) ? create_refusal(desc,hr) : D3DDDIERR_DEVICEREMOVED;
        engine_layout_note("create",step,why,hr,reported,unsigned(desc.ResourceDimension),unsigned(desc.Format),
            m ? m->TexelWidth : 0u,m ? m->TexelHeight : 0u,desc.MipLevels,desc.ArraySize,desc.BindFlags,desc.MiscFlags,
            unsigned(desc.Usage));
        report_ddi_error(owner,reported,DdiErrorClass::unsupported);
    };
    EngineResourceDesc engineDesc{}; ResourceDescription converted; const char *why=nullptr;
    HRESULT hr=convert_engine_resource(desc,engineDesc,converted,&why,wddm2_0);
    if (FAILED(hr)) { refuse("convert",why,hr); return; }
    if (!runtime) { refuse("convert","runtime handle",E_INVALIDARG); return; }
    RuntimeSurface *surface=nullptr;
    const char *step="begin";
    hr=owner.begin_engine_surface(runtime,engineDesc,surface,&why);
    if (SUCCEEDED(hr)) { step="wait"; why=BC250_SR_WHY_OK; hr=owner.wait_surface(*surface); }
    if (hr!=S_OK) {
        if (surface) owner.release_surface_handle(*surface);
        refuse(step,why,hr); return;
    }
    s.runtime_surface=surface; s.object=surface->resource(); s.dimension=desc.ResourceDimension;
    s.runtime_resource=runtime;
    s.identity=next_resource_identity();
    set_layout_from_desc(s,converted);
    // The initial content of a DEFAULT resource, one subresource after another in the runtime's order (mip first).
    for (UINT i=0;i<UINT(converted.initial.size());++i) {
        const auto &initial=converted.initial[i];
        owner.context()->UpdateSubresource(s.object,i,nullptr,initial.pSysMem,initial.SysMemPitch,initial.SysMemSlicePitch);
    }
    if (auto *log=etw::process_allocation_log()) (void)log->map(runtime_surface_mapping(s));
}
void open_engine_layout(DeviceOwner &owner,const D3D10DDIARG_OPENRESOURCE &args,HANDLE runtime,DdiResource &s) {
    BC250_SHARED_RESOURCE record{};
    const char *why=Bc250SharedResourceDecodeWhy(args.pPrivateDriverData,args.PrivateDriverDataSize,&record);
    auto refuse=[&](const char *step,HRESULT hr) {
        const HRESULT reported=FAILED(hr) ? unopenable_resource(hr) : D3DDDIERR_DEVICEREMOVED;
        engine_layout_note("open",step,why,hr,reported,record.Dimension,record.Format,record.Width,record.Height,
            record.MipLevels,record.ArraySize,record.BindFlags,record.MiscFlags,record.Usage);
        report_ddi_error(owner,reported,DdiErrorClass::open_resource);
    };
    if (!Bc250SharedResourceWhyOk(why)) { refuse("decode",E_INVALIDARG); return; }
    if (args.NumAllocations!=1 || !args.pOpenAllocationInfo2 || !args.pOpenAllocationInfo2[0].hAllocation) {
        why="allocations"; refuse("decode",E_INVALIDARG); return;
    }
    const auto &a=args.pOpenAllocationInfo2[0];
    RuntimeSurfaceAllocation allocation{runtime,a.hAllocation,args.hKMResource.handle};
    RuntimeSurface *surface=nullptr;
    const char *step="adopt";
    HRESULT hr=owner.adopt_engine_surface(allocation,record,a.pPrivateDriverData,a.PrivateDriverDataSize,surface,&why);
    if (SUCCEEDED(hr)) { step="wait"; why=BC250_SR_WHY_OK; hr=owner.wait_surface(*surface); }
    if (hr!=S_OK) {
        if (surface) owner.release_surface_handle(*surface);
        refuse(step,hr); return;
    }
    s.runtime_surface=surface; s.object=surface->resource();
    s.dimension=record.Dimension==BC250_SHARED_RESOURCE_BUFFER ? D3D11DDIRESOURCE_BUFFEREX : D3D10DDIRESOURCE_TEXTURE2D;
    s.runtime_resource=runtime;
    s.identity=next_resource_identity();
    set_layout_from_shared_record(s,record);
    if (auto *log=etw::process_allocation_log()) (void)log->map(runtime_surface_mapping(s));
}
// BD-407: a multisampled blt-model buffer is an engine texture. The shell keeps no allocation for it; each Present
// resolves it into a shadow (ddi-present.cpp). An optional primary descriptor gets NO_SCANOUT, so that DXGI does
// not flip the buffer. A refusal reports through create_refusal, as every other CreateResource does.
void create_multisampled_present_buffer(DeviceOwner &owner,const D3D11DDIARG_CREATERESOURCE &desc,HANDLE runtime,DdiResource &s) {
    ResourceDescription d;
    HRESULT hr=convert_multisampled_present_buffer(desc,d);
    ID3D11Texture2D *texture=nullptr;
    if (SUCCEEDED(hr)) hr=owner.device()->CreateTexture2D(&d.texture2d,d.initial.empty() ? nullptr : d.initial.data(),&texture);
    if (FAILED(hr) || !texture) {
        if (texture) texture->Release();
        static std::atomic_uint notes{8};
        const auto *m=desc.pMipInfoList;
        device_life_note(notes,"BC250 BD-407: multisampled present buffer refused: hr=%08X primary=%u format=%u "
            "samples=%u quality=%u %ux%u bind=%08X misc=%08X thread=%lu\n",unsigned(hr),desc.pPrimaryDesc ? 1u : 0u,
            unsigned(desc.Format),desc.SampleDesc.Count,desc.SampleDesc.Quality,m ? m->TexelWidth : 0u,
            m ? m->TexelHeight : 0u,desc.BindFlags,desc.MiscFlags,(unsigned long)GetCurrentThreadId());
        report_ddi_error(owner,FAILED(hr) ? create_refusal(desc,hr) : D3DDDIERR_DEVICEREMOVED,DdiErrorClass::unsupported);
        return;
    }
    (void)opt_out_multisampled_scanout(desc);
    s.object=texture; s.dimension=D3D10DDIRESOURCE_TEXTURE2D; s.runtime_resource=runtime;
    s.blt_model_buffer=true; s.resolve_on_present=true;
    s.identity=next_resource_identity();
    set_layout_from_desc(s,d);
    track_engine_memory(owner,s,true);
}
// DXVK leaves DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM unmapped (VK_FORMAT_UNDEFINED), while FL 11.0+
// mandates TEXTURE2D / CPU_LOCKABLE / DISPLAY / CAST_WITHIN_BIT_LAYOUT copy-only support (no SRV/RTV/UAV/DSV).
// Back its raw 32-bit storage with R10G10B10A2_UNORM so CreateTexture2D, UpdateSubresource, CopyResource,
// Map/Unmap, and cross-adapter shadow/staging bridges preserve all 32 bits losslessly.
DXGI_FORMAT engine_texture_format(DXGI_FORMAT format) {
    return format==DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM ? DXGI_FORMAT_R10G10B10A2_UNORM : format;
}
// BD-453: creates DXVK shadow + staging textures for a non-256B-pitch or non-COMPOSED cross-adapter surface.
HRESULT setup_cross_adapter_bridge(DeviceOwner &owner,RuntimeSurface &surface) {
    if (!surface.cpu_bridge) return S_OK;
    D3D11_TEXTURE2D_DESC shadowDesc{};
    shadowDesc.Width=surface.desc.Width;
    shadowDesc.Height=surface.desc.Height;
    shadowDesc.MipLevels=1;
    shadowDesc.ArraySize=1;
    shadowDesc.Format=engine_texture_format(surface.desc.Format);
    shadowDesc.SampleDesc={1,0};
    shadowDesc.Usage=D3D11_USAGE_DEFAULT;
    shadowDesc.BindFlags=surface.desc.BindFlags;
    shadowDesc.CPUAccessFlags=0;
    shadowDesc.MiscFlags=0;
    HRESULT hr=owner.device()->CreateTexture2D(&shadowDesc,nullptr,&surface.shadow_texture);
    if (FAILED(hr) || !surface.shadow_texture) return FAILED(hr) ? hr : E_OUTOFMEMORY;
    D3D11_TEXTURE2D_DESC stageDesc=shadowDesc;
    stageDesc.Usage=D3D11_USAGE_STAGING;
    stageDesc.BindFlags=0;
    stageDesc.CPUAccessFlags=D3D11_CPU_ACCESS_READ|D3D11_CPU_ACCESS_WRITE;
    hr=owner.device()->CreateTexture2D(&stageDesc,nullptr,&surface.staging_texture);
    if (FAILED(hr) || !surface.staging_texture) {
        surface.shadow_texture->Release(); surface.shadow_texture=nullptr;
        return FAILED(hr) ? hr : E_OUTOFMEMORY;
    }
    return S_OK;
}
SIZE_T APIENTRY size(D3D10DDI_HDEVICE,const D3D11DDIARG_CREATERESOURCE *) { return sizeof(DdiResource); }
void create_resource_common(D3D10DDI_HDEVICE h,const D3D11DDIARG_CREATERESOURCE *desc,
    D3D10DDI_HRESOURCE handle,D3D10DDI_HRTRESOURCE runtimeHandle,bool wddm2_0) {
    auto *s=static_cast<DdiResource *>(handle.pDrvPrivate);
    if (s) *s={};
    enter_context(h,[&](ID3D11DeviceContext4 &) {
        auto &owner=*static_cast<DdiDeviceHandle *>(h.pDrvPrivate)->owner;
        if (!s || !desc || !owner.device()) { report_ddi_error(owner,D3DDDIERR_DEVICEREMOVED,DdiErrorClass::unsupported); return; }
        if (engine_layout_resource(*desc)) {
            create_engine_layout(owner,*desc,reinterpret_cast<HANDLE>(runtimeHandle.handle),*s,wddm2_0); return;
        }
        if (multisampled_present_buffer(*desc)) { create_multisampled_present_buffer(owner,*desc,reinterpret_cast<HANDLE>(runtimeHandle.handle),*s); return; }
        if (desc->pPrimaryDesc || (desc->BindFlags&D3D10_DDI_BIND_PRESENT) ||
            (desc->MiscFlags&(D3D10_DDI_RESOURCE_MISC_SHARED|D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE|
                              D3DWDDM1_3DDI_RESOURCE_MISC_CROSS_ADAPTER))) {
            RuntimeSurfaceRequest request{}; D3D11_TEXTURE2D_DESC1 texture{};
            HRESULT hr=convert_runtime_resource(*desc,reinterpret_cast<HANDLE>(runtimeHandle.handle),request,texture,
                &owner.scanout());
            if (FAILED(hr)) {
                // Record the rejected runtime descriptor, not pointers or memory.
                // Swap-chain admission must be fixed against the actual request.
                static std::atomic_uint reports{0};
                if (reports.fetch_add(1,std::memory_order_relaxed)<8) {
                    char text[512];
                    const auto *m=desc->pMipInfoList;
                    std::snprintf(text,sizeof(text),
                        "M14 runtime resource rejected hr=%08X handle=%u primary=%u dimension=%u format=%u bind=%08X misc=%08X usage=%u map=%08X mips=%u array=%u samples=%u quality=%u width=%u height=%u\n",
                        unsigned(hr),runtimeHandle.handle ? 1u : 0u,desc->pPrimaryDesc ? 1u : 0u,
                        unsigned(desc->ResourceDimension),unsigned(desc->Format),desc->BindFlags,desc->MiscFlags,
                        unsigned(desc->Usage),desc->MapFlags,desc->MipLevels,desc->ArraySize,
                        desc->SampleDesc.Count,desc->SampleDesc.Quality,m ? m->TexelWidth : 0u,m ? m->TexelHeight : 0u);
                    OutputDebugStringA(text);
                    amdgpu_wddm_log::print("%s",text);   // BD-253: also in the game log
                }
                // BD-407: a multisampled front buffer or proxy opts out of scan-out with its DXGI_DDI_ERR_UNSUPPORTED.
                (void)opt_out_multisampled_scanout(*desc);
                report_ddi_error(owner,create_refusal(*desc,hr),DdiErrorClass::unsupported); return;
            }
            RuntimeSurface *surface=nullptr;
            const char *failedStep="begin";
            // Keep the runtime description identical to the shared record. Only the local engine image
            // needs the extra bind flags for decoder output.
            hr=owner.begin_surface(request,engine_texture_desc(texture),surface);
            if (SUCCEEDED(hr)) { failedStep="wait"; hr=owner.wait_surface(*surface); }
            if (hr==S_OK && surface->cpu_bridge) { failedStep="bridge"; hr=setup_cross_adapter_bridge(owner,*surface); }
            if (hr!=S_OK) {
                surface_failed_note(failedStep,hr,request,surface,owner.runtime().hDevice);
                note_device_memory(owner,failedStep,hr);
                if (surface) owner.release_surface_handle(*surface);
                report_ddi_error(owner,FAILED(hr) ? create_refusal(*desc,hr) : D3DDDIERR_DEVICEREMOVED,DdiErrorClass::unsupported); return;
            }
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
            // BD-253, lab flavour: each runtime surface that this device creates, at most 32 lines per process.
            // A shared texture of another device of the process (Qt and Chromium) starts here.
            static std::atomic_uint created{32};
            device_life_note(created,"BC250 BD-253: runtime surface created: runtime=%p primary=%u shared=%u "
                "displayable=%u format=%u %ux%u bind=%08X misc=%08X allocation=%u thread=%lu\n",
                owner.runtime().hDevice,unsigned(request.primary),unsigned(request.shared),unsigned(request.displayable),
                unsigned(texture.Format),texture.Width,texture.Height,desc->BindFlags,desc->MiscFlags,
                unsigned(surface->allocation.allocation),(unsigned long)GetCurrentThreadId());
#endif
            s->runtime_surface=surface; s->object=surface->resource();
            s->dimension=D3D10DDIRESOURCE_TEXTURE2D; s->runtime_resource=reinterpret_cast<HANDLE>(runtimeHandle.handle);
            s->present_allocation=surface->allocation.allocation; s->present_subresource=0;
            s->blt_model_buffer=(desc->BindFlags&D3D10_DDI_BIND_PRESENT) && !request.primary && !request.shared &&
                !request.displayable;
            s->identity=next_resource_identity();
            set_layout_from_surface(*s,*surface);
            if (desc->pInitialDataUP) {
                const auto &initial=desc->pInitialDataUP[0];
                owner.context()->UpdateSubresource(s->object,0,nullptr,initial.pSysMem,initial.SysMemPitch,initial.SysMemSlicePitch);
                if (surface->cpu_bridge && owner.runtime().KTCallbacks.pfnLock2Cb && owner.runtime().KTCallbacks.pfnUnlock2Cb) {
                    D3DDDICB_LOCK2 lk{}; lk.hAllocation=surface->allocation.allocation;
                    if (SUCCEEDED(owner.runtime().KTCallbacks.pfnLock2Cb(owner.runtime().hDevice,&lk)) && lk.pData) {
                        const UINT rowBytes=surface->desc.Width*surface->bpp;
                        const auto *srcBytes=static_cast<const unsigned char *>(initial.pSysMem);
                        auto *dstBytes=static_cast<unsigned char *>(lk.pData);
                        for (UINT row=0;row<surface->desc.Height;++row)
                            std::memcpy(dstBytes+size_t(row)*surface->pitch,srcBytes+size_t(row)*initial.SysMemPitch,rowBytes);
                        D3DDDICB_UNLOCK2 ulk{}; ulk.hAllocation=surface->allocation.allocation;
                        (void)owner.runtime().KTCallbacks.pfnUnlock2Cb(owner.runtime().hDevice,&ulk);
                    }
                }
            }
            // UMD logging (umd-etw.h): the resource holds its whole allocation. A table without memory for the entry
            // writes no event, and the resource is still complete: the mapping is only missing from the trace.
            if (auto *log=etw::process_allocation_log()) (void)log->map(runtime_surface_mapping(*s));
            return;
        }
        ResourceDescription d;
        HRESULT hr=convert_resource(*desc,d,wddm2_0);
        if (FAILED(hr)) {
            const HRESULT reported=create_refusal(*desc,hr);
            resource_create_refused_note("convert",hr,reported,wddm2_0,*desc,nullptr);
            report_ddi_error(owner,reported,DdiErrorClass::unsupported);
            return;
        }
        // A device-private texture has no shared-surface record, so the engine description is finished here.
        if (d.dimension==D3D10DDIRESOURCE_TEXTURE2D || d.dimension==D3D10DDIRESOURCE_TEXTURECUBE)
            d.texture2d.BindFlags=engine_texture_bind_flags(d.texture2d.BindFlags);
        // BD-223: a decoder buffer is host memory of this shell, not an engine buffer. convert_resource above still
        // validates the whole description, so a bad usage, flag or size is refused the same way as for any buffer.
        if (host_decoder_buffer(*desc)) {
            hr=make_host_decoder_bytes(d.buffer.ByteWidth,d.initial.empty() ? nullptr : d.initial.data(),
                &s->decoder_bytes,&s->decoder_bytes_size);
            if (FAILED(hr)) { report_ddi_error(owner,create_refusal(*desc,hr),DdiErrorClass::unsupported); return; }
            s->dimension=d.dimension;
            s->identity=next_resource_identity();
            return;
        }
        const auto *initial=d.initial.empty() ? nullptr : d.initial.data();
        switch(d.dimension) {
        case D3D10DDIRESOURCE_BUFFER: case D3D11DDIRESOURCE_BUFFEREX: {
            ID3D11Buffer *p=nullptr; hr=owner.device()->CreateBuffer(&d.buffer,initial,&p); s->object=p; break;
        }
        case D3D10DDIRESOURCE_TEXTURE1D: {
            ID3D11Texture1D *p=nullptr; hr=owner.device()->CreateTexture1D(&d.texture1d,initial,&p); s->object=p; break;
        }
        case D3D10DDIRESOURCE_TEXTURE2D: case D3D10DDIRESOURCE_TEXTURECUBE: {
            if (wddm2_0 || d.texture_layout!=D3D11_TEXTURE_LAYOUT_UNDEFINED) {
                D3D11_TEXTURE2D_DESC1 td1{
                    d.texture2d.Width,d.texture2d.Height,d.texture2d.MipLevels,d.texture2d.ArraySize,
                    engine_texture_format(d.texture2d.Format),d.texture2d.SampleDesc,d.texture2d.Usage,
                    d.texture2d.BindFlags,d.texture2d.CPUAccessFlags,d.texture2d.MiscFlags,d.texture_layout};
                ID3D11Texture2D1 *p=nullptr; hr=owner.device()->CreateTexture2D1(&td1,initial,&p); s->object=p;
            } else {
                auto td=d.texture2d;
                td.Format=engine_texture_format(td.Format);
                ID3D11Texture2D *p=nullptr; hr=owner.device()->CreateTexture2D(&td,initial,&p); s->object=p;
            }
            break;
        }
        case D3D10DDIRESOURCE_TEXTURE3D: {
            if (wddm2_0 || d.texture_layout!=D3D11_TEXTURE_LAYOUT_UNDEFINED) {
                D3D11_TEXTURE3D_DESC1 td1{
                    d.texture3d.Width,d.texture3d.Height,d.texture3d.Depth,d.texture3d.MipLevels,
                    d.texture3d.Format,d.texture3d.Usage,d.texture3d.BindFlags,
                    d.texture3d.CPUAccessFlags,d.texture3d.MiscFlags,d.texture_layout};
                ID3D11Texture3D1 *p=nullptr; hr=owner.device()->CreateTexture3D1(&td1,initial,&p); s->object=p;
            } else {
                ID3D11Texture3D *p=nullptr; hr=owner.device()->CreateTexture3D(&d.texture3d,initial,&p); s->object=p;
            }
            break;
        }
        default: hr=E_INVALIDARG;
        }
        if (FAILED(hr)) {
            if (s->object) { s->object->Release(); s->object=nullptr; }
            const HRESULT reported=create_refusal(*desc,hr);
            resource_create_refused_note("engine",hr,reported,wddm2_0,*desc,&d);
            // The engine refuses a format or a flag combination it cannot build with E_INVALIDARG (BD-330).
            report_ddi_error(owner,reported,DdiErrorClass::unsupported);
        } else if (!s->object) report_ddi_error(owner,D3DDDIERR_DEVICEREMOVED,DdiErrorClass::unsupported);
        else {
            s->dimension=d.dimension; s->runtime_resource=reinterpret_cast<HANDLE>(runtimeHandle.handle);
            s->identity=next_resource_identity();
            set_layout_from_desc(*s,d);
            track_engine_memory(owner,*s,true);
        }
    },DdiErrorClass::unsupported);
}
void APIENTRY create(D3D10DDI_HDEVICE h,const D3D11DDIARG_CREATERESOURCE *desc,
    D3D10DDI_HRESOURCE handle,D3D10DDI_HRTRESOURCE runtimeHandle) {
    create_resource_common(h,desc,handle,runtimeHandle,false);
}
void APIENTRY create_wddm2_0(D3D10DDI_HDEVICE h,const D3D11DDIARG_CREATERESOURCE *desc,
    D3D10DDI_HRESOURCE handle,D3D10DDI_HRTRESOURCE runtimeHandle) {
    create_resource_common(h,desc,handle,runtimeHandle,true);
}
SIZE_T APIENTRY opened_size(D3D10DDI_HDEVICE,const D3D10DDIARG_OPENRESOURCE *) { return sizeof(DdiResource); }
void APIENTRY open(D3D10DDI_HDEVICE h,const D3D10DDIARG_OPENRESOURCE *args,
    D3D10DDI_HRESOURCE handle,D3D10DDI_HRTRESOURCE runtimeHandle) {
    auto *s=static_cast<DdiResource *>(handle.pDrvPrivate); if (s) *s={};
    enter_context(h,[&](ID3D11DeviceContext4 &) {
        auto &owner=*static_cast<DdiDeviceHandle *>(h.pDrvPrivate)->owner;
        if (!s || !args || !runtimeHandle.handle) { report_ddi_error(owner,D3DDDIERR_DEVICEREMOVED,DdiErrorClass::open_resource); return; }
        // BD-373 step 3: the record names the form. An S26R record is the ENGINE LAYOUT form; every other record, and
        // none, is the LINEAR SURFACE decode below, unchanged.
        if (engine_layout_open(*args)) {
            open_engine_layout(owner,*args,reinterpret_cast<HANDLE>(runtimeHandle.handle),*s); return;
        }
        BC250_WDDM_ALLOCATION_PRIVATE metadata{}; BC250_WDDM_NV12_PRIVATE nv12{}; D3D11_TEXTURE2D_DESC1 desc{};
        BC250_SURFACE_RESOURCE_PRIVATE resourceRecord{};
        bool crossAdapter=false,bareOpen=false;
        HRESULT hr=decode_open_resource(*args,metadata,desc,&nv12,&crossAdapter,&resourceRecord,&bareOpen);
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
        // BD-253, lab flavour: each OpenResource of this device that succeeds, at most 32 lines per process for opens
        // with a resource record and 16 for opens without one (window redirection surfaces; Chromium's texture pool
        // used all 32 lines in arm 5 before the main window's surfaces were opened): its status,
        // and what the opener asked for (Qt opens Chromium's shared texture here). The allocation blob is named by
        // its size and its first two words (the LB7A magic and version), and by the GDI1 type when it has the
        // trailer. The allocation handle is the one the Present lines name.
        auto opened=[&](const char *step,HRESULT status) {
            static std::atomic_uint recorded{32},bare{16};
            auto &notes=args->PrivateDriverDataSize ? recorded : bare;
            const auto &info=args->pOpenAllocationInfo2 ? args->pOpenAllocationInfo2[0] : D3DDDI_OPENALLOCATIONINFO2{};
            unsigned long words[12]{};
            if (info.pPrivateDriverData)
                std::memcpy(words,info.pPrivateDriverData,std::min<size_t>(info.PrivateDriverDataSize,sizeof(words)));
            device_life_note(notes,"BC250 BD-253: OpenResource %s hr=%08X runtime=%p allocations=%u private=%u "
                "allocation-private=%u %08lX/%lu d3dddi=%lu gdi=%08lX/%lu km-resource=%u format=%u %ux%u bind=%08X "
                "misc=%08X allocation=%u thread=%lu\n",step,unsigned(status),owner.runtime().hDevice,args->NumAllocations,
                args->PrivateDriverDataSize,info.PrivateDriverDataSize,words[0],words[1],words[5],words[8],words[9],
                unsigned(args->hKMResource.handle),unsigned(desc.Format),desc.Width,desc.Height,desc.BindFlags,
                desc.MiscFlags,unsigned(info.hAllocation),(unsigned long)GetCurrentThreadId());
        };
#endif
        // BD-168: a refused open has its own line in both flavours (open_refused_note); the lab line above is for the
        // opens that succeed.
        if (FAILED(hr)) {
            open_refused_note(*args,owner.runtime().hDevice,"decode",hr);
            report_ddi_error(owner,unopenable_resource(hr),DdiErrorClass::open_resource); return;
        }
        RuntimeSurfaceAllocation allocation{reinterpret_cast<HANDLE>(runtimeHandle.handle),args->pOpenAllocationInfo2[0].hAllocation,args->hKMResource.handle};
        RuntimeSurface *surface=nullptr;
        hr=owner.adopt_surface(allocation,metadata,engine_texture_desc(desc),surface,nv12.Surface.Version ? &nv12 : nullptr,crossAdapter,
            resourceRecord.Magic ? &resourceRecord : nullptr,bareOpen);
        if (FAILED(hr)) {
            open_refused_note(*args,owner.runtime().hDevice,"adopt",hr);
            note_device_memory(owner,"adopt",hr);
        }
        if (SUCCEEDED(hr)) {
            // The steps after the surface exists, as a create reports them: the status and the step of the failure
            // are kept before the cleanup, which has a status of its own.
            const char *failedStep="wait";
            hr=owner.wait_surface(*surface);
            if (hr==S_OK && surface->cpu_bridge) { failedStep="bridge"; hr=setup_cross_adapter_bridge(owner,*surface); }
            if (hr!=S_OK) {
                open_refused_note(*args,owner.runtime().hDevice,failedStep,FAILED(hr) ? hr : D3DDDIERR_DEVICEREMOVED);
                note_device_memory(owner,failedStep,hr);
            }
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
            else opened("done",hr);
#endif
        }
        if (hr!=S_OK) {
            if (surface) owner.release_surface_handle(*surface);
            report_ddi_error(owner,FAILED(hr) ? unopenable_resource(hr) : D3DDDIERR_DEVICEREMOVED,DdiErrorClass::open_resource); return;
        }
        s->runtime_surface=surface; s->object=surface->resource();
        s->dimension=D3D10DDIRESOURCE_TEXTURE2D; s->runtime_resource=reinterpret_cast<HANDLE>(runtimeHandle.handle);
        s->present_allocation=surface->allocation.allocation;
        s->identity=next_resource_identity();
        set_layout_from_surface(*s,*surface);
        // UMD logging: the opened resource holds the whole allocation it opened, as a created one does.
        if (auto *log=etw::process_allocation_log()) (void)log->map(runtime_surface_mapping(*s));
    },DdiErrorClass::open_resource);
}
void APIENTRY destroy(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE handle) {
    auto *s=static_cast<DdiResource *>(handle.pDrvPrivate);
    if (s && s->decoder_bytes) {
        // BD-223: host memory of this shell, with no engine allocation to account for.
        // Free before enter_context so device loss (owner.context() == nullptr) cannot leak it.
        delete[] s->decoder_bytes; *s={};
        return;
    }
    enter_context(h,[&](ID3D11DeviceContext4 &) {
        if (s) clear_planar_maps(*s);
        if (s && s->runtime_surface) {
            auto &owner=*static_cast<DdiDeviceHandle *>(h.pDrvPrivate)->owner;
            // UMD logging: the resource stops using its allocation now, also when the allocation itself lives on
            // until its queued work retires (nf-umdprovider-umdetwlogunmapallocation.md 48).
            if (auto *log=etw::process_allocation_log()) log->unmap_resource(umd_etw_resource(*s));
            HRESULT hr=owner.release_surface_handle(*s->runtime_surface);
            // Runtime private storage may disappear now. DeviceOwner retains any
            // unfinished cleanup independently of this DDI handle.
            *s={};
            if (ddi_device_status(hr)==D3DDDIERR_DEVICEREMOVED) report_ddi_error(owner,hr);
        } else if (s && s->object) {
            track_engine_memory(*static_cast<DdiDeviceHandle *>(h.pDrvPrivate)->owner,*s,false);
            s->object->Release(); *s={};
        }
    });
}
}
void install_resource_ddi(D3D11_1DDI_DEVICEFUNCS &t) {
    t.pfnCalcPrivateResourceSize=size; t.pfnCreateResource=create; t.pfnDestroyResource=destroy;
    t.pfnCalcPrivateOpenedResourceSize=opened_size; t.pfnOpenResource=open;
}
void install_resource_wddm2_0_ddi(D3DWDDM2_0DDI_DEVICEFUNCS &t) {
    t.pfnCreateResource=create_wddm2_0;
}
}
