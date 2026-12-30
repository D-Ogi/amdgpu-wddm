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
Check ($m.hardware_prefixes.Count -ge 7) 'at least 7 release PCI prefixes loaded (6 Cyan Skillfish + Phoenix)'
Check ($m.primary_hardware_id -eq 'PCI\VEN_1002&DEV_13FE') 'primary hardware id is 1002:13FE'
Check ($m.audio_prefixes -contains 'PCI\VEN_1002&DEV_13FF') 'audio prefix loaded from manifest'
Check ($m.release_infs -contains 'bc250kmd.inf' -and $m.release_infs -contains 'bc250kmd_phoenix.inf') 'release_infs lists both Cyan Skillfish and Phoenix INFs'

$tmpDir = Join-Path ([IO.Path]::GetTempPath()) ('nagi-fam-test-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
[void][IO.Directory]::CreateDirectory($tmpDir)
try {
    $badPath = Join-Path $tmpDir 'bad-hex.json'
    [IO.File]::WriteAllText($badPath, '{"schema":1,"service":"bc250kmd","display_class_guid":"{4d36e968-e325-11ce-bfc1-08002be10318}","families":[{"id":"x","status":"release","inf":"driver/kmd/bc250kmd.inf","board_provider":"none","functions":[],"pci_ids":[{"vendor":"1002","device":"ZZZZ","board_features":false}]}]}')
    $threwBadHex = $false
    try { [void](Get-DriverFamiliesManifest -ManifestPath $badPath) } catch { $threwBadHex = $_.Exception.Message -like 'invalid PCI ID*' }
    Check $threwBadHex 'non-hex device ID in families.json is refused'

    $threwMissingExplicit = $false
    try { [void](Get-DriverFamiliesManifest -ManifestPath (Join-Path $tmpDir 'does-not-exist.json')) } catch { $threwMissingExplicit = $true }
    Check $threwMissingExplicit 'missing explicit -ManifestPath fails closed without falling back'

    $badSubPath = Join-Path $tmpDir 'bad-subrev.json'
    [IO.File]::WriteAllText($badSubPath, '{"schema":1,"service":"bc250kmd","display_class_guid":"{4d36e968-e325-11ce-bfc1-08002be10318}","families":[{"id":"x","status":"release","inf":"driver/phoenix/inf/bc250kmd_phoenix.inf","board_provider":"none","functions":[],"pci_ids":[{"vendor":"1002","device":"15BF","subsystem":"381217AA","board_features":false}]}]}')
    $threwSubRev = $false
    try { [void](Get-DriverFamiliesManifest -ManifestPath $badSubPath) } catch { $threwSubRev = $_.Exception.Message -like 'invalid PCI subsystem/revision*' }
    Check $threwSubRev 'subsystem without revision in families.json is refused'

    $json = [IO.File]::ReadAllText($m.path)
    foreach ($case in @('missing', 'Functions', 'null', '"tpm"', '[null]', '[3]', '[["tpm"]]', '["TPM"]', '["other"]', '["tpm","tpm"]')) {
        $doc = $json | ConvertFrom-Json
        $family = $doc.families[0]
        $family.PSObject.Properties.Remove('functions')
        if ($case -ceq 'Functions') { $family | Add-Member NoteProperty Functions @('tpm') }
        elseif ($case -ne 'missing') {
            $row = ('{"functions":' + $case + '}') | ConvertFrom-Json
            $family | Add-Member NoteProperty functions $row.functions
        }
        $path = Join-Path $tmpDir 'bad-functions.json'
        [IO.File]::WriteAllText($path, ($doc | ConvertTo-Json -Depth 10))
        $refused = $false
        try { [void](Get-DriverFamiliesManifest -ManifestPath $path) } catch { $refused = $_.Exception.Message -like 'invalid functions*' }
        Check $refused "invalid functions refused ($case)"
    }

    $path = Join-Path $tmpDir 'limited.json'
    $doc = $json | ConvertFrom-Json
    $doc.families[0].pci_ids[0].board_features = 'false'
    [IO.File]::WriteAllText($path, ($doc | ConvertTo-Json -Depth 10))
    $disabled = Get-DriverFamiliesManifest -ManifestPath $path
    Check (-not $disabled.device_pairs[0].board_features) 'a string cannot enable board functions'
    $variants = @{}
    foreach ($list in @('[]', '["efi-stage"]', '["tpm"]', '["efi-stage","tpm"]')) {
        $doc = $json | ConvertFrom-Json
        $doc.families[0].functions = (('{"functions":' + $list + '}') | ConvertFrom-Json).functions
        [IO.File]::WriteAllText($path, ($doc | ConvertTo-Json -Depth 10))
        $limited = Get-DriverFamiliesManifest -ManifestPath $path
        $variants[$list] = $limited.device_pairs
        $entry = Get-DriverFamilyEntryForDeviceId -DeviceId $m.primary_hardware_id -DevicePairs $limited.device_pairs
        Check (($entry.functions -is [array]) -and (ConvertTo-Json -InputObject $entry.functions -Compress) -ceq $list) "preserve functions $list"
    }

    $wrongProviders = @{}
    foreach ($case in 'missing', 'none', 'ASRock-BC250', 'array', 'null') {
        $doc = $json | ConvertFrom-Json
        $family = $doc.families[0]
        switch ($case) {
            'missing' { $family.PSObject.Properties.Remove('board_provider') }
            'array'   { $family.board_provider = @('asrock-bc250') }
            'null'    { $family.board_provider = $null }
            default   { $family.board_provider = $case }
        }
        [IO.File]::WriteAllText($path, ($doc | ConvertTo-Json -Depth 10))
        $wrongProviders[$case] = (Get-DriverFamiliesManifest -ManifestPath $path).device_pairs
    }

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
Check (-not (Test-HardwareIdPrefixMatch -DeviceId 'PCI\VEN_1002&DEV_15BF&REV_00' -Prefixes $m.hardware_prefixes)) 'undeclared device 15BF without Legion Go SUBSYS/REV rejected'
Check (Test-HardwareIdPrefixMatch -DeviceId 'PCI\VEN_1002&DEV_15BF&SUBSYS_381217AA&REV_04\4&1&0&08' -Prefixes $m.hardware_prefixes) 'Lenovo Legion Go Phoenix SUBSYS 381217AA REV 04 accepted'
Check ((Get-HardwareIdFromInstanceId -InstanceId 'PCI\VEN_1002&DEV_13FC&SUBSYS_00001002\4&1') -eq 'PCI\VEN_1002&DEV_13FC') 'extracts exact non-primary hardware id from instance id'
Check ((Get-HardwareIdFromInstanceId -InstanceId 'PCI\VEN_1002&DEV_13FE0&REV_00') -eq '') 'rejects malformed 5-hex device id'

$cyanInf = Get-DriverFamilyInfForDeviceId -DeviceId 'PCI\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_00\4&1' -DevicePairs $m.device_pairs
Check ($null -ne $cyanInf -and $cyanInf.family_id -ceq 'cyan-skillfish' -and $cyanInf.inf_name -ceq 'bc250kmd.inf' -and $cyanInf.cat_name -ceq 'bc250kmd.cat') 'Get-DriverFamilyInfForDeviceId maps 13FE to bc250kmd.inf'
$phxInf = Get-DriverFamilyInfForDeviceId -DeviceId 'PCI\VEN_1002&DEV_15BF&SUBSYS_381217AA&REV_04\4&1' -DevicePairs $m.device_pairs
Check ($null -ne $phxInf -and $phxInf.family_id -ceq 'phoenix' -and $phxInf.inf_name -ceq 'bc250kmd_phoenix.inf' -and $phxInf.cat_name -ceq 'bc250kmd_phoenix.cat') 'Get-DriverFamilyInfForDeviceId maps Legion Go Phoenix to bc250kmd_phoenix.inf'
Check ($null -eq (Get-DriverFamilyInfForDeviceId -DeviceId 'PCI\VEN_1002&DEV_15BF&SUBSYS_380317AA&REV_04\4&1' -DevicePairs $m.device_pairs)) 'Get-DriverFamilyInfForDeviceId rejects wrong Phoenix subsystem 380317AA'
Check ($null -eq (Get-DriverFamilyInfForDeviceId -DeviceId 'PCI\VEN_1002&DEV_15BF&SUBSYS_381217AA&REV_05\4&1' -DevicePairs $m.device_pairs)) 'Get-DriverFamilyInfForDeviceId rejects wrong Phoenix revision REV_05'
Check ($null -eq (Get-DriverFamilyInfForDeviceId -DeviceId 'PCI\VEN_1002&DEV_15BF&SUBSYS_381217AA&REV_040\4&1' -DevicePairs $m.device_pairs)) 'Get-DriverFamilyInfForDeviceId rejects REV_040 boundary collision'
Check ($null -eq (Get-DriverFamilyInfForDeviceId -DeviceId 'PCI\VEN_1002&DEV_15BF\4&1' -DevicePairs $m.device_pairs)) 'Get-DriverFamilyInfForDeviceId rejects bare DEV_15BF'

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
$selection = [regex]::Match($instText, '(?ms)^    \$script:BoardFeaturesAllowed = \$false.*?^    \$script:BoardFunctions = @\(\).*?^    \}')
Check $selection.Success 'the preflight selects board functions'
if ($selection.Success) {
    # Run only the selection block. The test supplies all device readings.
    function Get-TestBoardFunctions($Pairs, $Id, $Bios, $DryRun = $false, $DryRunIgnoreBoard = $false) {
        function Add-Check { }
        function Get-DeviceServiceName { }
        function Read-DeviceDriverOwner { }
        $script:HardwareDevicePairs = $Pairs
        $script:HardwareIdPrefix = $m.primary_hardware_id
        $script:HardwareIdPrefixes = $m.hardware_prefixes
        $dev = @()
        if ($Id) { $dev += [pscustomobject]@{ DeviceID = $Id } }
        $board = $goodBoard
        $boardText = 'test'
        . ([scriptblock]::Create($selection.Value))
        return $script:BoardFunctions
    }
    $all = @(Get-TestBoardFunctions $m.device_pairs $goodDev $goodBios)
    Check ($all.Count -eq 9 -and $all -ccontains 'efi-stage' -and $all -ccontains 'tpm') 'confirmed BC-250 gets both EFI and TPM'
    foreach ($list in $variants.Keys) {
        $result = @(Get-TestBoardFunctions $variants[$list] $goodDev $goodBios)
        Check ((ConvertTo-Json -InputObject $result -Compress) -ceq $list) "confirmed board gets only $list"
    }
    foreach ($case in $wrongProviders.Keys) {
        Check (@(Get-TestBoardFunctions $wrongProviders[$case] $goodDev $goodBios).Count -eq 0) "preflight grants no functions for board_provider $case"
    }
    Check (@(Get-TestBoardFunctions $m.device_pairs $oberonDev $goodBios).Count -eq 0) 'a shared family grants no functions on Oberon'
    Check (@(Get-TestBoardFunctions $m.device_pairs $badSubDev $goodBios).Count -eq 0) 'a foreign subsystem gets no board functions'
    Check (@(Get-TestBoardFunctions $m.device_pairs $goodDev $null).Count -eq 0) 'no BIOS reading grants no functions'
    Check (@(Get-TestBoardFunctions $m.device_pairs '' $goodBios $false $true).Count -eq 0) 'a missing device cannot pass outside a dry run'
    Check (@(Get-TestBoardFunctions $m.device_pairs '' $goodBios $true $false).Count -eq 0) 'a dry run alone cannot simulate a missing device'
    Check (@(Get-TestBoardFunctions $m.device_pairs '' $goodBios $true $true).Count -eq 9) 'the dry run can still simulate the primary board'
}
$verify = [regex]::Match($instText, '(?ms)^    \$script:BoardFunctions = @\(\)\r?\n    \$dev = @\(Get-Bc250Device\).*?(?=^    \$svc = Get-DeviceServiceName)')
Check $verify.Success 'verification selects functions independently after restart'
if ($verify.Success) {
    function Get-TestVerifyFunctions($Id, $Firmware, $Pairs = $m.device_pairs) {
        function Get-Bc250Device { if ($Id) { [pscustomobject]@{ DeviceID = $Id } } }
        function Get-CimInstance($ClassName) {
            if ($ClassName -eq 'Win32_BaseBoard') { return $goodBoard }
            if ($ClassName -eq 'Win32_BIOS') { return $Firmware }
            throw 'unexpected query'
        }
        $script:HardwareDevicePairs = $Pairs
        $script:BoardFunctions = @('stale')
        . ([scriptblock]::Create($verify.Value))
        return $script:BoardFunctions
    }
    Check (@(Get-TestVerifyFunctions $goodDev $goodBios).Count -eq 9) 'verify finds all confirmed board functions'
    Check (@(Get-TestVerifyFunctions $oberonDev $goodBios).Count -eq 0) 'verify discards a stale selection on Oberon'
    Check (@(Get-TestVerifyFunctions $goodDev $null).Count -eq 0) 'verify requires current BIOS proof'
    foreach ($case in $wrongProviders.Keys) {
        Check (@(Get-TestVerifyFunctions $goodDev $goodBios $wrongProviders[$case]).Count -eq 0) "verify grants no functions for board_provider $case"
        Check (-not $script:EfiBoardDecision.Allowed -and $script:EfiBoardDecision.Reason -eq 'foreign') "EFI recovery rejects board_provider $case"
    }
}
$stageGate = [regex]::Match($instText, '(?m)^\$canStageEfi = .*')
Check $stageGate.Success 'setup defines a common EFI gate'
foreach ($list in $variants.Keys) {
    $script:HardwareDevicePairs = $variants[$list]
    $d = Get-EfiBoardDecision -Devices @([pscustomobject]@{ DeviceID = $goodDev }) -Board $goodBoard -Bios $goodBios
    $expected = $list.Contains('"efi-stage"') -and $list.Contains('"tpm"')
    Check ($d.Allowed -eq $expected) "recovery checks the EFI and TPM functions in $list"
    if ($stageGate.Success) {
        $script:BoardFunctions = $variants[$list][0].functions
        . ([scriptblock]::Create($stageGate.Value))
        Check ($canStageEfi -eq $expected) "setup checks the EFI and TPM functions in $list"
    }
}
$script:HardwareDevicePairs = $m.device_pairs
Check ($instText -match 'if \(\$canStageEfi\) \{\s*\$script:EfiStagePayload = Get-EfiStagePayload') 'EFI discovery and ESP probe require EFI and TPM'
Check ($instText -match '\$hasTpmPayload = \(\$script:BoardFunctions -ccontains ''tpm'' -and \(Test-TpmServicerPayload') 'TPM payload staging requires tpm'
Check ($instText -match '-HasEfi \(\$canStageEfi -and \(Test-Path') 'EFI payload directory staging requires EFI and TPM'
Check ($instText -match '\$audioPlan = if \(\$script:BoardFeaturesAllowed\)') 'HD Audio MSI workaround is gated on BoardFeaturesAllowed'
Check ($instText -match 'if \(\$hasTpmPayload -and \$script:BoardFunctions -ccontains ''tpm''\)') 'TPM servicer registration requires tpm'
Check ($instText -match 'if \(-not \$script:EfiBoardDecision.Allowed\)') 'EFI promotion requires a new board decision'
Check ($instText -match 'if \(\$canStageEfi -and -not \$SkipEfiStage -and -not \$NoEfiStage -and -not \$revertedPendingEfiStage -and -not \$script:EfiStagePhase2\)') 'the EFI skip message requires EFI and TPM'
Check ($instText -match 'if \(\$canStageEfi -and \$script:EfiStagePhase2 -and -not \$SkipEfiStage -and -not \$NoEfiStage -and -not \$revertedPendingEfiStage\)') 'Phase 2 EFI stage install requires EFI, TPM and an active plan'
Check ([regex]::Matches($instText, '-CoreUnlock \(\$script:BoardFunctions -ccontains ''cores'' -and -not \[bool\]\$DisableCoreUnlock\)').Count -eq 2) 'both EFI phases require cores to unlock cores'
Check ([regex]::Matches($instText, '-PreOsTpm \(\$script:BoardFunctions -ccontains ''tpm'' -and -not \[bool\]\$DisablePreOsTpm\)').Count -eq 2) 'both EFI phases require tpm for pre-OS TPM'
Check ($instText -match 'Test-Bc250BoardIdentity -Board \$board -Bios \$bios -DeviceId') 'install.ps1 passes both baseboard and BIOS to Test-Bc250BoardIdentity'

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
