# Nagi USB Windows 11 Installer Builder CLI (docs/design/nagi-usb-installer.md).
# Pure ASCII Windows PowerShell 5.1 compatible.
#
# Single supported trust policy: Nagi EFI + Secure Boot + CKS + TPM 2.0 + 8C/16T + IOMMU
# for Windows 11 Pro / Enterprise / Education / Pro for Workstations / IoT Enterprise (24H2+).
# Windows Test Mode and Windows 11 Home editions are refused.
#
# Examples:
#   powershell -File tools\win\nagi-usb\New-NagiUsb.ps1 -ListUsb
#   powershell -File tools\win\nagi-usb\New-NagiUsb.ps1 -InspectIso -IsoPath D:\Win11_24H2.iso -EfiKitDir D:\efi
#   powershell -File tools\win\nagi-usb\New-NagiUsb.ps1 -IsoPath D:\Win11_24H2.iso -DiskNumber 2 -EfiKitDir D:\efi -PackageDir D:\pkg -WinPeExe D:\nagi-winpe.exe -DryRun
#   powershell -File tools\win\nagi-usb\New-NagiUsb.ps1 -IsoPath D:\Win11_24H2.iso -DiskNumber 2 -EfiKitDir D:\efi -PackageDir D:\pkg -WinPeExe D:\nagi-winpe.exe -ConfirmErase
[CmdletBinding()]
param(
    [switch]$ListUsb,
    [switch]$InspectIso,
    [string]$IsoPath = '',
    [int]$DiskNumber = -1,
    [string]$EfiKitDir = '',
    [string]$PackageDir = '',
    [string]$WinPeExe = '',
    [switch]$AllowLargeUsb,
    [switch]$DryRun,
    [switch]$ConfirmErase,
    [string]$JsonOut = '',
    [hashtable]$TestHooks = $null
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = (Resolve-Path (Join-Path $here '..\..\..')).Path
$efiStageCs = Join-Path $repo 'tools\release\installer\EfiStage.cs'
$nagiUsbCs = Join-Path $here 'NagiUsb.cs'

function Ensure-NagiUsbTypes {
    if (-not ('AmdgpuWddm.NagiUsbPlanner' -as [type])) {
        Add-Type -Path @($efiStageCs, $nagiUsbCs) -ReferencedAssemblies @('System.Core', 'System.Security') -ErrorAction Stop
    }
}

function Invoke-Hook([string]$Name, [object[]]$ArgsList) {
    if ($null -ne $TestHooks -and $TestHooks.ContainsKey($Name)) {
        return & $TestHooks[$Name] @ArgsList
    }
    return $null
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

function Load-EfiPayload([string]$KitDir) {
    if ([string]::IsNullOrWhiteSpace($KitDir) -or -not (Test-Path -LiteralPath $KitDir -PathType Container)) {
        return $null
    }
    $p = New-Object AmdgpuWddm.EfiStagePayload
    $p.Version = '39v5'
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
        throw "dism /Get-WimInfo failed for $ImageFile (exit $LASTEXITCODE)"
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
                if ([string]$r -match '^\s*Version\s*:\s*(\d+\.\d+\.\d+(?:\.\d+)?)\s*$') {
                    $ed.Version = $Matches[1]
                    $ed.BuildNumber = [AmdgpuWddm.NagiUsbEditionPolicy]::ParseBuildNumber($ed.Version)
                }
            }
        }
        $refusal = $null
        $ed.CksSupported = [AmdgpuWddm.NagiUsbEditionPolicy]::EvaluateEdition($ed.Name, $ed.BuildNumber, [ref]$refusal)
        $ed.RefusalReason = $refusal
    }
    return $list
}

function Inspect-IsoSource([string]$PathToIso, [string]$DbEslPath) {
    if ($null -ne $TestHooks -and $TestHooks.ContainsKey('InspectIso')) {
        return & $TestHooks['InspectIso'] $PathToIso $DbEslPath
    }
    if ([string]::IsNullOrWhiteSpace($PathToIso) -or -not (Test-Path -LiteralPath $PathToIso)) {
        throw "ISO path not found: $PathToIso"
    }
    $mounted = $false
    $root = ''
    try {
        if (Test-Path -LiteralPath $PathToIso -PathType Container) {
            $root = (Resolve-Path -LiteralPath $PathToIso).Path
        } else {
            $img = Mount-DiskImage -ImagePath (Resolve-Path -LiteralPath $PathToIso).Path -PassThru -ErrorAction Stop
            $mounted = $true
            $vol = ($img | Get-Volume | Select-Object -First 1)
            if ($null -eq $vol -or [string]::IsNullOrWhiteSpace($vol.DriveLetter)) {
                throw "Mounted ISO has no drive letter."
            }
            $root = "$($vol.DriveLetter):\"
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
        if ($mounted) {
            Dismount-DiskImage -ImagePath (Resolve-Path -LiteralPath $PathToIso).Path -ErrorAction SilentlyContinue | Out-Null
        }
    }
}

function Test-IsAdmin {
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
            Eligible = $val.Ok
            Refusal = $val.Refusal
            UniqueId = $d.UniqueId
            SerialNumber = $d.SerialNumber
        }
        $rows += $row
        $status = if ($val.Ok) { "OK (FAT32 cap $([Math]::Round($val.Fat32PartitionBytes / 1GB, 1)) GiB)" } else { "REFUSED: $($val.Refusal)" }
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
                Index = $_.Index; Name = $_.Name; Version = $_.Version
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
if ($null -eq $targetDisk) { throw "Disk $DiskNumber not found." }

$payload = Load-EfiPayload $EfiKitDir
if ($null -eq $payload) { throw "EFI kit directory missing or invalid: $EfiKitDir" }

$isoInfo = Inspect-IsoSource $IsoPath $payload.DbEslPath
$plan = [AmdgpuWddm.NagiUsbPlanner]::BuildPlan($targetDisk, $isoInfo, $payload, [bool]$AllowLargeUsb)

if (-not $plan.Ok) {
    Write-Host "REFUSED: $($plan.Refusal)"
    Write-JsonOut ([pscustomobject]@{ Ok = $false; Refusal = $plan.Refusal })
    exit 3
}

Write-Host "=== Nagi USB Windows 11 Installer Plan ==="
Write-Host "Target: $($targetDisk.FormatLabel())"
Write-Host "FAT32 partition size: $([Math]::Round($plan.Fat32PartitionBytes / 1GB, 2)) GiB (MBR type 0x0C)"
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
        ImageCopyMode = [string]$plan.ImageCopyMode
        CksPolicyFileName = $plan.CksPolicyFileName
        SupportedEditionCount = $plan.SupportedEditions.Count
        RefusedEditionCount = $plan.RefusedEditions.Count
        Steps = @($plan.Steps)
    })
    exit 0
}

if (-not (Test-IsAdmin)) {
    throw "Administrator privileges are required to format USB Disk $DiskNumber."
}
if (-not $ConfirmErase) {
    throw "Refusing to erase Disk $DiskNumber without -ConfirmErase."
}
if ([string]::IsNullOrWhiteSpace($WinPeExe) -or -not (Test-Path -LiteralPath $WinPeExe -PathType Leaf)) {
    throw "WinPE deployer binary not found (-WinPeExe): $WinPeExe"
}
$winPeLauncher = Join-Path $here 'winpe\winpe-launch.cmd'
if (-not (Test-Path -LiteralPath $winPeLauncher -PathType Leaf)) {
    throw "WinPE launcher script not found: $winPeLauncher"
}

# TOCTOU identity re-verify right before Clear-Disk.
$freshDisk = @(Get-AllDisks) | Where-Object { $_.DiskNumber -eq $DiskNumber } | Select-Object -First 1
$mismatch = $null
if (-not [AmdgpuWddm.NagiUsbDiskPolicy]::VerifyDiskUnchanged($targetDisk, $freshDisk, [ref]$mismatch)) {
    throw "TOCTOU safety refusal before erase: $mismatch"
}
$recheck = [AmdgpuWddm.NagiUsbDiskPolicy]::ValidateTarget($freshDisk, [bool]$AllowLargeUsb)
if (-not $recheck.Ok) {
    throw "Pre-erase validation refusal: $($recheck.Refusal)"
}

# Format USB stick: MBR type 0x0C FAT32 LBA capped at min(diskSize, 32 GiB).
Write-Host "Erasing and formatting Disk $DiskNumber (MBR FAT32 LBA)..."
if ($null -ne $TestHooks -and $TestHooks.ContainsKey('FormatUsb')) {
    $usbRoot = & $TestHooks['FormatUsb'] $freshDisk $plan
} else {
    Clear-Disk -Number $DiskNumber -RemoveData -RemoveOEM -Confirm:$false -ErrorAction Stop
    Initialize-Disk -Number $DiskNumber -PartitionStyle MBR -ErrorAction Stop
    $partSizeBytes = $plan.Fat32PartitionBytes
    if ($partSizeBytes -ge [AmdgpuWddm.NagiUsbConstants]::MaxFat32PartitionBytes) {
        # Keep 1 MiB below 32 GiB exact ceiling for Windows FAT32 formatter compatibility.
        $partSizeBytes = [AmdgpuWddm.NagiUsbConstants]::MaxFat32PartitionBytes - (1MB)
    }
    $part = New-Partition -DiskNumber $DiskNumber -Size $partSizeBytes -MbrType FAT32 -IsActive -AssignDriveLetter -ErrorAction Stop
    Format-Volume -Partition $part -FileSystem FAT32 -NewFileSystemLabel ([AmdgpuWddm.NagiUsbConstants]::UsbVolumeLabel) -Confirm:$false -ErrorAction Stop | Out-Null
    $usbRoot = "$($part.DriveLetter):\"
}

# Mount ISO and copy files onto the FAT32 USB volume.
$mountedLive = $false
$isoRoot = ''
try {
    if (Test-Path -LiteralPath $IsoPath -PathType Container) {
        $isoRoot = (Resolve-Path -LiteralPath $IsoPath).Path
    } else {
        $img = Mount-DiskImage -ImagePath (Resolve-Path -LiteralPath $IsoPath).Path -PassThru -ErrorAction Stop
        $mountedLive = $true
        $vol = ($img | Get-Volume | Select-Object -First 1)
        $isoRoot = "$($vol.DriveLetter):\"
    }

    Write-Host "Copying ISO files to $usbRoot ..."
    $excludeInstall = ($plan.ImageCopyMode -eq [AmdgpuWddm.NagiUsbImageCopyMode]::SplitWim -or
                       $plan.ImageCopyMode -eq [AmdgpuWddm.NagiUsbImageCopyMode]::ExportAndSplitEsd)
    $rcArgs = @($isoRoot.TrimEnd('\'), $usbRoot.TrimEnd('\'), '/E', '/R:1', '/W:1', '/NFL', '/NDL', '/NP')
    if ($excludeInstall) { $rcArgs += @('/XF', 'install.wim', 'install.esd') }
    & robocopy.exe @rcArgs | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "robocopy ISO copy failed (exit $LASTEXITCODE)" }

    $usbSources = Join-Path $usbRoot 'sources'
    New-Item -ItemType Directory -Force -Path $usbSources | Out-Null

    if ($plan.ImageCopyMode -eq [AmdgpuWddm.NagiUsbImageCopyMode]::SplitWim) {
        $srcWim = Join-Path $isoRoot 'sources\install.wim'
        $dstSwm = Join-Path $usbSources 'install.swm'
        Write-Host "Splitting >4 GiB install.wim into $($plan.SplitChunkMb) MB .swm chunks..."
        & dism.exe /Split-Image ("/ImageFile:" + $srcWim) ("/SWMFile:" + $dstSwm) ("/FileSize:" + $plan.SplitChunkMb)
        if ($LASTEXITCODE -ne 0) { throw "dism /Split-Image failed (exit $LASTEXITCODE)" }
    } elseif ($plan.ImageCopyMode -eq [AmdgpuWddm.NagiUsbImageCopyMode]::ExportAndSplitEsd) {
        $srcEsd = Join-Path $isoRoot 'sources\install.esd'
        $tmpWim = Join-Path $env:TEMP ("nagi-usb-export-" + [Guid]::NewGuid().ToString('N') + '.wim')
        try {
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
        $dstPkg = Join-Path $usbRoot 'nagi-usb\amdgpu-wddm-setup'
        New-Item -ItemType Directory -Force -Path $dstPkg | Out-Null
        & robocopy.exe $PackageDir.TrimEnd('\') $dstPkg.TrimEnd('\') /E /R:1 /W:1 /NFL /NDL /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "robocopy driver package copy failed (exit $LASTEXITCODE)" }
    }

    Write-Host "Nagi Windows 11 Installer USB created successfully on $usbRoot (Disk $DiskNumber)."
    Write-JsonOut ([pscustomobject]@{ Ok = $true; UsbRoot = $usbRoot; DiskNumber = $DiskNumber })
    exit 0
} finally {
    if ($mountedLive) {
        Dismount-DiskImage -ImagePath (Resolve-Path -LiteralPath $IsoPath).Path -ErrorAction SilentlyContinue | Out-Null
    }
}
