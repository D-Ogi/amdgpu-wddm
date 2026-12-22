#Requires -Version 7.0
# Host test of ReleasePreflight.psm1 (BD-603, BD-565): the three checks that a package round used to meet minutes
# into a flavour step, each one its own function, every failure of a check reported (not only the first), and the
# call sites in build-release-set.ps1 and build-release.ps1.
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
# 5. The call sites. The package round runs all three before the setup window and every flavour step, -Register runs
# the source flavour gate before it writes the rows (BD-565), and build-release.ps1 still fails closed on its own.
$setText = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'build-release-set.ps1') -Raw
$roundAt = $setText.IndexOf('Get-ReleaseNotesFailures')
Assert ($roundAt -gt 0) 'build-release-set.ps1 checks the release notes of the round'
foreach ($call in 'Get-SourceFlavourFailures', 'Get-EfiStageFailures', 'Format-PreflightFailures') {
    Assert ($setText.IndexOf($call) -gt 0) "build-release-set.ps1 calls $call"
}
foreach ($later in 'check_source_versions.py', 'third_party_doc.py', 'amdgpu_wddm_setup\build.ps1', 'build-release.ps1') {
    Assert ($setText.IndexOf($later, $roundAt) -gt $roundAt) "the round checks the notes before $later"
}
$registerAt = $setText.IndexOf('register --rows $rowsFile')
Assert ($registerAt -gt 0) 'build-release-set.ps1 registers the rows'
$registerGate = $setText.LastIndexOf('Get-SourceFlavourFailures', $registerAt)
Assert ($registerGate -gt 0 -and $registerGate -lt $registerAt) '-Register runs the source flavour gate before it registers'
$releaseText = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'build-release.ps1') -Raw
foreach ($call in 'Get-ReleaseNotesFailures', 'Get-SourceFlavourFailures', 'Get-EfiStageFailures') {
    Assert ($releaseText.IndexOf($call) -gt 0) "build-release.ps1 calls $call, one implementation of each check"
}
Assert (-not $releaseText.Contains("lack the section '## ")) 'build-release.ps1 holds no second copy of the notes rules'
Assert (-not $releaseText.Contains('does not match pinned release-sources.json image identity')) 'build-release.ps1 holds no second copy of the identity message'
$repackText = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'repack-notes.ps1') -Raw
Assert ($repackText.Contains('Get-ReleaseNotesFailures')) 'repack-notes.ps1 reads the same notes rules'

Remove-Item -LiteralPath $base -Recurse -Force
"PASS: release preflight, $passed checks (BD-603, BD-565)"
