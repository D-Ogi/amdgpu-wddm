# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The compatibility record of a release package (GUI plan C7, B10): compatibility.json at the package root, written by
# build-release.ps1 and listed in manifest.json like every other file. It states what a later engine needs to know
# before it may install this package over a newer one (a rollback, G-RB from Ph 3): the engine contract and the
# result version the package's installer speaks, the no-live-rebind method (BD-060, BD-152), the firmware set with
# its hashes, the settings table and the KMD it carries. A version
# number, a common signer or an earlier rollback on the lab admit nothing; only a record that verifies does.
# Windows PowerShell 5.1 syntax only (the installer dot-sources it); build-release.ps1 (PowerShell 7) uses it too.

$script:CompatibilitySchema = 'amdgpu-wddm.compatibility/1'
$script:CompatibilityFile = 'compatibility.json'
$script:SettingsTableSchema = 1          # registry-defaults.json "schema" that this engine reads
. (Join-Path $PSScriptRoot 'deferred-driver.ps1')

# The record for a package folder whose INF, installer and payload are final (manifest.json not needed yet).
function New-CompatibilityRecord {
    param([Parameter(Mandatory)][string]$PackageRoot, [Parameter(Mandatory)][string]$Version, [Parameter(Mandatory)]$Firmware,
        [Parameter(Mandatory)][string]$KmdBuild, [Parameter(Mandatory)][string]$KmdAbi, [Parameter(Mandatory)][string]$DriverVer,
        $VersionIdentity)
    $infRel = 'payload/kmd/bc250kmd.inf'
    $inf = Join-Path $PackageRoot ($infRel -replace '/', '\')
    $lines = [IO.File]::ReadAllLines($inf)
    $kmdDir = Join-Path $PackageRoot 'payload\kmd'
    $allInfs = @(Get-ChildItem -LiteralPath $kmdDir -File -Filter '*.inf' -ErrorAction SilentlyContinue | Sort-Object Name | ForEach-Object {
        $rel = "payload/kmd/$($_.Name)"
        [ordered]@{
            inf = $rel
            inf_sha256 = (Get-Sha256 $_.FullName)
            install_sections = [string[]](Get-InfInstallSections ([IO.File]::ReadAllLines($_.FullName)))
        }
    })
    $tableRel = 'installer/registry-defaults.json'
    $table = Join-Path $PackageRoot ($tableRel -replace '/', '\')
    $tbl = Get-Content -LiteralPath $table -Raw | ConvertFrom-Json
    $setup = Get-PackageSetupExe $PackageRoot
    $fwRecord = [ordered]@{ commit = [string]$Firmware.commit; install_dir = [string]$Firmware.install_dir
        files = @(@($Firmware.files) | ForEach-Object { [ordered]@{ name = [string]$_.name; sha256 = ([string]$_.sha256).ToUpperInvariant() } }) }
    if (Test-DriverStoreFirmware $Firmware) {
        $fwRecord.delivery = 'driver-store-v1'
        $fwRecord.files = @($Firmware.files | ForEach-Object { [ordered]@{ name = [string]$_.name; sha256 = ([string]$_.sha256).ToUpperInvariant(); size = [long]$_.size } })
        $fwFamilies = Get-FirmwareProp $Firmware 'families'
        if ($null -ne $fwFamilies) {
            $famRec = [ordered]@{}
            foreach ($fid in (Get-FirmwareFamilyKeys $fwFamilies)) {
                $fe = Get-FirmwareProp $fwFamilies $fid
                $famRec[$fid] = [ordered]@{
                    inf   = [string](Get-FirmwareProp $fe 'inf')
                    cat   = [string](Get-FirmwareProp $fe 'cat')
                    files = @(@(Get-FirmwareProp $fe 'files') | ForEach-Object {
                        [ordered]@{ name = [string]$_.name; sha256 = ([string]$_.sha256).ToUpperInvariant(); size = [long]$_.size }
                    })
                }
            }
            $fwRecord.families = $famRec
        }
    }
    return [ordered]@{
        schema = $script:CompatibilitySchema
        version = $Version
        version_identity = $VersionIdentity
        engine = [ordered]@{ contract = $script:EngineContract; result_schema = $script:ResultSchema; event_schema = $script:EventSchema
            witness_schema = $script:WitnessSchema }
        # Older readers require reboot_directive=true and therefore refuse this new method safely.
        no_live_rebind = [ordered]@{ inf = $infRel; inf_sha256 = (Get-Sha256 $inf); infs = @($allInfs); reboot_directive = $false
            method = 'di-install-as-set'; flags = 0x40; helper_sha256 = (Get-Sha256 (Join-Path $PackageRoot 'installer\deferred-driver.ps1'))
            install_sections = [string[]](Get-InfInstallSections $lines) }
        firmware = $fwRecord
        settings = [ordered]@{ table = $tableRel; table_schema = $tbl.schema; table_sha256 = (Get-Sha256 $table)
            groups = @($tbl.defaults.PSObject.Properties | ForEach-Object { $_.Name }) }
        kmd = [ordered]@{ build = $KmdBuild; abi = $KmdAbi; driver_ver = $DriverVer; sys_sha256 = (Get-Sha256 (Join-Path $PackageRoot 'payload\kmd\bc250kmd.sys')) }
        # The setup window's file name, not a path: the unpacked release keeps it in the top folder beside files\,
        # the kept repair set keeps its copy in the package root itself (common.ps1, Get-PackageSetupExe).
        continuation = [ordered]@{ closure = $true; setup_exe = $(if ($setup) { $script:SetupExeName } else { $null }) }
    }
}

# Does a package's record verify against the package itself and against what this engine speaks? Returns ok and the
# reason ids (compat.*) with a technical detail for the log. -FirmwareDir: also require the complete firmware set there
# (a kept repair set or a prepared folder). Package integrity (manifest.json) is checked first: the record is one of
# its files.
function Test-CompatibilityRecord {
    param([Parameter(Mandatory)][string]$PackageRoot, [string]$FirmwareDir, $CheckedManifest, [string]$FamilyId = '')
    $reasons = New-Object System.Collections.ArrayList
    $details = New-Object System.Collections.ArrayList
    function Add-Reason([string]$Id, [string]$Detail) { [void]$reasons.Add($Id); [void]$details.Add("${Id}: $Detail") }
    # -CheckedManifest: the caller has just checked the package's integrity (install.ps1's preflight) and passes the manifest.
    $m = $CheckedManifest
    if (-not $m) {
        $integrity = Test-PackageManifest -PackageRoot $PackageRoot
        if (-not $integrity.ok) { Add-Reason 'compat.package-damaged' $integrity.detail; return [pscustomobject]@{ ok = $false; reasons = @($reasons); detail = ($details -join ' | '); record = $null } }
        $m = $integrity.manifest
    }
    $p = Join-Path $PackageRoot $script:CompatibilityFile
    $listed = @($m.files | Where-Object { $_.path -eq $script:CompatibilityFile }).Count -eq 1
    $rec = $null
    if (-not (Test-Path -LiteralPath $p) -or -not $listed) { Add-Reason 'compat.missing' "no $($script:CompatibilityFile) listed in manifest.json (a package built before the record existed)" }
    else {
        # A content hash says only that the file is the one built; the record must still be one JSON object of the
        # supported schema. JSON null, a number, a string, an array or an empty file is no record (the text is checked
        # first: Windows PowerShell unrolls a one-element array into its element).
        $raw = [IO.File]::ReadAllText($p).Trim().TrimStart([char]0xFEFF)
        if ($raw -notmatch '^\{') { Add-Reason 'compat.unknown-schema' "not a JSON object: $(if ($raw.Length -gt 40) { $raw.Substring(0, 40) + '...' } elseif ($raw) { $raw } else { 'empty' })" }
        else {
            try { $rec = ConvertFrom-Json -InputObject $raw } catch { Add-Reason 'compat.unreadable' $_.Exception.Message }
            if ($null -ne $rec -and -not ($rec -is [pscustomobject])) { Add-Reason 'compat.unknown-schema' 'not a JSON object'; $rec = $null }
        }
    }
    if ($rec -and $rec.schema -ne $script:CompatibilitySchema) { Add-Reason 'compat.unknown-schema' "schema $($rec.schema)"; $rec = $null }
    if ($rec) {
        if ([string]$rec.version -ne [string]$m.version) { Add-Reason 'compat.other-package' "record of $($rec.version) in package $($m.version)" }
        if ([string]$rec.engine.contract -ne $script:EngineContract -or [string]$rec.engine.result_schema -ne $script:ResultSchema) { Add-Reason 'compat.engine' "engine $($rec.engine.contract), result $($rec.engine.result_schema); this engine speaks $($script:EngineContract), $($script:ResultSchema)" }
        $infEntries = @()
        if ($rec.no_live_rebind.PSObject.Properties['infs'] -and @($rec.no_live_rebind.infs).Count) {
            $infEntries = @($rec.no_live_rebind.infs)
        } else {
            $infEntries = @([pscustomobject]@{ inf = 'payload/kmd/bc250kmd.inf'; inf_sha256 = [string]$rec.no_live_rebind.inf_sha256 })
        }
        $inf = Join-Path $PackageRoot 'payload\kmd\bc250kmd.inf'
        $infOk = Test-Path -LiteralPath $inf
        $method = [string]$rec.no_live_rebind.method
        if ($method -eq 'di-install-as-set') {
            $helper = Join-Path $PackageRoot 'installer\deferred-driver.ps1'
            $helperOk = (Test-Path -LiteralPath $helper) -and
                ((Get-Sha256 $helper) -eq [string]$rec.no_live_rebind.helper_sha256) -and
                (@($m.files | Where-Object { $_.path -eq 'installer/deferred-driver.ps1' }).Count -eq 1)
            foreach ($ie in $infEntries) {
                $ip = Join-Path $PackageRoot (([string]$ie.inf) -replace '/', '\')
                $infOk = $infOk -and (Test-Path -LiteralPath $ip) -and -not (Test-InfHasReboot ([IO.File]::ReadAllLines($ip)))
            }
            if (-not $infOk -or -not $helperOk -or $rec.no_live_rebind.flags -ne 0x40 -or
                $rec.no_live_rebind.reboot_directive -ne $false) {
                Add-Reason 'compat.live-rebind' 'INSTALL_AS_SET contract, helper or display INF differs from the record (BD-152)'
            }
        } elseif (-not $method) {
            # Read old rollback records only. New builds never add this invalid display-class directive.
            $infOk = $infOk -and (Test-InfDefersDeviceRestart ([IO.File]::ReadAllLines($inf)))
            if (-not $rec.no_live_rebind.reboot_directive -or -not $infOk) {
                Add-Reason 'compat.live-rebind' 'legacy package lacks its recorded deferred binding method (BD-060)'
            }
        } else { Add-Reason 'compat.live-rebind' "unsupported deferred binding method: $method" }
        foreach ($ie in $infEntries) {
            $ip = Join-Path $PackageRoot (([string]$ie.inf) -replace '/', '\')
            if ((Test-Path -LiteralPath $ip) -and (Get-Sha256 $ip) -ne [string]$ie.inf_sha256) {
                Add-Reason 'compat.live-rebind' "the INF $($ie.inf) is not the one the record describes"
            }
        }
        if ((Test-Path -LiteralPath $inf) -and (Get-Sha256 $inf) -ne [string]$rec.no_live_rebind.inf_sha256) {
            Add-Reason 'compat.live-rebind' 'the INF is not the one the record describes'
        }
        $want = @(@($m.firmware.files) | ForEach-Object { "$($_.name)=$(([string]$_.sha256).ToUpperInvariant())" } | Sort-Object)
        $have = @(@($rec.firmware.files) | ForEach-Object { "$($_.name)=$(([string]$_.sha256).ToUpperInvariant())" } | Sort-Object)
        if (-not $want.Count -or (($want -join ';') -ne ($have -join ';'))) { Add-Reason 'compat.firmware' 'the firmware set of the record differs from manifest.json' }
        try {
            $storeFirmware = Test-DriverStoreFirmware $m.firmware
            if ((Test-DriverStoreFirmware $rec.firmware) -ne $storeFirmware) { throw 'firmware delivery differs from manifest' }
            if ($storeFirmware) {
                if ($rec.firmware.commit -cne $m.firmware.commit) { throw 'firmware revision differs from manifest' }
                foreach ($f in $m.firmware.files) {
                    $recordFile = @($rec.firmware.files | Where-Object { $_.name -ceq $f.name })[0]
                    if ($recordFile.size -ne $f.size) { throw 'firmware size differs from manifest' }
                }
                $mHasFam = Test-FirmwareProp $m.firmware 'families'
                $rHasFam = Test-FirmwareProp $rec.firmware 'families'
                if ($mHasFam -ne $rHasFam) { throw 'firmware families map presence differs from manifest' }
                if ($mHasFam) {
                    $mFamMap = Get-FirmwareProp $m.firmware 'families'
                    $rFamMap = Get-FirmwareProp $rec.firmware 'families'
                    $mKeys = @(Get-FirmwareFamilyKeys $mFamMap | Sort-Object)
                    $rKeys = @(Get-FirmwareFamilyKeys $rFamMap | Sort-Object)
                    if (($mKeys -join ';') -cne ($rKeys -join ';')) { throw 'firmware families keys differ from manifest' }
                    foreach ($fid in $mKeys) {
                        $mf = Get-FirmwareProp $mFamMap $fid
                        $rf = Get-FirmwareProp $rFamMap $fid
                        if ([string](Get-FirmwareProp $mf 'inf') -cne [string](Get-FirmwareProp $rf 'inf')) { throw "firmware family '$fid' INF differs from manifest" }
                        if ([string](Get-FirmwareProp $mf 'cat') -cne [string](Get-FirmwareProp $rf 'cat')) { throw "firmware family '$fid' CAT differs from manifest" }
                        $mFamFiles = @(@(Get-FirmwareProp $mf 'files') | ForEach-Object { "$($_.name)=$(([string]$_.sha256).ToUpperInvariant())=$([long]$_.size)" } | Sort-Object)
                        $rFamFiles = @(@(Get-FirmwareProp $rf 'files') | ForEach-Object { "$($_.name)=$(([string]$_.sha256).ToUpperInvariant())=$([long]$_.size)" } | Sort-Object)
                        if (-not $mFamFiles.Count -or (($mFamFiles -join ';') -cne ($rFamFiles -join ';'))) { throw "firmware family '$fid' file set differs from manifest" }
                    }
                }
            }
        } catch { Add-Reason 'compat.firmware' $_.Exception.Message }
        if ($FirmwareDir) {
            if ($FamilyId) {
                try {
                    $targetFw = Get-FamilyFirmware -Firmware $m.firmware -FamilyId $FamilyId
                    $bad = Test-FirmwareFolder $targetFw $FirmwareDir
                } catch {
                    $bad = @($_.Exception.Message)
                }
            } else {
                $bad = Test-FirmwareFolder $m.firmware $FirmwareDir
                if ($bad.Count -and (Test-FirmwareProp $m.firmware 'families')) {
                    $anyFamilyOk = $false
                    foreach ($fid in (Get-FirmwareFamilyKeys (Get-FirmwareProp $m.firmware 'families'))) {
                        if ((Test-FirmwareFolder (Get-FamilyFirmware -Firmware $m.firmware -FamilyId $fid) $FirmwareDir).Count -eq 0) {
                            $anyFamilyOk = $true; break
                        }
                    }
                    if ($anyFamilyOk) { $bad = @() }
                }
            }
            if ($bad.Count) { Add-Reason 'compat.firmware-incomplete' "${FirmwareDir}: $($bad -join '; ')" }
        }
        if ([string]$rec.settings.table_schema -ne [string]$script:SettingsTableSchema) { Add-Reason 'compat.settings' "settings table schema $($rec.settings.table_schema), this engine reads $($script:SettingsTableSchema)" }
        $kmd = @($m.components | Where-Object { $_ -and $_.package_path -eq 'payload/kmd/bc250kmd.sys' }) | Select-Object -First 1
        if (-not $kmd -or ([string]$kmd.sha256).ToUpperInvariant() -ne ([string]$rec.kmd.sys_sha256).ToUpperInvariant()) { Add-Reason 'compat.kmd' 'the KMD image differs from the record' }
        if ($null -ne $m.PSObject.Properties['version_identity']) {
            try {
                [void](Test-PackageVersionIdentity $m ([IO.File]::ReadAllText($inf)) ([string]$kmd.sha256))
                $v = $rec.version_identity
                if (-not $v -or $v.schema -ne 1 -or $v.release -cne $m.version_identity.release -or
                    $v.product_quad -cne $m.version_identity.product_quad -or
                    $v.inf.date -cne $m.version_identity.inf.date -or $v.inf.quad -cne $m.version_identity.inf.quad -or
                    $v.kmd.build -cne $m.kmd_build -or $v.kmd.abi -cne $m.kmd_abi -or $v.kmd.sha256 -ine $kmd.sha256 -or
                    $rec.kmd.driver_ver -cne $v.inf.quad) { throw 'compatibility version identity differs from manifest' }
            } catch { Add-Reason 'compat.kmd' $_.Exception.Message }
        }
    }
    return [pscustomobject]@{ ok = ($reasons.Count -eq 0); reasons = @($reasons); detail = ($details -join ' | '); record = $rec }
}
