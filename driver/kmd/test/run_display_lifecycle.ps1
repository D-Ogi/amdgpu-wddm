# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host test for driver/kmd/display_lifecycle.h and real extracted KMD stop, POST handover, zero-MMIO fence, VSync,
# cursor, and fresh-start reset routines. Compiles and runs under both MSVC (/TC /W4 /WX) and clang-cl
# (/TC /std:c11 /W4 /WX), and supports eight negative mutation controls (-HardcodeChildUid, -DropZeroMmioFence,
# -Otg0OnlyVsync, -Pipe0OnlyQuiet, -SkipLifecycleReset, -ForeignPostUid, -DpmsIgnoresSibling,
# -ResumeIgnoresVisibleMask, or -Mutation all).
#
#   pwsh -NoProfile -File driver\kmd\test\run_display_lifecycle.ps1 -Root P:\BC-250 -Out <dir>
#   pwsh -NoProfile -File driver\kmd\test\run_display_lifecycle.ps1 -Root P:\BC-250 -Out <dir> -Mutation all
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = '',
    [ValidateSet('', 'all', 'hardcode-child-uid', 'drop-zero-mmio-fence', 'otg0-only-vsync', 'pipe0-only-quiet', 'skip-lifecycle-reset', 'foreign-post-uid', 'dpms-ignores-sibling', 'resume-ignores-visible-mask')]
    [string]$Mutation = '',
    [switch]$HardcodeChildUid,
    [switch]$DropZeroMmioFence,
    [switch]$Otg0OnlyVsync,
    [switch]$Pipe0OnlyQuiet,
    [switch]$SkipLifecycleReset,
    [switch]$ForeignPostUid,
    [switch]$DpmsIgnoresSibling,
    [switch]$ResumeIgnoresVisibleMask
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$kmd = Join-Path $repo 'driver\kmd'
if (-not $Out) { $Out = Join-Path $Root 'scratch\build\display-lifecycle' }
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = [IO.Path]::GetFullPath($Out)
$env:TEMP = $Out; $env:TMP = $Out

function Extract-Func([string]$File, [string]$Sig) {
    $src = (Get-Content -LiteralPath $File -Raw).Replace("`r`n", "`n")
    $start = $src.IndexOf($Sig)
    if ($start -lt 0) { throw "Function signature not found in ${File}: $Sig" }
    $end = $src.IndexOf("`n}`n", $start)
    if ($end -lt 0) { throw "Function closing brace not found in ${File}: $Sig" }
    return $src.Substring($start, ($end + 3) - $start)
}

function Extract-Struct([string]$File, [string]$StartMarker, [string]$EndMarker) {
    $src = (Get-Content -LiteralPath $File -Raw).Replace("`r`n", "`n")
    $a = $src.IndexOf($StartMarker)
    if ($a -lt 0) { throw "Start marker not found in ${File}: $StartMarker" }
    $b = $src.IndexOf($EndMarker, $a)
    if ($b -lt 0) { throw "End marker not found in ${File}: $EndMarker" }
    return $src.Substring($a, ($b + $EndMarker.Length) - $a)
}

# Verify Phoenix shutdown StopDone invariant in driver/kmd/pnp.c on positive runs.
if (-not $Mutation -and -not ($HardcodeChildUid -or $DropZeroMmioFence -or $Otg0OnlyVsync -or $Pipe0OnlyQuiet -or $SkipLifecycleReset -or $ForeignPostUid -or $DpmsIgnoresSibling -or $ResumeIgnoresVisibleMask)) {
    $pnpSrc = (Get-Content -LiteralPath (Join-Path $kmd 'pnp.c') -Raw).Replace("`r`n", "`n")
    $phxStopAnchor = "(void)PhoenixKmdStop(Device);`n    Device->SystemDisplayReady = FALSE;`n    Device->StopDone = TRUE;"
    if (-not $pnpSrc.Contains($phxStopAnchor)) {
        throw 'pnp.c Phoenix live-WDDM shutdown path must set StopDone = TRUE after PhoenixKmdStop'
    }
}

$kmdParts = @(
    (Extract-Struct (Join-Path $kmd 'dcn.c') 'typedef struct _BC250_DCN_VSYNC_CHANGE {' '} BC250_DCN_VSYNC_CHANGE;'),
    (Extract-Func (Join-Path $kmd 'dcn.c') 'static ULONG DcnVsyncAckValue('),
    (Extract-Func (Join-Path $kmd 'dcn.c') 'static BOOLEAN DcnVsyncEnableSynchronized('),
    (Extract-Func (Join-Path $kmd 'dcn.c') 'void DcnLinkSurfaceAdopt('),
    (Extract-Func (Join-Path $kmd 'dcn.c') 'NTSTATUS DcnRestorePostDisplaySerialized('),
    (Extract-Func (Join-Path $kmd 'dcn_cursor.c') 'void DcnCursorOffQuiet('),
    (Extract-Func (Join-Path $kmd 'display.c') 'void DisplayLifecycleStartReset('),
    (Extract-Func (Join-Path $kmd 'display.c') 'static NTSTATUS SystemDisplayRestorePost(')
    (Extract-Func (Join-Path $kmd 'display.c') 'NTSTATUS Bc250SystemDisplayEnable(')
) -join "`n`n"

$template = (Get-Content -LiteralPath (Join-Path $PSScriptRoot 'display_lifecycle_test.c') -Raw).Replace("`r`n", "`n")
$actualSrc = $template.Replace('/* ACTUAL_KMD_SOURCE */', $kmdParts)
if ($actualSrc -eq $template) { throw 'ACTUAL_KMD_SOURCE marker not found in display_lifecycle_test.c' }

$mutations = [ordered]@{
    'hardcode-child-uid' = @{
        find = "    verifiedTarget = (Recorded != 0 && (Recorded->Flags & BC250_POST_TARGET_FLAG_VALID) != 0ul)`n        ? Recorded->TargetId`n        : Query->FallbackTargetId;"
        with = '    verifiedTarget = ((void)Recorded, (void)Query, BC250_DISPLAY_FIRST_UID);'
        why  = 'POST handover hardcodes target 0 instead of verified target 1'
    }
    'drop-zero-mmio-fence' = @{
        find = "    if (RetainedPowerPhase != BC250_POWER_ACTIVE ||`n        AccessLostFence != BC250_DISPLAY_FENCE_NONE ||`n        PhoenixHwAccessLost != 0)`n        return 1;"
        with = '    if (((void)RetainedPowerPhase, (void)AccessLostFence, (void)PhoenixHwAccessLost, 0)) return 1;'
        why  = 'zero-MMIO fence disabled in D3 / SUSPENDED_UNSAVED / access-lost'
    }
    'otg0-only-vsync' = @{
        find = '    unsigned long mask = (On != 0) ? (ActiveMask & limit) : ((ActiveMask | ArmedMask) & limit);'
        with = '    unsigned long mask = ((void)ActiveMask, (void)ArmedMask, (void)On, limit & 1ul);'
        why  = 'VSync mask touches OTG 0 only and leaves OTG 1 VSync armed'
    }
    'pipe0-only-quiet' = @{
        find = '    unsigned long mask = ActiveMask & limit;'
        with = '    unsigned long mask = ((void)ActiveMask, limit & 1ul);'
        why  = 'active pipe mask touches pipe 0 only and leaves pipe 1 VRR/cursor active'
    }
    'skip-lifecycle-reset' = @{
        find = "    Bc250PostTargetClear(&State->PostTarget);`n    State->AccessLostFence = BC250_DISPLAY_FENCE_NONE;`n    State->VsyncArmedMask = 0ul;"
        with = '    (void)State;'
        why  = 'fresh-start reset leaves stale PostTarget, AccessLostFence, and VsyncArmedMask'
    }
    'foreign-post-uid' = @{
        find = "    if (Children == 1u) return BC250_DISPLAY_FIRST_UID;`n    if (HardwareVerified != 0 && Bc250DisplayChildIndexForCount(Children, VerifiedTargetId) >= 0)`n        return VerifiedTargetId;"
        with = "    if (Children == 1u) return (VerifiedTargetId >= BC250_DISPLAY_FIRST_UID && VerifiedTargetId != BC250_DISPLAY_TARGET_UNINITIALIZED) ? VerifiedTargetId : BC250_DISPLAY_FIRST_UID;`n    if (((void)HardwareVerified, 1) && VerifiedTargetId >= BC250_DISPLAY_FIRST_UID)`n        return VerifiedTargetId;"
        why  = 'firmware POST trusts foreign previous-owner TargetId or guesses on multi-child without hardware proof'
    }
    'dpms-ignores-sibling' = @{
        find = '    unsigned long siblings = ActiveTargetMask & ~selfBit & ~TargetDpmsOffMask;'
        with = '    unsigned long siblings = ((void)ActiveTargetMask, (void)selfBit, (void)TargetDpmsOffMask, 0ul);'
        why  = 'target-0 DPMS ignores running sibling target and clears global VSync'
    }
    'resume-ignores-visible-mask' = @{
        find = '    if (State != 0 && State->TargetVisibleMask != 0ul) return 0;'
        with = '    if (((void)State, 0)) return 0;'
        why  = 'retained resume ignores non-zero multi-source TargetVisibleMask'
    }
}

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory | Sort-Object Name | Select-Object -Last 1
$cl = Join-Path $msvc.FullName 'bin\Hostx64\x64\cl.exe'
$clangCl = Join-Path $Root 'toolchain\llvm-23.1.4-win64\bin\clang-cl.exe'
if (-not (Test-Path -LiteralPath $clangCl)) { throw "clang-cl not found at $clangCl" }
$sdk = Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c\Include\10.0.26100.0'
$lib = Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
$env:INCLUDE = ''; $env:LIB = ''

. (Join-Path $PSScriptRoot 'host_native.ps1')

function Invoke-DisplayLifecycleBuild([string]$Dir, [string]$HeaderText, [bool]$RunClang) {
    $incDir = Join-Path $Dir 'inc'
    $msvcObj = Join-Path $Dir 'msvc-obj'
    New-Item -ItemType Directory -Force $Dir, $incDir, $msvcObj | Out-Null
    [IO.File]::WriteAllText((Join-Path $incDir 'display_lifecycle.h'), $HeaderText, [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText((Join-Path $Dir 'display_lifecycle_actual.c'), $actualSrc, [Text.UTF8Encoding]::new($false))

    & $cl /nologo /TC /W4 /WX /O2 /MT `
        "/I$incDir" "/I$kmd" "/I$repo\third_party\linux-amdgpu" `
        "/I$($msvc.FullName)\include" "/I$sdk\ucrt" "/I$sdk\shared" "/I$sdk\um" `
        "/Fo$msvcObj\" "/Fe$Dir\display_lifecycle_msvc.exe" `
        (Join-Path $Dir 'display_lifecycle_actual.c') `
        /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$lib\ucrt\x64" "/LIBPATH:$lib\um\x64" | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "MSVC compile failed ($Dir)" }

    $msvcOut = @(& "$Dir\display_lifecycle_msvc.exe")
    $msvcCode = $LASTEXITCODE
    if (-not $RunClang) {
        return @{ Code = $msvcCode; Output = ($msvcOut -join "`n") }
    }
    $msvcOut | Out-Host
    if ($msvcCode -ne 0) { return @{ Code = $msvcCode; Output = ($msvcOut -join "`n") } }

    $clangObj = Join-Path $Dir 'clang-obj'
    New-Item -ItemType Directory -Force $clangObj | Out-Null
    & $clangCl /nologo --target=x86_64-pc-windows-msvc -fuse-ld=lld /TC /std:c11 /W4 /WX /O2 /MT `
        "/I$incDir" "/I$kmd" "/I$repo\third_party\linux-amdgpu" `
        "/imsvc$($msvc.FullName)\include" "/imsvc$sdk\ucrt" "/imsvc$sdk\shared" "/imsvc$sdk\um" `
        "/Fo$clangObj\" "/Fe$Dir\display_lifecycle_clang.exe" `
        (Join-Path $Dir 'display_lifecycle_actual.c') `
        /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$lib\ucrt\x64" "/LIBPATH:$lib\um\x64" | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "clang-cl compile failed ($Dir)" }

    Invoke-NativeStep "$Dir\display_lifecycle_clang.exe"
    return @{ Code = $LASTEXITCODE; Output = '' }
}

$header = (Get-Content -LiteralPath (Join-Path $kmd 'display_lifecycle.h') -Raw).Replace("`r`n", "`n")

$switchMutations = @()
if ($HardcodeChildUid) { $switchMutations += 'hardcode-child-uid' }
if ($DropZeroMmioFence) { $switchMutations += 'drop-zero-mmio-fence' }
if ($Otg0OnlyVsync) { $switchMutations += 'otg0-only-vsync' }
if ($Pipe0OnlyQuiet) { $switchMutations += 'pipe0-only-quiet' }
if ($SkipLifecycleReset) { $switchMutations += 'skip-lifecycle-reset' }
if ($ForeignPostUid) { $switchMutations += 'foreign-post-uid' }
if ($DpmsIgnoresSibling) { $switchMutations += 'dpms-ignores-sibling' }
if ($ResumeIgnoresVisibleMask) { $switchMutations += 'resume-ignores-visible-mask' }

if (-not $Mutation -and $switchMutations.Count -eq 0) {
    $res = Invoke-DisplayLifecycleBuild (Join-Path $Out 'tree') $header $true
    exit $res.Code
}

if ($switchMutations.Count -gt 0 -and -not $Mutation) {
    $mutHeader = $header
    foreach ($name in $switchMutations) {
        $m = $mutations[$name]
        $cnt = ([regex]::Matches($mutHeader, [regex]::Escape($m.find))).Count
        if ($cnt -ne 1) { throw "mutation ${name}: anchor occurs $cnt times, expected 1" }
        $mutHeader = $mutHeader.Replace($m.find, $m.with)
    }
    $dir = Join-Path $Out ('switch-' + ($switchMutations -join '-'))
    $res = Invoke-DisplayLifecycleBuild $dir $mutHeader $false
    Write-Host 'test-start: display_lifecycle_msvc.exe'
    $res.Output | Out-Host
    Write-Host "test-end: display_lifecycle_msvc.exe exit $($res.Code)"
    exit $res.Code
}

$names = if ($Mutation -eq 'all') { @($mutations.Keys) } else { @($Mutation) }
$uncaught = @()
foreach ($name in $names) {
    $m = $mutations[$name]
    $cnt = ([regex]::Matches($header, [regex]::Escape($m.find))).Count
    if ($cnt -ne 1) { throw "mutation ${name}: anchor occurs $cnt times in display_lifecycle.h, expected 1" }
    $dir = Join-Path $Out "mutation-$name"
    $res = Invoke-DisplayLifecycleBuild $dir $header.Replace($m.find, $m.with) $false
    $caught = ($res.Code -ne 0) -and ($res.Output -match 'FAIL line')
    Write-Output ("mutation {0}: {1} ({2})" -f $name, $(if ($caught) { 'caught' } else { 'NOT CAUGHT' }), $m.why)
    if (-not $caught) { $uncaught += $name }
}
if ($uncaught.Count -gt 0) { throw "display_lifecycle mutations not caught: $($uncaught -join ', ')" }
Write-Output "display_lifecycle mutations: $($names.Count) caught"
exit 0
