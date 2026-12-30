# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Builds the tester release package: one folder and its zip that a tester unpacks and runs (the setup window
# setup.exe, or files\install.cmd on the command line).
#
# Layout of the unpacked release: the top folder holds setup.exe and nothing else but one folder,
# files\, which holds the whole package (manifest.json, install.cmd and the other command-line entries, installer\,
# payload\, licenses\, the documents). files\ is therefore the package root that manifest.json describes and that
# every installer script works from, and setup.exe is the only file outside that list: manifest.json records it under
# "setup", so verify covers it too.
#
#   pwsh -File tools\release\build-release.ps1 -SetupApp <dir> [-Root <BC250_ROOT>] [-Out <dir>] [-Version <v>]
#
# -SetupApp is required from 0.7.216.100-tester.28 on: the output folder of tools\win\amdgpu_wddm_setup\build.ps1,
# whose own gates (unit tests, compile, fake-engine and render smokes) must have passed.
#
# Inputs are the artifacts listed in release-sources.json (registered lab drivers, control application, tools,
# licence texts), each refused unless its SHA256 matches. The AMD GPU firmware is not packaged: manifest.json carries
# its pinned list (tools/firmware/cyan_skillfish2.json) and the installer downloads it. The KMD package is re-signed with the release test certificate
# (new-release-cert.ps1, private key in a private directory outside the repository, never copied): the .sys gets the release
# signature in place of the lab one (its code and its Authenticode hash do not change), Inf2Cat makes a new catalog,
# and the catalog is signed. The package holds the public .cer only.
# manifest.json lists every file of the package with its SHA256, and every installed component with its role,
# install location, file version and SHA256 (the control application reads it from the install root).
# Gates: the work ledger (every check rule, plus no finished but unlanded work for a component of this release;
# the tool is -LedgerTool, or the tool directory of the workspace; override with -AllowLedgerDebt
# -LedgerDebtReason, or -NoLedger -NoLedgerReason in a workspace without the
# ledger; manifest.json records which of the three happened), every source hash, the provenance of every payload file
# (provenance.py: a published commit and a recipe, or a download record; -RebuildCheck also rebuilds the files with
# rebuild-check.ps1 and compares the bytes; -NoProvenance -NoProvenanceReason builds a lab candidate from a work tree
# whose commits are not published yet, and manifest.json records that), signer of .sys and .cat = the release certificate, no private-key material in the
# package, the OpenGL ICD payload (BD-076: every architecture of opengl_icd.architectures is carried, and each of its
# files is an image of the right machine that exports every Drv entry point), every installer script parses under
# Windows PowerShell 5.1, every form of cli-commands.json answered by the
# packaged CLI, the guide character's art in the packaged control application (nine expressions at both sizes) and in
# the setup window (the expressions its own screens reach), under the names of the repository's own
# map, the marker guard (no fix lost its comment on the way into this release: test-marker-guard.ps1) and the
# kernel compile (driver\kmd and driver\shim build with the WDK of this workspace: test-kmd-compile.ps1), and the Full
# profile of the quality suite. Its RADV gates read the trees that BC250_RADV_SOURCE and BC250_RADV_BUILD name and refuse
# without them: build-release-set.ps1 -Package sets both, a package built by hand needs them in its environment. Nothing
# here opens a window: child processes run with CreateNoWindow and redirected output.
[CmdletBinding()]
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { Split-Path (Split-Path (Split-Path $PSScriptRoot)) }),
    [string]$Out,
    [string]$DriverVer = '',                   # optional assertion of the mapped Windows INF quad; derived from Version
    [string]$Version = '0.7.216.100-tester.21',
    [ValidateSet('release','lab')][string]$Flavour = 'release',
    [string]$KitVersion = '10.0.26100.0',
    [string]$FirmwareDir,                        # exact pinned inputs for Inf2Cat, never copied into the public ZIP
    [string]$SubmissionCab,                      # unsigned CAB for EV signing; includes the complete INF payload
    [string]$KmdPdb,                             # matching symbols for submission, never installed as driver files
    [bool]$MockAttestation = $true,               # embed our signature on every driver PE until Partner Center signs it
    [ValidateSet('pinned-test','system')][string]$ExpectedSigningRoot = 'pinned-test',
    [string]$UserModeSignerThumbprint,           # BD-160: a code-signing certificate of the Windows store (the EV certificate) for the files outside the driver package, the single-file setup and the submission CAB; absent: the test certificate
    [string]$TimestampUrl,                       # required with -UserModeSignerThumbprint: the RFC 3161 time stamp server of that certificate's issuer
    [string]$SetupApp,                           # required: the built setup window (build.ps1 output), copied to the top folder as setup.exe
    [switch]$AllowLedgerDebt,                    # build although finished work for a release component is unlanded
    [string]$LedgerDebtReason,                   # required with -AllowLedgerDebt: recorded in the build log and manifest
    [string]$LedgerTool,                         # the work ledger tool of this workspace; absent: the tool directory of the workspace (LedgerGate.psm1)
    [switch]$NoLedger,                           # build in a workspace that has no work ledger at all
    [string]$NoLedgerReason,                     # required with -NoLedger: recorded in the build log and manifest
    [switch]$NoProvenance,                       # lab candidate: build although the payload commits are not published yet
    [string]$NoProvenanceReason,                 # required with -NoProvenance: recorded in the build log and manifest
    [string]$BuildRecords,                       # directory of the component builds' recipe.json: the gate then refuses a build from a tree that was not clean
    [switch]$RebuildCheck,                       # also rebuild every payload file that claims a bit-identical rebuild (slow)
    [switch]$ReuseOut,                           # build into an -Out that already holds files (an incremental rebuild of the same version)
    [string]$EfiKitDir,                          # optional signed Nagi EFI + CKS kit folder (package-efi-kit.ps1 output) staged into payload\efi\
    [switch]$RequireEfiKit,                      # fail closed unless -EfiKitDir and all payload\control\nagi-usb\ assets are staged (required for USB-enabled release installers)
    [string]$UpdateMinInstalled                  # the oldest installed release that may take this update (nagi-update.json min_installed); default: release-sources.json supersedes.release
)
# Release and provenance rebuilds always execute the gates, including nested analysis.
$env:BC250_GATE_NOCACHE = '1'
$ErrorActionPreference = 'Stop'
if ($Flavour -eq 'lab' -and $SubmissionCab) { throw 'a lab package cannot be submitted for attestation' }
if (-not $MockAttestation -and -not $NoProvenance) { throw 'release builds require mock-attestation signatures until Partner Center supplies the package' }
. (Join-Path $PSScriptRoot 'headless.ps1')
$repo = Split-Path (Split-Path $PSScriptRoot)
# The setup window is the default entry of an ordinary user, so a package without it is not a release.
if (-not $SetupApp) { throw '-SetupApp is required: build the setup window with tools\win\amdgpu_wddm_setup\build.ps1 -Out <dir> and pass that folder' }
if (-not (Test-Path -LiteralPath (Join-Path $SetupApp 'amdgpu_wddm_setup.exe'))) { throw "-SetupApp ${SetupApp}: no amdgpu_wddm_setup.exe" }
# Validates an optional -EfiKitDir (package-efi-kit.ps1 output): no private-key material, full SB/CKS kit with
# exactly one {GUID}.cip policy file, and a sound Authenticode signature on bc250-stage.efi (allows self-signed P6
# UnknownError with SignerCertificate, rejects NotSigned / HashMismatch / Incompatible / NotSupportedFileFormat).
function Assert-EfiKitDir([string]$Dir) {
    if (-not (Test-Path -LiteralPath $Dir -PathType Container)) { throw "-EfiKitDir not found: $Dir" }
    $badKit = @(Get-ChildItem -LiteralPath $Dir -Recurse -File | Where-Object { $_.Extension -in '.pfx', '.pass', '.pem', '.key', '.p12', '.pvk' })
    if ($badKit.Count) { throw "-EfiKitDir contains private-key material: $($badKit.FullName -join ', ')" }
    $missingKit = @()
    # LICENSE-EFI-TPM.md holds the additional terms of the loader and of the TPM module, CONTENTS.md says
    # what the kit holds, and kit-manifest.json holds the hash of each file. Whoever gets a copy of the
    # loader gets those texts, so a kit without them is not a kit (package-efi-kit.ps1 writes all three).
    foreach ($reqKit in @('bc250-stage.efi', 'pk.esl', 'kek.esl', 'db.esl', 'dbx.esl',
                          'LICENSE-EFI-TPM.md', 'CONTENTS.md', 'kit-manifest.json')) {
        if (-not (Test-Path -LiteralPath (Join-Path $Dir $reqKit) -PathType Leaf)) { $missingKit += $reqKit }
    }
    $cipRx = '^\{[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}\}\.cip$'
    $allCips = @(Get-ChildItem -LiteralPath $Dir -Filter '*.cip' -File -ErrorAction SilentlyContinue | Sort-Object Name)
    $badCips = @($allCips | Where-Object { $_.Name -notmatch $cipRx })
    if ($badCips.Count) {
        throw "-EfiKitDir contains malformed .cip filename(s) (expected {GUID}.cip): $(($badCips | ForEach-Object { $_.Name }) -join ', ')"
    }
    if ($allCips.Count -eq 0) { $missingKit += '{PolicyID}.cip' }
    if ($missingKit.Count) { throw "-EfiKitDir incomplete ($Dir): missing $($missingKit -join ', ')" }
    if ($allCips.Count -gt 1) {
        throw "-EfiKitDir must contain exactly 1 {GUID}.cip policy file, found $($allCips.Count): $(($allCips | ForEach-Object { $_.Name }) -join ', ')"
    }
    $dbxSize = (Get-Item -LiteralPath (Join-Path $Dir 'dbx.esl')).Length
    if ($dbxSize -lt 76) {
        throw "-EfiKitDir dbx.esl is smaller than 76 bytes ($dbxSize bytes; BD-386 non-empty invariant violated)"
    }
    # The terms in the kit are the text of this repository. The comparison takes the line endings out of
    # the question, as EfiStage.TermsFileIsTheTerms does, so a checkout on either system passes.
    $termsRepo = Join-Path $repo 'LICENSE-EFI-TPM.md'
    if (-not (Test-Path -LiteralPath $termsRepo -PathType Leaf)) { throw "LICENSE-EFI-TPM.md not found: $termsRepo" }
    $saidTerms = @{}
    foreach ($pair in @(@('kit', (Join-Path $Dir 'LICENSE-EFI-TPM.md')), @('repository', $termsRepo))) {
        $bytes = [IO.File]::ReadAllBytes($pair[1])
        $lf = New-Object System.Collections.Generic.List[byte]
        for ($bi = 0; $bi -lt $bytes.Length; $bi++) {
            if ($bytes[$bi] -eq 13 -and $bi + 1 -lt $bytes.Length -and $bytes[$bi + 1] -eq 10) { continue }
            $lf.Add($bytes[$bi])
        }
        $sha = [Security.Cryptography.SHA256]::Create()
        try { $saidTerms[$pair[0]] = [BitConverter]::ToString($sha.ComputeHash($lf.ToArray())).Replace('-', '') }
        finally { $sha.Dispose() }
    }
    if ($saidTerms['kit'] -ne $saidTerms['repository']) {
        throw "-EfiKitDir LICENSE-EFI-TPM.md does not hold the terms of this repository ($Dir)"
    }
    $stageSrc = Join-Path $Dir 'bc250-stage.efi'
    $stageSig = Get-AuthenticodeSignature -LiteralPath $stageSrc
    if (-not $stageSig -or -not $stageSig.SignerCertificate -or
        $stageSig.Status -in @('NotSigned', 'HashMismatch', 'Incompatible', 'NotSupportedFileFormat')) {
        throw "-EfiKitDir bc250-stage.efi must carry a sound Authenticode signature (status=$($stageSig.Status)): $stageSrc"
    }
    return $allCips[0]
}
if ($RequireEfiKit -and [string]::IsNullOrWhiteSpace($EfiKitDir)) {
    throw '-RequireEfiKit requires -EfiKitDir (signed Nagi EFI + Secure Boot ESL + CKS .cip kit) so setup.exe can create Nagi Windows 11 USB sticks'
}
if ($EfiKitDir) {
    $EfiKitDir = [IO.Path]::GetFullPath($EfiKitDir)
    [void](Assert-EfiKitDir $EfiKitDir)
}
if (-not $Out) { $Out = Join-Path $Root 'scratch\release\out' }
# An -Out that already holds the output of an earlier run is refused here, in the first second, and by name. Two
# things went wrong in train b34 rc4 without this: the quality suite failed 5 minutes in, deep inside app-route-lib
# ("Fresh (empty) directory required", that gate's own rule, which stays), and a second run would have mixed its
# gate receipts and its package tree with the ones before it. -ReuseOut is for an incremental rebuild of the same
# version into the same folder; a candidate always gets a folder of its own.
if (-not $ReuseOut -and (Test-Path -LiteralPath $Out)) {
    $left = @(Get-ChildItem -LiteralPath $Out -Force)
    if ($left.Count) {
        throw ("-Out $Out is not empty: $($left.Count) entr$(if ($left.Count -eq 1) { 'y' } else { 'ies' }), " +
               "for example '$($left[0].Name)'. Remove that folder and run again, so that no file of an earlier " +
               'build reaches this package, or pass -ReuseOut to build into it as it is.')
    }
}
$name = "amdgpu-wddm-tester-$Version"
if ($Flavour -eq 'lab') { $name += '-lab' }
$pkgRoot = Join-Path $Out $name      # what the zip unpacks to: setup.exe and files\
$pkg = Join-Path $pkgRoot 'files'    # the package root: manifest.json and everything the installer reads
$zip = "$pkgRoot.zip"
# Two paths of the manifest, each read once and passed on, so that no gate resolves one for itself and judges
# another build than this one:
#   $manifestPath  the whole manifest of the release, both flavours. Every gate that judges the RELEASE reads it
#                  (the commit check below, the work ledger): a row of the other flavour is still a row of this
#                  release, and a ledger entry is not per flavour, so given the subset the ledger would call the
#                  other flavour's integrations unlanded and the build would refuse for the wrong reason.
#   $sourcesPath   the rows this build stages, the subset the flavour selects.
$pythonExe = (Get-Command python -ErrorAction SilentlyContinue).Source
if (-not $pythonExe) { throw 'python is not on PATH: the flavour selection, the commit check and the ledger gate cannot run' }
[void][IO.Directory]::CreateDirectory($Out)
# The gates below read this repository as it is on disk, and the package names its commit (BD-263). So the tree must
# be clean, and it must not change before the last gate has read it. A lab candidate (-NoProvenance) is built from a
# work tree on purpose: its dirty entries go into the record, and its tree must still stay the same.
Import-Module (Join-Path $PSScriptRoot 'TreeState.psm1') -Force
# The three checks that build-release-set.ps1 also runs before a package round starts (BD-603, BD-565).
Import-Module (Join-Path $PSScriptRoot 'ReleasePreflight.psm1') -Force
$treeScratch = Join-Path $Out 'tree-state'
$treeAtStart = Get-TreeState $repo $treeScratch
Assert-TreeClean $treeAtStart $(if ($NoProvenance) { $NoProvenanceReason })
"recipe tree: $($treeAtStart.head)$(if (-not $treeAtStart.clean) { ", $($treeAtStart.entries.Count) uncommitted entries (lab candidate)" } else { ', clean' })"
$manifestPath = Join-Path $PSScriptRoot 'release-sources.json'
$sourcesPath = Join-Path $Out ("selected-sources-$Flavour.json")
# BD-167: the flavour selection, and the flavour gate on the files its rows pin, before anything is copied. The
# package scan at the end of this script judges the same rule, but only after the whole build; rc1 to rc4 of
# tester.31 pinned lab-flavour builds in nineteen release rows and nothing refused them until the pins were read by
# hand. This arm refuses the selection itself, and names the payload slot of every row whose file carries a name of
# the other flavour. build-release-set.ps1 runs the same check at the start of a package round and at -Register
# (BD-603, BD-565, ReleasePreflight.psm1); this one stays, so a direct call of this script still fails closed.
$pinFailures = @(Get-SourceFlavourFailures -Repo $repo -Root $Root -Manifest $manifestPath -Flavour $Flavour `
    -Selection $sourcesPath -GateOut (Join-Path $Out 'flavour-gate-sources') -Python $pythonExe)
if ($pinFailures.Count) { throw ($pinFailures -join "`n") }
$sources = Get-Content -LiteralPath $sourcesPath -Raw | ConvertFrom-Json
foreach ($requiredStateFile in @('payload/kmd/amdgpu-state.bin','payload/tools/amdgpu-state-installer.exe')) {
    if (@($sources.files | Where-Object {$_.path -ceq $requiredStateFile}).Count -ne 1) {
        throw "release-sources.json must pin exactly one $requiredStateFile from the state migration build"
    }
}
$secrets = Join-Path $Root 'secrets\release'
$pfx = Join-Path $secrets 'amdgpu-wddm-release.pfx'
$cer = Join-Path $secrets 'amdgpu-wddm-release.cer'
$passFile = Join-Path $secrets 'amdgpu-wddm-release.pass'
foreach ($f in $pfx, $cer, $passFile) { if (-not (Test-Path -LiteralPath $f)) { throw "missing ${f}: run tools\release\new-release-cert.ps1 once" } }
$wdk = Join-Path $Root 'toolchain\nuget\microsoft.windows.wdk.x64\c'
$sdk = Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c'
$signtool = Join-Path $sdk "bin\$KitVersion\x64\signtool.exe"
$inf2cat = Join-Path $wdk "bin\$KitVersion\x86\Inf2Cat.exe"
$infverif = Join-Path $wdk "tools\$KitVersion\x64\InfVerif.exe"
foreach ($t in $signtool, $inf2cat, $infverif) { if (-not (Test-Path -LiteralPath $t)) { throw "missing tool $t" } }
# BD-160: the signer of the files outside the driver package (user-mode-signing.ps1). A publisher certificate that
# cannot sign (absent, no private key, not for code signing, expired, no time stamp server, a lab flavour) stops the
# build here, before anything is built.
. (Join-Path $PSScriptRoot 'user-mode-signing.ps1')
$userSigner = Get-UserModeSigner -Thumbprint $UserModeSignerThumbprint -TimestampUrl $TimestampUrl -Flavour $Flavour `
    -TestThumbprint (New-Object Security.Cryptography.X509Certificates.X509Certificate2 -ArgumentList $cer).Thumbprint
'user-mode signer: {0} {1}{2}' -f $userSigner.mode, $userSigner.thumbprint,
    $(if ($userSigner.mode -eq 'store') { " ($($userSigner.subject), $($userSigner.store)\My, time stamp $($userSigner.timestamp_url))" } else { ' (the test certificate)' })
# Every full commit id release-sources.json names, in a field and inside a text, is an object of a checkout of its
# repository (provenance.py commits). This runs for a lab candidate as well, which is the point: -NoProvenance takes
# the whole provenance gate off, and train b34 then carried a commit that no object of this repository is
# (97b0f39e3bb9..., 24 times, while the head was 97b0f39ebc04...; both read 97b0f39e in the short form) through four
# candidates. Publication is not asked here, only existence, so a work-tree candidate passes it.
Write-Host 'commits'
$r = Invoke-Headless -File $pythonExe -Arguments @((Join-Path $PSScriptRoot 'provenance.py'), 'commits',
    '--sources', $manifestPath, '--root', $Root,
    '--repo', (Split-Path (Split-Path $PSScriptRoot))) -TimeoutSeconds 300
$r.text -split "`r?`n" | Where-Object { $_ -match '^(FAIL|\s+note:|commits:)' } | ForEach-Object { "  $($_.Trim())" }
if ($r.code -ne 0) { throw 'release-sources.json names a commit that is in no checkout of its repository (see above)' }
# The package carries docs\testing\THIRD-PARTY.md. Its commits are the commits of release-sources.json and of the
# submodules of those builds (tester.33 shipped it with the commits of tester.32).
Write-Host 'third-party list'
$r = Invoke-Headless -File $pythonExe -Arguments @((Join-Path $PSScriptRoot 'third_party_doc.py'),
    '--sources', $manifestPath, '--workspace', $Root,
    '--repo', (Split-Path (Split-Path $PSScriptRoot))) -TimeoutSeconds 300
$r.text -split "`r?`n" | Where-Object { $_ -match '^(FAIL|third-party-doc)' } | ForEach-Object { "  $($_.Trim())" }
if ($r.code -ne 0) { throw 'docs\testing\THIRD-PARTY.md does not name the commits of release-sources.json (see above; tools\release\third_party_doc.py --write)' }

# Licence gate of the Direct3D 12 engine (ADR 0023; tools\quality\engine_licence.py). The PDB next to
# each built amdgpu_wddm_vkd3d.dll holds the source file of every object file, so it says what the linker took, and
# each of those files is read at the commit that its repository pins. A file of ours under the project licence alone,
# or a file of another author with a change line of ours that names that licence, cannot be in a binary under the GNU
# LGPL 2.1: point 2 of that licence asks that the whole of the work is under its terms. A missing PDB and an unknown
# pin are refusals of their own, because then nothing can say what the binary holds.
Write-Host 'engine licence'
$pdbUtil = @(Get-ChildItem -LiteralPath (Join-Path $Root 'toolchain') -Directory -Filter 'llvm-*' -ErrorAction SilentlyContinue |
    Sort-Object Name | ForEach-Object { Join-Path $_.FullName 'bin\llvm-pdbutil.exe' } |
    Where-Object { Test-Path -LiteralPath $_ }) | Select-Object -Last 1
$engineArgs = @((Join-Path $repo 'tools\quality\engine_licence.py'),
    '--sources', $sourcesPath, '--workspace', $Root, '--repo', $repo,
    '--out', (Join-Path $Out 'engine-inputs.json'))
if ($pdbUtil) { $engineArgs += @('--pdbutil', $pdbUtil) }
$r = Invoke-Headless -File $pythonExe -Arguments $engineArgs -TimeoutSeconds 900
$r.text -split "`r?`n" | Where-Object { $_ -match '^(FAIL|engine-licence|\s+\S+:)' } | ForEach-Object { "  $($_.Trim())" }
if ($r.code -ne 0) { throw 'the Direct3D 12 engine holds a source file whose terms the GNU LGPL 2.1 forbids, or its inputs cannot be read (see above)' }

# Licence gate of the forks (ADR 0023; tools\quality\fork_licences.py). The scope of a fork is the
# difference against its upstream base, and the classification of each file of that difference is written at one
# commit. This step holds that commit against the commit that this package is built from: a checkout that stands
# elsewhere, a change that is not committed, or a classification of another commit all mean that the licence
# statements of the fork answer for other bytes than the ones in the package.
Write-Host 'fork licences'
$r = Invoke-Headless -File $pythonExe -Arguments @((Join-Path $repo 'tools\quality\fork_licences.py'),
    '--sources', $sourcesPath, '--workspace', $Root, '--repo', $repo) -TimeoutSeconds 900
$r.text -split "`r?`n" | Where-Object { $_ -match '^(FAIL|fork-licences|licence_tags)' } | ForEach-Object { "  $($_.Trim())" }
if ($r.code -ne 0) { throw 'a fork of this package is not classified at the commit that the package is built from (see above; tools\quality\licence_origin.py writes the classification)' }

# Work ledger gate: a release must not ship a component whose finished fix is still unlanded,
# and must not be cut over a ledger that hides new work or claims a landing nobody can verify
# (the checker runs every rule in release mode). The ledger is a local file of the workspace
# (BC250_ROOT), so none of its contents reach the package or the public repository.
# The gate is never skipped silently: without the checker the build stops unless -NoLedger
# states why, and a failing gate needs -AllowLedgerDebt with a reason. manifest.json records
# which of the three happened, so the package itself says whether it was gated.
# The path comes from the one place that answers the question for the set build, its package round and this script
# (LedgerGate.psm1), so that -LedgerTool reaches every gate of a release and no script writes the path again.
Import-Module (Join-Path $PSScriptRoot 'LedgerGate.psm1') -Force
$ledgerChecker = Resolve-LedgerTool -Root $Root -Tool $LedgerTool
$script:ledgerGate = 'enforced'
$script:ledgerGateReason = ''
if (-not (Test-Path -LiteralPath $ledgerChecker)) {
    if (-not $NoLedger) {
        throw ("work ledger: no $ledgerChecker in this workspace (BC250_ROOT=$Root). The gate is " +
               "required: point -Root at the workspace, give -LedgerTool <path>, or build with " +
               "-NoLedger -NoLedgerReason '<why>'.")
    }
    if (-not $NoLedgerReason) { throw '-NoLedger needs -NoLedgerReason "<why this build has no ledger>"' }
    $script:ledgerGate = 'absent'
    $script:ledgerGateReason = $NoLedgerReason
    Write-Host "work ledger: NO LEDGER in this workspace, gate skipped by -NoLedger"
    Write-Host "work ledger: reason: $NoLedgerReason"
} else {
    Write-Host "work ledger: checking $Version against the release components"
    # The ledger counts a fork entry as landed only when its commit is an ancestor of a release pin, so it must
    # read the manifest of THIS build. Without the path it reads the published one, and every integration of this
    # train (BD-049, the draw path, the async engine) stays unlanded and the build refuses for the wrong reason.
    # The whole manifest, not the flavour's subset: both flavours ship from this one source line, and an entry
    # whose pin sits in the other flavour's rows is landed all the same.
    $ledgerOut = & python $ledgerChecker --root $Root check --release $Version --release-sources $manifestPath 2>&1
    $ledgerExit = $LASTEXITCODE
    $ledgerOut | ForEach-Object { "  $_" }
    if ($ledgerExit -gt 1) {
        # Exit 2 is a broken or missing ledger, not debt: -AllowLedgerDebt must not wave it through.
        throw ("work ledger: the checker failed with exit $ledgerExit (a malformed or missing " +
               "LEDGER.json, or no python). Fix the ledger: this is not release debt.")
    }
    if ($ledgerExit -ne 0) {
        if (-not $AllowLedgerDebt) {
            throw ("work ledger: finished but unlanded work serves a component of this release, or the " +
                   "ledger itself is inconsistent (see the lines above). Land it, or build with " +
                   "-AllowLedgerDebt -LedgerDebtReason '<why>'.")
        }
        if (-not $LedgerDebtReason) {
            throw '-AllowLedgerDebt needs -LedgerDebtReason "<why this release ships with unlanded work>"'
        }
        $script:ledgerGate = 'debt-accepted'
        $script:ledgerGateReason = $LedgerDebtReason
        Write-Host "work ledger: DEBT ACCEPTED for $Version by -AllowLedgerDebt"
        Write-Host "work ledger: reason: $LedgerDebtReason"
        Write-Host "work ledger: accepted at $([DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')) UTC"
    } else {
        Write-Host 'work ledger: clean: no unlanded work for any component of this release'
    }
}

$resolvedOut = [IO.Path]::GetFullPath($Out).TrimEnd('\')
foreach ($ownedOutput in $pkgRoot,$zip) {
    if (-not [string]::Equals((Split-Path ([IO.Path]::GetFullPath($ownedOutput))), $resolvedOut, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'release output escaped the chosen output directory'
    }
}
if (Test-Path -LiteralPath $pkgRoot) { Remove-Item -LiteralPath $pkgRoot -Recurse -Force }
if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
[void][IO.Directory]::CreateDirectory($pkg)

Write-Host "sources ($(@($sources.files).Count))"
foreach ($f in $sources.files) {
    $src = Join-Path $Root ($f.source -replace '/', '\')
    $h = (Get-FileHash -LiteralPath $src -Algorithm SHA256).Hash
    if ($h -ne $f.sha256) { throw "source hash mismatch: $($f.source) is $h, release-sources.json says $($f.sha256)" }
    $dst = Join-Path $pkg ($f.path -replace '/', '\')
    [void][IO.Directory]::CreateDirectory((Split-Path $dst))
    Copy-Item -LiteralPath $src -Destination $dst
    '  {0}  {1,-12} {2}' -f $h.Substring(0, 8), $f.component, $f.path
}
# Provenance gate (provenance.py): every payload file names the published commit and the recipe it was built from,
# or the download it came from, and the gate checks it offline. -RebuildCheck also builds those files again from
# their commits (rebuild-check.ps1) and compares the bytes; that takes hours with the Mesa builds, so it is off by
# default.
Write-Host 'provenance'
$pythonExe = (Get-Command python -ErrorAction SilentlyContinue).Source
if (-not $pythonExe) { throw 'python is not on PATH: the provenance gate cannot run' }
$provenanceArgs = @((Join-Path $PSScriptRoot 'provenance.py'), 'check', '--sources', $sourcesPath, '--flavour', $Flavour, '--root', $Root, '--repo', $repo)
# -BuildRecords: the directory that holds the recipe.json of every component build of this release. With it the
# gate also refuses a component whose source tree was not clean, which a commit id alone cannot show: one engine
# tree on the development PC was found carrying six modified files of another piece of work, and the bytes of
# such a build are in no commit.
if ($BuildRecords) {
    if (-not (Test-Path -LiteralPath $BuildRecords)) { throw "-BuildRecords $BuildRecords does not exist" }
    $provenanceArgs += @('--build-records', $BuildRecords)
}
# A lab candidate is built from a work tree on purpose: the lab test comes before the commit, so the
# commit that the payload rows would name does not exist yet and no remote-tracking branch can contain it. The gate
# is then off for this build, the reason is required, and manifest.json carries both, so a package that nobody could
# tie to published commits cannot look like a gated release. A shipping package is built again after the commit,
# with the gate on.
$script:provenanceGate = 'enforced'
$script:provenanceGateReason = ''
if ($NoProvenance) {
    if (-not $NoProvenanceReason) { throw '-NoProvenance needs -NoProvenanceReason "<why this build cannot name published commits>"' }
    $script:provenanceGate = 'skipped'
    $script:provenanceGateReason = $NoProvenanceReason
    Write-Host 'provenance: GATE OFF for this build by -NoProvenance. This package is a candidate, not a release.'
    Write-Host "provenance: reason: $NoProvenanceReason"
} else {
    $r = Invoke-Headless -File $pythonExe -Arguments $provenanceArgs -TimeoutSeconds 300
    $r.text
    if ($r.code -ne 0) { throw 'provenance: a payload file has no published commit, recipe or download record (see above)' }
}
if ($RebuildCheck) {
    $pwshExe = (Get-Process -Id $PID).Path
    $r = Invoke-Headless -File $pwshExe -Arguments @('-NoProfile', '-File', (Join-Path $PSScriptRoot 'rebuild-check.ps1'), '-Root', $Root, '-Sources', $sourcesPath, '-Report', (Join-Path $Out 'rebuild-check.json')) -TimeoutSeconds 21600
    $r.text
    if ($r.code -ne 0) { throw 'rebuild check: a payload file that claims a bit-identical rebuild did not rebuild to its bytes (see above)' }
}
# The D3D11 shell refuses an engine or ICD whose SHA-256 differs from its caps record (adapter-config.h,
# AdapterConfigRecord2: engine_sha256 at byte 68, icd_sha256 at byte 100) before it loads them. b15 shipped a new ICD
# with the old record and every D3D11 device failed (ERROR_CRC): check each record against its siblings here.
foreach ($cfg in Get-ChildItem -LiteralPath (Join-Path $pkg 'payload') -Recurse -File -Filter 'amdgpu_wddm_d3d11.config') {
    $raw = [IO.File]::ReadAllBytes($cfg.FullName)
    if ($raw.Length -ne 132 -or [BitConverter]::ToUInt32($raw, 0) -ne 0x4334314D) { throw "$($cfg.FullName): not a 132-byte M14C caps record" }
    foreach ($pin in @(@{ name = 'amdgpu_wddm_dxvk.dll'; at = 68 }, @{ name = 'amdgpu_wddm_radv.dll'; at = 100 })) {
        $want = -join ($raw[$pin.at..($pin.at + 31)] | ForEach-Object { $_.ToString('X2') })
        $have = (Get-FileHash -LiteralPath (Join-Path $cfg.DirectoryName $pin.name) -Algorithm SHA256).Hash
        if ($want -ne $have) { throw "$($cfg.FullName) pins $($pin.name) $($want.Substring(0, 8)), the package has $($have.Substring(0, 8)): regenerate the record (tools/build/write-umd-config.py)" }
    }
    '  caps record {0} pins its engine and ICD' -f $cfg.FullName.Substring($pkg.Length + 1)
}

Write-Host 'installer and documents'
# The logon tasks' scripts: the confirmation also writes the running-release witness (release-witness.ps1), and
# start-window.ps1 is the window task's own script (BD-080), which the logged-on user runs with their own rights.
# nagi-update.ps1 is the update step at the end of each confirmation run (docs/design/self-update.md).
# compositor-cause.ps1 gives the cause line of a run that confirmed nothing (BD-389).
$taskScripts = @('start-confirm.ps1', 'start-confirm-core.ps1', 'families.ps1', 'compositor-cause.ps1', 'start-window.ps1', 'dwm-session.ps1', 'release-witness.ps1', 'version-identity.ps1', 'state-reader.ps1', 'nagi-update.ps1')
$inst = Join-Path $pkg 'installer'
[void][IO.Directory]::CreateDirectory($inst)
foreach ($f in Get-ChildItem -LiteralPath (Join-Path $PSScriptRoot 'installer') -File) {
    if ($f.Extension -eq '.cmd') { Copy-Item -LiteralPath $f.FullName -Destination $pkg } else { Copy-Item -LiteralPath $f.FullName -Destination $inst }
}
Copy-Item -LiteralPath (Join-Path $repo 'driver\families.json') -Destination (Join-Path $inst 'families.json')
# The installed copy of the start-confirm task runs from <install root>\tools next to bc250kmd_cli.exe.
foreach ($f in $taskScripts) { Copy-Item -LiteralPath (Join-Path $inst $f) -Destination (Join-Path $pkg "payload\tools\$f") }
Copy-Item -LiteralPath (Join-Path $repo 'driver\families.json') -Destination (Join-Path $pkg 'payload\tools\families.json')
# Source-owned scripts accompany every package, including installations without the control app.
. (Join-Path $PSScriptRoot 'installer\system-tuning.ps1')
. (Join-Path $PSScriptRoot 'system-tuning-manifest.ps1')
$tuningManifest = New-SystemTuningManifest -CoreModule (Join-Path $repo 'tools\win\system-tuning\SystemTuning.Core.psm1')
$tuningRows = @()
$tuningDestinations = @('payload/system-tuning')
if (Test-Path -LiteralPath (Join-Path $pkg 'payload\control')) { $tuningDestinations += 'payload/control/system-tuning' }
foreach ($destination in $tuningDestinations) {
    [void][IO.Directory]::CreateDirectory((Join-Path $pkg $destination))
    foreach ($tuningFile in $script:SystemTuningFiles) {
        Copy-Item -LiteralPath (Join-Path $repo "tools\win\system-tuning\$tuningFile") -Destination (Join-Path $pkg "$destination/$tuningFile")
        $tuningRows += [pscustomobject]@{ component = 'system-tuning'; path = "$destination/$tuningFile" }
    }
}
# The Nagi wallpaper: the obfuscated container next to the control application, which decodes
# it for each person (tools\win\amdgpu_wddm_control\art\wallpaper\PROVENANCE.md). No plain picture enters the
# package; the header and the SHA-256 of the picture inside are checked here, so a damaged file stops the build.
$wallpaperRows = @()
if (Test-Path -LiteralPath (Join-Path $pkg 'payload\control')) {
    $wpFile = Join-Path $repo 'tools\win\amdgpu_wddm_control\art\wallpaper\nagi-wallpaper.nwp'
    $wpBytes = [IO.File]::ReadAllBytes($wpFile)
    if ($wpBytes.Length -lt 44 -or [Text.Encoding]::ASCII.GetString($wpBytes, 0, 8) -ne 'NAGIWP01' -or [BitConverter]::ToUInt32($wpBytes, 40) -ne ($wpBytes.Length - 44)) { throw "$wpFile is not a whole Nagi wallpaper file" }
    $wpSha = [Security.Cryptography.SHA256]::Create()
    try {
        $wpKey = $wpSha.ComputeHash([Text.Encoding]::ASCII.GetBytes("Nagi's AMD Graphics Infrastructure"))
        $wpPlain = New-Object byte[] ($wpBytes.Length - 44)
        for ($wpAt = 0; $wpAt -lt $wpPlain.Length; $wpAt++) { $wpPlain[$wpAt] = $wpBytes[44 + $wpAt] -bxor $wpKey[$wpAt % 32] }
        if ([BitConverter]::ToString($wpSha.ComputeHash($wpPlain)) -ne [BitConverter]::ToString($wpBytes, 8, 32)) { throw "$wpFile`: the picture inside does not match its SHA-256" }
    } finally { $wpSha.Dispose() }
    Copy-Item -LiteralPath $wpFile -Destination (Join-Path $pkg 'payload\control\nagi-wallpaper.nwp')
    $wallpaperRows += [pscustomobject]@{ component = 'control'; path = 'payload/control/nagi-wallpaper.nwp' }
    '  wallpaper: payload\control\nagi-wallpaper.nwp, {0} bytes, the picture inside checked' -f $wpBytes.Length
}
# Nagi USB Windows 11 Installer Builder assets colocated beside the control application (docs/design/nagi-usb-installer.md).
$nagiUsbRows = @()
if (Test-Path -LiteralPath (Join-Path $pkg 'payload\control')) {
    $nagiUsbDest = Join-Path $pkg 'payload\control\nagi-usb'
    [void][IO.Directory]::CreateDirectory($nagiUsbDest)
    $existingSourcePaths = @{}
    foreach ($sf in $sources.files) {
        $existingSourcePaths[(([string]$sf.path) -replace '\\', '/').ToLowerInvariant()] = $true
    }
    $nagiUsbTextSources = @(
        @{ src = (Join-Path $repo 'tools\win\nagi-usb\New-NagiUsb.ps1'); name = 'New-NagiUsb.ps1' },
        @{ src = (Join-Path $repo 'tools\win\nagi-usb\NagiUsb.cs'); name = 'NagiUsb.cs' },
        @{ src = (Join-Path $repo 'tools\release\installer\EfiStage.cs'); name = 'EfiStage.cs' },
        @{ src = (Join-Path $repo 'tools\win\nagi-usb\winpe\winpe-launch.cmd'); name = 'winpe-launch.cmd' }
    )
    foreach ($nu in $nagiUsbTextSources) {
        $relPath = "payload/control/nagi-usb/$($nu.name)"
        if (-not $existingSourcePaths.ContainsKey($relPath.ToLowerInvariant())) {
            Copy-Item -LiteralPath $nu.src -Destination (Join-Path $nagiUsbDest $nu.name) -Force
            $nagiUsbRows += [pscustomobject]@{ component = 'control'; path = $relPath }
        }
    }
    # When payload/control/nagi-usb/nagi-winpe.exe is registered in release-sources.json, the source loop above
    # already copied and hashed it (required by package-identity.ps1 and symbols.py). Only fall back when absent.
    $winPeRelPath = 'payload/control/nagi-usb/nagi-winpe.exe'
    if (-not $existingSourcePaths.ContainsKey($winPeRelPath)) {
        $ctrlEntry = @($sources.files | Where-Object { $_.component -eq 'control' -and $_.path -like '*amdgpu_wddm_control.exe' } | Select-Object -First 1)
        if ($ctrlEntry.Count -eq 1 -and -not [string]::IsNullOrWhiteSpace([string]$ctrlEntry[0].source)) {
            $ctrlSourceAbs = Join-Path $Root (([string]$ctrlEntry[0].source) -replace '/', '\')
            $winPeCandidate = Join-Path (Split-Path -Parent $ctrlSourceAbs) 'nagi-usb\nagi-winpe.exe'
            if (Test-Path -LiteralPath $winPeCandidate -PathType Leaf) {
                Copy-Item -LiteralPath $winPeCandidate -Destination (Join-Path $nagiUsbDest 'nagi-winpe.exe') -Force
                $nagiUsbRows += [pscustomobject]@{ component = 'control'; path = $winPeRelPath }
            }
        }
    }
    if ($RequireEfiKit) {
        $missingUsb = @()
        foreach ($reqUsb in @('New-NagiUsb.ps1', 'NagiUsb.cs', 'EfiStage.cs', 'winpe-launch.cmd', 'nagi-winpe.exe')) {
            if (-not (Test-Path -LiteralPath (Join-Path $nagiUsbDest $reqUsb) -PathType Leaf)) { $missingUsb += $reqUsb }
        }
        if ($missingUsb.Count) {
            throw "-RequireEfiKit: payload\control\nagi-usb is missing required USB installer asset(s): $($missingUsb -join ', ')"
        }
    }
} elseif ($RequireEfiKit) {
    throw '-RequireEfiKit: payload\control is missing; cannot bundle payload\control\nagi-usb assets'
}
Copy-Item -LiteralPath (Join-Path $repo 'docs\testing\INSTALL.md') -Destination (Join-Path $pkg 'INSTALL.md')
# TESTERS.md is not shipped any more. It named one package version of its own ("0.7.199.100-tester.11") in every
# package up to tester.12, it read as the tester-facing note, and no gate held it to the release that carried it. The
# per-release RELEASE-NOTES.md below replaced it.
# Release notes (GUI plan WU-044, C16): docs/testing/release-notes/<version>.md in English, with the four sections of the
# release checklist; the setup window shows them before any change. A translation <version>.<lang>.md goes in as
# RELEASE-NOTES.<lang>.md; without one the window shows the English text, labelled as English.
$notesDir = Join-Path $repo 'docs\testing\release-notes'
$notes = Join-Path $notesDir "$Version.md"
# ReleasePreflight.psm1 holds the rules; a package round checks them before its first step (BD-603), and this call
# keeps a direct build of this script closed.
$notesFailures = @(Get-ReleaseNotesFailures -NotesDir $notesDir -Version $Version)
if ($notesFailures.Count) { throw ($notesFailures -join "`n") }
Copy-Item -LiteralPath $notes -Destination (Join-Path $pkg 'RELEASE-NOTES.md')
foreach ($t in Get-ChildItem -LiteralPath $notesDir -File -Filter "$Version.*.md") {
    $lang = $t.Name.Substring($Version.Length + 1) -replace '\.md$', ''
    if ($lang -notmatch '^[a-z]{2}$') { throw "release notes translation $($t.Name): expected <version>.<two-letter language>.md" }
    Copy-Item -LiteralPath $t.FullName -Destination (Join-Path $pkg "RELEASE-NOTES.$lang.md")
}
'  release notes: RELEASE-NOTES.md{0}' -f $(if (@(Get-ChildItem -LiteralPath $pkg -Filter 'RELEASE-NOTES.*.md').Count) { ' + ' + ((Get-ChildItem -LiteralPath $pkg -Filter 'RELEASE-NOTES.*.md' | ForEach-Object { $_.Name }) -join ', ') } else { '' })
# docs\testing\release-notes\pending holds tester-facing lines written before the release that carries them. Nothing
# reads that folder, so a note left there ships nowhere: the file 0.7.208-log-lines.md sat through tester.24 to
# tester.28 unread. Name every pending file in the build log, so the release step either folds the lines into
# <version>.md and deletes the file, or decides out loud to leave it for the next release.
$pendingDir = Join-Path $notesDir 'pending'
if (Test-Path -LiteralPath $pendingDir) {
    foreach ($p in Get-ChildItem -LiteralPath $pendingDir -File -Filter '*.md') {
        Write-Warning ("pending release-notes lines not folded into ${Version}.md: docs\testing\release-notes\pending\{0}" -f $p.Name)
    }
}
# The setup window (required, checked at the start): the one file in the unpacked release's top folder, named
# setup.exe because that is what a tester double-clicks. The installer's continuation runs it from the staged closure
# after each restart that a setup-window run asked for; its copy there is next to the manifest (common.ps1).
$setupSrc = Join-Path $SetupApp 'amdgpu_wddm_setup.exe'
$setupPkg = Join-Path $pkgRoot 'setup.exe'
Copy-Item -LiteralPath $setupSrc -Destination $setupPkg
# BD-166: this script never rewrites a PE file. Every shipped user-mode PE carries its version resource from the
# component build that produced it, the kernel driver from its own compiled .rc, and the two .NET applications from
# their own build. The release only reads the result back: `versionstamp.py check --signed` near the end of this
# script, after the last signing step. A stamp here would change a file that release-sources.json already pins, so
# the packaged copy could no longer equal its source (tools\build\versionstamp.py, tools\build\versioninfo.json).
$stampTool = Join-Path $repo 'tools\build\versionstamp.py'
$stampInf = Join-Path $pkg 'payload\kmd\bc250kmd.inf'
# A .NET application configuration file, when the build makes one, belongs to the exe under its new name.
foreach ($f in Get-ChildItem -LiteralPath $SetupApp -File -Filter 'amdgpu_wddm_setup.exe.config') { Copy-Item -LiteralPath $f.FullName -Destination "$setupPkg.config" }
$setupHash = (Get-FileHash -LiteralPath $setupPkg -Algorithm SHA256).Hash
'  setup window: {0} -> {1} ({2})' -f $setupSrc, $setupPkg, $setupHash.Substring(0, 8)
# What the top folder of the unpacked release holds: the setup window and, when the build of the
# application writes one, the settings file beside it. The table of the package names both.
function Get-SetupManifest {
    $record = [ordered]@{ file = 'setup.exe'; sha256 = (Get-FileHash -LiteralPath $setupPkg -Algorithm SHA256).Hash
        size = (Get-Item -LiteralPath $setupPkg).Length }
    if (Test-Path -LiteralPath "$setupPkg.config") {
        $record.config = [ordered]@{ file = 'setup.exe.config'
            sha256 = (Get-FileHash -LiteralPath "$setupPkg.config" -Algorithm SHA256).Hash
            size = (Get-Item -LiteralPath "$setupPkg.config").Length }
    }
    return $record
}
foreach ($f in 'LICENSE.md', 'LICENSE-EFI-TPM.md', 'NOTICE') { Copy-Item -LiteralPath (Join-Path $repo $f) -Destination $pkg }
# The release's own third-party list (each bundled file and its licence file) and the licence texts, each from the
# source that release-sources.json records (repository, path, commit) and refused unless its SHA256 matches.
Copy-Item -LiteralPath (Join-Path $repo 'docs\testing\THIRD-PARTY.md') -Destination (Join-Path $pkg 'THIRD-PARTY.md')
$lic = Join-Path $pkg 'licenses'
[void][IO.Directory]::CreateDirectory($lic)
Copy-Item -LiteralPath (Join-Path $repo 'LICENSE.md') -Destination (Join-Path $lic 'amdgpu-wddm-LICENSE.md')
Copy-Item -LiteralPath (Join-Path $repo 'NOTICE') -Destination (Join-Path $lic 'amdgpu-wddm-NOTICE.txt')
# The two documents of this repository in licenses\ are licence texts of the package like the texts
# of the other projects, so manifest.json records where each of them comes from and the table of the
# package names it. Without the record a reader of licenses\ found two texts that nothing explained.
$ownLicences = @(
    @{ file = 'amdgpu-wddm-LICENSE.md'; source = 'LICENSE.md' },
    @{ file = 'amdgpu-wddm-NOTICE.txt'; source = 'NOTICE' }
) | ForEach-Object {
    [ordered]@{ file = $_.file; repository = [string]$sources.recipe_repository; path = $_.source
        sha256 = (Get-FileHash -LiteralPath (Join-Path $lic $_.file) -Algorithm SHA256).Hash }
}
foreach ($l in $sources.licenses) {
    $src = Join-Path $repo ($l.source -replace '/', '\')
    $h = (Get-FileHash -LiteralPath $src -Algorithm SHA256).Hash
    if ($h -ne $l.sha256) { throw "licence text $($l.source) is $h, release-sources.json says $($l.sha256) ($($l.repository) $($l.path) @ $($l.ref))" }
    Copy-Item -LiteralPath $src -Destination (Join-Path $lic $l.file)
    '  {0}  licence      {1}  ({2} {3} @ {4})' -f $h.Substring(0, 8), $l.file, $l.repository, $l.path, $l.ref
}
$named = @([regex]::Matches((Get-Content -LiteralPath (Join-Path $pkg 'THIRD-PARTY.md') -Raw), '`([\w.-]+\.(?:txt|md|rst)|LICENSE\.amdgpu)`') | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
foreach ($n in $named) { if (-not (Test-Path -LiteralPath (Join-Path $lic $n))) { throw "THIRD-PARTY.md names licenses\$n, which is missing" } }
foreach ($f in Get-ChildItem -LiteralPath $lic -File) { if ($named -notcontains $f.Name) { throw "licenses\$($f.Name) is not named in THIRD-PARTY.md" } }
# "Every payload file has its row in THIRD-PARTY.md" is asked by the third-party step above, which
# holds the one rule for the name of such a file (third_party_doc.document_token) and reports a file
# that no row names. A second copy of that rule here read the name another way and said nothing
# about the wildcard rows, so it is gone: one question, one rule, one place.
# No shipped document may name a package version other than this one: TESTERS.md named 0.7.199.100-tester.11 in every
# package up to tester.12, and it read as the tester-facing note. This runs after the last document is copied, so it
# covers every one of them. The release notes are the one exception: they are chosen by version above, and they name
# an earlier release where a tester has to know about it. A version token is read whole, with the "vR" of a second
# issue (0.7.216.100-tester.29v2): read without it, every mention of this package's own version
# would count as the other release 0.7.216.100-tester.29.
foreach ($d in Get-ChildItem -LiteralPath $pkg -File -Filter '*.md') {
    if ($d.Name -like 'RELEASE-NOTES*') { continue }
    $versionNames = @([regex]::Matches((Get-Content -LiteralPath $d.FullName -Raw), '\d+\.\d+\.\d+\.\d+-tester\.\d+(?:v\d+)?') | ForEach-Object { $_.Value } | Sort-Object -Unique | Where-Object { $_ -ne $Version })
    if ($versionNames.Count) { throw "$($d.Name) names the package version $($versionNames -join ', '): a shipped document may name only this package's version ($Version), or no version at all" }
}
'  documents: {0} name no package version but this one ({1})' -f @(Get-ChildItem -LiteralPath $pkg -File -Filter '*.md' | Where-Object { $_.Name -notlike 'RELEASE-NOTES*' }).Count, ((Get-ChildItem -LiteralPath $pkg -File -Filter '*.md' | Where-Object { $_.Name -notlike 'RELEASE-NOTES*' } | ForEach-Object { $_.Name }) -join ', ')

# The AMD firmware is not part of the package: manifest.json carries the pinned per-family lists (tools/firmware)
# and the installer downloads only the matched family's files at install time (or all families for offline prep).
. (Join-Path $PSScriptRoot 'installer\families.ps1')
. (Join-Path $PSScriptRoot 'installer\firmware-package.ps1')
$releaseFamiliesManifest = Get-DriverFamiliesManifest -ManifestPath (Join-Path $repo 'driver\families.json')
$releaseFamilies = @($releaseFamiliesManifest.release_families)
if ($releaseFamilies.Count -eq 0) { throw 'driver/families.json declares no release families' }
foreach ($rf in $releaseFamilies) {
    $destInf = Join-Path $pkg ("payload\kmd\$($rf.inf_name)")
    if (-not (Test-Path -LiteralPath $destInf -PathType Leaf)) {
        Copy-Item -LiteralPath (Join-Path $repo ($rf.inf -replace '/', '\')) -Destination $destInf -Force
    }
}
if ($sources.firmware.commit -notmatch '^[0-9a-f]{40}$') { throw "firmware commit invalid: $($sources.firmware.commit)" }
$fwLicence = (Get-FileHash -LiteralPath (Join-Path $lic $sources.firmware.licence.name)).Hash
if ($fwLicence -ne $sources.firmware.licence.sha256) { throw "licenses\LICENSE.amdgpu is $fwLicence, release-sources.json firmware.licence says $($sources.firmware.licence.sha256)" }
$fwLicenceRow = [ordered]@{ name = $sources.firmware.licence.name; path = $sources.firmware.licence.path; sha256 = $sources.firmware.licence.sha256; size = $sources.firmware.licence.size }
$pinnedListsMap = @{}
if ($sources.firmware.PSObject.Properties['pinned_lists'] -and $sources.firmware.pinned_lists) {
    foreach ($p in $sources.firmware.pinned_lists.PSObject.Properties) { $pinnedListsMap[[string]$p.Name] = [string]$p.Value }
} else {
    $pinnedListsMap['cyan-skillfish'] = [string]$sources.firmware.pinned_list
    $pinnedListsMap['phoenix'] = 'tools/firmware/phoenix.json'
}
$fwFamilies = [ordered]@{}
$fwFiles = @()
$fwSeen = @{}
foreach ($rf in $releaseFamilies) {
    $fid = [string]$rf.id
    if (-not $pinnedListsMap.ContainsKey($fid)) { throw "release-sources.json firmware.pinned_lists is missing family '$fid'" }
    $pin = Get-Content -LiteralPath (Join-Path $repo ($pinnedListsMap[$fid] -replace '/', '\')) -Raw | ConvertFrom-Json
    if ($pin.commit -ne $sources.firmware.commit) { throw "firmware commit ($fid): pinned list $($pin.commit), release-sources.json $($sources.firmware.commit)" }
    $famFiles = @(foreach ($f in $pin.files) {
        [ordered]@{ name = $f.name; path = "amdgpu/$($f.name)"; sha256 = $f.sha256.ToUpperInvariant(); size = $f.size }
    })
    foreach ($row in $famFiles) {
        if (-not $fwSeen.ContainsKey($row.name)) { $fwSeen[$row.name] = $true; $fwFiles += $row }
    }
    $famFiles += $fwLicenceRow
    $fwFamilies[$fid] = [ordered]@{ inf = [string]$rf.inf_name; cat = [string]$rf.cat_name; files = $famFiles }
}
$fwFiles += $fwLicenceRow
$firmware = [ordered]@{ delivery = 'driver-store-v1'; commit = $sources.firmware.commit; repository = $sources.firmware.repository; url_templates = @($sources.firmware.url_templates); install_dir = '%13%'; files = $fwFiles; families = $fwFamilies }
if (-not (Test-DriverStoreFirmware $firmware)) { throw 'assembled multi-family firmware contract failed validation' }
if (-not $FirmwareDir) { $FirmwareDir = Join-Path $Root 'ref\linux-firmware__WARN-AMD-blobs-never-commit\amdgpu' }
# DriverStore staging is before Inf2Cat. Keep the input pins unchanged; the
# mapping records the destination of each source slot and the two ICD JSON edits,
# and renders every release INF in payload/kmd/ against the shared UMD set.
$driverPackageReport = Join-Path $pkg 'installer\driver-package.json'
$r = Invoke-Headless -File $pythonExe -Arguments @((Join-Path $PSScriptRoot 'driver_package.py'), '--package', $pkg,
    '--sources', $sourcesPath, '--flavour', $Flavour, '--report', $driverPackageReport) -TimeoutSeconds 180
if ($r.code -ne 0) { throw "DriverStore staging: $($r.text)" }
$driverPackage = Get-Content -LiteralPath $driverPackageReport -Raw | ConvertFrom-Json
$driverMembersBySource = @{}
foreach ($member in $driverPackage.members) { $driverMembersBySource[[string]$member.source] = $member }
$installText = Get-Content -LiteralPath (Join-Path $pkg 'INSTALL.md') -Raw
foreach ($f in $fwFiles) { if ($installText -notmatch [regex]::Escape($f.sha256.ToLowerInvariant())) { throw "INSTALL.md (GPU firmware) does not list $($f.name) with SHA256 $($f.sha256)" } }
if ($installText -notmatch $firmware.commit) { throw "INSTALL.md (GPU firmware) does not name linux-firmware $($firmware.commit)" }
'  firmware: {0} unique files across {1} family sets at linux-firmware {2}, downloaded by the installer' -f $fwFiles.Count, $releaseFamilies.Count, $firmware.commit
# tester.1-6 shipped a cgit "Not found" page as LICENSE.amdgpu: no licence text may be a web page.
foreach ($f in Get-ChildItem -LiteralPath $lic -File) {
    if ((Get-Content -LiteralPath $f.FullName -TotalCount 3) -match '(?i)<!DOCTYPE|<html') { throw "licenses\$($f.Name) is a web page, not a licence text" }
}

# The guide character has to be in the shipped programs. Every package up to 0.7.216.100-tester.21 was built by a
# recipe that passed no art directory at all, so the guide panel was the text-only panel on every install: the
# expressions are named in the exe only when the art was embedded. The names come from the repository's own map, so
# a renamed expression is a finding here and not a silent text-only panel on a tester's PC.
$guideMap = [regex]::Matches((Get-Content -LiteralPath (Join-Path $repo 'tools\win\amdgpu_wddm_control\src\Guide.cs') -Raw),
    '\{ "(?<expr>\d\d-[a-z-]+)", "(?<file>[a-z-]+)" \}')
if ($guideMap.Count -ne 9) { throw "Guide.ArtFile: $($guideMap.Count) expressions found, 9 expected" }
$guideResources = @(foreach ($m in $guideMap) { foreach ($size in 128, 256) { "nagi.$($m.Groups['expr'].Value)@$size.png" } })
# The setup window embeds only the expressions its own causes reach (SetupGuide.ArtExpressions), so this gate asks it
# for the expression ids its source names and for nothing more. A new expression there is covered by that alone.
$setupExpressions = @([regex]::Matches((Get-Content -LiteralPath (Join-Path $repo 'tools\win\amdgpu_wddm_setup\src\EngineModel.cs') -Raw),
        '"(?<expr>\d\d-[a-z-]+)"') | ForEach-Object { $_.Groups['expr'].Value } | Sort-Object -Unique)
if (-not $setupExpressions.Count) { throw 'SetupGuide: no guide expression found in EngineModel.cs' }
$unknown = @($setupExpressions | Where-Object { $e = $_; -not ($guideMap | Where-Object { $_.Groups['expr'].Value -eq $e }) })
if ($unknown.Count) { throw "SetupGuide names the expression $($unknown -join ', '), which Guide.ArtFile does not have" }
# The setup window embeds the @256 picture alone, by its own contract: its smallest slot is 176 device pixels at 96
# DPI, larger than the @128 picture, so a @128 resource could never be drawn (EngineModel.cs, SetupGuide.ArtPixels,
# and the -Sizes 256 of tools\win\amdgpu_wddm_setup\build.ps1). Asking for both sizes here refused every setup
# window ever built, this release's included. The control application above keeps both sizes: it draws the small one.
$setupResources = @(foreach ($e in $setupExpressions) { "nagi.$e@256.png" })
# The required pictures of the setup window's help card (src/HelpCards.cs, a step with an Image and no ImageOptional):
# the setup build refuses an exe without them, and this gate holds the packaged copy to the same rule.
$helpRequired = @([regex]::Matches((Get-Content -LiteralPath (Join-Path $repo 'tools\win\amdgpu_wddm_setup\src\HelpCards.cs') -Raw),
        'Image = "(?<img>[a-z0-9-]+\.png)" \}') | ForEach-Object { "help.$($_.Groups['img'].Value)" } | Sort-Object -Unique)
if (-not $helpRequired.Count) { throw 'HelpCards: no required help picture found in HelpCards.cs' }
$setupResources += $helpRequired
# The control application is a component of every package: its path comes from release-sources.json, so a renamed
# payload path cannot make this gate match nothing. The setup window is required too (-SetupApp, checked at the start).
$controlFiles = @($sources.files | Where-Object { $_.component -eq 'control' -and $_.path -like '*amdgpu_wddm_control.exe' })
if ($controlFiles.Count -ne 1) { throw "release-sources.json: $($controlFiles.Count) control-application exe entries, 1 expected" }
$checkedPrograms = 0
foreach ($program in @(
        @{ name = 'control application'; path = (Join-Path $pkg ($controlFiles[0].path -replace '/', '\')); want = $guideResources; required = $true },
        @{ name = 'setup window'; path = $setupPkg; want = $setupResources; required = $true })) {
    if (-not (Test-Path -LiteralPath $program.path)) {
        if ($program.required) { throw "guide art: the package has no $($program.name) at $($program.path)" }
        continue
    }
    $exeText = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($program.path))
    $missingArt = @($program.want | Where-Object { -not $exeText.Contains($_) })
    if ($missingArt.Count) {
        throw ("guide art: the packaged $($program.name) has no resource $($missingArt -join ', '). " +
               'Build it with tools\win\amdgpu_wddm_control\build.ps1 (the art of tools\win\amdgpu_wddm_control\art\nagi is embedded by default).')
    }
    $checkedPrograms++
    '  guide art: {0} resources in the {1}' -f @($program.want).Count, $program.name
}
if ($checkedPrograms -eq 0) { throw 'guide art: no packaged program was checked' }

Write-Host 'driver version'
# Stamp DriverVer and our product identity. The display class forbids Reboot (BD-152).
# The installer defers binding through DiInstallDriverW(INSTALL_AS_SET), preserving BD-060 outside the INF.
. (Join-Path $PSScriptRoot 'installer\common.ps1')
. (Join-Path $PSScriptRoot 'installer\deferred-driver.ps1')
$infPath = Join-Path $pkg 'payload\kmd\bc250kmd.inf'
$infText = [IO.File]::ReadAllText($infPath)
if (Test-InfHasReboot ($infText -split "`r?`n")) { throw 'display INF must not contain Reboot (BD-152)' }
# BD-152: package identity is installation-owned. Never derive it from the embedded KMD build.
$productQuad = Get-ProductPackageQuad $Version
$mappedQuad = Get-PackageDriverQuad $productQuad
if ($DriverVer -and $DriverVer -cne $mappedQuad) { throw "DriverVer $DriverVer differs from package mapping $mappedQuad" }
$DriverVer = $mappedQuad
# BD-150: the date is the release's too (release-sources.json driver_date), and the release must rank above the one it
# supersedes. PnP orders packages of one rank by DriverVer date, then by version, and keeps the installed package on a
# tie: tester.29 and 29v2 both said 10/12/2026,0.7.216.100, and the 29v2 install left the tester.29 KMD on the GPU. The
# date is pinned in the sources, not taken from the clock, so a rebuild gives the same INF.
$rx = [regex]'(?m)^(DriverVer\s*=\s*)(\d\d/\d\d/\d{4}),(\d+\.\d+\.\d+\.\d+)(\s*)$'
function ConvertFrom-InfDate([string]$Text, [string]$What) {
    $d = [DateTime]::MinValue
    if (-not [DateTime]::TryParseExact($Text, 'MM/dd/yyyy', [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]::None, [ref]$d)) { throw "${What}: '$Text' is not an INF date (MM/dd/yyyy)" }
    return $d
}
if (-not $sources.driver_date) { throw 'release-sources.json: no driver_date (the DriverVer date of this release, MM/dd/yyyy)' }
$driverDate = ConvertFrom-InfDate ([string]$sources.driver_date) 'release-sources.json driver_date'
foreach ($rf in $releaseFamilies) {
    $rfCheckPath = Join-Path $pkg ("payload\kmd\$($rf.inf_name)")
    $rfCheckText = [IO.File]::ReadAllText($rfCheckPath)
    if (Test-InfHasReboot ($rfCheckText -split "`r?`n")) { throw "$($rf.inf_name): display INF must not contain Reboot (BD-152)" }
    if ($rx.Matches($rfCheckText).Count -ne 1) { throw "$($rf.inf_name): expected exactly one DriverVer line" }
    $rfDate = ConvertFrom-InfDate $rx.Match($rfCheckText).Groups[2].Value "$($rf.inf_name) DriverVer date"
    if ($driverDate -lt $rfDate) { throw "driver_date $($sources.driver_date) is older than $($rf.inf_name) date $($rfDate.ToString('MM/dd/yyyy'))" }
}
# Inf2Cat refuses a DriverVer date after the build computer's local date (22.9.7, postdated DriverVer), so a date
# that is tomorrow in local time fails at the catalog step after every other gate has run. Refuse it here.
if ($driverDate -gt [DateTime]::Now.Date) { throw "driver_date $($sources.driver_date) is after today ($([DateTime]::Now.ToString('MM/dd/yyyy'))): Inf2Cat refuses a postdated DriverVer" }
if (-not $sources.supersedes -or -not $sources.supersedes.release -or -not $sources.supersedes.driver_ver) {
    throw 'release-sources.json: no supersedes {release, driver_ver}: the release this one replaces and its DriverVer line value'
}
if ([string]$sources.supersedes.driver_ver -notmatch '^(\d\d/\d\d/\d{4}),(\d+\.\d+\.\d+\.\d+)$') { throw "supersedes.driver_ver '$($sources.supersedes.driver_ver)' is not <MM/dd/yyyy>,<a.b.c.d>" }
$oldDate = ConvertFrom-InfDate $Matches[1] 'supersedes.driver_ver'
$oldVer = [version]$Matches[2]
if (-not (($driverDate -gt $oldDate) -or (($driverDate -eq $oldDate) -and ([version]$DriverVer -gt $oldVer)))) {
    throw ("DriverVer $($sources.driver_date),$DriverVer does not rank above $($sources.supersedes.release) ($($sources.supersedes.driver_ver)): " +
           'Windows would keep that package. Set a later driver_date, or a higher product package version on the same date.')
}
$driverDateText = $driverDate.ToString('MM/dd/yyyy', [Globalization.CultureInfo]::InvariantCulture)
$productRx = [regex]'(?m)^(PackageProductVersion\s*=\s*")[0-9.]+("\r?)$'
foreach ($rf in $releaseFamilies) {
    $rfInfPath = Join-Path $pkg ("payload\kmd\$($rf.inf_name)")
    $rfInfText = [IO.File]::ReadAllText($rfInfPath)
    if (Test-InfHasReboot ($rfInfText -split "`r?`n")) { throw "$($rf.inf_name): display INF must not contain Reboot (BD-152)" }
    if ($rx.Matches($rfInfText).Count -ne 1) { throw "$($rf.inf_name): expected exactly one DriverVer line" }
    $rfInfText = $rx.Replace($rfInfText, { param($m) $m.Groups[1].Value + $driverDateText + ',' + $DriverVer + $m.Groups[4].Value })
    if ($productRx.Matches($rfInfText).Count -ne 1) { throw "$($rf.inf_name): INF must define PackageProductVersion once" }
    $rfInfText = $productRx.Replace($rfInfText, { param($m) $m.Groups[1].Value + $productQuad + $m.Groups[2].Value })
    [IO.File]::WriteAllText($rfInfPath, $rfInfText)
    if ($rfInfText -notmatch ('(?m)^DriverVer\s*=\s*' + [regex]::Escape("$driverDateText,$DriverVer") + '\s*$')) { throw "$($rf.inf_name): DriverVer rewrite failed" }
}
'  DriverVer {0},{1} (above {2}, {3}) across {4} release INF(s)' -f $driverDateText, $DriverVer, $sources.supersedes.release, $sources.supersedes.driver_ver, $releaseFamilies.Count

Write-Host 'sign'
$kmd = Join-Path $pkg 'payload\kmd'
$certDir = Join-Path $pkg 'payload\cert'
[void][IO.Directory]::CreateDirectory($certDir)
Copy-Item -LiteralPath $cer -Destination (Join-Path $certDir 'amdgpu-wddm-release.cer')
$release = New-Object Security.Cryptography.X509Certificates.X509Certificate2 -ArgumentList $cer
$pass = (Get-Content -LiteralPath $passFile -Raw).Trim()
function Invoke-Sign([string]$Path) {
    $r = Invoke-Headless -File $signtool -Arguments @('sign', '/fd', 'SHA256', '/f', $pfx, '/p', $pass, $Path) -TimeoutSeconds 120
    if ($r.code -ne 0) { throw "signtool sign $Path failed: $($r.text -replace [regex]::Escape($pass), '<redacted>')" }
}
# A file outside the driver package: the user-mode signer, and its signature read back at once.
function Invoke-UserModeSign([string]$Path) {
    $r = Invoke-Headless -File $signtool -Arguments (Get-SignToolSignArguments -Signer $userSigner -Path $Path -Pfx $pfx -Password $pass) -TimeoutSeconds 300
    if ($r.code -ne 0) { throw "signtool sign $Path ($($userSigner.mode)) failed: $($r.text -replace [regex]::Escape($pass), '<redacted>')" }
    Test-UserModeSignature -Signer $userSigner -Path $Path
}
Invoke-Sign (Join-Path $kmd 'bc250kmd.sys')
# Option A (2-INF + per-family firmware): each release family gets an isolated staging directory ($famStage) holding
# ONLY its own INF, the shared bc250kmd.sys, amdgpu-state.bin, shared UMD subdirectories, and that family's pinned
# firmware blobs. InfVerif, Inf2Cat, Partner Center CAB generation, catalog verification, and packagecheck run on
# each $famStage, then only the signed .cat + stamped .inf + shared files live in payload/kmd/ (zero firmware blobs).
$kmdSha = (Get-FileHash -LiteralPath (Join-Path $kmd 'bc250kmd.sys') -Algorithm SHA256).Hash
$dvLine = [regex]'(?m)^DriverVer\s*=.*$'
function New-FamilyDriverStage([string]$FamilyId, [string]$InfName, [string]$StageDir) {
    if (Test-Path -LiteralPath $StageDir) { Remove-Item -LiteralPath $StageDir -Recurse -Force }
    [void][IO.Directory]::CreateDirectory($StageDir)
    foreach ($sharedLeaf in $InfName, 'bc250kmd.sys', 'amdgpu-state.bin') {
        Copy-Item -LiteralPath (Join-Path $kmd $sharedLeaf) -Destination (Join-Path $StageDir $sharedLeaf) -Force
    }
    foreach ($subDir in @(Get-ChildItem -LiteralPath $kmd -Directory)) {
        Copy-Item -LiteralPath $subDir.FullName -Destination (Join-Path $StageDir $subDir.Name) -Recurse -Force
    }
    Copy-DriverStoreFirmware -Firmware $firmware -FromDir $FirmwareDir -Destination $StageDir -FamilyId $FamilyId
}
$familyStages = [ordered]@{}
foreach ($rf in $releaseFamilies) {
    $fid = [string]$rf.id
    $rfInfName = [string]$rf.inf_name
    $rfCatName = [string]$rf.cat_name
    $rfInfPath = Join-Path $kmd $rfInfName
    $famStage = Join-Path $Out ("driver-stage-$fid")
    New-FamilyDriverStage -FamilyId $fid -InfName $rfInfName -StageDir $famStage
    $rfInfText = [IO.File]::ReadAllText($rfInfPath)
    if ($dvLine.Matches($rfInfText).Count -ne 1) { throw "${rfInfName}: expected exactly one DriverVer line" }
    $payloadIdentity = @("bc250kmd.sys=$kmdSha")
    $payloadIdentity += @(Get-ChildItem -LiteralPath $famStage -Recurse -File | Where-Object { $_.Extension -notin '.inf','.cat' -and $_.Name -ne 'bc250kmd.sys' } | Sort-Object FullName | ForEach-Object {
        $_.FullName.Substring($famStage.Length + 1).Replace('\','/') + '=' + (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash
    })
    $hasher = [Security.Cryptography.SHA256]::Create()
    try { $payloadDigest = [BitConverter]::ToString($hasher.ComputeHash([Text.Encoding]::UTF8.GetBytes(($payloadIdentity -join "`n")))).Replace('-','') }
    finally { $hasher.Dispose() }
    $identity = "; release $Version, bc250kmd.sys SHA256 $kmdSha, submitted driver payload SHA256 $payloadDigest"
    $rfInfText = $dvLine.Replace($rfInfText, { param($m) $cr = $(if ($m.Value.EndsWith("`r")) { "`r" } else { '' }); $m.Value.TrimEnd("`r") + $cr + "`n" + $identity + $cr })
    [IO.File]::WriteAllText($rfInfPath, $rfInfText)
    Copy-Item -LiteralPath $rfInfPath -Destination (Join-Path $famStage $rfInfName) -Force
    '  INF identity ({0}): {1}' -f $rfInfName, $identity
    foreach ($mode in '/w','/h') {
        $r = Invoke-Headless -File $infverif -Arguments @($mode, (Join-Path $famStage $rfInfName)) -TimeoutSeconds 120
        if ($r.code -ne 0) { throw "InfVerif $mode ($rfInfName) failed: $($r.text)" }
    }
    $r = Invoke-Headless -File $inf2cat -Arguments @("/driver:$famStage", '/os:10_X64', '/uselocaltime') -TimeoutSeconds 300
    if ($r.code -ne 0) { throw "Inf2Cat ($rfInfName) failed: $($r.text)" }
    Invoke-Sign (Join-Path $famStage $rfCatName)
    Copy-Item -LiteralPath (Join-Path $famStage $rfCatName) -Destination (Join-Path $kmd $rfCatName) -Force
    $familyStages[$fid] = [ordered]@{ dir = $famStage; inf = $rfInfName; cat = $rfCatName }
}
# Optional Windows TPM 2.0 runtime servicer driver package (payload\tpm\driver\), kept strictly separate
# from payload\kmd\ so bc250kmd.inf and Partner Center GPU CABs are untouched.
$tpmDriverDir = Join-Path $pkg 'payload\tpm\driver'
$tpmInfPath = Join-Path $tpmDriverDir 'tpmserv.inf'
$tpmSysPath = Join-Path $tpmDriverDir 'tpmserv.sys'
$hasTpmInf = Test-Path -LiteralPath $tpmInfPath -PathType Leaf
$hasTpmSys = Test-Path -LiteralPath $tpmSysPath -PathType Leaf
if ($hasTpmInf -xor $hasTpmSys) {
    throw "half-staged TPM driver payload in ${tpmDriverDir}: tpmserv.inf=$hasTpmInf, tpmserv.sys=$hasTpmSys; both must be present or both absent"
}
$hasTpmDriver = $hasTpmInf -and $hasTpmSys
if ($hasTpmDriver) {
    $tpmInfText = [IO.File]::ReadAllText($tpmInfPath)
    if ($rx.Matches($tpmInfText).Count -ne 1) { throw 'tpmserv.inf: expected exactly one DriverVer line' }
    $tpmInfText = $rx.Replace($tpmInfText, { param($m) $m.Groups[1].Value + $driverDateText + ',' + $DriverVer + $m.Groups[4].Value })
    Invoke-Sign $tpmSysPath
    $tpmSysSha = (Get-FileHash -LiteralPath $tpmSysPath -Algorithm SHA256).Hash
    $tpmIdentity = "; release $Version, tpmserv.sys SHA256 $tpmSysSha"
    $tpmInfText = $dvLine.Replace($tpmInfText, { param($m) $cr = $(if ($m.Value.EndsWith("`r")) { "`r" } else { '' }); $m.Value.TrimEnd("`r") + $cr + "`n" + $tpmIdentity + $cr })
    [IO.File]::WriteAllText($tpmInfPath, $tpmInfText)
    '  TPM INF identity: {0}' -f $tpmIdentity
    $r = Invoke-Headless -File $infverif -Arguments @('/w', $tpmInfPath) -TimeoutSeconds 120
    if ($r.code -ne 0) { throw "InfVerif /w on tpmserv.inf failed: $($r.text)" }
    $r = Invoke-Headless -File $inf2cat -Arguments @("/driver:$tpmDriverDir", '/os:10_X64', '/uselocaltime') -TimeoutSeconds 300
    if ($r.code -ne 0) { throw "Inf2Cat on tpmserv failed: $($r.text)" }
    $tpmCatPath = Join-Path $tpmDriverDir 'tpmserv.cat'
    Invoke-Sign $tpmCatPath
    foreach ($tf in 'tpmserv.sys', 'tpmserv.cat') {
        $ts = Get-AuthenticodeSignature -LiteralPath (Join-Path $tpmDriverDir $tf)
        if (-not $ts.SignerCertificate -or $ts.SignerCertificate.Thumbprint -ne $release.Thumbprint) { throw "$tf is not signed by the release certificate $($release.Thumbprint)" }
        '  {0} signed by {1}' -f $tf, $release.Thumbprint
    }
}
# BD-167: the flavour gate (tools/quality/flavour_gate.py) on the PE images of this package. A release package has no
# raw diagnostic escape in the KMD and no forbidden override name in any PE; a lab package has every lab-only name
# where the declaration expects it. The KMD build ran the KMD-only check; this one sees every user-mode copy, the x86
# and DriverStore copies included. It runs twice: here, on the whole payload before the submission CAB exists, and
# after manifest.json, on the package bound to that manifest. Both runs add a forbidden name and an undeclared name to
# the scanned bytes of one staged UMD (in memory) and fail if the scan does not report them. The receipts are
# flavour-gate-payload\ and flavour-gate\ under -Out.
function Invoke-FlavourGate([string]$Receipt, [string[]]$Arguments) {
    $gateArgs = @('-I', (Join-Path $repo 'tools\quality\flavour_gate.py'), '--flavour', $Flavour, '--package', $pkgRoot,
                  '--negative-control', 'wow64/d3d12/amdgpu_wddm_vkd3d.dll', '--out', (Join-Path $Out $Receipt)) + $Arguments
    $r = Invoke-Headless -File $pythonExe -Arguments $gateArgs -TimeoutSeconds 600
    if ($r.code -ne 0) { throw "flavour gate ($Flavour, $Receipt): $($r.text)" }
    '  ' + @($r.text -split "`r?`n" | Where-Object { $_ -like 'flavour gate: *' })[-1]
}
Invoke-FlavourGate 'flavour-gate-payload' @()
# BD-389: no PE file of the package imports a C or C++ runtime DLL that Windows does not ship (the Visual C++
# runtime libraries and the debug runtimes). The Universal CRT is a part of Windows and passes. The gate reads the
# import and delay-import tables of every PE under the package top, the driver package and its wow64 tree included.
# Signing adds a certificate table and changes no import table, so this one run covers the bytes that ship. The
# negative control rewrites one import of the CPU UMD to MSVCP140.dll in memory, and the gate must refuse it. The
# receipt is runtime-import-gate\runtime-import-gate.json under -Out.
$runtimeGate = Invoke-Headless -File $pythonExe -Arguments @('-I', (Join-Path $repo 'tools\quality\runtime_import_gate.py'),
    '--scan', $pkgRoot, '--negative-control', 'files/payload/kmd/desktop/bc250d3d.dll',
    '--out', (Join-Path $Out 'runtime-import-gate')) -TimeoutSeconds 600
if ($runtimeGate.code -ne 0) { throw "runtime import gate: $($runtimeGate.text)" }
'  ' + @($runtimeGate.text -split "`r?`n" | Where-Object { $_ -like 'runtime import gate: *' })[-1]
if ($SubmissionCab) {
    # The submission contains the original images and exact symbols (1 INF per Partner Center CAB).
    # The local test-signing simulation below produces the separately installed package.
    if (-not $KmdPdb) {
        $inputSys = Join-Path $Root ([string]($sources.files | Where-Object path -ceq 'payload/kmd/bc250kmd.sys').source)
        $KmdPdb = Join-Path (Split-Path $inputSys) 'bc250kmd.pdb'
        if (-not (Test-Path -LiteralPath $KmdPdb)) { $KmdPdb = Join-Path (Split-Path (Split-Path $inputSys)) 'bc250kmd.pdb' }
    }
    . (Join-Path $PSScriptRoot 'submission-cab.ps1')
    $cabDir = Split-Path -Parent $SubmissionCab
    $cabStem = [IO.Path]::GetFileNameWithoutExtension($SubmissionCab)
    foreach ($fid in $familyStages.Keys) {
        $fs = $familyStages[$fid]
        $famCab = if ($fid -ceq 'cyan-skillfish') { $SubmissionCab } else { Join-Path $cabDir "$cabStem-$fid.cab" }
        New-DriverSubmissionCab -DriverDirectory $fs.dir -Destination $famCab -KmdPdb $KmdPdb `
            -PdbReader (Join-Path $Root 'toolchain\llvm-23.1.2-win64\bin\llvm-pdbutil.exe') `
            -FamilyId $fid -InfName $fs.inf -CatName $fs.cat
        # BD-160: Partner Center takes a submission CAB only with the EV signature of the account. The store route signs
        # it here; the test route leaves it unsigned, because a test signature there is refused anyway.
        if ($userSigner.mode -eq 'store') {
            Invoke-UserModeSign $famCab
            '  submission CAB ({0}) signed by {1}, time stamp {2}' -f $fid, $userSigner.thumbprint, $userSigner.timestamp_url
        } else { "  submission CAB ($fid) left unsigned: -UserModeSignerThumbprint with the EV certificate signs it" }
    }
}
if ($MockAttestation) {
    . (Join-Path $PSScriptRoot 'mock-attestation.ps1')
    Invoke-DriverMockAttestation -DriverDirectory $kmd -ImageIdentityFile (Join-Path $Out 'driver-image-identities.json') `
        -SignTool $signtool -TestCertificate $cer -ExpectedRoot $ExpectedSigningRoot -KmdAlreadySigned -SkipCatalog `
        -SignFile { param([string]$Path) Invoke-Sign $Path }
    # Signing changes whole-file hashes; the v3 D3D11 code identity stays fixed.
    foreach ($member in $driverPackage.members) {
        $memberPath = Join-Path $pkg ([string]$member.path)
        $member.sha256 = (Get-FileHash -LiteralPath $memberPath -Algorithm SHA256).Hash
        $member.size = (Get-Item -LiteralPath $memberPath).Length
    }
    [IO.File]::WriteAllText($driverPackageReport, ($driverPackage | ConvertTo-Json -Depth 20), [Text.UTF8Encoding]::new($false))
    # Rebuild and sign each family's catalog from its isolated stage with the signed UMD binaries.
    foreach ($fid in $familyStages.Keys) {
        $fs = $familyStages[$fid]
        New-FamilyDriverStage -FamilyId $fid -InfName $fs.inf -StageDir $fs.dir
        $r = Invoke-Headless -File $inf2cat -Arguments @("/driver:$($fs.dir)", '/os:10_X64', '/uselocaltime') -TimeoutSeconds 300
        if ($r.code -ne 0) { throw "mock-attestation Inf2Cat ($($fs.inf)) failed: $($r.text)" }
        $famCatPath = Join-Path $fs.dir $fs.cat
        Invoke-Sign $famCatPath
        Test-DriverFileSignature -Path $famCatPath -SignTool $signtool -ExpectedRoot $ExpectedSigningRoot -TestCertificate $cer
        Copy-Item -LiteralPath $famCatPath -Destination (Join-Path $kmd $fs.cat) -Force
    }
}
# BD-182: every PE file of the release is signed, which is what the version gate below reads back and what a
# tester's Windows looks for in the control app and the tools, not only in the driver. The driver, its catalog
# and the DriverStore members are signed above; this signs what is left, the control app and the tools and the
# setup window, and leaves a file that already carries a signature alone, so a third-party program keeps the
# signature of whoever made it. The stamp is already written at this point, so each signature covers the bytes
# that ship; release-sources.json records these files by their Authenticode digest, which a signature does not
# change, exactly as the kernel driver's entry does.
# BD-160: a file of the driver package that is still unsigned takes the test certificate, as the package does until
# Partner Center signs it; every other file takes the user-mode signer, which is the publisher certificate when
# -UserModeSignerThumbprint names one.
$toSign = Split-UnsignedPeFiles -PackageRoot $pkgRoot -DriverDirectory $kmd
foreach ($f in $toSign.driver) { Invoke-Sign $f }
foreach ($f in $toSign.user) { Invoke-UserModeSign $f }
'  signed {0} more PE file(s) of the driver package with the test certificate: {1}' -f $toSign.driver.Count, (($toSign.driver | ForEach-Object { Split-Path $_ -Leaf }) -join ', ')
'  signed {0} PE file(s) outside the driver package ({1}): {2}' -f $toSign.user.Count, $userSigner.mode, (($toSign.user | ForEach-Object { Split-Path $_ -Leaf }) -join ', ')
# BD-342: the registered release-sources hashes are the image hashes of the built artifacts; the package carries those
# images signed. Every payload file must be the registered image under the release or user-mode signer, or byte-equal
# to its source. The gate prints one REFUSE line per file that fails and throws.
. (Join-Path $PSScriptRoot 'package-identity.ps1')
# A driver package member whose bytes differ from its registered source is an assembly edit (INF stamp, the two
# D3D11 records, the two ICD JSON files): it is declared to the gate, which refuses any other changed data file.
$srcByDriverPath = @{}
foreach ($sf in $sources.files) { $srcByDriverPath[(([string]$sf.path) -replace '/', '\')] = $sf }
$editedPaths = @($driverPackage.members | Where-Object { [string]$_.path -notmatch '\.(sys|dll|exe)$' } | Where-Object {
    $m = $_; $row = $srcByDriverPath[(([string]$m.source) -replace '/', '\')]
    $row -and ([string]$m.sha256).ToUpperInvariant() -ne ([string]$row.sha256).ToUpperInvariant()
} | ForEach-Object { [string]$_.path })
$editedInf = @($releaseFamilies | ForEach-Object { "payload/kmd/$($_.inf_name)" })
if ($hasTpmDriver) { $editedInf += 'payload/tpm/driver/tpmserv.inf' }

'  packaging edits declared to the identity gate: {0}' -f $(if (@($editedPaths + $editedInf).Count) { (@($editedPaths + $editedInf) -join ', ') } else { 'none' })
Test-PackageIdentity -PackageRoot $pkg -Sources @($sources.files) -SignerThumbprints @($release.Thumbprint, $userSigner.thumbprint) `
    -DriverMembers $driverPackage.members -EditedPaths @($editedPaths + $editedInf) -Python $pythonExe -Root $Root
# The setup window was hashed when it was copied in, which is before its signature: manifest.json records what
# ships, and the installer verifies the package against it.
$setupHash = (Get-FileHash -LiteralPath $setupPkg -Algorithm SHA256).Hash
# The password stays until the single-file setup at the end is signed with the same route.
$signedKmdFiles = @('bc250kmd.sys') + @($releaseFamilies | ForEach-Object { [string]$_.cat_name })
foreach ($f in $signedKmdFiles) {
    $s = Get-AuthenticodeSignature -LiteralPath (Join-Path $kmd $f)
    if (-not $s.SignerCertificate -or $s.SignerCertificate.Thumbprint -ne $release.Thumbprint) { throw "$f is not signed by the release certificate $($release.Thumbprint)" }
    '  {0} signed by {1}' -f $f, $release.Thumbprint
}
# Each family catalog was built from its isolated stage. Verify catalog membership and packagecheck on every
# family stage before removing the temporary stage directories (payload/kmd/ never carries firmware blobs).
$ps51 = Join-Path $env:windir 'System32\WindowsPowerShell\v1.0\powershell.exe'
foreach ($fid in $familyStages.Keys) {
    $fs = $familyStages[$fid]
    $r = Invoke-Headless -File $ps51 -Arguments @('-NoProfile', '-NonInteractive', '-File', (Join-Path $PSScriptRoot 'test-firmware-catalog.ps1'),
        '-Directory', $fs.dir, '-FamilyId', $fid, '-InfName', $fs.inf, '-CatName', $fs.cat) -TimeoutSeconds 60
    if ($r.code -ne 0) { throw "firmware catalog membership ($fid): $($r.text)" }
    Test-DriverCatalogMembers -Directory $fs.dir -Names @($driverPackage.members | ForEach-Object { [string]$_.member }) -CatName $fs.cat
    $pc = Invoke-Headless -File $pythonExe -Arguments @((Join-Path $repo 'tools\packagecheck\packagecheck.py'), $fs.dir, '--model', 'full', '--kits', (Join-Path $Root 'toolchain\nuget')) -TimeoutSeconds 300
    if ($pc.code -ne 0) { throw "packagecheck ($fid): $($pc.text)" }
    Remove-Item -LiteralPath $fs.dir -Recurse -Force
}

Write-Host 'gates'
$forbidden = @(Get-ChildItem -LiteralPath $pkgRoot -Recurse -File | Where-Object { $_.Extension -in '.pfx', '.pass', '.pem', '.key', '.p12', '.pvk' })
if ($forbidden.Count) { throw "private-key material in the package: $($forbidden.FullName -join ', ')" }
$blobs = @(Get-ChildItem -LiteralPath $pkgRoot -Recurse -File | Where-Object {
    ($_.Extension -eq '.bin' -and $_.FullName -ne (Join-Path $kmd 'amdgpu-state.bin')) -or $_.FullName -like '*\payload\firmware\*' })
if ($blobs.Count) { throw "AMD firmware in the package (the installer downloads it): $($blobs.FullName -join ', ')" }
'  no private-key material, no firmware file'
# The unpacked release's top folder: setup.exe (with its configuration file, when there is one) and the one folder
# files\, nothing else. A document or a script that creeps back into the top folder is a finding
# here, not something a tester has to sort out.
$topFiles = @(Get-ChildItem -LiteralPath $pkgRoot -File | ForEach-Object { $_.Name } | Where-Object { $_ -notin 'setup.exe', 'setup.exe.config' })
$topDirs = @(Get-ChildItem -LiteralPath $pkgRoot -Directory | ForEach-Object { $_.Name } | Where-Object { $_ -ne 'files' })
if ($topFiles.Count -or $topDirs.Count) { throw "the unpacked package's top folder may hold only setup.exe and files\: it also holds $(@($topFiles + $topDirs) -join ', ')" }
'  top folder: setup.exe and files\ only'
# BD-166: every PE file of the unpacked release carries this release's version resource (read back through the Windows
# version API) unless release-sources.json marks it third_party, each M14C record pins its siblings, and the order was
# stamp, Inf2Cat, signing: each signature still covers its file and each catalog lists the file's hash. --signed: this
# release signs every PE file, so an unsigned one (or this gate placed before the signing) fails too.
# --workspace: without it the check skips the capability comparison of each staged record, and -NoProvenance also
# removes the provenance gate's own reconstruction, so such a candidate would have no capability coverage at all.
# After the check v3 revision a missing or unpinned lane input fails instead of being skipped quietly, which is
# what makes passing the workspace safe to insist on here.
$r = Invoke-Headless -File $pythonExe -Arguments @($stampTool, 'check', '--package-top', $pkgRoot, '--version', $Version, '--sources', $sourcesPath, '--inf', $stampInf, '--signed', '--flavour', $Flavour, '--workspace', $Root) -TimeoutSeconds 600
$r.text
if ($r.code -ne 0) { throw 'version resources: a PE file lacks the resource of this release, or a step ran out of order (see above)' }
# The packaged copies against release-sources.json: each is its source byte for byte, the re-signed kernel driver keeps
# its recorded Authenticode digest, and only an entry that names its "release_edits" (the INF) differs otherwise.
if ($NoProvenance) {
    '  package provenance: GATE OFF by -NoProvenance (the commits of this candidate are not published yet)'
} else {
    $r = Invoke-Headless -File $pythonExe -Arguments ($provenanceArgs + @('--package', $pkg, '--package-version', $Version, '--package-flavour', $Flavour)) -TimeoutSeconds 600
    $r.text -split "`r?`n" | Where-Object { $_ -match '^(FAIL|provenance: (FAIL|PASS))' } | ForEach-Object { "  package $_" }
    if ($r.code -ne 0) { throw 'provenance: a packaged file is not the recorded one (see above)' }
}
# BD-322: the state catalog in the bytes of the staged payload, for every flavour and also with -NoProvenance (which
# skips the source-input check of provenance.py). Every state reader carries the catalog of amdgpu-state.bin; a
# router that compiles another one cannot open the store, and DWM then takes the CPU route with no message.
$r = Invoke-Headless -File $pythonExe -Arguments @('-I', (Join-Path $PSScriptRoot 'state_catalog_bytes.py'), '--payload', (Join-Path $pkg 'payload'), '--repo', $repo) -TimeoutSeconds 300
$r.text
if ($r.code -ne 0) { throw 'state catalog: a state reader of the package compiles another catalog than amdgpu-state.bin (see above)' }
$ps51 = Join-Path $env:windir 'System32\WindowsPowerShell\v1.0\powershell.exe'
$r = Invoke-Headless -File $ps51 -Arguments @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot 'test-parse51.ps1'), '-Directory', $inst) -TimeoutSeconds 120
$r.text
if ($r.code -ne 0) { throw 'a script does not parse under Windows PowerShell 5.1' }
# The CLI answers every form the installer and the lab kits call (cli-commands.json), and it and both copies of
# bc250control.dll come from one build. This one reads the flavour's subset, not the whole manifest: it demands a
# single row per packaged path, and the whole manifest holds one row per flavour for each of them.
$r = Invoke-Headless -File $ps51 -Arguments @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot 'test-cli-commands.ps1'), '-Cli', (Join-Path $pkg 'payload\tools\bc250kmd_cli.exe'), '-Sources', $sourcesPath) -TimeoutSeconds 60
$r.text
if ($r.code -ne 0) { throw 'bc250kmd_cli.exe lacks a form of cli-commands.json, or the CLI and the control DLL come from different builds' }
. (Join-Path $PSScriptRoot 'state-package.ps1')
Test-DriverStatePackage -Package $pkg -CatalogSource (Join-Path $repo 'driver\state\amdgpu-state.bin')
# The marker guard and the both-lines gate. Both read this repository and the commits that the source pins name,
# and no byte of the package, so a package round runs them at its start as well (BD-603, ReleasePreflight.psm1).
# These calls stay, so a direct build of this script still fails closed.
$pwshExe = (Get-Process -Id $PID).Path
$markerFailures = @(Get-MarkerGuardFailures -Repo $repo -GateOut (Join-Path $Out 'marker-guard') -Pwsh $pwshExe)
if ($markerFailures.Count) { throw ($markerFailures -join "`n") }
$bothLinesFailures = @(Get-BothLinesFailures -Sources $sourcesPath -Root $Root -GateOut (Join-Path $Out 'winsys-lines') -Pwsh $pwshExe)
if ($bothLinesFailures.Count) { throw ($bothLinesFailures -join "`n") }
# The packaged INF's own settings against the defaults table this package carries (BD-091, tools\quality\inf_gates.py):
# every immutable default the INF writes is the generated released value; runtime overrides belong to the shared
# state generation and survive through the installer transaction. The packaged INF, not the repository's: it re-stamps
# DriverVer, our product identity and the image comment above; the packaged file runs on a tester's computer.
$pythonExe = (Get-Command python -ErrorAction SilentlyContinue).Source
if (-not $pythonExe) { throw 'python is not on PATH: the inf-gates gate (BD-091) cannot run' }
$infGateArgs = @((Join-Path $repo 'tools\quality\inf_gates.py'))
foreach ($rf in $releaseFamilies) { $infGateArgs += @('--inf', (Join-Path $kmd $rf.inf_name)) }
$infGateArgs += @('--defaults', (Join-Path $PSScriptRoot 'installer\registry-defaults.json'), '--out', (Join-Path $Out 'inf-gates'))
$r = Invoke-Headless -File $pythonExe -Arguments $infGateArgs -TimeoutSeconds 120
$r.text
if ($r.code -ne 0) { throw 'a packaged release INF and installer\registry-defaults.json disagree about a driver setting (see above)' }
# The kernel sources of this repository compile and link with the WDK of this workspace (test-kmd-compile.ps1).
# quick.ps1 only exports the compile commands, so without this gate a C error in driver\kmd reached the release.
$r = Invoke-Headless -File $pwshExe -Arguments @('-NoProfile', '-File', (Join-Path $PSScriptRoot 'test-kmd-compile.ps1'), '-Root', $Root, '-Out', (Join-Path $Out 'kmd-compile'), '-KitVersion', $KitVersion) -TimeoutSeconds 900
$r.text
if ($r.code -ne 0) { throw 'the kernel driver of this repository does not compile and link (see above)' }

# Full owns the controls removed from the incremental KMD profile. No cache can
# supply a PASS here; the receipt identifies every executed check and its deadline.
$qualityCmd = Join-Path $repo 'tools\quality\quick.cmd'
$qualityOut = Join-Path $Out 'quality-full'
$null = Assert-TreeUnchanged $treeAtStart $treeScratch 'before the quality suite'
& $qualityCmd $Root $qualityOut $repo 'Full' (Join-Path $Root 'toolchain\nuget')
$qualityExit = $LASTEXITCODE
# An edit made while the suite ran is named first: a FAIL then may be the edit's, not the commit's.
$treeAfterGates = Assert-TreeUnchanged $treeAtStart $treeScratch 'during the quality suite'
[IO.File]::WriteAllText((Join-Path $Out 'quality-tree.json'), (([ordered]@{ repo = $repo; commit = $treeAtStart.head
    clean = $treeAtStart.clean; uncommitted_entries = @($treeAtStart.entries); uncommitted_sha256 = $treeAtStart.digest
    checked_utc = @($treeAtStart.utc, $treeAfterGates.utc) }) | ConvertTo-Json -Depth 4))
if ($qualityExit -ne 0) { throw 'Full uncached release quality gates failed' }
# A gate whose input is not in this repository records a SKIP with its reason instead of dying on a missing file
# (quick.ps1, CheckIf), and the suite still ends with 0. That is right for a bare working copy and wrong here: the
# gates below read the user-mode driver's Mesa tree, its build database and the MSVC compiler, all of which a
# release build has in front of it, so a SKIP of one of them means this package was cut without the gate that reads
# the shipped user-mode sources. The exit code does not say so, so the receipt is read.
$mustRun = @('umd-contract', 'umd-analysis', 'surface-control', 'kmd-contract', 'kmd-analysis', 'allocation-identity',
             'hang-witness', 'object-index')
$qualityReceipt = Join-Path $qualityOut 'result.json'
if (-not (Test-Path -LiteralPath $qualityReceipt)) { throw "the quality suite left no receipt at $qualityReceipt" }
$qualityResult = Get-Content -LiteralPath $qualityReceipt -Raw | ConvertFrom-Json
$qualityChecks = $qualityResult.checks
# A check that failed beside the other checks and passed alone (gate_cache.py, run_failed_again) does not stop the
# package. It is named here, in the log that the operator reads: each one is a flaky check, to record as a defect.
$ranAgain = @($qualityResult.run_again | Where-Object { $_ })
if ($ranAgain.Count) { Write-Host ("quality gates: $($ranAgain.Count) check(s) failed in the suite and passed on a second run, alone: " + ($ranAgain -join ', ')) }
$notRun = @()
# $gate, not $name: $name is the package's own name, and the check below reads it back against the package folder.
foreach ($gate in $mustRun) {
    $row = @($qualityChecks | Where-Object { $_.name -eq $gate })
    if ($row.Count -ne 1) { $notRun += "${gate}: not in the receipt"; continue }
    if ($row[0].status -ne 'PASS') { $notRun += "$gate $($row[0].status): $($row[0].reason)" }
}
if ($notRun.Count) { throw ("a release needs every gate of the user-mode sources: " + ($notRun -join '; ')) }

Write-Host 'manifest'
# Optional signed Nagi EFI + CKS kit (package-efi-kit.ps1 output) staged into payload\efi\ AFTER Test-PackageIdentity
# and provenance.py verified the unsigned release-sources.json efi-stage artifact, and BEFORE manifest.components and
# manifest.files are hashed. When release-sources.json already staged payload\efi\bc250-stage.efi, prove that the
# signed kit binary carries the exact same PE image identity (CryptCATAdminCalcHashFromFileHandle2) before replacing it.
$efiKitRows = @()
if ($EfiKitDir) {
    $kitCip = Assert-EfiKitDir $EfiKitDir
    $efiDest = Join-Path $pkg 'payload\efi'
    [void][IO.Directory]::CreateDirectory($efiDest)
    $existingStage = Join-Path $efiDest 'bc250-stage.efi'
    if (Test-Path -LiteralPath $existingStage -PathType Leaf) {
        # ReleasePreflight.psm1 holds the comparison; a package round runs it on the registered source of the row,
        # before the package copy exists (BD-603).
        $stageFailures = @(Get-EfiStageFailures -KitDir $EfiKitDir -PinnedStage $existingStage -Python $pythonExe)
        if ($stageFailures.Count) { throw ($stageFailures -join "`n") }
    }
    # The manifest of the kit names every file of the kit, and the package carries them all: the loader,
    # its settings, the key files, the policy, the additional terms, the table of the kit and the manifest
    # itself. One list, written when the kit was packed, so a new file of a kit needs no change here.
    $kitManifestName = 'kit-manifest.json'
    $kitManifest = Get-Content -LiteralPath (Join-Path $EfiKitDir $kitManifestName) -Raw | ConvertFrom-Json
    $kitRecords = @($kitManifest.files)
    if (-not $kitRecords.Count) { throw "-EfiKitDir $kitManifestName names no file ($EfiKitDir)" }
    $efiCopied = @()
    foreach ($rec in $kitRecords) {
        $efiName = [string]$rec.name
        $sp = Join-Path $EfiKitDir $efiName
        if (-not (Test-Path -LiteralPath $sp -PathType Leaf)) {
            throw "-EfiKitDir $kitManifestName names $efiName, which is not in the kit ($EfiKitDir)"
        }
        $said = (Get-FileHash -LiteralPath $sp -Algorithm SHA256).Hash.ToUpperInvariant()
        if ($said -ne ([string]$rec.sha256).ToUpperInvariant()) {
            throw "-EfiKitDir $efiName does not match its record in $kitManifestName ($EfiKitDir)"
        }
        Copy-Item -LiteralPath $sp -Destination (Join-Path $efiDest $efiName) -Force
        $efiCopied += $efiName
    }
    Copy-Item -LiteralPath (Join-Path $EfiKitDir $kitManifestName) -Destination (Join-Path $efiDest $kitManifestName) -Force
    $efiCopied += $kitManifestName
    if ($efiCopied -notcontains $kitCip.Name) {
        throw "-EfiKitDir $kitManifestName does not name the policy $($kitCip.Name) ($EfiKitDir)"
    }
    $sourcePaths = @{}
    foreach ($sf in $sources.files) { $sourcePaths[[string]$sf.path] = $true }
    foreach ($efiName in $efiCopied) {
        $efiRel = "payload/efi/$efiName"
        if (-not $sourcePaths.ContainsKey($efiRel)) {
            $efiKitRows += [pscustomobject]@{ component = 'efi-stage'; path = $efiRel }
        }
    }
    '  efi kit: staged {0} file(s) into payload\efi ({1})' -f $efiCopied.Count, ($efiCopied -join ', ')
}
# Where each payload directory lands on the tester PC (install.ps1 does the copying).
$familyInfByRelPath = @{}
foreach ($rf in $releaseFamilies) {
    $familyInfByRelPath["payload/kmd/$($rf.inf_name)"] = [string]$rf.inf_name
    $familyInfByRelPath["payload/kmd/$($rf.cat_name)"] = [string]$rf.inf_name
}
function Get-InstallLocation([string]$PackagePath) {
    $leaf = Split-Path $PackagePath -Leaf
    if ($familyInfByRelPath.ContainsKey($PackagePath)) {
        return ('DriverStore (' + $familyInfByRelPath[$PackagePath] + ')\' + $leaf)
    }
    switch -Regex ($PackagePath) {
        '^payload/kmd/(.+)$' { return ('DriverStore (bc250kmd.inf)\' + $Matches[1].Replace('/', '\')) }
        '^payload/tpm/driver/(.+)$' { return ('<InstallDir>\tpm\driver\' + $Matches[1].Replace('/', '\')) }
        '^payload/system32/' { return "%SystemRoot%\System32\$leaf" }
        '^payload/syswow64/' { return "%SystemRoot%\SysWOW64\$leaf" }
        '^payload/wow64/(\w+)/' { return "<InstallDir>\wow64\$($Matches[1])\$leaf" }
        '^payload/firmware/' { return "C:\BC250\firmware\$leaf" }
        '^payload/cert/' { return 'LocalMachine Root and TrustedPublisher' }
        # The Microsoft Visual C++ runtime installer runs from the package and is never copied anywhere: the files it
        # installs are Microsoft's own, in System32, under Microsoft's version rules. install.ps1 copies the payload
        # directories it names in $dirs, and redist is not one of them. LunarG's Vulkan Runtime installer is the same
        # kind of file: it runs from the package and puts the two Vulkan loaders in System32 and SysWOW64.
        '^payload/redist/VulkanRT-' { return 'run from the package (LunarG installs the Vulkan loader in System32 and SysWOW64)' }
        '^payload/redist/' { return 'run from the package (Microsoft installs its own files in System32)' }
        '^payload/(.+)$' { return ('<InstallDir>\' + $Matches[1].Replace('/', '\')) }
    }
    return $null
}
$components = @()
$extra = @($taskScripts | ForEach-Object { [pscustomobject]@{ component = 'tool'; path = "payload/tools/$_" } }) + @([pscustomobject]@{ component = 'tool'; path = 'payload/tools/families.json' }, [pscustomobject]@{ component = 'certificate'; path = 'payload/cert/amdgpu-wddm-release.cer' }) + $tuningRows + $wallpaperRows + $nagiUsbRows + $efiKitRows
$existingSrcPaths = @{}
foreach ($sf in $sources.files) { $existingSrcPaths[[string]$sf.path] = $true }
foreach ($rf in $releaseFamilies) {
    $rfInfRel = "payload/kmd/$($rf.inf_name)"
    $rfCatRel = "payload/kmd/$($rf.cat_name)"
    if (-not $existingSrcPaths.ContainsKey($rfInfRel)) { $extra += [pscustomobject]@{ component = 'kmd'; path = $rfInfRel } }
    if (-not $existingSrcPaths.ContainsKey($rfCatRel)) { $extra += [pscustomobject]@{ component = 'kmd'; path = $rfCatRel } }
}
if ($hasTpmDriver) { $extra += [pscustomobject]@{ component = 'tpm-servicer'; path = 'payload/tpm/driver/tpmserv.cat' } }
foreach ($f in $sources.files + $extra) {
    $packagePath = [string]$f.path
    if ($driverMembersBySource.ContainsKey($packagePath)) { $packagePath = [string]$driverMembersBySource[$packagePath].path }
    $p = Join-Path $pkg ($packagePath -replace '/', '\')
    $ver = (Get-Item -LiteralPath $p).VersionInfo.FileVersion
    $row = [ordered]@{ role = $f.component; package_path = $packagePath; source_path = [string]$f.path; install_path = (Get-InstallLocation $packagePath); version = $(if ($ver) { $ver.Trim() } else { $null }); sha256 = (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash }
    if ($familyInfByRelPath.ContainsKey($packagePath)) { $row['driver_inf'] = $familyInfByRelPath[$packagePath] }
    $components += $row
}
# Downloaded at install time: no package path, the same install path and SHA256 check in the control application.
$fwOwners = @{}
foreach ($fid in $fwFamilies.Keys) {
    $ownerInf = [string]$fwFamilies[$fid].inf
    foreach ($ff in @($fwFamilies[$fid].files)) {
        if ($ff.name -ceq 'LICENSE.amdgpu') { continue }
        if (-not $fwOwners.ContainsKey($ff.name)) { $fwOwners[$ff.name] = @() }
        if ($fwOwners[$ff.name] -cnotcontains $ownerInf) { $fwOwners[$ff.name] += $ownerInf }
    }
}
foreach ($f in $fwFiles) {
    $owners = if ($fwOwners.ContainsKey($f.name)) { @($fwOwners[$f.name]) } else { @() }
    $fwInstalled = if ($f.name -ceq 'LICENSE.amdgpu') { '<InstallDir>\licenses\LICENSE.amdgpu' }
        else { "DriverStore ($($owners[0]))\$($f.name)" }
    $fwRow = [ordered]@{ role = 'firmware'; package_path = $null; install_path = $fwInstalled; version = $null; sha256 = $f.sha256 }
    if ($owners.Count -eq 1) { $fwRow['driver_inf'] = $owners[0] }
    $components += $fwRow
}
# The optional components of this release (installer\components.ps1): our llama.cpp build and our Ollama build are
# release assets, not package files. tools\release\components.json is the pinned list; this writes it into the package
# as installer\components.json with {release} expanded, and manifest.json names it under optional_components, so the
# existing package-integrity check covers it like every other file. A component whose asset SHA-256 is not filled in
# has no pin: it stays in the list, the installer refuses it with a plain message and downloads nothing. A package can
# therefore be built before its component zips are uploaded, and it will not install one unchecked.
. (Join-Path $PSScriptRoot 'installer\components.ps1')
$optionalComponents = $null
$componentSource = Join-Path $PSScriptRoot 'components.json'
if (Test-Path -LiteralPath $componentSource -PathType Leaf) {
    $cmJson = Get-Content -LiteralPath $componentSource -Raw | ConvertFrom-Json
    $cmJson.release = $Version
    if ($cmJson.PSObject.Properties['comment']) { $cmJson.PSObject.Properties.Remove('comment') }
    foreach ($c in @($cmJson.components)) {
        if ($c.PSObject.Properties['comment']) { $c.PSObject.Properties.Remove('comment') }
        $c.asset.name = ([string]$c.asset.name).Replace('{release}', $Version)
        $c.asset.url_templates = @(@($c.asset.url_templates) | ForEach-Object { ([string]$_).Replace('{release}', $Version) })
    }
    $cmProblems = @(Test-ComponentsManifest $cmJson)
    if ($cmProblems.Count) { throw "tools\release\components.json: $($cmProblems -join '; ')" }
    # An asset name that carries no {release} is the literal name of one release's asset. When it names another
    # release's train than this build, its address is a 404 at install time, and only a tester would find out. The
    # asset is downloaded by its SHA-256, so the name is the one thing nothing else checks.
    # The token is read whole, with the "vR" of a second issue (0.7.216.100-tester.29v2): read without it, the
    # warning would name this release tester.29.
    if ($Version -match 'tester\.(\d+(?:v\d+)?)') {
        $thisTrain = $Matches[1]
        foreach ($c in @($cmJson.components)) {
            $assetName = [string]$c.asset.name
            if ($assetName -match 'tester\.(\d+(?:v\d+)?)' -and $Matches[1] -ne $thisTrain) {
                "  WARNING: component '$([string]$c.id)' names the asset $assetName, which carries tester.$($Matches[1]) while this release is tester.$thisTrain. Upload the asset under that name, or write the new name, size and sha256 into tools\release\components.json."
            }
        }
    }
    [IO.File]::WriteAllText((Join-Path $pkg 'installer\components.json'), ($cmJson | ConvertTo-Json -Depth 8))
    $cmPinned = @(@($cmJson.components) | Where-Object { -not (Get-ComponentPinProblem $_) } | ForEach-Object { [string]$_.id })
    $cmUnpinned = @(@($cmJson.components) | Where-Object { Get-ComponentPinProblem $_ } | ForEach-Object { [string]$_.id })
    $optionalComponents = [ordered]@{
        file = 'installer/components.json'
        models_dir = [string]$cmJson.models_dir
        offered = @(@($cmJson.components) | ForEach-Object { [string]$_.id })
        pinned = $cmPinned
        unpinned = $cmUnpinned
        models = @(@($cmJson.models) | ForEach-Object { [string]$_.id })
    }
    '  components: {0} offered ({1}), {2} with a pinned download, {3} models offered' -f @($cmJson.components).Count, (@($optionalComponents.offered) -join ', '), $cmPinned.Count, @($cmJson.models).Count
    foreach ($id in $cmUnpinned) { "  WARNING: component '$id' has no SHA-256 in tools\release\components.json: this package will refuse it. Upload its zip as a release asset and fill size and sha256." }
} else { '  components: tools\release\components.json is not in this workspace: this package offers no optional component' }

# The compatibility record (installer\compatibility.ps1, GUI plan C7): written from the final INF, installer and payload,
# listed in manifest.json like every other file, and verified below once the manifest exists.
. (Join-Path $PSScriptRoot 'installer\engine.ps1')
. (Join-Path $PSScriptRoot 'installer\release-witness.ps1')
. (Join-Path $PSScriptRoot 'installer\compatibility.ps1')
$versionIdentity = New-PackageVersionIdentity -Release $Version -DriverDate $driverDateText -KmdBuild ([string]$sources.kmd_version) -KmdAbi ([string]$sources.kmd_abi) -KmdSha256 $kmdSha
$compat = New-CompatibilityRecord -PackageRoot $pkg -Version $Version -Firmware $firmware -KmdBuild ([string]$sources.kmd_version) -KmdAbi ([string]$sources.kmd_abi) -DriverVer $DriverVer -VersionIdentity $versionIdentity
if ($compat.no_live_rebind.method -ne 'di-install-as-set' -or $compat.no_live_rebind.reboot_directive) { throw 'compatibility record: deferred driver-set contract missing' }
[IO.File]::WriteAllText((Join-Path $pkg $script:CompatibilityFile), ($compat | ConvertTo-Json -Depth 8))
'  compatibility record: engine {0}, {1}, {2} firmware files, settings table schema {3}' -f $compat.engine.contract, $compat.no_live_rebind.method, @($compat.firmware.files).Count, $compat.settings.table_schema
# The table "what is in this package": one row for each file, with its role, its version, the licence of the work of
# this project in it, and the commit it was built from. It comes from release-sources.json and from the records that
# this build already holds. It is written before the file walk below, so manifest.json records it like every other
# file of the package, and tools\release\package_contents.py check reads it back after the manifest is written.
$script:builtUtc = [DateTime]::UtcNow.ToString('o')
# The commit of the recipe: the row of a file that this build copies instead of building names this
# repository at this commit. A build without it cannot say where such a file comes from.
$recipeCommit = (& git -C $repo rev-parse HEAD 2>$null)
if ($LASTEXITCODE -ne 0 -or -not $recipeCommit) { throw 'the commit of the repository is not known (git rev-parse HEAD failed)' }
$recipeCommit = $recipeCommit.Trim()
# The table names every file of the package, so it reads the file list before it is written. The
# hashes come later, with the manifest: this list needs the names alone.
$tableFiles = @(Get-ChildItem -LiteralPath $pkg -Recurse -File | Sort-Object FullName | ForEach-Object { [ordered]@{ path = ($_.FullName.Substring($pkg.Length + 1) -replace '\\', '/') } })
$contentsManifest = Join-Path $Out ("contents-manifest-$Flavour.json")
[IO.File]::WriteAllText($contentsManifest, (([ordered]@{
    name = $name; version = $Version; flavour = $Flavour; built_utc = $script:builtUtc
    recipe = [ordered]@{ repo = [string]$sources.recipe_repository; commit = $recipeCommit }
    components = $components
    setup = Get-SetupManifest
    licenses = @(@($sources.licenses | ForEach-Object { [ordered]@{ file = "licenses/$($_.file)"; repository = $_.repository; path = $_.path; ref = $_.ref } }) + @($ownLicences | ForEach-Object { [ordered]@{ file = "licenses/$($_.file)"; repository = $_.repository; path = $_.path; ref = $recipeCommit } }))
    sources = $sources.sources
    files = $tableFiles
}) | ConvertTo-Json -Depth 8))
$r = & $pythonExe "$repo\tools\release\package_contents.py" write --package $pkg --manifest $contentsManifest --sources $sourcesPath --data "$repo\tools\quality\licence_tags.toml" --flavour $Flavour 2>&1
$r | ForEach-Object { "  $_" }
if ($LASTEXITCODE -ne 0) { throw 'tools\release\package_contents.py write failed (see above)' }

$files = @()
foreach ($f in Get-ChildItem -LiteralPath $pkg -Recurse -File | Sort-Object FullName) {
    $rel = $f.FullName.Substring($pkg.Length + 1) -replace '\\', '/'
    # BD-342: signing changes a file's SHA-256 and not its image. A reader that does not know the field ignores it.
    $image = if ($rel -match '\.(sys|dll|exe)$') { Get-PeImageHash $f.FullName $pythonExe } else { $null }
    $files += [ordered]@{ path = $rel; sha256 = (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash; size = $f.Length
                          image_sha256 = $image }
}
# The registry defaults: one table (installer\registry-defaults.json) that install.ps1 applies and the control
# application's reset reads from here.
$regDefaults = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'installer\registry-defaults.json') -Raw | ConvertFrom-Json
foreach ($g in 'parameters', 'desktop_router', 'app_router', 'd3d12_applications', 'graphics_drivers') { if (-not $regDefaults.defaults.$g) { throw "registry-defaults.json: defaults.$g missing" } }
foreach ($n in 'EnableGpuPresentBlit', 'EnableCddDwmInterop', 'DpmMode', 'DpmMaxMHz', 'CuMode') { if ($null -eq $regDefaults.defaults.parameters.$n) { throw "registry-defaults.json: parameters.$n missing" } }
# The graphics cores of an install (BD-077): the table names the number the driver starts with, and the only numbers
# the driver and the control application accept are the firmware's 24 and all 40. A package that names another number
# would install a value the driver refuses (reason INVALID_SETTING) and a number the application cannot show.
$cuDefault = [int]$regDefaults.defaults.parameters.CuMode
if ($cuDefault -ne 24 -and $cuDefault -ne 40) { throw "registry-defaults.json: parameters.CuMode is '$cuDefault', not 24 or 40" }
if ($null -eq $regDefaults.defaults.desktop_router.DwmForceCpu) { throw 'registry-defaults.json: desktop_router.DwmForceCpu missing' }
# How long Windows waits for the graphics (BD-079): inside the range the control application offers, or the app would
# show a release default it cannot choose (tools/win/amdgpu_wddm_control/src/TdrSetting.cs, Min and Max).
$tdrDefault = $regDefaults.defaults.graphics_drivers.TdrDelay
if ($null -eq $tdrDefault -or $tdrDefault -lt 2 -or $tdrDefault -gt 60) { throw "registry-defaults.json: graphics_drivers.TdrDelay is '$tdrDefault', not a number of seconds between 2 and 60" }
if (-not $regDefaults.legacy_applied) { throw 'registry-defaults.json: legacy_applied missing' }
'  registry defaults: {0} parameters, DwmForceCpu {1}, TdrDelay {2} s, CuMode {3}' -f @($regDefaults.defaults.parameters.PSObject.Properties).Count, $regDefaults.defaults.desktop_router.DwmForceCpu, $tdrDefault, $cuDefault
# The H.264 encoder MFT switch (M15.11): manifest.json carries it, so the package itself says whether the installer
# registers the transform (installer\mft-h264.ps1, driver/umd/mft-h264/INSTALL.md). The identifiers must be the ones
# the installer and the DLL use; a release that registers the encoder has to carry its DLL.
. (Join-Path $PSScriptRoot 'installer\mft-h264.ps1')
$mftRelease = $null
if ($sources.PSObject.Properties['mft_h264']) {
    $mftRelease = [ordered]@{ register = [bool]$sources.mft_h264.register; package_path = [string]$sources.mft_h264.package_path
        clsid = [string]$sources.mft_h264.clsid; friendly_name = [string]$sources.mft_h264.friendly_name }
    if ($mftRelease.clsid -ne $script:MftClsid) { throw "release-sources.json mft_h264.clsid $($mftRelease.clsid) is not the installer's $($script:MftClsid)" }
    if ($mftRelease.friendly_name -ne $script:MftFriendlyName) { throw "release-sources.json mft_h264.friendly_name '$($mftRelease.friendly_name)' is not the installer's '$($script:MftFriendlyName)'" }
    if ($driverMembersBySource.ContainsKey($mftRelease.package_path)) { $mftRelease.package_path = [string]$driverMembersBySource[$mftRelease.package_path].path }
    if ($mftRelease.register -and $mftRelease.package_path -ne 'payload/kmd/mft/amdgpu_wddm_mft_h264.dll') { throw 'MFT must be part of the DriverStore package' }
    if ($mftRelease.register -and -not (Test-Path -LiteralPath (Join-Path $pkg ($mftRelease.package_path -replace '/', '\')))) {
        throw "release-sources.json registers the H.264 encoder MFT, but the package has no $($mftRelease.package_path): add its files row"
    }
    '  H.264 encoder MFT: {0} ({1} {2})' -f $(if ($mftRelease.register) { 'registered by the installer' } else { 'not registered by this release' }), $mftRelease.package_path, $mftRelease.clsid
}
# The package names itself after its folder. A loop that took $name for its own variable once named tester.28 r1
# after the Ollama asset, and the validation suite then found no zip beside the folder.
if ($name -ne (Split-Path -Leaf $pkgRoot)) { throw "build-release: the package name is '$name', its folder is '$(Split-Path -Leaf $pkgRoot)'" }
# The OpenGL ICD (BD-076, GitHub issue #8): manifest.json carries the switch, so the package itself says whether the
# installer registers an OpenGL driver and for which architectures ("architectures"), and this gate holds the payload
# to the contract. Every architecture of that list must be in the package, as an image of the right machine that
# exports every Drv entry point the OpenGL runtime calls (installer\common.ps1 holds the list and the sources of the
# contract): a file that does not is no ICD, and a registration naming it would leave every OpenGL application of that
# architecture on the tester's computer without a driver, instead of the software renderer Windows gives it without a
# registration. A missing file is never a silent skip: the build stops here and names what is missing.
# The other way round stops the build as well, and the reason is the wow64 tree: the installer copies that tree whole,
# so a file of an architecture this release does not register would be copied into the install root and deleted again
# by the narrowing step of the same run, while manifest.json carries a component row that says it is installed. The
# package has to say which of the two it means - register that architecture, or drop its files row - and
# test-wow64.ps1 and test-opengl-icd.ps1 hold a cut package to the same rule. Both rules are
# installer\common.ps1 Get-OpenGlPayloadProblems, so the build and the gates read one rule.
$glRelease = $null
if ($sources.PSObject.Properties['opengl_icd']) {
    # The source slots keep their build provenance; only the release descriptor
    # changes to the catalog-covered package paths before payload verification.
    foreach ($property in 'package_path','package_path_wow') {
        $oldGlPath = [string]$sources.opengl_icd.$property
        if ($driverMembersBySource.ContainsKey($oldGlPath)) { $sources.opengl_icd.$property = [string]$driverMembersBySource[$oldGlPath].path }
    }
    $gl = Get-OpenGlReleaseSwitch -Manifest $sources -PackageRoot $pkg
    $glRelease = [ordered]@{ register = [bool]$gl.register; architectures = @($gl.architectures)
        package_path = [string]$gl.package_path; package_path_wow = [string]$gl.package_path_wow
        value_type = [string]$gl.value_type; version = [int]$gl.version; flags = [int]$gl.flags }
    if ($gl.register) {
        $glPayload = @(Get-OpenGlPayloadProblems -Switch $gl)
        if ($glPayload.Count) { throw ('release-sources.json: ' + ($glPayload -join '; ')) }
        $glFiles = @(Get-OpenGlArchFiles -Switch $gl)
        $glProblems = @()
        foreach ($f in $glFiles) { $glProblems += @(Test-OpenGlIcdFile -Path $f.source -Machine $f.machine) }
        if ($glProblems.Count) { throw ('OpenGL ICD payload: ' + ($glProblems -join '; ')) }
        # The counted exports of each file, not the length of the contract list: the line says what the package holds.
        $glShown = (@($glFiles | ForEach-Object { '{0} ({1}, {2} Drv entry points)' -f $_.package_path, $_.arch, @(Get-PeExportNames $_.source | Where-Object { $_ -like 'Drv*' }).Count }) -join ' and ')
        '  OpenGL ICD: {0}, all {1} of the contract, {2}, version {3}, flags {4}' -f $glShown, @($script:OpenGlDrvExports).Count, $gl.value_type, $gl.version, $gl.flags
        if (-not $gl.register_x86) { '  OpenGL ICD: no 32-bit registration in this release; 32-bit OpenGL programs keep the renderer of Windows itself' }
    } else {
        '  OpenGL ICD: not registered by this release'
    }
}
# The symbols of the shipped files (symbols.py). A crash report from a tester, a dump from the lab and a
# debugger session all need the symbols of the exact bytes that ran, and a PDB is larger than the driver, so
# the package carries none of them: the archive stands beside this build, one directory per flavour, mirroring
# the payload layout (three builds of the RADV ICD all record the name vulkan_radeon.pdb). The manifest records
# the GUID and age of each PE's own debug directory, which no other build repeats, so the archived file can be
# tied to the shipped byte later. The archive never goes into the package and never onto GitHub.
Write-Host 'symbols'
$symbolArchive = Join-Path $Out "symbols\$Flavour"
$symbolRecords = Join-Path $Out "symbols-$Flavour.json"
$r = Invoke-Headless -File $pythonExe -Arguments @((Join-Path $PSScriptRoot 'symbols.py'), 'archive',
    '--sources', $sourcesPath, '--root', $Root, '--package', $pkg, '--out', $symbolArchive,
    '--records', $symbolRecords) -TimeoutSeconds 600
$r.text
if ($r.code -ne 0) { throw 'symbols: a shipped file has no symbol file of its own build (see above)' }
$symbols = [ordered]@{ archive = "symbols/$Flavour"; in_package = $false
    files = (Get-Content -LiteralPath $symbolRecords -Raw | ConvertFrom-Json) }

# The update identity of each component kind (nagi_update.py identity, docs/design/self-update.md): the installed
# release names the content it installed, so that the update of a later release can tell which kinds changed.
$r = Invoke-Headless -File $pythonExe -Arguments @((Join-Path $PSScriptRoot 'nagi_update.py'), 'identity', '--package', $pkg) -TimeoutSeconds 300
if ($r.code -ne 0) { throw "nagi_update.py identity failed: $($r.text)" }
$updateComponents = $r.text | ConvertFrom-Json
'  update identity: driver {0} ({1} files), apps {2} ({3} files)' -f $updateComponents.driver.content_id.Substring(0, 12), $updateComponents.driver.files,
    $updateComponents.apps.content_id.Substring(0, 12), $updateComponents.apps.files

$manifest = [ordered]@{
    schema = 1
    driver_package = $driverPackage
    flavour = $Flavour
    driver_signing = [ordered]@{
        mode = $(if ($MockAttestation) { 'mock-attestation' } else { 'candidate-no-mock' })
        verification = $ExpectedSigningRoot
        certificate_thumbprint = $release.Thumbprint
        submitted_payload_sha256 = $payloadDigest
    }
    name = $name
    release = $Version
    version = $Version
    kmd_version = $DriverVer
    version_identity = $versionIdentity
    kmd_build = $sources.kmd_version
    kmd_abi = $sources.kmd_abi             # BC250_KMD_VERSION, what bc250kmd_cli info reports (start-confirm, verify)
    built_utc = $script:builtUtc
    # Which of the three the work-ledger gate did: enforced (clean), debt-accepted, or absent.
    # The package states it itself, so a build that waved the gate cannot look like a gated one.
    work_ledger_gate = $script:ledgerGate
    work_ledger_gate_reason = $script:ledgerGateReason
    # enforced, or skipped by -NoProvenance in a lab candidate whose commits are not published yet.
    provenance_gate = $script:provenanceGate
    provenance_gate_reason = $script:provenanceGateReason
    release_certificate = $release.Thumbprint
    # BD-160: the signer of the files outside the driver package and of the single-file setup: 'test' (the release
    # certificate above) or 'store' (a publisher certificate of the Windows store, with a time stamp).
    user_mode_signing = [ordered]@{ mode = $userSigner.mode; certificate_thumbprint = $userSigner.thumbprint
        timestamp_url = $userSigner.timestamp_url; subject = $userSigner.subject }
    # The setup window: the one file of the zip that is not under the package root, because the unpacked release puts
    # it in the top folder. "file" is a name, not a path: the unpacked release keeps it beside
    # files\, a kept repair set and a prepared folder keep their copy in the package root (common.ps1,
    # Get-PackageSetupExe). Test-PackageManifest hashes it wherever it is, so verify covers it like every other file.
    setup = Get-SetupManifest
    control_app_exe = $sources.control_app_exe
    system_tuning = $tuningManifest
    mft_h264 = $mftRelease        # the H.264 encoder MFT switch; absent in a release that has no encoder at all
    opengl_icd = $glRelease       # the OpenGL ICD switch (BD-076); absent in a release that has no GL ICD at all
    optional_components = $optionalComponents   # the extras (installer/components.json); $null in a release without any
    sources = $sources.sources
    symbols = $symbols            # where this build's symbol files are, and which file belongs to which byte
    firmware = $firmware
    defaults = $regDefaults.defaults
    licenses = @(@($sources.licenses | ForEach-Object { [ordered]@{ file = "licenses/$($_.file)"; repository = $_.repository; path = $_.path; ref = $_.ref; sha256 = $_.sha256 } }) + @($ownLicences | ForEach-Object { [ordered]@{ file = "licenses/$($_.file)"; repository = $_.repository; path = $_.path; ref = $recipeCommit; sha256 = $_.sha256 } }))
    update_components = $updateComponents   # the update identity of each kind (docs/design/self-update.md)
    components = $components
    # BD-342: where the image identities of the payload are written (beside the zip, like the submission CAB):
    # a signature changes a file's SHA-256, not its image hash.
    source_identity = [ordered]@{ file = 'driver-image-identities.json'; location = 'the package output folder, beside the zip'; scope = 'driver package' }
    files = $files
}
[IO.File]::WriteAllText((Join-Path $pkg 'manifest.json'), ($manifest | ConvertTo-Json -Depth 8))
# Every link of CONTENTS.md against the finished manifest: each row names a file that the package holds, each licence
# text is in licenses\, and each commit stands in the repository table of the same document. No network.
$r = & $pythonExe "$repo\tools\release\package_contents.py" check --package $pkg 2>&1
$r | ForEach-Object { "  $_" }
if ($LASTEXITCODE -ne 0) { throw 'CONTENTS.md of the package has a link that the package does not hold (see above)' }
# The archive read back against the package that ships, the way the version stamps are read back: every PE of
# the package has its symbol file in the archive, and that file carries the identity the PE names.
$r = Invoke-Headless -File $pythonExe -Arguments @((Join-Path $PSScriptRoot 'symbols.py'), 'check',
    '--package', $pkg, '--symbols', $symbolArchive, '--sources', $sourcesPath) -TimeoutSeconds 600
$r.text
if ($r.code -ne 0) { throw 'symbols: the archive does not match the package that ships (see above)' }
$cv = Test-CompatibilityRecord -PackageRoot $pkg
if (-not $cv.ok) { throw "compatibility record does not verify: $($cv.detail)" }
'  compatibility record verifies against the package'
Invoke-FlavourGate 'flavour-gate' @('--manifest', (Join-Path $pkg 'manifest.json'))
Compress-Archive -Path $pkgRoot -DestinationPath $zip
'{0} files under files\ plus setup.exe, package {1}' -f $files.Count, $pkgRoot
'zip {0} SHA256 {1}' -f $zip, (Get-FileHash -LiteralPath $zip).Hash

# The single-file installer, beside the zip: one exe that carries this whole release inside it, for a tester who would rather download one
# file than unpack an archive. The zip stays: it is the same release, and a tester who already has it changes
# nothing. make-setup-exe.ps1 -Check is the gate - it reads the exe back and compares every file of the payload with
# the file of this package, byte for byte, and -ReleaseZip compares it with the entries of the zip written above, so an exe
# whose payload is not the files of this release's archive cannot be published.
$setupSuffix = if ($Flavour -eq 'lab') { '-lab' } else { '' }
$setupOne = Join-Path $Out "amdgpu-wddm-setup-$Version$setupSuffix.exe"
& (Join-Path $PSScriptRoot 'make-setup-exe.ps1') -PackageTop $pkgRoot -Out $setupOne -Check -ReleaseZip $zip | ForEach-Object { "  $_" }
if (-not (Test-Path -LiteralPath $setupOne -PathType Leaf)) { throw "make-setup-exe.ps1 wrote no $setupOne" }
# BD-160: the single file is signed as a whole, after it is written: up to tester.35 it carried the window's signature
# in its middle, and Windows read it as not signed. -CheckSigned then proves that the signed file is the checked file
# plus its certificate table, and the payload checks run again on the signed bytes.
Invoke-UserModeSign $setupOne
& (Join-Path $PSScriptRoot 'make-setup-exe.ps1') -PackageTop $pkgRoot -Out $setupOne -CheckSigned -ReleaseZip $zip | ForEach-Object { "  $_" }
if ($userSigner.mode -eq 'test') {
    . (Join-Path $PSScriptRoot 'driver-signature.ps1')
    Test-DriverFileSignature -Path $setupOne -SignTool $signtool -ExpectedRoot $ExpectedSigningRoot -TestCertificate $cer
}
'  single exe signed ({0} {1})' -f $userSigner.mode, $userSigner.thumbprint

# The update assets of the release flavour (docs/design/self-update.md): the apps pack, the update manifest and its
# signature, beside the zip, with the names the control application downloads. The manifest is signed by the
# user-mode signer as a detached CMS message (signtool /p7), wrapped into a ContentInfo, and then checked as the
# installed release checks it: in Windows PowerShell 5.1, against the pinned list of nagi-update.ps1. A signer that is
# not on that list stops the build, because no installed release would take its update.
if ($Flavour -eq 'release') {
    Write-Host 'update assets'
    $updateMin = $(if ($UpdateMinInstalled) { $UpdateMinInstalled } else { [string]$sources.supersedes.release })
    $r = Invoke-Headless -File $pythonExe -Arguments @((Join-Path $PSScriptRoot 'nagi_update.py'), 'packs', '--package', $pkg, '--release', $Version, '--out', $Out) -TimeoutSeconds 300
    if ($r.code -ne 0) { throw "nagi_update.py packs failed: $($r.text)" }
    $appsPack = Join-Path $Out "nagi-apps-$Version.zip"
    $updateManifest = Join-Path $Out 'nagi-update.json'
    $r = Invoke-Headless -File $pythonExe -Arguments @((Join-Path $PSScriptRoot 'nagi_update.py'), 'manifest', '--package', $pkg, '--release-zip', $zip,
        '--apps-pack', $appsPack, '--min-installed', $updateMin, '--out', $updateManifest) -TimeoutSeconds 300
    if ($r.code -ne 0) { throw "nagi_update.py manifest failed: $($r.text)" }
    '  ' + $r.text.Trim()
    $p7Dir = Join-Path $Out 'nagi-update-p7'
    [void][IO.Directory]::CreateDirectory($p7Dir)
    $r = Invoke-Headless -File $signtool -Arguments (Get-ManifestSignToolArguments -Signer $userSigner -Path $updateManifest -OutDir $p7Dir -Pfx $pfx -Password $pass) -TimeoutSeconds 300
    if ($r.code -ne 0) { throw "signtool /p7 $updateManifest ($($userSigner.mode)) failed: $($r.text -replace [regex]::Escape($pass), '<redacted>')" }
    $updateSignature = Join-Path $Out 'nagi-update.json.p7s'
    [IO.File]::WriteAllBytes($updateSignature, (ConvertTo-CmsContentInfo ([IO.File]::ReadAllBytes((Join-Path $p7Dir 'nagi-update.json.p7')))))
    Remove-Item -LiteralPath $p7Dir -Recurse -Force
    $q = { param($s) "'" + $s.Replace("'", "''") + "'" }
    $check = "& { . $(& $q (Join-Path $PSScriptRoot 'installer\nagi-update.ps1')); `$r = Test-NagiManifestSignature -ManifestPath $(& $q $updateManifest) -SignaturePath $(& $q $updateSignature); " +
        "if (`$r.ok) { 'signer ' + `$r.thumbprint + ' is pinned'; exit 0 }; `$r.reason; exit 1 }"
    $r = Invoke-Headless -File 'powershell.exe' -Arguments @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-Command', $check) -TimeoutSeconds 120
    if ($r.code -ne 0) { throw "the update manifest signature does not verify as the installed release checks it: $($r.text.Trim())" }
    '  update manifest signed: {0}' -f $r.text.Trim()
    foreach ($f in $appsPack, $updateManifest, $updateSignature) { '  {0} SHA256 {1}' -f (Split-Path -Leaf $f), (Get-FileHash -LiteralPath $f).Hash }
} else {
    '  update assets: none for the lab flavour (GitHub carries the release flavour only)'
}
$pass = $null
'single exe {0} SHA256 {1}' -f $setupOne, (Get-FileHash -LiteralPath $setupOne).Hash
