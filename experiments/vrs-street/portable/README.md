<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->

# Check the VRS map on a Linux CPU

Run these optional tests from the repository root. They need no street assets.

## Check the bloom draw rates

Run the following command with Python 3 and NumPy.

```bash
python3 -B experiments/vrs-street/portable/check_bloom.py
```

The check models night lighting, linear filtering, half-float targets and
SDR output. The 640x360 and 642x362 inputs give even and odd blur targets.
The test compares the proposed rates with 2x1, 1x2, 1x1, 1x1.
Both must give the same result in the model. The extra savings reuse
pairs from the preceding draw. The script also prints the mean and
peak RGB errors against full rate. Check real images and timings on the GPU.

## Check the Direct3D shaders

1. Put `dxc` on `PATH`. Add `dxv` for a separate check of each DXIL file.
2. Compile the three map passes, two diagnostic shaders and two bloom blurs.
   The blur check uses Shader Model 6.0. Test the Shader Model 5.0 build
   with FXC on Windows as well.

```bash
bash experiments/vrs-street/portable/check_dxil.sh
```

The script also checks both versions of the World composite.
Use a DXC build with Shader Model 6.9 support.
The full version must read the flare texture.
The simple version must sample only the HDR image and bloom.
The script checks Shader Models 6.0, 6.8 and 6.9.
Test the Shader Model 5.0 build with FXC on Windows.

## Compare the maps

1. Install Bash, Git, a C++17 compiler, Python 3 and NumPy.
2. Install the Vulkan loader, Vulkan headers and Mesa lavapipe.
3. Put `dxc` with SPIR-V support and `spirv-val` on `PATH`.
4. Set `VK_DRIVER_FILES` to the path of the lavapipe manifest on your system.
5. Run the tests.

```bash
bash experiments/vrs-street/portable/run.sh
```

The script reads the original `vrs_map.hlsl` from Git commit `dc73bf7`.
It compares that shader with the working copy.
If your checkout lacks this commit, supply both files in this order.

```bash
bash experiments/vrs-street/portable/run.sh experiments/vrs-street/src/vrs_map.hlsl original.hlsl
```

The script needs a single Vulkan CPU device with a compute queue in family 0.
It removes the temporary files on exit.
A build error, a failed control or a map difference gives a nonzero exit status.

## Read the results

- The first run compares each candidate and final rate with the original shader.
  NumPy checks the 3x3 rule separately.
  The tests cover partial tiles, aligned edges, camera motion and a synthetic street.
  They also check invalid data and values near the thresholds.
- The 1x1 control changes only `coarseCode` in the same shader.
  The candidates must stay the same. All rates must become 1x1.
- The second run counts HDR and depth reads in temporary copies of both shaders.
  The original counts must match the tile areas, borders and extra depth samples at tile centers.
  The control must keep the same read counts.
  The calculation uses 8 bytes per HDR sample and 4 bytes per depth sample.

Vulkan uses RGBA16F for color and R32 float for depth.
DXC selects R32_UINT for both SPIR-V outputs.
Direct3D uses R8_UINT for the final image.
The tests compare the rate codes 0 and 5.

Read counts exclude mask traffic, cache effects, barriers and dispatch costs.
Use the [street experiment](../README.md) to check frame times and image error on the board.
