# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Lab trial for M15.14: run the fullscreen flip client and read the kernel driver's scan-out counters around it.
#
# Runs on the lab, elevated, from one SSH session. The client's receipt says what D3D12 and DXGI returned; this
# script's own answer is the counter delta, which is the only place the driver says whether a buffer the
# application owns reached the display plane. Both are reported and neither is read as the other.
#
# The client runs as a scheduled task of the interactive session, not from here: an SSH session on this lab is
# elevated but lives in session 0, where a window is on no monitor and is composed by no interactive DWM, so a
# flip of it could never be independent and the operator could never see it. The task uses the pattern this lab
# already uses for an interactive client (New-ScheduledTaskPrincipal -LogonType Interactive), and its name stays
# clear of the deploy kits' competing-task pattern (BC250|DWM|G0|WSI).
#
# The trial is bounded: -Seconds (default 70) is the client's own deadline, and every wait here is bounded by
# it. Three minutes is the standing limit for a lab trial that does not start a game.
#
#   pwsh -File scanout-trial.ps1 -Client C:\BC250\flip\amdgpu_wddm_d3d12_queue.exe `
#        -Cli C:\BC250\bc250kmd_cli.exe -Directory C:\BC250\tmp\flip-001 -Experiment scanout-flip
#
# -Experiment is the switch list of the D3D12 shell, and it names the arm. The script writes it as the client's
# application profile (the REG_SZ value Experiment of HKLM\SOFTWARE\amdgpu-wddm\D3D12\Applications\<client file
# name>, driver/umd/d3d12/ddi-trace.h) for the length of the trial and then puts back what was there. Both shell
# flavours read the profile; a release shell has no lookup of AMDGPU_WDDM_D3D12_EXPERIMENT (BD-167), and the
# wrapper clears that variable so that a lab shell reads the profile too.
# M15.14 increment 3 made the scan-out primary the shell's default, so an empty list names no arm: it is
# the control arm on an increment-2 shell and the scan-out arm on an increment-3 one. The script therefore
# refuses an empty list. scanout-flip-off is the control arm on both shells: the client must present every
# frame exactly and the scan-out counters must not move. scanout-flip, or scanout-flip-<width>x<height>, is the
# scan-out arm; an increment-2 shell needs the spelling with the geometry, an increment-3 shell reads both and
# compares the chain with the source mode the kernel driver publishes.
param(
    [string]$Client,
    [string]$Cli,
    [string]$Directory,
    [string]$Experiment = '',
    # Extra NAME=VALUE pairs for the client's process, written into the wrapper the task runs (a scheduled task does
    # not inherit this session's variables). Example: AMDGPU_WDDM_LOG=file:C:\path\client-driver.log, which the lab
    # shell honours and the release shell ignores (BD-167).
    [string[]]$ClientEnvironment = @(),
    [ValidateRange(20, 150)][int]$Seconds = 70,
    # Frames and back buffers, read by the client from its own environment, so both arms and both chain depths
    # are the same executable.
    [ValidateRange(1, 20000)][int]$Frames = 600,
    [ValidateRange(2, 3)][int]$Buffers = 3,
    # The swap chain's format as its DXGI number (interactive-flip.h, flip_format_from): 28 R8G8B8A8_UNORM, 24
    # R10G10B10A2_UNORM, 10 R16G16B16A16_FLOAT. Empty keeps the client's default, B8G8R8A8_UNORM (87).
    [ValidateSet('', '87', '28', '24', '10')][string]$Format = '',
    # The swap chain's size, "<width>x<height>" (interactive-flip.h, flip_chain_from): a smaller chain that DXGI
    # stretches over the output, the shape of a game below the panel mode (BD-223). Empty keeps the output's size.
    [ValidatePattern('^([0-9]{2,5}x[0-9]{2,5})?$')][string]$Chain = '',
    # The shortest time between two presents in ms (interactive-flip.h, flip_period_from). 200 is the 5 presents a
    # second of BD-224's title screen. 0 presents each frame when it is ready.
    [ValidateRange(0, 2000)][int]$PeriodMs = 0,
    # The interactive account the client runs as, and the task that carries it.
    [string]$User = 'bc250',
    [string]$TaskName = 'Scanout flip trial',
    # The overlay's own `log summary` poll costs a measured ~300 ms game stall every ~5.4 s; its pause file
    # stops it for the length of the trial and is removed again afterwards if this script created it.
    [string]$OverlayPause = 'C:\BC250\mon\graphics-summary.pause',
    # Written next to the session directory; the trial's whole answer in one file.
    [string]$Report = '',
    # Parse and judge sample counter texts and exit. Touches no file, no task and no driver: this is the gate
    # for the verdict logic itself, which is where three defects of the first increment were.
    [switch]$SelfTest
)
$ErrorActionPreference = 'Stop'
if (-not $SelfTest) {
    foreach ($path in $Client, $Cli) { if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "not found: $path" } }
}
# The arm the list names: 'control', 'scanout' or '' (none). The off switch wins, as it does in the shell.
function Convert-ScanoutState { param([string]$Text)
    $stateValue = $Text | ConvertFrom-Json -ErrorAction Stop
    if ($stateValue.abi -ne 1 -or $stateValue.error -ne 0 -or $stateValue.result.status -ne 'ok' -or
        $stateValue.result.type -ne 4 -or $stateValue.result.error -ne 0 -or
        ($stateValue.result.value -isnot [int] -and $stateValue.result.value -isnot [long]) -or
        $stateValue.result.value -notin @(0,1) -or $stateValue.result.source -notin @('override','factory','code')) {
        throw 'Invalid shared state reply for EnableDirectFlipHandshake'
    }
    return $stateValue.result
}
function Get-Arm { param([string]$List)
    $items = @($List -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ })
    if ($items -contains 'scanout-flip-off') { return 'control' }
    if (@($items | Where-Object { $_ -eq 'scanout-flip' -or $_ -match '^scanout-flip-\d+x\d+$' }).Count) { return 'scanout' }
    return ''
}
$armName = Get-Arm $Experiment
if (-not $SelfTest -and -not $armName) {
    throw 'name the arm: -Experiment scanout-flip-off for the control arm, scanout-flip for the scan-out arm (the shell default changed in M15.14 increment 3)'
}
# Write-Verdict reads an empty arm as the control arm.
$Arm = if ($armName -eq 'scanout') { $Experiment } else { '' }
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = ''
if (-not $SelfTest) {
    if (-not $Client -or -not $Cli -or -not $Directory) { throw 'Client, Cli and Directory are required unless -SelfTest' }
    $root = [IO.Path]::GetFullPath($Directory).TrimEnd('\')
    if (Test-Path -LiteralPath $root) { throw "session directory exists; every trial gets a new one: $root" }
    New-Item -ItemType Directory -Force $root | Out-Null
    if (-not $Report) { $Report = "$root.json" }
}

# The counter lines this trial reads, each with the names of the numbers in it. A line that the running driver
# does not print is reported as absent, never as zero: a missing line means an older KMD, not an idle one.
$patterns = [ordered]@{
    presents = @{
        regex  = 'presents (\d+), flips (\d+) of (\d+) address calls \((\d+) arrived above DISPATCH_LEVEL\)'
        names  = @('presents', 'flips', 'address_calls', 'above_dispatch')
    }
    scanout  = @{
        # The five counters that carry every verdict. They are the head of the line in every driver that has
        # them (0.7.206.1 and up) and they survive the 160-character cut of 0.7.207.1.
        #   scanout_requests counts candidates at SetVidPnSourceAddress time, not creates: a zero cannot tell
        # "no client asked" from "the client asked and the compositor never passed it on". The create counters
        # below tell those apart.
        regex  = 'scan-out flips (\d+) of (\d+) requested candidates; admission ok/no-alloc/not-requested (\d+)/(\d+)/(\d+)'
        names  = @('scanout_flips', 'scanout_requests', 'admit_ok', 'admit_no_allocation', 'admit_not_requested')
    }
    refusals = @{
        # The refusal columns, which have moved and been renamed since 0.7.206.1: six columns on the same line
        # in 0.7.206.1, a seventh ('gated', EnableScanoutAdmit=0) in 0.7.207.1 where the 160-character cut often
        # ate them, and since 0.7.208.1 a line of their own with two names shortened to fit ('geom', 'align').
        # Both spellings are read here, so this trial judges a refusal on any of those drivers. A line that is
        # cut inside the numbers matches nothing and is reported absent, never as a column of zeros.
        regex  = 'format/(?:geometry|geom)/pitch/size/segment/(?:alignment|align)(?:/gated)? (\d+)/(\d+)/(\d+)/(\d+)/(\d+)/(\d+)(?:/(\d+))?'
        names  = @('admit_format', 'admit_geometry', 'admit_pitch', 'admit_size', 'admit_segment', 'admit_alignment', 'admit_gated')
    }
    creates  = @{
        # 0.7.209.1: every type-0 create bucketed by the resource record it arrived with, asked for scan-out
        # or not. A standard primary arrives with no record at all (none), a client that asks for scan-out
        # arrives as v3 asked. This is what says whether the client's own buffer ever reached the driver.
        regex  = 'type0 creates asked/not by record none (\d+)/(\d+) v1 (\d+)/(\d+) v2 (\d+)/(\d+) v3 (\d+)/(\d+)'
        names  = @('create_none_asked', 'create_none_plain', 'create_v1_asked', 'create_v1_plain',
                   'create_v2_asked', 'create_v2_plain', 'create_v3_asked', 'create_v3_plain')
    }
    creates2 = @{
        regex  = 'type0 creates other (\d+)/(\d+), PRIMARY records (\d+), in a resource group (\d+)'
        names  = @('create_other_asked', 'create_other_plain', 'create_primary_records', 'create_in_resource')
    }
    flipmode = @{
        # 0.7.209.1: what the OS asked for on each address call, and how many presents went through the
        # desktop. independent > 0 is the compositor handing the source over; redirected presents are the
        # frames it took back.
        regex  = 'flip flags mode/immediate/shared-transition/independent (\d+)/(\d+)/(\d+)/(\d+), redirected presents (\d+)'
        names  = @('flip_mode_change', 'flip_immediate', 'flip_shared_transition', 'flip_independent',
                   'redirected_presents')
    }
    contextless = @{
        # BD-403: from WDDM 2.4 the driver reports SupportContextlessPresent, and dxgkrnl then sends every
        # independent-flip token to DxgkDdiPresent without a context. Those presents name no adapter, so the
        # driver counts them for the whole driver on a line of their own, not in "redirected presents" above.
        regex  = 'contextless presents \(driver-wide\) (\d+), redirected (\d+), refused (\d+)'
        names  = @('contextless_presents', 'contextless_redirected', 'contextless_refused')
    }
    handshake = @{
        # 0.7.209.1: the published DirectFlip answer of this adapter start, which is the operator's
        # EnableDirectFlipHandshake ANDed with every start-latched fact the flip path needs. It is a state and
        # not a count: with it off, the compositor is never offered the flip and the scan-out arm can only end
        # "not reached". Absent on any older driver, which is the same as off.
        regex  = 'DirectFlip handshake (on|off)'
        names  = @('directflip_handshake')
    }
    vidpn    = @{
        regex  = 'vidpn flip (\w+): (\d+) hardware flips, (\d+) refused'
        names  = @('vidpn_state', 'hardware_flips', 'hardware_refused')
    }
}
function Parse-Counters {
    param([string]$Text, [string]$Label)
    $values = [ordered]@{}
    foreach ($key in $patterns.Keys) {
        # The ring holds every earlier summary too (the overlay writes one every few seconds): the newest counts.
        $all = [regex]::Matches($Text, $patterns[$key].regex)
        if ($all.Count -eq 0) { $values["${key}_line"] = 'absent'; continue }
        $match = $all[$all.Count - 1]
        $i = 1
        foreach ($name in $patterns[$key].names) {
            $raw = $match.Groups[$i].Value
            # An optional group that did not match (a truncated line) leaves the counter out, never as ''.
            if ($match.Groups[$i].Success) { $values[$name] = if ($raw -match '^\d+$') { [int64]$raw } else { $raw } }
            $i++
        }
    }
    [pscustomobject]@{ label = $Label; utc = (Get-Date).ToUniversalTime().ToString('o'); values = $values; file = $null }
}
function Read-Counters {
    param([string]$Label)
    # "log summary" makes the WDDM table write its counters into the ring first, then reads the ring.
    $text = & $Cli log summary 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0) { throw "bc250kmd_cli log summary failed ($LASTEXITCODE) at $Label" }
    $read = Parse-Counters $text $Label
    $read.file = Join-Path $root "summary-$Label.txt"
    Set-Content -LiteralPath $read.file -Value $text -Encoding ascii
    return $read
}
# A counter is usable only when both reads carried it. An absent line must never be read as a zero delta: the
# first baseline of this trial is the deployed 0.7.205.1, which has no scan-out counters at all, and a zero
# there would otherwise be printed as "the registered path is unchanged, as it must be".
function Has-Counter {
    param([pscustomobject]$Before, [pscustomobject]$After, [string]$Name)
    return $Before.values.Contains($Name) -and $After.values.Contains($Name) -and
           $Before.values[$Name] -is [int64] -and $After.values[$Name] -is [int64]
}

# What the trial shows, said in one line, and nothing beyond what the numbers carry. admit_ok is deliberately
# absent from every verdict: it counts every SetVidPnSourceAddress with an allocation, including the
# compositor's own primary, so over a minute its delta is thousands of DWM flips and the client's frames are a
# rounding error in it. The client-specific numbers are scanout_requests and scanout_flips.
#
# A function, and driven by -SelfTest over sample summary texts, because each of the three verdicts has already
# been wrong once: an absent counter read as a zero, admit_ok used as the client's own number, and a scan-out
# flip counted with the flip gate closed.
function Write-Verdict {
    # Returns the verdict lines rather than printing them: -SelfTest reads them back, and the trial prints
    # what it gets. A verdict nothing can read is a verdict nothing can test.
    param([pscustomobject]$Before, [pscustomobject]$After, $Delta, [string]$Arm)
    $haveScanout = (Has-Counter $Before $After 'scanout_flips') -and (Has-Counter $Before $After 'scanout_requests')
    $haveFlips = Has-Counter $Before $After 'flips'
    $haveHardware = Has-Counter $Before $After 'hardware_flips'
    if (-not $haveScanout) {
        Write-Output 'VERDICT inconclusive: the running driver prints no scan-out counter line, so this trial can say nothing about scan-out (KMD below 0.7.206.1)'
    }
    elseif (-not $Arm) {
        $quiet = $Delta.scanout_requests -eq 0 -and $Delta.scanout_flips -eq 0
        $alive = $haveFlips -and $Delta.flips -gt 0 -and $Delta.address_calls -gt 0
        Write-Output ("VERDICT control arm: scan-out requests {0}, flips {1}; {2} flips of {3} address calls overall - {4}" -f
            $Delta.scanout_requests, $Delta.scanout_flips, $Delta.flips, $Delta.address_calls,
            $(if ($quiet -and $alive) { 'the registered path is unchanged and still flipping, as it must be' }
              elseif ($quiet) { 'quiet, but the overall flip counters did not move either: check that the desktop was composing at all' }
              else { 'UNEXPECTED: the registered path asked for scan-out' }))
    }
    elseif ($Delta.scanout_flips -gt 0) {
        # A scan-out flip is counted only when DcnFlipSourceAddress succeeded, so hardware_flips must move with it.
        # If it does not, the flip gate is closed or the write sequence failed, and the headline number is not one.
        $hardwareMoved = $haveHardware -and $Delta.hardware_flips -ge $Delta.scanout_flips
        Write-Output ("VERDICT scan-out: {0} of {1} flips were an application buffer ({2} candidates requested, {3} hardware flips, {4} refused by the hardware) - {5}" -f
            $Delta.scanout_flips, $Delta.flips, $Delta.scanout_requests, $Delta.hardware_flips, $Delta.hardware_refused,
            $(if ($hardwareMoved) { 'confirmed at the display hardware' } else { 'NOT CONFIRMED: the hardware flip counter did not move with it, so check EnableVidPnFlip and the VUPDATE sequence' }))
    }
    elseif ($Delta.scanout_requests -gt 0) {
        $refusals = @()
        foreach ($name in 'admit_not_requested', 'admit_format', 'admit_geometry', 'admit_pitch', 'admit_size', 'admit_segment', 'admit_alignment', 'admit_no_allocation') {
            if ($Delta.Contains($name) -and $Delta[$name] -gt 0) { $refusals += "$name $($Delta[$name])" }
        }
        Write-Output ("VERDICT refused: {0} candidates reached the kernel driver and none was admitted ({1})" -f $Delta.scanout_requests, ($refusals -join ', '))
    }
    else {
        Write-Output 'VERDICT not reached: no scan-out candidate reached SetVidPnSourceAddress, so the stop is above the kernel driver.'
        # Where above it, as far as the driver can tell. These three answers come from 0.7.209.1 and are
        # reported only when the running driver carries them; on an older driver the trial says so once and
        # draws no conclusion from their absence.
        if ($After.values.Contains('directflip_handshake')) {
            Write-Output ("  DirectFlip handshake {0} in the running driver: {1}" -f $After.values['directflip_handshake'],
                $(if ($After.values['directflip_handshake'] -eq 'on') { 'the compositor was told the driver accepts a client buffer, so its refusal is its own' }
                  else { 'the compositor was never offered the flip, so this arm could not have reached the driver - with EnableDirectFlipHandshake absent or 1 this is a start-latched input refusing, named on the driver "DirectFlip handshake inputs" log line, and not a closed switch' }))
        }
        if (Has-Counter $Before $After 'create_v3_asked') {
            $asked = $Delta.create_v3_asked + $Delta.create_v2_asked + $Delta.create_v1_asked + $Delta.create_none_asked + $Delta.create_other_asked
            Write-Output ("  type-0 creates during the trial: {0} asked for scan-out ({1} of them with a v3 record), {2} did not - {3}" -f
                $asked, $Delta.create_v3_asked,
                ($Delta.create_none_plain + $Delta.create_v1_plain + $Delta.create_v2_plain + $Delta.create_v3_plain + $Delta.create_other_plain),
                $(if ($asked -gt 0) { 'the buffer was created for scan-out and the flip never came: the compositor kept the source' }
                  else { 'no buffer was ever created for scan-out, so the stop is in the client or in its shell, not in the compositor' }))
        }
        if (Has-Counter $Before $After 'flip_independent') {
            Write-Output ("  the OS asked for: {0} mode changes, {1} immediate, {2} shared-primary transitions, {3} independent-flip exclusive; {4} presents went through the desktop" -f
                $Delta.flip_mode_change, $Delta.flip_immediate, $Delta.flip_shared_transition, $Delta.flip_independent, $Delta.redirected_presents)
            if (Has-Counter $Before $After 'contextless_redirected') {
                Write-Output ("  and {0} more went through the desktop without a context (a count of the whole driver, BD-403)" -f
                    $Delta.contextless_redirected)
            }
        }
        Write-Output '  For a borderless chain that layer is the compositor: DWM decides DirectFlip through its own UMD. Its answer is in the router front log (front-dwm.exe-<pid>.log, the check_direct_flip lines and summaries; see docs/design/direct-flip-handshake.md).'
        Write-Output '  A D3D12 chain in the fullscreen state is no exception: DXGI keeps it under the compositor. On unit A (2026-10-05) DWM consumed 599 of its 600 presents as windowed flips and scanned out its own three buffers throughout, with GetFullscreenState exclusive (etw-present-mode.py on a -PresentMode capture).'
    }
}

# ---- -SelfTest: the parsing and the verdicts, over sample texts, with no lab ------------------------------
if ($SelfTest) {
    $v0 = @'
wddm summary: presents 400, flips 4000 of 4001 address calls (0 arrived above DISPATCH_LEVEL)
vidpn flip on: 4000 hardware flips, 0 refused
'@
    $v1 = @'
wddm summary: presents 400, flips 4000 of 4001 address calls (0 arrived above DISPATCH_LEVEL)
wddm summary: scan-out flips 0 of 0 requested candidates; admission ok/no-alloc/not-requested 3900/0/0, format/geometry/pitch/size/segment/alignment 0/0/0/0/0/0
vidpn flip on: 4000 hardware flips, 0 refused
'@
    $v2 = @'
wddm summary: presents 520, flips 4600 of 4601 address calls (0 arrived above DISPATCH_LEVEL)
wddm summary: scan-out flips 600 of 600 requested candidates; admission ok/no-alloc/not-requested 4500/0/0, format/geometry/pitch/size/segment/alignment 0/0/0/0/0/0
vidpn flip on: 4600 hardware flips, 0 refused
'@
    $gated = @'
wddm summary: presents 520, flips 4600 of 4601 address calls (0 arrived above DISPATCH_LEVEL)
wddm summary: scan-out flips 0 of 600 requested candidates; admission ok/no-alloc/not-requested 4500/0/0, format/geometry/pitch/size/segment/alignment 0/0/0/0/600/0
vidpn flip on: off: 0 hardware flips, 0 refused
'@
    # The same driver state as $v1/$v2, as 0.7.209.1 prints it: the refusals on a line of their own with the
    # short column names, the create and flip-mode witnesses, and the published handshake answer. Every sample
    # above stays, because the trial must keep reading the drivers that are already deployed.
    $w1 = @'
wddm summary: presents 400, flips 4000 of 4001 address calls (0 arrived above DISPATCH_LEVEL)
wddm summary: scan-out flips 0 of 0 requested candidates; admission ok/no-alloc/not-requested 3900/0/0
wddm summary: scan-out refusals format/geom/pitch/size/segment/align/gated 0/0/0/0/0/0/0
wddm summary: type0 creates asked/not by record none 0/12 v1 0/0 v2 0/0 v3 0/0
wddm summary: type0 creates other 0/0, PRIMARY records 0, in a resource group 0
wddm summary: flip flags mode/immediate/shared-transition/independent 1/4000/0/0, redirected presents 400
wddm: DirectFlip handshake off
vidpn flip on: 4000 hardware flips, 0 refused
'@
    $w2 = @'
wddm summary: presents 520, flips 4600 of 4601 address calls (0 arrived above DISPATCH_LEVEL)
wddm summary: scan-out flips 600 of 600 requested candidates; admission ok/no-alloc/not-requested 4500/0/0
wddm summary: scan-out refusals format/geom/pitch/size/segment/align/gated 0/0/0/0/0/0/0
wddm summary: type0 creates asked/not by record none 0/12 v1 0/0 v2 0/0 v3 3/0
wddm summary: type0 creates other 0/0, PRIMARY records 3, in a resource group 3
wddm summary: flip flags mode/immediate/shared-transition/independent 1/4600/1/1, redirected presents 400
wddm: DirectFlip handshake on
vidpn flip on: 4600 hardware flips, 0 refused
'@
    $failures = 0
    function Judge { param($BeforeText, $AfterText, $Arm)
        $b = Parse-Counters $BeforeText 'before'
        $a = Parse-Counters $AfterText 'after'
        $d = [ordered]@{}
        foreach ($key in $patterns.Keys) { foreach ($name in $patterns[$key].names) {
            if (Has-Counter $b $a $name) { $d[$name] = $a.values[$name] - $b.values[$name] } } }
        return (Write-Verdict $b $a $d $Arm | Out-String)
    }
    function Expect { param([string]$What, [string]$Text, [string]$Pattern)
        if ($Text -notmatch $Pattern) { $script:failures++; Write-Host "FAIL $What : expected /$Pattern/ in: $($Text.Trim())" }
        else { Write-Host "ok   $What" } }
    # A KMD without the scan-out line says nothing about scan-out, in either arm. This is the one that used to
    # print "UNEXPECTED: the registered path asked for scan-out" against the deployed 0.7.205.1.
    Expect 'control arm, no scan-out counters' (Judge $v0 $v0 '') 'VERDICT inconclusive'
    Expect 'scan-out arm, no scan-out counters' (Judge $v0 $v0 'scanout-flip-1920x1200') 'VERDICT inconclusive'
    # The control arm: the counters exist, nothing asked, and the desktop went on flipping.
    Expect 'control arm quiet and alive' (Judge $v1 $v2.Replace('600 of 600', '0 of 0').Replace('scan-out flips 0', 'scan-out flips 0') ) 'the registered path is unchanged and still flipping'
    # admit_ok moves by 600 in both arms and must never be the number a verdict rests on.
    Expect 'control arm does not read admit_ok' (Judge $v1 $v2.Replace('600 of 600', '0 of 0').Replace('4500/0/0', '9000/0/0')) 'the registered path is unchanged and still flipping'
    # The scan-out arm, confirmed at the hardware.
    Expect 'scan-out confirmed' (Judge $v1 $v2 'scanout-flip-1920x1200') 'confirmed at the display hardware'
    # The same scan-out flips with no hardware flip behind them: the flip gate was closed.
    Expect 'scan-out not confirmed' (Judge $v1 $v2.Replace('vidpn flip on: 4600', 'vidpn flip on: 4000') 'scanout-flip-1920x1200') 'NOT CONFIRMED'
    # Candidates that reached the kernel driver and were refused, with the clause named.
    Expect 'refusal named' (Judge $v1 $gated 'scanout-flip-1920x1200') 'VERDICT refused.*admit_segment 600'
    # 0.7.207.1 cuts the line at 160 characters of text: the leading counters still carry the verdict.
    $cut = { param($t) ($t -split "`n" | ForEach-Object { if ($_ -match '^wddm summary: scan-out') { $_.Substring(0, 160) } else { $_ } }) -join "`n" }
    Expect 'truncated line, scan-out confirmed' (Judge (& $cut $v1) (& $cut $v2) 'scanout-flip-1920x1200') 'confirmed at the display hardware'
    Expect 'truncated line, control arm' (Judge (& $cut $v1) (& $cut $v1) '') 'VERDICT control arm'
    # Nothing reached the kernel driver: the verdict names the layer above it, and names DWM.
    Expect 'not reached names DWM' (Judge $v1 $v1 'scanout-flip-1920x1200') 'VERDICT not reached'
    Expect 'not reached explains DWM' (Judge $v1 $v1 'scanout-flip-1920x1200') 'DWM decides DirectFlip'
    # 0.7.208.1 and 0.7.209.1 print the refusals on their own line, with 'geom' and 'align'. The verdicts must
    # be the same ones, and the refusal must still be named.
    Expect 'two-line driver, scan-out confirmed' (Judge $w1 $w2 'scanout-flip-1920x1200') 'confirmed at the display hardware'
    # The control arm of the same driver: the desktop went on flipping and nothing asked for scan-out.
    $wQuiet = $w2.Replace('scan-out flips 600 of 600', 'scan-out flips 0 of 0').Replace('v3 3/0', 'v3 0/0').
        Replace('PRIMARY records 3, in a resource group 3', 'PRIMARY records 0, in a resource group 0').
        Replace('independent 1/4600/1/1', 'independent 1/4600/0/0').Replace('handshake on', 'handshake off')
    Expect 'two-line driver, control arm quiet' (Judge $w1 $wQuiet '') 'the registered path is unchanged and still flipping'
    $wGated = $w2.Replace('scan-out flips 600 of 600', 'scan-out flips 0 of 600').Replace('align/gated 0/0/0/0/0/0/0', 'align/gated 0/0/0/0/600/0/0').Replace('vidpn flip on: 4600', 'vidpn flip on: 4000')
    Expect 'two-line driver, refusal named' (Judge $w1 $wGated 'scanout-flip-1920x1200') 'VERDICT refused.*admit_segment 600'
    # The three 0.7.209.1 witnesses in the "not reached" verdict: the handshake state, whether a buffer was ever
    # created for scan-out, and what the OS asked for. Each is reported only when the driver carries it.
    Expect 'not reached names the handshake' (Judge $w1 $wQuiet 'scanout-flip-1920x1200') 'DirectFlip handshake off'
    Expect 'not reached, no scan-out create' (Judge $w1 $wQuiet 'scanout-flip-1920x1200') 'no buffer was ever created for scan-out'
    $wCreated = $wQuiet.Replace('v3 0/0', 'v3 3/0').Replace('handshake off', 'handshake on')
    Expect 'not reached, buffer created' (Judge $w1 $wCreated 'scanout-flip-1920x1200') 'the compositor kept the source'
    Expect 'not reached, handshake on' (Judge $w1 $wCreated 'scanout-flip-1920x1200') 'its refusal is its own'
    Expect 'not reached names the flip flags' (Judge $w1 $wCreated 'scanout-flip-1920x1200') 'independent-flip exclusive'
    # BD-403: the presents without a context are on their own line, and the verdict adds them only when both reads
    # carry it. A driver without the line (all samples above) gets no such sentence.
    $line = "`nwddm summary: contextless presents (driver-wide) {0}, redirected {1}, refused 0"
    Expect 'contextless presents added' (Judge ($w1 + ($line -f 10, 10)) ($wCreated + ($line -f 310, 310)) 'scanout-flip-1920x1200') 'and 300 more went through the desktop without a context'
    if ((Judge $w1 $wCreated 'scanout-flip-1920x1200') -match 'without a context') {
        $failures++; Write-Host 'FAIL driver without the contextless line: the verdict claimed a contextless count'
    }
    # An older driver carries none of the three: the verdict stands and says nothing it cannot know.
    Expect 'older driver, no witness lines' (Judge $v1 $v1 'scanout-flip-1920x1200') 'VERDICT not reached'
    if ((Judge $v1 $v1 'scanout-flip-1920x1200') -match 'DirectFlip handshake|created for scan-out|independent-flip') {
        $failures++; Write-Host 'FAIL older driver: the verdict claimed a witness the driver does not print'
    } else { Write-Host 'ok   older driver claims no witness' }
    # The arm a list names. The off switch wins over an on in the same list, as it does in the shell.
    foreach ($case in @(@('scanout-flip-off', 'control'), @('scanout-flip', 'scanout'), @('scanout-flip-1920x1200', 'scanout'),
                        @('replay-log, scanout-flip', 'scanout'), @('scanout-flip,scanout-flip-off', 'control'),
                        @('', ''), @('replay-log', ''), @('scanout-flip-1920', ''), @('scanout-flipper', ''))) {
        $got = Get-Arm $case[0]
        if ($got -ne $case[1]) { $failures++; Write-Host "FAIL arm of '$($case[0])': '$got', expected '$($case[1])'" }
        else { Write-Host "ok   arm of '$($case[0])' is '$($case[1])'" }
    }
    # A list that names no arm is refused before anything runs.
    try { & $PSCommandPath -SelfTest:$false -Client $PSCommandPath -Cli $PSCommandPath -Directory (Join-Path $env:TEMP 'scanout-selftest-unused') -Experiment 'replay-log' | Out-Null
          $failures++; Write-Host 'FAIL a list without an arm was accepted' }
    catch { if ($_.Exception.Message -match 'name the arm') { Write-Host 'ok   a list without an arm is refused' }
            else { $failures++; Write-Host "FAIL a list without an arm: $($_.Exception.Message)" } }
    Write-Host ("scanout-trial self-test: {0} failure(s)" -f $failures)
    if ($failures) { exit 1 } else { exit 0 }
}

$before = Read-Counters 'before'
Write-Host "before: $($before.values | ConvertTo-Json -Compress)"

# The operator's switch, and whether it is in effect. The driver latches EnableDirectFlipHandshake at the
# adapter start, so this script must not write it: a write here would read as armed while the running driver
# still answers "off", and the scan-out arm would be judged against a compositor nobody had offered the flip
# to. It is read, compared with what the driver publishes, and said out loud before the client starts.
$stateText = & $Cli state get EnableDirectFlipHandshake 2>&1 | Out-String
if ($LASTEXITCODE -ne 0) { throw "Shared state read failed: $stateText" }
$stateValue = Convert-ScanoutState $stateText
$setting = [uint32]$stateValue.value
$published = if ($before.values.Contains('directflip_handshake')) { $before.values['directflip_handshake'] } else { 'unknown' }
# The common client resolves the effective setting. Errors cannot authorize a default.
$handshakeNote = "EnableDirectFlipHandshake $setting ($($stateValue.source)), driver publishes $published"
if ($Arm -and $published -eq 'off') {
    $handshakeNote += $(if ($null -ne $setting -and $setting -eq 0) {
                            ' - CLOSED BY THE OPERATOR: this arm can only end "not reached"; remove the value or set it to 1 and restart the adapter' }
                        else { ' - the switch is open, so a start-latched input refused: read the "DirectFlip handshake inputs" line of the kernel log (EnableVidPnFlip, VRAM, alignment, POST geometry)' })
}
Write-Host "handshake: $handshakeNote"

# The client's environment travels in the wrapper the task runs, because a scheduled task does not inherit this
# session's variables. Written with ASCII and no quoting surprises: paths on this lab have no spaces.
$stdout = Join-Path $root 'client.out'
$stderr = Join-Path $root 'client.err'
$wrapper = Join-Path $root 'run-client.cmd'
$lines = @('@echo off')
# Cleared, not set: the environment would win over the profile in a lab shell, and a release shell ignores it.
$lines += 'set AMDGPU_WDDM_D3D12_EXPERIMENT='
$lines += "set AMDGPU_WDDM_D3D12_FLIP_FRAMES=$Frames"
$lines += "set AMDGPU_WDDM_D3D12_FLIP_BUFFERS=$Buffers"
if ($Format) { $lines += "set AMDGPU_WDDM_D3D12_FLIP_FORMAT=$Format" }
if ($Chain) { $lines += "set AMDGPU_WDDM_D3D12_FLIP_CHAIN=$Chain" }
if ($PeriodMs) { $lines += "set AMDGPU_WDDM_D3D12_FLIP_PERIOD_MS=$PeriodMs" }
foreach ($pair in $ClientEnvironment) {
    if ($pair -notmatch '^[A-Za-z_][A-Za-z0-9_]*=') { throw "ClientEnvironment entry is not NAME=VALUE: $pair" }
    $lines += "set $pair"
}
$lines += "`"$Client`" --interactive `"$root`" --deadline $Seconds > `"$stdout`" 2> `"$stderr`""
$lines += 'echo client_exit %ERRORLEVEL%>> "' + $stdout + '"'
Set-Content -LiteralPath $wrapper -Value $lines -Encoding ascii

$pausedByUs = $false
if ($OverlayPause -and -not (Test-Path -LiteralPath $OverlayPause)) {
    $parent = Split-Path -Parent $OverlayPause
    if (Test-Path -LiteralPath $parent) {
        Set-Content -LiteralPath $OverlayPause -Value "scanout-trial $([DateTime]::UtcNow.ToString('o'))" -Encoding ascii
        $pausedByUs = $true
    }
}
# The arm as the client's application profile, in the 64-bit view the installer and the shells use. What was
# there before is put back in the finally block below, so a profile of the operator's survives the trial.
$profileName = [IO.Path]::GetFileName($Client)
$profilePath = 'SOFTWARE\amdgpu-wddm\D3D12\Applications\' + $profileName
$hklm = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, [Microsoft.Win32.RegistryView]::Registry64)
$existingKey = $hklm.OpenSubKey($profilePath)
$profileKeyExisted = $null -ne $existingKey
$profilePrevious = if ($existingKey) { $existingKey.GetValue('Experiment', $null) } else { $null }
if ($existingKey) { $existingKey.Close() }
$started = Get-Date
$deadline = $started.AddSeconds($Seconds + 20)
$action = New-ScheduledTaskAction -Execute $wrapper -WorkingDirectory $root
$principal = New-ScheduledTaskPrincipal -UserId $User -LogonType Interactive -RunLevel Limited
Register-ScheduledTask -TaskName $TaskName -Action $action -Principal $principal -Force | Out-Null
$taskState = 'not started'
try {
    $profileKey = $hklm.CreateSubKey($profilePath)
    $profileKey.SetValue('Experiment', $Experiment, [Microsoft.Win32.RegistryValueKind]::String)
    $profileKey.Close()
    Write-Host "profile: HKLM\$profilePath Experiment = $Experiment"
    Start-ScheduledTask -TaskName $TaskName
    $sequence = 0
    foreach ($command in 'create-device', 'create-queue', 'copy', 'status', 'exit') {
        $sequence++
        & (Join-Path $here 'controller.ps1') -Directory $root -Sequence $sequence -Command $command | Out-Null
        $result = Join-Path $root ('result-{0:d6}.json' -f $sequence)
        while (-not (Test-Path -LiteralPath $result) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 200 }
        if (-not (Test-Path -LiteralPath $result)) { throw "no receipt for $command within the trial's bound" }
        $receipt = Get-Content -LiteralPath $result -Raw | ConvertFrom-Json
        Write-Host ("{0}: success {1} hr {2}" -f $command, $receipt.success, $receipt.hr)
        if (-not $receipt.success -and $command -ne 'status') { break }
    }
} finally {
    # A fullscreen window must never outlive its trial on the operator's screen, and neither may the task.
    while ((Get-Date) -lt $deadline) {
        $task = Get-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
        if (-not $task -or $task.State -ne 'Running') { break }
        Start-Sleep -Milliseconds 300
    }
    $task = Get-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
    if ($task) {
        $taskState = [string]$task.State
        if ($task.State -eq 'Running') { Stop-ScheduledTask -TaskName $TaskName; Write-Host 'client did not exit; task stopped' }
        Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false
    }
    Get-Process -Name ([IO.Path]::GetFileNameWithoutExtension($Client)) -ErrorAction SilentlyContinue |
        ForEach-Object { Stop-Process -Id $_.Id -Force; Write-Host "stopped leftover client $($_.Id)" }
    if ($pausedByUs) { Remove-Item -LiteralPath $OverlayPause -ErrorAction SilentlyContinue }
    if (-not $profileKeyExisted) { $hklm.DeleteSubKeyTree($profilePath, $false) }
    else {
        $profileKey = $hklm.OpenSubKey($profilePath, $true)
        if ($null -eq $profilePrevious) { $profileKey.DeleteValue('Experiment', $false) }
        else { $profileKey.SetValue('Experiment', $profilePrevious, [Microsoft.Win32.RegistryValueKind]::String) }
        $profileKey.Close()
    }
    $hklm.Close()
}
$exitLine = if (Test-Path -LiteralPath $stdout) { (Select-String -LiteralPath $stdout -Pattern 'client_exit (\d+)' | Select-Object -Last 1) } else { $null }
$exit = if ($exitLine) { [int]$exitLine.Matches[0].Groups[1].Value } else { -1 }

# The counters are read after the client's process is gone, so no flip of this trial is still in flight.
$after = Read-Counters 'after'
Write-Host "after: $($after.values | ConvertTo-Json -Compress)"

$delta = [ordered]@{}
$missing = @()
foreach ($key in $patterns.Keys) {
    foreach ($name in $patterns[$key].names) {
        if (Has-Counter $before $after $name) { $delta[$name] = $after.values[$name] - $before.values[$name] }
        elseif ($after.values.Contains($name) -and $after.values[$name] -is [string]) { }  # a text field, e.g. vidpn_state
        else { $missing += $name }
    }
}
$session = Join-Path $root 'session.json'
$trace = Join-Path $root 'trace.jsonl'
function Trace-Line { param([string]$Pattern)
    if (Test-Path -LiteralPath $trace) { (Select-String -LiteralPath $trace -Pattern $Pattern | Select-Object -Last 1).Line } else { $null } }
$trialResult = [pscustomobject]@{
    schema       = 2
    utc          = $started.ToUniversalTime().ToString('o')
    client       = (Get-FileHash -LiteralPath $Client).Hash
    experiment   = $Experiment
    experiment_source = "profile HKLM\$profilePath"
    arm          = $armName
    seconds      = $Seconds
    frames       = $Frames
    buffers      = $Buffers
    format       = $(if ($Format) { [int]$Format } else { 87 })
    chain        = $(if ($Chain) { $Chain } else { 'output' })
    period_ms    = $PeriodMs
    task_state   = $taskState
    exit_code    = $exit
    session      = if (Test-Path -LiteralPath $session) { Get-Content -LiteralPath $session -Raw | ConvertFrom-Json } else { $null }
    plan         = Trace-Line 'Flip plan:'
    flip_result  = Trace-Line 'Fullscreen flip:'
    statistics   = Trace-Line 'Presented \d+ refused'
    render_window = Trace-Line 'Render window'
    before       = $before.values
    after        = $after.values
    delta        = $delta
    missing      = $missing
    handshake    = $handshakeNote
}
$trialResult | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $Report -Encoding ascii
Write-Host "delta: $($delta | ConvertTo-Json -Compress)"
Write-Host "report: $Report"

Write-Verdict $before $after $delta $Arm | ForEach-Object { Write-Host $_ }
if ($exit -ne 0) { exit 1 }
