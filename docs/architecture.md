# Architecture

Nagi (`amdgpu-wddm`) is an open Windows 11 WDDM driver for AMD GPUs. Applications call the standard Windows Direct3D 12,
Direct3D 11, DXGI, Vulkan, OpenGL and Media Foundation runtimes in `System32`. Nothing of ours is placed next to the
application (the M13 criterion of the [roadmap](archive/00-goal-and-roadmap.md)). Inside the installed adapter driver,
thin WDDM DDI shells wrap proven open-source engines (`vkd3d-proton`, `DXVK` and Mesa `RADV`), as recorded in
[ADR 0017](adr/0017-graphics-stack-direction-after-m12.md).

## 1. Full stack overview

![Nagi native WDDM architecture overview](media/arch-01-overview.svg)

What runs natively today on live Windows 11 25H2 hardware (ASRock BC-250, AMD Cyan Skillfish, `gfx1013`):

- **Windows desktop (DWM) and Direct3D 11:** the registered router (`bc250d3d_router.dll`) routes ordinary D3D11
  applications and the Windows Desktop Window Manager (`dwm.exe`) by default to our native GPU D3D11 shell
  (`amdgpu_wddm_d3d11.dll` + `amdgpu_wddm_dxvk.dll` over hosted RADV) at FL 12_1
  ([M736](facts/d3d.md#m736), [M747](facts/d3d.md#m747), [M770](facts/d3d.md#m770)). Safe fallback paths remain built in
  (`bc250d3d_zink.dll` on GPU Zink, [M772](facts/games.md#m772), and `bc250d3d.dll` on CPU `llvmpipe`,
  [M771](facts/display.md#m771), [M780](facts/d3d.md#m780)).
- **Direct3D 12 and ray tracing:** the system runtime loads `amdgpu_wddm_d3d12.dll` (`engine-ddi/`, ABI 1.13) backed by
  `amdgpu_wddm_vkd3d.dll` (`vkd3d-proton` + `dxil-spirv`), exposing FL 12_1, DXR tier 1.1, ROV, conservative
  rasterization tier 3, mesh shaders and work graphs
  ([M778](facts/d3d.md#m778), [M779](facts/d3d.md#m779), [M780](facts/d3d.md#m780), [M781](facts/d3d.md#m781),
  [M782](facts/d3d.md#m782)). Retail DX12 ray-tracing titles such as The Witcher 3 Remaster and Quake II RTX run on the
  installed driver ([M775](facts/games.md#m775), [M777](facts/games.md#m777)).
- **Vulkan, OpenGL and video:** the system Vulkan 1.4 ICD (x64 and WoW64) runs alongside the unified Zink OpenGL 4.6
  ICD (`bc250d3d_zink.dll`, sharing one binary with the D3D10 desktop fallback) and the GPU compute H.264 Media
  Foundation transform (`amdgpu_wddm_mft_h264.dll`, [M801](facts/d3d.md#m801)). All Mesa libraries (RADV, Zink and
  `llvmpipe`) build from one Mesa commit per release.

## 2. Multi-GPU modularity and upstream reuse

![Multi-GPU per-IP modularity and upstream reuse](media/arch-02-multi-gpu.svg)

Nagi is structured for every AMD GPU generation rather than a single board:

- **Per-IP capability tables:** hardware blocks (`GFX`, `DCN`, `SDMA`, `GMC`, `SMU`, `PSP`, `VCN`) dispatch through
  per-IP tables backed by upstream AMD `amdgpu` code imported through `driver/shim`.
- **Strict board isolation (temporary BC-250 layer):** BC-250 hardware specifics (shared 16 GB GDDR6 memory carveout,
  4-CU harvest and single display route) live strictly behind positive board identification. Related Oberon-family
  silicon variants without display outputs (such as the AMD 4700S desktop kit, unverified on our hardware) stay
  separate from verified BC-250 board rules, and standard AMD GPUs on regular PCs (`GFX10.3`, `GFX11` and `GFX12`) do
  not use this BC-250 layer.
- **Upstream compounding:** fixes in Mesa `RADV`/ACO, `DXVK`, `vkd3d-proton` and `dxil-spirv` improve both Windows 11
  compliance and the Linux graphics stack together.

## 3. Native frame execution path

![Native frame execution path from draw call to display scanout](media/arch-03-frame-pipeline.svg)

Every graphics frame follows one clean hardware path without per-application wrapper DLLs:

1. **Application and `System32` runtime:** unmodified apps call `D3D12Core.dll`, `d3d11.dll`, `dxgi.dll` or `vulkan-1.dll`.
2. **Nagi DDI shell and open engine:** `amdgpu_wddm_d3d12.dll` + `vkd3d-proton`/`dxil-spirv` (or `amdgpu_wddm_d3d11.dll`
   + `DXVK`) translate DDI calls and DXIL/DXBC shaders to SPIR-V with parallel deferred command replay and async PSO
   compilation.
3. **Hosted RADV and ACO:** `amdgpu_wddm_radv.dll` compiles SPIR-V through NIR and ACO into native GPU machine code and
   PM4 indirect buffers.
4. **WDDM kernel (`dxgkrnl` and `bc250kmd.sys`):** manages GPU virtual memory (VidMm), hardware ring submission (VidSch
   on GFX, Compute and SDMA), monitored fences, preemption, TDR recovery and MPO3/IFlip scanout admission.
5. **AMD silicon and display:** executes shaders and flips buffers straight onto DCN hardware planes with interrupt-driven
   VSync and live SMU telemetry exposed through the Nagi Control App.

## 4. Signing compatibility, evidence-driven method and HLK verification

![Signing compatibility, evidence-driven method and Windows 11 HLK attestation](media/arch-04-trust-and-quality.svg)

- **WHQL and Windows security compliance:** the WDDM driver is a standard INF package (`bc250kmd.sys` and UMD DLLs) built
  for HVCI, NX pool compliance, Driver Verifier and UEFI Secure Boot without Windows Test Mode. Preview releases use
  Microsoft's documented Custom Kernel Signers (CKS) mechanism while full Windows 11 25H2 HLK and Static Tools Logo
  (DVL) work proceeds toward Microsoft WHQL signing. Standalone board-setup utilities for the ASRock BC-250 remain
  strictly separate from the WDDM driver package and are not used on standard AMD PCs.
- **Evidence-driven engineering:** register addresses come only from official AMD headers (`tools/regcalc`), every
  hardware claim lives in the machine-checked facts graph ([facts](facts.md)) with positive controls against Linux on the
  same unit, and shipped KMD, UMD shells, setup and control binaries build reproducibly with `/Brepro`
  ([Reproducible builds](archive/design/reproducible-builds.md)).
- **Live Windows 11 25H2 HLK:** continuous official HLK attestation runs against live hardware with Driver Verifier
  enabled ([HLK certification](testing/hlk-certification.md), [DDI coverage](status/README.md)).

## Binary inventory

| File | Role | Built by | Notes |
|---|---|---|---|
| `bc250kmd.sys` | WDDM 3.x kernel-mode driver (`bc250kmd`) | `driver/kmd/build.ps1` | Signed for CKS, wrapping upstream `amdgpu` via `driver/shim` |
| `amdgpu_wddm_d3d12.dll` | Native D3D12 DDI shell (`engine-ddi/`, ABI 1.13) | `tools/build/build-umd-d3d12.ps1` | Registered D3D12 UMD ([M780](facts/d3d.md#m780)) |
| `amdgpu_wddm_vkd3d.dll` | `vkd3d-proton` + `dxil-spirv` engine | `tools/build/vkd3d-configs.json` `ddi-engine` | Internal backend of `amdgpu_wddm_d3d12.dll` |
| `bc250d3d_router.dll` | Registered D3D10/11 UMD process router | `tools/build/build-umd-router.ps1` | Routes DWM and ordinary apps to GPU DXVK by default |
| `amdgpu_wddm_d3d11.dll` | Native D3D10/11 DDI shell | `tools/build/build-umd-dxvk.ps1` | Default GPU D3D11 and DWM shell ([M770](facts/d3d.md#m770)) |
| `amdgpu_wddm_dxvk.dll` | `DXVK` engine | `tools/build/dxvk-configs.json` `ddi-engine` | Internal backend of `amdgpu_wddm_d3d11.dll` |
| `bc250d3d_zink.dll` | Mesa `d3d10umd` and WGL OpenGL 4.6 ICD on Zink | `tools/build/mesa-configs.json` `zink` | Unified GPU fallback for DWM and system OpenGL ICD ([M772](facts/games.md#m772)) |
| `bc250d3d.dll` | Mesa `d3d10umd` on CPU `llvmpipe` | `tools/build/mesa-configs.json` `llvmpipe-umd` | Safe CPU fallback route ([M771](facts/display.md#m771)) |
| `amdgpu_wddm_radv.dll` | Hosted Mesa RADV + ACO backend (x64 and x86) | `tools/build/mesa-configs.json` `radv` | Stamped from the same link as `vulkan_radeon.dll`. Shared GPU backend for D3D12, D3D11 and Zink |
| `vulkan_radeon.dll` | System Vulkan 1.4 ICD (x64 and x86) | `tools/build/mesa-configs.json` `radv` | Upstream RADV name, loaded by `vulkan-1.dll` |
| `amdgpu_wddm_mft_h264.dll` | GPU compute H.264 Media Foundation encoder | `driver/umd/mft-h264/build.ps1` | Registered machine-wide ([M801](facts/d3d.md#m801)) |

## Release provenance

`tools/release/release-sources.json` records the repository, branch, commit and SHA-256 hash of every shipped binary.
The kernel driver, user-mode shells, setup tool, control application and CLI build with `/Brepro`. Meson-built engines
and ICDs remain outside `/Brepro`.
