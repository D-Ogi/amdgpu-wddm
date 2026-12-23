# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Builds d3d11bench.exe without a WDK or SDK installation: headers and import libraries come from the SDK NuGet
# packages unpacked under -Kits, with an explicit compiler (clang-cl by default). Same flow as
# tools\win\redirblt-probe\build.ps1. The tests of the Python tools run first; the build ends with --help and a SHA-256 of
# the artifact, the receipt a lab runner pins against.
#
#   pwsh tools\win\d3d11bench\build.ps1 -Kits $env:BC250_ROOT\toolchain\nuget -Out $env:BC250_ROOT\scratch\build\d3d11bench
#
# -Arch x86 builds the 32-bit client from the same source, into an x86\ directory beside the x64 one. The lab needs
# it because the D3D11 shell has two architectures, and both clients must come from this one source (BD-099).

param(
    [ValidateSet('clang-cl', 'msvc')][string]$Compiler = 'clang-cl',
    [string]$MsvcReason = '',
    [Parameter(Mandatory)][string]$Kits,
    [ValidateSet('x64', 'x86')][string]$Arch = 'x64',
    [string]$Out,
    [string]$KitVersion = '10.0.26100.0',
    # BD-166: the version resource this build writes into the file it ships, as its last step. -Version is the
    # package version, which the release passes to every component build it runs; -Flavour is that release's
    # flavour. Without -Version nothing is stamped and the build says so: a host build and a quality
    # gate are not a release, and the release reads every resource back before it ships.
    [string]$Version = '',
    [ValidateSet('release', 'lab')][string]$Flavour = 'release'
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $Out) {
    $base = "$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path })\scratch\build\d3d11bench"
    $Out = if ($Arch -eq 'x64') { $base } else { "$base\$Arch" }
}
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$sdkLib = Join-Path $Kits "microsoft.windows.sdk.cpp.$Arch\c"

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory | Sort-Object Name | Select-Object -Last 1
$cl = Join-Path $msvc.FullName "bin\Hostx64\$Arch\cl.exe"
New-Item -ItemType Directory -Force $Out | Out-Null
$compilerRoot = if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $Kits '..\..')).Path }
$compilerRepo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
. (Join-Path $compilerRepo 'tools\build\umd-compiler.ps1')
$cl = Resolve-Bc250UmdCompiler -Root $compilerRoot -Compiler $Compiler -MsvcReason $MsvcReason -Out $Out -Arch $Arch -MsvcPath $cl

$root = $compilerRoot
$env:TEMP = Join-Path $root 'scratch\tmp'; $env:TMP = $env:TEMP
New-Item -ItemType Directory -Force $env:TEMP | Out-Null

# The comparison rules first: a failing case fails the build.
$env:PYTHONDONTWRITEBYTECODE = '1'
& python -m unittest discover -s $here -p 'test_*.py' 2>&1 | ForEach-Object { "$_" } |
    Where-Object { $_ -and $_ -ne 'System.Management.Automation.RemoteException' } | ForEach-Object { Write-Host "  $_" }
if ($LASTEXITCODE -ne 0) { throw 'tool tests (compare.py, imgdiff.py, draws_model.py) failed' }

# A reviewed artifact is never lost to a rebuild: the existing binary is kept under retained\ by its full hash.
$previous = Join-Path $Out 'd3d11bench.exe'
if (Test-Path -LiteralPath $previous) {
    $hash = (Get-FileHash -LiteralPath $previous).Hash
    $keep = Join-Path $Out "retained\d3d11bench-$hash.exe"
    if (-not (Test-Path -LiteralPath $keep)) {
        New-Item -ItemType Directory -Force (Split-Path -Parent $keep) | Out-Null
        Copy-Item -LiteralPath $previous -Destination $keep
    }
    Write-Host "  previous artifact retained as retained\d3d11bench-$hash.exe"
}

$env:INCLUDE = ''; $env:LIB = ''
# /Brepro on cl and link: a content hash where they write a time. /FC with /d1trimfile: __FILE__ and the name that
# MSVC gives an anonymous namespace (a hash of the source path) see only the path below the repository. Two builds
# of one commit in two directories give the same bytes (docs/archive/design/reproducible-builds.md).
$repro = @('/Brepro', '/FC', "/d1trimfile:$((Resolve-Path (Join-Path $here '..\..\..')).Path)")
# BD-167: the release flavour compiles with NDEBUG, so an assert() added later is gone from the release and live in
# the lab build.
$releaseDefine = @(if ($Flavour -ne 'lab') { '/DNDEBUG' })
$compileArgs = $repro + $releaseDefine + @('/DNOMINMAX=', '/nologo', '/W4', '/we4229', '/we4440', '/WX', '/O2', '/MT', '/EHsc', '/std:c++17', '/Z7', '/DUNICODE', '/D_UNICODE',
    "/I$(Join-Path $msvc.FullName 'include')", "/I$sdk\Include\$KitVersion\ucrt", "/I$sdk\Include\$KitVersion\um",
    "/I$sdk\Include\$KitVersion\shared", "/I$sdk\Include\$KitVersion\winrt", "/Fo$Out\d3d11bench.obj",
    "/Fe$Out\d3d11bench.exe", (Join-Path $here 'd3d11bench.cpp'), '/link', '/Brepro',
    # The shipped tool gets a PDB (archived beside the candidate, named in the manifest by GUID and age).
    '/DEBUG', '/OPT:REF', '/OPT:ICF', '/PDBALTPATH:%_PDB%',
    "/LIBPATH:$(Join-Path $msvc.FullName "lib\$Arch")", "/LIBPATH:$sdkLib\ucrt\$Arch", "/LIBPATH:$sdkLib\um\$Arch",
    'd3d11.lib', 'dxgi.lib', 'd3dcompiler.lib', 'user32.lib', 'psapi.lib', 'bcrypt.lib', 'kernel32.lib')
Invoke-Bc250SdkCompiler -Exe $cl -Arguments $compileArgs -Arch $Arch -Roots @($compilerRepo) |
    ForEach-Object { if ($_ -notmatch '^\s*$|^Microsoft|^Copyright|^\S+\.cpp$') { Write-Host "  $_" } }
if ($LASTEXITCODE -ne 0) { throw "cl failed ($LASTEXITCODE)" }

& "$Out\d3d11bench.exe" --help | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'help check failed' }
# The image really is of the asked architecture: a wrong library path otherwise shows only on the lab.
$dumpbin = Get-ChildItem (Join-Path $msvc.FullName 'bin\Hostx64\x64\dumpbin.exe')
$expected = if ($Arch -eq 'x64') { '8664 machine (x64)' } else { '14C machine (x86)' }
$machine = (& $dumpbin.FullName /nologo /headers "$Out\d3d11bench.exe" | Select-String 'machine \(') -join ' '
if (-not $machine.Contains($expected)) { throw "image is not $Arch ($machine)" }
Write-Host "  header: $($machine.Trim())"
# BD-166: the shipped executable carries its version resource from this build.
& pwsh -NoProfile -File (Join-Path (Resolve-Path (Join-Path $here '..\..\..')).Path 'tools\build\version-stamp.ps1') `
    -Version $Version -Flavour $Flavour "$Out\d3d11bench.exe"
if ($LASTEXITCODE -ne 0) { throw 'the version stamp of d3d11bench.exe failed' }
Get-Item "$Out\d3d11bench.exe" | ForEach-Object { '{0,9}  {1}  sha256 {2}' -f $_.Length, $_.Name, (Get-FileHash -LiteralPath $_.FullName).Hash }
