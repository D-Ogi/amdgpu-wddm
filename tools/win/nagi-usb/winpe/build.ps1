# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Builds standalone x64 nagi-winpe.exe and nagi-winpe-test.exe using clang-cl (LLVM 23.1.4) and runs all C unit tests.
#
#   pwsh tools\win\nagi-usb\winpe\build.ps1 -Kits P:\BC-250\toolchain\nuget -Out P:\BC-250\scratch\t39\nagi-usb-installer\winpe-out
param(
    [Parameter(Mandatory)][string]$Kits,
    [Parameter(Mandatory)][string]$Out,
    [string]$KitVersion = '10.0.26100.0',
    [ValidateSet('clang-cl', 'msvc')][string]$Compiler = 'clang-cl',
    [string]$MsvcReason = '',
    [string]$VsInstall = ''
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$Kits = [IO.Path]::GetFullPath($Kits)
$workspace = Split-Path (Split-Path $Kits -Parent) -Parent
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$repo = (Resolve-Path (Join-Path $here '..\..\..\..')).Path
. (Join-Path $repo 'tools\build\umd-compiler.ps1')

$tool = Set-Bc250ToolEnvironment $Kits 'x64' $KitVersion $VsInstall
$cc = Resolve-Bc250UmdCompiler $workspace $Compiler $MsvcReason $Out 'x64' $tool.Cl
if ($Compiler -eq 'clang-cl') { $env:CL = $null; $env:_CL_ = $null }

$repro = @('/Brepro', '/FC', "/d1trimfile:$repo")
$link = @('/Brepro') + @((Get-Bc250ReproducibleFlags $Compiler).Link)
function Get-Flags([string[]]$Own) { return @(Get-Bc250ToolFlags $Compiler ($repro + $Own) 'x64' @($repo)) }

$testDir = Join-Path $Out 'test'
$testTmp = Join-Path $testDir 'tmp'
New-Item -ItemType Directory -Force $testDir, $testTmp | Out-Null

# 1. Build and run nagi-winpe-test.exe first; refuse to build nagi-winpe.exe past a failing test.
$testFlags = Get-Flags @('/nologo', '/W4', '/WX', '/Od', '/MT', '/D_CRT_SECURE_NO_WARNINGS', "/I$here")
Invoke-Bc250UmdCompiler $cc @testFlags "/Fo$testDir\" "/Fe$testDir\nagi-winpe-test.exe" `
    (Join-Path $here 'nagi-winpe-core.c') (Join-Path $here 'nagi-winpe-test.c') `
    @('/link') @link | ForEach-Object { if ($_ -notmatch '^\s*$|^Microsoft|^Copyright') { Write-Host "  $_" } }
if ($LASTEXITCODE -ne 0) { throw "nagi-winpe-test.exe compile failed ($LASTEXITCODE)" }

& "$testDir\nagi-winpe-test.exe" $testTmp 2>&1 | ForEach-Object { Write-Host "  $_" }
if ($LASTEXITCODE -ne 0) { throw "nagi-winpe-test.exe failed ($LASTEXITCODE)" }

# 2. Build standalone x64 nagi-winpe.exe (static CRT /MT, zero .NET/PowerShell dependency).
$objDir = Join-Path $Out 'obj'
New-Item -ItemType Directory -Force $objDir | Out-Null
$exeFlags = Get-Flags @('/nologo', '/W4', '/WX', '/O2', '/MT', '/Z7', '/D_CRT_SECURE_NO_WARNINGS', "/I$here")
Push-Location -LiteralPath $Out
try {
    Invoke-Bc250UmdCompiler $cc @exeFlags '/Foobj\' '/Fenagi-winpe.exe' `
        (Join-Path $here 'nagi-winpe-core.c') (Join-Path $here 'nagi-winpe.c') `
        @('/link') @link @('/DEBUG', '/OPT:REF', '/OPT:ICF', '/PDBALTPATH:%_PDB%', 'advapi32.lib') |
        ForEach-Object { if ($_ -notmatch '^\s*$|^Microsoft|^Copyright') { Write-Host "  $_" } }
    if ($LASTEXITCODE -ne 0) { throw "nagi-winpe.exe build failed ($LASTEXITCODE)" }
} finally { Pop-Location }

$usage = & "$Out\nagi-winpe.exe" --help 2>&1 | ForEach-Object { [string]$_ }
if ($LASTEXITCODE -ne 0 -or -not ($usage -match 'nagi-winpe\.exe')) {
    throw "nagi-winpe.exe --help check failed (exit $LASTEXITCODE)"
}
Write-Host "  built: $Out\nagi-winpe.exe ($((Get-Item "$Out\nagi-winpe.exe").Length) bytes)"
