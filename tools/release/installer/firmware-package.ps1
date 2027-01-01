# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# BD-152: immutable Driver Store firmware sets per GPU family. Dot-sourcing does no I/O.
# Private staging and catalog membership execute on Windows PowerShell 5.1.

function Get-FirmwareProp($Obj, [string]$Name) {
    if ($null -eq $Obj) { return $null }
    if ($Obj -is [Collections.IDictionary]) {
        if ($Obj.Contains($Name)) { return $Obj[$Name] }
        return $null
    }
    $p = $Obj.PSObject.Properties[$Name]
    if ($null -ne $p) { return $p.Value }
    return $null
}

function Test-FirmwareProp($Obj, [string]$Name) {
    if ($null -eq $Obj) { return $false }
    if ($Obj -is [Collections.IDictionary]) { return [bool]$Obj.Contains($Name) }
    return ($null -ne $Obj.PSObject.Properties[$Name])
}

function Get-FirmwareFamilyKeys($Families) {
    if ($null -eq $Families) { return @() }
    if ($Families -is [Collections.IDictionary]) { return @($Families.Keys | ForEach-Object { [string]$_ }) }
    return @($Families.PSObject.Properties | ForEach-Object { [string]$_.Name })
}

function Get-DriverStoreFirmwareNames {
    param([string]$FamilyId = 'cyan-skillfish')
    $cyan = @('ce', 'me', 'mec', 'mec2', 'pfp', 'rlc', 'sdma', 'sdma1' | ForEach-Object { "cyan_skillfish2_$_.bin" })
    $phoenix = @(
        'psp_13_0_4_toc.bin', 'psp_13_0_4_ta.bin',
        'gc_11_0_1_imu.bin', 'gc_11_0_1_rlc.bin', 'gc_11_0_1_pfp.bin',
        'gc_11_0_1_me.bin', 'gc_11_0_1_mec.bin', 'gc_11_0_1_mes_2.bin', 'gc_11_0_1_mes1.bin',
        'sdma_6_0_1.bin', 'dcn_3_1_4_dmcub.bin'
    )
    switch ($FamilyId) {
        'cyan-skillfish' { return $cyan }
        'phoenix'        { return $phoenix }
        'all'            { return @($cyan) + @($phoenix) }
        default          { throw "unknown firmware family id: $FamilyId" }
    }
}

function Get-DriverStoreFamilyInfDefault([string]$FamilyId) {
    switch ($FamilyId) {
        'cyan-skillfish' { return 'bc250kmd.inf' }
        'phoenix'        { return 'bc250kmd_phoenix.inf' }
        default          { throw "unknown firmware family id: $FamilyId" }
    }
}

function Get-FamilyFirmware {
    param($Firmware, [string]$FamilyId = '')
    if ($null -eq $Firmware) { return $null }
    $families = Get-FirmwareProp $Firmware 'families'
    if (-not $FamilyId) { return $Firmware }
    if ($null -ne $families) {
        $famEntry = Get-FirmwareProp $families $FamilyId
        if ($null -eq $famEntry) { throw "manifest has no firmware list for family '$FamilyId'" }
        $out = [ordered]@{
            delivery      = Get-FirmwareProp $Firmware 'delivery'
            commit        = Get-FirmwareProp $Firmware 'commit'
            repository    = Get-FirmwareProp $Firmware 'repository'
            url_templates = @(Get-FirmwareProp $Firmware 'url_templates')
            install_dir   = Get-FirmwareProp $Firmware 'install_dir'
            family_id     = $FamilyId
            inf           = [string](Get-FirmwareProp $famEntry 'inf')
            cat           = [string](Get-FirmwareProp $famEntry 'cat')
            files         = @(Get-FirmwareProp $famEntry 'files')
        }
        if (-not (Test-FirmwareProp $Firmware 'delivery')) { $out.Remove('delivery') }
        return [pscustomobject]$out
    }
    if ($FamilyId -ceq 'cyan-skillfish' -or (Get-FirmwareProp $Firmware 'family_id') -ceq $FamilyId) { return $Firmware }
    throw "manifest has no firmware list for family '$FamilyId'"
}

function Assert-DriverStoreFirmwareFileList($Rows, [string]$FamilyId) {
    $expected = @(Get-DriverStoreFirmwareNames -FamilyId $FamilyId) + @('LICENSE.amdgpu')
    $list = @($Rows)
    if ($list.Count -ne $expected.Count) {
        throw "Driver Store firmware set for $FamilyId must contain $($expected.Count - 1) binaries and the licence"
    }
    foreach ($name in $expected) {
        $f = @($list | Where-Object { $_.name -ceq $name })
        if ($f.Count -ne 1 -or $f[0].sha256 -isnot [string] -or $f[0].sha256 -notmatch '\A[0-9a-fA-F]{64}\z' -or
            ($f[0].size -isnot [int] -and $f[0].size -isnot [long]) -or $f[0].size -le 0 -or $f[0].size -gt 1048576) {
            throw "invalid pinned firmware member $name"
        }
    }
}

function Test-DriverStoreFirmware {
    param($Firmware, [string]$FamilyId = '')
    $hasDelivery = Test-FirmwareProp $Firmware 'delivery'
    if (-not $hasDelivery) {
        if ($null -ne $Firmware -and (Get-FirmwareProp $Firmware 'install_dir') -ceq '%13%') {
            throw 'Driver Store firmware delivery contract is missing'
        }
        return $false # Old repair sets retain their own delivery contract.
    }
    $delivery = Get-FirmwareProp $Firmware 'delivery'
    $installDir = Get-FirmwareProp $Firmware 'install_dir'
    $commit = [string](Get-FirmwareProp $Firmware 'commit')
    if ($delivery -cne 'driver-store-v1' -or $installDir -cne '%13%' -or $commit -cnotmatch '\A[0-9a-f]{40}\z') {
        throw 'invalid Driver Store firmware delivery'
    }
    $families = Get-FirmwareProp $Firmware 'families'
    if ($null -ne $families) {
        $keys = @(Get-FirmwareFamilyKeys $families)
        if ($keys.Count -eq 0) { throw 'Driver Store firmware families map is empty' }
        $unionByName = @{}
        foreach ($fid in $keys) {
            $famEntry = Get-FirmwareProp $families $fid
            $famFiles = @(Get-FirmwareProp $famEntry 'files')
            Assert-DriverStoreFirmwareFileList $famFiles $fid
            foreach ($f in $famFiles) {
                if ($unionByName.ContainsKey($f.name)) {
                    $prev = $unionByName[$f.name]
                    if ($prev.sha256 -ine $f.sha256 -or [long]$prev.size -ne [long]$f.size) {
                        throw "conflicting pinned firmware member across families: $($f.name)"
                    }
                } else {
                    $unionByName[$f.name] = $f
                }
            }
        }
        $topFiles = @(Get-FirmwareProp $Firmware 'files')
        if ($topFiles.Count -ne $unionByName.Count) {
            throw 'top-level firmware files must equal the union of family firmware sets'
        }
        foreach ($name in $unionByName.Keys) {
            $f = @($topFiles | Where-Object { $_.name -ceq $name })
            $want = $unionByName[$name]
            if ($f.Count -ne 1 -or $f[0].sha256 -ine $want.sha256 -or [long]$f[0].size -ne [long]$want.size) {
                throw "top-level firmware member disagrees with family pin: $name"
            }
        }
        if ($FamilyId -and ($keys -cnotcontains $FamilyId)) {
            throw "Driver Store firmware does not declare family '$FamilyId'"
        }
        return $true
    }
    $effectiveFamily = if ($FamilyId) { $FamilyId } elseif (Test-FirmwareProp $Firmware 'family_id') { [string](Get-FirmwareProp $Firmware 'family_id') } else { 'cyan-skillfish' }
    Assert-DriverStoreFirmwareFileList @(Get-FirmwareProp $Firmware 'files') $effectiveFamily
    return $true
}

# Used before catalog generation and before install. Nothing is fetched here.
function Copy-DriverStoreFirmware {
    param($Firmware, [string]$FromDir, [string]$Destination, [string]$FamilyId = '')
    $targetFw = if ($FamilyId) { Get-FamilyFirmware -Firmware $Firmware -FamilyId $FamilyId } else { $Firmware }
    $effectiveFamily = if ($FamilyId) { $FamilyId } elseif (Test-FirmwareProp $targetFw 'family_id') { [string](Get-FirmwareProp $targetFw 'family_id') } else { 'cyan-skillfish' }
    if (-not (Test-DriverStoreFirmware -Firmware $targetFw -FamilyId $effectiveFamily)) { throw 'package has no Driver Store firmware contract' }
    $blobNames = @(Get-DriverStoreFirmwareNames -FamilyId $effectiveFamily)
    $rows = @(Get-FirmwareProp $targetFw 'files')
    foreach ($name in $blobNames) {
        $f = @($rows | Where-Object { $_.name -ceq $name })[0]
        $src = Join-Path $FromDir $name
        if (-not [IO.File]::Exists($src) -or (Get-Item -LiteralPath $src).Length -ne $f.size -or
            (Get-FileHash -LiteralPath $src -Algorithm SHA256).Hash -ine $f.sha256) { throw "firmware input differs from pin: $name" }
    }
    [void][IO.Directory]::CreateDirectory($Destination)
    foreach ($name in $blobNames) {
        [IO.File]::Copy((Join-Path $FromDir $name), (Join-Path $Destination $name), $true)
        $f = @($rows | Where-Object { $_.name -ceq $name })[0]
        $dst = Join-Path $Destination $name
        if ((Get-Item -LiteralPath $dst).Length -ne $f.size -or (Get-FileHash -LiteralPath $dst -Algorithm SHA256).Hash -ine $f.sha256) {
            throw "copied firmware differs from pin: $name"
        }
    }
}

function Initialize-FirmwarePackageNative {
    if (-not ('AmdgpuWddm.PackageStage' -as [type])) {
        Add-Type -Path (Join-Path $PSScriptRoot 'PackageStage.cs')
    }
}

function Test-DriverCatalogMembers {
    param([string]$Directory, [string[]]$Names, [string]$CatName = 'bc250kmd.cat')
    Initialize-FirmwarePackageNative
    $cat = Join-Path $Directory $CatName
    foreach ($name in $Names) {
        $relative = [AmdgpuWddm.PackageStage]::MemberPath($name)
        if (-not [AmdgpuWddm.CatalogMembership]::Contains($cat, (Join-Path $Directory $relative))) {
            throw "signed catalog does not contain these file bytes: $name"
        }
    }
}

# Return a scope which holds files against write/delete through the native stage
# call. The caller must dispose it, including on refusal. No receipt on failure.
function New-HydratedDriverPackage {
    param($Manifest, [string]$PackageRoot, [string]$FirmwareDir, [string]$Parent,
        [string]$FamilyId = 'cyan-skillfish', [string]$InfName = '', [string]$CatName = '')
    if (-not (Test-DriverStoreFirmware -Firmware $Manifest.firmware -FamilyId $FamilyId)) {
        throw 'package has no Driver Store firmware contract'
    }
    $familyFw = Get-FamilyFirmware -Firmware $Manifest.firmware -FamilyId $FamilyId
    if (-not $InfName) {
        $fromFw = [string](Get-FirmwareProp $familyFw 'inf')
        $InfName = if ($fromFw) { $fromFw } else { Get-DriverStoreFamilyInfDefault $FamilyId }
    }
    if (-not $CatName) {
        $fromCat = [string](Get-FirmwareProp $familyFw 'cat')
        $CatName = if ($fromCat) { $fromCat } else { [IO.Path]::ChangeExtension($InfName, '.cat') }
    }
    $bad = Test-FirmwareFolder $familyFw $FirmwareDir
    if ($bad.Count) { throw "firmware not ready: $($bad -join '; ')" }

    # Determine allowed family INF/CAT files in payload/kmd/ so any unknown INF (such as other.inf)
    # is refused before staging, while sibling release family INFs/CATs are excluded from this scope.
    $allowedInfs = @($InfName)
    $allowedCats = @($CatName)
    $familiesMap = Get-FirmwareProp $Manifest.firmware 'families'
    if ($null -ne $familiesMap) {
        foreach ($fid in (Get-FirmwareFamilyKeys $familiesMap)) {
            $fe = Get-FirmwareProp $familiesMap $fid
            $fi = [string](Get-FirmwareProp $fe 'inf')
            if (-not $fi) { $fi = Get-DriverStoreFamilyInfDefault $fid }
            $fc = [string](Get-FirmwareProp $fe 'cat')
            if (-not $fc) { $fc = [IO.Path]::ChangeExtension($fi, '.cat') }
            if ($allowedInfs -cnotcontains $fi) { $allowedInfs += $fi }
            if ($allowedCats -cnotcontains $fc) { $allowedCats += $fc }
        }
    }

    $allInputs = @($Manifest.files | Where-Object { $_.path -clike 'payload/kmd/*' })
    $inputs = @()
    foreach ($f in $allInputs) {
        $rel = ([string]$f.path).Substring(12)
        if ($rel -match '\.inf\z') {
            if ($allowedInfs -cnotcontains $rel) { throw "unexpected INF in manifest KMD payload: $rel" }
            if ($rel -cne $InfName) { continue }
        } elseif ($rel -match '\.cat\z') {
            if ($allowedCats -cnotcontains $rel) { throw "unexpected CAT in manifest KMD payload: $rel" }
            if ($rel -cne $CatName) { continue }
        }
        $inputs += $f
    }
    $names = @($inputs | ForEach-Object { ([string]$_.path).Substring(12) })
    $infPath = Join-Path $PackageRoot ("payload\kmd\$InfName")
    if (-not (Test-Path -LiteralPath $infPath -PathType Leaf)) { throw "missing family INF in package: $InfName" }
    $infText = [IO.File]::ReadAllText($infPath)
    Assert-DriverStatePackageMembers -Names $names -InfText $infText -DriverPackage $Manifest.driver_package -InfName $InfName -CatName $CatName
    $blobNames = @(Get-DriverStoreFirmwareNames -FamilyId $FamilyId)
    $fwRows = @(Get-FirmwareProp $familyFw 'files')
    Initialize-FirmwarePackageNative
    $scope = New-Object AmdgpuWddm.PackageStage $Parent
    try {
        foreach ($f in $inputs) {
            $name = ([string]$f.path).Substring(12)
            $scope.Copy((Join-Path $PackageRoot $f.path), $name, [long]$f.size)
        }
        foreach ($name in $blobNames) {
            $f = @($fwRows | Where-Object { $_.name -ceq $name })[0]
            $scope.Copy((Join-Path $FirmwareDir $name), $name, [long]$f.size)
        }
        $scope.Seal()
        foreach ($f in $inputs) {
            $p = Join-Path $scope.DirectoryPath (([string]$f.path).Substring(12))
            if ((Get-Sha256 $p) -ine $f.sha256 -or (Get-Item -LiteralPath $p).Length -ne $f.size) {
                throw "private staged file differs from manifest: $($f.path)"
            }
        }
        foreach ($f in $fwRows) {
            if ($f.name -ceq 'LICENSE.amdgpu') { continue }
            $p = Join-Path $scope.DirectoryPath $f.name
            if ((Get-Sha256 $p) -ine $f.sha256 -or (Get-Item -LiteralPath $p).Length -ne $f.size) { throw "private firmware differs from pin: $($f.name)" }
        }
        $members = @($names | Where-Object { $_ -cne $CatName -and $_ -cnotmatch '\.cer\z' }) + @($blobNames)
        Test-DriverCatalogMembers -Directory $scope.DirectoryPath -Names $members -CatName $CatName
        return $scope
    } catch { $scope.Dispose(); throw }
}

function Assert-DriverStatePackageMembers {
    param([string[]]$Names,[string]$InfText,$DriverPackage,[string]$InfName = 'bc250kmd.inf',[string]$CatName = '')
    if (-not $CatName) { $CatName = [IO.Path]::ChangeExtension($InfName, '.cat') }
    $required = @($InfName, 'bc250kmd.sys', $CatName)
    if($InfText -match '(?im)^\s*HKR\s*,\s*,\s*AmdgpuStateCatalog\s*,'){$required+='amdgpu-state.bin'}
    if ($DriverPackage) {
        if ($DriverPackage.schema -ne 1 -or $DriverPackage.root -cne 'payload/kmd' -or
            $InfText -notmatch '(?im)^\[Amdgpu_UserModeDriver\]\s*$') { throw 'invalid DriverStore UMD contract' }
        Initialize-FirmwarePackageNative
        $leaves = @{}
        foreach ($row in @($DriverPackage.members)) {
            $member = [AmdgpuWddm.PackageStage]::MemberPath([string]$row.member)
            if ([string]$row.path -cne ('payload/kmd/' + $member.Replace('\','/'))) { throw 'DriverStore member path disagrees' }
            $leaf = [IO.Path]::GetFileName($member)
            if ($leaves.ContainsKey($leaf)) { throw "duplicate DriverStore basename: $leaf" }
            $leaves[$leaf] = $true
            $required += $member.Replace('\','/')
        }
        if ($DriverPackage.members.Count -lt 24) { throw 'incomplete DriverStore UMD contract' }
    } elseif ($InfText -match '(?im)^\[Amdgpu_UserModeDriver\]\s*$') { throw 'missing DriverStore UMD contract' }
    if($Names.Count -ne $required.Count){throw 'invalid manifest KMD payload set'}
    foreach($name in $required) {
        if(@($Names | Where-Object {$_ -ceq $name}).Count -ne 1){throw "missing or duplicate KMD payload: $name"}
    }
}

function Assert-DriverCatalogSigner {
    param([string]$Directory, [string]$Certificate, [string]$CatName = 'bc250kmd.cat')
    $expected = New-Object Security.Cryptography.X509Certificates.X509Certificate2 $Certificate
    try {
        $sig = Get-AuthenticodeSignature -LiteralPath (Join-Path $Directory $CatName)
        if ([string]$sig.Status -cne 'Valid' -or -not $sig.SignerCertificate -or
            $sig.SignerCertificate.Thumbprint -ine $expected.Thumbprint) { throw 'driver catalog signature is not trusted with the package certificate' }
    } finally { $expected.Dispose() }
}
