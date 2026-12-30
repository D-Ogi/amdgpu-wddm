# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Test the EFI recovery branches with mock devices and one temporary JSON file on Windows PowerShell 5.1 and PowerShell 7.
param([string]$Installer = (Join-Path $PSScriptRoot 'installer'))
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

. (Join-Path $Installer 'families.ps1')
$script:HardwareDevicePairs = (Get-DriverFamiliesManifest -SearchDir $Installer).device_pairs
$install = Get-Content -LiteralPath (Join-Path $Installer 'install.ps1') -Raw -Encoding UTF8
$uninstall = Get-Content -LiteralPath (Join-Path $Installer 'uninstall.ps1') -Raw -Encoding UTF8

# Do not load either entry point. Check the commands in each excerpt before it runs.
function Get-Branch([string]$Source, [string]$Start, [string]$End) {
    $from = $Source.IndexOf($Start, [StringComparison]::Ordinal)
    if ($from -lt 0) { throw "Missing branch start '$Start'" }
    $to = $Source.IndexOf($End, $from, [StringComparison]::Ordinal)
    if ($to -lt 0) { throw "Missing branch end '$End'" }
    $block = [scriptblock]::Create($Source.Substring($from, $to - $from))
    $allowed = @(
        'Write-EngineEvent',
        'Get-EfiRecoveryState', 'Save-InstallState', 'Invoke-EfiStageConfirmAndPromote',
        'Get-Bc250Device', 'Get-CimInstance', 'Get-EfiBoardDecision', 'Invoke-Change', 'Invoke-EfiStageRevert',
        'Save-Phase', 'Save-InstallInputs', 'Set-StateValue', 'Write-Step', 'Write-Info', 'Write-Warn2',
        'Write-Fail', 'Exit-Engine', 'Where-Object', 'Out-Null', 'Join-Path', 'Split-Path',
        'Test-Path', 'Get-ChildItem', 'Remove-Item', 'Remove-PathOrSchedule'
    )
    foreach ($cmd in $block.Ast.FindAll({ param($n) $n -is [Management.Automation.Language.CommandAst] }, $true)) {
        if ($cmd.GetCommandName() -notin $allowed) { throw "Unexpected command in '$Start' - $($cmd.Extent.Text)" }
    }
    foreach ($call in $block.Ast.FindAll({ param($n) $n -is [Management.Automation.Language.InvokeMemberExpressionAst] }, $true)) {
        if ($call.Member.Extent.Text -notin 'Contains', 'Dispose') { throw "Unexpected method call in '$Start' - $($call.Extent.Text)" }
    }
    return $block
}
$classify = Get-Branch $install '# Classify EFI recovery before setup changes the phase' '# End of EFI classification'
$setupAst = [scriptblock]::Create($install).Ast
$calls = @($setupAst.FindAll({
    param($n)
    $n -is [Management.Automation.Language.CommandAst] -and $n.GetCommandName() -eq 'Get-EfiRecoveryState'
}, $true))
$statements = @($setupAst.EndBlock.Statements | ForEach-Object { $_.Extent.Text })
$readIndex = $statements.IndexOf('$early = Read-InstallState')
if ($calls.Count -ne 1 -or $readIndex -lt 0 -or
    $statements[$readIndex + 1] -ne '$efiRecovery = Get-EfiRecoveryState -State $early') {
    throw 'Setup must classify EFI recovery once, immediately after reading the state'
}
$beginSetup = { $early = $state; . $classify }
$preflight = Get-Branch $install '$dev = @(Get-Bc250Device)' '$boardText = '
$recoverBranch = Get-Branch $install 'if ($state.phase -eq ''efi-revert-pending'') {' '# A person who starts setup'
$verify = Get-Branch $install '# Verify the pending EFI action' '# End of EFI verification'
$identify = Get-Branch $uninstall '$dev = @(Get-Bc250Device)' 'if ($dev.Count -eq 1) {'
$removed = Get-Branch $uninstall '# The package store is empty.' 'if($removalDevice) {'
$common = Get-Content -LiteralPath (Join-Path $Installer 'common.ps1') -Raw -Encoding UTF8
. (Get-Branch $common 'function Get-InstallAction {' '# BD-359:')
$revert = Get-Branch $uninstall '$hasEfiState = ' "Write-Step 'Files'"
$cleanRoot = Get-Branch $uninstall 'if ($keepEfiRecovery) {' '# The D3D9 stub'
$cleanState = Get-Branch $uninstall "Write-Step 'Installer state'" '# The game profiles'

function Assert-Case([bool]$Ok, [string]$Expected) {
    if (-not $Ok) {
        if ($operation -eq 'matrix') { throw "$identity / '$InitialPhase' / stage=$HasStage / $Intent - $Expected" }
        throw "$operation / $identity - $Expected"
    }
}

function Read-TestState {
    return ([IO.File]::ReadAllText($jsonFile) | ConvertFrom-Json)
}

function Test-EfiCase([string]$Operation, [string]$Identity, [switch]$RevertFails,
                      [switch]$Interrupt, [string]$Damage = '',
                      [string]$InitialPhase, [bool]$HasStage, [string]$Intent) {
    $confirmed = $Identity -eq 'confirmed'
    $script:SecureBoot = 'off'
    $trace = @{
        cimReads = 0; promotes = 0; reverts = 0
        warnings = @(); phases = @(); removed = @(); switches = @()
    }
    $state = [pscustomobject]@{
        schema = 1
        phase = 'efi-cks-pending'
        efi_deferred = $null
        efi_stage = [pscustomobject]@{
            version = '1.0'; media_route = 'gpt-nvme'; esp_identity = 'test-esp'; disk_number = 7
            boot_entry_pending = $true; boot_entry_permanent = $false; cks_policy_staged = $true
            stage_guid = 'test-stage'; sb_windows = '1'; load_options = 'sb.windows=1'
        }
    }
    if ($Operation -eq 'uninstall' -and $InitialPhase) {
        $state.phase = $InitialPhase
        $state | Add-Member -NotePropertyName package_version -NotePropertyValue '1.0'
        $state | Add-Member -NotePropertyName driver_set -NotePropertyValue ([pscustomobject]@{ inf_sha256 = 'old' })
    }
    if ($Operation -eq 'reverted' -or $Damage -like 'reverted-*') {
        $script:SecureBoot = 'off'
        $state.phase = 'efi-revert-pending'
        if ($Operation -eq 'reverted') { $state.efi_stage = $null }
    }
    switch ($Damage) {
        'reverted-legacy' { $state.PSObject.Properties.Remove('efi_deferred') }
        'reverted-rollback' { $state.efi_deferred = 'rollback' }
        'reverted-no-stage' { $state.efi_stage = $null; $state.efi_deferred = 'rollback' }
        'missing' { $state.efi_deferred = $true; $state.efi_stage = $null }
        'pending' { $state.efi_stage = $null }
        'transition' { $state.efi_stage = $null }
        'unknown-schema' { $state.schema = 999 }
        'future' {
            $state.schema = 999
            $state.phase = 'installed'
            $state | Add-Member -NotePropertyName future_stage -NotePropertyValue $state.efi_stage
            $state.efi_stage = $null
        }
        'disk' { $state.efi_stage.disk_number = '7' }
    }
    if ($Operation -eq 'matrix') {
        $state.phase = $InitialPhase
        if (-not $HasStage) { $state.efi_stage = $null }
        if ($Intent -eq 'absent') { $state.PSObject.Properties.Remove('efi_deferred') }
        else { $state.efi_deferred = $Intent }
    }
    $checkInvalidSave = $false
    function Save-InstallState($Object) {
        if ($Interrupt -and $trace.reverts) { throw 'Interrupted before the completion record' }
        if ($checkInvalidSave) {
            $marker = $Object.PSObject.Properties['efi_recovery_inconsistent']
            Assert-Case ($marker -and $marker.Value -is [bool] -and $marker.Value) 'keep invalidity from the first save'
            Assert-Case (($Object.efi_stage | ConvertTo-Json -Compress) -ceq $original) 'preserve the original stage'
            $action = $Object.PSObject.Properties['efi_deferred']
            if ($Intent -eq 'absent') { Assert-Case (-not $action) 'keep the deferred action absent' }
            else { Assert-Case ($action -and $action.Value -ceq $Intent) 'preserve the original deferred action' }
        }
        [IO.File]::WriteAllText($jsonFile, ($Object | ConvertTo-Json -Depth 6))
    }
    Save-InstallState $state
    $state = Read-TestState
    $original = $state.efi_stage | ConvertTo-Json -Compress
    $DryRun = $script:DryRunMode = $false
    $script:EfiBoardDecision = $null
    function Get-Bc250Device {
        [pscustomobject]@{ DeviceID = 'PCI\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_00\4&1&0&08' }
    }
    function Get-CimInstance($ClassName, $ErrorAction) {
        $trace.cimReads++
        switch ($ClassName) {
            'Win32_BaseBoard' {
                $product = if ($Identity -eq 'foreign') { 'Other board' } else { 'AMD BC-250' }
                [pscustomobject]@{ Manufacturer = 'ASRock'; Product = $product }
            }
            'Win32_BIOS' {
                if ($Identity -eq 'unreadable') { throw 'Simulated BIOS read failure' }
                [pscustomobject]@{ Manufacturer = 'American Megatrends Inc.'; SMBIOSBIOSVersion = 'P3.00' }
            }
            default { throw "Unexpected CIM class $ClassName" }
        }
    }
    function Write-Step {}
    function Write-EngineEvent {}
    function Write-Info {}
    function Write-Warn2($Message) { $trace.warnings += $Message }
    function Write-Fail { $trace.failure = $args[0] }
    function Exit-Engine($Code, $Outcome, $MessageId, $Detail) {
        if ($RevertFails -and $Code -eq 5 -and $Outcome -eq 'failed') { throw 'Expected rollback failure' }
        throw "Unexpected installer exit $Code $Outcome"
    }
    function Set-StateValue($Object, $Name, $Value) { Add-Member -InputObject $Object -NotePropertyName $Name -NotePropertyValue $Value -Force }
    function Save-Phase($Phase) { $trace.phases += $Phase; $state.phase = $Phase; Save-InstallState $state }
    function Save-InstallInputs($Object, $Inputs) { $trace.switches = @($Inputs.switches) }
    function Invoke-Change($Description, $Action) { & $Action }
    function Invoke-EfiStageRevert($ConfirmRemoveTpmState, $TargetDisk, $DryRun, $RecordedStage) {
        Assert-Case ($RecordedStage.esp_identity -ceq 'test-esp') 'carry the recorded identity to the revert'
        $trace.intent = Read-TestState
        if ($trace.ContainsKey('alreadyRemoved') -and $trace.reverts -gt 0) {
            # The first call completed, but its final state write was lost.
            Assert-Case ($TargetDisk -eq $trace.disk -and $ConfirmRemoveTpmState -eq $false) 'retry the same disk without removing TPM state'
            $trace.alreadyRemoved = $true
            return [pscustomobject]@{ ok = $true; media_route = 'gpt-nvme' }
        }
        $trace.reverts++
        $trace.disk = $TargetDisk
        $trace.removeTpm = $ConfirmRemoveTpmState
        $trace.dryRun = $DryRun
        if ($RevertFails) { throw 'Simulated EFI revert failure' }
        [pscustomobject]@{ ok = $true; media_route = 'gpt-nvme' }
    }

    function Assert-RollbackIntent {
        $intent = $trace.intent
        Assert-Case ($intent.efi_deferred -is [string] -and $intent.efi_deferred -ceq 'rollback') 'save the rollback request before the EFI operation'
        Assert-Case (($intent.efi_stage | ConvertTo-Json -Compress) -ceq $original) 'save the complete stage before the EFI operation'
    }

    function Invoke-EfiStageConfirmAndPromote($DryRun) {
        $trace.promotes++
        [pscustomobject]@{ Ok = $true; StageGuid = 'test-stage' }
    }

    function Test-Path($LiteralPath, $PathType) { return $LiteralPath -eq $root }
    function Get-ChildItem($LiteralPath, [switch]$Force) {
        Assert-Case ($LiteralPath -eq $root) 'enumerate the simulated install root'
        foreach ($name in 'installer', 'manifest.json', 'uninstall.cmd', 'apps') {
            [pscustomobject]@{ Name = $name; FullName = Join-Path $root $name }
        }
    }
    function Remove-PathOrSchedule($Path) { $trace.removed += $Path }
    function Remove-Item($LiteralPath, [switch]$Force, $ErrorAction) { $trace.removed += $LiteralPath }

    if ($Operation -eq 'matrix') {
        $checkInvalidSave = -not $InitialPhase -or $Intent -eq 'other' -or
            ($HasStage -and $InitialPhase -eq 'efi-revert-pending') -or
            (-not $HasStage -and ($InitialPhase -eq 'efi-cks-pending' -or $Intent -ne 'absent'))
        $script:SecureBoot = 'off'
        $NoEfiStage = $efiCksTakeover = $false
        $script:EfiStageSelected = $script:EfiStagePhase2 = $true
        $installInputs = [pscustomobject]@{ switches = @('EfiStage') }
        . $beginSetup
        Assert-Case ($efiRecovery.Valid -eq (-not $checkInvalidSave)) 'classify the original record'
        . $preflight
        Assert-Case ($script:EfiBoardDecision.Reason -ceq $Identity) 'identify the board'
        . $recoverBranch
        $matrix.cases++
        if (-not $checkInvalidSave) {
            $expected = [int]($Intent -eq 'rollback' -and $confirmed)
            Assert-Case ($trace.reverts -eq $expected -and -not $trace.promotes) 'only roll back an explicit request on a confirmed board'
            if ($expected) {
                Assert-RollbackIntent
                Assert-Case ($state.phase -ceq 'new' -and $revertedPendingEfiStage -and $trace.switches -contains 'NoEfiStage') 'repeat Phase 1 after every rollback'
            }
            return
        }
        $matrix.invalid++
        Assert-Case (-not $script:EfiStageSelected -and -not $script:EfiStagePhase2) 'block both staging paths'
        Assert-Case (-not (Get-EfiRecoveryState (Read-TestState)).Valid) 'keep the record invalid through recovery'
        Save-Phase 'installed'
        $state = Read-TestState
        . $beginSetup
        Assert-Case (-not $efiRecovery.Valid) 'block EFI during verification after installation'
        Save-Phase 'verified'
        $trace.warnings = @()
        . $verify
        Assert-Case ($trace.warnings -contains $efiRecovery.Warning) 'report the invalid record during verification'
        $state = Read-TestState
        . $beginSetup
        Assert-Case (-not $efiRecovery.Valid) 'refuse recovery after verification'
        $script:EfiStageSelected = $script:EfiStagePhase2 = $true
        . $recoverBranch
        Assert-Case (-not $script:EfiStageSelected -and -not $script:EfiStagePhase2) 'keep staging blocked after reload'
        $state = Read-TestState
        $RemoveEfiStage = $RemoveEfiTpmState = $true
        $before = [IO.File]::ReadAllText($jsonFile)
        . $identify
        . $revert
        Assert-Case (-not $efiRecovery.Valid -and $keepEfiRecovery) 'refuse removal and retain the record'
        Assert-Case ($before -ceq [IO.File]::ReadAllText($jsonFile)) 'do not alter the record during uninstall'
        Assert-Case (-not $trace.reverts -and -not $trace.promotes) 'never act on an inconsistent record'
        return
    }

    if ($Operation -eq 'reverted' -or $Damage -like 'reverted-*' -or $Damage -in 'transition', 'unknown-schema') {
        # A phase change must not make an invalid record safe for uninstall.
        Assert-Case ((Get-EfiRecoveryState -State $state).Valid -eq (-not $Damage)) 'classify the pending phase'
        $NoEfiStage = $true
        $efiCksTakeover = $false
        $script:EfiStageSelected = $script:EfiStagePhase2 = $true
        . $beginSetup
        . $preflight
        . $recoverBranch
        $state = Read-TestState
        Assert-Case ($state.phase -ceq 'new') 'let the driver install continue'
        if ($Operation -eq 'reverted') {
            Assert-Case ((Get-EfiRecoveryState -State $state).Valid -and -not $state.PSObject.Properties['efi_recovery_inconsistent']) 'accept a completed revert'
            Assert-Case ($trace.promotes -eq 0 -and $trace.reverts -eq 0) 'do not repeat a completed revert'
            "PASS reverted / $Identity"
            return
        }
        Assert-Case (-not (Get-EfiRecoveryState -State $state).Valid) 'keep the invalid record blocked after reload'
        Assert-Case (($state.efi_stage | ConvertTo-Json -Compress) -ceq $original) 'keep the original recovery data'
        Assert-Case (-not $script:EfiStageSelected -and -not $script:EfiStagePhase2) 'do not replace an invalid stage'
        $marker = $state.PSObject.Properties['efi_recovery_inconsistent']
        Assert-Case ($marker -and $marker.Value -is [bool] -and $marker.Value) 'record the inconsistency before the pending phase changes'
        Assert-Case ($trace.warnings.Count -gt 0) 'warn before continuing the driver install'
        if ($Damage -eq 'unknown-schema') {
            Assert-Case ($state.schema -eq 999 -and ($state.efi_stage | ConvertTo-Json -Compress) -ceq $original) 'preserve the unsupported record'
        }
        . $beginSetup
        . $verify
        Assert-Case ($trace.promotes -eq 0 -and $trace.reverts -eq 0) 'never act on an inconsistent stage'
        $state = Read-TestState
        $trace.cimReads = 0
        $trace.warnings = @()
    }

    if ($Operation -eq 'uninstall') {
        $root = Join-Path $PSScriptRoot 'mock-root'
        $script:StateDir = Join-Path $PSScriptRoot 'mock-data\installer'
        $script:UninstallLock = $null
        if ($Identity -eq 'malformed') {
            function Get-EfiBoardDecision { [pscustomobject]@{ Allowed = 'false' } }
        }
        $RemoveEfiStage = $RemoveEfiTpmState = $Identity -eq 'malformed'
        $before = [IO.File]::ReadAllText($jsonFile)
        . $identify
        $decision = $efiDecision
        $pending = [IO.File]::ReadAllText($jsonFile)
        $DryRun = $true
        . $removed
        Assert-Case ($pending -ceq [IO.File]::ReadAllText($jsonFile)) 'dry run preserves the installation record'
        $DryRun = $false
        . $removed
        if ($efiRecovery.Valid) {
            # Simulate interruption before the first EFI operation, even with the old registry version.
            $checkpoint = Read-TestState
            $next = Get-InstallAction -State $checkpoint -PackageVersion '1.0' -InstalledVersion '1.0' -Repair $false
            Assert-Case ($next.action -ceq 'install' -and $null -eq $checkpoint.package_version -and $null -eq $checkpoint.driver_set) 'reinstall after confirmed package removal'
            Assert-Case ($checkpoint.efi_deferred -ceq 'rollback' -and ($checkpoint.efi_stage | ConvertTo-Json -Compress) -ceq $original) 'keep the original rollback through interruption'
        }
        . $revert
        $expectRemoval = $confirmed -and -not $RevertFails -and -not $Damage
        Assert-Case ($keepEfiRecovery -eq (-not $expectRemoval)) 'keep recovery if the revert did not succeed'
        . $cleanRoot
        . $cleanState
        if ($expectRemoval) {
            Assert-Case ($trace.removed -contains $root -and $trace.removed -contains $script:StateDir) 'remove installer and state after recovery'
        } else {
            foreach ($path in $root, $script:StateDir, (Join-Path $root 'installer'), (Join-Path $root 'manifest.json'), (Join-Path $root 'uninstall.cmd')) {
                Assert-Case ($trace.removed -notcontains $path) "keep $path for recovery"
            }
            Assert-Case ($trace.removed -contains (Join-Path $root 'apps')) 'continue removing the payload'
        }
        $state = Read-TestState
        if ($Damage) {
            $status = Get-EfiRecoveryState -State $state
            Assert-Case (-not $status.Valid -and $status.Warning -and ($trace.warnings -join ' ').Contains($status.Warning)) 'report damaged or unsupported data'
            Assert-Case ($trace.cimReads -eq 0) 'skip the board probe for an invalid record'
            Assert-Case ($trace.reverts -eq 0 -and $before -ceq [IO.File]::ReadAllText($jsonFile)) 'never infer a disk or overwrite an invalid record'
            "PASS uninstall / $Identity / $Damage"
            return
        }
        if ($expectRemoval) {
            Assert-Case ($null -eq $state.efi_stage -and $null -eq $state.efi_deferred -and $state.phase -ceq 'new') 'persist successful removal before cleanup'
            . $identify
            . $revert
            Assert-Case ($trace.reverts -eq 1) 'do not repeat removal after a restart'
        } else {
            Assert-Case ($state.efi_deferred -is [string] -and $state.efi_deferred -ceq 'rollback') 'keep the requested rollback after uninstall'
            Assert-Case ($state.phase -ceq 'new' -and $null -eq $state.package_version -and $null -eq $state.driver_set) 'do not skip reinstall or reuse a removed binding'
        }
    } else {
        $NoEfiStage = $Operation -eq 'NoEfiStage'
        $efiCksTakeover = $Operation -eq 'takeover'
        $script:EfiStageSelected = $script:EfiStagePhase2 = $false
        $script:HasFullCksKit = $false
        $script:EfiStagePayload = $null
        $installInputs = [pscustomobject]@{ switches = @('EfiStage') }
        . $beginSetup
        . $preflight
        $decision = $script:EfiBoardDecision
        if ($Interrupt -or $RevertFails) {
            $expected = if ($Interrupt) { 'Interrupted before the completion record' } else { 'Expected rollback failure' }
            try { . $recoverBranch; throw 'Recovery must stop here' }
            catch { if ($_.Exception.Message -cne $expected) { throw } }
            Assert-Case ($trace.reverts -eq 1 -and $trace.disk -eq 7) 'request exactly one rollback'
            Assert-RollbackIntent
            $state = Read-TestState
            Assert-Case ($state.efi_deferred -is [string] -and $state.efi_deferred -ceq 'rollback') 'keep the recorded rollback'
            Assert-Case (($state.efi_stage | ConvertTo-Json -Compress) -ceq $original) 'preserve recovery data after failure or interruption'
            . $beginSetup
            . $verify
            Assert-Case ($trace.reverts -eq 1 -and $trace.promotes -eq 0) 'verification cannot promote or retry a rollback'
            if ($Interrupt) {
                $Interrupt = $false
                $trace.alreadyRemoved = $false
                $state = Read-TestState
                . $beginSetup
                . $recoverBranch
                $state = Read-TestState
                Assert-Case ($trace.alreadyRemoved -and $null -eq $state.efi_stage -and $null -eq $state.efi_deferred) 'accept completed cleanup after an interrupted save'
                $trace.alreadyRemoved = $false
                . $beginSetup
                . $recoverBranch
                $state = Read-TestState
                . $beginSetup
                . $verify
                Assert-Case (-not $trace.alreadyRemoved -and $trace.reverts -eq 1 -and $trace.promotes -eq 0) 'no more changes after the completion record'
            }
            "PASS $Operation / $Identity / $expected"
            return
        }
        . $recoverBranch
        $state = Read-TestState
        Assert-Case (($trace.phases -join ',') -ceq 'new') 'save phase new once to continue the driver install'
        Assert-Case ($revertedPendingEfiStage -eq $confirmed) 'report a revert only if it ran'
        if ($confirmed) {
            Assert-Case ($null -eq $state.efi_stage -and $null -eq $state.efi_deferred) 'clear the record after successful recovery'
            Assert-Case (($trace.switches -join ',') -ceq 'NoEfiStage') 'save the change to the test signing route'
        } else {
            $expectedAction = if ($Operation -eq 'resume') { 'promote' } else { 'rollback' }
            $pending = Get-EfiRecoveryState -State $state
            Assert-Case ($pending.Valid -and $pending.HasStage -and $pending.Action -ceq $expectedAction) 'persist the intended action'
            Assert-Case (-not $trace.switches.Count) 'defer recovery without forcing a change to test signing'
        }
    }

    Assert-Case ($decision.Allowed -is [bool] -and $decision.Allowed -eq $confirmed) 'require a positive board decision'
    $reason = if ($Identity -eq 'malformed') { 'unreadable' } else { $Identity }
    Assert-Case ($decision.Reason -ceq $reason) 'classify the current board'
    Assert-Case ($trace.reverts -eq [int]$confirmed) 'revert exactly once on a confirmed board and never otherwise'
    if ($confirmed) {
        Assert-RollbackIntent
        Assert-Case ($trace.disk -eq 7 -and $trace.removeTpm -eq $false -and $trace.dryRun -eq $false) 'use the recorded disk and preserve TPM state'
        if ($RevertFails) {
            Assert-Case (($trace.warnings -join ' ').Contains('Simulated EFI revert failure')) 'report the failed revert'
        } else {
            Assert-Case (-not $trace.warnings.Count) 'no warning on success'
        }
    } else {
        Assert-Case ($decision.Warning -and ($trace.warnings -join ' ').Contains($decision.Warning)) 'explain why recovery must wait'
    }
    if (-not $confirmed -or $RevertFails) {
        Assert-Case (($state.efi_stage | ConvertTo-Json -Compress) -ceq $original) 'preserve the complete EFI record'
    }
    "PASS $Operation / $Identity$(if ($RevertFails) { ' / failed revert' })"

    if (-not $confirmed -and $Operation -ne 'uninstall') {
        # Verify on the other board. Then move back with no new rollback request.
        . $beginSetup
        . $verify
        Assert-Case ($trace.promotes -eq 0 -and $trace.reverts -eq 0) 'wait for the original board'
        $previousIdentity = $Identity
        $Identity = 'confirmed'
        $state = Read-TestState
        Assert-Case ($state.efi_deferred -is [string] -and $state.efi_deferred -ceq $expectedAction) 'keep the same action after verification'
        $NoEfiStage = $efiCksTakeover = $false
        . $preflight
        Assert-Case ($script:EfiBoardDecision.Allowed) 'identify the original board again'
        if ($Operation -eq 'resume') {
            foreach ($attempt in 1, 2) {
                . $beginSetup
                . $recoverBranch
                $state = Read-TestState
                Assert-Case ($trace.reverts -eq 0 -and $trace.promotes -eq 0) "leave promotion to verification after resume $attempt"
                Assert-Case ($state.efi_deferred -ceq 'promote' -and $state.efi_stage.boot_entry_pending) 'keep the pending promotion'
            }
            . $beginSetup
            . $verify
            $state = Read-TestState
            Assert-Case ($trace.promotes -eq 1 -and $trace.reverts -eq 0) 'promote an ordinary pending entry without reverting'
            Assert-Case ($null -eq $state.efi_deferred -and $state.efi_stage.boot_entry_permanent -and -not $state.efi_stage.boot_entry_pending) 'record promotion'
            . $beginSetup
            . $verify
            Assert-Case ($trace.promotes -eq 1 -and $trace.reverts -eq 0) 'do not repeat promotion'
        } else {
            . $beginSetup
            . $verify
            Assert-Case ($trace.promotes -eq 0 -and $trace.reverts -eq 0) 'block promotion before recovery on the original board'
            $state = Read-TestState
            . $beginSetup
            . $recoverBranch
            $state = Read-TestState
            Assert-Case ($trace.reverts -eq 1 -and $trace.disk -eq 7) 'consume the stored rollback once on the recorded disk'
            Assert-RollbackIntent
            Assert-Case ($state.phase -ceq 'new' -and ($trace.phases -join ',') -ceq 'new,new') 'restart Phase 1 after deferred rollback'
            Assert-Case ($trace.switches -contains 'NoEfiStage' -and $revertedPendingEfiStage) 'do not rely on trust removed by rollback'
            Assert-Case ($null -eq $state.efi_stage -and $null -eq $state.efi_deferred) 'clear both records on success'
            . $beginSetup
            . $recoverBranch
            $state = Read-TestState
            . $beginSetup
            . $verify
            Assert-Case ($trace.reverts -eq 1 -and $trace.promotes -eq 0) 'do not repeat the rollback or promote the removed entry'
        }
        "PASS $Operation / $previousIdentity to confirmed after reload"
    }
}

$jsonFile = Join-Path ([IO.Path]::GetTempPath()) ([IO.Path]::GetRandomFileName() + '.json')
[IO.File]::Open($jsonFile, [IO.FileMode]::CreateNew).Dispose()
try {
    foreach ($operation in 'NoEfiStage', 'takeover', 'uninstall') {
        foreach ($identity in 'confirmed', 'foreign', 'unreadable') {
            Test-EfiCase $operation $identity
        }
    }
    Test-EfiCase uninstall malformed
    Test-EfiCase uninstall confirmed -RevertFails
    Test-EfiCase uninstall confirmed -RevertFails -InitialPhase verified
    Test-EfiCase uninstall confirmed -InitialPhase verified
    Test-EfiCase uninstall foreign -InitialPhase installed
    Test-EfiCase resume foreign
    Test-EfiCase NoEfiStage confirmed -RevertFails
    Test-EfiCase takeover confirmed -Interrupt
    Test-EfiCase reverted confirmed
    Test-EfiCase reverted foreign
    foreach ($damage in 'missing', 'pending', 'future', 'disk', 'transition', 'unknown-schema',
                        'reverted-legacy', 'reverted-rollback', 'reverted-no-stage') {
        Test-EfiCase uninstall foreign -Damage $damage
        Test-EfiCase uninstall confirmed -Damage $damage
    }
    $matrix = @{ cases = 0; invalid = 0 }
    $phases = @('new', 'recovered-for-uninstall', 'efi-cks-pending', 'efi-revert-pending',
                'testsigning-pending', 'testsigning-active', 'files-copied', 'driver-pending-restart',
                'driver-installed', 'install-incomplete', 'installed', 'verified', 'verify-failed', 'unknown', '')
    foreach ($phase in $phases) {
        foreach ($present in $true, $false) {
            foreach ($action in 'absent', 'promote', 'rollback', 'other') {
                foreach ($identity in 'confirmed', 'foreign', 'unreadable') {
                    Test-EfiCase matrix $identity -InitialPhase $phase -HasStage $present -Intent $action
                }
            }
        }
    }
    if ($matrix.cases -ne 360 -or $matrix.invalid -ne 204) { throw 'Incomplete EFI recovery matrix' }
    "PASS EFI recovery matrix ($($matrix.cases) cases, $($matrix.invalid) invalid)"
} finally {
    [IO.File]::Delete($jsonFile)
}
