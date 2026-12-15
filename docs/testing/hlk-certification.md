# HLK and WHCP certification plan

This document tracks the Windows Hardware Lab Kit (HLK) attestation and certification campaign for the Nagi Windows 11
driver.

<p align="center"><img src="../media/hlk-status-25h2.png" width="860" alt="Windows 11 25H2 HLK attestation progress across driver areas"></p>

## Target environment and routes

- **Hardware**: ASRock BC-250 (`gfx1013`, WDDM 2.9 Full Graphics profile, x64 + WoW64 user-mode drivers).
- **OS and kit**: Windows 11 25H2 (build `26200`) with HLK `10.1.26100.8328` and the official 25H2 compatibility
  playlist (**1,422** selected suites).
- **Active release baseline**: `0.7.216.118-tester.39v6` (driver version `40.7.216.118`).
- **`cks` route (1,386 suites, active)**: Secure Boot on, Custom Kernel Signers (CKS) active, Windows Test Mode off.
- **`testsign` route (36 suites, later)**: 33 of 36 passed on an earlier `tester.39` run and 3 remain.
- **Output protection**: the 6 `OPM` and `HDCP` suites are excluded for attestation by deselecting
  `Device.Graphics.WDDM.DisplayRender.OutputProtection`.

## Campaign status (2026-12-15)

| Area | Passed (`tester.39`) | Dev-branch OK | Open fail | Left (not run + deferred) | Total |
| --- | ---: | ---: | ---: | ---: | ---: |
| D3D12, DXR and DXIL | 285 | +40 | 0 | 251 | 576 |
| Kernel, WDDM and DXGI | 90 | +1 | 0 | 156 | 247 |
| D3D11 and WGF11 | 24 | - | 4 | 75 | 103 |
| Direct2D | 18 | - | 0 | 158 | 176 |
| DX9 and other | 67 | - | 2 | 189 | 258 |
| Video and H.264 | 4 | - | 6 | 16 | 26 |
| Testsign route | 33 | - | 0 | 3 | 36 |
| **Total** | **521** | **+41** | **12** | **848** | **1,422** |

- **Official release passes (521)**: includes `G8` DXIL Core (`37/42` on `39v5`, with the remaining 5 fixed in Batch 14),
  `G9` DXIL single-instruction (`52/52` pass), `G7` DXIL 16-bit types (`46/46` pass) and all 16 `WGF11 Multi-threading`
  suites (`16/16` pass across x64 and WoW64), `G5` and D3D12 `Depth Bounds` (`4/4`), `Enhanced Barriers` (`13/13`),
  `Heap CPU Access` (errata `310537` / `321941`), `Heap Tests`, `Independent Devices`, `Late Latch Atomic Copy UINT64`,
  `Overlapping Resources`, `PS-Specified Stencil Reference`, `Rasterizer Ordered Views`, `Shader Cache`, `Typed UAV Load`,
  `UMH Reserved Resource Update Mapping`, `Metacommands`, `Indirect Draw`, `Bundle`, `CommandAllocator`, `CommandList`,
  `Content Protection`, `Copy Queue Timestamps`, `Cross API Sharing of Protected Resources`, `Cross dimension texture
  copy`, `DCL Resubmit`, `TestFlipModes`, `WGF11 Async`, `Blend`, `Clipping`, `Compute Shader`, `Input Assembler`,
  `Precision`, `Tessellation` (errata `306820`), `TiledResources (WoW64)` (errata `4925` / `333199`), `Vertex Shader`,
  `Viewports`, `GDIHW_Functional` (x64 and WoW64), and from the `39v6` run 11 more `Direct2D` suites and 12 more DX9 suites.
- **Verified on development branches (+41, awaiting next release)**: Batches 6 to 18 and 20 pass on hardware with zero
  driver errors across `WGF11 Fill Rules`, `Filter`, `Multisample`, `Rasterizer`, `Render Targets`, `Resource Access`,
  `Shader 5x` (full 333,191-case suite and PSO Cache), `Streamout`, `TiledResources` (errata `4925`), all 12 of 12
  `G6` Raytracing suites (including `State Object Creation`, `TraceRay`, `Barriers`, `Barycentric`, and errata
  `310537` / `321941`), SM 6.6 Atomics (`int32`, `float`, `typed 64-bit`), SM 6.6 Helper Lanes in Wave Operations,
  SM 6.7 Programmable Sample Offsets, `Late Latch Atomic Copy` (`Barrier`, `Miscellaneous`, `UINT`), `Multiple Resources`
  (HeapBAR1), `Placed Views`, `Mesh Shaders` (`63/63` including `LargeMesh` `V=256 P=222` and followup tests),
  `Render Passes`, `WDDM2 - Map Default Texture - Basic Test`, and 7 `Debug Layer GBV` validation suites (Batch 20).
- **Admission rule**: development-branch passes do not count for HLK admission. Every fixed suite must pass again on
  final release bytes in the next package.
- **Open failures (12)**:
  - 2 `Color Fill` suites (x64 and WoW64): the 16-bit-per-pixel UNORM formats (`R5G6B5`, `X1R5G5B5` and `A1R5G5B5`)
    are one step low in the blue channel. The suspected cause is a colour export that rounds toward zero. A host test
    finds this rounding, but it is not traced on the device yet. The fix is in Batch 21 and waits for its hardware run.
  - 4 D3D11 video processing suites (`DX11 Video Rotation`, `DX11 Video Rotation for overlay`, `DX11 VideoProcessing`
    and `DX11 VideoProcessing for Overlay`): the video processor work is still open.
  - 5 `OPM` suites: these are outside attestation (see the output protection item above). They ran after the display
    output was lost on that boot, so their results are not valid and they run again on the next package. The output
    was lost after an adapter TDR during `DXGI Presentation testing - FSPresentMS (WoW64)`. That suite passed through
    an erratum, and the TDR is an open defect.
  - 1 `VideoProcessor - Tone mapper contrast` suite: it needs the optional HLK supplemental content on the controller.
- **Not in the open failures**: 9 suites failed on `39v5` and did not run again on `39v6`, because their graphics code is
  the same. They count under "Left" until the run on the next package:
  - D3D12: `WriteBufferImmediate`, `View Instancing`, `Resource Serialization`, `Bundle Markers`,
    `Counters And Queries`, `Simple ETW Check` and `Copy Tiles`.
  - Kernel: 2 `WDDM2 - Map Default Texture` layout suites.
- **Coverage**: `562` of `1,422` suites are verified (`39.5%`).

## Remaining work for full certification

- Finish the remaining `cks` playlist groups (D3D12, D3D11/WGF11, Direct2D, DX9/WoW64, DirectML metacommands,
  Power/PnP/TDR) and fix failing suites in 3 to 5 defect batches.
- Land the verified development branches (`t39/hlk-batch6..18` and `t39/hlk-batch20`) into the next release and rerun
  every dev-verified suite on final signed bytes. Batch 19 and Batch 21 wait for their hardware runs.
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
