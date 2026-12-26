# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\interop-policy",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [ValidateSet('none', 'interop-skip-unsupported', 'interop-start-clears-sibling', 'interop-unmark-deletes-sibling', 'interop-unlisted-begin', 'interop-remove-orphans-marker', 'interop-marker-ignored', 'interop-mark-forgets', 'interop-unmark-forgets', 'interop-failed-close-forgets', 'interop-restart-forgets', 'interop-confirmation-ignored')]
    [string]$Mutation = 'none'
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$kmd = Split-Path -Parent $here
$repo = Split-Path -Parent (Split-Path -Parent $kmd)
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

$env:TEMP = Join-Path $Root 'scratch\tmp'; $env:TMP = $env:TEMP
$env:INCLUDE = ''
$env:LIB = ''

$incUser = @("/I$here", "/I$kmd", "/I$repo\driver\shim\include", "/I$sdk\Include\$KitVersion\ucrt", "/I$sdk\Include\$KitVersion\um",
    "/I$sdk\Include\$KitVersion\shared", "/I$($msvc.FullName)\include")

function Edit-Source([string]$Text, [string]$Old, [string]$New) {
    if ($Text.Split(@($Old), [StringSplitOptions]::None).Count -ne 2) {
        throw "The mutation '$Mutation' does not find its line one time"
    }
    return $Text.Replace($Old, $New)
}

$interopRaw = (Get-Content -Raw (Join-Path $kmd 'interop.c')).Replace("`r`n", "`n")
$interopStart = $interopRaw.IndexOf('#define INTEROP_SETTING_BLIT')
if ($interopStart -lt 0) { throw 'interop.c marker not found' }
$interopSlice = $interopRaw.Substring($interopStart)

switch ($Mutation) {
    'interop-skip-unsupported' {
        $interopSlice = Edit-Source $interopSlice 'if (!InteropDeviceSupported(Device)) {' 'if (Device == NULL) {'
    }
    'interop-start-clears-sibling' {
        $interopSlice = Edit-Source $interopSlice 'otherMarked = InteropAnyOtherMarkedLocked(s);' 'otherMarked = FALSE;'
    }
    'interop-unmark-deletes-sibling' {
        $interopSlice = Edit-Source $interopSlice 'const BOOLEAN siblingMarked = InteropAnyOtherMarkedLocked(S);' 'const BOOLEAN siblingMarked = FALSE;'
    }
    'interop-unlisted-begin' {
        $interopSlice = Edit-Source $interopSlice "    if (!s->Listed) {`n        InteropListUnlock();`n        return FALSE;`n    }" "    (void)s->Listed;"
    }
    'interop-remove-orphans-marker' {
        $interopSlice = Edit-Source $interopSlice "    if (s->Session.users != 0 || s->Session.marked != 0)`n        InteropEvent(s, BC250_INTEROP_EVENT_STOP, `"`");" "    (void)s;"
    }
    'interop-marker-ignored' {
        $interopSlice = Edit-Source $interopSlice '} else if (!NT_SUCCESS(marked)) {' '} else if (!marked && 0) {'
    }
    'interop-mark-forgets' {
        $interopSlice = Edit-Source $interopSlice 'end_marker_in_use(bootId, S->Session.unclean)' 'end_marker_in_use(bootId, 0)'
    }
    'interop-unmark-forgets' {
        $interopSlice = Edit-Source $interopSlice 'status = S->Session.unclean ? InteropStore(' 'status = !S ? InteropStore('
    }
    'interop-failed-close-forgets' {
        $interopSlice = Edit-Source $interopSlice 'if (d.marker.remove && NT_SUCCESS(persist))' 'if (d.marker.remove)'
    }
    'interop-restart-forgets' {
        $interopSlice = Edit-Source $interopSlice 'in.boot_confirmed = GuardBootConfirmed();' 'in.boot_confirmed = 0;'
    }
    'interop-confirmation-ignored' {
        $interopSlice = Edit-Source $interopSlice 'in.starts_confirmed = Device->StartsConfirmed;' 'in.starts_confirmed = 1;'
    }
}

$lifecycleTemplate = (Get-Content -Raw (Join-Path $here 'interop_lifecycle_test.c')).Replace("`r`n", "`n")
$lifecycleActual = Edit-Source $lifecycleTemplate '/* ACTUAL_INTEROP_C */' $interopSlice
$lifecycleSrc = Join-Path $Out 'interop_lifecycle_actual.c'
[IO.File]::WriteAllText($lifecycleSrc, $lifecycleActual)

$lifecycleFlags = @('/nologo', '/TC', '/W4', '/WX', '/O2', '/Zi', '/wd4201', '/wd4214')
if ($Mutation -ne 'none') { $lifecycleFlags += @('/wd4189', '/wd4702', '/wd4101', '/wd4505') }

Write-Host "compile and link interop_lifecycle_test (mutation: $Mutation)"
Invoke-Tool (Join-Path $bin 'cl.exe') ($lifecycleFlags + $incUser +
    @("/Fo$obj\", "/Fd$obj\lifecycle.pdb", "/Fe$Out\interop_lifecycle_test.exe") +
    @((Join-Path $kmd 'interop_policy.c'), $lifecycleSrc) +
    @("/link", "/LIBPATH:$sdklib\ucrt\x64", "/LIBPATH:$sdklib\um\x64", "/LIBPATH:$($msvc.FullName)\lib\x64"))

Write-Host 'run interop_lifecycle_test'
$lifecycleLines = @(& "$Out\interop_lifecycle_test.exe" 2>&1)
$lifecycleCode = $LASTEXITCODE
$lifecycleLines | ForEach-Object { Write-Host $_ }
if ($Mutation -ne 'none') {
    if ($lifecycleCode -eq 0 -or -not ($lifecycleLines -match '^FAIL line')) {
        throw "The test passes without the rule '$Mutation'"
    }
    Write-Host "mutation ${Mutation}: caught"
    exit 0
}
if ($lifecycleCode -ne 0) { exit $lifecycleCode }

Write-Host 'compile and link (host, no WDK header)'
Invoke-Tool (Join-Path $bin 'cl.exe') (@('/nologo', '/TC', '/W4', '/WX', '/Od', '/Zi') + $incUser +
    @("/Fo$obj\", "/Fd$obj\cl.pdb", "/Fe$Out\interop_policy_test.exe") +
    @((Join-Path $kmd 'interop_policy.c'), (Join-Path $here 'interop_policy_test.c')) +
    @("/link", "/LIBPATH:$sdklib\ucrt\x64", "/LIBPATH:$sdklib\um\x64", "/LIBPATH:$($msvc.FullName)\lib\x64"))

Write-Host 'run'
& "$Out\interop_policy_test.exe"
$code = $LASTEXITCODE

Write-Host 'compile-check (kernel flags, same source, no link)'
$kernFlags = @('/nologo', '/c', '/TC', '/kernel', '/GS-', '/W4', '/WX', '/O2', '/Zi', '/Zp8', '/GF', '/Gy',
    '/D_AMD64_', '/DAMD64', '/D_WIN64', '/DWINNT=1', '/DNTDDI_VERSION=0x0A00000C', '/D_WIN32_WINNT=0x0A00', '/DNDEBUG',
    "/I$wdk\Include\$KitVersion\km", "/I$wdk\Include\$KitVersion\km\crt", "/I$kmd", "/I$repo\driver\shim\include", "/Fo$obj\kernel-", "/Fd$obj\clkernel.pdb")
Invoke-Tool (Join-Path $bin 'cl.exe') ($kernFlags + @((Join-Path $kmd 'interop_policy.c')))

Write-Host ''
Write-Host "interop_policy_test.exe exit code $code"
exit $code

