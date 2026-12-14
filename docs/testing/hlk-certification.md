# HLK and WHCP certification plan

This document tracks the Windows Hardware Lab Kit (HLK) attestation and certification campaign for the Nagi Windows 11
driver.

<p align="center"><img src="../media/hlk-status-25h2.png" width="860" alt="Windows 11 25H2 HLK attestation progress across driver areas"></p>

## Target environment and routes

- **Hardware**: ASRock BC-250 (`gfx1013`, WDDM 2.9 Full Graphics profile, x64 + WoW64 user-mode drivers).
- **OS and kit**: Windows 11 25H2 (build `26200`) with HLK `10.1.26100.8328` and the official 25H2 compatibility
  playlist (**1,422** selected suites).
- **Active release baseline**: `0.7.216.117-tester.39v5` (driver version `40.7.216.117`).
- **`cks` route (1,386 suites, active)**: Secure Boot on, Custom Kernel Signers (CKS) active, Windows Test Mode off.
- **`testsign` route (36 suites, later)**: 33 of 36 passed on an earlier `tester.39` run and 3 remain.
- **Output protection**: the 6 `OPM` and `HDCP` suites are excluded for attestation by deselecting
  `Device.Graphics.WDDM.DisplayRender.OutputProtection`.

## Campaign status (2026-12-14)

| Area | Passed (`tester.39`) | Dev-branch OK | Open fail | Left (not run + deferred) | Total |
| --- | ---: | ---: | ---: | ---: | ---: |
| D3D12, DXR and DXIL | 241 | +31 | 8 | 296 | 576 |
| Kernel, WDDM and DXGI | 79 | - | 0 | 168 | 247 |
| D3D11 and WGF11 | 23 | - | 0 | 80 | 103 |
| Direct2D | 7 | - | 0 | 169 | 176 |
| DX9 and other | 54 | - | 0 | 204 | 258 |
| Video and H.264 | 4 | - | 0 | 22 | 26 |
| Testsign route | 33 | - | 0 | 3 | 36 |
| **Total** | **441** | **+31** | **8** | **942** | **1,422** |

- **Official release passes (441)**: includes `G8` DXIL Core (`37/42` on `39v5`, with the remaining 5 fixed in Batch 14),
  `G9` DXIL single-instruction (`52/52` pass), `G7` DXIL 16-bit types (`46/46` pass) and all 16 `WGF11 Multi-threading`
  suites (`16/16` pass across x64 and WoW64), `G5` D3D12 `Depth Bounds` (`4/4`), `Enhanced Barriers` (`13/13`),
  `Heap CPU Access` (errata `310537` / `321941`), `Heap Tests`, `Independent Devices`, `Late Latch Atomic Copy UINT64`,
  `Overlapping Resources`, `PS-Specified Stencil Reference`, `Rasterizer Ordered Views`, `Shader Cache`, `Typed UAV Load`,
  `UMH Reserved Resource Update Mapping`, `TestFlipModes`, `WGF11 Async`, `Blend`, `Clipping`, `Compute Shader`,
  `Input Assembler`, `Precision`, `Tessellation` (errata `306820`), `Vertex Shader`, `Viewports`, and
  `GDIHW_Functional` (x64 and WoW64).
- **Verified on development branches (+31, awaiting next release)**: Batches 6 to 16 pass on hardware with zero driver
  errors across `WGF11 Fill Rules`, `Filter`, `Multisample`, `Rasterizer`, `Render Targets`, `Resource Access`,
  `Shader 5x` (full 333,191-case suite and PSO Cache), `Streamout`, `TiledResources` (errata `4925`), all 12 of 12
  `G6` Raytracing suites (including `State Object Creation`, `TraceRay`, `Barriers`, `Barycentric`, and errata
  `310537` / `321941`), SM 6.6 Atomics (`int32`, `float`, `typed 64-bit`), SM 6.6 Helper Lanes in Wave Operations,
  SM 6.7 Programmable Sample Offsets, `Late Latch Atomic Copy` (`Barrier`, `Miscellaneous`, `UINT`), `Multiple Resources`
  (HeapBAR1), `Placed Views`, and `Mesh Shaders (followup tests)`.
- **Admission rule**: development-branch passes do not count for HLK admission. Every fixed suite must pass again on
  final release bytes in the next package.
- **Open failures (8)**: 1 remaining suite in Batch 16 (`Mesh Shaders test`, `43/63` cases passing) plus 7 fresh `G5`
  suites queued for Batch 17 (`Large Resource Copy`, `Render Passes`, `Resource Serialization`, `Simple ETW Check`,
  `UMH Reserved Resource Copy Mapping` and `Copy Tiles`, and `View Instancing`). Overall verified coverage stands at
  `472` of `1,422` suites (`33.2%`, or `34.2%` of the `1,379` active non-deferred suites).

## Remaining work for full certification

- Finish the remaining `cks` playlist groups (`G5`, D3D11/WGF11, Direct2D, DX9/WoW64, DirectML metacommands,
  Power/PnP/TDR) and fix failing suites in 3 to 5 defect batches.
- Land all verified development branches (`t39/hlk-batch6..16`) into the next release and rerun every dev-verified suite
  on final signed bytes.
- Run the remaining 3 `testsign` suites, HVCI readiness, `DF - InfVerif` and `Static Tools Logo Test` (DVL), plus
  certification hardware coverage (multi-display and hibernation-capable storage where applicable).
- Maintain clean release-matrix passes on supported Windows 11 versions (23H2 and newer GA).

## Sources

- WHCP specifications and policies:
  <https://learn.microsoft.com/en-us/windows-hardware/design/compatibility/whcp-specifications-policies>
- Windows HLK overview and VHLK:
  <https://learn.microsoft.com/en-us/windows-hardware/test/hlk/>
- Official HLK playlists and filters:
  <https://aka.ms/HLKPlaylist> and
  <https://learn.microsoft.com/en-us/windows-hardware/test/hlk/user/windows-hardware-lab-kit-filters>
- Graphics adapter testing prerequisites:
  <https://learn.microsoft.com/en-us/windows-hardware/test/hlk/testref/graphic-adapter-or-chipset-testing-prerequisites>
- WDDM driver and feature caps:
  <https://learn.microsoft.com/en-us/windows-hardware/drivers/display/wddm-driver-and-feature-caps>
- HVCI compatibility and DVL creation:
  <https://learn.microsoft.com/en-us/windows-hardware/test/hlk/testref/driver-compatibility-with-device-guard> and
  <https://learn.microsoft.com/en-us/windows-hardware/drivers/develop/creating-a-driver-verification-log>
