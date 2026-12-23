// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ddi-transfer.h"
#include <cstring>
namespace bc250::umd {
HRESULT convert_copy_box(const D3D10_DDI_BOX *s,D3D11_BOX &out,bool &empty) {
    empty=false;
    if (!s) return S_OK;
    // WDK boxes are signed; COM boxes are unsigned. Never reinterpret a
    // negative coordinate as a large positive texture/buffer address.
    if (s->left<0 || s->top<0 || s->front<0 || s->right<0 || s->bottom<0 || s->back<0) return E_INVALIDARG;
    out={UINT(s->left),UINT(s->top),UINT(s->front),UINT(s->right),UINT(s->bottom),UINT(s->back)};
    empty=s->left>=s->right || s->top>=s->bottom || s->front>=s->back;
    return S_OK;
}
HRESULT convert_copy_flags(UINT flags,UINT &out) {
    constexpr UINT known=D3D11_1DDI_COPY_NO_OVERWRITE|D3D11_1DDI_COPY_DISCARD|D3D11_1DDI_COPY_TILEABLE;
    if (flags & ~known) return E_INVALIDARG;
    if ((flags & D3D11_1DDI_COPY_NO_OVERWRITE) && (flags & D3D11_1DDI_COPY_DISCARD)) return E_INVALIDARG;
    UINT converted=0;
    if (flags & D3D11_1DDI_COPY_NO_OVERWRITE) converted|=D3D11_COPY_NO_OVERWRITE;
    if (flags & D3D11_1DDI_COPY_DISCARD) converted|=D3D11_COPY_DISCARD;
    // TILEABLE permits an optimization on tile-based deferred renderers. It
    // is not a tiled-resource copy command. Use the normal full operation.
    out=converted; return S_OK;
}
bool cross_adapter_region_covers_full_2d(const RuntimeSurface &dst,UINT x,UINT y,UINT z,UINT srcSub,
    const D3D11_BOX *box,ID3D11Resource *src,const RuntimeSurface *srcSurface) {
    if (x || y || z) return false;
    if (box)
        return (box->right-box->left)>=dst.desc.Width && (box->bottom-box->top)>=dst.desc.Height;
    if (srcSurface)
        return !srcSub && srcSurface->desc.Width>=dst.desc.Width && srcSurface->desc.Height>=dst.desc.Height;
    if (src) {
        ID3D11Texture2D *tex=nullptr;
        if (SUCCEEDED(src->QueryInterface(__uuidof(ID3D11Texture2D),reinterpret_cast<void **>(&tex))) && tex) {
            D3D11_TEXTURE2D_DESC td{};
            tex->GetDesc(&td);
            tex->Release();
            const UINT mips=td.MipLevels ? td.MipLevels : 1u;
            const UINT mip=srcSub%mips;
            const UINT mw=(td.Width>>mip) ? (td.Width>>mip) : 1u;
            const UINT mh=(td.Height>>mip) ? (td.Height>>mip) : 1u;
            return mw>=dst.desc.Width && mh>=dst.desc.Height;
        }
    }
    return false;
}
namespace {
DeviceOwner &owner(D3D10DDI_HDEVICE h) { return *static_cast<DdiDeviceHandle *>(h.pDrvPrivate)->owner; }
DdiResource *ddi_resource(D3D10DDI_HRESOURCE h) { return static_cast<DdiResource *>(h.pDrvPrivate); }
ID3D11Resource *resource(D3D10DDI_HRESOURCE h) {
    auto *s=ddi_resource(h); return s ? s->object : nullptr;
}
// BD-453: sync a non-256B-pitch or non-COMPOSED cross-adapter surface between its aperture allocation and its
// private DXVK shadow texture via Lock2/Unlock2.
void sync_from_cross_adapter_bridge(DeviceOwner &dev,ID3D11DeviceContext4 &c,RuntimeSurface &surface) {
    if (!surface.cpu_bridge || !surface.shadow_texture || !surface.allocation.allocation) return;
    auto &rt=dev.runtime();
    if (!rt.KTCallbacks.pfnLock2Cb || !rt.KTCallbacks.pfnUnlock2Cb) return;
    D3DDDICB_LOCK2 lk{}; lk.hAllocation=surface.allocation.allocation;
    if (FAILED(rt.KTCallbacks.pfnLock2Cb(rt.hDevice,&lk)) || !lk.pData) return;
    c.UpdateSubresource1(surface.shadow_texture,0,nullptr,lk.pData,surface.pitch,0,0);
    D3DDDICB_UNLOCK2 ulk{}; ulk.hAllocation=surface.allocation.allocation;
    (void)rt.KTCallbacks.pfnUnlock2Cb(rt.hDevice,&ulk);
}
void sync_to_cross_adapter_bridge(DeviceOwner &dev,ID3D11DeviceContext4 &c,RuntimeSurface &surface) {
    if (!surface.cpu_bridge || !surface.shadow_texture || !surface.staging_texture || !surface.allocation.allocation) return;
    auto &rt=dev.runtime();
    if (!rt.KTCallbacks.pfnLock2Cb || !rt.KTCallbacks.pfnUnlock2Cb) return;
    c.CopyResource(surface.staging_texture,surface.shadow_texture);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(c.Map(surface.staging_texture,0,D3D11_MAP_READ,0,&mapped)) || !mapped.pData) return;
    D3DDDICB_LOCK2 lk{}; lk.hAllocation=surface.allocation.allocation;
    if (SUCCEEDED(rt.KTCallbacks.pfnLock2Cb(rt.hDevice,&lk)) && lk.pData) {
        const UINT rowBytes=surface.desc.Width*surface.bpp;
        const auto *srcBytes=static_cast<const unsigned char *>(mapped.pData);
        auto *dstBytes=static_cast<unsigned char *>(lk.pData);
        for (UINT row=0;row<surface.desc.Height;++row)
            std::memcpy(dstBytes+size_t(row)*surface.pitch,srcBytes+size_t(row)*mapped.RowPitch,rowBytes);
        D3DDDICB_UNLOCK2 ulk{}; ulk.hAllocation=surface.allocation.allocation;
        (void)rt.KTCallbacks.pfnUnlock2Cb(rt.hDevice,&ulk);
    }
    c.Unmap(surface.staging_texture,0);
}
void APIENTRY copy(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE dst,D3D10DDI_HRESOURCE src) {
    enter_context(h,[&](ID3D11DeviceContext4 &c) {
        auto *dr=ddi_resource(dst); auto *sr=ddi_resource(src);
        auto *d=dr ? dr->object : nullptr; auto *s=sr ? sr->object : nullptr;
        if (!d || !s) { report_ddi_error(owner(h),D3DDDIERR_DEVICEREMOVED); return; }
        if (sr->runtime_surface && sr->runtime_surface->cpu_bridge)
            sync_from_cross_adapter_bridge(owner(h),c,*sr->runtime_surface);
        c.CopyResource(d,s);
        if (dr->runtime_surface && dr->runtime_surface->cpu_bridge)
            sync_to_cross_adapter_bridge(owner(h),c,*dr->runtime_surface);
    });
}
void APIENTRY region(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE dst,UINT dstSub,UINT x,UINT y,UINT z,
    D3D10DDI_HRESOURCE src,UINT srcSub,const D3D10_DDI_BOX *box,UINT flags) {
    enter_context(h,[&](ID3D11DeviceContext4 &c) {
        auto *dr=ddi_resource(dst); auto *sr=ddi_resource(src);
        auto *d=dr ? dr->object : nullptr; auto *s=sr ? sr->object : nullptr;
        D3D11_BOX converted{}; bool empty=false; UINT copyFlags=0;
        HRESULT hr=convert_copy_box(box,converted,empty);
        if (SUCCEEDED(hr)) hr=convert_copy_flags(flags,copyFlags);
        if (FAILED(hr) || !d || !s) { report_ddi_error(owner(h),FAILED(hr) ? hr : D3DDDIERR_DEVICEREMOVED); return; }
        if (!empty) {
            const bool srcBridge=sr->runtime_surface && sr->runtime_surface->cpu_bridge;
            const bool dstBridge=dr->runtime_surface && dr->runtime_surface->cpu_bridge;
            if (srcBridge)
                sync_from_cross_adapter_bridge(owner(h),c,*sr->runtime_surface);
            if (dstBridge && (!srcBridge || dr->runtime_surface!=sr->runtime_surface) &&
                !cross_adapter_region_covers_full_2d(*dr->runtime_surface,x,y,z,srcSub,box ? &converted : nullptr,s,sr->runtime_surface))
                sync_from_cross_adapter_bridge(owner(h),c,*dr->runtime_surface);
            c.CopySubresourceRegion1(d,dstSub,x,y,z,s,srcSub,box ? &converted : nullptr,copyFlags);
            if (dstBridge)
                sync_to_cross_adapter_bridge(owner(h),c,*dr->runtime_surface);
        }
    });
}
void APIENTRY update(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE dst,UINT sub,const D3D10_DDI_BOX *box,
    const void *data,UINT rowPitch,UINT depthPitch,UINT flags) {
    enter_context(h,[&](ID3D11DeviceContext4 &c) {
        auto *dr=ddi_resource(dst);
        auto *d=dr ? dr->object : nullptr;
        D3D11_BOX converted{}; bool empty=false; UINT copyFlags=0;
        HRESULT hr=convert_copy_box(box,converted,empty);
        if (SUCCEEDED(hr)) hr=convert_copy_flags(flags,copyFlags);
        if (FAILED(hr) || !d || (!empty && !data)) { report_ddi_error(owner(h),FAILED(hr) ? hr : D3DDDIERR_DEVICEREMOVED); return; }
        if (!empty) {
            const bool dstBridge=dr->runtime_surface && dr->runtime_surface->cpu_bridge;
            if (dstBridge && box &&
                !cross_adapter_region_covers_full_2d(*dr->runtime_surface,converted.left,converted.top,converted.front,
                                                     0,&converted,nullptr,nullptr))
                sync_from_cross_adapter_bridge(owner(h),c,*dr->runtime_surface);
            hr=owner(h).take_deferred_error();
            if (FAILED(hr)) { report_ddi_error(owner(h),hr); return; }
            c.UpdateSubresource1(d,sub,box ? &converted : nullptr,data,rowPitch,depthPitch,copyFlags);
            if (dstBridge)
                sync_to_cross_adapter_bridge(owner(h),c,*dr->runtime_surface);
            hr=owner(h).take_deferred_error();
            if (FAILED(hr)) report_ddi_error(owner(h),hr);
        }
    });
}
void APIENTRY resolve(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE dst,UINT dstSub,
    D3D10DDI_HRESOURCE src,UINT srcSub,DXGI_FORMAT format) {
    enter_context(h,[&](ID3D11DeviceContext4 &c) {
        auto *d=resource(dst); auto *s=resource(src);
        if (!d || !s) { report_ddi_error(owner(h),D3DDDIERR_DEVICEREMOVED); return; }
        c.ResolveSubresource(d,dstSub,s,srcSub,format);
    });
}
}
void install_transfer_ddi(D3D11_1DDI_DEVICEFUNCS &t) {
    t.pfnResourceCopy=copy; t.pfnResourceCopyRegion=region;
    t.pfnDefaultConstantBufferUpdateSubresourceUP=update; t.pfnResourceUpdateSubresourceUP=update; t.pfnResourceResolveSubresource=resolve;
}
}
