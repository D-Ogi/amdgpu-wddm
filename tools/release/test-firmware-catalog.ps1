# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Actual catalog membership; no installation, registry mutation, or trust-store import.
param(
    [Parameter(Mandatory)][string]$Directory,
    [string]$FamilyId = 'cyan-skillfish',
    [string]$InfName = '',
    [string]$CatName = ''
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'installer\firmware-package.ps1')
if (-not $InfName) { $InfName = Get-DriverStoreFamilyInfDefault $FamilyId }
if (-not $CatName) { $CatName = [IO.Path]::ChangeExtension($InfName, '.cat') }
$blobs = @(Get-DriverStoreFirmwareNames -FamilyId $FamilyId)
Test-DriverCatalogMembers -Directory $Directory -Names (@($InfName, 'bc250kmd.sys', 'amdgpu-state.bin') + $blobs) -CatName $CatName
"Driver Store catalog ($FamilyId / $CatName): INF, SYS, state and all $($blobs.Count) firmware members PASS"
