// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round trip 8, BD-075: the shared surface's create (boundary r5, engine ABI 1.3 V13), RuntimeBacked on the stub
// shell. Nothing in the D3D12 DDI says that a resource is shared, so the create cannot be steered by the
// description: it asks for the ordinary allocation shape with kMemoryShareable set when the description is inside
// the shareable envelope, and only the shell's kShareRequired - the runtime's refusal, in the lab - makes it ask the
// engine for a linear image and try again. This test plays that refusal with StubMemory::refuse_shareable and
// checks what each attempt asked for, that the surface the second attempt produced renders and reads back texel for
// texel, and that every description outside the envelope still asks once for ordinary memory.
#include "harness.h"
#include "window-blt.h"

#include "../../../../contract/bc250_shared_resource_alloc.h"
#include "../../../../contract/bc250_shared_surface.h"

#include <algorithm>
#include <cstring>

namespace harness {
namespace {

struct Shape {
    UINT width;
    UINT height;
    DXGI_FORMAT format;
    UINT16 mips = 1;
    UINT samples = 1;
    UINT flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET | D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE;
    D3D12DDI_CPU_PAGE_PROPERTY cpu = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
    D3D12DDI_MEMORY_POOL pool = D3D12DDI_MEMORY_POOL_L1;
    UINT16 slices = 1;
    const DXGI_FORMAT* castable = nullptr;
    UINT castables = 0;
};

D3D12DDIARG_CREATERESOURCE_0088 description(const Shape& s) {
    D3D12DDIARG_CREATERESOURCE_0088 res{};
    res.ResourceType = D3D12DDI_RT_TEXTURE2D;
    res.Width = s.width;
    res.Height = s.height;
    res.DepthOrArraySize = s.slices;
    res.MipLevels = s.mips;
    res.Format = s.format;
    res.SampleDesc = {s.samples, 0};
    res.Layout = D3D12DDI_TL_UNDEFINED;
    res.Flags = static_cast<D3D12DDI_RESOURCE_FLAGS_0003>(s.flags);
    res.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_COMMON;
    res.NumCastableFormats = s.castables;
    res.pCastableFormats = s.castable;
    return res;
}

// An ordinary committed texture: the runtime sizes its heap from the tiled answer, because it has no idea that this
// resource is about to be shared either.
HRESULT create_shared(Env& env, Device& device, const Shape& s, Buffer& out, bool primary = false) {
    out = Buffer{};
    const D3D12DDIARG_CREATERESOURCE_0088 res = description(s);
    D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info{};
    const auto opt = primary ? D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_PRIMARY : D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE;
    env.core.pfnCheckResourceAllocationInfo(device.h(), &res, opt, 0, 1, &info);
    if (!info.ResourceDataSize || info.ResourceDataSize == UINT64_MAX) return E_FAIL;
    D3D12DDIARG_CREATEHEAP_0001 heap{};
    heap.ByteSize = info.ResourceDataSize;
    heap.Alignment = 0;
    heap.CPUPageProperty = s.cpu;
    heap.MemoryPool = s.pool;
    heap.Flags = (s.flags & (D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET | D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL))
                     ? D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES
                     : D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
    if (primary) heap.Flags |= D3D12DDI_HEAP_FLAG_PRIMARY;
    heap.CreationNodeMask = 1;
    heap.VisibleNodeMask = 1;
    const D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes =
        env.core.pfnCalcPrivateHeapAndResourceSizes(device.h(), &heap, &res, D3D12DDI_HPROTECTEDRESOURCESESSION_0030{});
    out.heap = env.storage.alloc(sizes.Heap);
    out.resource = env.storage.alloc(sizes.Resource);
    if (!out.heap || !out.resource) return E_OUTOFMEMORY;
    return env.core.pfnCreateHeapAndResource(device.h(), &heap, out.hheap(), D3D12DDI_HRTRESOURCE{&out.rt}, &res, nullptr,
                                             D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, out.hres());
}

constexpr UINT align_up(UINT value, UINT to) { return (value + to - 1) / to * to; }

UINT texel_bytes(DXGI_FORMAT format) {
    // The record row (BD-408): an X view has the bytes a pixel of its storage row.
    const AMDGPU_WDDM_SURFACE_FORMAT* row = Bc250SharedSurfaceRecordFormat(static_cast<unsigned long>(format));
    return row ? row->bytes_per_pixel : 0;
}

// Clears the shared surface through a render target view, copies it into a READBACK buffer and compares every texel
// with the word the clear writes to memory. The surface is linear, so this also says that the engine placed the
// image the record's pitch describes.
void round_trip(Env& env, Device& device, engine_ddi::EngineQueue* queue, const Shape& s, const Buffer& target,
                const FLOAT colour[4], UINT64 expected, UINT64 mask = ~UINT64{0}, WindowBlt* blt = nullptr) {
    const UINT bpp = texel_bytes(s.format);
    const UINT pitch = align_up(s.width * bpp, 256);
    Buffer readback;
    HRESULT hr = create_buffer(env, device, HeapKind::Readback, UINT64{pitch} * s.height, false, readback);
    D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 heap_args{D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, 1,
                                                      D3D12DDI_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    void* heap_storage = env.storage.alloc(env.core.pfnCalcPrivateDescriptorHeapSize(device.h(), &heap_args));
    const D3D12DDI_HDESCRIPTORHEAP hheap{heap_storage};
    const HRESULT hr_h = heap_storage ? env.core.pfnCreateDescriptorHeap(device.h(), &heap_args, hheap) : E_OUTOFMEMORY;
    D3D12DDI_CPU_DESCRIPTOR_HANDLE rtv{};
    if (hr_h == S_OK) rtv = env.core.pfnGetCPUDescriptorHandleForHeapStart(device.h(), hheap);
    const uint32_t errors = device.shell.device_errors;
    if (rtv.ptr) {
        D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 view{};
        view.hDrvResource = target.hres();
        view.Format = s.format;
        view.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
        view.Tex2D = {0, 0, 1, 0};
        env.core.pfnCreateRenderTargetView(device.h(), &view, rtv);
    }
    const bool ready = hr == S_OK && hr_h == S_OK && rtv.ptr && device.shell.device_errors == errors;
    checkf(ready, "shared create %ux%u: READBACK buffer, RTV heap and view (hr %08lx %08lx)", s.width, s.height,
           static_cast<unsigned long>(hr), static_cast<unsigned long>(hr_h));
    Recording rec;
    const HRESULT hr_rec = ready ? open_recording(env, device, D3D12DDI_COMMAND_QUEUE_FLAG_3D, rec) : E_ABORT;
    if (hr_rec == S_OK) {
        const D3D12DDI_COMMAND_LIST_FUNCS_3D_0092& t = env.lists[rec.table];
        const D3D12DDIARG_RESOURCE_BARRIER_0022 to_target =
            transition(target, D3D12DDI_RESOURCE_STATE_COMMON, D3D12DDI_RESOURCE_STATE_RENDER_TARGET);
        t.pfnResourceBarrier(rec.hlist(), 1, &to_target);
        t.pfnClearRenderTargetView(rec.hlist(), rtv, colour, 0, nullptr);
        if (blt) {
            const auto to_present = transition(target, D3D12DDI_RESOURCE_STATE_RENDER_TARGET,
                                                D3D12DDI_RESOURCE_STATE_COMMON);
            t.pfnResourceBarrier(rec.hlist(), 1, &to_present);
            check(blt->read_selected(rec.hlist(), s.format, readback),
                  "window Blt: read the actual source with the opened destination, context and ticket");
        } else {
            const D3D12DDIARG_RESOURCE_BARRIER_0022 to_source =
                transition(target, D3D12DDI_RESOURCE_STATE_RENDER_TARGET, D3D12DDI_RESOURCE_STATE_COPY_SOURCE);
            t.pfnResourceBarrier(rec.hlist(), 1, &to_source);
            const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT footprint{s.format, s.width, s.height, 1, pitch,
                                                                            pitch * s.height};
            D3D12DDIARG_BUFFER_PLACEMENT dst{}, src{};
            dst.BaseAddress.UMD = {readback.hres(), 0};
            src.BaseAddress.UMD = {target.hres(), 0};
            t.pfnCopyTextureRegion(rec.hlist(), &dst, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &footprint}, 0, 0, 0,
                                   &src, {D3D12DDI_RL_SELECT_SUBRESOURCE, nullptr}, nullptr);
        }
        t.pfnCloseCommandList(rec.hlist());
        const D3D12DDI_HCOMMANDLIST lists[] = {rec.hlist()};
        hr = engine_ddi::execute_command_lists(queue, 1, lists);
        checkf(hr == S_OK && !device.shell.list_errors, "shared create %ux%u: clear and copy executed (hr %08lx)",
               s.width, s.height, static_cast<unsigned long>(hr));
        const bool idle = wait_queue_idle(env, queue, "shared create");
        if (blt) check(hr == S_OK && idle && blt->completed(), "window Blt: execute and complete the selected frame");
        void* cpu = nullptr;
        hr = env.core.pfnMapHeap(device.h(), readback.hheap(), &cpu);
        if (hr == S_OK && cpu) {
            UINT bad = 0;
            for (UINT y = 0; y < s.height; ++y) {
                const BYTE* row = static_cast<const BYTE*>(cpu) + UINT64{pitch} * y;
                for (UINT x = 0; x < s.width; ++x) {
                    UINT64 texel = 0;
                    std::memcpy(&texel, row + UINT64{bpp} * x, bpp);
                    bad += (texel & mask) != (expected & mask) ? 1u : 0u;
                }
            }
            checkf(bad == 0, "shared create %ux%u: every texel reads %0*llx (%u of %u differ)", s.width, s.height,
                   static_cast<int>(bpp * 2), static_cast<unsigned long long>(expected), bad, s.width * s.height);
            env.core.pfnUnmapHeap(device.h(), readback.hheap());
        } else {
            checkf(false, "shared create %ux%u: MapHeap of the READBACK heap (hr %08lx)", s.width, s.height,
                   static_cast<unsigned long>(hr));
        }
    } else if (blt) {
        check(false, "window Blt: open frame recording");
    }
    destroy_recording(env, device, rec);
    if (hr_h == S_OK) env.core.pfnDestroyDescriptorHeap(device.h(), hheap);
    if (readback.resource) destroy_buffer(env, device, readback);
}

// #62. Give the same private X8 target the shell answers for Linear and for an accepted Probe.
// The heap-import test exercises the actual policies. This harness supplies their results through StubMemory.
void window_blt(Env& env, Device& device, StubMemory& m, engine_ddi::EngineQueue* queue) {
    Buffer dst;
    const HRESULT opened = open_window_destination(env, device, WindowBlt::opened, dst);
    check(opened == S_OK && m.last_adopt_handle == WindowBlt::opened, "window Blt: open the A8 destination");
    if (opened != S_OK) return;
    const FLOAT red[4] = {1, 0, 0, 1}, blue[4] = {0, 0, 1, 1};
    enum class Source { Linear, Probe, Primary };
    for (const auto kind : {Source::Linear, Source::Probe, Source::Primary}) {
        const bool primary = kind == Source::Primary;
        const Shape s{384, 261, primary ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_B8G8R8X8_UNORM};
        Buffer target;
        const auto retries = m.share_required;
        m.refuse_shareable = kind == Source::Linear;
        const HRESULT created = create_shared(env, device, s, target, primary);
        m.refuse_shareable = false;
        checkf(created == S_OK, "window Blt: create the %s source (hr %08lx)",
               primary ? "primary" : kind == Source::Linear ? "Linear" : "Probe", static_cast<unsigned long>(created));
        if (created != S_OK) continue;
        const bool linear = kind != Source::Probe;
        const uint32_t flags = engine_ddi::kMemoryDedicated |
            (primary ? engine_ddi::kMemoryPrimary : engine_ddi::kMemoryShareable) |
            (linear ? engine_ddi::kMemoryLinearSurface : 0u);
        check(m.share_required == retries + (kind == Source::Linear ? 1u : 0u) && m.last_flags == flags &&
                  (linear ? m.last_row_pitch == 1536 && m.last_byte_size == 405504 : !m.last_row_pitch),
              "window Blt: Linear, Probe and primary sources have the requested layout");
        const auto allocation = m.last_allocation;
        WindowBlt blt(device, target, dst, allocation);
        round_trip(env, device, queue, s, target, red, 0x00ff0000, 0x00ffffff, &blt);
        round_trip(env, device, queue, s, target, blue, 0x000000ff, 0x00ffffff, &blt);
        blt.retire();
        if (linear) {
            D3DKMT_HANDLE owner = 0;
            void* cookie = nullptr;
            check(engine_ddi::destroy_owner_allocation(device.context, target.hheap(), target.hres(), &owner,
                                                       &cookie) == S_OK && owner == allocation && cookie == &m,
                  "window Blt: the original runtime resource still owns the linear allocation");
        }
        destroy_buffer(env, device, target);
        check(!device.context->present_copy_bytes.load(), "window Blt: all copy surfaces released");
    }
    destroy_buffer(env, device, dst);
}

// One description outside the shareable envelope: one request with ordinary flags, no retry, whether the create then
// succeeds or is refused for a reason of its own (a texture on a CPU-visible heap is refused by the shell, and the
// slot reports that as E_OUTOFMEMORY). What matters here is the shape of the request and the absence of a retry.
void outside(Env& env, Device& device, StubMemory& m, const Shape& s, const char* what) {
    Buffer plain;
    const uint32_t allocations = m.allocations, shared = m.share_required;
    const HRESULT hr = create_shared(env, device, s, plain);
    checkf((hr == S_OK || hr == E_OUTOFMEMORY) && m.allocations == allocations + 1 && m.share_required == shared &&
               m.last_flags == engine_ddi::kMemoryDedicated && !m.last_row_pitch && !m.last_layout_size,
           "shared create: %s asks once for ordinary memory and is never retried (hr %08lx, flags %x, retries %u)",
           what, static_cast<unsigned long>(hr), m.last_flags, m.share_required - shared);
    if (hr == S_OK) destroy_buffer(env, device, plain);
}

} // namespace

void test_shared_create(Env& env) {
    StubMemory m;
    check(load_stub(env, m), "shared create: GetVulkanHandles and the stub shell's Vulkan entry points");
    if (!m.address) return;
    Device device;
    device.shell.memory = &m;
    HRESULT hr = open_device(env, device, stub_allocate, stub_free, nullptr, stub_adopt);
    checkf(hr == S_OK && device.context, "shared create: device context in RuntimeBacked mode (hr %08lx)",
           static_cast<unsigned long>(hr));
    if (hr != S_OK) return;
    BC250_VKD3D_COMMAND_QUEUE_DESC qdesc{sizeof(qdesc), D3D12_COMMAND_LIST_TYPE_DIRECT, 0, 0, 0};
    engine_ddi::EngineQueue* queue = nullptr;
    hr = engine_ddi::create_engine_queue(device.context, &qdesc, &queue, &queue);
    checkf(hr == S_OK && queue, "shared create: create_engine_queue DIRECT (hr %08lx)", static_cast<unsigned long>(hr));
    if (hr != S_OK) return;

    // Before the refusal: the same description asks once, with the shareable flag, and gets its memory. The flag
    // alone changes nothing about the allocation - which is the point of attempt 1.
    {
        Buffer first;
        const uint32_t allocations = m.allocations;
        hr = create_shared(env, device, Shape{256, 256, DXGI_FORMAT_B8G8R8A8_UNORM}, first);
        checkf(hr == S_OK && m.allocations == allocations + 1 && !m.share_required &&
                   m.last_flags == (engine_ddi::kMemoryDedicated | engine_ddi::kMemoryShareable) && !m.last_row_pitch &&
                   !m.last_layout_size,
               "shared create: a shell that admits the shareable request gets one ordinary allocation (hr %08lx, "
               "flags %x)",
               static_cast<unsigned long>(hr), m.last_flags);
        if (hr == S_OK) destroy_buffer(env, device, first);
    }

    // From here the stub plays the runtime's refusal.
    m.refuse_shareable = true;
    const UINT want_second =
        engine_ddi::kMemoryDedicated | engine_ddi::kMemoryShareable | engine_ddi::kMemoryLinearSurface;
    struct Case {
        Shape shape;
        FLOAT colour[4];
        UINT64 expected;
        UINT64 mask = ~UINT64{0};               // the bytes the format defines; an X byte is undefined
    };
    // B8G8R8A8 in memory is blue first, R8G8B8A8 red first: the same word for both clears.
    // The sRGB rows are here because the wire has always admitted them and this module used to refuse them, so an
    // sRGB shared create never reached its retry at all (BD-075 review, 2026-10-06). Their clear colour is 0 and 1
    // in each channel on purpose: the sRGB transfer function maps both exactly, so the expected word needs no
    // assumption about how the hardware rounds the encoding of a value in between.
    const Case cases[] = {
        {Shape{256, 256, DXGI_FORMAT_B8G8R8A8_UNORM}, {0.2f, 0.4f, 0.6f, 1.0f}, 0xff336699u},
        {Shape{127, 79, DXGI_FORMAT_R8G8B8A8_UNORM}, {0.6f, 0.4f, 0.2f, 1.0f}, 0xff336699u},
        {Shape{200, 120, DXGI_FORMAT_R10G10B10A2_UNORM}, {0.2f, 0.4f, 0.6f, 1.0f}, 0xe66664cdu},
        {Shape{64, 48, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB}, {1.0f, 0.0f, 0.0f, 1.0f}, 0xffff0000u},
        {Shape{96, 32, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB}, {0.0f, 1.0f, 0.0f, 1.0f}, 0xff00ff00u},
        // BD-408: the HLK FlipQueue writer's shared texture, a D3D9 X8R8G8B8 texture that D3D9On12 creates as
        // B8G8R8X8_UNORM, at the lab's 624x441. It must be inside the envelope and get a linear image of the
        // engine; outside it, the create took an ordinary allocation with no record and its open was refused.
        // The fourth byte of an X format is undefined, so only the three colour bytes are compared.
        {Shape{384, 261, DXGI_FORMAT_B8G8R8X8_UNORM}, {0.2f, 0.4f, 0.6f, 1.0f}, 0x00336699u, 0x00ffffffu},
        {Shape{624, 441, DXGI_FORMAT_B8G8R8X8_UNORM}, {0.2f, 0.4f, 0.6f, 1.0f}, 0x00336699u, 0x00ffffffu},
        {Shape{64, 48, DXGI_FORMAT_B8G8R8X8_UNORM_SRGB}, {1.0f, 0.0f, 0.0f, 1.0f}, 0x00ff0000u, 0x00ffffffu},
    };
    // Every retry of this section, counted two ways: the always-on counter and the always-on line each retry
    // writes. The named risk of the whole design is a retry on an ordinary committed texture, and a trial or a game
    // can only see that if the signal does not depend on a trace build.
    const char* const retry_prefix = "shared surface: the shell requested a shareable surface";
    const uint64_t retries_before = engine_ddi::shared_surface_retries();
    const size_t retry_lines_before = refusal_lines(retry_prefix).size();
    for (const Case& c : cases) {
        const Shape& s = c.shape;
        const UINT bpp = texel_bytes(s.format);
        Buffer target;
        const uint32_t allocations = m.allocations, shared = m.share_required;
        hr = create_shared(env, device, s, target);
        const UINT64 rows = UINT64{m.last_row_pitch} * align_up(s.height, 4);
        checkf(hr == S_OK && m.share_required == shared + 1 && m.allocations == allocations + 1 &&
                   m.last_flags == want_second && m.last_type_bits && m.last_row_pitch && !(m.last_row_pitch % 16) &&
                   m.last_row_pitch >= align_up(s.width, 4) * bpp && m.last_byte_size && !(m.last_byte_size % 4096) &&
                   rows <= m.last_byte_size && m.last_layout_size && m.last_layout_size <= m.last_byte_size &&
                   m.last_alignment,
               "shared create %ux%u: the refusal is retried once as a linear surface (hr %08lx, flags %x, pitch %u, "
               "%llu bytes, layout %llu, alignment %llu)",
               s.width, s.height, static_cast<unsigned long>(hr), m.last_flags, m.last_row_pitch,
               static_cast<unsigned long long>(m.last_byte_size), static_cast<unsigned long long>(m.last_layout_size),
               static_cast<unsigned long long>(m.last_alignment));
        if (hr != S_OK) continue;
        // Only the windowed Blt source must go through the copy. The same allocation
        // is still a valid destination and belongs to this device at destroy.
        D3DKMT_HANDLE presented = 1;
        checkf(engine_ddi::present_allocation(device.context, {}, target.hres(), true, false, &presented, nullptr) == E_INVALIDARG &&
                   !presented,
               "shared create %ux%u: no direct windowed Blt", s.width, s.height);
        checkf(engine_ddi::present_allocation(device.context, {}, target.hres(), false, false, &presented, nullptr) == S_OK &&
                   presented && presented == m.last_allocation,
               "shared create %ux%u: other present forms keep the allocation", s.width, s.height);
        D3DKMT_HANDLE destination = 0, owner = 0;
        void* cookie = nullptr;
        checkf(engine_ddi::present_destination_allocation(device.context, target.hres(), &destination) == S_OK &&
                   destination == m.last_allocation,
               "shared create %ux%u: Blt destination keeps the allocation", s.width, s.height);
        checkf(engine_ddi::destroy_owner_allocation(device.context, target.hheap(), target.hres(), &owner, &cookie) ==
                   S_OK && owner == m.last_allocation && cookie == &m,
               "shared create %ux%u: destroy keeps the allocation and cookie", s.width, s.height);
        // Nothing else lives on a linear surface's memory.
        Buffer beside;
        const HRESULT placed = create_placed_buffer(env, device, target, 0, 4096, beside);
        checkf(placed == E_OUTOFMEMORY,
               "shared create %ux%u: a buffer placed on the shared surface's memory is refused (hr %08lx)", s.width,
               s.height, static_cast<unsigned long>(placed));
        round_trip(env, device, queue, s, target, c.colour, c.expected, c.mask);
        destroy_buffer(env, device, target);
    }
    {
        const size_t expected = sizeof(cases) / sizeof(cases[0]);
        const uint64_t retries = engine_ddi::shared_surface_retries() - retries_before;
        const size_t lines = refusal_lines(retry_prefix).size() - retry_lines_before;
        checkf(retries == expected && lines == expected,
               "shared create: every retry is counted once and names itself once, with no trace build (%llu "
               "retries, %zu lines, %zu creates)",
               static_cast<unsigned long long>(retries), lines, expected);
    }

    // The envelope's edges, each asking once for ordinary memory: a mip chain, an array, MSAA, a format the surface
    // format table does not compose, a depth-stencil texture, a CPU-visible heap and the L0 pool.
    {
        Shape mipped{256, 256, DXGI_FORMAT_B8G8R8A8_UNORM};
        mipped.mips = 2;
        outside(env, device, m, mipped, "a mip chain");
        Shape array{256, 256, DXGI_FORMAT_B8G8R8A8_UNORM};
        array.slices = 2;
        outside(env, device, m, array, "an array");
        Shape msaa{256, 256, DXGI_FORMAT_B8G8R8A8_UNORM};
        msaa.samples = 4;
        outside(env, device, m, msaa, "a multisampled texture");
        outside(env, device, m, Shape{256, 256, DXGI_FORMAT_R32_UINT}, "an uncomposed format");
        Shape depth{256, 256, DXGI_FORMAT_D32_FLOAT};
        depth.flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
        outside(env, device, m, depth, "a depth-stencil texture");
        Shape cpu{256, 256, DXGI_FORMAT_B8G8R8A8_UNORM};
        cpu.cpu = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
        cpu.pool = D3D12DDI_MEMORY_POOL_L0;
        outside(env, device, m, cpu, "a CPU-visible heap");
        Shape system{256, 256, DXGI_FORMAT_B8G8R8A8_UNORM};
        system.pool = D3D12DDI_MEMORY_POOL_L0;
        outside(env, device, m, system, "the L0 pool");
        // BD-408: the X views have exactly one record form. A typeless format names no encoding, and a cast from
        // an X view to an A view would read the undefined fourth byte as alpha.
        outside(env, device, m, Shape{256, 256, DXGI_FORMAT_B8G8R8X8_TYPELESS}, "B8G8R8X8_TYPELESS");
        static const DXGI_FORMAT to_alpha[] = {DXGI_FORMAT_B8G8R8A8_UNORM};
        Shape cast{256, 256, DXGI_FORMAT_B8G8R8X8_UNORM};
        cast.castable = to_alpha;
        cast.castables = 1;
        outside(env, device, m, cast, "B8G8R8X8_UNORM castable to B8G8R8A8_UNORM");
        // BD-408: a texture with simultaneous access, the translation layer's mark of a shared resource, that is
        // outside the envelope names itself once at its create. One without the flag, and one inside the envelope
        // with it, write no such line.
        const char* const hint = "shared surface: a texture with simultaneous access is outside";
        const size_t hints = refusal_lines(hint).size();
        Shape marked{256, 256, DXGI_FORMAT_B8G8R8X8_TYPELESS};
        marked.flags |= D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS;
        outside(env, device, m, marked, "a typeless texture with simultaneous access");
        const std::vector<std::string> after = refusal_lines(hint);
        checkf(after.size() == hints + 1 && after.back().find("format 92, 256x256") != std::string::npos,
               "shared create: a simultaneous-access texture outside the envelope writes one hint line (%zu lines, %s)",
               after.size() - hints, after.size() > hints ? after.back().c_str() : "none");
        Shape inside{64, 64, DXGI_FORMAT_B8G8R8A8_UNORM};
        inside.flags |= D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS;
        Buffer in_envelope;
        hr = create_shared(env, device, inside, in_envelope);
        if (hr == S_OK) destroy_buffer(env, device, in_envelope);
        checkf(hr == S_OK && refusal_lines(hint).size() == hints + 1,
               "shared create: inside the envelope, simultaneous access writes no hint line (hr %08lx)",
               static_cast<unsigned long>(hr));
    }

    // A heap alone never asks to share: there is no resource to describe and nothing to place in it yet.
    {
        Buffer heap_only;
        const uint32_t allocations = m.allocations, shared = m.share_required;
        hr = create_heap_alone(env, device, HeapKind::Default, 256 * 1024, heap_only);
        checkf(hr == S_OK && m.allocations == allocations + 1 && m.share_required == shared && !m.last_flags,
               "shared create: a heap without a resource asks for plain memory (hr %08lx, flags %x)",
               static_cast<unsigned long>(hr), m.last_flags);
        if (hr == S_OK) destroy_buffer(env, device, heap_only);
    }

    window_blt(env, device, m, queue);
    checkf(m.frees == m.allocations + m.adoptions, "shared create: all imports returned (%u of %u)", m.frees,
           m.allocations + m.adoptions);
    check(engine_ddi::destroy_engine_queue(queue) == engine_ddi::QueueClose::Retired,
          "shared create: destroy_engine_queue reports Retired");
    uint32_t live = UINT32_MAX;
    hr = engine_ddi::destroy_device_context(device.context, &live);
    checkf(hr == S_OK && live == 0 && !device.shell.device_errors && !device.shell.list_errors,
           "shared create: destroy_device_context S_OK with no live object and no error (hr %08lx, %u live, %u device "
           "errors)",
           static_cast<unsigned long>(hr), live, device.shell.device_errors);

    // BD-435: shared UAV textures with simultaneous access outside the LB7A COMPOSED envelope (HLK 5e82cf1e
    // WGF11PixelShader: R32_UINT / R32_SINT, 120x1 and 30x1, heap flags 0xa6). On a device with a known identity,
    // the create must take the ENGINE LAYOUT form (linear image + S26R record + BC2A shared blob) instead of
    // leaving the texture outside the envelope with a bare BC2A allocation that pfnOpenHeapAndResource refuses.
    {
        StubMemory em;
        if (!load_stub(env, em) || !em.address) return;
        Device edev;
        edev.shell.memory = &em;
        HRESULT ehr = open_device(env, edev, stub_allocate, stub_free, nullptr, stub_adopt);
        checkf(ehr == S_OK && edev.context, "bd435: device context in RuntimeBacked mode (hr %08lx)",
               static_cast<unsigned long>(ehr));
        if (ehr != S_OK) return;
        engine_ddi::DeviceIdentity id{};
        id.size = sizeof(id);
        for (uint8_t i = 0; i < 16; ++i) {
            id.device_uuid[i] = static_cast<uint8_t>(0x43u + i);
            id.driver_uuid[i] = static_cast<uint8_t>(0x80u + i);
        }
        check(engine_ddi::set_device_identity(edev.context, &id) == S_OK, "bd435: set_device_identity");
        BC250_VKD3D_COMMAND_QUEUE_DESC eqdesc{sizeof(eqdesc), D3D12_COMMAND_LIST_TYPE_DIRECT, 0, 0, 0};
        engine_ddi::EngineQueue* equeue = nullptr;
        ehr = engine_ddi::create_engine_queue(edev.context, &eqdesc, &equeue, &equeue);
        checkf(ehr == S_OK && equeue, "bd435: create_engine_queue DIRECT (hr %08lx)", static_cast<unsigned long>(ehr));
        if (ehr != S_OK) return;

        struct Bd435Case {
            DXGI_FORMAT format;
            UINT width;
            UINT height;
            UINT flags;
            const char* label;
        };
        const UINT kSrvUavSim = D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE |
                                D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
                                D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS;
        const UINT kUavOnlySim =
            D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS | D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS;
        const Bd435Case bd435_cases[] = {
            {DXGI_FORMAT_R32_UINT, 120, 1, kSrvUavSim, "R32_UINT 120x1 SRV+UAV+SIM"},
            {DXGI_FORMAT_R32_UINT, 30, 1, kSrvUavSim, "R32_UINT 30x1 SRV+UAV+SIM"},
            {DXGI_FORMAT_R32_SINT, 120, 1, kSrvUavSim, "R32_SINT 120x1 SRV+UAV+SIM"},
            {DXGI_FORMAT_R32_SINT, 30, 1, kSrvUavSim, "R32_SINT 30x1 SRV+UAV+SIM"},
            {DXGI_FORMAT_R32_UINT, 30, 1, kUavOnlySim, "R32_UINT 30x1 UAV+SIM"},
        };
        const char* const hint_prefix = "shared surface: a texture with simultaneous access is outside";
        const D3D12DDI_HEAP_FLAGS kHeapFlagsA6 = static_cast<D3D12DDI_HEAP_FLAGS>(
            D3D12DDI_HEAP_FLAG_BUFFERS | D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES | D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES
#if defined(D3D12DDI_BUILD_VERSION_0119)
            | D3D12DDI_HEAP_FLAG_0115_IMPLICIT
#endif
        );
        for (const Bd435Case& tc : bd435_cases) {
            D3D12DDIARG_CREATERESOURCE_0088 res{};
            res.ResourceType = D3D12DDI_RT_TEXTURE2D;
            res.Width = tc.width;
            res.Height = tc.height;
            res.DepthOrArraySize = 1;
            res.MipLevels = 1;
            res.Format = tc.format;
            res.SampleDesc = {1, 0};
            res.Layout = D3D12DDI_TL_UNDEFINED;
            res.Flags = static_cast<D3D12DDI_RESOURCE_FLAGS_0003>(tc.flags);
            res.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_COMMON;

            D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info{};
            env.core.pfnCheckResourceAllocationInfo(edev.h(), &res, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 0, 1,
                                                    &info);
            D3D12DDIARG_CREATEHEAP_0001 heap{};
            heap.ByteSize = info.ResourceDataSize;
            heap.Alignment = 0;
            heap.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
            heap.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
            heap.Flags = kHeapFlagsA6;
            heap.CreationNodeMask = 1;
            heap.VisibleNodeMask = 1;

            const D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes = env.core.pfnCalcPrivateHeapAndResourceSizes(
                edev.h(), &heap, &res, D3D12DDI_HPROTECTEDRESOURCESESSION_0030{});
            Buffer created;
            created.heap = env.storage.alloc(sizes.Heap);
            created.resource = env.storage.alloc(sizes.Resource);
            const size_t hints_before = refusal_lines(hint_prefix).size();
            ehr = env.core.pfnCreateHeapAndResource(edev.h(), &heap, created.hheap(),
                                                    D3D12DDI_HRTRESOURCE{&created.rt}, &res, nullptr,
                                                    D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, created.hres());
            const size_t hints_after = refusal_lines(hint_prefix).size();
            const BC250_SHARED_RESOURCE rec = em.last_engine_layout_record;
            const uint32_t want_flags = engine_ddi::kMemoryDedicated | engine_ddi::kMemoryEngineLayout;
            checkf(ehr == S_OK && hints_after == hints_before && em.last_flags == want_flags &&
                       em.last_type_bits != 0 && em.last_engine_layout_bytes == BC250_SHARED_RESOURCE_BYTES &&
                       Bc250SharedResourceWhyOk(Bc250SharedResourceRecordWhy(&rec)) &&
                       rec.Dimension == BC250_SHARED_RESOURCE_TEXTURE2D && rec.Width == tc.width &&
                       rec.Height == tc.height && rec.Format == static_cast<uint32_t>(tc.format) &&
                       rec.CreatorApi == BC250_SR_CREATOR_D3D12 && rec.Tiling == BC250_SR_VK_TILING_LINEAR &&
                       std::memcmp(rec.DeviceUuid, id.device_uuid, 16) == 0,
                   "bd435 %s: created as ENGINE LAYOUT linear texture without outside-envelope hint (hr %08lx, hints "
                   "+%zu, flags 0x%x, types 0x%x, rec bytes %u)",
                   tc.label, static_cast<unsigned long>(ehr), hints_after - hints_before, em.last_flags,
                   em.last_type_bits, em.last_engine_layout_bytes);

            if (ehr == S_OK) {
                // No placed resource may share an ENGINE LAYOUT texture's dedicated linear heap.
                Buffer beside;
                const HRESULT placed = create_placed_buffer(env, edev, created, 0, 4096, beside);
                checkf(placed == E_OUTOFMEMORY, "bd435 %s: placed resource on engine-layout texture refused (hr %08lx)",
                       tc.label, static_cast<unsigned long>(placed));
                if (SUCCEEDED(placed)) destroy_buffer(env, edev, beside);

                // Copy pattern into the created linear texture and read it back word for word.
                const UINT pitch = align_up(tc.width * 4u, 256u);
                const UINT64 buf_bytes = UINT64{pitch} * tc.height;
                Buffer upload, readback;
                const HRESULT hr_up = create_buffer(env, edev, HeapKind::Upload, buf_bytes, false, upload);
                const HRESULT hr_rb = create_buffer(env, edev, HeapKind::Readback, buf_bytes, false, readback);
                void* cpu = nullptr;
                HRESULT hr_map = hr_up == S_OK ? env.core.pfnMapHeap(edev.h(), upload.hheap(), &cpu) : E_ABORT;
                if (hr_map == S_OK && cpu) {
                    auto* words = static_cast<UINT32*>(cpu);
                    for (UINT x = 0; x < tc.width; ++x) words[x] = 0x43500000u ^ (x * 1664525u + tc.width);
                    env.core.pfnUnmapHeap(edev.h(), upload.hheap());
                }
                Recording rec_list;
                const HRESULT hr_rec = hr_up == S_OK && hr_rb == S_OK && hr_map == S_OK
                                           ? open_recording(env, edev, D3D12DDI_COMMAND_QUEUE_FLAG_3D, rec_list)
                                           : E_ABORT;
                UINT bad = tc.width;
                HRESULT hr_run = E_ABORT;
                if (hr_rec == S_OK) {
                    const D3D12DDI_COMMAND_LIST_FUNCS_3D_0092& t = env.lists[rec_list.table];
                    const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT footprint{
                        tc.format, tc.width, tc.height, 1, pitch, pitch * tc.height};
                    D3D12DDIARG_BUFFER_PLACEMENT p_up{}, p_tex{}, p_rb{};
                    p_up.BaseAddress.UMD = {upload.hres(), 0};
                    p_tex.BaseAddress.UMD = {created.hres(), 0};
                    p_rb.BaseAddress.UMD = {readback.hres(), 0};
                    const D3D12DDIARG_RESOURCE_BARRIER_0022 to_dst =
                        transition(created, D3D12DDI_RESOURCE_STATE_COMMON, D3D12DDI_RESOURCE_STATE_COPY_DEST);
                    t.pfnResourceBarrier(rec_list.hlist(), 1, &to_dst);
                    t.pfnCopyTextureRegion(rec_list.hlist(), &p_tex, {D3D12DDI_RL_SELECT_SUBRESOURCE, nullptr}, 0, 0, 0,
                                           &p_up, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &footprint},
                                           nullptr);
                    const D3D12DDIARG_RESOURCE_BARRIER_0022 to_src =
                        transition(created, D3D12DDI_RESOURCE_STATE_COPY_DEST, D3D12DDI_RESOURCE_STATE_COPY_SOURCE);
                    t.pfnResourceBarrier(rec_list.hlist(), 1, &to_src);
                    t.pfnCopyTextureRegion(rec_list.hlist(), &p_rb,
                                           {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &footprint}, 0, 0, 0,
                                           &p_tex, {D3D12DDI_RL_SELECT_SUBRESOURCE, nullptr}, nullptr);
                    t.pfnCloseCommandList(rec_list.hlist());
                    const D3D12DDI_HCOMMANDLIST lists[] = {rec_list.hlist()};
                    hr_run = engine_ddi::execute_command_lists(equeue, 1, lists);
                    wait_queue_idle(env, equeue, "bd435 copy");
                    cpu = nullptr;
                    hr_map = env.core.pfnMapHeap(edev.h(), readback.hheap(), &cpu);
                    if (hr_map == S_OK && cpu) {
                        bad = 0;
                        const auto* words = static_cast<const UINT32*>(cpu);
                        for (UINT x = 0; x < tc.width; ++x)
                            bad += words[x] != (0x43500000u ^ (x * 1664525u + tc.width)) ? 1u : 0u;
                        env.core.pfnUnmapHeap(edev.h(), readback.hheap());
                    }
                }
                checkf(hr_run == S_OK && hr_map == S_OK && !bad && !edev.shell.list_errors,
                       "bd435 %s: linear texture upload and readback match (%u of %u texels differ)", tc.label, bad,
                       tc.width);
                destroy_recording(env, edev, rec_list);
                if (readback.resource) destroy_buffer(env, edev, readback);
                if (upload.resource) destroy_buffer(env, edev, upload);

                // Round-trip open: pass the creator's exact S26R record and its BC2A shared blob to OpenHeapAndResource.
                bc250_umd_alloc_private shared_blob{};
                check(Bc250SharedResourceAllocInit(&shared_blob, &rec) == 1,
                      "bd435: creator's S26R record builds a valid BC2A shared blob");
                D3DDDI_OPENALLOCATIONINFO open_info{};
                open_info.hAllocation = 0x50000435u;
                open_info.pPrivateDriverData = &shared_blob;
                open_info.PrivateDriverDataSize = sizeof(shared_blob);
                D3D12DDIARG_OPENHEAP_0003 open_args{};
                open_args.NumAllocations = 1;
                open_args.pOpenAllocationInfo = &open_info;
                open_args.pPrivateDriverData = const_cast<BC250_SHARED_RESOURCE*>(&rec);
                open_args.PrivateDriverDataSize = sizeof(rec);
                open_args.InitialResourceState = D3D12DDI_RESOURCE_STATE_COMMON;
                const D3D12DDI_HEAP_AND_RESOURCE_SIZES open_sizes = env.core.pfnCalcPrivateOpenedHeapAndResourceSizes(
                    edev.h(), &open_args, D3D12DDI_HPROTECTEDRESOURCESESSION_0030{});
                Buffer opened;
                opened.heap = env.storage.alloc(open_sizes.Heap);
                opened.resource = env.storage.alloc(open_sizes.Resource);
                const uint32_t adopts_before = em.adoptions, allocs_before = em.allocations;
                const HRESULT ohr = env.core.pfnOpenHeapAndResource(
                    edev.h(), &open_args, opened.hheap(), D3D12DDI_HRTRESOURCE{&opened.rt},
                    D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, opened.hres());
                checkf(ohr == S_OK && em.adoptions == adopts_before + 1 && em.allocations == allocs_before,
                       "bd435 %s: OpenHeapAndResource round-trip adopts creator's S26R+BC2A (hr %08lx, +%u adopts)",
                       tc.label, static_cast<unsigned long>(ohr), em.adoptions - adopts_before);
                if (ohr == S_OK) destroy_buffer(env, edev, opened);
                destroy_buffer(env, edev, created);
            }
        }

        // Control 1: an ordinary R32_UINT UAV texture WITHOUT simultaneous access stays on the ordinary OPTIMAL path.
        {
            Shape priv{120, 1, DXGI_FORMAT_R32_UINT};
            priv.flags = D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE | D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
            Buffer plain;
            const uint32_t allocs_before = em.allocations;
            ehr = create_shared(env, edev, priv, plain);
            checkf(ehr == S_OK && em.allocations == allocs_before + 1 && em.last_flags == engine_ddi::kMemoryDedicated &&
                       em.last_engine_layout_bytes == 0,
                   "bd435 control: R32_UINT without simultaneous access stays ordinary OPTIMAL (hr %08lx, flags 0x%x, "
                   "rec bytes %u)",
                   static_cast<unsigned long>(ehr), em.last_flags, em.last_engine_layout_bytes);
            if (ehr == S_OK) destroy_buffer(env, edev, plain);
        }

        // Control 2: a simultaneous-access texture outside both envelopes (castable format list) still falls back to
        // ordinary creation and writes the BD-408 hint line.
        {
            static const DXGI_FORMAT cast_list[] = {DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32_SINT};
            Shape unshareable{30, 1, DXGI_FORMAT_R32_TYPELESS};
            unshareable.flags = kSrvUavSim;
            unshareable.castable = cast_list;
            unshareable.castables = 2;
            const size_t hints_before = refusal_lines(hint_prefix).size();
            Buffer plain;
            ehr = create_shared(env, edev, unshareable, plain);
            const size_t hints_after = refusal_lines(hint_prefix).size();
            checkf(ehr == S_OK && em.last_flags == engine_ddi::kMemoryDedicated && em.last_engine_layout_bytes == 0 &&
                       hints_after == hints_before + 1,
                   "bd435 control: simultaneous-access texture with castable formats falls back and logs hint (hr "
                   "%08lx, flags 0x%x, hints +%zu)",
                   static_cast<unsigned long>(ehr), em.last_flags, hints_after - hints_before);
            if (ehr == S_OK) destroy_buffer(env, edev, plain);
        }

        checkf(em.frees == em.allocations + em.adoptions,
               "bd435: every allocation and adopt returned through free_memory (%u frees, %u allocs, %u adopts)",
               em.frees, em.allocations, em.adoptions);
        check(engine_ddi::destroy_engine_queue(equeue) == engine_ddi::QueueClose::Retired,
              "bd435: destroy_engine_queue reports Retired");
        uint32_t elive = UINT32_MAX;
        ehr = engine_ddi::destroy_device_context(edev.context, &elive);
        checkf(ehr == S_OK && elive == 0 && !edev.shell.device_errors && !edev.shell.list_errors,
               "bd435: destroy_device_context S_OK (hr %08lx, %u live)", static_cast<unsigned long>(ehr), elive);
    }
}

} // namespace harness
