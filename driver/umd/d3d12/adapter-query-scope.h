/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// SPDX-License-Identifier: MIT
#pragma once
#include <windows.h>
#include <vulkan/vulkan_core.h>
#include "bc250_host_bootstrap.h"
#include <amd/vulkan/radv_bc250_history.h>
#include <cstring>
namespace native12 {
// One synchronous QueryAdapterCaps call. The engine must destroy its temporary
// instance before returning. Nothing from this scope can be used by a device.
class AdapterQueryScope final {
    inline static thread_local AdapterQueryScope* current_{};
    PFN_vkGetInstanceProcAddr real_{};
    VkInstance instance_{};
    VkAllocationCallbacks allocator_{};
    bool custom_allocator_{};
    bc250_host host_{};
    bc250_host_queue_funcs queue_functions_{};
    bc250_host_queue_binding binding_{};
    bc250_host_adapter_query query_{};
    bc250_host_policy policy_{};
    unsigned forbidden_{};
    bool entered_{};
    bool created_{};
    bool probe_history_{};
    bool history_buffer_supported_{};
    static int32_t dispatch(void* data,uint32_t operation,void*) noexcept {
        auto& scope=*static_cast<AdapterQueryScope*>(data);
        if(operation==BC250_HOST_CHECK_STATUS)return 0;
        ++scope.forbidden_;
        return static_cast<int32_t>(0xC0000002u); // STATUS_NOT_IMPLEMENTED; no runtime device exists.
    }
    static VKAPI_ATTR VkResult VKAPI_CALL create(const VkInstanceCreateInfo* info,
        const VkAllocationCallbacks* allocator,VkInstance* out) {
        if(!current_ || !info || !out)return VK_ERROR_INITIALIZATION_FAILED;
        *out=VK_NULL_HANDLE;
        auto& scope=*current_;
        if(scope.instance_){++scope.forbidden_;return VK_ERROR_INITIALIZATION_FAILED;}
        auto real=reinterpret_cast<PFN_vkCreateInstance>(scope.real_(VK_NULL_HANDLE,"vkCreateInstance"));
        if(!real)return VK_ERROR_INITIALIZATION_FAILED;
        // Preserve the engine's extension list and pNext chain.
        auto copy=*info;scope.policy_.pNext=copy.pNext;copy.pNext=&scope.host_;
        VkResult result=real(&copy,allocator,out);
        scope.policy_.pNext=nullptr;
        if(result==VK_SUCCESS) {
            if(!*out){++scope.forbidden_;return VK_ERROR_INITIALIZATION_FAILED;}
            scope.created_=true;
            scope.instance_=*out;scope.custom_allocator_=allocator!=nullptr;
            if(allocator)scope.allocator_=*allocator;
        }
        return result;
    }
    static VKAPI_ATTR void VKAPI_CALL destroy(VkInstance instance,const VkAllocationCallbacks* allocator) {
        if(!current_)return;
        auto& scope=*current_;
        if(instance!=scope.instance_){++scope.forbidden_;return;}
        // BD-506: when requested by adapter-caps.cpp, probe per-IP calibrated WDDM2 history buffer support
        // before destroying the query instance. Absent on older ICDs (single GetInstanceProcAddr check).
        const auto query_history=scope.probe_history_
            ? reinterpret_cast<PFN_bc250_query_physical_device_history_buffer_support>(
                  scope.real_(instance,BC250_PHYSICAL_DEVICE_HISTORY_BUFFER_SUPPORT_QUERY_NAME))
            : nullptr;
        if(query_history){
            const auto enum_pd=reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
                scope.real_(instance,"vkEnumeratePhysicalDevices"));
            const auto props2=reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
                scope.real_(instance,"vkGetPhysicalDeviceProperties2"));
            if(enum_pd && props2){
                uint32_t count=0;
                if(enum_pd(instance,&count,nullptr)==VK_SUCCESS && count>0){
                    VkPhysicalDevice devices[16]{};
                    if(count>16)count=16;
                    const VkResult eres=enum_pd(instance,&count,devices);
                    if(eres==VK_SUCCESS || eres==VK_INCOMPLETE){
                        for(uint32_t i=0;i<count;++i){
                            VkPhysicalDeviceIDProperties id{};
                            id.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
                            VkPhysicalDeviceProperties2 p{};
                            p.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
                            p.pNext=&id;
                            props2(devices[i],&p);
                            if(!id.deviceLUIDValid ||
                               std::memcmp(id.deviceLUID,&scope.host_.adapter_luid,sizeof(scope.host_.adapter_luid))!=0)
                                continue;
                            bc250_history_buffer_support support{};
                            support.revision=BC250_HISTORY_BUFFER_SUPPORT_REVISION;
                            support.size=sizeof(support);
                            if(query_history(devices[i],&support)==VK_SUCCESS && support.supported==1u)
                                scope.history_buffer_supported_=true;
                            break;
                        }
                    }
                }
            }
        }
        auto real=reinterpret_cast<PFN_vkDestroyInstance>(scope.real_(instance,"vkDestroyInstance"));
        if(!real){++scope.forbidden_;return;}
        real(instance,allocator);scope.instance_=VK_NULL_HANDLE;
    }
    static VKAPI_ATTR VkResult VKAPI_CALL refuse_device(VkPhysicalDevice,const VkDeviceCreateInfo*,
        const VkAllocationCallbacks*,VkDevice* out) {
        if(out)*out=VK_NULL_HANDLE;
        if(current_)++current_->forbidden_;
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL get(VkInstance instance,const char* name) {
        if(!current_ || !name)return nullptr;
        if(!std::strcmp(name,"vkGetInstanceProcAddr"))return reinterpret_cast<PFN_vkVoidFunction>(get);
        if(!std::strcmp(name,"vkCreateInstance"))return reinterpret_cast<PFN_vkVoidFunction>(create);
        if(!std::strcmp(name,"vkDestroyInstance"))return reinterpret_cast<PFN_vkVoidFunction>(destroy);
        if(!std::strcmp(name,"vkCreateDevice"))return reinterpret_cast<PFN_vkVoidFunction>(refuse_device);
        return current_->real_(instance,name);
    }
public:
    // policy_flags is the adapter's resolved instance policy, the one its devices are given too.
    AdapterQueryScope(PFN_vkGetInstanceProcAddr real,UINT64 luid,uint32_t policy_flags,
                      bool probe_history=false) noexcept:real_(real),probe_history_(probe_history) {
        if(current_ || !real || !luid)return;
        policy_={BC250_HOST_POLICY_STYPE,nullptr,BC250_HOST_POLICY_VERSION,sizeof(policy_),policy_flags,0};
        query_={BC250_HOST_ADAPTER_QUERY_STYPE,&policy_,BC250_HOST_ADAPTER_QUERY_VERSION,sizeof(query_)};
        queue_functions_.size=sizeof(queue_functions_);
        binding_={BC250_HOST_QUEUE_BINDING_STYPE,&query_,BC250_HOST_QUEUE_BINDING_VERSION,sizeof(binding_),&queue_functions_};
        host_={BC250_HOST_STYPE,&binding_,BC250_HOST_VERSION,sizeof(host_),luid,this,this,dispatch};
        current_=this;entered_=true;
    }
    AdapterQueryScope(const AdapterQueryScope&)=delete;
    AdapterQueryScope& operator=(const AdapterQueryScope&)=delete;
    ~AdapterQueryScope() {
        if(!entered_)return;
        // Query-only instances cannot have children. Defensive cleanup for a
        // failed engine query; completed() still refuses a leaked instance.
        if(instance_)destroy(instance_,custom_allocator_?&allocator_:nullptr);
        current_=nullptr;
    }
    bool entered() const noexcept{return entered_;}
    bool completed() const noexcept{return entered_ && created_ && !instance_ && !forbidden_;}
    bool history_buffer_supported() const noexcept{return history_buffer_supported_;}
    PFN_vkGetInstanceProcAddr entry() const noexcept{return entered_?get:nullptr;}
};
}
