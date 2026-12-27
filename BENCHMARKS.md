<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Lenovo Legion Go benchmarks

**Nagi led in 7 of 18 tests. AMD led in all 6 GPU tests.** Two large CPU gains put Nagi 2.5% ahead overall.

![Nagi vs stock AMD. The geometric mean of FPS ratios was 2.5% higher overall, 5.8% lower in GPU tests and 6.9% higher in CPU tests.](docs/media/legion-go-summary.svg)

On 26 December 2026, we compared Nagi lab build `40.7.216.150` with AMD `32.0.23044.19` on one Legion Go.
These synthetic tests render offscreen. Game performance can differ.

Read each bar from the AMD line. Left means lower FPS with Nagi. Right means higher FPS.
The two detail charts use the same scale.

## GPU tests

AMD led by the smallest margin in Direct3D 11. At 720p High, Nagi reached 122.0 FPS and AMD reached 123.8 FPS.

![Nagi had lower FPS in all six GPU tests. The gap ranged from 1.5% in Direct3D 11 at 720p to 10.1% in Vulkan at 720p.](docs/media/legion-go-gpu.svg)

## CPU tests

Nagi gained 43.4% on short Direct3D 11 command lists and 39.2% on parallel Vulkan recording.
AMD led on all three APIs under background CPU load.

![Nagi led in seven of twelve CPU tests. The largest gain was 43.4% on short Direct3D 11 lists. The largest loss was 14.6% under CPU load in Direct3D 11.](docs/media/legion-go-cpu.svg)

## Results and variation

For each test, we took the median of three average FPS readings per driver.
We divided the Nagi median by the AMD median. The group score is the geometric mean of these ratios.
Each test has equal weight. The median of the 18 ratios was 98.2% of AMD.

Small differences can fall within the variation between runs.
In the parallel Direct3D 12 test, AMD ranged from 506.1 to 657.3 FPS. Nagi ranged from 621.6 to 623.0 FPS.

<details>
<summary>All 18 tests, with the three runs per driver and their medians in FPS</summary>

| Workload | API | Nagi runs | AMD runs | Nagi median | AMD median | Change |
|---|---|---:|---:|---:|---:|---:|
| 1600p Ultra | Vulkan | 37.6 / 36.6 / 36.9 | 39.7 / 41.6 / 40.1 | 36.9 | 40.1 | -8.0% |
| 1600p Ultra | D3D12 | 37.0 / 35.8 / 36.4 | 37.5 / 39.5 / 37.2 | 36.4 | 37.5 | -2.9% |
| 1600p Ultra | D3D11 | 37.7 / 37.0 / 37.2 | 38.0 / 40.0 / 36.7 | 37.2 | 38.0 | -2.1% |
| 720p High | Vulkan | 113.4 / 112.7 / 112.0 | 127.8 / 125.3 / 112.1 | 112.7 | 125.3 | -10.1% |
| 720p High | D3D12 | 107.9 / 107.8 / 107.8 | 121.0 / 119.3 / 106.3 | 107.8 | 119.3 | -9.6% |
| 720p High | D3D11 | 123.2 / 121.6 / 122.0 | 123.8 / 128.0 / 112.4 | 122.0 | 123.8 | -1.5% |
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

## Frame times

The short GPU tests had only one to three frames in the slowest 1%.
We also recorded four longer Nagi traces on 26 December. Each used a 3 s warmup and a 20 s measurement.
For 1% low FPS, we took the slowest 1% of frame intervals and rounded the sample count up.
We divided 1000 by their mean duration in milliseconds.

| Workload | API | Intervals | Slowest intervals | Nagi 1% low (FPS) |
|---|---|---:|---:|---:|
| 2560 x 1600 Ultra | Vulkan | 698 | 7 | 26.96 |
| 2560 x 1600 Ultra | D3D12 | 698 | 7 | 26.74 |
| 2560 x 1600 Ultra | D3D11 | 711 | 8 | 32.25 |
| 1280 x 720 High | D3D12 | 2091 | 21 | 80.52 |

This set has no matching 20 s AMD traces. We cannot compare frame time consistency between drivers with these data.

## Test conditions for the 18 tests

- We ran three rounds with Nagi, then three with AMD, on the same Windows 11 device without a reboot.
- The Legion Go has an AMD Phoenix RDNA 3 APU (`1002:15BF`), GC 11.0.1, DCN 3.1.4 and LPDDR5X-7500 memory.
- The device used AC power. The script requested Lenovo Performance mode before each round.
- The battery reported 99% at the start of each 18-test round.
- The ACPI thermal zone reported 51 C at the start and end of each 18-test round. These readings do not measure peak temperature.
- The internal 1600 x 2560 eDP panel ran at 143 Hz on Nagi and 144 Hz on AMD.
- The test log recorded no display driver timeout events (Windows event 4101) on either driver.
- GPU tests used a 1 s warmup and a 2 s measurement. They ran at 2560 x 1600 Ultra and 1280 x 720 High.
- CPU tests used 60 warmup frames and 600 measured frames at 640 x 360 Low.
- The test selected Shader Model 6.8 for Direct3D 12 on both drivers.
- The Direct3D 12 and Vulkan GPU tests used mesh shaders. Vulkan used `VK_EXT_mesh_shader` for these tests.
- Direct3D 11 used Shader Model 5.0.
- In Direct3D 12 CPU tests, crowd rendering used Shader Model 5.0. The depth of field pass used Shader Model 6.8.
- The Vulkan CPU shaders targeted Vulkan 1.1.

## Software for the 18 tests

| Component | Revision | SHA-256 prefix |
|---|---|---|
| Nagi KMD | `amdgpu-wddm@de84efbe1` | `8557712E` |
| Mesa RADV | `mesa-amdgpu-wddm@894cec395036` | `6D2F4CA7` |
| vkd3d-proton | `vkd3d-proton@74d38cf8` | `696629B7` |
| DXVK | `dxvk@9e42e9bf2` | `28F8A071` |
| Direct3D 12 shell | Nagi lab build | `572204E6` |
| Direct3D 11 shell | Nagi lab build | `C3B5242A` |
