# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Offline Windows PowerShell 5.1 tests of the write phase of New-NagiUsb.ps1.
#
#   powershell.exe -NoProfile -ExecutionPolicy Bypass -File format-step-tests.ps1 `
#       -CliScript <New-NagiUsb.ps1> -KitDir <efi kit fixture> -Out <dir> -EfiStageCs <path> -NagiUsbCs <path>
#
# No storage cmdlet of this PC runs here. Every disk operation comes from the injected TestHooks DiskOps table,
# so these tests exercise the decision code of the builder and not a hook that replaces it.
# The injected stick refuses Initialize-Disk on a disk that is not RAW, which is what a removable stick does.
param(
    [Parameter(Mandatory)][string]$CliScript,
    [Parameter(Mandatory)][string]$KitDir,
    [Parameter(Mandatory)][string]$Out,
    [Parameter(Mandatory)][string]$EfiStageCs,
    [Parameter(Mandatory)][string]$NagiUsbCs
)

$ErrorActionPreference = 'Stop'
Add-Type -Path @($EfiStageCs, $NagiUsbCs) -ReferencedAssemblies @('System.Core', 'System.Security')

$script:Passed = 0
$script:Failed = 0

function Check([bool]$Condition, [string]$Name) {
    if ($Condition) { $script:Passed++; Write-Host "  PASS $Name" }
    else { $script:Failed++; Write-Host "  FAIL $Name" }
}

# ---- Injected stick model -------------------------------------------------------------------------------------

# Style   : the partition style Get-Disk reports now.
# Parts   : how many partitions Get-Partition reports now.
# ClearStyle / ClearParts : what Clear-Disk leaves behind. A removable stick does not promise RAW.
# InitializeError / InitializeStyle : the error Initialize-Disk gives, and the partition style the disk shows
#           after it. A removable stick answers "already initialized" while Get-Disk still reports RAW: the
#           first read was stale, and the next read gives MBR.
# LetterDelayReads : how many read-backs of the new partition report no drive letter. 99 means never.
# UsedDrives : what GetLogicalDrives reports. A card reader with no card is in this list, and Test-Path is
#           false for it, which is why the free letter comes from this list and not from Test-Path.
function New-FakeStick([hashtable]$Options) {
    $m = @{
        Number = 2
        Style = 'MBR'
        Parts = 1
        ClearStyle = 'RAW'
        ClearParts = 0
        ClearError = ''
        InitializeError = ''
        InitializeStyle = ''
        SetStyleError = ''
        FormatError = ''
        NewPartitionError = ''
        Letter = 'E'
        LetterDelayReads = 0
        UsedDrives = @('C:\', 'D:\', 'E:\')
        AssignedLetter = ''
        Reads = 0
        Calls = (New-Object System.Collections.Generic.List[string])
    }
    if ($null -ne $Options) { foreach ($k in @($Options.Keys)) { $m[$k] = $Options[$k] } }
    return $m
}

function New-FakeDiskOps([hashtable]$M) {
    return @{
        GetDisk = {
            param([int]$n)
            $M.Calls.Add('GetDisk')
            [pscustomobject]@{ Number = $n; PartitionStyle = $M.Style }
        }.GetNewClosure()

        GetPartitions = {
            param([int]$n)
            $M.Calls.Add('GetPartitions')
            if ($M.Parts -le 0) { return @() }
            return @(1..$M.Parts | ForEach-Object { [pscustomobject]@{ PartitionNumber = $_ } })
        }.GetNewClosure()

        ClearDisk = {
            param([int]$n)
            $M.Calls.Add('ClearDisk')
            if ($M.ClearError) { throw $M.ClearError }
            $M.Style = $M.ClearStyle
            $M.Parts = $M.ClearParts
        }.GetNewClosure()

        InitializeDisk = {
            param([int]$n)
            $M.Calls.Add('InitializeDisk')
            if ($M.InitializeError) {
                if ($M.InitializeStyle) { $M.Style = $M.InitializeStyle }
                throw $M.InitializeError
            }
            if ($M.Style -ne 'RAW') { throw 'The disk has already been initialized.' }
            $M.Style = 'MBR'
        }.GetNewClosure()

        SetDiskStyle = {
            param([int]$n)
            $M.Calls.Add('SetDiskStyle')
            if ($M.SetStyleError) { throw $M.SetStyleError }
            if ($M.Parts -gt 0) { throw 'The disk still holds partitions.' }
            $M.Style = 'MBR'
        }.GetNewClosure()

        RemovePartition = {
            param([int]$n, [int]$pn)
            $M.Calls.Add('RemovePartition')
            if ($M.Parts -gt 0) { $M.Parts = $M.Parts - 1 }
        }.GetNewClosure()

        NewPartition = {
            param([int]$n, [uint64]$size, [bool]$useMax)
            $M.Calls.Add("NewPartition:useMax=$useMax,size=$size")
            if ($M.NewPartitionError) { throw $M.NewPartitionError }
            if ($M.Style -ne 'MBR') { throw "Cannot create a partition on a disk with partition style $($M.Style)." }
            $M.Parts = 1
            $M.Reads = 0
            # Windows returns the new partition before the mount manager has given it a drive letter.
            [pscustomobject]@{ PartitionNumber = 1; DriveLetter = [char]0 }
        }.GetNewClosure()

        GetPartition = {
            param([int]$n, [int]$pn)
            $M.Calls.Add('GetPartition')
            $M.Reads = $M.Reads + 1
            $letter = [char]0
            if ($M.AssignedLetter) { $letter = $M.AssignedLetter }
            elseif ($M.Reads -gt $M.LetterDelayReads) { $letter = $M.Letter }
            [pscustomobject]@{ PartitionNumber = $pn; DriveLetter = $letter }
        }.GetNewClosure()

        SetDriveLetter = {
            param([int]$n, [int]$pn, [string]$letter)
            $M.Calls.Add("SetDriveLetter:$letter")
            $M.AssignedLetter = $letter
        }.GetNewClosure()

        GetUsedDriveLetters = {
            $M.Calls.Add('GetUsedDriveLetters')
            return @($M.UsedDrives)
        }.GetNewClosure()

        FormatVolume = {
            param($partition, [string]$label)
            $M.Calls.Add("FormatVolume:$label")
            if ($M.FormatError) { throw $M.FormatError }
        }.GetNewClosure()

        TestRoot = { param([string]$root) $M.Calls.Add("TestRoot:$root"); return $true }.GetNewClosure()

        Wait = { param([int]$ms) }.GetNewClosure()
    }
}

function Make-Iso {
    $iso = New-Object AmdgpuWddm.NagiUsbIsoInfo
    $iso.IsoPath = 'X:\Win11_24H2.iso'
    $iso.BootEfiPath = 'X:\efi\boot\bootx64.efi'
    $iso.InstallImagePath = 'X:\sources\install.wim'
    $iso.InstallImageKind = [AmdgpuWddm.NagiUsbImageKind]::Wim
    $iso.InstallImageBytes = 5GB
    $iso.BootloaderTrustChecked = $true
    $iso.BootloaderTrustedByDb = $true
    $iso.BootloaderTrustDetail = 'ok'
    $e = New-Object AmdgpuWddm.NagiUsbEditionInfo
    $e.Index = 1; $e.Name = 'Windows 11 Pro'; $e.Version = '10.0.26100.1742'; $e.BuildNumber = 26100
    $ref = $null
    $e.CksSupported = [AmdgpuWddm.NagiUsbEditionPolicy]::EvaluateEdition('Windows 11 Pro', 26100, [ref]$ref)
    $e.RefusalReason = $ref
    $iso.Editions.Add($e)
    return $iso
}

function Make-UsbDisk([int]$n) {
    $d = New-Object AmdgpuWddm.NagiUsbDiskInfo
    $d.DiskNumber = $n; $d.FriendlyName = "TestStick-$n"; $d.BusType = 'USB'
    $d.SizeBytes = 64 * [AmdgpuWddm.NagiUsbConstants]::GiB
    $d.UniqueId = "UID-$n"; $d.SerialNumber = "SN-$n"; $d.IsOsDisk = $false; $d.PartitionStyle = 'MBR'
    return $d
}

# A live build with every disk operation injected. The fixture ISO path does not exist on this PC, so the run
# always stops in the copy step; a run that reaches that step proves the format step finished.
function Invoke-Build([hashtable]$M, [string]$Name) {
    $jsonPath = Join-Path $Out "build-$Name.json"
    if (Test-Path -LiteralPath $jsonPath) { Remove-Item -LiteralPath $jsonPath -Force }
    $hooks = @{
        GetDisks = { @((Make-UsbDisk 2)) }
        InspectIso = { param($p, $db) Make-Iso }
        IsAdmin = { $true }
        DiskOps = (New-FakeDiskOps $M)
    }
    # A builder that reports every write-phase failure never throws out of the script: it writes its JSON and
    # exits. The catch keeps one broken case from stopping the whole suite, and records the escaped error.
    $output = @()
    $exit = -1
    $escaped = ''
    try {
        # Every stream, because the builder reports the state of the disk with Write-Host and the log file the
        # host writes holds that console output.
        $output = @(& $CliScript -IsoPath 'X:\Win11_24H2.iso' -DiskNumber 2 -EfiKitDir $KitDir `
            -WinPeExe $script:FakeWinPe -ConfirmErase -JsonOut $jsonPath -TestHooks $hooks *>&1 |
            ForEach-Object { [string]$_ })
        $exit = $LASTEXITCODE
    } catch {
        $escaped = [string]$_
    }
    $json = $null
    if (Test-Path -LiteralPath $jsonPath) { $json = Get-Content -LiteralPath $jsonPath -Raw | ConvertFrom-Json }
    return [pscustomobject]@{ Exit = $exit; Json = $json; Output = ($output -join "`n"); Escaped = $escaped }
}

# ---- Fixtures -------------------------------------------------------------------------------------------------

New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path -LiteralPath $Out).Path
$script:FakeWinPe = Join-Path $Out 'nagi-winpe.exe'
[IO.File]::WriteAllBytes($script:FakeWinPe, [Text.Encoding]::ASCII.GetBytes('MZ'))
# The builder needs winpe-launch.cmd beside itself or under winpe\; the repository copy is used as it stands.

Write-Host 'format-step-tests.ps1'

# ---- 1. Start states the format step must handle --------------------------------------------------------------

# 1a. The common stick: MBR with one partition, and Clear-Disk leaves it RAW.
$m = New-FakeStick @{ Style = 'MBR'; Parts = 1; ClearStyle = 'RAW'; ClearParts = 0 }
$r = Invoke-Build $m 'mbr-clean'
Check ($r.Json -ne $null) '1a MBR stick: the run writes its JSON'
Check ($r.Json.FailedStep -eq 'copy-iso') '1a MBR stick: the format step finished and the copy step is the one that stops'
Check ($r.Json.UsbRoot -eq 'E:\') '1a MBR stick: the formatted volume root is reported'
Check (($m.Calls -join ',').Contains('ClearDisk')) '1a MBR stick: Clear-Disk runs'
Check (($m.Calls -join ',').Contains('InitializeDisk')) '1a MBR stick: Initialize-Disk runs on the RAW disk'

# 1b. A RAW stick with no partitions: nothing to clear.
$m = New-FakeStick @{ Style = 'RAW'; Parts = 0 }
$r = Invoke-Build $m 'raw'
Check ($r.Json.FailedStep -eq 'copy-iso') '1b RAW stick: the format step finishes'
Check (-not ($m.Calls -join ',').Contains('ClearDisk')) '1b RAW stick: Clear-Disk is not called on a clean RAW disk'
Check (($m.Calls -join ',').Contains('InitializeDisk')) '1b RAW stick: Initialize-Disk runs'

# 1c. A GPT stick whose partition style does not go back to RAW after Clear-Disk.
$m = New-FakeStick @{ Style = 'GPT'; Parts = 2; ClearStyle = 'GPT'; ClearParts = 0 }
$r = Invoke-Build $m 'gpt-stays-gpt'
Check ($r.Json.FailedStep -eq 'copy-iso') '1c GPT stick that stays GPT: the format step finishes'
Check (($m.Calls -join ',').Contains('SetDiskStyle')) '1c GPT stick that stays GPT: the style is set to MBR instead of initialised'
Check ($m.Style -eq 'MBR') '1c GPT stick that stays GPT: the disk ends up MBR'

# 1d. An MBR stick that stays MBR after Clear-Disk: Initialize-Disk would refuse.
$m = New-FakeStick @{ Style = 'MBR'; Parts = 1; ClearStyle = 'MBR'; ClearParts = 0 }
$r = Invoke-Build $m 'mbr-stays-mbr'
Check ($r.Json.FailedStep -eq 'copy-iso') '1d MBR stick that stays MBR: the format step finishes'
Check (-not ($m.Calls -join ',').Contains('InitializeDisk')) '1d MBR stick that stays MBR: Initialize-Disk is not called'

# 1e. Clear-Disk leaves a partition behind.
$m = New-FakeStick @{ Style = 'MBR'; Parts = 1; ClearStyle = 'MBR'; ClearParts = 1 }
$r = Invoke-Build $m 'mbr-leftover'
Check ($r.Json.FailedStep -eq 'copy-iso') '1e leftover partition: the format step finishes'
Check (($m.Calls -join ',').Contains('RemovePartition')) '1e leftover partition: the leftover partition is removed'

# 1f. Clear-Disk refuses on removable media; the partitions still go.
$m = New-FakeStick @{ Style = 'MBR'; Parts = 1; ClearError = 'The operation is not supported on removable media.' }
$r = Invoke-Build $m 'clear-refused'
Check ($r.Json.FailedStep -eq 'copy-iso') '1f Clear-Disk refused: the format step finishes through partition removal'
Check (($m.Calls -join ',').Contains('RemovePartition')) '1f Clear-Disk refused: the partitions are removed one by one'

# 1g. Initialize-Disk answers "already initialized" although Get-Disk reported RAW: the first read was stale.
# The next read of the partition style gives MBR, so the stick is ready and the build goes on.
$m = New-FakeStick @{ Style = 'RAW'; Parts = 0; InitializeError = 'The disk has already been initialized.'; InitializeStyle = 'MBR' }
$r = Invoke-Build $m 'init-stale-read'
Check ($r.Json.FailedStep -eq 'copy-iso') '1g stale RAW read: the format step finishes after Initialize-Disk refuses'
Check ($r.Output.Contains('already been initialized')) '1g stale RAW read: the answer of Initialize-Disk is kept in the output'

# ---- 2. The drive letter of the new partition -----------------------------------------------------------------

# 2a. Windows gives the letter only on a later read-back.
$m = New-FakeStick @{ LetterDelayReads = 3 }
$r = Invoke-Build $m 'letter-late'
Check ($r.Json.UsbRoot -eq 'E:\') '2a late drive letter: the builder waits for the letter instead of using the empty one'

# 2b. Windows never gives a letter: the builder assigns one.
$m = New-FakeStick @{ LetterDelayReads = 99 }
$r = Invoke-Build $m 'letter-never'
Check (($m.Calls -join ',').Contains('SetDriveLetter:F')) '2b no drive letter: a free letter is assigned'
Check ($r.Json.UsbRoot -eq 'F:\') '2b no drive letter: the assigned letter becomes the volume root'

# 2c. A drive letter with no media: the card reader at E: is a logical drive, and Test-Path for it is false.
# The free letter must come after it.
$m = New-FakeStick @{ LetterDelayReads = 99; UsedDrives = @('C:\', 'D:\', 'E:\') }
$r = Invoke-Build $m 'letter-empty-reader'
Check (($m.Calls -join ',').Contains('SetDriveLetter:F')) '2c drive with no media: its letter is not taken for the stick'
Check ($r.Json.UsbRoot -eq 'F:\') '2c drive with no media: the volume root is the first letter that is really free'

# 2d. Every letter from D to Z is in use: the builder says so instead of assigning a letter that is taken.
$m = New-FakeStick @{ LetterDelayReads = 99; UsedDrives = @([char[]](67..90) | ForEach-Object { "$($_):\" }) }
$r = Invoke-Build $m 'letter-none-free'
Check ($r.Json.RefusalCode -eq 'step-format') '2d no free letter: the refusal names the format step'
Check (([string]$r.Json.Error).Contains('free drive letter')) '2d no free letter: the error says that no letter is left'
Check (-not ($m.Calls -join ',').Contains('SetDriveLetter')) '2d no free letter: no letter is assigned'

# ---- 3. Every write-phase failure is reported with its step ---------------------------------------------------

# 3a. The format step itself.
$m = New-FakeStick @{ FormatError = 'The volume is write protected.' }
$r = Invoke-Build $m 'format-fails'
Check ($r.Escaped -eq '') '3a format failure: the builder does not throw out of its own script'
Check ($r.Json -ne $null) '3a format failure: the run still writes its JSON'
Check ($r.Json.Ok -eq $false) '3a format failure: Ok is false'
Check ($r.Json.RefusalCode -eq 'step-format') '3a format failure: the refusal code names the step'
Check ($r.Json.FailedStep -eq 'format') '3a format failure: FailedStep is the format step'
Check ($r.Json.Error -ne $null -and ([string]$r.Json.Error).Contains('write protected')) '3a format failure: the error text of the cmdlet is kept'
Check ($r.Exit -eq 4) '3a format failure: exit code 4'

# 3b. A disk that cannot take an MBR partition table.
$m = New-FakeStick @{ Style = 'GPT'; Parts = 0; ClearStyle = 'GPT'; ClearParts = 0; SetStyleError = 'The media is write protected.' }
$r = Invoke-Build $m 'style-fails'
Check ($r.Json.RefusalCode -eq 'step-format') '3b partition style failure: the refusal code names the format step'
Check (([string]$r.Json.Error).Contains('write protected')) '3b partition style failure: the error text is kept'

# 3b2. Initialize-Disk refuses and the partition style stays RAW: the stick really does not take MBR, and the
# refusal keeps both the message about the style and the answer of Initialize-Disk.
$m = New-FakeStick @{ Style = 'RAW'; Parts = 0; InitializeError = 'The media is write protected.' }
$r = Invoke-Build $m 'init-stays-raw'
Check ($r.Json.RefusalCode -eq 'step-format') '3b2 Initialize-Disk refused and RAW stays: the refusal names the format step'
Check (([string]$r.Json.Error).Contains('keeps partition style RAW')) '3b2 Initialize-Disk refused and RAW stays: the style message is kept'
Check (([string]$r.Json.Error).Contains('write protected')) '3b2 Initialize-Disk refused and RAW stays: the answer of Initialize-Disk is kept'

# 3c. The copy step, reached with a healthy stick.
$m = New-FakeStick
$r = Invoke-Build $m 'copy-fails'
Check ($r.Json.RefusalCode -eq 'step-copy-iso') '3c copy failure: the refusal code names the copy step'
Check (-not [string]::IsNullOrWhiteSpace([string]$r.Json.Error)) '3c copy failure: an error text is written'
Check ($r.Exit -eq 4) '3c copy failure: exit code 4'

# 3d. No refusal of the write phase is ever reported as unknown or left without a code.
Check ($r.Json -ne $null -and -not [string]::IsNullOrWhiteSpace([string]$r.Json.RefusalCode) -and
       ([string]$r.Json.RefusalCode).StartsWith('step-')) '3d every write-phase failure carries a step refusal code, never unknown'

Write-Host "format-step-tests.ps1: $script:Passed passed, $script:Failed failed"
if ($script:Failed -ne 0) { exit 1 }
exit 0
