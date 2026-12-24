# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\phoenix-submit-bridge",
    [switch]$UseLiteralWrap,
    [switch]$SkipEpochCheck,
    [switch]$CompleteOnSelfTest,
    [switch]$AllowPagingFenceChange,
    [switch]$DropEarlyEvidence
)
# Host control of phoenix_submit_bridge.h: private nonzero Seq -> OS SubmissionFenceId pending queue.
# The header under test is copied into -Out (/I$Out comes first), so negative-control switches never touch the tree.
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP = Join-Path $Root 'scratch\tmp'
$env:TMP = $env:TEMP
New-Item -ItemType Directory -Force $Out | Out-Null

$h = Get-Content "$repo\driver\kmd\phoenix_submit_bridge.h" -Raw
if ($UseLiteralWrap) {
    $live = 'return next == 0u ? 1u : next;'
    if (!$h.Contains($live)) { throw 'negative control: wrap clause moved' }
    $h = $h.Replace($live, 'return next;')
}
if ($SkipEpochCheck) {
    $live = 'ObservedEpoch != Bridge->ResetEpoch)'
    if (!$h.Contains($live)) { throw 'negative control: epoch check moved' }
    $h = $h.Replace($live, '(ObservedEpoch == 0ull && ObservedEpoch != Bridge->ResetEpoch))')
}
if ($CompleteOnSelfTest) {
    $live = 'if (Ticket->IsSelfTest) {'
    if (!$h.Contains($live)) { throw 'negative control: self-test branch moved' }
    $h = $h.Replace($live, 'if (Ticket->IsSelfTest && OsSubmissionFenceId == 0u) {')
}
if ($AllowPagingFenceChange) {
    $live = 'if (Bridge->NodeId == BC250_PHX_NODE_PAGING && NewSubmissionFenceId != OldSubmissionFenceId)'
    if (!$h.Contains($live)) { throw 'negative control: paging fence check moved' }
    $h = $h.Replace($live, 'if (0 && Bridge->NodeId == BC250_PHX_NODE_PAGING && NewSubmissionFenceId != OldSubmissionFenceId)')
}
if ($DropEarlyEvidence) {
    $live = 'return Bc250PhxBridgeDrain(Bridge, OutEvents, MaxEvents, OutCount);'
    $pubMarker = 'if (!Bc250GfxQueuePush(&Bridge->Pending, job))'
    $pidx = $h.IndexOf($pubMarker)
    if ($pidx -lt 0) { throw 'negative control: publish push moved' }
    $pos = $h.IndexOf($live, $pidx)
    if ($pos -lt 0) { throw 'negative control: publish return drain moved' }
    $h = $h.Substring(0, $pos) + 'return BC250_PHX_BRIDGE_OK;' + $h.Substring($pos + $live.Length)
}
[IO.File]::WriteAllText((Join-Path $Out 'phoenix_submit_bridge.h'), $h)

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk = Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c'
$libs = Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /wd4127 /O2 /MT "/I$Out" "/I$repo\driver\kmd" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/Fo$Out\" "/Fe$Out\phoenix_submit_bridge_test.exe" "$PSScriptRoot\phoenix_submit_bridge_test.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'phoenix submit bridge host build failed' }
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\phoenix_submit_bridge_test.exe"
