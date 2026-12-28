# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The requests that read and tune the governor (dpm_request_test.c). The functions under test come out of dpm.c and the
# snapshot out of dpm.h, so a negative control changes that copy and never the tree.
#  -Mutation long-reply    the driver writes its whole reply, whatever the caller's layout is.
#  -Mutation long-read     the driver reads a whole request, whatever the caller's layout is.
#  -Mutation any-size      a version goes with every size.
#  -Mutation any-flags     every flag word is taken.
#  -Mutation any-caller    a write needs no administrator.
#  -Mutation zone-lost     a tool from before the soft zone switches it off.
#  -Mutation new-flags     an old tool gets flags that it does not know.
#  -Mutation stale-flags   the reply to a confirmation still says that the start is not confirmed.
#  -Mutation removed       the driver answers for an adapter that is going away.
#  -Mutation asked-generation  a reply names the start that the caller asked for, and not the one that runs.
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\build\dpm-request",[ValidateSet('','long-reply','long-read','any-size','any-flags','any-caller','zone-lost','new-flags','stale-flags','removed','asked-generation')][string]$Mutation='')
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $Out | Out-Null

function Get-Part([string]$File,[string]$Start,[string]$End){
    $text=(Get-Content -LiteralPath "$repo\driver\kmd\$File" -Raw).Replace("`r`n","`n");$at=$text.IndexOf($Start)
    if($at -lt 0 -or $text.IndexOf($Start,$at+1) -ge 0){throw "$File does not have exactly one: $Start"}
    return $text.Substring($at,$text.IndexOf($End,$at)+$End.Length-$at)
}
$parts=foreach($f in 'static BOOLEAN ThermalEqual(','static BOOLEAN ZoneEqual(','static BOOLEAN ThresholdsEqual(','static BOOLEAN TuneEqual(',
                     'static ULONG TuneFloorMHz(','static void DpmLogTuneChange(','static ULONG DpmMarkFlags('){Get-Part 'dpm.c' $f "`n}`n"}
$code=($parts -join "`n")+"`n"+(Get-Part 'dpm.c' 'void DpmReadSnapshot(BC250_DEVICE* Device' "    RtlCopyMemory(Data, &reply, bytes);`n}`n")

# Each control: the live text, how often the requests have it, and what replaces it.
$control=@{
    'long-reply' =@('RtlCopyMemory(Data, &reply, bytes);',1,'RtlCopyMemory(Data, &reply, sizeof(reply));')
    'long-read'  =@('RtlCopyMemory(&in, Data, bytes);',1,'RtlCopyMemory(&in, Data, sizeof(in));')
    'any-size'   =@('g_TuneAbi[i].Size == Size',1,'Size != 0')
    'any-flags'  =@('EscapeFlags != expectedFlags.Value',2,'EscapeFlags == 0xFFFFFFFFu')
    'any-caller' =@('!Admin',2,'!Admin && EscapeFlags == 0')
    'zone-lost'  =@('        if (In->AbiVersion < BC250_DPM_TUNE_ABI_3) break;',1,'')
    'new-flags'  =@('    Reply->Flags &= 2 * Abi->LastFlag - 1;',1,'    (void)Abi;')
    'stale-flags'=@('    s->Snap.Flags &= ~(BC250_DPM_FLAG_PENDING | BC250_DPM_FLAG_CONFIRMED);',1,'')
    'removed'    =@('!ExAcquireRundownProtection(&Device->StartHealth.Readers)',2,'(void)ExAcquireRundownProtection(&Device->StartHealth.Readers), FALSE')
    'asked-generation'=@('Reply->Generation = S->Generation;',1,'Reply->Generation = Reply->ExpectedGeneration;')
}
if($Mutation){
    $live,$count,$broken=$control[$Mutation]
    if(([regex]::Matches($code,[regex]::Escape($live))).Count -ne $count){throw "negative control ${Mutation}: its line moved"}
    $code=$code.Replace($live,$broken)
}
[IO.File]::WriteAllText((Join-Path $Out 'dpm-request.inc'),$code)
[IO.File]::WriteAllText((Join-Path $Out 'dpm-snapshot.inc'),(Get-Part 'dpm.h' 'typedef struct _BC250_DPM_SNAP {' "} BC250_DPM_SNAP;`n"))

$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c';$libs=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
$include=@($Out,"$repo\driver\kmd","$repo\driver\shim\include","$repo\driver\shim\generated","$repo\driver\amdgpu-import","$($msvc.FullName)\include","$sdk\Include\10.0.26100.0\ucrt","$sdk\Include\10.0.26100.0\um","$sdk\Include\10.0.26100.0\shared") | ForEach-Object {"/I$_"}
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /O2 /MT @include "/Fo$Out\" "/Fe$Out\dpm_request_test.exe" "$PSScriptRoot\dpm_request_test.c" "$repo\driver\shim\bc250_clock.c" "$repo\driver\shim\bc250_dpm.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'dpm request host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\dpm_request_test.exe"
