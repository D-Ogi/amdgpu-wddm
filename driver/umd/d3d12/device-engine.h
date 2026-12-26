/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include <windows.h>
#ifdef AMDGPU_WDDM_D3D12_HOST_TEST
#include <d3d12umddi.h>
#include "../dxvk/adapter-presence.h"
#endif
#include <d3dkmthk.h>                           // D3DKMT_HANDLE, for the residency notices below
#include "../dxvk/runtime-domain.h"
#include "hosted-instance.h"
#include <atomic>
#include <optional>
struct ID3D12Device;
namespace engine_ddi {class DeviceContext;}
namespace native12 {
struct Device;
class DeviceEngine;
class QueueEngineRegistry;
class RuntimeHeapImports;
HRESULT create_device_engine(Device&) noexcept;
void destroy_device_engine(Device&) noexcept;
engine_ddi::DeviceContext* engine_context(Device&) noexcept;
QueueEngineRegistry* engine_queues(Device&) noexcept;
RuntimeHeapImports* engine_imports(Device&) noexcept;
// BD-052: the residency DDIs tell this device's heap imports what the runtime has just done, which is
// counted there as the evidence that an imported heap's residency belongs to the runtime alone
// (heap-import.h, note_runtime_residency). Free functions, so that
// native-residency-ddi.cpp needs no definition of RuntimeHeapImports: a device without an engine or without
// imports does nothing.
void engine_note_runtime_residency(Device&,const D3DKMT_HANDLE*,unsigned) noexcept;
void engine_note_runtime_eviction(Device&,const D3DKMT_HANDLE*,unsigned) noexcept;
// The per-application MaxFrameLatency gate of one Present (frame-latency.h). The gate and its proof of GPU
// progress both live with the engine: the hosted dispatch sees every progress publication the ICD makes
// (device-progress.h), and the ring of snapshots stays off the structure the runtime allocates per device.
// latency 0, or a device without an engine: nothing is taken and nothing waits.
void engine_frame_gate(Device&,uint32_t latency) noexcept;
bool device_engine_entered(Device&) noexcept;
void report_device_error(Device&,HRESULT) noexcept;

// The authority of one DDI entry: this device's hosted callback tables and instance dispatch are bound
// to the entering thread for exactly this scope. It is not a lock. D3D12 device methods are
// free-threaded (DirectX-Specs CPUEfficiency.md, "Threading Model"), so entries of one device on several
// threads run at once, each with its own binding; every component the scope reaches guards its own
// state; Exclusive queue operations (create, destroy, Present, tile mappings, and cross-queue borrows)
// are serialized while independent ExecuteCommandLists run concurrently under Shared QueueDomainScope (device-state.h).
// Nested calls on the same device are allowed; a different owner cannot inherit its authority.
class DeviceEngineScope final {
    friend class RecordingScope;
    inline static thread_local DeviceEngine* current_{};
    DeviceEngine* owner_{};
    DeviceEngine* previous_{};
    std::optional<bc250::umd::RuntimeDomain::Scope> runtime_;
    std::optional<HostedInstanceBootstrap::Scope> hosted_;
public:
    explicit DeviceEngineScope(Device&) noexcept;
    ~DeviceEngineScope() noexcept;
    DeviceEngineScope(const DeviceEngineScope&)=delete;
    DeviceEngineScope& operator=(const DeviceEngineScope&)=delete;
    bool entered() const noexcept {return owner_!=nullptr;}
};
// The authority of a command-list recording entry (lever L2, on by default; the experiment
// "recording-bind-off" stops the publication, and the positive name "recording-bind" is accepted and does
// nothing - ddi-trace.h, device-engine.cpp:798):
// what DeviceEngineScope binds, bound inline from a binding the device fixed once. DeviceEngineScope's
// constructor and destructor are calls out of the thunk with two optionals, and the full entry adds two
// trace hooks that read the trace mode on every call; a game makes thousands of recording calls per frame
// (trial 217: 0.98 ms/frame of the main thread in that bookkeeping). The binding names the engine owner, its
// runtime domain, its hosted bootstrap and its active flag, all fixed while the engine is open: the device
// publishes it in Device::recording after the engine opened, unless the experiment stops it, when the bootstrap
// is valid and the device's trace mode is not the full trace (1; the failures-only mode 2 keeps it, and the
// fast path notes its refusals), and clears it before the engine closes (device-engine.cpp). A list resolves to
// its device (EntryOwner, engine_ddi::command_list_shell), so every list of the device shares the binding;
// a per-list copy would hold the same four pointers. The scope binds the same three thread-local states as
// DeviceEngineScope, so callbacks, hosted dispatch and device_engine_entered see an entered device exactly as
// they do under DeviceEngineScope. admit() refuses a thread already inside a DeviceEngineScope or a
// RecordingScope of any device: a nested entry takes the full path, which admits the same device and refuses
// another one, as before.
struct RecordingBinding {
    DeviceEngine* owner;
    const bc250::umd::RuntimeDomain* domain;
    HostedInstanceBootstrap* bootstrap;
    const std::atomic<bool>* active;
    ID3D12Device* engine_device;
};
class RecordingScope final {
    bc250::umd::RuntimeDomain::Scope runtime_;
    HostedInstanceBootstrap::Scope hosted_;
    DeviceEngine* previous_;
public:
    static const RecordingBinding* admit(const RecordingBinding* binding) noexcept {
        return binding && !DeviceEngineScope::current_ && binding->active->load(std::memory_order_acquire)?
            binding:nullptr;
    }
    // Inline in every recording thunk, and without valid() of the bootstrap, which the device checked when it
    // published the binding: out of line and re-reading the bootstrap, the constructor alone cost the main
    // thread of Witcher 3 LOW 0.15 ms per frame (lab session 300).
    __forceinline explicit RecordingScope(const RecordingBinding& binding) noexcept
      :runtime_(*binding.domain),hosted_(*binding.bootstrap,HostedInstanceBootstrap::Scope::Checked{}),
       previous_(DeviceEngineScope::current_) {
        if(hosted_.entered())DeviceEngineScope::current_=binding.owner;
    }
    __forceinline ~RecordingScope() noexcept {if(hosted_.entered())DeviceEngineScope::current_=previous_;}
    RecordingScope(const RecordingScope&)=delete;
    RecordingScope& operator=(const RecordingScope&)=delete;
    bool entered() const noexcept {return hosted_.entered();}
};
#ifdef AMDGPU_WDDM_D3D12_HOST_TEST
// The same configuration as DeviceEngine::open; the test calls the installed hook with a runtime query double.
HRESULT host_test_configure_overlay_formats(engine_ddi::DeviceContext*) noexcept;
// Calls the production ShellHooks list-error boundary, including its device-error fallback.
void host_test_report_list_error(Device&,D3D12DDI_HRTCOMMANDLIST,HRESULT) noexcept;
// Host tests only, never in the driver build: an owner of the device without the engine device. It
// creates the hosted instance through the bootstrap's entry, from the given ICD entry, and the heap
// imports over the given Vulkan handles; no queue registry, no engine context. The device's adapter
// supplies the LUID and the instance policy. Close destroys the instance and releases the owner.
HRESULT host_test_open_device_engine(Device&,PFN_vkGetInstanceProcAddr icd,VkPhysicalDevice,VkDevice) noexcept;
bool host_test_close_device_engine(Device&) noexcept;
// The next host status of the device reads this adapter list instead of the list of Windows (BD-179).
void host_test_adapter_list(Device&,const bc250::umd::AdapterPresenceKmt*) noexcept;
// Publishes (or, with false, clears) Device::recording as create_device_engine does when the experiment is
// set; the device's trace mode still decides. Returns whether a binding is published.
bool host_test_bind_recording(Device&,bool) noexcept;
#endif
}
