# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\ps5-platform",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0'
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$kmd = Split-Path -Parent $here
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$sdklib = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'

# Static hygiene gate (Spec 8.2 #4): zero ZwOpenKey, NonPagedPool, or #ifdef.*PS5
foreach ($file in @('ps5_platform.c', 'ps5_bridge.c')) {
    $path = Join-Path $kmd $file
    $text = Get-Content -LiteralPath $path -Raw
    foreach ($pat in @('\bZwOpenKey\b', '\bNonPagedPool\b', '#\s*if(n?def)?\b.*PS5')) {
        if ($text -match $pat) {
            throw "Static hygiene gate failed: $file matched forbidden pattern $pat"
        }
    }
}

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory | Sort-Object Name | Select-Object -Last 1
$cl = Join-Path $msvc.FullName 'bin\Hostx64\x64\cl.exe'

$obj = Join-Path $Out 'obj'
New-Item -ItemType Directory -Force $Out, $obj | Out-Null
Remove-Item "$obj\*.obj" -Force -ErrorAction SilentlyContinue
$env:TEMP = Join-Path $Root 'scratch\tmp'; $env:TMP = $env:TEMP
New-Item -ItemType Directory -Force $env:TEMP | Out-Null
$env:INCLUDE = ''; $env:LIB = ''

& $cl @('/nologo', '/TC', '/W4', '/WX', '/O2', '/MT',
    "/I$kmd", "/I$($msvc.FullName)\include", "/I$sdk\Include\$KitVersion\ucrt",
    "/Fo$obj\", "/Fe$Out\ps5_platform_test.exe",
    (Join-Path $here 'ps5_platform_test.c'),
    (Join-Path $kmd 'ps5_bridge.c'),
    (Join-Path $kmd 'display_io.c'),
    (Join-Path $kmd 'edid.c'),
    '/link', "/LIBPATH:$($msvc.FullName)\lib\x64", "/LIBPATH:$sdklib\ucrt\x64", "/LIBPATH:$sdklib\um\x64")
if ($LASTEXITCODE -ne 0) { throw 'ps5_platform_test host build failed' }

. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\ps5_platform_test.exe"
