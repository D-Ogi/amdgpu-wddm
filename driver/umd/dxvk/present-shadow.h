/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// SPDX-License-Identifier: MIT
#pragma once
#include "runtime-surface.h"
#include "runtime-surface-format.h"
namespace bc250::umd {
// BD-065: the windowed blt model (DXGI_SWAP_EFFECT_DISCARD or SEQUENTIAL). DXGI presents a buffer of such a swap
// chain with Flags.Blt and no destination; dxgkrnl then names the window's redirection surface, which the
// compositor keeps in B8G8R8A8, and the kernel driver copies with CP DMA. CP DMA moves bytes: it cannot swap red
// and blue, so the kernel driver refuses an R8G8B8A8 source and the window stays empty (session 353, Stygian, a
// Unity 2017 game). The shell therefore converts such a buffer on the GPU into a B8G8R8A8 shadow it owns, and
// presents the shadow. Flip-model buffers reach the compositor without a kernel copy and are left alone.

// BD-253: DXGI can also name the destination: the window's redirection surface, which the runtime opened as a GDI
// texture without a resource record (GOG Galaxy, Qt 6). The kernel driver compares the D3DDDI formats of the two
// allocations and refuses a difference in the same way, so such a present goes through the shadow when the shadow
// has the destination's D3DDDI format.

// BD-440: the kernel copy refuses each pair of allocations whose D3DDDI formats differ, not only the 8-bit
// red-first buffer of BD-065. The HLK test DXGI WinPresent presents R10G10B10A2 and R16G16B16A16_FLOAT blt-model
// buffers to a window. The shadow is therefore a rule on the rows of the surface format table: a buffer of
// another row than the destination's goes through a shadow of the destination's row. The engine's Blt does the
// conversion, with the gamma rule of the DXGI contract for a floating-point buffer.

// The row of a surface that a present reads or writes: each composed row but A8, which no swap chain has.
inline const AMDGPU_WDDM_SURFACE_FORMAT *present_row(DXGI_FORMAT format) {
    const auto *row=runtime_surface_format(format);
    return row && row->dxgi!=AMDGPU_WDDM_DXGI_A8_UNORM ? row : nullptr;
}
// The row of a window's redirection surface, the destination that dxgkrnl gives to a windowed Blt present that
// names none. The compositor keeps that surface in B8G8R8A8 (D3DDDIFMT_A8R8G8B8).
inline const AMDGPU_WDDM_SURFACE_FORMAT *redirection_surface_row() {
    return amdgpu_wddm_surface_admit(amdgpu_wddm_surface_format_by_d3dddi(AMDGPU_WDDM_D3DDDI_A8R8G8B8),
        AMDGPU_WDDM_SURFACE_COMPOSED);
}

// The format a windowed Blt present of a buffer in this format is converted to, or DXGI_FORMAT_UNKNOWN when the
// buffer is presented as it is: a flip, a flip-model buffer (shared, primary or displayable: bltModelBuffer false),
// a buffer of the destination's row, or a buffer or a destination without a present row. destination is the DXGI
// format of the named destination, DXGI_FORMAT_UNKNOWN when its format is not known: the shell then cannot tell
// what the kernel copy compares, and it leaves the buffer as it is. Without a named destination the destination
// is the redirection surface. The shadow has the destination's row. It is the sRGB view of that row when the
// buffer is an sRGB view and the row has one, so that an sRGB buffer stays sRGB content for the engine's Blt.
inline DXGI_FORMAT present_shadow_format(DXGI_DDI_PRESENT_FLAGS flags,bool named,DXGI_FORMAT destination,
    bool bltModelBuffer,DXGI_FORMAT buffer) {
    if (!flags.Blt || flags.Flip || !bltModelBuffer) return DXGI_FORMAT_UNKNOWN;
    const auto *source=present_row(buffer);
    const auto *target=named ? present_row(destination) : redirection_surface_row();
    if (!source || !target || source->d3dddi==target->d3dddi) return DXGI_FORMAT_UNKNOWN;
    const bool srgb=source->dxgi_srgb && UINT(buffer)==source->dxgi_srgb && target->dxgi_srgb;
    return DXGI_FORMAT(srgb ? target->dxgi_srgb : target->dxgi);
}

// BD-407: the format that a Present of a multisampled blt-model buffer resolves to. Such a buffer has no kernel
// allocation (DdiResource::resolve_on_present), so each of its Presents goes through a shadow. The shadow is the
// one that present_shadow_format gives for a single-sample buffer of the same format, so that the kernel copy sees
// one D3DDDI format on both sides, or it has the buffer's own format when that function leaves the buffer as it
// is. A named destination whose format is not known counts as the redirection surface, because a multisampled
// buffer cannot be presented as it is. DXGI_FORMAT_UNKNOWN refuses the Present: a flip (the shell sets NO_SCANOUT
// on these buffers, so DXGI does not flip them), a Present without Blt, or a buffer without a present row.
inline DXGI_FORMAT present_resolve_format(DXGI_DDI_PRESENT_FLAGS flags,bool named,DXGI_FORMAT destination,
    DXGI_FORMAT buffer) {
    if (!flags.Blt || flags.Flip || !present_row(buffer)) return DXGI_FORMAT_UNKNOWN;
    const bool known=named && present_row(destination);
    const DXGI_FORMAT converted=present_shadow_format(flags,known,known ? destination : DXGI_FORMAT_UNKNOWN,true,buffer);
    return converted!=DXGI_FORMAT_UNKNOWN ? converted : buffer;
}

struct PresentShadowSlot {
    RuntimeSurface *surface=nullptr; // owned by DeviceOwner's surface list, closed with the device
    UINT64 retire=0;                 // the Present fence value of the last Present that read it
};
// Two slots, used in turn: the engine writes one while the kernel driver may still read the other.
struct PresentShadows { PresentShadowSlot slots[2]{}; UINT next=0; };

// The LB7A request and texture of a shadow: a device allocation the shell owns (no runtime resource), not shared,
// not a primary, a render target and shader resource so that the engine's Blt can blit or draw into it. The
// geometry is that of convert_runtime_resource: the engine's linear pitch, rows rounded up to 4, whole pages.
// Every present row can be a shadow: the 4-byte rows, and RGBA16F at 8 bytes for the resolve of a
// multisampled FP16 buffer (BD-407), which a swap-chain buffer of that format already is as a runtime surface.
inline HRESULT present_shadow_request(UINT width,UINT height,DXGI_FORMAT format,
    RuntimeSurfaceRequest &request,D3D11_TEXTURE2D_DESC1 &desc) {
    const auto *row=present_row(format);
    if (!row || !width || !height || width>16384 || height>16384)
        return E_INVALIDARG;
    const UINT pitch=runtime_surface_pitch(width,row->bytes_per_pixel);
    const UINT64 bytes=(UINT64(pitch)*((height+3)&~3u)+4095)&~UINT64(4095);
    D3D11_TEXTURE2D_DESC1 d{width,height,1,1,format,{1,0},D3D11_USAGE_DEFAULT,
        D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE,0,0,D3D11_TEXTURE_LAYOUT_UNDEFINED};
    RuntimeSurfaceRequest r{};
    r.no_cpu_access=true; // Private GPU Blt destination and kernel Present source, no CPU or opener.
    r.surface={BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,1,width,height,pitch,row->d3dddi,bytes};
    r.texture={BC250_SURFACE_RESOURCE_MAGIC,BC250_SURFACE_RESOURCE_TEXTURE_VERSION,0u,0u,
        d.Width,d.Height,d.MipLevels,d.ArraySize,UINT(d.Format),d.SampleDesc.Count,d.SampleDesc.Quality,
        UINT(d.Usage),d.BindFlags,d.CPUAccessFlags,d.MiscFlags,UINT(d.TextureLayout)};
    request=r; desc=d; return S_OK;
}
}
