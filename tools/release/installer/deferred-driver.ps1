# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# BD-152: stage a driver set without rebinding a live display device (BD-060).
# DiInstallDriverW / DIIRFLAG_INSTALL_AS_SET, SDK 26100 newdev.h and the Microsoft API reference:
# all INFs in the directory are staged now, activated and installed at the next shutdown.
# PowerShell 5.1. Dot-sourcing defines functions only; host tests inject the native call.

function Test-InfHasReboot([string[]]$Lines) {
    return [bool](@($Lines | Where-Object { ($_ -replace ';.*$', '').Trim() -match '^Reboot(?:\s|=|$)' }).Count)
}

function Invoke-DriverSetStage {
    param([Parameter(Mandatory)][string]$InfFile, [scriptblock]$NativeCall)
    $inf = [IO.Path]::GetFullPath($InfFile)
    $dir = Split-Path -Parent $inf
    $files = @(Get-ChildItem -LiteralPath $dir -Filter '*.inf' -File)
    # INSTALL_AS_SET takes a directory, not an INF. An extra INF must never slip into that set.
    if ($files.Count -ne 1 -or $files[0].FullName -ine $inf) { throw 'driver set must contain exactly the selected KMD INF' }
    if (Test-InfHasReboot ([IO.File]::ReadAllLines($inf))) { throw 'Reboot is not supported in a display INF (BD-152)' }
    if (-not $NativeCall) {
        if (-not ('AmdgpuWddm.DeferredDriver' -as [type])) {
            Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
namespace AmdgpuWddm {
    public static class DeferredDriver {
        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("newdev.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        static extern bool DiInstallDriverW(IntPtr parent, string directory, uint flags,
            [MarshalAs(UnmanagedType.Bool)] out bool needReboot);
        public static bool Stage(string directory, uint flags) {
            bool reboot;
            if (!DiInstallDriverW(IntPtr.Zero, directory, flags, out reboot))
                throw new Win32Exception(Marshal.GetLastWin32Error());
            return reboot;
        }
    }
}
'@
        }
        $NativeCall = { param($Directory, $Flags) [AmdgpuWddm.DeferredDriver]::Stage($Directory, $Flags) }
    }
    $needReboot = & $NativeCall $dir ([uint32]0x40) # DIIRFLAG_INSTALL_AS_SET; never FORCE_INF
    if ($needReboot -isnot [bool]) { throw 'driver set API did not return its BOOL restart result' }
    # Even FALSE says nothing about the current binding. INSTALL_AS_SET still activates at shutdown.
    return [pscustomobject]@{ method = 'di-install-as-set'; deferred = $true; api_need_reboot = $needReboot
        text = "driver set staged; activation at shutdown; API NeedReboot=$needReboot" }
}

# Pure helpers for Windows 32-bit PnP driver rank (0xSSFFMMMM, lower numeric value wins) and OS-resolved
# metadata of competing non-inbox OEM display drivers (oem<N>.inf). No third-party INF text is parsed.
function Get-InfFeatureScore([string]$InfText, [string]$InstallSection = '') {
    $section = ''
    $wantBase = if ($InstallSection) { ($InstallSection -split '\.', 2)[0] } else { '' }
    $exactScore = $null
    $baseScore = $null
    foreach ($line in ($InfText -split "`r?`n")) {
        $clean = ($line -replace ';.*$', '').Trim()
        if ($clean -match '^\[([^\]]+)\]$') { $section = $Matches[1].Trim(); continue }
        if ($clean -notmatch '^FeatureScore\s*=\s*(?:0x)?0*([0-9A-Fa-f]{1,2})\s*$') { continue }
        $val = [uint32][Convert]::ToUInt32($Matches[1], 16)
        if (-not $wantBase) { return $val }
        if ($section -ieq $InstallSection) {
            if ($null -eq $exactScore) { $exactScore = $val }
            continue
        }
        $secBase = ($section -split '\.', 2)[0]
        if ($secBase -ieq $wantBase -and $null -eq $baseScore) { $baseScore = $val }
    }
    if ($null -ne $exactScore) { return $exactScore }
    if ($null -ne $baseScore) { return $baseScore }
    return [uint32]0xFF
}

function Get-InfModelEntries([string]$InfText) {
    $section = ''
    $modelPrefixes = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
    $entries = New-Object System.Collections.ArrayList
    foreach ($line in ($InfText -split "`r?`n")) {
        $clean = ($line -replace ';.*$', '').Trim()
        if ($clean -match '^\[([^\]]+)\]$') { $section = $Matches[1].Trim(); continue }
        if ($section -ieq 'Manufacturer' -and $clean -match '^[^=]+=\s*([^,\s]+)') {
            [void]$modelPrefixes.Add($Matches[1].Trim())
        }
    }
    $section = ''
    foreach ($line in ($InfText -split "`r?`n")) {
        $clean = ($line -replace ';.*$', '').Trim()
        if ($clean -match '^\[([^\]]+)\]$') { $section = $Matches[1].Trim(); continue }
        $baseSection = ($section -split '\.', 2)[0]
        if ($modelPrefixes.Contains($baseSection) -and $clean -match '^[^=]+=\s*([^,\s]+)\s*,\s*(.+)$') {
            $installSec = $Matches[1].Trim()
            # Keep empty first slot intact so compatible-id-only lines ("= Sec, , COMPAT") never promote compat to hw_id.
            $raw = @($Matches[2] -split ',' | ForEach-Object { $_.Trim() })
            $hwId = if ($raw.Count -ge 1) { [string]$raw[0] } else { '' }
            $compat = [string[]]@()
            if ($raw.Count -gt 1) { $compat = [string[]]@($raw[1..($raw.Count - 1)] | Where-Object { $_ }) }
            if ($hwId -or $compat.Count) {
                [void]$entries.Add([pscustomobject]@{ section = $installSec; hw_id = $hwId; compat_ids = $compat })
            }
        }
    }
    return @($entries)
}

function Get-InfHardwareIds([string]$InfText) {
    $ids = New-Object System.Collections.ArrayList
    foreach ($entry in @(Get-InfModelEntries $InfText)) {
        if ($entry.hw_id) { [void]$ids.Add($entry.hw_id) }
        foreach ($cid in @($entry.compat_ids)) { [void]$ids.Add($cid) }
    }
    return @($ids)
}

function Get-ExpectedStagedDriverRank {
    param(
        [Parameter(Mandatory)][string]$StagedInfText,
        [AllowNull()][string[]]$DeviceHardwareIds,
        [AllowNull()][string[]]$DeviceCompatibleIds,
        # Top byte SS of DEVPKEY_Device_DriverRank (0xSSFFMMMM). In Windows 7/10/11, SS = 0x00 for all trusted
        # signatures (WHQL, Inbox, and Authenticode signed by a TrustedPublisher, which the installer imports into
        # LocalMachine\Root and TrustedPublisher before staging). This is distinct from SetupAPI's separate 32-bit
        # SIGNERSCORE_AUTHENTICODE constant (0x0F000000).
        [uint32]$SignatureScore = 0x00
    )
    $entries = @(Get-InfModelEntries $StagedInfText)
    if (-not $entries.Count) { return $null }
    $hwList = @($DeviceHardwareIds | Where-Object { $_ })
    $compatList = @($DeviceCompatibleIds | Where-Object { $_ })
    $bestRank = $null
    foreach ($entry in $entries) {
        $entryCompat = @($entry.compat_ids)
        $matchScore = $null
        if ($entry.hw_id) {
            for ($i = 0; $i -lt $hwList.Count; $i++) {
                if ([string]$hwList[$i] -ieq $entry.hw_id) { $matchScore = [uint32]$i; break }
            }
        }
        if ($null -eq $matchScore -and $entryCompat.Count) {
            for ($i = 0; $i -lt $hwList.Count; $i++) {
                $devId = [string]$hwList[$i]
                if (@($entryCompat | Where-Object { $_ -ieq $devId }).Count) {
                    $matchScore = [uint32](0x1000 + $i)
                    break
                }
            }
        }
        if ($null -eq $matchScore -and $entry.hw_id) {
            for ($j = 0; $j -lt $compatList.Count; $j++) {
                if ([string]$compatList[$j] -ieq $entry.hw_id) { $matchScore = [uint32](0x2000 + $j); break }
            }
        }
        if ($null -eq $matchScore -and $entryCompat.Count) {
            # Compat-to-Compat rank is 0x3000 + (infCompatIdx * 0x100) + devCompatIdx; outer loop on $k finds minimum.
            for ($k = 0; $k -lt $entryCompat.Count -and $null -eq $matchScore; $k++) {
                for ($j = 0; $j -lt $compatList.Count; $j++) {
                    if ([string]$compatList[$j] -ieq [string]$entryCompat[$k]) {
                        $matchScore = [uint32](0x3000 + ($k * 0x100) + $j)
                        break
                    }
                }
            }
        }
        if ($null -eq $matchScore) { continue }
        $feature = Get-InfFeatureScore $StagedInfText $entry.section
        $rank = [uint32]((([uint32]($SignatureScore -band 0xFF)) * [uint32]0x1000000) +
                         (([uint32]($feature -band 0xFF)) * [uint32]0x10000) +
                         [uint32]($matchScore -band 0xFFFF))
        if ($null -eq $bestRank -or $rank -lt $bestRank) { $bestRank = $rank }
    }
    return $bestRank
}

function ConvertTo-UInt32Rank($Value) {
    if ($null -eq $Value) { return $null }
    if ($Value -is [uint32]) { return [uint32]$Value }
    if ($Value -is [int32]) { return [BitConverter]::ToUInt32([BitConverter]::GetBytes([int32]$Value), 0) }
    if ($Value -is [int64]) {
        if ($Value -ge 0L -and $Value -le 4294967295L) { return [uint32]$Value }
        return $null
    }
    if ($Value -is [uint64]) {
        if ($Value -le [uint64]4294967295) { return [uint32]$Value }
        return $null
    }
    $s = ([string]$Value).Trim()
    if ($s -match '\A0[xX]([0-9A-Fa-f]{1,8})\z') { return [uint32][Convert]::ToUInt32($Matches[1], 16) }
    $out = [uint32]0
    if ([uint32]::TryParse($s, [ref]$out)) { return $out }
    return $null
}

function ConvertTo-OsDriverDate($Value) {
    if ($null -eq $Value) { return $null }
    if ($Value -is [DateTime]) {
        $d = if ($Value.Kind -eq [DateTimeKind]::Local) { $Value.ToUniversalTime().Date } else { $Value.Date }
        return [DateTime]::new($d.Year, $d.Month, $d.Day, 0, 0, 0, [DateTimeKind]::Unspecified)
    }
    $text = ([string]$Value).Trim()
    if (-not $text) { return $null }
    $parsed = [DateTime]::MinValue
    foreach ($fmt in @('MM/dd/yyyy', 'M/d/yyyy', 'yyyy-MM-dd')) {
        if ([DateTime]::TryParseExact($text, $fmt, [Globalization.CultureInfo]::InvariantCulture,
                [Globalization.DateTimeStyles]::None, [ref]$parsed)) {
            return [DateTime]::new($parsed.Year, $parsed.Month, $parsed.Day, 0, 0, 0, [DateTimeKind]::Unspecified)
        }
    }
    if ([DateTime]::TryParse($text, [Globalization.CultureInfo]::InvariantCulture,
            [Globalization.DateTimeStyles]::AdjustToUniversal, [ref]$parsed)) {
        return [DateTime]::new($parsed.Year, $parsed.Month, $parsed.Day, 0, 0, 0, [DateTimeKind]::Unspecified)
    }
    return $null
}

function ConvertTo-OsDriverVersion($Value) {
    if ($null -eq $Value) { return $null }
    $text = ([string]$Value).Trim()
    if ($text -cnotmatch '\A([0-9]{1,5})\.([0-9]{1,5})\.([0-9]{1,5})\.([0-9]{1,5})\z') { return $null }
    $p0 = [int]$Matches[1]; $p1 = [int]$Matches[2]; $p2 = [int]$Matches[3]; $p3 = [int]$Matches[4]
    if ($p0 -gt 65535 -or $p1 -gt 65535 -or $p2 -gt 65535 -or $p3 -gt 65535) { return $null }
    return [version]::new($p0, $p1, $p2, $p3)
}

function Get-BoundProp($Bound, [string]$Name) {
    if ($null -eq $Bound) { return $null }
    if ($Bound -is [Collections.IDictionary]) {
        if ($Bound.Contains($Name)) { return $Bound[$Name] }
        return $null
    }
    $prop = $Bound.PSObject.Properties[$Name]
    if ($prop) { return $prop.Value }
    return $null
}

# BD-227: INSTALL_AS_SET installs the staged set at shutdown only on a device that it is the best match for, and
# DIIRFLAG_FORCE_INF is ignored together with it (DiInstallDriverW reference), so no deferred install can be forced.
# For our own package (ours == true), two packages share signer and hardware ID so PnP orders them by DriverVer date
# and then version, keeping the installed one on a tie (setupapi: "Driver does not need to be installed on device").
# For any competing non-inbox OEM display driver (oem<N>.inf with ours == false), Windows evaluates 32-bit DriverRank
# (0xSSFFMMMM, lower wins) first and breaks ties by OS-resolved DriverDate and DriverVersion.
# Pure: $Bound is a reading of Read-DriverSetBinding. { ok, id, detail }; id is the end of the preflight check id.
function Get-DriverSetRankDecision {
    param([Parameter(Mandatory)][AllowEmptyString()][string]$StagedInfText, [Parameter(Mandatory)][string]$StagedInfSha, $Bound)
    function Out([bool]$Ok, [string]$Id, [string]$Detail) { return [pscustomobject]@{ ok = $Ok; id = $Id; detail = $Detail } }
    try { $staged = Get-InfDriverIdentity $StagedInfText } catch { return Out $false 'unreadable' "the INF of this package: $($_.Exception.Message)" }
    if ((Get-BoundProp $Bound 'owner') -eq 'unknown') {
        return Out $false 'unreadable' "$(Get-BoundProp $Bound 'owner_detail'), so it is not known whether Windows moves the GPU to this package at the restart"
    }
    if (-not $Bound -or -not $Bound.ours) {
        $boundInf = [string](Get-BoundProp $Bound 'inf')
        $boundSvc = [string](Get-BoundProp $Bound 'service')
        $boundProvider = ([string](Get-BoundProp $Bound 'driver_provider')).Trim()
        $providerNote = if ($boundProvider) { ", provider '$boundProvider'" } else { '' }
        if (-not $Bound) {
            return Out $true 'ok' "the GPU uses no driver service, not a non-inbox OEM package: this package (DriverVer $($staged.date),$($staged.quad)) becomes its driver at the restart"
        }
        if ($boundInf -notmatch '\Aoem[0-9]+\.inf\z') {
            # Fail closed if a competing non-inbox service is bound but its published INF name could not be read.
            if (-not $boundInf -and $boundSvc -and ($boundSvc -notin @('BasicDisplay', 'vgapnp'))) {
                return Out $false 'third-party-unreadable' ("the GPU uses third-party display service '$boundSvc'$providerNote, but its published INF name could not be read, so it is not known whether Windows moves the GPU to this package at the restart. Remove the competing driver via Device Manager > Uninstall device with `"Attempt to remove the driver for this device`", restart the PC, and run setup again.")
            }
            return Out $true 'ok' "the GPU uses $(if ($boundSvc) { "the service '$boundSvc'" } else { 'no driver service' }), not a non-inbox OEM package: this package (DriverVer $($staged.date),$($staged.quad)) becomes its driver at the restart"
        }
        $svcLabel = if ($boundSvc) { $boundSvc } else { 'unknown service' }
        $thirdPartyRemedy = "Remove the competing driver package from the Driver Store (`"pnputil /delete-driver $boundInf /uninstall /force`" in an elevated terminal, or Device Manager > Uninstall device with `"Attempt to remove the driver for this device`"), restart the PC, and run setup again."
        $boundRank = ConvertTo-UInt32Rank (Get-BoundProp $Bound 'driver_rank')
        $boundDate = ConvertTo-OsDriverDate (Get-BoundProp $Bound 'driver_date')
        $boundVer = ConvertTo-OsDriverVersion (Get-BoundProp $Bound 'driver_version')
        $hwIds = @(Get-BoundProp $Bound 'hardware_ids')
        $compatIds = @(Get-BoundProp $Bound 'compatible_ids')
        $stagedRank = Get-ExpectedStagedDriverRank -StagedInfText $StagedInfText -DeviceHardwareIds $hwIds -DeviceCompatibleIds $compatIds
        if ($null -eq $boundRank -or $null -eq $stagedRank -or $null -eq $boundDate -or $null -eq $boundVer) {
            return Out $false 'third-party-unreadable' ("the GPU uses third-party OEM driver '$svcLabel' ($boundInf$providerNote), but its Windows PnP DriverRank, date, version, or device IDs could not be read, so it is not known whether Windows moves the GPU to this package at the restart. $thirdPartyRemedy")
        }
        $boundDateStr = $boundDate.ToString('MM/dd/yyyy', [Globalization.CultureInfo]::InvariantCulture)
        $boundVerStr = $boundVer.ToString()
        $boundRankHex = '0x{0:X8}' -f $boundRank
        $stagedRankHex = '0x{0:X8}' -f $stagedRank
        if ($boundRank -lt $stagedRank) {
            return Out $false 'third-party-blocks' ("the GPU uses third-party OEM driver '$svcLabel' ($boundInf$providerNote, DriverRank $boundRankHex, DriverVer $boundDateStr,$boundVerStr), which outranks this package (expected DriverRank $stagedRankHex, DriverVer $($staged.date),$($staged.quad)). Windows would keep the existing driver at the restart. $thirdPartyRemedy")
        }
        if ($boundRank -gt $stagedRank) {
            return Out $true 'ok' ("this package (expected DriverRank $stagedRankHex, DriverVer $($staged.date),$($staged.quad)) outranks the bound third-party OEM driver '$svcLabel' ($boundInf$providerNote, DriverRank $boundRankHex, DriverVer $boundDateStr,$boundVerStr): Windows moves the GPU to this package at the restart")
        }
        $sd = ConvertTo-DriverDate $staged.date
        $sq = ConvertTo-DriverQuad $staged.quad
        $above = ($sd -gt $boundDate) -or ($sd -eq $boundDate -and $sq -gt $boundVer)
        if ($above) {
            return Out $true 'ok' ("this package (DriverRank $stagedRankHex, DriverVer $($staged.date),$($staged.quad)) ranks above the bound third-party OEM driver '$svcLabel' ($boundInf$providerNote, DriverVer $boundDateStr,$boundVerStr): Windows moves the GPU to this package at the restart")
        }
        return Out $false 'third-party-blocks' ("the GPU uses third-party OEM driver '$svcLabel' ($boundInf$providerNote, DriverRank $boundRankHex, DriverVer $boundDateStr,$boundVerStr), and this package (DriverVer $($staged.date),$($staged.quad)) does not rank above it. Windows would keep the existing driver at the restart. $thirdPartyRemedy")
    }
    $remedy = 'Uninstall the driver (uninstall.cmd), restart, and install this package again.'
    if (-not $Bound.inf -or -not $Bound.inf_sha256 -or $null -eq $Bound.inf_text) {
        return Out $false 'unreadable' "the GPU uses a package of ours, but its INF $(if ($Bound.inf) { "($($Bound.inf)) " })cannot be read, so it is not known whether Windows moves the GPU to this package at the restart. $remedy"
    }
    if (([string]$Bound.inf_sha256).ToUpperInvariant() -eq $StagedInfSha.ToUpperInvariant()) {
        return Out $true 'ok' "the GPU uses this package already ($($Bound.inf), DriverVer $($staged.date),$($staged.quad))"
    }
    try { $installed = Get-InfDriverIdentity ([string]$Bound.inf_text) } catch { return Out $false 'unreadable' "the INF of the installed package $($Bound.inf): $($_.Exception.Message). $remedy" }
    $sd = ConvertTo-DriverDate $staged.date; $bd = ConvertTo-DriverDate $installed.date
    $above = ($sd -gt $bd) -or ($sd -eq $bd -and (ConvertTo-DriverQuad $staged.quad) -gt (ConvertTo-DriverQuad $installed.quad))
    if ($above) { return Out $true 'ok' "this package (DriverVer $($staged.date),$($staged.quad)) ranks above the installed $($Bound.inf) ($($installed.date),$($installed.quad))" }
    return Out $false 'not-above' ("the GPU uses $($Bound.inf) with DriverVer $($installed.date),$($installed.quad), and this package has DriverVer $($staged.date),$($staged.quad), " +
        'which does not rank above it. Windows would keep the GPU on the installed package at the restart, and that driver would not start ' +
        "with the settings that this install hands over (BD-227). $remedy")
}

# The driver package that the GPU uses now, for Get-DriverSetRankDecision: whose it is (driver-owner.ps1), the device's
# service, published INF (oem<n>.inf), our own INF SHA256/text when ours == true, and OS-resolved PnP
# rank/date/version/IDs when another non-inbox OEM INF is bound, also one that uses our service name. Read only; never
# throws on missing or malformed properties.
function Read-DriverSetBinding {
    param([Parameter(Mandatory)][string]$InstanceId)
    $driver = Read-DeviceDriverOwner -InstanceId $InstanceId
    $name = $(if ($driver.published) { $driver.published } else { $null })
    $r = [ordered]@{
        owner = $driver.state; owner_detail = $driver.detail
        service = $(if ($driver.service) { $driver.service } else { $null }); ours = ($driver.state -eq 'ours'); inf = $name
        inf_sha256 = $null; inf_text = $null
        driver_rank = $null; driver_date = $null; driver_version = $null; driver_provider = $null
        hardware_ids = @(); compatible_ids = @()
    }
    if ($r.ours) {
        if ($name -match '\Aoem[0-9]+\.inf\z') {
            $path = Join-Path (Join-Path $env:windir 'INF') $name
            try {
                if (Test-Path -LiteralPath $path -PathType Leaf) {
                    $r.inf_sha256 = Get-Sha256 $path
                    $r.inf_text = [IO.File]::ReadAllText($path)
                }
            } catch { }
        }
    } elseif ($name -match '\Aoem[0-9]+\.inf\z') {
        $propMap = @{
            driver_rank = 'DEVPKEY_Device_DriverRank'
            driver_date = 'DEVPKEY_Device_DriverDate'
            driver_version = 'DEVPKEY_Device_DriverVersion'
            driver_provider = 'DEVPKEY_Device_DriverProvider'
            hardware_ids = 'DEVPKEY_Device_HardwareIds'
            compatible_ids = 'DEVPKEY_Device_CompatibleIds'
        }
        foreach ($field in $propMap.Keys) {
            try {
                $p = Get-PnpDeviceProperty -InstanceId $InstanceId -KeyName $propMap[$field] -ErrorAction Stop
                if ($p -and $null -ne $p.Data) {
                    if ($field -eq 'hardware_ids' -or $field -eq 'compatible_ids') { $r[$field] = @($p.Data) }
                    else { $r[$field] = $p.Data }
                }
            } catch { }
        }
    }
    return [pscustomobject]$r
}

function Get-DriverSetAction {
    param($Receipt, [Parameter(Mandatory)][string]$InfSha, [AllowNull()][string]$BootId)
    if (-not $BootId) { return 'unknown-boot' }
    if (-not $Receipt -or [string]$Receipt.inf_sha256 -ne $InfSha) { return 'stage' }
    if ([string]$Receipt.method -ne 'di-install-as-set' -or -not $Receipt.boot_id -or
        $Receipt.staged -isnot [bool] -or -not $Receipt.staged) { return 'invalid-receipt' }
    if ([string]$Receipt.boot_id -eq $BootId) { return 'restart' }
    return 'verify-binding'
}
