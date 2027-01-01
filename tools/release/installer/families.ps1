# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Shared GPU family manifest loader and positive board-identity checks (P007 section 12).
# Windows PowerShell 5.1 syntax only (ASCII only, no ternary, no '??', no '&&').

$script:FamiliesScriptDir = $PSScriptRoot

function Get-ParentPathSafe {
    param([string]$Path, [int]$Levels = 1)
    $cur = $Path
    for ($i = 0; $i -lt $Levels; $i++) {
        if (-not $cur) { return $null }
        $cur = Split-Path -Parent $cur
    }
    if (-not $cur) { return $null }
    return $cur
}

function Test-Hex2String {
    param([string]$Value)
    return [bool]($Value -and ($Value -cmatch '^[0-9A-F]{2}$'))
}

function Test-Hex4String {
    param([string]$Value)
    return [bool]($Value -and ($Value -cmatch '^[0-9A-F]{4}$'))
}

function Test-Hex8String {
    param([string]$Value)
    return [bool]($Value -and ($Value -cmatch '^[0-9A-F]{8}$'))
}

function Get-DriverFamiliesManifest {
    param([string]$ManifestPath = '', [string]$SearchDir = '')
    $baseDir = if ($SearchDir) { $SearchDir } else { $script:FamiliesScriptDir }
    $chosen = $null
    if ($ManifestPath) {
        if (-not (Test-Path -LiteralPath $ManifestPath -PathType Leaf)) {
            throw "explicit driver family manifest not found: $ManifestPath"
        }
        $chosen = $ManifestPath
    }
    if (-not $chosen -and $baseDir) {
        $direct = Join-Path $baseDir 'families.json'
        if (Test-Path -LiteralPath $direct -PathType Leaf) {
            $chosen = $direct
        }
    }
    if (-not $chosen -and $baseDir) {
        $parent1 = Get-ParentPathSafe -Path $baseDir -Levels 1
        if ($parent1) {
            $instCand = Join-Path $parent1 'installer\families.json'
            if (Test-Path -LiteralPath $instCand -PathType Leaf) { $chosen = $instCand }
        }
    }
    if (-not $chosen -and $baseDir) {
        $repoGuess = Get-ParentPathSafe -Path $baseDir -Levels 3
        if ($repoGuess) {
            $repoCand = Join-Path $repoGuess 'driver\families.json'
            if (Test-Path -LiteralPath $repoCand -PathType Leaf) { $chosen = $repoCand }
        }
    }
    if (-not $chosen) { throw 'driver family manifest (families.json) not found' }
    $doc = Get-Content -LiteralPath $chosen -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($null -eq $doc -or [int]$doc.schema -ne 1) { throw "invalid driver family manifest ($chosen): unsupported schema" }
    $hwPrefixes = @()
    $audioPrefixes = @()
    $pairs = @()
    $releaseInfs = @()
    $releaseFamilies = @()
    $knownFunctions = @('sensors', 'clocks', 'fan', 'voltage', 'cu-mode', 'cores', 'efi-stage', 'tpm', 'uma')
    foreach ($fam in @($doc.families)) {
        $property = $fam.PSObject.Properties['functions']
        if (-not $property -or $property.Name -cne 'functions' -or $property.Value -isnot [array]) {
            throw "invalid functions in driver family manifest ($chosen): expected an array"
        }
        $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
        foreach ($name in $property.Value) {
            if ($name -isnot [string] -or [array]::IndexOf($knownFunctions, $name) -lt 0 -or -not $seen.Add($name)) {
                throw "invalid functions in driver family manifest ($chosen): unknown or repeated name"
            }
        }
        if ([string]$fam.status -ne 'release') { continue }
        $infRel = [string]$fam.inf
        $infName = if ($infRel) { [IO.Path]::GetFileName($infRel) } else { '' }
        if (-not $infName -or $infName -notmatch '\.inf$') {
            throw "invalid INF path in driver family manifest ($chosen): $infRel"
        }
        $catName = [IO.Path]::ChangeExtension($infName, '.cat')
        if ($releaseInfs -notcontains $infName) { $releaseInfs += $infName }
        $boardProvider = ''
        $provider = $fam.PSObject.Properties['board_provider']
        if ($provider -and $provider.Name -ceq 'board_provider' -and $provider.Value -is [string]) {
            $boardProvider = $provider.Value
        }
        $famName = if ($fam.PSObject.Properties['name'] -and $fam.name) { [string]$fam.name } else { '' }
        $releaseFamilies += [ordered]@{
            id             = [string]$fam.id
            name           = $famName
            inf            = $infRel
            inf_name       = $infName
            cat_name       = $catName
            board_provider = $boardProvider
        }
        $boardMfg = ''
        $boardProd = ''
        $boardSubsys = ''
        $boardBiosVendor = ''
        $boardBiosVersions = @()
        if ($fam.PSObject.Properties['board_smbios'] -and $fam.board_smbios) {
            $bs = $fam.board_smbios
            if ($bs.PSObject.Properties['manufacturer'] -and $bs.manufacturer) { $boardMfg = [string]$bs.manufacturer }
            if ($bs.PSObject.Properties['product'] -and $bs.product) { $boardProd = [string]$bs.product }
            if ($bs.PSObject.Properties['subsystem'] -and $bs.subsystem) { $boardSubsys = ([string]$bs.subsystem).ToUpperInvariant() }
            if ($bs.PSObject.Properties['bios_vendor'] -and $bs.bios_vendor) { $boardBiosVendor = [string]$bs.bios_vendor }
            if ($bs.PSObject.Properties['bios_versions'] -and $bs.bios_versions) {
                $boardBiosVersions = @($bs.bios_versions | ForEach-Object { [string]$_ })
            }
        }
        foreach ($p in @($fam.pci_ids)) {
            $ven = ([string]$p.vendor).ToUpperInvariant()
            $dev = ([string]$p.device).ToUpperInvariant()
            if (-not (Test-Hex4String $ven) -or -not (Test-Hex4String $dev)) {
                throw "invalid PCI ID in driver family manifest ($chosen): ${ven}:${dev}"
            }
            $hasSub = ($p.PSObject.Properties['subsystem'] -and $null -ne $p.subsystem -and [string]$p.subsystem -ne '')
            $hasRev = ($p.PSObject.Properties['revision'] -and $null -ne $p.revision -and [string]$p.revision -ne '')
            if ($hasSub -ne $hasRev) {
                throw "invalid PCI subsystem/revision in driver family manifest ($chosen): ${ven}:${dev} must declare both or neither"
            }
            $sub = ''
            $rev = ''
            if ($hasSub) {
                $sub = ([string]$p.subsystem).ToUpperInvariant()
                $rev = ([string]$p.revision).ToUpperInvariant()
                if (-not (Test-Hex8String $sub) -or -not (Test-Hex2String $rev)) {
                    throw "invalid PCI subsystem/revision in driver family manifest ($chosen): ${ven}:${dev} subsys=$sub rev=$rev"
                }
            }
            $prefix = if ($hasSub) { "PCI\VEN_$ven&DEV_$dev&SUBSYS_$sub&REV_$rev" } else { "PCI\VEN_$ven&DEV_$dev" }
            $hwPrefixes += $prefix
            $audioPrefix = ''
            if ($p.PSObject.Properties['audio_device'] -and $p.audio_device) {
                $aud = ([string]$p.audio_device).ToUpperInvariant()
                if (-not (Test-Hex4String $aud)) {
                    throw "invalid audio_device in driver family manifest ($chosen): $aud"
                }
                $audioPrefix = "PCI\VEN_$ven&DEV_$aud"
                $audioPrefixes += $audioPrefix
            }
            $pairs += [ordered]@{
                family_id           = [string]$fam.id
                inf_name            = $infName
                cat_name            = $catName
                vendor              = "0x$ven"
                device              = "0x$dev"
                subsystem           = $sub
                revision            = $rev
                prefix              = $prefix
                audio_prefix        = $audioPrefix
                board_features      = ($p.board_features -is [bool] -and $p.board_features)
                functions           = @($fam.functions)
                board_provider      = $boardProvider
                board_manufacturer  = $boardMfg
                board_product       = $boardProd
                board_subsystem     = $boardSubsys
                board_bios_vendor   = $boardBiosVendor
                board_bios_versions = @($boardBiosVersions)
            }
        }
    }
    if ($hwPrefixes.Count -eq 0) { throw "driver family manifest ($chosen) declares no release PCI IDs" }
    $primaryAudio = if ($audioPrefixes.Count -gt 0) { [string]$audioPrefixes[0] } else { '' }
    return [ordered]@{
        path                = $chosen
        service             = [string]$doc.service
        display_class_guid  = [string]$doc.display_class_guid
        hardware_prefixes   = @($hwPrefixes)
        primary_hardware_id = [string]$hwPrefixes[0]
        audio_prefixes      = @($audioPrefixes)
        primary_audio_id    = $primaryAudio
        release_infs        = @($releaseInfs)
        release_families    = @($releaseFamilies)
        device_pairs        = @($pairs)
    }
}

function Test-HardwareIdPrefixMatch {
    param([string]$DeviceId, [string[]]$Prefixes)
    if (-not $DeviceId) { return $false }
    foreach ($p in @($Prefixes)) {
        if (-not $p) { continue }
        if ($DeviceId.Length -lt $p.Length) { continue }
        if (-not $DeviceId.StartsWith($p, [StringComparison]::OrdinalIgnoreCase)) { continue }
        if ($DeviceId.Length -eq $p.Length) { return $true }
        $next = $DeviceId[$p.Length]
        if ($next -eq '&' -or $next -eq '\') { return $true }
    }
    return $false
}

function Get-HardwareIdFromInstanceId {
    param([string]$InstanceId)
    if (-not $InstanceId) { return '' }
    if ($InstanceId -match '^(PCI\\VEN_[0-9A-Fa-f]{4}&DEV_[0-9A-Fa-f]{4})(?:$|&|\\)') {
        return $Matches[1].ToUpperInvariant()
    }
    return ''
}

function Get-DriverFamilyEntryForDeviceId {
    param([string]$DeviceId, $DevicePairs = $null)
    if (-not $DeviceId) { return $null }
    $pairs = if ($null -ne $DevicePairs) { @($DevicePairs) } else { @($script:HardwareDevicePairs) }
    foreach ($entry in $pairs) {
        if ($entry -and $entry.prefix -and (Test-HardwareIdPrefixMatch -DeviceId $DeviceId -Prefixes @([string]$entry.prefix))) {
            return $entry
        }
    }
    return $null
}

function Get-DriverFamilyInfForDeviceId {
    param([string]$DeviceId, $DevicePairs = $null)
    $entry = Get-DriverFamilyEntryForDeviceId -DeviceId $DeviceId -DevicePairs $DevicePairs
    if ($null -eq $entry) { return $null }
    return [ordered]@{
        family_id = [string]$entry.family_id
        inf_name  = [string]$entry.inf_name
        cat_name  = [string]$entry.cat_name
    }
}

function Test-Bc250BoardEntry {
    param($Entry)
    return ($null -ne $Entry -and $Entry.board_features -is [bool] -and $Entry.board_features -and
        [string]::Equals($Entry.board_provider, 'asrock-bc250', [StringComparison]::Ordinal))
}

# Positive board identification for board-specific features (EFI stage, TPM filter, HD Audio MSI, board tuning).
# Mirrors driver/common/board/board_identity.c: requires a declared board_features=true PCI ID, matching PCI
# subsystem, exactly one SMBIOS baseboard matching Manufacturer/Product, and exactly one BIOS matching the
# declared BIOS vendor and version list.
function Test-Bc250BoardIdentity {
    param($Board, [string]$DeviceId, $Bios = $null, $DevicePairs = $null)
    $entry = Get-DriverFamilyEntryForDeviceId -DeviceId $DeviceId -DevicePairs $DevicePairs
    if (-not (Test-Bc250BoardEntry $entry)) { return $false }

    $wantSubsys = [string]$entry.board_subsystem
    if ($wantSubsys) {
        $subsysTag = "SUBSYS_$wantSubsys"
        if ($DeviceId.IndexOf($subsysTag, [StringComparison]::OrdinalIgnoreCase) -lt 0) { return $false }
        $idx = $DeviceId.IndexOf($subsysTag, [StringComparison]::OrdinalIgnoreCase)
        $endIdx = $idx + $subsysTag.Length
        if ($endIdx -lt $DeviceId.Length) {
            $ch = $DeviceId[$endIdx]
            if ($ch -ne '&' -and $ch -ne '\') { return $false }
        }
    }

    $boards = @($Board | Where-Object { $null -ne $_ })
    if ($boards.Count -ne 1) { return $false }
    $b = $boards[0]
    if (-not $b.PSObject.Properties['Manufacturer'] -or -not $b.PSObject.Properties['Product']) { return $false }
    $mfg = ([string]$b.Manufacturer).Trim()
    $prod = ([string]$b.Product).Trim()
    if (-not [string]::Equals($mfg, [string]$entry.board_manufacturer, [StringComparison]::Ordinal) -or
        -not [string]::Equals($prod, [string]$entry.board_product, [StringComparison]::Ordinal)) {
        return $false
    }

    $wantBiosVendor = [string]$entry.board_bios_vendor
    $wantBiosVersions = @($entry.board_bios_versions)
    if ($wantBiosVendor) {
        $biosList = @($Bios | Where-Object { $null -ne $_ })
        if ($biosList.Count -ne 1) { return $false }
        $bi = $biosList[0]
        if (-not $bi.PSObject.Properties['Manufacturer'] -or -not $bi.PSObject.Properties['SMBIOSBIOSVersion']) { return $false }
        $bmfg = ([string]$bi.Manufacturer).Trim()
        $bver = ([string]$bi.SMBIOSBIOSVersion).Trim()
        if (-not [string]::Equals($bmfg, $wantBiosVendor, [StringComparison]::Ordinal)) { return $false }
        if ($wantBiosVersions.Count -gt 0) {
            $verOk = $false
            foreach ($v in $wantBiosVersions) {
                if ([string]::Equals($bver, [string]$v, [StringComparison]::Ordinal)) { $verOk = $true; break }
            }
            if (-not $verOk) { return $false }
        }
    }
    return $true
}

# Schema 1 records the disk, route and pending flag in each stage. The first
# records have no deferred action. A pending entry alone is not a rollback.
# The installer builds ordered dictionaries. JSON loads them as objects.
function Get-EfiRecoveryState {
    param($State)
    $valid = [pscustomobject]@{ Valid = $true; HasStage = $false; Action = ''; Warning = '' }
    if ($null -eq $State) { return $valid }
    $invalid = [pscustomobject]@{
        Valid = $false; HasStage = $false; Action = ''
        Warning = 'Invalid EFI recovery record. Keep the installer and its state. Check the original installation record before retrying.'
    }
    if ($State -is [Collections.IDictionary]) { $State = [pscustomobject]$State }
    if ($State.PSObject.Properties['efi_recovery_inconsistent'] -or
        -not $State.PSObject.Properties['schema'] -or
        ($State.schema -isnot [int] -and $State.schema -isnot [long]) -or $State.schema -ne 1 -or
        -not $State.PSObject.Properties['phase'] -or $State.phase -isnot [string] -or
        [string]::IsNullOrWhiteSpace($State.phase)) { return $invalid }

    if ($State.PSObject.Properties['efi_deferred'] -and $null -ne $State.efi_deferred) {
        $action = $State.efi_deferred
        if ($action -isnot [string] -or $action -cnotin @('rollback', 'promote')) { return $invalid }
        $valid.Action = $action
    }
    if (-not $State.PSObject.Properties['efi_stage'] -or $null -eq $State.efi_stage) {
        if ($State.phase -eq 'efi-cks-pending' -or $valid.Action) { return $invalid }
        # efi-revert-pending waits for a restart after removal of the stage.
        return $valid
    }

    $stage = $State.efi_stage
    if ($stage -is [Collections.IDictionary]) { $stage = [pscustomobject]$stage }
    if ($State.phase -eq 'efi-revert-pending' -or
        -not $stage.PSObject.Properties['disk_number'] -or
        ($stage.disk_number -isnot [int] -and $stage.disk_number -isnot [long]) -or
        $stage.disk_number -lt 0 -or $stage.disk_number -gt [int]::MaxValue -or
        -not $stage.PSObject.Properties['media_route'] -or $stage.media_route -isnot [string] -or
        $stage.media_route -cnotin @('gpt-nvme', 'gpt-usb', 'mbr-usb') -or
        -not $stage.PSObject.Properties['boot_entry_pending'] -or $stage.boot_entry_pending -isnot [bool]) {
        return $invalid
    }
    if ($stage.media_route -eq 'mbr-usb' -and $stage.boot_entry_pending) { return $invalid }
    if ($valid.Action -eq 'promote' -and -not $stage.boot_entry_pending) { return $invalid }
    $valid.HasStage = $true
    return $valid
}

# The disk can move between boots. An old installer state is not board identification.
function Get-EfiBoardDecision {
    param($Devices, $Board, $Bios)
    $unknown = [pscustomobject]@{
        Allowed = $false
        Reason = 'unreadable'
        Warning = 'Cannot confirm the board. EFI files, boot entries and recovery data are kept. Retry on the original ASRock BC-250 when board and BIOS readings are available.'
    }
    $other = [pscustomobject]@{
        Allowed = $false
        Reason = 'foreign'
        Warning = 'This configuration does not match the ASRock BC-250. EFI files, boot entries and recovery data are kept. Finish EFI recovery on the original ASRock BC-250.'
    }
    if (@($Devices).Count -ne 1 -or -not $Devices -or -not $Devices[0].PSObject.Properties['DeviceID']) {
        return $unknown
    }
    $id = [string]$Devices[0].DeviceID
    if (-not (Get-HardwareIdFromInstanceId $id)) { return $unknown }
    $entry = Get-DriverFamilyEntryForDeviceId -DeviceId $id
    if (-not (Test-Bc250BoardEntry $entry)) { return $other }
    if ($entry.board_subsystem -and $id -notmatch '&SUBSYS_[0-9a-f]{8}(&|\\|$)') { return $unknown }
    foreach ($item in @(@{ data = $Board; fields = 'Manufacturer', 'Product' },
                        @{ data = $Bios; fields = 'Manufacturer', 'SMBIOSBIOSVersion' })) {
        if (-not $item.data -or @($item.data).Count -ne 1) { return $unknown }
        foreach ($field in $item.fields) {
            $property = $item.data[0].PSObject.Properties[$field]
            if (-not $property -or [string]::IsNullOrWhiteSpace([string]$property.Value)) { return $unknown }
        }
    }
    if (-not (Test-Bc250BoardIdentity -Board $Board -Bios $Bios -DeviceId $id)) { return $other }
    # EFI discovery reads a TPM witness, even if the user did not request pre-OS TPM.
    if ($entry.functions -cnotcontains 'efi-stage' -or $entry.functions -cnotcontains 'tpm') {
        return [pscustomobject]@{
            Allowed = $false
            Reason = 'disabled'
            Warning = 'EFI recovery data is kept. Retry on the original ASRock BC-250 with a package that supports EFI and TPM.'
        }
    }
    return [pscustomobject]@{ Allowed = $true; Reason = 'confirmed'; Warning = '' }
}
