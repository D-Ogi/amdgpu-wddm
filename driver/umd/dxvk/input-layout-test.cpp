// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "engine-input-layout.h"
#include <cstdlib>
#include <iostream>
#include <vector>
using namespace bc250::umd;
static void require(bool ok) { if (!ok) std::abort(); }
static VertexFormat lookup(void *, DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R32G32B32_FLOAT: return {VK_FORMAT_R32G32B32_SFLOAT, 12};
    case DXGI_FORMAT_R8G8B8A8_UNORM: return {VK_FORMAT_R8G8B8A8_UNORM, 4};
    default: return {};
    }
}
// Stands in for the engine: it keeps the layout that the driver passes.
struct Engine final : IBc250DxvkDevice {
    HRESULT format_result = S_OK, create_result = S_OK;
    unsigned creates = 0;
    std::vector<BC250_DXVK_VERTEX_ATTRIBUTE> attributes;
    std::vector<BC250_DXVK_VERTEX_BINDING> bindings;
    ID3D11InputLayout *const object = reinterpret_cast<ID3D11InputLayout *>(this);
    HRESULT STDMETHODCALLTYPE GetVertexFormat(DXGI_FORMAT format, VkFormat *vk, UINT *bytes) override {
        const VertexFormat found = lookup(nullptr, format);
        *vk = found.format;
        *bytes = found.bytes;
        return format_result;
    }
    HRESULT STDMETHODCALLTYPE CreateInputLayout(const BC250_DXVK_INPUT_LAYOUT *in, ID3D11InputLayout **out) override {
        ++creates;
        attributes.assign(in->Attributes, in->Attributes + in->NumAttributes);
        bindings.assign(in->Bindings, in->Bindings + in->NumBindings);
        if (SUCCEEDED(create_result)) *out = object;
        return create_result;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetD3D11Device(REFIID, void **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetImmediateContext(REFIID, void **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateShader(const BC250_DXVK_SHADER_DESC *, REFIID, void **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetImageCreateInfo(const D3D11_TEXTURE2D_DESC1 *, VkImageCreateInfo *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage(const D3D11_TEXTURE2D_DESC1 *, VkImage, ID3D11Texture2D **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE WaitForResourceIdle(ID3D11Resource *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE IsResourceBusy(ID3D11Resource *, UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SubmitForPresent(ID3D11Resource *, UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE RotateResourceIdentities(ID3D11Resource *const *, UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Blt(const BC250_DXVK_BLT *) override { return E_NOTIMPL; }
};
static bool same(const BC250_DXVK_VERTEX_ATTRIBUTE &a, UINT location, UINT binding, VkFormat format, UINT offset) {
    return a.Location == location && a.Binding == binding && a.Format == format && a.Offset == offset;
}
static bool same(const BC250_DXVK_VERTEX_BINDING &b, UINT binding, UINT extent, VkVertexInputRate rate, UINT divisor) {
    return b.Binding == binding && b.Extent == extent && b.InputRate == rate && b.Divisor == divisor;
}
int main() {
    D3D10DDIARG_INPUT_ELEMENT_DESC elements[] = {
        {31, 12, DXGI_FORMAT_R32G32B32_FLOAT, D3D10_DDI_INPUT_PER_INSTANCE_DATA, 0, 17},
        {2, 0, DXGI_FORMAT_R8G8B8A8_UNORM, D3D10_DDI_INPUT_PER_VERTEX_DATA, 0, 5},
        {31, 28, DXGI_FORMAT_R8G8B8A8_UNORM, D3D10_DDI_INPUT_PER_INSTANCE_DATA, 0, 9},
    };
    D3D10DDIARG_CREATEELEMENTLAYOUT in{elements, 3};
    InputLayout result;
    require(translate_input_layout(in, lookup, nullptr, result) == S_OK);
    require(result.attribute_count == 3 && result.binding_count == 2);
    require(result.attributes[0].location == 17 && result.attributes[0].binding == 31);
    require(result.bindings[0].binding == 2 && result.bindings[0].extent == 4);
    require(result.bindings[1].binding == 31 && result.bindings[1].extent == 32);
    require(result.bindings[1].divisor == 0 && result.bindings[1].inputRate == VK_VERTEX_INPUT_RATE_INSTANCE);
    // The same elements through the entry of the driver: the engine gets each field in its place.
    {
        Engine engine;
        ID3D11InputLayout *made = nullptr;
        elements[0].InstanceDataStepRate = elements[2].InstanceDataStepRate = 3;
        require(bc250_create_engine_input_layout(&engine, in, &made) == S_OK && made == engine.object);
        require(engine.creates == 1 && engine.attributes.size() == 3 && engine.bindings.size() == 2);
        require(same(engine.attributes[0], 17, 31, VK_FORMAT_R32G32B32_SFLOAT, 12));
        require(same(engine.attributes[1], 5, 2, VK_FORMAT_R8G8B8A8_UNORM, 0));
        require(same(engine.attributes[2], 9, 31, VK_FORMAT_R8G8B8A8_UNORM, 28));
        require(same(engine.bindings[0], 2, 4, VK_VERTEX_INPUT_RATE_VERTEX, 0));
        require(same(engine.bindings[1], 31, 32, VK_VERTEX_INPUT_RATE_INSTANCE, 3));
        elements[0].InstanceDataStepRate = elements[2].InstanceDataStepRate = 0;
        // An error of the engine comes back as it is, and a refusal does not reach the engine.
        engine.create_result = E_OUTOFMEMORY; made = engine.object;
        require(bc250_create_engine_input_layout(&engine, in, &made) == E_OUTOFMEMORY && !made && engine.creates == 2);
        engine.format_result = E_FAIL; made = engine.object;
        require(bc250_create_engine_input_layout(&engine, in, &made) == E_FAIL && !made && engine.creates == 2);
        engine.format_result = S_OK; elements[1].Format = DXGI_FORMAT_UNKNOWN; made = engine.object;
        require(bc250_create_engine_input_layout(&engine, in, &made) == E_INVALIDARG && !made && engine.creates == 2);
        elements[1].Format = DXGI_FORMAT_R8G8B8A8_UNORM; made = engine.object;
        require(bc250_create_engine_input_layout(nullptr, in, &made) == E_INVALIDARG && !made);
        require(bc250_create_engine_input_layout(&engine, in, nullptr) == E_INVALIDARG && engine.creates == 2);
    }
    auto reject = [&] {
        require(translate_input_layout(in, lookup, nullptr, result) == E_INVALIDARG);
        require(result.attribute_count == 3 && result.attributes[0].location == 17);
    };
    elements[2].InstanceDataStepRate = 2; reject(); elements[2].InstanceDataStepRate = 0;
    elements[2].InputRegister = 17; reject(); elements[2].InputRegister = 9;
    elements[0].AlignedByteOffset = UINT_MAX; reject();
    elements[0].AlignedByteOffset = 2048; reject();
    elements[0].AlignedByteOffset = 2; reject(); elements[0].AlignedByteOffset = 12;
    elements[0].InputRegister = 32; reject(); elements[0].InputRegister = 17;
    elements[2].InputSlotClass = D3D10_DDI_INPUT_PER_VERTEX_DATA; reject();
    elements[2].InputSlotClass = D3D10_DDI_INPUT_PER_INSTANCE_DATA;
    elements[1].InputSlot = 32; reject(); elements[1].InputSlot = 2;
    elements[1].Format = DXGI_FORMAT_UNKNOWN; reject(); elements[1].Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    elements[1].InstanceDataStepRate = 1; reject(); elements[1].InstanceDataStepRate = 0;
    in.NumElements = 33; reject(); in.NumElements = 3;
    in.pVertexElements = nullptr; reject();
    in.NumElements = 0;
    require(translate_input_layout(in, nullptr, nullptr, result) == S_OK);
    require(!result.attribute_count && !result.binding_count);
    std::cout << "PASS DDI input layout: sparse slots/registers, instance divisor zero, bounds, transactional failure, engine call\n";
}
