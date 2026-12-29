# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host test for driver\kmd\phoenix_dcn314_ext.h: passive read-only DCN 3.1.4
# seg2 snapshot, Linux header _Static_assert verification, 0xFFFFFFFF BAR5
# loss rejection, DOMAIN_DESIRED_PWR_STATE & TOCTOU PG_STATUS bracketing,
# COMPBUF/DET0..3 decoding, DMCUB mailbox reads, and PhxPortObserve reporting.
#
#   pwsh driver\kmd\test\run_phoenix_dcn314_ext.ps1 -Root P:\BC-250
#   pwsh driver\kmd\test\run_phoenix_dcn314_ext.ps1 -Root P:\BC-250 -Mutation all

param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\phoenix-dcn314-ext",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [string]$LinuxAsicReg = '',
    [ValidateSet('msvc', 'clang-cl', 'both')][string]$Compiler = 'both',
    [ValidateSet('', 'all', 'skip-ff-reject', 'skip-desired-pwr-mask', 'skip-post-pg-check', 'skip-pre-pg-guard', 'wrong-usbc-bit', 'drop-plug-polarity')][string]$Mutation = ''
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$kmd = Split-Path -Parent $here
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$sdklib = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'
$clang = Join-Path $Root 'toolchain\llvm-23.1.4-win64\bin\clang-cl.exe'
if (-not $LinuxAsicReg) {
    $LinuxAsicReg = Join-Path $Root 'ref\linux-src\drivers\gpu\drm\amd\include\asic_reg'
}
$hasLinuxHeaders = (Test-Path (Join-Path $LinuxAsicReg 'dcn\dcn_3_1_4_offset.h')) -and
                   (Test-Path (Join-Path $LinuxAsicReg 'dcn\dcn_3_1_4_sh_mask.h'))

$mutations = [ordered]@{
    'skip-ff-reject' = @{
        find = 'if (!ReadSeg2(Ctx, RegOff, &val) || val == 0xFFFFFFFFu) return 0;'
        with = 'if (!ReadSeg2(Ctx, RegOff, &val)) return 0;'
        why  = 'ignoring 0xFFFFFFFF lets dead/lost BAR5 produce Valid=1 and bogus telemetry'
    }
    'skip-desired-pwr-mask' = @{
        find = 'return (PgStatus & PHX_EXT_DOMAIN_PWR_OFF_MASK) == 0u;'
        with = 'return (PgStatus & PHX_EXT_DOMAIN_PGFSM_PWR_MASK) == 0u;'
        why  = 'ignoring DOMAIN_DESIRED_PWR_STATE (0x10000000) reads HUBP while power-gate is requested'
    }
    'skip-post-pg-check' = @{
        find = "    Out->DomainPgStatus[PipeIdx] = pgAfter;`n    if (!PhxExtDomainPoweredOn(pgAfter)) return;"
        with = "    Out->DomainPgStatus[PipeIdx] = pgAfter;`n    if (PipeIdx == 99u && !PhxExtDomainPoweredOn(pgAfter)) return;"
        why  = 'skipping post-read PG_STATUS verification accepts HUBP data across a TOCTOU power-gate'
    }
    'skip-pre-pg-guard' = @{
        find = "    Out->DomainPgStatus[PipeIdx] = pgBefore;`n    if (!PhxExtDomainPoweredOn(pgBefore)) return;"
        with = "    Out->DomainPgStatus[PipeIdx] = pgBefore;`n    if (PipeIdx == 99u && !PhxExtDomainPoweredOn(pgBefore)) return;"
        why  = 'skipping pre-read PG_STATUS guard reads power-gated HUBP1_DCHUBP_CNTL'
    }
    'wrong-usbc-bit' = @{
        find = 'return (Port->EncoderCaps & PHX_PORT_USB_C) != 0u ? 1u : 0u;'
        with = 'return (Port->EncoderCaps & 0x2000u) != 0u ? 1u : 0u;'
        why  = 'checking undocumented bit 0x2000 instead of PHX_PORT_USB_C misclassifies ports'
    }
    'drop-plug-polarity' = @{
        find = "    if (Port->PlugState == 0u) {`n        sense ^= 1u;`n        senseDelayed ^= 1u;`n    }"
        with = '    if (Port->PlugState == 99u) { sense ^= 1u; senseDelayed ^= 1u; }'
        why  = 'ignoring PlugState polarity reports active-low HPD sense backwards'
    }
}

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory | Sort-Object Name | Select-Object -Last 1
$cl = Join-Path $msvc.FullName 'bin\Hostx64\x64\cl.exe'
$tmpDir = Join-Path $Out 'tmp'
New-Item -ItemType Directory -Force $Out, $tmpDir | Out-Null
$env:TEMP = $tmpDir; $env:TMP = $tmpDir
$env:INCLUDE = ''; $env:LIB = ''

function Invoke-DcnExt([string]$Dir, [string]$Include, [string]$CcKind, [bool]$CheckLinux) {
    $obj = Join-Path $Dir 'obj'
    New-Item -ItemType Directory -Force $Dir, $obj | Out-Null
    Remove-Item "$obj\*.obj" -Force -ErrorAction SilentlyContinue
    $incArgs = @("/I$Include")
    if ($Include -ne $kmd) { $incArgs += "/I$kmd" }
    $incArgs += @("/I$($msvc.FullName)\include", "/I$sdk\Include\$KitVersion\ucrt")
    if ($CheckLinux) {
        $incArgs += @('/DPHX_CHECK_LINUX_HEADERS', "/I$LinuxAsicReg")
    }
    $exe = Join-Path $Dir 'phoenix_dcn314_ext_test.exe'
    $src = Join-Path $here 'phoenix_dcn314_ext_test.c'
    if ($CcKind -eq 'clang-cl') {
        if (-not (Test-Path -LiteralPath $clang)) { throw "Missing clang-cl: $clang" }
        & $clang (@('/nologo', '/TC', '/std:c11', '/W4', '/WX', '/O2', '/MT', '-fuse-ld=lld') + $incArgs + @(
            "/Fo$obj\phoenix_dcn314_ext_test.obj", "/Fe$exe", $src,
            '/link', "/LIBPATH:$($msvc.FullName)\lib\x64", "/LIBPATH:$sdklib\ucrt\x64", "/LIBPATH:$sdklib\um\x64")) | Out-Host
    } else {
        & $cl (@('/nologo', '/TC', '/std:c11', '/W4', '/WX', '/O2', '/MT') + $incArgs + @(
            "/Fo$obj\", "/Fe$exe", $src,
            '/link', "/LIBPATH:$($msvc.FullName)\lib\x64", "/LIBPATH:$sdklib\ucrt\x64", "/LIBPATH:$sdklib\um\x64")) | Out-Host
    }
    if ($LASTEXITCODE -ne 0) { throw "Host build failed ($Dir, $CcKind)" }
    $output = & $exe
    return @{ Code = $LASTEXITCODE; Output = ($output -join "`n") }
}

$compilers = if ($Compiler -eq 'both') { @('msvc', 'clang-cl') } else { @($Compiler) }

if (-not $Mutation) {
    foreach ($cc in $compilers) {
        $run = Invoke-DcnExt (Join-Path $Out $cc) $kmd $cc $hasLinuxHeaders
        Write-Output "[$cc linux_asserts=$hasLinuxHeaders] $($run.Output)"
        if ($run.Code -ne 0) { exit $run.Code }
    }
    exit 0
}

$names = if ($Mutation -eq 'all') { @($mutations.Keys) } else { @($Mutation) }
$header = (Get-Content -Raw (Join-Path $kmd 'phoenix_dcn314_ext.h')) -replace "`r`n", "`n"
$missed = @()
foreach ($name in $names) {
    $m = $mutations[$name]
    $count = ([regex]::Matches($header, [regex]::Escape($m.find))).Count
    if ($count -ne 1) { throw "mutation ${name}: anchor occurs $count times in phoenix_dcn314_ext.h, not once" }
    $dir = Join-Path $Out "mutation-$name"
    $inc = Join-Path $dir 'include'
    New-Item -ItemType Directory -Force $inc | Out-Null
    Set-Content -NoNewline -Path (Join-Path $inc 'phoenix_dcn314_ext.h') -Value $header.Replace($m.find, $m.with)
    $run = Invoke-DcnExt $dir $inc 'msvc' $false
    $caught = $run.Code -ne 0 -and $run.Output -match 'FAIL line'
    Write-Output ("mutation {0}: {1} ({2})" -f $name, $(if ($caught) { 'caught' } else { 'NOT CAUGHT' }), $m.why)
    if (-not $caught) { $missed += $name }
}
if ($missed.Count) { Write-Output "mutations not caught: $($missed -join ', ')"; exit 1 }
Write-Output "phoenix dcn314 ext mutations: $($names.Count) caught"
exit 0
