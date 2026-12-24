# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host test of multi-adapter KMD lifecycle and per-adapter diagnostic isolation:
#   - driver/kmd/hang_lifecycle.h (refcounted multi-adapter hang detector)
#   - driver/kmd/fan.c (locked LIST_ENTRY unload list)
#   - driver/kmd/wddm.c (per-adapter WddmTraced counters)
#   - source invariants for entry.c, pnp.c, and zero residual per-adapter globals
#
#   pwsh -NoProfile -File driver\kmd\test\run_multigpu_lifecycle.ps1 -Root <workspace> -Out <dir> [-Mutation <name>]
param(
    [Parameter(Mandatory = $true)][string]$Root,
    [Parameter(Mandatory = $true)][string]$Out,
    [ValidateSet('none', 'hang-stop-early', 'hang-pause-leak', 'fan-single-slot', 'traced-shared-counter')]
    [string]$Mutation = 'none'
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path "$PSScriptRoot/../../..").Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$env:TEMP = $Out; $env:TMP = $Out

function Body([string]$File, [string[]]$Names) {
    $source = (Get-Content -Raw $File).Replace("`r`n", "`n")
    foreach ($name in $Names) {
        $found = [regex]::Matches($source, '(?m)^[A-Za-z][^\r\n;{}]*\b' + $name + '\([^;{}]*\)\s*\{')
        if ($found.Count -ne 1) { throw "$File has $($found.Count) definitions of $name" }
        $end = $found[0].Index + $found[0].Length; $level = 1
        while ($level -gt 0 -and $end -lt $source.Length) {
            if ($source[$end] -eq '{') { $level++ } elseif ($source[$end] -eq '}') { $level-- }
            $end++
        }
        if ($level) { throw "$name does not end" }
        $source.Substring($found[0].Index, $end - $found[0].Index)
    }
}

function SliceBetween([string]$Text, [string]$StartMarker, [string]$EndMarker) {
    $a = $Text.IndexOf($StartMarker)
    if ($a -lt 0) { throw "Start marker not found: $StartMarker" }
    $b = $Text.IndexOf($EndMarker, $a)
    if ($b -lt 0) { throw "End marker not found: $EndMarker" }
    return $Text.Substring($a, $b - $a)
}

function Edit([string]$Text, [string]$Old, [string]$New) {
    if ($Text.Split(@($Old), [StringSplitOptions]::None).Count -ne 2) {
        throw "The mutation '$Mutation' does not find its line one time"
    }
    return $Text.Replace($Old, $New)
}

if ($Mutation -eq 'none') {
    Write-Output 'test-start: source checks'
    $entrySrc = (Get-Content -Raw "$repo/driver/kmd/entry.c").Replace("`r`n", "`n")
    foreach ($req in @('HangDetectorDriverInit();', 'FanDriverInit();', 'HangDetectorDriverUnload();', 'FanDriverUnload();')) {
        if (-not $entrySrc.Contains($req)) {
            Write-Output "FAIL source check: entry.c missing '$req'"
            Write-Output 'test-end: source checks exit 1'
            exit 1
        }
    }
    $pnpSrc = (Get-Content -Raw "$repo/driver/kmd/pnp.c").Replace("`r`n", "`n")
    foreach ($req in @('HangDetectorDriverUnload();', 'HangDetectorStop(device);', 'HangDetectorPause(device);', 'HangDetectorResume(device);')) {
        if (-not $pnpSrc.Contains($req)) {
            Write-Output "FAIL source check: pnp.c missing '$req'"
            Write-Output 'test-end: source checks exit 1'
            exit 1
        }
    }
    $forbidden = @(
        'g_FanDevice', 'g_Presents', 'g_SummaryNoteRate', 'GfxLabCrossed',
        'labRetiredOnce', 'g_LabGdiKernelSkips', 'g_LabGdiDispatchDrops',
        'g_LabGdiSubmits', 'g_CalibrateFallbackLogged', 'g_MpoCapsCalls', 'g_TracedCalls',
        'g_SmuMetricsRefused', 'g_AmdIdentityLogLines', 'g_StopRecordPending'
    )
    $kmdFiles = Get-ChildItem "$repo/driver/kmd/*.c"
    foreach ($kf in $kmdFiles) {
        $text = Get-Content -Raw $kf.FullName
        foreach ($sym in $forbidden) {
            if ([regex]::IsMatch($text, '\b' + [regex]::Escape($sym) + '\b')) {
                Write-Output "FAIL source check: $($kf.Name) still references removed global '$sym'"
                Write-Output 'test-end: source checks exit 1'
                exit 1
            }
        }
    }
    Write-Output 'test-end: source checks exit 0'
}

$hangHdr = (Get-Content -Raw "$repo/driver/kmd/hang_lifecycle.h").Replace("`r`n", "`n")
$fanRaw = (Get-Content -Raw "$repo/driver/kmd/fan.c").Replace("`r`n", "`n")
$fanListPart = SliceBetween $fanRaw 'static LIST_ENTRY g_FanList;' 'static ULONG FanMsSince('
$fanUnloadPart = (Body "$repo/driver/kmd/fan.c" 'FanDriverUnload') -join "`n"
$fanActual = $fanListPart + "`n" + $fanUnloadPart

$wddmRaw = (Get-Content -Raw "$repo/driver/kmd/wddm.c").Replace("`r`n", "`n")
$tracedActual = SliceBetween $wddmRaw 'typedef enum _BC250_WDDM_TRACED {' 'static DXGKDDI_QUERY_CHILD_RELATIONS Bc250WddmQueryChildRelations;'

switch ($Mutation) {
    'hang-stop-early' {
        $hangHdr = Edit $hangHdr 'if (lc->ActiveAdapters == 0u) {' 'if (lc->ActiveAdapters <= 1u) {'
    }
    'hang-pause-leak' {
        $hangHdr = Edit $hangHdr 'if (wasPaused && lc->PausedAdapters > 0u) lc->PausedAdapters--;' '/* mutated: leaked pause count */'
    }
    'fan-single-slot' {
        $fanActual = Edit $fanActual 'FanStop(device, BC250_FAN_REASON_UNLOAD);' "FanStop(device, BC250_FAN_REASON_UNLOAD);`n        break;"
    }
    'traced-shared-counter' {
        $tracedActual = Edit $tracedActual `
            "    LONG calls = (Device != NULL && (unsigned)Slot < RTL_NUMBER_OF(Device->TracedCalls))`n        ? InterlockedIncrement(&Device->TracedCalls[Slot])`n        : 1;" `
            "    static volatile LONG shared[TracedCount];`n    LONG calls = (Device != NULL && (unsigned)Slot < RTL_NUMBER_OF(shared)) ? InterlockedIncrement(&shared[Slot]) : 1;"
    }
}

$template = (Get-Content -Raw "$PSScriptRoot/multigpu_lifecycle_test.c").Replace("`r`n", "`n")
$template = Edit $template '/* ACTUAL_FAN_UNLOAD */' $fanActual
$template = Edit $template '/* ACTUAL_WDDM_TRACED */' $tracedActual

[IO.File]::WriteAllText("$Out/hang_lifecycle.h", $hangHdr)
[IO.File]::WriteAllText("$Out/actual.c", $template)

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk = "$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c"
$libs = "$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"
$env:INCLUDE = ''; $env:LIB = ''

$msvcFlags = '/nologo', '/TC', '/W4', '/WX', '/O2', '/MT'
if ($Mutation -ne 'none') { $msvcFlags += '/wd4189', '/wd4702', '/wd4101', '/wd4505' }
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" $msvcFlags `
    "/I$Out" "/I$repo\driver\kmd" `
    "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/I$sdk\Include\10.0.26100.0\um" "/I$sdk\Include\10.0.26100.0\shared" `
    "/Fo$Out\msvc-" "/Fe$Out\multigpu_lifecycle_msvc.exe" `
    "$Out\actual.c" `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" kernel32.lib
if ($LASTEXITCODE -ne 0) { throw 'multigpu_lifecycle_test MSVC compile failed' }

$lines = @(& "$Out\multigpu_lifecycle_msvc.exe")
$code = $LASTEXITCODE
$lines | Tee-Object "$Out/test-msvc.log"
if ($Mutation -ne 'none') {
    if ($code -eq 0 -or -not ($lines -match '^FAIL line')) { throw "The test passes without the rule '$Mutation'" }
    "mutation ${Mutation}: caught"
    exit 0
}
if ($code -ne 0) { exit $code }

# Positive run also compiles and executes under clang-cl 23.1.4.
$clang = Join-Path $Root 'toolchain\llvm-23.1.4-win64\bin\clang-cl.exe'
if (-not (Test-Path -LiteralPath $clang)) { throw "clang-cl not found: $clang" }
& $clang /nologo --target=x86_64-pc-windows-msvc -fuse-ld=lld /TC /W4 /WX /O2 /MT `
    "/I$Out" "/I$repo\driver\kmd" `
    "/imsvc$($msvc.FullName)\include" "/imsvc$sdk\Include\10.0.26100.0\ucrt" "/imsvc$sdk\Include\10.0.26100.0\um" "/imsvc$sdk\Include\10.0.26100.0\shared" `
    "/Fo$Out\clang-" "/Fe$Out\multigpu_lifecycle_clang.exe" `
    "$Out\actual.c" `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" kernel32.lib
if ($LASTEXITCODE -ne 0) { throw 'multigpu_lifecycle_test clang-cl compile failed' }

$clangLines = @(& "$Out\multigpu_lifecycle_clang.exe")
$clangCode = $LASTEXITCODE
$clangLines | Tee-Object "$Out/test-clang.log"
exit $clangCode
