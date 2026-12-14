// SPDX-License-Identifier: MIT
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
UINT map_base_subresource(const DdiResource &resource,UINT subresource,UINT &plane) {
    plane=0;
    const UINT planes=format_plane_count(resource.format);
    if (planes<=1 || !resource.mip_levels || !resource.array_size) return subresource;
    const UINT planeStride=resource.mip_levels*resource.array_size;
    if (subresource<planeStride) return subresource;
    plane=subresource/planeStride;
    return subresource%planeStride;
}
}
HRESULT dispatch_resource_map(ID3D11DeviceContext &context,const DdiResource &resource,UINT subresource,
    D3D10_DDI_MAP type,UINT flags,D3D10DDI_MAPPED_SUBRESOURCE *output) {
    if (output) *output={};
    if (!resource.object) return D3DDDIERR_DEVICEREMOVED;
    D3D11_MAP mappedType{}; UINT mappedFlags=0;
    HRESULT hr=convert_map(type,flags,mappedType,mappedFlags);
    if (FAILED(hr)) return D3DDDIERR_DEVICEREMOVED;
    UINT plane=0;
    const UINT baseSub=map_base_subresource(resource,subresource,plane);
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
    if (plane>0) {
        D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT planeLayout{};
        if (!compute_subresource_layout(resource,subresource,planeLayout)) {
            context.Unmap(resource.object,baseSub); return D3DDDIERR_DEVICEREMOVED;
        }
        output->pData=static_cast<unsigned char *>(result.pData)+planeLayout.BaseOffset;
        output->RowPitch=UINT(planeLayout.RowPitch);
        output->DepthPitch=UINT(planeLayout.DepthPitch);
    } else {
        output->pData=result.pData; output->RowPitch=result.RowPitch; output->DepthPitch=result.DepthPitch;
    }
    return S_OK;
}
void dispatch_resource_unmap(ID3D11DeviceContext &context,const DdiResource &resource,UINT subresource) {
    UINT plane=0;
    const UINT baseSub=map_base_subresource(resource,subresource,plane);
    context.Unmap(resource.object,baseSub);
}
namespace {
void APIENTRY map(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE handle,UINT subresource,
    D3D10_DDI_MAP type,UINT flags,D3D10DDI_MAPPED_SUBRESOURCE *output) {
    if (output) *output={};
    enter_context(h,[&](ID3D11DeviceContext4 &context) {
        auto &owner=*static_cast<DdiDeviceHandle *>(h.pDrvPrivate)->owner;
        auto *s=static_cast<DdiResource *>(handle.pDrvPrivate);
        if (!s || !s->object) { report_ddi_error(owner,D3DDDIERR_DEVICEREMOVED,DdiErrorClass::still_drawing); return; }
        const HRESULT hr=dispatch_resource_map(context,*s,subresource,type,flags,output);
        if (FAILED(hr)) {
            if (hr==D3DDDIERR_DEVICEREMOVED) latch_device_lost(owner.bridge());
            report_ddi_error(owner,hr,DdiErrorClass::still_drawing);
        }
    },DdiErrorClass::still_drawing);
}
void APIENTRY unmap(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE handle,UINT subresource) {
    enter_context(h,[&](ID3D11DeviceContext4 &context) {
        auto &owner=*static_cast<DdiDeviceHandle *>(h.pDrvPrivate)->owner;
        auto *s=static_cast<DdiResource *>(handle.pDrvPrivate);
        if (!s || !s->object) { report_ddi_error(owner,D3DDDIERR_DEVICEREMOVED); return; }
        dispatch_resource_unmap(context,*s,subresource);
    });
}
}
void install_map_ddi(D3D11_1DDI_DEVICEFUNCS &t) {
    t.pfnResourceMap=map; t.pfnResourceUnmap=unmap;
    t.pfnStagingResourceMap=map; t.pfnStagingResourceUnmap=unmap;
    t.pfnDynamicIABufferMapNoOverwrite=map;
    t.pfnDynamicIABufferMapDiscard=map; t.pfnDynamicIABufferUnmap=unmap;
    t.pfnDynamicConstantBufferMapNoOverwrite=map;
    t.pfnDynamicConstantBufferMapDiscard=map; t.pfnDynamicConstantBufferUnmap=unmap;
    t.pfnDynamicResourceMapDiscard=map; t.pfnDynamicResourceUnmap=unmap;
}
}
