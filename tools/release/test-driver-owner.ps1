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
. (Join-Path $Installer 'legacy-rollback.ps1')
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
$foreignInf = New-Reading 'oem13.inf' 'bc250kmd.inf' 'Other Program' 'bc250kmd'
$handheld = New-Reading 'oem21.inf' 'bc250kmd_phoenix.inf' 'Nagi (amdgpu-wddm)' 'bc250kmd'
# Two packages with our INF name in a made-up driver store: ours, and one of another program.
function New-File([string]$Path) { [void][IO.Directory]::CreateDirectory((Split-Path $Path)); [IO.File]::WriteAllText($Path, 'fixture'); return $Path }
$oursFile = New-File (Join-Path $work 'FileRepository\bc250kmd.inf_amd64_1111\bc250kmd.sys')
$otherFile = New-File (Join-Path $work 'FileRepository\bc250kmd.inf_amd64_2222\bc250kmd.sys')
$oursFolder = Split-Path $oursFile
$handheldFile = New-File (Join-Path $work 'FileRepository\bc250kmd_phoenix.inf_amd64_4444\bc250kmd.sys')
$handheldFolder = Split-Path $handheldFile
# The same cases are the test of the control application, so both programs give the same answer.
$cases = @((Get-Content -LiteralPath (Join-Path $PSScriptRoot 'test-driver-owner-cases.json') -Raw -Encoding UTF8 | ConvertFrom-Json).cases)
Check ($cases.Count -ge 20) "the case file has $($cases.Count) cases"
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
$goneFile = Join-Path $work 'FileRepository\ps5gpu.inf_amd64_3333\bc250kmd.sys'
$nextFolder = New-File ($oursFolder + '0\bc250kmd.sys')
foreach ($c in @(
    @{ name = 'our card'; r = @($ours); file = $oursFile; ok = $true; shared = 'remove'; stays = $false },
    @{ name = 'the driver of Windows'; r = @($inbox); file = $oursFile; ok = $true; shared = 'remove'; stays = $false },
    @{ name = 'no card, our service'; r = @(); file = $oursFile; ok = $true; shared = 'remove'; stays = $false },
    @{ name = 'no card, no service'; r = @(); file = ''; ok = $true; shared = 'remove'; stays = $false },
    @{ name = 'no card, the service starts a file of another package with our INF name'; r = @(); file = $otherFile; ok = $true; shared = 'keep'; stays = $false },
    @{ name = 'no card, the folder of the file only starts like ours'; r = @(); file = $nextFolder; ok = $true; shared = 'keep'; stays = $false },
    @{ name = 'no card, the service starts a file that is not there any more'; r = @(); file = $goneFile; ok = $true; shared = 'remove'; stays = $false },
    @{ name = 'no card, the service starts something that we do not understand'; r = @(); file = '\Device\X\bc250kmd.sys'; ok = $true; shared = 'keep'; stays = $false },
    @{ name = 'another package with our service name'; r = @($foreignSame); file = $otherFile; ok = $true; shared = 'keep'; stays = $true },
    @{ name = 'another package with our service name and our INF name'; r = @($foreignInf); file = $otherFile; ok = $true; shared = 'keep'; stays = $true },
    @{ name = 'our Phoenix release package, which this uninstaller removes'; r = @($handheld); file = $handheldFile; ok = $true; shared = 'remove'; stays = $false },
    @{ name = 'the driver of the vendor'; r = @($vendor); file = $oursFile; ok = $true; shared = 'remove'; stays = $true },
    @{ name = 'two cards, ours and the vendor'; r = @($ours, $vendor); file = $oursFile; ok = $true; shared = 'remove'; stays = $false },
    @{ name = 'two cards, ours first'; r = @($ours, $foreignSame); file = $oursFile; ok = $true; shared = 'keep'; stays = $false },
    @{ name = 'two cards, ours second'; r = @($foreignSame, $ours); file = $oursFile; ok = $true; shared = 'keep'; stays = $false },
    @{ name = 'two cards, one not read'; r = @($ours, $lost); file = $oursFile; ok = $false; shared = 'keep'; stays = $true },
    @{ name = 'one card, not read'; r = @($lost); file = $oursFile; ok = $false; shared = 'keep'; stays = $true },
    @{ name = 'our card, the service not read'; r = @($ours); file = ''; error = 'synthetic service error'; ok = $false; shared = 'keep'; stays = $true })) {
    $got = Get-DriverRemovalScope -Owners @($c.r | ForEach-Object { Get-DriverOwnerDecision $_ }) -Service ([pscustomobject]@{ error = $c.error; path = $c.file }) -OurFolders @('C:\fixture-root', '', $oursFolder, $handheldFolder)
    Check ($got.ok -eq $c.ok -and $got.shared -ceq $c.shared -and $got.card_stays -eq $c.stays -and ($got.ok -or $got.detail)) "$($c.name): ok $($got.ok), shared $($got.shared), card stays $($got.card_stays) ($($got.detail))"
}
# A package of ours whose INF is not in $script:ReleaseInfNames stays untouched.
$savedReleaseInfs = @($script:ReleaseInfNames)
try {
    $script:ReleaseInfNames = @('bc250kmd.inf')
    $gotOtherCard = Get-DriverRemovalScope -Owners @((Get-DriverOwnerDecision $handheld)) -Service ([pscustomobject]@{ error = ''; path = $otherFile }) -OurFolders @('C:\fixture-root', '', $oursFolder)
    Check ($gotOtherCard.ok -and $gotOtherCard.shared -ceq 'keep' -and $gotOtherCard.card_stays) "our non-release package stays untouched when excluded from ReleaseInfNames ($($gotOtherCard.detail))"
} finally { $script:ReleaseInfNames = $savedReleaseInfs }

$strict = & { Set-StrictMode -Version 2.0; Get-DriverRemovalScope -Owners @() -Service $null }
Check (-not $strict.ok -and $strict.shared -ceq 'keep' -and $strict.detail) "no answer about the service is a failed reading: $($strict.detail)"

'whose file: ours, of nobody, or of another program'
$lockedFile = New-File (Join-Path $work 'locked\mft.dll')
$me = [Security.Principal.WindowsIdentity]::GetCurrent().User
$deny = New-Object Security.AccessControl.FileSystemAccessRule($me, 'ReadAndExecute', 'Deny')
$lockedParts = @($lockedFile, (Split-Path $lockedFile))
foreach ($part in $lockedParts) { $acl = Get-Acl -LiteralPath $part; $acl.AddAccessRule($deny); Set-Acl -LiteralPath $part -AclObject $acl }
$root = Join-Path $work 'root'
try {
    foreach ($c in @(
        @{ name = 'a file of ours'; path = "$root\mft.dll"; want = $false }, @{ name = 'a file of another program'; path = $otherFile; want = $true },
        @{ name = 'a file that is gone'; path = $goneFile; want = $false }, @{ name = 'a file on a drive that is not there'; path = 'Q:\none\mft.dll'; want = $false },
        @{ name = 'a file that Windows does not let us look for'; path = $lockedFile; want = $true },
        @{ name = 'out of our folder with two dots'; path = "$root\..\other\mft.dll"; want = $true },
        @{ name = 'out of our folder with slashes'; path = "$root\x/../../other/mft.dll"; want = $true },
        @{ name = 'out of our folder with dots and a blank'; path = "$root\.. \other\mft.dll"; want = $true },
        @{ name = 'a folder with dots in its name'; path = "$root\v1..2\mft.dll"; want = $false },
        @{ name = 'a character that a path cannot have'; path = 'C:\bad|path.dll'; want = $true },
    @{ name = 'a star'; path = 'C:\bad*path.dll'; want = $true }, @{ name = 'a question mark'; path = 'C:\bad?path.dll'; want = $true },
    @{ name = 'a second colon'; path = 'C:\bad:path.dll'; want = $true }, @{ name = 'a drive without a file'; path = 'C:\'; want = $true },
    @{ name = 'a line end after two dots in our folder'; path = "$root\..`n"; want = $true },
        @{ name = 'a path that is too long for this PowerShell'; path = ('C:\' + ('a' * 260) + '\mft.dll'); want = $true },
        @{ name = 'a whole drive is no folder of ours'; path = $otherFile; ours = @($otherFile.Substring(0, 2), $otherFile.Substring(0, 3)); want = $true })) {
        $threw = ''; $got = $null
        foreach ($mode in 'Continue', 'Stop') {
            $got = & { $ErrorActionPreference = $mode; try { Test-ForeignFile $c.path $(if ($c.ours) { $c.ours } else { @($root) }) 2>$null } catch { "threw $($_.Exception.GetType().Name)" } }
            Check ($got -is [bool] -and $got -eq $c.want) "$($c.name) ($mode): $got"
        }
    }
} finally {
    [array]::Reverse($lockedParts)
    foreach ($part in $lockedParts) { $acl = Get-Acl -LiteralPath $part; [void]$acl.RemoveAccessRuleAll($deny); Set-Acl -LiteralPath $part -AclObject $acl }
}

'whose package: the file that our service starts'
$script:serviceKey = $null
$realGetItem = Get-Command Get-Item -CommandType Cmdlet
function Get-Item { param($LiteralPath, $ErrorAction)
    if ($LiteralPath -notlike '*\Services\bc250kmd') { return (& $realGetItem -LiteralPath $LiteralPath -ErrorAction $ErrorAction) }
    if ($script:serviceKey -is [Exception]) { throw $script:serviceKey }
    return $script:serviceKey
}
$script:serviceKey = New-Object Management.Automation.ItemNotFoundException 'synthetic: no key'
$got = Read-DriverServiceImage; Check (-not $got.error -and -not $got.path) 'no service: no file and no error'
$script:serviceKey = New-Object Security.SecurityException 'synthetic: no access'
$got = Read-DriverServiceImage; Check ($got.error -match 'synthetic: no access' -and -not $got.path) "a service that cannot be read is an error: $($got.error)"
foreach ($c in @(
    @{ raw = '\SystemRoot\System32\DriverStore\FileRepository\x\bc250kmd.sys'; want = "$env:windir\System32\DriverStore\FileRepository\x\bc250kmd.sys" },
    @{ raw = 'System32\drivers\bc250kmd.sys'; want = "$env:windir\System32\drivers\bc250kmd.sys" },
    @{ raw = '\??\C:\fixture\bc250kmd.sys'; want = 'C:\fixture\bc250kmd.sys' }, @{ raw = ''; want = '' })) {
    $script:serviceKey = [pscustomobject]@{} | Add-Member -PassThru ScriptMethod GetValue ([scriptblock]::Create("return '$($c.raw)'"))
    $got = Read-DriverServiceImage; Check (-not $got.error -and $got.path -ceq $c.want) "the path '$($c.raw)' is '$($got.path)'"
}
Remove-Item -LiteralPath function:Get-Item

'whose package: the devices that a removal looks at'
$script:entities = @([pscustomobject]@{ DeviceID = 'PCI\VEN_1002&DEV_13FE\A'; Service = 'amdwddmg' }, [pscustomobject]@{ DeviceID = 'PCI\VEN_1002&DEV_15BF\B'; Service = 'bc250kmd' },
    [pscustomobject]@{ DeviceID = 'PCI\VEN_10DE&DEV_2684\C'; Service = 'nvlddmkm' })
function Get-CimInstance { param($ClassName, $ErrorAction) if ($script:entities -is [Exception]) { throw $script:entities }; return $script:entities }
$realRead = ${function:Read-DeviceDriverOwner}
function Read-DeviceDriverOwner([string]$InstanceId) { return $InstanceId }
Check (((Read-DisplayDriverOwners) -join ',') -ceq 'PCI\VEN_1002&DEV_13FE\A,PCI\VEN_1002&DEV_15BF\B') 'a card of a supported kind, and any device that uses our service'
$script:entities = [InvalidOperationException]'synthetic list error'
$got = @(Read-DisplayDriverOwners); Check ($got.Count -eq 1 -and $got[0].state -ceq 'unknown' -and $got[0].detail -match 'synthetic list error') 'a list that failed is one answer: not known'
${function:Read-DeviceDriverOwner} = $realRead
Remove-Item -LiteralPath function:Get-CimInstance

'whose package: the list of our packages in the driver store'
$rows = @(
    [pscustomobject]@{ Driver = 'oem11.inf'; OriginalFileName = (Join-Path $oursFolder 'bc250kmd.inf'); ProviderName = 'amdgpu-wddm'; Version = '40.7.216.145' }
    [pscustomobject]@{ Driver = 'oem12.inf'; OriginalFileName = 'ps5gpu.inf'; ProviderName = 'Other Program'; Version = '1.0.0.1' }
    [pscustomobject]@{ Driver = 'oem13.inf'; OriginalFileName = 'bc250kmd.inf'; ProviderName = 'Other Program'; Version = '1.0.0.1' }
    [pscustomobject]@{ Driver = 'oem15.inf'; OriginalFileName = 'bc250kmd.inf'; ProviderName = 'BC-250 lab (D-Ogi)'; Version = '0.7.198.100' }
    [pscustomobject]@{ Driver = 'oem21.inf'; OriginalFileName = (Join-Path $handheldFolder 'bc250kmd_phoenix.inf'); ProviderName = 'Nagi (amdgpu-wddm)'; Version = '40.7.216.145' })
Check (((@(Get-OurDriverPackageRows -Packages $rows) | ForEach-Object { $_.published }) -join ',') -ceq 'oem11.inf,oem15.inf,oem21.inf') 'only packages with our release INF names and our provider'
Check (((@(Get-OurDriverPackageRows -Packages $rows) | ForEach-Object { $_.folder }) -join ',') -ceq "$oursFolder,,$handheldFolder") 'each row has its folder in the driver store, or none when Windows gives the name only'
foreach ($noProvider in $null, '', '   ') {
    $threw = $false; try { [void](Get-OurDriverPackageRows -Packages @([pscustomobject]@{ Driver = 'oem11.inf'; OriginalFileName = 'bc250kmd.inf'; ProviderName = $noProvider; Version = '1.0.0.1' })) } catch { $threw = $true }
    Check $threw "a package with our INF name and the provider '$noProvider' stops the removal"
}

'whose package: the preflight'
$ownOwner = Get-DriverOwnerDecision $ours; $otherOwner = Get-DriverOwnerDecision $foreignSame; $noneOwner = Get-DriverOwnerDecision $inbox
$otherKey = Get-DriverOwnerKey $otherOwner
foreach ($c in @(
    @{ name = 'ours'; o = $ownOwner; answered = $false; key = ''; want = 'pass' },
    @{ name = 'the driver of Windows'; o = $noneOwner; answered = $true; key = ''; want = 'pass' },
    @{ name = 'not read'; o = (Get-DriverOwnerDecision $lost); answered = $false; key = ''; want = 'unknown' },
    @{ name = 'no answer at all'; o = $null; answered = $false; key = ''; want = 'unknown' },
    @{ name = 'foreign, nobody answered before'; o = $otherOwner; answered = $false; key = ''; want = 'foreign' },
    @{ name = 'foreign, the package that the person saw'; o = $otherOwner; answered = $true; key = $otherKey; want = 'foreign' },
    @{ name = 'foreign, the person saw ours'; o = $otherOwner; answered = $true; key = (Get-DriverOwnerKey $ownOwner); want = 'changed' },
    @{ name = 'foreign, nothing recorded'; o = $otherOwner; answered = $true; key = ''; want = 'changed' })) {
    $got = Get-DriverOwnerCheck -Owner $c.o -Answered $c.answered -AcceptedKey $c.key
    Check ($got -ceq $c.want) "$($c.name): $got"
}
Check ($otherKey -cmatch '\A[0-9a-f]{64}\z' -and (Get-DriverOwnerKey $null) -ceq '') 'the key is 64 hex digits, without a text of the other program'
$upper = Get-DriverOwnerDecision (New-Reading 'OEM12.INF' 'PS5GPU.inf' 'other program' 'bc250kmd')
Check ((Get-DriverOwnerKey $upper) -ceq $otherKey) 'capital letters do not make it another package'
Check ((Get-DriverOwnerKey (Get-DriverOwnerDecision $foreignInf)) -cne $otherKey) 'another package has another key'

'the preflight of the installer: the statements of install.ps1'
$src = [IO.File]::ReadAllText((Join-Path $Installer 'install.ps1'))
$tokens = $null; $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseInput($src, [ref]$tokens, [ref]$errors)
Check (-not $errors.Count) 'install.ps1 parses'
function Find-Statement([string]$Start, [string]$With = '', $In = $ast) {
    $found = @($In.FindAll({ param($n) $n -is [Management.Automation.Language.StatementAst] -and $n.Extent.Text.StartsWith($Start) -and $n.Extent.Text.Contains($With) }.GetNewClosure(), $true) | Sort-Object { $_.Extent.Text.Length })
    if (-not $found.Count) { throw "the script has no statement that starts with '$Start' and has '$With'" }
    return $found[0].Extent.Text
}
$preflight = [scriptblock]::Create((@("`$ownerCheck = ''", (Find-Statement 'if ($script:DriverOwner -and -not $legacyRollback)'), (Find-Statement '$rank = $(')) -join "`r`n"))
function Add-Check($Name, $Result, $Detail, $Id) { $script:found += "$Id=$Result" }
function Test-DriverSetRank { param($InstallState) $script:found += 'rank'; return $null }
foreach ($c in @(
    @{ name = 'a person at the command line, ours'; o = $ownOwner; want = 'driver-owner.ok=ok,rank' },
    @{ name = 'a person at the command line, foreign'; o = $otherOwner; want = 'driver-owner.foreign=warn,rank' },
    @{ name = 'the setup window, the package of the plan screen'; o = $otherOwner; seen = $otherKey; want = 'driver-owner.foreign=warn,rank' },
    @{ name = 'the setup window, the plan screen showed ours'; o = $otherOwner; seen = (Get-DriverOwnerKey $ownOwner); want = 'driver-owner.changed=fail,rank' },
    @{ name = 'after a restart, the package of the start'; o = $otherOwner; logon = $true; state = $otherKey; want = 'driver-owner.foreign=warn,rank' },
    @{ name = 'after a restart, ours at the start'; o = $otherOwner; logon = $true; state = (Get-DriverOwnerKey $ownOwner); want = 'driver-owner.changed=fail,rank' },
    @{ name = 'after a restart, no state'; o = $otherOwner; logon = $true; want = 'driver-owner.changed=fail,rank' },
    @{ name = 'after a restart and a refusal, a person saw the new package'; o = $otherOwner; logon = $true; state = (Get-DriverOwnerKey $ownOwner); seen = $otherKey; want = 'driver-owner.foreign=warn,rank' },
    @{ name = 'after a restart and a refusal, one more package came after that'; o = $otherOwner; logon = $true; state = $otherKey; seen = (Get-DriverOwnerKey $ownOwner); want = 'driver-owner.changed=fail,rank' },
    @{ name = 'not read: one refusal with one remedy'; o = (Get-DriverOwnerDecision $lost); want = 'driver-owner.unknown=fail' },
    @{ name = 'a rollback has its own rule'; o = $otherOwner; rollback = $true; want = 'rank' })) {
    $script:found = @(); $script:DriverOwner = $c.o
    $LogonContinuation = [bool]$c.logon; $SeenDriverOwner = [string]$c.seen; $legacyRollback = [bool]$c.rollback
    $st = $(if ($c.state) { [pscustomobject]@{ accepted_driver_owner = $c.state } } else { [pscustomobject]@{ phase = 'fixture' } })
    . $preflight
    Check (($script:found -join ',') -ceq $c.want) "$($c.name): $($script:found -join ',')"
}
Check ($src -match 'driver_owner = \(Get-DriverOwnerKey \$script:DriverOwner\)') 'the decision event carries the key for the setup window'
$record = [scriptblock]::Create((Find-Statement 'if (' "Set-StateValue `$state 'accepted_driver_owner'"))
$realSet = ${function:Set-StateValue}
function Set-StateValue($State, $Name, $Value) { $script:recorded = $Value }
$script:DriverOwner = $otherOwner
foreach ($c in @(@{ name = 'a person started setup'; want = $otherKey }, @{ name = 'the setup window started it'; seen = $otherKey; want = $otherKey },
    @{ name = 'a run after a restart answers nothing'; logon = $true; want = '' }, @{ name = 'a person answered again after a restart'; logon = $true; seen = $otherKey; want = $otherKey })) {
    $script:recorded = ''; $LogonContinuation = [bool]$c.logon; $SeenDriverOwner = [string]$c.seen
    . $record
    Check ($script:recorded -ceq $c.want) "$($c.name): the answer for the next restart is '$($script:recorded)'"
}
${function:Set-StateValue} = $realSet

'the verification: whose driver is bound'
$boundStep = [scriptblock]::Create((Find-Statement "Add-Result 'driver bound'"))
function Add-Result($Name, $Ok, $Detail) { $script:bound = [bool]$Ok }
$dev = @([pscustomobject]@{ ConfigManagerErrorCode = 0 })
foreach ($c in @(@{ name = 'ours'; r = $ours; status = 'OK'; want = $true }, @{ name = 'another package with our service name'; r = $foreignSame; status = 'OK'; want = $false },
    @{ name = 'not read'; r = $lost; status = 'OK'; want = $false }, @{ name = 'ours, and it did not start'; r = $ours; status = 'Error'; want = $false })) {
    $owner = Get-DriverOwnerDecision $c.r; $svc = 'bc250kmd'; $pnp = [pscustomobject]@{ Status = $c.status }
    . $boundStep
    Check ($script:bound -eq $c.want) "$($c.name): bound $($script:bound)"
}

'the rollback to an older release'
$captured = [pscustomobject]@{ legacy_rollback = [pscustomobject]@{ phase = 'captured'; source_inf = 'oem11.inf' } }
$capturing = [pscustomobject]@{ legacy_rollback = [pscustomobject]@{ phase = 'capture'; source_inf = 'oem11.inf' } }
$fresh = [pscustomobject]@{ phase = 'verified' }
$removed = New-Reading 'oem11.inf' '' 'amdgpu-wddm' 'bc250kmd' 'Windows does not have oem11.inf'
foreach ($c in @(
    @{ name = 'fresh, ours'; r = $ours; s = $fresh; ok = $true }, @{ name = 'fresh, foreign'; r = $foreignSame; s = $fresh; ok = $false },
    @{ name = 'fresh, no driver'; r = $inbox; s = $fresh; ok = $false }, @{ name = 'fresh, not read'; r = $lost; s = $fresh; ok = $false },
    @{ name = 'stopped before the capture, no driver'; r = $inbox; s = $capturing; ok = $false },
    @{ name = 'resumed, ours'; r = $ours; s = $captured; ok = $true }, @{ name = 'resumed, our package is gone'; r = $inbox; s = $captured; ok = $true },
    @{ name = 'resumed, the disabled card still names our package'; r = $removed; s = $captured; ok = $true },
    @{ name = 'resumed, foreign'; r = $foreignSame; s = $captured; ok = $false }, @{ name = 'resumed, not read'; r = $lost; s = $captured; ok = $false },
    @{ name = 'resumed, not read, and the provider is another program'; r = (New-Reading 'oem11.inf' '' 'Other Program' 'bc250kmd' 'Windows does not have oem11.inf'); s = $captured; ok = $false },
    @{ name = 'resumed, not read, our provider and another number'; r = (New-Reading 'oem12.inf' '' 'amdgpu-wddm' 'bc250kmd' 'Windows does not have oem12.inf'); s = $captured; ok = $false },
    @{ name = 'resumed, not read, and no provider either'; r = (New-Reading 'oem11.inf' '' '' '' 'synthetic reading error'); s = $captured; ok = $false },
    @{ name = 'resumed, foreign with the number of our package'; r = (New-Reading 'oem11.inf' 'ps5gpu.inf' 'Other Program' 'bc250kmd'); s = $captured; ok = $false })) {
    $refusal = Get-LegacyRollbackOwnerRefusal (Get-DriverOwnerDecision $c.r) $c.s
    Check (($null -eq $refusal) -eq $c.ok) "$($c.name): $(if ($refusal) { $refusal } else { 'goes on' })"
}
Check ((Get-LegacyRollbackOwnerRefusal $null $captured) -match 'no graphics card') 'no card: refusal'
$strict = & { Set-StrictMode -Version 2.0; Get-LegacyRollbackOwnerRefusal $otherOwner $fresh }
Check ($strict -match 'not ours') 'a state without a rollback: refusal, no error'
$strict = & { Set-StrictMode -Version 2.0; try { Test-RemovedPackage $null } catch { 'threw' } }
Check ($strict -is [bool] -and -not $strict) 'no card is not a package that the removal takes, and no error'
$early = $src.IndexOf('Get-LegacyRollbackOwnerRefusal $script:DriverOwner $early'); $late = $src.IndexOf('Get-LegacyRollbackOwnerRefusal (Read-DeviceDriverOwner')
Check ($early -gt 0 -and $early -lt $src.IndexOf("Enter-Stage 'test-signing'") -and $late -gt $early -and $late -lt $src.IndexOf('[void](Start-LegacyRollback')) 'the installer asks before its first change, and again right before the capture'

'the list of what is left'
$firmware = $script:FirmwareInstallDir; $script:FirmwareInstallDir = $work
foreach ($keep in $true, $false) {
    $row = @(Get-ReleaseFootprint -InstallRoot (Join-Path $work 'none') -State $null -KeepShared $keep | Where-Object { $_.item -eq 'GPU firmware' })
    Check ($row.Count -eq 1 -and $row[0].present -and $row[0].kept -eq $keep) "the firmware folder is there, another program keeps the shared parts $keep`: kept $($row[0].kept)"
}
$script:FirmwareInstallDir = $firmware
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

'the uninstaller: the old names in the class key of our card'
$unAst = [Management.Automation.Language.Parser]::ParseFile((Join-Path $Installer 'uninstall.ps1'), [ref]$null, [ref]$null)
$classStep = [scriptblock]::Create((Find-Statement 'if ($dev.Count -eq 1)' 'UserModeDriverNameWow' $unAst))
$real = @{}; foreach ($n in 'Get-DeviceDriverKey', 'Test-DriverPackageClassKey', 'Invoke-Change') { $real[$n] = (Get-Item "function:$n").ScriptBlock }
$realRead = ${function:Read-DeviceDriverOwner}
function Get-DeviceDriverKey([string]$InstanceId) { return 'HKLM:\fixture' }
function Test-DriverPackageClassKey([string]$ClassKey) { return $script:packageKey }
function Invoke-Change([string]$Text, [scriptblock]$Action) { $script:removals++ }
function Read-DeviceDriverOwner([string]$InstanceId) { return $script:cards[$InstanceId] }
$dev = @([pscustomobject]@{ DeviceID = 'our-card' })
foreach ($c in @(@{ name = 'our package'; r = $ours; want = 1 }, @{ name = 'our package, the names are in the package'; r = $ours; package = $true; want = 0 },
    @{ name = 'our Phoenix release package'; r = $handheld; want = 1 }, @{ name = 'another package with our service name'; r = $foreignSame; want = 0 },
    @{ name = 'not read'; r = $lost; want = 0 })) {
    $script:removals = 0; $script:packageKey = [bool]$c.package; $script:cards = @{ 'our-card' = (Get-DriverOwnerDecision $c.r) }
    if ($c.second) { $script:cards['second-card'] = Get-DriverOwnerDecision $c.second }
    $owners = @($script:cards.Values)
    . $classStep
    Check ($script:removals -eq $c.want) "$($c.name): $($script:removals) removals"
}
foreach ($n in $real.Keys) { Set-Item "function:$n" $real[$n] }
${function:Read-DeviceDriverOwner} = $realRead

'the uninstaller as a dry run'
$ps = Join-Path $env:windir 'System32\WindowsPowerShell\v1.0\powershell.exe'
$stateDir = Join-Path $work 'state'
[void][IO.Directory]::CreateDirectory($stateDir)
$state = [ordered]@{ schema = 1; phase = 'verified'; package_version = '0.7.216.145-tester.39'; install_root = (Join-Path $work 'root'); testsigning_set_by_installer = $true
    hda_msi = @([ordered]@{ instance = 'HDAUDIO\FIXTURE'; key = 'HKLM:\SYSTEM\fixture'; present = $false; previous = $null }) }
[IO.File]::WriteAllText((Join-Path $stateDir 'state.json'), ($state | ConvertTo-Json -Depth 6), (New-Object Text.UTF8Encoding($false)))
$storeFile = Join-Path $work 'store.json'
[IO.File]::WriteAllText($storeFile, '[]')
$fullStore = Join-Path $work 'full-store.json'
[IO.File]::WriteAllText($fullStore, (ConvertTo-Json -InputObject @($rows)))
# common.ps1 turns the test inputs on for a dry run only, so the real run never reads them.
function Start-DryUninstall([string]$Name, [object[]]$Readings, [string]$File = '', [string]$ServiceError = '', [string]$Store = $storeFile) {
    $owners = Join-Path $work "$Name.json"
    $recorded = [ordered]@{ cards = @($Readings); service = [ordered]@{ error = $ServiceError; path = $File } }
    [IO.File]::WriteAllText($owners, (ConvertTo-Json -InputObject $recorded -Depth 4), (New-Object Text.UTF8Encoding($false)))
    $info = New-Object Diagnostics.ProcessStartInfo $ps
    $info.Arguments = '-NoProfile -NonInteractive -ExecutionPolicy Bypass -File "' + (Join-Path $Installer 'uninstall.ps1') + '" -DryRun'
    $info.UseShellExecute = $false; $info.CreateNoWindow = $true; $info.RedirectStandardOutput = $true; $info.RedirectStandardError = $true
    $info.EnvironmentVariables['AMDGPU_WDDM_TEST_DRIVER_STORE'] = $Store
    $info.EnvironmentVariables['AMDGPU_WDDM_TEST_DRIVER_OWNERS'] = $owners
    $info.EnvironmentVariables['AMDGPU_WDDM_TEST_STATE_DIR'] = $stateDir
    $info.EnvironmentVariables['PSModulePath'] = "$env:ProgramFiles\WindowsPowerShell\Modules;$env:windir\System32\WindowsPowerShell\v1.0\Modules"
    $p = [Diagnostics.Process]::Start($info)
    return [pscustomobject]@{ process = $p; out = $p.StandardOutput.ReadToEndAsync(); err = $p.StandardError.ReadToEndAsync() }
}
$runs = [ordered]@{
    ours = (Start-DryUninstall 'ours' @($ours)); foreign = (Start-DryUninstall 'foreign' @($foreignSame))
    vendor = (Start-DryUninstall 'vendor' @($vendor)); lost = (Start-DryUninstall 'lost' @($ours, $lost))
    sameInf = (Start-DryUninstall 'sameInf' @($foreignInf) $otherFile '' $fullStore); noCard = (Start-DryUninstall 'noCard' @() $otherFile)
    handheld = (Start-DryUninstall 'handheld' @($handheld)); noService = (Start-DryUninstall 'noService' @($ours) '' 'synthetic service error')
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
    Check ($text.sameInf -notmatch $sharedSteps[$step]) "another package with our service name and our INF name: $step stays"
    Check ($text.noCard -notmatch $sharedSteps[$step]) "no card, and the service starts the file of another package: $step stays"
    Check ($text.handheld -match $sharedSteps[$step]) "our Phoenix release package: the removal takes $step"
}
$ends = @('ours', 'foreign', 'vendor', 'sameInf', 'noCard', 'handheld' | Where-Object { $code[$_] -ne 0 })
Check (-not $ends.Count) "the dry runs that go on end with 0 $($ends -join ', ')"
Check ($text.sameInf -match 'would: pnputil /delete-driver oem11\.inf' -and $text.sameInf -match 'would: pnputil /delete-driver oem21\.inf' -and $text.sameInf -notmatch 'would: pnputil /delete-driver oem1[23]\.inf') 'only our own release packages leave the driver store'
Check ($code.noService -eq 6 -and $text.noService -match 'synthetic service error' -and $text.noService -notmatch 'would:') 'a service that could not be read stops the removal before its first step'
Check ($text.foreign -match "driver package that is not ours \(ps5gpu\.inf from 'Other Program'") 'the uninstaller says whose driver stays'
Check ($text.foreign -match 'would: remove [^\r\n]*\\Release') 'our own release record goes also then'
Check ($text.foreign -match ('would: remove ' + [regex]::Escape((Join-Path $work 'root')))) 'our program files go also then'
Check ($text.foreign -notmatch '\[LEFT\] (driver service|policy keys)') 'what stays for the other program is not a leftover'
Check ($code.lost -eq 6 -and $text.lost -match 'No removal was started' -and $text.lost -match 'synthetic reading error' -and $text.lost -notmatch 'would:') 'a reading that failed stops the removal before its first step, with the reason'

'the installer: where it asks'
$at = $src.IndexOf('$script:DriverOwner = Read-DeviceDriverOwner')
Check ($at -gt 0 -and $at -lt $src.IndexOf('$rank = $(if ($ownerCheck')) 'the preflight reads the owner before it compares ranks'
$check = $src.IndexOf('$ownerNow = Read-DeviceDriverOwner -InstanceId $instance')
Check ($check -gt $src.IndexOf("CurrentStep = `"check the driver package binding after the recorded restart`"") -and $src.IndexOf("Set-StateValue `$state 'class_key' `$classKey") -gt $check) 'after the restart the installer asks again before it writes for the card'
Check ($src -notmatch 'elseif \(\$script:DeviceService -eq \$script:ServiceName\)') 'the service name alone adopts no installation'

"$checks checks, $fail failures"
if ($fail) { exit 1 }
exit 0
