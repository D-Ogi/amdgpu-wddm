# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host test for the kernel GDI hardware acceleration contract layer (HLK gap G1): driver\kmd\gdi_pixel.h,
# gdi_render.c and gdi_emit.c. It compares the per-pixel arithmetic of all six DXGK_RENDERKM operations with a
# double-precision oracle of the DDI pages' own expressions, provokes every admission refusal, checks the
# destination-to-source transform against its defining inequality in 64-bit integers, and decodes the emitted
# DMA_DATA packets back onto a software framebuffer to compare them byte for byte with the reference model.
# Built and run with no WDK header, then compiled again with the kernel flags the driver itself uses.
#
#   pwsh driver\kmd\test\run_gdi_render.ps1 -Out P:\BC-250\scratch\gdi-hw\out
#
# Negative controls of the same-surface order (BD-306, tools\quality\quick.ps1). Each builds the test against
# a COPY of gdi_render.c under -Out with one rule changed, and the test must then fail in the named cases:
#   -Mutation order-limit-32  the order gives up above 32 sub-rectangles (the limit of the first version);
#                             the 40-strip scrolls down and up must fail.
#   -Mutation order-window    the sorted window forgets the longest block, so it misses blocks that start
#                             before the query; the random comparison with the definition must fail.
#
# Everything is written under -Out, never into the repository and never onto drive C:.

param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\gdi-render",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [ValidateSet('none', 'order-limit-32', 'order-window')][string]$Mutation = 'none'
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$kmd = Split-Path -Parent $here
$wdk = Join-Path $Kits 'microsoft.windows.wdk.x64\c'
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$sdklib = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory | Sort-Object Name | Select-Object -Last 1
$bin = Join-Path $msvc.FullName 'bin\Hostx64\x64'

$obj = Join-Path $Out 'obj'
New-Item -ItemType Directory -Force $Out, $obj | Out-Null
Remove-Item "$obj\*.obj" -Force -ErrorAction SilentlyContinue

function Invoke-Tool([string]$exe, [string[]]$argv) {
    & $exe @argv | ForEach-Object { if ($_ -notmatch '^\s*$|^Microsoft|^Copyright|^\S+\.c$') { Write-Host "  $_" } }
    if ($LASTEXITCODE -ne 0) { throw "$(Split-Path -Leaf $exe) failed ($LASTEXITCODE)" }
}

$env:TEMP = Join-Path $Root 'scratch\tmp'; $env:TMP = $env:TEMP
$env:INCLUDE = ''
$env:LIB = ''

$incUser = @("/I$kmd", "/I$sdk\Include\$KitVersion\ucrt", "/I$sdk\Include\$KitVersion\um",
    "/I$sdk\Include\$KitVersion\shared", "/I$($msvc.FullName)\include")

$render = Join-Path $kmd 'gdi_render.c'
if ($Mutation -ne 'none') {
    # The copy finds gdi_render.h and the other headers through /I$kmd; the tree stays unchanged.
    $source = [IO.File]::ReadAllText($render)
    $nl = if ($source.Contains("`r`n")) { "`r`n" } else { "`n" }
    if ($Mutation -eq 'order-limit-32') {
        $anchor = '    if (!Op || !Subs || !Order || Count > BC250_GDI_ORDER_LIMIT) return 0;'
        $replacement = '    if (!Op || !Subs || !Order || Count > 32u) return 0;'
    } else {
        $anchor = "    int below = Lo - W->Longest;$nl"
        $replacement = "    int below = Lo;$nl"
    }
    $hits = $source.Split(@($anchor), [StringSplitOptions]::None).Count - 1
    if ($hits -ne 1) { throw "negative control $Mutation : its line matched $hits times, once expected" }
    $render = Join-Path $Out 'gdi_render_mutant.c'
    [IO.File]::WriteAllText($render, $source.Replace($anchor, $replacement))
    Write-Host "mutation $Mutation : $($replacement.Trim())"
}

Write-Host 'compile and link (host, no WDK header)'
Invoke-Tool (Join-Path $bin 'cl.exe') (@('/nologo', '/TC', '/W4', '/WX', '/Od', '/Zi') + $incUser +
    @("/Fo$obj\", "/Fd$obj\cl.pdb", "/Fe$Out\gdi_render_test.exe") +
    @($render, (Join-Path $kmd 'gdi_emit.c'), (Join-Path $kmd 'gfx_copy.c'),
      (Join-Path $here 'gdi_render_test.c')) +
    @("/link", "/LIBPATH:$sdklib\ucrt\x64", "/LIBPATH:$sdklib\um\x64", "/LIBPATH:$($msvc.FullName)\lib\x64"))

Write-Host 'run'
$log = @(& "$Out\gdi_render_test.exe" 2>&1 | ForEach-Object { "$_" })
$code = $LASTEXITCODE
$log | ForEach-Object { Write-Host $_ }

if ($Mutation -ne 'none') {
    # A control passes only when the test exits 1 (a crash or another code is not a detection) and the
    # cases named for it fail.
    $named = @{
        'order-limit-32' = @('same-surface order 40 strips down:', 'same-surface order 40 strips up:')
        'order-window'   = @('same-surface order random trial')
    }[$Mutation]
    $missing = @($named | Where-Object { $n = $_; -not ($log | Where-Object { $_.Contains($n) }) })
    if ($code -ne 1 -or $missing.Count -ne 0) {
        throw "negative control $Mutation : exit $code, cases not failed: $($missing -join '; ')"
    }
    Write-Host "negative control $Mutation : the test failed as required ($($named -join ', '))"
    exit 0
}

Write-Host 'compile-check (kernel flags, same source, no link)'
$kernFlags = @('/nologo', '/c', '/TC', '/kernel', '/GS-', '/W4', '/WX', '/O2', '/Zi', '/Zp8', '/GF', '/Gy',
    '/D_AMD64_', '/DAMD64', '/D_WIN64', '/DWINNT=1', '/DNTDDI_VERSION=0x0A00000C', '/D_WIN32_WINNT=0x0A00', '/DNDEBUG',
    "/I$wdk\Include\$KitVersion\km", "/I$wdk\Include\$KitVersion\km\crt", "/I$kmd", "/Fo$obj\kernel-", "/Fd$obj\clkernel.pdb")
foreach ($unit in @('gdi_render.c', 'gdi_emit.c')) {
    Invoke-Tool (Join-Path $bin 'cl.exe') ($kernFlags + @((Join-Path $kmd $unit)))
}

Write-Host ''
Write-Host "gdi_render_test.exe exit code $code"
exit $code
