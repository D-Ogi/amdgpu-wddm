# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# amdgpu-wddm tester uninstaller, v0. Run uninstall.cmd as administrator (from the package folder or from the
# install root). Removes everything install.ps1 added and puts the GPU back on Microsoft Basic Display Adapter.
# -DryRun prints every change without making it. Nothing is asked: running this IS the answer,
# so test signing goes off again where the installer turned it on (-KeepTestSigning leaves it on), the Windows
# settings of the optional tuning are kept (-RestoreSystemTuning restores them), and the restart that finishes the
# removal of files DWM still has loaded starts by itself after a visible countdown (-NoReboot leaves it to the user).
# -Yes is accepted and changes nothing, so scripts written for the older uninstaller keep working.
# -Force removes the release also from a development-lab machine (as install.ps1 -Force installs on one); the lab's
# own folders (C:\BC250\m10, m14, m15) are not ours to remove and stay.
# The extras (llama.cpp, Ollama) go with the install root, and every registration they made is removed. The models
# that were downloaded are the user's own data and stay: -RemoveModels deletes them too.
[CmdletBinding()]
param([switch]$DryRun, [switch]$Yes, [switch]$DisableTestSigning, [switch]$KeepTestSigning, [switch]$NoReboot, [switch]$Force,
    [switch]$RestoreSystemTuning, [switch]$KeepSystemTuning, [switch]$RemoveModels,
    [switch]$RemoveEfiStage, [switch]$RemoveEfiTpmState)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$package = Split-Path -Parent $here
. (Join-Path $here 'common.ps1')
. (Join-Path $here 'mft-h264.ps1')
. (Join-Path $here 'system-tuning.ps1')
if ($RestoreSystemTuning -and $KeepSystemTuning) { throw 'Choose either -RestoreSystemTuning or -KeepSystemTuning.' }
. (Join-Path $here 'components.ps1')
. (Join-Path $here 'deferred-driver.ps1')
. (Join-Path $here 'state-lifecycle.ps1')
. (Join-Path $here 'rocm-venvs.ps1')
. (Join-Path $here 'efi-stage.ps1')
. (Join-Path $here 'tpm-servicer.ps1')
$script:DryRunMode = [bool]$DryRun
# Host tests only: a dry run can read its installer state from a test folder (as install.ps1).
if ($DryRun -and $env:AMDGPU_WDDM_TEST_STATE_DIR) {
    $script:StateDir = $env:AMDGPU_WDDM_TEST_STATE_DIR
    $script:StatePath = Join-Path $script:StateDir 'state.json'
}

if ([Environment]::Is64BitOperatingSystem -and -not [Environment]::Is64BitProcess) {
    & (Join-Path $env:windir 'sysnative\WindowsPowerShell\v1.0\powershell.exe') -NoProfile -ExecutionPolicy Bypass -File $MyInvocation.MyCommand.Path @PSBoundParameters
    exit $LASTEXITCODE
}
if (-not $DryRun -and -not (Test-IsAdmin)) { Invoke-SelfElevation -ScriptPath $MyInvocation.MyCommand.Path -Bound $PSBoundParameters }
if(-not $DryRun) {
    [void][IO.Directory]::CreateDirectory($script:StateDir)
    Set-StateDirAccess
    try {$script:UninstallLock=New-Object IO.FileStream -ArgumentList (Join-Path $script:StateDir 'engine.lock'),([IO.FileMode]::OpenOrCreate),([IO.FileAccess]::ReadWrite),([IO.FileShare]::None)}
    catch {throw 'another installer, repair or rollback is changing this installation; resume uninstall when it finishes'}
}
if (-not $DryRun) { $script:LogPath = Join-Path $env:TEMP ('amdgpu-wddm-uninstall-' + [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssZ') + '.log') }

Write-Host "amdgpu-wddm uninstaller$(if ($DryRun) { ' - DRY RUN, nothing will be changed' })" -ForegroundColor White
$state = Read-InstallState
$root = $null
if ($state -and $state.install_root) { $root = $state.install_root }
if (-not $root) { $root = (Get-ItemProperty -LiteralPath "$($script:SoftwareKey)\Release" -Name InstallRoot -ErrorAction SilentlyContinue).InstallRoot }
if (-not $root) { $root = Join-Path $env:ProgramFiles 'amdgpu-wddm' }
Write-Info "install root: $root"
$lab = @(Get-LabInstallPaths)
if ($lab.Count -and -not $Force) { Write-Fail "a development-lab installation ($($lab -join ', ')) is present: this uninstaller does not change a lab machine (-Force removes the release anyway)"; exit 2 }
if ($lab.Count) { Write-Warn2 "a development-lab installation ($($lab -join ', ')) is present; -Force given: the release is removed, those folders stay" }
# Inventory must succeed before the first change. A failed read is not an empty driver store.
try { $pkgRows = @(Get-OurDriverPackageList); $pkgs = @($pkgRows | ForEach-Object { $_.published }) }
catch { Write-Fail "Driver-store inventory could not be read. No removal was started: $($_.Exception.Message)"; exit 6 }
# Whose driver does the card use now (driver-owner.ps1)? Another program can ship its own build of this driver under
# our service name. Then its driver keeps working: the parts that both builds use stay. Ours is what is in a folder that
# this run removes.
$ourFolders = @(@($root) + @($pkgRows | ForEach-Object { $_.folder }) | Where-Object { $_ })
$owners = @(Read-DisplayDriverOwners)
$scope = Get-DriverRemovalScope -Owners $owners -Service (Read-DriverServiceImage) -OurFolders $ourFolders
if (-not $scope.ok) { Write-Fail "It is not known whose driver the graphics card uses. No removal was started: $($scope.detail)"; exit 6 }
$keepShared = ($scope.shared -eq 'keep')
if ($keepShared) { Write-Warn2 "$($scope.detail). That driver stays, with its service, the driver settings in the registry and the interrupt setting of the DisplayPort audio." }
# Smart App Control blocks the state worker amdgpu-state-installer.exe below as it blocks the installer's programs,
# so the uninstaller turns it off first, as install.ps1 does (common.ps1, Disable-SmartAppControl), when it finds
# anything of ours to remove. Running the uninstaller is the consent. A change that does not hold stops here,
# before any removal, with the steps to do it by hand.
$sac = Read-SmartAppControlState
Write-Info "Smart App Control: $($sac.detail)"
if ($sac.state -in @('on', 'evaluation') -and ($pkgs.Count -or $state)) {
    Write-Step 'Smart App Control'
    Write-Info $script:SacTurnOffText
    $desc = "turn Smart App Control off ($($sac.state) now): CI\Policy VerifiedAndReputablePolicyState = 0 (DWORD), CiTool.exe --refresh --json, and the value read back"
    $off = $null
    if ($DryRun -and -not $env:AMDGPU_WDDM_TEST_SAC) { Invoke-Change $desc { } | Out-Null }
    elseif ($DryRun) { [void](Invoke-Change $desc { }); $off = Disable-SmartAppControl }
    else { $off = Invoke-Change $desc { Disable-SmartAppControl } }
    if ($off -and $off.ok) { Write-Info "Smart App Control is off: $($off.detail)" }
    elseif ($off) {
        Write-Fail "Smart App Control did not turn off: $($off.detail)"
        Write-Fail "No removal was started. Turn Smart App Control off by hand: $($script:SacSteps). Then run the uninstaller again."
        exit 2
    }
} elseif ($sac.state -eq 'unknown') { Write-Warn2 "Smart App Control: state unknown ($($sac.detail)). If Windows blocks the uninstaller's programs, $($script:SacSteps)." }
Write-Step 'TheRock Python environments'
# Fail before driver or package removal. A refused/unfinished detach still needs the installed runtime.
$rocmRemoval = @(Invoke-RocmVenvDetach -Payload (Join-Path $root 'tools\hip\rocm'))
Assert-RocmVenvRemovalComplete $rocmRemoval
$removalDevice=$null
if($scope.card_stays) {
    Write-Info 'the graphics card does not use the driver package of this release: it is not stopped, and no driver state is archived'
} elseif($pkgs.Count -or ($state -and $state.driver_state_removal)) {
    $isRecovered=(-not $state) -or ([string]$state.phase -eq 'recovered-for-uninstall' -and
        (-not $state.PSObject.Properties['driver_state_removal'] -or -not $state.driver_state_removal -or [string]$state.driver_state_removal.phase -ne 'archived'))
    $devices=@(Get-Bc250Device)
    if($devices.Count -ne 1) {
        if($isRecovered -and $devices.Count -eq 0) {
            Write-Warn2 'no BC-250 GPU found while removing orphaned driver packages without installer state; skipping state archive'
        } else {
            throw 'state archive requires exactly one identified target device'
        }
    } else {
        $removalDevice=[string]$devices[0].DeviceID
        $pkgWorker=Join-Path $package 'payload\tools\amdgpu-state-installer.exe'
        $worker=Join-Path $root 'tools\amdgpu-state-installer.exe'
        if(-not (Test-Path -LiteralPath $worker -PathType Leaf) -and (Test-Path -LiteralPath $pkgWorker -PathType Leaf)) {
            $worker=$pkgWorker
        }
        # BD-298: the abandon step of a stopped install uses the worker of this package when the uninstaller runs from a
        # package folder: the installed worker can be of a release without that step.
        $abandonWorker=$(if(Test-Path -LiteralPath $pkgWorker -PathType Leaf){$pkgWorker}else{$worker})
        $missingState=(-not $state)
        $bound=$null; $releaseVer=$null; $defaultsVer=$null; $boundInfText=$null
        if($isRecovered) {
            try { $bound=Read-DriverSetBinding -InstanceId $removalDevice } catch { }
            if($missingState) {
                try { $releaseVer=[string](Get-ItemProperty -LiteralPath "$($script:SoftwareKey)\Release" -Name Version -ErrorAction SilentlyContinue).Version } catch { }
                try { $defaultsVer=[string](Get-ItemProperty -LiteralPath "$($script:ParametersKey)\DefaultsV2" -Name PackageProductVersion -ErrorAction SilentlyContinue).PackageProductVersion } catch { }
                if($bound -and $bound.ours -and $bound.inf_text) { $boundInfText=[string]$bound.inf_text }
            }
        }
        if($isRecovered -and (-not $bound -or -not $bound.ours)) {
            Write-Warn2 'the GPU is not bound to bc250kmd and installer state is missing; skipping state archive and removing orphaned driver packages'
            $removalDevice=$null
        } else {
            $product=Resolve-RemovalProductQuad -State $state -ReleaseVersion $releaseVer -DefaultsProductVersion $defaultsVer -BoundInfText $boundInfText
            if($isRecovered -and -not (Test-Path -LiteralPath $worker -PathType Leaf)) {
                Write-Warn2 "installer state and state worker are missing; skipping state archive (recovered product $product) and removing orphaned driver packages"
                $removalDevice=$null
            } else {
                if($missingState) {
                    Write-Warn2 "installer state is missing; recovering product identity $product for state archive and removal"
                    $state=[pscustomobject]@{
                        schema=1; phase='recovered-for-uninstall'; package_version=$product; install_root=$root
                        created_utc=[DateTime]::UtcNow.ToString('o'); driver_state=$null; driver_state_removal=$null
                    }
                }
                Invoke-Change 'freeze settings, stop the device, and durably archive final state before removing any component' {
                    Save-DriverStateBeforeRemoval -State $state -Worker $worker `
                        -AbandonWorker $abandonWorker -Product $product -Device $removalDevice -Save {param($s) Save-InstallState $s}
                } | Out-Null
            }
        }
    }
}
# Running the uninstaller IS the answer: nothing
# here asks the user to type YES for what they started. -Yes stays accepted, so every script written for the older
# uninstaller keeps working, and the refusals that protect a machine (a development-lab installation above, an
# unreadable driver store) are unchanged: those are not confirmations.
if ($scope.card_stays) { Write-Info 'removing amdgpu-wddm. The graphics card keeps the driver that it uses now' }
else { Write-Info 'removing the amdgpu-wddm driver and returning the GPU to Microsoft Basic Display Adapter' }
# Restore runs before removing any release files. Failure aborts removal and keeps the recovery tools. The default
# is to keep the Windows settings our optional tuning applied, and -RestoreSystemTuning restores them; neither is a
# question any more.
if (-not $RestoreSystemTuning -and -not $KeepSystemTuning) {
    Write-Info 'Windows tuning: the machine-wide settings it applied are kept. -RestoreSystemTuning restores them during this removal.'
}
if ($RestoreSystemTuning) { Invoke-SelectedSystemTuning -Selected $true -Action RestoreAll -PackageRoot $package }
else { Write-Info 'Windows tuning is kept. Use -RestoreSystemTuning to restore managed settings.' }
Write-Info 'The Windows tuning recovery journal in ProgramData\amdgpu-wddm\system-tuning is retained.'
$hasTuning = Test-Path -LiteralPath (Join-Path $package 'payload\system-tuning\system-tuning.ps1')
if (-not $hasTuning) { $hasTuning = Test-Path -LiteralPath (Join-Path $package 'system-tuning\system-tuning.ps1') }
if ($hasTuning) {
    Invoke-Change 'keep the verified Windows tuning recovery tools for this and other accounts after removal' { Save-SystemTuningRecovery -PackageRoot $package } | Out-Null
}
if (-not $state -and -not (Test-Path -LiteralPath $root) -and -not $pkgs.Count) {
    # No installation, but an earlier release (or an uninstaller older than this one) can have left per-user data.
    $userData = @(Get-OurUserDataDirs)
    if ($userData.Count) {
        Write-Step 'Per-user data'
        Invoke-Change "remove the per-user data an earlier release left (shader caches, the recent-launch list, DWM observations): $($userData -join ', ')" {
            foreach ($d in $userData) { Remove-UserDataExceptTuning $d }
        } | Out-Null
        Write-Host 'No amdgpu-wddm installation found; the per-user data of an earlier release is removed.' -ForegroundColor Green; exit 0
    }
    Write-Host 'Nothing to remove: no amdgpu-wddm installation found.' -ForegroundColor Green; exit 0
}
Write-Step 'Extras: llama.cpp, Ollama'
# First, while its own folder is still there, each extra undoes what it registered itself; then the registrations the
# installer made for it. Its files go with the install root further down.
$componentManifest = $null
try { $componentManifest = Read-ComponentsManifest $here } catch { Write-Log "   components.json: $($_.Exception.Message)" }
Invoke-ComponentUnregister $state $componentManifest
Remove-ComponentRegistrations $state

Write-Step 'Scheduled task, RunOnce entry, shortcuts'
# Every task of ours, not only the one this release registers: a task that an older release named differently would
# otherwise stay and run a script that is gone.
$tasks = @(Get-OurScheduledTasks)
Invoke-Change "unregister our scheduled task(s): $(if ($tasks.Count) { $tasks -join ', ' } else { "none on this computer (this release registers '$($script:TaskName)', '$($script:WindowTaskName)' and '$($script:StartupTaskName)')" })" {
    # Safe Mode runs no Task Scheduler service: then the task stays, and running uninstall.cmd again later removes it.
    foreach ($name in $tasks) {
        try {
            $t = Get-ScheduledTask -TaskName $name -ErrorAction SilentlyContinue
            if ($t) { if ($t.State -eq 'Running') { Stop-ScheduledTask -TaskName $name }; Unregister-ScheduledTask -TaskName $name -Confirm:$false }
        } catch { Write-Warn2 "scheduled task '$name' not removed ($($_.Exception.Message)); run uninstall.cmd again after a normal start" }
    }
} | Out-Null
Invoke-Change "remove the RunOnce entry '$($script:RunOnceName)'" { Remove-ItemProperty -LiteralPath $script:RunOnceKey -Name $script:RunOnceName -ErrorAction SilentlyContinue } | Out-Null
# Every shortcut this installer can write, in the Start menu and on the desktop (common.ps1,
# Get-ControlShortcutPaths): one list for the install and the uninstall, so an icon the install put on the desktop
# cannot stay behind. The list carries the names of an older release as well ("amdgpu-wddm Control"): those go only
# when they point at our control application, and a file of that name that points elsewhere stays.
foreach ($sc in @(Get-ControlShortcutPaths | Where-Object { -not [bool]$_.legacy })) {
    Invoke-Change "remove the $($sc.where) shortcut $($sc.path)" { Remove-Item -LiteralPath $sc.path -Force -ErrorAction SilentlyContinue } | Out-Null
}
Remove-LegacyControlShortcuts -OwnTargets @(Get-OwnControlTargets -InstallRoots @($root))

Write-Step 'DisplayPort audio interrupt'
# The one value the install changed on the GPU's HD Audio function (BD-092, common.ps1): back as it was, or removed
# when there was none. Before the driver package goes, so the function is restarted while the audio endpoint of our
# driver can still exist. A value that is not the one the install wrote belongs to whoever wrote it and stays.
$audioRecord = @()
if ($state -and $state.PSObject.Properties['hda_msi'] -and ($null -ne $state.hda_msi)) { $audioRecord = @($state.hda_msi) }
if (-not $audioRecord.Count) { Write-Info 'no record of a change to the HD Audio function in the installer state: nothing to put back' }
elseif ($keepShared) { Write-Info "$($script:AudioMsiValue) of the GPU's HD Audio function: kept for the driver that stays" }
else {
    $audioPlan = @(Get-GpuAudioMsiRestorePlan -Recorded $audioRecord -Readings (Read-GpuAudioMsi) -Wrote 1)
    Write-Info "GPU HD Audio function: $(Format-GpuAudioMsiPlan $audioPlan)"
    foreach ($audio in @($audioPlan | Where-Object { $_.write -or $_.drop })) {
        try {
            Invoke-Change "$($audio.key): $(Format-GpuAudioMsiPlan @($audio)), then pnputil /restart-device for that one function" {
                if ($audio.drop) { Remove-GpuAudioMsiValue $audio.key } else { Set-GpuAudioMsiValue $audio.key $audio.value }
                $check = Test-GpuAudioMsi -InstanceId $audio.instance -Expected $audio.value
                if (-not $check.ok) { throw "$($script:AudioMsiValue) reads back as '$($check.value)'" }
                $restart = Restart-GpuAudioDevice -InstanceId $audio.instance
                Write-Info "pnputil /restart-device: exit $($restart.code), device status '$($restart.status)' after $($restart.seconds) s"
                Write-Log $restart.text
                # A pnputil that did not return inside the budget is its own answer, not a failed device status.
                if ($restart.timed_out) { throw "pnputil /restart-device did not return within $($script:AudioRestartWaitSeconds) s (process $($restart.id) is still running; it was not stopped, because a kernel PnP restart cannot be taken back)" }
                if (-not $restart.ok) { throw "the HD Audio function did not come back within $($script:AudioRestartWaitSeconds) s (pnputil exit $($restart.code), status '$($restart.status)')" }
            } | Out-Null
        } catch {
            Write-Warn2 ("the HD Audio function $($audio.instance) keeps $($script:AudioMsiValue) as this release set it: " +
                "$($_.Exception.Message). Remove the value by hand (regedit, as an administrator) under $($audio.key), or leave it: " +
                'it changes nothing but the interrupt of the DisplayPort audio endpoint.')
        }
    }
}

Write-Step 'Graphics waiting time'
# TdrDelay under Windows' own GraphicsDrivers key: how long Windows waits for the graphics before it resets them
# (BD-079, install.ps1). Back as it was, or removed when there was none. A value that is not the one this release
# wrote belongs to whoever wrote it (the tester, or the control application's Help page) and stays, the same rule the
# HD Audio interrupt follows above. Before the driver package goes, while the value still matters for this boot.
$tdrRecord = $null
if ($state -and $state.PSObject.Properties['tdr_delay'] -and ($null -ne $state.tdr_delay)) { $tdrRecord = $state.tdr_delay }
if (-not $tdrRecord) { Write-Info 'no record of a change to the graphics waiting time in the installer state: nothing to put back' }
else {
    $tdrNow = Read-RegistryValues $script:GraphicsDriversKey
    $has = $tdrNow.ContainsKey('TdrDelay')
    $now = $(if ($has) { $tdrNow['TdrDelay'] } else { $null })
    if (-not (Test-RegistryValueSame $now $tdrRecord.wrote)) {
        Write-Info "TdrDelay is $(if ($has) { Format-RegistryValue $now } else { 'absent' }), not the $(Format-RegistryValue $tdrRecord.wrote) this release wrote: kept"
    } elseif ($tdrRecord.present) {
        Invoke-Change "$($script:GraphicsDriversKey): TdrDelay back to $(Format-RegistryValue $tdrRecord.previous), the value from before the install" {
            New-ItemProperty -LiteralPath $script:GraphicsDriversKey -Name TdrDelay -Value ([int]$tdrRecord.previous) -PropertyType DWord -Force | Out-Null
        } | Out-Null
    } else {
        Invoke-Change "$($script:GraphicsDriversKey): remove TdrDelay (there was none before the install, so Windows waits its own 2 seconds again)" {
            Remove-ItemProperty -LiteralPath $script:GraphicsDriversKey -Name TdrDelay -ErrorAction SilentlyContinue
        } | Out-Null
    }
}

Write-Step 'Graphics registration and driver'
$dev = @(Get-Bc250Device)
# Read the board identity before Windows removes the driver package.
$efiRecovery = Get-EfiRecoveryState -State $state
$efiDecision = $null
if ($efiRecovery.Valid -and ($RemoveEfiStage -or $efiRecovery.HasStage)) {
    # A subsequent install must finish this rollback before it can promote a boot entry.
    if ($efiRecovery.HasStage -and $efiRecovery.Action -ne 'rollback' -and -not $DryRun) {
        Set-StateValue $state 'efi_deferred' 'rollback'
        Save-InstallState $state
    }
    try {
        $board = @(Get-CimInstance Win32_BaseBoard -ErrorAction Stop)
        $bios = @(Get-CimInstance Win32_BIOS -ErrorAction Stop)
        $efiDecision = Get-EfiBoardDecision -Devices $dev -Board $board -Bios $bios
        if ($efiDecision.Allowed -isnot [bool]) { throw 'Invalid board decision' }
    } catch {
        $efiDecision = [pscustomobject]@{ Allowed = $false; Reason = 'unreadable'; Warning = 'Cannot confirm the board. EFI files, boot entries and recovery data are kept.' }
    }
}
if ($dev.Count -eq 1) {
    $key = Get-DeviceDriverKey -InstanceId $dev[0].DeviceID
    if ($key -and (Test-RemovedPackage (Read-DeviceDriverOwner $dev[0].DeviceID)) -and -not (Test-DriverPackageClassKey -ClassKey $key)) {
        Invoke-Change "remove UserModeDriverName, UserModeDriverNameWow, VulkanDriverName and VulkanDriverNameWow from $key" {
            foreach ($n in 'UserModeDriverName', 'UserModeDriverNameWow', 'VulkanDriverName', 'VulkanDriverNameWow') { Remove-ItemProperty -LiteralPath $key -Name $n -ErrorAction SilentlyContinue }
        } | Out-Null
    }
}
# The OpenGL ICD (BD-076): exactly what the install wrote goes, and a value that was there before the first install of
# ours comes back. A value that is not the one this release wrote belongs to whoever wrote it and stays, the rule
# TdrDelay follows above. Without a record in the installer state (an older release, or a state file that is gone) the
# two name values are judged by the install root they name and the four numbers go with the name value of their half.
# This step is outside the one-device guard above on purpose, and before the Files step below, because the files go
# whatever the device looks like: a registration kept while its DLL is deleted leaves every OpenGL application of the
# computer without an ICD and without the software renderer that no registration at all gives it. A stale
# UserModeDriverName only concerns our own device; a stale OpenGLDriverName concerns every OpenGL program.
$glKeys = @(Get-OpenGlRegisteredClassKeys -PreferredKey $(if ($dev.Count -eq 1) { Get-DeviceDriverKey -InstanceId $dev[0].DeviceID } else { $null }))
if (-not $glKeys.Count) { Write-Info 'the OpenGL ICD registration: no OpenGL value in any display class key' }
foreach ($glKey in $glKeys) {
    if (Test-DriverPackageClassKey -ClassKey $glKey) { continue } # PnP owns the package's HKR values.
    $glNow = Read-RegistryValues $glKey
    $glPrev = @()
    if ($state -and $state.PSObject.Properties['opengl_icd_previous'] -and $state.opengl_icd_previous) { $glPrev = @($state.opengl_icd_previous) }
    $glWrote = @()
    if ($state -and $state.PSObject.Properties['opengl_icd'] -and $state.opengl_icd) { $glWrote = @($state.opengl_icd) }
    $glPlan = @(Get-OpenGlRestorePlan -Previous $glPrev -Wrote $glWrote -Current $glNow -InstallRoot $root)
    if (@($glPlan | Where-Object { $_.action -eq 'restore' -or $_.action -eq 'remove' }).Count) {
        Invoke-Change "the OpenGL ICD registration in ${glKey}: $(Format-OpenGlRestorePlan $glPlan)" {
            Write-OpenGlRestore -ClassKey $glKey -Plan $glPlan
        } | Out-Null
    } else { Write-Info "the OpenGL ICD registration in ${glKey}: $(Format-OpenGlRestorePlan $glPlan)" }
}
$icdJson = Join-Path $root 'vulkan\radeon_icd.json'
Invoke-Change "remove '$icdJson' from $($script:KhronosKey)" { Remove-ItemProperty -LiteralPath $script:KhronosKey -Name $icdJson -ErrorAction SilentlyContinue } | Out-Null
$icdJsonWow = Join-Path $root 'wow64\vulkan\radeon_icd.json'
Invoke-Change "remove '$icdJsonWow' from $($script:KhronosKeyWow)" { Remove-ItemProperty -LiteralPath $script:KhronosKeyWow -Name $icdJsonWow -ErrorAction SilentlyContinue } | Out-Null
# An entry of an older release of ours, whose install root was another folder, would keep the Vulkan loader looking
# for a file that is gone. Only a name that carries our release name and ends with radeon_icd.json is ours.
$icdLeft = @(Get-OurVulkanIcdValues | Where-Object { $_.name -ne $icdJson -and $_.name -ne $icdJsonWow })
if ($icdLeft.Count) {
    Invoke-Change "remove the Vulkan entries of older releases of ours: $(@($icdLeft | ForEach-Object { "$($_.key) '$($_.name)'" }) -join ', ')" {
        foreach ($v in $icdLeft) { Remove-ItemProperty -LiteralPath $v.key -Name $v.name -ErrorAction SilentlyContinue }
    } | Out-Null
}
# The policy keys: the 64-bit view that everything of ours writes (the router opens it with KEY_WOW64_64KEY), the
# 32-bit view in case an older release wrote one, and the control application's own preferences of the account that
# runs this uninstaller. Another account keeps its preferences, which are window state only.
$softwareKeyWow = "HKLM:\SOFTWARE\WOW6432Node\$($script:ReleaseName)"
$userKey = "HKCU:\Software\$($script:ReleaseName)"
# BD-296 + BD-223: the driver's copies of the desktop route switches (Parameters DwmForceCpu and DwmUseDxvk) go in the
# same step as the router's key, first: the service key below takes Parameters with it only once the driver is
# unloaded, and the two copies of each switch go together.
if ($keepShared) {
    Invoke-Change "remove $($script:SoftwareKey)\Release (release record) and $userKey. The other settings in $($script:SoftwareKey) stay, because the driver that stays reads them" {
        foreach ($k in @("$($script:SoftwareKey)\Release", $userKey)) { Remove-Item -LiteralPath $k -Recurse -Force -ErrorAction SilentlyContinue }
    } | Out-Null
} else {
    Invoke-Change "remove $($script:ParametersKey)\DwmForceCpu, $($script:ParametersKey)\DwmUseDxvk, $($script:SoftwareKey) (router policy, application profile, release record), $softwareKeyWow and $userKey" {
        Remove-ItemProperty -LiteralPath $script:ParametersKey -Name DwmForceCpu -Force -ErrorAction SilentlyContinue
        Remove-ItemProperty -LiteralPath $script:ParametersKey -Name DwmUseDxvk -Force -ErrorAction SilentlyContinue
        foreach ($k in @($script:SoftwareKey, $softwareKeyWow, $userKey)) { Remove-Item -LiteralPath $k -Recurse -Force -ErrorAction SilentlyContinue }
    } | Out-Null
}
# The H.264 encoder MFT (driver/umd/mft-h264/INSTALL.md): the class id key with its InprocServer32, the transform key
# and our membership in the video encoder category. The keys go before the files below, so that no COM registration
# is left pointing at a DLL that is gone. The category key itself stays while another encoder of the machine is in it,
# and MediaFoundation\Transforms is Windows' own. A release that never registered the encoder has nothing here.
$mftKeys = @(Get-MftRegistrationKeysPresent -ClassesKey $script:ClassesKey)
$mftForeign = Test-MftRegistrationForeign -ClassesKey $script:ClassesKey -OurFolders $ourFolders
if ($mftForeign) { Write-Info 'the H.264 encoder MFT registration names the DLL of another program: kept' }
else {
    Invoke-Change "remove the H.264 encoder MFT registration ($(if ($mftKeys.Count) { $mftKeys -join ', ' } else { 'no key of ours present' }))" {
        [void](Remove-MftRegistration -ClassesKey $script:ClassesKey)
        # The computer answers, not the return value: a key the access rights kept is named here, because the files below
        # go whatever happens and a key that stays would name a DLL that is gone.
        $left = @(Get-MftRegistrationKeysPresent -ClassesKey $script:ClassesKey)
        if ($left.Count) { Write-Warn2 "the H.264 encoder MFT registration is still on this computer: $($left -join ', '). Remove these keys by hand (regedit, as an administrator): the file they name goes with the install root below." }
    } | Out-Null
}

# The GPU leaves the driver now, under the running desktop: pnputil has no documented way to defer the removal of a
# driver from a started device to the next restart, and a package kept until then could leave the GPU without a
# driver at that start. The restart that ends the uninstall gives a fresh session (BD-060, common.ps1).
if (-not $pkgs.Count) { Write-Info 'no bc250kmd driver package in the driver store' }
$packageRestart = $false
foreach ($p in $pkgs) {
    try {
        $deleteResult = Invoke-Change "pnputil /delete-driver $p /uninstall /force$(if (-not $scope.card_stays) { ' (the GPU falls back to Microsoft Basic Display Adapter)' })" {
            $n = Invoke-Native pnputil.exe @('/delete-driver', $p, '/uninstall', '/force')
            Write-Log $n.text
            if ($n.code -ne 0 -and $n.code -ne 3010) { throw "pnputil /delete-driver $p exit $($n.code): $($n.text)" }
            return $n.code
        }
        if ($deleteResult -eq 3010) { $packageRestart = $true }
    } catch { Write-Fail "Driver removal failed. Driver files and service are kept. Run uninstall again after resolving this error: $($_.Exception.Message)"; exit 6 }
}
if (-not $DryRun) {
    try { $packagesLeft = @(Get-OurDriverPackages) }
    catch { Write-Fail "Driver removal could not be verified. Driver files and service are kept: $($_.Exception.Message)"; exit 6 }
    if ($packagesLeft.Count) {
        Write-Warn2 "Driver packages remain ($($packagesLeft -join ', ')). Driver files and service are kept. Restart if requested, then run uninstall again."
        if ($packageRestart) { exit 3010 }
        exit 6
    }
}
if($removalDevice) {
    Invoke-Change 'enable the archived, removed device for its inbox display driver' {
        $enabled=Invoke-Native pnputil.exe @('/enable-device',$removalDevice)
        if($enabled.code -notin @(0,3010)){throw "inbox device enable failed: $($enabled.text)"}
    } | Out-Null
}
Invoke-Change 'pnputil /scan-devices (bind the GPU to its inbox driver now)' { [void](Invoke-Native pnputil.exe @('/scan-devices')) } | Out-Null
$serviceKey = Split-Path $script:ParametersKey
# The start-screen picture: its value goes first and on its own. The service key below takes the
# whole of Parameters with it, but only once the driver is unloaded, and a 0 that outlives this uninstall would turn
# the picture off for the next install without anybody asking for that.
if (-not $keepShared -and $null -ne (Read-RegistryValues $script:ParametersKey)['BootLogo']) {
    Invoke-Change "remove $($script:ParametersKey)\BootLogo (the start-screen choice of this release)" {
        Remove-ItemProperty -LiteralPath $script:ParametersKey -Name BootLogo -Force -ErrorAction SilentlyContinue
    } | Out-Null
}
if ($keepShared) { Write-Info "the $($script:ServiceName) service entry and its settings in ${serviceKey}: kept for the driver that stays" }
else {
    Invoke-Change "remove the bc250kmd service entry and its settings in $serviceKey (sc.exe delete; finished at the restart if the driver is still loaded)" {
        if (Get-Service -Name $script:ServiceName -ErrorAction SilentlyContinue) { [void](Invoke-Native sc.exe @('delete', $script:ServiceName)) }
        # SCM owns S and Parameters lifetime. The verified protected final archive and
        # independent original board record remain under DriverData after deletion.
    } | Out-Null
}
if (-not $DryRun -and $state -and $state.PSObject.Properties['driver_state_removal'] -and $state.driver_state_removal) {
    Set-StateValue $state 'driver_state_removal' $null
    Save-InstallState $state
}

Write-Step 'TPM servicer'
$tpmUninstDesc = 'stop and remove Bc250TpmCore service and tpmserv.inf driver package (preserving %ProgramData%\BC250\tpm and \EFI\BC250\tpm)'
$tpmUninst = $null
if ($DryRun) {
    [void](Invoke-Change $tpmUninstDesc { })
    $tpmUninst = Uninstall-TpmServicer -DryRun
} else {
    $tpmUninst = Invoke-Change $tpmUninstDesc {
        Uninstall-TpmServicer
    }
}
if ($tpmUninst) {
    if (@($tpmUninst.removed_packages).Count -or @($tpmUninst.removed_devnodes).Count) {
        Write-Info "TPM servicer removed: driver package(s)=$(@($tpmUninst.removed_packages) -join ','), devnode(s)=$(@($tpmUninst.removed_devnodes) -join ','); TPM state preserved"
    } else {
        Write-Info 'TPM servicer: no active tpmserv package or devnode found; TPM state preserved'
    }
    foreach ($tw in @($tpmUninst.warnings)) { Write-Warn2 "TPM servicer uninstall: $tw" }
}

# Run EFI stage revert BEFORE Files removes $root, because Invoke-EfiStageRevert compiles EfiStage.cs
# from $InstallRoot\installer\EfiStage.cs when uninstall.ps1 runs out of the installed tree.
$hasEfiState = [bool]($RemoveEfiStage -or $efiRecovery.HasStage)
$keepEfiRecovery = $hasEfiState -or -not $efiRecovery.Valid
if (-not $efiRecovery.Valid) {
    Write-Warn2 $efiRecovery.Warning
} elseif ($hasEfiState -and -not $efiDecision.Allowed) {
    Write-Warn2 "EFI stage removal skipped. $($efiDecision.Warning)"
} elseif ($hasEfiState) {
    Write-Step 'EFI stage'
    $recordedStage = if ($efiRecovery.HasStage) { $state.efi_stage } else { $null }
    $efiTargetDisk = if ($recordedStage) { [int]$recordedStage.disk_number } else { -1 }
    $efiRevertDesc = "revert EFI stage boot entry and \\EFI\\BC250 stage files ($(if ($RemoveEfiTpmState) { 'removing \\EFI\\BC250\\tpm as requested' } else { 'preserving \\EFI\\BC250\\tpm state' }))"
    $efiRevert = $null
    try {
        if ($DryRun) {
            [void](Invoke-Change $efiRevertDesc { })
            $efiRevert = Invoke-EfiStageRevert -ConfirmRemoveTpmState ([bool]$RemoveEfiTpmState) -TargetDisk $efiTargetDisk -RecordedStage $recordedStage -DryRun $true
        } else {
            $efiRevert = Invoke-Change $efiRevertDesc {
                Invoke-EfiStageRevert -ConfirmRemoveTpmState ([bool]$RemoveEfiTpmState) -TargetDisk $efiTargetDisk -RecordedStage $recordedStage -DryRun $false
            }
        }
        if ($efiRevert -and $efiRevert.ok -is [bool] -and $efiRevert.ok) {
            # A restart during file removal must not repeat a completed revert.
            if ($efiRecovery.HasStage -and -not $DryRun) {
                Set-StateValue $state 'efi_stage' $null
                Set-StateValue $state 'efi_deferred' $null
                if ($state.phase -eq 'efi-cks-pending') { Set-StateValue $state 'phase' 'new' }
                Save-InstallState $state
            }
            Write-Info "EFI stage reverted on $($efiRevert.media_route); $(if ($RemoveEfiTpmState) { 'pre-OS TPM state removed' } else { '\\EFI\\BC250\\tpm preserved' })"
            $keepEfiRecovery = $false
        } elseif ($efiRevert) {
            Write-Warn2 "EFI stage revert reported: $($efiRevert.refusal)"
        } else {
            Write-Warn2 'EFI stage revert returned no result.'
        }
    } catch {
        Write-Warn2 "EFI stage revert failed: $($_.Exception.Message)"
    }
}

Write-Step 'Files'
if ($state -and $state.PSObject.Properties['adl_path_entries'] -and @($state.adl_path_entries).Count) {
    Invoke-Change 'remove the recorded ADL directories from machine PATH' {
        $path = Get-MachinePath
        $next = Get-AdlMachinePathPlan -Current $path.value -Previous @($state.adl_path_entries)
        if ($next -cne $path.value) { Set-MachinePath $next $path.kind }
        Set-StateValue $state 'adl_path_entries' @()
        Save-InstallState $state
    } | Out-Null
}
# The HIP folder's entry of the machine PATH that install.ps1 appended, and no other entry (common.ps1).
$hipEntries = @(@((Get-HipPathEntry $root), $(if ($state -and $state.PSObject.Properties['hip_path_entry']) { [string]$state.hip_path_entry })) | Where-Object { $_ } | Select-Object -Unique)
$hipOnPath = @($hipEntries | Where-Object { Test-PathEntry (Get-MachinePath).value $_ })
if ($hipOnPath.Count) {
    Invoke-Change "remove $($hipOnPath -join ', ') from the machine PATH (the HIP runtime folder of this release)" {
        $p = Get-MachinePath
        $v = $p.value
        foreach ($e in $hipOnPath) { $v = Remove-PathEntry $v $e }
        Set-MachinePath $v $p.kind
    } | Out-Null
}
# An install that self-update switched has a control folder that is a junction into apps\ (docs/design/self-update.md),
# and an interrupted switch can leave control.new or control.prev. The links go first, as links, so that the removal
# of the install root walks each file once and never through a link.
foreach ($leaf in 'control', 'control.new', 'control.prev') {
    $link = Join-Path $root $leaf
    if ((Test-Path -LiteralPath $link) -and ((Get-Item -LiteralPath $link -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        Invoke-Change "remove the link $link (its apps folder under $root\apps goes with the install root)" { [IO.Directory]::Delete($link) } | Out-Null
    }
}
if ($keepEfiRecovery) {
    # Retain EFI recovery data, not a claim that the removed driver is still installed.
    # An unrecognized record must remain intact for manual recovery.
    if ($state -and $efiRecovery.Valid -and -not $DryRun) {
        Set-StateValue $state 'phase' 'new'
        Set-StateValue $state 'package_version' $null
        Set-StateValue $state 'driver_set' $null
        Save-InstallState $state
    }
    Write-Warn2 'EFI removal is incomplete. The installer and its state are kept for recovery.'
    Invoke-Change "remove the payload under $root and keep the installer for EFI recovery" {
        if (Test-Path -LiteralPath $root -PathType Container) {
            foreach ($child in Get-ChildItem -LiteralPath $root -Force) {
                if ($child.Name -notin @('installer', 'uninstall.cmd', 'manifest.json')) {
                    Remove-PathOrSchedule $child.FullName
                }
            }
        }
    } | Out-Null
} else {
    Invoke-Change "remove $root" { Remove-PathOrSchedule $root } | Out-Null
}
# The D3D9 stub in System32 and its x86 copy in SysWOW64 (BD-064), each kept when it was there before the install.
# This release installs no stub (D3D9 goes through D3D9On12). The releases up to 0.7.213.102-tester.17 did; an install
# of this release removes their stub, and this step stays for a stub that is still there (in use at that install and
# not yet removed by a restart, or put back by hand).
foreach ($s in @(@{ dir = 'System32'; flag = 'stub_existed' }, @{ dir = 'SysWOW64'; flag = 'stub_wow_existed' })) {
    $stub = Join-Path $env:windir "$($s.dir)\bc250umd.dll"
    $stubExisted = $false
    if ($state -and $state.($s.flag)) { $stubExisted = $true }
    if (-not $stubExisted) { Invoke-Change "remove $stub" { Remove-PathOrSchedule $stub } | Out-Null }
    else { Write-Info "$stub was there before the install: kept" }
    foreach ($o in @(Get-ChildItem -LiteralPath (Split-Path $stub) -File -Filter 'bc250umd.dll.old-*' -ErrorAction SilentlyContinue)) {
        Invoke-Change "remove $($o.FullName) (old copy of a stub replaced while in use)" { Remove-PathOrSchedule $o.FullName } | Out-Null
    }
}
$fwExisted = $false
if ($state -and $state.firmware_dir_existed) { $fwExisted = $true }
if ($state -and $state.firmware_delivery -ceq 'driver-store-v1') {
    Write-Info 'firmware belongs to the driver package; no separate firmware folder is removed'
} elseif ($keepShared) {
    Write-Info "$($script:FirmwareInstallDir): kept, because the driver that stays can read its firmware there"
} elseif (-not $fwExisted) {
    Invoke-Change "remove $($script:FirmwareInstallDir)" { Remove-PathOrSchedule $script:FirmwareInstallDir } | Out-Null
    $bcExisted = $false
    if ($state -and $state.bc250_dir_existed) { $bcExisted = $true }
    if (-not $bcExisted) {
        Invoke-Change 'remove C:\BC250 if it is empty' {
            if ((Test-Path -LiteralPath 'C:\BC250') -and -not @(Get-ChildItem -LiteralPath 'C:\BC250' -Force).Count) { Remove-Item -LiteralPath 'C:\BC250' -Force }
        } | Out-Null
    }
} else { Write-Info "$($script:FirmwareInstallDir) was there before the install: kept" }

Write-Step 'Downloaded models'
Remove-ComponentModels $state ([bool]$RemoveModels)

Write-Step 'Certificate'
$thumb = $null
if ($state -and $state.cert_thumbprint) { $thumb = $state.cert_thumbprint }
if (-not $thumb) {
    $cer = Join-Path $package 'payload\cert\amdgpu-wddm-release.cer'
    if (Test-Path -LiteralPath $cer) { $thumb = (New-Object Security.Cryptography.X509Certificates.X509Certificate2 -ArgumentList $cer).Thumbprint }
}
if ($thumb) {
    Invoke-Change "remove certificate $thumb from LocalMachine Root and TrustedPublisher" {
        foreach ($store in 'Root', 'TrustedPublisher') { Get-ChildItem "Cert:\LocalMachine\$store" | Where-Object { $_.Thumbprint -eq $thumb } | Remove-Item -Force }
    } | Out-Null
} else { Write-Warn2 'release certificate thumbprint unknown: the certificate of this release is removed by its subject below' }
# Every test certificate of ours, by subject: the one of this release when its thumbprint was not known, and the one of
# every older release that another install left in the stores. Only a certificate whose subject carries our release
# name is ours, and we sign nothing else with it.
$certsLeft = @(Get-OurCertificates | Where-Object { $_.thumbprint -ne $thumb })
if ($certsLeft.Count) {
    Invoke-Change "remove $($certsLeft.Count) more test certificate(s) of ours: $(@($certsLeft | ForEach-Object { "$($_.store) $($_.thumbprint)" }) -join ', ')" {
        foreach ($c in $certsLeft) { Get-ChildItem "Cert:\LocalMachine\$($c.store)" | Where-Object { $_.Thumbprint -eq $c.thumbprint } | Remove-Item -Force -ErrorAction SilentlyContinue }
    } | Out-Null
} else { Write-Info 'no other test certificate of ours in Root or TrustedPublisher' }

Write-Step 'Test signing'
$setByUs = ($state -and $state.testsigning_set_by_installer)
$off = [bool]$DisableTestSigning
# What the installer turned on, the uninstaller turns off again, without asking. -KeepTestSigning
# leaves it on for a tester who installs another build of ours next.
if ($setByUs -and $keepShared -and -not $off) {
    Write-Info 'test signing was turned on by this installer. It stays on, because the driver that stays can need it (-DisableTestSigning turns it off)'
} elseif (-not $off -and -not $KeepTestSigning -and $setByUs) {
    Write-Info 'test signing was turned on by this installer, so it is turned off again now (-KeepTestSigning leaves it on)'
    $off = $true
}
if ($off) {
    Invoke-Change "bcdedit /set '{current}' testsigning off" {
        $n = Invoke-Native bcdedit.exe @('/set', '{current}', 'testsigning', 'off')
        if ($n.code -ne 0) { Write-Warn2 "bcdedit failed: $($n.text)" }
    } | Out-Null
    if ($state -and $state.bitlocker -eq 'Suspend') { Write-Info 'BitLocker: changing the boot options again; if BitLocker is on, have the recovery key ready or suspend it first.' }
} else { Write-Info 'test signing left as it is' }

Write-Step 'Installer state'
# The control application's backups and action log (%ProgramData%\amdgpu-wddm\control) belong to the tester: kept.
$dataRoot = Split-Path $script:StateDir
$controlData = Join-Path $dataRoot 'control'
# The installer state includes the kept repair sets (installer\packages) and the running-release witness: without it
# the control application names no running release until a new install verifies one.
# The folder a single-file setup unpacks itself into (%ProgramData%\amdgpu-wddm\setup\<version>, Payload.cs). The
# window that finishes an installation removes its own; this removes what an interrupted run, or an installation made
# by a release before that folder was cleaned up, left behind.
$setupData = Join-Path $dataRoot 'setup'
# The self-update folder (docs/design/self-update.md): the update record, the transaction and the release packages
# that an update handed to their setup window. Nothing in it is the tester's.
$updateData = Join-Path $dataRoot 'update'
$stateAction = if ($keepEfiRecovery) { "keep the installer state $($script:StateDir) for EFI recovery and remove" }
               else { "remove the installer state $($script:StateDir) (with the kept repair sets and the running-release witness)," }
Invoke-Change "$stateAction $setupData, $updateData, $dataRoot\start-confirm.log, $dataRoot\start-confirm-run.json and $dataRoot\dwm-baseline.json" {
    if ($script:UninstallLock) {
        $script:UninstallLock.Dispose()
        $script:UninstallLock = $null
    }
    if (-not $keepEfiRecovery) { Remove-PathOrSchedule $script:StateDir }
    if (Test-Path -LiteralPath $setupData) { Remove-PathOrSchedule $setupData }
    if (Test-Path -LiteralPath $updateData) { Remove-PathOrSchedule $updateData }
    Remove-Item -LiteralPath (Join-Path $dataRoot 'start-confirm.log') -Force -ErrorAction SilentlyContinue
    # The run marker of the logon start-confirm task (BD-335, start-confirm-core.ps1 Get-StartConfirmRunMarkerPath).
    Remove-Item -LiteralPath (Join-Path $dataRoot 'start-confirm-run.json') -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath (Join-Path $dataRoot 'dwm-baseline.json') -Force -ErrorAction SilentlyContinue
    if ((Test-Path -LiteralPath $dataRoot) -and -not @(Get-ChildItem -LiteralPath $dataRoot -Force).Count) { Remove-Item -LiteralPath $dataRoot -Force }
} | Out-Null
# The game profiles (%ProgramData%\amdgpu-wddm\profiles, app-profiles.ps1) are the administrator's files: kept, and
# the next install reads them again.
if (Test-Path -LiteralPath (Join-Path $dataRoot 'profiles')) { Write-Info "$dataRoot\profiles (game profiles of the administrator): kept" }
Write-Step 'Per-user data'
$userData = @(Get-OurUserDataDirs)
if ($userData.Count) {
    Invoke-Change "remove the per-user data of this release (shader caches, the recent-launch list, DWM observations; the Nagi wallpaper picture and the tuning journal stay): $($userData -join ', ')" {
        foreach ($d in $userData) { Remove-UserDataExceptTuning $d }
    } | Out-Null
} else { Write-Info 'no per-user data of ours' }
if (Test-Path -LiteralPath $controlData) { Write-Info "kept: $controlData (the control application's setting backups and action log; delete it by hand if you do not need them)" }

# What of this release is still on the computer. The tester's clean-slate check, and the one place a host test or a
# support report reads it from. Reads only, and a probe that cannot read says so instead of claiming the item is gone.
Write-Step 'What is left of this release'
$footprint = @(Get-ReleaseFootprint -InstallRoot $root -State $state -KeepShared $keepShared `
    -MftKeys @(if (-not $mftForeign) { Get-MftRegistrationKeysPresent -ClassesKey $script:ClassesKey }))
$footprint += @(Get-ComponentFootprint $state ([bool]$RemoveModels))
$footprint += @(Get-RocmVenvFootprint)
foreach ($f in $footprint) {
    if ($keepEfiRecovery -and $f.item -in @('install root', 'installer state')) { $f.kept = $true }
    $mark = 'gone'
    if (-not $f.known) { $mark = 'UNKNOWN' } elseif ($f.present -and $f.kept) { $mark = 'kept' } elseif ($f.present) { $mark = 'LEFT' }
    Write-Host ('   [{0,-4}] {1,-24} {2}' -f $mark, $f.item, $f.detail) -ForegroundColor $(if ($mark -eq 'LEFT') { 'Yellow' } else { 'Gray' })
    Write-Log ('   footprint {0}: {1} {2}' -f $f.item, $mark, $f.detail)
}
$left = @($footprint | Where-Object { $_.present -and -not $_.kept })
$unknown = @($footprint | Where-Object { -not $_.known })
if ($DryRun) {
    Write-Host ''
    Write-Host "Dry run complete: nothing was changed, so the list above is this computer as it is now ($($left.Count) item(s) of this release)." -ForegroundColor Green
    exit 0
}
if ($unknown.Count) { Write-Fail "Uninstall verification is incomplete: $($unknown.Count) item(s) could not be read. Resolve the reading errors and run uninstall again."; exit 6 }
if ($left.Count) { Write-Warn2 "$($left.Count) item(s) above are marked LEFT. A file or a registry key that Windows still holds goes at the restart below; run uninstall.cmd again afterwards if one of them stays." }
else { Write-Info 'nothing of this release is left, apart from the items marked kept' }
Write-Host ''
if ($keepEfiRecovery) {
    if ($efiRecovery.Valid) {
        Write-Warn2 "Driver removal complete. EFI removal is pending. Restart and retry uninstall.cmd -RemoveEfiStage on the original BC-250. Log: $($script:LogPath)"
    } else {
        Write-Warn2 "Driver removal complete. $($efiRecovery.Warning) Log: $($script:LogPath)"
    }
} else {
    Write-Host "Uninstall complete. Restart the computer to finish. Log: $($script:LogPath)" -ForegroundColor Green
}
if (-not $scope.card_stays) { Write-Host 'Until the restart, some Windows 11 apps (the command bar of File Explorer, Task Manager) can ignore mouse clicks: the GPU changed to Microsoft Basic Display Adapter under the running desktop.' -ForegroundColor Yellow }
# A normal, planned restart (common.ps1, Request-PlannedRestart): programs are asked to close and may keep unsaved
# work. It starts by itself after a visible countdown, as the installer's does: Enter starts it
# at once, any other key puts it off, and nothing has to be pressed. -NoReboot skips it for a script.
# The removal changed the driver in this session, so the exit code is never 0 (BD-093, Get-RestartExitCode).
$restartStarted = $false
if (-not $NoReboot -and -not $DryRun) {
    if ((Wait-RestartCountdown -Seconds $script:RestartCountdownSeconds) -eq 'now') {
        $why = Request-PlannedRestart
        if ($why) { Write-Warn2 "Windows did not start the restart ($why): restart the computer yourself" } else { $restartStarted = $true }
    } else { Write-Info 'restart later; the removal finishes at the next restart' }
}
exit (Get-RestartExitCode -Started $restartStarted)
