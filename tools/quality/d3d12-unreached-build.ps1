# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The two builds of the D3D12 shell that d3d12_unreached.py judges: release and lab, x64, without optimization and
# without folding: at /O2 clang drops a call whose result it knows, and the function then looks unreached. Nothing ships
# from here. The caller writes sources.txt and includes.txt into -Out. Each flavour gets
# <Out>\<flavour>\obj\<source>.obj and <Out>\<flavour>\shell.map. The defines are those of
# tools\build\build-umd-d3d12.ps1. That recipe also runs the host gates of the shell, which takes minutes.
param([Parameter(Mandatory)][string]$Root,[Parameter(Mandatory)][string]$Out,[int]$Jobs=8)
$ErrorActionPreference='Stop'
. "$PSScriptRoot\..\build\common.ps1"
. "$PSScriptRoot\..\build\umd-compiler.ps1"
$repo=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$sources=[IO.File]::ReadAllLines("$Out\sources.txt")
$headers=Get-Bc250D3D12HeaderRoots $Root
$wdk="$Root\toolchain\nuget\microsoft.windows.wdk.x64\c\Include\10.0.26100.0"
$includes=@($headers.Api,$headers.Ddi)+[IO.File]::ReadAllLines("$Out\includes.txt")+@("$wdk\um","$wdk\shared",
    "$repo\driver\contract\third_party","$repo\driver\contract\uapi-shim","$repo\driver\umd\d3d12\engine-ddi")
$saved=Save-ProcessEnvironment
try {
    $env:TEMP=$Out; $env:TMP=$Out
    $null=Import-VsDevEnvironment -TempDir $Out -Arch x64
    # The compiler and the linker add these to their command lines, so an /OPT from outside could hide a function.
    $env:CL=$null; $env:_CL_=$null; $env:LINK=$null; $env:_LINK_=$null
    $compiler=Resolve-Bc250UmdCompiler $Root 'clang-cl' '' $Out 'x64'
    foreach ($flavour in 'release','lab') {
        $dir="$Out\$flavour"
        New-Item -ItemType Directory -Force "$dir\obj" | Out-Null
        $define=if ($flavour -eq 'lab') { '/DAMDGPU_WDDM_LAB_FLAVOUR=1' } else { '/DNDEBUG' }
        # /Z7 without a root to shorten: the gate reads the full path of the source file of each function.
        $flags=ConvertTo-Bc250ClangFlags (@('/nologo','/std:c++20','/EHsc','/w','/Od','/Gy','/Z7','/arch:AVX2','/MT',
            '/DNOMINMAX','/external:W0',$define)+@($includes | ForEach-Object { "/external:I$_" })) 'x64' @()
        $failed=@($sources | ForEach-Object -ThrottleLimit $Jobs -Parallel {
            $text=& $using:compiler @using:flags /c "/Fo$using:dir\obj\$([IO.Path]::GetFileNameWithoutExtension($_)).obj" $_ 2>&1
            if ($LASTEXITCODE) { "$_`n$(($text | Select-Object -First 8) -join "`n")" }
        })
        if ($failed) { $failed; throw "$flavour`: $($failed.Count) source file(s) do not compile" }
        $objects=@($sources | ForEach-Object { "$dir\obj\$([IO.Path]::GetFileNameWithoutExtension($_)).obj" })
        & link.exe /nologo /DLL "/OUT:$dir\shell.dll" "/MAP:$dir\shell.map" /OPT:REF /OPT:NOICF /INCREMENTAL:NO `
            "/DEF:$repo\driver\umd\d3d12\amdgpu_wddm_d3d12.def" '/ENTRY:Bc250UmdDllEntry' @objects
        if ($LASTEXITCODE) { throw "$flavour`: the link failed ($LASTEXITCODE)" }
    }
} finally { Restore-ProcessEnvironment $saved }
