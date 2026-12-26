<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# shader-container: shader containers rebuilt from the D3D12 DDI

**Status: engine-ddi's native shader intake.** Every engine-ddi create-shader slot rebuilds its program's container
with this code, and CreatePipelineState names input elements and stream-output entries with its helpers
(`../pipelines.cpp`, and engine-ddi `INTEGRATION.md`, "Shaders and pipelines"). The container is what the vkd3d-proton
engine needs, rebuilt from what the D3D12 DDI gives a user-mode driver, so that the engine renders exactly what it
renders from the compiler's original: for the DXBC and DXIL cases below, on the development PC, it does. The DDI form
is still a model of the runtime: no runtime payload has been measured.

## The problem

vkd3d-proton compiles DXBC and DXIL alike through dxil-spirv (`libs/vkd3d-shader/vkd3d_shader_main.c:212-215` at
7bfcd7f0), which takes a full container with named signatures. The D3D12 DDI gives less (WDK 10.0.26100
`d3d12umddi.h`):

- `D3D12DDIARG_CREATE_SHADER_0026::pShaderCode` is the program, not a container. DXBC: the token stream (VerTok,
  LenTok in DWORDs with both tokens, instructions). DXIL: the DXIL part, a `DxilProgramHeader` whose first two
  DWORDs have the same layout (ProgramVersion with major 6, SizeInUint32), then the LLVM bitcode.
- Signatures arrive as `D3D12DDIARG_SIGNATURE_ENTRY_0012` arrays: system value, register, mask, stream, component
  type, minimum precision. No semantic names.
- Input layouts (`InputRegister`) and stream-output declarations (stream, slot, register, mask) name registers.

## What it does

`BuildContainer` checks the program and its entries, then writes `ISG1`, `OSG1`, `PSG1` (hull, domain and mesh)
and the program part (`SHEX`/`SHDR`, or `DXIL`) copied unchanged, with the checksum computed as fxc computes it (dxc's
signed digest is the same function: the test recomputes both). DXBC names are a pure function of the entry, so a
vertex output, the pixel input it feeds and an input layout agree without seeing each other (DXIL: see below):

| Entry | Name, index |
|---|---|
| system value | its `SV_` name. Tessellation factors: the edge or inside index (isoline: 0 density, 1 detail, as fxc) |
| pixel output without a system value | `SV_Target<register>` |
| anything else | `BC250_R`, index `register * 4 + first component` |
| the same on gs_5 output streams 1 to 3 | `BC250_S<stream>R`, same index |

`ProgramDesc::slot` says which program kind the entries belong to: `Slot::Standard` is the vertex, hull, domain,
geometry, pixel and compute path above, `Slot::Mesh` a mesh program (DXIL kind 13, vertex outputs in `output` and
primitive outputs in `patchConstant`) and `Slot::Amplification` an amplification program (kind 14). A mesh pipeline
cannot use the synthetic names: dxc gives a mesh program's primitive outputs a register space of their own, which
starts again at register 0, while the pixel input signature is one flat space ordered by the pixel program's
parameter declarations, so two different outputs would get one name. For both mesh slots, and for the pixel program
of a mesh pipeline (`BuildMeshLinkContainer`), every entry therefore takes the name and index of the program's own
`dx.entryPoints` metadata, matched to the entry by register row, first component and stream. An entry with no
element in the metadata keeps its synthetic name.

A DXIL signature can repeat one row (BD-286). An older dxc writes a mesh vertex array without a struct
(`out vertices float4 v[4] : SV_POSITION`) as one metadata element with the semantic indices 0 to 3 on one row,
and its `OSG1` has one row for each index, all on register 0 with the same mask. The runtime passes these rows as
DDI entries. Eight of the 14 mesh programs of the vkd3d-proton mesh tests have such rows, and no other program of
its committed test shaders has them. dxc 1.8.2502 writes one row for the same source. For a DXIL program,
`BuildContainer` and `BuildMeshLinkContainer` drop an entry only when the metadata proves that it repeats one
element: an earlier entry is equal in register, mask, stream, system value, component type and minimum precision,
and an element of one row on that register, on exactly those components and of that stream has more semantic
indices than the number of earlier equal entries. The metadata names all of them alike, so the chunk gets one row.
The merge runs once. Equal entries without that proof (two elements, or more entries than indices), and an entry
that shares only some components with another entry, are still refused. Geometry outputs are not merged, because
the runtime can give all their entries stream 0. DXBC entries are not merged: fxc writes no repeated rows.

A DXIL program on `Slot::Standard` is named from its metadata in the same way. Only the inputs of a vertex program
keep the synthetic names, because `InputLayoutSemantic` gives those names to the input layout. Stream output needs
the metadata names. dxil-spirv reports each output to the stream-output remapper by its metadata name, and the
engine's canonical capture declaration and rasterized-stream mapping take their names from `OSG1` and `ISG1`
(`libs/vkd3d/state.c`, `d3d12_partial_so_capture_desc` and `d3d12_partial_so_map_raster_inputs`). With synthetic
names, a generic output did not match its capture entry, and an output on geometry stream 1 to 3 (`BC250_S<n>R`)
did not match the pixel input that it feeds (`BC250_R`). The pipeline then failed with `E_INVALIDARG`.

`InputLayoutSemantic` and `StreamOutputSemantic` turn the DDI's input elements and stream-output entries back into
semantics. For a DXIL program `StreamOutputSemantic` returns the program's own names, read from the `dx.entryPoints`
metadata by `dxil-metadata.cpp` (a minimal LLVM 3.7 bitstream reader: module values, module constants, module
metadata, with function bodies skipped by length): dxil-spirv hands the stream-output remapper the metadata name of
each output (`dxil_converter.cpp:4984-4985` at dxil-spirv cf45549d), not the container's.

`Status::Unsupported` (`E_NOTIMPL`) refuses well-formed input the reconstruction cannot represent,
`Status::InvalidArgument` (`E_INVALIDARG`) a broken DDI contract. Reads stay within LenTok (SizeInUint32) and the
capacity the caller passes.

## What a DXIL container needs

Citations are vkd3d-proton fork 7bfcd7f0 and its dxil-spirv c5e5522a, unless marked.

| Part | Needed | Why |
|---|---|---|
| header | yes | `DXBC` magic, version 1, size, part offsets (`libs/vkd3d-shader/dxbc.c:118-133`, `dxil_parser.cpp:443-453`). The checksum is ignored (`dxbc.c:124-125`) but written anyway |
| `DXIL` | yes | the program: dxil-spirv reads only this part's bitcode (`dxil_parser.cpp:482-494`, `76-99`, and `dxil_spirv_c.cpp:440, 448`) |
| `ISG1`, `OSG1` | yes | vkd3d-proton reads them for DXIL too (`dxbc.c:249-277`). It links stages by name, index, stream and register (`libs/vkd3d/state.c:5810-5843`, `5185-5259`). It checks the input layout and takes the attribute location from the `ISG1` register (`state.c:5848-5858`, `5299-5328`, `5944-5948`). It checks the blend state against `OSG1` (`state.c:5877`). dxil-spirv parses them strictly (`dxil_parser.cpp:101-146, 500-514`) but compiles from the metadata |
| `PSG1` | hull, domain, mesh | patch-constant linkage (`state.c:5795-5808`, `dxbc.c:283`). dxil-spirv skips it (`dxil_parser.cpp:516-517`). A mesh program's primitive outputs are the same part. vkd3d-proton links them to the pixel inputs by name and index (`state.c`, `vkd3d_validate_mesh_shader_io_signatures`). dxil-spirv remaps the pixel inputs by semantic (`stage_io_map_ms_ps`) |
| `SFI0`, `PSV0`, `STAT`, `HASH`, `RDEF`, `RTS0`, `PRIV` | no | skipped by dxil-spirv (`dxil_parser.cpp:497-532`, and `STAT` only for reflection, `:483-487`). Root signatures come from their own DDI |
| `RDAT` | no | libraries only (`dxil_parser.cpp:534-540`), out of scope |

Vertex input locations and varyings come from the metadata start rows (`libs/vkd3d-shader/dxil.c:401-407` at
c5d9d85f, and dxil-spirv `emit_stage_output_variables`), which equal the `ISG1`/`OSG1` registers dxc writes, so the
synthetic vertex input names link as they do for DXBC.

## Reuse and deviations

Ported from our own D3D11 engine writer (DXVK fork, `src/ddi/ddi_shader.cpp`). Chunk layout, checksum and MD5 are from
dxbc-spirv. Deviations from the D3D11 code:

- `ISG1`/`OSG1`/`PSG1` instead of `ISGN`/`OSGN`/`OSG5`/`PCSG`: keeps minimum precision and the stream, which
  vkd3d-proton compares between stages.
- DXBC input read masks come from the `dcl_input*` declarations (equal to fxc's for all 77 registered inputs
  below). DXIL is not scanned: its read masks are "all components", which the engine does not read.
- Isoline tessellation factors: index 0 density, 1 detail, as fxc writes them (the D3D11 writer has them reversed).
- gs_5 streams 1 to 3 get their own name (`BC250_S<n>R`): 7bfcd7f0 resolves stream-output entries by name and index
  only (`dxil.c`, `dxil_output_remap`). The fork branch `amdgpu-wddm/so-hole-fix` (c5d9d85f) compares the stream
  too. The names stay for engines without it.
- When all geometry output entries say stream 0 (whether the D3D12 runtime fills `Stream` is not measured), streams
  are derived from the `dcl_stream` blocks, or for DXIL from the metadata streams. The test checks that this gives
  a byte-identical container.
- DXIL only: 16- and 64-bit component types (dxc gives `min16float` FLOAT16 with minimum precision FLOAT_16) and
  `SV_Barycentrics`, `SV_ShadingRate`, `SV_CullPrimitive` are accepted.

## The offline control

`tools/build/build-generic-signature-test.ps1` is the tracked, GPU-independent generic-program gate. The
standard `build-engine-ddi.ps1` recipe runs it, but not with `-Device`. It compiles 23 DXC fixtures and
compares original signatures and DXIL bytes with reconstruction from both a raw DXIL part and a whole container.
The cases include signed/unsigned integer and float minimum precision, native 16-bit types, all three tessellation
domains, geometry streams, clip/cull distances, coverage, and depth outputs. Four compiler controls require DXC to
reject signed/unsigned 64-bit integer and double shader interfaces. Those controls do not claim GPU support.

The gate records compiler identity, DXC hashes, exact shader arguments, source hashes and output hashes in
`generic-signature-manifest.json`. `test/hlsl/generic-widths.hlsl` and `generic-system-values.hlsl` supply the
width and system-value cases. The comparison includes names, indices, system values, component types, registers,
masks, streams and minimum precision. It excludes read/write usage masks because the reconstruction deliberately
uses conservative masks.

The same script builds `test/mesh-repeat-test.cpp` and runs it on `test/hlsl/mesh-repeat.hlsl` (`ms_6_5` and
`ps_6_5`, and `gs_6_5` with two streams). It first checks the rule on its own with entries and elements made in the
test: four equal entries of an element with four indices become one, and a fifth entry, an element with one
index, two elements on the same components, an element on other components, of another stream or of two rows, and
registerless entries are all kept. For each mesh and pixel program it then passes the rows as the runtime does.
The rebuilt chunks must have the original registered rows without the repeats, and four more copies of row 0
than the metadata proves, or a copy of row 0 with fewer components, must be refused. The rows of the geometry
program on stream 0 must all be kept. `--ms-any` and `--ps-any` run the same checks on other containers, for
example the compiled shaders of a test suite. `--any` builds any DXIL program on its own slot and fails on an
"overlaps entry" refusal.

`test/shader-container-test.cpp`, run by `scratch\m15\shader-container\build-run.ps1` (outside the repo) with the
D3D12 shell's flags (`/std:c++20 /W4 /WX`), on the development PC through the Vulkan loader, no window:

1. **Originals.** `test/hlsl`, compiled from Windows SDK 10.0.26100 by fxc (SHA-256 05DCA4E4..., d3dcompiler_47
   EC07559E...) for shader model 5 and by dxc 1.8.2502.11 (239921522) for shader model 6.0, signed by its
   dxil.dll (dxc.exe EF3B6B3B..., dxcompiler.dll DC00A322..., dxil.dll 13E1679A..., with the full hashes in the run's
   `cso-manifest.json`).
2. **Reconstruction.** Each container is stripped to its program part and DDI entries without names, then
   rebuilt. The DDI form is this test's model of the runtime, not a measurement: system value from the element's
   name (tessellation factors split by index, while `SV_Target`, `SV_Depth` and the like become undefined), register,
   mask, stream, component type and minimum precision copied. Input layouts and stream-output declarations go to
   registers the same way, then back. For DXIL the metadata reader is checked against every registered entry of
   dxc's `ISG1`/`OSG1`/`PSG1` (name and index on register, component and stream).
3. **Comparison.** Both go through the engine (`amdgpu_wddm_vkd3d.dll` of fork 7bfcd7f0, SHA-256
   4FFA7493DD818E3B3AB0BA3D988AFC05BDBCBC234726EFC52C54CA37890E833C, its ABI 1.2 header), one fresh
   `ID3D12Device` per run, offscreen targets and buffers, readbacks compared byte for byte. The stream-output cases
   run on c5d9d85f (E6B8168E8FF60936D2C05136072F4FF15A51691DA4A38A66C74DDB1D1B9714A7), which takes holes, and
   pass the hole through.

Run dxil-r03, 2026-09-28, NVIDIA RTX 4090, 416 checks, 0 failed, 22.7 s. Every case: original vs reconstructed
byte-identical, for the fxc (`_5_x`) and the dxc (`_6_0`) build of the same source:

| Case | Covers | fxc | dxc |
|---|---|---|---|
| vsps | packed varyings, differing registers and masks, SV_VertexID, SV_InstanceID, SV_Position, SV_IsFrontFace, SV_Target0/1/3, min16float, uint and int varyings, per-instance data | match | match |
| depth | SV_Depth, SV_ClipDistance0, SV_PrimitiveID in the pixel program only | match | match |
| gs_streams | streams 0 and 1 into two stream-output buffers, registers reused across streams, a hole, a partial entry, filled sizes | match | match |
| tess_tri | SV_TessFactor 0-2, SV_InsideTessFactor, user patch constants packed next to them | match | match |
| tess_quad | SV_TessFactor 0-3, SV_InsideTessFactor 0-1 | match | match |
| tess_isoline | SV_TessFactor 0-1 | match | match |
| cs50 | groupshared, thread IDs, root constants, root UAVs, atomics | match | match |
| cs51 | register spaces | match | match |

Mismatch controls, detected for both builds: M1 puts COLOR3 and TEXCOORD2 of vsps on each other's input register
(5806 bytes of render target 0 differ). M2 declares a gs_streams stream-output entry on register 0 instead of 1
(33 bytes of buffer 0 differ).

## Unsupported, and refused

- `Unsupported`: class linkage (no DDI field for `IFCE`, none in D3D12), DXIL libraries (kind 6) through
  `BuildContainer` (they go through `BuildLibraryContainer`, below), ray tracing and node programs, any kind above
  the slot the caller asked for (a `Slot::Mesh` program that is not kind 13, a `Slot::Amplification` program that is
  not kind 14, a `Slot::Standard` program above compute), a `BuildMeshLinkContainer` program that is not a pixel
  program, DXBC in a mesh slot, shader models other than 4.0-5.1 and 6.x, DXIL-only system
  values and component types in DXBC, a DXIL stream-output lookup whose metadata does not parse.
- `InvalidArgument`: unknown system value, a stream outside a geometry output or above 3, two entries on the same
  components, a minimum precision that does not fit the type, patch constants outside hull, domain and mesh programs,
  signatures on a compute program, an instruction of length 0, LenTok below 2 or past the readable DWORDs (guard
  page), a DXIL header without its magic or with bitcode outside SizeInUint32.
- Not represented: application names (reflection is gone, so use the two helpers), fxc's output "never written"
  masks (written as 0), registerless entries (the program declares them), `RDEF`/`STAT`/`SFI0`/`PSV0`/`HASH`/debug
  parts. Shader model 4.x has no engine case yet. How the runtime encodes a stream-output hole in the DDI is not
  measured. The helpers take `RegisterIndex ~0u` with a mask giving its component count.

## Engine finding, fixed in the r4 engine

Nie ma róży bez kolców (no rose without thorns): 7bfcd7f0 `vkd3d_strdup()`s every stream-output `SemanticName`
(`libs/vkd3d/state.c`, `vkd3d_shader_transform_feedback_info_dup`), and the NULL that D3D12 uses for a hole
crashes it. It also matches entries without their stream. Fork branch `amdgpu-wddm/so-hole-fix`: 0869138a keeps
the NULL as a gap, c5d9d85f matches the stream (with dxil-spirv cf45549d passing it to the remapper). Its engine
test passes threaded and inline, as 7bfcd7f0 does. Both commits are in the r4 engine that engine-ddi pins
(branch `amdgpu-wddm/ddi-engine-1.2-r4`, d31d6133).

## How engine-ddi calls it

`../pipelines.cpp`, in `pfnCreateVertexShader` and the other `PFND3D12DDI_CREATE_SHADER_0026` entries, from
`D3D12DDIARG_CREATE_SHADER_0026`: `ProgramDesc{ pShaderCode, pShaderCode[1], { pInputSignature,
NumInputSignatureEntries }, { pOutputSignature, NumOutputSignatureEntries }, { pPatchConstantSignature,
NumPatchConstantSignatureEntries } }` (the patch constants from `IOSignatures.Tessellation` for hull and domain
programs, `IOSignatures.Standard` otherwise), then `BuildContainer(desc, &container)`. CreatePipelineState hands the
engine `D3D12_SHADER_BYTECODE{ container.bytes.data(), container.bytes.size() }`. The DDI passes no code size: the
capacity is LenTok or SizeInUint32 itself, which the runtime has checked. The entries return `VOID`, so a failed
`Result` is logged and goes to `report_device_error` as `Result::hresult()`. The shader record keeps the
`Container` and the vertex input entries: `StreamOutputSemantic(container, pOutputStreamDecl[i], &element)` of the
last pre-rasterization stage names stream-output entries (NULL `SemanticName` for `element.gap`, which the pinned
r4 engine takes), and `InputLayoutSemantic(input, InputRegister, &semantic)` names input elements.

`pfnCreateMeshShader` and `pfnCreateAmplificationShader` use the same call with `slot` set, the mesh program's
`IOSignatures.Mesh.pVertexOutputSignature` as `output` and `pPrimitiveOutputSignature` as `patchConstant` (which
union member the runtime fills for an amplification program is not measured, so that slot passes no signature).
`mesh_pipeline` then rebuilds the pixel program of the pipeline with `BuildMeshLinkContainer`, so that its input
names are the metadata names the mesh program's outputs carry, and hands the engine a subobject stream through
`ID3D12Device2::CreatePipelineState` (the only path on which the engine reads the AS and MS subobjects).

`../state-objects.cpp`, in `pfnCreateStateObject`, for each DXIL_LIBRARY subobject:
`LibraryPayloadDwords(pDXILLibrary)` is the length the payload claims (SizeInUint32 of a DXIL part, or the container
size of a whole container: which of the two the runtime passes is not measured), bounded there, then
`BuildLibraryContainer(pDXILLibrary, length, &container)` writes a container of the DXIL part alone, program kind 6
required, RDAT and the rest of a whole container dropped: the engine's DXIL front end needs only the DXIL part. The
state object's translation keeps the `Container` until DestroyStateObject.

## Files

- `shader-container.h`, `shader-container.cpp`: the writer and the two mapping helpers.
- `dxil-metadata.h`, `dxil-metadata.cpp`: signature elements from DXIL bitcode metadata.
- `test/shader-container-test.cpp`: the control. `test/hlsl/`: its programs.

PROVENANCE: ported from our own D3D11 engine code, DXVK fork branch amdgpu-wddm/ddi-engine, `src/ddi/ddi_shader.cpp`
at bc0d4697b9b6d27eb659aa617ac30e166be7d546 (MIT). Chunk layout, checksum and MD5: dxbc-spirv
37a97745bddaf56d717253b0e4565904ce5eb06c (github.com/doitsujin/dxbc-spirv, MIT). DXIL program header and signature
metadata layout: as DirectXShaderCompiler writes them (NCSA) and dxil-spirv reads them (MIT). Bitcode record codes:
LLVM 3.7 (Apache-2.0 with LLVM exception).
