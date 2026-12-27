# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Builds and runs the coupled Q10 state-space DPM/CPU governor host test (dpm_ss_test.c) and proves zero
# floating-point code generation by compiling bc250_dpm_ss.c under BOTH WDK MSVC /kernel AND clang-cl
# -mgeneral-regs-only. Host-side only: writes exclusively under -Out.
param(
    [string]$Out = 'P:\BC-250\scratch\build\dpm-ss',
    [string]$Kits = 'P:\BC-250\toolchain\nuget',
    [string]$KitVersion = '10.0.26100.0',
    [string]$ClangToolchain = '',
    [int]$TimeoutSeconds = 300
)

$ErrorActionPreference = 'Stop'
if (-not $ClangToolchain) {
    $tcRoot = if ($env:BC250_ROOT) { Join-Path $env:BC250_ROOT 'toolchain' } else { Split-Path -Parent $Kits }
    $ClangToolchain = Join-Path $tcRoot 'llvm-23.1.4-win64'
}
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Resolve-Path (Join-Path $here '..\..\..')
$shim = Join-Path $repo 'driver\shim'
$imports = Join-Path $repo 'driver\amdgpu-import'

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory | Sort-Object Name | Select-Object -Last 1
$bin = Join-Path $msvc.FullName 'bin\Hostx64\x64'
$wdk = Join-Path $Kits 'microsoft.windows.wdk.x64\c'
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$sdklib = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'
$clangCl = Join-Path $ClangToolchain 'bin\clang-cl.exe'
if (-not (Test-Path $clangCl)) { throw "clang-cl not found at $clangCl" }

$objUser = Join-Path $Out 'obj-user'
$objKern = Join-Path $Out 'obj-kernel'
$objNoFp = Join-Path $Out 'obj-nofp'
New-Item -ItemType Directory -Force $Out, $objUser, $objKern, $objNoFp | Out-Null
Remove-Item "$objUser\*.obj", "$objKern\*.obj", "$objNoFp\*.obj" -Force -ErrorAction SilentlyContinue

function Invoke-Tool([string]$exe, [string[]]$argv) {
    & $exe @argv | ForEach-Object { if ($_ -notmatch '^\s*$|^Microsoft|^Copyright|^\S+\.c$|^Generating Code|^Generowanie') { Write-Host "  $_" } }
    if ($LASTEXITCODE -ne 0) { throw "$(Split-Path -Leaf $exe) failed ($LASTEXITCODE)" }
}

$env:INCLUDE = ''
$env:LIB = ''
$env:TEMP = Join-Path $Out 'tmp'; $env:TMP = $env:TEMP
New-Item -ItemType Directory -Force $env:TEMP | Out-Null

$sources = @('bc250_dpm_ss.c', 'bc250_dpm.c', 'bc250_clock.c') | ForEach-Object { Join-Path $shim $_ }
$incUser = @("/I$shim\include", "/I$imports",
    "/I$sdk\Include\$KitVersion\ucrt", "/I$sdk\Include\$KitVersion\um", "/I$sdk\Include\$KitVersion\shared",
    "/I$($msvc.FullName)\include")

Write-Host 'compile (user mode)'
Invoke-Tool (Join-Path $bin 'cl.exe') (@('/nologo', '/c', '/TC', '/W4', '/WX', '/Od', '/Zi', '/D_CRT_SECURE_NO_WARNINGS') +
    $incUser + @("/Fo$objUser\", "/Fd$objUser\cl.pdb") + $sources + @((Join-Path $here 'dpm_ss_test.c')))

Write-Host 'compile (kernel flags, MSVC /kernel)'
Invoke-Tool (Join-Path $bin 'cl.exe') (@('/nologo', '/c', '/kernel', '/GS-', '/W4', '/WX', '/O2', '/Zp8', '/TC',
    '/D_AMD64_', '/DAMD64', '/D_WIN64', '/DBC250_SHIM_KERNEL', '/wd4201', '/wd4214',
    "/I$shim\include", "/I$imports", "/I$wdk\Include\$KitVersion\km", "/I$wdk\Include\$KitVersion\km\crt",
    "/I$wdk\Include\$KitVersion\shared", "/I$sdk\Include\$KitVersion\shared", "/Fo$objKern\",
    (Join-Path $shim 'bc250_dpm_ss.c')))

Write-Host 'compile (zero-float proof, clang-cl -mgeneral-regs-only)'
Invoke-Tool $clangCl (@('/nologo', '/c', '/TC', '/W4', '/WX', '/O2', '/clang:-mgeneral-regs-only',
    '/D_AMD64_', '/DAMD64', '/D_WIN64', '/DBC250_SHIM_KERNEL',
    "/I$shim\include", "/I$imports", '/imsvc', "$wdk\Include\$KitVersion\km", '/imsvc', "$wdk\Include\$KitVersion\km\crt",
    '/imsvc', "$wdk\Include\$KitVersion\shared", '/imsvc', "$sdk\Include\$KitVersion\shared",
    "/Fo$objNoFp\bc250_dpm_ss.obj", (Join-Path $shim 'bc250_dpm_ss.c')))

Write-Host 'link'
Invoke-Tool (Join-Path $bin 'link.exe') (@('/nologo', '/DEBUG', '/MACHINE:X64', '/SUBSYSTEM:CONSOLE',
    "/LIBPATH:$sdklib\ucrt\x64", "/LIBPATH:$sdklib\um\x64", "/LIBPATH:$($msvc.FullName)\lib\x64",
    "/OUT:$Out\dpm_ss_test.exe", "/PDB:$Out\dpm_ss_test.pdb") + (Get-ChildItem "$objUser\*.obj").FullName)

Write-Host 'run'
# The bounded native step of driver\kmd\test\host_native.ps1: one summary line, FAIL lines that match its failure
# count, and an exit code that matches both. A run that stops before the summary is never a result (BD-237).
. (Join-Path $repo 'driver\kmd\test\host_native.ps1')
$run = Invoke-HostTest "$Out\dpm_ss_test.exe" "$Out\dpm_ss_test.log" `
    '^dpm-ss policy: (?<checks>\d+) checks, (?<failures>\d+) failures$' $TimeoutSeconds
if ($run.Failures -ne 0) { throw "dpm_ss_test.exe: $($run.Failures) failures" }
exit 0
