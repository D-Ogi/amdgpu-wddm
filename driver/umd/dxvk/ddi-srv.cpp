// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ddi-srv.h"
namespace bc250::umd {
namespace {
bool layer_range(UINT first,UINT count,UINT layers) { return count && first<layers && count<=layers-first; }
}
HRESULT convert_srv(const D3D11DDIARG_CREATESHADERRESOURCEVIEW &s,UINT layers,UINT samples,UINT plane,
    D3D11_SHADER_RESOURCE_VIEW_DESC1 &out) {
    // Only the Texture2D argument of the WDDM 2.0 DDI carries a plane. The plane count belongs to
    // the resource's format, which the engine owns: it refuses a plane the resource does not have.
    if (plane && s.ResourceDimension!=D3D10DDIRESOURCE_TEXTURE2D) return E_INVALIDARG;
    D3D11_SHADER_RESOURCE_VIEW_DESC1 d{}; d.Format=s.Format;
    switch(s.ResourceDimension) {
    case D3D10DDIRESOURCE_BUFFER:
        d.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;
        d.Buffer.FirstElement=s.Buffer.FirstElement; d.Buffer.NumElements=s.Buffer.NumElements; break;
    case D3D11DDIRESOURCE_BUFFEREX:
        if (s.BufferEx.Flags & ~UINT(D3D11_DDI_BUFFEREX_SRV_FLAG_RAW)) return E_INVALIDARG;
        d.ViewDimension=D3D11_SRV_DIMENSION_BUFFEREX;
        d.BufferEx={s.BufferEx.FirstElement,s.BufferEx.NumElements,
            (s.BufferEx.Flags & D3D11_DDI_BUFFEREX_SRV_FLAG_RAW) ? UINT(D3D11_BUFFEREX_SRV_FLAG_RAW) : 0u}; break;
    case D3D10DDIRESOURCE_TEXTURE1D: {
        const auto &v=s.Tex1D;
        if (!layer_range(v.FirstArraySlice,v.ArraySize,layers)) return E_INVALIDARG;
        if (layers>1) { d.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE1DARRAY; d.Texture1DArray={v.MostDetailedMip,v.MipLevels,v.FirstArraySlice,v.ArraySize}; }
        else { d.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE1D; d.Texture1D={v.MostDetailedMip,v.MipLevels}; }
        break;
    }
    case D3D10DDIRESOURCE_TEXTURE2D: {
        const auto &v=s.Tex2D;
        if (!samples || !layer_range(v.FirstArraySlice,v.ArraySize,layers)) return E_INVALIDARG;
        if (samples>1) {
            // A multisampled view has no plane field: a planar resource is never multisampled.
            if (v.MostDetailedMip || v.MipLevels!=1 || plane) return E_INVALIDARG;
            if (layers>1) { d.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DMSARRAY; d.Texture2DMSArray={v.FirstArraySlice,v.ArraySize}; }
            else d.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DMS;
        } else if (layers>1) { d.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY; d.Texture2DArray={v.MostDetailedMip,v.MipLevels,v.FirstArraySlice,v.ArraySize,plane}; }
        else { d.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D; d.Texture2D={v.MostDetailedMip,v.MipLevels,plane}; }
        break;
    }
    case D3D10DDIRESOURCE_TEXTURE3D:
        d.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE3D; d.Texture3D={s.Tex3D.MostDetailedMip,s.Tex3D.MipLevels}; break;
    case D3D10DDIRESOURCE_TEXTURECUBE: {
        const auto &v=s.TexCube;
        if (samples!=1 || layers%6 || v.First2DArrayFace>=layers ||
            !v.NumCubes || v.NumCubes>(layers-v.First2DArrayFace)/6) return E_INVALIDARG;
        if (layers==6) { d.ViewDimension=D3D11_SRV_DIMENSION_TEXTURECUBE; d.TextureCube={v.MostDetailedMip,v.MipLevels}; }
        else { d.ViewDimension=D3D11_SRV_DIMENSION_TEXTURECUBEARRAY; d.TextureCubeArray={v.MostDetailedMip,v.MipLevels,v.First2DArrayFace,v.NumCubes}; }
        break;
    }
    default: return E_INVALIDARG;
    }
    out=d; return S_OK;
}
void demote_srv(const D3D11_SHADER_RESOURCE_VIEW_DESC1 &s,D3D11_SHADER_RESOURCE_VIEW_DESC &out) {
    D3D11_SHADER_RESOURCE_VIEW_DESC d{}; d.Format=s.Format; d.ViewDimension=s.ViewDimension;
    switch(s.ViewDimension) {
    case D3D11_SRV_DIMENSION_BUFFER:
        d.Buffer.FirstElement=s.Buffer.FirstElement; d.Buffer.NumElements=s.Buffer.NumElements; break;
    case D3D11_SRV_DIMENSION_BUFFEREX: d.BufferEx={s.BufferEx.FirstElement,s.BufferEx.NumElements,s.BufferEx.Flags}; break;
    case D3D11_SRV_DIMENSION_TEXTURE1D: d.Texture1D={s.Texture1D.MostDetailedMip,s.Texture1D.MipLevels}; break;
    case D3D11_SRV_DIMENSION_TEXTURE1DARRAY:
        d.Texture1DArray={s.Texture1DArray.MostDetailedMip,s.Texture1DArray.MipLevels,
            s.Texture1DArray.FirstArraySlice,s.Texture1DArray.ArraySize}; break;
    // The plane field stops here: the engine derives the plane from the view format instead.
    case D3D11_SRV_DIMENSION_TEXTURE2D: d.Texture2D={s.Texture2D.MostDetailedMip,s.Texture2D.MipLevels}; break;
    case D3D11_SRV_DIMENSION_TEXTURE2DARRAY:
        d.Texture2DArray={s.Texture2DArray.MostDetailedMip,s.Texture2DArray.MipLevels,
            s.Texture2DArray.FirstArraySlice,s.Texture2DArray.ArraySize}; break;
    case D3D11_SRV_DIMENSION_TEXTURE2DMS: break;
    case D3D11_SRV_DIMENSION_TEXTURE2DMSARRAY:
        d.Texture2DMSArray={s.Texture2DMSArray.FirstArraySlice,s.Texture2DMSArray.ArraySize}; break;
    case D3D11_SRV_DIMENSION_TEXTURE3D: d.Texture3D={s.Texture3D.MostDetailedMip,s.Texture3D.MipLevels}; break;
    case D3D11_SRV_DIMENSION_TEXTURECUBE: d.TextureCube={s.TextureCube.MostDetailedMip,s.TextureCube.MipLevels}; break;
    case D3D11_SRV_DIMENSION_TEXTURECUBEARRAY:
        d.TextureCubeArray={s.TextureCubeArray.MostDetailedMip,s.TextureCubeArray.MipLevels,
            s.TextureCubeArray.First2DArrayFace,s.TextureCubeArray.NumCubes}; break;
    default: break; // The conversion above produces no other dimension.
    }
    out=d;
}
HRESULT plan_srv(const D3D11DDIARG_CREATESHADERRESOURCEVIEW &s,UINT layers,UINT samples,UINT plane,
    SrvRequest &out) {
    SrvRequest request{};
    request.derive_plane=plane==ddi_plane_from_view_format;
    const HRESULT hr=convert_srv(s,layers,samples,request.derive_plane ? 0u : plane,request.desc1);
    if (FAILED(hr)) return hr;
    if (request.derive_plane) demote_srv(request.desc1,request.legacy);
    out=request; return S_OK;
}
namespace {
DeviceOwner &owner(D3D10DDI_HDEVICE h) { return *static_cast<DdiDeviceHandle *>(h.pDrvPrivate)->owner; }
SIZE_T APIENTRY size(D3D10DDI_HDEVICE,const D3D11DDIARG_CREATESHADERRESOURCEVIEW *) { return sizeof(DdiShaderResourceView); }
}
// CreateShaderResourceView may report E_OUTOFMEMORY or D3DDDIERR_DEVICEREMOVED, and nothing else. A
// refusal by the engine is therefore terminal for the device, so a view the runtime may legally ask
// for must reach the engine: that is what the plane argument is for (BD-071).
void create_shader_resource_view(D3D10DDI_HDEVICE h,const D3D11DDIARG_CREATESHADERRESOURCEVIEW *desc,
    UINT plane,D3D10DDI_HSHADERRESOURCEVIEW handle,D3D10DDI_HRTSHADERRESOURCEVIEW) {
    auto *s=static_cast<DdiShaderResourceView *>(handle.pDrvPrivate); if (s) s->object=nullptr;
    enter_context(h,[&](ID3D11DeviceContext4 &) {
        auto &o=owner(h); auto *r=desc ? static_cast<DdiResource *>(desc->hDrvResource.pDrvPrivate) : nullptr;
        if (!s || !r || !r->object || !o.device()) { report_ddi_error(o,D3DDDIERR_DEVICEREMOVED,DdiErrorClass::out_of_memory); return; }
        UINT layers=1,samples=1; D3D11_RESOURCE_DIMENSION actual{}; r->object->GetType(&actual);
        const auto refuse=[&] { report_ddi_error(o,D3DDDIERR_DEVICEREMOVED,DdiErrorClass::out_of_memory); };
        switch(desc->ResourceDimension) {
        case D3D10DDIRESOURCE_BUFFER: case D3D11DDIRESOURCE_BUFFEREX:
            if (actual!=D3D11_RESOURCE_DIMENSION_BUFFER) { refuse(); return; } break;
        case D3D10DDIRESOURCE_TEXTURE1D: {
            if (actual!=D3D11_RESOURCE_DIMENSION_TEXTURE1D) { refuse(); return; }
            D3D11_TEXTURE1D_DESC d{}; static_cast<ID3D11Texture1D *>(r->object)->GetDesc(&d); layers=d.ArraySize; break;
        }
        case D3D10DDIRESOURCE_TEXTURE2D: case D3D10DDIRESOURCE_TEXTURECUBE: {
            if (actual!=D3D11_RESOURCE_DIMENSION_TEXTURE2D) { refuse(); return; }
            D3D11_TEXTURE2D_DESC d{}; static_cast<ID3D11Texture2D *>(r->object)->GetDesc(&d);
            if (desc->ResourceDimension==D3D10DDIRESOURCE_TEXTURECUBE && !(d.MiscFlags&D3D11_RESOURCE_MISC_TEXTURECUBE)) { refuse(); return; }
            layers=d.ArraySize; samples=d.SampleDesc.Count; break;
        }
        case D3D10DDIRESOURCE_TEXTURE3D:
            if (actual!=D3D11_RESOURCE_DIMENSION_TEXTURE3D) { refuse(); return; } break;
        default: refuse(); return;
        }
        SrvRequest request{}; HRESULT hr=plan_srv(*desc,layers,samples,plane,request);
        ID3D11ShaderResourceView *view=nullptr;
        if (SUCCEEDED(hr)) {
            if (request.derive_plane) {
                // The D3D11.1 table names no plane, so the engine reads the view format and picks the
                // plane of that format in the resource's format family.
                hr=o.device()->CreateShaderResourceView(r->object,&request.legacy,&view);
            } else {
                // The plane travels in the description, so the engine takes the plane the WDDM 2.0
                // runtime named instead of deriving one.
                ID3D11ShaderResourceView1 *planar=nullptr;
                hr=o.device()->CreateShaderResourceView1(r->object,&request.desc1,&planar);
                view=planar;
            }
        }
        if (FAILED(hr)) {
            if (view) view->Release();
            report_ddi_error(o,hr,DdiErrorClass::out_of_memory);
        } else if (!view) report_ddi_error(o,D3DDDIERR_DEVICEREMOVED,DdiErrorClass::out_of_memory);
        else s->object=view;
    },DdiErrorClass::out_of_memory);
}
namespace {
void APIENTRY create(D3D10DDI_HDEVICE h,const D3D11DDIARG_CREATESHADERRESOURCEVIEW *desc,
    D3D10DDI_HSHADERRESOURCEVIEW handle,D3D10DDI_HRTSHADERRESOURCEVIEW runtime) {
    // The D3D11.1 argument has no plane field, so the engine derives the plane from the view format.
    create_shader_resource_view(h,desc,ddi_plane_from_view_format,handle,runtime);
}
void APIENTRY destroy(D3D10DDI_HDEVICE h,D3D10DDI_HSHADERRESOURCEVIEW handle) {
    enter_context(h,[&](ID3D11DeviceContext4 &) { auto *s=static_cast<DdiShaderResourceView *>(handle.pDrvPrivate); if (s && s->object) { s->object->Release(); s->object=nullptr; } });
}
template<auto Set> BC250_UMD_NOINLINE void bind_many(ID3D11DeviceContext4 &c,D3D10DDI_HDEVICE h,UINT first,UINT count,
    const D3D10DDI_HSHADERRESOURCEVIEW *handles) {
    constexpr UINT limit=D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
    ID3D11ShaderResourceView *views[limit];
    for (UINT i=0;i<count;++i) {
        auto *s=static_cast<DdiShaderResourceView *>(handles[i].pDrvPrivate);
        if (s && !s->object) { report_ddi_error(owner(h),D3DDDIERR_DEVICEREMOVED); return; }
        views[i]=s ? s->object : nullptr;
    }
    (c.*Set)(first,count,views);
}
template<auto Set> void bind_body(ID3D11DeviceContext4 &c,D3D10DDI_HDEVICE h,UINT first,UINT count,
    const D3D10DDI_HSHADERRESOURCEVIEW *handles) {
    constexpr UINT limit=D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
    if (first>=limit || count>limit-first || (count && !handles)) { report_ddi_error(owner(h),D3DDDIERR_DEVICEREMOVED); return; }
    if (count==0) { (c.*Set)(first,0,nullptr); return; }
    if (count==1) {
        auto *s=static_cast<DdiShaderResourceView *>(handles[0].pDrvPrivate);
        if (s && !s->object) { report_ddi_error(owner(h),D3DDDIERR_DEVICEREMOVED); return; }
        ID3D11ShaderResourceView *view=s ? s->object : nullptr;
        (c.*Set)(first,1,&view);
        return;
    }
    bind_many<Set>(c,h,first,count,handles);
}
template<auto Set> BC250_UMD_SAFEBUFFERS void APIENTRY bind(D3D10DDI_HDEVICE h,UINT first,UINT count,const D3D10DDI_HSHADERRESOURCEVIEW *handles) {
    enter_context_direct<bind_body<Set>>(h,h,first,count,handles);
}
void APIENTRY generate(D3D10DDI_HDEVICE h,D3D10DDI_HSHADERRESOURCEVIEW handle) {
    enter_context(h,[&](ID3D11DeviceContext4 &c) {
        auto *s=static_cast<DdiShaderResourceView *>(handle.pDrvPrivate);
        if (!s || !s->object) { report_ddi_error(owner(h),E_INVALIDARG,DdiErrorClass::fail_or_invalid_arg); return; }
        c.GenerateMips(s->object);
    },DdiErrorClass::fail_or_invalid_arg);
}
}
void install_srv_ddi(D3D11_1DDI_DEVICEFUNCS &t) {
    t.pfnCalcPrivateShaderResourceViewSize=size; t.pfnCreateShaderResourceView=create; t.pfnDestroyShaderResourceView=destroy;
    t.pfnVsSetShaderResources=bind<&ID3D11DeviceContext4::VSSetShaderResources>;
    t.pfnPsSetShaderResources=bind<&ID3D11DeviceContext4::PSSetShaderResources>;
    t.pfnGsSetShaderResources=bind<&ID3D11DeviceContext4::GSSetShaderResources>;
    t.pfnHsSetShaderResources=bind<&ID3D11DeviceContext4::HSSetShaderResources>;
    t.pfnDsSetShaderResources=bind<&ID3D11DeviceContext4::DSSetShaderResources>;
    t.pfnCsSetShaderResources=bind<&ID3D11DeviceContext4::CSSetShaderResources>;
    t.pfnGenMips=generate;
}
}
