# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#Requires -Version 7.0
# The checks of a release that a package round used to meet minutes into a flavour step (BD-603), and that a
# registration used to leave for the package to find (BD-565). One function for each, and one implementation of
# each: build-release.ps1 calls them where its own checks were, so that it still fails closed when it is called
# directly; build-release-set.ps1 calls all three at the start of a package round, before the setup window and
# every flavour step, and the source flavour gate again at -Register, before it writes the rows.
#
#   Get-ReleaseNotesFailures  -NotesDir <docs\testing\release-notes> -Version <version>
#   Get-SourceFlavourFailures -Repo <repository> -Root <workspace> -Manifest <release-sources.json>
#                             -Flavour release|lab -Selection <file> -GateOut <dir> [-Python <python.exe>]
#   Get-EfiStageFailures      -KitDir <-EfiKitDir> -PinnedStage <the file the efi-stage row pins> [-Python <exe>]
#   Get-MarkerGuardFailures   -Repo <repository> -GateOut <dir> [-Pwsh <pwsh.exe>]
#   Get-BothLinesFailures     -Sources <flavour selection> -Root <workspace> -GateOut <dir> [-Pwsh <pwsh.exe>]
#   Get-HardwareSmokeFailures -Receipt <hardware-smoke.json> -Sources <flavour selection> -Root <workspace>
#                             [-Python <exe>]   (the package round only: the receipt belongs to a set directory)
#   Format-PreflightFailures  <failures> <what>
#
# Each check returns the lines of what it found, @() when there is nothing, and throws nothing: a caller collects
# the failures of every check and names each of them in one message (Format-PreflightFailures), instead of
# stopping at the first. A caller that wants the old behaviour throws on the first line itself.
. (Join-Path $PSScriptRoot 'headless.ps1')
. (Join-Path $PSScriptRoot 'package-identity.ps1')   # Get-PeImageHash (image_identity.py), the one image hash

# The sections of the release checklist that the setup window shows (GUI plan WU-044, C16).
$script:NotesSections = @('New', 'Fixed', 'Known issues', 'Settings affected')

function Get-ReleaseNotesFailures([string]$NotesDir, [string]$Version) {
    $found = [Collections.Generic.List[string]]::new()
    $notes = Join-Path $NotesDir "$Version.md"
    if (-not (Test-Path -LiteralPath $notes)) {
        $found.Add("no release notes for ${Version}: $notes")
        return @($found)
    }
    $text = Get-Content -LiteralPath $notes -Raw
    foreach ($h in $script:NotesSections) {
        if ($text -notmatch ('(?m)^## ' + [regex]::Escape($h) + '\s*$')) {
            $found.Add("release notes $notes lack the section '## $h'")
        }
    }
    # The notes ship as RELEASE-NOTES.md and the setup window shows them, so they may not send a tester to a path
    # this package does not have: setup.exe sits in the top folder of the unpacked release and everything else in
    # files\ (the setup path of the notes up to 0.7.216.100-tester.28 is gone).
    if ($text -match 'setup\\amdgpu_wddm_setup\.exe') {
        $found.Add("release notes $notes still name setup\amdgpu_wddm_setup.exe: a tester double-clicks setup.exe " +
                   'in the unpacked folder, and the command line is files\install.cmd')
    }
    return @($found)
}

# BD-167: the flavour gate on the files the rows of one flavour pin, before anything is copied. -Manifest is a
# release-sources.json of both flavours; release_flavour.py writes the selection of -Flavour to -Selection (the
# caller reads it afterwards) and tools\quality\flavour_gate.py of -Repo judges the files it pins under -Root.
# Returns one line per FAIL of the gate, with the summary line, each naming the flavour.
function Get-SourceFlavourFailures {
    param(
        [Parameter(Mandatory)][string]$Repo,
        [Parameter(Mandatory)][string]$Root,
        [Parameter(Mandatory)][string]$Manifest,
        [Parameter(Mandatory)][ValidateSet('release', 'lab')][string]$Flavour,
        [Parameter(Mandatory)][string]$Selection,
        [Parameter(Mandatory)][string]$GateOut,
        [string]$Python
    )
    if (-not $Python) { $Python = (Get-Command python -ErrorAction SilentlyContinue | Select-Object -First 1).Source }
    if (-not $Python) { return @("flavour gate on the source pins ($Flavour): no python on PATH") }
    [void][IO.Directory]::CreateDirectory((Split-Path ([IO.Path]::GetFullPath($Selection))))
    try {
        $selected = Invoke-Headless -File $Python -Arguments @((Join-Path $PSScriptRoot 'release_flavour.py'),
            '--sources', $Manifest, '--flavour', $Flavour, '--out', $Selection) -TimeoutSeconds 30
    } catch { return @("flavour input selection ($Flavour): $($_.Exception.Message)") }
    if ($selected.code -ne 0) { return @("flavour input selection ($Flavour): $($selected.text.Trim())") }
    try {
        $gate = Invoke-Headless -File $Python -Arguments @('-I', (Join-Path $Repo 'tools\quality\flavour_gate.py'),
            '--flavour', $Flavour, '--sources', $Selection, '--root', $Root, '--out', $GateOut) -TimeoutSeconds 600
    } catch { return @("flavour gate on the source pins ($Flavour): $($_.Exception.Message)") }
    $lines = @($gate.text -split "`r?`n" | Where-Object { $_ -match '^(FAIL|flavour gate: )' })
    if ($gate.code -ne 0) {
        $named = @(if ($lines.Count) { $lines } else { $gate.text.Trim() })
        return @($named | ForEach-Object { "flavour gate on the source pins ($Flavour): $_" })
    }
    $summary = @($lines | Where-Object { $_ -like 'flavour gate: *' })
    if ($summary.Count) { Write-Host ('  ' + $summary[-1]) }
    return @()
}

# A signed Nagi EFI kit (package-efi-kit.ps1 output) replaces the staged payload\efi\bc250-stage.efi, so its binary
# must carry the exact PE image identity of the file that the efi-stage row pins. The caller gives that file: the
# registered source before the round, the staged copy inside build-release.ps1.
function Get-EfiStageFailures([string]$KitDir, [string]$PinnedStage, [string]$Python) {
    $kitStage = Join-Path $KitDir 'bc250-stage.efi'
    $found = [Collections.Generic.List[string]]::new()
    foreach ($f in $kitStage, $PinnedStage) {
        if (-not (Test-Path -LiteralPath $f -PathType Leaf)) {
            $found.Add("-EfiKitDir bc250-stage.efi image identity: $f is not there")
        }
    }
    if ($found.Count) { return @($found) }
    try {
        $pinnedImg = Get-PeImageHash $PinnedStage $Python
        $kitImg = Get-PeImageHash $kitStage $Python
    } catch { return @("-EfiKitDir bc250-stage.efi image identity: $($_.Exception.Message)") }
    if ($kitImg -ne $pinnedImg) {
        return @("-EfiKitDir bc250-stage.efi PE image identity $kitImg does not match pinned release-sources.json " +
                 "image identity $pinnedImg (rebuild and re-sign the EFI kit from the pinned efi-stage artifact)")
    }
    Write-Host ('  efi kit: bc250-stage.efi PE image identity matches pinned source ({0})' -f $kitImg.Substring(0, 12))
    return @()
}

# A release gate that is a host script of this directory: it prints its own findings and exits non-zero when it has
# one. The two below read this repository and the commits that the source pins name, and no package byte, so a
# package round can run them at its start (round 5 of tester.39v10 stopped at the marker guard in both flavours,
# 13 minutes in). Returns the finding lines of the runner, each named by its gate.
function Get-GateRunnerFailures {
    param(
        [Parameter(Mandatory)][string]$Runner,
        [string[]]$Arguments = @(),
        [Parameter(Mandatory)][string]$What,
        [int]$TimeoutSeconds = 600,
        [string]$Pwsh
    )
    if (-not $Pwsh) { $Pwsh = (Get-Process -Id $PID).Path }
    if (-not (Test-Path -LiteralPath $Runner -PathType Leaf)) { return @("${What}: no runner at $Runner") }
    try {
        $run = Invoke-Headless -File $Pwsh -Arguments (@('-NoProfile', '-File', $Runner) + $Arguments) -TimeoutSeconds $TimeoutSeconds
    } catch { return @("${What}: $($_.Exception.Message)") }
    $all = @($run.text -split "`r?`n")
    if ($run.code -ne 0) {
        # GONE (marker guard), FAIL and STALE (both lines) are the findings; the rest of the log is the gate's own
        # header and its accepted entries. Without a finding line the last lines of the log go in, so that a gate
        # which fails for another reason still says why.
        $named = @($all | Where-Object { $_ -match '^\s*(GONE|FAIL|STALE|ERROR)\b' })
        if (-not $named.Count) { $named = @($all | Where-Object { $_.Trim() } | Select-Object -Last 3) }
        return @($named | ForEach-Object { "${What}: $($_.Trim())" })
    }
    Write-Host (($all | Where-Object { $_.Trim() }) -join "`n")
    return @()
}

# No fix lost its comment on the way into this release (test-marker-guard.ps1). A train merge or a rebase can drop a
# fix together with the host tests that covered it, and then nothing else notices.
function Get-MarkerGuardFailures([string]$Repo, [string]$GateOut, [string]$Pwsh) {
    return Get-GateRunnerFailures -Runner (Join-Path $PSScriptRoot 'test-marker-guard.ps1') `
        -Arguments @('-Repo', $Repo, '-Out', $GateOut) -What 'marker guard' -TimeoutSeconds 600 -Pwsh $Pwsh
}

# BD-204: a fix marker on one RADV WDDM line of this release and not on the other (test-winsys-lines.ps1), read from
# the Mesa commits that the rows of -Sources pin.
function Get-BothLinesFailures([string]$Sources, [string]$Root, [string]$GateOut, [string]$Pwsh) {
    return Get-GateRunnerFailures -Runner (Join-Path $PSScriptRoot 'test-winsys-lines.ps1') `
        -Arguments @('-Sources', $Sources, '-Root', $Root, '-Out', $GateOut) -What 'both lines' `
        -TimeoutSeconds 300 -Pwsh $Pwsh
}

# One device of each user-mode API, made on a board with the files of this release (BD-606). No other check of a round
# runs the driver: a Mesa that gave no D3D12 device passed every host gate of tester.39v10 and a complete package
# round, and only the installation on the board showed it. -Receipt is hardware-smoke.json of the set directory, which
# the test on the board writes:
#   { "kind": "hardware-smoke", "schema": 1, "gpu_faults": 0,
#     "apis": [ { "api": "d3d12-x64", "result": "PASS", "detail": "<text>",
#                 "loaded": [ { "file": "<name>", "image_sha256": "<PE image hash>" } ] } ] }
# "loaded" holds the driver files that the test process had in memory. The comparison uses the PE image hash, because
# the package signs the files and the set does not.
$script:HardwareSmokeFiles = [ordered]@{
    'd3d12-x64'  = @('payload/d3d12/amdgpu_wddm_d3d12.dll', 'payload/d3d12/amdgpu_wddm_vkd3d.dll', 'payload/d3d12/amdgpu_wddm_radv.dll')
    'd3d12-x86'  = @('payload/wow64/d3d12/amdgpu_wddm_d3d12.dll', 'payload/wow64/d3d12/amdgpu_wddm_vkd3d.dll', 'payload/wow64/d3d12/amdgpu_wddm_radv.dll')
    'd3d11-x64'  = @('payload/d3d11/amdgpu_wddm_d3d11.dll', 'payload/d3d11/amdgpu_wddm_dxvk.dll', 'payload/d3d11/amdgpu_wddm_radv.dll')
    'd3d11-x86'  = @('payload/wow64/d3d11/amdgpu_wddm_d3d11.dll', 'payload/wow64/d3d11/amdgpu_wddm_dxvk.dll', 'payload/wow64/d3d11/amdgpu_wddm_radv.dll')
    'vulkan-x64' = @('payload/vulkan/vulkan_radeon.dll')
    'vulkan-x86' = @('payload/wow64/vulkan/vulkan_radeon.dll')
}

function Get-HardwareSmokeFailures {
    param(
        [Parameter(Mandatory)][string]$Receipt,
        [Parameter(Mandatory)][string]$Sources,
        [Parameter(Mandatory)][string]$Root,
        [string]$Python
    )
    $what = 'hardware smoke'
    if (-not (Test-Path -LiteralPath $Receipt -PathType Leaf)) {
        return @("${what}: no receipt $Receipt. Make a device of each API on a board with the files of this set first")
    }
    try { $doc = Get-Content -LiteralPath $Receipt -Raw | ConvertFrom-Json } catch { return @("${what}: $Receipt does not parse: $($_.Exception.Message)") }
    if ($doc.kind -cne 'hardware-smoke' -or $doc.schema -ne 1) { return @("${what}: $Receipt is not a hardware-smoke receipt of schema 1") }
    $found = [Collections.Generic.List[string]]::new()
    $rows = @((Get-Content -LiteralPath $Sources -Raw | ConvertFrom-Json).files)
    $images = @{}   # one hash for each source file: the hosted RADV of one architecture serves two APIs
    foreach ($api in $script:HardwareSmokeFiles.Keys) {
        $loaded = @()
        $run = @($doc.apis | Where-Object { $_.api -ceq $api })
        $ran = $run.Count -eq 1 -and $run[0].result -ceq 'PASS'
        if ($run.Count -ne 1) { $found.Add("${what}: $api was not tested") }
        elseif (-not $ran) { $found.Add("${what}: $api $($run[0].result): $($run[0].detail)") }
        else { $loaded = @($run[0].loaded | ForEach-Object { "$($_.image_sha256)".ToUpperInvariant() }) }
        foreach ($path in $script:HardwareSmokeFiles[$api]) {
            $row = @($rows | Where-Object { $_.path -ceq $path })
            if ($row.Count -ne 1) { $found.Add("${what}: $($row.Count) rows of $path, 1 expected"); continue }
            if (-not $ran) { continue }
            $source = Join-Path $Root ($row[0].source -replace '/', '\')
            if (-not $images.ContainsKey($source)) {
                try { $images[$source] = Get-PeImageHash $source $Python } catch { $images[$source] = "($($_.Exception.Message))" }
            }
            if ($loaded -cnotcontains $images[$source]) {
                $found.Add("${what}: $api ran without $path of this release (image $($images[$source]))")
            }
        }
    }
    if ([int]$doc.gpu_faults) { $found.Add("${what}: $([int]$doc.gpu_faults) GPU fault(s) in the run") }
    if (-not $found.Count) { Write-Host "  hardware smoke: PASS, $($script:HardwareSmokeFiles.Count) APIs with the files of this release ($($doc.finished_utc))" }
    return @($found)
}
function Format-PreflightFailures($Failures, [string]$What) {
    $lines = @(@($Failures) | ForEach-Object { "  $_" })
    return "$(@($Failures).Count) check(s) of $What failed, and a later step would refuse each of them:`n" +
        ($lines -join "`n")
}

Export-ModuleMember -Function Get-ReleaseNotesFailures, Get-SourceFlavourFailures, Get-EfiStageFailures,
    Get-GateRunnerFailures, Get-MarkerGuardFailures, Get-BothLinesFailures, Get-HardwareSmokeFailures, Format-PreflightFailures
