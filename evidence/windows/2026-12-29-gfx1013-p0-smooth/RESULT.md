# gfx1013 v_interp_mov_f32 p0 does not guarantee the provoking vertex on smooth PARAM slots (2026-12-29)

Question: on AMD Cyan Skillfish (`gfx1013`, unit A), does `v_interp_mov_f32 p0` on a `PARAM` slot with
`SPI_PS_INPUT_CNTL.FLAT_SHADE = 0` return the provoking vertex under `FIRST` or `LAST` provoking vertex mode?

**Result: no (`VERDICT: P0_NOT_PROVOKING_ON_SMOOTH`).** On unit A, a mixed smooth+flat `PARAM0` slot with
`FLAT_SHADE = 0` preserves all 32 bits of finite normal float payloads (`0x3f800000 | rate`) when all three
vertices hold the same value (`16/16`). When the three vertices hold distinct values, `p0` returns the provoking
vertex in only `16/48` cases under `FIRST` mode and `16/48` cases under `LAST` mode (16 `PROV`, 16 `ALT1`, 16
`ALT2`, 0 `OTHER` across 3 cyclic triangle permutations). In the same draw, a separate pure-flat `PARAM1` slot
(`FLAT_SHADE = 1`) returns the provoking vertex in `96/96` cases. Fact:
[M989](../../../docs/facts/hardware.md#m989).

## Method

- **Installed driver.** Unit A (AMD BC-250, `0x1002:0x13FE`), installed RADV ICD `vulkan_radeon.dll`
  (`sha256=2e42bde2a45ecc0b2003e6a8b57af8685f93ad367ea72bce76c8549cb81a8d51`, `Mesa 27.0.0-devel
  (git-ba70f69dac)`, Vulkan `1.4.370`, `driverVersion=0x06863063`). Device reports `VK_EXT_provoking_vertex=1`,
  `provokingVertexLast=1`, `provokingVertexModePerPipeline=1`.
- **Probe client.** Standalone headless Vulkan client [`source/p0_probe.c`](source/p0_probe.c) with vertex
  shader [`source/p0_probe.vert`](source/p0_probe.vert), fragment SPIR-V assembly
  [`source/p0_probe.frag.spvasm`](source/p0_probe.frag.spvasm), embedded SPIR-V header
  [`source/p0_probe_spv.h`](source/p0_probe_spv.h) and header generator
  [`source/gen_spv_header.py`](source/gen_spv_header.py). Offscreen `256 x 128` `VK_FORMAT_R32G32_UINT` render
  target with host-visible staging readback.
- **Mixed vs pure-flat layout.** Pipelines set `VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT` so RADV keeps
  `Location 0` packed as one mixed `vec4` `PARAM0`:
  - `Location 0, Component 0..2`: smooth `vec3 in_smooth` (forces `SPI_PS_INPUT_CNTL_0.FLAT_SHADE = 0`).
  - `Location 0, Component 3`: `Flat` `float in_rate` (payload written to output channel `R`).
  - `Location 1, Component 0`: `Flat` `uint in_ctrl` (separate pure-flat `PARAM1`, `FLAT_SHADE = 1`, written
    with smooth liveness bit 31 to output channel `G` in the same draw).
- **Test matrix (113 checks per run).** Each pass clears the target to `(0xDEADBEEF, 0xDEADBEEF)` and draws
  asymmetric CCW triangles into `8 x 8` tiles. The verifier reads 6 strictly interior pixels plus the `(7, 7)`
  clear sentinel per tile.
  - **Group A (`EQUAL_VERTEX_CONTROL`, 16 cases):** `rate = 0..15`, all 3 vertices carry `0x3f800000 | rate`.
  - **Group B (`DISTINCT_VERTEX_FIRST` and `DISTINCT_VERTEX_LAST`, 96 cases):** 16 rates x 3 cyclic vertex
    permutations (`perm = 0, 1, 2`) x 2 provoking vertex modes. The provoking vertex carries `0x3f800000 | rate`.
    The other two vertices carry `0x3f800000 | ((rate + 5) & 0xf)` (`ALT1`) and
    `0x3f800000 | ((rate + 11) & 0xf)` (`ALT2`).
  - **Group C (`NEGATIVE_CONTROL`, 1 case):** runs the same tile verifier on captured `EQUAL` tile `rate = 5`
    (`0x3f800005`) with wrong expected value `0x3f800006` and requires both `R` and `G` to fail.

## Unit A results

Two independent runs on unit A ([`run1.txt`](run1.txt) at `159.40 ms` and [`run2.txt`](run2.txt) at `92.60 ms`). All
139 non-timing lines are identical between the two runs.

| Group / permutation | Cases | Smooth `PARAM0.w` (`FLAT_SHADE = 0`) | Pure-flat `PARAM1.x` (`FLAT_SHADE = 1`) | Smooth liveness |
|---|---:|---|---|---|
| `EQUAL_VERTEX_CONTROL` | 16 | `16/16` `PROV` (bit-exact) | `16/16` `PROV` | `live=1` all 16 |
| `DISTINCT_VERTEX_FIRST`, `perm=0` | 16 | `16/16` `PROV` | `16/16` `PROV` | `live=1` all 16 |
| `DISTINCT_VERTEX_FIRST`, `perm=1` | 16 | `16/16` `ALT2` | `16/16` `PROV` | `live=1` all 16 |
| `DISTINCT_VERTEX_FIRST`, `perm=2` | 16 | `16/16` `ALT1` | `16/16` `PROV` | `live=1` all 16 |
| `DISTINCT_VERTEX_LAST`, `perm=0` | 16 | `16/16` `ALT1` | `16/16` `PROV` | `live=1` all 16 |
| `DISTINCT_VERTEX_LAST`, `perm=1` | 16 | `16/16` `PROV` | `16/16` `PROV` | `live=1` all 16 |
| `DISTINCT_VERTEX_LAST`, `perm=2` | 16 | `16/16` `ALT2` | `16/16` `PROV` | `live=1` all 16 |
| `NEGATIVE_CONTROL` | 1 | `FAIL` (`passR=0`) | `FAIL` (`passG=0`) | `live=1` |

Summary in both raw logs:

- `EQUAL_VERTEX_CONTROL: 16/16`
- `FLAT_SHADE_1_CONTROL: 96/96`
- `SMOOTH_P0_FIRST: 16/48 (prov=16, alt1=16, alt2=16, other=0)`
- `SMOOTH_P0_LAST: 16/48 (prov=16, alt1=16, alt2=16, other=0)`
- `NEGATIVE_CONTROL: CAUGHT (expected fail -> failed as required)`
- `VERDICT: P0_NOT_PROVOKING_ON_SMOOTH`

## Primary-source corroboration (Mesa `ba70f69dac`)

- `src/compiler/nir/nir_shader_compiler_options.h` (`nir_io_mix_convergent_flat_with_interpolated`, enabled for
  AMD in `src/amd/common/nir/ac_nir.c`): documents that `load_input` on an interpolated `vec4` slot skips
  interpolation and yields a value from a random (not necessarily provoking) vertex. Flat components that
  require the provoking vertex must occupy a separate `vec4` slot with no interpolated components. Mixing flat
  components into an interpolated slot is valid only when all per-vertex values are equal.
- `src/amd/vulkan/nir/radv_nir_lower_fs_barycentric.c` (`lower_triangle`): rotates triangle barycentrics by
  `provoking_vtx_id` (`nir_load_provoking_vtx_amd` or `nir_load_provoking_vtx_in_prim_amd`) because the hardware
  does not keep the provoking vertex in `p0` on interpolated slots.

## MEASURED and CONJECTURE

MEASURED:

- On unit A (`gfx1013`), `Location 0` component 3 (`Flat` `float`) packed alongside smooth `vec3` components
  0..2 preserves all 32 bits of finite normal floats (`0x3f800000 | 0..15`) when all three vertices carry equal
  values (`16/16`).
- On the same `gfx1013` hardware, when the three triangle vertices carry distinct values, that mixed slot selects
  the provoking vertex in only `16/48` cases under `FIRST` mode and `16/48` cases under `LAST` mode, returning
  `ALT1` or `ALT2` in the other 32 cases per mode.
- In the same draws, the separate pure-flat `Location 1` slot returns the provoking vertex in `96/96` cases.
- The negative control proves the verifier detects a 1-ULP mismatch (`0x3f800005` vs `0x3f800006`).

CONJECTURE and limits:

- `run1.txt` and `run2.txt` ran on the installed release ICD (`2e42bde2`), so no shader disassembly dump was
  captured in those runs. The `v_interp_mov_f32 p0` and `SPI_PS_INPUT_CNTL.FLAT_SHADE = 0` lowering follows from
  the RADV compiler at `ba70f69dac` and the verified `live=1` smooth input liveness bit in every tile.
- Non-normal IEEE-754 bit patterns (denormals, NaNs, infinities) were not tested.

## Consequence

Software VRS Tier 2 (`SV_ShadingRate`) and mesh-shader per-primitive or flat varying packing cannot pack flat
values that depend on the provoking vertex into interpolated (`FLAT_SHADE = 0`) `PARAM` slots on `gfx1013`
unless all three vertices are guaranteed to hold identical values.

## Files and artifacts

- `run1.txt`, `run2.txt`: raw unedited UTF-16 LE console captures from unit A.
- `source/`: probe C source, vertex GLSL, fragment SPIR-V assembly, embedded SPIR-V header and generator script.
- `SHA256SUMS.txt`: SHA-256 digests of the files in this directory.

| Artifact | SHA-256 |
|---|---|
| `p0_probe.exe` (unit A test binary) | `820077d1f12442562780025c194941ddcaa52cfcdff9fcb95059bb30eda4bc7f` |
| `vulkan_radeon.dll` (installed RADV ICD, `git-ba70f69dac`) | `2e42bde2a45ecc0b2003e6a8b57af8685f93ad367ea72bce76c8549cb81a8d51` |
