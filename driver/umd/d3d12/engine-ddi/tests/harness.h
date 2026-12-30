/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// engine-ddi-harness: plays the D3D12 runtime and the native12 shell against the real engine DLL on the
// development PC. It proves the positive paths the shell integration needs: table composition, heap and resource
// creation, command lists, execution through an engine queue, fence completion, Map and readback, a compute dispatch
// and a draw from shaders created through the DDI's native shader slots. Built only with
// AMDGPU_WDDM_ENGINE_DDI_HARNESS.
#pragma once
#include "internal.h"                   // engine-ddi.h and the harness-only entry points
#include "../../../../contract/bc250_shared_resource.h"
#include <cstdint>
#include <string>
#include <vector>

namespace harness {

void check(bool ok, const char* what);
void checkf(bool ok, const char* format, ...);
int failure_count();

// Optional raw GPU readback evidence for deterministic cross-adapter comparisons.
// The caller creates a fresh AMDGPU_WDDM_HARNESS_ARTIFACT_DIR. Existing files are never overwritten.
void save_readback_artifact(const char* name, const void* data, UINT width, UINT height,
                            UINT row_pitch, DXGI_FORMAT format);

// Test-only Vulkan witness. Begin/end bracket a quiescent device's draws;
// counters include only vkCreateGraphicsPipelines calls on that VkDevice.
struct GraphicsPipelineProbe { uint64_t calls = 0, successful_pipelines = 0; };
void begin_graphics_pipeline_probe(VkDevice device);
GraphicsPipelineProbe end_graphics_pipeline_probe();

// The log_refusal lines of the whole run so far that start with prefix, in order (engine_ddi::harness_set_log_observer,
// installed before the first device). The once-only diagnostic lines are counted per process, as they are written.
std::vector<std::string> refusal_lines(const char* prefix);

// Runtime-owned private storage: filled with 0xCD like fresh runtime memory, with a canary behind the size the
// driver asked for. Blocks live until the harness ends.
class Storage {
public:
    Storage() = default;
    Storage(const Storage&) = delete;
    Storage& operator=(const Storage&) = delete;
    ~Storage();
    void* alloc(SIZE_T size);           // null for a size of 0 or above 1 MiB
    bool canaries_intact() const;

private:
    struct Block { uint8_t* p; SIZE_T size; };
    std::vector<Block> blocks_;
};

// Hook recorder: the fake shell behind ShellHooks.
struct Shell {
    uint32_t device_errors = 0;
    uint32_t list_errors = 0;
    HRESULT last_device_error = S_OK;
    HRESULT last_list_error = S_OK;
    void* last_list = nullptr;          // runtime handle of the list the latest list error named
    struct Bind { void* list; uint32_t table; };
    std::vector<Bind> binds;
    int table_of(D3D12DDI_HRTCOMMANDLIST list) const;   // -1 if never bound
    void* memory = nullptr;             // RuntimeBacked: the stub shell's memory state (test-runtime-backed.cpp)
};

// What D3D12DDI_HDEVICE points at: the shell's device, from which the resolver finds the context.
struct ShellDevice {
    uint32_t magic;
    engine_ddi::DeviceContext* context;
};
inline constexpr uint32_t kShellDeviceMagic = 0x44534844u;

struct Env {
    ID3D12Device* engine = nullptr;     // the harness's own reference
    PFN_vkGetInstanceProcAddr gipa = nullptr;   // the Vulkan entry the engine device was created with
    BC250_VKD3D_ENGINE_FUNCS funcs{};
    D3D12DDI_DEVICE_FUNCS_CORE_0088 core{};
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0092 lists[2]{};     // [0] graphics table, [1] compute table
    Storage storage;
};

struct Device {
    Shell shell;
    ShellDevice sd{kShellDeviceMagic, nullptr};
    engine_ddi::DeviceContext* context = nullptr;
    D3D12DDI_HDEVICE h() { return D3D12DDI_HDEVICE{&sd}; }
};
// A device context over env.engine (or over engine, when given) with the recorder hooks: EnginePrivateTest mode,
// or RuntimeBacked with the given memory hooks (their shell argument is &device.shell).
// adopt_memory comes last, after engine, so that the calls written before r5 keep their argument order.
HRESULT open_device(Env& env, Device& device,
                    decltype(engine_ddi::ShellHooks::allocate_memory) allocate_memory = nullptr,
                    decltype(engine_ddi::ShellHooks::free_memory) free_memory = nullptr, ID3D12Device* engine = nullptr,
                    decltype(engine_ddi::ShellHooks::adopt_memory) adopt_memory = nullptr);

// Engine ABI 1.2 r4 V12: a second engine device from the same PRIVATE create info, with a device context over it
// while first is live; the two report different VkInstances through GetVulkanHandles.
void test_private_instances(Env& env, const BC250_VKD3D_DEVICE_CREATE_INFO& create, Device& first);

// ---- Runtime-side helpers ----------------------------------------------------------------------------------------
enum class HeapKind { Upload, Default, Readback };

// A committed buffer: heap and resource created by one CreateHeapAndResource call, as the runtime does for
// CreateCommittedResource (INFERENCE on the runtime's exact shape).
struct Buffer {
    void* heap = nullptr;               // private storage of the heap record
    void* resource = nullptr;           // private storage of the resource record
    int rt = 0;                         // what the runtime handle points at
    D3D12DDI_HHEAP hheap() const { return D3D12DDI_HHEAP{heap}; }
    D3D12DDI_HRESOURCE hres() const { return D3D12DDI_HRESOURCE{resource}; }
};
HRESULT create_buffer(Env& env, Device& device, HeapKind kind, UINT64 size, bool uav, Buffer& out);
// The same with the heap's ByteSize given by the caller instead of taken from the allocation info.
HRESULT create_buffer_in_heap_of(Env& env, Device& device, HeapKind kind, UINT64 size, UINT64 heap_bytes, Buffer& out);
// A heap alone, for buffers, of heap_bytes.
HRESULT create_heap_alone(Env& env, Device& device, HeapKind kind, UINT64 heap_bytes, Buffer& out);
// A buffer placed in base's heap at offset bytes from base (resource description only, ReuseBufferGPUVA naming
// base: engine-ddi.h, placed shape). out.heap stays null; the placed record is destroyed with its hres alone.
HRESULT create_placed_buffer(Env& env, Device& device, const Buffer& base, UINT64 offset, UINT64 size, Buffer& out);
void destroy_buffer(Env& env, Device& device, Buffer& buffer);

// One pool, one recorder and one list of the given queue flags, the list reset and open for recording. A DIRECT
// list gets the runtime's default state; a bundle gets none, most of that state is not legal in a bundle.
struct Recording {
    void* pool = nullptr;
    void* recorder = nullptr;
    void* list = nullptr;
    int rt = 0;
    uint32_t table = 0;
    D3D12DDI_HCOMMANDLIST hlist() const { return D3D12DDI_HCOMMANDLIST{list}; }
    D3D12DDI_HRTCOMMANDLIST rtlist() { return D3D12DDI_HRTCOMMANDLIST{&rt}; }
};
HRESULT open_recording(Env& env, Device& device, D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags, Recording& out,
                       D3D12DDI_COMMAND_LIST_TYPE type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT);
void destroy_recording(Env& env, Device& device, Recording& recording);

// Signals an engine fence of the harness on the engine queue after everything submitted so far and waits for it
// with a NULL event (the INLINE mode's bounded wait, engine V8).
bool wait_queue_idle(Env& env, engine_ddi::EngineQueue* queue, const char* what);
// Whether a fence's completed value shows target reached. UINT64_MAX is what a removed device's fence answers
// (internal.h, kFenceRemoved): it never proves completion.
bool fence_reached(UINT64 completed, UINT64 target);

D3D12DDIARG_RESOURCE_BARRIER_0022 transition(const Buffer& buffer, D3D12DDI_RESOURCE_STATES before,
                                             D3D12DDI_RESOURCE_STATES after);

// ---- Shaders in the DDI form (test-shaders.cpp) ----------------------------------------------------------------------
// A compiled container reduced to what a create-shader slot receives: the program part (SHEX, SHDR or DXIL) as
// pShaderCode, and signature entries without names. The reduction is the harness's model of the runtime, the one
// shader-container's offline control uses (shader-container/README.md, "The offline control"), not a measurement:
// system value from the element's system value (SV_Target and the like become undefined), register, mask, stream,
// component type and minimum precision copied.
struct DdiShader {
    std::vector<UINT> code;
    std::vector<D3D12DDIARG_SIGNATURE_ENTRY_0012> input, output;
    struct Named {
        std::string name;
        UINT index;
        UINT reg;
    };
    std::vector<Named> input_names;     // the container's input elements, for the harness's own input layouts
    UINT input_register(const char* name, UINT index) const;    // ~0u when the input signature has no such element
};
bool ddi_form(const BYTE* container, size_t bytes, DdiShader& out);
// Creates a shader through a create-shader slot with Standard signatures. Returns its private storage; the create
// reports a failure through report_device_error, which the caller checks.
void* create_shader(Env& env, Device& device, PFND3D12DDI_CREATE_SHADER_0026 slot, const DdiShader& shader,
                    D3D12DDI_HROOTSIGNATURE root);

// ---- The stub shell's RuntimeBacked memory (test-runtime-backed.cpp) --------------------------------------------------
// allocate_memory and free_memory as INTEGRATION.md asks of the shell, on the engine's own VkDevice
// (GetVulkanHandles): one whole VkDeviceMemory per heap with VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT, the type
// vkd3d-proton would pick for the heap's CPU page property, stand-in allocation handles. Device::shell.memory points
// at the StubMemory; open_device(env, device, stub_allocate, stub_free) makes a RuntimeBacked device over it.
struct StubMemory {
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties properties{};
    PFN_vkAllocateMemory allocate = nullptr;
    PFN_vkFreeMemory free = nullptr;
    PFN_vkCreateBuffer create_buffer = nullptr;
    PFN_vkDestroyBuffer destroy_buffer = nullptr;
    PFN_vkGetBufferMemoryRequirements requirements = nullptr;
    PFN_vkBindBufferMemory bind = nullptr;
    PFN_vkGetBufferDeviceAddress address = nullptr;
    uint32_t allocations = 0;
    uint32_t dedicated = 0;
    uint64_t last_byte_size = 0;                // byte_size of the latest request
    uint32_t last_flags = 0;                    // and its other fields
    uint32_t last_type_bits = 0;
    uint64_t last_alignment = 0;
    uint32_t last_row_pitch = 0;
    uint64_t last_layout_size = 0;
    uint32_t last_engine_layout_bytes = 0;
    BC250_SHARED_RESOURCE last_engine_layout_record{};
    uint32_t frees = 0;
    D3DKMT_HANDLE next_allocation = 0x40000000u;
    // BD-075. refuse_shareable plays the D3D12 runtime's refusal of a shared resource's ordinary allocation shape:
    // the real shell answers kShareRequired when its allocate callback returns E_INVALIDARG for a request that
    // carried kMemoryShareable, and this stub answers it directly. share_required counts those answers.
    bool refuse_shareable = false;
    uint32_t share_required = 0;
    D3DKMT_HANDLE last_allocation = 0;          // the handle the latest allocate or adopt handed back
    // stub_adopt: the borrowed memory of an opened shared surface. The stub has no kernel allocation to share, so it
    // allocates a stand-in of the asked size and type and reports the handle it was given, which is what the open
    // path checks. Sharing of actual content is the lab's cell, not the harness's.
    uint32_t adoptions = 0;
    uint32_t adopt_refusals = 0;                // adopt requests the stub refused (refuse_adopt)
    bool refuse_adopt = false;
    D3DKMT_HANDLE last_adopt_handle = 0;        // the allocation the latest adopt request named
    uint32_t last_adopt_flags = 0;
    uint64_t last_adopt_byte_size = 0;
    uint64_t last_adopt_alignment = 0;
    uint32_t last_adopt_type_bits = 0;
};
bool load_stub(Env& env, StubMemory& m);
HRESULT APIENTRY stub_allocate(void* shell, const engine_ddi::MemoryRequest* request, engine_ddi::ImportedMemory* out);
HRESULT APIENTRY stub_free(void* shell, const engine_ddi::ImportedMemory* memory);
HRESULT APIENTRY stub_adopt(void* shell, const engine_ddi::AdoptRequest* request, engine_ddi::ImportedMemory* out);

// ---- Round trips ---------------------------------------------------------------------------------------------------
void test_copy(Env& env, Device& device);
void test_copy_slices(Env& env, Device& device);
void test_copy_bc_volume(Env& env, Device& device);
// The packed video formats engine-ddi stores as typeless formats: sized, created, viewed, copied and read back.
void test_stored_formats(Env& env, Device& device);
void test_compute(Env& env, Device& device);
void test_graphics(Env& env, Device& device);
// Ranged descriptor copies, vertex and index buffer rebinds between draws, and the per-draw cost (test-draw-path.cpp).
void test_draw_path(Env& env, Device& device);
void test_retirement(Env& env);
void test_retire_handoff(Env& env);
void test_device_queries(Env& env, Device& device);
// The diagnostic lines of log_refusal, on a device of its own: the once-only lines (it runs before any other test
// makes their cases) and the line of each refused root signature.
void test_log_lines(Env& env);
void test_runtime_backed(Env& env);
void test_tiled(Env& env);
void test_small_placement(Env& env);
void test_linear_primary(Env& env);
// BD-075: the shared surface. The create's retry after the runtime's refusal, and the open of the record it wrote.
void test_shared_create(Env& env);
void test_shared_open(Env& env);
// The windowed Blt fixture opens the runtime's redirection surface through the shared-open harness.
HRESULT open_window_destination(Env& env, Device& device, D3DKMT_HANDLE handle, Buffer& out);
void test_raytracing(Env& env);
void test_raytracing_pipeline(Env& env);
void test_raytracing_deferred_collection(Env& env);
void test_mandatory_states(Env& env);
void test_mandatory_formats(Env& env);
void test_no_output_samples(Env& env);
void test_descriptor_limits(Env& env);
void test_generic_programs(Env& env, Device& device);
// GetCaps 1002 and the shell's memory architecture policy, on query_adapter_caps with the harness's create info.
void test_memory_policy(const Env& env, const BC250_VKD3D_DEVICE_CREATE_INFO& create);
// The engine's disk shader cache in INLINE: concurrent pipeline creation, no engine thread, whole archives.
void test_disk_cache(Env& env, const BC250_VKD3D_DEVICE_CREATE_INFO& create, HMODULE engine_dll);

} // namespace harness
