# Nagi USB Windows 11 Installer Builder CLI (docs/design/nagi-usb-installer.md).
# Pure ASCII Windows PowerShell 5.1 compatible.
#
# Single supported trust policy: Nagi EFI + Secure Boot + CKS + TPM 2.0 + 8C/16T + IOMMU
# for Windows 11 Pro / Enterprise / Education / Pro for Workstations / IoT Enterprise (24H2+).
# Windows Test Mode and Windows 11 Home editions are refused.
[CmdletBinding()]
param(
    [switch]$ListUsb,
    [switch]$InspectIso,
    [string]$IsoPath = '',
    [int]$DiskNumber = -1,
    [string]$EfiKitDir = '',
    [string]$PackageDir = '',
    [string]$WinPeExe = '',
    [string]$Version = '',
    [string]$ExpectedUniqueId = '',
    [string]$ExpectedSerial = '',
    [uint64]$ExpectedSizeBytes = 0,
    [string]$ExpectedFriendlyName = '',
    [switch]$AllowLargeUsb,
    [switch]$DryRun,
    [switch]$ConfirmErase,
    [string]$JsonOut = '',
    [hashtable]$TestHooks = $null
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path

# BLOCKER-4: Prefer colocated installed assets ($here\EfiStage.cs, $here\winpe-launch.cmd) before dev-repo paths.
$nagiUsbCs = Join-Path $here 'NagiUsb.cs'
$efiStageCs = Join-Path $here 'EfiStage.cs'
if (-not (Test-Path -LiteralPath $efiStageCs -PathType Leaf)) {
    $repo = (Resolve-Path (Join-Path $here '..\..\..')).Path
    $efiStageCs = Join-Path $repo 'tools\release\installer\EfiStage.cs'
}

function Resolve-WinPeLauncherPath {
    $colocated = Join-Path $here 'winpe-launch.cmd'
    if (Test-Path -LiteralPath $colocated -PathType Leaf) { return $colocated }
    $devPath = Join-Path $here 'winpe\winpe-launch.cmd'
    if (Test-Path -LiteralPath $devPath -PathType Leaf) { return $devPath }
    return ''
}

function Ensure-NagiUsbTypes {
    if (-not ('AmdgpuWddm.NagiUsbPlanner' -as [type])) {
        Add-Type -Path @($efiStageCs, $nagiUsbCs) -ReferencedAssemblies @('System.Core', 'System.Security') -ErrorAction Stop
    }
}

function Get-AllDisks {
    if ($null -ne $TestHooks -and $TestHooks.ContainsKey('GetDisks')) {
        return @(& $TestHooks['GetDisks'])
    }
    $osDiskNum = -1
    try {
        $sysLetter = $env:SystemDrive.TrimEnd(':')
        $osPart = Get-Partition -DriveLetter $sysLetter -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($null -ne $osPart) { $osDiskNum = [int]$osPart.DiskNumber }
    } catch { }

    $result = New-Object System.Collections.Generic.List[AmdgpuWddm.NagiUsbDiskInfo]
    foreach ($d in @(Get-Disk | Sort-Object Number)) {
        $info = New-Object AmdgpuWddm.NagiUsbDiskInfo
        $info.DiskNumber = [int]$d.Number
        $info.FriendlyName = [string]$d.FriendlyName
        $info.BusType = [string]$d.BusType
        $info.SizeBytes = [uint64]$d.Size
        $info.UniqueId = [string]$d.UniqueId
        $info.SerialNumber = [string]$d.SerialNumber
        $info.PartitionStyle = [string]$d.PartitionStyle
        $info.IsSystem = [bool]$d.IsSystem
        $info.IsBoot = [bool]$d.IsBoot
        $info.IsOsDisk = ($osDiskNum -ge 0 -and $info.DiskNumber -eq $osDiskNum)
        $info.IsReadOnly = [bool]$d.IsReadOnly
        $info.IsOffline = [bool]$d.IsOffline
        $result.Add($info)
    }
    return $result.ToArray()
}

function Resolve-KitVersion([string]$KitDir, [string]$ExplicitVersion) {
    if (-not [string]::IsNullOrWhiteSpace($ExplicitVersion)) { return $ExplicitVersion.Trim() }
    $manifestFile = Join-Path $KitDir 'kit-manifest.json'
    if (Test-Path -LiteralPath $manifestFile -PathType Leaf) {
        try {
            $m = Get-Content -LiteralPath $manifestFile -Raw | ConvertFrom-Json
            if ($null -ne $m.version -and -not [string]::IsNullOrWhiteSpace([string]$m.version)) {
                return ([string]$m.version).Trim()
            }
            if ($null -ne $m.created_utc -and -not [string]::IsNullOrWhiteSpace([string]$m.created_utc)) {
                return ('kit-' + ([string]$m.created_utc).Trim())
            }
        } catch { }
    }
    return 'unknown'
}

function Load-EfiPayload([string]$KitDir, [string]$ExplicitVersion) {
    if ([string]::IsNullOrWhiteSpace($KitDir) -or -not (Test-Path -LiteralPath $KitDir -PathType Container)) {
        return $null
    }
    $p = New-Object AmdgpuWddm.EfiStagePayload
    $p.Version = Resolve-KitVersion $KitDir $ExplicitVersion
    $stage = Join-Path $KitDir 'bc250-stage.efi'
    $pk = Join-Path $KitDir 'pk.esl'
    $kek = Join-Path $KitDir 'kek.esl'
    $db = Join-Path $KitDir 'db.esl'
    $dbx = Join-Path $KitDir 'dbx.esl'
    if (Test-Path -LiteralPath $stage -PathType Leaf) { $p.StageFilePath = $stage }
    if (Test-Path -LiteralPath $pk -PathType Leaf) { $p.PkEslPath = $pk }
    if (Test-Path -LiteralPath $kek -PathType Leaf) { $p.KekEslPath = $kek }
    if (Test-Path -LiteralPath $db -PathType Leaf) { $p.DbEslPath = $db }
    if (Test-Path -LiteralPath $dbx -PathType Leaf) { $p.DbxEslPath = $dbx }
    $cips = @(Get-ChildItem -LiteralPath $KitDir -Filter '{*}.cip' -File -ErrorAction SilentlyContinue |
        Where-Object { [AmdgpuWddm.EfiStage]::IsValidCksPolicyFileName($_.Name) } | Sort-Object Name)
    if ($cips.Count -eq 1) {
        $p.CksPolicyPath = $cips[0].FullName
        $p.CksPolicyFileName = $cips[0].Name
    }
    return $p
}

function Parse-DismWimEditions([string]$ImageFile) {
    $list = New-Object System.Collections.Generic.List[AmdgpuWddm.NagiUsbEditionInfo]
    $lines = & dism.exe /English /Get-WimInfo ("/WimFile:" + $ImageFile) 2>&1
    if ($LASTEXITCODE -ne 0) {
        throw "dism /English /Get-WimInfo failed for $ImageFile (exit $LASTEXITCODE)"
    }
    $cur = $null
    foreach ($raw in $lines) {
        $line = [string]$raw
        if ($line -match '^\s*Index\s*:\s*(\d+)\s*$') {
            $cur = New-Object AmdgpuWddm.NagiUsbEditionInfo
            $cur.Index = [int]$Matches[1]
            $list.Add($cur)
        } elseif ($null -ne $cur -and $line -match '^\s*Name\s*:\s*(.+?)\s*$') {
            $cur.Name = $Matches[1]
        } elseif ($null -ne $cur -and $line -match '^\s*Description\s*:\s*(.+?)\s*$') {
            $cur.Description = $Matches[1]
        }
    }
    foreach ($ed in $list) {
        $idxLines = & dism.exe /English /Get-WimInfo ("/WimFile:" + $ImageFile) ("/Index:" + $ed.Index) 2>&1
        if ($LASTEXITCODE -eq 0) {
            foreach ($r in $idxLines) {
                $s = [string]$r
                if ($s -match '^\s*Version\s*:\s*(\d+\.\d+\.\d+(?:\.\d+)?)\s*$') {
                    $ed.Version = $Matches[1]
                    $ed.BuildNumber = [AmdgpuWddm.NagiUsbEditionPolicy]::ParseBuildNumber($ed.Version)
                } elseif ($s -match '^\s*Edition\s*:\s*(.+?)\s*$') {
                    $ed.EditionId = $Matches[1]
                }
            }
        }
        $refusal = $null
        $ed.CksSupported = [AmdgpuWddm.NagiUsbEditionPolicy]::EvaluateEdition($ed.Name, $ed.EditionId, $ed.BuildNumber, [ref]$refusal)
        $ed.RefusalReason = $refusal
    }
    return $list
}

function Mount-IsoTracked([string]$IsoFullPath) {
    $wasAttached = $false
    try {
        $existing = Get-DiskImage -ImagePath $IsoFullPath -ErrorAction SilentlyContinue
        if ($null -ne $existing -and $existing.Attached) { $wasAttached = $true }
    } catch { }
    $img = Mount-DiskImage -ImagePath $IsoFullPath -PassThru -ErrorAction Stop
    $vol = ($img | Get-Volume | Select-Object -First 1)
    if ($null -eq $vol -or [string]::IsNullOrWhiteSpace([string]$vol.DriveLetter)) {
        if (-not $wasAttached) { Dismount-DiskImage -ImagePath $IsoFullPath -ErrorAction SilentlyContinue | Out-Null }
        throw "Mounted ISO has no drive letter."
    }
    return [pscustomobject]@{ Root = "$($vol.DriveLetter):\"; MountedByUs = (-not $wasAttached) }
}

function Inspect-IsoSource([string]$PathToIso, [string]$DbEslPath) {
    if ($null -ne $TestHooks -and $TestHooks.ContainsKey('InspectIso')) {
        return & $TestHooks['InspectIso'] $PathToIso $DbEslPath
    }
    if ([string]::IsNullOrWhiteSpace($PathToIso) -or -not (Test-Path -LiteralPath $PathToIso)) {
        throw "ISO path not found: $PathToIso"
    }
    $mountedByUs = $false
    $isoFull = (Resolve-Path -LiteralPath $PathToIso).Path
    $root = ''
    try {
        if (Test-Path -LiteralPath $isoFull -PathType Container) {
            $root = $isoFull
        } else {
            $m = Mount-IsoTracked $isoFull
            $root = $m.Root
            $mountedByUs = $m.MountedByUs
        }

        $iso = New-Object AmdgpuWddm.NagiUsbIsoInfo
        $iso.IsoPath = $PathToIso
        $bootEfi = Join-Path $root 'efi\boot\bootx64.efi'
        if (Test-Path -LiteralPath $bootEfi -PathType Leaf) {
            $iso.BootEfiPath = $bootEfi
        }

        $sourcesDir = Join-Path $root 'sources'
        $swmFirst = Join-Path $sourcesDir 'install.swm'
        $wimPath = Join-Path $sourcesDir 'install.wim'
        $esdPath = Join-Path $sourcesDir 'install.esd'

        if (Test-Path -LiteralPath $swmFirst -PathType Leaf) {
            $iso.InstallImageKind = [AmdgpuWddm.NagiUsbImageKind]::Swm
            $iso.InstallImagePath = $swmFirst
            $iso.InstallImageBytes = [uint64](Get-Item -LiteralPath $swmFirst).Length
            foreach ($f in @(Get-ChildItem -LiteralPath $sourcesDir -Filter 'install*.swm' -File | Sort-Object Name)) {
                $iso.PreSplitSwmFiles.Add($f.FullName)
            }
        } elseif (Test-Path -LiteralPath $wimPath -PathType Leaf) {
            $iso.InstallImageKind = [AmdgpuWddm.NagiUsbImageKind]::Wim
            $iso.InstallImagePath = $wimPath
            $iso.InstallImageBytes = [uint64](Get-Item -LiteralPath $wimPath).Length
        } elseif (Test-Path -LiteralPath $esdPath -PathType Leaf) {
            $iso.InstallImageKind = [AmdgpuWddm.NagiUsbImageKind]::Esd
            $iso.InstallImagePath = $esdPath
            $iso.InstallImageBytes = [uint64](Get-Item -LiteralPath $esdPath).Length
        }

        if (-not [string]::IsNullOrWhiteSpace($iso.InstallImagePath)) {
            foreach ($ed in (Parse-DismWimEditions $iso.InstallImagePath)) {
                $iso.Editions.Add($ed)
            }
        }

        if (-not [string]::IsNullOrWhiteSpace($iso.BootEfiPath) -and
            -not [string]::IsNullOrWhiteSpace($DbEslPath) -and
            (Test-Path -LiteralPath $DbEslPath -PathType Leaf)) {
            $dbBytes = [IO.File]::ReadAllBytes($DbEslPath)
            $trust = [AmdgpuWddm.NagiUsbEslReader]::VerifyBootloaderTrustedByDb($iso.BootEfiPath, $dbBytes)
            $iso.BootloaderTrustChecked = $true
            $iso.BootloaderTrustedByDb = $trust.TrustedByDb
            $iso.BootloaderSignerSha256 = $trust.MatchedCertSha256
            $iso.BootloaderTrustDetail = $trust.Detail
        }
        return $iso
    } finally {
        if ($mountedByUs) {
            Dismount-DiskImage -ImagePath $isoFull -ErrorAction SilentlyContinue | Out-Null
        }
    }
}

function Test-IsAdmin {
    if ($null -ne $TestHooks -and $TestHooks.ContainsKey('IsAdmin')) {
        return [bool](& $TestHooks['IsAdmin'])
    }
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    $p = New-Object Security.Principal.WindowsPrincipal($id)
    return $p.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Write-JsonOut([object]$Obj) {
    if (-not [string]::IsNullOrWhiteSpace($JsonOut)) {
        $json = $Obj | ConvertTo-Json -Depth 6
        [IO.File]::WriteAllText($JsonOut, $json, (New-Object Text.UTF8Encoding($false)))
    }
}

function Format-RobocopyPath([string]$DirPath) {
    return ($DirPath.TrimEnd('\') + '\.')
}

Ensure-NagiUsbTypes

# ---- Mode 1: -ListUsb -----------------------------------------------------------------------------------------
if ($ListUsb) {
    $disks = @(Get-AllDisks | Where-Object { $_.BusType -ieq 'USB' })
    $rows = @()
    foreach ($d in $disks) {
        $val = [AmdgpuWddm.NagiUsbDiskPolicy]::ValidateTarget($d, [bool]$AllowLargeUsb)
        $row = [pscustomobject]@{
            DiskNumber = $d.DiskNumber
            Label = $d.FormatLabel()
            BusType = $d.BusType
            SizeBytes = $d.SizeBytes
            Fat32PartitionBytes = $val.Fat32PartitionBytes
            UseMaximumSize = $val.UseMaximumSize
            Eligible = $val.Ok
            RefusalCode = $val.RefusalCode
            Refusal = $val.Refusal
            UniqueId = $d.UniqueId
            SerialNumber = $d.SerialNumber
        }
        $rows += $row
        $status = if ($val.Ok) { "OK (FAT32 $([Math]::Round($val.Fat32PartitionBytes / 1GB, 1)) GiB)" } else { "REFUSED: $($val.Refusal)" }
        Write-Host "$($d.FormatLabel()) -> $status"
    }
    if ($rows.Count -eq 0) { Write-Host "No USB disks detected." }
    Write-JsonOut $rows
    exit 0
}

# ---- Mode 2: -InspectIso --------------------------------------------------------------------------------------
if ($InspectIso) {
    $dbPath = ''
    if (-not [string]::IsNullOrWhiteSpace($EfiKitDir)) {
        $candDb = Join-Path $EfiKitDir 'db.esl'
        if (Test-Path -LiteralPath $candDb -PathType Leaf) { $dbPath = $candDb }
    }
    $iso = Inspect-IsoSource $IsoPath $dbPath
    $mode = [AmdgpuWddm.NagiUsbImageCopyMode]::None
    $copyRefusal = $null
    $copyOk = [AmdgpuWddm.NagiUsbPlanner]::PlanImageCopy($iso, [ref]$mode, [ref]$copyRefusal)
    Write-Host "ISO: $($iso.IsoPath)"
    Write-Host "Install image: $($iso.InstallImageKind) ($([Math]::Round($iso.InstallImageBytes / 1MB, 1)) MB) -> mode=$mode"
    if (-not $copyOk) { Write-Host "Image plan refusal: $copyRefusal" }
    if ($iso.BootloaderTrustChecked) {
        Write-Host "Bootloader db.esl trust: $($iso.BootloaderTrustedByDb) ($($iso.BootloaderTrustDetail))"
    }
    foreach ($ed in $iso.Editions) {
        $tag = if ($ed.CksSupported) { "SUPPORTED" } else { "REFUSED: $($ed.RefusalReason)" }
        Write-Host "  [$($ed.Index)] $($ed.Name) ($($ed.Version)) -> $tag"
    }
    Write-JsonOut ([pscustomobject]@{
        IsoPath = $iso.IsoPath
        InstallImageKind = [string]$iso.InstallImageKind
        InstallImageBytes = $iso.InstallImageBytes
        ImageCopyMode = [string]$mode
        BootloaderTrustChecked = $iso.BootloaderTrustChecked
        BootloaderTrustedByDb = $iso.BootloaderTrustedByDb
        BootloaderTrustDetail = $iso.BootloaderTrustDetail
        Editions = @($iso.Editions | ForEach-Object {
            [pscustomobject]@{
                Index = $_.Index; Name = $_.Name; EditionId = $_.EditionId; Version = $_.Version
                CksSupported = $_.CksSupported; RefusalReason = $_.RefusalReason
            }
        })
    })
    exit 0
}

# ---- Mode 3: Build (DryRun or Live) ---------------------------------------------------------------------------
if ($DiskNumber -lt 0) { throw "Specify -DiskNumber <N> (or use -ListUsb / -InspectIso)." }
if ([string]::IsNullOrWhiteSpace($IsoPath)) { throw "Specify -IsoPath <path to Windows 11 ISO>." }
if ([string]::IsNullOrWhiteSpace($EfiKitDir)) { throw "Specify -EfiKitDir <directory containing bc250-stage.efi, ESLs, and CKS .cip>." }

$disks = @(Get-AllDisks)
$targetDisk = $disks | Where-Object { $_.DiskNumber -eq $DiskNumber } | Select-Object -First 1
if ($null -eq $targetDisk) {
    Write-JsonOut ([pscustomobject]@{ Ok = $false; RefusalCode = 'disk-missing'; Refusal = "Disk $DiskNumber not found." })
    throw "Disk $DiskNumber not found."
}

# MUST-FIX-1: Verify cross-UAC expected disk identity when supplied by GUI/caller.
if (-not [string]::IsNullOrWhiteSpace($ExpectedUniqueId) -or
    -not [string]::IsNullOrWhiteSpace($ExpectedSerial) -or
    $ExpectedSizeBytes -gt 0 -or
    -not [string]::IsNullOrWhiteSpace($ExpectedFriendlyName)) {
    $expectedSnap = New-Object AmdgpuWddm.NagiUsbDiskInfo
    $expectedSnap.DiskNumber = $DiskNumber
    $expectedSnap.BusType = 'USB'
    $expectedSnap.SizeBytes = if ($ExpectedSizeBytes -gt 0) { $ExpectedSizeBytes } else { $targetDisk.SizeBytes }
    $expectedSnap.UniqueId = if (-not [string]::IsNullOrWhiteSpace($ExpectedUniqueId)) { $ExpectedUniqueId } else { $targetDisk.UniqueId }
    $expectedSnap.SerialNumber = if (-not [string]::IsNullOrWhiteSpace($ExpectedSerial)) { $ExpectedSerial } else { $targetDisk.SerialNumber }
    $expectedSnap.FriendlyName = if (-not [string]::IsNullOrWhiteSpace($ExpectedFriendlyName)) { $ExpectedFriendlyName } else { $targetDisk.FriendlyName }
    $uacMismatch = $null
    if (-not [AmdgpuWddm.NagiUsbDiskPolicy]::VerifyDiskUnchanged($expectedSnap, $targetDisk, [ref]$uacMismatch)) {
        Write-Host "REFUSED: cross-elevation TOCTOU mismatch: $uacMismatch"
        Write-JsonOut ([pscustomobject]@{ Ok = $false; RefusalCode = 'disk-toctou'; Refusal = "TOCTOU identity mismatch: $uacMismatch" })
        exit 3
    }
}

$payload = Load-EfiPayload $EfiKitDir $Version
if ($null -eq $payload) {
    Write-JsonOut ([pscustomobject]@{ Ok = $false; RefusalCode = 'efi-kit-missing'; Refusal = "EFI kit directory missing or invalid: $EfiKitDir" })
    throw "EFI kit directory missing or invalid: $EfiKitDir"
}

$isoInfo = Inspect-IsoSource $IsoPath $payload.DbEslPath
$plan = [AmdgpuWddm.NagiUsbPlanner]::BuildPlan($targetDisk, $isoInfo, $payload, [bool]$AllowLargeUsb)

if (-not $plan.Ok) {
    Write-Host "REFUSED: $($plan.Refusal)"
    Write-JsonOut ([pscustomobject]@{ Ok = $false; RefusalCode = $plan.RefusalCode; Refusal = $plan.Refusal })
    exit 3
}

Write-Host "=== Nagi USB Windows 11 Installer Plan ==="
Write-Host "Target: $($targetDisk.FormatLabel())"
Write-Host "FAT32 partition: $([Math]::Round($plan.Fat32PartitionBytes / 1GB, 2)) GiB (MBR type 0x0C, UseMaximumSize=$($plan.UseMaximumSize))"
Write-Host "Image copy mode: $($plan.ImageCopyMode) (chunk $($plan.SplitChunkMb) MB)"
Write-Host "CKS policy: $($plan.CksPolicyFileName)"
Write-Host "Supported editions: $($plan.SupportedEditions.Count) | Refused editions: $($plan.RefusedEditions.Count)"
foreach ($s in $plan.Steps) { Write-Host "  - $s" }

if ($DryRun) {
    Write-Host "dry-run: nothing was written to Disk $DiskNumber."
    Write-JsonOut ([pscustomobject]@{
        Ok = $true
        DryRun = $true
        DiskNumber = $targetDisk.DiskNumber
        Fat32PartitionBytes = $plan.Fat32PartitionBytes
        UseMaximumSize = $plan.UseMaximumSize
        FormatPartitionBytes = $plan.FormatPartitionBytes
        ImageCopyMode = [string]$plan.ImageCopyMode
        CksPolicyFileName = $plan.CksPolicyFileName
        SupportedEditionCount = $plan.SupportedEditions.Count
        RefusedEditionCount = $plan.RefusedEditions.Count
        Steps = @($plan.Steps)
    })
    exit 0
}

if (-not (Test-IsAdmin)) {
    Write-JsonOut ([pscustomobject]@{ Ok = $false; RefusalCode = 'admin-required'; Refusal = "Administrator privileges are required." })
    throw "Administrator privileges are required to format USB Disk $DiskNumber."
}
if (-not $ConfirmErase) {
    Write-JsonOut ([pscustomobject]@{ Ok = $false; RefusalCode = 'confirm-required'; Refusal = "Refusing to erase Disk $DiskNumber without -ConfirmErase." })
    throw "Refusing to erase Disk $DiskNumber without -ConfirmErase."
}
if ([string]::IsNullOrWhiteSpace($WinPeExe) -or -not (Test-Path -LiteralPath $WinPeExe -PathType Leaf)) {
    Write-JsonOut ([pscustomobject]@{ Ok = $false; RefusalCode = 'winpe-missing'; Refusal = "WinPE deployer binary not found: $WinPeExe" })
    throw "WinPE deployer binary not found (-WinPeExe): $WinPeExe"
}
$winPeLauncher = Resolve-WinPeLauncherPath
if ([string]::IsNullOrWhiteSpace($winPeLauncher)) {
    Write-JsonOut ([pscustomobject]@{ Ok = $false; RefusalCode = 'winpe-missing'; Refusal = "WinPE launcher script not found." })
    throw "WinPE launcher script winpe-launch.cmd not found."
}

# SHOULD-FIX-5: Pre-check TEMP free space before erasing USB when ExportAndSplitEsd is required.
if ($plan.ImageCopyMode -eq [AmdgpuWddm.NagiUsbImageCopyMode]::ExportAndSplitEsd) {
    $tempRoot = [IO.Path]::GetPathRoot([IO.Path]::GetFullPath($env:TEMP))
    $di = New-Object IO.DriveInfo($tempRoot)
    $needBytes = [uint64]$isoInfo.InstallImageBytes + (1GB)
    if ([uint64]$di.AvailableFreeSpace -lt $needBytes) {
        $msg = "Insufficient free space on TEMP drive $tempRoot for ESD export (need $([Math]::Round($needBytes / 1GB, 1)) GiB)."
        Write-Host "REFUSED: $msg"
        Write-JsonOut ([pscustomobject]@{ Ok = $false; RefusalCode = 'temp-space'; Refusal = $msg })
        exit 3
    }
}

# TOCTOU identity re-verify right before Clear-Disk.
$freshDisk = @(Get-AllDisks) | Where-Object { $_.DiskNumber -eq $DiskNumber } | Select-Object -First 1
$mismatch = $null
if (-not [AmdgpuWddm.NagiUsbDiskPolicy]::VerifyDiskUnchanged($targetDisk, $freshDisk, [ref]$mismatch)) {
    Write-JsonOut ([pscustomobject]@{ Ok = $false; RefusalCode = 'disk-toctou'; Refusal = "TOCTOU safety refusal before erase: $mismatch" })
    throw "TOCTOU safety refusal before erase: $mismatch"
}
$recheck = [AmdgpuWddm.NagiUsbDiskPolicy]::ValidateTarget($freshDisk, [bool]$AllowLargeUsb)
if (-not $recheck.Ok) {
    Write-JsonOut ([pscustomobject]@{ Ok = $false; RefusalCode = $recheck.RefusalCode; Refusal = $recheck.Refusal })
    throw "Pre-erase validation refusal: $($recheck.Refusal)"
}

# BLOCKER-2: Guard Clear-Disk on RAW disks; use -UseMaximumSize on sticks < 32 GiB and 32 GiB - 1 MiB on >= 32 GiB.
Write-Host "NAGI-PROGRESS:10:format"
Write-Host "Erasing and formatting Disk $DiskNumber (MBR FAT32 LBA)..."
if ($null -ne $TestHooks -and $TestHooks.ContainsKey('FormatUsb')) {
    $usbRoot = & $TestHooks['FormatUsb'] $freshDisk $plan
} else {
    if ($freshDisk.PartitionStyle -ine 'RAW') {
        Clear-Disk -Number $DiskNumber -RemoveData -RemoveOEM -Confirm:$false -ErrorAction Stop
    }
    Initialize-Disk -Number $DiskNumber -PartitionStyle MBR -ErrorAction Stop
    if ($plan.UseMaximumSize) {
        $part = New-Partition -DiskNumber $DiskNumber -UseMaximumSize -MbrType FAT32 -IsActive -AssignDriveLetter -ErrorAction Stop
    } else {
        $part = New-Partition -DiskNumber $DiskNumber -Size $plan.FormatPartitionBytes -MbrType FAT32 -IsActive -AssignDriveLetter -ErrorAction Stop
    }
    Format-Volume -Partition $part -FileSystem FAT32 -NewFileSystemLabel ([AmdgpuWddm.NagiUsbConstants]::UsbVolumeLabel) -Confirm:$false -ErrorAction Stop | Out-Null
    $usbRoot = "$($part.DriveLetter):\"
}

# Mount ISO (tracking whether we mounted it) and copy files onto the FAT32 USB volume.
$mountedByUsLive = $false
$isoFullLive = (Resolve-Path -LiteralPath $IsoPath).Path
$isoRoot = ''
try {
    if (Test-Path -LiteralPath $isoFullLive -PathType Container) {
        $isoRoot = $isoFullLive
    } else {
        $mLive = Mount-IsoTracked $isoFullLive
        $isoRoot = $mLive.Root
        $mountedByUsLive = $mLive.MountedByUs
    }

    Write-Host "NAGI-PROGRESS:25:copy-iso"
    Write-Host "Copying ISO files to $usbRoot ..."
    $excludeInstall = ($plan.ImageCopyMode -eq [AmdgpuWddm.NagiUsbImageCopyMode]::SplitWim -or
                       $plan.ImageCopyMode -eq [AmdgpuWddm.NagiUsbImageCopyMode]::ExportAndSplitEsd)
    # MUST-FIX-5: Use 'X:\.' instead of bare 'X:' for robocopy so root is always copied, never per-drive CWD.
    $rcArgs = @((Format-RobocopyPath $isoRoot), (Format-RobocopyPath $usbRoot), '/E', '/R:1', '/W:1', '/NFL', '/NDL', '/NP')
    if ($excludeInstall) { $rcArgs += @('/XF', 'install.wim', 'install.esd') }
    & robocopy.exe @rcArgs | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "robocopy ISO copy failed (exit $LASTEXITCODE)" }

    $usbSources = Join-Path $usbRoot 'sources'
    New-Item -ItemType Directory -Force -Path $usbSources | Out-Null

    if ($plan.ImageCopyMode -eq [AmdgpuWddm.NagiUsbImageCopyMode]::SplitWim) {
        $srcWim = Join-Path $isoRoot 'sources\install.wim'
        $dstSwm = Join-Path $usbSources 'install.swm'
        Write-Host "NAGI-PROGRESS:55:split-image"
        Write-Host "Splitting >4 GiB install.wim into $($plan.SplitChunkMb) MB .swm chunks..."
        & dism.exe /Split-Image ("/ImageFile:" + $srcWim) ("/SWMFile:" + $dstSwm) ("/FileSize:" + $plan.SplitChunkMb)
        if ($LASTEXITCODE -ne 0) { throw "dism /Split-Image failed (exit $LASTEXITCODE)" }
    } elseif ($plan.ImageCopyMode -eq [AmdgpuWddm.NagiUsbImageCopyMode]::ExportAndSplitEsd) {
        $srcEsd = Join-Path $isoRoot 'sources\install.esd'
        $tmpWim = Join-Path $env:TEMP ("nagi-usb-export-" + [Guid]::NewGuid().ToString('N') + '.wim')
        try {
            Write-Host "NAGI-PROGRESS:55:split-image"
            Write-Host "Exporting >4 GiB install.esd to temporary WIM for supported editions..."
            foreach ($ed in $plan.SupportedEditions) {
                & dism.exe /Export-Image ("/SourceImageFile:" + $srcEsd) ("/SourceIndex:" + $ed.Index) ("/DestinationImageFile:" + $tmpWim) /Compress:max /CheckIntegrity
                if ($LASTEXITCODE -ne 0) { throw "dism /Export-Image failed for index $($ed.Index) (exit $LASTEXITCODE)" }
            }
            $dstSwm = Join-Path $usbSources 'install.swm'
            Write-Host "Splitting exported WIM into $($plan.SplitChunkMb) MB .swm chunks..."
            & dism.exe /Split-Image ("/ImageFile:" + $tmpWim) ("/SWMFile:" + $dstSwm) ("/FileSize:" + $plan.SplitChunkMb)
            if ($LASTEXITCODE -ne 0) { throw "dism /Split-Image failed (exit $LASTEXITCODE)" }
        } finally {
            if (Test-Path -LiteralPath $tmpWim) { Remove-Item -LiteralPath $tmpWim -Force -ErrorAction SilentlyContinue }
        }
    }

    # USB boot layout: copy ISO \efi\boot\bootx64.efi -> \EFI\Microsoft\Boot\bootmgfw.efi,
    # install signed bc250-stage.efi as \EFI\Boot\bootx64.efi + ESLs + USB bc250-stage.cfg.
    Write-Host "NAGI-PROGRESS:80:stage-efi"
    $usbMsBootDir = Join-Path $usbRoot 'EFI\Microsoft\Boot'
    $usbEfiBootDir = Join-Path $usbRoot 'EFI\Boot'
    New-Item -ItemType Directory -Force -Path $usbMsBootDir, $usbEfiBootDir | Out-Null
    Copy-Item -LiteralPath (Join-Path $isoRoot 'efi\boot\bootx64.efi') -Destination (Join-Path $usbMsBootDir 'bootmgfw.efi') -Force
    Copy-Item -LiteralPath $payload.StageFilePath -Destination (Join-Path $usbEfiBootDir 'bootx64.efi') -Force
    Copy-Item -LiteralPath $payload.PkEslPath -Destination (Join-Path $usbEfiBootDir 'pk.esl') -Force
    Copy-Item -LiteralPath $payload.KekEslPath -Destination (Join-Path $usbEfiBootDir 'kek.esl') -Force
    Copy-Item -LiteralPath $payload.DbEslPath -Destination (Join-Path $usbEfiBootDir 'db.esl') -Force
    Copy-Item -LiteralPath $payload.DbxEslPath -Destination (Join-Path $usbEfiBootDir 'dbx.esl') -Force
    [IO.File]::WriteAllText((Join-Path $usbEfiBootDir 'bc250-stage.cfg'), $plan.UsbStageCfgText, [Text.Encoding]::ASCII)

    # Stage \nagi-usb\efi\* (NVMe payload + CKS policy), nagi-winpe.exe, winpe-launch.cmd, nagi-usb.json, autounattend.xml.
    $usbPayloadDir = Join-Path $usbRoot 'nagi-usb'
    $usbPayloadEfi = Join-Path $usbRoot 'nagi-usb\efi'
    New-Item -ItemType Directory -Force -Path $usbPayloadDir, $usbPayloadEfi | Out-Null
    Copy-Item -LiteralPath $payload.StageFilePath -Destination (Join-Path $usbPayloadEfi 'bc250-stage.efi') -Force
    Copy-Item -LiteralPath $payload.PkEslPath -Destination (Join-Path $usbPayloadEfi 'pk.esl') -Force
    Copy-Item -LiteralPath $payload.KekEslPath -Destination (Join-Path $usbPayloadEfi 'kek.esl') -Force
    Copy-Item -LiteralPath $payload.DbEslPath -Destination (Join-Path $usbPayloadEfi 'db.esl') -Force
    Copy-Item -LiteralPath $payload.DbxEslPath -Destination (Join-Path $usbPayloadEfi 'dbx.esl') -Force
    Copy-Item -LiteralPath $payload.CksPolicyPath -Destination (Join-Path $usbPayloadEfi $plan.CksPolicyFileName) -Force
    [IO.File]::WriteAllText((Join-Path $usbPayloadEfi 'bc250-stage.cfg'), $plan.NvmeStageCfgText, [Text.Encoding]::ASCII)
    [IO.File]::WriteAllText((Join-Path $usbPayloadEfi 'bc250-stage.json'), $plan.NvmeStageMetadataJson, (New-Object Text.UTF8Encoding($false)))

    Copy-Item -LiteralPath $WinPeExe -Destination (Join-Path $usbPayloadDir 'nagi-winpe.exe') -Force
    Copy-Item -LiteralPath $winPeLauncher -Destination (Join-Path $usbPayloadDir 'winpe-launch.cmd') -Force
    [IO.File]::WriteAllText((Join-Path $usbPayloadDir 'nagi-usb.json'), $plan.ManifestJson, (New-Object Text.UTF8Encoding($false)))
    [IO.File]::WriteAllText((Join-Path $usbRoot 'autounattend.xml'), $plan.AutounattendXml, (New-Object Text.UTF8Encoding($false)))

    if (-not [string]::IsNullOrWhiteSpace($PackageDir) -and (Test-Path -LiteralPath $PackageDir -PathType Container)) {
        Write-Host "NAGI-PROGRESS:90:stage-driver"
        $dstPkg = Join-Path $usbRoot 'nagi-usb\amdgpu-wddm-setup'
        New-Item -ItemType Directory -Force -Path $dstPkg | Out-Null
        & robocopy.exe (Format-RobocopyPath $PackageDir) (Format-RobocopyPath $dstPkg) /E /R:1 /W:1 /NFL /NDL /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "robocopy driver package copy failed (exit $LASTEXITCODE)" }
    }

    Write-Host "NAGI-PROGRESS:100:done"
    Write-Host "Nagi Windows 11 Installer USB created successfully on $usbRoot (Disk $DiskNumber)."
    Write-JsonOut ([pscustomobject]@{ Ok = $true; UsbRoot = $usbRoot; DiskNumber = $DiskNumber })
    exit 0
} finally {
    if ($mountedByUsLive) {
        Dismount-DiskImage -ImagePath $isoFullLive -ErrorAction SilentlyContinue | Out-Null
    }
}
