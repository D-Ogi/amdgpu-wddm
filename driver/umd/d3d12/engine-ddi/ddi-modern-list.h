/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include <windows.h>
#include <d3d12umddi.h>

#if defined(D3D12DDI_BUILD_VERSION_0119)
#include "../ddi-ladder.h"
#include <atomic>
#include <type_traits>

namespace native12 {

// Optional engine entries. A missing entry is a recording error, never a no-op.
// These signatures are the driver's handles, including when the runtime uses 0114.
struct ModernListEntries {
    PFND3D12DDI_OM_SETFRONTANDBACKSTENCILREF_0095 pfnOmSetFrontAndBackStencilRef{};
    PFND3D12DDI_SET_DEPTH_BIAS_STATE_0099 pfnRSSetDepthBias{};
    PFND3D12DDI_SET_INDEX_BUFFER_STRIP_CUT_VALUE_0099 pfnIASetIndexBufferStripCutValue{};
    PFND3D12DDI_SET_PROGRAM_0108 pfnSetProgram{};
    PFND3D12DDI_DISPATCH_GRAPH_0108 pfnDispatchGraph{};
    bool operator==(const ModernListEntries&) const noexcept = default;
};
using ModernListError = void(APIENTRY*)(D3D12DDI_HCOMMANDLIST, HRESULT);

namespace modern_list_detail {
// Generated DdiMembers specializations (ddi-ladder.h) are the single source of
// member lists; independent counts and byte sizes guard against header drift.
static_assert(DdiMembers<D3D12DDI_COMMAND_LIST_FUNCS_3D_0094>::count == 70);
static_assert(DdiMembers<D3D12DDI_COMMAND_LIST_FUNCS_3D_0095>::count == 71);
static_assert(DdiMembers<D3D12DDI_COMMAND_LIST_FUNCS_3D_0099>::count == 73);
static_assert(DdiMembers<D3D12DDI_COMMAND_LIST_FUNCS_3D_0108>::count == 75);
static_assert(DdiMembers<D3D12DDI_COMMAND_LIST_FUNCS_3D_0114>::count == 75);
static_assert(sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0094) == 70 * sizeof(void*));
static_assert(sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0095) == 71 * sizeof(void*));
static_assert(sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0099) == 73 * sizeof(void*));
static_assert(sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108) == 75 * sizeof(void*));
static_assert(sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0114) == 75 * sizeof(void*));

template<class T> inline T driver_argument(T value) noexcept { return value; }
// The WDK helpers dereference the API object's bypass header. Nullable API
// handles must stay null, especially SetPipelineState and SetRootSignature.
inline D3D12DDI_HCOMMANDLIST driver_argument(D3D12DDI_API_HCOMMANDLIST value) noexcept {
    return value.pDrvPrivate ? GetDriverCommandListHandle(value) : D3D12DDI_HCOMMANDLIST{};
}
inline D3D12DDI_HPIPELINESTATE driver_argument(D3D12DDI_API_HPIPELINESTATE value) noexcept {
    return value.pDrvPrivate ? GetDriverPipelineStateHandle(value) : D3D12DDI_HPIPELINESTATE{};
}
inline D3D12DDI_HROOTSIGNATURE driver_argument(D3D12DDI_API_HROOTSIGNATURE value) noexcept {
    return value.pDrvPrivate ? GetDriverRootSignatureHandle(value) : D3D12DDI_HROOTSIGNATURE{};
}
inline D3D12DDI_HSTATEOBJECT_0054 driver_argument(D3D12DDI_API_HSTATEOBJECT value) noexcept {
    return value.pDrvPrivate ? GetDriverStateObjectHandle(value) : D3D12DDI_HSTATEOBJECT_0054{};
}

template<class Table, unsigned Number> struct Store {
    using Base = D3D12DDI_COMMAND_LIST_FUNCS_3D_0108;
    inline static Base source{};
    inline static ModernListEntries entries{};
    inline static ModernListError error{};
    inline static std::atomic<bool> ready{};
    inline static SRWLOCK lock = SRWLOCK_INIT;

    struct Lock {
        Lock() noexcept { AcquireSRWLockExclusive(&lock); }
        ~Lock() { ReleaseSRWLockExclusive(&lock); }
        Lock(const Lock&) = delete;
        Lock& operator=(const Lock&) = delete;
    };

    static void refuse(D3D12DDI_HCOMMANDLIST list, HRESULT reason = E_NOTIMPL) noexcept {
        if (ready.load(std::memory_order_acquire)) error(list, reason);
    }
    static void APIENTRY stencil(D3D12DDI_HCOMMANDLIST list, UINT, UINT) { refuse(list); }
    static void APIENTRY depth_bias(D3D12DDI_HCOMMANDLIST list, FLOAT, FLOAT, FLOAT) { refuse(list); }
    static void APIENTRY strip_cut(D3D12DDI_HCOMMANDLIST list, D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE) {
        refuse(list);
    }
    static void APIENTRY program(D3D12DDI_HCOMMANDLIST list, const D3D12DDI_SET_PROGRAM_DESC_0108*) {
        refuse(list);
    }
    static void APIENTRY graph(D3D12DDI_HCOMMANDLIST list, const D3D12DDI_DISPATCH_GRAPH_DESC_0108*) {
        refuse(list);
    }

    // 0114 changes 39 function signatures. Signature deduction keeps all
    // arguments typed; only the four API handle types undergo conversion.
    template<class Fn, auto Member> struct ApiThunk;
    template<class... Args, auto Member>
    struct ApiThunk<void(APIENTRY*)(D3D12DDI_API_HCOMMANDLIST, Args...), Member> {
        static void APIENTRY call(D3D12DDI_API_HCOMMANDLIST list, Args... args) {
            if (!ready.load(std::memory_order_acquire)) return;
            const auto driver_list = driver_argument(list);
            if (!driver_list.pDrvPrivate) {
                refuse(driver_list, E_INVALIDARG);
                return;
            }
            const auto fn = source.*Member;
            if (!fn) {
                refuse(driver_list);
                return;
            }
            fn(driver_list, driver_argument(args)...);
        }
    };
    template<class Fn, auto Member> static Fn bind(const Base& base) noexcept {
        if constexpr (std::is_same_v<Fn, std::remove_cv_t<std::remove_reference_t<decltype(base.*Member)>>>) {
            return base.*Member;
        } else {
            return &ApiThunk<Fn, Member>::call;
        }
    }

    static bool upgrade(const D3D12DDI_COMMAND_LIST_FUNCS_3D_0094& input, Table* output,
                        ModernListError report, const ModernListEntries& extra) noexcept {
        static_assert(std::is_same_v<Table, D3D12DDI_COMMAND_LIST_FUNCS_3D_0095> ||
                      std::is_same_v<Table, D3D12DDI_COMMAND_LIST_FUNCS_3D_0099> ||
                      std::is_same_v<Table, D3D12DDI_COMMAND_LIST_FUNCS_3D_0108> ||
                      std::is_same_v<Table, D3D12DDI_COMMAND_LIST_FUNCS_3D_0114>,
                      "Unsupported command-list layout");
        if (!output || !report) return false;
        Lock guard;
        if (ready.load(std::memory_order_acquire)) {
            bool same = true;
            DdiMembers<D3D12DDI_COMMAND_LIST_FUNCS_3D_0094>::each([&](auto in_m, auto tag) {
                constexpr auto src_m = decltype(tag)::template member<Base>();
                if (source.*src_m != input.*(decltype(in_m)::value)) same = false;
            });
            if (!same || !(entries == extra) || error != report) return false;
        } else {
            DdiMembers<D3D12DDI_COMMAND_LIST_FUNCS_3D_0094>::each([&](auto in_m, auto tag) {
                constexpr auto src_m = decltype(tag)::template member<Base>();
                source.*src_m = input.*(decltype(in_m)::value);
            });
            source.pfnOmSetFrontAndBackStencilRef = extra.pfnOmSetFrontAndBackStencilRef ?
                extra.pfnOmSetFrontAndBackStencilRef : &stencil;
            source.pfnRSSetDepthBias = extra.pfnRSSetDepthBias ? extra.pfnRSSetDepthBias : &depth_bias;
            source.pfnIASetIndexBufferStripCutValue = extra.pfnIASetIndexBufferStripCutValue ?
                extra.pfnIASetIndexBufferStripCutValue : &strip_cut;
            source.pfnSetProgram = extra.pfnSetProgram ? extra.pfnSetProgram : &program;
            source.pfnDispatchGraph = extra.pfnDispatchGraph ? extra.pfnDispatchGraph : &graph;
            entries = extra;
            error = report;
            ready.store(true, std::memory_order_release);
        }
        Table result{};
        DdiMembers<Table>::each([&](auto out_m, auto tag) {
            constexpr auto dst_m = decltype(out_m)::value;
            constexpr auto src_m = decltype(tag)::template member<Base>();
            using Fn = std::remove_cv_t<std::remove_reference_t<decltype(result.*dst_m)>>;
            result.*dst_m = bind<Fn, src_m>(source);
        });
        *output = result;
        return true;
    }
};
} // namespace modern_list_detail

// A source and its callback are immutable after first publication, separately
// for each layout and table number. A mismatch fails without changing output.
template<class Table>
bool upgrade_list(const D3D12DDI_COMMAND_LIST_FUNCS_3D_0094& source, Table* output, UINT number,
                  ModernListError error, const ModernListEntries& entries = {}) noexcept {
    if (number == 0) return modern_list_detail::Store<Table, 0>::upgrade(source, output, error, entries);
    if (number == 1) return modern_list_detail::Store<Table, 1>::upgrade(source, output, error, entries);
    return false;
}
} // namespace native12
#endif // D3D12DDI_BUILD_VERSION_0119
