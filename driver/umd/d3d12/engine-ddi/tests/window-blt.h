// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#include "harness.h"
#include "../replay.h"
#include "../../present-context.h"
#include "../../present-outputs.h"
#include "../../present-test-kernel.h"

namespace harness {
namespace {

// Real engine allocation queries, command list and copy. The stand-in kernel records waits and signals.
// Sample the image selected by BroadcastSrcAllocation. Only the interactive test sees the desktop Blt.
struct WindowBlt {
    engine_ddi::DeviceContext* engine;
    D3D12DDI_HRESOURCE source, destination;
    D3DKMT_HANDLE original;
    static constexpr D3DKMT_HANDLE opened = 0x50000062u;
    FakeKernel kernel;
    native12::PresentContext present;
    D3D12DDI_HCOMMANDLIST list{};
    HANDLE copy_context{};
    unsigned stage{};

    WindowBlt(Device& device, const Buffer& src, const Buffer& dst, D3DKMT_HANDLE allocation)
        : engine(device.context), source(src.hres()), destination(dst.hres()), original(allocation) {}

    static HRESULT direct(void* state, D3DKMT_HANDLE* out, bool* added_gpu_work) noexcept {
        auto& b = *static_cast<WindowBlt*>(state);
        return engine_ddi::present_allocation(b.engine, b.list, b.source, /*windowed_blt=*/true,
                                              /*has_destination=*/true, out, added_gpu_work);
    }

    static HRESULT copy(void* state, D3DKMT_HANDLE* out) noexcept {
        using namespace native12;
        auto& b = *static_cast<WindowBlt*>(state);
        const PresentCopyEngine hooks{
            state,
            [](void* p, PresentCopyListMark** mark) noexcept {
                auto& w = *static_cast<WindowBlt*>(p);
                return engine_ddi::present_copy_list_mark(w.engine, w.list, mark);
            },
            [](void* p, const PresentCopyPick& pick, PresentCopySlot** slot, D3DKMT_HANDLE* handle) noexcept {
                auto& w = *static_cast<WindowBlt*>(p);
                return engine_ddi::present_copy_allocation(w.engine, w.list, w.source, pick, slot, handle);
            }};
        auto cancel = [](void* p, const PresentCopyTicket& t) noexcept {
            static_cast<WindowBlt*>(p)->present.cancel(t);
        };
        return present_copy_answer(b.present, &b.kernel, b.kernel.cb, hooks, cancel, state, out, &b.copy_context, b.stage);
    }

    ID3D12Resource* select(D3D12DDI_HCOMMANDLIST recording, DXGI_FORMAT format) {
        using namespace native12;
        list = recording;
        copy_context = nullptr;
        D3D12DDI_ARG_PRESENTSURFACE surface{source, 0};
        D3D12DDIARG_PRESENT_0001 args{};
        args.SurfacesToPresent = 1;
        args.phSurfacesToPresent = &surface;
        args.hDstResource = destination;
        args.Flags.Blt = 1;
        D3D12DDI_PRESENT_0051 result{};
        D3D12DDI_PRESENT_CONTEXTS_0051 contexts{};
        PresentSources from{};
        uint32_t dxgi = 0, lb7a = 0;
        if (check_present(&args, &result, &contexts) != S_OK ||
            engine_ddi::present_destination_allocation(engine, args.hDstResource, &from.destination) != S_OK ||
            engine_ddi::present_destination_format(engine, args.hDstResource, &dxgi, &lb7a) != S_OK ||
            dxgi != DXGI_FORMAT_B8G8R8A8_UNORM || lb7a != 21 ||
            present_source({this, direct, copy}, from, stage, args.Flags) != S_OK) return nullptr;
        from.context = copy_context ? copy_context : kQueueContext;
        if (fill_present(from, &result, &contexts, nullptr) != S_OK ||
            result.BroadcastDstAllocation[0] != opened) return nullptr;

        auto* r = engine_ddi::record_of<engine_ddi::ResourceRecord>(source.pDrvPrivate, engine_ddi::Tag::Resource, engine);
        PresentCopyListMark* mark = nullptr;
        if (!r || !r->backing || engine_ddi::present_copy_list_mark(engine, list, &mark) != S_OK || !mark)
            return nullptr;
        const auto selected = result.BroadcastSrcAllocation[0];
        const bool is_primary = (r->backing->desc.Flags & D3D12DDI_HEAP_FLAG_PRIMARY) != 0;
        if (!result.AddedGpuWork) {
            if (stage != 3 || !r->backing->linear || !is_primary || r->shadow_primary || selected != original ||
                contexts.hContext != kQueueContext || mark->state() != PresentCopyListMark::Empty || copy_context)
                return nullptr;
            return static_cast<ID3D12Resource*>(r->h.engine);
        }
        // Only a true non-shadow primary takes the direct path. A shared linear source or a shadow-backed
        // primary goes through the ordered present copy on its separate present context.
        const bool allowed_copy_format =
            format == DXGI_FORMAT_B8G8R8X8_UNORM || (r->shadow_primary && format == DXGI_FORMAT_B8G8R8A8_UNORM);
        if (stage != 7 || !allowed_copy_format || selected == original ||
            contexts.hContext != kPresentContext || mark->state() != PresentCopyListMark::Pending) return nullptr;
        for (auto* s = r->present_copy; s; s = s->next) {
            if (s->allocation == selected && s->kernel_blt_format && s->d3dddi == lb7a &&
                s->row_pitch == 1536 && s->bytes == 405504 &&
                mark->ticket().slot == &s->slot &&
                kernel.is(kernel.count - 1, 'W', kPresentContext, s->slot.fence, mark->ticket().value)) return s->engine;
        }
        return nullptr;
    }

    bool read_selected(D3D12DDI_HCOMMANDLIST recording, DXGI_FORMAT format, const Buffer& readback) {
        ID3D12Resource* image = select(recording, format);
        auto* cmd = engine_ddi::list_of(recording, "window Blt");
        auto* buffer = engine_ddi::record_of<engine_ddi::ResourceRecord>(
            readback.resource, engine_ddi::Tag::Resource, engine);
        if (!image || !cmd || !buffer) return false;
        auto* output = static_cast<ID3D12Resource*>(buffer->h.engine);
        engine_ddi::record(cmd, [=](ID3D12GraphicsCommandList* e) {
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition = {image, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE};
            e->ResourceBarrier(1, &barrier);
            D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
            src.pResource = image;
            src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dst.pResource = output;
            dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            dst.PlacedFootprint.Footprint = {format, 384, 261, 1, 1536};
            e->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            barrier.Transition = {image, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON};
            e->ResourceBarrier(1, &barrier);
        });
        return true;
    }

    // The harness submits directly to the engine. Supply the shell's completion only after a real queue wait.
    bool completed() {
        if (!copy_context) return true;
        native12::PresentCopyListMark* mark = nullptr;
        const unsigned before = kernel.count;
        native12::PresentCopyTicket ticket{};
        if (engine_ddi::present_copy_list_mark(engine, list, &mark) != S_OK || !mark || !mark->take(&ticket) ||
            present.copy_signal(kQueueContext, ticket) != S_OK || kernel.count != before + 1 ||
            !kernel.is(before, 'S', kQueueContext, ticket.slot->fence, ticket.value)) return false;
        kernel.value(ticket.slot->fence) = ticket.value;
        return true;
    }

    void retire() {
        native12::PresentCopySlot* slots[native12::kPresentCopySurfacesPerSource]{};
        unsigned count = 0;
        const HRESULT hr = engine_ddi::present_copy_slots(engine, source, slots, native12::kPresentCopySurfacesPerSource,
                                                          &count);
        check((hr == S_OK || hr == S_FALSE) && present.retire(slots, count, 1000) == S_OK &&
                  present.close(1000) == S_OK && !kernel.fences_live && !kernel.contexts_live,
              "window Blt: retire every reader, copy fence and context before source destroy");
    }
};

} // namespace
} // namespace harness
