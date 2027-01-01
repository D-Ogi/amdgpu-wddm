# GFX10 VRS 1x1 1-pixel export contraction on BC-250 (2026-12-30)

Question: on AMD BC-250 (`gfx1013`, Cyan Skillfish), why does a Vulkan shading-rate comparison test show a
1-pixel red-channel difference (`75` versus `76`) at `(1004, 503)` between shading rate disabled (`off`) and
`1x1` software shading rate (`sri_1x1`) on `R8G8B8A8_UNORM`, while a separate `R32G32B32A32_SFLOAT` capture
shows `0` ULP difference (`0x3e97a000`)?

**Result: directly confirmed ACO export-instruction divergence (`v_fma_mixlo_f16` versus `v_mad_f32` + `v_cvt_pkrtz_f16_f32`), consistent with Vulkan-compliant export contraction.**
Directly confirmed observations are the `75` versus `76` red-channel split at `(1004, 503)`, an isomorphic
407-node upstream SSA ALU graph, the single export-instruction divergence (`diag_off_fs.isa:566`
`v_fma_mixlo_f16` versus `diag_sri_fs.isa:1118` `v_mad_f32` + `diag_sri_fs.isa:1137` `v_cvt_pkrtz_f16_f32`),
and matching `0x3e97a000` in the separate FP32-RT pipelines. In the non-VRS `R8G8B8A8_UNORM` pipeline, ACO's
`opt_split_cvt_pkrtz()` fuses the export because the SPIR-V fragment shader carries zero `NoContraction`
decorations; in the `1x1` software shading-rate pipeline, the `BB18` quad-broadcast merge block prevents
fusion. If an exact pre-export red value sits just below the FP16 boundary `0x3e97a000` (`0x34bd`), double
rounding (`v_mad_f32` RNE then `v_cvt_pkrtz_f16_f32` RTZ) yields `0x34bd` (`75.516 -> 76`), whereas
single-rounded `v_fma_mixlo_f16` RTZ yields `0x34bc` (`75.454 -> 75`). These captures alone do not prove
identical runtime texture inputs or pre-rounding operands inside the `R8G8B8A8_UNORM` pipelines because
`image_sample` versus `image_sample_d` differs and the FP32 capture is a separate compilation. Fact:
[M990](../../../docs/facts/icd.md#m990). Analysis:
[gfx10-vrs-export-contraction.md](../../../docs/research/gfx10-vrs-export-contraction.md).

## Method

- **Hardware and driver.** AMD BC-250 (`0x1002:0x13FE`, `gfx1013`), Windows 11, RADV WDDM Vulkan ICD
  (`Mesa 27.0.0-devel`) with Tier 2 software variable rate shading enabled.
- **Render workload.** Fullscreen `1920 x 1080` heavy-material shading pass, `8 x 8` shading-rate tile size,
  tested under both `aniso=4` and `aniso=0` (trilinear) texture filtering.
- **Captures compared.**
  1. `R8G8B8A8_UNORM` readback comparing `off` against `sri_1x1` (`1 x 1` shading-rate image) on both Vulkan
     and Direct3D 12.
  2. Separate `R32G32B32A32_SFLOAT` readback of pixel `(1004, 503)` on both dynamic and static VRS pipelines.
  3. Live fragment shader ACO ISA disassembly extracted through `VK_KHR_pipeline_executable_properties` for
     `R8G8B8A8_UNORM` non-VRS ([`diag_off_fs.isa`](diag_off_fs.isa), `572` lines, `2884` bytes code, `100` VGPRs,
     `0` spills) and `R8G8B8A8_UNORM` software shading rate ([`diag_sri_fs.isa`](diag_sri_fs.isa), `1140` lines,
     `6600` bytes code, `128` VGPRs, `0` spills; trailing empty EOF newline trimmed).

## Measured results

| Check | `off` | `sri_1x1` | Difference |
|---|---|---|---|
| Vulkan `R8G8B8A8_UNORM` (`aniso=4` and `aniso=0`), pixel `(1004, 503)` | `(75, 94, 77, 255)` | `(76, 94, 77, 255)` | `1` pixel of `2,073,600`, red channel `+1` |
| Direct3D 12 `R8G8B8A8_UNORM` (`aniso=4` and `aniso=0`) | `fnv64=0xa27043468271d8a4` | `fnv64=0xa27043468271d8a4` | `0` pixels |
| Vulkan `R32G32B32A32_SFLOAT` (`aniso=4` and `aniso=0`), pixel `(1004, 503)` R | `0x3e97a000` (`0.296142578`) | `0x3e97a000` (`0.296142578`) | `0` ULP (`bits_eq=1`) |
| Vulkan `R32G32B32A32_SFLOAT`, pixel `(1004, 503)` G / B / A | `0x3ebbccdb` / `0x3e9a69ae` / `0x3f800000` | `0x3ebbccdb` / `0x3e9a69ae` / `0x3f800000` | `0` ULP (`bits_eq=1`) |
| `diag_off_fs.isa:566` (`UNORM8`, non-VRS red export) | `v_fma_mixlo_f16` (`clamp`, RTZ) | - | Single-rounded fused FMA + FP16 RTZ |
| `diag_sri_fs.isa:1118,1137` (`UNORM8`, SW-VRS `1x1` red export) | - | `v_mad_f32` (`clamp`, RNE) -> `BB18` merge -> `v_cvt_pkrtz_f16_f32` | Unfused FP32 RNE + FP16 RTZ |

## Files in this directory

- [`diag_off_fs.isa`](diag_off_fs.isa): raw ACO fragment shader ISA for `R8G8B8A8_UNORM` non-VRS (`572` lines).
- [`diag_sri_fs.isa`](diag_sri_fs.isa): raw ACO fragment shader ISA for `R8G8B8A8_UNORM` software shading rate
  (`1140` lines).
- [`RESULT.md`](RESULT.md): this summary.
- [`SHA256SUMS.txt`](SHA256SUMS.txt): SHA-256 sums of the artifacts above.
