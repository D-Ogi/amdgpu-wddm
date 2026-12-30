// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// GetCaps host test, linked against the native engine-ddi.lib (no harness macro), the way the shell links it.
//
//   caps-test.exe                         stub engine: QueryAdapterCaps answers from the fixed tables below
//   caps-test.exe --engine <dll> [--adapter <substring>]
//                                         the real engine DLL (ABI 1.2) on this PC's GPU, INLINE create info
//
// The stub's answers are test inputs, not measurements of any GPU. The test checks the calls the runtime made in
// M768 with their exact sizes (1074 with 8 bytes, 1007 with 4) and the mapping of every other type build_caps
// answers (INTEGRATION.md, "GetCaps"), and the shell's memory architecture policy of 1002 (INTEGRATION.md,
// "Memory architecture policy").
#include "engine-ddi.h"
#include "tight-alignment.h"
#include <dxgi1_4.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>
#include <cwchar>
#include <io.h>
#include <iterator>

namespace {
int failures = 0;
void check(bool ok, const char* format, ...) {
    char text[512];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", text);
    failures += ok ? 0 : 1;
}

// The shell asks with the newest layout it offers (adapter-caps.cpp); 0092 is checked separately. With the 0119
// header that is 0122 in both flavours.
#if defined(D3D12DDI_BUILD_VERSION_0119)
constexpr uint32_t kDdi = native12::kDdiMax;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
static_assert(kDdi == 122);
#else
static_assert(kDdi == 122);
#endif
#else
constexpr uint32_t kDdi = D3D12DDI_BUILD_VERSION_0094;
#endif
constexpr uint32_t kAbi12 = (1u << 16) | 2u;
constexpr uint32_t kAbi = BC250_VKD3D_ENGINE_ABI_VERSION;   // what the shell asks the engine for

template <class T> HRESULT get(const engine_ddi::AdapterCaps* caps, D3D12DDICAPS_TYPE type, T& data,
                               void* info = nullptr, UINT size = sizeof(T)) {
    D3D12DDIARG_GETCAPS request{type, info, &data, size};
    return engine_ddi::build_caps(caps, kDdi, &request);
}

bool untouched(const void* p, size_t n) {
    const auto* b = static_cast<const uint8_t*>(p);
    for (size_t i = 0; i < n; ++i)
        if (b[i] != 0xEE) return false;
    return true;
}

// ---- Stub engine ------------------------------------------------------------------------------------------------------
struct Answers {
    D3D_FEATURE_LEVEL max_level;
    D3D_SHADER_MODEL max_model;
    D3D12_FEATURE_DATA_ARCHITECTURE1 architecture;
    D3D12_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT gpu_va;
    D3D12_FEATURE_DATA_D3D12_OPTIONS options;
    D3D12_FEATURE_DATA_D3D12_OPTIONS1 options1;
    D3D12_FEATURE_DATA_D3D12_OPTIONS2 options2;
    D3D12_FEATURE_DATA_D3D12_OPTIONS3 options3;
    BC250_VKD3D_VIEW_INSTANCING_CONTRACT view_contract;
    D3D12_FEATURE_DATA_D3D12_OPTIONS4 options4;
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5;
    D3D12_FEATURE_DATA_D3D12_OPTIONS6 options6;
    D3D12_FEATURE_DATA_D3D12_OPTIONS7 options7;
    D3D12_FEATURE_DATA_D3D12_OPTIONS9 options9;
    D3D12_FEATURE_DATA_D3D12_OPTIONS10 options10;
    D3D12_FEATURE_DATA_D3D12_OPTIONS11 options11;
    D3D12_FEATURE_DATA_D3D12_OPTIONS12 options12;
    D3D12_FEATURE_DATA_D3D12_OPTIONS13 options13;
    D3D12_FEATURE_DATA_D3D12_OPTIONS14 options14;
#if defined(D3D12DDI_BUILD_VERSION_0119)
    D3D12_FEATURE_DATA_D3D12_OPTIONS19 options19;
    engine_ddi::tight::Support tight_alignment{};
#endif
    D3D12_FEATURE_DATA_D3D12_OPTIONS21 options21;
    D3D12_FEATURE_DATA_SERIALIZATION serialization;
    D3D12_FEATURE_DATA_SHADER_CACHE shader_cache;   // zero: an engine whose process has no disk cache
    native12::sm610::VariableGroupSharedLimitsData variable_groupshared;
    native12::sm610::DebugBreakData debug_break;
    native12::sm610::LinearAlgebraSupportData linear_algebra;
    native12::sm610::UavOfDepthStencilData uav_of_depth_stencil;
    bool sm610_features_unsupported;                // simulates an older ABI 1.14 engine without features 72/74/77/81
    BC250_VKD3D_VRS_CONTRACT vrs_contract;
    bool vrs_contract_unsupported;                  // simulates an older ABI 1.12 engine
    const BC250_VKD3D_SURFACE_EQUATION* surface_equations;
    UINT32 surface_equation_count;
    HRESULT surface_equations_hr;
    UINT raw_model;                            // non-zero: SHADER_MODEL answers this whatever was asked
    int unsupported;                            // a D3D12_FEATURE answered DXGI_ERROR_UNSUPPORTED; -1 for none
};

// An FL12_0 engine that also claims what engine-ddi must clamp (mesh derivatives, VRS) and what it maps through
// to a cap of its own (raytracing 1.1, enhanced barriers, relaxed format casting). Values are arbitrary but
// valid. Its OPTIONS7 stays zeroed: a Vulkan device without
// VK_EXT_mesh_shader, so the mesh shader tier and the mesh derivatives of OPTIONS9 are both clamped off. Its
// OPTIONS2 DepthBoundsTestSupported and its OPTIONS3 ViewInstancingTier stay at the floor as well, so the 1006
// checks below read what an engine without either feature answers; test_depth_bounds and test_view_instancing
// raise each of them in turn.
Answers fl12_0() {
    Answers a{};
    a.unsupported = -1;
    a.surface_equations_hr = E_NOTIMPL;
    a.max_level = D3D_FEATURE_LEVEL_12_0;
    a.max_model = D3D_SHADER_MODEL_6_6;
    a.architecture = {0, FALSE, TRUE, FALSE, TRUE};
    a.gpu_va = {40, 44};
    D3D12_FEATURE_DATA_D3D12_OPTIONS& o = a.options;
    o.DoublePrecisionFloatShaderOps = TRUE;
    o.OutputMergerLogicOp = TRUE;
    o.MinPrecisionSupport = D3D12_SHADER_MIN_PRECISION_SUPPORT_16_BIT;
    o.TiledResourcesTier = D3D12_TILED_RESOURCES_TIER_2;
    o.ResourceBindingTier = D3D12_RESOURCE_BINDING_TIER_3;
    o.PSSpecifiedStencilRefSupported = TRUE;
    o.TypedUAVLoadAdditionalFormats = TRUE;
    o.ROVsSupported = FALSE;
    o.ConservativeRasterizationTier = D3D12_CONSERVATIVE_RASTERIZATION_TIER_1;
    o.MaxGPUVirtualAddressBitsPerResource = 40;
    o.StandardSwizzle64KBSupported = FALSE;
    o.CrossNodeSharingTier = D3D12_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED;
    o.CrossAdapterRowMajorTextureSupported = FALSE;
    o.VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation = TRUE;
    o.ResourceHeapTier = D3D12_RESOURCE_HEAP_TIER_2;
    a.options1 = {TRUE, 32, 64, 2560, TRUE, TRUE};
    a.options3.CopyQueueTimestampQueriesSupported = TRUE;
    a.options3.BarycentricsSupported = FALSE;
    a.options4.MSAA64KBAlignedTextureSupported = TRUE;
    a.options4.Native16BitShaderOpsSupported = TRUE;
    a.options5.SRVOnlyTiledResourceTier3 = FALSE;
    a.options5.RenderPassesTier = D3D12_RENDER_PASS_TIER_0;
    a.options5.RaytracingTier = D3D12_RAYTRACING_TIER_1_1;
    a.options9.AtomicInt64OnTypedResourceSupported = TRUE;
    a.options9.AtomicInt64OnGroupSharedSupported = TRUE;
    a.options9.DerivativesInMeshAndAmplificationShadersSupported = TRUE;
    a.options11.AtomicInt64OnDescriptorHeapResourceSupported = TRUE;
    a.options12.EnhancedBarriersSupported = TRUE;
    a.options12.RelaxedFormatCastingSupported = TRUE;
    a.options13 = {TRUE, TRUE, FALSE, TRUE, TRUE, TRUE};
    a.serialization.HeapSerializationTier = D3D12_HEAP_SERIALIZATION_TIER_10;
    return a;
}

const Answers* g_answers = nullptr;
const BC250_VKD3D_DEVICE_CREATE_INFO* g_info_seen = nullptr;
int g_calls = 0;
UINT32 g_queries = 0;
D3D_SHADER_MODEL g_model_asked = static_cast<D3D_SHADER_MODEL>(0);

template <class T> void answer(BC250_VKD3D_FEATURE_QUERY& q, const T& value) {
    if (q.DataSize != sizeof(T)) {
        q.Result = E_INVALIDARG;
        return;
    }
    std::memcpy(q.pData, &value, sizeof(T));
    q.Result = S_OK;
}

HRESULT APIENTRY stub_query(const BC250_VKD3D_DEVICE_CREATE_INFO* info, UINT32 count, BC250_VKD3D_FEATURE_QUERY* queries) {
    ++g_calls;
    g_info_seen = info;
    g_queries = count;
    const Answers& a = *g_answers;
    for (UINT32 i = 0; i < count; ++i) {
        BC250_VKD3D_FEATURE_QUERY& q = queries[i];
        const auto feature = static_cast<D3D12_FEATURE>(q.Feature);
        q.Result = DXGI_ERROR_UNSUPPORTED;
        if (q.Reserved) {
            q.Result = E_INVALIDARG;
            continue;
        }
        if (static_cast<int>(feature) == a.unsupported) continue;
#if defined(D3D12DDI_BUILD_VERSION_0119)
        if (feature == engine_ddi::tight::feature) { answer(q, a.tight_alignment); continue; }
#endif
        if (q.Feature == BC250_VKD3D_FEATURE_VIEW_INSTANCING_CONTRACT) {
            if (a.view_contract.Revision) answer(q, a.view_contract);
            continue;
        }
        if (q.Feature == BC250_VKD3D_FEATURE_VRS_CONTRACT) {
            if (!a.vrs_contract_unsupported && a.vrs_contract.Revision) answer(q, a.vrs_contract);
            continue;
        }
        if (q.Feature == native12::sm610::kFeatureVariableGroupSharedLimits) {
            if (!a.sm610_features_unsupported) answer(q, a.variable_groupshared);
            continue;
        }
        if (q.Feature == native12::sm610::kFeatureDebugBreak) {
            if (!a.sm610_features_unsupported) answer(q, a.debug_break);
            continue;
        }
        if (q.Feature == native12::sm610::kFeatureLinearAlgebraSupport) {
            if (!a.sm610_features_unsupported) answer(q, a.linear_algebra);
            continue;
        }
        if (q.Feature == native12::sm610::kFeatureLinearAlgebraOperationEnumeration) {
            if (!a.sm610_features_unsupported &&
                a.linear_algebra.LinearAlgebraTier >= native12::sm610::kLinearAlgebraTier1_0 &&
                q.DataSize == sizeof(native12::sm610::LinearAlgebraOperationEnumerationHeader) && q.pData) {
                auto* h = static_cast<native12::sm610::LinearAlgebraOperationEnumerationHeader*>(q.pData);
                if (h->OperationType == native12::sm610::kLinearAlgebraOpMatrixConstruction ||
                    h->OperationType == native12::sm610::kLinearAlgebraOpWaveMatrixMultiply ||
                    h->OperationType == native12::sm610::kLinearAlgebraOpThreadVectorMatrixMultiply) {
                    if (h->pEntries && h->NumEntries < 1u) {
                        h->NumEntries = 1u;
                        q.Result = E_INVALIDARG;
                    } else {
                        if (h->pEntries) {
                            std::memset(h->pEntries, 0,
                                        native12::sm610::kLinearAlgebraOperationEntryStrides[h->OperationType]);
                        }
                        h->NumEntries = 1u;
                        q.Result = S_OK;
                    }
                } else if (h->OperationType < native12::sm610::kLinearAlgebraOperationTypeCount) {
                    h->NumEntries = 0u;
                    q.Result = S_OK;
                } else {
                    q.Result = E_INVALIDARG;
                }
            }
            continue;
        }
        if (q.Feature == native12::sm610::kFeatureUavOfDepthStencil) {
            if (!a.sm610_features_unsupported) answer(q, a.uav_of_depth_stencil);
            continue;
        }
        if (q.Feature == BC250_VKD3D_FEATURE_SURFACE_EQUATIONS) {
            auto* d = static_cast<BC250_VKD3D_SURFACE_EQUATIONS*>(q.pData);
            if (!d || q.DataSize != sizeof(*d) || d->Revision != BC250_VKD3D_SURFACE_REVISION || d->Reserved ||
                (d->Capacity && !d->Equations)) {
                q.Result = E_INVALIDARG;
                continue;
            }
            if (FAILED(a.surface_equations_hr)) {
                d->Count = 0;
                q.Result = a.surface_equations_hr;
                continue;
            }
            const UINT32 copy = a.surface_equation_count < d->Capacity ? a.surface_equation_count : d->Capacity;
            if (copy && a.surface_equations)
                std::memcpy(d->Equations, a.surface_equations, size_t{copy} * sizeof(BC250_VKD3D_SURFACE_EQUATION));
            d->Count = a.surface_equation_count;
            q.Result = a.surface_equation_count > d->Capacity ? S_FALSE : S_OK;
            continue;
        }
        switch (feature) {
        case D3D12_FEATURE_FEATURE_LEVELS: {
            if (q.DataSize != sizeof(D3D12_FEATURE_DATA_FEATURE_LEVELS)) { q.Result = E_INVALIDARG; break; }
            auto* d = static_cast<D3D12_FEATURE_DATA_FEATURE_LEVELS*>(q.pData);
            D3D_FEATURE_LEVEL best = static_cast<D3D_FEATURE_LEVEL>(0);
            for (UINT l = 0; l < d->NumFeatureLevels; ++l)
                if (d->pFeatureLevelsRequested[l] <= a.max_level && d->pFeatureLevelsRequested[l] > best)
                    best = d->pFeatureLevelsRequested[l];
            d->MaxSupportedFeatureLevel = best;
            q.Result = S_OK;
            break;
        }
        case D3D12_FEATURE_SHADER_MODEL: {
            if (q.DataSize != sizeof(D3D12_FEATURE_DATA_SHADER_MODEL)) { q.Result = E_INVALIDARG; break; }
            auto* d = static_cast<D3D12_FEATURE_DATA_SHADER_MODEL*>(q.pData);
            g_model_asked = d->HighestShaderModel;
            if (d->HighestShaderModel > a.max_model) d->HighestShaderModel = a.max_model;
            if (a.raw_model) d->HighestShaderModel = static_cast<D3D_SHADER_MODEL>(a.raw_model);
            q.Result = S_OK;
            break;
        }
        case D3D12_FEATURE_ARCHITECTURE1: answer(q, a.architecture); break;
        case D3D12_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT: answer(q, a.gpu_va); break;
        case D3D12_FEATURE_D3D12_OPTIONS: answer(q, a.options); break;
        case D3D12_FEATURE_D3D12_OPTIONS1: answer(q, a.options1); break;
        case D3D12_FEATURE_D3D12_OPTIONS2: answer(q, a.options2); break;
        case D3D12_FEATURE_D3D12_OPTIONS3: answer(q, a.options3); break;
        case D3D12_FEATURE_D3D12_OPTIONS4: answer(q, a.options4); break;
        case D3D12_FEATURE_D3D12_OPTIONS5: answer(q, a.options5); break;
        case D3D12_FEATURE_D3D12_OPTIONS6: answer(q, a.options6); break;
        case D3D12_FEATURE_D3D12_OPTIONS7: answer(q, a.options7); break;
        case D3D12_FEATURE_D3D12_OPTIONS9: answer(q, a.options9); break;
        case D3D12_FEATURE_D3D12_OPTIONS10: answer(q, a.options10); break;
        case D3D12_FEATURE_D3D12_OPTIONS11: answer(q, a.options11); break;
        case D3D12_FEATURE_D3D12_OPTIONS12: answer(q, a.options12); break;
        case D3D12_FEATURE_D3D12_OPTIONS13: answer(q, a.options13); break;
        case D3D12_FEATURE_D3D12_OPTIONS14: answer(q, a.options14); break;
#if defined(D3D12DDI_BUILD_VERSION_0119)
        case D3D12_FEATURE_D3D12_OPTIONS19: answer(q, a.options19); break;
#endif
        case D3D12_FEATURE_D3D12_OPTIONS21: answer(q, a.options21); break;
        case D3D12_FEATURE_SERIALIZATION: answer(q, a.serialization); break;
        case D3D12_FEATURE_SHADER_CACHE: answer(q, a.shader_cache); break;
        default: break;
        }
    }
    return S_OK;
}

BC250_VKD3D_ENGINE_FUNCS stub_funcs() {
    BC250_VKD3D_ENGINE_FUNCS f{};
    f.Size = sizeof(f);
    f.AbiVersion = kAbi12;
    f.QueryAdapterCaps = stub_query;
    return f;
}

engine_ddi::AdapterCaps* query_stub(const Answers& a, const BC250_VKD3D_DEVICE_CREATE_INFO& info, const char* what) {
    g_answers = &a;
    g_calls = 0;
    const BC250_VKD3D_ENGINE_FUNCS funcs = stub_funcs();
    engine_ddi::AdapterCaps* caps = nullptr;
    const HRESULT hr = engine_ddi::query_adapter_caps(&funcs, &info, &caps);
    check(hr == S_OK && caps && g_calls == 1 && g_info_seen == &info,
          "%s: query_adapter_caps asks the engine once, with the shell's create info (hr %08lx, %d calls, %u queries)",
          what, static_cast<unsigned long>(hr), g_calls, g_queries);
    return hr == S_OK ? caps : nullptr;
}

D3D12DDI_3DPIPELINELEVEL level_1074(const engine_ddi::AdapterCaps* caps, D3D12DDI_3DPIPELINELEVEL highest, HRESULT& hr) {
    D3D12DDI_3DPIPELINESUPPORT1_DATA_0081 d;
    std::memset(&d, 0xEE, sizeof(d));
    d.HighestRuntimeSupportedFeatureLevel = highest;
    hr = get(caps, D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1, d);
    return d.HighestRuntimeSupportedFeatureLevel == highest ? d.MaximumDriverSupportedFeatureLevel
                                                             : static_cast<D3D12DDI_3DPIPELINELEVEL>(0);
}

// 1003 TEXTURE_LAYOUT_SETS (20 bytes, pInfo {D3D12DDI_TL_ROW_MAJOR, unit}) for every functional unit, and 1061
// SWIZZLE_PATTERN. 1003 states the row-major data of buffers on every unit: entry 0 covers every element size with
// alignment 1, entry 1 is unused. A device-dependent swizzle count of 0 in 1060 means no swizzle pattern index.
void check_layout_sets(const engine_ddi::AdapterCaps* caps, const char* what) {
    D3D12DDI_TEXTURE_LAYOUT_CAPS_0026 layout;
    std::memset(&layout, 0xEE, sizeof(layout));
    const HRESULT hr60 = get(caps, D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT, layout);
    check(hr60 == S_OK && !layout.SupportsRowMajorTexture && layout.DeviceDependentSwizzleCount == 0,
          "%s: 1060 reports no row-major texture and no device-dependent swizzle pattern", what);
    D3D12DDI_ROW_MAJOR_LAYOUT_CAPS expected{};
    expected.SubCaps[0].MaxElementSize = 0xFFFF;
    expected.SubCaps[0].BaseOffsetAlignment = 1;
    expected.SubCaps[0].PitchAlignment = 1;
    expected.SubCaps[0].DepthPitchAlignment = 1;
    const D3D12DDI_FUNCTIONAL_UNIT units[] = {D3D12DDI_FUNCUNIT_COMBINED, D3D12DDI_FUNCUNIT_COPY_SRC,
                                              D3D12DDI_FUNCUNIT_COPY_DST};
    for (const D3D12DDI_FUNCTIONAL_UNIT unit : units) {
        UINT key[2] = {D3D12DDI_TL_ROW_MAJOR, static_cast<UINT>(unit)};
        D3D12DDI_ROW_MAJOR_LAYOUT_CAPS sets;
        std::memset(&sets, 0xEE, sizeof(sets));
        const HRESULT hr = get(caps, D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS, sets, key, 20);
        check(hr == S_OK && !std::memcmp(&sets, &expected, sizeof(expected)) && key[0] == D3D12DDI_TL_ROW_MAJOR &&
                  key[1] == static_cast<UINT>(unit),
              "%s: 1003 TEXTURE_LAYOUT_SETS, DataSize 20, pInfo {ROW_MAJOR, unit %d}: SubCaps[0] 0xFFFF with "
              "alignments 1, SubCaps[1] zero, Flags NONE (hr %08lx, SubCaps[0].MaxElementSize %u)",
              what, static_cast<int>(unit), static_cast<unsigned long>(hr),
              static_cast<unsigned>(sets.SubCaps[0].MaxElementSize));
    }
    D3D12DDI_ROW_MAJOR_LAYOUT_CAPS sets;
    std::memset(&sets, 0xEE, sizeof(sets));
    HRESULT hr = get(caps, D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS, sets);
    check(hr == E_INVALIDARG && untouched(&sets, sizeof(sets)), "%s: 1003 with pInfo NULL: E_INVALIDARG, nothing written",
          what);
    UINT index = 0;
    D3D12DDI_SWIZZLE_PATTERN_DESC_0022 pattern;
    std::memset(&pattern, 0xEE, sizeof(pattern));
    hr = get(caps, D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN, pattern, &index);
    check(hr == E_INVALIDARG && untouched(&pattern, sizeof(pattern)) && layout.DeviceDependentSwizzleCount == 0,
          "%s: 1061 SWIZZLE_PATTERN, %zu bytes, index 0: E_INVALIDARG, nothing written, as 1060 counts 0 patterns",
          what, sizeof(pattern));
}

// 1057 PROTECTED_RESOURCE_SESSION_SUPPORT (8 bytes, NodeIndex 0), 1069 EXECUTECOMMANDLISTS_PARALLELISM (BOOL):
// constant shell "none" answers; 1071 SUPPORT_BATCHED_MARKERS reads AdapterCaps (default FALSE when caps != null,
// E_INVALIDARG when caps == null).
void check_none_types(const engine_ddi::AdapterCaps* caps, const char* what) {
    D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_DATA_0030 session;
    std::memset(&session, 0xEE, sizeof(session));
    session.NodeIndex = 0;
    const HRESULT hr57 = get(caps, D3D12DDICAPS_TYPE_0030_PROTECTED_RESOURCE_SESSION_SUPPORT, session);
    BOOL parallel;
    std::memset(&parallel, 0xEE, sizeof(parallel));
    const HRESULT hr69 = get(caps, D3D12DDICAPS_TYPE_EXECUTECOMMANDLISTS_PARALLELISM, parallel);
    BOOL markers;
    std::memset(&markers, 0xEE, sizeof(markers));
    const HRESULT hr71 = get(caps, D3D12DDICAPS_TYPE_0073_SUPPORT_BATCHED_MARKERS, markers);
    const bool ok71 = caps ? (hr71 == S_OK && markers == FALSE) : (hr71 == E_INVALIDARG && untouched(&markers, sizeof(markers)));
    check(hr57 == S_OK && session.NodeIndex == 0 &&
              session.Support == D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_FLAG_0030_NONE && hr69 == S_OK &&
              parallel == FALSE && ok71,
          "%s: 1057 (%zu bytes, node 0) Support NONE; 1069 (%zu bytes) FALSE; 1071 %s", what, sizeof(session),
          sizeof(BOOL), caps ? "FALSE" : "E_INVALIDARG (no caps)");
}

HRESULT APIENTRY refusing_query(const BC250_VKD3D_DEVICE_CREATE_INFO*, UINT32, BC250_VKD3D_FEATURE_QUERY*) {
    ++g_calls;
    return E_INVALIDARG; // the engine found no Vulkan physical device with the adapter's LUID (BD-331)
}

// BD-331: an engine that refuses the adapter leaves no AdapterCaps. The types that read the engine then fail, and
// every other type keeps the shell's constant answer: one failed engine query does not decide unrelated types.
void test_no_engine_caps(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    BC250_VKD3D_ENGINE_FUNCS funcs = stub_funcs();
    funcs.QueryAdapterCaps = refusing_query;
    g_calls = 0;
    engine_ddi::AdapterCaps* caps = nullptr;
    const HRESULT query = engine_ddi::query_adapter_caps(&funcs, &info, &caps);
    check(query == E_INVALIDARG && !caps && g_calls == 1,
          "no engine caps: the engine's refusal is returned and no caps exist (hr %08lx)",
          static_cast<unsigned long>(query));

    HRESULT hr;
    (void)level_1074(nullptr, D3D12DDI_3DPIPELINELEVEL_12_2, hr);
    check(hr == E_INVALIDARG, "no engine caps: 1074 reads the engine and fails with E_INVALIDARG (hr %08lx)",
          static_cast<unsigned long>(hr));
    D3D12DDI_3DPIPELINELEVEL old;
    std::memset(&old, 0xEE, sizeof(old));
    hr = get(nullptr, D3D12DDICAPS_TYPE_3DPIPELINESUPPORT, old);
    check(hr == E_INVALIDARG && untouched(&old, sizeof(old)),
          "no engine caps: 1007 fails with E_INVALIDARG, nothing written (hr %08lx)", static_cast<unsigned long>(hr));

    UINT key[2] = {D3D12DDI_TL_ROW_MAJOR, static_cast<UINT>(D3D12DDI_FUNCUNIT_COMBINED)};
    D3D12DDI_ROW_MAJOR_LAYOUT_CAPS sets;
    std::memset(&sets, 0xEE, sizeof(sets));
    hr = get(nullptr, D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS, sets, key, 20);
    check(hr == S_OK && sets.SubCaps[0].MaxElementSize == 0xFFFF && sets.SubCaps[0].PitchAlignment == 1,
          "no engine caps: 1003 keeps its constant answer (hr %08lx)", static_cast<unsigned long>(hr));
    check_none_types(nullptr, "no engine caps");
    UINT64 unknown;
    std::memset(&unknown, 0xEE, sizeof(unknown));
    hr = get(nullptr, static_cast<D3D12DDICAPS_TYPE>(1100), unknown);
    check(hr == E_NOTIMPL && untouched(&unknown, sizeof(unknown)),
          "no engine caps: an unknown type is E_NOTIMPL as with caps, not the engine's failure (hr %08lx)",
          static_cast<unsigned long>(hr));

    check(engine_ddi::caps_type_reads_engine(D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1) &&
              engine_ddi::caps_type_reads_engine(D3D12DDICAPS_TYPE_3DPIPELINESUPPORT) &&
              engine_ddi::caps_type_reads_engine(D3D12DDICAPS_TYPE_0011_SHADER_MODELS) &&
              engine_ddi::caps_type_reads_engine(D3D12DDICAPS_TYPE_0073_SUPPORT_BATCHED_MARKERS) &&
              engine_ddi::caps_type_reads_engine(1099) &&
              engine_ddi::caps_type_reads_engine(native12::sm610::kCapsVariableGroupSharedLimits) &&
              engine_ddi::caps_type_reads_engine(native12::sm610::kCapsDebugBreak) &&
              engine_ddi::caps_type_reads_engine(native12::sm610::kCapsUavOfDepthStencil) &&
              engine_ddi::caps_type_reads_engine(native12::sm610::kCapsLinearAlgebraSupport) &&
              engine_ddi::caps_type_reads_engine(native12::sm610::kCapsLinearAlgebraMatrixOperationSupport) &&
              engine_ddi::caps_type_reads_engine(native12::sm610::kCapsLinearAlgebraOperationEnumeration) &&
              engine_ddi::caps_type_reads_engine(native12::sm610::kCapsLinearAlgebraQueryForms) &&
              !engine_ddi::caps_type_reads_engine(D3D12DDICAPS_TYPE_EXECUTECOMMANDLISTS_PARALLELISM) &&
              !engine_ddi::caps_type_reads_engine(D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS) &&
              !engine_ddi::caps_type_reads_engine(1100),
          "caps_type_reads_engine: 1074, 1007, 1012, 1071, 1099, 1104/1106/1108/1110/1111/1114/1115 read the engine; 1069, 1003, 1100 do not");
}

void test_stub(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    // A 1.1 function table (the shell asked GetFuncs for 1.1): no QueryAdapterCaps, refused before any call.
    {
        BC250_VKD3D_ENGINE_FUNCS funcs = stub_funcs();
        funcs.AbiVersion = (1u << 16) | 1u;
        funcs.QueryAdapterCaps = nullptr;
        engine_ddi::AdapterCaps* caps = reinterpret_cast<engine_ddi::AdapterCaps*>(uintptr_t{1});
        check(engine_ddi::query_adapter_caps(&funcs, &info, &caps) == E_INVALIDARG && !caps,
              "an ABI 1.1 function table is refused (GetFuncs must be asked for 1.2)");
    }

    const Answers a12_0 = fl12_0();
    engine_ddi::AdapterCaps* caps = query_stub(a12_0, info, "FL12_0 engine");
    if (!caps) return;
#if defined(D3D12DDI_BUILD_VERSION_0119)
    check(g_queries == 30, "one batch of 30 features including OPTIONS6, OPTIONS10, VRS contract, tight alignment, OPTIONS19, Agility 1.621 (72/74/77/81) and surface equations (%u)",
          g_queries);
#else
    check(g_queries == 28, "one batch of 28 features including OPTIONS6, OPTIONS10, VRS contract, view contract, Agility 1.621 (72/74/77/81) and surface equations (%u)",
          g_queries);
#endif
    check(g_model_asked == static_cast<D3D_SHADER_MODEL>(native12::sm610::kApiShaderModel),
          "SHADER_MODEL is asked with 6_10 (0x6a) as the highest model (%x)",
          static_cast<unsigned>(g_model_asked));

    // The two calls of M768, exact sizes.
    HRESULT hr = E_FAIL;
    D3D12DDI_3DPIPELINELEVEL level = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr);
    check(hr == S_OK && level == D3D12DDI_3DPIPELINELEVEL_12_0,
          "1074 3DPIPELINESUPPORT1, DataSize 8, runtime highest 12_2: driver maximum 12_0 (hr %08lx, level %d)",
          static_cast<unsigned long>(hr), static_cast<int>(level));
    level = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_11_1, hr);
    check(hr == S_OK && level == D3D12DDI_3DPIPELINELEVEL_11_1,
          "1074, runtime highest 11_1: the runtime's level bounds the answer (hr %08lx, level %d)",
          static_cast<unsigned long>(hr), static_cast<int>(level));
    D3D12DDI_3DPIPELINELEVEL l1007;
    std::memset(&l1007, 0xEE, sizeof(l1007));
    hr = get(caps, D3D12DDICAPS_TYPE_3DPIPELINESUPPORT, l1007);
    check(hr == S_OK && l1007 == D3D12DDI_3DPIPELINELEVEL_12_0,
          "1007 3DPIPELINESUPPORT, DataSize 4: pData is the level itself, 12_0 (hr %08lx, level %d)",
          static_cast<unsigned long>(hr), static_cast<int>(l1007));

    // Exact sizes only: the other call's size is refused and nothing is written.
    uint8_t raw[16];
    std::memset(raw, 0xEE, sizeof(raw));
    D3D12DDIARG_GETCAPS r{D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1, nullptr, raw, 4};
    hr = engine_ddi::build_caps(caps, kDdi, &r);
    const bool r1074 = hr == E_INVALIDARG && untouched(raw, sizeof(raw));
    r = {D3D12DDICAPS_TYPE_3DPIPELINESUPPORT, nullptr, raw, 8};
    hr = engine_ddi::build_caps(caps, kDdi, &r);
    check(r1074 && hr == E_INVALIDARG && untouched(raw, sizeof(raw)),
          "1074 with 4 bytes and 1007 with 8 bytes: E_INVALIDARG, nothing written");
    UINT node0 = 0;
    r = {D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES, &node0, raw, sizeof(D3D12DDI_COMMAND_QUEUE_FLAGS)};
    hr = engine_ddi::build_caps(caps, kDdi, &r);
    D3D12DDI_COMMAND_QUEUE_FLAGS flags;
    std::memcpy(&flags, raw, sizeof(flags));
    check(hr == S_OK && flags == (D3D12DDI_COMMAND_QUEUE_FLAG_3D | D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE |
                                  D3D12DDI_COMMAND_QUEUE_FLAG_COPY) &&
              untouched(raw + sizeof(flags), sizeof(raw) - sizeof(flags)) && node0 == 0,
          "1059 CPU_PAGE_TABLE_FALSE_POSITIVES, node 0, 4 bytes: 3D, COMPUTE and COPY (hr %08lx, flags 0x%x)",
          static_cast<unsigned long>(hr), static_cast<unsigned>(flags));
    std::memset(raw, 0xEE, sizeof(raw));
    UINT node1 = 1;
    r = {D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES, &node1, raw, sizeof(D3D12DDI_COMMAND_QUEUE_FLAGS)};
    hr = engine_ddi::build_caps(caps, kDdi, &r);
    const bool node_refused = hr == E_INVALIDARG && untouched(raw, sizeof(raw));
    r = {D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES, nullptr, raw, sizeof(D3D12DDI_COMMAND_QUEUE_FLAGS)};
    hr = engine_ddi::build_caps(caps, kDdi, &r);
    const bool null_refused = hr == E_INVALIDARG && untouched(raw, sizeof(raw));
    r = {D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES, &node0, raw, 8};
    hr = engine_ddi::build_caps(caps, kDdi, &r);
    check(node_refused && null_refused && hr == E_INVALIDARG && untouched(raw, sizeof(raw)),
          "1059 with node 1, with pInfo NULL and with 8 bytes: E_INVALIDARG, nothing written");
    BOOL compute_only = FALSE;
    r = {D3D12DDICAPS_TYPE_0033_ADAPTER_COMPUTE_ONLY, nullptr, raw, sizeof(compute_only)};
    hr = engine_ddi::build_caps(caps, kDdi, &r);
    check(hr == E_NOTIMPL && untouched(raw, sizeof(raw)), "unanswered type 1066: E_NOTIMPL, nothing written (hr %08lx)",
          static_cast<unsigned long>(hr));
    r = {D3D12DDICAPS_TYPE_3DPIPELINESUPPORT, nullptr, raw, 4};
    hr = engine_ddi::build_caps(caps, 91, &r);
    const bool refused91 = hr == E_INVALIDARG && untouched(raw, sizeof(raw));
    hr = engine_ddi::build_caps(caps, kDdi + 1, &r);
    check(refused91 && hr == E_INVALIDARG && untouched(raw, sizeof(raw)),
          "a ddi_version outside the compiled ladder: E_INVALIDARG");
    hr = engine_ddi::build_caps(caps, D3D12DDI_BUILD_VERSION_0093, &r);
    D3D12DDI_3DPIPELINELEVEL l93;
    std::memcpy(&l93, raw, sizeof(l93));
    check(hr == S_OK && l93 == D3D12DDI_3DPIPELINELEVEL_12_0 && untouched(raw + 4, sizeof(raw) - 4),
          "ddi_version 93: the same layouts are answered (1007 12_0)");
    std::memset(raw, 0xEE, sizeof(raw));
    hr = engine_ddi::build_caps(caps, D3D12DDI_BUILD_VERSION_0092, &r);
    D3D12DDI_3DPIPELINELEVEL l92;
    std::memcpy(&l92, raw, sizeof(l92));
    check(hr == S_OK && l92 == D3D12DDI_3DPIPELINELEVEL_12_0 && untouched(raw + 4, sizeof(raw) - 4),
          "ddi_version 92: the 0092 layouts are still answered (1007 12_0)");

    // 1012 SHADER_MODELS: the count first, then the list.
    UINT n = 0;
    D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 sm{&n, nullptr};
    hr = get(caps, D3D12DDICAPS_TYPE_0011_SHADER_MODELS, sm);
    D3D12DDI_SHADER_MODEL models[8];
    std::memset(models, 0xEE, sizeof(models));
    UINT cap = 8;
    D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 list{&cap, models};
    const HRESULT hr_list = get(caps, D3D12DDICAPS_TYPE_0011_SHADER_MODELS, list);
    check(hr == S_OK && n == 8 && hr_list == S_OK && cap == 8 && models[0] == D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011 &&
              models[7] == D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082,
          "1012 SHADER_MODELS, 16 bytes, engine at 6_6: 8 models, 5_1 to 6_6 (count %u)", n);

    // 1006 D3D12_OPTIONS: pass-through tiers and the documented clamps.
    D3D12DDI_D3D12_OPTIONS_DATA_0089 o;
    std::memset(&o, 0xEE, sizeof(o));
    hr = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, o);
    check(hr == S_OK && o.ResourceBindingTier == D3D12DDI_RESOURCE_BINDING_TIER_3 &&
              o.TiledResourcesTier == D3D12DDI_TILED_RESOURCES_TIER_2 &&
              o.ConservativeRasterizationTier == D3D12DDI_CONSERVATIVE_RASTERIZATION_TIER_1 &&
              o.ResourceHeapTier == D3D12DDI_RESOURCE_HEAP_TIER_2 && o.OutputMergerLogicOp &&
              o.VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation &&
              o.CopyQueueTimestampQueriesSupported && !o.BarycentricsSupported && o.ReservedBufferPlacementSupported,
          "1006 D3D12_OPTIONS, 124 bytes: tiers and flags from OPTIONS, OPTIONS3 and OPTIONS4");
    check(o.RaytracingTier == D3D12DDI_RAYTRACING_TIER_1_1 && o.EnhancedBarriersSupported &&
              o.MeshShaderTier == D3D12DDI_MESH_SHADER_TIER_NOT_SUPPORTED &&
              o.VariableShadingRateTier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED &&
              o.SamplerFeedbackTier == D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED &&
              o.RenderPassTier == D3D12DDI_RENDER_PASS_TIER_NOT_SUPPORTED && !o.DepthBoundsTestSupported &&
              o.WriteBufferImmediateQueueFlags == D3D12DDI_COMMAND_QUEUE_FLAG_NONE && !o.DriverManagedShaderCachePresent,
          "1006: the engine's raytracing 1.1 and its enhanced barriers are reported, the fields whose slots are "
          "still fail-safes are not, an engine at render pass tier 0 and with no immediate-write list type gets "
          "neither, and an engine without VK_EXT_mesh_shader gets no mesh shader tier");
    check(o.ViewInstancingTier == D3D12DDI_VIEW_INSTANCING_TIER_NOT_SUPPORTED &&
              o.ProgrammableSamplePositionsTier == D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_NOT_SUPPORTED,
          "1006: an engine that reports no depth bounds test, no view instancing, and no sample positions gets none "
          "(view tier %d, sample tier %d)",
          static_cast<int>(o.ViewInstancingTier), static_cast<int>(o.ProgrammableSamplePositionsTier));

    D3D12DDI_SHADER_CAPS_0084 s;
    std::memset(&s, 0xEE, sizeof(s));
    hr = get(caps, D3D12DDICAPS_TYPE_SHADER, s);
    check(hr == S_OK && s.MinPrecision == D3D12DDI_SHADER_MIN_PRECISION_16_BIT && s.DoubleOps && s.WaveOps &&
              s.WaveLaneCountMin == 32 && s.WaveLaneCountMax == 64 && s.TotalLaneCount == 2560 && s.Int64Ops &&
              s.Native16BitOps && s.AtomicInt64OnTypedResource && s.AtomicInt64OnGroupShared &&
              s.AtomicInt64OnDescriptorHeapResource && !s.ROVs && !s.DerivativesInMeshAndAmplificationShaders &&
              s.WaveMMATier == D3D12DDI_WAVE_MMA_TIER_NOT_SUPPORTED,
          "1004 SHADER, 64 bytes: OPTIONS, OPTIONS1, OPTIONS4, OPTIONS9 and OPTIONS11");

    D3D12DDI_ARCHITECTURE_INFO_DATA arch;
    std::memset(&arch, 0xEE, sizeof(arch));
    const HRESULT hr_arch = get(caps, D3D12DDICAPS_TYPE_ARCHITECTURE_INFO, arch);
    UINT node = 0;
    D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041 mem;
    std::memset(&mem, 0xEE, sizeof(mem));
    hr = get(caps, D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE, mem, &node);
    check(hr_arch == S_OK && !arch.TileBasedDeferredRenderer && hr == S_OK && mem.UMA && !mem.CacheCoherent &&
              !mem.IOCoherent && mem.HeapSerializationTier == D3D12DDI_HEAP_SERIALIZATION_TIER_0041_1 &&
              mem.ResourceSerializationTier == D3D12DDI_RESOURCE_SERIALIZATION_TIER_0041_0,
          "1005 ARCHITECTURE_INFO and 1002 MEMORY_ARCHITECTURE (node 0): ARCHITECTURE1 and SERIALIZATION");

    D3D12DDI_GPUVA_CAPS_0004 va;
    std::memset(&va, 0xEE, sizeof(va));
    hr = get(caps, D3D12DDICAPS_TYPE_GPUVA_CAPS, va, &node);
    check(hr == S_OK && va.MaxGPUVirtualAddressBitsPerResource == 40, "1009 GPUVA_CAPS: 40 bits per resource");

    D3D12DDI_TEXTURE_LAYOUT_CAPS_0026 layout;
    std::memset(&layout, 0xEE, sizeof(layout));
    hr = get(caps, D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT, layout);
    D3D12DDICAPS_UMD_BASED_COMMAND_QUEUE_PRIORITY_DATA_0023 prio;
    std::memset(&prio, 0xEE, sizeof(prio));
    const HRESULT hr_prio = get(caps, D3D12DDICAPS_TYPE_0023_UMD_BASED_COMMAND_QUEUE_PRIORITY, prio);
    D3D12DDICAPS_HARDWARE_SCHEDULING_CAPS_0050 sched;
    std::memset(&sched, 0xEE, sizeof(sched));
    const HRESULT hr_sched = get(caps, D3D12DDICAPS_TYPE_0050_HARDWARE_SCHEDULING_CAPS, sched);
    check(hr == S_OK && !layout.DeviceDependentLayoutCount && !layout.DeviceDependentSwizzleCount &&
              !layout.Supports64KStandardSwizzle && !layout.SupportsRowMajorTexture && hr_prio == S_OK &&
              prio.SupportedQueueFlagsForGlobalRealtimeQueues == D3D12DDI_COMMAND_QUEUE_FLAG_NONE && hr_sched == S_OK &&
              sched.ComputeQueuesPer3DQueue == 0,
          "1060 TEXTURE_LAYOUT, 1062 queue priority and 1067 scheduling: documented constants");
    check_layout_sets(caps, "FL12_0 engine");
    check_none_types(caps, "FL12_0 engine");
    {
        BOOL bm = FALSE;
        check(engine_ddi::set_batched_markers_supported(caps, true) == S_OK &&
                  get(caps, D3D12DDICAPS_TYPE_0073_SUPPORT_BATCHED_MARKERS, bm) == S_OK && bm == TRUE,
              "1071 SUPPORT_BATCHED_MARKERS: TRUE after set_batched_markers_supported(true)");
        check(engine_ddi::set_batched_markers_supported(caps, false) == S_OK &&
                  get(caps, D3D12DDICAPS_TYPE_0073_SUPPORT_BATCHED_MARKERS, bm) == S_OK && bm == FALSE,
              "1071 SUPPORT_BATCHED_MARKERS: FALSE after set_batched_markers_supported(false)");
    }

    D3D12DDI_OPTIONS_DATA_0090 o90;
    std::memset(&o90, 0xEE, sizeof(o90));
    const HRESULT hr90 = get(caps, D3D12DDICAPS_TYPE_OPTIONS_0090, o90);
    D3D12DDI_OPTIONS_DATA_0091 o91;
    std::memset(&o91, 0xEE, sizeof(o91));
    hr = get(caps, D3D12DDICAPS_TYPE_OPTIONS_0091, o91);
    check(hr90 == S_OK && o90.RelaxedFormatCastingSupported && hr == S_OK &&
              o91.UnrestrictedBufferTextureCopyPitchSupported && o91.UnrestrictedVertexElementAlignmentSupported &&
              !o91.InvertedViewportHeightFlipsYSupported && o91.InvertedViewportDepthFlipsZSupported,
          "1077 OPTIONS_0090 and 1078 OPTIONS_0091: OPTIONS12 and OPTIONS13");
    engine_ddi::free_adapter_caps(caps);

    // Feature level policy: an FL12_2 engine is reported as 12_1, an FL11_0 engine as 11_0, in both types.
    Answers a12_2 = fl12_0();
    a12_2.max_level = D3D_FEATURE_LEVEL_12_2;
    caps = query_stub(a12_2, info, "FL12_2 engine");
    if (caps) {
        level = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr);
        l1007 = static_cast<D3D12DDI_3DPIPELINELEVEL>(0);
        const HRESULT hr7 = get(caps, D3D12DDICAPS_TYPE_3DPIPELINESUPPORT, l1007);
        check(hr == S_OK && level == D3D12DDI_3DPIPELINELEVEL_12_1 && hr7 == S_OK && l1007 == D3D12DDI_3DPIPELINELEVEL_12_1,
              "FL12_2 engine: 1074 and 1007 report 12_1, the engine-ddi ceiling (%d, %d)", static_cast<int>(level),
              static_cast<int>(l1007));
        engine_ddi::free_adapter_caps(caps);
    }
    Answers a11 = fl12_0();
    a11.max_level = D3D_FEATURE_LEVEL_11_0;
    a11.unsupported = D3D12_FEATURE_D3D12_OPTIONS13;
    caps = query_stub(a11, info, "FL11_0 engine without OPTIONS13");
    if (caps) {
        level = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr);
        l1007 = static_cast<D3D12DDI_3DPIPELINELEVEL>(0);
        const HRESULT hr7 = get(caps, D3D12DDICAPS_TYPE_3DPIPELINESUPPORT, l1007);
        std::memset(&o91, 0xEE, sizeof(o91));
        const HRESULT hr91 = get(caps, D3D12DDICAPS_TYPE_OPTIONS_0091, o91);
        check(hr == S_OK && level == D3D12DDI_3DPIPELINELEVEL_11_0 && hr7 == S_OK &&
                  l1007 == D3D12DDI_3DPIPELINELEVEL_11_0 && hr91 == S_OK &&
                  !o91.UnrestrictedBufferTextureCopyPitchSupported && !o91.InvertedViewportDepthFlipsZSupported,
              "FL11_0 engine: 1074 and 1007 report 11_0; an unanswered OPTIONS13 reports no support in 1078");
        engine_ddi::free_adapter_caps(caps);
    }
}

// ---- Memory architecture policy (1002) ------------------------------------------------------------------------------
using engine_ddi::MemoryArchitecturePolicy;
using engine_ddi::PolicyBool;
using Mem = D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041;

MemoryArchitecturePolicy policy() {
    MemoryArchitecturePolicy p{};
    p.size = sizeof(p);
    return p;
}

HRESULT get_1002(const engine_ddi::AdapterCaps* caps, Mem& m) {
    UINT node = 0;
    std::memset(&m, 0xEE, sizeof(m));
    return get(caps, D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE, m, &node);
}

bool same(const Mem& a, const Mem& b) { return !std::memcmp(&a, &b, sizeof(Mem)); }

// The 1002 answer and the other types around it, byte for byte, before and after policies.
struct Snapshot {
    Mem mem;
    D3D12DDI_ARCHITECTURE_INFO_DATA arch;
    D3D12DDI_D3D12_OPTIONS_DATA_0089 options;
};
bool snapshot(const engine_ddi::AdapterCaps* caps, Snapshot& s) {
    std::memset(&s, 0xEE, sizeof(s));
    return get_1002(caps, s.mem) == S_OK && get(caps, D3D12DDICAPS_TYPE_ARCHITECTURE_INFO, s.arch) == S_OK &&
           get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, s.options) == S_OK;
}
bool others_same(const Snapshot& a, const Snapshot& b) {
    return !std::memcmp(&a.arch, &b.arch, sizeof(a.arch)) && !std::memcmp(&a.options, &b.options, sizeof(a.options));
}

// Sets p, then reads 1002: S_OK and the answer, or the refusal and the answer that stayed.
HRESULT apply(engine_ddi::AdapterCaps* caps, const MemoryArchitecturePolicy& p, Mem& m) {
    const HRESULT hr = engine_ddi::set_memory_architecture_policy(caps, &p);
    get_1002(caps, m);
    return hr;
}

// The raytracing tier: reported by default, the engine's 1_1 as 1_1, never more than the engine says, and
// NOT_SUPPORTED once reporting is taken back. Nothing else of 1006 changes either way.
void test_raytracing_tier_reporting(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    const auto tier_with = [&](D3D12_RAYTRACING_TIER engine, const char* what, D3D12DDI_RAYTRACING_TIER expected) {
        Answers a = fl12_0();
        a.options5.RaytracingTier = engine;
        engine_ddi::AdapterCaps* caps = query_stub(a, info, what);
        if (!caps) return;
        D3D12DDI_D3D12_OPTIONS_DATA_0089 base{}, off{}, on{};
        HRESULT hr = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, base);
        const HRESULT hr_off = engine_ddi::set_raytracing_tier_reporting(caps, false);
        if (hr == S_OK) hr = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, off);
        const HRESULT hr_on = engine_ddi::set_raytracing_tier_reporting(caps, true);
        if (hr == S_OK) hr = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, on);
        D3D12DDI_D3D12_OPTIONS_DATA_0089 rest = base;
        rest.RaytracingTier = D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED;
        check(hr == S_OK && hr_on == S_OK && hr_off == S_OK && base.RaytracingTier == expected &&
                  off.RaytracingTier == D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED &&
                  !std::memcmp(&rest, &off, sizeof(off)) && !std::memcmp(&on, &base, sizeof(base)),
              "raytracing tier, %s: 1006 reports %d by default, NOT_SUPPORTED once taken back with the rest of "
              "1006 unchanged, and %d again after",
              what, static_cast<int>(expected), static_cast<int>(expected));
        engine_ddi::free_adapter_caps(caps);
    };
    tier_with(D3D12_RAYTRACING_TIER_1_1, "engine at 1_1", D3D12DDI_RAYTRACING_TIER_1_1);
    tier_with(static_cast<D3D12_RAYTRACING_TIER>(12), "engine at 1_2", D3D12DDI_RAYTRACING_TIER_1_1);
    tier_with(D3D12_RAYTRACING_TIER_1_0, "engine at 1_0", D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED);
    tier_with(D3D12_RAYTRACING_TIER_NOT_SUPPORTED, "engine without", D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED);
    check(engine_ddi::set_raytracing_tier_reporting(nullptr, true) == E_INVALIDARG,
          "raytracing tier reporting refused: null caps");
}

// The three answers the mesh shader tier decides, read in one go: 1006's tier and full range render target array
// index, 1004's mesh derivatives, and the driver maximum feature level, which the tier must not move.
struct MeshAnswer {
    HRESULT hr;
    D3D12DDI_MESH_SHADER_TIER tier;
    BOOL full_range;
    BOOL culled_primitives;
    BOOL derivatives;
    D3D12DDI_3DPIPELINELEVEL level;
    D3D12DDI_D3D12_OPTIONS_DATA_0089 options;
};
MeshAnswer mesh_answer(const engine_ddi::AdapterCaps* caps) {
    MeshAnswer m;
    std::memset(&m, 0xEE, sizeof(m));
    D3D12DDI_SHADER_CAPS_0084 s;
    std::memset(&s, 0xEE, sizeof(s));
    m.hr = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, m.options);
    const HRESULT hr_shader = get(caps, D3D12DDICAPS_TYPE_SHADER, s);
    HRESULT hr_level = E_FAIL;
    m.level = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr_level);
    if (m.hr == S_OK) m.hr = hr_shader;
    if (m.hr == S_OK) m.hr = hr_level;
    m.tier = m.options.MeshShaderTier;
    m.full_range = m.options.MeshShaderSupportsFullRangeRenderTargetArrayIndex;
    m.culled_primitives = m.options.MSPrimitivesPipelineStatisticIncludesCulledPrimitives;
    m.derivatives = s.DerivativesInMeshAndAmplificationShaders;
    return m;
}

// The same answer with the three mesh fields back at the floor: everything else of 1006 must be what an engine
// without mesh shaders answers.
bool rest_of_1006_unchanged(const MeshAnswer& m, const MeshAnswer& floor) {
    D3D12DDI_D3D12_OPTIONS_DATA_0089 rest = m.options;
    rest.MeshShaderTier = D3D12DDI_MESH_SHADER_TIER_NOT_SUPPORTED;
    rest.MeshShaderSupportsFullRangeRenderTargetArrayIndex = FALSE;
    rest.MSPrimitivesPipelineStatisticIncludesCulledPrimitives = FALSE;
    return !std::memcmp(&rest, &floor.options, sizeof(rest));
}

// The mesh shader tier: 1006 reports tier 1 exactly when the engine's OPTIONS7 answers tier 1 or higher and the
// reported shader model reaches 6_5, with 1006's full range render target array index, 1006's culled-primitives
// statistic flag (when OPTIONS12 answers D3D12_TRI_STATE_TRUE), and 1004's mesh derivatives behind the same
// condition. A higher tier of a later engine is reported as 1 (the only tier at 0092), an unanswered OPTIONS7 is
// NOT_SUPPORTED, and the tier moves neither the rest of 1006 nor the feature level.
void test_mesh_shader_tier(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    const auto engine_with = [](D3D12_MESH_SHADER_TIER tier) {
        Answers a = fl12_0();                 // OPTIONS9 derivatives are already TRUE there
        a.options7.MeshShaderTier = tier;
        a.options9.MeshShaderSupportsFullRangeRenderTargetArrayIndex = TRUE;
        a.options12.MSPrimitivesPipelineStatisticIncludesCulledPrimitives = D3D12_TRI_STATE_TRUE;
        return a;
    };

    // The floor: an engine whose Vulkan device has no VK_EXT_mesh_shader. The rest of this test compares with it.
    MeshAnswer floor{};
    {
        engine_ddi::AdapterCaps* caps =
            query_stub(engine_with(D3D12_MESH_SHADER_TIER_NOT_SUPPORTED), info, "engine without mesh shaders");
        if (!caps) return;
        floor = mesh_answer(caps);
        check(floor.hr == S_OK && floor.tier == D3D12DDI_MESH_SHADER_TIER_NOT_SUPPORTED && !floor.full_range &&
                  !floor.culled_primitives && !floor.derivatives && floor.level == D3D12DDI_3DPIPELINELEVEL_12_0,
              "mesh shaders, engine at NOT_SUPPORTED: 1006 reports no tier, no full range render target array "
              "index and no culled primitives flag, 1004 no derivatives, 1074 still 12_0 (tier %d)",
              static_cast<int>(floor.tier));
        engine_ddi::free_adapter_caps(caps);
    }

    // The engine's tier 1, and a later engine's higher tier, both reported as tier 1.
    const auto reports_tier_1 = [&](D3D12_MESH_SHADER_TIER engine, const char* what) {
        engine_ddi::AdapterCaps* caps = query_stub(engine_with(engine), info, what);
        if (!caps) return;
        const MeshAnswer m = mesh_answer(caps);
        check(m.hr == S_OK && m.tier == D3D12DDI_MESH_SHADER_TIER_1 && m.full_range && m.culled_primitives &&
                  m.derivatives && m.level == D3D12DDI_3DPIPELINELEVEL_12_0 && rest_of_1006_unchanged(m, floor),
              "mesh shaders, %s: 1006 reports tier 1 with full range render target array index of OPTIONS9 and "
              "culled primitives flag of OPTIONS12 and nothing else of 1006 moved, 1004 reports the derivatives of "
              "OPTIONS9, 1074 stays 12_0 (tier %d)",
              what, static_cast<int>(m.tier));
        engine_ddi::free_adapter_caps(caps);
    };
    reports_tier_1(D3D12_MESH_SHADER_TIER_1, "engine at tier 1");
    reports_tier_1(static_cast<D3D12_MESH_SHADER_TIER>(20), "engine at a tier above 1");

    // MSPrimitivesPipelineStatisticIncludesCulledPrimitives is TRUE only for D3D12_TRI_STATE_TRUE; FALSE and
    // UNKNOWN (and an unanswered OPTIONS12) map to FALSE without moving the rest of the mesh shader caps.
    const auto culled_primitives_off = [&](D3D12_TRI_STATE tri, const char* what) {
        Answers a = engine_with(D3D12_MESH_SHADER_TIER_1);
        a.options12.MSPrimitivesPipelineStatisticIncludesCulledPrimitives = tri;
        engine_ddi::AdapterCaps* caps = query_stub(a, info, what);
        if (!caps) return;
        const MeshAnswer m = mesh_answer(caps);
        check(m.hr == S_OK && m.tier == D3D12DDI_MESH_SHADER_TIER_1 && m.full_range && !m.culled_primitives &&
                  m.derivatives && m.level == D3D12DDI_3DPIPELINELEVEL_12_0 && rest_of_1006_unchanged(m, floor),
              "mesh shaders, %s: 1006 reports culled primitives FALSE while tier 1 and full range stay TRUE",
              what);
        engine_ddi::free_adapter_caps(caps);
    };
    culled_primitives_off(D3D12_TRI_STATE_FALSE, "OPTIONS12 culled primitives FALSE");
    culled_primitives_off(D3D12_TRI_STATE_UNKNOWN, "OPTIONS12 culled primitives UNKNOWN");

    // An engine that does not answer OPTIONS7 at all: the zeroed structure, which is NOT_SUPPORTED.
    {
        Answers a = engine_with(D3D12_MESH_SHADER_TIER_1);
        a.unsupported = D3D12_FEATURE_D3D12_OPTIONS7;
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "engine without an OPTIONS7 answer");
        if (!caps) return;
        const MeshAnswer m = mesh_answer(caps);
        check(m.hr == S_OK && m.tier == D3D12DDI_MESH_SHADER_TIER_NOT_SUPPORTED && !m.full_range &&
                  !m.culled_primitives && !m.derivatives && rest_of_1006_unchanged(m, floor),
              "mesh shaders, engine without an OPTIONS7 answer: no tier, no full range render target array index, "
              "no culled primitives flag, no derivatives (tier %d)", static_cast<int>(m.tier));
        engine_ddi::free_adapter_caps(caps);
    }

    // A mesh or an amplification program is a DXIL program of shader model 6.5, so a reported model below 6_5
    // takes the tier away whatever the engine answers, and restoring the model brings it back.
    {
        engine_ddi::AdapterCaps* caps =
            query_stub(engine_with(D3D12_MESH_SHADER_TIER_1), info, "engine at tier 1, shader model ceiling");
        if (!caps) return;
        MeshAnswer below_floor = floor;   // raytracing tier 1.1 needs 6_5 too
        below_floor.options.RaytracingTier = D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED;
        const HRESULT h64 = engine_ddi::set_shader_model_ceiling(caps, D3D_SHADER_MODEL_6_4);
        const MeshAnswer below = mesh_answer(caps);
        const HRESULT h65 = engine_ddi::set_shader_model_ceiling(caps, D3D_SHADER_MODEL_6_5);
        const MeshAnswer at = mesh_answer(caps);
        const HRESULT h66 = engine_ddi::set_shader_model_ceiling(caps, D3D_SHADER_MODEL_6_6);
        const MeshAnswer above = mesh_answer(caps);
        check(h64 == S_OK && h65 == S_OK && h66 == S_OK && below.hr == S_OK && at.hr == S_OK && above.hr == S_OK &&
                  below.tier == D3D12DDI_MESH_SHADER_TIER_NOT_SUPPORTED && !below.full_range &&
                  !below.culled_primitives && !below.derivatives && rest_of_1006_unchanged(below, below_floor) &&
                  at.tier == D3D12DDI_MESH_SHADER_TIER_1 && at.full_range && at.culled_primitives &&
                  !at.derivatives && above.tier == D3D12DDI_MESH_SHADER_TIER_1 && above.derivatives,
              "mesh shaders, ceiling 6_4 on an engine at tier 1: no tier, no full range render target array index, "
              "no culled primitives flag and no derivatives; a ceiling of 6_5 reports them again (tiers %d then %d) "
              "but the derivatives, which a ceiling of 6_6 reports",
              static_cast<int>(below.tier), static_cast<int>(at.tier));
        engine_ddi::free_adapter_caps(caps);
    }
}

// The two 1006 answers the engine decides for the depth bounds test (L52) and view instancing (L57), read in one
// go, with the sample position tier and the driver maximum feature level beside them: sample positions must stay
// off whatever the engine answers (its own entry is a stub), and neither feature may move the level, because 12_2
// also needs VRS tier 2 and sampler feedback.
struct PipelineCapAnswer {
    HRESULT hr;
    BOOL depth_bounds;
    D3D12DDI_VIEW_INSTANCING_TIER view_instancing;
    D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER sample_positions;
    D3D12DDI_3DPIPELINELEVEL level;
    D3D12DDI_D3D12_OPTIONS_DATA_0089 options;
};
PipelineCapAnswer pipeline_cap_answer(const engine_ddi::AdapterCaps* caps) {
    PipelineCapAnswer p;
    std::memset(&p, 0xEE, sizeof(p));
    p.hr = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, p.options);
    HRESULT hr_level = E_FAIL;
    p.level = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr_level);
    if (p.hr == S_OK) p.hr = hr_level;
    p.depth_bounds = p.options.DepthBoundsTestSupported;
    p.view_instancing = p.options.ViewInstancingTier;
    p.sample_positions = p.options.ProgrammableSamplePositionsTier;
    return p;
}
// The same answer with the two fields back at the floor: everything else of 1006 must be what an engine with
// neither feature answers.
bool rest_of_1006_same(const PipelineCapAnswer& p, const PipelineCapAnswer& floor) {
    D3D12DDI_D3D12_OPTIONS_DATA_0089 rest = p.options;
    rest.DepthBoundsTestSupported = FALSE;
    rest.ViewInstancingTier = D3D12DDI_VIEW_INSTANCING_TIER_NOT_SUPPORTED;
    return !std::memcmp(&rest, &floor.options, sizeof(rest));
}

// 1006 DepthBoundsTestSupported is the engine's OPTIONS2 answer and nothing else: TRUE when the engine says so,
// FALSE when it says so, FALSE when it does not answer OPTIONS2 at all, and in no case does it move the rest of
// 1006 or the feature level.
void test_depth_bounds(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    PipelineCapAnswer floor{};
    {
        engine_ddi::AdapterCaps* caps = query_stub(fl12_0(), info, "engine without a depth bounds test");
        if (!caps) return;
        floor = pipeline_cap_answer(caps);
        check(floor.hr == S_OK && !floor.depth_bounds &&
                  floor.sample_positions == D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_NOT_SUPPORTED &&
                  floor.level == D3D12DDI_3DPIPELINELEVEL_12_0,
              "depth bounds, engine at FALSE: 1006 reports FALSE, 1074 still 12_0 (hr %08lx)",
              static_cast<unsigned long>(floor.hr));
        engine_ddi::free_adapter_caps(caps);
    }
    {
        Answers a = fl12_0();
        a.options2.DepthBoundsTestSupported = TRUE;
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "engine with a depth bounds test");
        if (!caps) return;
        const PipelineCapAnswer p = pipeline_cap_answer(caps);
        check(p.hr == S_OK && p.depth_bounds &&
                  p.sample_positions == D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_NOT_SUPPORTED &&
                  p.level == D3D12DDI_3DPIPELINELEVEL_12_0 && rest_of_1006_same(p, floor),
              "depth bounds, engine at TRUE: 1006 reports TRUE and nothing else of 1006 moved, 1074 stays 12_0");
        engine_ddi::free_adapter_caps(caps);
    }
    {
        Answers a = fl12_0();
        a.options2.DepthBoundsTestSupported = TRUE;
        a.unsupported = D3D12_FEATURE_D3D12_OPTIONS2;
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "engine without an OPTIONS2 answer");
        if (!caps) return;
        const PipelineCapAnswer p = pipeline_cap_answer(caps);
        check(p.hr == S_OK && !p.depth_bounds && rest_of_1006_same(p, floor),
              "depth bounds, engine without an OPTIONS2 answer: the zeroed structure is FALSE");
        engine_ddi::free_adapter_caps(caps);
    }
}

// 1006 ProgrammableSamplePositionsTier forwards OPTIONS2 clamped to TIER_2, returns NOT_SUPPORTED when OPTIONS2 is
// unanswered, and moves nothing else in 1006 or 1074.
void test_programmable_sample_positions(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    PipelineCapAnswer floor{};
    {
        engine_ddi::AdapterCaps* caps = query_stub(fl12_0(), info, "sample positions floor");
        if (!caps) return;
        floor = pipeline_cap_answer(caps);
        check(floor.hr == S_OK &&
                  floor.sample_positions == D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_NOT_SUPPORTED &&
                  floor.level == D3D12DDI_3DPIPELINELEVEL_12_0,
              "sample positions, engine at NOT_SUPPORTED: 1006 reports NOT_SUPPORTED");
        engine_ddi::free_adapter_caps(caps);
    }
    auto rest_same = [&](PipelineCapAnswer p) {
        p.options.ProgrammableSamplePositionsTier = D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_NOT_SUPPORTED;
        return !std::memcmp(&p.options, &floor.options, sizeof(p.options));
    };
    const struct {
        D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER engine;
        D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER want;
        const char* label;
    } cases[] = {
        {D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_1, D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_1, "tier 1"},
        {D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_2, D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_2, "tier 2"},
        {static_cast<D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER>(3), D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_2,
         "tier > 2 clamped to tier 2"},
    };
    for (const auto& tc : cases) {
        Answers a = fl12_0();
        a.options2.ProgrammableSamplePositionsTier = tc.engine;
        engine_ddi::AdapterCaps* caps = query_stub(a, info, tc.label);
        if (!caps) return;
        const PipelineCapAnswer p = pipeline_cap_answer(caps);
        check(p.hr == S_OK && p.sample_positions == tc.want && p.level == D3D12DDI_3DPIPELINELEVEL_12_0 && rest_same(p),
              "sample positions (%s): 1006 reports %d (want %d), nothing else of 1006 moved, 1074 stays 12_0",
              tc.label, static_cast<int>(p.sample_positions), static_cast<int>(tc.want));
        engine_ddi::free_adapter_caps(caps);
    }
    {
        Answers a = fl12_0();
        a.options2.ProgrammableSamplePositionsTier = D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_1;
        a.unsupported = D3D12_FEATURE_D3D12_OPTIONS2;
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "sample positions without OPTIONS2");
        if (!caps) return;
        const PipelineCapAnswer p = pipeline_cap_answer(caps);
        check(p.hr == S_OK && p.sample_positions == D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_NOT_SUPPORTED &&
                  rest_same(p),
              "sample positions without OPTIONS2: zeroed structure reports NOT_SUPPORTED");
        engine_ddi::free_adapter_caps(caps);
    }
}

// 1006 DriverManagedShaderCachePresent is TRUE only when the engine's D3D12_FEATURE_SHADER_CACHE answer has
// AUTOMATIC_DISK_CACHE (the process has the engine's disk cache), FALSE without it or without an answer, and in no
// case does it move the rest of 1006.
void test_driver_managed_shader_cache(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    auto answer_of = [&](const Answers& a, const char* what) {
        PipelineCapAnswer p{};
        p.hr = E_FAIL;
        if (engine_ddi::AdapterCaps* caps = query_stub(a, info, what)) {
            p = pipeline_cap_answer(caps);
            engine_ddi::free_adapter_caps(caps);
        }
        return p;
    };
    auto rest_same = [](PipelineCapAnswer p, const PipelineCapAnswer& floor) {
        p.options.DriverManagedShaderCachePresent = FALSE;
        return !std::memcmp(&p.options, &floor.options, sizeof(p.options));
    };
    Answers a = fl12_0();
    a.shader_cache.SupportFlags = D3D12_SHADER_CACHE_SUPPORT_SINGLE_PSO | D3D12_SHADER_CACHE_SUPPORT_LIBRARY |
                                  D3D12_SHADER_CACHE_SUPPORT_AUTOMATIC_INPROC_CACHE;
    const PipelineCapAnswer floor = answer_of(a, "engine without a disk cache");
    check(floor.hr == S_OK && !floor.options.DriverManagedShaderCachePresent,
          "driver-managed cache, engine without AUTOMATIC_DISK_CACHE: 1006 reports FALSE (hr %08lx)",
          static_cast<unsigned long>(floor.hr));
    a.shader_cache.SupportFlags |= D3D12_SHADER_CACHE_SUPPORT_AUTOMATIC_DISK_CACHE;
    const PipelineCapAnswer on = answer_of(a, "engine with a disk cache");
    check(on.hr == S_OK && on.options.DriverManagedShaderCachePresent && rest_same(on, floor),
          "driver-managed cache, engine with AUTOMATIC_DISK_CACHE: 1006 reports TRUE and nothing else of 1006 moved");
    a.unsupported = D3D12_FEATURE_SHADER_CACHE;
    const PipelineCapAnswer none = answer_of(a, "engine without a SHADER_CACHE answer");
    check(none.hr == S_OK && !none.options.DriverManagedShaderCachePresent && rest_same(none, floor),
          "driver-managed cache, engine without a SHADER_CACHE answer: the zeroed structure is FALSE");
}

// Legacy partial multiview is never enough. The full-domain contract enables only Tier 2.
void test_view_instancing(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    PipelineCapAnswer floor{};
    {
        engine_ddi::AdapterCaps* caps = query_stub(fl12_0(), info, "engine without view instancing");
        if (!caps) return;
        floor = pipeline_cap_answer(caps);
        check(floor.hr == S_OK && floor.view_instancing == D3D12DDI_VIEW_INSTANCING_TIER_NOT_SUPPORTED &&
                  floor.level == D3D12DDI_3DPIPELINELEVEL_12_0,
              "view instancing, engine at NOT_SUPPORTED: 1006 reports no tier, 1074 still 12_0 (tier %d)",
              static_cast<int>(floor.view_instancing));
        engine_ddi::free_adapter_caps(caps);
    }
    const auto reports = [&](D3D12_VIEW_INSTANCING_TIER engine, D3D12DDI_VIEW_INSTANCING_TIER want,
                             const char* what, UINT revision = 0, UINT contract_tier = 0) {
        Answers a = fl12_0();
        a.options3.ViewInstancingTier = engine;
        a.view_contract = {revision, contract_tier};
        engine_ddi::AdapterCaps* caps = query_stub(a, info, what);
        if (!caps) return;
        const PipelineCapAnswer p = pipeline_cap_answer(caps);
        check(p.hr == S_OK && p.view_instancing == want && p.level == D3D12DDI_3DPIPELINELEVEL_12_0 &&
                  rest_of_1006_same(p, floor),
              "view instancing, %s: 1006 reports tier %d and nothing else of 1006 moved, 1074 stays 12_0 (tier %d)",
              what, static_cast<int>(want), static_cast<int>(p.view_instancing));
        engine_ddi::free_adapter_caps(caps);
    };
    reports(D3D12_VIEW_INSTANCING_TIER_1, D3D12DDI_VIEW_INSTANCING_TIER_NOT_SUPPORTED, "engine at tier 1");
    reports(D3D12_VIEW_INSTANCING_TIER_2, D3D12DDI_VIEW_INSTANCING_TIER_NOT_SUPPORTED, "engine at tier 2");
    reports(D3D12_VIEW_INSTANCING_TIER_3, D3D12DDI_VIEW_INSTANCING_TIER_NOT_SUPPORTED, "engine at tier 3");
    reports(static_cast<D3D12_VIEW_INSTANCING_TIER>(9), D3D12DDI_VIEW_INSTANCING_TIER_NOT_SUPPORTED,
            "engine at a tier above 3");
    reports(D3D12_VIEW_INSTANCING_TIER_2, D3D12DDI_VIEW_INSTANCING_TIER_2, "full-domain tier 2", 1, 2);
    reports(D3D12_VIEW_INSTANCING_TIER_3, D3D12DDI_VIEW_INSTANCING_TIER_2, "full-domain tier capped at 2", 1, 2);
    reports(D3D12_VIEW_INSTANCING_TIER_1, D3D12DDI_VIEW_INSTANCING_TIER_NOT_SUPPORTED, "insufficient adapter tier", 1, 2);
    reports(D3D12_VIEW_INSTANCING_TIER_2, D3D12DDI_VIEW_INSTANCING_TIER_NOT_SUPPORTED, "unknown contract revision", 2, 2);
    reports(D3D12_VIEW_INSTANCING_TIER_2, D3D12DDI_VIEW_INSTANCING_TIER_NOT_SUPPORTED, "unknown contract tier", 1, 9);
    {
        Answers a = fl12_0();
        a.options3.ViewInstancingTier = D3D12_VIEW_INSTANCING_TIER_2;
        a.unsupported = D3D12_FEATURE_D3D12_OPTIONS3;
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "engine without an OPTIONS3 answer");
        if (!caps) return;
        const PipelineCapAnswer p = pipeline_cap_answer(caps);
        check(p.hr == S_OK && p.view_instancing == D3D12DDI_VIEW_INSTANCING_TIER_NOT_SUPPORTED,
              "view instancing, engine without an OPTIONS3 answer: the zeroed structure is NOT_SUPPORTED (tier %d)",
              static_cast<int>(p.view_instancing));
        engine_ddi::free_adapter_caps(caps);
    }
}

// 1006 with one field of p back at the floor: everything else of 1006 must be what the floor engine answered.
bool rest_of_1006_same_but(const D3D12DDI_D3D12_OPTIONS_DATA_0089& p, const D3D12DDI_D3D12_OPTIONS_DATA_0089& floor,
                           bool render_pass, bool write_buffer_immediate, bool enhanced_barriers = false) {
    D3D12DDI_D3D12_OPTIONS_DATA_0089 rest = p;
    if (render_pass) rest.RenderPassTier = D3D12DDI_RENDER_PASS_TIER_NOT_SUPPORTED;
    if (write_buffer_immediate) rest.WriteBufferImmediateQueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_NONE;
    if (enhanced_barriers) rest.EnhancedBarriersSupported = FALSE;
    return !std::memcmp(&rest, &floor, sizeof(rest));
}

// 1006 RenderPassTier is the engine's own OPTIONS5 answer, clamped to tier 2, the last tier the DDI defines at
// 0092, and render_pass_supported is that same answer: the shell fills the render pass table from it, so the cap
// and the table cannot disagree. The pinned engine answers tier 0, so nothing is reported today although both
// slots are filled (commands.cpp, begin_render_pass and end_render_pass).
void test_render_pass(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    check(!engine_ddi::render_pass_supported(nullptr), "render pass: null caps publish no table");
    D3D12DDI_D3D12_OPTIONS_DATA_0089 floor{};
    {
        engine_ddi::AdapterCaps* caps = query_stub(fl12_0(), info, "engine at render pass tier 0");
        if (!caps) return;
        const PipelineCapAnswer p = pipeline_cap_answer(caps);
        floor = p.options;
        check(p.hr == S_OK && p.options.RenderPassTier == D3D12DDI_RENDER_PASS_TIER_NOT_SUPPORTED &&
                  !engine_ddi::render_pass_supported(caps) && p.level == D3D12DDI_3DPIPELINELEVEL_12_0,
              "render pass, engine at tier 0: 1006 reports NOT_SUPPORTED, no table is published, 1074 still 12_0");
        engine_ddi::free_adapter_caps(caps);
    }
    const auto reports = [&](D3D12_RENDER_PASS_TIER engine, D3D12DDI_RENDER_PASS_TIER want, const char* what) {
        Answers a = fl12_0();
        a.options5.RenderPassesTier = engine;
        engine_ddi::AdapterCaps* caps = query_stub(a, info, what);
        if (!caps) return;
        const PipelineCapAnswer p = pipeline_cap_answer(caps);
        check(p.hr == S_OK && p.options.RenderPassTier == want && engine_ddi::render_pass_supported(caps) &&
                  p.level == D3D12DDI_3DPIPELINELEVEL_12_0 &&
                  rest_of_1006_same_but(p.options, floor, true, false),
              "render pass, %s: 1006 reports tier %d, the table is published, nothing else of 1006 moved, 1074 "
              "stays 12_0 (tier %d)", what, static_cast<int>(want), static_cast<int>(p.options.RenderPassTier));
        engine_ddi::free_adapter_caps(caps);
    };
    reports(D3D12_RENDER_PASS_TIER_1, D3D12DDI_RENDER_PASS_TIER_1, "engine at tier 1");
    reports(D3D12_RENDER_PASS_TIER_2, D3D12DDI_RENDER_PASS_TIER_2, "engine at tier 2");
    reports(static_cast<D3D12_RENDER_PASS_TIER>(7), D3D12DDI_RENDER_PASS_TIER_2, "engine at a tier above 2");
    {
        Answers a = fl12_0();
        a.options5.RenderPassesTier = D3D12_RENDER_PASS_TIER_2;
        a.unsupported = D3D12_FEATURE_D3D12_OPTIONS5;
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "engine without an OPTIONS5 answer");
        if (!caps) return;
        const PipelineCapAnswer p = pipeline_cap_answer(caps);
        check(p.hr == S_OK && p.options.RenderPassTier == D3D12DDI_RENDER_PASS_TIER_NOT_SUPPORTED &&
                  !engine_ddi::render_pass_supported(caps),
              "render pass, engine without an OPTIONS5 answer: the zeroed structure is NOT_SUPPORTED and no table "
              "is published (tier %d)", static_cast<int>(p.options.RenderPassTier));
        engine_ddi::free_adapter_caps(caps);
    }
}

// 1006 WriteBufferImmediateQueueFlags: the engine's OPTIONS3 answer, a mask of D3D12_COMMAND_LIST_TYPE bits,
// mapped to the DDI's queue flags. The three list types that have a queue of their own map one by one; the
// engine's BUNDLE bit and its video bits have no queue flag to go to. L56 is filled in both command list tables
// (commands.cpp), so every flag reported has a slot behind it.
void test_write_buffer_immediate(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    D3D12DDI_D3D12_OPTIONS_DATA_0089 floor{};
    {
        engine_ddi::AdapterCaps* caps = query_stub(fl12_0(), info, "engine with no immediate-write list type");
        if (!caps) return;
        const PipelineCapAnswer p = pipeline_cap_answer(caps);
        floor = p.options;
        check(p.hr == S_OK && p.options.WriteBufferImmediateQueueFlags == D3D12DDI_COMMAND_QUEUE_FLAG_NONE,
              "write buffer immediate, engine at no list type: 1006 reports no queue flag");
        engine_ddi::free_adapter_caps(caps);
    }
    const auto reports = [&](UINT engine, UINT want, const char* what) {
        Answers a = fl12_0();
        a.options3.WriteBufferImmediateSupportFlags = static_cast<D3D12_COMMAND_LIST_SUPPORT_FLAGS>(engine);
        engine_ddi::AdapterCaps* caps = query_stub(a, info, what);
        if (!caps) return;
        const PipelineCapAnswer p = pipeline_cap_answer(caps);
        check(p.hr == S_OK && static_cast<UINT>(p.options.WriteBufferImmediateQueueFlags) == want &&
                  rest_of_1006_same_but(p.options, floor, false, true),
              "write buffer immediate, %s: 1006 reports queue flags 0x%x and nothing else of 1006 moved (0x%x)",
              what, want, static_cast<unsigned>(p.options.WriteBufferImmediateQueueFlags));
        engine_ddi::free_adapter_caps(caps);
    };
    // The pinned engine's own answer (device.c, d3d12_device_caps_init_feature_options3).
    reports(D3D12_COMMAND_LIST_SUPPORT_FLAG_DIRECT | D3D12_COMMAND_LIST_SUPPORT_FLAG_COMPUTE |
                D3D12_COMMAND_LIST_SUPPORT_FLAG_COPY | D3D12_COMMAND_LIST_SUPPORT_FLAG_BUNDLE,
            D3D12DDI_COMMAND_QUEUE_FLAG_3D | D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE | D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
            "engine at direct, compute, copy and bundle");
    reports(D3D12_COMMAND_LIST_SUPPORT_FLAG_DIRECT, D3D12DDI_COMMAND_QUEUE_FLAG_3D, "engine at direct alone");
    reports(D3D12_COMMAND_LIST_SUPPORT_FLAG_COMPUTE | D3D12_COMMAND_LIST_SUPPORT_FLAG_COPY,
            D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE | D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
            "engine at compute and copy");
    reports(D3D12_COMMAND_LIST_SUPPORT_FLAG_BUNDLE, D3D12DDI_COMMAND_QUEUE_FLAG_NONE, "engine at bundle alone");
    reports(D3D12_COMMAND_LIST_SUPPORT_FLAG_VIDEO_DECODE | D3D12_COMMAND_LIST_SUPPORT_FLAG_VIDEO_PROCESS |
                D3D12_COMMAND_LIST_SUPPORT_FLAG_VIDEO_ENCODE,
            D3D12DDI_COMMAND_QUEUE_FLAG_NONE, "engine at the video list types alone");
    {
        Answers a = fl12_0();
        a.options3.WriteBufferImmediateSupportFlags = D3D12_COMMAND_LIST_SUPPORT_FLAG_DIRECT;
        a.unsupported = D3D12_FEATURE_D3D12_OPTIONS3;
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "engine without an OPTIONS3 answer");
        if (!caps) return;
        const PipelineCapAnswer p = pipeline_cap_answer(caps);
        check(p.hr == S_OK && p.options.WriteBufferImmediateQueueFlags == D3D12DDI_COMMAND_QUEUE_FLAG_NONE,
              "write buffer immediate, engine without an OPTIONS3 answer: the zeroed structure is no queue flag "
              "(0x%x)", static_cast<unsigned>(p.options.WriteBufferImmediateQueueFlags));
        engine_ddi::free_adapter_caps(caps);
    }
}

// 1006 EnhancedBarriersSupported is the engine's OPTIONS12 answer and nothing else: FALSE when the engine says so,
// TRUE when it says so, FALSE when it does not answer OPTIONS12 at all, and in no case does it move the rest of
// 1006 or the feature level. L68 pfnBarrier is filled in both command list tables (resources.cpp), so the report
// has a slot behind it. The other field of OPTIONS12 engine-ddi maps, RelaxedFormatCastingSupported in 1077, is
// read at every step: it stays TRUE while enhanced barriers is cleared on its own, so the two fields are shown to
// be read independently, and it falls with enhanced barriers only when the whole structure goes unanswered.
void test_enhanced_barriers(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    // The floor engine of this test is the shared one with enhanced barriers cleared, so the two cases below can
    // be compared field by field against an otherwise identical answer.
    const auto relaxed_casting = [](const engine_ddi::AdapterCaps* caps) {
        D3D12DDI_OPTIONS_DATA_0090 o90;
        std::memset(&o90, 0xEE, sizeof(o90));
        return get(caps, D3D12DDICAPS_TYPE_OPTIONS_0090, o90) == S_OK && o90.RelaxedFormatCastingSupported;
    };
    D3D12DDI_D3D12_OPTIONS_DATA_0089 floor{};
    {
        Answers a = fl12_0();
        a.options12.EnhancedBarriersSupported = FALSE;
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "engine without enhanced barriers");
        if (!caps) return;
        const PipelineCapAnswer p = pipeline_cap_answer(caps);
        floor = p.options;
        check(p.hr == S_OK && !p.options.EnhancedBarriersSupported && relaxed_casting(caps) &&
                  p.level == D3D12DDI_3DPIPELINELEVEL_12_0,
              "enhanced barriers, engine at FALSE: 1006 reports FALSE, 1077 still reports relaxed format casting, "
              "1074 still 12_0 (hr %08lx)", static_cast<unsigned long>(p.hr));
        engine_ddi::free_adapter_caps(caps);
    }
    {
        engine_ddi::AdapterCaps* caps = query_stub(fl12_0(), info, "engine with enhanced barriers");
        if (!caps) return;
        const PipelineCapAnswer p = pipeline_cap_answer(caps);
        check(p.hr == S_OK && p.options.EnhancedBarriersSupported && relaxed_casting(caps) &&
                  p.level == D3D12DDI_3DPIPELINELEVEL_12_0 &&
                  rest_of_1006_same_but(p.options, floor, false, false, true),
              "enhanced barriers, engine at TRUE: 1006 reports TRUE, 1077 still reports relaxed format casting, "
              "nothing else of 1006 moved, 1074 stays 12_0");
        engine_ddi::free_adapter_caps(caps);
    }
    {
        Answers a = fl12_0();
        a.unsupported = D3D12_FEATURE_D3D12_OPTIONS12;
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "engine without an OPTIONS12 answer");
        if (!caps) return;
        const PipelineCapAnswer p = pipeline_cap_answer(caps);
        check(p.hr == S_OK && !p.options.EnhancedBarriersSupported && !relaxed_casting(caps) &&
                  rest_of_1006_same_but(p.options, floor, false, false, false),
              "enhanced barriers, engine without an OPTIONS12 answer: the zeroed structure is FALSE in 1006 and in "
              "1077, and the rest of 1006 is the floor engine's answer");
        engine_ddi::free_adapter_caps(caps);
    }
}

// 1012 as a list, read into a buffer of 16 entries: S_OK, the count, and the entries in order.
struct ModelList { HRESULT hr; UINT count; D3D12DDI_SHADER_MODEL models[16]; };
ModelList model_list(const engine_ddi::AdapterCaps* caps, uint32_t ddi = kDdi) {
    ModelList l;
    std::memset(&l, 0xEE, sizeof(l));
    l.count = static_cast<UINT>(std::size(l.models));
    D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 d{&l.count, l.models};
    D3D12DDIARG_GETCAPS request{D3D12DDICAPS_TYPE_0011_SHADER_MODELS, nullptr, &d, sizeof(d)};
    l.hr = engine_ddi::build_caps(caps, ddi, &request);
    return l;
}

// The list from 5_1 up to `highest`, every release value in order, and nothing written past it.
bool list_is(const ModelList& l, D3D12DDI_SHADER_MODEL highest) {
    static const D3D12DDI_SHADER_MODEL all[] = {
        D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011, D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011, D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033,
        D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042, D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054, D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062,
        D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082, D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093,
        D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108, static_cast<D3D12DDI_SHADER_MODEL>(engine_ddi::rt12::kDdiShaderModel),
        static_cast<D3D12DDI_SHADER_MODEL>(native12::sm610::kDdiShaderModelRelease)};
    UINT n = 0;
    while (n < std::size(all) && all[n] <= highest) ++n;
    if (l.hr != S_OK || l.count != n) return false;
    for (UINT i = 0; i < n; ++i)
        if (l.models[i] != all[i]) return false;
    return untouched(l.models + n, sizeof(l.models) - n * sizeof(l.models[0]));
}

// 1091 SHADER_MODEL_6_8_OPTIONS_0110 (8 bytes): S_OK and both fields, packed as bits 0 and 1; -1 on a failure.
int options_1091(const engine_ddi::AdapterCaps* caps) {
    D3D12DDI_SHADER_MODEL_6_8_OPTIONS_0110 d;
    std::memset(&d, 0xEE, sizeof(d));
    if (get(caps, D3D12DDICAPS_TYPE_SHADER_MODEL_6_8_OPTIONS_0110, d) != S_OK) return -1;
    if ((d.SampleCmpGradientAndBiasSupported != 0 && d.SampleCmpGradientAndBiasSupported != 1) ||
        (d.ExtendedCommandInfoSupported != 0 && d.ExtendedCommandInfoSupported != 1))
        return -1;
    return d.SampleCmpGradientAndBiasSupported | (d.ExtendedCommandInfoSupported << 1);
}

// 1079 OPTIONS_0093 (8 bytes): S_OK and both fields, packed as bits 0 and 1; -1 on a failure.
int options_1079(const engine_ddi::AdapterCaps* caps) {
    D3D12DDI_OPTIONS_DATA_0093 d;
    std::memset(&d, 0xEE, sizeof(d));
    if (get(caps, D3D12DDICAPS_TYPE_OPTIONS_0093, d) != S_OK) return -1;
    if ((d.AdvancedTextureOpsSupported != 0 && d.AdvancedTextureOpsSupported != 1) ||
        (d.WriteableMSAATexturesSupported != 0 && d.WriteableMSAATexturesSupported != 1))
        return -1;
    return d.AdvancedTextureOpsSupported | (d.WriteableMSAATexturesSupported << 1);
}

// The shader model: the engine's answer to SHADER_MODEL asked with 6_8, the 1012 list up to it, 1091 from OPTIONS21
// at 6_8 only, the ceiling of the experiments shader-model-68-off and shader-model-67-off, and the refusals.
void test_shader_model(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    const auto engine_at = [](D3D_SHADER_MODEL model) {
        Answers a = fl12_0();
        a.max_model = model;
        a.options14.AdvancedTextureOpsSupported = TRUE;
        a.options14.WriteableMSAATexturesSupported = TRUE;
        a.options21.SampleCmpGradientAndBiasSupported = TRUE;
        a.options21.ExtendedCommandInfoSupported = TRUE;
        return a;
    };
    struct Case {
        D3D_SHADER_MODEL engine; D3D12DDI_SHADER_MODEL highest; int expected_1091; int expected_1079; const char* what;
    };
    const Case cases[] = {
        {D3D_SHADER_MODEL_6_5, D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, 0, 0, "engine at 6_5"},
        {D3D_SHADER_MODEL_6_6, D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082, 0, 0, "engine at 6_6"},
        // 1079: both FALSE even with both OPTIONS14 fields TRUE (integer border colours need DDI 0096).
        {D3D_SHADER_MODEL_6_7, D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093, 0, 0, "engine at 6_7"},
        {D3D_SHADER_MODEL_6_8, D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108, 3, 0, "engine at 6_8"},
        {D3D_SHADER_MODEL_6_9, D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108, 3, 0, "engine at 6_9, tier 1.2 switch off"},
    };
    for (const Case& k : cases) {
        const Answers a = engine_at(k.engine);
        engine_ddi::AdapterCaps* caps = query_stub(a, info, k.what);
        if (!caps) continue;
        const ModelList l = model_list(caps);
        const int o = options_1091(caps);
        const int o79 = options_1079(caps);
        check(list_is(l, k.highest) && o == k.expected_1091 && o79 == k.expected_1079,
              "shader model, %s: 1012 lists 5_1 to %x (count %u), 1091 SampleCmpGradientAndBias %d, "
              "ExtendedCommandInfo %d, 1079 AdvancedTextureOps %d, WriteableMSAATextures %d",
              k.what, static_cast<unsigned>(k.highest), l.count, o & 1, (o >> 1) & 1, o79 & 1, (o79 >> 1) & 1);
        engine_ddi::free_adapter_caps(caps);
    }

    // 1091 with the engine at 6_8: each field from OPTIONS21 alone, and FALSE when OPTIONS21 is unanswered.
    Answers a = engine_at(D3D_SHADER_MODEL_6_8);
    a.options21.SampleCmpGradientAndBiasSupported = FALSE;
    engine_ddi::AdapterCaps* caps = query_stub(a, info, "engine at 6_8 without SampleCmpGradientAndBias");
    if (caps) {
        check(options_1091(caps) == 2, "1091: SampleCmpGradientAndBias FALSE as the engine says, ExtendedCommandInfo TRUE");
        engine_ddi::free_adapter_caps(caps);
    }
    a = engine_at(D3D_SHADER_MODEL_6_8);
    a.unsupported = D3D12_FEATURE_D3D12_OPTIONS21;
    caps = query_stub(a, info, "engine at 6_8 without OPTIONS21");
    if (caps) {
        check(list_is(model_list(caps), D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108) && options_1091(caps) == 0,
              "1091: an unanswered OPTIONS21 reports both FALSE; 1012 still lists 6_8");
        engine_ddi::free_adapter_caps(caps);
    }

    // 1079 with OPTIONS14 unanswered: also both FALSE, S_OK.
    a = engine_at(D3D_SHADER_MODEL_6_7);
    a.unsupported = D3D12_FEATURE_D3D12_OPTIONS14;
    caps = query_stub(a, info, "engine at 6_7 without OPTIONS14");
    if (caps) {
        check(options_1079(caps) == 0, "1079: an unanswered OPTIONS14 reports both FALSE");
        engine_ddi::free_adapter_caps(caps);
    }

    // 1079 exists from 0093 on: exact 8 bytes, refused at 0092, nothing written on a refusal.
    caps = query_stub(engine_at(D3D_SHADER_MODEL_6_8), info, "engine at 6_8, 1079 payload");
    if (caps) {
        uint8_t raw[16];
        std::memset(raw, 0xEE, sizeof(raw));
        D3D12DDIARG_GETCAPS r{D3D12DDICAPS_TYPE_OPTIONS_0093, nullptr, raw, 4};
        const HRESULT hr4 = engine_ddi::build_caps(caps, kDdi, &r);
        r.DataSize = 12;
        const HRESULT hr12 = engine_ddi::build_caps(caps, kDdi, &r);
        r.DataSize = 8;
        const HRESULT hr92 = engine_ddi::build_caps(caps, D3D12DDI_BUILD_VERSION_0092, &r);
        check(hr4 == E_INVALIDARG && hr12 == E_INVALIDARG && hr92 == E_INVALIDARG && untouched(raw, sizeof(raw)),
              "1079 with 4 and 12 bytes, and at ddi_version 92: E_INVALIDARG, nothing written");
        const HRESULT hr93 = engine_ddi::build_caps(caps, D3D12DDI_BUILD_VERSION_0093, &r);
        D3D12DDI_OPTIONS_DATA_0093 d93;
        std::memcpy(&d93, raw, sizeof(d93));
        check(hr93 == S_OK && !d93.AdvancedTextureOpsSupported && !d93.WriteableMSAATexturesSupported,
              "1079 at ddi_version 93: answered, both FALSE (%08lx)", static_cast<unsigned long>(hr93));
        engine_ddi::free_adapter_caps(caps);
    }

    // The payload size is exact: 4 and 12 bytes are refused with nothing written.
    caps = query_stub(engine_at(D3D_SHADER_MODEL_6_8), info, "engine at 6_8, payload sizes");
    if (caps) {
        uint8_t raw[16];
        std::memset(raw, 0xEE, sizeof(raw));
        D3D12DDIARG_GETCAPS r{D3D12DDICAPS_TYPE_SHADER_MODEL_6_8_OPTIONS_0110, nullptr, raw, 4};
        const HRESULT hr4 = engine_ddi::build_caps(caps, kDdi, &r);
        r.DataSize = 12;
        const HRESULT hr12 = engine_ddi::build_caps(caps, kDdi, &r);
        check(hr4 == E_INVALIDARG && hr12 == E_INVALIDARG && untouched(raw, sizeof(raw)),
              "1091 with 4 and 12 bytes: E_INVALIDARG, nothing written");

        // The ceiling: 6_7 (shader-model-68-off), 6_6 (shader-model-67-off, the answer before 2026-10-07), back to 6_8.
        const HRESULT h67 = engine_ddi::set_shader_model_ceiling(caps, D3D_SHADER_MODEL_6_7);
        const bool at67 = list_is(model_list(caps), D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093) && options_1091(caps) == 0;
        const HRESULT h66 = engine_ddi::set_shader_model_ceiling(caps, D3D_SHADER_MODEL_6_6);
        const bool at66 = list_is(model_list(caps), D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082) && options_1091(caps) == 0 &&
                          options_1079(caps) == 0;
        const HRESULT h68 = engine_ddi::set_shader_model_ceiling(caps, D3D_SHADER_MODEL_6_8);
        const bool at68 = list_is(model_list(caps), D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108) && options_1091(caps) == 3;
        check(h67 == S_OK && at67 && h66 == S_OK && at66 && h68 == S_OK && at68,
              "ceiling: 6_7 lists to 6_7 with 1091 FALSE, 6_6 lists to 6_6 (the answer before), 6_8 restores 6_8");

        // Refused ceilings keep the one held before (6_8): a model between rows, one above the table, a null caps.
        const HRESULT bad52 = engine_ddi::set_shader_model_ceiling(caps, static_cast<D3D_SHADER_MODEL>(0x52));
        const HRESULT h69 = engine_ddi::set_shader_model_ceiling(caps, D3D_SHADER_MODEL_6_9);
        const bool at69 = list_is(model_list(caps), D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108);
        check(h69 == S_OK && at69, "ceiling 6_9 accepted; with the tier 1.2 switch off the list still ends at 6_8");
        const HRESULT h6a = engine_ddi::set_shader_model_ceiling(
            caps, static_cast<D3D_SHADER_MODEL>(native12::sm610::kApiShaderModel));
        check(h6a == S_OK && list_is(model_list(caps), D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108),
              "ceiling 6_10 accepted; with the tier 1.2 switch off the list still ends at 6_8");
        engine_ddi::set_shader_model_ceiling(caps, D3D_SHADER_MODEL_6_8);
        const HRESULT bad6b = engine_ddi::set_shader_model_ceiling(caps, static_cast<D3D_SHADER_MODEL>(0x6B));
        const HRESULT bad0 = engine_ddi::set_shader_model_ceiling(caps, static_cast<D3D_SHADER_MODEL>(0));
        const HRESULT null_caps = engine_ddi::set_shader_model_ceiling(nullptr, D3D_SHADER_MODEL_6_6);
        check(bad52 == E_INVALIDARG && bad6b == E_INVALIDARG && bad0 == E_INVALIDARG && null_caps == E_INVALIDARG &&
                  list_is(model_list(caps), D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108),
              "ceiling refused: 0x52, 0x6B, 0 and a null caps; the ceiling held before stays");
        engine_ddi::free_adapter_caps(caps);
    }

    // A ceiling never raises the engine's answer.
    caps = query_stub(engine_at(D3D_SHADER_MODEL_6_6), info, "engine at 6_6, ceiling 6_8");
    if (caps) {
        const HRESULT h = engine_ddi::set_shader_model_ceiling(caps, D3D_SHADER_MODEL_6_8);
        check(h == S_OK && list_is(model_list(caps), D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082) && options_1091(caps) == 0,
              "ceiling 6_8 on an engine at 6_6: 1012 still ends at 6_6, 1091 FALSE");
        engine_ddi::free_adapter_caps(caps);
    }

    // An engine answer that is not an answer to the request: above 6_10, below 5_1, or between two models.
    const UINT bad_answers[] = {0x50, 0x52, 0x6B};
    for (const UINT bad : bad_answers) {
        Answers b = engine_at(D3D_SHADER_MODEL_6_8);
        b.raw_model = bad;
        g_answers = &b;
        const BC250_VKD3D_ENGINE_FUNCS funcs = stub_funcs();
        engine_ddi::AdapterCaps* out = reinterpret_cast<engine_ddi::AdapterCaps*>(uintptr_t{1});
        const HRESULT hr = engine_ddi::query_adapter_caps(&funcs, &info, &out);
        check(hr == E_UNEXPECTED && !out, "an engine answering shader model %x is refused (hr %08lx)", bad,
              static_cast<unsigned long>(hr));
    }
}

// An answer never names a feature whose programs need a newer shader model than the reported one. The engine of this
// test answers yes to every such feature, and the ceiling goes through every model from 5_1 to 6_8.
void test_features_need_their_model(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    Answers a = fl12_0();
    a.max_model = D3D_SHADER_MODEL_6_8;
    a.options3.BarycentricsSupported = TRUE;
    a.options7.MeshShaderTier = D3D12_MESH_SHADER_TIER_1;
    a.options7.SamplerFeedbackTier = D3D12_SAMPLER_FEEDBACK_TIER_1_0;
    a.options21.SampleCmpGradientAndBiasSupported = TRUE;
    a.options21.ExtendedCommandInfoSupported = TRUE;
    a.options21.WorkGraphsTier = D3D12_WORK_GRAPHS_TIER_1_0;
    a.options3.ViewInstancingTier = D3D12_VIEW_INSTANCING_TIER_2;
    a.view_contract = {BC250_VKD3D_VIEW_INSTANCING_CONTRACT_REVISION, D3D12_VIEW_INSTANCING_TIER_2};
    a.options6.VariableShadingRateTier = D3D12_VARIABLE_SHADING_RATE_TIER_2;
    a.options6.ShadingRateImageTileSize = 8;
    a.vrs_contract = {BC250_VKD3D_VRS_CONTRACT_REVISION, 1, 1, 1, 1, 8, 0, 0};
    engine_ddi::AdapterCaps* caps = query_stub(a, info, "engine with every shader model feature");
    if (!caps) return;

    struct All {
        D3D12DDI_D3D12_OPTIONS_DATA_0089 o;
        D3D12DDI_SHADER_CAPS_0084 s;
        int o1091;
#if defined(D3D12DDI_BUILD_VERSION_0119)
        D3D12DDI_OPTIONS_DATA_0103 graphs;
#endif
    };
    struct Feature { const char* name; D3D_SHADER_MODEL model; bool (*reported)(const All&); };
    const Feature features[] = {
        {"wave operations", D3D_SHADER_MODEL_6_0, [](const All& r) { return r.s.WaveOps != FALSE; }},
        {"64-bit integers", D3D_SHADER_MODEL_6_0, [](const All& r) { return r.s.Int64Ops != FALSE; }},
        {"barycentrics", D3D_SHADER_MODEL_6_1, [](const All& r) { return r.o.BarycentricsSupported != FALSE; }},
        {"view instancing", D3D_SHADER_MODEL_6_1,
         [](const All& r) { return r.o.ViewInstancingTier != D3D12DDI_VIEW_INSTANCING_TIER_NOT_SUPPORTED; }},
        {"native 16-bit operations", D3D_SHADER_MODEL_6_2, [](const All& r) { return r.s.Native16BitOps != FALSE; }},
        {"variable shading rate tier 2", D3D_SHADER_MODEL_6_4,
         [](const All& r) {
             return r.o.VariableShadingRateTier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_2 &&
                    r.o.ShadingRateImageTileSize == 8;
         }},
        {"raytracing tier 1.1", D3D_SHADER_MODEL_6_5,
         [](const All& r) { return r.o.RaytracingTier == D3D12DDI_RAYTRACING_TIER_1_1; }},
        {"mesh shaders", D3D_SHADER_MODEL_6_5,
         [](const All& r) { return r.o.MeshShaderTier == D3D12DDI_MESH_SHADER_TIER_1; }},
        {"sampler feedback", D3D_SHADER_MODEL_6_5,
         [](const All& r) { return r.o.SamplerFeedbackTier == D3D12DDI_SAMPLER_FEEDBACK_TIER_1_0; }},
        {"64-bit atomics on typed resources", D3D_SHADER_MODEL_6_6,
         [](const All& r) { return r.s.AtomicInt64OnTypedResource != FALSE; }},
        {"64-bit atomics on group shared memory", D3D_SHADER_MODEL_6_6,
         [](const All& r) { return r.s.AtomicInt64OnGroupShared != FALSE; }},
        {"64-bit atomics on descriptor heap resources", D3D_SHADER_MODEL_6_6,
         [](const All& r) { return r.s.AtomicInt64OnDescriptorHeapResource != FALSE; }},
        {"derivatives in mesh programs", D3D_SHADER_MODEL_6_6,
         [](const All& r) { return r.s.DerivativesInMeshAndAmplificationShaders != FALSE; }},
        {"comparison samples with gradient and bias", D3D_SHADER_MODEL_6_8, [](const All& r) { return (r.o1091 & 1) != 0; }},
        {"extended command info", D3D_SHADER_MODEL_6_8, [](const All& r) { return (r.o1091 & 2) != 0; }},
#if defined(D3D12DDI_BUILD_VERSION_0119)
        {"work graphs", D3D_SHADER_MODEL_6_8,
         [](const All& r) { return r.graphs.WorkGraphsTier == D3D12DDI_WORK_GRAPHS_TIER_1_0; }},
#endif
    };
    const D3D_SHADER_MODEL ceilings[] = {
        D3D_SHADER_MODEL_5_1, D3D_SHADER_MODEL_6_0, D3D_SHADER_MODEL_6_1, D3D_SHADER_MODEL_6_2, D3D_SHADER_MODEL_6_3,
        D3D_SHADER_MODEL_6_4, D3D_SHADER_MODEL_6_5, D3D_SHADER_MODEL_6_6, D3D_SHADER_MODEL_6_7, D3D_SHADER_MODEL_6_8};
    for (const D3D_SHADER_MODEL ceiling : ceilings) {
        All r{};
        const bool read = engine_ddi::set_shader_model_ceiling(caps, ceiling) == S_OK &&
                          get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, r.o) == S_OK &&
                          get(caps, D3D12DDICAPS_TYPE_SHADER, r.s) == S_OK
#if defined(D3D12DDI_BUILD_VERSION_0119)
                          && get(caps, D3D12DDICAPS_TYPE_OPTIONS1_0103, r.graphs) == S_OK
#endif
            ;
        r.o1091 = options_1091(caps);
        check(read, "ceiling %x: every answer is given", static_cast<unsigned>(ceiling));
        for (const Feature& f : features)
            check(f.reported(r) == (ceiling >= f.model), "ceiling %x: %s %s", static_cast<unsigned>(ceiling), f.name,
                  ceiling >= f.model ? "reported" : "not reported");
        // What no shader model carries stays the engine's answer. Tier 1 of the shading rate is one of these.
        check(r.o.VariableShadingRateTier >= D3D12DDI_VARIABLE_SHADING_RATE_TIER_1 && r.s.DoubleOps && r.s.TypedUAVLoadAdditionalFormats && r.s.ShaderSpecifiedStencilRef &&
                  r.o.EnhancedBarriersSupported && r.o.ResourceBindingTier == D3D12DDI_RESOURCE_BINDING_TIER_3,
              "ceiling %x: the answers without a shader model stay", static_cast<unsigned>(ceiling));
    }
    engine_ddi::free_adapter_caps(caps);
}

// Raytracing tier 1.2 and shader model 6.9: off in the library, and with the switch on only when every condition
// holds (the engine at 6_9 and 1_2, the 6.9 floor of OPTIONS1 and OPTIONS4, raytracing reporting on, a negotiated
// build version of 0094 or higher). At 0092 and 0093 the answers are 6_8 and 1_1. The shell turns the switch on
// (adapter-caps.cpp).
void test_raytracing_tier12(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    constexpr auto kTier12 = static_cast<D3D12DDI_RAYTRACING_TIER>(engine_ddi::rt12::kTier);
    constexpr auto kSm69 = static_cast<D3D12DDI_SHADER_MODEL>(engine_ddi::rt12::kDdiShaderModel);
    struct Result { HRESULT hr; bool listed; D3D12DDI_RAYTRACING_TIER tier; };
    const auto read = [](engine_ddi::AdapterCaps* caps, uint32_t ddi, D3D12DDI_SHADER_MODEL highest) {
        D3D12DDI_D3D12_OPTIONS_DATA_0089 o{};
        D3D12DDIARG_GETCAPS r{D3D12DDICAPS_TYPE_D3D12_OPTIONS, nullptr, &o, sizeof(o)};
        const HRESULT hr = engine_ddi::build_caps(caps, ddi, &r);
        return Result{hr, list_is(model_list(caps, ddi), highest), o.RaytracingTier};
    };
    const auto engine_12 = [] {
        Answers a = fl12_0();
        a.max_model = D3D_SHADER_MODEL_6_9;
        a.options5.RaytracingTier = static_cast<D3D12_RAYTRACING_TIER>(engine_ddi::rt12::kTier);
        return a;
    };
    engine_ddi::AdapterCaps* caps = query_stub(engine_12(), info, "engine at 6_9 and 1_2");
    if (caps) {
        const Result off = read(caps, kDdi, D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108);
        check(off.hr == S_OK && off.listed && off.tier == D3D12DDI_RAYTRACING_TIER_1_1,
              "tier 1.2 switch off (the library default): 1012 ends at 6_8, 1006 reports 1_1 (%d)",
              static_cast<int>(off.tier));
        const HRESULT on = engine_ddi::set_raytracing_tier12_reporting(caps, true);
        const Result at = read(caps, kDdi, kSm69);
        check(on == S_OK && at.hr == S_OK && at.listed && at.tier == kTier12,
              "tier 1.2 switch on, at ddi_version %u: 1012 ends at 6_9 (%x), 1006 reports 1_2 (%d)",
              static_cast<unsigned>(kDdi), static_cast<unsigned>(kSm69), static_cast<int>(at.tier));
        const Result at94 = read(caps, D3D12DDI_BUILD_VERSION_0094, kSm69);
        check(at94.hr == S_OK && at94.listed && at94.tier == kTier12,
              "tier 1.2 switch on, at 0094: 1012 ends at 6_9, 1006 reports 1_2 (%d)", static_cast<int>(at94.tier));
#if defined(D3D12DDI_BUILD_VERSION_0119)
        // 0120 (ddi-ladder.h): the build from which the Agility runtime gives the application the 1012 answer
        // without its 6_8 clamp. Diagnostic builds can also negotiate 0121/0122.
        const Result at120 = read(caps, native12::kDdiBuild0120, kSm69);
        check(at120.hr == S_OK && at120.listed && at120.tier == kTier12,
              "tier 1.2 switch on, at 0120: 1012 ends at 6_9 (%x), 1006 reports 1_2 (%d)",
              static_cast<unsigned>(kSm69), static_cast<int>(at120.tier));
        const Result beyond = read(caps, native12::kDdiMax + 1, kSm69);
        check(beyond.hr == E_INVALIDARG && beyond.tier == D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED,
              "a build beyond the supported range is refused (%08lx)", static_cast<unsigned long>(beyond.hr));
        check(native12::kDdiDefault == 122, "the default is 0122 in both flavours (%u)",
              native12::kDdiDefault);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        for (uint32_t version : {121u,122u}) {
            const Result diagnostic = read(caps, version, kSm69);
            check(diagnostic.hr == S_OK && diagnostic.listed && diagnostic.tier == kTier12,
                  "diagnostic DDI %u preserves shader/RT caps", version);
        }
#endif
#endif
        // A runtime that negotiates 0092 or 0093 does not know tier 1.2: the 22621 system core negotiates 0092 and
        // refuses opacity micromap pipelines.
        for (const uint32_t ddi : {uint32_t{D3D12DDI_BUILD_VERSION_0092}, uint32_t{D3D12DDI_BUILD_VERSION_0093}}) {
            const Result below = read(caps, ddi, D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108);
            check(below.hr == S_OK && below.listed && below.tier == D3D12DDI_RAYTRACING_TIER_1_1,
                  "tier 1.2 switch on, at ddi_version %u: 1012 ends at 6_8, 1006 reports 1_1 (%d)",
                  static_cast<unsigned>(ddi), static_cast<int>(below.tier));
        }
        engine_ddi::set_raytracing_tier_reporting(caps, false);
        const Result rt_off = read(caps, kDdi, kSm69);
        engine_ddi::set_raytracing_tier_reporting(caps, true);
        check(rt_off.hr == S_OK && rt_off.tier == D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED,
              "tier 1.2 switch on, raytracing reporting off: 1006 reports NOT_SUPPORTED (%d)",
              static_cast<int>(rt_off.tier));
        const HRESULT h68 = engine_ddi::set_shader_model_ceiling(caps, D3D_SHADER_MODEL_6_8);
        const Result ceiling = read(caps, kDdi, D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108);
        check(h68 == S_OK && ceiling.listed && ceiling.tier == D3D12DDI_RAYTRACING_TIER_1_1,
              "tier 1.2 switch on, ceiling 6_8: 1012 ends at 6_8, 1006 reports 1_1 (%d)",
              static_cast<int>(ceiling.tier));
        engine_ddi::set_shader_model_ceiling(caps, D3D_SHADER_MODEL_6_9);
        const HRESULT back = engine_ddi::set_raytracing_tier12_reporting(caps, false);
        const Result again = read(caps, kDdi, D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108);
        check(back == S_OK && again.listed && again.tier == D3D12DDI_RAYTRACING_TIER_1_1,
              "tier 1.2 switch off again: 6_8 and 1_1 (%d)", static_cast<int>(again.tier));
        engine_ddi::free_adapter_caps(caps);
    }
    // Each missing condition keeps 1_1; a missing 6.9 floor or an engine below 6_9 also keeps 6_8.
    struct Case { const char* what; void (*change)(Answers&); D3D12DDI_SHADER_MODEL highest; };
    const Case cases[] = {
        {"engine at 1_1", [](Answers& a) { a.options5.RaytracingTier = D3D12_RAYTRACING_TIER_1_1; }, kSm69},
        {"engine at 6_8", [](Answers& a) { a.max_model = D3D_SHADER_MODEL_6_8; },
         D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108},
        {"no WaveOps", [](Answers& a) { a.options1.WaveOps = FALSE; }, D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108},
        {"no Int64ShaderOps", [](Answers& a) { a.options1.Int64ShaderOps = FALSE; },
         D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108},
        {"no Native16BitShaderOps", [](Answers& a) { a.options4.Native16BitShaderOpsSupported = FALSE; },
         D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108},
    };
    for (const Case& k : cases) {
        Answers a = engine_12();
        k.change(a);
        caps = query_stub(a, info, k.what);
        if (!caps) continue;
        const HRESULT on = engine_ddi::set_raytracing_tier12_reporting(caps, true);
        const Result r = read(caps, kDdi, k.highest);
        check(on == S_OK && r.hr == S_OK && r.listed && r.tier == D3D12DDI_RAYTRACING_TIER_1_1,
              "tier 1.2 switch on, %s: 1012 ends at %x, 1006 reports 1_1 (%d)", k.what,
              static_cast<unsigned>(k.highest), static_cast<int>(r.tier));
        engine_ddi::free_adapter_caps(caps);
    }
    check(engine_ddi::set_raytracing_tier12_reporting(nullptr, true) == E_INVALIDARG,
          "tier 1.2 switch refused: null caps");
}

#if defined(D3D12DDI_BUILD_VERSION_0119)
HRESULT APIENTRY partial_create_stub(void*, const BC250_VKD3D_PARTIAL_GRAPHICS_DESC*, void**) { return E_FAIL; }
void APIENTRY partial_ref_stub(void*) {}
HRESULT APIENTRY partial_link_stub(void*, const D3D12_PIPELINE_STATE_STREAM_DESC*, void*const*, UINT32, BOOL, REFIID, void**) { return E_FAIL; }
void test_partial_caps(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    Answers a=fl12_0();g_answers=&a;
    for(unsigned variant=0;variant<6;++variant) {
        auto funcs=stub_funcs();funcs.AbiVersion=(1u<<16)|(variant==1?8u:9u);
        funcs.CreatePartialGraphicsLibrary=partial_create_stub;
        funcs.AddRefPartialGraphicsLibrary=partial_ref_stub;
        funcs.ReleasePartialGraphicsLibrary=partial_ref_stub;
        funcs.CreateLinkedGraphicsPipeline=partial_link_stub;
        if(variant==2)funcs.CreatePartialGraphicsLibrary=nullptr;
        if(variant==3)funcs.AddRefPartialGraphicsLibrary=nullptr;
        if(variant==4)funcs.ReleasePartialGraphicsLibrary=nullptr;
        if(variant==5)funcs.CreateLinkedGraphicsPipeline=nullptr;
        engine_ddi::AdapterCaps* caps=nullptr;
        check(engine_ddi::query_adapter_caps(&funcs,&info,&caps)==S_OK && caps,"partial caps fixture %u",variant);
        if(!caps)continue;
        for(const char* env:{"0","1"}) {
            SetEnvironmentVariableA("AMDGPU_WDDM_PARTIAL_NEGOTIATION",env);
            UINT data[3]={0xcccccccc,0xcccccccc,0xcccccccc};
            D3D12DDIARG_GETCAPS r{static_cast<D3D12DDICAPS_TYPE>(1099),nullptr,&data[1],sizeof(UINT)};
            check(engine_ddi::build_caps(caps,122,&r)==S_OK && data[1]==(variant?0u:10u) &&
                data[0]==0xcccccccc && data[2]==0xcccccccc,"partial caps native tier, ABI/functions %u env %s",variant,env);
            for(unsigned invalid=0;invalid<5;++invalid) {
                data[1]=0xcccccccc;r.pData=&data[1];r.DataSize=sizeof(UINT);r.pInfo=nullptr;
                unsigned ddi=122;
                if(invalid==0)ddi=121;
                if(invalid==1)r.DataSize=sizeof(UINT)-1;
                if(invalid==2)r.DataSize=sizeof(UINT)+1;
                if(invalid==3)r.pInfo=&data[0];
                if(invalid==4)r.pData=nullptr;
                check(engine_ddi::build_caps(caps,ddi,&r)==E_INVALIDARG && data[1]==0xcccccccc &&
                    data[0]==0xcccccccc && data[2]==0xcccccccc,"partial caps reject %u before write",invalid);
            }
        }
        engine_ddi::free_adapter_caps(caps);
    }
    SetEnvironmentVariableA("AMDGPU_WDDM_PARTIAL_NEGOTIATION",nullptr);
}
void test_ladder_caps(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    constexpr auto probe_name = L"AMDGPU_WDDM_LAB_DDI0102_LIMITS";
    wchar_t previous_probe[256]{};
    const DWORD previous_length = GetEnvironmentVariableW(probe_name, previous_probe, 256);
    if (previous_length >= 256) { check(false, "lab limit probe environment fits test guard"); return; }
    SetEnvironmentVariableW(probe_name, nullptr);
    Answers a = fl12_0();
    a.options19.SupportedSampleCountsWithNoOutputs = 0x1d;
    a.options19.MaxSamplerDescriptorHeapSize = 4096;
    a.options19.MaxSamplerDescriptorHeapSizeWithStaticSamplers = 2048;
    a.options19.MaxViewDescriptorHeapSize = 1000000;
    a.max_model = D3D_SHADER_MODEL_6_8;   // the model of a work graph program
    a.options21.WorkGraphsTier = D3D12_WORK_GRAPHS_TIER_1_0;
    a.options21.ExecuteIndirectTier = D3D12_EXECUTE_INDIRECT_TIER_1_1;
    auto* caps = query_stub(a, info, "DDI ladder");
    if (!caps) return;
    for (const UINT tier : {0u, 1u, 2u}) {
        a.tight_alignment.SupportTier = static_cast<D3D12_TIGHT_ALIGNMENT_TIER>(tier);
        auto* trial = query_stub(a, info, "tight alignment tier");
        if (trial) {
            D3D12DDI_TIGHT_ALIGNMENT_TIER_DATA_0111 value{};
            check(get(trial, D3D12DDICAPS_TYPE_TIGHT_ALIGNMENT_TIER_0111, value) == S_OK
                  && UINT(value.SupportTier) == (tier == 1 ? 1u : 0u),
                  "tight alignment engine tier %u maps only implemented tier 1", tier);
            engine_ddi::free_adapter_caps(trial);
        }
    }
    a.tight_alignment.SupportTier = D3D12_TIGHT_ALIGNMENT_TIER_1;
    a.unsupported = int(engine_ddi::tight::feature);
    if (auto* trial = query_stub(a, info, "unanswered tight alignment")) {
        D3D12DDI_TIGHT_ALIGNMENT_TIER_DATA_0111 value{};
        check(get(trial, D3D12DDICAPS_TYPE_TIGHT_ALIGNMENT_TIER_0111, value) == S_OK && !value.SupportTier,
              "unanswered engine tight alignment reports no support");
        engine_ddi::free_adapter_caps(trial);
    }
    a.unsupported = -1;
    a.surface_equations_hr = E_NOTIMPL;
    struct Row { D3D12DDICAPS_TYPE type; UINT size; UINT first; };
    const Row rows[] = {
        {D3D12DDICAPS_TYPE_OPTIONS_0098, sizeof(D3D12DDI_OPTIONS_DATA_0098), 98},
        {D3D12DDICAPS_TYPE_OPTIONS_0101, sizeof(D3D12DDI_OPTIONS_DATA_0101), 101},
        {D3D12DDICAPS_TYPE_OPTIONS_0102, sizeof(D3D12DDI_OPTIONS_DATA_0102), 102},
        {D3D12DDICAPS_TYPE_OPTIONS1_0103, sizeof(D3D12DDI_OPTIONS_DATA_0103), 103},
        {D3D12DDICAPS_TYPE_0103_WAVE_MMA, sizeof(D3D12DDI_WAVE_MMA_DATA_0103), 103},
        {D3D12DDI_FEATURE_D3D12_PREDICATION_106, sizeof(D3D12DDI_FEATURE_DATA_PREDICATION_106), 106},
        {D3D12DDI_FEATURE_PLACED_RESOURCE_SUPPORT_INFO_106,
            sizeof(D3D12DDI_FEATURE_DATA_PLACED_RESOURCE_SUPPORT_INFO_106), 106},
        {D3D12DDI_FEATURE_HARDWARE_COPY_106, sizeof(D3D12DDI_FEATURE_DATA_HARDWARE_COPY_106), 106},
        {D3D12DDICAPS_TYPE_OPTIONS_0109, sizeof(D3D12DDI_OPTIONS_DATA_0109), 109},
        {D3D12DDICAPS_TYPE_OPTIONS_0110, sizeof(D3D12DDI_OPTIONS_DATA_0110), 110},
        {D3D12DDICAPS_TYPE_TIGHT_ALIGNMENT_TIER_0111, sizeof(D3D12DDI_TIGHT_ALIGNMENT_TIER_DATA_0111), 111},
        {D3D12DDICAPS_TYPE_GUID_TEXTURE_LAYOUT_TIER_0111, sizeof(D3D12DDI_GUID_TEXTURE_LAYOUT_TIER_DATA_0111), 111},
        {D3D12DDICAPS_TYPE_GUID_TEXTURE_LAYOUT_GUID_SUPPORT_0111,
            sizeof(D3D12DDI_GUID_TEXTURE_LAYOUT_GUID_SUPPORT_DATA_0111), 111},
        {D3D12DDICAPS_TYPE_0112_NATIVE_FENCE_SUPPORT, sizeof(D3D12DDICAPS_NATIVE_FENCE_SUPPORT_DATA_0112), 112},
        {D3D12DDI_APPLICATION_SPECIFIC_DRIVER_STATE_113,
            sizeof(D3D12DDI_FEATURE_DATA_APPLICATION_SPECIFIC_DRIVER_STATE_113), 113},
        {D3D12DDICAPS_TYPE_OPTIONS_0118, sizeof(D3D12DDI_OPTIONS_DATA_0118), 118},
        {static_cast<D3D12DDICAPS_TYPE>(native12::sm610::kCapsVariableGroupSharedLimits),
            sizeof(native12::sm610::VariableGroupSharedLimitsData),
            native12::sm610::kCapsVariableGroupSharedLimitsMinDdi},
        {static_cast<D3D12DDICAPS_TYPE>(native12::sm610::kCapsDebugBreak),
            sizeof(native12::sm610::DebugBreakData), native12::sm610::kCapsDebugBreakMinDdi},
        {static_cast<D3D12DDICAPS_TYPE>(native12::sm610::kCapsUavOfDepthStencil),
            sizeof(native12::sm610::UavOfDepthStencilData), native12::sm610::kCapsUavOfDepthStencilMinDdi},
        {static_cast<D3D12DDICAPS_TYPE>(native12::sm610::kCapsLinearAlgebraSupport),
            sizeof(native12::sm610::LinearAlgebraSupportData), native12::sm610::kCapsLinearAlgebraSupportMinDdi},
    };
    for (const Row& row : rows) {
        alignas(16) unsigned char bytes[64];
        std::memset(bytes, 0xEE, sizeof(bytes));
        D3D12DDIARG_GETCAPS r{row.type, nullptr, bytes, row.size};
        const bool old_refused = engine_ddi::build_caps(caps, row.first - 1, &r) == E_INVALIDARG
            && untouched(bytes, sizeof(bytes));
        const uint32_t valid_ddi = row.first > 119u ? row.first : 119u;
        r.DataSize = row.size - 1;
        const bool short_refused = engine_ddi::build_caps(caps, valid_ddi, &r) == E_INVALIDARG
            && untouched(bytes, sizeof(bytes));
        r.DataSize = row.size + 1;
        const bool long_refused = engine_ddi::build_caps(caps, valid_ddi, &r) == E_INVALIDARG
            && untouched(bytes, sizeof(bytes));
        r.DataSize = row.size;
        const bool first_answered = engine_ddi::build_caps(caps, row.first, &r) == S_OK
            && untouched(bytes + row.size, sizeof(bytes) - row.size);
        check(old_refused && short_refused && long_refused && first_answered,
              "ladder cap %u: version and exact-size checks preserve memory; first version answers", UINT(row.type));
    }
    {
        // Application-specific driver state: the shell gives the CORE 0113 slots (driver/umd/d3d12/app-state-ddi.h).
        for (const UINT version : {113u, 119u}) {
            D3D12DDI_FEATURE_DATA_APPLICATION_SPECIFIC_DRIVER_STATE_113 data{FALSE};
            D3D12DDIARG_GETCAPS r{D3D12DDI_APPLICATION_SPECIFIC_DRIVER_STATE_113, nullptr, &data, sizeof(data)};
            check(engine_ddi::build_caps(caps, version, &r) == S_OK && data.Supported == TRUE,
                  "application-specific driver state is supported at DDI %u", version);
        }
        D3D12DDI_FEATURE_DATA_APPLICATION_SPECIFIC_DRIVER_STATE_113 data{FALSE};
        D3D12DDIARG_GETCAPS r{D3D12DDI_APPLICATION_SPECIFIC_DRIVER_STATE_113, nullptr, &data, sizeof(data)};
        check(engine_ddi::build_caps(caps, 112, &r) == E_INVALIDARG && data.Supported == FALSE,
              "application-specific driver state is refused before DDI 113");
    }
    {
        struct Guarded { UINT32 before, tier, after; } data{0xeeeeeeee, 0xeeeeeeee, 0xeeeeeeee};
        D3D12DDIARG_GETCAPS r{static_cast<D3D12DDICAPS_TYPE>(1110), nullptr, &data.tier, sizeof(data.tier)};
        check(engine_ddi::build_caps(caps, 119, &r) == S_OK && !data.tier
              && data.before == 0xeeeeeeee && data.after == 0xeeeeeeee,
              "Agility 721 linear algebra tier is zero with both canaries intact");
        r.pData = nullptr;
        check(engine_ddi::build_caps(caps, 119, &r) == E_INVALIDARG,
              "Agility 721 linear algebra refuses a null payload");
        for (const UINT type : {1100u, 1102u, 0xffffu}) {
            unsigned char bytes[64]; std::memset(bytes, 0xEE, sizeof(bytes));
            for (const UINT size : {0u, 8u, 16u, 24u, 40u, 48u}) {
                r = {static_cast<D3D12DDICAPS_TYPE>(type), nullptr, bytes + 8, size};
                check(engine_ddi::build_caps(caps, kDdi, &r) == E_NOTIMPL && untouched(bytes, sizeof(bytes)),
                      "unsupported caps %u size %u refuse without writes", type, size);
            }
        }
    }
    D3D12DDI_OPTIONS_DATA_0103 graph{};
    D3D12DDI_OPTIONS_DATA_0110 indirect{};
    D3D12DDI_OPTIONS_DATA_0118 ser{};
    D3D12DDI_OPTIONS_DATA_0102 limits{};
    check(get(caps, D3D12DDICAPS_TYPE_OPTIONS1_0103, graph) == S_OK
          && graph.WorkGraphsTier == D3D12DDI_WORK_GRAPHS_TIER_1_0,
          "engine work graphs tier 1.0 is forwarded");
    {
        D3D12DDIARG_GETCAPS before{D3D12DDICAPS_TYPE_OPTIONS1_0103, nullptr, &graph, sizeof(graph)};
        graph.WorkGraphsTier = static_cast<D3D12DDI_WORK_GRAPHS_TIER>(0xee);
        check(engine_ddi::build_caps(caps, 107, &before) == S_OK
              && graph.WorkGraphsTier == D3D12DDI_WORK_GRAPHS_TIER_NOT_SUPPORTED,
              "work graphs tier is not reported below DDI 0108, which has no work graph slots");
        Answers none = a;
        none.options21.WorkGraphsTier = D3D12_WORK_GRAPHS_TIER_NOT_SUPPORTED;
        if (auto* trial = query_stub(none, info, "no work graphs")) {
            graph.WorkGraphsTier = static_cast<D3D12DDI_WORK_GRAPHS_TIER>(0xee);
            check(get(trial, D3D12DDICAPS_TYPE_OPTIONS1_0103, graph) == S_OK
                  && graph.WorkGraphsTier == D3D12DDI_WORK_GRAPHS_TIER_NOT_SUPPORTED,
                  "an engine without work graphs keeps the tier not supported");
            engine_ddi::free_adapter_caps(trial);
        }
    }
    check(get(caps, D3D12DDICAPS_TYPE_OPTIONS_0110, indirect) == S_OK
          && indirect.ExecuteIndirectTier == D3D12DDI_EXECUTE_INDIRECT_TIER_1_1,
          "incrementing constant support follows the engine OPTIONS21 answer");
    check(get(caps, D3D12DDICAPS_TYPE_OPTIONS_0118, ser) == S_OK && !ser.ShaderExecutionReorderingActuallyReorders,
          "SER stays false without an engine SER contract");
    check(get(caps, D3D12DDICAPS_TYPE_OPTIONS_0102, limits) == S_OK
          && limits.SupportedSampleCountsWithNoOutputs == 0x1d && limits.MaxSamplerDescriptorHeapSize == 4096
          && limits.MaxSamplerDescriptorHeapSizeWithStaticSamplers == 2048 && limits.MaxViewDescriptorHeapSize == 1000000,
          "descriptor and no-output sample limits come from the engine OPTIONS19 answer");
    D3D12DDI_WAVE_MMA_DATA_0103 mma{};
    mma.InputDataType = D3D12DDI_WAVE_MMA_INPUT_DATATYPE_FLOAT;
    mma.M = D3D12DDI_WAVE_MMA_DIMENSION_16;
    mma.N = D3D12DDI_WAVE_MMA_DIMENSION_64;
    check(get(caps, D3D12DDICAPS_TYPE_0103_WAVE_MMA, mma) == S_OK && !mma.Supported
          && mma.InputDataType == D3D12DDI_WAVE_MMA_INPUT_DATATYPE_FLOAT
          && mma.M == D3D12DDI_WAVE_MMA_DIMENSION_16 && mma.N == D3D12DDI_WAVE_MMA_DIMENSION_64,
          "unsupported wave MMA preserves the caller's input dimensions and type");
    engine_ddi::free_adapter_caps(caps);

    const auto valid_limits = a.options19;
    for (unsigned invalid = 0; invalid != 5; ++invalid) {
        a.options19 = valid_limits;
        switch (invalid) {
        case 0: a.options19.SupportedSampleCountsWithNoOutputs = 0x1; break;
        case 1: a.options19.SupportedSampleCountsWithNoOutputs = 0x15; break; // Missing 8 samples.
        case 2: a.options19.MaxSamplerDescriptorHeapSize = 3999; break;
        case 3: a.options19.MaxSamplerDescriptorHeapSizeWithStaticSamplers = 2047; break;
        case 4: a.options19.MaxViewDescriptorHeapSize = 999999; break;
        }
        caps = query_stub(a, info, "OPTIONS0102 below-minimum negative control");
        if (!caps) continue;
        std::memset(&limits, 0xEE, sizeof(limits));
        check(get(caps, D3D12DDICAPS_TYPE_OPTIONS_0102, limits) == E_NOTIMPL && untouched(&limits, sizeof(limits)),
              "0102 refuses below-minimum field %u before exposing any partial payload", invalid);
        engine_ddi::free_adapter_caps(caps);
    }
    a.options19 = valid_limits;
    a.options19.SupportedSampleCountsWithNoOutputs = 0x1f;
    a.options19.MaxSamplerDescriptorHeapSize = 8192;
    caps = query_stub(a, info, "OPTIONS0102 above-minimum positive control");
    if (caps) {
        check(get(caps, D3D12DDICAPS_TYPE_OPTIONS_0102, limits) == S_OK
              && limits.SupportedSampleCountsWithNoOutputs == 0x1f && limits.MaxSamplerDescriptorHeapSize == 8192,
              "0102 preserves extra supported sample counts and larger actual heap limits");
        engine_ddi::free_adapter_caps(caps);
    }
    a.options19 = valid_limits;
    a.options19.SupportedSampleCountsWithNoOutputs = 0x1;
    a.options19.MaxSamplerDescriptorHeapSize = 2048;
    caps = query_stub(a, info, "OPTIONS0102 lab probe source");
    if (caps) {
        struct Probe { const wchar_t* arm; UINT mask; UINT samplers; };
        for (const Probe probe : {Probe{L"control", 1, 2048}, Probe{L"samples", 0x1d, 2048},
                                 Probe{L"samplers", 1, 4000}, Probe{L"both", 0x1d, 4000}}) {
            SetEnvironmentVariableW(probe_name, probe.arm);
            std::memset(&limits, 0xEE, sizeof(limits));
            const HRESULT hr = get(caps, D3D12DDICAPS_TYPE_OPTIONS_0102, limits);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
            check(hr == S_OK && limits.SupportedSampleCountsWithNoOutputs == probe.mask
                  && limits.MaxSamplerDescriptorHeapSize == probe.samplers
                  && limits.MaxSamplerDescriptorHeapSizeWithStaticSamplers == 2048 && limits.MaxViewDescriptorHeapSize == 1000000,
                  "lab probe %ls changes only its selected field(s), source otherwise preserved", probe.arm);
#else
            check(hr == E_NOTIMPL && untouched(&limits, sizeof(limits)),
                  "release ignores diagnostic environment %ls and refuses the invalid source limits", probe.arm);
#endif
        }
        for (const auto bad : {L"typo", L"both-extra-long-invalid-name"}) {
            SetEnvironmentVariableW(probe_name, bad);
            std::memset(&limits, 0xEE, sizeof(limits));
            const HRESULT hr = get(caps, D3D12DDICAPS_TYPE_OPTIONS_0102, limits);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
            check(hr == E_INVALIDARG && untouched(&limits, sizeof(limits)), "lab invalid probe name fails without payload write");
#else
            check(hr == E_NOTIMPL && untouched(&limits, sizeof(limits)), "release does not parse lab probe names");
#endif
        }
        SetEnvironmentVariableW(probe_name, nullptr);
        std::memset(&limits, 0xEE, sizeof(limits));
        check(get(caps, D3D12DDICAPS_TYPE_OPTIONS_0102, limits) == E_NOTIMPL && untouched(&limits, sizeof(limits)),
              "lab probe is off by default and unsetting it restores mandatory limit validation");
        engine_ddi::free_adapter_caps(caps);
    }
    a.options19 = valid_limits;
    a.unsupported = D3D12_FEATURE_D3D12_OPTIONS19;
    caps = query_stub(a, info, "unanswered OPTIONS19");
    if (caps) {
        std::memset(&limits, 0xEE, sizeof(limits));
        check(get(caps, D3D12DDICAPS_TYPE_OPTIONS_0102, limits) == E_NOTIMPL && untouched(&limits, sizeof(limits)),
              "unanswered engine limit query preserves the payload rather than fabricating zero limits");
        engine_ddi::free_adapter_caps(caps);
    }
    a.unsupported = D3D12_FEATURE_D3D12_OPTIONS21;
    caps = query_stub(a, info, "unanswered OPTIONS21");
    if (caps) {
        check(get(caps, D3D12DDICAPS_TYPE_OPTIONS_0110, indirect) == S_OK
              && indirect.ExecuteIndirectTier == D3D12DDI_EXECUTE_INDIRECT_TIER_1_0,
              "unanswered OPTIONS21 retains supported execute-indirect tier 1.0");
        engine_ddi::free_adapter_caps(caps);
    }
    SetEnvironmentVariableW(probe_name, previous_length ? previous_probe : nullptr);
}
#endif

void test_policy_stub(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    // An engine with heap serialization tier 0, so that every field can be overridden alone: UMA TRUE,
    // CacheCoherentUMA FALSE, heap tier 0 (DDI 0), and the constants IOCoherent FALSE, resource tier 0.
    Answers a = fl12_0();
    a.serialization.HeapSerializationTier = D3D12_HEAP_SERIALIZATION_TIER_0;
    engine_ddi::AdapterCaps* caps = query_stub(a, info, "policy, heap tier 0 engine");
    if (!caps) return;
    Snapshot base;
    const bool base_ok = snapshot(caps, base);
    check(base_ok && base.mem.UMA == TRUE && base.mem.CacheCoherent == FALSE && base.mem.IOCoherent == FALSE &&
              base.mem.HeapSerializationTier == D3D12DDI_HEAP_SERIALIZATION_TIER_0041_0 &&
              base.mem.ResourceSerializationTier == D3D12DDI_RESOURCE_SERIALIZATION_TIER_0041_0,
          "policy: without a policy 1002 is the engine's answer and the constants (UMA 1, CacheCoherent 0, "
          "IOCoherent 0, tiers 0 and 0)");

    Mem m;
    MemoryArchitecturePolicy p = policy();
    HRESULT hr = apply(caps, p, m);
    Snapshot after;
    check(hr == S_OK && same(m, base.mem) && snapshot(caps, after) && others_same(base, after),
          "policy: an all-Default policy leaves 1002, 1005 and 1006 byte for byte as without a policy");

    // Each field alone; every other field keeps its answer.
    struct One { const char* what; void (*set)(MemoryArchitecturePolicy&); void (*expect)(Mem&); };
    const One ones[] = {
        {"UMA False", [](MemoryArchitecturePolicy& q) { q.uma = PolicyBool::False; }, [](Mem& e) { e.UMA = FALSE; }},
        {"CacheCoherent True", [](MemoryArchitecturePolicy& q) { q.cache_coherent = PolicyBool::True; },
         [](Mem& e) { e.CacheCoherent = TRUE; }},
        {"IOCoherent True", [](MemoryArchitecturePolicy& q) { q.io_coherent = PolicyBool::True; },
         [](Mem& e) { e.IOCoherent = TRUE; }},
        {"HeapSerializationTier 0 explicit (the engine's value)",[](MemoryArchitecturePolicy& q) { q.heap_serialization_tier = {1, 0}; },
         [](Mem& e) { e.HeapSerializationTier = D3D12DDI_HEAP_SERIALIZATION_TIER_0041_0; }},
        {"ResourceSerializationTier 1", [](MemoryArchitecturePolicy& q) { q.resource_serialization_tier = {1, 1}; },
         [](Mem& e) { e.ResourceSerializationTier = D3D12DDI_RESOURCE_SERIALIZATION_TIER_0041_1; }},
        {"ResourceSerializationTier 2", [](MemoryArchitecturePolicy& q) { q.resource_serialization_tier = {1, 2}; },
         [](Mem& e) { e.ResourceSerializationTier = D3D12DDI_RESOURCE_SERIALIZATION_TIER_0041_2; }},
    };
    for (const One& one : ones) {
        p = policy();
        one.set(p);
        Mem expected = base.mem;
        one.expect(expected);
        hr = apply(caps, p, m);
        check(hr == S_OK && same(m, expected) && snapshot(caps, after) && others_same(base, after),
              "policy: %s alone changes that field of 1002 only (UMA %d, CacheCoherent %d, IOCoherent %d, tiers %d %d)",
              one.what, m.UMA, m.CacheCoherent, m.IOCoherent, static_cast<int>(m.HeapSerializationTier),
              static_cast<int>(m.ResourceSerializationTier));
    }

    // Every field explicit, the other way round from the engine where the rules allow it.
    p = policy();
    p.uma = PolicyBool::True;
    p.cache_coherent = PolicyBool::True;
    p.io_coherent = PolicyBool::True;
    p.heap_serialization_tier = {1, 1};
    p.resource_serialization_tier = {1, 2};
    hr = apply(caps, p, m);
    check(hr == S_OK && m.UMA == TRUE && m.CacheCoherent == TRUE && m.IOCoherent == TRUE &&
              m.HeapSerializationTier == D3D12DDI_HEAP_SERIALIZATION_TIER_0041_1 &&
              m.ResourceSerializationTier == D3D12DDI_RESOURCE_SERIALIZATION_TIER_0041_2,
          "policy: every field explicit (UMA, CacheCoherent, IOCoherent TRUE, tiers 1 and 2) is answered as set");
    const MemoryArchitecturePolicy all_explicit = p;
    const Mem kept = m;

    // Refusals keep the policy held before (all_explicit).
    struct Bad { const char* what; void (*set)(MemoryArchitecturePolicy&); };
    const Bad bads[] = {
        {"size 0", [](MemoryArchitecturePolicy& q) { q.size = 0; }},
        {"size + 4", [](MemoryArchitecturePolicy& q) { q.size = sizeof(q) + 4; }},
        {"UMA 3", [](MemoryArchitecturePolicy& q) { q.uma = static_cast<PolicyBool>(3); }},
        {"CacheCoherent 3", [](MemoryArchitecturePolicy& q) { q.cache_coherent = static_cast<PolicyBool>(3); }},
        {"IOCoherent 0xFFFFFFFF", [](MemoryArchitecturePolicy& q) { q.io_coherent = static_cast<PolicyBool>(~0u); }},
        {"heap tier set 2", [](MemoryArchitecturePolicy& q) { q.heap_serialization_tier = {2, 0}; }},
        {"heap tier Default with value 1", [](MemoryArchitecturePolicy& q) { q.heap_serialization_tier = {0, 1}; }},
        {"heap tier 2 (undefined at 0092)", [](MemoryArchitecturePolicy& q) { q.heap_serialization_tier = {1, 2}; }},
        {"resource tier 3 (undefined at 0092)",
         [](MemoryArchitecturePolicy& q) { q.resource_serialization_tier = {1, 3}; }},
        {"CacheCoherent True with UMA False",
         [](MemoryArchitecturePolicy& q) { q.uma = PolicyBool::False; q.cache_coherent = PolicyBool::True; }},
        {"heap tier 1 with resource tier Default (0)",
         [](MemoryArchitecturePolicy& q) { q.heap_serialization_tier = {1, 1}; }},
        {"heap tier 1 with resource tier 1",
         [](MemoryArchitecturePolicy& q) { q.heap_serialization_tier = {1, 1}; q.resource_serialization_tier = {1, 1}; }},
    };
    for (const Bad& bad : bads) {
        p = policy();
        bad.set(p);
        hr = apply(caps, p, m);
        check(hr == E_INVALIDARG && same(m, kept), "policy refused: %s; the policy held before stays (hr %08lx)",
              bad.what, static_cast<unsigned long>(hr));
    }
    check(engine_ddi::set_memory_architecture_policy(nullptr, &all_explicit) == E_INVALIDARG &&
              engine_ddi::set_memory_architecture_policy(caps, nullptr) == E_INVALIDARG && get_1002(caps, m) == S_OK &&
              same(m, kept),
          "policy refused: null caps or null policy");

    // Back to all Default: the answer without a policy again.
    hr = apply(caps, policy(), m);
    check(hr == S_OK && same(m, base.mem), "policy: an all-Default policy after others restores the engine's answer");
    engine_ddi::free_adapter_caps(caps);

    // The rules judge the resulting answer, Defaults resolved against the engine: an engine with cache-coherent UMA
    // refuses UMA False alone, and accepts IOCoherent alone.
    a = fl12_0();
    a.serialization.HeapSerializationTier = D3D12_HEAP_SERIALIZATION_TIER_0;
    a.architecture.CacheCoherentUMA = TRUE;
    caps = query_stub(a, info, "policy, cache-coherent UMA engine");
    if (caps) {
        Mem before;
        get_1002(caps, before);
        p = policy();
        p.uma = PolicyBool::False;
        hr = apply(caps, p, m);
        const bool refused = hr == E_INVALIDARG && same(m, before);
        p = policy();
        p.io_coherent = PolicyBool::True;
        hr = apply(caps, p, m);
        Mem expected = before;
        expected.IOCoherent = TRUE;
        check(refused && hr == S_OK && same(m, expected),
              "policy: UMA False alone on a cache-coherent UMA engine is refused; IOCoherent True alone is accepted");
        engine_ddi::free_adapter_caps(caps);
    }

    // An engine without UMA: IOCoherent True alone is accepted (I/O coherence is not a UMA property).
    a = fl12_0();
    a.serialization.HeapSerializationTier = D3D12_HEAP_SERIALIZATION_TIER_0;
    a.architecture.UMA = FALSE;
    a.architecture.CacheCoherentUMA = FALSE;
    caps = query_stub(a, info, "policy, engine without UMA");
    if (caps) {
        Mem before;
        get_1002(caps, before);
        p = policy();
        p.io_coherent = PolicyBool::True;
        hr = apply(caps, p, m);
        Mem expected = before;
        expected.IOCoherent = TRUE;
        check(hr == S_OK && same(m, expected) && !m.UMA && !m.CacheCoherent,
              "policy: IOCoherent True alone with the engine's UMA FALSE is accepted and changes IOCoherent only");
        engine_ddi::free_adapter_caps(caps);
    }

    // The fl12_0 engine reports heap serialization tier 10 (DDI 1) with the constant resource tier 0. Without a policy
    // that stays as it was; a policy's resulting answer may not keep that pair, whatever field the policy sets.
    caps = query_stub(fl12_0(), info, "policy, heap tier 10 engine");
    if (caps) {
        Mem before;
        get_1002(caps, before);
        p = policy();
        p.io_coherent = PolicyBool::True;
        hr = apply(caps, p, m);
        const bool refused = hr == E_INVALIDARG && same(m, before);
        p.resource_serialization_tier = {1, 2};
        hr = apply(caps, p, m);
        check(before.HeapSerializationTier == D3D12DDI_HEAP_SERIALIZATION_TIER_0041_1 && refused && hr == S_OK &&
                  m.IOCoherent && m.ResourceSerializationTier == D3D12DDI_RESOURCE_SERIALIZATION_TIER_0041_2,
              "policy: on a heap tier 1 engine IOCoherent alone is refused (heap tier 1 without resource tier 2) and "
              "accepted with resource tier 2");
        engine_ddi::free_adapter_caps(caps);
    }
}

// ---- Real engine --------------------------------------------------------------------------------------------------------
LONG g_services = 0;
HRESULT APIENTRY bind_queue(void*, void*, VkQueue) { InterlockedIncrement(&g_services); return E_FAIL; }
void APIENTRY unbind_queue(void*, void*, VkQueue) { InterlockedIncrement(&g_services); }

bool find_adapter(const wchar_t* filter, LUID& luid) {
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) return false;
    bool found = false;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; !found && factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
            (!filter || std::wcsstr(desc.Description, filter))) {
            std::printf("adapter: %ls\n", desc.Description);
            luid = desc.AdapterLuid;
            found = true;
        }
        adapter->Release();
    }
    factory->Release();
    return found;
}

int test_engine(const wchar_t* path, const wchar_t* adapter) {
    wchar_t full[MAX_PATH];
    HMODULE dll = nullptr;
    if (GetFullPathNameW(path, MAX_PATH, full, nullptr))
        dll = LoadLibraryExW(full, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE vulkan = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto gipa = vulkan ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(
                             reinterpret_cast<void*>(GetProcAddress(vulkan, "vkGetInstanceProcAddr")))
                       : nullptr;
    auto get_funcs = dll ? reinterpret_cast<PFN_BC250_VKD3D_ENGINE_GET_FUNCS>(
                               reinterpret_cast<void*>(GetProcAddress(dll, BC250_VKD3D_ENGINE_GET_FUNCS_NAME)))
                         : nullptr;
    LUID luid{};
    if (!get_funcs || !gipa || !find_adapter(adapter, luid)) {
        check(false, "setup: engine %s, export %s, vkGetInstanceProcAddr %s", dll ? "loaded" : "not loaded",
              get_funcs ? "found" : "missing", gipa ? "found" : "missing");
        return 1;
    }
    BC250_VKD3D_ENGINE_FUNCS funcs{};
    funcs.Size = sizeof(funcs);
    HRESULT hr = get_funcs(kAbi, &funcs);
    check(hr == S_OK && funcs.AbiVersion >= kAbi && funcs.QueryAdapterCaps,
          "GetFuncs fills QueryAdapterCaps (hr %08lx, engine ABI %u.%u)", static_cast<unsigned long>(hr),
          funcs.AbiVersion >> 16, funcs.AbiVersion & 0xFFFFu);
    if (hr != S_OK) return 1;

    // The create info the shell will pass to CreateDevice as well.
    BC250_VKD3D_SHELL_SERVICES services{sizeof(services), nullptr, bind_queue, unbind_queue};
    BC250_VKD3D_DEVICE_CREATE_INFO info{};
    info.Size = sizeof(info);
    info.AbiVersion = kAbi12;
    info.GetInstanceProcAddr = gipa;
    info.AdapterLuid = luid;
    info.MinimumFeatureLevel = D3D_FEATURE_LEVEL_11_0;
    info.QueueMode = BC250_VKD3D_QUEUE_MODE_INLINE;
    info.Services = &services;
    info.InstanceMode = BC250_VKD3D_INSTANCE_MODE_PRIVATE;
    engine_ddi::AdapterCaps* caps = nullptr;
    hr = engine_ddi::query_adapter_caps(&funcs, &info, &caps);
    check(hr == S_OK && caps && !g_services,
          "query_adapter_caps on the engine, INLINE create info: S_OK, no Services called (hr %08lx)",
          static_cast<unsigned long>(hr));
    if (!caps) return 1;

    HRESULT hr4 = E_FAIL;
    const D3D12DDI_3DPIPELINELEVEL level = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr4);
    D3D12DDI_3DPIPELINELEVEL l1007 = static_cast<D3D12DDI_3DPIPELINELEVEL>(0);
    const HRESULT hr7 = get(caps, D3D12DDICAPS_TYPE_3DPIPELINESUPPORT, l1007);
    const D3D12DDI_3DPIPELINELEVEL expected_1007 =
        level > D3D12DDI_3DPIPELINELEVEL_12_1 ? D3D12DDI_3DPIPELINELEVEL_12_1 : level;
    check(hr4 == S_OK && hr7 == S_OK && level >= D3D12DDI_3DPIPELINELEVEL_11_0 &&
              level <= D3D12DDI_3DPIPELINELEVEL_12_2 && l1007 == expected_1007,
          "1074 (8 bytes, runtime highest 12_2) = %d, 1007 (4 bytes) = %d (expected %d)",
          static_cast<int>(level), static_cast<int>(l1007), static_cast<int>(expected_1007));
    UINT n = 0;
    D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 sm{&n, nullptr};
    hr = get(caps, D3D12DDICAPS_TYPE_0011_SHADER_MODELS, sm);
    D3D12DDI_D3D12_OPTIONS_DATA_0089 o{};
    const HRESULT hr_o = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, o);
    D3D12DDI_SHADER_CAPS_0084 s{};
    const HRESULT hr_s = get(caps, D3D12DDICAPS_TYPE_SHADER, s);
    check(hr == S_OK && n >= 1 && hr_o == S_OK && hr_s == S_OK,
          "1012, 1006 and 1004 answered: %u shader models, binding tier %d, tiled tier %d, heap tier %d, waves %u-%u",
          n, static_cast<int>(o.ResourceBindingTier), static_cast<int>(o.TiledResourcesTier),
          static_cast<int>(o.ResourceHeapTier), s.WaveLaneCountMin, s.WaveLaneCountMax);
    const ModelList l = model_list(caps);
    const int o1091 = options_1091(caps);
    check(l.hr == S_OK && l.count >= 1 && l.count <= 10 && o1091 >= 0,
          "1012 ends at %x (%u models); 1091 SampleCmpGradientAndBias %d, ExtendedCommandInfo %d",
          l.hr == S_OK && l.count >= 1 && l.count <= 10 ? static_cast<unsigned>(l.models[l.count - 1]) : 0u, l.count,
          o1091 & 1, (o1091 >> 1) & 1);
    check_layout_sets(caps, "engine");
    check_none_types(caps, "engine");
    engine_ddi::free_adapter_caps(caps);
    return 0;
}
} // namespace

// V16 (BD-430): device-dependent texture layouts and DESC_0022 swizzle patterns built from
// BC250_VKD3D_FEATURE_SURFACE_EQUATIONS (engine ABI 1.12).
void test_surface_layouts(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    check(engine_ddi::caps_type_reads_engine(D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN),
          "surface layouts: caps_type_reads_engine(1061) is true");
    {
        UINT idx = 0;
        D3D12DDI_SWIZZLE_PATTERN_DESC_0022 pat;
        std::memset(&pat, 0xEE, sizeof(pat));
        const HRESULT hr = get(nullptr, D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN, pat, &idx);
        check(hr == E_INVALIDARG && untouched(&pat, sizeof(pat)),
              "surface layouts: 1061 without caps is E_INVALIDARG, nothing written (hr %08lx)",
              static_cast<unsigned long>(hr));
    }
    auto make_eq = [](UINT32 bits, UINT8 xor_ch, UINT8 xor_idx) {
        BC250_VKD3D_SURFACE_EQUATION eq{};
        eq.NumBits = bits;
        for (UINT32 b = 0; b < bits; ++b) {
            eq.Terms[0][b] = {1, static_cast<UINT8>(b & 1u), static_cast<UINT8>(b >> 1u), 0};
        }
        if (xor_ch <= 2) eq.Terms[1][bits - 1] = {1, xor_ch, xor_idx, 0};
        return eq;
    };
    // 3 equations: eq 0 and eq 1 identical, eq 2 distinct -> 2 tiled 2D + 1 LINEAR = 3 patterns,
    // plus 3*2 = 6 2-plane (pat0, pat1) pairs = 9 device-dependent layouts.
    BC250_VKD3D_SURFACE_EQUATION eqs[3] = {make_eq(12, 2, 0), make_eq(12, 2, 0), make_eq(16, 2, 1)};
    Answers a = fl12_0();
    a.surface_equations = eqs;
    a.surface_equation_count = 3;
    a.surface_equations_hr = S_OK;
    engine_ddi::AdapterCaps* caps = query_stub(a, info, "surface layouts (3 equations)");
    if (caps) {
        D3D12DDI_TEXTURE_LAYOUT_CAPS_0026 lc{};
        std::memset(&lc, 0xEE, sizeof(lc));
        const HRESULT hr = get(caps, D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT, lc);
        check(hr == S_OK && lc.DeviceDependentLayoutCount == 9 && lc.DeviceDependentSwizzleCount == 3 &&
                  !lc.IndexableSwizzlePatterns && !lc.SupportsRowMajorTexture,
              "surface layouts: 1060 reports 9 layouts (3 single + 6 planar pairs) and 3 patterns, "
              "IndexableSwizzlePatterns FALSE (hr %08lx, layouts %u, swizzles %u)",
              static_cast<unsigned long>(hr), lc.DeviceDependentLayoutCount, lc.DeviceDependentSwizzleCount);
        for (UINT i = 0; i < 3; ++i) {
            D3D12DDI_SWIZZLE_PATTERN sp[18]{};
            std::memset(sp, 0xEE, sizeof(sp));
            const HRESULT hrl = get(caps, D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT, sp, &i);
            bool sp_ok = hrl == S_OK;
            for (const auto p : sp)
                if (p != static_cast<D3D12DDI_SWIZZLE_PATTERN>(D3D12DDI_SP_DEVICE_DEPENDENT_0 + i)) sp_ok = false;
            check(sp_ok, "surface layouts: 1060 1-plane pInfo=%u fills 18 entries with 0x%x (hr %08lx)", i,
                  static_cast<unsigned>(D3D12DDI_SP_DEVICE_DEPENDENT_0 + i), static_cast<unsigned long>(hrl));

            D3D12DDI_SWIZZLE_PATTERN_DESC_0022 desc{};
            std::memset(&desc, 0xEE, sizeof(desc));
            const HRESULT hrp = get(caps, D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN, desc, &i);
            check(hrp == S_OK && desc.InterleavePatternSourceBits[0].Valid == 1 &&
                      desc.Flags == D3D12DDI_SWIZZLE_PATTERN_FLAGS_NONE,
                  "surface layouts: 1061 pInfo=%u returns valid DESC_0022 (hr %08lx)", i,
                  static_cast<unsigned long>(hrp));
        }
        // Verify 2-plane pair layouts 3..8 map plane 0 (slots 0..5) and plane 1 (slots 6..17) to distinct valid patterns.
        bool pairs_ok = true;
        for (UINT i = 3; i < 9; ++i) {
            D3D12DDI_SWIZZLE_PATTERN sp[18]{};
            std::memset(sp, 0xEE, sizeof(sp));
            if (get(caps, D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT, sp, &i) != S_OK) {
                pairs_ok = false;
                continue;
            }
            const D3D12DDI_SWIZZLE_PATTERN p0 = sp[0];
            const D3D12DDI_SWIZZLE_PATTERN p1 = sp[6];
            if (p0 == p1) pairs_ok = false;
            for (UINT j = 0; j < 6; ++j)
                if (sp[j] != p0) pairs_ok = false;
            for (UINT j = 6; j < 18; ++j)
                if (sp[j] != p1) pairs_ok = false;
        }
        check(pairs_ok, "surface layouts: 1060 planar pair layouts 3..8 map distinct plane 0 / plane 1 patterns");
        UINT bad_layout = 9;
        D3D12DDI_SWIZZLE_PATTERN sp[18]{};
        std::memset(sp, 0xEE, sizeof(sp));
        check(get(caps, D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT, sp, &bad_layout) == E_INVALIDARG &&
                  untouched(sp, sizeof(sp)),
              "surface layouts: 1060 out-of-range index refused untouched");
        UINT bad_pat = 3;
        D3D12DDI_SWIZZLE_PATTERN_DESC_0022 desc{};
        std::memset(&desc, 0xEE, sizeof(desc));
        check(get(caps, D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN, desc, &bad_pat) == E_INVALIDARG &&
                  untouched(&desc, sizeof(desc)) &&
                  get(caps, D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN, desc, nullptr) == E_INVALIDARG &&
                  untouched(&desc, sizeof(desc)),
              "surface layouts: 1061 out-of-range and null pInfo refused untouched");
        engine_ddi::free_adapter_caps(caps);
    }

    // Overflow retry: 260 equations (> 256 initial capacity) triggers S_FALSE retry and succeeds in 2 calls.
    std::vector<BC250_VKD3D_SURFACE_EQUATION> many(260, make_eq(12, 2, 0));
    many[259] = make_eq(16, 2, 2);
    Answers a_many = fl12_0();
    a_many.surface_equations = many.data();
    a_many.surface_equation_count = 260;
    a_many.surface_equations_hr = S_OK;
    g_answers = &a_many;
    g_calls = 0;
    const BC250_VKD3D_ENGINE_FUNCS funcs = stub_funcs();
    engine_ddi::AdapterCaps* caps_many = nullptr;
    const HRESULT hr_many = engine_ddi::query_adapter_caps(&funcs, &info, &caps_many);
    D3D12DDI_TEXTURE_LAYOUT_CAPS_0026 lc_many{};
    const HRESULT hr_lc = caps_many ? get(caps_many, D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT, lc_many) : E_FAIL;
    check(hr_many == S_OK && caps_many && g_calls == 2 && hr_lc == S_OK &&
              lc_many.DeviceDependentLayoutCount == 9 && lc_many.DeviceDependentSwizzleCount == 3,
          "surface layouts: >256 equations retries once after S_FALSE and captures equation 259 (hr %08lx, calls %d, layouts %u, swizzles %u)",
          static_cast<unsigned long>(hr_many), g_calls, lc_many.DeviceDependentLayoutCount,
          lc_many.DeviceDependentSwizzleCount);
    engine_ddi::free_adapter_caps(caps_many);
}

// Phase 3: Dynamic DX12 Ultimate capability plumbing (Profiles A through F2).
void test_dx12_ultimate_profiles(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    // Helper: Full DX12 Ultimate baseline (Profile C1).
    auto profile_c1 = []() {
        Answers a = fl12_0();
        a.max_level = D3D_FEATURE_LEVEL_12_2;
        a.max_model = D3D_SHADER_MODEL_6_8;
        a.options.ResourceBindingTier = D3D12_RESOURCE_BINDING_TIER_3;
        a.options.TiledResourcesTier = D3D12_TILED_RESOURCES_TIER_4;
        a.options.ResourceHeapTier = D3D12_RESOURCE_HEAP_TIER_2;
        a.options.ConservativeRasterizationTier = D3D12_CONSERVATIVE_RASTERIZATION_TIER_3;
        a.options.ROVsSupported = TRUE;
        a.options.TypedUAVLoadAdditionalFormats = TRUE;
        a.options.OutputMergerLogicOp = TRUE;
        a.options.VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation = TRUE;
        a.options1.WaveOps = TRUE;
        a.options1.Int64ShaderOps = TRUE;
        a.options2.DepthBoundsTestSupported = TRUE;
        a.options3.CopyQueueTimestampQueriesSupported = TRUE;
        a.options3.CastingFullyTypedFormatSupported = TRUE;
        a.options5.RaytracingTier = D3D12_RAYTRACING_TIER_1_1;
        a.options6.AdditionalShadingRatesSupported = TRUE;
        a.options6.PerPrimitiveShadingRateSupportedWithViewportIndexing = TRUE;
        a.options6.VariableShadingRateTier = D3D12_VARIABLE_SHADING_RATE_TIER_2;
        a.options6.ShadingRateImageTileSize = 8;
        a.options6.BackgroundProcessingSupported = FALSE;
        a.options7.MeshShaderTier = D3D12_MESH_SHADER_TIER_1;
        a.options7.SamplerFeedbackTier = D3D12_SAMPLER_FEEDBACK_TIER_0_9;
        a.options10.VariableRateShadingSumCombinerSupported = TRUE;
        a.options10.MeshShaderPerPrimitiveShadingRateSupported = TRUE;
        a.vrs_contract = {BC250_VKD3D_VRS_CONTRACT_REVISION, 1, 1, 1, 1, 8, 0, 0};
        return a;
    };

    auto query_1070 = [](const engine_ddi::AdapterCaps* caps, D3D12DDICAPS_SAMPLER_FEEDBACK_CAPS_0073& d,
                         void* pinfo = nullptr, UINT size = sizeof(D3D12DDICAPS_SAMPLER_FEEDBACK_CAPS_0073)) {
        return get(caps, D3D12DDICAPS_TYPE_SAMPLER_FEEDBACK_0073, d, pinfo, size);
    };

    // Null-caps validation on subtractive setters and caps_type_reads_engine(1070).
    check(engine_ddi::caps_type_reads_engine(D3D12DDICAPS_TYPE_SAMPLER_FEEDBACK_0073),
          "Phase3: caps_type_reads_engine(1070 SAMPLER_FEEDBACK_0073) is true");
    check(engine_ddi::set_vrs_reporting(nullptr, false) == E_INVALIDARG &&
              engine_ddi::set_sampler_feedback_reporting(nullptr, false) == E_INVALIDARG &&
              engine_ddi::set_feature_level_12_2_reporting(nullptr, false) == E_INVALIDARG &&
              engine_ddi::set_batched_markers_supported(nullptr, true) == E_INVALIDARG,
          "Phase3: subtractive and batched-marker setters refuse null caps with E_INVALIDARG");

    // ---- Profile A: BC-250 (GFX1013 Stock Regression Pin) ----
    {
        // A1: Strict Baseline No-RT / No-VRS / No-Mesh Mock
        Answers a = profile_c1();
        a.max_level = D3D_FEATURE_LEVEL_12_1;
        a.options5.RaytracingTier = D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
        a.options7.MeshShaderTier = D3D12_MESH_SHADER_TIER_NOT_SUPPORTED;
        a.options7.SamplerFeedbackTier = D3D12_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED;
        a.options6 = {};
        a.options10 = {};
        a.vrs_contract = {BC250_VKD3D_VRS_CONTRACT_REVISION, 0, 0, 0, 0, 0, 0, 0};
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "Profile A1 (BC-250 baseline)");
        if (caps) {
            HRESULT hr4 = E_FAIL;
            const D3D12DDI_3DPIPELINELEVEL l4 = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr4);
            D3D12DDI_3DPIPELINELEVEL l7{};
            const HRESULT hr7 = get(caps, D3D12DDICAPS_TYPE_3DPIPELINESUPPORT, l7);
            D3D12DDI_D3D12_OPTIONS_DATA_0089 o{};
            const HRESULT hro = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, o);
            D3D12DDICAPS_SAMPLER_FEEDBACK_CAPS_0073 sf;
            std::memset(&sf, 0xEE, sizeof(sf));
            const HRESULT hrsf = query_1070(caps, sf);
            check(hr4 == S_OK && l4 == D3D12DDI_3DPIPELINELEVEL_12_1 && hr7 == S_OK &&
                      l7 == D3D12DDI_3DPIPELINELEVEL_12_1 && hro == S_OK &&
                      o.RaytracingTier == D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED &&
                      o.MeshShaderTier == D3D12DDI_MESH_SHADER_TIER_NOT_SUPPORTED &&
                      o.VariableShadingRateTier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED &&
                      o.ShadingRateImageTileSize == 0 && !o.AdditionalShadingRatesSupported &&
                      !o.PerPrimitiveShadingRateSupportedWithViewportIndexing &&
                      !o.VariableRateShadingSumCombinerSupported &&
                      !o.MeshShaderPerPrimitiveShadingRateSupported &&
                      o.SamplerFeedbackTier == D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED &&
                      o.TiledResourcesTier == D3D12DDI_TILED_RESOURCES_TIER_3 &&
                      o.ResourceBindingTier == D3D12DDI_RESOURCE_BINDING_TIER_3 &&
                      o.ConservativeRasterizationTier == D3D12DDI_CONSERVATIVE_RASTERIZATION_TIER_3 &&
                      hrsf == E_NOTIMPL && untouched(&sf, sizeof(sf)),
                  "Profile A1 (BC-250 baseline): 1074=12_1, 1007=12_1, no RT/Mesh/VRS/SF, 1070=E_NOTIMPL untouched");
            engine_ddi::free_adapter_caps(caps);
        }
    }
    {
        // A2: Live BC-250 RADV Feature Snapshot (RT 1.1 + Mesh 1 + SF 0.9 + NO VRS)
        Answers a = profile_c1();
        a.max_level = D3D_FEATURE_LEVEL_12_1;
        a.options6 = {};
        a.options10 = {};
        a.vrs_contract = {BC250_VKD3D_VRS_CONTRACT_REVISION, 0, 0, 0, 0, 0, 0, 0};
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "Profile A2 (BC-250 live snapshot)");
        if (caps) {
            HRESULT hr4 = E_FAIL;
            const D3D12DDI_3DPIPELINELEVEL l4 = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr4);
            D3D12DDI_3DPIPELINELEVEL l7{};
            const HRESULT hr7 = get(caps, D3D12DDICAPS_TYPE_3DPIPELINESUPPORT, l7);
            D3D12DDI_D3D12_OPTIONS_DATA_0089 o{};
            const HRESULT hro = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, o);
            D3D12DDICAPS_SAMPLER_FEEDBACK_CAPS_0073 sf{};
            sf.Desc.Type = D3D12DDI_SHADING_RATE_COMBINER_0073_MINLOD;
            sf.Desc.LODRegion = {16, 16};
            sf.TargetedResource = {1920, 1080, 1, 1};
            const HRESULT hrsf = query_1070(caps, sf);
            check(hr4 == S_OK && l4 == D3D12DDI_3DPIPELINELEVEL_12_1 && hr7 == S_OK &&
                      l7 == D3D12DDI_3DPIPELINELEVEL_12_1 && hro == S_OK &&
                      o.RaytracingTier == D3D12DDI_RAYTRACING_TIER_1_1 &&
                      o.MeshShaderTier == D3D12DDI_MESH_SHADER_TIER_1 &&
                      o.SamplerFeedbackTier == D3D12DDI_SAMPLER_FEEDBACK_TIER_0_9 &&
                      o.VariableShadingRateTier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED &&
                      o.ShadingRateImageTileSize == 0 && !o.MeshShaderPerPrimitiveShadingRateSupported &&
                      hrsf == S_OK && sf.FeedbackMapSize.Width == 120 && sf.FeedbackMapSize.Height == 68,
                  "Profile A2 (BC-250 live RADV snapshot): 1074=12_1 (no false 12_2), RT=1.1, Mesh=1, SF=0.9, VRS=0, 1070=S_OK");
            engine_ddi::free_adapter_caps(caps);
        }
    }

    // ---- Profile B: PlayStation 5 Oberon ----
    {
        // B1: RT 1.1 Only, No VRS / No Mesh / No SamplerFeedback
        Answers a = profile_c1();
        a.max_level = D3D_FEATURE_LEVEL_12_1;
        a.options5.RaytracingTier = D3D12_RAYTRACING_TIER_1_1;
        a.options7.MeshShaderTier = D3D12_MESH_SHADER_TIER_NOT_SUPPORTED;
        a.options7.SamplerFeedbackTier = D3D12_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED;
        a.options6 = {};
        a.options10 = {};
        a.vrs_contract = {BC250_VKD3D_VRS_CONTRACT_REVISION, 0, 0, 0, 0, 0, 0, 0};
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "Profile B1 (Oberon RT 1.1)");
        if (caps) {
            HRESULT hr4 = E_FAIL;
            const D3D12DDI_3DPIPELINELEVEL l4 = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr4);
            D3D12DDI_3DPIPELINELEVEL l7{};
            const HRESULT hr7 = get(caps, D3D12DDICAPS_TYPE_3DPIPELINESUPPORT, l7);
            D3D12DDI_D3D12_OPTIONS_DATA_0089 o{};
            const HRESULT hro = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, o);
            check(hr4 == S_OK && l4 == D3D12DDI_3DPIPELINELEVEL_12_1 && hr7 == S_OK &&
                      l7 == D3D12DDI_3DPIPELINELEVEL_12_1 && hro == S_OK &&
                      o.RaytracingTier == D3D12DDI_RAYTRACING_TIER_1_1 &&
                      o.MeshShaderTier == D3D12DDI_MESH_SHADER_TIER_NOT_SUPPORTED &&
                      o.VariableShadingRateTier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED &&
                      o.SamplerFeedbackTier == D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED,
                  "Profile B1 (Oberon RT 1.1 only): RT=1.1, Mesh/VRS/SF=0, 1074=12_1, 1007=12_1");
            engine_ddi::free_adapter_caps(caps);
        }
    }
    {
        // B2: Oberon RT 1.2 + SM 6.9 at DDI >= 94, still no VRS
        Answers a = profile_c1();
        a.max_level = D3D_FEATURE_LEVEL_12_1;
        a.max_model = D3D_SHADER_MODEL_6_9;
        a.options1.WaveOps = TRUE;
        a.options1.Int64ShaderOps = TRUE;
        a.options4.Native16BitShaderOpsSupported = TRUE;
        a.options5.RaytracingTier = static_cast<D3D12_RAYTRACING_TIER>(engine_ddi::rt12::kTier);
        a.options7.MeshShaderTier = D3D12_MESH_SHADER_TIER_NOT_SUPPORTED;
        a.options7.SamplerFeedbackTier = D3D12_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED;
        a.options6 = {};
        a.options10 = {};
        a.vrs_contract = {BC250_VKD3D_VRS_CONTRACT_REVISION, 0, 0, 0, 0, 0, 0, 0};
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "Profile B2 (Oberon RT 1.2)");
        if (caps) {
            const HRESULT hrt = engine_ddi::set_raytracing_tier12_reporting(caps, true);
            D3D12DDI_D3D12_OPTIONS_DATA_0089 o94{}, o92{};
            D3D12DDIARG_GETCAPS r94{D3D12DDICAPS_TYPE_D3D12_OPTIONS, nullptr, &o94, sizeof(o94)};
            D3D12DDIARG_GETCAPS r92{D3D12DDICAPS_TYPE_D3D12_OPTIONS, nullptr, &o92, sizeof(o92)};
            const HRESULT hr94 = engine_ddi::build_caps(caps, 94, &r94);
            const HRESULT hr92 = engine_ddi::build_caps(caps, 92, &r92);
            HRESULT hr4 = E_FAIL;
            const D3D12DDI_3DPIPELINELEVEL l4 = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr4);
            check(hrt == S_OK && hr94 == S_OK && hr92 == S_OK && hr4 == S_OK &&
                      static_cast<UINT>(o94.RaytracingTier) == engine_ddi::rt12::kTier &&
                      o92.RaytracingTier == D3D12DDI_RAYTRACING_TIER_1_1 &&
                      l4 == D3D12DDI_3DPIPELINELEVEL_12_1,
                  "Profile B2 (Oberon RT 1.2 + SM 6.9, no VRS): RT=1.2@94, RT=1.1@92, 1074 stays 12_1");
            engine_ddi::free_adapter_caps(caps);
        }
    }

    // ---- Profile C: Full DX12 Ultimate GPU ----
    {
        // C1: Standard Full DX12 Ultimate (SM 6.8, RT 1.1, Mesh 1, VRS Tier 2 tile=8, SF 0.9)
        const Answers a = profile_c1();
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "Profile C1 (Full DX12 Ultimate)");
        if (caps) {
            HRESULT hr4 = E_FAIL, hr4_121 = E_FAIL;
            const D3D12DDI_3DPIPELINELEVEL l4 = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr4);
            const D3D12DDI_3DPIPELINELEVEL l4_121 = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_1, hr4_121);
            D3D12DDI_3DPIPELINELEVEL l7{};
            const HRESULT hr7 = get(caps, D3D12DDICAPS_TYPE_3DPIPELINESUPPORT, l7);
            D3D12DDI_D3D12_OPTIONS_DATA_0089 o{};
            const HRESULT hro = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, o);
            const ModelList ml = model_list(caps);
            D3D12DDICAPS_SAMPLER_FEEDBACK_CAPS_0073 sf{};
            sf.Desc.Type = D3D12DDI_SHADING_RATE_COMBINER_0073_MINLOD;
            sf.Desc.LODRegion = {16, 16};
            sf.TargetedResource = {1920, 1080, 1, 1};
            const HRESULT hrsf = query_1070(caps, sf);
            check(hr4 == S_OK && l4 == D3D12DDI_3DPIPELINELEVEL_12_2 &&
                      hr4_121 == S_OK && l4_121 == D3D12DDI_3DPIPELINELEVEL_12_1 &&
                      hr7 == S_OK && l7 == D3D12DDI_3DPIPELINELEVEL_12_1 &&
                      hro == S_OK &&
                      o.RaytracingTier == D3D12DDI_RAYTRACING_TIER_1_1 &&
                      o.MeshShaderTier == D3D12DDI_MESH_SHADER_TIER_1 &&
                      o.VariableShadingRateTier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_2 &&
                      o.ShadingRateImageTileSize == 8 &&
                      o.AdditionalShadingRatesSupported == TRUE &&
                      o.PerPrimitiveShadingRateSupportedWithViewportIndexing == TRUE &&
                      o.VariableRateShadingSumCombinerSupported == TRUE &&
                      o.MeshShaderPerPrimitiveShadingRateSupported == TRUE &&
                      o.SamplerFeedbackTier == D3D12DDI_SAMPLER_FEEDBACK_TIER_0_9 &&
                      o.TiledResourcesTier == D3D12DDI_TILED_RESOURCES_TIER_3 &&
                      o.ResourceBindingTier == D3D12DDI_RESOURCE_BINDING_TIER_3 &&
                      o.ResourceHeapTier == D3D12DDI_RESOURCE_HEAP_TIER_2 &&
                      o.ConservativeRasterizationTier == D3D12DDI_CONSERVATIVE_RASTERIZATION_TIER_3 &&
                      ml.hr == S_OK && ml.count == 10 && ml.models[ml.count - 1] == D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108 &&
                      hrsf == S_OK && sf.FeedbackMapSize.Width == 120 && sf.FeedbackMapSize.Height == 68,
                  "Profile C1 (Full DX12 Ultimate): 1074=12_2 (clamps 12_1), 1007=12_1, all 4 pillars + 1012 + 1070");
            engine_ddi::free_adapter_caps(caps);
        }
    }
    {
        // C2: Full DX12 Ultimate + RT 1.2 + SM 6.9 + SF 1.0 + Tile Size 16 and 32
        for (UINT tile : {16u, 32u}) {
            Answers a = profile_c1();
            a.max_model = D3D_SHADER_MODEL_6_9;
            a.options4.Native16BitShaderOpsSupported = TRUE;
            a.options5.RaytracingTier = static_cast<D3D12_RAYTRACING_TIER>(engine_ddi::rt12::kTier);
            a.options6.ShadingRateImageTileSize = tile;
            a.vrs_contract.ShadingRateImageTileSize = tile;
            a.options7.SamplerFeedbackTier = D3D12_SAMPLER_FEEDBACK_TIER_1_0;
            engine_ddi::AdapterCaps* caps = query_stub(a, info, "Profile C2");
            if (caps) {
                const HRESULT hrt = engine_ddi::set_raytracing_tier12_reporting(caps, true);
                HRESULT hr4 = E_FAIL;
                const D3D12DDI_3DPIPELINELEVEL l4 = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr4);
                D3D12DDI_3DPIPELINELEVEL l7{};
                const HRESULT hr7 = get(caps, D3D12DDICAPS_TYPE_3DPIPELINESUPPORT, l7);
                D3D12DDI_D3D12_OPTIONS_DATA_0089 o{};
                const HRESULT hro = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, o);
                check(hrt == S_OK && hr4 == S_OK && l4 == D3D12DDI_3DPIPELINELEVEL_12_2 &&
                          hr7 == S_OK && l7 == D3D12DDI_3DPIPELINELEVEL_12_1 && hro == S_OK &&
                          static_cast<UINT>(o.RaytracingTier) == engine_ddi::rt12::kTier &&
                          o.VariableShadingRateTier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_2 &&
                          o.ShadingRateImageTileSize == tile &&
                          o.SamplerFeedbackTier == D3D12DDI_SAMPLER_FEEDBACK_TIER_1_0,
                      "Profile C2 (RT 1.2 + SM 6.9 + SF 1.0 + tile=%u): 1074=12_2, 1007=12_1", tile);
                engine_ddi::free_adapter_caps(caps);
            }
        }
    }

    // ---- Profile D: Partial DX12 Ultimate Negative Controls (D1..D14) ----
    auto run_d = [&](const char* name, auto mutate_ans, auto mutate_caps, auto extra_check) {
        Answers a = profile_c1();
        mutate_ans(a);
        engine_ddi::AdapterCaps* caps = query_stub(a, info, name);
        if (!caps) return;
        const HRESULT hrm = mutate_caps(caps);
        HRESULT hr4 = E_FAIL;
        const D3D12DDI_3DPIPELINELEVEL l4 = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr4);
        D3D12DDI_3DPIPELINELEVEL l7{};
        const HRESULT hr7 = get(caps, D3D12DDICAPS_TYPE_3DPIPELINESUPPORT, l7);
        D3D12DDI_D3D12_OPTIONS_DATA_0089 o{};
        const HRESULT hro = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, o);
        const bool extra = extra_check(caps, o);
        check(hrm == S_OK && hr4 == S_OK && l4 == D3D12DDI_3DPIPELINELEVEL_12_1 &&
                  hr7 == S_OK && l7 == D3D12DDI_3DPIPELINELEVEL_12_1 && hro == S_OK && extra,
              "Profile %s: 1074 drops to 12_1 (got %d), 1007=12_1, extra=%d",
              name, static_cast<int>(l4), static_cast<int>(extra));
        engine_ddi::free_adapter_caps(caps);
    };
    auto noop_ans = [](Answers&) {};
    auto noop_caps = [](engine_ddi::AdapterCaps*) { return S_OK; };
    auto noop_extra = [](const engine_ddi::AdapterCaps*, const D3D12DDI_D3D12_OPTIONS_DATA_0089&) { return true; };

    run_d("D1a (no RT)", [](Answers& a) { a.options5.RaytracingTier = D3D12_RAYTRACING_TIER_NOT_SUPPORTED; }, noop_caps,
          [](const engine_ddi::AdapterCaps*, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              return o.RaytracingTier == D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED;
          });
    run_d("D1b (RT 1.0)", [](Answers& a) { a.options5.RaytracingTier = D3D12_RAYTRACING_TIER_1_0; }, noop_caps,
          [](const engine_ddi::AdapterCaps*, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              return o.RaytracingTier == D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED;
          });
    run_d("D1c (RT reporting off)", noop_ans,
          [](engine_ddi::AdapterCaps* c) { return engine_ddi::set_raytracing_tier_reporting(c, false); },
          [](const engine_ddi::AdapterCaps*, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              return o.RaytracingTier == D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED;
          });
    run_d("D2 (no Mesh)", [](Answers& a) { a.options7.MeshShaderTier = D3D12_MESH_SHADER_TIER_NOT_SUPPORTED; }, noop_caps,
          [](const engine_ddi::AdapterCaps*, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              return o.MeshShaderTier == D3D12DDI_MESH_SHADER_TIER_NOT_SUPPORTED &&
                     !o.MeshShaderPerPrimitiveShadingRateSupported;
          });
    run_d("D3a (VRS Tier 1)",
          [](Answers& a) {
              a.options6.VariableShadingRateTier = D3D12_VARIABLE_SHADING_RATE_TIER_1;
              a.options6.ShadingRateImageTileSize = 0;
          },
          noop_caps,
          [](const engine_ddi::AdapterCaps*, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              return o.VariableShadingRateTier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_1 &&
                     o.ShadingRateImageTileSize == 0 && !o.PerPrimitiveShadingRateSupportedWithViewportIndexing &&
                     !o.VariableRateShadingSumCombinerSupported && !o.MeshShaderPerPrimitiveShadingRateSupported;
          });
    run_d("D3b (VRS off)",
          [](Answers& a) { a.options6.VariableShadingRateTier = D3D12_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED; },
          noop_caps,
          [](const engine_ddi::AdapterCaps*, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              return o.VariableShadingRateTier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED &&
                     o.ShadingRateImageTileSize == 0 && !o.AdditionalShadingRatesSupported &&
                     !o.PerPrimitiveShadingRateSupportedWithViewportIndexing &&
                     !o.VariableRateShadingSumCombinerSupported && !o.MeshShaderPerPrimitiveShadingRateSupported;
          });
    run_d("D3c (vrs-tier-off)", noop_ans,
          [](engine_ddi::AdapterCaps* c) { return engine_ddi::set_vrs_reporting(c, false); },
          [](const engine_ddi::AdapterCaps*, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              return o.VariableShadingRateTier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED &&
                     o.ShadingRateImageTileSize == 0 && !o.AdditionalShadingRatesSupported &&
                     !o.PerPrimitiveShadingRateSupportedWithViewportIndexing &&
                     !o.VariableRateShadingSumCombinerSupported && !o.MeshShaderPerPrimitiveShadingRateSupported;
          });
    run_d("D4a (no SamplerFeedback)",
          [](Answers& a) { a.options7.SamplerFeedbackTier = D3D12_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED; }, noop_caps,
          [&](const engine_ddi::AdapterCaps* c, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              D3D12DDICAPS_SAMPLER_FEEDBACK_CAPS_0073 sf{};
              return o.SamplerFeedbackTier == D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED &&
                     query_1070(c, sf) == E_NOTIMPL;
          });
    run_d("D4b (sampler-feedback-off)", noop_ans,
          [](engine_ddi::AdapterCaps* c) { return engine_ddi::set_sampler_feedback_reporting(c, false); },
          [&](const engine_ddi::AdapterCaps* c, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              D3D12DDICAPS_SAMPLER_FEEDBACK_CAPS_0073 sf{};
              return o.SamplerFeedbackTier == D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED &&
                     query_1070(c, sf) == E_NOTIMPL;
          });
    run_d("D5 (Binding Tier 2)",
          [](Answers& a) { a.options.ResourceBindingTier = D3D12_RESOURCE_BINDING_TIER_2; }, noop_caps,
          [](const engine_ddi::AdapterCaps*, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              return o.ResourceBindingTier == D3D12DDI_RESOURCE_BINDING_TIER_2;
          });
    run_d("D6 (Tiled Tier 2)",
          [](Answers& a) { a.options.TiledResourcesTier = D3D12_TILED_RESOURCES_TIER_2; }, noop_caps,
          [](const engine_ddi::AdapterCaps*, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              return o.TiledResourcesTier == D3D12DDI_TILED_RESOURCES_TIER_2;
          });
    run_d("D7 (Heap Tier 1)",
          [](Answers& a) { a.options.ResourceHeapTier = D3D12_RESOURCE_HEAP_TIER_1; }, noop_caps,
          [](const engine_ddi::AdapterCaps*, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              return o.ResourceHeapTier == D3D12DDI_RESOURCE_HEAP_TIER_1;
          });
    run_d("D8 (ConservativeRaster Tier 2)",
          [](Answers& a) { a.options.ConservativeRasterizationTier = D3D12_CONSERVATIVE_RASTERIZATION_TIER_2; },
          noop_caps,
          [](const engine_ddi::AdapterCaps*, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              return o.ConservativeRasterizationTier == D3D12DDI_CONSERVATIVE_RASTERIZATION_TIER_2;
          });
    run_d("D9a (SM 6.4)", [](Answers& a) { a.max_model = D3D_SHADER_MODEL_6_4; }, noop_caps,
          [](const engine_ddi::AdapterCaps*, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              return o.MeshShaderTier == D3D12DDI_MESH_SHADER_TIER_NOT_SUPPORTED &&
                     o.SamplerFeedbackTier == D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED;
          });
    run_d("D9b (SM ceiling 6.4)", noop_ans,
          [](engine_ddi::AdapterCaps* c) { return engine_ddi::set_shader_model_ceiling(c, D3D_SHADER_MODEL_6_4); },
          [](const engine_ddi::AdapterCaps*, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              return o.MeshShaderTier == D3D12DDI_MESH_SHADER_TIER_NOT_SUPPORTED &&
                     o.SamplerFeedbackTier == D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED;
          });
    run_d("D10 (no DepthBounds)", [](Answers& a) { a.options2.DepthBoundsTestSupported = FALSE; }, noop_caps,
          [](const engine_ddi::AdapterCaps*, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              return o.DepthBoundsTestSupported == FALSE;
          });
    run_d("D11 (no CopyQueueTimestamp)",
          [](Answers& a) { a.options3.CopyQueueTimestampQueriesSupported = FALSE; }, noop_caps,
          [](const engine_ddi::AdapterCaps*, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              return o.CopyQueueTimestampQueriesSupported == FALSE;
          });
    run_d("D12 (no CastingFullyTypedFormat)",
          [](Answers& a) { a.options3.CastingFullyTypedFormatSupported = FALSE; }, noop_caps, noop_extra);
    run_d("D13a (no VPAndRTArrayIndex)",
          [](Answers& a) {
              a.options.VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation = FALSE;
          },
          noop_caps, noop_extra);
    run_d("D13b (no WaveOps)", [](Answers& a) { a.options1.WaveOps = FALSE; }, noop_caps, noop_extra);
    run_d("D13c (no Int64ShaderOps)", [](Answers& a) { a.options1.Int64ShaderOps = FALSE; }, noop_caps, noop_extra);
    run_d("D14 (feature-level-12-2-off)", noop_ans,
          [](engine_ddi::AdapterCaps* c) { return engine_ddi::set_feature_level_12_2_reporting(c, false); },
          [](const engine_ddi::AdapterCaps*, const D3D12DDI_D3D12_OPTIONS_DATA_0089& o) {
              return o.RaytracingTier == D3D12DDI_RAYTRACING_TIER_1_1 &&
                     o.MeshShaderTier == D3D12DDI_MESH_SHADER_TIER_1 &&
                     o.VariableShadingRateTier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_2 &&
                     o.SamplerFeedbackTier == D3D12DDI_SAMPLER_FEEDBACK_TIER_0_9;
          });

    // ---- Profile E: Fact M922 VRS Emulation Guard Matrix (E1..E6) ----
    auto run_e = [&](const char* name, auto mutate, D3D12DDI_VARIABLE_SHADING_RATE_TIER want_tier, UINT want_tile) {
        Answers a = profile_c1();
        mutate(a);
        engine_ddi::AdapterCaps* caps = query_stub(a, info, name);
        if (!caps) return;
        HRESULT hr4 = E_FAIL;
        const D3D12DDI_3DPIPELINELEVEL l4 = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr4);
        D3D12DDI_D3D12_OPTIONS_DATA_0089 o{};
        const HRESULT hro = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, o);
        const bool tier_ok = o.VariableShadingRateTier == want_tier && o.ShadingRateImageTileSize == want_tile;
        const bool companion_ok =
            want_tier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED
                ? (!o.AdditionalShadingRatesSupported && !o.PerPrimitiveShadingRateSupportedWithViewportIndexing &&
                   !o.VariableRateShadingSumCombinerSupported && !o.MeshShaderPerPrimitiveShadingRateSupported)
                : (!o.PerPrimitiveShadingRateSupportedWithViewportIndexing &&
                   !o.VariableRateShadingSumCombinerSupported && !o.MeshShaderPerPrimitiveShadingRateSupported);
        check(hr4 == S_OK && hro == S_OK && tier_ok && companion_ok && l4 == D3D12DDI_3DPIPELINELEVEL_12_1,
              "Profile %s: VRS tier=%d (want %d), tile=%u (want %u), 1074=%d",
              name, static_cast<int>(o.VariableShadingRateTier), static_cast<int>(want_tier),
              o.ShadingRateImageTileSize, want_tile, static_cast<int>(l4));
        engine_ddi::free_adapter_caps(caps);
    };

    run_e("E1 (no NativePipeline)", [](Answers& a) { a.vrs_contract.NativePipelineShadingRate = 0; },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED, 0);
    run_e("E2 (EmulatedVrs=1)", [](Answers& a) { a.vrs_contract.EmulatedVrs = 1; },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED, 0);
    run_e("E3 (ABI 1.12 engine without VRS contract)", [](Answers& a) { a.vrs_contract_unsupported = true; },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED, 0);
    run_e("E4a-native (Tier 2 tile=0, native pipe=1)",
          [](Answers& a) {
              a.options6.ShadingRateImageTileSize = 0;
              a.vrs_contract.ShadingRateImageTileSize = 0;
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_1, 0);
    run_e("E4a-nonative (Tier 2 tile=0, native pipe=0)",
          [](Answers& a) {
              a.options6.ShadingRateImageTileSize = 0;
              a.vrs_contract.NativePipelineShadingRate = 0;
              a.vrs_contract.ShadingRateImageTileSize = 0;
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED, 0);
    run_e("E4b-tile4 (invalid tile=4)",
          [](Answers& a) {
              a.options6.ShadingRateImageTileSize = 4;
              a.vrs_contract.ShadingRateImageTileSize = 4;
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_1, 0);
    run_e("E4b-tile64 (invalid tile=64)",
          [](Answers& a) {
              a.options6.ShadingRateImageTileSize = 64;
              a.vrs_contract.ShadingRateImageTileSize = 64;
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_1, 0);
    run_e("E4b-mismatch (tile mismatch 8 vs 16)",
          [](Answers& a) {
              a.options6.ShadingRateImageTileSize = 8;
              a.vrs_contract.ShadingRateImageTileSize = 16;
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_1, 0);
    run_e("E5a (NativeAttachment=0)", [](Answers& a) { a.vrs_contract.NativeAttachmentShadingRate = 0; },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_1, 0);
    run_e("E5b (NativePrimitive=0)", [](Answers& a) { a.vrs_contract.NativePrimitiveShadingRate = 0; },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_1, 0);
    run_e("E5c (NonTrivialCombinerOps=0)", [](Answers& a) { a.vrs_contract.NonTrivialCombinerOps = 0; },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_1, 0);
    run_e("E6 (unanswered OPTIONS6)", [](Answers& a) { a.unsupported = D3D12_FEATURE_D3D12_OPTIONS6; },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED, 0);

    // ---- Profile E7: VRS Contract Revision 1 & 2 (Native HW + Software Tier 1/2 + NOOP_STUB fail-closed) ----
    constexpr uint32_t kVrsFlagSoftwareTier1 = 1u << 0;
    constexpr uint32_t kVrsFlagNoopStub = 1u << 1;
    constexpr uint32_t kVrsFlagSoftwareTier2 = 1u << 2;
    {
        // E7a0: Rev 1 native HW stays backwards-compatible (Tier 2 and FL 12_2).
        Answers a = profile_c1();
        a.vrs_contract = {1u, 1, 1, 1, 1, 8, 0, 0};
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "E7a0 (Rev 1 native HW Tier 2)");
        if (caps) {
            HRESULT hr4 = E_FAIL;
            const D3D12DDI_3DPIPELINELEVEL l4 = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr4);
            D3D12DDI_D3D12_OPTIONS_DATA_0089 o{};
            const HRESULT hro = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, o);
            check(hr4 == S_OK && hro == S_OK && o.VariableShadingRateTier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_2 &&
                      o.ShadingRateImageTileSize == 8 && l4 == D3D12DDI_3DPIPELINELEVEL_12_2,
                  "Profile E7a0 (Rev 1 native HW): VRS Tier 2, tile 8, FL 12_2 backwards-compatible");
            engine_ddi::free_adapter_caps(caps);
        }
    }
    {
        // E7a: Rev 2 native HW keeps full Tier 2 and FL 12_2 admission.
        Answers a = profile_c1();
        a.vrs_contract = {2u, 1, 1, 1, 1, 8, 0, 0};
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "E7a (Rev 2 native HW Tier 2)");
        if (caps) {
            HRESULT hr4 = E_FAIL;
            const D3D12DDI_3DPIPELINELEVEL l4 = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr4);
            D3D12DDI_D3D12_OPTIONS_DATA_0089 o{};
            const HRESULT hro = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, o);
            check(hr4 == S_OK && hro == S_OK && o.VariableShadingRateTier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_2 &&
                      o.ShadingRateImageTileSize == 8 && l4 == D3D12DDI_3DPIPELINELEVEL_12_2,
                  "Profile E7a (Rev 2 native HW): VRS Tier 2, tile 8, FL 12_2 preserved");
            engine_ddi::free_adapter_caps(caps);
        }
    }
    run_e("E7b (Rev 2 SW Tier 1 with OPTIONS6 Tier 1 -> Tier 1 only, FL 12_1)",
          [](Answers& a) {
              a.options6.VariableShadingRateTier = D3D12_VARIABLE_SHADING_RATE_TIER_1;
              a.options6.AdditionalShadingRatesSupported = FALSE;
              a.options6.ShadingRateImageTileSize = 0;
              a.vrs_contract = {2u, 0, 0, 0, 0, 0, 0, kVrsFlagSoftwareTier1};
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_1, 0);
    run_e("E7c (Rev 2 SW Tier 1 never admits Tier 2 or FL 12_2 even if OPTIONS6=Tier 2)",
          [](Answers& a) {
              a.vrs_contract = {2u, 0, 1, 1, 1, 8, 0, kVrsFlagSoftwareTier1};
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_1, 0);
    run_e("E7d (Rev 2 SW Tier 1 with OPTIONS6=NOT_SUPPORTED -> NOT_SUPPORTED)",
          [](Answers& a) {
              a.options6.VariableShadingRateTier = D3D12_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED;
              a.vrs_contract = {2u, 0, 0, 0, 0, 0, 0, kVrsFlagSoftwareTier1};
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED, 0);
    run_e("E7e (Rev 2 NOOP_STUB -> NOT_SUPPORTED)",
          [](Answers& a) {
              a.vrs_contract = {2u, 0, 0, 0, 0, 0, 0, kVrsFlagNoopStub};
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED, 0);
    run_e("E7f (Rev 2 NOOP_STUB overrides SOFTWARE_TIER1 and NativePipeline)",
          [](Answers& a) {
              a.vrs_contract = {2u, 1, 1, 1, 1, 8, 0, kVrsFlagSoftwareTier1 | kVrsFlagNoopStub};
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED, 0);
    run_e("E7g (Rev 2 EmulatedVrs=1 overrides SOFTWARE_TIER1)",
          [](Answers& a) {
              a.vrs_contract = {2u, 0, 0, 0, 0, 0, 1, kVrsFlagSoftwareTier1};
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED, 0);
    run_e("E7h (Rev 1 ignores offset-28 SOFTWARE_TIER1 flag -> NOT_SUPPORTED)",
          [](Answers& a) {
              a.vrs_contract = {1u, 0, 0, 0, 0, 0, 0, kVrsFlagSoftwareTier1};
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED, 0);
    run_e("E7i (Unknown Rev 3 -> NOT_SUPPORTED)",
          [](Answers& a) {
              a.vrs_contract = {3u, 1, 1, 1, 1, 8, 0, kVrsFlagSoftwareTier1};
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED, 0);
    {
        // E7j: vrs-tier-off disables Rev 2 SW Tier 1.
        Answers a = profile_c1();
        a.options6.VariableShadingRateTier = D3D12_VARIABLE_SHADING_RATE_TIER_1;
        a.options6.AdditionalShadingRatesSupported = FALSE;
        a.options6.ShadingRateImageTileSize = 0;
        a.vrs_contract = {2u, 0, 0, 0, 0, 0, 0, kVrsFlagSoftwareTier1};
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "E7j (Rev 2 SW Tier 1 + vrs-tier-off)");
        if (caps) {
            const HRESULT hrs = engine_ddi::set_vrs_reporting(caps, false);
            D3D12DDI_D3D12_OPTIONS_DATA_0089 o{};
            const HRESULT hro = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, o);
            check(hrs == S_OK && hro == S_OK &&
                      o.VariableShadingRateTier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED &&
                      !o.AdditionalShadingRatesSupported && o.ShadingRateImageTileSize == 0,
                  "Profile E7j (Rev 2 SW Tier 1 + vrs-tier-off): reports NOT_SUPPORTED");
            engine_ddi::free_adapter_caps(caps);
        }
    }
    auto make_sw_vrs_tier2 = [&]() {
        Answers a = profile_c1();
        a.max_model = D3D_SHADER_MODEL_6_9;
        a.options6.VariableShadingRateTier = D3D12_VARIABLE_SHADING_RATE_TIER_2;
        a.options6.AdditionalShadingRatesSupported = FALSE;
        a.options6.ShadingRateImageTileSize = 8;
        a.options6.PerPrimitiveShadingRateSupportedWithViewportIndexing = TRUE;
        a.options10.VariableRateShadingSumCombinerSupported = TRUE;
        a.options10.MeshShaderPerPrimitiveShadingRateSupported = FALSE;
        a.vrs_contract = {2u, 0, 0, 0, 1, 8, 0, kVrsFlagSoftwareTier2};
        return a;
    };
    {
        // E7k: Rev 2 SW Tier 2 full profile admits Tier 2, tile 8, exact companion flags, and FL 12_2.
        const Answers a = make_sw_vrs_tier2();
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "E7k (Rev 2 SW Tier 2 full profile)");
        if (caps) {
            HRESULT hr4 = E_FAIL;
            const D3D12DDI_3DPIPELINELEVEL l4 = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr4);
            D3D12DDI_D3D12_OPTIONS_DATA_0089 o{};
            const HRESULT hro = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, o);
            check(hr4 == S_OK && hro == S_OK &&
                      o.VariableShadingRateTier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_2 &&
                      o.ShadingRateImageTileSize == 8 &&
                      !o.AdditionalShadingRatesSupported &&
                      !o.MeshShaderPerPrimitiveShadingRateSupported &&
                      o.PerPrimitiveShadingRateSupportedWithViewportIndexing &&
                      o.VariableRateShadingSumCombinerSupported &&
                      l4 == D3D12DDI_3DPIPELINELEVEL_12_2,
                  "Profile E7k (Rev 2 SW Tier 2 full profile): VRS Tier 2, tile 8, companion flags exact, 1074=12_2");
            engine_ddi::free_adapter_caps(caps);
        }
    }
    auto apply_sw_vrs_tier2 = [&](Answers& a) { a = make_sw_vrs_tier2(); };
    // E7l..E7r: Individual degradations of SW Tier 2 -> Tier 1, tile=0, 1074=12_1.
    run_e("E7l (Rev 2 SW Tier 2 + SM 6.3 -> Tier 1, tile=0, FL 12_1)",
          [&](Answers& a) {
              apply_sw_vrs_tier2(a);
              a.max_model = D3D_SHADER_MODEL_6_3;
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_1, 0);
    run_e("E7m (Rev 2 SW Tier 2 + NonTrivialCombinerOps=0 -> Tier 1, tile=0, FL 12_1)",
          [&](Answers& a) {
              apply_sw_vrs_tier2(a);
              a.vrs_contract.NonTrivialCombinerOps = 0;
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_1, 0);
    run_e("E7n (Rev 2 SW Tier 2 + tile=0 -> Tier 1, tile=0, FL 12_1)",
          [&](Answers& a) {
              apply_sw_vrs_tier2(a);
              a.options6.ShadingRateImageTileSize = 0;
              a.vrs_contract.ShadingRateImageTileSize = 0;
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_1, 0);
    run_e("E7o (Rev 2 SW Tier 2 + tile=4 -> Tier 1, tile=0, FL 12_1)",
          [&](Answers& a) {
              apply_sw_vrs_tier2(a);
              a.options6.ShadingRateImageTileSize = 4;
              a.vrs_contract.ShadingRateImageTileSize = 4;
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_1, 0);
    run_e("E7p (Rev 2 SW Tier 2 + tile=64 -> Tier 1, tile=0, FL 12_1)",
          [&](Answers& a) {
              apply_sw_vrs_tier2(a);
              a.options6.ShadingRateImageTileSize = 64;
              a.vrs_contract.ShadingRateImageTileSize = 64;
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_1, 0);
    run_e("E7q (Rev 2 SW Tier 2 + tile mismatch 8 vs 16 -> Tier 1, tile=0, FL 12_1)",
          [&](Answers& a) {
              apply_sw_vrs_tier2(a);
              a.options6.ShadingRateImageTileSize = 8;
              a.vrs_contract.ShadingRateImageTileSize = 16;
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_1, 0);
    run_e("E7r (Rev 2 SW Tier 2 + OPTIONS6=TIER_1 -> Tier 1, tile=0, FL 12_1)",
          [&](Answers& a) {
              apply_sw_vrs_tier2(a);
              a.options6.VariableShadingRateTier = D3D12_VARIABLE_SHADING_RATE_TIER_1;
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_1, 0);
    // E7s..E7w: Fail-closed cases for SW Tier 2 -> NOT_SUPPORTED, tile=0, 1074=12_1.
    run_e("E7s (Rev 2 SW Tier 2 + OPTIONS6=NOT_SUPPORTED -> NOT_SUPPORTED, FL 12_1)",
          [&](Answers& a) {
              apply_sw_vrs_tier2(a);
              a.options6.VariableShadingRateTier = D3D12_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED;
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED, 0);
    run_e("E7t (Rev 2 SW Tier 2 + EmulatedVrs=1 -> NOT_SUPPORTED, FL 12_1)",
          [&](Answers& a) {
              apply_sw_vrs_tier2(a);
              a.vrs_contract.EmulatedVrs = 1;
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED, 0);
    run_e("E7u (Rev 2 SW Tier 2 + NOOP_STUB -> NOT_SUPPORTED, FL 12_1)",
          [&](Answers& a) {
              apply_sw_vrs_tier2(a);
              a.vrs_contract.ProvenanceFlags = kVrsFlagSoftwareTier2 | kVrsFlagNoopStub;
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED, 0);
    run_e("E7v (Rev 1 ignores offset-28 SOFTWARE_TIER2 flag -> NOT_SUPPORTED, FL 12_1)",
          [&](Answers& a) {
              apply_sw_vrs_tier2(a);
              a.vrs_contract.Revision = 1u;
          },
          D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED, 0);
    {
        // E7w: vrs-tier-off disables Rev 2 SW Tier 2 and lowers 1074 to 12_1.
        const Answers a = make_sw_vrs_tier2();
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "E7w (Rev 2 SW Tier 2 + vrs-tier-off)");
        if (caps) {
            const HRESULT hrs = engine_ddi::set_vrs_reporting(caps, false);
            HRESULT hr4 = E_FAIL;
            const D3D12DDI_3DPIPELINELEVEL l4 = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr4);
            D3D12DDI_D3D12_OPTIONS_DATA_0089 o{};
            const HRESULT hro = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, o);
            check(hrs == S_OK && hr4 == S_OK && hro == S_OK &&
                      o.VariableShadingRateTier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED &&
                      !o.AdditionalShadingRatesSupported && o.ShadingRateImageTileSize == 0 &&
                      !o.PerPrimitiveShadingRateSupportedWithViewportIndexing &&
                      !o.VariableRateShadingSumCombinerSupported &&
                      !o.MeshShaderPerPrimitiveShadingRateSupported &&
                      l4 == D3D12DDI_3DPIPELINELEVEL_12_1,
                  "Profile E7w (Rev 2 SW Tier 2 + vrs-tier-off): NOT_SUPPORTED, tile 0, 1074=12_1");
            engine_ddi::free_adapter_caps(caps);
        }
    }
    {
        // E7x: feature-level-12-2-off keeps VRS Tier 2 + tile 8 while lowering 1074 to 12_1.
        const Answers a = make_sw_vrs_tier2();
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "E7x (Rev 2 SW Tier 2 + feature-level-12-2-off)");
        if (caps) {
            const HRESULT hrs = engine_ddi::set_feature_level_12_2_reporting(caps, false);
            HRESULT hr4 = E_FAIL;
            const D3D12DDI_3DPIPELINELEVEL l4 = level_1074(caps, D3D12DDI_3DPIPELINELEVEL_12_2, hr4);
            D3D12DDI_D3D12_OPTIONS_DATA_0089 o{};
            const HRESULT hro = get(caps, D3D12DDICAPS_TYPE_D3D12_OPTIONS, o);
            check(hrs == S_OK && hr4 == S_OK && hro == S_OK &&
                      o.VariableShadingRateTier == D3D12DDI_VARIABLE_SHADING_RATE_TIER_2 &&
                      o.ShadingRateImageTileSize == 8 &&
                      !o.AdditionalShadingRatesSupported &&
                      !o.MeshShaderPerPrimitiveShadingRateSupported &&
                      o.PerPrimitiveShadingRateSupportedWithViewportIndexing &&
                      o.VariableRateShadingSumCombinerSupported &&
                      l4 == D3D12DDI_3DPIPELINELEVEL_12_1,
                  "Profile E7x (Rev 2 SW Tier 2 + feature-level-12-2-off): keeps VRS Tier 2, tile 8, 1074=12_1");
            engine_ddi::free_adapter_caps(caps);
        }
    }

    // ---- Profile F1 & F2: GetCaps(1070) Sampler Feedback ----
    {
        // F1: disabled -> E_NOTIMPL and caller buffer sentinel untouched
        Answers a = profile_c1();
        a.options7.SamplerFeedbackTier = D3D12_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED;
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "Profile F1 (1070 disabled)");
        if (caps) {
            D3D12DDICAPS_SAMPLER_FEEDBACK_CAPS_0073 sf;
            std::memset(&sf, 0xEE, sizeof(sf));
            const HRESULT hr = query_1070(caps, sf);
            check(hr == E_NOTIMPL && untouched(&sf, sizeof(sf)),
                  "Profile F1: GetCaps(1070) when SF disabled -> E_NOTIMPL, sentinel untouched (hr %08lx)",
                  static_cast<unsigned long>(hr));
            engine_ddi::free_adapter_caps(caps);
        }
    }
    {
        // F2: enabled -> exact math and strict input validation
        const Answers a = profile_c1();
        engine_ddi::AdapterCaps* caps = query_stub(a, info, "Profile F2 (1070 enabled)");
        if (caps) {
            D3D12DDICAPS_SAMPLER_FEEDBACK_CAPS_0073 sf{};
            sf.Desc.Type = D3D12DDI_SHADING_RATE_COMBINER_0073_MINLOD;
            sf.Desc.LODRegion = {16, 16};
            sf.TargetedResource = {1920, 1080, 1, 1};
            HRESULT hr = query_1070(caps, sf);
            check(hr == S_OK && sf.FeedbackMapSize.Width == 120 && sf.FeedbackMapSize.Height == 68,
                  "Profile F2a: MINLOD 1920x1080/{16,16} -> {120,68} (hr %08lx, got {%llu,%llu})",
                  static_cast<unsigned long>(hr), static_cast<unsigned long long>(sf.FeedbackMapSize.Width),
                  static_cast<unsigned long long>(sf.FeedbackMapSize.Height));

            sf = {};
            sf.Desc.Type = D3D12DDI_SHADING_RATE_COMBINER_0073_TILED;
            sf.Desc.LODRegion = {4, 8};
            sf.TargetedResource = {1000, 1000, 2, 4};
            hr = query_1070(caps, sf);
            check(hr == S_OK && sf.FeedbackMapSize.Width == 250 && sf.FeedbackMapSize.Height == 125,
                  "Profile F2b: TILED 1000x1000/{4,8} -> {250,125} (hr %08lx, got {%llu,%llu})",
                  static_cast<unsigned long>(hr), static_cast<unsigned long long>(sf.FeedbackMapSize.Width),
                  static_cast<unsigned long long>(sf.FeedbackMapSize.Height));

            auto bad_1070 = [&](D3D12DDICAPS_SAMPLER_FEEDBACK_CAPS_0073 req) {
                req.FeedbackMapSize = {0xDEAD, 0xBEEF};
                const HRESULT r = query_1070(caps, req);
                return r == E_INVALIDARG && req.FeedbackMapSize.Width == 0xDEAD && req.FeedbackMapSize.Height == 0xBEEF;
            };
            D3D12DDICAPS_SAMPLER_FEEDBACK_CAPS_0073 valid{};
            valid.Desc.Type = D3D12DDI_SHADING_RATE_COMBINER_0073_MINLOD;
            valid.Desc.LODRegion = {16, 16};
            valid.TargetedResource = {256, 256, 1, 1};
            bool all_refused = true;
            { auto b = valid; b.Desc.LODRegion = {6, 6}; all_refused &= bad_1070(b); }
            { auto b = valid; b.Desc.LODRegion = {2, 4}; all_refused &= bad_1070(b); }
            { auto b = valid; b.Desc.LODRegion = {512, 16}; all_refused &= bad_1070(b); }
            { auto b = valid; b.TargetedResource.Width = 0; all_refused &= bad_1070(b); }
            { auto b = valid; b.TargetedResource.Height = 0; all_refused &= bad_1070(b); }
            { auto b = valid; b.TargetedResource.DepthOrArraySize = 0; all_refused &= bad_1070(b); }
            { auto b = valid; b.TargetedResource.MipLevels = 0; all_refused &= bad_1070(b); }
            { auto b = valid; b.Desc.Type = static_cast<D3D12DDI_SAMPLER_FEEDBACK_TYPE_0073>(2); all_refused &= bad_1070(b); }
            UINT dummy_info = 0;
            all_refused &= (query_1070(caps, valid, &dummy_info) == E_INVALIDARG);
            all_refused &= (query_1070(caps, valid, nullptr, sizeof(valid) - 4) == E_INVALIDARG);
            check(all_refused,
                  "Profile F2c: 1070 rejects non-pow2/{<4,>256}/zero dims/bad Type/pInfo/DataSize with E_INVALIDARG");
            engine_ddi::free_adapter_caps(caps);
        }
    }
}

// Agility SDK 1.621 and shader model 6.10: caps 0x450/0x452/0x454/0x456, the DDI version gates (kDdiMax == 122),
// the fallback for an older engine, and per-IP profiles of two GPUs with different answers.
void test_sm610_agility621(const BC250_VKD3D_DEVICE_CREATE_INFO& info) {
    namespace sm = native12::sm610;
    static_assert(sizeof(sm::VariableGroupSharedLimitsData) == 12u, "0x450 is 12 B");
    static_assert(sizeof(sm::DebugBreakData) == 12u, "0x452 is 12 B");
    static_assert(sizeof(sm::UavOfDepthStencilData) == 8u, "0x454 is 8 B");
    static_assert(sizeof(sm::LinearAlgebraSupportData) == 4u, "0x456 is 4 B");
#if defined(D3D12DDI_BUILD_VERSION_0119)
    static_assert(native12::kDdiMax == 122u, "kDdiMax stays 122");
#endif
    constexpr auto kApiSm610 = static_cast<D3D_SHADER_MODEL>(sm::kApiShaderModel);
    constexpr auto kDdiSm69 = static_cast<D3D12DDI_SHADER_MODEL>(engine_ddi::rt12::kDdiShaderModel);
    constexpr auto kDdiSm610 = static_cast<D3D12DDI_SHADER_MODEL>(sm::kDdiShaderModelRelease);

    auto make_profile = [&](D3D_SHADER_MODEL sm_max, UINT cs_tgsm, UINT as_tgsm, UINT ms_tgsm, UINT linalg_tier) {
        Answers a = fl12_0();
        a.max_model = sm_max;
        a.options5.RaytracingTier = static_cast<D3D12_RAYTRACING_TIER>(engine_ddi::rt12::kTier);
        a.variable_groupshared = {cs_tgsm, as_tgsm, ms_tgsm};
        a.debug_break = {FALSE, FALSE, FALSE};
        a.uav_of_depth_stencil = {FALSE, FALSE};
        a.linear_algebra = {linalg_tier};
        return a;
    };

    // 1. Multi-GPU Profile A: GFX10 (gfx1013 BC-250) / GFX10.3 - SM 6.10 baseline, 64K/64K/28K TGSM, LinAlg NOT_SUPPORTED.
    {
        const Answers gfx10 = make_profile(kApiSm610, 65536u, 65536u, 28672u, sm::kLinearAlgebraTierNotSupported);
        engine_ddi::AdapterCaps* caps = query_stub(gfx10, info, "SM6.10 GFX10 (gfx1013) profile");
        if (caps) {
            check(g_model_asked == kApiSm610,
                  "query_adapter_caps requests SHADER_MODEL 0x6a (SM 6.10) from engine (got 0x%x)",
                  static_cast<unsigned>(g_model_asked));
            // Library default (tier 1.2 switch off): clamps at 6_8.
            check(list_is(model_list(caps, kDdi), D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108),
                  "SM6.10 GFX10: tier 1.2 switch off keeps 1012 at 6_8");
            check(engine_ddi::set_raytracing_tier12_reporting(caps, true) == S_OK,
                  "SM6.10 GFX10: set_raytracing_tier12_reporting(true)");
            // At DDI 0094..0119: 1012 clamps SM 6.10 down to SM 6.9 release (0x00060095).
            check(list_is(model_list(caps, D3D12DDI_BUILD_VERSION_0094), kDdiSm69),
                  "SM6.10 GFX10: at DDI 0094, 1012 lists up to SM 6.9 (0x00060095)");
#if defined(D3D12DDI_BUILD_VERSION_0119)
            check(list_is(model_list(caps, 119u), kDdiSm69),
                  "SM6.10 GFX10: at DDI 0119, 1012 lists up to SM 6.9 (0x00060095)");
            // At DDI 0120..0122: 1012 advertises SM 6.10 release (0x000600A5), never preview (0x000600A0).
            for (const uint32_t ver : {120u, 121u, 122u}) {
                const ModelList l = model_list(caps, ver);
                check(list_is(l, kDdiSm610) && l.count == 12u && l.models[11] == kDdiSm610,
                      "SM6.10 GFX10: at DDI %u, 1012 lists SM 6.10 release 0x000600A5 (count %u)", ver, l.count);
            }
            // Shader model ceiling 6_9 falls back cleanly to 6_9 (0x00060095) and clamps 0x450 to D3D12 minima.
            sm::VariableGroupSharedLimitsData tgsm_69{};
            check(engine_ddi::set_shader_model_ceiling(caps, D3D_SHADER_MODEL_6_9) == S_OK &&
                      list_is(model_list(caps, 122u), kDdiSm69) &&
                      get(caps, static_cast<D3D12DDICAPS_TYPE>(sm::kCapsVariableGroupSharedLimits), tgsm_69) == S_OK &&
                      tgsm_69.MaxGroupSharedMemoryPerGroupCS == sm::kMinGroupSharedBytesCS &&
                      tgsm_69.MaxGroupSharedMemoryPerGroupAS == sm::kMinGroupSharedBytesAS &&
                      tgsm_69.MaxGroupSharedMemoryPerGroupMS == sm::kMinGroupSharedBytesMS,
                  "SM6.10 GFX10: ceiling 6_9 falls back to SM 6.9 (0x00060095) and clamps 0x450 to 32768/32768/28672");
            check(engine_ddi::set_shader_model_ceiling(caps, kApiSm610) == S_OK &&
                      list_is(model_list(caps, 122u), kDdiSm610),
                  "SM6.10 GFX10: restoring ceiling 6_10 restores SM 6.10 (0x000600A5)");

            // Caps 0x450, 0x452, 0x454, 0x456 exact payloads and guarded boundaries.
            struct { uint32_t before; sm::VariableGroupSharedLimitsData v; uint32_t after; } tgsm{
                0xEEEEEEEEu, {0xEEEEEEEEu, 0xEEEEEEEEu, 0xEEEEEEEEu}, 0xEEEEEEEEu};
            D3D12DDIARG_GETCAPS r{static_cast<D3D12DDICAPS_TYPE>(sm::kCapsVariableGroupSharedLimits), nullptr, &tgsm.v,
                                  sizeof(tgsm.v)};
            check(engine_ddi::build_caps(caps, 122u, &r) == S_OK &&
                      tgsm.v.MaxGroupSharedMemoryPerGroupCS == 65536u &&
                      tgsm.v.MaxGroupSharedMemoryPerGroupAS == 65536u &&
                      tgsm.v.MaxGroupSharedMemoryPerGroupMS == 28672u &&
                      tgsm.before == 0xEEEEEEEEu && tgsm.after == 0xEEEEEEEEu,
                  "SM6.10 GFX10: 0x450 (1104, 12 B) reports 65536/65536/28672 with canaries intact");

            struct { uint32_t before; sm::DebugBreakData v; uint32_t after; } dbg{
                0xEEEEEEEEu, {static_cast<BOOL>(0xEEEEEEEEu), static_cast<BOOL>(0xEEEEEEEEu), static_cast<BOOL>(0xEEEEEEEEu)},
                0xEEEEEEEEu};
            r = {static_cast<D3D12DDICAPS_TYPE>(sm::kCapsDebugBreak), nullptr, &dbg.v, sizeof(dbg.v)};
            check(engine_ddi::build_caps(caps, 122u, &r) == S_OK && !dbg.v.HaltSupported &&
                      !dbg.v.LiveDebuggingSupported && !dbg.v.CpuSupported &&
                      dbg.before == 0xEEEEEEEEu && dbg.after == 0xEEEEEEEEu,
                  "SM6.10 GFX10: 0x452 (1106, 12 B) reports {0,0,0} with canaries intact");

            struct { uint32_t before; sm::UavOfDepthStencilData v; uint32_t after; } uavds{
                0xEEEEEEEEu, {static_cast<BOOL>(0xEEEEEEEEu), static_cast<BOOL>(0xEEEEEEEEu)}, 0xEEEEEEEEu};
            r = {static_cast<D3D12DDICAPS_TYPE>(sm::kCapsUavOfDepthStencil), nullptr, &uavds.v, sizeof(uavds.v)};
            check(engine_ddi::build_caps(caps, 122u, &r) == S_OK && !uavds.v.UAVOfDepthStencilSupported &&
                      !uavds.v.D32S8Interleaved && uavds.before == 0xEEEEEEEEu && uavds.after == 0xEEEEEEEEu,
                  "SM6.10 GFX10: 0x454 (1108, 8 B) reports {0,0} with canaries intact");

            struct { uint32_t before; sm::LinearAlgebraSupportData v; uint32_t after; } la{
                0xEEEEEEEEu, {0xEEEEEEEEu}, 0xEEEEEEEEu};
            r = {static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraSupport), nullptr, &la.v, sizeof(la.v)};
            check(engine_ddi::build_caps(caps, 122u, &r) == S_OK &&
                      la.v.LinearAlgebraTier == sm::kLinearAlgebraTierNotSupported &&
                      la.before == 0xEEEEEEEEu && la.after == 0xEEEEEEEEu,
                  "SM6.10 GFX10: 0x456 (1110, 4 B) reports NOT_SUPPORTED (0)");
            // Linear Algebra reporting on never raises this GPU above the engine's NOT_SUPPORTED.
            check(engine_ddi::set_linear_algebra_reporting(caps, true) == S_OK &&
                      engine_ddi::build_caps(caps, 122u, &r) == S_OK &&
                      la.v.LinearAlgebraTier == sm::kLinearAlgebraTierNotSupported,
                  "SM6.10 GFX10: 0x456 stays NOT_SUPPORTED even with linear algebra reporting enabled");

            // Non-null pInfo rejection on all four caps (buffers untouched).
            UINT dummy_info = 0;
            uint8_t raw[16];
            std::memset(raw, 0xEE, sizeof(raw));
            const struct { UINT type; UINT size; } pinfo_cases[] = {
                {sm::kCapsVariableGroupSharedLimits, 12u},
                {sm::kCapsDebugBreak, 12u},
                {sm::kCapsUavOfDepthStencil, 8u},
                {sm::kCapsLinearAlgebraSupport, 4u},
            };
            bool pinfo_all_rejected = true;
            for (const auto& pc : pinfo_cases) {
                D3D12DDIARG_GETCAPS bad{static_cast<D3D12DDICAPS_TYPE>(pc.type), &dummy_info, raw, pc.size};
                pinfo_all_rejected &= (engine_ddi::build_caps(caps, 122u, &bad) == E_INVALIDARG);
            }
            check(pinfo_all_rejected && untouched(raw, sizeof(raw)),
                  "SM6.10 caps 0x450/0x452/0x454/0x456 reject non-null pInfo with E_INVALIDARG and no writes");
#endif
            engine_ddi::free_adapter_caps(caps);
        }
    }

    // 2. Fallback when engine/GPU lacks SM 6.10 prerequisites (e.g. without VK_KHR_ray_tracing_position_fetch -> SM 6.9).
    {
        const Answers no_posfetch = make_profile(D3D_SHADER_MODEL_6_9, 65536u, 65536u, 28672u,
                                                 sm::kLinearAlgebraTierNotSupported);
        engine_ddi::AdapterCaps* caps = query_stub(no_posfetch, info, "SM6.10 fallback (no position fetch -> SM 6.9)");
        if (caps) {
            check(engine_ddi::set_raytracing_tier12_reporting(caps, true) == S_OK &&
                      list_is(model_list(caps, kDdi), kDdiSm69),
                  "SM6.10 fallback: engine at 6_9 cleanly lists SM 6.9 release (0x00060095), not 6.10");
            engine_ddi::free_adapter_caps(caps);
        }
    }

    // 3. Older ABI 1.14 engine without features 72/74/77/81: 0x450 returns D3D12 baseline minima 32768/32768/28672.
#if defined(D3D12DDI_BUILD_VERSION_0119)
    {
        Answers legacy = make_profile(D3D_SHADER_MODEL_6_9, 0u, 0u, 0u, 0u);
        legacy.sm610_features_unsupported = true;
        engine_ddi::AdapterCaps* caps = query_stub(legacy, info, "older ABI 1.14 engine without features 72/74/77/81");
        if (caps) {
            sm::VariableGroupSharedLimitsData tgsm{};
            sm::DebugBreakData dbg{TRUE, TRUE, TRUE};
            sm::UavOfDepthStencilData uavds{TRUE, TRUE};
            sm::LinearAlgebraSupportData la{0xFFu};
            check(get(caps, static_cast<D3D12DDICAPS_TYPE>(sm::kCapsVariableGroupSharedLimits), tgsm) == S_OK &&
                      tgsm.MaxGroupSharedMemoryPerGroupCS == sm::kMinGroupSharedBytesCS &&
                      tgsm.MaxGroupSharedMemoryPerGroupAS == sm::kMinGroupSharedBytesAS &&
                      tgsm.MaxGroupSharedMemoryPerGroupMS == sm::kMinGroupSharedBytesMS &&
                      get(caps, static_cast<D3D12DDICAPS_TYPE>(sm::kCapsDebugBreak), dbg) == S_OK &&
                      !dbg.HaltSupported && !dbg.LiveDebuggingSupported && !dbg.CpuSupported &&
                      get(caps, static_cast<D3D12DDICAPS_TYPE>(sm::kCapsUavOfDepthStencil), uavds) == S_OK &&
                      !uavds.UAVOfDepthStencilSupported && !uavds.D32S8Interleaved &&
                      get(caps, static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraSupport), la) == S_OK &&
                      la.LinearAlgebraTier == sm::kLinearAlgebraTierNotSupported,
                  "older engine fallback: 0x450 reports 32768/32768/28672 minima, 0x452/0x454/0x456 report zeros");
            engine_ddi::free_adapter_caps(caps);
        }
    }

    // 4. Multi-GPU Profile B: GFX11 / GFX12 / GFX13 - SM 6.10 + engine reports LinearAlgebraTier = TIER_1_0 (0x10).
    // With an ABI 1.16 engine (missing ABI 1.17 conversion entry points), 0x456 fails closed to NOT_SUPPORTED (0)
    // even if set_linear_algebra_reporting(true) is called. With ABI 1.17 entry points and valid 0x45a/0x45b caps,
    // 0x456 stays 0 by default and reports TIER_1_0 at DDI 0120+ with SM 6.10 once reporting is enabled.
    {
        Answers gfx12 = make_profile(kApiSm610, 65536u, 65536u, 28672u, sm::kLinearAlgebraTier1_0);
        gfx12.uav_of_depth_stencil = {TRUE, TRUE};
        gfx12.debug_break = {TRUE, FALSE, FALSE};
        engine_ddi::AdapterCaps* caps116 = query_stub(gfx12, info, "SM6.10 GFX11/12/13 ABI 1.16 fail-closed");
        if (caps116) {
            check(engine_ddi::set_raytracing_tier12_reporting(caps116, true) == S_OK &&
                      engine_ddi::set_linear_algebra_reporting(caps116, true) == S_OK,
                  "GFX11/12/13 ABI 1.16: switches on");
            sm::LinearAlgebraSupportData la{0xFFu};
            D3D12DDIARG_GETCAPS r{static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraSupport), nullptr, &la, sizeof(la)};
            check(engine_ddi::build_caps(caps116, 122u, &r) == S_OK &&
                      la.LinearAlgebraTier == sm::kLinearAlgebraTierNotSupported,
                  "GFX11/12/13 ABI 1.16: 0x456 fails closed to NOT_SUPPORTED without ABI 1.17 conversion entry points");
            engine_ddi::free_adapter_caps(caps116);
        }

        engine_ddi::EngineFuncs117 f117{};
        *engine_ddi::engine_funcs_ptr(&f117) = stub_funcs();
        engine_ddi::engine_funcs_ptr(&f117)->Size = static_cast<UINT32>(engine_ddi::kEngineFuncsSize117);
        engine_ddi::engine_funcs_ptr(&f117)->AbiVersion = engine_ddi::kEngineAbi117;
        struct StubLaFuncs {
            static HRESULT APIENTRY timeline(void*, VkSemaphore*, UINT64*) { return E_NOTIMPL; }
            static HRESULT APIENTRY state(void*, UINT64*) { return E_NOTIMPL; }
            static void APIENTRY dest(void*, void*) {}
            static HRESULT APIENTRY convert(void*, const void*, UINT32) { return S_OK; }
        };
        engine_ddi::engine_funcs_ptr(&f117)->GetQueueSubmissionTimeline = &StubLaFuncs::timeline;
        engine_ddi::engine_funcs_ptr(&f117)->QueryQueueSubmissionState = &StubLaFuncs::state;
        f117.GetLinearAlgebraMatrixConversionDestinationInfo = &StubLaFuncs::dest;
        f117.ConvertLinearAlgebraMatrix = &StubLaFuncs::convert;
        g_answers = &gfx12;
        engine_ddi::AdapterCaps* caps = nullptr;
        const HRESULT qhr = engine_ddi::query_adapter_caps(engine_ddi::engine_funcs_ptr(&f117), &info, &caps);
        check(qhr == S_OK && caps != nullptr, "SM6.10 GFX11/12/13 ABI 1.17 profile query");
        if (caps) {
            check(engine_ddi::set_raytracing_tier12_reporting(caps, true) == S_OK, "GFX11/12/13: tier 1.2 switch on");
            sm::LinearAlgebraSupportData la{0xFFu};
            D3D12DDIARG_GETCAPS r{static_cast<D3D12DDICAPS_TYPE>(sm::kCapsLinearAlgebraSupport), nullptr, &la, sizeof(la)};
            check(engine_ddi::build_caps(caps, 122u, &r) == S_OK &&
                      la.LinearAlgebraTier == sm::kLinearAlgebraTierNotSupported,
                  "GFX11/12/13 default: 0x456 stays NOT_SUPPORTED until reporting is enabled");
            check(engine_ddi::set_linear_algebra_reporting(caps, true) == S_OK &&
                      engine_ddi::build_caps(caps, 122u, &r) == S_OK &&
                      la.LinearAlgebraTier == sm::kLinearAlgebraTier1_0,
                  "GFX11/12/13 reporting on: 0x456 reports TIER_1_0 (0x10) at DDI 0122 with SM 6.10");
            // Below DDI 0120, SM 6.10 is not listed so 0x456 clamps to NOT_SUPPORTED.
            check(engine_ddi::build_caps(caps, 119u, &r) == S_OK &&
                      la.LinearAlgebraTier == sm::kLinearAlgebraTierNotSupported,
                  "GFX11/12/13 reporting on: 0x456 clamps to NOT_SUPPORTED at DDI 0119 (below SM 6.10 min DDI 0120)");
            // With ceiling lowered to SM 6.9, 0x456 clamps to NOT_SUPPORTED even at DDI 0122.
            check(engine_ddi::set_shader_model_ceiling(caps, D3D_SHADER_MODEL_6_9) == S_OK &&
                      engine_ddi::build_caps(caps, 122u, &r) == S_OK &&
                      la.LinearAlgebraTier == sm::kLinearAlgebraTierNotSupported,
                  "GFX11/12/13 reporting on: 0x456 clamps to NOT_SUPPORTED when SM ceiling is 6.9");
            // Engine-supplied DebugBreak and UavOfDepthStencil propagate cleanly when reported.
            sm::DebugBreakData dbg{};
            sm::UavOfDepthStencilData uavds{};
            check(get(caps, static_cast<D3D12DDICAPS_TYPE>(sm::kCapsDebugBreak), dbg) == S_OK &&
                      dbg.HaltSupported == TRUE && !dbg.LiveDebuggingSupported && !dbg.CpuSupported &&
                      get(caps, static_cast<D3D12DDICAPS_TYPE>(sm::kCapsUavOfDepthStencil), uavds) == S_OK &&
                      uavds.UAVOfDepthStencilSupported == TRUE && uavds.D32S8Interleaved == TRUE,
                  "GFX11/12/13: 0x452 and 0x454 forward engine-supplied capability flags cleanly");
            engine_ddi::free_adapter_caps(caps);
        }
        check(engine_ddi::set_linear_algebra_reporting(nullptr, true) == E_INVALIDARG,
              "set_linear_algebra_reporting(nullptr) returns E_INVALIDARG");
    }
#endif
}

int wmain(int argc, wchar_t** argv) {
    // engine-ddi's log sink is stderr here (log_line, AMDGPU_WDDM_LOG=stderr). The refusals this test provokes log
    // there by design; they are expected output, not failures, so they go to stdout in order with the ok/FAIL lines.
    // The verdict is the exit code and the PASSED/FAILED line.
    setvbuf(stdout, nullptr, _IONBF, 0);
    _dup2(_fileno(stdout), _fileno(stderr));
    SetEnvironmentVariableA("AMDGPU_WDDM_LOG", "stderr");
    const wchar_t* engine = nullptr;
    const wchar_t* adapter = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (!std::wcscmp(argv[i], L"--engine") && i + 1 < argc) {
            engine = argv[++i];
        } else if (!std::wcscmp(argv[i], L"--adapter") && i + 1 < argc) {
            adapter = argv[++i];
        } else {
            std::printf("usage: caps-test [--engine <amdgpu_wddm_vkd3d.dll> [--adapter <substring>]]\n");
            return 2;
        }
    }
    if (engine) {
        test_engine(engine, adapter);
    } else {
        BC250_VKD3D_DEVICE_CREATE_INFO info{};
        info.Size = sizeof(info);
        info.AbiVersion = kAbi12;
        info.InstanceMode = BC250_VKD3D_INSTANCE_MODE_PRIVATE;
        test_stub(info);
        test_no_engine_caps(info);
        test_policy_stub(info);
        test_raytracing_tier_reporting(info);
        test_mesh_shader_tier(info);
        test_depth_bounds(info);
        test_programmable_sample_positions(info);
        test_driver_managed_shader_cache(info);
        test_view_instancing(info);
        test_render_pass(info);
        test_write_buffer_immediate(info);
        test_enhanced_barriers(info);
        test_shader_model(info);
        test_features_need_their_model(info);
        test_raytracing_tier12(info);
        test_sm610_agility621(info);
        test_surface_layouts(info);
        test_dx12_ultimate_profiles(info);
#if defined(D3D12DDI_BUILD_VERSION_0119)
        test_ladder_caps(info);
        test_partial_caps(info);
#endif
    }
    std::printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
