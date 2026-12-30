# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\build\bd018",[switch]$AssumePhaseHz,[switch]$OldDescribe60,[switch]$OldDescribeIdentity,[switch]$OldDescribeSurfaceOnly,[switch]$OldPixelRateFixed,[switch]$OldPowerReturn,[switch]$Lab,
    [ValidateSet('','HealthIgnoresPowerOff','HealthIgnoresConnector','AudioOnFailure','PathAdmitsAnyTarget','OwnerAlwaysStatic')][string]$CommitMutation='')
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $Out | Out-Null
$source=Get-Content (Join-Path $repo 'driver\kmd\display.c') -Raw
$first=$source.IndexOf('NTSTATUS DisplayPrepareInheritedTiming(')
$last=$source.IndexOf('static NTSTATUS OfferSourceMode(',$first)
$code=$source.Substring($first,$last-$first)
[IO.File]::WriteAllText((Join-Path $Out 'display_timing_actual.inc'),$code)
$vidpn=''
# Bc250UpdateActiveVidPnPresentPath answers through DisplayUpdateActiveRouteStatus, which normalises the source of a
# second route before it asks DisplayStaticRouteStatus, so that helper comes out between the two.
foreach($signature in @('static ULONG ScalingFromPath(','static BOOLEAN ScalingPinned(','static void DisplayRecordRotation(','static const char* DisplayTargetSignalRefusal(','static const char* DisplayInheritedModeRefusal(','static NTSTATUS DisplayStaticRouteStatus(','static ULONG DisplayScalingForSource(','static NTSTATUS DisplayUpdateConnectorPath(','static NTSTATUS DisplayUpdateActiveRouteStatus(','NTSTATUS Bc250UpdateActiveVidPnPresentPath(')){
    $first=$source.IndexOf($signature)
    $last=$source.IndexOf("`n}",$first)+3
    if($first -lt 0 -or $last -lt $first){throw "Missing body: $signature"}
    $vidpn+=$source.Substring($first,$last-$first)+"`n"
}
[IO.File]::WriteAllText((Join-Path $Out 'inherited_vidpn_actual.inc'),$vidpn)
$negotiation=''
foreach($signature in @('static NTSTATUS OfferSourceMode(','static NTSTATUS OfferTargetMode(','static NTSTATUS SourceModeIsPinned(','static NTSTATUS TargetModeIsPinned(')){
    $first=$source.IndexOf($signature);$last=$source.IndexOf("`n}",$first)+3
    if($first -lt 0 -or $last -lt $first){throw "Missing body: $signature"}
    $negotiation+=$source.Substring($first,$last-$first)+"`n"
}
[IO.File]::WriteAllText((Join-Path $Out 'inherited_negotiation_actual.inc'),$negotiation)
$ddi=''
foreach($signature in @('static NTSTATUS DisplayStaticModeStatus(','static NTSTATUS DisplayAcquireStaticPath(','NTSTATUS Bc250IsSupportedVidPn(','NTSTATUS Bc250EnumVidPnCofuncModality(')){
    $first=$source.IndexOf($signature);$last=$source.IndexOf("`n}",$first)+3
    if($first -lt 0 -or $last -lt $first){throw "Missing body: $signature"}
    $ddi+=$source.Substring($first,$last-$first)+"`n"
}
[IO.File]::WriteAllText((Join-Path $Out 'inherited_ddi_actual.inc'),$ddi)
# The commit of the display path checks every input of the transaction first, in a helper of its own.
$commit=''
foreach($signature in @('static NTSTATUS DisplayPathValidateInputs(','static NTSTATUS DisplayPathCommitLocked(')){
    $first=$source.IndexOf($signature)
    $last=$source.IndexOf("`n}",$first)+3
    if($first -lt 0 -or $last -lt $first){throw "Missing body: $signature"}
    $commit+=$source.Substring($first,$last-$first)
}
# BD-195 mutation control: every path power transition answers power-only again, as before 0.7.216.65. The power-on
# over a detached link with a connected sink then never reaches the connector commit, and its case must fail.
if($OldPowerReturn){
    $anchor='if (poweredOff || !needs) {'
    if(([regex]::Matches($commit,[regex]::Escape($anchor))).Count -ne 1){throw 'BD-195 power mutation anchor changed'}
    $commit=$commit.Replace($anchor,'if (poweredOff || !needs || needs) {')
}
# The DDI entry itself: the commit cases enter at it (display_commit_cases.h and the inherited case files).
# Between the DDI entry and the route work is the commit of the display path, with the types of display_path.h.
foreach($signature in @('NTSTATUS DisplayPathCommit(','static NTSTATUS DisplayReadTopology(',
    'static NTSTATUS DisplayCheckCommitTarget(','static NTSTATUS DisplayCheckCommitTopology(','NTSTATUS Bc250CommitVidPn(')){
    $first=$source.IndexOf($signature)
    $last=$source.IndexOf("`n}",$first)+3
    if($first -lt 0 -or $last -lt $first){throw "Missing body: $signature"}
    $commit+="`n"+$source.Substring($first,$last-$first)
}
$commit=(Get-Content (Join-Path $repo 'driver\kmd\display_path.h') -Raw)+"`n"+$commit
# Mutation controls of the commit entry. Each one must fail a case of display_commit_cases.h: the display state
# that ignores a power-off, the display state that ignores the connector route, and the audio endpoint that is
# told about a failed transition.
$commitMutations=@{
    HealthIgnoresPowerOff=@('Device->ModeActive && (Paths->Flags & BC250_PATH_ACTIVE) != 0);','Device->ModeActive);')
    HealthIgnoresConnector=@('NT_SUCCESS(status) || ConnectorIsEnabled(Device) ||','NT_SUCCESS(status) ||')
    AudioOnFailure=@('if (NT_SUCCESS(status) && (Paths->Flags & BC250_PATH_POWER_ONLY) != 0)','if ((Paths->Flags & BC250_PATH_POWER_ONLY) != 0)')
    # The entry of the path commit: a call for a target that the board does not have, and a result with no owner
    # of the connector route.
    # The wire test of 2026-12-21 became the decode call on the lines below this one, so the anchor is the target
    # conjunct alone. Dropping it leaves the decode as the first conjunct of the same condition.
    PathAdmitsAnyTarget=@('if (!Bc250DisplayHasChild(Device->DisplayBackend, Device->DcnCaps, Paths[i].TargetId) ||','if (')
    OwnerAlwaysStatic=@("        Result->Owner = BC250_PATH_OWNER_CONNECTOR;",'')
}
if($CommitMutation){
    $pair=$commitMutations[$CommitMutation]
    if(([regex]::Matches($commit,[regex]::Escape($pair[0]))).Count -ne 1){throw "Commit mutation anchor changed: $CommitMutation"}
    $commit=$commit.Replace($pair[0],$pair[1])
}
[IO.File]::WriteAllText((Join-Path $Out 'inherited_vidpn_commit_actual.inc'),$commit)
$modeset=Get-Content (Join-Path $repo 'driver\kmd\modeset.c') -Raw
$first=$modeset.IndexOf('NTSTATUS ModesetPrepareInherited(')
$last=$modeset.IndexOf('static ULONG InheritedScalingDefault(',$first)
if($first -lt 0 -or $last -lt $first){throw 'inherited pipe admission not found'}
$inherited=$modeset.Substring($first,$last-$first)
foreach($signature in @('static ULONG InheritedScalingDefault(','NTSTATUS ModesetValidateInherited(','ULONG ModesetScalingSupport(','NTSTATUS ModesetCommitResult(','NTSTATUS ModesetCommit(')){
    $first=$modeset.IndexOf($signature)
    $last=$modeset.IndexOf("`n}",$first)+3
    if($first -lt 0 -or $last -lt $first){throw "Missing body: $signature"}
    $inherited+=$modeset.Substring($first,$last-$first)+"`n"
}
$connector=Get-Content (Join-Path $repo 'driver\kmd\connector.c') -Raw
foreach($signature in @('static BOOLEAN ConnectorNeedsInherited(','static NTSTATUS ConnectorStartInherited(','BOOLEAN ConnectorRefusalKeepsDisplay(')){
    $first=$connector.IndexOf($signature)
    $last=$connector.IndexOf("`n}",$first)+3
    if($first -lt 0 -or $last -lt $first){throw "Missing body: $signature"}
    $inherited+=$connector.Substring($first,$last-$first)+"`n"
}
# BD-169 mutation control: put 0.7.216.64's pixel-rate clause back. Every
# inherited timing above 300 MHz then takes the fixed inherited route, and
# the BD-169 cases must fail.
if($OldPixelRateFixed){
    $anchor='m->InheritedFixed = Device->Post.Width != Signal->ActiveSize.cx || Device->Post.Height != Signal->ActiveSize.cy;'
    if(!$inherited.Contains($anchor)){throw 'BD-169 mutation anchor missing'}
    $inherited=$inherited.Replace($anchor,$anchor.TrimEnd(';')+" ||`n        Signal->PixelRate > 300000000ull;")
}
[IO.File]::WriteAllText((Join-Path $Out 'inherited_actual.inc'),$inherited)
$wddm=Get-Content (Join-Path $repo 'driver\kmd\wddm.c') -Raw
$first=$wddm.IndexOf('static NTSTATUS Bc250WddmDescribeAllocation(')
# The function alone, to its closing brace: what follows it in wddm.c (an .inc of WDK-typed code since 0.7.192) is not
# this test's to compile.
$end=[regex]::Match($wddm.Substring($first),'\r?\n}\r?\n')
if($first -lt 0 -or !$end.Success){throw 'Bc250WddmDescribeAllocation not found in wddm.c'}
$last=$first+$end.Index+$end.Length
$describe=$wddm.Substring($first,$last-$first)
# The cross-adapter route that the function calls first (cross_adapter.h), to its closing brace, compiled before it.
$routeFirst=$wddm.IndexOf('static BOOLEAN WddmDescribeCrossAdapter(')
$routeEnd=if($routeFirst -ge 0){[regex]::Match($wddm.Substring($routeFirst),'\r?\n}\r?\n')}
if($routeFirst -lt 0 -or !$routeEnd.Success){throw 'WddmDescribeCrossAdapter not found in wddm.c'}
$describe=$wddm.Substring($routeFirst,$routeEnd.Index+$routeEnd.Length)+$describe
if($OldDescribe60){
    $anchor='pDescribeAllocation->RefreshRate = signal.VSyncFreq;'
    if (!$describe.Contains($anchor)) { throw 'Describe refresh mutation anchor missing' }
    $describe=$describe.Replace($anchor, 'pDescribeAllocation->RefreshRate.Numerator=60000; pDescribeAllocation->RefreshRate.Denominator=1000;')
}
# BD-247 mutation control: put back the IDENTITY that every primary stated before BD-247. The rotated path cases must fail.
if($OldDescribeIdentity){
    $anchor='(D3DDDI_ROTATION)Bc250RotationValue(Bc250RotationAngle((ULONG)device->Rotation, TRUE));'
    if (!$describe.Contains($anchor)) { throw 'Describe rotation mutation anchor missing' }
    $describe=$describe.Replace($anchor, 'D3DDDI_ROTATION_IDENTITY;')
}
if($OldDescribeSurfaceOnly){
    # The answer before cross-adapter tier 1: every allocation is described as the primary.
    $anchor='if (WddmDescribeCrossAdapter(hAdapter, object, pDescribeAllocation, &status)) return status;'
    if (!$describe.Contains($anchor)) { throw 'Describe cross-adapter mutation anchor missing' }
    $describe=$describe.Replace($anchor, '')
}
[IO.File]::WriteAllText((Join-Path $Out 'describe_timing_actual.inc'),$describe)
$test=Get-Content (Join-Path $PSScriptRoot 'display_timing_test.c') -Raw
$helper=Get-Content (Join-Path $repo 'driver\kmd\display_timing.h') -Raw
if($AssumePhaseHz){$helper=$helper.Replace('pixel=((ULONGLONG)Values[TimingPhase]*referenceHz+Values[TimingModulo]/2)/Values[TimingModulo];','pixel=Values[TimingPhase];')}
[IO.File]::WriteAllText((Join-Path $Out 'display_timing_under_test.h'),$helper)
[IO.File]::WriteAllText((Join-Path $Out 'test.c'),$test.Replace('#include "../display_timing.h"','#include "display_timing_under_test.h"'))
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c'
$libs=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
$cl=Join-Path $msvc.FullName 'bin\Hostx64\x64\cl.exe'
$flavour=@()
# The display IP row admits HDR10 as a witness state, which only the lab flavour takes. The wire decode
# and the 10 bpc commit have no admitted path without it, so that flavour has its own pass.
if($Lab){$flavour=@('/DAMDGPU_WDDM_LAB_FLAVOUR=1')}
& $cl /nologo /TC /W4 /WX /O2 /MT @flavour "/I$repo\driver\kmd" "/I$repo\driver\kmd\test" "/I$repo\third_party\linux-amdgpu" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/Fo$Out\" "/Fe$Out\timing_test.exe" "$Out\test.c" "$repo\driver\kmd\dcn_scale.c" "$repo\driver\shim\bc250_scaler_buffer.c" "$repo\driver\shim\bc250_scaler_filter.c" "$repo\driver\kmd\display_io.c" "$repo\driver\kmd\edid.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\timing_test.exe"
