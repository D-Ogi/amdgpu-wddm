/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "extended-features.h"
#include <atomic>
#include "adapter-contract.h"
#include "ddi-trace.h"
#include "present-context.h"
#include "../app-settings/app-settings.h"
#include <memory>
#include <vector>
#include <algorithm>
namespace native12 {
// The application-specific driver state of one device (app-state.h):
// what CreateDevice found and, when the runtime gave a blob of this build, the profile of that blob. blob_status
// holds a D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_STATUS value; the 26100 header has no such type.
struct DeviceAppState {
    UINT blob_status{};
    bool used{};                       // the device applies settings and engine_flags below
    amdgpu_wddm::app_settings::Settings settings;
    bool engine_valid{};
    UINT64 engine_flags{};
};
struct AdapterCapsOwner;
class DeviceEngine;
struct RecordingBinding;
struct Adapter {
    D3D12DDI_HRTADAPTER runtime;
    D3DDDI_ADAPTERCALLBACKS callbacks;
    std::atomic<unsigned> devices{0};
    std::atomic<unsigned> retained_engines{0};
    AdapterContract contract{};
    SRWLOCK caps_lock=SRWLOCK_INIT;
    AdapterCapsOwner* engine_caps{};
    HRESULT caps_status{E_PENDING};
    bool caps_attempted{};
    // BC250_HOST_POLICY_* of every hosted instance of this adapter. Written once, under caps_lock, before
    // the capability query; a device exists only after that query succeeded.
    UINT32 instance_policy{};
    SRWLOCK tables_lock=SRWLOCK_INIT;
    D3D12DDI_HRTTABLE list_tables[2]{};
    // The D3D12DDIARG_CREATEDEVICE_0003 Version (build << 16) this adapter's devices use, 0 until a CreateDevice
    // passed its checks (adopt_ddi_version). FillDDITable selects the L68 argument layout from it.
    std::atomic<UINT> ddi_version{0};
    // The extended features of the devices of this adapter (extended-features.h). Null is the driver's own table,
    // extended_feature_registry(). A host test sets a table of its own. feature_versions holds the version of each
    // feature that a device of this adapter enabled, and FillDDITable fills the tables of the feature in its layout.
    const ExtendedFeatureRegistry* feature_registry{};
    EnabledExtendedFeatures feature_versions;
};
// The first device that passes CreateDevice's checks sets the adapter's version, and it stays for the adapter's
// life, also when that device's engine then fails: L68 of a published table has one argument layout. A later
// device of the same version is accepted; one of another version is refused (false), the recorded value unchanged.
inline bool adopt_ddi_version(Adapter& adapter,UINT version) noexcept {
    UINT expected=0;
    return adapter.ddi_version.compare_exchange_strong(expected,version,std::memory_order_acq_rel) ||
        expected==version;
}
struct Device {
    Adapter* adapter{};
    D3D12DDI_HRTDEVICE runtime{};
    D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 callbacks{};
    D3DDDI_DEVICECALLBACKS kernel_callbacks{};
    DeviceEngine* engine{};
    // The D3D12DDIARG_CREATEDEVICE_0003 Version the runtime negotiated (build << 16),
    // bounded by the header-selected ladder in adapter.cpp.
    UINT ddi_version{};
    // ddi_trace_mode() of this device, read once when its engine is created (device-engine.cpp).
    int trace_mode{};
    // The recording binding of this device's command lists (RecordingScope, device-engine.h), or null for the
    // full entry. Fixed while the engine is open: set after it opened, cleared before it closes.
    const RecordingBinding* recording{};
    // Fast-Path 1D: teardown callback registered by DeviceEngine::bind_recording() so any Device::remove()
    // call site clears engine_ddi::DeviceContext::direct centrally before reporting D3DDDIERR_DEVICEREMOVED.
    void (*on_remove)(void*) noexcept{};
    void* on_remove_context{};
    std::atomic<bool> lost{false};
    // The queue domain: Exclusive for queue creation/destruction/Present/tile mappings and cross-queue
    // initialization borrows; Shared for independent concurrent ExecuteCommandLists (QueueDomainScope).
    SRWLOCK queue_domain=SRWLOCK_INIT;
    // The per-application FrameRateLimit of this device's presents (docs/design/per-app-graphics-settings.md),
    // taken before the queue domain.
    amdgpu_wddm::app_settings::FrameLimiter frame_limiter;
    // BD-133: the context the kernel present of a copied source is made on, created at the first such present and
    // closed by DestroyDevice (present-context.h). A linear primary is presented on its queue's context instead.
    PresentContext present;
    // The application-specific driver state, set by CreateDevice of a CORE 0113 or later device and null before
    // and on an older one. The state is held through a pointer for the size reason below.
    std::unique_ptr<DeviceAppState> app_state;
    // BD-312: the kernel allocations that OfferResources gave to the kernel and no ReclaimResources took back yet,
    // sorted (native-residency-ddi.cpp). Reclaim gives the kernel only these: an allocation whose offer the kernel
    // refused stays the application's, and it is reported as not discarded. offer_lock is innermost: no other lock
    // of this module is taken under it, and only the runtime's offer and reclaim callbacks are called under it.
    SRWLOCK offer_lock=SRWLOCK_INIT;
    std::vector<D3DKMT_HANDLE> offered;
    // BD-506: device-wide monotonic non-zero RenderCBSequence across all pfnSubmitCommandCb calls (application queues
    // and internal contexts). Starts at 0x80000001u and wraps within 0x80000001u..0xFFFFFFFFu so it never returns 0.
    std::atomic<UINT32> render_cb_sequence_{0x80000001u};
    UINT32 next_render_cb_sequence() noexcept {
        UINT32 current=render_cb_sequence_.load(std::memory_order_relaxed);
        for(;;){
            const UINT32 next=(current==0xFFFFFFFFu)?0x80000001u:(current+1u);
            if(render_cb_sequence_.compare_exchange_weak(current,next,std::memory_order_relaxed))return current;
        }
    }
    // The version of each extended feature that this device enabled (extended-features.h). The callback tables of a
    // feature reach the device only after the device enabled the feature.
    EnabledExtendedFeatures feature_versions;
    // The per-application settings this device applies: those of an application-specific driver state blob that
    // CreateDevice used, or else the process settings (app-settings.h).
    const amdgpu_wddm::app_settings::Settings& settings() const noexcept {
        return app_state && app_state->used ? app_state->settings : amdgpu_wddm::app_settings::process_settings();
    }
    // The per-application MaxFrameLatency of this device's presents lives with the engine, not here
    // (device-engine.h, engine_frame_gate): its ring of progress snapshots is half a kilobyte, and the runtime
    // allocates this structure for every device it creates.
    // Every failing DDI reports, also after the loss: pfnSetErrorCb fails the runtime's current API call
    // on the calling thread, so a call left unreported would return S_OK to the application. DDI threads
    // run at once; the callback is the runtime's per-call error state.
    void remove() noexcept {
        lost.store(true);
        if(on_remove)on_remove(on_remove_context);
        ddi_failure_note("device-remove",D3DDDIERR_DEVICEREMOVED);
        if(callbacks.pfnSetErrorCb) {
            ddi_chain_failure("device-remove-callback",D3DDDIERR_DEVICEREMOVED);
            callbacks.pfnSetErrorCb(runtime,D3DDDIERR_DEVICEREMOVED);
        }
    }
};
// The status a shell entry point reports before it touches the device: a handle with no private storage is
// E_INVALIDARG, and a device that lost itself is D3DDDIERR_DEVICEREMOVED. One definition serves every table of the
// shell, because two copies of the rule drift apart.
inline HRESULT device_status(D3D12DDI_HDEVICE h) noexcept {
    if(!h.pDrvPrivate)return E_INVALIDARG;
    return static_cast<Device*>(h.pDrvPrivate)->lost.load()?D3DDDIERR_DEVICEREMOVED:S_OK;
}
// BD-312: an allocation that is about to be destroyed leaves the offered list, so that a later allocation with the same
// handle value is not taken for an offered one. A destroyed allocation cannot be reclaimed any more; the kernel forgets
// its offer with it. No memory is allocated, so this cannot fail.
inline void forget_offered(Device& device,D3DKMT_HANDLE allocation) noexcept {
    if(!allocation)return;
    AcquireSRWLockExclusive(&device.offer_lock);
    auto& list=device.offered;
    const auto at=std::lower_bound(list.begin(),list.end(),allocation);
    if(at!=list.end() && *at==allocation)list.erase(at);
    ReleaseSRWLockExclusive(&device.offer_lock);
}
// Serializes the queue domain of one device: queue creation and destruction, UpdateTileMappings,
// CopyTileMappings, Present, and cross-queue initialization borrows take Exclusive mode.
// Independent ExecuteCommandLists calls across different queues (Direct / Compute / Copy) take
// Shared mode when no cross-queue initialization borrow or Present-copy ticket is needed, falling
// back cleanly to Exclusive mode when needs_exclusive is signalled. Outermost: taken at a queue
// DDI's entry only, never inside a callback and never under another lock of this module.
// Same-thread nesting preserves or narrows the held mode (Exclusive->Exclusive, Exclusive->Shared,
// Shared->Shared); an in-place upgrade (Shared->Exclusive) cannot safely acquire the SRWLock and
// leaves ok() == false instead of silently pretending Exclusive is held.
enum class QueueDomainMode { Exclusive, Shared };
class QueueDomainScope final {
    inline static thread_local const Device* held_{};
    inline static thread_local QueueDomainMode held_mode_{QueueDomainMode::Exclusive};
    Device* device_{};
    const Device* previous_{};
    QueueDomainMode mode_{QueueDomainMode::Exclusive};
    QueueDomainMode previous_mode_{QueueDomainMode::Exclusive};
    bool ok_{true};
public:
    static bool held_any(const Device* device) noexcept {
        return device && held_==device;
    }
    static bool held_exclusive(const Device* device) noexcept {
        return device && held_==device && held_mode_==QueueDomainMode::Exclusive;
    }
    bool ok() const noexcept { return ok_; }
    explicit QueueDomainScope(Device* device, QueueDomainMode mode = QueueDomainMode::Exclusive) noexcept {
        if(!device)return;
        if(held_==device){
            if(mode==QueueDomainMode::Exclusive && held_mode_==QueueDomainMode::Shared)ok_=false;
            return;
        }
        if(mode==QueueDomainMode::Shared)AcquireSRWLockShared(&device->queue_domain);
        else AcquireSRWLockExclusive(&device->queue_domain);
        device_=device;previous_=held_;previous_mode_=held_mode_;
        held_=device;held_mode_=mode;mode_=mode;
    }
    ~QueueDomainScope() {
        if(!device_)return;
        held_=previous_;held_mode_=previous_mode_;
        if(mode_==QueueDomainMode::Shared)ReleaseSRWLockShared(&device_->queue_domain);
        else ReleaseSRWLockExclusive(&device_->queue_domain);
    }
    QueueDomainScope(const QueueDomainScope&)=delete;
    QueueDomainScope& operator=(const QueueDomainScope&)=delete;
};
}
