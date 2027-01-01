// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round trip 9, BD-075: the shared surface's open (boundary r5), RuntimeBacked on the stub shell. The runtime opens
// an allocation another process (or the D3D11 shell) created and hands the two private-data records with it:
// D3D12DDIARG_OPENHEAP_0003 carries no resource description, so those records are the whole description. The test
// writes them with the one writer of the format (bc250_shared_surface.h), as a create does, opens them, and checks
// that the open borrowed its memory - one adopt, no allocate callback, the handle the runtime gave - that the opened
// resource reads and writes like any other texture, and that its destroy frees the import without deallocating an
// allocation this driver never created. Every malformed record is refused with nothing constructed.
// BD-373: the same for a buffer and a LINEAR texture of the ENGINE LAYOUT form (S26R + BC2A, engine_layout_open
// below).
#include "harness.h"
#include "../shared-resource.h"

#include "../../../../contract/bc250_shared_resource_alloc.h"
#include "../../../../contract/bc250_shared_surface.h"

#include <algorithm>
#include <cstring>

namespace harness {
namespace {

struct Surface {
    UINT width = 256;
    UINT height = 256;
    DXGI_FORMAT format = DXGI_FORMAT_B8G8R8A8_UNORM;
    UINT pitch = 0;                             // the creator's row pitch
    UINT64 size = 0;                            // and its backing size
    UINT bind = BC250_SHARED_BIND_SHADER_RESOURCE | BC250_SHARED_BIND_RENDER_TARGET;
    UINT shared = 1;
    UINT access = 0;
    UINT misc = 0;
};

// The records a creator published for this surface, written exactly as the shell's allocation request writes them.
bool records(const Surface& s, BC250_WDDM_ALLOCATION_PRIVATE& allocation, BC250_SURFACE_RESOURCE_PRIVATE& resource) {
    // The record row (BD-408): an X view carries the LB7A format of its storage row.
    const AMDGPU_WDDM_SURFACE_FORMAT* row = Bc250SharedSurfaceRecordFormat(static_cast<unsigned long>(s.format));
    if (!row) return false;
    BC250_SHARED_SURFACE shared{};
    shared.Width = s.width;
    shared.Height = s.height;
    shared.Pitch = s.pitch;
    shared.DxgiFormat = static_cast<unsigned long>(s.format);
    shared.D3dDdiFormat = row->d3dddi;
    shared.BindFlags = s.bind;
    shared.BytesPerPixel = row->bytes_per_pixel;
    shared.Size = s.size;
    shared.MiscFlags = s.misc;
    shared.Shared = s.shared;
    shared.Access = s.access;
    return Bc250SharedSurfaceEncode(&shared, &allocation, &resource) == BC250_SHARED_SURFACE_OK;
}

using Opened = Buffer;

// The open of one allocation with the two private-data blobs the runtime hands over, whatever their wire form.
HRESULT open_blobs(Env& env, Device& device, D3DKMT_HANDLE handle, const void* allocation, UINT allocation_bytes,
                   const void* resource, UINT resource_bytes, Opened& out) {
    out = Opened{};
    D3DDDI_OPENALLOCATIONINFO info{};
    info.hAllocation = handle;
    info.pPrivateDriverData = allocation;
    info.PrivateDriverDataSize = allocation_bytes;
    D3D12DDIARG_OPENHEAP_0003 args{};
    args.NumAllocations = 1;
    args.pOpenAllocationInfo = &info;
    args.pPrivateDriverData = const_cast<void*>(resource);
    args.PrivateDriverDataSize = resource_bytes;
    args.InitialResourceState = D3D12DDI_RESOURCE_STATE_COMMON;
    const D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes = env.core.pfnCalcPrivateOpenedHeapAndResourceSizes(
        device.h(), &args, D3D12DDI_HPROTECTEDRESOURCESESSION_0030{});
    if (!sizes.Heap || !sizes.Resource) return E_FAIL;
    out.heap = env.storage.alloc(sizes.Heap);
    out.resource = env.storage.alloc(sizes.Resource);
    if (!out.heap || !out.resource) return E_OUTOFMEMORY;
    const HRESULT hr = env.core.pfnOpenHeapAndResource(device.h(), &args, out.hheap(), D3D12DDI_HRTRESOURCE{&out.rt},
                                                       D3D12DDI_HPROTECTEDRESOURCESESSION_0030{}, out.hres());
    if (FAILED(hr)) out = Opened{};             // nothing was constructed
    return hr;
}

HRESULT open_surface(Env& env, Device& device, D3DKMT_HANDLE handle, const BC250_WDDM_ALLOCATION_PRIVATE& allocation,
                     const BC250_SURFACE_RESOURCE_PRIVATE& resource, UINT resource_bytes, UINT allocation_bytes,
                     Opened& out) {
    return open_blobs(env, device, handle, &allocation, allocation_bytes, &resource, resource_bytes, out);
}

void destroy_opened(Env& env, Device& device, Opened& opened) {
    if (opened.heap || opened.resource)
        env.core.pfnDestroyHeapAndResource(device.h(), opened.hheap(), opened.hres());
    opened = Opened{};
}

// A refused open: no adopt, no allocation, nothing constructed. E_OUTOFMEMORY is what the slot reports for every
// refusal but a lost device (the AllowOutOfMemory category).
void refused(Env& env, Device& device, StubMemory& m, D3DKMT_HANDLE handle,
             const BC250_WDDM_ALLOCATION_PRIVATE& allocation, const BC250_SURFACE_RESOURCE_PRIVATE& resource,
             UINT resource_bytes, UINT allocation_bytes, const char* what) {
    const uint32_t adoptions = m.adoptions, allocations = m.allocations;
    Opened opened;
    const HRESULT hr =
        open_surface(env, device, handle, allocation, resource, resource_bytes, allocation_bytes, opened);
    checkf(hr == E_OUTOFMEMORY && m.adoptions == adoptions && m.allocations == allocations,
           "shared open: %s is refused with nothing adopted (hr %08lx, %u adopts, %u allocations)", what,
           static_cast<unsigned long>(hr), m.adoptions - adoptions, m.allocations - allocations);
    if (SUCCEEDED(hr)) destroy_opened(env, device, opened);
}

constexpr UINT align_up(UINT value, UINT to) { return (value + to - 1) / to * to; }

// What the engine's linear image of this surface's description is: the pitch a record must carry and the backing the
// open computes from it (resources.cpp, query_linear_surface).
bool engine_layout(Device& device, const Surface& s, UINT& pitch, UINT64& backing) {
    pitch = 0;
    backing = 0;
    D3D12_RESOURCE_DESC1 d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = s.width;
    d.Height = s.height;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = s.format;
    d.SampleDesc = {1, 0};
    d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    BC250_VKD3D_LINEAR_IMAGE_INFO info{};
    info.Size = sizeof(info);
    if (FAILED(device.context->funcs.QueryLinearImage(device.context->device, &d, &info)) || !info.RowPitch) return false;
    const UINT64 rows = info.RowPitch * UINT64{align_up(s.height, 4)};
    pitch = static_cast<UINT>(info.RowPitch);
    backing = (std::max<UINT64>(rows, info.MemorySize) + 4095) & ~UINT64{4095};
    return backing != 0;
}

void unserved_open(Env& env);
void engine_layout_open(Env& env);
void gdi_surface_open(Env& env);

} // namespace

static BC250_GDI_PRIVATE gdi_texture(UINT width, UINT height, UINT pitch, UINT64 bytes) {
    BC250_GDI_PRIVATE gdi{};
    gdi.Surface.Magic = BC250_WDDM_ALLOCATION_PRIVATE_MAGIC;
    gdi.Surface.Version = 1;
    gdi.Surface.Width = width;
    gdi.Surface.Height = height;
    gdi.Surface.Pitch = pitch;
    gdi.Surface.Format = 21;                    // A8R8G8B8 redirection surface
    gdi.Surface.Size = bytes;
    gdi.Magic = BC250_GDI_PRIVATE_MAGIC;
    gdi.Type = BC250_SHARED_GDI_TEXTURE;
    return gdi;
}

HRESULT open_window_destination(Env& env, Device& device, D3DKMT_HANDLE handle, Buffer& out) {
    const auto gdi = gdi_texture(384, 261, 1536, 405504);
    return open_blobs(env, device, handle, &gdi, sizeof(gdi), nullptr, 0, out);
}

void test_shared_open(Env& env) {
    StubMemory m;
    check(load_stub(env, m), "shared open: GetVulkanHandles and the stub shell's Vulkan entry points");
    if (!m.address) return;
    Device device;
    device.shell.memory = &m;
    HRESULT hr = open_device(env, device, stub_allocate, stub_free, nullptr, stub_adopt);
    checkf(hr == S_OK && device.context, "shared open: device context in RuntimeBacked mode (hr %08lx)",
           static_cast<unsigned long>(hr));
    if (hr != S_OK) return;
    BC250_VKD3D_COMMAND_QUEUE_DESC qdesc{sizeof(qdesc), D3D12_COMMAND_LIST_TYPE_DIRECT, 0, 0, 0};
    engine_ddi::EngineQueue* queue = nullptr;
    hr = engine_ddi::create_engine_queue(device.context, &qdesc, &queue, &queue);
    checkf(hr == S_OK && queue, "shared open: create_engine_queue DIRECT (hr %08lx)", static_cast<unsigned long>(hr));
    if (hr != S_OK) return;

    // The geometry a creator of this surface would have published: the engine's own linear image of the same
    // description, which is what the open checks the record against.
    Surface s;
    D3D12_RESOURCE_DESC1 d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = s.width;
    d.Height = s.height;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = s.format;
    d.SampleDesc = {1, 0};
    d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    BC250_VKD3D_LINEAR_IMAGE_INFO linear{};
    linear.Size = sizeof(linear);
    hr = device.context->funcs.QueryLinearImage(device.context->device, &d, &linear);
    const UINT64 rows = linear.RowPitch * UINT64{align_up(s.height, 4)};
    const UINT64 backing = (std::max<UINT64>(rows, linear.MemorySize) + 4095) & ~UINT64{4095};
    checkf(hr == S_OK && linear.RowPitch && !(linear.RowPitch % 16) && backing,
           "shared open: the engine's linear image of 256x256 BGRA8 (hr %08lx, pitch %llu, %llu bytes)",
           static_cast<unsigned long>(hr), static_cast<unsigned long long>(linear.RowPitch),
           static_cast<unsigned long long>(backing));
    if (hr != S_OK) return;
    s.pitch = static_cast<UINT>(linear.RowPitch);
    s.size = backing;

    BC250_WDDM_ALLOCATION_PRIVATE allocation{};
    BC250_SURFACE_RESOURCE_PRIVATE resource{};
    check(records(s, allocation, resource), "shared open: the creator's two records are written by the contract header");
    const UINT resource_bytes = sizeof(resource), allocation_bytes = sizeof(allocation);
    const D3DKMT_HANDLE handle = 0x50000001u;   // the runtime's, never one of the shell's

    // The open itself.
    {
        Opened opened;
        const uint32_t allocations = m.allocations;
        hr = open_surface(env, device, handle, allocation, resource, resource_bytes, allocation_bytes, opened);
        checkf(hr == S_OK && m.adoptions == 1 && m.allocations == allocations && m.last_adopt_handle == handle &&
                   m.last_adopt_flags == (engine_ddi::kMemoryDedicated | engine_ddi::kMemoryShareable |
                                          engine_ddi::kMemoryLinearSurface) &&
                   m.last_adopt_byte_size == backing && m.last_adopt_alignment == linear.MemoryAlignment &&
                   m.last_adopt_type_bits == linear.MemoryTypeBits,
               "shared open: one adopt of the runtime's allocation and no allocate callback (hr %08lx, %u adopts, "
               "handle %08x, flags %x, %llu bytes, alignment %llu)",
               static_cast<unsigned long>(hr), m.adoptions, m.last_adopt_handle, m.last_adopt_flags,
               static_cast<unsigned long long>(m.last_adopt_byte_size),
               static_cast<unsigned long long>(m.last_adopt_alignment));
        if (hr == S_OK) {
            // An opened resource is not a primary: present_allocation refuses it, because the destroy slot asks
            // that question to find out whose allocation it is to release, and this process is not the creator.
            D3DKMT_HANDLE presented = 1;
            const HRESULT named = engine_ddi::present_allocation(device.context, opened.hres(), &presented);
            checkf(named == E_INVALIDARG && !presented,
                   "shared open: present_allocation refuses an opened resource (hr %08lx)",
                   static_cast<unsigned long>(named));
            // The destination of a blt-model Present is the other question, and an opened surface is a legal
            // answer to it: the runtime named it and owns it for the call. Before this was split, naming an
            // opened resource as the destination failed Present at stage 4 and removed the device.
            D3DKMT_HANDLE destination = 0;
            const HRESULT target_named =
                engine_ddi::present_destination_allocation(device.context, opened.hres(), &destination);
            checkf(target_named == S_OK && destination,
                   "shared open: present_destination_allocation names an opened resource (hr %08lx)",
                   static_cast<unsigned long>(target_named));
            // Nothing is placed beside it, as on any linear surface.
            Buffer beside;
            const Buffer& base = opened;
            const HRESULT placed = create_placed_buffer(env, device, base, 0, 4096, beside);
            checkf(placed == E_OUTOFMEMORY,
                   "shared open: a buffer placed on the opened surface's memory is refused (hr %08lx)",
                   static_cast<unsigned long>(placed));
            D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 existing{};
            env.core.pfnCheckExistingResourceAllocationInfo(device.h(), opened.hres(), &existing);
            checkf(existing.ResourceDataSize == backing,
                   "shared open: CheckExistingResourceAllocationInfo answers the surface's %llu bytes (%llu)",
                   static_cast<unsigned long long>(backing),
                   static_cast<unsigned long long>(existing.ResourceDataSize));

            // The opened surface renders: cleared through a render target view, copied into a READBACK buffer and
            // compared texel by texel. The clear is what proves the image was placed over the adopted memory.
            const UINT bpp = 4, pitch = align_up(s.width * bpp, 256);
            Buffer readback;
            HRESULT hr_rb = create_buffer(env, device, HeapKind::Readback, UINT64{pitch} * s.height, false, readback);
            D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 heap_args{D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, 1,
                                                              D3D12DDI_DESCRIPTOR_HEAP_FLAG_NONE, 0};
            void* heap_storage = env.storage.alloc(env.core.pfnCalcPrivateDescriptorHeapSize(device.h(), &heap_args));
            const D3D12DDI_HDESCRIPTORHEAP hheap{heap_storage};
            const HRESULT hr_h =
                heap_storage ? env.core.pfnCreateDescriptorHeap(device.h(), &heap_args, hheap) : E_OUTOFMEMORY;
            D3D12DDI_CPU_DESCRIPTOR_HANDLE rtv{};
            if (hr_h == S_OK) rtv = env.core.pfnGetCPUDescriptorHandleForHeapStart(device.h(), hheap);
            if (rtv.ptr) {
                D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 view{};
                view.hDrvResource = opened.hres();
                view.Format = s.format;
                view.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
                view.Tex2D = {0, 0, 1, 0};
                env.core.pfnCreateRenderTargetView(device.h(), &view, rtv);
            }
            Recording rec;
            const HRESULT hr_rec = hr_rb == S_OK && rtv.ptr ? open_recording(env, device, D3D12DDI_COMMAND_QUEUE_FLAG_3D, rec)
                                                            : E_ABORT;
            if (hr_rec == S_OK) {
                const D3D12DDI_COMMAND_LIST_FUNCS_3D_0092& t = env.lists[rec.table];
                const FLOAT colour[4] = {0.2f, 0.4f, 0.6f, 1.0f};
                const D3D12DDIARG_RESOURCE_BARRIER_0022 to_target =
                    transition(base, D3D12DDI_RESOURCE_STATE_COMMON, D3D12DDI_RESOURCE_STATE_RENDER_TARGET);
                t.pfnResourceBarrier(rec.hlist(), 1, &to_target);
                t.pfnClearRenderTargetView(rec.hlist(), rtv, colour, 0, nullptr);
                const D3D12DDIARG_RESOURCE_BARRIER_0022 to_source =
                    transition(base, D3D12DDI_RESOURCE_STATE_RENDER_TARGET, D3D12DDI_RESOURCE_STATE_COPY_SOURCE);
                t.pfnResourceBarrier(rec.hlist(), 1, &to_source);
                const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT footprint{s.format, s.width, s.height, 1, pitch,
                                                                                pitch * s.height};
                D3D12DDIARG_BUFFER_PLACEMENT dst{}, src{};
                dst.BaseAddress.UMD = {readback.hres(), 0};
                src.BaseAddress.UMD = {opened.hres(), 0};
                t.pfnCopyTextureRegion(rec.hlist(), &dst, {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &footprint},
                                       0, 0, 0, &src, {D3D12DDI_RL_SELECT_SUBRESOURCE, nullptr}, nullptr);
                t.pfnCloseCommandList(rec.hlist());
                const D3D12DDI_HCOMMANDLIST lists[] = {rec.hlist()};
                hr_rb = engine_ddi::execute_command_lists(queue, 1, lists);
                wait_queue_idle(env, queue, "shared open");
                void* cpu = nullptr;
                const HRESULT hr_map = env.core.pfnMapHeap(device.h(), readback.hheap(), &cpu);
                UINT bad = 0;
                if (hr_map == S_OK && cpu) {
                    for (UINT y = 0; y < s.height; ++y) {
                        const BYTE* row = static_cast<const BYTE*>(cpu) + UINT64{pitch} * y;
                        for (UINT x = 0; x < s.width; ++x) {
                            UINT32 texel = 0;
                            std::memcpy(&texel, row + UINT64{bpp} * x, bpp);
                            bad += texel != 0xff336699u ? 1u : 0u;
                        }
                    }
                    env.core.pfnUnmapHeap(device.h(), readback.hheap());
                }
                checkf(hr_rb == S_OK && hr_map == S_OK && !bad && !device.shell.list_errors,
                       "shared open: the opened surface clears and reads back ff336699 everywhere (hr %08lx %08lx, %u "
                       "of %u texels differ)",
                       static_cast<unsigned long>(hr_rb), static_cast<unsigned long>(hr_map), bad,
                       s.width * s.height);
            } else {
                checkf(false, "shared open: READBACK buffer, RTV and recording (hr %08lx %08lx)",
                       static_cast<unsigned long>(hr_rb), static_cast<unsigned long>(hr_h));
            }
            destroy_recording(env, device, rec);
            if (hr_h == S_OK) env.core.pfnDestroyDescriptorHeap(device.h(), hheap);
            if (readback.resource) destroy_buffer(env, device, readback);

            // The destroy: the import goes back through free_memory, and the allocation is not this driver's to
            // destroy. The stub counts frees; that the shell makes no deallocate callback is heap-import-test's.
            const uint32_t frees = m.frees;
            destroy_opened(env, device, opened);
            checkf(m.frees == frees + 1 && !engine_ddi::harness_pending_releases(device.context),
                   "shared open: the destroy returns the borrowed memory once and leaves nothing pending (%u frees, %u "
                   "pending)",
                   m.frees - frees, engine_ddi::harness_pending_releases(device.context));
        }
    }

    // Two opens of the same handle, each adopting its own import, as two resources over one allocation do.
    // engine-ddi keeps no index of allocation handles, so it asks the shell once per open and nothing here is
    // shared between the two. The production shell agrees since the BD-075 review of 2026-10-06: it keeps several
    // records for one borrowed handle and tells their imports apart by the cookie each one carries. It used to
    // refuse the second adopt, so an application that called OpenSharedHandle twice on one device got
    // E_OUTOFMEMORY from production while this check passed. The shell's half is heap-import-test's.
    {
        Opened a, b;
        const HRESULT hr_a = open_surface(env, device, handle, allocation, resource, resource_bytes, allocation_bytes, a);
        const HRESULT hr_b = open_surface(env, device, handle, allocation, resource, resource_bytes, allocation_bytes, b);
        checkf(hr_a == S_OK && hr_b == S_OK && m.adoptions == 3,
               "shared open: the same handle opened twice adopts twice (hr %08lx %08lx, %u adopts)",
               static_cast<unsigned long>(hr_a), static_cast<unsigned long>(hr_b), m.adoptions);
        if (hr_b == S_OK) destroy_opened(env, device, b);
        if (hr_a == S_OK) destroy_opened(env, device, a);
    }

    // The sRGB views of the two 8-bit rows, opened like any other surface. The wire has always admitted them
    // (Bc250SharedSurfaceFormat matches a storage format or its sRGB sibling), the D3D11 shell creates them, and
    // until the BD-075 review of 2026-10-06 this module looked the storage column up alone: the record decoded,
    // then query_linear_surface found no row and the open failed with E_OUTOFMEMORY and no adopt. A D3D11-created
    // sRGB shared texture was therefore unopenable here, which no test and no lab cell could see.
    for (const DXGI_FORMAT view : {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB}) {
        Surface srgb = s;
        srgb.format = view;
        UINT srgb_pitch = 0;
        UINT64 srgb_backing = 0;
        if (!engine_layout(device, srgb, srgb_pitch, srgb_backing)) {
            checkf(false, "shared open: the engine has a linear image of an sRGB view (format %d)",
                   static_cast<int>(view));
            continue;
        }
        srgb.pitch = srgb_pitch;
        srgb.size = srgb_backing;
        BC250_WDDM_ALLOCATION_PRIVATE srgb_allocation{};
        BC250_SURFACE_RESOURCE_PRIVATE srgb_resource{};
        if (!records(srgb, srgb_allocation, srgb_resource)) {
            checkf(false, "shared open: the records of an sRGB view are written (format %d)",
                   static_cast<int>(view));
            continue;
        }
        const uint32_t adoptions = m.adoptions, allocations = m.allocations;
        Opened opened;
        const HRESULT srgb_hr = open_surface(env, device, handle, srgb_allocation, srgb_resource, resource_bytes,
                                             allocation_bytes, opened);
        D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 existing{};
        if (srgb_hr == S_OK) env.core.pfnCheckExistingResourceAllocationInfo(device.h(), opened.hres(), &existing);
        checkf(srgb_hr == S_OK && m.adoptions == adoptions + 1 && m.allocations == allocations &&
                   existing.ResourceDataSize == srgb_backing,
               "shared open: an sRGB view opens with one adopt and the record's backing (format %d, hr %08lx, %u "
               "adopts, %u allocations, %llu bytes)",
               static_cast<int>(view), static_cast<unsigned long>(srgb_hr), m.adoptions - adoptions,
               m.allocations - allocations, static_cast<unsigned long long>(existing.ResourceDataSize));
        // The record's own storage bytes, read back through the sRGB view: the open must not have changed the
        // layout the creator published.
        checkf(srgb_hr != S_OK || srgb_pitch == static_cast<UINT>(linear.RowPitch),
               "shared open: an sRGB view has the storage format's pitch (format %d, %u against %llu)",
               static_cast<int>(view), srgb_pitch, static_cast<unsigned long long>(linear.RowPitch));
        if (srgb_hr == S_OK) destroy_opened(env, device, opened);
    }

    // More than one allocation in the open: the design admits exactly one, and nothing is adopted for the others.
    // The refused() helper always passes one, so this shape is built here.
    {
        D3DDDI_OPENALLOCATIONINFO info[2]{};
        for (auto& one : info) {
            one.hAllocation = handle;
            one.pPrivateDriverData = &allocation;
            one.PrivateDriverDataSize = allocation_bytes;
        }
        D3D12DDIARG_OPENHEAP_0003 args{};
        args.NumAllocations = 2;
        args.pOpenAllocationInfo = info;
        args.pPrivateDriverData = const_cast<BC250_SURFACE_RESOURCE_PRIVATE*>(&resource);
        args.PrivateDriverDataSize = resource_bytes;
        args.InitialResourceState = D3D12DDI_RESOURCE_STATE_COMMON;
        const D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes = env.core.pfnCalcPrivateOpenedHeapAndResourceSizes(
            device.h(), &args, D3D12DDI_HPROTECTEDRESOURCESESSION_0030{});
        void* heap_storage = sizes.Heap ? env.storage.alloc(sizes.Heap) : nullptr;
        void* resource_storage = sizes.Resource ? env.storage.alloc(sizes.Resource) : nullptr;
        const uint32_t adoptions = m.adoptions;
        int rt = 0;
        const HRESULT many =
            heap_storage && resource_storage
                ? env.core.pfnOpenHeapAndResource(device.h(), &args, D3D12DDI_HHEAP{heap_storage},
                                                  D3D12DDI_HRTRESOURCE{&rt},
                                                  D3D12DDI_HPROTECTEDRESOURCESESSION_0030{},
                                                  D3D12DDI_HRESOURCE{resource_storage})
                : E_OUTOFMEMORY;
        checkf(many == E_OUTOFMEMORY && m.adoptions == adoptions,
               "shared open: an open of two allocations is refused with nothing adopted (hr %08lx, %u adopts)",
               static_cast<unsigned long>(many), m.adoptions - adoptions);
        if (many == S_OK)
            env.core.pfnDestroyHeapAndResource(device.h(), D3D12DDI_HHEAP{heap_storage},
                                               D3D12DDI_HRESOURCE{resource_storage});
    }

    // A protected resource session: no session of ours exists, so the slot declines the open rather than ignoring
    // the argument, and the device lives.
    {
        D3DDDI_OPENALLOCATIONINFO info{};
        info.hAllocation = handle;
        info.pPrivateDriverData = &allocation;
        info.PrivateDriverDataSize = allocation_bytes;
        D3D12DDIARG_OPENHEAP_0003 args{};
        args.NumAllocations = 1;
        args.pOpenAllocationInfo = &info;
        args.pPrivateDriverData = const_cast<BC250_SURFACE_RESOURCE_PRIVATE*>(&resource);
        args.PrivateDriverDataSize = resource_bytes;
        args.InitialResourceState = D3D12DDI_RESOURCE_STATE_COMMON;
        const D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes = env.core.pfnCalcPrivateOpenedHeapAndResourceSizes(
            device.h(), &args, D3D12DDI_HPROTECTEDRESOURCESESSION_0030{});
        void* heap_storage = sizes.Heap ? env.storage.alloc(sizes.Heap) : nullptr;
        void* resource_storage = sizes.Resource ? env.storage.alloc(sizes.Resource) : nullptr;
        const uint32_t adoptions = m.adoptions, errors = device.shell.device_errors;
        int rt = 0, session = 0;
        const HRESULT protected_open =
            heap_storage && resource_storage
                ? env.core.pfnOpenHeapAndResource(device.h(), &args, D3D12DDI_HHEAP{heap_storage},
                                                  D3D12DDI_HRTRESOURCE{&rt},
                                                  D3D12DDI_HPROTECTEDRESOURCESESSION_0030{&session},
                                                  D3D12DDI_HRESOURCE{resource_storage})
                : E_OUTOFMEMORY;
        checkf(protected_open == E_OUTOFMEMORY && m.adoptions == adoptions &&
                   device.shell.device_errors == errors,
               "shared open: an open naming a protected resource session is refused and keeps the device (hr "
               "%08lx, %u adopts, %u errors)",
               static_cast<unsigned long>(protected_open), m.adoptions - adoptions,
               device.shell.device_errors - errors);
        if (protected_open == S_OK)
            env.core.pfnDestroyHeapAndResource(device.h(), D3D12DDI_HHEAP{heap_storage},
                                               D3D12DDI_HRESOURCE{resource_storage});
    }

    // Every malformed record, each refused before anything is adopted.
    {
        refused(env, device, m, 0, allocation, resource, resource_bytes, allocation_bytes, "a zero allocation handle");
        refused(env, device, m, handle, allocation, resource, resource_bytes - 1, allocation_bytes,
                "a resource record of 63 bytes");
        refused(env, device, m, handle, allocation, resource, resource_bytes, allocation_bytes - 1,
                "an allocation record of 31 bytes");
        BC250_SURFACE_RESOURCE_PRIVATE bad = resource;
        bad.Version = 2;
        refused(env, device, m, handle, allocation, bad, resource_bytes, allocation_bytes, "an E26R v2 record");
        bad = resource;
        bad.Shared = 0;
        refused(env, device, m, handle, allocation, bad, resource_bytes, allocation_bytes, "a record that shares nothing");
        bad = resource;
        bad.Access = BC250_SURFACE_RESOURCE_PRIMARY;
        refused(env, device, m, handle, allocation, bad, resource_bytes, allocation_bytes, "a primary's record");
        bad = resource;
        bad.MipLevels = 2;
        refused(env, device, m, handle, allocation, bad, resource_bytes, allocation_bytes, "a record of two mips");
        bad = resource;
        bad.Width = s.width - 1;
        refused(env, device, m, handle, allocation, bad, resource_bytes, allocation_bytes,
                "a record whose width is not the allocation's");
        bad = resource;
        bad.Format = DXGI_FORMAT_R32_UINT;
        refused(env, device, m, handle, allocation, bad, resource_bytes, allocation_bytes, "an uncomposed format");
        // The agreement that cannot be assumed: a record whose pitch is not the one this engine's image of the same
        // description has. The record itself is well formed - a wider pitch with a backing to match - and only the
        // comparison with the engine's answer refuses it.
        Surface wide = s;
        wide.pitch = s.pitch + 16;
        wide.size = s.size + 65536;
        BC250_WDDM_ALLOCATION_PRIVATE wide_allocation{};
        BC250_SURFACE_RESOURCE_PRIVATE wide_resource{};
        check(records(wide, wide_allocation, wide_resource), "shared open: the record of a wider pitch is well formed");
        refused(env, device, m, handle, wide_allocation, wide_resource, resource_bytes, allocation_bytes,
                "a pitch the engine's image does not have");
        // And a record whose backing is smaller than the image needs: a height that is not a multiple of four, with
        // only the rows the record itself describes, where the engine's image still covers whole four-row blocks. No
        // creator of ours writes such a record - it rounds the size up to a page over the blocks - which is why the
        // opener compares instead of trusting.
        Surface short_rows = s;
        short_rows.height = s.height - 2;
        UINT short_pitch = 0;
        UINT64 short_backing = 0;
        if (engine_layout(device, short_rows, short_pitch, short_backing)) {
            short_rows.pitch = short_pitch;
            short_rows.size = UINT64{short_pitch} * short_rows.height;
            BC250_WDDM_ALLOCATION_PRIVATE short_allocation{};
            BC250_SURFACE_RESOURCE_PRIVATE short_resource{};
            checkf(short_rows.size < short_backing && records(short_rows, short_allocation, short_resource),
                   "shared open: the record of %u rows is well formed and smaller than the image's %llu bytes (%llu)",
                   short_rows.height, static_cast<unsigned long long>(short_backing),
                   static_cast<unsigned long long>(short_rows.size));
            if (short_rows.size < short_backing)
                refused(env, device, m, handle, short_allocation, short_resource, resource_bytes, allocation_bytes,
                        "a backing below what the engine's image needs");
        }
    }

    // A shell that refuses the adopt: the open fails, nothing is constructed, the device lives.
    {
        m.refuse_adopt = true;
        const uint32_t errors = device.shell.device_errors;
        Opened opened;
        hr = open_surface(env, device, handle, allocation, resource, resource_bytes, allocation_bytes, opened);
        checkf(hr == E_OUTOFMEMORY && m.adopt_refusals == 1 && device.shell.device_errors == errors,
               "shared open: a shell that refuses the adopt fails the open and keeps the device (hr %08lx, %u "
               "refusals, %u errors)",
               static_cast<unsigned long>(hr), m.adopt_refusals, device.shell.device_errors - errors);
        m.refuse_adopt = false;
    }

    unserved_open(env);
    engine_layout_open(env);
    gdi_surface_open(env);

    checkf(m.frees == m.allocations + m.adoptions,
           "shared open: every allocation and every adopted import came back through free_memory (%u frees, %u "
           "allocations, %u adopts)",
           m.frees, m.allocations, m.adoptions);
    check(engine_ddi::destroy_engine_queue(queue) == engine_ddi::QueueClose::Retired,
          "shared open: destroy_engine_queue reports Retired");
    uint32_t live = UINT32_MAX;
    hr = engine_ddi::destroy_device_context(device.context, &live);
    checkf(hr == S_OK && live == 0 && !device.shell.device_errors && !device.shell.list_errors,
           "shared open: destroy_device_context S_OK with no live object and no error (hr %08lx, %u live, %u device "
           "errors)",
           static_cast<unsigned long>(hr), live, device.shell.device_errors);
}

namespace {

// A device whose shell serves no shared open at all (adopt_memory null, as every shell before r5): the slot refuses
// and the device lives.
void unserved_open(Env& env) {
    StubMemory m;
    if (!load_stub(env, m) || !m.address) return;
    Device device;
    device.shell.memory = &m;
    const HRESULT hr = open_device(env, device, stub_allocate, stub_free);
    if (hr != S_OK) return;
    Surface s;
    UINT pitch = 0;
    UINT64 backing = 0;
    HRESULT refused_hr = E_FAIL;
    Opened opened;
    if (engine_layout(device, s, pitch, backing)) {
        s.pitch = pitch;
        s.size = backing;
        BC250_WDDM_ALLOCATION_PRIVATE allocation{};
        BC250_SURFACE_RESOURCE_PRIVATE resource{};
        if (records(s, allocation, resource))
            refused_hr = open_surface(env, device, 0x50000002u, allocation, resource, sizeof(resource),
                                      sizeof(allocation), opened);
    }
    checkf(refused_hr == E_OUTOFMEMORY && !m.adoptions && !device.shell.device_errors,
           "shared open: a shell without adopt_memory refuses the open and keeps the device (hr %08lx)",
           static_cast<unsigned long>(refused_hr));
    if (SUCCEEDED(refused_hr)) destroy_opened(env, device, opened);
    uint32_t live = UINT32_MAX;
    (void)engine_ddi::destroy_device_context(device.context, &live);
}

// BD-408 and BD-409: the open of a surface that has no resource record, measured on unit A (2026-11-25, HLK
// schbillboard.exe, D3D9On12 windowed Present on 26200). The process creates a shared 624x441 B8G8R8A8_UNORM
// texture, which the shell retries as a shared linear surface of pitch 2560, and then opens an allocation whose
// resource record is empty and whose allocation blob is 48 bytes of LB7A v1: the GDI texture that the kernel driver
// describes in GetStandardAllocationDriverData (LB7A and the GDI1 trailer, driver/kmd/wddm.c). Before the fix the
// open declined at "record length", because it decoded only the LB7A and E26R pair. The D3D11 shell opens the same
// blob since BD-253.
//   The kernel driver's LB7A Size of a GDI texture is the pitch times the height rounded up to four rows
// (DcnSharedTextureLayout, driver/kmd/dcn_translate.c), not page rounded, and the allocation it creates is that size
// rounded up to a page (CreateAllocation, ROUND_TO_PAGES). The engine's image needs the page-rounded size, so the
// open must compare with the size that the kernel driver allocates and not with the record's.
void gdi_surface_open(Env& env) {
    StubMemory m;
    if (!load_stub(env, m) || !m.address) return;
    Device device;
    device.shell.memory = &m;
    HRESULT hr = open_device(env, device, stub_allocate, stub_free, nullptr, stub_adopt);
    checkf(hr == S_OK && device.context, "gdi open: device context in RuntimeBacked mode (hr %08lx)",
           static_cast<unsigned long>(hr));
    if (hr != S_OK) return;
    Surface s;
    s.width = 624;
    s.height = 441;
    UINT pitch = 0;
    UINT64 backing = 0;
    const bool layout = engine_layout(device, s, pitch, backing);
    checkf(layout && pitch == 2560 && backing == 1138688,
           "gdi open: the engine's linear image of 624x441 BGRA8 has the lab's pitch 2560 and 1138688 bytes (pitch "
           "%u, %llu bytes)",
           pitch, static_cast<unsigned long long>(backing));
    if (!layout) return;
    const D3DKMT_HANDLE handle = 0x50000003u;
    const UINT want_flags = engine_ddi::kMemoryDedicated | engine_ddi::kMemoryShareable |
                            engine_ddi::kMemoryLinearSurface;

    // The control: the records that the create of the same surface publishes open, as they did before the fix.
    {
        s.pitch = pitch;
        s.size = backing;
        BC250_WDDM_ALLOCATION_PRIVATE allocation{};
        BC250_SURFACE_RESOURCE_PRIVATE resource{};
        Opened opened;
        const uint32_t adoptions = m.adoptions;
        hr = records(s, allocation, resource)
                 ? open_surface(env, device, handle, allocation, resource, sizeof(resource), sizeof(allocation), opened)
                 : E_FAIL;
        checkf(hr == S_OK && m.adoptions == adoptions + 1 && m.last_adopt_byte_size == backing,
               "gdi open: the records of the shared create of 624x441 BGRA8 open (hr %08lx, %u adopts, %llu bytes)",
               static_cast<unsigned long>(hr), m.adoptions - adoptions,
               static_cast<unsigned long long>(m.last_adopt_byte_size));
        if (hr == S_OK) destroy_opened(env, device, opened);
    }

    // BD-408, HLK FlipQueue: the shared texture of its writer is a D3D9 X8R8G8B8 texture, B8G8R8X8_UNORM (88) in
    // D3D12, and D3D9On12 opens it at once in the same process (pfnCreateKMTHandle, OpenSharedHandle). The records
    // of its create: LB7A A8R8G8B8 under an E26R record of 88. The engine must have a linear image of 88 with the
    // pitch and size of the BGRA8 one, because the storage is the same.
    {
        Surface x = s;
        x.format = DXGI_FORMAT_B8G8R8X8_UNORM;
        UINT x_pitch = 0;
        UINT64 x_backing = 0;
        const bool x_layout = engine_layout(device, x, x_pitch, x_backing);
        checkf(x_layout && x_pitch == pitch && x_backing == backing,
               "x view open: the engine's linear image of 624x441 B8G8R8X8 has the BGRA8 pitch and size (pitch %u, "
               "%llu bytes)",
               x_pitch, static_cast<unsigned long long>(x_backing));
        x.pitch = pitch;
        x.size = backing;
        BC250_WDDM_ALLOCATION_PRIVATE allocation{};
        BC250_SURFACE_RESOURCE_PRIVATE resource{};
        const bool written = records(x, allocation, resource);
        checkf(written && allocation.Format == 21 && resource.Format == DXGI_FORMAT_B8G8R8X8_UNORM,
               "x view open: the create's records are LB7A A8R8G8B8 under E26R B8G8R8X8_UNORM (LB7A format %lu, "
               "E26R format %lu)",
               static_cast<unsigned long>(allocation.Format), static_cast<unsigned long>(resource.Format));
        Opened opened;
        const uint32_t adoptions = m.adoptions;
        hr = written ? open_surface(env, device, handle, allocation, resource, sizeof(resource), sizeof(allocation),
                                    opened)
                     : E_FAIL;
        checkf(hr == S_OK && m.adoptions == adoptions + 1 && m.last_adopt_flags == want_flags &&
                   m.last_adopt_byte_size == backing,
               "x view open: the records of the shared create of 624x441 B8G8R8X8_UNORM open with one adopt (hr "
               "%08lx, %u adopts, %llu bytes)",
               static_cast<unsigned long>(hr), m.adoptions - adoptions,
               static_cast<unsigned long long>(m.last_adopt_byte_size));
        if (hr == S_OK) destroy_opened(env, device, opened);
        // The X8 row's own LB7A format under the same record is not the storage row, so it is refused by name.
        if (written) {
            BC250_WDDM_ALLOCATION_PRIVATE x8 = allocation;
            x8.Format = 22;
            const size_t lines = refusal_lines("OpenHeapAndResource:").size();
            refused(env, device, m, handle, x8, resource, sizeof(resource), sizeof(x8),
                    "an E26R record of 88 over an LB7A X8R8G8B8 blob");
            const std::vector<std::string> after = refusal_lines("OpenHeapAndResource:");
            checkf(after.size() == lines + 1 &&
                       after.back().find("declined at allocation format;") != std::string::npos,
                   "x view open: that refusal is named \"allocation format\" (line %s)",
                   after.size() > lines ? after.back().c_str() : "none");
        }
    }

    // The kernel driver's blob of the same surface: Width 624, Height 441, Pitch 2560 (the width rounded up to 64
    // pixels, DcnPrimaryPitch), D3DDDIFMT_A8R8G8B8 (21), Size 2560 * 444 = 1136640, GDI1 Type 1, Flags 0.
    const auto gdi = gdi_texture(624, 441, 2560, 1136640);
    static_assert(sizeof(gdi) == 48, "the measured blob is 48 bytes");
    // The empty resource record in both forms: the lab's runtime gave a pointer with 0 bytes (the open declined at
    // "record length", not at "record arguments"), and nothing in the DDI says that a runtime cannot give none.
    const BC250_SURFACE_RESOURCE_PRIVATE empty{};
    for (const void* record : {static_cast<const void*>(&empty), static_cast<const void*>(nullptr)}) {
        Opened opened;
        const uint32_t adoptions = m.adoptions, allocations = m.allocations;
        hr = open_blobs(env, device, handle, &gdi, sizeof(gdi), record, 0, opened);
        checkf(hr == S_OK && m.adoptions == adoptions + 1 && m.allocations == allocations &&
                   m.last_adopt_handle == handle && m.last_adopt_flags == want_flags &&
                   m.last_adopt_byte_size == backing,
               "gdi open: a 48-byte GDI texture blob with no resource record (%s) opens with one adopt of 1138688 "
               "bytes (hr %08lx, %u adopts, %u allocations, flags %x, %llu bytes)",
               record ? "a pointer to 0 bytes" : "no pointer", static_cast<unsigned long>(hr),
               m.adoptions - adoptions, m.allocations - allocations, m.last_adopt_flags,
               static_cast<unsigned long long>(m.last_adopt_byte_size));
        if (hr == S_OK) {
            D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 existing{};
            env.core.pfnCheckExistingResourceAllocationInfo(device.h(), opened.hres(), &existing);
            checkf(existing.ResourceDataSize == backing,
                   "gdi open: the opened GDI texture answers %llu bytes (%llu)", static_cast<unsigned long long>(backing),
                   static_cast<unsigned long long>(existing.ResourceDataSize));
            D3DKMT_HANDLE destination = 0;
            const HRESULT named = engine_ddi::present_destination_allocation(device.context, opened.hres(), &destination);
            checkf(named == S_OK && destination,
                   "gdi open: the opened GDI texture is a Present destination (hr %08lx, handle %08x)",
                   static_cast<unsigned long>(named), destination);
            destroy_opened(env, device, opened);
        }
    }

    // The 32-byte form of the compositor's hosted surfaces, with the size that a creator of ours publishes.
    {
        BC250_WDDM_ALLOCATION_PRIVATE lb7a = gdi.Surface;
        lb7a.Size = backing;
        Opened opened;
        const uint32_t adoptions = m.adoptions;
        hr = open_blobs(env, device, handle, &lb7a, sizeof(lb7a), &empty, 0, opened);
        checkf(hr == S_OK && m.adoptions == adoptions + 1,
               "gdi open: a 32-byte LB7A blob with no resource record opens (hr %08lx, %u adopts)",
               static_cast<unsigned long>(hr), m.adoptions - adoptions);
        if (hr == S_OK) destroy_opened(env, device, opened);
    }

    // The refusals, each with nothing adopted and its own name on the refusal line.
    struct Refusal {
        const char* what;
        BC250_GDI_PRIVATE blob;
        UINT bytes;
        const char* why;
    };
    auto changed = [&](void (*edit)(BC250_GDI_PRIVATE&)) {
        BC250_GDI_PRIVATE b = gdi;
        edit(b);
        return b;
    };
    const Refusal refusals[] = {
        {"a GDI staging surface (type 3)", changed([](BC250_GDI_PRIVATE& b) { b.Type = 3; }), 48,
         BC250_SHARED_SURFACE_WHY_BARE_TYPE},
        {"a GDI blob with flags", changed([](BC250_GDI_PRIVATE& b) { b.Flags = 1; }), 48,
         BC250_SHARED_SURFACE_WHY_BARE_TYPE},
        {"a GDI blob without the GDI1 magic", changed([](BC250_GDI_PRIVATE& b) { b.Magic = 0; }), 48,
         BC250_SHARED_SURFACE_WHY_BARE_TYPE},
        {"a blob of 47 bytes", gdi, 47, BC250_SHARED_SURFACE_WHY_BARE_LENGTH},
        {"an LB7A v2 blob", changed([](BC250_GDI_PRIVATE& b) { b.Surface.Version = 2; }), 48,
         BC250_SHARED_SURFACE_WHY_ALLOCATION_RECORD},
        {"a pitch that does not hold the row", changed([](BC250_GDI_PRIVATE& b) { b.Surface.Pitch = 2048; }), 48,
         BC250_SHARED_SURFACE_WHY_ALLOCATION_GEOMETRY},
        {"a size below the rows", changed([](BC250_GDI_PRIVATE& b) { b.Surface.Size = 2560ull * 440; }), 48,
         BC250_SHARED_SURFACE_WHY_ALLOCATION_GEOMETRY},
        {"an edge above 16384", changed([](BC250_GDI_PRIVATE& b) { b.Surface.Height = 16385; }), 48,
         BC250_SHARED_SURFACE_WHY_EXTENT},
        // The rows of the record but not the four-row blocks of the engine's image: the geometry rule admits it,
        // the comparison with the engine's image refuses it.
        {"a size below the engine's image", changed([](BC250_GDI_PRIVATE& b) { b.Surface.Size = 2560ull * 441; }),
         48, "layout agreement"},
    };
    const char* const prefix = "OpenHeapAndResource:";
    for (const Refusal& r : refusals) {
        Opened opened;
        const uint32_t adoptions = m.adoptions, allocations = m.allocations;
        const size_t lines = refusal_lines(prefix).size();
        hr = open_blobs(env, device, handle, &r.blob, r.bytes, &empty, 0, opened);
        const std::vector<std::string> after = refusal_lines(prefix);
        const std::string want = std::string("declined at ") + r.why + ";";
        const bool named = after.size() == lines + 1 && after.back().find(want) != std::string::npos;
        checkf(hr == E_OUTOFMEMORY && m.adoptions == adoptions && m.allocations == allocations && named,
               "gdi open: %s is refused at \"%s\" with nothing adopted (hr %08lx, %u adopts, line %s)", r.what, r.why,
               static_cast<unsigned long>(hr), m.adoptions - adoptions,
               after.size() > lines ? after.back().c_str() : "none");
        if (SUCCEEDED(hr)) destroy_opened(env, device, opened);
    }

    checkf(m.frees == m.allocations + m.adoptions,
           "gdi open: every adopted import came back through free_memory (%u frees, %u adopts)", m.frees,
           m.adoptions);
    uint32_t live = UINT32_MAX;
    hr = engine_ddi::destroy_device_context(device.context, &live);
    checkf(hr == S_OK && live == 0 && !device.shell.device_errors,
           "gdi open: destroy_device_context S_OK with no live object and no error (hr %08lx, %u live)",
           static_cast<unsigned long>(hr), live);
}

// BD-373: a buffer of the ENGINE LAYOUT form (S26R + BC2A), as the D3D11 shell creates it. The open adopts the whole
// allocation with no memory types named and a 64 KiB address alignment, places a D3D12 buffer at offset 0, and that
// buffer reads and writes. The stub adopts fresh memory, so the bytes of another creator are the lab's cell; the
// refusals and the adopt request are this one's. The allocations are 64 KiB: the stub's address comes from Vulkan, and
// only an allocation of 64 KiB or more is certain to get an address of 64 KiB alignment there.
constexpr uint8_t kDeviceUuid[16] = {0xb2, 0x50, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14};

BC250_SHARED_RESOURCE buffer_record(uint32_t width) {
    BC250_SHARED_RESOURCE r{};
    r.Magic = BC250_SHARED_RESOURCE_MAGIC;
    r.Version = BC250_SHARED_RESOURCE_VERSION;
    r.Bytes = BC250_SHARED_RESOURCE_BYTES;
    r.Dimension = BC250_SHARED_RESOURCE_BUFFER;
    r.Width = width;
    r.Height = r.MipLevels = r.ArraySize = 1;
    r.SampleCount = 1;
    r.BindFlags = BC250_SR_BIND_SHADER_RESOURCE | BC250_SR_BIND_UNORDERED_ACCESS;
    r.CreateUsage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    r.SharingMode = BC250_SR_VK_SHARING_EXCLUSIVE;
    r.BufferSize = width;
    r.MemorySize = width;
    r.MemoryAlignment = 256;
    r.MemoryTypeBits = 0x7;
    r.CreatorApi = BC250_SR_CREATOR_D3D11;
    std::memcpy(r.DeviceUuid, kDeviceUuid, sizeof(kDeviceUuid));
    return r;
}

// BD-373 step 4: the record of a 64x64 R8G8B8A8_UNORM texture with mips and layers, as a creator on this device writes
// it: the D3D11 description, and the create info, memory and LayoutHash of the engine's own LINEAR image of the
// description that the open builds (opened_texture_desc, engine ABI 1.11 QueryLinearImageLayouts). The match then
// holds on any adapter that has that image. On E_NOTIMPL (the adapter has no such image) *record still gets a valid
// record with a made-up layout, for the refusal.
HRESULT texture_record(Device& device, uint32_t mips, uint32_t layers, BC250_SHARED_RESOURCE* record) {
    BC250_SHARED_RESOURCE r{};
    r.Magic = BC250_SHARED_RESOURCE_MAGIC;
    r.Version = BC250_SHARED_RESOURCE_VERSION;
    r.Bytes = BC250_SHARED_RESOURCE_BYTES;
    r.Dimension = BC250_SHARED_RESOURCE_TEXTURE2D;
    r.Width = r.Height = 64;
    r.MipLevels = mips;
    r.ArraySize = layers;
    r.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    r.SampleCount = 1;
    r.BindFlags = BC250_SR_BIND_SHADER_RESOURCE;
    r.SharingMode = BC250_SR_VK_SHARING_EXCLUSIVE;
    r.ImageType = BC250_SR_VK_IMAGE_TYPE_2D;
    r.ExtentWidth = r.ExtentHeight = 64;
    r.ExtentDepth = 1;
    r.VkMipLevels = mips;
    r.VkArrayLayers = layers;
    r.VkSamples = BC250_SR_VK_SAMPLE_COUNT_1;
    r.Tiling = BC250_SR_VK_TILING_LINEAR;
    r.CreatorApi = BC250_SR_CREATOR_D3D11;
    std::memcpy(r.DeviceUuid, kDeviceUuid, sizeof(kDeviceUuid));
    // The made-up image of a refusal: valid for the shape rule, matched by no engine.
    r.CreateUsage = VK_IMAGE_USAGE_SAMPLED_BIT;
    r.VkFormat = VK_FORMAT_R8G8B8A8_UNORM;
    r.MemorySize = 65536;
    r.MemoryAlignment = 4096;
    r.MemoryTypeBits = 0x1;
    r.LayoutHash = 1;
    *record = r;

    const D3D12_RESOURCE_DESC1 desc = engine_ddi::opened_texture_desc(r);
    const uint32_t count = mips * layers;
    BC250_VKD3D_SUBRESOURCE_LAYOUT layouts[64]{};
    if (count > 64 || !device.context->funcs.QueryLinearImageLayouts) return E_NOTIMPL;
    BC250_VKD3D_LINEAR_IMAGE_INFO info{};
    info.Size = sizeof(info);
    BC250_VKD3D_LINEAR_IMAGE_CREATE create{};
    create.Size = sizeof(create);
    const HRESULT hr =
        device.context->funcs.QueryLinearImageLayouts(device.context->device, &desc, &info, &create, count, layouts);
    if (FAILED(hr)) return hr;
    uint64_t hash = BC250_SR_FNV_BASIS;
    for (uint32_t i = 0; i < count; ++i)
        hash = Bc250SharedResourceLayoutAdd(hash, layouts[i].Offset, layouts[i].RowPitch, layouts[i].ArrayPitch,
                                            layouts[i].DepthPitch);
    r.CreateFlags = create.CreateFlags;
    r.CreateUsage = create.CreateUsage;
    r.VkFormat = create.VkFormat;
    r.MemorySize = info.MemorySize;
    r.MemoryAlignment = info.MemoryAlignment;
    r.MemoryTypeBits = info.MemoryTypeBits;
    r.LayoutHash = hash;
    *record = r;
    return S_OK;
}

void engine_layout_open(Env& env) {
    StubMemory m;
    if (!load_stub(env, m) || !m.address) return;
    Device device;
    device.shell.memory = &m;
    HRESULT hr = open_device(env, device, stub_allocate, stub_free, nullptr, stub_adopt);
    checkf(hr == S_OK && device.context, "engine layout open: device context in RuntimeBacked mode (hr %08lx)",
           static_cast<unsigned long>(hr));
    if (hr != S_OK) return;
    BC250_VKD3D_COMMAND_QUEUE_DESC qdesc{sizeof(qdesc), D3D12_COMMAND_LIST_TYPE_DIRECT, 0, 0, 0};
    engine_ddi::EngineQueue* queue = nullptr;
    hr = engine_ddi::create_engine_queue(device.context, &qdesc, &queue, &queue);
    if (hr != S_OK) {
        checkf(false, "engine layout open: create_engine_queue DIRECT (hr %08lx)", static_cast<unsigned long>(hr));
        return;
    }

    constexpr UINT kBytes = 65536;
    const BC250_SHARED_RESOURCE record = buffer_record(kBytes);
    bc250_umd_alloc_private blob{};
    check(Bc250SharedResourceAllocInit(&blob, &record) == 1 && blob.alloc_size == kBytes,
          "engine layout open: the creator's BC2A blob is written by the contract header");
    const D3DKMT_HANDLE handle = 0x50000011u;

    // Before the shell has given the device identity, the open is refused by name with nothing adopted.
    Opened opened;
    hr = open_blobs(env, device, handle, &blob, sizeof(blob), &record, sizeof(record), opened);
    checkf(hr == E_OUTOFMEMORY && !m.adoptions, "engine layout open: refused while the identity is unknown (hr %08lx)",
           static_cast<unsigned long>(hr));
    if (SUCCEEDED(hr)) destroy_opened(env, device, opened);

    engine_ddi::DeviceIdentity identity{};
    identity.size = sizeof(identity);
    check(engine_ddi::set_device_identity(device.context, &identity) == E_INVALIDARG,
          "engine layout open: an all-zero device UUID is refused");
    std::memcpy(identity.device_uuid, kDeviceUuid, sizeof(kDeviceUuid));
    identity.size = sizeof(identity) - 1;
    check(engine_ddi::set_device_identity(device.context, &identity) == E_INVALIDARG,
          "engine layout open: a wrong DeviceIdentity size is refused");
    identity.size = sizeof(identity);
    check(engine_ddi::set_device_identity(device.context, &identity) == S_OK,
          "engine layout open: set_device_identity");

    // The open itself, and the bytes through it.
    {
        const uint32_t allocations = m.allocations;
        hr = open_blobs(env, device, handle, &blob, sizeof(blob), &record, sizeof(record), opened);
        checkf(hr == S_OK && m.adoptions == 1 && m.allocations == allocations && m.last_adopt_handle == handle &&
                   m.last_adopt_flags == (engine_ddi::kMemoryDedicated | engine_ddi::kMemoryShareable) &&
                   m.last_adopt_byte_size == kBytes && m.last_adopt_alignment == 65536 && m.last_adopt_type_bits == 0,
               "engine layout open: one adopt of the whole allocation, no types named, 64 KiB alignment (hr %08lx, %u "
               "adopts, flags %x, %llu bytes, alignment %llu, types %x)",
               static_cast<unsigned long>(hr), m.adoptions, m.last_adopt_flags,
               static_cast<unsigned long long>(m.last_adopt_byte_size),
               static_cast<unsigned long long>(m.last_adopt_alignment), m.last_adopt_type_bits);
    }
    if (hr == S_OK) {
        const Buffer& base = opened;
        Buffer beside;
        const HRESULT placed = create_placed_buffer(env, device, base, 0, 4096, beside);
        checkf(placed == E_OUTOFMEMORY, "engine layout open: a buffer placed on the opened buffer is refused (hr %08lx)",
               static_cast<unsigned long>(placed));
        if (SUCCEEDED(placed)) destroy_buffer(env, device, beside);

        Buffer upload, readback;
        const HRESULT hr_up = create_buffer(env, device, HeapKind::Upload, kBytes, false, upload);
        const HRESULT hr_rb = create_buffer(env, device, HeapKind::Readback, kBytes, false, readback);
        void* cpu = nullptr;
        HRESULT hr_map = hr_up == S_OK ? env.core.pfnMapHeap(device.h(), upload.hheap(), &cpu) : E_ABORT;
        if (hr_map == S_OK && cpu) {
            UINT32* words = static_cast<UINT32*>(cpu);
            for (UINT i = 0; i < kBytes / 4; ++i) words[i] = 0x5a000000u ^ (i * 2654435761u);
            env.core.pfnUnmapHeap(device.h(), upload.hheap());
        }
        Recording rec;
        const HRESULT hr_rec = hr_up == S_OK && hr_rb == S_OK && hr_map == S_OK
                                   ? open_recording(env, device, D3D12DDI_COMMAND_QUEUE_FLAG_3D, rec)
                                   : E_ABORT;
        UINT bad = kBytes / 4;
        HRESULT hr_run = E_ABORT;
        if (hr_rec == S_OK) {
            const D3D12DDI_COMMAND_LIST_FUNCS_3D_0092& t = env.lists[rec.table];
            auto at = [](const Buffer& b) {
                D3D12DDIARG_BUFFER_PLACEMENT p{};
                p.BaseAddress.UMD = {b.hres(), 0};
                return p;
            };
            const D3D12DDIARG_RESOURCE_BARRIER_0022 to_dest =
                transition(base, D3D12DDI_RESOURCE_STATE_COMMON, D3D12DDI_RESOURCE_STATE_COPY_DEST);
            t.pfnResourceBarrier(rec.hlist(), 1, &to_dest);
            t.pfnCopyBufferRegion(rec.hlist(), at(base), at(upload), kBytes);
            const D3D12DDIARG_RESOURCE_BARRIER_0022 to_source =
                transition(base, D3D12DDI_RESOURCE_STATE_COPY_DEST, D3D12DDI_RESOURCE_STATE_COPY_SOURCE);
            t.pfnResourceBarrier(rec.hlist(), 1, &to_source);
            t.pfnCopyBufferRegion(rec.hlist(), at(readback), at(base), kBytes);
            t.pfnCloseCommandList(rec.hlist());
            const D3D12DDI_HCOMMANDLIST lists[] = {rec.hlist()};
            hr_run = engine_ddi::execute_command_lists(queue, 1, lists);
            wait_queue_idle(env, queue, "engine layout open");
            cpu = nullptr;
            hr_map = env.core.pfnMapHeap(device.h(), readback.hheap(), &cpu);
            if (hr_map == S_OK && cpu) {
                bad = 0;
                const UINT32* words = static_cast<const UINT32*>(cpu);
                for (UINT i = 0; i < kBytes / 4; ++i) bad += words[i] != (0x5a000000u ^ (i * 2654435761u)) ? 1u : 0u;
                env.core.pfnUnmapHeap(device.h(), readback.hheap());
            }
        }
        checkf(hr_run == S_OK && hr_map == S_OK && !bad && !device.shell.list_errors,
               "engine layout open: the opened buffer takes 64 KiB and gives them back (hr %08lx %08lx %08lx, %u of %u "
               "words differ)",
               static_cast<unsigned long>(hr_rec), static_cast<unsigned long>(hr_run),
               static_cast<unsigned long>(hr_map), bad, kBytes / 4);
        destroy_recording(env, device, rec);
        if (readback.resource) destroy_buffer(env, device, readback);
        if (upload.resource) destroy_buffer(env, device, upload);

        const uint32_t frees = m.frees;
        destroy_opened(env, device, opened);
        checkf(m.frees == frees + 1 && !engine_ddi::harness_pending_releases(device.context),
               "engine layout open: the destroy returns the borrowed memory once (%u frees, %u pending)",
               m.frees - frees, engine_ddi::harness_pending_releases(device.context));
    }

    // A buffer whose size is not a page multiple, with the binds of a vertex buffer that shaders read (the lab's
    // buffer-100 case of shared-interop): 100 bytes in a one-page allocation.
    {
        BC250_SHARED_RESOURCE record100 = buffer_record(100);
        record100.BindFlags = BC250_SR_BIND_VERTEX_BUFFER | BC250_SR_BIND_SHADER_RESOURCE;
        bc250_umd_alloc_private small_blob{};
        check(Bc250SharedResourceAllocInit(&small_blob, &record100) == 1 && small_blob.alloc_size == 4096,
              "engine layout open: the BC2A blob of a 100-byte buffer is one page");
        const uint32_t adoptions = m.adoptions, frees = m.frees;
        Opened o;
        hr = open_blobs(env, device, 0x50000012u, &small_blob, sizeof(small_blob), &record100, sizeof(record100), o);
        checkf(hr == S_OK && m.adoptions == adoptions + 1 && m.last_adopt_byte_size == 4096,
               "engine layout open: a 100-byte vertex and shader-resource buffer in one page opens (hr %08lx, %llu "
               "bytes adopted)",
               static_cast<unsigned long>(hr), static_cast<unsigned long long>(m.last_adopt_byte_size));
        if (hr == S_OK) {
            destroy_opened(env, device, o);
            checkf(m.frees == frees + 1, "engine layout open: the 100-byte buffer returns its memory once");
        }
    }

    // Two opens of one handle adopt twice, as on the LINEAR SURFACE form.
    {
        Opened a, b;
        const uint32_t adoptions = m.adoptions;
        const HRESULT hr_a = open_blobs(env, device, handle, &blob, sizeof(blob), &record, sizeof(record), a);
        const HRESULT hr_b = open_blobs(env, device, handle, &blob, sizeof(blob), &record, sizeof(record), b);
        checkf(hr_a == S_OK && hr_b == S_OK && m.adoptions == adoptions + 2,
               "engine layout open: the same handle opened twice adopts twice (hr %08lx %08lx, %u adopts)",
               static_cast<unsigned long>(hr_a), static_cast<unsigned long>(hr_b), m.adoptions - adoptions);
        if (hr_b == S_OK) destroy_opened(env, device, b);
        if (hr_a == S_OK) destroy_opened(env, device, a);
    }

    // The refusals, each with nothing adopted and the device kept.
    auto refused_record = [&](const BC250_SHARED_RESOURCE& r, const bc250_umd_alloc_private& a, UINT bytes,
                              const char* what) {
        const uint32_t adoptions = m.adoptions, errors = device.shell.device_errors;
        Opened o;
        const HRESULT refusal = open_blobs(env, device, handle, &a, sizeof(a), &r, bytes, o);
        checkf(refusal == E_OUTOFMEMORY && m.adoptions == adoptions && device.shell.device_errors == errors,
               "engine layout open: %s is refused with nothing adopted (hr %08lx, %u adopts)", what,
               static_cast<unsigned long>(refusal), m.adoptions - adoptions);
        if (SUCCEEDED(refusal)) destroy_opened(env, device, o);
    };
    {
        refused_record(record, blob, sizeof(record) - 1, "a record of 239 bytes");
        BC250_SHARED_RESOURCE other = record;
        other.DeviceUuid[0] ^= 1;
        refused_record(other, blob, sizeof(other), "a record of another device");
        bc250_umd_alloc_private one_page = blob;
        one_page.alloc_size = one_page.va_size = 4096;
        refused_record(record, one_page, sizeof(record), "an allocation below the record's memory");
        // The adopt refused by the shell: the open fails and the device lives.
        m.refuse_adopt = true;
        const uint32_t refusals = m.adopt_refusals;
        Opened o;
        hr = open_blobs(env, device, handle, &blob, sizeof(blob), &record, sizeof(record), o);
        checkf(hr == E_OUTOFMEMORY && m.adopt_refusals == refusals + 1,
               "engine layout open: a shell that refuses the adopt fails the open (hr %08lx)",
               static_cast<unsigned long>(hr));
        m.refuse_adopt = false;
    }

    // BD-373 step 4: LINEAR textures. One mip and one layer goes through the V15 entries on every adapter; 7 mips x 4
    // layers needs linear mips and arrays (RADV has them, NVIDIA does not: a SKIP line, and the open is refused by name
    // with nothing adopted).
    struct TextureShape {
        uint32_t mips, layers;
    };
    for (const TextureShape shape : {TextureShape{1, 1}, TextureShape{7, 4}}) {
        char what[96];
        std::snprintf(what, sizeof(what), "engine layout texture 64x64, %u mips, %u layers", shape.mips, shape.layers);
        BC250_SHARED_RESOURCE texture{};
        const HRESULT query = texture_record(device, shape.mips, shape.layers, &texture);
        bc250_umd_alloc_private texture_blob{};
        check(Bc250SharedResourceWhyOk(Bc250SharedResourceRecordWhy(&texture)) &&
                  Bc250SharedResourceAllocInit(&texture_blob, &texture) == 1,
              "fixture: the texture record and its BC2A blob are valid");
        const D3DKMT_HANDLE texture_handle = 0x50000021u;
        if (query == E_NOTIMPL) {
            std::printf("SKIP  %s: QueryLinearImageLayouts E_NOTIMPL, this adapter has no linear image of this shape; "
                        "the open must refuse it\n",
                        what);
            const uint32_t adoptions = m.adoptions;
            Opened o;
            hr = open_blobs(env, device, texture_handle, &texture_blob, sizeof(texture_blob), &texture, sizeof(texture), o);
            checkf(hr == E_OUTOFMEMORY && m.adoptions == adoptions && !device.shell.device_errors,
                   "%s: without an engine image the open is refused with nothing adopted (hr %08lx)", what,
                   static_cast<unsigned long>(hr));
            if (SUCCEEDED(hr)) destroy_opened(env, device, o);
            continue;
        }
        checkf(query == S_OK, "%s: QueryLinearImageLayouts (hr %08lx)", what, static_cast<unsigned long>(query));
        if (query != S_OK) continue;

        const uint32_t adoptions = m.adoptions, allocations = m.allocations, frees = m.frees;
        Opened o;
        hr = open_blobs(env, device, texture_handle, &texture_blob, sizeof(texture_blob), &texture, sizeof(texture), o);
        checkf(hr == S_OK && m.adoptions == adoptions + 1 && m.allocations == allocations &&
                   m.last_adopt_handle == texture_handle &&
                   m.last_adopt_flags == (engine_ddi::kMemoryDedicated | engine_ddi::kMemoryShareable |
                                          engine_ddi::kMemoryLinearSurface) &&
                   m.last_adopt_byte_size == texture_blob.alloc_size &&
                   m.last_adopt_alignment == texture.MemoryAlignment && m.last_adopt_type_bits == texture.MemoryTypeBits,
               "%s: one adopt of the whole allocation with the image's types and alignment (hr %08lx, flags %x, %llu "
               "bytes, alignment %llu, types %x)",
               what, static_cast<unsigned long>(hr), m.last_adopt_flags,
               static_cast<unsigned long long>(m.last_adopt_byte_size),
               static_cast<unsigned long long>(m.last_adopt_alignment), m.last_adopt_type_bits);
        if (hr == S_OK) {
            Buffer beside;
            const HRESULT placed = create_placed_buffer(env, device, o, 0, 4096, beside);
            checkf(placed == E_OUTOFMEMORY, "%s: a buffer placed on the opened texture's heap is refused (hr %08lx)",
                   what, static_cast<unsigned long>(placed));
            if (SUCCEEDED(placed)) destroy_buffer(env, device, beside);
            destroy_opened(env, device, o);
            checkf(m.frees == frees + 1 && !engine_ddi::harness_pending_releases(device.context),
                   "%s: the destroy returns the borrowed memory once (%u frees)", what, m.frees - frees);
        }

        // The match rule against the engine image: another layout and another VkFormat are refused with nothing
        // adopted; the creator's own create flags and usage are not compared.
        BC250_SHARED_RESOURCE other = texture;
        other.LayoutHash ^= 1;
        refused_record(other, texture_blob, sizeof(other), "a texture record with another layout");
        other = texture;
        other.VkFormat = VK_FORMAT_B8G8R8A8_UNORM;
        refused_record(other, texture_blob, sizeof(other), "a texture record with another VkFormat");
        other = texture;
        other.CreateFlags = 0;
        other.CreateUsage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        hr = open_blobs(env, device, texture_handle, &texture_blob, sizeof(texture_blob), &other, sizeof(other), o);
        checkf(hr == S_OK, "%s: the creator's own create flags and usage do not refuse the open (hr %08lx)", what,
               static_cast<unsigned long>(hr));
        if (hr == S_OK) destroy_opened(env, device, o);
    }

    checkf(m.frees == m.allocations + m.adoptions,
           "engine layout open: every allocation and every adopted import came back (%u frees, %u allocations, %u "
           "adopts)",
           m.frees, m.allocations, m.adoptions);
    check(engine_ddi::destroy_engine_queue(queue) == engine_ddi::QueueClose::Retired,
          "engine layout open: destroy_engine_queue reports Retired");
    uint32_t live = UINT32_MAX;
    hr = engine_ddi::destroy_device_context(device.context, &live);
    checkf(hr == S_OK && live == 0 && !device.shell.device_errors && !device.shell.list_errors,
           "engine layout open: destroy_device_context S_OK with no live object and no error (hr %08lx, %u live)",
           static_cast<unsigned long>(hr), live);
}

} // namespace

} // namespace harness
