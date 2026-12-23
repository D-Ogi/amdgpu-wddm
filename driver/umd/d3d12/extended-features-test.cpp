// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of the extended-feature registry (extended-features.h), through the DDI tables that FillDDITable
// publishes (fill_native_extended_table) and through fill_extended_feature_table.
// 1. The driver's own table, which is empty: the answers that the shell gave before the registry.
// 2. The rules of a table (extended_features_valid).
// 3. A synthetic table of two features, for an adapter whose feature_registry names it: the capability gate, the DDI
//    build floor, the 0096 upper bound, version negotiation, enablement, and the callback and DDI tables of an
//    enabled feature only.
#include "extended-features.h"
#include "device-state.h"
#include "sm610-agility621.h"
#include <cassert>
#include <cstdio>
#include <cstring>

namespace {
using native12::Adapter;
using native12::Device;
using native12::ExtendedFeatureEntry;

constexpr UINT ddi(UINT build) { return build << 16; } // the form of Device::ddi_version and Adapter::ddi_version
constexpr auto kLinearAlgebra = static_cast<D3D12DDI_FEATURE_0020>(native12::sm610::kLinearAlgebraFeatureId);
constexpr auto kLinearAlgebraTable = static_cast<D3D12DDI_TABLE_TYPE>(native12::sm610::kLinearAlgebraTableType);
constexpr auto kCache = D3D12DDI_FEATURE_0021_SHADERCACHING;
constexpr auto kCacheCallbacks = D3D12DDI_TABLE_TYPE_0021_SHADERCACHE_CALLBACKS;
constexpr auto kUnknownFeature = static_cast<D3D12DDI_FEATURE_0020>(0x7fffffff);
constexpr auto kUnknownTable = static_cast<D3D12DDI_TABLE_TYPE>(0x7fffffff);
constexpr auto kVideo = D3D12DDI_FEATURE_0020_VIDEO; // a marker value that no call may write

struct Gate {
    bool offered{};
    HRESULT failure{S_OK};
};
Gate g_linalg, g_cache;
HRESULT answer(const Gate& gate, bool* offered) noexcept {
    if (FAILED(gate.failure)) return gate.failure;
    *offered = gate.offered;
    return S_OK;
}
HRESULT linalg_gate(Adapter&, bool* offered) noexcept { return answer(g_linalg, offered); }
HRESULT cache_gate(Adapter&, bool* offered) noexcept { return answer(g_cache, offered); }

// A synthetic DDI table of 8 bytes, and the last fill call.
struct LinalgTable {
    UINT32 magic;
    UINT32 version;
};
struct FillCall {
    unsigned calls{};
    const Adapter* adapter{};
    UINT32 version{};
    UINT number{};
    void* runtime{};
} g_fill;
HRESULT fill_linalg(Adapter& adapter, UINT32 version, void* output, SIZE_T size, UINT number,
    D3D12DDI_HRTTABLE runtime) noexcept {
    ++g_fill.calls;
    g_fill = {g_fill.calls, &adapter, version, number, runtime.handle};
    if (size != sizeof(LinalgTable)) return E_INVALIDARG;
    *static_cast<LinalgTable*>(output) = {0x4c41u, version};
    return S_OK;
}
struct CallbacksCall {
    unsigned calls{};
    const Device* device{};
    UINT32 version{};
    const void* table{};
    SIZE_T size{};
} g_callbacks;
HRESULT set_cache_callbacks(Device& device, UINT32 version, const void* table, SIZE_T size) noexcept {
    g_callbacks = {g_callbacks.calls + 1, &device, version, table, size};
    return S_OK;
}

// Version 4 is not listed: the negotiation must refuse it.
constexpr UINT32 kLinalgVersions[] = {3u, 5u};
constexpr UINT32 kCacheVersions[] = {1u};
constexpr native12::ExtendedFeatureTable kLinalgTables[] = {{kLinearAlgebraTable, fill_linalg}};
constexpr native12::ExtendedFeatureCallbacks kCacheCallbackTables[] = {{kCacheCallbacks, set_cache_callbacks}};
constexpr ExtendedFeatureEntry kSynthetic[] = {
    {kCache, 0u, kCacheVersions, cache_gate, {}, kCacheCallbackTables},
    {kLinearAlgebra, 115u, kLinalgVersions, linalg_gate, kLinalgTables, {}},
};
static_assert(native12::extended_features_valid(kSynthetic));

struct Tables {
    D3D12DDI_EXTENDED_FEATURES_FUNCS_0021 ext{};
#if defined(D3D12DDI_BUILD_VERSION_0119)
    D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 ext96{};
#endif
    Tables() {
        assert(native12::fill_native_extended_table(&ext) == S_OK);
#if defined(D3D12DDI_BUILD_VERSION_0119)
        assert(native12::fill_native_extended_table(&ext96) == S_OK);
#endif
    }
};

void test_driver_table(const Tables& t) {
    Adapter adapter{};
    adapter.ddi_version.store(ddi(122));
    Device device{};
    device.adapter = &adapter;
    device.ddi_version = ddi(122);
    D3D12DDI_HDEVICE h{&device};
    UINT32 count = 2;
    D3D12DDI_FEATURE_0020 features[2] = {kVideo, kVideo};
    assert(t.ext.pfnGetSupportedExtendedFeatures(h, &count, features) == S_OK && count == 0);
    assert(features[0] == kVideo && features[1] == kVideo);
#if defined(D3D12DDI_BUILD_VERSION_0119)
    for (auto highest : {static_cast<D3D12DDI_FEATURE_0020>(0), kLinearAlgebra, kUnknownFeature}) {
        count = 2;
        assert(t.ext96.pfnGetSupportedExtendedFeatures(h, highest, &count, features) == S_OK && count == 0);
        assert(features[0] == kVideo && features[1] == kVideo);
    }
#endif
    UINT32 versions[2] = {7u, 7u};
    count = 2;
    assert(t.ext.pfnGetSupportedExtendedFeatureVersions(h, kLinearAlgebra, &count, versions) == E_NOTIMPL &&
        count == 0 && versions[0] == 7u);
    assert(t.ext.pfnEnableExtendedFeature(h, kLinearAlgebra, 5u) == E_NOTIMPL);
    assert(t.ext.pfnEnableExtendedFeature(h, kCache, 1u) == E_NOTIMPL);
    assert(!adapter.feature_versions.version_of(kLinearAlgebra) && !device.feature_versions.version_of(kCache));
    UINT64 callbacks = 0;
    assert(t.ext.pfnSetExtendedFeatureCallbacks(h, kCacheCallbacks, &callbacks, sizeof(callbacks)) == E_NOTIMPL);
    LinalgTable table{1u, 1u};
    for (auto type : {kLinearAlgebraTable, kUnknownTable})
        assert(native12::fill_extended_feature_table(adapter, type, &table, sizeof(table), 0, {}) == E_NOTIMPL);
    assert(native12::fill_extended_feature_table(adapter, kLinearAlgebraTable, nullptr, sizeof(table), 0, {}) ==
        E_INVALIDARG);
    assert(table.magic == 1u && table.version == 1u);
    std::puts("PASSED: extended features of the driver's own table: none at every bound, refusals unchanged");
}

void test_rules() {
    using native12::extended_features_valid;
    using native12::ExtendedFeatureCallbacks;
    using native12::ExtendedFeatureTable;
    static constexpr UINT32 one[] = {1u};
    static constexpr UINT32 zero[] = {1u, 0u};
    static constexpr UINT32 twice[] = {2u, 2u};
    static constexpr ExtendedFeatureTable no_fill[] = {{kLinearAlgebraTable, nullptr}};
    static constexpr ExtendedFeatureCallbacks no_set[] = {{kCacheCallbacks, nullptr}};
    static constexpr ExtendedFeatureTable same_table[] = {{kLinearAlgebraTable, fill_linalg},
                                                          {kLinearAlgebraTable, fill_linalg}};
    const ExtendedFeatureEntry good{kCache, 0u, one, cache_gate, {}, {}};
    assert(extended_features_valid({}));
    assert(extended_features_valid(kSynthetic));
    {
        const ExtendedFeatureEntry entries[] = {{kCache, 0u, one, nullptr, {}, {}}};
        assert(!extended_features_valid(entries)); // no gate
    }
    for (std::span<const UINT32> versions : {std::span<const UINT32>{}, std::span<const UINT32>{zero},
                                             std::span<const UINT32>{twice}}) {
        const ExtendedFeatureEntry entries[] = {{kCache, 0u, versions, cache_gate, {}, {}}};
        assert(!extended_features_valid(entries)); // no version, version 0, a version two times
    }
    {
        const ExtendedFeatureEntry entries[] = {good, good};
        assert(!extended_features_valid(entries)); // a feature two times
    }
    {
        const ExtendedFeatureEntry entries[] = {{kCache, 0u, one, cache_gate, no_fill, {}}};
        assert(!extended_features_valid(entries));
        const ExtendedFeatureEntry callbacks[] = {{kCache, 0u, one, cache_gate, {}, no_set}};
        assert(!extended_features_valid(callbacks));
        const ExtendedFeatureEntry same[] = {{kCache, 0u, one, cache_gate, same_table, {}}};
        assert(!extended_features_valid(same)); // a table type two times in one entry
    }
    {
        const ExtendedFeatureEntry entries[] = {{kCache, 0u, one, cache_gate, kLinalgTables, kCacheCallbackTables},
                                                {kLinearAlgebra, 115u, one, linalg_gate, kLinalgTables, {}}};
        assert(!extended_features_valid(entries)); // a table type in two entries
        const ExtendedFeatureEntry callbacks[] = {{kCache, 0u, one, cache_gate, {}, kCacheCallbackTables},
                                                  {kLinearAlgebra, 115u, one, linalg_gate, {}, kCacheCallbackTables}};
        assert(!extended_features_valid(callbacks)); // a callback table type in two entries
    }
    {   // A value after D3D12DDI_FEATURE_0076_PIN_RESOURCES needs DDI 0096 or later.
        const ExtendedFeatureEntry early[] = {{kLinearAlgebra, 95u, one, linalg_gate, {}, {}}};
        const ExtendedFeatureEntry from96[] = {{kLinearAlgebra, 96u, one, linalg_gate, {}, {}}};
        const ExtendedFeatureEntry pin[] = {{D3D12DDI_FEATURE_0076_PIN_RESOURCES, 0u, one, cache_gate, {}, {}}};
        assert(!extended_features_valid(early) && extended_features_valid(from96) && extended_features_valid(pin));
    }
    {   // A table type that fill_native_tables answers itself. Two answers for one type would leave the runtime with
        // whichever the call order gave it, so the registry must not hold such an entry. The control is the same entry
        // with a type the shell does not fill.
        for (const D3D12DDI_TABLE_TYPE type : native12::kNativeFilledTableTypes) {
            const ExtendedFeatureTable tables[] = {{type, fill_linalg}};
            const ExtendedFeatureEntry entries[] = {{kCache, 0u, one, cache_gate, tables, {}}};
            assert(!extended_features_valid(entries));
        }
        const ExtendedFeatureTable own[] = {{kLinearAlgebraTable, fill_linalg}};
        const ExtendedFeatureEntry control[] = {{kCache, 0u, one, cache_gate, own, {}}};
        assert(extended_features_valid(control));
    }
    std::puts("PASSED: extended feature table rules: gate, versions, unique features and table types, DDI 0096 floor, "
              "no table type of the shell's own fill");
}

void test_synthetic(const Tables& t) {
    const native12::ExtendedFeatureRegistry registry{kSynthetic};
    g_linalg = {};
    g_cache = {true, S_OK};
    g_fill = {};
    g_callbacks = {};
    Adapter adapter{};
    adapter.feature_registry = &registry;
    adapter.ddi_version.store(ddi(122));
    auto first = new Device{};
    first->adapter = &adapter;
    first->ddi_version = ddi(122);
    D3D12DDI_HDEVICE h{first};
    int marker = 0;
    const D3D12DDI_HRTTABLE runtime{&marker};
    LinalgTable table{};
    UINT32 count = 0;
    D3D12DDI_FEATURE_0020 features[3] = {kVideo, kVideo, kVideo};
    UINT32 versions[3] = {7u, 7u, 7u};
    const auto reset = [&] { for (auto& f : features) f = kVideo; for (auto& v : versions) v = 7u; };

    // The gate of feature 15 is closed: only the shader cache feature is offered, and feature 15 refuses each call.
    count = 3;
    assert(t.ext.pfnGetSupportedExtendedFeatures(h, &count, features) == S_OK && count == 1 && features[0] == kCache &&
        features[1] == kVideo);
    reset();
    count = 3;
    assert(t.ext.pfnGetSupportedExtendedFeatureVersions(h, kLinearAlgebra, &count, versions) == E_NOTIMPL &&
        count == 0 && versions[0] == 7u);
    assert(t.ext.pfnEnableExtendedFeature(h, kLinearAlgebra, 5u) == E_NOTIMPL);
    assert(!adapter.feature_versions.version_of(kLinearAlgebra) && !first->feature_versions.version_of(kLinearAlgebra));

    // A gate that cannot read the capabilities: its failure, and no output.
    g_linalg.failure = E_OUTOFMEMORY;
    count = 3;
    assert(t.ext.pfnGetSupportedExtendedFeatures(h, &count, features) == E_OUTOFMEMORY && count == 3 &&
        features[0] == kVideo);
    assert(t.ext.pfnGetSupportedExtendedFeatureVersions(h, kLinearAlgebra, &count, versions) == E_OUTOFMEMORY &&
        count == 3 && versions[0] == 7u);
    assert(t.ext.pfnEnableExtendedFeature(h, kLinearAlgebra, 5u) == E_OUTOFMEMORY);
    assert(native12::fill_extended_feature_table(adapter, kLinearAlgebraTable, &table, sizeof(table), 0, runtime) ==
        E_OUTOFMEMORY && !g_fill.calls);

    // The gate is open: both features, in table order. A buffer that is too small gets E_INVALIDARG and no output.
    g_linalg = {true, S_OK};
    count = 0;
    assert(t.ext.pfnGetSupportedExtendedFeatures(h, &count, nullptr) == S_OK && count == 2);
    count = 1;
    assert(t.ext.pfnGetSupportedExtendedFeatures(h, &count, features) == E_INVALIDARG && count == 1 &&
        features[0] == kVideo);
    count = 3;
    assert(t.ext.pfnGetSupportedExtendedFeatures(h, &count, features) == S_OK && count == 2 && features[0] == kCache &&
        features[1] == kLinearAlgebra && features[2] == kVideo);
#if defined(D3D12DDI_BUILD_VERSION_0119)
    // The 0096 form gives no feature with a value above HighestAllowedFeatureNumber.
    const struct {
        D3D12DDI_FEATURE_0020 highest;
        UINT32 expected;
    } bounds[] = {{static_cast<D3D12DDI_FEATURE_0020>(0), 0u}, {kCache, 1u},
                  {D3D12DDI_FEATURE_0076_PIN_RESOURCES, 1u}, {kLinearAlgebra, 2u}, {kUnknownFeature, 2u}};
    for (const auto& bound : bounds) {
        reset();
        count = 3;
        assert(t.ext96.pfnGetSupportedExtendedFeatures(h, bound.highest, &count, features) == S_OK &&
            count == bound.expected && features[bound.expected] == kVideo);
        if (bound.expected) assert(features[0] == kCache);
        if (bound.expected == 2) assert(features[1] == kLinearAlgebra);
    }
#endif
    // A device of DDI build 114 does not see feature 15, which starts at 115.
    first->ddi_version = ddi(114);
    reset();
    count = 3;
    assert(t.ext.pfnGetSupportedExtendedFeatures(h, &count, features) == S_OK && count == 1 && features[0] == kCache);
    assert(t.ext.pfnGetSupportedExtendedFeatureVersions(h, kLinearAlgebra, &count, versions) == E_NOTIMPL &&
        count == 0);
    assert(t.ext.pfnEnableExtendedFeature(h, kLinearAlgebra, 5u) == E_NOTIMPL);
    first->ddi_version = ddi(122);

    // Version negotiation: the listed versions, in their order.
    reset();
    count = 0;
    assert(t.ext.pfnGetSupportedExtendedFeatureVersions(h, kLinearAlgebra, &count, nullptr) == S_OK && count == 2);
    count = 1;
    assert(t.ext.pfnGetSupportedExtendedFeatureVersions(h, kLinearAlgebra, &count, versions) == E_INVALIDARG &&
        count == 1 && versions[0] == 7u);
    count = 3;
    assert(t.ext.pfnGetSupportedExtendedFeatureVersions(h, kLinearAlgebra, &count, versions) == S_OK && count == 2 &&
        versions[0] == 3u && versions[1] == 5u && versions[2] == 7u);
    for (UINT32 bad : {0u, 4u, 6u})
        assert(t.ext.pfnEnableExtendedFeature(h, kLinearAlgebra, bad) == E_INVALIDARG);
    assert(!adapter.feature_versions.version_of(kLinearAlgebra) && !first->feature_versions.version_of(kLinearAlgebra));

    // Before the enable, the DDI table and the callback table of a feature are refused, and no function is called.
    assert(native12::fill_extended_feature_table(adapter, kLinearAlgebraTable, &table, sizeof(table), 0, runtime) ==
        E_NOTIMPL && !g_fill.calls && !table.magic);
    UINT64 cache_table = 0x1122334455667788ull;
    assert(t.ext.pfnSetExtendedFeatureCallbacks(h, kCacheCallbacks, &cache_table, sizeof(cache_table)) == E_NOTIMPL &&
        !g_callbacks.calls);

    // The enable records the version on the adapter and on the device. The same version again is accepted. Another
    // listed version is not, and the record stays.
    assert(t.ext.pfnEnableExtendedFeature(h, kLinearAlgebra, 5u) == S_OK);
    assert(adapter.feature_versions.version_of(kLinearAlgebra) == 5u &&
        first->feature_versions.version_of(kLinearAlgebra) == 5u);
    assert(t.ext.pfnEnableExtendedFeature(h, kLinearAlgebra, 5u) == S_OK);
    assert(t.ext.pfnEnableExtendedFeature(h, kLinearAlgebra, 3u) == DXGI_ERROR_UNSUPPORTED);
    assert(first->feature_versions.version_of(kLinearAlgebra) == 5u);

    // FillDDITable of table 29 now reaches the fill function, at version 5, with the runtime's arguments.
    assert(native12::fill_extended_feature_table(adapter, kLinearAlgebraTable, &table, sizeof(table) - 1, 0,
        runtime) == E_INVALIDARG && g_fill.calls == 1 && !table.magic);
    assert(native12::fill_extended_feature_table(adapter, kLinearAlgebraTable, &table, sizeof(table), 2, runtime) ==
        S_OK && g_fill.calls == 2);
    assert(g_fill.adapter == &adapter && g_fill.version == 5u && g_fill.number == 2 && g_fill.runtime == &marker);
    assert(table.magic == 0x4c41u && table.version == 5u);
    assert(native12::fill_extended_feature_table(adapter, kUnknownTable, &table, sizeof(table), 0, runtime) ==
        E_NOTIMPL);
    // The gate is asked again: a closed gate refuses the table of an enabled feature.
    g_linalg.offered = false;
    assert(native12::fill_extended_feature_table(adapter, kLinearAlgebraTable, &table, sizeof(table), 0, runtime) ==
        E_NOTIMPL && g_fill.calls == 2);
    g_linalg.offered = true;

    // Callbacks: a null table with a size is refused. An enabled feature gets the table at its version.
    assert(t.ext.pfnSetExtendedFeatureCallbacks(h, kCacheCallbacks, nullptr, sizeof(cache_table)) == E_INVALIDARG);
    assert(t.ext.pfnEnableExtendedFeature(h, kCache, 1u) == S_OK);
    assert(t.ext.pfnSetExtendedFeatureCallbacks(h, kUnknownTable, &cache_table, sizeof(cache_table)) == E_NOTIMPL);
    assert(t.ext.pfnSetExtendedFeatureCallbacks(h, kCacheCallbacks, &cache_table, sizeof(cache_table)) == S_OK);
    assert(g_callbacks.calls == 1 && g_callbacks.device == first && g_callbacks.version == 1u &&
        g_callbacks.table == &cache_table && g_callbacks.size == sizeof(cache_table));

    // A lost device refuses each call and writes nothing.
    first->lost.store(true);
    reset();
    count = 3;
    assert(t.ext.pfnGetSupportedExtendedFeatures(h, &count, features) == D3DDDIERR_DEVICEREMOVED && count == 3 &&
        features[0] == kVideo);
    assert(t.ext.pfnGetSupportedExtendedFeatureVersions(h, kLinearAlgebra, &count, versions) ==
        D3DDDIERR_DEVICEREMOVED && count == 3 && versions[0] == 7u);
    assert(t.ext.pfnEnableExtendedFeature(h, kLinearAlgebra, 5u) == D3DDDIERR_DEVICEREMOVED);
    assert(t.ext.pfnSetExtendedFeatureCallbacks(h, kCacheCallbacks, &cache_table, sizeof(cache_table)) ==
        D3DDDIERR_DEVICEREMOVED && g_callbacks.calls == 1);

    // The adapter keeps version 5 after the device that enabled it is destroyed: a second device gets version 5 and
    // DXGI_ERROR_UNSUPPORTED for version 3. Its callback tables wait for its own enable.
    delete first;
    Device second{};
    second.adapter = &adapter;
    second.ddi_version = ddi(122);
    D3D12DDI_HDEVICE h2{&second};
    assert(t.ext.pfnEnableExtendedFeature(h2, kLinearAlgebra, 3u) == DXGI_ERROR_UNSUPPORTED &&
        !second.feature_versions.version_of(kLinearAlgebra));
    assert(t.ext.pfnEnableExtendedFeature(h2, kLinearAlgebra, 5u) == S_OK &&
        second.feature_versions.version_of(kLinearAlgebra) == 5u);
    assert(t.ext.pfnSetExtendedFeatureCallbacks(h2, kCacheCallbacks, &cache_table, sizeof(cache_table)) ==
        E_NOTIMPL && g_callbacks.calls == 1);
    std::puts("PASSED: extended features of a synthetic table: gate, DDI build floor, 0096 bound, versions, enable "
              "per adapter and device, callback and DDI tables of an enabled feature only");
}
} // namespace

int main() {
    const Tables tables;
    test_driver_table(tables);
    test_rules();
    test_synthetic(tables);
    return 0;
}
