// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// engine-ddi: graphics state objects (D3-D14: element layouts, blend, depth-stencil and rasterizer states) and the
// graphics state and draws of a command list (L2, L3, L24-L28, L32, L34, L36, L38, L40, L42, L44-L48).
//
// The state objects keep the API form of their description; CreatePipelineState (pipelines.cpp) reads them. An
// element layout keeps the DDI elements, because their semantics come from the vertex program's rebuilt input
// signature, which only the pipeline sees. The list slots go to the engine one to one: the DDI and API layouts and
// enums they pass are equal (static_asserts below). They are installed in the graphics table only; the compute
// table keeps the fail-safe that rejects them.
#include "internal.h"
#include "entry.h"
#include "markers.h"
#include "replay.h"
#include <cstring>

namespace engine_ddi {

static_assert(D3D12DDI_BLEND_ZERO == static_cast<int>(D3D12_BLEND_ZERO) &&
                  D3D12DDI_BLEND_SRC_ALPHASAT == static_cast<int>(D3D12_BLEND_SRC_ALPHA_SAT) &&
                  D3D12DDI_BLEND_BLEND_FACTOR == static_cast<int>(D3D12_BLEND_BLEND_FACTOR) &&
                  D3D12DDI_BLEND_INV_SRC1_ALPHA == static_cast<int>(D3D12_BLEND_INV_SRC1_ALPHA) &&
                  D3D12DDI_BLEND_ALPHA_FACTOR == static_cast<int>(D3D12_BLEND_ALPHA_FACTOR) &&
                  D3D12DDI_BLEND_INV_ALPHA_FACTOR == static_cast<int>(D3D12_BLEND_INV_ALPHA_FACTOR),
              "blend factors");
static_assert(D3D12DDI_BLEND_OP_ADD == static_cast<int>(D3D12_BLEND_OP_ADD) &&
                  D3D12DDI_BLEND_OP_MAX == static_cast<int>(D3D12_BLEND_OP_MAX), "blend operations");
static_assert(D3D12DDI_LOGIC_OP_CLEAR == static_cast<int>(D3D12_LOGIC_OP_CLEAR) &&
                  D3D12DDI_LOGIC_OP_OR_INVERTED == static_cast<int>(D3D12_LOGIC_OP_OR_INVERTED), "logic operations");
static_assert(D3D12DDI_COLOR_WRITE_ENABLE_ALL == static_cast<int>(D3D12_COLOR_WRITE_ENABLE_ALL), "write masks");
static_assert(D3D12DDI_DEPTH_WRITE_MASK_ALL == static_cast<int>(D3D12_DEPTH_WRITE_MASK_ALL), "depth write mask");
static_assert(D3D12DDI_COMPARISON_FUNC_NEVER == static_cast<int>(D3D12_COMPARISON_FUNC_NEVER) &&
                  D3D12DDI_COMPARISON_FUNC_ALWAYS == static_cast<int>(D3D12_COMPARISON_FUNC_ALWAYS), "comparisons");
static_assert(D3D12DDI_STENCIL_OP_KEEP == static_cast<int>(D3D12_STENCIL_OP_KEEP) &&
                  D3D12DDI_STENCIL_OP_DECR == static_cast<int>(D3D12_STENCIL_OP_DECR), "stencil operations");
static_assert(D3D12DDI_FILL_MODE_WIREFRAME == static_cast<int>(D3D12_FILL_MODE_WIREFRAME) &&
                  D3D12DDI_FILL_MODE_SOLID == static_cast<int>(D3D12_FILL_MODE_SOLID) &&
                  D3D12DDI_CULL_MODE_NONE == static_cast<int>(D3D12_CULL_MODE_NONE) &&
                  D3D12DDI_CULL_MODE_BACK == static_cast<int>(D3D12_CULL_MODE_BACK) &&
                  D3D12DDI_CONSERVATIVE_RASTERIZATION_MODE_ON == static_cast<int>(D3D12_CONSERVATIVE_RASTERIZATION_MODE_ON),
              "rasterizer enums");
static_assert(D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST == static_cast<int>(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST) &&
                  D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ == static_cast<int>(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ) &&
                  D3D12DDI_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST ==
                      static_cast<int>(D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST),
              "primitive topologies");
static_assert(sizeof(D3D12DDI_VIEWPORT) == sizeof(D3D12_VIEWPORT) && sizeof(D3D12DDI_RECT) == sizeof(D3D12_RECT),
              "viewports and scissor rectangles");
static_assert(sizeof(D3D12DDI_VERTEX_BUFFER_VIEW) == sizeof(D3D12_VERTEX_BUFFER_VIEW) &&
                  offsetof(D3D12DDI_VERTEX_BUFFER_VIEW, StrideInBytes) == offsetof(D3D12_VERTEX_BUFFER_VIEW, StrideInBytes) &&
                  sizeof(D3D12DDI_INDEX_BUFFER_VIEW) == sizeof(D3D12_INDEX_BUFFER_VIEW) &&
                  offsetof(D3D12DDI_INDEX_BUFFER_VIEW, Format) == offsetof(D3D12_INDEX_BUFFER_VIEW, Format) &&
                  sizeof(D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW) == sizeof(D3D12_STREAM_OUTPUT_BUFFER_VIEW) &&
                  offsetof(D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW, BufferFilledSizeLocation) ==
                      offsetof(D3D12_STREAM_OUTPUT_BUFFER_VIEW, BufferFilledSizeLocation),
              "buffer views");

namespace {
// ---- State objects ------------------------------------------------------------------------------------------------
bool valid_library_reference(DeviceContext* c, const D3D12DDI_LIBRARY_REFERENCE_0010& reference) noexcept {
    if (!reference.hLibrary.pDrvPrivate) return true;
    const auto* library = record_of<PipelineLibraryRecord>(reference.hLibrary.pDrvPrivate, Tag::PipelineLibrary, c);
    return library && library->h.engine && !(library->h.flags & kRecordInvalid);
}

// Every create constructs its record first, marked invalid, so that the destroy is valid whatever happens; it
// clears the mark only when the description was taken.

SIZE_T APIENTRY calc_element_layout(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATEELEMENTLAYOUT_0010* args) {
    return sizeof(ElementLayoutRecord) +
           ((args && args->NumElements <= D3D12_IA_VERTEX_INPUT_STRUCTURE_ELEMENT_COUNT)
                ? SIZE_T{args->NumElements} * sizeof(D3D12DDIARG_INPUT_ELEMENT_DESC)
                : 0);
}

void APIENTRY create_element_layout(D3D12DDI_HDEVICE device, const D3D12DDIARG_CREATEELEMENTLAYOUT_0010* args,
                                    D3D12DDI_HELEMENTLAYOUT h) {
    DeviceContext* c = resolve(device);
    if (!c) return;
    if (!h.pDrvPrivate) {
        c->report(E_INVALIDARG);
        return;
    }
    auto* r = new (h.pDrvPrivate) ElementLayoutRecord{{Tag::ElementLayout, kRecordInvalid, nullptr, c}, 0, 0};
    if (!args || args->NumElements > D3D12_IA_VERTEX_INPUT_STRUCTURE_ELEMENT_COUNT ||
        (args->NumElements && !args->pVertexElements)) {
        c->report(E_INVALIDARG);
        return;
    }
    if (!valid_library_reference(c, args->LibraryReference)) {
        c->report(E_INVALIDARG);
        return;
    }
    if (args->NumElements)
        std::memcpy(r->elements(), args->pVertexElements, SIZE_T{args->NumElements} * sizeof(D3D12DDIARG_INPUT_ELEMENT_DESC));
    r->count = args->NumElements;
    r->h.flags = 0;
}

void APIENTRY destroy_element_layout(D3D12DDI_HDEVICE device, D3D12DDI_HELEMENTLAYOUT h) {
    DeviceContext* c = resolve(device);
    if (!c) return;
    auto* r = record_of<ElementLayoutRecord>(h.pDrvPrivate, Tag::ElementLayout, c);
    if (!r) {
        c->report(E_INVALIDARG);
        return;
    }
    poison(r->h);
}

SIZE_T APIENTRY calc_blend(D3D12DDI_HDEVICE, const D3D12DDI_BLEND_DESC_0010*) { return sizeof(BlendStateRecord); }

void APIENTRY create_blend(D3D12DDI_HDEVICE device, const D3D12DDI_BLEND_DESC_0010* in, D3D12DDI_HBLENDSTATE h) {
    DeviceContext* c = resolve(device);
    if (!c) return;
    if (!h.pDrvPrivate) {
        c->report(E_INVALIDARG);
        return;
    }
    auto* r = new (h.pDrvPrivate) BlendStateRecord{{Tag::StateBlend, kRecordInvalid, nullptr, c}, {}};
    if (!in) {
        c->report(E_INVALIDARG);
        return;
    }
    if (!valid_library_reference(c, in->LibraryReference)) {
        c->report(E_INVALIDARG);
        return;
    }
    D3D12_BLEND_DESC& d = r->desc;
    d.AlphaToCoverageEnable = in->AlphaToCoverageEnable;
    d.IndependentBlendEnable = in->IndependentBlendEnable;
    // Field by field into the zeroed record, not from a braced temporary: RenderTargetWriteMask is one byte and
    // three bytes of padding follow it, and the whole structure is copied into the pipeline's subobject stream
    // later. A temporary's padding is not zero, and a trivially copyable assignment takes padding along, so a
    // braced temporary here made two pipelines of one payload ship different bytes to the engine.
    for (UINT i = 0; i < D3D12DDI_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
        const D3D12DDI_RENDER_TARGET_BLEND_DESC& s = in->RenderTarget[i];
        D3D12_RENDER_TARGET_BLEND_DESC& t = d.RenderTarget[i];
        t.BlendEnable = s.BlendEnable;
        t.LogicOpEnable = s.LogicOpEnable;
        t.SrcBlend = static_cast<D3D12_BLEND>(s.SrcBlend);
        t.DestBlend = static_cast<D3D12_BLEND>(s.DestBlend);
        t.BlendOp = static_cast<D3D12_BLEND_OP>(s.BlendOp);
        t.SrcBlendAlpha = static_cast<D3D12_BLEND>(s.SrcBlendAlpha);
        t.DestBlendAlpha = static_cast<D3D12_BLEND>(s.DestBlendAlpha);
        t.BlendOpAlpha = static_cast<D3D12_BLEND_OP>(s.BlendOpAlpha);
        t.LogicOp = static_cast<D3D12_LOGIC_OP>(s.LogicOp);
        t.RenderTargetWriteMask = s.RenderTargetWriteMask;
    }
    r->h.flags = 0;
}

void APIENTRY destroy_blend(D3D12DDI_HDEVICE device, D3D12DDI_HBLENDSTATE h) {
    DeviceContext* c = resolve(device);
    if (!c) return;
    auto* r = record_of<BlendStateRecord>(h.pDrvPrivate, Tag::StateBlend, c);
    if (!r) {
        c->report(E_INVALIDARG);
        return;
    }
    poison(r->h);
}

// A face whose FrontEnable/BackEnable is FALSE leaves the stencil untouched: KEEP everywhere, test ALWAYS. The D3D12
// API has no such flags; that the runtime sets both whenever StencilEnable is set is an INFERENCE, not measured.
D3D12_DEPTH_STENCILOP_DESC stencil_face(BOOL enabled, const D3D12DDI_DEPTH_STENCILOP_DESC& s) noexcept {
    if (!enabled) return {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS};
    return {static_cast<D3D12_STENCIL_OP>(s.StencilFailOp), static_cast<D3D12_STENCIL_OP>(s.StencilDepthFailOp),
            static_cast<D3D12_STENCIL_OP>(s.StencilPassOp), static_cast<D3D12_COMPARISON_FUNC>(s.StencilFunc)};
}

SIZE_T APIENTRY calc_depth_stencil(D3D12DDI_HDEVICE, const D3D12DDI_DEPTH_STENCIL_DESC_0025*) {
    return sizeof(DepthStencilStateRecord);
}

void APIENTRY create_depth_stencil(D3D12DDI_HDEVICE device, const D3D12DDI_DEPTH_STENCIL_DESC_0025* in,
                                   D3D12DDI_HDEPTHSTENCILSTATE h) {
    DeviceContext* c = resolve(device);
    if (!c) return;
    if (!h.pDrvPrivate) {
        c->report(E_INVALIDARG);
        return;
    }
    auto* r = new (h.pDrvPrivate) DepthStencilStateRecord{{Tag::StateDepth, kRecordInvalid, nullptr, c}, {}, FALSE};
    if (!in) {
        c->report(E_INVALIDARG);
        return;
    }
    if (!valid_library_reference(c, in->LibraryReference)) {
        c->report(E_INVALIDARG);
        return;
    }
    D3D12_DEPTH_STENCIL_DESC& d = r->desc;
    d.DepthEnable = in->DepthEnable;
    d.DepthWriteMask = static_cast<D3D12_DEPTH_WRITE_MASK>(in->DepthWriteMask);
    d.DepthFunc = static_cast<D3D12_COMPARISON_FUNC>(in->DepthFunc);
    d.StencilEnable = in->StencilEnable;
    d.StencilReadMask = in->StencilReadMask;
    d.StencilWriteMask = in->StencilWriteMask;
    d.FrontFace = stencil_face(in->FrontEnable, in->FrontFace);
    d.BackFace = stencil_face(in->BackEnable, in->BackFace);
    r->depth_bounds = in->DepthBoundsTestEnable;
    r->h.flags = 0;
}

void APIENTRY destroy_depth_stencil(D3D12DDI_HDEVICE device, D3D12DDI_HDEPTHSTENCILSTATE h) {
    DeviceContext* c = resolve(device);
    if (!c) return;
    auto* r = record_of<DepthStencilStateRecord>(h.pDrvPrivate, Tag::StateDepth, c);
    if (!r) {
        c->report(E_INVALIDARG);
        return;
    }
    poison(r->h);
}

SIZE_T APIENTRY calc_rasterizer(D3D12DDI_HDEVICE, const D3D12DDI_RASTERIZER_DESC_0010*) {
    return sizeof(RasterizerStateRecord);
}

// ScissorEnable has no API form: D3D12 always tests the scissor rectangles, and the runtime is taken to pass TRUE
// (INFERENCE, not measured). The flag is not read.
void APIENTRY create_rasterizer(D3D12DDI_HDEVICE device, const D3D12DDI_RASTERIZER_DESC_0010* in,
                                D3D12DDI_HRASTERIZERSTATE h) {
    DeviceContext* c = resolve(device);
    if (!c) return;
    if (!h.pDrvPrivate) {
        c->report(E_INVALIDARG);
        return;
    }
    auto* r = new (h.pDrvPrivate) RasterizerStateRecord{{Tag::StateRaster, kRecordInvalid, nullptr, c}, {}};
    if (!in) {
        c->report(E_INVALIDARG);
        return;
    }
    if (!valid_library_reference(c, in->LibraryReference)) {
        c->report(E_INVALIDARG);
        return;
    }
    r->desc = {static_cast<D3D12_FILL_MODE>(in->FillMode),
               static_cast<D3D12_CULL_MODE>(in->CullMode),
               in->FrontCounterClockwise,
               in->DepthBias,
               in->DepthBiasClamp,
               in->SlopeScaledDepthBias,
               in->DepthClipEnable,
               in->MultisampleEnable,
               in->AntialiasedLineEnable,
               in->ForcedSampleCount,
               static_cast<D3D12_CONSERVATIVE_RASTERIZATION_MODE>(in->ConservativeRasterizationMode)};
    r->h.flags = 0;
}

void APIENTRY destroy_rasterizer(D3D12DDI_HDEVICE device, D3D12DDI_HRASTERIZERSTATE h) {
    DeviceContext* c = resolve(device);
    if (!c) return;
    auto* r = record_of<RasterizerStateRecord>(h.pDrvPrivate, Tag::StateRaster, c);
    if (!r) {
        c->report(E_INVALIDARG);
        return;
    }
    poison(r->h);
}

#if defined(D3D12DDI_BUILD_VERSION_0119)
SIZE_T APIENTRY calc_depth_modern(D3D12DDI_HDEVICE, const D3D12DDI_DEPTH_STENCIL_DESC_0095*) {
    return sizeof(DepthStencilStateRecord);
}
void APIENTRY create_depth_modern(D3D12DDI_HDEVICE device, const D3D12DDI_DEPTH_STENCIL_DESC_0095* in,
                                  D3D12DDI_HDEPTHSTENCILSTATE h) {
    DeviceContext* c = resolve(device);
    if (!c) return;
    if (!h.pDrvPrivate) { c->report(E_INVALIDARG); return; }
    auto* r = new (h.pDrvPrivate) DepthStencilStateRecord{{Tag::StateDepth, kRecordInvalid, nullptr, c}, {}, FALSE};
    if (!in || !valid_library_reference(c, in->LibraryReference)) { c->report(E_INVALIDARG); return; }
    auto& d = r->modern;
    d.DepthEnable = in->DepthEnable;
    d.DepthWriteMask = static_cast<D3D12_DEPTH_WRITE_MASK>(in->DepthWriteMask);
    d.DepthFunc = static_cast<D3D12_COMPARISON_FUNC>(in->DepthFunc);
    d.StencilEnable = in->StencilEnable;
    const auto face = [](D3D12_DEPTH_STENCILOP_DESC1& dst, BOOL enabled,
                         const D3D12DDI_DEPTH_STENCILOP_DESC& src, UINT8 read, UINT8 write) {
        const auto ops = stencil_face(enabled, src);
        dst.StencilFailOp = ops.StencilFailOp; dst.StencilDepthFailOp = ops.StencilDepthFailOp;
        dst.StencilPassOp = ops.StencilPassOp; dst.StencilFunc = ops.StencilFunc;
        dst.StencilReadMask = read; dst.StencilWriteMask = enabled ? write : 0;
    };
    face(d.FrontFace, in->FrontEnable, in->FrontFace, in->FrontFaceStencilReadMask, in->FrontFaceStencilWriteMask);
    face(d.BackFace, in->BackEnable, in->BackFace, in->BackFaceStencilReadMask, in->BackFaceStencilWriteMask);
    d.DepthBoundsTestEnable = in->DepthBoundsTestEnable;
    r->use_modern = true; r->h.flags = 0;
}
template<class T> SIZE_T APIENTRY calc_raster_modern(D3D12DDI_HDEVICE, const T*) {
    return sizeof(RasterizerStateRecord);
}
template<class T> void APIENTRY create_raster_modern(D3D12DDI_HDEVICE device, const T* in,
                                                   D3D12DDI_HRASTERIZERSTATE h) {
    DeviceContext* c = resolve(device);
    if (!c) return;
    if (!h.pDrvPrivate) { c->report(E_INVALIDARG); return; }
    auto* r = new (h.pDrvPrivate) RasterizerStateRecord{{Tag::StateRaster, kRecordInvalid, nullptr, c}, {}};
    if (!in || !valid_library_reference(c, in->LibraryReference)) { c->report(E_INVALIDARG); return; }
    auto& d = r->modern;
    d.FillMode = static_cast<D3D12_FILL_MODE>(in->FillMode); d.CullMode = static_cast<D3D12_CULL_MODE>(in->CullMode);
    d.FrontCounterClockwise = in->FrontCounterClockwise; d.DepthBias = in->DepthBias;
    d.DepthBiasClamp = in->DepthBiasClamp; d.SlopeScaledDepthBias = in->SlopeScaledDepthBias;
    d.DepthClipEnable = in->DepthClipEnable; d.ForcedSampleCount = in->ForcedSampleCount;
    d.ConservativeRaster = static_cast<D3D12_CONSERVATIVE_RASTERIZATION_MODE>(in->ConservativeRasterizationMode);
    if constexpr (std::is_same_v<T, D3D12DDI_RASTERIZER_DESC_0099>)
        d.LineRasterizationMode = in->MultisampleEnable ? D3D12_LINE_RASTERIZATION_MODE_QUADRILATERAL_WIDE :
            in->AntialiasedLineEnable ? D3D12_LINE_RASTERIZATION_MODE_ALPHA_ANTIALIASED : D3D12_LINE_RASTERIZATION_MODE_ALIASED;
    else d.LineRasterizationMode = static_cast<D3D12_LINE_RASTERIZATION_MODE>(in->LineRasterizationMode);
    r->use_modern = true; r->h.flags = 0;
}

void APIENTRY set_stencil_modern(D3D12DDI_HCOMMANDLIST h, UINT front, UINT back) {
    if (auto* l = list_of(h, "OmSetFrontAndBackStencilRef"))
        if (auto* engine = list_as<ID3D12GraphicsCommandList8>(l))
            record(l, [=](ID3D12GraphicsCommandList*) { engine->OMSetFrontAndBackStencilRef(front, back); engine->Release(); });
}
void APIENTRY set_bias_modern(D3D12DDI_HCOMMANDLIST h, FLOAT bias, FLOAT clamp, FLOAT slope) {
    if (auto* l = list_of(h, "RSSetDepthBias"))
        if (auto* engine = list_as<ID3D12GraphicsCommandList9>(l))
            record(l, [=](ID3D12GraphicsCommandList*) { engine->RSSetDepthBias(bias, clamp, slope); engine->Release(); });
}
void APIENTRY set_strip_modern(D3D12DDI_HCOMMANDLIST h, D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE value) {
    if (auto* l = list_of(h, "IASetIndexBufferStripCutValue"))
        if (auto* engine = list_as<ID3D12GraphicsCommandList9>(l))
            record(l, [=](ID3D12GraphicsCommandList*) {
                engine->IASetIndexBufferStripCutValue(static_cast<D3D12_INDEX_BUFFER_STRIP_CUT_VALUE>(value));
                engine->Release();
            });
}
#endif

// ---- Command-list slots (graphics table) --------------------------------------------------------------------------
void invalid(CommandListRecord* l) noexcept { l->h.device->report_list(l->rt, E_INVALIDARG); }

using List = ID3D12GraphicsCommandList;

// The engine call of each value-only slot, made by one function per slot: the slot below and its direct entry (further
// down) record the same lambda type, so an entry replays alike whichever of the two wrote it.
auto draw_instanced_op(UINT vertices, UINT instances, UINT first_vertex, UINT first_instance) noexcept {
    return [=](List* e) { e->DrawInstanced(vertices, instances, first_vertex, first_instance); };
}
auto draw_indexed_instanced_op(UINT indices, UINT instances, UINT first_index, INT base_vertex,
                               UINT first_instance) noexcept {
    return [=](List* e) { e->DrawIndexedInstanced(indices, instances, first_index, base_vertex, first_instance); };
}
auto ia_set_topology_op(D3D12DDI_PRIMITIVE_TOPOLOGY topology) noexcept {
    return [=](List* e) { e->IASetPrimitiveTopology(static_cast<D3D12_PRIMITIVE_TOPOLOGY>(topology)); };
}
auto rs_set_viewports_op(UINT count) noexcept {
    return [=](List* e, const D3D12_VIEWPORT* v) { e->RSSetViewports(count, v); };
}
auto rs_set_scissor_rects_op(UINT count) noexcept {
    return [=](List* e, const D3D12DDI_RECT* r) { e->RSSetScissorRects(count, r); };
}
auto om_set_blend_factor_op() noexcept {
    return [](List* e, const FLOAT* f) { e->OMSetBlendFactor(f); };
}
auto om_set_stencil_ref_op(UINT ref) noexcept {
    return [=](List* e) { e->OMSetStencilRef(ref); };
}
auto set_graphics_root_signature_op(ID3D12RootSignature* signature) noexcept {
    return [=](List* e) { e->SetGraphicsRootSignature(signature); };
}
auto set_compute_root_signature_op(ID3D12RootSignature* signature) noexcept {
    return [=](List* e) { e->SetComputeRootSignature(signature); };
}
auto set_graphics_root_table_op(UINT index, D3D12DDI_GPU_DESCRIPTOR_HANDLE base) noexcept {
    const D3D12_GPU_DESCRIPTOR_HANDLE handle{base.ptr};
    return [=](List* e) { e->SetGraphicsRootDescriptorTable(index, handle); };
}
auto set_graphics_root_constant_op(UINT index, UINT data, UINT offset) noexcept {
    return [=](List* e) { e->SetGraphicsRoot32BitConstant(index, data, offset); };
}
auto set_graphics_root_constants_op(UINT index, UINT count, UINT offset) noexcept {
    return [=](List* e, const UINT* d) { e->SetGraphicsRoot32BitConstants(index, count, d, offset); };
}
auto set_graphics_root_cbv_op(UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va) noexcept {
    return [=](List* e) { e->SetGraphicsRootConstantBufferView(index, va); };
}
auto set_graphics_root_srv_op(UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va) noexcept {
    return [=](List* e) { e->SetGraphicsRootShaderResourceView(index, va); };
}
auto set_graphics_root_uav_op(UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va) noexcept {
    return [=](List* e) { e->SetGraphicsRootUnorderedAccessView(index, va); };
}
auto ia_set_index_buffer_op() noexcept {
    return [](List* e, const D3D12_INDEX_BUFFER_VIEW* v) { e->IASetIndexBuffer(v); };
}
auto ia_set_vertex_buffers_op(UINT start, UINT count) noexcept {
    return [=](List* e, const D3D12_VERTEX_BUFFER_VIEW* v) { e->IASetVertexBuffers(start, count, v); };
}
auto dispatch_op(UINT x, UINT y, UINT z) noexcept {
    return [=](List* e) { e->Dispatch(x, y, z); };
}
auto set_compute_root_table_op(UINT index, D3D12DDI_GPU_DESCRIPTOR_HANDLE base) noexcept {
    const D3D12_GPU_DESCRIPTOR_HANDLE handle{base.ptr};
    return [=](List* e) { e->SetComputeRootDescriptorTable(index, handle); };
}
auto set_compute_root_constant_op(UINT index, UINT data, UINT offset) noexcept {
    return [=](List* e) { e->SetComputeRoot32BitConstant(index, data, offset); };
}
auto set_compute_root_constants_op(UINT index, UINT count, UINT offset) noexcept {
    return [=](List* e, const UINT* d) { e->SetComputeRoot32BitConstants(index, count, d, offset); };
}
auto set_compute_root_cbv_op(UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va) noexcept {
    return [=](List* e) { e->SetComputeRootConstantBufferView(index, va); };
}
auto set_compute_root_srv_op(UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va) noexcept {
    return [=](List* e) { e->SetComputeRootShaderResourceView(index, va); };
}
auto set_compute_root_uav_op(UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va) noexcept {
    return [=](List* e) { e->SetComputeRootUnorderedAccessView(index, va); };
}
// The arguments the slots refuse (reported as E_INVALIDARG); the direct entry leaves them to the slot.
bool viewport_count_ok(UINT count, const void* data) noexcept {
    return count <= D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE && (!count || data);
}
bool vertex_slots_ok(UINT start, UINT count) noexcept {
    return start < D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT && count <= D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT - start;
}

void APIENTRY draw_instanced(D3D12DDI_HCOMMANDLIST hlist, UINT vertices, UINT instances, UINT first_vertex,
                             UINT first_instance) {
    if (CommandListRecord* l = list_of(hlist, "DrawInstanced")) {
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
        if (l->h.device->null_draw_ceiling) return;
#endif
        markers_before_gpu_op(l);
        record(l, draw_instanced_op(vertices, instances, first_vertex, first_instance));
    }
}

void APIENTRY draw_indexed_instanced(D3D12DDI_HCOMMANDLIST hlist, UINT indices, UINT instances, UINT first_index,
                                     INT base_vertex, UINT first_instance) {
    if (CommandListRecord* l = list_of(hlist, "DrawIndexedInstanced")) {
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
        if (l->h.device->null_draw_ceiling) return;
#endif
        markers_before_gpu_op(l);
        record(l, draw_indexed_instanced_op(indices, instances, first_index, base_vertex, first_instance));
    }
}

void APIENTRY ia_set_topology(D3D12DDI_HCOMMANDLIST hlist, D3D12DDI_PRIMITIVE_TOPOLOGY topology) {
    if (CommandListRecord* l = list_of(hlist, "IaSetTopology")) record<false>(l, ia_set_topology_op(topology));
}

void APIENTRY rs_set_viewports(D3D12DDI_HCOMMANDLIST hlist, UINT count, const D3D12DDI_VIEWPORT* viewports) {
    CommandListRecord* l = list_of(hlist, "RsSetViewports");
    if (!l) return;
    if (!viewport_count_ok(count, viewports)) return invalid(l);
    record<false>(l, rs_set_viewports_op(count), in(reinterpret_cast<const D3D12_VIEWPORT*>(viewports), count));
}

void APIENTRY rs_set_scissor_rects(D3D12DDI_HCOMMANDLIST hlist, UINT count, const D3D12DDI_RECT* rects) {
    CommandListRecord* l = list_of(hlist, "RsSetScissorRects");
    if (!l) return;
    if (!viewport_count_ok(count, rects)) return invalid(l);
    record<false>(l, rs_set_scissor_rects_op(count), in(rects, count));
}

// A null factor sets the default (1, 1, 1, 1); otherwise the engine reads four floats.
void APIENTRY om_set_blend_factor(D3D12DDI_HCOMMANDLIST hlist, const FLOAT factor[4]) {
    if (CommandListRecord* l = list_of(hlist, "OmSetBlendFactor"))
        record<false>(l, om_set_blend_factor_op(), in(factor, factor ? 4 : 0));
}

void APIENTRY om_set_stencil_ref(D3D12DDI_HCOMMANDLIST hlist, UINT ref) {
    if (CommandListRecord* l = list_of(hlist, "OmSetStencilRef")) record<false>(l, om_set_stencil_ref_op(ref));
}

void APIENTRY set_graphics_root_signature(D3D12DDI_HCOMMANDLIST hlist, D3D12DDI_HROOTSIGNATURE h) {
    CommandListRecord* l = list_of(hlist, "SetGraphicsRootSignature");
    if (!l) return;
    auto* r = record_of<RootSignatureRecord>(h.pDrvPrivate, Tag::RootSignature, l->h.device);
    if (h.pDrvPrivate && !r) return invalid(l);
    ID3D12RootSignature* signature = r ? static_cast<ID3D12RootSignature*>(r->h.engine) : nullptr;
    l->root_signatures[1] = r ? h.pDrvPrivate : nullptr;
    record<false>(l, set_graphics_root_signature_op(signature));
}

void APIENTRY set_graphics_root_table(D3D12DDI_HCOMMANDLIST hlist, UINT index, D3D12DDI_GPU_DESCRIPTOR_HANDLE base) {
    if (CommandListRecord* l = list_of(hlist, "SetGraphicsRootDescriptorTable"))
        record<false>(l, set_graphics_root_table_op(index, base));
}

void APIENTRY set_graphics_root_constant(D3D12DDI_HCOMMANDLIST hlist, UINT index, UINT data, UINT offset) {
    if (CommandListRecord* l = list_of(hlist, "SetGraphicsRoot32BitConstant"))
        record<false>(l, set_graphics_root_constant_op(index, data, offset));
}

void APIENTRY set_graphics_root_constants(D3D12DDI_HCOMMANDLIST hlist, UINT index, UINT count, const void* data,
                                          UINT offset) {
    CommandListRecord* l = list_of(hlist, "SetGraphicsRoot32BitConstants");
    if (!l) return;
    if (count && !data) return invalid(l);
    record<false>(l, set_graphics_root_constants_op(index, count, offset), in(static_cast<const UINT*>(data), count));
}

void APIENTRY set_graphics_root_cbv(D3D12DDI_HCOMMANDLIST hlist, UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
    if (CommandListRecord* l = list_of(hlist, "SetGraphicsRootConstantBufferView"))
        record<false>(l, set_graphics_root_cbv_op(index, va));
}

void APIENTRY set_graphics_root_srv(D3D12DDI_HCOMMANDLIST hlist, UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
    if (CommandListRecord* l = list_of(hlist, "SetGraphicsRootShaderResourceView"))
        record<false>(l, set_graphics_root_srv_op(index, va));
}

void APIENTRY set_graphics_root_uav(D3D12DDI_HCOMMANDLIST hlist, UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
    if (CommandListRecord* l = list_of(hlist, "SetGraphicsRootUnorderedAccessView"))
        record<false>(l, set_graphics_root_uav_op(index, va));
}

void APIENTRY ia_set_index_buffer(D3D12DDI_HCOMMANDLIST hlist, const D3D12DDI_INDEX_BUFFER_VIEW* view) {
    if (CommandListRecord* l = list_of(hlist, "IASetIndexBuffer"))
        record<false>(l, ia_set_index_buffer_op(),
                      in(reinterpret_cast<const D3D12_INDEX_BUFFER_VIEW*>(view), view ? 1 : 0));
}

void APIENTRY ia_set_vertex_buffers(D3D12DDI_HCOMMANDLIST hlist, UINT start, UINT count,
                                    const D3D12DDI_VERTEX_BUFFER_VIEW* views) {
    CommandListRecord* l = list_of(hlist, "IASetVertexBuffers");
    if (!l) return;
    if (!vertex_slots_ok(start, count)) return invalid(l);
    record<false>(l, ia_set_vertex_buffers_op(start, count),
                  in(reinterpret_cast<const D3D12_VERTEX_BUFFER_VIEW*>(views), views ? count : 0));
}

void APIENTRY so_set_targets(D3D12DDI_HCOMMANDLIST hlist, UINT start, UINT count,
                             const D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW* views) {
    CommandListRecord* l = list_of(hlist, "SOSetTargets");
    if (!l) return;
    if (start >= D3D12_SO_BUFFER_SLOT_COUNT || count > D3D12_SO_BUFFER_SLOT_COUNT - start) return invalid(l);
    // No views unbinds the slots. The engine reads the array without checking it, so it gets empty views.
    const D3D12_STREAM_OUTPUT_BUFFER_VIEW none[D3D12_SO_BUFFER_SLOT_COUNT]{};
    record(l, [=](List* e, const D3D12_STREAM_OUTPUT_BUFFER_VIEW* v) { e->SOSetTargets(start, count, v); },
           in(views ? reinterpret_cast<const D3D12_STREAM_OUTPUT_BUFFER_VIEW*>(views) : none, count));
}

// The engine reads the descriptors behind the handles at this call: a deferred call gets copies of them (Snap).
void APIENTRY om_set_render_targets(D3D12DDI_HCOMMANDLIST hlist, UINT count, const D3D12DDI_CPU_DESCRIPTOR_HANDLE* rtvs,
                                    BOOL single_range, const D3D12DDI_CPU_DESCRIPTOR_HANDLE* dsv) {
    CommandListRecord* l = list_of(hlist, "OMSetRenderTargets");
    if (!l) return;
    if (count > D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT || (count && !rtvs)) return invalid(l);
    record(l,
           [=](List* e, const D3D12_CPU_DESCRIPTOR_HANDLE* r, const D3D12_CPU_DESCRIPTOR_HANDLE* d) {
               e->OMSetRenderTargets(count, r, single_range, d);
           },
           Snap{reinterpret_cast<const D3D12_CPU_DESCRIPTOR_HANDLE*>(rtvs), count, D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
                single_range},
           Snap{reinterpret_cast<const D3D12_CPU_DESCRIPTOR_HANDLE*>(dsv), dsv ? 1u : 0u, D3D12_DESCRIPTOR_HEAP_TYPE_DSV,
                FALSE});
}

// ---- Direct entries (engine-ddi.h, "Entry path") ----------------------------------------------------------------------
// Each is the table's typed entry for its slot once installed (install_direct_list): it counts and times the call
// when the statistics are on (entry.h), and in an arm with the direct entry (the default) writes the slot's ring entry
// itself (record_direct); otherwise, or when record_direct declines, it calls the typed fallback slot as the table
// held it before (the shell's entry, or in the harness the slot itself), which then validates, reports and records as
// without it. Parameterised per <Table, TableIndex> so each DDI layout (0092..0114) and table index (graphics 0,
// compute 1) keeps its own typed fallback without casting or reinterpreting API handles.
template <class Fn> struct DirectFirstArg;
template <class R, class H, class... A> struct DirectFirstArg<R(APIENTRY*)(H, A...)> {
    using type = H;
};
template <class Fn> struct DirectSecondArg;
template <class R, class H1, class H2, class... A> struct DirectSecondArg<R(APIENTRY*)(H1, H2, A...)> {
    using type = H2;
};
template <class Fn> struct DirectThirdArg;
template <class R, class H1, class H2, class H3, class... A> struct DirectThirdArg<R(APIENTRY*)(H1, H2, H3, A...)> {
    using type = H3;
};

inline D3D12DDI_HCOMMANDLIST to_driver_list(D3D12DDI_HCOMMANDLIST h) noexcept { return h; }
inline D3D12DDI_HROOTSIGNATURE to_driver_root_signature(D3D12DDI_HROOTSIGNATURE h) noexcept { return h; }
inline D3D12DDI_HPIPELINESTATE to_driver_pipeline_state(D3D12DDI_HPIPELINESTATE h) noexcept { return h; }
#if defined(D3D12DDI_BUILD_VERSION_0119)
inline D3D12DDI_HCOMMANDLIST to_driver_list(D3D12DDI_API_HCOMMANDLIST h) noexcept {
    return h.pDrvPrivate ? GetDriverCommandListHandle(h) : D3D12DDI_HCOMMANDLIST{};
}
inline D3D12DDI_HROOTSIGNATURE to_driver_root_signature(D3D12DDI_API_HROOTSIGNATURE h) noexcept {
    return h.pDrvPrivate ? GetDriverRootSignatureHandle(h) : D3D12DDI_HROOTSIGNATURE{};
}
inline D3D12DDI_HPIPELINESTATE to_driver_pipeline_state(D3D12DDI_API_HPIPELINESTATE h) noexcept {
    return h.pDrvPrivate ? GetDriverPipelineStateHandle(h) : D3D12DDI_HPIPELINESTATE{};
}
#endif
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
inline bool null_draw_drop(D3D12DDI_HCOMMANDLIST h) noexcept {
    const auto* l = record_of<CommandListRecord>(h.pDrvPrivate, Tag::CommandList);
    return l && !l->marker_flags && l->h.device->direct.load(std::memory_order_relaxed) &&
           l->h.device->null_draw_ceiling;
}
#endif

// Verified pure-CPU, zero-FP graphics state setters (installed on kGraphicsListTable = 0 only; eligible for
// inline zero-scope direct execution via record_direct_pure).
#define ENGINE_DDI_DIRECT_GRAPHICS_PURE_SLOTS(X)                                                                       \
    X(pfnIaSetTopology, ia_set_topology)                                                                               \
    X(pfnRsSetScissorRects, rs_set_scissor_rects)                                                                      \
    X(pfnOmSetBlendFactor, om_set_blend_factor)                                                                        \
    X(pfnOmSetStencilRef, om_set_stencil_ref)                                                                          \
    X(pfnSetGraphicsRootSignature, set_graphics_root_signature)                                                        \
    X(pfnSetGraphicsRootDescriptorTable, set_graphics_root_table)                                                      \
    X(pfnSetGraphicsRoot32BitConstant, set_graphics_root_constant)                                                     \
    X(pfnSetGraphicsRoot32BitConstants, set_graphics_root_constants)                                                   \
    X(pfnSetGraphicsRootConstantBufferView, set_graphics_root_cbv)                                                     \
    X(pfnSetGraphicsRootShaderResourceView, set_graphics_root_srv)                                                     \
    X(pfnSetGraphicsRootUnorderedAccessView, set_graphics_root_uav)                                                    \
    X(pfnIASetIndexBuffer, ia_set_index_buffer)                                                                        \
    X(pfnIASetVertexBuffers, ia_set_vertex_buffers)

// Graphics scoped direct slots (installed on kGraphicsListTable = 0 in BOTH install_direct_list and
// install_direct_list_pure): run inline under destructor-free RuntimeDomain::DirectGuard (inline domain +
// BD-592 MXCSR/x87 check + optional TLS PoolTagGuard) when inline_budget > 0, and encode directly into the
// replay ring once promoted.
#define ENGINE_DDI_DIRECT_GRAPHICS_SCOPED_SLOTS(X)                                                                     \
    X(pfnDrawInstanced, draw_instanced)                                                                                \
    X(pfnDrawIndexedInstanced, draw_indexed_instanced)                                                                 \
    X(pfnDispatchMesh, dispatch_mesh)                                                                                  \
    X(pfnRsSetViewports, rs_set_viewports)                                                                             \
    X(pfnOMSetRenderTargets, om_set_render_targets)                                                                    \
    X(pfnClearRenderTargetView, clear_rtv)                                                                             \
    X(pfnClearDepthStencilView, clear_dsv)

// Verified pure-CPU, zero-FP compute state setters (installed on both kGraphicsListTable = 0 and kComputeListTable = 1).
#define ENGINE_DDI_DIRECT_COMPUTE_PURE_SLOTS(X)                                                                        \
    X(pfnSetComputeRootSignature, set_compute_root_signature)                                                          \
    X(pfnSetComputeRootDescriptorTable, set_compute_root_table)                                                        \
    X(pfnSetComputeRoot32BitConstant, set_compute_root_constant)                                                       \
    X(pfnSetComputeRoot32BitConstants, set_compute_root_constants)                                                     \
    X(pfnSetComputeRootConstantBufferView, set_compute_root_cbv)                                                       \
    X(pfnSetComputeRootShaderResourceView, set_compute_root_srv)                                                       \
    X(pfnSetComputeRootUnorderedAccessView, set_compute_root_uav)

// Compute scoped direct slots (installed on both tables in BOTH install_direct_list and install_direct_list_pure).
#define ENGINE_DDI_DIRECT_COMPUTE_SCOPED_SLOTS(X)                                                                      \
    X(pfnDispatch, dispatch)                                                                                           \
    X(pfnExecuteIndirect, execute_indirect)                                                                            \
    X(pfnResourceBarrier, resource_barrier)                                                                            \
    X(pfnBarrier, barrier)                                                                                             \
    X(pfnSetPipelineState, set_pipeline_state)                                                                         \
    X(pfnSetDescriptorHeaps, set_descriptor_heaps)

template <class Table, uint32_t TableIndex, bool PureOnly = false> struct DirectTable {
    using Handle = typename DirectFirstArg<decltype(Table{}.pfnDispatch)>::type;
    using HeapListHandle = typename DirectFirstArg<decltype(Table{}.pfnSetDescriptorHeaps)>::type;
    using MeshListHandle = typename DirectFirstArg<decltype(Table{}.pfnDispatchMesh)>::type;
    using ClearRtvListHandle = typename DirectFirstArg<decltype(Table{}.pfnClearRenderTargetView)>::type;
    using ClearDsvListHandle = typename DirectFirstArg<decltype(Table{}.pfnClearDepthStencilView)>::type;
    using ExecIndListHandle = typename DirectFirstArg<decltype(Table{}.pfnExecuteIndirect)>::type;
    using ExecIndSigHandle = typename DirectSecondArg<decltype(Table{}.pfnExecuteIndirect)>::type;
    using BarrierListHandle = typename DirectFirstArg<decltype(Table{}.pfnResourceBarrier)>::type;
    using EnhBarrierListHandle = typename DirectFirstArg<decltype(Table{}.pfnBarrier)>::type;
    using EnhBarrierPtr = typename DirectThirdArg<decltype(Table{}.pfnBarrier)>::type;
    using RootSigHandle = typename DirectSecondArg<decltype(Table{}.pfnSetComputeRootSignature)>::type;
    using PsoHandle = typename DirectSecondArg<decltype(Table{}.pfnSetPipelineState)>::type;
    inline static Table fallback{};             // written once by install(), before any call
    inline static SRWLOCK lock = SRWLOCK_INIT;
    inline static bool filled = false;          // under lock

    static void APIENTRY draw_instanced(Handle hlist, UINT vertices, UINT instances, UINT first_vertex,
                                        UINT first_instance) {
        EntryTimer timer(EntryClass::DrawInstanced);
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
        if (entry_direct_arm() && null_draw_drop(to_driver_list(hlist))) { timer.direct(); return; }
#endif
        if (entry_direct_arm() &&
            record_direct_scoped<true>(timer, to_driver_list(hlist),
                                       draw_instanced_op(vertices, instances, first_vertex, first_instance)))
            return;
        fallback.pfnDrawInstanced(hlist, vertices, instances, first_vertex, first_instance);
    }

    static void APIENTRY draw_indexed_instanced(Handle hlist, UINT indices, UINT instances, UINT first_index,
                                                INT base_vertex, UINT first_instance) {
        EntryTimer timer(EntryClass::DrawIndexedInstanced);
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
        if (entry_direct_arm() && null_draw_drop(to_driver_list(hlist))) { timer.direct(); return; }
#endif
        if (entry_direct_arm() &&
            record_direct_scoped<true>(
                timer, to_driver_list(hlist),
                draw_indexed_instanced_op(indices, instances, first_index, base_vertex, first_instance)))
            return;
        fallback.pfnDrawIndexedInstanced(hlist, indices, instances, first_index, base_vertex, first_instance);
    }

    static void APIENTRY dispatch_mesh(MeshListHandle hlist, UINT x, UINT y, UINT z) {
        EntryTimer timer(EntryClass::DispatchMesh);
        if (entry_direct_arm()) {
            const D3D12DDI_HCOMMANDLIST dl = to_driver_list(hlist);
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
            if (null_draw_drop(dl)) { timer.direct(); return; }
#endif
            if (auto* l = record_of<CommandListRecord>(dl.pDrvPrivate, Tag::CommandList); l && l->qi_cached && l->list6) {
                if (record_direct_scoped<true>(timer, dl, [l6 = l->list6, x, y, z](List*) {
                        l6->DispatchMesh(x, y, z);
                    }))
                    return;
            }
        }
        fallback.pfnDispatchMesh(hlist, x, y, z);
    }

    static void APIENTRY om_set_render_targets(Handle hlist, UINT count, const D3D12DDI_CPU_DESCRIPTOR_HANDLE* rtvs,
                                               BOOL single_range, const D3D12DDI_CPU_DESCRIPTOR_HANDLE* dsv) {
        EntryTimer timer(EntryClass::OMSetRenderTargets);
        if (entry_direct_arm() && count <= D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT && (!count || rtvs) &&
            record_direct_scoped<false>(
                timer, to_driver_list(hlist),
                [=](List* e, const D3D12_CPU_DESCRIPTOR_HANDLE* r, const D3D12_CPU_DESCRIPTOR_HANDLE* d) {
                    e->OMSetRenderTargets(count, r, single_range, d);
                },
                Snap{reinterpret_cast<const D3D12_CPU_DESCRIPTOR_HANDLE*>(rtvs), count, D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
                     single_range},
                Snap{reinterpret_cast<const D3D12_CPU_DESCRIPTOR_HANDLE*>(dsv), dsv ? 1u : 0u,
                     D3D12_DESCRIPTOR_HEAP_TYPE_DSV, FALSE}))
            return;
        // C6387: count == 0, null dsv, or invalid null rtvs passes through to the fallback as received.
#pragma warning(suppress : 6387)
        fallback.pfnOMSetRenderTargets(hlist, count, rtvs, single_range, dsv);
    }

    static void APIENTRY clear_rtv(ClearRtvListHandle hlist, D3D12DDI_CPU_DESCRIPTOR_HANDLE view, const FLOAT color[4],
                                   UINT rect_count, const D3D12DDI_RECT* rects) {
        EntryTimer timer(EntryClass::ClearRenderTargetView);
        if (entry_direct_arm() && view.ptr && color && (!rect_count || rects)) {
            const D3D12DDI_HCOMMANDLIST dl = to_driver_list(hlist);
            const auto* l = record_of<CommandListRecord>(dl.pDrvPrivate, Tag::CommandList);
            if (l && l->table != kComputeListTable) {
                const D3D12_CPU_DESCRIPTOR_HANDLE handle{view.ptr};
                if (record_direct_scoped<true>(
                        timer, dl,
                        [=](List* e, const D3D12_CPU_DESCRIPTOR_HANDLE* v, const FLOAT* rgba, const D3D12DDI_RECT* r) {
                            e->ClearRenderTargetView(*v, rgba, rect_count, r);
                        },
                        Snap{&handle, 1, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, FALSE}, in(color, 4), in(rects, rect_count)))
                    return;
            }
        }
        // C6387: invalid null color/rects passes through to the fallback for error reporting.
#pragma warning(suppress : 6387)
        fallback.pfnClearRenderTargetView(hlist, view, color, rect_count, rects);
    }

    static void APIENTRY clear_dsv(ClearDsvListHandle hlist, D3D12DDI_CPU_DESCRIPTOR_HANDLE view, UINT flags,
                                   FLOAT depth, UINT8 stencil, UINT rect_count, const D3D12DDI_RECT* rects) {
        EntryTimer timer(EntryClass::ClearDepthStencilView);
        constexpr UINT known = D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL;
        if (entry_direct_arm() && view.ptr && flags && !(flags & ~known) && (!rect_count || rects)) {
            const D3D12DDI_HCOMMANDLIST dl = to_driver_list(hlist);
            const auto* l = record_of<CommandListRecord>(dl.pDrvPrivate, Tag::CommandList);
            if (l && l->table != kComputeListTable) {
                const D3D12_CPU_DESCRIPTOR_HANDLE handle{view.ptr};
                if (record_direct_scoped<true>(
                        timer, dl,
                        [=](List* e, const D3D12_CPU_DESCRIPTOR_HANDLE* v, const D3D12DDI_RECT* r) {
                            e->ClearDepthStencilView(*v, static_cast<D3D12_CLEAR_FLAGS>(flags), depth, stencil,
                                                     rect_count, r);
                        },
                        Snap{&handle, 1, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, FALSE}, in(rects, rect_count)))
                    return;
            }
        }
        // C6387: invalid null rects passes through to the fallback for error reporting.
#pragma warning(suppress : 6387)
        fallback.pfnClearDepthStencilView(hlist, view, flags, depth, stencil, rect_count, rects);
    }

    static void APIENTRY ia_set_topology(Handle hlist, D3D12DDI_PRIMITIVE_TOPOLOGY topology) {
        EntryTimer timer(EntryClass::IaSetTopology);
        if (entry_direct_arm() && record_direct_pure(timer, to_driver_list(hlist), ia_set_topology_op(topology))) return;
        fallback.pfnIaSetTopology(hlist, topology);
    }

    static void APIENTRY rs_set_viewports(Handle hlist, UINT count, const D3D12DDI_VIEWPORT* viewports) {
        EntryTimer timer(EntryClass::RsSetViewports);
        if (entry_direct_arm() && viewport_count_ok(count, viewports) &&
            record_direct_scoped<false, false>(timer, to_driver_list(hlist), rs_set_viewports_op(count),
                                               in(reinterpret_cast<const D3D12_VIEWPORT*>(viewports), count)))
            return;
        fallback.pfnRsSetViewports(hlist, count, viewports);
    }

    static void APIENTRY rs_set_scissor_rects(Handle hlist, UINT count, const D3D12DDI_RECT* rects) {
        EntryTimer timer(EntryClass::RsSetScissorRects);
        if (entry_direct_arm() && viewport_count_ok(count, rects) &&
            record_direct_pure(timer, to_driver_list(hlist), rs_set_scissor_rects_op(count), in(rects, count)))
            return;
        fallback.pfnRsSetScissorRects(hlist, count, rects);
    }

    static void APIENTRY om_set_blend_factor(Handle hlist, const FLOAT factor[4]) {
        EntryTimer timer(EntryClass::OmSetBlendFactor);
        if (entry_direct_arm() &&
            record_direct_pure(timer, to_driver_list(hlist), om_set_blend_factor_op(), in(factor, factor ? 4 : 0)))
            return;
        fallback.pfnOmSetBlendFactor(hlist, factor);
    }

    static void APIENTRY om_set_stencil_ref(Handle hlist, UINT ref) {
        EntryTimer timer(EntryClass::OmSetStencilRef);
        if (entry_direct_arm() && record_direct_pure(timer, to_driver_list(hlist), om_set_stencil_ref_op(ref))) return;
        fallback.pfnOmSetStencilRef(hlist, ref);
    }

    static void APIENTRY set_graphics_root_signature(Handle hlist, RootSigHandle hrs) {
        EntryTimer timer(EntryClass::SetGraphicsRootSignature);
        if (entry_direct_arm()) {
            const D3D12DDI_HCOMMANDLIST dl = to_driver_list(hlist);
            const D3D12DDI_HROOTSIGNATURE dr = to_driver_root_signature(hrs);
            if (auto* l = record_of<CommandListRecord>(dl.pDrvPrivate, Tag::CommandList)) {
                auto* r = record_of<RootSignatureRecord>(dr.pDrvPrivate, Tag::RootSignature, l->h.device);
                if (!dr.pDrvPrivate || r) {
                    ID3D12RootSignature* sig = r ? static_cast<ID3D12RootSignature*>(r->h.engine) : nullptr;
                    if (record_direct_pure(timer, dl, set_graphics_root_signature_op(sig))) {
                        l->root_signatures[1] = r ? dr.pDrvPrivate : nullptr;
                        return;
                    }
                }
            }
        }
        fallback.pfnSetGraphicsRootSignature(hlist, hrs);
    }

    static void APIENTRY set_graphics_root_table(Handle hlist, UINT index, D3D12DDI_GPU_DESCRIPTOR_HANDLE base) {
        EntryTimer timer(EntryClass::SetGraphicsRootDescriptorTable);
        if (entry_direct_arm() &&
            record_direct_pure(timer, to_driver_list(hlist), set_graphics_root_table_op(index, base)))
            return;
        fallback.pfnSetGraphicsRootDescriptorTable(hlist, index, base);
    }

    static void APIENTRY set_graphics_root_constant(Handle hlist, UINT index, UINT data, UINT offset) {
        EntryTimer timer(EntryClass::SetGraphicsRoot32BitConstant);
        if (entry_direct_arm() &&
            record_direct_pure(timer, to_driver_list(hlist), set_graphics_root_constant_op(index, data, offset)))
            return;
        fallback.pfnSetGraphicsRoot32BitConstant(hlist, index, data, offset);
    }

    static void APIENTRY set_graphics_root_constants(Handle hlist, UINT index, UINT count, const void* data,
                                                     UINT offset) {
        EntryTimer timer(EntryClass::SetGraphicsRoot32BitConstants);
        if (entry_direct_arm() && (!count || data) &&
            record_direct_pure(timer, to_driver_list(hlist), set_graphics_root_constants_op(index, count, offset),
                               in(static_cast<const UINT*>(data), count)))
            return;
        fallback.pfnSetGraphicsRoot32BitConstants(hlist, index, count, data, offset);
    }

    static void APIENTRY set_graphics_root_cbv(Handle hlist, UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
        EntryTimer timer(EntryClass::SetGraphicsRootConstantBufferView);
        if (entry_direct_arm() && record_direct_pure(timer, to_driver_list(hlist), set_graphics_root_cbv_op(index, va)))
            return;
        fallback.pfnSetGraphicsRootConstantBufferView(hlist, index, va);
    }

    static void APIENTRY set_graphics_root_srv(Handle hlist, UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
        EntryTimer timer(EntryClass::SetGraphicsRootShaderResourceView);
        if (entry_direct_arm() && record_direct_pure(timer, to_driver_list(hlist), set_graphics_root_srv_op(index, va)))
            return;
        fallback.pfnSetGraphicsRootShaderResourceView(hlist, index, va);
    }

    static void APIENTRY set_graphics_root_uav(Handle hlist, UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
        EntryTimer timer(EntryClass::SetGraphicsRootUnorderedAccessView);
        if (entry_direct_arm() && record_direct_pure(timer, to_driver_list(hlist), set_graphics_root_uav_op(index, va)))
            return;
        fallback.pfnSetGraphicsRootUnorderedAccessView(hlist, index, va);
    }

    static void APIENTRY ia_set_index_buffer(Handle hlist, const D3D12DDI_INDEX_BUFFER_VIEW* view) {
        EntryTimer timer(EntryClass::IASetIndexBuffer);
        if (entry_direct_arm() &&
            record_direct_pure(timer, to_driver_list(hlist), ia_set_index_buffer_op(),
                               in(reinterpret_cast<const D3D12_INDEX_BUFFER_VIEW*>(view), view ? 1 : 0)))
            return;
        // C6387: a null view unbinds the index buffer; the slot takes it as the runtime passed it.
#pragma warning(suppress : 6387)
        fallback.pfnIASetIndexBuffer(hlist, view);
    }

    static void APIENTRY ia_set_vertex_buffers(Handle hlist, UINT start, UINT count,
                                               const D3D12DDI_VERTEX_BUFFER_VIEW* views) {
        EntryTimer timer(EntryClass::IASetVertexBuffers);
        if (entry_direct_arm() && vertex_slots_ok(start, count) &&
            record_direct_pure(timer, to_driver_list(hlist), ia_set_vertex_buffers_op(start, count),
                               in(reinterpret_cast<const D3D12_VERTEX_BUFFER_VIEW*>(views), views ? count : 0)))
            return;
        fallback.pfnIASetVertexBuffers(hlist, start, count, views);
    }

    static void APIENTRY dispatch(Handle hlist, UINT x, UINT y, UINT z) {
        EntryTimer timer(EntryClass::Dispatch);
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
        if (entry_direct_arm() && null_draw_drop(to_driver_list(hlist))) { timer.direct(); return; }
#endif
        if (entry_direct_arm() && record_direct_scoped<true>(timer, to_driver_list(hlist), dispatch_op(x, y, z)))
            return;
        fallback.pfnDispatch(hlist, x, y, z);
    }

    static void APIENTRY execute_indirect(ExecIndListHandle hlist, ExecIndSigHandle hsig, UINT max_count,
                                          D3D12DDIARG_BUFFER_PLACEMENT arguments,
                                          D3D12DDIARG_BUFFER_PLACEMENT count_arg) {
        EntryTimer timer(EntryClass::ExecuteIndirect);
        if (entry_direct_arm()) {
            const D3D12DDI_HCOMMANDLIST dl = to_driver_list(hlist);
            if (auto* l = record_of<CommandListRecord>(dl.pDrvPrivate, Tag::CommandList)) {
                DeviceContext* c = l->h.device;
                auto* s = record_of<CommandSignatureRecord>(hsig.pDrvPrivate, Tag::CommandSignature, c);
                auto* a = record_of<ResourceRecord>(arguments.BaseAddress.UMD.hResource.pDrvPrivate, Tag::Resource, c);
                void* count_handle = count_arg.BaseAddress.UMD.hResource.pDrvPrivate;
                auto* n = count_handle ? record_of<ResourceRecord>(count_handle, Tag::Resource, c) : nullptr;
                if (s && a && (!count_handle || n)) {
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
                    if (null_draw_drop(dl)) { timer.direct(); return; }
#endif
                    auto* signature = static_cast<ID3D12CommandSignature*>(s->h.engine);
                    auto* argument_buffer = static_cast<ID3D12Resource*>(a->h.engine);
                    const UINT64 argument_offset = arguments.BaseAddress.UMD.Offset;
                    ID3D12Resource* count_buffer = n ? static_cast<ID3D12Resource*>(n->h.engine) : nullptr;
                    const UINT64 count_offset = n ? count_arg.BaseAddress.UMD.Offset : 0;
                    if (record_direct_scoped<true>(timer, dl, [=](List* e) {
                            e->ExecuteIndirect(signature, max_count, argument_buffer, argument_offset, count_buffer,
                                               count_offset);
                        }))
                        return;
                }
            }
        }
        fallback.pfnExecuteIndirect(hlist, hsig, max_count, arguments, count_arg);
    }

    static void APIENTRY resource_barrier(BarrierListHandle hlist, UINT count,
                                          const D3D12DDIARG_RESOURCE_BARRIER_0022* ddi) {
        EntryTimer timer(EntryClass::ResourceBarrier);
        if (entry_direct_arm()) {
            const D3D12DDI_HCOMMANDLIST dl = to_driver_list(hlist);
            if (auto* l = record_of<CommandListRecord>(dl.pDrvPrivate, Tag::CommandList);
                l && l->recording && l->h.device->direct.load(std::memory_order_acquire)) {
                if (!count) {
                    timer.direct();
                    return;
                }
                if (ddi && count <= 64u && !l->marker_flags) {
                    D3D12_RESOURCE_BARRIER out[64];
                    UINT out_count = 0;
                    bool fast_ok = true;
                    for (UINT i = 0; i < count; ++i) {
                        D3D12_RESOURCE_BARRIER a{};
                        bool skip = false, is_ranged = false;
                        if (!translate_legacy_barrier(l, ddi[i], a, skip, is_ranged) || is_ranged) {
                            fast_ok = false;
                            break;
                        }
                        if (!skip) out[out_count++] = a;
                    }
                    if (fast_ok) {
                        if (!out_count) {
                            timer.direct();
                            return;
                        }
                        if (record_direct_scoped<true>(
                                timer, dl,
                                [=](List* e, const D3D12_RESOURCE_BARRIER* b) { e->ResourceBarrier(out_count, b); },
                                in(out, out_count)))
                            return;
                    }
                }
            }
        }
        // C6387: count == 0 or invalid null ddi passes through to the fallback for error reporting.
#pragma warning(suppress : 6387)
        fallback.pfnResourceBarrier(hlist, count, ddi);
    }

    static void APIENTRY barrier(EnhBarrierListHandle hlist, UINT32 count, EnhBarrierPtr ddi) {
        EntryTimer timer(EntryClass::Barrier);
        if (entry_direct_arm()) {
            const D3D12DDI_HCOMMANDLIST dl = to_driver_list(hlist);
            if (auto* l = record_of<CommandListRecord>(dl.pDrvPrivate, Tag::CommandList);
                l && l->recording && l->h.device->direct.load(std::memory_order_acquire)) {
                if (!count) {
                    timer.direct();
                    return;
                }
                if (ddi && count <= kDirectSmallBarriers && !l->marker_flags && l->qi_cached && l->list7) {
                    SmallEnhancedBarriers sb{};
                    if (translate_enhanced_barriers_small(l, count, ddi, sb)) {
                        ID3D12GraphicsCommandList7* l7 = l->list7;
                        const UINT32 groups = sb.groups;
                        if (record_direct_scoped<true>(
                                timer, dl,
                                [=](List*, const BarrierRun* r, const D3D12_GLOBAL_BARRIER* g,
                                    const D3D12_TEXTURE_BARRIER* t, const D3D12_BUFFER_BARRIER* f) {
                                    D3D12_BARRIER_GROUP group[kDirectSmallBarriers];
                                    for (UINT32 k = 0; k < groups; ++k) {
                                        const BarrierRun& one = r[k];
                                        group[k].Type = one.type;
                                        group[k].NumBarriers = one.count;
                                        switch (one.type) {
                                        case D3D12_BARRIER_TYPE_GLOBAL:
                                            group[k].pGlobalBarriers = g + one.first;
                                            break;
                                        case D3D12_BARRIER_TYPE_TEXTURE:
                                            group[k].pTextureBarriers = t + one.first;
                                            break;
                                        default:
                                            group[k].pBufferBarriers = f + one.first;
                                            break;
                                        }
                                    }
                                    l7->Barrier(groups, group);
                                },
                                in(sb.runs, sb.groups), in(sb.globals, sb.global_count),
                                in(sb.textures, sb.texture_count), in(sb.buffers, sb.buffer_count)))
                            return;
                    }
                }
            }
        }
        // C6387: count == 0 or invalid null ddi passes through to the fallback for error reporting.
#pragma warning(suppress : 6387)
        fallback.pfnBarrier(hlist, count, ddi);
    }

    static void APIENTRY set_pipeline_state(Handle hlist, PsoHandle hpso) {
        EntryTimer timer(EntryClass::SetPipelineState);
        if (entry_direct_arm()) {
            const D3D12DDI_HCOMMANDLIST dl = to_driver_list(hlist);
            const D3D12DDI_HPIPELINESTATE dp = to_driver_pipeline_state(hpso);
            if (auto* l = record_of<CommandListRecord>(dl.pDrvPrivate, Tag::CommandList)) {
                ID3D12PipelineState* pso = nullptr;
                bool ready = true;
                if (dp.pDrvPrivate) {
                    auto* p = record_of<PipelineRecord>(dp.pDrvPrivate, Tag::PipelineState, l->h.device);
                    pso = p ? direct_pipeline_engine(p) : nullptr;
                    ready = (pso != nullptr);
                }
                if (ready && record_direct_scoped<false>(timer, dl, [=](List* e) { e->SetPipelineState(pso); })) {
                    l->current_pso = pso;
                    return;
                }
            }
        }
        fallback.pfnSetPipelineState(hlist, hpso);
    }

    static void APIENTRY set_descriptor_heaps(HeapListHandle hlist, UINT count, D3D12DDI_HDESCRIPTORHEAP* heaps) {
        EntryTimer timer(EntryClass::SetDescriptorHeaps);
        if (entry_direct_arm() && count <= 2 && (!count || heaps)) {
            const D3D12DDI_HCOMMANDLIST dl = to_driver_list(hlist);
            if (auto* l = record_of<CommandListRecord>(dl.pDrvPrivate, Tag::CommandList)) {
                ID3D12DescriptorHeap* engine[2] = {};
                bool ok = true;
                for (UINT i = 0; i < count; ++i) {
                    auto* r = record_of<DescriptorHeapRecord>(heaps[i].pDrvPrivate, Tag::DescriptorHeap, l->h.device);
                    if (!r) {
                        ok = false;
                        break;
                    }
                    engine[i] = static_cast<ID3D12DescriptorHeap*>(r->h.engine);
                }
                if (ok && record_direct_scoped<false>(
                              timer, dl,
                              [=](List* e, ID3D12DescriptorHeap* const* h) { e->SetDescriptorHeaps(count, h); },
                              in(engine, count)))
                    return;
            }
        }
        // C6387: count == 0 or an invalid null array passes heaps through to the fallback for reporting.
#pragma warning(suppress : 6387)
        fallback.pfnSetDescriptorHeaps(hlist, count, heaps);
    }

    static void APIENTRY set_compute_root_signature(Handle hlist, RootSigHandle hrs) {
        EntryTimer timer(EntryClass::SetComputeRootSignature);
        if (entry_direct_arm()) {
            const D3D12DDI_HCOMMANDLIST dl = to_driver_list(hlist);
            const D3D12DDI_HROOTSIGNATURE dr = to_driver_root_signature(hrs);
            if (auto* l = record_of<CommandListRecord>(dl.pDrvPrivate, Tag::CommandList)) {
                auto* r = record_of<RootSignatureRecord>(dr.pDrvPrivate, Tag::RootSignature, l->h.device);
                if (!dr.pDrvPrivate || r) {
                    ID3D12RootSignature* sig = r ? static_cast<ID3D12RootSignature*>(r->h.engine) : nullptr;
                    if (record_direct_pure(timer, dl, set_compute_root_signature_op(sig))) {
                        l->root_signatures[0] = r ? dr.pDrvPrivate : nullptr;
                        return;
                    }
                }
            }
        }
        fallback.pfnSetComputeRootSignature(hlist, hrs);
    }

    static void APIENTRY set_compute_root_table(Handle hlist, UINT index, D3D12DDI_GPU_DESCRIPTOR_HANDLE base) {
        EntryTimer timer(EntryClass::SetComputeRootDescriptorTable);
        if (entry_direct_arm() &&
            record_direct_pure(timer, to_driver_list(hlist), set_compute_root_table_op(index, base)))
            return;
        fallback.pfnSetComputeRootDescriptorTable(hlist, index, base);
    }

    static void APIENTRY set_compute_root_constant(Handle hlist, UINT index, UINT data, UINT offset) {
        EntryTimer timer(EntryClass::SetComputeRoot32BitConstant);
        if (entry_direct_arm() &&
            record_direct_pure(timer, to_driver_list(hlist), set_compute_root_constant_op(index, data, offset)))
            return;
        fallback.pfnSetComputeRoot32BitConstant(hlist, index, data, offset);
    }

    static void APIENTRY set_compute_root_constants(Handle hlist, UINT index, UINT count, const void* data,
                                                    UINT offset) {
        EntryTimer timer(EntryClass::SetComputeRoot32BitConstants);
        if (entry_direct_arm() && (!count || data) &&
            record_direct_pure(timer, to_driver_list(hlist), set_compute_root_constants_op(index, count, offset),
                               in(static_cast<const UINT*>(data), count)))
            return;
        fallback.pfnSetComputeRoot32BitConstants(hlist, index, count, data, offset);
    }

    static void APIENTRY set_compute_root_cbv(Handle hlist, UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
        EntryTimer timer(EntryClass::SetComputeRootConstantBufferView);
        if (entry_direct_arm() && record_direct_pure(timer, to_driver_list(hlist), set_compute_root_cbv_op(index, va)))
            return;
        fallback.pfnSetComputeRootConstantBufferView(hlist, index, va);
    }

    static void APIENTRY set_compute_root_srv(Handle hlist, UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
        EntryTimer timer(EntryClass::SetComputeRootShaderResourceView);
        if (entry_direct_arm() && record_direct_pure(timer, to_driver_list(hlist), set_compute_root_srv_op(index, va)))
            return;
        fallback.pfnSetComputeRootShaderResourceView(hlist, index, va);
    }

    static void APIENTRY set_compute_root_uav(Handle hlist, UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va) {
        EntryTimer timer(EntryClass::SetComputeRootUnorderedAccessView);
        if (entry_direct_arm() && record_direct_pure(timer, to_driver_list(hlist), set_compute_root_uav_op(index, va)))
            return;
        fallback.pfnSetComputeRootUnorderedAccessView(hlist, index, va);
    }

    static bool install(Table* t) noexcept {
        if (!t) return false;
        entry_knobs();                          // the arm before the first call: direct unless BC250_ENTRY_PATH
        bool ok = true;
        AcquireSRWLockExclusive(&lock);
#define ENGINE_DDI_DIRECT_CHECK(member, function)                                                                      \
    if (!t->member || t->member == &DirectTable::function || (filled && fallback.member != t->member)) ok = false;
        if constexpr (TableIndex == kGraphicsListTable) {
            ENGINE_DDI_DIRECT_GRAPHICS_PURE_SLOTS(ENGINE_DDI_DIRECT_CHECK)
            ENGINE_DDI_DIRECT_GRAPHICS_SCOPED_SLOTS(ENGINE_DDI_DIRECT_CHECK)
        }
        ENGINE_DDI_DIRECT_COMPUTE_PURE_SLOTS(ENGINE_DDI_DIRECT_CHECK)
        ENGINE_DDI_DIRECT_COMPUTE_SCOPED_SLOTS(ENGINE_DDI_DIRECT_CHECK)
#undef ENGINE_DDI_DIRECT_CHECK
        if (ok && !filled) {
#define ENGINE_DDI_DIRECT_KEEP(member, function) fallback.member = t->member;
            if constexpr (TableIndex == kGraphicsListTable) {
                ENGINE_DDI_DIRECT_GRAPHICS_PURE_SLOTS(ENGINE_DDI_DIRECT_KEEP)
                ENGINE_DDI_DIRECT_GRAPHICS_SCOPED_SLOTS(ENGINE_DDI_DIRECT_KEEP)
            }
            ENGINE_DDI_DIRECT_COMPUTE_PURE_SLOTS(ENGINE_DDI_DIRECT_KEEP)
            ENGINE_DDI_DIRECT_COMPUTE_SCOPED_SLOTS(ENGINE_DDI_DIRECT_KEEP)
#undef ENGINE_DDI_DIRECT_KEEP
            filled = true;
        }
        ReleaseSRWLockExclusive(&lock);
        if (!ok) {
            log_line("entry path: a command-list table %u with other slots than the first one's keeps them (no direct entries)",
                     TableIndex);
            return false;
        }
#define ENGINE_DDI_DIRECT_SET(member, function) t->member = &DirectTable::function;
        if constexpr (TableIndex == kGraphicsListTable) {
            ENGINE_DDI_DIRECT_GRAPHICS_PURE_SLOTS(ENGINE_DDI_DIRECT_SET)
            ENGINE_DDI_DIRECT_GRAPHICS_SCOPED_SLOTS(ENGINE_DDI_DIRECT_SET)
        }
        ENGINE_DDI_DIRECT_COMPUTE_PURE_SLOTS(ENGINE_DDI_DIRECT_SET)
        ENGINE_DDI_DIRECT_COMPUTE_SCOPED_SLOTS(ENGINE_DDI_DIRECT_SET)
#undef ENGINE_DDI_DIRECT_SET
        return true;
    }
};
#undef ENGINE_DDI_DIRECT_GRAPHICS_PURE_SLOTS
#undef ENGINE_DDI_DIRECT_GRAPHICS_SCOPED_SLOTS
#undef ENGINE_DDI_DIRECT_COMPUTE_PURE_SLOTS
#undef ENGINE_DDI_DIRECT_COMPUTE_SCOPED_SLOTS
} // namespace

void fill_core_graphics(D3D12DDI_DEVICE_FUNCS_CORE_0088* t) noexcept {
    t->pfnCalcPrivateElementLayoutSize = calc_element_layout;
    t->pfnCreateElementLayout = create_element_layout;
    t->pfnDestroyElementLayout = destroy_element_layout;
    t->pfnCalcPrivateBlendStateSize = calc_blend;
    t->pfnCreateBlendState = create_blend;
    t->pfnDestroyBlendState = destroy_blend;
    t->pfnCalcPrivateDepthStencilStateSize = calc_depth_stencil;
    t->pfnCreateDepthStencilState = create_depth_stencil;
    t->pfnDestroyDepthStencilState = destroy_depth_stencil;
    t->pfnCalcPrivateRasterizerStateSize = calc_rasterizer;
    t->pfnCreateRasterizerState = create_rasterizer;
    t->pfnDestroyRasterizerState = destroy_rasterizer;
}

void fill_list_graphics(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* t, uint32_t table_index) noexcept {
    if (table_index != kGraphicsListTable) return;      // the compute table keeps its rejections
    t->pfnDrawInstanced = draw_instanced;
    t->pfnDrawIndexedInstanced = draw_indexed_instanced;
    t->pfnIaSetTopology = ia_set_topology;
    t->pfnRsSetViewports = rs_set_viewports;
    t->pfnRsSetScissorRects = rs_set_scissor_rects;
    t->pfnOmSetBlendFactor = om_set_blend_factor;
    t->pfnOmSetStencilRef = om_set_stencil_ref;
    t->pfnSetGraphicsRootSignature = set_graphics_root_signature;
    t->pfnSetGraphicsRootDescriptorTable = set_graphics_root_table;
    t->pfnSetGraphicsRoot32BitConstant = set_graphics_root_constant;
    t->pfnSetGraphicsRoot32BitConstants = set_graphics_root_constants;
    t->pfnSetGraphicsRootConstantBufferView = set_graphics_root_cbv;
    t->pfnSetGraphicsRootShaderResourceView = set_graphics_root_srv;
    t->pfnSetGraphicsRootUnorderedAccessView = set_graphics_root_uav;
    t->pfnIASetIndexBuffer = ia_set_index_buffer;
    t->pfnIASetVertexBuffers = ia_set_vertex_buffers;
    t->pfnSOSetTargets = so_set_targets;
    t->pfnOMSetRenderTargets = om_set_render_targets;
}

namespace {
template <class Table, bool PureOnly = false> bool install_direct(Table* t, uint32_t table_index) noexcept {
    if (table_index == kGraphicsListTable) return DirectTable<Table, kGraphicsListTable, PureOnly>::install(t);
    if (table_index == kComputeListTable) return DirectTable<Table, kComputeListTable, PureOnly>::install(t);
    return false;
}
} // namespace

bool install_direct_list(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* t, uint32_t table_index) noexcept {
    return install_direct<D3D12DDI_COMMAND_LIST_FUNCS_3D_0092, false>(t, table_index);
}
bool install_direct_list(D3D12DDI_COMMAND_LIST_FUNCS_3D_0094* t, uint32_t table_index) noexcept {
    return install_direct<D3D12DDI_COMMAND_LIST_FUNCS_3D_0094, false>(t, table_index);
}
bool install_direct_list_pure(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* t, uint32_t table_index) noexcept {
    return install_direct<D3D12DDI_COMMAND_LIST_FUNCS_3D_0092, true>(t, table_index);
}
bool install_direct_list_pure(D3D12DDI_COMMAND_LIST_FUNCS_3D_0094* t, uint32_t table_index) noexcept {
    return install_direct<D3D12DDI_COMMAND_LIST_FUNCS_3D_0094, true>(t, table_index);
}
#if defined(D3D12DDI_BUILD_VERSION_0119)
bool install_direct_list(D3D12DDI_COMMAND_LIST_FUNCS_3D_0095* t, uint32_t table_index) noexcept {
    return install_direct<D3D12DDI_COMMAND_LIST_FUNCS_3D_0095, false>(t, table_index);
}
bool install_direct_list(D3D12DDI_COMMAND_LIST_FUNCS_3D_0099* t, uint32_t table_index) noexcept {
    return install_direct<D3D12DDI_COMMAND_LIST_FUNCS_3D_0099, false>(t, table_index);
}
bool install_direct_list(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108* t, uint32_t table_index) noexcept {
    return install_direct<D3D12DDI_COMMAND_LIST_FUNCS_3D_0108, false>(t, table_index);
}
bool install_direct_list(D3D12DDI_COMMAND_LIST_FUNCS_3D_0114* t, uint32_t table_index) noexcept {
    return install_direct<D3D12DDI_COMMAND_LIST_FUNCS_3D_0114, false>(t, table_index);
}
bool install_direct_list_pure(D3D12DDI_COMMAND_LIST_FUNCS_3D_0095* t, uint32_t table_index) noexcept {
    return install_direct<D3D12DDI_COMMAND_LIST_FUNCS_3D_0095, true>(t, table_index);
}
bool install_direct_list_pure(D3D12DDI_COMMAND_LIST_FUNCS_3D_0099* t, uint32_t table_index) noexcept {
    return install_direct<D3D12DDI_COMMAND_LIST_FUNCS_3D_0099, true>(t, table_index);
}
bool install_direct_list_pure(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108* t, uint32_t table_index) noexcept {
    return install_direct<D3D12DDI_COMMAND_LIST_FUNCS_3D_0108, true>(t, table_index);
}
bool install_direct_list_pure(D3D12DDI_COMMAND_LIST_FUNCS_3D_0114* t, uint32_t table_index) noexcept {
    return install_direct<D3D12DDI_COMMAND_LIST_FUNCS_3D_0114, true>(t, table_index);
}
#endif

void set_direct_entry(DeviceContext* context, bool on) noexcept {
    if (context) context->direct.store(on, std::memory_order_release);
}
void set_direct_domain(DeviceContext* context, const bc250::umd::RuntimeDomain* domain) noexcept {
    if (context) context->direct_domain.store(domain, std::memory_order_release);
}

#if defined(D3D12DDI_BUILD_VERSION_0119)
void fill_modern_graphics(native12::ModernCoreEntries* entries) noexcept {
    entries->depth_size = calc_depth_modern; entries->depth_create = create_depth_modern;
    entries->raster_size99 = calc_raster_modern<D3D12DDI_RASTERIZER_DESC_0099>;
    entries->raster_create99 = create_raster_modern<D3D12DDI_RASTERIZER_DESC_0099>;
    entries->raster_size102 = calc_raster_modern<D3D12DDI_RASTERIZER_DESC_0102>;
    entries->raster_create102 = create_raster_modern<D3D12DDI_RASTERIZER_DESC_0102>;
}
native12::ModernListEntries modern_list_entries() noexcept {
    native12::ModernListEntries entries{};
    entries.pfnOmSetFrontAndBackStencilRef = set_stencil_modern;
    entries.pfnRSSetDepthBias = set_bias_modern;
    entries.pfnIASetIndexBufferStripCutValue = set_strip_modern;
    fill_modern_state_object_entries(nullptr, &entries);
    return entries;
}
#endif

} // namespace engine_ddi
