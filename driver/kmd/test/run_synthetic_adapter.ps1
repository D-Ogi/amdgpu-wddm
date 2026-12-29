# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# End-to-end synthetic multi-monitor adapter host test compiling the real
# shipping headers (display_backend.h, source_scanout.h, otg_vsync.h,
# connection_change.h, bc250_scanout_caps.h, bc250_direct_flip.h) at default
# capacity (4) and expanded capacity (12).
#
#   pwsh driver\kmd\test\run_synthetic_adapter.ps1
#   pwsh driver\kmd\test\run_synthetic_adapter.ps1 -Mutation all
#   pwsh driver\kmd\test\run_synthetic_adapter.ps1 -Compiler clang-cl -Capacity 12
#
# -Mutation breaks one rule in a COPY of a shipping header under -Out, never
# the tree, and requires the test to fail with a FAIL line.

param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\synthetic-adapter",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [ValidateSet('msvc', 'clang-cl', 'both')][string]$Compiler = 'both',
    [ValidateSet('default', '12', 'both')][string]$Capacity = 'both',
    [ValidateSet('', 'all', 'cap-4-otg-loop', 'cap-4-child-index', 'drop-multi-source-standdown', 'reset-conn-id')][string]$Mutation = ''
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$kmd = Split-Path -Parent $here
$repo = Split-Path (Split-Path $kmd)
$contract = Join-Path $repo 'driver\contract'
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$sdklib = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'
$clang = Join-Path $Root 'toolchain\llvm-23.1.4-win64\bin\clang-cl.exe'

$mutations = [ordered]@{
    'cap-4-otg-loop' = @{
        file = Join-Path $kmd 'otg_vsync.h'
        dest = 'kmd'
        name = 'otg_vsync.h'
        find = "    for (k = 0u; k < BC250_OTG_COUNT; k++)`n    {`n        ULONG sid;"
        with = "    for (k = 0u; k < 4u; k++)`n    {`n        ULONG sid;"
        why  = 'hard-capping OTG topology scan at 4 misses active sources on OTGs 4..10'
    }
    'cap-4-child-index' = @{
        file = Join-Path $kmd 'display_backend.h'
        dest = 'kmd'
        name = 'display_backend.h'
        find = 'unsigned count = Children < BC250_DISPLAY_MAX_TARGETS ? Children : BC250_DISPLAY_MAX_TARGETS;'
        with = 'unsigned count = Children < 4u ? Children : 4u;'
        why  = 'hard-capping child UID lookup at 4 rejects targets 4..10 at capacity 12'
    }
    'drop-multi-source-standdown' = @{
        file = Join-Path $contract 'bc250_direct_flip.h'
        dest = 'contract'
        name = 'bc250_direct_flip.h'
        find = "        if (!single)`n            return BC250_DIRECT_FLIP_VIDPN_SOURCE;"
        with = "        if (!single && comp_source == 0xDEADu)`n            return BC250_DIRECT_FLIP_VIDPN_SOURCE;"
        why  = 'dropping MULTI_SOURCE stand-down admits DirectFlip across multi-screen topologies'
    }
    'reset-conn-id' = @{
        file = Join-Path $kmd 'connection_change.h'
        dest = 'kmd'
        name = 'connection_change.h'
        find = '    Queue->Count = 0;'
        with = "    Queue->Count = 0;`n    Queue->NextId = Queue->Seed + 1;"
        why  = 'resetting ConnectionChangeId on fresh Start reuses prior identifiers'
    }
}

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory | Sort-Object Name | Select-Object -Last 1
$cl = Join-Path $msvc.FullName 'bin\Hostx64\x64\cl.exe'
$tmpDir = Join-Path $Out 'tmp'
New-Item -ItemType Directory -Force $Out, $tmpDir | Out-Null
$env:TEMP = $tmpDir; $env:TMP = $tmpDir
$env:INCLUDE = ''; $env:LIB = ''

function Invoke-SyntheticAdapter([string]$Dir, [string]$KmdInc, [string]$ContractInc, [string]$CcKind, [string]$CapKind) {
    $obj = Join-Path $Dir 'obj'
    New-Item -ItemType Directory -Force $Dir, $obj | Out-Null
    Remove-Item "$obj\*.obj" -Force -ErrorAction SilentlyContinue
    $defs = if ($CapKind -eq '12') {
        @('/DBC250_DISPLAY_MAX_TARGETS=12u', '/DBC250_SCANOUT_SOURCES=12u', '/DBC250_OTG_COUNT=12u')
    } else { @() }
    $incArgs = @()
    if ($KmdInc -ne $kmd) { $incArgs += "/I$KmdInc" }
    if ($ContractInc -ne $contract) { $incArgs += "/I$ContractInc" }
    $incArgs += @("/I$kmd", "/I$contract", "/I$($msvc.FullName)\include", "/I$sdk\Include\$KitVersion\ucrt")
    $exe = Join-Path $Dir 'synthetic_adapter_test.exe'
    $src = Join-Path $here 'synthetic_adapter_test.c'
    if ($CcKind -eq 'clang-cl') {
        if (-not (Test-Path -LiteralPath $clang)) { throw "Missing clang-cl: $clang" }
        & $clang (@('/nologo', '/TC', '/std:c11', '/W4', '/WX', '/O2', '/MT', '-fuse-ld=lld') + $defs + $incArgs + @(
            "/Fo$obj\synthetic_adapter_test.obj", "/Fe$exe", $src,
            '/link', "/LIBPATH:$($msvc.FullName)\lib\x64", "/LIBPATH:$sdklib\ucrt\x64", "/LIBPATH:$sdklib\um\x64")) | Out-Host
    } else {
        & $cl (@('/nologo', '/TC', '/std:c11', '/W4', '/WX', '/O2', '/MT') + $defs + $incArgs + @(
            "/Fo$obj\", "/Fe$exe", $src,
            '/link', "/LIBPATH:$($msvc.FullName)\lib\x64", "/LIBPATH:$sdklib\ucrt\x64", "/LIBPATH:$sdklib\um\x64")) | Out-Host
    }
    if ($LASTEXITCODE -ne 0) { throw "Host build failed ($Dir, $CcKind, cap=$CapKind)" }
    $output = & $exe
    return @{ Code = $LASTEXITCODE; Output = ($output -join "`n") }
}

$compilers = if ($Compiler -eq 'both') { @('msvc', 'clang-cl') } else { @($Compiler) }
$capacities = if ($Capacity -eq 'both') { @('default', '12') } else { @($Capacity) }

if (-not $Mutation) {
    foreach ($cc in $compilers) {
        foreach ($cap in $capacities) {
            $run = Invoke-SyntheticAdapter (Join-Path $Out "$cc-cap$cap") $kmd $contract $cc $cap
            Write-Output "[$cc cap=$cap] $($run.Output)"
            if ($run.Code -ne 0) { exit $run.Code }
        }
    }
    exit 0
}

$names = if ($Mutation -eq 'all') { @($mutations.Keys) } else { @($Mutation) }
$missed = @()
foreach ($name in $names) {
    $m = $mutations[$name]
    $raw = (Get-Content -Raw $m.file) -replace "`r`n", "`n"
    $count = ([regex]::Matches($raw, [regex]::Escape($m.find))).Count
    if ($count -ne 1) { throw "mutation ${name}: anchor occurs $count times in $($m.name), not once" }
    $dir = Join-Path $Out "mutation-$name"
    $kmdInc = $kmd
    $contractInc = $contract
    if ($m.dest -eq 'kmd') {
        $kmdInc = Join-Path $dir 'kmd'
        New-Item -ItemType Directory -Force $kmdInc | Out-Null
        Set-Content -NoNewline -Path (Join-Path $kmdInc $m.name) -Value $raw.Replace($m.find, $m.with)
    } else {
        $contractInc = Join-Path $dir 'contract'
        New-Item -ItemType Directory -Force $contractInc | Out-Null
        Set-Content -NoNewline -Path (Join-Path $contractInc $m.name) -Value $raw.Replace($m.find, $m.with)
        # Preserve relative ../kmd include resolution from mutated contract copy.
        $relKmd = Join-Path $dir 'kmd'
        New-Item -ItemType Directory -Force $relKmd | Out-Null
        Copy-Item (Join-Path $kmd 'gdi_private.h') $relKmd -Force
        Copy-Item (Join-Path $kmd 'surface_resource_private.h') $relKmd -Force
        Copy-Item (Join-Path $kmd 'dcn_translate.h') $relKmd -Force
        Copy-Item (Join-Path $kmd 'surface_format.h') $relKmd -Force
        Copy-Item (Join-Path $contract 'bc250_nv12_layout.h') $contractInc -Force
        Copy-Item (Join-Path $contract 'bc250_scanout_caps.h') $contractInc -Force
        Copy-Item (Join-Path $contract 'bc250_adapter_identity.h') $contractInc -Force
        Copy-Item (Join-Path $contract 'amdgpu_wddm_surface_format.h') $contractInc -Force
    }
    $run = Invoke-SyntheticAdapter $dir $kmdInc $contractInc 'msvc' '12'
    $caught = $run.Code -ne 0 -and $run.Output -match 'FAIL line'
    Write-Output ("mutation {0}: {1} ({2})" -f $name, $(if ($caught) { 'caught' } else { 'NOT CAUGHT' }), $m.why)
    if (-not $caught) { $missed += $name }
}
if ($missed.Count) { Write-Output "mutations not caught: $($missed -join ', ')"; exit 1 }
Write-Output "synthetic adapter mutations: $($names.Count) caught"
exit 0
