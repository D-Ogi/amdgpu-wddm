# Host unit tests for EFI stage management in the Installer (docs/design/efi-stage-management.md).
# Runs 100% offline under Windows PowerShell 5.1 with fake ESP directories, fake BCD store, fake UEFI firmware
# variables, fake TPM servicer witness, and fake BitLocker state. Never touches real ESP, BCD, BIOS, or NVRAM.
#
#   powershell -NoProfile -File tools\release\test-efi-stage.ps1
param([string]$Installer = (Join-Path $PSScriptRoot 'installer'))
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0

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
Check ($PSVersionTable.PSVersion.Major -eq 5) "running on Windows PowerShell 5.1 ($($PSVersionTable.PSVersion))"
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
$work = Join-Path ([IO.Path]::GetTempPath()) ('bc250-efi-stage-test-' + [Guid]::NewGuid().ToString('N'))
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

    $payload = Get-EfiStagePayload -EfiStageDir $pkgDir
    $payload.Version = '0.7.250-test.1'
    $payload.StageSha256 = [AmdgpuWddm.EfiStage]::Sha256File($srcStage)
    Check ($null -ne $payload -and $payload.DbEslPath -eq $srcDb -and $payload.DbxEslPath -eq $srcDbx) 'Get-EfiStagePayload loads stage and databases'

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

    # Stateful fake BCD store.
    $bcdState = [hashtable]@{
        stageGuid = $null
        stagePath = $null
        stageOpts = $null
        displayOrder = @('{bootmgr}')
        bootSequence = @()
        calls = New-Object System.Collections.ArrayList
    }
    $bcdRunner = New-Object AmdgpuWddm.DelegateBcdRunner ([Func[string, AmdgpuWddm.EfiBcdRun]]{
        param([string]$arg)
        [void]$bcdState.calls.Add($arg)
        $r = New-Object AmdgpuWddm.EfiBcdRun
        $r.ExitCode = 0
        if ($arg -eq '/enum firmware') {
            $lines = @(
                'Firmware Boot Manager',
                '---------------------',
                'identifier              {fwbootmgr}'
            )
            if ($bcdState.displayOrder.Count -gt 0) {
                $lines += ('displayorder            ' + $bcdState.displayOrder[0])
                for ($i = 1; $i -lt $bcdState.displayOrder.Count; $i++) { $lines += ('                        ' + $bcdState.displayOrder[$i]) }
            }
            if ($bcdState.bootSequence.Count -gt 0) {
                $lines += ('bootsequence            ' + $bcdState.bootSequence[0])
            }
            $lines += @(
                '',
                'Windows Boot Manager',
                '--------------------',
                'identifier              {bootmgr}',
                'path                    \EFI\Microsoft\Boot\bootmgfw.efi',
                'description             Windows Boot Manager'
            )
            if ($bcdState.stageGuid) {
                $lines += @(
                    '',
                    'Firmware Application (101fffff)',
                    '-------------------------------',
                    ('identifier              ' + $bcdState.stageGuid),
                    ('path                    ' + $bcdState.stagePath),
                    'description             BC-250 EFI Stage'
                )
                if ($bcdState.stageOpts) { $lines += ('loadoptions             ' + $bcdState.stageOpts) }
            }
            $r.Output = $lines -join "`n"
            return $r
        }
        if ($arg -like '/copy {bootmgr}*') {
            $bcdState.stageGuid = '{bbbbbbbb-1111-2222-3333-444444444444}'
            $r.Output = "The entry was successfully copied to $($bcdState.stageGuid)."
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
    $efiScript = Join-Path $PSScriptRoot 'installer\efi-stage.ps1'
    $coldCmd = ". '$efiScript'; `$r = Invoke-EfiStageRevert -DryRun `$true -EspCandidates @(); if (`$null -eq `$r) { exit 2 }; exit 0"
    $coldOut = & powershell.exe -NoProfile -NonInteractive -Command $coldCmd 2>&1
    Check ($LASTEXITCODE -eq 0) "cold-start PS 5.1 Invoke-EfiStageRevert binds without TypeNotFound (exit=$LASTEXITCODE, out=$($coldOut -join ' '))"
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
