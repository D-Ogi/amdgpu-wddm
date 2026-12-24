<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Third-party components in this release package

Each file of the package below and the licence texts that apply to it. The texts are in `licenses\`, taken from the
named repository at the commit given (each text's repository, path, commit and SHA256: `manifest.json`, list
"licenses"). Commits are full SHA-1 hashes in the named repository. The commit of each file is also in
`manifest.json`, with the recipe and the arguments of its build. `tools/release/third_party_doc.py` compares every
commit of this list with the release source pins and refuses the package on a difference.

## Our own code

PolyForm Noncommercial 1.0.0, licensor D-Ogi: `amdgpu-wddm-LICENSE.md`, `amdgpu-wddm-NOTICE.txt` (the same as LICENSE.md
and NOTICE in the package root).

| File (`payload\`) | Source |
|---|---|
| `adl\atiadlxx.dll`, `wow64\adl\atiadlxy.dll` | amdgpu-wddm `0b80967d2a384962d2b6eccef1a0f13cfa3cdf6a` (`driver/umd/adl`), public ADL subset. Both DriverStore members retain their unique ADL load names |
| `kmd\bc250kmd.sys`, `kmd\bc250kmd.inf` | amdgpu-wddm `0ad910e956d690c07bdc807793fe6e44fb3f60f0`. The .sys also contains the Linux amdgpu code of the next table |
| `d3d12\amdgpu_wddm_d3d12.dll` | amdgpu-wddm `0ad910e956d690c07bdc807793fe6e44fb3f60f0` (`driver/umd/d3d12`), against the `src/util` host bootstrap and `src/amd/vulkan/radv_bc250_history.h` contracts of Mesa `ba70f69dac90fb746323ef04ab5467458d201b3d` |
| `desktop\bc250d3d_router.dll` | amdgpu-wddm `0ad910e956d690c07bdc807793fe6e44fb3f60f0` (`driver/umd/router`) |
| `d3d11\amdgpu_wddm_d3d11.dll`, `d3d11\amdgpu_wddm_d3d11.config` | amdgpu-wddm `0ad910e956d690c07bdc807793fe6e44fb3f60f0` (`driver/umd/dxvk`). The config is the record from `tools/build/write-umd-config.py` at `97b0f39ebc04f8c23c1b2110b9ee0d15034713f6` |
| `wow64\desktop\bc250d3d_router.dll` | amdgpu-wddm `0ad910e956d690c07bdc807793fe6e44fb3f60f0` (`driver/umd/router`), x86 build |
| `wow64\d3d11\amdgpu_wddm_d3d11.dll`, `wow64\d3d11\amdgpu_wddm_d3d11.config` | amdgpu-wddm `0ad910e956d690c07bdc807793fe6e44fb3f60f0` (`driver/umd/dxvk`), x86 build with the `-Arch x86` recipe and the `.def` export of the same commit. The config is the record from `tools/build/write-umd-config.py` at `97b0f39ebc04f8c23c1b2110b9ee0d15034713f6` |
| `wow64\d3d12\amdgpu_wddm_d3d12.dll` | amdgpu-wddm `0ad910e956d690c07bdc807793fe6e44fb3f60f0` (`driver/umd/d3d12`), x86 build with the `-Arch x86` recipe and the `.def` export of the same commit, against the `src/util` host bootstrap and `src/amd/vulkan/radv_bc250_history.h` contracts of Mesa `ba70f69dac90fb746323ef04ab5467458d201b3d` |
| `tools\bc250kmd_cli.exe`, `control\bc250control.dll`, `tools\bc250control.dll` | amdgpu-wddm `0ad910e956d690c07bdc807793fe6e44fb3f60f0` (the CLI and the control DLL from one build of `tools/win/bc250kmd_cli`) |
| `mft\amdgpu_wddm_mft_h264.dll` | amdgpu-wddm `8b93ad86ce61e80821a385741687448ace9dd3e4` (`driver/umd/mft-h264`) |
| `tools\amdgpu_wddm_d3d12caps.exe` | amdgpu-wddm `bc865533dbb671a5a13d8f472ada90934611d3c0` (`tools/win/d3d12caps`) |
| `kmd\amdgpu-state.bin`, `tools\amdgpu-state-installer.exe`, `tools\state-reader.ps1` | amdgpu-wddm `driver/state` and `tools/release/installer`: the state file from the kernel driver build at `0ad910e956d690c07bdc807793fe6e44fb3f60f0`, the state installer at `0ad910e956d690c07bdc807793fe6e44fb3f60f0` |
| `tools\d3d11bench.exe` | amdgpu-wddm `8b93ad86ce61e80821a385741687448ace9dd3e4` (`tools/win/d3d11bench`) |
| `tools\hip\amdhip64.dll`, `tools\hip\vadd.exe`, `tools\hip\bc250hipblas.dll` | amdgpu-wddm `6115ab3527d2e79ae0287dd91d003e9def8dc375` (`compute/hip`: the runtime and the sample, and `compute/hipblas`), experimental |
| `tools\hip\rocm\amdhip64_7.dll`, `tools\hip\rocm\libhipblaslt.dll`, `tools\hip\rocm\attach-rocm-venv.ps1`, `tools\hip\rocm\rocm-files.ps1`, `tools\hip\rocm\payload.json` | amdgpu-wddm `c434348f41daa358e896483116b486b5bbf9e271` (`compute/hip`, `tools/release/installer`: the AMD ABI face, hipBLASLt front and venv attach step), experimental |
| `control\amdgpu_wddm_control.exe` | amdgpu-wddm `0a8ebdad30a9f36f4643f442a0ccba6a203b6d40` (`tools/win/amdgpu_wddm_control`) |
| `control\nagi-usb\nagi-winpe.exe` | amdgpu-wddm `0a8ebdad30a9f36f4643f442a0ccba6a203b6d40` (`tools/win/nagi-usb/winpe`) |
| `efi\bc250-stage.efi` | amdgpu-wddm `dbbb37b03a43edaa27828de64b65c0058e1716e2` (`tools/efi/stage`). Also links the libtpms and OpenSSL code of the next table |
| `tpm\driver\tpmserv.sys`, `tpm\driver\tpmserv.inf` | amdgpu-wddm `dbbb37b03a43edaa27828de64b65c0058e1716e2` (`driver/tpm/filter`) |
| `tpm\tpmcored.exe` | amdgpu-wddm `a34d1463256fe54fe4c97973bb79af4e827accaf` (`driver/tpm/core`). Also links the libtpms and OpenSSL code of the next table |
| `tools\start-confirm.ps1`, `tools\start-confirm-core.ps1`, `tools\dwm-session.ps1`, `tools\release-witness.ps1`, `control\nagi-usb\*.ps1`, `control\nagi-usb\*.cs`, `control\nagi-usb\*.cmd`, `installer\*`, `*.cmd`, `cert\amdgpu-wddm-release.cer`, `kmd\bc250kmd.cat`, `tpm\driver\tpmserv.cat` | amdgpu-wddm (this release) |

## Third-party code in the package

| File (`payload\`) | Component @ commit | Licence texts (`licenses\`) |
|---|---|---|
| `kmd\bc250kmd.sys` | Linux kernel amdgpu sources and register headers, torvalds/linux @ `c03c1a14507dfaf8b856c2608f9ac216021fc222` (v7.3), with DC reference extracts @ `7d0a66e4bb9081d75c82ec4957c50034cb0ea449` (v6.18) | MIT: `Linux-amdgpu-MIT.txt` |
| `efi\bc250-stage.efi` | libtpms (stefanberger/libtpms @ `165c303ccc4784fb3d8cadbb3d71205641ba380b`) and OpenSSL 3.5.9 (openssl/openssl @ `openssl-3.5.9`), linked statically via `tpm_engine.lib` | BSD-3-Clause: `libtpms-BSD-3-Clause.txt`. Apache-2.0: `OpenSSL-Apache-2.0.txt` |
| `tpm\tpmcored.exe` | libtpms (stefanberger/libtpms @ `165c303ccc4784fb3d8cadbb3d71205641ba380b`) and OpenSSL 3.5.9 (openssl/openssl @ `openssl-3.5.9`), linked statically | BSD-3-Clause: `libtpms-BSD-3-Clause.txt`. Apache-2.0: `OpenSSL-Apache-2.0.txt` |
| `efi\db.esl` | Three public Microsoft CA certificates of the Secure Boot db list. Windows UEFI CA 2023 and Windows Production PCA 2011 are byte for byte the files of microsoft/secureboot_objects @ `81b51ff1a4bcbba9f61464df6c2d9413b86f687d` (`PreSignedObjects/DB/Certificates`). Windows Production PCA 2026 RSA2048-SHA256 is not in that repository. The list also holds the image signing certificate of this project | BSD-2-Clause-Patent, Copyright (C) Microsoft Corporation: `secureboot_objects-BSD-2-Clause-Patent.txt` (the file License.txt of that commit). The project takes the PCA 2026 certificate to have the same licence |
| `d3d12\amdgpu_wddm_vkd3d.dll` | vkd3d-proton, D-Ogi/vkd3d-proton @ `edc5fc2b7b5cfb61d035471db220d7adf22d098e` (upstream HansKristian-Work/vkd3d-proton). Corresponding source: https://github.com/D-Ogi/vkd3d-proton/tree/edc5fc2b7b5cfb61d035471db220d7adf22d098e with the submodules pinned there | LGPL-2.1-or-later: `vkd3d-proton-LGPL-2.1.txt`, `vkd3d-proton-COPYING.txt` |
| | with dxil-spirv, D-Ogi/dxil-spirv @ `8894a8c60440fcbd02c7ee313ba2cd3f230dc03b` (upstream HansKristian-Work/dxil-spirv), and its dxbc-spirv, doitsujin/dxbc-spirv @ `ffb2ce3d07acbeebcc0599a6de97c6972a5cea4e` with its SPIRV-Headers @ `c8ad050fcb29e42a2f57d9f59e97488f465c436d` | MIT: `dxil-spirv-MIT.txt` (with the bc-decoder and glslang-spirv notices), `dxbc-spirv-MIT.txt` |
| | with SPIRV-Headers, KhronosGroup/SPIRV-Headers @ `f88a2d766840fc825af1fc065977953ba1fa4a91` and `f6f78c717057ac7f5f3ea021f3f962aaf9d4da7e`, and Vulkan-Headers, KhronosGroup/Vulkan-Headers @ `ee2ec5fd83dafce291024683b50dc89219333076` | `SPIRV-Headers-LICENSE.txt`. Apache-2.0 OR MIT: `Vulkan-Headers-LICENSE.md`, `Vulkan-Headers-Apache-2.0.txt`, `Vulkan-Headers-MIT.txt` |
| `d3d11\amdgpu_wddm_dxvk.dll` | DXVK, D-Ogi/dxvk @ `f24e49d1fa5a0e3b6c9068d3506302305eafd0e8` (upstream doitsujin/dxvk) | zlib: `DXVK-zlib.txt` |
| | with dxbc-spirv, D-Ogi/dxbc-spirv @ `1e5548280024c7f9c20f3df4475278e710b54b57` and its SPIRV-Headers @ `c8ad050fcb29e42a2f57d9f59e97488f465c436d`, and libdisplay-info, doitsujin/libdisplay-info @ `e31831929007a7b46c4150a43597a2ba73d0db76`. Also the OpenVR API header (ValveSoftware/openvr, copy in DXVK `include/openvr`), SPIRV-Headers @ `04f10f650d514df88b76d25e83db360142c7b174` and Vulkan-Headers @ `6802bb4733b63ed5efd3adb308a6c885ef180ea1` | MIT: `dxbc-spirv-MIT.txt`, `libdisplay-info-MIT.txt`. BSD-3-Clause: `OpenVR-BSD-3-Clause.txt`. Also `SPIRV-Headers-LICENSE.txt`, `Vulkan-Headers-LICENSE.md`, `Vulkan-Headers-Apache-2.0.txt`, `Vulkan-Headers-MIT.txt` |
| `vulkan\vulkan_radeon.dll`, `vulkan\radeon_icd.json` | Mesa RADV, D-Ogi/mesa-amdgpu-wddm @ `ba70f69dac90fb746323ef04ab5467458d201b3d` (upstream gitlab.freedesktop.org/mesa/mesa), with zlib 1.3.1 (madler/zlib @ `v1.3.1`, Meson wrap). The ICD manifest is from amdgpu-wddm `df9be61439d03a667e8874e82e0ca67554589eee` | Mesa: `Mesa-license.rst`, `Mesa-MIT.txt`, `Mesa-BSL-1.0.txt`, `Mesa-SGI-B-2.0.txt`, `Mesa-Apache-2.0.txt`, and Zlib `zlib-LICENSE.txt`, and MIT `bc250-fsr4-MIT.txt` (the ported INT8 dot lowering, below) |
| `d3d12\amdgpu_wddm_radv.dll` | Mesa RADV, D-Ogi/mesa-amdgpu-wddm @ `ba70f69dac90fb746323ef04ab5467458d201b3d`, with zlib 1.3.1 (madler/zlib @ `v1.3.1`, Meson wrap) | Mesa texts as above, and Zlib `zlib-LICENSE.txt`, and MIT `bc250-fsr4-MIT.txt` |
| `d3d11\amdgpu_wddm_radv.dll` | Mesa RADV, D-Ogi/mesa-amdgpu-wddm @ `ba70f69dac90fb746323ef04ab5467458d201b3d`, the same build as `d3d12\amdgpu_wddm_radv.dll` | Mesa texts as above, and MIT `bc250-fsr4-MIT.txt` |
| `desktop\amdgpu_wddm_radv.dll` | Mesa RADV, D-Ogi/mesa-amdgpu-wddm @ `e155ebe52baa2bea23d0398bbce39fdd88e688a3`, with zlib 1.3.1 (Meson wrap) | Mesa texts as above, and Zlib `zlib-LICENSE.txt` |
| `desktop\bc250d3d.dll` | Mesa gallium llvmpipe and D3D10 UMD, D-Ogi/mesa-amdgpu-wddm @ `4d1e35a14fe68541bf9a266cbafc41171efa3a49`, with LLVM 23.1.2 (llvm/llvm-project @ `llvmorg-23.1.2`) | Mesa texts as above. Apache-2.0 WITH LLVM-exception: `LLVM-Apache-2.0-WITH-LLVM-exception.txt` |
| `desktop\bc250d3d_zink.dll` | Mesa gallium zink and D3D10 UMD, D-Ogi/mesa-amdgpu-wddm @ `761bc638b2d2700c61155fd384d72aeaba8e6b86` | Mesa texts as above |
| `opengl\amdgpu_wddm_gl.dll` | Mesa gallium zink and the WGL target, D-Ogi/mesa-amdgpu-wddm @ `8ed290efc7e45669624445bc3642b7b022a89f58`, the system OpenGL ICD, for 64-bit applications. This release registers no 32-bit OpenGL driver. The package therefore carries no x86 build of it. With zlib 1.3.1 (madler/zlib @ `v1.3.1`, Meson wrap) | Mesa texts as above, and Zlib `zlib-LICENSE.txt` |
| `wow64\d3d11\amdgpu_wddm_dxvk.dll` | DXVK, D-Ogi/dxvk @ `f24e49d1fa5a0e3b6c9068d3506302305eafd0e8`, x86 build of the commit of `d3d11\amdgpu_wddm_dxvk.dll`, with the dxbc-spirv, libdisplay-info, OpenVR, SPIRV-Headers and Vulkan-Headers commits of `d3d11\amdgpu_wddm_dxvk.dll` | the texts of `d3d11\amdgpu_wddm_dxvk.dll` above |
| `wow64\d3d11\amdgpu_wddm_radv.dll` | Mesa RADV, D-Ogi/mesa-amdgpu-wddm @ `ba70f69dac90fb746323ef04ab5467458d201b3d`, x86 build of the commit of `d3d12\amdgpu_wddm_radv.dll`, with zlib 1.3.1 (Meson wrap) | Mesa texts as above, and Zlib `zlib-LICENSE.txt`, and MIT `bc250-fsr4-MIT.txt` |
| `wow64\vulkan\vulkan_radeon.dll`, `wow64\vulkan\radeon_icd.json` | Mesa RADV, D-Ogi/mesa-amdgpu-wddm @ `ba70f69dac90fb746323ef04ab5467458d201b3d`, x86 build, with zlib 1.3.1 (Meson wrap). The ICD manifest is from amdgpu-wddm `df9be61439d03a667e8874e82e0ca67554589eee` | Mesa texts as above, and Zlib `zlib-LICENSE.txt`, and MIT `bc250-fsr4-MIT.txt` |
| `wow64\d3d12\amdgpu_wddm_vkd3d.dll` | vkd3d-proton, D-Ogi/vkd3d-proton @ `edc5fc2b7b5cfb61d035471db220d7adf22d098e`, x86 build of the commit of `d3d12\amdgpu_wddm_vkd3d.dll`, with the dxil-spirv, dxbc-spirv, SPIRV-Headers and Vulkan-Headers commits of `d3d12\amdgpu_wddm_vkd3d.dll`. Corresponding source: https://github.com/D-Ogi/vkd3d-proton/tree/edc5fc2b7b5cfb61d035471db220d7adf22d098e with the submodules pinned there | the texts of `d3d12\amdgpu_wddm_vkd3d.dll` above |
| `wow64\d3d12\amdgpu_wddm_radv.dll` | Mesa RADV, D-Ogi/mesa-amdgpu-wddm @ `ba70f69dac90fb746323ef04ab5467458d201b3d`, the same x86 build as `wow64\d3d11\amdgpu_wddm_radv.dll` | Mesa texts as above, and MIT `bc250-fsr4-MIT.txt` |
| `wow64\desktop\bc250d3d.dll` | Mesa gallium llvmpipe and D3D10 UMD, D-Ogi/mesa-amdgpu-wddm @ `4d1e35a14fe68541bf9a266cbafc41171efa3a49`, x86 build, with LLVM 23.1.2 (llvm/llvm-project @ `llvmorg-23.1.2`, x86) | Mesa texts as above. Apache-2.0 WITH LLVM-exception: `LLVM-Apache-2.0-WITH-LLVM-exception.txt` |
| `tools\vulkaninfo.exe` | vulkaninfo 1.4.335, KhronosGroup/Vulkan-Tools @ `vulkan-sdk-1.4.335.0`, the unmodified LunarG Vulkan SDK binary. Upstream has no NOTICE file | Apache-2.0: `Vulkan-Tools-LICENSE.txt` |
| `redist\vc_redist.x64.exe` | Microsoft Visual C++ 2015-2022 Redistributable (x64) 14.44.35211, Microsoft Corporation, downloaded unchanged from https://aka.ms/vs/17/release/vc_redist.x64.exe and signed by Microsoft. The installer runs it only for the llama.cpp extra, when the runtime is missing or older than 14.44. It installs Microsoft's own files in System32 | Microsoft redistributable, under the Visual Studio licence terms that the installer itself shows. No text in `licenses\` |
| `redist\VulkanRT-X64-1.4.363.0-Installer.exe` | Vulkan Runtime 1.4.363.0, LunarG, Inc.: the Khronos Vulkan loader (`vulkan-1.dll`, KhronosGroup/Vulkan-Loader, x64 and x86) and vulkaninfo, downloaded unchanged from https://sdk.lunarg.com/sdk/download/1.4.363.0/windows/VulkanRT-X64-1.4.363.0-Installer.exe and signed by LunarG. The installer runs it when `System32\vulkan-1.dll` or `SysWOW64\vulkan-1.dll` is missing or older than 1.4.363.0, and it installs LunarG's own files in System32 and SysWOW64 | Apache-2.0 and MIT, the text that LunarG ships with the runtime: `VulkanRT-License.txt` |

The Mesa, DXVK and vkd3d-proton licence texts are the same files at every commit of that repository in this release.

Each commit in this table is the commit that the build used. The terms of a file of a fork are the terms that the file
states at that commit, which this table names. The new terms of a fork apply from the commit that adds its `NOTICE`
file, and a release that builds from such a commit names it here. The Direct3D 12 engine builds the upstream
dxbc-spirv that dxil-spirv pins, and not the dxbc-spirv fork of this project, which the Direct3D 11 engine builds.

The file CONTENTS.md of this package names every file of the package, with its version, the licence of the work
of this project in it, and the commit it was built from.

The Direct3D 12 engine `amdgpu_wddm_vkd3d.dll` stays under the GNU LGPL, version 2.1 or later. The `NOTICE` file of
this project states an additional permission for it. The permission lets you link the engine with the other parts of
this project and use the result under the terms of this project. You may replace the engine with a changed version of
your own. The engine keeps its own terms in each case.

This product uses vkd3d-proton with changes for Nagi (amdgpu-wddm), https://github.com/D-Ogi/vkd3d-proton, under the GNU Lesser General Public License, version 2.1 or later.

The RADV files of the system, hosted and wow64 lines contain the gfx1013 lowering of signed packed 4x8 dot products
(INT8). This code is ported from dmorazasanchez/bc250-fsr4 (https://github.com/dmorazasanchez/bc250-fsr4), commit
`2f0a283815dc863f8b9c365b984877b64d2b5963`, file `bc250-fsr4-v3.patch`. The ported commits keep their author. The
licence is MIT: `bc250-fsr4-MIT.txt` is the LICENSE of that repository at
`fd4e9dc760241f61e5fe5c77b1cd5ef862b82134`. The patch file is the same at both commits.

The Mesa files of this release come from worktrees with no local change at the commits named above. No file of this
release needs a patch on top of its commit.

## Not part of this package

| What | Source | Licence text (`licenses\`) |
|---|---|---|
| GPU firmware `cyan_skillfish2_*.bin` (8 files), installed to `C:\BC250\firmware` | downloaded at install time from linux-firmware `2b8daaf611fbade74f26a5b58ec1defe6a02f5e0`, under LICENSE.amdgpu. It is not part of this package | AMD redistributable binary licence: `LICENSE.amdgpu` |
