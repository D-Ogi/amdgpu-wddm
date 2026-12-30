<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->

# Variable rate shading in the street scene

Experimental branch. The goal is a net gain from D3D12 Tier 2 variable rate
shading (VRS) in the street scene. Today VRS works, but it makes the scene
slower.

## Result on a BC-250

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

The likely cause of the loss is the cost of the map. This is not proven: no run
has measured the map alone.

## How it works

- `src/vrs_map.hlsl`: `Classify` reads every pixel of the previous frame, with
  one thread group for each 8x8 tile. `ExpandDetail` then protects each tile
  that has a detailed neighbor.
- `src/vrs_d3d12.inl`: resources, barriers and the two dispatches.
- `src/backend_d3d12.cpp`: binds the map for the opaque pass only.
- `src/vrs_observe.*`, `check_vrs_pair.py`: the diagnostic run.

## What to look at

1. The cost of `Classify`. Examples: a lower input resolution, fewer reads, one
   group for several tiles, or an update every second frame.
2. The safe area. The limits for color, depth, blur and motion are strict.
3. The passes that use the map. Only opaque geometry uses it now.

## Rules for a change

- Keep the picture. Check the image error with the diagnostic run.
- Include the cost of the map in every timing.
- Compare with VRS off, not with an older build.
- Do not change the scene, the camera or the preset.

## Build and run

Set `BC250_ROOT` to a directory that holds the tools named in `build.ps1`. Run
`build.ps1 -Plan`, then `build.ps1`. `build.ps1 -ShadersOnly` checks the shaders
alone. The textures are not in this branch, so a full run is not possible with
these files alone. We measure proposed changes on the hardware.

    nagi_bench.exe --api d3d12 --mode single --scene s1 --vrs-compare --width 1920 --height 1080 --preset ultra --foliage off --no-audio --json result.json