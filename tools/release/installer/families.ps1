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

function Test-Hex4String {
    param([string]$Value)
    return [bool]($Value -and ($Value -cmatch '^[0-9A-F]{4}$'))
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
    foreach ($fam in @($doc.families)) {
        if ([string]$fam.status -ne 'release') { continue }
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
            $prefix = "PCI\VEN_$ven&DEV_$dev"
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
                vendor              = "0x$ven"
                device              = "0x$dev"
                prefix              = $prefix
                audio_prefix        = $audioPrefix
                board_features      = [bool]$p.board_features
                board_provider      = [string]$fam.board_provider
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

# Positive board identification for board-specific features (EFI stage, TPM filter, HD Audio MSI, board tuning).
# Mirrors driver/common/board/board_identity.c: requires a declared board_features=true PCI ID, matching PCI
# subsystem, exactly one SMBIOS baseboard matching Manufacturer/Product, and exactly one BIOS matching the
# declared BIOS vendor and version list.
function Test-Bc250BoardIdentity {
    param($Board, [string]$DeviceId, $Bios = $null, $DevicePairs = $null)
    $entry = Get-DriverFamilyEntryForDeviceId -DeviceId $DeviceId -DevicePairs $DevicePairs
    if ($null -eq $entry -or -not [bool]$entry.board_features) { return $false }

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
