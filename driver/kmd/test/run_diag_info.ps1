# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The black box of DxgkDdiCollectDiagnosticInfo (driver\kmd\diag_info.c) on the host, and the same source with the
# kernel flags. docs/design/collect-diagnostic-info.md is the design; diag_info_test.c says what the test holds.
#
#   pwsh -NoProfile -File driver\kmd\test\run_diag_info.ps1 -Root P:\BC-250 [-Out <dir>]
#
# The builder under test is copied next to the build, so that a negative control changes the copy and never the
# tree. The runner gives the test every step and sub-step name that the start code names (GuardStartStep and
# GuardStartSubStep in driver\kmd\*.c), so that the bucket rule is held to the real names.
#
# Each mutation is one rule's negative control and must make the test fail:
#   -NoFilter         the string filter lets every code through: rule 3 (the codes 0x21-0x7E).
#   -NoStop           a section that does not fit is skipped and a later one still goes in: rule 2 (the order of
#                     importance survives a small buffer).
#   -WriteTail        the builder clears the whole OS buffer: rule 2 (no byte at or after BufferSizeOut).
#   -VersionInBucket  the KMD version goes into the bucketing string: rule 4 (stable between versions).
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
      [string]$Out="$Root\scratch\build\diag-info",
      [string]$Kits="$Root\toolchain\nuget",
      [string]$KitVersion='10.0.26100.0',
      [switch]$NoFilter,[switch]$NoStop,[switch]$WriteTail,[switch]$VersionInBucket)
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$kmd=Join-Path $repo 'driver\kmd'
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $Out,$env:TEMP | Out-Null
Remove-Item (Join-Path $Out '*.obj'),(Join-Path $Out '*.exe') -Force -ErrorAction SilentlyContinue

$source=Get-Content (Join-Path $kmd 'diag_info.c') -Raw
function Set-Mutation([string]$Live,[string]$Dead,[string]$What) {
    if (!$script:source.Contains($Live)) { throw "negative control: $What moved in diag_info.c" }
    $script:source=$script:source.Replace($Live,$Dead)
}
if ($NoFilter) { Set-Mutation "return (Code >= 0x21u && Code <= 0x7Eu) ? (char)Code : '_';" 'return (char)Code;' 'the character rule' }
if ($NoStop) { Set-Mutation 'if (stopped || at + need > room) { stopped = 1; dropped++; continue; }' 'if ((stopped && 0) || at + need > room) { stopped = 1; dropped++; continue; }' 'the size rule' }
if ($WriteTail) { Set-Mutation 'room = box ? BufferBytes : 0;' 'room = box ? BufferBytes : 0; for (i = 0; i < room; i++) box[i] = 0;' 'the buffer size' }
if ($VersionInBucket) { Set-Mutation 'DiagAppend(Bucket, "bc250kmd_");' 'DiagAppend(Bucket, "bc250kmd_"); DiagAppendDecimal(Bucket, Snapshot->KmdVersion); DiagAppend(Bucket, "_");' 'the bucket prefix' }
[IO.File]::WriteAllText((Join-Path $Out 'diag_info.c'),$source)

# The step and sub-step names of the start code, read from the sources by text.
$names=[Collections.Generic.SortedSet[string]]::new([StringComparer]::Ordinal)
foreach ($file in Get-ChildItem $kmd -Filter *.c) {
    foreach ($m in [regex]::Matches((Get-Content $file.FullName -Raw),'GuardStart(Sub)?Step\([^,]+,\s*L"([^"]+)"\)')) {
        [void]$names.Add($(if ($m.Groups[1].Value) { 'sub:' } else { 'step:' }) + $m.Groups[2].Value)
    }
}

$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$cl=Join-Path $msvc.FullName 'bin\Hostx64\x64\cl.exe'
$sdk=Join-Path $Kits 'microsoft.windows.sdk.cpp\c';$libs=Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'
$wdk=Join-Path $Kits 'microsoft.windows.wdk.x64\c'
$env:INCLUDE='';$env:LIB=''

# The kernel flags of driver\kmd\build.ps1 on the tree's own file: the builder must stay plain C that /kernel takes.
& $cl /nologo /c /TC /kernel /GS- /W4 /WX /O2 /Zp8 /D_AMD64_ /DAMD64 /D_WIN64 /DWINNT=1 /DNTDDI_VERSION=0x0A00000C `
    /D_WIN32_WINNT=0x0A00 /DNDEBUG "/I$wdk\Include\$KitVersion\km" "/I$wdk\Include\$KitVersion\km\crt" "/I$kmd" `
    "/Fo$Out\kernel-diag_info.obj" (Join-Path $kmd 'diag_info.c')
if ($LASTEXITCODE -ne 0) { throw 'diag_info.c does not compile with the kernel flags' }

& $cl /nologo /TC /W4 /WX /O2 /MT "/I$kmd" "/I$($msvc.FullName)\include" "/I$sdk\Include\$KitVersion\ucrt" `
    "/Fo$Out\" "/Fe$Out\diag_info_test.exe" (Join-Path $Out 'diag_info.c') (Join-Path $PSScriptRoot 'diag_info_test.c') `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'diag info host build failed' }
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\diag_info_test.exe" @($names)
