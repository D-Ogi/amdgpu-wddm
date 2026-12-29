// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ddi-present.h"
#include "present-contract.h"
#include "ddi-experiment.h"
#include "present-probe.h"
#include <array>
#include <atomic>
#include <cstdio>
#include <vector>
namespace bc250::umd {
namespace {
struct Submission { DeviceOwner *owner; ID3D11Resource *resource; UINT subresource; };
HRESULT submit(void *data) {
    auto &s=*static_cast<Submission *>(data);
    // E3: flush the frame and process deferred optimized pipeline work. Plain
    // context.Flush is insufficient for the engine's frame lifecycle.
    HRESULT hr=s.owner->take_deferred_error(EngineErrorPolicy::allow_out_of_memory);
    if (FAILED(hr)) return hr;
    hr=s.owner->engine()->SubmitForPresent(s.resource,s.subresource);
    const HRESULT deferred=s.owner->take_deferred_error(EngineErrorPolicy::allow_out_of_memory);
    return FAILED(hr) ? hr : deferred;
}
// The BD-170 lines: bounded, on the debugger channel and the AMDGPU_WDDM_LOG sink. A failed Present and a failed
// rotation were silent before; the runtime then removed the device without a record.
void present_note(const char *text) {
    OutputDebugStringA(text);
    amdgpu_wddm_log::print("%s",text);
}
bool present_note_budget(std::atomic_uint &left) {
    unsigned count=left.load(std::memory_order_relaxed);
    while (count && !left.compare_exchange_weak(count,count-1,std::memory_order_relaxed)) {}
    return count!=0;
}
}
// UMD logging (umd-etw.h): after a rotation each runtime-surface resource holds the allocation of the next one. The
// rotation is complete when this runs, so no status of the log changes the answer of the DDI; a log without memory
// only misses the move. The table changes also with the provider off (umd-etw.h tells why); a swap chain of at most
// kInlineNodes buffers does this without a heap allocation.
void log_rotated_mappings(const DXGI_DDI_HRESOURCE *handles,UINT count) noexcept {
    auto *log=etw::process_allocation_log();
    if (!log) return;
    try {
        std::array<etw::AllocationMapping,etw::AllocationLog::kInlineNodes> inline_moved;
        std::vector<etw::AllocationMapping> heap_moved;
        etw::AllocationMapping *moved=inline_moved.data();
        if (count>inline_moved.size()) { heap_moved.resize(count); moved=heap_moved.data(); }
        UINT n=0;
        for (UINT i=0;i<count;++i) {
            const auto *r=reinterpret_cast<const DdiResource *>(handles[i]);
            if (r->runtime_surface) moved[n++]=runtime_surface_mapping(*r);
            else (void)log->unmap_resource(umd_etw_resource(*r));
        }
        if (n) (void)log->replace(moved,n);
    } catch (const std::bad_alloc &) {}
}
namespace {
struct RotationAlias {
    RuntimeImage image{};
    ID3D11Texture2D *texture=nullptr;
    D3D11_TEXTURE2D_DESC1 desc{};
    UINT sourceSlot=0;
};
bool surface_matches_target(const RuntimeSurface &surface,const D3D11_TEXTURE2D_DESC &dst) {
    constexpr UINT sharingFlags=D3D11_RESOURCE_MISC_SHARED|D3D11_RESOURCE_MISC_SHARED_NTHANDLE|
        D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    const UINT surfaceBind=surface.desc.BindFlags|(surface.form==SurfaceForm::linear ? D3D11_BIND_SHADER_RESOURCE : 0u);
    const UINT dstMisc=dst.MiscFlags&~sharingFlags;
    const UINT surfaceMisc=surface.desc.MiscFlags&~sharingFlags;
    return surface.desc.Format==dst.Format &&
        (surfaceBind&dst.BindFlags)==dst.BindFlags &&
        (surfaceMisc&dstMisc)==dstMisc;
}
HRESULT rotate_work(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *args) {
    if (!args) return E_INVALIDARG;
    auto *storage=reinterpret_cast<DdiDeviceHandle *>(args->hDevice);
    if (!storage || !storage->owner) return E_INVALIDARG;
    auto &owner=*storage->owner;
    RuntimeDomain::Scope scope(owner.runtime().domain);
    try {
        if (!owner.engine()) return E_FAIL;
        std::vector<bool> hadSurface;
        if (args->pResources && args->Resources) {
            hadSurface.resize(args->Resources,false);
            for (UINT i=0;i<args->Resources;++i) {
                const auto *r=reinterpret_cast<const DdiResource *>(args->pResources[i]);
                hadSurface[i]=r && r->runtime_surface!=nullptr;
            }
        }
        std::vector<RotationAlias> aliases;
        bool anyAlias=false;
        auto cleanupAliases=[&](bool waitEngine) {
            for (auto &a:aliases) {
                if (a.texture) {
                    if (waitEngine) (void)owner.engine()->WaitForResourceIdle(a.texture);
                    a.texture->Release();
                    a.texture=nullptr;
                }
                owner.destroy_surface_image(a.image);
            }
        };
        const HRESULT hr=rotate_present_resources(args->pResources,args->Resources,[&](ID3D11Resource *const *resources,UINT count) -> HRESULT {
            if (count<=1) return owner.engine()->RotateResourceIdentities(resources,count);
            aliases.assign(count,{});
            for (UINT i=0;i<count;++i) {
                const UINT src=(i+1)%count;
                const auto *dstRes=reinterpret_cast<const DdiResource *>(args->pResources[i]);
                const auto *srcRes=reinterpret_cast<const DdiResource *>(args->pResources[src]);
                if (!srcRes->runtime_surface) continue;
                const RuntimeSurface &surface=*srcRes->runtime_surface;
                if (dstRes->dimension!=D3D10DDIRESOURCE_TEXTURE2D) { cleanupAliases(false); return E_INVALIDARG; }
                D3D11_TEXTURE2D_DESC dstDesc{};
                static_cast<ID3D11Texture2D *>(dstRes->object)->GetDesc(&dstDesc);
                if (dstDesc.Width!=surface.desc.Width || dstDesc.Height!=surface.desc.Height ||
                    dstDesc.MipLevels!=surface.desc.MipLevels || dstDesc.ArraySize!=surface.desc.ArraySize ||
                    dstDesc.SampleDesc.Count!=surface.desc.SampleDesc.Count ||
                    dstDesc.SampleDesc.Quality!=surface.desc.SampleDesc.Quality) {
                    cleanupAliases(false);
                    return E_INVALIDARG;
                }
                if (surface_matches_target(surface,dstDesc)) continue;
                constexpr UINT sharingFlags=D3D11_RESOURCE_MISC_SHARED|D3D11_RESOURCE_MISC_SHARED_NTHANDLE|
                    D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
                if ((dstDesc.Usage!=D3D11_USAGE_DEFAULT && dstDesc.Usage!=D3D11_USAGE_IMMUTABLE) || dstDesc.CPUAccessFlags) {
                    cleanupAliases(false);
                    return E_INVALIDARG;
                }
                D3D11_TEXTURE2D_DESC1 targetDesc{dstDesc.Width,dstDesc.Height,dstDesc.MipLevels,dstDesc.ArraySize,
                    dstDesc.Format,dstDesc.SampleDesc,D3D11_USAGE_DEFAULT,dstDesc.BindFlags,0u,
                    dstDesc.MiscFlags&~sharingFlags,D3D11_TEXTURE_LAYOUT_UNDEFINED};
                HRESULT aliasHr=owner.alias_surface_image(surface,targetDesc,aliases[i].image,aliases[i].texture);
                if (FAILED(aliasHr)) { cleanupAliases(false); return aliasHr; }
                aliases[i].desc=targetDesc; aliases[i].sourceSlot=src;
                anyAlias=true;
            }
            if (!anyAlias) return owner.engine()->RotateResourceIdentities(resources,count);
            HRESULT waitHr=wait_present_idle(owner.bridge());
            if (FAILED(waitHr)) { cleanupAliases(false); return waitHr; }
            for (UINT i=0;i<count;++i) {
                if (!aliases[i].texture) continue;
                waitHr=owner.engine()->WaitForResourceIdle(resources[aliases[i].sourceSlot]);
                if (FAILED(waitHr)) { cleanupAliases(false); return waitHr; }
            }
            std::vector<ID3D11Resource *> expanded;
            expanded.reserve(size_t(count)*2);
            for (UINT i=0;i<count;++i) {
                expanded.push_back(resources[i]);
                if (aliases[i].texture) expanded.push_back(aliases[i].texture);
            }
            const HRESULT rotHr=owner.engine()->RotateResourceIdentities(expanded.data(),UINT(expanded.size()));
            if (rotHr!=S_OK) { cleanupAliases(true); return rotHr; }
            return S_OK;
        },&owner.runtime());
        if (hr==S_OK) {
            if (anyAlias) {
                // Swap aliased VkImage/VkDeviceMemory into each rotated RuntimeSurface, then
                // retire the temporary alias wrappers (which now hold the old VkImages) and destroy old images.
                std::vector<RuntimeImage> retired;
                retired.reserve(aliases.size());
                for (UINT i=0;i<args->Resources;++i) {
                    if (!aliases[i].texture) continue;
                    auto *r=reinterpret_cast<DdiResource *>(args->pResources[i]);
                    RuntimeSurface *surface=r->runtime_surface;
                    if (surface) {
                        if (surface->form==SurfaceForm::engine_layout) {
                            retired.push_back({surface->engine.image,surface->engine.memory});
                            surface->engine.image=aliases[i].image.image;
                            surface->engine.memory=aliases[i].image.memory;
                        } else {
                            retired.push_back(surface->texture.image);
                            surface->texture.image=aliases[i].image;
                        }
                        surface->desc=aliases[i].desc;
                    }
                    aliases[i].image={};
                }
                for (auto &a:aliases) {
                    if (a.texture) {
                        (void)owner.engine()->WaitForResourceIdle(a.texture);
                        a.texture->Release();
                        a.texture=nullptr;
                    }
                }
                for (auto &oldImage:retired) owner.destroy_surface_image(oldImage);
            }
#if BC250_DXVK_ENGINE_ABI_MINOR>=8
            for (UINT i=0;i<args->Resources;++i) {
                const auto *r=reinterpret_cast<const DdiResource *>(args->pResources[i]);
                const bool hasSurface=r->runtime_surface!=nullptr;
                if (hadSurface[i]!=hasSurface && r->object)
                    (void)owner.memory_log().track(r->object,hasSurface ? 0 : umd_etw_resource(*r));
            }
#endif
            log_rotated_mappings(args->pResources,args->Resources);
        }
        return ddi_device_status(hr);
    } catch (const std::bad_alloc &) { return E_OUTOFMEMORY; }
    catch (...) { return E_FAIL; }
}
HRESULT APIENTRY rotate(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *args) {
    const HRESULT result=rotate_work(args);
    static std::atomic_uint notes{8};
    if (FAILED(result) && present_note_budget(notes)) {
        char text[128];
        std::snprintf(text,sizeof(text),"BC250 BD-170: RotateResourceIdentities of %u resources returned %08X\n",
            args ? unsigned(args->Resources) : 0u,unsigned(result));
        present_note(text);
    }
    return result;
}
// BD-065: the shadow for this present, written by the engine from the buffer. A slot is written again only
// after the Present that read it has retired; a slot of another size or format is replaced. desc is the buffer's
// texture description. A multisampled buffer (BD-407) is resolved by the same Blt.
HRESULT write_present_shadow(DeviceOwner &owner,const DdiResource &source,UINT subresource,
    const D3D11_TEXTURE2D_DESC &desc,DXGI_FORMAT format,PresentShadowSlot *&out) {
    auto &shadows=owner.present_shadows();
    auto &slot=shadows.slots[shadows.next%2];
    HRESULT hr=S_OK;
    if (slot.surface && (slot.surface->desc.Width!=desc.Width || slot.surface->desc.Height!=desc.Height ||
        slot.surface->desc.Format!=format)) {
        // Closing waits for every Present to retire (close_runtime_texture), as a resize may.
        hr=owner.close_surface(*slot.surface);
        if (hr!=S_OK) return FAILED(hr) ? hr : E_FAIL;
        slot={};
    }
    if (!slot.surface) {
        RuntimeSurfaceRequest request{}; D3D11_TEXTURE2D_DESC1 texture{};
        hr=present_shadow_request(desc.Width,desc.Height,format,request,texture);
        if (FAILED(hr)) return hr;
        RuntimeSurface *surface=nullptr;
        hr=owner.begin_surface(request,texture,surface);
        if (SUCCEEDED(hr)) hr=owner.wait_surface(*surface);
        if (hr!=S_OK) {
            if (surface) owner.release_surface_handle(*surface);
            return FAILED(hr) ? hr : E_FAIL;
        }
        slot.surface=surface; slot.retire=0;
        // A witness that the blt-model path is in use: one line per new shadow, bounded.
        static std::atomic_uint created{0};
        if (created.fetch_add(1,std::memory_order_relaxed)<4) {
            char text[160];
            std::snprintf(text,sizeof(text),"BC250 BD-065: Present shadow %ux%u format %u for buffer format %u\n",
                desc.Width,desc.Height,unsigned(format),unsigned(desc.Format));
            present_note(text);
        }
    } else {
        hr=wait_present_value(owner.bridge(),slot.retire);
        if (FAILED(hr)) return hr;
    }
    BC250_DXVK_BLT blt{};
    blt.Destination=slot.surface->texture.texture; blt.DestinationSubresource=0;
    blt.DestinationRect={0,0,LONG(desc.Width),LONG(desc.Height)};
    blt.Source=source.object; blt.SourceSubresource=subresource;
    blt.Flags=BC250_DXVK_BLT_CONVERT|(desc.SampleDesc.Count>1 ? BC250_DXVK_BLT_RESOLVE : 0u);
    blt.Rotation=DXGI_DDI_MODE_ROTATION_IDENTITY;
    hr=owner.engine()->Blt(&blt);
    if (FAILED(hr)) return hr;
    out=&slot; return S_OK;
}
D3DDDI_VIDEO_PRESENT_SOURCE_ID present_vblank_source(const DdiResource *source,
                                                     const DdiResource *destination) noexcept {
    if (source && source->runtime_surface &&
        source->runtime_surface->vidpn_source!=BC250_VIDPN_SOURCE_UNINITIALIZED)
        return source->runtime_surface->vidpn_source;
    if (destination && destination->runtime_surface &&
        destination->runtime_surface->vidpn_source!=BC250_VIDPN_SOURCE_UNINITIALIZED)
        return destination->runtime_surface->vidpn_source;
    return BC250_VIDPN_SOURCE_UNINITIALIZED;
}
// What one Present did, for present_ddi_status and the BD-170 lines.
// BD-283: `refusal` names the check of present_work that refused the Present before any work, for the removal line.
struct PresentOutcome { HRESULT callback=S_OK; PresentSyncOverride sync{}; char step=0; const char *refusal="-"; };
HRESULT present_work(DXGI_DDI_ARG_PRESENT *args,bool multi_surface_batch,PresentOutcome &outcome) {
    if (!args) { outcome.refusal="no-arguments"; return E_INVALIDARG; }
    auto *storage=reinterpret_cast<DdiDeviceHandle *>(args->hDevice);
    if (!storage || !storage->owner) { outcome.refusal="no-device"; return E_INVALIDARG; }
    auto &owner=*storage->owner;
    RuntimeDomain::Scope scope(owner.runtime().domain);
    try {
        if (!owner.engine()) { outcome.refusal="no-engine"; return E_FAIL; }
        auto *source=reinterpret_cast<DdiResource *>(args->hSurfaceToPresent);
        auto *destination=reinterpret_cast<DdiResource *>(args->hDstResource);
        // Only an importer may establish the allocation/subresource identity.
        // Ordinary engine-owned resources cannot be presented via this callback. The one exception is a
        // multisampled blt-model buffer (BD-407): it has no allocation, and its Present resolves into a shadow.
        const bool resolve=source && source->resolve_on_present;
        if (!source || !source->object || (!resolve && !source->present_allocation) ||
            source->present_subresource!=args->SrcSubResourceIndex) {
            outcome.refusal=!source ? "no-source" : !source->object ? "source-without-object" :
                !source->present_allocation ? "source-not-a-runtime-surface" : "source-subresource";
            return E_INVALIDARG;
        }
        if (destination && (!destination->object || !destination->present_allocation ||
            destination->present_subresource!=args->DstSubResourceIndex)) {
            outcome.refusal=!destination->object ? "destination-without-object" :
                !destination->present_allocation ? "destination-not-a-runtime-surface" : "destination-subresource";
            return E_INVALIDARG;
        }
        Submission submission{&owner,source->object,args->SrcSubResourceIndex};
        D3DKMT_HANDLE presented=source->present_allocation;
        PresentShadowSlot *shadow=nullptr;
        const DXGI_FORMAT destinationFormat=destination && destination->runtime_surface ?
            destination->runtime_surface->desc.Format : DXGI_FORMAT_UNKNOWN;
        D3D11_TEXTURE2D_DESC buffer{};
        DXGI_FORMAT shadowFormat=DXGI_FORMAT_UNKNOWN;
        if (resolve) {
            static_cast<ID3D11Texture2D *>(source->object)->GetDesc(&buffer);
            shadowFormat=present_resolve_format(args->Flags,destination!=nullptr,destinationFormat,buffer.Format);
            if (shadowFormat==DXGI_FORMAT_UNKNOWN) { outcome.refusal="multisampled-source"; return E_INVALIDARG; }
        } else if (source->runtime_surface) {
            const auto &d=source->runtime_surface->desc;
            buffer={d.Width,d.Height,d.MipLevels,d.ArraySize,d.Format,d.SampleDesc,d.Usage,d.BindFlags,d.CPUAccessFlags,
                d.MiscFlags};
            shadowFormat=present_shadow_format(args->Flags,destination!=nullptr,destinationFormat,
                source->blt_model_buffer,d.Format);
        }
        if (shadowFormat!=DXGI_FORMAT_UNKNOWN) {
            HRESULT hr=write_present_shadow(owner,*source,args->SrcSubResourceIndex,buffer,shadowFormat,shadow);
            if (ddi_device_status(hr)==D3DDDIERR_DEVICEREMOVED) return D3DDDIERR_DEVICEREMOVED;
            if (SUCCEEDED(hr)) {
                presented=shadow->surface->allocation.allocation;
                submission.resource=shadow->surface->texture.texture; submission.subresource=0;
            } else if (resolve) {
                // A multisampled buffer has no allocation to present in place of the shadow.
                outcome.refusal="resolve-shadow";
                return hr;
            } else {
                // The buffer is presented as before (the kernel driver drops it); the game keeps running.
                static std::atomic_uint reports{0};
                if (reports.fetch_add(1,std::memory_order_relaxed)<4) {
                    char text[160];
                    std::snprintf(text,sizeof(text),"BC250 BD-065: Present shadow failed hr=%08X format=%u width=%u height=%u\n",
                        unsigned(hr),unsigned(shadowFormat),source->runtime_surface->desc.Width,source->runtime_surface->desc.Height);
                    present_note(text);
                }
                shadow=nullptr;
            }
        }
        // The per-application settings (docs/design/per-app-graphics-settings.md): VSync as the sync interval
        // override of this Present, then MaxFrameLatency and FrameRateLimit once it is queued.
        // The desktop compositor (dwm.exe) bypasses all overrides and pacing.
        namespace as=amdgpu_wddm::app_settings;
        const bool compositor=as::is_compositor_process();
        const as::Settings emptySettings{};
        const as::Settings &settings=compositor ? emptySettings : as::process_settings();
        const as::SyncOverride vsync=compositor ? as::SyncOverride{false,0u} : as::sync_override(settings);
        // BD-099: the whole override goes to the runtime where the runtime reads the whole structure.
        const bool fullCallback=owner.full_present_callback();
        const as::SyncOverride passed=as::d3d11_runtime_override(vsync,fullCallback);
        PresentSyncOverride sync{};
        sync.valid=passed.valid;
        sync.interval=passed.interval ? DXGI_DDI_FLIP_INTERVAL_ONE : DXGI_DDI_FLIP_INTERVAL_IMMEDIATE;
        outcome.sync=sync;
        // Track per-allocation present hazard only for single-surface non-Blt presents of
        // device-owned scan-out primaries (imported into hosted RADV with BC250_HOST_IMPORT_PRIMARY
        // so any subsequent GPU write to this allocation appears in D3DKMT_SUBMITCOMMAND::WrittenPrimaries).
        // Blt, destination, shadow, resolve, multi-surface batch, opened and non-scanout presents
        // stay on the conservative barrier path.
        const bool tracked_primary=!multi_surface_batch && !destination && !shadow && !resolve &&
            !args->Flags.Blt && source->runtime_surface && source->runtime_surface->scanout &&
            !source->runtime_surface->opened;
        const HRESULT hr=present_runtime(owner.bridge(),presented,
            destination ? destination->present_allocation : 0,args->pDXGIContext,submit,&submission,sync,
            &outcome.callback,&outcome.step,tracked_primary);
        if (shadow && SUCCEEDED(hr)) {
            // This Present reads the slot; the next write of it waits for this value.
            shadow->retire=owner.bridge().present_value;
            owner.present_shadows().next^=1u;
        }
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
        // BD-253, lab flavour: a few Presents of the process with what each one read and wrote. After the Present
        // fence the kernel driver's copy is done, so the destination texels are what the copy wrote.
        static std::atomic_uint presents{0};
        unsigned index=0;
        if (probe_due(presents,index)) {
            char buffer[64]="-",shown[64]="-",target[64]="-";
            if (SUCCEEDED(hr) && SUCCEEDED(wait_present_value(owner.bridge(),owner.bridge().present_value))) {
                probe_texels(owner,source->object,args->SrcSubResourceIndex,buffer,sizeof(buffer));
                if (shadow) probe_texels(owner,submission.resource,0,shown,sizeof(shown));
                if (destination) probe_texels(owner,destination->object,args->DstSubResourceIndex,target,sizeof(target));
            }
            unsigned sf,sw,sh,df,dw,dh;
            probe_shape(source,sf,sw,sh); probe_shape(destination,df,dw,dh);
            char text[640];
            std::snprintf(text,sizeof(text),"BC250 BD-253: Present #%u flags=%08X interval=%u src=%u fmt=%u %ux%u "
                "blt-model=%u dst=%u fmt=%u %ux%u shadow=%u presented=%u step=%c callback=%08X hr=%08X texels: buffer %s "
                "shadow %s destination %s thread=%lu\n",index,unsigned(args->Flags.Value),unsigned(args->FlipInterval),
                unsigned(source->present_allocation),sf,sw,sh,unsigned(source->blt_model_buffer),
                destination ? unsigned(destination->present_allocation) : 0u,df,dw,dh,unsigned(shadowFormat),
                unsigned(presented),outcome.step ? outcome.step : '-',unsigned(outcome.callback),unsigned(hr),
                buffer,shown,target,(unsigned long)GetCurrentThreadId());
            present_note(text);
        }
#endif
        if (SUCCEEDED(hr) && !compositor) {
            // At most N Presents queued ahead of the GPU: wait for the one N back to retire, as DXVK's own
            // swap chain does for its frame latency. Only a lost device makes this Present fail.
            const UINT64 latency=as::max_frame_latency(settings);
            auto &bridge=owner.bridge();
            if (latency && bridge.present_value>latency) {
                const HRESULT waited=wait_present_value(bridge,bridge.present_value-latency);
                if (FAILED(waited) && ddi_device_status(waited)==D3DDDIERR_DEVICEREMOVED) return D3DDDIERR_DEVICEREMOVED;
            }
            // BD-099: on the old present callback VSync 1 does not reach the runtime (d3d11_runtime_override,
            // vblank-pacer.h). The shell then waits here for the vertical blanks that the application's interval does
            // not give. On the whole callback the runtime paces the frame, and extra_vblanks gives 0.
            owner.vblank_pacer().wait(as::extra_vblanks(vsync,unsigned(args->FlipInterval),fullCallback),
                                      present_vblank_source(source,destination));
            owner.frame_limiter().frame(as::frame_rate_limit(settings));
        }
        return ddi_device_status(hr);
    } catch (const std::bad_alloc &) { return E_OUTOFMEMORY; }
    catch (...) { return E_FAIL; }
}
HRESULT present_entry(DXGI_DDI_ARG_PRESENT *args,bool multi_surface_batch) {
    PresentOutcome outcome;
    const HRESULT result=present_work(args,multi_surface_batch,outcome);
    // BD-253: the switch "present-status-off" returns the entry's own result as before, for a lab comparison.
    static const bool legacy=d3d11_experiment_off("present-status");
    const HRESULT status=legacy ? result : present_ddi_status(result,outcome.callback);
    // One line for each Present that removes the device, in both flavours: an ordinary error report. The lab flavour
    // (BD-167) also writes one for each other failed Present (a refused callback, which the runtime maps) and for the
    // first flips of the process. The line: what the runtime asked for (flags, interval, a destination), what the
    // shell passed on (override), the step that ended the present, the callback's status, the entry's own result and
    // what it returns.
    static std::atomic_uint losses{16};
    const bool lost=status==D3DDDIERR_DEVICEREMOVED;
    bool note=lost && present_note_budget(losses);
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    static std::atomic_uint failures{16},flips{6};
    const bool failed=!lost && (FAILED(result) || FAILED(outcome.callback) || status!=result);
    if (!note) note=(failed && present_note_budget(failures)) || (args && args->Flags.Flip && present_note_budget(flips));
#endif
    if (note) {
        char text[320];
        std::snprintf(text,sizeof(text),"BC250 BD-170: Present flags=%08X interval=%u dst=%u override=%u/%u step=%c "
            "refusal=%s callback=%08X result=%08X returns %08X%s\n",args ? unsigned(args->Flags.Value) : 0u,
            args ? unsigned(args->FlipInterval) : 0u,unsigned(args && args->hDstResource),
            unsigned(outcome.sync.valid),unsigned(outcome.sync.interval),outcome.step ? outcome.step : '-',
            outcome.refusal,unsigned(outcome.callback),unsigned(result),unsigned(status),
            present_callback_refused(result,outcome.callback) ? " (callback refused: the runtime maps the status)" : "");
        present_note(text);
    }
    return status;
}
}
HRESULT present_ddi(DXGI_DDI_ARG_PRESENT *args,bool multi_surface_batch) {
    return present_entry(args,multi_surface_batch);
}
namespace {
HRESULT APIENTRY present(DXGI_DDI_ARG_PRESENT *args) { return present_entry(args,false); }
template<typename Plane>
HRESULT present_mpo_work(DXGI_DDI_HDEVICE hDevice,void *dxgiContext,UINT planeCount,
                         const Plane *planes,bool allowV1Callback) {
    HRESULT callbackHr=S_OK;
    char step=0;
    HRESULT hr=S_OK;
    auto *storage=reinterpret_cast<DdiDeviceHandle *>(hDevice);
    if (!hDevice || !planeCount || planeCount>DXGI_DDI_MAX_MULTIPLANE_OVERLAY_ALLOCATIONS || !planes ||
        !storage || !storage->owner) {
        hr=E_INVALIDARG;
    } else {
        auto &owner=*storage->owner;
        RuntimeDomain::Scope scope(owner.runtime().domain);
        try {
            if (!owner.engine()) {
                hr=E_FAIL;
            } else {
                MultiplaneOverlayPlane resolved[DXGI_DDI_MAX_MULTIPLANE_OVERLAY_ALLOCATIONS]{};
                ID3D11Resource *flushResource=nullptr;
                UINT flushSubresource=0;
                for (UINT i=0;i<planeCount;++i) {
                    if (!planes[i].Enabled) continue;
                    auto *src=reinterpret_cast<DdiResource *>(planes[i].hResource);
                    if (!src || !src->object || !src->present_allocation ||
                        src->present_subresource!=planes[i].SubResourceIndex) {
                        hr=E_INVALIDARG;
                        break;
                    }
                    resolved[i]={true,src->present_allocation,planes[i].SubResourceIndex};
                    if (!flushResource) {
                        flushResource=src->object;
                        flushSubresource=planes[i].SubResourceIndex;
                    }
                }
                if (SUCCEEDED(hr)) {
                    Submission submission{&owner,flushResource,flushSubresource};
                    hr=present_multiplane_overlay_runtime(owner.bridge(),resolved,planeCount,dxgiContext,
                        submit,&submission,allowV1Callback && owner.full_present_callback(),&callbackHr,&step);
                }
            }
        } catch (const std::bad_alloc &) { hr=E_OUTOFMEMORY; }
        catch (...) { hr=E_FAIL; }
    }
    const HRESULT status=present_ddi_status(hr,callbackHr);
    static std::atomic_uint losses{16};
    const bool lost=status==D3DDDIERR_DEVICEREMOVED;
    bool note=lost && present_note_budget(losses);
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    static std::atomic_uint failures{16};
    const bool failed=!lost && (FAILED(hr) || FAILED(callbackHr) || status!=hr);
    if (!note) note=failed && present_note_budget(failures);
#endif
    if (note) {
        char text[320];
        std::snprintf(text,sizeof(text),"BC250 BD-170: PresentMPO planeCount=%u allowV1Callback=%u step=%c "
            "callbackHr=%08X hr=%08X status=%08X%s\n",planeCount,unsigned(allowV1Callback),step ? step : '-',
            unsigned(callbackHr),unsigned(hr),unsigned(status),
            present_callback_refused(hr,callbackHr) ? " (callback refused: the runtime maps the status)" : "");
        present_note(text);
    }
    return status;
}
}
HRESULT APIENTRY present_multiplane_overlay(DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY *args) {
    if (!args) return present_mpo_work<DXGI_DDI_PRESENT_MULTIPLANE_OVERLAY>(0,nullptr,0,nullptr,false);
    return present_mpo_work(args->hDevice,args->pDXGIContext,args->PresentPlaneCount,args->pPresentPlanes,false);
}
HRESULT APIENTRY present_multiplane_overlay1(DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY1 *args) {
    if (!args) return present_mpo_work<DXGI_DDI_PRESENT_MULTIPLANE_OVERLAY1>(0,nullptr,0,nullptr,false);
    return present_mpo_work(args->hDevice,args->pDXGIContext,args->PresentPlaneCount,args->pPresentPlanes,false);
}
HRESULT APIENTRY present_multiplane_overlay_1_6_1(DXGI1_6_1_DDI_ARG_PRESENTMULTIPLANEOVERLAY *args) {
    if (!args) return present_mpo_work<DXGI_DDI_PRESENT_MULTIPLANE_OVERLAY1>(0,nullptr,0,nullptr,true);
    return present_mpo_work(args->hDevice,args->pDXGIContext,args->PresentPlaneCount,args->pPresentPlanes,true);
}
void install_present_ddi(DXGI1_2_DDI_BASE_FUNCTIONS &t) { t.pfnPresent=present; t.pfnRotateResourceIdentities=rotate; }
}
