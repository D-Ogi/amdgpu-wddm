# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host test of WddmBuildGpuPresent (driver\kmd\wddm.c) with the real allocation snapshot,
# blit planner and GFX copy emitter.
#
#   pwsh -NoProfile -File driver\kmd\test\run_gpu_present.ps1 -Root P:\BC-250 [-Out <dir>]
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\gpu-present",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0'
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$kmd = Join-Path $repo 'driver\kmd'
$env:TEMP = Join-Path $Root 'scratch\tmp'; $env:TMP = $env:TEMP
New-Item -ItemType Directory -Force $Out, $env:TEMP | Out-Null
Remove-Item (Join-Path $Out '*.obj'), (Join-Path $Out '*.exe') -Force -ErrorAction SilentlyContinue

$source = Get-Content (Join-Path $kmd 'wddm.c') -Raw
function Get-Definition([string]$Pattern, [string]$What) {
    $m = [regex]::Match($script:source, $Pattern, 'Multiline')
    if (!$m.Success) { throw "wddm.c has no $What" }
    $open = $script:source.IndexOf('{', $m.Index); $level = 1; $end = $open + 1
    while ($level -gt 0 -and $end -lt $script:source.Length) {
        if ($script:source[$end] -eq '{') { $level++ } elseif ($script:source[$end] -eq '}') { $level-- }
        $end++
    }
    if ($level) { throw "unbalanced braces in $What" }
    $script:source.Substring($m.Index, $end - $m.Index)
}

$parts = @()
if ($source -match 'WddmLinearColorFormat') {
    throw 'wddm.c still references WddmLinearColorFormat'
}
$parts += (Get-Definition '^static NTSTATUS WddmGpuPresentRefuse\(' 'WddmGpuPresentRefuse')
$parts += (Get-Definition '^static int WddmGpuPresentRectInside\(' 'WddmGpuPresentRectInside')
$parts += (Get-Definition '^static UINT WddmGpuPresentEmitterRule\(' 'WddmGpuPresentEmitterRule')
$parts += (Get-Definition '^static NTSTATUS WddmBuildGpuPresent\(' 'WddmBuildGpuPresent')
$actual = $parts -join "`n`n"

$template = Get-Content (Join-Path $PSScriptRoot 'gpu_present_test.c') -Raw
if (!$template.Contains('/* ACTUAL_GPU_PRESENT */')) { throw 'gpu_present_test.c has no ACTUAL_GPU_PRESENT mark' }
[IO.File]::WriteAllText((Join-Path $Out 'gpu_present_test.c'), $template.Replace('/* ACTUAL_GPU_PRESENT */', $actual))

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$cl = Join-Path $msvc.FullName 'bin\Hostx64\x64\cl.exe'
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'; $libs = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'
$env:INCLUDE = ''; $env:LIB = ''
& $cl /nologo /TC /W4 /WX /wd4127 /Od /MT "/I$kmd" "/I$($msvc.FullName)\include" "/I$sdk\Include\$KitVersion\ucrt" `
    "/Fo$Out\" "/Fe$Out\gpu_present_test.exe" (Join-Path $Out 'gpu_present_test.c') `
    (Join-Path $kmd 'gfx_blt.c') (Join-Path $kmd 'gfx_copy.c') (Join-Path $kmd 'blit_plan.c') (Join-Path $kmd 'dcn_translate.c') `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'gpu present host build failed' }
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\gpu_present_test.exe"
