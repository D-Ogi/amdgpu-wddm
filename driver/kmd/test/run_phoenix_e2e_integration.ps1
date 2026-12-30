# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\phoenix-e2e-integration",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [string]$PhoenixLib = '',
    [ValidateSet('', 'BreakNodeQueueBijection', 'SkipMode2StopBeforeStart', 'SkipIommuPowerExclusion', 'IgnoreCapsVisibleVram', 'SkipHostBoQuarantine', 'BreakVcnCapsV4Fallback')]
    [string]$Mutation = ''
)
# Permanent cross-boundary Phoenix / WDDM 2.9 KMD integration control:
# links ALL 9 pure-C Phoenix & WDDM 2.9 KMD bridge headers + production
# ip_discovery.c + umd_blob.c (plus header-only umd_caps_dispatch.h) directly
# against the real compiled nagi_phoenix.lib (18 unmodified Linux v7.3 AMD
# Phoenix silicon blocks) under both MSVC cl.exe and clang-cl (/W4 /WX /Zp8),
# plus 5 independent single-site cross-boundary negative controls verified via
# host_native.ps1 (windowless, SetErrorMode(0x8003), bounded timeout, exact
# summary and FAIL-line count parity, exit 1).
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$tmpDir = Join-Path $Out 'tmp'
$env:TEMP = $tmpDir
$env:TMP = $tmpDir
$env:INCLUDE = ''
$env:LIB = ''
New-Item -ItemType Directory -Force $Out, $tmpDir | Out-Null

. "$PSScriptRoot\host_native.ps1"

$summaryPattern = '^phoenix_e2e_integration_test: (?<checks>\d+) checks, (?<failures>\d+) failures$'

function Edit-Count([string]$text, [string]$old, [string]$new, [int]$expected, [string]$label) {
    $hits = ([regex]::Matches($text, [regex]::Escape($old))).Count
    if ($hits -ne $expected) { throw "negative control ($label): expected $expected match(es), got $hits" }
    return $text.Replace($old, $new)
}

# 1. Build (or reuse explicit -PhoenixLib) real nagi_phoenix.lib inside $Out\phx-lib.
if (-not $PhoenixLib) {
    $libOut = Join-Path $Out 'phx-lib'
    $libPath = Join-Path $libOut 'nagi_phoenix.lib'
    & python -I -B "$repo\driver\phoenix\tools\build_phoenix_lib.py" --root "$Root" --out "$libOut" --flavour lab
    if ($LASTEXITCODE -ne 0) { throw 'build_phoenix_lib.py failed' }
} else {
    $libPath = (Resolve-Path -LiteralPath $PhoenixLib).Path
}
if (-not (Test-Path -LiteralPath $libPath)) { throw "nagi_phoenix.lib not found at $libPath" }

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
if (-not $vs) { throw 'Visual Studio not found' }
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
if (-not $msvc) { throw 'MSVC toolset directory not found' }
$bin = Join-Path $msvc.FullName 'bin\Hostx64\x64'
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$libs = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'

$llvmDir = Get-ChildItem (Join-Path $Root 'toolchain') -Directory -Filter 'llvm-*-win64' -ErrorAction SilentlyContinue |
    Sort-Object Name | Select-Object -Last 1
if (-not $llvmDir) { throw 'clang-cl toolchain directory (llvm-*-win64) not found' }
$clang = Join-Path $llvmDir.FullName 'bin\clang-cl.exe'
if (-not (Test-Path -LiteralPath $clang)) { throw "clang-cl.exe not found at $clang" }

$sources = @(
    "$PSScriptRoot\phoenix_e2e_integration_test.c",
    "$repo\driver\kmd\ip_discovery.c",
    "$repo\driver\kmd\umd_blob.c"
)

function Get-IncArgs([string]$stageDir, [switch]$ClangSysInc) {
    $list = @()
    if ($stageDir) { $list += "/I$stageDir" }
    $list += @(
        "/I$repo\driver\kmd",
        "/I$repo\driver\phoenix\include",
        "/I$repo\driver\contract",
        "/I$repo\driver\contract\third_party",
        "/I$repo\driver\contract\uapi-shim",
        "/I$repo\driver\amdgpu-import",
        "/I$repo\third_party\linux-amdgpu"
    )
    $sysFlag = if ($ClangSysInc) { '/imsvc' } else { '/I' }
    $list += @(
        "$sysFlag$($msvc.FullName)\include",
        "$sysFlag$sdk\Include\$KitVersion\ucrt",
        "$sysFlag$sdk\Include\$KitVersion\um",
        "$sysFlag$sdk\Include\$KitVersion\shared"
    )
    return $list
}

function Build-Msvc([string]$workDir, [string]$stageDir, [string]$exeName) {
    New-Item -ItemType Directory -Force $workDir | Out-Null
    $inc = Get-IncArgs $stageDir
    $exe = Join-Path $workDir $exeName
    $buildOut = & (Join-Path $bin 'cl.exe') /nologo /TC /W4 /WX /wd4201 /wd4127 /O2 /Zp8 /MT /D_CRT_SECURE_NO_WARNINGS `
        /DAMDGPU_WDDM_LAB_FLAVOUR /DAMDGPU_WDDM_PHOENIX_KMD @inc `
        "/Fo$workDir\" "/Fe$exe" @sources `
        /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" $libPath 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host ($buildOut -join "`n")
        throw "MSVC build failed ($exeName)"
    }
    return $exe
}

function Build-Clang([string]$workDir, [string]$exeName) {
    New-Item -ItemType Directory -Force $workDir | Out-Null
    $inc = Get-IncArgs '' -ClangSysInc
    $exe = Join-Path $workDir $exeName
    $objs = @()
    foreach ($src in $sources) {
        $obj = Join-Path $workDir ([IO.Path]::GetFileNameWithoutExtension($src) + '.obj')
        $cOut = & $clang /nologo /c /TC /W4 /WX /clang:-Wall /clang:-Wextra /wd4201 /wd4127 /O2 /Zp8 /MT /D_CRT_SECURE_NO_WARNINGS `
            /DAMDGPU_WDDM_LAB_FLAVOUR /DAMDGPU_WDDM_PHOENIX_KMD @inc `
            "/Fo$obj" $src 2>&1
        if ($LASTEXITCODE -ne 0) {
            Write-Host ($cOut -join "`n")
            throw "clang-cl compile failed ($src)"
        }
        $objs += $obj
    }
    $lOut = & (Join-Path $bin 'link.exe') /nologo /SUBSYSTEM:CONSOLE /MACHINE:X64 `
        "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" `
        "/OUT:$exe" @objs $libPath 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host ($lOut -join "`n")
        throw "clang-cl link failed ($exeName)"
    }
    return $exe
}

function Stage-Mutation([string]$mutName, [string]$stageDir) {
    New-Item -ItemType Directory -Force $stageDir | Out-Null
    switch ($mutName) {
        'BreakNodeQueueBijection' {
            $h = (Get-Content "$repo\driver\kmd\phoenix_submit_ib_bridge.h" -Raw).Replace("`r`n", "`n")
            $h = Edit-Count $h "case BC250_PHX_NODE_PAGING:`n        *OutQueueType = NAGI_PHX_QUEUE_SDMA;" `
                               "case BC250_PHX_NODE_PAGING:`n        *OutQueueType = NAGI_PHX_QUEUE_COMPUTE;" 1 $mutName
            $h = Edit-Count $h '#include "../phoenix/include/nagi_phoenix_api.h"' '#include "nagi_phoenix_api.h"' 1 "$mutName-inc"
            [IO.File]::WriteAllText((Join-Path $stageDir 'phoenix_submit_ib_bridge.h'), $h)
        }
        'SkipMode2StopBeforeStart' {
            $h = (Get-Content "$repo\driver\kmd\phoenix_power_bridge.h" -Raw).Replace("`r`n", "`n")
            $h = Edit-Count $h 'BC250_PHX_POWER_OP_ORDER_STOP_THEN_START,' 'BC250_PHX_POWER_OP_ORDER_START,' 1 $mutName
            $h = Edit-Count $h '#include "../phoenix/include/nagi_phoenix_api.h"' '#include "nagi_phoenix_api.h"' 1 "$mutName-inc"
            [IO.File]::WriteAllText((Join-Path $stageDir 'phoenix_power_bridge.h'), $h)
        }
        'SkipIommuPowerExclusion' {
            $h = (Get-Content "$repo\driver\kmd\phoenix_power_bridge.h" -Raw).Replace("`r`n", "`n")
            $old = "if (IommuExclusiveActive != 0) {`n        return BC250_PHX_POWER_ERR_IOMMU_BUSY;`n    }`n`n    if (DevicePowerState == BC250_PHX_POWER_DEVICE_D0)"
            $new = "(void)IommuExclusiveActive;`n    if (0) {`n        return BC250_PHX_POWER_ERR_IOMMU_BUSY;`n    }`n`n    if (DevicePowerState == BC250_PHX_POWER_DEVICE_D0)"
            $h = Edit-Count $h $old $new 1 $mutName
            $h = Edit-Count $h '#include "../phoenix/include/nagi_phoenix_api.h"' '#include "nagi_phoenix_api.h"' 1 "$mutName-inc"
            [IO.File]::WriteAllText((Join-Path $stageDir 'phoenix_power_bridge.h'), $h)
        }
        'IgnoreCapsVisibleVram' {
            $h = (Get-Content "$repo\driver\kmd\phoenix_caps_bridge.h" -Raw).Replace("`r`n", "`n")
            $h = Edit-Count $h 'if (Host->CpuVisibleVramBytes == Inv->vram_size) {' 'if (1 || Host->CpuVisibleVramBytes == Inv->vram_size) {' 1 $mutName
            $h = Edit-Count $h '#include "../phoenix/include/nagi_phoenix_api.h"' '#include "nagi_phoenix_api.h"' 1 "$mutName-inc"
            [IO.File]::WriteAllText((Join-Path $stageDir 'phoenix_caps_bridge.h'), $h)
        }
        'SkipHostBoQuarantine' {
            $h = (Get-Content "$repo\driver\kmd\phoenix_host_ops_bridge.h" -Raw).Replace("`r`n", "`n")
            $old = "if (Ledger->GpuHaltConfirmed == 0u) {`n        return BC250_PHX_HOST_ERR_NOT_HALTED;`n    }"
            $new = "if (0 && Ledger->GpuHaltConfirmed == 0u) {`n        return BC250_PHX_HOST_ERR_NOT_HALTED;`n    }"
            $h = Edit-Count $h $old $new 1 $mutName
            $h = Edit-Count $h '#include "../phoenix/include/nagi_phoenix_api.h"' '#include "nagi_phoenix_api.h"' 1 "$mutName-inc"
            [IO.File]::WriteAllText((Join-Path $stageDir 'phoenix_host_ops_bridge.h'), $h)
        }
        'BreakVcnCapsV4Fallback' {
            $h = (Get-Content "$repo\driver\kmd\phoenix_caps_bridge.h" -Raw).Replace("`r`n", "`n")
            $old = 'vcnActive = (Host->ExposeVcnIp != 0u && GfxCfg->vcn_fw_version != 0u && Host->NodeCount >= 4u) ? 1u : 0u;'
            $new = 'vcnActive = (Host->ExposeVcnIp != 0u && Host->NodeCount >= 4u) ? 1u : 0u;'
            $h = Edit-Count $h $old $new 1 $mutName
            $h = Edit-Count $h '#include "../phoenix/include/nagi_phoenix_api.h"' '#include "nagi_phoenix_api.h"' 1 "$mutName-inc"
            [IO.File]::WriteAllText((Join-Path $stageDir 'phoenix_caps_bridge.h'), $h)
        }
        default { throw "unknown mutation: $mutName" }
    }
}

if ($Mutation) {
    $mutDir = Join-Path $Out ("neg-$Mutation")
    Stage-Mutation $Mutation $mutDir
    $mutExe = Build-Msvc $mutDir $mutDir "phoenix_e2e_neg_$Mutation.exe"
    Exit-NativeTest $mutExe
}

# Positive runs: both MSVC cl.exe and clang-cl linked against the exact same real nagi_phoenix.lib.
$msvcDir = Join-Path $Out 'msvc'
$msvcExe = Build-Msvc $msvcDir '' 'phoenix_e2e_msvc.exe'
$msvcRes = Invoke-HostTest -Exe $msvcExe -Log (Join-Path $msvcDir 'phoenix_e2e_msvc.log') -Summary $summaryPattern -TimeoutSeconds 60
if ($msvcRes.Code -ne 0 -or $msvcRes.Failures -ne 0 -or $msvcRes.Checks -le 0) {
    throw "MSVC positive run failed: code=$($msvcRes.Code), checks=$($msvcRes.Checks), failures=$($msvcRes.Failures)"
}

$clangDir = Join-Path $Out 'clang'
$clangExe = Build-Clang $clangDir 'phoenix_e2e_clang.exe'
$clangRes = Invoke-HostTest -Exe $clangExe -Log (Join-Path $clangDir 'phoenix_e2e_clang.log') -Summary $summaryPattern -TimeoutSeconds 60
if ($clangRes.Code -ne 0 -or $clangRes.Failures -ne 0 -or $clangRes.Checks -ne $msvcRes.Checks) {
    throw "clang-cl positive run failed: code=$($clangRes.Code), checks=$($clangRes.Checks), failures=$($clangRes.Failures)"
}

# Internal cross-boundary negative controls (reusing the same compiled nagi_phoenix.lib).
# Invoke-HostTest enforces SetErrorMode(0x8003), 60 s deadline, exact summary + FAIL-line parity,
# and exact exit code 1 (any crash, hang, or missing summary throws).
$allMutations = @(
    'BreakNodeQueueBijection',
    'SkipMode2StopBeforeStart',
    'SkipIommuPowerExclusion',
    'IgnoreCapsVisibleVram',
    'SkipHostBoQuarantine',
    'BreakVcnCapsV4Fallback'
)
foreach ($m in $allMutations) {
    $mutDir = Join-Path $Out ("neg-$m")
    Stage-Mutation $m $mutDir
    $mutExe = Build-Msvc $mutDir $mutDir "phoenix_e2e_neg_$m.exe"
    $nres = Invoke-HostTest -Exe $mutExe -Log (Join-Path $mutDir "phoenix_e2e_neg_$m.log") -Summary $summaryPattern -TimeoutSeconds 60
    if ($nres.Code -ne 1 -or $nres.Failures -le 0) {
        throw "NEGATIVE CONTROL FAILED ($m): code=$($nres.Code), failures=$($nres.Failures)"
    }
    Write-Host "[NEG-CTRL PASS] $m -> caught ($($nres.Failures) failure(s), exit 1)"
}
Write-Host "phoenix_e2e_integration: MSVC ($($msvcRes.Checks)/0) + clang-cl ($($clangRes.Checks)/0) + $($allMutations.Count)/$($allMutations.Count) cross-boundary negative controls PASS"
exit 0
