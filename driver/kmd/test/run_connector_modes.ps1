# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param([string]$Root=$env:BC250_ROOT,[Parameter(Mandatory=$true)][string]$Out)
$ErrorActionPreference='Stop'
if (!$Root) { throw 'Specify -Root' }
$repo=(Resolve-Path "$PSScriptRoot/../../..").Path
New-Item -ItemType Directory -Force $Out | Out-Null
$display=Get-Content "$repo/driver/kmd/display.c" -Raw
$wddm=Get-Content "$repo/driver/kmd/wddm.c" -Raw
$code=''
$wddmNames=@('Bc250UpdateMonitorLinkInfo','Bc250SetTargetGamma','Bc250SetTargetAdjustedColorimetry2')
foreach($name in @('Bc250UpdateMonitorLinkInfo','Bc250SetTargetGamma','Bc250SetTargetAdjustedColorimetry2','ScalingPinned','ConnectorSignal','ConnectorPathValid','DisplaySourcePlanned','ConnectorTargetPlanned','ConnectorSourceMatches','ConnectorSignalMatches','ConnectorFindTiming','ConnectorSizePlanned','ConnectorOfferSources','ConnectorOfferTargets','ConnectorPivotModes')) {
    $source=if ($wddmNames -contains $name) { $wddm } else { $display }
    $match=[regex]::Match($source,'(?m)^static [^\r\n]*\b'+$name+'\(')
    if (!$match.Success) { throw "Missing actual helper $name" }
    $end=$source.IndexOf("`n}",$match.Index)
    if ($end -lt 0) { throw "Missing body end $name" }
    $code+=$source.Substring($match.Index,$end+3-$match.Index)+"`n"
}
$vs=& "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe" -latest -products * -property installationPath
$msvc=(Get-ChildItem "$vs/VC/Tools/MSVC" -Directory | Sort-Object Name | Select-Object -Last 1).FullName
$sdk="$Root/toolchain/nuget/microsoft.windows.sdk.cpp/c"
$libs="$Root/toolchain/nuget/microsoft.windows.sdk.cpp.x64/c"
$env:TEMP="$Root/scratch/tmp"; $env:TMP=$env:TEMP
$variants=@{current=$code}
$anchor='Signal->PixelRate == actual.PixelRate && '
if (($code.Split(@($anchor),[StringSplitOptions]::None)).Count -ne 2) { throw 'Mutation anchor not unique' }
$variants['wrong-clock']=$code.Replace($anchor,'')
# BD-407 mutation control: the source format check reads the OfferComposedSourceModes switch alone, as it did
# before the plane format rule. A start that did not decode the firmware's format then admits A8B8G8R8.
$formatAnchor='Bc250SourceModeAdmitted(ConnectorTargetPlanned(Device, Snapshot, Index), Source->Format.Graphics.PixelFormat)'
if (($code.Split(@($formatAnchor),[StringSplitOptions]::None)).Count -ne 2) { throw 'Format mutation anchor not unique' }
$variants['format-by-switch']=$code.Replace($formatAnchor,'Bc250SourceModeAdmitted(Device->ComposedSourceModes, Source->Format.Graphics.PixelFormat)')
# BD-407 mutation controls of the plan classes of a target. Each is the text of today and the text that
# replaces it; the text of today must be there one time.
#   target-classes-ignored: each reader takes the classes of the start, so a target with no plan of a class
#     has the source modes of that class.
#   offer-first-target-only: a source size gets the classes of its first target and not of each of its targets.
#   offer-classes-any-refresh: a pinned target mode does not select the targets of an offer of source modes.
$classMutations=@(
    @('target-classes-ignored','Bc250SourceTargetClasses(DisplaySourcePlanned(Device), Snapshot->Sink.TargetPlans[Index])','((void)Snapshot, (void)Index, DisplaySourcePlanned(Device))'),
    @('offer-first-target-only','        classes |= ConnectorTargetPlanned(Device, Snapshot, n);','        if (*First == n) classes |= ConnectorTargetPlanned(Device, Snapshot, n);'),
    @('offer-classes-any-refresh','        if (PinnedTarget && !ConnectorSignalMatches(PinnedTarget, t)) continue;
        if (*First','        (void)PinnedTarget;
        if (*First'),
    # A rate in the target modes of an adapter without virtual modes, as an earlier driver wrote it at WDDM 2.9 when
    # variable refresh was open: dxgkrnl refuses such a mode (0xC01E030A).
    @('minimum-rate-written','        mode->WireFormatAndPreference.Value = 0;','        mode->WireFormatAndPreference.Value = 0;
        if (Device->WddmLevel >= BC250_WDDM_LEVEL_2_9 && Bc250DcnCapsVrr(Device->DcnCaps)) {
            BC250_VRR_RANGE range;
            if (Bc250VrrComputeRange(&Snapshot->Sink, &Snapshot->Sink.Targets[i], BC250_VRR_OPTC2_MAX_VTOTAL, &range)) {
                mode->MinimumVSyncFreq.Numerator = range.MinRefreshUhz; mode->MinimumVSyncFreq.Denominator = 1000000u;
            } else mode->MinimumVSyncFreq.Numerator = mode->MinimumVSyncFreq.Denominator = 0u;
        }'),
    # Variable refresh announced below WDDM 2.9, and for a monitor that has none. HDR10 asked with the wrong converter rule.
    @('link-refresh-each-level','                    device->WddmLevel >= BC250_WDDM_LEVEL_2_9 &&
',''),
    @('link-refresh-each-monitor','Bc250SinkSupportsVrr(&snap->Sink, NULL, NULL, NULL)','1'),
    @('link-converter-rule','Bc250DcnCapsPcon(dcnCaps) ? 1 : 0','Bc250DcnCapsPcon(dcnCaps) ? 0 : 1'),
    # Multi-target policy negative controls: target-0 snapshot bleed on target 1, colorimetry clobbering slot 0,
    # and gamma accepting an out-of-range target ID.
    @('link-target-bleed','    if (slot != 0) return STATUS_SUCCESS;','    (void)slot;'),
    @('colorimetry-slot-zero','    device->TargetColor[slot].AdjustedColorimetry = pArgs->AdjustedColorimetry;
    device->TargetColor[slot].SdrWhiteLevel = pArgs->SdrWhiteLevel;','    (void)slot;
    device->TargetColor[0].AdjustedColorimetry = pArgs->AdjustedColorimetry;
    device->TargetColor[0].SdrWhiteLevel = pArgs->SdrWhiteLevel;'),
    @('gamma-accept-bad-target','    if (Bc250DisplayChildIndex(device->DisplayBackend, device->DcnCaps, pArgs->TargetId) < 0)
        return STATUS_INVALID_PARAMETER;','    (void)Bc250DisplayChildIndex(device->DisplayBackend, device->DcnCaps, pArgs->TargetId);')
)
foreach($m in $classMutations) {
    $old=$m[1].Replace("`r`n","`n");$text=$code.Replace("`r`n","`n")
    if (($text.Split(@($old),[StringSplitOptions]::None)).Count -ne 2) { throw "Mutation anchor not unique: $($m[0])" }
    $variants[$m[0]]=$text.Replace($old,$m[2].Replace("`r`n","`n"))
}
$variants['current-lab']=$code
# Variable refresh is open in the lab flavour only (dcn_caps.h), so its controls and a run without a change build that one.
$lab=@('current-lab','minimum-rate-written','link-refresh-each-level','link-refresh-each-monitor','link-converter-rule','link-target-bleed')
foreach($name in @('current','wrong-clock','format-by-switch','target-classes-ignored','offer-first-target-only','offer-classes-any-refresh','colorimetry-slot-zero','gamma-accept-bad-target')+$lab) {
    $dir=Join-Path $Out $name
    New-Item -ItemType Directory -Force $dir | Out-Null
    [IO.File]::WriteAllText("$dir/connector_modes_actual.inc",$variants[$name])
    Copy-Item "$PSScriptRoot/connector_modes_test.c" "$dir/test.c"
    $flavour=@(if ($lab -contains $name) { '/DAMDGPU_WDDM_LAB_FLAVOUR' })
    & "$msvc/bin/Hostx64/x64/cl.exe" /nologo /TC /W4 /WX /O2 /MT @flavour "/I$repo/driver/kmd" "/I$msvc/include" "/I$sdk/Include/10.0.26100.0/ucrt" "/Fo$dir/" "/Fe$dir/test.exe" "$dir/test.c" "$repo/driver/kmd/dcn_translate.c" /link "/LIBPATH:$msvc/lib/x64" "/LIBPATH:$libs/ucrt/x64" "/LIBPATH:$libs/um/x64"
    if ($LASTEXITCODE -ne 0) { throw "$name compile failed" }
    $result=& "$dir/test.exe" 2>&1
    $exit=$LASTEXITCODE
    $result | Set-Content "$dir/result.txt"
    $result | Write-Output
    $unchanged=$name -like 'current*'
    if ($unchanged -and $exit -ne 0) { throw 'Actual helper failed' }
    if (!$unchanged -and ($exit -ne 1 -or !($result -match 'FAIL CHECK'))) { throw 'Mutation did not fail by CHECK' }
}
exit 0
