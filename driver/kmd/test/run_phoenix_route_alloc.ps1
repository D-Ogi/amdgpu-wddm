# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\phoenix-route-alloc",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [ValidateSet('clang', 'msvc', 'both')][string]$Compiler = 'both',
    [ValidateSet('none', 'all')][string]$Mutation = 'none'
)
# Host test suite for driver/kmd/phoenix_route_alloc.h (MSVC + clang-cl /W4 /WX,
# header line-count budget <= 260, plus 5 real source-level mutations).
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP = Join-Path $Root 'scratch\tmp'
$env:TMP = $env:TEMP
$env:INCLUDE = ''
$env:LIB = ''
New-Item -ItemType Directory -Force $Out, $env:TEMP | Out-Null

$hdrPath = Join-Path $repo 'driver\kmd\phoenix_route_alloc.h'
$hdrLines = (Get-Content -LiteralPath $hdrPath).Count
Write-Host "phoenix_route_alloc.h line count: $hdrLines (budget <= 260)"
if ($hdrLines -gt 260) {
    throw "phoenix_route_alloc.h exceeds 260-line budget ($hdrLines lines)"
}

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$bin = Join-Path $msvc.FullName 'bin\Hostx64\x64'
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$libs = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'
$llvmDir = Get-ChildItem (Join-Path $Root 'toolchain') -Directory -Filter 'llvm-*-win64' -ErrorAction SilentlyContinue |
    Sort-Object Name | Select-Object -Last 1
if (-not $llvmDir) { throw 'clang-cl toolchain directory (llvm-*-win64) not found' }
$clang = Join-Path $llvmDir.FullName 'bin\clang-cl.exe'

$incClang = @(
    "/I$repo\driver\kmd",
    "/imsvc$($msvc.FullName)\include",
    "/imsvc$sdk\Include\$KitVersion\ucrt",
    "/imsvc$sdk\Include\$KitVersion\um",
    "/imsvc$sdk\Include\$KitVersion\shared"
)
$incMsvc = @(
    "/I$repo\driver\kmd",
    "/I$($msvc.FullName)\include",
    "/I$sdk\Include\$KitVersion\ucrt",
    "/I$sdk\Include\$KitVersion\um",
    "/I$sdk\Include\$KitVersion\shared"
)
$libPaths = @(
    "/LIBPATH:$($msvc.FullName)\lib\x64",
    "/LIBPATH:$libs\ucrt\x64",
    "/LIBPATH:$libs\um\x64"
)

. "$PSScriptRoot\host_native.ps1"

if ($Compiler -eq 'clang' -or $Compiler -eq 'both') {
    & $clang /nologo /TC /std:c11 /W4 /WX /clang:-Wall /clang:-Wextra /clang:-Wno-unused-function /O2 /MT `
        @incClang "/Fo$Out\route_alloc_clang.obj" /c "$PSScriptRoot\phoenix_route_alloc_test.c"
    if ($LASTEXITCODE -ne 0) { throw 'clang-cl compile failed' }
    & (Join-Path $bin 'link.exe') /nologo "/OUT:$Out\phoenix_route_alloc_clang.exe" @libPaths "$Out\route_alloc_clang.obj"
    if ($LASTEXITCODE -ne 0) { throw 'clang-cl link failed' }
    Invoke-NativeStep "$Out\phoenix_route_alloc_clang.exe"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

if ($Compiler -eq 'msvc' -or $Compiler -eq 'both') {
    & (Join-Path $bin 'cl.exe') /nologo /TC /std:c11 /W4 /WX /wd4201 /wd4127 /O2 /MT `
        @incMsvc "/Fo$Out\route_alloc_msvc.obj" /c "$PSScriptRoot\phoenix_route_alloc_test.c"
    if ($LASTEXITCODE -ne 0) { throw 'MSVC compile failed' }
    & (Join-Path $bin 'link.exe') /nologo "/OUT:$Out\phoenix_route_alloc_msvc.exe" @libPaths "$Out\route_alloc_msvc.obj"
    if ($LASTEXITCODE -ne 0) { throw 'MSVC link failed' }
    Invoke-NativeStep "$Out\phoenix_route_alloc_msvc.exe"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

if ($Mutation -eq 'all') {
    $mutDir = Join-Path $Out 'mutations'
    New-Item -ItemType Directory -Force $mutDir | Out-Null
    $hdrOrig = Get-Content -Raw -LiteralPath $hdrPath

    function Invoke-RouteMutation([string]$Name, [string]$MutatedHdr, [string]$ExpectPattern) {
        $d = Join-Path $mutDir $Name
        New-Item -ItemType Directory -Force $d | Out-Null
        [IO.File]::WriteAllText((Join-Path $d 'phoenix_route_alloc.h'), $MutatedHdr)
        $obj = Join-Path $d 'test.obj'
        $exe = Join-Path $d 'test.exe'
        $compileArgs = @('/nologo', '/TC', '/std:c11', '/W4', '/WX', '/clang:-Wno-unused-function', '/O2', '/MT', "/I$d") + $incClang + @("/Fo$obj", '/c', "$PSScriptRoot\phoenix_route_alloc_test.c")
        $cOut = (& $clang @compileArgs 2>&1) -join "`n"
        if ($LASTEXITCODE -ne 0) { throw "MUTATION SETUP ERROR ($Name): compile failed:`n$cOut" }
        $lOut = (& (Join-Path $bin 'link.exe') /nologo "/OUT:$exe" @libPaths $obj 2>&1) -join "`n"
        if ($LASTEXITCODE -ne 0) { throw "MUTATION SETUP ERROR ($Name): link failed:`n$lOut" }
        $rOut = (& $exe 2>&1) -join "`n"
        if ($LASTEXITCODE -eq 0) { throw "MUTATION FAILED ($Name): suite passed despite injected defect!" }
        if ($rOut -notmatch $ExpectPattern) { throw "MUTATION FAILED ($Name): missing pattern '$ExpectPattern':`n$rOut" }
        Write-Host "  MUTATION PASS ($Name): caught at runtime (matched '$ExpectPattern', rc=$LASTEXITCODE)"
    }

    Write-Host '=== Running 5 source-level mutation checks ==='
    $m1 = $hdrOrig.Replace('if (D->DetSegments == 0u || D->DetSegments > PHX_ROUTE_MAX_PER_PIPE_DET)',
                           'if (D->DetSegments == 0u)')
    if ($m1 -eq $hdrOrig) { throw 'Mutation 1 anchor not found' }
    Invoke-RouteMutation 'skip_det_limit' $m1 'FAIL: ROUTE_DET_7_REFUSED_3BIT_LIMIT'

    $m2 = $hdrOrig.Replace('return PHX_ROUTE_REFUSE_PANEL_DET;', '(void)0;')
    if ($m2 -eq $hdrOrig) { throw 'Mutation 2 anchor not found' }
    Invoke-RouteMutation 'skip_panel_det' $m2 'FAIL: ROUTE_PANEL_DET_MISMATCH_5_REFUSED'

    $m3 = $hdrOrig.Replace('Plan->Generation != Table->Generation ||', '')
    if ($m3 -eq $hdrOrig) { throw 'Mutation 3 anchor not found' }
    Invoke-RouteMutation 'skip_generation_check' $m3 'FAIL: ROUTE_REPLAY_AFTER_REMOVE_REFUSED'

    $m4 = $hdrOrig.Replace('A->PhyId == B->PhyId ||', '')
    if ($m4 -eq $hdrOrig) { throw 'Mutation 4 anchor not found' }
    Invoke-RouteMutation 'skip_direct_collision' $m4 'FAIL: ROUTE_DIRECT_PHY_COLLISION_REFUSED'

    $m5 = $hdrOrig.Replace('Caps->MinCompbufSegments < PHX_ROUTE_MIN_COMPBUF_SEGMENTS ||', '')
    if ($m5 -eq $hdrOrig) { throw 'Mutation 5 anchor not found' }
    Invoke-RouteMutation 'skip_min_compbuf_guard' $m5 'FAIL: ROUTE_MIN_COMPBUF_ZERO_REFUSED'
    Write-Host 'ALL 5 MUTATIONS CAUGHT!'
}

exit 0
