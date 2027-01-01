# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host gate for the shared UMD DLL entry wrapper (driver/umd/common/umd-dll-entry.cpp).
# Verifies that process-exit DLL_PROCESS_DETACH (reserved != nullptr) skips CRT atexit and
# static destructors (preventing deadlocks and premature loader-shutdown aborts) while
# explicit FreeLibrary (reserved == nullptr) still runs full CRT teardown.
param(
    [string]$OutputDir,
    [string]$VsInstall,
    [ValidateSet('x64', 'x86')][string]$Arch = 'x64',
    [ValidateSet('clang-cl', 'msvc')][string]$Compiler = 'clang-cl',
    [string]$MsvcReason = '',
    [string]$UmdPath = '',
    [string]$ExportName = '',
    [switch]$SmokeOnly
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\common.ps1"
. "$PSScriptRoot\umd-compiler.ps1"
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$root = Get-Bc250Root $repo
if (-not $OutputDir) { $OutputDir = Join-Path $root 'scratch\build\umd-dll-entry-test' }
$OutputDir = [IO.Path]::GetFullPath($OutputDir)
New-Item -ItemType Directory -Force $OutputDir | Out-Null
$tests = Join-Path $repo 'driver\umd\common\tests'
$dllEntry = if ($Arch -eq 'x86') { 'Bc250UmdDllEntry@12' } else { 'Bc250UmdDllEntry' }
$saved = Save-ProcessEnvironment
try {
    $env:TEMP = $OutputDir; $env:TMP = $OutputDir
    $null = Import-VsDevEnvironment -VsInstall $VsInstall -TempDir $OutputDir -Arch $Arch
    $cc = Resolve-Bc250UmdCompiler $root $Compiler $MsvcReason $OutputDir $Arch
    $wdk = Join-Path $root 'toolchain\nuget\microsoft.windows.wdk.x64\c\Include\10.0.26100.0\um'
    $baseFlags = @('/nologo', '/std:c++20', '/EHsc', '/W4', '/WX', '/O2', '/MT', '/DNOMINMAX', '/DWIN32_LEAN_AND_MEAN')
    $flags = Get-Bc250HostTestFlags $Compiler $baseFlags @($wdk, "$wdk\..\shared", "$repo\driver\umd\dxvk") $Arch @($repo)
    Push-Location $OutputDir
    try {
        Invoke-Bc250UmdCompiler $cc @flags /Fe:umd-dll-entry-test.exe "$tests\umd-dll-entry-test.cpp" /link /Brepro
        if ($LASTEXITCODE -ne 0) { throw "UMD DLL entry test harness build failed ($Arch)" }

        if (-not $SmokeOnly) {
            Invoke-Bc250UmdCompiler $cc @flags /LD /Fe:canary.dll "$tests\test-canary-dll.cpp" /link /Brepro
            if ($LASTEXITCODE -ne 0) { throw "canary DLL build failed ($Arch)" }
            Invoke-Bc250UmdCompiler $cc @flags /LD /Fe:test-etw-unpatched.dll "$tests\test-etw-dll.cpp" "$repo\driver\umd\dxvk\umd-etw.cpp" /link /Brepro
            if ($LASTEXITCODE -ne 0) { throw "test-etw-unpatched build failed ($Arch)" }
            Invoke-Bc250UmdCompiler $cc @flags /LD /Fe:test-etw-patched.dll "$tests\test-etw-dll.cpp" "$repo\driver\umd\dxvk\umd-etw.cpp" "$repo\driver\umd\common\umd-dll-entry.cpp" /link /Brepro "/ENTRY:$dllEntry"
            if ($LASTEXITCODE -ne 0) { throw "test-etw-patched build failed ($Arch)" }
            Invoke-Bc250UmdCompiler $cc @flags /LD /Fe:test-mutex-unpatched.dll "$tests\test-mutex-dll.cpp" /link /Brepro
            if ($LASTEXITCODE -ne 0) { throw "test-mutex-unpatched build failed ($Arch)" }
            Invoke-Bc250UmdCompiler $cc @flags /LD /Fe:test-mutex-patched.dll "$tests\test-mutex-dll.cpp" "$repo\driver\umd\common\umd-dll-entry.cpp" /link /Brepro "/ENTRY:$dllEntry"
            if ($LASTEXITCODE -ne 0) { throw "test-mutex-patched build failed ($Arch)" }

            $marker = Join-Path $OutputDir 'canary-marker.txt'
            & .\umd-dll-entry-test.exe spawn child-etw-srwlock (Join-Path $OutputDir 'test-etw-unpatched.dll') (Join-Path $OutputDir 'canary.dll') $marker 1500 abort-or-timeout
            if ($LASTEXITCODE -ne 0) { throw "unpatched ETW SRWLOCK control failed ($Arch)" }
            & .\umd-dll-entry-test.exe spawn child-etw-unreg-wait (Join-Path $OutputDir 'test-etw-unpatched.dll') (Join-Path $OutputDir 'canary.dll') $marker 1500 timeout
            if ($LASTEXITCODE -ne 0) { throw "unpatched ETW unregister-wait control failed ($Arch)" }
            & .\umd-dll-entry-test.exe spawn child-mutex-lock (Join-Path $OutputDir 'test-mutex-unpatched.dll') (Join-Path $OutputDir 'canary.dll') $marker 1500 abort-or-timeout
            if ($LASTEXITCODE -ne 0) { throw "unpatched static-mutex control failed ($Arch)" }
            & .\umd-dll-entry-test.exe spawn child-mutex-wait (Join-Path $OutputDir 'test-mutex-unpatched.dll') (Join-Path $OutputDir 'canary.dll') $marker 1500 timeout
            if ($LASTEXITCODE -ne 0) { throw "unpatched destructor-wait control failed ($Arch)" }

            & .\umd-dll-entry-test.exe spawn child-etw-srwlock (Join-Path $OutputDir 'test-etw-patched.dll') (Join-Path $OutputDir 'canary.dll') $marker 5000 clean-with-canary
            if ($LASTEXITCODE -ne 0) { throw "patched ETW SRWLOCK check failed ($Arch)" }
            & .\umd-dll-entry-test.exe spawn child-etw-unreg-wait (Join-Path $OutputDir 'test-etw-patched.dll') (Join-Path $OutputDir 'canary.dll') $marker 5000 clean-with-canary
            if ($LASTEXITCODE -ne 0) { throw "patched ETW unregister-wait check failed ($Arch)" }
            & .\umd-dll-entry-test.exe freelibrary (Join-Path $OutputDir 'test-etw-patched.dll') test_etw_register_only
            if ($LASTEXITCODE -ne 0) { throw "patched ETW FreeLibrary teardown check failed ($Arch)" }

            & .\umd-dll-entry-test.exe spawn child-mutex-lock (Join-Path $OutputDir 'test-mutex-patched.dll') (Join-Path $OutputDir 'canary.dll') $marker 5000 clean-with-canary
            if ($LASTEXITCODE -ne 0) { throw "patched static-mutex check failed ($Arch)" }
            & .\umd-dll-entry-test.exe spawn child-mutex-wait (Join-Path $OutputDir 'test-mutex-patched.dll') (Join-Path $OutputDir 'canary.dll') $marker 5000 clean-with-canary
            if ($LASTEXITCODE -ne 0) { throw "patched destructor-wait check failed ($Arch)" }
            & .\umd-dll-entry-test.exe freelibrary (Join-Path $OutputDir 'test-mutex-patched.dll') test_mutex_touch_only
            if ($LASTEXITCODE -ne 0) { throw "patched static-mutex FreeLibrary teardown check failed ($Arch)" }
        }

        if ($UmdPath) {
            if (-not $ExportName) { throw 'ExportName is required when UmdPath is supplied' }
            & .\umd-dll-entry-test.exe real-dll ([IO.Path]::GetFullPath($UmdPath)) $ExportName
            if ($LASTEXITCODE -ne 0) { throw "real DLL entry smoke failed for $UmdPath ($Arch)" }
        }
        Write-Host "PASS: UMD DLL entry detach gate ($Arch)"
    } finally { Pop-Location }
} finally { Restore-ProcessEnvironment $saved }
