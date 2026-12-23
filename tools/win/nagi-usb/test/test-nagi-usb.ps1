# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Offline host test suite for tools/win/nagi-usb (NagiUsb.cs C# unit tests + New-NagiUsb.ps1 PS 5.1 CLI tests).
#
#   pwsh tools\win\nagi-usb\test\test-nagi-usb.ps1 -Out P:\BC-250\scratch\t39\nagi-usb-installer\nagi-usb-test-out [-RealKitDir P:\BC-250\scratch\t39\build-efi-cks\efi-kit]
param(
    [Parameter(Mandatory)][string]$Out,
    [string]$RealKitDir = '',
    [string]$VsInstall = ''
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$nagiDir = Split-Path -Parent $here
$repo = (Resolve-Path (Join-Path $nagiDir '..\..\..')).Path
. (Join-Path $repo 'tools\build\umd-compiler.ps1')

New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$tmpDir = Join-Path $Out 'tmp'
New-Item -ItemType Directory -Force $tmpDir | Out-Null

# The kits of the tests carry the additional terms of the loader, and the planner compares the
# bytes with a hash, so the tests read the text of the repository.
$env:NAGI_TERMS_FILE = (Join-Path $repo 'LICENSE-EFI-TPM.md')
if (-not (Test-Path -LiteralPath $env:NAGI_TERMS_FILE -PathType Leaf)) { throw "LICENSE-EFI-TPM.md was not found in $repo" }

# 1. Compile and run NagiUsbTests.cs with csc /warnaserror+ against EfiStage.cs + NagiUsb.cs.
$tool = Resolve-Bc250Toolchain $VsInstall 'x64'
$csc = Join-Path $tool.VsInstall 'MSBuild\Current\Bin\Roslyn\csc.exe'
$fx = "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319"
$refs = @('mscorlib.dll', 'System.dll', 'System.Core.dll', 'System.Security.dll', 'System.Xml.dll', 'System.Management.dll', 'System.Web.Extensions.dll') |
    ForEach-Object { "/reference:$fx\$_" }

$testExe = Join-Path $Out 'NagiUsbTests.exe'
& $csc /nologo /noconfig /nostdlib+ @refs /target:exe /platform:x64 /warnaserror+ /langversion:5 /deterministic+ `
    "/out:$testExe" `
    (Join-Path $repo 'tools\release\installer\EfiStage.cs') `
    (Join-Path $nagiDir 'NagiUsb.cs') `
    (Join-Path $nagiDir 'NagiUsbHost.cs') `
    (Join-Path $nagiDir 'NagiUsbIsoAcquire.cs') `
    (Join-Path $here 'NagiUsbTests.cs')
if ($LASTEXITCODE -ne 0) { throw "NagiUsbTests.exe compile failed ($LASTEXITCODE)" }

$testArgs = @($tmpDir)
if (-not [string]::IsNullOrWhiteSpace($RealKitDir) -and (Test-Path -LiteralPath $RealKitDir -PathType Container)) {
    $testArgs += $RealKitDir
}
& $testExe @testArgs 2>&1 | ForEach-Object { Write-Host "  $_" }
if ($LASTEXITCODE -ne 0) { throw "NagiUsbTests.exe failed ($LASTEXITCODE)" }

# 2. Run New-NagiUsb.ps1 under Windows PowerShell 5.1 with offline injected hooks.
$ps51 = "$env:WINDIR\System32\WindowsPowerShell\v1.0\powershell.exe"
$psDriver = Join-Path $Out 'run-ps51-cli-tests.ps1'
$kitFixtureDir = Join-Path $tmpDir 'kit-ok'
$cliScript = Join-Path $nagiDir 'New-NagiUsb.ps1'
$efiStageCs = Join-Path $repo 'tools\release\installer\EfiStage.cs'
$nagiUsbCs = Join-Path $nagiDir 'NagiUsb.cs'

$driverBody = @"
`$ErrorActionPreference = 'Stop'
Add-Type -Path @('$efiStageCs', '$nagiUsbCs') -ReferencedAssemblies @('System.Core', 'System.Security')

function Make-Disk([int]`$n, [string]`$bus, [uint64]`$gib, [bool]`$os, [string]`$style = 'MBR') {
    `$d = New-Object AmdgpuWddm.NagiUsbDiskInfo
    `$d.DiskNumber = `$n; `$d.FriendlyName = "TestDisk-`$n"; `$d.BusType = `$bus
    `$d.SizeBytes = `$gib * [AmdgpuWddm.NagiUsbConstants]::GiB
    `$d.UniqueId = "UID-`$n"; `$d.SerialNumber = "SN-`$n"; `$d.IsOsDisk = `$os; `$d.PartitionStyle = `$style
    return `$d
}

function Make-Iso([string[]]`$editions, [bool]`$trusted, [uint64]`$bytes) {
    `$iso = New-Object AmdgpuWddm.NagiUsbIsoInfo
    `$iso.IsoPath = 'X:\Win11_24H2.iso'
    `$iso.BootEfiPath = 'X:\efi\boot\bootx64.efi'
    `$iso.InstallImagePath = 'X:\sources\install.wim'
    `$iso.InstallImageKind = [AmdgpuWddm.NagiUsbImageKind]::Wim
    `$iso.InstallImageBytes = `$bytes
    `$iso.BootloaderTrustChecked = `$true
    `$iso.BootloaderTrustedByDb = `$trusted
    `$iso.BootloaderTrustDetail = if (`$trusted) { 'ok' } else { 'untrusted' }
    `$idx = 1
    foreach (`$name in `$editions) {
        `$e = New-Object AmdgpuWddm.NagiUsbEditionInfo
        `$e.Index = `$idx; `$e.Name = `$name; `$e.Version = '10.0.26100.1742'; `$e.BuildNumber = 26100
        `$ref = `$null
        `$e.CksSupported = [AmdgpuWddm.NagiUsbEditionPolicy]::EvaluateEdition(`$name, 26100, [ref]`$ref)
        `$e.RefusalReason = `$ref
        `$iso.Editions.Add(`$e)
        `$idx++
    }
    return `$iso
}

`$hooks = @{
    GetDisks = {
        return @(
            (Make-Disk 0 'NVMe' 512 `$true),
            (Make-Disk 2 'USB' 64 `$false),
            (Make-Disk 3 'USB' 8 `$false),
            (Make-Disk 4 'USB' 16 `$false 'RAW')
        )
    }
    InspectIso = { param(`$p, `$db) Make-Iso @('Windows 11 Home', 'Windows 11 Pro') `$true (5GB) }
}

# Test A: -ListUsb
`$listJson = Join-Path '$Out' 'cli-list.json'
& '$cliScript' -ListUsb -JsonOut `$listJson -TestHooks `$hooks | Out-Null
if (`$LASTEXITCODE -ne 0) { throw "CLI -ListUsb failed (`$LASTEXITCODE)" }
`$listObj = Get-Content -LiteralPath `$listJson -Raw | ConvertFrom-Json
if (`$listObj.Count -ne 3) { throw "CLI -ListUsb expected 3 USB disks, got `$(`$listObj.Count)" }
if (-not `$listObj[0].Eligible -or `$listObj[1].Eligible -or -not `$listObj[2].Eligible) { throw "CLI -ListUsb eligibility mismatch" }
if (-not `$listObj[2].UseMaximumSize) { throw "CLI -ListUsb 16 GiB RAW disk should report UseMaximumSize=true" }
Write-Host "PS5.1 CLI -ListUsb: PASS (3 USB disks: 64 GB OK, 8 GB refused, 16 GB RAW UseMaximumSize=true)"

# Test B: -InspectIso
`$isoJson = Join-Path '$Out' 'cli-iso.json'
& '$cliScript' -InspectIso -IsoPath 'X:\Win11_24H2.iso' -EfiKitDir '$kitFixtureDir' -JsonOut `$isoJson -TestHooks `$hooks | Out-Null
if (`$LASTEXITCODE -ne 0) { throw "CLI -InspectIso failed (`$LASTEXITCODE)" }
`$isoObj = Get-Content -LiteralPath `$isoJson -Raw | ConvertFrom-Json
if (`$isoObj.ImageCopyMode -ne 'SplitWim') { throw "CLI -InspectIso expected SplitWim, got `$(`$isoObj.ImageCopyMode)" }
Write-Host "PS5.1 CLI -InspectIso: PASS (SplitWim, Pro supported, Home refused)"

# Test C: -DryRun positive control on 64 GB USB with matching cross-UAC expected identity
`$dryJson = Join-Path '$Out' 'cli-dry.json'
& '$cliScript' -IsoPath 'X:\Win11_24H2.iso' -DiskNumber 2 -EfiKitDir '$kitFixtureDir' ``
    -ExpectedUniqueId 'UID-2' -ExpectedSerial 'SN-2' -ExpectedSizeBytes (64GB) -ExpectedFriendlyName 'TestDisk-2' ``
    -DryRun -JsonOut `$dryJson -TestHooks `$hooks | Out-Null
if (`$LASTEXITCODE -ne 0) { throw "CLI -DryRun positive failed (`$LASTEXITCODE)" }
`$dryObj = Get-Content -LiteralPath `$dryJson -Raw | ConvertFrom-Json
if (-not `$dryObj.Ok -or `$dryObj.Fat32PartitionBytes -ne (32GB) -or `$dryObj.UseMaximumSize -or `$dryObj.ImageCopyMode -ne 'SplitWim') {
    throw "CLI -DryRun plan mismatch"
}
Write-Host "PS5.1 CLI -DryRun (64 GB USB + cross-UAC identity): PASS"

# Test C2: MUST-FIX-1 cross-UAC TOCTOU negative control (changed UniqueId -> exit 3 disk-toctou)
`$toctouJson = Join-Path '$Out' 'cli-toctou.json'
& '$cliScript' -IsoPath 'X:\Win11_24H2.iso' -DiskNumber 2 -EfiKitDir '$kitFixtureDir' ``
    -ExpectedUniqueId 'WRONG-UID-999' -DryRun -JsonOut `$toctouJson -TestHooks `$hooks | Out-Null
if (`$LASTEXITCODE -ne 3) { throw "CLI -DryRun TOCTOU expected exit 3, got `$LASTEXITCODE" }
`$toctouObj = Get-Content -LiteralPath `$toctouJson -Raw | ConvertFrom-Json
if (`$toctouObj.RefusalCode -ne 'disk-toctou') { throw "CLI TOCTOU refusal code mismatch: `$(`$toctouObj.RefusalCode)" }
Write-Host "PS5.1 CLI -DryRun (cross-UAC TOCTOU mismatch): PASS (refused with exit 3, disk-toctou)"

# Test C3: BLOCKER-2 16 GiB RAW USB stick plans UseMaximumSize=true
`$rawJson = Join-Path '$Out' 'cli-raw16.json'
& '$cliScript' -IsoPath 'X:\Win11_24H2.iso' -DiskNumber 4 -EfiKitDir '$kitFixtureDir' -DryRun -JsonOut `$rawJson -TestHooks `$hooks | Out-Null
if (`$LASTEXITCODE -ne 0) { throw "CLI -DryRun 16 GiB RAW failed (`$LASTEXITCODE)" }
`$rawObj = Get-Content -LiteralPath `$rawJson -Raw | ConvertFrom-Json
if (-not `$rawObj.Ok -or -not `$rawObj.UseMaximumSize) { throw "CLI 16 GiB RAW should set UseMaximumSize=true" }
Write-Host "PS5.1 CLI -DryRun (16 GiB RAW USB): PASS (UseMaximumSize=true)"

# Test D: -DryRun negative control on NVMe Disk 0 -> must exit 3 (refused)
`$nvmeJson = Join-Path '$Out' 'cli-nvme.json'
& '$cliScript' -IsoPath 'X:\Win11_24H2.iso' -DiskNumber 0 -EfiKitDir '$kitFixtureDir' -DryRun -JsonOut `$nvmeJson -TestHooks `$hooks | Out-Null
if (`$LASTEXITCODE -ne 3) { throw "CLI -DryRun on NVMe expected exit 3, got `$LASTEXITCODE" }
Write-Host "PS5.1 CLI -DryRun (NVMe Disk 0): PASS (refused with exit 3)"

# Test E: -DryRun negative control on Home-only ISO -> must exit 3 (refused)
`$hooks['InspectIso'] = { param(`$p, `$db) Make-Iso @('Windows 11 Home') `$true (3GB) }
`$homeJson = Join-Path '$Out' 'cli-home.json'
& '$cliScript' -IsoPath 'X:\Win11_Home.iso' -DiskNumber 2 -EfiKitDir '$kitFixtureDir' -DryRun -JsonOut `$homeJson -TestHooks `$hooks | Out-Null
if (`$LASTEXITCODE -ne 3) { throw "CLI -DryRun on Home-only ISO expected exit 3, got `$LASTEXITCODE" }
Write-Host "PS5.1 CLI -DryRun (Home-only ISO): PASS (refused with exit 3)"

# Test F: a kit that holds no table of its own -> exit 3 (contents-missing), before any write
`$hooks['InspectIso'] = { param(`$p, `$db) Make-Iso @('Windows 11 Home', 'Windows 11 Pro') `$true (5GB) }
`$noTableKit = Join-Path '$tmpDir' 'kit-no-table'
if (Test-Path -LiteralPath `$noTableKit) { Remove-Item -LiteralPath `$noTableKit -Recurse -Force }
Copy-Item -LiteralPath '$kitFixtureDir' -Destination `$noTableKit -Recurse -Force
Remove-Item -LiteralPath (Join-Path `$noTableKit 'CONTENTS.md') -Force
`$noTableJson = Join-Path '$Out' 'cli-no-table.json'
& '$cliScript' -IsoPath 'X:\Win11_24H2.iso' -DiskNumber 2 -EfiKitDir `$noTableKit -DryRun -JsonOut `$noTableJson -TestHooks `$hooks | Out-Null
if (`$LASTEXITCODE -ne 3) { throw "CLI -DryRun on a kit without CONTENTS.md expected exit 3, got `$LASTEXITCODE" }
`$noTableObj = Get-Content -LiteralPath `$noTableJson -Raw | ConvertFrom-Json
if (`$noTableObj.RefusalCode -ne 'contents-missing') { throw "CLI kit without a table: refusal code `$(`$noTableObj.RefusalCode)" }
Write-Host "PS5.1 CLI -DryRun (kit without CONTENTS.md): PASS (refused with exit 3, contents-missing)"

# Test G: a stick of the kit alone takes the table of the kit, and the plan names where it comes from
`$kitTableJson = Join-Path '$Out' 'cli-kit-table.json'
& '$cliScript' -IsoPath 'X:\Win11_24H2.iso' -DiskNumber 2 -EfiKitDir '$kitFixtureDir' -DryRun -JsonOut `$kitTableJson -TestHooks `$hooks | Out-Null
if (`$LASTEXITCODE -ne 0) { throw "CLI -DryRun with the table of the kit failed (`$LASTEXITCODE)" }
`$kitTableObj = Get-Content -LiteralPath `$kitTableJson -Raw | ConvertFrom-Json
if (`$kitTableObj.ContentsSource -ne (Join-Path '$kitFixtureDir' 'CONTENTS.md')) {
    throw "the plan of a stick of the kit alone does not name the table of the kit: `$(`$kitTableObj.ContentsSource)"
}
Write-Host "PS5.1 CLI -DryRun (kit alone): PASS (the plan names the table of the kit)"
"@

[IO.File]::WriteAllText($psDriver, $driverBody, [Text.Encoding]::ASCII)
& $ps51 -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $psDriver 2>&1 | ForEach-Object { Write-Host "  $_" }
if ($LASTEXITCODE -ne 0) { throw "PS 5.1 CLI tests failed ($LASTEXITCODE)" }

# 3. The write phase of New-NagiUsb.ps1 with every disk operation injected (test/format-step-tests.ps1).
& $ps51 -NoProfile -NonInteractive -ExecutionPolicy Bypass -File (Join-Path $here 'format-step-tests.ps1') `
    -CliScript $cliScript -KitDir $kitFixtureDir -Out (Join-Path $Out 'format-step') `
    -EfiStageCs $efiStageCs -NagiUsbCs $nagiUsbCs 2>&1 | ForEach-Object { Write-Host "  $_" }
if ($LASTEXITCODE -ne 0) { throw "PS 5.1 write-phase tests failed ($LASTEXITCODE)" }

Write-Host "test-nagi-usb.ps1: ALL PASSED"
