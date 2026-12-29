// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Dedicated child test executable for P019.6 Pre (6c) legacy DXVK extra-VSync callback per-source pacing:
// exercises real dxgi14.pfnPresent and dxgi14.pfnPresent1 through ddi-present.cpp -> VBlankPacer::wait
// with AMDGPU_WDDM_VSYNC=1 set in the process environment before the first app_settings::process_settings() call.
#include "ddi-wddm2.h"
#include "ddi-wddm22.h"
#include "ddi-present.h"
#include "ddi-table.h"
#include "ddi-resource.h"
#include "ddi-negotiation.h"
#include "engine-abi.h"
#include "vblank-pacer.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <vector>

using namespace bc250::umd;

namespace {

#define CHECK(x) do { \
    if (!(x)) { \
        std::printf("FAIL vblank-pacer line %d: %s\n", __LINE__, #x); \
        std::fflush(stdout); \
        std::abort(); \
    } \
} while (0)

constexpr UINT64 kDeviceLuid = 0x1122334455667788ull;
constexpr UINT64 kForeignLuid = 0x9988776655443322ull;

struct FakeOutput {
    wchar_t name[32];
    DWORD state_flags;
    UINT64 luid;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID source;
    D3DKMT_HANDLE adapter_base;
};

struct WaitRecord {
    D3DKMT_HANDLE adapter;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID source;
};

struct FakeKmtState {
    SRWLOCK mu = SRWLOCK_INIT;
    std::vector<FakeOutput> outputs;
    std::vector<WaitRecord> waits;
    std::vector<D3DKMT_HANDLE> live_handles;
    unsigned open_count = 0;
    unsigned close_count = 0;
    NTSTATUS next_wait_status = 0;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID fail_source = BC250_VIDPN_SOURCE_UNINITIALIZED;
    D3DKMT_HANDLE next_unique = 0;
    HANDLE block_wait_entered = nullptr;
    HANDLE block_wait_release = nullptr;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID block_source = BC250_VIDPN_SOURCE_UNINITIALIZED;

    bool handle_is_live_locked(D3DKMT_HANDLE h) const {
        for (D3DKMT_HANDLE cur : live_handles)
            if (cur == h) return true;
        return false;
    }

    void reset_outputs() {
        AcquireSRWLockExclusive(&mu);
        outputs.clear();
        waits.clear();
        next_wait_status = 0;
        fail_source = BC250_VIDPN_SOURCE_UNINITIALIZED;
        block_wait_entered = nullptr;
        block_wait_release = nullptr;
        block_source = BC250_VIDPN_SOURCE_UNINITIALIZED;
        ReleaseSRWLockExclusive(&mu);
    }

    void add_output(const wchar_t *name, DWORD flags, UINT64 luid,
                    D3DDDI_VIDEO_PRESENT_SOURCE_ID source, D3DKMT_HANDLE base) {
        FakeOutput o{};
        wcsncpy_s(o.name, name, _TRUNCATE);
        o.state_flags = flags;
        o.luid = luid;
        o.source = source;
        o.adapter_base = base;
        AcquireSRWLockExclusive(&mu);
        outputs.push_back(o);
        ReleaseSRWLockExclusive(&mu);
    }
} g_kmt;

BOOL WINAPI fake_enum_displays(LPCWSTR device, DWORD index, PDISPLAY_DEVICEW out, DWORD) {
    AcquireSRWLockExclusive(&g_kmt.mu);
    if (device != nullptr || !out || index >= g_kmt.outputs.size()) {
        ReleaseSRWLockExclusive(&g_kmt.mu);
        return FALSE;
    }
    const auto o = g_kmt.outputs[index];
    ReleaseSRWLockExclusive(&g_kmt.mu);
    wcsncpy_s(out->DeviceName, o.name, _TRUNCATE);
    out->StateFlags = o.state_flags;
    return TRUE;
}

NTSTATUS APIENTRY fake_open_from_gdi(D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME *args) {
    if (!args) return static_cast<NTSTATUS>(0xC000000DL);
    AcquireSRWLockExclusive(&g_kmt.mu);
    for (const auto &o : g_kmt.outputs) {
        if (std::wcscmp(o.name, args->DeviceName) == 0) {
            std::memcpy(&args->AdapterLuid, &o.luid, sizeof(o.luid));
            args->VidPnSourceId = o.source;
            args->hAdapter = o.adapter_base;
            ++g_kmt.open_count;
            g_kmt.live_handles.push_back(args->hAdapter);
            ReleaseSRWLockExclusive(&g_kmt.mu);
            return 0;
        }
    }
    ReleaseSRWLockExclusive(&g_kmt.mu);
    return static_cast<NTSTATUS>(0xC000000DL);
}

NTSTATUS APIENTRY fake_close_adapter(const D3DKMT_CLOSEADAPTER *args) {
    if (!args || !args->hAdapter) return static_cast<NTSTATUS>(0xC000000DL);
    AcquireSRWLockExclusive(&g_kmt.mu);
    ++g_kmt.close_count;
    for (size_t i = 0; i < g_kmt.live_handles.size(); ++i) {
        if (g_kmt.live_handles[i] == args->hAdapter) {
            g_kmt.live_handles.erase(g_kmt.live_handles.begin() + static_cast<ptrdiff_t>(i));
            ReleaseSRWLockExclusive(&g_kmt.mu);
            return 0;
        }
    }
    ReleaseSRWLockExclusive(&g_kmt.mu);
    CHECK(!"closing an adapter handle that is not open");
    return static_cast<NTSTATUS>(0xC000000DL);
}

NTSTATUS APIENTRY fake_wait_vblank(const D3DKMT_WAITFORVERTICALBLANKEVENT *args) {
    if (!args || !args->hAdapter) return static_cast<NTSTATUS>(0xC000000DL);
    // Verify handle is live on entry AND stays live until wait_vblank returns (zero use-after-close).
    HANDLE entered = nullptr;
    HANDLE release = nullptr;
    AcquireSRWLockExclusive(&g_kmt.mu);
    CHECK(g_kmt.handle_is_live_locked(args->hAdapter));
    if (g_kmt.block_wait_entered && g_kmt.block_wait_release &&
        (g_kmt.block_source == BC250_VIDPN_SOURCE_UNINITIALIZED || g_kmt.block_source == args->VidPnSourceId)) {
        entered = g_kmt.block_wait_entered;
        release = g_kmt.block_wait_release;
        g_kmt.block_wait_entered = nullptr;
        g_kmt.block_wait_release = nullptr;
    }
    ReleaseSRWLockExclusive(&g_kmt.mu);

    if (entered && release) {
        CHECK(SetEvent(entered));
        CHECK(WaitForSingleObject(release, 5000) == WAIT_OBJECT_0);
    }

    AcquireSRWLockExclusive(&g_kmt.mu);
    CHECK(g_kmt.handle_is_live_locked(args->hAdapter));
    if (g_kmt.next_wait_status < 0 &&
        (g_kmt.fail_source == BC250_VIDPN_SOURCE_UNINITIALIZED || g_kmt.fail_source == args->VidPnSourceId)) {
        const NTSTATUS status = g_kmt.next_wait_status;
        g_kmt.next_wait_status = 0;
        g_kmt.fail_source = BC250_VIDPN_SOURCE_UNINITIALIZED;
        ReleaseSRWLockExclusive(&g_kmt.mu);
        return status;
    }
    g_kmt.waits.push_back({args->hAdapter, args->VidPnSourceId});
    ReleaseSRWLockExclusive(&g_kmt.mu);
    return 0;
}

const VBlankPacerKmt kFakeKmt = {
    fake_open_from_gdi,
    fake_close_adapter,
    fake_wait_vblank,
    fake_enum_displays,
};

// Minimal WARP + callback harness matching ddi-present-batch-test.cpp so real pfnPresent and pfnPresent1
// execute through ddi-present.cpp:397 into DeviceOwner::vblank_pacer().
ID3D11Device *g_com_device = nullptr;
ID3D11DeviceContext *g_com_context = nullptr;
int g_identity = 0;
int g_present_context = 0;
int g_opaque = 0;
UINT64 g_present_cpu = 0;
BOOL g_last_sync_valid = FALSE;
UINT g_last_sync_interval = 0;
unsigned g_present_cb_count = 0;

struct FakeEngine final : IBc250DxvkDevice4 {
    ULONG refs = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override {
        if (id != __uuidof(IBc250DxvkDevice4)) { *out = nullptr; return E_NOINTERFACE; }
        *out = static_cast<IBc250DxvkDevice4 *>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
    HRESULT STDMETHODCALLTYPE GetD3D11Device(REFIID id, void **out) override { return g_com_device->QueryInterface(id, out); }
    HRESULT STDMETHODCALLTYPE GetImmediateContext(REFIID id, void **out) override { return g_com_context->QueryInterface(id, out); }
    HRESULT STDMETHODCALLTYPE CreateShader(const BC250_DXVK_SHADER_DESC *, REFIID, void **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateInputLayout(const BC250_DXVK_INPUT_LAYOUT *, ID3D11InputLayout **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetVertexFormat(DXGI_FORMAT, VkFormat *, UINT *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetImageCreateInfo(const D3D11_TEXTURE2D_DESC1 *, VkImageCreateInfo *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage(const D3D11_TEXTURE2D_DESC1 *, VkImage, ID3D11Texture2D **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE WaitForResourceIdle(ID3D11Resource *) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE IsResourceBusy(ID3D11Resource *, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SubmitForPresent(ID3D11Resource *, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE RotateResourceIdentities(ID3D11Resource *const *, UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Blt(const BC250_DXVK_BLT *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Blt1(const BC250_DXVK_BLT1 *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage2(const D3D11_TEXTURE2D_DESC1 *, const VkImageCreateInfo *, VkImage, ID3D11Texture2D **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupportAtLevel(D3D_FEATURE_LEVEL, D3D11_FEATURE, void *, UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE TrimMemory() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE TakeDeferredError() override { return S_OK; }
} g_engine;

VkPhysicalDeviceFeatures2 g_features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
VkResult VKAPI_PTR vk_create_instance(const VkInstanceCreateInfo *, const VkAllocationCallbacks *, VkInstance *out) { *out = reinterpret_cast<VkInstance>(1); return VK_SUCCESS; }
void VKAPI_PTR vk_destroy_instance(VkInstance, const VkAllocationCallbacks *) {}
VkResult VKAPI_PTR vk_enum_devices(VkInstance, uint32_t *count, VkPhysicalDevice *out) { *count = 1; if (out) *out = reinterpret_cast<VkPhysicalDevice>(2); return VK_SUCCESS; }
void VKAPI_PTR vk_get_props2(VkPhysicalDevice, VkPhysicalDeviceProperties2 *out) {
    auto *id = static_cast<VkPhysicalDeviceIDProperties *>(out->pNext);
    UINT64 luid = kDeviceLuid;
    std::memcpy(id->deviceLUID, &luid, sizeof(luid));
    id->deviceLUIDValid = VK_TRUE;
}
VkResult VKAPI_PTR vk_create_device(VkPhysicalDevice, const VkDeviceCreateInfo *, const VkAllocationCallbacks *, VkDevice *out) { *out = reinterpret_cast<VkDevice>(3); return VK_SUCCESS; }
void VKAPI_PTR vk_destroy_device(VkDevice, const VkAllocationCallbacks *) {}
void VKAPI_PTR vk_get_queue(VkDevice, uint32_t, uint32_t, VkQueue *out) { *out = reinterpret_cast<VkQueue>(4); }
PFN_vkVoidFunction VKAPI_PTR vk_gipa(VkInstance, const char *name) {
#define ENTRY(n, f) if (!std::strcmp(name, n)) return reinterpret_cast<PFN_vkVoidFunction>(f)
    ENTRY("vkCreateInstance", vk_create_instance);
    ENTRY("vkDestroyInstance", vk_destroy_instance);
    ENTRY("vkEnumeratePhysicalDevices", vk_enum_devices);
    ENTRY("vkGetPhysicalDeviceProperties2", vk_get_props2);
    ENTRY("vkCreateDevice", vk_create_device);
    ENTRY("vkDestroyDevice", vk_destroy_device);
    ENTRY("vkGetDeviceQueue", vk_get_queue);
#undef ENTRY
    return nullptr;
}

HRESULT APIENTRY cb_adapter(const BC250_DXVK_VULKAN_INSTANCE *, BC250_DXVK_ADAPTER_INFO *out) { out->MaxFeatureLevel = D3D_FEATURE_LEVEL_11_0; return S_OK; }
HRESULT APIENTRY cb_requirements(const BC250_DXVK_VULKAN_INSTANCE *, BC250_DXVK_DEVICE_REQUIREMENTS *out) { out->Features = &g_features; return S_OK; }
void APIENTRY cb_free_requirements(BC250_DXVK_DEVICE_REQUIREMENTS *) {}
HRESULT APIENTRY cb_create_engine(const BC250_DXVK_DEVICE_CREATE_INFO *, IBc250DxvkDevice **out) { g_engine.refs = 1; *out = &g_engine; return S_OK; }
HRESULT APIENTRY cb_create_context(HANDLE, D3DDDICB_CREATECONTEXTVIRTUAL *out) { out->hContext = &g_present_context; return S_OK; }
HRESULT APIENTRY cb_destroy_context(HANDLE, const D3DDDICB_DESTROYCONTEXT *) { return S_OK; }
HRESULT APIENTRY cb_destroy_sync(HANDLE, const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT *) { return S_OK; }
void APIENTRY cb_set_error(D3D10DDI_HRTCORELAYER, HRESULT) { CHECK(false); }
HRESULT APIENTRY cb_create_sync(HANDLE, D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 *out) {
    out->hSyncObject = 77;
    out->Info.MonitoredFence.FenceValueCPUVirtualAddress = &g_present_cpu;
    return S_OK;
}
HRESULT APIENTRY cb_wait_gpu(HANDLE, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *) { return S_OK; }
HRESULT APIENTRY cb_present(HANDLE, DXGIDDICB_PRESENT *in) {
    ++g_present_cb_count;
    g_last_sync_valid = in->SyncIntervalOverrideValid;
    g_last_sync_interval = in->SyncIntervalOverride;
    return S_OK;
}
HRESULT APIENTRY cb_signal_gpu(HANDLE, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *in) {
    g_present_cpu = in->MonitoredFenceValueArray[0];
    return S_OK;
}
HRESULT APIENTRY cb_wait_cpu(HANDLE, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *in) {
    g_present_cpu = in->FenceValueArray[0];
    CHECK(SetEvent(in->hAsyncEvent));
    return S_OK;
}

struct TestDevice {
    DeviceOwner owner;
    DdiDeviceHandle storage{&owner};
    D3DDDI_DEVICECALLBACKS kt{};
    D3D10DDI_CORELAYER_DEVICECALLBACKS um{};
    DXGI_DDI_BASE_CALLBACKS dxgi_cb{};

    void init(DdiLevel level) {
        kt.pfnCreateContextVirtualCb = cb_create_context;
        kt.pfnDestroyContextCb = cb_destroy_context;
        kt.pfnDestroySynchronizationObjectCb = cb_destroy_sync;
        kt.pfnCreateSynchronizationObject2Cb = cb_create_sync;
        kt.pfnWaitForSynchronizationObjectFromGpuCb = cb_wait_gpu;
        kt.pfnSignalSynchronizationObjectFromGpu2Cb = cb_signal_gpu;
        kt.pfnWaitForSynchronizationObjectFromCpuCb = cb_wait_cpu;
        um.pfnSetErrorCb = cb_set_error;
        dxgi_cb.pfnPresentCb = cb_present;

        const DdiInterface &iface = ddi_interface(level);
        D3D10DDIARG_CREATEDEVICE args{};
        args.hRTDevice.handle = &g_identity;
        args.Interface = iface.interface_version;
        args.Version = iface.build << 16;
        args.pKTCallbacks = &kt;
        args.pUMCallbacks = &um;
        args.DXGIBaseDDI.pDXGIBaseCallbacks = &dxgi_cb;

        BC250_DXVK_ENGINE_FUNCS funcs{sizeof(funcs), kRequiredEngineAbi, cb_requirements, cb_free_requirements, cb_adapter, cb_create_engine};
        BC250_DXVK_SHELL_SERVICES services{};
        services.Size = sizeof(services);

        {
            RuntimeDomain::Scope scope(owner.runtime().domain);
            CHECK(owner.initialize(args, kDeviceLuid, vk_gipa, funcs, D3D_FEATURE_LEVEL_11_0, services) == S_OK);
        }
        owner.vblank_pacer().set_kmt(&kFakeKmt);
    }

    HRESULT close_device() {
        RuntimeDomain::Scope scope(owner.runtime().domain);
        return owner.close();
    }

    DXGI_DDI_HDEVICE dxgi_handle() { return reinterpret_cast<DXGI_DDI_HDEVICE>(&storage); }
};

struct TestSurface {
    ID3D11Texture2D *tex = nullptr;
    RuntimeSurface runtime{};
    DdiResource res{};

    void init(D3DKMT_HANDLE alloc, D3DDDI_VIDEO_PRESENT_SOURCE_ID source) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = 64;
        desc.Height = 64;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc = {1, 0};
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        CHECK(SUCCEEDED(g_com_device->CreateTexture2D(&desc, nullptr, &tex)));
        runtime.phase = SurfacePhase::ready;
        runtime.desc.Width = 64;
        runtime.desc.Height = 64;
        runtime.desc.MipLevels = 1;
        runtime.desc.ArraySize = 1;
        runtime.desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        runtime.desc.SampleDesc = {1, 0};
        runtime.primary = (source != BC250_VIDPN_SOURCE_UNINITIALIZED);
        runtime.vidpn_source = source;
        runtime.allocation.allocation = alloc;
        res.object = tex;
        res.runtime_surface = &runtime;
        res.present_allocation = alloc;
        res.present_subresource = 0;
    }

    void destroy() {
        if (tex) { tex->Release(); tex = nullptr; }
    }

    DXGI_DDI_HRESOURCE handle() { return reinterpret_cast<DXGI_DDI_HRESOURCE>(&res); }
};

void setup_two_outputs() {
    g_kmt.reset_outputs();
    g_kmt.add_output(L"\\\\.\\DISPLAY1",
                     DISPLAY_DEVICE_ATTACHED_TO_DESKTOP | DISPLAY_DEVICE_PRIMARY_DEVICE,
                     kDeviceLuid, 0u, 0x100u);
    g_kmt.add_output(L"\\\\.\\DISPLAY2",
                     DISPLAY_DEVICE_ATTACHED_TO_DESKTOP,
                     kDeviceLuid, 1u, 0x200u);
    g_kmt.add_output(L"\\\\.\\DISPLAY3",
                     DISPLAY_DEVICE_ATTACHED_TO_DESKTOP,
                     kForeignLuid, 0u, 0x300u);
}

HRESULT call_present(const DXGI1_4_DDI_BASE_FUNCTIONS &dxgi, DXGI_DDI_HDEVICE hDev,
                     TestSurface &src, TestSurface *dst, DXGI_DDI_FLIP_INTERVAL_TYPE interval) {
    DXGI_DDI_ARG_PRESENT args{};
    args.hDevice = hDev;
    args.hSurfaceToPresent = src.handle();
    args.SrcSubResourceIndex = 0;
    args.hDstResource = dst ? dst->handle() : 0;
    args.DstSubResourceIndex = 0;
    args.pDXGIContext = &g_opaque;
    args.Flags.Blt = dst ? 1u : 0u;
    args.Flags.Flip = dst ? 0u : 1u;
    args.FlipInterval = interval;
    return dxgi.pfnPresent(&args);
}

HRESULT call_present1(const DXGI1_4_DDI_BASE_FUNCTIONS &dxgi, DXGI_DDI_HDEVICE hDev,
                      TestSurface &src, TestSurface *dst, DXGI_DDI_FLIP_INTERVAL_TYPE interval) {
    DXGI_DDI_ARG_PRESENTSURFACE surf{};
    surf.hSurface = src.handle();
    surf.SubResourceIndex = 0;
    DXGI_DDI_ARG_PRESENT1 args{};
    args.hDevice = hDev;
    args.phSurfacesToPresent = &surf;
    args.SurfacesToPresent = 1;
    args.hDstResource = dst ? dst->handle() : 0;
    args.DstSubResourceIndex = 0;
    args.pDXGIContext = &g_opaque;
    args.Flags.Blt = dst ? 1u : 0u;
    args.Flags.Flip = dst ? 0u : 1u;
    args.FlipInterval = interval;
    return dxgi.pfnPresent1(&args);
}

}  // namespace

int main() {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);

    // Ensure AMDGPU_WDDM_VSYNC=1 is set BEFORE the first as::process_settings() call (no settings_override_ in DeviceOwner).
    char envBuf[16]{};
    const DWORD envLen = GetEnvironmentVariableA("AMDGPU_WDDM_VSYNC", envBuf, sizeof(envBuf));
    if (!envLen || std::strcmp(envBuf, "1") != 0) {
        CHECK(SetEnvironmentVariableA("AMDGPU_WDDM_VSYNC", "1"));
    }

    const HMODULE d3d11 = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    CHECK(d3d11 != nullptr);
    const auto createD3d11 = reinterpret_cast<decltype(&D3D11CreateDevice)>(GetProcAddress(d3d11, "D3D11CreateDevice"));
    CHECK(createD3d11 != nullptr);
    CHECK(SUCCEEDED(createD3d11(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                D3D11_SDK_VERSION, &g_com_device, nullptr, &g_com_context)));

    const auto dxgi14 = make_dxgi1_4_device_table();
    const auto dxgi161 = make_dxgi1_6_1_device_table();

    TestSurface res0, res1, res2, res7, resUninit, res16;
    res0.init(10, 0u);
    res1.init(11, 1u);
    res2.init(12, 2u);
    res7.init(17, 7u);
    resUninit.init(19, BC250_VIDPN_SOURCE_UNINITIALIZED);
    res16.init(26, 16u);

    // ---- Test 1: Two-screen pacing without latching screen 0 (both pfnPresent and pfnPresent1). ----
    {
        setup_two_outputs();
        TestDevice dev;
        dev.init(DdiLevel::wddm2_0);
        CHECK(!dev.owner.full_present_callback());

        CHECK(call_present(dxgi14, dev.dxgi_handle(), res0, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(g_last_sync_valid == FALSE);
        CHECK(g_kmt.waits.size() == 1 && g_kmt.waits[0].adapter == 0x100u && g_kmt.waits[0].source == 0u);

        CHECK(call_present(dxgi14, dev.dxgi_handle(), res1, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(call_present1(dxgi14, dev.dxgi_handle(), res1, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(g_kmt.waits.size() == 3 &&
              g_kmt.waits[1].adapter == 0x200u && g_kmt.waits[1].source == 1u &&
              g_kmt.waits[2].adapter == 0x200u && g_kmt.waits[2].source == 1u);

        // Alternate res0 -> res1 -> res0 -> exact log [0, 1, 0].
        g_kmt.waits.clear();
        CHECK(call_present(dxgi14, dev.dxgi_handle(), res0, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(call_present1(dxgi14, dev.dxgi_handle(), res1, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(call_present(dxgi14, dev.dxgi_handle(), res0, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(g_kmt.waits.size() == 3 &&
              g_kmt.waits[0].source == 0u && g_kmt.waits[0].adapter == 0x100u &&
              g_kmt.waits[1].source == 1u && g_kmt.waits[1].adapter == 0x200u &&
              g_kmt.waits[2].source == 0u && g_kmt.waits[2].adapter == 0x100u);

        CHECK(dev.close_device() == S_OK);
        CHECK(g_kmt.open_count > 0 && g_kmt.close_count == g_kmt.open_count && g_kmt.live_handles.empty());
    }

    // ---- Test 2: Screen 1 first, then screen 0 -> exact log [1, 0] (screen 1 is not latched). ----
    {
        setup_two_outputs();
        TestDevice dev;
        dev.init(DdiLevel::wddm2_0);
        CHECK(!dev.owner.full_present_callback());

        CHECK(call_present(dxgi14, dev.dxgi_handle(), res1, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(call_present(dxgi14, dev.dxgi_handle(), res0, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(g_kmt.waits.size() == 2 &&
              g_kmt.waits[0].adapter == 0x200u && g_kmt.waits[0].source == 1u &&
              g_kmt.waits[1].adapter == 0x100u && g_kmt.waits[1].source == 0u);

        CHECK(dev.close_device() == S_OK);
        CHECK(g_kmt.close_count == g_kmt.open_count && g_kmt.live_handles.empty());
    }

    // ---- Test 3: Unknown source fallback + destination propagation (Blt-to-primary). ----
    {
        setup_two_outputs();
        TestDevice dev;
        dev.init(DdiLevel::wddm2_0);

        // Non-primary (UNINIT, none) falls back to primary source 0; subsequent res1 still paces on 1.
        CHECK(call_present(dxgi14, dev.dxgi_handle(), resUninit, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(call_present(dxgi14, dev.dxgi_handle(), res1, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        // Blt-to-primary (UNINIT, dst=1) paces on destination source 1 (both pfnPresent and pfnPresent1).
        CHECK(call_present(dxgi14, dev.dxgi_handle(), resUninit, &res1, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(call_present1(dxgi14, dev.dxgi_handle(), resUninit, &res1, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(g_kmt.waits.size() == 4 &&
              g_kmt.waits[0].source == 0u && g_kmt.waits[0].adapter == 0x100u &&
              g_kmt.waits[1].source == 1u && g_kmt.waits[1].adapter == 0x200u &&
              g_kmt.waits[2].source == 1u && g_kmt.waits[2].adapter == 0x200u &&
              g_kmt.waits[3].source == 1u && g_kmt.waits[3].adapter == 0x200u);

        CHECK(dev.close_device() == S_OK);
        CHECK(g_kmt.close_count == g_kmt.open_count && g_kmt.live_handles.empty());
    }

    // ---- Test 4: Hotplug refresh, stale source fail-safe, late-primary overflow & handle hygiene. ----
    {
        setup_two_outputs();
        TestDevice dev;
        dev.init(DdiLevel::wddm2_0);

        CHECK(call_present(dxgi14, dev.dxgi_handle(), res0, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(g_kmt.waits.size() == 1 && g_kmt.waits[0].source == 0u);

        // Hotplug \\.\DISPLAY4 (source 2, hAdapter 0x400) mid-session -> presenting res2 refreshes and paces on 2.
        g_kmt.add_output(L"\\\\.\\DISPLAY4", DISPLAY_DEVICE_ATTACHED_TO_DESKTOP, kDeviceLuid, 2u, 0x400u);
        CHECK(call_present(dxgi14, dev.dxgi_handle(), res2, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(g_kmt.waits.size() == 2 && g_kmt.waits[1].adapter == 0x400u && g_kmt.waits[1].source == 2u);

        // Unplugged / missing explicit source 7 -> S_OK unpaced with ZERO fallback to screen 0,
        // and must NOT mark the healthy cache dirty (next wait on cached source 0 must NOT re-enumerate).
        CHECK(call_present(dxgi14, dev.dxgi_handle(), res7, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(g_kmt.waits.size() == 2);
        {
            const unsigned opens_after_miss = g_kmt.open_count;
            CHECK(call_present(dxgi14, dev.dxgi_handle(), res0, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
            CHECK(g_kmt.waits.size() == 3 && g_kmt.waits[2].adapter == 0x100u && g_kmt.waits[2].source == 0u);
            CHECK(g_kmt.open_count == opens_after_miss);
        }

        // Later hotplug of source 7 still triggers a refresh on explicit miss and paces on source 7.
        g_kmt.add_output(L"\\\\.\\DISPLAY5", DISPLAY_DEVICE_ATTACHED_TO_DESKTOP, kDeviceLuid, 7u, 0x500u);
        CHECK(call_present(dxgi14, dev.dxgi_handle(), res7, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(g_kmt.waits.size() == 4 && g_kmt.waits[3].adapter == 0x500u && g_kmt.waits[3].source == 7u);

        // Inject STATUS_INVALID_PARAMETER from wait_vblank -> S_OK unpaced with ZERO fallback to screen 0,
        // and marks dirty so a subsequent wait re-enumerates cleanly.
        g_kmt.next_wait_status = static_cast<NTSTATUS>(0xC000000DL);
        g_kmt.fail_source = 1u;
        CHECK(call_present(dxgi14, dev.dxgi_handle(), res1, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(g_kmt.waits.size() == 4);
        CHECK(call_present(dxgi14, dev.dxgi_handle(), res1, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(g_kmt.waits.size() == 5 && g_kmt.waits[4].adapter == 0x200u && g_kmt.waits[4].source == 1u);

        // Overflow (> 16 outputs) with DISPLAY_DEVICE_PRIMARY_DEVICE appearing AFTER slot 15 (at slot 17):
        // primary (source 17) is retained, uncached explicit source 16 probes cleanly and closes immediately,
        // and zero handles leak on DeviceOwner::close().
        g_kmt.reset_outputs();
        for (unsigned idx = 0; idx < 17u; ++idx) {
            wchar_t name[32];
            std::swprintf(name, 32, L"\\\\.\\DISPLAY%u", idx + 1u);
            g_kmt.add_output(name, DISPLAY_DEVICE_ATTACHED_TO_DESKTOP, kDeviceLuid, idx, 0x1100u + idx);
        }
        g_kmt.add_output(L"\\\\.\\DISPLAY18",
                         DISPLAY_DEVICE_ATTACHED_TO_DESKTOP | DISPLAY_DEVICE_PRIMARY_DEVICE,
                         kDeviceLuid, 17u, 0x1111u);
        // Trigger re-enumeration by requesting uncached source 16 (forces re-enum since table only had 0,1,2):
        CHECK(call_present(dxgi14, dev.dxgi_handle(), res16, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(g_kmt.waits.size() == 1 && g_kmt.waits[0].adapter == 0x1110u && g_kmt.waits[0].source == 16u);
        // Verify ephemeral handle 0x1110 was closed immediately after the wait!
        for (D3DKMT_HANDLE h : g_kmt.live_handles) CHECK(h != 0x1110u);
        // Unknown source (UNINIT, none) must pace on the retained late primary (source 17, 0x1111)!
        CHECK(call_present(dxgi14, dev.dxgi_handle(), resUninit, nullptr, DXGI_DDI_FLIP_INTERVAL_IMMEDIATE) == S_OK);
        CHECK(g_kmt.waits.size() == 2 && g_kmt.waits[1].adapter == 0x1111u && g_kmt.waits[1].source == 17u);

        CHECK(dev.close_device() == S_OK);
        CHECK(g_kmt.close_count == g_kmt.open_count && g_kmt.live_handles.empty());
    }

    // ---- Test 5: Control assertions (no double-pace). ----
    {
        setup_two_outputs();
        // 5a. Pre-WDDM-2.2 with FlipInterval = ONE (1) -> 0 waits.
        TestDevice devPre;
        devPre.init(DdiLevel::wddm2_0);
        CHECK(!devPre.owner.full_present_callback());
        CHECK(call_present(dxgi14, devPre.dxgi_handle(), res0, nullptr, DXGI_DDI_FLIP_INTERVAL_ONE) == S_OK);
        CHECK(call_present1(dxgi14, devPre.dxgi_handle(), res1, nullptr, DXGI_DDI_FLIP_INTERVAL_ONE) == S_OK);
        CHECK(g_kmt.waits.empty());
        CHECK(devPre.close_device() == S_OK);
        CHECK(g_kmt.close_count == g_kmt.open_count && g_kmt.live_handles.empty());

        // 5b. WDDM 2.2 DeviceOwner (full_present_callback() == true) -> SyncIntervalOverrideValid == TRUE,
        //     SyncIntervalOverride == 1, 0 vertical-blank waits.
        TestDevice dev22;
        dev22.init(DdiLevel::wddm2_2);
        CHECK(dev22.owner.full_present_callback());
        g_last_sync_valid = FALSE;
        g_last_sync_interval = 0;
        DXGI_DDI_ARG_PRESENT args{};
        args.hDevice = dev22.dxgi_handle();
        args.hSurfaceToPresent = res1.handle();
        args.pDXGIContext = &g_opaque;
        args.Flags.Flip = 1u;
        args.FlipInterval = DXGI_DDI_FLIP_INTERVAL_IMMEDIATE;
        CHECK(dxgi161.pfnPresent(&args) == S_OK);
        CHECK(g_present_cb_count > 0 && g_last_sync_valid == TRUE && g_last_sync_interval == 1u && g_kmt.waits.empty());
        CHECK(dev22.close_device() == S_OK);
        CHECK(g_kmt.close_count == g_kmt.open_count && g_kmt.live_handles.empty());
    }

    // ---- Test 6: Concurrency / lock-order proof (H3): close() waits until in-flight wait_vblank exits,
    //              and parallel waits on two screens run concurrently under Shared SRWLOCK. ----
    {
        setup_two_outputs();
        TestDevice dev;
        dev.init(DdiLevel::wddm2_0);
        // Prime cache so outputs_[0] (0x100) and outputs_[1] (0x200) are open.
        CHECK(dev.owner.vblank_pacer().wait(1u, 0u));

        HANDLE entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE closeDone = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        CHECK(entered && release && closeDone);
        g_kmt.block_wait_entered = entered;
        g_kmt.block_wait_release = release;
        g_kmt.block_source = 0u;

        struct WaitArg { VBlankPacer *pacer; bool ok; } waitArg{&dev.owner.vblank_pacer(), false};
        HANDLE waitThread = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
            auto *a = static_cast<WaitArg *>(p);
            a->ok = a->pacer->wait(1u, 0u);
            return 0;
        }, &waitArg, 0, nullptr);
        CHECK(waitThread != nullptr);
        CHECK(WaitForSingleObject(entered, 5000) == WAIT_OBJECT_0);

        // Parallel wait on screen 1 completes immediately while screen 0 is blocked in wait_vblank!
        CHECK(dev.owner.vblank_pacer().wait(1u, 1u));

        // Concurrent close() must wait for the in-flight screen 0 wait_vblank before closing 0x100.
        struct CloseArg { VBlankPacer *pacer; HANDLE done; } closeArg{&dev.owner.vblank_pacer(), closeDone};
        HANDLE closeThread = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
            auto *a = static_cast<CloseArg *>(p);
            a->pacer->close();
            SetEvent(a->done);
            return 0;
        }, &closeArg, 0, nullptr);
        CHECK(closeThread != nullptr);
        CHECK(WaitForSingleObject(closeDone, 50) == WAIT_TIMEOUT);
        AcquireSRWLockExclusive(&g_kmt.mu);
        CHECK(g_kmt.handle_is_live_locked(0x100u));
        ReleaseSRWLockExclusive(&g_kmt.mu);

        // Release screen 0 wait -> both waitThread and closeThread finish cleanly with zero use-after-close.
        CHECK(SetEvent(release));
        CHECK(WaitForSingleObject(waitThread, 5000) == WAIT_OBJECT_0);
        CHECK(WaitForSingleObject(closeThread, 5000) == WAIT_OBJECT_0);
        CHECK(waitArg.ok);
        CloseHandle(waitThread);
        CloseHandle(closeThread);
        CloseHandle(entered);
        CloseHandle(release);
        CloseHandle(closeDone);

        CHECK(dev.close_device() == S_OK);
        CHECK(g_kmt.close_count == g_kmt.open_count && g_kmt.live_handles.empty());
    }

    res0.destroy(); res1.destroy(); res2.destroy(); res7.destroy(); resUninit.destroy(); res16.destroy();
    g_com_context->Release();
    g_com_device->Release();
    FreeLibrary(d3d11);

    std::printf("ddi-vblank-pacer-test: all 6 scenarios passed (opens=%u closes=%u)\n",
                g_kmt.open_count, g_kmt.close_count);
    return 0;
}
