// SPDX-License-Identifier: MIT
#include "extended-features.h"
#include "device-state.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <new>

namespace native12 {
namespace {
// The extended features that this driver offers: none. An entry here is the whole change that offers a feature
// (extended-features.h).
constexpr std::array<ExtendedFeatureEntry, 0> kExtendedFeatures{};
static_assert(extended_features_valid(kExtendedFeatures), "kExtendedFeatures breaks a rule of extended-features.h");
constexpr ExtendedFeatureRegistry kRegistry{kExtendedFeatures};

const ExtendedFeatureEntry* find_feature(std::span<const ExtendedFeatureEntry> entries,
    D3D12DDI_FEATURE_0020 feature) noexcept {
    for (const auto& entry : entries)
        if (entry.feature == feature) return &entry;
    return nullptr;
}
// Whether the adapter offers the feature at this DDI version (build << 16). No adapter offers nothing.
HRESULT offered_on(const ExtendedFeatureEntry& entry, Adapter* adapter, UINT ddi_version, bool* offered) noexcept {
    *offered = false;
    if (!adapter || (ddi_version >> 16) < entry.min_ddi_build) return S_OK;
    return entry.gate(*adapter, offered);
}
bool lists(std::span<const UINT32> versions, UINT32 version) noexcept {
    return std::find(versions.begin(), versions.end(), version) != versions.end();
}
} // namespace

HRESULT EnabledExtendedFeatures::adopt(D3D12DDI_FEATURE_0020 feature, UINT32 version) noexcept {
    if (!version) return E_INVALIDARG;
    HRESULT hr = S_OK;
    AcquireSRWLockExclusive(&lock_);
    const auto at = std::find_if(enabled_.begin(), enabled_.end(), [&](const auto& item) {
        return item.first == feature;
    });
    if (at != enabled_.end()) hr = at->second == version ? S_OK : DXGI_ERROR_UNSUPPORTED;
    else {
        try { enabled_.emplace_back(feature, version); }
        catch (const std::bad_alloc&) { hr = E_OUTOFMEMORY; }
    }
    ReleaseSRWLockExclusive(&lock_);
    return hr;
}

UINT32 EnabledExtendedFeatures::version_of(D3D12DDI_FEATURE_0020 feature) const noexcept {
    UINT32 found = 0;
    AcquireSRWLockShared(&lock_);
    for (const auto& item : enabled_)
        if (item.first == feature) { found = item.second; break; }
    ReleaseSRWLockShared(&lock_);
    return found;
}

HRESULT ExtendedFeatureRegistry::supported_features(const Device& device, UINT32 highest, UINT32* count,
    D3D12DDI_FEATURE_0020* features) const noexcept {
    if (!count) return E_INVALIDARG;
    // Count first, so that a call with a buffer that is too small writes nothing.
    UINT32 offered_count = 0;
    for (const auto& entry : entries_) {
        if (static_cast<UINT32>(entry.feature) > highest) continue;
        bool offered = false;
        const HRESULT hr = offered_on(entry, device.adapter, device.ddi_version, &offered);
        if (FAILED(hr)) return hr;
        if (offered) ++offered_count;
    }
    if (features && *count < offered_count) return E_INVALIDARG;
    if (features) {
        UINT32 written = 0;
        for (const auto& entry : entries_) {
            if (static_cast<UINT32>(entry.feature) > highest) continue;
            bool offered = false;
            const HRESULT hr = offered_on(entry, device.adapter, device.ddi_version, &offered);
            if (FAILED(hr)) return hr;
            // A gate answers the same each time (ExtendedFeatureGate); the bound keeps a changed answer in the buffer.
            if (offered && written < offered_count) features[written++] = entry.feature;
        }
    }
    *count = offered_count;
    return S_OK;
}

HRESULT ExtendedFeatureRegistry::supported_versions(const Device& device, D3D12DDI_FEATURE_0020 feature,
    UINT32* count, UINT32* versions) const noexcept {
    if (!count) return E_INVALIDARG;
    const ExtendedFeatureEntry* entry = find_feature(entries_, feature);
    bool offered = false;
    if (entry) {
        const HRESULT hr = offered_on(*entry, device.adapter, device.ddi_version, &offered);
        if (FAILED(hr)) return hr;
    }
    if (!entry || !offered) { *count = 0; return E_NOTIMPL; }
    const auto listed = static_cast<UINT32>(entry->versions.size());
    if (versions && *count < listed) return E_INVALIDARG;
    if (versions) std::copy(entry->versions.begin(), entry->versions.end(), versions);
    *count = listed;
    return S_OK;
}

HRESULT ExtendedFeatureRegistry::enable(Device& device, D3D12DDI_FEATURE_0020 feature,
    UINT32 version) const noexcept {
    const ExtendedFeatureEntry* entry = find_feature(entries_, feature);
    bool offered = false;
    if (entry) {
        const HRESULT hr = offered_on(*entry, device.adapter, device.ddi_version, &offered);
        if (FAILED(hr)) return hr;
    }
    if (!entry || !offered) return E_NOTIMPL;
    if (!lists(entry->versions, version)) return E_INVALIDARG;
    // The adapter first: it fills the tables of the feature in one layout for its life, so a device that asks for
    // another version than the adapter has gets DXGI_ERROR_UNSUPPORTED and records nothing.
    const HRESULT hr = device.adapter->feature_versions.adopt(feature, version);
    if (hr != S_OK) return hr;
    return device.feature_versions.adopt(feature, version);
}

HRESULT ExtendedFeatureRegistry::set_callbacks(Device& device, D3D12DDI_TABLE_TYPE type, const void* table,
    SIZE_T size) const noexcept {
    if (size && !table) return E_INVALIDARG;
    for (const auto& entry : entries_) {
        for (const auto& callbacks : entry.callbacks) {
            if (callbacks.type != type) continue;
            bool offered = false;
            const HRESULT hr = offered_on(entry, device.adapter, device.ddi_version, &offered);
            if (FAILED(hr)) return hr;
            const UINT32 version = offered ? device.feature_versions.version_of(entry.feature) : 0;
            if (!version) return E_NOTIMPL;
            return callbacks.set(device, version, table, size);
        }
    }
    return E_NOTIMPL;
}

HRESULT ExtendedFeatureRegistry::fill_table(Adapter& adapter, D3D12DDI_TABLE_TYPE type, void* output, SIZE_T size,
    UINT number, D3D12DDI_HRTTABLE runtime) const noexcept {
    if (!output) return E_INVALIDARG;
    for (const auto& entry : entries_) {
        for (const auto& table : entry.tables) {
            if (table.type != type) continue;
            bool offered = false;
            const HRESULT hr = offered_on(entry, &adapter, adapter.ddi_version.load(std::memory_order_acquire),
                &offered);
            if (FAILED(hr)) return hr;
            const UINT32 version = offered ? adapter.feature_versions.version_of(entry.feature) : 0;
            if (!version) return E_NOTIMPL;
            return table.fill(adapter, version, output, size, number, runtime);
        }
    }
    return E_NOTIMPL;
}

const ExtendedFeatureRegistry& extended_feature_registry() noexcept {
    return kRegistry;
}

namespace {
const ExtendedFeatureRegistry& registry_of(const Adapter* adapter) noexcept {
    return adapter && adapter->feature_registry ? *adapter->feature_registry : extended_feature_registry();
}
} // namespace

HRESULT fill_extended_feature_table(Adapter& adapter, D3D12DDI_TABLE_TYPE type, void* output, SIZE_T size,
    UINT number, D3D12DDI_HRTTABLE runtime) noexcept {
    return registry_of(&adapter).fill_table(adapter, type, output, size, number, runtime);
}

namespace {
HRESULT device_status(D3D12DDI_HDEVICE h) noexcept {
    if (!h.pDrvPrivate) return E_INVALIDARG;
    return static_cast<Device*>(h.pDrvPrivate)->lost.load() ? D3DDDIERR_DEVICEREMOVED : S_OK;
}
// The 0020 form has no upper bound. min_ddi_build keeps a feature of a later DDI build from an older device.
HRESULT APIENTRY extended_features(D3D12DDI_HDEVICE h, UINT32* count, D3D12DDI_FEATURE_0020* features) {
    if (!count) return E_INVALIDARG;
    const HRESULT hr = device_status(h); if (hr != S_OK) return hr;
    const auto& device = *static_cast<Device*>(h.pDrvPrivate);
    return registry_of(device.adapter).supported_features(device, UINT32_MAX, count, features);
}
#if defined(D3D12DDI_BUILD_VERSION_0119)
// WDK 28000.2526 d3d12umddi.h:12029: 0096 adds an upper bound, HighestAllowedFeatureNumber, to the enumeration.
HRESULT APIENTRY extended_features_0096(D3D12DDI_HDEVICE h, D3D12DDI_FEATURE_0020 highest, UINT32* count,
    D3D12DDI_FEATURE_0020* features) {
    if (!count) return E_INVALIDARG;
    const HRESULT hr = device_status(h); if (hr != S_OK) return hr;
    const auto& device = *static_cast<Device*>(h.pDrvPrivate);
    return registry_of(device.adapter).supported_features(device, static_cast<UINT32>(highest), count, features);
}
#endif
HRESULT APIENTRY extended_versions(D3D12DDI_HDEVICE h, D3D12DDI_FEATURE_0020 feature, UINT32* count,
    UINT32* versions) {
    if (!count) return E_INVALIDARG;
    const HRESULT hr = device_status(h); if (hr != S_OK) return hr;
    const auto& device = *static_cast<Device*>(h.pDrvPrivate);
    return registry_of(device.adapter).supported_versions(device, feature, count, versions);
}
HRESULT APIENTRY extended_enable(D3D12DDI_HDEVICE h, D3D12DDI_FEATURE_0020 feature, UINT32 version) {
    const HRESULT hr = device_status(h); if (hr != S_OK) return hr;
    auto& device = *static_cast<Device*>(h.pDrvPrivate);
    return registry_of(device.adapter).enable(device, feature, version);
}
HRESULT APIENTRY extended_callbacks(D3D12DDI_HDEVICE h, D3D12DDI_TABLE_TYPE type, const void* table, SIZE_T size) {
    if (size && !table) return E_INVALIDARG;
    const HRESULT hr = device_status(h); if (hr != S_OK) return hr;
    auto& device = *static_cast<Device*>(h.pDrvPrivate);
    return registry_of(device.adapter).set_callbacks(device, type, table, size);
}
} // namespace

HRESULT fill_native_extended_table(D3D12DDI_EXTENDED_FEATURES_FUNCS_0021* output, SIZE_T size) noexcept {
    if (!output || size != sizeof(*output)) return E_INVALIDARG;
    *output = {extended_features, extended_versions, extended_enable, extended_callbacks};
    return S_OK;
}
#if defined(D3D12DDI_BUILD_VERSION_0119)
HRESULT fill_native_extended_table(D3D12DDI_EXTENDED_FEATURES_FUNCS_0096* output, SIZE_T size) noexcept {
    if (!output || size != sizeof(*output)) return E_INVALIDARG;
    *output = {extended_features_0096, extended_versions, extended_enable, extended_callbacks};
    return S_OK;
}
#endif

} // namespace native12
