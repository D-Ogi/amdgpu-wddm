// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ddi-map.h"
namespace bc250::umd {
HRESULT convert_map(D3D10_DDI_MAP type,UINT flags,D3D11_MAP &outType,UINT &outFlags) {
    if (flags & ~UINT(D3D10_DDI_MAP_FLAG_DONOTWAIT)) return E_INVALIDARG;
    D3D11_MAP converted;
    switch(type) {
    case D3D10_DDI_MAP_READ: converted=D3D11_MAP_READ; break;
    case D3D10_DDI_MAP_WRITE: converted=D3D11_MAP_WRITE; break;
    case D3D10_DDI_MAP_READWRITE: converted=D3D11_MAP_READ_WRITE; break;
    case D3D10_DDI_MAP_WRITE_DISCARD: converted=D3D11_MAP_WRITE_DISCARD; break;
    case D3D10_DDI_MAP_WRITE_NOOVERWRITE: converted=D3D11_MAP_WRITE_NO_OVERWRITE; break;
    default: return E_INVALIDARG;
    }
    outType=converted;
    // DDI uses bit20; COM uses bit20 in this SDK too, but map explicitly.
    outFlags=(flags & D3D10_DDI_MAP_FLAG_DONOTWAIT) ? D3D11_MAP_FLAG_DO_NOT_WAIT : 0;
    return S_OK;
}
namespace {
bool decode_planar_subresource(const DdiResource &resource,UINT subresource,UINT &baseSub,UINT &plane) {
    baseSub=subresource; plane=0;
    const UINT planes=format_plane_count(resource.format);
    if (planes<=1) return true;
    if (!resource.mip_levels || !resource.array_size) return false;
    const UINT64 planeStride=UINT64(resource.mip_levels)*resource.array_size;
    if (!planeStride || UINT64(subresource)>=planeStride*planes) return false;
    plane=UINT(subresource/planeStride);
    baseSub=UINT(subresource%planeStride);
    return plane<planes;
}
DdiResource::PlanarMapEntry *find_planar_map(DdiResource &resource,UINT baseSub) noexcept {
    if (!resource.planar_maps) return nullptr;
    for (auto &entry:*resource.planar_maps)
        if (entry.base_subresource==baseSub) return &entry;
    return nullptr;
}
}
HRESULT dispatch_resource_map(ID3D11DeviceContext &context,DdiResource &resource,UINT subresource,
    D3D10_DDI_MAP type,UINT flags,D3D10DDI_MAPPED_SUBRESOURCE *output) {
    if (output) *output={};
    D3D11_MAP mappedType{}; UINT mappedFlags=0;
    HRESULT hr=convert_map(type,flags,mappedType,mappedFlags);
    if (FAILED(hr)) return D3DDDIERR_DEVICEREMOVED;
    // The CPU owns the DXVA input buffer. It has one subresource and never waits on the engine.
    if (resource.decoder_bytes) {
        if (!output || subresource!=0 || !resource.decoder_bytes_size) return D3DDDIERR_DEVICEREMOVED;
        *output=host_decoder_map(resource);
        return S_OK;
    }
    if (!resource.object) return D3DDDIERR_DEVICEREMOVED;

    const bool planar=format_plane_count(resource.format)>1;
    UINT baseSub=subresource,plane=0;
    if (!decode_planar_subresource(resource,subresource,baseSub,plane)) return D3DDDIERR_DEVICEREMOVED;

    if (planar) {
        D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT planeLayout{};
        if (!compute_subresource_layout(resource,subresource,planeLayout)) return D3DDDIERR_DEVICEREMOVED;
        const UINT planeBit=1u<<plane;
        if (auto *active=find_planar_map(resource,baseSub)) {
            if ((active->plane_mask & planeBit)!=0) return D3DDDIERR_DEVICEREMOVED;
            if (output && !active->base_data) return D3DDDIERR_DEVICEREMOVED;
            active->plane_mask|=planeBit;
            if (output) {
                output->pData=static_cast<unsigned char *>(active->base_data)+planeLayout.BaseOffset;
                output->RowPitch=UINT(planeLayout.RowPitch);
                output->DepthPitch=UINT(planeLayout.DepthPitch);
            }
            return S_OK;
        }
        // When both CPU read and write are enabled on a planar resource, open DXVK's shared
        // staging buffer with READ_WRITE on the first mapped plane so a concurrent second plane
        // map neither triggers a second ReadbackImageBuffer nor loses writes on final Unmap.
        D3D11_MAP engineMapType=mappedType;
        const UINT rwMask=D3D11_CPU_ACCESS_READ|D3D11_CPU_ACCESS_WRITE;
        if ((resource.cpu_access & rwMask)==rwMask &&
            (resource.usage==D3D11_USAGE_DEFAULT || resource.usage==D3D11_USAGE_STAGING) &&
            (mappedType==D3D11_MAP_READ || mappedType==D3D11_MAP_WRITE)) {
            engineMapType=D3D11_MAP_READ_WRITE;
        }
        D3D11_MAPPED_SUBRESOURCE result{};
        hr=ddi_map_status(context.Map(resource.object,baseSub,engineMapType,mappedFlags,output ? &result : nullptr),
            (flags & D3D10_DDI_MAP_FLAG_DONOTWAIT)!=0);
        if (FAILED(hr)) return hr;
        if (output && !result.pData) { context.Unmap(resource.object,baseSub); return D3DDDIERR_DEVICEREMOVED; }
        try {
            if (!resource.planar_maps) resource.planar_maps=new std::vector<DdiResource::PlanarMapEntry>;
            resource.planar_maps->push_back({baseSub,planeBit,output ? result.pData : nullptr});
        } catch (...) {
            context.Unmap(resource.object,baseSub);
            return D3DDDIERR_DEVICEREMOVED;
        }
        if (output) {
            output->pData=static_cast<unsigned char *>(result.pData)+planeLayout.BaseOffset;
            output->RowPitch=UINT(planeLayout.RowPitch);
            output->DepthPitch=UINT(planeLayout.DepthPitch);
        }
        return S_OK;
    }

    D3D11_MAPPED_SUBRESOURCE result{};
    // Pass NULL to the engine when the runtime passes NULL (D3D11.3 DEFAULT + UNDEFINED
    // map contract); pass &result only when the runtime asks for the mapped pointer.
    hr=ddi_map_status(context.Map(resource.object,baseSub,mappedType,mappedFlags,output ? &result : nullptr),
        (flags & D3D10_DDI_MAP_FLAG_DONOTWAIT)!=0);
    // Translate API status to DDI status. Do not retry a
    // DO_NOT_WAIT request or expose a stale pointer on failure.
    if (FAILED(hr)) return hr;
    if (!output) return S_OK;
    if (!result.pData) { context.Unmap(resource.object,baseSub); return D3DDDIERR_DEVICEREMOVED; }
    output->pData=result.pData; output->RowPitch=result.RowPitch; output->DepthPitch=result.DepthPitch;
    return S_OK;
}
void dispatch_resource_unmap(ID3D11DeviceContext &context,DdiResource &resource,UINT subresource) {
    if (resource.decoder_bytes) return;
    const bool planar=format_plane_count(resource.format)>1;
    UINT baseSub=subresource,plane=0;
    if (!decode_planar_subresource(resource,subresource,baseSub,plane)) return;
    if (planar) {
        if (!resource.planar_maps) return;
        const UINT planeBit=1u<<plane;
        for (auto it=resource.planar_maps->begin();it!=resource.planar_maps->end();++it) {
            if (it->base_subresource!=baseSub) continue;
            it->plane_mask&=~planeBit;
            if (it->plane_mask!=0) return;
            resource.planar_maps->erase(it);
            if (resource.planar_maps->empty()) clear_planar_maps(resource);
            context.Unmap(resource.object,baseSub);
            return;
        }
        return;
    }
    context.Unmap(resource.object,baseSub);
}
namespace {
BC250_UMD_NOINLINE void APIENTRY map(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE handle,UINT subresource,
    D3D10_DDI_MAP type,UINT flags,D3D10DDI_MAPPED_SUBRESOURCE *output) {
    if (output) *output={};
    enter_context(h,[&](ID3D11DeviceContext4 &context) {
        auto &owner=*static_cast<DdiDeviceHandle *>(h.pDrvPrivate)->owner;
        auto *s=static_cast<DdiResource *>(handle.pDrvPrivate);
        if (!s || (!s->object && !s->decoder_bytes)) { report_ddi_error(owner,D3DDDIERR_DEVICEREMOVED,DdiErrorClass::still_drawing); return; }
        const HRESULT hr=dispatch_resource_map(context,*s,subresource,type,flags,output);
        if (FAILED(hr)) {
            if (hr==D3DDDIERR_DEVICEREMOVED) latch_device_lost(owner.bridge());
            report_ddi_error(owner,hr,DdiErrorClass::still_drawing);
        }
    },DdiErrorClass::still_drawing);
}
BC250_UMD_NOINLINE void APIENTRY unmap(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE handle,UINT subresource) {
    enter_context(h,[&](ID3D11DeviceContext4 &context) {
        auto &owner=*static_cast<DdiDeviceHandle *>(h.pDrvPrivate)->owner;
        auto *s=static_cast<DdiResource *>(handle.pDrvPrivate);
        if (!s || (!s->object && !s->decoder_bytes)) { report_ddi_error(owner,D3DDDIERR_DEVICEREMOVED); return; }
        dispatch_resource_unmap(context,*s,subresource);
    });
}
BC250_UMD_NOINLINE void dynamic_buffer_map_error(DeviceOwner &owner,ID3D11DeviceContext4 &context,
    ID3D11Resource *object,HRESULT raw,UINT flags,D3D10DDI_MAPPED_SUBRESOURCE *output) {
    *output={};
    if (SUCCEEDED(raw)) {
        context.Unmap(object,0);
        latch_device_lost(owner.bridge());
        report_ddi_error(owner,D3DDDIERR_DEVICEREMOVED,DdiErrorClass::still_drawing);
        return;
    }
    const HRESULT hr=ddi_map_status(raw,(flags & D3D10_DDI_MAP_FLAG_DONOTWAIT)!=0);
    if (hr==D3DDDIERR_DEVICEREMOVED) latch_device_lost(owner.bridge());
    report_ddi_error(owner,hr,DdiErrorClass::still_drawing);
}
// Fast path for dynamic constant/IA buffer WRITE_DISCARD maps: bypasses convert_map,
// planar subresource decoding, double *output zero-init, DdiEntryClassScope, and try/catch
// while preserving RuntimeDomain::DirectScope (domain authority + BD-592 MXCSR/x87 guard)
// and exact DdiErrorClass::still_drawing error reporting. Falls back to map() on any
// non-fast condition (invalid/non-buffer handle, foreign domain, lost device, unknown flags).
BC250_UMD_SAFEBUFFERS void APIENTRY dynamic_buffer_map_discard(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE handle,UINT subresource,
    D3D10_DDI_MAP type,UINT flags,D3D10DDI_MAPPED_SUBRESOURCE *output) {
    auto *storage=static_cast<DdiDeviceHandle *>(h.pDrvPrivate);
    auto *s=static_cast<DdiResource *>(handle.pDrvPrivate);
    if (!storage || !storage->owner || !s || !s->object ||
        (s->dimension!=D3D10DDIRESOURCE_BUFFER && s->dimension!=D3D11DDIRESOURCE_BUFFEREX) ||
        type!=D3D10_DDI_MAP_WRITE_DISCARD || (flags & ~UINT(D3D10_DDI_MAP_FLAG_DONOTWAIT)) ||
        subresource!=0 || !output) {
        map(h,handle,subresource,type,flags,output);
        return;
    }
    auto &owner=*storage->owner;
    if (auto *context=owner.context(); context && !owner.device_lost_fast() && ddi_entry_at_baseline()) {
        RuntimeDomain::DirectGuard guard;
        if (guard.enter(owner.runtime().domain)) {
            const UINT mappedFlags=(flags & D3D10_DDI_MAP_FLAG_DONOTWAIT) ? D3D11_MAP_FLAG_DO_NOT_WAIT : 0u;
            D3D11_MAPPED_SUBRESOURCE result{};
            const HRESULT raw=context->Map(s->object,0,D3D11_MAP_WRITE_DISCARD,mappedFlags,&result);
            if (SUCCEEDED(raw) && result.pData) {
                output->pData=result.pData;
                output->RowPitch=result.RowPitch;
                output->DepthPitch=result.DepthPitch;
                guard.leave();
                return;
            }
            dynamic_buffer_map_error(owner,*context,s->object,raw,flags,output);
            guard.leave();
            return;
        }
    }
    map(h,handle,0,D3D10_DDI_MAP_WRITE_DISCARD,flags,output);
}
// DXVK D3D11ImmediateContext::Unmap is an unconditional no-op for buffers (d3d11_context_imm.cpp).
// Fast-return for valid buffer handles on a live context without RuntimeDomain::Scope, TLS writes,
// try/catch, or a cross-DLL COM call; fall back to unmap() for dynamic textures or invalid handles.
void APIENTRY dynamic_buffer_unmap(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE handle,UINT subresource) {
    auto *storage=static_cast<DdiDeviceHandle *>(h.pDrvPrivate);
    auto *s=static_cast<DdiResource *>(handle.pDrvPrivate);
    if (storage && storage->owner && storage->owner->context() && s && s->object &&
        (s->dimension==D3D10DDIRESOURCE_BUFFER || s->dimension==D3D11DDIRESOURCE_BUFFEREX)) {
        return;
    }
    unmap(h,handle,subresource);
}
}
void install_map_ddi(D3D11_1DDI_DEVICEFUNCS &t) {
    t.pfnResourceMap=map; t.pfnResourceUnmap=unmap;
    t.pfnStagingResourceMap=map; t.pfnStagingResourceUnmap=unmap;
    t.pfnDynamicIABufferMapNoOverwrite=map;
    t.pfnDynamicIABufferMapDiscard=dynamic_buffer_map_discard; t.pfnDynamicIABufferUnmap=dynamic_buffer_unmap;
    t.pfnDynamicConstantBufferMapNoOverwrite=map;
    t.pfnDynamicConstantBufferMapDiscard=dynamic_buffer_map_discard; t.pfnDynamicConstantBufferUnmap=dynamic_buffer_unmap;
    t.pfnDynamicResourceMapDiscard=map; t.pfnDynamicResourceUnmap=dynamic_buffer_unmap;
}
}
