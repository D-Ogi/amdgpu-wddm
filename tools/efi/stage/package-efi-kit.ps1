# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM
# Packages a complete signed Nagi EFI + Custom Kernel Signers (CKS) kit for deployment
# on Stock BIOS (P3.00 / P5.00), P6 BIOS, GPT NVMe, GPT USB, and clean Windows MBR USB.
#
# Output files (zero private keys):
#   bc250-stage.efi   Authenticode-signed EFI stage binary (when -ImgPfx is supplied)
#   pk.esl            UEFI Signature List for PK (sb.windows=1)
#   kek.esl           UEFI Signature List for KEK (sb.windows=1, chains CKS UpdateSigner)
#   db.esl            UEFI Signature List for db (Microsoft UEFI CAs + IMG signer)
#   dbx.esl           Non-empty forbids-nothing dbx (BD-386 safe)
#   {PolicyID}.cip    Signed Custom Kernel Signers Code Integrity base policy (optional)
#   bc250-stage.cfg   Persistent ESP config (sb=1, sb.mode=enforce, sb.windows=1, tpm=1, iommu=1, unlock=1)
#   kit-manifest.json SHA-256 summary of all kit files
[CmdletBinding()]
param(
    [string]$StageEfi = '',
    [Parameter(Mandatory)][string]$OutDir,
    [Parameter(Mandatory)][string]$PkCer,
    [Parameter(Mandatory)][string]$KekCer,
    [Parameter(Mandatory)][string]$ImgCer,
    [string]$ImgPfx = '',
    [string]$ImgPassFile = '',
    [string[]]$DbCerts = @(),
    [string[]]$DbEsls = @(),
    [string]$CksPolicy = '',
    # Packs a stage of the lab flavour (build.ps1 -Lab). Such a kit is for the lab, not for a release.
    [switch]$Lab,
    [string]$SignTool = ''
)
$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$mkesl = Join-Path $repoRoot 'tools\efi\secure-boot\tools\mkesl.py'
if (-not (Test-Path -LiteralPath $mkesl -PathType Leaf)) { throw "mkesl.py not found at $mkesl" }

if (-not $StageEfi) {
    $wsRoot = if ($env:BC250_ROOT) { $env:BC250_ROOT } else { Split-Path -Parent $repoRoot }
    $StageEfi = Join-Path $wsRoot 'scratch\build\efi-stage\bc250-stage.efi'
}
# The additional terms of the EFI loader and of the TPM module. Whoever gets a copy of the loader
# must get this text, so it is a file of the kit and an input of this script: the kit is the one
# source of it for every program that writes the loader to a medium.
$termsSource = Join-Path $repoRoot 'LICENSE-EFI-TPM.md'
foreach ($req in @($StageEfi, $PkCer, $KekCer, $ImgCer, $termsSource)) {
    if (-not (Test-Path -LiteralPath $req -PathType Leaf)) { throw "required input not found: $req" }
}

# The lab flavour can hide the Secure Boot of a firmware from Windows. With a signature it would be a way around Secure
# Boot on each PC that trusts the signer, so a kit gets it only when the caller says so.
if (-not $Lab -and [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($StageEfi)).Contains('lab flavour: not for a release')) {
    throw "$StageEfi is a stage of the lab flavour (build.ps1 -Lab): it is not packed or signed without -Lab"
}

function Find-SignTool {
    if ($SignTool -and (Test-Path -LiteralPath $SignTool -PathType Leaf)) { return $SignTool }
    $kitsRoot = 'C:\Program Files (x86)\Windows Kits\10\bin'
    if (Test-Path -LiteralPath $kitsRoot) {
        $hit = Get-ChildItem -LiteralPath $kitsRoot -Filter 'signtool.exe' -Recurse -ErrorAction SilentlyContinue |
            Where-Object { $_.FullName -match '\\x64\\signtool\.exe$' } |
            Sort-Object FullName -Descending | Select-Object -First 1
        if ($hit) { return $hit.FullName }
    }
    $cmd = Get-Command signtool.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    throw 'signtool.exe not found; pass -SignTool'
}

[void][IO.Directory]::CreateDirectory($OutDir)
$outFull = (Resolve-Path -LiteralPath $OutDir).Path

# 1. Stage and optionally Authenticode-sign bc250-stage.efi.
$destStage = Join-Path $outFull 'bc250-stage.efi'
Copy-Item -LiteralPath $StageEfi -Destination $destStage -Force
if ($ImgPfx) {
    if (-not (Test-Path -LiteralPath $ImgPfx -PathType Leaf)) { throw "ImgPfx not found: $ImgPfx" }
    $st = Find-SignTool
    $stArgs = @('sign', '/fd', 'SHA256', '/f', $ImgPfx)
    if ($ImgPassFile) {
        $pass = (Get-Content -LiteralPath $ImgPassFile -Raw).Trim()
        if ($pass) { $stArgs += @('/p', $pass) }
    }
    $stArgs += $destStage
    $outText = & $st @stArgs 2>&1
    if ($LASTEXITCODE -ne 0) { throw "signtool sign failed (exit $LASTEXITCODE): $($outText -join ' ')" }
    $sig = Get-AuthenticodeSignature -LiteralPath $destStage
    if (-not $sig -or -not $sig.SignerCertificate -or $sig.Status -eq 'HashMismatch' -or $sig.Status -eq 'NotSigned') {
        throw "Authenticode signature verification failed on $destStage ($($sig.Status))"
    }
    Write-Host "  signed bc250-stage.efi with $($sig.SignerCertificate.Subject) ($($sig.SignerCertificate.Thumbprint))"
}

# 2. Build pk.esl, kek.esl, db.esl, dbx.esl via mkesl.py.
function Invoke-MkEsl([string[]]$MkArgs) {
    $res = & python $mkesl @MkArgs 2>&1
    if ($LASTEXITCODE -ne 0) { throw "mkesl.py failed: $($res -join ' ')" }
    Write-Host "  $($res -join ' ')"
}

$destPk = Join-Path $outFull 'pk.esl'
$destKek = Join-Path $outFull 'kek.esl'
$destDb = Join-Path $outFull 'db.esl'
$destDbx = Join-Path $outFull 'dbx.esl'

Invoke-MkEsl @('--out', $destPk, '--cert', $PkCer)
Invoke-MkEsl @('--out', $destKek, '--cert', $KekCer)

$dbArgs = @('--out', $destDb, '--cert', $ImgCer)
foreach ($c in $DbCerts) {
    if (-not (Test-Path -LiteralPath $c -PathType Leaf)) { throw "DbCert not found: $c" }
    $dbArgs += @('--cert', $c)
}
Invoke-MkEsl $dbArgs
if ($DbEsls.Count -gt 0) {
    $ms = New-Object IO.MemoryStream
    $baseBytes = [IO.File]::ReadAllBytes($destDb)
    $ms.Write($baseBytes, 0, $baseBytes.Length)
    foreach ($esl in $DbEsls) {
        if (-not (Test-Path -LiteralPath $esl -PathType Leaf)) { throw "DbEsl not found: $esl" }
        $eb = [IO.File]::ReadAllBytes($esl)
        $ms.Write($eb, 0, $eb.Length)
    }
    [IO.File]::WriteAllBytes($destDb, $ms.ToArray())
    $ms.Dispose()
    Write-Host "  appended $($DbEsls.Count) extra ESL file(s) to db.esl ($((Get-Item -LiteralPath $destDb).Length) bytes total)"
}

Invoke-MkEsl @('--out', $destDbx, '--empty')

# 3. Copy optional signed CKS policy ({PolicyID}.cip).
$cipDestName = $null
if ($CksPolicy) {
    if (-not (Test-Path -LiteralPath $CksPolicy -PathType Leaf)) { throw "CksPolicy not found: $CksPolicy" }
    $leaf = Split-Path -Leaf $CksPolicy
    if ($leaf -match '^(\{[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}\}\.cip)(?:\.p7)?$') {
        $cipDestName = $Matches[1]
    } else {
        throw "CksPolicy filename must be {GUID}.cip or {GUID}.cip.p7, got: $leaf"
    }
    Copy-Item -LiteralPath $CksPolicy -Destination (Join-Path $outFull $cipDestName) -Force
    Write-Host "  staged signed CKS policy $cipDestName ($((Get-Item -LiteralPath (Join-Path $outFull $cipDestName)).Length) bytes)"
}

# 4. Write canonical persistent bc250-stage.cfg (enables sb.windows=1 + sb.mode=enforce + tpm=1 + iommu=1 + unlock=1).
$cfgText = @(
    'sb=1',
    'sb.mode=enforce',
    'sb.windows=1',
    'tpm=1',
    'unlock=1',
    'acpi=1',
    'iommu=1',
    'log=1',
    'ui.splash=1',
    'ui.timeout_ms=4000',
    'ui.holiday=0',
    'ui.mascot=1'
) -join "`n"
[IO.File]::WriteAllText((Join-Path $outFull 'bc250-stage.cfg'), ($cfgText + "`n"), [Text.Encoding]::ASCII)

# 4b. Include standalone POSIX Linux installer so every Nagi EFI kit works standalone on Linux.
$linuxInstaller = Join-Path $PSScriptRoot 'install-nagi-efi.sh'
if (Test-Path -LiteralPath $linuxInstaller -PathType Leaf) {
    Copy-Item -LiteralPath $linuxInstaller -Destination (Join-Path $outFull 'install-nagi-efi.sh') -Force
    Write-Host '  included standalone Linux installer install-nagi-efi.sh'
}

# 4c. The additional terms of the loader and of the TPM module, and the table of the kit. A medium
# that carries the loader carries both, and each one takes a record of the manifest below.
Copy-Item -LiteralPath $termsSource -Destination (Join-Path $outFull 'LICENSE-EFI-TPM.md') -Force
Write-Host '  included the additional terms LICENSE-EFI-TPM.md'

$contents = New-Object System.Collections.ArrayList
[void]$contents.Add('# What is in this kit')
[void]$contents.Add('')
[void]$contents.Add('Nagi (amdgpu-wddm) EFI kit: the signed loader of this project, the Secure Boot key files')
[void]$contents.Add('of its owner, and the texts of its terms. `kit-manifest.json` holds the SHA-256 of every')
[void]$contents.Add('file below, and each program of this project compares a file with that hash before it')
[void]$contents.Add('writes the file to a disk or to a stick.')
[void]$contents.Add('')
[void]$contents.Add('| File | What it is |')
[void]$contents.Add('|---|---|')
$kitRows = [ordered]@{
    'bc250-stage.efi'     = 'the EFI loader of this project, signed'
    'bc250-stage.cfg'     = 'the settings that the loader reads on the ESP'
    'pk.esl'              = 'the platform key of the owner of this unit'
    'kek.esl'             = 'the key exchange key, which signs an update of db'
    'db.esl'              = 'the signature database: the Microsoft UEFI authorities and the key of this project'
    'dbx.esl'             = 'the list of forbidden signatures, which forbids nothing'
    'install-nagi-efi.sh' = 'the installer of this kit for a Linux system'
    'LICENSE-EFI-TPM.md'  = 'the additional terms of the loader and of the TPM module'
    'CONTENTS.md'         = 'this table'
    'kit-manifest.json'   = 'the name, the size and the SHA-256 of every file of the kit'
}
foreach ($name in $kitRows.Keys) {
    if (Test-Path -LiteralPath (Join-Path $outFull $name) -PathType Leaf) {
        [void]$contents.Add(('| `{0}` | {1} |' -f $name, $kitRows[$name]))
    }
}
if ($cipDestName) {
    [void]$contents.Add(('| `{0}` | the signed Custom Kernel Signers policy of this project |' -f $cipDestName))
}
[void]$contents.Add('')
[void]$contents.Add('The terms of the loader and of the TPM module stand in `LICENSE-EFI-TPM.md` of this kit.')
[void]$contents.Add('The licence of the rest of the project, and the notices, stand in the package of the driver.')
[IO.File]::WriteAllText((Join-Path $outFull 'CONTENTS.md'), (($contents -join "`n") + "`n"),
    (New-Object Text.UTF8Encoding $false))
Write-Host '  wrote the table of the kit CONTENTS.md'

# 5. Write kit-manifest.json with SHA-256 of every file.
$files = New-Object System.Collections.ArrayList
foreach ($f in Get-ChildItem -LiteralPath $outFull -File | Where-Object { $_.Name -ne 'kit-manifest.json' } | Sort-Object Name) {
    $h = (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash.ToUpperInvariant()
    [void]$files.Add([ordered]@{ name = $f.Name; bytes = [int64]$f.Length; sha256 = $h })
}
$manifest = [ordered]@{
    schema = 1
    created_utc = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')
    cks_policy = $cipDestName
    files = @($files)
}
[IO.File]::WriteAllText((Join-Path $outFull 'kit-manifest.json'), ($manifest | ConvertTo-Json -Depth 5), (New-Object Text.UTF8Encoding $false))
Write-Host "package-efi-kit: ok ($($files.Count) files in $outFull)"
