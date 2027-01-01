<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# System D3D10/11 UMD on DXVK

ADR 0017 selects DXVK as the engine behind the system runtime DDI. This directory builds `amdgpu_wddm_d3d11.dll` (`tools/build/build-umd-dxvk.ps1`). This DLL is the system D3D10/11 UMD shell. It loads the DXVK engine `amdgpu_wddm_dxvk.dll` and the hosted ICD `amdgpu_wddm_radv.dll` that are next to it (see "Loadable UMD boundary"). In bounded lab trials, the system D3D11 runtime loads the shell through a per-process router in the registered UMD path. The shell then renders at FL11_1 on the GPU. Under its earlier name `bc250d3d11.dll`, it rendered an offscreen control (M736), a window with Present (M747) and resizes (M752). Under the new names, it rendered the error controls (M756), and the renamed engine and ICD pair passed admission separately (M755). Facts are in `docs/facts.md`. The shell is not deployed as the registered lab UMD. Full M14 acceptance, composition, performance and FL12_1 remain open. The working G0 Mesa/Zink driver remains the desktop control.

The sections below are the integration record in the order it was built. Earlier sections describe components before they were wired into the loadable shell. Their "not yet wired" notes are kept as that record.

`runtime-domain.h` implements device-scoped, thread-local authority for runtime callbacks. The DDI wrapper creates a `RuntimeDomain::Scope`. The hosted dispatch callback checks the same domain in this UMD module. A DXVK worker has no scope and must marshal work back to a runtime entry instead of calling the callbacks directly. This component does not implement that marshalling queue, locking, lifetime ownership or the engine interface. A domain must outlive its scopes and engine activity. Its address cannot be moved or copied. Do not duplicate this guard independently in both DLLs.

The design carries the existing G0 entry-scope semantics, including nested device entries and migration between runtime threads. It avoids binding a device to its creation thread. Tests prove denial without a callback call for an unentered device, a sibling device and a worker thread. They also prove nesting, exception unwinding, exact forwarding of the callback return value and a subsequent runtime entry on another thread.

The scope also holds the floating-point control state of the calling application. On the outermost entry of a
thread it masks the six SSE exceptions in `MXCSR`, and its destructor gives the caller's value back on every exit
path. It keeps the rounding mode, `FTZ` and `DAZ`, and it changes nothing when the caller masks all six already.
A caller that unmasks them makes the driver raise a hardware exception in the caller's process: the 32-bit
conformance harness did so, and the `float` to `unsigned` sequence of a 32-bit build then stopped the test
process with `STATUS_FLOAT_MULTIPLE_FAULTS`. The x64 calling convention makes `MXCSR[6:15]` nonvolatile and names
a C++ destructor as the way to restore it while the stack unwinds. The 32-bit documentation states no such rule,
so the driver cannot expect a 32-bit caller to mask them.

On 32-bit x86 the scope masks the six x87 exceptions as well. A 32-bit caller that calls `_controlfp_s` unmasks
the x87 control word together with `MXCSR`, and a 32-bit build converts between a 64-bit integer and a
floating-point type through x87, where a truncating store of a value with a fraction raises the precision
exception. The entry reads the control word with the no-wait form `fnstcw`, because a caller can arrive with an
exception flag set and its mask clear, and the first waiting x87 instruction after that takes the exception. One
`fnstenv` then saves the whole environment and masks the six exceptions, and `fnclex` clears the caller's status
flags, so that neither the driver nor the library code it calls reads them as its own. The exit loads the saved
image with `fldenv`, which is the only way to give a status word back: the caller's control word, its status word
and its tag word come back unchanged, and the flags the driver raised stay inside. The precision and rounding
control fields are never changed. On x64 none of this is built, because `_controlfp_s` there changes only
`MXCSR`.

Build/run from the workspace:

```powershell
& .\bc250-win\tools\build\test-umd-domain.ps1
& .\bc250-win\tools\build\test-umd-domain.ps1 -Arch x86
```

Current source basis for integration: Mesa UMD revision `71f2e28c1b14f60ecbe11e543279bc76ea0c1237`, hosted contract version 5, and WDK 10.0.26100.0. The existing `State.h` defines `SUPPORT_D3D11 0`, and `CreateDevice` accepts D3D10/10.1 interfaces only. FL11 needs an actual D3D11 table, feature/capability negotiation and mapped DXVK operations. A change of the support macro alone is not sufficient. Shader DDI input is a token stream plus DDI signatures. Thus a COM boundary must account for DXBC container construction, or expose an engine shader entry that accepts these inputs.

Next integration requirements:

- Agree the versioned engine boundary.
- Wire device creation/destruction and the runtime domain.
- Preserve allocation/import/Present fence ownership.
- Implement resource/shader/state/draw and FL11-specific operations.
- Prove that a system-runtime client uses the driver without app-local D3D DLLs.

Image/sharing/lifecycle and the ADR performance comparison still require measurement. All lab trials remain bounded to 180 seconds.

## Input-layout translation

`input-layout.cpp` consumes actual WDK `D3D10DDIARG_CREATEELEMENTLAYOUT` entries, preserving their input register numbers, binding slots, resolved offsets and instance divisors (including zero). Binding storage is compacted without renumbering slots. Conflicting per-slot rates/divisors, duplicate registers, invalid bounds/formats and offsets that cannot fit DXVK's packed representation are rejected transactionally. The engine supplies vertex-format lookup/support information. There is no duplicate DXGI format table.

`engine-input-layout.cpp` passes the translated arrays to `CreateInputLayout` of the engine. WDK and DXVK headers live in separate translation units: including both exposed conflicting extern-C KMT declarations from DXVK's `util_gdi.h`. The internal data header uses Vulkan types only.

```powershell
& .\bc250-win\tools\build\test-umd-input-layout.ps1 -DxvkSource .\scratch\m14\dxvk
```

The build of the D3D11 shell runs this test with `/W4 /WX` against its own `-DxvkSource` (`tools/build/build-umd-dxvk.ps1`). The test calls the entry of the driver with a stand-in for the engine and compares each field that the engine receives. A separate unit compares the limits with the DXVK headers. It covers sparse slot31/register17, instance divisor zero, conflicting bindings, overflow/alignment/packing bounds and preservation of output after failure. No GPU operation is exercised by this test.

PROVENANCE: DXVK (github.com/doitsujin/dxvk), zlib. Its vertex limits (`MaxNumVertexAttributes`, `MaxNumVertexBindings`) are read from the external source checkout, not copied into this repository.

## Hosted runtime bridge

`runtime-bridge.cpp` extracts the G0 callback bridge from Mesa Device.cpp revision `71f2e28c1b14f60ecbe11e543279bc76ea0c1237`. It replaces the Gallium device dependency with runtime-owned handles, callback tables and `RuntimeDomain`. `host_descriptor` supplies the existing version-5 bootstrap descriptor (including adapter LUID) without creating a second runtime device. The ICD borrows its userdata until Vulkan destruction finishes. The caller must initialize the state, own cleanup and drain workers. The component is not yet connected to the new UMD's CreateDevice/DDI table.

The inherited operation set covers allocation, GPU VA, residency, context translation, synchronization and submission. It retains existing unsupported-operation errors. This is not a claim that every operation enumerated in the private header is implemented. Present callback orchestration is implemented by `present_runtime`. Primary import and wiring into the runtime-loaded device remain at the device layer. This copy does not contain the fault-injection switches and stderr diagnostics of the G0 bring-up copy. Status/loss and submission counters remain available to the owner of the bridge.

```powershell
& .\bc250-win\tools\build\test-umd-runtime-bridge.ps1
```

The callback control builds with `/W4 /WX` for project code. It checks allocation outputs, context-token translation/destruction, worker denial and pending residency translation. It also checks wait-before-submit handling with no duplicate wait for the same Present value, and sticky device loss. These are controlled host callbacks, not a new hardware measurement. The private host contract is copied unchanged from the cited G0 revision.

PROVENANCE: Mesa (gitlab.freedesktop.org/mesa/mesa), MIT. The callback bridge is derived from the project's Mesa fork, and the original license is retained.

## Present synchronization

The runtime bridge now exposes `queue_present_wait`, `signal_present` and `wait_present_idle`, adapted from the same G0 source. Set `RuntimeDevice::present_context` to the runtime-created presentation context. The caller flushes engine rendering, calls `queue_present_wait`, issues the actual runtime Present callback and then calls `signal_present` on successful submission. `present_runtime` now wraps these steps and invokes the actual DXGI runtime callback. The engine supplies the flush function. The engine's subsequent SubmitCommand waits for the latest Present fence value on each rendering context.

The wait aggregates the published progress of up to 16 rendering contexts. A single monitored fence is reused for Present completion. CPU waiting is isolated in `wait_present_idle`, with a 10-second bound, for teardown/readback only. The UMD still owns destruction of the fence and contexts after draining the engine. The UINT64_MAX loss sentinel is never emitted as a normal Present value. Signal failure does not advance the published value and blocks subsequent presentation work through the bridge's sticky failure flag.

The callback control covers two render queues, exact wait objects/values and fence reuse. It also covers no CPU-wait callback on the steady path, worker rejection, signal failure and sentinel exclusion. It does not establish a hardware Present result or complete M14.

`runtime-present-test.cpp` drives the actual WDK callback signatures through `present_runtime`. It checks the order flush/create-fence/wait/Present/signal, exact allocation/context forwarding and newly published progress after flush. It also checks that no later callbacks occur after a flush/wait/Present failure, and that a signal failure does not advance the value. It checks the propagation of a positive Present status and sticky device removal too. Missing Present callback is rejected before engine work. This is a controlled callback test. The engine factory and the DDI entry table must still call this path before a claim of hardware validation is possible.

## Engine ABI r1 integration

`engine-input-layout.cpp` now calls the engine ABI's `GetVertexFormat` and `CreateInputLayout` with the translated DDI data. It includes the single contract from the external DXVK checkout (`ddi/bc250_dxvk_engine.h`), without copying the ABI header. Static assertions check the size and every field offset of the engine signature-entry and stream-output mirrors against the actual WDK structures. This compilation shows that the r1 header can coexist with WDK headers. The earlier collision with the full DXVK headers stays avoided. Engine method invocation still needs validation against the built engine DLL, not merely the local layout control.

## Engine session lifetime

`EngineSession` creates a Vulkan device from an already-created hosted instance/physical device, using only that instance's `GetInstanceProcAddr`. It queries the engine adapter level and requirements and passes the exact extension/feature chain to vkCreateDevice. Then it obtains the requested queue and calls the ABI factory in inline mode. Requirements, service descriptors and device descriptions stay in the session until the engine is released. Instance extension-name storage, hosted bridge and engine DLL remain caller-owned and must outlive it.

Call `open` and `close` inside the runtime domain. This type has explicit teardown and must not be moved/copied. On nonzero final engine Release, `close` sets `must_retain_owner` and leaves Vulkan and requirement storage intact. The owner must retain the session, instance, runtime bridge and DLL too. It must not destroy the containing device memory. This is a leak containment path, not recovery. Integration into DDI creation/destruction is still outstanding.

```powershell
& .\\bc250-win\\tools\\build\\test-umd-engine-session.ps1 -DxvkSource .\\scratch\\m14\\dxvk
```

Controlled Vulkan and engine callbacks check requirements propagation, queue selection and feature-chain lifetime. They also check failures at requirement validation/Vulkan creation/engine creation, repeated close, and engine Release before Vulkan destruction. The nonzero-Release case checks retention. No Vulkan work on a physical GPU is performed by this unit control.

## Hosted instance bootstrap

`HostedInstance` chains a copied host-v5 descriptor into vkCreateInstance using the explicitly supplied ICD entry point. It selects the physical device by valid, exact LUID equality with the D3D runtime adapter and rejects absent or ambiguous matches. Enumeration retries VK_INCOMPLETE at most three times. The shell owns the ICD module and callback userdata. They must remain alive through engine/device destruction and instance close. No implicit vulkan-1 loader or fallback adapter is used.

```powershell
& .\\bc250-win\\tools\\build\\test-umd-hosted-instance.ps1 -DxvkSource .\\scratch\\m14\\dxvk
```

The script builds with clang-cl 23.1.4 by default. `-Compiler msvc -MsvcReason <reason>` builds with cl.exe. The script prints the compiler version and writes it into `compiler.json` in the output directory.

The test checks the application info: engine "DXVK" 3.1.1, the executable file name and version 0. DXVK's own instance gives the same values, so the RADV driconf sections for DXVK and for applications apply.

Controlled ICD callbacks check the v5 chain, non-first physical-device match, invalid LUID, absent match, duplicate match, bounded enumeration retry, create failure and exact cleanup. This tests bootstrap mechanics. A real hosted ICD and the engine DLL still need integration through the DDI CreateDevice entry. A malformed ICD lacking vkDestroyInstance leaves the handle visible for owner retention rather than silently dropping it.

## DDI device owner

`DeviceOwner::initialize` consumes the actual D3D CreateDevice arguments, copies callback tables, creates the runtime presentation context and connects HostedInstance -> EngineSession -> D3D11 device/immediate-context interfaces. The entry must already hold its RuntimeDomain scope. The owner must live on the heap. A DDI handle should store its pointer, not relocate it. It borrows both DLLs and the runtime and keeps all callback userdata stable.

`close` drains Present while the Vulkan device exists. Then it releases the COM context/device, closes the engine/device, clears now-invalid progress pointers and destroys the instance. Last, it destroys the Present fence/context. Failed cleanup retains the outstanding handle for retry. `has_live_objects` must be checked even after failed initialization: a failed CreateDevice is not permission to free a still-live owner or unload its DLLs.

```powershell
& .\\bc250-win\\tools\\build\\test-umd-device-owner.ps1 -DxvkSource .\\scratch\\m14\\dxvk
```

This control compiles all connected components against WDK and the engine ABI, and checks partial initialization rollback and failed context-destruction retention/retry. Successful end-to-end creation of the COM device is not covered by this control. It needs the built DXVK engine. OpenAdapter, DDI table registration and resource operations remain integration work.

## First DDI table entries

`install_draw_ddi` wires Draw, DrawIndexed, both instanced variants, DrawAuto and Dispatch to the engine's immediate context. `install_input_layout_ddi` wires layout size/create/destroy/bind through the engine ABI. The runtime private device handle stores the stable DeviceOwner pointer. Each entry establishes its device domain and contains C++ exceptions. Creation errors go through SetErrorCb. Child handles hold one engine COM reference. A null layout bind clears the engine binding.

These installers intentionally fill only their own implemented entries. They are not a complete D3D11.1 table, are not advertised through OpenAdapter yet and do not establish FL11 support. Typed table assignment is compiled against WDK. The control calls the entries with an uninitialized owner. It checks error reporting within the domain and restoration on return. Successful draw/resource lifetime still requires a real engine integration run.

```powershell
& .\\bc250-win\\tools\\build\\test-umd-ddi-draw.ps1 -DxvkSource .\\scratch\\m14\\dxvk
```

`install_raster_ddi` adds viewport/scissor arrays and primitive topology. Viewport translation preserves fractional and negative coordinates and depth endpoints. Bounds checks avoid count+clear overflow. COM setters replace the complete active array, unbinding omitted slots. All base, adjacency and 1-32 control-point patch-list topology values are checked against SDK enum values at compile time before direct conversion. Tests cover translation, empty arrays, overflow rejection and typed DDI error paths. Hardware rasterization remains untested on this new UMD.

`install_shader_ddi` wires VS/GS/PS create, bind and destroy through the engine shader-token entry. Shader handles retain one typed engine COM reference and record their stage. Mismatched stage binding reports E_INVALIDARG. Token streams remain unchanged. The original D3D11.1 signature structure is copied field by field with Stream=0, never reading its padding as an ENTRY2 stream index. Compute, hull and domain creation/binding are now also wired. Hull/domain pass the separate patch-constant signature, while compute passes empty I/O signatures. Newer stream-bearing signatures, GS stream output and class-instance setters remain to be wired explicitly. The control poisons legacy signature padding. It checks deterministic stream zero plus the existing error/domain paths. Shader execution is not yet measured here.

The DDI control assigns and invokes all six stage creation/binding signatures on an uninitialized owner, and checks stage-tag initialization and failure reporting. These negative controls do not check the execution of tessellation or compute shaders. A positive engine-backed run remains required.

`install_sampler_ddi` adds sampler size/create/destroy and binding for all six shader stages. Conversion preserves filters, address modes, comparison, anisotropy, LOD and border color. Compile-time checks compare mapped enum values with the SDK. Legacy TEXT_1BIT has no D3D11 equivalent and creation returns E_NOTIMPL. Slot ranges are checked before indexing. Null handles become null engine sampler bindings. The local control checks descriptor translation and typed error paths, not GPU sampling.

`install_fixed_state_ddi` supplies depth/stencil and D3D11.1 rasterizer size/create/bind/destroy callbacks. Each runtime handle owns one engine COM reference. Null binding selects the COM default state. Rasterizer conversion retains signed/fractional depth bias and ForcedSampleCount. DDI FrontEnable/BackEnable have no direct COM fields: a disabled stencil face becomes ALWAYS with KEEP for all three operations, without interpreting that face's unused fields. This follows the per-face enable contract in WDK 10.0.26100 d3d10umddi.h and the local D3D10_DDI_DEPTH_STENCIL_DESC reference. Enum equality is checked at compile time. The DDI control covers poisoned disabled-face fields, distinct back-face operations, reversed face enable, global stencil disable, rasterizer translation and six additional uninitialized-engine/domain error paths. Successful COM creation and GPU depth/stencil output are still unmeasured for this shell.

`install_blend_ddi` wires D3D11.1 blend size/create/bind/destroy, including logic operations, independent targets, sample mask and blend constants. Disabled operations use canonical valid values. IndependentBlendEnable=FALSE ignores unused target descriptors. Conversion rejects simultaneous blend/logic enable and invalid masks, enums or operations without a change to the output. The later DDI ALPHA_FACTOR/INVALPHA_FACTOR values currently return E_NOTIMPL when active. Their semantics are not replaced by a color blend factor. Tests exercise poisoned ignored targets, independent XOR and write masks, failure without output mutation, and typed uninitialized-engine error paths. These controls do not measure GPU blending through the system UMD.

`install_resource_ddi` adds ordinary engine-owned buffer (including BUFFEREX), 1D/2D/3D and cube texture creation/destruction. DDI CPU access, UAV and misc bits are translated explicitly, not cast to COM flags. The converter uses logical texel dimensions instead of padded physical extents. Declared mip chains are checked, array faces remain individual subresources and initial row/slice pitches are copied. Structured buffer stride and cube misc flags are preserved. The D3D11.1 callback never reads fields added by later DDI versions. Shared resources, Present resources and primary descriptors return E_NOTIMPL until the runtime allocation/import path is connected. An ordinary private engine texture is not a substitute. Other unsupported bind/misc bits also fail explicitly. The converter leaves its output unchanged on rejection. Allocation exceptions are caught by the DDI entry wrapper.

`install_buffer_binding_ddi` adds vertex/index binding and all six ConstantBuffers1 setters. Null handles unbind. Non-buffer resource handles are rejected before the COM call. Slot bounds are checked without addition overflow. D3D11.1 optional first/count arrays are forwarded in constant units, not bytes. COM state retains its own references. The runtime handle owns the creation reference.

The local control now covers padded versus logical extents, volume mips, array initial-data count/pitches and cube faces. It also covers shifted UAV/CPU/structured flags, invalid sizes, explicit shared/Present rejection and actual typed callback assignments. Calls with an uninitialized engine check error/domain behavior. These checks are not a positive render through the DDI shell. Views, mapping/update/copy, shared imports, OpenAdapter and full table/capability publication remain open integration work.

`install_transfer_ddi` connects CopyResource, CopySubresourceRegion1, UpdateSubresource1 and ResolveSubresource. Signed DDI boxes are converted field by field, negative coordinates are rejected, and empty boxes do not issue work. Null boxes remain null. Source/destination subresources, destination coordinates, format and update row/slice pitches are forwarded. NO_OVERWRITE and DISCARD map explicitly. Contradictory or unknown flags fail. TILEABLE is a permission for a tile-renderer optimization (WDK D3D11_1_DDI_COPY_FLAGS), so the full ordinary operation is used without that hint. There is no shell readback or CPU full-frame copy in these adapters. The control checks box/flag translation and typed uninitialized-engine error paths. A hardware transfer through the completed system UMD remains untested.

`install_map_ddi` adds general, staging and dynamic IA/constant/texture Map/Unmap entries. Five DDI map modes and DO_NOT_WAIT are converted explicitly. Output pointer and pitches are cleared before entering the engine, including failure on an uninitialized context. COM Map errors (including WAS_STILL_DRAWING and device removal) go to SetErrorCb without retries. Successful results preserve row/depth pitch. The shell introduces no extra wait or copy. The engine remains responsible for DISCARD renaming and resource synchronization. A successful Map with an unexpectedly null pointer is balanced by Unmap and reported as failure. The default constant-buffer UpdateSubresourceUP slot now uses the same transfer implementation as the general update slot. The local control covers mode/flag conversion and all typed entry error paths. Actual mapped data and synchronization through the system UMD are not yet measured.

`install_rtv_ddi` adds render-target view size/create/destroy/clear for buffers, 1D/2D/3D textures, cube faces and MSAA. Creation obtains the engine resource's actual type, array size and sample count before selecting a COM view dimension. Cube faces become 2D array layers. Volume slices remain W slices. Range checks avoid first+count overflow. Invalid MSAA mip selection fails before creation. The handle owns one engine view reference, while the view retains its resource. Local tests cover array/mip fields, MSAA and non-MSAA variants, cube arrays, volumes, buffers, overflow rejection and typed error paths. Render-target binding alongside depth/UAV views remains a separate integration step, and the tests do not show GPU rendering through these DDI entries.

`install_dsv_ddi` adds depth/stencil view size/create/destroy/clear. 1D, 2D, array, cube-face and MSAA selection shares RTV layer validation with explicit conversion between distinct view structures and enums. Actual resource type/sample count are obtained from the engine before creation. Depth/stencil read-only bits and clear bits are independently translated. Unknown flags and unsupported dimensions fail. Local controls cover both read-only flags, array/MSAA/cube conversion, invalid mip/dimension rejection and typed error paths. These controls do not establish GPU depth testing through the system UMD. Combined output binding still needs implementation.

`install_uav_ddi` adds unordered-access view creation/destruction, uint/float clear, compute binding and CopyStructureCount. Buffer RAW/APPEND/COUNTER flags map explicitly, incompatible combinations fail, and texture views reuse the checked mip/layer selection. MSAA and direct cube UAV descriptors are rejected (cube storage uses 2D face views in DDI). Compute slot bounds use the D3D11.1 limit. Null handles unbind and initial counters pass unchanged, including UINT_MAX. Counter copies require a buffer and a four-byte-aligned offset. Local controls cover descriptors, flags, array overflow, MSAA rejection and typed error paths. Compute execution and counter values through the system UMD remain unmeasured.

`install_output_ddi` connects the combined RTV/DSV/UAV output-merger state. The local WDK SetRenderTargets(D3D11) contract supplies complete bindings. UAVRangeStart/Size are optimization hints. Preparation therefore fills all UAV slots after the active RTV range, explicitly nulling omitted bindings so COM cannot retain stale outputs. Unused counters remain UINT_MAX, supplied values are preserved, and null RTV/DSV handles unbind. The entry uses 8 or 64 UAV slots according to the engine feature level. Local controls test sparse bindings, a narrow changed-range hint, RTV-only clearing, last-slot binding, count overflow/overlap and exact opaque view identities without COM ownership changes. The GPU output-merger path through the full system UMD remains unmeasured.

`install_srv_ddi` adds SRV size/create/destroy, all six shader-stage bindings (128 slots per stage) and GenerateMips. Typed/RAW buffers, 1D/2D/3D, array, cube/cube-array and MSAA descriptors are mapped explicitly. Cube counts stay in cubes while the first face stays a 2D layer index. Bounds use division/subtraction to avoid count multiplication overflow. Actual resource type/array/sample data are checked before engine creation, including the cube misc flag. Mip ranges, including UINT_MAX for all remaining levels, pass to the engine. Null binding clears a slot. Invalid non-null handles fail before binding. Local tests cover cube/array/mip/RAW translation and all typed error paths. They do not check sampling or GenerateMips through the system UMD.

The draw installer now also supplies DrawInstancedIndirect, DrawIndexedInstancedIndirect and DispatchIndirect. It checks buffer identity, DRAWINDIRECT_ARGS, four-byte alignment and the exact argument byte range using subtraction to avoid overflow. Arguments remain in the engine buffer. No CPU Map/readback is added. Local controls cover an exactly fitting indexed-draw record, truncated/misaligned/overflowing ranges, missing misc flag and typed error paths. GPU indirect execution through the system UMD is not yet measured.

`install_flush_ddi` adds the BOOL D3D11.1 Flush callback. It uses the engine's inline COM Flush (ABI E3), without a CPU completion wait or fabricated Present. Device removal and sticky hosted submission errors are checked before and after the call. Failure remains FALSE and is reported through SetErrorCb. The engine's empty-command guard supplies the UNLESS_NO_COMMANDS behavior. Later TRIM_MEMORY is not accepted by this D3D11.1 implementation and requires a separate residency policy. Local controls check typed assignment, FALSE for an uninitialized/missing owner and domain-bound error reporting. Real hosted submission completion needs the integrated shell test.

`make_render_device_table` now constructs the single zero-initialized rendering table from all seventeen module installers. The existing DDI control runs this same constructor, instead of independently assembling its own table. This is intentionally not yet published through OpenAdapter: lifecycle, query/capability, shared-resource and other required entries still need integration. An initial source-name inventory against WDK26100 found a missed DynamicConstantBufferMapNoOverwrite slot. This slot is now connected to the existing Map implementation and covered by the output-clearing/domain control. Source-name counts alone are not a capability or conformance gate.

`install_format_ddi` supplies CheckFormatSupport and CheckMultisampleQualityLevels from the engine device. D3D11 FORMAT_SUPPORT/FORMAT_SUPPORT2 are explicitly translated to the D3D11.1 DDI mask, including typed UAV store and logic operations. Blendability requires render-target support. The video processor bits come from the video format table (see "Video DDIs (BD-223)"). Decoder, capture, overlay and later-version capability bits are not advertised by this table. Invalid/unknown formats produce zero support. Other query failures are reported without publishing partial capabilities. MSAA quality levels come from the engine, not a fixed count. Local controls check the flag conversion and cleared failure outputs. A real runtime capability negotiation is still required before publication.

The buffer-binding installer now supplies SoSetTargets. It checks stream-output bind usage and explicit byte offsets while preserving UINT_MAX append positions. COM replaces the full target array and clears omitted slots, matching DDI ClearTargets semantics. Null targets remain null. A count+clear check avoids overflow. Local checks cover append, exact-end and misaligned/out-of-range offsets plus typed error paths. This does not fix or check the engine's known no-GS line/triangle stream-output limitation. It also does not yet wire the GS-with-SO creation callback.

`install_resource_status_ddi` adds ResourceIsStagingBusy and SetResourceMinLOD. The DDI busy query covers the whole resource, while the engine ABI takes one subresource. Thus the shell queries the texture mip/array counts from the engine and checks every subresource until busy/failure. Volume depth slices are not separate subresources. S_OK from every check is required before returning idle, and failures remain busy with SetErrorCb. No wait, flush or readback is added by the shell. Local callback controls specifically detect a busy final subresource and early failure, plus all-idle and uninitialized-owner behavior. Real staging synchronization via the system UMD remains unmeasured.

`install_lifecycle_ddi` adds DestroyDevice through `retire_device_handle`. The device handle owns a heap-allocated DeviceOwner. Successful cleanup deletes it only after its RuntimeDomain scope has unwound. Failed cleanup or remaining live objects reports an error and retains that owner. The helper allows a controlled retry while the handle storage remains valid. The VOID DDI callback must tolerate that the runtime frees its handle after return. Thus a failed retirement intentionally leaves the heap allocation alive. DeviceOwner now acquires its own UMD/engine/ICD loader references before it creates Vulkan objects, and retains them on failed cleanup. The caller must still hold its normal loader reference through the call. Local controls inject a context-destroy failure, check the retained identity and live context, then retry successfully. Null/repeated retirement is harmless. This is not a live GPU teardown test.

DeviceOwner acquires three counted module references from code addresses (the UMD anchor, engine CreateDevice and ICD instance dispatcher). It does not search DLL names. Initialization refuses outstanding references. Close releases references only after engine, Vulkan instance and runtime context/fence cleanup succeeds. Partial acquisition failures also retain acquired references until close. The caller owns the normal loader reference while executing the API. The owner control exercises actual loader-reference acquisition using test-module code addresses, failure retention, successful release and rejected reinitialization. This is not yet the full-path engine/ICD loader or a hardware module-lifetime test.

Query DDI now translates the standard event, occlusion, timestamp, pipeline and
stream-output query families to engine COM queries, including predicate creation
and binding. D3D10 pipeline statistics are reduced field-by-field from D3D11.
GetData maps S_FALSE to DXGI_DDI_ERR_WASSTILLDRAWING and stages results until S_OK:
the engine EVENT implementation can write FALSE while still pending, whereas DDI
requires an unchanged caller buffer. DONOTFLUSH is forwarded without a shell wait.
Device-dependent performance counters remain unsupported. Host tests cover mapping,
pending-buffer preservation and missing-engine error/domain handling. This does
not yet establish query correctness on the hosted GPU path.

Geometry-shader stream-output creation is connected through the engine shader
ABI. Declaration entries are copied field-by-field, preserving component masks,
stream/slot indices and UINT_MAX gap entries without interpreting structure padding.
Buffer strides and rasterized-stream selection are passed unchanged. Null, VS or
DS code is forwarded for engine pass-through construction, always yielding a GS.
The engine's known pass-through limitation for line/triangle primitives remains
open. Connecting this DDI does not establish full stream-output conformance.
Host controls exercise declaration translation, invalid bounds, WDK signatures
and missing-engine error handling. Actual hosted stream-output rendering is pending.

EngineModules provides adapter-owned loader references for explicit local absolute
engine and ICD DLL paths. Dependencies are searched only in that DLL's directory
and System32. It checks the complete engine ABI function table, resolves ICD
GIPA directly, and rolls back partial loads. DeviceOwner retains independent code
references before opening its Vulkan session. The adapter loader must stay alive
through that acquisition. No Vulkan instance is created by this loader.
The loader pins the engine and the ICD as soon as each one is loaded (module-pin.h,
BD-315). They stay loaded until the process ends, and close() only drops the
references. The hosted modules keep process-wide state that they do not release
when they are unloaded. The D3D12 shell pins its engine and ICD the same way.
What the pin changes for a process that lives long:
- `dwm.exe` does not load these shells. The router sends it to `bc250d3d_zink.dll`
  or to the CPU UMD, and those do not pin. Other processes that live long (for
  example `explorer.exe` and browser GPU processes under `gpu-default`) do pin.
- A device removal or a TDR recovery opens the adapter again on the same engine
  and ICD. Before BD-315, the last close unloaded them, and the next open loaded
  them again with new process-wide state.
- The shell loads the engine and the ICD from its own directory (umd-entry.cpp).
  A driver update with no restart puts the shell in a new DriverStore directory.
  A process that is still running then loads a second engine and ICD from that
  directory, and the old pair stays mapped until the process ends. The installer
  does not make this case: it stages the driver set, restarts Windows, and only
  in the new boot deletes old packages (only those that are not bound and not
  kept for a rollback).
The loader fixture test covers successful load/close/reopen, second-module failure,
ABI mismatch, missing function and export failure with cleared state. The adapter
now owns this loader and checks both configured SHA-256 values before loading.
The check holds read handles that deny write/delete sharing through LoadLibraryEx.

API-to-DDI status translation is explicit: nonblocking Map busy maps to
DXGI_DDI_ERR_WASSTILLDRAWING. The DXGI statuses `DXGI_ERROR_DEVICE_REMOVED`,
`DXGI_ERROR_DEVICE_RESET`, `DXGI_ERROR_DEVICE_HUNG` and
`DXGI_ERROR_DRIVER_INTERNAL_ERROR` map to D3DDDIERR_DEVICEREMOVED.
QueryGetData checks device status before reading.
ResourceIsStagingBusy returns FALSE on known device loss without SetErrorCb so a
following Map can report removal. Unexpected programming failures remain critical,
as required by the local Microsoft `display/handling-errors.md` contract. This is
not yet a complete per-entry error-category audit. Host translation tests passed.

The loader and session accept an engine with the same ABI major and at least the
shell-owned minimum minor, while still checking table size and mandatory functions. Loader
fixture tests include a newer compatible minor and reject an older required minor.
Cube-array views accept arbitrary first faces within the resource range. Format
query failures map to NOT_SUPPORTED only for the explicit WDK-permitted list.
R1_UNORM is not on that list and its engine support remains unresolved. MSAA
counts outside 1..32 return zero quality levels without an engine error.

create_render_device connects the explicit module loader to DeviceOwner bootstrap
and publishes the rendering function table only after successful initialization.
It is an internal transaction, not an exported OpenAdapter: capability/version
negotiation, DXGI table installation and missing mandatory entries still need
integration before runtime deployment. A failed CreateDevice returns its HRESULT
without SetErrorCb. If cleanup fails, the adapter receives a retained owner in a
separate failedCleanup handle, independent of runtime-owned private memory.
Host tests inject context allocation failure, absent Vulkan instance export and
failed cleanup/retry, checking the runtime table remains byte-for-byte unchanged.
Successful hosted device creation/publication is not yet checked on the GPU.

ClearView forwards texture RTV and UAV clears to the engine, preserving float
colors and rectangle coordinates. NULL rectangles mean a whole-view clear.
Buffer RTV ClearView is forwarded with engine fix dd35ce7c (included in the
fba2c2d2 ABI1.1 candidate). The prior temporary E_NOTIMPL guard is deleted.
ClearView also accepts a video processor output view. RelocateDeviceFuncs rebuilds the same dispatch table.
The shell retains no pointer to runtime-owned table storage. Host tests cover view
type selection, relocation and missing-engine handling, not GPU clear pixels.

The DXGI1.2 Present entry now invokes engine SubmitForPresent through the runtime
bridge, then GPU fence ordering, PresentCb and present completion signal. It does
not CPU-wait or read back the frame. An explicit borrowed allocation/subresource
identity is required on each presented resource. Ordinary engine resources have
zero identity and are rejected. Runtime allocation import, ownership and rotation
are integrated. CreateDevice publishes the matched DXGI1.2 table after a check
that the engine has the advertised adapter capabilities. Engine-private Offer/Reclaim and
residency support remain incomplete. Gamma/MPO are not implemented.
Host tests cover entry validation/domain unwinding and the bridge's submit/wait/
present/signal order and failures. This is not an end-to-end GPU Present result.

RotateResourceIdentities now checks that the resources are distinct, asks the engine to
rotate image storage, then rotates the allocation/subresource pairs in the same
0<-1<-2<-0 direction. COM resource identities stay fixed so existing views follow
the engine's storage rotation. All temporary allocations precede the engine call.
A failed engine rotation leaves shell metadata unchanged. Future importer-owned image
lifetime metadata must join this transaction. Host tests exercise three-resource
success, engine failure, duplicate rejection and DDI domain handling. No live
swapchain rotation is checked yet.

DXGI Blt now translates its source/destination resources, subresources, destination
rectangle, flags and rotation to the engine Blt ABI. Coordinates must fit signed
RECT without truncation. Reserved flags are rejected. PRESENT uses the engine's
submit behavior. Engine limitations (90/270-degree rotation and multisampled
destination) propagate as failures. Blt1 now uses ABI 1.1 IBc250DxvkDevice1 via
QueryInterface and preserves independent source/destination rectangles. This build
requires the ABI 1.1 header/engine. No whole-source fallback is used. Host
descriptor/error tests pass. GPU content validation is pending.

runtime-image-memory imports a runtime allocation into VkDeviceMemory through the
existing hosted RADV private pNext contract and binds it to a caller-created image.
It checks device identity/domain, allocation/VA/size, image requirements and a
compatible device-local memory type. Failed binding frees the imported Vulkan
memory wrapper. Image layout/row pitch compatibility, runtime allocation ownership,
residency and final teardown ordering remain caller responsibilities and are not
yet integrated with CreateResource. The isolated mock Vulkan test passes. This is
not yet a measured runtime-image import on the lab.

create_linear_runtime_image now creates the Vulkan image and checks its measured
subresource offset/rowPitch/size against runtime storage before import+bind. The
supported layout is single-mip/layer linear 2D, one sample, in a format the surface
format table (driver/contract/amdgpu_wddm_surface_format.h) enables for composition:
BGRA8/RGBA8 with their sRGB views and RGB10A2 at 4 bytes a pixel, RGBA16F at 8 and
A8 at 1 (the shared atlases DirectComposition creates, M14.1). The row's pixel size
sets the LB7A pitch (width * bytes rounded up to 256) and must equal the engine
image's texel size (A8 is A8_UNORM_KHR, or R8_UNORM where DXVK remaps it). A
primary (a swap-chain buffer with a primary descriptor) may have any of these rows except
A8, and keeps the descriptor's VidPn source (dxgkrnl refused an RGB10A2 primary
allocation with D3DDDI_ID_UNINITIALIZED, lab session 343). Admission as a primary is not
permission to scan out: the kernel driver's SetVidPnSourceAddress takes only the 8-bit
scan-out rows, and direct scan-out of RGB10A2/RGBA16F remains unsupported. This revision
does not establish when the OS promotes such a buffer. The Ascent's UE 4.26 borderless
swap chain is an RGB10A2 primary.

M15.14 increment 3 (`scanout-primary.h`) lets an 8-bit primary ask for scan-out. The
E26R v3 record then carries `SCANOUT` next to `PRIMARY`, and the kernel driver places
the buffer in the local segment, which the scan-out hardware can read. The request is on by
default from tester.34, as in the D3D12 shell (BD-256: nothing wrote the machine value, so
with the default off no D3D11 game could flip). The REG_DWORD `ScanoutPrimary=0` under
`HKLM\SOFTWARE\amdgpu-wddm\D3D11` turns it off, and `AMDGPU_WDDM_D3D11_SCANOUT=0` in the
environment of a lab build does the same. The environment wins over the machine value. A
value of 1 asks, and any other value is off.
The clauses are those of the D3D12 shell (`driver/contract/bc250_scanout_primary.h`):
source mode geometry from the scan-out caps trailer of each create, the format row,
the pitch and the router's DwmForceCpu. The runtime creates the primary of a mode
change before it sets that mode, so the trailer still names the previous mode at the
create (session 480). Thus a chain also passes the geometry clause when the primary
descriptor's `ModeDesc` has the chain's width and height (`mode=WxH` in the line).
The flips still wait for the commit, because the router's front and the kernel
driver compare each flip with the committed mode. This shell adds two: the buffer must have a
primary descriptor, and the descriptor must name video present source 0. A swap-chain
buffer without a primary descriptor (a DISPLAYABLE window buffer, M746) cannot ask,
because the record's PRIMARY bit comes from that descriptor. Each change of the answer
writes one `M15.14 d3d11 scanout` line through OutputDebugString.

Other layouts remain implementation work. Checks avoid row-footprint
integer overflow. Failure destroys the image and releases any failed-bind memory
wrapper. Explicit destroy orders image before memory, after caller-retired GPU use.
Mock tests cover pitch mismatch, bind failure, success, teardown and oversized
height. CreateResource integration and GPU validation remain pending.

runtime-texture combines engine GetImageCreateInfo, linear runtime-image import
and CreateTexture2DFromImage, preserving required flags/usage and format-list chain.
Teardown first waits for runtime Present and engine resource work, then releases
the COM texture, destroys the image and frees Vulkan memory. A failed wait keeps
state for retry. A nonzero final Release retains image/memory permanently rather
than dereferencing a potentially dead texture on a later retry. The adapter must
retain this owner and device as well. Runtime allocation release is still external.
Mock tests cover wrap failure, wait failure/retry, successful cleanup and unexpected
surviving references. DDI resource ownership/rotation integration and GPU validation
remain pending. No runtime allocation has yet been created by this helper.

runtime-surface-allocation creates LB7A surfaces through pfnAllocateCb with E26R v2
resource metadata. It reuses the KMD allocation structure and geometry functions,
rejects primary+CPU-read policy, and supports current 32-bit desktop formats.
Cleanup uses pfnDeallocate2Cb with the runtime resource handle when present, so
shared resource/device bindings close atomically. Allocation-list cleanup is only
for standalone allocations. Failed cleanup preserves state for retry. Mock callback
tests cover ABI fields, domain, allocation failure and both cleanup forms.
GPU VA mapping/residency and integration with imported texture creation remain open.

Surface paging now creates a runtime paging queue, maps a page-rounded GPU VA and
requests residency. Successful asynchronous callbacks (E_PENDING) retain their
fence values. The maximum map/residency fence governs readiness. Polling reports
S_FALSE until completion and treats UINT64_MAX as device removal. Import requires
both completed paging and resident=true. Residency failure preserves mapped VA
for cleanup. Unmap returns E_PENDING while paging is outstanding and retains state
on callback failure. Queue destruction requires all mappings/work retired first.
Mock tests cover later residency fence, failed residency, failed unmap/retry and
loss sentinel. Device/resource lifecycle integration and lab measurement are pending.


## Loadable UMD boundary

`tools/build/build-umd-dxvk.ps1 -DxvkSource <DXVK tree>` builds `amdgpu_wddm_d3d11.dll`
with `OpenAdapter10_2`. It does not install the DLL, create a deployment configuration,
or select engine/ICD artifacts. `test-umd-entry.ps1 -DxvkSource <tree> -UmdPath <DLL>`
loads an isolated copy and exercises the real export with synthetic adapter callbacks.
This proves loader/negotiation behavior, not system-runtime device creation or GPU work.

The export reads `amdgpu_wddm_d3d11.config` only beside its own module. The configuration is
little-endian, either version 1 (108 bytes, `AdapterConfigRecord` in `adapter-config.h`, maximum
FL11_1) or version 2 (132 bytes, `AdapterConfigRecord2`, maximum FL12_0 or FL12_1):

- Eleven 32-bit words: magic `0x4334314d`, version, size, reserved `0`,
  D3D_FEATURE_LEVEL maximum, doubles Boolean, compute/raw/structured Boolean,
  logic-op Boolean, tile-based Boolean, pixel minimum-precision flags, other-stage flags.
- Version 2 only: six more words - tiled resources tier (2 or 3), typed UAV loads (1), ROVs,
  PS stencil reference, conservative rasterization tier, VP/RT array index from any shader.
  FL12_1 requires ROVs and a conservative tier.
- Engine SHA-256 (32 raw bytes), then ICD SHA-256 (32 raw bytes).

An FL12 record is advertised only when the adapter's sparse policy (`AmdgpuWddmSparseBinding`,
read as in the D3D12 shell, default on) is enabled. Otherwise the caps are clamped to FL11_1 and
only the D3D11.1 DDI is offered. With the policy on, the shell offers the WDDM 2.0 DDI
(`ddi-wddm2.cpp`, tiled entries through the engine's ID3D11DeviceContext2), the WDDM 2.2 DDI
(`ddi-wddm22.cpp`) and the WDDM 2.9 DDI (`ddi-wddm26.cpp`), and chains `bc250_host_policy` with
`BC250_HOST_POLICY_SPARSE` to the hosted ICD.

The KMD's WDDM version (`KMTQAITYPE_DRIVERVERSION`, read once when the adapter opens) selects the
newest offer. `kDdiInterfaces` in `ddi-negotiation.h` has one row for each offered interface and
build:

| KMD WDDM version | Offered interfaces |
|---|---|
| unknown, or below 2.2 | 11_1, WDDM2_0 |
| 2.2 to 2.8 | 11_1, WDDM2_0, WDDM2_2 |
| 2.9 or later | 11_1, WDDM2_0, WDDM2_2, WDDM2_9 |

The HLK test WGF11 D3DWDDM requires the newest offer to match the KMD's version (BD-371). A KMD of
WDDM 3.0 or later therefore still fails that test until the shell has a WDDM 3.x row.

## The WDDM 2.9 interface (BD-371)

`D3D10DDIARG_CREATEDEVICE` has no device table after the WDDM 2.6 one, so the WDDM 2.9 device
uses `D3DWDDM2_6DDI_DEVICEFUNCS`. That table is the WDDM 2.2 table with `RelocateDeviceFuncs`
retyped and two scan-out entries appended. `QueryScanoutCaps` answers
`D3DWDDM2_6DDI_SCANOUT_FLAG_NONE` for each surface. Thus the runtime has no reason to call
`PrepareScanoutTransformation`, and a call to it loses the device. The DXGI table is DXGI 1.6.1,
as at WDDM 2.2, and the Present callback is the whole one. The video tables of this interface are
in the section on the video DDIs.

## The WDDM 2.2 interface (BD-099)

The WDDM 2.2 device table is the WDDM 2.0 table with `RelocateDeviceFuncs` retyped and six entries
appended: the two sync tokens of WDDM 2.1 and the four shader-cache sessions of WDDM 2.2. Its DXGI
table is DXGI 1.6.1: the DXGI 1.4 entries, `OfferResources1` in place of `OfferResources`, `Present1`
and `PresentMultiplaneOverlay1` on the 1_6_1 arguments, and `ReclaimResources1` appended. Each table is
built by copying the table below it and replacing what changed. The gate
`tools/quality/ddi_table_versions.py` reads the WDK headers and states that every other entry is
inherited unchanged, entry by entry.

The reason to offer it is the Present callback. The D3D11 runtime copies the whole
`DXGIDDICB_PRESENT`, with `SyncIntervalOverrideValid` and `SyncIntervalOverride` in it, only from
interface 0xB0023 build 5 (`IS_DXGI1_6_1_BASE_FUNCTIONS`). Below that build `d3d11.dll` installs
`PresentCB_PreWDDM2_2`, which copies a shorter structure, and the per-application VSync needs the
vertical-blank waits of the shell instead (`docs/design/per-app-graphics-settings.md`).

What the new entries do:

- `AcquireResource` and `ReleaseResource` pass the sync token to `pfnAcquireResourceCb` and
  `pfnReleaseResourceCb`. `ReleaseResource` submits the engine's commands first, because the other
  process may start as soon as the token is free.
- `OfferResources1` gives `AllowDecommit` to the kernel through `pfnOfferAllocations2Cb` when the
  runtime gives that callback and `pfnReclaimAllocations3Cb`, and the device has its paging queue
  (BD-372). Otherwise it drops the flag and performs the plain offer. An offer without the flag is the
  `OfferResources` offer. `ReclaimResources1` answers OK, DISCARDED or NOT_COMMITTED per resource.
  The engine receives no `EndOffer` for an engine-private resource with the result NOT_COMMITTED,
  because its memory has no backing. Later reclaims of it answer NOT_COMMITTED without a kernel call. `ReclaimResources`
  reports NOT_COMMITTED as discarded.
- `ReclaimResources` and `ReclaimResources1` reclaim on the device's surface paging queue with
  `pfnReclaimAllocations3Cb` (WDDM 2.2 device) or `pfnReclaimAllocations2Cb`, and wait for its
  paging fence before they return (BD-283). The synchronous
  `pfnReclaimAllocationsCb` is the path for a device without that queue, and the second try when
  the queued callback refuses with a status other than removal. Every success returns S_OK: d3d11.dll loses the
  device for any other status of these entries, success codes included (Reason 6). Each reclaim that
  leaves the plain path writes one `BC250 BD-283` line with both callback answers and the fence.
- Each Offer, Reclaim and Trim writes one `BC250 residency:` line with the entry, the number of resources and kernel
  allocations, the discarded and not-committed counts, the decommit flag (given/asked) of an offer, and the
  status. The lines have a budget of 64 at the start, then 8 in each
  minute. Engine info lines have a budget of 256 at the start, then 16 in each minute. A fixed budget was spent at
  the start of a shell host, so its later TrimMemory lines were lost (BD-283). `tools/win/offer-reclaim` is the
  oracle client of this path.
- `Present1` and `PresentMultiplaneOverlay1` behave as their DXGI 1.4 forms: one surface goes to the
  DXGI 1.2 Present, the rotation hint is a hint and is not taken, and an overlay present is refused.
- The four shader-cache entries are unreachable. The adapter answers `D3DWDDM2_2DDICAPS_SHADERCACHE`
  with `RequestRuntimeShaderCache` FALSE, because the engine keeps its own pipeline cache, so the
  runtime creates no session. A call is a broken contract: the entry says so once and loses the device.

The switch `wddm22-ddi-off` withholds the WDDM 2.2 offer and leaves the WDDM 2.0 table as the
newest one (`ddi-experiment.h`, the shape of the D3D12 shell's switch). It comes from the
application profile or the machine-wide value, and in a lab build also from
`AMDGPU_WDDM_D3D11_EXPERIMENT` (BD-167: a release shell has no lookup of that name). The name ends in `-off` because the shells share one
rule: a behaviour that passed its tests is the default, and a switch only ever turns one off again. The
recommended default is the WDDM 2.2 offer, which is what the shell does with no switch named.
`wddm22-ddi-off` withholds the WDDM 2.9 offer too. The switch `wddm29-ddi-off` withholds only the
WDDM 2.9 offer, and the WDDM 2.2 table is then the newest one again (BD-371).
Each name has a row in `kD3D11Switches` with a class (`../d3d12/experiment-class.h`).
`wddm22-ddi-off` and `wddm29-ddi-off` are Feature switches. `present-status-off` and
`host-identity-off` are Lab switches, so a release build drops them.

The sibling modules are named `amdgpu_wddm_dxvk.dll` and `amdgpu_wddm_radv.dll`. Zero hashes,
unknown record versions, invalid Boolean/precision values and inconsistent capability
records are rejected. Capabilities must be measured from the exact selected pair.
No gfx1013 defaults are supplied. The configuration's hashes bind the record to those
files, while the CreateDevice ABI1.4 gate checks the actual feature claims.
Encode an accepted exact-pair measurement with Python 3.11 or later:

```
python tools/build/write-umd-config.py --caps <accepted-caps.json> --engine <amdgpu_wddm_dxvk.dll> --icd <amdgpu_wddm_radv.dll> --out <new-package>/amdgpu_wddm_d3d11.config
```

The writer checks both files against the measured hashes, checks capability
consistency, and writes the fixed little-endian record. It refuses to overwrite
an existing configuration. It does not establish that the input measurement was
valid, sign or install the package, or replace the CreateDevice capability gate.
Host tests are `python -m unittest discover -s tools/build -p test_write_umd_config.py`.
Set TEMP/TMP to the workspace scratch directory before running them.

Open copies the record, queries the KMD identity trailer, and publishes the adapter
without creating Vulkan objects. CreateDevice loads the checked siblings and creates
the hosted device. A KMD with the identity trailer and E26R v3 resource metadata is
required. Deployed KMD170 lacks these additions. Failed initialization never publishes
either device table. An owner that cannot be cleaned up is retained with its modules.
CloseAdapter does not reuse invalid runtime callbacks from a failed CreateDevice.

The exported-DLL host test deletes its synthetic configuration on success. Its copied
DLL and synthetic inputs are test artifacts, not a deployment package. A measured
capability record, exact rebuilt KMD, signed packaging and bounded system-runtime GPU
validation are still required before promotion.

Initialization diagnostics use OutputDebugStringA: Interface/Version/Flags once
for each of CalcPrivateDeviceSize and CreateDevice per adapter, plus module-load
and device-creation failure HRESULTs. Engine errors/warnings use the same channel,
limited to 64 messages per process and 1024 message characters. The engine callback
never calls back into the engine/runtime and carries no adapter userdata. Retained
devices can therefore report failures safely after adapter closure. Informational
and debug engine levels are suppressed. No file logger or resident collector is
started by this code. Host builds check the callback ABI. Live diagnostic capture
is still part of the first bounded runtime trial.

## Device-table coverage gate

The shell build runs the DDI host suite before linking the deployable DLL. The suite checks all 155 D3D11.1 slots and all 15 DXGI1.2 slots. Only the reserved MPO filter-range entry may be null. WDK layout size and known counter-info offset are asserted. This gate establishes callable coverage, not GPU correctness.

Hazard notifications defer barriers to DXVK's actual resource use. Convert entries share the Copy implementations as permitted by the WDK. Discard retains contents/backing, which is legal but not a bandwidth optimization. Direct flip is explicitly unsupported. Optional debug binaries and the unexposed D3D10 text-filter state do not change execution. Counter queries report no counters. Zero-instance shader-interface binds forward to ordinary binds. Nonzero class instances are explicitly rejected, not silently ignored. Dynamic class linkage is therefore not implemented.

Command-list/deferred-context support remains unadvertised (THREADING=0). Their typed entries diagnose unexpected calls once and return failure/zero size or SetError under the runtime domain. They do not claim to implement those features. Tests cover this refusal, domain entry, initialized capability outputs and copy/convert identity. A future threading implementation must replace the refusals and update caps together.

## Exact engine pair admission

`build-umd-dxvk.ps1 -EnginePath <absolute DLL> -IcdPath <absolute DLL>`
runs the production module-loader admission path before building the shell.
The probe creates no Vulkan instance/device and records the ABI header, engine
and ICD SHA256 plus result in `quality/engine-pair/pair-result.json`.
Use both arguments for a deployment candidate. Without them, the run is build-only.
The minimum is explicitly owned by the shell (ABI1.4), independent of newer
header minors. Keep the staged engine at or above this minimum.
This check establishes export/ABI loading only, not device creation or rendering.

Window swap-chain buffers may carry `DISPLAYABLE_SURFACE` even on the
D3D11.1 entry (M746). They use runtime LB7A allocation/import, whose linear
layout and pitch already meet the surface geometry contract. This flag is
not forwarded as an ordinary COM misc flag and does not imply a VidPn primary.
Only `pPrimaryDesc` supplies primary/source identity. Ordinary private texture
conversion and unsupported restricted-sharing flags remain rejected.

## Deferred engine failures (ABI1.4)

Device initialization requires `IBc250DxvkDevice4` and holds one reference until
session teardown. UpdateSubresource1, Flush and SubmitForPresent check the
engine error latch before and after work. A pre-existing failure prevents that
work. A failure generated by it prevents a successful Flush/Present result.
The engine clears its latch on read, so partial execution (`E_FAIL`) and invalid
statuses are retained as device removal by the shell. This does not reset until
successful owner teardown.

Error handling follows each DDI contract. UpdateSubresourceUP(D3D11_1) and
Flush(D3D11_1) allow only D3DDDIERR_DEVICEREMOVED through SetErrorCb. Even a
latched OOM is terminal there. Present returns HRESULT and can propagate OOM.
No S_OK callback clears a runtime error. Local references: WDK 10.0.26100
`d3d10umddi` ResourceUpdateSubresourceUP/Flush remarks and the Microsoft guide
`display/handling-errors.md` at 110f60ea. Recovery from OOM at creation/Map remains
subject to those separate entries' contracts, not this latch policy.

Mandatory host controls check allowed OOM, strict-entry OOM, sticky partial
failure, invalid latch results, ABI minimum and session cleanup. Exact pair
admission passes with frozen DC65 engine 1.4. Native runtime fault injection and
normal rendering with this new pair remain unmeasured. Trim/residency handling
is not implemented by this change.

## UMD allocation logging (BD-373)

`umd-etw.h` writes the UMD logging events of WDDM 1.2: the provider Microsoft-Windows-D3DUmdLogging
(A688EE40-D8D9-4736-B6F9-6B74935BA3B1) with the events MapAllocation, UnmapAllocation and RundownAllocation. Each
event tells which kernel allocation holds a Direct3D resource. The requirement is mandatory for a full graphics
driver (windows-driver-docs `display/user-mode-driver-logging.md`). The HLK test WGFVidMMWDDM1_2 joins these events
with the D3D11 runtime events and the DxgKrnl events to find the allocation of each resource. Without them it
finds no allocation for any resource.

Contract: WDK 10.0.26100 `um/umdprovider.h` (types, provider, payload) and `um/umdetw.h` (descriptors), with the
`umdprovider/nf-umdprovider-umdetw*.md` pages. The module does not include `umdprovider.h`, because that header
defines `RegHandle`, `Enabled`, `Rundown` and `EnableCallback` in the global namespace. The module writes the same
descriptors and the same six-field payload, and its host test compiles the header to check that the types agree.

- One `AllocationLog` for each process (`process_allocation_log`). `OpenAdapter10_2` registers the provider at
  the first adapter open, not in `DllMain`. The destructor unregisters at `DLL_PROCESS_DETACH`. A live mapping
  writes no unmap event at unload, because no resource was destroyed.
- The log keeps a table of live mappings under an SRW lock. The table is always kept, because a capture-state
  request needs a rundown of every live mapping. The lock is taken only when a resource receives or releases memory:
  CreateResource and OpenResource of a runtime surface, DestroyResource, and RotateResourceIdentities. A blt-model
  swap chain rotates at each Present, so that Present takes the lock. No draw or Map takes it. The table changes also
  when no session has enabled the provider: it cannot be built again at an enable, because a rotation moves the
  surface of each resource on the device thread without a lock that the callback thread could take. Then a table
  change writes no event (one relaxed load), and a rotation of a swap chain of at most 16 buffers does no heap
  allocation.
- An event is written under the table lock. Thus a rundown and a concurrent map or unmap cannot put one mapping
  into the trace two times, and an unmap cannot come before its map.
- In this step, the call sites are runtime surfaces only: a shared, primary or displayable texture that the shell
  creates, and a resource that OpenResource opens. Each maps its whole kernel allocation (the `D3DKMT_HANDLE`) at
  offset 0, with the size of the allocation. `hD3DAllocation` is the hResource of the DDI, which is the
  `DdiResource` address. A rotation moves each mapping to the allocation that the buffer holds after it.
- `AllocationLog::replace` moves the mappings of a resource as one change, all unmaps first. A resource that has a
  mapping always can move.
- The memory of the engine's own resources is not in the table. A Map with DISCARD gives a buffer new memory, and
  an application can do that thousands of times in each frame. The engine (ABI 1.8, `IBc250DxvkDevice6`) keeps the
  memory of each resource that the shell tracks, and it writes events only when a session is on (`engine-memory-log.h`).
  CreateResource of an engine resource starts the tracking, with the hResource as the cookie. DestroyResource ends
  it before the release. For the kernel allocation of its memory, the engine calls `ResolveMemory`, which asks the
  ICD (`bc250GetMemoryAllocation`, BD-309). Its events come through `MemoryEvents` to `write_external`. The log
  calls each engine (`MemoryReporter`) at an enable change and after its own rundown. A range that is not a whole
  allocation is `usage::packed`. The storage of a Map with DISCARD is `usage::renamed`. When no session is on, a
  rename of a tracked buffer costs about 11 ns more than an untracked one, of 70 ns for Map and Unmap (x64 engine
  host test on the development PC, 2026-11-12). It takes no lock and makes no kernel call and no `MemoryEvents`
  call. It calls `ResolveMemory` only when the new storage is in another memory object than the storage before it
  (4 calls for 68 renames in the engine host test): `ReportMemory` runs on any thread, where the engine cannot
  resolve memory that can be freed at that time.
  An engine before 1.8 has no `IBc250DxvkDevice6`, and the shell then logs no engine resource. The staging and
  upload memory of the engine and the Present shadow of BD-210 are driver memory that is not logged yet.

```powershell
& .\\bc250-win\\tools\\build\\test-umd-etw.ps1 -DxvkSource <DXVK fork tree>
```

The host test uses a recording ETW sink. It checks the descriptor and payload of each event, rundown content and
order, the order of the unmaps and maps of a rotation, one registration for each log, a failed registration, a
session that is enabled before registration, unload with live mappings, a destroy without a create, concurrent
changes during rundowns, and the calls to a reporter. With `-DxvkSource` it also checks the conversion of engine
events and the ICD query. `ddi-draw-test` checks the rotation call site. The engine's host test checks the engine
half. The lab has not yet checked the events in a real trace.

## Video DDIs (BD-223)

The runtime asks for the video functions through `RetrieveSubObject`
(`ddi-video.cpp`). The device sets `ppfnRetrieveSubObject` at CreateDevice.
Without it, `ID3D11Device::QueryInterface(ID3D11VideoDevice)` fails, and a
browser then has no video processor and no overlay.

`RetrieveSubObject` answers five sub IDs:

| Sub ID | Table | Members |
|---|---|---|
| 2 | `D3D11_1DDI_VIDEO_FUNCTIONS` | 81 |
| 3 | `D3DWDDM2_0DDI_VIDEO_FUNCTIONS` | 94 |
| 5 | `D3DWDDM2_1DDI_VIDEO_FUNCTIONS` | 96 |
| 6 | `D3DWDDM2_4DDI_VIDEO_FUNCTIONS_RS4_0` | 96 |
| 7 | `D3DWDDM2_4DDI_VIDEO_FUNCTIONS` | 97 |

The first three tables are each the first part of the next one, so the shell
fills the 2.1 table and copies the size of the table that the runtime asked for.
The two WDDM 2.4 tables (BD-371) change entries in place, so each one is the
2.1 table with these entries replaced:

- `VideoDecoderBeginFrame` takes up to four histogram requests. The decoder has
  no histogram component, so a request is refused. The rest goes to the 2.1
  entry.
- `VideoDecoderSubmitBuffers2` is where `VideoDecoderSubmitBuffers1` was. Its
  descriptor adds the stripe counts of pattern encryption, which are refused.
  The rest goes to the 2.0 entry.
- In table 7 only: `NegotiateCryptoSessionKeyExchange` takes a flags argument
  (NONE goes to the 2.1 entry), and `NegotiateCryptoSessionKeyExchangeMT` is
  the same entry.

`tools/quality/ddi_table_versions.py` checks both 2.4 tables against the
header. The other IDs return E_NOTIMPL. The first eight calls write one line
each with the sub ID and the sizes.

What the device does:

- The video processor: the enumerator, the processor, the input and output
  views and VideoProcessorBlt go to the video device of the engine.
- The formats come from one table (`ddi-video-caps.h`). Input and output:
  NV12, P010, YUY2, B8G8R8A8, B8G8R8X8, R8G8B8A8 and R10G10B10A2. The table
  is a ceiling: the directional query of the engine decides each direction.
  CheckFormatSupport adds the two video processor bits from the same table,
  and only when the engine runs. B8G8R8X8 is in the table because the HLK
  workload `dxvp.exe` does not start without its output bit (BD-409).
- ColorSpace1: the shell maps a DXGI colour space to the legacy colour space.
  It admits six spaces: RGB full and studio (G22, P709), and YCbCr studio and
  full with the BT.601 or BT.709 matrix (G22, left siting). A conversion with
  any other space is refused, so the device makes no HDR claim.
- The engine converts the colour with one matrix per blit. The matrix includes
  the YCbCr matrix and the range of both sides (`d3d11_video_csc.h` in the
  engine fork).

What the device does not do (known deviations):

- The release build reports zero decoder profiles. The lab build reports
  H.264 VLD without film grain synthesis, with NV12 output. Both builds
  report no content protection. Unsupported calls return documented errors. The
  `ddi_error_policy` gate reads those statuses. The decoder entries, the
  decoder output view and the WDDM 2.0 capability queries are in
  `ddi-video-decode.cpp`. The processor, the content protection and the table
  builders stay in `ddi-video.cpp`. Both units refuse through the one
  `kVideoRefusals` table (`video_refusal`).
- Progressive frames only. The rate conversion caps show no deinterlacing and
  no custom rate.
- One input stream, no filters, no stereo, no rotation and no mirror.
- No HDR. HDR metadata is accepted and has no effect.
- The overlay answers stay "none" until the KMD reports the YUV plane
  (`bc250_scanout_mpo_yuv`).

The resource path (`ddi-resource.cpp`) holds two rules for compute decode.

- A buffer with `D3D11_DDI_BIND_DECODER` holds its bytes in host memory of the
  shell and has no engine buffer. Such a buffer is one of the DXVA buffers of
  a decode. The runtime writes it on the CPU and the slice parsing reads it on
  the CPU, so an engine buffer only adds a readback. `ResourceMap` gives the
  block itself and `ResourceUnmap` does no work. `host_decoder_buffer` decides
  this, and the description goes through `convert_resource` first, so a bad
  usage, flag or size has the same refusal as for any buffer.
- A texture with `D3D11_DDI_BIND_DECODER` also carries
  `D3D11_BIND_RENDER_TARGET` in its engine description. The lab build adds
  `D3D11_BIND_UNORDERED_ACCESS` for the compute export pass. The DDI forbids
  the runtime to send the two flags together, and that rule binds the runtime
  and not the engine allocation. `convert_resource` does not add the flag, and
  each shared-surface record keeps the bind flags that the runtime asked for.
  `engine_texture_bind_flags` holds the rule, and each site that completes an
  engine texture description calls it.

Host test: `ddi-video-test.cpp` in `ddi-draw-test.exe`
(`tools/build/test-umd-ddi-draw.ps1`). It checks the tables, the sub IDs,
the format bits, the colour spaces, the view plans and each refusal status
against `d3d10umddi.md`. Negative controls make sure that each check can fail.
The picture check on a GPU is `tools/win/vpblt`. The linear NV12 layout of a
Vulkan driver is `tools/win/nv12layout`.
