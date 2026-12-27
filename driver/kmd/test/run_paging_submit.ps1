# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The submission of one paging buffer to SDMA0 (paging_submit_test.c). The functions of gfx.c come out of it as a copy,
# so a negative control changes the copy and never the tree. The ring, the SDMA packets and the reader of the private
# records are the driver's own files. The copy is the release flavour: the lab hang and the lab receipts are not in it.
#  -Mutation undo-refused   a refused reservation is undone, although it has none: the pointer goes back.
#  -Mutation keep-refused   the dwords in front of a refused packet stay in the ring.
#  -Mutation keep-claim     a refusal keeps the one place for a submission.
#  -Mutation no-fence-room  the reservation has no room for the fence.
#  -Mutation no-own-pad     the pad up to the 2^32 byte boundary goes out with the submission.
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
      [string]$Out="$Root\scratch\build\paging-submit",
      [ValidateSet('','undo-refused','keep-refused','keep-claim','no-fence-room','no-own-pad')][string]$Mutation='')
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$shim=Join-Path $repo 'driver\shim'
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $Out | Out-Null
$gfx=(Get-Content "$repo\driver\kmd\gfx.c" -Raw).Replace("`r`n","`n")

function Get-Part([string]$Start){
    $at=$gfx.IndexOf($Start)
    if($at -lt 0 -or $gfx.IndexOf($Start,$at+1) -ge 0){throw "gfx.c does not have exactly one: $Start"}
    $end=$gfx.IndexOf("`n}",$at)
    return $gfx.Substring($at,$gfx.IndexOf("`n",$end+1)+1-$at)
}

$parts=@([regex]::Matches($gfx,'(?m)^#define BC250_PAGING_(FENCE|MARKER)_SLOT .*$').Value)
if($parts.Count -ne 2){throw 'gfx.c: the two paging slots moved'}
$parts+=foreach($p in @('static BOOLEAN GfxPagingSubmitReadyAccess(','static void GfxPagingSubmitFailAccess(',
    'BOOLEAN GfxPagingReopenAfterReset(','static BOOLEAN GfxPagingFenceArrivedAccess(','static int PagingCountRing(',
    'static int PagingWriteRing(','typedef struct _GFX_BOUNDARY_NOTE {','static void GfxSdmaPublishLocked(',
    'static void GfxSdmaBoundaryLocked(','static void GfxLogBoundary(','static NTSTATUS GfxSubmitPagingAccess(')){Get-Part $p}
$code=($parts -join "`n")+"`n"
if((Get-Content "$shim\bc250_sdma.c" -Raw) -notmatch '(?m)^#define BC250_SDMA_RING_MAX_DW\s+4096u'){throw 'bc250_sdma.c: the ring size of the test is not the size of the driver'}

# Each control: the live text, once in the copy, and what replaces it.
$control=@{
    'undo-refused'  =@('        if (result != 0) amdgpu_ring_undo(ring);','        ;',
                       "    if (result != 0)`n    {`n","    if (result != 0)`n    {`n        amdgpu_ring_undo(ring);`n")
    'keep-refused'  =@('        if (result != 0) amdgpu_ring_undo(ring);','        ;')
    'keep-claim'    =@("        InterlockedExchange(&gfx->PagingSubmitInFlight, 0);`n        GfxLogBoundary(","        GfxLogBoundary(")
    'no-fence-room' =@('    count = dwords + bc250_sdma_fence_size(ring, AMDGPU_FENCE_FLAG_INT);','    count = dwords;')
    'no-own-pad'    =@('    GfxSdmaBoundaryLocked(Device, ring, count, &boundary);','    RtlZeroMemory(&boundary, sizeof(boundary)); (void)GfxSdmaBoundaryLocked;')
}
if($Mutation){
    $edit=$control[$Mutation]
    for($i=0;$i -lt $edit.Count;$i+=2){
        if(([regex]::Matches($code,[regex]::Escape($edit[$i]))).Count -ne 1){throw "negative control ${Mutation}: its line moved"}
        $code=$code.Replace($edit[$i],$edit[$i+1])
    }
}
[IO.File]::WriteAllText((Join-Path $Out 'paging-submit.inc'),$code)

$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c';$libs=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
$include=@($Out,"$repo\driver\kmd","$shim\include",$shim,"$repo\driver\amdgpu-import","$repo\third_party\linux-amdgpu",
           "$($msvc.FullName)\include","$sdk\Include\10.0.26100.0\ucrt") | ForEach-Object {"/I$_"}
# C4245: the SDMA packet macros of AMD give a signed int with bit 31 set.
$sources=@("$PSScriptRoot\paging_submit_test.c","$repo\driver\kmd\paging_private.c","$shim\bc250_sdma.c","$shim\bc250_ring.c","$shim\bc250_nbio.c","$shim\shim.c")
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /wd4245 /O2 /MT /D_CRT_SECURE_NO_WARNINGS @include "/Fo$Out\" "/Fe$Out\paging_submit_test.exe" @sources /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'paging submit host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\paging_submit_test.exe"
