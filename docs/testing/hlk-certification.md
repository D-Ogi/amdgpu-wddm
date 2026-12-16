# HLK and WHCP certification plan

This document tracks the Windows Hardware Lab Kit (HLK) attestation and certification campaign for the Nagi Windows 11
driver.

<p align="center"><img src="../media/hlk-status-25h2.png" width="860" alt="Windows 11 25H2 HLK attestation progress across driver areas"></p>

## Target environment and routes

- **Hardware**: ASRock BC-250 (`gfx1013`, WDDM 2.9 Full Graphics profile, x64 + WoW64 user-mode drivers).
- **OS and kit**: Windows 11 25H2 (build `26200`) with HLK `10.1.26100.8328` and the official 25H2 compatibility
  playlist (**1,422** selected suites).
- **Active release baseline**: `0.7.216.119-tester.39v7` (driver version `40.7.216.119`).
- **`cks` route (1,386 suites, active)**: Secure Boot on, Custom Kernel Signers (CKS) active, Windows Test Mode off.
- **`testsign` route (36 suites, later)**: 33 of 36 passed on an earlier `tester.39` run and 3 remain.
- **Output protection**: the 6 `OPM` and `HDCP` suites are excluded for attestation by deselecting
  `Device.Graphics.WDDM.DisplayRender.OutputProtection`.

## Campaign status (2026-12-16)

| Area | Passed (`tester.39`) | Dev-branch OK | Open fail | Left (not run + deferred) | Total |
| --- | ---: | ---: | ---: | ---: | ---: |
| D3D12, DXR and DXIL | 295 | +39 | 4 | 238 | 576 |
| Kernel, WDDM and DXGI | 90 | +1 | 2 | 154 | 247 |
| D3D11 and WGF11 | 26 | - | 0 | 77 | 103 |
| Direct2D | 174 | - | 0 | 2 | 176 |
| DX9 and other | 70 | +2 | 0 | 186 | 258 |
| Video and H.264 | 4 | - | 0 | 22 | 26 |
| Testsign route | 33 | - | 0 | 3 | 36 |
| **Total** | **692** | **+42** | **6** | **682** | **1,422** |

- **Official release passes (692)**: includes `G8` DXIL Core (`37/42` on `39v5`, with the remaining 5 fixed in Batch 14),
  `G9` DXIL single-instruction (`52/52` pass), `G7` DXIL 16-bit types (`46/46` pass) and all 16 `WGF11 Multi-threading`
  suites (`16/16` pass across x64 and WoW64), `G5` and D3D12 `Depth Bounds` (`4/4`), `Enhanced Barriers` (`13/13`),
  `Heap CPU Access` (errata `310537` / `321941`), `Heap Tests`, `Independent Devices`, `Late Latch Atomic Copy UINT64`,
  `Overlapping Resources`, `PS-Specified Stencil Reference`, `Rasterizer Ordered Views`, `Shader Cache`, `Typed UAV Load`,
  `UMH Reserved Resource Update Mapping`, `Metacommands`, `Indirect Draw`, `Bundle`, `CommandAllocator`, `CommandList`,
  `Content Protection`, `Copy Queue Timestamps`, `Cross API Sharing of Protected Resources`, `Cross dimension texture
  copy`, `DCL Resubmit`, `TestFlipModes`, `WGF11 Async`, `Blend`, `Clipping`, `Compute Shader`, `Input Assembler`,
  `Precision`, `Tessellation` (errata `306820`), `TiledResources (WoW64)` (errata `4925` / `333199`), `Vertex Shader`,
  `Viewports`, `GDIHW_Functional` (x64 and WoW64), `174` of `176` `Direct2D` suites (5 of them through erratum
  `163565`), and from the first `39v7` jobs `D2D - DImage Effect Tests - ImageSourceFromMapDefaultSurface` (BD-554),
  `D3D12 - 11 on 12 - WGF11 Fill Rules`, `WGF11 D3DWDDM (WoW64)` and `Clear (WoW64)`.
- **Verified on development branches (+42)**: Batches 6 to 18 and 20 pass on hardware with zero driver errors across
  `Filter`, `Multisample`, `Rasterizer`, `Render Targets`, `Resource Access`, `Shader 5x` (full 333,191-case suite and
  PSO Cache), `Streamout`, `TiledResources` (errata `4925`), all 12 of 12 `G6` Raytracing suites (including `State
  Object Creation`, `TraceRay`, `Barriers`, `Barycentric`, and errata `310537` / `321941`), SM 6.6 Atomics (`int32`,
  `float`, `typed 64-bit`), SM 6.6 Helper Lanes in Wave Operations, SM 6.7 Programmable Sample Offsets, `Late Latch
  Atomic Copy` (`Barrier`, `Miscellaneous`, `UINT`), `Multiple Resources` (HeapBAR1), `Placed Views`, `Mesh Shaders`
  (`63/63` including `LargeMesh` `V=256 P=222` and followup tests), `Render Passes`, `WDDM2 - Map Default Texture -
  Basic Test`, and 7 `Debug Layer GBV` validation suites (Batch 20). The `39v7` release has these fixes, and the suites
  run again on its bytes. The 2 `Color Fill` suites (x64 and WoW64, Batch 21, BD-550) pass on development bytes over
  `39v7` and wait for the next release.
- **Admission rule**: development-branch passes do not count for HLK admission. Every fixed suite must pass again on
  final release bytes.
- **Open failures (6)**, all on `39v7` release bytes:
  - 2 `WDDM2 - Map Default Texture` layout suites (`Row Major` and `Device-dependent`): the 11 on 12 part passes, and
    the native Direct3D 11 part fails.
  - `D3D12 - Basic WriteBufferImmediate Test` (case 3), `D3D12 View Instancing` and `D3D12 Resource Serialization`.
  - `D3D12 - Simple ETW Check Test` (BD-506).
- **Not in the open failures**: 19 suites failed on `39v5` or `39v6` and have no fix in `39v7`. They count under "Left"
  until they run again:
  - 4 D3D11 video processing suites (`DX11 Video Rotation`, `DX11 Video Rotation for overlay`, `DX11 VideoProcessing`
    and `DX11 VideoProcessing for Overlay`): the video processor work is still open.
  - 5 `OPM` suites: these are outside attestation (see the output protection item above). Their results on `39v6` are
    not valid, because they ran after the display output was lost on that boot.
  - 2 `Direct2D` suites (`VisualVerification - GdiInteropTest` and `LargeGeometryTest`) and 2 `D3D Cross Proc Sharing`
    suites (x64 and WoW64).
  - D3D12: `Bundle Markers Enabled`, `Counters And Queries`, `History Buffer Format`, `Index Buffer Format and
    Strip Cut` and `Reserved Resource Copy Tiles`.
  - 1 `VideoProcessor - Tone mapper contrast` suite: it needs the optional HLK supplemental content on the controller.
- **Coverage**: `734` of `1,422` suites are verified (`51.6%`).

## Remaining work for full certification

- Finish the remaining `cks` playlist groups (D3D12, D3D11/WGF11, DX9/WoW64, DirectML metacommands, Power/PnP/TDR) and
  fix failing suites in 3 to 5 defect batches.
- Run every dev-verified suite of Batches 6 to 18 and 20 again on the `39v7` release bytes. Batch 21 (`Color Fill`)
  goes into the next release.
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
