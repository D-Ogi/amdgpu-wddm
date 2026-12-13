# Architecture

## What "native" means here

Applications call the standard D3D11, D3D12 and DXGI runtimes in System32, which load the installed driver of
the adapter. Nothing of ours is placed next to the application (the M13 criterion of the
[roadmap](archive/00-goal-and-roadmap.md)). Inside that driver, DXVK (D3D11), vkd3d-proton (D3D12) and RADV
(Vulkan) are internal backends, loaded by our user-mode driver, not by the application: the project decision,
recorded in [ADR 0017](adr/0017-graphics-stack-direction-after-m12.md) items 1, 2, 4 and 5. That is the
intended architecture. What is measured today is less:

- **D3D11:** the system runtime renders on the GPU through our user-mode driver in bounded test clients
  ([M736](facts/d3d.md#m736), [M747](facts/d3d.md#m747), [M752](facts/d3d.md#m752)) and creates a device at FL 12_1
  ([M770](facts/d3d.md#m770)). An application router, registered in the
  D3D10 and D3D11 slots, sends ordinary D3D11 applications to that driver, and retail titles ran on it in
  the lab. Windows components keep the CPU desktop driver, which offers FL 10_0
  ([M780](facts/d3d.md#m780)). DWM itself composes on the GPU
  through a separate hosted driver ([M772](facts/games.md#m772)).
- **D3D12:** the system runtime loads our registered D3D12 driver and renders through it. Measured so far:
  - copy, draw, scene and Present exact ([M778](facts/d3d.md#m778), [M779](facts/d3d.md#m779)).
  - a device at FL 12_1 under the driver's defaults ([M780](facts/d3d.md#m780)).
  - ROV and conservative rasterization tier 3 exact ([M781](facts/d3d.md#m781)).
  - DXR exact ([M782](facts/d3d.md#m782)). Ray-tracing tier 1.1 became the driver's default report
    after that fact, in commit `7373ae6c`, which no fact states yet.
  - The Witcher 3 Remaster DX12 edition with RT, every screenshot correct ([M775](facts/games.md#m775),
    [M777](facts/games.md#m777)).

  These are functional tests on one unit, not a conformance run. The earlier Witcher 3 results
  ([M571](facts/games.md#m571), [M573](facts/games.md#m573)) were per-application: vkd3d-proton and DXVK's `dxgi.dll` sat next
  to the game, which is exactly what the native design removes.

## Layers

```
application: D3D11 / D3D12 / DXGI calls, nothing of ours next to it
  -> Microsoft runtime in System32: d3d11.dll, d3d12.dll + D3D12Core.dll, dxgi.dll
  -> our user-mode driver (the adapter's UserModeDriverName)
       D3D11: shell amdgpu_wddm_d3d11.dll (driver/umd/dxvk)             + engine amdgpu_wddm_dxvk.dll
       D3D12: shell amdgpu_wddm_d3d12.dll (driver/umd/d3d12, engine-ddi/) + engine amdgpu_wddm_vkd3d.dll
       desktop today: a router sends DWM to bc250d3d_zink.dll (Mesa d3d10umd on Zink over hosted RADV)
                      and other D3D10/11 processes to bc250d3d.dll (the same frontend on llvmpipe, CPU)
  -> hosted RADV amdgpu_wddm_radv.dll, driven through the runtime's callbacks
  -> dxgkrnl (VidMm, VidSch) -> bc250kmd.sys (driver/kmd) -> GPU
Vulkan applications: Vulkan loader -> vulkan_radeon.dll (system ICD) -> dxgkrnl -> bc250kmd.sys -> GPU
```

| File | Role | Built by | State of the name |
|---|---|---|---|
| `bc250kmd.sys`, service `bc250kmd` | kernel-mode driver | `driver/kmd/build.ps1` | Baseline, not renamed |
| `bc250d3d.dll` | desktop D3D10/11 UMD on llvmpipe | `tools/build/mesa-configs.json` `llvmpipe-umd` | Baseline for D3D10/11 processes other than DWM, and DWM's CPU fallback route ([M771](facts/display.md#m771)) |
| `bc250d3d_zink.dll` | the same frontend on Zink over hosted RADV | `mesa-configs.json` `zink-umd` | Deployed: DWM composes on it since 2026-10-01 ([M772](facts/games.md#m772)) |
| `vulkan_radeon.dll` | system Vulkan ICD | `mesa-configs.json` `radv` | Baseline (upstream RADV name) |
| `amdgpu_wddm_radv.dll` | hosted RADV loaded by the D3D11 and D3D12 shells | no recipe: a `vulkan_radeon.dll` build staged under this name | Registered beside the D3D12 shell ([M780](facts/d3d.md#m780)). Was `bc250radv.dll` |
| `bc250d3d_router.dll` | the registered D3D10/11 UMD: routes DWM and applications to one of the UMDs here | `tools/build/build-umd-router.ps1` | Registered since 2026-10-01. Its shipped policy is `gpu-default`, which sends ordinary applications to the GPU UMD (M14.1) |
| `amdgpu_wddm_d3d11.dll` | D3D10/11 DDI shell | `tools/build/build-umd-dxvk.ps1` | Renamed from `bc250d3d11.dll` (M756). The application router reaches it, and the router's shipped default policy sends ordinary D3D11 applications there (M14.1, [M770](facts/d3d.md#m770)) |
| `amdgpu_wddm_dxvk.dll` | DXVK engine | `tools/build/dxvk-configs.json` `ddi-engine` | Shipped in the release package (`tools/release/release-sources.json`). Renamed from `bc250dxvk.dll` (M755) |
| `amdgpu_wddm_d3d12.dll` | D3D12 DDI shell over the vkd3d-proton engine (`engine-ddi/`) | `tools/build/build-umd-d3d12.ps1` | Registered as the adapter's D3D12 user-mode driver on unit A ([M780](facts/d3d.md#m780)). It began as the diagnostic shell of M763 |
| `amdgpu_wddm_vkd3d.dll` | vkd3d-proton engine | `tools/build/vkd3d-configs.json` `ddi-engine` | Registered beside the D3D12 shell ([M780](facts/d3d.md#m780)). Renamed from `bc250vkd3d.dll`. Standalone controls M757, M759 |
| `amdgpu_wddm_mft_h264.dll` | H.264 encoder Media Foundation transform, eight stages on D3D11 compute | `driver/umd/mft-h264/build.ps1` | Shipped in the release and registered machine wide. The cases of 2026-10-06 loaded their own copy of the transform and encoded on unit A's GPU ([M801](facts/d3d.md#m801)). No case activated the machine-wide copy yet |

## Release provenance

`tools/release/release-sources.json` records the repository, branch, commit and hash of every shipped binary.
The kernel driver, user-mode shells, control application and CLI build with `/Brepro`
([Reproducible builds](archive/design/reproducible-builds.md)). Meson-built engines and ICDs stay outside `/Brepro`.

