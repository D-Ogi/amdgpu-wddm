# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# EFI stage management for the BC-250 installer (docs/design/efi-stage-management.md).
# Windows PowerShell 5.1 syntax only; pure ASCII.
#
# Manages Layer 1 (bc250-stage.efi, db.esl, dbx.esl, bc250-stage.json on the ESP, preserving \EFI\BC250\tpm),
# Layer 2 (one-time firmware boot entry promoted only after a confirmed TPM servicer witness), and Layer 3
# (P6 Secure Boot key enrollment in strict order db -> KEK -> PK). Zero interactive prompts: firmware writes
# require explicit opt-in switches (-EnableEfiStageBoot, -EnrollSecureBootKeys, -RemoveEfiTpmState).

function Initialize-EfiStage {
    if (-not ('AmdgpuWddm.EfiStage' -as [type])) {
        Add-Type -Path (Join-Path $PSScriptRoot 'EfiStage.cs')
    }
}

# Discovers FAT32 GPT ESP and MBR boot partition candidates via Windows storage cmdlets without relying on drive
# letters. Accepts an injectable -Probe scriptblock for offline host tests.
function Get-EfiEspCandidates {
    param([scriptblock]$Probe = $null)
    Initialize-EfiStage
    if ($null -ne $Probe) {
        return @(& $Probe)
    }
    $list = New-Object 'System.Collections.Generic.List[AmdgpuWddm.EspCandidate]'
    try {
        $disks = @(Get-Disk -ErrorAction Stop)
    } catch {
        return @()
    }
    $osBootDiskNum = -1
    try {
        $sysLetter = ([string]$env:SystemDrive).TrimEnd(':')
        if ($sysLetter -and $sysLetter.Length -eq 1) {
            $sysPart = Get-Partition -DriveLetter $sysLetter -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($sysPart -and $null -ne $sysPart.DiskNumber) { $osBootDiskNum = [int]$sysPart.DiskNumber }
        }
    } catch {}
    foreach ($disk in $disks) {
        $style = [string]$disk.PartitionStyle
        $sectorSize = [uint32]$disk.LogicalSectorSize
        if ($sectorSize -eq 0) { $sectorSize = [uint32]512 }
        $bus = [string]$disk.BusType
        $diskNum = [int]$disk.Number
        $friendlyName = [string]$disk.FriendlyName
        $diskSize = [uint64]$disk.Size
        $isSystem = [bool]$disk.IsSystem
        $isBoot = [bool]$disk.IsBoot
        $isOsBootDisk = $(if ($osBootDiskNum -ge 0) { $diskNum -eq $osBootDiskNum } else { $isBoot })
        $parts = @(Get-Partition -DiskNumber $disk.Number -ErrorAction SilentlyContinue)
        foreach ($part in $parts) {
            $vol = Get-Volume -Partition $part -ErrorAction SilentlyContinue | Select-Object -First 1
            if (-not $vol) { continue }
            $fs = [string]$vol.FileSystem
            if ($fs -ine 'FAT32') { continue }
            $root = [string]$vol.UniqueId
            if (-not $root) { continue }
            $id = $null
            $gptType = [Guid]::Empty
            $mbrType = [byte]0
            if ($style -ieq 'GPT') {
                $guidText = [string]$part.Guid
                $parsed = [Guid]::Empty
                if (-not [Guid]::TryParse($guidText, [ref]$parsed)) { continue }
                $typeText = [string]$part.GptType
                [void][Guid]::TryParse($typeText, [ref]$gptType)
                $id = [AmdgpuWddm.EfiVolumeIdentity]::FromGpt($parsed)
            } elseif ($style -ieq 'MBR') {
                $mbrType = [byte]$part.MbrType
                $sig = [BitConverter]::ToUInt32([BitConverter]::GetBytes([int64]$disk.Signature), 0)
                $offset = [uint64]$part.Offset
                $pnum = [uint32]$part.PartitionNumber
                try {
                    $id = [AmdgpuWddm.EfiVolumeIdentity]::FromMbrByteOffset($sig, $offset, $sectorSize, $pnum)
                } catch { continue }
            } else { continue }
            $c = New-Object AmdgpuWddm.EspCandidate
            $c.VolumeRoot = $root
            $c.Identity = $id
            $c.PartitionStyle = $style.ToUpperInvariant()
            $c.PartitionTypeGuid = $gptType
            $c.MbrPartitionType = $mbrType
            $c.FileSystem = $fs
            $c.BusType = $bus
            $c.DiskNumber = $diskNum
            $c.FriendlyName = $friendlyName
            $c.DiskSizeBytes = $diskSize
            $c.IsSystem = $isSystem
            $c.IsBoot = $isBoot
            $c.IsOsBootDisk = $isOsBootDisk
            $c.HasWindowsBootManager = Test-Path -LiteralPath ([AmdgpuWddm.EfiStage]::CombineEspPath($root, 'EFI\Microsoft\Boot\bootmgfw.efi')) -PathType Leaf
            $c.HasStage = Test-Path -LiteralPath ([AmdgpuWddm.EfiStage]::CombineEspPath($root, 'EFI\BC250\bc250-stage.efi')) -PathType Leaf
            [void]$list.Add($c)
        }
    }
    return @($list.ToArray())
}

function New-LiveEfiBcdRunner {
    Initialize-EfiStage
    $fn = [Func[string, AmdgpuWddm.EfiBcdRun]]{
        param([string]$arguments)
        $parts = @()
        # Split arguments respecting double quotes so quoted descriptions and loadoptions pass cleanly.
        $matches = [regex]::Matches($arguments, '"([^"]*)"|(\S+)')
        foreach ($m in $matches) {
            if ($m.Groups[1].Success) { $parts += $m.Groups[1].Value }
            else { $parts += $m.Groups[2].Value }
        }
        $quoted = @(foreach ($a in $parts) {
            if ($a -eq '' -or $a -match '[^A-Za-z0-9_.:\\/=,+-]') { '"' + ($a -replace '(\\+)$', '$1$1') + '"' } else { $a }
        })
        $exe = Join-Path $env:SystemRoot 'System32\bcdedit.exe'
        $psi = New-Object Diagnostics.ProcessStartInfo
        $psi.FileName = $exe
        $psi.Arguments = ($quoted -join ' ')
        $psi.UseShellExecute = $false
        $psi.CreateNoWindow = $true
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true
        $out = New-Object AmdgpuWddm.EfiBcdRun
        $p = New-Object Diagnostics.Process
        $p.StartInfo = $psi
        try {
            [void]$p.Start()
            # Read both streams asynchronously in exact stream order (avoids Register-ObjectEvent line reordering in PS 5.1).
            $stdoutTask = $p.StandardOutput.ReadToEndAsync()
            $stderrTask = $p.StandardError.ReadToEndAsync()
            if (-not $p.WaitForExit(60000)) {
                try { $p.Kill() } catch {}
                $out.ExitCode = -1
                $out.Output = 'bcdedit timed out after 60 s'
            } else {
                [void]$stdoutTask.Wait(5000)
                [void]$stderrTask.Wait(5000)
                $so = if ($stdoutTask.IsCompleted) { $stdoutTask.Result } else { '' }
                $se = if ($stderrTask.IsCompleted) { $stderrTask.Result } else { '' }
                $out.ExitCode = [int]$p.ExitCode
                $out.Output = if ($se) { $so + "`n" + $se } else { $so }
            }
        } finally {
            $p.Dispose()
        }
        return $out
    }
    return (New-Object AmdgpuWddm.DelegateBcdRunner $fn)
}

# The stage signature verifier: Get-AuthenticodeSignature reads the signature, and AmdgpuWddm.FirmwareDbSignatureVerifier
# checks the signer certificate against UEFI db through the firmware provider that it keeps. The script block runs
# when C# calls it, after this function has returned, so it uses only its parameter and its own variables (a variable
# of this function is not visible then; the delegate-scope gate, tools\quality\check-delegate-scope.ps1, checks it).
function New-LiveStageSignatureVerifier {
    param($FirmwareProvider = $null)
    Initialize-EfiStage
    $firmwareVariables = $FirmwareProvider
    if ($null -eq $firmwareVariables) { $firmwareVariables = New-Object AmdgpuWddm.NativeFirmwareVariableProvider }
    $readSignature = [Func[string, AmdgpuWddm.StageAuthenticodeReading]]{
        param([string]$stageFilePath)
        $reading = New-Object AmdgpuWddm.StageAuthenticodeReading
        try {
            $sig = Get-AuthenticodeSignature -LiteralPath $stageFilePath -ErrorAction Stop
        } catch {
            $reading.Detail = "Get-AuthenticodeSignature failed: $($_.Exception.Message)"
            return $reading
        }
        if ($null -eq $sig -or $null -eq $sig.SignerCertificate) {
            $reading.Detail = 'stage image has no Authenticode signature'
            return $reading
        }
        $reading.SignerCertificateDer = $sig.SignerCertificate.RawData
        $reading.Signed = ($sig.Status -ne [System.Management.Automation.SignatureStatus]::NotSigned -and
                           $sig.Status -ne [System.Management.Automation.SignatureStatus]::HashMismatch)
        if (-not $reading.Signed) { $reading.Detail = "Authenticode status $($sig.Status)" }
        return $reading
    }
    return (New-Object AmdgpuWddm.FirmwareDbSignatureVerifier $readSignature, $firmwareVariables)
}

function New-LiveSecureBootKeyWriter {
    Initialize-EfiStage
    $fn = [Func[string, [byte[]], string]]{
        param([string]$variableName, [byte[]]$signedPayload)
        try {
            $tmp = Join-Path ([IO.Path]::GetTempPath()) ("bc250-sb-$variableName-" + [Guid]::NewGuid().ToString('N') + '.auth')
            try {
                [IO.File]::WriteAllBytes($tmp, $signedPayload)
                Set-SecureBootUEFI -Name $variableName -ContentFilePath $tmp -ErrorAction Stop | Out-Null
            } finally {
                Remove-Item -LiteralPath $tmp -Force -ErrorAction SilentlyContinue
            }
            return ''
        } catch {
            return $_.Exception.Message
        }
    }
    return (New-Object AmdgpuWddm.DelegateKeyWriter $fn)
}

function New-LiveEfiBitLockerSuspender {
    Initialize-EfiStage
    $readFn = [Func[string]]{
        if (Get-Command Get-BitLockerState -ErrorAction SilentlyContinue) { return [string](Get-BitLockerState) }
        return 'unknown'
    }
    $suspendFn = [Func[int, string]]{
        param([int]$reboots)
        try {
            Suspend-BitLocker -MountPoint $env:SystemDrive -RebootCount $reboots -ErrorAction Stop | Out-Null
            return ''
        } catch {
            return $_.Exception.Message
        }
    }
    return (New-Object AmdgpuWddm.DelegateBitLockerSuspender $readFn, $suspendFn)
}

# Builds EfiStageOptions from installer switches.
function New-EfiStageOptions {
    param(
        [bool]$CoreUnlock = $true,
        [bool]$Acpi = $true,
        [bool]$PreOsTpm = $true,
        [bool]$Iommu = $true,
        [string]$SbMode = 'audit',
        [string]$SbWindows = '0',
        [string]$ResetMethod = 'warm',
        [string]$LogMode = '1'
    )
    Initialize-EfiStage
    $o = New-Object AmdgpuWddm.EfiStageOptions
    $o.CoreUnlock = $CoreUnlock
    $o.Acpi = $Acpi
    $o.PreOsTpm = $PreOsTpm
    $o.Iommu = $Iommu
    if ($SbMode) { $o.SbMode = $SbMode }
    if ($SbWindows) { $o.SbWindows = $SbWindows }
    if ($ResetMethod) { $o.ResetMethod = $ResetMethod }
    if ($LogMode) { $o.LogMode = $LogMode }
    return $o
}

# Locates and validates the EFI stage payload in a package folder (payload\efi\) or an explicit -EfiStageDir.
# Returns $null when the package does not ship an EFI stage and no -EfiStageDir was specified.
function Get-EfiStagePayload {
    param(
        [string]$PackageRoot = '',
        [string]$EfiStageDir = '',
        $Manifest = $null
    )
    Initialize-EfiStage
    $dir = $null
    if ($EfiStageDir) {
        if (-not (Test-Path -LiteralPath $EfiStageDir -PathType Container)) {
            throw "EFI stage directory not found: $EfiStageDir"
        }
        $dir = [IO.Path]::GetFullPath($EfiStageDir)
    } elseif ($PackageRoot) {
        $candidate = Join-Path $PackageRoot 'payload\efi'
        if (Test-Path -LiteralPath (Join-Path $candidate 'bc250-stage.efi') -PathType Leaf) {
            $dir = [IO.Path]::GetFullPath($candidate)
        }
    }
    if (-not $dir) { return $null }
    $stagePath = Join-Path $dir 'bc250-stage.efi'
    if (-not (Test-Path -LiteralPath $stagePath -PathType Leaf)) {
        throw "bc250-stage.efi not found in $dir"
    }
    $payload = New-Object AmdgpuWddm.EfiStagePayload
    $payload.Version = $(if ($Manifest -and $Manifest.PSObject.Properties['version'] -and $Manifest.version) { [string]$Manifest.version } else { 'local' })
    $payload.StageFilePath = $stagePath
    $pkPath = Join-Path $dir 'pk.esl'
    $kekPath = Join-Path $dir 'kek.esl'
    $dbPath = Join-Path $dir 'db.esl'
    $dbxPath = Join-Path $dir 'dbx.esl'
    if (Test-Path -LiteralPath $pkPath -PathType Leaf) { $payload.PkEslPath = $pkPath }
    if (Test-Path -LiteralPath $kekPath -PathType Leaf) { $payload.KekEslPath = $kekPath }
    if (Test-Path -LiteralPath $dbPath -PathType Leaf) { $payload.DbEslPath = $dbPath }
    if (Test-Path -LiteralPath $dbxPath -PathType Leaf) { $payload.DbxEslPath = $dbxPath }
    # The additional terms of the loader travel with it: they are a file of the kit, and the stage
    # write refuses a kit whose terms are missing or are not the text.
    $payload.TermsFilePath = [AmdgpuWddm.EfiStage]::TermsFileInKit($dir)
    $cipFiles = @(Get-ChildItem -LiteralPath $dir -Filter '{*}.cip' -File -ErrorAction SilentlyContinue | Sort-Object Name)
    if ($cipFiles.Count -eq 1) {
        $payload.CksPolicyPath = $cipFiles[0].FullName
        $payload.CksPolicyFileName = $cipFiles[0].Name
    }

    if ($Manifest -and $Manifest.PSObject.Properties['files'] -and $Manifest.files -and -not $EfiStageDir) {
        $manifestEntries = @(
            @{ rel = 'payload/efi/bc250-stage.efi'; prop = 'StageSha256'; present = $true },
            @{ rel = 'payload/efi/pk.esl'; prop = 'PkEslSha256'; present = [bool]$payload.PkEslPath },
            @{ rel = 'payload/efi/kek.esl'; prop = 'KekEslSha256'; present = [bool]$payload.KekEslPath },
            @{ rel = 'payload/efi/db.esl'; prop = 'DbEslSha256'; present = [bool]$payload.DbEslPath },
            @{ rel = 'payload/efi/dbx.esl'; prop = 'DbxEslSha256'; present = [bool]$payload.DbxEslPath }
        )
        if ($payload.CksPolicyFileName) {
            $manifestEntries += @{ rel = ('payload/efi/' + $payload.CksPolicyFileName); prop = 'CksPolicySha256'; present = $true }
        }
        foreach ($entry in $manifestEntries) {
            if (-not $entry.present) { continue }
            $rows = @($Manifest.files | Where-Object { ([string]$_.path).Replace('\', '/') -ceq $entry.rel })
            if ($rows.Count -eq 1 -and ([string]$rows[0].sha256) -match '^[0-9a-fA-F]{64}$') {
                $payload.($entry.prop) = ([string]$rows[0].sha256).ToUpperInvariant()
            }
        }
    }
    return $payload
}

# Loads optional P6 Secure Boot key enrollment blobs (db.auth, KEK.auth, PK.auth) from a directory.
function Get-EfiSecureBootKeyPayloads {
    param([string]$KeysDir)
    $map = New-Object 'System.Collections.Generic.Dictionary[string, byte[]]' ([StringComparer]::Ordinal)
    if (-not $KeysDir -or -not (Test-Path -LiteralPath $KeysDir -PathType Container)) { return $map }
    foreach ($name in @('db', 'KEK', 'PK')) {
        $p = Join-Path $KeysDir ($name + '.auth')
        if (Test-Path -LiteralPath $p -PathType Leaf) {
            $map[$name] = [IO.File]::ReadAllBytes($p)
        }
    }
    return $map
}

# Reads complete EFI stage status: TPM witness, ESP target, Layer 1 files, firmware/Secure Boot state, Layer 2 boot entry.
function Get-EfiStageStatus {
    param(
        $EspCandidates = $null,
        $FirmwareProvider = $null,
        $TpmWitnessProvider = $null,
        $BcdRunner = $null,
        [int]$TargetDisk = -1,
        [string]$ExpectedProjectPkSha256 = '',
        [byte[]]$ProjectKekCertDer = $null,
        [byte[]]$MicrosoftKekCertDer = $null,
        [byte[]]$StageSignerCertDer = $null
    )
    Initialize-EfiStage
    $witness = [AmdgpuWddm.EfiStage]::ReadTpmWitness($TpmWitnessProvider)
    [AmdgpuWddm.EspCandidate[]]$candList = $(if ($null -eq $EspCandidates) { @(Get-EfiEspCandidates) } else { @($EspCandidates) })
    $espRes = [AmdgpuWddm.EfiStage]::SelectTargetEsp($candList, $witness.WitnessVolume, $TargetDisk)
    $fwProv = $FirmwareProvider
    if ($null -eq $fwProv) { $fwProv = New-Object AmdgpuWddm.NativeFirmwareVariableProvider }
    $fw = [AmdgpuWddm.EfiStage]::InspectFirmware($fwProv, $ExpectedProjectPkSha256, $ProjectKekCertDer, $MicrosoftKekCertDer, $StageSignerCertDer)
    $files = $null
    if ($espRes.Ok -and $espRes.Selected) {
        $files = [AmdgpuWddm.EfiStage]::InspectEspFiles($espRes.Selected.VolumeRoot)
    }
    $boot = $null
    if ($espRes.Ok -and $espRes.MediaRoute -ne 'mbr-usb') {
        $bcd = $BcdRunner
        if ($null -eq $bcd) { $bcd = New-LiveEfiBcdRunner }
        $boot = [AmdgpuWddm.EfiStage]::ReadFirmwareBootState($bcd)
    }
    return [pscustomobject]@{
        witness = $witness
        esp = $espRes
        firmware = $fw
        files = $files
        boot = $boot
    }
}

# Orchestrates Layer 1 (files), optional Layer 3 (keys, with consent), and optional Layer 2 (boot entry, with consent).
function Invoke-EfiStageInstall {
    param(
        [Parameter(Mandatory)]$Payload,
        $Options = $null,
        [bool]$EnableBootEntry = $false,
        [bool]$PromoteBootEntry = $false,
        [bool]$EnableMbrUsbFallback = $false,
        [bool]$InstallCksPolicy = $false,
        [bool]$EnrollKeys = $false,
        [int]$TargetDisk = -1,
        [string]$BitLockerMode = '',
        [bool]$DryRun = $false,
        $EspCandidates = $null,
        $FirmwareProvider = $null,
        $TpmWitnessProvider = $null,
        $SignatureVerifier = $null,
        $BcdRunner = $null,
        $BitLockerSuspender = $null,
        $KeyWriter = $null,
        [System.Collections.Generic.IDictionary[string, byte[]]]$KeyPayloads = $null,
        [string]$ExpectedProjectPkSha256 = '',
        [byte[]]$ProjectKekCertDer = $null,
        [byte[]]$MicrosoftKekCertDer = $null,
        [byte[]]$StageSignerCertDer = $null
    )
    Initialize-EfiStage
    if ($null -eq $Options) { $Options = New-EfiStageOptions }
    $effectiveDryRun = [bool]($DryRun -or $script:DryRunMode)

    $status = Get-EfiStageStatus -EspCandidates $EspCandidates -FirmwareProvider $FirmwareProvider `
        -TpmWitnessProvider $TpmWitnessProvider -BcdRunner $BcdRunner -TargetDisk $TargetDisk `
        -ExpectedProjectPkSha256 $ExpectedProjectPkSha256 -ProjectKekCertDer $ProjectKekCertDer `
        -MicrosoftKekCertDer $MicrosoftKekCertDer -StageSignerCertDer $StageSignerCertDer

    $out = [pscustomobject]@{
        ok = $false
        media_route = $status.esp.MediaRoute
        esp_root = $(if ($status.esp.Selected) { $status.esp.Selected.VolumeRoot } else { $null })
        esp_identity = $(if ($status.esp.Selected) { $status.esp.Selected.Identity.Format() } else { $null })
        disk_number = $(if ($status.esp.Selected) { $status.esp.Selected.DiskNumber } else { -1 })
        firmware_kind = [string]$status.firmware.Kind
        layer1 = $null
        cks_policy = $null
        layer2 = $null
        layer3 = $null
        refusal = $null
    }

    if (-not $status.esp.Ok) {
        $out.refusal = $status.esp.Reason
        return $out
    }

    $bl = $BitLockerSuspender
    if ($null -eq $bl) { $bl = New-LiveEfiBitLockerSuspender }

    # Can a boot entry start the stage that this update replaces (PCR 0 then changes)? A reading of the firmware
    # entries that is not readable does not show that no entry does, so it counts as an entry: Layer 1 then takes the
    # safe branch (BitLocker suspension) and Layer 2 refuses on the same reading. The MBR USB route has no reading.
    $entryMayStartStage = [bool]($status.boot -and (-not $status.boot.Readable -or $status.boot.StageEntry))
    $hasActiveStageEntry = [bool](
        ($entryMayStartStage -and $status.files -and $status.files.StagePresent) -or
        ($status.files -and $status.files.MbrBootX64Staged)
    )

    # The stage signature check: Layer 1 runs it on the new stage when a boot entry can start that stage, Layer 2
    # before it writes an entry. With the keys of this run (Layer 3) after Layer 1, Layer 1 asks for a signature only.
    $sig = $SignatureVerifier
    if ($null -eq $sig) { $sig = New-LiveStageSignatureVerifier -FirmwareProvider $FirmwareProvider }

    $l1 = [AmdgpuWddm.EfiStage]::ApplyLayer1Files(
        $status.esp.Selected.VolumeRoot, $Payload, $Options, $status.esp.MediaRoute,
        $effectiveDryRun, $hasActiveStageEntry, $bl, $BitLockerMode, $status.firmware, $sig, $EnrollKeys)
    $out.layer1 = $l1
    if (-not $l1.Ok) {
        $out.refusal = $l1.Refusal
        return $out
    }

    # Optional signed Custom Kernel Signers policy (.cip -> \EFI\Microsoft\Boot\CiPolicies\Active\).
    if ($InstallCksPolicy -and $Payload.CksPolicyPath) {
        $cksRes = [AmdgpuWddm.EfiStage]::ApplyCksPolicy($status.esp.Selected.VolumeRoot, $Payload, $effectiveDryRun)
        $out.cks_policy = $cksRes
        if (-not $cksRes.Ok) {
            $out.refusal = $cksRes.Refusal
            return $out
        }
    }

    # Layer 3 (optional, consented): enroll Secure Boot keys on P6 firmware before Layer 2 checks db trust.
    if ($EnrollKeys) {
        $kw = $KeyWriter
        if ($null -eq $kw) { $kw = New-LiveSecureBootKeyWriter }
        $l3 = [AmdgpuWddm.EfiStage]::ApplyKeyEnrollment(
            $status.firmware, $true, $KeyPayloads, $kw, $bl, $BitLockerMode, $effectiveDryRun)
        $out.layer3 = $l3
        if (-not $l3.Ok) {
            $out.refusal = $l3.Refusal
            return $out
        }
        # Re-read firmware state after a real key write so Layer 2 sees the enrolled state.
        if (-not $effectiveDryRun -and $l3.Mutated) {
            $fwProv = $FirmwareProvider
            if ($null -eq $fwProv) { $fwProv = New-Object AmdgpuWddm.NativeFirmwareVariableProvider }
            $status.firmware = [AmdgpuWddm.EfiStage]::InspectFirmware($fwProv, $ExpectedProjectPkSha256, $ProjectKekCertDer, $MicrosoftKekCertDer, $StageSignerCertDer)
        }
    }

    # Layer 2 (optional, consented): NVRAM one-time boot entry on GPT NVMe/GPT USB, or safe \EFI\Boot\bootx64.efi
    # fallback on clean Windows MBR USB (zero NVRAM writes, refuses GRUB lab sticks).
    if ($EnableBootEntry) {
        if ($status.esp.MediaRoute -eq 'mbr-usb' -and $EnableMbrUsbFallback) {
            $l2 = [AmdgpuWddm.EfiStage]::EnableMbrUsbBootLoader(
                $status.esp.Selected.VolumeRoot, $Options, $status.firmware,
                $sig, $bl, $BitLockerMode, $true, $effectiveDryRun)
        } else {
            $bcd = $BcdRunner
            if ($null -eq $bcd) { $bcd = New-LiveEfiBcdRunner }
            $targetPartDev = ''
            if ($status.esp.SelectedByUser -and $status.esp.Selected -and -not $status.esp.Selected.IsOsBootDisk -and $status.esp.Selected.VolumeRoot) {
                $volDev = $status.esp.Selected.VolumeRoot.TrimEnd('\')
                if ($volDev) { $targetPartDev = "partition=$volDev" }
            }
            $l2 = [AmdgpuWddm.EfiStage]::EnableBootEntry(
                $status.esp.Selected.VolumeRoot, $status.esp.MediaRoute, $Options, $status.firmware,
                $sig, $bcd, $bl, $BitLockerMode, $true, $PromoteBootEntry, $targetPartDev, $effectiveDryRun)
        }
        $out.layer2 = $l2
        if (-not $l2.Ok) {
            $out.refusal = $l2.Refusal
            return $out
        }
    }

    $out.ok = $true
    return $out
}

# Post-boot confirmation: promotes a one-time EFI stage entry to permanent displayorder ONLY when the TPM witness
# confirms the stage ran with its TPM module and a sound handoff record.
function Invoke-EfiStageConfirmAndPromote {
    param(
        [bool]$DryRun = $false,
        $EspCandidates = $null,
        $TpmWitnessProvider = $null,
        $BcdRunner = $null
    )
    Initialize-EfiStage
    $effectiveDryRun = [bool]($DryRun -or $script:DryRunMode)
    $witness = [AmdgpuWddm.EfiStage]::ReadTpmWitness($TpmWitnessProvider)
    [AmdgpuWddm.EspCandidate[]]$candList = $(if ($null -eq $EspCandidates) { @(Get-EfiEspCandidates) } else { @($EspCandidates) })
    $espRes = [AmdgpuWddm.EfiStage]::SelectTargetEsp($candList, $witness.WitnessVolume)
    $route = $(if ($espRes.Ok) { $espRes.MediaRoute } else { 'unknown' })
    $bcd = $BcdRunner
    if ($null -eq $bcd) { $bcd = New-LiveEfiBcdRunner }
    return [AmdgpuWddm.EfiStage]::PromoteBootEntryPermanent($route, $witness, $bcd, $effectiveDryRun)
}

# Reverts Layer 2 boot entry (if present) and Layer 1 stage files. Always preserves \EFI\BC250\tpm unless
# -ConfirmRemoveTpmState is explicitly true.
function Invoke-EfiStageRevert {
    param(
        [bool]$ConfirmRemoveTpmState = $false,
        [int]$TargetDisk = -1,
        [bool]$DryRun = $false,
        $EspCandidates = $null,
        $TpmWitnessProvider = $null,
        $BcdRunner = $null,
        $RecordedStage = $null
    )
    Initialize-EfiStage
    $effectiveDryRun = [bool]($DryRun -or $script:DryRunMode)
    $witness = [AmdgpuWddm.EfiStage]::ReadTpmWitness($TpmWitnessProvider)
    [AmdgpuWddm.EspCandidate[]]$candList = $(if ($null -eq $EspCandidates) { @(Get-EfiEspCandidates) } else { @($EspCandidates) })
    $espRes = [AmdgpuWddm.EfiStage]::SelectTargetEsp($candList, $witness.WitnessVolume, $TargetDisk)
    $out = [pscustomobject]@{
        ok = $false
        media_route = $espRes.MediaRoute
        esp_root = $(if ($espRes.Selected) { $espRes.Selected.VolumeRoot } else { $null })
        layer2 = $null
        layer1 = $null
        tpm_removal = $null
        refusal = $null
    }
    if (-not $espRes.Ok) {
        $out.refusal = $espRes.Reason
        return $out
    }
    if ($null -ne $RecordedStage) {
        # A disk number can be reused after a reboot. Require the original, unique volume on that disk
        # before touching either the boot entry or the files, even if the new disk has no stage.
        $record = [pscustomobject]$RecordedStage
        $expected = $record.PSObject.Properties['esp_identity']
        $identity = $espRes.Selected.Identity.Format()
        if (-not $expected -or $expected.Value -isnot [string] -or $expected.Value -cne $identity -or
            $record.disk_number -ne $espRes.Selected.DiskNumber -or $record.media_route -cne $espRes.MediaRoute -or
            @($espRes.Candidates | Where-Object { $_.Identity.Format() -ceq $identity }).Count -ne 1) {
            $out.refusal = 'Cannot confirm the recorded EFI partition. Keep the recovery record and check the original disk.'
            return $out
        }
    }
    if ($espRes.MediaRoute -eq 'mbr-usb') {
        $l2 = [AmdgpuWddm.EfiStage]::RevertMbrUsbBootLoader($espRes.Selected.VolumeRoot, $effectiveDryRun)
    } else {
        $bcd = $BcdRunner
        if ($null -eq $bcd) { $bcd = New-LiveEfiBcdRunner }
        $l2 = [AmdgpuWddm.EfiStage]::RemoveBootEntry($espRes.MediaRoute, $bcd, $effectiveDryRun)
    }
    $out.layer2 = $l2
    if (-not $l2.Ok) {
        $out.refusal = $l2.Refusal
        return $out
    }
    $l1 = [AmdgpuWddm.EfiStage]::RevertLayer1Files($espRes.Selected.VolumeRoot, $effectiveDryRun)
    $out.layer1 = $l1
    if (-not $l1.Ok) {
        $out.refusal = $l1.Refusal
        return $out
    }
    if ($ConfirmRemoveTpmState) {
        $tr = [AmdgpuWddm.EfiStage]::RemoveTpmState($espRes.Selected.VolumeRoot, $true, $effectiveDryRun)
        $out.tpm_removal = $tr
        if (-not $tr.Ok) {
            $out.refusal = $tr.Refusal
            return $out
        }
    }
    $out.ok = $true
    return $out
}

# Pure decision helper: preserves sb.windows=1 across upgrades on Stock P3.00/P5.00 where SecureBoot reads 'on'
# only because Nagi EFI is already emulating Secure Boot via sb.windows=1, while leaving genuine P6 hardware
# Secure Boot (SecureBoot='on' with no prior sb.windows=1) at '0'.
function Resolve-EfiSbWindowsValue {
    param(
        [string]$ExplicitSbWindows = '',
        [bool]$EfiEnableBoot = $false,
        [bool]$HasFullSbKit = $false,
        [string]$SecureBoot = '',
        $State = $null,
        [string]$ExistingStageCfgText = '',
        [string]$EspRoot = ''
    )
    if ($ExplicitSbWindows) { return $ExplicitSbWindows }
    if (-not ($EfiEnableBoot -and $HasFullSbKit)) { return '0' }
    if ($SecureBoot -eq 'off') { return '1' }

    if ($null -ne $State) {
        $efiState = $null
        if ($State -is [Collections.IDictionary]) {
            if ($State.Contains('efi_stage')) { $efiState = $State['efi_stage'] }
        } elseif ($State.PSObject.Properties['efi_stage']) {
            $efiState = $State.efi_stage
        }
        if ($null -ne $efiState) {
            $prevSbWin = $null
            $prevLoadOpts = $null
            if ($efiState -is [Collections.IDictionary]) {
                if ($efiState.Contains('sb_windows')) { $prevSbWin = $efiState['sb_windows'] }
                if ($efiState.Contains('load_options')) { $prevLoadOpts = $efiState['load_options'] }
            } else {
                if ($efiState.PSObject.Properties['sb_windows']) { $prevSbWin = $efiState.sb_windows }
                if ($efiState.PSObject.Properties['load_options']) { $prevLoadOpts = $efiState.load_options }
            }
            if ([string]$prevSbWin -eq '1') { return '1' }
            if ([string]$prevLoadOpts -match '(?:^|\s)sb\.windows=1(?:\s|$)') { return '1' }
        }
    }

    $cfgText = $ExistingStageCfgText
    if (-not $cfgText -and $EspRoot) {
        try {
            Initialize-EfiStage
            $cfgPath = [AmdgpuWddm.EfiStage]::CombineEspPath($EspRoot, 'EFI\BC250\bc250-stage.cfg')
            if (Test-Path -LiteralPath $cfgPath -PathType Leaf) {
                $cfgText = [IO.File]::ReadAllText($cfgPath, [Text.Encoding]::ASCII)
            }
        } catch { }
    }
    if ($cfgText -and $cfgText -match '(?m)^\s*sb\.windows\s*=\s*1\s*$') { return '1' }
    return '0'
}

# Pure decision helper: returns $true only when Windows test signing should be turned off because Custom Kernel
# Signers is either already active in this boot or was just staged with its signed .cip policy, active boot entry
# (Layer 2), AND Secure Boot either already on or armed for next boot (sb.windows=1). Never returns $true when CKS
# is neither active nor armed with Secure Boot (prevents Code 52 on -NoEfiStage, partial kits, or -EfiSbWindows 0/off).
function Test-EfiCksDisableTestSigning {
    param(
        [string]$KernelTrustRoute = '',
        $EfiInstallResult = $null,
        $TestSigningConfigured = $null,
        [bool]$TestSigningActive = $false,
        [string]$SecureBoot = '',
        [string]$ResolvedSbWindows = ''
    )
    if (-not ($TestSigningConfigured -or $TestSigningActive)) { return $false }
    if ($KernelTrustRoute -eq 'custom-kernel-signers') { return $true }
    $sbArmed = ($SecureBoot -eq 'on') -or ($ResolvedSbWindows -eq '1')
    if (-not $sbArmed) { return $false }
    if ($EfiInstallResult -and $EfiInstallResult.ok -and
        $EfiInstallResult.cks_policy -and $EfiInstallResult.cks_policy.Ok -and
        $EfiInstallResult.layer2 -and $EfiInstallResult.layer2.Ok) {
        return $true
    }
    return $false
}

# Pure decision helper: resolves whether this run selects Nagi EFI + CKS, whether Phase 2 may stage
# EFI files / boot entry / CKS policy, whether CKS is currently blocked with Code 52, and whether a
# pre-action "Reset this PC" warning is required.
#
# Rules:
#  0. cks_code52 is an independent state computed solely from active Custom Kernel Signers + device
#     problem code 52, regardless of -NoEfiStage, -SkipEfiStage, or EFI payload presence; when true,
#     requires_reset_warning is always $true so neither -Plan nor execution promises a working CKS load.
#  1. Explicit opt-out (-NoEfiStage, -SkipEfiStage, or an abandoned pending EFI stage) always disables EFI.
#  2. Explicit opt-in (-EfiStage or -EnableEfiStageBoot) selects EFI when the package carries an EFI payload;
#     when Windows is not already booting on Custom Kernel Signers, requires_reset_warning is $true.
#  3. With no explicit switch, preserve the trust route that starts the driver now:
#       - Active Custom Kernel Signers -> keep Nagi EFI selected (no reset warning unless Code 52).
#       - Pending Phase 1 EFI+CKS continuation (phase efi-cks-pending) -> keep Nagi EFI selected.
#       - Repair / upgrade / resume on a non-CKS system -> keep Windows Test Mode (do not stage EFI or CKS)
#         unless the existing state explicitly recorded a permanent/CKS EFI stage and test signing is off.
#       - Fresh install on a Windows already running in Test Mode -> keep Test Mode (do not stage EFI or CKS).
#       - Fresh clean install (test signing off, CKS off) -> default on when full CKS kit is present, with
#         requires_reset_warning = $true so existing Windows users see the reset requirement in the plan.
function Resolve-EfiStagePlan {
    param(
        [string]$Action = 'install',
        [string]$Phase = 'new',
        [string]$KernelTrustRoute = '',
        [int]$DeviceProblemCode = 0,
        [bool]$TestSigningActive = $false,
        [bool]$TestSigningConfigured = $false,
        [bool]$HasPriorEfiStage = $false,
        [bool]$HasFullCksKit = $false,
        [bool]$HasEfiPayload = $false,
        [bool]$EfiStage = $false,
        [bool]$EnableEfiStageBoot = $false,
        [bool]$InstallCksPolicy = $false,
        [bool]$EnrollSecureBootKeys = $false,
        [bool]$NoEfiStage = $false,
        [bool]$SkipEfiStage = $false,
        [bool]$RevertedPending = $false
    )

    $cksActive = ($KernelTrustRoute -eq 'custom-kernel-signers')
    $cksCode52 = ($cksActive -and $DeviceProblemCode -eq 52)
    $explicitOut = ($NoEfiStage -or $SkipEfiStage -or $RevertedPending)
    $explicitIn = ($EfiStage -or $EnableEfiStageBoot)
    $explicitPhase2 = ($InstallCksPolicy -or $EnrollSecureBootKeys)

    if ($explicitOut -or -not $HasEfiPayload) {
        return [pscustomobject]@{
            selected = $false
            stage_in_phase2 = $false
            cks_code52 = $cksCode52
            requires_reset_warning = $cksCode52
            reason = $(if ($explicitOut) { 'explicit-opt-out' } else { 'no-efi-payload' })
        }
    }

    if ($explicitIn) {
        return [pscustomobject]@{
            selected = $true
            stage_in_phase2 = $true
            cks_code52 = $cksCode52
            requires_reset_warning = ((-not $cksActive) -or $cksCode52)
            reason = $(if ($cksCode52) { 'cks-code-52' } elseif ($cksActive) { 'explicit-opt-in' } else { 'explicit-opt-in-existing-windows' })
        }
    }

    if ($cksActive) {
        return [pscustomobject]@{
            selected = [bool]$HasFullCksKit
            stage_in_phase2 = $true
            cks_code52 = $cksCode52
            requires_reset_warning = $cksCode52
            reason = $(if ($cksCode52) { 'cks-code-52' } else { 'preserve-cks' })
        }
    }

    if ($Phase -eq 'efi-cks-pending') {
        $sel = [bool]$HasFullCksKit
        return [pscustomobject]@{
            selected = $sel
            stage_in_phase2 = ($sel -or $explicitPhase2)
            cks_code52 = $false
            requires_reset_warning = ($sel -or $explicitPhase2)
            reason = 'continue-efi-cks-pending'
        }
    }

    if ($Action -in @('repair', 'upgrade', 'resume')) {
        if ($TestSigningActive -or $TestSigningConfigured) {
            return [pscustomobject]@{
                selected = $false
                stage_in_phase2 = $explicitPhase2
                cks_code52 = $false
                requires_reset_warning = $explicitPhase2
                reason = $(if ($explicitPhase2) { 'explicit-phase2-efi' } else { 'preserve-test-mode' })
            }
        }
        if ($HasPriorEfiStage) {
            $sel = [bool]$HasFullCksKit
            return [pscustomobject]@{
                selected = $sel
                stage_in_phase2 = ($sel -or $explicitPhase2)
                cks_code52 = $false
                requires_reset_warning = $false
                reason = 'preserve-prior-efi'
            }
        }
        return [pscustomobject]@{
            selected = $false
            stage_in_phase2 = $explicitPhase2
            cks_code52 = $false
            requires_reset_warning = $explicitPhase2
            reason = $(if ($explicitPhase2) { 'explicit-phase2-efi' } else { 'preserve-non-efi-route' })
        }
    }

    if ($TestSigningActive) {
        return [pscustomobject]@{
            selected = $false
            stage_in_phase2 = $explicitPhase2
            cks_code52 = $false
            requires_reset_warning = $explicitPhase2
            reason = $(if ($explicitPhase2) { 'explicit-phase2-efi' } else { 'preserve-test-mode' })
        }
    }

    $defaultSel = [bool]$HasFullCksKit
    return [pscustomobject]@{
        selected = $defaultSel
        stage_in_phase2 = ($defaultSel -or $explicitPhase2)
        cks_code52 = $false
        requires_reset_warning = ($defaultSel -or $explicitPhase2)
        reason = $(if ($defaultSel) { 'default-fresh-install' } elseif ($explicitPhase2) { 'explicit-phase2-efi' } else { 'incomplete-cks-kit' })
    }
}
