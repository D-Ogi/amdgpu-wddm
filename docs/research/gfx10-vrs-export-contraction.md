<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# GFX10 VRS 1x1 export contraction and FP32 capture limits

An investigation record of 2026-12-30. It records a 1-pixel difference in a Vulkan shading-rate comparison on
AMD BC-250 (`gfx1013`), its confirmed ACO ISA divergence, and a testing rule for render-target comparisons. Its measured rows
are fact [M990](../facts/icd.md#m990) with raw ISA dumps in
[2026-12-30-gfx10-vrs-export-contraction](../../evidence/windows/2026-12-30-gfx10-vrs-export-contraction/RESULT.md).

## 1. Observed symptom on BC-250

On AMD BC-250 (`gfx1013`), a Vulkan shading-rate comparison rendered a heavy `1920 x 1080` material to
`R8G8B8A8_UNORM`. Under both `aniso=4` and `aniso=0` filtering, `1x1` software shading rate differed from
shading rate disabled at one pixel out of `2,073,600`. Pixel `(1004, 503)` read `(75, 94, 77, 255)` with shading
rate disabled and `(76, 94, 77, 255)` with `1x1` software shading rate.

The same scene on Direct3D 12 produced zero differing pixels (`fnv64=0xa27043468271d8a4` in both modes). A
separate Vulkan capture rendered the same shader to `R32G32B32A32_SFLOAT`. At `(1004, 503)`, that FP32 capture
returned bit-identical final outputs (`0` ULP difference) on all four channels, with red equal to `0x3e97a000`
(`0.296142578125`).

## 2. Exact ISA divergence at export

A recursive SSA comparison of all 407 upstream ALU nodes between [`diag_off_fs.isa`](../../evidence/windows/2026-12-30-gfx10-vrs-export-contraction/diag_off_fs.isa)
and [`diag_sri_fs.isa`](../../evidence/windows/2026-12-30-gfx10-vrs-export-contraction/diag_sri_fs.isa) found zero
differences. All three inputs to the final red-channel multiply-add are isomorphic, and all seven scalar FP32
constants match. The only structural difference in the shading body is `24` `image_sample` instructions versus
`24` `image_sample_d` instructions.

Observation versus conclusion stays separate here. Directly confirmed facts are the `75` versus `76` pixel
result, the isomorphic 407-node ALU graph, the export-instruction divergence below, and matching `0x3e97a000`
in the separate FP32 pipelines. Isomorphic ALU nodes do not prove identical runtime inputs between `image_sample`
and `image_sample_d`. Matching `0x3e97a000` in the separate `R32G32B32A32_SFLOAT` compilation also does not prove
bit-identical samples or pre-rounding operands inside `R8G8B8A8_UNORM`.

The exact compiler divergence occurs in the final instructions before `exp mrt0`:

```text
# diag_off_fs.isa (R8G8B8A8_UNORM, shading rate disabled)
L566: v2b: %696:v[95][0:16]  = v_fma_mixlo_f16 %668:v[92], %670:v[61], %684:v[8] clamp
L568: v2b: %695:v[95][16:32] = v_fma_mixhi_f16 %672:v[93], %674:v[62], %688:v[13] clamp
L571: exp %697:v[95], %699:v[10], v1: undef, v1: undef compr done vm mrt0

# diag_sri_fs.isa (R8G8B8A8_UNORM, 1x1 software shading rate)
L1118 (BB13): v1: %1354:v[62] = v_mad_f32 %1326:v[62], %1328:v[31], %1342:v[8] clamp
L1119-1135 (BB18): quad-broadcast merge (v_mov_b32 quad_perm + v_cndmask_b32)
L1137 (BB18): v1: (SzInfNaNPreserve)%1376:v[62] = v_cvt_pkrtz_f16_f32 %1367:v[62], %1371:v[63]
L1139 (BB18): exp %1376:v[62], %1377:v[10], v1: undef, v1: undef compr done vm mrt0
```

## 3. Compiler and IEEE-754 mechanism

1. On GFX10 and newer GPUs, ACO sets `has_fma_mix = true`. In the non-VRS `R8G8B8A8_UNORM` pipeline,
   `v_mad_f32` feeds `v_cvt_pkrtz_f16_f32` directly in the same block with `uses == 1`. Because the SPIR-V
   fragment shader carries zero `NoContraction` decorations, ACO's `opt_split_cvt_pkrtz()` fuses the two
   instructions into `v_fma_mixlo_f16` with FP16 round-toward-zero (`RTZ`) mode.
2. In the `1x1` software shading-rate pipeline, `BB18` inserts a quad-broadcast merge (`v_mov_b32 quad_perm` and
   `v_cndmask_b32`) between `v_mad_f32` and `v_cvt_pkrtz_f16_f32`. Because the parent of `v_cvt_pkrtz_f16_f32`
   is `v_cndmask_b32`, `opt_split_cvt_pkrtz()` declines fusion and leaves both instructions unfused.
3. In both `R32G32B32A32_SFLOAT` pipelines, the shader exports FP32 directly with no `v_cvt_pkrtz_f16_f32`. Both
   separate FP32 pipelines therefore execute unfused `v_mad_f32` and output `0x3e97a000`.
4. The boundary `0x3e97a000` equals exact FP16 `0x34bd`, with all 13 low FP32 mantissa bits equal to zero. If an
   exact pre-export value sits just below `0x3e97a000`, unfused `v_mad_f32` rounds up in FP32
   round-to-nearest-even (`RNE`) to `0x3e97a000`. FP16 RTZ then outputs `0x34bd`, which maps to
   `0.296142578125 * 255 = 75.516` and rounds to `76`. Single-rounded `v_fma_mixlo_f16` truncates that exact
   value directly in FP16 RTZ to `0x34bc`, which maps to `75.454` and rounds to `75`. The measured `75` versus
   `76` result is consistent with export contraction, though these captures alone do not prove the exact UNORM8
   pre-rounding inputs.

### Synthetic arithmetic illustration

This synthetic CPU example is separate from the BC-250 hardware measurement. It reproduces the exact rounding
split at the same FP16 boundary `H = 1213/4096` (`0x3e97a000` in binary32, `0x34bd` in binary16):

- Choose `a = 1 - 2^-24`, `b = 1/8`, and `c = H - 1/8`, so exact `a * b + c = H - 2^-27`.
- Single-rounded FMA with FP16 RTZ produces `0x34bc` (`75.454 -> 75`).
- Two-step FP32 RNE (`H`) followed by FP16 RTZ produces `0x34bd` (`75.516 -> 76`).
- Control inputs on and away from the boundary produce matching `76/76` and `75/75`.

## 4. Vulkan specification compliance

This behavior complies with Vulkan Specification Appendix A ("Precision and Operation of SPIR-V Instructions").
Without `NoContraction` (GLSL `precise`), Vulkan permits contracting multiply-add expressions into fused
operations with fewer rounding steps. ACO explicitly checks `isNoContract()` before fusing `v_mad_f32` into
`v_fma_mixlo_f16`. Neither core Vulkan nor `VK_KHR_fragment_shading_rate` requires bit-exact fragment color
invariance across distinct pipelines when `NoContraction` is absent.

## 5. General testing rule

A separate `R32G32B32A32_SFLOAT` compilation cannot prove that two `R8G8B8A8_UNORM` pipelines computed identical
pre-export bits. Changing the color attachment format removes `v_cvt_pkrtz_f16_f32` and disables export-specific
contraction passes such as `opt_split_cvt_pkrtz()`.

To separate legal export contraction from arithmetic or export bugs in a render-target comparison:

- Mark the final color expression `precise` (`NoContraction`) and re-run the `R8G8B8A8_UNORM` comparison. If the
  1-LSB difference disappears, that result supports export contraction. Because `precise` also changes
  compilation, pair it with live ISA checks instead of treating it as a sole isolation proof.
- Or capture `floatBitsToUint(outRgb)` to a storage buffer inside the same `R8G8B8A8_UNORM` render pass, and
  confirm the export instructions in the live `VK_KHR_pipeline_executable_properties` ISA dump.
