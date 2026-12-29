<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Linking engine-ddi into the native12 shell

What the shell (namespace `native12`, the rest of `driver/umd/d3d12`) builds, calls and when. The boundary itself
is `engine-ddi.h`, revision 3.

This page describes the default WDK 26100 build through DDI 0094.
The explicit WDK 28000 build adds the typed versions and caps in
[DDI version negotiation through 0119](../../../../docs/archive/design/d3d12-ddi-ladder.md).
That document also states the bytecode ownership and validation limits.

## Build and dependencies

- Recipe: `tools/build/build-engine-ddi.ps1`. It produces `engine-ddi.lib` (static, `/MT`, `/analyze`
  clean under `/WX`, no harness symbol) and runs the host tests. The output is
  `<workspace>\scratch\build\d3d12-engine-ddi\engine-ddi.lib`.
- Compile the shell's translation units that include `engine-ddi.h` with the same include directories: the WDK
  `um` and `shared` directories, the engine ABI header's directory and the Vulkan headers below.
- Engine ABI header: the shell includes it by path from a checkout of the project's vkd3d-proton fork, and this
  repository has no copy. [engine-abi.json](engine-abi.json) gives the checkout, the commit, the path and the SHA-256
  of the header, and the path of the Vulkan headers in the same checkout. The build refuses a header with another
  SHA-256. A new header revision means a new pin, a rebuild of both sides, and a new engine DLL.
- Engine DLL: `amdgpu_wddm_vkd3d.dll`. `tools/release/release-sources.json` gives the released DLL of each flavour and
  architecture, with its SHA-256, its commit and its recipe. `build-engine-ddi.ps1 -Device` runs with that DLL.
- The engine refuses a command signature that changes state on a device without device generated commands (E_NOTIMPL at the create)
  instead of creating one that executes nothing. The runtime removes the device when pfnCreateCommandSignature
  fails with E_NOTIMPL (measured on the lab with a DISPATCH_RAYS argument: DXGI_ERROR_DEVICE_REMOVED, removed
  reason DXGI_ERROR_DRIVER_INTERNAL_ERROR), so engine-ddi translates every argument type of the DDI, mesh
  dispatch and the incrementing constant included, and answers an engine refusal or an unknown type with
  E_OUTOFMEMORY and a log line (commands.cpp). That the D3D12 runtime passes E_OUTOFMEMORY on without removing
  the device is an INFERENCE from the D3D10/11 rule (windows-driver-docs display `handling-errors.md`).

## Adapter: GetCaps

The lab run M768 recorded this order: OpenAdapter12, GetCaps 1074 (DataSize 8, pInfo NULL), GetCaps 1007
(DataSize 4), GetSupportedVersions with capacities 0 then 1, CloseAdapter. GetCaps comes before version
negotiation and before any device.

```cpp
HRESULT engine_ddi::query_adapter_caps(const BC250_VKD3D_ENGINE_FUNCS* funcs,
                                       const BC250_VKD3D_DEVICE_CREATE_INFO* info,
                                       engine_ddi::AdapterCaps** out) noexcept;
void engine_ddi::free_adapter_caps(engine_ddi::AdapterCaps* caps) noexcept;
HRESULT engine_ddi::build_caps(const engine_ddi::AdapterCaps* caps, uint32_t ddi_version,
                               const D3D12DDIARG_GETCAPS* request) noexcept;
HRESULT engine_ddi::set_memory_architecture_policy(engine_ddi::AdapterCaps* caps,
                                                   const engine_ddi::MemoryArchitecturePolicy* policy) noexcept;
```

1. OpenAdapter12, or at the latest the first GetCaps:
   - load the engine DLL and call `Bc250Vkd3dEngineGetFuncs(BC250_VKD3D_ENGINE_ABI_VERSION, &funcs)` with
     `funcs.Size = sizeof(funcs)`. The argument is `BC250_VKD3D_ENGINE_ABI_VERSION`: the engine leaves the
     entries of a later minor NULL for a shell that asks for an earlier one, and `query_adapter_caps` and
     `create_device_context` then return E_INVALIDARG.
   - fill the `BC250_VKD3D_DEVICE_CREATE_INFO` that CreateDevice will receive: `Size`
     `sizeof(BC250_VKD3D_DEVICE_CREATE_INFO)` (48 since the r4 header), `AbiVersion` 1.3 (`0x00010003`), hosted
     RADV's `GetInstanceProcAddr`, the `AdapterLuid` hosted RADV reports for this adapter (V2),
     `MinimumFeatureLevel` `D3D_FEATURE_LEVEL_11_0`, `QueueMode` INLINE, the shell's `Services` and `InstanceMode`
     `BC250_VKD3D_INSTANCE_MODE_PRIVATE` (V12: hosted RADV binds its runtime identity to the VkInstance, so no
     device or query may share one. An r3 engine would ignore the field, which the pin rules out). The engine
     applies the INLINE admission to it (three graphics-family VkQueues in ABI 1.2), and its answers are those of a
     device made from this info (V11), so the same info must go to CreateDevice.
   - call `query_adapter_caps` once and keep the result with the adapter. One call is one QueryAdapterCaps batch
     and one VkInstance. No VkDevice is created and no Service is called. On failure there is nothing to answer
     GetCaps from: fail OpenAdapter12 (or that GetCaps) with the returned HRESULT.
   - optionally, before the first GetCaps answers from it, `set_memory_architecture_policy(caps, &policy)`: the
     shell's answers for 1002 ("Memory architecture policy" below). Without the call 1002 is as in the table.
2. `pfnGetCaps`: `return engine_ddi::build_caps(caps, build, pCaps);`, where `build` is the build that the adapter's
   first accepted CreateDevice recorded, and 94 before that. build_caps only reads `caps` and may run on any thread.
3. `pfnGetSupportedVersions`: three entries, `D3D12DDI_SUPPORTED_0094`, `_0093`, then `_0092`.
   CalcPrivateDeviceSize and CreateDevice accept these three builds only. The runtimes ask only 1074 before the
   first CreateDevice, which gets the answer of 94 (the newest layout offered). They ask 1006, 1012 and the later
   types after it (MEASURED on unit A, evidence/windows/2026-10-08-sm68-lab-unit-a driver logs), so these answers are
   those of the negotiated build.
   0093 adds type 1079 and changes no 0092 layout (H:11247-11259). 0094 adds no caps type (H:11262-11301), so a
   runtime that negotiates 0092 reads the same answers. build_caps accepts 92 to 94, answers 1079 from 93 on and
   refuses any other `ddi_version`.
   0094 changes the argument of L68 `pfnBarrier` (D3D12DDIARG_BARRIER_0094, another ranged member and another array
   stride). The first CreateDevice that passes its checks records its Version on the adapter, and FillDDITable
   then sets L68 with `select_barrier(table, build)`: the 0088 entry at 92 and 93, the 0094 entry at 94. A list
   table asked for before a version is recorded, and a later device of another version, are refused.
   Why 0094: on unit A, Agility SDK 1.619.6 negotiated 0093 from {0093, 0092}, asked 1079 and still reported no
   enhanced barriers. From {0094, 0093, 0092} it negotiates 0094 and reports them (OPTIONS12
   EnhancedBarriersSupported 1, and RelaxedFormatCasting 1, which it also gates on enhanced barriers). The 22631
   inbox runtime negotiates 0092 from either offer.
4. `pfnCloseAdapter`: `free_adapter_caps(caps)`.

A caps test on the development PC's GPU with the pinned DLL (`caps-test.exe --engine`) answered 1074 and 1007 with
12_1, from an engine at FL12_2. On unit A, M769 read the engine's own answers through QueryAdapterCaps: FL11_1,
tiled resources tier 0, binding tier 3, raytracing tier 1.1. With this mapping 1074 and 1007 would report 11_1 and
1006 no raytracing. That is derived, not yet run through build_caps on unit A.

### GetCaps mapping

Sources are the engine's QueryAdapterCaps answers (D3D12_FEATURE_*, SDK `d3d12.h` 10.0.26100) or a constant.
Layout references are WDK 10.0.26100 `um/d3d12umddi.h` ("H:"). DDI-ref and the other source names are those of
"Memory architecture policy" below. cosumd12 is Microsoft's compute-only sample driver,
`ref\graphics-driver-samples\compute-only-sample\cosumd12` (@de4a2161), cited for shape only. A wrong DataSize is
E_INVALIDARG with nothing written. An unanswered type returns E_NOTIMPL and logs type, size and whether pInfo is set.

Every `D3D12DDICAPS_TYPE` value (H:94-150) that exists at 0093. The version is the suffix of the name. A value
without one predates the suffixes, except 1069, which H:127-130 lists between 1068 (0061) and 1070 (0073). 1008 and
1011 are not defined. Left out because they are later than 0093: 1013 (0103), 1075 (0103), 1080 (0098),
1081 (0101), 1082 (0102), 1084-1086 (106), 1087 (0109), 1088 (0110). 1083 is reserved (H:142). One later value
is answered: 1091 (0110), because a runtime asks it of a 0092 driver ("Shader model" below).

| Type | Name | Status | Reason |
|---|---|---|---|
| 1000 | TEXTURE_LAYOUT | E_NOTIMPL | deprecated by 1060 (H:96, H:165-170) |
| 1001 | SWIZZLE_PATTERN | E_NOTIMPL | deprecated by 1061 (H:97, H:206-215) |
| 1002 | MEMORY_ARCHITECTURE | answered | table below |
| 1003 | TEXTURE_LAYOUT_SETS | answered | table below |
| 1004 | SHADER | answered | table below |
| 1005 | ARCHITECTURE_INFO | answered | table below |
| 1006 | D3D12_OPTIONS | answered | table below |
| 1007 | 3DPIPELINESUPPORT | answered | table below |
| 1009 | GPUVA_CAPS | answered | table below |
| 1010 | TEXTURE_LAYOUT1 | E_NOTIMPL | deprecated by 1060 (H:106, H:184-188) |
| 1012 | 0011_SHADER_MODELS | answered | table below |
| 1057 | 0030_PROTECTED_RESOURCE_SESSION_SUPPORT | answered | table below |
| 1058 | 0030_CRYPTO_SESSION_SUPPORT | E_NOTIMPL | deprecated, moved to the video caps (H:112) |
| 1059 | 0022_CPU_PAGE_TABLE_FALSE_POSITIVES | answered | "1059 value" below |
| 1060 | 0022_TEXTURE_LAYOUT | answered | table below |
| 1061 | 0022_SWIZZLE_PATTERN | answered | table below |
| 1062 | 0023_UMD_BASED_COMMAND_QUEUE_PRIORITY | answered | table below |
| 1063, 1064, 1065 | 0030_CONTENT_PROTECTION_SYSTEM_COUNT, _SUPPORT, 0030_CRYPTO_SESSION_TRANSFORM_SUPPORT | E_NOTIMPL | deprecated, moved to the video caps (H:120-122) |
| 1066 | 0033_ADAPTER_COMPUTE_ONLY | E_NOTIMPL | H names no payload for it and DDI-ref says only "Adapter compute only". This is a 3D adapter, whose level 1007 and 1074 report (cosumd12 states compute-only through 1007 `1_0_CORE` alone) |
| 1067 | 0050_HARDWARE_SCHEDULING_CAPS | answered | table below |
| 1068 | QUERY_META_COMMAND_CAPS_0061 | E_NOTIMPL | the payload names a CommandId (H:17859-17866) from EnumerateMetaCommands, which reports none ("Query slots around CreateDevice" below) |
| 1069 | EXECUTECOMMANDLISTS_PARALLELISM | answered | table below |
| 1070 | SAMPLER_FEEDBACK_0073 | conditional | answers when `SamplerFeedbackTier >= 0.9` (per-resource feedback map size, H:9428-9437). Returns `E_NOTIMPL` when `SamplerFeedbackTier` is `NOT_SUPPORTED` |
| 1071 | 0073_SUPPORT_BATCHED_MARKERS | answered | table below |
| 1072, 1073 | 0074_PROTECTED_RESOURCE_SESSION_TYPE_COUNT, _TYPES | E_NOTIMPL | asked only when 1057 reports SUPPORTED (DDI-ref ne-d3d12umddi-d3d12ddicaps_type.md:159, :163). 1057 reports NONE |
| 1074 | 0081_3DPIPELINESUPPORT1 | answered | table below |
| 1077 | OPTIONS_0090 | answered | table below |
| 1078 | OPTIONS_0091 | answered | table below |
| 1079 | OPTIONS_0093 | answered | table below and "Shader model" |
| 1091 | SHADER_MODEL_6_8_OPTIONS_0110 | answered | later than 0093, table below and "Shader model" |

Answered: 21 of the 32 values at 0093. The 11 left E_NOTIMPL are the deprecated
1000, 1001, 1010, 1058, 1063, 1064 and 1065, the undocumented 1066, and 1068, 1072 and 1073, which
the runtime reaches only through a capability engine-ddi reports as absent. 1070 (`SAMPLER_FEEDBACK_0073`)
answers when `SamplerFeedbackTier >= 0.9` and returns `E_NOTIMPL` otherwise.

1059 value. `*pInfo` is a NodeIndex and pData a `D3D12DDI_COMMAND_QUEUE_FLAGS` of 4 bytes (H:1431-1434). Neither H
nor DDI-ref says what a set flag means. cosumd12, a compute-only driver, answers COMPUTE, the queue type it has,
under the comment "TODO: What is this?" (CosUmd12Adapter.cpp:369-376). engine-ddi answers in the same form with
the queue types it creates: 3D, COMPUTE and COPY. That the answer names the driver's queue types is INFERENCE
from that one sample. Node 0 only. Another node, a NULL pInfo or another DataSize is E_INVALIDARG with nothing
written.

L below is `driver_level(c)`: `12_2` when `FEATURE_LEVELS.MaxSupportedFeatureLevel >= 12_2` and every
DirectX-Specs `D3D12_FeatureLevel12_2.md` prerequisite (all 4 DX12 Ultimate pillars after M922/contract/switch
gates, SM 6_5+, Binding/Tiled/Conservative Tier 3, Heap Tier 2, ROVs, TypedUAVLoadAdditionalFormats,
OutputMergerLogicOp, VPAndRTArrayIndex without GS, WaveOps, Int64ShaderOps, DepthBoundsTest,
CopyQueueTimestampQueries, CastingFullyTypedFormat) is met and `feature-level-12-2-off` is not active.
Otherwise L is capped to `12_1` (or lower if the engine reports lower). `1007` (`3DPIPELINESUPPORT`) always
clamps to `12_1` per the WDK contract (H:10368-10373).

| Type | Payload (bytes, H:) | Field | Value | Source or reason |
|---|---|---|---|---|
| 1074 3DPIPELINESUPPORT1 | `D3D12DDI_3DPIPELINESUPPORT1_DATA_0081`, 8, H:10415-10420 | MaximumDriverSupportedFeatureLevel | min(L, HighestRuntimeSupportedFeatureLevel) | FEATURE_LEVELS. "highest ... that does not exceed what the runtime understands", H:10377-10378 |
| 1007 3DPIPELINESUPPORT | `D3D12DDI_3DPIPELINELEVEL` itself, 4, H:2922-2933 | the level | min(L, 12_1) | FEATURE_LEVELS. Never above 12_1, H:10373 |
| 1012 SHADER_MODELS | `D3D12DDI_D3D12_SHADER_MODELS_DATA_0011`, 16, H:3502-3507 | `*pNumShaderModelsSupported`, `pShaderModelsSupported` | every release model from 5_1 to min(M, C, 6_9). The count is always written, and the array when it is not NULL. E_INVALIDARG when the count is smaller | SHADER_MODEL asked with 6_9 gives M. C is the shell's ceiling, 6_9 unless an experiment sets one ("Shader model" below). 6_9 needs the tier 1.2 switch, which the shell sets, and a negotiated 0094 ("Raytracing tier 1.2" below). Without them the list ends at 6_8 at most. Earlier revisions ended the list at min(M, 6_6) |
| 1091 SHADER_MODEL_6_8_OPTIONS_0110 | `D3D12DDI_SHADER_MODEL_6_8_OPTIONS_0110`, 8, H:13671-13679 | SampleCmpGradientAndBiasSupported, ExtendedCommandInfoSupported | the OPTIONS21 fields when 1012 ends at 6_8 or 6_9, else FALSE. FALSE when the engine does not answer OPTIONS21 | OPTIONS21. Another DataSize is E_INVALIDARG |
| 1006 D3D12_OPTIONS | `D3D12DDI_D3D12_OPTIONS_DATA_0089`, 124, H:11078-11112 | ResourceBindingTier, ConservativeRasterizationTier, CrossNodeSharingTier, ResourceHeapTier, OutputMergerLogicOp, VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation | same value | OPTIONS. DDI and API enums are equal (static_assert in caps.cpp) |
| 1006 | | TiledResourcesTier | OPTIONS tier, 4 reported as 3 | OPTIONS. No DDI tier 4 at 0092 (H:709-715). Reserved resources, GetMipPacking, CopyTiles and the engine parts of Q3 and Q4 are implemented ("Tiled resources" below). The queue slots need the shell's hook |
| 1006 | | CopyQueueTimestampQueriesSupported, BarycentricsSupported | same value | OPTIONS3 |
| 1006 | | ReservedBufferPlacementSupported | MSAA64KBAlignedTextureSupported | OPTIONS4. "Actually just 64KB aligned MSAA support", H:11094 |
| 1006 | | SRVOnlyTiledResourceTier3 | same value | OPTIONS5 |
| 1006 | | DepthBoundsTestSupported | the engine answer | OPTIONS2, which is the engine's Vulkan device depthBounds feature (vkd3d-proton device.c, d3d12_device_caps_init_feature_options2). Both halves of the feature are implemented: pfnOMSetDepthBounds (L52) and DepthBoundsTestEnable in the pipeline's DEPTH_STENCIL1 subobject ("Shaders and pipelines" below). An engine that does not answer OPTIONS2 leaves the zeroed structure, which is FALSE. The engine itself refuses such a pipeline with E_INVALIDARG on a Vulkan device without the feature. The reported value cannot promise a test that does not work |
| 1006 | | ProgrammableSamplePositionsTier | the engine's tier, clamped to TIER_2 | OPTIONS2 `ProgrammableSamplePositionsTier`. `pfnSetSamplePositions` (L53) and `pfnResourceResolveSubresourceRegion` (L54) are wired in `commands.cpp`. An engine that does not answer OPTIONS2 leaves the zeroed structure, which is NOT_SUPPORTED |
| 1006 | | WriteBufferImmediateQueueFlags | the engine's list types as queue flags | OPTIONS3 `WriteBufferImmediateSupportFlags`. The pinned engine answers DIRECT, COMPUTE, COPY and BUNDLE with no condition (vkd3d-proton device.c, d3d12_device_caps_init_feature_options3). The engine's answer is a list-type mask. This field is a queue-flag mask (H:11091, values H:1435-1445). DIRECT, COMPUTE and COPY map one by one. The BUNDLE bit has no queue flag to go to. The result is narrowed to the queues engine-ddi creates. L56 `pfnWriteBufferImmediate` is filled in both command list tables, so every reported flag has a slot behind it. An engine that does not answer OPTIONS3 leaves the zeroed structure, which is NONE |
| 1006 | | ViewInstancingTier | 2, or NOT_SUPPORTED for older engines | Requires optional full-domain contract revision 1, contract tier 2 and OPTIONS3 tier 2 or 3. The engine uses multiview where it fits and per-view draws elsewhere. It admits repeated layers, independent viewports and shader offsets. This path does not claim tier 3 |
| 1006 | | RenderPassTier | the engine's tier, clamped to TIER_2 | OPTIONS5 `RenderPassesTier`. The pinned engine answers TIER_0 (vkd3d-proton device.c, "Currently not supported"). The DDI enumeration stops at TIER_2 (H:7645-7652, field H:11097). A later engine that answers a higher tier is reported as TIER_2, not as a value the runtime does not know. The shell publishes `D3D12DDI_TABLE_TYPE_0043_RENDER_PASS` only while this answer is above NOT_SUPPORTED, so the tier and the table agree. Below that the runtime emulates render passes over the ordinary slots |
| 1006 | | RaytracingTier | the engine's 1_1 or higher as 1_1, else NOT_SUPPORTED. 1_2 when the engine is at 1_2 and the negotiated build is 0094 ("Raytracing tier 1.2" below). The tier 1.2 switch must also be on, and the shell sets it | the acceleration structure, state object, pfnSetPipelineState1 and pfnDispatchRays slots reach the engine, collections and pfnAddToStateObject included ("Acceleration structures" and "Ray tracing state objects" below). Indirect ray dispatch (a DISPATCH_RAYS command signature) reaches the engine too. The pinned engine traces it up to the count. Upstream traces the first record alone. One gap the tier promises: a collection imported with an export list is refused (E_NOTIMPL on the refusal line). The runtime's description of a collection import is measured on the development PC's WARP (fact M837), not yet on unit A's runtime. `set_raytracing_tier_reporting(caps,false)` takes the answer back to NOT_SUPPORTED (the shell's experiment raytracing-tier-off) |
| 1006 | | VariableShadingRateTier, PerPrimitiveShadingRateSupportedWithViewportIndexing, AdditionalShadingRatesSupported, ShadingRateImageTileSize, VariableRateShadingSumCombinerSupported, MeshShaderPerPrimitiveShadingRateSupported | dynamic from OPTIONS6, OPTIONS10 and ABI 1.13 `BC250_VKD3D_FEATURE_VRS_CONTRACT` (M922 guard) | `L65` (`pfnRSSetShadingRate`) and `L66` (`pfnRSSetShadingRateImage`) are wired. Accepts contract revision 1 or 2 and fails closed to `NOT_SUPPORTED`, FALSE and 0 when `EmulatedVrs != 0` or revision 2 sets `BC250_VKD3D_VRS_FLAG_NOOP_STUB`. With `NativePipelineShadingRate == 1`, Tier 2 also requires native primitive and attachment shading rate, non-trivial combiners and a matching tile size in `{8, 16, 32}`. With `NativePipelineShadingRate == 0`, revision 2 with `BC250_VKD3D_VRS_FLAG_SOFTWARE_TIER2` admits `TIER_2` when four conditions hold. Shader model must be at least 6_4, OPTIONS6 must be at least Tier 2, `NonTrivialCombinerOps` must be non-zero, and both tile sizes must match in `{8, 16, 32}`. Otherwise that path reports `TIER_1`. Revision 2 with `BC250_VKD3D_VRS_FLAG_SOFTWARE_TIER1` and OPTIONS6 at least Tier 1 admits `TIER_1` only and never Tier 2 or feature level 12_2. Subtractive bisect switch `vrs-tier-off` (`set_vrs_reporting`) |
| 1006 | | MeshShaderTier | tier 1 when the engine answers tier 1 or higher and 1012 ends at 6_5 or higher, else NOT_SUPPORTED | OPTIONS7. The engine answers tier 1 exactly when its Vulkan device has VK_EXT_mesh_shader with meshShader and taskShader (vkd3d-proton device.c, d3d12_device_determine_mesh_shader_tier). An engine that does not answer OPTIONS7 leaves the zeroed structure, which is NOT_SUPPORTED. Tier 1 is the only tier at 0092 (H:9353-9357), so a higher answer is reported as 1. The shader model condition is the API side. A mesh or an amplification program is a DXIL program of shader model 6.5. Below 6_5 the tier would name a path no application can take. pfnDispatchMesh, pfnCreateMeshShader, pfnCreateAmplificationShader and mesh pipelines are implemented ("Shaders and pipelines" below) |
| 1006 | | MeshShaderSupportsFullRangeRenderTargetArrayIndex | the engine answer, FALSE without mesh shaders | OPTIONS9 |
| 1006 | | MSPrimitivesPipelineStatisticIncludesCulledPrimitives | TRUE when mesh shaders are enabled and engine OPTIONS12 reports D3D12_TRI_STATE_TRUE, else FALSE | OPTIONS12 `MSPrimitivesPipelineStatisticIncludesCulledPrimitives` (tri-state: FALSE and UNKNOWN both map to FALSE) |
| 1006 | | SamplerFeedbackTier | dynamic from OPTIONS7 (`0.9` / `1.0`) when `SM >= 6_5`, else `NOT_SUPPORTED` | `D117` (`pfnCreateSamplerFeedbackUnorderedAccessView`), `L54` encode/decode modes (`4`/`5`), and `GetCaps(1070)` are wired. Subtractive bisect switch `sampler-feedback-off` (`set_sampler_feedback_reporting`) |
| 1006 | | EnhancedBarriersSupported | the engine answer | OPTIONS12 `EnhancedBarriersSupported` (vkd3d-proton device.c, d3d12_device_caps_init_feature_options12), field H:11111. L68 `pfnBarrier` is filled in both command list tables, so the report has a slot behind it (SLOTS.md). The three resource callbacks the feature needs carry the initial barrier layout already: pfnCreateHeapAndResource, pfnCalcPrivateHeapAndResourceSizes and pfnCheckResourceAllocationInfo at 0088. The report is not free. With it the runtime routes a legacy `ResourceBarrier` call through pfnBarrier as well. The slot therefore admits every barrier type and layout the DDI defines rather than refusing one. An engine that does not answer OPTIONS12 leaves the zeroed structure, which is FALSE |
| 1006 | | BackgroundProcessingSupported | FALSE | D114 pfnSetBackgroundProcessingMode is the shell's slot. The engine has nothing behind it. It answers `BackgroundProcessingSupported` FALSE itself (vkd3d-proton device.c, d3d12_device_caps_init_feature_options6). Its own `SetBackgroundProcessingMode` is a FIXME stub that returns E_NOTIMPL (device.c, d3d12_device_SetBackgroundProcessingMode). The slot therefore accepts the mode and applies nothing. It answers that no further measurements are wanted, and leaves the device alone. A void slot has no error channel to report with (SLOTS.md) |
| 1006 | | DriverManagedShaderCachePresent | engine | TRUE when the engine's `D3D12_FEATURE_SHADER_CACHE` answer has AUTOMATIC_DISK_CACHE. The engine gives that bit only when the process has its per-user disk cache (`%LOCALAPPDATA%\amdgpu-wddm\vkd3d`, vkd3d-proton device.c and cache.c). That cache is the driver's own. The application does not make it, and D121 pfnImplicitShaderCacheControl disables, enables and clears it. Without the directory the engine falls back to application caches only and the field is FALSE. The binaries of the pipelines are in hosted RADV's cache (`%LOCALAPPDATA%\mesa_shader_cache`), which D121 does not clear. An application's `ID3D12PipelineLibrary` (D85 to D90) is the application's cache and is not this one |
| 1006 | | Deterministic64KBUndefinedSwizzle | FALSE | no engine answer |
| 1006 | | - | not in the DDI | `D3D12_FEATURE_DATA_D3D12_OPTIONS4::SharedResourceCompatibilityTier` and `D3D12_FEATURE_DATA_DISPLAYABLE::SharedResourceCompatibilityTier` have no DDI field: `SharedResourceCompatibilityTier` appears nowhere in `d3d12umddi.h`, and `D3D12DDI_D3D12_OPTIONS_DATA_0089` does not carry it. The D3D12 runtime synthesises the value from the WDDM/DDI level the driver reports (tier 1 "support is built into WDDM 2.4", `ref/sdk-api-docs` `ne-d3d12-d3d12_shared_resource_compatibility_tier.md`). Thus a driver that does not implement shared resources cannot withdraw the promise, and the enum has no "unsupported" value to report. On unit A the runtime answers tier 2 while every shared create and open fails (BD-075). What the driver can do honestly is refuse those calls without taking the device with it. `docs/d3d12-shared-resources.md` holds the plan that would make the reported tier true |
| 1004 SHADER | `D3D12DDI_SHADER_CAPS_0084`, 64, H:10515-10534 | MinPrecision, DoubleOps, ShaderSpecifiedStencilRef, TypedUAVLoadAdditionalFormats, ROVs | MinPrecisionSupport, DoublePrecisionFloatShaderOps, PSSpecifiedStencilRefSupported, TypedUAVLoadAdditionalFormats, ROVsSupported | OPTIONS |
| 1004 | | WaveOps, WaveLaneCountMin, WaveLaneCountMax, TotalLaneCount, Int64Ops | same values (Int64Ops from Int64ShaderOps) | OPTIONS1 |
| 1004 | | Native16BitOps | Native16BitShaderOpsSupported | OPTIONS4 |
| 1004 | | AtomicInt64OnTypedResource, AtomicInt64OnGroupShared | the ...Supported fields | OPTIONS9 |
| 1004 | | AtomicInt64OnDescriptorHeapResource | AtomicInt64OnDescriptorHeapResourceSupported | OPTIONS11 |
| 1004 | | DerivativesInMeshAndAmplificationShaders | the engine answer, FALSE without mesh shaders (above) | OPTIONS9 |
| 1004 | | WaveMMATier | NOT_SUPPORTED | the only other tier at 0092 is experimental, H:10436-10439 |
| 1005 ARCHITECTURE_INFO | `D3D12DDI_ARCHITECTURE_INFO_DATA`, 4, H:2916-2920 | TileBasedDeferredRenderer | TileBasedRenderer | ARCHITECTURE1 |
| 1002 MEMORY_ARCHITECTURE | `D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041`, 20, H:6806-6814. pInfo NULL or node 0 (H:152-155), else E_INVALIDARG | UMA, CacheCoherent | the policy's explicit value. With Default or no policy UMA, CacheCoherentUMA | ARCHITECTURE1, overridden by the shell's memory architecture policy (below) |
| 1002 | | HeapSerializationTier | the policy's explicit value. With Default or no policy 1 when the API tier is 10, else 0 | SERIALIZATION (DDI tiers 0 and 1, H:6793-6797), overridden by the policy |
| 1002 | | IOCoherent | the policy's explicit value. With Default or no policy FALSE | no engine answer: host and kernel-driver policy, which the shell's policy states |
| 1002 | | ResourceSerializationTier | the policy's explicit value. With Default or no policy 0 | no engine answer. Overridden by the policy (tier 0: see "Open points" below) |
| 1009 GPUVA_CAPS | `D3D12DDI_GPUVA_CAPS_0004`, 4, H:250-257. pInfo NULL or node 0 | MaxGPUVirtualAddressBitsPerResource | same value | GPU_VIRTUAL_ADDRESS_SUPPORT |
| 1060 TEXTURE_LAYOUT | `D3D12DDI_TEXTURE_LAYOUT_CAPS_0026`, 20, H:5525-5536. pInfo NULL, else E_INVALIDARG (no swizzle patterns) | Supports64KStandardSwizzle | StandardSwizzle64KBSupported | OPTIONS |
| 1060 | | DeviceDependentLayoutCount, DeviceDependentSwizzleCount, SupportsRowMajorTexture, IndexableSwizzlePatterns | layout and swizzle counts from the adapter's surface equation table (0 when absent), FALSE, TRUE when counts are non-zero | device-dependent texture layouts are built at adapter open from `BC250_VKD3D_FEATURE_SURFACE_EQUATIONS` (engine ABI 1.12, BD-430). The pinned engine creates no ROW_MAJOR texture (vkd3d-proton fork `libs/vkd3d/resource.c`, `vkd3d_get_image_create_info` refuses the layout with E_NOTIMPL) and answers OPTIONS.CrossAdapterRowMajorTextureSupported FALSE (`libs/vkd3d/device.c`, `d3d12_device_caps_init_feature_options`) |
| 1003 TEXTURE_LAYOUT_SETS | `D3D12DDI_ROW_MAJOR_LAYOUT_CAPS`, 20, H:280-292 (`SubCaps[2]` of `D3D12DDI_ROW_MAJOR_LAYOUT_SUB_CAPS`, four UINT16 each: MaxElementSize, BaseOffsetAlignment, PitchAlignment, DepthPitchAlignment. Then `D3D12DDI_ROW_MAJOR_LAYOUT_FLAGS` Flags, H:272-278). `*pInfo` is `UINT[2]` {`D3D12DDI_TL_ROW_MAJOR`, `D3D12DDI_FUNCTIONAL_UNIT`} (H:268-271) | the whole struct, for each of COMBINED, COPY_SRC, COPY_DST (H:259-266) | SubCaps[0] MaxElementSize 0xFFFF, BaseOffsetAlignment, PitchAlignment and DepthPitchAlignment 1. SubCaps[1] zero. Flags NONE. The same on every unit. pInfo NULL, a layout other than ROW_MAJOR (1, H:193) or a unit above COPY_DST: E_INVALIDARG | the values of cosumd12 for COMBINED (CosUmd12Adapter.cpp:345-367), independent of 1060 SupportsRowMajorTexture. "1003 values" below |
| 1061 0022_SWIZZLE_PATTERN | `D3D12DDI_SWIZZLE_PATTERN_DESC_0022`, 232, H:4752-4767. `*pInfo` an index 0 through DeviceDependentSwizzleCount - 1 | the deduplicated swizzle pattern at `*pInfo` | pattern entry for valid indices, E_INVALIDARG out of range or when `DeviceDependentSwizzleCount` is 0 | populated from `BC250_VKD3D_FEATURE_SURFACE_EQUATIONS` (engine ABI 1.12, BD-430) |
| 1057 0030_PROTECTED_RESOURCE_SESSION_SUPPORT | `D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_DATA_0030`, 8, H:13697-13701. NodeIndex (input) 0, else E_INVALIDARG | Support | NONE | engine-ddi refuses protected resource sessions: pfnSetProtectedResourceSession is a fail-safe and resource creation refuses a session handle (resources.cpp) |
| 1069 EXECUTECOMMANDLISTS_PARALLELISM | BOOL, 4, H:128 | the BOOL | FALSE | not claimed: ExecuteCommandLists is a slot of the shell's queue table |
| 1071 0073_SUPPORT_BATCHED_MARKERS | BOOL, 4, H:131 | the BOOL | FALSE | "Indicates whether UMD supports batched markers" (DDI-ref). pfnSetMarker accepts and drops the legacy marker |
| 1062 UMD_BASED_COMMAND_QUEUE_PRIORITY | `D3D12DDICAPS_UMD_BASED_COMMAND_QUEUE_PRIORITY_DATA_0023`, 4, H:5140-5143 | SupportedQueueFlagsForGlobalRealtimeQueues | NONE | no realtime queues |
| 1067 HARDWARE_SCHEDULING_CAPS | `D3D12DDICAPS_HARDWARE_SCHEDULING_CAPS_0050`, 4, H:7004-7008 | ComputeQueuesPer3DQueue | 0 | "0 means don't use scheduling groups", H:7007 |
| 1070 SAMPLER_FEEDBACK_0073 | `D3D12DDICAPS_SAMPLER_FEEDBACK_CAPS_0073`, 56 | `FeedbackMapSize` | ceiling division of `TargetedResource` `{Width, Height}` by power-of-two `Desc.LODRegion` in `[4, 256]` | answered when `SamplerFeedbackTier >= 0.9`. Returns `E_NOTIMPL` when unsupported. Returns `E_INVALIDARG` on non-null `pInfo`, wrong `DataSize`, bad `Type`, invalid `LODRegion`, or zero target dims |
| 1077 OPTIONS_0090 | `D3D12DDI_OPTIONS_DATA_0090`, 4, H:11127-11131 | RelaxedFormatCastingSupported | same value | OPTIONS12 |
| 1078 OPTIONS_0091 | `D3D12DDI_OPTIONS_DATA_0091`, 16, H:11143-11150 | the four fields | same values | OPTIONS13 |
| 1079 OPTIONS_0093 | `D3D12DDI_OPTIONS_DATA_0093`, 8, H:11254-11259 | AdvancedTextureOpsSupported, WriteableMSAATexturesSupported | FALSE, FALSE | constant. AdvancedTextureOps includes integer border colours, whose sampler layout comes with DDI 0096 (H:11677-11706). WriteableMSAATextures has no test of the MSAA UAV path yet. Another DataSize, or `ddi_version` 92, is E_INVALIDARG |

FEATURE_LEVELS, SHADER_MODEL, ARCHITECTURE1, GPU_VIRTUAL_ADDRESS_SUPPORT, OPTIONS and OPTIONS1 are required:
`query_adapter_caps` fails with the engine's Result when one is unanswered. The others are optional: an
unanswered one is logged and its fields report no support.

1003 values. Neither H nor DDI-ref ("Texture layout sets.") documents the fields of 1003, so the answer follows
the one implementation in the references and what the engine can honour.

- Buffers are created ROW_MAJOR "because row-major texture data can be located in them without creating a texture
  object" (API-ref ne-d3d12-d3d12_texture_layout.md:92). 1003 is keyed by that layout (H:268-271), so it is asked of
  a driver that has buffers, whether or not it has ROW_MAJOR textures. The engine has buffers and copies footprints
  between buffers and textures. An answer of zero capability was therefore wrong, whatever 1060 says.
- cosumd12 answers COMBINED with entry 0 MaxElementSize 0xFFFF and alignments 1, entry 1 zero, Flags NONE
  (CosUmd12Adapter.cpp:345-367). engine-ddi gives the same values. That an entry states the alignments for elements
  up to its MaxElementSize is INFERENCE from the field names.
- The engine honours alignment 1: it copies through Vulkan buffer-image copies, which require texel alignment only
  (Specs VulkanOn12.md:165). The API's own footprint alignments, `D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT` 512 and
  `D3D12_TEXTURE_DATA_PITCH_ALIGNMENT` 256 (Specs ResourceHeaps.md:467-482, H:18990-18991), are stricter and are
  relaxed only through 1078.
- cosumd12 refuses COPY_SRC and COPY_DST with E_NOTIMPL. engine-ddi answers them as COMBINED, since the engine has
  one copy path for every queue type.
- ROW_MAJOR textures stay unsupported (1060). If a runtime needs them, the way forward is ROW_MAJOR support in the
  engine, not another constant.

### Shader model

engine-ddi asks the engine's SHADER_MODEL with 6_9 and lists in 1012 every release model from 5_1 up to the lowest
of the engine's answer, the shell's ceiling and 6_9. 6_9 needs the tier 1.2 switch and a negotiated 0094
("Raytracing tier 1.2" below).
The suffix of a DDI value (6_7 release 0093, 6_8 release 0108, 6_9 release 0118) names the DDI build that defined
it. It is not a build the driver must negotiate. Fact M840 reads four runtime cores:

| Runtime core | 6_7 and 6_8 release values | What an application saw from the 0092 shell |
|---|---|---|
| 10.0.22621.5415 (unit A's System32) | maps both to 5_1 | at most 6_6 |
| 10.0.26100.9278, Agility 1.615.1 | maps both, with no check of the negotiated build | up to 6_8, and 26100 also asks 1091 at 6_8 |
| Agility 1.619.4 (The Witcher 3 5.0) | no public symbols, reports 6_9 for another vendor | up to 6_8 (inference) |

1091 is answered at either negotiated build, because runtime 26100 asks it of any driver that reports 6_8.
1079 (OPTIONS_0093: AdvancedTextureOps, WriteableMSAATextures) is asked only of a driver that negotiated 0093 or
later. It reports both FALSE (table above). The engine's OPTIONS14 values appear in the QueryAdapterCaps log line
only.

```cpp
HRESULT engine_ddi::set_shader_model_ceiling(engine_ddi::AdapterCaps* caps, D3D_SHADER_MODEL ceiling) noexcept;
```

The call lowers the ceiling (default 6_10) before the first GetCaps. It never raises the list above the engine's
answer. E_INVALIDARG for NULL caps or a model outside 5_1 to 6_10. The shell calls it for the setting
`ShaderModelLimit` and for its two older names (`shader-model-limit.h`).

No application can make a program above the reported model. Thus a feature whose programs need more is not reported
below its model, also when the engine has it. The runtime demands most of these rows itself: `D3D12Core.dll` refuses the
device when a feature is reported below its model.

| Feature | From model |
|---|---|
| Wave operations, 64-bit integer operations | 6_0 |
| Barycentrics, view instancing | 6_1 |
| Native 16-bit operations | 6_2 |
| Variable shading rate tier 2 | 6_4 |
| Raytracing tier 1.1, mesh shaders, sampler feedback, feature level 12_2 | 6_5 |
| 64-bit atomics, derivatives in mesh and amplification programs | 6_6 |
| Work graphs, `SampleCmpGradient` and `SampleCmpBias`, extended command information | 6_8 |
| Raytracing tier 1.2 | 6_9 |

Variable shading rate tier 1 stays at each model. A command list sets it, and no program takes part.

### Raytracing tier 1.2

Raytracing tier 1.2 adds opacity micromaps and needs shader model 6.9 (DirectX-Specs `d3d/Raytracing.md`, "Opacity
micromaps"). engine-ddi has it in two halves. Both are OFF in the library. The shell turns both on
(adapter-caps.cpp and device-engine.cpp). Only a lab build has an off switch, the experiment
`raytracing-tier12-off`. A release build drops the name (ddi-trace.h `kD3D12Switches`, class Lab).

```cpp
HRESULT engine_ddi::set_raytracing_tier12_reporting(engine_ddi::AdapterCaps* caps, bool report) noexcept;
HRESULT engine_ddi::set_raytracing_tier12_commands(engine_ddi::DeviceContext* context, bool on) noexcept;
```

The build uses the WDK and SDK 10.0.26100 headers, which have no opacity micromap item and no 6.9 release value.
`raytracing-tier12.h` has the values and layouts that engine-ddi uses, with line references to the WDK 28000
`d3d12umddi.h` and the Agility SDK 1.619 `d3d12.h`. A build with either of these headers checks each item against it
(static_asserts at the end of the file). The DDI and the API have the same values and layouts for all of them, on
x64 and on x86.

Caps (`set_raytracing_tier12_reporting`):
- The engine's SHADER_MODEL is asked with 6_9, and the ceiling is 6_9. With the switch off, 1012 ends at 6_8 at most.
- With the switch on, 1012 lists 6_9 (the release value 0x00060095, `6_9_RELEASE_0118`) when the engine answers 6_9
  and its OPTIONS1 WaveOps and Int64ShaderOps and its OPTIONS4 Native16BitShaderOpsSupported are all TRUE.
- 1006 reports RaytracingTier 1_2 when, in addition, the engine's OPTIONS5 tier is 1_2 and raytracing reporting is
  on (`set_raytracing_tier_reporting`). Else 1_1, as in the 1006 row above.
- Both only at a negotiated build of 0094 (`kTier12DdiVersion` in caps.cpp). At 0092 and 0093, 1012 ends at 6_8 and
  1006 reports 1_1 at most. A runtime that negotiates less than 0094 does not know the tier (the 22621 core, list
  below), and a tier 1_2 that it copies to the application names pipelines that the runtime refuses.
- The engine reports 1_2 only when its Vulkan device has VK_EXT_opacity_micromap and SER (vkd3d-proton device.c,
  `d3d12_device_determine_ray_tracing_tier`). Its 6_9 needs maintenance9, long vectors and SER
  (`d3d12_device_caps_init_shader_model`).

This is a deviation of the same class as 6_8 at 0094: the shell reports values of later DDI builds (0110 and 0118)
while it negotiates 0094. The runtimes read for it check neither (list below). A later runtime or an HLK test can.

Slots (`set_raytracing_tier12_commands`), when the switch is on and the engine device's OPTIONS5 tier is 1_2:
- D108 and L60 take an opacity micromap array (structure type 2) and OMM_TRIANGLES geometry (geometry type 2), and
  the build flags ALLOW_OMM_UPDATE (0x40) and ALLOW_DISABLE_OMMS (0x80). The DDI 0110 structures have the API's
  members at the API's offsets, so they reach the engine in place.
- An OMM_TRIANGLES geometry must have both pTriangles and pOmmLinkage: the engine reads both without a check
  (`libs/vkd3d/opacity_micromap.c`). An array must have its description, a histogram for a nonzero count, and in
  every histogram entry a format OC1_2_STATE or OC1_4_STATE and a subdivision level from 0 to 12.
- ALLOW_DATA_ACCESS (0x100) is admitted on a bottom level acceleration structure and refused on a top level and on
  an opacity micromap array. The engine translates it to the Vulkan data access bit. The section "Agility SDK 1.621
  and shader model 6.10" below carries the source of the value and of the rule.
- With deferred replay on, a build's inputs are one deep copy (replay.h, `BuildInputs`): the geometry descriptions,
  the triangles and the linkage of each OMM_TRIANGLES geometry, the array description and its histogram.
- L62 takes SERIALIZE and DESERIALIZE (the engine's `vkd3d_acceleration_structure_copy`), and D109
  CheckDriverMatchingIdentifier forwards to the engine's `ID3D12Device5::CheckDriverMatchingIdentifier` (the Vulkan
  driver UUID and `vkGetDeviceAccelerationStructureCompatibilityKHR`). The tools visualization copy stays E_NOTIMPL.
- L61 is unchanged. A source that is an opacity micromap array goes to the engine as an address, like any other.
- D106 admits the pipeline flag ALLOW_OPACITY_MICROMAPS (0x400) in RAYTRACING_PIPELINE_CONFIG1. The state object
  flag 0x800 stays refused.

With the switch off, or with an engine below 1_2, the slots are as at tier 1.1. They refuse the opacity micromap
array, OMM_TRIANGLES geometry, SERIALIZE and DESERIALIZE, and ALLOW_OPACITY_MICROMAPS, and D109 answers UNRECOGNIZED.
The opacity micromap build flags are not checked in that state: ALLOW_OMM_UPDATE and ALLOW_DISABLE_OMMS (0x40 and
0x80) reach the engine as before tier 1.2. The ALLOW_DATA_ACCESS check is not part of the switch. It refuses that
flag on anything but a bottom level in every state (`valid_inputs` in commands.cpp).

What the runtime does, read on the development PC from the disassembly of the D3D12 cores of Agility 1.619.6 and
1.721.3 and of the inbox cores 10.0.26100.9549 and 10.0.22621.5415:
- The runtime copies the driver's 1006 RaytracingTier to OPTIONS5 with no check of the negotiated version or of the
  shader model.
- The build, postbuild and copy command-list calls reach the driver unchanged. The runtime translates no opacity
  micromap input.
- The runtime admits ALLOW_OPACITY_MICROMAPS only when the driver reports tier 1_2, in a pipeline config subobject
  and in a subobject of a DXIL library alike.
- The inbox core 10.0.22621.5415 (Windows 11 22H2 and 23H2, D3D12SDKVersion 602) knows the DDI builds up to 0092
  only, so it negotiates 0092 with this shell. Its RAYTRACING_PIPELINE_CONFIG1 check
  (`StateObjectInfo::CStateObjectInfo::AddRaytracingPipelineConfig`, public symbols) admits the flags 0x100 and 0x200
  only, at every tier: it refuses ALLOW_OPACITY_MICROMAPS before the driver is called, and CreateStateObject fails
  with E_INVALIDARG. It copies the 1006 tier unchanged, which is why the shell reports 1_2 only from 0094 on.
  The inbox core 10.0.26100.9549 (D3D12SDKVersion 616) knows the builds up to 0118 and has the 1_2 flag check.
- The runtime asks 1095 (OPTIONS_0118) only of a driver that negotiated 0118 or later, so a 0094 shell is never asked
  it, and an application reads ShaderExecutionReorderingActuallyReorders FALSE. The inbox core 10.0.26100.9549 never
  asks 1095.
- The Agility 1.619.6 core does not report 6_9 from a 0094 driver: MEASURED on unit A, HighestShaderModel 0x68
  with 1012 ending at 6_9. Its disassembly lowers the highest model to 6_8 unless the negotiated build is 0120 or
  later. It keeps the index of the negotiated build in its own build list. This one comparison is the only one at
  the index of 0120. The core checks the index at 18 points: the OPTIONS layout size that it asks at 16 builds, and two caps
  types that it asks only from their builds on. No public header
  defines 0120: the d3d12umddi.h of WDK 10.0.28000.2526 ends at 0119.
- A shell built with the WDK 10.0.28000 header offers 0120 first, in both flavours (`kDdiBuild0120` in ddi-ladder.h,
  the 0119 layouts). With the 26100 header it offers 0094 to 0092. caps-test checks 6_9 and 1_2 at 0120 and the
  refusal of a later build. adapter-test checks the order of the version list.

The shader container checks only the major version of a DXIL program (shader-container.cpp, `CheckDxilProgram`), so
a 6.9 program passes it like any other 6.x program.

Development PC witness:
- caps-test.exe `test_raytracing_tier12`: the switch off and on, 1_2 and 6_9 at 0094 and 1_1 and 6_8 at 0092 and
  0093, each missing condition, the ceiling, and raytracing reporting off.
- replay-test.exe section 11: with the switch off, the six tier 1.2 calls are refused, and an AABB bottom level and
  a top level build reach the engine. With it on, the engine gets the same eight calls with the policy off and on,
  after the sources are garbled: every build goes through the deep copy of its inputs. The refusals that stay are
  refused.
- replay-test.exe section 12: `set_raytracing_tier12_commands` on a context with a device, from the engine's OPTIONS5
  (tier 1_2, tier 1_1, a failed query, the switch off without a query). Off and on: D108 with OMM inputs and with
  the OMM build flags, D109, and D106 with ALLOW_OPACITY_MICROMAPS in a pipeline configuration.
- raytracing-tier12-header-test.exe (build-engine-ddi.ps1, step 1, x64 and x86): the checks at the end of
  raytracing-tier12.h, compiled against d3d12.h of Agility SDK 1.619.6 and d3d12umddi.h of WDK 10.0.28000.

Not yet measured on unit A.

### Agility SDK 1.621 and shader model 6.10

`sm610-agility621.h` holds the values and payload layouts of Agility SDK 1.621 and shader model 6.10. The build
defaults to the WDK 10.0.28000 and Agility 1.619.6 headers, which stop at shader model 6.9 (`0x00060095`) and
declare none of the caps IDs, the feature number or the table type below. This section records where each value
comes from, in the form of the "Raytracing tier 1.2" section above.

The binary and the header of the analysis are the retail Agility SDK package of the workspace,
`toolchain\nuget\microsoft.direct3d.d3d12.1.621.0\build\native`:

| File of that directory | Version | SHA-256 |
| --- | --- | --- |
| `bin\x64\D3D12Core.dll` | 1.621.0.0.20261130.2 | `156098A8827828F378FC62D1A148B44CD062429E7DEC14F109540F7B5B2048DF` |
| `bin\x64\D3D12Core.pdb` | the matching symbols | `1F1AE5E930BB9CD478BFAF98DA5D4BC9C3AB8064FB48C91058CECBAC92B8A33A` |
| `include\d3d12.h` | Agility SDK 1.621.0 | `639CA5F21E0F12E3EC8F38DA7DA33E3AF24DBAB288B7270AA72DFAF695544ACA` |

#### The values that the API header gives, and that the build checks

With `D3D12_SDK_VERSION >= 621` on the include path, the static_assert block at the end of `sm610-agility621.h`
compares these values with that header, and `sm610-agility621-header-test.cpp` compiles exactly that way
(build-engine-ddi.ps1, step 1, with the 1.621 include directory and the WDK `d3d12umddi.h`, for the architecture
of the build). The values and their place in the header:

- The API feature numbers 72, 74, 77, 78, 80 and 81 (`:2780-2787`).
- `D3D_SHADER_MODEL_6_10 = 0x6a` (`:3010`), which is the API value and not the DDI release value below.
- The group shared memory minima 32768, 32768 and 28672 bytes (`:969`, `:813`, `:1320`).
- The linear algebra tiers 0 and 0x10 (`:42660-42661`).
- The DebugBreak bits: the pipeline state flags 0x20 and 0x40 (`:2591-2592`) and the state object flags 0x80 and
  0x100 (`:15437-15438`). All four are in the retail API enumerations.
- The layout, size and member offsets of five payloads against the public structs: VariableGroupSharedLimits (12
  bytes), DebugBreak (12), UavOfDepthStencil (8), LinearAlgebraSupport (4) and the operation enumeration header of
  1114 (16 bytes on x64, 12 on x86, because its third member is a pointer). The build compares these with `sizeof`
  and `offsetof` of the retail structs, so the five layouts are a header fact for the architecture of the build.

The query forms payload (24 bytes) has no public struct to compare with. Its size and its six fields come from the
binary read below.

#### The values that only the binary gives, with the read written up here

The read is of `D3D12Core.dll` of the table above and of the public symbols of its matching `D3D12Core.pdb`. It is
a static reading of those bytes and not a measurement. The method of each value below is the same: a scan of the
executable sections for the instruction form of the value, the symbol of the containing function from the PDB, and
a disassembly of the instructions around it. Nothing was run, and no device was opened.

- Extended feature 15 (`LINEAR_ALGEBRA`), accepted on every DDI build from 0115 up, for the feature versions 2 to
  5. Version 5 is the target of the shell, because at that version the payloads are byte for byte the public
  structs of the retail `d3d12.h`.
- Table type 29 (`0x1d`), two function slots, 16 bytes in the x64 core:
  `pfnGetLinearAlgebraMatrixConversionDestinationInfo` at `+0x00` and `pfnConvertLinearAlgebraMatrix` at `+0x08`.
- The payload of each cap at version 5: `0x456` (1110) 4 bytes, one UINT32 tier. `0x45b` (1115) 24 bytes, six
  UINT32 bitmasks (MatrixConstruction, WaveMatrixMultiply, ThreadGroupMatrixMultiply, ThreadVectorMatrixMultiply,
  ThreadOuterProduct, AtomicAccumulateStore), each 0 (none), 1 (granular), 2 (enumeration) or 3 (both), where a
  value of 4 or more is a driver error. `0x45a` (1114) a header of operation type, entry count and entry pointer,
  16 bytes in the x64 core, with the entry sizes 36, 36, 48, 20, 8 and 12 bytes for the operation types 0 to 5.
  That header holds a pointer, so its size follows the architecture. The public payload of feature 80,
  `D3D12_FEATURE_DATA_LINEAR_ALGEBRA_OPERATION_ENUMERATION` (`d3d12.h:42868`), has the same three members and gives
  12 bytes on x86, which is a header fact and not a read of `bin\win32`. `kLinearAlgebraOperationEnumHeaderSize` is
  `sizeof` of our structure of the same three members, and the build compares that structure with the public one.
  Table type 29 is two function slots, so it is 16 bytes on x64 and 8 on x86 for the same reason. `0x457` (1111)
  40 bytes at feature version 5, asked only where the query form of the operation has the granular bit.
- The barrier sync bit `0x20000000`, which the core admits on DIRECT and COMPUTE and refuses on COPY and the video
  queues. The value is the API bit `D3D12_BARRIER_SYNC_CONVERT_LINEAR_ALGEBRA_MATRIX` of `d3d12.h:23758`. The name
  `D3D12DDI_BARRIER_SYNC_CONVERT_LINEAR_ALGEBRA_MATRIX` that the shell uses for the DDI side is ours: no header and
  no symbol of the PDB carries it.

The negotiated DDI build is one byte of the device data, at `+0x08` of `VersionedDeviceData`. That byte is an
index into the version table of the core and not the build number. Each entry of that table is 32 bytes: the index
at `+0x00`, the interface version `0x000C0050` at `+0x04`, the build number at `+0x08` and the pointer to the name
string at `+0x18`. The field at `+0x08` is the build number from entry 0090 up. The entries of 0080 to 0089
(indexes `0x2A` to `0x31`) hold a small ordinal there instead. Every entry this section cites is above 0090. The
entries give index `0x4B` for build 0115 (`0x180393D80`), `0x4F` for 0119, `0x50` for 0120
(`0x180393E20`) and `0x51` for 0122 (`0x180393E40`). Build 0121 is absent from the table, and that is why the two
indexes `0x50` and `0x51` are next to each other. The names are the string table at `0x18037E030` and up, with
`D3D12DDI_BUILD_VERSION_0120` at `0x18037F388` and `D3D12DDI_BUILD_VERSION_0122` at `0x18037F3C0`. A second place
gives build 0122 for index `0x51` on its own: the check of the answer of caps type `0x451`, which is gated on index
`0x51` at `0x180051BE0`, names `D3D12DDI_D3D12_OPTIONS_0122::Max1DDispatchSize` in its message (`0x180404480`,
used at `0x180051C1D`). That check runs after a successful query and is not a refusal.

The caps types, each with the function, the instruction that carries the type number and the gate:

| Caps type | Payload | Floor | Function and instructions |
| --- | --- | --- | --- |
| `0x450` (1104) | 12 bytes | index `0x51` (0122) | `VersionedDeviceData::GetOptionsVGSM` (`0x1801D30EC`). Gate `cmpb 0x51, 0x08(rcx)` at `0x1801D30F7`, size in `r9d` at `0x1801D3119`, type in `ecx` at `0x1801D312E`, call at `0x1801D3135`. Below the gate it writes the three minima 32768, 32768 and 28672 to `+0x124`, `+0x128` and `+0x12C` (`0x1801D313F`). These are the group shared memory minima of the API header. A query that failed reaches the same three writes, because the `jns` at `0x1801D313D` falls through to them. |
| `0x452` (1106) | 12 bytes | index `0x51` (0122) | `CDevice::LLOCompleteLayerConstruction` (`0x180051384`). Gate at `0x180051C6C`, size at `0x180051C7F`, type at `0x180051C88`, call at `0x180051C94`. The message of the refusal path names the type, `GetCaps (D3D12DDICAPS_TYPE_DEBUG_BREAK)` (`0x1804044D8`, taken at `0x180051CA6`). |
| `0x454` (1108) | 8 bytes | index `0x51` (0122) | The same function. Gate at `0x180051B98`, size at `0x180051BAB`, type at `0x180051BB6`, call at `0x180051BBE`. |
| `0x456` (1110) | 4 bytes | index `0x4B` (0115) | The same function. Gate at `0x1800519C0`, size at `0x1800519D3`, type at `0x1800519DE`, call at `0x1800519E6`. The answer handling follows at `0x1800519EC` to `0x180051A11`. A failed query leaves the tier at zero. A tier above `0x10` is clamped to `0x10`, and a value below zero gets a warning. |
| `0x45B` (1115) | 24 bytes | the 0115 structures | `VersionedDeviceData::GetLinalgQueryFormsAndEnumeration` (`0x1801D27C4`), type at `0x1801D2903`. The message of the refusal path names `D3D12DDICAPS_TYPE_LINEAR_ALGEBRA_QUERY_FORMS` (`0x180403DB0`). |
| `0x457` (1111) | 48 bytes at feature versions 3 and 4, 40 bytes from version 5 | the 0115 structures | `VersionedDeviceData::QueryLinearAlgebraOperationSupport`. The size follows the feature version, which the function has in `r8d`. Version 5 and up: type at `0x1801D2D62`, size in `r9d` at `0x1801D2D4C`, `cmp r8d, 5` at `0x1801D2D2D`. Version 4: type at `0x1801D2E3E`, size `0x30` at `0x1801D2E31`, `cmp r8d, 4` at `0x1801D2D9F`. Version 3: type at `0x1801D2FFF`, size `0x30` at `0x1801D2FF2`, `cmp r8d, 3` at `0x1801D2FD0`. Below version 3 the function answers `0x887A0004`. |
| `0x45A` (1114) | 16 byte header on x64, 12 on x86 | the 0115 structures | Seven instances of the template `FetchLinalgEnumeration` hold the type. Each holds it at two places, 14 in all, from `0x1801D337B` to `0x1801D39FE`. Six instances are of the entry types of feature version 2. These are matrix construction, wave matrix multiply, threadgroup matrix multiply, thread vector matrix multiply, thread outer product and atomic accumulate store. The seventh is the matrix construction of version 3, and it is the instance at `0x1801D337B`. |

The build 0115 of the linear algebra types is in the type names of the PDB, which carry that build. Of those names
the public symbols give one query forms payload, `D3D12DDI_LINEAR_ALGEBRA_QUERY_FORMS_0115_2`, and no `_0115_3`
of it. They give six enumeration entry types at `_0115_2`, which are matrix construction, wave matrix multiply,
threadgroup matrix multiply, thread vector matrix multiply, thread outer product and atomic accumulate store. One
of the six has a second version, `D3D12DDI_LINEAR_ALGEBRA_MATRIX_CONSTRUCTION_ENUMERATION_ENTRY_0115_3`. The `_2`
and `_3` are the feature versions, and `GetLinalgQueryFormsAndEnumeration` selects between the two on the version
it is given.

The shader model: `VersionedDeviceData::GetD3D12ShaderModel` (`0x1801D1664`) asks caps type 1012 (`0x3F4`, which
its own message names `D3D12DDICAPS_TYPE_0011_SHADER_MODELS`) and compares each value of the answer with its list
of release values. That list is the 48 byte constant from `0x1804320D0` to `0x1804320FF`, which the function
copies to the stack in three parts of 16 bytes. The stored order is three groups of four, each group falling:
`0x00060025`, `0x00060015`, `0x00060005` and `0x00050015`, then `0x00060065` down to `0x00060035`, then
`0x000600A5`, `0x00060095`, `0x00060085` and `0x00060075` in the last 16 bytes from `0x1804320F0`. The function
maps `0x000600A0` or `0x000600A5` to the API value `0x6A`, and it holds the maximum at `0x00060085` (shader model
6.8) when the negotiated index is below `0x50`. The release value `0x000600A5` therefore needs index `0x50`, which
the version table above gives as build 0120. The preview value `0x000600A0` has its own bit in the mask that the
function returns, but it is not in the release list.

A wrong floor costs a capability and not an answer: a runtime that asks one of these types at an earlier
negotiated build gets E_INVALIDARG from the shell, which reads as a missing capability.

One caps type of the 1.621 core has no answer in the shell: `0x451` (1105,
`D3D12DDI_D3D12_OPTIONS_0122`, 12 bytes), which the core asks at index `0x51`, the build the shell negotiates. On a
refusal the core writes `0xFFFF`, `0xFFFF` and 0 itself (`0x180051C4F` to `0x180051C56`), so the refusal costs
the shell nothing today.

#### The values that rest on a reading with no write-up

One group of values of the header is not in the records: the DebugBreak bit values on the DDI side. The API values
are a header fact above. The core asks a driver for its DebugBreak support with caps type `0x452`, but this read
did not find the place where the runtime puts the API flags of a pipeline state or of a state object into the DDI
argument. The shell therefore takes the DDI bit values from the API values, which is an assumption. The comment at
the DebugBreak constants of `sm610-agility621.h` says the same. The argument of
`CDevice::VersionedCreatePipelineState` (`0x18010D4A0`) keeps its `D3D12DDIARG_CREATE_PIPELINE_STATE_0119` type in
1.621. The one direct call to that function is at `0x1801078B3`, inside `CPipelineState::FinalConstruct`
(`0x180106DA0`). Calls through a pointer were not followed, and the flag handling of that function was not read.

`ALLOW_DATA_ACCESS` has a different source again. It is not in the retail API header at all. It is the DDI value
`D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_DATA_ACCESS_0110 = 0x100` of WDK 10.0.28000
`d3d12umddi.h:8098`. The shell admits it on a bottom level acceleration structure only, in every state of the
raytracing tier 1.2 switch (commands.cpp, `valid_inputs`). That rule comes from the Vulkan bit the engine
translates it to, `VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_DATA_ACCESS_BIT_KHR` (acceleration_structure.c), which is
the read of the triangle positions of a bottom level. It does not come from a core analysis.

#### Not measured on unit A

Before a tester release carries an engine that answers 6_10, the lab has to check what the retail runtimes do with
`0x000600A5` at DDI 0120 and later: Agility 1.619, Agility 1.621 and the system runtime of the unit. Every value
of this section is a static reading of a binary or a header.

The clamp of the 1.621 core cuts `0x00060095` as well, so with that core a negotiated index below `0x50` gives at
most shader model 6.8 and not 6.9. The shell's own list is not the same: `listed_shader_model` (caps.cpp) clamps
to 6_9 below DDI 0120 and to 6_8 below 0094, so between those two builds the core is the stricter of the two. A
lab check of a runtime that negotiates an earlier build is the one check that can find what this costs.

### Memory architecture policy

Whether GPU accesses to system memory are I/O coherent is decided by the host and the kernel driver (its PTE
cache bits and its mappings), not by the engine. The shell may also know better than the engine's memory-type scan
whether the adapter is UMA or cache coherent. `set_memory_architecture_policy` (engine-ddi.h) lets the shell state
each field of 1002 separately: `PolicyBool` Default, False or True for UMA, CacheCoherent and IOCoherent, and
`PolicyTier` {set 0, value 0} for Default or {set 1, value} for either serialization tier. `MemoryArchitecturePolicy`
is 32 bytes and starts with `size`. A policy with `size` set and every other byte zero is all Default. Only 1002
changes. Every other type, and 1002 without a call or with an all-Default policy, stays byte for byte as it was.
Call it after `query_adapter_caps` and before the first GetCaps. It writes `caps`, so never concurrently with
`build_caps`. A later call replaces the whole policy. E_INVALIDARG keeps the policy held before: a null argument,
a `size` other than 32, a PolicyBool or `set` outside the values above, a Default tier with a non-zero value, a
tier the 0092 header does not define (heap tier above 1, H:6793-6797, or resource tier above 2, H:6799-6804), or a
contradiction below.

Sources: H is `d3d12umddi.h` (WDK 10.0.26100). DDI-ref is `ref\windows-driver-docs-ddi` (@7515063c,
`wdk-ddi-src/content/d3d12umddi/`) and its merged copy `ref\ddi-display\d3d12umddi.md`. Specs is
`ref\DirectX-Specs\d3d` (@5a4139be). API-ref is `ref\sdk-api-docs\sdk-api-src\content\d3d12` (@a4fd3f7e). Guides
is `ref\windows-driver-docs\windows-driver-docs-pr\display` (@110f60ea). win32-docs is `ref\win32-docs\desktop-src`
(@e103fa4e). Engine sources are the vkd3d-proton fork at the commit engine-abi.json pins.

| Field | Meaning | Source |
|---|---|---|
| UMA | the GPU uses the same physical memory as the CPU. The runtime then requests no `_L1` pool | DDI-ref d3d12umddi.md:41637-41639. Specs ResourceHeaps.md:609, :915 |
| CacheCoherent | cache-coherent UMA, "a special type of GPU UMA design" with CPU and GPU caches integrated. The runtime then maps UPLOAD heaps write-back | DDI-ref d3d12umddi.md:41645-41647. Specs ResourceHeaps.md:611, D3D12GPUUploadHeaps.md:81-88. API-ref ns-d3d12-d3d12_feature_data_architecture1.md:74-77 (the API field is CacheCoherentUMA) |
| IOCoherent | GPU accesses to cacheable system memory are coherent with the CPU caches. Without it the runtime invalidates and flushes CPU caches itself around CPU access | DDI-ref d3d12umddi.md:41641-41643. Specs ResourceHeaps.md:728, :1041, :1043. Guides allocation-usage-tracking.md:53-62. The kernel-side cap is `CacheCoherentMemorySupported`, ddi-display\d3dkmddi.md:22240-22242 |
| HeapSerializationTier | 0: no hardware support for heap serialization. 1: textures stay observable in their swizzle through overlapping resources (API TIER_10) | H:6793-6797. DDI-ref ne-d3d12umddi-d3d12ddi_heap_serialization_tier_0041.md:44, :48. API-ref ne-d3d12-d3d12_heap_serialization_tier.md |
| ResourceSerializationTier | 0: "reserved and cannot be used in current designs". 1: stateless copies. 2: hardware support for heap serialization | H:6799-6804. DDI-ref ne-d3d12umddi-d3d12ddi_resource_serialization_tier_0041.md:44, :48, :52 |

Refused contradictions. They are judged on the resulting 1002 answer, every Default resolved against the engine's
answers, so a policy that sets one field can be refused because of an engine answer it keeps:

1. CacheCoherent TRUE with UMA FALSE. Specs ResourceHeaps.md:611: "`CacheCoherentUMA` is a special type of GPU UMA
   design". The runtime's heap conversions (Specs D3D12GPUUploadHeaps.md:55, :70, :81) know CacheCoherentUMA only
   under UMA TRUE.
2. HeapSerializationTier 1 with ResourceSerializationTier other than 2. DDI-ref
   ne-d3d12umddi-d3d12ddi_heap_serialization_tier_0041.md:48: "The Driver verifier will ensure resource
   serialization tier 2 in addition to heap serialization tier 1."

Accepted, because no header or specification sentence calls them contradictory:

- IOCoherent TRUE with UMA FALSE. I/O coherence is stated for GPUs in general, discrete ones included: "On x86/x64
  today, all GPUs must support I/O coherency over PCIe" (Guides allocation-usage-tracking.md:55). Specs
  ResourceHeaps.md:728 and :1041 set no UMA condition, and the kernel cap is separate from any UMA notion.
- IOCoherent FALSE with CacheCoherent TRUE: the runtime then does the cache maintenance (ResourceHeaps.md:1041).
- An explicit ResourceSerializationTier 0: the header defines it (H:6801), and it is today's answer without a policy.

Open points, unchanged here: 1002 without a policy answers ResourceSerializationTier 0, which DDI-ref calls
reserved. Also, an engine at API heap serialization tier 10 would give heap tier 1 with resource tier 0 (rule 2).
The pinned engine answers heap serialization tier 0 unconditionally (vkd3d-proton fork `libs/vkd3d/device.c`,
D3D12_FEATURE_SERIALIZATION), so only the first applies. Which resource tier engine-ddi can claim is for the
engine owners to decide.

**The runtime's view and the engine's.** The runtime answers CheckFeatureSupport(ARCHITECTURE, ARCHITECTURE1) and
SERIALIZATION from 1002 (INFERENCE: 1002 is the only DDI source of these fields), and it turns an application's
heap type into a CPU page property and memory pool from the same view (Specs D3D12GPUUploadHeaps.md:55-90, API-ref
nf-d3d12-id3d12device-getcustomheapproperties(uint_d3d12_heap_type).md:79, :105, :131. "will not request `_L1` on
UMA designs", ResourceHeaps.md:915). DEFAULT stays NOT_AVAILABLE under every combination. UMA only moves its pool
from L1 to L0, and CacheCoherent turns UPLOAD from WRITE_COMBINE into WRITE_BACK. engine-ddi hands both values of
`D3D12DDIARG_CREATEHEAP_0001` to the engine as a CUSTOM heap (`heap_desc_of`, resources.cpp). The engine chooses
Vulkan memory from the CPU page property alone (`vkd3d_select_memory_flags`, `libs/vkd3d/memory.c`: WRITE_BACK
host-visible and host-cached, WRITE_COMBINE host-visible and host-coherent, NOT_AVAILABLE device-local), not from
its own UMA answer. That answer (`d3d12_device_is_uma`, `libs/vkd3d/device.c`: every memory type that is not lazily
allocated is host-visible) reaches this path in one place: `d3d12_device_validate_custom_heap_type`
(`libs/vkd3d/heap.c`) refuses pool L1 on a device it considers UMA. Per override:

- UMA TRUE over an engine answer FALSE: the runtime asks for L0 only. The engine takes every L0 heap. Accurate.
  Applications may put more textures in CPU-visible CUSTOM heaps (win32-docs direct3d12/default-texture-mapping.md:30).
  The shell admits committed textures on a CPU-visible L0 heap that allows buffers, and engine ABI 1.12 (V16, BD-430)
  places them in the heap's memory and reports their tiling through `QueryImageSurface`.
- UMA FALSE over an engine answer TRUE: the runtime asks for DEFAULT heaps in L1 and the engine refuses every one
  with E_INVALIDARG. A loud failure, not silent corruption, but it breaks the device: not a usable combination
  without the engine change below.
- CacheCoherent TRUE over an engine answer FALSE: UPLOAD heaps arrive WRITE_BACK and get host-cached memory, the
  kind READBACK heaps get in every configuration already. Accurate on the same terms as READBACK.
- IOCoherent, either way: the engine has no counterpart and needs none. The field changes only whether the runtime
  does CPU cache maintenance (ResourceHeaps.md:1041). TRUE is accurate exactly when the kernel driver's mappings of
  system memory are cached and coherent for the GPU, which is the shell's premise for setting it.
- Serialization tiers: lowering a tier below the engine's is safe. Raising one claims a behaviour the engine has not
  claimed, which the runtime and applications may rely on.
- The engine's own allocations (descriptor heaps, internal buffers) follow its own view. The runtime never sees them.

Engine ABI addition, needed only for UMA FALSE over an engine that considers itself UMA (not implemented): a host
memory architecture field in `BC250_VKD3D_DEVICE_CREATE_INFO` (ABI 1.3), for example `UINT32 HostMemoryArchitecture`
with a valid bit and a value bit each for UMA and cache-coherent UMA, that `d3d12_device_is_uma` returns in place
of its memory-type scan when valid. It would then govern the engine's ARCHITECTURE and ARCHITECTURE1 answers,
GetCustomHeapProperties and the L1 check of `d3d12_device_validate_custom_heap_type` alike. The shell fills it from
the same policy it gives `set_memory_architecture_policy`, in the one create info that goes to QueryAdapterCaps and
CreateDevice (V11). IOCoherent and the serialization tiers need no engine field. An engine-ddi-only alternative
without an ABI change would be to pass NOT_AVAILABLE L1 heaps to the engine as L0.

## Failures a create or an open DDI may report

`windows-driver-docs` display `handling-errors.md` puts every creation function of a user-mode display driver in
the AllowOutOfMemory category: the runtime admits `E_OUTOFMEMORY` and `D3DDDIERR_DEVICEREMOVED` and treats any
other failure as critical, which costs the application its device and sets the removed reason to
`DXGI_ERROR_DRIVER_INTERNAL_ERROR`. Measured twice on this stack: `E_NOTIMPL` out of
`pfnCreateCommandSignature` (above) and, in all 13 shared-resource cells of `tools/win/capture-share`,
`pfnCreateHeapAndResource` and `pfnOpenHeapAndResource` of a shared resource (BD-075, hr `0x887A0005`, removed
reason `0x887A0020`). That the D3D12 runtime follows the same rule as D3D10/11 stays an INFERENCE from that
document plus those two measurements.

`engine_ddi::admitted_create_failure` (engine-ddi.h) is therefore the last step of this module's
`pfnCreateHeapAndResource` and `pfnOpenHeapAndResource`: whatever the refusal decided inside the driver, the slot
reports `E_OUTOFMEMORY`, and the `log_refusal` line of the same call carries the real HRESULT, the heap and
resource description and, for a refusal the shell took, the admission check that took it (`heap-import.h`,
`ImportReport::refusal`). A lost device is the one other admitted answer, and it leaves under the name the runtime
admits: the clamp turns `DXGI_ERROR_DEVICE_REMOVED`, `_RESET` and `_HUNG` - the names the API gives the
application, which this module uses for a lost context and for `VK_ERROR_DEVICE_LOST` - into
`D3DDDIERR_DEVICEREMOVED`.

Two more layers sit above this one and refuse on their own, so each clamps its own refusals:

- the shell's wrapper of `pfnCreateHeapAndResource` (`native-tables.cpp`), because the owner scope around that
  slot can refuse as well.
- the DDI thunk (`ddi-entry.h`), which is what the runtime actually calls. It answers `E_INVALIDARG` for a device
  handle that resolves to nothing, `E_UNEXPECTED` for a scope it could not enter (engine teardown, a nested entry)
  or a missing original, and `E_FAIL` for an exception that is not `bad_alloc` - all of them refusals of a create
  DDI as far as the runtime can tell. `CoreBinding::allow_out_of_memory` names the four slots of this category
  (the two above, `pfnCreateStateObject` and `pfnAddToStateObject`), and
  `native12::ddi_admitted_create_failure` is the same rule. `native-tables.cpp` `static_assert`s that the two
  copies answer alike.

The two state object slots clamp in this module as well (state-objects.cpp, `create_record`), since The Ascent
(lab trial 465) lost its device on a refused CreateStateObject. Other create slots are not covered yet. The
shared-resource plan in `docs/d3d12-shared-resources.md` names the audit.

## Device

- FillDDITable: `fill_device_core` and `fill_command_list` (table 0 graphics, 1 compute) first, then the shell's
  own slots over the 18 core slots engine-ddi leaves NULL, and the shell's `pfnPresent`.
  `D3D12DDI_TABLE_TYPE_0043_RENDER_PASS` (H:2507) goes to `fill_render_pass`. The shell asks for it only while the
  adapter's own RenderPassTier is above NOT_SUPPORTED (`adapter_render_pass_supported`). Below that the table
  returns E_NOTIMPL and the runtime emulates render passes. OPEN: the table is also an extended feature
  (`D3D12DDI_FEATURE_0043_RENDER_PASS`, H:4069), which the shell's extended-feature table (`kExtendedFeatures`,
  `extended-features.cpp`) does not offer yet.
- CreateDevice: the engine's `CreateDevice` with the adapter's create info, then `create_device_context`
  (`MemoryMode::RuntimeBacked`, the shell's hooks, the engine's ABI 1.2 function table: it refuses one without
  CreateHeapFromMemory, MapHeap and UnmapHeap). Ordering: the context is created and registered, so that the
  shell's `ResolveDevice` returns it for this `D3D12DDI_HDEVICE`, before CreateDevice returns S_OK, and it stays
  registered and live until DestroyDevice. A failed `create_device_context` fails CreateDevice. Every engine-ddi
  slot finds its device only through `ResolveDevice`. A slot called while it returns null answers nothing (a query
  leaves its output zeroed or untouched) and reports no error, because there is no device to report to.
  DestroyDevice: `destroy_device_context`. S_FALSE with live objects keeps the context, and then it stays
  registered too. Optionally, right after `create_device_context` and before any queue, `set_retire_policy`: the
  retire hand-off, which leaves the release sequence of submission calls to the resource DDIs within a backlog and
  an age bound (engine-ddi.h). The shell sets it only under the diagnostic experiment `retire-handoff`.
- Queues (the queue table is the shell's): after creating the WDDM context, `create_engine_queue`.
  ExecuteCommandLists: `execute_command_lists`. DestroyCommandQueue: `destroy_engine_queue`, which returns
  `QueueClose::Retired` when every engine use of the queue is proven retired and `QueueClose::NotRetired`
  otherwise (removed device, a submission without a successful retirement signal, or a fence short of the last
  signal at the final Release), whatever the engine's GetDeviceRemovedReason reads. NotRetired also records
  retirement_lost for the device. Either way engine-ddi has freed the EngineQueue on return and keeps only the
  device's retirement bookkeeping. The shell must not pass the pointer again. The shell's WDDM context and tokens
  stay the shell's: after NotRetired the GPU may still use that context, so the shell keeps it, and it never
  calls back through the destroyed queue's HRTCOMMANDQUEUE.
- Command lists: a shell slot of the list table (its first argument is the `D3D12DDI_HCOMMANDLIST`, not the
  device) finds its device's shell with `command_list_shell(list)`: `ShellHooks::shell` of the context that created
  the list, or null for storage that holds no live engine-ddi list (before CreateCommandList constructs it, after
  DestroyCommandList. CloseCommandList and ResetCommandList do not end a list). It reads the record without a lock,
  so it is called from a slot of that list or while the shell knows the list is neither being created nor
  destroyed. The runtime serializes the calls of one list. The core slots start with the `D3D12DDI_HDEVICE` and need
  nothing of this kind.
- Present: `present_allocation` for the back buffer's runtime allocation. It admits a linear primary only.

### Query slots around CreateDevice

Which device slots the runtime calls during D3D12CreateDevice has not been observed: the list below is an
INFERENCE from the slot types (queries and controls the runtime can call before any object exists). Each reports
no error. "Engine answer" means the value comes from the engine for that query. "exact" means the value is the
complete answer for what engine-ddi supports. "placeholder: returns 0" marks a zero that stands for a query
engine-ddi does not resolve yet. A placeholder is not completed integration.

| Slot | Answer | Status |
|---|---|---|
| CheckFormatSupport | the engine's FORMAT_SUPPORT, mapped bit by bit. 0 when the engine refuses the format. The exception (`may_report_not_supported`, BD-445) returns `D3D12DDI_FORMAT_SUPPORT_NOT_SUPPORTED` for `R10G10B10_XR_BIAS_A2_UNORM` and 12 FL11_1 optional video formats when the engine makes no 2D texture of them. Those 12 formats are `AYUV`, `Y410`, `Y416`, `P010`, `P016`, `Y210`, `Y216`, `NV11`, `AI44`, `IA44`, `P8` and `A8P8`. Otherwise the runtime adds FL11_1 baseline texture or display bits over a 0. A packed video format engine-ddi stores gets its view format's answer within the bits the format list allows it ("Packed video formats" below) | engine answer |
| CheckMultisampleQualityLevels, Flags NONE | the engine's MULTISAMPLE_QUALITY_LEVELS. 0 when the engine refuses | engine answer |
| CheckMultisampleQualityLevels, Flags TILED_RESOURCE | the engine's MULTISAMPLE_QUALITY_LEVELS with the TILED_RESOURCE flag. 0 when the engine refuses | engine answer |
| GetDescriptorSizeInBytes | the engine's descriptor increment | engine answer |
| CheckResourceAllocationInfo, CheckExistingResourceAllocationInfo | the engine's GetResourceAllocationInfo for the description (for a stored packed video format, the description of its storage). No additional data. A description CheckResourceAllocationInfo cannot size gets ResourceDataSize UINT64_MAX, the API's error answer, with the default alignment for its sample count. Measured on unit A (native-caps284, 285, 64 x 64 YUY2 and R8G8_B8G8_UNORM textures). With E_INVALIDARG reported instead, the runtime removed the device at GetResourceAllocationInfo (DXGI_ERROR_DRIVER_INTERNAL_ERROR, SizeInBytes 0). With UINT64_MAX it answered SizeInBytes 0xFFFFFFFFFFFF0000 (UINT64_MAX aligned down to 64 KiB, no wrap), CreateCommittedResource E_OUTOFMEMORY, CreatePlacedResource E_INVALIDARG, and the device stayed | engine answer |
| EnumerateMetaCommands | count 0, S_OK | exact: engine-ddi has no meta commands |
| CheckDriverMatchingIdentifier | UNRECOGNIZED. With tier 1.2 in the slots, the engine's answer ("Raytracing tier 1.2"). The shell answers type 1, the application-specific driver state, before this slot | exact: without tier 1.2, engine-ddi serializes nothing |
| ImplicitShaderCacheControl | engine | hints, as the DDI defines them. The slot calls `ID3D12Device9::ShaderCacheControl` of the engine with the kind IMPLICIT_DRIVER_MANAGED and the same flag bits. DISABLE stops lookups and stores of the disk cache until ENABLE. CLEAR removes the archive files of the program and stops both for the rest of the process. Hosted RADV's cache of binaries, shared by all processes, is not cleared. A refusal is logged once. The pipeline libraries of D85 to D90 are never touched |
| RetrieveShaderComment | `DXGI_ERROR_NOT_FOUND` and a character count of 0 | exact: engine-ddi puts no comment in a pipeline (BD-582). The runtime admits only `S_OK`, `DXGI_ERROR_NOT_FOUND`, and `DXGI_ERROR_MORE_DATA` on this slot, so all paths return `DXGI_ERROR_NOT_FOUND` and leave the caller buffer untouched |
| CheckSubresourceInfo | a buffer answers the resource width as both strides. A linear primary answers its surface row pitch and a plane of Height rows. When the adapter exposes surface equations (engine ABI 1.12, BD-430), tiled, array, 3D, mip-tail and linear textures answer from `QueryImageSurface`. Any other image gets zeroes and no error code at all, with one log line naming the format once. A malformed call keeps E_INVALIDARG: an unknown handle, no out structure, or a subresource index the resource does not have | engine answer (ABI 1.12) and known layouts |

Every other engine-ddi slot is implemented (SLOTS.md) or a fail-safe. A void fail-safe whose non-const pointers
are all `_Out_` zeroes them before it reports E_NOTIMPL, and this one is a placeholder: returns 0 (the
E_NOTIMPL report is the difference from the table above): GetMetaCommandRequiredParameterInfo. The first lab log of
D3D12CreateDevice on the native path (the engine-ddi log line "fail-safe slot D+0x... called") settles the list.

### Packed video formats

FL11_1 requires 2D textures of AYUV, Y410, Y416, YUY2, Y210 and Y216, and the runtime adds that support whatever
CheckFormatSupport answers (284: YUY2 answered 0 came back with TEXTURE2D and SHADER_SAMPLE). The engine has no image
of any of them. engine-ddi stores each as the typeless format of its element (internal.h, `StoredFormat`): AYUV and
YUY2 as R8G8B8A8_TYPELESS, Y410 as R10G10B10A2_TYPELESS, Y416, Y210 and Y216 as R16G16B16A16_TYPELESS. A 4:2:2 element
(YUY2, Y210, Y216) holds two pixels: the engine's width is half the resource's. The DXGI_FORMAT reference names the
view formats of each. They are the storage's family, plus R32_UINT for a UAV of a 4-byte element, which the engine
adds to a 4-byte typeless image with ALLOW_UNORDERED_ACCESS.

- Sizing and creation: one translation of the description serves CheckResourceAllocationInfo and
  CreateHeapAndResource, so the size answered is the size created. Only a single-sample 2D texture is stored. A
  4:2:2 texture also needs an even width and exactly one mip level (its mip widths in pixels and in elements part
  ways). Any other description of these formats gets UINT64_MAX and E_INVALIDARG.
- Views: an SRV, UAV or RTV format passes as given, except that a view naming the video format, or no format, of a
  stored resource gets the format's default view: R8G8B8A8_UNORM, R10G10B10A2_UNORM or R16G16B16A16_UNORM.
- Copies: CopyTextureRegion makes a footprint of a video format one of its storage, as many elements wide as its
  pixels fill, and divides a 4:2:2 copy's destination x and source box by two, the box's right edge rounded up.
  CopyResource copies storage to storage.
- Support: CheckFormatSupport answers the default view format's engine answer within the bits the format list allows
  the video format (sample, gather and typed UAV writes. AYUV also render target and blend).
  CheckMultisampleQualityLevels answers the view format's levels at one sample, none above.
- Harness (`tests/test-stored-formats.cpp`): each format sized as its storage. Three 8 x 4 textures of each, one
  filled from a footprint, one cleared through a UAV naming the video format, one through the UINT view (R32_UINT for
  a 4-byte element). Copies with a box and an offset in pixels, from a footprint and between textures. All read back
  byte for byte. Without the copy translation the 4:2:2 rows differ. Without the view translation the engine finds no
  view format ("Failed to find format") and the harness dies. Not yet run on unit A.

Known gaps, refused (UINT64_MAX, E_INVALIDARG) while the runtime still offers their FL11_1 support:

- R8G8_B8G8_UNORM and G8R8_G8B8_UNORM: a sampled view reconstructs the shared channel per pixel, which no store as a
  typeless element gives.
- NV11: planar, two planes. `CheckFormatSupport` returns `D3D12DDI_FORMAT_SUPPORT_NOT_SUPPORTED` (`may_report_not_supported`, BD-445) so the runtime does not advertise unsupported FL11_1 support over a 0 answer.
- A mip chain of a 4:2:2 format. YUY2's legacy R8G8_B8G8_UNORM view at twice the width reaches the engine as given and
  is refused there.
- A reserved (tiled) texture of a stored format is created, with the storage's tile shape and coordinates. Untested.

### Heap memory: allocate_memory and free_memory

pfnCreateHeapAndResource with a heap description (committed, or a heap alone) makes one `allocate_memory` call.
a placed resource (resource description only, `ReuseBufferGPUVA` naming a resource of the heap) makes none.
engine-ddi then calls the engine's `CreateHeapFromMemory` (ABI 1.2 V10) over the memory, and places a committed
resource at offset 0. MapHeap and UnmapHeap go to the engine's MapHeap and UnmapHeap: the CPU address of heap
offset 0, a placed buffer at that address plus its offset.

The linear primary (boundary r4, engine ABI 1.3 V13). A committed texture on a heap with
`D3D12DDI_HEAP_FLAG_PRIMARY` is what a reader outside the engine opens and reads by row pitch. When its
description is one the surface exists for (2D, one mip, one layer, one sample, a format the surface format table
`driver/contract/amdgpu_wddm_surface_format.h` enables for composition - today B8G8R8A8_UNORM, R8G8B8A8_UNORM,
R10G10B10A2_UNORM and R16G16B16A16_FLOAT - at most 8192 on an edge, heap without CPU access, castable formats none beyond the format and
its sRGB sibling where the table names one), engine-ddi:

1. asks the engine what the linear image needs (`QueryLinearImage`), before any memory exists.
2. sizes the backing: the larger of the image's memory size and row pitch times the height rounded up to 4,
   rounded up to 4 KiB. A runtime heap smaller than that is E_INVALIDARG. A larger one, or one with an alignment,
   becomes the backing's size with the default heap alignment.
3. makes the one `allocate_memory` call with `kMemoryDedicated | kMemoryPrimary | kMemoryLinearSurface`,
   `byte_size` the backing's, `alignment` and `memory_type_bits` the image's, and the surface fields
   (`surface_row_pitch`, `surface_layout_size`). The shell describes the allocation to the kernel from these and
   from the resource description, and imports it with one of the named memory types.
4. creates the heap over the memory and the image at offset 0 (`CreateLinearPlacedResource`), and fails the
   create with E_FAIL if the bound image is not the one step 1 described.

A failure of step 1 fails the create: no other tiling takes the surface's place. A PRIMARY heap whose
description is none of the above is asked of the shell as before, with `kMemoryPrimary` alone, and the shell
decides. `pfnCheckResourceAllocationInfo` answers the backing's size and a 64 KiB alignment when the runtime
passes `D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_PRIMARY` with such a description, and
`pfnCheckExistingResourceAllocationInfo` the same for a resource created this way. Only these two PRIMARY flags
select the surface. No description becomes linear by its shape.

Development PC witness (harness round trip 7, `tests/test-linear-primary.cpp`, RuntimeBacked on the stub shell):
256x256 B8G8R8A8_UNORM, 127x79 R8G8B8A8_UNORM, 200x120 R10G10B10A2_UNORM and 136x72 R16G16B16A16_FLOAT (scRGB
values 2.0, -0.25, 0.5, 1.0, which a clamping or 4-byte surface would not keep) primaries are created, cleared
through a render target view,
copied to a READBACK buffer and compared texel by texel. What a reader of the memory itself sees is not
established by that: the copy goes through the image.

The shared surface (boundary r5, BD-075, the same engine ABI 1.3 V13 image). A shared resource is the other
linear surface, and nothing in the DDI says that a create is one: `D3D12DDIARG_CREATEHEAP_0001`,
`..._CREATERESOURCE_0088`, `D3D12DDICB_ALLOCATE_0022` and `D3D12DDI_ALLOCATION_INFO_0022` carry no sharing field
and no sharing flag, and the heap flags a shared committed texture arrives with (0x26, all three categories, pool
L1, no CPU access) are an ordinary committed texture's. The runtime does not identify one either. The lab trial
of 2026-10-05 saw `pfnAllocateCb` answer `E_INVALIDARG` for a shared resource without resource-level private
data, but that was a measurement of the old allocation shape, not a DDI promise: since BD-210 made GPU-only BC2A
allocations CPU-invisible, the runtime accepts the ordinary allocation for a shared texture too. So the shell
does not wait for a refusal (BD-217). It selects the representation before it allocates:

1. the first request carries `kMemoryShareable` (`0x8`) next to `kMemoryDedicated` when, and only when, the
   description is inside the shareable envelope (`shared_surface_shape`: the linear surface's shape on a GPU-only
   L1 heap without `PRIMARY` and without `COHERENT_SYSTEMWIDE`). A shape outside the envelope never carries it.
2. `allocate_memory` answers the shell-internal `kShareRequired` (`0xA0BC2075`) to every request that carries
   `kMemoryShareable` and no surface fields, before any runtime callback and before any Vulkan import. engine-ddi
   then asks the engine for the linear image, replaces the heap's `ByteSize` with the backing size and its
   `Alignment` with 0, and calls `allocate_memory` again with
   `kMemoryDedicated | kMemoryShareable | kMemoryLinearSurface` and the surface fields, exactly as for a primary.
   That request is the one that allocates, with the surface record (LB7A).

Every description inside the envelope therefore gets the LB7A surface record, shared or private: the DDI cannot
tell the two apart. Every other allocation keeps the BC2A record and its no-CPU-view intent, with one callback and
no engine query. Every second request is counted and named on the debugger channel. The shell's experiment
switch `shared-create-retry-off` removes the early `kShareRequired` answer, so the envelope's first request
allocates as BC2A (an aid for a bisect, not a product path). The switch `private-tiled` makes the first request
a probe: the shell asks the runtime for the BC2A allocation with a CPU view and answers `kShareRequired` only
for the runtime's `E_INVALIDARG`, so a private texture of the envelope stays tiled (`EnvelopeCreate` in the
shell's `heap-import.h`). engine-ddi does not change for it: the first request gets memory or `kShareRequired`,
as before. `admitted_create_failure`
maps `kShareRequired` to `E_OUTOFMEMORY`, so a path that ever returned it to the runtime would report a refusal
rather than a strange status, and a header test pins that.

`adopt_memory` and `AdoptRequest` are the open half (`pfnOpenHeapAndResource`). The allocation exists: the
runtime opened it, `D3D12DDIARG_OPENHEAP_0003` carries its handle and the two private-data records and no
resource description, and the runtime destroys it when the opened resource goes. engine-ddi decodes the records
with `driver/contract/bc250_shared_surface.h`, builds the description, refuses unless this engine's linear image
of it has the record's row pitch and fits the record's size, and then asks `adopt_memory` for memory it must map,
make resident and import without any allocation callback. The memory comes back through `free_memory` like any
other, where the shell's own record knows that it must not deallocate what it never allocated. `adopt_memory` is
optional even in RuntimeBacked: null means no shared open is served, and the slot refuses as it did before r5.

The ENGINE LAYOUT open (BD-373, added within r5). A resource record with the S26R magic goes to the adapter in
`shared-resource.h`, never to the LINEAR SURFACE decoder. The adapter reads the record and its BC2A allocation blob
with `driver/contract/bc250_shared_resource.h` and `bc250_shared_resource_alloc.h`, makes the record of the
resource this engine binds for the same description, and lets `Bc250SharedResourceMatchWhy` decide. Buffers and 2D
textures open. The adopt request of a buffer has
`kMemoryDedicated | kMemoryShareable` without `kMemoryLinearSurface`, `memory_type_bits` 0, `byte_size` the whole
allocation (BC2A `alloc_size`) and `alignment` 64 KiB: vkd3d-proton places a buffer as a range of the heap's own
VkBuffer, and a heap over borrowed memory that allows buffers needs a GPU virtual address of the heap alignment.
The shell selects the memory type from its own buffer of that size and refuses an allocation that is smaller than
that buffer needs. engine-ddi then creates the heap over the memory and places the buffer at offset 0 with
`CreatePlacedResource1`, without the 64 KiB rounding of `GetResourceAllocationInfo`, because a shared buffer's
allocation can be a few pages. A placed resource on the opened heap and a tile mapping into it are refused.

A texture record opens as the engine's LINEAR image of the record's description, with its mip levels and array
layers (engine ABI 1.11, V15). Before anything is adopted, engine-ddi asks `QueryLinearImageLayouts` for the
image's VkFormat, create flags, usage, memory requirements and the layout of every subresource. It hashes the
layouts in the contract's order, and the adapter (`match_engine_layout_texture`) compares that image's record with
the creator's. An engine without such an image refuses with `engine layout linear image`. A mismatch refuses with
the contract's reason, for example `record vulkan format` or `record layout`. The adopt request of a texture has
`kMemoryDedicated | kMemoryShareable | kMemoryLinearSurface`, the image's memory types and alignment, and
`byte_size` the whole allocation. `CreateLinearPlacedResource2` places the image at offset 0 of the heap over the
memory. The bound image must give the layouts, the memory requirements and the create facts of the query, or the
open fails. As on the LINEAR SURFACE form, the texture is not initialised, because it holds the creator's content.

The match rule compares the creator's DeviceUuid with the opener's. engine-ddi has no Vulkan query of its own, so
the shell calls `set_device_identity` once after `create_device_context` with `VkPhysicalDeviceIDProperties` of the
engine's physical device. Until it does, every ENGINE LAYOUT open is refused with `engine layout device identity`.
A failure of the setter does not fail the device. Only these opens are lost.

The ENGINE LAYOUT create for simultaneous-access textures (BD-435). A committed single-sample 2D texture on a
GPU-only L1 heap with `D3D12DDI_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS` outside the COMPOSED surface format table
(such as `R32_UINT` and `R32_SINT` UAV textures from D3D11On12) queries `QueryLinearImageLayouts`. It builds a
CreatorApi D3D12 S26R v2 record (`creator_texture_record`) and asks for memory with
`kMemoryDedicated | kMemoryEngineLayout`. The shell checks the record and publishes the 240-byte S26R v2 record
beside a 192-byte BC2A v2 VRAM allocation carrying `BC250_UMD_A_SHARED`. Placed aliasing and tile mappings on that
backing are refused.

Heap size left to the resource. H and DDI-ref give `D3D12DDIARG_CREATEHEAP_0001::ByteSize` as "Size of the heap,
in bytes" (H:319-328) and define no special value. engine-ddi treats a ByteSize of UINT64_MAX as "no size given":

- with a resource description (committed), the heap gets the SizeInBytes of the engine's GetResourceAllocationInfo
  for that resource, the same size pfnCheckResourceAllocationInfo reported.
- without one (a heap alone), E_INVALIDARG: nothing says how large the heap is.
- a placed resource has no heap description and is not affected.

engine-ddi works on its own copy of the heap description. `MemoryRequest::heap` points at that copy, so
`request->heap->ByteSize` and `request->byte_size` are the same concrete size, and neither `allocate_memory` nor
the engine's `CreateHeapFromMemory` ever receives UINT64_MAX. A given ByteSize smaller than the resource needs is
E_INVALIDARG as before. The other heap fields, the flags included, pass through unchanged.

What `allocate_memory(shell, request, memory)` must deliver on S_OK, in the 48-byte `ImportedMemory`:

| Field | Value |
|---|---|
| `size` | `sizeof(ImportedMemory)` |
| `memory` | one whole `VkDeviceMemory` on the engine's VkDevice (`GetVulkanHandles`): the shell's import of the runtime allocation. Allocated with `VkMemoryAllocateFlagsInfo::flags` = `VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT` always. No `VkMemoryDedicatedAllocateInfo`, even for `kMemoryDedicated`. Not mapped by the shell while engine-ddi holds it |
| `byte_size` | its `VkMemoryAllocateInfo::allocationSize`, at least `request->byte_size` |
| `memory_type_index` | a type the engine would pick for this heap (below) |
| `allocation` | the kernel allocation (`pfnAllocateCb_0022`), non-zero. CheckResourceAllocationHandle returns it |
| `gpu_va` | the GPU virtual address of the completed mapping, non-zero and a multiple of `request->alignment` |
| `reserved` | 0 |
| `cookie` | the shell's, passed back in `free_memory` |

The memory type. `request->memory_type_bits` is 0 in r3: engine-ddi cannot compute the engine's types. engine-ddi
turns the DDI heap into a `D3D12_HEAP_TYPE_CUSTOM` heap with the same CPU page property and memory pool, and the
engine accepts a type that its own choice for that heap would allow (vkd3d-proton `vkd3d_memory_type_supports_heap`:
the heap's domain and the buffer, sampled-image and render-target type masks of the categories the heap allows,
host-visible for a CPU-visible heap). The harness picks by the property flags vkd3d-proton selects for the CPU page
property: WRITE_BACK host-visible and host-cached, WRITE_COMBINE host-visible and host-coherent, NOT_AVAILABLE
device-local, among the types a buffer can use. A type the engine refuses fails CreateHeapFromMemory with
E_INVALIDARG. engine-ddi hands the memory back through `free_memory` and the create fails with that code.

Release: engine-ddi.h, "Release sequence of heap memory", is V10's safe order. After every engine queue has
retired the work submitted before the last destroy (the heap record and each resource placed in it), engine-ddi
releases the engine heap, then calls `free_memory` once, on a DDI thread. The shell then frees its Vulkan import
and deallocates the runtime allocation. The engine never frees, clears or zeroes the memory.

The memory of a linear primary is released inside the destroy that ends it: that destroy takes the snapshot
again, with engine-ddi's lock released in between, until the work has retired or 2000 ms have passed. Past the
bound it reports ERROR_TIMEOUT through `report_device_error` and records the release like any other. The
shell then gets `free_memory` from a later DDI call, where it must not name the runtime resource any more.
Harness witness: `tests/test-linear-primary.cpp` (a destroy that waits 40 ms and frees in the same call, a
destroy past a 30 ms bound, ordinary memory that does not wait).

Development PC witness (harness round trip 5, `tests/test-runtime-backed.cpp`): a stub shell allocates the memory
on the engine's VkDevice as above, with stand-in allocation handles. A committed UPLOAD buffer of 128 KiB holds a
placed buffer at 64 KiB (GPU VA the heap's plus 64 KiB). The placed buffer, filled through MapHeap, is copied into
a committed DEFAULT and a committed READBACK buffer, and read back through MapHeap word for word. Three
allocations, three `free_memory` calls after their engine heaps, VVL with synchronization validation clean.
Whether hosted RADV's import of a runtime allocation behaves the same (same storage, `gpu_va`) is for the lab.

### Residency: MakeResident and Evict

The slots (`pfnMakeResident_0001`, `pfnEvict2`) are the shell's. engine-ddi resolves their objects with
`object_allocation(context, object, &allocation)` (engine-ddi.h has the full contract):

| Object | Result | `allocation` |
|---|---|---|
| `D3D12DDI_HT_HEAP`, `D3D12DDI_HT_0012_RESOURCE` (committed or placed) | S_OK | the heap memory's kernel allocation. A placed resource gives its heap's |
| `D3D12DDI_HT_DESCRIPTOR_HEAP`, `D3D12DDI_HT_QUERY_HEAP` | S_FALSE | 0: engine-internal memory, always resident |
| anything else, another device's object, a destroyed one | E_INVALIDARG | 0 |

The shell gives the whole call to `prepare_residency_make` (or `prepare_residency_evict`), which looks up each object
and drops duplicates (a placed resource and its heap give the same allocation). The shell then issues one
`pfnMakeResidentCb` (or `pfnEvictCb`) batch on the runtime's paging queue and gives the result to `finish_residency_*`.
An empty batch returns fence 0 and WaitMask 0. The lookup takes no lock and reads only what is fixed at creation, so
it may run concurrently with other DDI calls.

Committed resources of up to 2 MiB in GPU-only memory share 16 MiB slabs (`slab-pool.h`). A slab goes into the list
only with its first resident child and with its last one. An Evict whose list has a slab does not carry
`NotWrittenTo` to the kernel, because the slab also holds the content of objects that the call does not name
(`ResidencyPlan::shared_slab`).

Creation does not make anything resident. With these DDIs present, the driver must not create allocations resident
(DirectX-Specs `d3d/ResourceHeaps.md`, residency section). `allocate_memory` therefore allocates and maps the GPU
virtual address only, and `gpu_va` needs the mapping, not residency. The API makes objects resident at creation,
so the runtime presumably calls `pfnMakeResident` right after CreateHeapAndResource (INFERENCE. The first native
log settles it).

### Shaders and pipelines

The create-shader slots rebuild each program's container with shader-container `BuildContainer` (engine-ddi.h,
"Shaders"). Nothing of the shell is involved. The shell's build links `shader-container.cpp` and
`dxil-metadata.cpp` through `engine-ddi.lib`, and must not compile them a second time.

Stream output. `StreamOutputSemantic` gives a gap in the declaration (RegisterIndex ~0u) as an entry with a NULL
SemanticName, and CreatePipelineState passes it to the engine. The r4 pin carries the fix (0869138a keeps the NULL
as a gap, c5d9d85f matches entries by stream). The r3 engine (4FFA7493, fork 7bfcd7f0) crashed on one.
`kEngineTakesStreamOutputGaps` in pipelines.cpp is true for the pin. False would refuse a gap with E_NOTIMPL. How
the runtime encodes a gap in the DDI is not measured.

Inferences, none measured against the runtime: CreateGeometryShaderWithStreamOutput may come without a program
(stream output of the vertex or domain program, as in the D3D11 DDI). A null blend, rasterizer or depth-stencil
handle means the API default. FrontEnable and BackEnable FALSE leave that face's stencil untouched. ScissorEnable
is TRUE (D3D12 has no such flag).

Pipelines. Every rasterizing pipeline, graphics or mesh, reaches the engine through
`ID3D12Device2::CreatePipelineState` and a subobject stream, and never through a
`D3D12_GRAPHICS_PIPELINE_STATE_DESC`. That structure carries neither the AS and MS stages of a mesh pipeline, nor
`DepthBoundsTestEnable` (L52), nor the view instancing description (L57). A compute pipeline keeps
`CreateComputePipelineState`, which has no stream form. The subobject layout is the engine's own: the type word and
the value packed together, the pair's size rounded up to a pointer, the pairs laid out end to end. The stride is a
multiple of `sizeof(void*)` and not of 8, because the 32-bit shell of a WoW64 process builds the same file, where a
pointer is 4 bytes. A subobject the stream leaves out keeps the engine's own default, which is the D3D12 API
default, and the states both kinds share are written in one place, so the two paths cannot drift apart. The
depth-stencil state always travels as DEPTH_STENCIL1, the only subobject that carries `DepthBoundsTestEnable`,
because the engine promotes DEPTH_STENCIL and DEPTH_STENCIL1 into one internal state. VIEW_INSTANCING is written
only for a pipeline that has view instances, and a count above `D3D12_MAX_VIEW_INSTANCE_COUNT` or a count without
an array is refused with E_INVALIDARG. `tests/pipeline-stream-test.cpp` is the host gate on the stream, with a
fake engine device that reads it the way the engine reads it.

Mesh pipelines. `pfnCreateMeshShader` and `pfnCreateAmplificationShader` take DXIL program kinds 13 and 14 through
the same `BuildContainer`, with the mesh union of `D3D12DDIARG_CREATE_SHADER_0026::IOSignatures`: the vertex output
signature becomes OSG1 and the primitive output signature PSG1, which is where dxc writes it and where the engine
reads it. Both containers, and the pixel container of a mesh pipeline, carry the semantic names of the program's
own `dx.entryPoints` metadata instead of the synthetic register names of the vertex path, because the engine
checks a mesh pipeline's linkage by semantic name and index alone (`libs/vkd3d/state.c`,
`vkd3d_validate_mesh_shader_io_signatures`) and a mesh shader's primitive outputs have a register space of their
own: in a measured example the primitive output on register 0 is the pixel input on register 2, so no name
computed from registers can link them. The pixel container is rebuilt for the pipeline
(`BuildMeshLinkContainer`), so the vertex path keeps the container it has today. `pfnCreatePipelineState` then
writes a `D3D12_PIPELINE_STATE_STREAM_DESC` for the engine's `ID3D12Device2::CreatePipelineState`, which is the
only entry that carries the AS and MS subobjects. No INPUT_LAYOUT, IB_STRIP_CUT_VALUE or PRIMITIVE_TOPOLOGY
subobject is written, because a mesh pipeline has no vertex input and names its topology in the program.
`pfnDispatchMesh` (L67, graphics table) forwards to `ID3D12GraphicsCommandList6::DispatchMesh`, and indirect mesh
dispatch is `ExecuteIndirect` with a DISPATCH_MESH command signature, which `create_command_signature` already
translates. Which union member the runtime fills for an amplification program is not measured, so none is read:
its container gets empty signature chunks, as dxc writes for one.

Pipeline libraries. D85 to D90 carry an `ID3D12PipelineLibrary1` of the engine's, which the engine builds from the
blob `pfnCreatePipelineLibrary` hands it unchanged and writes back in its own shape (`libs/vkd3d/cache.c`,
`d3d12_pipeline_library_init` and `d3d12_pipeline_library_serialize`). The DDI names a pipeline inside a library by
a `UINT` index and the engine names one by a string, so the index travels as eight upper-case hexadecimal digits:
total over `UINT`, injective, and the same mapping on both sides of a serialize and a reload. A create payload
whose `LibraryReference` names a library (H:3192-3196, H:9917) becomes a load out of it under that name:
`LoadPipeline` with the same subobject stream the ordinary path builds, or `LoadComputePipeline` with the compute
description, so a library saves the application the compile and nothing else about the payload changes. The engine
answers E_INVALIDARG both for a name the library does not hold and for a description whose compatibility hash
differs from the stored pipeline's (`d3d12_pipeline_library_load_pipeline`), which is what D3D12 gives an
application for either mistake. `pfnSerializeLibrary` is given no buffer size (H:3343-3348), so the library
remembers the size D89 answered to each calling thread, a store forgets all of them, and a serialize with no size
of its own thread behind it is refused before the engine sees the buffer. The size belongs to the thread because
`ID3D12PipelineLibrary` is free-threaded and the runtime makes both DDI calls inside one `Serialize` of the calling
thread: with one value per library, a store and a second query on another thread between one thread's pair would
raise the remembered size and the engine would write that many bytes into the first thread's smaller buffer. A library that the engine does not serialize as one blob answers 0 from D89, and
a serialize after that is refused the same way. The host gate is the last two sections of
`tests/pipeline-stream-test.cpp`, over a fake engine library that records the blob, the names and the capacity it
was given.

### Committed render targets

engine-ddi makes a committed resource as a heap and a resource placed at 0 (above). vkd3d-proton gives a placed
render target or depth-stencil resource no initial layout transition (`libs/vkd3d/resource.c`, placed resource
creation, at 7bfcd7f0): D3D12 requires the application to initialize a placed one with a clear, a discard or a
copy, but not a committed one. Left alone, a committed render target drawn to before a clear starts in
`VK_IMAGE_LAYOUT_UNDEFINED` (VVL `VUID-vkCmdBeginRendering-pRenderingInfo-09592`).

engine-ddi therefore initializes them itself, with no engine option (queue.cpp):

- CreateHeapAndResource of a committed texture with ALLOW_RENDER_TARGET or ALLOW_DEPTH_STENCIL queues the
  resource. Buffers, placed resources and other textures are not queued.
- The next `execute_command_lists` of the device first records `DiscardResource(resource, NULL)` for everything
  queued since the last batch on one internal DIRECT list, and submits it before that call's lists. Nothing of the
  device reaches a resource on the GPU before an ExecuteCommandLists, so the batch is in time. vkd3d-proton does
  not check the D3D12 state for a discard: every subresource goes from `VK_IMAGE_LAYOUT_UNDEFINED` to the
  attachment layout. For non-simultaneous, non-linear resources whose initial state differs from that attachment
  state (`RENDER_TARGET` for render targets or `DEPTH_WRITE` for depth-stencil resources), the batch immediately
  records a whole-resource transition barrier from the attachment state to the resource's initial state.
- Queue. engine-ddi has no queue of its own: in INLINE mode a queue exists only through the shell's BindQueue with
  a cookie the shell knows, and admission counts three graphics VkQueues. The batch runs on the executing queue when
  that is DIRECT, otherwise on a live DIRECT queue of the device. An internal fence is signalled after it, and
  every engine queue waits for the last signalled value on the GPU before its next lists. Until the device has a
  DIRECT queue, the resources stay queued.
- A batch is ordinary work of its queue for the release sequence. A resource destroyed while a batch names it
  hands its engine resource to its heap memory, which releases it, before the heap, once that work has retired.
  No batch waits on the CPU: a list whose last batch has not completed is not reused, another one is made.
- If a batch fails, engine-ddi reports the error through `report_device_error` and makes no further batches.

After the discard the content of a committed render target or depth-stencil resource is undefined, not zero:
engine-ddi never writes a value into it. Whether the memory arrives zeroed is the kernel's and the shell's matter,
and it is not measured. The DDI heap flags (`D3D12DDI_HEAP_FLAGS`, d3d12umddi.h) carry no counterpart of the
API's `D3D12_HEAP_FLAG_CREATE_NOT_ZEROED`. The kernel allocation flags have `AllowNotZeroed` (in, WDDM 2.6: zero
pages are not required) and `Zeroed` (out: the allocation was fulfilled by zero pages). No code in `driver/` sets
`AllowNotZeroed` at this revision. The KMD implements the paging Fill operations (`driver/kmd/wddm.c`,
WddmBuildPhysicalFill and WddmBuildVirtualFill) and reports `ZeroInPteSupported`, through which VidMm can initialize
allocation contents.

Development PC witness: the harness draws into a fresh committed target with no clear, word for word, and VVL
reports nothing (`tests/test-shaders.cpp`).

### Tiled resources

A reserved resource is `pfnCreateHeapAndResource` with no heap description, no heap handle and no base resource
(`ReuseBufferGPUVA` naming none): the INFERENCE of engine-ddi.h, the only shape of that call left for
CreateReservedResource. engine-ddi creates it with the engine's CreateReservedResource1 (legacy initial state) or
CreateReservedResource2 (barrier layout, castable formats). It makes no `allocate_memory` call, has a GPU VA and
no allocation handle, and `object_allocation` answers S_FALSE for it. GetMipPacking (D2) returns the engine's
packed tail from GetResourceTiling, CopyTiles (L12) goes to the engine list. Both are engine-ddi slots.

Q3 and Q4 are slots of the shell's queue table. The shell hook (in `native-queue-ddi.cpp`, today
`native_update_tiles` and `native_copy_tiles`, which call `queue_failure`):

```cpp
HRESULT engine_ddi::update_tile_mappings(EngineQueue* queue, D3D12DDI_HRESOURCE resource, UINT region_count,
    const D3D12DDI_TILED_RESOURCE_COORDINATE* region_starts, const D3D12DDI_TILE_REGION_SIZE* region_sizes,
    D3D12DDI_HHEAP heap, UINT range_count, const D3D12DDI_TILE_RANGE_FLAGS* range_flags,
    const UINT* heap_range_starts, const UINT* range_tile_counts, D3D12DDI_TILE_MAPPING_FLAGS flags) noexcept;
HRESULT engine_ddi::copy_tile_mappings(EngineQueue* queue, D3D12DDI_HRESOURCE dst,
    const D3D12DDI_TILED_RESOURCE_COORDINATE* dst_start, D3D12DDI_HRESOURCE src,
    const D3D12DDI_TILED_RESOURCE_COORDINATE* src_start, const D3D12DDI_TILE_REGION_SIZE* size,
    D3D12DDI_TILE_MAPPING_FLAGS flags) noexcept;
```

1. Resolve the `D3D12DDI_HCOMMANDQUEUE` to its `QueueEngineSlot` and device as `native_execute` does.
2. Call through the registry the way `QueueEngineRegistry::execute` does: the slot goes from Live to Executing,
   the call gets `slot.engine` followed by the slot's arguments unchanged and in order (the header test pins both
   signatures against `PFND3D12DDI_UPDATETILEMAPPINGS` and `PFND3D12DDI_COPYTILEMAPPINGS`), then `check_health`,
   then back to Live. Two `QueueEngineOps` entries next to `execute` keep the registry's test seam.
3. Result. engine-ddi has already reported any failure through `report_device_error`. E_INVALIDARG is a refused
   call with nothing bound (unknown flags, a heap range beyond the heap, a resource that is not reserved). Any
   other failure means the queue's retirement signal failed, which the shell treats like a failed
   `execute_command_lists`.

What engine-ddi does in the call: it takes the queue's submission lock, calls the engine queue's
UpdateTileMappings or CopyTileMappings (in INLINE mode the engine submits the sparse bind before returning),
signals the queue's retirement fence and processes retired releases. The heap is the engine heap of the heap
record. In RuntimeBacked mode that is CreateHeapFromMemory over the shell's import, so the tiles are bound to the
runtime allocation. Region bounds against the resource are the engine's check (it logs and drops a tile out of
range).

FL 12_0 needs tiled resources tier 2 from the engine. On unit A the engine reports tier 0 (M769) because hosted
RADV exposes no sparse binding without `RADV_EXPERIMENTAL=sparse` (M570): the slots work, but on unit A a
reserved resource fails in the engine until the engine reports a tier. Destroying a heap while a reserved
resource still maps tiles of it is the application's error in D3D12. engine-ddi does not track mappings.

Development PC witness (harness round trip 6, `tests/test-tiled.cpp`, RuntimeBacked on the stub shell): a
reserved buffer of 4 tiles and a reserved R32_UINT 256x256 texture mapped from a heap, written by copies and read
back word for word. One buffer tile remapped to a second heap (the buffer and both heaps checked).
CopyTileMappings into a second reserved buffer. CopyTiles from the texture to a linear buffer (each tile's texels
row by row) and on into a second reserved texture, read back as the first. VVL with synchronization validation
clean.

### Acceleration structures

D108 GetRaytracingAccelerationStructurePrebuildInfo, L60 BuildRaytracingAccelerationStructure, L61
EmitRaytracingAccelerationStructurePostbuildInfo and L62 CopyRaytracingAccelerationStructure are engine-ddi slots
on the engine's `ID3D12Device5` and `ID3D12GraphicsCommandList4` (commands.cpp). The list slots are in both tables.
The DDI 0054 structures have the API's members at the API's offsets (static_asserts in commands.cpp against
d3d12umddi.h and d3d12.h of 10.0.26100), so the inputs, the geometry descriptions, the prebuild answer and the
postbuild descriptions reach the engine in place. The build, emit and copy arguments are unpacked into the API's
parameters. Nothing of the shell is involved.

Refused, reported once on the list (D108: on the device, with the answer zeroed) and not passed on:
- E_INVALIDARG: a list that is not recording or not DIRECT or COMPUTE (a bundle, a COPY list), a null argument, an
  unknown structure type, element layout, geometry type, postbuild type or copy mode, a geometry or source array
  missing for a nonzero count.
- E_NOTIMPL: the tools visualization postbuild type, and the visualization, serialize and deserialize copy modes.
  engine-ddi serializes nothing. With tier 1.2 in the slots, serialize and deserialize go to the engine
  ("Raytracing tier 1.2" above).
- Opacity micromap arrays and OMM_TRIANGLES geometry are refused unless tier 1.2 is in the slots ("Raytracing tier
  1.2" above). The OMM build flags are checked only with tier 1.2 in the slots. Without it they reach the engine
  unchecked, as before tier 1.2.

GPU addresses are the application's, as in every other slot. RaytracingTier stays NOT_SUPPORTED (the 1006 row
above). That the runtime passes these arguments as the harness does is INFERENCE.

Development PC witness (harness round trip 8, `tests/test-raytracing.cpp`, RuntimeBacked on the stub shell):
prebuild answers equal to the engine's own. A bottom level of one triangle, its clone, a top level of one instance
over each, and a cs_6_5 inline ray query per top level (the top level as a root SRV by address) whose 64 words equal
the hit pattern computed from the triangle. CURRENT_SIZE at the build and emitted after it, equal and within the
prebuild maximum. A build on a recording bundle and one on a recording COPY list are each one E_INVALIDARG on that
list (build controls. No DispatchRays runs in a bundle or COPY list in the harness). VVL with synchronization
validation clean. It is RuntimeBacked because the engine places a
structure from its address to the end of the VkBuffer behind it (`libs/vkd3d/va_map.c`): in EnginePrivateTest small
heaps are suballocated from one shared buffer, and the validation layer reports every structure as overlapping the
buffers after it.

### Ray tracing state objects

D105 CalcPrivateStateObjectSize, D106 CreateStateObject, D107 DestroyStateObject, D110 GetShaderIdentifier, D111
GetShaderStackSize, D112 GetPipelineStackSize and D113 SetPipelineStackSize are engine-ddi slots on the engine's
`ID3D12Device5::CreateStateObject` and `ID3D12StateObjectProperties` (state-objects.cpp). D115
CalcPrivateAddToStateObjectSize and D116 AddToStateObject are engine-ddi slots on the engine's
`ID3D12Device7::AddToStateObject`, queried at context creation (absent: E_NOTIMPL for growth only). L63
SetPipelineState1 and L64 DispatchRays go to the engine's `ID3D12GraphicsCommandList4` (commands.cpp, both tables.
the dispatch argument is the API's `D3D12_DISPATCH_RAYS_DESC`, size, offsets and alignment asserted). Indirect ray
dispatch is pfnExecuteIndirect with a command signature of a DISPATCH_RAYS argument (commands.cpp), created and
executed like the draw and dispatch signatures. Its argument buffer holds the application's `D3D12_DISPATCH_RAYS_DESC`
records, which the engine reads as they are. vkd3d-proton upstream traces the first record alone and nothing with a
count buffer. The fork's fix (vkd3d-proton fork 4e572c10 and e1ce3e7e, on d0c089a1) unrolls one
`vkCmdTraceRaysIndirect2KHR` per record and, with a count buffer, first copies the records into scratch, those at or
past the count with zero dimensions over a zeroed, aligned table region. Refused:
an existing collection imported with an export list (E_NOTIMPL, temporarily, below). An EXECUTABLE with a WORK_GRAPH
subobject is a work graph ("Work graphs", below). Both slots are creation functions of the AllowOutOfMemory category (engine-ddi.h,
`admitted_create_failure`): every refusal reaches the runtime as E_OUTOFMEMORY, and its real code is on a
`log_refusal` line. Any other code makes the runtime remove the device. The Ascent (lab trial 465, Unreal Engine
4.26) stopped with DXGI_ERROR_DEVICE_REMOVED for that reason, after an E_INVALIDARG from CreateStateObject. The shell needs no new
resolver for D115 and D116: both carry the device handle first (d3d12umddi.h:9190-9191), which `entry-owner.h`
already resolves.

CreateStateObject rebuilds the API description from the DDI's (d3d12umddi.h 10.0.26100. DirectX-Specs
Raytracing.md, "State object DDIs"), subobject by subobject:
- STATE_OBJECT_CONFIG, NODE_MASK (0 or 1), RAYTRACING_SHADER_CONFIG: copied. Unknown flags are E_INVALIDARG. A
  STATE_OBJECT_CONFIG with ALLOW_STATE_OBJECT_ADDITIONS is added in two cases, because the runtime of unit A drops
  it (fact M839, "State object configuration" below).
- GLOBAL_ and LOCAL_ROOT_SIGNATURE: the handle's engine root signature. A null handle or another device's is
  E_INVALIDARG.
- DXIL_LIBRARY: `pDXILLibrary` has no size. Its length is the length the payload claims, checked for internal
  consistency: SizeInUint32 (DWORD 1) of a DXIL part, or the container size (bytes 24 to 27) when it starts with
  `DXBC`. Above 16M DWORDs (64 MiB) it is refused. The internal sizes (part offsets and sizes, the program header, the
  bitcode offset and size) are checked against it. Nothing in the DDI proves the backing extends that far, and
  readability up to it rests on the runtime. shader-container
  `BuildLibraryContainer` writes a container of that DXIL part alone (of a container, its DXIL part. RDAT and the
  rest dropped), which is what the engine's DXIL front end parses (dxil-spirv `parse_container`). Program kind 6 is
  required. The export array is passed in place (layout asserted). The host gate is the harness's lib_6_3 fixture,
  whose capacity is known. The runtime's own library payload is recorded by the create's log line when first seen.
- RAYTRACING_PIPELINE_CONFIG: read as `D3D12DDI_RAYTRACING_PIPELINE_CONFIG_0075` and passed as the API's
  RAYTRACING_PIPELINE_CONFIG1.
- HIT_GROUP: copied field by field, without SummaryFlags.
- SHADER_EXPORT_SUMMARY: not passed on. For each root signature or configuration the summary associates with an
  export, one SUBOBJECT_TO_EXPORTS_ASSOCIATION names every export associated with it. An association with a
  STATE_OBJECT_CONFIG or NODE_MASK adds nothing: they hold for the whole state object. The name that identifies a
  summary export is resolved once, never broadened: a name a library lists in its export array (an exposed alias,
  plain or mangled) or a hit group's name is kept. Otherwise the unmangled name when no other summary export carries
  it. Otherwise the mangled name when no other summary export carries it (an export with one name only goes by it,
  under the same uniqueness). The listed names of every library count, whatever the others do: the engine knows a
  listed export by its listed name alone, with a NULL mangled name (`libs/vkd3d-shader/dxil.c:2367-2407`), so a
  library listing a mangled name keeps it even beside a library with no export list. Anything else is E_INVALIDARG
  without an engine call: an unresolved or ambiguous identity, an export that is not among the listed ones when no
  library exports everything, or two summary exports resolving to the same name. The engine matches an association name against an export's
  mangled or plain name (`libs/vkd3d/state_object_common.c`, `vkd3d_export_equal`), and a plain name that overloads
  share would associate with all of them. Overloads are told apart by the mangled name (Raytracing.md,
  D3D12_EXPORT_DESC. The summary node carries both names, "Shader export summary").
- EXISTING_COLLECTION: the handle must name a live COLLECTION of this device (else E_INVALIDARG). The API
  subobject carries its engine object with NumExports 0, and the importer's record takes one engine reference to it,
  released at the importer's destroy. An export list (NumExports != 0) is valid input and E_NOTIMPL for now, with a
  log line: the pinned engine indexes that list with the wrong loop variable for a deferred collection
  (`raytracing_pipeline.c:714-720`, `exports[i]` for `exports[j]`, in `d3d12_state_object_add_collection_deferred`).
  it waits for an engine revision with the fix and a restricted, reordered import control. For export identity an
  imported collection is a listing source: the names it exposed at its own create, which engine-ddi keeps as its own
  copy in the collection's record (resolved names, hit group names and what it imported), never names rebuilt from
  the summary.

Any other type: E_INVALIDARG, never passed through.

Every count read from the description is bounded: 65536 subobjects, library exports, summary nodes, summary exports in
all and associations per export, 1M associated names in all. A failed create returns E_OUTOFMEMORY, writes the reason
and the real HRESULT on `log_refusal` lines (on the debugger channel whatever the trace switches say), and leaves an
inert record that DestroyStateObject accepts. Nothing is reported through report_device_error. Each
create logs one line with the subobject types, the library form and length, the pipeline configuration and the
summary's counts, including how many export names were resolved by listed name, mangled and unmangled name.

Lifetime: what the translated description points at (the rebuilt description, the containers, the association name
arrays) must stay put until the engine's CreateStateObject returns. The engine deep-copies what it keeps
(`d3d12_state_object_pipeline_data_defer` and the parse data). engine-ddi keeps its copies until DestroyStateObject.
that is a conservative choice, not an engine requirement. Names and export arrays of the DDI description are used in
place: the runtime owns that description (Raytracing.md, "State object DDIs").

Documented, not inferred (DirectX-Specs Raytracing.md 9490-9498, revision 5a4139be): the runtime hands the driver
subobjects defined in DXIL libraries as plain DDI subobjects (the driver does not find them in the library it gets),
and converts every association, default associations included, into an explicit list of associations for every
exported function.

The engine also treats every declared root signature and configuration as a default for all exports (engine
66c98e72: `libs/vkd3d/raytracing_pipeline.c:992-1030`, priority DECLARED_STATE_OBJECT 4 from :1316-1326. Priorities
`libs/vkd3d/vkd3d_private.h:6502-6508`). The synthesized associations are explicit (EXPLICIT 6, :1251-1259) and take
precedence for every export the summary names. An absent local root association stays absent: when a
RAYTRACING_PIPELINE declares a local root signature and the summary associates none with some export, the
translation adds the device context's empty local root signature (a real engine root signature with
D3D12_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE and no parameters, created on first use, released with the context. A
failure is the create's HRESULT) and a SUBOBJECT_TO_EXPORTS_ASSOCIATION of it with no exports. That is an explicit
default (EXPLICIT_DEFAULT 5, :1257-1259): it outranks the declared defaults (`state_object_common.c:111-137` takes
the highest priority match) and yields to every explicit association, a hit group's included, which the engine takes
for the group's shaders only at a higher priority than theirs (`state_object_common.c:176-201`). Explicit empty
associations per export (6) would tie with a hit group's there and keep the empty one, so the default is the form
used. A COLLECTION is left as it is: there an absent association may be an unresolved dependency, not an absence.
The create's log line counts the exports concerned.

Inherited associations (fact M837, measured with `tools/win/d3d12ddicap` on WARP, D3D12Core.dll 10.0.26100.9278 of
the development PC). The importer's summary lists every export of an imported collection with the subobjects that
collection associated with it, as pointers into the collection's own DDI array. The runtime also leaves out of the
importer's array every declared root signature and shader configuration that no export of the importer takes: the
link of Unreal Engine 4.26's shape arrives as its collections, its state object configuration, its pipeline
configuration and the summary. A summary also associates the state object configuration with each export, and an
addition (AddToStateObject) gets a pipeline configuration that the application did not give (fact M838). The
engine already has those associations in the collection's engine object (`raytracing_pipeline.c`,
`d3d12_state_object_add_collection`: a compiled collection gives its configurations at priority INHERITED_COLLECTION
and its global root signatures as pipeline variants, and a deferred one gives its associations, the explicit ones
still explicit). So engine-ddi makes no API subobject of such an association. Each record keeps the addresses of its own
DDI array and of the arrays it inherited, from imported collections and from the parent it grew from
(`StateObjectTranslation::described`). The runtime keeps those arrays alive while the record lives (Raytracing.md,
"Collection lifetimes" and "AddToStateObject parent lifetimes"). An inherited local root signature makes its export
local for the empty explicit default. A pointer into no array of the create, of an import or of the parent is
matched by type and description in those arrays, and else refused. Before this rule, every import in the measured
shape was refused with E_INVALIDARG ("summary association outside the description").

AddToStateObject translates the addition, a description valid on its own (Raytracing.md:3781), with the same
translation as a create, and calls the engine's `ID3D12Device7::AddToStateObject` with the parent's engine object.
the parent must be a live RAYTRACING_PIPELINE of this device and the addition a RAYTRACING_PIPELINE (else
E_INVALIDARG). The engine checks ALLOW_STATE_OBJECT_ADDITIONS on both (`raytracing_pipeline.c:2866-2884`) but no
name collision, so an addition's summary export or hit group named like an export the parent exposes is E_INVALIDARG
before the engine (Raytracing.md:3787). The child's record holds engine references only: one to the parent's
engine object, and its own copy of the names the parent exposed. Nothing of the parent's record or translation,
because the runtime destroys a parent while its children live (Raytracing.md:9667-9669). Deviation from bare
forwarding: after a successful growth the bridge copies the parent's current pipeline stack size to the child. The
child starts with the parent's setting (Raytracing.md:3777), and the pinned engine gives it its computed default
instead (`raytracing_pipeline.c:2749-2752`, reached through `d3d12_rt_state_object_create` at :2846).

GetShaderIdentifier answers the engine's pointer (NULL for an unknown export), GetShaderStackSize UINT_MAX for an
unknown export, and a stack size above UINT_MAX is logged and answered as UINT_MAX (the DDI's type is 32 bits, the
engine's 64). SetPipelineState1 takes a live RAYTRACING_PIPELINE of the list's device. A collection, a failed
create's record, a null handle or another device's state object is E_INVALIDARG on the list. Both list slots record
in DIRECT and COMPUTE lists that are recording only, as the acceleration structure slots. The harness exercises the
closed-list refusal for DispatchRays, and the bundle and COPY refusals only for a build (round trip 8).

The shell's entry thunk enters its device scope from a slot's first handle. For D110-D113 that is the state object,
and `state_object_shell` answers its owner from the record (the device's ShellHooks::shell for a live record and for
the inert record of a failed create, null for storage holding no record, such as after DestroyStateObject).

INFERENCE until a lab run logs a real description (the create's log line is the instrument): that unit A's runtime
hands over the DDI form the harness builds, in particular that a 0092 driver receives RAYTRACING_PIPELINE_CONFIG as
_0075 (the header names both layouts, and WARP gets _0075 on the development PC, fact M837), that `pDXILLibrary` is a
DXIL part with SizeInUint32 as for shaders (a whole container is also accepted), and that unit A's D3D12Core.dll
10.0.22621.5415 describes collection imports as the development PC's 10.0.26100.9278 does. Measured difference: unit
A's runtime drops the state object configuration of a link and of an addition (fact M839).

Development PC witness (harness round trip 9, `tests/test-raytracing.cpp`, RuntimeBacked on the stub shell): a dxc
lib_6_3 library (`tests/fixture-raylib.hlsl`) with raygen, miss and closest, one triangles hit group with a local
root signature of one 32-bit constant, a global root signature SRV(t0) UAV(u0) and one 32-bit constant in b0 space2
(the value miss writes), in the harness's model of the DDI
form (DDI types, handles, a summary with per-export subobject pointers, no association subobject). Identifiers of
32 bytes, not all zero and different for raygen, miss and hit group. Stack sizes answered. A shader table in an
UPLOAD buffer and DispatchRays 8x8 over the scene of round trip 8, every hit writing the local root constant and every
miss 2, the 64 words exact. The library as a whole container with no export list, plus a decoy local root signature
(closest's register one word later) associated with a second `closest` summary export that shares the plain name
and carries a different mangled name: the create resolves both by mangled name, and a second dispatch through its
own table writes the word closest's own local root signature selects, 64 words exact, not the next word the decoy's
would select. The decoy has no DXIL function behind it, so this tests the naming of the associations, not a
selection among real overloads. The description handed to the engine names closest's local root signature's
association by closest's mangled name alone and the decoy's by the decoy's, neither by the shared plain name. The same
decoy without a mangled name, or with both of closest's names, is
refused (E_OUTOFMEMORY, E_INVALIDARG on the refusal line), never a broadened association. A control build that passed plain names made the engine's create fail
(8007000e).

The descriptions are checked on the host: a harness-only observer (`harness_set_state_object_observer`, compiled only
with `AMDGPU_WDDM_ENGINE_DDI_HARNESS`, null by default) copies the API description immediately before the engine's
CreateStateObject. Mixed libraries (a second fixture, `tests/fixture-raylib-b.hlsl`, one miss shader `miss_far`): the
first library lists closest by its mangled name alone, without a rename, beside the second with no export list, in
both orders. The description handed to the engine has the libraries in that order, closest's listed mangled name alone
in its local root signature's association, and raygen, miss, that mangled name and `miss_far` in the global one. A
dispatch per order writes its own record constant, 64 words exact. A control build that dropped the listed names beside
the export-all library failed both the description check and the create (8007000e, the unmangled `closest`, which the
engine does not know the listed export by).

An absent local root association: closest's local root signature (the trap) holds its constant in b0 space1 and a
second one in b0 space4, a register no global parameter has. The summary associates no local root signature with
raygen and miss. The description handed to the engine declares the context's empty local root signature last with an
association of no export (the explicit default), the same object for every create of the context, and associates the
trap with `closest` alone. Raygen and miss are in no local root association. A third dispatch with the empty default
in place writes the global 2 on all 52 misses and the record constant on the 12 hits, 64 words exact. The pixels do
not discriminate: raygen and miss read none of the trap's registers. A control build without the empty explicit
default failed the two description checks (no explicit default, one declared local root signature).

A collection-only executable: a COLLECTION of the library, then a pipeline in the measured DDI form (fact M837):
EXISTING_COLLECTION of all exports, the pipeline configuration, and a summary whose associations point into the
collection's array. The description handed to the engine carries the collection's engine object with NumExports 0,
no library, no root signature and no association. The same import with an export list (E_NOTIMPL) and a summary
association into an array neither held nor imported (E_INVALIDARG) each answer E_OUTOFMEMORY with no engine call and
the real code on one refusal line. A control build with the state-objects.cpp of bc250-win 3eca5f98 refused the
measured form (E_INVALIDARG, "summary association outside the description").
The executable's record adds one public reference to the collection's engine object (2, then 3). The collection's DDI
object is destroyed before the executable is used, and a dispatch through the executable's table writes its own
constant on the 12 hits and 2 on the 52 misses, 64 words exact. Growth: a pipeline allowing additions, its
identifiers taken and its pipeline stack size set 4096 above its computed one (0 on this PC), grown by
`fixture-raylib-b` listing `miss_far`. The child's stack size read before any set is 4096, its raygen identifier is
the parent's, and the description handed to the engine is grown from the parent's engine object with one library
listing one export and the global association naming `miss_far` alone. The child's record adds one public reference
to the parent's engine object (2, then 3). The parent's DDI object is destroyed before the child is used, and a
dispatch through a table of the parent's raygen and hit group identifiers and `miss_far`'s writes the child's constant
on every hit and 3 on every miss, 64 words exact. Refused growth, E_OUTOFMEMORY each with E_INVALIDARG on one
refusal line and no device error: from a pipeline without ALLOW_STATE_OBJECT_ADDITIONS (the engine's check, one
engine call) and an addition exporting `miss` (engine-ddi's check, no engine call). Controls, each built into its own scratch directory and the source restored and
compared after: without the stack size copy the child read 0. Without collection names as a listing source the
importer's create failed (E_INVALIDARG). Without the collision check the engine accepted the colliding addition (S_OK).
without the held reference to the collection, or to the parent, the public count stayed 2. The dispatches passed in
the last two controls: the engine's own internal references keep an imported collection and a parent alive
(`raytracing_pipeline.c:2762-2769`), so engine-ddi's held references are for the lifetime contract, not the witness's
pixels.

The shape of Unreal Engine 4.26 (The Ascent, lab trial 465). Sources: the engine's D3D12RHI of 4.26.1-release, and
the runtime's DDI form (fact M838). UE sets ALLOW_STATE_OBJECT_ADDITIONS on every collection and link when the device
reports raytracing tier 1.1 and has ID3D12Device7, and engine-ddi reports tier 1.1. Three collections, each of one
export renamed by the library's export list (`RGS_00000001`, `MS_00000002`, `CHS_00000003` in hit group
`HitGroup_00000003`) with both configurations, the state object configuration, the global and the local root
signature, then their link in the measured form. Four creates, three identifiers from the link, and a description
handed to the engine of the three imports with no association. After the collections' DDI objects are destroyed, a
dispatch through the link's table writes its own constant on the 12 hits, through the local root signature only
`CHS_00000003`'s collection associated, and 2 on the 52 misses, 64 words exact.
UE's addition onto a base pipeline (the pipeline cache finds a base with the same ray generation and miss shaders):
two new collections in the same shape (`CHS_00000004` in `HitGroup_00000004`, `MS_00000005` renamed from
`miss_far`), then AddToStateObject onto the link in the measured form (the two imports, the state object
configuration, the pipeline configuration and the summary). Three creates. The grown object gives the base's
`RGS_00000001` identifier unchanged and the two new ones. The description handed to the engine is grown from the
link's engine object, with the two imports and no association. After the new collections' DDI objects are destroyed,
a dispatch through a table of `RGS_00000001`, `MS_00000005` and `HitGroup_00000004` writes its own constant on the 12
hits and 3 on the 52 misses, 64 words exact. UE stops on any failure of either call (VERIFYD3D12RESULT), so the
E_OUTOFMEMORY clamp keeps the device but not the game.
The same round trip passes with the pinned engine and with the lab's engine 348117F1 (vkd3d-proton fork 4e9a98e9),
on the development PC's NVIDIA GPU. On unit A's RADV, the pipeline library path of an addition is not yet measured.

State object configuration (fact M839). The runtime of unit A (D3D12Core.dll 10.0.22621.5415) gives a collection its
state object configuration, but gives a link of collections and an addition none. The application's configuration
that allows additions does not reach the driver. The development PC's runtime 10.0.26100 gives it (fact M838). The
engine takes the additions flag only from a configuration subobject (`raytracing_pipeline.c:963-984` of 4e9a98e9).
`AddToStateObject` is E_INVALIDARG unless the parent and the addition both have the flag (`:2888-2907`). The D3D12
specification requires the flag on both (Raytracing.md:3785), and a pipeline that allows additions can import only
collections that allow them (Raytracing.md:3380). So `translate` adds a STATE_OBJECT_CONFIG with
ALLOW_STATE_OBJECT_ADDITIONS when the description has no configuration and the device has ID3D12Device7, in two
cases:
- An addition. The runtime calls AddToStateObject only for an application that asked for additions.
- A RAYTRACING_PIPELINE with no library and no hit group whose imports are all collections that allow additions
  (`StateObjectTranslation::additions`, set from the given configuration or from this rule).
The create's log line says "state object configuration allowing additions synthesized". A pipeline with its own
library or hit group gets no configuration. That the runtime of unit A forwards the configuration of such a pipeline
is an INFERENCE from the collections, which keep theirs. Case 7d of the harness sends the UE link and addition in the
form of unit A: no state object configuration. The engine gets one configuration with flags 4 for the link and for
each addition. The addition gives S_OK, grows from the link's engine object and keeps the link's `RGS_00000001`
identifier. A second addition (`MS_00000006`) onto the grown object also gives S_OK. In the same case, collections
without the flag give a link with no configuration, and an addition onto it is E_OUTOFMEMORY with E_INVALIDARG on one
refusal line. Case 7c also checks that a forwarded configuration reaches the engine once. A control build with the
state-objects.cpp of the parent commit failed the three unit A form checks, as unit A did (0 configurations, then
8007000e and 80004005).

Indirect ray dispatch: a command signature of one DISPATCH_RAYS argument, stride 128 (above the record's 104 bytes),
no root signature, S_OK. Two records over the first pipeline's table, 8x4 then 8x8, and the count words 1, 2, 0 and 3.
Six ExecuteIndirect variants (max 1 / max 2 with count 1, 2, 0 or 3 / max 2 without a count buffer), each into its
own prefilled result, first from an UPLOAD buffer with no INDIRECT_ARGUMENT transition before them in the list (the
engine may patch ahead of the list), then from a DEFAULT copy behind one (patched in the list). With the fork's fix
every record up to the smaller of count and maximum is traced. Rows 0 to 3 for max 1 and count 1, none for count 0,
all 64 words for the rest, the other rows at the prefill, from both buffers. One record without a count buffer is
exact on every engine. The pinned engine and the registered 106D09E5 trace the first record alone and nothing with a
count buffer, exactly the pattern the round trip reports as one SKIP line. A first version of the fix wrote the
records past the count as all zeros: zero shader table addresses lost the device on the development PC's NVIDIA GPU
although nothing was to be started (VK_ERROR_DEVICE_LOST in this round trip). The fix names a zeroed, aligned
scratch region for their tables instead.

Refusals: an unknown subobject type and a ray tracing pipeline named as an existing collection (E_OUTOFMEMORY, with
E_INVALIDARG on one refusal line), DispatchRays on a closed list and SetPipelineState1 with another device context's
state object (one E_INVALIDARG on the list). `state_object_shell` names the device's shell for a
live state object and for a refused create's inert record, and nothing once either is destroyed. VVL with
synchronization validation clean.

### Work graphs

Work graphs tier 1.0 (DirectX-Specs WorkGraphs.md. WDK 10.0.28000 d3d12umddi.h, build 0108) are engine-ddi slots in
`work-graphs.cpp`, on the engine's `ID3D12Device5::CreateStateObject`, `ID3D12StateObjectProperties1`,
`ID3D12WorkGraphProperties` and `ID3D12GraphicsCommandList10`:
- 1013 OPTIONS1_0103 WorkGraphsTier is the engine's own OPTIONS21 answer at a negotiated build of 0108 or later
  (caps.cpp). The engine answers tier 1.0 only in a process where it has work graphs on: the descriptor heap path and
  the work graph switch (vkd3d-proton device.c, `d3d12_device_supports_workgraphs`). In every other process the answer
  and the state object slot stay as before. The context reads the same answer at its creation (`work_graphs`). A work
  graph state object on a context without it is refused.
- D106 CreateStateObject of an EXECUTABLE with a WORK_GRAPH subobject (every other EXECUTABLE is a generic program).
  The runtime gives the final graph: every node with its final properties, and the entry points. The index of an
  entry point, also in GPU input records, is its position in pEntrypoints. So the API description that the engine gets
  has every DDI node as an explicitly defined node, with its final properties as overrides (final name, program
  entry, local root arguments table index, shared input, dispatch grids, and per output the final target name, sparse
  nodes and record budgets), pEntrypoints in the DDI order, and the engine's private flag
  `VKD3D_WORK_GRAPH_FLAG_DDI_ORDER_AMDGPU_WDDM` (0x80000000). With the flag the engine takes the entry points in that
  order, assigns no table index, and refuses a rename, a shared input or an output override that differs from the
  shader (E_NOTIMPL): it applies none of them. NODE_MASK 0 or 1 and the root signature associations are accepted as
  for a ray tracing pipeline. ADD_TO_EXISTING_WORK_GRAPH and AddToStateObject of a work graph are E_NOTIMPL, and so is
  a state object configuration with ALLOW_STATE_OBJECT_ADDITIONS (the engine).
- CORE_0108 pfnGetProgramIdentifier (generic-programs.cpp dispatches a work graph record here) and
  pfnGetWorkGraphMemoryRequirements are the engine's `GetProgramIdentifier` and `GetWorkGraphMemoryRequirements`.
  After the create, the record registers each program of the state object by its engine identifier, with the record
  size of each entry point. DestroyStateObject removes them before it releases the engine object.
- COMMAND_LIST_3D_0108 pfnSetProgram of type WORK_GRAPH and pfnDispatchGraph in the four modes go to the engine list.
  SetProgram admits only an identifier of a live work graph of the same device context, and the replay entry holds a
  reference to the engine state object. DispatchGraph reads its CPU inputs during the call (WorkGraphs.md), so the
  slot copies them: per input the bytes that its records span, (NumRecords - 1) * stride plus the entry point's record
  size, at most 256 MiB in all. The GPU modes pass the address. DispatchGraph without a SetProgram of a live work graph
  on the list, an entry point out of range, missing records and an unknown mode are E_INVALIDARG on the list.

Release drain rounds stay 0: an overflow of the engine's queues abandons the excess records, as before
(scratch\workgraphs\REPORT.md 8.1-8.6 measured the conformance items). The meta pipelines of work graphs are created
at CreateDevice only when the engine has work graphs on, so a process without them (DWM, every other application)
does not pay for them.

Host witness: tests\replay-test.cpp section 13 (fake engine) checks the API description, the identifier and the
memory requirements, the four DispatchGraph modes with deferred replay off and on, the copies of the CPU inputs and the
refusals. Also, tests\caps-test.cpp checks the tier at 0119, below 0108 and without engine support.

### Offline witness

The offline harness exercises the device path: copy, compute dispatch, a draw, the retirement sentinel and the
query slots above (EnginePrivateTest), and the RuntimeBacked heaps, tiled resources, acceleration structures and ray
tracing pipeline above, on the development PC with the pinned
engine DLL, also under VVL with synchronization validation. The dispatch and the draw use shaders created through
the DDI slots from containers reduced to the DDI form (dxc for a cs_6_0 DXIL program and a cs_6_5 ray query, fxc
for vs_5_0 and ps_5_0 DXBC programs), an element layout by register and DDI state objects. The ray tracing pipeline uses
a dxc lib_6_3 library's DXIL part in a DDI state object description. The reduction is the harness's model of the
runtime, not a measurement. The lab has yet to record the runtime's own payloads.
