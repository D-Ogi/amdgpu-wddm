# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Random EDID data through the real parser (edid_random_test.c), built with the address and undefined-behaviour
# sanitizers of the llvm-mingw clang of the workspace. The seed is fixed, so each run does the same.
#  -Mutation block-bound   a data block that runs past its collection is read all the same.
#  -Mutation vic-bound     the list of video codes takes one entry more than it has room for.
#  -Mutation old-answer    the last byte of the result keeps what it held before the call.
#  -Mutation no-freesync   the parser does not see one vendor block any more: the reach counts must notice it.
# Each control changes a copy of edid.c under -Out, never the tree.
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\build\edid-random",[ValidateSet('','block-bound','vic-bound','old-answer','no-freesync')][string]$Mutation='',[string]$Mingw="$Root\toolchain\llvm-mingw-20261020-ucrt-x86_64\bin")
$ErrorActionPreference='Stop'
$kmd=(Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
$env:PATH="$Mingw;$env:PATH"
New-Item -ItemType Directory -Force $Out | Out-Null
$code=[IO.File]::ReadAllText("$kmd\edid.c").Replace("`r`n","`n")
$control=@{
    'block-bound'=@('        if (i + 1 + len > dtdStart) break;','        if (i + 1 > dtdStart) break;')
    'vic-bound'  =@('        if (Info->CtaVicCount < BC250_EDID_MAX_CTA_VICS)','        if (Info->CtaVicCount <= BC250_EDID_MAX_CTA_VICS)')
    'old-answer' =@('    for (i = 0; i < sizeof(*Info); i++) clear[i] = 0;','    for (i = 0; i + 1 < sizeof(*Info); i++) clear[i] = 0;')
    'no-freesync'=@('#define BC250_OUI_AMD 0x00001Aul','#define BC250_OUI_AMD 0x00001Bul')
}
if($Mutation){
    $live,$broken=$control[$Mutation]
    if(([regex]::Matches($code,[regex]::Escape($live))).Count -ne 1){throw "negative control ${Mutation}: its line moved"}
    $code=$code.Replace($live,$broken)
}
[IO.File]::WriteAllText((Join-Path $Out 'edid.c'),$code)
$flags=@('-std=c11','-O1','-g','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-fno-sanitize-recover=undefined','-fno-omit-frame-pointer',"-I$kmd")
& "$Mingw\x86_64-w64-mingw32-clang.exe" @flags "$PSScriptRoot\edid_random_test.c" "$Out\edid.c" -o "$Out\edid_random_test.exe"
if($LASTEXITCODE -ne 0){throw 'edid random host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\edid_random_test.exe"