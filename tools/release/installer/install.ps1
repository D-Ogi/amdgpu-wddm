# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# amdgpu-wddm tester installer, v0. Run install.cmd as administrator from the unpacked package folder.
#
# Three phases, resumed automatically from %ProgramData%\amdgpu-wddm\installer\state.json:
#   1. preflight, System Restore point, test signing on, then an automatic restart. Skipped when test signing is
#      already active in the running boot.
#   2. certificate, user-mode drivers, firmware, driver-set staging; automatic restart to bind the new KMD.
#      Resume, check the binding, write registry and tasks; automatic configuration restart. No live GPU/DWM restart.
#   3. verify: driver bound, version, start health, D3D12 device at feature level 12_1, Vulkan enumerates the GPU.
# -DryRun runs every check and prints every change without making it. -Verify runs phase 3 only.
# Network: the package does not contain the AMD GPU firmware. Phase 2 downloads it from linux-firmware at the commit
# pinned in manifest.json (kernel.org, GitLab mirror as fallback) and checks each SHA256, or takes it from a local
# folder (-FirmwareDir), checked the same way. A prepared offline folder or a kept repair set carries the files in its
# own firmware\ folder, which is used when -FirmwareDir is not given. Nothing else uses the network.
#
# The setup window (tools\win\amdgpu_wddm_setup) drives this script with -Gui (docs/gui/interfaces-setup.md): the
# engine writes events (-EventsFile) and one terminal result bound to -InvocationId (-ResultFile), decides the action,
# asks the user nothing, never elevates itself and never restarts Windows. -Plan runs the checks and
# reports the decision, the restarts and the settings-impact plan, and changes nothing. Before the
# first restart it asks for, the whole package (and an offline firmware folder) is staged and checked in
# %ProgramData%\amdgpu-wddm\installer\packages\<version>, and RunOnce runs the continuation from there; when phase 2
# completes, that copy stays as the repair set. On the command line a restart starts by itself after a visible 15 s
# countdown (any key puts it off) and is a normal, planned restart (never a forced one).
#
# Nothing in this engine asks the user for a permission: running it IS the consent for the test
# mode the driver needs and for the BitLocker pause that the boot-option change needs (Get-BitLockerPlan). The
# switches that used to carry those answers, -AcceptTestSigning and -BitLocker, are still accepted so that every
# script that passes them keeps running. A preflight check that fails still refuses the install: a machine this
# driver must not change is not a question.
[CmdletBinding()]
param(
    [switch]$DryRun,
    [switch]$Plan,                          # checks and the decision only; changes nothing (a dry run that stops early)
    [switch]$Gui,                           # driven by the setup window: no prompt, no elevation, no restart
    [string]$InvocationId,                  # the setup window's id of this run, echoed in every event and the result
    [string]$EventsFile,                    # events, one JSON object per line (appended)
    [string]$ResultFile,                    # the terminal result (written once, at the end)
    [string]$DeadlineUtc,                   # ISO 8601 UTC: stop at the first stop point after this time (interfaces-setup.md 10)
    [switch]$HoldWindow,                    # the RunOnce continuation: keep the console open at the end (no install.cmd pause)
    [switch]$Verify,
    # The installer's own RunOnce entry started this run at a logon, not a person. A verification runs its checks once
    # more before the verdict and records only a pass (BD-359, Get-VerifyOutcome). An installation replaces a driver of
    # another program only when it is the one from the start of the installation (Get-DriverOwnerCheck).
    [switch]$LogonContinuation,
    # The setup window: the driver package that the person saw on the plan screen (driver_owner of the decision event).
    [ValidatePattern('\A([0-9a-f]{64})?\z')][string]$SeenDriverOwner = '',
    [switch]$Force,                         # install even over a development-lab installation (not supported)
    [switch]$NoReboot,                      # never restart; tell the tester to do it
    [switch]$AcceptTestSigning,             # accepted and not needed any more: no test-signing question is asked
    # Accepted and not needed any more: BitLocker protection is suspended by itself for the restarts of the install.
    # 'HaveKey' still means "do not touch protection, the recovery key is at hand" (Get-BitLockerPlan).
    [ValidateSet('', 'HaveKey', 'Suspend')][string]$BitLocker = '',
    [ValidateRange(1000, 2000)][int]$DpmMaxMHz,  # absent = the default (registry-defaults.json) or the tester's own value
    [ValidateSet(0, 24, 40)][int]$CuMode = 0,  # 0 = not given: the release default of registry-defaults.json
    [string]$InstallRoot = (Join-Path $env:ProgramFiles 'amdgpu-wddm'),
    [switch]$NoControlApp,
    # The shortcuts of the control application. Both places are written by default. The two No
    # switches leave one out, and the two positive ones state the default explicitly, so a later run can put back a
    # shortcut that an earlier one left out (the state keeps the first answer, as it does for the Windows tuning).
    [switch]$NoStartMenuShortcut,
    [switch]$StartMenuShortcut,
    [switch]$NoDesktopShortcut,
    [switch]$DesktopShortcut,
    # The Nagi wallpaper, recorded for Nagi Control App, which sets it once for each person after
    # the install is verified. On by default; -NoWallpaper leaves it out and -Wallpaper states the default, as the
    # shortcut pairs do.
    [switch]$NoWallpaper,
    [switch]$Wallpaper,
    # The picture on the start screen, drawn by the driver itself. On by default; -NoBootLogo
    # writes Parameters\BootLogo = 0 and -BootLogo removes that value, which is the release default. Neither switch
    # keeps what the installed driver already has, so a reinstall or an upgrade keeps an earlier choice.
    [switch]$NoBootLogo,
    [switch]$BootLogo,
    [switch]$ApplySystemTuning,              # optional reversible Windows tuning; absent = keep Windows settings
    [switch]$SkipSystemTuning,               # explicitly clear an earlier opt-in when resuming
    [switch]$Repair,                        # install the same, already verified version again
    [string]$RollbackPackage,               # explicit schema 2 -> supported legacy package, current engine owns every phase
    [string]$FirmwareDir,                   # offline: the 9 firmware files (INSTALL.md, "GPU firmware") instead of a download
    [string[]]$Components,                  # unattended: exactly these optional components (ids of components.json)
    [switch]$NoComponents,                  # unattended: no optional component, and no question about one
    [string[]]$Models,                      # unattended: exactly these models (ids of components.json)
    [switch]$NoModels,                      # unattended: no model, and no question about one
    [string]$ComponentDir,                  # offline: the component and model files from that folder instead of a download
    [switch]$SkipEfiStage,                  # skip staging bc250-stage.efi even if the package carries one
    [switch]$EfiStage,                      # install and activate Nagi EFI + CKS (GPT NVMe, GPT USB, or clean MBR USB)
    [switch]$NoEfiStage,                    # do not install or activate Nagi EFI stage
    [string]$EfiStageDir,                   # local folder holding bc250-stage.efi, pk/kek/db/dbx.esl, {PolicyID}.cip
    [int]$EfiTargetDisk = -1,               # physical disk number for Nagi EFI ESP (-1 = booted OS disk)
    [switch]$EnableEfiStageBoot,            # explicit consent: Layer 2 boot activation (GPT NVRAM or clean MBR USB)
    [switch]$InstallCksPolicy,              # stage signed Custom Kernel Signers .cip policy on the ESP
    [switch]$EnrollSecureBootKeys,          # explicit consent: Layer 3 P6 Secure Boot key enrollment (db -> KEK -> PK)
    [string]$EfiKeysDir,                    # folder holding signed db.auth, KEK.auth, PK.auth for Layer 3
    [switch]$DisableCoreUnlock,             # EFI stage option: unlock=0
    [switch]$DisablePreOsTpm,               # EFI stage option: tpm=0
    [switch]$DisableIommu,                  # EFI stage option: iommu=0
    [ValidateSet('', 'audit', 'enforce', 'off')][string]$EfiSbMode = '',
    [ValidateSet('', '0', '1', 'off')][string]$EfiSbWindows = '',
    [switch]$DryRunIgnoreBoard             # host test only, honoured with -DryRun: walk all phases on a PC without a BC-250
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$package = Split-Path -Parent $here
. (Join-Path $here 'common.ps1')
. (Join-Path $here 'deferred-driver.ps1')
. (Join-Path $here 'dwm-session.ps1')
. (Join-Path $here 'engine.ps1')
. (Join-Path $here 'release-witness.ps1')
# The readers of the KMD's start and stop records, and the automatic diagnostics of a start that did not pass.
. (Join-Path $here 'start-confirm-core.ps1')
. (Join-Path $here 'compositor-cause.ps1')
. (Join-Path $here 'diagnostics.ps1')
. (Join-Path $here 'compatibility.ps1')
. (Join-Path $here 'mft-h264.ps1')
. (Join-Path $here 'system-tuning.ps1')
. (Join-Path $here 'nagi-update.ps1')
. (Join-Path $here 'mesa-temp-cleanup.ps1')
. (Join-Path $here 'components.ps1')
. (Join-Path $here 'state-lifecycle.ps1')
. (Join-Path $here 'state-reader.ps1')
. (Join-Path $here 'legacy-rollback.ps1')
. (Join-Path $here 'app-profiles.ps1')
. (Join-Path $here 'rocm-venvs.ps1')
. (Join-Path $here 'efi-stage.ps1')
. (Join-Path $here 'tpm-servicer.ps1')

$script:TargetFamilyId = 'cyan-skillfish'
$script:TargetInfName  = 'bc250kmd.inf'
$script:TargetCatName  = 'bc250kmd.cat'

function Get-TargetInfPath([string]$Root) {
    $name = if ($script:TargetInfName) { $script:TargetInfName } else { 'bc250kmd.inf' }
    return (Join-Path $Root ("payload\kmd\$name"))
}

function Get-TargetFirmware($Firmware) {
    if (-not $Firmware) { return $null }
    $fid = if ($script:TargetFamilyId) { $script:TargetFamilyId } else { 'cyan-skillfish' }
    return (Get-FamilyFirmware -Firmware $Firmware -FamilyId $fid)
}
$enginePackage=$package
$engineHere=$here
$legacyRollback=[bool]$RollbackPackage
if($legacyRollback) {
    $RollbackPackage=$ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($RollbackPackage)
    $PSBoundParameters['RollbackPackage']=$RollbackPackage
    $package=$RollbackPackage
    $here=Join-Path $package 'installer'
    if($Verify -or $Repair -or $PSBoundParameters.ContainsKey('DpmMaxMHz') -or $CuMode) {
        throw 'rollback preserves the captured settings; tuning and repair are separate operations'
    }
}
if ($Plan) { $DryRun = [Management.Automation.SwitchParameter]$true }
$script:DryRunMode = [bool]$DryRun
# Host tests only: a dry run can read its installer state from a test folder (an upgrade over a given state).
if ($DryRun -and $env:AMDGPU_WDDM_TEST_STATE_DIR) {
    $script:StateDir = $env:AMDGPU_WDDM_TEST_STATE_DIR
    $script:StatePath = Join-Path $script:StateDir 'state.json'
}
$script:InPhase2 = $false
# Any step that throws ends here: the step, the reason, and the re-run hint. Phase 2 is idempotent, so a re-run with
# the same package skips what is in place and finishes.
trap {
    Write-StepFailure $_
    if ($script:InPhase2 -and $state -and -not $script:DryRunMode) { try { Save-Phase 'install-incomplete' } catch { } }
    Exit-Engine -Code 6 -Outcome 'failed' -MessageId 'result.step-failed' -Detail ([string]$_.Exception.Message) -Step $script:CurrentStep
}

# ---- 64-bit, elevated ------------------------------------------------------------------------------------------
if ([Environment]::Is64BitOperatingSystem -and -not [Environment]::Is64BitProcess) {
    $ps = Join-Path $env:windir 'sysnative\WindowsPowerShell\v1.0\powershell.exe'
    & $ps -NoProfile -ExecutionPolicy Bypass -File $MyInvocation.MyCommand.Path @PSBoundParameters
    exit $LASTEXITCODE
}
Initialize-Engine -Gui ([bool]$Gui) -InvocationId $InvocationId -EventsFile $EventsFile -ResultFile $ResultFile -DeadlineUtc $DeadlineUtc -Mode $(if ($Plan) { 'plan' } elseif ($Verify) { 'verify' } elseif ($DryRun) { 'dry-run' } else { 'run' })
# A relative -FirmwareDir means the folder the tester started from; the elevated copy starts in System32.
if ($FirmwareDir) {
    $FirmwareDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($FirmwareDir)
    $PSBoundParameters['FirmwareDir'] = $FirmwareDir
}
if ($ComponentDir) {
    $ComponentDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($ComponentDir)
    $PSBoundParameters['ComponentDir'] = $ComponentDir
}
if ($EfiStageDir) {
    $EfiStageDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($EfiStageDir)
    $PSBoundParameters['EfiStageDir'] = $EfiStageDir
}
if ($EfiKeysDir) {
    $EfiKeysDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($EfiKeysDir)
    $PSBoundParameters['EfiKeysDir'] = $EfiKeysDir
}
$script:HoldWindow = [bool]$HoldWindow
# A setup-window run that may change the system needs its kill-on-close job (interfaces-setup.md section 10): without
# it nothing bounds the processes it starts, so it refuses before anything else. A plan, a dry run and verify change
# nothing that needs it.
if ($script:GuiMode -and -not $DryRun -and -not $Verify -and $script:EngineJob -ne 'kill-on-close') {
    Write-EngineEvent 'start' ([ordered]@{ mode = $script:EngineMode; gui = $true; dry_run = $false; package = $package; contract = $script:EngineContract; phase = $null; deadline_utc = $script:EngineDeadlineText; job = $script:EngineJob })
    Write-Host "No job object for the installer's child processes ($($script:EngineJob)). Nothing was changed." -ForegroundColor Red
    Exit-Engine -Code 2 -Outcome 'refused' -MessageId 'result.preflight-error' -Detail "the engine cannot contain its child processes ($($script:EngineJob)); a changing run refuses before any change"
}
if (-not $DryRun -and -not (Test-IsAdmin)) {
    # The setup window runs elevated and starts the engine from there; it never hands a run to another window.
    if ($script:GuiMode) { Exit-Engine -Code 2 -Outcome 'refused' -MessageId 'result.needs-admin' -Detail 'the engine runs without administrator rights' }
    Invoke-SelfElevation -ScriptPath $MyInvocation.MyCommand.Path -Bound $PSBoundParameters
}
if (-not $DryRun) {
    [void][IO.Directory]::CreateDirectory($script:StateDir)
    Set-StateDirAccess
    $script:LogPath = Join-Path $script:StateDir ('install-' + [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssZ') + '.log')
    if (-not (Enter-EngineLock)) {
        Write-Host 'Another run of the installer is changing this computer now. Wait until it ends, then run install.cmd again.' -ForegroundColor Yellow
        Exit-Engine -Code 9 -Outcome 'refused' -MessageId 'result.busy' -Detail "$($script:StateDir)\engine.lock is held by another process"
    }
}

Write-Host "amdgpu-wddm tester installer$(if ($Plan) { ' - PLAN, nothing will be changed' } elseif ($DryRun) { ' - DRY RUN, nothing will be changed' })" -ForegroundColor White
Write-Info "package: $package"
$early = Read-InstallState
# Classify EFI recovery before setup changes the phase
# Keep the decision for this run. The next state write must preserve any conflict,
# even if setup or verification has already advanced the driver phase.
$efiRecovery = Get-EfiRecoveryState -State $early
if (-not $efiRecovery.Valid) {
    Set-StateValue $early 'efi_recovery_inconsistent' $true
}
# End of EFI classification
if ($early -and $early.install_root) { $InstallRoot = $early.install_root }
Write-Info "install root: $InstallRoot"
$script:EnginePhaseBefore = $(if ($early) { [string]$early.phase } else { $null })
Write-EngineEvent 'start' ([ordered]@{ mode = $script:EngineMode; gui = [bool]$Gui; dry_run = [bool]$DryRun; package = $package; contract = $script:EngineContract; phase = $script:EnginePhaseBefore; deadline_utc = $script:EngineDeadlineText; job = $script:EngineJob })
Start-EngineTestChild
# A stage of the run, for the log, the console and the setup window's progress list. In a run that changes nothing
# (plan, dry run, verify) a stage boundary is a stop point while Cancel is offered, so a dry run stops where a real
# install would and nowhere it said Cancel cannot work; in a real install the deadline is only announced here and acted
# on at the next stop point.
function Enter-Stage([string]$Id, [string]$Text) {
    Invoke-StageStop "stage:$Id" ($script:DryRunMode -or $script:EngineMode -eq 'verify')
    Write-Step $Text
    Write-EngineEvent 'stage' ([ordered]@{ id = $Id; text = $Text })
}
$script:OnChange = { param($d) Write-EngineEvent 'step' ([ordered]@{ description = $d; dry_run = [bool]$script:DryRunMode }) }

# ---- preflight -----------------------------------------------------------------------------------------------
# Every check runs, in a dry run too. Severity: fail stops the install, warn needs attention, ok is fine.
function Invoke-Preflight {
    $checks = New-Object System.Collections.ArrayList
    # Each check has a stable id for the setup window (docs/gui/interfaces-setup.md): <area>.<finding>. The detail is
    # technical and goes to the console and the log only.
    function Add-Check([string]$Name, [string]$Severity, [string]$Detail, [string]$Id) { [void]$checks.Add([pscustomobject]@{ check = $Name; result = $Severity; detail = $Detail; id = $Id }) }

    $integrity = Test-PackageManifest -PackageRoot $package
    if ($integrity.ok) { Add-Check 'package integrity' 'ok' $integrity.detail 'package.ok' } else { Add-Check 'package integrity' 'fail' $integrity.detail 'package.damaged' }
    $script:Manifest = $integrity.manifest

    if (Test-IsAdmin) { Add-Check 'administrator' 'ok' 'elevated' 'admin.ok' }
    elseif ($DryRun) { Add-Check 'administrator' 'warn' 'not elevated: Secure Boot, BitLocker and boot options read as unknown in this dry run' 'admin.dry-run' }
    else { Add-Check 'administrator' 'fail' 'not elevated' 'admin.missing' }

    $os = Get-CimInstance Win32_OperatingSystem
    # The Windows support policy (n-2; an older Windows 11 gets a line, not a refusal).
    # Get-WindowsSupportFindings in common.ps1 decides; the ids below are the whole set it can return.
    $win = Get-WindowsSupportState -Os $os
    foreach ($f in @($win.findings)) {
        switch ($f.id) {
            'windows.not-x64' { Add-Check 'Windows' 'fail' $f.detail 'windows.not-x64' }
            'windows.too-old' { Add-Check 'Windows' 'fail' $f.detail 'windows.too-old' }
            'windows.below-supported' { Add-Check 'Windows' 'warn' $f.detail 'windows.below-supported' }
            'windows.insider' { Add-Check 'Windows channel' 'warn' $f.detail 'windows.insider' }
            # An id this list does not know keeps its own severity: a finding that refuses the install must never
            # read as a passed check because the list above was not extended with it.
            default {
                if ([string]$f.severity -eq 'fail') { Add-Check 'Windows' 'fail' "$($f.detail) ($($f.id))" $f.id }
                elseif ([string]$f.severity -eq 'warn') { Add-Check 'Windows' 'warn' "$($f.detail) ($($f.id))" $f.id }
                else { Add-Check 'Windows' 'ok' $f.detail 'windows.ok' }
            }
        }
    }

    $dev = @(Get-Bc250Device)
    try { $board = @(Get-CimInstance Win32_BaseBoard -ErrorAction Stop) } catch { $board = @() }
    try { $bios = @(Get-CimInstance Win32_BIOS -ErrorAction Stop) } catch { $bios = @() }
    $script:EfiBoardDecision = Get-EfiBoardDecision -Devices $dev -Board $board -Bios $bios
    $boardText = if ($board.Count -eq 1 -and $board[0] -and $board[0].PSObject.Properties['Manufacturer'] -and
        $board[0].PSObject.Properties['Product']) { "$($board[0].Manufacturer) $($board[0].Product)".Trim() } else { 'unknown board' }
    $script:BoardFeaturesAllowed = $false
    if ($dev.Count -eq 0 -and $DryRun -and $DryRunIgnoreBoard) {
        $script:BoardFeaturesAllowed = $true
        Add-Check 'BC-250 GPU' 'warn' "no device $($script:HardwareIdPrefix) ($boardText); -DryRunIgnoreBoard: the dry run continues to show every phase" 'gpu.ignored'
    }
    elseif ($dev.Count -eq 0) { Add-Check 'BC-250 GPU' 'fail' "no device $($script:HardwareIdPrefix) (supported: $($script:HardwareIdPrefixes -join ', ')) on this computer ($boardText)." 'gpu.missing' }
    elseif ($dev.Count -gt 1) { Add-Check 'BC-250 GPU' 'fail' "$($dev.Count) matching devices; exactly one is supported" 'gpu.several' }
    else {
        $script:Device = $dev[0]
        $script:BoardFeaturesAllowed = [bool](Test-Bc250BoardIdentity -Board $board -Bios $bios -DeviceId ([string]$dev[0].DeviceID))
        $svc = Get-DeviceServiceName -InstanceId $dev[0].DeviceID
        $script:DeviceService = $svc
        Add-Check 'BC-250 GPU' 'ok' "found ($boardText), current driver service: $(if ($svc) { $svc } else { 'none' })" 'gpu.ok'
        $script:DriverOwner = Read-DeviceDriverOwner -InstanceId $dev[0].DeviceID
    }
    # A family can restrict the functions of a confirmed board. Only a dry run can simulate a missing device.
    $script:BoardFunctions = @()
    if ($script:BoardFeaturesAllowed) {
        $id = if ($dev.Count -eq 1) { [string]$dev[0].DeviceID } else { $script:HardwareIdPrefix }
        $script:BoardFunctions = @((Get-DriverFamilyEntryForDeviceId -DeviceId $id).functions)
    }
    $script:TargetFamilyId = 'cyan-skillfish'
    $script:TargetInfName  = 'bc250kmd.inf'
    $script:TargetCatName  = 'bc250kmd.cat'
    $targetDevId = if ($dev.Count -eq 1) { [string]$dev[0].DeviceID } else { $script:HardwareIdPrefix }
    $targetFam = Get-DriverFamilyInfForDeviceId -DeviceId $targetDevId
    if ($targetFam) {
        $script:TargetFamilyId = [string]$targetFam.family_id
        $script:TargetInfName  = [string]$targetFam.inf_name
        $script:TargetCatName  = [string]$targetFam.cat_name
    } elseif ($dev.Count -eq 1) {
        Add-Check 'BC-250 GPU' 'fail' "detected device '$targetDevId' does not map to a release driver family" 'gpu.family-unknown'
    }

    # The detail names the source that decided; a firmware without Secure Boot reads "off (not built into the firmware)".
    $sbRead = Read-SecureBootState
    $sb = $sbRead.state
    $script:SecureBoot = $sb
    # With Secure Boot on, Windows ignores test signing; a signed custom kernel signers policy is the other route
    # (Read-KernelTrustRoute, INSTALL.md section Secure Boot).
    $script:KernelTrust = Read-KernelTrustRoute -SecureBoot $sb
    if ($script:KernelTrust.route -eq 'custom-kernel-signers') { Add-Check 'Secure Boot' 'ok' "$($sbRead.detail); $($script:KernelTrust.detail)" 'secureboot.kernel-signers' }
    elseif ($sb -eq 'on') { Add-Check 'Secure Boot' 'fail' "$($sbRead.detail): test signing cannot be enabled, and $($script:KernelTrust.detail -replace '^Secure Boot on; ', ''). Turn Secure Boot off in the BIOS setup first, or activate a custom kernel signers policy (see INSTALL.md, section Secure Boot)." 'secureboot.on' }
    elseif ($sb -eq 'unknown') { Add-Check 'Secure Boot' 'warn' "state unknown: $($sbRead.detail)" 'secureboot.unknown' }
    else { Add-Check 'Secure Boot' 'ok' $sbRead.detail 'secureboot.off' }

    $tsActive = Get-TestSigningActive
    $tsNext = Get-TestSigningConfigured
    $script:TestSigningActive = $tsActive
    $script:TestSigningConfigured = $tsNext
    $tsText = "active in this boot: $tsActive; explicit setting on this boot entry: $(if ($null -eq $tsNext) { 'unknown' } else { $tsNext })"
    if ($script:KernelTrust.route -eq 'custom-kernel-signers') { Add-Check 'test signing' 'ok' "not needed on the custom kernel signers route; $tsText" 'testsigning.not-needed' }
    else { Add-Check 'test signing' 'ok' $tsText $(if ($tsActive) { 'testsigning.active' } else { 'testsigning.inactive' }) }

    $bl = Get-BitLockerState
    $script:BitLockerState = $bl
    if ($bl -eq 'on') { Add-Check 'BitLocker' 'warn' "protection on for $($env:SystemDrive): the installer suspends it for the restarts of this installation before it changes the boot options, so Windows does not ask for the recovery key (Get-BitLockerPlan)" 'bitlocker.on' }
    elseif ($bl -eq 'unknown') { Add-Check 'BitLocker' 'warn' 'state unknown: the installation goes on; keep the recovery key at hand in case Windows asks for it after a restart' 'bitlocker.unknown' }
    else { Add-Check 'BitLocker' 'ok' $bl 'bitlocker.ok' }

    $hvci = Get-MemoryIntegrityState
    if ($hvci -eq 'on') { Add-Check 'Memory integrity' 'warn' 'on: if the driver does not start, turn off Core isolation > Memory integrity (see INSTALL.md)' 'hvci.on' }
    else { Add-Check 'Memory integrity' 'ok' $hvci 'hvci.off' }

    # Smart App Control on: Windows blocks the test-signed setup exe and our user-mode driver DLLs in every process,
    # DWM included (Code Integrity 3033/3077, measured on 26100; BD-192), and evaluation can turn into on by itself.
    # For both the installer turns it off before its first program runs (Invoke-SmartAppControlOff below): the plan
    # states it as information, and Install is the consent. A change that does not hold refuses the run, as this
    # check did before (smartappcontrol.not-off).
    $sac = Read-SmartAppControlState
    $script:SacState = $sac.state
    if ($sac.state -eq 'on') { Add-Check 'Smart App Control' 'ok' "$($sac.detail): the installer turns it off before its first program runs. $($script:SacTurnOffText)" 'smartappcontrol.on' }
    elseif ($sac.state -eq 'evaluation') { Add-Check 'Smart App Control' 'ok' "$($sac.detail): the installer turns it off before its first program runs, so Windows cannot turn it on later. $($script:SacTurnOffText)" 'smartappcontrol.evaluation' }
    elseif ($sac.state -eq 'unknown') { Add-Check 'Smart App Control' 'warn' "state unknown: $($sac.detail). If Windows blocks the setup or the driver, $($script:SacSteps)." 'smartappcontrol.unknown' }
    else { Add-Check 'Smart App Control' 'ok' $sac.detail 'smartappcontrol.off' }

    # No check of the Microsoft Visual C++ runtime: the driver set does not need it (BD-389). The llama.cpp extra needs
    # it, so the extras stage reads it for a chosen extra (components.ps1, the prerequisite table).
    $drive = Get-CimInstance Win32_LogicalDisk -Filter "DeviceID='$($env:SystemDrive)'"
    $freeGb = [math]::Round($drive.FreeSpace / 1GB, 1)
    if ($freeGb -lt 2) { Add-Check 'free space' 'fail' "$freeGb GB free on $($env:SystemDrive); 2 GB needed" 'space.low' } else { Add-Check 'free space' 'ok' "$freeGb GB free on $($env:SystemDrive)" 'space.ok' }

    $fw = if ($script:Manifest) { Get-TargetFirmware $script:Manifest.firmware } else { $null }
    if (-not $fw) { Add-Check 'GPU firmware' 'fail' 'manifest.json has no firmware list' 'firmware.no-list' }
    elseif ($FirmwareDir) {
        $bad = Test-FirmwareFolder $fw $FirmwareDir
        if ($bad.Count) { Add-Check 'GPU firmware' 'fail' "-FirmwareDir $FirmwareDir`: $($bad -join '; '). Get the files from the addresses in INSTALL.md, section 'GPU firmware'." 'firmware.folder-bad' }
        else { Add-Check 'GPU firmware' 'ok' "$(@($fw.files).Count) files in $FirmwareDir match the pinned SHA256" 'firmware.folder-ok' }
    } else {
        $h = Test-FirmwareHosts -Firmware $fw
        if ($h.ok.Count) { Add-Check 'GPU firmware' 'ok' ("download from linux-firmware $($fw.commit): $($h.ok -join ', ') reachable" + $(if ($h.bad.Count) { "; not reachable: $($h.bad -join '; ')" } else { '' })) 'firmware.download-ok' }
        else { Add-Check 'GPU firmware' 'fail' "no download host answers ($($h.bad -join '; ')). The installer downloads the GPU firmware: connect this computer to the internet, or download the $(@($fw.files).Count) files on another computer (INSTALL.md, section 'GPU firmware') and run install.cmd -FirmwareDir <folder>." 'firmware.unreachable' }
    }

    $lab = @(Get-LabInstallPaths)
    if ($lab.Count) {
        if ($Force) { Add-Check 'existing installation' 'warn' "a development-lab installation ($($lab -join ', ')) is present; -Force given" 'lab-install.forced' }
        else { Add-Check 'existing installation' 'fail' "a development-lab installation ($($lab -join ', ')) is present. The release installer does not change a lab machine." 'lab-install.present' }
    }
    $st = $early
    if ($st) { Add-Check 'installer state' 'ok' "phase $($st.phase) since $($st.updated_utc)" 'state.ok' }
    elseif ($script:DriverOwner -and $script:DriverOwner.state -eq 'ours') { Add-Check 'existing installation' 'warn' 'bc250kmd is already installed without installer state; setup adopts it and rebuilds installer records' 'existing.no-state' }

    # Whose driver package the card uses now (driver-owner.ps1). The service name does not tell it. A rollback has a rule
    # of its own (Get-LegacyRollbackOwnerRefusal).
    $ownerCheck = ''
    if ($script:DriverOwner -and -not $legacyRollback) {
        # The last answer of a person counts: the plan screen of this run, else the start before the restart.
        $accepted = $SeenDriverOwner
        if (-not $accepted -and $st -and $st.PSObject.Properties['accepted_driver_owner']) { $accepted = [string]$st.accepted_driver_owner }
        $ownerCheck = Get-DriverOwnerCheck -Owner $script:DriverOwner -Answered ([bool]($LogonContinuation -or $SeenDriverOwner)) -AcceptedKey $accepted
        # One literal id per outcome, as for the rank below.
        if ($ownerCheck -eq 'pass') { Add-Check 'driver in use' 'ok' $script:DriverOwner.detail 'driver-owner.ok' }
        elseif ($ownerCheck -eq 'foreign') { Add-Check 'driver in use' 'warn' "$($script:DriverOwner.detail). Setup replaces it with this package" 'driver-owner.foreign' }
        elseif ($ownerCheck -eq 'changed') { Add-Check 'driver in use' 'fail' "$($script:DriverOwner.detail). Setup cannot confirm that it is the driver from the start of this installation. Start setup again to replace it" 'driver-owner.changed' }
        else { Add-Check 'driver in use' 'fail' $script:DriverOwner.detail 'driver-owner.unknown' }
    }

    # BD-227: an install that stages a driver set needs Windows to move the GPU to it at the restart. -Force does not
    # pass this check: the state handoff would leave the GPU on a KMD that does not start. When it is not known whose
    # package the GPU uses, the check above refuses already, and a second refusal would name another remedy.
    $rank = $(if ($ownerCheck -eq 'unknown') { $null } else { Test-DriverSetRank -InstallState $st })
    # One literal id per outcome: the setup window's contract test reads them from this file.
    if ($rank) {
        if ($rank.ok) { Add-Check 'driver package rank' 'ok' $rank.detail 'driver-rank.ok' }
        elseif ($rank.id -eq 'not-above') { Add-Check 'driver package rank' 'fail' $rank.detail 'driver-rank.not-above' }
        elseif ($rank.id -eq 'third-party-blocks') { Add-Check 'driver package rank' 'fail' $rank.detail 'driver-rank.third-party-blocks' }
        elseif ($rank.id -eq 'third-party-unreadable') { Add-Check 'driver package rank' 'fail' $rank.detail 'driver-rank.third-party-unreadable' }
        else { Add-Check 'driver package rank' 'fail' $rank.detail 'driver-rank.unreadable' }
    }

    return $checks
}

# BD-227: the rank decision (deferred-driver.ps1) for a run that stages this package's driver set, else $null: no
# device, a rollback (it removes the other driver ranks itself while the device stays disabled), an action that does
# not install, or a driver set that is staged already (the binding check after the restart owns it).
function Test-DriverSetRank($InstallState) {
    if ($legacyRollback -or -not $script:Device -or $action.action -notin @('install', 'upgrade', 'repair', 'resume')) { return $null }
    $inf = Get-TargetInfPath $package
    if (-not (Test-Path -LiteralPath $inf -PathType Leaf)) { return $null }
    $sha = Get-Sha256 $inf
    $receipt = $null
    if ($InstallState -and $InstallState.PSObject.Properties['driver_set']) { $receipt = $InstallState.driver_set }
    if ((Get-DriverSetAction $receipt $sha ([string](Get-BootIdentity).boot_id)) -ne 'stage') { return $null }
    return (Get-DriverSetRankDecision -StagedInfText ([IO.File]::ReadAllText($inf)) -StagedInfSha $sha `
        -Bound (Read-DriverSetBinding -InstanceId $script:Device.DeviceID))
}

# RunOnce runs the continuation at the next logon (GUI plan A1): the installer of the staged closure ('continue') or
# the installed verify.cmd ('verify'); a run of the setup window continues in the closure's setup window. The program
# and each argument are quoted on their own (Format-CommandLine).
$script:Closure = $null
$script:Continuation = $null
function Set-ResumeAtLogon([ValidateSet('continue', 'verify')][string]$Kind) {
    $c = Get-ContinuationCommand -Kind $Kind -Closure $script:Closure -InstallRoot $InstallRoot -Gui ([bool]$script:GuiMode) -LegacyInstallRoot $legacyRollback
    if($legacyRollback -and $Kind -eq 'continue') {
        if(-not $script:BridgeClosure){throw 'rollback continuation has no retained current engine'}
        $c=Get-ContinuationCommand -Kind 'continue' -Closure $script:BridgeClosure -InstallRoot $InstallRoot -Gui $false
        $c.arguments=@($c.arguments)+@('-RollbackPackage',$script:Closure)
    }
    $command = Format-CommandLine $c.exe $c.arguments
    $script:Continuation = [ordered]@{ kind = $Kind; exe = $c.exe; arguments = @($c.arguments); command = $command; closure = $script:Closure }
    Invoke-Change "RunOnce entry '$($script:RunOnceName)' -> $command (runs at the next logon)" {
        Initialize-RegistryKey $script:RunOnceKey
        Set-ItemProperty -LiteralPath $script:RunOnceKey -Name $script:RunOnceName -Value $command
    } | Out-Null
}
# The whole package, and the firmware folder of an offline install, staged and checked in the closure before the first
# restart this install asks for (common.ps1, Save-ContinuationClosure). Once per run; a run that starts from its closure
# only checks it. From then on an offline install reads its firmware from the closure, also after the restart.
function Initialize-Closure {
    if ($script:Closure) { return }
    if($legacyRollback) {
        $engineIntegrity=Test-PackageManifest -PackageRoot $enginePackage
        if(-not $engineIntegrity.ok){throw "rollback engine package: $($engineIntegrity.detail)"}
        $script:BridgeClosure=Get-ClosureDir $engineIntegrity.manifest.version
        if(Test-SamePath $script:BridgeClosure (Get-ClosureDir $packageVersion)){throw 'rollback target must differ from current engine package'}
        Invoke-Change 'retain the complete current engine and SYSTEM worker for the rollback continuation' {
            [void](Save-ContinuationClosure -PackageRoot $enginePackage -Manifest $engineIntegrity.manifest -Destination $script:BridgeClosure)
        } | Out-Null
    }
    $script:Closure = Get-ClosureDir $packageVersion
    if (Test-SamePath $package $script:Closure) { Write-Info "this run starts from its continuation closure $($script:Closure)" }
    Invoke-Change "stage the continuation closure: every file of this package and $(if ($FirmwareDir) { "the firmware folder $FirmwareDir" } else { 'no firmware folder (downloaded in phase 2)' }) into $($script:Closure), each SHA256 checked there" {
        [void](Save-ContinuationClosure -PackageRoot $package -Manifest $script:Manifest -FirmwareDir $FirmwareDir -Destination $script:Closure -FamilyId $script:TargetFamilyId)
    } | Out-Null
    if ($FirmwareDir -and -not $script:DryRunMode) {
        $script:FirmwareDir = Join-Path $script:Closure 'firmware'
        $installInputs.firmware_dir = $script:FirmwareDir
        Set-StateValue $state 'firmware_source_dir' $script:FirmwareDir
        Save-InstallState $state
    }
    Invoke-CancelPoint 'after-staging'
}

# What this run does with what is installed (Get-InstallAction): the package's version against the installed one.
$packageVersion = $null
try { $packageVersion = [string](Get-Content -LiteralPath (Join-Path $package 'manifest.json') -Raw | ConvertFrom-Json).version } catch { }
$installedVersion = $null
if ($early -and $early.package_version) { $installedVersion = [string]$early.package_version }
if (-not $installedVersion -and -not ($DryRun -and $env:AMDGPU_WDDM_TEST_STATE_DIR)) {
    $installedVersion = (Get-ItemProperty -LiteralPath "$($script:SoftwareKey)\Release" -Name Version -ErrorAction SilentlyContinue).Version
}
$action = Get-InstallAction -State $early -PackageVersion $packageVersion -InstalledVersion $installedVersion -Repair $Repair
if($legacyRollback) {
    $action=[ordered]@{action=$(if($early.legacy_rollback -and $early.package_version -eq $packageVersion){'resume'}else{'upgrade'});
        message='Explicit legacy rollback: device stays disabled until the current state has been restored'}
}
if ($Verify) { $action = [ordered]@{ action = 'verify'; message = $null } }
if ($early) { Write-Info "installed: $(if ($installedVersion) { $installedVersion } else { 'unknown version' }), phase $($early.phase); package: $packageVersion; action: $($action.action)" }
$script:EngineAction = $action.action
$script:EnginePackageVersion = $packageVersion
# A boundary advances only in a new boot (GUI plan A2, common.ps1 Get-PendingRestart), for the run that continues
# after the test-signing or the driver package's restart and for every verification: a pending phase (test signing set, driver package
# waiting, installation complete) needs positive evidence that Windows restarted since it was saved. A same or unknown
# boot keeps the pending phase, changes nothing and ends with exit 7. The continuation after the test-signing restart
# is a run of the same package at testsigning-pending; another package at that phase takes the installation over
# (Set-InstallPackage below) and stops for the same restart itself.
$continuesTestSigning = ($action.action -eq 'install') -and $early -and ([string]$early.phase -in @('testsigning-pending', 'efi-cks-pending', 'efi-revert-pending')) -and ([string]$early.package_version -eq $packageVersion) -and -not ([string]$early.phase -eq 'efi-cks-pending' -and [bool]$NoEfiStage)
if ($early -and ($action.action -eq 'resume' -or $continuesTestSigning -or ($action.action -eq 'verify' -and -not ($DryRun -and -not $Verify)))) {
    $pendingPhase = [string]$early.phase
    $why = Get-PendingRestart $early (Get-BootIdentity)
    if ($why) {
        if ($why -eq 'saved-unknown' -and -not $script:DryRunMode -and $null -ne (Get-BootIdentity).boot_id) {
            # A state saved by an engine that did not record the boot: this boot becomes the boundary, so the next start
            # passes it. One restart more at worst, never a skipped one.
            Set-StateValue $early 'restart_boot_id' (Get-BootIdentity).boot_id
            Save-InstallState $early
        }
        $reason = switch ($pendingPhase) { 'efi-cks-pending' { 'restart.efi-cks' } 'efi-revert-pending' { 'restart.efi-revert' } 'testsigning-pending' { 'restart.test-signing' } 'driver-pending-restart' { 'restart.driver-package' } default { 'restart.complete' } }
        $text = switch ($why) { 'same-boot' { 'this is still the boot in which it was asked for' } 'saved-unknown' { 'the state does not say in which boot it was asked for' } default { 'the current boot cannot be identified' } }
        Write-Host "The restart that the installation waits for ($pendingPhase) has not been confirmed: $text. Restart the computer; the installer continues after you log on again." -ForegroundColor Yellow
        $script:EngineRestart = [ordered]@{ required = $true; reason_id = $reason; still_pending = $true; continuation = $null }
        Exit-Engine -Code 7 -Outcome 'restart-required' -MessageId $(if ($pendingPhase -eq 'installed') { 'result.verify-before-restart' } else { 'result.restart-still-pending' }) -Detail "phase $pendingPhase, restart not confirmed: $why"
    }
    # Verify checks a finished installation only: after the restart, an unfinished one continues with install, never
    # by a verification that would overwrite its phase.
    if ($action.action -eq 'verify' -and $pendingPhase -in @('new', 'recovered-for-uninstall', 'efi-cks-pending', 'efi-revert-pending', 'testsigning-pending', 'testsigning-active', 'files-copied', 'driver-pending-restart', 'driver-installed', 'install-incomplete')) {
        Write-Host "The installation is not finished (phase $pendingPhase): run install.cmd to finish it, then verify." -ForegroundColor Yellow
        Exit-Engine -Code 2 -Outcome 'refused' -MessageId 'result.install-unfinished' -Detail "verify of an unfinished installation (phase $pendingPhase)"
    }
}
# The run after a restart that the installer asked for starts from RunOnce without arguments: it takes the first
# run's -FirmwareDir, driver settings and switches from the state (common.ps1, Get-InstallInputs). Driver settings
# given on the command line are written even over a tester's own value.
$installInputs = Get-InstallInputs $PSBoundParameters $early $packageVersion
if (@($installInputs.restored).Count) { Write-Info "from the first run of this install ($($early.phase)): $($installInputs.restored -join ' ')" }
# A prepared offline folder or a kept repair set carries the firmware in its own firmware\ folder.
if (-not $installInputs.firmware_dir) {
    $own = Get-PackageFirmwareDir $package
    if ($own) { $installInputs.firmware_dir = $own; Write-Info "firmware: the folder of this package, $own (no download)" }
}
$FirmwareDir = $installInputs.firmware_dir
# The optional components (components.ps1): this release's pinned list, and a prepared offline folder or a repair set
# that carries the files already.
$script:ComponentsManifest = $null
$script:ComponentProblems = @()
try {
    $script:ComponentsManifest = Read-ComponentsManifest $here
    if ($null -ne $script:ComponentsManifest) {
        $script:ComponentProblems = @(Test-ComponentsManifest $script:ComponentsManifest)
        if ($script:ComponentProblems.Count) { $script:ComponentsManifest = $null }
    }
} catch { $script:ComponentProblems = @("installer\components.json does not parse: $($_.Exception.Message)") }
$ComponentDir = $installInputs.component_dir
if (-not $ComponentDir) {
    $own = Get-PackageComponentDir $package
    if ($own) { $installInputs.component_dir = $own; $ComponentDir = $own; Write-Info "components: the folder of this package, $own (no download)" }
} else {
    # -ComponentDir may name a prepared folder, whose zips are in its own components\ subfolder, or a folder that
    # holds the zips themselves.
    $ComponentDir = Get-ComponentSourceDir $ComponentDir
    Write-Info "components: the folder $ComponentDir (no download for a file that is there)"
}
# The model files are not in the folder the component zips come from: a prepared folder keeps components\ and
# models\ side by side (prepare-offline.ps1). A folder given by hand may hold both together. Both spellings work.
$ModelDir = $null
if ($ComponentDir) { $ModelDir = Get-ModelSourceDir $ComponentDir }
if (-not $ModelDir) { $ModelDir = Get-PackageModelDir $package }
if ($ModelDir -and $ModelDir -ne $ComponentDir) { Write-Info "models: the folder $ModelDir (no download for a model that is there)" }
$commandLineParameters = $installInputs.parameters
$freshCommandLineParameters = @($PSBoundParameters.Keys | Where-Object {
    $_ -eq 'DpmMaxMHz' -or ($_ -eq 'CuMode' -and [int]$PSBoundParameters['CuMode'] -ne 0)
})
$freshRepair = $PSBoundParameters.ContainsKey('Repair') -and [bool]$PSBoundParameters['Repair']
$NoControlApp = [switch](@($installInputs.switches) -contains 'NoControlApp')
$NoReboot = [switch](@($installInputs.switches) -contains 'NoReboot')
$Force = [switch](@($installInputs.switches) -contains 'Force')
$Repair = [switch](@($installInputs.switches) -contains 'Repair')
$ApplySystemTuning = [switch](@($installInputs.switches) -contains 'ApplySystemTuning')
# The run after a restart keeps the shortcut answers of the first run, and a positive switch on this command line
# (-StartMenuShortcut, -DesktopShortcut) clears the saved negative one (Get-InstallInputs).
$NoStartMenuShortcut = [switch](@($installInputs.switches) -contains 'NoStartMenuShortcut')
$NoDesktopShortcut = [switch](@($installInputs.switches) -contains 'NoDesktopShortcut')
$NoWallpaper = [switch](@($installInputs.switches) -contains 'NoWallpaper')
$EfiStage = [switch](@($installInputs.switches) -contains 'EfiStage')
$NoEfiStage = [switch](@($installInputs.switches) -contains 'NoEfiStage')
if ($installInputs.efi_target_disk -ge 0) { $EfiTargetDisk = [int]$installInputs.efi_target_disk }
# The start-screen picture is the one answer of the three with a "nobody stated one" state of its own: the value it
# writes is absent by default, so a run that states nothing must leave the installed driver's value alone instead of
# writing the default over it. $null means nothing stated (Get-BootLogoPlan in common.ps1).
$bootLogoStated = $null
if (@($installInputs.switches) -contains 'NoBootLogo') { $bootLogoStated = $false }
elseif ([bool]$BootLogo) { $bootLogoStated = $true }
# BD-069: a repair that the tester asked for writes the release default again over a switch that the driver closed
# itself (the tester asked for the release as it ships). Only the -Repair switch asks for that. Every other install
# keeps the closure and reports it with its remedy, and so does the automatic 'repair' action of an unfinished or
# failed phase (Get-InstallAction): nobody asked for the closure to go, and what made the driver close it may still
# be there. The run after a restart gets -Repair back from the state, so a repair that waits for the driver package
# still reopens.
$script:ReopenClosures = [bool]$Repair

# Verification needs no preflight. It checks the installed release against one manifest, which also names it in the
# verify report: <install root>\manifest.json, read once (its bytes are hashed and parsed together), whatever package
# started the verification; the package's own manifest only when nothing is installed there.
if ($action.action -eq 'verify' -and -not ($DryRun -and -not $Verify)) {
    $script:VerifyManifestSource = 'install-root'
    $m = Join-Path $InstallRoot 'manifest.json'
    if (-not (Test-Path -LiteralPath $m)) { $m = Join-Path $package 'manifest.json'; $script:VerifyManifestSource = 'package' }
    $script:VerifyManifestSha256 = $null
    if (Test-Path -LiteralPath $m) {
        $bytes = [IO.File]::ReadAllBytes($m)
        $script:VerifyManifestSha256 = ([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($bytes)) -replace '-', '')
        $script:Manifest = (New-Object Text.UTF8Encoding $false).GetString($bytes).TrimStart([char]0xFEFF) | ConvertFrom-Json
    }
    Write-Info "verifies against $m ($($script:VerifyManifestSource)): $(if ($script:Manifest) { $script:Manifest.version } else { 'no manifest' })"
    $state = $early
    if (-not $state) { $state = [pscustomobject]@{ schema = 1; phase = 'unknown' } }
    $script:VerifyOnly = $true
} else {
Enter-Stage 'preflight' 'Preflight'
try { $checks = Invoke-Preflight }
catch {
    Write-Fail "preflight error: $($_.Exception.Message) $($_.InvocationInfo.PositionMessage)"
    Write-Host 'Preflight could not finish. Nothing was changed.' -ForegroundColor Red
    Exit-Engine -Code 2 -Outcome 'refused' -MessageId 'result.preflight-error' -Detail ([string]$_.Exception.Message)
}
foreach ($c in $checks) {
    $color = switch ($c.result) { 'ok' { 'Green' } 'warn' { 'Yellow' } default { 'Red' } }
    Write-Host ('   [{0,-4}] {1,-22} {2}' -f $c.result, $c.check, $c.detail) -ForegroundColor $color
    Write-Log ('   [{0}] {1}: {2}' -f $c.result, $c.check, $c.detail)
    Write-EngineEvent 'check' ([ordered]@{ id = $c.id; result = $c.result; name = $c.check; detail = $c.detail })
}
$failed = @($checks | Where-Object { $_.result -eq 'fail' })
if ($failed.Count) {
    $script:EngineFailedChecks = @($failed | ForEach-Object { $_.id })
    Write-Host ''
    Write-Host "Preflight refused the installation: $($failed.Count) check(s) failed. Nothing was changed." -ForegroundColor Red
    Exit-Engine -Code 2 -Outcome 'refused' -MessageId 'result.preflight-refused' -Detail (($failed | ForEach-Object { "$($_.check): $($_.detail)" }) -join ' | ')
}

$state = $early
if (-not $state) { $state = [pscustomobject]@{ schema = 1; phase = 'new'; created_utc = [DateTime]::UtcNow.ToString('o'); updated_utc = $null } }
}
function Save-Phase([string]$Phase) {
    Set-StateValue $state 'phase' $Phase
    # A pending phase records its boot: it advances only in another one (Get-PendingRestart).
    if ($Phase -in $script:PendingPhases) { Set-StateValue $state 'restart_boot_id' (Get-BootIdentity).boot_id }
    Set-StateValue $state 'updated_utc' ([DateTime]::UtcNow.ToString('o'))
    Save-InstallState $state
}
# A restart that this install needs. The boot it was asked in goes into the state first (a boundary advances only in
# a new boot). A setup-window run returns the restart to the window, which starts its countdown. The command line
# starts its own countdown and requests a normal, planned restart:
# programs may keep their unsaved work, and no restart is forced.
function Request-Restart([string]$Why, [string]$ReasonId) {
    $boot = (Get-BootIdentity).boot_id
    Set-StateValue $state 'restart_boot_id' $boot
    Save-InstallState $state
    $script:EngineRestart = [ordered]@{ required = $true; reason_id = $ReasonId; boot_id = $boot; started = $false; continuation = $script:Continuation }
    Write-EngineEvent 'restart-required' ([ordered]@{ reason_id = $ReasonId; continuation = $script:Continuation })
    Write-Host ''
    Write-Host "A restart is needed: $Why" -ForegroundColor White
    if ($script:GuiMode) { Write-Info 'the setup window offers the restart'; return }
    if ($script:DryRunMode -or $NoReboot) { Write-Info 'restart the computer yourself; the installer continues after you log on again'; return }
    # The restart starts by itself after a visible countdown: nothing waits for an answer here
    # either. A key press during the countdown puts the restart off, Enter starts it at once.
    $go = (Wait-RestartCountdown -Seconds $script:RestartCountdownSeconds) -eq 'now'
    if ($go) {
        $failure = Request-PlannedRestart
        if (-not $failure) { $script:EngineRestart['started'] = $true }   # the exit code says so (Get-EngineExitCode)
        if ($failure) { Write-Warn2 "Windows did not start the restart ($failure): restart the computer yourself; the installer continues after you log on again" }
    } else { Write-Info 'restart later; the installer continues after you log on again' }
}

# ---- automatic diagnostics of a start that did not pass -------------------------------------
# "The installer must collect the logs itself when the install does not pass": the readings verify has already taken
# decide it (diagnostics.ps1 Get-StartFailureDecision), and when they show a driver that did not start, ONE
# diagnostics file is written for this run, next to the installer's log. The engine names it in result.json, the
# setup window puts it into the support file, and the last console lines print its path.
# It never changes a verify result, a message id or an exit code. A collection that fails, in part or altogether,
# is a line inside the file and an [info] line here, and verify ends exactly as it did before.
# The KMD's StartRecord through the one reader of start-confirm-core.ps1: the registry, with no gate and without
# the driver, which is the point - a device at problem code 43 answers no escape.
function Read-VerifyStartRecord {
    try {
        $k = Open-DriverStateRecordView -Path $script:StartRecordKey -Cli (Join-Path $InstallRoot 'tools\bc250kmd_cli.exe')
        if (-not $k) { return $null }
        try { return Read-StartRecordFromKey $k } finally { $k.Dispose() }
    } catch { return [ordered]@{Result='unreadable';Detail=[string]$_.Exception.Message} }
}
function Invoke-VerifyDiagnostics {
    # $BootIdSource names where $BootId came from, so the file says whether this boot's number is the one the
    # driver writes (KUSER_SHARED_DATA) or the registry copy that can lag it (BD-130).
    param($DeviceState, $StartRecord, [AllowNull()]$BootUtc, [AllowNull()]$BootId, [string]$Context = 'verify', [scriptblock]$Info,
          [AllowNull()][string]$BootIdSource = (Get-StartRecordBootIdSource))
    $decision = $null
    try {
        # BD-389: the desktop compositor's events of this boot and the imports of the driver's files
        # (compositor-cause.ps1). A dry run reads nothing of this computer, and a reading that fails leaves the
        # decision as it was without it.
        $compositor = $null
        if (-not $script:DryRunMode) {
            try {
                $compositor = Read-CompositorStartCause -BootUtc $BootUtc -Record $StartRecord -ProblemCode $DeviceState.problem_code `
                    -InstanceId ([string]$DeviceState.instance_id) -DeviceName ([string]$DeviceState.name)
            } catch { Write-Log "   diagnostics: the compositor cause was not read, $($_.Exception.Message)" }
        }
        $decision = Get-StartFailureDecision -ProblemCode $DeviceState.problem_code -DevicePresent $DeviceState.present `
            -DeviceStatus ([string]$DeviceState.status) -Record $StartRecord -BootUtc $BootUtc `
            -HealthFlags $DeviceState.health_flags -HealthReadyMs $DeviceState.health_ready_ms -LastStage $DeviceState.last_stage `
            -Compositor $compositor
        Write-Log "   diagnostics: $($decision.summary)"
        if ($decision.advice) {
            Write-Log "   diagnostics advice: $($decision.advice)"
            if ($Info) { & $Info 'diagnostics' "what to do: $($decision.advice)" }
        }
        if (-not $decision.collect) { return }
        if ($script:DryRunMode) { Write-Log '   diagnostics: a dry run collects nothing'; return }
        $path = Join-Path $script:StateDir ('diagnostics-' + [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssZ') + '.txt')
        # BD-191: no -ParametersSubKey. The start and stop records come from the shared driver state, as verify and
        # start-confirm read them; the top-level Parameters copies are a release older than tester.31 and read as
        # this start when they are left after an upgrade.
        $r = Write-StartFailureDiagnostics -Path $path -Decision $decision -DeviceState $DeviceState -BootUtc $BootUtc -BootId $BootId `
            -BootIdSource $BootIdSource -Context $Context
        Write-Log "   diagnostics: written $($r.written), $($r.bytes) bytes in $($r.seconds) s, sections: $(@($r.sections) -join ' | ')"
        foreach ($p in @($r.problems)) { Write-Log "   diagnostics problem: $p" }
        if (-not $r.written) { if ($Info) { & $Info 'diagnostics' "the driver did not start, and the details could not be written: $(@($r.problems) -join '; ')" }; return }
        $script:EngineDiagnostics = $r.path
        Write-EngineEvent 'diagnostics' ([ordered]@{ collected = $true; path = $r.path; bytes = $r.bytes; seconds = $r.seconds; cut = [bool]$r.cut; reasons = @($decision.reasons) })
        if ($Info) { & $Info 'diagnostics' "the driver did not start; the details of this run are in $($r.path) (and in the support file of the setup window)" }
    } catch {
        Write-Log "   diagnostics: not collected, $($_.Exception.Message)"
        if ($Info) { & $Info 'diagnostics' "the details of the failed start could not be collected: $($_.Exception.Message)" }
    }
}

# ---- phase 3: verify -------------------------------------------------------------------------------------------
$script:VerifyComplete = $false
function Invoke-Verify {
    param([switch]$PreSettings)
    $script:EfiBoardDecision = Get-EfiBoardDecision -Devices @() -Board @() -Bios @()
    if ($script:VerifyAttempt -gt 1) { Write-Step "Verify (attempt $($script:VerifyAttempt))" }
    $results = New-Object System.Collections.ArrayList
    function Add-Result([string]$Name, [bool]$Ok, [string]$Detail) {
        [void]$results.Add([pscustomobject]@{ check = $Name; pass = $Ok; detail = $Detail })
        if ($Ok) { Write-Host ('   [pass] {0,-20} {1}' -f $Name, $Detail) -ForegroundColor Green } else { Write-Host ('   [FAIL] {0,-20} {1}' -f $Name, $Detail) -ForegroundColor Red }
        Write-Log ('   verify {0}: {1} {2}' -f $Name, $Ok, $Detail)
    }
    # A warning names a state that needs the tester's action: it does not fail verify, and it does not replace a bug
    # report. An info line says what verify could not establish.
    function Add-Warning([string]$Name, [string]$Detail) {
        [void]$results.Add([pscustomobject]@{ check = $Name; pass = $true; warning = $true; detail = $Detail })
        Write-Host ('   [warn] {0,-20} {1}' -f $Name, $Detail) -ForegroundColor Yellow
        Write-Log ('   verify {0}: warning {1}' -f $Name, $Detail)
    }
    function Add-Info([string]$Name, [string]$Detail) {
        [void]$results.Add([pscustomobject]@{ check = $Name; pass = $true; info = $true; detail = $Detail })
        Write-Host ('   [info] {0,-20} {1}' -f $Name, $Detail)
        Write-Log ('   verify {0}: info {1}' -f $Name, $Detail)
    }
    # A probe that cannot answer on a device whose driver did not start (Get-VerifyStartState). It keeps its own name
    # in the report, with the reason, and it is not a failure of its own: the failed start is already the verdict of
    # the 'driver bound' and 'driver start' results. Without this a failed start reported several checks that only
    # restated it, and spent minutes doing so (GitHub #38).
    function Add-Skipped([string]$Name, [string]$Detail) {
        Add-Info $Name ('skipped: the driver did not start' + $(if ($Detail) { "; $Detail" } else { '' }))
    }
    # Every verify run ends with its report (Write-VerifyReport), also when a check throws or the GPU is missing: the
    # control application counts a verification only from a report with a non-empty result list for the installed
    # package, never from the phase label.
    try {
    if (-not $script:DryRunMode) {
        # Files replaced while in use: the restart deletes their old copies; this catches any it could not.
        $n = (Remove-OldCopies -Directory $InstallRoot -Recurse) + (Remove-OldCopies -Directory (Join-Path $env:windir 'System32') -Filter 'bc250umd.dll.old-*') + (Remove-OldCopies -Directory (Join-Path $env:windir 'SysWOW64') -Filter 'bc250umd.dll.old-*')
        if ($n) { Write-Info "removed $n old copies of replaced files" }
    }
    # Verification after a restart skips Invoke-Preflight. Do not reuse its decision.
    $script:BoardFunctions = @()
    $dev = @(Get-Bc250Device)
    if ($dev.Count -ne 1) {
        Add-Result 'device' $false 'BC-250 GPU not found'
        # A GPU that is not there after an installation is a start failure too: the driver's own record of the start
        # and the logs of this boot are collected here as well, because nothing below this line runs.
        Invoke-VerifyDiagnostics -DeviceState ([ordered]@{ present = $false; devices = $dev.Count }) `
            -StartRecord (Read-VerifyStartRecord) -BootUtc (Get-StartRecordBootUtc) -BootId (Get-StartRecordBootId) -Context 'verify: no device with our hardware id' -Info ${function:Add-Info}
        return $results
    }
    $id = $dev[0].DeviceID
    # A verify run after restart skips preflight. Check the current machine again.
    try { $board = @(Get-CimInstance Win32_BaseBoard -ErrorAction Stop) } catch { $board = @() }
    try { $bios = @(Get-CimInstance Win32_BIOS -ErrorAction Stop) } catch { $bios = @() }
    $script:EfiBoardDecision = Get-EfiBoardDecision -Devices $dev -Board $board -Bios $bios
    if ($script:EfiBoardDecision.Allowed -or $script:EfiBoardDecision.Reason -eq 'disabled') {
        $script:BoardFunctions = @((Get-DriverFamilyEntryForDeviceId -DeviceId $id).functions)
    }
    $svc = Get-DeviceServiceName -InstanceId $id
    $pnp = Get-PnpDevice -InstanceId $id
    $owner = Read-DeviceDriverOwner -InstanceId $id
    Add-Result 'driver bound' (($owner.state -eq 'ours') -and ($svc -eq $script:ServiceName) -and ($pnp.Status -eq 'OK')) "$($owner.detail), service $svc, status $($pnp.Status), problem code $($dev[0].ConfigManagerErrorCode)"
    # A second driver on the secure processor function (Get-PspFunctionVerdict): a warning with its remedy, never a failure.
    $pspVerdict = Get-PspFunctionVerdict -Readings (Read-PspFunctionState)
    if ($pspVerdict.level -eq 'warn') { Add-Warning 'secure processor' $pspVerdict.text } else { Add-Info 'secure processor' $pspVerdict.text }
    # Everything below that needs a running driver asks this first.
    $startState = Get-VerifyStartState -ProblemCode ([int]$dev[0].ConfigManagerErrorCode) -Status ([string]$pnp.Status) -KernelTrust ([string]$state.kernel_trust_route)
    $drv = Get-CimInstance Win32_PnPSignedDriver -Filter "DeviceID='$($id -replace '\\', '\\')'" -ErrorAction SilentlyContinue
    $want = $null
    if ($script:Manifest) { $want = Get-ManifestDriverQuad $script:Manifest }
    # The Windows INF quad names the package independently of the embedded KMD build.
    $inf = $null
    if ($drv) { $inf = $drv.InfName }
    # Win32_PnPSignedDriver leaves DriverProviderName empty for this package; the device property has the INF's Provider.
    $provider = $null
    try { $provider = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_DriverProvider -ErrorAction Stop).Data } catch { }
    if (-not $provider -and $drv) { $provider = $drv.DriverProviderName }
    $versionTags=$null
    if(-not $script:Manifest.version_identity) {
        $versionKey=Get-DeviceDriverKey -InstanceId $id
        if($versionKey){$versionTags=Get-ItemProperty -LiteralPath $versionKey -ErrorAction Stop}
    }
    $verCheck=Test-InstalledDriverVersion -Installed ([string]$drv.DriverVersion) -Expected $want `
        -Original ([string]$versionTags.Bc250DriverVersion) -Reported ([string]$versionTags.Bc250ReportedDriverVersion) `
        -InstallationOwned ([bool]$script:Manifest.version_identity)
    Add-Result 'driver version' $verCheck.ok "installed $($drv.DriverVersion) from $inf (provider $provider), package $want$($verCheck.note)"
    # BD-150: the version names the release family; the loaded image names the KMD. An equal DriverVer let 29v2 verify
    # pass on another KMD.
    $kmdComp = $null
    if ($script:Manifest) { $kmdComp = @($script:Manifest.components | Where-Object { $_ -and $_.package_path -eq 'payload/kmd/bc250kmd.sys' }) | Select-Object -First 1 }
    if (-not $startState.started) {
        Add-Skipped 'driver image' "$($startState.reason); no bc250kmd.sys image is loaded"
    } elseif (-not $kmdComp -or -not $kmdComp.sha256) {
        Add-Info 'driver image' 'the manifest of this release names no KMD image hash'
    } else {
        $loaded = (Get-RunningKmdReading -Cli $null).image
        $wantImage = ([string]$kmdComp.sha256).ToUpperInvariant()
        if (-not $loaded -or -not $loaded.sha256) {
            Add-Result 'driver image' $false "no readable bc250kmd.sys among the loaded drivers; package $($wantImage.Substring(0, 8))"
        } else {
            Add-Result 'driver image' ($loaded.sha256 -eq $wantImage) "loaded $($loaded.path) $($loaded.sha256.Substring(0, 8)), package $($wantImage.Substring(0, 8))"
            if ($script:Manifest.version_identity -and $loaded.sha256 -eq $wantImage) {
                try {
                    $tags = Remove-LegacyDriverVersionTags -InstanceId $id -Manifest $script:Manifest -LoadedSha256 $loaded.sha256
                    Add-Result 'package version identity' $true "INF, Windows properties and loaded KMD agree; $tags obsolete private tags removed"
                } catch { Add-Result 'package version identity' $false $_.Exception.Message }
            }
        }
    }
    # One read-only reading of the start-confirm task's inputs, in a child process (start-confirm.ps1 -Probe): the
    # driver version and LastStage through bc250kmd_cli, the KMD start health through bc250control.dll, the DPM
    # registry state. The task itself runs at the same logon and may still be waiting for its 60 s.
    # Verify starts at the same logon as the start-confirm task, which needs about a minute: wait for this boot's run
    # of the task to end, so that the confirmation and DPM lines below are final. The task needs about a minute; a recovered
    # GPU reset moves its bound (BD-269), so the wait ends at the latest bound of start-confirm-core.ps1 plus 15 s.
    #
    # Not on a device that did not start: the task confirms a start, it has nothing to confirm here, and the wait
    # would spend its whole bound before saying so (GitHub #38: 110 s of a 2 min 43 s verification). Its last result
    # is read at once instead, and the line below says why nothing was waited for.
    $taskNote = 'start-confirm task: not registered'
    # BD-359: whether the readings below are final for this boot: true when no task is registered, when the device did
    # not start (nothing to confirm), or when this boot's run of the task has ended; false when the wait ended on its
    # bound or the deadline with the task still running or not yet run. Get-VerifyOutcome reads it.
    $script:VerifyStartConfirmSettled = $true
    $task = Get-ScheduledTask -TaskName $script:TaskName -ErrorAction SilentlyContinue
    if ($task) {
        $boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime
        $waited = [Diagnostics.Stopwatch]::StartNew()
        $announced = $false
        $runAnswer = [ordered]@{ ran = $false; source = 'not tested' }
        $noWaitWhy = $(if ($startState.started) { $null } else { $startState.reason })
        while ($null -eq $noWaitWhy) {
            $ti = Get-ScheduledTaskInfo -TaskName $script:TaskName -ErrorAction SilentlyContinue
            $running = (Get-ScheduledTask -TaskName $script:TaskName -ErrorAction SilentlyContinue).State -eq 'Running'
            # BD-335: the task's marker of this boot first (no clock), the wall-clock rule as the fallback.
            $runAnswer = Get-StartConfirmRunOfThisBoot -TaskInfo $ti -BootUtc $boot `
                -Marker (Get-StartConfirmRunMarker) -ThisBoot (Get-StartRecordBootIdReading)
            $ranThisBoot = $runAnswer.ran
            if (($ranThisBoot -and -not $running) -or $script:DryRunMode) { break }
            if (Test-DeadlinePassed) { Write-DeadlineNotice 'verify:start-confirm-wait'; break }
            if ($waited.Elapsed.TotalSeconds -ge $script:StartConfirmMaxSeconds + 15) { break }
            if (-not $announced) { Write-Info "waiting for the start-confirm task of this logon to finish (at most $($script:StartConfirmMaxSeconds + 15) s; about a minute without a GPU reset)..."; $announced = $true }
            Start-Sleep -Seconds 2
        }
        if ($null -ne $noWaitWhy) { $ti = Get-ScheduledTaskInfo -TaskName $script:TaskName -ErrorAction SilentlyContinue }
        else { $script:VerifyStartConfirmSettled = [bool]($runAnswer.ran -and -not $running) }
        $code = $ti.LastTaskResult
        $meaning = switch ($code) { 0 { 'confirmed through the KMD start health' } 6 { 'fallback: boot-loop guard reset only, DPM not confirmed' } 1 { 'bound reached unconfirmed' } 5 { 'no start-health reading' } 267009 { 'still running' } default { 'see C:\ProgramData\amdgpu-wddm\start-confirm.log' } }
        $taskNote = "start-confirm task: last run $($ti.LastRunTime), result $code ($meaning), waited $([int]$waited.Elapsed.TotalSeconds) s, this-boot test: $($runAnswer.source)"
        if ($null -ne $noWaitWhy) {
            $taskNote = "$taskNote; the wait was skipped because $noWaitWhy, so this logon's task cannot confirm a start that did not happen"
        }
    }
    Write-Info $taskNote
    $sc = Join-Path $InstallRoot 'tools\start-confirm.ps1'
    $probe = ''
    if (Test-Path -LiteralPath $sc) { $probe = (Invoke-Native powershell.exe @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $sc, '-Probe')).text }
    Write-Log $probe
    # Each reading is taken from one whole line of the probe's log, it keeps the 'probe: ' prefix the probe writes,
    # and it refuses any line that carries driver log text. BD-122 puts up to 64 raw driver log lines in this
    # output, every one of them prefixed 'start record log: ', and a pattern that matched anywhere in the text
    # could otherwise take its answer from a line the driver wrote (start-confirm.ps1 Write-StartRecordLog).
    $view = $null; if ($probe -match '(?m)^(?!.*start record log: ).*probe: fallback view: (.+)$') { $view = $Matches[1].Trim() }
    # BD-122: the KMD's own reason for a start that did not reach a started device, which the probe reads from
    # the state store (StartRecord) with no gate and without the driver. It names the step, the NTSTATUS and the last
    # driver log lines, which a device with Code 43 can no longer answer for itself. The verdict below is the one
    # it always was: this is the detail a tester sends us, not a new gate.
    $record = $null; if ($probe -match '(?m)^(?!.*start record log: ).*\bstart record: (.+)$') { $record = $Matches[1].Trim() }
    $health = $null; if ($probe -match '(?m)^(?!.*start record log: ).*probe: start health (.+)$') { $health = $Matches[1].Trim() }
    $hflags = $null; if ($health -match '\bflags (\d+)') { $hflags = [int]$Matches[1] }
    $hready = $null; if ($health -match '\bready_ms (\d+)') { $hready = [uint64]$Matches[1] }
    # BD-343: the health rule (start-confirm-core.ps1 Get-StartHealthRule) also sets the LastStage of a healthy
    # start: 50 after the first mode set, 39 for a start without output, which commits no mode.
    $rule = Get-StartHealthRule -Flags $hflags -ReadyMs $hready
    $wantStage = $(if ($rule) { $rule.stage } else { 50 })
    $want = [string]$script:Manifest.kmd_abi
    $driverOk = ($null -ne $view) -and ($view -match 'device problem 0,') -and ($view -match "LastStage $wantStage$") -and ($view -match "driver version $want ")
    $detail = $(if ($view) { $view } else { "no reading from $sc" })
    if (-not $driverOk -and $record) { $detail = "$detail; $record" }
    Add-Result 'driver start' $driverOk $detail
    $ruleText = $(if (-not $rule) { 'no rule passed: 7 = full, ready, visible; 35 = full, ready, no output, after 60 s ready' }
        elseif ($rule.name -eq 'display') { 'display rule passed: 7 = full, ready, visible; 15 = confirmed' }
        else { 'no-output rule passed: 35 = full, ready, no output (no firmware display, no monitor), 60 s ready; 43 = confirmed' })
    Add-Result 'start health' ($null -ne $rule) $(if ($health) { "$health ($ruleText)" } else { 'no reading' })
    # Everything the decision of diagnostics.ps1 needs is now read, and nothing of it is read twice: the device and
    # the driver from the checks above, LastStage and the driver's reply from the probe's own view line.
    $lastStage = $null; if ($view -match 'LastStage (\d+)') { $lastStage = [int]$Matches[1] }
    $replyVersion = $null; if ($view -match 'driver version (0x[0-9A-Fa-f]{8})') { $replyVersion = $Matches[1] }
    Invoke-VerifyDiagnostics -DeviceState ([ordered]@{
            present = $true; instance_id = $id; name = [string]$dev[0].Name; problem_code = $dev[0].ConfigManagerErrorCode; status = [string]$pnp.Status
            service = $svc; driver_version = $(if ($drv) { [string]$drv.DriverVersion } else { $null }); inf = $inf
            provider = [string]$provider; package_version = (Get-ManifestDriverQuad $script:Manifest)
            reply_version = $replyVersion; last_stage = $lastStage; health_flags = $hflags; health_ready_ms = $hready
        }) -StartRecord (Read-VerifyStartRecord) -BootUtc (Get-StartRecordBootUtc) -BootId (Get-StartRecordBootId) -Context 'verify' -Info ${function:Add-Info}
    $stateReadError=$null;$p=$null
    try {$p=[pscustomobject](Read-DriverStateValues -Cli (Join-Path $InstallRoot 'tools\bc250kmd_cli.exe'))}
    catch {$stateReadError=[string]$_.Exception.Message}
    Add-Result 'shared state' ($null -eq $stateReadError) $(if($stateReadError){$stateReadError}else{'validated catalog and active generation'})
    $uc=$p.UnconfirmedStarts
    Add-Result 'boot-loop guard' (($null -eq $stateReadError) -and ($null -ne $uc) -and ([int64]$uc -lt 2)) "UnconfirmedStarts $uc (the start-confirm task resets it after each logon)"
    # The full WDDM gate: 0 (the INF's value) starts the KMD display-only, with no GPU work at all.
    $closed = @($p.PSObject.Properties | Where-Object { $_.Name -like 'Enable*' -and $_.Value -is [int] -and $_.Value -eq 0 } | ForEach-Object { $_.Name })
    Add-Result 'full WDDM gate' (($p.EnableFullWddm -eq 1) -or ($p.EnableFullWddm -eq 2)) "EnableFullWddm $($p.EnableFullWddm) (2 = open at every start)$(if ($closed.Count) { '; gates at 0: ' + ($closed -join ', ') })"
    # A tester who set DpmMode 0 asked for fixed clocks: that start is as configured, not a failure.
    Add-Result 'DPM' ((($p.DpmMode -eq 1) -and ($p.DpmLastMode -eq 1)) -or (($null -ne $p.DpmMode) -and ($p.DpmMode -ne 1))) "DpmMode $($p.DpmMode), this start ran $(if ($p.DpmLastMode -eq 1) { 'DPM' } else { "fixed (reason $($p.DpmLastReason))" }), DpmMaxMHz $($p.DpmMaxMHz), confirmed $(if ($null -ne $p.DpmConfirmed) { 'yes' } else { 'not yet' })"

    # The GPU desktop path: the KMD's interop switches are effective (blit+cdd) and the last boot did not die inside a
    # session (BD-059); with DwmForceCpu 0 the DWM of this logon session runs the GPU UMD (DXVK by default, or hosted
    # zink on opt-out/fallback). RequireKmdSwitches sends DWM to the CPU route by itself when the switches are off, so
    # a closed path shows here, not as a black desktop.
    $cli = Join-Path $InstallRoot 'tools\bc250kmd_cli.exe'
    $io = ''
    # The driver answers for its own interop state. A device that did not start cannot, so it is not asked.
    if ((Test-Path -LiteralPath $cli) -and $startState.started) { $io = [string](Invoke-Native $cli @('interop')).text }
    Write-Log $io
    $ioFirst = (($io -split "`n") | Select-Object -First 1)
    # The driver keeps the path open after one boot that died in a session, so what it runs now is the answer.
    $ioOk = $io -match 'effective blit\+cdd'
    $forceCpu = (Get-ItemProperty -LiteralPath "$($script:SoftwareKey)\DesktopRouter" -Name DwmForceCpu -ErrorAction SilentlyContinue).DwmForceCpu
    $dwmNote = "DwmForceCpu $forceCpu (desktop on the CPU route as set)"
    $dwmOk = $true
    if ($forceCpu -eq 0) {
        $gpuUmd = $null
        $mySession = Get-DesktopSessionId
        foreach ($d in @(Get-Process dwm -ErrorAction SilentlyContinue | Where-Object { $mySession -gt 0 -and $_.SessionId -eq $mySession })) {
            try {
                $hit = $d.Modules | Where-Object { $_.FileName -match '(?:^|[\\/])(amdgpu_wddm_d3d11|bc250d3d_zink)\.dll$' } | Select-Object -First 1
                if ($hit) { $gpuUmd = [IO.Path]::GetFileName([string]$hit.FileName) }
            } catch { }
        }
        $dwmOk = [bool]$gpuUmd
        $dwmNote = "DwmForceCpu 0, DWM of session $mySession has GPU UMD loaded: $(if ($gpuUmd) { "yes ($gpuUmd)" } else { 'no (CPU route)' })"
        if ($mySession -le 0) { $dwmNote = 'DwmForceCpu 0, no interactive desktop session is available; GPU desktop verification failed' }
    }
    # BD-069: the driver closed the path itself, so the remedy is a repair install, not a setting the tester has to
    # find. The repair reads the driver's own record of the closure (InteropClosedReason), so only the line that
    # proves the record is there gets the remedy. A boot that died with both switches already at 0 leaves no record,
    # a repair would change nothing, and the reading says so without naming one.
    $ioClosed = ''; $ioRemedy = ''
    if ($io -match 'closed by the driver: (\S+)') {
        $ioClosed = "; closed by the driver: $($Matches[1])"
        $ioRemedy = '; remedy: run install.cmd -Repair, which opens it again'
    }
    if ($io -match 'died in a session') {
        $ioClosed += '; last boot died in a session'
        if (-not $ioOk -and -not $ioRemedy) { $ioRemedy = '; a repair changes nothing here, because the driver left no record of a closure: open the GPU desktop path in Nagi Control App' }
    }
    $ioClosed += $ioRemedy
    if (-not $startState.started) {
        Add-Skipped 'GPU desktop path' "$($startState.reason); the driver cannot be asked for its interop state. $dwmNote"
    } else {
        Add-Result 'GPU desktop path' ($ioOk -and $dwmOk) $(if ($io) { "$($ioFirst.Trim())$ioClosed; $dwmNote" } else { "no reading from $cli; $dwmNote" })
    }

    # BD-060: a replacement of the session's DWM that was observed against the start-confirm task's record of this
    # logon (dwm-session.ps1). A warning with its remedy that helps to attribute a failure; unknown history is reported
    # as unknown, neither as a restart nor as healthy.
    try {
        $epoch = Get-DwmEpoch
        $dwmFinding = Get-DwmReplacementFinding (Find-DwmBaseline (Read-DwmBaseline) $epoch) (Get-SessionDwm $epoch.session) $epoch
    } catch { $dwmFinding = [pscustomobject]@{ state = 'unknown'; detail = "unknown: $($_.Exception.Message)" } }
    switch ($dwmFinding.state) {
        'observed' { Add-Warning 'DWM restarted in this session' $dwmFinding.detail }
        'same' { Add-Result 'DWM restarted in this session' $true $dwmFinding.detail }
        default { Add-Info 'DWM restarted in this session' $dwmFinding.detail }
    }

    # D3D12 through the system runtime, as an application sees it. Not on a device that did not start: no D3D12
    # device can be created on an adapter whose driver is not running, so the probe would only restate the start.
    $caps = Join-Path $InstallRoot 'tools\amdgpu_wddm_d3d12caps.exe'
    $vdir = Join-Path $script:StateDir 'verify'
    [void][IO.Directory]::CreateDirectory($vdir)
    $index = $null
    if (-not $startState.started) {
        Add-Skipped 'D3D12 FL 12_1' "$($startState.reason); no D3D12 device can be created on an adapter without a running driver"
    } else {
        try {
            $first = Join-Path $vdir 'd3d12caps-0.json'
            [void](Invoke-Native $caps @('0', $first))
            $j = Get-Content -LiteralPath $first -Raw -Encoding UTF8 | ConvertFrom-Json
            foreach ($p in $j.dxgi.adapters.PSObject.Properties) {
                $d = $p.Value.GetDesc1
                foreach ($pair in @($script:HardwareDevicePairs)) {
                    if ([string]::Equals([string]$d.VendorId, [string]$pair.vendor, [StringComparison]::OrdinalIgnoreCase) -and
                        [string]::Equals([string]$d.DeviceId, [string]$pair.device, [StringComparison]::OrdinalIgnoreCase)) {
                        $index = [int]$p.Name; break
                    }
                }
                if ($null -ne $index) { break }
            }
            if ($null -eq $index) { Add-Result 'D3D12 FL 12_1' $false ('no supported DXGI adapter (' + ((@($script:HardwareDevicePairs | ForEach-Object { "$($_.vendor):$($_.device)" })) -join ', ') + ')') }
            else {
                $out = Join-Path $vdir "d3d12caps-$index.json"
                if ($index -ne 0) { [void](Invoke-Native $caps @([string]$index, $out)) } else { $out = $first }
                $j = Get-Content -LiteralPath $out -Raw -Encoding UTF8 | ConvertFrom-Json
                $fl = $j.device.features.FEATURE_LEVELS.list_all.MaxSupportedFeatureLevel
                $created = $j.device.created_at
                $ok = ($created -and ($fl -eq '12_1' -or $fl -eq '12_2'))
                Add-Result 'D3D12 FL 12_1' $ok "adapter $index, device created at $created, max feature level $fl"
            }
        } catch { Add-Result 'D3D12 FL 12_1' $false $_.Exception.Message }
    }

    # Vulkan through the system loader, in a child process so that a failing ICD cannot take the installer down.
    # Not on a device that did not start: the loader can enumerate no physical device of an adapter without a driver.
    $vk = Join-Path $here 'vk-check.ps1'
    if (-not $startState.started) {
        Add-Skipped 'Vulkan' "$($startState.reason); the loader enumerates no device of an adapter without a running driver"
    } else {
        $vkOut = (Invoke-Native powershell.exe @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $vk)).text.Trim()
        $vkDevicePattern = '(?im)^device (' + ((@($script:HardwareDevicePairs | ForEach-Object { [regex]::Escape("$($_.vendor):$($_.device)") })) -join '|') + ')\b'
        if ($vkOut -match '^SKIP') { Write-Host "   [skip] Vulkan               $vkOut" -ForegroundColor Yellow; Write-Log "   verify Vulkan: $vkOut" }
        else { Add-Result 'Vulkan' ($vkOut -match $vkDevicePattern) $vkOut }
    }
    # The two Vulkan loaders that Vulkan and OpenGL programs load (common.ps1, "the Vulkan loader"): present, the
    # version, who made and signed the file, and whether the installer of this driver installed it
    # (Get-VulkanLoaderVerdict). A missing loader fails only when the loader step reported success: then the step and
    # the files disagree. Every other missing or older loader is a warning with its remedy, because the driver itself
    # is installed and works for Direct3D and the desktop.
    $vkReadings = @{}
    foreach ($arch in $script:VulkanLoaderFiles.Keys) { $vkReadings[$arch] = Get-VulkanLoaderReading (Join-Path $env:windir $script:VulkanLoaderFiles[$arch]) -WithSigner }
    $vkState = Read-InstallState
    $vkRecord = $(if ($vkState -and $vkState.PSObject.Properties['vulkan_loader']) { $vkState.vulkan_loader } else { $null })
    $vkVerdict = Get-VulkanLoaderVerdict -Readings $vkReadings -Record $vkRecord
    switch ($vkVerdict.level) {
        'fail' { Add-Result 'Vulkan loader' $false $vkVerdict.text }
        'warn' { Add-Warning 'Vulkan loader' $vkVerdict.text }
        default { Add-Result 'Vulkan loader' $true $vkVerdict.text }
    }
    # 32-bit Vulkan through SysWOW64\vulkan-1.dll and the WOW6432Node registration: the same check in the 32-bit
    # powershell.exe, whose System32 is SysWOW64. A failure is a warning: a problem of 32-bit enumeration does not
    # make the verify of the driver installation fail.
    $ps32 = Join-Path $env:windir 'SysWOW64\WindowsPowerShell\v1.0\powershell.exe'
    if (-not $startState.started) {
        Add-Skipped 'Vulkan (32-bit)' "$($startState.reason); the loader enumerates no device of an adapter without a running driver"
    } elseif (-not (Test-Path -LiteralPath $ps32 -PathType Leaf)) {
        Add-Info 'Vulkan (32-bit)' "not checked: $ps32 is not on this computer"
    } else {
        $vkOut32 = (Invoke-Native $ps32 @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $vk)).text.Trim()
        $vkDevicePattern32 = '(?im)^device (' + ((@($script:HardwareDevicePairs | ForEach-Object { [regex]::Escape("$($_.vendor):$($_.device)") })) -join '|') + ')\b'
        if ($vkOut32 -match '^SKIP') { Add-Warning 'Vulkan (32-bit)' ($vkOut32 -replace 'System32', 'SysWOW64') }
        elseif ($vkOut32 -match $vkDevicePattern32) { Add-Result 'Vulkan (32-bit)' $true $vkOut32 }
        else { Add-Warning 'Vulkan (32-bit)' "$vkOut32. 32-bit Vulkan programs and games may not find the GPU: report it with the logs of this verify" }
    }

    # The 64-bit registration: the four UserModeDriverName slots (the D3D9 slot holds '<>', so that D3D9 goes
    # through D3D9On12) and VulkanDriverName. Registration only: the D3D12 and Vulkan checks above create the devices.
    $gpuSwKey = Get-DeviceDriverKey -InstanceId $id
    $verifiedGraphicsRoot = $InstallRoot
    if ($gpuSwKey -and (Test-DriverStoreUmdPackage $script:Manifest)) {
        try {
            $verifiedGraphicsRoot = Get-DriverPackageRoot -ClassKey $gpuSwKey
            if (-not $verifiedGraphicsRoot) { throw 'bound adapter has no DriverStore UMD package identity' }
            $packageProblems = @(Test-DriverPackageRegistration -Manifest $script:Manifest -ClassKey $gpuSwKey -Root $verifiedGraphicsRoot)
            if (-not $PreSettings) {
                $machinePath = (Get-MachinePath).value
                $missingAdl = @(Get-AdlSearchPaths -Package $script:Manifest.driver_package -Root $verifiedGraphicsRoot |
                    Where-Object { -not (Test-PathEntry $machinePath $_) })
                if ($missingAdl.Count) {
                    $packageProblems += ('ADL directory missing from machine PATH (' + ($missingAdl -join ', ') + ')')
                }
                $packageProblems += @(Get-LegacyUmdValues -InstallRoot $InstallRoot | ForEach-Object { "legacy UMD override or duplicate ICD: $($_.name)" })
            }
            $umdOkText = if ($PreSettings) { 'INF registration and every installed member match the package manifest (ADL machine PATH and legacy UMD cleanup skipped before settings stage)' } else { 'INF registration and every installed member match the package manifest' }
            Add-Result 'DriverStore UMD set' ($packageProblems.Count -eq 0) $(if ($packageProblems.Count) { $packageProblems -join '; ' } else { $umdOkText })
        } catch { Add-Result 'DriverStore UMD set' $false $_.Exception.Message; $verifiedGraphicsRoot = $InstallRoot }
    }
    if (-not $gpuSwKey) { Add-Result 'D3D registration' $false 'no software key for the GPU' }
    else {
        $reg = @(Test-UmdRegistration -InstallRoot $InstallRoot -ClassKey $gpuSwKey)
        Add-Result 'D3D registration' ($reg.Count -eq 0) $(if ($reg.Count) { $reg -join '; ' } else { 'UserModeDriverName (D3D9: <> for D3D9On12; D3D10/11 router; D3D12), VulkanDriverName' })
    }
    # 32-bit processes (BD-064): the Wow registration, the router's Wow paths and x86 images in place. Registration
    # only: no 32-bit device is created here.
    if (-not $gpuSwKey) { Add-Result '32-bit D3D/Vulkan' $false 'no software key for the GPU' }
    else {
        $wow = @(Test-WowRegistration -InstallRoot $InstallRoot -ClassKey $gpuSwKey -SkipLegacyOverrides:$PreSettings)
        Add-Result '32-bit D3D/Vulkan' ($wow.Count -eq 0) $(if ($wow.Count) { $wow -join '; ' } else { 'UserModeDriverNameWow (D3D9: <> for D3D9On12; D3D10/11 router; D3D12), VulkanDriverNameWow, WOW6432Node Khronos entry, router Wow paths; x86 images in place' })
    }

    # The OpenGL ICD (BD-076): the values of the GPU's software key and the ICD file of every architecture this
    # release registers (manifest.json "opengl_icd": "architectures"). Registration and files only. No OpenGL context
    # is created here: the installer runs in session 0, where there is no desktop to give a window a pixel format, so
    # a context test belongs to a client of ours on a logged-on desktop (tools/win/gltest). A release that does not
    # register the ICD says so and checks nothing.
    # An architecture outside the list gets one information line and no check: a program of that architecture keeps
    # the renderer Windows gives it, which is the software OpenGL 1.1 of opengl32.dll. That is a statement about this
    # release, not a fault of the computer, so it is an information line and never a failing check.
    try {
        $glSwitch = Get-OpenGlReleaseSwitch -Manifest $script:Manifest -PackageRoot $null
        if (-not $glSwitch.register) {
            Add-Info 'OpenGL ICD' 'not registered by this release'
        } elseif (-not $gpuSwKey) {
            Add-Result 'OpenGL ICD' $false 'no software key for the GPU'
        } else {
            $glProblems = @(Test-OpenGlRegistration -InstallRoot $InstallRoot -ClassKey $gpuSwKey -Switch $glSwitch)
            $glPlanNames = @((Get-OpenGlRegistrationPlan -Switch $glSwitch -InstallRoot $InstallRoot) | ForEach-Object { $_.name })
            Add-Result 'OpenGL ICD' ($glProblems.Count -eq 0) $(if ($glProblems.Count) { $glProblems -join '; ' } else {
                "$($glPlanNames -join ', ') ($($glSwitch.value_type), version $($glSwitch.version), flags $($glSwitch.flags)); the $(@($glSwitch.architectures) -join ' and ') ICD in place with the Drv entry points" })
            if (-not $glSwitch.register_x86) {
                Add-Info 'OpenGL ICD (32-bit)' 'this release registers no 32-bit OpenGL driver: 32-bit OpenGL programs keep the OpenGL renderer of Windows itself'
            }
        }
    } catch { Add-Result 'OpenGL ICD' $false $_.Exception.Message }

    # The H.264 encoder MFT (M15.11). The result of this check is the only place a support report can read whether the
    # encoder is registered, which DLL the registration names and which bytes that DLL has (BugReport.cs collects
    # every verify report). The encoder is an extra, never a condition of the driver, so a registration that is not
    # right is a warning with its remedy, not a failed verification.
    try {
        $mftSwitch = Get-MftReleaseSwitch -Manifest $script:Manifest -PackageRoot $null
        $mftInstalled = Join-Path $verifiedGraphicsRoot $mftSwitch.install_path
        if ($PreSettings) {
            Add-Info 'H.264 encoder' 'skipped: installation stopped before the settings stage because the driver did not start'
        } elseif (-not $mftSwitch.register) {
            Add-Info 'H.264 encoder' "not registered by this release; keys of ours on this computer: $(@(Get-MftRegistrationKeysPresent -ClassesKey $script:ClassesKey).Count)"
        } elseif ($script:DryRunMode) {
            Add-Info 'H.264 encoder' "registered by this release: $($mftSwitch.clsid), $mftInstalled"
        } else {
            # The values of the installed DLL when it can be read, so that the check compares the registration with
            # the file it names; the keys and the names alone when it cannot.
            $mftBlobs = $null
            $mftWhy = ''
            try { $mftBlobs = Get-MftRegistrationBlobs -DllPath $mftInstalled } catch { $mftWhy = " (the values of $($mftSwitch.install_path) could not be read: $($_.Exception.Message))" }
            $mftState = Test-MftRegistration -ClassesKey $script:ClassesKey -DllPath $mftInstalled -Blobs $mftBlobs
            $mftSha = 'no file'
            if (Test-Path -LiteralPath $mftInstalled -PathType Leaf) { $mftSha = (Get-Sha256 $mftInstalled).Substring(0, 16) }
            $mftWhere = "InprocServer32 = $mftInstalled (SHA256 $mftSha), $(@($mftState.keys).Count) of our 3 keys present$mftWhy"
            if ($mftState.ok) { Add-Result 'H.264 encoder' $true "registered, $mftWhere" }
            else { Add-Warning 'H.264 encoder' "the registration is not right: $($mftState.detail). $mftWhere. Remedy: run install.cmd -Repair, and send the support report if it stays. The driver itself is not affected." }
        }
    } catch { Add-Info 'H.264 encoder' "not checked: $($_.Exception.Message)" }
    if ($script:BoardFunctions -ccontains 'tpm' -and $state -and
        (($state.PSObject.Properties['efi_stage'] -and $state.efi_stage) -or
         ($state.PSObject.Properties['tpm_servicer'] -and $state.tpm_servicer))) {
        if ($PreSettings) {
            Add-Info 'TPM servicer' 'skipped: installation stopped before the settings/finish stages because the driver did not start'
        } else {
            try {
                $tpmFinding = Get-TpmServicerVerifyFinding
                if ($tpmFinding.status -eq 'warn') { Add-Warning 'TPM servicer' $tpmFinding.detail }
                else { Add-Info 'TPM servicer' $tpmFinding.detail }
            } catch { Add-Info 'TPM servicer' "not checked: $($_.Exception.Message)" }
        }
    }
    $script:VerifyComplete = $true
    return $results
    } catch {
        Add-Result 'verify' $false "verify stopped: $($_.Exception.Message)"
        throw
    } finally { Write-VerifyReport $results }
}

# The verify report, %ProgramData%\amdgpu-wddm\installer\verify\verify-<utc>.json (docs/gui/interfaces-setup.md
# section 9): bound to one installed package by release, version and the SHA256 of <install root>\manifest.json, with
# the boot and a non-empty result list (results[].check, .pass, .detail). outcome 'failed' when any result fails, the
# list is empty or the run stopped before its last check. Written through a temporary file; never throws.
# BD-359: the first attempt of a logon continuation ($script:VerifyProvisional) that fails is not the verdict of the
# boot: it gets the name attempt-<utc>.json and final = false, so neither the driver card nor the support file
# (both read verify-*.json) takes it as the result while the second attempt waits. Every other report is final.
function Write-VerifyReport($Results) {
    try {
        $list = @($Results)
        # The manifest the checks used (read once at the start of verification), never a second reading.
        $mf = $script:Manifest; $msha = $script:VerifyManifestSha256; $source = $script:VerifyManifestSource
        $failed = @($list | Where-Object { -not $_.pass }).Count
        $complete = [bool]$script:VerifyComplete
        $report = [ordered]@{
            schema = 'amdgpu-wddm.verify-report/1'
            utc = [DateTime]::UtcNow.ToString('o')
            invocation = $script:EngineInvocationId
            boot_id = (Get-BootIdentity).boot_id
            boot_elapsed_ms = Get-BootElapsedMilliseconds
            dry_run = [bool]$script:DryRunMode
            release = $(if ($mf) { [string]$mf.name } else { $null })
            package_version = $(if ($mf) { [string]$mf.version } else { $null })
            manifest_sha256 = $msha
            manifest_source = $source
            kmd_abi = $(if ($mf) { [string]$mf.kmd_abi } else { $null })
            install_root = $InstallRoot
            outcome = $(if ($failed -eq 0 -and $list.Count -gt 0 -and $complete) { 'passed' } else { 'failed' })
            complete = $complete
            passed = ($list.Count - $failed)
            failed = $failed
            results = $list
        }
        $final = -not ([bool]$script:VerifyProvisional -and $report.outcome -eq 'failed')
        $report.attempt = [int]$script:VerifyAttempt
        $report.final = $final
        $vdir = Join-Path $script:StateDir 'verify'
        # UTC may repeat after time sync. Keep each report instead of overwriting a previous run's evidence.
        Write-FileAtomic (Join-Path $vdir ($(if ($final) { 'verify-' } else { 'attempt-' }) + [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssfffZ') + '-' + [guid]::NewGuid().ToString('N') + '.json')) ($report | ConvertTo-Json -Depth 5)
    } catch { Write-Log "   verify report not written: $($_.Exception.Message)" }
}

if ($script:VerifyOnly) {
    # A verification in the boot that completed the installation was stopped above (Get-PendingRestart): the driver
    # runs with the old settings until the restart.
    Enter-Stage 'verify' 'Verify'
    # BD-359: the continuation at a logon gets a second attempt and records a pass only (Get-VerifyOutcome). Host tests
    # can shorten the wait between the attempts of a dry run.
    $repeatSeconds = $script:ContinuationRepeatSeconds
    if ($DryRun -and $env:AMDGPU_WDDM_TEST_REPEAT_SECONDS) { $repeatSeconds = [int]$env:AMDGPU_WDDM_TEST_REPEAT_SECONDS }
    $attempt = 1
    while ($true) {
        $script:VerifyComplete = $false
        $script:VerifyAttempt = $attempt
        # Only an attempt that can be followed by another one is provisional (its failed report is attempt-*.json).
        $script:VerifyProvisional = [bool]$LogonContinuation -and ($attempt -lt 2) -and -not (Test-DeadlinePassed)
        $r = Invoke-Verify
        $bad = @($r | Where-Object { -not $_.pass })
        $outcome = Get-VerifyOutcome -Failed $bad.Count -LogonContinuation ([bool]$LogonContinuation) -Attempt $attempt -Settled ([bool]$script:VerifyStartConfirmSettled)
        if (-not $outcome.repeat) { break }
        if (Test-DeadlinePassed) {
            # No second attempt: its report is written again as the final one, so the person sees the failure. The
            # repeat did not happen, so the update transaction gets no verdict (-Settled $false), whatever start-confirm
            # says; the phase rule stays.
            $outcome = Get-VerifyOutcome -Failed $bad.Count -LogonContinuation $true -Attempt 2 -Settled $false
            $script:VerifyProvisional = $false
            Write-VerifyReport $r
            break
        }
        Write-Info "the verification at this logon found $($bad.Count) failed check(s); it runs every check once more in $repeatSeconds s, because a check at a logon can read a state that is not final yet"
        Start-Sleep -Seconds $repeatSeconds
        $attempt++
    }
    if ($LogonContinuation -and $bad.Count) { Write-Log "   verify at logon (-LogonContinuation), attempt ${attempt}: $($bad.Count) failed, start-confirm of this boot settled: $([bool]$script:VerifyStartConfirmSettled); the phase stays $($state.phase); update transaction observation: '$($outcome.transaction)'" }
    if (-not $DryRun -and $outcome.phase) { Save-Phase $outcome.phase }
    # The verify result of this boot is an observation of a self-update's driver transaction (nagi-update.ps1): a
    # start that the confirmation passed commits only with a passing verify in the same boot.
    if (-not $DryRun) {
        try {
            $kmdNow = $null; try { $kmdNow = [string](Get-RunningKmdReading -Cli $null).image.sha256 } catch { }
            $line = Invoke-NagiUpdateStepHere -InstallRoot $InstallRoot -Boot ([string](Get-BootIdentity).boot_id) -KmdSha256 $kmdNow `
                -Verify $outcome.transaction
            if ($line -ne 'update transaction: none') { Write-Log "   $line" }
        } catch { Write-Log "   update transaction: $($_.Exception.Message)" }
    }
    # The running-release witness of this boot (release-witness.ps1): written only when the loaded KMD image and the
    # driver's reply match this release; the control application reads it.
    if (-not $DryRun) {
        $why = Write-RunningReleaseWitness -InstallRoot $InstallRoot -RecordedBy 'verify' -Boot (Get-BootIdentity) -StatePath $script:StatePath -LockHeld
        if ($why) { Write-Log "   running-release witness not written: $why" } else { Write-Log "   running-release witness written: $($script:WitnessPath)" }
        Write-EngineEvent 'witness' ([ordered]@{ written = (-not $why); reason = $why })
        # Verify the pending EFI action
        if ($efiRecovery.Valid -and $efiRecovery.HasStage) {
            Write-EngineEvent 'efi-stage' ([ordered]@{ staged = $true; media_route = [string]$state.efi_stage.media_route })
        }
        if (-not $efiRecovery.Valid) {
            Write-Warn2 $efiRecovery.Warning
        } elseif ($efiRecovery.Action -eq 'rollback') {
            Write-Warn2 'EFI removal is pending. Run setup again on the original ASRock BC-250. The boot entry was not promoted.'
        } elseif ($efiRecovery.HasStage -and $state.efi_stage.boot_entry_pending) {
            if (-not $script:EfiBoardDecision.Allowed) {
                Write-Warn2 $script:EfiBoardDecision.Warning
                if ($state.efi_stage.media_route -ne 'mbr-usb' -and -not $efiRecovery.Action) {
                    Set-StateValue $state 'efi_deferred' 'promote'
                    Save-InstallState $state
                }
            } else {
                try {
                    $promo = Invoke-EfiStageConfirmAndPromote -DryRun $false
                    if ($promo -and $promo.Ok -is [bool] -and $promo.Ok) {
                        Write-Info "EFI stage: confirmed through TPM servicer witness; firmware boot entry $($promo.StageGuid) promoted to permanent"
                        Set-StateValue $state.efi_stage 'boot_entry_pending' $false
                        Set-StateValue $state.efi_stage 'boot_entry_permanent' $true
                        Set-StateValue $state 'efi_deferred' $null
                        Save-InstallState $state
                    } else {
                        Write-Warn2 "EFI stage: one-time boot entry not promoted to permanent ($($promo.Refusal))"
                    }
                } catch { Write-Warn2 "EFI stage confirmation failed: $($_.Exception.Message)" }
            }
        }
        # End of EFI verification
    }
    if ($bad.Count) {
        Write-Host "Verification: $($bad.Count) check(s) failed. See INSTALL.md, section 'If something fails'." -ForegroundColor Red
        if ($LogonContinuation) {
            Write-Host "This verification started by itself at the logon after the installation, so the installation stays recorded as not verified. When the desktop is ready, run verify.cmd in $InstallRoot." -ForegroundColor Yellow
        }
        # The automatic diagnostics of this run, when the driver did not start: the console route has no support
        # file, so the last thing a tester reads is the path of the file to send.
        if ($script:EngineDiagnostics) {
            Write-Host "The driver did not start. Send these two files with the report:" -ForegroundColor Yellow
            Write-Host "   $($script:EngineDiagnostics)" -ForegroundColor Yellow
            Write-Host "   $($script:LogPath)" -ForegroundColor Yellow
        }
        Exit-Engine -Code 3 -Outcome 'verify-failed' -MessageId 'result.verify-failed' -Detail (($bad | ForEach-Object { "$($_.check): $($_.detail)" }) -join ' | ')
    }
    Write-Host 'Verification passed. The BC-250 runs on the amdgpu-wddm driver.' -ForegroundColor Green
    $warned = @($r | Where-Object { $_.PSObject.Properties['warning'] -and $_.warning })
    if ($warned.Count) { Write-Host "$($warned.Count) warning(s) above ([warn]): read the remedy on each line." -ForegroundColor Yellow }
    Exit-Engine -Code 0 -Outcome 'verified' -MessageId $(if ($warned.Count) { 'result.verified-with-warnings' } else { 'result.verified' }) -Detail "$($warned.Count) warning(s)"
}

# ---- the decision (GUI plan A2) ------------------------------------------------------------------------------------
# Everything this run will do comes from here, before any change: the action, the restarts, where the firmware comes
# from, and what happens to each setting (WU-006, WU-044). -Plan stops after it. Nothing here asks the user for a
# permission; the consent list of the decision event stays, empty, for the engine contract.
function Get-InstallSettingsImpact {
    $tbl = Get-Content -LiteralPath (Join-Path $here 'registry-defaults.json') -Raw | ConvertFrom-Json
    $prev = Get-PreviousAppliedDefaults $tbl ((Get-ItemProperty -LiteralPath "$($script:SoftwareKey)\Release" -Name AppliedDefaults -ErrorAction SilentlyContinue).AppliedDefaults)
    $params=@{};$parameterPlan=@()
    try {
        $params=Read-DriverStateValues -Cli (Join-Path $InstallRoot 'tools\bc250kmd_cli.exe') -Override
        $parameterPlan=Get-RegistryDefaultPlan -Defaults $tbl.defaults.parameters -Previous $prev.applied.parameters -Current $params -Explicit (Get-ExplicitParameters $commandLineParameters $params) -Reopen:$script:ReopenClosures
    } catch {
        # Before the first migrated generation, only the SYSTEM export can judge
        # legacy choices. The preview states that gap and does not invent defaults.
        $parameterPlan=@([pscustomobject]@{name='state migration';decision='unavailable';current=$null;value=$null;default=$null;present=$false;
            closure='Settings are checked by the protected migration before driver staging.'})
    }
    $groups = @(
        @{ group = 'parameters'; plan = $parameterPlan }
        @{ group = 'desktop_router'; plan = (Get-RegistryDefaultPlan -Defaults $tbl.defaults.desktop_router -Previous $prev.applied.desktop_router -Current (Read-RegistryValues "$($script:SoftwareKey)\DesktopRouter")) }
        @{ group = 'app_router'; plan = (Get-RegistryDefaultPlan -Defaults $tbl.defaults.app_router -Previous $prev.applied.app_router -Current (Read-RegistryValues "$($script:SoftwareKey)\AppRouter")) }
        @{ group = 'graphics_drivers'; plan = (Get-RegistryDefaultPlan -Defaults $tbl.defaults.graphics_drivers -Previous $prev.applied.graphics_drivers -Current (Read-RegistryValues $script:GraphicsDriversKey)) }
    )
    foreach ($app in ConvertTo-PairList $tbl.defaults.d3d12_applications) {
        $prevApp = $null
        if ($prev.applied.d3d12_applications -and $prev.applied.d3d12_applications.PSObject.Properties[$app.Name]) { $prevApp = $prev.applied.d3d12_applications.($app.Name) }
        $groups += @{ group = "d3d12:$($app.Name)"; plan = (Get-RegistryDefaultPlan -Defaults $app.Value -Previous $prevApp -Current (Read-RegistryValues "$($script:SoftwareKey)\D3D12\Applications\$($app.Name)")) }
    }
    return (Get-SettingsImpact $groups)
}
# No consent is asked for any more: starting this installer IS the consent for the test mode the
# driver needs and for the BitLocker pause the boot-option change needs. The list stays in the decision event, empty,
# because it is part of the engine contract (interfaces-setup.md A2) and because a future change that really needs an
# answer belongs in it; the gate below still stops a window run that did not give one. What this install changes is
# stated instead: the plan screen says it in words, and the console prints it.
$consents = @()
# Resolve Nagi EFI + Custom Kernel Signers default and candidate target disks before calculating planned restarts
# and emitting the decision event.
$script:EfiStagePayload = $null
$script:HasFullCksKit = $false
$script:EfiStageSelected = $false
$script:EfiStagePhase2 = $false
$script:ResetWarningShown = $false
$script:EfiStagePlan = [pscustomobject]@{ selected = $false; stage_in_phase2 = $false; cks_code52 = $false; requires_reset_warning = $false; reason = 'not-evaluated' }
$script:EfiDiskChoices = @()
$script:EfiSelectedDisk = $EfiTargetDisk
$script:EfiStageProbeEspRoot = ''
# EFI status uses the TPM witness to identify the target volume. Check both
# functions before discovery or a takeover that can revert a pending stage.
$canStageEfi = $script:BoardFunctions -ccontains 'efi-stage' -and $script:BoardFunctions -ccontains 'tpm'
try {
    if (-not $efiRecovery.Valid) {
        Write-Warn2 $efiRecovery.Warning
    } elseif ($efiRecovery.Action) {
        Write-Info "EFI recovery pending ($($efiRecovery.Action)). Do not replace the stage."
    } elseif ($canStageEfi) {
        $script:EfiStagePayload = Get-EfiStagePayload -PackageRoot $package -EfiStageDir $EfiStageDir -Manifest $script:Manifest
        if ($script:EfiStagePayload) {
            $script:HasFullCksKit = [bool]($script:EfiStagePayload.PkEslPath -and $script:EfiStagePayload.KekEslPath -and
                $script:EfiStagePayload.DbEslPath -and $script:EfiStagePayload.DbxEslPath -and $script:EfiStagePayload.CksPolicyPath)
        }
        $hasPriorEfiStage = $false
        if ($state -and $state.PSObject.Properties['efi_stage'] -and $state.efi_stage) {
            $es0 = $state.efi_stage
            $hasPriorEfiStage = if ($es0 -is [Collections.IDictionary]) {
                [bool](($es0.Contains('boot_entry_permanent') -and $es0['boot_entry_permanent']) -or
                       ($es0.Contains('cks_policy_staged') -and $es0['cks_policy_staged']))
            } else {
                [bool](($es0.PSObject.Properties['boot_entry_permanent'] -and $es0.boot_entry_permanent) -or
                       ($es0.PSObject.Properties['cks_policy_staged'] -and $es0.cks_policy_staged))
            }
        }
        $deviceProblemCode = 0
        $discDev = Get-Variable -Scope Script -Name Device -ValueOnly -ErrorAction SilentlyContinue
        $discSvc = [string](Get-Variable -Scope Script -Name DeviceService -ValueOnly -ErrorAction SilentlyContinue)
        $discExpectedSvc = [string](Get-Variable -Scope Script -Name ServiceName -ValueOnly -ErrorAction SilentlyContinue)
        if ($discDev -and $discExpectedSvc -and $discSvc -eq $discExpectedSvc -and
            $discDev.PSObject.Properties['ConfigManagerErrorCode'] -and $null -ne $discDev.ConfigManagerErrorCode) {
            $deviceProblemCode = [int]$discDev.ConfigManagerErrorCode
        }
        $script:EfiStagePlan = Resolve-EfiStagePlan `
            -Action ([string]$action.action) `
            -Phase ([string]$state.phase) `
            -KernelTrustRoute ([string]$script:KernelTrust.route) `
            -DeviceProblemCode $deviceProblemCode `
            -TestSigningActive ([bool]$script:TestSigningActive) `
            -TestSigningConfigured ([bool]$script:TestSigningConfigured) `
            -HasPriorEfiStage $hasPriorEfiStage `
            -HasFullCksKit ([bool]$script:HasFullCksKit) `
            -HasEfiPayload ([bool]($null -ne $script:EfiStagePayload)) `
            -EfiStage ([bool]$EfiStage) `
            -EnableEfiStageBoot ([bool]$EnableEfiStageBoot) `
            -InstallCksPolicy ([bool]$InstallCksPolicy) `
            -EnrollSecureBootKeys ([bool]$EnrollSecureBootKeys) `
            -NoEfiStage ([bool]$NoEfiStage) `
            -SkipEfiStage ([bool]$SkipEfiStage)
        $script:EfiStageSelected = [bool]$script:EfiStagePlan.selected
        $script:EfiStagePhase2 = [bool]$script:EfiStagePlan.stage_in_phase2
        if ($script:EfiStagePayload) {
            $probeStatus = Get-EfiStageStatus -TargetDisk $EfiTargetDisk
            if ($probeStatus -and $probeStatus.esp) {
                if ($probeStatus.esp.Selected -and $probeStatus.esp.Selected.DiskNumber -ge 0) {
                    $script:EfiSelectedDisk = [int]$probeStatus.esp.Selected.DiskNumber
                }
                if ($probeStatus.esp.Selected -and $probeStatus.esp.Selected.VolumeRoot) {
                    $script:EfiStageProbeEspRoot = [string]$probeStatus.esp.Selected.VolumeRoot
                }
                foreach ($cand in @($probeStatus.esp.Candidates)) {
                    $script:EfiDiskChoices += [ordered]@{
                        disk_number = [int]$cand.DiskNumber
                        label = [string]$cand.FormatDiskLabel()
                        bus_type = [string]$cand.BusType
                        partition_style = [string]$cand.PartitionStyle
                        is_os_boot_disk = [bool]($cand.IsOsBootDisk -or $cand.IsSystem)
                        has_windows_boot_manager = [bool]$cand.HasWindowsBootManager
                        has_stage = [bool]$cand.HasStage
                        route = [string]([AmdgpuWddm.EfiStage]::ClassifyMediaRoute($cand))
                    }
                }
            }
        }
    } else {
        Write-Log '   EFI stage discovery skipped: the board identity or family does not allow EFI staging'
    }
} catch { Write-Log "   EFI stage discovery skipped: $($_.Exception.Message)" }
$restarts = 0
if ($action.action -in @('install', 'upgrade', 'repair', 'resume')) {
    $restarts = 2 # driver-set activation, then configuration
    $planInf = Get-TargetInfPath $package
    if ((Test-Path -LiteralPath $planInf) -and
        (Get-DriverSetAction $state.driver_set (Get-Sha256 $planInf) ([string](Get-BootIdentity).boot_id)) -eq 'verify-binding') {
        $restarts = 1 # this driver set has already crossed its shutdown boundary
    }
    $isEfiCksTakeoverPlan = ($action.action -eq 'install' -and [string]$state.phase -eq 'efi-cks-pending' -and
        $state.PSObject.Properties['package_version'] -and [string]$state.package_version -and ([string]$state.package_version -ne $packageVersion))
    $willAbandonEfiCks = ([string]$state.phase -eq 'efi-cks-pending') -and (
        [bool]$NoEfiStage -or
        ($isEfiCksTakeoverPlan -and -not ($script:EfiStageSelected -and $script:HasFullCksKit -and $script:EfiStagePayload))
    )
    $abandonEfiUnderSecureBoot = ($willAbandonEfiCks -and $script:SecureBoot -eq 'on')
    $needsPhase1TrustRestart = ($state.phase -in @('new', 'recovered-for-uninstall', 'efi-cks-pending', 'efi-revert-pending', 'testsigning-pending') -and -not $script:TestSigningActive -and $script:KernelTrust.route -ne 'custom-kernel-signers')
    $needsPhase1EfiCksRestart = ($state.phase -in @('new', 'recovered-for-uninstall', 'efi-cks-pending') -and $script:EfiStageSelected -and $script:HasFullCksKit -and $script:EfiStagePayload -and $script:KernelTrust.route -ne 'custom-kernel-signers')
    if ($abandonEfiUnderSecureBoot) { $restarts += 2 }
    elseif ($needsPhase1TrustRestart -or $needsPhase1EfiCksRestart -or ($willAbandonEfiCks -and -not $script:TestSigningActive)) { $restarts++ }
}
$script:PlannedRestarts = $restarts
$firmwareSource = $(if (-not $FirmwareDir) { 'download' } elseif (Test-SamePath $FirmwareDir (Join-Path $package 'firmware')) { 'package-folder' } else { 'folder' })
$notes = @(Get-ChildItem -LiteralPath $package -File -Filter 'RELEASE-NOTES*.md' -ErrorAction SilentlyContinue | ForEach-Object { $_.Name })
# This package's own compatibility record (compatibility.ps1). Phase 1 only reports it; a rollback admits a package
# only when it verifies (G-RB, Ph 3).
$compat = $null
if ($action.action -ne 'verify' -and $script:Manifest) {
    try { $cv = Test-CompatibilityRecord -PackageRoot $package -CheckedManifest $script:Manifest -FamilyId $script:TargetFamilyId; $compat = [ordered]@{ ok = $cv.ok; reasons = @($cv.reasons) }; if (-not $cv.ok) { Write-Log "   compatibility record: $($cv.detail)" } } catch { Write-Log "   compatibility record: $($_.Exception.Message)" }
}
if($legacyRollback) {
    $script:RollbackTarget=Get-LegacyRollbackTarget -PackageRoot $package -FirmwareDir $FirmwareDir -FamilyId $script:TargetFamilyId
    $refusal = if ($early) { Get-LegacyRollbackStateRefusal $early } else { Get-LegacyRollbackStateRefusal ([pscustomobject]@{}) }
    if (-not $refusal -and -not $script:DryRunMode) { $refusal = Get-LegacyRollbackOwnerRefusal $script:DriverOwner $early }
    if ($refusal) { throw $refusal }
}
Write-EngineEvent 'decision' ([ordered]@{ action = $action.action; message = $action.message; installed_version = $installedVersion; package_version = $packageVersion; phase = [string]$state.phase
    consents = @($consents); consents_given = [ordered]@{ test_signing = [bool]$AcceptTestSigning; bitlocker = $BitLocker }; restarts = $restarts
    firmware_source = $firmwareSource; firmware_dir = $FirmwareDir; notes = @($notes); secure_boot = $script:SecureBoot; bitlocker = $script:BitLockerState
    compatibility = $compat; system_tuning = [bool]$ApplySystemTuning; driver_owner = (Get-DriverOwnerKey $script:DriverOwner)
    efi_stage = [bool]$script:EfiStageSelected; efi_cks_code52 = [bool]$script:EfiStagePlan.cks_code52; efi_requires_reset_warning = [bool]$script:EfiStagePlan.requires_reset_warning
    efi_route_reason = [string]$script:EfiStagePlan.reason; efi_disks = @($script:EfiDiskChoices); efi_selected_disk = [int]$script:EfiSelectedDisk
    # The two shortcut answers this run would act on (the command line, or the answer an earlier run of the same
    # install saved). The setup window opens its two boxes on them, so the run after a restart and a repair run
    # state the answer the tester gave, not the default (interfaces-setup.md A2).
    start_menu_shortcut = (-not [bool]$NoStartMenuShortcut); desktop_shortcut = (-not [bool]$NoDesktopShortcut)
    wallpaper = (-not [bool]$NoWallpaper)
    # The start-screen picture the box opens on: the stated answer, or the one the installed driver carries, so an
    # upgrade shows the person their own earlier choice and keeps it when they leave the box alone.
    # BD-191: the override of the shared state, else the top-level value an earlier install wrote.
    boot_logo = $($blr = Read-BootLogoReadings -Cli (Join-Path $InstallRoot 'tools\bc250kmd_cli.exe')
        Get-BootLogoChoice -Stated $bootLogoStated -Current $blr.current -Legacy $blr.legacy) })
Write-SystemTuningPlan -Selected ([bool]$ApplySystemTuning) -Manifest $script:Manifest
if ($action.action -in @('install', 'upgrade', 'repair', 'resume')) {
    $impact = Get-InstallSettingsImpact
    Write-Info ("settings: {0} kept as changed by you, {1} updated to a new default, {2} added, {3} unchanged, {4} from the command line, {5} reopened after the driver closed them, {6} left closed by the driver, {7} kept as you asked for them" -f $impact.summary.kept, $impact.summary.updated, $impact.summary.added, $impact.summary.unchanged, $impact.summary.command, $impact.summary.reopened, $impact.summary.driver_closed, $impact.summary.chosen)
    foreach ($row in @($impact.rows | Where-Object { $_.decision -ne 'same' })) { Write-Log ("   setting {0}\{1}: {2} {3} -> {4}{5}" -f $row.group, $row.name, $row.decision, (Format-RegistryValue $row.current), (Format-RegistryValue $row.value), $(if ($row.closure) { " ($($row.closure))" } else { '' })) }
    foreach ($row in @($impact.rows | Where-Object { $_.decision -eq 'driver-closed' })) { Write-Info "$($row.name) stays as the driver left it: $($row.closure). Remedy: run install.cmd -Repair." }
    Write-EngineEvent 'settings-plan' ([ordered]@{ summary = $impact.summary; rows = @($impact.rows) })
}
# BD-089: the files that the release installed here left, and this package does not install any more. The manifest in
# the install root is that release's own manifest (the installer copies it with the payload), so its files are known by
# name and by SHA256. Read here, before any change, so that the plan of this run already names every removal; the
# files stage below removes them before the new payload is copied. A file whose bytes are not the ones that release
# installed was changed after it, so it stays and is reported. A manifest that does not parse removes nothing.
$script:OrphanRows = @()
if ($action.action -in @('install', 'upgrade', 'repair', 'resume')) {
    $installedManifestPath = Join-Path $InstallRoot 'manifest.json'
    $installedManifest = $null
    if (Test-Path -LiteralPath $installedManifestPath -PathType Leaf) {
        try { $installedManifest = Get-Content -LiteralPath $installedManifestPath -Raw | ConvertFrom-Json }
        catch { Write-Warn2 "$installedManifestPath does not parse ($($_.Exception.Message)): the files of the release installed there are not examined, and none of them is removed" }
    }
    if ($installedManifest -and $script:Manifest) {
        try { $script:OrphanRows = @(Resolve-OrphanFilePlan (Get-OrphanFilePlan -PreviousManifest $installedManifest -NewManifest $script:Manifest -InstallRoot $InstallRoot)) }
        catch { Write-Warn2 "the files of the release installed in $InstallRoot were not examined ($($_.Exception.Message)): none of them is removed" }
        # The D3D9 stub of the earlier releases is not a row here: the stub step of the files stage takes it away by
        # the uninstaller's rule (whatever its bytes, unless it was there before the first install of ours).
        $stubPaths = @(Get-LegacyStubPaths | ForEach-Object { $_.path.ToLowerInvariant() })
        $script:OrphanRows = @($script:OrphanRows | Where-Object { $stubPaths -notcontains ([string]$_.path).ToLowerInvariant() })
        $takeAway = @($script:OrphanRows | Where-Object { $_.state -eq 'remove' })
        $changed = @($script:OrphanRows | Where-Object { $_.state -eq 'changed' })
        $gone = @($script:OrphanRows | Where-Object { $_.state -eq 'absent' })
        Write-Info ("files of the installed release $(if ($installedManifest.version) { [string]$installedManifest.version } else { 'of unknown version' }) that $packageVersion does not install: $(@($script:OrphanRows).Count)" +
            " ($($takeAway.Count) to remove, $($changed.Count) changed after that install and kept, $($gone.Count) already gone)")
        foreach ($row in $takeAway) { Write-Info "to remove in the files stage: $($row.path) (installed by $($row.from_version))" }
        foreach ($row in $changed) { Write-Warn2 "kept: $($row.path) was installed by $($row.from_version) and is not in this release, but its bytes are not the ones that release installed. Remove it by hand if you do not want it." }
    }
}
$script:EngineConsents = @($consents)
if ($Plan) {
    Write-Host ''
    Write-Host "Plan: $($action.action); restarts: $restarts; firmware: $firmwareSource. Nothing was changed." -ForegroundColor Green
    if ($action.action -in @('install', 'upgrade', 'repair', 'resume')) {
        if ($script:KernelTrust.route -eq 'custom-kernel-signers') {
            if ($script:EfiStagePlan -and ($script:EfiStagePlan.cks_code52 -or $script:EfiStagePlan.requires_reset_warning)) {
                Write-Host '      WARNING: Custom Kernel Signers is active, but the driver is blocked with Code 52. On an existing Windows installation, run "Reset this PC" or a fresh install from Nagi Windows 11 USB before Windows trusts the driver without Test Mode (or disable Nagi EFI and turn Secure Boot off to return to Test Mode).' -ForegroundColor Yellow
            } else {
                Write-Host '      Windows test mode stays off: the signed Code Integrity policy of this PC lets Windows load the driver.' -ForegroundColor White
            }
        } elseif ($script:EfiStageSelected -and $script:HasFullCksKit -and $script:EfiStagePayload) {
            Write-Host '      Nagi EFI starts before Windows to enable TPM 2.0, Secure Boot, IOMMU, and full CPU cores. Windows test mode stays off.' -ForegroundColor White
            if ($script:EfiStagePlan -and ($script:EfiStagePlan.cks_code52 -or $script:EfiStagePlan.requires_reset_warning)) {
                Write-Host '      WARNING: on an existing Windows installation, switching to Nagi EFI + Custom Kernel Signers requires "Reset this PC" or a fresh install from Nagi Windows 11 USB before Windows trusts the driver without Test Mode.' -ForegroundColor Yellow
            }
            Write-Host ('      ' + (Get-BitLockerPlan -State $script:BitLockerState -Requested $BitLocker -Restarts $restarts).message) -ForegroundColor White
        } elseif ($script:TestSigningActive) {
            Write-Host '      Windows test mode stays on: Nagi EFI and the Code Integrity policy are not staged.' -ForegroundColor White
        } elseif ($state.phase -in @('new', 'recovered-for-uninstall')) {
            # What the install changes about the way Windows starts, as information: the console says the same as the
            # setup window's plan screen, and neither asks for an answer.
            Write-Host '      Windows test mode is turned on, and "Test Mode" then shows on the desktop. Uninstall turns it off again.' -ForegroundColor White
            Write-Host ('      ' + (Get-BitLockerPlan -State $script:BitLockerState -Requested $BitLocker -Restarts $restarts).message) -ForegroundColor White
        }
    }
    # Smart App Control on or in evaluation: the run turns it off (Invoke-SmartAppControlOff), and the plan says so.
    if ($action.action -in @('install', 'upgrade', 'repair', 'resume') -and $script:SacState -in @('on', 'evaluation')) {
        Write-Host ('      ' + $script:SacTurnOffText) -ForegroundColor White
    }
    Exit-Engine -Code 0 -Outcome 'planned' -MessageId 'result.planned'
}
# A consent the window did not give still stops a window run before any change. The list is empty today (nothing is
# asked for any more), so this gate passes every install; it stays because the engine contract carries the field and
# because a future change that really needs an answer must not be able to slip past the window.
if ($script:GuiMode -and $consents.Count) {
    $missing = @($consents)
    $script:EngineConsents = $missing
    Exit-Engine -Code 4 -Outcome 'needs-consent' -MessageId 'result.needs-consent' -Detail "missing: $($missing -join ', ')"
}
# ---- the extras: llama.cpp, Ollama, and the models -------------------------------------------------------------
# The questions are asked here, before any change, and the answers are saved with the install inputs: the run after a
# restart starts from RunOnce without a console and takes them from the state. Nothing is downloaded yet; the
# components stage at the end of phase 2 gets the files, after the driver is in place.
if ($action.action -in @('install', 'upgrade', 'repair', 'resume')) {
    if ($script:ComponentProblems.Count) {
        Write-Warn2 "the extras of this package cannot be read ($($script:ComponentProblems -join '; ')): none of them is offered. The driver installs as usual."
    }
    # A run that can neither ask nor install an extra does not open the stage at all: the setup window has no control
    # for the extras, and what its command line did not name is not consented (components.ps1, Resolve-*Request).
    # An unbound [string[]] parameter of a script is $null, and @($null) has one element, so the ids are counted
    # after the empty ones are dropped.
    $namedExtras = @(@(@($Components) + @($Models)) | Where-Object { [string]$_ })
    $mayChooseExtras = (-not $script:GuiMode) -or ($namedExtras.Count -gt 0)
    if ($null -ne $script:ComponentsManifest -and $null -eq $installInputs.components -and $mayChooseExtras) {
        Enter-Stage 'extras' 'Extras: llama.cpp, Ollama, models'
        $req = Resolve-ComponentRequest -Manifest $script:ComponentsManifest -Requested $Components -NoComponents ([bool]$NoComponents) -CanAsk (-not $script:GuiMode) -DefaultsWithoutAsking $false
        foreach ($u in @($req.unknown)) { Write-Warn2 "-Components names '$u', which this release does not have: it is not installed" }
        # The prerequisites of the extras (components.ps1), read before the question: an extra whose prerequisite this
        # package cannot install is refused like an extra without a pin. A run that installs no extra reads nothing.
        $prerequisites = $null
        if ($req.mode -ne 'none') { $prerequisites = Read-ComponentPrerequisites -Manifest $script:ComponentsManifest -PackageRoot $package }
        $rows = @(Get-ComponentRows $script:ComponentsManifest $prerequisites)
        $chosen = @()
        if ($req.mode -eq 'ask') { $chosen = @(Read-ComponentChoice -Manifest $script:ComponentsManifest -Rows $rows) }
        else { $chosen = @($req.ids) }
        # A component without a usable pin in this package, or with a prerequisite this package cannot install, is
        # never installed, whatever the switch asked for.
        $refused = @($rows | Where-Object { $_.refused -and (@($chosen) -contains $_.id) })
        foreach ($r in $refused) { Write-Warn2 "$([string]$r.component.title) cannot be installed from this package: $($r.refused). It is skipped." }
        $refusedIds = @($refused | ForEach-Object { $_.id })
        $chosen = @($chosen | Where-Object { $refusedIds -notcontains $_ })
        $installInputs.components = @($chosen)
        if (@($chosen).Count) { Write-Info "extras to install: $(@($chosen) -join ', ')" } else { Write-Info 'extras: none' }
        foreach ($line in @(Get-ComponentPrerequisiteLines -Manifest $script:ComponentsManifest -ComponentIds @($chosen) -Prerequisites $prerequisites)) { Write-Info $line }
        $offered = @()
        foreach ($id2 in @($chosen)) {
            $c2 = Get-ComponentById $script:ComponentsManifest $id2
            if ($null -eq $c2) { continue }
            foreach ($m2 in @($c2.models)) { if (@($offered) -notcontains [string]$m2) { $offered += [string]$m2 } }
        }
        $mreq = Resolve-ModelRequest -Manifest $script:ComponentsManifest -Requested $Models -NoModels ([bool]$NoModels) -CanAsk (-not $script:GuiMode) -ComponentIds @($chosen)
        foreach ($u in @($mreq.unknown)) { Write-Warn2 "-Models names '$u', which this release does not offer: it is skipped" }
        foreach ($u in @($mreq.unusable)) { Write-Warn2 "-Models names '$u', which none of the chosen extras can use: it is skipped" }
        $modelsChosen = @()
        $chosenComponents = @(foreach ($id3 in @($chosen)) { Get-ComponentById $script:ComponentsManifest $id3 })
        if ($mreq.mode -eq 'ask') { $modelsChosen = @(Read-ModelChoice -Manifest $script:ComponentsManifest -Offered $offered -Components $chosenComponents) }
        else { $modelsChosen = @($mreq.ids) }
        $installInputs.models = @($modelsChosen)
        if (@($modelsChosen).Count) {
            $modelsDir = [string]$script:ComponentsManifest.models_dir
            Write-Info "models to download into $modelsDir`: $(@($modelsChosen) -join ', ')"
            foreach ($id4 in @($modelsChosen)) {
                $m4 = Get-ComponentModelById $script:ComponentsManifest $id4
                if ($null -eq $m4) { continue }
                $cost = Get-ModelCostText $m4 @(@($chosenComponents) | Where-Object { (Get-ComponentModelRoute $_) -eq 'gguf' }) `
                                              @(@($chosenComponents) | Where-Object { (Get-ComponentModelRoute $_) -eq 'pull' })
                if ($cost) { Write-Info "    $([string]$m4.title): $cost" }
            }
        } else { Write-Info 'models: none (you can download one later; the documents say how)' }
        # The component zips and the model files may come from two different folders (a prepared folder keeps them
        # in components\ and models\), so each is checked against the folder it is actually read from.
        if ($ComponentDir -or $ModelDir) {
            $bad = @()
            if ($ComponentDir) { $bad += @(Test-ComponentSetDir $script:ComponentsManifest @($chosen) $ComponentDir) }
            if ($ModelDir) { $bad += @(Test-ModelSetDir $script:ComponentsManifest @($modelsChosen) $ModelDir) }
            elseif (@($modelsChosen).Count) { $bad += "no prepared folder holds the models: they are downloaded" }
            $where = @(@($ComponentDir, $ModelDir) | Where-Object { $_ } | Select-Object -Unique) -join ' and '
            if ($bad.Count) { Write-Warn2 "$where`: $($bad -join '; '). What is missing there is downloaded instead." }
        }
    } elseif ($null -ne $script:ComponentsManifest -and $null -ne $installInputs.components) {
        Write-Info "extras from the first run of this install: $(if (@($installInputs.components).Count) { @($installInputs.components) -join ', ' } else { 'none' }); models: $(if (@($installInputs.models).Count) { @($installInputs.models) -join ', ' } else { 'none' })"
    }
}
Set-CancelAvailable $true 'before-changes'
Invoke-CancelPoint 'before-changes'

# ---- Smart App Control off ---------------------------------------------------------------------------------------
# The first change of an install, an upgrade, a repair or a resume, before the first program of ours that Smart App
# Control blocks (the state worker amdgpu-state-installer.exe, the INF staging and the installed programs): the
# preflight read on or evaluation, and the plan said that it is turned off (common.ps1, Disable-SmartAppControl).
# A change that does not hold stops the run here, before any program of ours, with the steps to do it by hand: the
# same refusal and help card as the preflight check before 2026-11-04 (smartappcontrol.not-off).
function Invoke-SmartAppControlOff {
    if ($script:SacState -notin @('on', 'evaluation')) { return }
    Write-Step 'Smart App Control'
    $desc = "turn Smart App Control off ($($script:SacState) now): CI\Policy VerifiedAndReputablePolicyState = 0 (DWORD), CiTool.exe --refresh --json, and the value read back"
    Write-Info $script:SacTurnOffText
    # A dry run changes nothing; with AMDGPU_WDDM_TEST_SAC it walks the stand-ins of Disable-SmartAppControl instead.
    if ($script:DryRunMode -and -not $env:AMDGPU_WDDM_TEST_SAC) { Invoke-Change $desc { } | Out-Null; return }
    $off = $null
    if ($script:DryRunMode) { [void](Invoke-Change $desc { }); $off = Disable-SmartAppControl }
    else { $off = Invoke-Change $desc { Disable-SmartAppControl } }
    if ($off.ok) { Write-Info "Smart App Control is off: $($off.detail)"; $script:SacState = 'off'; return }
    Write-Fail "Smart App Control did not turn off: $($off.detail)"
    Write-Host ''
    Write-Host "The installer stopped before any program of the driver ran. Turn Smart App Control off by hand: $($script:SacSteps). Then run the installer again." -ForegroundColor Red
    $script:EngineFailedChecks = @('smartappcontrol.not-off')
    Exit-Engine -Code 2 -Outcome 'refused' -MessageId 'result.preflight-refused' -Detail "Smart App Control: the change to off did not hold ($($off.detail)). Turn it off by hand: $($script:SacSteps)."
}
function Write-EfiResetWarningOnce {
    if ([bool](Get-Variable -Scope Script -Name ResetWarningShown -ValueOnly -ErrorAction SilentlyContinue)) { return }
    $efiPlan = Get-Variable -Scope Script -Name EfiStagePlan -ValueOnly -ErrorAction SilentlyContinue
    if (-not $efiPlan) { return }
    $isCks52 = ($efiPlan.PSObject.Properties['cks_code52'] -and [bool]$efiPlan.cks_code52)
    $needsWarn = ($efiPlan.PSObject.Properties['requires_reset_warning'] -and [bool]$efiPlan.requires_reset_warning)
    if (-not ($needsWarn -or $isCks52)) { return }
    if ($isCks52) {
        Write-Warn2 'Custom Kernel Signers is active, but the driver is blocked with Code 52. On an existing Windows installation, run "Reset this PC" or a fresh install from Nagi Windows 11 USB before Windows trusts the driver without Test Mode (or disable Nagi EFI and turn Secure Boot off to return to Test Mode).'
    } else {
        Write-Warn2 'Nagi EFI + Custom Kernel Signers on an existing Windows installation requires "Reset this PC" or a fresh install from Nagi Windows 11 USB before Windows trusts the driver without Test Mode.'
    }
    $script:ResetWarningShown = $true
}
if ($action.action -in @('install', 'upgrade', 'repair', 'resume')) { Write-EfiResetWarningOnce }
if ($action.action -in @('install', 'upgrade', 'repair', 'resume')) { Invoke-SmartAppControlOff }

$efiCksTakeover = $false
switch ($action.action) {
    'already' {
        if ($efiRecovery.Action -ne 'rollback') {
            if ($efiRecovery.Action -eq 'promote') { Write-Info 'Run verify.cmd on the original ASRock BC-250 to confirm the pending EFI stage.' }
            Write-Host $action.message -ForegroundColor White
            Exit-Engine -Code 0 -Outcome 'already' -MessageId 'result.already'
        }
    }
    'verify' { Write-Host "[dry run] $packageVersion is installed and waits for its restart: a real run verifies it (verify.cmd)." -ForegroundColor DarkYellow; Exit-Engine -Code 0 -Outcome 'completed' -MessageId 'result.dry-run-verify' }
    { $_ -in @('upgrade', 'repair') } {
        # Phase 2 again over the installed release: unchanged files are kept, the rest replaced, registry values,
        # task and Release\Version rewritten, RunOnce verify armed again. Phase 1 (test signing) is done already.
        Write-Step $action.message
        Write-Host "   $($action.message)" -ForegroundColor White
        Set-StateValue $state 'previous_package_version' $installedVersion
        Set-StateValue $state 'package_version' $packageVersion
    }
    'resume' { Write-Step $action.message }
    'install' {
        $was = Set-InstallPackage $state $packageVersion
        if ($was) {
            if ($state.phase -eq 'efi-cks-pending') {
                $efiCksTakeover = $true
                Write-Info "this package ($packageVersion) takes over the unfinished EFI+CKS installation of $was; re-running Phase 1 with this package"
            } else {
                Write-Info "this package ($packageVersion) takes over the unfinished installation of $was (phase $($state.phase)); test signing is finished first as before"
            }
        }
    }
}
# Saved with the state before any step that can end in a restart, for an install, an upgrade and a repair alike.
Save-InstallInputs $state $installInputs
$inputText = @()
if ($FirmwareDir) { $inputText += "-FirmwareDir $FirmwareDir" }
if ($EfiTargetDisk -ge 0) { $inputText += "-EfiTargetDisk $EfiTargetDisk" }
foreach ($k in @($commandLineParameters.Keys | Sort-Object)) { $inputText += "-$k $($commandLineParameters[$k])" }
$inputText += @($installInputs.switches | ForEach-Object { "-$_" })
if ($inputText.Count) { Write-Info "options of this install, kept until it completes: $($inputText -join ' ')" }

# ---- phase 1: test signing -------------------------------------------------------------------------------------
$script:TestSigningDisabledInRun = $false
function Disable-TestSigningForCks([string]$Reason) {
    if ($script:TestSigningDisabledInRun) { return }
    if (-not ($script:TestSigningConfigured -or $script:TestSigningActive)) { return }
    Invoke-Change "bcdedit /set '{current}' testsigning off ($Reason)" {
        $n = Invoke-Native bcdedit.exe @('/set', '{current}', 'testsigning', 'off')
        if ($n.code -ne 0) { Write-Warn2 "bcdedit testsigning off returned $($n.code): $($n.text)" }
        else { $script:TestSigningDisabledInRun = $true }
    } | Out-Null
    if ($script:DryRunMode) { $script:TestSigningDisabledInRun = $true }
}

function New-RestorePoint {
    Invoke-Change 'create a System Restore point "amdgpu-wddm before install" (only if System Protection is on)' {
        try { Checkpoint-Computer -Description 'amdgpu-wddm before install' -RestorePointType MODIFY_SETTINGS -ErrorAction Stop; Write-Info 'restore point created' }
        catch { Write-Warn2 "no restore point: $($_.Exception.Message)" }
    } | Out-Null
    Set-StateValue $state 'restore_point_attempted' (-not $script:DryRunMode)
}

if ($state.phase -eq 'efi-revert-pending') {
    if ($script:SecureBoot -eq 'on') {
        Write-Fail 'Secure Boot is still on after reverting the BC-250 EFI stage: Windows cannot enable test signing while Secure Boot is enabled. Turn Secure Boot off in BIOS setup, then run install.cmd -NoEfiStage again.'
        Exit-Engine -Code 5 -Outcome 'failed' -MessageId 'result.testsigning-secureboot' -Detail 'Secure Boot is still on after reverting BC-250 EFI stage'
    }
    Write-Info 'EFI stage revert confirmed on this boot (Secure Boot is off); continuing on the test-signing path'
    Save-Phase 'new'
}

$revertedPendingEfiStage = $false
$pendingCks = $state.phase -eq 'efi-cks-pending'
$abandonPendingEfiCks = $efiRecovery.Action -eq 'rollback' -or ($pendingCks -and -not $efiRecovery.Action -and (
    [bool]$NoEfiStage -or
    ($efiCksTakeover -and -not ($script:EfiStageSelected -and $script:HasFullCksKit -and $script:EfiStagePayload))
))
if (-not $efiRecovery.Valid) {
    Write-Warn2 $efiRecovery.Warning
    $script:EfiStageSelected = $false
    $script:EfiStagePhase2 = $false
    if ($pendingCks) { Save-Phase 'new' }
} elseif (($pendingCks -or $efiRecovery.Action) -and -not $script:EfiBoardDecision.Allowed) {
    Write-Warn2 $script:EfiBoardDecision.Warning
    if (-not $efiRecovery.Action) {
        if ($abandonPendingEfiCks) { Set-StateValue $state 'efi_deferred' 'rollback' }
        elseif ($state.efi_stage.boot_entry_pending -and $state.efi_stage.media_route -ne 'mbr-usb') {
            Set-StateValue $state 'efi_deferred' 'promote'
        }
    }
    $script:EfiStageSelected = $false
    $script:EfiStagePhase2 = $false
    if ($pendingCks) { Save-Phase 'new' }
} elseif ($abandonPendingEfiCks) {
    $abandonWhy = $(if ($efiRecovery.Action) { 'deferred removal' } elseif ([bool]$NoEfiStage) { '-NoEfiStage requested' } else { 'takeover package does not stage EFI+CKS' })
    Write-Info "EFI stage: $abandonWhy"
    if ($efiRecovery.HasStage) {
        $revertDisk = [int]$state.efi_stage.disk_number
        # A retry must use the recorded disk and the same operation, even if a
        # restart interrupts cleanup after it starts but before the next save.
        if (-not $script:DryRunMode -and $efiRecovery.Action -ne 'rollback') {
            Set-StateValue $state 'efi_deferred' 'rollback'
            Save-InstallState $state
        }
        $revRes = $null
        $revErr = $null
        try {
            $revDesc = "revert pending EFI stage boot entry and stage files before switching to test signing ($abandonWhy)"
            if ($script:DryRunMode) {
                [void](Invoke-Change $revDesc { })
                $revRes = Invoke-EfiStageRevert -ConfirmRemoveTpmState $false -TargetDisk $revertDisk -DryRun $true
            } else {
                $revRes = Invoke-Change $revDesc {
                    Invoke-EfiStageRevert -ConfirmRemoveTpmState $false -TargetDisk $revertDisk -DryRun $false
                }
            }
        } catch {
            $revErr = $_.Exception.Message
        }
        if ($revErr -or -not $revRes -or $revRes.ok -isnot [bool] -or -not $revRes.ok) {
            $whyRev = $(if ($revErr) { $revErr } elseif ($revRes -and $revRes.refusal) { [string]$revRes.refusal } else { 'EFI stage revert did not succeed' })
            Write-Fail "EFI stage revert failed while abandoning efi-cks-pending: $whyRev"
            Exit-Engine -Code 5 -Outcome 'failed' -MessageId 'result.efi-stage-failed' -Detail $whyRev
        }
        if (-not $script:DryRunMode) {
            Set-StateValue $state 'efi_stage' $null
            Set-StateValue $state 'efi_deferred' $null
            if (-not $pendingCks) { Save-InstallState $state }
        }
    }
    $revertedPendingEfiStage = $pendingCks
    $NoEfiStage = [switch]$true
    $EfiStage = [switch]$false
    $script:EfiStageSelected = $false
    $script:EfiStagePhase2 = $false
    if ($pendingCks -and $null -ne $installInputs) {
        $nextSwitches = @(@($installInputs.switches) | Where-Object { $_ -ne 'EfiStage' })
        if ($nextSwitches -notcontains 'NoEfiStage') { $nextSwitches += 'NoEfiStage' }
        $installInputs.switches = $nextSwitches
        Save-InstallInputs $state $installInputs
    }
    if ($pendingCks) { Save-Phase 'new' }
} elseif ($state.phase -eq 'efi-cks-pending' -and $efiCksTakeover) {
    Save-Phase 'new'
}

# A person who starts setup has seen whose driver it replaces. A run after a restart replaces only that one
# (Get-DriverOwnerCheck), until a person answers again on the plan screen.
if ($action.action -eq 'already') {
    Write-Host $action.message -ForegroundColor White
    Exit-Engine -Code 0 -Outcome 'already' -MessageId 'result.already'
}
if ($SeenDriverOwner -or -not $LogonContinuation) { Set-StateValue $state 'accepted_driver_owner' (Get-DriverOwnerKey $script:DriverOwner) }
if ($state.phase -in @('new', 'recovered-for-uninstall')) {
    Enter-Stage 'test-signing' 'Phase 1: save state, restore point, kernel trust'
    Set-StateValue $state 'previous_service' $script:DeviceService
    Set-StateValue $state 'previous_testsigning' $script:TestSigningConfigured
    Set-StateValue $state 'install_root' $InstallRoot
    Set-StateValue $state 'package_version' $script:Manifest.version
    New-RestorePoint
    Set-StateValue $state 'kernel_trust_route' $(if ($revertedPendingEfiStage) { 'testsigning' } else { [string]$script:KernelTrust.route })
    if ($script:KernelTrust.route -eq 'custom-kernel-signers' -and -not $revertedPendingEfiStage) {
        Write-Info "Secure Boot is on and a signed Code Integrity policy is active: no test signing, no restart before the install ($($script:KernelTrust.policy_name))"
        if ($script:TestSigningConfigured -or $script:TestSigningActive) {
            Disable-TestSigningForCks 'Custom Kernel Signers is active'
        }
        Set-StateValue $state 'testsigning_set_by_installer' $false
        # The phase name is the one older states know: phase 2 starts from it on both routes.
        Save-Phase 'testsigning-active'
    } elseif ($script:TestSigningActive -and -not ($script:EfiStageSelected -and $script:HasFullCksKit -and $script:EfiStagePayload)) {
        Write-Info 'test signing is already active in this boot: no restart needed before the install'
        Set-StateValue $state 'testsigning_set_by_installer' $false
        Save-Phase 'testsigning-active'
    } else {
        # Recheck before the boot change (Nagi EFI + CKS or test signing); preparation may have taken long enough for protection to change.
        $script:BitLockerState = Get-BitLockerState
        $blPlan = Get-BitLockerPlan -State $script:BitLockerState -Requested $BitLocker -Restarts $(if ($script:PlannedRestarts) { $script:PlannedRestarts } else { 2 })
        Write-Info $blPlan.message
        if ($blPlan.action -eq 'suspend') {
            Invoke-Change "suspend BitLocker on $($env:SystemDrive) for $($blPlan.reboots) restart(s)" {
                Suspend-BitLocker -MountPoint $env:SystemDrive -RebootCount $blPlan.reboots -ErrorAction Stop | Out-Null
                # A suspension that did not take hold is the one case that still stops the install: the boot options
                # are not touched, so Windows cannot ask for a recovery key the person may not have.
                if (Test-BitLockerConsentRequired (Get-BitLockerState)) { throw 'BitLocker suspension could not be verified; boot options were not changed.' }
            } | Out-Null
        }
        if ($blPlan.action -ne 'none') { Set-StateValue $state 'bitlocker' $(if ($blPlan.action -eq 'suspend') { 'Suspend' } elseif ($blPlan.action -eq 'have-key') { 'HaveKey' } else { 'unknown' }) }
        if ($revertedPendingEfiStage -and $script:SecureBoot -eq 'on') {
            # Windows latches UEFI SecureBoot=1 for the entire running boot, so bcdedit /set testsigning on
            # fails with "protected by Secure Boot policy" until the computer restarts out of the reverted EFI stage.
            Write-Host ''
            Write-Host '   BC-250 EFI stage has been reverted, but Secure Boot stays latched on for this boot.' -ForegroundColor White
            Write-Host '   Restart once to exit Secure Boot; the installer will then enable test signing automatically.' -ForegroundColor White
            Initialize-Closure
            Set-CancelAvailable $false 'efi-revert'
            Save-Phase 'efi-revert-pending'
            Set-ResumeAtLogon 'continue'
            Request-Restart 'restart once to exit the reverted BC-250 EFI stage before enabling test signing.' 'restart.efi-revert'
            if (-not $script:DryRunMode) { Exit-Engine -Code 0 -Outcome 'restart-required' -MessageId 'result.restart-efi-revert' }
            Write-Info '(dry run: phase 2 is shown as it would run after exiting the reverted EFI stage and enabling test signing)'
            Save-Phase 'testsigning-active'
            Set-CancelAvailable $true 'phase-2'
        } elseif ($script:EfiStageSelected -and $script:HasFullCksKit -and $script:EfiStagePayload) {
            # Default clean-system route: stage Nagi EFI (8C/16T + TPM 2.0 + IOMMU + Secure Boot enforce/sb.windows=1)
            # and the signed Custom Kernel Signers policy (.cip) right in Phase 1 so the very first restart boots
            # directly into Secure Boot + CKS with Windows test signing OFF.
            Write-Host ''
            Write-Host '   Setting up Nagi EFI with TPM 2.0, Secure Boot, IOMMU and Custom Kernel Signers (no Windows Test Mode).' -ForegroundColor White
            $p1ResetShown = [bool](Get-Variable -Scope Script -Name ResetWarningShown -ValueOnly -ErrorAction SilentlyContinue)
            $p1EfiPlan = Get-Variable -Scope Script -Name EfiStagePlan -ValueOnly -ErrorAction SilentlyContinue
            if (-not $p1ResetShown -and $p1EfiPlan -and (($p1EfiPlan.PSObject.Properties['requires_reset_warning'] -and [bool]$p1EfiPlan.requires_reset_warning) -or ($p1EfiPlan.PSObject.Properties['cks_code52'] -and [bool]$p1EfiPlan.cks_code52))) {
                Write-Warn2 'Nagi EFI + Custom Kernel Signers on an existing Windows installation requires "Reset this PC" or a fresh install from Nagi Windows 11 USB before Windows trusts the driver without Test Mode.'
                $script:ResetWarningShown = $true
            }
            $resolvedSbMode = if ($EfiSbMode) { $EfiSbMode } else { 'enforce' }
            $resolvedSbWindows = Resolve-EfiSbWindowsValue -ExplicitSbWindows $EfiSbWindows -EfiEnableBoot $true `
                -HasFullSbKit $true -SecureBoot ([string]$script:SecureBoot) -State $state -EspRoot $script:EfiStageProbeEspRoot
            $efiOpts = New-EfiStageOptions -CoreUnlock ($script:BoardFunctions -ccontains 'cores' -and -not [bool]$DisableCoreUnlock) `
                -PreOsTpm ($script:BoardFunctions -ccontains 'tpm' -and -not [bool]$DisablePreOsTpm) `
                -Iommu (-not [bool]$DisableIommu) -SbMode $resolvedSbMode -SbWindows $resolvedSbWindows
            $efiKeys = Get-EfiSecureBootKeyPayloads -KeysDir $EfiKeysDir
            Initialize-Closure
            Set-CancelAvailable $false 'efi-cks'
            $efiDesc = "install Nagi EFI + Custom Kernel Signers policy on ESP (disk=$($script:EfiSelectedDisk), sb.mode=$resolvedSbMode, sb.windows=$resolvedSbWindows)"
            $efiRes = $null
            if ($script:DryRunMode) {
                [void](Invoke-Change $efiDesc { })
                $efiRes = Invoke-EfiStageInstall -Payload $script:EfiStagePayload -Options $efiOpts -EnableBootEntry $true `
                    -PromoteBootEntry $true -EnableMbrUsbFallback $true -InstallCksPolicy $true -TargetDisk $EfiTargetDisk `
                    -EnrollKeys ([bool]$EnrollSecureBootKeys) -BitLockerMode $BitLocker -KeyPayloads $efiKeys -DryRun $true
            } else {
                $efiRes = Invoke-Change $efiDesc {
                    Invoke-EfiStageInstall -Payload $script:EfiStagePayload -Options $efiOpts -EnableBootEntry $true `
                        -PromoteBootEntry $true -EnableMbrUsbFallback $true -InstallCksPolicy $true -TargetDisk $EfiTargetDisk `
                        -EnrollKeys ([bool]$EnrollSecureBootKeys) -BitLockerMode $BitLocker -KeyPayloads $efiKeys -DryRun $false
                }
            }
            if (-not $efiRes -or -not $efiRes.ok) {
                $whyEfi = $(if ($efiRes -and $efiRes.refusal) { [string]$efiRes.refusal } else { 'Nagi EFI stage installation failed' })
                Write-Fail "Nagi EFI + CKS setup could not complete: $whyEfi"
                Exit-Engine -Code 5 -Outcome 'failed' -MessageId 'result.efi-stage-failed' -Detail $whyEfi
            }
            Write-Info "EFI stage: staged on $($efiRes.media_route) disk $($efiRes.disk_number) ($($efiRes.esp_identity)), firmware=$($efiRes.firmware_kind)"
            $phase1IsMbrUsb = ([string]$efiRes.media_route -eq 'mbr-usb')
            $phase1Layer2Ok = [bool]($efiRes.layer2 -and $efiRes.layer2.Ok)
            Set-StateValue $state 'efi_stage' ([ordered]@{
                version = $script:EfiStagePayload.Version
                media_route = $efiRes.media_route
                esp_identity = $efiRes.esp_identity
                disk_number = $efiRes.disk_number
                boot_entry_pending = [bool]($phase1Layer2Ok -and -not $phase1IsMbrUsb)
                boot_entry_permanent = $phase1Layer2Ok
                cks_policy_staged = [bool]($efiRes.cks_policy -and $efiRes.cks_policy.Ok)
                stage_guid = $(if ($efiRes.layer2) { $efiRes.layer2.StageGuid } else { $null })
                sb_windows = [string]$resolvedSbWindows
                load_options = $efiOpts.ToLoadOptions()
            })
            Write-EngineEvent 'efi-stage' ([ordered]@{ staged = $true; media_route = [string]$efiRes.media_route })
            $phase1SbArmed = ($script:SecureBoot -eq 'on') -or ([string]$resolvedSbWindows -eq '1')
            if ($phase1SbArmed) {
                if ($script:TestSigningConfigured -or $script:TestSigningActive) {
                    Disable-TestSigningForCks 'switching to Custom Kernel Signers'
                }
                Set-StateValue $state 'kernel_trust_route' 'custom-kernel-signers'
                Set-StateValue $state 'testsigning_set_by_installer' $false
            }
            Save-Phase 'efi-cks-pending'
            Set-ResumeAtLogon 'continue'
            Request-Restart 'Nagi EFI, Secure Boot, TPM 2.0, IOMMU and Custom Kernel Signers take effect at the next start.' 'restart.efi-cks'
            if (-not $script:DryRunMode) { Exit-Engine -Code 0 -Outcome 'restart-required' -MessageId 'result.restart-efi-cks' }
            Write-Info '(dry run: phase 2 is shown as it would run after the Nagi EFI + CKS restart)'
            Save-Phase 'testsigning-active'
            Set-CancelAvailable $true 'phase-2'
        } else {
            # No question here: a person who started this installer wants the driver, and the driver
            # needs the test mode. The two lines say what happens, and it happens. -AcceptTestSigning stays accepted so
            # that every script that passes it still runs; it changes nothing now.
            Write-Host ''
            Write-Host '   Windows is switched to TEST MODE, so that it can load this driver. Test mode lets Windows load' -ForegroundColor White
            Write-Host '   drivers signed with a test certificate, and shows "Test Mode" on the desktop. Uninstall turns it off.' -ForegroundColor White
            Write-Info ('test signing: turning it on' + $(if ($AcceptTestSigning) { ' (-AcceptTestSigning was given; it is not needed any more)' } else { '' }))
            # The continuation of this install runs after the restart from the staged closure. Its after-staging stop point
            # is the last one of phase 1: test signing, the state and RunOnce follow without a stop.
            Initialize-Closure
            Set-CancelAvailable $false 'test-signing'
            Invoke-Change "bcdedit /set '{current}' testsigning on" {
                $n = Invoke-Native bcdedit.exe @('/set', '{current}', 'testsigning', 'on')
                if ($n.code -ne 0) { throw "bcdedit failed: $($n.text)" }
            } | Out-Null
            Set-StateValue $state 'testsigning_set_by_installer' $true
            Save-Phase 'testsigning-pending'
            Set-ResumeAtLogon 'continue'
            Request-Restart 'test signing takes effect at the next start.' 'restart.test-signing'
            if (-not $script:DryRunMode) { Exit-Engine -Code 0 -Outcome 'restart-required' -MessageId 'result.restart-test-signing' }
            Write-Info '(dry run: phase 2 is shown as it would run after the restart)'
            Save-Phase 'testsigning-active'
            # The run after the restart is a new one that offers Cancel again until its own last stop point.
            Set-CancelAvailable $true 'phase-2'
        }
    }
}
if ($state.phase -eq 'efi-cks-pending') {
    if ($script:KernelTrust.route -ne 'custom-kernel-signers') {
        if (-not $script:DryRunMode) { Save-InstallState $state }
        Initialize-Closure
        Set-CancelAvailable $false 'continuation'
        Set-ResumeAtLogon 'continue'
        Write-Host 'Nagi EFI + Custom Kernel Signers is staged but not active in this boot yet: restart and boot via BC-250 EFI Stage. The installer continues after logon.' -ForegroundColor Yellow
        $script:EngineRestart = [ordered]@{ required = $true; reason_id = 'restart.efi-cks'; still_pending = $true; continuation = $script:Continuation }
        Exit-Engine -Code 5 -Outcome 'restart-required' -MessageId 'result.restart-efi-cks'
    }
    if ($script:TestSigningConfigured -or $script:TestSigningActive) {
        Disable-TestSigningForCks 'Custom Kernel Signers is active'
    }
    Set-StateValue $state 'kernel_trust_route' 'custom-kernel-signers'
    Set-StateValue $state 'testsigning_set_by_installer' $false
    Save-Phase 'testsigning-active'
}
if ($state.phase -eq 'testsigning-pending') {
    if (-not $script:TestSigningActive) {
        # This run's package and inputs are kept, and the run after the restart is this package's: a newer package
        # that took over an older one's phase 1 continues as itself, from its own closure.
        if (-not $script:DryRunMode) { Save-InstallState $state }
        Initialize-Closure
        Set-CancelAvailable $false 'continuation'
        Set-ResumeAtLogon 'continue'
        Write-Host 'Test signing is set but not active yet: restart the computer. The installer continues after you log on again (if it does not, run install.cmd again).' -ForegroundColor Yellow
        if ($script:SecureBoot -eq 'on') { Write-Host 'Secure Boot is on, so Windows ignores test signing. Turn it off in the BIOS setup.' -ForegroundColor Yellow }
        $script:EngineRestart = [ordered]@{ required = $true; reason_id = 'restart.test-signing'; still_pending = $true; continuation = $script:Continuation }
        Exit-Engine -Code 5 -Outcome 'restart-required' -MessageId $(if ($script:SecureBoot -eq 'on') { 'result.testsigning-secureboot' } else { 'result.testsigning-not-active' })
    }
    Save-Phase 'testsigning-active'
}

# ---- phase 2: install ------------------------------------------------------------------------------------------
Enter-Stage 'install' 'Phase 2: install'
if (-not $script:DryRunMode -and -not $script:TestSigningActive -and $script:KernelTrust.route -ne 'custom-kernel-signers') {
    Write-Fail 'test signing is not active'
    Exit-Engine -Code 5 -Outcome 'failed' -MessageId 'result.testsigning-not-active' -Detail 'phase 2 needs test signing in the running boot'
}
# The Vulkan loader (common.ps1, "the Vulkan loader"): LunarG's installer runs only when System32\vulkan-1.dll or
# SysWOW64\vulkan-1.dll is missing or older than the version the package carries, and only after its SHA-256 and its
# LunarG signature are checked. A loader of the same or a newer version stays as it is. The driver works without a
# loader for Direct3D and the desktop, so a loader that cannot be installed is a warning with its remedy, and verify
# reports it; it does not stop the installation (Invoke-VulkanLoaderStep catches every error of the step).
# The record goes into the state object only. state.json is not written here: at this point the object already
# holds the new package_version with the phase of phase 1, and a stop before phase 2 marks itself (InPhase2) would
# leave a state.json that reads as this version installed. The next Save-Phase writes the record with its phase.
$vkRecord = Invoke-VulkanLoaderStep -PackageRoot $package
if ($null -ne $vkRecord) { Set-StateValue $state 'vulkan_loader' $vkRecord }
Enter-Stage 'firmware' 'GPU firmware'
# Every step below can run again over its own result: files are compared by SHA256 and a file in use is replaced
# by rename, registry values and the task are overwritten, a staged driver set is checked after its restart.
# The firmware comes first: every install downloads it again (or takes it from -FirmwareDir) into a staging folder and
# checks each SHA256 before phase 2 changes anything, so a failed download leaves the computer and the phase as they
# were.
$fw = Get-TargetFirmware $script:Manifest.firmware
$driverStoreFirmware = Test-DriverStoreFirmware -Firmware $script:Manifest.firmware -FamilyId $script:TargetFamilyId
$driverStoreUmd = Test-DriverStoreUmdPackage $script:Manifest
$fwStaging = Join-Path $script:StateDir 'firmware-staging'
$fwFrom = $(if ($FirmwareDir) { "from $FirmwareDir" } else { "from linux-firmware $($fw.commit)" })
if ($script:DryRunMode) {
    foreach ($f in @($fw.files)) {
        Write-Info ('firmware {0}  SHA256 {1}' -f $f.name, ([string]$f.sha256).ToUpperInvariant())
        if ($FirmwareDir) { Write-Info "    $(Join-Path $FirmwareDir $f.name)" } else { foreach ($u in Get-FirmwareUrls $fw $f) { Write-Info "    $u" } }
    }
}
$fwStaged = Invoke-Change "get the $(@($fw.files).Count) GPU firmware files $fwFrom into $fwStaging and check each SHA256 (a file with another SHA256 stops the install before any change)" {
    Get-FirmwareStaged -Firmware $fw -Staging $fwStaging -FromDir $FirmwareDir
}
$hydrated = $null
if ($driverStoreFirmware -and -not $script:DryRunMode) {
    $hydrated = New-HydratedDriverPackage -Manifest $script:Manifest -PackageRoot $package -FirmwareDir $fwStaging -Parent $script:StateDir `
        -FamilyId $script:TargetFamilyId -InfName $script:TargetInfName -CatName $script:TargetCatName
}
try {
# The closure before the driver package, which can end this run in a restart (driver-pending-restart).
Initialize-Closure
# The last safe point: from here to the end of phase 2 a cancel would leave a half-installed driver.
Invoke-CancelPoint 'before-driver-install'
Set-CancelAvailable $false 'driver-install'
$script:InPhase2 = $true
if($legacyRollback) {
    $script:RollbackWorker=Join-Path $script:BridgeClosure 'payload\tools\amdgpu-state-installer.exe'
    Invoke-Change 'freeze current settings, disable the device persistently, capture final state and protect the rollback package identity' {
        # Read again right before the capture: the preflight is some minutes old here.
        $refusal = Get-LegacyRollbackOwnerRefusal (Read-DeviceDriverOwner -InstanceId $script:Device.DeviceID) $state
        if ($refusal) { throw $refusal }
        [void](Start-LegacyRollback -State $state -Target $script:RollbackTarget -Device $script:Device.DeviceID `
            -Worker $script:RollbackWorker -SourceInf (Get-DeviceDriverPackage -InstanceId $script:Device.DeviceID) -Save {param($s) Save-InstallState $s})
    } | Out-Null
}
if ($state.phase -notin @('testsigning-active')) { Write-Info "continuing an earlier run (phase $($state.phase)): finished steps are skipped" }
Enter-Stage 'files' 'Files'

$cer = Join-Path $package 'payload\cert\amdgpu-wddm-release.cer'
$cert = New-Object Security.Cryptography.X509Certificates.X509Certificate2 -ArgumentList $cer
Set-StateValue $state 'cert_thumbprint' $cert.Thumbprint
# Root is required: without it the test signature is not trusted at all. TrustedPublisher only spares the user the
# Windows prompt that asks whether to trust the publisher when the driver package is installed, so a refusal there,
# after Root holds the certificate, is a warning and the install goes on (BD-125).
Invoke-Change "add the release test certificate $($cert.Thumbprint) to LocalMachine Root and TrustedPublisher" {
    $stores = @('Root', 'TrustedPublisher')
    for ($i = 0; $i -lt $stores.Count; $i++) {
        $added = Add-CertificateToStore -Store $stores[$i] -Certificate $cer -Thumbprint $cert.Thumbprint
        if ($added.ok) { if ($added.via -ne 'Import-Certificate') { Write-Info $added.detail }; continue }
        $err = New-CertificateStoreError -Store $stores[$i] -Certificate $cer -Exception $added.exception `
            -Done @($stores | Select-Object -First $i) -Remaining @($stores | Select-Object -Skip ($i + 1)) -Tried $added.detail
        if ($stores[$i] -eq 'TrustedPublisher') {
            Write-Warn2 "$($added.detail). The install goes on: LocalMachine\Root holds the certificate. Windows may ask once whether to trust the publisher of this driver when it is installed; answer Install."
            Write-Log "   $($err.Message)"
            continue
        }
        throw $err
    }
} | Out-Null

# Files. Each payload directory goes to the same name under the install root; wow64 holds the x86 builds (BD-064).
# One decision, in one tested function (Get-InstallPayloadDirs, BD-183): a one-element list must stay a list.
$hasTpmPayload = ($script:BoardFunctions -ccontains 'tpm' -and (Test-TpmServicerPayload -PackageRoot $package))
$dirs = Get-InstallPayloadDirs -DriverStoreUmd $driverStoreUmd `
    -HasSystemTuning (Test-Path -LiteralPath (Join-Path $package 'payload\system-tuning')) `
    -HasControl (-not $NoControlApp -and (Test-Path -LiteralPath (Join-Path $package 'payload\control'))) `
    -HasEfi ($canStageEfi -and (Test-Path -LiteralPath (Join-Path $package 'payload\efi'))) `
    -HasTpm $hasTpmPayload
# The H.264 encoder Media Foundation transform (M15.11, driver/umd/mft-h264/INSTALL.md): the release decides whether
# it is installed at all (manifest.json "mft_h264"). The decision is taken here, before the first change of this
# stage, and the settings stage below writes or removes its registry keys by the same answer.
$mft = Get-MftReleaseSwitch -Manifest $script:Manifest -PackageRoot $package
$mftDll = Join-Path $InstallRoot $mft.install_path
$mftKeys = @(Get-MftRegistrationKeysPresent -ClassesKey $script:ClassesKey)
$mftAction = Get-MftAction -Switch $mft -PresentKeys $mftKeys -DirPresent (Test-Path -LiteralPath (Split-Path $mftDll))
if ($mft.register) {
    if (-not $mft.present) { throw "manifest.json registers the H.264 encoder MFT, but this package has no $($mft.package_path)" }
    if (-not $driverStoreUmd) { $dirs += $mft.payload_dir }
}
# The OpenGL ICD (BD-076, GitHub issue #8): the release decides whether it is registered at all and for which
# architectures (manifest.json "opengl_icd" with its "architectures" list), and the decision is taken here, before
# the first change of this stage, so that the files of this stage and the registry values of the settings stage below
# follow one answer. A release that registers an architecture has to carry that architecture's file: a registration
# naming a file that is not there leaves an OpenGL program of that architecture with no driver at all, instead of the
# software renderer Windows gives it without a registration. The x86 ICD rides in the wow64 tree, which goes in
# anyway, so only the 64-bit directory ever joins the list of payload directories.
# This release lists x64 alone (common.ps1 holds the lab measurement behind that): the 32-bit ICD loaded but had no
# 32-bit Vulkan loader to run zink on, so a 32-bit program was better off with the renderer of Windows itself. The
# loader step of phase 2 now brings that loader; the list gets "x86" after a lab pass of the x86 ICD on it.
$gl = Get-OpenGlReleaseSwitch -Manifest $script:Manifest -PackageRoot $package
$glDir = Split-Path (Join-Path $InstallRoot $gl.install_path)         # <install root>\opengl, the x64 ICD
$glDirWow = Split-Path (Join-Path $InstallRoot $gl.install_path_wow)  # <install root>\wow64\opengl, the x86 ICD
if ($gl.register) {
    $glMissing = @(@(Get-OpenGlArchFiles -Switch $gl) | Where-Object { -not $_.present } | ForEach-Object { $_.package_path })
    if ($glMissing.Count) { throw "manifest.json registers the OpenGL ICD for $(@($gl.architectures) -join ' and '), but this package has no $($glMissing -join ' and ')" }
    if ($gl.register_x64 -and -not $driverStoreUmd) { $dirs += $gl.payload_dir }
}
# BD-089: what the release installed here installed and this one does not, before the new payload goes in. The rows
# come from the plan that this run printed before any change (above); each removal names the file and the release that
# installed it. The SHA256 is read again here, so a file that somebody changed between the plan and this step stays.
# A file in use goes at the next restart (Remove-PathOrSchedule).
$deferredUmdOrphans = @()
if ($driverStoreUmd -and $state.PSObject.Properties['umd_retired_files']) {
    $deferredUmdOrphans = @(Get-RetiredUmdFilePlan -InstallRoot $InstallRoot -Rows @($state.umd_retired_files))
}
foreach ($row in @($script:OrphanRows | Where-Object { $_.state -eq 'remove' })) {
    # The old router still needs its old absolute overrides until the new INF
    # has bound. Do not strand it across the first BD-152 restart.
    $prefix = [IO.Path]::GetFullPath($InstallRoot).TrimEnd('\') + '\'
    if ($driverStoreUmd -and $row.path.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase) -and
        $row.path.Substring($prefix.Length) -match '^(desktop|d3d11|d3d12|vulkan|wow64|opengl|mft)\\') {
        $deferredUmdOrphans += $row
        continue
    }
    Invoke-Change "remove $($row.path): installed by $($row.from_version), not in $packageVersion" {
        if (-not (Test-Path -LiteralPath $row.path -PathType Leaf)) { Write-Info "already gone: $($row.path)"; return }
        $now = Get-Sha256 $row.path
        if ($now -ne $row.sha256) { Write-Warn2 "kept: $($row.path) changed after the plan of this run (SHA256 $($now.Substring(0, 16)))"; return }
        Remove-PathOrSchedule $row.path
    } | Out-Null
}
# BD-146: the old uninstall can still have deletes queued for files about to become current again. Cancel only
if ($driverStoreUmd) {
    # The new manifest is copied before the first restart. Preserve the exact
    # old file plan first, so the continuation cannot lose its orphan list.
    $deferredUmdOrphans = @(Get-RetiredUmdFilePlan -InstallRoot $InstallRoot -Rows $deferredUmdOrphans)
    Set-StateValue $state 'umd_retired_files' $deferredUmdOrphans
    Save-InstallState $state
}
# those exact destinations before Copy-FileSafe can keep a same-hash file. No unrelated rename/delete is changed.
Invoke-Change 'keep the files of this installation from being removed at the next restart' {
    $legacyFirmwareCopies = if ($driverStoreFirmware) { @() } else { @($fwStaged) }
    $destinations = @(Get-InstallCopyDestinations -Package $package -InstallRoot $InstallRoot -PayloadDirs $dirs -FirmwareFiles $legacyFirmwareCopies)
    $repaired = Repair-PendingFileRemovals -Destinations $destinations
    if ($repaired) { Write-EngineEvent 'pending-removals-cancelled' ([ordered]@{ count = $repaired }) }
} | Out-Null
foreach ($d in $dirs) {
    $src = Join-Path $package "payload\$d"
    # Self-update (docs/design/self-update.md) makes the control folder a junction into apps\<version>. A full install
    # then puts its control application into apps\<package version> and switches the junction to it, so that the folder
    # of the earlier apps stays whole for a rollback; a copy through the link would change that folder in place.
    if ($d -eq 'control' -and -not $script:DryRunMode) {
        $appsRepair = Repair-NagiAppsSwitch -InstallRoot $InstallRoot
        if ($appsRepair -notin 'none', 'clean') { Write-Info "an interrupted switch of the control folder was $appsRepair" }
        $appsLayout = Get-NagiAppsLayout -InstallRoot $InstallRoot
        if ($appsLayout.kind -eq 'junction') {
            $appsLeaf = $(if ($packageVersion -and (ConvertTo-NagiRelease $packageVersion)) { $packageVersion } else { 'installed-' + [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssZ') })
            $appsDest = Join-Path $InstallRoot "apps\$appsLeaf"
            Invoke-Change "copy payload\control -> $appsDest and switch $InstallRoot\control to it (it was the link to apps\$($appsLayout.target_leaf))" {
                if ($appsLayout.target_leaf -eq $appsLeaf) { Copy-TreeSafe -Source $src -Destination $appsDest }
                else {
                    if (Test-Path -LiteralPath $appsDest) { Remove-PathOrSchedule $appsDest }
                    Copy-TreeSafe -Source $src -Destination $appsDest
                    Write-Info "control folder: $(Switch-NagiApps -InstallRoot $InstallRoot -To $appsLeaf) to apps\$appsLeaf"
                }
            } | Out-Null
            continue
        }
    }
    if ($d -eq 'tpm') {
        Invoke-Change "stop Bc250TpmCore if running, copy payload\$d -> $InstallRoot\$d, and restore service start type" {
            $tpmPrior = Stop-TpmCoreServiceForUpdate
            try {
                Copy-TreeSafe -Source $src -Destination (Join-Path $InstallRoot $d)
            } finally {
                if ($tpmPrior -and $tpmPrior.existed) { [void](Restore-TpmCoreServiceStartType -PriorState $tpmPrior) }
            }
        } | Out-Null
        continue
    }
    Invoke-Change "copy payload\$d -> $InstallRoot\$d (same SHA256: kept; in use: replaced by rename)" {
        Copy-TreeSafe -Source $src -Destination (Join-Path $InstallRoot $d)
    } | Out-Null
}
# The HIP runtime (experimental) works without a step of the tester's: its folder goes at the end of the machine PATH,
# once (common.ps1, Get-HipPathEntry). A package without tools\hip leaves PATH alone.
if (Test-Path -LiteralPath (Join-Path $package 'payload\tools\hip')) {
    # Reapply the current payload to registered venvs after its files are copied.
    # In-use or incompatible venvs retain their entry and a warning for a later retry.
    $rocmPayload = Join-Path $InstallRoot 'tools\hip\rocm'
    if ($script:DryRunMode) { $rocmPayload = Join-Path $package 'payload\tools\hip\rocm' }
    $rocmUpdate = @(Invoke-RocmVenvAttach -Payload $rocmPayload)
    Set-StateValue $state 'rocm_venv_update' $rocmUpdate
    $hipEntry = Get-HipPathEntry $InstallRoot
    if (Test-PathEntry (Get-MachinePath).value $hipEntry) { Write-Info "the machine PATH holds $hipEntry already: kept" }
    else {
        Invoke-Change "append $hipEntry to the machine PATH (the HIP runtime of this release; an amdhip64.dll in System32 or earlier on PATH still wins)" {
            $p = Get-MachinePath
            Set-MachinePath (Add-PathEntry $p.value $hipEntry) $p.kind
        } | Out-Null
    }
    Set-StateValue $state 'hip_path_entry' $hipEntry
}
# A release that does not register the encoder takes the registration and the files of an earlier install away again. A
# repair with the switch off is therefore a rollback. The keys go first, in this stage, and the file after them, as
# uninstall.ps1 does it: a step between the two (driver staging, the firmware, a restart, a failure of any of them) would
# otherwise leave a COM registration that names a DLL which is gone, and every Media Foundation client that enumerates
# hardware or asynchronous H.264 encoders would get an activation object that cannot be created.
if ($mftAction -eq 'rollback' -and $mftKeys.Count) {
    Invoke-Change "remove the H.264 encoder MFT registration of an earlier install ($($mftKeys -join ', ')): this release does not register it" {
        [void](Remove-MftRegistration -ClassesKey $script:ClassesKey)
    } | Out-Null
}
if ($mftAction -eq 'rollback' -and (Test-Path -LiteralPath (Split-Path $mftDll))) {
    Invoke-Change "remove $(Split-Path $mftDll) (the H.264 encoder MFT of an earlier install; this release does not register it)" {
        Remove-PathOrSchedule (Split-Path $mftDll)
    } | Out-Null
}
Invoke-Change "copy the installer's own scripts to $InstallRoot\installer (uninstall works without the package folder)" {
    Copy-TreeSafe -Source $here -Destination (Join-Path $InstallRoot 'installer')
    foreach ($f in 'manifest.json', 'uninstall.cmd', 'verify.cmd') { [void](Copy-FileSafe -Source (Join-Path $package $f) -Destination (Join-Path $InstallRoot $f)) }
} | Out-Null
Invoke-Change "copy licenses\, the terms and the table of the package -> $InstallRoot\licenses (the terms of every installed file)" {
    Copy-TreeSafe -Source (Join-Path $package 'licenses') -Destination (Join-Path $InstallRoot 'licenses')
    # The installed copy carries the same documents as the package: the licence, the notices, the
    # additional terms of the loader and of the TPM module, the third-party list and the table of
    # what this package holds. A file of this project stays on the computer, so its terms stay too.
    foreach ($f in $script:RootDocuments) {
        $from = Join-Path $package $f
        if (Test-Path -LiteralPath $from -PathType Leaf) {
            [void](Copy-FileSafe -Source $from -Destination (Join-Path $InstallRoot ('licenses\' + $f)))
        }
    }
} | Out-Null
# Facts about the computer before the install are recorded once and saved before the step that changes them. The stub
# flags come from the first install of ours: a stub that was there before it is not ours and stays.
foreach ($s in @(Get-LegacyStubPaths)) { [void](Set-StateValueOnce $state $s.flag (Test-Path -LiteralPath $s.path)) }
if (-not $driverStoreFirmware) {
$bc250Dir = Split-Path -Parent $script:FirmwareInstallDir
[void](Set-StateValueOnce $state 'bc250_dir_existed' (Test-Path -LiteralPath $bc250Dir))
$fwExisted = Set-StateValueOnce $state 'firmware_dir_existed' (Test-Path -LiteralPath $script:FirmwareInstallDir)
if (-not $script:DryRunMode) { Save-InstallState $state }
}
# D3D9 goes through D3D9On12 (the D3D9 slot holds '<>', below): no stub is installed. The releases up to
# 0.7.213.102-tester.17 installed bc250umd.dll in System32 and SysWOW64; it goes here, as uninstall.ps1 takes it.
foreach ($s in @(Get-LegacyStubPaths)) {
    if ($state.($s.flag)) { Write-Info "$($s.path) was there before the first install of ours: kept (no slot names it)"; continue }
    if (-not (Test-Path -LiteralPath $s.path)) { continue }
    Invoke-Change "remove $($s.path) (the D3D9 stub of an earlier release; D3D9 now goes through D3D9On12; in use: removed at the restart)" {
        Remove-PathOrSchedule $s.path
    } | Out-Null
}
if (-not $driverStoreFirmware) {
$fwAcl = $(if ($fwExisted) { 'its existing access rights are kept' } else { 'created writable by administrators only' })
Invoke-Change "copy the checked GPU firmware files (linux-firmware cyan_skillfish2_*.bin, LICENSE.amdgpu) from $fwStaging -> $($script:FirmwareInstallDir); $fwAcl; $bc250Dir itself is not changed" {
    # An existing C:\BC250 may hold other files: its access rights stay as they are. Only the firmware folder that
    # this installer creates gets its own rights: C:\ lets every user create and change folders, and the KMD loads
    # this firmware, so only administrators may change it.
    if (-not (Test-Path -LiteralPath $bc250Dir)) { [void][IO.Directory]::CreateDirectory($bc250Dir) }
    if (-not $fwExisted) {
        [void][IO.Directory]::CreateDirectory($script:FirmwareInstallDir)
        $n = Invoke-Native icacls.exe @($script:FirmwareInstallDir, '/inheritance:r', '/grant:r', '*S-1-5-32-544:(OI)(CI)F', '*S-1-5-18:(OI)(CI)F', '*S-1-5-32-545:(OI)(CI)RX')
        if ($n.code -ne 0) { throw "icacls $($script:FirmwareInstallDir) failed: $($n.text)" }
    }
    foreach ($p in @($fwStaged)) {
        Write-Info ('{0}: {1}' -f (Split-Path $p -Leaf), (Copy-FileSafe -Source $p -Destination (Join-Path $script:FirmwareInstallDir (Split-Path $p -Leaf))))
    }
    # Checked again where the KMD reads them: the staging folder lives under %ProgramData%, which is not admin-only.
    foreach ($f in @($fw.files)) {
        $h = Get-Sha256 (Join-Path $script:FirmwareInstallDir $f.name)
        if ($h -ne ([string]$f.sha256).ToUpperInvariant()) { throw "firmware: $($script:FirmwareInstallDir)\$($f.name) has SHA256 $h after the copy, expected $($f.sha256)" }
    }
    # The repair set keeps the firmware it was installed with, so that a repair needs no network (WU-051).
    if ((Test-FirmwareFolder $fw (Join-Path $script:Closure 'firmware')).Count) { [void](Save-ClosureFirmware -Firmware $fw -Closure $script:Closure -FromFiles @($fwStaged)) }
    Remove-Item -LiteralPath $fwStaging -Recurse -Force -ErrorAction SilentlyContinue
} | Out-Null
} else {
    Invoke-Change 'keep the pinned firmware with this repair set; Driver Store owns the installed copies' {
        [void](Save-ClosureFirmware -Firmware $fw -Closure $script:Closure -FromFiles @($fwStaged))
        Set-StateValue $state 'firmware_delivery' 'driver-store-v1'
    } | Out-Null
}
Save-Phase 'files-copied'
Enter-Stage 'driver' 'Driver package'

# Typed migration preserves explicit absence, types and bounded bytes. The early
# snapshot and final old-driver stop are merged by the first new KMD. Factory
# defaults are in Parameters\DefaultsV2 and never overwrite the legacy input.
$stateWorker = Join-Path $InstallRoot 'tools\amdgpu-state-installer.exe'
if($legacyRollback){$stateWorker=$script:RollbackWorker}

# BD-152 / BD-060: INSTALL_AS_SET stages now and binds at the next shutdown. A saved receipt keeps a resumed
# install from staging forever; a different, known boot permits the exact image checks below (BD-150).
# No Reboot directive, live GPU rebind, or DWM restart. The KMD's session markers (BD-059) remain under its
# ownership.
$infFile = Get-TargetInfPath $package
# Observations around the driver package, in the log and in the state (dwm_observations, the last 12 of every run of
# this install): the session's DWM instances (process ID and creation time) before it, right after it and at the end
# of phase 2, with the boot they were made in. The device's own outcome after it is a separate field: a device-loss
# event and a DWM process restart are two different things. Read-only, in a dry run too, and never a reason to stop.
$dwmSession = 0; $dwmBefore = @()
$dwmBoot = $null
try { $dwmBoot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToUniversalTime().ToString('o') } catch { }
function Add-DwmObservation([string]$Stage, $Instances, [string]$Device = $null) {
    $e = [ordered]@{ stage = $Stage; utc = [DateTime]::UtcNow.ToString('o'); boot_utc = $dwmBoot; session = $dwmSession
        dwm = @(@($Instances) | ForEach-Object { [ordered]@{ pid = $_.pid; created_utc = ([datetime]$_.created_utc).ToString('o') } }) }
    if ($Stage -ne 'before the driver package') { $e['dwm_change'] = Compare-DwmReadings $dwmBefore $Instances }
    if ($PSBoundParameters.ContainsKey('Device')) { $e['device'] = $Device }
    $all = @(@($state.dwm_observations) | Where-Object { $_ }) + @([pscustomobject]$e)
    Set-StateValue $state 'dwm_observations' @($all | Select-Object -Last 12)
}
try { $dwmSession = Get-DesktopSessionId; if ($dwmSession) { $dwmBefore = Get-SessionDwm $dwmSession } } catch { Write-Log "   DWM reading: $($_.Exception.Message)" }
Write-Info "DWM of session $dwmSession before the driver package: $(if (@($dwmBefore).Count) { (@($dwmBefore) | ForEach-Object { Format-DwmInstance $_ }) -join ', ' } else { 'none' })"
if ($dwmSession) { Add-DwmObservation 'before the driver package' $dwmBefore }
if (Test-InfHasReboot ([IO.File]::ReadAllLines($infFile))) { throw 'display INF contains the unsupported Reboot directive (BD-152)' }
$driverSetBoot = [string](Get-BootIdentity).boot_id
$driverSetSha = Get-Sha256 $infFile
$driverSetAction = Get-DriverSetAction $state.driver_set $driverSetSha $driverSetBoot
if ($driverSetAction -in @('unknown-boot', 'invalid-receipt') -and -not $script:DryRunMode) {
    throw "cannot establish the driver set restart boundary: $driverSetAction"
}
$pnp = $null
if ($driverSetAction -eq 'stage' -or $script:DryRunMode) {
    if($legacyRollback) {
        Set-ResumeAtLogon 'continue'
        Invoke-Change 'remove superseded driver ranks while the captured device remains disabled' {
            Remove-LegacyRollbackDriverSets -State $state -Worker $stateWorker
        } | Out-Null
    }
    if(-not $legacyRollback) {
    Invoke-Change 'freeze state writers and publish the protected state handoff before INF staging' {
        # BD-227: the preflight refused this already; read again here, because a freeze for a set that Windows does not
        # bind leaves the GPU on a KMD that does not start.
        $rank = Test-DriverSetRank -InstallState $state
        if ($rank -and -not $rank.ok) { throw "driver package rank: $($rank.detail)" }
        # BD-298: an install of another package that stopped after its prepare is abandoned first (state-lifecycle.ps1).
        # The settings comparison below belongs to this package, not to that transaction.
        [void](Resolve-DriverStateTransaction -State $state -Worker $stateWorker -Product (Get-ProductPackageQuad $script:Manifest.version) `
            -Device $script:Device.DeviceID -InfSha256 $driverSetSha -Save {param($s) Save-InstallState $s})
        Save-DriverSettingsComparison -State $state -Worker $stateWorker -Device $script:Device.DeviceID `
            -InfSha256 $driverSetSha -Save {param($s) Save-InstallState $s}
        [void](Start-DriverStateTransaction -State $state -Worker $stateWorker -Product (Get-ProductPackageQuad $script:Manifest.version) `
            -Device $script:Device.DeviceID -InfSha256 $driverSetSha -Save {param($s) Save-InstallState $s})
    } | Out-Null
    }
    $pnp = Invoke-Change 'DiInstallDriverW INSTALL_AS_SET payload\kmd (the GPU changes to it at the next restart)' {
        $stageInf = $infFile
        if ($driverStoreFirmware) {
            if (-not $hydrated) { throw 'firmware package was not hydrated' }
            Assert-DriverCatalogSigner -Directory $hydrated.DirectoryPath -Certificate $cer -CatName $script:TargetCatName
            $stageInf = Join-Path $hydrated.DirectoryPath $script:TargetInfName
        }
        $o = Invoke-DriverSetStage -InfFile $stageInf
        Set-StateValue $state 'driver_set' ([pscustomobject]@{ method = $o.method; inf_sha256 = $driverSetSha
            boot_id = $driverSetBoot; staged = $true; api_need_reboot = $o.api_need_reboot })
        Save-Phase 'driver-pending-restart'
        return $o
    }
}
} finally { if ($hydrated) { $hydrated.Dispose() } }
$instance = $null
if ($script:Device) { $instance = $script:Device.DeviceID }
# Right after the driver package, before any branch: the observation covers the restart-pending case too.
if ($dwmSession) {
    try {
        $dwmAfter = Get-SessionDwm $dwmSession
        $devNow = $null
        if ($instance) { $devNow = Get-PnpDevice -InstanceId $instance -ErrorAction SilentlyContinue }
        $devText = $(if ($pnp) { "$($pnp.text); device status $(if ($devNow) { $devNow.Status } else { 'unknown' })" }
            elseif ($script:DryRunMode) { 'not run (dry run)' } else { "saved driver set: $driverSetAction; device status $(if ($devNow) { $devNow.Status } else { 'unknown' })" })
        Add-DwmObservation 'after the driver package' $dwmAfter $devText
        Write-Info "after the driver package: device: $devText; DWM: $(Compare-DwmReadings $dwmBefore $dwmAfter)"
    } catch { Write-Log "   DWM reading: $($_.Exception.Message)" }
}
$classKey = $null
if (-not $script:DryRunMode) {
    if ($driverSetAction -ne 'verify-binding') {
        Save-Phase 'driver-pending-restart'
        Set-ResumeAtLogon 'continue'
        Request-Restart 'the staged GPU driver becomes available at shutdown. Its binding is checked after the next logon.' 'restart.driver-package'
        Exit-Engine -Code 0 -Outcome 'restart-required' -MessageId 'result.restart-driver'
    }
    # BD-150: after the recorded restart, check the service and store images against this package. These are disk
    # checks; the final verify step separately checks the loaded image. An API success alone proves neither.
    $script:CurrentStep = "check the driver package binding after the recorded restart"
    $kmdImage = Get-KmdImageDecision -WantSha (Get-Sha256 (Join-Path $package 'payload\kmd\bc250kmd.sys')) -Store (Read-KmdStoreImages) -Service (Read-ServiceImage $script:ServiceName)
    if (-not $kmdImage.ok) { throw $kmdImage.detail }
    Write-Info "driver image: $($kmdImage.detail)"
    $ownerNow = Read-DeviceDriverOwner -InstanceId $instance
    $script:CurrentStep = 'check that the GPU is bound to the new driver package'
    if ($ownerNow.state -ne 'ours') { throw "after the driver set restart the GPU is not on our driver package: $($ownerNow.detail)" }
    $classKey = Get-DeviceDriverKey -InstanceId $instance
    if (-not $classKey) { throw 'no software key for the GPU' }
    Set-StateValue $state 'class_key' $classKey
    if($legacyRollback) {
        Complete-LegacyRollback -State $state -Worker $stateWorker -Operation restore -Save {param($s) Save-InstallState $s}
    } else {
        $script:CurrentStep = 'check that the bound GPU driver started after the restart'
        $devCheck = @(Get-Bc250Device | Where-Object { $_.DeviceID -eq $instance } | Select-Object -First 1)
        $pnpCheck = Get-PnpDevice -InstanceId $instance -ErrorAction SilentlyContinue
        $probCode = if ($devCheck.Count -and $null -ne $devCheck[0].ConfigManagerErrorCode) { [int]$devCheck[0].ConfigManagerErrorCode } else { $null }
        $pnpStatus = if ($pnpCheck) { [string]$pnpCheck.Status } else { '' }
        $trustForCheck = if ($state.PSObject.Properties['kernel_trust_route'] -and $state.kernel_trust_route) { [string]$state.kernel_trust_route } elseif ($script:KernelTrust) { [string]$script:KernelTrust.route } else { '' }
        $startDecision = Get-PostRestartDriverStartDecision -ProblemCode $probCode -Status $pnpStatus -KernelTrust $trustForCheck
        $txOutcome = Complete-OrAbandonDriverStateAfterRestart -State $state -Worker $stateWorker `
            -Product (Get-ProductPackageQuad $script:Manifest.version) -Device $instance -InfSha256 $driverSetSha `
            -StartDecision $startDecision -Save {param($s) Save-InstallState $s}
        if ($txOutcome.outcome -eq 'driver-not-started') {
            Write-Warn2 "the bound GPU driver did not start after the restart ($($txOutcome.reason)). The unconsumed state transaction was abandoned."
            Save-Phase 'install-incomplete'
            $manifestPath = Join-Path $InstallRoot 'manifest.json'
            $script:VerifyManifestSource = 'install-root'
            if (-not (Test-Path -LiteralPath $manifestPath)) { $manifestPath = Join-Path $package 'manifest.json'; $script:VerifyManifestSource = 'package' }
            $script:VerifyManifestSha256 = if (Test-Path -LiteralPath $manifestPath) { Get-Sha256 $manifestPath } else { $null }
            $script:VerifyAttempt = 1
            $script:VerifyProvisional = $false
            $script:VerifyComplete = $false
            Enter-Stage 'verify' 'Verify'
            $vr = Invoke-Verify -PreSettings
            $vbad = @($vr | Where-Object { -not $_.pass })
            Write-Host ''
            Write-Host "The GPU driver did not start after the restart: $($txOutcome.reason)" -ForegroundColor Red
            if ($script:EngineDiagnostics) {
                Write-Host 'The driver did not start. Send these two files with the report:' -ForegroundColor Yellow
                Write-Host "   $($script:EngineDiagnostics)" -ForegroundColor Yellow
                Write-Host "   $($script:LogPath)" -ForegroundColor Yellow
            }
            $detailParts = @("driver start: $($txOutcome.reason)") + @($vbad | ForEach-Object { "$($_.check): $($_.detail)" })
            Exit-Engine -Code 3 -Outcome 'verify-failed' -MessageId 'result.verify-failed' -Detail ($detailParts -join ' | ')
        }
    }
} else { $classKey = "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$($script:DisplayClassGuid)\<device's key after install>" }
Save-Phase 'driver-installed'
Enter-Stage 'settings' 'Driver settings, graphics registration, start-confirm task'

# Driver settings and router policy. The defaults come from installer\registry-defaults.json, the table that
# manifest.json ("defaults") carries for the control application's reset. An upgrade keeps every value the tester
# changed and writes a new default only over a value the previous installer wrote (common.ps1, Get-RegistryDefaultPlan).
# Installer-owned, always written: the paths into the install root, the graphics registration, UnconfirmedStarts and
# the Release record.
$regDefaults = Get-Content -LiteralPath (Join-Path $here 'registry-defaults.json') -Raw | ConvertFrom-Json
$applied = $null
$appliedSource = 'Release\AppliedDefaults'
$record = (Get-ItemProperty -LiteralPath "$($script:SoftwareKey)\Release" -Name AppliedDefaults -ErrorAction SilentlyContinue).AppliedDefaults
if ($record) { try { $applied = $record | ConvertFrom-Json } catch { Write-Warn2 "Release\AppliedDefaults does not parse: $($_.Exception.Message)" } }
if (-not $applied) { $applied = $regDefaults.legacy_applied; $appliedSource = 'the defaults of tester.1 to tester.7 (no record)' }
Write-Info "previous installer defaults: $appliedSource"
function Invoke-RegistryDefaults([string]$Key, $Defaults, $Previous, [hashtable]$Explicit = @{}, $Owned = $null) {
    $now = Read-RegistryValues $Key
    $plan = Get-RegistryDefaultPlan -Defaults $Defaults -Previous $Previous -Current $now -Explicit $Explicit -Owned $Owned
    Invoke-Change ("${Key}: " + (Format-RegistryPlan $plan)) { Write-RegistryPlan $Key $plan } | Out-Null
}
# Gates: the registered lab configuration (EnableFullWddm 2 opens it at every start). Clocks: load-driven DPM up to
# DpmMaxMHz, thermal limits are the driver's own. KeepLog 0: no log files on the tester's disk. UnconfirmedStarts 0 is
# the INF's own reset (a GPU that was not started has already counted one display-only start).
# BD-175: use the live shared state after migration. Never replay parameters_before_install or restore
# values deleted by a later control-app choice. Runtime records are not installer defaults.
if(-not $legacyRollback) {
Invoke-Change 'apply release setting policy through the validated shared-state resolver' {
    $before=Get-DriverSettingsComparison -State $state -Device $instance -InfSha256 $driverSetSha
    Invoke-DriverStateDefaults -Cli (Join-Path $InstallRoot 'tools\bc250kmd_cli.exe') -Defaults $regDefaults.defaults.parameters `
        -Previous $applied.parameters -Explicit $commandLineParameters -Before $before `
        -FreshExplicit $freshCommandLineParameters -Reopen:$script:ReopenClosures -FreshReopen:$freshRepair -RecordChoices
} | Out-Null
# The record of a person's choice is not a setting, and it has one writer: -RecordChoices above, which writes
# CuModeChosen through the state client inside the same resolver run that sets CuMode (state-lifecycle.ps1).
# A second writer here, straight into the Parameters key, would race that one and could put a value back that a
# later control-app choice deleted (BD-175).
}

# The picture on the start screen. Not in registry-defaults.json: its default is the absent
# override, so the installer clears the override for on and sets 0 for off, and a run that states no answer leaves the
# installed driver's answer alone (common.ps1). The driver reads it when it starts, so the choice shows at the next
# start of Windows. A driver setting, not a per-person one: it is applied whether or not the control application is
# part of this package. Through the state client, as the settings step above (BD-191).
[void](Set-BootLogoChoice -Stated $bootLogoStated -Cli (Join-Path $InstallRoot 'tools\bc250kmd_cli.exe'))

# BD-191: the legacy top-level copies under Parameters go to an archive file in the installer's state folder, after
# the state transaction of this install is acknowledged and after the start-screen step above has carried its old
# answer over. Not on a legacy rollback, whose target driver reads those copies. A failure is a warning: a copy that
# stays is read by no driver of the shared state, only by a person or a tool that looks at the raw key.
if ((-not $legacyRollback) -and (-not $script:DryRunMode) -and $state.driver_state -and $state.driver_state.phase -eq 'acknowledged') {
    try {
        $legacySnapshot = Read-DriverStateSnapshot -Cli (Join-Path $InstallRoot 'tools\bc250kmd_cli.exe')
        $legacyArchive = Invoke-Change "move the legacy top-level copies under $($script:ParametersKey) to an archive in $($script:StateDir)" {
            Invoke-LegacyParametersArchive -Snapshot $legacySnapshot -ArchiveDirectory $script:StateDir -PackageVersion $script:Manifest.version
        }
        switch ($legacyArchive.outcome) {
            'archived' { Write-Info "legacy Parameters copies: $(@($legacyArchive.values).Count) value(s) and $(@($legacyArchive.subkeys).Count) subkey(s) moved to $($legacyArchive.path)" }
            'none' { Write-Info 'legacy Parameters copies: none' }
            default { Write-Info "legacy Parameters copies: $($legacyArchive.outcome)" }
        }
        foreach ($p in @($legacyArchive.problems)) { Write-Warn2 "legacy Parameters copy not removed: $p" }
    } catch { Write-Warn2 "the legacy Parameters copies stay where they are: $($_.Exception.Message)" }
} elseif ($script:DryRunMode) { Write-Info 'legacy Parameters copies: a dry run reads no driver state and moves nothing' }

# DisplayPort audio, the interrupt of the GPU's HD Audio function (BD-092, common.ps1). That function keeps the inbox
# HDAudBus driver, and the inbox INF leaves it on a line interrupt, where the stream interrupts of this board never
# arrive: the audio plays at a third of its rate and a stream takes 7 to 9 seconds to start. One value, MSISupported,
# and a restart of that one device put it on message-signalled interrupts, which is what Linux uses here. The value
# from before this install goes into the state first, so the uninstaller can put it back; a re-run finds the value
# already set and writes nothing. A failure is a warning: the rest of the driver does not depend on the audio.
$audioPlan = if ($script:BoardFeaturesAllowed) { @(Get-GpuAudioMsiPlan -Readings (Read-GpuAudioMsi) -Wanted 1) } else { @() }
Write-Info "GPU HD Audio function: $(Format-GpuAudioMsiPlan $audioPlan)"
if ($audioPlan.Count) {
    # Recorded before the first write of this install, and only once: a re-run must not record the value this
    # installer itself wrote as the value from before the install.
    [void](Set-StateValueOnce $state 'hda_msi' @($audioPlan | ForEach-Object { [pscustomobject]@{ instance = $_.instance; previous = $_.previous; key_present = $_.key_present } }))
    Save-InstallState $state
}
foreach ($audio in @($audioPlan | Where-Object { $_.write })) {
    # Invoke-Change throws on to the top-level trap, so the catch is outside it (as for the H.264 encoder above).
    try {
        Invoke-Change "$($audio.key): $(Format-GpuAudioMsiPlan @($audio)), then pnputil /restart-device for that one function" {
            Set-GpuAudioMsiValue $audio.key $audio.value
            $check = Test-GpuAudioMsi -InstanceId $audio.instance -Expected $audio.value
            if (-not $check.ok) { throw "$($script:AudioMsiValue) reads back as '$($check.value)', not $($audio.value)" }
            $restart = Restart-GpuAudioDevice -InstanceId $audio.instance
            Write-Info "pnputil /restart-device: exit $($restart.code), device status '$($restart.status)' after $($restart.seconds) s"
            Write-Log $restart.text
            # A pnputil that did not return inside the budget is its own answer, not a failed device status.
            if ($restart.timed_out) { throw "pnputil /restart-device did not return within $($script:AudioRestartWaitSeconds) s (process $($restart.id) is still running; it was not stopped, because a kernel PnP restart cannot be taken back)" }
            if (-not $restart.ok) { throw "the HD Audio function did not come back within $($script:AudioRestartWaitSeconds) s (pnputil exit $($restart.code), status '$($restart.status)')" }
            $check = Test-GpuAudioMsi -InstanceId $audio.instance -Expected $audio.value
            if (-not $check.ok) { throw "$($script:AudioMsiValue) reads back as '$($check.value)' after the restart, not $($audio.value)" }
        } | Out-Null
    } catch {
        Write-Warn2 ("DisplayPort audio keeps the line interrupt of $($audio.instance): $($_.Exception.Message). " +
            'Sound over DisplayPort can play too slowly. Remedy: run install.cmd -Repair. The rest of the driver is not affected.')
    }
}

# The installed INF owns the complete graphics registration on new packages.
# Resolve it after the recorded PnP restart; no previous FileRepository path is reused.
if ($driverStoreUmd) {
    if ($script:DryRunMode) {
        $graphicsRoot = '%13%'
        foreach ($row in @(Get-DriverPackageRegistration -Package $script:Manifest.driver_package -Root $graphicsRoot)) {
            Write-Info "INF $classKey $($row.name) [$($row.kind)] = $(@($row.value) -join ' | ')"
        }
        foreach ($row in @(Get-DriverPackageSubkeyRegistration -Package $script:Manifest.driver_package)) {
            Write-Info "INF $classKey\$($row.subkey) $($row.name) [$($row.kind)] = $(@($row.value) -join ' | ')"
        }
    } else {
        $graphicsRoot = Get-DriverPackageRoot -ClassKey $classKey
        if (-not $graphicsRoot) { throw 'bound package lacks its DriverStore UMD identity' }
        $problems = @(Test-DriverPackageRegistration -Manifest $script:Manifest -ClassKey $classKey -Root $graphicsRoot)
        if ($problems.Count) { throw ($problems -join '; ') }
    }
    Invoke-Change 'expose the verified ADL directories to new processes after restart' {
        $desired = @(Get-AdlSearchPaths -Package $script:Manifest.driver_package -Root $graphicsRoot)
        $previous = @()
        if ($state.PSObject.Properties['adl_path_entries']) { $previous = @($state.adl_path_entries) }
        $path = Get-MachinePath
        $next = Get-AdlMachinePathPlan -Current $path.value -Previous $previous -Desired $desired
        # Save the union before writing PATH so a partial install can remove both generations.
        Set-StateValue $state 'adl_path_entries' @(@($previous + $desired) | Select-Object -Unique)
        Save-InstallState $state
        if ($next -cne $path.value) { Set-MachinePath $next $path.kind }
        Set-StateValue $state 'adl_path_entries' $desired
        Save-InstallState $state
    } | Out-Null
    $mftDll = Join-Path $graphicsRoot $mft.install_path
    $legacyUmd = @(Get-LegacyUmdValues -InstallRoot $InstallRoot)
    if (-not $state.PSObject.Properties['umd_migration']) {
        Set-StateValue $state 'umd_migration' ([pscustomobject]@{schema=1; install_root=$InstallRoot; values=$legacyUmd})
        Save-InstallState $state
    }
    Invoke-Change 'remove legacy router paths and duplicate global Vulkan entries; retain route policy' {
        Remove-LegacyUmdValues -Rows $legacyUmd
    } | Out-Null
    Set-StateValue $state 'khronos_value' $null
    Set-StateValue $state 'khronos_wow_value' $null
    Set-StateValue $state 'opengl_icd' $null
} else {
# Graphics registration in the GPU's software key: the D3D9 slot '<>' (D3D9On12 on our D3D12 driver), the D3D10/11
# slots, the D3D12 slot, Vulkan.
if ($state.PSObject.Properties['adl_path_entries'] -and @($state.adl_path_entries).Count) {
    Invoke-Change 'remove ADL search entries when returning to a legacy package' {
        $path = Get-MachinePath
        $next = Get-AdlMachinePathPlan -Current $path.value -Previous @($state.adl_path_entries)
        if ($next -cne $path.value) { Set-MachinePath $next $path.kind }
        Set-StateValue $state 'adl_path_entries' @()
        Save-InstallState $state
    } | Out-Null
}
Invoke-Change 'clear the DriverStore UMD marker for the bound legacy rollback package' {
    # An older INF has no DelReg for a value introduced by a newer package.
    # This executes after its binding/restart boundary, before legacy paths.
    Remove-ItemProperty -LiteralPath $classKey -Name AmdgpuDriverPackage -ErrorAction SilentlyContinue
} | Out-Null
$umd = Get-UmdNames $InstallRoot
$icdJson = Join-Path $InstallRoot 'vulkan\radeon_icd.json'
Invoke-Change ("$classKey UserModeDriverName = " + (Format-UmdNames $umd) + "; VulkanDriverName = $icdJson") {
    New-ItemProperty -LiteralPath $classKey -Name UserModeDriverName -Value ([string[]]$umd) -PropertyType MultiString -Force | Out-Null
    New-ItemProperty -LiteralPath $classKey -Name VulkanDriverName -Value ([string[]]@($icdJson)) -PropertyType MultiString -Force | Out-Null
} | Out-Null
Invoke-Change "$($script:KhronosKey) '$icdJson' = 0 (system Vulkan ICD)" {
    Initialize-RegistryKey $script:KhronosKey
    New-ItemProperty -LiteralPath $script:KhronosKey -Name $icdJson -Value 0 -PropertyType DWord -Force | Out-Null
} | Out-Null
Set-StateValue $state 'khronos_value' $icdJson
# The same for 32-bit processes (BD-064): the D3D9On12 slot (on the x86 D3D12 shell), the D3D10/11 slots,
# the x86 D3D12 slot, the x86 Vulkan ICD.
$umdWow = Get-WowUmdNames $InstallRoot
$icdJsonWow = Join-Path $InstallRoot 'wow64\vulkan\radeon_icd.json'
Invoke-Change ("$classKey UserModeDriverNameWow = " + (Format-UmdNames $umdWow) + "; VulkanDriverNameWow = $icdJsonWow") {
    New-ItemProperty -LiteralPath $classKey -Name UserModeDriverNameWow -Value ([string[]]$umdWow) -PropertyType MultiString -Force | Out-Null
    New-ItemProperty -LiteralPath $classKey -Name VulkanDriverNameWow -Value ([string[]]@($icdJsonWow)) -PropertyType MultiString -Force | Out-Null
} | Out-Null
Invoke-Change "$($script:KhronosKeyWow) '$icdJsonWow' = 0 (32-bit system Vulkan ICD)" {
    Initialize-RegistryKey $script:KhronosKeyWow
    New-ItemProperty -LiteralPath $script:KhronosKeyWow -Name $icdJsonWow -Value 0 -PropertyType DWord -Force | Out-Null
} | Out-Null
Set-StateValue $state 'khronos_wow_value' $icdJsonWow

# The OpenGL ICD (BD-076, GitHub issue #8): three values of the same key per registered architecture, so that every
# OpenGL application of that architecture runs on the GPU without a DLL beside its executable. Windows' opengl32.dll
# reads them through D3DKMTQueryAdapterInfo(KMTQAITYPE_UMOPENGLINFO); common.ps1 holds the contract and the sources of
# it. The registration is written here, with the Direct3D and Vulkan ones, because the ICD files live under the
# install root and an INF can only name the driver store.
# The values from before the first install of ours go into the state first, so the uninstaller can put them back; a
# re-run must not record the values this installer itself wrote, hence Set-StateValueOnce. The record covers all six
# value names whatever this release registers, so an architecture that leaves the list can be put back as it was. The
# values this release writes go into the state too: the uninstaller only takes away a value that is still the one from
# here, the rule TdrDelay and the HD Audio interrupt follow.
if ($gl.register) {
    $glPlan = Get-OpenGlRegistrationPlan -Switch $gl -InstallRoot $InstallRoot
    # What the release installed here wrote, read before this run's record replaces it: the step below works on the
    # values of the architectures this release does not register, and that record is the only exact answer to
    # whether they are ours. Read after the replacement it would hold this run's values alone, and those values
    # would have to be judged by the install root they name, which is a weaker test.
    $glWroteBefore = @()
    if ($state.PSObject.Properties['opengl_icd'] -and $state.opengl_icd) { $glWroteBefore = @($state.opengl_icd) }
    # -InstallRoot keeps a registration of ours out of that record: a value naming the install root was written by a
    # release of this family, so it is not a value from before the install, and the uninstaller and the step below
    # have to remove it instead of putting it back. Without this a computer whose state file is gone would get its
    # own earlier Wow registration "restored" and the file it names deleted in the same run (BD-076 review).
    [void](Set-StateValueOnce $state 'opengl_icd_previous' (Get-OpenGlValueRecord -ClassKey $classKey -InstallRoot $InstallRoot))
    Save-InstallState $state
    Invoke-Change ("$classKey " + (Format-OpenGlRegistrationPlan $glPlan) + " ($($gl.value_type), $(@($gl.architectures) -join ' and '))") {
        Write-OpenGlRegistration -ClassKey $classKey -Plan $glPlan
    } | Out-Null
    Set-StateValue $state 'opengl_icd' @($glPlan | ForEach-Object { [pscustomobject]@{ name = $_.name; value = $_.value } })
    # The architectures this release does not register. An install over a release of ours that did register one of
    # them has to take those values and that file away again, in that order, or an OpenGL program of that
    # architecture would be sent to a DLL this package does not carry and get no driver at all, instead of the
    # software renderer Windows gives it without a registration. A value that is not ours stays (Get-OpenGlRestorePlan
    # decides that, from the installer's own record and the install root the name value carries), and on a computer
    # that never had such a release this step prints one line and changes nothing.
    $glOff = @(Get-OpenGlUnregisteredValueNames -Switch $gl)
    if ($glOff.Count) {
        $glNowOff = Read-RegistryValues $classKey
        $glOffPlan = @(Get-OpenGlRestorePlan -Previous $(if ($state.PSObject.Properties['opengl_icd_previous']) { $state.opengl_icd_previous } else { @() }) `
            -Wrote $glWroteBefore -Current $glNowOff -InstallRoot $InstallRoot -Names $glOff)
        $glOffAct = @($glOffPlan | Where-Object { $_.action -eq 'restore' -or $_.action -eq 'remove' })
        if ($glOffAct.Count) {
            Invoke-Change ("$classKey OpenGL ICD values of an architecture this release does not register ($(@($script:OpenGlArchitecturesKnown | Where-Object { @($gl.architectures) -notcontains $_ }) -join ', ')): " + (Format-OpenGlRestorePlan $glOffPlan)) {
                Write-OpenGlRestore -ClassKey $classKey -Plan $glOffPlan
            } | Out-Null
        } else {
            Write-Info ("OpenGL ICD: this release registers $(@($gl.architectures) -join ' and ') only; nothing of ours for " +
                "$(@($script:OpenGlArchitecturesKnown | Where-Object { @($gl.architectures) -notcontains $_ }) -join ', ') in the GPU key")
        }
        if ((-not $gl.register_x86) -and (Test-Path -LiteralPath $glDirWow)) {
            Invoke-Change "remove $glDirWow (the 32-bit OpenGL ICD of an earlier install; this release registers $(@($gl.architectures) -join ' and ') only)" {
                Remove-PathOrSchedule $glDirWow
            } | Out-Null
        }
        if ((-not $gl.register_x64) -and (Test-Path -LiteralPath $glDir)) {
            Invoke-Change "remove $glDir (the 64-bit OpenGL ICD of an earlier install; this release registers $(@($gl.architectures) -join ' and ') only)" {
                Remove-PathOrSchedule $glDir
            } | Out-Null
        }
    }
} else {
    # A release that does not register the ICD takes the registration and the files of an earlier install away again,
    # and in that order: a value that names a DLL which is gone would leave every OpenGL application without an ICD
    # and without the software renderer that no registration at all gives it. The rollback is in this stage and not
    # in the files stage above, because the key it writes is the GPU's own software key, which exists only after the
    # driver package of this run.
    $glNow = Read-RegistryValues $classKey
    $glPresent = @($script:OpenGlValueNames | Where-Object { $glNow.ContainsKey($_) })
    $glRollback = Get-OpenGlAction -Switch $gl -PresentValues $glPresent -DirPresent ((Test-Path -LiteralPath $glDir) -or (Test-Path -LiteralPath $glDirWow))
    if ($glRollback -eq 'rollback') {
        # The same opening as the 'none' case below, so that one line of a run always says what this release does
        # about the ICD, whatever it finds on the computer.
        Write-Info ("OpenGL ICD: not registered by this release; the registration and the files of an earlier " +
            "install go ($(if ($glPresent.Count) { $glPresent -join ', ' } else { 'no value of ours in the GPU key' }))")
        if ($glPresent.Count) {
            $glRestore = @(Get-OpenGlRestorePlan -Previous $(if ($state.PSObject.Properties['opengl_icd_previous']) { $state.opengl_icd_previous } else { @() }) `
                -Wrote $(if ($state.PSObject.Properties['opengl_icd']) { $state.opengl_icd } else { @() }) -Current $glNow -InstallRoot $InstallRoot)
            Invoke-Change ("$classKey OpenGL ICD registration of an earlier install (this release does not register it): " + (Format-OpenGlRestorePlan $glRestore)) {
                Write-OpenGlRestore -ClassKey $classKey -Plan $glRestore
            } | Out-Null
        }
        foreach ($d in @($glDir, $glDirWow)) {
            if (Test-Path -LiteralPath $d) {
                Invoke-Change "remove $d (the OpenGL ICD of an earlier install; this release does not register it)" {
                    Remove-PathOrSchedule $d
                } | Out-Null
            }
        }
    } else { Write-Info 'OpenGL ICD: not registered by this release, and nothing of an earlier install on this computer' }
    Set-StateValue $state 'opengl_icd' $null
}

} # legacy Program Files graphics registration

# The H.264 encoder MFT (M15.11): route A of driver/umd/mft-h264/INSTALL.md, machine wide under
# HKLM\SOFTWARE\Classes, which is what HKCR gives every process. A client that wants the encoder of one adapter asks
# Media Foundation with MFT_ENUM_ADAPTER_LUID; the registration holds no LUID and cannot hold one, because Windows
# gives a LUID at boot (INSTALL.md, "What a per-adapter enumeration needs"). The four binary values come out of the
# shipped DLL itself (Bc250BuildMftRegistration), so the enumeration view and the live object cannot differ.
# The encoder is an extra, never a condition of the driver: a computer whose Windows edition has no Media Foundation
# gets a warning here and the rest of the install.
if ($mftAction -eq 'register') {
    $mftBlobs = $null
    # The installed copy, under %ProgramFiles%, not the package copy: the package can sit on a file server, and a UNC
    # path is not a path the interop of mft-h264.ps1 takes. A dry run has copied nothing, so there the package copy is
    # the only one there is.
    $mftBlobDll = $mftDll
    if (-not (Test-Path -LiteralPath $mftBlobDll -PathType Leaf)) { $mftBlobDll = $mft.source }
    try { $mftBlobs = Get-MftRegistrationBlobs -DllPath $mftBlobDll }
    catch { Write-Warn2 "the H.264 encoder MFT is NOT registered: $($_.Exception.Message). The driver itself is not affected." }
    if ($mftBlobs) {
        Write-Info "H.264 encoder MFT: $($mft.name) $($mft.clsid), registration values from $(if ($mftBlobDll -eq $mft.source) { $mft.package_path } else { $mft.install_path })"
        # The encoder is an extra: a registry key that this computer does not let us write ends the step with a
        # warning, never the install of the driver (the comment above this block). Invoke-Change itself throws on to
        # the top-level trap, so the catch has to be outside it.
        try {
            Invoke-Change ('register the H.264 encoder MFT: ' + (Format-MftRegistration -ClassesKey $script:ClassesKey -DllPath $mftDll -Blobs $mftBlobs)) {
                [void](Write-MftRegistration -ClassesKey $script:ClassesKey -DllPath $mftDll -Blobs $mftBlobs)
                $mftCheck = Test-MftRegistration -ClassesKey $script:ClassesKey -DllPath $mftDll -Blobs $mftBlobs
                if (-not $mftCheck.ok) { throw "the H.264 encoder MFT registration does not read back: $($mftCheck.detail)" }
            } | Out-Null
            Set-StateValue $state 'mft_h264' $mftDll
        } catch {
            Write-Warn2 "the H.264 encoder MFT is NOT registered: $($_.Exception.Message). The driver itself is not affected."
            Set-StateValue $state 'mft_h264' $null
        }
    } else { Set-StateValue $state 'mft_h264' $null }
} elseif ($mftAction -eq 'rollback') {
    # The registration of an earlier install went in the files stage, before its DLL: the keys must never outlive the
    # file they name.
    if ($mftKeys.Count) { Write-Info 'H.264 encoder MFT: the registration of an earlier install was removed with its file, in the files stage' }
    else { Write-Info 'H.264 encoder MFT: not registered by this release; no registry key of an earlier install' }
    Set-StateValue $state 'mft_h264' $null
} else {
    Write-Info 'H.264 encoder MFT: not registered by this release, and nothing of an earlier install on this computer'
    Set-StateValue $state 'mft_h264' $null
}

# Router policy (HKLM\SOFTWARE\amdgpu-wddm). DesktopRouter DwmForceCpu 0 composes the desktop on the GPU route (DXVK
# by default, with fallback to hosted zink);
# 1 is the kill switch to the CPU route (tester.1 to tester.8 shipped 1 until BD-058 was fixed). RequireKmdSwitches 1
# keeps the GPU route gated: when the KMD's effective interop switches are off, the router takes the CPU route by
# itself. AppRouter Mode gpu-default: D3D10.1/D3D11 applications, Windows components included since b20 (BD-061
# verified, BD-088), run on the GPU UMD, except Deny and the sign-in processes. Allow and Deny ship empty since b20:
# Allow dxdiag.exe only lifted the old component rule, and Deny witcher3.exe kept two RADV builds out of one process,
# which the D3D11 and D3D12 paths no longer have (one ICD).
# The *Wow paths are what the x86 router (32-bit processes) loads; the policy values are shared (BD-064).
$desktopPaths = if ($driverStoreUmd) { @{} } else { [ordered]@{ CpuUmdPath = (Join-Path $InstallRoot 'desktop\bc250d3d.dll'); CpuUmdPathWow = (Join-Path $InstallRoot 'wow64\desktop\bc250d3d.dll') } }
$appPaths = if ($driverStoreUmd) { @{} } else { [ordered]@{ GpuUmdPath = (Join-Path $InstallRoot 'd3d11\amdgpu_wddm_d3d11.dll'); GpuUmdPathWow = (Join-Path $InstallRoot 'wow64\d3d11\amdgpu_wddm_d3d11.dll') } }
# BD-296: DwmForceCpu has a second copy in the driver's Parameters key, which the KMD reads at its start (it reports no
# GDI hardware acceleration while the switch is on). The router's table decides the value as for every other default,
# and RouteSwitch.cs writes it into both copies in one call, so the two copies are the same after every install,
# also when the plan keeps the tester's value. The table write leaves the name out.
$routerKey = "$($script:SoftwareKey)\DesktopRouter"
$routerPlan = Get-RegistryDefaultPlan -Defaults $regDefaults.defaults.desktop_router -Previous $applied.desktop_router -Current (Read-RegistryValues $routerKey) -Owned $desktopPaths
$routeValue = Get-RouteSwitchValue @($routerPlan | Where-Object { $_.name -eq 'DwmForceCpu' })[0]
Invoke-Change ("${routerKey}: " + (Format-RegistryPlan $routerPlan) + "; DwmForceCpu $(if ($null -eq $routeValue) { 'absent' } else { $routeValue }) in both copies (router and $($script:ParametersKey))") {
    Write-RegistryPlan $routerKey @($routerPlan | Where-Object { $_.name -ne 'DwmForceCpu' })
    Write-Log (Write-RouteSwitch $routeValue)
} | Out-Null
# BD-223: mirror DesktopRouter\DwmUseDxvk to Parameters\DwmUseDxvk on every install/upgrade/repair so a tester who
# opted out to hosted Zink before upgrading does not hit a black screen when KMD enables MPO3 by default.
$dxvkHklm = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, [Microsoft.Win32.RegistryView]::Registry64)
try { $dxvkMirrorPlan = Get-DesktopDxvkMirrorPlan -Root $dxvkHklm } finally { $dxvkHklm.Dispose() }
$dxvkMirrorDesc = if ($dxvkMirrorPlan.action -eq 'remove') { "absent (router $($dxvkMirrorPlan.source))" } else { "$($dxvkMirrorPlan.value) (router $($dxvkMirrorPlan.source))" }
Invoke-Change "$($script:ParametersKey)\DwmUseDxvk: mirror DesktopRouter\DwmUseDxvk -> $dxvkMirrorDesc" {
    $h = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, [Microsoft.Win32.RegistryView]::Registry64)
    try { Write-Log (Sync-DesktopDxvkMirror -Root $h) } finally { $h.Dispose() }
} | Out-Null
Invoke-RegistryDefaults "$($script:SoftwareKey)\AppRouter" $regDefaults.defaults.app_router $applied.app_router @{} $appPaths
if (-not $driverStoreUmd -and $state.PSObject.Properties['umd_migration']) {
    Invoke-Change 'restore the retained legacy UMD registration overrides for the rollback package' {
        Restore-LegacyUmdValues -Rows @($state.umd_migration.values) -InstallRoot $InstallRoot
    } | Out-Null
}
foreach ($row in $deferredUmdOrphans) {
    Invoke-Change "remove legacy UMD $($row.path) after the new INF binding and route migration" {
        if (-not (Test-Path -LiteralPath $row.path -PathType Leaf)) { return }
        if ((Get-Sha256 $row.path) -ine $row.sha256) {
            throw "legacy UMD changed during migration: $($row.path)"
        }
        Remove-PathOrSchedule $row.path
    } | Out-Null
}
if ($driverStoreUmd) {
    Set-StateValue $state 'umd_retired_files' @()
    Save-InstallState $state
}
# How long Windows waits for the graphics before it resets them: TdrDelay under Windows' own GraphicsDrivers key
# (BD-079; tools\win\amdgpu_wddm_control\src\TdrSetting.cs holds the rules and the range). Windows waits 2 s while
# the value is absent, and this part has no working GPU reset, so a picture that needs longer than the wait does not
# end as a reset engine but as a stopped machine. The release writes 10 s, the waiting time the lab has run since
# 2026-09-28, and the control application's Help page shows and changes it. The upgrade rule is the one every other
# default follows: a value the previous installer wrote is replaced, a value the tester or the control application set
# is kept. The value from before the first write of this install goes into the state, so the uninstaller can put it
# back; a re-run must not record the value this installer itself wrote, hence Set-StateValueOnce.
$tdrBefore = Read-RegistryValues $script:GraphicsDriversKey
[void](Set-StateValueOnce $state 'tdr_delay' ([pscustomobject]@{
    present = [bool]$tdrBefore.ContainsKey('TdrDelay')
    previous = $(if ($tdrBefore.ContainsKey('TdrDelay')) { $tdrBefore['TdrDelay'] } else { $null })
    wrote = $regDefaults.defaults.graphics_drivers.TdrDelay }))
Save-InstallState $state
Invoke-RegistryDefaults $script:GraphicsDriversKey $regDefaults.defaults.graphics_drivers $applied.graphics_drivers
# Application profiles: the shipped ones by the same rule; a tester's own profiles are other keys and stay as they are.
foreach ($app in ConvertTo-PairList $regDefaults.defaults.d3d12_applications) {
    $prevApp = $null
    if ($applied.d3d12_applications -and $applied.d3d12_applications.PSObject.Properties[$app.Name]) { $prevApp = $applied.d3d12_applications.($app.Name) }
    Invoke-RegistryDefaults "$($script:SoftwareKey)\D3D12\Applications\$($app.Name)" $app.Value $prevApp
}
# A profile an older release shipped and this one does not (b20 drops witcher3.exe: present-noprimary forfeits the
# scanout route of M15.14 and the pair gains nothing under the GPU compositor, K115) goes, when its Experiment is still
# the one that release wrote. A profile the tester changed stays, and so does every profile of the tester's own.
foreach ($old in ConvertTo-PairList $applied.d3d12_applications) {
    if (@(ConvertTo-PairList $regDefaults.defaults.d3d12_applications | Where-Object { $_.Name -ieq $old.Name }).Count) { continue }
    $k = "$($script:SoftwareKey)\D3D12\Applications\$($old.Name)"
    if (-not (Test-Path -LiteralPath $k)) { continue }
    $now = (Get-ItemProperty -LiteralPath $k -ErrorAction SilentlyContinue).Experiment
    if (Test-RegistryValueSame $now $old.Value.Experiment) {
        Invoke-Change "$k`: remove the profile of an older release (this release ships none for $($old.Name))" { Remove-Item -LiteralPath $k -Recurse -Force } | Out-Null
    } else {
        Write-Info "$k`: kept, its Experiment '$now' is not what the older release wrote"
    }
}
Invoke-Change "$($script:SoftwareKey)\Release: Version, InstallDir, InstallRoot, InstalledUtc, AppliedDefaults (this package's defaults)" {
    $k = "$($script:SoftwareKey)\Release"
    Initialize-RegistryKey $k
    New-ItemProperty -LiteralPath $k -Name Version -Value ([string]$script:Manifest.version) -PropertyType String -Force | Out-Null
    New-ItemProperty -LiteralPath $k -Name InstallDir -Value $InstallRoot -PropertyType String -Force | Out-Null
    New-ItemProperty -LiteralPath $k -Name InstallRoot -Value $InstallRoot -PropertyType String -Force | Out-Null
    New-ItemProperty -LiteralPath $k -Name InstalledUtc -Value ([DateTime]::UtcNow.ToString('o')) -PropertyType String -Force | Out-Null
    New-ItemProperty -LiteralPath $k -Name AppliedDefaults -Value ($regDefaults.defaults | ConvertTo-Json -Depth 6 -Compress) -PropertyType String -Force | Out-Null
} | Out-Null
# The repair entry (docs/gui/interfaces.md section 4): the setup window of the kept repair set, which the control
# application's Help -> Repair starts with --repair. A package without a setup window leaves no entry.
$repairSetup = Join-Path $script:Closure $script:SetupExeName
Invoke-Change "$($script:SoftwareKey)\Release: RepairSetup = $repairSetup (when the repair set has a setup window)" {
    $k = "$($script:SoftwareKey)\Release"
    if (Test-Path -LiteralPath $repairSetup) { New-ItemProperty -LiteralPath $k -Name RepairSetup -Value $repairSetup -PropertyType String -Force | Out-Null }
    else { Remove-ItemProperty -LiteralPath $k -Name RepairSetup -ErrorAction SilentlyContinue }
} | Out-Null

# The logon tasks: after every logon the confirmation confirms the boot's driver start, so the boot-loop guard does
# not fall back to Basic Display at the third start (see INSTALL.md, "The small blue window after logon"). BD-080:
# two tasks, because the confirmation needs an administrator's token and the window needs the user's session. BD-271:
# a third task runs the same confirmation at system startup, for a start that nobody signs in to. The
# plan and the reasons are in common.ps1 (Get-LogonTaskPlan). The installer decides nothing here: it holds the plan
# against the plan's own rules (Test-LogonTaskPlan) and then registers exactly what the plan says.
$sc = Join-Path $InstallRoot 'tools\start-confirm.ps1'
$sw = Join-Path $InstallRoot 'tools\start-window.ps1'
# The window's host: the control application of this install, which starts the script with no console window
# (common.ps1 Get-LogonTaskPlan, M899). Without it (-NoControlApp, or a package without one) the plan keeps
# powershell.exe and says why.
$windowHost = $null
if ($script:Manifest -and $script:Manifest.control_app_exe -and ($dirs -contains 'control')) { $windowHost = Join-Path $InstallRoot ('control\' + $script:Manifest.control_app_exe) }
$logonPlan = @(Get-LogonTaskPlan -ConfirmScript $sc -WindowScript $sw -WindowHost $windowHost)
if (-not $windowHost) { Write-Info 'logon window: no control application in this install, so the window task runs powershell.exe and a console window can appear at sign-in' }
# The rules of the plan run here, over the plan this install registers, and not only in the host test: a plan that
# breaks them (the Administrators principal of the defect, a trigger bound to one account, a confirmation without
# an administrator token) stops the install instead of leaving behind a task that never runs at a standard user's
# logon. A dry run reaches this line as well, because nothing of it changes the computer.
$logonPlanProblems = @(Test-LogonTaskPlan $logonPlan)
if ($logonPlanProblems.Count) { throw "the logon task plan of common.ps1 (Get-LogonTaskPlan) breaks its own rules: $($logonPlanProblems -join '; ')" }
$logonRegistered = @()
foreach ($logonTask in $logonPlan) {
    # The trigger comes from the plan too, so "at the logon of any user" - the half of BD-080 that the principal
    # does not cover - cannot differ between the plan and what is registered. New-ScheduledTaskTrigger -AtLogOn
    # without -User is that trigger, and -AtStartup the trigger of the startup confirmation (BD-271); any other plan
    # is refused here rather than silently registered as one of these.
    if (@('at-logon', 'at-startup') -notcontains [string]$logonTask.trigger.kind) { throw "scheduled task '$($logonTask.name)': the plan asks for the trigger kind '$($logonTask.trigger.kind)', and the installer registers only 'at-logon' and 'at-startup'" }
    if ($logonTask.trigger.user) { throw "scheduled task '$($logonTask.name)': the plan binds the trigger to the logon of '$($logonTask.trigger.user)'; every logon has to run it (BD-080)" }
    # BD-193: phase 2 runs after the logon that started the tasks of phase 1. A registration that matches the plan
    # stays, so the confirmation of this logon runs to its end.
    if (Test-LogonTaskRegistered (Get-ScheduledTask -TaskName $logonTask.name -ErrorAction SilentlyContinue) $logonTask) {
        Write-Info "scheduled task '$($logonTask.name)': registered as planned, kept (a new registration would miss this logon)"
        continue
    }
    Invoke-Change "scheduled task '$($logonTask.name)': $($logonTask.what) (at most $($logonTask.minutes) minutes)" {
        $old = Get-ScheduledTask -TaskName $logonTask.name -ErrorAction SilentlyContinue
        if ($old) { Unregister-ScheduledTask -TaskName $logonTask.name -Confirm:$false }
        $action = New-ScheduledTaskAction -Execute $logonTask.execute -Argument $logonTask.arguments
        if ([string]$logonTask.trigger.kind -eq 'at-startup') { $trigger = New-ScheduledTaskTrigger -AtStartup }
        else { $trigger = New-ScheduledTaskTrigger -AtLogOn }
        if ($logonTask.principal.kind -eq 'user') { $principal = New-ScheduledTaskPrincipal -UserId $logonTask.principal.id -LogonType $logonTask.principal.logon_type -RunLevel $logonTask.principal.run_level }
        else { $principal = New-ScheduledTaskPrincipal -GroupId $logonTask.principal.id -RunLevel $logonTask.principal.run_level }
        $settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit (New-TimeSpan -Minutes $logonTask.minutes) -MultipleInstances IgnoreNew -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
        Register-ScheduledTask -TaskName $logonTask.name -Action $action -Trigger $trigger -Principal $principal -Settings $settings | Out-Null
    } | Out-Null
    $logonRegistered += $logonTask
}
# BD-193: a task registered here while a user is logged on has missed the trigger of that logon. A fresh install
# registers both tasks only now, in phase 2 after the restart, so the start of this boot would stay unconfirmed until
# the next restart. Each such task runs once now. The window task goes first, because the confirmation needs the
# presentation that its window keeps up. A task that does not start costs only this confirmation: the next logon
# runs it. The startup confirmation (BD-271) does not run now: this start has a logon, and the logon confirmation
# that runs now confirms it.
if ($logonRegistered.Count -and @(Get-CimInstance Win32_Process -Filter "Name='explorer.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.SessionId -gt 0 }).Count) {
    foreach ($logonTask in @($logonRegistered | Where-Object { [string]$_.role -ne 'startup' } | Sort-Object { [string]$_.principal.kind -ne 'group' })) {
        Invoke-Change "scheduled task '$($logonTask.name)': run it once now, for the logon that it missed" {
            try { Start-ScheduledTask -TaskName $logonTask.name -ErrorAction Stop }
            catch { Write-Info "scheduled task '$($logonTask.name)': did not start now ($($_.Exception.Message)); it runs at the next logon" }
        } | Out-Null
    }
}

# The control application: a Start menu entry and a desktop icon, both on unless a switch leaves one out. The recovery entry (docs/gui/interfaces.md section 4; it never
# loads bc250control.dll) belongs to the Start menu alone. Nothing resident is installed either way.
$controlExe = $null
if ($script:Manifest -and $script:Manifest.control_app_exe) { $controlExe = Join-Path $InstallRoot ('control\' + $script:Manifest.control_app_exe) }
if ($controlExe -and $dirs -contains 'control') {
    $shortcutPlan = @(Get-ControlShortcutPlan -NoStartMenu ([bool]$NoStartMenuShortcut) -NoDesktop ([bool]$NoDesktopShortcut))
    $shortcutLeft = @(@(Get-ControlShortcutPaths) | Where-Object { $p = $_.path; -not [bool]$_.legacy -and -not (@($shortcutPlan | ForEach-Object { $_.path }) -contains $p) })
    Write-Info ("shortcuts: $(if ($shortcutPlan.Count) { @($shortcutPlan | ForEach-Object { $_.label }) -join ', ' } else { 'none' })" +
        $(if ($shortcutLeft.Count) { "; left out: $(@($shortcutLeft | ForEach-Object { $_.label }) -join ', ')" } else { '' }))
    foreach ($sc in $shortcutPlan) {
        $link = $sc.path
        $arguments = [string]$sc.arguments
        Invoke-Change "$($sc.where) shortcut $link -> $controlExe$(if ($arguments) { " $arguments" } else { '' })" {
            [void](New-ControlShortcut -Link $link -Target $controlExe -Arguments $arguments)
        } | Out-Null
    }
    # A shortcut the tester asked to leave out goes when an earlier install wrote it.
    foreach ($sc in $shortcutLeft) {
        if (-not (Test-Path -LiteralPath $sc.path -PathType Leaf)) { continue }
        Invoke-Change "remove the $($sc.label) $($sc.path): this install was asked for no $($sc.where) shortcut" {
            Remove-Item -LiteralPath $sc.path -Force -ErrorAction SilentlyContinue
        } | Out-Null
    }
    # The names an older release wrote ("amdgpu-wddm Control", common.ps1 Get-ControlShortcutPaths): removed when they
    # point at our control application, whatever the two switches say, because this install replaces them.
    Remove-LegacyControlShortcuts -OwnTargets @(Get-OwnControlTargets -InstallRoots @($InstallRoot) -ExeName ([string]$script:Manifest.control_app_exe))
    Set-StateValue $state 'shortcut' $(if ($shortcutPlan.Count) { @($shortcutPlan | ForEach-Object { $_.path })[0] } else { $null })
    Set-StateValue $state 'shortcuts' @($shortcutPlan | ForEach-Object { $_.path })
    # The Nagi wallpaper: the choice and its stamp for the application, which sets the picture (common.ps1).
    Set-WallpaperRecord -Selected (-not [bool]$NoWallpaper) -Version ([string]$script:Manifest.version)
} else { Write-Info 'control application: not in this package (or -NoControlApp); skipped' }

# The machine profile directory that the Mesa drivers, DXVK and vkd3d-proton read (app-profiles.ps1). A failure is a
# warning: the drivers work without it, with their built-in profiles.
try {
    Invoke-Change 'make the game profile directory: administrators edit, users read' { Initialize-AppProfileDirectory } | Out-Null
} catch { Write-Warn2 "game profile directory not made: $($_.Exception.Message)" }

# ---- the extras ------------------------------------------------------------------------------------------------
# After the driver, and last of all the changes of phase 2: an extra is optional, its download is large, and nothing
# here may put the driver installation at risk. Every failure is a warning, and the stage ends with the install
# complete either way.
# The ids the questions or the command line settled on. A run that never opened the extras stage has $null there, and
# @($null) has one element, so the empty ids are dropped before they are counted.
$componentsChosen = @(@($installInputs.components) | Where-Object { [string]$_ })
$modelsChosenNow = @(@($installInputs.models) | Where-Object { [string]$_ })
if ($null -ne $script:ComponentsManifest -and $componentsChosen.Count) {
    Enter-Stage 'components' 'Extras: llama.cpp, Ollama, models'
    $modelsDir = [string]$script:ComponentsManifest.models_dir
    if (-not $modelsDir) { $modelsDir = $script:ModelsDirDefault }
    $staging = Join-Path $script:StateDir 'component-staging'
    $installedComponents = @()
    $componentRecords = @()
    # The outcome of each prerequisite in this run (components.ps1, Invoke-ComponentPrerequisites): it runs before the
    # files of the first extra that needs it, and its failure skips the extras that need it, through the catch below.
    $prerequisitesDone = @{}
    foreach ($cid in $componentsChosen) {
        $c = Get-ComponentById $script:ComponentsManifest $cid
        if ($null -eq $c) { Write-Warn2 "extra '$cid' is not in this package: skipped"; continue }
        try {
            $from = 'the release assets of this version'
            if ($ComponentDir) { $from = $ComponentDir }
            $zip = Invoke-Change "get $([string]$c.asset.name) ($(Format-ComponentSize ([long]$c.asset.size)), $([string]$c.title)) from $from into $staging and check its SHA256" {
                Get-ComponentAssetStaged -Manifest $script:ComponentsManifest -Component $c -Staging $staging -FromDir $ComponentDir
            }
            if ($script:DryRunMode) {
                if ($ComponentDir) { Write-Info "    $(Join-Path $ComponentDir ([string]$c.asset.name))" }
                else { foreach ($u in Get-ComponentAssetUrls $script:ComponentsManifest $c) { Write-Info "    $u" } }
                Write-Info "    SHA256 $(([string]$c.asset.sha256).ToUpperInvariant())"
                $zip = Join-Path $staging ([string]$c.asset.name)
            }
            # After the download, so a download that fails installs no prerequisite for nothing.
            Invoke-ComponentPrerequisites -Component $c -PackageRoot $package -Done $prerequisitesDone
            $componentRecord = Install-ComponentFiles -Manifest $script:ComponentsManifest -Component $c -Zip $zip -InstallRoot $InstallRoot -Staging $staging -ModelsDir $modelsDir
            $componentRecords += $componentRecord
            $installedComponents += $c
            Write-Info "$([string]$c.title): in $($componentRecord.dir), licence $([string]$c.licence) ($([string]$c.licence_url))"
            # A component that keeps the models in its own format has its own folder for them: say where, because the
            # one in the manifest holds the GGUF files only.
            if ([string]$componentRecord.user_models_dir) { Write-Info "    its own models go into $([string]$componentRecord.user_models_dir)" }
            if ([string]$componentRecord.hooks) { Write-Info "    it is registered for the account that runs this installation; another account runs '$([string]$componentRecord.hooks) register' once" }
        } catch {
            Write-Warn2 "$([string]$c.title) was not installed: $($_.Exception.Message). The driver installation is not affected; run install.cmd again, or install it later."
        }
    }
    if (@($componentRecords).Count) { Set-StateValue $state 'components_installed' @($componentRecords) }
    Set-StateValue $state 'models_dir' $modelsDir
    if ($modelsChosenNow.Count -and @($installedComponents).Count) {
        try {
            $modelRecords = @(Install-ComponentModels -Manifest $script:ComponentsManifest -Components @($installedComponents) -ModelIds $modelsChosenNow -InstallRoot $InstallRoot -ModelsDir $modelsDir -FromDir $ModelDir)
            if (@($modelRecords).Count) { Set-StateValue $state 'models_installed' @($modelRecords) }
            Write-Info "models in $modelsDir"
        } catch {
            Write-Warn2 "a model was not downloaded: $($_.Exception.Message). The driver and the extras stay installed; download it later (the documents say how)."
        }
    }
    if (-not $script:DryRunMode) { Remove-Item -LiteralPath $staging -Recurse -Force -ErrorAction SilentlyContinue }
    if (-not $script:DryRunMode) { Save-InstallState $state }
}

Set-StateValue $state 'parameters_before_install' $null
Set-StateValue $state 'driver_settings_compare' $null
Set-StateValue $state 'driver_set' $null
Set-StateValue $state 'firmware_commit' $fw.commit
if ($dwmSession) {
    try {
        $dwmEnd = Get-SessionDwm $dwmSession
        Add-DwmObservation 'end of phase 2' $dwmEnd
        Write-Info "DWM at the end of phase 2: $(Compare-DwmReadings $dwmBefore $dwmEnd)"
    } catch { Write-Log "   DWM reading: $($_.Exception.Message)" }
}
Enter-Stage 'finish' 'Finish'
# The closure of this package becomes the kept repair set, firmware included (WU-051, WU-058): a later repair needs
# neither the downloaded folder nor the network.
Invoke-Change "keep $($script:Closure) as the active repair set (with the installed firmware), the one before it as the previous set, remove older sets" {
    $repairFirmware = if ($driverStoreFirmware) { Join-Path $script:Closure 'firmware' } else { $script:FirmwareInstallDir }
    [void](Complete-RepairSet -Manifest $script:Manifest -Closure $script:Closure -FirmwareFiles @(@($fw.files) | ForEach-Object { Join-Path $repairFirmware $_.name }) -FamilyId $script:TargetFamilyId)
} | Out-Null
# BD-089: our older driver packages in the store. Every release adds one bc250kmd.inf package, Windows binds the newest
# one, and until this release every older one stayed. Kept: the package the GPU is bound to now, and the package of the
# previous repair set, because a rollback installs that one again. pnputil runs without /uninstall and without /force,
# so the started device keeps its driver and no device is touched here. A package that Windows refuses to delete is a
# warning: it changes nothing of this installation.
$storePlan = $null
try {
    $bound = $null
    if ($instance) { $bound = Get-DeviceDriverPackage -InstanceId $instance }
    $sets = @(Get-ChildItem -LiteralPath (Get-PackagesDir) -Directory -ErrorAction SilentlyContinue | ForEach-Object { $_.Name })
    $previousSet = (Get-RepairSetPlan (Read-RepairSetIndex) ([string]$script:Manifest.version) $sets).previous
    $storePlan = Get-DriverStoreRemovePlan -Packages (Get-OurDriverPackageList) -BoundPublished $bound -PreviousVersion (Get-RepairSetDriverVersion $previousSet)
} catch { Write-Warn2 "our driver packages in the store were not examined ($($_.Exception.Message)): none of them is removed" }
if ($storePlan) {
    Write-Info ("driver store: $(@($storePlan.keep).Count) package(s) of ours kept ($(if (@($storePlan.keep).Count) { @($storePlan.keep) -join ', ' } else { 'none' }))" +
        $(if ($storePlan.previous) { ", $($storePlan.previous) of them for a rollback" } else { '' }) +
        "; $(@($storePlan.remove).Count) to remove" + $(if ($storePlan.why) { "; $($storePlan.why)" } else { '' }))
    foreach ($oldPackage in @($storePlan.remove)) {
        Invoke-Change "pnputil /delete-driver $oldPackage (an older package of ours; no /uninstall, so the GPU keeps the package it uses)" {
            $n = Invoke-Native pnputil.exe @('/delete-driver', $oldPackage)
            Write-Log $n.text
            if ($n.code -ne 0) { Write-Warn2 "pnputil /delete-driver $oldPackage exit $($n.code): $($n.text). The package stays in the store and changes nothing of this installation." }
        } | Out-Null
    }
}
# BD-211: the MEMxxxx.TMP files that the user-mode drivers of earlier releases left in the temp folders
# (mesa-temp-cleanup.ps1). Only files older than a day and not open; a failure here is a warning and changes nothing
# of this installation.
try {
    $mesaRoots = Get-MesaTempRoots
    $mesaFound = Find-MesaTempLeftovers -Roots $mesaRoots
    Write-Log "   BD-211 temp files: $($mesaFound.count) older than a day ($($mesaFound.bytes) bytes), $($mesaFound.young) newer, $($mesaFound.unreadable) folder(s) not readable, in $($mesaRoots.Count) temp folder(s)"
    if ($mesaFound.count) {
        Invoke-Change "remove $($mesaFound.count) temporary files ($([Math]::Round($mesaFound.bytes / 1MB, 1)) MB) that earlier versions of this driver left in the temp folders (BD-211); a file that is open stays" {
            $mesaDone = Remove-MesaTempLeftovers -Files $mesaFound.files
            Write-Info "removed $($mesaDone.removed) temporary files ($([Math]::Round($mesaDone.bytes / 1MB, 1)) MB); $($mesaDone.in_use) in use and $($mesaDone.denied) not permitted stay"
        } | Out-Null
    }
} catch { Write-Warn2 "the temporary files of earlier versions were not removed ($($_.Exception.Message)); this changes nothing of this installation" }
Invoke-SelectedSystemTuning -Selected ([bool]$ApplySystemTuning) -Action ApplyRecommended -PackageRoot $package
if ($hasTpmPayload -and $script:BoardFunctions -ccontains 'tpm') {
    $tpmInstallDesc = "install Windows TPM 2.0 runtime servicer ($InstallRoot\tpm\driver\tpmserv.inf and Bc250TpmCore service)"
    $tpmRes = $null
    if ($script:DryRunMode) {
        [void](Invoke-Change $tpmInstallDesc { })
    } else {
        try {
            $tpmRes = Invoke-Change $tpmInstallDesc {
                Install-TpmServicer -InstallRoot $InstallRoot
            }
        } catch {
            Write-Warn2 "TPM servicer installation did not complete: $($_.Exception.Message). The GPU driver installation is not affected."
        }
    }
    if ($tpmRes -and $tpmRes.ok) {
        Write-Info "TPM servicer: staged (pnputil=$($tpmRes.pnputil_code), service=$($tpmRes.service_action), migrated_legacy=$($tpmRes.migrated_legacy), started=$($tpmRes.service_started))"
        foreach ($tw in @($tpmRes.warnings)) { Write-Warn2 "TPM servicer: $tw" }
        Set-StateValue $state 'tpm_servicer' ([ordered]@{
            installed = $true
            pnputil_code = $tpmRes.pnputil_code
            reboot_required = [bool]$tpmRes.reboot_required
            service_action = [string]$tpmRes.service_action
            migrated_legacy = [bool]$tpmRes.migrated_legacy
            service_started = [bool]$tpmRes.service_started
        })
    } elseif ($tpmRes) {
        Write-Warn2 "TPM servicer installation did not complete: $($tpmRes.refusal). The GPU driver installation is not affected."
    }
}
$prevEfiStage = if ($efiRecovery.Valid -and -not $efiRecovery.Action -and $state.PSObject.Properties['efi_stage'] -and $state.efi_stage) { $state.efi_stage } else { $null }
$prevEfiPerm = if ($prevEfiStage -is [Collections.IDictionary]) {
    $prevEfiStage.Contains('boot_entry_permanent') -and [bool]$prevEfiStage['boot_entry_permanent']
} elseif ($prevEfiStage) {
    $prevEfiStage.PSObject.Properties['boot_entry_permanent'] -and [bool]$prevEfiStage.boot_entry_permanent
} else { $false }
$prevEfiUnpromoted = [bool]($prevEfiStage -and (-not $prevEfiPerm))
$prevEfiGuid = if ($prevEfiStage -is [Collections.IDictionary]) {
    if ($prevEfiStage.Contains('stage_guid')) { $prevEfiStage['stage_guid'] } else { $null }
} elseif ($prevEfiStage -and $prevEfiStage.PSObject.Properties['stage_guid']) {
    $prevEfiStage.stage_guid
} else { $null }
$phase2EfiRes = $null
$phase2SbWindows = ''
if ($canStageEfi -and -not $SkipEfiStage -and -not $NoEfiStage -and -not $revertedPendingEfiStage -and -not $script:EfiStagePhase2) {
    Write-Info "EFI stage: skipped ($($script:EfiStagePlan.reason)); current Windows boot trust route stays unchanged"
}
if ($canStageEfi -and $script:EfiStagePhase2 -and -not $SkipEfiStage -and -not $NoEfiStage -and -not $revertedPendingEfiStage) {
    $efiPayload = $(if ($script:EfiStagePayload) { $script:EfiStagePayload } else { Get-EfiStagePayload -PackageRoot $package -EfiStageDir $EfiStageDir -Manifest $script:Manifest })
    $alreadyStagedInPhase1 = (-not $Repair -and $efiPayload -and $state.PSObject.Properties['efi_stage'] -and $state.efi_stage -and
        [string]$state.efi_stage.version -eq [string]$efiPayload.Version -and [bool]$state.efi_stage.cks_policy_staged -and
        ($EfiTargetDisk -lt 0 -or [int]$state.efi_stage.disk_number -eq $EfiTargetDisk))
    if ($efiPayload -and $alreadyStagedInPhase1) {
        $cksNote = $(if ($script:KernelTrust.route -eq 'custom-kernel-signers') { 'CKS active' } else { 'CKS staged, not active in this boot' })
        Write-Info "EFI stage: already staged ($($state.efi_stage.media_route) disk $($state.efi_stage.disk_number), $cksNote)"
        Write-EngineEvent 'efi-stage' ([ordered]@{ staged = $true; media_route = [string]$state.efi_stage.media_route })
    } elseif ($efiPayload) {
        $p2ResetShown = [bool](Get-Variable -Scope Script -Name ResetWarningShown -ValueOnly -ErrorAction SilentlyContinue)
        $p2EfiPlan = Get-Variable -Scope Script -Name EfiStagePlan -ValueOnly -ErrorAction SilentlyContinue
        if (-not $p2ResetShown -and $p2EfiPlan -and (($p2EfiPlan.PSObject.Properties['requires_reset_warning'] -and [bool]$p2EfiPlan.requires_reset_warning) -or ($p2EfiPlan.PSObject.Properties['cks_code52'] -and [bool]$p2EfiPlan.cks_code52))) {
            if ($p2EfiPlan.PSObject.Properties['cks_code52'] -and [bool]$p2EfiPlan.cks_code52) {
                Write-Warn2 'Custom Kernel Signers is active, but the driver is blocked with Code 52. On an existing Windows installation, run "Reset this PC" or a fresh install from Nagi Windows 11 USB before Windows trusts the driver without Test Mode (or disable Nagi EFI and turn Secure Boot off to return to Test Mode).'
            } else {
                Write-Warn2 'Nagi EFI + Custom Kernel Signers on an existing Windows installation requires "Reset this PC" or a fresh install from Nagi Windows 11 USB before Windows trusts the driver without Test Mode.'
            }
            $script:ResetWarningShown = $true
        }
        $efiEnableBoot = [bool]($EnableEfiStageBoot -or $EfiStage -or $script:EfiStageSelected)
        $efiInstallCks = [bool]($InstallCksPolicy -or ($efiEnableBoot -and $efiPayload.CksPolicyPath))
        $hasFullSbKit = [bool]($efiPayload.PkEslPath -and $efiPayload.KekEslPath -and $efiPayload.DbEslPath -and $efiPayload.DbxEslPath)
        $resolvedSbMode = if ($EfiSbMode) { $EfiSbMode } elseif ($efiEnableBoot -and $hasFullSbKit) { 'enforce' } else { 'audit' }
        $phase2EspRoot = $script:EfiStageProbeEspRoot
        if (-not $phase2EspRoot) {
            try {
                $p2Status = Get-EfiStageStatus -TargetDisk $EfiTargetDisk
                if ($p2Status -and $p2Status.esp -and $p2Status.esp.Selected -and $p2Status.esp.Selected.VolumeRoot) {
                    $phase2EspRoot = [string]$p2Status.esp.Selected.VolumeRoot
                }
            } catch { }
        }
        $resolvedSbWindows = Resolve-EfiSbWindowsValue -ExplicitSbWindows $EfiSbWindows -EfiEnableBoot $efiEnableBoot `
            -HasFullSbKit $hasFullSbKit -SecureBoot ([string]$script:SecureBoot) -State $state -EspRoot $phase2EspRoot
        $phase2SbWindows = [string]$resolvedSbWindows
        $efiOpts = New-EfiStageOptions -CoreUnlock ($script:BoardFunctions -ccontains 'cores' -and -not [bool]$DisableCoreUnlock) `
            -PreOsTpm ($script:BoardFunctions -ccontains 'tpm' -and -not [bool]$DisablePreOsTpm) `
            -Iommu (-not [bool]$DisableIommu) -SbMode $resolvedSbMode -SbWindows $resolvedSbWindows
        $efiKeys = Get-EfiSecureBootKeyPayloads -KeysDir $EfiKeysDir
        $efiDesc = "manage EFI stage bc250-stage.efi on ESP (Layer 1 files; boot entry=$efiEnableBoot, cks=$efiInstallCks, disk=$EfiTargetDisk, keys=$([bool]$EnrollSecureBootKeys))"
        $efiRes = $null
        $efiError = $null
        # The driver is in place when phase 2 gets here. An exception of the EFI step is a refusal like the others: the
        # warning below names it and the install completes. Thrown on to the trap, it would end the install in
        # install-incomplete, and every repair would stop at this step again. A dry run is the check that the step
        # works, so there the exception goes on to the trap after the engine recorded it.
        try {
            if ($script:DryRunMode) {
                [void](Invoke-Change $efiDesc { })
                $efiRes = Invoke-EfiStageInstall -Payload $efiPayload -Options $efiOpts -EnableBootEntry $efiEnableBoot `
                    -PromoteBootEntry ($efiEnableBoot -and $efiInstallCks) -EnableMbrUsbFallback $efiEnableBoot `
                    -InstallCksPolicy $efiInstallCks -TargetDisk $EfiTargetDisk `
                    -EnrollKeys ([bool]$EnrollSecureBootKeys) -BitLockerMode $BitLocker -KeyPayloads $efiKeys -DryRun $true
            } else {
                $efiRes = Invoke-Change $efiDesc {
                    Invoke-EfiStageInstall -Payload $efiPayload -Options $efiOpts -EnableBootEntry $efiEnableBoot `
                        -PromoteBootEntry ($efiEnableBoot -and $efiInstallCks) -EnableMbrUsbFallback $efiEnableBoot `
                        -InstallCksPolicy $efiInstallCks -TargetDisk $EfiTargetDisk `
                        -EnrollKeys ([bool]$EnrollSecureBootKeys) -BitLockerMode $BitLocker -KeyPayloads $efiKeys -DryRun $false
                }
            }
        } catch {
            $efiError = $_
            $efiRes = [pscustomobject]@{ ok = $false; refusal = "the EFI step stopped with an error: $($_.Exception.Message)" }
        }
        $phase2EfiRes = $efiRes
        if ($efiRes -and $efiRes.ok) {
            Write-Info "EFI stage: staged on $($efiRes.media_route) disk $($efiRes.disk_number) ($($efiRes.esp_identity)), firmware=$($efiRes.firmware_kind)"
            $efiIsMbrUsb = ([string]$efiRes.media_route -eq 'mbr-usb')
            $efiLayer2Ok = [bool]($efiRes.layer2 -and $efiRes.layer2.Ok)
            $efiPerm = [bool]((($efiIsMbrUsb -or ($efiEnableBoot -and $efiInstallCks)) -and $efiLayer2Ok) -or (-not $efiRes.layer2 -and $prevEfiPerm))
            $efiPending = [bool]((-not $efiIsMbrUsb) -and ($efiLayer2Ok -or ($prevEfiUnpromoted -and -not $efiPerm)))
            $efiStageGuid = if ($efiRes.layer2 -and $efiRes.layer2.StageGuid) { $efiRes.layer2.StageGuid }
                            elseif ($prevEfiGuid) { $prevEfiGuid }
                            else { $null }
            Set-StateValue $state 'efi_stage' ([ordered]@{
                version = $efiPayload.Version
                media_route = $efiRes.media_route
                esp_identity = $efiRes.esp_identity
                disk_number = $efiRes.disk_number
                boot_entry_pending = $efiPending
                boot_entry_permanent = $efiPerm
                cks_policy_staged = [bool]($efiRes.cks_policy -and $efiRes.cks_policy.Ok)
                stage_guid = $efiStageGuid
                sb_windows = [string]$resolvedSbWindows
                load_options = $efiOpts.ToLoadOptions()
            })
            Write-EngineEvent 'efi-stage' ([ordered]@{ staged = $true; media_route = [string]$efiRes.media_route })
        } else {
            # A step that did not complete is a record of the engine: the event names the outcome and the reason, the
            # result's warning makes the setup window say it.
            $efiWhy = $(if ($efiRes -and $efiRes.refusal) { [string]$efiRes.refusal } else { 'the EFI step gave no result' })
            Write-Warn2 "EFI stage management did not complete: $efiWhy. The driver installation is not affected."
            Write-EngineEvent 'efi-stage' ([ordered]@{ staged = $false; outcome = $(if ($efiError) { 'error' } else { 'refused' }); detail = $efiWhy })
            Add-EngineWarning 'efi-stage.not-staged'
            if ($efiError -and $script:DryRunMode) { throw $efiError }
        }
    }
}
# Auto-repair on upgrade from 39v3: if an existing EFI stage entry is not yet permanent, mark it pending so
# Phase 3 Verify (Invoke-EfiStageConfirmAndPromote) promotes it automatically once tpmserv + Bc250TpmCore run.
if ($efiRecovery.Valid -and -not $efiRecovery.Action -and $state.PSObject.Properties['efi_stage'] -and $state.efi_stage) {
    $efiSt = $state.efi_stage
    $efiStRoute = if ($efiSt -is [Collections.IDictionary]) {
        if ($efiSt.Contains('media_route')) { [string]$efiSt['media_route'] } else { '' }
    } elseif ($efiSt.PSObject.Properties['media_route']) {
        [string]$efiSt.media_route
    } else { '' }
    $efiAlreadyPerm = if ($efiSt -is [Collections.IDictionary]) {
        $efiSt.Contains('boot_entry_permanent') -and [bool]$efiSt['boot_entry_permanent']
    } else {
        $efiSt.PSObject.Properties['boot_entry_permanent'] -and [bool]$efiSt.boot_entry_permanent
    }
    if ($canStageEfi -and $efiStRoute -ne 'mbr-usb' -and -not $efiAlreadyPerm -and $prevEfiUnpromoted) {
        if ($efiSt -is [Collections.IDictionary]) {
            $efiSt['boot_entry_pending'] = $true
        } else {
            Set-StateValue $efiSt 'boot_entry_pending' $true
        }
        Write-Info 'EFI stage: existing unpromoted boot entry marked pending for Phase 3 TPM witness promotion'
    }
}
$phase2SbArmed = ($script:SecureBoot -eq 'on') -or ($phase2SbWindows -eq '1')
$phase2CksReady = ($script:KernelTrust.route -eq 'custom-kernel-signers' -and -not $revertedPendingEfiStage) -or
    ($phase2SbArmed -and $phase2EfiRes -and $phase2EfiRes.ok -and $phase2EfiRes.cks_policy -and $phase2EfiRes.cks_policy.Ok -and $phase2EfiRes.layer2 -and $phase2EfiRes.layer2.Ok)
if ($phase2CksReady) {
    if (Test-EfiCksDisableTestSigning -KernelTrustRoute ([string]$script:KernelTrust.route) `
            -EfiInstallResult $phase2EfiRes -TestSigningConfigured $script:TestSigningConfigured `
            -TestSigningActive ([bool]$script:TestSigningActive) `
            -SecureBoot ([string]$script:SecureBoot) -ResolvedSbWindows $phase2SbWindows) {
        Disable-TestSigningForCks 'Custom Kernel Signers is active or staged'
    }
    Set-StateValue $state 'kernel_trust_route' 'custom-kernel-signers'
    Set-StateValue $state 'testsigning_set_by_installer' $false
}
if($legacyRollback) {
    Invoke-Change 'enable the exact legacy driver only after its complete payload, firmware, settings and tasks are in place' {
        Complete-LegacyRollback -State $state -Worker $stateWorker -Operation enable -Save {param($s) Save-InstallState $s}
    } | Out-Null
}
Clear-InstallInputs $state
Save-Phase 'installed'
Set-ResumeAtLogon 'verify'
Write-Host ''
if ($script:DryRunMode) { Write-Host 'Dry run complete: every check ran, nothing was changed.' -ForegroundColor Green }
else { Write-Host 'Installation complete. After the restart, the installer verifies the driver by itself.' -ForegroundColor Green }
# A dry run reports the restart that the real run would need, and never restarts.
Request-Restart 'the driver starts with its full configuration at the next start.' 'restart.complete'
if ($script:DryRunMode) { Exit-Engine -Code 0 -Outcome 'completed' -MessageId 'result.dry-run-complete' }
Exit-Engine -Code 0 -Outcome 'restart-required' -MessageId 'result.installed-restart'
