// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ddi-table.h"
#include "ddi-unexpected.h"
#include "ddi-status-note.h"
#include "ddi-clear-view.h"
#include "ddi-query.h"
#include "ddi-lifecycle.h"
#include "ddi-resource-status.h"
#include "ddi-format.h"
#include "ddi-draw.h"
#include "ddi-input-layout.h"
#include "ddi-raster.h"
#include "ddi-shader.h"
#include "ddi-sampler.h"
#include "ddi-fixed-state.h"
#include "ddi-blend.h"
#include "ddi-resource.h"
#include "ddi-buffer-binding.h"
#include "ddi-transfer.h"
#include "ddi-map.h"
#include "ddi-rtv.h"
#include "ddi-dsv.h"
#include "ddi-uav.h"
#include "ddi-output.h"
#include "ddi-srv.h"
#include "ddi-flush.h"
#include "ddi-direct-flip.h"
#include "ddi-flip-log.h"
#include <type_traits>
namespace bc250::umd {
namespace {
// DXVK inserts resource barriers at actual use; these runtime notifications
// need no additional submission or CPU wait in the shell.
void APIENTRY resource_hazard(D3D10DDI_HDEVICE,D3D10DDI_HRESOURCE) {}
void APIENTRY view_hazard(D3D10DDI_HDEVICE,D3D10DDI_HSHADERRESOURCEVIEW,D3D10DDI_HRESOURCE) {}
// Forward Discard to DXVK's DiscardResource / DiscardView / DiscardView1 so render passes can
// emit VK_ATTACHMENT_LOAD_OP_DONT_CARE and skip stale tile/depth loads. Unrecognized or null
// handles remain clean no-ops (retaining contents is always valid for Discard).
void APIENTRY discard(D3D10DDI_HDEVICE h,D3D11DDI_HANDLETYPE type,void *handle,
    const D3D10_DDI_RECT *rects,UINT count) {
    if (!handle) return;
    static_assert(std::is_same_v<D3D10_DDI_RECT,D3D11_RECT>);
    ID3D11Resource *resource=nullptr;
    ID3D11View *view=nullptr;
    switch (type) {
    case D3D10DDI_HT_RESOURCE:
        if (rects && count) return;
        resource=static_cast<DdiResource *>(handle)->object;
        if (!resource) return;
        break;
    case D3D10DDI_HT_RENDERTARGETVIEW: view=static_cast<DdiRenderTargetView *>(handle)->object; break;
    case D3D10DDI_HT_DEPTHSTENCILVIEW: view=static_cast<DdiDepthStencilView *>(handle)->object; break;
    case D3D11DDI_HT_UNORDEREDACCESSVIEW: view=static_cast<DdiUnorderedAccessView *>(handle)->object; break;
    default: return;
    }
    if (!resource && !view) return;
    enter_context(h,[&](ID3D11DeviceContext4 &context) {
        if (resource) context.DiscardResource(resource);
        else if (rects && count) context.DiscardView1(view,rects,count);
        else context.DiscardView(view);
    });
}
void APIENTRY debug_binary(D3D10DDI_HDEVICE,D3D10DDI_HSHADER,UINT,const void *) {}
// TEXT_1BIT sampling is not exposed by this D3D11 shell.
void APIENTRY text_filter(D3D10DDI_HDEVICE,UINT,UINT) {}
// CheckDirectFlipSupport: may the runtime hand the application's back buffer straight to the window's
// front buffer, with no copy in between. For an opened client surface paired with a created compositor
// primary, query the live bc250_scanout_caps trailer and apply the shared asymmetric contract rule
// (driver/contract/bc250_direct_flip.h). For two created primaries on an app device, keep the local rule.
void APIENTRY direct_flip(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE resource1,D3D10DDI_HRESOURCE resource2,
                          UINT checkFlags,BOOL *supported) {
    if(!supported)return;
    *supported=FALSE;
    auto *a=static_cast<DdiResource *>(resource1.pDrvPrivate);
    auto *b=static_cast<DdiResource *>(resource2.pDrvPrivate);
    auto *storage=static_cast<DdiDeviceHandle *>(h.pDrvPrivate);
    auto *owner=storage ? storage->owner : nullptr;
    auto *client=a ? a->runtime_surface : nullptr;
    auto *compositor=b ? b->runtime_surface : nullptr;
    bc250_scanout_caps caps{};
    if(client && compositor && (client->opened || compositor->opened)) {
        if(!owner)return;
        const ScanoutSource &source=owner->scanout();
        caps=query_scanout_caps(source.adapter,source.query);
    }
    const auto rule=direct_flip_reason(caps,client,compositor,checkFlags);
    *supported=rule==BC250_DIRECT_FLIP_OK ? TRUE : FALSE;
    if(owner && flip_sink::enabled())
        flip_note(owner->flip_log(),h.pDrvPrivate,rule,checkFlags,caps,client,compositor);
}
// Threading caps do not advertise command lists or deferred contexts. Their entries are typed
// Unexpected entries (ddi-unexpected.h), so an unexpected runtime call is diagnosed, not NULL.
void APIENTRY deferred_sizes(D3D10DDI_HDEVICE,UINT *count,D3D11DDI_HANDLESIZE *) {
    if(count)*count=0;
}
// No counter of either kind is supported, and CheckCounter has one status for each kind: a
// runtime-defined (well-known) counter is answered with DXGI_DDI_ERR_UNSUPPORTED, and an identifier
// outside the device-dependent range this driver advertises (none: CheckCounterInfo reports
// LastDeviceDependentCounter 0) is a bad argument. handling-errors.md, AllowWKCheckCounterErrors and
// AllowDDCheckCounterErrors. A check-type entry may never report device removal.
void APIENTRY counter(D3D10DDI_HDEVICE h,D3D10DDI_QUERY query,D3D10DDI_COUNTER_TYPE *type,UINT *active,
    LPSTR,UINT *name,LPSTR,UINT *units,LPSTR,UINT *description) {
    if(type)*type={};if(active)*active=0;
    if(name)*name=0;if(units)*units=0;if(description)*description=0;
    auto *storage=static_cast<DdiDeviceHandle *>(h.pDrvPrivate);
    if(storage && storage->owner) {
        RuntimeDomain::Scope scope(storage->owner->runtime().domain);
        const bool wellKnown=UINT(query)<UINT(D3D10DDI_COUNTER_DEVICE_DEPENDENT_0);
        report_ddi_error(*storage->owner,wellKnown ? DXGI_DDI_ERR_UNSUPPORTED : E_INVALIDARG,
            DdiErrorClass::check_unsupported);
    }
}
void APIENTRY relocate(D3D10DDI_HDEVICE h,D3D11_1DDI_DEVICEFUNCS *destination) {
    auto *storage=static_cast<DdiDeviceHandle *>(h.pDrvPrivate);
    if (!storage || !storage->owner) return;
    RuntimeDomain::Scope scope(storage->owner->runtime().domain);
    // The shell caches no runtime table pointer and uses no per-device patches.
    // Rebuild the same dispatch table at the destination supplied by runtime.
    if (destination) *destination=make_render_device_table();
}
}
D3D11_1DDI_DEVICEFUNCS make_render_device_table() {
    D3D11_1DDI_DEVICEFUNCS table{};
    install_query_ddi(table);
    table.pfnRelocateDeviceFuncs=relocate;
    install_clear_view_ddi(table);
    install_draw_ddi(table);
    install_input_layout_ddi(table);
    install_raster_ddi(table);
    install_shader_ddi(table);
    install_sampler_ddi(table);
    install_fixed_state_ddi(table);
    install_blend_ddi(table);
    install_resource_ddi(table);
    install_buffer_binding_ddi(table);
    install_transfer_ddi(table);
    install_map_ddi(table);
    install_rtv_ddi(table);
    install_dsv_ddi(table);
    install_uav_ddi(table);
    install_output_ddi(table);
    install_srv_ddi(table);
    install_flush_ddi(table);
    install_format_ddi(table);
    install_resource_status_ddi(table);
    install_lifecycle_ddi(table);
    table.pfnResourceReadAfterWriteHazard=resource_hazard;
    table.pfnShaderResourceViewReadAfterWriteHazard=view_hazard;
    table.pfnResourceConvert=table.pfnResourceCopy;
    table.pfnResourceConvertRegion=table.pfnResourceCopyRegion;
    table.pfnDiscard=discard;
    table.pfnAssignDebugBinary=debug_binary;
    table.pfnSetTextFilterSize=text_filter;
    table.pfnCheckDirectFlipSupport=direct_flip;
    table.pfnCheckCounter=counter;
    table.pfnCheckDeferredContextHandleSizes=deferred_sizes;
    // BD-593: the six SetShaderWithIfaces entries are installed by install_shader_ddi, next to the
    // SetShader entries they extend (ddi-shader.cpp).
#define UNEXPECTED(field) static constexpr char name_##field[]=#field; table.field=Unexpected<decltype(table.field),name_##field>::call
    UNEXPECTED(pfnCommandListExecute);
    UNEXPECTED(pfnCalcDeferredContextHandleSize);
    UNEXPECTED(pfnCalcPrivateDeferredContextSize);
    UNEXPECTED(pfnCreateDeferredContext);
    UNEXPECTED(pfnAbandonCommandList);
    UNEXPECTED(pfnCalcPrivateCommandListSize);
    UNEXPECTED(pfnCreateCommandList);
    UNEXPECTED(pfnDestroyCommandList);
    UNEXPECTED(pfnRecycleCommandList);
    UNEXPECTED(pfnRecycleCreateCommandList);
    UNEXPECTED(pfnRecycleCreateDeferredContext);
    UNEXPECTED(pfnRecycleDestroyCommandList);
#undef UNEXPECTED
    return table;
}
}
