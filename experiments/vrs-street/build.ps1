# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Builds Nagi Bench (unified D3D11 + D3D12 + Vulkan GPU visual benchmark) with clang-cl x86-64-v3.
param(
    [string]$OutDir = '',
    [switch]$Plan,
    [switch]$ShadersOnly
)
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $OutDir) { $OutDir = Join-Path $root 'out' }

if ($Plan) {
    $sig = (Get-FileHash -LiteralPath (@($PSCommandPath, "$root/shader_list.ps1") + (Get-ChildItem "$root/src" -File | Sort-Object Name).FullName)).Hash -join ''
    $sig | Set-Content "$root/build.plan"
    return
}
if (-not $ShadersOnly) {
    $sig = (Get-FileHash -LiteralPath (@($PSCommandPath, "$root/shader_list.ps1") + (Get-ChildItem "$root/src" -File | Sort-Object Name).FullName)).Hash -join ''
    if (-not (Test-Path -LiteralPath "$root/build.plan") -or (Get-Content "$root/build.plan") -ne $sig) {
        throw 'Inputs changed (run -Plan first)'
    }
}

$genDir = Join-Path $OutDir 'gen'
New-Item -ItemType Directory -Force $OutDir, $genDir | Out-Null
$env:TEMP = $env:TMP = $genDir

$bcRoot      = if ($env:BC250_ROOT) { $env:BC250_ROOT } else { throw 'Set BC250_ROOT to the directory that holds toolchain' }
$clangCl     = Join-Path $bcRoot 'toolchain\llvm-23.1.4-win64\bin\clang-cl.exe'
$sdkRoot     = Join-Path $bcRoot 'toolchain\nuget\microsoft.windows.sdk.cpp\c'
$sdkVer      = '10.0.26100.0'
$fxc         = Join-Path $sdkRoot "bin\$sdkVer\x64\fxc.exe"
$dxc         = Join-Path $bcRoot 'toolchain\dxc-1.9\bin\x64\dxc.exe'
$glslc       = Join-Path $bcRoot 'toolchain\vk-build\Library\bin\glslc.exe'
$spirvVal    = Join-Path $bcRoot 'toolchain\vk-build\Library\bin\spirv-val.exe'
$vkInc       = Join-Path $bcRoot 'toolchain\vk-build\Library\include'
$agilityRoot = Join-Path $bcRoot 'toolchain\nuget\microsoft.direct3d.d3d12.1.621.0\build\native'
$agilityInc  = Join-Path $agilityRoot 'include'
$agilityBin  = Join-Path $agilityRoot 'bin\x64'
$srcDir      = Join-Path $root 'src'

$requiredPaths = @($fxc, $dxc, $glslc, $spirvVal)
if (-not $ShadersOnly) {
    $requiredPaths += @($clangCl, $vkInc, $agilityInc, $agilityBin)
}
foreach ($p in $requiredPaths) {
    if (-not (Test-Path -LiteralPath $p)) { throw "Missing required toolchain path: $p" }
}

. "$PSScriptRoot/shader_list.ps1"

$fxcPass = 0
$glslcPass = 0
$dxcDxil69Pass = 0
$dxcDxil68Pass = 0
$dxcSpvPass = 0
$spirvVal11Pass = 0
$spirvVal13Pass = 0

Write-Host "[1/4] Compiling $($shaders.Count) base shaders (DXBC SM 5.0 + Vulkan 1.1 SPIR-V + spirv-val)..."
$dxbcHdr = [System.Text.StringBuilder]::new()
[void]$dxbcHdr.AppendLine('#pragma once')
[void]$dxbcHdr.AppendLine('#include <cstdint>')
[void]$dxbcHdr.AppendLine('#include <cstddef>')
[void]$dxbcHdr.AppendLine('namespace nagi {')

$spvHdr = [System.Text.StringBuilder]::new()
[void]$spvHdr.AppendLine('#pragma once')
[void]$spvHdr.AppendLine('#include <cstdint>')
[void]$spvHdr.AppendLine('#include <cstddef>')
[void]$spvHdr.AppendLine('namespace nagi {')

$embeddedManifest = [System.Text.StringBuilder]::new()
[void]$embeddedManifest.AppendLine('#pragma once')
[void]$embeddedManifest.AppendLine('// Auto-generated umbrella header for all embedded DXBC, DXIL (SM 6.9/6.8), and SPIR-V shaders.')
[void]$embeddedManifest.AppendLine('#include "gen/shaders_dxbc.h"')
[void]$embeddedManifest.AppendLine('#include "gen/shaders_spv.h"')
[void]$embeddedManifest.AppendLine('#include "gen/shaders_mesh_dxil.h"')
[void]$embeddedManifest.AppendLine('#include "gen/shaders_mesh_spv.h"')
[void]$embeddedManifest.AppendLine('')
[void]$embeddedManifest.AppendLine('// Embedded base shaders (DXBC SM 5.0 + Vulkan 1.1 SPIR-V):')

foreach ($s in $shaders) {
    $cso = Join-Path $genDir "$($s.Name).cso"
    $spv = Join-Path $genDir "$($s.Name).spv"
    $src = $s.Src
    if (-not $src -or -not (Test-Path -LiteralPath $src)) { throw "Missing shader source for $($s.Name): $src" }

    & $fxc /nologo /WX /O3 /I $srcDir /T $s.DxProfile /E $s.Name /Fo $cso $src
    if ($LASTEXITCODE -ne 0) { throw "fxc failed for $($s.Name)" }
    $fxcPass++

    & $glslc -x hlsl -O -Werror -I $srcDir -DNAGI_SPIRV=1 --target-env=vulkan1.1 "-fshader-stage=$($s.VkStage)" "-fentry-point=$($s.Name)" -o $spv $src
    if ($LASTEXITCODE -ne 0) { throw "glslc failed for $($s.Name)" }
    $glslcPass++

    & $spirvVal --target-env vulkan1.1 $spv
    if ($LASTEXITCODE -ne 0) { throw "spirv-val (vulkan1.1) failed for $($s.Name)" }
    $spirvVal11Pass++

    $bDx = [IO.File]::ReadAllBytes($cso)
    [void]$dxbcHdr.AppendLine("static const uint8_t kDxbc_$($s.Name)[$($bDx.Length)] = {")
    for ($i = 0; $i -lt $bDx.Length; $i += 16) {
        $end = [Math]::Min($i + 15, $bDx.Length - 1)
        $chunk = ($bDx[$i..$end] | ForEach-Object { "0x{0:X2}" -f $_ }) -join ','
        [void]$dxbcHdr.AppendLine("  $chunk,")
    }
    [void]$dxbcHdr.AppendLine('};')
    [void]$dxbcHdr.AppendLine("static const size_t kDxbc_$($s.Name)_Size = $($bDx.Length)u;")

    $bSpv = [IO.File]::ReadAllBytes($spv)
    if (($bSpv.Length % 4) -ne 0) { throw "SPIR-V not 4-byte aligned for $($s.Name)" }
    $wCount = $bSpv.Length / 4
    [void]$spvHdr.AppendLine("static const uint32_t kSpv_$($s.Name)[$wCount] = {")
    for ($w = 0; $w -lt $wCount; $w += 8) {
        $wEnd = [Math]::Min($w + 7, $wCount - 1)
        $vals = for ($k = $w; $k -le $wEnd; $k++) {
            $u = [BitConverter]::ToUInt32($bSpv, $k * 4)
            "0x{0:X8}u" -f $u
        }
        [void]$spvHdr.AppendLine("  $($vals -join ','),")
    }
    [void]$spvHdr.AppendLine('};')
    [void]$spvHdr.AppendLine("static const size_t kSpv_$($s.Name)_Bytes = $($bSpv.Length)u;")

    $srcLeaf = Split-Path -Leaf $src
    [void]$embeddedManifest.AppendLine("//   $($s.Name) [$srcLeaf]: kDxbc_$($s.Name) ($($bDx.Length) B), kSpv_$($s.Name) ($($bSpv.Length) B)")
}
[void]$dxbcHdr.AppendLine('} // namespace nagi')
[void]$spvHdr.AppendLine('} // namespace nagi')

[IO.File]::WriteAllText((Join-Path $genDir 'shaders_dxbc.h'), $dxbcHdr.ToString(), [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText((Join-Path $genDir 'shaders_spv.h'),  $spvHdr.ToString(),  [Text.UTF8Encoding]::new($false))

Write-Host "[2/4] Compiling $($meshShaders.Count) SM 6.9 + SM 6.8 shaders (DXIL SM 6.9/6.8 + Vulkan 1.3 SPIR-V + spirv-val)..."

$meshDxilHdr = [System.Text.StringBuilder]::new()
[void]$meshDxilHdr.AppendLine('#pragma once')
[void]$meshDxilHdr.AppendLine('#include <cstdint>')
[void]$meshDxilHdr.AppendLine('#include <cstddef>')
[void]$meshDxilHdr.AppendLine('namespace nagi {')

$meshSpvHdr = [System.Text.StringBuilder]::new()
[void]$meshSpvHdr.AppendLine('#pragma once')
[void]$meshSpvHdr.AppendLine('#include <cstdint>')
[void]$meshSpvHdr.AppendLine('#include <cstddef>')
[void]$meshSpvHdr.AppendLine('namespace nagi {')

[void]$embeddedManifest.AppendLine('')
[void]$embeddedManifest.AppendLine('// Embedded SM 6.9 / SM 6.8 shaders (DXIL SM 6.9 + SM 6.8 + Vulkan 1.3 SPIR-V):')

function Append-DxilByteArray([System.Text.StringBuilder]$sb, [string]$symName, [byte[]]$bytes) {
    [void]$sb.AppendLine("static const uint8_t $($symName)[$($bytes.Length)] = {")
    for ($i = 0; $i -lt $bytes.Length; $i += 16) {
        $end = [Math]::Min($i + 15, $bytes.Length - 1)
        $chunk = ($bytes[$i..$end] | ForEach-Object { "0x{0:X2}" -f $_ }) -join ','
        [void]$sb.AppendLine("  $chunk,")
    }
    [void]$sb.AppendLine('};')
    [void]$sb.AppendLine("static const size_t $($symName)_Size = $($bytes.Length)u;")
}

foreach ($ms in $meshShaders) {
    $prof69 = $ms.Profile
    $prof68 = $ms.Profile -replace '_6_9$', '_6_8'
    $dxil69 = Join-Path $genDir "$($ms.Name).dxil"
    $dxil68 = Join-Path $genDir "$($ms.Name)_sm68.dxil"
    $spv    = Join-Path $genDir "$($ms.Name).spv"

    & $dxc -nologo -WX -O3 -enable-16bit-types -I $srcDir -T $prof69 -E $ms.Name -Fo $dxil69 $ms.Src
    if ($LASTEXITCODE -ne 0) { throw "dxc DXIL SM 6.9 failed for $($ms.Name)" }
    $dxcDxil69Pass++

    & $dxc -nologo -WX -O3 -enable-16bit-types -I $srcDir -T $prof68 -E $ms.Name -Fo $dxil68 $ms.Src
    if ($LASTEXITCODE -ne 0) { throw "dxc DXIL SM 6.8 failed for $($ms.Name)" }
    $dxcDxil68Pass++

    $spvArgs = @('-nologo', '-WX', '-O3', '-enable-16bit-types', '-I', $srcDir, '-spirv', '-DNAGI_SPIRV=1', '-fspv-target-env=vulkan1.3')
    if ($ms.MeshExt) { $spvArgs += '-fspv-extension=SPV_EXT_mesh_shader' }
    $spvArgs += @('-T', $prof69, '-E', $ms.Name, '-Fo', $spv, $ms.Src)
    & $dxc @spvArgs
    if ($LASTEXITCODE -ne 0) { throw "dxc SPIR-V 1.3 failed for $($ms.Name)" }
    $dxcSpvPass++

    & $spirvVal --target-env vulkan1.3 $spv
    if ($LASTEXITCODE -ne 0) { throw "spirv-val (vulkan1.3) failed for $($ms.Name)" }
    $spirvVal13Pass++

    $bDx69 = [IO.File]::ReadAllBytes($dxil69)
    $bDx68 = [IO.File]::ReadAllBytes($dxil68)
    Append-DxilByteArray $meshDxilHdr "kDxil_$($ms.Name)"      $bDx69
    Append-DxilByteArray $meshDxilHdr "kDxil_SM68_$($ms.Name)" $bDx68

    $bSpv = [IO.File]::ReadAllBytes($spv)
    if (($bSpv.Length % 4) -ne 0) { throw "SPIR-V not 4-byte aligned for $($ms.Name)" }
    $wCount = $bSpv.Length / 4
    [void]$meshSpvHdr.AppendLine("static const uint32_t kSpv_$($ms.Name)[$wCount] = {")
    for ($w = 0; $w -lt $wCount; $w += 8) {
        $wEnd = [Math]::Min($w + 7, $wCount - 1)
        $vals = for ($k = $w; $k -le $wEnd; $k++) {
            $u = [BitConverter]::ToUInt32($bSpv, $k * 4)
            "0x{0:X8}u" -f $u
        }
        [void]$meshSpvHdr.AppendLine("  $($vals -join ','),")
    }
    [void]$meshSpvHdr.AppendLine('};')
    [void]$meshSpvHdr.AppendLine("static const size_t kSpv_$($ms.Name)_Bytes = $($bSpv.Length)u;")

    $srcLeaf = Split-Path -Leaf $ms.Src
    [void]$embeddedManifest.AppendLine("//   $($ms.Name) [$srcLeaf]: kDxil_$($ms.Name) ($($bDx69.Length) B), kDxil_SM68_$($ms.Name) ($($bDx68.Length) B), kSpv_$($ms.Name) ($($bSpv.Length) B)")
}
# Compile both diagnostic stages together to keep their signatures in sync.
foreach ($entry in 'VS_WorldScene', 'PS_Observe') {
    $profile = if ($entry -eq 'PS_Observe') { 'ps_6_4' } else { 'vs_6_4' }
    $binary = Join-Path $genDir "Vrs_$entry.dxil"
    & $dxc -nologo -WX -O3 -T $profile -E $entry -Fo $binary (Join-Path $srcDir 'vrs_observe.hlsl')
    if ($LASTEXITCODE -ne 0) { throw "VRS diagnostic compilation failed for $entry" }
    $bytes = [IO.File]::ReadAllBytes($binary)
    Append-DxilByteArray $meshDxilHdr "kDxil_Vrs_$entry" $bytes
    [void]$embeddedManifest.AppendLine("//   $entry [vrs_observe.hlsl]: kDxil_Vrs_$entry ($($bytes.Length) B)")
}
# The three map passes are D3D12 compute shaders. They need no mesh-shader features.
foreach ($entry in 'Probe', 'Classify', 'ExpandDetail') {
    $binary = Join-Path $genDir "Vrs_$entry.dxil"
    & $dxc -nologo -WX -O3 -T cs_6_0 -E $entry -Fo $binary (Join-Path $srcDir 'vrs_map.hlsl')
    if ($LASTEXITCODE -ne 0) { throw "VRS map compilation failed for $entry" }
    $bytes = [IO.File]::ReadAllBytes($binary)
    Append-DxilByteArray $meshDxilHdr "kDxil_Vrs_$entry" $bytes
    [void]$embeddedManifest.AppendLine("//   $entry [vrs_map.hlsl]: kDxil_Vrs_$entry ($($bytes.Length) B)")
}
[void]$meshDxilHdr.AppendLine('} // namespace nagi')
[void]$meshSpvHdr.AppendLine('} // namespace nagi')

[IO.File]::WriteAllText((Join-Path $genDir 'shaders_mesh_dxil.h'), $meshDxilHdr.ToString(), [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText((Join-Path $genDir 'shaders_mesh_spv.h'),  $meshSpvHdr.ToString(),  [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText((Join-Path $OutDir 'shaders_embedded.h'),  $embeddedManifest.ToString(), [Text.UTF8Encoding]::new($false))

$spirvValTotal = $spirvVal11Pass + $spirvVal13Pass
Write-Host "Shader validation PASS: FXC=$fxcPass/$($shaders.Count), glslc=$glslcPass/$($shaders.Count), DXC-DXIL69=$dxcDxil69Pass/$($meshShaders.Count), DXC-DXIL68=$dxcDxil68Pass/$($meshShaders.Count), DXC-SPV=$dxcSpvPass/$($meshShaders.Count), spirv-val=$spirvValTotal/$($shaders.Count + $meshShaders.Count)"

if ($ShadersOnly) {
    Write-Host "[ShadersOnly] Generated headers in $OutDir and $genDir"
    Get-Item (Join-Path $OutDir 'shaders_embedded.h'), (Join-Path $genDir 'shaders_dxbc.h'), (Join-Path $genDir 'shaders_spv.h'), (Join-Path $genDir 'shaders_mesh_dxil.h'), (Join-Path $genDir 'shaders_mesh_spv.h') | Select-Object FullName, Length
    return
}

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory | Sort-Object Name | Select-Object -Last 1
$msvcInc = Join-Path $msvc.FullName 'include'
$msvcLib = Join-Path $msvc.FullName 'lib\x64'

Write-Host '[3/4] Compiling C++ with clang-cl (x86-64-v3, Agility SDK 1.621.0, /O2 /W4 /WX)...'
$srcFiles = @(
    (Join-Path $root 'src\audio_player.cpp'),
    (Join-Path $root 'src\bench_scene.cpp'),
    (Join-Path $root 'src\material_bank.cpp'),
    (Join-Path $root 'src\scene_concert.cpp'),
    (Join-Path $root 'src\scene_s1_street.cpp'),
    (Join-Path $root 'src\scene_stubs.cpp'),
    (Join-Path $root 'src\traffic_sim.cpp'),
    (Join-Path $root 'src\foliage_r2_mesh.cpp'),
    (Join-Path $root 'src\foliage_r3_mesh.cpp'),
    (Join-Path $root 'src\backend_d3d11.cpp'),
    (Join-Path $root 'src\backend_d3d12.cpp'),
    (Join-Path $root 'src\backend_vulkan.cpp'),
    (Join-Path $root 'src\api_validation.cpp'),
    (Join-Path $root 'src\gpu_passes.cpp'),
    (Join-Path $root 'src\crowd.cpp'),
    (Join-Path $root 'src\crowd_d3d11.cpp'),
    (Join-Path $root 'src\crowd_d3d12.cpp'),
    (Join-Path $root 'src\crowd_vulkan.cpp'),
    (Join-Path $root 'src\main.cpp')
)

$exePath = Join-Path $OutDir 'nagi_bench.exe'
$cflags = @(
    '/nologo', '/std:c++20', '/EHsc', '/O2', '/MT', '/W4', '/WX',
    '-march=x86-64-v3',
    '-Wno-missing-field-initializers',
    '/DUNICODE', '/D_UNICODE',
    "/I$OutDir",
    "/I$genDir",
    '/imsvc', $agilityInc,
    '/imsvc', $vkInc,
    '/imsvc', $msvcInc,
    '/imsvc', "$sdkRoot\Include\$sdkVer\ucrt",
    '/imsvc', "$sdkRoot\Include\$sdkVer\um",
    '/imsvc', "$sdkRoot\Include\$sdkVer\shared",
    "/Fo$OutDir\",
    "/Fe$exePath"
) + $srcFiles + @(
    '/link',
    "/LIBPATH:$msvcLib",
    "/LIBPATH:$sdkRoot\Lib\$sdkVer\ucrt\x64",
    "/LIBPATH:$sdkRoot\Lib\$sdkVer\um\x64",
    'user32.lib', 'gdi32.lib', 'winmm.lib', 'd3d11.lib', 'd3d12.lib', 'dxgi.lib'
)

& $clangCl @cflags
if ($LASTEXITCODE -ne 0) { throw "clang-cl build failed ($LASTEXITCODE)" }

# Copy D3D12 Agility SDK 1.621.0 runtime DLLs alongside nagi_bench.exe
$d3d12OutDir = Join-Path $OutDir 'D3D12'
New-Item -ItemType Directory -Force $d3d12OutDir | Out-Null
Copy-Item -Force (Join-Path $agilityBin 'D3D12Core.dll')      (Join-Path $d3d12OutDir 'D3D12Core.dll')
Copy-Item -Force (Join-Path $agilityBin 'd3d12SDKLayers.dll') (Join-Path $d3d12OutDir 'd3d12SDKLayers.dll')

Write-Host "[4/4] Built: $exePath (+ Agility SDK 1.621.0 in $d3d12OutDir)"
Get-Item $exePath, (Join-Path $d3d12OutDir 'D3D12Core.dll') | Select-Object FullName, Length
