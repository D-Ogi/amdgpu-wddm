# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host test of driver\kmd\perf_data.h, spliced PerfGpuVersion (perf_data.c), and spliced hwinfo.c guards,
# plus a compile check of perf_data.h with kernel flags.
#
#   pwsh driver\kmd\test\run_perf_data.ps1 -Out $env:BC250_ROOT\scratch\perf-data [-Mutation <name>]
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\perf-data",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [ValidateSet('none', 'gpuversion-profile-ignored', 'hwinfo-chip-fallback')]
    [string]$Mutation = 'none'
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$kmd = Split-Path -Parent $here
$wdk = Join-Path $Kits 'microsoft.windows.wdk.x64\c'
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$sdklib = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory | Sort-Object Name | Select-Object -Last 1
$bin = Join-Path $msvc.FullName 'bin\Hostx64\x64'

$obj = Join-Path $Out 'obj'
New-Item -ItemType Directory -Force $Out, $obj | Out-Null
Remove-Item "$obj\*.obj" -Force -ErrorAction SilentlyContinue

function Invoke-Tool([string]$exe, [string[]]$argv) {
    & $exe @argv | ForEach-Object { if ($_ -notmatch '^\s*$|^Microsoft|^Copyright|^\S+\.c$') { Write-Host "  $_" } }
    if ($LASTEXITCODE -ne 0) { throw "$(Split-Path -Leaf $exe) failed ($LASTEXITCODE)" }
}

function Body([string]$File, [string[]]$Names) {
    $source = (Get-Content -Raw $File).Replace("`r`n", "`n")
    foreach ($name in $Names) {
        $found = [regex]::Matches($source, '(?m)^[A-Za-z][^\r\n;{}]*\b' + $name + '\([^;{}]*\)\s*\{')
        if ($found.Count -ne 1) { throw "$File has $($found.Count) definitions of $name" }
        $end = $found[0].Index + $found[0].Length; $level = 1
        while ($level -gt 0 -and $end -lt $source.Length) {
            if ($source[$end] -eq '{') { $level++ } elseif ($source[$end] -eq '}') { $level-- }
            $end++
        }
        if ($level) { throw "$name does not end" }
        $source.Substring($found[0].Index, $end - $found[0].Index)
    }
}

function SliceBetween([string]$Text, [string]$StartMarker, [string]$EndMarker) {
    $a = $Text.IndexOf($StartMarker)
    if ($a -lt 0) { throw "Start marker not found: $StartMarker" }
    $b = $Text.IndexOf($EndMarker, $a)
    if ($b -lt 0) { throw "End marker not found: $EndMarker" }
    return $Text.Substring($a, $b - $a)
}

function Edit([string]$Text, [string]$Old, [string]$New) {
    if ($Text.Split(@($Old), [StringSplitOptions]::None).Count -ne 2) {
        throw "The mutation '$Mutation' does not find its line one time"
    }
    return $Text.Replace($Old, $New)
}

$perfGpuFn = @(Body "$kmd\perf_data.c" 'PerfInputStatus', 'PerfGpuVersion') -join "`n"
$vbiosFn = @(Body "$kmd\hwinfo.c" 'VbiosPartNumber')[0]
$hwinfoWriteFn = @(Body "$kmd\hwinfo.c" 'HardwareInfoWrite')[0]
$hwinfoChipBlock = SliceBetween $hwinfoWriteFn '    chip = ChipTableLookup(' '    RtlStringCchPrintfW('

$spliced = @"
#include <wchar.h>
typedef long NTSTATUS;
typedef unsigned long ULONG;
typedef unsigned short USHORT, WCHAR;
typedef unsigned char UCHAR;
typedef const WCHAR* PCWSTR;
typedef size_t SIZE_T;
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS ((NTSTATUS)0x00000000L)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023L)
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define ATOM_STRING_COUNT_OFFSET 0x2fu
#define ATOM_STRING_START_OFFSET 0x6eu
#include "chip_table_gen.h"

typedef struct _MOCK_PROFILE {
    unsigned GcVersion;
    const char* ChipName;
} MOCK_PROFILE;

typedef struct _BC250_DEVICE {
    ULONG PciId;
    const MOCK_PROFILE* Profile;
    WCHAR VbiosPartNumber[BC250_PERF_NAME_CHARS];
} BC250_DEVICE;

typedef struct _DXGK_GPUVERSION {
    WCHAR BiosVersion[BC250_PERF_NAME_CHARS];
    WCHAR GpuArchitecture[BC250_PERF_NAME_CHARS];
} DXGK_GPUVERSION;

typedef struct _DXGKARG_QUERYADAPTERINFO {
    const void* pInputData;
    unsigned InputDataSize;
    void* pOutputData;
    unsigned OutputDataSize;
} DXGKARG_QUERYADAPTERINFO;
typedef void* PVOID;
#ifndef _In_
#define _In_
#endif
#include "query_output.h"

$perfGpuFn

$vbiosFn

static PCWSTR ProductionHwinfoResolveChip(const BC250_DEVICE* Device)
{
    static WCHAR profileChip[32];
    PCWSTR chip;
    SIZE_T i;
$hwinfoChipBlock
    return chip;
}
"@

switch ($Mutation) {
    'gpuversion-profile-ignored' {
        $spliced = Edit $spliced 'gcVersion = Bc250PerfResolveGcVersion(Device->Profile != NULL ? Device->Profile->GcVersion : 0u, Device->PciId);' 'gcVersion = Bc250PerfResolveGcVersion(0u, Device->PciId);'
    }
    'hwinfo-chip-fallback' {
        $spliced = Edit $spliced 'chip = L"Radeon Graphics";' 'chip = L"";'
    }
}

$template = (Get-Content -Raw (Join-Path $here 'perf_data_test.c')).Replace("`r`n", "`n")
$template = Edit $template '/* ACTUAL_PERF_AND_HWINFO */' $spliced
$actual = Join-Path $Out 'perf_data_actual.c'
[IO.File]::WriteAllText($actual, $template)

$env:TEMP = Join-Path $Out 'tmp'; $env:TMP = $env:TEMP
New-Item -ItemType Directory -Force $env:TEMP | Out-Null
$env:INCLUDE = ''
$env:LIB = ''

$incUser = @("/I$kmd", "/I$here", "/I$sdk\Include\$KitVersion\ucrt", "/I$sdk\Include\$KitVersion\um",
    "/I$sdk\Include\$KitVersion\shared", "/I$($msvc.FullName)\include")

Write-Host 'compile and link (host)'
$cflags = @('/nologo', '/TC', '/W4', '/WX', '/Od', '/Zi')
if ($Mutation -ne 'none') { $cflags += '/wd4189', '/wd4101' }
Invoke-Tool (Join-Path $bin 'cl.exe') ($cflags + $incUser +
    @("/Fo$obj\", "/Fd$obj\cl.pdb", "/Fe$Out\perf_data_test.exe", $actual) +
    @("/link", "/LIBPATH:$sdklib\ucrt\x64", "/LIBPATH:$sdklib\um\x64", "/LIBPATH:$($msvc.FullName)\lib\x64"))

Write-Host 'run'
$lines = @(& "$Out\perf_data_test.exe" 2>&1)
$code = $LASTEXITCODE
$lines | ForEach-Object { Write-Host $_ }

if ($Mutation -ne 'none') {
    if ($code -ne 1 -or -not ($lines -match '^FAIL ')) { throw "The test did not fail cleanly (exit $code) without the rule '$Mutation'" }
    Write-Host "mutation ${Mutation}: caught (exit $code)"
    exit 0
}

Write-Host 'compile-check (kernel flags, the header alone)'
$probe = Join-Path $Out 'perf_data_kernel.c'
Set-Content -Path $probe -Value '#include <ntddk.h>', '#include "perf_data.h"', 'unsigned PerfDataProbe(void) { return Bc250PerfResolveGcVersion(BC250_IP_VERSION(11, 0, 1), 0x15BF1002u); }' -Encoding ascii
Invoke-Tool (Join-Path $bin 'cl.exe') (@('/nologo', '/c', '/TC', '/kernel', '/GS-', '/W4', '/WX', '/O2', '/Zp8',
    '/D_AMD64_', '/DAMD64', '/D_WIN64', '/DWINNT=1', '/DNTDDI_VERSION=0x0A00000C', '/D_WIN32_WINNT=0x0A00', '/DNDEBUG',
    "/I$wdk\Include\$KitVersion\km", "/I$wdk\Include\$KitVersion\km\crt", "/I$wdk\Include\$KitVersion\shared",
    "/I$sdk\Include\$KitVersion\shared", "/I$kmd", "/Fo$obj\kernel-") + @($probe))

Write-Host ''
Write-Host "perf_data_test.exe exit code $code"
exit $code
