# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Build and run the UMD runtime-domain unit control; no lab access.
# -Arch x86 builds and runs it as a 32-bit program (BD-592: the MXCSR guard of RuntimeDomain::Scope
# protects the WoW64 shell, where a 32-bit caller may unmask the SSE exceptions; the x87 half of the
# guard, and the checks of it, are built for x86 only).
# -Compiler clang-cl (the default) builds with clang-cl of LLVM 23.1.4 (umd-compiler.ps1), with the flags of the
# shells. -Compiler msvc builds with cl.exe and needs a concrete -MsvcReason (compiler policy). The script writes
# compiler.json into -OutputDir and prints the compiler path and version.
param([string]$OutputDir, [string]$VsInstall, [ValidateSet('x64', 'x86')][string]$Arch = 'x64',
      [ValidateSet('clang-cl', 'msvc')][string]$Compiler = 'clang-cl', [string]$MsvcReason = '')
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\common.ps1"
. "$PSScriptRoot\umd-compiler.ps1"
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$root = Get-Bc250Root $repo
if (-not $OutputDir) { $OutputDir = Join-Path $root 'scratch\build\umd-runtime-domain' }
$OutputDir = [IO.Path]::GetFullPath($OutputDir)
New-Item -ItemType Directory -Force $OutputDir | Out-Null
$saved = Save-ProcessEnvironment
try {
    $env:TEMP = $OutputDir
    $env:TMP = $OutputDir
    $null = Import-VsDevEnvironment -VsInstall $VsInstall -TempDir $OutputDir -Arch $Arch
    $cc = Resolve-Bc250UmdCompiler $root $Compiler $MsvcReason $OutputDir $Arch
    $flags = Get-Bc250HostTestFlags $Compiler @('/nologo', '/std:c++17', '/EHsc', '/W4', '/WX', '/MD') @() $Arch @($repo)
    Push-Location $OutputDir
    try {
        $source = Join-Path $repo 'driver\umd\dxvk\runtime-domain-test.cpp'
        Invoke-Bc250UmdCompiler $cc @flags /Fe:runtime-domain-test.exe /Fo:runtime-domain-test.obj $source
        if ($LASTEXITCODE -ne 0) { throw 'Runtime-domain compilation failed' }
        & .\runtime-domain-test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Runtime-domain control failed' }
    } finally { Pop-Location }
} finally { Restore-ProcessEnvironment $saved }
