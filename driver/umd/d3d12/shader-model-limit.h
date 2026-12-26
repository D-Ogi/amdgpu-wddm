/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The highest shader model that the adapter reports to this process, when a person or a profile limits it. The setting
// is ShaderModelLimit (docs/design/per-app-graphics-settings.md). Two switch names of earlier releases did the same for
// 6.7 and 6.6 (ddi-trace.h), and a stored profile can still hold them.
#pragma once
#include <windows.h>
#include <d3d12.h>
#include "../app-settings/app-settings-core.h"

namespace native12 {

// A value that app_settings::valid accepts for ShaderModelLimit: 100 * major + minor. 0, no limit, stays 0.
constexpr D3D_SHADER_MODEL shader_model_of(uint32_t value) noexcept {
    return static_cast<D3D_SHADER_MODEL>((value/100u)<<4 | value%100u);
}
static_assert(shader_model_of(501)==D3D_SHADER_MODEL_5_1 && shader_model_of(600)==D3D_SHADER_MODEL_6_0 &&
              shader_model_of(609)==D3D_SHADER_MODEL_6_9 && UINT(shader_model_of(610))==0x6A);

struct ShaderModelLimit {
    D3D_SHADER_MODEL model;   // 0: no limit
    const char* source;       // for the log line
};
// The names are a choice for one program, so they win over a value for all programs, and the program's own value wins
// over the names. off67 and off68: whether shader-model-67-off and shader-model-68-off are set; the first one wins.
inline ShaderModelLimit shader_model_limit(const amdgpu_wddm::app_settings::Value& setting,bool off67,bool off68) noexcept {
    using amdgpu_wddm::app_settings::Source;
    if(!setting.set() || setting.source==Source::Global){
        if(off67)return {D3D_SHADER_MODEL_6_6,"shader-model-67-off"};
        if(off68)return {D3D_SHADER_MODEL_6_7,"shader-model-68-off"};
    }
    return {shader_model_of(setting.value),amdgpu_wddm::app_settings::source_name(setting.source)};
}

} // namespace native12
