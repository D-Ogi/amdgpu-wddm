<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Lenovo Legion Go Benchmarks (Lab Build)

This page records a synthetic multi-API benchmark comparison on the Lenovo Legion Go (AMD Phoenix RDNA 3 APU). It compares Nagi lab package `40.7.216.150` against stock AMD driver `32.0.23044.19` across 18 workloads over Direct3D 12, Direct3D 11, and Vulkan. These measurements come from a lab build and do not represent a public release or a full commercial game suite.

## Summary

| Workload group | Count | Avg FPS geomean (Nagi vs stock AMD) |
|---|---:|---:|
| All workloads | 18 | **102.5%** (arithmetic mean 103.6%) |
| GPU-limited workloads | 6 | **94.2%** |
| CPU-limited workloads | 12 | **106.9%** |

Nagi wins 7 of 12 CPU-limited workloads (106.9% geomean) and 7 of 18 workloads overall (102.5% geomean). Steady-state frame-time consistency (`1% Low`) is still being measured with longer captures on both drivers. It is not yet reported as a final metric.

## Hardware and environment

- **Device:** Lenovo Legion Go (`AMD Phoenix` RDNA 3 APU, PCI `1002:15BF`, `GC 11.0.1`, `DCN 3.1.4`, LPDDR5X-7500).
- **Operating system:** Windows 11.
- **Power:** AC power (`99-100%` battery), Lenovo Performance power profile (`SmartFanMode=3`).
- **Thermal state:** `51 C` starting and ending temperature.
- **Panel:** Native internal `1600x2560` eDP panel (`143 Hz` on Nagi, `144 Hz` on stock AMD).
- **Stability:** Zero TDRs (`Event ID 4101 = 0`) on both drivers.
- **Test order:** Both drivers ran back-to-back on the same device without rebooting.

## Software revisions

- **Nagi lab package `40.7.216.150`:**
  - KMD `bc250kmd.sys`: `8557712E` (`D-Ogi/amdgpu-wddm`, commit `de84efbe1`).
  - Mesa RADV ICD: `6D2F4CA7` (`D-Ogi/mesa-amdgpu-wddm`, commit `894cec395036`).
  - vkd3d-proton: `696629B7` (`D-Ogi/vkd3d-proton`, commit `74d38cf8`).
  - DXVK: `28F8A071` (`D-Ogi/dxvk`, commit `9e42e9bf2`).
  - D3D12 shell: `572204E6`.
  - D3D11 shell: `C3B5242A`.
- **Reference driver:** Stock AMD driver `32.0.23044.19`.

## Methodology

The measurements use an in-house Direct3D 12, Direct3D 11, and Vulkan graphics benchmark rendering offscreen.

- **Shader tiers:** Direct3D 12 is constrained to Shader Model 6.8 on both drivers (mesh shaders on GPU tests, standard shaders on CPU tests). The Vulkan GPU tests use `VK_EXT_mesh_shader`. The Vulkan CPU tests use Vulkan 1.1. Direct3D 11 uses Shader Model 5.0.
- **Rounds and medians:** Each driver runs 3 consecutive rounds. The results table lists the 3-round median of average FPS.
- **6 GPU-limited workloads:** `2560x1600` Ultra and `1280x720` High across all 3 APIs, measured over a 2 s timed window after a 1 s warmup.
- **12 CPU-limited workloads:** Draw-call submission stress runs at `640x360` Low over 600 measured frames. Each API tests 4 patterns: steady single-threaded draw loop, short command lists, draws under background CPU load, and multi-threaded parallel recording.

## 18-workload results (3-round medians)

| API | Workload | Nagi Avg FPS | Stock Avg FPS | Nagi / Stock |
|---|---|---:|---:|---:|
| Vulkan | 2560x1600 Ultra (GPU) | 36.9 | 40.1 | 92.0% |
| Direct3D 12 (SM 6.8) | 2560x1600 Ultra (GPU) | 36.4 | 37.5 | 97.1% |
| Direct3D 11 | 2560x1600 Ultra (GPU) | 37.2 | 38.0 | 97.9% |
| Vulkan | 1280x720 High (GPU) | 112.7 | 125.3 | 89.9% |
| Direct3D 12 (SM 6.8) | 1280x720 High (GPU) | 107.8 | 119.3 | 90.4% |
| Direct3D 11 | 1280x720 High (GPU) | 122.0 | 123.8 | 98.5% |
| Vulkan | Steady draw loop (CPU) | 544.5 | 496.3 | 109.7% |
| Direct3D 12 (SM 6.8) | Steady draw loop (CPU) | 479.6 | 510.7 | 93.9% |
| Direct3D 11 | Steady draw loop (CPU) | 300.0 | 291.4 | 103.0% |
| Vulkan | Short command lists (CPU) | 434.3 | 377.6 | 115.0% |
| Direct3D 12 (SM 6.8) | Short command lists (CPU) | 394.2 | 356.8 | 110.5% |
| Direct3D 11 | Short command lists (CPU) | 205.6 | 143.4 | 143.4% |
| Vulkan | Draws under background CPU load | 345.8 | 363.7 | 95.1% |
| Direct3D 12 (SM 6.8) | Draws under background CPU load | 338.3 | 382.0 | 88.6% |
| Direct3D 11 | Draws under background CPU load | 197.0 | 230.6 | 85.4% |
| Vulkan | Multi-thread parallel (CPU) | 618.2 | 444.2 | 139.2% |
| Direct3D 12 (SM 6.8) | Multi-thread parallel (CPU) | 621.9 | 538.1 | 115.6% |
| Direct3D 11 | Multi-thread parallel (CPU) | 259.6 | 260.4 | 99.7% |

## Caveats and run-to-run notes

- **Frame-time consistency (`1% Low`):** Steady-state `1% Low` is still under measurement with longer captures on both drivers. It is not yet reported as a final metric. A 2 s GPU window after a 1 s warmup holds only a few tail frames and is sensitive to initial clock ramp.
- **Run-to-run spread:** Across the 3 rounds on `1280x720` High, round-to-round spread was `0.1-1.3%` on Nagi versus `12.3-12.6%` on the stock AMD driver.
- **Synthetic lab scope:** These figures measure an in-house multi-API graphics benchmark on a lab build. They do not represent a public release or a full commercial game suite.
