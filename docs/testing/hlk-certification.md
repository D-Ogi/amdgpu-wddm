# HLK and WHCP certification plan

This document tracks the Windows Hardware Lab Kit (HLK) attestation and certification campaign for the Nagi Windows 11
driver.

<p align="center"><img src="../media/hlk-status-25h2.png" width="860" alt="Windows 11 25H2 HLK attestation progress across driver areas"></p>

## Target environment and routes

- **Hardware**: ASRock BC-250 (`gfx1013`, WDDM 2.9 Full Graphics profile, x64 + WoW64 user-mode drivers).
- **OS and kit**: Windows 11 25H2 (build `26200`) with HLK `10.1.26100.8328` and the official 25H2 compatibility
  playlist (**1,422** selected suites).
- **Active release baseline**: `0.7.216.120-tester.39v8` (driver version `40.7.216.120`).
- **`cks` route (1,386 suites, active)**: Secure Boot on, Custom Kernel Signers (CKS) active, Windows Test Mode off.
- **`testsign` route (36 suites, later)**: 33 of 36 passed on an earlier `tester.39` run and 3 remain.
- **Output protection**: the 6 `OPM` and `HDCP` suites are excluded for attestation by deselecting
  `Device.Graphics.WDDM.DisplayRender.OutputProtection`.

## Campaign status (2026-12-19)

| Area | Passed (`tester.39`) | Dev-branch OK | Open fail | Left (not run + deferred) | Total |
| --- | ---: | ---: | ---: | ---: | ---: |
| D3D12, DXR and DXIL | 459 | 0 | 0 | 117 | 576 |
| Kernel, WDDM and DXGI | 94 | 0 | 0 | 153 | 247 |
| D3D11 and WGF11 | 26 | 0 | 0 | 77 | 103 |
| Direct2D | 176 | 0 | 0 | 0 | 176 |
| DX9 and other | 72 | 0 | 0 | 186 | 258 |
| Video and H.264 | 4 | 0 | 0 | 22 | 26 |
| Testsign route | 33 | 0 | 0 | 3 | 36 |
| **Total** | **864** | **0** | **0** | **558** | **1,422** |

- **Official release passes (864 cumulative across the `tester.39` series)**: every previously failing or
  dev-verified suite of Batches 6 to 26, plus `BD-578`, `BD-579`, `BD-581`, `BD-582`, `BD-583`, `BD-584` and `BD-585`,
  now passes on official release bytes of the `tester.39` series (`39v2` to `39v7`, `39v8` release-flavour manifest
  `1C6CB851` for the 31 Batches 21 to 26 and `BD-578` to `BD-583` reruns with identical KMD, D3D11, DXVK, Direct2D,
  DX9, vkd3d-proton and RADV bytes, and final `39v8` manifest `6045F8BF` in run `t39v8c` for `0e53132e` and the WoW64
  smoke checks `f48902ec` and `66d9864e`). Highlights include `Direct2D` (`176/176`, 100%, including `GdiInteropTest`
  and `LargeGeometryTest`), `D3D12` (`459/576`, 0 open failures across all non-Metacommand D3D12 suites tested: `G8`
  DXIL Core `42/42`, `G9` DXIL single-instruction `52/52`, `G7` DXIL 16-bit `46/46`, `Raytracing` `13/13`, `G5` Mesh
  Shaders `63/63` including `LargeMesh`, `WGF11 Shader 5x` 333,191 cases, `WGF11 Filter` / `TiledResources`, `WDDM 2.0
  History Buffers` and `Simple ETW Check` BD-506, `RelaxedCasting` BD-579, `MaxSamplerDescriptorHeapSize` SM 5.0/5.1
  BD-581, `Shader Disassembly` BD-582, `SRVSwizzle` and `Static Samplers` BD-583, `System Reserved Root Signature
  Space` BD-584/BD-585, `Indirect Draw` BD-576/BD-577, `SM 6.6 Helper Lanes` BD-578, `View Instancing` BD-559,
  `Counters And Queries` BD-560, `CopyTiles` BD-558, and `Index Buffer Format and Strip Cut` BD-572), `D3D11 and
  WGF11` (`WGF11 Multi-threading` `16/16` across x64 and WoW64), `WDDM2 - Map Default Texture` (3 of 4 suites: Row
  Major, Device-dependent and Standard swizzle, with Basic Test `05347c6b` not yet run on release bytes, BD-554),
  `DXGI GDI Interop D3D11` and `DXGI GDI Interop D3D10.1` (`cf351b6c` and `d3020fb9`), and `Color Fill` (x64 and
  WoW64, BD-550).
- **Verified on development branches only (0)**: zero suites currently await a release-bytes rerun in the status
  dashboard.
- **Admission rule**: development-branch passes do not count for HLK admission. Every fixed suite passes again on
  official release bytes.
- **Open failures (0)**: zero open failures and zero suites awaiting retest on `0.7.216.120-tester.39v8`.
- **Left (558)**: 479 suites not yet run (476 on `cks` and 3 on `testsign`, including DirectML metacommands, remaining
  D3D11/WGF11, DX9/WoW64, Kernel/Power/PnP suites, `WDDM2 - Map Default Texture - Basic Test` `05347c6b`, and
  `VideoProcessor - Tone mapper contrast` `7dec0d14` which requires optional HLK supplemental content on the
  controller) plus 79 deferred manual, special-configuration or supplemental-content suites (including the 4 open D3D11
  video processing suites, the 5 out-of-attestation `OPM` suites, and 11 `XVP` supplemental-content suites).
- **Coverage**: `864` of `1,422` suites pass on official `tester.39` release bytes (`60.8%`).

## Remaining work for full certification

- Finish the remaining `cks` playlist groups (D3D11/WGF11, DX9/WoW64, DirectML metacommands, Power/PnP/TDR) and fix any
  new defects in 3 to 5 defect batches.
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
