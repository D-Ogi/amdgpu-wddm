# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = '',
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [string]$PhoenixLib = '',
    [string]$DualKmdSource = '',
    [string]$DualSource = '',
    [string]$DualHeaderDir = '',
    [string]$DcnSource = '',
    [switch]$ExpectRed,
    # Negative control: put the hardware acknowledgment back under the generation token, so the ISR answers
    # "not handled" for an event it dismissed. The tests of that answer must fail.
    [switch]$DropIsrDpcSplit,
    # Negative control: let the Pipe 1 publication go on after a refused bind. The tests of that stop must fail.
    [switch]$IgnoreBindStatus
)
# Real-code host unit test runner for driver/kmd/phoenix_dcn314_dual_kmd.c.
# Compiles the actual unmodified phoenix_dcn314_dual_kmd.c translation unit
# under BOTH MSVC cl.exe (/TC /std:c11 /W4 /WX) and clang-cl (/TC /std:c11
# /W4 /WX /clang:-Wall /clang:-Wextra), linking real phoenix_dcn314_dual.c,
# phoenix_dcn314_dp.c, dpaux.c, display_io.c, edid.c, dcn_translate.c, and
# nagi_phoenix.lib.
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$cleanup = $false
if (-not $Out) {
    $Out = Join-Path $Root ("scratch\tmp\phx-dual-kmd-" + [guid]::NewGuid().ToString('N').Substring(0, 8))
    $cleanup = $true
}
$tmpDir = Join-Path $Out 'tmp'
$env:TEMP = $tmpDir
$env:TMP = $tmpDir
$env:INCLUDE = ''
$env:LIB = ''
New-Item -ItemType Directory -Force $Out, $tmpDir | Out-Null

if (-not $DualKmdSource) {
    $DualKmdSource = Join-Path $repo 'driver\kmd\phoenix_dcn314_dual_kmd.c'
} else {
    $DualKmdSource = (Resolve-Path -LiteralPath $DualKmdSource).Path
}
if (-not $DualSource) {
    $DualSource = Join-Path $repo 'driver\kmd\phoenix_dcn314_dual.c'
} else {
    $DualSource = (Resolve-Path -LiteralPath $DualSource).Path
}
if ($DualHeaderDir) {
    $DualHeaderDir = (Resolve-Path -LiteralPath $DualHeaderDir).Path
}
if (-not $DcnSource) {
    $DcnSource = Join-Path $repo 'driver\kmd\phoenix_dcn314.c'
} else {
    $DcnSource = (Resolve-Path -LiteralPath $DcnSource).Path
}
if (-not (Test-Path -LiteralPath $DualKmdSource)) { throw "DualKmdSource not found: $DualKmdSource" }
if (-not (Test-Path -LiteralPath $DualSource)) { throw "DualSource not found: $DualSource" }
if (-not (Test-Path -LiteralPath $DcnSource)) { throw "DcnSource not found: $DcnSource" }

. "$PSScriptRoot\host_native.ps1"

$summaryPattern = '^phoenix_dual_kmd_test: (?<checks>\d+) checks, (?<failures>\d+) failures$'

try {
    if (-not $PhoenixLib) {
        $libOut = Join-Path $Out 'phx-lib'
        $libPath = Join-Path $libOut 'nagi_phoenix.lib'
        & python -I -B "$repo\driver\phoenix\tools\build_phoenix_lib.py" --root "$Root" --out "$libOut"
        if ($LASTEXITCODE -ne 0) { throw 'build_phoenix_lib.py failed' }
    } else {
        $libPath = (Resolve-Path -LiteralPath $PhoenixLib).Path
    }
    if (-not (Test-Path -LiteralPath $libPath)) { throw "nagi_phoenix.lib not found at $libPath" }

    # Place a verbatim copy of phoenix_dcn314_dual_kmd.c beside empty shim headers
    # for bc250kmd.h, phoenix_kmd.h, and phoenix_dcn314.h so the real source file
    # compiles unmodified in the test translation unit without WDK <ntifs.h>.
    $shimDir = Join-Path $Out 'shim'
    New-Item -ItemType Directory -Force $shimDir | Out-Null
    [IO.File]::Copy($DualKmdSource, (Join-Path $shimDir 'phoenix_dcn314_dual_kmd.c'), $true)
    if ($IgnoreBindStatus) {
        $shimCopy = Join-Path $shimDir 'phoenix_dcn314_dual_kmd.c'
        $dualText = [IO.File]::ReadAllText($shimCopy)
        $find = "            status = WddmOtgBindStoppedChecked(Device, 1u, Args->TargetId, Args->SourceId, &boundHere);`n            if (NT_SUCCESS(status)) {`n                status = WddmOtgSetRunningChecked(Device, 1u, TRUE, NULL);`n            }"
        $with = "            (void)WddmOtgBindStoppedChecked(Device, 1u, Args->TargetId, Args->SourceId, &boundHere);`n            status = WddmOtgSetRunningChecked(Device, 1u, TRUE, NULL);"
        if (([regex]::Matches($dualText, [regex]::Escape($find))).Count -ne 1) {
            throw 'negative control (IgnoreBindStatus): expected exactly one match in PhxDualKmdPublishPipe1Locked'
        }
        [IO.File]::WriteAllText($shimCopy, $dualText.Replace($find, $with))
    }
    foreach ($hdr in @('bc250kmd.h', 'phoenix_kmd.h', 'phoenix_dcn314.h')) {
        [IO.File]::WriteAllText((Join-Path $shimDir $hdr), "/* Host shim provided by phoenix_dual_kmd_test.c */`n")
    }

    # Extract the real VSync state machine verbatim from phoenix_dcn314.c so
    # all multi-path and Pipe 1 publish/teardown tests execute real VSync code.
    $dcnText = Get-Content -Raw -LiteralPath $DcnSource
    $dualKmdText = Get-Content -Raw -LiteralPath $DualKmdSource
    $vsyncInc = @()
    if ($dcnText -match '\bOsVsyncWanted\b') {
        $vsyncInc += '#define PHX_TEST_HAS_OS_VSYNC_WANTED 1'
    }
    if ($dualKmdText -match 'PhoenixDcn314ApplyExternalPowerState') {
        $vsyncInc += '#define PHX_TEST_HAS_EXT_POWER_STEP 1'
    }
    $vsyncStruct = [regex]::Matches($dcnText, '(?ms)^typedef struct _PHX_DCN_VSYNC_CHANGE \{.*?^\} PHX_DCN_VSYNC_CHANGE;')
    if ($vsyncStruct.Count -ne 1) { throw 'Expected one definition of PHX_DCN_VSYNC_CHANGE' }
    $vsyncInc += $vsyncStruct[0].Value
    foreach ($fn in 'SaveMonitorVsync', 'Target0CloneRunning', 'VsyncOtgDpmsOff',
                    'VsyncWantOtg', 'VsyncResolveTarget', 'VsyncProgramOne',
                    'VsyncPublishArmed', 'VsyncHandleError',
                    'VsyncPrepareSynchronized', 'VsyncEnableSynchronized', 'ChangeVsync') {
        $m = [regex]::Matches($dcnText, "(?ms)^static (?:NTSTATUS|void|BOOLEAN|int)\r?\nPhxDcn$fn\([^;{}]*\)\r?\n\{.*?^\}")
        if ($m.Count -eq 1) {
            $vsyncInc += $m[0].Value
        } elseif ($fn -eq 'SaveMonitorVsync') {
            continue
        } elseif ($ExpectRed -and ($fn -eq 'VsyncPrepareSynchronized' -or $fn -eq 'VsyncOtgDpmsOff')) {
            continue
        } else {
            throw "Expected one definition of PhxDcn$fn in $DcnSource"
        }
    }
    $mEn = [regex]::Matches($dcnText, '(?ms)^NTSTATUS\r?\nPhoenixDcn314VsyncEnable\([^;{}]*\)\r?\n\{.*?^\}')
    if ($mEn.Count -ne 1) { throw "Expected one definition of PhoenixDcn314VsyncEnable in $DcnSource" }
    $vsyncInc += $mEn[0].Value
    $mRec = [regex]::Matches($dcnText, '(?ms)^NTSTATUS\r?\nPhoenixDcn314VsyncReconcile\([^;{}]*\)\r?\n\{.*?^\}')
    if ($mRec.Count -eq 1) {
        $vsyncInc += '#define PHX_TEST_HAS_VSYNC_RECONCILE 1'
        $vsyncInc += $mRec[0].Value
    } elseif (-not $ExpectRed) {
        throw "Expected one definition of PhoenixDcn314VsyncReconcile in $DcnSource"
    }
    # The ISR itself, so the handled/DPC answer of the DCN 3.1.4 path is the production code under test.
    $mIsr = [regex]::Matches($dcnText, '(?ms)^BOOLEAN\r?\nPhoenixDcn314VsyncInterrupt\([^;{}]*\)\r?\n\{.*?^\}')
    if ($mIsr.Count -ne 1) { throw "Expected one definition of PhoenixDcn314VsyncInterrupt in $DcnSource" }
    if ($DropIsrDpcSplit) {
        $find = "        anyAck = TRUE;`n        if (Bc250OtgAckIsr(&Device->Otg[k])) {`n            queueDpc = TRUE;"
        $with = "        if (Bc250OtgAckIsr(&Device->Otg[k])) {`n            anyAck = TRUE;`n            queueDpc = TRUE;"
        if (([regex]::Matches($mIsr[0].Value, [regex]::Escape($find))).Count -ne 1) {
            throw 'negative control (DropIsrDpcSplit): expected exactly one match in PhoenixDcn314VsyncInterrupt'
        }
        $vsyncInc += $mIsr[0].Value.Replace($find, $with)
    } else {
        $vsyncInc += $mIsr[0].Value
    }
    [IO.File]::WriteAllLines((Join-Path $shimDir 'phoenix_dcn314_vsync_actual.inc'), [string[]]$vsyncInc)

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
        "$PSScriptRoot\phoenix_dual_kmd_test.c",
        $DualSource,
        "$repo\driver\kmd\phoenix_dcn314_dp.c",
        "$repo\driver\kmd\dpaux.c",
        "$repo\driver\kmd\display_io.c",
        "$repo\driver\kmd\edid.c",
        "$repo\driver\kmd\dcn_translate.c"
    )

    function Get-IncArgs([switch]$ClangSysInc, [switch]$IncludeShim) {
        $list = @()
        if ($IncludeShim) {
            $list += "/I$shimDir"
        }
        if ($DualHeaderDir) {
            $list += "/I$DualHeaderDir"
        }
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

    $extraDefs = @()
    if ($ExpectRed) {
        $extraDefs += '/DPHX_TEST_EXPECT_RED'
    }

    # 1. Build & run under MSVC cl.exe (/TC /std:c11 /W4 /WX /Zp8 /MT)
    $msvcDir = Join-Path $Out 'msvc'
    New-Item -ItemType Directory -Force $msvcDir | Out-Null
    $msvcObjs = @()
    foreach ($src in $sources) {
        $isTest = ($src -eq "$PSScriptRoot\phoenix_dual_kmd_test.c")
        $inc = Get-IncArgs -IncludeShim:$isTest
        $obj = Join-Path $msvcDir ([IO.Path]::GetFileNameWithoutExtension($src) + '.obj')
        $mOut = & (Join-Path $bin 'cl.exe') /nologo /c /TC /std:c11 /W4 /WX /wd4201 /wd4127 /O2 /Zp8 /MT `
            /D_CRT_SECURE_NO_WARNINGS /D_AMD64_ /DAMDGPU_WDDM_LAB_FLAVOUR /DAMDGPU_WDDM_PHOENIX_KMD `
            @extraDefs @inc "/Fo$obj" $src 2>&1
        if ($LASTEXITCODE -ne 0) {
            Write-Host ($mOut -join "`n")
            throw "MSVC compile failed ($src)"
        }
        $msvcObjs += $obj
    }
    $msvcExe = Join-Path $msvcDir 'phoenix_dual_kmd_msvc.exe'
    $mlOut = & (Join-Path $bin 'link.exe') /nologo /SUBSYSTEM:CONSOLE /MACHINE:X64 `
        "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" `
        "/OUT:$msvcExe" @msvcObjs $libPath 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host ($mlOut -join "`n")
        throw 'MSVC link failed (phoenix_dual_kmd_msvc.exe)'
    }
    $msvcRes = Invoke-HostTest -Exe $msvcExe -Log (Join-Path $msvcDir 'phoenix_dual_kmd_msvc.log') -Summary $summaryPattern -TimeoutSeconds 60

    # 2. Build & run under clang-cl (/TC /std:c11 /W4 /WX /clang:-Wall /clang:-Wextra /Zp8 /MT)
    $clangDir = Join-Path $Out 'clang'
    New-Item -ItemType Directory -Force $clangDir | Out-Null
    $clangObjs = @()
    foreach ($src in $sources) {
        $isTest = ($src -eq "$PSScriptRoot\phoenix_dual_kmd_test.c")
        $inc = Get-IncArgs -ClangSysInc -IncludeShim:$isTest
        $obj = Join-Path $clangDir ([IO.Path]::GetFileNameWithoutExtension($src) + '.obj')
        $cOut = & $clang /nologo /c /TC /std:c11 /W4 /WX /clang:-Wall /clang:-Wextra /clang:-Wno-unused-function `
            /wd4201 /wd4127 /O2 /Zp8 /MT /D_CRT_SECURE_NO_WARNINGS /D_AMD64_ `
            /DAMDGPU_WDDM_LAB_FLAVOUR /DAMDGPU_WDDM_PHOENIX_KMD @extraDefs @inc "/Fo$obj" $src 2>&1
        if ($LASTEXITCODE -ne 0) {
            Write-Host ($cOut -join "`n")
            throw "clang-cl compile failed ($src)"
        }
        $clangObjs += $obj
    }
    $clangExe = Join-Path $clangDir 'phoenix_dual_kmd_clang.exe'
    $clOut = & (Join-Path $bin 'link.exe') /nologo /SUBSYSTEM:CONSOLE /MACHINE:X64 `
        "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" `
        "/OUT:$clangExe" @clangObjs $libPath 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host ($clOut -join "`n")
        throw 'clang-cl link failed (phoenix_dual_kmd_clang.exe)'
    }
    $clangRes = Invoke-HostTest -Exe $clangExe -Log (Join-Path $clangDir 'phoenix_dual_kmd_clang.log') -Summary $summaryPattern -TimeoutSeconds 60

    if ($ExpectRed) {
        if ($msvcRes.Code -ne 1 -or $msvcRes.Failures -le 0 -or $msvcRes.Checks -le 0) {
            throw "MSVC RED run did not fail as expected: code=$($msvcRes.Code), checks=$($msvcRes.Checks), failures=$($msvcRes.Failures)"
        }
        if ($clangRes.Code -ne 1 -or $clangRes.Failures -ne $msvcRes.Failures -or $clangRes.Checks -ne $msvcRes.Checks) {
            throw "clang-cl RED run mismatch: code=$($clangRes.Code), checks=$($clangRes.Checks), failures=$($clangRes.Failures)"
        }
        Write-Host "RED VERIFIED (MSVC + clang-cl): $($msvcRes.Checks) checks, $($msvcRes.Failures) failures"
    } else {
        if ($msvcRes.Code -ne 0 -or $msvcRes.Failures -ne 0 -or $msvcRes.Checks -le 0) {
            throw "MSVC run failed: code=$($msvcRes.Code), checks=$($msvcRes.Checks), failures=$($msvcRes.Failures)"
        }
        if ($clangRes.Code -ne 0 -or $clangRes.Failures -ne 0 -or $clangRes.Checks -ne $msvcRes.Checks) {
            throw "clang-cl run failed: code=$($clangRes.Code), checks=$($clangRes.Checks), failures=$($clangRes.Failures)"
        }
        Write-Host "MSVC + clang-cl PASS: $($msvcRes.Checks) checks, 0 failures"
    }
} finally {
    if ($cleanup -and (Test-Path -LiteralPath $Out)) {
        Remove-Item -Recurse -Force -LiteralPath $Out -ErrorAction SilentlyContinue
    }
}
