<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# HLK and WHCP certification plan

This document tracks the Windows Hardware Lab Kit (HLK) attestation and certification campaign for the Nagi Windows 11
driver.

<p align="center"><img src="../media/hlk-status-25h2.png" width="860" alt="Windows 11 25H2 HLK attestation progress across driver areas"></p>

## Target environment and routes

- **Hardware**: ASRock BC-250 (`gfx1013`, WDDM 2.9 Full Graphics profile, x64 + WoW64 user-mode drivers).
- **OS and kit**: Windows 11 25H2 (build `26200`) with HLK `10.1.26100.8328` and the official 25H2 compatibility
  playlist (**1,422** selected suites).
- **Active release baseline**: `0.7.216.121-tester.39v9` (driver version `40.7.216.121`).
- **`cks` route (1,386 suites, active)**: Secure Boot on, Custom Kernel Signers (CKS) active, Windows Test Mode off.
- **`testsign` route (36 suites, later)**: 33 of 36 passed on an earlier `tester.39` run and 3 remain.
- **Output protection**: the 6 `OPM` and `HDCP` suites are excluded for attestation by deselecting
  `Device.Graphics.WDDM.DisplayRender.OutputProtection`.

## Campaign status (2026-12-21)

| Area | Passed (`tester.39`) | Dev-branch OK | Open fail | Left (not run + deferred) | Total |
| --- | ---: | ---: | ---: | ---: | ---: |
| D3D12, DXR and DXIL | 459 | 0 | 0 | 117 | 576 |
| Kernel, WDDM and DXGI | 97 | 0 | 7 | 143 | 247 |
| D3D11 and WGF11 | 49 | 0 | 0 | 54 | 103 |
| Direct2D | 176 | 0 | 0 | 0 | 176 |
| DX9 and other | 72 | 0 | 0 | 186 | 258 |
| Video and H.264 | 4 | 0 | 0 | 22 | 26 |
| Testsign route | 33 | 0 | 0 | 3 | 36 |
| **Total** | **890** | **0** | **7** | **525** | **1,422** |

- **Official release passes (890 cumulative across the `tester.39` series)**: every previously failing or dev-verified
  suite passes on official release bytes of the `tester.39` series (`39v2` to `39v9`, final `39v9` manifest `530B98ED`
  in run `t39v9`). Highlights include `Direct2D` (`176/176`, 100%, including `GdiInteropTest` and `LargeGeometryTest`),
  `D3D12` (`459/576`, 0 open failures across all non-Metacommand D3D12 suites tested: `G8` DXIL Core `42/42`, `G9` DXIL
  single-instruction `52/52`, `G7` DXIL 16-bit `46/46`, `Raytracing` `13/13`, `G5` Mesh Shaders `63/63` including
  `LargeMesh`, `WGF11 Shader 5x` 333,191 cases, `WGF11 Filter` / `TiledResources`, `WDDM 2.0 History Buffers` and
  `Simple ETW Check`, `RelaxedCasting`, `MaxSamplerDescriptorHeapSize` SM 5.0/5.1, `Shader Disassembly`, `SRVSwizzle`
  and `Static Samplers`, `System Reserved Root Signature Space`, `Indirect Draw`, `SM 6.6 Helper Lanes`,
  `View Instancing`, `Counters And Queries`, `CopyTiles`, `Index Buffer Format and Strip Cut`, and the Direct3D 12
  residency and heap suites `9fde9f03`, `cb84a9f3`, and `8b4498fc` re-verified on `39v9`), `D3D11 and WGF11`
  (`49/103`, 0 open failures: `WGF11 Multi-threading` `16/16` across x64 and WoW64, `WGF11 Async`, `WGF11 Blend`,
  `WGF11 Clipping` x64/subset/WoW64, `WGF11 Fill Rules` x64/WoW64, `WGF11 Depth Stencil` x64 and WoW64 raw pass on
  `39v9`, `WGF11 Draw` x64 `FINAL Passed` on `39v9`, and `D3D11` Conservative Rasterization, Cross Adapter Resource
  Support, Decode Histogram, NegotiateCryptoSessionKeyExchangeMT, PS-Specified Stencil Reference, Rasterizer Ordered
  Views, and Typed UAV Load), `Kernel, WDDM and DXGI` (`97/247`, including `WDDM2 - Map Default Texture` `4/4`, 100%
  after `05347c6b` Basic Test, `WDDM2 Page Fault` suites `a99b31db` and `9ca50ec5`, and `DXGI GDI Interop D3D11` and
  `DXGI GDI Interop D3D10.1` `cf351b6c` and `d3020fb9`), and `DX9 and other` (`72/258`, including `Color Fill` x64 and
  WoW64).
- **Verified on development branches only (0)**: zero suites currently await a release-bytes rerun in the status
  dashboard.
- **Admission rule**: development-branch passes do not count for HLK admission. Every fixed suite passes again on
  official release bytes.
- **Open failures (7)**: all 7 open failures are `Kernel, WDDM and DXGI` `WDDM2` test-escape suites that fail in the
  release flavour because the driver refuses diagnostic test escapes in release builds (zero rendering or driver
  faults): 3 `WDDM2 - Memory Budget Test` suites (`5c1bf14b` Periodic Trim 11, `120c3b0a` Periodic Trim 9, `bebf5a21`
  Trim To Budget 9) and 4 `WDDM2.2 Periodic frame notification` suites (`9a292326`, `90b5803c`, `d697c545`, `fb051089`).
- **Left (525)**: 437 suites not yet run (`434` on `cks` and `3` on `testsign`, including DirectML metacommands,
  remaining D3D11/WGF11 suites such as `WGF11 Filter`, DX9/WoW64, Kernel/Power/PnP suites, and
  `VideoProcessor - Tone mapper contrast` `7dec0d14` which requires optional HLK supplemental content on the
  controller) plus 88 deferred manual, special-configuration, or supplemental-content suites (including the 4 open
  D3D11 video processing suites, the 5 out-of-attestation `OPM` suites, and 11 `XVP` supplemental-content suites).
- **Coverage**: `890` of `1,422` suites pass on official `tester.39` release bytes (`62.6%`).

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
