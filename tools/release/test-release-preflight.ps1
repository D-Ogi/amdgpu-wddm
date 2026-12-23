# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#Requires -Version 7.0
# Host test of ReleasePreflight.psm1 (BD-603, BD-565, BD-606): the checks that a package round used to meet minutes into a
# flavour step, each one its own function, every failure of a check reported (not only the first), and the call
# sites in build-release-set.ps1 and build-release.ps1.
#   pwsh -File tools\release\test-release-preflight.ps1 -Out <dir>      (the 'release-preflight' gate of quick.ps1)
param([Parameter(Mandatory)][string]$Out)
$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'ReleasePreflight.psm1') -Force
$base = Join-Path ([IO.Path]::GetFullPath($Out)) ('release-preflight-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
$version = '0.7.216.999-tester.99'
$passed = 0
function Assert([bool]$Ok, [string]$What) { if (-not $Ok) { throw "FAIL: $What" }; $script:passed++ }
function New-File([string]$Path, [string]$Text) { New-Item -ItemType Directory -Force (Split-Path $Path) | Out-Null; [IO.File]::WriteAllText($Path, $Text) }
function New-Notes([string]$Path, [string[]]$Sections, [string]$Extra = '') {
    $text = "# Release $version`n`n" + (@($Sections | ForEach-Object { "## $_`n`n- a line`n" }) -join "`n") + $Extra
    New-File $Path $text
}
$allSections = @('New', 'Fixed', 'Known issues', 'Settings affected')
$python = (Get-Command python -CommandType Application | Select-Object -First 1).Source

# ---------------------------------------------------------------------------------------------------------------
# 1. The release notes of this version (build-release.ps1 threw for them after the gates: BD-603 case 1).
$notesDir = Join-Path $base 'notes'
New-Notes (Join-Path $notesDir "$version.md") $allSections
Assert ((Get-ReleaseNotesFailures -NotesDir $notesDir -Version $version).Count -eq 0) 'complete notes pass'
$missing = @(Get-ReleaseNotesFailures -NotesDir $notesDir -Version '0.7.216.999-tester.98')
Assert ($missing.Count -eq 1 -and $missing[0].Contains('0.7.216.999-tester.98.md')) 'notes of another version are missing, by name'
New-Notes (Join-Path $notesDir "$version.md") @('New', 'Known issues')
$short = @(Get-ReleaseNotesFailures -NotesDir $notesDir -Version $version)
Assert ($short.Count -eq 2) "every missing section, not only the first: $($short.Count)"
Assert (($short -join ' ').Contains("'## Fixed'") -and ($short -join ' ').Contains("'## Settings affected'")) 'each missing section by name'
New-Notes (Join-Path $notesDir "$version.md") $allSections "`nRun setup\amdgpu_wddm_setup.exe`n"
$oldPath = @(Get-ReleaseNotesFailures -NotesDir $notesDir -Version $version)
Assert ($oldPath.Count -eq 1 -and $oldPath[0].Contains('setup\amdgpu_wddm_setup.exe')) 'the setup path of the old package is refused'
New-Notes (Join-Path $notesDir "$version.md") @('New') "`nRun setup\amdgpu_wddm_setup.exe`n"
Assert (@(Get-ReleaseNotesFailures -NotesDir $notesDir -Version $version).Count -eq 4) 'three missing sections and the old path, all four'
New-Notes (Join-Path $notesDir "$version.md") $allSections

# ---------------------------------------------------------------------------------------------------------------
# 2. The source flavour gate of one flavour (BD-603 case 2, BD-565). The selection is the real release_flavour.py;
# the gate is a stub in a fake repository, so this test judges the call and its failure lines, not the gate itself
# (tools\quality\test_flavour_gate.py judges the gate).
$fakeRepo = Join-Path $base 'repo'
$stub = Join-Path $fakeRepo 'tools\quality\flavour_gate.py'
New-File $stub @'
import json
import pathlib
import sys

here = pathlib.Path(__file__).parent
spec = json.loads((here / 'stub.json').read_text(encoding='utf-8'))
(here / 'argv.json').write_text(json.dumps(sys.argv[1:]), encoding='utf-8')
for line in spec['lines']:
    print(line)
sys.exit(spec['code'])
'@
function Set-Stub([int]$Code, [string[]]$Lines) {
    New-File (Join-Path $fakeRepo 'tools\quality\stub.json') (@{ code = $Code; lines = @($Lines) } | ConvertTo-Json -Depth 4)
}
$rowsDoc = [ordered]@{ schema = 4; files = @(
        [ordered]@{ path = 'payload/kmd/bc250kmd.sys'; flavour = 'release'; source = 'artifacts/release/bc250kmd.sys' }
        [ordered]@{ path = 'payload/kmd/bc250kmd.sys'; flavour = 'lab'; source = 'artifacts/lab/bc250kmd.sys' }
        [ordered]@{ path = 'payload/kmd/bc250kmd.inf'; flavour = 'shared'; source = 'artifacts/release/bc250kmd.inf' }) }
$sourcesFile = Join-Path $base 'release-sources.json'
New-File $sourcesFile ($rowsDoc | ConvertTo-Json -Depth 6)
$gateArgs = @{ Repo = $fakeRepo; Root = $base; Manifest = $sourcesFile; Python = $python }
$selection = Join-Path $base 'work\selected-release.json'
$gateOut = Join-Path $base 'work\gate-release'

Set-Stub 0 @('flavour gate: PASS, flavour release, 2 file(s), 0 failure(s)')
$ok = @(Get-SourceFlavourFailures @gateArgs -Flavour release -Selection $selection -GateOut $gateOut)
Assert ($ok.Count -eq 0) "a gate that passes leaves no failure: $($ok -join '; ')"
Assert (Test-Path -LiteralPath $selection) 'the flavour selection is written for the caller'
$argv = @(Get-Content -LiteralPath (Join-Path $fakeRepo 'tools\quality\argv.json') -Raw | ConvertFrom-Json)
foreach ($expected in '--flavour', 'release', '--sources', $selection, '--root', $base, '--out', $gateOut) {
    Assert ($argv -contains $expected) "the gate is called with $expected"
}
Assert ((@(Get-Content -LiteralPath $selection -Raw | ConvertFrom-Json).flavour) -eq 'release') 'the selection carries its flavour'

Set-Stub 1 @('FAIL: payload/kmd/bc250kmd.sys: the release line carries BC250_SLICE_DEBUG',
             'FAIL: payload/d3d11/amdgpu_wddm_d3d11.dll: no name of this flavour',
             'flavour gate: FAIL, flavour lab, 2 file(s), 2 failure(s)')
$stale = @(Get-SourceFlavourFailures @gateArgs -Flavour lab -Selection (Join-Path $base 'work\selected-lab.json') -GateOut (Join-Path $base 'work\gate-lab'))
Assert ($stale.Count -eq 3) "every FAIL line and the summary, not only the first: $($stale.Count)"
Assert (($stale -join ' ').Contains('BC250_SLICE_DEBUG') -and ($stale -join ' ').Contains('amdgpu_wddm_d3d11.dll')) 'each failing slot by name'
Assert (@($stale | Where-Object { $_.Contains('(lab)') }).Count -eq $stale.Count) 'every line names its flavour'

Set-Stub 2 @('flavour gate: FAIL (closed): tools/quality/flavour_gate.json has no declaration for this slot')
$closed = @(Get-SourceFlavourFailures @gateArgs -Flavour release -Selection (Join-Path $base 'work\selected-closed.json') -GateOut (Join-Path $base 'work\gate-closed'))
Assert ($closed.Count -eq 1 -and $closed[0].Contains('FAIL (closed)')) 'a gate that fails closed is a failure too'

# A selection that release_flavour.py refuses (a slot without its lab row) is the step before the gate.
$oneFlavour = [ordered]@{ schema = 4; files = @(
        [ordered]@{ path = 'payload/kmd/bc250kmd.sys'; flavour = 'release'; source = 'artifacts/release/bc250kmd.sys' }) }
$oneFile = Join-Path $base 'release-sources-partial.json'
New-File $oneFile ($oneFlavour | ConvertTo-Json -Depth 6)
Set-Stub 0 @('flavour gate: PASS, flavour lab, 1 file(s), 0 failure(s)')
$badSelection = @(Get-SourceFlavourFailures -Repo $fakeRepo -Root $base -Manifest $oneFile -Python $python -Flavour lab `
        -Selection (Join-Path $base 'work\selected-bad.json') -GateOut (Join-Path $base 'work\gate-bad'))
Assert ($badSelection.Count -eq 1 -and $badSelection[0].Contains('flavour input selection')) 'a refused selection is one failure of its own'

# ---------------------------------------------------------------------------------------------------------------
# 3. The PE image identity of an -EfiKitDir stage against the file its row pins (BD-603 case 3). pwsh.exe stands in
# for the signed stage: the check reads image identities, not EFI semantics.
$pe = (Get-Process -Id $PID).Path
$kit = Join-Path $base 'kit'
New-Item -ItemType Directory -Force $kit | Out-Null
$pinned = Join-Path $base 'pinned\bc250-stage.efi'
New-Item -ItemType Directory -Force (Split-Path $pinned) | Out-Null
Copy-Item -LiteralPath $pe -Destination $pinned
Copy-Item -LiteralPath $pe -Destination (Join-Path $kit 'bc250-stage.efi')
Assert (@(Get-EfiStageFailures -KitDir $kit -PinnedStage $pinned -Python $python).Count -eq 0) 'the same image passes'
# One byte of the first section, as test-signing-identity.ps1 changes it: the headers stay parseable.
$bytes = [IO.File]::ReadAllBytes($pinned)
$peAt = [BitConverter]::ToInt32($bytes, 0x3c)
$section = $peAt + 24 + [BitConverter]::ToUInt16($bytes, $peAt + 20)
$raw = [BitConverter]::ToUInt32($bytes, $section + 20)
Assert ($raw -gt ($section + 40) -and $raw -lt $bytes.Length) 'the fixture has a readable section layout'
$bytes[$raw] = $bytes[$raw] -bxor 1
[IO.File]::WriteAllBytes((Join-Path $kit 'bc250-stage.efi'), $bytes)
$mismatch = @(Get-EfiStageFailures -KitDir $kit -PinnedStage $pinned -Python $python)
Assert ($mismatch.Count -eq 1 -and $mismatch[0].Contains('PE image identity')) 'a changed stage is refused by its image identity'
Assert ($mismatch[0] -match '[0-9A-F]{64}.*[0-9A-F]{64}') 'the failure names both identities'
Remove-Item -LiteralPath (Join-Path $kit 'bc250-stage.efi')
$absent = @(Get-EfiStageFailures -KitDir $kit -PinnedStage $pinned -Python $python)
Assert ($absent.Count -eq 1 -and $absent[0].Contains('bc250-stage.efi')) 'a kit without the stage is a failure, not an exception'

# ---------------------------------------------------------------------------------------------------------------
# 4. One message names every failure (the BD-272 style).
$message = Format-PreflightFailures @('no release notes for X', 'flavour gate on the source pins (lab): FAIL: a', 'efi: no') 'the package round'
Assert ($message.Contains('3 check(s)') -and $message.Contains('the package round')) 'the message counts the failures and names the step'
foreach ($line in 'no release notes for X', 'FAIL: a', 'efi: no') { Assert ($message.Contains($line)) "the one message names '$line'" }

# ---------------------------------------------------------------------------------------------------------------
# 5. The two gates that read only this repository and the commits its source pins name: the marker guard and the
# both-lines gate (BD-603; package round 5 of tester.39v10 stopped in both flavours 13 minutes in, at the marker
# guard). A stub runner stands in for the host script, so this judges the call and the lines it reports; the guards
# themselves have marker_guard.py and its own tests.
$runner = Join-Path $base 'stub-gate.ps1'
New-File $runner @'
param([string]$Repo, [string]$Sources, [string]$Root, [string]$Out)
$spec = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'stub-gate.json') -Raw | ConvertFrom-Json
@{ repo = $Repo; sources = $Sources; root = $Root; out = $Out } | ConvertTo-Json |
    Set-Content -LiteralPath (Join-Path $PSScriptRoot 'stub-gate-argv.json')
foreach ($l in $spec.lines) { $l }
exit $spec.code
'@
function Set-Gate([int]$Code, [string[]]$Lines) {
    New-File (Join-Path $base 'stub-gate.json') (@{ code = $Code; lines = @($Lines) } | ConvertTo-Json -Depth 4)
}
Set-Gate 0 @('marker guard: head HEAD in <repo>', 'PASS: marker guard, no GONE anchor')
$gateOk = @(Get-GateRunnerFailures -Runner $runner -Arguments @('-Repo', $base, '-Out', (Join-Path $base 'gate-out')) -What 'marker guard')
Assert ($gateOk.Count -eq 0) "a gate that passes leaves no failure: $($gateOk -join '; ')"
$sent = Get-Content -LiteralPath (Join-Path $base 'stub-gate-argv.json') -Raw | ConvertFrom-Json
Assert ($sent.repo -eq $base -and $sent.out -eq (Join-Path $base 'gate-out')) 'the runner is given its arguments'
# A dropped fix comment: the round must stop, and the failure must name the id and its file.
Set-Gate 1 @('marker guard: head HEAD in <repo>',
             '  anchors in head 4120; GONE 1, REWORDED 0, CHANGED 0',
             '  GONE     BD-071   driver/kmd/dcn_surface.c: 2 in tester.39v9, 1 in head',
             'marker guard: a fix lost its comment (GONE above)')
$gone = @(Get-GateRunnerFailures -Runner $runner -Arguments @('-Repo', $base, '-Out', (Join-Path $base 'gate-out')) -What 'marker guard')
Assert ($gone.Count -eq 1) "the GONE line, not the whole log: $($gone.Count)"
Assert ($gone[0].Contains('marker guard:') -and $gone[0].Contains('BD-071') -and $gone[0].Contains('dcn_surface.c')) 'the failure names the gate, the id and the file'
Set-Gate 1 @('both lines: mesa-wddm; hosted 46464220, system 735969fe',
             '  FAIL     BD-072 is on hosted (radv_pipeline.c) and not on system: port the fix, or add an entry',
             '  STALE    accept entry BD-070 no longer matches a difference')
$lines = @(Get-GateRunnerFailures -Runner $runner -Arguments @('-Root', $base, '-Out', (Join-Path $base 'gate-out2')) -What 'both lines')
Assert ($lines.Count -eq 2) "every FAIL and STALE line: $($lines.Count)"
Assert (@($lines | Where-Object { $_.StartsWith('both lines: ') }).Count -eq 2) 'every line names its gate'
$noRunner = @(Get-GateRunnerFailures -Runner (Join-Path $base 'absent.ps1') -What 'marker guard')
Assert ($noRunner.Count -eq 1 -and $noRunner[0].Contains('absent.ps1')) 'a runner that is not there is a failure, not an exception'
# The two named checks run the real host scripts of this directory.
$moduleText = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'ReleasePreflight.psm1') -Raw
foreach ($pair in @(@('Get-MarkerGuardFailures', 'test-marker-guard.ps1'), @('Get-BothLinesFailures', 'test-winsys-lines.ps1'))) {
    $at = $moduleText.IndexOf("function $($pair[0])")
    Assert ($at -gt 0) "the module defines $($pair[0])"
    Assert ($moduleText.IndexOf($pair[1], $at) -gt $at) "$($pair[0]) runs $($pair[1])"
    Assert (Test-Path -LiteralPath (Join-Path $PSScriptRoot $pair[1])) "$($pair[1]) is in this directory"
}

# ---------------------------------------------------------------------------------------------------------------
# 6. The receipt of the hardware smoke (BD-606): a device of each API on a board, with the files of this release. The
# fixture has one PE for each part of a driver (the shell, the engine, RADV) and one of another build; they differ in
# one byte. The receipt holds image hashes, because a package signs the files and the set does not.
$smokeRoot = Join-Path $base 'smoke'
New-Item -ItemType Directory -Force (Join-Path $smokeRoot 'artifacts') | Out-Null
. (Join-Path $PSScriptRoot 'package-identity.ps1')
$partImage = @{}
$partByte = 2
foreach ($part in 'shell', 'engine', 'radv', 'other') {
    $bytes[$raw] = $partByte++
    [IO.File]::WriteAllBytes((Join-Path $smokeRoot "artifacts\$part.dll"), $bytes)
    $partImage[$part] = Get-PeImageHash (Join-Path $smokeRoot "artifacts\$part.dll") $python
}
Assert (@($partImage.Values | Sort-Object -Unique).Count -eq 4) 'each driver file of the fixture has its own image'
function Get-Part([string]$Path) { if ($Path -match 'vkd3d|dxvk') { 'engine' } elseif ($Path -match 'radv|vulkan') { 'radv' } else { 'shell' } }
$smokeFiles = [ordered]@{
    'd3d12-x64' = @('payload/d3d12/amdgpu_wddm_d3d12.dll', 'payload/d3d12/amdgpu_wddm_vkd3d.dll', 'payload/d3d12/amdgpu_wddm_radv.dll')
    'd3d12-x86' = @('payload/wow64/d3d12/amdgpu_wddm_d3d12.dll', 'payload/wow64/d3d12/amdgpu_wddm_vkd3d.dll', 'payload/wow64/d3d12/amdgpu_wddm_radv.dll')
    'd3d11-x64' = @('payload/d3d11/amdgpu_wddm_d3d11.dll', 'payload/d3d11/amdgpu_wddm_dxvk.dll', 'payload/d3d11/amdgpu_wddm_radv.dll')
    'd3d11-x86' = @('payload/wow64/d3d11/amdgpu_wddm_d3d11.dll', 'payload/wow64/d3d11/amdgpu_wddm_dxvk.dll', 'payload/wow64/d3d11/amdgpu_wddm_radv.dll')
    'vulkan-x64' = @('payload/vulkan/vulkan_radeon.dll')
    'vulkan-x86' = @('payload/wow64/vulkan/vulkan_radeon.dll')
}
$smokeSources = Join-Path $smokeRoot 'selected-release.json'
New-File $smokeSources (@{ schema = 4; files = @($smokeFiles.Values | ForEach-Object { $_ } | ForEach-Object {
                [ordered]@{ path = $_; flavour = 'release'; source = "artifacts/$(Get-Part $_).dll" } }) } | ConvertTo-Json -Depth 6)
$receipt = Join-Path $smokeRoot 'hardware-smoke.json'
function New-Receipt([scriptblock]$Change) {
    $doc = [ordered]@{ kind = 'hardware-smoke'; schema = 1; finished_utc = '2026-12-22T12:00:00Z'; gpu_faults = 0
        apis = @($smokeFiles.Keys | ForEach-Object {
                [ordered]@{ api = $_; result = 'PASS'; detail = 'a device'
                    loaded = @($smokeFiles[$_] | ForEach-Object { [ordered]@{ file = (Split-Path -Leaf $_); image_sha256 = $partImage[(Get-Part $_)] } }) } }) }
    if ($Change) { & $Change $doc }
    New-File $receipt ($doc | ConvertTo-Json -Depth 8)
}
function Get-Smoke { Get-HardwareSmokeFailures -Receipt $receipt -Sources $smokeSources -Root $smokeRoot -Python $python }
$noReceipt = @(Get-Smoke)
Assert ($noReceipt.Count -eq 1 -and $noReceipt[0].Contains('hardware-smoke.json')) 'a set without a receipt is refused, and the failure names the file'
New-Receipt
$smokeOk = @(Get-Smoke)
Assert ($smokeOk.Count -eq 0) "a device of each API with these files passes: $($smokeOk -join '; ')"
# The fault of BD-606: the D3D12 program ended without a device.
New-Receipt { param($d) $d.apis[0].result = 'FAIL'; $d.apis[0].detail = 'exit 3, no device' }
$noDevice = @(Get-Smoke)
Assert ($noDevice.Count -eq 1 -and $noDevice[0].Contains('d3d12-x64') -and $noDevice[0].Contains('no device')) 'an API without a device is refused, with its detail'
# A good run of other files: the driver of the installed release, not the one of this set.
New-Receipt { param($d) $d.apis[0].loaded[2].image_sha256 = $partImage['other'] }
$otherFile = @(Get-Smoke)
Assert ($otherFile.Count -eq 1 -and $otherFile[0].Contains('payload/d3d12/amdgpu_wddm_radv.dll')) 'a run that loaded another build of a file is refused, and the failure names the file'
New-Receipt { param($d) $d.apis = @($d.apis | Where-Object { $_.api -ne 'vulkan-x86' }) }
$untested = @(Get-Smoke)
Assert ($untested.Count -eq 1 -and $untested[0].Contains('vulkan-x86')) 'an API that the receipt does not name is refused'
New-Receipt { param($d) $d.gpu_faults = 2 }
$faults = @(Get-Smoke)
Assert ($faults.Count -eq 1 -and $faults[0].Contains('2 GPU fault')) 'a GPU fault in the run is refused'
New-Receipt { param($d) $d.apis[0].result = 'FAIL'; $d.apis[2].result = 'FAIL'; $d.gpu_faults = 1 }
Assert (@(Get-Smoke).Count -eq 3) 'every finding, not only the first'
New-Receipt { param($d) $d.kind = 'something-else' }
Assert (@(Get-Smoke).Count -eq 1) 'a JSON file of another kind is refused'
New-File $receipt '{ not json'
$broken = @(Get-Smoke)
Assert ($broken.Count -eq 1 -and $broken[0].Contains('hardware-smoke.json')) 'a damaged receipt is a failure, not an exception'
# A set that lost a driver row must not pass because there is nothing to compare.
New-Receipt
New-File $smokeSources (@{ schema = 4; files = @([ordered]@{ path = 'payload/kmd/bc250kmd.sys'; flavour = 'release'; source = 'artifacts/shell.dll' }) } | ConvertTo-Json -Depth 6)
Assert (@(Get-Smoke).Count -eq 14) 'each driver file without a row is refused by name'
# ---------------------------------------------------------------------------------------------------------------
# 7. The call sites. The package round runs every check before the setup window and every flavour step, -Register runs
# the source flavour gate before it writes the rows (BD-565), and build-release.ps1 still fails closed on its own.
$setText = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'build-release-set.ps1') -Raw
$roundAt = $setText.IndexOf('Get-ReleaseNotesFailures')
Assert ($roundAt -gt 0) 'build-release-set.ps1 checks the release notes of the round'
foreach ($call in 'Get-SourceFlavourFailures', 'Get-EfiStageFailures', 'Get-MarkerGuardFailures', 'Get-BothLinesFailures', 'Get-HardwareSmokeFailures', 'Format-PreflightFailures') {
    Assert ($setText.IndexOf($call) -gt 0) "build-release-set.ps1 calls $call"
}
# The steps of a flavour, each by the line that starts it.
$steps = @("amdgpu_wddm_setup\build.ps1') -Out `$setup", "build-release.ps1') @packageArgs")
foreach ($later in @('check_source_versions.py', 'third_party_doc.py') + $steps) {
    Assert ($setText.IndexOf($later, $roundAt) -gt $roundAt) "the round checks the notes before $later"
}
# A GONE marker stops the round before the setup window and the package of the first flavour.
$stopAt = $setText.IndexOf('if ($preflight.Count)')
foreach ($call in 'Get-MarkerGuardFailures', 'Get-BothLinesFailures', 'Get-HardwareSmokeFailures') {
    $callAt = $setText.IndexOf($call)
    Assert ($callAt -gt $roundAt -and $callAt -lt $stopAt) "the round runs $call before it stops on the failures it found"
}
foreach ($step in $steps) {
    Assert ($setText.IndexOf($step, $roundAt) -gt $stopAt) "the round stops on a finding before $step"
}
$registerAt = $setText.IndexOf('register --rows $rowsFile')
Assert ($registerAt -gt 0) 'build-release-set.ps1 registers the rows'
$registerGate = $setText.LastIndexOf('Get-SourceFlavourFailures', $registerAt)
Assert ($registerGate -gt 0 -and $registerGate -lt $registerAt) '-Register runs the source flavour gate before it registers'
$releaseText = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'build-release.ps1') -Raw
foreach ($call in 'Get-ReleaseNotesFailures', 'Get-SourceFlavourFailures', 'Get-EfiStageFailures',
                  'Get-MarkerGuardFailures', 'Get-BothLinesFailures') {
    Assert ($releaseText.IndexOf($call) -gt 0) "build-release.ps1 calls $call, one implementation of each check"
}
Assert (-not $releaseText.Contains("lack the section '## ")) 'build-release.ps1 holds no second copy of the notes rules'
Assert (-not $releaseText.Contains('does not match pinned release-sources.json image identity')) 'build-release.ps1 holds no second copy of the identity message'
$repackText = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'repack-notes.ps1') -Raw
Assert ($repackText.Contains('Get-ReleaseNotesFailures')) 'repack-notes.ps1 reads the same notes rules'

Remove-Item -LiteralPath $base -Recurse -Force
"PASS: release preflight, $passed checks (BD-603, BD-565, BD-606)"
