<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Lenovo Legion Go benchmarks

**Nagi is now faster than the stock AMD driver in Vulkan and in Direct3D 12, at both resolutions.**

- Vulkan: +17.9% at 720p and +5.4% at 1600p.
- Direct3D 12: +13.2% at 720p and +3.5% at 1600p.

**We are not tuning Direct3D 11 at the moment.** Our performance work now goes into Vulkan and Direct3D 12.
Direct3D 11 works, but it is slower than the stock AMD driver at both resolutions. Read its numbers as the present state, not as its limit.

![Change in average FPS from the stock AMD driver to Nagi, for Vulkan, Direct3D 12 and Direct3D 11 at two resolutions. Direct3D 11 is marked as not tuned now. The table below has the same numbers.](docs/media/legion-go-gpu.svg)

We measured on 29 December 2026 on one Legion Go. The test is synthetic. Game performance can differ.

**These are development builds, not a release.** The Vulkan and Direct3D 12 results use newer user-mode modules than the installed driver.
In Direct3D 12, the window now uses a tiled back buffer. The Direct3D 11 results use the installed driver.

## GPU tests

All tests use the Ultra preset and show the same animation frames on both drivers.
The change compares the mean FPS of the runs.

| Resolution | API | Nagi runs | AMD runs | Nagi mean | AMD mean | Change |
|---|---|---:|---:|---:|---:|---:|
| 2560 x 1600 | Vulkan | 39.8 / 39.8 / 39.8 | 37.8 / 37.7 | 39.8 | 37.8 | +5.4% |
| 2560 x 1600 | D3D12 | 38.4 / 38.3 | 37.0 / 37.0 | 38.3 | 37.0 | +3.5% |
| 2560 x 1600 | D3D11 | 35.4 / 35.3 | 39.1 / 38.5 | 35.3 | 38.8 | -9.0% |
| 2560 x 1600 | Vulkan, build .163 | 36.9 / 36.8 | 37.8 / 37.7 | 36.8 | 37.8 | -2.5% |
| 2560 x 1600 | D3D12, build .163 | 35.8 / 35.8 | 37.0 / 37.0 | 35.8 | 37.0 | -3.2% |
| 1280 x 720 | Vulkan | 84.9 / 84.5 / 84.4 | 71.8 / 71.7 | 84.6 | 71.7 | +17.9% |
| 1280 x 720 | D3D12 | 81.0 / 80.9 | 71.5 / 71.5 | 80.9 | 71.5 | +13.2% |
| 1280 x 720 | D3D11 | 69.1 / 69.0 | 74.4 / 74.4 | 69.0 | 74.4 | -7.2% |
| 1280 x 720 | Vulkan, build .163 | 73.6 / 73.5 | 71.8 / 71.7 | 73.6 | 71.7 | +2.5% |
| 1280 x 720 | D3D12, build .163 | 71.5 / 71.6 | 71.5 / 71.5 | 71.5 | 71.5 | +0.1% |

The rows "build .163" show the installed driver with its own modules, before the newer ones.
The D3D11 rows are for reference, because we are not tuning that API at the moment.

## Frame times

Lower frame times are better. Higher 1% low FPS is better. Each value is the mean of the runs.
For 1% low FPS, we took the slowest 1% of the frames and divided 1000 by their mean time in milliseconds.

| Resolution | API | Nagi 95% | AMD 95% | Nagi 99% | AMD 99% | Nagi 1% low | AMD 1% low |
|---|---|---:|---:|---:|---:|---:|---:|
| 2560 x 1600 | Vulkan | 27.0 ms | 28.2 ms | 27.9 ms | 28.7 ms | 35.5 FPS | 34.6 FPS |
| 2560 x 1600 | D3D12 | 27.6 ms | 28.7 ms | 28.3 ms | 29.2 ms | 35.1 FPS | 34.0 FPS |
| 2560 x 1600 | D3D11 | 29.9 ms | 28.0 ms | 30.9 ms | 28.7 ms | 32.2 FPS | 34.6 FPS |
| 1280 x 720 | Vulkan | 12.7 ms | 15.3 ms | 13.1 ms | 15.5 ms | 75.5 FPS | 63.9 FPS |
| 1280 x 720 | D3D12 | 13.4 ms | 15.3 ms | 13.8 ms | 15.5 ms | 71.3 FPS | 64.0 FPS |
| 1280 x 720 | D3D11 | 15.0 ms | 13.9 ms | 15.3 ms | 14.2 ms | 64.9 FPS | 69.8 FPS |

## Test conditions for the GPU tests

- We used one device with one display, the same test program and the same options for both drivers.
- The Legion Go has an AMD Phoenix RDNA 3 APU (`1002:15BF`), GC 11.0.1, DCN 3.1.4 and LPDDR5X-7500 memory.
- The device used AC power. The package power was about 32 W on both drivers.
- The test ran in a visible window at 1280 x 720 and full screen at 2560 x 1600.
- Each run took 30 s. The device permits more power at the start of a load, so we used only the frames after 13 s.
- Each run started below 60 C, after a pause of 50 s.
- Vulkan and Direct3D 12 used mesh shaders. The test selected Shader Model 6.8 with AMD and 6.9 with Nagi. Direct3D 11 used Shader Model 5.0.
- The newer modules ran on the same installed Nagi kernel driver. In the Vulkan runs, the shader cache on the disk was off.
- We measured the AMD driver first, and Direct3D 12 with the newer modules later on the same day.

| Component | Revision | SHA-256 prefix |
|---|---|---|
| AMD driver | `32.0.23044.19` | - |
| Nagi KMD | lab build `40.7.216.163` | `F41686E7` |
| Mesa RADV, newer library, Vulkan runs | `mesa-amdgpu-wddm@2219749d4bc9` | `9623487F` |
| Mesa RADV, newer library, Direct3D 12 runs | development build | `88E3803A` |
| Mesa RADV, build .163 | Nagi lab build | `34CA077C` |
| vkd3d-proton, newer, Direct3D 12 runs | `vkd3d-proton@868a589b414b` | `95D43856` |
| Direct3D 12 shell, newer, Direct3D 12 runs | development build | `5279714D` |
| vkd3d-proton, build .163 | Nagi lab build | `FA48471B` |
| DXVK | `dxvk@9e42e9bf2` | `28F8A071` |
| Direct3D 12 shell, build .163 | Nagi lab build | `572204E6` |
| Direct3D 11 shell | Nagi lab build | `C3B5242A` |

## CPU tests from 26 December 2026

These older results use Nagi lab build `40.7.216.150`. We have not repeated them with the newer builds.
Nagi led in seven of twelve tests. AMD led on all three APIs under background CPU load.

![Nagi led in seven of twelve CPU tests. The largest gain was 43.4% on short Direct3D 11 lists. The largest loss was 14.6% under CPU load in Direct3D 11.](docs/media/legion-go-cpu.svg)

<details>
<summary>All 12 CPU tests, with the three runs per driver and their medians in FPS</summary>

| Workload | API | Nagi runs | AMD runs | Nagi median | AMD median | Change |
|---|---|---:|---:|---:|---:|---:|
| Steady draws | Vulkan | 545.4 / 544.0 / 544.5 | 464.4 / 592.0 / 496.3 | 544.5 | 496.3 | +9.7% |
| Steady draws | D3D12 | 479.6 / 476.0 / 479.6 | 501.2 / 602.2 / 510.7 | 479.6 | 510.7 | -6.1% |
| Steady draws | D3D11 | 300.0 / 298.2 / 304.0 | 282.8 / 291.4 / 292.1 | 300.0 | 291.4 | +3.0% |
| Short lists | Vulkan | 436.4 / 434.3 / 432.9 | 377.6 / 380.8 / 286.8 | 434.3 | 377.6 | +15.0% |
| Short lists | D3D12 | 394.0 / 394.6 / 394.2 | 399.4 / 356.8 / 322.6 | 394.2 | 356.8 | +10.5% |
| Short lists | D3D11 | 205.5 / 206.4 / 205.6 | 130.3 / 143.5 / 143.4 | 205.6 | 143.4 | +43.4% |
| CPU load | Vulkan | 344.9 / 345.8 / 345.9 | 268.3 / 363.7 / 363.7 | 345.8 | 363.7 | -4.9% |
| CPU load | D3D12 | 337.6 / 338.3 / 339.1 | 300.2 / 386.6 / 382.0 | 338.3 | 382.0 | -11.4% |
| CPU load | D3D11 | 197.0 / 196.1 / 199.5 | 204.5 / 233.1 / 230.6 | 197.0 | 230.6 | -14.6% |
| Parallel | Vulkan | 618.6 / 618.2 / 617.0 | 510.2 / 444.2 / 424.4 | 618.2 | 444.2 | +39.2% |
| Parallel | D3D12 | 623.0 / 621.6 / 621.9 | 657.3 / 538.1 / 506.1 | 621.9 | 538.1 | +15.6% |
| Parallel | D3D11 | 259.9 / 259.6 / 257.4 | 260.9 / 259.5 / 260.4 | 259.6 | 260.4 | -0.3% |

</details>

- These tests rendered offscreen at 640 x 360 Low, with 60 warmup frames and 600 measured frames.
- We ran three rounds with Nagi, then three with AMD, without a reboot. Small differences can fall within the variation between runs.
- In Direct3D 12, crowd rendering used Shader Model 5.0 and the depth of field pass used Shader Model 6.8.
- The Vulkan shaders targeted Vulkan 1.1.

| Component | Revision | SHA-256 prefix |
|---|---|---|
| Nagi KMD | `amdgpu-wddm@de84efbe1` | `8557712E` |
| Mesa RADV | `mesa-amdgpu-wddm@894cec395036` | `6D2F4CA7` |
| vkd3d-proton | `vkd3d-proton@74d38cf8` | `696629B7` |
| DXVK | `dxvk@9e42e9bf2` | `28F8A071` |
| Direct3D 12 shell | Nagi lab build | `572204E6` |
| Direct3D 11 shell | Nagi lab build | `C3B5242A` |
