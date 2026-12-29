# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host unit and negative-control tests for tools/release/installer/families.ps1 and install.ps1 board gates.
# Windows PowerShell 5.1 syntax only.
param(
    [string]$Installer = (Join-Path $PSScriptRoot 'installer')
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

. (Join-Path $Installer 'families.ps1')

$fail = 0
function Check([bool]$Ok, [string]$Text) {
    if ($Ok) { "  PASS $Text" } else { "  FAIL $Text"; $script:fail++ }
}

'1. Get-ParentPathSafe handles shallow and root paths without throwing'
Check ($null -eq (Get-ParentPathSafe -Path '' -Levels 1)) 'empty path returns null'
Check ($null -eq (Get-ParentPathSafe -Path 'C:\' -Levels 1)) 'drive root 1 level up returns null'
Check ($null -eq (Get-ParentPathSafe -Path 'C:\tools' -Levels 3)) 'shallow 1-level dir 3 levels up returns null (no PS 5.1 empty-string throw)'
Check ($null -eq (Get-ParentPathSafe -Path 'C:\a\b' -Levels 3)) '2-level dir 3 levels up returns null'
Check ((Get-ParentPathSafe -Path 'C:\a\b\c' -Levels 3) -eq 'C:\') '3-level dir 3 levels up returns drive root'

'2. Get-DriverFamiliesManifest loads repo manifest and validates hex'
$m = Get-DriverFamiliesManifest -SearchDir $Installer
Check ($m.service -eq 'bc250kmd') 'service name loaded from manifest'
Check ($m.display_class_guid -eq '{4d36e968-e325-11ce-bfc1-08002be10318}') 'display_class_guid loaded from manifest'
Check ($m.hardware_prefixes.Count -ge 6) 'at least 6 Cyan Skillfish / Oberon release PCI prefixes loaded'
Check ($m.primary_hardware_id -eq 'PCI\VEN_1002&DEV_13FE') 'primary hardware id is 1002:13FE'
Check ($m.audio_prefixes -contains 'PCI\VEN_1002&DEV_13FF') 'audio prefix loaded from manifest'

$tmpDir = Join-Path ([IO.Path]::GetTempPath()) ('nagi-fam-test-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
[void][IO.Directory]::CreateDirectory($tmpDir)
try {
    $badPath = Join-Path $tmpDir 'bad-hex.json'
    [IO.File]::WriteAllText($badPath, '{"schema":1,"service":"bc250kmd","display_class_guid":"{4d36e968-e325-11ce-bfc1-08002be10318}","families":[{"id":"x","status":"release","inf":"driver/kmd/bc250kmd.inf","board_provider":"none","pci_ids":[{"vendor":"1002","device":"ZZZZ","board_features":false}]}]}')
    $threwBadHex = $false
    try { [void](Get-DriverFamiliesManifest -ManifestPath $badPath) } catch { $threwBadHex = $true }
    Check $threwBadHex 'non-hex device ID in families.json is refused'

    $threwMissingExplicit = $false
    try { [void](Get-DriverFamiliesManifest -ManifestPath (Join-Path $tmpDir 'does-not-exist.json')) } catch { $threwMissingExplicit = $true }
    Check $threwMissingExplicit 'missing explicit -ManifestPath fails closed without falling back'

    $shallowDir = Join-Path $tmpDir 'tools'
    [void][IO.Directory]::CreateDirectory($shallowDir)
    Copy-Item -LiteralPath $m.path -Destination (Join-Path $shallowDir 'families.json')
    $mLocal = Get-DriverFamiliesManifest -SearchDir $shallowDir
    Check ($mLocal.path -eq (Join-Path $shallowDir 'families.json')) 'co-located families.json resolves directly without walking parents'

    $instParent = Join-Path $tmpDir 'app'
    $toolsSub = Join-Path $instParent 'tools'
    $instSub = Join-Path $instParent 'installer'
    [void][IO.Directory]::CreateDirectory($toolsSub)
    [void][IO.Directory]::CreateDirectory($instSub)
    Copy-Item -LiteralPath $m.path -Destination (Join-Path $instSub 'families.json')
    $mSibling = Get-DriverFamiliesManifest -SearchDir $toolsSub
    Check ($mSibling.path -eq (Join-Path $instSub 'families.json')) 'tools\ falls back to ..\installer\families.json'
} finally {
    Remove-Item -LiteralPath $tmpDir -Recurse -Force -ErrorAction SilentlyContinue
}

'3. Test-HardwareIdPrefixMatch enforces boundary after DEV_XXXX'
Check (Test-HardwareIdPrefixMatch -DeviceId 'PCI\VEN_1002&DEV_13FE' -Prefixes $m.hardware_prefixes) 'exact match accepted'
Check (Test-HardwareIdPrefixMatch -DeviceId 'PCI\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_00\4&1&0&08' -Prefixes $m.hardware_prefixes) 'full PnP instance id accepted'
Check (Test-HardwareIdPrefixMatch -DeviceId 'PCI\VEN_1002&DEV_13FC\4&1&0&08' -Prefixes $m.hardware_prefixes) 'Oberon 13FC with backslash boundary accepted'
Check (-not (Test-HardwareIdPrefixMatch -DeviceId 'PCI\VEN_1002&DEV_13FE0&REV_00' -Prefixes $m.hardware_prefixes)) 'prefix collision DEV_13FE0 rejected'
Check (-not (Test-HardwareIdPrefixMatch -DeviceId 'PCI\VEN_1002&DEV_15BF&REV_00' -Prefixes $m.hardware_prefixes)) 'undeclared device 15BF rejected'
Check ((Get-HardwareIdFromInstanceId -InstanceId 'PCI\VEN_1002&DEV_13FC&SUBSYS_00001002\4&1') -eq 'PCI\VEN_1002&DEV_13FC') 'extracts exact non-primary hardware id from instance id'
Check ((Get-HardwareIdFromInstanceId -InstanceId 'PCI\VEN_1002&DEV_13FE0&REV_00') -eq '') 'rejects malformed 5-hex device id'

'4. Test-Bc250BoardIdentity enforces full positive board identity under StrictMode'
$goodBoard = [pscustomobject]@{ Manufacturer = 'ASRock'; Product = 'AMD BC-250' }
$goodBios  = [pscustomobject]@{ Manufacturer = 'American Megatrends Inc.'; SMBIOSBIOSVersion = 'P3.00' }
$goodDev   = 'PCI\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_00\4&19CAF403&0&0041'
$oberonDev = 'PCI\VEN_1002&DEV_13FC&SUBSYS_00001022&REV_00\4&19CAF403&0&0041'
$badSubDev = 'PCI\VEN_1002&DEV_13FE&SUBSYS_13FE1002&REV_00\4&19CAF403&0&0041'

Check (Test-Bc250BoardIdentity -Board $goodBoard -Bios $goodBios -DeviceId $goodDev -DevicePairs $m.device_pairs) 'positive BC-250 PCI + SUBSYS + SMBIOS baseboard + AMI P3.00 BIOS accepted'
Check (-not (Test-Bc250BoardIdentity -Board $goodBoard -Bios $goodBios -DeviceId $oberonDev -DevicePairs $m.device_pairs)) 'Oberon 13FC refused even on BC-250 SMBIOS (board_features=false)'
Check (-not (Test-Bc250BoardIdentity -Board $goodBoard -Bios $goodBios -DeviceId $badSubDev -DevicePairs $m.device_pairs)) 'wrong PCI subsystem refused'
Check (-not (Test-Bc250BoardIdentity -Board ([pscustomobject]@{ Manufacturer = 'LENOVO'; Product = 'LNVNB161216' }) -Bios $goodBios -DeviceId $goodDev -DevicePairs $m.device_pairs)) 'foreign SMBIOS baseboard refused'
Check (-not (Test-Bc250BoardIdentity -Board $goodBoard -Bios ([pscustomobject]@{ Manufacturer = 'LENOVO'; SMBIOSBIOSVersion = 'N3CN35WW' }) -DeviceId $goodDev -DevicePairs $m.device_pairs)) 'foreign BIOS vendor/version refused'
Check (-not (Test-Bc250BoardIdentity -Board $null -Bios $goodBios -DeviceId $goodDev -DevicePairs $m.device_pairs)) 'null board refused safely under StrictMode'
Check (-not (Test-Bc250BoardIdentity -Board ([pscustomobject]@{ Other = 'x' }) -Bios $goodBios -DeviceId $goodDev -DevicePairs $m.device_pairs)) 'board object missing Manufacturer/Product refused safely under StrictMode'
Check (-not (Test-Bc250BoardIdentity -Board @($goodBoard, $goodBoard) -Bios $goodBios -DeviceId $goodDev -DevicePairs $m.device_pairs)) 'duplicate SMBIOS baseboard array refused'
Check (-not (Test-Bc250BoardIdentity -Board $goodBoard -Bios $null -DeviceId $goodDev -DevicePairs $m.device_pairs)) 'null BIOS refused'

'5. install.ps1 gates every BC-250 board feature on $script:BoardFeaturesAllowed'
$instText = [IO.File]::ReadAllText((Join-Path $Installer 'install.ps1'))
Check ($instText -match 'if \(\$script:BoardFeaturesAllowed\) \{\s*\$script:EfiStagePayload = Get-EfiStagePayload') 'EFI stage discovery and ESP probe are gated on BoardFeaturesAllowed'
Check ($instText -match '\$hasTpmPayload = \(\$script:BoardFeaturesAllowed -and \(Test-TpmServicerPayload') 'TPM payload staging is gated on BoardFeaturesAllowed'
Check ($instText -match '-HasEfi \(\$script:BoardFeaturesAllowed -and \(Test-Path') 'EFI payload directory staging is gated on BoardFeaturesAllowed'
Check ($instText -match '\$audioPlan = if \(\$script:BoardFeaturesAllowed\)') 'HD Audio MSI workaround is gated on BoardFeaturesAllowed'
Check ($instText -match 'if \(\$hasTpmPayload -and \$script:BoardFeaturesAllowed\)') 'TPM servicer registration is gated on BoardFeaturesAllowed'
Check ($instText -match 'if \(\$script:BoardFeaturesAllowed -and \$script:EfiStagePhase2 -and -not \$SkipEfiStage -and -not \$NoEfiStage -and -not \$revertedPendingEfiStage\)') 'Phase 2 EFI stage install is gated on BoardFeaturesAllowed'
Check ([regex]::Matches($instText, 'Get-EfiBoardDecision -Devices \$dev -Board \$board -Bios \$bios').Count -eq 2) 'preflight and verification check the current board and BIOS'

'6. Pending EFI work on this board'
& (Join-Path $PSScriptRoot 'test-efi-board.ps1') -Installer $Installer

'7. Installer state I/O in a private temporary directory'
& {
    $script:StateDir = Join-Path ([IO.Path]::GetTempPath()) ([IO.Path]::GetRandomFileName())
    $script:StatePath = Join-Path $script:StateDir 'state.json'
    $script:DryRunMode = $false
    $script:StateDir = (New-Item -ItemType Directory -Path $script:StateDir -ErrorAction Stop).FullName
    try {
        $common = [IO.File]::ReadAllText((Join-Path $Installer 'common.ps1'))
        foreach ($name in 'Read-InstallState', 'Save-InstallState') {
            $fn = [regex]::Match($common, "(?ms)^function $name\b.*?^\}")
            if (-not $fn.Success) { throw "missing $name" }
            . ([scriptblock]::Create($fn.Value))
        }
        if ($null -ne (Read-InstallState)) { throw 'A missing record must not create a state.' }
        $record = [pscustomobject]@{ schema = 1; phase = 'new'; efi_deferred = 'rollback' }
        Save-InstallState $record
        $record.efi_deferred = $null
        # A reader without delete sharing prevents replacement on Windows.
        $locked = [IO.File]::OpenRead($script:StatePath)
        try {
            $failed = $false
            try { Save-InstallState $record } catch { $failed = $true }
        } finally { $locked.Dispose() }
        if (-not $failed -or (Read-InstallState).efi_deferred -ne 'rollback') { throw 'Interrupted replacement lost the pending action.' }
        Save-InstallState $record
        if ($null -ne (Read-InstallState).efi_deferred) { throw 'The completed action is still pending.' }
        foreach ($bad in '', 'null', '[{"schema":1}]', '{') {
            [IO.File]::WriteAllText($script:StatePath, $bad)
            $failed = $false
            try { $null = Read-InstallState } catch { $failed = $true }
            if (-not $failed -or [IO.File]::ReadAllText($script:StatePath) -cne $bad) { throw 'Invalid state was consumed.' }
        }
        'PASS state replacement, interruption and invalid JSON'
    } finally {
        [IO.File]::Delete($script:StatePath)
        [IO.Directory]::Delete($script:StateDir)
    }
}

"installer families: $(if ($fail) { "$fail FAILED" } else { 'all checks passed' }) (PowerShell $($PSVersionTable.PSVersion))"
exit $fail
