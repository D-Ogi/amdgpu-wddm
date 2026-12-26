/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "ddi-resource.h"
namespace bc250::umd {
// Prepare all storage before engine mutation. On failure, shell identity stays
// unchanged; after success the commit consists only of non-throwing scalar/pointer moves.
// Supports WDDM 2.4 eFSE heterogeneous rotation across mixed RuntimeSurface (linear and
// engine_layout textures) and ordinary non-RuntimeSurface slots: backing ownership moves
// with storage while each logical slot keeps its own hRTResource and COM object identity.
template<typename Rotate> HRESULT rotate_present_resources(const DXGI_DDI_HRESOURCE *handles,UINT count,Rotate &&rotate,RuntimeDevice *expectedOwner=nullptr) {
    if (!count || !handles) return E_INVALIDARG;
    std::vector<DdiResource *> resources(count);
    std::vector<ID3D11Resource *> objects(count);
    std::vector<HANDLE> slotRuntime(count,nullptr);
    struct SlotBacking {
        D3DKMT_HANDLE present_allocation;
        UINT present_subresource;
        bool blt_model_buffer;
        bool resolve_on_present;
        RuntimeSurface *runtime_surface;
    };
    std::vector<SlotBacking> orig(count);
    const RuntimeSurface *firstSurface=nullptr;
    for (UINT i=0;i<count;++i) {
        auto *r=reinterpret_cast<DdiResource *>(handles[i]);
        if (!r || !r->object || r->engine_offered_count || r->engine_decommitted) return E_INVALIDARG;
        for (UINT j=0;j<i;++j) if (resources[j]==r || objects[j]==r->object) return E_INVALIDARG;
        resources[i]=r; objects[i]=r->object;
        auto *surface=r->runtime_surface;
        slotRuntime[i]=r->runtime_resource ? r->runtime_resource :
            (surface ? surface->allocation.runtime_resource : nullptr);
        if (surface) {
            if (!firstSurface) firstSurface=surface;
            if (surface->phase!=SurfacePhase::ready || surface->retained() ||
                !surface->owner || surface->owner!=firstSurface->owner ||
                (expectedOwner && surface->owner!=expectedOwner) ||
                surface->queue.queue!=firstSurface->queue.queue || surface->queue.sync!=firstSurface->queue.sync ||
                !surface->mapping.resident || !surface->mapping.address ||
                !surface->allocation.allocation || surface->resource()!=r->object || r->present_subresource)
                return E_INVALIDARG;
            if (surface->form==SurfaceForm::engine_layout) {
                if (!surface->engine.image || !surface->engine.memory || r->present_allocation) return E_INVALIDARG;
            } else {
                if (!surface->texture.image.image || !surface->texture.image.memory ||
                    surface->allocation.allocation!=r->present_allocation)
                    return E_INVALIDARG;
            }
            for (UINT j=0;j<i;++j) if (resources[j]->runtime_surface==surface) return E_INVALIDARG;
        }
        orig[i]={r->present_allocation,r->present_subresource,r->blt_model_buffer,r->resolve_on_present,surface};
    }
    HRESULT hr=rotate(objects.data(),count);
    if (hr!=S_OK) return hr;
    for (UINT i=0;i<count;++i) {
        const auto &next=orig[(i+1)%count];
        auto *r=resources[i];
        r->present_allocation=next.present_allocation;
        r->present_subresource=next.present_subresource;
        r->blt_model_buffer=next.blt_model_buffer;
        r->resolve_on_present=next.resolve_on_present;
        r->runtime_surface=next.runtime_surface;
        if (auto *surface=r->runtime_surface) {
            // Runtime resource handle (hRTResource) and COM object identity belong to this
            // logical slot; backing allocation and Vulkan image move with the rotated surface.
            surface->allocation.runtime_resource=slotRuntime[i];
            if (surface->form==SurfaceForm::engine_layout) surface->engine.object=r->object;
            else surface->texture.texture=static_cast<ID3D11Texture2D *>(r->object);
        }
    }
    return S_OK;
}
// UMD logging of a rotation that rotate_present_resources completed: each resource with a runtime surface now maps
// the allocation it holds after the rotation (umd-etw.h, AllocationLog::replace).
void log_rotated_mappings(const DXGI_DDI_HRESOURCE *handles,UINT count) noexcept;
HRESULT present_ddi(DXGI_DDI_ARG_PRESENT *args,bool multi_surface_batch=false);
HRESULT APIENTRY present_multiplane_overlay(DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY *args);
HRESULT APIENTRY present_multiplane_overlay1(DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY1 *args);
HRESULT APIENTRY present_multiplane_overlay_1_6_1(DXGI1_6_1_DDI_ARG_PRESENTMULTIPLANEOVERLAY *args);
void install_present_ddi(DXGI1_2_DDI_BASE_FUNCTIONS &);
}
