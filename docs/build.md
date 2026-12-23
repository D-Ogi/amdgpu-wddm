# Building the driver stack

This guide covers building the kernel driver, user-mode components and release packages from pinned sources. For full
release-set orchestration, see [build-playbook.md](build-playbook.md) and [tools/release/README.md](../tools/release/README.md).

## Workspace layout and prerequisites

Set `BC250_ROOT` to the workspace directory that holds the repository, toolchain and build outputs.

- **Build tools**: Visual Studio 2022/2026 (`cl`, `link`), LLVM `clang-cl` / `lld-link` (`<BC250_ROOT>\toolchain\llvm-23.1.4-win64`),
  CMake, Ninja, `win_flex_bison`, `glslang` and `widl` (for `vkd3d-proton`).
- **Windows SDK and WDK**: unpacked NuGet packages (`Microsoft.Windows.SDK.CPP`, `Microsoft.Windows.WDK.Win32Metadata` /
  `10.0.26100.*`) under `<BC250_ROOT>\toolchain\nuget`. No system-wide WDK installation is required.
- **Python 3.14+**: install Mesa and generator dependencies into `<BC250_ROOT>\scratch\py`:
  ```
  python -m pip install --target <BC250_ROOT>\scratch\py meson==1.12.0 mako==1.4.1 pyyaml==6.0.3 packaging==25.0
  ```

## Compiler and CRT policy

- **User-mode default**: `-Compiler clang-cl` with x86-64-v3 baseline and static C runtime (`-Db_vscrt=mt`). There is no
  implicit fallback to MSVC (`-Compiler msvc` requires `-MsvcReason`).
- **Static CRT check**: release user-mode DLLs must import only Windows system DLLs (no `VCRUNTIME*.dll` or
  `MSVCP*.dll`). The build recipes enforce this check automatically.
- **Flavours**: `-Flavour release` (default for GitHub releases, strips lab diagnostic escapes) or `-Flavour lab`
  (keeps lab diagnostics and raw probe paths).

## Kernel driver (KMD) and host gates

```
pwsh driver\kmd\build.ps1 -Kits <BC250_ROOT>\toolchain\nuget -Out <BC250_ROOT>\scratch\build\bc250kmd
```

This runs the fast quality gates (`tools/quality/quick.ps1`), builds `bc250kmd.sys` and checks the kernel stack budget
(`tools/win/stackbudget.py`).

Run the core host test suites without a lab unit:

```
python -m unittest discover -s tools/regcalc
python -m unittest discover -s tools/diagusb
python -m unittest discover -s tools/packagecheck
python -m unittest discover -s tools/nagi-usb-creator/tests
python tools/facts/gen_facts.py --check
python tools/quality/doclint.py
```

## LLVM (for llvmpipe CPU fallback)

```
git clone --depth 1 --branch llvmorg-23.1.2 https://github.com/llvm/llvm-project.git <BC250_ROOT>\ref\llvm-project-23.1.2
pwsh tools\build\build-llvm.ps1 -Build <BC250_ROOT>\scratch\llvm2312-build -Prefix <BC250_ROOT>\toolchain\llvm2312 -Jobs 12
```

## Mesa (RADV, Zink and llvmpipe)

```
pwsh tools\build\build-mesa.ps1 -Config <name> -Compiler clang-cl -Variant release,isa -Source <mesa-tree> -Build <build-dir>
```

Supported `-Config` values (defined in `tools/build/mesa-configs.json`, all sharing `-Db_vscrt=mt`,
`-Dforce_fallback_for=zlib,libzstd` and `-Dzstd=enabled`):
- `radv`: unified RADV Vulkan ICD (`vulkan_radeon.dll` and `amdgpu_wddm_radv.dll` stamped from one link).
- `zink`: unified Zink D3D10 desktop fallback and system OpenGL 4.6 ICD (`bc250d3d_zink.dll`).
- `llvmpipe-umd`: CPU fallback UMD (`bc250d3d.dll`). Pass `-Llvm <BC250_ROOT>\scratch\llvm2312-build`.

Add `-BuildTests` to build and run the RADV host unit test suites.

## DXVK and vkd3d-proton

```
pwsh tools\build\build-dxvk.ps1  -Config <name> -Compiler clang-cl -Source <dxvk-tree>  -Build <build-dir>
pwsh tools\build\build-vkd3d.ps1 -Config <name> -Compiler clang-cl -Source <vkd3d-tree> -Build <build-dir> -Widl <widl.exe>
```

The user-mode shells, router, control application and setup program build with their own recipes (`build-umd-d3d12.ps1`,
`build-umd-dxvk.ps1`, `build-umd-router.ps1`, `tools/win/amdgpu_wddm_control/build.ps1`,
`tools/win/amdgpu_wddm_setup/build.ps1`). All default to `-Compiler clang-cl` where native C/C++ applies.

## Release packaging and Nagi USB

To package a full release (including the Nagi EFI stage and cross-platform Nagi USB assets), follow
[build-playbook.md](build-playbook.md) and pass `-EfiKitDir <dir> -RequireEfiKit` to `tools/release/build-release.ps1`.
To build the single-file Linux/macOS USB creator zipapp:

```
python tools/nagi-usb-creator/build_zipapp.py -o nagi-usb-creator.pyz
```

## Firmware

GPU firmware blobs are never committed to this repository. Obtain them from upstream `linux-firmware` (`amdgpu/`) and
stage them outside the repository as documented in `tools/release/README.md`.
