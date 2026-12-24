# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# DxgkDdiCollectDiagnosticInfo as the kernel runs it (driver\kmd\diag_collect.c), on the host, with the real builder
# (diag_info.c). docs/design/collect-diagnostic-info.md is the design; diag_collect_test.c says what the test holds.
#
#   pwsh -NoProfile -File driver\kmd\test\run_diag_collect.ps1 -Root P:\BC-250 [-Out <dir>]
#
# The runner takes DiagSnapshot, Bc250CollectDiagnosticInfo, the call counter and the log bound out of
# diag_collect.c by text, as they are, and builds them into the test. The kernel compile of the file itself is
# the build's (driver\kmd\build.ps1); this test holds its decisions.
#
# The negative controls must make the test fail:
#   -NoOwnerCheck             tier 2 for any device object whose block names it, owner or not: a device object that
#                             does not own the image reads the device block and gets the owner's state.
#   -IgnoreDeviceStartRecord  DiagSnapshot passes NULL PDO into both GuardStartRecordView fallback calls (NULL
#                             hAdapter and mismatched hAdapter): PDO-keyed STARTDEVICE fallback tests must fail.
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
      [string]$Out="$Root\scratch\build\diag-collect",
      [string]$Kits="$Root\toolchain\nuget",
      [string]$KitVersion='10.0.26100.0',
      [switch]$NoOwnerCheck,
      [switch]$IgnoreDeviceStartRecord)
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$kmd=Join-Path $repo 'driver\kmd'
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $Out,$env:TEMP | Out-Null
Remove-Item (Join-Path $Out '*.obj'),(Join-Path $Out '*.exe') -Force -ErrorAction SilentlyContinue

$source=Get-Content (Join-Path $kmd 'diag_collect.c') -Raw
# One definition, from its first line to the brace that closes its body.
function Get-Definition([string]$Pattern,[string]$What) {
    $m=[regex]::Match($script:source,$Pattern,'Multiline')
    if (!$m.Success) { throw "diag_collect.c has no $What" }
    $open=$script:source.IndexOf('{',$m.Index); $level=1; $end=$open+1
    while ($level -gt 0 -and $end -lt $script:source.Length) {
        if ($script:source[$end] -eq '{') { $level++ } elseif ($script:source[$end] -eq '}') { $level-- }
        $end++
    }
    if ($level) { throw "unbalanced braces in $What" }
    $script:source.Substring($m.Index,$end-$m.Index)
}
function Get-Line([string]$Pattern,[string]$What) {
    $m=[regex]::Match($script:source,$Pattern,'Multiline')
    if (!$m.Success) { throw "diag_collect.c has no $What" }
    $m.Value
}
$actual=@(
    (Get-Line '^#define BC250_DIAG_LOG_CALLS\b.*$' 'log bound'),
    (Get-Line '^static volatile LONG g_DiagCalls;.*$' 'call counter'),
    (Get-Definition '^static void DiagSnapshot\(' 'DiagSnapshot'),
    (Get-Definition '^NTSTATUS Bc250CollectDiagnosticInfo\(' 'Bc250CollectDiagnosticInfo')) -join "`n`n"
if ($NoOwnerCheck) {
    $live='Snapshot->Owner == BC250_DIAG_OWNER_CURRENT && device->PhysicalDeviceObject == PhysicalDeviceObject'
    if (!$actual.Contains($live)) { throw 'negative control: the tier-2 admission moved in diag_collect.c' }
    $actual=$actual.Replace($live,'device->PhysicalDeviceObject == PhysicalDeviceObject')
}
if ($IgnoreDeviceStartRecord) {
    $live='GuardStartRecordView(PhysicalDeviceObject, &Snapshot->Start);'
    $count=([regex]::Matches($actual,[regex]::Escape($live))).Count
    if ($count -ne 2) { throw "negative control: expected 2 PDO-keyed GuardStartRecordView calls in diag_collect.c, found $count" }
    $actual=$actual.Replace($live,'GuardStartRecordView(NULL, &Snapshot->Start);')
}
$template=Get-Content (Join-Path $PSScriptRoot 'diag_collect_test.c') -Raw
if (!$template.Contains('/* ACTUAL_COLLECT */')) { throw 'diag_collect_test.c has no ACTUAL_COLLECT mark' }
[IO.File]::WriteAllText((Join-Path $Out 'diag_collect_test.c'),$template.Replace('/* ACTUAL_COLLECT */',$actual))

$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$cl=Join-Path $msvc.FullName 'bin\Hostx64\x64\cl.exe'
$sdk=Join-Path $Kits 'microsoft.windows.sdk.cpp\c';$libs=Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'
$env:INCLUDE='';$env:LIB=''
& $cl /nologo /TC /W4 /WX /O2 /MT "/I$kmd" "/I$($msvc.FullName)\include" "/I$sdk\Include\$KitVersion\ucrt" `
    "/Fo$Out\" "/Fe$Out\diag_collect_test.exe" (Join-Path $Out 'diag_collect_test.c') (Join-Path $kmd 'diag_info.c') `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'diag collect host build failed' }
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\diag_collect_test.exe"
