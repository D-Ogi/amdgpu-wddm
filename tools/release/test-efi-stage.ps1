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
    $freshCfgText = [IO.File]::ReadAllText((Join-Path $cleanBootDir 'bc250-stage.cfg'), [Text.Encoding]::ASCII)
    Check ($freshCfgText -match '(?m)^ui\.timeout_ms=4000$') 'fresh bc250-stage.cfg writes default ui.timeout_ms=4000'
    Check ($cksOpts.ToStageCfgText($null) -match '(?m)^ui\.timeout_ms=4000$') 'EfiStageOptions.ToStageCfgText defaults ui.timeout_ms to 4000'

    $mbrRev = Invoke-EfiStageRevert -ConfirmRemoveTpmState $false -DryRun $false -EspCandidates @($cleanMbrCand) `
        -TpmWitnessProvider (New-FakeWitnessProvider 'absent') -BcdRunner $bcdRunner
    Check ($mbrRev.ok -and ([IO.File]::ReadAllText((Join-Path $cleanBootDir 'bootx64.efi'), [Text.Encoding]::ASCII) -ceq 'MZ-ORIG-WIN-BOOTX64') `
        -and -not (Test-Path -LiteralPath (Join-Path $cleanBootDir 'bc250-stage.cfg')) `
        -and (Test-Path -LiteralPath (Join-Path $cleanTpmDir 'state-a.bin'))) 'MBR USB revert restores bootx64.orig.efi, removes staged siblings, and preserves \EFI\BC250\tpm'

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
            param($KernelRoute, $Phase2EfiRes, $TsConfigured, $TsActive, $SecureBoot = 'off', $Phase2SbWindows = '1', $DryRun = $false, [bool]$RevertedPendingEfiStage = $false)
            $script:KernelTrust = [pscustomobject]@{ route = $KernelRoute }
            $script:TestSigningConfigured = $TsConfigured
            $script:TestSigningActive = $TsActive
            $script:SecureBoot = $SecureBoot
            $script:TestSigningDisabledInRun = $false
            $script:DryRunMode = $DryRun
            $revertedPendingEfiStage = $RevertedPendingEfiStage
            $script:MockNativeCalls = New-Object System.Collections.ArrayList
            $script:MockWarnings = New-Object System.Collections.ArrayList
            $state = [pscustomobject]@{ kernel_trust_route = $(if ($RevertedPendingEfiStage) { 'testsigning' } else { $KernelRoute }); testsigning_set_by_installer = $true }
            $phase2EfiRes = $Phase2EfiRes
            $phase2SbWindows = $Phase2SbWindows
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
    $legacyL1 = [AmdgpuWddm.EfiStage]::ApplyLayer1Files($legacyUpdEsp, $fullPayload, $cksOpts, 'gpt-nvme', $false, $false, $null, '')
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
    $l1Cks = [AmdgpuWddm.EfiStage]::ApplyLayer1Files($cksRevEsp, $fullPayload, $cksOpts, 'gpt-nvme', $false, $false, $null, '')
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
    Check ($installText -match 'if\s*\(\[string\]\$state\.efi_stage\.media_route\s*-eq\s*''mbr-usb''\)') 'install.ps1 skips Invoke-EfiStageConfirmAndPromote for mbr-usb'

    # Trailing newline rejected by \z anchor in CksPolicyNameRegex.
    Check (-not [AmdgpuWddm.EfiStage]::IsValidCksPolicyFileName(($cipName + "`n"))) 'IsValidCksPolicyFileName rejects trailing newline (\z anchor)'

    # uninstall.cmd uses setlocal disabledelayedexpansion before capturing paths and enabledelayedexpansion inside block.
    $uninstCmdText = [IO.File]::ReadAllText((Join-Path $Installer 'uninstall.cmd'), [Text.Encoding]::ASCII)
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
                [string]$RevertMode = 'ok' # 'ok', 'refuse', 'throw'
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
                phase = $StartPhase
                package_version = '0.7.250-new'
                firmware_source_dir = $null
                component_source_dir = $null
                command_line_parameters = $null
                install_switches = @($installInputs.switches)
                efi_stage = $(if ($StartPhase -eq 'efi-cks-pending') { [pscustomobject]@{ disk_number = 1; media_route = 'gpt-nvme' } } else { $null })
            }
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
            function Initialize-Closure { }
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
                param($ConfirmRemoveTpmState, $TargetDisk = -1, $DryRun)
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
                restarts = @($script:MockRestarts.ToArray())
                resume_args = @($script:MockResumeArgs.ToArray())
                exit_info = $script:MockExit
                efi_install_calls = $script:MockEfiInstallCalls
                state = $state
            }
        }

        # MUST-FIX #1: failing or throwing Invoke-EfiStageRevert fails safely, preserves state.efi_stage and phase, never calls bcdedit.
        $rRefuse = Invoke-MockPhase1Recovery -NoEfi $true -SecureBoot 'on' -KernelRoute 'custom-kernel-signers' -RevertMode 'refuse'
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
        Check ($installText -match 'if\s*\(-not \$SkipEfiStage -and -not \$NoEfiStage -and -not \$revertedPendingEfiStage\)') `
            'install.ps1 guards Phase 2 EFI stage entry against revertedPendingEfiStage'
        Check ($installText -match 'if\s*\(\$abandonEfiUnderSecureBoot\)\s*\{\s*\$restarts\s*\+=\s*2\s*\}\r?\n\s*elseif\s*\(') `
            'install.ps1 makes BitLocker restart count branches mutually exclusive (if/elseif)'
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
