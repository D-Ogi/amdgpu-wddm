# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param([Parameter(Mandatory)][string]$Root,[Parameter(Mandatory)][string]$Out,[string]$Kits='')
$ErrorActionPreference='Stop'
if(!$Kits){$Kits=Join-Path $Root 'toolchain/nuget'}
$repo=(Resolve-Path "$PSScriptRoot/../../..").Path
$sdk=Join-Path $Kits 'microsoft.windows.sdk.cpp/c'
$libs=Join-Path $Kits 'microsoft.windows.sdk.cpp.x64/c'
$vs=& "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs/VC/Tools/MSVC" -Directory | Sort-Object Name -Descending | Select-Object -First 1
$cl="$($msvc.FullName)/bin/Hostx64/x64/cl.exe"
$oldPath,$oldInclude,$oldLib=$env:PATH,$env:INCLUDE,$env:LIB
try {
    $env:PATH="$(Split-Path $cl);$oldPath";$env:INCLUDE='';$env:LIB=''
    New-Item -ItemType Directory -Force $Out | Out-Null
    $body=Get-Content "$repo/driver/kmd/dpaudio.c" -Raw
    $begin=[regex]::Match($body,'(?s)static BOOLEAN BeginStartLocked.*?\r?\n}').Value
    $debt=[regex]::Match($body,'(?s)audio->Written = run->Wrote != 0;.*?audio->TmdsMode=tmds;').Value
    $quiesced=[regex]::Match($body,'(?s)BOOLEAN DpAudioQuiesced.*?\r?\n}').Value
    if(!$begin -or !$debt -or ![regex]::IsMatch($body,'KeAcquireSpinLock\(&audio->Lock, &irql\);\s*if\(!BeginStartLocked')) {
        throw 'Actual leaf-lock admission not found'
    }
    $hdmi=Get-Content "$repo/driver/kmd/hdmi_link.c" -Raw
    $finish=[regex]::Match($hdmi,'(?s)static BOOLEAN FinishTakeover.*?\r?\n}').Value
    if(!$finish){throw 'Actual HDMI writer completion not found'}
    # Compile what runs between the entry assertion and the first eligibility check.
    $entry=[regex]::Match($hdmi,'(?s)void HdmiLinkStartAudio\([^{]*\{(?:[^{}]|\{0\})*?NT_ASSERT\(KeGetCurrentIrql\(\)==PASSIVE_LEVEL\);(?<code>[^{}]*?)\s*if \(KeGetCurrentIrql\(\)!=PASSIVE_LEVEL')
    if(!$entry.Success){throw 'Actual HDMI start entry not found'}
    $pending=[regex]::Match($body,'(?s)void DpAudioSetModeSetPending.*?\r?\n}').Value
    $awaits=[regex]::Match($body,'(?s)BOOLEAN DpAudioAwaitsModeSet.*?\r?\n}').Value
    $ioClose=[regex]::Match($body,'(?s)static void IoClose\([^)]*\)\r?\n\{.*?\r?\n\}').Value
    $admitSlot=[regex]::Match($body,'(?s)static BOOLEAN DpAudioContainerAdmitSlot\([^)]*\)\r?\n\{.*?\r?\n\}').Value
    $containerId=[regex]::Match($body,'(?s)void DpAudioContainerId\([^)]*\)\r?\n\{.*?\r?\n\}').Value
    if(!$pending -or !$quiesced -or !$awaits){throw 'Actual quiescence or mode set query not found'}
    if(!$ioClose -or !$admitSlot -or !$containerId){throw 'Actual container ID gating or IoClose not found'}
    $text=$begin+"`nstatic void RecordDebtActual(BC250_DPAUDIO* audio,const TEST_RUN* run,BOOLEAN tmds){`n"+$debt+"`n}`n"+$quiesced+"`n"+$pending+"`n"+$awaits+"`n"+$ioClose+"`n"+$admitSlot+"`n"+$containerId+"`n"+$finish+"`n"
    $text+="static void EnterHdmiStart(BC250_DEVICE *Device){(void)Device;"+$entry.Groups['code'].Value+"`n}`n"
    [IO.File]::WriteAllText((Join-Path $Out 'dpaudio_debt_actual.inc'),$text)
    $kmd="$repo/driver/kmd"
    & $cl /nologo /TC /W4 /WX /O2 /MT /c "/I$kmd" "/I$repo/third_party/linux-amdgpu" "/I$($msvc.FullName)/include" `
        "/I$sdk/Include/10.0.26100.0/ucrt" "/Fo$Out/" "$kmd/dpaudio_seq.c" "$kmd/edid.c" "$kmd/display_io.c" "$repo/driver/shim/bc250_hdmi_audio.c"
    if($LASTEXITCODE){throw 'Audio sequence build failed'}
    $seq=@("$Out/dpaudio_seq.obj","$Out/edid.obj","$Out/display_io.obj","$Out/bc250_hdmi_audio.obj")
    & $cl /nologo /TC /W4 /WX /O2 /MT "/I$Out" "/I$repo/driver/kmd" "/I$($msvc.FullName)/include" `
        "/I$sdk/Include/10.0.26100.0/ucrt" "/Fo$Out/" "/Fe$Out/dpaudio_debt_test.exe" "$PSScriptRoot/dpaudio_debt_test.c" `
        /link @seq "/LIBPATH:$($msvc.FullName)/lib/x64" "/LIBPATH:$libs/ucrt/x64" "/LIBPATH:$libs/um/x64"
    if($LASTEXITCODE){throw 'Audio debt build failed'}
    & "$Out/dpaudio_debt_test.exe"
    if($LASTEXITCODE){throw 'Audio debt tests failed'}
    $mutations=@(
        @('admission','if(audio->Written || audio->StreamWritten)return FALSE;',''),
        @('stream-debt','audio->StreamWritten = run->StreamWrote != 0;','audio->StreamWritten = FALSE;'),
        @('prior-marker','DpAudioSetModeSetPending(Device,FALSE);',''),
        @('mode-set-any-state','untried=audio->ModeSetPending;','untried=TRUE;'),
        @('prior-start','untried=audio->ModeSetPending;','untried=audio->State==BC250_DPAUDIO_STATE_IDLE;'),
        @('repeat-offer','audio->ModeSetPending=FALSE;',''),
        @('ignore-debt','Pending && !audio->Written && !audio->StreamWritten','Pending'),
        @('container-slot-gate','if (!DpAudioContainerAdmitSlot(slot)) {','if (!DpAudioContainerAdmitSlot(slot) && slot == -999) {'),
        @('container-slot-nonneg','return Slot == 0;','return Slot >= 0;'),
        @('container-uid-hardcoded','Bc250DisplayChildIndex(Device->DisplayBackend, Device->DcnCaps, ChildUid)','Bc250DisplayChildIndex(Device->DisplayBackend, Device->DcnCaps, BC250_DISPLAY_FIRST_UID)')
    )
    try {
        foreach($mutation in $mutations) {
            if(!$text.Contains($mutation[1])){throw 'Mutation target missing'}
            [IO.File]::WriteAllText((Join-Path $Out 'dpaudio_debt_actual.inc'),$text.Replace($mutation[1],$mutation[2]))
            & $cl /nologo /TC /W4 /WX /O2 /MT "/I$Out" "/I$repo/driver/kmd" "/I$($msvc.FullName)/include" `
                "/I$sdk/Include/10.0.26100.0/ucrt" "/Fo$Out/" "/Fe$Out/mutant-$($mutation[0]).exe" "$PSScriptRoot/dpaudio_debt_test.c" `
                /link @seq "/LIBPATH:$($msvc.FullName)/lib/x64" "/LIBPATH:$libs/ucrt/x64" "/LIBPATH:$libs/um/x64"
            if($LASTEXITCODE){throw 'Audio debt mutant did not compile'}
            & "$Out/mutant-$($mutation[0]).exe" > "$Out/mutant-$($mutation[0]).txt"
            if($LASTEXITCODE -ne 1){throw 'Audio debt mutant was not rejected'}
            Write-Output "Audio debt $($mutation[0]) mutant rejected"
        }
    } finally {[IO.File]::WriteAllText((Join-Path $Out 'dpaudio_debt_actual.inc'),$text)}
} finally {$env:PATH=$oldPath;$env:INCLUDE=$oldInclude;$env:LIB=$oldLib}
exit 0
