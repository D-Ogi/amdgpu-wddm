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
- **Active release baseline**: `0.7.216.122-tester.39v10` (driver version `40.7.216.122`).
- **`cks` route (1,386 suites, active)**: Secure Boot on, Custom Kernel Signers (CKS) active, Windows Test Mode off.
- **`testsign` route (36 suites, later)**: 33 of 36 passed on an earlier `tester.39` run and 3 remain.
- **Output protection**: the 6 `OPM` and `HDCP` suites are excluded for attestation by deselecting
  `Device.Graphics.WDDM.DisplayRender.OutputProtection`.

## Campaign status (2026-12-22)

| Area | Passed (`tester.39`) | Dev-branch OK | Open fail | Left (not run + deferred) | Total |
| --- | ---: | ---: | ---: | ---: | ---: |
| D3D12, DXR and DXIL | 459 | 0 | 0 | 117 | 576 |
| Kernel, WDDM and DXGI | 97 | 0 | 7 | 143 | 247 |
| D3D11 and WGF11 | 64 | 0 | 1 | 38 | 103 |
| Direct2D | 176 | 0 | 0 | 0 | 176 |
| DX9 and other | 72 | 0 | 0 | 186 | 258 |
| Video and H.264 | 4 | 0 | 0 | 22 | 26 |
| Testsign route | 33 | 0 | 0 | 3 | 36 |
| **Total** | **905** | **0** | **8** | **509** | **1,422** |

- **Official release passes (905 cumulative across the `tester.39` series)**: counts use the final HLK status after
  Microsoft errata filters (126 of 905 passes use a filter). Latest counts come from `tester.39` candidates (181) and
  releases `v3` through `v10` (`v10` adds 5 passes up to 2026-12-22 23:31Z).
- **Area highlights**:
  - `Direct2D`: `176/176` (100%), including `GdiInteropTest` and `LargeGeometryTest`.
  - `D3D12, DXR and DXIL`: `459/576` with 0 open failures. All non-Metacommand D3D12 suites pass, including DXIL Core,
    16-bit DXIL, Raytracing (`13/13`), Mesh Shaders (`63/63`), `WGF11 Shader 5x`, and Tiled Resources. Of the 459
    passes, 40 are `D3D12 - Metacommands` suites where the checked log (`2f9371a9`) skips the operator because the
    driver offers no hardware metacommand.
  - `D3D11 and WGF11`: `64/103`, including `WGF11 Multi-threading` (`16/16`), `WGF11 Async`, `WGF11 Blend`,
    `WGF11 Clipping`, `WGF11 Fill Rules`, `WGF11 Depth Stencil`, `WGF11 Draw`, and `WGF11 Filter` (`v10`).
    The raw `WGF11 Rasterizer` log still reports incorrect values in four sub-groups under an errata filter.
  - `Kernel, WDDM and DXGI`: `97/247`, including `WDDM2 - Map Default Texture` (`4/4`), `WDDM2 Page Fault`, and
    `DXGI GDI Interop`.
  - `DX9 and other`: `72/258`, including `Color Fill` x64 and WoW64.
- **Verified on development branches only (0)**: zero suites currently await a release-bytes rerun in the status
  dashboard.
- **Admission rule**: development-branch passes do not count for HLK admission. Every fixed suite passes again on
  official release bytes.
- **Open failures (8)**:
  - Seven `Kernel, WDDM and DXGI` suites fail because Windows (`dxgkrnl`) refuses diagnostic test escapes when test
    signing is off: 3 `WDDM2 - Memory Budget Test` suites (`5c1bf14b`, `120c3b0a`, `bebf5a21`) and 4
    `WDDM2.2 Periodic frame notification` suites (`9a292326`, `90b5803c`, `d697c545`, `fb051089`).
  - One `D3D11 and WGF11` suite: `WGF11 Interfaces` x64 (`8e750e13`, result 9161), whose fix targets the next release.
- **Left (509)**: 421 suites not yet run (418 on `cks` and 3 on `testsign`) plus 88 deferred manual,
  special-configuration, or supplemental-content suites.
- **Coverage**: `905` of `1,422` suites pass on official `tester.39` release bytes (`63.6%`).

## Remaining work for full certification

- Finish the remaining `cks` playlist groups (D3D11/WGF11, DX9/WoW64, DirectML metacommands, Power/PnP/TDR) and resolve
  remaining defects in focused batches.
- Run the remaining 3 `testsign` suites, HVCI readiness, `DF - InfVerif`, and `Static Tools Logo Test` (DVL), plus
  multi-display and hibernation hardware coverage where applicable.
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
