// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// engine-ddi: root signatures (D54-D56). The DDI hands over the parsed description; the engine takes a serialized
// blob, so engine-ddi serializes it itself (the system d3d12.dll is the runtime that loaded this driver, and the
// engine exports no serializer).
//
// Layout of the RTS0 part, version 1.1, as the embedded root signature of a DXC-compiled shader has it (the
// harness compares the bytes with one; for other shapes the offsets are explicit, so a reader follows them):
//   header (24 bytes): Version, NumParameters, ParametersOffset, NumStaticSamplers, StaticSamplersOffset, Flags;
//   parameter headers (12 bytes each): ParameterType, ShaderVisibility, PayloadOffset;
//   payloads in parameter order: a table is {NumRanges, RangesOffset} followed at once by its 24-byte ranges,
//   constants and root descriptors are 12 bytes;
//   static samplers (52 bytes each) at the end; StaticSamplersOffset is the end when there are none.
// The part is wrapped in a DXBC container with a zero checksum. The engine does not check it (vkd3d-proton,
// libs/vkd3d-shader/dxbc.c, parse_dxbc: "Ignoring DXBC checksum"); a checksum is needed before any other reader.
#include "internal.h"
#include "replay.h"
#include <cstdio>
#include <cstring>

namespace engine_ddi {

static_assert(D3D12DDI_ROOT_SIGNATURE_VERSION_1_1 == static_cast<int>(D3D_ROOT_SIGNATURE_VERSION_1_1),
              "root signature version");
static_assert(sizeof(D3D12DDI_DESCRIPTOR_RANGE_0013) == 24 && sizeof(D3D12DDI_ROOT_CONSTANTS) == 12 &&
              sizeof(D3D12DDI_ROOT_DESCRIPTOR_0013) == 12 && sizeof(D3D12DDI_STATIC_SAMPLER) == 52,
              "RTS0 1.1 payload sizes equal the DDI structures");

namespace {
constexpr uint32_t fourcc(char a, char b, char c, char d) {
    return uint32_t(uint8_t(a)) | uint32_t(uint8_t(b)) << 8 | uint32_t(uint8_t(c)) << 16 | uint32_t(uint8_t(d)) << 24;
}

void put(std::vector<uint8_t>& out, size_t offset, uint32_t value) noexcept {
    std::memcpy(out.data() + offset, &value, sizeof(value));
}
} // namespace

template<class Root> HRESULT serialize_root_impl(const Root* rs, std::vector<uint8_t>& out,
                                                UINT version, UINT sampler_bytes) noexcept {
    if (!rs || (rs->NumParameters && !rs->pRootParameters) || (rs->NumStaticSamplers && !rs->pStaticSamplers))
        return E_INVALIDARG;
    // Size first, in 64 bits: every count comes from the caller.
    uint64_t size = 24 + uint64_t{12} * rs->NumParameters;
    for (UINT i = 0; i < rs->NumParameters; ++i) {
        const D3D12DDI_ROOT_PARAMETER_0013& p = rs->pRootParameters[i];
        switch (p.ParameterType) {
        case D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE:
            if (p.DescriptorTable.NumDescriptorRanges && !p.DescriptorTable.pDescriptorRanges) return E_INVALIDARG;
            size += 8 + uint64_t{24} * p.DescriptorTable.NumDescriptorRanges;
            break;
        case D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
        case D3D12DDI_ROOT_PARAMETER_TYPE_CBV:
        case D3D12DDI_ROOT_PARAMETER_TYPE_SRV:
        case D3D12DDI_ROOT_PARAMETER_TYPE_UAV:
            size += 12;
            break;
        default:
            return E_INVALIDARG;
        }
    }
    const uint64_t samplers_offset = size;
    size += uint64_t{sampler_bytes} * rs->NumStaticSamplers;
    constexpr uint64_t kContainer = 32 + 4 + 8;         // header, one part offset, part header
    if (size + kContainer > UINT32_MAX) return E_INVALIDARG;

    try {
        out.assign(static_cast<size_t>(size + kContainer), 0);
    } catch (...) {
        return E_OUTOFMEMORY;
    }
    const size_t base = kContainer;                     // RTS0 data starts here
    put(out, 0, fourcc('D', 'X', 'B', 'C'));
    put(out, 20, 1);                                    // container version
    put(out, 24, static_cast<uint32_t>(out.size()));
    put(out, 28, 1);                                    // one part
    put(out, 32, 36);                                   // its offset
    put(out, 36, fourcc('R', 'T', 'S', '0'));
    put(out, 40, static_cast<uint32_t>(size));

    put(out, base + 0, version);
    put(out, base + 4, rs->NumParameters);
    put(out, base + 8, 24);
    put(out, base + 12, rs->NumStaticSamplers);
    put(out, base + 16, static_cast<uint32_t>(samplers_offset));
    put(out, base + 20, static_cast<uint32_t>(rs->Flags));
    uint32_t payload = 24 + 12 * rs->NumParameters;
    for (UINT i = 0; i < rs->NumParameters; ++i) {
        const D3D12DDI_ROOT_PARAMETER_0013& p = rs->pRootParameters[i];
        const size_t header = base + 24 + size_t{12} * i;
        put(out, header + 0, static_cast<uint32_t>(p.ParameterType));
        put(out, header + 4, static_cast<uint32_t>(p.ShaderVisibility));
        put(out, header + 8, payload);
        switch (p.ParameterType) {
        case D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE: {
            const UINT n = p.DescriptorTable.NumDescriptorRanges;
            put(out, base + payload, n);
            put(out, base + payload + 4, payload + 8);
            if (n) std::memcpy(out.data() + base + payload + 8, p.DescriptorTable.pDescriptorRanges, size_t{24} * n);
            payload += 8 + 24 * n;
            break;
        }
        case D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
            std::memcpy(out.data() + base + payload, &p.Constants, 12);
            payload += 12;
            break;
        default:
            std::memcpy(out.data() + base + payload, &p.Descriptor, 12);
            payload += 12;
            break;
        }
    }
    if (rs->NumStaticSamplers)
        std::memcpy(out.data() + base + samplers_offset, rs->pStaticSamplers, size_t{sampler_bytes} * rs->NumStaticSamplers);
    return S_OK;
}

HRESULT serialize_root_signature(const D3D12DDI_ROOT_SIGNATURE_0013* rs, std::vector<uint8_t>& out) noexcept {
    return serialize_root_impl(rs, out, D3D_ROOT_SIGNATURE_VERSION_1_1, 52);
}
#if defined(D3D12DDI_BUILD_VERSION_0119)
HRESULT serialize_root_signature_modern(const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100* args,
                                        std::vector<uint8_t>& out) noexcept {
    if (!args || args->Version != D3D12DDI_ROOT_SIGNATURE_VERSION_1_2) return E_INVALIDARG;
    return serialize_root_impl(args->pRootSignature_1_2, out, D3D_ROOT_SIGNATURE_VERSION_1_2, 56);
}
#endif

namespace {
// The text of root_signature_refusal_text for both description versions. They have the same parameter type
// (D3D12DDI_ROOT_PARAMETER_0013) and differ only in the static sampler type, and the text reads no sampler.
// The root cost is the one of DirectX-Specs d3d/ResourceBinding.md, "Root Argument Limits": a descriptor table costs
// 1 DWORD, a root CBV, SRV or UAV 2 DWORDs, root constants 1 DWORD for each value. A driver gets root signatures of
// up to D3D12DDI_MAX_ROOT_COST DWORDs (d3d12umddi.h), not the API's 64: debug instrumentation adds root arguments of
// its own ("Additional Root Argument Capacity For System Instrumentation"). The arguments of a local root signature
// go into a shader record, which has a size limit of its own, so its line gives no root cost.
template<class Root>
int refusal_text(char* out, size_t size, HRESULT hr, UINT minor_version, const Root* desc) noexcept {
    const unsigned long code = static_cast<unsigned long>(hr);
    if (!desc)
        return std::snprintf(out, size, "CreateRootSignature: version 1.%u refused with hr %08lx: no description",
                             minor_version, code);
    const unsigned flags = static_cast<unsigned>(desc->Flags);
    if (desc->NumParameters && !desc->pRootParameters)
        return std::snprintf(out, size,
                             "CreateRootSignature: version 1.%u refused with hr %08lx: flags 0x%x, %u parameters, no "
                             "parameter array, %u static samplers",
                             minor_version, code, flags, desc->NumParameters, desc->NumStaticSamplers);
    UINT tables = 0, cbvs = 0, srvs = 0, uavs = 0, constants = 0, unknown = 0;
    uint64_t values = 0;
    for (UINT i = 0; i < desc->NumParameters; ++i) {
        const D3D12DDI_ROOT_PARAMETER_0013& p = desc->pRootParameters[i];
        switch (p.ParameterType) {
        case D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE: ++tables; break;
        case D3D12DDI_ROOT_PARAMETER_TYPE_CBV: ++cbvs; break;
        case D3D12DDI_ROOT_PARAMETER_TYPE_SRV: ++srvs; break;
        case D3D12DDI_ROOT_PARAMETER_TYPE_UAV: ++uavs; break;
        case D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
            ++constants;
            values += p.Constants.Num32BitValues;
            break;
        default: ++unknown; break;
        }
    }
    char limit[96];
    if (desc->Flags & D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE) {
        std::snprintf(limit, sizeof(limit), "a local root signature (the root cost limit does not apply)");
    } else {
        const uint64_t cost = tables + uint64_t{2} * (uint64_t{cbvs} + srvs + uavs) + values;
        std::snprintf(limit, sizeof(limit), "root cost %llu DWORDs (the driver limit is %u)",
                      static_cast<unsigned long long>(cost), static_cast<unsigned>(D3D12DDI_MAX_ROOT_COST));
    }
    return std::snprintf(out, size,
                         "CreateRootSignature: version 1.%u refused with hr %08lx: flags 0x%x, %u parameters (%u "
                         "descriptor tables, %u root CBVs, %u root SRVs, %u root UAVs, %u root constant parameters "
                         "with %llu values, %u of an unknown type), %s, %u static samplers",
                         minor_version, code, flags, desc->NumParameters, tables, cbvs, srvs, uavs, constants,
                         static_cast<unsigned long long>(values), unknown, limit, desc->NumStaticSamplers);
}
} // namespace

int root_signature_refusal_text(char* out, size_t size, HRESULT hr, const D3D12DDI_ROOT_SIGNATURE_0013* desc) noexcept {
    return refusal_text(out, size, hr, 1, desc);
}
#if defined(D3D12DDI_BUILD_VERSION_0119)
int root_signature_refusal_text(char* out, size_t size, HRESULT hr, const D3D12DDI_ROOT_SIGNATURE_0100* desc) noexcept {
    return refusal_text(out, size, hr, 2, desc);
}
#endif

namespace {
// A refused root signature, once for each refused create: the runtime sees an admitted code only, so the real code
// and the description go to the log (root_signature_refusal_text).
template<class Root> void log_root_signature_refusal(HRESULT hr, const Root* desc) noexcept {
    char text[480];
    root_signature_refusal_text(text, sizeof(text), hr, desc);
    log_refusal("%s", text);
}

// The record, and the shape of every parameter after it (ClearRootArguments, commands.cpp). create_root_signature
// refuses what this counts no parameters for, so the two agree on the size.
UINT shaped_parameters(const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013* args) noexcept {
    return args && args->Version == D3D12DDI_ROOT_SIGNATURE_VERSION_1_1 && args->pRootSignature_1_1
               ? args->pRootSignature_1_1->NumParameters
               : 0;
}

SIZE_T APIENTRY calc_root_signature(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013* args) {
    return sizeof(RootSignatureRecord) + size_t{shaped_parameters(args)} * sizeof(RootParameterShape);
}

HRESULT APIENTRY create_root_signature(D3D12DDI_HDEVICE device, const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013* args,
                                       D3D12DDI_HROOTSIGNATURE h) {
    DeviceContext* c = resolve(device);
    if (!c || !args || !h.pDrvPrivate || !root_node_mask_valid(args->NodeMask)) return E_INVALIDARG;
    if (args->Version != D3D12DDI_ROOT_SIGNATURE_VERSION_1_1) return E_NOTIMPL;   // 1.2: sampler flags, later
    std::vector<uint8_t> blob;
    HRESULT hr = serialize_root_signature(args->pRootSignature_1_1, blob);
    ID3D12RootSignature* rs = nullptr;
    if (SUCCEEDED(hr))
        hr = c->device->CreateRootSignature(0, blob.data(), blob.size(), __uuidof(ID3D12RootSignature),
                                            reinterpret_cast<void**>(&rs));
    if (FAILED(hr)) {
        log_root_signature_refusal(hr, args->pRootSignature_1_1);
        return hr;
    }
    const D3D12DDI_ROOT_SIGNATURE_0013& desc = *args->pRootSignature_1_1;
    auto* r = new (h.pDrvPrivate) RootSignatureRecord{{Tag::RootSignature, 0, rs, c}, desc.NumParameters,
                                                      shaped_parameters(args)};
    for (UINT i = 0; i < r->shapes; ++i) {
        const D3D12DDI_ROOT_PARAMETER_0013& p = desc.pRootParameters[i];
        r->shape()[i] = {p.ParameterType,
                         p.ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS ? p.Constants.Num32BitValues : 0};
    }
    c->live.fetch_add(1);
    return S_OK;
}

#if defined(D3D12DDI_BUILD_VERSION_0119)
static_assert(sizeof(D3D12DDI_STATIC_SAMPLER_0100) == 56, "RTS0 1.2 static sampler includes flags");
SIZE_T APIENTRY calc_root_modern(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100* args) {
    const UINT count = args && args->pRootSignature_1_2 ? args->pRootSignature_1_2->NumParameters : 0;
    return sizeof(RootSignatureRecord) + size_t{count} * sizeof(RootParameterShape);
}
HRESULT APIENTRY create_root_modern(D3D12DDI_HDEVICE device, const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100* args,
                                    D3D12DDI_HROOTSIGNATURE h) {
    DeviceContext* c = resolve(device);
    if (!c || !args || !h.pDrvPrivate || !root_node_mask_valid(args->NodeMask) ||
        args->Version != D3D12DDI_ROOT_SIGNATURE_VERSION_1_2 || !args->pRootSignature_1_2) return E_INVALIDARG;
    const auto& desc = *args->pRootSignature_1_2;
    std::vector<uint8_t> blob;
    HRESULT hr = serialize_root_signature_modern(args, blob);
    ID3D12RootSignature* rs = nullptr;
    if (SUCCEEDED(hr))
        hr = c->device->CreateRootSignature(0, blob.data(), blob.size(), __uuidof(ID3D12RootSignature), reinterpret_cast<void**>(&rs));
    if (FAILED(hr)) {
        log_root_signature_refusal(hr, &desc);
        return hr;
    }
    auto* r = new (h.pDrvPrivate) RootSignatureRecord{{Tag::RootSignature, 0, rs, c}, desc.NumParameters, desc.NumParameters};
    for (UINT i = 0; i < r->shapes; ++i) {
        const auto& p = desc.pRootParameters[i];
        r->shape()[i] = {p.ParameterType,
            p.ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS ? p.Constants.Num32BitValues : 0};
    }
    c->live.fetch_add(1);
    return S_OK;
}
#endif

void APIENTRY destroy_root_signature(D3D12DDI_HDEVICE device, D3D12DDI_HROOTSIGNATURE h) {
    DeviceContext* c = resolve(device);
    if (!c) return;
    auto* r = record_of<RootSignatureRecord>(h.pDrvPrivate, Tag::RootSignature, c);
    if (!r) {
        c->report(E_INVALIDARG);
        return;
    }
    IUnknown* engine = r->h.engine;
    r->h.engine = nullptr;
    poison(r->h);
    c->live.fetch_sub(1);
    defer_release(c, engine);
}
} // namespace

void fill_core_root_signatures(D3D12DDI_DEVICE_FUNCS_CORE_0088* t) noexcept {
    t->pfnCalcPrivateRootSignatureSize = calc_root_signature;
    t->pfnCreateRootSignature = create_root_signature;
    t->pfnDestroyRootSignature = destroy_root_signature;
}

#if defined(D3D12DDI_BUILD_VERSION_0119)
void fill_modern_roots(native12::ModernCoreEntries* entries) noexcept {
    entries->root_size = calc_root_modern; entries->root_create = create_root_modern;
}
#endif

} // namespace engine_ddi
