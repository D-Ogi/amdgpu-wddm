# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\phoenix-preempt-atomicity",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [ValidateSet('', 'DropUnreportedBusyCheck', 'SkipKickOnZero', 'SkipReportAgainOnActive', 'EarlyReturnOnNullPagingState', 'DropFrozenBusyCheck')]
    [string]$Mutation = ''
)
# Spliced production host control for Phoenix M7 0x119 preemption-vs-completion
# atomicity across driver/kmd/phoenix_paging.c, driver/kmd/wddm.c,
# driver/kmd/phoenix_kmd.c, and driver/kmd/phoenix_irq_bridge.h.
# Verifies static source-contract invariants, compiles and executes spliced
# production functions under BOTH MSVC cl.exe and clang-cl
# (/W4 /WX /clang:-Wall /clang:-Wextra), plus 5 independent single-site
# negative controls via host_native.ps1.
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$tmpDir = Join-Path $Out 'tmp'
$env:TEMP = $tmpDir
$env:TMP = $tmpDir
$env:INCLUDE = ''
$env:LIB = ''
New-Item -ItemType Directory -Force $Out, $tmpDir | Out-Null

. "$PSScriptRoot\host_native.ps1"

$summaryPattern = '^phoenix_preempt_atomicity_test: (?<checks>\d+) checks, (?<failures>\d+) failures$'

function Edit-Count([string]$text, [string]$old, [string]$new, [int]$expected, [string]$label) {
    $hits = ([regex]::Matches($text, [regex]::Escape($old))).Count
    if ($hits -ne $expected) { throw "negative control ($label): expected $expected match(es), got $hits" }
    return $text.Replace($old, $new)
}

function SliceBetween([string]$text, [string]$startMarker, [string]$endMarker, [string]$label) {
    $a = $text.IndexOf($startMarker, [StringComparison]::Ordinal)
    if ($a -lt 0) { throw "slice start marker not found ($label): $startMarker" }
    $b = $text.IndexOf($endMarker, $a + $startMarker.Length, [StringComparison]::Ordinal)
    if ($b -lt 0) { throw "slice end marker not found ($label): $endMarker" }
    return $text.Substring($a, $b - $a)
}

$pagingSrc = (Get-Content "$repo\driver\kmd\phoenix_paging.c" -Raw).Replace("`r`n", "`n")
$wddmSrc   = (Get-Content "$repo\driver\kmd\wddm.c" -Raw).Replace("`r`n", "`n")
$kmdSrc    = (Get-Content "$repo\driver\kmd\phoenix_kmd.c" -Raw).Replace("`r`n", "`n")

# Test 5: Static source-contract checks (only on positive run).
if (-not $Mutation) {
    # 5.1 PhoenixKmdNodeBusy acquires QueueLock BEFORE BridgeLock.
    $nodeBusyFn = SliceBetween $pagingSrc "BOOLEAN`nPhoenixKmdNodeBusy(" "BOOLEAN`nPhoenixKmdTryFreezeForReset(" 'static-node-busy'
    $qLockPos = $nodeBusyFn.IndexOf('KeAcquireSpinLock(&pg->QueueLock', [StringComparison]::Ordinal)
    $bLockPos = $nodeBusyFn.IndexOf('KeAcquireSpinLock(&state->BridgeLock', [StringComparison]::Ordinal)
    if ($qLockPos -lt 0 -or $bLockPos -lt 0 -or $qLockPos -ge $bLockPos) {
        throw "phoenix_paging.c: PhoenixKmdNodeBusy must check QueueLock before BridgeLock (q=$qLockPos b=$bLockPos)"
    }

    # 5.2 PhoenixPagingWorkerThread calls WddmKickPhoenixPendingReports when WorkerBusy = FALSE.
    $workerFn = SliceBetween $pagingSrc 'PhoenixPagingWorkerThread(' '/* ---- BuildPagingBuffer Record Emitters' 'static-worker-thread'
    $wbFalsePos = $workerFn.IndexOf('pg->WorkerBusy = FALSE;', [StringComparison]::Ordinal)
    $kickPos = $workerFn.IndexOf('WddmKickPhoenixPendingReports(pg->Device, 1u << BC250_PHX_NODE_PAGING);', [StringComparison]::Ordinal)
    if ($wbFalsePos -lt 0 -or $kickPos -lt 0 -or $kickPos -lt $wbFalsePos) {
        throw 'phoenix_paging.c: PhoenixPagingWorkerThread must call WddmKickPhoenixPendingReports on WorkerBusy = FALSE'
    }

    # 5.3 WddmPhoenixResetCommit (!valid and Stopping) and WddmPhoenixResetAbort set RefusalPending[NodeOrdinal] = TRUE,
    # and WddmPhoenixResetAbort unfreezes BridgeResetFrozen atomically under wddm->Lock -> BridgeLock.
    $resetCommitFn = SliceBetween $wddmSrc 'BOOLEAN WddmPhoenixResetCommit(' 'void WddmPhoenixResetAbort(' 'static-reset-commit'
    $stoppingBlock = SliceBetween $resetCommitFn '    if (wddm->Stopping) {' '    reportedKnown =' 'static-reset-commit-stopping'
    if (-not $stoppingBlock.Contains('wddm->RefusalPending[NodeOrdinal] = TRUE;')) {
        throw 'wddm.c: WddmPhoenixResetCommit (Stopping) must set wddm->RefusalPending[NodeOrdinal] = TRUE'
    }
    $invalidBlock = SliceBetween $resetCommitFn '    if (!valid) {' '    wddm->WatchdogFaulted[NodeOrdinal] = FALSE;' 'static-reset-commit-invalid'
    if (-not $invalidBlock.Contains('wddm->RefusalPending[NodeOrdinal] = TRUE;')) {
        throw 'wddm.c: WddmPhoenixResetCommit (!valid) must set wddm->RefusalPending[NodeOrdinal] = TRUE'
    }
    $resetAbortFn = SliceBetween $wddmSrc 'void WddmPhoenixResetAbort(' 'static DXGKDDI_RESETENGINE Bc250WddmResetEngine;' 'static-reset-abort'
    foreach ($req in @(
        'wddm->RefusalPending[NodeOrdinal] = TRUE;',
        'PhoenixKmdUnfreezeReset(Device, (ULONG)NodeOrdinal);'
    )) {
        if (-not $resetAbortFn.Contains($req)) {
            throw "wddm.c: WddmPhoenixResetAbort missing required contract line: $req"
        }
    }

    # 5.4 WddmPhoenixResetBegin atomically checks UnreportedCompletions and freezes via PhoenixKmdTryFreezeForReset.
    $resetBeginFn = SliceBetween $wddmSrc 'BOOLEAN WddmPhoenixResetBegin(' 'BOOLEAN WddmPhoenixResetCommit(' 'static-reset-begin'
    foreach ($req in @(
        'if (!PhoenixKmdTryFreezeForReset(Device, (ULONG)NodeOrdinal)) {',
        'reasons |= BC250_HANG_ADMISSION_COMPLETION_PENDING;',
        'PhoenixKmdUnfreezeReset(Device, (ULONG)NodeOrdinal);'
    )) {
        if (-not $resetBeginFn.Contains($req)) {
            throw "wddm.c: WddmPhoenixResetBegin missing required contract line: $req"
        }
    }

    # 5.5 PhoenixKmdDpc skips BridgeResetFrozen in both initial drain and MORE_DATA continuation loop.
    $dpcFn = SliceBetween $kmdSrc 'void PhoenixKmdDpc(' 'static __declspec(noinline) void' 'static-phoenix-dpc'
    foreach ($nodeIdx in 0..2) {
        $pat = "bridges[$nodeIdx] = state->BridgeResetFrozen[$nodeIdx] ? NULL : &state->NodeBridges[$nodeIdx];"
        $hits = ([regex]::Matches($dpcFn, [regex]::Escape($pat))).Count
        if ($hits -lt 2) {
            throw "phoenix_kmd.c: PhoenixKmdDpc must skip BridgeResetFrozen[$nodeIdx] in both initial and drain loops (found $hits)"
        }
    }
    if (-not $dpcFn.Contains('!state->BridgeResetFrozen[nodeIdx]')) {
        throw 'phoenix_kmd.c: PhoenixKmdDpc missing !state->BridgeResetFrozen[nodeIdx] deferred-fence guard'
    }
}

function Generate-ActualInc([string]$mutName, [string]$stageDir) {
    New-Item -ItemType Directory -Force $stageDir | Out-Null
    $pg = $pagingSrc
    $w  = $wddmSrc

    switch ($mutName) {
        '' { }
        'DropUnreportedBusyCheck' {
            $old = "            state->UnreportedCompletions[NodeOrdinal] != 0u ||`n"
            $new = "            0 || /* mutated: DropUnreportedBusyCheck */`n"
            $pg = Edit-Count $pg $old $new 1 $mutName
        }
        'SkipKickOnZero' {
            $old = "            if (State->UnreportedCompletions[node] == 0u) {`n                zeroMask |= (1u << node);`n            }`n        }`n    }`n    KeReleaseSpinLock(&State->BridgeLock, oldIrql);`n`n    if (zeroMask != 0u && Device != NULL) {`n        WddmKickPhoenixPendingReports(Device, zeroMask);`n    }"
            $new = "            if (State->UnreportedCompletions[node] == 0u) {`n                zeroMask |= (1u << node);`n            }`n        }`n    }`n    KeReleaseSpinLock(&State->BridgeLock, oldIrql);`n`n    (void)zeroMask;`n    (void)Device;"
            $pg = Edit-Count $pg $old $new 1 $mutName
        }
        'SkipReportAgainOnActive' {
            $old = "        if (kick) {`n            if (wddm->ReportActive) {`n                wddm->ReportAgain = TRUE;`n            }`n            KeInsertQueueDpc(&wddm->ReportDpc, NULL, NULL);`n        }"
            $new = "        if (kick) {`n            KeInsertQueueDpc(&wddm->ReportDpc, NULL, NULL);`n        }"
            $w = Edit-Count $w $old $new 1 $mutName
        }
        'EarlyReturnOnNullPagingState' {
            $old = "    pg = (PHOENIX_PAGING_STATE *)InterlockedCompareExchangePointer(&state->PagingState, NULL, NULL);`n`n    if (NodeOrdinal == BC250_PHX_NODE_PAGING && pg != NULL) {"
            $new = "    pg = (PHOENIX_PAGING_STATE *)InterlockedCompareExchangePointer(&state->PagingState, NULL, NULL);`n    if (pg == NULL) { return FALSE; }`n`n    if (NodeOrdinal == BC250_PHX_NODE_PAGING && pg != NULL) {"
            $pg = Edit-Count $pg $old $new 1 $mutName
        }
        'DropFrozenBusyCheck' {
            $old = "            state->UnreportedCompletions[NodeOrdinal] != 0u ||`n            state->BridgeResetFrozen[NodeOrdinal])"
            $new = "            state->UnreportedCompletions[NodeOrdinal] != 0u)"
            $pg = Edit-Count $pg $old $new 1 $mutName
        }
        default { throw "unknown mutation: $mutName" }
    }

    $kmdStateFn  = SliceBetween $pg "static PHOENIX_KMD_STATE *`nPhoenixPagingKmdState(" "static PHOENIX_PAGING_STATE *`nPhoenixPagingStateOf(" 'kmd-state-helper'
    $holdRelFns  = SliceBetween $pg "void`nPhoenixBridgeHoldCompletionsLocked(" "static void`nPhoenixPagingReportBatch(" 'hold-release-fns'
    $busyUnrep   = SliceBetween $pg "BOOLEAN`nPhoenixKmdNodeBusy(" '/* ---- VMID Pool Management' 'busy-unreported-fns'
    $kickFn      = SliceBetween $w  'void WddmKickPhoenixPendingReports(_Inout_ BC250_DEVICE *Device, ULONG NodeMask)' '#endif' 'kick-pending-reports'

    $inc = @"
/* Generated from driver/kmd/phoenix_paging.c and driver/kmd/wddm.c by run_phoenix_preempt_atomicity.ps1 */
$kmdStateFn

$kickFn

$holdRelFns

$busyUnrep
"@
    [IO.File]::WriteAllText((Join-Path $stageDir 'phoenix_preempt_atomicity_actual.inc'), $inc)
}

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

function Get-IncArgs([string]$stageDir, [switch]$ClangSysInc) {
    $sysFlag = if ($ClangSysInc) { '/imsvc' } else { '/I' }
    return @(
        "/I$stageDir",
        "/I$repo\driver\kmd",
        "/I$repo\driver\phoenix\include",
        "/I$repo\driver\contract",
        "/I$repo\driver\contract\third_party",
        "/I$repo\driver\contract\uapi-shim",
        "$sysFlag$($msvc.FullName)\include",
        "$sysFlag$sdk\Include\$KitVersion\ucrt",
        "$sysFlag$sdk\Include\$KitVersion\um",
        "$sysFlag$sdk\Include\$KitVersion\shared"
    )
}

function Build-Msvc([string]$workDir, [string]$exeName) {
    $inc = Get-IncArgs $workDir
    $exe = Join-Path $workDir $exeName
    $outTxt = & (Join-Path $bin 'cl.exe') /nologo /TC /W4 /WX /wd4201 /wd4127 /O2 /Zp8 /MT /D_CRT_SECURE_NO_WARNINGS @inc `
        "/Fo$workDir\" "/Fe$exe" "$PSScriptRoot\phoenix_preempt_atomicity_test.c" `
        /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host ($outTxt -join "`n")
        throw "MSVC build failed ($exeName)"
    }
    return $exe
}

function Build-Clang([string]$workDir, [string]$exeName) {
    $inc = Get-IncArgs $workDir -ClangSysInc
    $exe = Join-Path $workDir $exeName
    $obj = Join-Path $workDir 'phoenix_preempt_atomicity_test.obj'
    $cOut = & $clang /nologo /c /TC /W4 /WX /clang:-Wall /clang:-Wextra /wd4201 /wd4127 /O2 /Zp8 /MT /D_CRT_SECURE_NO_WARNINGS @inc `
        "/Fo$obj" "$PSScriptRoot\phoenix_preempt_atomicity_test.c" 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host ($cOut -join "`n")
        throw "clang-cl compile failed ($exeName)"
    }
    $lOut = & (Join-Path $bin 'link.exe') /nologo /SUBSYSTEM:CONSOLE /MACHINE:X64 `
        "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" `
        "/OUT:$exe" $obj 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host ($lOut -join "`n")
        throw "clang-cl link failed ($exeName)"
    }
    return $exe
}

if ($Mutation) {
    $mutDir = Join-Path $Out ("neg-$Mutation")
    Generate-ActualInc $Mutation $mutDir
    $mutExe = Build-Msvc $mutDir "phoenix_preempt_atomicity_neg_$Mutation.exe"
    Exit-NativeTest $mutExe
}

$msvcDir = Join-Path $Out 'msvc'
Generate-ActualInc '' $msvcDir
$msvcExe = Build-Msvc $msvcDir 'phoenix_preempt_atomicity_msvc.exe'
$msvcRes = Invoke-HostTest -Exe $msvcExe -Log (Join-Path $msvcDir 'phoenix_preempt_atomicity_msvc.log') -Summary $summaryPattern -TimeoutSeconds 60
if ($msvcRes.Code -ne 0 -or $msvcRes.Failures -ne 0 -or $msvcRes.Checks -le 0) {
    throw "MSVC positive run failed: code=$($msvcRes.Code), checks=$($msvcRes.Checks), failures=$($msvcRes.Failures)"
}

$clangDir = Join-Path $Out 'clang'
Generate-ActualInc '' $clangDir
$clangExe = Build-Clang $clangDir 'phoenix_preempt_atomicity_clang.exe'
$clangRes = Invoke-HostTest -Exe $clangExe -Log (Join-Path $clangDir 'phoenix_preempt_atomicity_clang.log') -Summary $summaryPattern -TimeoutSeconds 60
if ($clangRes.Code -ne 0 -or $clangRes.Failures -ne 0 -or $clangRes.Checks -ne $msvcRes.Checks) {
    throw "clang-cl positive run failed: code=$($clangRes.Code), checks=$($clangRes.Checks), failures=$($clangRes.Failures)"
}

$allMutations = @(
    'DropUnreportedBusyCheck',
    'SkipKickOnZero',
    'SkipReportAgainOnActive',
    'EarlyReturnOnNullPagingState',
    'DropFrozenBusyCheck'
)
foreach ($m in $allMutations) {
    $mutDir = Join-Path $Out ("neg-$m")
    Generate-ActualInc $m $mutDir
    $mutExe = Build-Msvc $mutDir "phoenix_preempt_atomicity_neg_$m.exe"
    $nres = Invoke-HostTest -Exe $mutExe -Log (Join-Path $mutDir "phoenix_preempt_atomicity_neg_$m.log") -Summary $summaryPattern -TimeoutSeconds 60
    if ($nres.Code -ne 1 -or $nres.Failures -le 0) {
        throw "NEGATIVE CONTROL FAILED ($m): code=$($nres.Code), failures=$($nres.Failures)"
    }
    Write-Host "[NEG-CTRL PASS] $m -> caught ($($nres.Failures) failure(s), exit 1)"
}

Write-Host "phoenix_preempt_atomicity: MSVC ($($msvcRes.Checks)/0) + clang-cl ($($clangRes.Checks)/0) + $($allMutations.Count)/$($allMutations.Count) negative controls PASS"
exit 0
