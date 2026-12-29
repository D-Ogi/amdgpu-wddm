// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
// Forced include for host tests only. Feed the real resolver a fixed machine setting
// so that user profiles and build machine settings do not select a different path.
#include <windows.h>
#include <cassert>
#include <cwchar>
#include <cstring>

namespace native12 {
inline bool test_scanout_off{};
inline LSTATUS test_setting(HKEY root,const wchar_t* key,const wchar_t* name,DWORD,DWORD*,
                            void* data,DWORD* bytes) noexcept {
    constexpr wchar_t value[]=L"scanout-flip-off";
    if(!test_scanout_off || root!=HKEY_LOCAL_MACHINE || std::wcscmp(key,L"SOFTWARE\\amdgpu-wddm\\D3D12") ||
       std::wcscmp(name,L"Experiment")) return ERROR_FILE_NOT_FOUND;
    if(!data || !bytes || *bytes<sizeof(value))return ERROR_MORE_DATA;
    std::memcpy(data,value,sizeof(value));
    *bytes=sizeof(value);
    return ERROR_SUCCESS;
}
}
#define RegGetValueW native12::test_setting
#include "ddi-trace.h"
#undef RegGetValueW

namespace native12 {
inline unsigned ddi_lookup_count{};
inline unsigned import_calls{},import_lookups{};
struct ImportLookupCheck {
    unsigned before{ddi_lookup_count};
    ~ImportLookupCheck(){++import_calls;import_lookups+=ddi_lookup_count-before;}
};
inline void test_experiments(bool off=false){
    test_scanout_off=off;
    SetEnvironmentVariableA("AMDGPU_WDDM_D3D12_EXPERIMENT",nullptr);
    const auto& v=ddi_experiment_value();
    assert(v.source==(off?DdiExperimentSource::Machine:DdiExperimentSource::None));
    assert(!std::strcmp(v.text,off?"scanout-flip-off":""));
}
// Count the outer call once. Each wrapper forwards to the original function.
inline bool counted_experiment(const char* name) noexcept {
    ++ddi_lookup_count;return ddi_experiment(name);
}
inline bool counted_off(const char* name) noexcept {
    ++ddi_lookup_count;return ddi_experiment_off(name);
}
inline bool counted_listed(const char* list,const char* name) noexcept {
    ++ddi_lookup_count;return ddi_experiment_listed(list,name);
}
inline bool counted_scanout(const char* list,unsigned* w,unsigned* h) noexcept {
    ++ddi_lookup_count;return ddi_experiment_scanout(list,w,h);
}
inline bool counted_scanout(unsigned* w,unsigned* h) noexcept {
    ++ddi_lookup_count;return ddi_experiment_scanout(w,h);
}
}
#define AMDGPU_WDDM_TEST_EXPERIMENT_LOOKUPS 1
#define ddi_experiment counted_experiment
#define ddi_experiment_off counted_off
#define ddi_experiment_listed counted_listed
#define ddi_experiment_scanout counted_scanout
