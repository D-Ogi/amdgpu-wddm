# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param([string]$Root=$env:BC250_ROOT,[Parameter(Mandatory=$true)][string]$Out)
# The commit of the display path on the connector route, through Bc250CommitVidPn, with the actual text of
# display.c. The current text must pass. Each mutation of the commit branch of ConnectorVidPn must fail by a
# CHECK of connector_commit_test.c.
$ErrorActionPreference='Stop'
if (!$Root) { throw 'Specify -Root' }
$repo=(Resolve-Path "$PSScriptRoot/../../..").Path
New-Item -ItemType Directory -Force $Out | Out-Null
$source=Get-Content "$repo/driver/kmd/display.c" -Raw
$code=''
$names=@('ScalingFromPath','ScalingPinned','DisplaySourcePlanned','SourceModeIsPinned','TargetModeIsPinned',
    'DisplayRecordRotation','ConnectorSignal','ConnectorPathValid','ConnectorTargetPlanned','ConnectorSourceMatches','ConnectorSignalMatches',
    'ConnectorFindTiming','DisplayReadTopology','ConnectorCommitDetach','ConnectorVidPn','DisplayRetainCommitPower',
    'DisplayStaticRouteStatus','DisplayScalingForSource','DisplayStaticModeStatus','DisplayAcquireStaticPath','DisplayPathCommitLocked','DisplayPathValidateInputs','DisplayPathCommit',
    'DisplayCheckCommitTarget','DisplayCheckCommitTopology','Bc250CommitVidPn')
foreach($name in $names) {
    $found=[regex]::Matches($source,'(?m)^(static [^\r\n]*\b|NTSTATUS )'+$name+'\(')
    if ($found.Count -ne 1) { throw "Actual function ${name}: $($found.Count) definitions" }
    $end=$source.IndexOf("`n}",$found[0].Index)
    if ($end -lt 0) { throw "Missing body end $name" }
    $code+=$source.Substring($found[0].Index,$end+3-$found[0].Index)+"`n"
}
$vs=& "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe" -latest -products * -property installationPath
$msvc=(Get-ChildItem "$vs/VC/Tools/MSVC" -Directory | Sort-Object Name | Select-Object -Last 1).FullName
$sdk="$Root/toolchain/nuget/microsoft.windows.sdk.cpp/c"
$libs="$Root/toolchain/nuget/microsoft.windows.sdk.cpp.x64/c"
$env:TEMP="$Root/scratch/tmp"; $env:TMP=$env:TEMP
# Each mutation: a name, the text of today, and the text that replaces it. The text of today must be there one time.
$mutations=@(
    @('unpinned-source-refused','if (!sourcePinned) {
            if (Result) {
                Result->Outcome = BC250_PATH_UNCHANGED;
                Result->Picture = Device->ModeActive ? BC250_PATH_PICTURE_KEPT : BC250_PATH_PICTURE_OFF;
            }
            status = STATUS_SUCCESS; goto done;
        }','if (!sourcePinned) goto unsupported;'),
    @('unpinned-target-committed','        if (!targetPinned) goto unsupported;',''),
    @('no-timing-admitted','    if (!timing) goto unsupported;',''),
    @('detach-without-link','return ConnectorLinkCommitResult(Device, Snapshot, NULL, 0, 0, D3DKMDT_VPPS_IDENTITY, PathFlags, Result);','(void)PathFlags; (void)Result; return STATUS_SUCCESS;'),
    @('generation-keeps-mode','        if (Commit) Device->ModeActive = FALSE;',''),
    @('format-not-committed','Device->CommittedSourceFormat = (ULONG)source.Format.Graphics.PixelFormat;',''),
    @('link-failure-commits','        if (!NT_SUCCESS(status)) goto done;
        Device->CommittedSourceFormat','        Device->CommittedSourceFormat'),
    # BD-407: the commit takes the plan classes of the start and not those of the target timing.
    @('target-classes-ignored','Bc250SourceTargetClasses(DisplaySourcePlanned(Device), Snapshot->Sink.TargetPlans[Index])','((void)Snapshot, (void)Index, DisplaySourcePlanned(Device))'),
    @('vidpn-interface-v2','DxgkCbQueryVidPnInterface(Handle, DXGK_VIDPN_INTERFACE_VERSION_V1, &vidpn)','DxgkCbQueryVidPnInterface(Handle, 2, &vidpn)'),
    @('generation-not-incomplete',"Result->Outcome == BC250_PATH_PLANE_PLAN)`n                Result->Outcome = BC250_PATH_INCOMPLETE;","Result->Outcome == BC250_PATH_PLANE_PLAN)`n                Result->Outcome = BC250_PATH_TIMING;")
)
$variants=[ordered]@{current=$code}
foreach($m in $mutations) {
    $old=$m[1].Replace("`r`n","`n");$text=$code.Replace("`r`n","`n")
    if (($text.Split(@($old),[StringSplitOptions]::None)).Count -ne 2) { throw "Mutation anchor not unique: $($m[0])" }
    $variants[$m[0]]=$text.Replace($old,$m[2].Replace("`r`n","`n"))
}
foreach($name in $variants.Keys) {
    $dir=Join-Path $Out $name
    New-Item -ItemType Directory -Force $dir | Out-Null
    [IO.File]::WriteAllText("$dir/connector_commit_actual.inc",$variants[$name])
    Copy-Item "$PSScriptRoot/connector_commit_test.c" "$dir/test.c"
    & "$msvc/bin/Hostx64/x64/cl.exe" /nologo /TC /W4 /WX /O2 /MT "/I$repo/driver/kmd" "/I$msvc/include" "/I$sdk/Include/10.0.26100.0/ucrt" "/Fo$dir/" "/Fe$dir/test.exe" "$dir/test.c" "$repo/driver/kmd/dcn_translate.c" /link "/LIBPATH:$msvc/lib/x64" "/LIBPATH:$libs/ucrt/x64" "/LIBPATH:$libs/um/x64"
    if ($LASTEXITCODE -ne 0) { throw "$name compile failed" }
    $result=& "$dir/test.exe" 2>&1
    $exit=$LASTEXITCODE
    $result | Set-Content "$dir/result.txt"
    if ($name -eq 'current') { $result | Write-Output } else { "${name}: exit $exit, $(@($result -match 'FAIL CHECK').Count) failed checks" | Write-Output }
    if ($name -eq 'current' -and $exit -ne 0) { throw 'Actual commit route failed' }
    if ($name -ne 'current' -and ($exit -ne 1 -or !($result -match 'FAIL CHECK'))) { throw "Mutation $name did not fail by CHECK" }
}
exit 0
