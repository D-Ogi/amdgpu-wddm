// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ddi-ladder.h"
#include "adapter-caps.h"
#include "../../contract/amdgpu_driver_package.h"
#include "device-state.h"
#include "adapter-query-scope.h"
#include "host-contract.h"
#include "memory-policy.h"
#include "instance-policy.h"
#include "ddi-trace.h"
#include "shader-model-limit.h"
#include "engine-ddi/engine-ddi.h"
#include "../app-settings/app-settings.h"
#include "../dxvk/module-pin.h"
#include <memory>
#include <string>
#include <cstdio>
#include "stdio-log.h"
namespace native12 {
struct AdapterCapsOwner {
    HMODULE engine{},icd{};
    engine_ddi::AdapterCaps* caps{};
    D3DKMT_HANDLE unresolved_adapter{};
    AdapterEngineAccess access{};
#ifdef AMDGPU_WDDM_D3D12_HOST_TEST
    bool host_test_caps{};
#endif
    ~AdapterCapsOwner() {
#ifdef AMDGPU_WDDM_D3D12_HOST_TEST
        if(!host_test_caps)engine_ddi::free_adapter_caps(caps);
#else
        engine_ddi::free_adapter_caps(caps);
#endif
        if(icd)FreeLibrary(icd);
        if(engine)FreeLibrary(engine);
    }
};
namespace {
#ifdef AMDGPU_WDDM_D3D12_HOST_TEST
HostTestCapsLoader g_host_test_caps_loader{};
#endif
template<class Fn> HRESULT with_caps_env(Fn&& fn) {
    namespace as=amdgpu_wddm::app_settings;
    const as::ScopedEnv linalg_emu("BC250_LINEAR_ALGEBRA_EMU",
        as::vkd3d_linear_algebra_emu(as::process_settings()),
        as::ScopedEnv::Mode::IfUnset);
    return fn();
}
const int module_anchor=0;
HRESULT APIENTRY refuse_queue(void* count,void*,VkQueue){++*static_cast<unsigned*>(count);return E_NOTIMPL;}
void APIENTRY no_queue(void* count,void*,VkQueue){++*static_cast<unsigned*>(count);}
template<class Function> Function system_entry(HMODULE module,const char* name) noexcept {
    const auto address=GetProcAddress(module,name);Function entry{};
    static_assert(sizeof(entry)==sizeof(address));std::memcpy(&entry,&address,sizeof(entry));return entry;
}
const char* source_name(SparsePolicySource source) noexcept {
    switch(source){
    case SparsePolicySource::Default:return "default";
    case SparsePolicySource::RegistryOn:return "registry-on";
    case SparsePolicySource::RegistryOff:return "registry-off";
    case SparsePolicySource::Invalid:return "invalid";
    default:return "unreadable";
    }
}
HRESULT resolve_instance_policy(Adapter& adapter,AdapterCapsOwner& owner) noexcept {
    // The adapter's software key holds the off switch. It is read once, before the capability query, and
    // the answer stays with the adapter: a later edit of the key reaches neither its query nor its devices.
    adapter.instance_policy=0;
    HMODULE gdi=LoadLibraryExW(L"gdi32.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!gdi)return HRESULT_FROM_WIN32(GetLastError());
    const MemoryPolicyKmt kmt{
        system_entry<PFND3DKMT_OPENADAPTERFROMLUID>(gdi,"D3DKMTOpenAdapterFromLuid"),
        system_entry<PFND3DKMT_QUERYADAPTERINFO>(gdi,"D3DKMTQueryAdapterInfo"),
        system_entry<PFND3DKMT_CLOSEADAPTER>(gdi,"D3DKMTCloseAdapter")};
    LUID luid{};std::memcpy(&luid,&adapter.contract.luid,sizeof(luid));
    SparsePolicy policy{};
    const HRESULT hr=query_sparse_policy(luid,kmt,&policy,&owner.unresolved_adapter);
    FreeLibrary(gdi);
    if(hr==S_OK && policy.sparse)adapter.instance_policy|=BC250_HOST_POLICY_SPARSE;
    const bool unexpected=hr!=S_OK || policy.source==SparsePolicySource::Invalid ||
                          policy.source==SparsePolicySource::Unreadable;
    if(unexpected || ddi_trace_enabled()){
        amdgpu_wddm_log::print("d3d12-caps instance-policy sparse=%u source=%s status=%08lx unresolved=%u result=%08lx\n",
            unsigned(policy.sparse),source_name(policy.source),static_cast<unsigned long>(policy.status),
            unsigned(owner.unresolved_adapter!=0),static_cast<unsigned long>(hr));amdgpu_wddm_log::flush();
    }
    return hr;
}
HRESULT apply_memory_policy(Adapter& adapter,AdapterCapsOwner& owner) noexcept {
    // KMT's OS-visible GPU-MMU capability is supplied by the admitted KMD. Read
    // it using this adapter's LUID; neither device type nor UMA implies I/O coherence.
    HMODULE gdi=LoadLibraryExW(L"gdi32.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!gdi)return HRESULT_FROM_WIN32(GetLastError());
    const MemoryPolicyKmt kmt{
        system_entry<PFND3DKMT_OPENADAPTERFROMLUID>(gdi,"D3DKMTOpenAdapterFromLuid"),
        system_entry<PFND3DKMT_QUERYADAPTERINFO>(gdi,"D3DKMTQueryAdapterInfo"),
        system_entry<PFND3DKMT_CLOSEADAPTER>(gdi,"D3DKMTCloseAdapter")};
    LUID luid{};std::memcpy(&luid,&adapter.contract.luid,sizeof(luid));
    bool coherent=false;HRESULT hr=query_memory_policy(luid,kmt,&coherent,&owner.unresolved_adapter);
    FreeLibrary(gdi);
    if(hr==S_OK){
        engine_ddi::MemoryArchitecturePolicy policy{};policy.size=sizeof(policy);
        policy.io_coherent=coherent?engine_ddi::PolicyBool::True:engine_ddi::PolicyBool::False;
        // Resource tier 0 is reserved by the 0041 DDI. The engine's resource
        // barriers and copies provide tier 1 stateless-copy semantics; heap
        // serialization stays at the engine's answer, independently of this.
        policy.resource_serialization_tier={1,D3D12DDI_RESOURCE_SERIALIZATION_TIER_0041_1};
        hr=engine_ddi::set_memory_architecture_policy(owner.caps,&policy);
    }
    if(ddi_trace_enabled()){
        amdgpu_wddm_log::print("d3d12-caps host-memory-policy io_coherent=%u unresolved=%u result=%08lx\n",
            unsigned(coherent),unsigned(owner.unresolved_adapter!=0),static_cast<unsigned long>(hr));amdgpu_wddm_log::flush();
    }
    return hr;
}
HRESULT load_caps(Adapter& adapter,AdapterCapsOwner& owner) {
#ifdef AMDGPU_WDDM_D3D12_HOST_TEST
    if(g_host_test_caps_loader){
        AdapterEngineAccess access{};
        const HRESULT hr=with_caps_env([&]{ return g_host_test_caps_loader(adapter,&access); });
        if(SUCCEEDED(hr)){
            owner.access=access;
            owner.host_test_caps=true;
            owner.caps=reinterpret_cast<engine_ddi::AdapterCaps*>(uintptr_t(1));
        }
        return hr;
    }
#endif
    HMODULE module{};
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&module_anchor),&module))return HRESULT_FROM_WIN32(GetLastError());
    std::wstring path(32768,L'\0');
    DWORD length=GetModuleFileNameW(module,path.data(),static_cast<DWORD>(path.size()));
    if(!length)return HRESULT_FROM_WIN32(GetLastError());
    if(length>=path.size())return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    path.resize(length);
    auto slash=path.find_last_of(L"\\/");if(slash==std::wstring::npos)return E_UNEXPECTED;
    path.resize(slash+1);
    // Only siblings of this UMD and system dependencies, never the game's directory or PATH.
    constexpr DWORD search=LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32;
    owner.engine=LoadLibraryExW((path+AMDGPU_VKD3D_FILE).c_str(),nullptr,search);
    if(!owner.engine)return HRESULT_FROM_WIN32(GetLastError());
    // BD-315: the engine and the ICD stay loaded for the process (module-pin.h), each pinned as soon as it is loaded.
    // ~AdapterCapsOwner only drops the reference, so CloseAdapter (or a failed load_caps) no longer unloads Mesa and
    // vkd3d with their process-wide state; the next OpenAdapter gets the same modules and makes its owner, caps and
    // query scope again.
    const bool engine_pinned=bc250::umd::pin_hosted_module(owner.engine);
    owner.icd=LoadLibraryExW((path+AMDGPU_D3D12_ICD_FILE).c_str(),nullptr,search);
    if(!owner.icd)return HRESULT_FROM_WIN32(GetLastError());
    const bool icd_pinned=bc250::umd::pin_hosted_module(owner.icd);
    if(!engine_pinned || !icd_pinned){
        // Not pinned: that module unloads at its last FreeLibrary, as before BD-315.
        amdgpu_wddm_log::print("d3d12-caps module-pin engine=%u icd=%u\n",unsigned(engine_pinned),unsigned(icd_pinned));
        amdgpu_wddm_log::flush();
    }
    auto getter=reinterpret_cast<PFN_BC250_VKD3D_ENGINE_GET_FUNCS>(GetProcAddress(owner.engine,BC250_VKD3D_ENGINE_GET_FUNCS_NAME));
    auto get=reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(owner.icd,"vk_icdGetInstanceProcAddr"));
    if(!getter || !get)return E_NOINTERFACE;
    const char* contract_reason{};
    HRESULT contract_hr=check_host_contract(get,&contract_reason);
    if(FAILED(contract_hr)){
        amdgpu_wddm_log::print("d3d12-host-contract mismatch reason=%s result=%08lx\n",
            contract_reason,static_cast<unsigned long>(contract_hr));amdgpu_wddm_log::flush();
        return contract_hr;
    }
    engine_ddi::EngineFuncs117 funcs117{};
    // Prefer ABI 1.17 (Linear Algebra conversion entry points); fall back cleanly to 1.16 (inline submission
    // timeline retirement fusion), 1.15 (batched markers), 1.14 (planar QueryImagePlanes), and 1.12 when paired
    // with an older engine DLL.
    constexpr UINT32 abi_1_16=(1u<<16)|16u;
    constexpr UINT32 abi_1_15=(1u<<16)|15u;
    constexpr UINT32 abi_1_14=(1u<<16)|14u;
    constexpr UINT32 abi_min=(1u<<16)|12u;
    BC250_VKD3D_ENGINE_FUNCS* const funcs_ptr=engine_ddi::engine_funcs_ptr(&funcs117);
    funcs_ptr->Size=static_cast<UINT32>(engine_ddi::kEngineFuncsSize117);
    HRESULT hr=getter(engine_ddi::kEngineAbi117,funcs_ptr);
    if(hr==E_NOINTERFACE){
        funcs117={};funcs_ptr->Size=static_cast<UINT32>(engine_ddi::kEngineFuncsSize116);
        hr=getter(abi_1_16,funcs_ptr);
    }
    if(hr==E_NOINTERFACE){
        funcs117={};funcs_ptr->Size=BC250_VKD3D_ENGINE_FUNCS_SIZE_1_15;
        hr=getter(abi_1_15,funcs_ptr);
    }
    if(hr==E_NOINTERFACE){
        funcs117={};funcs_ptr->Size=BC250_VKD3D_ENGINE_FUNCS_SIZE_1_14;
        hr=getter(abi_1_14,funcs_ptr);
    }
    if(hr==E_NOINTERFACE){
        funcs117={};funcs_ptr->Size=BC250_VKD3D_ENGINE_FUNCS_SIZE_1_13;
        hr=getter(abi_min,funcs_ptr);
    }
    if(FAILED(hr))return hr;
    if(!engine_ddi::engine_funcs_abi_valid(funcs_ptr,abi_min) || !funcs_ptr->QueryAdapterCaps)return E_NOINTERFACE;
    const BC250_VKD3D_ENGINE_FUNCS funcs=*funcs_ptr;
    const engine_ddi::LinearAlgebraEngineFuncs la_funcs=engine_ddi::linear_algebra_engine_funcs(funcs_ptr);
    hr=resolve_instance_policy(adapter,owner);if(FAILED(hr))return hr;
    AdapterQueryScope scope(get,adapter.contract.luid,adapter.instance_policy,true);if(!scope.entered())return E_UNEXPECTED;
    // These are admission-only placeholders. QueryAdapterCaps cannot call them;
    // the device path will use its own live runtime services, never these.
    unsigned queue_calls=0;
    BC250_VKD3D_SHELL_SERVICES services{sizeof(services),&queue_calls,refuse_queue,no_queue};
    LUID luid{};std::memcpy(&luid,&adapter.contract.luid,sizeof(luid));
    BC250_VKD3D_DEVICE_CREATE_INFO info{sizeof(info),funcs.AbiVersion,scope.entry(),luid,D3D_FEATURE_LEVEL_11_0,
        BC250_VKD3D_QUEUE_MODE_INLINE,&services,BC250_VKD3D_INSTANCE_MODE_PRIVATE};
    hr=with_caps_env([&]{ return engine_ddi::query_adapter_caps(funcs_ptr,&info,&owner.caps); });
    if(SUCCEEDED(hr) && (!scope.completed() || queue_calls))return E_UNEXPECTED;
    if(SUCCEEDED(hr))hr=apply_memory_policy(adapter,owner);
    // BD-506: GetCaps 1071 (SUPPORT_BATCHED_MARKERS) requires engine ABI 1.15 and calibrated history-buffer
    // support reported by hosted RADV for this adapter's IP.
    if(SUCCEEDED(hr)){
        const bool abi115_ok=funcs.AbiVersion>=abi_1_15 && funcs.Size>=BC250_VKD3D_ENGINE_FUNCS_SIZE_1_15 &&
            funcs.WriteTimestamp && funcs.ExecuteBundleWithTimestamps && funcs.ExecuteCommandListsWithMarkers;
        hr=engine_ddi::set_batched_markers_supported(owner.caps,abi115_ok && scope.history_buffer_supported());
    }
    // The raytracing tier the engine computed is what the adapter reports; engine-ddi clamps it to 1_1 and
    // answers NOT_SUPPORTED below that. raytracing-tier-off takes it back to NOT_SUPPORTED for a bisect.
    if(SUCCEEDED(hr) && ddi_experiment_off("raytracing-tier")){
        hr=engine_ddi::set_raytracing_tier_reporting(owner.caps,false);
        amdgpu_wddm_log::print("d3d12-caps experiment raytracing-tier-off result=%08lx\n",static_cast<unsigned long>(hr));
        amdgpu_wddm_log::flush();
    }
    // Raytracing tier 1.2, shader model 6.9, and shader model 6.10 (engine-ddi set_raytracing_tier12_reporting): on,
    // each only where the engine has it (SM 6.10 release 0x000600A5 at DDI 0120+, clean fallback to 6.9/6.8 when
    // prerequisites are absent). In a lab build raytracing-tier12-off keeps 1_1 and 6_8. A release build has no
    // switch.
    if(SUCCEEDED(hr)){
        const bool off=ddi_experiment("raytracing-tier12-off");
        hr=engine_ddi::set_raytracing_tier12_reporting(owner.caps,!off);
        if(off){
            amdgpu_wddm_log::print("d3d12-caps experiment raytracing-tier12-off result=%08lx\n",static_cast<unsigned long>(hr));
            amdgpu_wddm_log::flush();
        }
    }
    // The shader model is the engine's, at most 6_10 (engine-ddi), and at most the limit of this process. The features
    // whose programs need a newer model go with it (engine-ddi has_model).
    if(SUCCEEDED(hr)){
        const ShaderModelLimit limit=shader_model_limit(
            amdgpu_wddm::app_settings::process_settings()[amdgpu_wddm::app_settings::Setting::ShaderModelLimit],
            ddi_experiment_off("shader-model-67"),ddi_experiment_off("shader-model-68"));
        if(limit.model){
            hr=engine_ddi::set_shader_model_ceiling(owner.caps,limit.model);
            amdgpu_wddm_log::print("d3d12-caps shader model limit %u.%u from %s result=%08lx\n",UINT(limit.model)>>4,
                UINT(limit.model)&15u,limit.source,static_cast<unsigned long>(hr));
            amdgpu_wddm_log::flush();
        }
    }
    if(SUCCEEDED(hr) && ddi_experiment_off("vrs-tier")){
        hr=engine_ddi::set_vrs_reporting(owner.caps,false);
        amdgpu_wddm_log::print("d3d12-caps experiment vrs-tier-off result=%08lx\n",static_cast<unsigned long>(hr));
        amdgpu_wddm_log::flush();
    }
    if(SUCCEEDED(hr) && ddi_experiment_off("sampler-feedback")){
        hr=engine_ddi::set_sampler_feedback_reporting(owner.caps,false);
        amdgpu_wddm_log::print("d3d12-caps experiment sampler-feedback-off result=%08lx\n",static_cast<unsigned long>(hr));
        amdgpu_wddm_log::flush();
    }
    if(SUCCEEDED(hr) && ddi_experiment_off("feature-level-12-2")){
        hr=engine_ddi::set_feature_level_12_2_reporting(owner.caps,false);
        amdgpu_wddm_log::print("d3d12-caps experiment feature-level-12-2-off result=%08lx\n",static_cast<unsigned long>(hr));
        amdgpu_wddm_log::flush();
    }
    // Linear Algebra Tier 1.0 stays gated to Tier 0 until mandatory conformance tests pass.
    // Lab builds may opt in with the Lab-class "linear-algebra-tier1" switch (still requiring ABI 1.17).
    if(SUCCEEDED(hr)){
        const bool allow_la=la_funcs.valid() && ddi_experiment("linear-algebra-tier1");
        hr=engine_ddi::set_linear_algebra_reporting(owner.caps,allow_la);
        if(allow_la){
            amdgpu_wddm_log::print("d3d12-caps experiment linear-algebra-tier1 result=%08lx\n",
                static_cast<unsigned long>(hr));
            amdgpu_wddm_log::flush();
        }
    }
    if(SUCCEEDED(hr))owner.access={funcs,get,owner.caps,la_funcs};
    return hr;
}
HRESULT ensure_caps(Adapter& adapter, AdapterCapsOwner** out) noexcept {
    *out=nullptr;
    AcquireSRWLockExclusive(&adapter.caps_lock);
    if(!adapter.caps_attempted) {
        adapter.caps_attempted=true;
        try {
            auto owner=std::make_unique<AdapterCapsOwner>();
            adapter.caps_status=load_caps(adapter,*owner);
            if(SUCCEEDED(adapter.caps_status))adapter.engine_caps=owner.release();
            else if(owner->unresolved_adapter){
                // A failed KMT close leaves ownership uncertain. Keep its record
                // and owners for process teardown; CloseAdapter must not claim
                // successful cleanup or retry a potentially consumed handle.
                ++adapter.retained_engines;adapter.engine_caps=owner.release();
                amdgpu_wddm_log::print("d3d12-caps unresolved query adapter retained\n");amdgpu_wddm_log::flush();
            }
        } catch(const std::bad_alloc&) {adapter.caps_status=E_OUTOFMEMORY;}
        catch(...) {adapter.caps_status=E_UNEXPECTED;}
    }
    const HRESULT status=adapter.caps_status;
    auto owner=adapter.engine_caps;
    ReleaseSRWLockExclusive(&adapter.caps_lock);
    // Adapter lifetime is owned by the runtime; its close follows all GetCaps calls.
    if(FAILED(status))return status;
    if(!owner || !owner->caps)return E_UNEXPECTED;
    *out=owner;
    return S_OK;
}
}
HRESULT get_adapter_caps(Adapter& adapter,const D3D12DDIARG_GETCAPS* request) noexcept {
    if(!request || !request->pData)return E_INVALIDARG;
    // GetCaps is adapter-scoped. Before the first CreateDevice records the negotiated build (adopt_ddi_version), the
    // answers use the newest layout the adapter offers (kDdiMax); the runtimes ask only 1074 there. The feature
    // types (1006, 1012 and the later ones) come after CreateDevice and get the answers of the negotiated build: tier
    // 1.2 and 6_9 only at 0094 or later, because a runtime that negotiates 0092 refuses opacity micromap pipelines.
    // 0093 changes no 0092 payload, and a runtime asks 1079 only after it negotiated 0093.
    const UINT adopted=adapter.ddi_version.load(std::memory_order_acquire);
    const uint32_t build=adopted?(adopted>>16)&0xFFFFu:kDdiMax;
    // A type that does not read the engine is a constant of this shell: it is answered without the engine query,
    // so the latched failure of that query (ensure_caps) is returned only for the types that depend on it (BD-331).
    if(!engine_ddi::caps_type_reads_engine(static_cast<UINT>(request->Type)))
        return engine_ddi::build_caps(nullptr,build,request);
    AdapterCapsOwner* owner{};
    HRESULT hr=ensure_caps(adapter,&owner);
    if(FAILED(hr))return hr;
    return engine_ddi::build_caps(owner->caps,build,request);
}
HRESULT adapter_render_pass_supported(Adapter& adapter,bool* supported) noexcept {
    if(!supported)return E_INVALIDARG;
    *supported=false;
    AdapterCapsOwner* owner{};
    HRESULT hr=ensure_caps(adapter,&owner);
    if(FAILED(hr))return hr;
    *supported=engine_ddi::render_pass_supported(owner->caps);
    return S_OK;
}
HRESULT adapter_linear_algebra_supported(Adapter& adapter,bool* supported) noexcept {
    if(!supported)return E_INVALIDARG;
    *supported=false;
    AdapterCapsOwner* owner{};
    HRESULT hr=ensure_caps(adapter,&owner);
    if(FAILED(hr))return hr;
    const UINT adopted=adapter.ddi_version.load(std::memory_order_acquire);
    const uint32_t build=adopted?(adopted>>16)&0xFFFFu:kDdiMax;
    *supported=engine_ddi::linear_algebra_supported(owner->caps,build);
    return S_OK;
}
HRESULT get_adapter_engine(Adapter& adapter, AdapterEngineAccess* access) noexcept {
    if(!access)return E_INVALIDARG;
    *access={};
    AdapterCapsOwner* owner{};
    HRESULT hr=ensure_caps(adapter,&owner);
    if(FAILED(hr))return hr;
    if(!owner->access.driver_entry || !owner->access.functions.CreateDevice ||
       !owner->access.functions.GetVulkanHandles)return E_NOINTERFACE;
    *access=owner->access;
    return S_OK;
}
void close_adapter_caps(Adapter& adapter) noexcept {
    delete adapter.engine_caps;adapter.engine_caps=nullptr;
}
#ifdef AMDGPU_WDDM_D3D12_HOST_TEST
void host_test_set_caps_loader(HostTestCapsLoader loader) noexcept {g_host_test_caps_loader=loader;}
#endif
}
