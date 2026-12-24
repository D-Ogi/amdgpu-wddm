# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param([string]$OutputDir, [string]$VsInstall, [ValidateSet('x64', 'x86')][string]$Arch = 'x64',
      [ValidateSet('clang-cl', 'msvc')][string]$Compiler = 'clang-cl', [string]$MsvcReason = '')
# Host gate of the recent-launch record (driver/umd/recent-launch, gate G-RG of the GUI plan). Both shell builds
# run it before they produce a DLL. Everything the test writes stays below -OutputDir and under one test key in
# HKCU that the test removes; the user's own switch is only read.
# -Compiler clang-cl (the default) builds with clang-cl of LLVM 23.1.4 (umd-compiler.ps1), with the flags of the
# shells. -Compiler msvc builds with cl.exe and needs a concrete -MsvcReason (compiler policy). The script writes
# compiler.json into -OutputDir and prints the compiler path and version.
$ErrorActionPreference='Stop'
. "$PSScriptRoot\common.ps1"
. "$PSScriptRoot\umd-compiler.ps1"
$repo=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$root=Get-Bc250Root $repo
if (-not $OutputDir) { $OutputDir=Join-Path $root 'scratch\build\umd-recent-launch' }
$OutputDir=[IO.Path]::GetFullPath($OutputDir)
New-Item -ItemType Directory -Force $OutputDir | Out-Null
$saved=Save-ProcessEnvironment
try {
    $env:TEMP=$OutputDir; $env:TMP=$OutputDir
    $null=Import-VsDevEnvironment -VsInstall $VsInstall -TempDir $OutputDir -Arch $Arch
    $cc=Resolve-Bc250UmdCompiler $root $Compiler $MsvcReason $OutputDir $Arch
    $flags=Get-Bc250HostTestFlags $Compiler @('/nologo', '/std:c++20', '/EHsc', '/W4', '/WX', '/O2', '/MT', '/DNOMINMAX') @() $Arch @($repo)
    Push-Location $OutputDir
    try {
        # Avoid "launch" in the 32-bit test image name: Windows sysmain.sdb injects AcLayers.DLL
        # (ElevateCreateProcess) into unelevated x86 executables matching that substring, which fails
        # DllMain (0xC0000142) inside the AppContainer child test.
        Invoke-Bc250UmdCompiler $cc @flags /Fe:recent-record-test.exe "$repo\driver\umd\recent-launch\recent-launch-test.cpp"
        if ($LASTEXITCODE -ne 0) { throw 'Recent-launch test build failed' }
        # The fixture DLL compiles the helper in, as each shell does; the test unloads it and checks its launch mark.
        Invoke-Bc250UmdCompiler $cc @flags /LD /Fe:recent-launch-fixture.dll "$repo\driver\umd\recent-launch\recent-launch-fixture.cpp"
        if ($LASTEXITCODE -ne 0) { throw 'Recent-launch fixture build failed' }
        & .\recent-record-test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Recent-launch tests failed' }
    } finally { Pop-Location }
} finally { Restore-ProcessEnvironment $saved }
