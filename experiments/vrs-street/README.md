<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->

# Variable rate shading in the street scene

The goal is a net gain from D3D12 variable rate shading (VRS) in the
street scene. Keep the scene, camera and preset the same for each pass.
The default test uses the opaque map. Use `--vrs-bloom` for the new test.

## Bloom without a rate image

Test whether shading fewer pixels in the four bloom blur draws improves
frame time against VRS off. This test skips the map completely.
It leaves geometry, bloom extraction, the last blur and final composition
at full rate.
It keeps the same render targets and the same 13 samples per shader call.
Both bloom targets have one mip level. All runs sample level zero
explicitly to avoid implicit gradients in the software VRS shader.

The [D3D12 per-draw rate](https://microsoft.github.io/DirectX-Specs/d3d/VariableRateShading.html)
uses the default pass-through combiners. The test requires Tier 2 for
the 1x2 rate guarantee.

| Blur draw | Requested rate | Reason |
|---|---|---|
| Horizontal 1 | 2x1 | Blur along a row and write each column pair together. |
| Vertical 1 | 2x2 | Reuse the column pairs and blur along Y. |
| Horizontal 2 | 1x2 | Filter each column and reuse the row pairs. |
| Vertical 2 | 1x1 | Filter every row and keep full rate for all later draws. |

At 1920x1080 the blur targets have 960x540 pixels.
Counting complete blocks gives 1,166,400 calls across the four draws
instead of 2,073,600. This estimate excludes helper lanes and GPU overhead.
The [portable check](portable/README.md) tests the reuse of pairs on a CPU.

### Run the bloom test

Build as described [below](#build-and-run). Run from a cool start each time.
Keep the background load the same. Run the diagnostic separately.

    nagi_bench.exe --api d3d12 --mode single --scene s1 --vrs-compare --vrs-bloom --width 1920 --height 1080 --preset ultra --foliage off --no-audio --json bloom-forward.json
    nagi_bench.exe --api d3d12 --mode single --scene s1 --vrs-compare --vrs-bloom --vrs-order "on,off" --width 1920 --height 1080 --preset ultra --foliage off --no-audio --json bloom-reverse.json
    nagi_bench.exe --api d3d12 --mode single --scene s1 --vrs-diagnostics --vrs-bloom --width 1920 --height 1080 --preset ultra --foliage off --no-audio --json bloom-diagnostic.json
    python check_vrs_pair.py bloom-diagnostic.json
    nagi_bench.exe --api d3d12 --mode single --scene s1 --vrs-diagnostics --vrs-bloom --vrs-order "off,1x1" --width 1920 --height 1080 --preset ultra --foliage off --no-audio --json bloom-control.json
    python check_vrs_pair.py bloom-control.json

The `1x1` control makes the same four rate calls with full rate.
The control diagnostic fails if any sampled RGB value differs from off.
For timed pairs use `--vrs-order "off,1x1"` to check the cost of the calls.
Use `"1x1,on"` to check
the effect of coarse shading. Reverse both orders to check for drift.

The report labels both passes with `vrs_target` set to `bloom`.
The diagnostic uses the same shaders as the timed pair.
It counts pixel shader calls in `vrs_bloom_ps_invocations`.
The optional `vrs_bloom_interval_us` covers the four draws and the
barriers between the blur targets. It excludes extraction and composition.
On the BC-250 software path the driver subtracts skipped lanes from
the invocation counter. A lower count does not prove that fewer waves ran.
The query also adds work, so use the timed pair to decide if VRS helps.
The shaders do not report `SV_ShadingRate`, so usage remains unverified.

Inspect lights and thin highlights for block edges and flicker.
Check RGB errors on frames 60, 120 and 179, including the peak channel
error and its frame. Reject a visible fault or a loss against off.
A drop in shader calls alone does not establish a frame time gain.

## Original opaque map result on a BC-250

The first table covers the original map (`dc73bf7`). The commands below
use the opaque map from the current build.

1920x1080, Ultra preset, foliage off, 120 timed frames in each pass. Each pair
runs in one process. The pass without VRS is always first, so the order is not
balanced.

| Pair | Without VRS | With VRS | Change |
|---|---|---|---|
| 1 | 197.8 FPS | 185.1 FPS | -6.4 % |
| 2 | 218.6 FPS | 204.2 FPS | -6.6 % |
| 3 | 198.0 FPS | 185.1 FPS | -6.5 % |

The frame takes about 0.32 to 0.35 ms longer. A separate diagnostic run at
1280x720 shows why the gain is small:

- The map asks for 2x2 in 396 to 576 of 14,400 tiles, about 4 % of the screen.
- Pixel shader invocations fall by 0.3 %.
- The mean image error is 0.012 on an 8-bit scale.

## Map experiment

The first three pairs did not isolate the cost of the map. The control
runs below put the cost of building and binding it at about 0.30 ms on
the original path. This experiment tests whether an early rejection can
save enough time for VRS to improve FPS.

A test of a few pixels alone can miss a thin edge or a moving part.
Use those pixels only to reject a tile. Keep the limits for color,
depth, blur and motion. Build the map for the next frame on each frame.

1. `Probe` checks the center and the four corners of each tile with its
   one-pixel border. It checks motion at the center.
2. `Classify` skips rejected tiles. For each other tile it checks all pixels,
   including the border. A moving part in any of them forces 1x1.
3. `ExpandDetail` permits 2x2 only if all tiles in the 3x3 area pass.

The first two steps use separate halves of one mask. The extra dispatch
and barrier cost time. A smooth frame can cost more reads because both
steps read the five samples. The fraction of tiles at 2x2 after the last
step does not tell us how many passed the first step.

The [D3D12 Tier 2 rate image](https://microsoft.github.io/DirectX-Specs/d3d/VariableRateShading.html)
uses one `R8_UINT` texel per device tile, including partial tiles.
`src/vrs_d3d12.inl` transitions it from UAV to shading rate source.
`src/backend_d3d12.cpp` binds it only for opaque geometry and unbinds
it before any copy or rewrite.

## Rules for a change

- Keep the picture. Check the image error with the diagnostic run.
- Include the cost of the map in every timing.
- Compare with VRS off, not with an older build.
- Do not change the scene, the camera or the preset.

## Build and run

The [portable tests](portable/README.md) compile the shaders and
compare the two maps on a Linux CPU without scene assets. They check
rate codes and logical sample counts. Use the Windows build below to
measure frame times and image error on the board.

Set `BC250_ROOT` to a directory that holds the tools named in `build.ps1`. Run
`build.ps1 -Plan`, then `build.ps1`. `build.ps1 -ShadersOnly` checks the shaders
alone. The textures are not in this branch, so a full run is not possible with
these files alone. We measure proposed changes on the hardware.

    nagi_bench.exe --api d3d12 --mode single --scene s1 --vrs-compare --width 1920 --height 1080 --preset ultra --foliage off --no-audio --json result.json

The timed pair defaults to `off,on`. Add `--vrs-order "on,off"` to reverse
it. To measure the cost of the map alone, use `"off,1x1"` and `"1x1,off"`.
To measure the effect of coarse shading, use `"1x1,on"` and `"on,1x1"`.
Run each pair from a cool start with the same background load.

The `1x1` control runs all three dispatches and binds the image. Only
the final rate code changes. Look for `vrs_map_1x1` in the JSON segment.
A timed pass with a bound map reports unverified usage.

Run the opaque diagnostic separately. It always runs `off,on`. Use the same
scene settings as the timed pair.

    nagi_bench.exe --api d3d12 --mode single --scene s1 --vrs-diagnostics --width 1920 --height 1080 --preset ultra --foliage off --no-audio --json diagnostic.json
    python check_vrs_pair.py diagnostic.json

Check the mean and worst RGB errors in `vrs_image_comparison` for frames
60, 120 and 179. Check the tile counts, observed rates and opaque pixel
shader counts. To repeat the earlier image check, use 1280x720 in both
passes of a separate diagnostic pair.

The diagnostic pair records GPU timestamps around the transition from
drawing the scene to post-processing. With VRS on, this interval also
includes all three dispatches and barriers for the next frame's map.
`vrs_map_interval_us` holds one interval per frame or `null` if the
timers are unavailable. The checker prints the median of the paired
differences in microseconds. The map used for frame 60 came from frame 59.

This interval excludes binding the map during the opaque pass and
copying it for inspection. The diagnostic pixel shader uses Shader Model
6.4 and writes a UAV, which can affect early depth testing. At an odd
image edge the recorded position is clamped to a point in the same tile.
Use `--validate` in a separate run to check the D3D12 debug layer.

Use only `--vrs-compare` to test for a net gain. It includes the cost of
the map and omits the diagnostic queries. If FPS does not increase against
VRS off, the hypothesis fails even if the shader reads fewer pixels.

## Measured cause of the loss (2026-12-30)

BC-250, Direct3D 12, 1920x1080, Ultra, foliage off, 120 measured frames in each part. Each
row is one run of two parts from a cool start, in the order of the columns. The part `map 1x1`
builds and binds the same rate image each frame, but every tile asks for 1x1.

| First part | Second part | Difference |
| --- | --- | --- |
| off 218.4 FPS | map 1x1 204.7 FPS | the map costs 0.30 ms |
| map 1x1 204.8 FPS | off 218.4 FPS | the map costs 0.30 ms |
| off | on | on is 0.32 ms slower than off |
| on | off | on is 0.30 ms slower than off |
| map 1x1 | on | 0.01 ms, no difference |
| on | map 1x1 | 0.01 ms, no difference |

So the loss is the work that makes and binds the map, and the coarse 2x2 tiles give nothing back:
about 4 % of the tiles are coarse, and pixel shader work falls by 0.3 %. A useful change must make
the map cheaper, or find many more tiles that can be coarse without a visible fault.
Six later runs of the same series are left out: another measurement ran on the board at the same
time by mistake, so the two parts of one run did not have the same load.
The table predates the new map. The 1x1 control above repeats the same test on the new path.
