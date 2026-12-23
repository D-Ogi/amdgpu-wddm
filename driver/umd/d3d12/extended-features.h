/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// SPDX-License-Identifier: MIT
#pragma once
#include <windows.h>
#include <d3d12umddi.h>
#include "native-tables.h"                 // kNativeFilledTableTypes, the types the shell fills itself
#include <cstddef>
#include <span>
#include <utility>
#include <vector>

// The extended features of the D3D12 user-mode DDI (d3d12umddi.h: D3D12DDI_FEATURE_0020 and the tables
// D3D12DDI_EXTENDED_FEATURES_FUNCS_0021 and _0096). The runtime asks a device which features it offers and which
// versions of one feature it offers. Then it enables one version, gives the runtime callbacks of the feature, and
// asks FillDDITable for the DDI tables of the feature.
//
// The features that the driver offers are data: one ExtendedFeatureEntry for each feature, in kExtendedFeatures
// (extended-features.cpp). ExtendedFeatureRegistry answers all of these calls from the entries alone. To offer a
// feature, add its entry and the functions that the entry names. No DDI entry point changes.
//
// kExtendedFeatures is empty: the driver offers no extended feature. With no entry, each call gives the answer that
// the shell gave before the registry: a feature count of 0, and E_NOTIMPL for a version query, an enable, a callback
// table and a FillDDITable table type that the shell does not fill itself.
//
// The header specifies the arguments of these calls, not their failure codes. These answers are the choices of this
// driver, and no lab trial has measured how the runtime reacts to them:
// - an output buffer that is too small: E_INVALIDARG, and the call writes no output.
// - a version that the feature does not list: E_INVALIDARG.
// - a listed version other than the version the adapter already uses: DXGI_ERROR_UNSUPPORTED.
// - a callback table or a DDI table of a feature that is not enabled: E_NOTIMPL. This assumes that the runtime
//   enables a feature before it asks for the tables of the feature.
namespace native12 {

struct Adapter;
struct Device;

// The capability gate of a feature on one adapter. It sets *offered and returns S_OK. If the gate cannot read the
// capabilities of the adapter, it returns that failure, and the call that asked gives the same failure. This is the
// form of adapter_render_pass_supported (adapter-caps.h). A gate gives the same answer each time it is called.
using ExtendedFeatureGate = HRESULT (*)(Adapter& adapter, bool* offered) noexcept;
// Fills one DDI table of a feature, in the layout of the version that the adapter enabled. The function checks
// size and number itself.
using ExtendedFeatureFill = HRESULT (*)(Adapter& adapter, UINT32 version, void* output, SIZE_T size, UINT number,
    D3D12DDI_HRTTABLE runtime) noexcept;
// Takes one runtime callback table of a feature, in the layout of the version that the device enabled. The function
// checks size itself.
using ExtendedFeatureCallbacksSet = HRESULT (*)(Device& device, UINT32 version, const void* table,
    SIZE_T size) noexcept;

// One DDI table of a feature. FillDDITable of this table type calls fill.
struct ExtendedFeatureTable {
    D3D12DDI_TABLE_TYPE type{};
    ExtendedFeatureFill fill{};
};
// One runtime callback table of a feature. pfnSetExtendedFeatureCallbacks of this table type calls set.
struct ExtendedFeatureCallbacks {
    D3D12DDI_TABLE_TYPE type{};
    ExtendedFeatureCallbacksSet set{};
};
// One extended feature that the driver offers.
struct ExtendedFeatureEntry {
    D3D12DDI_FEATURE_0020 feature{};
    // The first DDI build (a D3D12DDI_BUILD_VERSION_* value) at which the runtime accepts the feature. A device of an
    // older build does not see the feature.
    UINT min_ddi_build{};
    // The versions that the driver offers, in the order of the answer to the runtime. Each version is nonzero and
    // occurs one time only.
    std::span<const UINT32> versions{};
    ExtendedFeatureGate gate{};
    // The DDI tables of the feature. A feature can have more than one: the video feature of the header has several.
    // The registry serves only the table types that fill_native_tables (native-tables.cpp) does not fill itself.
    std::span<const ExtendedFeatureTable> tables{};
    std::span<const ExtendedFeatureCallbacks> callbacks{};
};

namespace extended_features_detail {
template <class Item>
constexpr size_t type_count(std::span<const ExtendedFeatureEntry> entries,
    std::span<const Item> ExtendedFeatureEntry::*list, D3D12DDI_TABLE_TYPE type) noexcept {
    size_t count = 0;
    for (const auto& entry : entries)
        for (const auto& item : entry.*list) count += item.type == type ? 1 : 0;
    return count;
}
} // namespace extended_features_detail

// The rules for a table of entries. kExtendedFeatures has a static_assert on them, and the host test checks its own
// tables with this function.
// - Each entry has a gate and one or more versions. No version is 0, and no version occurs two times in an entry.
// - A feature, a DDI table type and a callback table type occur one time only in the table. Each DDI table has its
//   fill function and each callback table has its set function.
// - No DDI table has a type that fill_native_tables answers itself (kNativeFilledTableTypes, native-tables.h). The
//   shell would hold two answers for one type and the runtime would get whichever the call order gave it.
// - d3d12umddi.h says that a feature value after the values of DDI 0020 is "only accepted by DDI version 0096 and
//   later". The last value of the header before that note is D3D12DDI_FEATURE_0076_PIN_RESOURCES. Thus an entry
//   with a higher value has a min_ddi_build of D3D12DDI_BUILD_VERSION_0096 or higher. The note names
//   D3D12DDI_FEATURE_0020_MAX, which no WDK header defines, so this rule reads the boundary as PIN_RESOURCES (12).
//   One value above it is older than the note: WDK 10.0.26100 d3d12umddi.h has
//   D3D12DDI_FEATURE_0084_STATE_OBJECTS_EXPERIMENT = 13, which a runtime of DDI 0084 accepted, and WDK 10.0.28000
//   drops the name. The rule would refuse an entry of feature 13 with a min_ddi_build of 0084. No entry offers 13,
//   so the rule stands as it is. An entry for 13 needs this boundary stated against the runtime, not the header.
constexpr bool extended_features_valid(std::span<const ExtendedFeatureEntry> entries) noexcept {
    using extended_features_detail::type_count;
    for (size_t i = 0; i < entries.size(); ++i) {
        const ExtendedFeatureEntry& entry = entries[i];
        if (!entry.gate || entry.versions.empty()) return false;
        if (static_cast<UINT32>(entry.feature) > static_cast<UINT32>(D3D12DDI_FEATURE_0076_PIN_RESOURCES) &&
            entry.min_ddi_build < D3D12DDI_BUILD_VERSION_0096)
            return false;
        for (size_t v = 0; v < entry.versions.size(); ++v) {
            if (!entry.versions[v]) return false;
            for (size_t w = 0; w < v; ++w)
                if (entry.versions[w] == entry.versions[v]) return false;
        }
        for (size_t j = 0; j < i; ++j)
            if (entries[j].feature == entry.feature) return false;
        for (const auto& table : entry.tables) {
            if (!table.fill || type_count(entries, &ExtendedFeatureEntry::tables, table.type) != 1) return false;
            for (const D3D12DDI_TABLE_TYPE shell_filled : kNativeFilledTableTypes)
                if (table.type == shell_filled) return false;
        }
        for (const auto& callbacks : entry.callbacks)
            if (!callbacks.set || type_count(entries, &ExtendedFeatureEntry::callbacks, callbacks.type) != 1)
                return false;
    }
    return true;
}

// The versions that one device, or one adapter, enabled: one version for each feature. There is no DDI that
// disables a feature, so a version stays for the life of its owner. An adapter fills the DDI tables of a feature
// in one layout for its life, as it keeps one DDI version (adopt_ddi_version, device-state.h). Thus the first
// device that enables a feature selects the version for all devices of the adapter, also after that device is
// destroyed. The list is empty until an enable, and an empty list allocates no memory.
class EnabledExtendedFeatures final {
    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    std::vector<std::pair<D3D12DDI_FEATURE_0020, UINT32>> enabled_;
public:
    EnabledExtendedFeatures() = default;
    EnabledExtendedFeatures(const EnabledExtendedFeatures&) = delete;
    EnabledExtendedFeatures& operator=(const EnabledExtendedFeatures&) = delete;
    // Records version (nonzero) for feature. S_OK when the feature has no version yet or has this version.
    // DXGI_ERROR_UNSUPPORTED when it has a different version: the record does not change. E_OUTOFMEMORY when the
    // list cannot grow.
    HRESULT adopt(D3D12DDI_FEATURE_0020 feature, UINT32 version) noexcept;
    // The recorded version of feature, or 0 when there is none.
    UINT32 version_of(D3D12DDI_FEATURE_0020 feature) const noexcept;
};

// The answers to the extended-feature calls, from one table of entries. The DDI entry points of
// fill_native_extended_table and FillDDITable call it. A null count, a null FillDDITable output and a null callback
// table with a nonzero size give E_INVALIDARG. A method that fails writes no output, with one exception that keeps
// the answer of the shell before the registry: supported_versions sets *count to 0 for a feature that the device
// does not see.
class ExtendedFeatureRegistry final {
    std::span<const ExtendedFeatureEntry> entries_;
public:
    constexpr explicit ExtendedFeatureRegistry(std::span<const ExtendedFeatureEntry> entries) noexcept
        : entries_(entries) {}
    // pfnGetSupportedExtendedFeatures: the features that the device's adapter offers at the device's DDI build,
    // with a value of highest or lower (the bound of the 0096 form). With features null, the count only.
    HRESULT supported_features(const Device& device, UINT32 highest, UINT32* count,
        D3D12DDI_FEATURE_0020* features) const noexcept;
    // pfnGetSupportedExtendedFeatureVersions. A feature that the device does not see sets *count to 0 and gives
    // E_NOTIMPL. With versions null, the count only.
    HRESULT supported_versions(const Device& device, D3D12DDI_FEATURE_0020 feature, UINT32* count,
        UINT32* versions) const noexcept;
    // pfnEnableExtendedFeature: records the version for the device's adapter, then for the device.
    HRESULT enable(Device& device, D3D12DDI_FEATURE_0020 feature, UINT32 version) const noexcept;
    // pfnSetExtendedFeatureCallbacks: gives the table to the set function of the feature that has this callback
    // table type, when the device enabled that feature.
    HRESULT set_callbacks(Device& device, D3D12DDI_TABLE_TYPE type, const void* table, SIZE_T size) const noexcept;
    // FillDDITable of a table type of an entry: calls its fill function when the adapter enabled the feature.
    HRESULT fill_table(Adapter& adapter, D3D12DDI_TABLE_TYPE type, void* output, SIZE_T size, UINT number,
        D3D12DDI_HRTTABLE runtime) const noexcept;
};

// The registry of kExtendedFeatures, the features that this driver offers.
const ExtendedFeatureRegistry& extended_feature_registry() noexcept;

// FillDDITable for a table type that fill_native_tables does not fill itself: the registry of the adapter.
HRESULT fill_extended_feature_table(Adapter& adapter, D3D12DDI_TABLE_TYPE type, void* output, SIZE_T size,
    UINT number, D3D12DDI_HRTTABLE runtime) noexcept;

// The extended-feature tables that FillDDITable publishes through the entry thunks of native-tables.cpp. Each
// fails with E_INVALIDARG for a null output or another size, and then writes nothing.
HRESULT fill_native_extended_table(D3D12DDI_EXTENDED_FEATURES_FUNCS_0021*,
    SIZE_T = sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0021)) noexcept;
#if defined(D3D12DDI_BUILD_VERSION_0119)
HRESULT fill_native_extended_table(D3D12DDI_EXTENDED_FEATURES_FUNCS_0096*,
    SIZE_T = sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0096)) noexcept;
#endif

} // namespace native12
