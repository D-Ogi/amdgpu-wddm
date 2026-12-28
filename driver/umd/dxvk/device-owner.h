/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "runtime-bridge.h"
#include "hosted-instance.h"
#include "engine-session.h"
#include "engine-error.h"
#include "runtime-surface.h"
#include "present-shadow.h"
#include "vblank-pacer.h"
#include "../app-settings/app-settings.h"
#include "scanout-primary.h"
#include "../../contract/front-flip-log.h"
#include "engine-memory-allocation.h"
#include "engine-memory-log.h"
#include <memory>
#include <vector>
namespace bc250::umd {
// BD-309: what an offer of an engine-private resource needs. The engine (ABI 1.6) puts the resource on memory of its
// own and names it (PrepareOffer); the hosted ICD names the kernel allocation of that memory. Either may be absent (an
// older engine or ICD): such resources stay hints, as before. The owner holds the reference to engine.
struct EngineOfferPath {
    IBc250DxvkDevice5 *engine=nullptr;
    PFN_bc250GetMemoryAllocation query=nullptr;
    VkDevice device=VK_NULL_HANDLE;
    bool ready() const { return engine && query && device; }
};
// Heap-owned by the DDI device handle. Keep this entire owner and both DLLs
// alive if close fails. The runtime's private handle must never contain a
// by-value copy of this object: callback userdata and descriptors point into it.
class DeviceOwner final {
public:
    DeviceOwner() : instance_(runtime_.domain), session_(runtime_.domain) { bridge_.device=&runtime_; }
    DeviceOwner(const DeviceOwner &) = delete;
    DeviceOwner &operator=(const DeviceOwner &) = delete;
    RuntimeDevice &runtime() { return runtime_; }
    HostBridge &bridge() { return bridge_; }
    ID3D11Device5 *device() const { return device_; } // borrowed
    ID3D11DeviceContext4 *context() const { return context_; } // borrowed
    // Cached OM UAV slot limit (8 for FL <= 11_0, 64 for FL >= 11_1), set once in initialize().
    UINT uav_limit() const noexcept { return uav_limit_; }
    // Fast inline device-loss check for hot void-return DDI paths: avoids cross-DLL
    // TakeDeferredError() calls while still refusing work after a latched loss or failure.
    bool device_lost_fast() const noexcept {
        return std::atomic_ref<bool>(const_cast<bool &>(bridge_.device_lost)).load(std::memory_order_relaxed) ||
            bridge_.submission_failed || errors_.failed();
    }
    IBc250DxvkDevice *engine() const { return session_.engine(); } // borrowed
    IBc250DxvkDevice4 *engine4() const { return engine4_; } // borrowed
#if BC250_DXVK_ENGINE_ABI_MINOR>=11
    // BD-593: the shader-with-interfaces entry of the engine; null with an engine below ABI 1.11. Borrowed.
    IBc250DxvkDevice8 *engine8() const { return engine8_; }
#endif
    // policy_flags: the adapter's resolved BC250_HOST_POLICY_* for the hosted instance.
    HRESULT initialize(const D3D10DDIARG_CREATEDEVICE &args, UINT64 luid,
        PFN_vkGetInstanceProcAddr get, const BC250_DXVK_ENGINE_FUNCS &funcs,
        D3D_FEATURE_LEVEL level, const BC250_DXVK_SHELL_SERVICES &services, UINT32 policy_flags=0,
        const char *configOverrides=nullptr);
    HRESULT close();
    // BD-253: the step of initialize or close that ran last; after a failure, the step that failed. A fixed name,
    // for the error lines of CreateDevice and DestroyDevice (ddi-device-create.cpp, ddi-lifecycle.cpp).
    const char *step() const { return step_; }
    HRESULT take_deferred_error(EngineErrorPolicy policy=EngineErrorPolicy::device_removed_only);
    // On any result, a non-null out belongs to this owner and needs close_surface.
    // S_FALSE means paging/import are pending; only finish_surface S_OK is publishable.
    HRESULT begin_surface(const RuntimeSurfaceRequest &,const D3D11_TEXTURE2D_DESC1 &,RuntimeSurface *&out);
    HRESULT adopt_surface(RuntimeSurfaceAllocation &,const BC250_WDDM_ALLOCATION_PRIVATE &,
        const D3D11_TEXTURE2D_DESC1 &,RuntimeSurface *&out,const BC250_WDDM_NV12_PRIVATE *nv12=nullptr,
        bool crossAdapter=false,const BC250_SURFACE_RESOURCE_PRIVATE *resourceRecord=nullptr,bool bareOpen=false);
    // BD-373 step 3: a shared resource of the ENGINE LAYOUT form (runtime-engine-resource.h), created or opened. Same
    // ownership rule as begin_surface; *why names a refusal for the DDI's refusal line.
    HRESULT begin_engine_surface(HANDLE runtime_resource,const EngineResourceDesc &,RuntimeSurface *&out,const char **why);
    HRESULT adopt_engine_surface(RuntimeSurfaceAllocation &,const BC250_SHARED_RESOURCE &,const void *blob,UINT blobBytes,
        RuntimeSurface *&out,const char **why);
    HRESULT finish_surface(RuntimeSurface &);
    HRESULT wait_surface(RuntimeSurface &);
    HRESULT close_surface(RuntimeSurface &);
    // Final callback opportunity before Create/Open failure or Destroy returns.
    // Failed cleanup is quarantined; its soon-invalid runtime handle is never reused.
    HRESULT release_surface_handle(RuntimeSurface &);
    // BD-447: creates a LINEAR VkImage + imported VkDeviceMemory + temporary DXVK texture wrapper
    // aliasing an existing RuntimeSurface's WDDM allocation at the same GPU VA and pitch using
    // targetDesc's format/bind/misc flags. Used by heterogeneous RotateResourceIdentities when a
    // RuntimeSurface rotates into a logical D3D11 slot whose VkImageCreateInfo differs.
    HRESULT alias_surface_image(const RuntimeSurface &,const D3D11_TEXTURE2D_DESC1 &,RuntimeImage &outImage,
        ID3D11Texture2D *&outTexture);
    void destroy_surface_image(RuntimeImage &);
    size_t surface_count() const { return surfaces_.size(); }
    // The paging queue of the surfaces (prepare_surface_import creates it). The close tests set it.
    SurfacePagingQueue &surface_queue() { return surface_queue_; }
    // BD-309: the same queue for the reclaim of an offered engine-private resource. A device whose application has no
    // runtime surface has none, and the synchronous ReclaimAllocationsCb that is left answers E_FAIL on this driver
    // (kit-bd309 F-full, 2026-11-05). S_OK when the queue is there or was created now.
    HRESULT ensure_paging_queue();
    // BD-309: the offer path of engine-private resources (initialize fills it). The DXGI resource tests set it.
    EngineOfferPath &offer_path() { return offer_path_; }
#if BC250_DXVK_ENGINE_ABI_MINOR>=8
    // BD-373: the UMD logging of the engine's resources; inactive with an engine below ABI 1.8.
    EngineMemoryLog &memory_log() { return memory_log_; }
#endif
    // BD-065: the B8G8R8A8 shadows of windowed Blt presents. Their surfaces are owned by surfaces_.
    PresentShadows &present_shadows() { return present_shadows_; }
    // The per-application FrameRateLimit of this device's presents (docs/design/per-app-graphics-settings.md).
    amdgpu_wddm::app_settings::FrameLimiter &frame_limiter() { return frame_limiter_; }
    // BD-099: the per-application VSync of this device's presents as vertical-blank waits.
    VBlankPacer &vblank_pacer() { return vblank_pacer_; }
    // BD-099: true where the runtime copies the whole DXGIDDICB_PRESENT, with SyncIntervalOverrideValid and
    // SyncIntervalOverride in it. That is the WDDM 2.2 interface at build 5 and later
    // (IS_DXGI1_6_1_BASE_FUNCTIONS). Below it the runtime copies a shorter structure, the override field is
    // not in it, and VSync needs the vertical-blank waits of the shell instead.
    bool full_present_callback() const { return full_present_callback_; }
    // M15.14: the adapter's scan-out source, copied at CreateDevice (scanout-primary.h).
    const ScanoutSource &scanout() const { return scanout_; }
    bc250front::FlipLog &flip_log() { return flip_log_; }
    void set_scanout(const ScanoutSource &source) { scanout_=source; }
    // BD-258: the GetTickCount64 time of the CreateDevice that published this owner, 0 before it. DestroyDevice
    // uses it for the bound of the short lost devices (ddi-lifecycle.h).
    ULONGLONG created_ms() const { return created_ms_; }
    void set_created_ms(ULONGLONG ms) { created_ms_=ms; }

    // Acquire loader references by code address, never by a searched DLL name.
    HRESULT retain_code_modules(const void *engineEntry,const void *icdEntry);
    unsigned retained_module_count() const {
        unsigned count=0; for (auto module:modules_) if (module) ++count; return count;
    }
    bool has_live_objects() const {
        return !surfaces_.empty() || surface_queue_.queue || surface_queue_.sync || surface_queue_.cpu || runtime_.present_context || bridge_.present_sync || instance_.info().Instance ||
            session_.device() || session_.must_retain_owner() || engine4_ || offer_path_.engine || device_ || context_ ||
            retained_module_count();
    }
private:
    HRESULT prepare_surface_import();
    bool owns_surface(const RuntimeSurface &) const;
    // The ENGINE LAYOUT dispatch: surface_resource_vk_ with the engine half of the current engine device.
    EngineResourceDispatch resource_dispatch();
    SurfacePagingQueue surface_queue_{};
    RuntimeImageDispatch surface_vk_{};
    EngineResourceVulkan surface_resource_vk_{};
    VkPhysicalDeviceMemoryProperties surface_memory_{};
    std::vector<std::unique_ptr<RuntimeSurface>> surfaces_;
    PresentShadows present_shadows_{};
    amdgpu_wddm::app_settings::FrameLimiter frame_limiter_;
    VBlankPacer vblank_pacer_;
    ScanoutSource scanout_{};
    bc250front::FlipLog flip_log_{};
    ULONGLONG created_ms_=0;
    RuntimeDevice runtime_;
    HostBridge bridge_{};
    HostedInstance instance_;
    EngineSession session_;
    IBc250DxvkDevice4 *engine4_=nullptr;
#if BC250_DXVK_ENGINE_ABI_MINOR>=11
    IBc250DxvkDevice8 *engine8_=nullptr;
#endif
    EngineOfferPath offer_path_{};
#if BC250_DXVK_ENGINE_ABI_MINOR>=8
    EngineMemoryLog memory_log_;
#endif
    ID3D11Device5 *device_=nullptr;
    ID3D11DeviceContext4 *context_=nullptr;
    UINT uav_limit_=0;
    HMODULE modules_[3]{};
    EngineErrorState errors_;
    const char *step_="none";
    bool initialized_=false,closing_=false,full_present_callback_=false;
};
}
