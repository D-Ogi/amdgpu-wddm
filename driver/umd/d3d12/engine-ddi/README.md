<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# engine-ddi: D3D12 DDI slots on the vkd3d-proton engine

Status: boundary r4 (2026-09-29): r3 (the adapter caps path, reserved resources and tile mappings) plus the
linear primary on engine ABI 1.3. The static library
`engine-ddi.lib` builds with `tools/build/build-engine-ddi.ps1`, and [INTEGRATION.md](INTEGRATION.md) says what
the shell calls and when. The engine ABI header is included by path from the pinned vkd3d-proton fork checkout
([engine-abi.json](engine-abi.json)).

## What it is

This directory translates D3D12 DDI 0092 slots into calls on the engine's ordinary `ID3D12Device`,
`ID3D12GraphicsCommandList` and `ID3D12CommandQueue` objects. The engine is `amdgpu_wddm_vkd3d.dll`. See
[the engine design note](../../../../docs/archive/design/d3d12-ddi-engine.md).

The work is split between engine-ddi and the native12 shell in this directory's parent:
- **engine-ddi** handles resources, descriptors, root signatures, shaders and pipelines, command pools and lists,
  queries, state objects, and the caps payload builders.
- **The shell** keeps the adapter, device state, FillDDITable composition, queues and their WDDM contexts, fences,
  allocation and residency callbacks, the DXGI table, present and registration.

[SLOTS.md](SLOTS.md) lists the owner and phase of every slot: 173 engine-ddi, 30 shell, including the shell's
override of `pfnPresent`. Beside those tables engine-ddi fills one optional table, the two-slot render pass table
`D3D12DDI_TABLE_TYPE_0043_RENDER_PASS`, which the shell publishes only while the adapter reports a render pass
tier (SLOTS.md, "The render pass table").

## The boundary, in `engine-ddi.h`

**DeviceContext.**
- The shell creates one in CreateDevice, after the engine device exists, and destroys it in DestroyDevice.
- engine-ddi finds it from a `D3D12DDI_HDEVICE` only through the shell's `ResolveDevice` hook. It never reads
  `native12::Device`.
- `destroy_device_context` with live objects returns S_FALSE and their count, and leaves the context and its
  engine reference intact, because those records still point to it. There is no abandon operation. Terminal
  device loss would need a separate reviewed addition that says how every record stops using the context.

**ShellHooks.**
- Device and list error reporting, and the device-loss query. Sticky-loss policy stays with the shell.
- Command-list table binding: the shell keeps the `hRTTable` values and calls `pfnSetCommandListDDITableCb`.
- Heap memory: `allocate_memory`, and `free_memory`, which returns an HRESULT.
- Hooks run only on the thread of a DDI call into the device, during that call, and never re-enter engine-ddi.
  Two DDI threads may call them at once. engine-ddi holds no lock of its own while it calls one. A replay worker
  (below) calls none of them.

**MemoryMode.**
- `RuntimeBacked` is the only native mode. Every heap's memory is a runtime allocation that hosted RADV has
  imported into the engine's VkDevice. A failed allocation fails the create. There is no fallback.
- `EnginePrivateTest` exists for the offline harness only. It is refused unless the implementation is compiled
  with `AMDGPU_WDDM_ENGINE_DDI_HARNESS`.

**Memory domains.**
- *Heap memory*: one `ImportedMemory` record per heap, shell-owned from the moment `allocate_memory` succeeds.
  `MemoryRequest` carries the runtime owner the DDI supplied: the fourth argument of `pfnCreateHeapAndResource`
  (a `D3D12DDI_HRTRESOURCE`), the heap's for a heap and the pair's for a committed resource. engine-ddi never
  invents one.
- `ImportedMemory::gpu_va` is a completed, checked mapping, filled by the shell only after
  MapGpuVirtualAddress and residency have completed. 0 means no VA, and any use that needs one fails with
  E_INVALIDARG.
- *Internal memory*: what the engine's VkDevice allocates for itself (descriptor heap backing, rings, scratch,
  query pools, engine-ddi's retirement fences). Device-owned lifetime and residency through the device's
  callbacks. Never an `ImportedMemory` record and never a standalone KMT allocation. engine-ddi does not
  allocate it.

**Heaps and resources.**
- A heap-only create makes one allocation.
- A committed resource is a dedicated allocation, a heap made from that memory, and a resource placed at 0.
- A placed resource uses the existing heap's memory, holds a reference on it, and never allocates.
- Placement is checked before the engine is called, with E_INVALIDARG on any mismatch:
  - the D3D12 placement alignment and heap bounds.
  - the heap's allowed resource categories.
  - in RuntimeBacked, the size and alignment of the import. The engine's `CreateHeapFromMemory` (ABI 1.2 V10)
    checks the Vulkan memory type and refuses one it would not pick for the heap.
- Aliasing follows D3D12, and aliasing barriers go to the engine unchanged.
- Enhanced barriers are reported from the engine's own answer and reach it through L68 `pfnBarrier`, which
  regroups the DDI's one flat tagged array into the API's groups of one type, in the order the DDI array gave
  them, and splits a call with more groups than the engine takes at once (SLOTS.md).
- A reserved resource (neither a heap description nor a base resource) is the engine's CreateReservedResource1
  or 2 and has no memory of its own: `object_allocation` answers S_FALSE for it. `tiles.cpp` binds its tiles to
  heap records through the engine queue (`update_tile_mappings`, `copy_tile_mappings`) and fills GetMipPacking
  and CopyTiles.
- In RuntimeBacked every heap is an engine heap made by `CreateHeapFromMemory` over the shell's `ImportedMemory`,
  for all three shapes. MapHeap and UnmapHeap go to the engine's V10 MapHeap and UnmapHeap. The offline harness
  round-trips a committed and a placed buffer on imported memory word for word (INTEGRATION.md). Whether the
  runtime's own heap shape matches the harness's is still a lab question.

**Release sequence of heap memory.** It runs once, when the last user of a heap has been destroyed.
1. Retirement. A final COM Release does not prove that the GPU has finished. engine-ddi keeps ownership in a
   deferred-release record until every engine queue of the device has completed the work submitted before the
   destroy. It reads that from its own fence on each engine queue, signalled after every
   `execute_command_lists`. If a queue is destroyed first, its part retires only if its fence reached the
   recorded value. Otherwise the record stays pending and counts as live.
2. The engine's final Release of its heap. The engine never frees borrowed memory.
3. `free_memory`: the shell releases its Vulkan import. engine-ddi calls it exactly once and never retries. A
   failure is reported through `report_device_error`, and the shell keeps its record, handle and cookie.
4. The runtime deallocation, by the shell, on the same thread.

Steps 2 to 4 run only on the thread of a DDI call into the owning device while its runtime device exists:
- the call that makes the last destroy, if the work has already retired.
- otherwise the first later DDI call that observes retirement or reaps a watermark-deferred replay release:
  `execute_command_lists`, `pfnCreateHeapAndResource`, `pfnDestroyHeapAndResource`, `present_frame`, command-list
  drains, object destroys, `destroy_engine_queue` or `destroy_device_context`.

They never run from an engine thread or callback: INLINE mode has no engine threads, and the only threads
engine-ddi starts, the replay workers below, make engine command-list calls and nothing else.

With `set_release_policy`'s `two_phase` (the shell's default since adapter107, M15.8) step 1 has two phases:
when the destroy's own marks are reached, every engine queue's current mark is recorded once more and the
release waits for those as well, so a submission made between the destroy and the release is covered. A
release with no mark at the destroy waits for one such second phase too. An idle queue's mark is already
retired, so the hold ends at the next retirement point. A busy queue holds the memory about one more frame.
Nothing waits on the CPU: both phases read the queues' state words and fences at the retirement points above.

**Deferred command-list replay.** `set_replay_policy`, off by default. The shell turns it on with the
`deferred-replay` experiment (adapter108). Topology, drains and the ownership rules R1 to R6 are in `replay.h`.
- Off, every recording slot calls the engine list on the calling thread, as before: no ring, no thread.
- On, a slot still checks, translates and reports on the calling thread, then writes the engine call into
  that thread's ring: the engine list, a lambda that captures values only, and copies of every array the engine
  reads through a pointer. CPU descriptors the engine reads at record time (render targets, clears) are copied
  into the ring's own non-shader-visible heaps. Encoding allocates nothing. A full ring makes the producer wait,
  counted.
- One ring per (device, recording thread), each with one worker thread that makes the engine calls in order, up
  to the policy's cap (the shell: 8 rings of 4 MiB). A new recording thread first takes over a ring whose
  thread has exited. A thread beyond the cap records directly.
- A list's pending calls replay before its Reset, ExecuteBundle, ExecuteCommandLists and destroy, and before it is
  recorded on another ring or directly. Close is the list's last entry and replays on the worker. Every ring replays
  before the destroy of adopted or linear backings, presented sources, state objects, a command pool's reset or
  destroy, and SetPipelineStackSize. Destroys of ordinary non-adopted resources, heaps, and pure COM objects defer
  release behind each active ring's published watermark and are reaped on DDI threads. Each drain kind is counted with
  its wait time in the `replay` summary lines.
- A worker runs at its owner thread's priority. A drain that waits past its spin lifts it one level above the
  waiting thread until the last such wait ends (the waiter is blocked on the worker's calls).
- Diagnostics: a summary at close 64 and then at the first Close 10 s after the last (calls, waits and time per
  drain kind, waits of 1, 10 and 50 ms or more and the longest per kind, the longest stretch a wait saw without
  the worker finishing an entry, with that entry's rva, workers found asleep, and priority lifts), and one key=value
  `replay long-wait:` line per ring wait of 20 ms or more (kind, waiter and worker levels, bytes behind and run,
  the worker's CPU time during the wait, its stuck stretch), and one `frame stall:` line per frame of 100 ms or
  more between two of the shell's presents (`present_frame`): the frame's ring waits by drain kind as count/ms, the
  latest long wait's length and entry, the pipeline waits and consumer compiles of the frame. A long frame whose
  waits are small was long for a reason the shell does not time. The optional `log` hook gets every replay line
  too. The shell writes them to a file with the `replay-log` experiment (`../replay-log.h`).
- The worker calls no hook and makes no context operation. The shell's `worker` hook runs it in a scope that
  admits only the runtime callbacks recording needs. `drained`, on a DDI thread after a drain, reports a device
  removal a worker saw.
- `replay-test.exe` checks exactness against direct recording, order, every drain, backpressure, teardown,
  multithreaded recording with destroys, the worker's priority and the diagnostics through the log hook. The harness's `--deferred-replay` run repeats every harness check with
  the policy on.

**Asynchronous pipeline compilation.** `set_pso_policy`, off by default. The shell turns it on unless the
`async-pso-off` experiment says otherwise (BD-158). The ownership rules P1 to P5 are in `pso-async.h`.
- Off, `pfnCreatePipelineState` makes the engine's pipeline on the calling thread, as before: no job, no pool.
- On, the slot still checks, translates and refuses on the calling thread, then copies every byte the engine
  create reads into a `PsoPlan` (the subobject stream, each program's bytecode, the input layout with its
  semantic names, the stream-output entries and strides, the view-instance locations, and one reference on the
  root signature), queues it and returns `S_OK`. A plan that cannot be made leaves the create synchronous.
- One process-wide pool, `workers` threads (the shell passes `0` for the capped default of `min(4, max(2, cpus / 2))`
  threads at `THREAD_PRIORITY_BELOW_NORMAL`, temporarily raised to `THREAD_PRIORITY_NORMAL` while an urgent consumer
  waits), joined by the last device that leaves. Nothing is joined in `DllMain`.
- Every consumer of the pipeline resolves its job first: `SetPipelineState`, a library store, a destroy and the
  device's own teardown. A job no worker has started is run on the consumer's thread. A running one is waited
  for on a pool-global word with a bounded `WaitOnAddress`, so a lost wake is a latency and never a hang. The
  wait is on the recording thread, not in a replay worker: a ring is in order, so a worker held inside a compile
  would hold back every later call of its thread.
- A compile that fails after the `S_OK` is logged once and refused at every use: no bind is recorded, and the
  code goes to the recording list (`report_list`), so no draw runs with a pipeline the engine refused.
- A store into a pipeline library records the pipeline and its index. The engine's `StorePipeline` is made at the
  first `CalcSerializedLibrarySize` or `SerializeLibrary`, or at the pipeline's destroy, because only those read
  the blob. A library load stays synchronous: its `E_INVALIDARG` on a miss is the application's own signal.
- Counters per device, written to the shell's log: creates queued, creates kept synchronous, jobs run by a
  worker, jobs run by a consumer, waits with their total and longest time, failures, and jobs ended without a
  create. Three print sites, each named in the line as its reason. The first is the device's destruction. The
  second is every `summary_period_ms` (the shell: 30 s), written by a DDI thread that passes, and only while a
  counter moved since the last line, so a device that binds compiled pipelines alone stays quiet. The third is
  `pso_detach_summary` from the shell's `DllMain` at a `DLL_PROCESS_DETACH` that is not a process exit, for the
  game that never destroys its device at all (Death Stranding). That last site writes only what the counters
  hold: it joins nothing, waits for nothing, allocates nothing and tries the pool's lock instead of taking it.
- `pipeline-stream-test.exe` checks the policy's refusals, that an asynchronous create makes no engine call
  before the consumer, that its subobject stream is the synchronous one byte for byte (addresses excluded), 64
  creates from one thread and from four, a destroy before any use, a consumer that arrives before any worker, a
  failure after the `S_OK`, a device destroyed with a job still queued, the deferred store, the cost of the
  warm path, the periodic line against a clock the test moves itself, and the detach line of a device that is
  never destroyed.

**Shaders.**
- The DDI payload is the bare program (DXBC tokens, or the DXIL part) with its length in DWORD 1, and
  register-only signatures. That the buffer holds exactly that many DWORDs is an inference from the SAL
  annotation `_In_reads_(pShaderCode[1])`. No runtime payload has been measured.
- Every create-shader slot rebuilds the container the engine compiles with
  [shader-container](shader-container/README.md) `BuildContainer`, which reads no further than that length:
  hull and domain programs with the Tessellation signatures, a mesh program with the Mesh signatures (vertex
  outputs and primitive outputs), an amplification program with none, the others with Standard. A mesh or an
  amplification container takes its names from the program's own DXIL metadata, because the engine links a mesh
  pipeline by semantic name. The container stays in
  engine-ddi's own allocation until DestroyShader. A failure is logged and reported through
  `report_device_error`: E_NOTIMPL for a program the reconstruction cannot represent, E_INVALIDARG for a broken
  payload, E_OUTOFMEMORY.
- Every rasterizing pipeline, graphics or mesh, goes to `ID3D12Device2::CreatePipelineState` as a subobject
  stream. That entry is the only one that carries the AS and MS stages of a mesh pipeline, the
  `DepthBoundsTestEnable` of the depth-stencil state (L52) and the view instancing description (L57). A compute
  pipeline keeps `CreateComputePipelineState`. A mesh pipeline also has the pixel program's container rebuilt for
  the mesh program's names, and `pfnDispatchMesh` forwards to `ID3D12GraphicsCommandList6`. 1006 reports a mesh
  shader tier only when the engine's OPTIONS7 answer does, a depth bounds test only when its OPTIONS2 answer
  does. ViewInstancingTier stays at 0: the backend cannot represent repeated render-target layers with distinct
  viewports, which every supported tier admits.
- CreatePipelineState gives the engine the container bytes, names input elements from the vertex program's
  rebuilt input signature (`InputLayoutSemantic`) and stream-output entries from the last stage before
  rasterization (`StreamOutputSemantic`). The element layout, blend, rasterizer and depth-stencil states keep
  their descriptions until then. A gap in a stream-output declaration reaches the engine as a NULL
  SemanticName, which the pinned r4 engine takes (INTEGRATION.md).
- A pipeline library (D85 to D90) is the engine's own `ID3D12PipelineLibrary1`, created from the blob the runtime
  hands in and serialized back in the engine's shape. The DDI's `UINT` pipeline index travels to the engine's
  string names as eight upper-case hexadecimal digits, so a create payload that names a library loads the stored
  pipeline instead of compiling one. `pfnSerializeLibrary` is given no buffer size, so the library remembers what
  the last size query answered to each calling thread and refuses a serialize that has none of its own behind it.
  Every refusal of these creation slots is clamped to a code the runtime admits, the two codes of a stale blob
  included. No capability reports any of this,
  and `DriverManagedShaderCachePresent` does not count them: an application's library is the application's cache
  (INTEGRATION.md, SLOTS.md).
- The harness creates a DXIL compute program (dxc) and a DXBC vertex and pixel program (fxc) through these slots,
  from containers reduced to the DDI form, and checks the dispatch and the draw word for word. The reduction is
  the harness's model of the runtime, not a measurement.

**Engine parts of shell-owned mixed slots.**
- `create_engine_queue` and `destroy_engine_queue`: the shell creates the context first, and the engine binds its
  VkQueue to it through the engine's BindQueue service. engine-ddi adds a retirement fence per queue.
- `execute_command_lists`: synchronous. Everything is on the bound context on return.
- `present_allocation`: gives Present the runtime allocation of a linear surface that this device made. For the
  destination of a copy it is `present_destination_allocation`.
- `object_allocation`: gives MakeResident and Evict the allocation behind a heap or resource (a placed one: its
  heap's). Descriptor and query heaps are engine-internal and always resident (S_FALSE), and a reserved resource
  has no memory of its own (S_FALSE).
- `update_tile_mappings` and `copy_tile_mappings`: the engine parts of the queue slots Q3 and Q4, on the queue's
  submission lock, each followed by the queue's retirement signal.

**Caps.**
- GetCaps comes before any device (lab run M768). `query_adapter_caps` asks the engine once through ABI 1.2
  QueryAdapterCaps (V11), with the create info the shell will pass to CreateDevice. The engine answers
  D3D12_FEATURE_* queries under its own device policy, with no VkDevice. `AdapterCaps` keeps those answers and
  nothing of engine-ddi's own.
- There is no temporary engine device in the native driver, and no harness-only caps source.
- `build_caps` maps each answered type from the engine's answers or a documented constant (the table in
  INTEGRATION.md). It writes only exact 0092 payload sizes, never a prefix. A wrong size is E_INVALIDARG and an
  unanswered type E_NOTIMPL, both logged with type and size.

**Records.**
- Every object's runtime-owned storage starts with a 24-byte header: a type tag, flags, one engine reference and
  the creating device.
- Destroy releases what the record holds and poisons the tag. Use through another device is refused.

## Review of r1 and what changed

Review 596 of r1 raised six points. r2 answers each:
1. Context teardown: S_FALSE keeps the context, and there is no abandon operation.
2. `free_memory`: returns HRESULT, is called exactly once, and follows the release sequence.
3. Placed resources and allocation: covered under heaps and resources.
4. Caps: come from an adapter query, not an engine device.
5. Internal memory: its own domain.
6. Shaders: no container synthesis in the native intake.

Two clarifications were added after the review:
- retirement before `free_memory`, on a DDI thread.
- the runtime owner in `MemoryRequest`, and `gpu_va` as a completed mapping.

r3 replaced the r2 caps declarations (`EngineCaps`, `collect_caps`) with `query_adapter_caps`,
`free_adapter_caps` and `build_caps` over the engine's QueryAdapterCaps answers.

Answer 6 no longer holds: the native intake now rebuilds containers with shader-container, whose offline control
rebuilt the fxc and dxc containers of eight cases byte for byte before it was wired in. The boundary did not
change. Only the comment on shaders in `engine-ddi.h` did.

## Gate

`tools/build/build-engine-ddi.ps1` is the recipe for what the shell links. It needs no engine DLL and no GPU.
With `-Device` it builds the harness and `caps-test.exe` instead, and runs them on a GPU of this PC with the released
engine DLL. `release-sources.json` names that DLL. The gate `d3d12-device` of `tools/quality/quick.ps1` does this in the
full profile.
1. The engine ABI header's SHA-256 must equal the pin in `engine-abi.json`.
2. `engine-ddi-header-test.cpp`, built with the shell's flags (`/std:c++20 /W4 /WX`, SDK `d3d12.h` with WDK
   `d3d12umddi.h`, the Vulkan headers and the engine ABI header). It checks that the header is self-contained,
   boundary revision 3, unique record tags, table sizes 976 and 560, the pinned struct layouts, the signatures of
   `free_memory`, the caps functions, the tile mapping calls against the Q3 and Q4 slot types and
   `pfnCreateHeapAndResource`, and the ABI 1.2 header.
3. `engine-ddi.lib` compiled with `/analyze` under the same `/WX`, with no `harness_` symbol in it.
4. `tests/native-policy-test.cpp`: EnginePrivateTest refused, both tables filled, the render pass table filled and
   a null or short render pass table refused with nothing written, the answers of `pfnCheckSubresourceInfo`
   for a buffer, a linear primary, an image of unknown layout, a bad subresource index and an unknown handle, the
   private sizes and the refusal codes of the pipeline library slots, and the `DXGI_ERROR_NOT_FOUND` answer of
   `pfnRetrieveShaderComment`.
5. `tests/caps-test.cpp` against a stub engine: GetCaps 1074 with 8 bytes and 1007 with 4 bytes, and every
   other answered type at its exact size. With `--engine` it runs `query_adapter_caps` on the real DLL.
6. `tests/pipeline-stream-test.cpp` against a fake engine device: a rasterizing pipeline takes
   `ID3D12Device2::CreatePipelineState`, the stream it writes is one the engine can read, every state of the
   DDI payload arrives, DEPTH_STENCIL1 and VIEW_INSTANCING included, and a pipeline library round-trips through
   create, store, size, serialize and load with the index's name on both sides.
