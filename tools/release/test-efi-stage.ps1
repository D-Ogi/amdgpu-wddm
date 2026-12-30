# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host unit tests for EFI stage management in the Installer (docs/design/efi-stage-management.md).
# Runs offline under Windows PowerShell 5.1 or PowerShell 7 with fake ESP directories, fake BCD store, fake UEFI firmware
# variables, fake TPM servicer witness, and fake BitLocker state. Never writes to the real ESP, BCD, BIOS, or NVRAM.
# One check reads the UEFI variable db of the host through the native provider, as the installer does (a read only;
# without elevation or on a PC without UEFI the read fails, and the check accepts that result).
#
#   powershell -NoProfile -File tools\release\test-efi-stage.ps1 [-Installer <installer folder>] [-WorkRoot <scratch folder>]
# test-dryrun.ps1 runs it on the installer folder of a package. The fake ESP folders go below -WorkRoot (default: %TEMP%).
param([string]$Installer = (Join-Path $PSScriptRoot 'installer'), [string]$WorkRoot = '')
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
# Started from PowerShell 7, Windows PowerShell 5.1 inherits the 7.x module folders and cannot load its own
# Get-AuthenticodeSignature, which one check below runs for real.
if ($PSVersionTable.PSVersion.Major -eq 5) {
    $env:PSModulePath = "$env:ProgramFiles\WindowsPowerShell\Modules;$env:WINDIR\system32\WindowsPowerShell\v1.0\Modules"
}

$script:Passed = 0
$script:Failed = 0
function Check([bool]$Ok, [string]$Text) {
    if ($Ok) {
        $script:Passed++
        Write-Host "  PASS $Text"
    } else {
        $script:Failed++
        Write-Host "  FAIL $Text" -ForegroundColor Red
    }
}

# 1. Pure ASCII and Windows PowerShell 5.1 parse + Add-Type compile.
$version = $PSVersionTable.PSVersion
Check (($version.Major -eq 5 -and $version.Minor -eq 1) -or $version.Major -eq 7) "running on PowerShell 5.1 or 7 ($version)"
foreach ($name in @('EfiStage.cs', 'efi-stage.ps1', 'install.ps1', 'uninstall.ps1')) {
    $p = Join-Path $Installer $name
    $bytes = [IO.File]::ReadAllBytes($p)
    $nonAscii = @($bytes | Where-Object { $_ -gt 127 })
    Check ($nonAscii.Count -eq 0) "$name is pure ASCII"
}
foreach ($name in @('efi-stage.ps1', 'install.ps1', 'uninstall.ps1')) {
    $tokens = $null; $errs = $null
    [void][Management.Automation.Language.Parser]::ParseFile((Join-Path $Installer $name), [ref]$tokens, [ref]$errs)
    Check ($errs.Count -eq 0) "$name parses under Windows PowerShell 5.1"
}

. (Join-Path $Installer 'common.ps1')
. (Join-Path $Installer 'efi-stage.ps1')
Initialize-EfiStage
Check ([bool]('AmdgpuWddm.EfiStage' -as [type])) 'EfiStage.cs compiles via Add-Type'

# Helper factories for fake fixtures.
$work = Join-Path $(if ($WorkRoot) { $WorkRoot } else { [IO.Path]::GetTempPath() }) ('bc250-efi-stage-test-' + [Guid]::NewGuid().ToString('N'))
$gptEspDir = Join-Path $work 'esp-gpt'
$mbrEspDir = Join-Path $work 'esp-mbr'
$pkgDir = Join-Path $work 'pkg'
$keysDir = Join-Path $work 'keys'
[void][IO.Directory]::CreateDirectory($gptEspDir)
[void][IO.Directory]::CreateDirectory($mbrEspDir)
[void][IO.Directory]::CreateDirectory($pkgDir)
[void][IO.Directory]::CreateDirectory($keysDir)

try {
    # Prepare fake package payload (bc250-stage.efi, db.esl, dbx.esl) and fake Layer 3 key blobs.
    $srcStage = Join-Path $pkgDir 'bc250-stage.efi'
    $srcDb = Join-Path $pkgDir 'db.esl'
    $srcDbx = Join-Path $pkgDir 'dbx.esl'
    [IO.File]::WriteAllBytes($srcStage, [Text.Encoding]::ASCII.GetBytes('MZ-SIGNED-BC250-STAGE-V1'))
    [IO.File]::WriteAllBytes($srcDb, [Text.Encoding]::ASCII.GetBytes('EFI-SIG-LIST-DB-V1'))
    [IO.File]::WriteAllBytes($srcDbx, [Text.Encoding]::ASCII.GetBytes('EFI-SIG-LIST-DBX-V1'))
    [IO.File]::WriteAllBytes((Join-Path $keysDir 'db.auth'), [Text.Encoding]::ASCII.GetBytes('AUTH-DB'))
    [IO.File]::WriteAllBytes((Join-Path $keysDir 'KEK.auth'), [Text.Encoding]::ASCII.GetBytes('AUTH-KEK-PROJECT+MS'))
    [IO.File]::WriteAllBytes((Join-Path $keysDir 'PK.auth'), [Text.Encoding]::ASCII.GetBytes('AUTH-PK'))

    # The additional terms of the loader belong in the kit: the staging refuses a kit without them,
    # so the fake kit carries the text. It comes from the package that holds this installer, or
    # from the repository when the test runs on the repository.
    $termsSource = @((Join-Path $Installer '..\LICENSE-EFI-TPM.md'), (Join-Path $PSScriptRoot '..\..\LICENSE-EFI-TPM.md')) |
        Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
    if (-not $termsSource) { throw 'LICENSE-EFI-TPM.md was not found beside the installer or in the repository' }
    $srcTerms = Join-Path $pkgDir 'LICENSE-EFI-TPM.md'
    Copy-Item -LiteralPath $termsSource -Destination $srcTerms -Force

    $payload = Get-EfiStagePayload -EfiStageDir $pkgDir
    $payload.Version = '0.7.250-test.1'
    $payload.StageSha256 = [AmdgpuWddm.EfiStage]::Sha256File($srcStage)
    Check ($null -ne $payload -and $payload.DbEslPath -eq $srcDb -and $payload.DbxEslPath -eq $srcDbx) 'Get-EfiStagePayload loads stage and databases'
    Check ($payload.TermsFilePath -eq $srcTerms) 'Get-EfiStagePayload finds the additional terms in the kit'

    # The terms come from the kit and from no other place. A copy in the root of a package, above a kit
    # that holds none, says nothing about the loader of that kit, so the loader does not go to a medium.
    $cleanPkg = Join-Path $work 'clean-package\files\payload\efi'
    [void][IO.Directory]::CreateDirectory($cleanPkg)
    Copy-Item -LiteralPath $srcStage -Destination (Join-Path $cleanPkg 'bc250-stage.efi') -Force
    Copy-Item -LiteralPath $termsSource -Destination (Join-Path $work 'clean-package\files\LICENSE-EFI-TPM.md') -Force
    $cleanPayload = Get-EfiStagePayload -EfiStageDir $cleanPkg
    Check ([string]::IsNullOrEmpty($cleanPayload.TermsFilePath)) 'the terms above a kit are not the terms of that kit'
    Check ([AmdgpuWddm.EfiStage]::TermsFileInKit((Join-Path $work 'clean-package\files')) -eq
        (Join-Path $work 'clean-package\files\LICENSE-EFI-TPM.md')) 'the terms of a directory are the file in it'

    # A kit with no terms in it: the loader does not go onto a medium.
    $bareKit = Join-Path $work 'bare-kit'
    [void][IO.Directory]::CreateDirectory($bareKit)
    Copy-Item -LiteralPath $srcStage -Destination (Join-Path $bareKit 'bc250-stage.efi') -Force
    $barePayload = Get-EfiStagePayload -EfiStageDir $bareKit
    Check ([string]::IsNullOrEmpty($barePayload.TermsFilePath)) 'a kit without the terms has no terms path'
    Check (-not [AmdgpuWddm.EfiStage]::TermsFileIsTheTerms($barePayload.TermsFilePath)) 'a kit without the terms is refused'

    # A file with the right name and a title alone is not the terms.
    $stubKit = Join-Path $work 'stub-kit'
    [void][IO.Directory]::CreateDirectory($stubKit)
    Copy-Item -LiteralPath $srcStage -Destination (Join-Path $stubKit 'bc250-stage.efi') -Force
    [IO.File]::WriteAllText((Join-Path $stubKit 'LICENSE-EFI-TPM.md'), "# Additional terms`r`n")
    $stubPayload = Get-EfiStagePayload -EfiStageDir $stubKit
    Check ($null -ne $stubPayload.TermsFilePath) 'a file with the name of the terms is found'
    Check (-not [AmdgpuWddm.EfiStage]::TermsFileIsTheTerms($stubPayload.TermsFilePath)) 'a title alone is not the terms'

    # The same text with the line endings of a checkout on Linux is the terms.
    $lfKit = Join-Path $work 'lf-kit'
    [void][IO.Directory]::CreateDirectory($lfKit)
    $lfText = [Text.Encoding]::UTF8.GetString([IO.File]::ReadAllBytes($termsSource)).Replace("`r`n", "`n")
    [IO.File]::WriteAllBytes((Join-Path $lfKit 'LICENSE-EFI-TPM.md'), [Text.Encoding]::UTF8.GetBytes($lfText))
    Check ([AmdgpuWddm.EfiStage]::TermsFileIsTheTerms((Join-Path $lfKit 'LICENSE-EFI-TPM.md'))) 'the same text with LF line endings is the terms'

    $keyPayloads = Get-EfiSecureBootKeyPayloads -KeysDir $keysDir
    Check ($keyPayloads.Count -eq 3) 'Get-EfiSecureBootKeyPayloads loads db, KEK, PK blobs'

    # 2. GPT NVMe vs MBR USB ESP detection & BD-393 witness resolution.
    $gptId = [AmdgpuWddm.EfiVolumeIdentity]::FromGpt([Guid]'11111111-2222-3333-4444-555555555555')
    $mbrId = [AmdgpuWddm.EfiVolumeIdentity]::FromMbrByteOffset([uint32]0xDEADBEEFL, [uint64](2048 * 512), [uint32]512, [uint32]1)
    Check ($mbrId.MbrStartLba -eq 2048 -and $mbrId.Format() -ceq 'MBR:DEADBEEF:lba=2048:part=1') 'MBR offset/sectorSize -> StartLba identity'

    $gptCand = New-Object AmdgpuWddm.EspCandidate
    $gptCand.VolumeRoot = $gptEspDir
    $gptCand.Identity = $gptId
    $gptCand.PartitionStyle = 'GPT'
    $gptCand.PartitionTypeGuid = [AmdgpuWddm.EfiStageConstants]::GptEspPartitionTypeGuid
    $gptCand.FileSystem = 'FAT32'
    $gptCand.BusType = 'NVMe'
    $gptCand.IsSystem = $true
    $gptCand.IsBoot = $true
    $gptCand.HasWindowsBootManager = $true

    $mbrCand = New-Object AmdgpuWddm.EspCandidate
    $mbrCand.VolumeRoot = $mbrEspDir
    $mbrCand.Identity = $mbrId
    $mbrCand.PartitionStyle = 'MBR'
    $mbrCand.MbrPartitionType = [byte]12
    $mbrCand.FileSystem = 'FAT32'
    $mbrCand.BusType = 'USB'
    $mbrCand.IsSystem = $true
    $mbrCand.IsBoot = $false
    $mbrCand.HasWindowsBootManager = $true

    $resGpt = [AmdgpuWddm.EfiStage]::SelectTargetEsp([AmdgpuWddm.EspCandidate[]]@($gptCand), $null)
    Check ($resGpt.Ok -and $resGpt.MediaRoute -ceq 'gpt-nvme') 'GPT NVMe ESP detected'

    $resMbr = [AmdgpuWddm.EfiStage]::SelectTargetEsp([AmdgpuWddm.EspCandidate[]]@($mbrCand), $null)
    Check ($resMbr.Ok -and $resMbr.MediaRoute -ceq 'mbr-usb') 'MBR USB type-12 FAT32 partition detected (IsSystem=true, IsBoot=false)'

    $resAmbig = [AmdgpuWddm.EfiStage]::SelectTargetEsp([AmdgpuWddm.EspCandidate[]]@($gptCand, $mbrCand), $null)
    Check (-not $resAmbig.Ok -and $resAmbig.Ambiguous) 'dual NVMe + USB without witness refused as ambiguous'

    $resBd393 = [AmdgpuWddm.EfiStage]::SelectTargetEsp([AmdgpuWddm.EspCandidate[]]@($gptCand, $mbrCand), $mbrId)
    Check ($resBd393.Ok -and $resBd393.MatchedByWitness -and $resBd393.MediaRoute -ceq 'mbr-usb') 'BD-393: stage witness selects MBR USB over NVMe ESP'

    # Provider builders.
    $projectPkBytes = [Text.Encoding]::ASCII.GetBytes('PROJECT-PK-VAR')
    $projectPkHash = [AmdgpuWddm.EfiStage]::Sha256Bytes($projectPkBytes)
    $stageCertDer = [Text.Encoding]::ASCII.GetBytes('PROJECT-STAGE-SIGNER-CERT')

    function New-FakeFwProvider([string]$Mode) {
        $m = $Mode
        $pkB = $projectPkBytes
        $certB = $stageCertDer
        $fn = [Func[string, string, AmdgpuWddm.FirmwareVariableResult]]{
            param($name, $guid)
            $r = New-Object AmdgpuWddm.FirmwareVariableResult
            switch ($m) {
                'stock' {
                    $r.Win32Error = 203
                }
                'legacy' {
                    $r.Win32Error = 1
                }
                'p6-setup' {
                    if ($name -eq 'SetupMode') { $r.Bytes = [byte[]]@(1) }
                    elseif ($name -eq 'SecureBoot') { $r.Bytes = [byte[]]@(0) }
                    else { $r.Win32Error = 203 }
                }
                'p6-user-project-trusted' {
                    if ($name -eq 'SetupMode') { $r.Bytes = [byte[]]@(0) }
                    elseif ($name -eq 'SecureBoot') { $r.Bytes = [byte[]]@(1) }
                    elseif ($name -eq 'PK') { $r.Bytes = $pkB }
                    elseif ($name -eq 'db') { $r.Bytes = $certB }
                    else { $r.Win32Error = 203 }
                }
                'p6-user-project-missing-db' {
                    if ($name -eq 'SetupMode') { $r.Bytes = [byte[]]@(0) }
                    elseif ($name -eq 'SecureBoot') { $r.Bytes = [byte[]]@(1) }
                    elseif ($name -eq 'PK') { $r.Bytes = $pkB }
                    elseif ($name -eq 'db') { $r.Bytes = [Text.Encoding]::ASCII.GetBytes('MS-ONLY-DB') }
                    else { $r.Win32Error = 203 }
                }
                'p6-user-other' {
                    if ($name -eq 'SetupMode') { $r.Bytes = [byte[]]@(0) }
                    elseif ($name -eq 'SecureBoot') { $r.Bytes = [byte[]]@(1) }
                    elseif ($name -eq 'PK') { $r.Bytes = [Text.Encoding]::ASCII.GetBytes('FOREIGN-OEM-PK') }
                    else { $r.Win32Error = 203 }
                }
            }
            return $r
        }.GetNewClosure()
        return (New-Object AmdgpuWddm.DelegateFirmwareVariableProvider $fn)
    }

    function New-FakeWitnessProvider([string]$State, $VolId = $null) {
        $st = $State
        $v = $VolId
        $fn = [Func[AmdgpuWddm.TpmWitnessReading]]{
            $w = New-Object AmdgpuWddm.TpmWitnessReading
            $w.WitnessVolume = $v
            switch ($st) {
                'confirmed' {
                    $w.Available = $true; $w.Version = 3; $w.Attached = $true
                    $w.Handoff = [AmdgpuWddm.TpmHandoffState]::Taken; $w.HandoffBytes = 1024
                }
                'none' {
                    $w.Available = $true; $w.Version = 3; $w.Attached = $true
                    $w.Handoff = [AmdgpuWddm.TpmHandoffState]::None; $w.HandoffBytes = 0
                }
                'bad' {
                    $w.Available = $true; $w.Version = 3; $w.Attached = $true
                    $w.Handoff = [AmdgpuWddm.TpmHandoffState]::Bad; $w.HandoffBytes = 0
                }
                'absent' {
                    $w.Available = $false; $w.Win32Error = 2; $w.Error = 'not present'
                }
            }
            return $w
        }.GetNewClosure()
        return (New-Object AmdgpuWddm.DelegateTpmWitnessProvider $fn)
    }

    function New-FakeSigVerifier([bool]$Signed, [bool]$Trusted) {
        $s = $Signed; $t = $Trusted
        $fn = [Func[string, AmdgpuWddm.FirmwareSecureBootReading, AmdgpuWddm.StageSignatureCheck]]{
            param($path, $fw)
            $c = New-Object AmdgpuWddm.StageSignatureCheck
            $c.Signed = $s; $c.TrustedByDb = $t
            $c.Detail = $(if ($s -and $t) { 'signed and in db' } else { 'untrusted or unsigned' })
            return $c
        }.GetNewClosure()
        return (New-Object AmdgpuWddm.DelegateSignatureVerifier $fn)
    }

    # Stateful fake BCD store. bcdedit prints the label of the identifier line and the object headings in the language
    # of Windows; idLabel and heading stand in for them (a test sets them to text that is not English). The element
    # names stay English in every language. layout 'no-identifier' prints a block without its identifier line.
    $bcdState = [hashtable]@{
        stageGuid = $null
        stagePath = $null
        stageOpts = $null
        displayOrder = @('{bootmgr}')
        bootSequence = @()
        idLabel = 'identifier'
        fwHeading = 'Firmware Boot Manager'
        heading = 'Windows Boot Manager'
        copyText = 'The entry was successfully copied to {0}.'
        layout = 'normal'
        calls = New-Object System.Collections.ArrayList
    }
    $bcdRunner = New-Object AmdgpuWddm.DelegateBcdRunner ([Func[string, AmdgpuWddm.EfiBcdRun]]{
        param([string]$arg)
        [void]$bcdState.calls.Add($arg)
        $r = New-Object AmdgpuWddm.EfiBcdRun
        $r.ExitCode = 0
        if ($arg -eq '/enum firmware') {
            $idLine = $bcdState.idLabel + (' ' * [Math]::Max(1, 24 - $bcdState.idLabel.Length))
            $lines = @(
                $bcdState.fwHeading,
                ('-' * $bcdState.fwHeading.Length),
                ($idLine + '{fwbootmgr}')
            )
            if ($bcdState.displayOrder.Count -gt 0) {
                $lines += ('displayorder            ' + $bcdState.displayOrder[0])
                for ($i = 1; $i -lt $bcdState.displayOrder.Count; $i++) { $lines += ('                        ' + $bcdState.displayOrder[$i]) }
            }
            if ($bcdState.bootSequence.Count -gt 0) {
                $lines += ('bootsequence            ' + $bcdState.bootSequence[0])
            }
            $lines += @('timeout                 1', '', $bcdState.heading, ('-' * $bcdState.heading.Length))
            if ($bcdState.layout -ne 'no-identifier') { $lines += ($idLine + '{bootmgr}') }
            $lines += @(
                'device                  partition=\Device\HarddiskVolume1',
                'path                    \EFI\Microsoft\Boot\bootmgfw.efi',
                'description             Windows Boot Manager',
                'inherit                 {globalsettings}',
                'default                 {current}',
                'resumeobject            {cccccccc-1111-2222-3333-444444444444}',
                'displayorder            {current}',
                'timeout                 30'
            )
            if ($bcdState.stageGuid) {
                # The stage entry is a copy of {bootmgr}, so it keeps the elements of {bootmgr} that hold identifiers.
                $lines += @(
                    '',
                    'Firmware Application (101fffff)',
                    '-------------------------------',
                    ($idLine + $bcdState.stageGuid),
                    'device                  partition=\Device\HarddiskVolume1',
                    ('path                    ' + $bcdState.stagePath),
                    'description             BC-250 EFI Stage',
                    'inherit                 {globalsettings}',
                    'default                 {current}',
                    'resumeobject            {cccccccc-1111-2222-3333-444444444444}',
                    'displayorder            {current}'
                )
                if ($bcdState.stageOpts) { $lines += ('loadoptions             ' + $bcdState.stageOpts) }
            }
            $r.Output = $lines -join "`r`n"
            return $r
        }
        if ($arg -like '/copy {bootmgr}*') {
            $bcdState.stageGuid = '{bbbbbbbb-1111-2222-3333-444444444444}'
            $r.Output = $bcdState.copyText -f $bcdState.stageGuid
            return $r
        }
        if ($arg -match '^/set (\{[^\}]+\}) device partition=(.+)$') {
            $r.Output = 'OK'
            return $r
        }
        if ($arg -match '^/set (\{[^\}]+\}) path (.+)$') {
            $bcdState.stagePath = $Matches[2].Trim()
            $r.Output = 'OK'
            return $r
        }
        if ($arg -match '^/set (\{[^\}]+\}) loadoptions "([^"]*)"$') {
            $bcdState.stageOpts = $Matches[2]
            $r.Output = 'OK'
            return $r
        }
        if ($arg -match '^/deletevalue (\{[^\}]+\}) loadoptions$') {
            $bcdState.stageOpts = $null
            $r.Output = 'OK'
            return $r
        }
        if ($arg -match '^/set \{fwbootmgr\} bootsequence (\{[^\}]+\})$') {
            $bcdState.bootSequence = @($Matches[1])
            $r.Output = 'OK'
            return $r
        }
        if ($arg -match '^/set \{fwbootmgr\} displayorder (\{[^\}]+\}) /addfirst$') {
            $g = $Matches[1]
            $bcdState.displayOrder = @($g) + @($bcdState.displayOrder | Where-Object { $_ -ne $g })
            $r.Output = 'OK'
            return $r
        }
        if ($arg -match '^/set \{fwbootmgr\} displayorder (\{[^\}]+\}) /remove$') {
            $g = $Matches[1]
            $bcdState.displayOrder = @($bcdState.displayOrder | Where-Object { $_ -ne $g })
            $r.Output = 'OK'
            return $r
        }
        if ($arg -match '^/delete (\{[^\}]+\}) /f$') {
            if ($Matches[1] -eq $bcdState.stageGuid) { $bcdState.stageGuid = $null; $bcdState.stagePath = $null; $bcdState.stageOpts = $null }
            $r.Output = 'OK'
            return $r
        }
        $r.ExitCode = 1; $r.Output = "unhandled bcdedit: $arg"
        return $r
    })

    $blTrack = [hashtable]@{ state = 'on'; suspends = 0; failSuspend = $false }
    $blSuspender = New-Object AmdgpuWddm.DelegateBitLockerSuspender (
        [Func[string]]{ return [string]$blTrack.state },
        [Func[int, string]]{
            param([int]$n)
            if ($blTrack.failSuspend) { return 'simulated BitLocker failure' }
            $blTrack.suspends++
            return ''
        })

    $keyWrites = New-Object System.Collections.ArrayList
    $keyWriter = New-Object AmdgpuWddm.DelegateKeyWriter ([Func[string, [byte[]], string]]{
        param([string]$varName, [byte[]]$data)
        [void]$keyWrites.Add($varName)
        return ''
    })

    # Seed pre-OS TPM state files on both GPT and MBR fake ESPs.
    foreach ($esp in @($gptEspDir, $mbrEspDir)) {
        $td = Join-Path $esp 'EFI\BC250\tpm'
        [void][IO.Directory]::CreateDirectory($td)
        [IO.File]::WriteAllBytes((Join-Path $td 'state-a.bin'), [Text.Encoding]::ASCII.GetBytes('TPM-STATE-A'))
        [IO.File]::WriteAllBytes((Join-Path $td 'state-b.bin'), [Text.Encoding]::ASCII.GetBytes('TPM-STATE-B'))
    }

    # 3. Full DRY RUN (Layers 1 + 3 on clean ESP) must mutate NOTHING!
    $dryL13 = Invoke-EfiStageInstall -Payload $payload -Options (New-EfiStageOptions -SbMode 'enforce') `
        -EnableBootEntry $false -EnrollKeys $true -DryRun $true `
        -EspCandidates @($gptCand) -FirmwareProvider (New-FakeFwProvider 'p6-setup') `
        -TpmWitnessProvider (New-FakeWitnessProvider 'absent') -SignatureVerifier (New-FakeSigVerifier $true $true) `
        -BcdRunner $bcdRunner -BitLockerSuspender $blSuspender -KeyWriter $keyWriter -KeyPayloads $keyPayloads `
        -ExpectedProjectPkSha256 $projectPkHash -StageSignerCertDer $stageCertDer
    Check ($dryL13.ok -and -not (Test-Path -LiteralPath (Join-Path $gptEspDir 'EFI\BC250\bc250-stage.efi')) -and $keyWrites.Count -eq 0 -and $blTrack.suspends -eq 0) 'DryRun Layer 1+3 succeeds with zero filesystem/NVRAM/BitLocker mutations'

    # 4. Real Layer 1 + Layer 3 (P6 Setup Mode: db -> KEK -> PK) + Layer 2 (one-time bootsequence) with BitLocker on.
    $blTrack.state = 'on'; $blTrack.suspends = 0; $keyWrites.Clear(); $bcdState.calls.Clear()
    $instRes = Invoke-EfiStageInstall -Payload $payload -Options (New-EfiStageOptions -CoreUnlock $true -PreOsTpm $true -SbMode 'enforce') `
        -EnableBootEntry $true -EnrollKeys $true -DryRun $false `
        -EspCandidates @($gptCand) -FirmwareProvider (New-FakeFwProvider 'p6-setup') `
        -TpmWitnessProvider (New-FakeWitnessProvider 'absent') -SignatureVerifier (New-FakeSigVerifier $true $true) `
        -BcdRunner $bcdRunner -BitLockerSuspender $blSuspender -KeyWriter $keyWriter -KeyPayloads $keyPayloads `
        -ExpectedProjectPkSha256 $projectPkHash -StageSignerCertDer $stageCertDer
    Check ($instRes.ok) "real Layer 1+3+2 install succeeded ($($instRes.refusal))"
    Check (($keyWrites -join ',') -ceq 'db,KEK,PK') "Layer 3 enrolled in strict order db,KEK,PK (got $($keyWrites -join ','))"
    Check ($blTrack.suspends -eq 2) "BitLocker suspended for PCR 7 key enrollment + first stage boot (count=$($blTrack.suspends))"
    Check ($bcdState.stageGuid -eq '{bbbbbbbb-1111-2222-3333-444444444444}') 'Layer 2 created stage firmware entry copy'
    Check ($bcdState.bootSequence -contains $bcdState.stageGuid -and $bcdState.displayOrder[0] -eq '{bootmgr}') 'Layer 2 first start uses one-time bootsequence and keeps {bootmgr} first in displayorder'
    Check ($bcdState.stageOpts -match 'acpi\.ssdt\.tpm=1' -and $bcdState.stageOpts -match 'sb\.mode=enforce') "Layer 2 loadoptions set ($($bcdState.stageOpts))"

    # 5. Post-boot confirmation: refuse promote without TPM TAKEN; succeed with TAKEN.
    $promoNo = Invoke-EfiStageConfirmAndPromote -DryRun $false -EspCandidates @($gptCand) `
        -TpmWitnessProvider (New-FakeWitnessProvider 'none') -BcdRunner $bcdRunner
    Check (-not $promoNo.Ok -and $bcdState.displayOrder[0] -eq '{bootmgr}') 'promote refused when TPM witness is NONE'

    $promoBad = Invoke-EfiStageConfirmAndPromote -DryRun $false -EspCandidates @($gptCand) `
        -TpmWitnessProvider (New-FakeWitnessProvider 'bad') -BcdRunner $bcdRunner
    Check (-not $promoBad.Ok) 'promote refused when TPM witness is BAD'

    $promoOk = Invoke-EfiStageConfirmAndPromote -DryRun $false -EspCandidates @($gptCand) `
        -TpmWitnessProvider (New-FakeWitnessProvider 'confirmed' $gptId) -BcdRunner $bcdRunner
    Check ($promoOk.Ok -and $bcdState.displayOrder[0] -eq $bcdState.stageGuid -and ($bcdState.displayOrder -contains '{bootmgr}')) 'promote puts stage first in displayorder with {bootmgr} retained'

    # 6. Secure Boot ON + untrusted stage refused before Layer 2 boot entry mutation.
    $refSb = Invoke-EfiStageInstall -Payload $payload -Options (New-EfiStageOptions) `
        -EnableBootEntry $true -EnrollKeys $false -DryRun $false `
        -EspCandidates @($gptCand) -FirmwareProvider (New-FakeFwProvider 'p6-user-project-trusted') `
        -TpmWitnessProvider (New-FakeWitnessProvider 'absent') -SignatureVerifier (New-FakeSigVerifier $true $false) `
        -BcdRunner $bcdRunner -BitLockerSuspender $blSuspender `
        -ExpectedProjectPkSha256 $projectPkHash -StageSignerCertDer $stageCertDer
    Check (-not $refSb.ok -and $refSb.refusal -match 'trusted in UEFI db') 'Secure Boot on + untrusted stage refused'

    # 7. P6 User Mode with Project PK missing stage cert in db -> KEK-signed db append only.
    $keyWrites.Clear()
    $planKek = [AmdgpuWddm.EfiStage]::PlanKeyEnrollment(
        [AmdgpuWddm.EfiStage]::InspectFirmware((New-FakeFwProvider 'p6-user-project-missing-db'), $projectPkHash, $null, $null, $stageCertDer),
        $true, 'off', '')
    Check ($planKek.Allowed -and $planKek.Mode -ceq 'kek-db-append' -and ($planKek.WriteOrder -join ',') -ceq 'db') 'P6 User Mode + Project PK plans KEK-signed db append'

    # 8. P6 User Mode with Other PK refused; Stock firmware reports Layer 3 unavailable and runs unsigned.
    $fwOther = [AmdgpuWddm.EfiStage]::InspectFirmware((New-FakeFwProvider 'p6-user-other'), $projectPkHash, $null, $null, $stageCertDer)
    $planOther = [AmdgpuWddm.EfiStage]::PlanKeyEnrollment($fwOther, $true, 'off', '')
    Check (-not $planOther.Allowed -and $planOther.Refusal -match 'Setup Mode') 'P6 User Mode with foreign PK refused'

    $fwStock = [AmdgpuWddm.EfiStage]::InspectFirmware((New-FakeFwProvider 'stock'), $projectPkHash, $null, $null, $stageCertDer)
    Check ($fwStock.Kind -eq [AmdgpuWddm.FirmwareSecureBootKind]::StockNoSecureBoot) 'Stock firmware (SetupMode 203) detected'
    $stockL2 = [AmdgpuWddm.EfiStage]::EnableBootEntryOneTime($gptEspDir, 'gpt-nvme', (New-EfiStageOptions), $fwStock, (New-FakeSigVerifier $false $false), $bcdRunner, $null, '', $true, $false)
    Check ($stockL2.Ok) 'Stock firmware allows unsigned stage without Secure Boot'

    # 9. Configure stage options (8-core unlock off, pre-OS TPM off, sb.windows=off) + negative controls.
    $cfgRes = [AmdgpuWddm.EfiStage]::ConfigureStageOptions($gptEspDir, 'gpt-nvme', (New-EfiStageOptions -CoreUnlock $false -PreOsTpm $false -SbWindows 'off'), $bcdRunner, $false)
    Check ($cfgRes.Ok -and $bcdState.stageOpts -match 'unlock=0' -and $bcdState.stageOpts -match 'tpm=0' -and $bcdState.stageOpts -match 'sb\.windows=off' -and $bcdState.stageOpts -notmatch 'sb\.mode=') "ConfigureStageOptions sets unlock=0, tpm=0, sb.windows=off ($($bcdState.stageOpts))"

    $badCfg = [AmdgpuWddm.EfiStage]::ConfigureStageOptions($gptEspDir, 'gpt-nvme', (New-EfiStageOptions -SbMode 'audit' -SbWindows '1'), $bcdRunner, $false)
    Check (-not $badCfg.Ok -and $badCfg.Refusal -match 'sb\.mode=enforce') 'negative control: sb.windows=1 with sb.mode=audit refused'

    # 10. Windows Setup rewrite repair: Windows Boot Manager jumps back to displayOrder[0], repair puts stage back first.
    $bcdState.displayOrder = @('{bootmgr}', $bcdState.stageGuid)
    $rep = [AmdgpuWddm.EfiStage]::RepairBootEntry($gptEspDir, 'gpt-nvme', (New-EfiStageOptions), $fwStock, (New-FakeWitnessProvider 'confirmed' $gptId).Read(), (New-FakeSigVerifier $true $true), $bcdRunner, $null, '', $true, $false)
    Check ($rep.Ok -and $bcdState.displayOrder[0] -eq $bcdState.stageGuid) 'RepairBootEntry restores stage ahead of {bootmgr}'

    # 11. Log size cap trimming (> 256 KiB).
    $logFile = Join-Path $gptEspDir 'EFI\BC250\bc250-stage.log'
    [IO.File]::WriteAllText($logFile, ("stage log line`n" * 25000))
    Check ((Get-Item -LiteralPath $logFile).Length -gt [AmdgpuWddm.EfiStageConstants]::StageLogMaxBytes) 'oversized log fixture > 256 KiB'
    Check ([AmdgpuWddm.EfiStage]::TrimStageLogIfNeeded((Join-Path $gptEspDir 'EFI\BC250'))) 'TrimStageLogIfNeeded trims oversized stage log'
    Check ((Get-Item -LiteralPath $logFile).Length -le [AmdgpuWddm.EfiStageConstants]::StageLogMaxBytes) 'trimmed log is under 256 KiB cap'

    # 12. MBR USB Layer 1 install succeeds, Layer 2 NVRAM boot entry refused.
    $mbrL1 = Invoke-EfiStageInstall -Payload $payload -Options (New-EfiStageOptions) -EnableBootEntry $false -DryRun $false `
        -EspCandidates @($mbrCand) -FirmwareProvider (New-FakeFwProvider 'stock') -TpmWitnessProvider (New-FakeWitnessProvider 'absent')
    Check ($mbrL1.ok -and $mbrL1.media_route -ceq 'mbr-usb' -and (Test-Path -LiteralPath (Join-Path $mbrEspDir 'EFI\BC250\bc250-stage.efi'))) 'MBR USB Layer 1 stages to \EFI\BC250\'
    $mbrL2 = Invoke-EfiStageInstall -Payload $payload -Options (New-EfiStageOptions) -EnableBootEntry $true -DryRun $false `
        -EspCandidates @($mbrCand) -FirmwareProvider (New-FakeFwProvider 'stock') -TpmWitnessProvider (New-FakeWitnessProvider 'absent') `
        -SignatureVerifier (New-FakeSigVerifier $false $false) -BcdRunner $bcdRunner -BitLockerSuspender $blSuspender
    Check (-not $mbrL2.ok -and $mbrL2.refusal -match 'no firmware NVRAM boot entry') 'MBR USB refuses Layer 2 NVRAM write'

    # 13. Revert removes Layer 2 boot entry + Layer 1 stage files while PRESERVING \EFI\BC250\tpm!
    # Reused disk number, missing identity and duplicate partition identity all stop before Layer 2.
    $savedEsp = [pscustomobject]@{ disk_number = $gptCand.DiskNumber; media_route = 'gpt-nvme'; esp_identity = $gptId.Format() }
    $retry = @{ TargetDisk = $gptCand.DiskNumber; RecordedStage = $savedEsp; EspCandidates = @($gptCand)
                TpmWitnessProvider = (New-FakeWitnessProvider 'absent'); BcdRunner = $bcdRunner; DryRun = $true }
    Check ((Invoke-EfiStageRevert @retry).ok) 'revert accepts the recorded partition'
    foreach ($wrong in $null, $mbrId.Format()) {
        $savedEsp.esp_identity = $wrong
        $rejected = Invoke-EfiStageRevert @retry
        Check (-not $rejected.ok -and $null -eq $rejected.layer2 -and $null -eq $rejected.layer1) 'revert refuses a different or unknown partition before cleanup'
    }
    $savedEsp.esp_identity = $gptId.Format()
    $retry.EspCandidates = @($gptCand, $gptCand)
    Check (-not (Invoke-EfiStageRevert @retry).ok) 'revert refuses duplicate volume identities'

    $revDry = Invoke-EfiStageRevert -ConfirmRemoveTpmState $false -DryRun $true -EspCandidates @($gptCand) `
        -TpmWitnessProvider (New-FakeWitnessProvider 'absent') -BcdRunner $bcdRunner
    Check ($revDry.ok -and $null -ne $bcdState.stageGuid -and (Test-Path -LiteralPath (Join-Path $gptEspDir 'EFI\BC250\bc250-stage.efi'))) 'Revert DryRun leaves boot entry and files untouched'

    $rev = Invoke-EfiStageRevert -ConfirmRemoveTpmState $false -DryRun $false -EspCandidates @($gptCand) `
        -TpmWitnessProvider (New-FakeWitnessProvider 'absent') -BcdRunner $bcdRunner
    Check ($rev.ok -and $null -eq $bcdState.stageGuid -and -not (Test-Path -LiteralPath (Join-Path $gptEspDir 'EFI\BC250\bc250-stage.efi')) `
        -and (Test-Path -LiteralPath (Join-Path $gptEspDir 'EFI\BC250\tpm\state-a.bin')) `
        -and (Test-Path -LiteralPath (Join-Path $gptEspDir 'EFI\BC250\tpm\state-b.bin'))) 'Revert deletes boot entry + stage files and preserves \EFI\BC250\tpm\state-{a,b}.bin'

    # Separate TPM state removal with explicit confirmation.
    $revTpm = Invoke-EfiStageRevert -ConfirmRemoveTpmState $true -DryRun $false -EspCandidates @($gptCand) `
        -TpmWitnessProvider (New-FakeWitnessProvider 'absent') -BcdRunner $bcdRunner
    Check ($revTpm.ok -and -not (Test-Path -LiteralPath (Join-Path $gptEspDir 'EFI\BC250\tpm'))) 'Revert with -ConfirmRemoveTpmState removes \EFI\BC250\tpm'

    # 14. BitLocker failure refusal and -BitLocker HaveKey bypass.
    $blTrack.state = 'on'; $blTrack.failSuspend = $true
    $blFailPlan = [AmdgpuWddm.EfiStage]::ApplyKeyEnrollment(
        [AmdgpuWddm.EfiStage]::InspectFirmware((New-FakeFwProvider 'p6-setup'), $projectPkHash, $null, $null, $stageCertDer),
        $true, $keyPayloads, $keyWriter, $blSuspender, '', $false)
    Check (-not $blFailPlan.Ok -and $blFailPlan.Refusal -match 'failed to suspend BitLocker') 'BitLocker suspension failure blocks PCR 7 key write'
    $blHaveKey = [AmdgpuWddm.EfiStage]::PlanBitLocker('on', 'HaveKey', [AmdgpuWddm.EfiBitLockerChangeKind]::KeyEnrollmentPcr7)
    Check (-not $blHaveKey.SuspendRequired -and $blHaveKey.Action -ceq 'have-key') 'BitLocker HaveKey keeps protection active'

    # 15. Cold-start Windows PowerShell 5.1 child process: Invoke-EfiStageRevert must bind cleanly before Initialize-EfiStage runs.
    $efiScript = Join-Path $Installer 'efi-stage.ps1'
    $coldCmd = ". '$efiScript'; `$r = Invoke-EfiStageRevert -DryRun `$true -EspCandidates @(); if (`$null -eq `$r) { exit 2 }; exit 0"
    $coldOut = & powershell.exe -NoProfile -NonInteractive -Command $coldCmd 2>&1
    Check ($LASTEXITCODE -eq 0) "cold-start PS 5.1 Invoke-EfiStageRevert binds without TypeNotFound (exit=$LASTEXITCODE, out=$($coldOut -join ' '))"

    # Shared by 15b-15d: one GPT ESP, a reset of the fake BCD store, and a call that reports an exception as data.
    $liveEspDir = Join-Path $work 'esp-live'
    [void][IO.Directory]::CreateDirectory((Join-Path $liveEspDir 'EFI\Microsoft\Boot'))
    $liveCand = New-Object AmdgpuWddm.EspCandidate
    $liveCand.VolumeRoot = $liveEspDir
    $liveCand.Identity = [AmdgpuWddm.EfiVolumeIdentity]::FromGpt([Guid]'77777777-8888-9999-AAAA-BBBBBBBBBBBB')
    $liveCand.PartitionStyle = 'GPT'
    $liveCand.PartitionTypeGuid = [AmdgpuWddm.EfiStageConstants]::GptEspPartitionTypeGuid
    $liveCand.FileSystem = 'FAT32'
    $liveCand.BusType = 'NVMe'
    $liveCand.IsSystem = $true
    $liveCand.IsBoot = $true
    $liveCand.IsOsBootDisk = $true
    $liveCand.HasWindowsBootManager = $true
    $liveStage = Join-Path $liveEspDir 'EFI\BC250\bc250-stage.efi'
    # Synthetic text that is not English, not a copy of a Windows translation: three Hangul syllables.
    $nonLatin = [string][char]0xAC00 + [char]0xB098 + [char]0xB2E4

    function Reset-FakeBcd([string]$Label = 'identifier', [string]$Layout = 'normal', [switch]$Localized) {
        $bcdState.stageGuid = $null; $bcdState.stagePath = $null; $bcdState.stageOpts = $null
        $bcdState.displayOrder = @('{bootmgr}'); $bcdState.bootSequence = @(); $bcdState.calls.Clear()
        $bcdState.idLabel = $Label; $bcdState.layout = $Layout
        if ($Localized) {
            $bcdState.fwHeading = $nonLatin + ' 1'; $bcdState.heading = $nonLatin + ' 2'
            $bcdState.copyText = $nonLatin + ' {0} ' + $nonLatin
        } else {
            $bcdState.fwHeading = 'Firmware Boot Manager'; $bcdState.heading = 'Windows Boot Manager'
            $bcdState.copyText = 'The entry was successfully copied to {0}.'
        }
    }
    function Invoke-Guarded([scriptblock]$Call) {
        try {
            return [pscustomobject]@{ result = (& $Call); thrown = $null }
        } catch {
            return [pscustomobject]@{ result = $null; thrown = $_.Exception.Message }
        }
    }
    function Get-BcdWrites { return @($bcdState.calls | Where-Object { $_ -ne '/enum firmware' }) }
    function Get-Outcome($Guarded, [string]$Field) {
        if ($null -ne $Guarded.thrown) { return 'thrown: ' + $Guarded.thrown }
        if ($null -eq $Guarded.result) { return 'no result' }
        return [string]$Guarded.result.$Field
    }

    # 15b. The live stage signature verifier, built the way install.ps1 builds it (no -SignatureVerifier). With Secure
    # Boot on and a signed stage, a variable of the code that made it was $null when it ran, and the install stopped
    # with "You cannot call a method on a null-valued expression". The only stand-in is Get-AuthenticodeSignature: a function of the calling scope takes its
    # place. $FakeAuthenticodeStatus is the status it reports ('throw': the read fails); the name is unique because the
    # function finds it through the scopes of the code that calls it, and Invoke-EfiStageInstall has a $status.
    function Invoke-LiveVerifierInstall([string]$FwMode, [string]$FakeAuthenticodeStatus) {
        function Get-AuthenticodeSignature {
            param([string]$LiteralPath, $ErrorAction)
            if ($FakeAuthenticodeStatus -eq 'throw') { throw 'simulated Authenticode read failure' }
            return [pscustomobject]@{
                Status = [System.Management.Automation.SignatureStatus]$FakeAuthenticodeStatus
                SignerCertificate = [pscustomobject]@{ RawData = $stageCertDer }
            }
        }
        return (Invoke-Guarded {
            Invoke-EfiStageInstall -Payload $payload -Options (New-EfiStageOptions) -EnableBootEntry $true -PromoteBootEntry $true `
                -DryRun $false -EspCandidates @($liveCand) -FirmwareProvider (New-FakeFwProvider $FwMode) `
                -TpmWitnessProvider (New-FakeWitnessProvider 'absent') -BcdRunner $bcdRunner -BitLockerSuspender $blSuspender
        })
    }
    $blTrack.state = 'off'; $blTrack.failSuspend = $false
    Reset-FakeBcd
    $live = Invoke-LiveVerifierInstall 'p6-user-project-trusted' 'UnknownError'
    Check ($null -eq $live.thrown -and $live.result.ok -and $live.result.layer2.Ok -and $bcdState.stageGuid `
        -and ($bcdState.calls -contains ('/set {fwbootmgr} bootsequence ' + $bcdState.stageGuid))) `
        "live verifier, Secure Boot on, stage signed and in db: the boot entry is written ($(Get-Outcome $live 'refusal'))"
    foreach ($case in @(
            @{ fw = 'p6-user-project-missing-db'; status = 'UnknownError'; want = 'certificate NOT found in UEFI db' },
            @{ fw = 'p6-user-project-trusted'; status = 'HashMismatch'; want = 'Authenticode status HashMismatch' },
            @{ fw = 'p6-user-project-trusted'; status = 'NotSigned'; want = 'Authenticode status NotSigned' },
            @{ fw = 'p6-user-project-trusted'; status = 'throw'; want = 'Get-AuthenticodeSignature failed: simulated' })) {
        Reset-FakeBcd
        $refused = Invoke-LiveVerifierInstall $case.fw $case.status
        Check ($null -eq $refused.thrown -and -not $refused.result.ok -and $refused.result.refusal -match [regex]::Escape($case.want) `
            -and @(Get-BcdWrites).Count -eq 0) "live verifier, $($case.fw), status $($case.status): refused before any bcdedit write ($(Get-Outcome $refused 'refusal'))"
    }
    # The real Get-AuthenticodeSignature on the unsigned test stage: a refusal, not an exception.
    Reset-FakeBcd
    $realRead = Invoke-Guarded {
        Invoke-EfiStageInstall -Payload $payload -Options (New-EfiStageOptions) -EnableBootEntry $true -DryRun $false `
            -EspCandidates @($liveCand) -FirmwareProvider (New-FakeFwProvider 'p6-user-project-trusted') `
            -TpmWitnessProvider (New-FakeWitnessProvider 'absent') -BcdRunner $bcdRunner -BitLockerSuspender $blSuspender
    }
    Check ($null -eq $realRead.thrown -and -not $realRead.result.ok -and $realRead.result.refusal -match 'trusted in UEFI db \(stage image has no Authenticode signature\)' `
        -and @(Get-BcdWrites).Count -eq 0) "live verifier with the real Get-AuthenticodeSignature refuses the unsigned test stage ($(Get-Outcome $realRead 'refusal'))"

    # 15c. A collaborator that throws ends the step with a refusal that names it, and nothing is written.
    $fwTrusted = [AmdgpuWddm.EfiStage]::InspectFirmware((New-FakeFwProvider 'p6-user-project-trusted'), $projectPkHash, $null, $null, $stageCertDer)
    Check ($fwTrusted.SecureBootOn -eq $true -and (Test-Path -LiteralPath $liveStage)) 'collaborator fixture: Secure Boot on, stage staged'
    $sigOk = New-FakeSigVerifier $true $true
    $throwSig = New-Object AmdgpuWddm.DelegateSignatureVerifier ([Func[string, AmdgpuWddm.FirmwareSecureBootReading, AmdgpuWddm.StageSignatureCheck]]{
        param($path, $fw) throw 'simulated verifier failure' })
    $throwBcd = New-Object AmdgpuWddm.DelegateBcdRunner ([Func[string, AmdgpuWddm.EfiBcdRun]]{ param($a) throw 'simulated runner failure' })
    $throwBlRead = New-Object AmdgpuWddm.DelegateBitLockerSuspender ([Func[string]]{ throw 'simulated BitLocker read failure' }),
        ([Func[int, string]]{ param([int]$n) '' })
    $throwBlSuspend = New-Object AmdgpuWddm.DelegateBitLockerSuspender ([Func[string]]{ 'on' }),
        ([Func[int, string]]{ param([int]$n) throw 'simulated BitLocker suspend failure' })
    foreach ($case in @(
            @{ name = 'signature verifier'; sig = $throwSig; bcd = $bcdRunner; bl = $null; want = 'signature check of bc250-stage.efi failed: simulated verifier failure' },
            @{ name = 'bcdedit runner'; sig = $sigOk; bcd = $throwBcd; bl = $null; want = 'the bcdedit runner failed: simulated runner failure' },
            @{ name = 'BitLocker state'; sig = $sigOk; bcd = $bcdRunner; bl = $throwBlRead; want = 'the BitLocker state could not be read: simulated' },
            @{ name = 'BitLocker suspension'; sig = $sigOk; bcd = $bcdRunner; bl = $throwBlSuspend; want = 'the BitLocker suspender failed: simulated' })) {
        Reset-FakeBcd
        $c = $case
        $g = Invoke-Guarded { [AmdgpuWddm.EfiStage]::EnableBootEntryOneTime($liveEspDir, 'gpt-nvme', (New-EfiStageOptions), $fwTrusted, $c.sig, $c.bcd, $c.bl, '', $true, $false) }
        Check ($null -eq $g.thrown -and -not $g.result.Ok -and $g.result.Refusal -match [regex]::Escape($c.want) -and @(Get-BcdWrites).Count -eq 0) `
            "a $($c.name) that throws gives a refusal that names it, no bcdedit write ($(Get-Outcome $g 'Refusal'))"
    }
    $fwSetup = [AmdgpuWddm.EfiStage]::InspectFirmware((New-FakeFwProvider 'p6-setup'), $projectPkHash, $null, $null, $stageCertDer)
    $throwKeys = New-Object AmdgpuWddm.DelegateKeyWriter ([Func[string, [byte[]], string]]{ param([string]$n, [byte[]]$d) throw 'simulated key write failure' })
    $blTrack.state = 'off'; $blTrack.failSuspend = $false
    foreach ($case in @(
            @{ name = 'Secure Boot key writer'; kw = $throwKeys; bl = $blSuspender; want = 'the key writer failed: simulated key write failure' },
            @{ name = 'BitLocker state before key enrollment'; kw = $keyWriter; bl = $throwBlRead; want = 'the BitLocker state could not be read: simulated' })) {
        $c = $case
        $keyWrites.Clear()
        $g = Invoke-Guarded { [AmdgpuWddm.EfiStage]::ApplyKeyEnrollment($fwSetup, $true, $keyPayloads, $c.kw, $c.bl, '', $false) }
        Check ($null -eq $g.thrown -and -not $g.result.Ok -and $g.result.Refusal -match [regex]::Escape($c.want) -and $keyWrites.Count -eq 0) `
            "a $($c.name) that throws gives a refusal that names it ($(Get-Outcome $g 'Refusal'))"
    }
    # A library without FirmwareDbSignatureVerifier fails this check instead of stopping the test run.
    $dbVerifierType = 'AmdgpuWddm.FirmwareDbSignatureVerifier' -as [type]
    Check ($null -ne $dbVerifierType) 'EfiStage.cs has FirmwareDbSignatureVerifier, the stage verifier with UEFI db as trust root'
    if ($null -ne $dbVerifierType) {
        $readSigned = [Func[string, AmdgpuWddm.StageAuthenticodeReading]]{
            param([string]$p)
            $x = New-Object AmdgpuWddm.StageAuthenticodeReading
            $x.Signed = $true; $x.SignerCertificateDer = [Text.Encoding]::ASCII.GetBytes('PROJECT-STAGE-SIGNER-CERT')
            return $x
        }
        $throwFw = New-Object AmdgpuWddm.DelegateFirmwareVariableProvider ([Func[string, string, AmdgpuWddm.FirmwareVariableResult]]{ param($n, $g) throw 'simulated UEFI read failure' })
        # A db read that returns an error, as the native provider does without the privilege (1314): the reason says that
        # db could not be read, not that the certificate is missing from it.
        $failFw = New-Object AmdgpuWddm.DelegateFirmwareVariableProvider ([Func[string, string, AmdgpuWddm.FirmwareVariableResult]]{
            param($n, $g)
            $r = New-Object AmdgpuWddm.FirmwareVariableResult
            $r.Win32Error = 1314
            return $r
        })
        foreach ($case in @(
                @{ name = 'no Authenticode reader'; read = $null; fw = (New-FakeFwProvider 'p6-user-project-trusted'); want = 'no Authenticode reader' },
                @{ name = 'no firmware provider'; read = $readSigned; fw = $null; want = 'no UEFI variable provider' },
                @{ name = 'a reader that throws'; read = ([Func[string, AmdgpuWddm.StageAuthenticodeReading]]{ param([string]$p) throw 'simulated read failure' }); fw = (New-FakeFwProvider 'p6-user-project-trusted'); want = 'could not be read: simulated read failure' },
                @{ name = 'a db read that throws'; read = $readSigned; fw = $throwFw; want = 'UEFI db could not be read: simulated UEFI read failure' },
                @{ name = 'a db read that fails'; read = $readSigned; fw = $failFw; want = 'UEFI db could not be read (Win32 error 1314)' })) {
            $c = $case
            $g = Invoke-Guarded { (New-Object AmdgpuWddm.FirmwareDbSignatureVerifier -ArgumentList @($c.read, $c.fw)).Verify($liveStage, $fwTrusted) }
            Check ($null -eq $g.thrown -and -not $g.result.TrustedByDb -and $g.result.Detail -match [regex]::Escape($c.want)) `
                "FirmwareDbSignatureVerifier with $($c.name): no trust, a reason, no exception ($(Get-Outcome $g 'Detail'))"
        }
        $g = Invoke-Guarded { (New-Object AmdgpuWddm.FirmwareDbSignatureVerifier -ArgumentList @($readSigned, (New-FakeFwProvider 'p6-user-project-trusted'))).Verify($liveStage, $fwTrusted) }
        Check ($null -eq $g.thrown -and $g.result.Signed -and $g.result.TrustedByDb) "FirmwareDbSignatureVerifier trusts a signer that UEFI db holds ($($g.thrown))"
    }
    # The verifier as install.ps1 builds it: no -FirmwareProvider, so db is read through the native provider of this
    # host (the branch of the variable that was $null in 39v5). The stand-in reader reports a signed stage, so the db
    # read is reached. This host has no project certificate in db, and a test without elevation cannot read db: no
    # trust and a reason, never an exception.
    function Invoke-DefaultProviderVerify {
        function Get-AuthenticodeSignature {
            param([string]$LiteralPath, $ErrorAction)
            return [pscustomobject]@{
                Status = [System.Management.Automation.SignatureStatus]::Valid
                SignerCertificate = [pscustomobject]@{ RawData = $stageCertDer }
            }
        }
        $verifier = New-LiveStageSignatureVerifier
        return (Invoke-Guarded { $verifier.Verify($liveStage, $fwTrusted) })
    }
    $g = Invoke-DefaultProviderVerify
    Check ($null -eq $g.thrown -and $g.result.Signed -and -not $g.result.TrustedByDb `
        -and $g.result.Detail -match '^signed by [0-9A-Fa-f]{12}, (UEFI db could not be read \(Win32 error \d+\)|certificate NOT found in UEFI db)$') `
        "the live verifier with the native db reader of this host: signed, no trust, a reason, no exception ($(Get-Outcome $g 'Detail'))"

    # 15d. bcdedit in the language of Windows. bcdedit translates the label of the identifier line and the headings
    # (bcdedit.exe.mui holds "identifier              %1"); the element names come from bcdedit.exe and stay English.
    # The labels here are synthetic: Latin letters that are not English, Hangul syllables, and a label longer than the
    # 24-character column of bcdedit, so that one space follows it. Each one with aliases and with the GUIDs of /v.
    function New-BcdEnumText([string]$Label, [string]$FwId, [string]$BmId) {
        $pad = $Label + (' ' * [Math]::Max(1, 24 - $Label.Length))
        return (@(
            ($nonLatin + ' 1'), '-----------', ($pad + $FwId),
            ('displayorder            ' + $BmId), '                        {dddddddd-1111-2222-3333-444444444444}',
            'bootsequence            {dddddddd-1111-2222-3333-444444444444}', 'timeout                 1', '',
            ($nonLatin + ' 2'), '-----------', ($pad + $BmId),
            'path                    \EFI\Microsoft\Boot\bootmgfw.efi', 'default                 {current}',
            'resumeobject            {cccccccc-1111-2222-3333-444444444444}', 'displayorder            {current}', '',
            ($nonLatin + ' 3'), '-----------', ($pad + '{dddddddd-1111-2222-3333-444444444444}'),
            'path                    \EFI\BC250\bc250-stage.efi', 'description             BC-250 EFI Stage',
            'default                 {current}', 'resumeobject            {cccccccc-1111-2222-3333-444444444444}',
            'loadoptions             unlock=1 tpm=1') -join "`r`n")
    }
    $stageId = '{dddddddd-1111-2222-3333-444444444444}'
    foreach ($label in @('identifier', 'Kennung-Probe', $nonLatin, ('x' * 30))) {
        foreach ($ids in @(@('{fwbootmgr}', '{bootmgr}'), @('{a5a30fa2-3d06-4e9f-b5f4-a01df9d1fcba}', '{9dea862c-5cdd-4e70-acc1-f32b344d4795}'))) {
            $st = [AmdgpuWddm.EfiStage]::ParseBcdFirmwareEnum((New-BcdEnumText $label $ids[0] $ids[1]))
            Check ($st.Readable -and $st.BootMgrGuid -ceq $ids[1] -and $st.BootMgrPath -ceq '\EFI\Microsoft\Boot\bootmgfw.efi' `
                -and ($st.DisplayOrder -join ',') -ceq ($ids[1] + ',' + $stageId) -and ($st.BootSequence -join ',') -ceq $stageId `
                -and $null -ne $st.StageEntry -and $st.StageEntry.Guid -ceq $stageId -and $st.StageEntry.LoadOptions -ceq 'unlock=1 tpm=1' `
                -and $st.StageEntry.Description -ceq 'BC-250 EFI Stage') `
                "bcdedit /enum firmware with identifier label of $($label.Length) characters ($(if ($label -match '^[ -~]+$') { $label } else { 'non-Latin' })), $($ids[1]): same reading as English (error: $($st.Error))"
        }
    }
    # Fail closed: a block without exactly one identifier under its dashes makes the whole reading unreadable.
    $good = New-BcdEnumText 'identifier' '{fwbootmgr}' '{bootmgr}'
    $bmLine = "-----------`r`nidentifier" + (' ' * 14) + '{bootmgr}'
    Check ($good.Contains($bmLine + "`r`n") -and [AmdgpuWddm.EfiStage]::ParseBcdFirmwareEnum($good).Readable) 'fail-closed fixture: the English reading is readable'
    # A label in a right-to-left language can come with direction marks (format characters, which print nothing) next
    # to the identifier. They are not part of the identifier: the reading is the same as without them.
    $lrm = [string][char]0x200E; $rlm = [string][char]0x200F
    foreach ($case in @(
            @{ name = 'a left-to-right mark before the identifier'; text = $good.Replace($bmLine, $bmLine.Replace('{bootmgr}', $lrm + '{bootmgr}')) },
            @{ name = 'a right-to-left mark after the identifier'; text = $good.Replace($bmLine, $bmLine + $rlm) },
            @{ name = 'direction marks around the label'; text = $good.Replace($bmLine, $bmLine.Replace('identifier', $rlm + 'identifier' + $lrm)) })) {
        $st = [AmdgpuWddm.EfiStage]::ParseBcdFirmwareEnum($case.text)
        # -cne compares with the culture, which ignores the marks: an ordinal compare shows that the fixture has them.
        Check (-not [string]::Equals($case.text, $good, [StringComparison]::Ordinal) -and $st.Readable -and $st.BootMgrGuid -ceq '{bootmgr}' -and $null -ne $st.StageEntry -and $st.StageEntry.Guid -ceq $stageId) `
            "bcdedit /enum firmware with $($case.name): same reading as without it ($($st.Error))"
    }
    foreach ($case in @(
            @{ name = 'no identifier line'; text = $good.Replace($bmLine + "`r`n", "-----------`r`n") },
            @{ name = 'two identifiers on the line'; text = $good.Replace($bmLine, $bmLine + ' {current}') },
            @{ name = 'an empty line under the dashes'; text = $good.Replace($bmLine, $bmLine.Replace("`r`n", "`r`n`r`n")) },
            @{ name = 'dashes at the end'; text = ($good + "`r`n`r`nX`r`n---") },
            @{ name = 'no output'; text = '' },
            # Windows Boot Manager always has a path. Without one the element names are not the ones the parser knows
            # (a bcdedit that translates them), and a stage entry would not be found either.
            @{ name = 'a Windows Boot Manager without its path'; text = $good.Replace("path                    \EFI\Microsoft\Boot\bootmgfw.efi`r`n", '') },
            @{ name = 'translated element names'; text = $good.Replace("`npath  ", "`nsciezka") })) {
        $st = [AmdgpuWddm.EfiStage]::ParseBcdFirmwareEnum($case.text)
        Check (-not $st.Readable -and $st.Error -match 'unexpected bcdedit /enum firmware output') "bcdedit /enum firmware with $($case.name) is unreadable ($($st.Error))"
    }

    # The consumers on a Windows in another language: install writes the entry once, the status sees it (the input of
    # the PCR 0 BitLocker decision of Layer 1), a second install does not copy {bootmgr} again, the confirmation promotes
    # it, and the revert deletes it before it deletes the stage files.
    Reset-FakeBcd -Label $nonLatin -Localized
    $blTrack.state = 'off'
    $locArgs = @{
        Payload = $payload; Options = (New-EfiStageOptions); EnableBootEntry = $true; DryRun = $false; EspCandidates = @($liveCand)
        FirmwareProvider = (New-FakeFwProvider 'stock'); TpmWitnessProvider = (New-FakeWitnessProvider 'absent')
        SignatureVerifier = (New-FakeSigVerifier $false $false); BcdRunner = $bcdRunner; BitLockerSuspender = $blSuspender
    }
    $loc = Invoke-Guarded { Invoke-EfiStageInstall @locArgs }
    Check ($null -eq $loc.thrown -and $loc.result.ok -and $bcdState.stageGuid -and ($bcdState.bootSequence -contains $bcdState.stageGuid)) `
        "bcdedit in another language: install writes the stage boot entry ($(Get-Outcome $loc 'refusal'))"
    $locStatus = Get-EfiStageStatus -EspCandidates @($liveCand) -FirmwareProvider (New-FakeFwProvider 'stock') `
        -TpmWitnessProvider (New-FakeWitnessProvider 'absent') -BcdRunner $bcdRunner
    Check ($locStatus.boot.Readable -and $null -ne $locStatus.boot.StageEntry -and $locStatus.boot.StageEntry.Guid -ceq $bcdState.stageGuid) `
        'bcdedit in another language: the status reads the existing stage entry'
    $bcdState.calls.Clear()
    $blTrack.state = 'on'
    $locAgain = Invoke-Guarded { Invoke-EfiStageInstall @locArgs }
    $blTrack.state = 'off'
    Check ($null -eq $locAgain.thrown -and $locAgain.result.ok -and @($bcdState.calls | Where-Object { $_ -like '/copy*' }).Count -eq 0) `
        'bcdedit in another language: a second install updates the entry and does not copy {bootmgr} again'
    Check ($null -eq $locAgain.thrown -and $locAgain.result.layer1 -and ($locAgain.result.layer1.Steps -contains 'suspend BitLocker for 1 restart before updating bc250-stage.efi (PCR 0)')) `
        'bcdedit in another language: with BitLocker on, the update of an active stage suspends BitLocker first (PCR 0)'
    $locPromo = Invoke-Guarded { Invoke-EfiStageConfirmAndPromote -DryRun $false -EspCandidates @($liveCand) `
        -TpmWitnessProvider (New-FakeWitnessProvider 'confirmed' $liveCand.Identity) -BcdRunner $bcdRunner }
    Check ($null -eq $locPromo.thrown -and $locPromo.result.Ok -and $bcdState.displayOrder[0] -ceq $bcdState.stageGuid) `
        'bcdedit in another language: the confirmation promotes the stage entry'
    $locCfg = Invoke-Guarded { [AmdgpuWddm.EfiStage]::ConfigureStageOptions($liveEspDir, 'gpt-nvme', (New-EfiStageOptions -CoreUnlock $false), $bcdRunner, $false) }
    Check ($null -eq $locCfg.thrown -and $locCfg.result.Ok -and $bcdState.stageOpts -match 'unlock=0') `
        "bcdedit in another language: a change of the stage options reaches the load options of the entry ($(Get-Outcome $locCfg 'Refusal'))"
    $locEntry = $bcdState.stageGuid
    $locRev = Invoke-Guarded { Invoke-EfiStageRevert -ConfirmRemoveTpmState $false -DryRun $false -EspCandidates @($liveCand) `
        -TpmWitnessProvider (New-FakeWitnessProvider 'absent') -BcdRunner $bcdRunner }
    Check ($null -eq $locRev.thrown -and $locRev.result.ok -and ($bcdState.calls -contains ('/delete ' + $locEntry + ' /f')) `
        -and $null -eq $bcdState.stageGuid -and -not (Test-Path -LiteralPath $liveStage)) `
        'bcdedit in another language: the revert deletes the stage entry, then the stage files'

    # An unreadable reading stops every consumer before its first bcdedit write, and the revert keeps the stage files.
    Reset-FakeBcd -Layout 'no-identifier'
    $bcdState.stageGuid = '{bbbbbbbb-1111-2222-3333-444444444444}'; $bcdState.stagePath = '\EFI\BC250\bc250-stage.efi'
    $unInst = Invoke-Guarded { Invoke-EfiStageInstall @locArgs }
    $unPromo = Invoke-Guarded { Invoke-EfiStageConfirmAndPromote -DryRun $false -EspCandidates @($liveCand) `
        -TpmWitnessProvider (New-FakeWitnessProvider 'confirmed' $liveCand.Identity) -BcdRunner $bcdRunner }
    $unRev = Invoke-Guarded { Invoke-EfiStageRevert -ConfirmRemoveTpmState $false -DryRun $false -EspCandidates @($liveCand) `
        -TpmWitnessProvider (New-FakeWitnessProvider 'absent') -BcdRunner $bcdRunner }
    Check ($null -eq $unInst.thrown -and -not $unInst.result.ok -and $unInst.result.refusal -match 'cannot read firmware boot entries' `
        -and $null -eq $unPromo.thrown -and -not $unPromo.result.Ok -and $unPromo.result.Refusal -match 'cannot read firmware boot entries' `
        -and $null -eq $unRev.thrown -and -not $unRev.result.ok -and $unRev.result.refusal -match 'cannot read firmware boot entries' `
        -and @(Get-BcdWrites).Count -eq 0 -and (Test-Path -LiteralPath $liveStage)) `
        "unreadable bcdedit output: install, confirmation and revert refuse with no bcdedit write, and the stage files stay ($($unInst.thrown)$($unPromo.thrown)$($unRev.thrown))"
    $liveCfgFile = Join-Path $liveEspDir 'EFI\BC250\bc250-stage.cfg'
    $cfgBefore = $(if (Test-Path -LiteralPath $liveCfgFile) { (Get-FileHash -LiteralPath $liveCfgFile).Hash } else { 'missing' })
    $unCfg = Invoke-Guarded { [AmdgpuWddm.EfiStage]::ConfigureStageOptions($liveEspDir, 'gpt-nvme', (New-EfiStageOptions -PreOsTpm $false), $bcdRunner, $false) }
    Check ($null -eq $unCfg.thrown -and -not $unCfg.result.Ok -and -not $unCfg.result.Mutated -and $unCfg.result.Refusal -match 'cannot read firmware boot entries' `
        -and @(Get-BcdWrites).Count -eq 0 -and (Test-Path -LiteralPath $liveCfgFile) -and (Get-FileHash -LiteralPath $liveCfgFile).Hash -eq $cfgBefore) `
        "unreadable bcdedit output: a change of the stage options refuses before it writes the ESP or the entry ($(Get-Outcome $unCfg 'Refusal'))"
    # An unreadable reading does not show that no entry starts the stage. With the stage on the ESP, Layer 1 takes the
    # branch of an active entry: BitLocker on is suspended before the stage is replaced (PCR 0). Layer 2 still refuses.
    $blTrack.state = 'on'; $blTrack.suspends = 0
    $unUpd = Invoke-Guarded { Invoke-EfiStageInstall @locArgs }
    $blTrack.state = 'off'
    Check ($null -eq $unUpd.thrown -and $unUpd.result.layer1 -and ($unUpd.result.layer1.Steps -contains 'suspend BitLocker for 1 restart before updating bc250-stage.efi (PCR 0)') `
        -and $blTrack.suspends -ge 1 -and -not $unUpd.result.ok -and $unUpd.result.refusal -match 'cannot read firmware boot entries' -and @(Get-BcdWrites).Count -eq 0) `
        "unreadable bcdedit output: with BitLocker on and the stage on the ESP, Layer 1 suspends BitLocker before the update (PCR 0) and Layer 2 still refuses ($(Get-Outcome $unUpd 'refusal'); layer 1: $(if ($unUpd.result.layer1) { $unUpd.result.layer1.Steps -join ' | ' }))"
    Reset-FakeBcd

    # 15e. A boot entry starts the stage on the ESP and Secure Boot is on: the new stage passes its signature check
    # before anything changes. A refusal keeps the stage that starts now: no BitLocker suspension, no ESP write, no
    # bcdedit write, in a real run and in a dry run.
    $oldStageBytes = [Text.Encoding]::ASCII.GetBytes('MZ-OLD-STAGE-THAT-STARTS-NOW')
    $f3Args = @{
        Payload = $payload; Options = (New-EfiStageOptions); EnableBootEntry = $true; EspCandidates = @($liveCand)
        FirmwareProvider = (New-FakeFwProvider 'p6-user-project-trusted'); TpmWitnessProvider = (New-FakeWitnessProvider 'absent')
        BcdRunner = $bcdRunner; BitLockerSuspender = $blSuspender
    }
    foreach ($case in @(
            @{ name = 'an unsigned new stage'; sig = (New-FakeSigVerifier $false $false); dry = $false },
            @{ name = 'a new stage whose signer is not in db'; sig = (New-FakeSigVerifier $true $false); dry = $false },
            @{ name = 'an unsigned new stage, dry run'; sig = (New-FakeSigVerifier $false $false); dry = $true })) {
        [IO.File]::WriteAllBytes($liveStage, $oldStageBytes)
        $oldHash = (Get-FileHash -LiteralPath $liveStage).Hash
        Reset-FakeBcd
        $bcdState.stageGuid = '{bbbbbbbb-1111-2222-3333-444444444444}'; $bcdState.stagePath = '\EFI\BC250\bc250-stage.efi'
        $blTrack.state = 'on'; $blTrack.suspends = 0
        $c = $case
        $g = Invoke-Guarded { Invoke-EfiStageInstall @f3Args -SignatureVerifier $c.sig -DryRun $c.dry }
        $blTrack.state = 'off'
        Check ($null -eq $g.thrown -and -not $g.result.ok -and $g.result.layer1 -and -not $g.result.layer1.Ok `
            -and $g.result.refusal -match 'not signed by a certificate trusted in UEFI db.*the stage that a boot entry starts is kept' `
            -and (Get-FileHash -LiteralPath $liveStage).Hash -eq $oldHash -and $blTrack.suspends -eq 0 -and @(Get-BcdWrites).Count -eq 0) `
            "Secure Boot on, an entry starts the stage, $($c.name): refused before BitLocker, the ESP and bcdedit, the old stage stays ($(Get-Outcome $g 'refusal'); suspends $($blTrack.suspends))"
    }
    # The control: a trusted new stage replaces the old one, after the BitLocker suspension.
    [IO.File]::WriteAllBytes($liveStage, $oldStageBytes)
    Reset-FakeBcd
    $bcdState.stageGuid = '{bbbbbbbb-1111-2222-3333-444444444444}'; $bcdState.stagePath = '\EFI\BC250\bc250-stage.efi'
    $blTrack.state = 'on'; $blTrack.suspends = 0
    $g = Invoke-Guarded { Invoke-EfiStageInstall @f3Args -SignatureVerifier (New-FakeSigVerifier $true $true) -DryRun $false }
    $blTrack.state = 'off'
    Check ($null -eq $g.thrown -and $g.result.layer1 -and $g.result.layer1.Ok -and $blTrack.suspends -ge 1 `
        -and (Get-FileHash -LiteralPath $liveStage).Hash -eq $payload.StageSha256) `
        "Secure Boot on, an entry starts the stage, a trusted new stage: Layer 1 suspends BitLocker and replaces the stage ($(Get-Outcome $g 'refusal'))"
    Reset-FakeBcd

    # The rule of ApplyLayer1Files itself: the check runs only when an entry can start the stage and Secure Boot is on;
    # with the keys of the same run after Layer 1 a signature is enough; the file that the check read is the file
    # that is staged.
    $f3Esp = Join-Path $work 'esp-f3'
    $f3Src = Join-Path $work 'pkg-f3'
    [void][IO.Directory]::CreateDirectory($f3Src)
    $f3Stage = Join-Path $f3Src 'bc250-stage.efi'
    $f3EspStage = Join-Path $f3Esp 'EFI\BC250\bc250-stage.efi'
    $f3Payload = New-Object AmdgpuWddm.EfiStagePayload
    $f3Payload.StageFilePath = $f3Stage; $f3Payload.DbEslPath = $payload.DbEslPath; $f3Payload.DbxEslPath = $payload.DbxEslPath
    $f3Payload.Version = '0.7.250-f3.1'
    $f3Payload.TermsFilePath = $srcTerms
    $fwOff = [AmdgpuWddm.EfiStage]::InspectFirmware((New-FakeFwProvider 'stock'), '', $null, $null, $null)
    $changeSig = New-Object AmdgpuWddm.DelegateSignatureVerifier ([Func[string, AmdgpuWddm.FirmwareSecureBootReading, AmdgpuWddm.StageSignatureCheck]]{
        param($path, $fw)
        [IO.File]::WriteAllBytes($path, [Text.Encoding]::ASCII.GetBytes('MZ-SWAPPED-DURING-CHECK'))
        $x = New-Object AmdgpuWddm.StageSignatureCheck
        $x.Signed = $true; $x.TrustedByDb = $true; $x.Detail = 'signed and in db'
        return $x
    })
    foreach ($case in @(
            @{ name = 'signed, not in db, keys follow'; entry = $true; fw = $fwTrusted; sig = (New-FakeSigVerifier $true $false); keys = $true; ok = $true; want = '' },
            @{ name = 'unsigned, keys follow'; entry = $true; fw = $fwTrusted; sig = (New-FakeSigVerifier $false $false); keys = $true; ok = $false; want = 'bc250-stage.efi is not signed \(' },
            @{ name = 'signed, not in db, no keys'; entry = $true; fw = $fwTrusted; sig = (New-FakeSigVerifier $true $false); keys = $false; ok = $false; want = 'not signed by a certificate trusted in UEFI db' },
            @{ name = 'no verifier'; entry = $true; fw = $fwTrusted; sig = $null; keys = $false; ok = $false; want = 'no signature verifier is available' },
            @{ name = 'untrusted, no entry (Layer 2 checks it)'; entry = $false; fw = $fwTrusted; sig = (New-FakeSigVerifier $false $false); keys = $false; ok = $true; want = '' },
            @{ name = 'untrusted, Secure Boot off'; entry = $true; fw = $fwOff; sig = (New-FakeSigVerifier $false $false); keys = $false; ok = $true; want = '' },
            @{ name = 'a source changed during its check'; entry = $true; fw = $fwTrusted; sig = $changeSig; keys = $false; ok = $false; want = 'changed during its signature check' })) {
        if (Test-Path -LiteralPath $f3Esp) { Remove-Item -LiteralPath $f3Esp -Recurse -Force }
        [void][IO.Directory]::CreateDirectory((Split-Path $f3EspStage))
        [IO.File]::WriteAllBytes($f3EspStage, $oldStageBytes)
        [IO.File]::WriteAllBytes($f3Stage, [Text.Encoding]::ASCII.GetBytes('MZ-NEW-STAGE-F3'))
        $c = $case
        $g = Invoke-Guarded { [AmdgpuWddm.EfiStage]::ApplyLayer1Files($f3Esp, $f3Payload, (New-EfiStageOptions), 'gpt-nvme', $false, $c.entry, $null, '', $c.fw, $c.sig, $c.keys) }
        $espNow = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($f3EspStage))
        $good = $(if ($c.ok) { $null -eq $g.thrown -and $g.result.Ok -and $espNow -ceq 'MZ-NEW-STAGE-F3' }
                  else { $null -eq $g.thrown -and -not $g.result.Ok -and -not $g.result.Mutated -and $g.result.Refusal -match $c.want -and $espNow -ceq 'MZ-OLD-STAGE-THAT-STARTS-NOW' })
        Check $good "ApplyLayer1Files, $($c.name): $(if ($c.ok) { 'staged' } else { 'refused, the old stage stays' }) ($(Get-Outcome $g 'Refusal'); ESP: $espNow)"
    }

    # The inputs of the call are read before the first change of this system. A kit whose additional
    # terms are a title alone is refused, and BitLocker stays as it was: a refusal leaves no trace.
    $stubTermsDir = Join-Path $work 'pkg-stub-terms'
    [void][IO.Directory]::CreateDirectory($stubTermsDir)
    $stubTermsFile = Join-Path $stubTermsDir 'LICENSE-EFI-TPM.md'
    [IO.File]::WriteAllText($stubTermsFile, "# Additional terms`r`n")
    $stubPayloadL1 = New-Object AmdgpuWddm.EfiStagePayload
    $stubPayloadL1.StageFilePath = $f3Stage; $stubPayloadL1.DbEslPath = $payload.DbEslPath
    $stubPayloadL1.DbxEslPath = $payload.DbxEslPath; $stubPayloadL1.Version = '0.7.250-stub.1'
    $stubPayloadL1.TermsFilePath = $stubTermsFile
    if (Test-Path -LiteralPath $f3Esp) { Remove-Item -LiteralPath $f3Esp -Recurse -Force }
    [void][IO.Directory]::CreateDirectory((Split-Path $f3EspStage))
    [IO.File]::WriteAllBytes($f3EspStage, $oldStageBytes)
    [IO.File]::WriteAllBytes($f3Stage, [Text.Encoding]::ASCII.GetBytes('MZ-NEW-STAGE-F3'))
    $blTrack.suspends = 0
    $gStub = Invoke-Guarded { [AmdgpuWddm.EfiStage]::ApplyLayer1Files($f3Esp, $stubPayloadL1, (New-EfiStageOptions), 'gpt-nvme', $false, $true, $blSuspender, '', $fwTrusted, (New-FakeSigVerifier $true $true), $false) }
    $espAfterStub = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($f3EspStage))
    Check ($null -eq $gStub.thrown -and -not $gStub.result.Ok -and -not $gStub.result.Mutated `
        -and $gStub.result.Refusal -match 'does not hold the additional terms' `
        -and $blTrack.suspends -eq 0 -and $espAfterStub -ceq 'MZ-OLD-STAGE-THAT-STARTS-NOW') `
        "ApplyLayer1Files refuses a kit whose terms are a title alone before it suspends BitLocker (suspends=$($blTrack.suspends); $(Get-Outcome $gStub 'Refusal'))"

    # The digest for the copy comes from the read that checked the text, so the bytes that go onto a
    # medium are the bytes that the check read.
    $saidTerms = ''
    $isTerms = [AmdgpuWddm.EfiStage]::TermsFileIsTheTerms($srcTerms, [ref]$saidTerms)
    Check ($isTerms -and $saidTerms -eq [AmdgpuWddm.EfiStage]::Sha256File($srcTerms)) `
        'the check of the terms gives the digest of the bytes that it read'

    # 16. Full Stock BIOS + Nagi EFI + CKS kit (pk/kek/db/dbx.esl + {PolicyID}.cip + bc250-stage.cfg preserving ui.*).
    $fullPkgDir = Join-Path $work 'pkg-full'
    $gptUsbDir = Join-Path $work 'esp-gpt-usb'
    $cleanMbrDir = Join-Path $work 'esp-mbr-clean'
    $grubMbrDir = Join-Path $work 'esp-mbr-grub'
    foreach ($d in @($fullPkgDir, $gptUsbDir, $cleanMbrDir, $grubMbrDir)) { [void][IO.Directory]::CreateDirectory($d) }
    $cipName = '{80EEF273-11EB-4F7E-ABD9-337BA3354ECD}.cip'
    [IO.File]::WriteAllBytes((Join-Path $fullPkgDir 'bc250-stage.efi'), [Text.Encoding]::ASCII.GetBytes('MZ-SIGNED-STAGE-CKS'))
    [IO.File]::WriteAllBytes((Join-Path $fullPkgDir 'pk.esl'), [Text.Encoding]::ASCII.GetBytes('EFI-PK-ESL'))
    [IO.File]::WriteAllBytes((Join-Path $fullPkgDir 'kek.esl'), [Text.Encoding]::ASCII.GetBytes('EFI-KEK-ESL'))
    [IO.File]::WriteAllBytes((Join-Path $fullPkgDir 'db.esl'), [Text.Encoding]::ASCII.GetBytes('EFI-DB-ESL'))
    [IO.File]::WriteAllBytes((Join-Path $fullPkgDir 'dbx.esl'), [Text.Encoding]::ASCII.GetBytes('EFI-DBX-ESL'))
    [IO.File]::WriteAllBytes((Join-Path $fullPkgDir $cipName), [Text.Encoding]::ASCII.GetBytes('PKCS7-SIGNED-CKS-POLICY'))
    Copy-Item -LiteralPath $termsSource -Destination (Join-Path $fullPkgDir 'LICENSE-EFI-TPM.md') -Force
    $fullPayload = Get-EfiStagePayload -EfiStageDir $fullPkgDir
    $fullPayload.Version = '0.7.250-cks.1'
    Check ($fullPayload.PkEslPath -and $fullPayload.KekEslPath -and $fullPayload.CksPolicyFileName -ceq $cipName) 'Get-EfiStagePayload discovers pk.esl, kek.esl, and {PolicyID}.cip'

    # Negative controls on CKS policy staging.
    $badCipPayload = New-Object AmdgpuWddm.EfiStagePayload
    $badCipPayload.CksPolicyPath = $fullPayload.CksPolicyPath
    $badCipPayload.CksPolicyFileName = '..\evil.cip'
    $badCipRes = [AmdgpuWddm.EfiStage]::ApplyCksPolicy($gptUsbDir, $badCipPayload, $false)
    Check (-not $badCipRes.Ok -and $badCipRes.Refusal -match 'invalid CKS policy filename') 'CKS policy rejects path traversal filename'
    $badCipPayload.CksPolicyFileName = $cipName
    $badCipPayload.CksPolicySha256 = ('0' * 64)
    $badCipHash = [AmdgpuWddm.EfiStage]::ApplyCksPolicy($gptUsbDir, $badCipPayload, $false)
    Check (-not $badCipHash.Ok -and $badCipHash.Refusal -match 'SHA-256') 'CKS policy rejects SHA-256 mismatch'

    # 17. GPT USB system disk (M.2 eGPU scenario: USB bus + GPT ESP, no NVMe): Layer 1 + CKS + Layer 2 NVRAM + ui.* preservation.
    $gptUsbBc250 = Join-Path $gptUsbDir 'EFI\BC250'
    [void][IO.Directory]::CreateDirectory($gptUsbBc250)
    [IO.File]::WriteAllText((Join-Path $gptUsbBc250 'bc250-stage.cfg'), "ui.holiday=1`nui.mascot=0`nui.timeout_ms=4000`n", [Text.Encoding]::ASCII)
    $gptUsbId = [AmdgpuWddm.EfiVolumeIdentity]::FromGpt([Guid]'22222222-3333-4444-5555-666666666666')
    $gptUsbCand = New-Object AmdgpuWddm.EspCandidate
    $gptUsbCand.VolumeRoot = $gptUsbDir
    $gptUsbCand.Identity = $gptUsbId
    $gptUsbCand.PartitionStyle = 'GPT'
    $gptUsbCand.PartitionTypeGuid = [AmdgpuWddm.EfiStageConstants]::GptEspPartitionTypeGuid
    $gptUsbCand.FileSystem = 'FAT32'
    $gptUsbCand.BusType = 'USB'
    $gptUsbCand.IsSystem = $true
    $gptUsbCand.IsBoot = $true
    $gptUsbCand.HasWindowsBootManager = $true

    $bcdState.stageGuid = $null; $bcdState.stagePath = $null; $bcdState.stageOpts = $null
    $bcdState.displayOrder = @('{bootmgr}'); $bcdState.bootSequence = @(); $bcdState.calls.Clear()
    $blTrack.state = 'off'; $blTrack.failSuspend = $false; $blTrack.suspends = 0
    $cksOpts = New-EfiStageOptions -CoreUnlock $true -PreOsTpm $true -Iommu $true -SbMode 'enforce' -SbWindows '1'
    $gptUsbRes = Invoke-EfiStageInstall -Payload $fullPayload -Options $cksOpts `
        -EnableBootEntry $true -EnableMbrUsbFallback $true -InstallCksPolicy $true -DryRun $false `
        -EspCandidates @($gptUsbCand) -FirmwareProvider (New-FakeFwProvider 'stock') `
        -TpmWitnessProvider (New-FakeWitnessProvider 'absent') -SignatureVerifier (New-FakeSigVerifier $false $false) `
        -BcdRunner $bcdRunner -BitLockerSuspender $blSuspender
    Check ($gptUsbRes.ok -and $gptUsbRes.media_route -ceq 'gpt-usb') "GPT USB install with CKS succeeded ($($gptUsbRes.refusal))"
    $writtenCfg = [IO.File]::ReadAllText((Join-Path $gptUsbBc250 'bc250-stage.cfg'), [Text.Encoding]::ASCII)
    Check ($writtenCfg -match 'sb\.mode=enforce' -and $writtenCfg -match 'sb\.windows=1' -and $writtenCfg -match 'iommu=1' `
        -and $writtenCfg -match 'ui\.holiday=1' -and $writtenCfg -match 'ui\.mascot=0' -and $writtenCfg -match 'ui\.timeout_ms=4000') 'GPT USB bc250-stage.cfg writes sb.windows=1 + iommu=1 and preserves user ui.* settings'
    Check ((Test-Path -LiteralPath (Join-Path $gptUsbBc250 'pk.esl')) -and (Test-Path -LiteralPath (Join-Path $gptUsbBc250 'kek.esl')) `
        -and (Test-Path -LiteralPath (Join-Path $gptUsbDir ("EFI\Microsoft\Boot\CiPolicies\Active\" + $cipName)))) 'GPT USB stages pk.esl, kek.esl, and signed CKS .cip policy'
    Check ($bcdState.bootSequence -contains $bcdState.stageGuid -and $bcdState.stageOpts -match 'sb\.windows=1') 'GPT USB sets NVRAM one-time boot entry with sb.windows=1'

    # 18. Clean Windows MBR USB system disk (M.2 eGPU scenario): zero NVRAM writes, backs up bootx64.efi, stages sibling files, clean revert!
    $cleanBootDir = Join-Path $cleanMbrDir 'EFI\Boot'
    $cleanMsDir = Join-Path $cleanMbrDir 'EFI\Microsoft\Boot'
    $cleanTpmDir = Join-Path $cleanMbrDir 'EFI\BC250\tpm'
    foreach ($d in @($cleanBootDir, $cleanMsDir, $cleanTpmDir)) { [void][IO.Directory]::CreateDirectory($d) }
    [IO.File]::WriteAllBytes((Join-Path $cleanMsDir 'bootmgfw.efi'), [Text.Encoding]::ASCII.GetBytes('MZ-MS-BOOTMGFW'))
    [IO.File]::WriteAllBytes((Join-Path $cleanBootDir 'bootx64.efi'), [Text.Encoding]::ASCII.GetBytes('MZ-ORIG-WIN-BOOTX64'))
    [IO.File]::WriteAllBytes((Join-Path $cleanTpmDir 'state-a.bin'), [Text.Encoding]::ASCII.GetBytes('MBR-TPM-A'))
    # The stick already holds the terms of the loader that boots now, with other words than the text
    # of this release: the activation keeps them with that loader, and the undo brings both back.
    [IO.File]::WriteAllText((Join-Path $cleanBootDir 'LICENSE-EFI-TPM.md'), "# Additional terms of an older release`r`n")
    $cleanMbrId = [AmdgpuWddm.EfiVolumeIdentity]::FromMbrByteOffset([uint32]0xCAFEBABEL, [uint64](2048 * 512), [uint32]512, [uint32]1)
    $cleanMbrCand = New-Object AmdgpuWddm.EspCandidate
    $cleanMbrCand.VolumeRoot = $cleanMbrDir
    $cleanMbrCand.Identity = $cleanMbrId
    $cleanMbrCand.PartitionStyle = 'MBR'
    $cleanMbrCand.MbrPartitionType = [byte]12
    $cleanMbrCand.FileSystem = 'FAT32'
    $cleanMbrCand.BusType = 'USB'
    $cleanMbrCand.IsSystem = $true
    $cleanMbrCand.IsBoot = $true
    $cleanMbrCand.HasWindowsBootManager = $true

    $bcdState.calls.Clear()
    $mbrFull = Invoke-EfiStageInstall -Payload $fullPayload -Options $cksOpts `
        -EnableBootEntry $true -EnableMbrUsbFallback $true -InstallCksPolicy $true -DryRun $false `
        -EspCandidates @($cleanMbrCand) -FirmwareProvider (New-FakeFwProvider 'stock') `
        -TpmWitnessProvider (New-FakeWitnessProvider 'absent') -SignatureVerifier (New-FakeSigVerifier $false $false) `
        -BcdRunner $bcdRunner -BitLockerSuspender $blSuspender
    Check ($mbrFull.ok -and $mbrFull.media_route -ceq 'mbr-usb' -and $bcdState.calls.Count -eq 0) "clean MBR USB activates bootx64.efi with ZERO NVRAM bcdedit calls ($($mbrFull.refusal))"
    Check (([IO.File]::ReadAllText((Join-Path $cleanMbrDir 'EFI\BC250\bootx64.orig.efi'), [Text.Encoding]::ASCII) -ceq 'MZ-ORIG-WIN-BOOTX64') `
        -and ([IO.File]::ReadAllText((Join-Path $cleanBootDir 'bootx64.efi'), [Text.Encoding]::ASCII) -ceq 'MZ-SIGNED-STAGE-CKS')) 'clean MBR USB backs up original bootx64.efi and stages bc250-stage.efi as bootx64.efi'
    Check ((Test-Path -LiteralPath (Join-Path $cleanBootDir 'pk.esl')) -and (Test-Path -LiteralPath (Join-Path $cleanBootDir 'kek.esl')) `
        -and (Test-Path -LiteralPath (Join-Path $cleanBootDir 'db.esl')) -and (Test-Path -LiteralPath (Join-Path $cleanBootDir 'dbx.esl')) `
        -and (Test-Path -LiteralPath (Join-Path $cleanBootDir 'bc250-stage.cfg')) `
        -and (Test-Path -LiteralPath (Join-Path $cleanMsDir ('CiPolicies\Active\' + $cipName)))) 'clean MBR USB stages all sibling ESLs + bc250-stage.cfg beside bootx64.efi and CKS .cip'
    Check ([AmdgpuWddm.EfiStage]::TermsFileIsTheTerms((Join-Path $cleanBootDir 'LICENSE-EFI-TPM.md')) `
        -and ([IO.File]::ReadAllText((Join-Path $cleanMbrDir 'EFI\BC250\LICENSE-EFI-TPM.orig.md'), [Text.Encoding]::ASCII) -match 'an older release')) `
        'clean MBR USB writes the additional terms beside bootx64.efi and keeps the terms that were there with the old loader'
    $freshCfgText = [IO.File]::ReadAllText((Join-Path $cleanBootDir 'bc250-stage.cfg'), [Text.Encoding]::ASCII)
    Check ($freshCfgText -match '(?m)^ui\.timeout_ms=4000$') 'fresh bc250-stage.cfg writes default ui.timeout_ms=4000'
    Check ($cksOpts.ToStageCfgText($null) -match '(?m)^ui\.timeout_ms=4000$') 'EfiStageOptions.ToStageCfgText defaults ui.timeout_ms to 4000'

    $mbrRev = Invoke-EfiStageRevert -ConfirmRemoveTpmState $false -DryRun $false -EspCandidates @($cleanMbrCand) `
        -TpmWitnessProvider (New-FakeWitnessProvider 'absent') -BcdRunner $bcdRunner
    Check ($mbrRev.ok -and ([IO.File]::ReadAllText((Join-Path $cleanBootDir 'bootx64.efi'), [Text.Encoding]::ASCII) -ceq 'MZ-ORIG-WIN-BOOTX64') `
        -and -not (Test-Path -LiteralPath (Join-Path $cleanBootDir 'bc250-stage.cfg')) `
        -and (Test-Path -LiteralPath (Join-Path $cleanTpmDir 'state-a.bin'))) 'MBR USB revert restores bootx64.orig.efi, removes staged siblings, and preserves \EFI\BC250\tpm'
    Check (([IO.File]::ReadAllText((Join-Path $cleanBootDir 'LICENSE-EFI-TPM.md'), [Text.Encoding]::ASCII) -match 'an older release') `
        -and -not (Test-Path -LiteralPath (Join-Path $cleanMbrDir 'EFI\BC250\LICENSE-EFI-TPM.orig.md'))) `
        'MBR USB revert brings back the additional terms of the loader that it restores'

    # 19. GRUB lab USB MBR stick is REFUSED before touching \EFI\Boot\bootx64.efi.
    $grubBootDir = Join-Path $grubMbrDir 'EFI\Boot'
    $grubMsDir = Join-Path $grubMbrDir 'EFI\Microsoft\Boot'
    foreach ($d in @($grubBootDir, $grubMsDir)) { [void][IO.Directory]::CreateDirectory($d) }
    [IO.File]::WriteAllBytes((Join-Path $grubMsDir 'bootmgfw.efi'), [Text.Encoding]::ASCII.GetBytes('MZ-MS-BOOTMGFW'))
    [IO.File]::WriteAllBytes((Join-Path $grubBootDir 'bootx64.efi'), [Text.Encoding]::ASCII.GetBytes('MZ-GRUB-LAB-BINARY'))
    [IO.File]::WriteAllText((Join-Path $grubBootDir 'grub.cfg'), "menuentry test {}", [Text.Encoding]::ASCII)
    $grubMbrCand = New-Object AmdgpuWddm.EspCandidate
    $grubMbrCand.VolumeRoot = $grubMbrDir
    $grubMbrCand.Identity = $cleanMbrId
    $grubMbrCand.PartitionStyle = 'MBR'
    $grubMbrCand.MbrPartitionType = [byte]12
    $grubMbrCand.FileSystem = 'FAT32'
    $grubMbrCand.BusType = 'USB'
    $grubMbrCand.IsSystem = $true
    $grubMbrCand.HasWindowsBootManager = $true
    $grubRes = Invoke-EfiStageInstall -Payload $fullPayload -Options $cksOpts `
        -EnableBootEntry $true -EnableMbrUsbFallback $true -DryRun $false `
        -EspCandidates @($grubMbrCand) -FirmwareProvider (New-FakeFwProvider 'stock') `
        -TpmWitnessProvider (New-FakeWitnessProvider 'absent')
    Check (-not $grubRes.ok -and $grubRes.refusal -match 'GRUB' `
        -and ([IO.File]::ReadAllText((Join-Path $grubBootDir 'bootx64.efi'), [Text.Encoding]::ASCII) -ceq 'MZ-GRUB-LAB-BINARY')) 'GRUB lab USB MBR stick refused without modifying bootx64.efi'

    # 20. Multi-disk default (booted OS disk), explicit TargetDisk, PromoteBootEntry (displayorder /addfirst), cross-disk device partition=.
    $osEspDir = Join-Path $work 'esp-os'
    $altEspDir = Join-Path $work 'esp-alt'
    [void][IO.Directory]::CreateDirectory((Join-Path $osEspDir 'EFI\Microsoft\Boot'))
    [void][IO.Directory]::CreateDirectory((Join-Path $altEspDir 'EFI\Microsoft\Boot'))
    $osCand = New-Object AmdgpuWddm.EspCandidate
    $osCand.VolumeRoot = $osEspDir
    $osCand.Identity = [AmdgpuWddm.EfiVolumeIdentity]::FromGpt([Guid]'55555555-6666-7777-8888-999999999999')
    $osCand.DiskNumber = 0
    $osCand.FriendlyName = 'NVMe OS Drive'
    $osCand.DiskSizeBytes = [uint64]512GB
    $osCand.IsOsBootDisk = $true
    $osCand.PartitionStyle = 'GPT'
    $osCand.PartitionTypeGuid = [AmdgpuWddm.EfiStageConstants]::GptEspPartitionTypeGuid
    $osCand.FileSystem = 'FAT32'
    $osCand.BusType = 'NVMe'
    $osCand.IsSystem = $true
    $osCand.IsBoot = $true
    $osCand.HasWindowsBootManager = $true

    $altCand = New-Object AmdgpuWddm.EspCandidate
    $altCand.VolumeRoot = $altEspDir
    $altCand.Identity = [AmdgpuWddm.EfiVolumeIdentity]::FromGpt([Guid]'66666666-7777-8888-9999-AAAAAAAAAAAA')
    $altCand.DiskNumber = 1
    $altCand.FriendlyName = 'Secondary USB'
    $altCand.DiskSizeBytes = [uint64]64GB
    $altCand.IsOsBootDisk = $false
    $altCand.PartitionStyle = 'GPT'
    $altCand.PartitionTypeGuid = [AmdgpuWddm.EfiStageConstants]::GptEspPartitionTypeGuid
    $altCand.FileSystem = 'FAT32'
    $altCand.BusType = 'USB'
    $altCand.IsSystem = $false
    $altCand.IsBoot = $false
    $altCand.HasWindowsBootManager = $true

    $multiDefault = [AmdgpuWddm.EfiStage]::SelectTargetEsp([AmdgpuWddm.EspCandidate[]]@($altCand, $osCand), $null, -1)
    Check ($multiDefault.Ok -and $multiDefault.Selected.DiskNumber -eq 0 -and $multiDefault.Candidates.Count -eq 2 -and $multiDefault.Candidates[0].IsOsBootDisk) 'multi-disk defaults to booted OS disk (Disk 0) and lists it first'

    $bcdState.calls.Clear()
    $bcdState.stageGuid = $null
    $promRes = Invoke-EfiStageInstall -Payload $fullPayload -Options $cksOpts `
        -EnableBootEntry $true -PromoteBootEntry $true -InstallCksPolicy $true -TargetDisk 1 -DryRun $false `
        -EspCandidates @($altCand, $osCand) -FirmwareProvider (New-FakeFwProvider 'stock') `
        -TpmWitnessProvider (New-FakeWitnessProvider 'absent') -BcdRunner $bcdRunner `
        -SignatureVerifier (New-FakeSigVerifier $true $true)
    $callsJoined = ($bcdState.calls -join "`n")
    Check ($promRes.ok -and $promRes.disk_number -eq 1 -and $promRes.media_route -ceq 'gpt-usb' `
        -and $callsJoined -match '/set \{fwbootmgr\} displayorder ' -and $callsJoined -match '/addfirst' `
        -and $callsJoined -match 'device partition=') "explicit TargetDisk=1 with PromoteBootEntry sets displayorder /addfirst and cross-disk device partition= ($($promRes.refusal))"

    # 21. CKS testsigning-off policy (Phase 1 WMI-null guard + Phase 2 upgrade/repair with CKS staged vs -NoEfiStage).
    $cksOkRes = [pscustomobject]@{
        ok = $true
        cks_policy = [pscustomobject]@{ Ok = $true }
        layer2 = [pscustomobject]@{ Ok = $true }
    }
    $cksNoL2Res = [pscustomobject]@{
        ok = $true
        cks_policy = [pscustomobject]@{ Ok = $true }
        layer2 = [pscustomobject]@{ Ok = $false }
    }
    $cksNoCipRes = [pscustomobject]@{
        ok = $true
        cks_policy = [pscustomobject]@{ Ok = $false }
        layer2 = [pscustomobject]@{ Ok = $true }
    }
    Check (Test-EfiCksDisableTestSigning -KernelTrustRoute 'test-signing' -EfiInstallResult $cksOkRes -TestSigningConfigured $true -TestSigningActive $true -SecureBoot 'off' -ResolvedSbWindows '1') 'upgrade with testsigning active + Nagi EFI/CKS staged (sb.windows=1) turns testsigning off'
    Check (Test-EfiCksDisableTestSigning -KernelTrustRoute 'test-signing' -EfiInstallResult $cksOkRes -TestSigningConfigured $null -TestSigningActive $true -SecureBoot 'on' -ResolvedSbWindows '0') 'WMI BcdStore null + TestSigningActive true + Secure Boot on + EFI/CKS staged turns testsigning off'
    Check (Test-EfiCksDisableTestSigning -KernelTrustRoute 'custom-kernel-signers' -EfiInstallResult $null -TestSigningConfigured $null -TestSigningActive $true -SecureBoot 'on' -ResolvedSbWindows '0') 'CKS active + WMI BcdStore null + TestSigningActive true turns testsigning off'
    Check (-not (Test-EfiCksDisableTestSigning -KernelTrustRoute 'test-signing' -EfiInstallResult $cksOkRes -TestSigningConfigured $true -TestSigningActive $true -SecureBoot 'off' -ResolvedSbWindows '0')) 'negative control: Secure Boot off + sb.windows=0 does NOT turn testsigning off'
    Check (-not (Test-EfiCksDisableTestSigning -KernelTrustRoute 'test-signing' -EfiInstallResult $cksOkRes -TestSigningConfigured $true -TestSigningActive $true -SecureBoot 'off' -ResolvedSbWindows 'off')) 'negative control: Secure Boot off + sb.windows=off does NOT turn testsigning off'
    Check (-not (Test-EfiCksDisableTestSigning -KernelTrustRoute 'test-signing' -EfiInstallResult $null -TestSigningConfigured $true -TestSigningActive $true -SecureBoot 'off' -ResolvedSbWindows '1')) 'upgrade with -NoEfiStage and CKS inactive does NOT turn testsigning off'
    Check (-not (Test-EfiCksDisableTestSigning -KernelTrustRoute 'test-signing' -EfiInstallResult $cksNoL2Res -TestSigningConfigured $true -TestSigningActive $true -SecureBoot 'off' -ResolvedSbWindows '1')) 'EFI stage without active Layer 2 boot entry does NOT turn testsigning off'
    Check (-not (Test-EfiCksDisableTestSigning -KernelTrustRoute 'test-signing' -EfiInstallResult $cksNoCipRes -TestSigningConfigured $true -TestSigningActive $true -SecureBoot 'off' -ResolvedSbWindows '1')) 'EFI stage without CKS policy does NOT turn testsigning off'
    Check (-not (Test-EfiCksDisableTestSigning -KernelTrustRoute 'custom-kernel-signers' -EfiInstallResult $cksOkRes -TestSigningConfigured $false -TestSigningActive $false -SecureBoot 'on' -ResolvedSbWindows '0')) 'already-off testsigning needs no bcdedit call'

    # Verify install.ps1 wiring directly (AST + mocked execution of real Disable-TestSigningForCks + Phase 2 block).
    $installPath = Join-Path $Installer 'install.ps1'
    $installText = [IO.File]::ReadAllText($installPath, [Text.Encoding]::ASCII)
    Check ($installText -notmatch 'if\s*\(\$script:TestSigningConfigured\)') 'install.ps1 has no bare if ($script:TestSigningConfigured) guard missing TestSigningActive'
    $phase1Guards = [regex]::Matches($installText, 'if\s*\(\$script:TestSigningConfigured\s+-or\s+\$script:TestSigningActive\)')
    Check ($phase1Guards.Count -ge 3) "install.ps1 guards all Phase 1 / efi-cks-pending testsigning-off sites with Configured -or Active (count=$($phase1Guards.Count))"

    $tokens = $null; $errs = $null
    $installAst = [Management.Automation.Language.Parser]::ParseFile($installPath, [ref]$tokens, [ref]$errs)
    $helperAst = @($installAst.FindAll({ param($n)
        $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq 'Disable-TestSigningForCks'
    }, $true))
    Check ($helperAst.Count -eq 1) 'install.ps1 defines Disable-TestSigningForCks helper'
    $phase2Match = [regex]::Match($installText, '(?ms)^\$phase2SbArmed\s*=.*?^if\s*\(\$phase2CksReady\)\s*\{.*?^\}')
    Check ($phase2Match.Success) 'install.ps1 contains Phase 2 CKS testsigning-off block'
    if ($helperAst.Count -eq 1 -and $phase2Match.Success) {
        function Invoke-MockPhase2Block {
            param($KernelRoute, $phase2EfiRes, $TsConfigured, $TsActive, $SecureBoot = 'off', $phase2SbWindows = '1', $DryRun = $false, [bool]$revertedPendingEfiStage = $false)
            $script:KernelTrust = [pscustomobject]@{ route = $KernelRoute }
            $script:TestSigningConfigured = $TsConfigured
            $script:TestSigningActive = $TsActive
            $script:SecureBoot = $SecureBoot
            $script:TestSigningDisabledInRun = $false
            $script:DryRunMode = $DryRun
            $script:MockNativeCalls = New-Object System.Collections.ArrayList
            $script:MockWarnings = New-Object System.Collections.ArrayList
            $state = [pscustomobject]@{ kernel_trust_route = $(if ($revertedPendingEfiStage) { 'testsigning' } else { $KernelRoute }); testsigning_set_by_installer = $true }
            function Invoke-Change([string]$Desc, [scriptblock]$Body) { if (-not $script:DryRunMode) { & $Body } }
            function Invoke-Native([string]$Exe, [string[]]$ArgList) {
                [void]$script:MockNativeCalls.Add(($Exe + ' ' + ($ArgList -join ' ')))
                return [pscustomobject]@{ code = 0; text = 'OK' }
            }
            function Write-Warn2([string]$Msg) { [void]$script:MockWarnings.Add($Msg) }
            function Set-StateValue($Obj, [string]$Key, $Val) {
                if ($Obj.PSObject.Properties[$Key]) { $Obj.$Key = $Val }
                else { $Obj | Add-Member -MemberType NoteProperty -Name $Key -Value $Val }
            }
            . ([scriptblock]::Create($helperAst[0].Extent.Text))
            . ([scriptblock]::Create($phase2Match.Value))
            return [pscustomobject]@{
                calls = @($script:MockNativeCalls.ToArray())
                route = $state.kernel_trust_route
                set_by_installer = $state.testsigning_set_by_installer
                disabled_in_run = $script:TestSigningDisabledInRun
            }
        }
        $uCks = Invoke-MockPhase2Block -KernelRoute 'test-signing' -Phase2EfiRes $cksOkRes -TsConfigured $null -TsActive $true -SecureBoot 'off' -Phase2SbWindows '1'
        Check (@($uCks.calls).Count -eq 1 -and @($uCks.calls)[0] -ceq 'bcdedit.exe /set {current} testsigning off' `
            -and $uCks.route -ceq 'custom-kernel-signers' -and -not $uCks.set_by_installer) 'Phase 2 upgrade with testsigning active (WMI null) + Nagi EFI/CKS staged (sb.windows=1) calls bcdedit testsigning off and updates state'
        $uNoSb = Invoke-MockPhase2Block -KernelRoute 'test-signing' -Phase2EfiRes $cksOkRes -TsConfigured $true -TsActive $true -SecureBoot 'off' -Phase2SbWindows '0'
        Check (@($uNoSb.calls).Count -eq 0 -and $uNoSb.route -ceq 'test-signing' -and $uNoSb.set_by_installer) 'Phase 2 negative control: Secure Boot off + -EfiSbWindows 0 does NOT call bcdedit testsigning off'
        $uNoEfi = Invoke-MockPhase2Block -KernelRoute 'test-signing' -Phase2EfiRes $null -TsConfigured $true -TsActive $true -SecureBoot 'off' -Phase2SbWindows ''
        Check (@($uNoEfi.calls).Count -eq 0 -and $uNoEfi.route -ceq 'test-signing' -and $uNoEfi.set_by_installer) 'Phase 2 upgrade with -NoEfiStage and CKS inactive does NOT call bcdedit testsigning off'
        $uCksActive = Invoke-MockPhase2Block -KernelRoute 'custom-kernel-signers' -Phase2EfiRes $null -TsConfigured $null -TsActive $true -SecureBoot 'on' -Phase2SbWindows '0'
        Check (@($uCksActive.calls).Count -eq 1 -and @($uCksActive.calls)[0] -ceq 'bcdedit.exe /set {current} testsigning off' `
            -and $uCksActive.route -ceq 'custom-kernel-signers' -and -not $uCksActive.set_by_installer) 'Phase 2 with CKS already active + testsigning active (WMI null) calls bcdedit testsigning off'
        $uRevertedDry = Invoke-MockPhase2Block -KernelRoute 'custom-kernel-signers' -Phase2EfiRes $null -TsConfigured $false -TsActive $false -SecureBoot 'on' -Phase2SbWindows '' -DryRun $true -RevertedPendingEfiStage $true
        Check (@($uRevertedDry.calls).Count -eq 0 -and $uRevertedDry.route -ceq 'testsigning') 'Phase 2 -DryRun after reverting efi-cks-pending does NOT overwrite kernel_trust_route to custom-kernel-signers'
        # Phase 1 direct test: Disable-TestSigningForCks with WMI null + Active true runs once and deduplicates repeat calls.
        $p1Calls = New-Object System.Collections.ArrayList
        $p1Result = @(& {
            $script:TestSigningConfigured = $null
            $script:TestSigningActive = $true
            $script:TestSigningDisabledInRun = $false
            $script:DryRunMode = $false
            function Invoke-Change([string]$Desc, [scriptblock]$Body) { & $Body }
            function Invoke-Native([string]$Exe, [string[]]$ArgList) {
                [void]$p1Calls.Add(($Exe + ' ' + ($ArgList -join ' ')))
                return [pscustomobject]@{ code = 0; text = 'OK' }
            }
            function Write-Warn2([string]$Msg) { }
            . ([scriptblock]::Create($helperAst[0].Extent.Text))
            Disable-TestSigningForCks 'phase 1 test'
            Disable-TestSigningForCks 'duplicate guard test'
            return $p1Calls.ToArray()
        })
        Check ($p1Result.Count -eq 1 -and $p1Result[0] -ceq 'bcdedit.exe /set {current} testsigning off') 'Phase 1 Disable-TestSigningForCks fires on WMI null + TestSigningActive true and avoids duplicate bcdedit calls'
    }

    # 21b. Phase 2 runs the EFI step after the driver is in place. An exception of that step (EfiStage.cs or one of its
    # collaborators) is handled like a refusal: one warning that names the error, the recorded EFI stage stays as it
    # was, and the install goes on to complete. The exception must not reach the trap, which ends the install in
    # install-incomplete and makes every repair run stop at the same step. A step that did not complete is a record of
    # the engine, not only a console line: an 'efi-stage' event with staged=false, the outcome ('refused' or 'error')
    # and the reason, and the warning id 'efi-stage.not-staged' of the result, which the setup window shows. In a dry
    # run an exception is a failed step: the dry run is the check that the step works. The block of install.ps1 runs
    # here with the EFI step replaced by a stand-in; the refusal and the staged cases are the controls.
    $phase2EfiMatch = [regex]::Match($installText, '(?ms)^\$phase2EfiRes = \$null\r?\n.*?(?=^# Auto-repair on upgrade)')
    Check $phase2EfiMatch.Success 'install.ps1 contains the Phase 2 EFI stage block'
    if ($phase2EfiMatch.Success) {
        function Invoke-MockPhase2Efi([string]$Mode, [bool]$DryRun) {
            return (& {
                $SkipEfiStage = $false; $NoEfiStage = $false; $revertedPendingEfiStage = $false; $Repair = $false
                $EnableEfiStageBoot = $false; $EfiStage = $false; $InstallCksPolicy = $false; $EfiSbMode = ''; $EfiSbWindows = ''
                $EfiTargetDisk = -1; $DisableCoreUnlock = $false; $DisablePreOsTpm = $false; $DisableIommu = $false
                $EnrollSecureBootKeys = $false; $BitLocker = ''; $EfiKeysDir = ''; $EfiStageDir = ''; $package = $work
                $script:DryRunMode = $DryRun
                $script:BoardFeaturesAllowed = $true
                $script:BoardFunctions = @('efi-stage', 'cores', 'tpm')
                $canStageEfi = $true
                $script:EfiStageSelected = $true
                $script:EfiStagePhase2 = $true
                $script:EfiStagePlan = [pscustomobject]@{ requires_reset_warning = $false; reason = 'preserve-cks' }
                $script:SecureBoot = 'on'
                $script:EfiStageProbeEspRoot = $liveEspDir
                $script:EfiStagePayload = [pscustomobject]@{ Version = '0.0.0-new'; CksPolicyPath = 'policy.cip'
                    PkEslPath = 'pk.esl'; KekEslPath = 'kek.esl'; DbEslPath = 'db.esl'; DbxEslPath = 'dbx.esl' }
                $recorded = [ordered]@{ version = '0.0.0-before'; media_route = 'gpt-nvme'; boot_entry_permanent = $true }
                $state = [pscustomobject]@{ efi_stage = $recorded }
                $warnings = New-Object System.Collections.ArrayList
                $calls = New-Object System.Collections.ArrayList
                $events = New-Object System.Collections.ArrayList
                $warningIds = New-Object System.Collections.ArrayList
                function Write-Info([string]$Msg) { }
                function Write-Warn2([string]$Msg) { [void]$warnings.Add($Msg) }
                function Write-EngineEvent([string]$Type, $Data) { [void]$events.Add([pscustomobject]@{ type = $Type; data = $Data }) }
                function Add-EngineWarning([string]$Id) { [void]$warningIds.Add($Id) }
                function Invoke-Change([string]$Desc, [scriptblock]$Body) { if (-not $script:DryRunMode) { & $Body } }
                function Resolve-EfiSbWindowsValue { param($ExplicitSbWindows, $EfiEnableBoot, $HasFullSbKit, $SecureBoot, $State, $EspRoot) return '1' }
                function Get-EfiSecureBootKeyPayloads { param($KeysDir) return $null }
                function Invoke-EfiStageInstall {
                    param($Payload, $Options, $EnableBootEntry, $PromoteBootEntry, $EnableMbrUsbFallback, $InstallCksPolicy, $TargetDisk,
                        $EnrollKeys, $BitLockerMode, $KeyPayloads, $DryRun)
                    [void]$calls.Add([bool]$DryRun)
                    if ($Mode -eq 'throw') { throw 'simulated EfiStage.cs failure' }
                    if ($Mode -eq 'null') { return $null }
                    if ($Mode -eq 'staged') {
                        return [pscustomobject]@{ ok = $true; media_route = 'gpt-nvme'; esp_identity = 'GPT:test'; disk_number = 0
                            firmware_kind = 'StockNoSecureBoot'; refusal = $null; cks_policy = [pscustomobject]@{ Ok = $true }
                            layer2 = [pscustomobject]@{ Ok = $true; StageGuid = '{bbbbbbbb-1111-2222-3333-444444444444}' } }
                    }
                    return [pscustomobject]@{ ok = $false; refusal = 'simulated refusal' }
                }
                $thrown = $null
                try { . ([scriptblock]::Create($phase2EfiMatch.Value)) } catch { $thrown = $_.Exception.Message }
                $res = $(if (Test-Path variable:phase2EfiRes) { $phase2EfiRes } else { $null })
                return [pscustomobject]@{ thrown = $thrown; warnings = @($warnings.ToArray()); calls = @($calls.ToArray())
                    events = @($events.ToArray() | Where-Object { $_.type -ceq 'efi-stage' }); warningIds = @($warningIds.ToArray())
                    kept = [object]::ReferenceEquals($state.efi_stage, $recorded) -and $recorded.version -ceq '0.0.0-before'
                    newVersion = [string]$state.efi_stage.version
                    refused = ($null -ne $res -and -not $res.ok) }
            })
        }
        function Get-EfiEventText($Run) {
            return (@($Run.events | ForEach-Object { "staged=$($_.data['staged']) outcome=$($_.data['outcome']) detail=$($_.data['detail'])" }) -join ' | ')
        }
        # The block sets script variables that efi-stage.ps1 reads too ($script:DryRunMode): the later sections get the
        # values back.
        $p2Names = @('DryRunMode', 'BoardFeaturesAllowed', 'BoardFunctions', 'EfiStageSelected', 'EfiStagePhase2', 'EfiStagePlan', 'SecureBoot', 'EfiStageProbeEspRoot', 'EfiStagePayload')
        $p2Saved = @{}
        foreach ($nm in $p2Names) {
            $sv = Get-Variable -Name $nm -Scope Script -ErrorAction SilentlyContinue
            if ($null -ne $sv) { $p2Saved[$nm] = $sv.Value }
        }
        foreach ($case in @(
                @{ mode = 'refuse'; dry = $false; want = 'simulated refusal'; outcome = 'refused' },
                @{ mode = 'refuse'; dry = $true; want = 'simulated refusal'; outcome = 'refused' },
                @{ mode = 'null'; dry = $false; want = 'the EFI step gave no result'; outcome = 'refused' },
                @{ mode = 'throw'; dry = $false; want = 'simulated EfiStage.cs failure'; outcome = 'error' })) {
            $p2 = Invoke-MockPhase2Efi $case.mode $case.dry
            $p2Warn = @($p2.warnings | Where-Object { $_ -match ('^EFI stage management did not complete: .*' + [regex]::Escape($case.want) + '.*The driver installation is not affected') })
            $p2What = "phase 2, EFI step $($case.mode)$(if ($case.dry) { ' (dry run)' })"
            Check ($null -eq $p2.thrown -and @($p2.calls).Count -eq 1 -and [bool]@($p2.calls)[0] -eq $case.dry -and @($p2.warnings).Count -eq 1 `
                -and $p2Warn.Count -eq 1 -and $p2.kept) `
                "$p2What`: one warning, the recorded EFI stage kept, no exception (thrown: $($p2.thrown); warnings: $(@($p2.warnings) -join ' | '))"
            Check (@($p2.events).Count -eq 1 -and @($p2.events)[0].data['staged'] -eq $false -and [string]@($p2.events)[0].data['outcome'] -ceq $case.outcome `
                -and [string]@($p2.events)[0].data['detail'] -match [regex]::Escape($case.want) -and (@($p2.warningIds) -join ',') -ceq 'efi-stage.not-staged') `
                "$p2What`: one efi-stage event (staged=false, outcome $($case.outcome), the reason) and the result warning efi-stage.not-staged (events: $(Get-EfiEventText $p2); warning ids: $(@($p2.warningIds) -join ','))"
        }
        # A dry run fails on an exception of the EFI step: the exception reaches the trap (exit 6, the step named) after
        # the engine recorded it.
        $p2 = Invoke-MockPhase2Efi 'throw' $true
        Check ($p2.thrown -ceq 'simulated EfiStage.cs failure' -and @($p2.warnings).Count -eq 1 -and $p2.kept -and @($p2.events).Count -eq 1 `
            -and [string]@($p2.events)[0].data['outcome'] -ceq 'error' -and (@($p2.warningIds) -join ',') -ceq 'efi-stage.not-staged') `
            "phase 2, EFI step throw (dry run): recorded as an error, then the dry run fails with the exception (thrown: $($p2.thrown); events: $(Get-EfiEventText $p2))"
        # Control: a staged step writes the new record, one efi-stage event with staged=true, and no warning.
        $p2 = Invoke-MockPhase2Efi 'staged' $false
        Check ($null -eq $p2.thrown -and @($p2.warnings).Count -eq 0 -and -not $p2.kept -and $p2.newVersion -ceq '0.0.0-new' -and @($p2.events).Count -eq 1 `
            -and @($p2.events)[0].data['staged'] -eq $true -and @($p2.warningIds).Count -eq 0) `
            "phase 2, EFI step staged: the new record, staged=true, no warning (thrown: $($p2.thrown); events: $(Get-EfiEventText $p2); warnings: $(@($p2.warnings) -join ' | '))"
        foreach ($nm in $p2Names) {
            if ($p2Saved.ContainsKey($nm)) { Set-Variable -Name $nm -Scope Script -Value $p2Saved[$nm] }
            else { Remove-Variable -Name $nm -Scope Script -ErrorAction SilentlyContinue }
        }
    }

    # 19. Uninstall ordering and resilience: EFI stage revert runs BEFORE Remove-PathOrSchedule $root
    #     (so EfiStage.cs still exists when uninstall.ps1 runs out of $InstallRoot\installer\), and a
    #     failing Invoke-EfiStageRevert logs a warning without aborting Certificate / Test signing steps.
    $uninstText = [IO.File]::ReadAllText((Join-Path $Installer 'uninstall.ps1'))
    $iEfiStep = $uninstText.IndexOf("Write-Step 'EFI stage'")
    $iEfiRevert = $uninstText.IndexOf('Invoke-EfiStageRevert -ConfirmRemoveTpmState')
    $iRemoveRoot = $uninstText.IndexOf('Remove-PathOrSchedule $root')
    Check ($iEfiStep -gt 0 -and $iEfiRevert -gt $iEfiStep -and $iEfiRevert -lt $iRemoveRoot) 'uninstall.ps1 runs EFI stage revert before Remove-PathOrSchedule $root'
    $efiUninstMatch = [regex]::Match($uninstText, '(?s)\$hasEfiState = .*?Write-Warn2 "EFI stage revert failed: \$\(\$_\.Exception\.Message\)"\r?\n\s+\}\r?\n\}')
    Check $efiUninstMatch.Success 'uninstall.ps1 wraps Invoke-EfiStageRevert in try/catch warning guard'
    if ($efiUninstMatch.Success) {
        $uninstProbe = & {
            $RemoveEfiStage = $true
            $RemoveEfiTpmState = $false
            $DryRun = $false
            $state = $null
            $warns = New-Object System.Collections.ArrayList
            $steps = New-Object System.Collections.ArrayList
            function Write-Step([string]$Name) { [void]$steps.Add($Name) }
            function Write-Info([string]$Msg) { }
            function Write-Warn2([string]$Msg) { [void]$warns.Add($Msg) }
            function Invoke-Change([string]$Desc, [scriptblock]$Body) { & $Body }
            function Invoke-EfiStageRevert { param($ConfirmRemoveTpmState, $TargetDisk = -1, $DryRun) throw 'simulated EfiStage.cs failure' }
            $efiDecision = [pscustomobject]@{ Allowed = $true; Warning = '' }
            $efiRecovery = Get-EfiRecoveryState -State $state
            . ([scriptblock]::Create($efiUninstMatch.Value))
            [void]$steps.Add('after-efi-stage')
            return [pscustomobject]@{ steps = @($steps.ToArray()); warns = @($warns.ToArray()) }
        }
        Check ((@($uninstProbe.steps) -contains 'EFI stage') -and (@($uninstProbe.steps) -contains 'after-efi-stage') `
            -and (@($uninstProbe.warns) -match 'EFI stage revert failed: simulated EfiStage\.cs failure').Count -eq 1) `
            'uninstall.ps1 catches Invoke-EfiStageRevert failure cleanly and continues subsequent steps'
    }

    # 22. Resolve-EfiSbWindowsValue: preserves sb.windows=1 on Stock P3.00/P5.00 upgrades while keeping P6 hardware SB at 0.
    $sbCfgDir = Join-Path $work 'esp-sb-probe'
    $sbCfgBc250 = Join-Path $sbCfgDir 'EFI\BC250'
    [void][IO.Directory]::CreateDirectory($sbCfgBc250)
    [IO.File]::WriteAllText((Join-Path $sbCfgBc250 'bc250-stage.cfg'), "sb=1`nsb.mode=enforce`nsb.windows=1`n", [Text.Encoding]::ASCII)
    $stWithLoadOpt = [pscustomobject]@{ efi_stage = [pscustomobject]@{ load_options = 'acpi.ssdt.tpm=1 sb.mode=enforce sb.windows=1' } }
    $stWithField = [pscustomobject]@{ efi_stage = [ordered]@{ sb_windows = '1'; load_options = 'acpi.ssdt.tpm=1 sb.mode=enforce' } }
    $stP6Hw = [pscustomobject]@{ efi_stage = [pscustomobject]@{ sb_windows = '0'; load_options = 'acpi.ssdt.tpm=1 sb.mode=enforce' } }

    Check ((Resolve-EfiSbWindowsValue -EfiEnableBoot $true -HasFullSbKit $true -SecureBoot 'off') -ceq '1') 'Resolve-EfiSbWindowsValue: SecureBoot=off resolves to 1'
    Check ((Resolve-EfiSbWindowsValue -EfiEnableBoot $true -HasFullSbKit $true -SecureBoot 'on' -State $stWithLoadOpt) -ceq '1') 'Resolve-EfiSbWindowsValue: SecureBoot=on + prior load_options sb.windows=1 preserves 1'
    Check ((Resolve-EfiSbWindowsValue -EfiEnableBoot $true -HasFullSbKit $true -SecureBoot 'on' -State $stWithField) -ceq '1') 'Resolve-EfiSbWindowsValue: SecureBoot=on + prior sb_windows=1 preserves 1'
    Check ((Resolve-EfiSbWindowsValue -EfiEnableBoot $true -HasFullSbKit $true -SecureBoot 'on' -State $null -EspRoot $sbCfgDir) -ceq '1') 'Resolve-EfiSbWindowsValue: SecureBoot=on + ESP bc250-stage.cfg sb.windows=1 preserves 1 without state'
    Check ((Resolve-EfiSbWindowsValue -EfiEnableBoot $true -HasFullSbKit $true -SecureBoot 'on' -State $stP6Hw) -ceq '0') 'Resolve-EfiSbWindowsValue: genuine P6 hardware SecureBoot=on without prior sb.windows=1 resolves to 0'
    Check ((Resolve-EfiSbWindowsValue -ExplicitSbWindows '0' -EfiEnableBoot $true -HasFullSbKit $true -SecureBoot 'on' -State $stWithLoadOpt) -ceq '0') 'Resolve-EfiSbWindowsValue: explicit -EfiSbWindows 0 overrides prior sb.windows=1'
    Check ((Resolve-EfiSbWindowsValue -EfiEnableBoot $false -HasFullSbKit $true -SecureBoot 'off' -State $stWithLoadOpt) -ceq '0') 'Resolve-EfiSbWindowsValue: EfiEnableBoot=false resolves to 0'

    # 23. Legacy 39v3 ui.timeout_ms=2500 upgrades to 4000 on upgrade to 39v4+, preserving explicit 1500 and 39v4+ user edits.
    Check ($cksOpts.ToStageCfgText("ui.timeout_ms=2500`n", '0.7.216.115-tester.39v3') -match '(?m)^ui\.timeout_ms=4000$') 'ToStageCfgText upgrades legacy 39v3 ui.timeout_ms=2500 to 4000'
    Check ($cksOpts.ToStageCfgText("ui.timeout_ms=2500`n", $null) -match '(?m)^ui\.timeout_ms=4000$') 'ToStageCfgText upgrades unversioned legacy ui.timeout_ms=2500 to 4000'
    Check ($cksOpts.ToStageCfgText("ui.timeout_ms=1500`n", '0.7.216.115-tester.39v3') -match '(?m)^ui\.timeout_ms=1500$') 'ToStageCfgText preserves explicit non-default ui.timeout_ms=1500 from 39v3'
    Check ($cksOpts.ToStageCfgText("ui.timeout_ms=2500`n", '0.7.216.116-tester.39v4') -match '(?m)^ui\.timeout_ms=2500$') 'ToStageCfgText preserves user-chosen ui.timeout_ms=2500 on 39v4+'

    $legacyUpdEsp = Join-Path $work 'esp-legacy-timeout'
    $legacyBc250 = Join-Path $legacyUpdEsp 'EFI\BC250'
    [void][IO.Directory]::CreateDirectory($legacyBc250)
    [IO.File]::WriteAllText((Join-Path $legacyBc250 'bc250-stage.cfg'), "ui.timeout_ms=2500`nui.holiday=1`n", [Text.Encoding]::ASCII)
    [IO.File]::WriteAllText((Join-Path $legacyBc250 'bc250-stage.json'), '{"schema":1,"version":"0.7.216.115-tester.39v3"}', (New-Object Text.UTF8Encoding $false))
    $legacyL1 = [AmdgpuWddm.EfiStage]::ApplyLayer1Files($legacyUpdEsp, $fullPayload, $cksOpts, 'gpt-nvme', $false, $false, $null, '', $null, $null, $false)
    $legacyCfgAfter = [IO.File]::ReadAllText((Join-Path $legacyBc250 'bc250-stage.cfg'), [Text.Encoding]::ASCII)
    Check ($legacyL1.Ok -and $legacyCfgAfter -match '(?m)^ui\.timeout_ms=4000$' -and $legacyCfgAfter -match '(?m)^ui\.holiday=1$') 'ApplyLayer1Files upgrades 39v3 ui.timeout_ms=2500 to 4000 while keeping ui.holiday=1'

    # 24. cks_policy recorded in bc250-stage.json and removed on RevertLayer1Files (validated against CksPolicyNameRegex);
    #     multi-disk Invoke-EfiStageRevert -TargetDisk targets the recorded disk.
    $cksRevEsp = Join-Path $work 'esp-cks-revert'
    [void][IO.Directory]::CreateDirectory((Join-Path $cksRevEsp 'EFI\Microsoft\Boot\CiPolicies\Active'))
    [void][IO.Directory]::CreateDirectory((Join-Path $cksRevEsp 'EFI\BC250\tpm'))
    [IO.File]::WriteAllBytes((Join-Path $cksRevEsp 'EFI\BC250\tpm\state-a.bin'), [Text.Encoding]::ASCII.GetBytes('TPM-KEEP'))
    $otherCip = Join-Path $cksRevEsp 'EFI\Microsoft\Boot\CiPolicies\Active\{99999999-9999-9999-9999-999999999999}.cip'
    [IO.File]::WriteAllBytes($otherCip, [Text.Encoding]::ASCII.GetBytes('OTHER-POLICY'))
    $l1Cks = [AmdgpuWddm.EfiStage]::ApplyLayer1Files($cksRevEsp, $fullPayload, $cksOpts, 'gpt-nvme', $false, $false, $null, '', $null, $null, $false)
    $apCks = [AmdgpuWddm.EfiStage]::ApplyCksPolicy($cksRevEsp, $fullPayload, $false)
    $inspCks = [AmdgpuWddm.EfiStage]::InspectEspFiles($cksRevEsp)
    $stagedCipPath = Join-Path $cksRevEsp ("EFI\Microsoft\Boot\CiPolicies\Active\" + $cipName)
    Check ($l1Cks.Ok -and $apCks.Ok -and $inspCks.RecordedCksPolicyFileName -ceq $cipName -and (Test-Path -LiteralPath $stagedCipPath)) 'bc250-stage.json records cks_policy filename'
    $revCks = [AmdgpuWddm.EfiStage]::RevertLayer1Files($cksRevEsp, $false)
    Check ($revCks.Ok -and -not (Test-Path -LiteralPath $stagedCipPath) -and (Test-Path -LiteralPath $otherCip) -and (Test-Path -LiteralPath (Join-Path $cksRevEsp 'EFI\BC250\tpm\state-a.bin'))) 'RevertLayer1Files removes recorded CKS .cip while preserving unrelated policies and TPM state'

    # Negative security check: tampered cks_policy path traversal in bc250-stage.json is ignored.
    $victimFile = Join-Path $cksRevEsp 'EFI\Microsoft\Boot\bootmgfw.efi'
    [IO.File]::WriteAllBytes($victimFile, [Text.Encoding]::ASCII.GetBytes('KEEP-ME'))
    [IO.File]::WriteAllText((Join-Path $cksRevEsp 'EFI\BC250\bc250-stage.json'), '{"schema":1,"version":"0.7.250","cks_policy":"..\\..\\bootmgfw.efi"}', (New-Object Text.UTF8Encoding $false))
    $revTampered = [AmdgpuWddm.EfiStage]::RevertLayer1Files($cksRevEsp, $false)
    Check ($revTampered.Ok -and (Test-Path -LiteralPath $victimFile)) 'RevertLayer1Files refuses non-GUID cks_policy path traversal in bc250-stage.json'

    # Multi-disk Invoke-EfiStageRevert -TargetDisk 1 reverts altCand (disk 1) rather than osCand (disk 0).
    $bcdState.calls.Clear()
    $altRev = Invoke-EfiStageRevert -ConfirmRemoveTpmState $false -TargetDisk 1 -DryRun $false `
        -EspCandidates @($altCand, $osCand) -TpmWitnessProvider (New-FakeWitnessProvider 'absent') -BcdRunner $bcdRunner
    Check ($altRev.ok -and $altRev.esp_root -ceq $altEspDir -and -not (Test-Path -LiteralPath (Join-Path $altEspDir 'EFI\BC250\bc250-stage.efi'))) "Invoke-EfiStageRevert -TargetDisk 1 reverts secondary disk ESP ($($altRev.refusal))"

    # 25. Installer & uninstaller lifecycle wiring checks (lock release, -Repair, efi-cks-pending, MBR USB, efi_target_disk).
    $iLockDispose = $uninstText.IndexOf('$script:UninstallLock.Dispose()')
    $iRemoveState = $uninstText.IndexOf('Remove-PathOrSchedule $script:StateDir')
    Check ($iLockDispose -gt 0 -and $iLockDispose -lt $iRemoveState) 'uninstall.ps1 disposes UninstallLock before Remove-PathOrSchedule $script:StateDir'
    Check ($uninstText -match '-TargetDisk \$efiTargetDisk') 'uninstall.ps1 passes recorded disk_number via -TargetDisk to Invoke-EfiStageRevert'
    Check ($installText -match '\$alreadyStagedInPhase1\s*=\s*\(-not \$Repair\b') 'install.ps1 does not skip EFI stage on -Repair'
    Check (([regex]::Matches($installText, 'Resolve-EfiSbWindowsValue')).Count -ge 2) 'install.ps1 uses Resolve-EfiSbWindowsValue in both Phase 1 and Phase 2'
    Check ($installText -match '\$revertedPendingEfiStage\s*=\s*\$false') 'install.ps1 tracks revertedPendingEfiStage across efi-cks-pending abandonment'
    Check ($installText -match 'if\s*\(\$script:KernelTrust\.route\s*-eq\s*''custom-kernel-signers''\s*-and\s*-not\s*\$revertedPendingEfiStage\)') 'install.ps1 guards Phase 1 CKS shortcut against revertedPendingEfiStage'
    $mbrPending = [pscustomobject]@{ schema = 1; phase = 'installed'; efi_stage = [pscustomobject]@{
        media_route = 'mbr-usb'; disk_number = 1; boot_entry_pending = $true } }
    Check (-not (Get-EfiRecoveryState -State $mbrPending).Valid) 'an MBR USB stage cannot request promotion'

    # Trailing newline rejected by \z anchor in CksPolicyNameRegex.
    Check (-not [AmdgpuWddm.EfiStage]::IsValidCksPolicyFileName(($cipName + "`n"))) 'IsValidCksPolicyFileName rejects trailing newline (\z anchor)'

    # uninstall.cmd uses setlocal disabledelayedexpansion before capturing paths and enabledelayedexpansion inside block.
    # The repository keeps uninstall.cmd in the installer folder; a package puts it one level up, beside that folder.
    $uninstCmdPath = Join-Path $Installer 'uninstall.cmd'
    if (-not (Test-Path -LiteralPath $uninstCmdPath)) { $uninstCmdPath = Join-Path (Split-Path $Installer -Parent) 'uninstall.cmd' }
    $uninstCmdText = [IO.File]::ReadAllText($uninstCmdPath, [Text.Encoding]::ASCII)
    $iDisable = $uninstCmdText.IndexOf('setlocal disabledelayedexpansion')
    $iPs1Var = $uninstCmdText.IndexOf('set "AMDGPU_WDDM_PS1=%~dp0installer\uninstall.ps1"')
    $iDelayed = $uninstCmdText.IndexOf('setlocal enabledelayedexpansion')
    Check ($iDisable -gt 0 -and $iPs1Var -gt $iDisable -and $iDelayed -gt $iPs1Var -and $uninstCmdText -match '-File "!AMDGPU_WDDM_PS1!"') 'uninstall.cmd disables delayed expansion before capturing paths and enables it for the parenthesized block'

    # Mocked execution of the real install.ps1 efi-revert-pending + efi-cks-pending recovery + full Phase 1 block.
    $p1FullMatch = [regex]::Match($installText, '(?ms)^if\s*\(\$state\.phase\s*-eq\s*''efi-revert-pending''\).*?(?=^if\s*\(\$state\.phase\s*-eq\s*''efi-cks-pending''\))')
    Check ($p1FullMatch.Success) 'install.ps1 contains full efi-revert-pending / efi-cks-pending recovery + Phase 1 block'
    if ($p1FullMatch.Success) {
        function Invoke-MockPhase1Recovery {
            param(
                [string]$StartPhase = 'efi-cks-pending',
                [bool]$NoEfi = $false,
                [bool]$Takeover = $false,
                [bool]$HasEfiKit = $false,
                [string]$KernelRoute = 'custom-kernel-signers',
                [string]$SecureBoot = 'on',
                [bool]$TsActive = $false,
                [string]$RevertMode = 'ok', # 'ok', 'refuse', 'throw'
                [switch]$CancelAfterStaging
            )
            $script:DryRunMode = $false
            $script:KernelTrust = [pscustomobject]@{ route = $KernelRoute; policy_name = 'test-cks' }
            $script:SecureBoot = $SecureBoot
            $script:BitLockerState = 'off'
            $script:PlannedRestarts = 4
            $script:TestSigningConfigured = $false
            $script:TestSigningActive = $TsActive
            $script:DeviceService = 'BasicDisplay'
            $script:Manifest = [pscustomobject]@{ version = '0.7.250-new' }
            $script:EfiStageSelected = $HasEfiKit
            $script:BoardFunctions = @('efi-stage', 'cores', 'tpm')
            $script:EfiBoardDecision = [pscustomobject]@{ Allowed = $true; Warning = '' }
            $script:HasFullCksKit = $HasEfiKit
            $script:EfiStagePayload = $(if ($HasEfiKit) { [pscustomobject]@{ Version = '0.7.250-new' } } else { $null })
            $script:EfiSelectedDisk = 0
            $script:EfiStageProbeEspRoot = ''
            $InstallRoot = 'C:\Program Files\amdgpu-wddm'
            $NoEfiStage = [switch]$NoEfi
            $EfiStage = [switch](-not $NoEfi)
            $SkipEfiStage = [switch]$false
            $efiCksTakeover = $Takeover
            $revertedPendingEfiStage = $false
            $BitLocker = ''
            $AcceptTestSigning = [switch]$false
            $EfiSbMode = ''
            $EfiSbWindows = ''
            $DisableCoreUnlock = [switch]$false
            $DisablePreOsTpm = [switch]$false
            $DisableIommu = [switch]$false
            $EfiKeysDir = ''
            $EfiTargetDisk = -1
            $EnrollSecureBootKeys = [switch]$false
            $SeenDriverOwner = ''
            $LogonContinuation = [switch]$false
            $script:DriverOwner = $null
            function Get-DriverOwnerKey($o) { return '' }
            $installInputs = [pscustomobject]@{
                firmware_dir = $null
                component_dir = $null
                components = $null
                models = $null
                efi_target_disk = -1
                parameters = @{}
                switches = $(if ($NoEfi) { @('NoEfiStage') } else { @('EfiStage') })
                restored = @()
            }
            $state = [pscustomobject]@{
                schema = 1
                phase = $StartPhase
                package_version = '0.7.250-new'
                firmware_source_dir = $null
                component_source_dir = $null
                command_line_parameters = $null
                install_switches = @($installInputs.switches)
                efi_stage = $(if ($StartPhase -in 'efi-cks-pending','verified') { [pscustomobject]@{ disk_number = 1; esp_identity = 'GPT:test'; media_route = 'gpt-nvme'; boot_entry_pending = $true } } else { $null })
                efi_deferred = $(if ($StartPhase -eq 'verified') { 'rollback' } else { $null })
            }
            $action = @{ action = 'install' }
            $efiRecovery = Get-EfiRecoveryState -State $state
            function Save-InstallState($Value) { [void]$script:MockSavedPhases.Add($Value.phase) }
            $script:MockRevertCalls = New-Object System.Collections.ArrayList
            $script:MockNativeCalls = New-Object System.Collections.ArrayList
            $script:MockSavedPhases = New-Object System.Collections.ArrayList
            $script:MockRestarts = New-Object System.Collections.ArrayList
            $script:MockResumeArgs = New-Object System.Collections.ArrayList
            $script:MockExit = $null
            $script:MockEfiInstallCalls = 0
            function Write-Info([string]$m) { }
            function Write-Warn2([string]$m) { }
            function Write-Fail([string]$m) { }
            function Write-Host { }
            function Write-EngineEvent([string]$k, $v) { }
            function Enter-Stage([string]$id, [string]$t) { }
            function New-RestorePoint { }
            function Initialize-Closure {
                if ($CancelAfterStaging) {
                    # Offline firmware updates the saved state immediately before the cancellation point.
                    Save-InstallState $state
                    Exit-Engine -Code 1 -Outcome 'cancelled' -MessageId 'after-staging'
                }
            }
            function Set-CancelAvailable([bool]$v, [string]$k) { }
            function Set-ResumeAtLogon([string]$a) { [void]$script:MockResumeArgs.Add($a) }
            function Request-Restart([string]$w, [string]$id) { [void]$script:MockRestarts.Add($id) }
            function Exit-Engine {
                param([int]$Code, [string]$Outcome, [string]$MessageId, [string]$Detail = '')
                $script:MockExit = [pscustomobject]@{ code = $Code; outcome = $Outcome; message_id = $MessageId; detail = $Detail }
                throw 'MOCK_EXIT_ENGINE'
            }
            function Get-BitLockerState { return 'off' }
            function Get-BitLockerPlan { param($State, $Requested, $Restarts) return [pscustomobject]@{ action = 'none'; reboots = 0; message = 'off' } }
            function Invoke-Change([string]$d, [scriptblock]$b) { & $b }
            function Invoke-Native([string]$Exe, [string[]]$ArgList) {
                [void]$script:MockNativeCalls.Add(($Exe + ' ' + ($ArgList -join ' ')))
                return [pscustomobject]@{ code = 0; text = 'OK' }
            }
            function Invoke-EfiStageRevert {
                param($ConfirmRemoveTpmState, $TargetDisk = -1, $DryRun, $RecordedStage)
                if ($RecordedStage.esp_identity -cne 'GPT:test') { throw 'Missing EFI identity' }
                [void]$script:MockRevertCalls.Add([int]$TargetDisk)
                if ($RevertMode -eq 'throw') { throw 'simulated revert exception' }
                if ($RevertMode -eq 'refuse') { return [pscustomobject]@{ ok = $false; refusal = 'ESP locked' } }
                return [pscustomobject]@{ ok = $true; refusal = $null }
            }
            function Invoke-EfiStageInstall {
                $script:MockEfiInstallCalls++
                return [pscustomobject]@{
                    ok = $true; media_route = 'gpt-nvme'; esp_identity = 'GPT:test'; disk_number = 0; firmware_kind = 'StockNoSecureBoot'
                    layer2 = [pscustomobject]@{ Ok = $true; StageGuid = '{11111111-1111-1111-1111-111111111111}' }
                    cks_policy = [pscustomobject]@{ Ok = $true }
                }
            }
            function Disable-TestSigningForCks([string]$r) { }
            function Save-Phase([string]$p) {
                Set-StateValue $state 'phase' $p
                [void]$script:MockSavedPhases.Add($p)
            }
            try {
                . ([scriptblock]::Create($p1FullMatch.Value))
            } catch {
                if ($_.Exception.Message -ne 'MOCK_EXIT_ENGINE') { throw }
            }
            return [pscustomobject]@{
                reverted = $revertedPendingEfiStage
                no_efi_stage = [bool]$NoEfiStage
                efi_stage_switch = [bool]$EfiStage
                efi_stage_selected = [bool]$script:EfiStageSelected
                phase2_efi_would_run = [bool](-not $SkipEfiStage -and -not $NoEfiStage -and -not $revertedPendingEfiStage)
                revert_disks = @($script:MockRevertCalls.ToArray())
                native_calls = @($script:MockNativeCalls.ToArray())
                efi_stage = $state.efi_stage
                phase = $state.phase
                saved_phases = @($script:MockSavedPhases.ToArray())
                recovery = $efiRecovery
                restarts = @($script:MockRestarts.ToArray())
                resume_args = @($script:MockResumeArgs.ToArray())
                exit_info = $script:MockExit
                efi_install_calls = $script:MockEfiInstallCalls
                state = $state
            }
        }

        # MUST-FIX #1: failing or throwing Invoke-EfiStageRevert fails safely, preserves state.efi_stage and phase, never calls bcdedit.
        $rRefuse = Invoke-MockPhase1Recovery -NoEfi $true -SecureBoot 'on' -KernelRoute 'custom-kernel-signers' -RevertMode 'refuse'
        Check ($rRefuse.recovery.Valid -and $rRefuse.recovery.HasStage) 'Phase 1 uses the recovery decision for the original pending stage'
        Check ((-not $rRefuse.reverted) -and $null -ne $rRefuse.efi_stage -and $rRefuse.phase -ceq 'efi-cks-pending' `
            -and @($rRefuse.native_calls).Count -eq 0 -and $null -ne $rRefuse.exit_info -and $rRefuse.exit_info.code -eq 5 `
            -and $rRefuse.exit_info.message_id -ceq 'result.efi-stage-failed') `
            'MUST-FIX #1: refused Invoke-EfiStageRevert preserves state.efi_stage + phase and exits 5 without calling bcdedit'

        $rThrow = Invoke-MockPhase1Recovery -NoEfi $true -SecureBoot 'on' -KernelRoute 'custom-kernel-signers' -RevertMode 'throw'
        Check ((-not $rThrow.reverted) -and $null -ne $rThrow.efi_stage -and $rThrow.phase -ceq 'efi-cks-pending' `
            -and @($rThrow.native_calls).Count -eq 0 -and $null -ne $rThrow.exit_info -and $rThrow.exit_info.code -eq 5 `
            -and $rThrow.exit_info.message_id -ceq 'result.efi-stage-failed') `
            'MUST-FIX #1: throwing Invoke-EfiStageRevert preserves state.efi_stage + phase and exits 5 without calling bcdedit'

        # MUST-FIX #2a: reverting efi-cks-pending while SecureBoot=on does NOT call bcdedit testsigning on; saves efi-revert-pending + NoEfiStage and requests restart.
        $rSbOn = Invoke-MockPhase1Recovery -NoEfi $true -SecureBoot 'on' -KernelRoute 'custom-kernel-signers' -RevertMode 'ok'
        Check ($rSbOn.reverted -and (@($rSbOn.revert_disks) -join ',') -ceq '1' -and $null -eq $rSbOn.efi_stage `
            -and @($rSbOn.native_calls).Count -eq 0 -and $rSbOn.phase -ceq 'efi-revert-pending' `
            -and $rSbOn.state.kernel_trust_route -ceq 'testsigning' `
            -and (@($rSbOn.state.install_switches) -contains 'NoEfiStage') -and (@($rSbOn.state.install_switches) -notcontains 'EfiStage') `
            -and (@($rSbOn.resume_args) -contains 'continue') -and (@($rSbOn.restarts) -contains 'restart.efi-revert') `
            -and $null -ne $rSbOn.exit_info -and $rSbOn.exit_info.code -eq 0 -and $rSbOn.exit_info.outcome -ceq 'restart-required') `
            'MUST-FIX #2a: reverting efi-cks-pending under SecureBoot=on skips bcdedit, saves efi-revert-pending + NoEfiStage, arms RunOnce, and requests restart'

        $completed = Invoke-MockPhase1Recovery -StartPhase 'verified' -SecureBoot 'on'
        Check ($completed.reverted -and $completed.phase -ceq 'efi-revert-pending' -and
            $completed.saved_phases[0] -ceq 'efi-revert-pending' -and
            $completed.state.kernel_trust_route -ceq 'testsigning' -and $completed.state.install_switches -contains 'NoEfiStage' -and
            $completed.restarts -contains 'restart.efi-revert' -and -not $completed.native_calls.Count) 'a verified install also waits for replacement trust after rollback'

        $cancelled = Invoke-MockPhase1Recovery -StartPhase 'verified' -SecureBoot 'on' -CancelAfterStaging
        Check ($null -ne $cancelled.exit_info -and $cancelled.exit_info.message_id -ceq 'after-staging' -and $cancelled.saved_phases.Count -ge 2 -and
            $cancelled.saved_phases[-1] -ceq 'efi-revert-pending' -and $cancelled.state.install_switches -contains 'NoEfiStage' -and
            -not $cancelled.resume_args.Count -and -not $cancelled.restarts.Count) 'offline staging cancellation preserves the revert restart'
        $retry = Invoke-MockPhase1Recovery -StartPhase $cancelled.saved_phases[-1] -NoEfi $true -SecureBoot 'on'
        Check ($null -ne $retry.exit_info -and $retry.exit_info.message_id -ceq 'result.testsigning-secureboot' -and -not $retry.native_calls.Count) 'a same-boot retry cannot reuse the old CKS route'

        # Non-EFI takeover under SecureBoot=on also persists NoEfiStage and enters efi-revert-pending safely.
        $rTakeoverSbOn = Invoke-MockPhase1Recovery -NoEfi $false -Takeover $true -HasEfiKit $false -SecureBoot 'on' -KernelRoute 'custom-kernel-signers' -RevertMode 'ok'
        Check ($rTakeoverSbOn.reverted -and $rTakeoverSbOn.phase -ceq 'efi-revert-pending' -and @($rTakeoverSbOn.native_calls).Count -eq 0 `
            -and (@($rTakeoverSbOn.state.install_switches) -contains 'NoEfiStage') -and (@($rTakeoverSbOn.state.install_switches) -notcontains 'EfiStage')) `
            'MUST-FIX #2a: non-EFI takeover of efi-cks-pending under SecureBoot=on persists NoEfiStage and enters efi-revert-pending without bcdedit'

        # MUST-FIX #2b: next boot continuation (SecureBoot=off) restores NoEfiStage from efi-revert-pending and cleanly calls bcdedit testsigning on.
        $actNext = Get-InstallAction $rSbOn.state '0.7.250-new'
        $inNext = Get-InstallInputs @{} $rSbOn.state '0.7.250-new'
        Check ($actNext.action -ceq 'install' -and (@($inNext.switches) -contains 'NoEfiStage') -and (@($inNext.restored) -contains '-NoEfiStage')) `
            'MUST-FIX #2b: argument-free continuation from efi-revert-pending restores -NoEfiStage'

        $rNextBoot = Invoke-MockPhase1Recovery -StartPhase 'efi-revert-pending' -NoEfi $true -HasEfiKit $false -SecureBoot 'off' -KernelRoute 'testsigning'
        Check ($rNextBoot.phase -ceq 'testsigning-pending' `
            -and @($rNextBoot.native_calls).Count -eq 1 -and @($rNextBoot.native_calls)[0] -ceq 'bcdedit.exe /set {current} testsigning on' `
            -and (@($rNextBoot.restarts) -contains 'restart.test-signing') -and $rNextBoot.exit_info.outcome -ceq 'restart-required') `
            'MUST-FIX #2b: efi-revert-pending on next boot (SecureBoot=off) enables testsigning and saves testsigning-pending'

        # Hardware Secure Boot still on after efi-revert-pending fails cleanly without calling bcdedit.
        $rStillSb = Invoke-MockPhase1Recovery -StartPhase 'efi-revert-pending' -NoEfi $true -HasEfiKit $false -SecureBoot 'on' -KernelRoute 'custom-kernel-signers'
        Check (@($rStillSb.native_calls).Count -eq 0 -and $null -ne $rStillSb.exit_info -and $rStillSb.exit_info.code -eq 5 `
            -and $rStillSb.exit_info.message_id -ceq 'result.testsigning-secureboot') `
            'efi-revert-pending fails cleanly if hardware Secure Boot is still on at the next boot'

        # Takeover by full EFI+CKS package resets to new without reverting and re-stages Phase 1 EFI payload.
        $rTakeoverFullEfi = Invoke-MockPhase1Recovery -NoEfi $false -Takeover $true -HasEfiKit $true -SecureBoot 'off' -KernelRoute 'testsigning' -TsActive $true
        Check ((-not $rTakeoverFullEfi.reverted) -and @($rTakeoverFullEfi.revert_disks).Count -eq 0 -and $rTakeoverFullEfi.efi_install_calls -eq 1 `
            -and $rTakeoverFullEfi.phase -ceq 'efi-cks-pending') `
            'efi-cks-pending takeover by full EFI+CKS package resets to new without reverting and re-stages Phase 1'

        # Pass-3 MUST-FIX: non-EFI/incomplete-CKS takeover when SecureBoot=off and TestSigningActive=true updates in-memory
        # EFI switches and does NOT re-enter Phase 2 EFI staging.
        $rTakeoverTsActive = Invoke-MockPhase1Recovery -NoEfi $false -Takeover $true -HasEfiKit $false -SecureBoot 'off' -KernelRoute 'testsigning' -TsActive $true
        Check ($rTakeoverTsActive.reverted -and $rTakeoverTsActive.no_efi_stage -and (-not $rTakeoverTsActive.efi_stage_switch) `
            -and (-not $rTakeoverTsActive.efi_stage_selected) -and (-not $rTakeoverTsActive.phase2_efi_would_run) `
            -and $rTakeoverTsActive.phase -ceq 'testsigning-active' -and $null -eq $rTakeoverTsActive.exit_info) `
            'Pass-3 MUST-FIX: non-EFI takeover under SecureBoot=off + TestSigningActive=true disables in-memory EFI switches and skips Phase 2 EFI staging'
        Check ($installText -match 'if\s*\(\$canStageEfi\s+-and\s+\$script:EfiStagePhase2\s+-and\s+-not \$SkipEfiStage\s+-and\s+-not \$NoEfiStage\s+-and\s+-not \$revertedPendingEfiStage\)') `
            'install.ps1 guards Phase 2 EFI stage entry against EfiStagePhase2 and revertedPendingEfiStage'
        Check ($installText -match 'if\s*\(\$abandonEfiUnderSecureBoot\)\s*\{\s*\$restarts\s*\+=\s*2\s*\}\r?\n\s*elseif\s*\(') `
            'install.ps1 makes BitLocker restart count branches mutually exclusive (if/elseif)'
    }

    # A deferred action suppresses discovery, but the live device warning still belongs in the plan.
    $discovery = [regex]::Match($installText, '(?ms)^\$script:EfiStagePayload = \$null.*?(?=^\$restarts = 0)')
    Check $discovery.Success 'found the EFI discovery block'
    if ($discovery.Success) {
        & {
            $script:KernelTrust = [pscustomobject]@{ route = 'custom-kernel-signers' }
            $script:ServiceName = $script:DeviceService = 'nagyu'
            $script:Device = [pscustomobject]@{ ConfigManagerErrorCode = 52 }
            $script:BoardFunctions = @('efi-stage','tpm')
            $EfiTargetDisk = -1
            function Write-Info {}
            function Write-Log($Message) { throw $Message }
            function Get-EfiStagePayload { throw 'Unexpected EFI discovery during recovery' }
            foreach ($intent in 'promote','rollback') {
                $efiRecovery = [pscustomobject]@{ Valid = $true; Action = $intent }
                . ([scriptblock]::Create($discovery.Value))
                Check ($script:EfiStagePlan.cks_code52 -and $script:EfiStagePlan.requires_reset_warning -and
                    -not $script:EfiStageSelected -and -not $script:EfiStagePhase2) "Code 52 remains visible during $intent"
            }
        }
    }

    # 26. Repair and upgrade preserve the active Windows trust route (test mode stays test mode; CKS stays CKS);
    # opting an existing non-CKS Windows into Nagi EFI is explicit and warns about "Reset this PC" first.
    $pRepairTs = Resolve-EfiStagePlan -Action 'repair' -Phase 'verified' -KernelTrustRoute 'testsigning' `
        -TestSigningActive $true -TestSigningConfigured $true -HasPriorEfiStage $false -HasFullCksKit $true -HasEfiPayload $true
    Check ((-not $pRepairTs.selected) -and (-not $pRepairTs.stage_in_phase2) -and (-not $pRepairTs.requires_reset_warning) -and $pRepairTs.reason -ceq 'preserve-test-mode') `
        'trust-route: Resolve-EfiStagePlan preserves test mode on -Repair with no EFI switch'

    $pUpgradeTs = Resolve-EfiStagePlan -Action 'upgrade' -Phase 'verified' -KernelTrustRoute 'testsigning' `
        -TestSigningActive $true -TestSigningConfigured $true -HasPriorEfiStage $false -HasFullCksKit $true -HasEfiPayload $true
    Check ((-not $pUpgradeTs.selected) -and (-not $pUpgradeTs.stage_in_phase2) -and (-not $pUpgradeTs.requires_reset_warning) -and $pUpgradeTs.reason -ceq 'preserve-test-mode') `
        'trust-route: Resolve-EfiStagePlan preserves test mode on upgrade with no EFI switch'

    $pResumeTs = Resolve-EfiStagePlan -Action 'resume' -Phase 'driver-pending-restart' -KernelTrustRoute 'testsigning' `
        -TestSigningActive $true -TestSigningConfigured $true -HasPriorEfiStage $false -HasFullCksKit $true -HasEfiPayload $true
    Check ((-not $pResumeTs.selected) -and (-not $pResumeTs.stage_in_phase2) -and $pResumeTs.reason -ceq 'preserve-test-mode') `
        'trust-route: Resolve-EfiStagePlan preserves test mode on resume after driver-pending-restart'

    $pFreshTs = Resolve-EfiStagePlan -Action 'install' -Phase 'new' -KernelTrustRoute 'testsigning' `
        -TestSigningActive $true -TestSigningConfigured $true -HasPriorEfiStage $false -HasFullCksKit $true -HasEfiPayload $true
    Check ((-not $pFreshTs.selected) -and (-not $pFreshTs.stage_in_phase2) -and $pFreshTs.reason -ceq 'preserve-test-mode') `
        'trust-route: Resolve-EfiStagePlan preserves already-active test mode on fresh install with no EFI switch'

    $pFreshClean = Resolve-EfiStagePlan -Action 'install' -Phase 'new' -KernelTrustRoute 'testsigning' `
        -TestSigningActive $false -TestSigningConfigured $false -HasPriorEfiStage $false -HasFullCksKit $true -HasEfiPayload $true
    Check ($pFreshClean.selected -and $pFreshClean.stage_in_phase2 -and $pFreshClean.requires_reset_warning -and $pFreshClean.reason -ceq 'default-fresh-install') `
        'trust-route: Resolve-EfiStagePlan keeps default EFI on clean install (test signing off) with reset warning'

    $pRepairCks = Resolve-EfiStagePlan -Action 'repair' -Phase 'verified' -KernelTrustRoute 'custom-kernel-signers' `
        -TestSigningActive $false -TestSigningConfigured $false -HasPriorEfiStage $true -HasFullCksKit $true -HasEfiPayload $true
    Check ($pRepairCks.selected -and $pRepairCks.stage_in_phase2 -and (-not $pRepairCks.requires_reset_warning) -and $pRepairCks.reason -ceq 'preserve-cks') `
        'trust-route: Resolve-EfiStagePlan preserves CKS on -Repair with no reset warning'

    $pRepairOptIn = Resolve-EfiStagePlan -Action 'repair' -Phase 'verified' -KernelTrustRoute 'testsigning' `
        -TestSigningActive $true -TestSigningConfigured $true -HasPriorEfiStage $false -HasFullCksKit $true -HasEfiPayload $true -EfiStage $true
    Check ($pRepairOptIn.selected -and $pRepairOptIn.stage_in_phase2 -and $pRepairOptIn.requires_reset_warning -and $pRepairOptIn.reason -ceq 'explicit-opt-in-existing-windows') `
        'trust-route: explicit -EfiStage on Test Mode -Repair opts into EFI+CKS and flags requires_reset_warning'

    $pRepairOptOut = Resolve-EfiStagePlan -Action 'repair' -Phase 'verified' -KernelTrustRoute 'custom-kernel-signers' `
        -TestSigningActive $false -TestSigningConfigured $false -HasPriorEfiStage $true -HasFullCksKit $true -HasEfiPayload $true -NoEfiStage $true
    Check ((-not $pRepairOptOut.selected) -and (-not $pRepairOptOut.stage_in_phase2) -and $pRepairOptOut.reason -ceq 'explicit-opt-out') `
        'trust-route: explicit -NoEfiStage disables EFI even when CKS is active'

    $pRepairNonEfi = Resolve-EfiStagePlan -Action 'repair' -Phase 'verified' -KernelTrustRoute 'testsigning' `
        -TestSigningActive $false -TestSigningConfigured $false -HasPriorEfiStage $false -HasFullCksKit $true -HasEfiPayload $true
    Check ((-not $pRepairNonEfi.selected) -and (-not $pRepairNonEfi.stage_in_phase2) -and $pRepairNonEfi.reason -ceq 'preserve-non-efi-route') `
        'trust-route: repair without prior EFI stage on non-CKS PC does not silently switch to Nagi EFI'

    $pRepairPriorEfi = Resolve-EfiStagePlan -Action 'repair' -Phase 'verified' -KernelTrustRoute 'testsigning' `
        -TestSigningActive $false -TestSigningConfigured $false -HasPriorEfiStage $true -HasFullCksKit $true -HasEfiPayload $true
    Check ($pRepairPriorEfi.selected -and $pRepairPriorEfi.stage_in_phase2 -and $pRepairPriorEfi.reason -ceq 'preserve-prior-efi') `
        'trust-route: repair preserves recorded prior EFI stage when test signing is off'

    # Live execution of the real install.ps1 discovery + -Plan + pre-mutation warning + Phase 2 + Disable-TestSigningForCks blocks.
    $discSlice = [regex]::Match($installText, '(?ms)^\$script:EfiStagePayload\s*=\s*\$null.*?(?=^\$restarts\s*=\s*0)')
    $planSlice = [regex]::Match($installText, '(?ms)^if \(\$Plan\) \{\r?\n\s+Write-Host ''''.*?(?=^# A consent the window did not give)')
    $preMutSlice = [regex]::Match($installText, '(?ms)^function Write-EfiResetWarningOnce \{.*?^if \(\$action\.action -in @\(''install'', ''upgrade'', ''repair'', ''resume''\)\) \{ Invoke-SmartAppControlOff \}')
    $p2Slice   = [regex]::Match($installText, '(?ms)^\$phase2EfiRes\s*=\s*\$null.*?(?=^if\(\$legacyRollback\))')
    Check ($discSlice.Success -and $planSlice.Success -and $preMutSlice.Success -and $p2Slice.Success) 'trust-route: extracted real discovery, -Plan, pre-mutation SAC, and Phase 2 blocks from install.ps1'
    if ($discSlice.Success -and $planSlice.Success -and $preMutSlice.Success -and $p2Slice.Success) {
        function Invoke-MockTrustRouteFlow {
            param(
                [string]$ActionName = 'repair',
                [string]$Phase = 'verified',
                [string]$KernelRoute = 'testsigning',
                [string]$SecureBoot = 'off',
                [bool]$TsActive = $true,
                [bool]$TsConfigured = $true,
                [bool]$PriorEfi = $false,
                [bool]$HasPayload = $true,
                [bool]$OptEfi = $false,
                [bool]$OptNoEfi = $false,
                [bool]$OptSkipEfi = $false,
                [int]$ProblemCode = 0,
                [bool]$RunPreMutation = $false
            )
            $script:BoardFeaturesAllowed = $true
            $script:BoardFunctions = @('efi-stage', 'cores', 'tpm')
            $script:ServiceName = 'bc250kmd'
            $script:DeviceService = 'bc250kmd'
            $script:Device = [pscustomobject]@{ ConfigManagerErrorCode = $ProblemCode }
            $script:Manifest = [pscustomobject]@{ version = '0.7.250-test' }
            $script:KernelTrust = [pscustomobject]@{ route = $KernelRoute; policy_name = $(if ($KernelRoute -eq 'custom-kernel-signers') { 'Nagi-CKS' } else { '' }) }
            $script:SecureBoot = $SecureBoot
            $script:BitLockerState = 'off'
            $script:SacState = 'off'
            $script:SacTurnOffText = ''
            $script:TestSigningActive = $TsActive
            $script:TestSigningConfigured = $TsConfigured
            $script:DryRunMode = $false
            $script:TestSigningDisabledInRun = $false
            $package = 'C:\fake-pkg'; $EfiStageDir = ''; $EfiKeysDir = ''; $EfiTargetDisk = -1
            $EfiSbMode = ''; $EfiSbWindows = ''; $BitLocker = ''; $restarts = 2; $firmwareSource = 'package-folder'
            $DisableCoreUnlock = [switch]$false; $DisablePreOsTpm = [switch]$false; $DisableIommu = [switch]$false
            $EnrollSecureBootKeys = [switch]$false; $InstallCksPolicy = [switch]$false
            $EnableEfiStageBoot = [switch]$false; $SkipEfiStage = [switch]$OptSkipEfi
            $EfiStage = [switch]$OptEfi; $NoEfiStage = [switch]$OptNoEfi
            $Repair = [switch]($ActionName -eq 'repair'); $Plan = [switch]$true
            $revertedPendingEfiStage = $false
            $action = [ordered]@{ action = $ActionName; message = '' }
            $state = [pscustomobject]@{
                schema = 1; phase = $Phase; package_version = '0.7.250-test'; kernel_trust_route = $KernelRoute
                efi_stage = $(if ($PriorEfi) { [pscustomobject]@{ version = '0.7.250-test'; media_route = 'gpt-nvme'; disk_number = 0; boot_entry_pending = $false; boot_entry_permanent = $true; cks_policy_staged = $true; stage_guid = '{11111111-1111-1111-1111-111111111111}' } } else { $null })
            }
            $efiRecovery = Get-EfiRecoveryState -State $state
            $prevEfiStage = $state.efi_stage; $prevEfiPerm = $PriorEfi; $prevEfiUnpromoted = $false
            $prevEfiGuid = $(if ($PriorEfi) { '{11111111-1111-1111-1111-111111111111}' } else { $null })
            $script:BdEfiCalls = New-Object System.Collections.ArrayList
            $script:BdTsOff = New-Object System.Collections.ArrayList
            $script:BdPlanText = New-Object System.Collections.ArrayList
            $script:BdWarnText = New-Object System.Collections.ArrayList
            $script:BdEvents = New-Object System.Collections.ArrayList
            function Write-Log([string]$m) { }
            function Write-Info([string]$m) { }
            function Write-Warn2([string]$m) { [void]$script:BdWarnText.Add($m); [void]$script:BdEvents.Add("warn:$m") }
            function Write-Host { param([Parameter(Position=0)]$Object = '', [string]$ForegroundColor = '') [void]$script:BdPlanText.Add([string]$Object) }
            function Write-EngineEvent([string]$k, $v) { }
            function Add-EngineWarning([string]$id) { }
            function Invoke-SmartAppControlOff { [void]$script:BdEvents.Add('sac-off') }
            function Exit-Engine { param([int]$Code, [string]$Outcome, [string]$MessageId, [string]$Detail = '') throw 'TRUST_ROUTE_PLAN_EXIT' }
            function Get-BitLockerPlan { param($State, $Requested, $Restarts) return [pscustomobject]@{ action = 'none'; reboots = 0; message = 'BitLocker: off' } }
            function Invoke-Change([string]$d, [scriptblock]$b) { & $b }
            function Disable-TestSigningForCks([string]$Reason) { [void]$script:BdTsOff.Add($Reason) }
            function Get-EfiStagePayload {
                param($PackageRoot, $EfiStageDir, $Manifest)
                if (-not $HasPayload) { return $null }
                return [pscustomobject]@{
                    Version = '0.7.250-test'; StageEfiPath = 'C:\fake\bc250-stage.efi'
                    PkEslPath = 'C:\fake\PK.esl'; KekEslPath = 'C:\fake\KEK.esl'; DbEslPath = 'C:\fake\db.esl'
                    DbxEslPath = 'C:\fake\dbx.esl'; CksPolicyPath = 'C:\fake\{11111111-1111-1111-1111-111111111111}.cip'
                }
            }
            function Get-EfiStageStatus { param($TargetDisk) return [pscustomobject]@{ esp = [pscustomobject]@{ Selected = [pscustomobject]@{ DiskNumber = 0; VolumeRoot = '' }; Candidates = @() } } }
            function Get-EfiSecureBootKeyPayloads { param($KeysDir) return @{} }
            function Invoke-EfiStageInstall {
                param($Payload, $Options, $EnableBootEntry, $PromoteBootEntry, $EnableMbrUsbFallback, $InstallCksPolicy, $TargetDisk, $EnrollKeys, $BitLockerMode, $KeyPayloads, $DryRun)
                [void]$script:BdEfiCalls.Add([pscustomobject]@{ EnableBoot = [bool]$EnableBootEntry; Cks = [bool]$InstallCksPolicy })
                [void]$script:BdEvents.Add('efi-install')
                return [pscustomobject]@{
                    ok = $true; media_route = 'gpt-nvme'; esp_identity = 'GPT:test'; disk_number = 0; firmware_kind = 'StockNoSecureBoot'
                    layer2 = [pscustomobject]@{ Ok = [bool]$EnableBootEntry; StageGuid = '{22222222-2222-2222-2222-222222222222}' }
                    cks_policy = [pscustomobject]@{ Ok = [bool]$InstallCksPolicy }
                }
            }
            . ([scriptblock]::Create($discSlice.Value))
            try { . ([scriptblock]::Create($planSlice.Value)) } catch { if ($_.Exception.Message -ne 'TRUST_ROUTE_PLAN_EXIT') { throw } }
            if ($RunPreMutation) { . ([scriptblock]::Create($preMutSlice.Value)) }
            . ([scriptblock]::Create($p2Slice.Value))
            return [pscustomobject]@{
                selected = [bool]$script:EfiStageSelected
                cks_code52 = [bool]$script:EfiStagePlan.cks_code52
                requires_reset_warning = [bool]$script:EfiStagePlan.requires_reset_warning
                efi_calls = @($script:BdEfiCalls.ToArray())
                ts_off = @($script:BdTsOff.ToArray())
                route = [string]$state.kernel_trust_route
                plan_text = ($script:BdPlanText -join "`n")
                warn_lines = @($script:BdWarnText.ToArray())
                warn_text = ($script:BdWarnText -join "`n")
                events = @($script:BdEvents.ToArray())
            }
        }

        $b1 = Invoke-MockTrustRouteFlow -ActionName 'repair' -KernelRoute 'testsigning' -TsActive $true -TsConfigured $true
        Check ((-not $b1.selected) -and $b1.efi_calls.Count -eq 0 -and $b1.ts_off.Count -eq 0 -and $b1.route -ceq 'testsigning' `
            -and ($b1.plan_text -match 'Windows test mode stays on') -and ($b1.plan_text -notmatch 'Nagi EFI starts before Windows')) `
            'trust-route real install.ps1: Test Mode + -Repair (no switch) keeps test mode in plan and skips Phase 2 EFI/CKS and testsigning off'

        $b2 = Invoke-MockTrustRouteFlow -ActionName 'upgrade' -KernelRoute 'testsigning' -TsActive $true -TsConfigured $true
        Check ((-not $b2.selected) -and $b2.efi_calls.Count -eq 0 -and $b2.ts_off.Count -eq 0 -and $b2.route -ceq 'testsigning') `
            'trust-route real install.ps1: Test Mode + upgrade (no switch) preserves test mode'

        $b3 = Invoke-MockTrustRouteFlow -ActionName 'repair' -KernelRoute 'custom-kernel-signers' -SecureBoot 'on' -TsActive $false -TsConfigured $false -PriorEfi $true
        Check ($b3.selected -and (-not $b3.cks_code52) -and $b3.efi_calls.Count -eq 1 -and $b3.efi_calls[0].Cks -and ($b3.warn_text -notmatch 'Reset this PC')) `
            'trust-route real install.ps1: active CKS + -Repair refreshes EFI stage without spurious reset warning'

        $b4 = Invoke-MockTrustRouteFlow -ActionName 'repair' -KernelRoute 'testsigning' -TsActive $true -TsConfigured $true -OptEfi $true
        Check ($b4.selected -and $b4.efi_calls.Count -eq 1 -and ($b4.plan_text -match 'Reset this PC') -and ($b4.warn_text -match 'Reset this PC')) `
            'trust-route real install.ps1: Test Mode + -Repair -EfiStage warns about Reset this PC in both -Plan and Phase 2 before staging'

        $b5 = Invoke-MockTrustRouteFlow -ActionName 'repair' -KernelRoute 'custom-kernel-signers' -SecureBoot 'on' -TsActive $false -TsConfigured $false -PriorEfi $true -ProblemCode 52
        Check ($b5.selected -and $b5.cks_code52 -and ($b5.plan_text -match 'Code 52') -and ($b5.plan_text -match 'Reset this PC') -and ($b5.plan_text -notmatch 'lets Windows load the driver') -and ($b5.warn_text -match 'Reset this PC')) `
            'trust-route real install.ps1: CKS active with Code 52 warns about Reset this PC in both -Plan and Phase 2 instead of treating it as healthy'

        # Independent Code 52 state: -NoEfiStage, -SkipEfiStage, and missing EFI payload still report cks_code52 + requires_reset_warning and never promise driver load.
        foreach ($c52Case in @(
                @{ name = 'code52-no'; args = @{ OptNoEfi = $true; HasPayload = $true } },
                @{ name = 'code52-skip'; args = @{ OptSkipEfi = $true; HasPayload = $true } },
                @{ name = 'code52-absent'; args = @{ HasPayload = $false } })) {
            $ca = $c52Case.args
            $r52 = Invoke-MockTrustRouteFlow -ActionName 'repair' -KernelRoute 'custom-kernel-signers' -SecureBoot 'on' -TsActive $false -TsConfigured $false -PriorEfi $true -ProblemCode 52 -RunPreMutation $true @ca
            $warnIdx = [Array]::FindIndex($r52.events, [Predicate[object]]{ param($x) [string]$x -like 'warn:*Reset this PC*' })
            $sacIdx = [Array]::IndexOf($r52.events, 'sac-off')
            Check ((-not $r52.selected) -and $r52.cks_code52 -and $r52.requires_reset_warning -and $r52.efi_calls.Count -eq 0 `
                -and ($r52.plan_text -match 'Code 52') -and ($r52.plan_text -match 'Reset this PC') -and ($r52.plan_text -notmatch 'lets Windows load the driver') `
                -and ($r52.warn_lines.Count -eq 1) -and ($warnIdx -ge 0) -and ($warnIdx -lt $sacIdx)) `
                "trust-route real install.ps1 ($($c52Case.name)): independent Code 52 warns in -Plan and once before Invoke-SmartAppControlOff without promising driver load"
        }

        # Warning ordering and single emission: pre-mutation warning runs BEFORE Invoke-SmartAppControlOff and is NOT duplicated in Phase 2.
        foreach ($ordCase in @(
                @{ name = 'opt-in-order'; args = @{ KernelRoute = 'testsigning'; TsActive = $true; TsConfigured = $true; OptEfi = $true; ProblemCode = 0 } },
                @{ name = 'code52-order'; args = @{ KernelRoute = 'custom-kernel-signers'; SecureBoot = 'on'; TsActive = $false; TsConfigured = $false; PriorEfi = $true; ProblemCode = 52 } })) {
            $oa = $ordCase.args
            $ro = Invoke-MockTrustRouteFlow -ActionName 'repair' -RunPreMutation $true @oa
            $warnIdx = [Array]::FindIndex($ro.events, [Predicate[object]]{ param($x) [string]$x -like 'warn:*Reset this PC*' })
            $sacIdx = [Array]::IndexOf($ro.events, 'sac-off')
            $efiIdx = [Array]::IndexOf($ro.events, 'efi-install')
            $resetWarnCount = @($ro.warn_lines | Where-Object { $_ -match 'Reset this PC' }).Count
            Check (($warnIdx -ge 0) -and ($sacIdx -gt $warnIdx) -and ($efiIdx -gt $sacIdx) -and ($resetWarnCount -eq 1)) `
                "trust-route real install.ps1 ($($ordCase.name)): Reset warning fires once before Invoke-SmartAppControlOff and is not duplicated in Phase 2 (warnIdx=$warnIdx sacIdx=$sacIdx efiIdx=$efiIdx count=$resetWarnCount)"
        }

        $pCks52 = Resolve-EfiStagePlan -Action 'repair' -Phase 'verified' -KernelTrustRoute 'custom-kernel-signers' -DeviceProblemCode 52 `
            -TestSigningActive $false -TestSigningConfigured $false -HasPriorEfiStage $true -HasFullCksKit $true -HasEfiPayload $true
        Check ($pCks52.selected -and $pCks52.stage_in_phase2 -and $pCks52.cks_code52 -and $pCks52.requires_reset_warning -and $pCks52.reason -ceq 'cks-code-52') `
            'trust-route: Resolve-EfiStagePlan flags cks_code52 and requires_reset_warning when CKS is active with Code 52'

        $pCks52No = Resolve-EfiStagePlan -Action 'repair' -Phase 'verified' -KernelTrustRoute 'custom-kernel-signers' -DeviceProblemCode 52 `
            -TestSigningActive $false -TestSigningConfigured $false -HasPriorEfiStage $true -HasFullCksKit $true -HasEfiPayload $true -NoEfiStage $true
        Check ((-not $pCks52No.selected) -and (-not $pCks52No.stage_in_phase2) -and $pCks52No.cks_code52 -and $pCks52No.requires_reset_warning -and $pCks52No.reason -ceq 'explicit-opt-out') `
            'trust-route: Resolve-EfiStagePlan preserves cks_code52 and requires_reset_warning under -NoEfiStage'

        $pCks52Skip = Resolve-EfiStagePlan -Action 'repair' -Phase 'verified' -KernelTrustRoute 'custom-kernel-signers' -DeviceProblemCode 52 `
            -TestSigningActive $false -TestSigningConfigured $false -HasPriorEfiStage $true -HasFullCksKit $true -HasEfiPayload $true -SkipEfiStage $true
        Check ((-not $pCks52Skip.selected) -and (-not $pCks52Skip.stage_in_phase2) -and $pCks52Skip.cks_code52 -and $pCks52Skip.requires_reset_warning -and $pCks52Skip.reason -ceq 'explicit-opt-out') `
            'trust-route: Resolve-EfiStagePlan preserves cks_code52 and requires_reset_warning under -SkipEfiStage'

        $pCks52Absent = Resolve-EfiStagePlan -Action 'repair' -Phase 'verified' -KernelTrustRoute 'custom-kernel-signers' -DeviceProblemCode 52 `
            -TestSigningActive $false -TestSigningConfigured $false -HasPriorEfiStage $true -HasFullCksKit $false -HasEfiPayload $false
        Check ((-not $pCks52Absent.selected) -and (-not $pCks52Absent.stage_in_phase2) -and $pCks52Absent.cks_code52 -and $pCks52Absent.requires_reset_warning -and $pCks52Absent.reason -ceq 'no-efi-payload') `
            'trust-route: Resolve-EfiStagePlan preserves cks_code52 and requires_reset_warning when EFI payload is absent'

        $pHealthyAbsent = Resolve-EfiStagePlan -Action 'repair' -Phase 'verified' -KernelTrustRoute 'custom-kernel-signers' -DeviceProblemCode 0 `
            -TestSigningActive $false -TestSigningConfigured $false -HasPriorEfiStage $true -HasFullCksKit $false -HasEfiPayload $false
        Check ((-not $pHealthyAbsent.selected) -and (-not $pHealthyAbsent.stage_in_phase2) -and (-not $pHealthyAbsent.cks_code52) -and (-not $pHealthyAbsent.requires_reset_warning)) `
            'trust-route: Resolve-EfiStagePlan leaves cks_code52 and requires_reset_warning false on healthy CKS without EFI payload'
    }

    # efi_target_disk round-trip through Get-InstallInputs / Save-InstallInputs / Clear-InstallInputs.
    $inState = [pscustomobject]@{
        phase = 'efi-cks-pending'
        package_version = '0.7.250'
        firmware_source_dir = $null
        component_source_dir = $null
        command_line_parameters = $null
        install_switches = $null
    }
    $in1 = Get-InstallInputs @{ EfiTargetDisk = 2 } $inState '0.7.250'
    Check ($in1.efi_target_disk -eq 2) 'Get-InstallInputs captures -EfiTargetDisk'
    Save-InstallInputs $inState $in1
    Check ($inState.efi_target_disk -eq 2) 'Save-InstallInputs persists efi_target_disk to state'
    $in2 = Get-InstallInputs @{} $inState '0.7.250'
    Check ($in2.efi_target_disk -eq 2 -and (@($in2.restored) -contains '-EfiTargetDisk 2')) 'Get-InstallInputs restores efi_target_disk across continuation reboot'
    Clear-InstallInputs $inState
    Check ($null -eq $inState.efi_target_disk) 'Clear-InstallInputs clears efi_target_disk on completion'
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Host ''
if ($script:Failed -gt 0) {
    Write-Host "efi-stage: FAIL ($($script:Passed) passed, $($script:Failed) failed)" -ForegroundColor Red
    exit 1
}
Write-Host "efi-stage: PASS ($($script:Passed) checks passed)" -ForegroundColor Green
exit 0
