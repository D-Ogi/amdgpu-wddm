# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#Requires -Version 7.0
# The one-command build of a release set: every component build of the release recipe, from the commits that the
# pins of the release name, after the gates, in parallel within the disk budget of this workspace, with the host
# tests of each line, and the release-sources.json rows of what it built.
#
#   pwsh -File tools\release\build-release-set.ps1 -Pins tools\release\pins\<version>.json -Out <dir under BC250_ROOT>
#        [-Root <BC250_ROOT>] [-Sources <release-sources.json>] [-Only <id or pattern>[,...]] [-Plan]
#        [-AllowUnpushed] [-MaxParallel <n>] [-Jobs <n>] [-Work <dir>] [-Tool name=path[,...]]
#        [-PackageCache <dir>] [-SizeGuard <size-guard.py>] [-GuardMaxAge <s>] [-BuildTimeout <s>] [-KeepGoing]
#        [-Keep] [-Compare <release-sources.json>] [-MergeInto <release-sources.json>] [-Register]
#        [-LedgerDebtReason <text>]
#
# The pins hold what one release chooses: its version and its commits. release_recipe.py composes the manifest from
# them and from the one recipe (release-recipe.json), one time, when this run owns -Out: <Out>\release-manifest.json.
# Every later step reads that file. <Out>\release-manifest-receipt.json holds the SHA-256 of the three.
# The manifest (release-manifest.schema.json) has one row per component build:
# the repository and commit, the recipe of this repository and its arguments, the flavour, the architecture, the
# compiler, and the files the build makes with the package paths they ship as. build_release_set.py reads it and plans.
#
# 1. Gates, before any build (build_release_set.py gates, then the size guard):
#    commits      every commit (build, recipe, pinned input, mapped submodule) is in a checkout, and each path that
#                 an input takes is in its commit;
#    published    a remote-tracking branch of the repository's URL holds it: the D-Ogi fork of each line. A commit
#                 that is not pushed is refused, unless -AllowUnpushed (a local dry run: a warning in the report);
#    attribution  no commit from the base (the commit the previous release pinned) to the pinned commit names an AI
#                 agent or model as author, committer, co-author or in its message;
#    compiler     each row names its compiler, the recipe's command line names it too where the recipe takes
#                 -Compiler, and the compiler policy allows it (clang-cl for user mode, msvc with a reason);
#    state-history  for each row that builds the state worker (driver/state/installer-build.ps1), the state catalog
#                 of every published tester tag with a version below this one is in driver/state/history at
#                 the row's commit, and each history file is named by its catalog identity
#                 (tools/state/check_history.py): else the worker moves the removal record of that release aside;
#    size         the size guard (scratch\cleanup-250\size-guard.py) says the workspace is under its warning lines.
#    ledger       the work ledger (scratch\ledger\ledger.py, or -LedgerTool; an absent tool is a FAIL, never a
#                 skipped gate) has no open or deferred work that
#                 serves this release. -LedgerDebtReason <text> records a known debt: the gate is DEBT, not FAIL, with
#                 each error line and the reason, and the report keeps the reason (ledger_debt_reason). A release
#                 candidate needs it while later work of the same release is open. -Package checks the ledger again
#                 and needs its own -LedgerDebtReason (LedgerGate.psm1, BD-334).
#    host         a warning only: the compiler processes of other builds that run on this PC at the start.
# 2. Builds, in parallel: at most -MaxParallel slots at once (a row may take several), each build with
#    {jobs} = slots x (logical processors / -MaxParallel), unless -Jobs gives the jobs of one slot. A build starts only
#    when its peak disk use (disk_peak_gb of the row) still fits under the size guard's warning lines, counted from the
#    guard's last measurement plus the reservations of the builds that run (BuildTree.psm1 makes the trees: a work
#    tree of the commit with its submodules from the checkout, a clone, or one read-only work tree that every row of
#    one repository and commit shares, which must still be clean when the build ends). Each build runs in its own
#    process (this script with -Job), under <Work>\<row id> (short, for the deep paths of Mesa), with its own TEMP.
#    When it ends, its outputs and their PDBs go to <Out>\artifacts\<flavour>\<row id>\ (build_release_set.py collect) and
#    its tree goes at once; its logs stay in <Out>\logs\<row id>\. A failed build fails the release set; no new build starts
#    after it unless -KeepGoing, and a build that needs its outputs does not start at all.
# 3. Host tests: the 'tests' of a row run on the build's own output before the trim, and the numbers of each test's
#    summary lines go into the report.
# 4. Rows: <Out>\release-sources.rows.json holds a release-sources.json row for every output (SHA-256, size, source,
#    built_from with the recipe commit, arguments and inputs) and, beside them, the PDB of each image. -Compare holds
#    them against a registered release-sources.json (the same bytes where the row claims a deterministic build, or the
#    same image without its signature); -MergeInto writes <Out>\release-sources.json, a copy of that file with these
#    rows in place of the old ones, for build-release.ps1 (with -BuildRecords <Out>\artifacts: each build's
#    recipe.json is kept beside its outputs). <Out>\release-report.json holds every gate, build, test and time.
#    -Register writes the rows into tools\release\release-sources.json of this tree and rebinds each D3D11 deployment
#    record (amdgpu_wddm_d3d11.config) whose engine or ICD changed to their new SHA-256 (<Out>\configs, the receipt
#    <Out>\register-receipt.json). The capability words of a record are not measured again. Commit and push the file.
#    Before it writes anything it runs the flavour gate on the source pins of both flavours, on a merged copy of the
#    file it would write (<Out>\register-preview-sources.json): a declaration that the new pins no longer match
#    refuses the registration here, not in the package round (BD-565).
# 5. Packages, a second run on the registered set:
#      pwsh -File tools\release\build-release-set.ps1 -Package -From <Out> -UmdSource <dir> -UmdBuild <dir>
#           [-RadvSource <dir>] [-RadvBuild <dir>] [-Flavours release,lab] [-EfiKitDir <dir>] [-LedgerDebtReason <text>]
#           [-NoHardwareSmoke <reason>] [-Parallel] [-SetAside <round name>]
#    Before the first step, it names in one message every output of an earlier round that a step would refuse
#    (setup, package, submission CAB, package worktrees; PackageRound.psm1). -SetAside <name> moves them into
#    <Out>\rounds\<name>\ instead, with the SHA-256 of each file before and after in set-aside.json (BD-272).
#    Then it asks the size guard, before the work ledger gate and every other step. It asks again before the setup
#    window and the package of each flavour; an answer stays good for 10 minutes (BD-382).
#    After the ledger gate, and still before any flavour step, it runs the checks that build-release.ps1 used to
#    meet minutes into a step, and names every failure of all of them in one message (BD-603,
#    ReleasePreflight.psm1): the release notes of this version, the marker guard, the flavour gate on the source
#    pins of each flavour, the both-lines gate of each flavour, and the PE image identity of an -EfiKitDir stage
#    against the file that the efi-stage row pins.
#    The tree must be clean and pushed, and its release-sources.json must hold every row of <Out> unchanged. For each
#    flavour it builds the setup window, sets the router inputs of the quality gates and runs build-release.ps1 with
#    -BuildRecords <Out>\artifacts (the release flavour also writes the submission CAB). <Out>\package\<flavour> holds
#    each package and its zip, and <Out>\package-report.json their SHA-256. Then the host dry run of the installer
#    (test-dryrun.ps1) on each package and the BD-167 byte check of the Mesa DLLs of both (flavour_bytes.py).
#    -Parallel builds the flavours at the same time. Each flavour runs in its own process (the package steps set
#    process-wide variables such as TEMP) and in its own detached worktree of the same commit, <Out>\package-wt-<flavour>
#    (the setup window build writes intermediate files into the tree). Each process writes
#    <Out>\package-report-<flavour>.json and <Out>\logs\package-<flavour>.out; this process merges the reports, runs
#    the byte check and removes the worktrees.
# 6. A notes-only repack, when the notes change after the packages are built and gated:
#      pwsh -File tools\release\build-release-set.ps1 -RepackNotes -From <Out> [-Flavours release,lab]
#    For each flavour, repack-notes.ps1 makes <Out>\package-notes\<flavour> from <Out>\package\<flavour> with the
#    committed notes of this tree: every file but the notes and manifest.json byte for byte, manifest.json changed in
#    the notes values only, the zip and the single exe made again. Then the flavour gate and the installer dry run on
#    the new package. <Out>\repack-report.json holds the new zip and exe hashes (BD-265). The repack signs the new
#    single exe and, for the release flavour, writes and signs nagi-update.json over the new zip (BD-294).
#
# -Plan prints the gates, the builds with their expanded command lines, outputs, tests and disk budget, and builds
# nothing. The default reuses verified rows in -Out and selects changed rows and their consumers. Repeat the same
# command after a failure. -Rebuild explicitly selects all rows. See docs/build-playbook.md for the procedure.
# -Only rebuilds the rows it names (ids or wildcards); a row it does not name keeps the artifact of the last
# run in -Out, when that run built it from the same manifest row, and the rows cover both. A row whose manifest entry
# differs only in its recipe commit keeps its artifact when the recipe's directory is the same at both commits (git
# diff); its rows keep the commit that built it. A run that ends before a build starts (a failed gate, a build that
# did not start) keeps the earlier builds of every row in release-report.json, so the next run still finds them.
# -KeepFrom <earlier -Out> imports the ok builds of that directory for the rows that -Only does not name and -Out has
# no build of: the same rule, a SHA-256 check of every file at the source, a copy into <Out>\artifacts and the same
# check on the copy, before any build starts (BD-244). -KeepFrom without -Only builds only what changed: each row
# that an earlier build in -Out or -KeepFrom stands for (the rule above) is kept or imported, and every other row is
# built, together with each row that takes a payload of a row that is built. Give the set directory of the release
# before (for example scratch\t37\release\set): a release that moves two rows then builds two rows, not all of them.
# Exit 0 when every gate passes and every build ends well (with -Compare: and every output that claims a deterministic
# build matches); 1 otherwise.
[CmdletBinding(DefaultParameterSetName = 'Set')]
param(
    [Parameter(ParameterSetName = 'Set', Mandatory)][string]$Pins,
    [Parameter(ParameterSetName = 'Set', Mandatory)][string]$Out,
    [Parameter(ParameterSetName = 'Set')]
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { Split-Path (Split-Path (Split-Path $PSScriptRoot)) }),
    # A release-sources.json for the {payload:} inputs that no row of this release set builds.
    [Parameter(ParameterSetName = 'Set')][string]$Sources,
    [Parameter(ParameterSetName = 'Set')][string[]]$Only,
    # Restrict a development build to one flavour ('all' builds both flavours; -Register and -Package require 'all').
    [Parameter(ParameterSetName = 'Set')][ValidateSet('all', 'release', 'lab')][string]$Flavour = 'all',
    # Strictly offline opt-in compiler cache (sccache/ccache via BC250_SCCACHE) for clang-cl Meson recipes.
    [Parameter(ParameterSetName = 'Set')][switch]$CompilerCache,
    # Automatic reuse is the default. Force all rows only for a clean comparison or build diagnosis.
    [Parameter(ParameterSetName = 'Set')][switch]$Rebuild,
    [Parameter(ParameterSetName = 'Set')][switch]$Plan,
    [Parameter(ParameterSetName = 'Set')][Parameter(ParameterSetName = 'Package')][switch]$AllowUnpushed,
    [Parameter(ParameterSetName = 'Set')][ValidateRange(1, 64)][int]$MaxParallel = 3,
    [Parameter(ParameterSetName = 'Set')][int]$Jobs = 0,
    # The recipe that the pins belong to. They name its digest, so another recipe is refused. For the host tests.
    [Parameter(ParameterSetName = 'Set')][string]$Recipe = (Join-Path $PSScriptRoot 'release-recipe.json'),
    [Parameter(ParameterSetName = 'Set')][string]$Work,
    [Parameter(ParameterSetName = 'Set')][string[]]$Tool,
    [Parameter(ParameterSetName = 'Set')][string]$ContextInputs = (Join-Path $PSScriptRoot 'build-context-inputs.json'),
    [Parameter(ParameterSetName = 'Set')][string]$PackageCache,
    [Parameter(ParameterSetName = 'Set')][string]$SizeGuard,
    # The work ledger tool of the workspace. An absent tool fails the ledger gate; it never skips it.
    [Parameter(ParameterSetName = 'Set')][Parameter(ParameterSetName = 'Package')][string]$LedgerTool,
    # A size guard record younger than this many seconds is used as it is; an older one is measured again.
    [Parameter(ParameterSetName = 'Set')][int]$GuardMaxAge = 600,
    [Parameter(ParameterSetName = 'Set')][int]$BuildTimeout = 7200,
    [Parameter(ParameterSetName = 'Set')][switch]$KeepGoing,
    [Parameter(ParameterSetName = 'Set')][switch]$Keep,
    # With -Only: an earlier -Out (another round) whose ok builds may stand for the rows that -Only does not name, when
    # -Out has no build of them. They are copied into -Out after a SHA-256 check (see "-KeepFrom" below).
    [Parameter(ParameterSetName = 'Set')][string]$KeepFrom,
    [Parameter(ParameterSetName = 'Set')][string]$Compare,
    [Parameter(ParameterSetName = 'Set')][string]$MergeInto,
    # After the rows: write them into this tree's tools\release\release-sources.json and rebind the D3D11 records.
    [Parameter(ParameterSetName = 'Set')][switch]$Register,
    # One build of a release set, in its own process: the orchestrator below starts this script with the job's file.
    [Parameter(ParameterSetName = 'Job', Mandatory)][string]$Job,
    # The packages of a built and registered release set (see "5. Packages" above).
    [Parameter(ParameterSetName = 'Package', Mandatory)][switch]$Package,
    [Parameter(ParameterSetName = 'Package', Mandatory)][Parameter(ParameterSetName = 'Repack', Mandatory)][string]$From,
    [Parameter(ParameterSetName = 'Package')][Parameter(ParameterSetName = 'Repack')][string[]]$Flavours = @('release', 'lab'),
    # A notes-only repack of the packages of -From (BD-265, repack-notes.ps1): the notes of this tree's
    # docs\testing\release-notes, every other file byte for byte, then the flavour gate and the installer dry run.
    [Parameter(ParameterSetName = 'Repack', Mandatory)][switch]$RepackNotes,
    # The user-mode driver tree that the release gates of build-release.ps1 (and KMD quality gates) read (BC250_UMD_SOURCE, BC250_UMD_BUILD).
    [Parameter(ParameterSetName = 'Package', Mandatory)][Parameter(ParameterSetName = 'Set')][string]$UmdSource,
    [Parameter(ParameterSetName = 'Package', Mandatory)][Parameter(ParameterSetName = 'Set')][string]$UmdBuild,
    # The RADV tree that the RADV gates of the quality suite read (BC250_RADV_SOURCE, BC250_RADV_BUILD): the Mesa
    # fork at the commit of this release's desktop row, and that row's configured build. Absent: the trees that the
    # packed set recorded, which are there only when the set kept its row trees (-Keep).
    [Parameter(ParameterSetName = 'Package')][Parameter(ParameterSetName = 'Set')][string]$RadvSource,
    [Parameter(ParameterSetName = 'Package')][Parameter(ParameterSetName = 'Set')][string]$RadvBuild,
    # The folder of the PFX, its password file and the test certificate that -RepackNotes signs with (BD-294);
    # default <PackageRoot>\secrets\release, as build-release.ps1 reads them. A host test gives a folder of its own.
    [Parameter(ParameterSetName = 'Repack')][string]$SigningSecrets,
    # Unlanded ledger work this release carries on purpose (build-release.ps1 -AllowLedgerDebt).
    [Parameter(ParameterSetName = 'Set')][Parameter(ParameterSetName = 'Package')][string]$LedgerDebtReason = '',
    [Parameter(ParameterSetName = 'Package')][string]$NoHardwareSmoke = '',
    [Parameter(ParameterSetName = 'Package')][Parameter(ParameterSetName = 'Repack')][string]$PackageRoot = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { Split-Path (Split-Path (Split-Path $PSScriptRoot)) }),
    [Parameter(ParameterSetName = 'Package')][string]$PackageGuard,
    # Build the flavours at the same time, each in its own process and worktree (see "5. Packages" above).
    [Parameter(ParameterSetName = 'Package')][switch]$Parallel,
    # Move the outputs of an earlier package round in -From into <From>\rounds\<name>\ (SHA-256 checked) instead of
    # refusing them (BD-272, PackageRound.psm1).
    [Parameter(ParameterSetName = 'Package')][string]$SetAside,
    # Optional signed Nagi EFI + CKS kit folder (package-efi-kit.ps1 output) forwarded to build-release.ps1 -EfiKitDir.
    [Parameter(ParameterSetName = 'Package')][string]$EfiKitDir = '',
    # The package report; <From>\package-report.json by default. A -Parallel run gives each flavour its own. Not named
    # -Report: PowerShell variable names ignore case, and the release set path uses a $report table.
    [Parameter(ParameterSetName = 'Package')][string]$FlavourReport
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path (Split-Path $PSScriptRoot)
$buildReleaseSet = Join-Path $PSScriptRoot 'build_release_set.py'
$shell = (Get-Process -Id $PID).Path
Import-Module (Join-Path $PSScriptRoot 'BuildTree.psm1') -Force

function Get-Utc { [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ') }

# Write-Json: a killed scheduler leaves either the preceding receipt or the complete new one, and a reader that holds
# the receipt open only delays the move for a short bound (BD-345).
Import-Module (Join-Path $PSScriptRoot 'JsonReceipt.psm1') -Force

function Read-Json([string]$Path) { Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json -AsHashtable }

function Test-ExactProcess([int]$ProcessId, [long]$StartTicks) {
    if ($ProcessId -le 0 -or $StartTicks -le 0) { throw 'Invalid process identity in the build receipt.' }
    $process = Get-Process -Id $ProcessId -ErrorAction SilentlyContinue
    if (-not $process) { return $false }
    try { return $process.StartTime.ToUniversalTime().Ticks -eq $StartTicks }
    catch {
        # The process can exit between lookup and reading its creation time.
        if (-not (Get-Process -Id $ProcessId -ErrorAction SilentlyContinue)) { return $false }
        throw "Cannot verify process $ProcessId creation time; refusing to reuse the output directory."
    }
}

function Stop-SetWorker($Process, [string]$Id) {
    if ($Process.HasExited) { return $true }
    # A failed process-tree stop must not become an unbounded wait or permission to remove live build trees.
    try {
        $stopText = @(& taskkill.exe /PID $Process.Id /T /F 2>&1 | ForEach-Object { [string]$_ })
        $stopCode = $LASTEXITCODE
        Write-Host "worker stop $Id (PID $($Process.Id)): taskkill exit $stopCode; $($stopText -join ' ')"
        if (-not $Process.WaitForExit(10000)) {
            Write-Host "worker stop $Id not confirmed; keep its receipt and work trees for recovery."
            return $false
        }
        return $true
    } catch {
        Write-Host "worker stop $Id not confirmed: $($_.Exception.Message)"
        return $false
    }
}

function Assert-NoPreviousWorker([string]$OutputDirectory) {
    $previous = Join-Path $OutputDirectory 'release-report.json'
    if (-not (Test-Path -LiteralPath $previous)) { return }
    $receipt = Read-Json $previous
    $prefix = [IO.Path]::GetFullPath($OutputDirectory).TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    foreach ($row in @($receipt.builds)) {
        if ($row.status -notin 'running', 'interrupted') { continue }
        if (-not $row.log_dir) { throw "Previous row $($row.id) has no attempt log path; inspect its receipt before retrying." }
        $logPath = [IO.Path]::GetFullPath([string]$row.log_dir)
        if (-not $logPath.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Previous row $($row.id) has a log path outside this output directory; inspect its receipt before retrying."
        }
        $workerFile = Join-Path $logPath 'worker.json'
        # A worker that has not registered yet must check that its parent is still alive before doing any work.
        if (-not (Test-Path -LiteralPath $workerFile)) {
            if ($receipt.worker_guard_schema -ne 1) {
                throw "Previous row $($row.id) has a legacy running receipt without worker identity. Inspect and stop any workers of that old attempt before repairing its receipt; automatic retry cannot prove that its outputs are idle."
            }
            continue
        }
        $worker = Read-Json $workerFile
        if (Test-ExactProcess $worker.pid $worker.start_ticks) {
            throw "Previous worker for $($row.id) is still running (PID $($worker.pid), receipt $workerFile). Wait for it to finish or stop that exact worker and its child processes, then repeat the command. The plan and outputs have not been replaced."
        }
    }
}

# The bytes of every file under a directory, links not followed. A file that goes during the walk counts as gone.
function Get-TreeBytes([string]$Dir) {
    if (-not $Dir -or -not (Test-Path -LiteralPath $Dir)) { return [long]0 }
    $options = [IO.EnumerationOptions]::new()
    $options.RecurseSubdirectories = $true
    $options.IgnoreInaccessible = $true
    $options.AttributesToSkip = [IO.FileAttributes]::ReparsePoint
    $sum = [long]0
    try {
        foreach ($f in [IO.DirectoryInfo]::new($Dir).EnumerateFiles('*', $options)) { try { $sum += $f.Length } catch { } }
    } catch { }
    return $sum
}

# The placeholder map of one build (BuildTree.psm1 Expand-Arg): its directories, the version and the jobs.
function New-ArgMap($Build, [string]$SetRoot, [string]$ReleaseVersion, $InputMap) {
    return @{ src = $Build.dirs.src; out = $Build.dirs.out; tmp = $Build.dirs.tmp; root = $SetRoot
        inputs = $InputMap; version = $(if ($Build.version) { $Build.version } else { $ReleaseVersion })
        flavour = $Build.flavour; jobs = $Build.jobs; recipe = $Build.dirs.recipe; testout = $Build.dirs.tests }
}

# A test of a row (the 'tests' of the manifest), on the build's own output. Returns the report entry.
function Invoke-HostTest($Context, $Test, [hashtable]$Map, [string]$RecipeTree, [string]$LogDir, [string]$Python) {
    $entry = [ordered]@{ name = $Test.name; status = $null; exit_code = $null; seconds = 0; log = $null; summary = [ordered]@{}; cases = 0; reason = $null }
    if ($Test.requires) {
        $need = Expand-Arg $Context $Test.requires $Map
        if (-not [IO.Path]::IsPathRooted($need)) { $need = Join-Path $Map.src $need }
        if (-not (Test-Path -LiteralPath $need)) {
            $entry.status = 'skipped'; $entry.reason = "this tree has no $need"
            return $entry
        }
    }
    $run = Expand-Arg $Context $Test.run $Map
    if (-not [IO.Path]::IsPathRooted($run)) { $run = Join-Path $RecipeTree ($run -replace '/', '\') }
    $testArgs = @(foreach ($a in @($Test.args)) { if ($null -ne $a) { Expand-Arg $Context $a $Map } })
    $entry.log = Join-Path $LogDir "test-$($Test.name).log"
    $saved = @{}
    foreach ($k in @(($Test.env ?? @{}).Keys)) {
        $saved[$k] = [Environment]::GetEnvironmentVariable($k)
        $value = Expand-Arg $Context $Test.env[$k] $Map
        # A variable that names a place of the test's own output gets that directory: a program such as the DXVK
        # engine writes its log only into a directory that exists, and its test then failed on an empty log.
        if ($Test.env[$k] -like '{testout}*' -and $value) { New-Item -ItemType Directory -Force $value | Out-Null }
        [Environment]::SetEnvironmentVariable($k, $value)
    }
    $cwd = if ($Test.cwd) { Expand-Arg $Context $Test.cwd $Map } else { $Map.out }
    New-Item -ItemType Directory -Force $cwd | Out-Null
    $watch = [Diagnostics.Stopwatch]::StartNew()
    Push-Location -LiteralPath $cwd
    try {
        if ($run.EndsWith('.ps1')) { & $shell -NoProfile -File $run @testArgs *> $entry.log }
        elseif ($run.EndsWith('.py')) { & $Python $run @testArgs *> $entry.log }
        else { & $run @testArgs *> $entry.log }
        $entry.exit_code = $LASTEXITCODE
    } finally {
        Pop-Location
        foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) }
    }
    $entry.seconds = [int]$watch.Elapsed.TotalSeconds
    $lines = @(Get-Content -LiteralPath $entry.log -ErrorAction SilentlyContinue)
    if ($Test.summary) {
        $rx = [regex]::new($Test.summary)
        foreach ($line in $lines) {
            $m = $rx.Match($line)
            if (-not $m.Success) { continue }
            $entry.cases++
            foreach ($g in $m.Groups) {
                if ($g.Name -match '^\d+$' -or -not $g.Success) { continue }
                $n = 0L
                if ([long]::TryParse($g.Value, [ref]$n)) { $entry.summary[$g.Name] = ($entry.summary[$g.Name] ?? 0) + $n }
            }
        }
    }
    $passLine = if ($Test.pass) { @($lines | Where-Object { $_ -match $Test.pass }).Count -gt 0 } else { $true }
    $failures = if ($entry.summary.Contains('failures')) { $entry.summary.failures } else { 0 }
    $entry.status = if ($entry.exit_code -eq 0 -and $passLine -and $failures -eq 0) { 'pass' } else { 'fail' }
    if ($entry.status -eq 'fail') {
        $entry.reason = if ($entry.exit_code -ne 0) { "exit $($entry.exit_code)" } elseif (-not $passLine) { "no line matches $($Test.pass)" } else { "$failures failure(s)" }
    }
    return $entry
}

# ---------------------------------------------------------------------------------------------------------------
# One build, in its own process.
function Invoke-SetJob([string]$SpecPath) {
    $spec = Read-Json $SpecPath
    $b = $spec.build
    $d = $b.dirs
    $logDir = $spec.log_dir
    # Register before checking the parent. After parent-only death, a retry either sees this live worker or the
    # late worker observes its dead parent and refuses before touching worktrees, artifacts or recipe inputs.
    $self = Get-Process -Id $PID
    Write-Json (Join-Path $logDir 'worker.json') ([ordered]@{ pid = $PID
            start_ticks = $self.StartTime.ToUniversalTime().Ticks
            parent_pid = $spec.parent_pid; parent_start_ticks = $spec.parent_start_ticks })
    if (-not (Test-ExactProcess $spec.parent_pid $spec.parent_start_ticks)) {
        throw 'The scheduler that created this job is no longer running; this worker refuses to start.'
    }
    $result = [ordered]@{ id = $b.id; status = 'failed'; error = $null; exit_code = $null; started_utc = (Get-Utc)
        seconds = 0; build_seconds = 0; tests = @(); outputs = @(); records = @(); shared_clean = $null; command = $null }
    $ctx = New-BuildContext -Sources $spec.manifest -Root $spec.root -Repo $spec.repo -Tools $spec.tools -SourceOf $spec.payload -Lock $spec.lock
    $watch = [Diagnostics.Stopwatch]::StartNew()
    try {
        if (Test-Path -LiteralPath $d.work) { Remove-Item -LiteralPath $d.work -Recurse -Force }
        New-Item -ItemType Directory -Force $d.out, $d.tmp, $d.tests | Out-Null
        $env:BC250_ROOT = $spec.root
        # An old recipe runs its 32-bit host tests without this; Windows installer detection then asks for elevation
        # for an executable whose name contains "patch", and the build waits for a UAC prompt (rebuild-check.ps1).
        $env:__COMPAT_LAYER = 'RunAsInvoker'
        if ($spec.quality_cache) {
            $env:BC250_GATE_CACHE = $spec.quality_cache
            $env:BC250_GATE_NOCACHE = '0'
        } else {
            $env:BC250_GATE_NOCACHE = '1'
        }
        if ($spec.compiler_cache) {
            $env:BC250_SCCACHE = '1'
            if (-not $env:SCCACHE_DIR) { $env:SCCACHE_DIR = Join-Path $spec.root 'scratch\sccache' }
        }
        $env:PYTHONDONTWRITEBYTECODE = '1'
        $env:TEMP = $d.tmp; $env:TMP = $d.tmp
        # Each build gets its own copy of the shared Meson package cache. Two Meson runs that download the same
        # wrap into one cache at the same time race on the final rename, which Windows refuses when the file is
        # already there (zlib, two Mesa lines at once). A file this build fetched goes back into the shared cache.
        $ownCache = $null
        if ($spec.package_cache -and (Test-Path -LiteralPath $spec.package_cache)) {
            $ownCache = Join-Path $d.work 'pc'
            New-Item -ItemType Directory -Force $ownCache | Out-Null
            Get-ChildItem -LiteralPath $spec.package_cache -File | Where-Object { $_.Name -notlike 'tmp*' } |
                ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $ownCache }
            $env:MESON_PACKAGE_CACHE_DIR = $ownCache
        }
        if (-not $d.src_shared) { New-Tree $ctx $b.repo $b.commit $d.src -Clone:($b.tree -eq 'clone') }
        if ($d.recipe -ne $d.src -and -not $d.recipe_shared) { New-Tree $ctx $spec.recipe_repository $b.recipe_commit $d.recipe }
        $inputMap = Resolve-Inputs $ctx $b.inputs $d.inputs
        $map = New-ArgMap $b $spec.root $spec.version $inputMap
        $expanded = @(foreach ($a in @($b.args)) { Expand-Arg $ctx $a $map })
        $recipeFile = Join-Path $d.recipe ($b.recipe -replace '/', '\')
        $result.command = "$recipeFile $($expanded -join ' ')"
        "$(Get-Utc) build $($b.id): $($result.command)"
        $log = Join-Path $logDir 'build.log'
        $buildWatch = [Diagnostics.Stopwatch]::StartNew()
        if ($recipeFile.EndsWith('.py')) { & $spec.python $recipeFile @expanded *> $log } else { & $shell -NoProfile -File $recipeFile @expanded *> $log }
        $result.exit_code = $LASTEXITCODE
        $result.build_seconds = [int]$buildWatch.Elapsed.TotalSeconds
        "$(Get-Utc) recipe exit $($result.exit_code) after $($result.build_seconds) s"
        if ($result.exit_code -ne 0) { throw "the recipe exited with $($result.exit_code) (see $log)" }
        $tests = @()
        foreach ($t in @($b.tests)) {
            if ($null -eq $t) { continue }
            $entry = Invoke-HostTest $ctx $t $map $d.recipe $logDir $spec.python
            "$(Get-Utc) test $($t.name): $($entry.status)$(if ($entry.cases) { ", $($entry.cases) summary lines" })$(if ($entry.summary.Count) { ', ' + (($entry.summary.Keys | ForEach-Object { "$_=$($entry.summary[$_])" }) -join ' ') })$(if ($entry.reason) { " ($($entry.reason))" })"
            $tests += $entry
        }
        $result.tests = $tests
        $failedTests = @($tests | Where-Object { $_.status -eq 'fail' })
        if ($failedTests.Count) { throw "host test(s) $(($failedTests | ForEach-Object { $_.name }) -join ', ') failed (see $logDir)" }
        # A tree that several builds read must come out of each of them as it went in.
        $dirty = @()
        foreach ($tree in @(@($d.src, $d.src_shared), @($d.recipe, $d.recipe_shared))) {
            if (-not $tree[1]) { continue }
            $status = @(& git --no-optional-locks -C $tree[0] status --porcelain)
            if ($status.Count) { $dirty += "$($tree[0]): $($status[0])" }
        }
        $result.shared_clean = -not $dirty.Count
        if ($dirty.Count) { throw "the build changed a shared tree: $($dirty -join '; ')" }
        $collectSpec = Join-Path $logDir 'collect-job.json'
        Write-Json $collectSpec ([ordered]@{ out = $d.out; artifact = $b.artifact; outputs = $b.outputs; flavour = $b.flavour
                arch = $b.arch; args = $b.args; keep = @($b.keep | Where-Object { $_ }); log_dir = $logDir })
        & $spec.python $spec.build_release_set collect --job $collectSpec *> (Join-Path $logDir 'collect.log')
        $code = $LASTEXITCODE
        $collected = Read-Json (Join-Path $logDir 'collect.json')
        $result.outputs = $collected.outputs
        $result.records = $collected.records
        Get-Content -LiteralPath (Join-Path $logDir 'collect.log')
        if ($code -ne 0) { throw "collect: $(@($collected.errors) -join '; ')" }
        foreach ($path in $spec.payload.Keys) {
            if ((Get-FileHash -LiteralPath $spec.payload[$path] -Algorithm SHA256).Hash -ne $b.consumed_payload_sha256[$path]) {
                throw "payload $path changed while the build ran; repeat the command after its producer finishes"
            }
        }
        $result.status = 'ok'
    } catch {
        $result.error = $_.Exception.Message
        "$(Get-Utc) FAIL $($result.error)"
    } finally {
        if ($ownCache -and (Test-Path -LiteralPath $ownCache)) {
            foreach ($f in Get-ChildItem -LiteralPath $ownCache -File | Where-Object { $_.Name -notlike 'tmp*' }) {
                $dest = Join-Path $spec.package_cache $f.Name
                if (Test-Path -LiteralPath $dest) { continue }
                # A copy under a name of its own, then a rename that fails harmlessly if another build was first.
                $part = "$dest.$PID.part"
                try { Copy-Item -LiteralPath $f.FullName -Destination $part; Move-Item -LiteralPath $part -Destination $dest }
                catch { Remove-Item -LiteralPath $part -Force -ErrorAction SilentlyContinue }
            }
        }
        # The tree goes at once, and the build's directory with it: what the release set keeps is in the artifact folder.
        try { $null = Remove-Trees $ctx } catch { "$(Get-Utc) trees: $($_.Exception.Message)" }
        if (-not $spec.keep) { Remove-Item -LiteralPath $d.work -Recurse -Force -ErrorAction SilentlyContinue }
        $result.seconds = [int]$watch.Elapsed.TotalSeconds
        Write-Json (Join-Path $logDir 'result.json') $result
    }
    $script:jobExit = $(if ($result.status -eq 'ok') { 0 } else { 1 })
}

if ($PSCmdlet.ParameterSetName -eq 'Job') {
    # The job's lines go to its job.log (this process's output); its result is result.json and the exit code.
    $script:jobExit = 1
    Invoke-SetJob $Job | Out-Host
    exit $script:jobExit
}

if ($PSCmdlet.ParameterSetName -eq 'Repack') {
    # 6. A notes-only repack (BD-265). The notes must be committed: the repack takes them from this tree, and a
    # published package names a commit for each of its texts.
    $From = [IO.Path]::GetFullPath($From)
    $python = (Get-Command python -CommandType Application | Select-Object -First 1).Source
    $rr = [ordered]@{ tool = 'build-release-set'; step = 'repack-notes'; started_utc = Get-Utc; from = $From; flavours = @() }
    $rrFile = Join-Path $From 'repack-report.json'
    function Stop-Repack([string]$Why) {
        $rr.status = 'failed'; $rr.error = $Why; $rr.finished_utc = Get-Utc
        Write-Json $rrFile $rr
        "build-release-set -RepackNotes: $Why"
        exit 1
    }
    $notesDir = Join-Path $repo 'docs\testing\release-notes'
    if (@(& git -C $repo status --porcelain -- docs/testing/release-notes).Count) { Stop-Repack "the notes in $notesDir are not committed" }
    $rr.notes_commit = (& git -C $repo rev-parse HEAD).Trim()
    $signRoot = [IO.Path]::GetFullPath($PackageRoot)
    $secrets = $(if ($SigningSecrets) { [IO.Path]::GetFullPath($SigningSecrets) } else { Join-Path $signRoot 'secrets\release' })
    $signTool = Join-Path $signRoot 'toolchain\nuget\microsoft.windows.sdk.cpp\c\bin\10.0.26100.0\x64\signtool.exe'
    foreach ($repackFlavour in @($Flavours | ForEach-Object { $_ -split ',' } | Where-Object { $_ })) {
        $logs = Join-Path $From "logs\repack-$repackFlavour"
        New-Item -ItemType Directory -Force $logs | Out-Null
        $newDir = Join-Path $From "package-notes\$repackFlavour"
        "$(Get-Utc) repack $repackFlavour (log $logs\repack.log)"
        # The signing inputs of build-release.ps1 (secrets\release, the SDK signtool): the repack signs the single exe
        # and, for the release flavour, the update manifest again (BD-294).
        & $shell -NoProfile -File (Join-Path $PSScriptRoot 'repack-notes.ps1') -Package (Join-Path $From "package\$repackFlavour") -Out $newDir -NotesDir $notesDir `
            -SignTool $signTool -Pfx (Join-Path $secrets 'amdgpu-wddm-release.pfx') -PasswordFile (Join-Path $secrets 'amdgpu-wddm-release.pass') `
            -TestCertificate (Join-Path $secrets 'amdgpu-wddm-release.cer') *> (Join-Path $logs 'repack.log')
        if ($LASTEXITCODE -ne 0) {
            @(Get-Content -LiteralPath (Join-Path $logs 'repack.log') -Tail 15) | ForEach-Object { "    $_" }
            Stop-Repack "repack-notes.ps1 $repackFlavour exit $LASTEXITCODE (log $logs\repack.log)"
        }
        $one = Get-Content -LiteralPath (Join-Path $newDir 'repack-report.json') -Raw | ConvertFrom-Json -AsHashtable
        $top = Join-Path $newDir ([IO.Path]::GetFileNameWithoutExtension($one.zip.file))
        # The checks of a package build on the new package: the flavour gate bound to its manifest (as build-release.ps1
        # runs it last) and the host dry run of the installer (as -Package runs it).
        & $python -I (Join-Path $repo 'tools\quality\flavour_gate.py') --flavour $repackFlavour --package $top `
            --negative-control 'wow64/d3d12/amdgpu_wddm_vkd3d.dll' --out (Join-Path $logs 'flavour-gate') `
            --manifest (Join-Path $top 'files\manifest.json') *> (Join-Path $logs 'flavour-gate.log')
        if ($LASTEXITCODE -ne 0) { Stop-Repack "the flavour gate of the repacked $repackFlavour package fails (log $logs\flavour-gate.log)" }
        & $shell -NoProfile -File (Join-Path $PSScriptRoot 'test-dryrun.ps1') -Package $top *> (Join-Path $logs 'dryrun.log')
        if ($LASTEXITCODE -ne 0) { Stop-Repack "the dry run of the repacked $repackFlavour package fails (log $logs\dryrun.log)" }
        $rr.flavours += [ordered]@{ flavour = $repackFlavour; zip = $one.zip; exe = $one.exe; unchanged_files = $one.unchanged_files; notes = $one.notes; update = $one.update }
        "$(Get-Utc) $repackFlavour zip $($one.zip.new), exe $($one.exe.new), $($one.unchanged_files) files unchanged"
    }
    $rr.status = 'ok'; $rr.finished_utc = Get-Utc
    Write-Json $rrFile $rr
    "build-release-set -RepackNotes: ok (report $rrFile)"
    exit 0
}

if ($PSCmdlet.ParameterSetName -eq 'Package') {
    'Packaging is for a candidate after component checks. For a code iteration use the default set build. For notes-only changes to an existing gated package use -RepackNotes.'
    # 5. Packages. The input is the -Out of a release set run (-From) whose rows are registered: this tree's
    # tools\release\release-sources.json holds every row of <From>\release-sources.rows.json with the same source and
    # SHA-256, and the tree is clean and pushed, so the package is built from a commit that names its bytes. Then, for
    # each flavour: the setup window (tools\win\amdgpu_wddm_setup\build.ps1), the router inputs that the quality gates
    # read, and build-release.ps1 with the build records of the set (and the submission CAB for release).
    $Root = [IO.Path]::GetFullPath($PackageRoot)
    $From = [IO.Path]::GetFullPath($From)
    $env:BC250_ROOT = $Root
    $env:PYTHONDONTWRITEBYTECODE = '1'
    if (-not $PackageGuard) { $PackageGuard = Join-Path $Root 'scratch\cleanup-250\size-guard.py' }
    $python = (Get-Command python -CommandType Application | Select-Object -First 1).Source
    $packageReport = if ($FlavourReport) { [IO.Path]::GetFullPath($FlavourReport) } else { Join-Path $From 'package-report.json' }
    $pr = [ordered]@{ tool = 'build-release-set'; step = 'package'; started_utc = Get-Utc; from = $From; flavours = @() }
    function Stop-Package([string]$Why) {
        $pr.status = 'failed'; $pr.error = $Why; $pr.finished_utc = Get-Utc
        Write-Json $packageReport $pr
        "build-release-set -Package: $Why"
        exit 1
    }
    if ($EfiKitDir) {
        $EfiKitDir = [IO.Path]::GetFullPath($EfiKitDir)
        if (-not (Test-Path -LiteralPath $EfiKitDir -PathType Container)) { Stop-Package "-EfiKitDir not found: $EfiKitDir" }
        $badKit = @(Get-ChildItem -LiteralPath $EfiKitDir -Recurse -File | Where-Object { $_.Extension -in '.pfx', '.pass', '.pem', '.key', '.p12', '.pvk' })
        if ($badKit.Count) { Stop-Package "-EfiKitDir contains private-key material: $($badKit.FullName -join ', ')" }
        $missingKit = @()
        foreach ($reqKit in @('bc250-stage.efi', 'pk.esl', 'kek.esl', 'db.esl', 'dbx.esl',
                              'LICENSE-EFI-TPM.md', 'CONTENTS.md', 'kit-manifest.json')) {
            if (-not (Test-Path -LiteralPath (Join-Path $EfiKitDir $reqKit) -PathType Leaf)) { $missingKit += $reqKit }
        }
        $cipRx = '^\{[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}\}\.cip$'
        $allCips = @(Get-ChildItem -LiteralPath $EfiKitDir -Filter '*.cip' -File -ErrorAction SilentlyContinue | Sort-Object Name)
        $badCips = @($allCips | Where-Object { $_.Name -notmatch $cipRx })
        if ($badCips.Count) {
            Stop-Package "-EfiKitDir contains malformed .cip filename(s) (expected {GUID}.cip): $(($badCips | ForEach-Object { $_.Name }) -join ', ')"
        }
        if ($allCips.Count -eq 0) { $missingKit += '{PolicyID}.cip' }
        if ($missingKit.Count) { Stop-Package "-EfiKitDir incomplete ($EfiKitDir): missing $($missingKit -join ', ')" }
        if ($allCips.Count -gt 1) {
            Stop-Package "-EfiKitDir must contain exactly 1 {GUID}.cip policy file, found $($allCips.Count): $(($allCips | ForEach-Object { $_.Name }) -join ', ')"
        }
        $stageSrc = Join-Path $EfiKitDir 'bc250-stage.efi'
        $stageSig = Get-AuthenticodeSignature -LiteralPath $stageSrc
        if (-not $stageSig -or -not $stageSig.SignerCertificate -or
            $stageSig.Status -in @('NotSigned', 'HashMismatch', 'Incompatible', 'NotSupportedFileFormat')) {
            Stop-Package "-EfiKitDir bc250-stage.efi must carry a sound Authenticode signature (status=$($stageSig.Status)): $stageSrc"
        }
        $pr.efi_kit_dir = $EfiKitDir
    }
    if (@(& git -C $repo status --porcelain).Count) { Stop-Package "the recipe tree $repo is not clean: commit the registration first" }
    $head = (& git -C $repo rev-parse HEAD).Trim()
    if (-not @(& git -C $repo branch -r --contains $head).Count) {
        if (-not $AllowUnpushed) { Stop-Package "the recipe tree's commit $head is on no remote-tracking branch: push it first" }
        "$(Get-Utc) package: -AllowUnpushed: commit $($head.Substring(0, 8)) is not pushed (local candidate; provenance gate off)"
        $pr.allow_unpushed = $true
    }
    $pr.recipe_commit = $head
    $setReport = Read-Json (Join-Path $From 'release-report.json')
    if ($setReport.status -ne 'ok') { Stop-Package "the release set in $From did not end well (status $($setReport.status))" }
    if ($setReport.flavour_filter -and $setReport.flavour_filter -ne 'all') {
        Stop-Package "the release set in $From was built with -Flavour $($setReport.flavour_filter) (partial flavour set); official packaging requires a full -Flavour all build"
    }
    $setVersion = $setReport.version
    $pr.version = $setVersion
    if ($NoHardwareSmoke) { $pr.no_hardware_smoke = $NoHardwareSmoke; "$(Get-Utc) no hardware smoke for this round: $NoHardwareSmoke" }
    # Every output of an earlier round that a step of this round refuses, in one message before the first step
    # (BD-272: tester.34 r7 stopped three times, each time minutes in, at the next output).
    Import-Module (Join-Path $PSScriptRoot 'PackageRound.psm1') -Force
    $earlierOutputs = @(Get-PackageRoundOutputs $From @($Flavours | ForEach-Object { $_ -split ',' } | Where-Object { $_ }) $setVersion -Parallel:$Parallel)
    if ($earlierOutputs.Count) {
        if (-not $SetAside) { Stop-Package (Format-PackageRoundOutputs $earlierOutputs) }
        try { $setAsideRecord = Move-PackageRoundOutputs $From $earlierOutputs $SetAside }
        catch { Stop-Package "-SetAside ${SetAside}: $($_.Exception.Message)" }
        "$(Get-Utc) package: $($setAsideRecord.outputs.Count) output(s) of an earlier round moved to $($setAsideRecord.round) (set-aside.json)"
        $pr.set_aside = $setAsideRecord.round
    }
    # The size guard walks the workspace, about 2 minutes. The round asks it here, before every other step
    # (package run 5 of tester.39 was refused 13 minutes in, after the work ledger gate: BD-382), and again
    # before the setup window and the package of each flavour. An answer stays good for $guardGood seconds, so
    # the steps of one flavour do not each pay for the walk; a flavour that starts later asks again.
    $guardGood = 600
    $script:guardOkAt = $null
    function Test-Guard([string]$What) {
        if ($script:guardOkAt -and ([DateTime]::UtcNow - $script:guardOkAt).TotalSeconds -lt $guardGood) { return }
        $guard = (& $python -I $PackageGuard 2>&1 | Select-Object -Last 1)
        "$(Get-Utc) $guard"
        if ($LASTEXITCODE -ne 0 -or $guard -notmatch 'size ok') { Stop-Package "the size guard refuses ${What}: $guard" }
        $script:guardOkAt = [DateTime]::UtcNow
    }
    Test-Guard 'the package round'
    $rowsDoc = Read-Json (Join-Path $From 'release-sources.rows.json')
    $registered = Read-Json (Join-Path $PSScriptRoot 'release-sources.json')
    $missing = @()
    foreach ($row in @($rowsDoc.files)) {
        $hit = @($registered.files | Where-Object { $_.path -ceq $row.path -and $_.flavour -ceq $row.flavour })
        if ($hit.Count -ne 1 -or $hit[0].sha256 -ne $row.sha256 -or $hit[0].source -ne $row.source) { $missing += "$($row.path) ($($row.flavour))" }
    }
    if ($rowsDoc.build_artifacts) {
        foreach ($row in @($rowsDoc.build_artifacts)) {
            $hit = @(if ($registered.build_artifacts) { $registered.build_artifacts | Where-Object { $_.path -ceq $row.path -and $_.flavour -ceq $row.flavour } })
            if ($hit.Count -ne 1 -or $hit[0].sha256 -ne $row.sha256 -or $hit[0].source -ne $row.source) { $missing += "$($row.path) ($($row.flavour))" }
        }
    }
    if ($missing.Count) { Stop-Package ("rows not registered in tools\release\release-sources.json (run the set with -Register, commit, push): " + ($missing -join ', ')) }
    "$(Get-Utc) package: $($rowsDoc.files.Count) rows registered at $($head.Substring(0, 8)), version $setVersion"
    # The work ledger gate of build-release.ps1, run here first with the same arguments: it refuses in seconds,
    # before the setup window and the package steps of each flavour spend about 10 minutes.
    # An absent tool stops the package round. A gate that cannot run is not a gate that passed.
    Import-Module (Join-Path $PSScriptRoot 'LedgerGate.psm1') -Force
    $ledgerChecker = Resolve-LedgerTool -Root $Root -Tool $LedgerTool
    if (-not (Test-Path -LiteralPath $ledgerChecker)) {
        Stop-Package "the work ledger tool is absent: $ledgerChecker. Put the tool at that path, or give -LedgerTool."
    }
    else {
        $ledgerOut = & $python $ledgerChecker --root $Root check --release $setVersion --release-sources (Join-Path $PSScriptRoot 'release-sources.json') 2>&1
        $ledgerExit = $LASTEXITCODE
        if ($ledgerExit -gt 1) { Stop-Package "the work ledger checker failed with exit $ledgerExit (a malformed or missing LEDGER.json)" }
        if ($ledgerExit -ne 0 -and -not $LedgerDebtReason) {
            @($ledgerOut | Where-Object { "$_" -match '^\s*ERROR|error\(s\)' }) | ForEach-Object { "    $_" }
            Stop-Package 'the work ledger refuses this release (the lines above); land the work, or package with -LedgerDebtReason'
        }
        "$(Get-Utc) work ledger: exit $ledgerExit$(if ($ledgerExit) { ', debt reason given' })"
    }
    # The checks that a flavour step used to meet minutes in, all of them here and in one message (BD-603; round 1
    # of tester.39v10 lost about 20 minutes to the first two, and round 5 stopped in both flavours 13 minutes in, at
    # the marker guard): the release notes of this version (build-release.ps1 threw for them after the gates, the
    # provenance run and the rebuild check), the marker guard, the flavour gate on the source pins of each flavour
    # (BD-565; a declaration that the registered pins no longer match), the both-lines gate of each flavour, and the
    # PE image identity of an -EfiKitDir stage against the file that the efi-stage row pins (build-release.ps1
    # compared them only after the package copy). Each one still refuses in build-release.ps1 itself: one
    # implementation, in ReleasePreflight.psm1. The work ledger above stays first: it answers in seconds, and these
    # read every pinned PE of both flavours, this repository and the Mesa lines of the release.
    Import-Module (Join-Path $PSScriptRoot 'ReleasePreflight.psm1') -Force
    $preflight = [Collections.Generic.List[string]]::new()
    foreach ($line in @(Get-ReleaseNotesFailures -NotesDir (Join-Path $repo 'docs\testing\release-notes') -Version $setVersion)) {
        $preflight.Add($line)
    }
    foreach ($line in @(Get-MarkerGuardFailures -Repo $repo -GateOut (Join-Path $From 'preflight\marker-guard') -Pwsh $shell)) {
        $preflight.Add($line)
    }
    foreach ($pkgFlavour in @($Flavours | ForEach-Object { $_ -split ',' } | Where-Object { $_ })) {
        $selection = Join-Path $From "preflight\selected-sources-$pkgFlavour.json"
        foreach ($line in @(Get-SourceFlavourFailures -Repo $repo -Root $Root -Manifest (Join-Path $PSScriptRoot 'release-sources.json') `
                    -Flavour $pkgFlavour -Selection $selection `
                    -GateOut (Join-Path $From "preflight\flavour-gate-sources-$pkgFlavour") -Python $python)) {
            $preflight.Add($line)
        }
        # The both-lines gate reads the Mesa commits that the rows of one flavour pin, as build-release.ps1 runs it
        # per flavour. Without a selection (the step above refused it) there is nothing for it to read.
        if (Test-Path -LiteralPath $selection) {
            foreach ($line in @(Get-BothLinesFailures -Sources $selection -Root $Root `
                        -GateOut (Join-Path $From "preflight\winsys-lines-$pkgFlavour") -Pwsh $shell)) {
                $preflight.Add("$line ($pkgFlavour)")
            }
            # The release files ran on a board, one device of each API, before this round spends its hour (BD-606).
            if ($pkgFlavour -eq 'release' -and -not $NoHardwareSmoke) {
                foreach ($line in @(Get-HardwareSmokeFailures -Receipt (Join-Path $From 'hardware-smoke.json') -Sources $selection `
                            -Root $Root -Python $python)) {
                    $preflight.Add($line)
                }
            }
        }
    }
    if ($EfiKitDir) {
        foreach ($stageRow in @($registered.files | Where-Object { $_.path -ceq 'payload/efi/bc250-stage.efi' })) {
            $pinnedStage = Join-Path $Root ($stageRow.source -replace '/', '\')
            foreach ($line in @(Get-EfiStageFailures -KitDir $EfiKitDir -PinnedStage $pinnedStage -Python $python)) {
                $preflight.Add("$line [$($stageRow.flavour) row]")
            }
        }
    }
    if ($preflight.Count) { Stop-Package (Format-PreflightFailures $preflight 'the package round') }
    # Check every registered first-party PE, including rows carried from older
    # sets, before paying for setup, signing and catalog generation.
    foreach ($pkgFlavour in @($Flavours | ForEach-Object { $_ -split ',' } | Where-Object { $_ })) {
        & $python -I (Join-Path $PSScriptRoot 'check_source_versions.py') `
            --sources (Join-Path $PSScriptRoot 'release-sources.json') --root $Root --repo $repo `
            --version $setVersion --flavour $pkgFlavour
        if ($LASTEXITCODE) { Stop-Package "source version resources failed ($pkgFlavour)" }
    }
    # The third-party list of the package names the commit of each payload file. build-release.ps1 checks it after
    # the setup window, minutes into the run; this is the same check before any of that (tester.37 package run 3).
    & $python -I (Join-Path $PSScriptRoot 'third_party_doc.py') --repo $repo --workspace $Root
    if ($LASTEXITCODE) { Stop-Package 'docs\testing\THIRD-PARTY.md does not name the commits of release-sources.json (the lines above; tools\release\third_party_doc.py --write, commit, push)' }
    foreach ($p in $UmdSource, $UmdBuild) { if (-not (Test-Path -LiteralPath $p)) { Stop-Package "user-mode driver tree missing: $p" } }
    $env:BC250_UMD_SOURCE = [IO.Path]::GetFullPath($UmdSource)
    $env:BC250_UMD_BUILD = [IO.Path]::GetFullPath($UmdBuild)
    $half = Get-RadvOptionRefusal $RadvSource $RadvBuild
    if ($half) { Stop-Package $half }
    foreach ($p in $RadvSource, $RadvBuild) {
        if ($p -and -not (Test-Path -LiteralPath $p)) { Stop-Package "RADV tree missing: $p" }
    }
    function Get-Registered([string]$Path, [string]$Flavour) {
        $rows = @($registered.files | Where-Object { $_.path -ceq $Path -and $_.flavour -in @('shared', $Flavour) })
        if ($rows.Count -ne 1) { Stop-Package "$($rows.Count) registered rows of $Path ($Flavour), 1 expected" }
        $p = Join-Path $Root $rows[0].source
        if ((Get-FileHash -LiteralPath $p).Hash -ine $rows[0].sha256) { Stop-Package "$p does not match its registered sha256" }
        return $p
    }
    $serial =@($Flavours | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
    if ($Parallel -and $serial.Count -gt 1) {
        # One process and one detached worktree of $head per flavour. Each child runs the serial path below for its
        # flavour and writes its own report; the byte check of both runs here after every child ends.
        function Format-Arg([string]$A) { '"' + ($A -replace '"', '\"') + '"' }
        $children = @()
        # A package worktree of an earlier run whose folder was deleted stays registered (BD-264).
        foreach ($p in @(Remove-StaleWorktrees $null $repo $From)) { "$(Get-Utc) removed the registration of $p (its folder is gone)" }
        # Each flavour runs the full quality suite, and each suite starts one gate per logical processor unless it
        # is told a number. Two suites at that width ended gates at their deadlines (tester.39 rc2, BD-382), so
        # each flavour gets its share of the processors. A value that the operator set stays.
        . (Join-Path $PSScriptRoot '..\quality\quality-env.ps1')
        $qualityJobsBefore = $env:BC250_QUALITY_JOBS
        if (-not $qualityJobsBefore) {
            $env:BC250_QUALITY_JOBS = [string](Get-ParallelQualityJobs ([Environment]::ProcessorCount) $serial.Count)
        }
        "$(Get-Utc) quality gates at once in each flavour: $($env:BC250_QUALITY_JOBS) (BC250_QUALITY_JOBS$(if ($qualityJobsBefore) { ', set by the caller' }))"
        try {
            foreach ($pkgFlavour in $serial) {
                $wt = Join-Path $From "package-wt-$pkgFlavour"
                if (Test-Path -LiteralPath $wt) { Stop-Package "worktree exists: $wt (remove it with git worktree remove)" }
                & git -C $repo worktree add --detach $wt $head 2>&1 | Out-Null
                if ($LASTEXITCODE) { Stop-Package "git worktree add $wt failed" }
                $childReport = Join-Path $From "package-report-$pkgFlavour.json"
                Remove-Item -LiteralPath $childReport -ErrorAction SilentlyContinue
                $logs = Join-Path $From 'logs'
                New-Item -ItemType Directory -Force $logs | Out-Null
                $childArgs = @('-NoProfile', '-File', (Join-Path $wt 'tools\release\build-release-set.ps1'), '-Package',
                               '-From', $From, '-Flavours', $pkgFlavour, '-UmdSource', $env:BC250_UMD_SOURCE, '-UmdBuild', $env:BC250_UMD_BUILD,
                               '-PackageRoot', $Root, '-PackageGuard', $PackageGuard, '-FlavourReport', $childReport)
                if ($LedgerDebtReason) { $childArgs += @('-LedgerDebtReason', $LedgerDebtReason) }
                # The child runs the ledger gate of the package round itself, so it needs the same tool path.
                if ($LedgerTool) { $childArgs += @('-LedgerTool', $LedgerTool) }
                # The child runs the RADV gates of its flavour, so it needs the trees the operator named.
                if ($RadvSource) { $childArgs += @('-RadvSource', $RadvSource) }
                if ($RadvBuild) { $childArgs += @('-RadvBuild', $RadvBuild) }
                if ($NoHardwareSmoke) { $childArgs += @('-NoHardwareSmoke', $NoHardwareSmoke) }
                if ($AllowUnpushed) { $childArgs += '-AllowUnpushed' }
                if ($EfiKitDir) { $childArgs += @('-EfiKitDir', $EfiKitDir) }
                $packageLog = Join-Path $logs "package-$pkgFlavour.out"
                $p = Start-Process -FilePath $shell -ArgumentList (@($childArgs | ForEach-Object { Format-Arg $_ }) -join ' ') `
                    -WorkingDirectory $wt -NoNewWindow -PassThru -RedirectStandardOutput $packageLog -RedirectStandardError "$packageLog.err"
                "$(Get-Utc) package $pkgFlavour started in process $($p.Id) (worktree $wt, log $packageLog)"
                $children += [pscustomobject]@{ flavour = $pkgFlavour; process = $p; report = $childReport; out = $packageLog; wt = $wt }
            }
            foreach ($c in $children) {
                $c.process.WaitForExit()
                $cr = if (Test-Path -LiteralPath $c.report) { Read-Json $c.report } else { $null }
                if (-not $cr -or $cr.status -ne 'ok') {
                    @(Get-Content -LiteralPath $c.out -Tail 15 -ErrorAction SilentlyContinue) | ForEach-Object { "    $_" }
                    $why = if ($cr) { $cr.error } else { "no report $($c.report)" }
                    foreach ($o in $children) { if (-not $o.process.HasExited) { $o.process.WaitForExit() } }
                    Stop-Package "the $($c.flavour) package process failed: $why (log $($c.out))"
                }
                foreach ($cf in $cr.flavours) { $pr.flavours += $cf }
                "$(Get-Utc) package $($c.flavour) ended: $(@($cr.flavours | ForEach-Object { $_.zip.sha256 }) -join ', ')"
            }
        } finally {
            $env:BC250_QUALITY_JOBS = $qualityJobsBefore
            foreach ($c in $children) {
                if ($c.process.HasExited) { & git -C $repo worktree remove --force $c.wt 2>&1 | Out-Null }
            }
        }
        $serial = @()
    }
    foreach ($pkgFlavour in $serial) {
        $f = [ordered]@{ flavour = $pkgFlavour }
        $tmp = Join-Path $From "tmp-package-$pkgFlavour"
        New-Item -ItemType Directory -Force $tmp | Out-Null
        $env:TEMP = $tmp; $env:TMP = $tmp
        $logs = Join-Path $From "logs\package-$pkgFlavour"
        New-Item -ItemType Directory -Force $logs | Out-Null
        # The setup window carries the package version in its resource (BD-166); an output of an earlier run is refused.
        $setup = Join-Path $From "setup\$pkgFlavour"
        if (Test-Path -LiteralPath $setup) { Stop-Package "setup output exists: $setup (remove it for a new package)" }
        # submission-cab.ps1 refuses an existing CAB only at the end of the package build (tester.35 r4 lost 25 minutes
        # to the CAB of r3), so it is refused here with the other outputs of an earlier run.
        if ($pkgFlavour -eq 'release') {
            $cabOut = Join-Path $From "submission\amdgpu-wddm-$setVersion.cab"
            if (Test-Path -LiteralPath $cabOut) { Stop-Package "submission CAB exists: $cabOut (remove it for a new package)" }
        }
        Test-Guard "the setup window ($pkgFlavour)"
        "$(Get-Utc) setup window $pkgFlavour"
        & $shell -NoProfile -File (Join-Path $repo 'tools\win\amdgpu_wddm_setup\build.ps1') -Out $setup -Version $setVersion -Flavour $pkgFlavour *> (Join-Path $logs 'setup.log')
        if ($LASTEXITCODE -ne 0) { Stop-Package "setup window $pkgFlavour exit $LASTEXITCODE (log $logs\setup.log)" }
        $setupExe = Join-Path $setup 'amdgpu_wddm_setup.exe'
        $stamp = (& $python -I (Join-Path $repo 'tools\build\versionstamp.py') show $setupExe 2>&1) -join "`n"
        if (-not $stamp.Contains("'ProductVersion': '$setVersion'")) { Stop-Package "the setup window $setupExe does not carry $setVersion" }
        $f.setup = [ordered]@{ file = $setupExe; sha256 = (Get-FileHash -LiteralPath $setupExe).Hash }
        # The router gate of the quality suite reads the hosted and CPU UMDs and the D3D11 app package of the flavour.
        $env:BC250_ROUTER_HOSTED_UMD = Get-Registered 'payload/desktop/bc250d3d_zink.dll' $pkgFlavour
        $env:BC250_ROUTER_CPU_UMD = Get-Registered 'payload/desktop/bc250d3d.dll' $pkgFlavour
        $app = Join-Path $From "router-inputs-$pkgFlavour"
        if (Test-Path -LiteralPath $app) { Remove-Item -LiteralPath $app -Recurse -Force }
        New-Item -ItemType Directory -Force $app | Out-Null
        foreach ($name in 'amdgpu_wddm_d3d11.dll', 'amdgpu_wddm_d3d11.config') {
            Copy-Item -LiteralPath (Get-Registered "payload/d3d11/$name" $pkgFlavour) -Destination (Join-Path $app $name)
        }
        $env:BC250_ROUTER_APP_PACKAGE = $app
        # The RADV gates of the quality suite (radv-contract, blob-abi-producer) read the Mesa fork at the commit of
        # this flavour's desktop row and that row's configured build. Before 2026-12-28 nothing in the repository set
        # the two variables, so radv-contract, a release gate, had no supplier at all. The operator names the trees
        # with -RadvSource and -RadvBuild, as for the user-mode trees above. Without the options this round reads the
        # trees that the set recorded; they are on disk only when the set kept its row trees (-Keep), because a set
        # build removes the trees of a row when the row ends.
        $radvSourceDir, $radvBuildDir, $radvFrom = $RadvSource, $RadvBuild, 'the -RadvSource and -RadvBuild options'
        if (-not ($radvSourceDir -and $radvBuildDir)) {
            $radvTrees = $null
            $setReport = Join-Path $From 'release-report.json'
            if (Test-Path -LiteralPath $setReport) {
                $radvTrees = Get-RadvGateTrees -Report (Get-Content -LiteralPath $setReport -Raw | ConvertFrom-Json) -Flavour $pkgFlavour
            }
            if ($radvTrees -and (Test-Path -LiteralPath $radvTrees.source) -and (Test-Path -LiteralPath $radvTrees.build)) {
                $radvSourceDir, $radvBuildDir, $radvFrom = $radvTrees.source, $radvTrees.build, "the $($radvTrees.row) row of the set"
            }
        }
        if ($radvSourceDir -and $radvBuildDir) {
            $env:BC250_RADV_SOURCE = [IO.Path]::GetFullPath($radvSourceDir)
            $env:BC250_RADV_BUILD = [IO.Path]::GetFullPath($radvBuildDir)
            "$(Get-Utc) RADV gate trees of $pkgFlavour from $($radvFrom): $env:BC250_RADV_SOURCE, $env:BC250_RADV_BUILD"
        } else {
            $env:BC250_RADV_SOURCE = ''
            $env:BC250_RADV_BUILD = ''
            "$(Get-Utc) no RADV gate trees for $($pkgFlavour): the gates that read them say which variable is not set (give -RadvSource and -RadvBuild)"
        }
        $pkgOut = Join-Path $From "package\$pkgFlavour"
        if (Test-Path -LiteralPath $pkgOut) { Stop-Package "package output exists: $pkgOut (remove it for a new package)" }
        Test-Guard "the $pkgFlavour package"
        $packageArgs = @('-Root', $Root, '-Out', $pkgOut, '-Version', $setVersion, '-Flavour', $pkgFlavour, '-SetupApp', $setup,
                         '-BuildRecords', (Join-Path $From 'artifacts'))
        if ($pkgFlavour -eq 'release') {
            $cab = Join-Path $From "submission\amdgpu-wddm-$setVersion.cab"
            New-Item -ItemType Directory -Force (Split-Path $cab) | Out-Null
            $packageArgs += @('-SubmissionCab', $cab)
        }
        if ($LedgerDebtReason) { $packageArgs += @('-AllowLedgerDebt', '-LedgerDebtReason', $LedgerDebtReason) }
        # build-release.ps1 runs the ledger gate of this package, so the option reaches the last link of the chain.
        if ($LedgerTool) { $packageArgs += @('-LedgerTool', $LedgerTool) }
        if ($AllowUnpushed) { $packageArgs += @('-NoProvenance', '-NoProvenanceReason', 'build-release-set -Package -AllowUnpushed (local candidate before remote push)') }
        if ($EfiKitDir) { $packageArgs += @('-EfiKitDir', $EfiKitDir) }
        "$(Get-Utc) package $pkgFlavour (log $logs\build-release.log)"
        & $shell -NoProfile -File (Join-Path $PSScriptRoot 'build-release.ps1') @packageArgs *> (Join-Path $logs 'build-release.log')
        $code = $LASTEXITCODE
        if ($code -ne 0) {
            @(Get-Content -LiteralPath (Join-Path $logs 'build-release.log') -Tail 15) | ForEach-Object { "    $_" }
            Stop-Package "build-release.ps1 $pkgFlavour exit $code (log $logs\build-release.log)"
        }
        # The driver package only: the self-update assets (nagi-apps-<version>.zip and the manifest) lie beside it.
        $zip = @(Get-ChildItem -LiteralPath $pkgOut -File -Filter 'amdgpu-wddm-tester-*.zip')
        if ($zip.Count -ne 1) { Stop-Package "$pkgOut holds $($zip.Count) driver package zips (amdgpu-wddm-tester-*.zip), 1 expected" }
        $f.zip = [ordered]@{ file = $zip[0].FullName; sha256 = (Get-FileHash -LiteralPath $zip[0].FullName).Hash; size = $zip[0].Length }
        if ($pkgFlavour -eq 'release') { $f.cab = [ordered]@{ file = $cab; sha256 = (Get-FileHash -LiteralPath $cab).Hash } }
        $f.top = Join-Path $pkgOut ([IO.Path]::GetFileNameWithoutExtension($zip[0].Name))
        # The host dry run of the installer on the unpacked package.
        "$(Get-Utc) dry run $pkgFlavour (log $logs\dryrun.log)"
        & $shell -NoProfile -File (Join-Path $PSScriptRoot 'test-dryrun.ps1') -Package $f.top *> (Join-Path $logs 'dryrun.log')
        if ($LASTEXITCODE -ne 0) { Stop-Package "the dry run of the $pkgFlavour package fails (log $logs\dryrun.log)" }
        $pr.flavours += $f
        "$(Get-Utc) $pkgFlavour $($zip[0].Name) $($f.zip.sha256) $($f.zip.size) bytes"
        Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
    }
    # BD-167: no lab-only string in a release Mesa DLL, and each one its tree holds in the lab DLL of the same slot.
    $tops = @{}; foreach ($f in $pr.flavours) { $tops[$f.flavour] = $f.top }
    if ($tops.release -and $tops.lab) {
        $mesa = @($registered.repositories['mesa-amdgpu-wddm'].checkouts | ForEach-Object { Join-Path $Root $_ } |
                  Where-Object { Test-Path -LiteralPath $_ }) | Select-Object -First 1
        if (-not $mesa) { Stop-Package 'no checkout of mesa-amdgpu-wddm for the flavour byte check' }
        & $python -I (Join-Path $PSScriptRoot 'flavour_bytes.py') --release (Join-Path $tops.release 'files') `
            --lab (Join-Path $tops.lab 'files') --sources (Join-Path $PSScriptRoot 'release-sources.json') --mesa $mesa *> (Join-Path $From 'logs\flavour-bytes.log')
        if ($LASTEXITCODE -ne 0) { Stop-Package "the flavour byte check fails (log $From\logs\flavour-bytes.log)" }
        $pr.flavour_bytes = 'PASS'
    }
    $pr.status = 'ok'; $pr.finished_utc = Get-Utc
    Write-Json $packageReport $pr
    "build-release-set -Package: ok (report $packageReport)"
    exit 0
}

# ---------------------------------------------------------------------------------------------------------------
# The release set.
$started = [DateTime]::UtcNow
$Root = [IO.Path]::GetFullPath($Root)
$Out = [IO.Path]::GetFullPath($Out)
$Pins = [IO.Path]::GetFullPath($Pins)
if (-not $Work) { $Work = Join-Path $Root 'scratch\repro-builds\bt' }
$Work = [IO.Path]::GetFullPath($Work)
if (-not $PackageCache) { $PackageCache = Join-Path $Root 'scratch\repro-builds\packagecache' }
if (-not $SizeGuard) { $SizeGuard = Join-Path $Root 'scratch\cleanup-250\size-guard.py' }
$python = (Get-Command python -CommandType Application | Select-Object -First 1).Source
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
if ($Flavour -ne 'all' -and $Register) {
    throw "-Flavour $Flavour selects a partial flavour set and cannot be combined with -Register. Build with -Flavour all to register a release set."
}
if ($UmdSource) { $env:BC250_UMD_SOURCE = [IO.Path]::GetFullPath($UmdSource) }
if ($UmdBuild) { $env:BC250_UMD_BUILD = [IO.Path]::GetFullPath($UmdBuild) }
$tools = @{ kits = (Join-Path $Root 'toolchain\nuget') }
foreach ($t in @($Tool | ForEach-Object { $_ -split ',' } | Where-Object { $_ })) {
    $k, $v = $t -split '=', 2
    if (-not $v) { throw "-Tool takes name=path, not '$t'" }
    $tools[$k.ToLowerInvariant()] = $v
}
New-Item -ItemType Directory -Force $Out | Out-Null
# A second planner must not replace plan.json underneath the scheduler that owns this output directory.
try { $setLease = [IO.File]::Open((Join-Path $Out 'set.lock'), [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None) }
catch { throw "Output directory is busy: $Out. Wait for its current build, then repeat the same command. Do not delete its outputs." }
Assert-NoPreviousWorker $Out
$schedulerStartTicks = (Get-Process -Id $PID).StartTime.ToUniversalTime().Ticks
$planFile = Join-Path $Out 'plan.json'
$reportFile = Join-Path $Out 'release-report.json'
$rowsFile = Join-Path $Out 'release-sources.rows.json'

"$(Get-Utc) build-release-set: $Pins"
$Manifest = Join-Path $Out 'release-manifest.json'
$manifestReceipt = Join-Path $Out 'release-manifest-receipt.json'
& $python -B (Join-Path $PSScriptRoot 'release_recipe.py') compose --pins $Pins --recipe ([IO.Path]::GetFullPath($Recipe)) --write $Manifest --receipt $manifestReceipt
if ($LASTEXITCODE -ne 0) { 'build-release-set: the pins and the recipe give no manifest (see above), so nothing is built'; exit 1 }
# Fail fast on umd-gate before hashing toolchains or running multi-minute preflight gates when a selected KMD row needs it.
$rawManifest = Read-Json $Manifest
$candidateRows = @($rawManifest.rows)
if ($Flavour -ne 'all') {
    $candidateRows = @($candidateRows | Where-Object { $_.flavour -in @($Flavour, 'shared') })
}
if ($Only.Count) {
    $candidateRows = @($candidateRows | Where-Object {
        $rid = $_.id
        @($Only | Where-Object { $rid -like $_ }).Count -gt 0
    })
}
$kmdPreRows = @($candidateRows | Where-Object { $_.recipe -eq 'driver/kmd/build.ps1' -or $_.recipe -eq 'driver\kmd\build.ps1' })
if ($kmdPreRows.Count) {
    $preUmdErrors = [Collections.Generic.List[string]]::new()
    foreach ($n in 'BC250_UMD_SOURCE', 'BC250_UMD_BUILD') {
        $v = [Environment]::GetEnvironmentVariable($n)
        if (-not $v) { $preUmdErrors.Add("$n is not set: set it (or pass -UmdSource / -UmdBuild) to the umd-gate tree of the release (Mesa at the zink-umd row commit, and its configured build)") }
        elseif (-not (Test-Path -LiteralPath $v -PathType Container)) { $preUmdErrors.Add("$n=$v is not a folder") }
    }
    if ($preUmdErrors.Count) {
        'gate umd-gate: FAIL (fail-fast precheck before context hashing and preflight gates)'
        foreach ($line in $preUmdErrors) { "  $line" }
        'build-release-set: umd-gate failed fast, so nothing is built'
        exit 1
    }
}
$contextFile = Join-Path $Out 'build-context.json'
$contextArgs = @('-B', (Join-Path $PSScriptRoot 'build_context.py'), '--root', $Root, '--repo', $repo, '--manifest', $Manifest, '--declarations', $ContextInputs, '--flavour', $Flavour, '--write', $contextFile)
foreach ($t in @($Tool | ForEach-Object { $_ -split ',' } | Where-Object { $_ })) { $contextArgs += @('--tool', $t) }
'Checking build tool content and environment for safe reuse. This reads tool files without starting a build.'
& $python @contextArgs
if ($LASTEXITCODE -ne 0) { throw 'Build context could not be captured. See the error above and repeat the command after fixing it.' }
$capturedContext=Read-Json $contextFile
if (-not $capturedContext.complete) {
    throw 'BUILD REFUSED before planning or preflight: required input identity is incomplete. See build-context.json incomplete_inputs. Fix or audit the named input, then repeat the same command.'
}
$planArgs = @($buildReleaseSet, 'plan', '--manifest', $Manifest, '--root', $Root, '--repo', $repo, '--out', $Out, '--work', $Work,
    '--max-parallel', $MaxParallel, '--jobs', $Jobs, '--flavour', $Flavour, '--write', $planFile, '--context', $contextFile)
if ($Sources) { $planArgs += @('--sources', [IO.Path]::GetFullPath($Sources)) }
if ($Only.Count) { $planArgs += @('--only', ($Only -join ',')) }
if ($Rebuild) { $planArgs += '--rebuild' }
if ($KeepFrom) { $planArgs += @('--keep-from', [IO.Path]::GetFullPath($KeepFrom)) }
& $python @planArgs
if ($LASTEXITCODE -ne 0) { "build-release-set: the manifest does not plan (see above)"; exit 1 }
$planData = Read-Json $planFile
if (-not $planData.reuse_context.complete) {
    throw 'BUILD REFUSED: planner context is incomplete. Inspect build-context.json, fix the reported paths, then repeat -Plan.'
}
if ($Rebuild) {
    'BUILD PATH: full rebuild requested. This recompiles every row. Use it for a clean comparison or build diagnosis.'
    'RECOMMENDED: omit -Rebuild and keep the same -Out to verify and reuse completed rows automatically.'
} elseif ($Only.Count) {
    'BUILD PATH: manual selection. You must name all changed producers and consumers; a partial set can remain incomplete.'
    'RECOMMENDED: omit -Only to select changed rows and dependent builds automatically, with reasons in plan.json.'
    foreach ($row in $planData.kept) {
        $expectedFp = if ($planData.reuse_context.rows -and $planData.reuse_context.rows.ContainsKey($row.id)) {
            $planData.reuse_context.rows[$row.id].fingerprint
        } else {
            $planData.reuse_context.fingerprint
        }
        if ($row.definition.reuse_context.fingerprint -ne $expectedFp) {
            "WARNING: manual reuse of $($row.id) retains a different or missing tool context. Omit -Only to rebuild rows whose inputs changed."
        }
    }
} else {
    'BUILD PATH: automatic (recommended). Verified completed rows are reused; changed rows and consumers are built.'
    if (-not $planData.kept.Count -and -not $KeepFrom) {
        'No reusable rows found. For a new output directory, use -KeepFrom <previous-set> to check earlier artifacts before building.'
    }
}
'BUILD GUIDE: docs/build-playbook.md. After a failure, fix its cause and repeat the same command and -Out; keep logs and receipts.'
$lock = 'Local\bc250-build-release-set-' + [BitConverter]::ToString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($Work.ToLowerInvariant()))).Replace('-', '').Substring(0, 12)
$ctx = New-BuildContext -Sources $Manifest -Root $Root -Repo $repo -Tools $tools -Lock $lock

# The parameters of each recipe at its commit, as PowerShell parses them, for the compiler gate.
$params = [ordered]@{}
foreach ($r in $planData.recipes) {
    $key = "$($r.commit):$($r.recipe)"
    if (-not $r.recipe.EndsWith('.ps1')) { $params[$key] = @{ params = @() }; continue }
    try {
        $checkout = Get-Checkout $ctx $r.repo $r.commit
        $text = (& git -C $checkout show "$($r.commit):$($r.recipe)") -join "`n"
        if ($LASTEXITCODE -ne 0) { throw "git show $($r.commit):$($r.recipe) failed" }
        $tokens = $null; $parseErrors = $null
        $ast = [Management.Automation.Language.Parser]::ParseInput($text, [ref]$tokens, [ref]$parseErrors)
        $names = @(if ($ast.ParamBlock) { foreach ($p in $ast.ParamBlock.Parameters) { $p.Name.VariablePath.UserPath } })
        $params[$key] = @{ params = $names }
    } catch {
        $params[$key] = @{ params = $null; error = $_.Exception.Message }
    }
}
$paramsFile = Join-Path $Out 'recipe-params.json'
Write-Json $paramsFile $params
$gatesFile = Join-Path $Out 'gates.json'
$gateArgs = @($buildReleaseSet, 'gates', '--plan', $planFile, '--recipe-params', $paramsFile, '--write', $gatesFile)
if ($AllowUnpushed) { $gateArgs += '--allow-unpushed' }
& $python @gateArgs
$gates = Read-Json $gatesFile
$gateList = [Collections.Generic.List[object]]::new()
foreach ($g in $gates.gates) { $gateList.Add($g) }
$gateList.Add([ordered]@{ name = 'reuse-context'; status = $(if ($planData.reuse_context.complete) { 'PASS' } else { 'FAIL' })
    lines = @($planData.reuse_context.incomplete_inputs | ForEach-Object { "$($_.state): $($_.path)" }) })

# The size guard: its record when it is young enough, else a new measurement (about a minute on this workspace).
function Get-SizeMeasure([switch]$Fresh) {
    $record = Join-Path (Split-Path $SizeGuard) 'size-latest.json'
    $now = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
    $line = $null; $code = 0; $ran = $false
    $r = if (Test-Path -LiteralPath $record) { Read-Json $record } else { $null }
    if ($Fresh -or -not $r -or ($now - [long]$r.epoch) -gt $GuardMaxAge) {
        $text = @(& $python -I $SizeGuard 2>&1 | ForEach-Object { [string]$_ })
        $code = $LASTEXITCODE; $ran = $true
        $line = ($text | Select-Object -Last 1)
        $r = if (Test-Path -LiteralPath $record) { Read-Json $record } else { $null }
        if (-not $r -or [long]$r.epoch -lt $now - 5) { throw "size guard ${SizeGuard}: no new record ($line)" }
    }
    return [pscustomobject]@{ counted = [long]$r.counted_bytes; warn = [long]$r.warn_line_bytes; free = [long]$r.free_bytes
        free_warn = [long]$r.free_warn_bytes; utc = $(if ($r.utc -is [datetime]) { $r.utc.ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ') } else { [string]$r.utc })
        epoch = [long]$r.epoch; ran = $ran; code = $code; line = $line
        taken = [DateTime]::UtcNow }
}
function Format-GB([long]$Bytes) { [string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0:0.0} GB', $Bytes / 1e9) }

$measures = [Collections.Generic.List[object]]::new()
try {
    $measure = Get-SizeMeasure
    $measures.Add($measure)
    $sizeOk = $measure.code -eq 0 -and $measure.counted -lt $measure.warn -and $measure.free -gt $measure.free_warn
    $gateList.Add([ordered]@{ name = 'size'; status = $(if ($sizeOk) { 'PASS' } else { 'FAIL' })
            lines = @("counted $(Format-GB $measure.counted) of the warning line $(Format-GB $measure.warn), free $(Format-GB $measure.free) above $(Format-GB $measure.free_warn), measured $($measure.utc)$(if (-not $measure.ran) { ' (the record of the last run)' })") })
} catch {
    $measure = $null
    $gateList.Add([ordered]@{ name = 'size'; status = 'FAIL'; lines = @($_.Exception.Message) })
}
$foreign = @(Get-Process -Name ninja, clang-cl, cl, lld-link, link, meson -ErrorAction SilentlyContinue)
$gateList.Add([ordered]@{ name = 'host'; status = $(if ($foreign.Count) { 'WARN' } else { 'PASS' })
        lines = @($(if ($foreign.Count) { "$($foreign.Count) compiler processes of other builds run now ($(($foreign | Group-Object Name | ForEach-Object { "$($_.Count) $($_.Name)" }) -join ', ')): they share the cores" } else { 'no other compiler runs' })) })
# The KMD recipe runs the fast quality gates (tools\quality\quick.ps1), which read the user-mode driver tree of the
# release from BC250_UMD_SOURCE and BC250_UMD_BUILD. Without them the KMD build fails minutes into the run and stops
# every other build (tester.37, 2026-11-04), so the gate refuses the set before the first build.
$admittedRows = @($planData.builds) + @($planData.kept | ForEach-Object { $_.definition })
$kmdRows = @($admittedRows | Where-Object { $_.recipe -eq 'driver/kmd/build.ps1' -or $_.recipe -eq 'driver\kmd\build.ps1' })
if ($kmdRows.Count) {
    $umdLines = [Collections.Generic.List[string]]::new()
    foreach ($n in 'BC250_UMD_SOURCE', 'BC250_UMD_BUILD') {
        $v = [Environment]::GetEnvironmentVariable($n)
        if (-not $v) { $umdLines.Add("$n is not set: set it to the umd-gate tree of the release (Mesa at the zink-umd row commit, and its configured build)") }
        elseif (-not (Test-Path -LiteralPath $v -PathType Container)) { $umdLines.Add("$n=$v is not a folder") }
    }
    $gateList.Add([ordered]@{ name = 'umd-gate'; status = $(if ($umdLines.Count) { 'FAIL' } else { 'PASS' })
            lines = @($(if ($umdLines.Count) { $umdLines } else { "BC250_UMD_SOURCE=$env:BC250_UMD_SOURCE, BC250_UMD_BUILD=$env:BC250_UMD_BUILD, read by $($kmdRows.Count) KMD build(s)" })) })
}
# The work ledger gate that -Package runs, in release mode, before the first build: work deferred to this very release
# or unlanded work that serves it refuses the package, and tester.37 found that only after its 78-minute set build.
# An absent tool is a FAIL, not a skipped gate. Until 2026-12-28 this block was inside "if (Test-Path $ledgerChecker)",
# so a workspace without the tool planned with one gate fewer and said nothing: ten gates, every one PASS, exit 0.
# -LedgerDebtReason turns a refusal into DEBT (BD-334, LedgerGate.psm1); -Package checks the ledger again.
Import-Module (Join-Path $PSScriptRoot 'LedgerGate.psm1') -Force
$ledgerChecker = Resolve-LedgerTool -Root $Root -Tool $LedgerTool
$ledgerToolGate = Get-LedgerToolGate -Tool $ledgerChecker
if ($ledgerToolGate) {
    $gateList.Add($ledgerToolGate)
} else {
    # BD-326 (b): before -Register the row pins of this release are only in its manifest. The gate reads them from a
    # pins file under <Out>, so a fork landing in a commit that this release builds counts.
    $ledgerPins = Join-Path $Out 'ledger-manifest-pins.json'
    $pinsOut = @(& $python $buildReleaseSet ledger-pins --manifest $Manifest --write $ledgerPins 2>&1 | ForEach-Object { [string]$_ })
    if ($LASTEXITCODE -ne 0) { $pinsOut | ForEach-Object { "  $_" }; throw "build_release_set.py ledger-pins failed with exit $LASTEXITCODE" }
    $ledgerOut = @(& $python $ledgerChecker --root $Root check --release $planData.version --release-sources $ledgerPins 2>&1 | ForEach-Object { [string]$_ })
    $ledgerExit = $LASTEXITCODE
    $gateList.Add((Get-LedgerGate -ExitCode $ledgerExit -Output $ledgerOut -Version $planData.version -DebtReason $LedgerDebtReason))
}
foreach ($g in @($gateList | Select-Object -Skip $gates.gates.Count)) {
    "gate $($g.name): $($g.status)"
    foreach ($l in $g.lines) { "  $l" }
}
$gatesPass = -not @($gateList | Where-Object { $_.status -eq 'FAIL' }).Count

# The builds, as they would run.
$byId = @{}
foreach ($b in $planData.builds) { $byId[$b.id] = $b }
$keptById = @{}
foreach ($k in $planData.kept) { $keptById[$k.id] = $k }
function Get-PayloadMap($Build, $Results) {
    $m = @{}
    foreach ($path in @($Build.payload_from.Keys)) {
        $from = $Build.payload_from[$path]
        if ($from.file) { $m[$path] = $from.file; continue }
        $dep = $from.row
        $res = if ($Results -and $Results.ContainsKey($dep)) { $Results[$dep] } elseif ($keptById.ContainsKey($dep)) { $keptById[$dep] } else { $null }
        $hit = if ($res) { @($res.outputs | Where-Object { $_.path -eq $path }) | Select-Object -First 1 } else { $null }
        $m[$path] = if ($hit) { $hit.artifact } else {
            $def = $byId[$dep]
            $file = @($def.outputs | Where-Object { $_.path -eq $path })[0].file
            Join-Path $def.artifact (Split-Path ($file -replace '/', '\') -Leaf)
        }
    }
    return $m
}
"build-release-set: $($planData.builds.Count) builds$(if ($planData.kept.Count) { ", $($planData.kept.Count) kept from the last run" }), -MaxParallel $MaxParallel, $($planData.jobs_per_slot) jobs per slot ($($planData.logical_processors) logical processors), work $Work"
if ($planData.changed) { foreach ($p in $planData.changed.GetEnumerator()) { "  build $($p.Key): $($p.Value)" } }
foreach ($k in $planData.kept) { "  kept $($k.id):$(@($k.outputs | ForEach-Object { "$($_.sha256.Substring(0, 8)) $($_.path)" }) -join ', ')$(if ($k.imported_from) { " (imported from $($k.imported_from.artifact))" })" }
# The builds of the report: the kept rows, then the result of each planned row. A planned row that did not start keeps
# its earlier ok build (planData.carried): this run did not touch its artifact, and the next run in -Out must still
# find it (BD-244). A kept row that was to be imported and was not (a run that ended before the import) is left out,
# because its files are not in -Out.
function Copy-Entry($Entry) { $e = [ordered]@{}; foreach ($key in $Entry.Keys) { $e[$key] = $Entry[$key] }; return $e }
function Get-ReportBuilds([hashtable]$Results, [switch]$NotImported) {
    $carried = @{}
    foreach ($c in @($planData.carried)) { if ($c) { $carried[$c.id] = $c } }
    $list = @(foreach ($k in $planData.kept) {
        if ($NotImported -and $k.imported_from) { continue }
        $e = Copy-Entry $k; $e.kept = $true; $e
    })
    $list += @(foreach ($b in $planData.builds) {
        $r = if ($Results) { $Results[$b.id] } else { $null }
        if ((-not $r -or $r.status -in 'not-started', 'skipped') -and $carried.ContainsKey($b.id)) {
            $e = Copy-Entry $carried[$b.id]; $e.carried = $true
            $e.carried_reason = "this run did not build the row$(if ($r) { " ($($r.status): $($r.error))" })"
            $e
        } else { $r ?? [ordered]@{ id = $b.id; status = 'not-started'; definition = $b } }
    })
    return $list
}
$index = 0
foreach ($b in $planData.builds) {
    $index++
    $ctx.SourceOf = Get-PayloadMap $b $null
    $inputMap = Resolve-Inputs $ctx $b.inputs $b.dirs.inputs -NoCreate
    $map = New-ArgMap $b $Root $planData.version $inputMap
    $expanded = @(foreach ($a in @($b.args)) { try { Expand-Arg $ctx $a $map } catch { "<$($_.Exception.Message)>" } })
    "[$index/$($planData.builds.Count)] $($b.id): $($b.component) $($b.flavour) $($b.arch) $($b.compiler), $($b.repo) $($b.commit.Substring(0, 8)) ($($b.tree)), recipe $($b.recipe_commit.Substring(0, 8)), $($b.slots) slot(s), $($b.jobs) jobs, peak $(Format-GB $b.disk_peak_bytes)$(if ($b.deps.Count) { ", after $($b.deps -join ', ')" })$(if (-not $b.deterministic) { ', unverified' })"
    "    $($b.dirs.recipe)\$($b.recipe -replace '/', '\') $($expanded -join ' ')"
    foreach ($o in $b.outputs) { "    -> $($o.path) ($(if ($o.flavour) { $o.flavour } else { $b.flavour })) = out\$($o.file -replace '/', '\')" }
    foreach ($t in @($b.tests)) { if ($t) { "    test $($t.name): $($t.run) $(@($t.args) -join ' ')$(if ($t.requires) { "  (when $($t.requires) exists)" })" } }
}
foreach ($s in $planData.shared_trees) { "  shared tree $($s.repo) $($s.commit.Substring(0, 8)) at $($s.path), read by $($s.rows -join ', ')" }

$report = [ordered]@{ tool = 'build-release-set'; schema = 1; worker_guard_schema = 1; release = $planData.release; version = $planData.version; pins = $Pins; manifest = $Manifest
    composition = (Read-Json $manifestReceipt); manifest_sha256 = $planData.manifest_sha256; root = $Root; out = $Out; work = $Work; only = $Only; flavour_filter = $planData.flavour_filter; plan = [bool]$Plan
    started_utc = $started.ToString('yyyy-MM-ddTHH:mm:ssZ'); finished_utc = $null; seconds = 0; status = $null
    host = [ordered]@{ logical_processors = $planData.logical_processors; max_parallel = $MaxParallel; jobs_per_slot = $planData.jobs_per_slot }
    gates = $gateList; ledger_debt_reason = $(if (@($gateList | Where-Object { $_.status -eq 'DEBT' }).Count) { $LedgerDebtReason.Trim() } else { $null })
    reuse_context = $planData.reuse_context
    disk =[ordered]@{ measurements = $measures; peak_used_estimate = [long]0 }; builds = @(); rows = $null }
if ($Plan) {
    "build-release-set: -Plan, nothing built; gates $(if (-not $gatesPass) { 'FAIL' } elseif ($report.ledger_debt_reason) { 'PASS with ledger debt' } else { 'PASS' })"
    exit $(if ($gatesPass) { 0 } else { 1 })
}
if (-not $gatesPass) {
    $report.status = 'gates-failed'; $report.finished_utc = Get-Utc
    $report.builds = @(Get-ReportBuilds $null -NotImported)
    Write-Json $reportFile $report
    "build-release-set: a gate fails, so nothing is built (report $reportFile)"
    exit 1
}
if (@($planData.kept | Where-Object { $_.imported_from }).Count) {
    & $python $buildReleaseSet import --plan $planFile
    if ($LASTEXITCODE -ne 0) {
        $report.status = 'import-failed'; $report.finished_utc = Get-Utc
        $report.builds = @(Get-ReportBuilds $null -NotImported)
        Write-Json $reportFile $report
        "build-release-set: the import of the -KeepFrom builds fails, so nothing is built (report $reportFile)"
        exit 1
    }
    # The import writes the digests of the files it stamped with this version into the plan (build_release_set.py).
    $planData = Read-Json $planFile
    $keptById = @{}
    foreach ($k in $planData.kept) { $keptById[$k.id] = $k }
    "$(Get-Utc) imported $(@($planData.kept | Where-Object { $_.imported_from }).Count) kept builds from $($planData.keep_from)"
}

# Shared per-set quality gate cache inside -Out so sequential KMD flavours (kmd-rel -> kmd-lab) reuse verified
# flavour-independent host suites while flavour-specific and compile gates always re-run.
$qualityCache = Join-Path $Out 'quality-cache'
if ($Rebuild -and (Test-Path -LiteralPath $qualityCache)) {
    Remove-Item -LiteralPath $qualityCache -Recurse -Force
}
# ---------------------------------------------------------------------------------------------------------------
# The scheduler.
$results = @{}            # id -> report entry of a build that ended (this run)
$state = @{}              # id -> pending | running | ok | failed | skipped | not-started
$running = @{}            # id -> process record
foreach ($b in $planData.builds) { $state[$b.id] = 'pending' }
foreach ($k in $planData.kept) { $results[$k.id] = $k }
$sharedBytes = [long]0
$stopping = $false
$failedAny = $false
$diskFail = $null
$lastSample = [DateTime]::MinValue
$sinceMeasure = [long]0     # bytes the finished builds left after the last measurement (their artifacts)

# What the builds may still add, counted from the last measurement: each running build may grow to its peak, and
# what it occupied at the measurement is in the measurement already.
function Get-DiskUse {
    $reserved = [long]0
    foreach ($r in $running.Values) { $reserved += [math]::Max([long]0, $r.build.disk_peak_bytes - $r.at_measure) }
    return $measure.counted + $sharedBytes + $sinceMeasure + $reserved
}
function Test-Fits($Build) {
    $used = Get-DiskUse
    $free = $measure.free - ($used - $measure.counted)
    return ($used + $Build.disk_peak_bytes -le $measure.warn) -and ($free - $Build.disk_peak_bytes -ge $measure.free_warn)
}
function Update-Measure {
    $script:measure = Get-SizeMeasure -Fresh
    $measures.Add($script:measure)
    foreach ($r in $running.Values) { $r.at_measure = Get-TreeBytes $r.build.dirs.work }
    $script:sharedBytes = [long]0
    $script:sinceMeasure = [long]0
    "$(Get-Utc) size guard: counted $(Format-GB $measure.counted), free $(Format-GB $measure.free)"
}

function Save-BuildCheckpoint([string]$Status = 'running') {
    $report.builds = @(Get-ReportBuilds $results)
    $report.status = $Status
    $report.checkpoint_utc = Get-Utc
    Write-Json $reportFile $report
}

try {
    Save-BuildCheckpoint
    # Registrations of trees under -Work whose folder is gone (a -Keep run whose Work folder was deleted, a killed
    # job): git worktree add refuses their paths. Only those of this -Work go, never those of another lane (BD-264).
    # A tree comes from the checkout that New-Tree picks (Get-Checkout -Tree, BD-285); an input of listed paths is an
    # archive of the first checkout of its commit and makes no work tree.
    $treeRepos = @(foreach ($b in $planData.builds) {
        , @($b.repo, $b.commit, $true); , @($planData.recipe_repository, $b.recipe_commit, $true)
        foreach ($i in @(if ($b.inputs) { $b.inputs.Values })) { if ($i.repo -and $i.commit) { , @($i.repo, $i.commit, -not $i.paths) } }
    })
    $seen = @{}; $checkouts = @{}
    foreach ($pair in $treeRepos) {
        $key = "$($pair[0])@$($pair[1])@$($pair[2])"
        if ($seen.ContainsKey($key)) { continue }
        $seen[$key] = $true
        $checkouts[(Get-Checkout $ctx $pair[0] $pair[1] -Tree:$pair[2])] = $true
    }
    foreach ($c in $checkouts.Keys) {
        foreach ($p in @(Remove-StaleWorktrees $ctx $c $Work)) { "$(Get-Utc) removed the registration of $p in $c (its folder is gone)" }
    }
    # The shared trees, once, before the builds that read them.
    foreach ($s in $planData.shared_trees) {
        Remove-SharedBuildTree $ctx $s.repo $s.commit $s.path $Work
        New-Tree $ctx $s.repo $s.commit $s.path
        $sharedBytes += Get-TreeBytes $s.path
    }
    while ($true) {
        # Builds that ended.
        foreach ($id in @($running.Keys)) {
            $r = $running[$id]
            $timedOut = ([DateTime]::UtcNow - $r.started).TotalSeconds -gt $BuildTimeout
            if (-not $r.process.HasExited -and -not $timedOut) { continue }
            if ($timedOut -and -not $r.process.HasExited) {
                if (-not (Stop-SetWorker $r.process $id)) { throw "Cannot confirm worker $id stopped after timeout; outputs and work trees must remain untouched." }
            }
            $running.Remove($id)
            $resultFile = Join-Path $r.build.log_dir 'result.json'
            $res = if (Test-Path -LiteralPath $resultFile) { Read-Json $resultFile } else { [ordered]@{ id = $id; status = 'failed'; error = 'the job wrote no result (see job.log)'; outputs = @() } }
            $r.process.WaitForExit()
            if ($r.process.ExitCode -ne 0) {
                $res.status = 'failed'
                $res.error = "$($res.error); worker exit $($r.process.ExitCode) (see job.log)"
            }
            if ($timedOut) { $res.status = 'failed'; $res.error = "stopped after -BuildTimeout $BuildTimeout s" }
            $res.peak_bytes = [math]::Max($r.peak, [long]0)
            $res.slots = $r.build.slots
            $res.jobs = $r.build.jobs
            $res.started_utc = $r.started.ToString('yyyy-MM-ddTHH:mm:ssZ')
            $res.finished_utc = Get-Utc
            $res.log_dir = $r.build.log_dir
            $res.definition = $r.build
            $results[$id] = $res
            $state[$id] = $res.status
            Save-BuildCheckpoint
            $art = Get-TreeBytes $r.build.artifact
            $sinceMeasure += $art - $r.at_measure
            "$(Get-Utc) end $id`: $($res.status) after $([int]([DateTime]::UtcNow - $r.started).TotalSeconds) s, peak $(Format-GB $res.peak_bytes)$(if ($res.error) { ": $($res.error)" })"
            foreach ($o in @($res.outputs)) { "    $($o.sha256.Substring(0, 8)) $($o.size) $($o.path) ($($o.flavour))" }
            if ($res.status -ne 'ok') {
                $failedAny = $true
                if (-not $KeepGoing) { $stopping = $true }
            }
        }
        # A build whose dependency failed does not run.
        foreach ($b in $planData.builds) {
            if ($state[$b.id] -ne 'pending') { continue }
            $bad = @($b.deps | Where-Object { $state.ContainsKey($_) -and $state[$_] -in 'failed', 'skipped', 'not-started' })
            if ($bad.Count) { $state[$b.id] = 'skipped'; $results[$b.id] = [ordered]@{ id = $b.id; status = 'skipped'; error = "needs $($bad -join ', '), which did not build"; definition = $b }; "$(Get-Utc) skip $($b.id): needs $($bad -join ', ')" }
        }
        if ($stopping) {
            foreach ($b in $planData.builds) { if ($state[$b.id] -eq 'pending') { $state[$b.id] = 'not-started'; $results[$b.id] = [ordered]@{ id = $b.id; status = 'not-started'; error = 'a build of this release set failed first'; definition = $b } } }
        }
        # New builds, in plan order.
        $slotsUsed = 0
        foreach ($r in $running.Values) { $slotsUsed += $r.build.slots }
        foreach ($b in $planData.builds) {
            if ($stopping -or $diskFail) { break }
            if ($state[$b.id] -ne 'pending') { continue }
            if (@($b.deps | Where-Object { $state.ContainsKey($_) -and $state[$_] -ne 'ok' }).Count) { continue }
            if ($slotsUsed + $b.slots -gt $MaxParallel) { continue }
            if (-not (Test-Fits $b)) {
                if (([DateTime]::UtcNow - $measure.taken).TotalSeconds -gt $GuardMaxAge -or -not $running.Count) { Update-Measure }
                if (-not (Test-Fits $b)) {
                    if (-not $running.Count) {
                        $diskFail = "$($b.id) needs $(Format-GB $b.disk_peak_bytes) at its peak, and the size guard leaves $(Format-GB ([math]::Min($measure.warn - (Get-DiskUse), $measure.free - $measure.free_warn))) under its warning lines"
                        "$(Get-Utc) FAIL disk: $diskFail"
                        $failedAny = $true
                    }
                    # Plan order: a later build does not overtake one that waits for room.
                    break
                }
            }
            $ctx.SourceOf = Get-PayloadMap $b $results
            $b.consumed_payload_sha256 = @{}
            foreach ($path in $ctx.SourceOf.Keys) {
                $b.consumed_payload_sha256[$path] = (Get-FileHash -LiteralPath $ctx.SourceOf[$path] -Algorithm SHA256).Hash
            }
            # Keep failed/interrupted attempts and their job/result receipts. Never overwrite a prior log.
            $logDir = "$($b.log_dir)-$([DateTime]::UtcNow.ToString('yyyyMMddTHHmmssfffffffZ'))-$([Guid]::NewGuid().ToString('N'))"
            $b.log_dir = $logDir
            # Revoke the old ok receipt durably BEFORE removing even one old output. A crash from here on leaves
            # this row non-reusable, while successful siblings remain reusable in the same checkpoint.
            $results[$b.id] = [ordered]@{ id = $b.id; status = 'running'; started_utc = Get-Utc
                definition = $b; log_dir = $logDir; outputs = @() }
            $state[$b.id] = 'running'
            Save-BuildCheckpoint
            New-Item -ItemType Directory -Force $logDir | Out-Null
            if (Test-Path -LiteralPath $b.artifact) { Remove-Item -LiteralPath $b.artifact -Recurse -Force }
            $jobFile = Join-Path $logDir 'job.json'
            Write-Json $jobFile ([ordered]@{ build = $b; manifest = $Manifest; root = $Root; repo = $repo; lock = $lock; tools = $tools
                    payload = $ctx.SourceOf; version = $planData.version; package_cache = $PackageCache; quality_cache = $qualityCache
                    compiler_cache = [bool]$CompilerCache; python = $python
                    build_release_set = $buildReleaseSet; recipe_repository = $planData.recipe_repository; keep = [bool]$Keep; log_dir = $logDir
                    parent_pid = $PID; parent_start_ticks = $schedulerStartTicks })
            $argLine = "-NoProfile -File `"$PSCommandPath`" -Job `"$jobFile`""
            $p = Start-Process -FilePath $shell -ArgumentList $argLine -NoNewWindow -PassThru `
                -RedirectStandardOutput (Join-Path $logDir 'job.log') -RedirectStandardError (Join-Path $logDir 'job-error.log')
            $null = $p.Handle     # keeps the handle, so the exit code is there after the process ends
            $running[$b.id] = [pscustomobject]@{ build = $b; process = $p; started = [DateTime]::UtcNow; peak = [long]0; at_measure = [long]0 }
            $state[$b.id] = 'running'
            $slotsUsed += $b.slots
            "$(Get-Utc) start $($b.id) ($($b.slots) slot(s), $($b.jobs) jobs, peak $(Format-GB $b.disk_peak_bytes), disk $(Format-GB (Get-DiskUse)) of $(Format-GB $measure.warn) reserved)"
            $report.disk.peak_used_estimate = [math]::Max([long]$report.disk.peak_used_estimate, [long](Get-DiskUse))
        }
        if (-not $running.Count -and ($diskFail -or -not @($state.Values | Where-Object { $_ -eq 'pending' }).Count)) { break }
        # The size of each running build, at most every 15 s: the report's peak, and the reservation after a measurement.
        if (([DateTime]::UtcNow - $lastSample).TotalSeconds -ge 15) {
            foreach ($r in $running.Values) { $r.peak = [math]::Max($r.peak, (Get-TreeBytes $r.build.dirs.work)) }
            $lastSample = [DateTime]::UtcNow
        }
        Start-Sleep -Milliseconds 500
    }
} finally {
    # Preserve work trees if a worker could still be using them. The next attempt checks its exact identity.
    $unstopped = @{}
    foreach ($id in @($running.Keys)) {
        if (-not (Stop-SetWorker $running[$id].process $id)) { $unstopped[$id] = $true }
    }
    foreach ($id in @($results.Keys)) {
        if ($results[$id].status -eq 'running') {
            $results[$id].status = if ($unstopped.ContainsKey($id)) { 'running' } else { 'interrupted' }
            $results[$id].error = if ($unstopped.ContainsKey($id)) { 'worker termination not confirmed; preserved work trees and log_dir require recovery' }
                else { 'scheduler ended before this attempt was harvested; see its preserved log_dir' }
        }
    }
    Save-BuildCheckpoint 'interrupted'
    if (-not $Keep -and -not $unstopped.Count) {
        try { Remove-Trees $ctx } catch { "trees: $($_.Exception.Message)" }
        if ((Test-Path -LiteralPath $Work) -and -not @(Get-ChildItem -LiteralPath $Work -Force).Count) { Remove-Item -LiteralPath $Work -Force }
    }
}

# ---------------------------------------------------------------------------------------------------------------
# The report and the rows.
$report.builds = @(Get-ReportBuilds $results)
$report.finished_utc = Get-Utc
$report.seconds = [int]([DateTime]::UtcNow - $started).TotalSeconds
$report.status = if ($failedAny) { 'failed' } else { 'ok' }
if ($diskFail) { $report.disk.failure = $diskFail }
Write-Json $reportFile $report
$rowArgs = @($buildReleaseSet, 'rows', '--plan', $planFile, '--report', $reportFile, '--write', $rowsFile)
if ($Compare) { $rowArgs += @('--compare', [IO.Path]::GetFullPath($Compare)) }
if ($MergeInto) { $rowArgs += @('--merge', [IO.Path]::GetFullPath($MergeInto), '--merged', (Join-Path $Out 'release-sources.json')) }
& $python @rowArgs
$rowsCode = $LASTEXITCODE
$rowsDoc = Read-Json $rowsFile
$report.rows = [ordered]@{ file = $rowsFile; count = @($rowsDoc.files).Count; compare = $rowsDoc.compare; notes = $rowsDoc.notes }
if ($rowsCode -ne 0) { $report.status = 'failed' }
if ($Register -and $report.status -eq 'ok') {
    # BD-565: the flavour gate on the source pins of both flavours, on the pins this registration would write and
    # before it writes them. Without it a declaration that the new pins no longer match (tools\quality\flavour_gate.json)
    # reaches release-sources.json, is committed and pushed, and only the package round finds it: tester.39v7 round 1
    # stopped at the gate with 20 failures. The pins are not in release-sources.json yet, so the merged copy that
    # -MergeInto writes stands in for it (refresh_sources only rewrites prose, and rebind_configs moves .config rows,
    # which the gate does not read, so the copy pins the same files the registration will).
    $registeredSources = Join-Path $PSScriptRoot 'release-sources.json'
    $previewSources = Join-Path $Out 'register-preview-sources.json'
    $previewOut = & $python @($buildReleaseSet, 'rows', '--plan', $planFile, '--report', $reportFile,
        '--write', (Join-Path $Out 'register-preview.rows.json'), '--merge', $registeredSources,
        '--merged', $previewSources) 2>&1
    $registerFailures = [Collections.Generic.List[string]]::new()
    if ($LASTEXITCODE -ne 0) {
        $previewOut | ForEach-Object { "  $_" }
        $registerFailures.Add("the pins of this registration could not be merged into a copy of $registeredSources (the lines above)")
    } else {
        Import-Module (Join-Path $PSScriptRoot 'ReleasePreflight.psm1') -Force
        foreach ($regFlavour in @('release', 'lab')) {
            foreach ($line in @(Get-SourceFlavourFailures -Repo $repo -Root $Root -Manifest $previewSources `
                        -Flavour $regFlavour -Selection (Join-Path $Out "register-selected-sources-$regFlavour.json") `
                        -GateOut (Join-Path $Out "register-flavour-gate-$regFlavour") -Python $python)) {
                $registerFailures.Add($line)
            }
        }
    }
    if ($registerFailures.Count) {
        Format-PreflightFailures $registerFailures 'the registration'
        'the rows are not registered: fix the pins or the flavour declaration and run the set again'
        $report.status = 'failed'
        $report.register_refused = @($registerFailures)
    } else {
        # The registration edits this tree's release-sources.json; the package step (-Package) needs it committed and pushed.
        & $python $buildReleaseSet register --rows $rowsFile --sources $registeredSources --root $Root `
            --repo $repo --configs-out (Join-Path $Out 'configs') --receipt (Join-Path $Out 'register-receipt.json')
        if ($LASTEXITCODE -ne 0) { $report.status = 'failed' }
        $report.register = Join-Path $Out 'register-receipt.json'
        # The third-party list names the commit of each payload file, so the new rows change it. -Package refuses a list
        # that does not match release-sources.json; write it here, so that the same commit carries both files.
        if ($report.status -eq 'ok') {
            & $python -I (Join-Path $PSScriptRoot 'third_party_doc.py') --repo $repo --workspace $Root --write
            if ($LASTEXITCODE -ne 0) { $report.status = 'failed' }
        }
    }
}
Write-Json $reportFile $report
"build-release-set: $($report.status), $(@($report.builds | Where-Object { $_.status -eq 'ok' }).Count) of $($report.builds.Count) builds ok, $($report.rows.count) rows in $rowsFile, $($report.seconds) s (report $reportFile)"
exit $(if ($report.status -eq 'ok') { 0 } else { 1 })
