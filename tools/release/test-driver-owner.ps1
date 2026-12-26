# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host test of tools/release/installer/driver-owner.ps1 and of its use in the installer and the uninstaller: whose
# driver package does a graphics card use now? All readings are synthetic. Windows is asked for one thing only: the
# original name of an INF that every Windows has. The real scripts run as a dry run or as text, never as an install.
param([string]$Installer = '', [Parameter(Mandatory)][string]$WorkRoot)
$ErrorActionPreference = 'Stop'
if (-not $Installer) { $Installer = Join-Path $PSScriptRoot 'installer' }
. (Join-Path $Installer 'common.ps1')
. (Join-Path $Installer 'deferred-driver.ps1')
$work = Join-Path ([IO.Path]::GetFullPath($WorkRoot)) ('driver-owner-' + [guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($work)
$fail = 0; $checks = 0
function Check([bool]$Ok, [string]$Text) {
    $script:checks++
    if ($Ok) { "PASS $Text" } else { $script:fail++; "FAIL $Text" }
}
function New-Reading([string]$Published, [string]$Original, [string]$Provider, [string]$Service, [string]$ErrorText = $null) {
    return [pscustomobject]@{ error = $ErrorText; published = $Published; original = $Original; provider = $Provider; service = $Service }
}

'whose package: the answer for one reading'
$ours = New-Reading 'oem11.inf' 'bc250kmd.inf' 'amdgpu-wddm' 'bc250kmd'
$foreignSame = New-Reading 'oem12.inf' 'ps5gpu.inf' 'Other Program' 'bc250kmd'
$vendor = New-Reading 'oem14.inf' 'u0400000.inf' 'Advanced Micro Devices, Inc.' 'amdwddmg'
$inbox = New-Reading 'display.inf' '' 'Microsoft' 'BasicDisplay'
$lost = New-Reading '' '' '' '' 'synthetic reading error'
# The same cases are the test of the control application, so both programs give the same answer.
$cases = @((Get-Content -LiteralPath (Join-Path $PSScriptRoot 'test-driver-owner-cases.json') -Raw -Encoding UTF8 | ConvertFrom-Json).cases)
Check ($cases.Count -ge 17) "the case file has $($cases.Count) cases"
foreach ($c in $cases) {
    $got = Get-DriverOwnerDecision $c.reading
    Check ($got.state -ceq $c.want -and $got.detail) "$($c.name): $($got.state) ($($got.detail))"
}

'whose package: the reading of one device'
$script:answers = @{}
function Get-PnpDeviceProperty { param($InstanceId, $KeyName, $ErrorAction)
    if ($ErrorAction -ne 'Stop') { throw 'the reading must use -ErrorAction Stop' }
    if (-not $script:answers.ContainsKey($KeyName)) { return $null }
    if ($script:answers[$KeyName] -is [Exception]) { throw $script:answers[$KeyName] }
    return [pscustomobject]@{ Data = $script:answers[$KeyName] }
}
$realOriginal = ${function:Get-OriginalInfName}
function Get-OriginalInfName([string]$Published) { if ($script:original -is [Exception]) { throw $script:original }; return $script:original }
function Set-Answers($Inf, $Provider, $Service, $Original) {
    $script:answers = @{ DEVPKEY_Device_DriverInfPath = $Inf; DEVPKEY_Device_DriverProvider = $Provider; DEVPKEY_Device_Service = $Service }
    $script:original = $Original
}
Set-Answers 'oem11.inf' 'amdgpu-wddm' 'bc250kmd' 'bc250kmd.inf'
Check ((Read-DeviceDriverOwner 'fixture').state -ceq 'ours') 'a full reading of our package'
Set-Answers 'oem12.inf' 'Other Program' 'bc250kmd' 'ps5gpu.inf'
Check ((Read-DeviceDriverOwner 'fixture').state -ceq 'foreign') 'a full reading of another package'
Set-Answers $null $null $null $null
Check ((Read-DeviceDriverOwner 'fixture').state -ceq 'none') 'a device that has none of the three properties has no driver'
Set-Answers 'oem11.inf' 'amdgpu-wddm' 'bc250kmd' ([ComponentModel.Win32Exception]2)
Check ((Read-DeviceDriverOwner 'fixture').state -ceq 'unknown') 'the driver store does not know the package: unknown'
foreach ($lostKey in 'DEVPKEY_Device_DriverInfPath', 'DEVPKEY_Device_DriverProvider', 'DEVPKEY_Device_Service') {
    Set-Answers 'oem11.inf' 'amdgpu-wddm' 'bc250kmd' 'bc250kmd.inf'
    $script:answers[$lostKey] = [InvalidOperationException]'synthetic reading error'
    $got = Read-DeviceDriverOwner 'fixture'
    Check ($got.state -ceq 'unknown' -and $got.detail -match 'synthetic reading error') "half an answer (no $lostKey): unknown, with the reason"
    $script:answers.Remove($lostKey)
    Check ((Read-DeviceDriverOwner 'fixture').state -ceq 'unknown') "no row for ${lostKey}: unknown"
}
${function:Get-OriginalInfName} = $realOriginal
Check ((Get-OriginalInfName 'display.inf') -ieq 'display.inf') 'Windows gives the driver store name of an INF'
$threw = $false; try { [void](Get-OriginalInfName 'oem99999.inf') } catch { $threw = $true }
Check $threw 'an INF that Windows does not have is an error, not an empty name'

'whose package: what a removal may take away'
function Get-Scope([object[]]$Readings, [string]$Image = '') { return Get-DriverRemovalScope -Owners @($Readings | ForEach-Object { Get-DriverOwnerDecision $_ }) -ServiceImage $Image }
$oursImage = '\SystemRoot\System32\DriverStore\FileRepository\bc250kmd.inf_amd64_0123456789abcdef\bc250kmd.sys'
$foreignImage = '\SystemRoot\System32\DriverStore\FileRepository\ps5gpu.inf_amd64_0123456789abcdef\bc250kmd.sys'
foreach ($c in @(
    @{ name = 'our card'; r = @($ours); image = $oursImage; ok = $true; shared = 'remove'; foreign = $false },
    @{ name = 'the driver of Windows'; r = @($inbox); image = $oursImage; ok = $true; shared = 'remove'; foreign = $false },
    @{ name = 'no card, our service'; r = @(); image = $oursImage; ok = $true; shared = 'remove'; foreign = $false },
    @{ name = 'no card, no service'; r = @(); image = ''; ok = $true; shared = 'remove'; foreign = $false },
    @{ name = 'no card, the service of another package'; r = @(); image = $foreignImage; ok = $true; shared = 'keep'; foreign = $false },
    @{ name = 'another package with our service name'; r = @($foreignSame); image = $foreignImage; ok = $true; shared = 'keep'; foreign = $true },
    @{ name = 'the driver of the vendor'; r = @($vendor); image = $oursImage; ok = $true; shared = 'remove'; foreign = $true },
    @{ name = 'two cards, ours first'; r = @($ours, $foreignSame); image = $oursImage; ok = $true; shared = 'keep'; foreign = $true },
    @{ name = 'two cards, ours second'; r = @($foreignSame, $ours); image = $oursImage; ok = $true; shared = 'keep'; foreign = $true },
    @{ name = 'two cards, one not read'; r = @($ours, $lost); image = $oursImage; ok = $false; shared = 'keep'; foreign = $false },
    @{ name = 'one card, not read'; r = @($lost); image = $oursImage; ok = $false; shared = 'keep'; foreign = $false })) {
    $got = Get-Scope $c.r $c.image
    Check ($got.ok -eq $c.ok -and $got.shared -ceq $c.shared -and $got.foreign -eq $c.foreign) "$($c.name): ok $($got.ok), shared $($got.shared), foreign $($got.foreign)"
}

'whose package: the list of our packages in the driver store'
$rows = @(
    [pscustomobject]@{ Driver = 'oem11.inf'; OriginalFileName = 'bc250kmd.inf'; ProviderName = 'amdgpu-wddm'; Version = '40.7.216.145' }
    [pscustomobject]@{ Driver = 'oem12.inf'; OriginalFileName = 'ps5gpu.inf'; ProviderName = 'Other Program'; Version = '1.0.0.1' }
    [pscustomobject]@{ Driver = 'oem13.inf'; OriginalFileName = 'bc250kmd.inf'; ProviderName = 'Other Program'; Version = '1.0.0.1' }
    [pscustomobject]@{ Driver = 'oem15.inf'; OriginalFileName = 'bc250kmd.inf'; ProviderName = 'BC-250 lab (D-Ogi)'; Version = '0.7.198.100' })
Check (((@(Get-OurDriverPackageRows -Packages $rows) | ForEach-Object { $_.published }) -join ',') -ceq 'oem11.inf,oem15.inf') 'only packages with our INF name and our provider'
$threw = $false; try { [void](Get-OurDriverPackageRows -Packages @([pscustomobject]@{ Driver = 'oem11.inf'; OriginalFileName = 'bc250kmd.inf'; Version = '1.0.0.1' })) } catch { $threw = $true }
Check $threw 'a package with our INF name and no provider stops the removal'

'whose package: the preflight'
$ownOwner = Get-DriverOwnerDecision $ours; $otherOwner = Get-DriverOwnerDecision $foreignSame; $noneOwner = Get-DriverOwnerDecision $inbox
$otherKey = Get-DriverOwnerKey $otherOwner
foreach ($c in @(
    @{ name = 'ours'; o = $ownOwner; logon = $false; key = ''; want = 'pass' },
    @{ name = 'the driver of Windows'; o = $noneOwner; logon = $true; key = ''; want = 'pass' },
    @{ name = 'not read'; o = (Get-DriverOwnerDecision $lost); logon = $false; key = ''; want = 'unknown' },
    @{ name = 'foreign, a person starts setup'; o = $otherOwner; logon = $false; key = ''; want = 'foreign' },
    @{ name = 'foreign after a restart, the same package as at the start'; o = $otherOwner; logon = $true; key = $otherKey; want = 'foreign' },
    @{ name = 'foreign after a restart, ours at the start'; o = $otherOwner; logon = $true; key = (Get-DriverOwnerKey $ownOwner); want = 'changed' },
    @{ name = 'foreign after a restart, nothing recorded'; o = $otherOwner; logon = $true; key = ''; want = 'changed' })) {
    $got = Get-DriverOwnerCheck -Owner $c.o -LogonContinuation $c.logon -AcceptedKey $c.key
    Check ($got -ceq $c.want) "$($c.name): $got"
}
$infText = "[Version]`r`nDriverVer = 10/23/2026,40.7.216.104`r`n"
$unknownBound = [pscustomobject]@{ owner = 'unknown'; owner_detail = 'synthetic reading error'; service = $null; ours = $false; inf = $null }
$d = Get-DriverSetRankDecision -StagedInfText $infText -StagedInfSha ('0' * 64) -Bound $unknownBound
Check (-not $d.ok -and $d.id -ceq 'unreadable' -and $d.detail -match 'synthetic reading error') 'the rank check refuses when it is not known whose package the card uses'
Set-Answers 'oem12.inf' 'Other Program' 'bc250kmd' 'ps5gpu.inf'
${function:Get-OriginalInfName} = { param([string]$Published) return $script:original }
$b = Read-DriverSetBinding -InstanceId 'fixture'
Check (-not $b.ours -and $b.owner -ceq 'foreign' -and $b.service -ceq 'bc250kmd' -and $b.inf -ceq 'oem12.inf' -and $null -eq $b.inf_text) 'the binding of another package with our service name is not ours'
Set-Answers 'oem11.inf' 'amdgpu-wddm' 'bc250kmd' 'bc250kmd.inf'
Check ((Read-DriverSetBinding -InstanceId 'fixture').ours) 'the binding of our package is ours'
${function:Get-OriginalInfName} = $realOriginal

'the uninstaller as a dry run'
$ps = Join-Path $env:windir 'System32\WindowsPowerShell\v1.0\powershell.exe'
$stateDir = Join-Path $work 'state'
[void][IO.Directory]::CreateDirectory($stateDir)
$state = [ordered]@{ schema = 1; phase = 'verified'; package_version = '0.7.216.145-tester.39'; install_root = (Join-Path $work 'root'); testsigning_set_by_installer = $true
    hda_msi = @([ordered]@{ instance = 'HDAUDIO\FIXTURE'; key = 'HKLM:\SYSTEM\fixture'; present = $false; previous = $null }) }
[IO.File]::WriteAllText((Join-Path $stateDir 'state.json'), ($state | ConvertTo-Json -Depth 6), (New-Object Text.UTF8Encoding($false)))
$storeFile = Join-Path $work 'store.json'
[IO.File]::WriteAllText($storeFile, '[]')
# common.ps1 turns the test inputs on for a dry run only, so the real run never reads them.
function Start-DryUninstall([string]$Name, [object[]]$Readings) {
    $owners = Join-Path $work "$Name.json"
    [IO.File]::WriteAllText($owners, (ConvertTo-Json -InputObject @($Readings) -Depth 4), (New-Object Text.UTF8Encoding($false)))
    $info = New-Object Diagnostics.ProcessStartInfo $ps
    $info.Arguments = '-NoProfile -NonInteractive -ExecutionPolicy Bypass -File "' + (Join-Path $Installer 'uninstall.ps1') + '" -DryRun'
    $info.UseShellExecute = $false; $info.CreateNoWindow = $true; $info.RedirectStandardOutput = $true; $info.RedirectStandardError = $true
    $info.EnvironmentVariables['AMDGPU_WDDM_TEST_DRIVER_STORE'] = $storeFile
    $info.EnvironmentVariables['AMDGPU_WDDM_TEST_DRIVER_OWNERS'] = $owners
    $info.EnvironmentVariables['AMDGPU_WDDM_TEST_STATE_DIR'] = $stateDir
    $info.EnvironmentVariables['PSModulePath'] = "$env:ProgramFiles\WindowsPowerShell\Modules;$env:windir\System32\WindowsPowerShell\v1.0\Modules"
    $p = [Diagnostics.Process]::Start($info)
    return [pscustomobject]@{ process = $p; out = $p.StandardOutput.ReadToEndAsync(); err = $p.StandardError.ReadToEndAsync() }
}
$runs = [ordered]@{
    ours = (Start-DryUninstall 'ours' @($ours)); foreign = (Start-DryUninstall 'foreign' @($foreignSame))
    vendor = (Start-DryUninstall 'vendor' @($vendor)); lost = (Start-DryUninstall 'lost' @($ours, $lost))
}
$text = @{}; $code = @{}
foreach ($n in $runs.Keys) {
    if (-not $runs[$n].process.WaitForExit(90000)) { $runs[$n].process.Kill(); throw "the dry run '$n' did not end" }
    $text[$n] = $runs[$n].out.Result + $runs[$n].err.Result; $code[$n] = $runs[$n].process.ExitCode
}
# The steps that only the owner of the shared parts may do. Each must be there for our package, or its absence for a
# foreign one proves nothing.
$sharedSteps = [ordered]@{
    'the service' = 'would: remove the bc250kmd service entry'
    'the shared settings' = 'would: remove [^\r\n]*\\DwmForceCpu'
    'test mode' = "would: bcdedit /set '\{current\}' testsigning off"
}
foreach ($step in $sharedSteps.Keys) {
    Check ($text.ours -match $sharedSteps[$step]) "our package: the removal takes $step"
    Check ($text.vendor -match $sharedSteps[$step]) "the driver of the vendor: the removal takes $step"
    Check ($text.foreign -notmatch $sharedSteps[$step]) "another package with our service name: $step stays"
}
Check ($code.ours -eq 0 -and $code.foreign -eq 0 -and $code.vendor -eq 0) "the three dry runs end with 0 ($($code.ours), $($code.foreign), $($code.vendor))"
Check ($text.foreign -match "driver package of another program \(ps5gpu\.inf from 'Other Program'") 'the uninstaller says whose driver stays'
Check ($text.foreign -match 'would: remove [^\r\n]*\\Release') 'our own release record goes also then'
Check ($text.foreign -match ('would: remove ' + [regex]::Escape((Join-Path $work 'root')))) 'our program files go also then'
Check ($text.foreign -notmatch '\[LEFT\] (driver service|policy keys)') 'what stays for the other program is not a leftover'
Check ($code.lost -eq 6 -and $text.lost -match 'No removal was started' -and $text.lost -match 'synthetic reading error' -and $text.lost -notmatch 'would:') 'a reading that failed stops the removal before its first step, with the reason'

'the installer: where it asks'
$src = [IO.File]::ReadAllText((Join-Path $Installer 'install.ps1'))
$tokens = $null; $errors = $null
[void][Management.Automation.Language.Parser]::ParseInput($src, [ref]$tokens, [ref]$errors)
Check (-not $errors.Count) 'install.ps1 parses'
$at = $src.IndexOf('$script:DriverOwner = Read-DeviceDriverOwner')
Check ($at -gt 0 -and $at -lt $src.IndexOf('$rank = Test-DriverSetRank -InstallState $st')) 'the preflight reads the owner before it compares ranks'
$check = $src.IndexOf('$ownerNow = Read-DeviceDriverOwner -InstanceId $instance')
Check ($check -gt $src.IndexOf("CurrentStep = `"check the driver package binding after the recorded restart`"") -and $src.IndexOf("Set-StateValue `$state 'class_key' `$classKey") -gt $check) 'after the restart the installer asks again before it writes for the card'
Check ($src -notmatch 'elseif \(\$script:DeviceService -eq \$script:ServiceName\)') 'the service name alone adopts no installation'

"$checks checks, $fail failures"
if ($fail) { exit 1 }
exit 0
