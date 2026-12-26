// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ddi-buffer-binding.h"
namespace bc250::umd {
bool valid_stream_output_buffer(const D3D11_BUFFER_DESC &desc,UINT offset) {
    return (desc.BindFlags&D3D11_BIND_STREAM_OUTPUT) &&
        (offset==UINT_MAX || (offset%4==0 && offset<=desc.ByteWidth));
}
HRESULT resource_buffer(D3D10DDI_HRESOURCE handle,ID3D11Buffer *&out) {
    auto *s=static_cast<DdiResource *>(handle.pDrvPrivate);
    if (!s) { out=nullptr; return S_OK; }
    if (!s->object || (s->dimension!=D3D10DDIRESOURCE_BUFFER && s->dimension!=D3D11DDIRESOURCE_BUFFEREX)) return E_INVALIDARG;
    out=static_cast<ID3D11Buffer *>(s->object); return S_OK;
}
namespace {
DeviceOwner &owner(D3D10DDI_HDEVICE h) { return *static_cast<DdiDeviceHandle *>(h.pDrvPrivate)->owner; }
template<size_t N> HRESULT buffers(UINT first,UINT count,const D3D10DDI_HRESOURCE *handles,ID3D11Buffer *(&out)[N]) {
    if (first>=N || count>N-first || (count && !handles)) return E_INVALIDARG;
    for (UINT i=0;i<count;++i) { const HRESULT hr=resource_buffer(handles[i],out[i]); if (FAILED(hr)) return hr; }
    return S_OK;
}
BC250_UMD_NOINLINE void vertex_many(ID3D11DeviceContext4 &context,D3D10DDI_HDEVICE h,UINT first,UINT count,
    const D3D10DDI_HRESOURCE *handles,const UINT *strides,const UINT *offsets) {
    ID3D11Buffer *b[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT];
    HRESULT hr=buffers(first,count,handles,b);
    if (FAILED(hr) || !strides || !offsets) { report_ddi_error(owner(h),D3DDDIERR_DEVICEREMOVED); return; }
    context.IASetVertexBuffers(first,count,b,strides,offsets);
}
void vertex_body(ID3D11DeviceContext4 &context,D3D10DDI_HDEVICE h,UINT first,UINT count,
    const D3D10DDI_HRESOURCE *handles,const UINT *strides,const UINT *offsets) {
    constexpr UINT limit=D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT;
    if (first>=limit || count>limit-first || (count && (!handles || !strides || !offsets))) {
        report_ddi_error(owner(h),D3DDDIERR_DEVICEREMOVED); return;
    }
    if (count==0) { context.IASetVertexBuffers(first,0,nullptr,strides,offsets); return; }
    if (count==1) {
        ID3D11Buffer *buf=nullptr;
        if (FAILED(resource_buffer(handles[0],buf))) { report_ddi_error(owner(h),D3DDDIERR_DEVICEREMOVED); return; }
        context.IASetVertexBuffers(first,1,&buf,strides,offsets);
        return;
    }
    vertex_many(context,h,first,count,handles,strides,offsets);
}
BC250_UMD_SAFEBUFFERS void APIENTRY vertex(D3D10DDI_HDEVICE h,UINT first,UINT count,const D3D10DDI_HRESOURCE *handles,const UINT *strides,const UINT *offsets) {
    enter_context_direct<vertex_body>(h,h,first,count,handles,strides,offsets);
}
void APIENTRY stream_output(D3D10DDI_HDEVICE h,UINT count,UINT clear,const D3D10DDI_HRESOURCE *handles,const UINT *offsets) {
    enter_context(h,[&](ID3D11DeviceContext4 &context) {
        constexpr UINT limit=D3D11_SO_BUFFER_SLOT_COUNT;
        if (count>limit || clear>limit-count || (count && (!handles || !offsets))) {
            report_ddi_error(owner(h),D3DDDIERR_DEVICEREMOVED); return;
        }
        ID3D11Buffer *b[limit];
        for (UINT i=0;i<count;++i) {
            HRESULT hr=resource_buffer(handles[i],b[i]);
            if (FAILED(hr)) { report_ddi_error(owner(h),hr); return; }
            if (b[i]) {
                const D3D11_BUFFER_DESC desc=cached_buffer_desc(handles[i],b[i]);
                if (!valid_stream_output_buffer(desc,offsets[i])) { report_ddi_error(owner(h),D3DDDIERR_DEVICEREMOVED); return; }
            }
        }
        // COM replaces the complete target set and unbinds omitted slots.
        // Offsets are bytes; UINT_MAX retains the engine append position.
        context.SOSetTargets(count,count ? b : nullptr,offsets);
    });
}
void index_body(ID3D11DeviceContext4 &context,D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE handle,DXGI_FORMAT format,UINT offset) {
    ID3D11Buffer *b=nullptr;
    HRESULT hr=resource_buffer(handle,b);
    if (FAILED(hr) || (b && format!=DXGI_FORMAT_R16_UINT && format!=DXGI_FORMAT_R32_UINT)) {
        report_ddi_error(owner(h),D3DDDIERR_DEVICEREMOVED); return;
    }
    context.IASetIndexBuffer(b,format,offset);
}
BC250_UMD_SAFEBUFFERS void APIENTRY index(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE handle,DXGI_FORMAT format,UINT offset) {
    enter_context_direct<index_body>(h,h,handle,format,offset);
}
template<auto Set> BC250_UMD_NOINLINE void constants_many(ID3D11DeviceContext4 &context,D3D10DDI_HDEVICE h,UINT first,UINT count,
    const D3D10DDI_HRESOURCE *handles,const UINT *firstConstant,const UINT *numConstants) {
    ID3D11Buffer *b[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT];
    HRESULT hr=buffers(first,count,handles,b);
    if (FAILED(hr)) { report_ddi_error(owner(h),hr); return; }
    (context.*Set)(first,count,b,firstConstant,numConstants);
}
template<auto Set> void constants_body(ID3D11DeviceContext4 &context,D3D10DDI_HDEVICE h,UINT first,UINT count,
    const D3D10DDI_HRESOURCE *handles,const UINT *firstConstant,const UINT *numConstants) {
    constexpr UINT limit=D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
    if (first>=limit || count>limit-first || (count && !handles)) { report_ddi_error(owner(h),D3DDDIERR_DEVICEREMOVED); return; }
    if (count==0) { (context.*Set)(first,0,nullptr,firstConstant,numConstants); return; }
    if (count==1) {
        ID3D11Buffer *buf=nullptr;
        HRESULT hr=resource_buffer(handles[0],buf);
        if (FAILED(hr)) { report_ddi_error(owner(h),hr); return; }
        // These are counts of 16-byte constants, not byte offsets. Preserve
        // optional arrays and let COM apply the D3D11.1 range semantics.
        (context.*Set)(first,1,&buf,firstConstant,numConstants);
        return;
    }
    constants_many<Set>(context,h,first,count,handles,firstConstant,numConstants);
}
template<auto Set> BC250_UMD_SAFEBUFFERS void APIENTRY constants(D3D10DDI_HDEVICE h,UINT first,UINT count,const D3D10DDI_HRESOURCE *handles,
    const UINT *firstConstant,const UINT *numConstants) {
    enter_context_direct<constants_body<Set>>(h,h,first,count,handles,firstConstant,numConstants);
}
}
void install_buffer_binding_ddi(D3D11_1DDI_DEVICEFUNCS &t) {
    t.pfnSoSetTargets=stream_output;
    t.pfnIaSetVertexBuffers=vertex; t.pfnIaSetIndexBuffer=index;
    t.pfnVsSetConstantBuffers=constants<&ID3D11DeviceContext4::VSSetConstantBuffers1>;
    t.pfnPsSetConstantBuffers=constants<&ID3D11DeviceContext4::PSSetConstantBuffers1>;
    t.pfnGsSetConstantBuffers=constants<&ID3D11DeviceContext4::GSSetConstantBuffers1>;
    t.pfnHsSetConstantBuffers=constants<&ID3D11DeviceContext4::HSSetConstantBuffers1>;
    t.pfnDsSetConstantBuffers=constants<&ID3D11DeviceContext4::DSSetConstantBuffers1>;
    t.pfnCsSetConstantBuffers=constants<&ID3D11DeviceContext4::CSSetConstantBuffers1>;
}
}
