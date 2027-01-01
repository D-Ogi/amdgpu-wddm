# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Builds d3d9probe.exe (the Direct3D 9 path probe) without a WDK or SDK installation: headers and import libraries come
# from the SDK NuGet packages unpacked under -Kits, the compiler from the installed Visual Studio. Same flow as
# tools\win\d3d11bench\build.ps1; the build ends with --help and a SHA-256 of the artifact, the receipt a lab runner pins
# against. -Arch x86 builds the 32-bit probe (most D3D9 games are 32-bit processes) into <Out>-x86 by default.
#
#   pwsh tools\win\d3d9probe\build.ps1 -Kits $env:BC250_ROOT\toolchain\nuget [-Arch x86]
#   d3d9probe.exe --mode on12 --va    # x86 on a target with the driver installed

param(
    [Parameter(Mandatory)][string]$Kits,
    # x86: a 32-bit build, the D3D9 path of a WoW64 process (D3D9On12 on the UserModeDriverNameWow D3D12 entry),
    # into <Out>-x86 by default.
    [ValidateSet('x64', 'x86')][string]$Arch = 'x64',
    [string]$Out = '',
    [string]$KitVersion = '10.0.26100.0'
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $here '..\..\..\..')).Path
if (-not $Out) {
    $base = if ($env:BC250_ROOT) { $env:BC250_ROOT } else { $root }
    $Out = Join-Path $base $(if ($Arch -eq 'x64') { 'scratch\build\d3d9probe' } else { 'scratch\build\d3d9probe-x86' })
}
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$sdkLib = Join-Path $Kits "microsoft.windows.sdk.cpp.$Arch\c"

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory | Sort-Object Name | Select-Object -Last 1
$cl = Join-Path $msvc.FullName "bin\Hostx64\$Arch\cl.exe"
New-Item -ItemType Directory -Force $Out | Out-Null
$env:TEMP = Join-Path $root 'scratch\tmp'; $env:TMP = $env:TEMP
New-Item -ItemType Directory -Force $env:TEMP | Out-Null

# A reviewed artifact is never lost to a rebuild: the existing binary is kept under retained\ by its full hash.
$previous = Join-Path $Out 'd3d9probe.exe'
if (Test-Path -LiteralPath $previous) {
    $hash = (Get-FileHash -LiteralPath $previous).Hash
    $keep = Join-Path $Out "retained\d3d9probe-$hash.exe"
    if (-not (Test-Path -LiteralPath $keep)) {
        New-Item -ItemType Directory -Force (Split-Path -Parent $keep) | Out-Null
        Copy-Item -LiteralPath $previous -Destination $keep
    }
    Write-Host "  previous artifact retained as retained\d3d9probe-$hash.exe"
}

$env:INCLUDE = ''; $env:LIB = ''
& $cl @('/nologo', '/W4', '/we4229', '/we4440', '/WX', '/O2', '/MT', '/EHsc', '/std:c++17', '/DUNICODE', '/D_UNICODE',
    "/I$(Join-Path $msvc.FullName 'include')", "/I$sdk\Include\$KitVersion\ucrt", "/I$sdk\Include\$KitVersion\um",
    "/I$sdk\Include\$KitVersion\shared", "/I$sdk\Include\$KitVersion\winrt", "/Fo$Out\d3d9probe.obj",
    "/Fe$Out\d3d9probe.exe", (Join-Path $here 'd3d9probe.cpp'), '/link',
    "/LIBPATH:$(Join-Path $msvc.FullName "lib\$Arch")", "/LIBPATH:$sdkLib\ucrt\$Arch", "/LIBPATH:$sdkLib\um\$Arch",
    'psapi.lib', 'user32.lib', 'kernel32.lib') |
    ForEach-Object { if ($_ -notmatch '^\s*$|^Microsoft|^Copyright|^\S+\.cpp$') { Write-Host "  $_" } }
if ($LASTEXITCODE -ne 0) { throw "cl failed ($LASTEXITCODE)" }

$usage = & "$Out\d3d9probe.exe" --help
if ($LASTEXITCODE -ne 0 -or !($usage -match '--va')) { throw 'help check failed' }
Get-Item "$Out\d3d9probe.exe" | ForEach-Object { '{0,9}  {1} ({2})  sha256 {3}' -f $_.Length, $_.Name, $Arch, (Get-FileHash -LiteralPath $_.FullName).Hash }
