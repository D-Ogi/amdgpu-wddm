# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#Requires -Version 7.0
# The selected RADV meson host tests of a configured Mesa build directory (BD-567): radv_meson_tests.py in the Visual
# Studio environment of the build's architecture, with ninja, glslangValidator, win_flex and win_bison on PATH and
# meson from PYTHONPATH, as build-mesa.ps1 has them. A selected test that does not build, or does not run and pass,
# fails the run (exit 1); radv_meson_tests.py has the rule. Configure the directory with tests on first:
#   build-mesa.ps1 -Config radv-system -Compiler clang-cl -Source <mesa> -Build <dir> -ConfigureOnly -BuildTests <suite>
# -Tests is one comma-separated string of test names (default: every test whose name starts with radv_ or ac_, and
# every test of the suite 'amd').
param(
    [Parameter(Mandatory)][string]$Build,
    [Parameter(Mandatory)][string]$OutputDir,
    [string]$Tests = '',
    [ValidateSet('x64', 'x86')][string]$Arch = 'x64',
    # ninja.exe. Default: whatever PATH gives.
    [string]$Ninja,
    # Directory of glslangValidator.exe (default <BC250_ROOT>\toolchain\glslang\bin).
    [string]$Glslang,
    # Directory of win_flex and win_bison (default <BC250_ROOT>\toolchain\winflexbison-2.5.25).
    [string]$FlexBison,
    # PYTHONPATH with meson and mako (default <BC250_ROOT>\toolchain\build-py).
    [string]$PythonPath,
    [string]$VsInstall
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$root = Get-Bc250Root $repo
if (-not $Glslang) { $Glslang = Join-Path $root 'toolchain\glslang\bin' }
if (-not $FlexBison) { $FlexBison = Join-Path $root 'toolchain\winflexbison-2.5.25' }
if (-not $PythonPath) { $PythonPath = Join-Path $root 'toolchain\build-py' }
$Build = [IO.Path]::GetFullPath($Build).TrimEnd('\', '/')
$OutputDir = [IO.Path]::GetFullPath($OutputDir).TrimEnd('\', '/')
if (Test-Path -LiteralPath $OutputDir) { throw 'Use a new output directory; previous results are immutable.' }
$saved = Save-ProcessEnvironment
try {
    # Keep compiler scratch separate from the new result directory.
    $tmp = "$OutputDir-tmp"
    New-Item -ItemType Directory -Force -Path $tmp | Out-Null
    $env:TEMP = $tmp
    $env:TMP = $tmp
    $null = Import-VsDevEnvironment $VsInstall $tmp $Arch
    $usesClangCl = $false
    $recipePath = Join-Path $Build 'recipe.json'
    if (Test-Path -LiteralPath $recipePath -PathType Leaf) {
        try {
            $recipe = Get-Content -LiteralPath $recipePath -Raw | ConvertFrom-Json
            if ($recipe.compiler -eq 'clang-cl') { $usesClangCl = $true }
        } catch {}
    }
    if (-not $usesClangCl) {
        $compilersPath = Join-Path $Build 'meson-info\intro-compilers.json'
        if (Test-Path -LiteralPath $compilersPath -PathType Leaf) {
            if ((Get-Content -LiteralPath $compilersPath -Raw) -match 'clang-cl') { $usesClangCl = $true }
        }
    }
    if ($usesClangCl) {
        Remove-Item Env:CL, Env:_CL_ -ErrorAction SilentlyContinue
    }
    Add-PathFront @(@($Glslang, $FlexBison) | Where-Object { Test-Path -LiteralPath $_ })
    $ninjaExe = Resolve-Tool $Ninja 'ninja'
    if (-not $ninjaExe) { throw 'ninja not found: put it on PATH or pass -Ninja' }
    $env:PYTHONPATH = $PythonPath
    $pyArgs = @("$PSScriptRoot\radv_meson_tests.py", '--build', $Build, '--out', $OutputDir, '--ninja', $ninjaExe)
    if ($Tests) { $pyArgs += @('--tests', $Tests) }
    python -B @pyArgs
    $code = $LASTEXITCODE
} finally {
    Restore-ProcessEnvironment $saved
}
exit $code
