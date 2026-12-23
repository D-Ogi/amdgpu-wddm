// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// engine-ddi: query heaps (D68-D70) and the query slots of a command list (L20-L22).
#include "internal.h"
#include "markers.h"
#include "replay.h"

namespace engine_ddi {

static_assert(D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION == static_cast<int>(D3D12_QUERY_HEAP_TYPE_OCCLUSION) &&
              D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP == static_cast<int>(D3D12_QUERY_HEAP_TYPE_TIMESTAMP) &&
              D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS == static_cast<int>(D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS) &&
              D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS == static_cast<int>(D3D12_QUERY_HEAP_TYPE_SO_STATISTICS) &&
              D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP ==
                  static_cast<int>(D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP) &&
              D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1 ==
                  static_cast<int>(D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1),
              "query heap types");
static_assert(D3D12DDI_QUERY_TYPE_OCCLUSION == static_cast<int>(D3D12_QUERY_TYPE_OCCLUSION) &&
              D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION == static_cast<int>(D3D12_QUERY_TYPE_BINARY_OCCLUSION) &&
              D3D12DDI_QUERY_TYPE_TIMESTAMP == static_cast<int>(D3D12_QUERY_TYPE_TIMESTAMP) &&
              D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS == static_cast<int>(D3D12_QUERY_TYPE_PIPELINE_STATISTICS) &&
              D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM0 == static_cast<int>(D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0) &&
              D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM3 == static_cast<int>(D3D12_QUERY_TYPE_SO_STATISTICS_STREAM3) &&
              D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS1 == static_cast<int>(D3D12_QUERY_TYPE_PIPELINE_STATISTICS1),
              "query types");

namespace {
bool supported_heap_type(D3D12DDI_QUERY_HEAP_TYPE type) noexcept {
    switch (type) {
    case D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION:
    case D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP:
    case D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS:
    case D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS:
    case D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP:
    case D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1:
        return true;
    default:
        return false;                                   // video decode statistics: no engine support
    }
}

SIZE_T APIENTRY calc_query_heap(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_QUERY_HEAP_0001*) {
    return sizeof(QueryHeapRecord);
}

HRESULT APIENTRY create_query_heap(D3D12DDI_HDEVICE device, const D3D12DDIARG_CREATE_QUERY_HEAP_0001* args,
                                   D3D12DDI_HQUERYHEAP h) {
    DeviceContext* c = resolve(device);
    if (!c || !args || !h.pDrvPrivate || !args->Count || args->NodeMask > 1)
        return admitted_create_failure(E_INVALIDARG);
    if (!supported_heap_type(args->Type)) {
        const HRESULT admitted = admitted_create_failure(E_NOTIMPL);
        log_refusal("CreateQueryHeap: unsupported type %u (count %u), reported as %08lx",
                    static_cast<unsigned>(args->Type), args->Count, static_cast<unsigned long>(admitted));
        return admitted;
    }
    D3D12_QUERY_HEAP_DESC desc{static_cast<D3D12_QUERY_HEAP_TYPE>(args->Type), args->Count, 0};
    struct CreateCall {
        ID3D12Device* device;
        const D3D12_QUERY_HEAP_DESC* desc;
        ID3D12QueryHeap** out;
        static HRESULT APIENTRY run(void* ctx) {
            auto* call = static_cast<CreateCall*>(ctx);
            return call->device->CreateQueryHeap(call->desc, __uuidof(ID3D12QueryHeap),
                                                 reinterpret_cast<void**>(call->out));
        }
    };
    ID3D12QueryHeap* heap = nullptr;
    CreateCall call{c->device, &desc, &heap};
    InternalCapturedAllocation allocs[kMaxCapturedAllocations]{};
    uint32_t alloc_count = 0;
    HRESULT hr = capture_internal_allocations(c, CreateCall::run, &call, allocs, kMaxCapturedAllocations, &alloc_count);
    if (FAILED(hr) || !heap) {
        const HRESULT raw = FAILED(hr) ? hr : E_UNEXPECTED;
        const HRESULT admitted = admitted_create_failure(raw);
        log_refusal("CreateQueryHeap: type %u count %u failed (%08lx reported as %08lx)",
                    static_cast<unsigned>(args->Type), args->Count, static_cast<unsigned long>(raw),
                    static_cast<unsigned long>(admitted));
        return admitted;
    }
    auto* r = new (h.pDrvPrivate) QueryHeapRecord{{Tag::QueryHeap, 0, heap, c}, desc.Type, desc.Count, alloc_count, {}};
    for (uint32_t i = 0; i < alloc_count; ++i) r->allocs[i] = allocs[i];
    c->live.fetch_add(1);
    return S_OK;
}

void APIENTRY destroy_query_heap(D3D12DDI_HDEVICE device, D3D12DDI_HQUERYHEAP h) {
    DeviceContext* c = resolve(device);
    if (!c) return;
    auto* r = record_of<QueryHeapRecord>(h.pDrvPrivate, Tag::QueryHeap, c);
    if (!r) {
        c->report(E_INVALIDARG);
        return;
    }
    IUnknown* engine = r->h.engine;
    r->h.engine = nullptr;
    r->alloc_count = 0;
    poison(r->h);
    c->live.fetch_sub(1);
    defer_release(c, engine);
}

// The heap of a query slot, checked against the index range.
QueryHeapRecord* query_heap(CommandListRecord* l, D3D12DDI_HQUERYHEAP h, UINT first, UINT count) noexcept {
    auto* r = record_of<QueryHeapRecord>(h.pDrvPrivate, Tag::QueryHeap, l->h.device);
    if (!r || first >= r->count || count > r->count - first) {
        l->h.device->report_list(l->rt, E_INVALIDARG);
        return nullptr;
    }
    return r;
}

void APIENTRY begin_query(D3D12DDI_HCOMMANDLIST hlist, D3D12DDI_HQUERYHEAP h, D3D12DDI_QUERY_TYPE type, UINT index) {
    CommandListRecord* l = list_of(hlist, "BeginQuery");
    if (!l) return;
    if (QueryHeapRecord* r = query_heap(l, h, index, 1)) {
        auto* heap = static_cast<ID3D12QueryHeap*>(r->h.engine);
        record(l, [=](ID3D12GraphicsCommandList* e) { e->BeginQuery(heap, static_cast<D3D12_QUERY_TYPE>(type), index); });
    }
}

void APIENTRY end_query(D3D12DDI_HCOMMANDLIST hlist, D3D12DDI_HQUERYHEAP h, D3D12DDI_QUERY_TYPE type, UINT index) {
    CommandListRecord* l = list_of(hlist, "EndQuery");
    if (!l) return;
    if (QueryHeapRecord* r = query_heap(l, h, index, 1)) {
        auto* heap = static_cast<ID3D12QueryHeap*>(r->h.engine);
        record(l, [=](ID3D12GraphicsCommandList* e) { e->EndQuery(heap, static_cast<D3D12_QUERY_TYPE>(type), index); });
    }
}

void APIENTRY resolve_query_data(D3D12DDI_HCOMMANDLIST hlist, D3D12DDI_HQUERYHEAP h, D3D12DDI_QUERY_TYPE type,
                                 UINT first, UINT count, D3D12DDI_HRESOURCE dst, UINT64 offset) {
    CommandListRecord* l = list_of(hlist, "ResolveQueryData");
    if (!l) return;
    QueryHeapRecord* r = query_heap(l, h, first, count);
    if (!r) return;
    auto* d = record_of<ResourceRecord>(dst.pDrvPrivate, Tag::Resource, l->h.device);
    if (!d) {
        l->h.device->report_list(l->rt, E_INVALIDARG);
        return;
    }
    auto* heap = static_cast<ID3D12QueryHeap*>(r->h.engine);
    auto* buffer = static_cast<ID3D12Resource*>(d->h.engine);
    markers_before_gpu_op(l);
    record(l, [=](ID3D12GraphicsCommandList* e) {
        e->ResolveQueryData(heap, static_cast<D3D12_QUERY_TYPE>(type), first, count, buffer, offset);
    });
}
} // namespace

void fill_core_queries(D3D12DDI_DEVICE_FUNCS_CORE_0088* t) noexcept {
    t->pfnCalcPrivateQueryHeapSize = calc_query_heap;
    t->pfnCreateQueryHeap = create_query_heap;
    t->pfnDestroyQueryHeap = destroy_query_heap;
}

void fill_list_queries(D3D12DDI_COMMAND_LIST_FUNCS_3D_0092* t, uint32_t) noexcept {
    t->pfnBeginQuery = begin_query;
    t->pfnEndQuery = end_query;
    t->pfnResolveQueryData = resolve_query_data;
}

} // namespace engine_ddi
