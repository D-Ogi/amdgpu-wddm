// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ddi-output.h"
namespace bc250::umd {
HRESULT prepare_output_bindings(const D3D10DDI_HRENDERTARGETVIEW *rtvs,UINT numRtvs,UINT clearSlots,
    D3D10DDI_HDEPTHSTENCILVIEW dsv,const D3D11DDI_HUNORDEREDACCESSVIEW *uavs,const UINT *counters,
    UINT first,UINT count,UINT changedFirst,UINT changedCount,UINT limit,OutputBindings &out) {
    constexpr UINT rtvLimit=D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;
    if ((limit!=D3D11_PS_CS_UAV_REGISTER_COUNT && limit!=D3D11_1_UAV_SLOT_COUNT) ||
        numRtvs>rtvLimit || clearSlots>rtvLimit-numRtvs || (numRtvs && !rtvs) ||
        first>limit || count>limit-first || (count && (first<numRtvs || !uavs)) ||
        changedFirst>limit || changedCount>limit-changedFirst) return E_INVALIDARG;
    auto *depth=static_cast<DdiDepthStencilView *>(dsv.pDrvPrivate);
    if (depth && !depth->object) return E_INVALIDARG;
    ID3D11RenderTargetView *localRtvs[rtvLimit];
    for (UINT i=0;i<numRtvs;++i) {
        auto *s=static_cast<DdiRenderTargetView *>(rtvs[i].pDrvPrivate);
        if (s && !s->object) return E_INVALIDARG;
        localRtvs[i]=s ? s->object : nullptr;
    }
    ID3D11UnorderedAccessView *localUavs[D3D11_1_UAV_SLOT_COUNT];
    for (UINT i=0;i<count;++i) {
        auto *s=static_cast<DdiUnorderedAccessView *>(uavs[i].pDrvPrivate);
        if (s && !s->object) return E_INVALIDARG;
        localUavs[i]=s ? s->object : nullptr;
    }
    // Commit only the active prefix after all handles validate so out stays
    // untouched on E_INVALIDARG and RTV-only binds never zero-fill the 64-slot
    // UAV/counter arrays. Both D3D11 COM and DXVK unbind all UAV slots outside
    // [uavFirst, uavFirst + uavCount), and OMSetRenderTargets (uavCount == 0)
    // clears any prior UAVs without latching DXVK's m_state.om.maxUav = 64.
    out.numRtvs=numRtvs;
    for (UINT i=0;i<numRtvs;++i) out.rtvs[i]=localRtvs[i];
    out.dsv=depth ? depth->object : nullptr;
    out.uavFirst=count ? first : numRtvs;
    out.uavCount=count;
    out.hasCounters=count && counters!=nullptr;
    for (UINT i=0;i<count;++i) {
        out.uavs[i]=localUavs[i];
        out.counters[i]=counters ? counters[i] : UINT_MAX;
    }
    return S_OK;
}
namespace {
void APIENTRY bind(D3D10DDI_HDEVICE h,const D3D10DDI_HRENDERTARGETVIEW *rtvs,UINT numRtvs,UINT clearSlots,
    D3D10DDI_HDEPTHSTENCILVIEW dsv,const D3D11DDI_HUNORDEREDACCESSVIEW *uavs,const UINT *counters,
    UINT first,UINT count,UINT changedFirst,UINT changedCount) {
    enter_context(h,[&](ID3D11DeviceContext4 &context) {
        auto &owner=*static_cast<DdiDeviceHandle *>(h.pDrvPrivate)->owner;
        const UINT limit=owner.uav_limit();
        if (!owner.device() || !limit) { report_ddi_error(owner,D3DDDIERR_DEVICEREMOVED); return; }
        OutputBindings b;
        HRESULT hr=prepare_output_bindings(rtvs,numRtvs,clearSlots,dsv,uavs,counters,first,count,changedFirst,changedCount,limit,b);
        if (FAILED(hr)) { report_ddi_error(owner,hr); return; }
        ID3D11RenderTargetView *const *rtvPtr=b.numRtvs ? b.rtvs.data() : nullptr;
        if (!b.uavCount) {
            context.OMSetRenderTargets(b.numRtvs,rtvPtr,b.dsv);
            return;
        }
        context.OMSetRenderTargetsAndUnorderedAccessViews(b.numRtvs,rtvPtr,b.dsv,
            b.uavFirst,b.uavCount,b.uavs.data(),b.hasCounters ? b.counters.data() : nullptr);
    });
}
}
void install_output_ddi(D3D11_1DDI_DEVICEFUNCS &t) { t.pfnSetRenderTargets=bind; }
}
