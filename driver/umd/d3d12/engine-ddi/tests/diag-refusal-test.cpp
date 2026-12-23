// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Native host test for engine-ddi diagnostic lines (release and lab flavours alike):
//   1. Adopted-heap lifecycle lines (open_placeable_heap/open_existing_heap and destroy_heap_and_resource),
//      non-adopted silence, and the 32-line process budget.
//   2. Named refusal lines for the four previously silent report_list sites:
//      - FailSafe::graphics_only on the compute table,
//      - reject_in_compute_table (ClearRenderTargetView, ResourceResolveSubresource),
//      - CopyTextureRegion (copy_location, invalid box, copy_slices),
//      - ResourceBarrier (both the legacy loop and the post-ranged validation loop).
#include "internal.h"
#include "../../stdio-log.h"
#include "../../../../contract/bc250_shared_surface.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <share.h>
#include <string>

namespace {
int failures = 0;
void check(bool ok, const char* format, ...) {
    char text[640];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", text);
    failures += ok ? 0 : 1;
}

struct StubUnknown final : IUnknown {
    std::atomic<ULONG> refs{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
};

class StubFence final : public ID3D12Fence {
public:
    UINT64 value = 0;
    ULONG refs = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOTIMPL;
    }
    UINT64 STDMETHODCALLTYPE GetCompletedValue() override { return value; }
    HRESULT STDMETHODCALLTYPE SetEventOnCompletion(UINT64, HANDLE) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Signal(UINT64) override { return E_NOTIMPL; }
};

struct ShellState {
    unsigned device_errors = 0;
    HRESULT last_device_hr = S_OK;
    unsigned list_errors = 0;
    HRESULT last_list_hr = S_OK;
    unsigned adopted = 0;
    unsigned freed = 0;
    StubUnknown fake_heap;
};

engine_ddi::DeviceContext* g_context = nullptr;

engine_ddi::DeviceContext* APIENTRY resolve_device(D3D12DDI_HDEVICE h) {
    return h.pDrvPrivate ? static_cast<engine_ddi::DeviceContext*>(h.pDrvPrivate) : g_context;
}
void APIENTRY on_device_error(void* shell, HRESULT hr) {
    auto* s = static_cast<ShellState*>(shell);
    ++s->device_errors;
    s->last_device_hr = hr;
}
void APIENTRY on_list_error(void* shell, D3D12DDI_HRTCOMMANDLIST, HRESULT hr) {
    auto* s = static_cast<ShellState*>(shell);
    ++s->list_errors;
    s->last_list_hr = hr;
}
BOOL APIENTRY on_device_lost(void*) { return FALSE; }
HRESULT APIENTRY on_bind_table(void*, D3D12DDI_HRTCOMMANDLIST, uint32_t) { return S_OK; }
HRESULT APIENTRY on_adopt_memory(void* shell, const engine_ddi::AdoptRequest* req, engine_ddi::ImportedMemory* out) {
    auto* s = static_cast<ShellState*>(shell);
    ++s->adopted;
    *out = {};
    out->size = sizeof(*out);
    out->memory = (VkDeviceMemory)(uintptr_t)(0x2000u + s->adopted);
    out->allocation = req->allocation;
    out->byte_size = req->byte_size;
    out->memory_type_index = 0;
    out->gpu_va = 0x50000000ull + static_cast<uint64_t>(s->adopted) * 0x10000ull;
    return S_OK;
}
HRESULT APIENTRY on_free_memory(void* shell, const engine_ddi::ImportedMemory*) {
    ++static_cast<ShellState*>(shell)->freed;
    return S_OK;
}
HRESULT APIENTRY on_create_heap_from_memory(void*, const BC250_VKD3D_IMPORTED_MEMORY*,
                                            const D3D12_HEAP_DESC*, REFIID, void** out) {
    static StubUnknown heap_obj;
    heap_obj.AddRef();
    *out = reinterpret_cast<ID3D12Heap*>(&heap_obj);
    return S_OK;
}

std::string log_path;

std::string read_log() {
    std::string text;
    FILE* f = _fsopen(log_path.c_str(), "rb", _SH_DENYNO);
    if (!f) return text;
    char chunk[4096];
    size_t n = 0;
    while ((n = std::fread(chunk, 1, sizeof(chunk), f)) > 0) text.append(chunk, n);
    std::fclose(f);
    return text;
}

unsigned count_substr(const std::string& text, const std::string& what) {
    unsigned n = 0;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + what.size())) ++n;
    return n;
}

bool join_recording() {
    char cwd[MAX_PATH]{};
    const DWORD n = GetCurrentDirectoryA(sizeof(cwd), cwd);
    if (!n || n >= sizeof(cwd)) return false;
    const std::string root = std::string(cwd) + "\\diag-refusal-test";
    std::string folder = root;
    CreateDirectoryA(root.c_str(), nullptr);
    for (const char* part : {"\\amdgpu-wddm", "\\logs", "\\games"}) {
        folder += part;
        CreateDirectoryA(folder.c_str(), nullptr);
    }
    log_path = folder + "\\diag-refusal-test.log";
    FILE* f = _fsopen(log_path.c_str(), "wb", _SH_DENYNO);
    if (!f) return false;
    std::fclose(f);
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const unsigned long long until =
        ((static_cast<unsigned long long>(now.dwHighDateTime) << 32) | now.dwLowDateTime) + 36000000000ull;
    char marker[48];
    std::snprintf(marker, sizeof(marker), "%lu;%016llX", GetCurrentProcessId(), until);
    return SetEnvironmentVariableA("ProgramData", root.c_str()) &&
           SetEnvironmentVariableA("AMDGPU_WDDM_LOG", ("file:" + log_path).c_str()) &&
           SetEnvironmentVariableA("AMDGPU_WDDM_GAMELOG", marker);
}

void make_existing_heap_open(BC250_GDI_PRIVATE& gdi, D3DDDI_OPENALLOCATIONINFO& alloc_info,
                             D3D12DDIARG_OPENHEAP_0003& args, D3DKMT_HANDLE alloc_handle, uint64_t bytes) {
    gdi = {};
    gdi.Surface.Magic = BC250_WDDM_ALLOCATION_PRIVATE_MAGIC;
    gdi.Surface.Version = 1;
    gdi.Surface.Width = static_cast<UINT32>(bytes);
    gdi.Surface.Height = 1;
    gdi.Surface.Pitch = static_cast<UINT32>(bytes);
    gdi.Surface.Format = 0;
    gdi.Surface.Size = bytes;
    gdi.Magic = BC250_GDI_PRIVATE_MAGIC;
    gdi.Type = BC250_GDISURFACE_TEXTURE_CPUVISIBLE_CROSSADAPTER;
    alloc_info = {};
    alloc_info.hAllocation = alloc_handle;
    alloc_info.pPrivateDriverData = &gdi;
    alloc_info.PrivateDriverDataSize = sizeof(gdi);
    args = {};
    args.NumAllocations = 1;
    args.pOpenAllocationInfo = &alloc_info;
}
} // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (!join_recording()) {
        std::printf("FAIL  the test cannot make its recording folder\nFAILED\n");
        return 1;
    }
    check(amdgpu_wddm_log::enabled(), "recording sink joined through marker");

    ShellState shell;
    StubFence fence;
    engine_ddi::DeviceContext context;
    g_context = &context;
    context.mode = engine_ddi::MemoryMode::RuntimeBacked;
    context.release_two_phase = false;
    context.hooks = {sizeof(engine_ddi::ShellHooks), &shell, on_device_error, on_list_error, on_device_lost,
                     on_bind_table, nullptr, on_free_memory, on_adopt_memory};
    context.funcs.CreateHeapFromMemory = on_create_heap_from_memory;

    engine_ddi::EngineQueue queue{};
    queue.context = &context;
    queue.fence = &fence;
    queue.id = 1;
    queue.slot = 0;
    queue.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    InitializeSRWLock(&queue.submit_lock);
    context.queues[0] = &queue;
    context.queue_mask = 1;

    engine_ddi::FillInfo fill{sizeof(engine_ddi::FillInfo), resolve_device};
    D3D12DDI_DEVICE_FUNCS_CORE_0088 core{};
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 compute_table{};
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 graphics_table{};
    check(engine_ddi::fill_device_core(&core, sizeof(core), &fill) == S_OK, "fill_device_core");
    check(engine_ddi::fill_command_list(&compute_table, sizeof(compute_table), engine_ddi::kComputeListTable, &fill) ==
              S_OK,
          "fill_command_list(compute)");
    check(engine_ddi::fill_command_list(&graphics_table, sizeof(graphics_table), engine_ddi::kGraphicsListTable,
                                        &fill) == S_OK,
          "fill_command_list(graphics)");

    D3D12DDI_HDEVICE hdev{&context};

    // 1. Adopted heap open + destroy (heap-only, refs 1 -> 0, release=1).
    {
        BC250_GDI_PRIVATE gdi{};
        D3DDDI_OPENALLOCATIONINFO alloc_info{};
        D3D12DDIARG_OPENHEAP_0003 args{};
        make_existing_heap_open(gdi, alloc_info, args, 0x1234, 65536);
        engine_ddi::HeapRecord heap_rec{};
        D3D12DDI_HHEAP hheap{&heap_rec};
        const HRESULT hr = core.pfnOpenHeapAndResource(hdev, &args, hheap, {}, {}, {});
        const uint64_t id = heap_rec.backing ? heap_rec.backing->id : 0;
        check(hr == S_OK && heap_rec.backing && heap_rec.backing->adopted,
              "open_existing_heap heap-only succeeded (hr=%08lx, id=%llu)", static_cast<unsigned long>(hr),
              static_cast<unsigned long long>(id));
        char expect_open[160];
        std::snprintf(expect_open, sizeof(expect_open),
                      "engine-ddi: adopted heap open: id=%llu alloc=0x1234 hheap=1 hres=0 bytes=65536 refs=1\n",
                      static_cast<unsigned long long>(id));
        check(count_substr(read_log(), expect_open) == 1, "adopted open line recorded: %s", expect_open);

        D3DKMT_HANDLE owner_alloc = 0;
        void* owner_cookie = nullptr;
        check(engine_ddi::destroy_owner_allocation(&context, hheap, {}, &owner_alloc, &owner_cookie) == S_OK &&
                  owner_alloc == 0x1234 && owner_cookie == heap_rec.backing->memory.cookie,
              "destroy_owner_allocation resolves adopted heap-only backing (alloc=0x%x)",
              static_cast<unsigned>(owner_alloc));

        core.pfnDestroyHeapAndResource(hdev, hheap, {});
        char expect_destroy[160];
        std::snprintf(expect_destroy, sizeof(expect_destroy),
                      "engine-ddi: adopted heap destroy (heap): id=%llu hheap=1 hres=0 refs=0 release=1\n",
                      static_cast<unsigned long long>(id));
        check(count_substr(read_log(), expect_destroy) == 1 && shell.freed == 1,
              "adopted heap-only destroy logged refs=0 release=1 (freed=%u)", shell.freed);
    }

    // 2. Adopted heap with a placed resource still alive at heap destroy (refs 2 -> 1 release=0, then 1 -> 0 release=1).
    {
        BC250_GDI_PRIVATE gdi{};
        D3DDDI_OPENALLOCATIONINFO alloc_info{};
        D3D12DDIARG_OPENHEAP_0003 args{};
        make_existing_heap_open(gdi, alloc_info, args, 0x2345, 65536);
        engine_ddi::HeapRecord heap_rec{};
        D3D12DDI_HHEAP hheap{&heap_rec};
        check(core.pfnOpenHeapAndResource(hdev, &args, hheap, {}, {}, {}) == S_OK, "open second adopted heap");
        engine_ddi::Backing* b = heap_rec.backing;
        const uint64_t id = b->id;
        StubUnknown res_obj;
        res_obj.AddRef();
        engine_ddi::backing_acquire(b);
        engine_ddi::ResourceRecord res_rec{};
        res_rec.h = {engine_ddi::Tag::Resource, 0, &res_obj, &context};
        res_rec.backing = b;
        res_rec.kind = engine_ddi::ResourceKind::Placed;
        context.live.fetch_add(1);

        const unsigned freed_before = shell.freed;
        D3DKMT_HANDLE owner_alloc = 0;
        void* owner_cookie = nullptr;
        check(engine_ddi::destroy_owner_allocation(&context, hheap, {}, &owner_alloc, &owner_cookie) == S_OK &&
                  owner_alloc == 0x2345 && owner_cookie == b->memory.cookie,
              "destroy_owner_allocation resolves adopted heap before placed resource");
        check(engine_ddi::destroy_owner_allocation(&context, {}, D3D12DDI_HRESOURCE{&res_rec}, &owner_alloc,
                                                   &owner_cookie) == S_OK &&
                  owner_alloc == 0x2345 && owner_cookie == b->memory.cookie,
              "destroy_owner_allocation resolves placed resource on adopted heap");
        core.pfnDestroyHeapAndResource(hdev, hheap, {});
        char expect_heap[160];
        std::snprintf(expect_heap, sizeof(expect_heap),
                      "engine-ddi: adopted heap destroy (heap): id=%llu hheap=1 hres=0 refs=1 release=0\n",
                      static_cast<unsigned long long>(id));
        check(count_substr(read_log(), expect_heap) == 1 && shell.freed == freed_before,
              "heap destroy while placed resource alive logged refs=1 release=0");

        core.pfnDestroyHeapAndResource(hdev, {}, D3D12DDI_HRESOURCE{&res_rec});
        char expect_res[160];
        std::snprintf(expect_res, sizeof(expect_res),
                      "engine-ddi: adopted heap destroy (res): id=%llu hheap=0 hres=1 refs=0 release=1\n",
                      static_cast<unsigned long long>(id));
        check(count_substr(read_log(), expect_res) == 1 && shell.freed == freed_before + 1,
              "placed resource destroy logged refs=0 release=1");
    }

    // 3. Non-adopted heap destroy writes zero adopted lifecycle lines.
    {
        auto* b = engine_ddi::make_new<engine_ddi::Backing>();
        b->release_node = engine_ddi::make_new<engine_ddi::PendingRelease>();
        b->refs.store(1);
        b->device = &context;
        b->adopted = false;
        b->id = 99999;
        StubUnknown heap_obj;
        heap_obj.AddRef();
        engine_ddi::HeapRecord heap_rec{{engine_ddi::Tag::Heap, 0, &heap_obj, &context}, b};
        context.live.fetch_add(1);
        D3DKMT_HANDLE owner_alloc = 1;
        void* owner_cookie = &heap_rec;
        check(engine_ddi::destroy_owner_allocation(&context, D3D12DDI_HHEAP{&heap_rec}, {}, &owner_alloc,
                                                   &owner_cookie) == S_FALSE &&
                  owner_alloc == 0 && owner_cookie == nullptr,
              "destroy_owner_allocation returns S_FALSE for non-adopted heap");
        core.pfnDestroyHeapAndResource(hdev, D3D12DDI_HHEAP{&heap_rec}, {});
        check(count_substr(read_log(), "id=99999 ") == 0, "non-adopted heap destroy logs no adopted line");
    }

    // 4. Adopted lifecycle budget stops at 32 lines with one summary line.
    {
        for (unsigned i = 0; i < 20; ++i) {
            BC250_GDI_PRIVATE gdi{};
            D3DDDI_OPENALLOCATIONINFO alloc_info{};
            D3D12DDIARG_OPENHEAP_0003 args{};
            make_existing_heap_open(gdi, alloc_info, args, 0x3000 + i, 65536);
            engine_ddi::HeapRecord heap_rec{};
            D3D12DDI_HHEAP hheap{&heap_rec};
            if (core.pfnOpenHeapAndResource(hdev, &args, hheap, {}, {}, {}) == S_OK)
                core.pfnDestroyHeapAndResource(hdev, hheap, {});
        }
        const std::string text = read_log();
        const unsigned total_adopted =
            count_substr(text, "engine-ddi: adopted heap open: ") +
            count_substr(text, "engine-ddi: adopted heap destroy (");
        const char* cap_line = "engine-ddi: adopted heap lifecycle: 32 lines are written; later ones are not\n";
        check(total_adopted == 32 && count_substr(text, cap_line) == 1,
              "adopted lifecycle budget caps at 32 lines (got %u, cap lines %u)", total_adopted,
              count_substr(text, cap_line));
    }

    // Command list records for the 4 previously silent report_list sites.
    StubUnknown list_obj;
    engine_ddi::CommandListRecord compute_list{};
    compute_list.h = {engine_ddi::Tag::CommandList, 0, &list_obj, &context};
    compute_list.type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    compute_list.table = engine_ddi::kComputeListTable;
    compute_list.recording = true;
    D3D12DDI_HCOMMANDLIST hcompute{&compute_list};

    engine_ddi::CommandListRecord direct_list{};
    direct_list.h = {engine_ddi::Tag::CommandList, 0, &list_obj, &context};
    direct_list.type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    direct_list.table = engine_ddi::kGraphicsListTable;
    direct_list.recording = true;
    D3D12DDI_HCOMMANDLIST hdirect{&direct_list};

    // 5. FailSafe::graphics_only on the compute table.
    {
        const unsigned before = shell.list_errors;
        shell.last_list_hr = S_OK;
        compute_table.pfnDrawInstanced(hcompute, 3, 1, 0, 0);
        const std::string text = read_log();
        check(shell.list_errors == before + 1 && shell.last_list_hr == E_INVALIDARG &&
                  count_substr(text, "engine-ddi: graphics-only slot L+0x") >= 1 &&
                  count_substr(text, "called on compute table (list type=2 table=1): hr=80070057") == 1,
              "FailSafe::graphics_only logs slot, table and hr before report_list");
    }

    // 6. reject_in_compute_table via ClearRenderTargetView and ResourceResolveSubresource.
    {
        const unsigned before = shell.list_errors;
        const FLOAT rgba[4]{};
        graphics_table.pfnClearRenderTargetView(hcompute, D3D12DDI_CPU_DESCRIPTOR_HANDLE{1}, rgba, 0, nullptr);
        graphics_table.pfnResourceResolveSubresource(hcompute, {}, 0, {}, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
        const std::string text = read_log();
        check(shell.list_errors == before + 2 && shell.last_list_hr == E_INVALIDARG &&
                  count_substr(text, "engine-ddi: ClearRenderTargetView: rejected on compute table (list type=2 table=1): hr=80070057") == 1 &&
                  count_substr(text, "engine-ddi: ResourceResolveSubresource: rejected on compute table (list type=2 table=1): hr=80070057") == 1,
              "reject_in_compute_table logs slot names and table");
    }

    // 7. CopyTextureRegion: copy_location failure, invalid box, and copy_slices failure.
    {
        StubUnknown dst_obj, src_obj;
        engine_ddi::ResourceRecord dst_rec{}, src_rec{};
        dst_rec.h = {engine_ddi::Tag::Resource, 0, &dst_obj, &context};
        dst_rec.desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        dst_rec.desc.Format = DXGI_FORMAT_UNKNOWN;
        src_rec.h = {engine_ddi::Tag::Resource, 0, &src_obj, &context};
        src_rec.desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        src_rec.desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        src_rec.desc.Width = 16;
        src_rec.desc.Height = 16;
        src_rec.desc.DepthOrArraySize = 2;
        src_rec.desc.MipLevels = 1;

        D3D12DDIARG_BUFFER_PLACEMENT pdst{}, psrc{};
        pdst.BaseAddress.UMD.hResource = {&dst_rec};
        psrc.BaseAddress.UMD.hResource = {&src_rec};

        // 7a. copy_location failure (unknown layout on dst).
        D3D12DDIARG_PLACED_RESOURCE bad_dst{};
        bad_dst.Layout = static_cast<D3D12DDI_RESOURCE_LAYOUT>(99);
        D3D12DDIARG_PLACED_RESOURCE ok_src{};
        ok_src.Layout = D3D12DDI_RL_SELECT_SUBRESOURCE;
        const unsigned before = shell.list_errors;
        graphics_table.pfnCopyTextureRegion(hdirect, &pdst, bad_dst, 0, 0, 0, &psrc, ok_src, nullptr);
        std::string text = read_log();
        check(shell.list_errors == before + 1 && shell.last_list_hr == E_INVALIDARG &&
                  count_substr(text, "engine-ddi: CopyTextureRegion refused (dst: unknown placement layout): hr=80070057") == 1,
              "CopyTextureRegion logs copy_location refusal");

        // 7b. invalid box.
        D3D12DDIARG_PLACED_RESOURCE ok_dst{};
        ok_dst.Layout = D3D12DDI_RL_SELECT_SUBRESOURCE;
        D3D12DDI_BOX bad_box{8, 0, 0, 4, 4, 1};
        graphics_table.pfnCopyTextureRegion(hdirect, &pdst, ok_dst, 0, 0, 0, &psrc, ok_src, &bad_box);
        text = read_log();
        check(shell.list_errors == before + 2 && shell.last_list_hr == E_INVALIDARG &&
                  count_substr(text, "engine-ddi: CopyTextureRegion refused (invalid box): hr=80070057") == 1,
              "CopyTextureRegion logs invalid box refusal");

        // 7c. copy_slices failure (3D split footprint with z overflow).
        D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT phys{};
        phys.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        phys.PhysicalWidth = 16;
        phys.PhysicalHeight = 16;
        phys.PhysicalDepth = 2;
        phys.Pitch = 256;
        phys.SlicePitch = 256 * 20; // > 256 * 16 triggers split slice copy (dpitch != 0)
        D3D12DDIARG_PLACED_RESOURCE split_dst{};
        split_dst.Layout = D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED;
        split_dst.pLayout = &phys;
        graphics_table.pfnCopyTextureRegion(hdirect, &pdst, split_dst, 0, 0, UINT32_MAX, &psrc, ok_src, nullptr);
        text = read_log();
        check(shell.list_errors == before + 3 && shell.last_list_hr == E_INVALIDARG &&
                  count_substr(text, "engine-ddi: CopyTextureRegion copy_slices refused (dst z overflow): hr=80070057") == 1,
              "CopyTextureRegion logs copy_slices refusal");
    }

    // 8. ResourceBarrier: first loop (:4012) and post-ranged loop (:4044).
    {
        const unsigned before = shell.list_errors;
        D3D12DDIARG_RESOURCE_BARRIER_0022 b1{};
        b1.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION;
        b1.Flags = D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY;
        b1.Transition.StateBefore = D3D12DDI_RESOURCE_STATE_COMMON;
        b1.Transition.StateAfter = D3D12DDI_RESOURCE_STATE_COPY_DEST;
        graphics_table.pfnResourceBarrier(hdirect, 1, &b1);
        std::string text = read_log();
        check(shell.list_errors == before + 1 && shell.last_list_hr == E_INVALIDARG &&
                  count_substr(text, "engine-ddi: ResourceBarrier refused (transition invalid resource): hr=80070057 index=0/1 type=0 flags=0x1") == 1,
              "ResourceBarrier logs first-loop refusal");

        D3D12DDIARG_RESOURCE_BARRIER_0022 b2[2]{};
        b2[0].Type = D3D12DDI_RESOURCE_BARRIER_TYPE_0022_RANGED;
        b2[0].Flags = D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ATOMIC_COPY;
        b2[1].Type = static_cast<D3D12DDI_RESOURCE_BARRIER_TYPE>(99);
        b2[1].Flags = D3D12DDI_RESOURCE_BARRIER_FLAG_END_ONLY;
        graphics_table.pfnResourceBarrier(hdirect, 2, b2);
        text = read_log();
        check(shell.list_errors == before + 2 && shell.last_list_hr == E_INVALIDARG &&
                  count_substr(text, "engine-ddi: ResourceBarrier refused (unknown barrier type): hr=80070057 index=1/2 type=99 flags=0x2") == 1,
              "ResourceBarrier logs post-ranged-loop refusal");
    }

    std::printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
