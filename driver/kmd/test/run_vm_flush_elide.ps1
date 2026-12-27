# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#Requires -Version 7.0
param([string]$Out)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
. "$repo\tools\build\common.ps1"
if (-not $Out) { $Out = Join-Path $repo 'scratch\vm-flush-elide' }
New-Item -ItemType Directory -Force $Out | Out-Null
$exe = Join-Path $Out 'vm_flush_elide_test.exe'
$src = Join-Path $PSScriptRoot 'vm_flush_elide_test.c'
$saved = Save-ProcessEnvironment
try {
    $null = Import-VsDevEnvironment $null $Out 'x64'
    & cl /nologo /W4 /WX /I"$repo\driver\shim\include" /Fe:$exe /Fo:$Out\ $src
    if ($LASTEXITCODE) { throw "compile failed ($LASTEXITCODE)" }
    & $exe
    if ($LASTEXITCODE) { throw "vm_flush_elide_test failed ($LASTEXITCODE)" }

    # Source ordering checks on driver/kmd/gfx.c (guards against stale-TLB Dekker races):
    # 1) The emission step of each ring loads PagingSubmitInFlight before VidMmReadPteGen(). These
    #    two steps hold the flush decision of a submission (GfxSubmitEmitFrame for node 0,
    #    GfxComputeEmit for node 2), which SubmitIbsLocked and SubmitComputeIbsLocked call.
    # 2) GfxSubmitPagingAccess bumps VidMmPteGen() before GfxSdmaPublishLocked() (doorbell).
    # 3) GfxPagingFenceArrivedAccess and GfxPagingReopenAfterReset bump VidMmPteGen() before clearing PagingSubmitInFlight.
    $gfxPath = Join-Path $repo 'driver\kmd\gfx.c'
    $gfxText = Get-Content -Raw -Path $gfxPath
    $checks = @(
        @{ Name = 'GfxSubmitEmitFrame reader order';
           Pattern = '(?s)static FORCEINLINE long GfxSubmitEmitFrame\(.*?const BOOLEAN pagingBefore = \(InterlockedCompareExchange\(&Gfx->PagingSubmitInFlight, 0, 0\) != 0\);\s*const LONG64 pteGenBefore = VidMmReadPteGen\(Device\);\s*const BOOLEAN needFlush = Bc250VmFlushNeeded\(&Gfx->GfxFlushState' },
        @{ Name = 'GfxComputeEmit reader order';
           Pattern = '(?s)static FORCEINLINE long GfxComputeEmit\(.*?const BOOLEAN pagingBefore = \(InterlockedCompareExchange\(&Gfx->PagingSubmitInFlight, 0, 0\) != 0\);\s*const LONG64 pteGenBefore = VidMmReadPteGen\(Device\);\s*const BOOLEAN needFlush = Bc250VmFlushNeeded\(&Gfx->ComputeFlushState' },
        @{ Name = 'GfxSubmitPagingAccess pre-doorbell bump';
           Pattern = '(?s)GfxSubmitPagingAccess\(.*?\(void\)VidMmBumpPteGen\(Device\);\s*GfxSdmaPublishLocked\(Device, ring\);' },
        @{ Name = 'GfxPagingFenceArrivedAccess pre-clear bump';
           Pattern = '(?s)GfxPagingFenceArrivedAccess\(.*?\(void\)VidMmBumpPteGen\(Device\);\s*if \(gfx->PagingSubmitSeq == Seq\) InterlockedExchange\(&gfx->PagingSubmitInFlight, 0\);' },
        @{ Name = 'GfxPagingReopenAfterReset pre-clear bump';
           Pattern = '(?s)GfxPagingReopenAfterReset\(.*?\(void\)VidMmBumpPteGen\(Device\);\s*\(void\)InterlockedCompareExchange\(&gfx->PagingSubmitInFlight, 0, pending\);' }
    )
    foreach ($c in $checks) {
        if ($gfxText -notmatch $c.Pattern) {
            throw "vm_flush_elide source ordering check failed: $($c.Name)"
        }
        Write-Host "vm_flush_elide ordering check PASS: $($c.Name)"
    }
} finally {
    Restore-ProcessEnvironment $saved
}
