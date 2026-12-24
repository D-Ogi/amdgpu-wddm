# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#Requires -Version 7.0
# This gate uses the test router, whose state client reads only the private hive.
# The production DLL links the real common client and is validated separately.
# Host gate of the application router (driver/umd/router), without a device and without touching machine state.
# Builds a scratch layout from the output of build-umd-router.ps1 (router, UMD doubles, harness) and three real
# binaries named by parameter: the hosted UMD bc250d3d_zink.dll, the CPU UMD bc250d3d.dll and a package holding the
# DXVK shell amdgpu_wddm_d3d11.dll with its amdgpu_wddm_d3d11.config. Then runs test-router.exe, each scenario in its
# own process on a private application hive (RegLoadAppKey, RegOverridePredefKey). Every scenario of the desktop-only
# router 5BBEB783's gate runs unchanged next to the AppRouter ones. The gate of 674AD261 (2026-10-01) used the
# hosted UMD E6B944CF, the CPU UMD 4176D1DF and the shell E748418C with its config A9B498ED: 68 scenarios, 0 failed.
#
# M15.14 increment 1 adds eleven scenarios, which 'run' takes with the rest: three pure suites of the D3D11_1 front
# (front-tables walks both filled tables slot by slot and names every copied and own entry, front-rule drives the
# DirectFlip rule, front-record drives the E26R decode and the resource map) and eight hive scenarios for the states
# of DirectFlipFront (absent, 0, a wrong type, on, the D3D10 entry point, a device created at the D3D10.0 interface,
# the CPU route, and the front over the real hosted UMD). 80 scenarios, 0 failed on 2026-10-06.
#
# M15.14 increment 2 adds front-answer: the front over the double, with surfaces it recorded through its own
# CreateResource and OpenResource hooks and the scan-out caps trailer in the adapter query. The pair the lab passes
# is answered TRUE, and seven negative controls each turn it FALSE under the clause they name (no trailer, the flag
# clear, the source mode moved, no SCANOUT bit, a v2 record, two pitches, a destroyed client). front-on keeps the
# FALSE of a start without the trailer. 82 scenarios, 0 failed on 2026-10-07 with the tester.20 hosted UMD, CPU UMD
# and D3D11 package.
#
# The per-application RenderOnCpu setting (docs/design/per-app-graphics-settings.md) adds six hive scenarios:
# the application key, the global key, an application 0 over a global 1, the environment over the registry, ignored
# values (out of range, a wrong type) and the Deny list over an application 0. 88 scenarios, 0 failed on 2026-10-08
# with the same tester.20 binaries.
#
# M15.14 increment 3 adds front-log: after front-answer's suite, 300 more questions over one pair write one line
# per change of the answer (three), and the destroy summary counts every answer under its rule. front-rule also
# drives the change log, its budget and the periodic summary on its own clock (front-flip-log.h).
#
# The desktop-route record (driver/contract/bc250_desktop_route.h) adds route-dwm-name-fallback: the harness runs as
# dwm.exe, the hosted open fails and the router falls back to the CPU UMD, the record says so, and the shells' shared
# rule stands down over it. route-dwm-name, route-dwm-name-kill and desktop-dwm-unchanged read the record too.
# With both wagons of train b24 the gate runs 90 scenarios; the count of the last run is in TRAIN-b24.md.
#
# BD-126 adds two scenarios that run the harness as <layout>\pickerhost\PickerHost.exe, the image on the router's
# built-in default Deny list: app-dialog-host-builtin (gpu-default with empty lists, route=cpu
# reason=app-dialog-host) and app-dialog-host-allow (the same image in Allow, route=gpu reason=app-default). The
# policy suite carries the decision table for the list. 92 scenarios.
#
# BD-167: a release-flavour hosted UMD reads no trial environment. The four scenarios that set one
# (umd-env-luid-fallback, -mismatch, -invalid and umd-diag-env) tell the flavour from the DLL, as the release gate
# does (the name BC250_D3D_ZINK_LUID in it or not), and expect a lab UMD to follow the variables and a release one to
# behave as with them unset. -HostedUmd takes either flavour. 96 scenarios, 0 failed on 2026-10-14 with the
# tester.31rc4 hosted UMD (lab behaviour) and with a copy of it whose variable names were changed to names nobody
# sets (release behaviour); the harness before this change fails those four scenarios over that copy.
#
# BD-274 adds front-no-key: dwm.exe with no DesktopRouter key at all, the state of the first start after an install.
# The front must be on. 102 scenarios, 0 failed on 2026-10-30 with the tester.34 release set; the router before
# the fix fails front-no-key and nothing else.
#
# The logon images' GPU route adds ten scenarios that run the harness as
# LogonUI.exe, LockApp.exe, consent.exe and winlogon.exe: a confirmed start takes the GPU UMD and the clean exit
# removes the latch marker (the parent reads the hive after the child ended), each closed gate gives its reason, a
# stale marker, a reused process id, a set latch and an adapter restart after the base each give the CPU UMD, a failed
# GPU open removes the marker, and winlogon.exe stays on the CPU UMD. protected-logonui now expects
# app-protected-unconfirmed: the fixture holds no start record.
#
# The provisional first start of a boot (driver/umd/router/router-provisional.h) adds five scenarios as LogonUI.exe:
# the GPU UMD on UnconfirmedStarts 1 with the record written before the GPU open, Off of this GPU UMD, Pending of an
# earlier boot turned into Off by a start after an unconfirmed one, Pending of an earlier boot cleared, and Pending of
# this boot cleared by the confirmation. 117 scenarios, 0 failed on 2026-11-05; the router before the change fails nine.
# The bounded retry of an Off path adds three: the one retry after five boots that followed a confirmed start (and
# not after four), Off cleared by a confirmed retry (in its boot and in the next one), and a failed retry that keeps
# Off with OffCount 2 while a new package path is open again. 120 scenarios, 0 failed on 2026-11-05; the router
# without the retry (6557ab95) fails 12: the three, and nine whose route word has no off count.
#
# DWM-on-DXVK routing adds sixteen scenarios (DesktopRouter\DwmUseDxvk states, kill-switch and KMD-switch precedence,
# OpenAdapter10, HostedClients, AppRouter independence, 2-tier fallback to zink and CPU, missing OpenAdapter10_2
# export, adapter-only CreateDevice failure observer latch, package-relative resolution in relocated\, LogonUI desktop
# gate under DwmUseDxvk=1, and real-binary end-to-end stack-dwm-dxvk-real).
#
# BD-605: runs of this gate in one session take turns for each scenario, because the desktop-route record is one named
# section of the session. Two package flavours at once need about twice the time of one run here.
#
#   pwsh tools\build\test-umd-router.ps1 -HostedUmd <bc250d3d_zink.dll> -CpuUmd <bc250d3d.dll> -AppPackage <dir>
#        [-Build <build-umd-router.ps1 output>] [-OutputDir <dir>]
param(
    [Parameter(Mandatory)][string]$HostedUmd,
    [Parameter(Mandatory)][string]$CpuUmd,
    [Parameter(Mandatory)][string]$AppPackage,
    [string]$Build,
    [string]$OutputDir
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\common.ps1"
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$root = Get-Bc250Root $repo
if (-not $Build) { $Build = Join-Path $root 'scratch\build\umd-router' }
if (-not $OutputDir) { $OutputDir = Join-Path $root 'scratch\build\umd-router-host-gates' }
$stamp = (Get-Date).ToUniversalTime().ToString('yyyyMMddTHHmmssZ')
$gate = Join-Path ([IO.Path]::GetFullPath($OutputDir)) $stamp
$layout = Join-Path $gate 'layout'
$out = Join-Path $gate 'results'
foreach ($d in @('router','router-wow','cpu','cpu-real','fail','umd','umd-noicd','umd-diag','umd-diag\logs','umd-router','icd-alt','dwm','hives',
                 'routelogs','diaglogs','diaglogs-env','app','app-noexport','app-real','app-real-noconfig','logonui','lockapp','consent','winlogon','pickerhost','applogs',
                 'relocated\desktop','relocated\d3d11')) {
    [void](New-Item -ItemType Directory -Force -Path (Join-Path $layout $d))
}
[void](New-Item -ItemType Directory -Force -Path $out)
function Put([string]$From, [string]$To) { Copy-Item -LiteralPath $From -Destination (Join-Path $layout $To) }
# Placeholder ICD: OpenAdapter only checks that the file exists; the ICD is loaded at CreateDevice.
function Placeholder([string]$To) { Set-Content -LiteralPath (Join-Path $layout $To) -Value 'placeholder, never loaded by OpenAdapter' -NoNewline }
$shell = Join-Path $AppPackage 'amdgpu_wddm_d3d11.dll'
$shellConfig = Join-Path $AppPackage 'amdgpu_wddm_d3d11.config'
Put "$Build\bc250d3d_router-test.dll" 'router\bc250d3d_router.dll'
Put "$Build\fake-hosted.dll" 'router\bc250d3d_zink.dll'
Put "$Build\fake-hosted.dll" 'router\bc250d3d_zink32.dll'
Put "$Build\fake-cpu.dll" 'cpu\bc250d3d.dll'
# The 32-bit router's default CPU UMD is bc250d3d.dll next to it (route-wow-default-cpu-beside-router).
Put "$Build\bc250d3d_router-test.dll" 'router-wow\bc250d3d_router.dll'
Put "$Build\fake-cpu.dll" 'router-wow\bc250d3d.dll'
Put "$Build\fake-cpu.dll" 'router-wow\bc250d3d32.dll'
Put "$Build\bc250d3d_router-package-test.dll" 'relocated\desktop\bc250d3d_router.dll'
foreach ($n in 'bc250d3d.dll','bc250d3d32.dll') { Put "$Build\fake-cpu.dll" "relocated\desktop\$n" }
foreach ($n in 'amdgpu_wddm_d3d11.dll','amdgpu_wddm_d3d1132.dll') { Put "$Build\fake-app.dll" "relocated\d3d11\$n" }
Put "$Build\fake-fail.dll" 'fail\fake-fail.dll'
Put "$Build\fake-app.dll" 'app\amdgpu_wddm_d3d11.dll'
Put "$Build\fake-nooa102.dll" 'app-noexport\amdgpu_wddm_d3d11.dll'
Put $CpuUmd 'cpu-real\bc250d3d.dll'
foreach ($d in @('umd','umd-noicd','umd-diag','umd-router')) { Put $HostedUmd "$d\bc250d3d_zink.dll" }
Put $HostedUmd 'umd-router\bc250d3d_zink32.dll'
foreach ($d in @('umd','umd-diag','umd-router')) { Placeholder "$d\amdgpu_wddm_radv.dll" }
Placeholder 'icd-alt\alt-icd.dll'
Put "$Build\bc250d3d_router-test.dll" 'umd-router\bc250d3d_router.dll'
Put "$Build\test-router.exe" 'dwm\dwm.exe'
Put "$Build\test-router.exe" 'logonui\logonui.exe'
# The logon images' GPU route: the harness under the names of the gated images and
# of winlogon.exe, which never takes the GPU UMD.
Put "$Build\test-router.exe" 'lockapp\LockApp.exe'
Put "$Build\test-router.exe" 'consent\consent.exe'
Put "$Build\test-router.exe" 'winlogon\winlogon.exe'
# BD-126: the harness under the name of the dialog host on the router's built-in default Deny list.
Put "$Build\test-router.exe" 'pickerhost\PickerHost.exe'
# The DXVK shell reads its config beside itself at OpenAdapter; engine and ICD are loaded (and hash-checked) only
# at CreateDevice, so the host layout holds the shell and the config alone.
Put $shell 'app-real\amdgpu_wddm_d3d11.dll'
Put $shellConfig 'app-real\amdgpu_wddm_d3d11.config'
Put $shellConfig 'app-real\amdgpu_wddm_d3d1132.config'
Put $shell 'app-real-noconfig\amdgpu_wddm_d3d11.dll'

$inputs = foreach ($f in @("$Build\bc250d3d_router.dll", "$Build\bc250d3d_router-test.dll", "$Build\test-router.exe", $HostedUmd, $CpuUmd, $shell, $shellConfig)) {
    '{0}  {1}' -f (Get-FileHash -LiteralPath $f).Hash, $f
}
$inputs | Set-Content -LiteralPath (Join-Path $gate 'inputs.sha256')
& "$Build\test-router.exe" run $layout $out | Tee-Object -FilePath (Join-Path $gate 'run.txt')
$code = $LASTEXITCODE
"exit=$code" | Add-Content -LiteralPath (Join-Path $gate 'run.txt')
Write-Output "host gate directory: $gate"
exit $code
