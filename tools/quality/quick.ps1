# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param([Parameter(Mandatory)][string]$Workspace,[Parameter(Mandatory)][string]$Out,[string]$RepoRoot="",[ValidateSet('Full','KmdPackage')][string]$Profile='Full',[string]$Kits='',
      [switch]$NoCache,[int]$Jobs=[Environment]::ProcessorCount,[switch]$PlanOnly)
$ErrorActionPreference='Stop'
$repo=if($RepoRoot){$RepoRoot}else{Join-Path $Workspace 'bc250-win'}
# The inputs that no parameter gives: refuse at once, with one line, when the two user-mode tree variables are
# missing, and import the developer environment when it is missing (quality-env.ps1).
. (Join-Path $repo 'tools\quality\quality-env.ps1')
$refusal=Get-QualityInputRefusal (Get-QualityInputValues)
$gateJobs0=Get-QualityJobs -Given $PSBoundParameters.ContainsKey('Jobs') -Jobs $Jobs -EnvValue $env:BC250_QUALITY_JOBS -Processors ([Environment]::ProcessorCount)
if(-not $refusal){$refusal=$gateJobs0.refusal}
$gateJobCount=$gateJobs0.jobs
if($refusal){
 Write-Host "quick.ps1 refused: $refusal"
 New-Item -ItemType Directory -Force $Out | Out-Null
 @{status='REFUSED';error=$refusal} | ConvertTo-Json | Set-Content (Join-Path $Out 'result.json')
 exit 2
}
if (!$Kits) { $Kits = Join-Path $Workspace 'toolchain\nuget' }
# Both profiles mix -Kits and older -Root-only suites. Resolve one header tree
# before running either kind, and retain the selected context in the receipt.
. (Join-Path $repo 'tools\quality\kmd-build-context.ps1')
$context = Resolve-Bc250PackageContext -Repo $repo -Kits $Kits -QualityWorkspace $Workspace
$Workspace = $context.workspace
$Kits = $context.kits
$context.profile = $Profile
# The RADV source tree and its build database are not in this repository, and no place in the workspace holds them
# by default. BC250_RADV_SOURCE and BC250_RADV_BUILD name them: the Mesa fork at the commit of the release's desktop
# row, and that row's configured build. Until 2026-12-28 each had a default, scratch\m12\mesa-current-src and
# scratch\m12\mesa-current-build, that a cleanup removed long before: the two gates then stood down with a reason
# that named a path no workspace has. A gate must not stand down on a path that cannot exist, so there is no
# default: build-release-set.ps1 -Package sets both from its -RadvSource and -RadvBuild options, as it sets the
# two user-mode variables below, and a direct call sets them itself. Both gates then follow one rule
# (Get-QualityVariableGateStatus): they refuse in the release profile and stand down in the KMD package profile,
# where a refusal would stop the KMD build of a release row. The reason always names the variable.
$icd=$env:BC250_RADV_SOURCE
$radvBuild=$env:BC250_RADV_BUILD
# The user-mode driver's own Mesa tree and its build database, neither of which is in this repository.
# BC250_UMD_SOURCE and BC250_UMD_BUILD name them: the umd-gate tree of the release (Mesa at the commit of its zink-umd
# row, configured with that row's arguments; build-release-set.ps1 -Package sets both from -UmdSource and -UmdBuild).
# There is no default. Each default so far named the tree of one train (scratch\m13-native-zink-src, then
# scratch\train\b34-build), and a cleanup removed part of it: the three gates then failed on a missing file that
# named no input. Without the variables the run is refused before its first gate (above). With a tree that lacks a
# file that the gates read, those gates fail and give that reason (CheckUmd).
$umdSource=$env:BC250_UMD_SOURCE
$umdBuild=$env:BC250_UMD_BUILD
# Three host gates compile a fixture with cl.exe out of the environment. In a shell that is not a developer shell
# there is no cl.exe, and they died on a FileNotFoundError that named no input. The run therefore imports the x64
# developer environment itself when it is not there, and keeps TEMP on the workspace drive.
Write-Host (Initialize-QualityDevEnvironment -Repo $repo -TempDir (Join-Path $Out 'vsenv') -Kits $Kits)
Write-Host (Set-QualityTemp -Workspace $Workspace)
$clExe=if($c=Get-Command cl.exe -ErrorAction SilentlyContinue){$c.Source}else{'cl.exe (the MSVC compiler is not in this environment)'}
$clock=[Diagnostics.Stopwatch]::StartNew()
New-Item -ItemType Directory -Force $Out | Out-Null
$Out=(Resolve-Path -LiteralPath $Out).Path
$results=@()
$gateJobs=@()
function Check([string]$name,[scriptblock]$action) {
    # Dynamic scriptblocks have no original automatic script-path variables.
    # Keep child pwsh calls: -File exit semantics differ from & script.ps1 when
    # a negative control consumes a failing native command and returns normally.
    $text=$action.ToString().Replace('$PSScriptRoot','$qualityRoot').Replace('$PSCommandPath','$quickPath')
    $script:gateJobs+=@{name=$name;action=$text}
}
# A gate whose inputs are not in the repository. It runs whenever they are present, so that nobody has to
# remember it, and records why it did not when they are absent - never silently.
function CheckIf([string]$name,[string]$needs,[scriptblock]$action) {
    if(Test-Path -LiteralPath $needs){ Check $name $action; return }
    $script:results+=@{name=$name;status='SKIP';reason="missing input: $needs"}
    Write-Host "$name SKIP (missing input: $needs)"
}
# A gate on the user-mode driver tree. It is a release gate, so a missing input is a failure, not a skip: the
# reason names the input and the two variables.
function CheckUmd([string]$name,[string[]]$needs,[scriptblock]$action) {
    $reason=if(!$umdSource -or !$umdBuild){
        'BC250_UMD_SOURCE and BC250_UMD_BUILD are not set: set them to the umd-gate tree of the release (Mesa at the zink-umd row commit and its configured build)'
    } else {
        $absent=@($needs | Where-Object { !(Test-Path -LiteralPath $_) })
        if($absent){ "missing input: $($absent -join ', ') (BC250_UMD_SOURCE=$umdSource, BC250_UMD_BUILD=$umdBuild)" }
    }
    if(!$reason){ Check $name $action; return }
    $script:results+=@{name=$name;status='FAIL';reason=$reason}
    Write-Host "$name FAIL ($reason)"
}
# A gate whose input is outside this repository and is named only by an environment variable. $Vars maps each
# variable to its value. $Status says what an absent input means: 'FAIL' for a release gate, 'SKIP' for a gate that
# a KMD package build must not stop on. The reason always names the variable, never a path that nothing creates.
function CheckVar([string]$name,[string]$status,[System.Collections.IDictionary]$vars,[string[]]$needs,[scriptblock]$action) {
    $unset=@($vars.Keys | Where-Object { !$vars[$_] })
    $reason=if($unset.Count){
        "$($unset -join ' and ') $(if($unset.Count -gt 1){'are'}else{'is'}) not set: set $(if($unset.Count -gt 1){'them'}else{'it'}) to the RADV tree of the release (BC250_RADV_SOURCE: the Mesa fork at the commit of the desktop row, BC250_RADV_BUILD: that row's configured build)"
    } else {
        $absent=@($needs | Where-Object { !(Test-Path -LiteralPath $_) })
        if($absent){ "missing input: $($absent -join ', ') ($(($vars.Keys | ForEach-Object { "$_=$($vars[$_])" }) -join ', '))" }
    }
    if(!$reason){ Check $name $action; return }
    $script:results+=@{name=$name;status=$status;reason=$reason}
    Write-Host "$name $status ($reason)"
}
try {
 # A named early gate makes a regression in link input order fail before builds.
 # quality-controls also discovers the positive and negative package unit controls.
 Check 'x86-callconv' { & pwsh -NoProfile -File "$repo/tools/build/test-x86-callconv.ps1" -OutputDir "$Out/x86-callconv" }
 # The vkd3d build id: a failed git describe (the fallback 0x12345678) or a dirty tree stops the engine build,
 # and the release refuses an engine record without the id of its commit.
 Check 'vkd3d-build-id' { $env:BC250_TEST_OUT=(New-Item -ItemType Directory -Force "$Out\vkd3d-build-id").FullName; & python -B -m unittest discover -s "$repo\tools\build" -p 'test_vkd3d_build_id.py' }
 # BD-567: the rule of the RADV meson host test gate. Every selected test builds, runs and passes; a test whose
 # program did not build is a failure, not a test left out.
 Check 'radv-meson-tests' { & python -B -m unittest discover -s "$repo\tools\build" -p 'test_radv_meson_tests.py' }
 Check 'kmd-order' { & python "$repo\tools\quality\test_kmd_reproducible.py" --out "$Out\kmd-order" }
 # BD-218: source regression guard only; real HVCI acceptance stays separate.
 Check 'kmd-nx' { & python -B "$repo\tools\quality\kmd_nx.py" --root $repo --out "$Out\kmd-nx"; if($LASTEXITCODE -eq 0){ & python -B -m unittest discover -s "$repo\tools\quality" -p 'test_kmd_nx.py' } }
 Check 'kmd-pe-tests' { & python -B -m unittest discover -s "$repo\tools\quality" -p 'test_kmd_pe.py' }
 # One namespace spans all KMD headers, including optional diagnostic commands.
 Check 'escape-commands' { & python "$repo\tools\quality\escape_commands.py" --root $repo --out "$Out\escape-commands"; if($LASTEXITCODE -eq 0){ & python -m unittest discover -s "$repo\tools\quality" -p 'test_escape_commands.py' } }
 # Its deadline is 1200 s in gate-inputs.json, not the 180 s of the manifest: 57 host tests of Python that build and
 # scan synthetic PE sets and packages. Measured on 2026-10-28: 146 s and 189 s run alone in one lane, 180.9 s and a FAIL at the
 # old deadline in a KMD row of a package build, and 251.2 s, 252.2 s alone and 222.8 s under an added CPU and disk
 # load on the development PC, which other lanes also used. At 180 s the load of the machine decided the result. A
 # gate with no room over its own cost is a flaky gate. It first got 900 s; then two KMD package rows of the same
 # evening ran it in 348.7 s and 362.8 s, so it holds 1200 s, 3.3x the worst recorded run, as the ledger and
 # release-provenance gates do.
 Check 'flavour-controls' { $env:BC250_TEST_OUT=(New-Item -ItemType Directory -Force "$Out\flavour-controls").FullName; & python -B -m unittest discover -s "$repo\tools\quality" -p 'test_flavour_gate.py' }
 # Its deadline is 600 s in gate-inputs.json: 7 s to 37 s in the package rows of 2026-10-28, and 154.3 s in one
 # quick suite of that evening under the load of other lanes, 86 per cent of the old 180 s. 600 s is 3.9x that run.
 Check 'facts' { & python "$repo\tools\facts\gen_facts.py" --root $repo --check; if($LASTEXITCODE -eq 0){ & python -m unittest discover -s "$repo\tools\facts" } }
 # Shares, denominators and modelled labels in the facts rows: a percentage must be the share of the
 # counts next to it, and a rate normalised to another clock must say which numbers the model made.
 Check 'claim-shares' { & python "$repo\tools\quality\claim_shares.py" --root $repo --out "$Out\claim-shares" }
 # No build INPUT lives in the scratch directory of the workspace, which is deleted at any time. The guard reads the
 # declaration files of the release and the parameter defaults of the recipes they name; its own planted controls are
 # in test-scratch-input-guard.ps1. It reads text only, so its answer does not change with the workspace.
 Check 'scratch-input' { & pwsh -NoProfile -File "$repo\tools\quality\scratch-input-guard.ps1" -Repo $repo -Out "$Out\scratch-input" }
 Check 'scratch-input-controls' { & pwsh -NoProfile -File "$repo\tools\quality\test-scratch-input-guard.ps1" -Out "$Out\scratch-input-controls" }
 # The documentation style ratchet of docs/style.md: a document in tools\quality\doclint_baseline.txt
 # must not get worse, and a document outside it must be clean. The baseline is debt to pay (BD-375):
 # a change to a document with a baseline line brings that document to zero. docs\archive is outside the gate.
 Check 'doclint' { & python "$repo\tools\quality\doclint.py" --root $repo --out "$Out\doclint" }
 # No tracked file names the old path of a record that moved to docs\archive (tools\quality\archived_doc_paths.py).
 # doclint reads the words of a document and not its paths: the archive move of 47d8f3198 left the old paths in
 # code, and the unit test step of the control application stopped at a file that was not there. The planted
 # controls are in test_archived_doc_paths.py (quality-controls). It reads the file list of git: no inputs.
 # Its deadline is 600 s in gate-inputs.json: 7.5 s alone and 15.5 s in one quick Full of 2026-12-15, but 143 s
 # in another of that night under the load of other lanes, 79 per cent of the default 180 s. 600 s is 4.2x that run.
 Check 'archived-doc-paths' { & python "$repo\tools\quality\archived_doc_paths.py" --root $repo --out "$Out\archived-doc-paths" }
 # Token-normalized copy-paste detector over authored production sources (tools\quality\code_duplication.py).
 # Ratchet gate against code_duplication_baseline.txt; planted positive and negative controls run in quality-controls.
 Check 'code-duplication' { & python "$repo\tools\quality\code_duplication.py" --root $repo --out "$Out\code-duplication" }
 # The licence comment on the first line of every file. tools\quality\licence_tags.py reads the class of each file
 # from tools\quality\licence_origin\main.json and the identifiers from tools\quality\licence_tags.toml: a file of
 # ours carries the identifier of this project, a file of another author keeps the notice that it has, and a file
 # whose format holds no comment stands in REUSE.toml. The unit tests of the tool run in quality-controls.
 Check 'licence-tags' { & python "$repo\tools\quality\licence_tags.py" check --repo main --tree $repo --main-root $repo }
 # Ten planted faults, each in its own small repository: a file of ours without an identifier, a wrong identifier,
 # a file of ours without the copyright line, a file without a record in the classification, a changed file of
 # another author without the change line, a change line with a date older than the last change of the content, an
 # entry of REUSE.toml that matches no file, a <name>.license file with no file beside it, and a source file of the
 # Direct3D 12 engine under the project licence, which cannot go into an LGPL binary, and a file of ours in tools\efi
 # or driver\tpm with the identifier of the repository alone, without the additional terms. The row fails when the check
 # passes one of them, or when it names another fault than the one that stands in that repository.
 # The engine list of a real build comes from the PDB of the release set: tools\quality\engine_licence.py reads the
 # PDB next to each built amdgpu_wddm_vkd3d.dll, through tools\quality\pdb_sources.py, and build-release.ps1 runs
 # that step on every release. A gate run without a release build has no such list, so the control above is what
 # keeps that rule honest here. The planted faults of the step are in test_engine_licence.py (quality-controls).
 Check 'licence-tags-controls' { & python "$repo\tools\quality\licence_tags.py" controls --main-root $repo --out "$Out\licence-tags-controls" }
 # Status maps and release tool controls run in Full (required by build-release.ps1), not KmdPackage.
 Check 'status-map' { & python "$repo\tools\quality\kmd_status_profile.py" --repo $repo --profile $Profile --kits $Kits --out "$Out\status-map"; if($LASTEXITCODE -eq 0){ & python -m unittest discover -s "$repo\tools\docs" -p 'test_*.py' } }
 Check 'chip-table' { & python "$repo\tools\hwinfo\gen_chip_table.py" --linux-src (Join-Path $Workspace 'ref\linux-src') --check "$repo\driver\kmd\chip_table_gen.h" }
 # Its deadline is 1200 s in gate-inputs.json. It had 300 s, lost five suites to that, and was given 600 s; 600 s
 # was not enough either, and this is the measurement that says so. 62 Python unit tests: 109 s run alone on an
 # idle machine, 144.8 s to 339.5 s over the 30 full suites recorded in this lane (five of the early ones died at
 # 300 s), and the gate's own cost has more than doubled across those runs as the work ledger grew. Under the 24
 # workers of the full profile it competes for the same cores as every other Python gate, and when another build
 # shares the machine that competition costs a further 1.8x: measured the same evening, kmd-deploy went from 102 s
 # to 184 s and router-front from 71 s to 129 s. 339.5 s times that factor is 625 s, which is over 600, so the
 # old deadline would have failed suites at random on any branch. 1200 s is 11x the cost alone and 3.5x the worst
 # suite run, which covers both the contention and the growth.
 Check 'ledger' { & python -m unittest discover -s "$repo\tools\win\ledger" }
 # target.py: argument quoting, the boot wait and the remote exit code of run and ps (BD-267). The exit tests run
 # the command lines through the local Windows PowerShell 5.1 in place of the lab's sshd shell; no network.
 Check 'target-tool' { $env:BC250_TEST_TMP=(New-Item -ItemType Directory -Force "$Out\target-tool").FullName; & python -B -m unittest discover -s "$repo\tools\win" -p 'test_target*.py' }
 # Windows PowerShell 5.1 for the app-route test, because that is the shell its ops scripts run in on the lab.
 Check 'app-route-lib' { & powershell -NoProfile -ExecutionPolicy Bypass -File "$repo\tools\win\app-route\ops\tests\test-approute-lib.ps1" -Out "$Out\app-route-lib" }
 # Settings apply/restore runs against a fake system. Never change this PC's services, tasks or registry.
 Check 'system-tuning' { & powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\tools\win\system-tuning\test-system-tuning.ps1" -Out "$Out\system-tuning" }
 Check 'system-tuning-installer' { & powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\tools\release\test-system-tuning-installer.ps1" -Out "$Out\system-tuning-installer" }
 # BD-211: which leaked MEMxxxx.TMP files the installer removes, in a folder under Out only (no real temp folder).
 Check 'mesa-temp-cleanup-installer' { & powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\tools\release\test-mesa-temp-cleanup-installer.ps1" -Out "$Out\mesa-temp-cleanup-installer" }
 # The TheRock venvs of the HIP runtime: the attach step on stand-in venvs (both PowerShell editions), and the
 # uninstaller's detach of each listed venv. Both work in a folder under Out only; neither touches %ProgramData%.
 # rocm-attach: 86 cases, each starts Windows PowerShell 5.1 or pwsh on a fake TheRock venv. Its deadline is 600 s in
 # gate-inputs.json, not the 180 s of the manifest: 45 s on the idle development PC, 127 s in a full suite, and one
 # run past 180 s in a full suite beside a package build (2026-11-02). 600 s is 4.7 times the full suite run.
 Check 'rocm-attach' { & powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\compute\hip\tests\host\test-attach-rocm-venv.ps1" -Work "$Out\rocm-attach-$([Guid]::NewGuid().ToString('N'))" }
 Check 'rocm-venvs-installer' { & powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\tools\release\test-rocm-venvs.ps1" -Out (New-Item -ItemType Directory -Force "$Out\rocm-venvs-installer").FullName }
 # This gate uses real ACL/DPAPI storage below Out, with no service, task or registry changes.
 Check 'system-tuning-journal' { & powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\tools\win\system-tuning\test-system-tuning-journal.ps1" -Out "$Out\system-tuning-journal" }
 Check 'lab-runner-etw' { & pwsh -NoProfile -File "$repo\tools\win\lab-runner\etw\host-checks.ps1" }
 # Windows PowerShell 5.1, the shell game-runtime.ps1 runs in on the lab: the channel before readiness, the intro skip.
 Check 'lab-runner-intro' { & powershell -NoProfile -ExecutionPolicy Bypass -File "$repo\tools\win\lab-runner\intro-skip-check.ps1" }
 # The present-mode analyser of M15.14. Its fixtures are a kept excerpt of the composed baseline and dumper
 # texts the test writes itself; no .etl and no lab are needed. BC250_ETW_TEST_ETL adds the xperf path.
 Check 'present-mode' { & python "$repo\tools\win\etw\etw-present-mode-test.py" }
 Check 'frameloop-host' { & pwsh -NoProfile -File "$repo\tools\win\frameloop\lab\host-checks.ps1" }
 Check 'register-generators' { & python -m unittest discover -s "$repo\tools\regcalc"; if($LASTEXITCODE -eq 0){ & python -m unittest discover -s "$repo\tools\diagusb" }; if($LASTEXITCODE -eq 0){ & python -m unittest discover -s "$repo\tools\win\bc250rd" } }
 # Its deadline is 900 s in gate-inputs.json. It had 300 s. The tester.33 release suites ran it in 196 s to 248 s one
 # flavour at a time, so 300 s left 20 % of margin. build-release-set.ps1 -Parallel runs the release and the lab
 # suites at the same time, and then all four runs of this gate stopped at 300 s. 900 s is 3.6x the worst serial run.
 Check 'quality-controls' { $env:BC250_TEST_OUT=(New-Item -ItemType Directory -Force "$Out\quality-controls").FullName; & python -m unittest discover -s "$repo\tools\quality" }
 Check 'gate-cache-controls' { & python -B -m unittest discover -s "$repo\tools\quality" -p 'test_gate_cache.py' }
 # The run's own inputs: refused without the user-mode tree variables, the developer environment imported (quality-env.ps1).
 # Its deadline is 600 s in gate-inputs.json: the gate starts several child pwsh processes and one quick.ps1 refusal run.
 # 15.5 s alone beside a release-set build, 65 s to 102 s in 11 full quick suites (2026-11-10), 121.4 s in the kmd-lab
 # row of the rc4.2 set build, and a stop at the old 180 s in the kmd-rel row of that build with no output. A stop at the
 # deadline is only a lower bound of the loaded time; 600 s is 4.9x the longest completed run (121.4 s).
 Check 'quality-env' { & pwsh -NoProfile -File "$repo\tools\quality\test-quality-env.ps1" -Out (New-Item -ItemType Directory -Force "$Out\quality-env").FullName }
 Check 'wininstall-locale' { & powershell -NoProfile -ExecutionPolicy Bypass -File "$repo\tools\wininstall\test-locale.ps1" -Out "$Out\wininstall-locale" }
 Check 'kd-dump-triage' { & pwsh -NoProfile -File "$repo\tools\win\kd\analyze-kernel-dump.ps1" -SelfTest }
 Check 'smartplug' { & python "$repo\tools\win\smartplug\selftest.py" }
 Check 'hostwatch' { & pwsh -NoProfile -File "$repo\tools\win\hostwatch\selftest.ps1" -Out "$Out\hostwatch" }
 # The emergency listener runs under Windows PowerShell 5.1 on the lab, so its parser is the one that must accept it.
 Check 'lab-emerg' { & "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "$repo\tools\win\lab-emerg\parse-check.ps1" }
# The lab's sshd watch (BD-051) under Windows PowerShell 5.1 against a stand-in sshd on 127.0.0.1: log-only heals, a
# stub for the forensics, no service restarted.
# Its deadline is 600 s in gate-inputs.json, not the 180 s of the manifest (BD-357). In the full uncached suite of
# the tester.39 package run of 2026-11-24 09:15Z, beside other work on the development PC, it took 151.09 s, 84 per cent of 180 s.
# 600 s is 4.0 times that run.
Check 'lab-emerg-watch' { $env:BC250_TEST_TMP=(New-Item -ItemType Directory -Force "$Out\lab-emerg-watch").FullName; & python -B -m unittest discover -s "$repo\tools\win\lab-emerg" -p 'test_*.py' }
# The development file swap: its lab script under Windows PowerShell 5.1 on a fake DriverStore tree (swap, double
# swap, restore, records, refusals) and its parse check.
# Its deadline is 600 s in gate-inputs.json, not the 180 s of the manifest (BD-357). In the full uncached suite of
# the tester.39 package run of 2026-11-24 09:15Z, beside other work on the development PC, it took 98.76 s, 55 per cent of 180 s.
# 600 s is 6.1 times that run.
Check 'dev-swap' { $env:BC250_TEST_TMP=(New-Item -ItemType Directory -Force "$Out\dev-swap").FullName; & python -B -m unittest discover -s "$repo\tools\win\dev-swap" -p 'test_*.py' }
 # BD-051: no new polling loop that starts a process each round (spawn_loop_baseline.txt is the ratchet; 600 s in
 # gate-inputs.json: it parses about 1600 scripts, 43 s alone on six PowerShell processes). The in-process KMD reader
 # that replaces those loops is tested against the CLI on a fake driver built from bc250kmd_cli.c.
 Check 'spawn-loop' { $env:BC250_TEST_TMP=(New-Item -ItemType Directory -Force "$Out\spawn-loop").FullName; & python -B "$repo\tools\quality\spawn_loop_lint.py" --root $repo }
 Check 'kmdread' { $env:BC250_TEST_TMP=(New-Item -ItemType Directory -Force "$Out\kmdread").FullName; $env:BC250_ROOT=$Workspace; if($Kits){ $env:BC250_KITS=$Kits }; & python -B -m unittest discover -s "$repo\tools\win\kmdread" -p 'test_*.py' }
 # Its deadline is 600 s in gate-inputs.json, not the 180 s of the manifest, for the reason the ledger and
 # release-provenance gates hold 600 s: 43 host tests of Python, which compete for the same cores as every
 # other Python gate under the 24 workers of the full profile. Measured: 50.7 s alone, 57.6 s to 102.0 s over
 # eight full suites, and 184 s - over the old deadline, with an empty log and no reason - in the one suite
 # that shared the machine with another eight-way build. The work did not grow; the room over its own cost
 # was never there. 600 s is 11.8 times its cost alone and 5.9 times its worst suite run, so the load of the
 # machine no longer decides it. (The commit that set it, ce623538, says "six times" and "twice" in its
 # message: those two multipliers are wrong, the measurements beside them are right, and 600 s is more room
 # than the message claimed rather than less.)
 Check 'kmd-deploy' { $env:BC250_ROOT=$Workspace; $env:BC250_KMD_DEPLOY_WORK=(New-Item -ItemType Directory -Force "$Out\kmd-deploy").FullName; & python "$repo\tools\win\kmd-deploy\check-offline.py" --quick }
 # Its deadline is 600 s in gate-inputs.json, not the 180 s of the manifest (BD-357). In the full uncached suite of
 # the tester.39 package run of 2026-11-24 09:15Z, beside other work on the development PC, it took 99.54 s, 55 per cent of 180 s.
 # 600 s is 6.0 times that run.
 Check 'lab-runner' { & python -m unittest discover -s "$repo\tools\win\lab-runner" }
 # BD-376: the one definition of the lab temperature levels, and the gate against a level held by a tool itself.
 Check 'lab-thermal' { & python -B -m unittest discover -s "$repo\tools\win\lab-thermal" }
 # The Python tests of the tools that have no row of their own, one directory after the other. host-suite-coverage fails
 # for a test file that no row reaches: add its directory here.
 Check 'tool-python-suites' {
  $env:BC250_TEST_OUT=(New-Item -ItemType Directory -Force "$Out\tool-python-suites").FullName; $env:TEMP=$env:BC250_TEST_OUT; $env:TMP=$env:TEMP
  foreach($suite in 'compute\hip\tools','tools\fwinfo','tools\nagi-usb-creator\tests','tools\packagecheck','tools\runcompare','tools\spi-smu',
      'tools\win\bc250mon','tools\win\d3d11bench','tools\win\d3d12caps','tools\win\d3d9probe','tools\win\d3d12queue','tools\win\perf-tensor') {
   & python -B -m unittest discover -s "$repo\$suite"; if($LASTEXITCODE -ne 0){throw "$suite failed"}
  }
 }
 # The writer of the board's SPI flash and its refusals, against a program that plays flashrom. No device is opened.
 Check 'spi-writer' { $env:BC250_TEST_TMP=(New-Item -ItemType Directory -Force "$Out\spi-writer").FullName; & python -B -m unittest discover -s "$repo\tools\spiflash" }
 Check 'umd-config' { & python -B -m unittest discover -s "$repo\tools\build" -p 'test_write_umd_config.py' }
 Check 'target-boot' { & python -m unittest discover -s "$repo\tools\win" -p "test_target*.py" }
 Check 'train-validate' { & python -m unittest discover -s "$repo\tools\win\train-validate" }
 Check 'gpu-timeline' { & python -m unittest discover -s "$repo\tools\win\gpu-timeline" -p 'test_*.py' }
 Check 'isa-xml' { & python -m unittest discover -s "$repo\tools\isa" }
 Check 'gui-trials' { $env:BC250_TEST_OUT=(New-Item -ItemType Directory -Force "$Out\gui-trials").FullName; & python -m unittest discover -s "$repo\tools\win\gui-trials" -p 'test_run_trial.py'; if($LASTEXITCODE -eq 0){ & pwsh -NoProfile -File "$repo\tools\win\gui-trials\validate-T2.ps1" } }
 Check 'conformance-shaders' { & pwsh -NoProfile -File "$repo\tools\win\conformance-clients\check-shaders.ps1" -Kits "$Kits" -Out "$Out\conformance-shaders" }
 # -CompileOnly, not -ExportCommandsOnly: the same recipe wrote compile_commands.json for the two contract gates
 # below and compiled nothing, so a C error in driver\kmd or driver\shim passed this whole list and was found only
 # when somebody built a package by hand. -CompileOnly writes the same file and then runs the three cl.exe calls,
 # the link and the stack budget, with no quality gates of its own (this is the list it would call).
# Its deadline is 900 s in gate-inputs.json: 63 s to 91 s with a quiet machine, 135.6 s to 174.3 s in the KMD package
# rows of 2026-10-28 that shared the machine with other lanes, 97 per cent of the old 180 s. 900 s is 5.2x the worst.
 Check 'kmd-compile' { & pwsh -NoProfile -File "$repo\driver\kmd\build.ps1" -Kits "$Kits" -Out "$Out\kmd" -CompileOnly }
 # BD-166: the kernel-mode driver carries a compiled version resource, so a game that asks Windows which AMD driver
# it runs on does not read 0.0.0.0 (Counter-Strike 2 did). The numbers come from version-stamp.h, which the KMD
# build writes from the quad the release builder maps; this compiles the resource with the kit's own rc.exe, reads
# the numbers back out of the compiled bytes and holds the refusal of a resource built without them. Two seconds.
Check 'kmd-version-rc' { & python "$repo\tools\build\test_kmd_version_rc.py" --kits "$Kits" --out "$Out\kmd-version-rc" }
Check 'kmd-contract' { & python "$repo\tools\quality\prototype_gate.py" --compile-commands "$Out\kmd\compile_commands.json" --match '/driver/(kmd|common/board|shim)/' --out "$Out\kmd-contract" }
# What dxgkrnl demands of the capabilities and DDIs that wddm.c declares, as rules with their source.
Check 'wddm-contract-rules' { & python -B "$repo\tools\wddm_contract_check\check.py" --repo "$repo" }
Check 'wddm-contract-tests' { & python -B "$repo\tools\wddm_contract_check\test_check.py" }
 Check 'guardlog-width' { & python "$repo\tools\quality\guardlog_width.py" --kmd "$repo\driver\kmd" --baseline "$repo\tools\quality\guardlog_width_baseline.txt" --out "$Out\guardlog-width" }
 # The failure statuses a KMD DDI can return, against its return table: SubmitCommandVirtual may fail with
 # STATUS_INVALID_PARAMETER only, any other failure is a bugcheck. --self-test also holds two mutants to a failure.
 Check 'ddi-returns' { & python "$repo\tools\quality\ddi_returns.py" --kmd "$repo\driver\kmd" --self-test }
 # The provenance gate of the release payload (tools/release/provenance.py, run by build-release.ps1): its self-test on
 # throwaway repositories. The gate itself needs the payload files of a workspace, so the release build runs it.
 # Its deadline is 600 s in gate-inputs.json, not the 180 s of the manifest: the work takes 113 s to 171 s on the
 # development PC (rc1, rc2, rc3 and two runs of rc4 of train b34), and at 180 s the load of the machine decided the
 # result. rc4 lost a whole package build to that margin. A gate with 10 per cent of room over its own cost is a
 # flaky gate, not a strict one. 300 s was not enough either: over the 15 full suites of rc1 to rc5 this gate ran
 # 149 s to 266 s and still lost two of them at 300 s, so it got 600 s. It now holds 1200 s, for the same reason
 # and from the same measurement as the ledger gate beside it: its worst recorded suite run is 329.4 s, and the
 # 1.8x a second build on the machine costs would put that at 600 s exactly. Both are Python unit tests among the
 # 24 workers of the full profile, so they are hit by the same load at the same time.
 Check 'release-provenance' { $env:BC250_TEST_OUT=(New-Item -ItemType Directory -Force "$Out\release-provenance").FullName; & python -m unittest discover -s "$repo\tools\release" -p 'test_provenance.py' }
 # The table "what is in this package" and its check: each row names a file that the package holds, each licence text is
 # in licenses\ of the package, and each commit stands in the repository table of the same document. The test builds a
 # small package and breaks one link at a time. With BC250_TEST_PACKAGE_ZIP it also unpacks a finished package and reads
 # its table back, which is the same check that build-release.ps1 runs on every package.
 Check 'package-contents' { & python -B -m unittest discover -s "$repo\tools\release" -p 'test_package_contents.py' }
 # The release set build (tools/release/build-release-set.ps1) on stub recipes in temporary repositories: -MaxParallel and the
 # disk budget hold, -Plan builds nothing, an unpushed commit, an AI trailer and an implicit compiler are refused, and a
 # failed build fails the release set and keeps its log. Its end-to-end runs start pwsh processes, hence 600 s.
 # The removal of shared and stale build trees of BuildTree.psm1 (BD-264), on a fixture repository in $Out.
 # Its deadline is 600 s in gate-inputs.json, not the 180 s of the manifest (BD-357). In the full uncached suite of
 # the tester.39 package run of 2026-11-24 09:15Z, beside other work on the development PC, it took 175.92 s, 98 per cent of 180 s.
 # 600 s is 3.4 times that run.
 Check 'shared-build-tree' { & pwsh -NoProfile -File "$repo\tools\release\test-shared-build-tree.ps1" -FixtureRoot (New-Item -ItemType Directory -Force "$Out\shared-build-tree").FullName }
 # The outputs of an earlier package round, all named before the first step, and -SetAside (BD-272).
 Check 'package-round' { & pwsh -NoProfile -File "$repo\tools\release\test-package-round.ps1" -Out (New-Item -ItemType Directory -Force "$Out\package-round").FullName }
 # The checks that a package round, a registration and build-release.ps1 share, each with one implementation: the
 # release notes of the version, the flavour gate on the source pins and the identity of an EFI kit stage (BD-603).
 Check 'release-preflight' { & pwsh -NoProfile -File "$repo\tools\release\test-release-preflight.ps1" -Out (New-Item -ItemType Directory -Force "$Out\release-preflight").FullName }
 Check 'ledger-gate' { & pwsh -NoProfile -File "$repo\tools\release\test-ledger-gate.ps1" -Out (New-Item -ItemType Directory -Force "$Out\ledger-gate").FullName -Ledger (Join-Path $Workspace 'scratch\ledger\ledger.py') }
 # The notes-only repack of a gated package (BD-265): every file but the notes and manifest.json byte for byte.
 Check 'repack-notes' { & pwsh -NoProfile -File "$repo\tools\release\test-repack-notes.ps1" -Out (New-Item -ItemType Directory -Force "$Out\repack-notes").FullName }
 # The release gates read the commit that the package names: a dirty tree, or one that changes during a run, stops build-release.ps1 (BD-263).
 Check 'tree-state' { & pwsh -NoProfile -File "$repo\tools\release\test-tree-state.ps1" -Out (New-Item -ItemType Directory -Force "$Out\tree-state").FullName }
 # The rules of the function that gives a build of one row the user-mode tree of its release set. With its git
 # fixtures it takes 2.14 s alone and 15.05 s in the full uncached suite of a kmd-rel build (2026-11-26), which is
 # 8.4 per cent of the 180 s of the manifest, so it needs no deadline of its own.
 Check 'umd-gate' { & pwsh -NoProfile -File "$repo\tools\release\test-umd-gate.ps1" -Root $Workspace -Out (New-Item -ItemType Directory -Force "$Out\umd-gate").FullName }
 # Its deadline is 1200 s in gate-inputs.json (BD-316). 42 tests: 494 s in a quick Full of 2026-11-05 19:07Z, and two
 # stops at the old 600 s in the full uncached gates of build-release.ps1 the same evening (19:50Z and 20:46Z),
 # with the suite not finished. 1200 s is 2.4x the quick Full run.
 # 2026-11-24 (BD-357): 1800 s. In the full uncached suite of the tester.39 package runs of this day it took 807.91 s
 # and 985.03 s (82 per cent of the 1200 s limit) beside other work on the development PC. 1800 s is 1.8 times the
 # slower run.
 # The same day, fourth run: stopped at 1800 s with 94 of 111 tests done, beside another build on the PC. 3600 s now.
 # This is the longest check of the suite and the deadline is not its repair: its tests start the set tool and git
 # for each case, and the check must become several smaller checks (BD-382).
 Check 'release-build-set' { $env:BC250_TEST_OUT=(New-Item -ItemType Directory -Force "$Out\release-build-set").FullName; & python -m unittest discover -s "$repo\tools\release" -p 'test_build*.py' }
 # BD-204: a fix marker on one RADV WDDM line and not on the other (marker_guard.py lines, winsys-lines.json). The
 # controls run on throwaway repositories; the gate reads the Mesa lines that release-sources.json pins, in the
 # workspace's Mesa checkout, and build-release.ps1 runs it again on the package's own sources.
 # Its deadline is 600 s in gate-inputs.json, not the 180 s of the manifest (BD-357). In the full uncached suite of
 # the tester.39 package run of 2026-11-24 09:15Z, beside other work on the development PC, the suite stopped it at 180 s (180.30 s).
 # 600 s is 3.3 times the old limit.
 Check 'winsys-lines-controls' { $env:BC250_TEST_OUT=(New-Item -ItemType Directory -Force "$Out\winsys-lines-controls").FullName; & python -B -m unittest discover -s "$repo\tools\release" -p 'test_winsys_lines.py' }
 CheckIf 'winsys-lines' (Join-Path $Workspace 'mesa-wddm') { & python -B "$repo\tools\release\marker_guard.py" lines --config "$repo\tools\release\winsys-lines.json" --sources "$repo\tools\release\release-sources.json" --root $Workspace --json "$Out\winsys-lines.json" }
 Check 'release-driver-package' { $env:TEMP=(New-Item -ItemType Directory -Force "$Out\release-driver-package").FullName; $env:TMP=$env:TEMP; & python -m unittest discover -s "$repo\tools\release" -p 'test_driver_package.py' }
 Check 'release-source-versions' { $env:TEMP=(New-Item -ItemType Directory -Force "$Out\release-source-versions").FullName; $env:TMP=$env:TEMP; & python -m unittest discover -s "$repo\tools\release" -p 'test_source_versions.py' }
 # docs/testing/THIRD-PARTY.md names the commit of each payload file and the submodules of its build: the same commits
 # as release-sources.json and the gitlinks of those commits in the workspace checkouts, and no branch.
 # Its deadline is 600 s in gate-inputs.json, not the 180 s of the manifest (BD-357). In the full uncached suite of
 # the tester.39 package run of 2026-11-24 09:15Z, beside other work on the development PC, the suite stopped it at 180 s (180.75 s).
 # 600 s is 3.3 times the old limit.
 Check 'third-party-doc' { & python -B "$repo\tools\release\third_party_doc.py" --repo $repo --workspace $Workspace; if($LASTEXITCODE -eq 0){ $env:BC250_TEST_OUT=(New-Item -ItemType Directory -Force "$Out\third-party-doc").FullName; & python -B -m unittest discover -s "$repo\tools\release" -p 'test_third_party_doc.py' } }
 # The job queue that compiles the Direct3D 12 module: order, limits and the first failure, with stand-in commands.
 Check 'd3d12-build-queue' { & pwsh -NoProfile -File "$repo\tools\build\test-d3d12-build.ps1" -OutputDir "$Out\d3d12-build-queue" }
 Check 'sdk-compiler-arguments' { & pwsh -NoProfile -File "$repo\tools\build\test-sdk-compiler.ps1" }
# One image from two trees and two output directories with the reproducible flags of umd-compiler.ps1 (BD-268).
# The debug path maps of the Vulkan headers in a RADV build: a missing or different map makes the link hang.
Check 'radv-header-maps' { & pwsh -NoProfile -File "$repo\tools\build\test-radv-header-maps.ps1" -Out "$Out\radv-header-maps" }
Check 'pdb-repro' { & pwsh -NoProfile -File "$repo\tools\build\test-pdb-repro.ps1" -Out (New-Item -ItemType Directory -Force "$Out\pdb-repro").FullName }
 Check 'release-flavour' { & python -m unittest discover -s "$repo\tools\release" -p 'test_release_flavour.py' }
 # BD-167: the source lookup of the flavour byte check (tools/release/flavour_bytes.py) on a throwaway repository. A
 # commit or a checkout that Git cannot read is an error, never the absence of a lab string.
 Check 'release-flavour-bytes' { & python -m unittest discover -s "$repo\tools\release" -p 'test_flavour_bytes.py' }
 # BD-322: the state catalog in the bytes of a staged payload (tools/release/state_catalog_bytes.py), which
 # build-release.ps1 runs for every flavour and with -NoProvenance: a router of another catalog is a finding.
 Check 'release-catalog-bytes' { & python -B -m unittest discover -s "$repo\tools\release" -p 'test_state_catalog_bytes.py' }
 # BD-166: the D3D11 configuration record of a staged package (tools/release/check_package_v3.py). b15 shipped a new
 # ICD with the old record and every D3D11 device failed with ERROR_CRC, so the record is checked in the package that
 # ships. The test stages a package of its own images: no device and no machine state.
 Check 'release-package-v3' { $env:TEMP=(New-Item -ItemType Directory -Force "$Out\release-package-v3").FullName; $env:TMP=$env:TEMP; & python -m unittest discover -s "$repo\tools\release" -p 'test_check_package_v3.py' }
 # The symbols of the shipped files (tools/release/symbols.py): a crash report, a lab dump and a debugger session
 # need the symbols of the exact bytes that ran, so the release archives them beside its build and the manifest
 # says which file belongs to which byte. The controls run on crafted images: no compiler and no machine state.
 Check 'release-symbols' { $env:TEMP=(New-Item -ItemType Directory -Force "$Out\release-symbols").FullName; $env:TMP=$env:TEMP; & python -m unittest discover -s "$repo\tools\release" -p 'test_symbols.py' }
 # BD-166: the version resource that the release build gives every PE file of the package (tools/build/versionstamp.py),
 # on images that the test builds itself: the stamp, its read-back through the Windows image loader, the M14C pins.
 Check 'version-stamp' { & python -m unittest discover -s "$repo\tools\build" -p 'test_versionstamp.py' }
 # BD-166: which records a release must carry, and the refusal of a shipped PE that nothing in versioninfo.json
 # stamps, both through the public release gate (tools/build/versionstamp.py check_release).
 Check 'version-stamp-records' { & python -m unittest discover -s "$repo\tools\build" -p 'test_versionstamp_records.py' }
 # The driver package's own AddReg against the release defaults table (BD-091): every setting the INF writes is the
 # released value and carries NOCLOBBER, so no install outside our installer closes a gate while another stays open.
 Check 'inf-gates' { & python "$repo\tools\quality\inf_gates.py" --defaults "$repo\tools\release\installer\registry-defaults.json" --out "$Out\inf-gates" }
Check 'family-manifest' { & python -B "$repo\tools\quality\family_manifest_check.py" --root $repo; if($LASTEXITCODE -eq 0){ & python -B -m unittest discover -s "$repo\tools\quality" -p 'test_family_manifest_check.py' }; if($LASTEXITCODE -eq 0){ & powershell -NoProfile -NonInteractive -File "$repo\tools\release\test-families.ps1" } }
 # BD-190: every setting the KMD reads is a catalog entry with the same code default. A name outside the catalog
 # reads as 0 at run time, which turned the boot logo and the lab diagnostics off without a log line.
 Check 'driver-state-settings' { & python "$repo\tools\state\check_settings.py" --root "$repo"; if($LASTEXITCODE -eq 0){ & python -I -m unittest discover -s "$repo\tools\state" -p 'test_check_settings.py' } }
 # BD-262: the catalog of every earlier published tester tag is in driver/state/history, so the state worker reads the
 # removal record of each of those releases by setting name. The release-set build runs the same check on each state worker row.
 # Its deadline is 600 s in gate-inputs.json, not the 180 s of the manifest (BD-382): the unit tests start about 100
 # git processes on small repositories. 15 s on the idle development PC; in the full suite of the tester.39 package
 # run of 2026-11-24 each of the 12 tests took 14 s to 24 s and the gate stopped at 180 s in the tenth test. The tests
 # now share one repository template (9 s idle). 600 s is 3 times the full-suite time of the old tests.
 Check 'driver-state-history' { $env:BC250_TEST_OUT=(New-Item -ItemType Directory -Force "$Out\driver-state-history").FullName; & python "$repo\tools\state\check_history.py" --repo "$repo"; if($LASTEXITCODE -eq 0){ & python -I -m unittest discover -s "$repo\tools\state" -p 'test_check_history.py' } }
 # The swap check of a KMD image: the host half reads the state catalog of an image, the lab half refuses a swap across
 # a catalog change before any change on the lab (A1 s3 of BD-223, tools/win/kmd-swap/README.md).
 Check 'kmd-swap-catalog' { & python -B -I -m unittest discover -s "$repo\tools\state" -p 'test_kmd_swap_catalog.py'; if($LASTEXITCODE -eq 0){ & powershell -NoProfile -NonInteractive -File "$repo\tools\win\kmd-swap\test-catalog-precheck.ps1" }; if($LASTEXITCODE -eq 0){ & powershell -NoProfile -NonInteractive -File "$repo\tools\win\kmd-swap\test-swap-sys.ps1" } }
 Check 'driver-state-x64' { & pwsh -NoProfile -File "$repo\tools\state\test.ps1" -Kits "$Kits" -Out "$Out\driver-state-x64" -Arch x64 }
 Check 'driver-state-x86' { & pwsh -NoProfile -File "$repo\tools\state\test.ps1" -Kits "$Kits" -Out "$Out\driver-state-x86" -Arch x86 }
 Check 'stored-fan-choice' { & pwsh -NoProfile -File "$repo\tools\state\test-fan-choice.ps1" -Kits "$Kits" -Out "$Out\stored-fan-choice" }
 Check 'driver-state-kernel' { & pwsh -NoProfile -File "$repo\tools\state\test-kernel.ps1" -Kits "$Kits" -Out "$Out\driver-state-kernel" }
 Check 'driver-state-package' { & powershell -NoProfile -NonInteractive -File "$repo\tools\release\test-state-package.ps1" -Out "$Out\driver-state-package" }
 Check 'driver-state-installer' { & pwsh -NoProfile -File "$repo\driver\state\installer-build.ps1" -Kits "$Kits" -Out "$Out\driver-state-installer" -Test }
 Check 'driver-state-lifecycle' { & powershell -NoProfile -NonInteractive -File "$repo\tools\release\test-state-lifecycle.ps1" }
 Check 'driver-state-rollback' { & powershell -NoProfile -NonInteractive -File "$repo\tools\release\test-legacy-rollback.ps1" }
 Check 'app-profiles-installer' { & powershell -NoProfile -NonInteractive -File "$repo\tools\release\test-app-profiles.ps1" }
 Check 'driver-state-consumer-syntax' { & powershell -NoProfile -NonInteractive -File "$repo\tools\state\test-consumer-syntax.ps1" }
 # Native consumers link the same state ABI. These gates never open a device or a window.
 Check 'driver-state-cli-x64' { & pwsh -NoProfile -File "$repo\tools\win\bc250kmd_cli\build.ps1" -Kits "$Kits" -Out "$Out\driver-state-cli-x64" -Arch x64 }
 Check 'driver-state-cli-x86' { & pwsh -NoProfile -File "$repo\tools\win\bc250kmd_cli\build.ps1" -Kits "$Kits" -Out "$Out\driver-state-cli-x86" -Arch x86 }
# BD-083: the OpenCL probe builds and gives its verdicts without an OpenCL driver (tools\win\clprobe\README.md).
Check 'clprobe' { & pwsh -NoProfile -File "$repo\tools\win\clprobe\test-host.ps1" -Kits "$Kits" -Out "$Out\clprobe" }
# BD-167 fix 9: the register-escape probe builds reproducibly and its verdict rules hold (tools\win\bd167probe\README.md).
Check 'bd167probe' { & pwsh -NoProfile -File "$repo\tools\win\bd167probe\test-host.ps1" -Kits "$Kits" -Out "$Out\bd167probe" }
 # The lab flavour of the CLI (BD-167: the raw diagnostic verbs) compiles too; test-flavour.ps1 checks both builds.
 Check 'driver-state-cli-lab-x64' { & pwsh -NoProfile -File "$repo\tools\win\bc250kmd_cli\build.ps1" -Kits "$Kits" -Out "$Out\driver-state-cli-lab-x64" -Arch x64 -Lab }
 Check 'driver-state-cumode-x64' { & pwsh -NoProfile -File "$repo\tools\win\cumode\build.ps1" -Kits "$Kits" -Out "$Out\driver-state-cumode-x64" -Arch x64 }
 Check 'driver-state-cumode-x86' { & pwsh -NoProfile -File "$repo\tools\win\cumode\build.ps1" -Kits "$Kits" -Out "$Out\driver-state-cumode-x86" -Arch x86 }
 Check 'driver-state-client-x64' { & pwsh -NoProfile -File "$repo\tools\state\test-client.ps1" -Kits "$Kits" -Out "$Out\driver-state-client-x64" -Arch x64 }
 Check 'driver-state-client-x86' { & pwsh -NoProfile -File "$repo\tools\state\test-client.ps1" -Kits "$Kits" -Out "$Out\driver-state-client-x86" -Arch x86 }
 Check 'driver-state-gui-batch' { & pwsh -NoProfile -File "$repo\tools\state\test-gui-batch.ps1" -Kits "$Kits" -Out "$Out\driver-state-gui-batch" }
 Check 'driver-state-overlay' {
  & pwsh -NoProfile -File "$repo\tools\win\bc250mon\test-state.ps1" -Out "$Out\driver-state-overlay"
  if($LASTEXITCODE -eq 0){ & pwsh -NoProfile -File "$repo\tools\win\bc250mon\test-lab-state.ps1" -Out "$Out\driver-state-overlay-lab" }
 }
 Check 'driver-state-infverif' {
  $infverif=Join-Path $Kits 'microsoft.windows.wdk.x64\c\tools\10.0.26100.0\x64\infverif.exe'
  if(-not (Test-Path -LiteralPath $infverif)){throw "InfVerif is required: $infverif"}
  $famDoc = Get-Content -LiteralPath "$repo\driver\families.json" -Raw | ConvertFrom-Json
  $relInfs = @($famDoc.families | Where-Object { $_.status -eq 'release' } | ForEach-Object { $_.inf } | Select-Object -Unique)
  if ($relInfs.Count -eq 0) { throw 'driver/families.json declares no release INFs' }
  foreach ($relInf in $relInfs) {
   & $infverif /h /v (Join-Path $repo $relInf)
   if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
  }
 }
 # Upgrade defaults and explicit clock choices must survive the same registry writes as an installation.
 Check 'registry-defaults' { & powershell -NoProfile -File "$repo\tools\release\test-registry-defaults.ps1" }
# BD-296: the installer's writer of both copies of DwmForceCpu, compiled as the installer compiles it (PS 5.1).
Check 'installer-route-switch' { & powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\tools\release\test-route-switch.ps1" }
# The work ledger gate must judge the manifest the builder is building from, not the published one. This parses
# build-release.ps1 and demands that the ledger call and the manifest read name one variable, so a path that is
# passed but wrong fails here instead of turning a train's own integrations into release debt.
Check 'ledger-call' { & pwsh -NoProfile -File "$repo\tools\release\test-ledger-call.ps1" -Out "$Out\ledger-call" }
 # BD-077: the installer half of the CU mode setting. The -CuMode switch must reach the registry plan, and
 # docs\testing\INSTALL.md must state the number of compute units of an install that does not use the switch.
 Check 'cu-mode-installer' { & powershell -NoProfile -File "$repo\tools\release\test-cu-mode-installer.ps1" -Repo $repo }
 # BD-183: the payload directories an install copies. rc5 of tester.31 would not install on 26200: the DriverStore
 # layout selects one directory, PowerShell unrolled that one-element list to a string, and the two += that follow
 # concatenated three names into '...\payload\toolssystem-tuningcontrol'. One decision in one function now, and
 # this holds it to a list even when it holds one name.
 Check 'install-payload-dirs' { & powershell -NoProfile -File "$repo\tools\release\test-install-dirs.ps1" }
 # BD-122: the consumers of the KMD's start record (start-confirm and the installer's verify), with fixtures in a
 # scratch key of HKCU that it removes again. Windows PowerShell 5.1, the shell a tester's installer runs in.
 Check 'start-record-consumers' { & powershell -NoProfile -File "$repo\tools\release\test-start-record.ps1" }
 # The start-confirm task's decision rules, with the recovered-reset cases of BD-269.
 Check 'start-confirm-rules' { & powershell -NoProfile -File "$repo\tools\release\test-start-confirm.ps1" }
 # The installer's own diagnostics of a start that did not pass (the decision, the readers and
 # the bounds), with the field case as a fixture. Windows PowerShell 5.1, the shell a tester runs.
 Check 'installer-diagnostics' { & powershell -NoProfile -File "$repo\tools\release\test-diagnostics.ps1" }
 # BD-389: the cause of a started driver whose desktop compositor did not start (the DWM events of this boot and
 # the imports of the driver's files), with the lab unit's readings as the fixture. Windows PowerShell 5.1.
 Check 'compositor-cause' { & powershell -NoProfile -File "$repo\tools\release\test-compositor-cause.ps1" }
 # BD-060 and BD-080: the INF restart directive, the resumed install's inputs, the DWM baseline, and the plan of the
 # two logon tasks (who confirms a driver start, and at whose logon). It writes files under Out and registers no
 # task. Until now it ran only inside test-dryrun.ps1, which needs a built package.
 Check 'session-checks' { & powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\tools\release\test-session-checks.ps1" -WorkRoot "$Out\session-checks" }
 # The engine units of the installer sources, among them BD-259 (the Vulkan loader decision, the loader step and the
 # verify verdict) and BD-192 (the Smart App Control state from CI\Policy with stand-in readers, and the preflight
 # lines). Until now they ran only inside test-dryrun.ps1, which needs a built package. -WorkRoot keeps the files
 # under Out: without it the test writes beside tools\release. Nothing in the registry, no driver, no restart.
 Check 'installer-engine-units' { & powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\tools\release\test-engine-units.ps1" -WorkRoot "$Out\installer-engine-units" }
 # Whose driver package does a graphics card use: the answer for each kind of reading, and dry runs of the real
 # uninstaller, which leaves a driver of another program alone. Synthetic readings, files under Out only.
 Check 'installer-driver-owner' { & powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\tools\release\test-driver-owner.ps1" -WorkRoot "$Out\installer-driver-owner" }
 # BD-325: the dry-run reading of the GPU firmware preflight line ([ok] with one or both hosts, refusals for the rest).
 Check 'release-firmware-preflight' { & powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\tools\release\test-firmware-preflight.ps1" }
 # The custom kernel signers policy builder: two throwaway certificates in memory, the policy it writes for them,
 # and its refusals. The ConfigCI cmdlets of Windows PowerShell 5.1. Files under Out only, no policy is activated.
 Check 'cks-policy' { & powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\tools\win\cks-policy\test.ps1" -WorkRoot "$Out\cks-policy" }
 # BD-296: the production removal block and the packaged dry-run assertion must agree before packaging.
 # The source-only test uses memory-only removal functions; it never invokes the uninstaller or registry.
 Check 'installer-uninstall-policy' { & powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\tools\release\test-uninstall-policy.ps1" }
 # BD-191: the legacy top-level copies under Parameters (the plan over driver/state/catalog.json and the raw selectors
 # of guard.c, the archive on a scratch key under HKCU that it removes again, the start-screen answer through a
 # memory-only state client, and the order of the steps in install.ps1).
 Check 'installer-legacy-parameters' { & powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\tools\release\test-legacy-parameters.ps1" -WorkRoot "$Out\installer-legacy-parameters" }
 # BD-160: the signer of the files outside the driver package (the test certificate, or a publisher certificate of the
 # store with a time stamp), the signtool arguments, the read-back of a signature, which files take which signer, and
 # where build-release.ps1 signs the submission CAB and the single-file setup. No store is opened, nothing is signed.
 Check 'release-user-mode-signing' { & powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\tools\release\test-user-mode-signing.ps1" -WorkRoot "$Out\release-user-mode-signing" }
 # Install update (docs/design/self-update.md). The writer: the content identities, the packs and the update manifest
 # (nagi_update.py). The release side: the committed signed fixture, the signtool wrap and the pinned signer, with a
 # changed byte, a signer that is not pinned and no signature as negative controls. The installer library under Windows
 # PowerShell 5.1: the plan, the apps link switch on real junctions, the pack check and the transaction decision, each
 # with mutants that the cases must catch, and the pinned list against the control application. End to end: apply.ps1
 # on a stand-in install (an apps update, a bad app that goes back, refusals, a driver handoff). Nothing in
 # %ProgramData% or the install folder of this PC is touched; every tree is under $Out.
 Check 'nagi-update-writer' { $env:BC250_TEST_OUT=(New-Item -ItemType Directory -Force "$Out\nagi-update-writer").FullName; & python -B -m unittest discover -s "$repo\tools\release" -p 'test_nagi_update.py' }
 Check 'nagi-update-release' { & pwsh -NoProfile -File "$repo\tools\release\test-nagi-update-release.ps1" -WorkRoot "$Out\nagi-update-release" }
 Check 'nagi-update-apply' { & powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\tools\release\test-nagi-update.ps1" -WorkRoot "$Out\nagi-update-apply" }
 Check 'nagi-update-apply-e2e' { & pwsh -NoProfile -File "$repo\tools\release\test-nagi-update-apply.ps1" -WorkRoot "$Out\nagi-update-apply-e2e" }
 # BD-163: the setup unit tests catch the cleanup and the permission list of the code before 0fdd8179 (two mutations
 # of Payload.cs), in folders of their own. Nothing in %ProgramData% is touched.
 Check 'setup-bd163-controls' { & pwsh -NoProfile -File "$repo\tools\win\amdgpu_wddm_setup\test-bd163-controls.ps1" -Out "$Out\setup-bd163-controls" }
 # The builder of the Windows 11 installer stick (docs/design/nagi-usb-installer.md): the shared C# policy,
 # planner and build-log functions, the Windows PowerShell 5.1 command line (list, inspect, dry run and the
 # identity read-back right before the erase) and the write phase with every disk operation injected, which
 # covers each start state of a stick and the step each failure is reported for. No storage cmdlet of this PC
 # runs and nothing outside $Out is written.
 Check 'nagi-usb' { & pwsh -NoProfile -File "$repo\tools\win\nagi-usb\test\test-nagi-usb.ps1" -Out "$Out\nagi-usb" }
 # Fact M898: a WinForms Label with a Dock and AutoSize off goes through 100x23 at each change of its text, which is
 # how the start window of rc4 flashed. The control application holds the rule at run time (--smoke-labels in its
 # build); this reads the installer's and the tools' PowerShell and the other C# windows. Its controls run in
 # quality-controls (test_winforms_labels.py).
 Check 'winforms-labels' { & python "$repo\tools\quality\winforms_labels.py" --root $repo }
 # The application the tester clicks was in no gate of this suite, and two defects of the b34 merges reached the
 # tree because of it: the source list of its two compiles lost its assignment, so the release flavour's lab twin
 # compiled no file at all (CS5001), and Crash.cs read a lab-only setting in every flavour, so the release image
 # carried the name of a diagnostic variable. Both were found by hand, days apart. These three gates close that:
 # the build itself, and the two static rules whose cost is seconds and which name the line.
 #
 # control-app is the build with -NoSmoke: the unit tests, the native DLL and CLI compiles, both flavours of the
 # application, the lab twin, and the image's flavour check. -NoSmoke leaves out only what starts the application
 # as a process (the smoke, report, recovery, perf, notice, loading, scroll and render runs), which needs a desktop
 # and minutes of it; the release build still runs all of them. It also passes -StartConfirmCore, which nothing
 # else does, so the rule the installer confirms a driver start by is read here too. Its deadline is 600 s, not
 # the 180 s of the manifest: the build takes 72 s on the idle development PC and this gate competes with 23
 # others for the same cores, and a gate with no room over its own cost is a flaky gate (the same reason the
 # ledger and release-provenance gates hold 600 s).
 Check 'control-app' { & pwsh -NoProfile -File "$repo\tools\win\amdgpu_wddm_control\build.ps1" -Kits "$Kits" -Out "$Out\control-app" -NoSmoke -StartConfirmCore "$repo\tools\release\installer\start-confirm-core.ps1" }
 # Every variable a build recipe reads is written somewhere in that recipe (tools\quality\check-unassigned.ps1,
 # PowerShell's own parser). This is the rule the lost assignment broke, and it reads all 105 recipes in 3 s.
 Check 'script-variables' { & pwsh -NoProfile -File "$repo\tools\quality\check-unassigned.ps1" -Recipes -Repo $repo }
 # One variable has one spelling in each scope that writes it (tools\quality\check-variable-case.ps1, PowerShell's own
 # parser). PowerShell variable names ignore case, so $report = @{...} wrote a table into the [string]$Report
 # parameter of build-release-set.ps1 and 4 of its 32 tests failed while a package was cut. It reads every tracked
 # .ps1 and .psm1 of the repository except the records, about 580 files in 12 s on the idle development PC and 42 s
 # under load. Its deadline is its own 300 s in gate-inputs.json, outside quality-controls, which runs only its
 # planted controls. It declares no inputs: it reads the file list of git and scripts in every directory, which no
 # input group covers, so it runs in every suite.
 Check 'variable-case' { & pwsh -NoProfile -File "$repo\tools\quality\check-variable-case.ps1" -Repo $repo }
 # No function of tools\ or driver\ has the name of a built-in alias, which PowerShell runs in its place (rc3 B4:
 # 'function Cli' ran Clear-Item). The fixed list is powershell-builtin-aliases.txt; the planted controls are in
 # test_check_function_alias.py (quality-controls). Like variable-case it reads the file list of git: no inputs.
 Check 'function-alias' { & pwsh -NoProfile -File "$repo\tools\quality\check-function-alias.ps1" -Repo $repo }
 # No script block that a function converts to a .NET delegate reads a variable of that function
 # (tools\quality\check-delegate-scope.ps1): C# calls the delegate after the function returned, and PowerShell then
 # finds $null or a caller's variable of the same name. The stage signature verifier of the installer stopped every
 # upgrade with Secure Boot on that way. The planted controls are in test_check_delegate_scope.py (quality-controls).
 # Like function-alias it reads the file list of git: no inputs.
 Check 'delegate-scope' { & pwsh -NoProfile -File "$repo\tools\quality\check-delegate-scope.ps1" -Repo $repo }
 # Every read of one of the four lab-only settings in the control application's sources is inside its flavour
 # guard (tools\quality\flavour_sources.py). The build proves the same thing on the built image; this names the
 # file and the line without a compiler. Both gates' planted controls run in quality-controls.
 Check 'flavour-sources' { & python "$repo\tools\quality\flavour_sources.py" --root $repo --out "$Out\flavour-sources" }
 # Every recipe config resolves in both flavours, and every read of a config's key finds the key or looks it up
 # first (tools\quality\check-recipe-configs.ps1). Under the Set-StrictMode 3.0 of common.ps1 an absent key is an
 # error: the release flavour of nine configs stopped on release_options before meson ran, and three configs would
 # have stopped on the ships map after ninja in either flavour. It runs each script's own option resolution, 150 of
 # them (build-mesa.ps1 with each compiler and variant), needs no source checkout and compiles nothing, in 3 s. Its
 # planted controls run in quality-controls.
 Check 'recipe-configs' { & pwsh -NoProfile -File "$repo\tools\quality\check-recipe-configs.ps1" -Repo $repo -Out "$Out\recipe-configs" }
 # BD-076: the OpenGL ICD registration of the installer. The architecture list of the release, the values of each
 # architecture in it, the ICD file check, the restore plan of the uninstaller and the step of an install that
 # registers fewer architectures than the computer holds. It writes a scratch key under HKCU and a folder under
 # %TEMP% and removes both. Like session-checks above it ran only inside test-dryrun.ps1, which needs a built
 # package, so a change of the registration could reach a release before any gate read it. Windows PowerShell 5.1,
 # the shell a tester's installer runs in. Without -Package it reads no package and checks the sources instead.
 Check 'opengl-icd' { & powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\tools\release\test-opengl-icd.ps1" -Installer "$repo\tools\release\installer" }
 # The ICD's own build tree is not in the repository, and the 2026-10-10 cleanup removed the one this gate had.
 # BC250_RADV_BUILD names the build database; the package round of a set build sets it from -RadvBuild.
 # radv-contract is a release gate (release_only of gate-inputs.json), so in practice it always refuses without it.
 CheckVar 'radv-contract' (Get-QualityVariableGateStatus $Profile) ([ordered]@{ BC250_RADV_BUILD = $radvBuild }) @("$radvBuild\compile_commands.json") `
   { & python "$repo\tools\quality\prototype_gate.py" --compile-commands "$radvBuild\compile_commands.json" --out "$Out\radv-contract" }
 # The same case as radv-contract above: the user-mode driver's build database is not in the repository.
 CheckUmd 'umd-contract' @("$umdBuild\compile_commands.json") `
   { & python "$repo\tools\quality\prototype_gate.py" --compile-commands "$umdBuild\compile_commands.json" --match '/src/gallium/(frontends/d3d10umd|targets/d3d10umd|drivers/zink)/' --out "$Out\umd-contract" }
 Check 'vsync-vector' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_vsync_vector.ps1" -Root $Workspace -Out "$Out\vsync-vector" }
Check 'paging-ddi-status' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_ddi_status.ps1" -Root $Workspace -Out "$Out\paging-ddi-status" }
Check 'paging-ddi-status-refusal-success' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_ddi_status.ps1" -Root $Workspace -Out "$Out\paging-ddi-status-refusal-success" -Mutation refusal-success }
Check 'paging-ddi-status-pending-success' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_ddi_status.ps1" -Root $Workspace -Out "$Out\paging-ddi-status-pending-success" -Mutation pending-success }
# BD-235: the rules of the bounded host test runner (host_native.ps1) with child fixtures: exit 0 or 1 to go with the
# summary, one summary, the FAIL count, the deadline.
Check 'host-native' { & pwsh -NoProfile -File "$repo\driver\kmd\test\test_host_native.ps1" -Root $Workspace -Out "$Out\host-native" }
# BD-235: the BuildPagingBuffer statuses through wddm.c's own DDI code, and three negative controls (the rules before Q3
# and Q3a).
Check 'paging-build' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_build.ps1" -Root $Workspace -Out "$Out\paging-build" }
Check 'paging-build-absorb-inner-failure' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_build.ps1" -Root $Workspace -Out "$Out\paging-build-absorb-inner-failure" -Mutation absorb-inner-failure }
Check 'paging-build-cpu-virtual-ignore' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_build.ps1" -Root $Workspace -Out "$Out\paging-build-cpu-virtual-ignore" -Mutation cpu-virtual-ignore }
Check 'paging-build-unmarked-failure' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_build.ps1" -Root $Workspace -Out "$Out\paging-build-unmarked-failure" -Mutation unmarked-failure }
# BD-235 Q3a: the journal's stamps pass a failed build's record, also when the OS reuses its buffer range.
Check 'paging-journal' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_journal.ps1" -Root $Workspace -Out "$Out\paging-journal" }
Check 'paging-journal-stamp-failed' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_journal.ps1" -Root $Workspace -Out "$Out\paging-journal-stamp-failed" -Mutation stamp-failed }
Check 'paging-journal-stamp-fence-any-adapter' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_journal.ps1" -Root $Workspace -Out "$Out\paging-journal-stamp-fence-any-adapter" -Mutation stamp-fence-any-adapter }
Check 'paging-journal-stamp-seq-any-adapter' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_journal.ps1" -Root $Workspace -Out "$Out\paging-journal-stamp-seq-any-adapter" -Mutation stamp-seq-any-adapter }
# BD-235: no raw ring writer runs beside OS paging. The SDMA0 writers, their paths and the orders they need (with five
# controls of its own), and the escapes admitted under FullWddm in both flavours, with a negative control.
Check 'sdma0-writers' { & python -B "$repo\driver\kmd\test\check_sdma0_writers.py" --source "$repo\driver\kmd" }
Check 'escape-admission' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_escape_admission.ps1" -Root $Workspace -Out "$Out\escape-admission" }
Check 'escape-admission-admit-fence' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_escape_admission.ps1" -Root $Workspace -Out "$Out\escape-admission-admit-fence" -Mutation admit-fence }
 Check 'ih-consume' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_ih_consume.ps1" -Root $Workspace -Out "$Out\ih-consume" }
 Check 'dpm' { & pwsh -NoProfile -File "$repo\driver\shim\test\run_dpm.ps1" -Out "$Out\dpm" -Kits "$Kits" }
 Check 'dpm-ss' { & pwsh -NoProfile -File "$repo\driver\shim\test\run_dpm_ss.ps1" -Out "$Out\dpm-ss" -Kits "$Kits" }
 # BD-329: the sustained raise and its landing guard, each with a negative control.
 Check 'dpm-no-sustain' { & pwsh -NoProfile -File "$repo\driver\shim\test\run_dpm.ps1" -Out "$Out\dpm-no-sustain" -Kits "$Kits" -NoSustain -ExpectFailure }
 Check 'dpm-no-sustain-guard' { & pwsh -NoProfile -File "$repo\driver\shim\test\run_dpm.ps1" -Out "$Out\dpm-no-sustain-guard" -Kits "$Kits" -NoSustainGuard -ExpectFailure }
 # BD-329: the thermal ramp's fast lane and its temperature top, each with a negative control.
 Check 'dpm-no-ramp-fast' { & pwsh -NoProfile -File "$repo\driver\shim\test\run_dpm.ps1" -Out "$Out\dpm-no-ramp-fast" -Kits "$Kits" -NoRampFast -ExpectFailure }
 Check 'dpm-ramp-fast-unbounded' { & pwsh -NoProfile -File "$repo\driver\shim\test\run_dpm.ps1" -Out "$Out\dpm-ramp-fast-unbounded" -Kits "$Kits" -RampFastUnbounded -ExpectFailure }
 Check 'dpm-ramp-fast-ignore-target' { & pwsh -NoProfile -File "$repo\driver\shim\test\run_dpm.ps1" -Out "$Out\dpm-ramp-fast-ignore-target" -Kits "$Kits" -RampFastIgnoreTarget -ExpectFailure }
 Check 'cpu' { & pwsh -NoProfile -File "$repo\driver\shim\test\run_cpu.ps1" -Out "$Out\cpu" -Kits "$Kits" }
 Check 'clock-policy' { & pwsh -NoProfile -File "$repo\driver\shim\test\run_clock.ps1" -Root $Workspace -Out "$Out\clock-policy" }
 Check 'oc-tiers' { & pwsh -NoProfile -File "$repo\driver\shim\test\run_oc.ps1" -Root $Workspace -Out "$Out\oc-tiers" }
 Check 'smu-native' { & pwsh -NoProfile -File "$repo\driver\shim\test\run_smu_native.ps1" -Root $Workspace -Out "$Out\smu-native" }
 Check 'cu-mode' { & pwsh -NoProfile -File "$repo\driver\shim\test\run_cu_mode.ps1" -Out "$Out\cu-mode" -Kits "$Kits" }
 Check 'uma-policy' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_uma.ps1" -Root $Workspace -Out "$Out\uma-policy" }
 Check 'uma-request' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_uma_request.ps1" -Root $Workspace -Out "$Out\uma-request" }
 Check 'uma-probe' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_uma_probe.ps1" -Root $Workspace -Out "$Out\uma-probe" }
 # The CRB state machine of the TPM filter driver, with the address and undefined-behaviour sanitizers of the workspace clang.
 Check 'tpm-crb' { & pwsh -NoProfile -File "$repo\driver\tpm\test\run.ps1" -Out "$Out\tpm-crb" }
 Check 'board-memory-identity' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_board_identity.ps1" -Root $Workspace -Out "$Out\board-memory-identity" }
 Check 'board-memory-identity-qualification' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_board_identity_qualification.ps1" -Root $Workspace -Out "$Out\board-memory-identity-qualification" }
 Check 'board-memory-detect' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_board_memory_detect.ps1" -Root $Workspace -Out "$Out\board-memory-detect" }
 Check 'board-memory-transport' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_uma_transport.ps1" -Root $Workspace -Out "$Out\board-memory-transport" }
 Check 'board-memory-service' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_board_memory_service.ps1" -Root $Workspace -Out "$Out\board-memory-service" }
 Check 'board-memory-store' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_board_memory_store.ps1" -Root $Workspace -Out "$Out\board-memory-store" }
 Check 'board-memory-write' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_board_memory_write.ps1" -Root $Workspace -Out "$Out\board-memory-write" }
 Check 'board-provider' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_board_provider.ps1" -Root $Workspace -Out "$Out\board-provider" }
 Check 'board-provider-admission-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_board_provider.ps1" -Root $Workspace -Out "$Out\board-provider-admission-control" -Mutation admission }
 Check 'hwinfo' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_hwinfo.ps1" -Root $Workspace -Out "$Out\hwinfo" }
 Check 'adapter-owner' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_adapter_owner.ps1" -Root $Workspace -Out "$Out\adapter-owner" }
 Check 'adapter-owner-row-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_adapter_owner.ps1" -Root $Workspace -Out "$Out\adapter-owner-row-control" -Mutation row }
 Check 'inventory-pair' { & python -I -B "$repo\tools\trace\test_inventory_pair.py" }
 Check 'inventory-capture' {
     foreach ($rule in 'attempt','write','recording','skip','none') {
         & pwsh -NoProfile -File "$repo\driver\kmd\test\run_inventory.ps1" -Root $Workspace -Out "$Out\inventory-capture\$rule" -Capture -Mutation $rule
         if ($LASTEXITCODE) { throw "Inventory capture failed at $rule" }
     }
 }
 Check 'inventory-report' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_inventory_report.ps1" -Root $Workspace -Out "$Out\inventory-report" }
 Check 'device-admission' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_device_admission.ps1" -Root $Workspace -Out "$Out\device-admission" }
 Check 'device-admission-capture' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_device_admission.ps1" -Root $Workspace -Out "$Out\device-admission-capture" -Capture }
 Check 'device-admission-row-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_device_admission.ps1" -Root $Workspace -Out "$Out\device-admission-row-control" -Mutation row }
 Check 'device-admission-subsystem-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_device_admission.ps1" -Root $Workspace -Out "$Out\device-admission-subsystem-control" -Mutation subsystem }
 Check 'device-admission-revision-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_device_admission.ps1" -Root $Workspace -Out "$Out\device-admission-revision-control" -Mutation revision }
 Check 'device-admission-procedure-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_device_admission.ps1" -Root $Workspace -Out "$Out\device-admission-procedure-control" -Mutation procedure }
 Check 'device-admission-topology-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_device_admission.ps1" -Root $Workspace -Out "$Out\device-admission-topology-control" -Mutation topology }
 Check 'device-admission-ending-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_device_admission.ps1" -Root $Workspace -Out "$Out\device-admission-ending-control" -Mutation ending }
 Check 'device-admission-inventory-only-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_device_admission.ps1" -Root $Workspace -Out "$Out\device-admission-inventory-only-control" -Mutation inventory-only }
 Check 'device-admission-capture-procedure-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_device_admission.ps1" -Root $Workspace -Out "$Out\device-admission-capture-procedure-control" -Capture -Mutation procedure }
 Check 'device-admission-capture-subsystem-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_device_admission.ps1" -Root $Workspace -Out "$Out\device-admission-capture-subsystem-control" -Capture -Mutation subsystem }
 Check 'device-admission-capture-revision-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_device_admission.ps1" -Root $Workspace -Out "$Out\device-admission-capture-revision-control" -Capture -Mutation revision }
 Check 'start-admission-capture' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_start_admission.ps1" -Root $Workspace -Out "$Out\start-admission-capture" -Capture }
 Check 'start-admission' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_start_admission.ps1" -Root $Workspace -Out "$Out\start-admission" }
 Check 'start-admission-range-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_start_admission.ps1" -Root $Workspace -Out "$Out\start-admission-range-control" -Mutation range }
 Check 'start-admission-length-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_start_admission.ps1" -Root $Workspace -Out "$Out\start-admission-length-control" -Mutation length }
 Check 'start-admission-list-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_start_admission.ps1" -Root $Workspace -Out "$Out\start-admission-list-control" -Mutation list }
 Check 'start-admission-size-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_start_admission.ps1" -Root $Workspace -Out "$Out\start-admission-size-control" -Mutation size }
 Check 'start-admission-short-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_start_admission.ps1" -Root $Workspace -Out "$Out\start-admission-short-control" -Mutation short }
 Check 'start-admission-board-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_start_admission.ps1" -Root $Workspace -Out "$Out\start-admission-board-control" -Mutation board }
 Check 'start-admission-capture-board-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_start_admission.ps1" -Root $Workspace -Out "$Out\start-admission-capture-board-control" -Capture -Mutation board }
 Check 'start-admission-post-inventory-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_start_admission.ps1" -Root $Workspace -Out "$Out\start-admission-post-inventory-control" -Mutation post-inventory }
 Check 'start-admission-capture-post-inventory-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_start_admission.ps1" -Root $Workspace -Out "$Out\start-admission-capture-post-inventory-control" -Capture -Mutation post-inventory }
 Check 'hw-limits' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_hw_limits.ps1" -Root $Workspace -Out "$Out\hw-limits" }
 Check 'phoenix-header-contract' { & python -I -B "$repo\tools\quality\m2_phoenix_contract.py" --clang-cl "$Workspace\toolchain\llvm-23.1.4-win64\bin\clang-cl.exe" }
 Check 'hw-limits-controls' {
     foreach($rule in @('bar2','rlc-v24','staging-overflow','submit-family','wddm-guard','vram-cap','iommu-limit','caps-family','dma-bits-44','remapped-skip-syslimit','native-virtual-iommu','phys-transfer-iommu','iommu-caps-gate','map-aperture2-refuse','vram-top-reserved','vram-tail-covers','clock-tsc-spread','clock-tsc-bounds','calibrate-clock-valid','mmio-cyan-start-gate','mmio-cyan-accessor','vram-cyan-guard','dcn201-direct-mmio-guard','aperture-addr-mask-44','vidmm-aperture-mask','gfx-aperture-guard','wddm-timeout-snapshot-guard','wddm-paging-timeout-guard','wddm-submit-progress-guard','wddm-adapter-sample-guard','gfx-trace-rlc-guard','ih-fault-report-guard','connector-interrupt-guard','opm-query-render-only-guard','opm-create-render-only-guard','present-displayonly-render-only-guard','vidpn-hwcap-render-only-guard')){
         & pwsh -NoProfile -File "$repo\driver\kmd\test\run_hw_limits.ps1" -Root $Workspace -Out "$Out\hw-limits-controls\$rule" -Mutation $rule
         if($LASTEXITCODE -ne 0){ exit 1 }
     }
 }
 Check 'multigpu-lifecycle' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_multigpu_lifecycle.ps1" -Root $Workspace -Out "$Out\multigpu-lifecycle" }
 Check 'multigpu-lifecycle-controls' {
     foreach($rule in @('hang-stop-early','hang-pause-leak','fan-single-slot','traced-shared-counter')){
         & pwsh -NoProfile -File "$repo\driver\kmd\test\run_multigpu_lifecycle.ps1" -Root $Workspace -Out "$Out\multigpu-lifecycle-controls\$rule" -Mutation $rule
         if($LASTEXITCODE -ne 0){ exit 1 }
     }
 }
 Check 'multigpu-two-adapter' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_multigpu_two_adapter.ps1" -Root $Workspace -Out "$Out\multigpu-two-adapter" }
 Check 'multigpu-two-adapter-controls' {
     foreach($rule in @('smu-metrics-shared-refusal','amd-identity-shared-log','hang-stop-early','adapter-owner-single-lock')){
         & pwsh -NoProfile -File "$repo\driver\kmd\test\run_multigpu_two_adapter.ps1" -Root $Workspace -Out "$Out\multigpu-two-adapter-controls\$rule" -Mutation $rule
         if($LASTEXITCODE -ne 0){ exit 1 }
     }
 }
 Check 'ip-discovery' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_ip_discovery.ps1" -Root $Workspace -Out "$Out\ip-discovery" }
 Check 'ip-discovery-controls' {
     foreach($rule in @('image','table','end','record','die','cut','vcn','variant','wide')){
         & pwsh -NoProfile -File "$repo\driver\kmd\test\run_ip_discovery.ps1" -Root $Workspace -Out "$Out\ip-discovery-controls\$rule" -Mutation $rule
         if($LASTEXITCODE -ne 0){ exit 1 }
     }
 }
 Check 'inventory' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_inventory.ps1" -Root $Workspace -Out "$Out\inventory" }
 Check 'inventory-controls' {
     foreach($rule in @('high','aperture','place','size','twice','status','wait','limit','version','where','second','bases','zero','damaged','gate','fixed','memory','stop')){
         & pwsh -NoProfile -File "$repo\driver\kmd\test\run_inventory.ps1" -Root $Workspace -Out "$Out\inventory-controls\$rule" -Mutation $rule
         if($LASTEXITCODE -ne 0){ exit 1 }
     }
 }
 Check 'access-forms' { & python -B "$repo\tools\quality\access_forms.py" --root $repo; if($LASTEXITCODE -eq 0){ & python -B -m unittest discover -s "$repo\tools\quality" -p 'test_access_forms.py' } }
 Check 'access-record-reader' { $env:TEMP=(New-Item -ItemType Directory -Force "$Out\access-record-reader").FullName; $env:TMP=$env:TEMP; & python -B -m unittest discover -s "$repo\tools\trace" -p 'test_access_record.py' }
 Check 'access-record' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record" }
 Check 'access-record-lost-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-lost-control" -Mutation lost }
 Check 'access-record-order-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-order-control" -Mutation order }
 Check 'access-record-writers-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-writers-control" -Mutation writers }
 Check 'access-record-inside-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-inside-control" -Mutation inside }
 Check 'access-record-kind-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-kind-control" -Mutation kind }
 Check 'access-record-owner-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-owner-control" -Mutation owner }
 Check 'access-record-maps-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-maps-control" -Mutation maps }
 Check 'access-record-begin-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-begin-control" -Mutation begin }
 Check 'access-record-end-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-end-control" -Mutation end }
 Check 'access-record-unmap-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-unmap-control" -Mutation unmap }
 Check 'access-record-borrow-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-borrow-control" -Mutation borrow }
 Check 'access-record-count-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-count-control" -Mutation count }
 Check 'access-record-place-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-place-control" -Mutation place }
 Check 'access-record-gone-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-gone-control" -Mutation gone }
 Check 'access-record-early-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-early-control" -Mutation early }
 Check 'access-record-foreign-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-foreign-control" -Mutation foreign }
 Check 'access-record-short-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-short-control" -Mutation short }
 Check 'access-record-apcs-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-apcs-control" -Mutation apcs }
 Check 'access-record-keep-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-keep-control" -Mutation keep }
 Check 'access-record-unload-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-unload-control" -Mutation unload }
 Check 'access-record-init-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-init-control" -Mutation init }
 Check 'access-record-name-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-name-control" -Mutation name }
 Check 'access-record-late-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-late-control" -Mutation late }
 Check 'access-record-out-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-out-control" -Mutation out }
 Check 'access-record-after-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-after-control" -Mutation after }
 Check 'access-record-before-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-before-control" -Mutation before }
 Check 'access-record-missed-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-missed-control" -Mutation missed }
 Check 'access-record-map-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-map-control" -Mutation map }
 Check 'access-record-again-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-again-control" -Mutation again }
 Check 'access-record-quiet-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-quiet-control" -Mutation quiet }
 Check 'access-record-ranges-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-ranges-control" -Mutation ranges }
 Check 'access-record-moved-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-moved-control" -Mutation moved }
 Check 'access-record-length-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-length-control" -Mutation length }
 Check 'access-record-failed-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-failed-control" -Mutation failed }
 Check 'access-record-refused-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-refused-control" -Mutation refused }
 Check 'access-record-taken-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-taken-control" -Mutation taken }
 Check 'access-record-attempt-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-attempt-control" -Mutation attempt }
 Check 'access-record-result-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-result-control" -Mutation result }
 Check 'access-record-answer-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-answer-control" -Mutation answer }
 Check 'access-record-logorder-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-logorder-control" -Mutation logorder }
 Check 'access-record-clock-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-clock-control" -Mutation clock }
 Check 'access-record-keeplog-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-keeplog-control" -Mutation keeplog }
 Check 'access-record-logapcs-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-logapcs-control" -Mutation logapcs }
 Check 'access-record-prior-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-prior-control" -Mutation prior }
 Check 'access-record-open-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_access_record.ps1" -Root $Workspace -Out "$Out\access-record-open-control" -Mutation open }
 Check 'adapter-owner-admission-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_adapter_owner.ps1" -Root $Workspace -Out "$Out\adapter-owner-admission-control" -Mutation admission }
 Check 'adapter-owner-cleanup-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_adapter_owner.ps1" -Root $Workspace -Out "$Out\adapter-owner-cleanup-control" -Mutation cleanup }
 Check 'adapter-owner-quarantine-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_adapter_owner.ps1" -Root $Workspace -Out "$Out\adapter-owner-quarantine-control" -Mutation poison }
 Check 'adapter-owner-bootmark-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_adapter_owner.ps1" -Root $Workspace -Out "$Out\adapter-owner-bootmark-control" -Mutation bootmark }
 Check 'adapter-owner-multi-duplicate-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_adapter_owner.ps1" -Root $Workspace -Out "$Out\adapter-owner-multi-duplicate-control" -Mutation multi-duplicate }
 Check 'adapter-owner-multi-limit-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_adapter_owner.ps1" -Root $Workspace -Out "$Out\adapter-owner-multi-limit-control" -Mutation multi-limit }
 Check 'hang-progress' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_hang_progress.ps1" -Root $Workspace -Out "$Out\hang-progress" }
 Check 'wave-reader' { & pwsh -NoProfile -File "$repo\driver\shim\test\run_wave.ps1" -Kits $Kits -Out "$Out\wave-reader" }
 Check 'wave-access' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_wave_access.ps1" -Kits $Kits -Out "$Out\wave-access" }
 Check 'wave-recovery' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_wave_recovery.ps1" -Kits $Kits -Out "$Out\wave-recovery" }
 # Compile the retained HIP journal with host kernel primitives; the ownership mutation must fail an assertion.
 Check 'hip-journal' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_hip_journal.ps1" -Kits "$Kits" -Out "$Out\hip-journal" }
 Check 'hip-journal-owner-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_hip_journal.ps1" -Kits "$Kits" -Out "$Out\hip-journal-owner-control" -OmitProcessCheck -ExpectFailure }
 # BD-114: the private submit watchdog's budget, its progress window, its head stamp and the aborted-fence
 # answer, with the source checks that hold wddm.c to the same decisions (the host test cannot compile it).
 Check 'recovery-protocol' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_recovery_protocol.ps1" -Root $Workspace -Out "$Out\recovery-protocol" }
 Check 'submit-watchdog' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_submit_watchdog.ps1" -Root $Workspace -Out "$Out\submit-watchdog" }
 Check 'ring-gap' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_ring_gap.ps1" -Root $Workspace -Out "$Out\ring-gap" }
 Check 'paging-queue' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_queue.ps1" -Root $Workspace -Out "$Out\paging-queue" }
 Check 'paging-queue-no-quota' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_queue.ps1" -Root $Workspace -Out "$Out\paging-queue-no-quota" -Mutation '--drop-quota' -ExpectFailure }
 # BD-114 7.1: node 1's deadline and timer priced from the old flat 500 ms again must fail by a CHECK.
 Check 'paging-queue-flat-budget' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_queue.ps1" -Root $Workspace -Out "$Out\paging-queue-flat-budget" -Mutation '--flat-paging-budget' -ExpectFailure }
 # BD-085: the same queue harness plus the actual preempt/report pass - the DMA boundary, the completion-before-
 # preemption order, same-fence scheduler replay and the native root gate. It was in no gate and rotted twice
 # (KMD172 renamed the report pass, KMD231 gave it the hang-recovery node state), so it is here now.
 Check 'paging-preemption' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_preemption.ps1" -Root $Workspace -Out "$Out\paging-preemption" }
 Check 'paging-preemption-old-drain' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_preemption.ps1" -Root $Workspace -Out "$Out\paging-preemption-old-drain" -Mutation '--old-drain' -ExpectFailure }
 Check 'paging-preemption-any-root' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_preemption.ps1" -Root $Workspace -Out "$Out\paging-preemption-any-root" -AnyRootNative -ExpectFailure }
 # One control per half of the native root gate: dropping only the 4 KiB alignment check left the whole suite
 # green until the misaligned-root check was added (BD-085 review finding 2).
 Check 'paging-preemption-any-align' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_preemption.ps1" -Root $Workspace -Out "$Out\paging-preemption-any-align" -AnyAlignNative -ExpectFailure }
 # F-q44-mem-4: a rejected node-0 submit (STATUS_INVALID_PARAMETER) completes only after the packets ahead of it.
 Check 'paging-preemption-early-reject' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_paging_preemption.ps1" -Root $Workspace -Out "$Out\paging-preemption-early-reject" -Mutation '--early-reject' -ExpectFailure }
 Check 'surface-layout' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_dcn_translate.ps1" -Root $Workspace -Out "$Out\surface-layout" -Kits "$Kits" }
 Check 'gdi-admission' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_gdi_admission.ps1" -Root $Workspace -Out "$Out\gdi-admission" -Kits "$Kits" }
 # F-q44-mem-3: the actual OpenAllocation with the pool failed at the first, a middle and the last allocation, and
 # one control per property: the NO_MEMORY answer, the freeing of the earlier objects, the per-call counts.
 Check 'open-allocation' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_open_allocation.ps1" -Root $Workspace -Out "$Out\open-allocation" -Kits "$Kits" }
 Check 'open-allocation-success-null' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_open_allocation.ps1" -Root $Workspace -Out "$Out\open-allocation-success-null" -Kits "$Kits" -Mutation '--success-null' -ExpectFailure }
 Check 'open-allocation-keep-earlier' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_open_allocation.ps1" -Root $Workspace -Out "$Out\open-allocation-keep-earlier" -Kits "$Kits" -Mutation '--keep-earlier' -ExpectFailure }
 Check 'open-allocation-count-at-once' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_open_allocation.ps1" -Root $Workspace -Out "$Out\open-allocation-count-at-once" -Kits "$Kits" -Mutation '--count-at-once' -ExpectFailure }
 Check 'open-allocation-refusal-null' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_open_allocation.ps1" -Root $Workspace -Out "$Out\open-allocation-refusal-null" -Kits "$Kits" -Mutation '--refusal-null' -ExpectFailure }
 Check 'open-allocation-refusal-uncounted' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_open_allocation.ps1" -Root $Workspace -Out "$Out\open-allocation-refusal-uncounted" -Kits "$Kits" -Mutation '--refusal-uncounted' -ExpectFailure }
 Check 'gdi-render' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_gdi_render.ps1" -Root $Workspace -Out "$Out\gdi-render" -Kits "$Kits" }
 # BD-306: the same-surface order for any count. The negative controls bring back the 32-item limit of the
 # first version and break the sorted window; the strip scrolls and the random comparison must see them.
 Check 'gdi-render-order-limit-32' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_gdi_render.ps1" -Root $Workspace -Out "$Out\gdi-render-order-limit-32" -Kits "$Kits" -Mutation order-limit-32 }
 Check 'gdi-render-order-window' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_gdi_render.ps1" -Root $Workspace -Out "$Out\gdi-render-order-window" -Kits "$Kits" -Mutation order-window }
 # The walk of the OS command buffer, with the page behind the buffer inaccessible: the review r1
 # over-read was invisible to a test that only compares return values (driver\kmd\gdi_walk.h).
 Check 'gdi-walk' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_gdi_walk.ps1" -Root $Workspace -Out "$Out\gdi-walk" -Kits "$Kits" }
 # The GDI compute path: the code object gate (which rebuilds the kernels where the device compiler
 # is present and checks the recorded hashes where it is not) and the dispatch host test.
 Check 'gdi-kernels' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_gdi_kernels.ps1" -Root $Workspace -Out "$Out\gdi-kernels" -Kits "$Kits" }
 Check 'display-modes' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_display_modes.ps1" -Root $Workspace -Out "$Out\display-modes" -Kits "$Kits" }
 Check 'vidpn-flip' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_vidpn_flip.ps1" -Root $Workspace -Out "$Out\vidpn-flip" }
 # BD-170 r6: each rule of wddm.c's flip state machine broken in a copy of the extracted source; every one must fail.
 # Its deadline is 900 s in gate-inputs.json: 57 s to 168.4 s over the passing runs of 2026-10-28, and three FAILs at
 # the old 180 s in KMD package rows under load. 900 s is 5.3x the worst passing run.
 Check 'vidpn-flip-controls' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_vidpn_flip.ps1" -Root $Workspace -Out "$Out\vidpn-flip-controls" -Mutation all }
 # The lab flavour's witnesses (BD-167 switch): read after the shipping decision, never change it; each control must fail.
 Check 'vidpn-flip-lab' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_vidpn_flip.ps1" -Root $Workspace -Out "$Out\vidpn-flip-lab" -Lab }
 # Its deadline is 900 s in gate-inputs.json, as for vidpn-flip-controls: the same mutation run with the lab switch.
 # 128 s in the tester.39 rc1 package, and a stop at the old 180 s in both flavours of the rc2 package (BD-382).
 Check 'vidpn-flip-lab-controls' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_vidpn_flip.ps1" -Root $Workspace -Out "$Out\vidpn-flip-lab-controls" -Lab -Mutation all }
 Check 'scanout-admit' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_scanout_admit.ps1" -Root $Workspace -Out "$Out\scanout-admit" -Kits "$Kits" }
 # BD-289: the flip target mapping under the scan-out mutex; the nolock control passes only when the model faults.
 Check 'scanout-lock' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_scanout_lock.ps1" -Root $Workspace -Out "$Out\scanout-lock" }
 Check 'scanout-lock-nolock-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_scanout_lock.ps1" -Root $Workspace -Out "$Out\scanout-lock-nolock-control" -Mutation nolock }
 # BD-289 second form: the blit keeps its source and destination mappings; the per-present control passes only when
 # the old shape flips 2 MiB regions of the PTE pool model between large and 4 KiB pages.
 Check 'blit-map-cache' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_blit_map_cache.ps1" -Root $Workspace -Out "$Out\blit-map-cache" }
 Check 'blit-map-cache-per-present-control' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_blit_map_cache.ps1" -Root $Workspace -Out "$Out\blit-map-cache-per-present-control" -Mutation per-present }
 Check 'dpaudio' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_dpaudio.ps1" -Root $Workspace -Out "$Out\dpaudio" -Kits "$Kits" }
 Check 'device-profile' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_device_profile.ps1" -Root $Workspace -Out "$Out\device-profile" -Kits "$Kits" }
 Check 'ps5-bridge' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_ps5_bridge.ps1" -Root $Workspace -Out "$Out\ps5-bridge" -Kits "$Kits" }
 Check 'ps5-platform' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_ps5_platform.ps1" -Root $Workspace -Out "$Out\ps5-platform" -Kits "$Kits" }
 Check 'modeset' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_modeset.ps1" -Root $Workspace -Out "$Out\modeset" -Kits "$Kits" }
 # BD-223: the scaler, MPC, surface and colour helpers, the DC types and the latch probe are gates of their own. Inside
 # modeset they made it run past its 180 s deadline.
 Check 'scaler-geometry' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_scaler_geometry.ps1" -Root $Workspace -Out "$Out\scaler-geometry" }
 Check 'overlay-group' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_dcn_overlay.ps1" -Root $Workspace -Out "$Out\overlay-group" }
 # Its deadline is 900 s in gate-inputs.json: 144 s in the tester.39 rc1 package, 80 per cent of the old 180 s, and
 # a stop at 180 s in the release flavour of the rc2 package, which ran beside the lab flavour (BD-382).
 Check 'overlay-group-controls' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_dcn_overlay.ps1" -Root $Workspace -Out "$Out\overlay-group-controls" -Mutation all }
 # It runs the overlay runner three times in one output directory, so a refusal of a directory that the runner
 # made itself cannot come back. 8.72 s for the three runs alone and 27.03 s in the full uncached suite of a
 # kmd-rel build (2026-11-26), which is 15 per cent of the 180 s of the manifest, so it needs no deadline of its
 # own in gate-inputs.json.
 Check 'overlay-group-rerun' { & pwsh -NoProfile -File "$repo\driver\kmd\test\test_run_dcn_overlay.ps1" -Root $Workspace -Out "$Out\overlay-group-rerun" }
 Check 'dc-types' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_dc_types.ps1" -Root $Workspace -Out "$Out\dc-types" }
 # Its deadline is 600 s in gate-inputs.json, not the 180 s of the manifest (BD-357). In the full uncached suite of
 # the tester.39 package run of 2026-11-24 09:15Z, beside other work on the development PC, it took 94.41 s, 52 per cent of 180 s.
 # 600 s is 6.4 times that run.
 Check 'latch-probe' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_latch_probe.ps1" -Root $Workspace -Out "$Out\latch-probe" -Mutations }
 Check 'atom-display' {
  $atomArgs=@('-Root',$Workspace,'-Out',"$Out\atom-display",'-Kits',$Kits)
  if($env:BC250_LINK_TEST_ROM){$atomArgs+=@('-PrivateRom',$env:BC250_LINK_TEST_ROM)}
  & pwsh -NoProfile -File "$repo\driver\kmd\test\run_atom.ps1" @atomArgs
 }
 Check 'link-command-import' { & python -B "$repo\tools\import\extract_link_commands.py" --check }
 Check 'link-register-import' { & python -B "$repo\tools\import\extract_link_regs.py" --check }
 Check 'blit-plan' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_blit_plan.ps1" -Root $Workspace -Out "$Out\blit-plan" -Kits "$Kits" }
 # The boot-screen mascot: the run-length decoder, the placement and the blend, against
 # an independent pixel oracle, plus the shipped asset's own self-check and its size budget.
 Check 'boot-logo' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_boot_logo.ps1" -Root $Workspace -Out "$Out\boot-logo" -Kits "$Kits" }
 Check 'gpu-clock' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_gpu_clock.ps1" -Root $Workspace -Out "$Out\gpu-clock" -Kits "$Kits" }
 Check 'history-buffer' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_history_buffer.ps1" -Root $Workspace -Out "$Out\history-buffer" -Kits "$Kits" }
 # BD-404: the performance data of QueryAdapterInfo (perf_data.h): the input words, the units, the main fan, the names.
 Check 'perf-data' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_perf_data.ps1" -Root $Workspace -Out "$Out\perf-data" -Kits "$Kits" }
 Check 'perf-data-controls' {
     foreach($rule in @('gpuversion-profile-ignored','hwinfo-chip-fallback')){
         & pwsh -NoProfile -File "$repo\driver\kmd\test\run_perf_data.ps1" -Root $Workspace -Out "$Out\perf-data-controls\$rule" -Kits "$Kits" -Mutation $rule
         if($LASTEXITCODE -ne 0){ exit 1 }
     }
 }
 # The installer owns version mapping; KMD must not rewrite OS device properties.
 Check 'driver-version' { & powershell -NoProfile -File "$repo\tools\release\test-version-identity.ps1" }
 Check 'umd-app-settings' { $env:BC250_ROOT=$Workspace; & pwsh -NoProfile -File "$repo\tools\build\test-umd-app-settings.ps1" -OutputDir "$Out\umd-app-settings" }
 # G1 (2026-11-25): host runners of tools\build that nothing ran. They need no DXVK source and take 5-22 s each.
 Check 'shared-resource-contract-x64' { $env:BC250_ROOT=$Workspace; & pwsh -NoProfile -File "$repo\tools\build\test-shared-resource-contract.ps1" -OutputDir "$Out\shared-resource-contract-x64" -Arch x64; if($LASTEXITCODE){throw "exit $LASTEXITCODE"} }
 Check 'shared-resource-contract-x86' { $env:BC250_ROOT=$Workspace; & pwsh -NoProfile -File "$repo\tools\build\test-shared-resource-contract.ps1" -OutputDir "$Out\shared-resource-contract-x86" -Arch x86; if($LASTEXITCODE){throw "exit $LASTEXITCODE"} }
 Check 'umd-domain' { $env:BC250_ROOT=$Workspace; & pwsh -NoProfile -File "$repo\tools\build\test-umd-domain.ps1" -OutputDir "$Out\umd-domain"; if($LASTEXITCODE){throw "exit $LASTEXITCODE"} }
 # BD-592: the 32-bit run of the same control. The MXCSR guard of RuntimeDomain::Scope protects the WoW64 shell,
 # where the float->unsigned sequence of a 32-bit build faults under a caller that unmasks the SSE exceptions.
 # The x87 half of the guard, and the checks of it, exist for x86 only, so only this row covers them.
 Check 'umd-domain-x86' { $env:BC250_ROOT=$Workspace; & pwsh -NoProfile -File "$repo\tools\build\test-umd-domain.ps1" -OutputDir "$Out\umd-domain-x86" -Arch x86; if($LASTEXITCODE){throw "exit $LASTEXITCODE"} }
 Check 'umd-runtime-bridge' { $env:BC250_ROOT=$Workspace; & pwsh -NoProfile -File "$repo\tools\build\test-umd-runtime-bridge.ps1" -OutputDir "$Out\umd-runtime-bridge"; if($LASTEXITCODE){throw "exit $LASTEXITCODE"} }
 # The encoder MFT's source-against-sweep checks: every deblocking schedule the source admits still has a case
 # in tests\sweep.ps1 that holds it to the inbox decoder. The sweep itself needs a GPU and is not in this list;
 # this gate needs nothing but the files, and it is what catches a shape that loses its case when the default moves.
 Check 'mft-h264-host' { & pwsh -NoProfile -File "$repo\driver\umd\mft-h264\tests\host-checks.ps1" }
 Check 'umd-caps' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_umd_caps.ps1" -Out "$Out\umd-caps" -Kits "$Kits" }
 # The only host coverage of the DXGKQAITYPE_UMDRIVERPRIVATE branch itself: the firmware section, the
 # adapter identity trailer and the M15.14 scan-out caps trailer, all extracted from wddm.c by text. It was
 # outside this list because it reads the AMD firmware blobs, which are not in the repository - and that is
 # how an edit to that branch could break the test while every gate here stayed green. It now runs wherever
 # the blobs are and says so when they are not.
 CheckIf 'firmware-metadata' "$Workspace\ref\linux-firmware__WARN-AMD-blobs-never-commit\amdgpu" `
   { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_firmware_metadata.ps1" -Root $Workspace -Out "$Out\firmware-metadata" -Kits "$Kits" }
 Check 'interop-policy' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_interop_policy.ps1" -Root $Workspace -Out "$Out\interop-policy" -Kits "$Kits" }
 Check 'interop-policy-controls' {
     foreach($rule in @('interop-skip-unsupported','interop-start-clears-sibling','interop-unmark-deletes-sibling','interop-unlisted-begin','interop-remove-orphans-marker','interop-marker-ignored','interop-mark-forgets','interop-unmark-forgets','interop-failed-close-forgets','interop-restart-forgets','interop-confirmation-ignored')){
         & pwsh -NoProfile -File "$repo\driver\kmd\test\run_interop_policy.ps1" -Root $Workspace -Out "$Out\interop-policy-controls\$rule" -Kits "$Kits" -Mutation $rule
         if($LASTEXITCODE -ne 0){ exit 1 }
     }
 }
Check 'amd-identity' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_amd_identity.ps1" -Root $Workspace -Out "$Out\amd-identity" -Kits "$Kits" }
 # The router and its M15.14 D3D11_1 front. This gate builds the router and its host-test binaries and runs the
 # suites that need nothing from the lab: the route policy, the two table fills with their completeness counts,
 # the DirectFlip rule with one refusal per clause, and the E26R and LB7A decoders. A null entry in the front's
 # published table is a call into address zero inside dwm.exe, so "every slot is filled" belongs in the gate
 # that runs on every change and not only in a gate somebody remembers to run.
 # Its deadline is 600 s in gate-inputs.json (BD-316): 71 s alone, 129 s beside a build, 160.5 s and 173.7 s under load,
 # and stops at the old 180 s (2026-11-05). A stop at the deadline is only a lower bound of the loaded time, so twice
 # 180 s is no margin; 600 s is 3.5x the longest completed run (173.7 s). Inputs: the host tree and clang-host (the WDK, SDK and MSVC trees
 # are in the toolchain key); the cache keeps the DLLs and test-router.exe that router-stack reads from this output.
 Check 'router-front' {
     $env:BC250_ROOT=$Workspace
     $build=Join-Path $Out 'router-front'
     & pwsh -NoProfile -File "$repo\tools\build\build-umd-router.ps1" -OutputDir $build
     if($LASTEXITCODE -ne 0){ exit 1 }
     foreach($suite in @('policy','compositor','front-tables','front-tables13','front-rule','front-record')){
         & "$build\test-router.exe" child $suite $build
         if($LASTEXITCODE -ne 0){ exit 1 }
     }
 }
 # The rest of the router's host gate drives the real hosted UMD, the real CPU UMD and a DXVK shell package,
 # which are not in the repository. Name them with these three variables and the whole gate runs here too;
 # without them the pure suites above are what runs, and this line says so instead of passing quietly.
 $routerHosted=if($env:BC250_ROUTER_HOSTED_UMD){$env:BC250_ROUTER_HOSTED_UMD}else{Join-Path $Out 'set-BC250_ROUTER_HOSTED_UMD-BC250_ROUTER_CPU_UMD-BC250_ROUTER_APP_PACKAGE'}
 CheckIf 'router-stack' $routerHosted {
     $env:BC250_ROOT=$Workspace
     & pwsh -NoProfile -File "$repo\tools\build\test-umd-router.ps1" -HostedUmd $routerHosted `
       -CpuUmd $env:BC250_ROUTER_CPU_UMD -AppPackage $env:BC250_ROUTER_APP_PACKAGE `
       -Build (Join-Path $Out 'router-front') -OutputDir (Join-Path $Out 'router-stack')
 }
 # The open ADL subset (docs/design/adl-subset.md) for both architectures: the export, dependency and calling-
 # convention gates, the unit test, and the real AGS 6.3 library over the shipped, the injected and the two
 # negative-control builds. AGS is not in the repository (THIRD-PARTY.md); the dx12 case needs a D3D12 adapter.
# Its deadline is 900 s in gate-inputs.json: two builds and their tests, 85 s to 178.2 s over the passing runs of
# 2026-10-28 (146 s alone in one lane), and five FAILs at the old 180 s in KMD package rows under load. 900 s is 5x
# the worst passing run.
 CheckIf 'umd-adl' "$Workspace\ref\AGS_SDK-v6.3.0\amd_ags.h" {
     $env:BC250_ROOT=$Workspace
     foreach($arch in @('x64','x86')){
         $build=Join-Path $Out "umd-adl-$arch"
         & pwsh -NoProfile -File "$repo\tools\build\build-umd-adl.ps1" -Arch $arch -OutputDir $build
         if($LASTEXITCODE -ne 0){ exit 1 }
         & pwsh -NoProfile -File "$repo\tools\build\test-umd-adl-ags.ps1" -Arch $arch -BuildDir $build
         if($LASTEXITCODE -ne 0){ exit 1 }
     }
 }
 Check 'escape-abi' { & python -m unittest discover -s "$repo\tools\win\bc250kmd_cli" }
 # These three compile a C fixture of driver\kmd\test with cl.exe and run it. The compiler is the input.
 CheckIf 'allocation-identity' $clExe { & python "$repo\tools\quality\allocation_identity.py" --out "$Out\allocation-identity" }
 CheckIf 'object-index' $clExe { & python "$repo\tools\quality\object_index.py" --out "$Out\object-index" }
 CheckIf 'hang-witness' $clExe { & python "$repo\tools\quality\hang_witness.py" --out "$Out\hang-witness" }
 CheckIf 'adl-page' $clExe { & python "$repo\tools\quality\adl_page.py" --out "$Out\adl-page" }
 Check 'ddi-error-policy' { & python "$repo\tools\quality\ddi_error_policy.py" --sources "$repo\driver\umd\dxvk" --reference "$Workspace\ref\ddi-display\d3d10umddi.md" }
 Check 'ddi-error-policy-mutants' { & python "$repo\tools\quality\ddi_error_policy_mutants.py" --sources "$repo\driver\umd\dxvk" --reference "$Workspace\ref\ddi-display\d3d10umddi.md" }
 Check 'ddi-table-versions' { & python "$repo\tools\quality\ddi_table_versions.py" --sources "$repo\driver\umd\dxvk" --kits "$Kits" }
 # The record pair registry (driver/contract/record-pairs.json): every RULE text of the record pair test is still in
 # its file, every function that writes a record magic is a listed producer site, every producer and consumer pair
 # has its rows, its test or its reason. The self-test plants each defect and must see it fail.
 Check 'record-pairs' { & python -B "$repo\tools\quality\record_pairs.py" --self-test; if($LASTEXITCODE){throw 'record_pairs self-test failed'}; & python -B "$repo\tools\quality\record_pairs.py" --root $repo }
 Check 'flip-rule-names' { & python "$repo\tools\quality\flip_rule_names.py" --router "$repo\driver\umd\router\front-direct-flip.h" --log "$repo\driver\contract\front-flip-log.h" --document "$repo\docs\design\direct-flip-handshake.md" }
 Check 'gfx-copy' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_gfx_copy.ps1" -Root $Workspace -Out "$Out\gfx-copy" -Kits "$Kits" }
 Check 'gfx-blt' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_gfx_blt.ps1" -Root $Workspace -Out "$Out\gfx-blt" -Kits "$Kits" }
 Check 'gpu-present' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_gpu_present.ps1" -Root $Workspace -Out "$Out\gpu-present" -Kits "$Kits" }
 # The blob reader has two halves. The contract half needs nothing outside the repository. The producer half
 # extracts the ICD's own field writes from the ICD source tree, whose input went with the ICD trees on
 # 2026-10-10 (scratch\m12\REMOVED-2026-10-10.txt) and took the whole gate down with it, the same way
 # radv-contract above went down. So they are separate now: the contract half always runs, and the producer half
 # runs wherever BC250_RADV_SOURCE names the tree.
 Check 'blob-abi' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_umd_blob.ps1" -Out "$Out\blob-abi" -Kits "$Kits" }
 # BD-210 G1: the KMD half of CpuVisibleOnDemand (the rule itself is in blob-abi), with its negative controls.
 Check 'cpu-view-on-demand' { & python "$repo\driver\kmd\test\check_cpu_view_on_demand.py" --repo "$repo" --negative-control }
 # This gate also runs in the KMD package profile, so there an absent tree stands it down instead of stopping the
 # KMD build of a release row. In the release profile it refuses, as radv-contract does: the package round of a set
 # build sets BC250_RADV_SOURCE from -RadvSource, so the tree is there when a release reads it.
 CheckVar 'blob-abi-producer' (Get-QualityVariableGateStatus $Profile) ([ordered]@{ BC250_RADV_SOURCE = $icd }) @("$icd\src\amd\vulkan\winsys\wddm2\radv_wddm2_bc250.h") `
   { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_umd_blob.ps1" -Out "$Out\blob-abi-producer" -Kits "$Kits" -ProducerRoot $icd }
 CheckUmd 'surface-control' @("$umdSource\src\gallium\auxiliary\util\u_inlines.h") { & python "$PSScriptRoot\check_surface.py" --mesa "$umdSource" --out "$Out\surface-control" }
 # kmd-analysis reads the database the kmd-compile gate of this same run writes, so it has no missing-input case:
 # a gate that ran before it in this profile either wrote the file or failed itself. It runs MSVC /analyze on
 # umd_blob.c and wddm.c, with the WDK and SDK headers external (BD-555: before, a WDK finding stopped wddm.c, so the
 # gate read umd_blob.c only). It is a ratchet: msvc_kmd_baseline.txt holds the 69 findings of wddm.c of 2026-12-15
 # (docs/testing/kmd-static-checks.md). wddm.c took 9 s to 12 s alone (2026-12-15); the deadline of each unit is
 # 300 s and of the gate 360 s (gate-inputs.json), for a run beside a release set build (BD-532).
 # kmd-analysis-control adds one NULL dereference to a copy of wddm.c: the gate must refuse it with that one finding.
 Check 'kmd-analysis' { & python "$PSScriptRoot\msvc_analysis.py" --database "$Out\kmd\compile_commands.json" --match '/driver/kmd/(umd_blob|wddm)\.c$' --out "$Out\analysis-kmd" --msvc-baseline "$PSScriptRoot\msvc_kmd_baseline.txt" --timeout 300 }
 Check 'kmd-analysis-control' { & python "$PSScriptRoot\kmd_analysis_control.py" --database "$Out\kmd\compile_commands.json" --msvc-baseline "$PSScriptRoot\msvc_kmd_baseline.txt" --out "$Out\kmd-analysis-control" --timeout 300 }
 # kmd-tidy and kmd-ism read the same database (docs/testing/kmd-static-checks.md). kmd-tidy runs clang-tidy with the
 # checks of driver\kmd\.clang-tidy; kmd-ism lists implicit-state-machine candidates (flag clusters, dead and sticky
 # fields, integers that hold phases, switches without a case for each enum value) and holds its positive controls
 # (kmd_ism_controls.txt). Both are ratchets: a finding or candidate outside kmd_tidy_baseline.txt or
 # kmd_ism_baseline.txt fails the gate. 146 units at 2 jobs on 2026-11-04 with a release build on the machine:
 # kmd-tidy 97 s, kmd-ism 101 s to 115 s; the deadline of each is 600 s in gate-inputs.json.
 Check 'kmd-tidy' { & python "$PSScriptRoot\kmd_tidy.py" --database "$Out\kmd\compile_commands.json" --out "$Out\kmd-tidy" --llvm "$Workspace\toolchain\llvm-23.1.4-win64\bin" --jobs 4 }
 # Metric-aware complexity and function-size ratchet (driver\kmd\.clang-tidy-complexity, kmd_complexity_baseline.txt).
 # Simplifying a baselined function passes and prints a prune note; regressions fail the gate.
 Check 'kmd-complexity' { & python "$PSScriptRoot\kmd_complexity.py" --database "$Out\kmd\compile_commands.json" --out "$Out\kmd-complexity" --llvm "$Workspace\toolchain\llvm-23.1.4-win64\bin" --jobs 4 }
 Check 'kmd-ism' { & python "$PSScriptRoot\kmd_ism.py" --database "$Out\kmd\compile_commands.json" --out "$Out\kmd-ism" --llvm "$Workspace\toolchain\llvm-23.1.4-win64\bin" --jobs 4 }
 # wddm-contract reads wddm.c, the INF and build.ps1 as text and holds the start-up answers of the driver against the
 # rules of rules.json, at each WDDM level that a start can report. A rule that cannot be judged also fails. Under 2 s.
 Check 'wddm-contract' { & python -B -m unittest discover -s "$repo\tools\wddm_contract_check" -p 'test_check.py'; if($LASTEXITCODE -eq 0){ & python -B "$repo\tools\wddm_contract_check\check.py" --repo "$repo" } }
 # kmd-unreached builds the driver two times (release and lab, without inlining) and fails on a function that the linker
 # drops in both and that kmd_unreached_baseline.txt does not hold (docs/testing/kmd-static-checks.md). 36 s with a quiet
 # machine on 2026-12-26; the deadline is 600 s in gate-inputs.json. Its tests run first and need no
 # build. The gate runs in Full only (release_only), so a KMD package build does not wait for two more builds.
 Check 'kmd-unreached' { & python -B -m unittest discover -s "$repo\tools\quality" -p 'test_kmd_unreached.py'; if($LASTEXITCODE -eq 0){ & python -B "$repo\tools\quality\kmd_unreached.py" --repo $repo --kits "$Kits" --out "$Out\kmd-unreached" } }
 # d3d12-unreached does the same for the D3D12 shell, from OpenAdapter12 (d3d12_unreached_baseline.txt). It compiles the shell
 # and the engine front end two times, without optimization, with the headers of the pinned engine and Mesa commits. 43 s with
 # six compilers on 2026-12-26. Full only, as above.
 Check 'd3d12-unreached' { & python -B -m unittest discover -s "$repo\tools\quality" -p 'test_d3d12_unreached.py'; if($LASTEXITCODE -eq 0){ & python -B "$repo\tools\quality\d3d12_unreached.py" --repo $repo --root $Workspace --out "$Out\d3d12-unreached" --jobs 4 } }
 # d3d12-device plays the D3D12 runtime and the shell against the released engine DLL on a GPU of this PC: the caps test and
 # the harness, without and with replay workers. Host tests with a fake engine cannot show that the real one accepts the
 # calls. BC250_D3D12_ADAPTER, a part of the name of a GPU, selects another GPU than the first one. Full only.
 Check 'd3d12-device' { & pwsh -NoProfile -File "$repo\tools\build\build-engine-ddi.ps1" -Device -OutputDir "$Out\d3d12-device" -Adapter "$env:BC250_D3D12_ADAPTER" }
 # The WDK headers reach the user-mode driver's own build through INCLUDE, not through a -I of its compile command
 # (tools\build\build-mesa.ps1 puts them there). A gate that replays one of those commands needs them there too,
 # or it dies on a missing d3d10umddi.h and says nothing about the code it was to judge, which is what it did in
 # train b34 rc1 to rc4. The kit of this workspace is the one the build used.
 CheckUmd 'umd-analysis' @("$umdBuild\compile_commands.json", "$umdSource\src\gallium\frontends\d3d10umd\Device.cpp") `
   { $wdk=Join-Path $Kits 'microsoft.windows.wdk.x64\c\Include\10.0.26100.0'
     $env:INCLUDE=((@((Join-Path $wdk 'um'), (Join-Path $wdk 'shared')) + @($env:INCLUDE)) -join ';')
     & python "$PSScriptRoot\msvc_analysis.py" --database "$umdBuild\compile_commands.json" --match '/Device.cpp$' --out "$Out\analysis-umd" --clang-baseline "$PSScriptRoot\clang-umd-baseline.json" }
 # Host suites (DEFECTS BD-053): the rest of driver\*\test, each building its fixture from this tree into its own
 # -Out. They do not share outputs, so they run side by side. A suite marked Fails is the runner's own negative
 # control: it must fail by a check, not by a build error, or the control proves nothing. The runner marks its test
 # with test-start and test-end lines (driver\kmd\test\host_native.ps1), and gate_cache.py accepts a control only when
 # the last test step ends with exit 1, has a FAIL line, and is the native test program or the Step that the entry
 # names. A source check that fails first, or a crash after a FAIL line, is a FAIL of the gate (BD-237).
 $firmware="$Workspace\ref\linux-firmware__WARN-AMD-blobs-never-commit\amdgpu"
 if($env:BC250_LINK_TEST_ROM) {
  Check 'link-active-off' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_link_active_off.ps1" -Root $Workspace -Out "$Out\link-active-off" -Kits $Kits -Rom $env:BC250_LINK_TEST_ROM }
  Check 'link-old-clock-policy' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_link_active_off.ps1" -Root $Workspace -Out "$Out\link-old-clock-policy" -Kits $Kits -Rom $env:BC250_LINK_TEST_ROM -OldClockPolicy -ExpectFailure }
  Check 'link-strict-clock-values' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_link_active_off.ps1" -Root $Workspace -Out "$Out\link-strict-clock-values" -Kits $Kits -Rom $env:BC250_LINK_TEST_ROM -StrictValues -ExpectFailure }
  Check 'link-clock-reinit' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_link_atom.ps1" -Root $Workspace -Out "$Out\link-clock-reinit" -Kits $Kits -Rom $env:BC250_LINK_TEST_ROM }
  Check 'link-clock-old-scope' { & pwsh -NoProfile -File "$repo\driver\kmd\test\run_link_atom.ps1" -Root $Workspace -Out "$Out\link-clock-old-scope" -Kits $Kits -Rom $env:BC250_LINK_TEST_ROM -OldScope -ExpectFailure }
 } else {
  $results+=@{name='link-active-off';status='SKIP';reason='Requires an external target ATOM ROM supplied through BC250_LINK_TEST_ROM'}
  Write-Host 'link-active-off SKIP (BC250_LINK_TEST_ROM not supplied)'
  foreach($name in @('link-clock-reinit','link-clock-old-scope')) {
   $results+=@{name=$name;status='SKIP';reason='Requires an external target ATOM ROM supplied through BC250_LINK_TEST_ROM'}
   Write-Host "$name SKIP (BC250_LINK_TEST_ROM not supplied)"
  }
 }
 $suites=@(
  @{n='link-atom';s='driver\kmd\test\run_link_atom.ps1';a=@('-Root',$Workspace,'-Kits',$Kits)}
  @{n='connector-buffer';s='driver\kmd\test\run_connector_buffer.ps1';a=@('-Root',$Workspace,'-Kits',$Kits)}
  @{n='connector-replug';s='driver\kmd\test\run_connector_replug.ps1';a=@('-Kits',$Kits)}
  # The HPD worker before the ISM fix: only a BUSY disable re-armed it, every other failure stopped it for good.
  @{n='connector-replug-busy-only';s='driver\kmd\test\run_connector_replug.ps1';a=@('-Kits',$Kits,'-BusyOnly');Fails=$true}
  @{n='lab-gate';s='driver\kmd\test\run_lab_gate.ps1';a=@('-Kits',$Kits)}
  @{n='connector-modes';s='driver\kmd\test\run_connector_modes.ps1';a=@('-Root',$Workspace)}
  @{n='connector-commit';s='driver\kmd\test\run_connector_commit.ps1';a=@('-Root',$Workspace)}
  @{n='connector-link';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits)}
  @{n='connector-link-stale-generation';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-OmitGeneration','-ExpectFailure')}
  @{n='connector-link-open-cleanup';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-OmitOpenCleanup','-ExpectFailure')}
  @{n='connector-link-cold-recovery';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-OmitColdRecovery','-ExpectFailure')}
  @{n='connector-link-prepare-cleanup';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-OmitPrepareCleanup','-ExpectFailure')}
  @{n='connector-link-adopted-vrr';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-AdoptWithoutVrr','-ExpectFailure')}
  @{n='connector-link-adopted-sound';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-AdoptWithoutSound','-ExpectFailure')}
  @{n='connector-link-offer-fallback';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-OfferWithoutFallback','-ExpectFailure')}
  @{n='connector-link-offer-end';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-OfferWithoutEnd','-ExpectFailure')}
  @{n='connector-link-aux-open-leave';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-AuxOpenLeave','-ExpectFailure')}
  @{n='connector-link-offer-retains-failure';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-OfferRetainsFailure','-ExpectFailure')}
  @{n='connector-link-first-failure';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-OmitFirstFailure','-ExpectFailure')}
  @{n='connector-link-nested-hdmi';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-NestedHdmiStop','-ExpectFailure')}
  @{n='connector-link-diagnostic-replay';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-OmitDiagnosticReplay','-ExpectFailure')}
  @{n='connector-link-write-requested';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-WriteRequestedValue','-ExpectFailure')}
  @{n='connector-link-recovery-target';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-WrongRecoveryTarget','-ExpectFailure')}
  @{n='connector-link-surface-adopt';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-OmitSurfaceAdopt','-ExpectFailure')}
  @{n='connector-link-resume-suspended';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-KeepResumeSuspended','-ExpectFailure')}
  @{n='connector-link-detached-mode';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-OmitDetachedMode','-ExpectFailure')}
  @{n='connector-link-optc-term';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-DropOptcTerm','-ExpectFailure')}
  @{n='connector-link-rate-limit';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-OmitRateLimit','-ExpectFailure')}
  @{n='connector-link-dto-check';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-OmitDtoCheck','-ExpectFailure')}
  @{n='connector-link-inherited-target';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-OmitInheritedTarget','-ExpectFailure')}
  @{n='connector-link-disable-generation';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-KeepDisableGeneration','-ExpectFailure')}
  @{n='connector-link-class-start';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-PlanClassMutation','IgnoresStart','-ExpectFailure')}
  @{n='connector-link-class-index';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-PlanClassMutation','IndexUncompacted','-ExpectFailure')}
  @{n='connector-link-class-pitch';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-PlanClassMutation','PitchScaled','-ExpectFailure')}
  @{n='connector-link-class-inherited';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-PlanClassMutation','InheritedInCurrent','-ExpectFailure')}
  @{n='connector-link-dp-stream-blank';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-GateDpStreamBlank','-ExpectFailure')}
  @{n='connector-link-tx-disable';s='driver\kmd\test\run_connector_link.ps1';a=@('-Kits',$Kits,'-GateTxDisable','-ExpectFailure')}
  @{n='dml201';s='driver\shim\test\run_dml201.ps1';a=@('-Kits',$Kits)}
  @{n='dcn201-pipe';s='driver\shim\test\run_dcn201_pipe.ps1';a=@('-Kits',$Kits)}
  @{n='dpaudio-start-debt';s='driver\kmd\test\run_dpaudio_debt.ps1';a=@('-Root',$Workspace,'-Kits',$Kits)}
  @{n='wave-recovery-pending-control';s='driver\kmd\test\run_wave_recovery.ps1';a=@('-Kits',$Kits,'-NoPendingMarker');Fails=$true}
  @{n='wave-recovery-order-control';s='driver\kmd\test\run_wave_recovery.ps1';a=@('-Kits',$Kits,'-ClearBeforeData');Fails=$true}
  @{n='wave-recovery-delete-control';s='driver\kmd\test\run_wave_recovery.ps1';a=@('-Kits',$Kits,'-AdminReadOnly');Fails=$true}
  @{n='display-visibility';s='driver\kmd\test\run_display_visibility.ps1';a=@('-Root',$Workspace)}
  @{n='post-display-stop';s='driver\kmd\test\run_post_display_stop.ps1';a=@('-Root',$Workspace)}
  @{n='post-display-stop-no-handoff';s='driver\kmd\test\run_post_display_stop.ps1';a=@('-Root',$Workspace,'-SkipHandoff');Fails=$true}
  @{n='post-display-stop-no-render-only-skip';s='driver\kmd\test\run_post_display_stop.ps1';a=@('-Root',$Workspace,'-NoRenderOnlyStopSkip');Fails=$true}
  @{n='scanout-geometry';s='driver\kmd\test\run_scanout_geometry.ps1';a=@('-Root',$Workspace)}
  @{n='post-display';s='driver\kmd\test\run_post_display.ps1';a=@('-Root',$Workspace)}
  @{n='post-display-old-runtime-order';s='driver\kmd\test\run_post_display.ps1';a=@('-Root',$Workspace,'-OldRuntimeOrder');Fails=$true}
  @{n='post-display-wrong-saved-surface';s='driver\kmd\test\run_post_display.ps1';a=@('-Root',$Workspace,'-WrongSavedSurface');Fails=$true}
  @{n='post-display-resume-refusal';s='driver\kmd\test\run_post_display.ps1';a=@('-Root',$Workspace,'-ResumeRefusalIgnored');Fails=$true}
  @{n='post-display-application-surface';s='driver\kmd\test\run_post_display.ps1';a=@('-Root',$Workspace,'-SavedApplicationSurface');Fails=$true}
  # BD-090 (31 line): the firmware's HUBP_TTU_DISABLE is not a blank of this driver's own, and no DCN write names a
  # register that MmioDcnWriteEx refuses (the write-site check runs its own positive and negative controls first).
  @{n='post-display-ttu-means-blank';s='driver\kmd\test\run_post_display.ps1';a=@('-Root',$Workspace,'-TtuMeansBlank');Fails=$true}
  # A failed native-shape restore (ModesetStop) fails the display handoff; the pre-fix DcnStop dropped its status.
  @{n='post-display-shape-status-dropped';s='driver\kmd\test\run_post_display.ps1';a=@('-Root',$Workspace,'-ShapeStatusDropped');Fails=$true}
  @{n='dcn-write-sites';s='driver\kmd\test\run_dcn_write_sites.ps1';a=@('-Root',$Workspace)}
  @{n='dcn-flip';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace)}
  @{n='dcn-flip-pending-only';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','PendingOnly');Fails=$true}
  @{n='dcn-flip-address-only';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','AddressOnly');Fails=$true}
  @{n='dcn-flip-bound-at-start';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','BoundAtStart');Fails=$true}
  @{n='dcn-flip-overrun-uncounted';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','OverrunUncounted');Fails=$true}
  @{n='dcn-flip-poll-after-stall';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','PollAfterStall');Fails=$true}
  @{n='dcn-flip-pending-arm';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','PendingArmIgnored');Fails=$true}
  @{n='dcn-flip-logger-under-lock';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','SourceAddressLogs');Fails=$true}
  @{n='dcn-flip-bridge-proof';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','BridgeProofIgnored');Fails=$true}
  @{n='dcn-flip-bridge-extent';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','BridgeExtentIgnored');Fails=$true}
  @{n='dcn-flip-bridge-current';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','BridgeCurrentUnsafe');Fails=$true}
  @{n='dcn-flip-retire-stall';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','BridgeRetirePostStall');Fails=$true}
  @{n='dcn-flip-retire-deadline';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','BridgeRetirePostDeadline');Fails=$true}
  @{n='dcn-flip-retire-irql';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','BridgeRetireAtDirql');Fails=$true}
  @{n='dcn-flip-retire-frame';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','BridgeRetireOneFrame');Fails=$true}
  @{n='dcn-flip-bridge-adopt';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','BridgeAdoptIgnored');Fails=$true}
  @{n='dcn-flip-cursor-plane';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','CursorPlaneLost');Fails=$true}
  @{n='dcn-flip-ip-row';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','IpRowIgnored');Fails=$true}
  @{n='dcn-flip-retire-old-30ms';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','BridgeRetireOld30ms');Fails=$true}
  @{n='dcn-flip-immediate-guard';s='driver\kmd\test\run_dcn_flip.ps1';a=@('-Root',$Workspace,'-Mutation','ImmediateGuardDropped');Fails=$true}
@{n='dcn-plane-state';s='driver\kmd\test\run_dcn_plane_state.ps1';a=@('-Root',$Workspace)}
@{n='dcn-plane-state-save-every-flip';s='driver\kmd\test\run_dcn_plane_state.ps1';a=@('-Root',$Workspace,'-Mutation','SaveEveryFlip');Fails=$true}
@{n='dcn-plane-state-stamp';s='driver\kmd\test\run_dcn_plane_state.ps1';a=@('-Root',$Workspace,'-Mutation','StampIgnored');Fails=$true}
@{n='dcn-plane-state-sync-saved';s='driver\kmd\test\run_dcn_plane_state.ps1';a=@('-Root',$Workspace,'-Mutation','SyncNotSaved');Fails=$true}
@{n='dcn-plane-state-pitch';s='driver\kmd\test\run_dcn_plane_state.ps1';a=@('-Root',$Workspace,'-Mutation','OnPipeIgnoresPitch');Fails=$true}
@{n='dcn-plane-state-staged';s='driver\kmd\test\run_dcn_plane_state.ps1';a=@('-Root',$Workspace,'-Mutation','StagedKept');Fails=$true}
@{n='dcn-plane-state-modeset';s='driver\kmd\test\run_dcn_plane_state.ps1';a=@('-Root',$Workspace,'-Mutation','ModesetNoRestore');Fails=$true}
  # ISM 26: ModesetStop before the fix cleared PipeChanged and dropped the native-shape restore's status.
  @{n='modeset-stop-status-dropped';s='driver\kmd\test\run_modeset.ps1';a=@('-Root',$Workspace,'-Kits',$Kits,'-StopStatusDropped');Fails=$true}
  @{n='edid-random';s='driver\kmd\test\run_edid_random.ps1';a=@('-Root',$Workspace)}
  @{n='edid-random-block-bound';s='driver\kmd\test\run_edid_random.ps1';a=@('-Root',$Workspace,'-Mutation','block-bound');Fails=$true}
  @{n='edid-random-vic-bound';s='driver\kmd\test\run_edid_random.ps1';a=@('-Root',$Workspace,'-Mutation','vic-bound');Fails=$true}
  @{n='edid-random-old-answer';s='driver\kmd\test\run_edid_random.ps1';a=@('-Root',$Workspace,'-Mutation','old-answer');Fails=$true}
  @{n='edid-random-no-freesync';s='driver\kmd\test\run_edid_random.ps1';a=@('-Root',$Workspace,'-Mutation','no-freesync');Fails=$true}
  @{n='private-data-random';s='driver\kmd\test\run_private_data_random.ps1';a=@('-Root',$Workspace)}
  @{n='private-data-random-submit-length';s='driver\kmd\test\run_private_data_random.ps1';a=@('-Root',$Workspace,'-Mutation','submit-length');Fails=$true}
  @{n='private-data-random-scanout-rows';s='driver\kmd\test\run_private_data_random.ps1';a=@('-Root',$Workspace,'-Mutation','scanout-rows');Fails=$true}
  @{n='private-data-random-old-answer';s='driver\kmd\test\run_private_data_random.ps1';a=@('-Root',$Workspace,'-Mutation','old-answer');Fails=$true}
  @{n='private-data-random-cross-shared';s='driver\kmd\test\run_private_data_random.ps1';a=@('-Root',$Workspace,'-Mutation','cross-shared');Fails=$true}
  @{n='private-data-random-surface-size';s='driver\kmd\test\run_private_data_random.ps1';a=@('-Root',$Workspace,'-Mutation','surface-size');Fails=$true}
  @{n='private-data-random-type-8';s='driver\kmd\test\run_private_data_random.ps1';a=@('-Root',$Workspace,'-Mutation','type-8');Fails=$true}
  @{n='private-data-random-nv12-odd';s='driver\kmd\test\run_private_data_random.ps1';a=@('-Root',$Workspace,'-Mutation','nv12-odd');Fails=$true}
  @{n='private-data-random-pixel-bytes';s='driver\kmd\test\run_private_data_random.ps1';a=@('-Root',$Workspace,'-Mutation','pixel-bytes');Fails=$true}
  @{n='private-data-random-wrong-reason';s='driver\kmd\test\run_private_data_random.ps1';a=@('-Root',$Workspace,'-Mutation','wrong-reason');Fails=$true}
  @{n='private-data-random-on-demand';s='driver\kmd\test\run_private_data_random.ps1';a=@('-Root',$Workspace,'-Mutation','on-demand');Fails=$true}
  @{n='flip-state';s='driver\kmd\test\run_flip_state.ps1';a=@('-Root',$Workspace,'-Kits',$Kits)}
  # Its deadline is 600 s in gate-inputs.json: 22 s to 92.3 s on 2026-10-28, half of the old 180 s under load.
  @{n='flip-state-controls';s='driver\kmd\test\run_flip_state.ps1';a=@('-Root',$Workspace,'-Kits',$Kits,'-Mutation','all')}
  # The same machine as a command-sequence property (RapidCheck): a model of the facts a caller can observe and
  # the real decision functions, driven by one sequence of generated events, with the invariants checked after
  # every command. run_flip_state.ps1 above covers each edge once; this covers the orders between them.
  @{n='flip-state-properties';s='driver\kmd\test\run_flip_state_property.ps1';a=@('-Root',$Workspace)}
  @{n='flip-state-properties-controls';s='driver\kmd\test\run_flip_state_property.ps1';a=@('-Root',$Workspace,'-Mutation','all')}
  # BD-307: the PresentId of plane 0 for the MPO3 flip DDI and the plane rule of its Check, with 13 controls.
  @{n='mpo3-track';s='driver\kmd\test\run_mpo3_track.ps1';a=@('-Root',$Workspace,'-Kits',$Kits)}
  @{n='mpo3-track-controls';s='driver\kmd\test\run_mpo3_track.ps1';a=@('-Root',$Workspace,'-Kits',$Kits,'-Mutation','all')}
  @{n='display-rotation';s='driver\kmd\test\run_display_rotation.ps1';a=@('-Root',$Workspace,'-Kits',$Kits)}
  @{n='display-rotation-controls';s='driver\kmd\test\run_display_rotation.ps1';a=@('-Root',$Workspace,'-Kits',$Kits,'-Mutation','all')}
  @{n='dcn-cursor';s='driver\kmd\test\run_dcn_cursor.ps1';a=@('-Root',$Workspace,'-Kits',$Kits)}
  @{n='dcn-cursor-controls';s='driver\kmd\test\run_dcn_cursor.ps1';a=@('-Root',$Workspace,'-Kits',$Kits,'-Mutation','all')}
  @{n='dcn-cursor-life';s='driver\kmd\test\run_dcn_cursor_life.ps1';a=@('-Root',$Workspace,'-Kits',$Kits)}
  @{n='dcn-cursor-life-controls';s='driver\kmd\test\run_dcn_cursor_life.ps1';a=@('-Root',$Workspace,'-Kits',$Kits,'-Mutation','all')}
  @{n='dcn-observation';s='driver\kmd\test\run_dcn_observation.ps1';a=@('-Root',$Workspace)}
  @{n='dcn-observe';s='driver\kmd\test\run_dcn_observe.ps1';a=@('-Root',$Workspace)}
  @{n='display-timing';s='driver\kmd\test\run_display_timing.ps1';a=@('-Root',$Workspace)}
  # The HDR10 state of the display IP row is a witness state, which the release flavour does not admit. The 10 bpc
  # wire decode and the commit that carries it have an admitted path in the lab flavour alone, so it has a pass.
  @{n='display-timing-lab';s='driver\kmd\test\run_display_timing.ps1';a=@('-Root',$Workspace,'-Lab')}
  @{n='display-timing-old-describe';s='driver\kmd\test\run_display_timing.ps1';a=@('-Root',$Workspace,'-OldDescribe60');Fails=$true}
  @{n='display-timing-old-describe-rotation';s='driver\kmd\test\run_display_timing.ps1';a=@('-Root',$Workspace,'-OldDescribeIdentity');Fails=$true}
  @{n='display-timing-old-describe-surface-only';s='driver\kmd\test\run_display_timing.ps1';a=@('-Root',$Workspace,'-OldDescribeSurfaceOnly');Fails=$true}
  @{n='display-timing-phase-hz';s='driver\kmd\test\run_display_timing.ps1';a=@('-Root',$Workspace,'-AssumePhaseHz');Fails=$true}
  @{n='display-timing-old-power-return';s='driver\kmd\test\run_display_timing.ps1';a=@('-Root',$Workspace,'-OldPowerReturn');Fails=$true}
  @{n='display-timing-old-pixel-rate';s='driver\kmd\test\run_display_timing.ps1';a=@('-Root',$Workspace,'-OldPixelRateFixed');Fails=$true}
  @{n='display-timing-commit-health-power-off';s='driver\kmd\test\run_display_timing.ps1';a=@('-Root',$Workspace,'-CommitMutation','HealthIgnoresPowerOff');Fails=$true}
  @{n='display-timing-commit-health-connector';s='driver\kmd\test\run_display_timing.ps1';a=@('-Root',$Workspace,'-CommitMutation','HealthIgnoresConnector');Fails=$true}
  @{n='display-timing-commit-audio-failure';s='driver\kmd\test\run_display_timing.ps1';a=@('-Root',$Workspace,'-CommitMutation','AudioOnFailure');Fails=$true}
  @{n='display-timing-path-any-target';s='driver\kmd\test\run_display_timing.ps1';a=@('-Root',$Workspace,'-CommitMutation','PathAdmitsAnyTarget');Fails=$true}
  @{n='display-timing-path-owner-static';s='driver\kmd\test\run_display_timing.ps1';a=@('-Root',$Workspace,'-CommitMutation','OwnerAlwaysStatic');Fails=$true}
  # The controls of the board memory rules (the rows board-memory-* and uma-* above). Each runner plants one error in a
  # copy of the code and passes only when its test finds it.
  @{n='board-identity-foreign';s='driver\kmd\test\run_board_identity.ps1';a=@('-Root',$Workspace,'-Mutation','foreign')}
  @{n='board-identity-firmware';s='driver\kmd\test\run_board_identity.ps1';a=@('-Root',$Workspace,'-Mutation','firmware')}
  @{n='board-identity-probe';s='driver\kmd\test\run_board_identity.ps1';a=@('-Root',$Workspace,'-Mutation','probe')}
  @{n='board-memory-detect-legacy';s='driver\kmd\test\run_board_memory_detect.ps1';a=@('-Root',$Workspace,'-Mutation','legacy')}
  @{n='board-memory-detect-rtc';s='driver\kmd\test\run_board_memory_detect.ps1';a=@('-Root',$Workspace,'-Mutation','rtc')}
  @{n='board-memory-detect-checksum';s='driver\kmd\test\run_board_memory_detect.ps1';a=@('-Root',$Workspace,'-Mutation','checksum')}
  @{n='board-memory-service-pending';s='driver\kmd\test\run_board_memory_service.ps1';a=@('-Root',$Workspace,'-Mutation','pending')}
  @{n='board-memory-service-backup';s='driver\kmd\test\run_board_memory_service.ps1';a=@('-Root',$Workspace,'-Mutation','backup')}
  @{n='board-memory-transport-write-range';s='driver\kmd\test\run_uma_transport.ps1';a=@('-Root',$Workspace,'-Mutation','write-range')}
  @{n='board-memory-transport-mapping';s='driver\kmd\test\run_uma_transport.ps1';a=@('-Root',$Workspace,'-Mutation','mapping')}
  @{n='uma-policy-checksum';s='driver\kmd\test\run_uma.ps1';a=@('-Root',$Workspace,'-Mutation','checksum')}
  @{n='uma-policy-stale';s='driver\kmd\test\run_uma.ps1';a=@('-Root',$Workspace,'-Mutation','stale')}
  @{n='uma-policy-noop';s='driver\kmd\test\run_uma.ps1';a=@('-Root',$Workspace,'-Mutation','noop')}
  @{n='uma-policy-unchanged';s='driver\kmd\test\run_uma.ps1';a=@('-Root',$Workspace,'-Mutation','unchanged')}
  @{n='uma-policy-marker';s='driver\kmd\test\run_uma.ps1';a=@('-Root',$Workspace,'-Mutation','marker')}
  @{n='uma-probe-admin';s='driver\kmd\test\run_uma_probe.ps1';a=@('-Root',$Workspace,'-Mutation','admin')}
  @{n='uma-probe-tail';s='driver\kmd\test\run_uma_probe.ps1';a=@('-Root',$Workspace,'-Mutation','tail')}
  @{n='uma-probe-rtc';s='driver\kmd\test\run_uma_probe.ps1';a=@('-Root',$Workspace,'-Mutation','rtc')}
  # The same for the adapter owner, the paging queue and the vertical sync vector.
  @{n='adapter-owner-validate-rollback-control';s='driver\kmd\test\run_adapter_owner.ps1';a=@('-Root',$Workspace,'-Mutation','validate-rollback')}
  @{n='paging-queue-late-slot-release';s='driver\kmd\test\run_paging_queue.ps1';a=@('-Root',$Workspace,'-Mutation','--late-slot-release','-ExpectFailure')}
  @{n='paging-queue-drop-requeue';s='driver\kmd\test\run_paging_queue.ps1';a=@('-Root',$Workspace,'-Mutation','--drop-requeue','-ExpectFailure')}
  @{n='vsync-vector-drop-dispatch';s='driver\kmd\test\run_vsync_vector.ps1';a=@('-Root',$Workspace,'-DropVectorDispatch','-ExpectFailure')}
  @{n='gart-retained';s='driver\kmd\test\run_gart_retained.ps1';a=@('-Root',$Workspace)}
  @{n='gfx-retained';s='driver\kmd\test\run_gfx_retained.ps1';a=@('-Root',$Workspace)}
  @{n='ih-retained';s='driver\kmd\test\run_ih_retained.ps1';a=@('-Root',$Workspace)}
  @{n='ih-retained-one-enable-write';s='driver\kmd\test\run_ih_retained.ps1';a=@('-Root',$Workspace,'-OneEnableWrite');Fails=$true}
  @{n='cp-startup';s='driver\kmd\test\run_cp_startup.ps1';a=@('-Root',$Workspace)}
  @{n='cp-startup-lab';s='driver\kmd\test\run_cp_startup.ps1';a=@('-Root',$Workspace,'-Flavour','lab')}
  @{n='cp-startup-failed-step-ignored';s='driver\kmd\test\run_cp_startup.ps1';a=@('-Root',$Workspace,'-FailedStepIgnored');Fails=$true}
  @{n='psp-retained';s='driver\kmd\test\run_psp_retained.ps1';a=@('-Root',$Workspace)}
  @{n='psp-retained-dropped';s='driver\kmd\test\run_psp_retained.ps1';a=@('-Root',$Workspace,'-DropRetain');Fails=$true}
  @{n='psp-retained-false-success';s='driver\kmd\test\run_psp_retained.ps1';a=@('-Root',$Workspace,'-PowerSuccessRefusal');Fails=$true}
  @{n='retained-gtt';s='driver\kmd\test\run_retained_gtt.ps1';a=@('-Root',$Workspace)}
  @{n='retained-power';s='driver\kmd\test\run_retained_power.ps1';a=@('-Root',$Workspace)}
  @{n='cold-scanout';s='driver\kmd\test\run_cold_scanout.ps1';a=@('-Root',$Workspace)}
  @{n='power-coordinator';s='driver\kmd\test\run_power_coordinator.ps1';a=@('-Root',$Workspace)}
  # BD-188: the pre-fix way down (a failed display step skips the save of the engines) and the pre-fix D0 (a refused
  # POST answer keeps the engines suspended on the connector path), one control each.
  @{n='power-coordinator-old-display-gate';s='driver\kmd\test\run_power_coordinator.ps1';a=@('-Root',$Workspace,'-OldDisplayGate');Fails=$true}
  @{n='power-coordinator-old-post-gate';s='driver\kmd\test\run_power_coordinator.ps1';a=@('-Root',$Workspace,'-OldPostGate');Fails=$true}
  # BD-188 D-2: a forced way down for D1 without a sleep action, a restore that
  # ignores the witness, a failed restore that ends ACTIVE, and the power-lost state taken before the witness proves it.
  @{n='power-coordinator-forced-d1';s='driver\kmd\test\run_power_coordinator.ps1';a=@('-Root',$Workspace,'-ForcedD1');Fails=$true}
  @{n='power-coordinator-witness-ignored';s='driver\kmd\test\run_power_coordinator.ps1';a=@('-Root',$Workspace,'-WitnessIgnored');Fails=$true}
  @{n='power-coordinator-failed-restore-active';s='driver\kmd\test\run_power_coordinator.ps1';a=@('-Root',$Workspace,'-FailedRestoreActive');Fails=$true}
  @{n='power-coordinator-lost-before-witness';s='driver\kmd\test\run_power_coordinator.ps1';a=@('-Root',$Workspace,'-LostBeforeWitness');Fails=$true}
  @{n='power-coordinator-no-firmware-hold';s='driver\kmd\test\run_power_coordinator.ps1';a=@('-Root',$Workspace,'-NoFirmwareHold');Fails=$true}
@{n='power-coordinator-no-resume-output';s='driver\kmd\test\run_power_coordinator.ps1';a=@('-Root',$Workspace,'-NoResumeOutput');Fails=$true}
  @{n='power-coordinator-no-profile-guard';s='driver\kmd\test\run_power_coordinator.ps1';a=@('-Root',$Workspace,'-NoProfileGuard');Fails=$true}
  @{n='power-coordinator-no-down-profile-guard';s='driver\kmd\test\run_power_coordinator.ps1';a=@('-Root',$Workspace,'-NoDownProfileGuard');Fails=$true}
  @{n='power-coordinator-no-down-display-guard';s='driver\kmd\test\run_power_coordinator.ps1';a=@('-Root',$Workspace,'-NoDownDisplayGuard');Fails=$true}
  @{n='power-coordinator-no-restore-display-guard';s='driver\kmd\test\run_power_coordinator.ps1';a=@('-Root',$Workspace,'-NoRestoreDisplayGuard');Fails=$true}
  @{n='power-coordinator-no-resume-notify-guard';s='driver\kmd\test\run_power_coordinator.ps1';a=@('-Root',$Workspace,'-NoResumeNotifyGuard');Fails=$true}
  @{n='power-coordinator-no-thermal-board-guard';s='driver\kmd\test\run_power_coordinator.ps1';a=@('-Root',$Workspace,'-NoThermalBoardGuard');Fails=$true}
  @{n='power-loss';s='driver\kmd\test\run_power_loss.ps1';a=@('-Root',$Workspace)}
  # ResetEngine without the power-lost refusal, a fence advance in the resume of the forced pause (condition c), an IH
  # called quiet with open interrupt admission, and the display repair after an unsaved way down.
  @{n='power-loss-no-rule';s='driver\kmd\test\run_power_loss.ps1';a=@('-Root',$Workspace,'-NoPowerLostRule');Fails=$true;Step='source checks'}
  @{n='power-loss-fence-at-resume';s='driver\kmd\test\run_power_loss.ps1';a=@('-Root',$Workspace,'-FenceAdvanceAtResume');Fails=$true;Step='source checks'}
  @{n='power-loss-ih-quiet-always';s='driver\kmd\test\run_power_loss.ps1';a=@('-Root',$Workspace,'-IhQuietAlways');Fails=$true;Step='source checks'}
  @{n='power-loss-repair-after-unsaved';s='driver\kmd\test\run_power_loss.ps1';a=@('-Root',$Workspace,'-RepairAfterUnsaved');Fails=$true;Step='source checks'}
  @{n='power-loss-no-profile-power-guard';s='driver\kmd\test\run_power_loss.ps1';a=@('-Root',$Workspace,'-NoProfilePowerGuard');Fails=$true;Step='source checks'}
  @{n='power-loss-no-display-backend-guard';s='driver\kmd\test\run_power_loss.ps1';a=@('-Root',$Workspace,'-NoDisplayBackendPowerGuard');Fails=$true;Step='source checks'}
  @{n='connector-resume';s='driver\kmd\test\run_connector_resume.ps1';a=@('-Root',$Workspace)}
  @{n='connector-resume-refusal-fails-d0';s='driver\kmd\test\run_connector_resume.ps1';a=@('-Root',$Workspace,'-RefusalFailsD0');Fails=$true}
  @{n='vram-geometry';s='driver\kmd\test\run_vram_geometry.ps1';a=@('-Root',$Workspace)}
  # BD-341: the top-of-VRAM check before the fix (FramebufferLength, 0 without a firmware display) must fail it.
  @{n='vram-geometry-framebuffer-length';s='driver\kmd\test\run_vram_geometry.ps1';a=@('-Root',$Workspace,'-RangeMutation','framebuffer-length');Fails=$true}
  # The 2 MiB layout of a small carve-out (LargePagesSmallCarveout): a segment base rounded to 64 KiB only, and a
  # translation context that keeps level 2 on that base, must each fail it.
  @{n='vram-geometry-huge-no-round';s='driver\kmd\test\run_vram_geometry.ps1';a=@('-Root',$Workspace,'-LayoutMutation','huge-no-round');Fails=$true}
  @{n='vram-geometry-huge-both-levels';s='driver\kmd\test\run_vram_geometry.ps1';a=@('-Root',$Workspace,'-LayoutMutation','huge-both-levels');Fails=$true}
  @{n='vram-geometry-gap-table-overlap';s='driver\kmd\test\run_vram_geometry.ps1';a=@('-Root',$Workspace,'-LayoutMutation','gap-table-overlap');Fails=$true}
  @{n='vram-geometry-caps-noop';s='driver\kmd\test\run_vram_geometry.ps1';a=@('-Root',$Workspace,'-CapsMutation','noop');Fails=$true}
  @{n='vram-geometry-caps-frozen';s='driver\kmd\test\run_vram_geometry.ps1';a=@('-Root',$Workspace,'-CapsMutation','frozen');Fails=$true}
  # 64 KiB page tables of vidmm.c: 32 entries of 16 slots. The control is the encoder with one slot for each entry.
  @{n='vidmm-64k';s='driver\kmd\test\run_vidmm_64k.ps1';a=@('-Root',$Workspace)}
  @{n='vidmm-64k-one-slot';s='driver\kmd\test\run_vidmm_64k.ps1';a=@('-Root',$Workspace,'-Mutation','one-slot');Fails=$true}
  # The bound of a native virtual fill is the size VidMm has. The control is the bound of the first 64 KiB build.
  @{n='native-bound';s='driver\kmd\test\run_native_bound.ps1';a=@('-Root',$Workspace)}
  @{n='native-bound-blob-size';s='driver\kmd\test\run_native_bound.ps1';a=@('-Root',$Workspace,'-Mutation','blob-size');Fails=$true}
  # Both on one start: the 2 MiB layout with 64 KiB host pages, and the three other arms. The control is the 64 KiB
  # sizes giving an allocation the 64 KiB alignment whatever it had, which takes a VRAM allocation off its 2 MiB offset.
  @{n='large-pages-combined';s='driver\kmd\test\run_large_pages_combined.ps1';a=@('-Root',$Workspace)}
  @{n='large-pages-combined-sizes-drop-2mib';s='driver\kmd\test\run_large_pages_combined.ps1';a=@('-Root',$Workspace,'-Mutation','sizes-drop-2mib');Fails=$true}
  @{n='log-keep';s='driver\kmd\test\run_log_keep.ps1';a=@('-Root',$Workspace)}
  @{n='log-keep-no-lock';s='driver\kmd\test\run_log_keep.ps1';a=@('-Root',$Workspace,'-NoLock');Fails=$true}
  @{n='log-summary';s='driver\kmd\test\run_log_summary.ps1';a=@('-Root',$Workspace)}
  @{n='log-summary-old-order';s='driver\kmd\test\run_log_summary.ps1';a=@('-Root',$Workspace,'-Mutation','old-order');Fails=$true}
  @{n='log-summary-zero-dropped';s='driver\kmd\test\run_log_summary.ps1';a=@('-Root',$Workspace,'-Mutation','zero-dropped');Fails=$true}
  @{n='log-summary-no-ex-tail';s='driver\kmd\test\run_log_summary.ps1';a=@('-Root',$Workspace,'-Mutation','no-ex-tail');Fails=$true}
  @{n='guard-start';s='driver\kmd\test\run_guard_start.ps1';a=@('-Root',$Workspace)}
  # BD-122: the start record, and the four pre-fix behaviours as its controls, one per requirement.
  @{n='start-record';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace)}
  @{n='stop-record';s='driver\kmd\test\run_stop_record.ps1';a=@('-Root',$Workspace)}
  @{n='start-record-keeplog-gate';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-GateOnKeepLog');Fails=$true}
  @{n='start-record-no-attempt';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-NoAttemptRecord');Fails=$true}
  @{n='start-record-before-cleanup';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-RecordBeforeCleanup');Fails=$true}
  @{n='start-record-any-irql';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-RecordAtAnyIrql');Fails=$true}
  @{n='start-record-log-after-cleanup';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-LogAfterCleanup');Fails=$true}
  @{n='start-visibility-no-initial-blank';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-NoInitialBlank');Fails=$true}
  @{n='start-visibility-no-final-blank';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-NoFinalBlank');Fails=$true}
  @{n='start-visibility-stop-keeps-hold';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-KeepStopVisibilityHold');Fails=$true}
  # BD-341: a cold scan-out reserve in the top of VRAM that passes silently, and a start that keeps the child ring of
  # the start before it.
  @{n='start-record-no-cold-reserve-check';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-NoColdReserveCheck');Fails=$true}
  @{n='start-record-no-identity-check';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-NoIdentityCheck');Fails=$true}
  @{n='start-record-no-resource-check';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-NoResourceCheck');Fails=$true}
  @{n='start-record-no-child-begin';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-NoChildBegin');Fails=$true}
  @{n='start-record-no-inventory-check';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-NoInventoryCheck');Fails=$true}
  @{n='start-record-no-start-output';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-NoStartOutput');Fails=$true}
  @{n='start-record-no-render-only-display-skip';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-NoRenderOnlyDisplaySkip');Fails=$true}
  # WDDM 2.6: the start record in memory and the AddDevice record, which DxgkDdiCollectDiagnosticInfo reads.
  @{n='start-record-no-memory-record';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-NoMemoryRecord');Fails=$true}
  @{n='start-record-add-identity-first';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-AddIdentityFirst');Fails=$true}
  @{n='start-record-keep-start-at-add';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-KeepStartAtAdd');Fails=$true}
  @{n='start-record-no-record-lock';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-NoRecordLock');Fails=$true}
  @{n='start-record-mirror-ignore-pdo';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-MirrorIgnorePdo');Fails=$true}
  @{n='start-record-no-early-quiet-init';s='driver\kmd\test\run_start_record.ps1';a=@('-Root',$Workspace,'-NoEarlyQuietInit');Fails=$true}
  @{n='guard-start-not-durable';s='driver\kmd\test\run_guard_start.ps1';a=@('-Root',$Workspace,'-IgnoreDurability');Fails=$true}
  @{n='guard-start-ignore-confirm-epoch';s='driver\kmd\test\run_guard_start.ps1';a=@('-Root',$Workspace,'-IgnoreConfirmEpoch');Fails=$true}
  @{n='guard-start-ignore-stage-lock';s='driver\kmd\test\run_guard_start.ps1';a=@('-Root',$Workspace,'-IgnoreStageLock');Fails=$true}
  @{n='guard-start-cut-history';s='driver\kmd\test\run_guard_start.ps1';a=@('-Root',$Workspace,'-CutHistory');Fails=$true}
  @{n='guard-start-ignore-waiting-starts';s='driver\kmd\test\run_guard_start.ps1';a=@('-Root',$Workspace,'-IgnoreWaitingStarts');Fails=$true}
  @{n='start-health';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace)}
  @{n='start-health-no-flush';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-IgnoreFlush');Fails=$true}
  # BD-120: the witness re-arms after a recovered engine reset, and after nothing else.
  @{n='start-health-no-witness-reopen';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-NoWitnessReopen');Fails=$true}
  @{n='start-health-reopen-any-close';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-ReopenAnyClose');Fails=$true}
  @{n='start-health-sticky-fault-keeps-mark';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-StickyFaultKeepsMark');Fails=$true}
  @{n='start-health-confirm-new-epoch';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-ConfirmCertifiesNewEpoch');Fails=$true}
  @{n='start-health-mark-over-failed-engines';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-MarkOverFailedEngines');Fails=$true}
  @{n='start-health-refusal-drops-other-node-mark';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-RefusalDropsOtherNodeMark');Fails=$true}
  @{n='start-health-rearm-skips-open-witness';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-RearmSkipsOpenWitness');Fails=$true}
  @{n='start-health-confirm-hung-request';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-ConfirmHungRequest');Fails=$true}
  # TDR recovery S1: the adapter reset adopts the close of a ResetEngine refusal before it, and no fault.
  @{n='start-health-adapter-reset-ignores-refusal';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-AdapterResetIgnoresRefusal');Fails=$true}
  @{n='start-health-fault-keeps-refusal';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-FaultKeepsRefusal');Fails=$true}
  @{n='start-health-begin-keeps-refusal';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-BeginKeepsRefusal');Fails=$true}
  @{n='start-health-resume-keeps-refusal';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-ResumeKeepsRefusal');Fails=$true}
  @{n='start-health-refusal-over-failed-engines';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-RefusalOverFailedEngines');Fails=$true}
  @{n='start-health-refusal-over-closed-witness';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-RefusalOverClosedWitness');Fails=$true}
  # QUIET (0.7.216.104): an idle GPU desktop confirms with nothing owed, and a flip still owed never confirms.
  @{n='start-health-quiet-ignores-owed-flip';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-QuietIgnoresOwedFlip');Fails=$true}
  @{n='start-health-no-quiet';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-NoQuiet');Fails=$true}
  @{n='start-health-no-output-ignores-origin';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-NoOutputIgnoresOrigin');Fails=$true}
  @{n='start-health-no-output-skips-minute';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-NoOutputSkipsMinute');Fails=$true}
  @{n='start-health-no-output-without-engines';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-NoOutputWithoutEngines');Fails=$true}
@{n='dpm-curve-mark';s='driver\kmd\test\run_dpm_curve_mark.ps1';a=@('-Root',$Workspace)}
@{n='dpm-curve-mark-clear-any-pending';s='driver\kmd\test\run_dpm_curve_mark.ps1';a=@('-Root',$Workspace,'-ClearAnyPending');Fails=$true}
@{n='dpm-curve-mark-sum-seal';s='driver\kmd\test\run_dpm_curve_mark.ps1';a=@('-Root',$Workspace,'-SumSeal');Fails=$true}
  # A fallback whose safe mode does not reach the disk keeps the mark, so the next start does not try the mode again.
  @{n='guard-fallback';s='driver\kmd\test\run_guard_fallback.ps1';a=@('-Root',$Workspace)}
  @{n='guard-fallback-mark-always-removed';s='driver\kmd\test\run_guard_fallback.ps1';a=@('-Root',$Workspace,'-Mutation','mark-always-removed');Fails=$true}
  @{n='guard-fallback-no-mark-first';s='driver\kmd\test\run_guard_fallback.ps1';a=@('-Root',$Workspace,'-Mutation','no-mark-first');Fails=$true}
  @{n='guard-fallback-marks-still-owned';s='driver\kmd\test\run_guard_fallback.ps1';a=@('-Root',$Workspace,'-Mutation','marks-still-owned');Fails=$true}
  # A store of the curve or of the CPU settings that stops in the middle never gives the next start a mix of two sets.
  @{n='dpm-curve-store';s='driver\kmd\test\run_dpm_curve_store.ps1';a=@('-Root',$Workspace)}
  @{n='dpm-curve-store-no-mark';s='driver\kmd\test\run_dpm_curve_store.ps1';a=@('-Root',$Workspace,'-Mutation','no-mark');Fails=$true}
  @{n='dpm-curve-store-errors-ignored';s='driver\kmd\test\run_dpm_curve_store.ps1';a=@('-Root',$Workspace,'-Mutation','errors-ignored');Fails=$true}
  @{n='dpm-curve-store-mark-blessed';s='driver\kmd\test\run_dpm_curve_store.ps1';a=@('-Root',$Workspace,'-Mutation','mark-blessed');Fails=$true}
  @{n='dpm-curve-store-keep-first';s='driver\kmd\test\run_dpm_curve_store.ps1';a=@('-Root',$Workspace,'-Mutation','keep-first');Fails=$true}
  @{n='dpm-curve-store-drop-not-said';s='driver\kmd\test\run_dpm_curve_store.ps1';a=@('-Root',$Workspace,'-Mutation','drop-not-said');Fails=$true}
  @{n='dpm-curve-store-old-not-said';s='driver\kmd\test\run_dpm_curve_store.ps1';a=@('-Root',$Workspace,'-Mutation','old-not-said');Fails=$true}
  @{n='dpm-curve-store-new-not-said';s='driver\kmd\test\run_dpm_curve_store.ps1';a=@('-Root',$Workspace,'-Mutation','new-not-said');Fails=$true}
  @{n='dpm-curve-store-pause-ignored';s='driver\kmd\test\run_dpm_curve_store.ps1';a=@('-Root',$Workspace,'-Mutation','pause-ignored');Fails=$true}
  @{n='dpm-curve-store-any-adapter';s='driver\kmd\test\run_dpm_curve_store.ps1';a=@('-Root',$Workspace,'-Mutation','any-adapter');Fails=$true}
  @{n='dpm-curve-store-keep-any-trial';s='driver\kmd\test\run_dpm_curve_store.ps1';a=@('-Root',$Workspace,'-Mutation','keep-any-trial');Fails=$true}
  @{n='dpm-curve-store-keep-own-trial';s='driver\kmd\test\run_dpm_curve_store.ps1';a=@('-Root',$Workspace,'-Mutation','keep-own-trial');Fails=$true}
  @{n='dpm-curve-store-keep-serial-0';s='driver\kmd\test\run_dpm_curve_store.ps1';a=@('-Root',$Workspace,'-Mutation','keep-serial-0');Fails=$true}
  @{n='dpm-curve-store-asked-generation';s='driver\kmd\test\run_dpm_curve_store.ps1';a=@('-Root',$Workspace,'-Mutation','asked-generation');Fails=$true}
  @{n='dpm-request';s='driver\kmd\test\run_dpm_request.ps1';a=@('-Root',$Workspace)}
  @{n='dpm-request-long-reply';s='driver\kmd\test\run_dpm_request.ps1';a=@('-Root',$Workspace,'-Mutation','long-reply');Fails=$true}
  @{n='dpm-request-long-read';s='driver\kmd\test\run_dpm_request.ps1';a=@('-Root',$Workspace,'-Mutation','long-read');Fails=$true}
  @{n='dpm-request-any-size';s='driver\kmd\test\run_dpm_request.ps1';a=@('-Root',$Workspace,'-Mutation','any-size');Fails=$true}
  @{n='dpm-request-any-flags';s='driver\kmd\test\run_dpm_request.ps1';a=@('-Root',$Workspace,'-Mutation','any-flags');Fails=$true}
  @{n='dpm-request-any-caller';s='driver\kmd\test\run_dpm_request.ps1';a=@('-Root',$Workspace,'-Mutation','any-caller');Fails=$true}
  @{n='dpm-request-zone-lost';s='driver\kmd\test\run_dpm_request.ps1';a=@('-Root',$Workspace,'-Mutation','zone-lost');Fails=$true}
  @{n='dpm-request-new-flags';s='driver\kmd\test\run_dpm_request.ps1';a=@('-Root',$Workspace,'-Mutation','new-flags');Fails=$true}
  @{n='dpm-request-stale-flags';s='driver\kmd\test\run_dpm_request.ps1';a=@('-Root',$Workspace,'-Mutation','stale-flags');Fails=$true}
  @{n='dpm-request-removed';s='driver\kmd\test\run_dpm_request.ps1';a=@('-Root',$Workspace,'-Mutation','removed');Fails=$true}
  @{n='dpm-request-asked-generation';s='driver\kmd\test\run_dpm_request.ps1';a=@('-Root',$Workspace,'-Mutation','asked-generation');Fails=$true}
  @{n='cpu-store-unmarked';s='driver\shim\test\run_cpu.ps1';a=@('-Kits',$Kits,'-Mutation','store-unmarked');Fails=$true}
  @{n='cpu-store-errors-ignored';s='driver\shim\test\run_cpu.ps1';a=@('-Kits',$Kits,'-Mutation','store-errors-ignored');Fails=$true}
  @{n='cpu-keep-errors-ignored';s='driver\shim\test\run_cpu.ps1';a=@('-Kits',$Kits,'-Mutation','keep-errors-ignored');Fails=$true}
  @{n='cpu-mask-errors-ignored';s='driver\shim\test\run_cpu.ps1';a=@('-Kits',$Kits,'-Mutation','mask-errors-ignored');Fails=$true}
  @{n='cpu-mark-blessed';s='driver\shim\test\run_cpu.ps1';a=@('-Kits',$Kits,'-Mutation','mark-blessed');Fails=$true}
  @{n='cpu-drop-not-said';s='driver\shim\test\run_cpu.ps1';a=@('-Kits',$Kits,'-Mutation','drop-not-said');Fails=$true}
  @{n='cpu-mask-end-not-said';s='driver\shim\test\run_cpu.ps1';a=@('-Kits',$Kits,'-Mutation','mask-end-not-said');Fails=$true}
  @{n='cpu-mask-drop-unmarked';s='driver\shim\test\run_cpu.ps1';a=@('-Kits',$Kits,'-Mutation','mask-drop-unmarked');Fails=$true}
  @{n='cpu-refused-mask-stays';s='driver\shim\test\run_cpu.ps1';a=@('-Kits',$Kits,'-Mutation','refused-mask-stays');Fails=$true}
  @{n='cpu-reply-outside-the-lock';s='driver\shim\test\run_cpu.ps1';a=@('-Kits',$Kits,'-Mutation','reply-outside-the-lock');Fails=$true}
  @{n='cpu-search-outlives-its-trial';s='driver\shim\test\run_cpu.ps1';a=@('-Kits',$Kits,'-Mutation','search-outlives-its-trial');Fails=$true}
  @{n='cpu-search-outside-the-lock';s='driver\shim\test\run_cpu.ps1';a=@('-Kits',$Kits,'-Mutation','search-outside-the-lock');Fails=$true}
  @{n='cpu-keep-any-trial';s='driver\shim\test\run_cpu.ps1';a=@('-Kits',$Kits,'-Mutation','keep-any-trial');Fails=$true}
  @{n='cpu-keep-own-trial';s='driver\shim\test\run_cpu.ps1';a=@('-Kits',$Kits,'-Mutation','keep-own-trial');Fails=$true}
  @{n='cpu-keep-step-unnamed';s='driver\shim\test\run_cpu.ps1';a=@('-Kits',$Kits,'-Mutation','keep-step-unnamed');Fails=$true}
  @{n='cpu-keep-step-outside-the-lock';s='driver\shim\test\run_cpu.ps1';a=@('-Kits',$Kits,'-Mutation','keep-step-outside-the-lock');Fails=$true}
  @{n='cpu-keep-serial-0';s='driver\shim\test\run_cpu.ps1';a=@('-Kits',$Kits,'-Mutation','keep-serial-0');Fails=$true}
  @{n='dpm-start-store';s='driver\kmd\test\run_dpm_start_store.ps1';a=@('-Root',$Workspace)}
  @{n='dpm-start-store-marker-ignored';s='driver\kmd\test\run_dpm_start_store.ps1';a=@('-Root',$Workspace,'-Mutation','marker-ignored');Fails=$true}
  @{n='dpm-start-store-raise-forgets';s='driver\kmd\test\run_dpm_start_store.ps1';a=@('-Root',$Workspace,'-Mutation','raise-forgets');Fails=$true}
  @{n='dpm-start-store-lower-forgets';s='driver\kmd\test\run_dpm_start_store.ps1';a=@('-Root',$Workspace,'-Mutation','lower-forgets');Fails=$true}
  @{n='dpm-start-store-confirmation-ignored';s='driver\kmd\test\run_dpm_start_store.ps1';a=@('-Root',$Workspace,'-Mutation','confirmation-ignored');Fails=$true}
  @{n='dpm-start-store-curve-ignored';s='driver\kmd\test\run_dpm_start_store.ps1';a=@('-Root',$Workspace,'-Mutation','curve-ignored');Fails=$true}
  @{n='dpm-start-store-restart-forgets';s='driver\kmd\test\run_dpm_start_store.ps1';a=@('-Root',$Workspace,'-Mutation','restart-forgets');Fails=$true}
  @{n='dpm-start-store-curve-closes';s='driver\kmd\test\run_dpm_start_store.ps1';a=@('-Root',$Workspace,'-Mutation','curve-closes');Fails=$true}
  # One tick of the clock governor: the order of its side effects and its refusals, one control for each rule.
  @{n='dpm-tick';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace)}
  @{n='dpm-tick-paused-reads';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','paused-reads');Fails=$true}
  @{n='dpm-tick-marker-ignored';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','marker-ignored');Fails=$true}
  @{n='dpm-tick-curve-held-back';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','curve-held-back');Fails=$true}
  @{n='dpm-tick-down-raises';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','down-raises');Fails=$true}
  @{n='dpm-tick-mismatch-ignored';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','mismatch-ignored');Fails=$true}
  @{n='dpm-tick-giveup-late';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','giveup-late');Fails=$true}
  @{n='dpm-tick-giveup-confirmed';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','giveup-confirmed');Fails=$true}
  @{n='dpm-tick-refused-pending';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','refused-pending');Fails=$true}
  @{n='dpm-tick-fan-one-tick';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','fan-one-tick');Fails=$true}
  @{n='dpm-tick-gave-up-governs';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','gave-up-governs');Fails=$true}
  @{n='dpm-tick-line-under-lock';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','line-under-lock');Fails=$true}
  @{n='dpm-tick-lock-left-held';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','lock-left-held');Fails=$true}
  @{n='dpm-tick-one-policy';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','one-policy');Fails=$true}
  @{n='dpm-tick-joint-unsaid';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','joint-unsaid');Fails=$true}
  @{n='dpm-tick-joint-stays';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','joint-stays');Fails=$true}
  @{n='dpm-tick-compute-open';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','compute-open');Fails=$true}
  @{n='dpm-tick-compute-forever';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','compute-forever');Fails=$true}
  @{n='dpm-tick-compute-late';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','compute-late');Fails=$true}
  @{n='dpm-tick-compute-any';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','compute-any');Fails=$true}
  @{n='dpm-tick-compute-outlives';s='driver\kmd\test\run_dpm_tick.ps1';a=@('-Root',$Workspace,'-Mutation','compute-outlives');Fails=$true}
@{n='start-health-no-output-releases-requests';s='driver\kmd\test\run_start_health.ps1';a=@('-Root',$Workspace,'-NoOutputReleasesRequests');Fails=$true}
  @{n='gfx-pipeline';s='driver\kmd\test\run_gfx_pipeline.ps1';a=@('-Root',$Workspace,'-KmdOnly')}
  @{n='vmid-pool';s='driver\kmd\test\run_vmid_pool.ps1';a=@('-Root',$Workspace)}
  # BD-410: the OPM answers and the DxgkDdiQueryInterface log rule; each control must fail by a FAIL line.
  @{n='opm-policy';s='driver\kmd\test\run_opm_policy.ps1';a=@('-Root',$Workspace)}
  @{n='keep-prune';s='driver\kmd\test\run_keep_prune.ps1';a=@('-Root',$Workspace)}
  @{n='keep-prune-ignore-order';s='driver\kmd\test\run_keep_prune.ps1';a=@('-Root',$Workspace,'-IgnoreOrder');Fails=$true}
  @{n='log-rate';s='driver\kmd\test\run_log_rate.ps1';a=@('-Root',$Workspace)}
  @{n='log-rate-no-gap';s='driver\kmd\test\run_log_rate.ps1';a=@('-Root',$Workspace,'-NoGapReset');Fails=$true}
  @{n='log-rate-fan-block';s='driver\kmd\test\run_log_rate.ps1';a=@('-Root',$Workspace,'-FanBlockGrow');Fails=$true;Step='source checks'}
  @{n='log-rate-signed';s='driver\kmd\test\run_log_rate.ps1';a=@('-Root',$Workspace,'-SignedCount');Fails=$true}
  @{n='log-rate-raw';s='driver\kmd\test\run_log_rate.ps1';a=@('-Root',$Workspace,'-RawCount');Fails=$true;Step='source checks'}
  @{n='log-rate-raw-variable';s='driver\kmd\test\run_log_rate.ps1';a=@('-Root',$Workspace,'-RawVariable');Fails=$true;Step='source checks'}
  @{n='log-rate-raw-limit';s='driver\kmd\test\run_log_rate.ps1';a=@('-Root',$Workspace,'-RawLimit');Fails=$true;Step='source checks'}
  @{n='dpm-log-cadence';s='driver\kmd\test\run_dpm_log_cadence.ps1';a=@('-Root',$Workspace)}
  @{n='dpm-log-cadence-no-idle';s='driver\kmd\test\run_dpm_log_cadence.ps1';a=@('-Root',$Workspace,'-NoIdleCadence');Fails=$true}
  @{n='dpm-log-cadence-60s';s='driver\kmd\test\run_dpm_log_cadence.ps1';a=@('-Root',$Workspace,'-IdleSixtySeconds');Fails=$true}
  # BD-336: the summary says whether the sustained raise is on in every read, with a control for each half.
  @{n='dpm-sustain-log';s='driver\kmd\test\run_dpm_sustain_log.ps1';a=@('-Root',$Workspace)}
  @{n='dpm-sustain-log-after-choice';s='driver\kmd\test\run_dpm_sustain_log.ps1';a=@('-Root',$Workspace,'-ConfigOnlyAfterChoice');Fails=$true}
  @{n='dpm-sustain-log-no-off-reason';s='driver\kmd\test\run_dpm_sustain_log.ps1';a=@('-Root',$Workspace,'-NoOffReason');Fails=$true}
  # ADR 0019 stage B4: the WDDMVersion of a start from WddmVersionCap (wddm_level.h), with the catalog's allowed set.
  @{n='wddm-level';s='driver\kmd\test\run_wddm_level.ps1';a=@('-Root',$Workspace)}
  @{n='wddm-level-no-clamp';s='driver\kmd\test\run_wddm_level.ps1';a=@('-Root',$Workspace,'-NoClamp');Fails=$true}
  @{n='wddm-level-with-2-3';s='driver\kmd\test\run_wddm_level.ps1';a=@('-Root',$Workspace,'-WithLevel23');Fails=$true}
  # WDDM 2.6: the black box of DxgkDdiCollectDiagnosticInfo (diag_info.c), with a control for each rule of the box.
  @{n='diag-info';s='driver\kmd\test\run_diag_info.ps1';a=@('-Root',$Workspace)}
  @{n='diag-info-no-filter';s='driver\kmd\test\run_diag_info.ps1';a=@('-Root',$Workspace,'-NoFilter');Fails=$true}
  @{n='diag-info-no-stop';s='driver\kmd\test\run_diag_info.ps1';a=@('-Root',$Workspace,'-NoStop');Fails=$true}
  @{n='diag-info-write-tail';s='driver\kmd\test\run_diag_info.ps1';a=@('-Root',$Workspace,'-WriteTail');Fails=$true}
  @{n='diag-info-version-in-bucket';s='driver\kmd\test\run_diag_info.ps1';a=@('-Root',$Workspace,'-VersionInBucket');Fails=$true}
  # The same DDI as the kernel runs it (diag_collect.c): who gets tier 2, the flags, BufferSizeOut, the log bound.
  @{n='diag-collect';s='driver\kmd\test\run_diag_collect.ps1';a=@('-Root',$Workspace)}
  @{n='diag-collect-no-owner-check';s='driver\kmd\test\run_diag_collect.ps1';a=@('-Root',$Workspace,'-NoOwnerCheck');Fails=$true}
  @{n='diag-collect-ignore-device-start-record';s='driver\kmd\test\run_diag_collect.ps1';a=@('-Root',$Workspace,'-IgnoreDeviceStartRecord');Fails=$true}
  # BD-403: SupportContextlessPresent from 2.4, and a DxgkDdiPresent call without a context (present_contextless.h).
  @{n='present-contextless';s='driver\kmd\test\run_present_contextless.ps1';a=@('-Root',$Workspace)}
  @{n='present-contextless-every-level';s='driver\kmd\test\run_present_contextless.ps1';a=@('-Root',$Workspace,'-EveryLevel');Fails=$true}
  @{n='present-contextless-serve';s='driver\kmd\test\run_present_contextless.ps1';a=@('-Root',$Workspace,'-ServeWithoutContext');Fails=$true}
  # Cross-adapter tier 1: CrossAdapterResource from 2.4, and the DescribeAllocation answer of a buffer (cross_adapter.h).
  @{n='cross-adapter';s='driver\kmd\test\run_cross_adapter.ps1';a=@('-Root',$Workspace)}
  @{n='cross-adapter-every-level';s='driver\kmd\test\run_cross_adapter.ps1';a=@('-Root',$Workspace,'-EveryLevel');Fails=$true}
  @{n='cross-adapter-truncate';s='driver\kmd\test\run_cross_adapter.ps1';a=@('-Root',$Workspace,'-Truncate');Fails=$true}
  # The WDDM 2.2 connection change model: the queue of DxgkDdiQueryConnectionChange (connection_change.h) and the decision
  # of one path of DxgkDdiSetTimingsFromVidPn (set_timings.h), docs/archive/design/set-timings-from-vidpn.md.
  @{n='connection-change';s='driver\kmd\test\run_connection_change.ps1';a=@('-Root',$Workspace)}
  @{n='connection-change-counter-reset';s='driver\kmd\test\run_connection_change.ps1';a=@('-Root',$Workspace,'-CounterReset');Fails=$true}
  @{n='connection-change-keep-last-states';s='driver\kmd\test\run_connection_change.ps1';a=@('-Root',$Workspace,'-KeepLastStates');Fails=$true}
  @{n='set-timings';s='driver\kmd\test\run_set_timings.ps1';a=@('-Root',$Workspace)}
  @{n='set-timings-write-seamless';s='driver\kmd\test\run_set_timings.ps1';a=@('-Root',$Workspace,'-WriteSeamless');Fails=$true}
  @{n='set-timings-copy-on-no-write';s='driver\kmd\test\run_set_timings.ps1';a=@('-Root',$Workspace,'-CopyOnNoWrite');Fails=$true}
  @{n='hang-recovery';s='driver\kmd\test\run_hang_recovery.ps1';a=@('-Root',$Workspace)}
  @{n='hang-recovery-no-fence-guard';s='driver\kmd\test\run_hang_recovery.ps1';a=@('-Root',$Workspace,'-IgnoreFenceGuard');Fails=$true}
  @{n='hang-recovery-any-vmid';s='driver\kmd\test\run_hang_recovery.ps1';a=@('-Root',$Workspace,'-IgnoreVmidGuard');Fails=$true}
  @{n='hang-recovery-shared-fence';s='driver\kmd\test\run_hang_recovery.ps1';a=@('-Root',$Workspace,'-SharedLastCompleted');Fails=$true}
  @{n='phoenix-submit-bridge';s='driver\kmd\test\run_phoenix_submit_bridge.ps1';a=@('-Root',$Workspace)}
  @{n='phoenix-submit-bridge-literal-wrap';s='driver\kmd\test\run_phoenix_submit_bridge.ps1';a=@('-Root',$Workspace,'-UseLiteralWrap');Fails=$true}
  @{n='phoenix-submit-bridge-skip-epoch';s='driver\kmd\test\run_phoenix_submit_bridge.ps1';a=@('-Root',$Workspace,'-SkipEpochCheck');Fails=$true}
  @{n='phoenix-submit-bridge-self-test-complete';s='driver\kmd\test\run_phoenix_submit_bridge.ps1';a=@('-Root',$Workspace,'-CompleteOnSelfTest');Fails=$true}
  @{n='phoenix-submit-bridge-paging-change';s='driver\kmd\test\run_phoenix_submit_bridge.ps1';a=@('-Root',$Workspace,'-AllowPagingFenceChange');Fails=$true}
  @{n='phoenix-submit-bridge-drop-early';s='driver\kmd\test\run_phoenix_submit_bridge.ps1';a=@('-Root',$Workspace,'-DropEarlyEvidence');Fails=$true}
  @{n='phoenix-caps-bridge';s='driver\kmd\test\run_phoenix_caps_bridge.ps1';a=@('-Root',$Workspace)}
  @{n='phoenix-caps-bridge-trust-ids-flags';s='driver\kmd\test\run_phoenix_caps_bridge.ps1';a=@('-Root',$Workspace,'-TrustConfigIdsFlags');Fails=$true}
  @{n='phoenix-caps-bridge-skip-ip-match';s='driver\kmd\test\run_phoenix_caps_bridge.ps1';a=@('-Root',$Workspace,'-SkipIpTableMatch');Fails=$true}
  @{n='phoenix-caps-bridge-compute-max-ibs';s='driver\kmd\test\run_phoenix_caps_bridge.ps1';a=@('-Root',$Workspace,'-CopyComputeMaxIbsClosed');Fails=$true}
  @{n='phoenix-caps-bridge-all-vram-vis';s='driver\kmd\test\run_phoenix_caps_bridge.ps1';a=@('-Root',$Workspace,'-AssumeAllVramVisible');Fails=$true}
  @{n='phoenix-caps-bridge-skip-ext-rev';s='driver\kmd\test\run_phoenix_caps_bridge.ps1';a=@('-Root',$Workspace,'-SkipExternalRevCheck');Fails=$true}
  @{n='phoenix-inventory-bridge';s='driver\kmd\test\run_phoenix_inventory_bridge.ps1';a=@('-Root',$Workspace)}
  @{n='phoenix-inventory-bridge-non-phoenix-hwids';s='driver\kmd\test\run_phoenix_inventory_bridge.ps1';a=@('-Root',$Workspace,'-CopyNonPhoenixHwids');Fails=$true}
  @{n='phoenix-inventory-bridge-skip-duplicate';s='driver\kmd\test\run_phoenix_inventory_bridge.ps1';a=@('-Root',$Workspace,'-SkipDuplicateCheck');Fails=$true}
  @{n='phoenix-inventory-bridge-truncate-bases';s='driver\kmd\test\run_phoenix_inventory_bridge.ps1';a=@('-Root',$Workspace,'-TruncateExcessBases');Fails=$true}
  @{n='phoenix-inventory-bridge-accept-unverified-msi';s='driver\kmd\test\run_phoenix_inventory_bridge.ps1';a=@('-Root',$Workspace,'-AcceptUnverifiedMsi');Fails=$true}
  @{n='phoenix-inventory-bridge-skip-tmr';s='driver\kmd\test\run_phoenix_inventory_bridge.ps1';a=@('-Root',$Workspace,'-SkipTmrReserve');Fails=$true}
  @{n='phoenix-submit-ib-bridge';s='driver\kmd\test\run_phoenix_submit_ib_bridge.ps1';a=@('-Root',$Workspace)}
  @{n='phoenix-submit-ib-bridge-identity-node-map';s='driver\kmd\test\run_phoenix_submit_ib_bridge.ps1';a=@('-Root',$Workspace,'-IdentityNodeQueueMap');Fails=$true}
  @{n='phoenix-submit-ib-bridge-allow-mes-vmid';s='driver\kmd\test\run_phoenix_submit_ib_bridge.ps1';a=@('-Root',$Workspace,'-AllowMesVmid');Fails=$true}
  @{n='phoenix-submit-ib-bridge-skip-pd-encoding';s='driver\kmd\test\run_phoenix_submit_ib_bridge.ps1';a=@('-Root',$Workspace,'-SkipPdEncoding');Fails=$true}
  @{n='phoenix-submit-ib-bridge-skip-bytes-to-dw';s='driver\kmd\test\run_phoenix_submit_ib_bridge.ps1';a=@('-Root',$Workspace,'-SkipBytesToDwords');Fails=$true}
  @{n='phoenix-submit-ib-bridge-skip-sdma-align32';s='driver\kmd\test\run_phoenix_submit_ib_bridge.ps1';a=@('-Root',$Workspace,'-SkipSdmaAlign32');Fails=$true}
  @{n='phoenix-submit-ib-bridge-skip-seq-match';s='driver\kmd\test\run_phoenix_submit_ib_bridge.ps1';a=@('-Root',$Workspace,'-SkipSeqMatch');Fails=$true}
  @{n='phoenix-irq-bridge';s='driver\kmd\test\run_phoenix_irq_bridge.ps1';a=@('-Root',$Workspace)}
  @{n='phoenix-irq-bridge-identity-queue-node';s='driver\kmd\test\run_phoenix_irq_bridge.ps1';a=@('-Root',$Workspace,'-IdentityQueueToNode');Fails=$true}
  @{n='phoenix-irq-bridge-drop-fault-mask';s='driver\kmd\test\run_phoenix_irq_bridge.ps1';a=@('-Root',$Workspace,'-DropFaultMask');Fails=$true}
  @{n='phoenix-irq-bridge-stop-on-more-data';s='driver\kmd\test\run_phoenix_irq_bridge.ps1';a=@('-Root',$Workspace,'-StopOnMoreData');Fails=$true}
  @{n='phoenix-irq-bridge-ignore-stale-epoch';s='driver\kmd\test\run_phoenix_irq_bridge.ps1';a=@('-Root',$Workspace,'-IgnoreStaleEpoch');Fails=$true}
  @{n='phoenix-irq-bridge-skip-desync-check';s='driver\kmd\test\run_phoenix_irq_bridge.ps1';a=@('-Root',$Workspace,'-SkipDesyncCheck');Fails=$true}
  @{n='phoenix-host-ops-bridge';s='driver\kmd\test\run_phoenix_host_ops_bridge.ps1';a=@('-Root',$Workspace)}
  @{n='phoenix-host-ops-bridge-accept-positive-err';s='driver\kmd\test\run_phoenix_host_ops_bridge.ps1';a=@('-Root',$Workspace,'-AcceptPositiveError');Fails=$true}
  @{n='phoenix-host-ops-bridge-skip-quarantine-poison';s='driver\kmd\test\run_phoenix_host_ops_bridge.ps1';a=@('-Root',$Workspace,'-SkipQuarantinePoison');Fails=$true}
  @{n='phoenix-host-ops-bridge-allow-asym-bo';s='driver\kmd\test\run_phoenix_host_ops_bridge.ps1';a=@('-Root',$Workspace,'-AllowAsymmetricBoPair');Fails=$true}
  @{n='phoenix-host-ops-bridge-skip-recover-gart';s='driver\kmd\test\run_phoenix_host_ops_bridge.ps1';a=@('-Root',$Workspace,'-SkipRecoverGartCheck');Fails=$true}
  @{n='phoenix-host-ops-bridge-ignore-vcn-gate';s='driver\kmd\test\run_phoenix_host_ops_bridge.ps1';a=@('-Root',$Workspace,'-IgnoreVcnGate');Fails=$true}
  @{n='phoenix-host-ops-bridge-skip-reserved';s='driver\kmd\test\run_phoenix_host_ops_bridge.ps1';a=@('-Root',$Workspace,'-SkipReservedOverlap');Fails=$true}
  @{n='phoenix-host-ops-bridge-allow-premature-disarm';s='driver\kmd\test\run_phoenix_host_ops_bridge.ps1';a=@('-Root',$Workspace,'-AllowPrematureDisarm');Fails=$true}
  @{n='phoenix-host-ops-bridge-drain-unhalted';s='driver\kmd\test\run_phoenix_host_ops_bridge.ps1';a=@('-Root',$Workspace,'-DrainWithoutGpuHalt');Fails=$true}
  @{n='wddm29-iommu-bridge';s='driver\kmd\test\run_wddm29_iommu_bridge.ps1';a=@('-Root',$Workspace)}
  @{n='wddm29-iommu-bridge-nested-begin';s='driver\kmd\test\run_wddm29_iommu_bridge.ps1';a=@('-Root',$Workspace,'-AllowNestedBegin');Fails=$true}
  @{n='wddm29-iommu-bridge-skip-epoch';s='driver\kmd\test\run_wddm29_iommu_bridge.ps1';a=@('-Root',$Workspace,'-SkipEpochCheck');Fails=$true}
  @{n='wddm29-iommu-bridge-work-during-excl';s='driver\kmd\test\run_wddm29_iommu_bridge.ps1';a=@('-Root',$Workspace,'-AllowWorkDuringExclusive');Fails=$true}
  @{n='wddm29-iommu-bridge-adl-reserved';s='driver\kmd\test\run_wddm29_iommu_bridge.ps1';a=@('-Root',$Workspace,'-IgnoreAdlReservedFlags');Fails=$true}
  @{n='wddm29-iommu-bridge-zero-pfn';s='driver\kmd\test\run_wddm29_iommu_bridge.ps1';a=@('-Root',$Workspace,'-AllowZeroPfnMap');Fails=$true}
  @{n='wddm29-iommu-bridge-above-44bit';s='driver\kmd\test\run_wddm29_iommu_bridge.ps1';a=@('-Root',$Workspace,'-AllowAbove44BitIova');Fails=$true}
  @{n='wddm29-iommu-bridge-valid-zero-unmap';s='driver\kmd\test\run_wddm29_iommu_bridge.ps1';a=@('-Root',$Workspace,'-ValidUnmapZeroDummy');Fails=$true}
  @{n='wddm29-iommu-bridge-allow-uninit';s='driver\kmd\test\run_wddm29_iommu_bridge.ps1';a=@('-Root',$Workspace,'-AllowUninitState');Fails=$true}
  @{n='phoenix-power-bridge';s='driver\kmd\test\run_phoenix_power_bridge.ps1';a=@('-Root',$Workspace)}
  @{n='phoenix-power-bridge-allow-d1d2';s='driver\kmd\test\run_phoenix_power_bridge.ps1';a=@('-Root',$Workspace,'-AllowD1D2State');Fails=$true}
  @{n='phoenix-power-bridge-hib-to-d3';s='driver\kmd\test\run_phoenix_power_bridge.ps1';a=@('-Root',$Workspace,'-MapHibernateToD3');Fails=$true}
  @{n='phoenix-power-bridge-poison-resume';s='driver\kmd\test\run_phoenix_power_bridge.ps1';a=@('-Root',$Workspace,'-AllowResumeWhenPoisoned');Fails=$true}
  @{n='phoenix-power-bridge-tdr-in-d3';s='driver\kmd\test\run_phoenix_power_bridge.ps1';a=@('-Root',$Workspace,'-AllowTdrInD3');Fails=$true}
  @{n='phoenix-power-bridge-skip-s0ix-verify';s='driver\kmd\test\run_phoenix_power_bridge.ps1';a=@('-Root',$Workspace,'-SkipS0ixPowerVerify');Fails=$true}
  @{n='phoenix-power-bridge-iommu-work';s='driver\kmd\test\run_phoenix_power_bridge.ps1';a=@('-Root',$Workspace,'-AllowWorkDuringIommu');Fails=$true}
  @{n='phoenix-power-bridge-clear-d3-fail';s='driver\kmd\test\run_phoenix_power_bridge.ps1';a=@('-Root',$Workspace,'-ClearD3FenceOnFail');Fails=$true}
  @{n='phoenix-power-bridge-gc-mmio-gfxoff';s='driver\kmd\test\run_phoenix_power_bridge.ps1';a=@('-Root',$Workspace,'-AllowGcMmioInGfxOff');Fails=$true}
  @{n='phoenix-power-bridge-skip-sync-started';s='driver\kmd\test\run_phoenix_power_bridge.ps1';a=@('-Root',$Workspace,'-SkipSyncStartedCheck');Fails=$true}
  @{n='phoenix-power-bridge-gc-mmio-poisoned';s='driver\kmd\test\run_phoenix_power_bridge.ps1';a=@('-Root',$Workspace,'-AllowGcMmioWhenPoisoned');Fails=$true}
  @{n='phoenix-uma-probe-bridge';s='driver\kmd\test\run_phoenix_uma_probe_bridge.ps1';a=@('-Root',$Workspace)}
  @{n='phoenix-uma-probe-bridge-skip-memsize';s='driver\kmd\test\run_phoenix_uma_probe_bridge.ps1';a=@('-Root',$Workspace,'-SkipMemsizeCheck');Fails=$true}
  @{n='phoenix-uma-probe-bridge-os-ram-overlap';s='driver\kmd\test\run_phoenix_uma_probe_bridge.ps1';a=@('-Root',$Workspace,'-AllowOsRamOverlap');Fails=$true}
  @{n='phoenix-uma-probe-bridge-rebar-no-clamp';s='driver\kmd\test\run_phoenix_uma_probe_bridge.ps1';a=@('-Root',$Workspace,'-SkipBar0ClampOnRebar');Fails=$true}
  @{n='phoenix-uma-probe-bridge-ignore-reserved';s='driver\kmd\test\run_phoenix_uma_probe_bridge.ps1';a=@('-Root',$Workspace,'-IgnoreReservedRange');Fails=$true}
  @{n='phoenix-uma-probe-bridge-same-mid-hi';s='driver\kmd\test\run_phoenix_uma_probe_bridge.ps1';a=@('-Root',$Workspace,'-AllowSameMidHiPage');Fails=$true}
  @{n='phoenix-uma-probe-bridge-admit-bad-alias';s='driver\kmd\test\run_phoenix_uma_probe_bridge.ps1';a=@('-Root',$Workspace,'-AdmitOnAliasMismatch');Fails=$true}
  @{n='phoenix-uma-probe-bridge-admit-bad-above';s='driver\kmd\test\run_phoenix_uma_probe_bridge.ps1';a=@('-Root',$Workspace,'-AdmitOnAboveBar0Fail');Fails=$true}
  @{n='phoenix-uma-probe-bridge-ignore-top-res';s='driver\kmd\test\run_phoenix_uma_probe_bridge.ps1';a=@('-Root',$Workspace,'-IgnoreTopReservedHighRange');Fails=$true}
  @{n='phoenix-dcn314-scanout';s='driver\kmd\test\run_phoenix_dcn314_scanout.ps1';a=@('-Root',$Workspace)}
  @{n='phoenix-dcn314-scanout-skip-dmu-ver';s='driver\kmd\test\run_phoenix_dcn314_scanout.ps1';a=@('-Root',$Workspace,'-SkipDmuVersionCheck');Fails=$true}
  @{n='phoenix-dcn314-scanout-allow-harvest';s='driver\kmd\test\run_phoenix_dcn314_scanout.ps1';a=@('-Root',$Workspace,'-AllowHarvestedBlock');Fails=$true}
  @{n='phoenix-dcn314-scanout-ignore-die';s='driver\kmd\test\run_phoenix_dcn314_scanout.ps1';a=@('-Root',$Workspace,'-IgnoreNonZeroDie');Fails=$true}
  @{n='phoenix-dcn314-scanout-wrap-pipe';s='driver\kmd\test\run_phoenix_dcn314_scanout.ps1';a=@('-Root',$Workspace,'-WrapPipeOffset32');Fails=$true}
  @{n='phoenix-dcn314-scanout-ignore-blank';s='driver\kmd\test\run_phoenix_dcn314_scanout.ps1';a=@('-Root',$Workspace,'-IgnorePartialBlank');Fails=$true}
  @{n='phoenix-dcn314-scanout-allow-vmid';s='driver\kmd\test\run_phoenix_dcn314_scanout.ps1';a=@('-Root',$Workspace,'-AllowNonZeroVmid');Fails=$true}
  @{n='phoenix-dcn314-scanout-skip-pri-bounds';s='driver\kmd\test\run_phoenix_dcn314_scanout.ps1';a=@('-Root',$Workspace,'-SkipPrimaryVramBounds');Fails=$true}
  @{n='phoenix-dcn314-scanout-skip-inuse-bounds';s='driver\kmd\test\run_phoenix_dcn314_scanout.ps1';a=@('-Root',$Workspace,'-SkipEarliestInuseBounds');Fails=$true}
  @{n='phoenix-dcn314-scanout-allow-flip-pend';s='driver\kmd\test\run_phoenix_dcn314_scanout.ps1';a=@('-Root',$Workspace,'-AllowFlipPending');Fails=$true}
  @{n='phoenix-dcn314-scanout-ignore-pitch-mask';s='driver\kmd\test\run_phoenix_dcn314_scanout.ps1';a=@('-Root',$Workspace,'-IgnorePitchMaskBeforeZero');Fails=$true}
  @{n='phoenix-dcn314-scanout-skip-dcc-bounds';s='driver\kmd\test\run_phoenix_dcn314_scanout.ps1';a=@('-Root',$Workspace,'-SkipDccMetaBounds');Fails=$true}
  @{n='phoenix-dcn314-m6a';s='driver\kmd\test\run_phoenix_dcn314_m6a.ps1';a=@('-Root',$Workspace)}
  @{n='phoenix-dmub-smu';s='driver\kmd\test\run_phoenix_dmub_smu.ps1';a=@('-Root',$Workspace,'-Mutations')}
  @{n='phoenix-dcn314-ext';s='driver\kmd\test\run_phoenix_dcn314_ext.ps1';a=@('-Root',$Workspace)}
  @{n='phoenix-dcn314-ext-mutations';s='driver\kmd\test\run_phoenix_dcn314_ext.ps1';a=@('-Root',$Workspace,'-Mutation','all')}
  @{n='synthetic-adapter';s='driver\kmd\test\run_synthetic_adapter.ps1';a=@('-Root',$Workspace)}
  @{n='synthetic-adapter-mutations';s='driver\kmd\test\run_synthetic_adapter.ps1';a=@('-Root',$Workspace,'-Mutation','all')}
  @{n='sensor-snapshot';s='driver\kmd\test\run_sensor_snapshot.ps1';a=@('-Root',$Workspace)}
  @{n='phoenix-dcn314-dp';s='driver\kmd\test\run_phoenix_dcn314_dp.ps1';a=@('-Root',$Workspace,'-Mutations')}
  @{n='phoenix-route-alloc';s='driver\kmd\test\run_phoenix_route_alloc.ps1';a=@('-Root',$Workspace,'-Mutation','all')}
  @{n='phoenix-dual-pipe';s='driver\kmd\test\run_phoenix_dual_pipe.ps1';a=@('-Root',$Workspace,'-Mutations')}
  @{n='phoenix-dual-real-wiring';s='driver\kmd\test\run_phoenix_dual_real_wiring.ps1';a=@('-Root',$Workspace)}
  @{n='phoenix-dual-kmd';s='driver\kmd\test\run_phoenix_dual_kmd.ps1';a=@('-Root',$Workspace)}
  @{n='phoenix-e2e-integration';s='driver\kmd\test\run_phoenix_e2e_integration.ps1';a=@('-Root',$Workspace)}
  @{n='wddm29-iommu-wiring';s='driver\kmd\test\run_wddm29_iommu_wiring.ps1';a=@('-Root',$Workspace)}
  @{n='phoenix-preempt-atomicity';s='driver\kmd\test\run_phoenix_preempt_atomicity.ps1';a=@('-Root',$Workspace)}
  @{n='hang-recovery-gart-backend';s='driver\kmd\test\run_hang_recovery.ps1';a=@('-Root',$Workspace,'-GartBackend');Fails=$true}
  @{n='hang-recovery-tick-clock';s='driver\kmd\test\run_hang_recovery.ps1';a=@('-Root',$Workspace,'-TickClock');Fails=$true}
  @{n='hang-recovery-count-refused';s='driver\kmd\test\run_hang_recovery.ps1';a=@('-Root',$Workspace,'-CountRefusedKills');Fails=$true}
  @{n='hang-recovery-no-backend-switch';s='driver\kmd\test\run_hang_recovery.ps1';a=@('-Root',$Workspace,'-NoBackendSwitch');Fails=$true;Step='source checks'}
  @{n='adapter-reset';s='driver\kmd\test\run_adapter_reset.ps1';a=@('-Root',$Workspace)}
  @{n='adapter-reset-last-sample-only';s='driver\kmd\test\run_adapter_reset.ps1';a=@('-Root',$Workspace,'-LastSampleOnly');Fails=$true}
  @{n='adapter-reset-no-sdma-idle';s='driver\kmd\test\run_adapter_reset.ps1';a=@('-Root',$Workspace,'-IgnoreSdmaIdle');Fails=$true}
  @{n='adapter-reset-partial-begin';s='driver\kmd\test\run_adapter_reset.ps1';a=@('-Root',$Workspace,'-PartialBegin');Fails=$true}
  @{n='adapter-reset-complete-window';s='driver\kmd\test\run_adapter_reset.ps1';a=@('-Root',$Workspace,'-CompleteNonEmptyWindow');Fails=$true}
  @{n='adapter-reset-witness-order';s='driver\kmd\test\run_adapter_reset.ps1';a=@('-Root',$Workspace,'-ReorderWitnessTable');Fails=$true;Step='source checks'}
  @{n='adapter-reset-commit-first';s='driver\kmd\test\run_adapter_reset.ps1';a=@('-Root',$Workspace,'-CommitBeforeWitness');Fails=$true;Step='source checks'}
  @{n='adapter-reset-plan-any-mode';s='driver\kmd\test\run_adapter_reset.ps1';a=@('-Root',$Workspace,'-PlanIgnoresMode');Fails=$true}
  @{n='adapter-reset-plan-retired-ring';s='driver\kmd\test\run_adapter_reset.ps1';a=@('-Root',$Workspace,'-PlanResetsRetired');Fails=$true}
  @{n='adapter-reset-release-in-flight';s='driver\kmd\test\run_adapter_reset.ps1';a=@('-Root',$Workspace,'-ReleaseInFlight');Fails=$true}
  @{n='adapter-reset-qreset-after-witness';s='driver\kmd\test\run_adapter_reset.ps1';a=@('-Root',$Workspace,'-QueueResetAfterWitness');Fails=$true;Step='source checks'}
  @{n='adapter-reset-release-first';s='driver\kmd\test\run_adapter_reset.ps1';a=@('-Root',$Workspace,'-ReleaseBeforeBusyCheck');Fails=$true;Step='source checks'}
  @{n='adapter-reset-no-profile-guard';s='driver\kmd\test\run_adapter_reset.ps1';a=@('-Root',$Workspace,'-NoResetProfileGuard');Fails=$true;Step='source checks'}
  @{n='adapter-reset-no-engine-profile-guard';s='driver\kmd\test\run_adapter_reset.ps1';a=@('-Root',$Workspace,'-NoResetEngineProfileGuard');Fails=$true;Step='source checks'}
  @{n='kmd-queue-reset';s='driver\kmd\test\run_queue_reset.ps1';a=@('-Root',$Workspace)}
  @{n='kmd-queue-reset-any-vmid';s='driver\kmd\test\run_queue_reset.ps1';a=@('-Root',$Workspace,'-AnyVmidPasses');Fails=$true}
  @{n='kmd-queue-reset-stage-first';s='driver\kmd\test\run_queue_reset.ps1';a=@('-Root',$Workspace,'-StageBeforeKill');Fails=$true;Step='source checks'}
  @{n='kmd-queue-reset-no-measured-sdma';s='driver\kmd\test\run_queue_reset.ps1';a=@('-Root',$Workspace,'-NoMeasuredSdma');Fails=$true}
  @{n='kmd-queue-reset-sdma-args-unconfirmed';s='driver\kmd\test\run_queue_reset.ps1';a=@('-Root',$Workspace,'-SdmaArgsUnconfirmed');Fails=$true}
  @{n='kmd-queue-reset-gfx-lab-only';s='driver\kmd\test\run_queue_reset.ps1';a=@('-Root',$Workspace,'-GfxLabOnly');Fails=$true}
  # BD-188: the bounded wait of the retained way down. No wait, a wait for a watchdog fault, a bound in delays.
  @{n='retained-power-drain-none';s='driver\kmd\test\run_retained_power.ps1';a=@('-Root',$Workspace,'-DrainNone');Fails=$true}
  @{n='retained-power-drain-watchdog';s='driver\kmd\test\run_retained_power.ps1';a=@('-Root',$Workspace,'-DrainWatchdog');Fails=$true}
  @{n='retained-power-drain-step-count';s='driver\kmd\test\run_retained_power.ps1';a=@('-Root',$Workspace,'-DrainStepCount');Fails=$true}
  @{n='retained-power-retire-source0-only';s='driver\kmd\test\run_retained_power.ps1';a=@('-Root',$Workspace,'-RetireSource0Only');Fails=$true}
  @{n='submit-watchdog-CountUnchangedAsActivity';s='driver\kmd\test\run_submit_watchdog.ps1';a=@('-Root',$Workspace,'-CountUnchangedAsActivity');Fails=$true}
  @{n='submit-watchdog-CountPrimeAsActivity';s='driver\kmd\test\run_submit_watchdog.ps1';a=@('-Root',$Workspace,'-CountPrimeAsActivity');Fails=$true}
  @{n='submit-watchdog-CountGapAsActivity';s='driver\kmd\test\run_submit_watchdog.ps1';a=@('-Root',$Workspace,'-CountGapAsActivity');Fails=$true}
  @{n='submit-watchdog-IgnoreAlternatingActivity';s='driver\kmd\test\run_submit_watchdog.ps1';a=@('-Root',$Workspace,'-IgnoreAlternatingActivity');Fails=$true}
  @{n='submit-watchdog-AssumeOsClockAtHead';s='driver\kmd\test\run_submit_watchdog.ps1';a=@('-Root',$Workspace,'-AssumeOsClockAtHead');Fails=$true}
  @{n='submit-watchdog-HeadAgeAtRetirement';s='driver\kmd\test\run_submit_watchdog.ps1';a=@('-Root',$Workspace,'-HeadAgeAtRetirement');Fails=$true}
  @{n='recovery-protocol-DropAdmissionReason';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace, '-DropAdmissionReason');Fails=$true}
  @{n='recovery-protocol-RejectActiveImmediately';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace, '-RejectActiveImmediately');Fails=$true}
  @{n='recovery-protocol-IgnoreDrainDeadline';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace, '-IgnoreDrainDeadline');Fails=$true}
  @{n='recovery-protocol-FaultHealthOnAdmission';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace, '-FaultHealthOnAdmission');Fails=$true}
  @{n='recovery-protocol-AdmitDuringReset';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace, '-AdmitDuringReset');Fails=$true}
  @{n='recovery-protocol-ReadAfterRelease';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace,'-ReadAfterRelease');Fails=$true}
  @{n='recovery-protocol-KeepCoveredBoundary';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace,'-KeepCoveredBoundary');Fails=$true}
  @{n='recovery-protocol-IgnoreReportInFlight';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace,'-IgnoreReportInFlight');Fails=$true}
  @{n='recovery-protocol-IgnoreLostReport';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace,'-IgnoreLostReport');Fails=$true}
  @{n='recovery-protocol-UseNotifiedAsCompleted';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace,'-UseNotifiedAsCompleted');Fails=$true}
  @{n='recovery-protocol-ShareNodeWatermark';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace,'-ShareNodeWatermark');Fails=$true}
  @{n='recovery-protocol-ResetWritesCompleted';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace,'-ResetWritesCompleted');Fails=$true}
  @{n='recovery-protocol-IgnoreEpoch';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace,'-IgnoreEpoch');Fails=$true}
  @{n='recovery-protocol-TimeoutAfterUnlock';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace,'-TimeoutAfterUnlock');Fails=$true}
  # BD-120: the timeout latch marks the close the reset owns, and only the recovered path reopens it.
  @{n='recovery-protocol-LatchFaultsStickily';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace,'-LatchFaultsStickily');Fails=$true}
  @{n='recovery-protocol-DropWitnessReopen';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace,'-DropWitnessReopen');Fails=$true}
  @{n='recovery-protocol-ReopenWitnessOnRefusal';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace,'-ReopenWitnessOnRefusal');Fails=$true}
  @{n='recovery-protocol-RefusalClosesEveryNode';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace,'-RefusalClosesEveryNode');Fails=$true}
  @{n='recovery-protocol-RefusalIgnoresAdapterRecovery';s='driver\kmd\test\run_recovery_protocol.ps1';a=@('-Root',$Workspace,'-RefusalIgnoresAdapterRecovery');Fails=$true}
  @{n='submit-watchdog-flat-500';s='driver\kmd\test\run_submit_watchdog.ps1';a=@('-Root',$Workspace,'-FlatFiveHundred');Fails=$true}
  @{n='submit-watchdog-short-diagnostic';s='driver\kmd\test\run_submit_watchdog.ps1';a=@('-Root',$Workspace,'-AllowTooShortDiagnostic');Fails=$true}
  @{n='submit-watchdog-long-diagnostic';s='driver\kmd\test\run_submit_watchdog.ps1';a=@('-Root',$Workspace,'-AllowTooLongDiagnostic');Fails=$true}
  @{n='submit-watchdog-ignore-progress';s='driver\kmd\test\run_submit_watchdog.ps1';a=@('-Root',$Workspace,'-IgnoreProgress');Fails=$true}
  @{n='submit-watchdog-stamp-at-ring-write';s='driver\kmd\test\run_submit_watchdog.ps1';a=@('-Root',$Workspace,'-StampAtRingWrite');Fails=$true}
  @{n='submit-watchdog-report-with-pending';s='driver\kmd\test\run_submit_watchdog.ps1';a=@('-Root',$Workspace,'-ReportWithPendingCompletion');Fails=$true}
  @{n='submit-watchdog-no-fence-range';s='driver\kmd\test\run_submit_watchdog.ps1';a=@('-Root',$Workspace,'-NoFenceRange');Fails=$true}
  @{n='submit-watchdog-log-the-constant';s='driver\kmd\test\run_submit_watchdog.ps1';a=@('-Root',$Workspace,'-LogTheConstant');Fails=$true}
  @{n='submit-watchdog-rearm-outside-lock';s='driver\kmd\test\run_submit_watchdog.ps1';a=@('-Root',$Workspace,'-RearmOutsideLock');Fails=$true;Step='source checks'}
  @{n='vmid-pool-ignore-retirement';s='driver\kmd\test\run_vmid_pool.ps1';a=@('-Root',$Workspace,'-IgnoreRetirement');Fails=$true}
  @{n='vmid-pool-ignore-compute-ring';s='driver\kmd\test\run_vmid_pool.ps1';a=@('-Root',$Workspace,'-IgnoreComputeRing');Fails=$true}
  @{n='vmid-pool-ignore-vcn-ring';s='driver\kmd\test\run_vmid_pool.ps1';a=@('-Root',$Workspace,'-IgnoreVcnRing');Fails=$true}
  @{n='opm-policy-any-guid';s='driver\kmd\test\run_opm_policy.ps1';a=@('-Root',$Workspace,'-Mutation','any-guid');Fails=$true}
  @{n='opm-policy-any-version';s='driver\kmd\test\run_opm_policy.ps1';a=@('-Root',$Workspace,'-Mutation','any-version');Fails=$true}
  @{n='opm-policy-any-size';s='driver\kmd\test\run_opm_policy.ps1';a=@('-Root',$Workspace,'-Mutation','any-size');Fails=$true}
  @{n='opm-policy-stale-handle';s='driver\kmd\test\run_opm_policy.ps1';a=@('-Root',$Workspace,'-Mutation','stale-handle');Fails=$true}
  @{n='opm-policy-refuse-success';s='driver\kmd\test\run_opm_policy.ps1';a=@('-Root',$Workspace,'-Mutation','refuse-success');Fails=$true}
  @{n='opm-policy-log-every';s='driver\kmd\test\run_opm_policy.ps1';a=@('-Root',$Workspace,'-Mutation','log-every');Fails=$true}
  # The gfx-pipeline controls check their own pinned CHECK failure counts (run_gfx_pipeline.ps1) and exit 0 when the
  # control failed as required; a crash, a deadline or a build error fails them.
  @{n='gfx-pipeline-idle-only';s='driver\kmd\test\run_gfx_pipeline.ps1';a=@('-Root',$Workspace,'-KmdOnly','-IdleOnlyPresent')}
  @{n='gfx-pipeline-no-capacity';s='driver\kmd\test\run_gfx_pipeline.ps1';a=@('-Root',$Workspace,'-KmdOnly','-WithoutCapacity')}
  @{n='gfx-pipeline-equal-fence';s='driver\kmd\test\run_gfx_pipeline.ps1';a=@('-Root',$Workspace,'-KmdOnly','-EqualityFence')}
  @{n='gfx-pipeline-no-boundary-pad';s='driver\kmd\test\run_gfx_pipeline.ps1';a=@('-Root',$Workspace,'-KmdOnly','-WithoutBoundaryPad')}
  @{n='gfx-pipeline-no-pad-capacity';s='driver\kmd\test\run_gfx_pipeline.ps1';a=@('-Root',$Workspace,'-KmdOnly','-WithoutPadCapacity')}
  @{n='gfx-pipeline-shared-refusal';s='driver\kmd\test\run_gfx_pipeline.ps1';a=@('-Root',$Workspace,'-KmdOnly','-SharedRefusalCounter')}
  @{n='gfx-pipeline-compute-watchdog';s='driver\kmd\test\run_gfx_pipeline.ps1';a=@('-Root',$Workspace,'-KmdOnly','-ComputeTakesWatchdog')}
  @{n='gfx-execute-rules';s='driver\kmd\test\run_gfx_execute_rules.ps1';a=@('-Root',$Workspace)}
  @{n='gfx-execute-rules-suspended-state';s='driver\kmd\test\run_gfx_execute_rules.ps1';a=@('-Root',$Workspace,'-Mutation','suspended-state');Fails=$true}
  @{n='gfx-execute-rules-stage-zero';s='driver\kmd\test\run_gfx_execute_rules.ps1';a=@('-Root',$Workspace,'-Mutation','stage-zero');Fails=$true}
  @{n='gfx-execute-rules-cpstep-order';s='driver\kmd\test\run_gfx_execute_rules.ps1';a=@('-Root',$Workspace,'-Mutation','cpstep-order');Fails=$true}
  @{n='gfx-execute-rules-cpstep-bootstrap';s='driver\kmd\test\run_gfx_execute_rules.ps1';a=@('-Root',$Workspace,'-Mutation','cpstep-bootstrap');Fails=$true}
  @{n='gfx-execute-rules-pending-step';s='driver\kmd\test\run_gfx_execute_rules.ps1';a=@('-Root',$Workspace,'-Mutation','pending-step');Fails=$true}
  @{n='gfx-execute-rules-not-ready';s='driver\kmd\test\run_gfx_execute_rules.ps1';a=@('-Root',$Workspace,'-Mutation','not-ready');Fails=$true}
  @{n='gfx-execute-rules-plan-touched';s='driver\kmd\test\run_gfx_execute_rules.ps1';a=@('-Root',$Workspace,'-Mutation','plan-touched');Fails=$true}
  @{n='gfx-execute-rules-run-failed';s='driver\kmd\test\run_gfx_execute_rules.ps1';a=@('-Root',$Workspace,'-Mutation','run-failed');Fails=$true}
  @{n='gfx-execute-rules-run-done';s='driver\kmd\test\run_gfx_execute_rules.ps1';a=@('-Root',$Workspace,'-Mutation','run-done');Fails=$true}
  @{n='gfx-execute-rules-run-no-ih';s='driver\kmd\test\run_gfx_execute_rules.ps1';a=@('-Root',$Workspace,'-Mutation','run-no-ih');Fails=$true}
  @{n='gfx-execute-rules-fini-empty';s='driver\kmd\test\run_gfx_execute_rules.ps1';a=@('-Root',$Workspace,'-Mutation','fini-empty');Fails=$true}
  @{n='dpc-report-coalesce';s='driver\kmd\test\run_dpc_report_coalesce.ps1';a=@('-Root',$Workspace)}
  @{n='vm-flush-elide';s='driver\kmd\test\run_vm_flush_elide.ps1';a=@()}
  # -Root as well: this runner puts the compiler's TEMP under it, and a worktree's parent has no scratch\tmp.
  @{n='firmware-metadata-no-runtime';s='driver\kmd\test\run_firmware_metadata.ps1';a=@('-Root',$Workspace,'-Kits',$Kits,'-Firmware',$firmware,'-OmitRuntimeFirmware');Fails=$true}
  @{n='firmware-io';s='driver\kmd\test\run_firmware_io.ps1';a=@('-Kits',$Kits)}
  @{n='firmware-io-short-read';s='driver\kmd\test\run_firmware_io.ps1';a=@('-Kits',$Kits,'-AcceptShort');Fails=$true}
  @{n='paging-mc';s='driver\kmd\test\run_paging_mc.ps1';a=@('-Kits',$Kits)}
  @{n='paging-private';s='driver\kmd\test\run_paging_private.ps1';a=@('-Kits',$Kits)}
  @{n='paging-private-slot-reuse';s='driver\kmd\test\run_paging_private.ps1';a=@('-Kits',$Kits,'-ReuseFirstQueueSlot');Fails=$true}
  @{n='paging-pt-shadow';s='driver\kmd\test\run_paging_pt_shadow.ps1';a=@('-Kits',$Kits)}
  @{n='paging-stream';s='driver\kmd\test\run_paging_stream.ps1';a=@('-Kits',$Kits)}
  @{n='paging-submit';s='driver\kmd\test\run_paging_submit.ps1';a=@('-Root',$Workspace)}
  @{n='paging-submit-undo-refused';s='driver\kmd\test\run_paging_submit.ps1';a=@('-Root',$Workspace,'-Mutation','undo-refused');Fails=$true}
  @{n='paging-submit-keep-refused';s='driver\kmd\test\run_paging_submit.ps1';a=@('-Root',$Workspace,'-Mutation','keep-refused');Fails=$true}
  @{n='paging-submit-keep-claim';s='driver\kmd\test\run_paging_submit.ps1';a=@('-Root',$Workspace,'-Mutation','keep-claim');Fails=$true}
  @{n='paging-submit-no-fence-room';s='driver\kmd\test\run_paging_submit.ps1';a=@('-Root',$Workspace,'-Mutation','no-fence-room');Fails=$true}
  @{n='paging-submit-no-own-pad';s='driver\kmd\test\run_paging_submit.ps1';a=@('-Root',$Workspace,'-Mutation','no-own-pad');Fails=$true}
  @{n='paging-window';s='driver\kmd\test\run_paging_window.ps1';a=@('-Kits',$Kits)}
  @{n='shim-replay';s='driver\shim\test\run.ps1';a=@('-Kits',$Kits)}
  @{n='shim-gfx';s='driver\shim\test\run_gfx.ps1';a=@('-Kits',$Kits)}
  # The frozen gfx job frame and the VM flush on the ring.
  @{n='gfx-vm-flush';s='driver\shim\test\run_gfx_vm_flush.ps1';a=@('-Root',$Workspace,'-Kits',$Kits)}
  @{n='gfx-vm-flush-wrong-ack';s='driver\shim\test\run_gfx_vm_flush.ps1';a=@('-Root',$Workspace,'-Kits',$Kits,'-WrongAckMask');Fails=$true}
  @{n='gfx-vm-flush-job-null-code';s='driver\shim\test\run_gfx_vm_flush.ps1';a=@('-Root',$Workspace,'-Kits',$Kits,'-JobNullCode');Fails=$true}
  @{n='queue-reset';s='driver\shim\test\run_queue_reset.ps1';a=@('-Root',$Workspace,'-Kits',$Kits)}
  @{n='queue-reset-no-rptr-zero';s='driver\shim\test\run_queue_reset.ps1';a=@('-Root',$Workspace,'-Kits',$Kits,'-NoRptrZero');Fails=$true}
  @{n='queue-reset-kiq-wr-confirm';s='driver\shim\test\run_queue_reset.ps1';a=@('-Root',$Workspace,'-Kits',$Kits,'-KiqWrConfirm');Fails=$true}
  @{n='queue-reset-forbidden-reset-bit';s='driver\shim\test\run_queue_reset.ps1';a=@('-Root',$Workspace,'-Kits',$Kits,'-ForbiddenResetBit');Fails=$true}
  @{n='queue-reset-ignore-wedged-pipe';s='driver\shim\test\run_queue_reset.ps1';a=@('-Root',$Workspace,'-Kits',$Kits,'-IgnoreWedgedPipe');Fails=$true}
  @{n='queue-reset-no-scratch-flush';s='driver\shim\test\run_queue_reset.ps1';a=@('-Root',$Workspace,'-Kits',$Kits,'-NoScratchFlush');Fails=$true}
  @{n='shim-ih';s='driver\shim\test\run_ih.ps1';a=@('-Kits',$Kits)}
  @{n='shim-ih-no-overflow-pulse';s='driver\shim\test\run_ih.ps1';a=@('-Kits',$Kits,'-NoOverflowPulse');Fails=$true}
  @{n='shim-psp';s='driver\shim\test\run_psp.ps1';a=@('-Kits',$Kits,'-Firmware',$firmware)}
  @{n='shim-pte';s='driver\shim\test\run_pte.ps1';a=@('-Kits',$Kits)}
  @{n='shim-paging';s='driver\shim\test\run_paging.ps1';a=@('-Kits',$Kits)}
  # The paging route of the miniport: the builders, page walkers, capture and publication of driver\kmd against
  # field-level WDK inputs, and the native page-table copy route next to it. The gate gives each row a directory of
  # its own for the output, so these jobs can run at the same time. The eight mutations are the negative controls of
  # the route: each one breaks a single rule that the cases state, so the run must fail by a check. A control that
  # nobody runs proves nothing, so all of them are listed here and not only in the runner.
  @{n='shim-paging-route';s='driver\shim\test\run_paging.ps1';a=@('-Kits',$Kits,'-KmdRouting')}
  @{n='shim-paging-route-no-logical-commit';s='driver\shim\test\run_paging.ps1';a=@('-Kits',$Kits,'-KmdRouting','-OmitLogicalCommit');Fails=$true}
  @{n='shim-paging-route-no-aperture-commit';s='driver\shim\test\run_paging.ps1';a=@('-Kits',$Kits,'-KmdRouting','-OmitApertureCommit');Fails=$true}
  @{n='shim-paging-route-no-native-write-permission';s='driver\shim\test\run_paging.ps1';a=@('-Kits',$Kits,'-KmdRouting','-OmitNativeWritePermission');Fails=$true}
  @{n='shim-paging-route-repeat-mdl-source-page';s='driver\shim\test\run_paging.ps1';a=@('-Kits',$Kits,'-KmdRouting','-RepeatMdlSourcePage');Fails=$true}
  @{n='shim-paging-route-break-cycle-restore';s='driver\shim\test\run_paging.ps1';a=@('-Kits',$Kits,'-KmdRouting','-BreakCycleRestore');Fails=$true}
  @{n='shim-paging-route-force-graph-replan';s='driver\shim\test\run_paging.ps1';a=@('-Kits',$Kits,'-KmdRouting','-ForceGraphReplan');Fails=$true}
  @{n='shim-paging-route-force-forward-alias';s='driver\shim\test\run_paging.ps1';a=@('-Kits',$Kits,'-KmdRouting','-ForceForwardAlias');Fails=$true}
  @{n='shim-paging-route-single-capture-reservation';s='driver\shim\test\run_paging.ps1';a=@('-Kits',$Kits,'-KmdRouting','-SingleCaptureReservation');Fails=$true}
  @{n='shim-paging-virtual-pte-route';s='driver\shim\test\run_paging.ps1';a=@('-Kits',$Kits,'-VirtualPteRoute')}
  @{n='sdma-copy';s='driver\shim\test\run_sdma_copy.ps1';a=@('-Kits',$Kits)}
  @{n='sdma-copy-vmid-zero';s='driver\shim\test\run_sdma_copy.ps1';a=@('-Kits',$Kits,'-ForceIbVmidZero');Fails=$true}
  @{n='sdma-copy-no-vm-flush';s='driver\shim\test\run_sdma_copy.ps1';a=@('-Kits',$Kits,'-OmitVmFlush');Fails=$true}
  @{n='sdma-faults';s='driver\shim\test\run_sdma_faults.ps1';a=@('-Kits',$Kits)}
  @{n='sdma-faults-early-stop-return';s='driver\shim\test\run_sdma_faults.ps1';a=@('-Kits',$Kits,'-EarlyStopReturn');Fails=$true}
  @{n='smu-mailbox';s='driver\shim\test\run_smu.ps1';a=@('-Root',$Workspace)}
  @{n='board-sequence';s='driver\shim\test\run_board_sequence.ps1';a=@('-Root',$Workspace)}
  @{n='board-sequence-changed-point';s='driver\shim\test\run_board_sequence.ps1';a=@('-Root',$Workspace,'-Mutation','gpu-point');Fails=$true;Step='compiled policy values'}
  @{n='smu-native-board-admission';s='driver\shim\test\run_smu_native.ps1';a=@('-Root',$Workspace,'-Mutation','board-admission');Fails=$true}
  # The clock escape's two gates (BD-062): the token in front of the write, and the published reading the open
  # READ rests on. Each mutation removes one of them, and the suite must fail by a check; a mutation that nobody
  # runs is not a control, so both are listed here and not only in the runner.
  @{n='smu-native-clock-write-privilege';s='driver\shim\test\run_smu_native.ps1';a=@('-Root',$Workspace,'-Mutation','clock-write-privilege');Fails=$true}
  @{n='smu-native-clock-read-snapshot';s='driver\shim\test\run_smu_native.ps1';a=@('-Root',$Workspace,'-Mutation','clock-read-snapshot');Fails=$true}
  @{n='hwmon';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits)}
  @{n='hwmon-board-port';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','board-port');Fails=$true}
  @{n='hwmon-board-admission';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','board-admission');Fails=$true}
  # The case fan's load feed-forward (rule 10 of driver\shim\include\bc250_fan.h): the first negative controls of
  # the fan suite, because this is the rule that writes 255 to the chip by itself. Each -Mutation changes one line
  # of a copy of the file under test and the suite must then fail by a check.
  @{n='hwmon-no-boost-raise';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','no-boost-raise');Fails=$true}
  @{n='hwmon-boost-held-back';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','boost-held-back');Fails=$true}
  @{n='hwmon-quiet-boosts';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','quiet-boosts');Fails=$true}
  @{n='hwmon-quiet-raised-by-lease';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','quiet-raised-by-lease');Fails=$true}
  @{n='hwmon-step-pays-all';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','step-pays-all');Fails=$true}
  @{n='hwmon-telemetry-always';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','telemetry-always');Fails=$true}
  @{n='hwmon-boost-claims-fixed';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','boost-claims-fixed');Fails=$true}
  @{n='hwmon-rise-outlives-doubt';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','rise-outlives-doubt');Fails=$true}
  # The restore debt (bc250_fan.h): the next start gives back a fan that a stop could not give back.
  @{n='hwmon-debt-dropped';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','debt-dropped');Fails=$true}
  @{n='hwmon-debt-chip-unread';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','debt-chip-unread');Fails=$true}
  @{n='hwmon-debt-settle-gated';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','debt-settle-gated');Fails=$true}
  @{n='hwmon-read-once';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','read-once');Fails=$true}
  @{n='hwmon-read-never-refused';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','read-never-refused');Fails=$true}
  @{n='hwmon-blind-rest-mode';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','blind-rest-mode');Fails=$true}
  @{n='hwmon-store-in-place';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','store-in-place');Fails=$true}
  @{n='hwmon-store-not-undone';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','store-not-undone');Fails=$true}
  @{n='hwmon-store-after-apply';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','store-after-apply');Fails=$true}
@{n='hwmon-store-unread';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','store-unread');Fails=$true}
@{n='hwmon-store-undone-always';s='driver\shim\test\run_hwmon.ps1';a=@('-Kits',$Kits,'-Mutation','store-undone-always');Fails=$true}
  @{n='smu-metrics';s='driver\shim\test\run_smu_metrics.ps1';a=@('-Kits',$Kits)}
  @{n='telemetry-escape';s='driver\kmd\test\run_telemetry_escape.ps1';a=@('-Root',$Workspace)}
  @{n='display-lifecycle';s='driver\kmd\test\run_display_lifecycle.ps1';a=@('-Root',$Workspace)}
  @{n='display-lifecycle-mutations';s='driver\kmd\test\run_display_lifecycle.ps1';a=@('-Root',$Workspace,'-Mutation','all')}
  @{n='contract-caps';s='driver\contract\test\run.ps1';a=@('-Kits',$Kits,'-Mesa',"$Workspace\ref\mesa")}
  @{n='nagi-telemetry';s='driver\contract\test\run_nagi_telemetry.ps1';a=@('-Root',$Workspace,'-Kits',$Kits)}
  # Volume identity (GPT and MBR): pure parser, record bytes and Windows volume round trip.
  @{n='volume-identity';s='driver\common\test\run.ps1';a=@('-Mingw',"$Workspace\toolchain\llvm-mingw-20261020-ucrt-x86_64\bin")}
  # The record pair test: every producer of a shared-surface record against every consumer, both architectures.
  @{n='record-pairs-x64';s='driver\contract\test\run_record_pairs.ps1';a=@('-Root',$Workspace,'-Arch','x64')}
  @{n='record-pairs-x86';s='driver\contract\test\run_record_pairs.ps1';a=@('-Root',$Workspace,'-Arch','x86')}
  # The generative gate of the same records (RapidCheck): the rules of the record layout as properties over
  # generated surfaces. The matrix above finds what the author of the matrix listed; a property finds the case
  # nobody listed, and shrinks it. The seed is fixed in the runner, so a failure in this log is reproducible.
  @{n='record-properties-x64';s='driver\contract\test\run_record_properties.ps1';a=@('-Root',$Workspace,'-Arch','x64')}
  @{n='record-properties-x86';s='driver\contract\test\run_record_properties.ps1';a=@('-Root',$Workspace,'-Arch','x86')}
  @{n='record-properties-controls';s='driver\contract\test\run_record_properties.ps1';a=@('-Root',$Workspace,'-Mutation','all')}
 )
 # Every runner is in this file, and every runner tests the tree it lives in: one that took its sources from
 # -Root\bc250-win tested the main checkout from any worktree, which is how three suites rotted unseen.
 # It declares no inputs, so the cache never answers for it: it reads the test files of the whole tree through git.
 Check 'host-suite-coverage' {
  # A script without its comments: a name in a comment runs nothing.
  $code={param($path)
   $tokens=$null; $text=Get-Content -LiteralPath $path -Raw
   $null=[Management.Automation.Language.Parser]::ParseInput($text,[ref]$tokens,[ref]$null)
   foreach($c in @($tokens | Where-Object Kind -eq Comment | Sort-Object { -$_.Extent.StartOffset })) { $text=$text.Remove($c.Extent.StartOffset,$c.Extent.Text.Length) }
   $text}
  $self=& $code $PSCommandPath
  $tree=(Resolve-Path -LiteralPath $repo).Path
  $runners=@(Get-ChildItem "$tree\driver\*\test\run*.ps1" | ForEach-Object { [IO.Path]::GetRelativePath($tree,$_.FullName) })
  $missing=@($runners | Where-Object { !$self.Contains($_) })
  $foreign=@($runners | Where-Object { (Get-Content -LiteralPath (Join-Path $tree $_) -Raw) -match 'bc250-win' })
  if($missing){throw "not in tools\quality\quick.ps1: $($missing -join ', ')"}
  if($foreign){throw "take their sources from -Root\bc250-win instead of their own tree: $($foreign -join ', ')"}
  # The host test runners of tools\build (G1, 2026-11-25: twelve of them were referenced by nothing). Each one is named
  # by this file, by another tools\build script or by a release manifest, or it is in tools\quality\host-runner-allow.json
  # with an owner and a reason. An entry for a runner that is referenced, or that is gone, is stale and fails too.
  $builds=@(Get-ChildItem "$tree\tools\build\*.ps1")
  $buildText=@{}; foreach($b in $builds){ $buildText[$b.Name]=& $code $b.FullName }
  $manifests=(@(Get-ChildItem "$tree\tools\release\*.json") | ForEach-Object { Get-Content -LiteralPath $_.FullName -Raw }) -join "`n"
  $allow=@((Get-Content -LiteralPath "$tree\tools\quality\host-runner-allow.json" -Raw | ConvertFrom-Json).runners)
  $bad=@($allow | Where-Object { !$_.runner -or !$_.owner -or !$_.reason -or !(Test-Path -LiteralPath "$tree\tools\build\$($_.runner)") } | ForEach-Object { "$($_.runner)" })
  $orphans=@(); $stale=@()
  foreach($r in @($builds | Where-Object { $_.Name -like 'test-*.ps1' })) {
   $used=$self.Contains($r.Name) -or $manifests.Contains($r.BaseName) -or
     [bool]@($builds | Where-Object { $_.Name -ne $r.Name -and $buildText[$_.Name].Contains($r.BaseName) }).Count
   $listed=[bool]@($allow | Where-Object { $_.runner -eq $r.Name }).Count
   if(!$used -and !$listed){$orphans+=$r.Name}
   if($used -and $listed){$stale+=$r.Name}
  }
  if($orphans){throw "tools\build runners that nothing runs (gate them, or list them in host-runner-allow.json with an owner): $($orphans -join ', ')"}
  # The same rule for the unittest files: a row runs the directory and the pattern of each one, or this file or a runner
  # starts it by its path. The tests under experiments\ belong to the record of their experiment. A test script without
  # unittest is outside this rule: the tool that it belongs to runs it, or its README says which inputs it needs.
  # The rule reads two forms of the command: one directory with an optional quoted pattern, and the loop of
  # tool-python-suites. Any other form fails, because the rule cannot tell which files it runs. The backslash before the
  # blank keeps these expressions from finding themselves.
  $single=[regex]::Matches($self,'-m unittest\ discover -s "\$repo[\\/]([^"$]+)"(?: -p ([''"])([^''"$]+)\2)?(?=\s*[;}])')
  $loops=[regex]::Matches($self,'foreach\(\$suite in ([^)]+)\) \{\s*& python -B -m unittest\ discover -s "\$repo\\\$suite"; if\(\$LASTEXITCODE -ne 0\)\{throw')
  $commands=[regex]::Matches($self,'unittest\ discover').Count
  if($commands -ne $single.Count+$loops.Count){throw "$($commands-$single.Count-$loops.Count) commands that discover Python tests have a form that this rule does not read"}
  $reach=@($single | ForEach-Object { @{Dir=$_.Groups[1].Value.Replace('\','/');Pattern=if($_.Groups[3].Success){$_.Groups[3].Value}else{'test*.py'}} })
  $reach+=@($loops | ForEach-Object { [regex]::Matches($_.Groups[1].Value,"'([^']+)'") } | ForEach-Object { @{Dir=$_.Groups[1].Value.Replace('\','/');Pattern='test*.py'} })
  $started=@([regex]::Matches(((@($self)+@($runners | ForEach-Object { & $code (Join-Path $tree $_) })) -join "`n").Replace('\','/'),'& \S*python\S*(?: -\w+)* "[^"\n]*?/((?:driver|tools|compute)/[^"\n]+\.py)"') | ForEach-Object { $_.Groups[1].Value })
  $tests=@(git -C $tree ls-files 'test_*.py' '**/test_*.py' | Where-Object { $_ -notmatch '^(evidence|experiments)/' -and (Get-Content -LiteralPath "$tree\$_" -Raw) -match '(?m)^\s*(import|from) unittest' })
  $unrun=@($tests | Where-Object {
   $dir=$_ -replace '/[^/]+$',''; $leaf=$_ -replace '^.*/',''
   !@($reach | Where-Object { $_.Dir -eq $dir -and $leaf -like $_.Pattern }).Count -and $started -cnotcontains $_ })
  if(!$tests){throw 'git lists no Python test: the rule for them cannot decide'}
  if($unrun){throw "Python tests that no row runs (tool-python-suites): $($unrun -join ', ')"}
  if($stale -or $bad){throw "host-runner-allow.json entries that are referenced, gone or without an owner and a reason: $(($stale+$bad) -join ', ')"}
  "$($runners.Count) runners, all gated, all self-located; $(@($builds | Where-Object { $_.Name -like 'test-*.ps1' }).Count) tools\build runners, $($allow.Count) allowed unreferenced; $($tests.Count) unittest files, all run"
 }
 foreach($suite in $suites) {
  $gateJobs+=@{name=$suite.n;runner=$suite.s;arguments=@($suite.a);fails=[bool]$suite.Fails;step=$suite.Step}
 }
 $variables=@{}
 foreach($name in @('repo','Workspace','Out','Kits','Profile','icd','radvBuild','umdSource','umdBuild','routerHosted','firmware')) {
  $variables[$name]=(Get-Variable -Name $name).Value
 }
 $vs=& "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe" -latest -products * -property installationPath
 if(!$vs){throw 'Visual Studio not found'}
 # Host scripts select the newest MSVC directory; the cache hashes that exact tree too.
 $compiler=(Get-ChildItem "$vs/VC/Tools/MSVC" -Directory | Sort-Object Name | Select-Object -Last 1).FullName
 $planPath=Join-Path $Out 'plan.json'
 @{variables=$variables;context=$context;compiler=$compiler;jobs=$gateJobs;skips=$results} |
   ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $planPath -Encoding utf8
 if($PlanOnly){return}
 Write-Host "quick.ps1: $gateJobCount gates at once (from $($gateJobs0.source))"
 $argsGate=@('-B',"$repo/tools/quality/gate_cache.py",'--plan',$planPath,'--jobs',$gateJobCount)
 if($NoCache){$argsGate+='--no-cache'}
 & python @argsGate
 exit $LASTEXITCODE
} catch {
 @{status='FAIL';profile=$Profile;kits=$Kits;context=$context;seconds=$clock.Elapsed.TotalSeconds;checks=$results;error=$_.Exception.Message} | ConvertTo-Json -Depth 5 | Set-Content "$Out\result.json"
 Write-Error $_
 exit 1
}
