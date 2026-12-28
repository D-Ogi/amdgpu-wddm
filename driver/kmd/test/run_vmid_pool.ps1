# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\build\vmid-pool",[switch]$IgnoreRetirement,[switch]$IgnoreComputeRing,[switch]$IgnoreVcnRing)
$ErrorActionPreference='Stop'
if($IgnoreComputeRing -and !$PSBoundParameters.ContainsKey('Out')){$Out+='-compute-ring'}
if($IgnoreVcnRing -and !$PSBoundParameters.ContainsKey('Out')){$Out+='-vcn-ring'}
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $Out | Out-Null
# The header under test is copied next to the build, so that the negative control changes the copy and never the
# tree. -IgnoreRetirement is that control: a chooser that recycles a VMID without asking whether its last job has
# retired, with the rule check left in place and the model checking the safety property. It must fail by a check.
# -IgnoreComputeRing is the second one: "retired" asks the gfx ring only, as it did before the compute node, so a
# VMID whose compute job is still live reads as free. The two-ring model must fail by a check.
# -IgnoreVcnRing is the same for the VCN ring.
$pool=Get-Content "$repo\driver\kmd\vmid_pool.h" -Raw
if($IgnoreRetirement){
    $live='if (!(Members & (1u << v)) || !Bc250VmidRetiredEx(Table, v, Observed, ObservedCompute, ObservedVcn)) continue;'
    if(!$pool.Contains($live)){throw 'negative control: the chooser line moved'}
    $pool=$pool.Replace($live,'if (!(Members & (1u << v)) || ((Observed | ObservedCompute | ObservedVcn) & 0u)) continue;')
}
if($IgnoreComputeRing){
    $live='           (Table->LiveSeqCompute[Vmid] == 0 ||'
    if(!$pool.Contains($live)){throw 'negative control: the compute retirement line moved'}
    $pool=$pool.Replace($live,'           (((ObservedCompute & 0u) == 0u) || Table->LiveSeqCompute[Vmid] == 0 ||')
}
if($IgnoreVcnRing){
    $live='           (Table->LiveSeqVcn[Vmid] == 0 ||'
    if(!$pool.Contains($live)){throw 'negative control: the VCN retirement line moved'}
    $pool=$pool.Replace($live,'           (((ObservedVcn & 0u) == 0u) || Table->LiveSeqVcn[Vmid] == 0 ||')
}
[IO.File]::WriteAllText((Join-Path $Out 'vmid_pool.h'),$pool)
# The model below gets its pool as an argument. The driver must give the constant: a set that a start makes smaller
# from what it finds in the registers loses VMIDs with each restart of the device.
$gfx=Get-Content "$repo\driver\kmd\gfx.c" -Raw
$callers=[regex]::Matches($gfx,'\bBc250Vmid(Admit|FlushMask)\(\s*&\w+->Vmid,\s*([^,]+),')
if($callers.Count -ne 3 -or @($callers | Where-Object {$_.Groups[2].Value -cne 'BC250_VMID_CANDIDATES'}).Count){
    Write-Host 'FAIL gfx.c: the VMID pool is not the constant BC250_VMID_CANDIDATES in its three callers'
    exit 1
}
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c';$libs=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /O2 /MT "/I$Out" "/I$repo\driver\kmd" "/I$repo\driver\shim\include" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/Fo$Out\" "/Fe$Out\vmid_pool_test.exe" "$PSScriptRoot\vmid_pool_test.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'vmid pool host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\vmid_pool_test.exe"
