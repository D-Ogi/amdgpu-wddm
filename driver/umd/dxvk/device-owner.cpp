// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "device-owner.h"
#include "ddi-negotiation.h"
#include <algorithm>
#include <cstring>
namespace bc250::umd {
namespace {
void module_anchor() {}
#if BC250_DXVK_ENGINE_ABI_MINOR>=7
// BD-327, engine ABI 1.7: Services.WorkerScope. shell is the RuntimeDevice of this owner (initialize).
void APIENTRY engine_worker_scope(void *shell,BOOL enter) {
    EngineWorkerGate::bind(enter && shell ? &static_cast<RuntimeDevice *>(shell)->workers : nullptr);
}
#endif
#if BC250_DXVK_ENGINE_ABI_MINOR>=8
// BD-373, engine ABI 1.8: Services.ResolveMemory and Services.MemoryEvents. shell is the RuntimeDevice of this owner.
UINT64 APIENTRY engine_resolve_memory(void *shell,VkDeviceMemory memory,UINT64 *bytes) {
    const EngineMemoryLog *log=shell ? static_cast<RuntimeDevice *>(shell)->memory_log : nullptr;
    if (!log) { if (bytes) *bytes=0; return 0; }
    return log->resolve(memory,bytes);
}
void APIENTRY engine_memory_events(void *shell,const BC250_DXVK_MEMORY_EVENT *events,UINT32 count) {
    const EngineMemoryLog *log=shell ? static_cast<RuntimeDevice *>(shell)->memory_log : nullptr;
    if (log) log->events(events,count);
}
#endif
}
HRESULT DeviceOwner::retain_code_modules(const void *engineEntry,const void *icdEntry) {
    if (!runtime_.domain.entered() || retained_module_count()) return E_UNEXPECTED;
    if (!engineEntry || !icdEntry) return E_INVALIDARG;
    const void *entries[]={reinterpret_cast<const void *>(&module_anchor),engineEntry,icdEntry};
    for (unsigned i=0;i<3;++i) {
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(entries[i]),&modules_[i])) {
            // Keep any acquired references until close, including on failure.
            return HRESULT_FROM_WIN32(GetLastError());
        }
    }
    return S_OK;
}
HRESULT DeviceOwner::initialize(const D3D10DDIARG_CREATEDEVICE &args, UINT64 luid,
    PFN_vkGetInstanceProcAddr get, const BC250_DXVK_ENGINE_FUNCS &funcs,
    D3D_FEATURE_LEVEL level, const BC250_DXVK_SHELL_SERVICES &services, UINT32 policy_flags,
    const char *configOverrides) {
    step_="arguments";
    if (!runtime_.domain.entered() || initialized_ || closing_ || has_live_objects())
        return E_UNEXPECTED;
    // BD-327: the close before this one, if any, succeeded and joined the workers of its engine.
    runtime_.workers.reopen();
    if (!args.pKTCallbacks || !args.pUMCallbacks || !args.DXGIBaseDDI.pDXGIBaseCallbacks || !args.hRTDevice.handle)
        return E_INVALIDARG;
    if (!args.pKTCallbacks->pfnCreateContextVirtualCb || !args.pKTCallbacks->pfnDestroyContextCb ||
        !args.pKTCallbacks->pfnDestroySynchronizationObjectCb || !args.pUMCallbacks->pfnSetErrorCb)
        return E_NOTIMPL;
    runtime_.hDevice=reinterpret_cast<HANDLE>(args.hRTDevice.handle);
    runtime_.hRTCoreLayer=args.hRTCoreLayer;
    runtime_.KTCallbacks=*args.pKTCallbacks;
    // BD-372: pfnOfferAllocations2Cb and pfnReclaimAllocations3Cb are members from interface WDDM 2.1.1 and 2.1.2 on
    // (d3dumddi.h). Of the interfaces this shell takes (kDdiInterfaces), the WDDM 2.2 one and every later one have
    // OfferResources1, the entry that asks for a decommit. A device below WDDM 2.2 does not read them, so its offers
    // and reclaims stay as they were.
    DdiLevel ddi=DdiLevel::d3d11_1;
    if (!level_of(args.Interface,args.Version,ddi) || ddi<DdiLevel::wddm2_2) {
        runtime_.KTCallbacks.pfnOfferAllocations2Cb=nullptr;
        runtime_.KTCallbacks.pfnReclaimAllocations3Cb=nullptr;
    }
    runtime_.UMCallbacks=*args.pUMCallbacks;
    runtime_.DXGICallbacks=args.DXGIBaseDDI.pDXGIBaseCallbacks;
    // BD-099: the runtime's own rule for the size of DXGIDDICB_PRESENT that it copies, from the WDK header,
    // on the interface and version this device negotiated. It decides where the per-application VSync acts:
    // in the runtime, through the override field, or in this shell, through vertical-blank waits.
    full_present_callback_=IS_DXGI1_6_1_BASE_FUNCTIONS(args.Interface,args.Version);
    step_="present-context";
    D3DDDICB_CREATECONTEXTVIRTUAL create{}; create.EngineAffinity=1;
    HRESULT hr=runtime_.KTCallbacks.pfnCreateContextVirtualCb(runtime_.hDevice,&create);
    if (FAILED(hr)) return hr;
    runtime_.present_context=create.hContext;
    if (!runtime_.present_context) return E_FAIL;
    vblank_pacer_.set_luid(luid);
    auto host=host_descriptor(bridge_,luid);
    step_="modules";
    hr=retain_code_modules(reinterpret_cast<const void *>(funcs.CreateDevice),reinterpret_cast<const void *>(get));
    bool kernel_progress=true;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    kernel_progress=GetEnvironmentVariableA("BC250_PROGRESS_FENCE",nullptr,0)==0;
#endif
    if (SUCCEEDED(hr)) {
        step_="instance";
        hr=instance_.open(get,host,policy_flags,VK_API_VERSION_1_3,0,nullptr,kernel_progress);
    }
    // BD-327: the engine's services of this device. Shell is the runtime device, which the engine passes back to
    // Log and WorkerScope; the pipeline workers of an engine of ABI 1.7 or later bind to its gate.
    BC250_DXVK_SHELL_SERVICES own=services;
    own.Shell=&runtime_;
#if BC250_DXVK_ENGINE_ABI_MINOR>=7
    own.WorkerScope=engine_worker_scope;
#endif
#if BC250_DXVK_ENGINE_ABI_MINOR>=8
    own.ResolveMemory=engine_resolve_memory;
    own.MemoryEvents=engine_memory_events;
    runtime_.memory_log=&memory_log_;
#endif
    if (SUCCEEDED(hr)) { step_="session"; hr=session_.open(funcs,instance_.info(),level,own,configOverrides); }
    if (SUCCEEDED(hr)) {
        step_="engine";
        hr=session_.engine()->QueryInterface(__uuidof(IBc250DxvkDevice4),reinterpret_cast<void **>(&engine4_));
        if (SUCCEEDED(hr) && !engine4_) hr=E_NOINTERFACE;
    }
    if (SUCCEEDED(hr)) {
        // BD-309: optional. An engine below ABI 1.6 or an ICD without the query keeps engine resources as offer hints.
        IBc250DxvkDevice5 *engine5=nullptr;
        if (SUCCEEDED(session_.engine()->QueryInterface(__uuidof(IBc250DxvkDevice5),reinterpret_cast<void **>(&engine5))))
            offer_path_.engine=engine5;
        offer_path_.query=reinterpret_cast<PFN_bc250GetMemoryAllocation>(get(VK_NULL_HANDLE,kMemoryAllocationQueryName));
        offer_path_.device=session_.device();
#if BC250_DXVK_ENGINE_ABI_MINOR>=11
        // BD-593: optional. An engine below ABI 1.11 has no IBc250DxvkDevice8, and a SetShaderWithIfaces entry
        // with interfaces then has nothing to call: it refuses the call per its page instead of removing the
        // device (ddi-shader.cpp).
        session_.engine()->QueryInterface(__uuidof(IBc250DxvkDevice8),reinterpret_cast<void **>(&engine8_));
#endif
#if BC250_DXVK_ENGINE_ABI_MINOR>=8
        // BD-373: optional. An engine below ABI 1.8 has no IBc250DxvkDevice6, and its resources are not logged; a
        // process without the provider's log (no memory for it) logs nothing either.
        IBc250DxvkDevice6 *engine6=nullptr;
        if (SUCCEEDED(session_.engine()->QueryInterface(__uuidof(IBc250DxvkDevice6),reinterpret_cast<void **>(&engine6)))) {
            memory_log_.bind(offer_path_.query,offer_path_.device);
            memory_log_.start(engine6,etw::process_allocation_log());
            engine6->Release();
        }
#endif
    }
    if (SUCCEEDED(hr)) {
        hr=session_.engine()->GetD3D11Device(__uuidof(ID3D11Device5),reinterpret_cast<void **>(&device_));
        if (SUCCEEDED(hr) && !device_) hr=E_FAIL;
        if (SUCCEEDED(hr)) {
            uav_limit_=device_->GetFeatureLevel()>=D3D_FEATURE_LEVEL_11_1
                ? D3D11_1_UAV_SLOT_COUNT : D3D11_PS_CS_UAV_REGISTER_COUNT;
        }
    }
    if (SUCCEEDED(hr)) {
        hr=session_.engine()->GetImmediateContext(__uuidof(ID3D11DeviceContext4),reinterpret_cast<void **>(&context_));
        if (SUCCEEDED(hr) && !context_) hr=E_FAIL;
    }
    if (FAILED(hr)) {
        // close() names its own steps; the failed step of initialize is the one to report.
        const char *failed=step_;
        close(); step_=failed; return hr;
    }
    step_="none";
    initialized_=true;
    return S_OK;
}
HRESULT DeviceOwner::take_deferred_error(EngineErrorPolicy policy) {
    if (!runtime_.domain.entered() || !engine4_) return E_UNEXPECTED;
    const HRESULT hr=errors_.poll([&]() { return engine4_->TakeDeferredError(); },policy);
    if (hr==DXGI_ERROR_DEVICE_REMOVED) latch_device_lost(bridge_);
    return hr;
}
HRESULT DeviceOwner::prepare_surface_import() {
    if (!runtime_.domain.entered() || closing_ || !initialized_ || !session_.device() || !engine()) return E_UNEXPECTED;
    if (!surface_vk_.create) {
        const auto &instance=instance_.info();
        auto gdpa=reinterpret_cast<PFN_vkGetDeviceProcAddr>(instance.GetInstanceProcAddr(instance.Instance,"vkGetDeviceProcAddr"));
        auto memory=reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(instance.GetInstanceProcAddr(instance.Instance,"vkGetPhysicalDeviceMemoryProperties"));
        if (!gdpa || !memory) return E_NOTIMPL;
        RuntimeImageDispatch vk{};
#define LOAD(field,type,name) vk.field=reinterpret_cast<type>(gdpa(session_.device(),name)); if (!vk.field) return E_NOTIMPL
        LOAD(create,PFN_vkCreateImage,"vkCreateImage");
        LOAD(destroy,PFN_vkDestroyImage,"vkDestroyImage");
        LOAD(layout,PFN_vkGetImageSubresourceLayout,"vkGetImageSubresourceLayout");
        LOAD(memory.requirements,PFN_vkGetImageMemoryRequirements,"vkGetImageMemoryRequirements");
        LOAD(memory.allocate,PFN_vkAllocateMemory,"vkAllocateMemory");
        LOAD(memory.bind,PFN_vkBindImageMemory,"vkBindImageMemory");
        LOAD(memory.free,PFN_vkFreeMemory,"vkFreeMemory");
#undef LOAD
        // BD-373 step 3: the buffers of the ENGINE LAYOUT form and the device's layout identity. Optional: without them
        // that form is refused and every other surface is as before.
        EngineResourceVulkan resource{};
        resource.image=&surface_vk_;
        resource.create_buffer=reinterpret_cast<PFN_vkCreateBuffer>(gdpa(session_.device(),"vkCreateBuffer"));
        resource.destroy_buffer=reinterpret_cast<PFN_vkDestroyBuffer>(gdpa(session_.device(),"vkDestroyBuffer"));
        resource.buffer_requirements=reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(gdpa(session_.device(),"vkGetBufferMemoryRequirements"));
        resource.bind_buffer=reinterpret_cast<PFN_vkBindBufferMemory>(gdpa(session_.device(),"vkBindBufferMemory"));
        resource.image_format=reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
            instance.GetInstanceProcAddr(instance.Instance,"vkGetPhysicalDeviceImageFormatProperties"));
        resource.physical=instance.PhysicalDevice;
        auto properties2=reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
            instance.GetInstanceProcAddr(instance.Instance,"vkGetPhysicalDeviceProperties2"));
        if (properties2) {
            VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
            VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
            props.pNext=&id;
            properties2(instance.PhysicalDevice,&props);
            std::memcpy(resource.identity.driver,id.driverUUID,16);
            std::memcpy(resource.identity.device,id.deviceUUID,16);
            resource.identity.valid=true;
        }
        memory(instance.PhysicalDevice,&surface_memory_);
        surface_vk_=vk;
        surface_resource_vk_=resource;
    }
    return ensure_paging_queue();
}
EngineResourceDispatch DeviceOwner::resource_dispatch() {
    EngineResourceDispatch d{};
    d.vk=surface_resource_vk_;
    if (engine()) d.engine=engine_resource_engine(*engine());
    return d;
}
HRESULT DeviceOwner::ensure_paging_queue() {
    if (!runtime_.domain.entered() || closing_) return E_UNEXPECTED;
    if (!surface_queue_.queue && !surface_queue_.sync && !surface_queue_.cpu)
        return create_surface_paging_queue(runtime_,surface_queue_);
    return surface_queue_.queue && surface_queue_.sync && surface_queue_.cpu ? S_OK : E_UNEXPECTED;
}
bool DeviceOwner::owns_surface(const RuntimeSurface &surface) const {
    for (const auto &p:surfaces_) if (p.get()==&surface) return true;
    return false;
}
HRESULT DeviceOwner::begin_surface(const RuntimeSurfaceRequest &request,const D3D11_TEXTURE2D_DESC1 &desc,RuntimeSurface *&out) {
    if (out) return E_UNEXPECTED;
    HRESULT hr=prepare_surface_import();
    if (FAILED(hr)) return hr;
    auto pending=std::make_unique<RuntimeSurface>();
    // Register before callbacks: allocation failure cannot orphan ownership.
    surfaces_.push_back(std::move(pending));
    out=surfaces_.back().get();
    auto importer=texture_import_dispatch(*engine());
    const RuntimeSurfacePreparation prepare{session_.device(),&surface_vk_,&importer};
    return begin_runtime_surface(runtime_,surface_queue_,request,desc,*out,&prepare);
}
HRESULT DeviceOwner::adopt_surface(RuntimeSurfaceAllocation &allocation,const BC250_WDDM_ALLOCATION_PRIVATE &metadata,
    const D3D11_TEXTURE2D_DESC1 &desc,RuntimeSurface *&out,const BC250_WDDM_NV12_PRIVATE *nv12,bool crossAdapter,
    const BC250_SURFACE_RESOURCE_PRIVATE *resourceRecord,bool bareOpen) {
    if (out) return E_UNEXPECTED;
    HRESULT hr=prepare_surface_import();
    if (FAILED(hr)) return hr;
    auto pending=std::make_unique<RuntimeSurface>();
    surfaces_.push_back(std::move(pending)); out=surfaces_.back().get();
    auto importer=texture_import_dispatch(*engine());
    const RuntimeSurfacePreparation prepare{session_.device(),&surface_vk_,&importer};
    return adopt_runtime_surface(runtime_,surface_queue_,allocation,metadata,desc,*out,nv12,&prepare,crossAdapter,
        resourceRecord,bareOpen);
}
HRESULT DeviceOwner::begin_engine_surface(HANDLE runtimeResource,const EngineResourceDesc &desc,RuntimeSurface *&out,
    const char **why) {
    if (out) return E_UNEXPECTED;
    HRESULT hr=prepare_surface_import();
    if (FAILED(hr)) return hr;
    surfaces_.push_back(std::make_unique<RuntimeSurface>()); out=surfaces_.back().get();
    auto importer=texture_import_dispatch(*engine());
    const auto resource=resource_dispatch();
    const RuntimeSurfacePreparation prepare{session_.device(),&surface_vk_,&importer,&resource};
    return bc250::umd::begin_engine_surface(runtime_,surface_queue_,runtimeResource,desc,*out,prepare,why);
}
HRESULT DeviceOwner::adopt_engine_surface(RuntimeSurfaceAllocation &allocation,const BC250_SHARED_RESOURCE &record,
    const void *blob,UINT blobBytes,RuntimeSurface *&out,const char **why) {
    if (out) return E_UNEXPECTED;
    HRESULT hr=prepare_surface_import();
    if (FAILED(hr)) return hr;
    surfaces_.push_back(std::make_unique<RuntimeSurface>()); out=surfaces_.back().get();
    auto importer=texture_import_dispatch(*engine());
    const auto resource=resource_dispatch();
    const RuntimeSurfacePreparation prepare{session_.device(),&surface_vk_,&importer,&resource};
    return bc250::umd::adopt_engine_surface(runtime_,surface_queue_,allocation,record,blob,blobBytes,*out,prepare,why);
}
HRESULT DeviceOwner::finish_surface(RuntimeSurface &surface) {
    if (!runtime_.domain.entered() || closing_ || !owns_surface(surface) || !engine()) return E_INVALIDARG;
    const auto resource=resource_dispatch();
    return finish_runtime_surface(session_.device(),surface_vk_,texture_import_dispatch(*engine()),surface_memory_,surface,
        &resource);
}
HRESULT DeviceOwner::wait_surface(RuntimeSurface &surface) {
    if (!runtime_.domain.entered() || closing_ || !owns_surface(surface)) return E_INVALIDARG;
    HRESULT hr=wait_surface_paging(runtime_,surface.queue,surface.mapping);
    if (hr==S_OK) hr=finish_surface(surface);
    if (hr==D3DDDIERR_DEVICEREMOVED) latch_device_lost(bridge_);
    return hr;
}
HRESULT DeviceOwner::close_surface(RuntimeSurface &surface) {
    if (!runtime_.domain.entered() || !engine()) return E_INVALIDARG;
    auto position=std::find_if(surfaces_.begin(),surfaces_.end(),[&](const auto &p) { return p.get()==&surface; });
    if (position==surfaces_.end()) return E_INVALIDARG;
    const auto resource=resource_dispatch();
    HRESULT hr=close_runtime_surface(bridge_,session_.device(),surface_vk_,texture_import_dispatch(*engine()),surface,
        &resource);
    if (hr==S_OK) surfaces_.erase(position);
    return hr;
}
HRESULT DeviceOwner::release_surface_handle(RuntimeSurface &surface) {
    if (!runtime_.domain.entered() || !owns_surface(surface)) return E_INVALIDARG;
    HRESULT hr=close_surface(surface);
    if (hr!=S_OK) {
        // The runtime will invalidate hRTResource after this DDI returns. A
        // failure must not turn into a callback on that handle during teardown.
        // Keep backing/device/modules pinned if COM/GPU cleanup is unproven.
        surface.allocation.runtime_resource=nullptr;
        surface.phase=SurfacePhase::quarantined;
        OutputDebugStringA("BC250 M14: resource cleanup failed; owner quarantined before runtime handle invalidation\n");
    }
    return hr;
}
HRESULT DeviceOwner::alias_surface_image(const RuntimeSurface &surface,const D3D11_TEXTURE2D_DESC1 &targetDesc,
    RuntimeImage &outImage,ID3D11Texture2D *&outTexture) {
    outImage={}; outTexture=nullptr;
    if (!runtime_.domain.entered() || closing_ || !initialized_ || !session_.device() || !engine() ||
        !owns_surface(surface)) return E_INVALIDARG;
    if (surface.phase!=SurfacePhase::ready || surface.retained() || !surface.mapping.resident ||
        !surface.mapping.address || !surface.allocation.allocation) return E_INVALIDARG;
    const bool primaryImport=surface.scanout && !surface.opened;
    bc250_host_import imported{};
    imported.sType=primaryImport ? BC250_HOST_IMPORT_FLAGS_STYPE : BC250_HOST_IMPORT_STYPE;
    imported.identity=runtime_.host_identity();
    imported.allocation=surface.allocation.allocation;
    if (primaryImport) imported.flags=BC250_HOST_IMPORT_PRIMARY;
    imported.va=surface.mapping.address;
    imported.size=surface.mapping.bytes;
    if (surface.form==SurfaceForm::engine_layout) {
        if (!surface.engine.image) return E_INVALIDARG;
        const auto dispatch=resource_dispatch();
        EngineResourceDesc desc{}; desc.buffer=false; desc.texture=targetDesc;
        RuntimeEngineResource prepared{}; const char *why=nullptr;
        HRESULT hr=prepare_engine_resource(runtime_,session_.device(),dispatch,desc,prepared,&why);
        if (FAILED(hr)) return hr;
        if (prepared.record.LayoutHash!=surface.engine.record.LayoutHash ||
            prepared.requirements.size>surface.mapping.bytes ||
            !prepared.requirements.alignment || surface.mapping.address%prepared.requirements.alignment) {
            destroy_engine_resource(session_.device(),dispatch,prepared);
            return E_INVALIDARG;
        }
        hr=bind_engine_resource(runtime_,session_.device(),dispatch,surface_memory_,imported,prepared);
        if (FAILED(hr)) return hr;
        outImage={prepared.image,prepared.memory};
        outTexture=static_cast<ID3D11Texture2D *>(prepared.object);
        return S_OK;
    }
    const auto importer=texture_import_dispatch(*engine());
    if (surface.nv12.Surface.Version==BC250_WDDM_NV12_VERSION) {
        if (targetDesc.Format!=DXGI_FORMAT_NV12) return E_INVALIDARG;
        RuntimeTexture prepared{}; BC250_WDDM_NV12_PRIVATE measured{};
        HRESULT hr=prepare_runtime_nv12(runtime_,session_.device(),surface_vk_,importer,targetDesc,prepared);
        if (FAILED(hr)) return hr;
        hr=runtime_nv12_record(prepared.preparedLayout,measured);
        if (FAILED(hr) || std::memcmp(&measured,&surface.nv12,sizeof(measured))) {
            destroy_runtime_image(session_.device(),surface_vk_,prepared.image);
            return E_INVALIDARG;
        }
        hr=bind_runtime_nv12(runtime_,session_.device(),surface_vk_,importer,surface_memory_,targetDesc,imported,prepared);
        if (FAILED(hr)) return hr;
        outImage=prepared.image; outTexture=prepared.texture;
        return S_OK;
    }
    VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    HRESULT hr=importer.describe(importer.engine,&targetDesc,&imageInfo);
    if (FAILED(hr)) return hr;
    const VkDeviceSize texel=linear_image_texel_bytes(imageInfo.format);
    if (!texel) return E_NOTIMPL;
    imageInfo.tiling=VK_IMAGE_TILING_LINEAR;
    RuntimeImage created{};
    hr=create_linear_runtime_image(runtime_,session_.device(),surface_vk_,surface_memory_,imageInfo,imported,
        surface.pitch,VkDeviceSize(targetDesc.Width)*texel,created);
    if (FAILED(hr)) return hr;
    ID3D11Texture2D *wrapped=nullptr;
    hr=importer.wrap(importer.engine,&targetDesc,&imageInfo,created.image,&wrapped);
    if (FAILED(hr) || !wrapped) {
        if (wrapped) importer.release(wrapped);
        destroy_runtime_image(session_.device(),surface_vk_,created);
        return FAILED(hr) ? hr : E_FAIL;
    }
    outImage=created; outTexture=wrapped;
    return S_OK;
}
void DeviceOwner::destroy_surface_image(RuntimeImage &image) {
    if (session_.device() && surface_vk_.destroy && surface_vk_.memory.free)
        destroy_runtime_image(session_.device(),surface_vk_,image);
}
HRESULT DeviceOwner::close() {
    if (!runtime_.domain.entered()) return E_UNEXPECTED;
    closing_=true;
    // BD-327: the gate of the pipeline workers closes when close returns, on each path. A successful close joined the
    // workers in the engine's final Release (session_.close), so a compile in flight until then keeps its scope and
    // ends normally. A failed close keeps the engine device and its workers alive after DestroyDevice returned, with
    // a runtime device handle that is no longer valid: from then on their host calls are refused. revoke waits for an
    // admitted call in flight, and DestroyDevice returns only after it.
    struct RevokeOnReturn {
        EngineWorkerGate &gate;
        ~RevokeOnReturn() { gate.revoke(); }
    } revokeOnReturn{runtime_.workers};
    step_="close-engine";
    if (session_.must_retain_owner()) return E_UNEXPECTED;
    HRESULT hr=S_OK;
    step_="close-present-idle";
    if (session_.device()) {
        hr=wait_present_idle(bridge_);
        if (FAILED(hr) && hr!=D3DDDIERR_DEVICEREMOVED) return hr;
    }
    // BD-253: for a device that latched a loss, wait once, while the progress fences of the hosted ICD are still
    // known (close-session forgets them), for the kernel's proof that its work ended. Only TRUE is kept for the
    // steps below: the kernel never takes a device out of its error state, so the proof stays true, and no step of a
    // device in that state can start GPU work. A FALSE is read again at each step, without a wait.
    const bool kernelEnded=(bridge_.device_lost || bridge_.submission_failed) && settle_device_work(bridge_,2000);
    // Drop bound views before releasing imported textures, while the engine and
    // hosted Vulkan device still exist. A pending/failed close retains everything.
    if (!surfaces_.empty() && context_) context_->ClearState();
    step_="close-surface";
    while (!surfaces_.empty()) {
        hr=close_surface(*surfaces_.back());
        if (hr!=S_OK) return hr;
    }
    present_shadows_={};
    // BD-253: a runtime callback that reports the loss of a device whose work ended is done: the kernel frees the
    // object together with the device. Then a lost device is freed, not kept for the life of the process.
    const auto ended=[&](HRESULT status) {
        return device_lost_status(status) && (kernelEnded || settle_device_work(bridge_,0));
    };
    step_="close-paging-queue";
    hr=destroy_surface_paging_queue(runtime_,surface_queue_);
    if (hr!=S_OK) {
        if (!ended(hr)) return hr;
        surface_queue_={};
    }
    surface_vk_={}; surface_memory_={};
    if (context_) { context_->Release(); context_=nullptr; }
    if (device_) { device_->Release(); device_=nullptr; }
    uav_limit_=0;
#if BC250_DXVK_ENGINE_ABI_MINOR>=11
    if (engine8_) { engine8_->Release(); engine8_=nullptr; }
#endif
    if (engine4_) { engine4_->Release(); engine4_=nullptr; }
#if BC250_DXVK_ENGINE_ABI_MINOR>=8
    // BD-373: out of the process log's reporters before the engine's final Release (IBc250DxvkDevice6).
    memory_log_.stop();
    memory_log_.bind(nullptr,VK_NULL_HANDLE);
#endif
    if (offer_path_.engine) offer_path_.engine->Release();
    offer_path_={};
    step_="close-session";
    hr=session_.close();
    if (FAILED(hr)) return hr;
    for (auto &progress:bridge_.progress) progress={};
    step_="close-instance";
    hr=instance_.close();
    if (FAILED(hr)) return hr;
    step_="close-present-sync";
    if (bridge_.present_sync) {
        D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT destroy{}; destroy.hSyncObject=bridge_.present_sync;
        hr=runtime_.KTCallbacks.pfnDestroySynchronizationObjectCb(runtime_.hDevice,&destroy);
        if (FAILED(hr) && !ended(hr)) return hr;
        bridge_.present_sync=0; bridge_.present_cpu=nullptr; bridge_.present_value=0;
        bridge_.present_barrier=0; bridge_.present_tracked_max=0;
        for (auto &entry:bridge_.present_inflight) entry={};
    }
    step_="close-present-context";
    if (runtime_.present_context) {
        D3DDDICB_DESTROYCONTEXT destroy{}; destroy.hContext=runtime_.present_context;
        hr=runtime_.KTCallbacks.pfnDestroyContextCb(runtime_.hDevice,&destroy);
        if (FAILED(hr) && !ended(hr)) return hr;
        runtime_.present_context=nullptr;
    }
    // Both Vulkan and all runtime handles are gone. Release engine and ICD
    // first, our extra UMD reference last. The caller owns its normal loader
    // reference while executing this API. Failed close never reaches this.
    step_="close-modules";
    for (int i=2;i>=0;--i) {
        if (modules_[i]) {
            if (!FreeLibrary(modules_[i])) return HRESULT_FROM_WIN32(GetLastError());
            modules_[i]=nullptr;
        }
    }
    vblank_pacer_.close();
    runtime_.DXGICallbacks=nullptr;
    bridge_={}; bridge_.device=&runtime_; errors_={}; initialized_=false; closing_=false; step_="none";
    return S_OK;
}
}
