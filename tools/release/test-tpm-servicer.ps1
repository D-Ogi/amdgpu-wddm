# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host unit tests for Windows TPM 2.0 runtime servicer installer helpers (installer\tpm-servicer.ps1).
# Runs 100% offline under Windows PowerShell 5.1 with mocked pnputil, sc.exe, driver store, devnode,
# process, and TPM witness runners. Never touches real services, Driver Store, PnP devices, or TPM state.
#
#   powershell -NoProfile -File tools\release\test-tpm-servicer.ps1
param([string]$Installer = (Join-Path $PSScriptRoot 'installer'))
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0

$script:Passed = 0
$script:Failed = 0
function Check([bool]$Ok, [string]$Text) {
    if ($Ok) {
        $script:Passed++
        Write-Host "  PASS $Text"
    } else {
        $script:Failed++
        Write-Host "  FAIL $Text" -ForegroundColor Red
    }
}

# 1. PowerShell 5.1 runtime, pure ASCII, and AST parse validation.
Check ($PSVersionTable.PSVersion.Major -eq 5) "running on Windows PowerShell 5.1 ($($PSVersionTable.PSVersion))"
$tpmScript = Join-Path $Installer 'tpm-servicer.ps1'
foreach ($p in @($tpmScript, $MyInvocation.MyCommand.Path)) {
    $bytes = [IO.File]::ReadAllBytes($p)
    $nonAscii = @($bytes | Where-Object { $_ -gt 127 })
    Check ($nonAscii.Count -eq 0) "$(Split-Path -Leaf $p) is pure ASCII"
    $tokens = $null; $errs = $null
    [void][Management.Automation.Language.Parser]::ParseFile($p, [ref]$tokens, [ref]$errs)
    Check ($errs.Count -eq 0) "$(Split-Path -Leaf $p) parses under Windows PowerShell 5.1"
}

. $tpmScript

# 2. Test-TpmServicerPayload checks all four required payload files.
$work = Join-Path (Split-Path -Parent $PSScriptRoot) ('..\\.tmp-tpm-servicer-test-' + [Guid]::NewGuid().ToString('N'))
$work = [IO.Path]::GetFullPath($work)
[void][IO.Directory]::CreateDirectory($work)
try {
    $pkg = Join-Path $work 'pkg'
    $drvDir = Join-Path $pkg 'payload\tpm\driver'
    [void][IO.Directory]::CreateDirectory($drvDir)
    [IO.File]::WriteAllText((Join-Path $drvDir 'tpmserv.inf'), '; inf')
    [IO.File]::WriteAllText((Join-Path $drvDir 'tpmserv.sys'), 'sys')
    [IO.File]::WriteAllText((Join-Path $drvDir 'tpmserv.cat'), 'cat')
    Check (-not (Test-TpmServicerPayload -PackageRoot $pkg)) 'Test-TpmServicerPayload returns false when tpmcored.exe is missing'
    [IO.File]::WriteAllText((Join-Path $pkg 'payload\tpm\tpmcored.exe'), 'exe')
    Check (Test-TpmServicerPayload -PackageRoot $pkg) 'Test-TpmServicerPayload returns true when all four files exist'
    Remove-Item -LiteralPath (Join-Path $drvDir 'tpmserv.cat') -Force
    Check (-not (Test-TpmServicerPayload -PackageRoot $pkg)) 'Test-TpmServicerPayload returns false when tpmserv.cat is missing'

    # 3. Pure planners: driver store filtering, devnode LowerFilters check, service install plan.
    $storeRows = @(
        [pscustomobject]@{ Driver = 'oem10.inf'; OriginalFileName = 'C:\Windows\System32\DriverStore\FileRepository\bc250kmd.inf_amd64_1\bc250kmd.inf'; Version = '40.7.216.116' },
        [pscustomobject]@{ Driver = 'oem42.inf'; OriginalFileName = 'C:\Windows\System32\DriverStore\FileRepository\tpmserv.inf_amd64_1\tpmserv.inf'; Version = '40.7.216.116' },
        [pscustomobject]@{ Driver = 'oem43.inf'; OriginalFileName = 'C:\Windows\System32\DriverStore\FileRepository\tpmserv.inf_amd64_2\tpmserv.inf'; Version = '40.7.216.115' }
    )
    $tpmPkgs = @(Get-TpmDriverPackageRows -Packages $storeRows)
    Check ($tpmPkgs.Count -eq 2 -and $tpmPkgs[0].published -ceq 'oem42.inf' -and $tpmPkgs[1].published -ceq 'oem43.inf') 'Get-TpmDriverPackageRows selects only tpmserv.inf OEM packages'
    Check (Test-TpmDevNodeHasFilter -LowerFilters @('other', 'TPMSERV')) 'Test-TpmDevNodeHasFilter matches tpmserv case-insensitively'
    Check (-not (Test-TpmDevNodeHasFilter -LowerFilters @('other', 'tpm'))) 'Test-TpmDevNodeHasFilter rejects non-BC-250 filters'
    Check (-not (Test-TpmDevNodeHasFilter -LowerFilters @())) 'Test-TpmDevNodeHasFilter rejects empty filters'

    $planCreate = Get-TpmServiceInstallPlan -ExistingService ([pscustomobject]@{ exists = $false }) -TargetBinPath 'C:\Program Files\amdgpu-wddm\tpm\tpmcored.exe'
    Check ($planCreate.action -ceq 'create' -and -not $planCreate.migrated_legacy) 'Get-TpmServiceInstallPlan plans create when service is absent'
    $planLegacy = Get-TpmServiceInstallPlan -ExistingService ([pscustomobject]@{ exists = $true; bin_path = '"C:\BC250\tpm\tpmcored.exe"' }) -TargetBinPath 'C:\Program Files\amdgpu-wddm\tpm\tpmcored.exe'
    Check ($planLegacy.action -ceq 'update' -and $planLegacy.migrated_legacy) 'Get-TpmServiceInstallPlan flags legacy C:\BC250\tpm\tpmcored.exe migration'

    # 4. Stop-TpmCoreServiceForUpdate: clean stop, stuck fallback kill, and DryRun.
    $scLog = New-Object System.Collections.ArrayList
    $killLog = New-Object System.Collections.ArrayList
    $stopState = @{ status = 'Running'; polls = 0 }
    $stopRes = Stop-TpmCoreServiceForUpdate -WaitSeconds 2 `
        -GetServiceState {
            param($n)
            return [pscustomobject]@{ exists = $true; status = $stopState.status; start_type = 'Automatic'; bin_path = 'C:\Program Files\amdgpu-wddm\tpm\tpmcored.exe' }
        } `
        -RunSc {
            param([string[]]$a)
            [void]$scLog.Add(($a -join ' '))
            if ($a[0] -eq 'stop') { $stopState.status = 'Stopped' }
            return @{ code = 0; text = 'OK' }
        } `
        -StopProcess { param($name) [void]$killLog.Add($name) } `
        -SleepMs { param($ms) $stopState.polls++ }
    Check ($stopRes.existed -and $stopRes.was_running -and $stopRes.stopped -and -not $stopRes.killed_fallback -and $stopRes.prior_start_type -ceq 'Automatic' -and $stopRes.mutated) 'Stop-TpmCoreServiceForUpdate cleanly disables and stops service'
    Check ($scLog.Count -eq 2 -and $scLog[0] -ceq 'config Bc250TpmCore start= disabled' -and $scLog[1] -ceq 'stop Bc250TpmCore' -and $killLog.Count -eq 0) 'Stop-TpmCoreServiceForUpdate disables before stopping with no kill fallback'

    $scLog.Clear()
    $restored = Restore-TpmCoreServiceStartType -PriorState $stopRes -RunSc { param([string[]]$a) [void]$scLog.Add(($a -join ' ')); return @{ code = 0; text = 'OK' } }
    Check ($restored -and $scLog.Count -eq 1 -and $scLog[0] -ceq 'config Bc250TpmCore start= auto') 'Restore-TpmCoreServiceStartType restores Automatic start type'

    # Stuck service triggers fallback Stop-Process -Name tpmcored -Force and polls up to 2 s for Stopped.
    $scLog.Clear(); $killLog.Clear()
    $stuckState = @{ status = 'StopPending'; postKillPolls = 0; killed = $false }
    $stuckRes = Stop-TpmCoreServiceForUpdate -WaitSeconds 1 `
        -GetServiceState {
            param($n)
            if ($stuckState.killed) {
                $stuckState.postKillPolls++
                if ($stuckState.postKillPolls -ge 3) { $stuckState.status = 'Stopped' }
            }
            return [pscustomobject]@{ exists = $true; status = $stuckState.status; start_type = 'Automatic'; bin_path = 'C:\x\tpmcored.exe' }
        } `
        -RunSc { param([string[]]$a) [void]$scLog.Add(($a -join ' ')); return @{ code = 0; text = 'OK' } } `
        -StopProcess { param($name) [void]$killLog.Add($name); $stuckState.killed = $true } `
        -SleepMs { param($ms) }
    Check ($stuckRes.killed_fallback -and $stuckRes.stopped -and $stuckState.postKillPolls -eq 3 -and $killLog.Count -eq 1 -and $killLog[0] -ceq 'tpmcored') "Stop-TpmCoreServiceForUpdate falls back to Stop-Process tpmcored and polls until Stopped (postKillPolls=$($stuckState.postKillPolls))"

    # DryRun Stop-TpmCoreServiceForUpdate performs zero mutations.
    $scLog.Clear(); $killLog.Clear()
    $dryStop = Stop-TpmCoreServiceForUpdate -DryRun `
        -GetServiceState { param($n) [pscustomobject]@{ exists = $true; status = 'Running'; start_type = 'Automatic'; bin_path = 'C:\x\tpmcored.exe' } } `
        -RunSc { param([string[]]$a) [void]$scLog.Add(($a -join ' ')); return @{ code = 0; text = 'OK' } } `
        -StopProcess { param($name) [void]$killLog.Add($name) }
    Check (-not $dryStop.mutated -and $dryStop.dry_run -and $scLog.Count -eq 0 -and $killLog.Count -eq 0) 'Stop-TpmCoreServiceForUpdate -DryRun mutates nothing'

    # 5. Install-TpmServicer: fresh install (exit 0), exit 259, exit 3010, legacy migration, start warning, DryRun.
    $installRoot = 'C:\Program Files\amdgpu-wddm'
    $pnpCalls = New-Object System.Collections.ArrayList
    $scCalls = New-Object System.Collections.ArrayList
    $startCalls = New-Object System.Collections.ArrayList

    $fresh = Install-TpmServicer -InstallRoot $installRoot `
        -TestPath { param($p) $true } `
        -GetServiceState { param($n) [pscustomobject]@{ exists = $false } } `
        -RunPnpUtil { param([string[]]$a) [void]$pnpCalls.Add(($a -join ' ')); return @{ code = 0; text = 'Driver package added' } } `
        -RunSc { param([string[]]$a) [void]$scCalls.Add(($a -join ' ')); return @{ code = 0; text = 'SUCCESS' } } `
        -StartService { param($n) [void]$startCalls.Add($n); return @{ code = 0; text = 'RUNNING' } }
    Check ($fresh.ok -and $fresh.mutated -and $fresh.pnputil_code -eq 0 -and -not $fresh.reboot_required -and $fresh.service_action -ceq 'create' -and -not $fresh.migrated_legacy -and $fresh.service_started -and $fresh.warnings.Count -eq 0) 'Install-TpmServicer fresh install (exit 0) succeeds'
    Check ($pnpCalls.Count -eq 1 -and $pnpCalls[0] -like '/add-driver *\tpm\driver\tpmserv.inf /install') "Install-TpmServicer invokes pnputil /add-driver ... /install ($($pnpCalls[0]))"
    Check ($scCalls.Count -eq 2 -and $scCalls[0] -match '^create Bc250TpmCore binPath= "C:\\Program Files\\amdgpu-wddm\\tpm\\tpmcored\.exe" start= auto DisplayName= BC-250 TPM core$' -and $scCalls[1] -ceq 'failure Bc250TpmCore reset= 60 actions= restart/2000/restart/5000/none/0') "Install-TpmServicer creates service and sets failure recovery ($($scCalls -join ' | '))"

    # Exit 259 (ERROR_NO_MORE_ITEMS: ACPI\MSFT0101 not present yet) accepted cleanly.
    $res259 = Install-TpmServicer -InstallRoot $installRoot `
        -TestPath { param($p) $true } `
        -GetServiceState { param($n) [pscustomobject]@{ exists = $false } } `
        -RunPnpUtil { param([string[]]$a) return @{ code = 259; text = 'No matching devices' } } `
        -RunSc { param([string[]]$a) return @{ code = 0; text = 'SUCCESS' } } `
        -StartService { param($n) return @{ code = 0; text = 'RUNNING' } }
    Check ($res259.ok -and $res259.pnputil_code -eq 259 -and -not $res259.reboot_required) 'Install-TpmServicer accepts pnputil exit 259 (ERROR_NO_MORE_ITEMS)'

    # Exit 3010 (reboot required) accepted cleanly and flags reboot_required.
    $res3010 = Install-TpmServicer -InstallRoot $installRoot `
        -TestPath { param($p) $true } `
        -GetServiceState { param($n) [pscustomobject]@{ exists = $false } } `
        -RunPnpUtil { param([string[]]$a) return @{ code = 3010; text = 'Reboot required' } } `
        -RunSc { param([string[]]$a) return @{ code = 0; text = 'SUCCESS' } } `
        -StartService { param($n) return @{ code = 0; text = 'RUNNING' } }
    Check ($res3010.ok -and $res3010.pnputil_code -eq 3010 -and $res3010.reboot_required) 'Install-TpmServicer accepts pnputil exit 3010 and sets reboot_required'

    # Legacy C:\BC250\tpm\tpmcored.exe migration updates service config cleanly, and start failure is warning-only.
    $scCalls.Clear()
    $resMig = Install-TpmServicer -InstallRoot $installRoot `
        -TestPath { param($p) $true } `
        -GetServiceState { param($n) [pscustomobject]@{ exists = $true; status = 'Stopped'; start_type = 'Disabled'; bin_path = 'C:\BC250\tpm\tpmcored.exe' } } `
        -RunPnpUtil { param([string[]]$a) return @{ code = 0; text = 'OK' } } `
        -RunSc { param([string[]]$a) [void]$scCalls.Add(($a -join ' ')); return @{ code = 0; text = 'OK' } } `
        -StartService { param($n) return @{ code = 1053; text = 'service did not respond in time' } }
    Check ($resMig.ok -and $resMig.service_action -ceq 'update' -and $resMig.migrated_legacy -and -not $resMig.service_started -and $resMig.warnings.Count -eq 1) 'Install-TpmServicer migrates legacy C:\BC250\tpm\tpmcored.exe and treats start failure as best-effort warning'
    Check ($scCalls[0] -match '^config Bc250TpmCore binPath= "C:\\Program Files\\amdgpu-wddm\\tpm\\tpmcored\.exe" start= auto DisplayName= BC-250 TPM core$') 'Install-TpmServicer migration uses sc.exe config with new InstallRoot path'

    # DryRun Install-TpmServicer executes zero commands.
    $pnpCalls.Clear(); $scCalls.Clear(); $startCalls.Clear()
    $resDry = Install-TpmServicer -InstallRoot $installRoot -DryRun `
        -TestPath { param($p) $true } `
        -GetServiceState { param($n) [pscustomobject]@{ exists = $false } } `
        -RunPnpUtil { param([string[]]$a) [void]$pnpCalls.Add(($a -join ' ')); return @{ code = 0; text = '' } } `
        -RunSc { param([string[]]$a) [void]$scCalls.Add(($a -join ' ')); return @{ code = 0; text = '' } } `
        -StartService { param($n) [void]$startCalls.Add($n); return @{ code = 0; text = '' } }
    Check ($resDry.ok -and $resDry.dry_run -and -not $resDry.mutated -and $pnpCalls.Count -eq 0 -and $scCalls.Count -eq 0 -and $startCalls.Count -eq 0 -and $resDry.steps.Count -eq 4) 'Install-TpmServicer -DryRun mutates nothing and plans all 4 steps'

    # 6. Uninstall-TpmServicer: removes Bc250TpmCore, oem42.inf (not bc250kmd), BC-250 MSFT0101 devnode ONLY
    #    (preserving non-BC-250 hardware TPM devnode), lingering tpmserv service, and preserves TPM state dirs.
    $fakeStateDir = Join-Path $work 'ProgramData\BC250\tpm'
    [void][IO.Directory]::CreateDirectory($fakeStateDir)
    $fakeStateFile = Join-Path $fakeStateDir 'tpm2-00.permall'
    [IO.File]::WriteAllText($fakeStateFile, 'KEEP-ME')

    $uSc = New-Object System.Collections.ArrayList
    $uPnp = New-Object System.Collections.ArrayList
    $uKill = New-Object System.Collections.ArrayList
    $uEvents = New-Object System.Collections.ArrayList
    $uSvcState = @{ Bc250TpmCore = 'Running'; tpmserv = 'Stopped' }
    $uDriverDeleted = @{ value = $false }
    $uRes = Uninstall-TpmServicer -WaitSeconds 1 `
        -GetServiceState {
            param($n)
            if ($uSvcState.ContainsKey($n)) {
                return [pscustomobject]@{ exists = $true; status = $uSvcState[$n]; start_type = 'Automatic'; bin_path = 'C:\x' }
            }
            return [pscustomobject]@{ exists = $false }
        } `
        -RunSc {
            param([string[]]$a)
            [void]$uSc.Add(($a -join ' '))
            if ($a[0] -eq 'stop' -and $a[1] -eq 'Bc250TpmCore') { $uSvcState['Bc250TpmCore'] = 'Stopped' }
            return @{ code = 0; text = 'OK' }
        } `
        -StopProcess { param($n) [void]$uKill.Add($n) } `
        -SleepMs { param($ms) } `
        -ReadDriverStore { return $storeRows } `
        -RunPnpUtil {
            param([string[]]$a)
            [void]$uPnp.Add(($a -join ' '))
            if ($a[0] -eq '/delete-driver') { $uDriverDeleted.value = $true; [void]$uEvents.Add('delete-driver:' + $a[1]) }
            elseif ($a[0] -eq '/remove-device') { [void]$uEvents.Add('remove-device:' + $a[1]) }
            return @{ code = 0; text = 'OK' }
        } `
        -GetTpmDevNodes {
            [void]$uEvents.Add('snapshot-devnodes')
            # Simulate pnputil /delete-driver stripping LowerFilters if snapshot ran too late.
            $f1 = if ($uDriverDeleted.value) { @() } else { @('tpmserv') }
            return @(
                [pscustomobject]@{ instance_id = 'ACPI\MSFT0101\1'; lower_filters = $f1 },
                [pscustomobject]@{ instance_id = 'ACPI\MSFT0101\2'; lower_filters = @('RealHardwareTpmFilter') }
            )
        }
    Check ($uRes.ok -and $uRes.mutated) 'Uninstall-TpmServicer succeeds'
    Check ($uEvents.Count -ge 3 -and $uEvents[0] -ceq 'snapshot-devnodes' -and $uEvents[1] -like 'delete-driver:*' -and $uEvents[$uEvents.Count - 1] -ceq 'remove-device:ACPI\MSFT0101\1') "Uninstall-TpmServicer snapshots ACPI\MSFT0101 LowerFilters BEFORE pnputil /delete-driver ($($uEvents -join ' -> '))"
    Check (($uRes.removed_packages -join ',') -ceq 'oem42.inf,oem43.inf') "Uninstall-TpmServicer deletes only tpmserv.inf OEM packages ($($uRes.removed_packages -join ','))"
    Check (($uPnp -join ' | ') -notmatch 'oem10\.inf') 'Uninstall-TpmServicer never deletes bc250kmd.inf OEM package'
    Check (($uRes.removed_devnodes -join ',') -ceq 'ACPI\MSFT0101\1') 'Uninstall-TpmServicer removes ACPI\MSFT0101 devnode carrying tpmserv LowerFilters'
    Check (($uRes.preserved_devnodes -join ',') -ceq 'ACPI\MSFT0101\2' -and (($uPnp -join ' | ') -notmatch 'MSFT0101\\2')) 'Uninstall-TpmServicer preserves non-BC-250 hardware TPM devnode'
    Check (($uSc -contains 'config Bc250TpmCore start= disabled') -and ($uSc -contains 'stop Bc250TpmCore') -and ($uSc -contains 'delete Bc250TpmCore') -and ($uSc -contains 'delete tpmserv')) 'Uninstall-TpmServicer disables, stops, and deletes Bc250TpmCore and deletes lingering tpmserv'
    Check (($uRes.preserved_state_paths -contains '%ProgramData%\BC250\tpm') -and ($uRes.preserved_state_paths -contains '\EFI\BC250\tpm') -and (Test-Path -LiteralPath $fakeStateFile)) 'Uninstall-TpmServicer preserves %ProgramData%\BC250\tpm and \EFI\BC250\tpm'

    # DryRun Uninstall-TpmServicer performs zero mutations.
    $uSc.Clear(); $uPnp.Clear(); $uKill.Clear()
    $uDry = Uninstall-TpmServicer -DryRun `
        -GetServiceState { param($n) [pscustomobject]@{ exists = $true; status = 'Running'; start_type = 'Automatic'; bin_path = 'C:\x' } } `
        -RunSc { param([string[]]$a) [void]$uSc.Add(($a -join ' ')); return @{ code = 0; text = 'OK' } } `
        -StopProcess { param($n) [void]$uKill.Add($n) } `
        -ReadDriverStore { return $storeRows } `
        -RunPnpUtil { param([string[]]$a) [void]$uPnp.Add(($a -join ' ')); return @{ code = 0; text = 'OK' } } `
        -GetTpmDevNodes { return @([pscustomobject]@{ instance_id = 'ACPI\MSFT0101\1'; lower_filters = @('tpmserv') }) }
    Check ($uDry.ok -and $uDry.dry_run -and -not $uDry.mutated -and $uSc.Count -eq 0 -and $uPnp.Count -eq 0 -and $uKill.Count -eq 0 -and $uDry.steps.Count -eq 5) 'Uninstall-TpmServicer -DryRun mutates nothing and plans all 5 steps'

    # 7. Get-TpmServicerVerifyFinding with mocked service state and EfiStage TPM witness provider.
    if (-not ('AmdgpuWddm.EfiStage' -as [type])) {
        Add-Type -Path (Join-Path $Installer 'EfiStage.cs')
    }
    $okWitness = New-Object AmdgpuWddm.DelegateTpmWitnessProvider ([Func[AmdgpuWddm.TpmWitnessReading]]{
        $w = New-Object AmdgpuWddm.TpmWitnessReading
        $w.Available = $true; $w.Version = 3; $w.Attached = $true
        $w.Handoff = [AmdgpuWddm.TpmHandoffState]::Taken; $w.HandoffBytes = 2048
        return $w
    })
    $fPass = Get-TpmServicerVerifyFinding -GetServiceState { param($n) [pscustomobject]@{ exists = $true; status = 'Running'; start_type = 'Automatic' } } -TpmWitnessProvider $okWitness
    Check ($fPass.status -ceq 'pass' -and $fPass.service_installed -and $fPass.stage_boot_confirmed -and $fPass.detail -match 'stage boot confirmed') "Get-TpmServicerVerifyFinding reports pass when service running and witness Taken ($($fPass.detail))"

    $absentWitness = New-Object AmdgpuWddm.DelegateTpmWitnessProvider ([Func[AmdgpuWddm.TpmWitnessReading]]{
        $w = New-Object AmdgpuWddm.TpmWitnessReading
        $w.Available = $false; $w.Win32Error = 2; $w.Error = 'not present'
        return $w
    })
    $fInfo = Get-TpmServicerVerifyFinding -GetServiceState { param($n) [pscustomobject]@{ exists = $true; status = 'Running'; start_type = 'Automatic' } } -TpmWitnessProvider $absentWitness
    Check ($fInfo.status -ceq 'info' -and -not $fInfo.witness_available) "Get-TpmServicerVerifyFinding reports info when service running without EFI TPM ($($fInfo.detail))"

    $fWarn = Get-TpmServicerVerifyFinding -GetServiceState { param($n) [pscustomobject]@{ exists = $true; status = 'Stopped'; start_type = 'Automatic' } } -TpmWitnessProvider $okWitness
    Check ($fWarn.status -ceq 'warn') "Get-TpmServicerVerifyFinding reports warn when service is stopped ($($fWarn.detail))"

    # StrictMode 2.0 safety on partial PSCustomObject witness/service inputs (no missing-property throws).
    $fPartial = Format-TpmServicerVerifyFinding -ServiceState ([pscustomobject]@{ exists = $false }) -Witness ([pscustomobject]@{ Available = $false })
    Check ($fPartial.status -ceq 'info' -and -not $fPartial.witness_available -and $fPartial.witness_handoff -ceq 'Unknown') 'Format-TpmServicerVerifyFinding handles minimal objects under StrictMode 2.0'

    # 8. Real Windows PowerShell 5.1 child-process test for CWE-428 quoted ImagePath delivery via Invoke-TpmProcess.
    $echoExe = Join-Path $work 'echoargv.exe'
    $echoSrc = @'
using System;
public static class Program {
    public static int Main(string[] args) {
        for (int i = 0; i < args.Length; i++) {
            Console.WriteLine(i.ToString() + ":" + args[i]);
        }
        return 0;
    }
}
'@
    Add-Type -TypeDefinition $echoSrc -OutputAssembly $echoExe -OutputType ConsoleApplication
    $binVal = '"C:\Program Files\amdgpu-wddm\tpm\tpmcored.exe"'
    $argvRes = Invoke-TpmProcess -File $echoExe -Arguments @('create', 'Bc250TpmCore', 'binPath=', $binVal, 'start=', 'auto', 'DisplayName=', 'BC-250 TPM core')
    $argvLines = @($argvRes.text -split "`r?`n")
    Check ($argvRes.code -eq 0 -and $argvLines.Count -eq 8) "Invoke-TpmProcess passes exact 8 argv tokens to child process (code=$($argvRes.code), count=$($argvLines.Count))"
    Check ($argvLines[3] -ceq ('3:' + $binVal)) "Invoke-TpmProcess preserves literal surrounding quotes in binPath= under PS 5.1 (got $($argvLines[3]))"
    Check ($argvLines[7] -ceq '7:BC-250 TPM core') "Invoke-TpmProcess preserves spaces in DisplayName= as one argv (got $($argvLines[7]))"
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Host ''
if ($script:Failed -gt 0) {
    Write-Host "tpm-servicer: FAIL ($($script:Passed) passed, $($script:Failed) failed)" -ForegroundColor Red
    exit 1
}
Write-Host "tpm-servicer: PASS ($($script:Passed) checks passed)" -ForegroundColor Green
exit 0
