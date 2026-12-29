# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param([Parameter(Mandatory)][string]$Out,[Parameter(Mandatory)][string]$Kits,
      [switch]$OmitGeneration,[switch]$OmitOpenCleanup,[switch]$OmitColdRecovery,[switch]$OmitPrepareCleanup,
      [switch]$OmitFirstFailure,[switch]$NestedHdmiStop,[switch]$OmitDiagnosticReplay,[switch]$WriteRequestedValue,[switch]$WrongRecoveryTarget,[switch]$OmitSurfaceAdopt,[switch]$OmitDetachedMode,[switch]$DropOptcTerm,[switch]$OmitRateLimit,[switch]$OmitDtoCheck,[switch]$OmitInheritedTarget,[switch]$KeepResumeSuspended,[switch]$KeepDisableGeneration,[switch]$GateDpStreamBlank,[switch]$GateTxDisable,
      [switch]$AdoptWithoutVrr,[switch]$AdoptWithoutSound,[switch]$OfferWithoutFallback,[switch]$OfferWithoutEnd,[switch]$AuxOpenLeave,[switch]$OfferRetainsFailure,
      [ValidateSet('','IgnoresStart','IndexUncompacted','PitchScaled','InheritedInCurrent')][string]$PlanClassMutation='',
      [switch]$ExpectFailure,[switch]$LabOnly,
      [ValidatePattern('^([0-9]+[.][0-9]+[.][0-9]+)?$')][string]$MsvcToolsVersion='')
$ErrorActionPreference='Stop'
$repo=(Resolve-Path "$PSScriptRoot/../../..").Path
New-Item -ItemType Directory -Force $Out | Out-Null
$oldTemp,$oldTmp=$env:TEMP,$env:TMP
try {
    $env:TEMP=$Out;$env:TMP=$Out
    $extract=@('-B',"$PSScriptRoot/extract_connector_link.py",'--out',$Out)
    if($OmitGeneration){$extract+='--omit-generation'}
    if($OmitOpenCleanup){$extract+='--omit-open-cleanup'}
    if($OmitColdRecovery){$extract+='--omit-cold-recovery'}
    if($OmitPrepareCleanup){$extract+='--omit-prepare-cleanup'}
    if($OmitFirstFailure){$extract+='--omit-first-failure'}
    if($NestedHdmiStop){$extract+='--nested-hdmi-stop'}
    if($OmitDiagnosticReplay){$extract+='--omit-diagnostic-replay'}
    if($WriteRequestedValue){$extract+='--write-requested-value'}
    if($WrongRecoveryTarget){$extract+='--wrong-recovery-target'}
    if($OmitSurfaceAdopt){$extract+='--omit-surface-adopt'}
    if($KeepResumeSuspended){$extract+='--keep-resume-suspended'}
    if($OmitDetachedMode){$extract+='--omit-detached-mode'}
    if($DropOptcTerm){$extract+='--drop-optc-term'}
    if($OmitRateLimit){$extract+='--omit-rate-limit'}
    if($OmitDtoCheck){$extract+='--omit-dto-check'}
    if($OmitInheritedTarget){$extract+='--omit-inherited-target'}
    if($KeepDisableGeneration){$extract+='--keep-disable-generation'}
    if($GateDpStreamBlank){$extract+='--gate-dp-stream-blank'}
    if($GateTxDisable){$extract+='--gate-tx-disable'}
    # BD-407: one mutation of the plan classes of a target (extract_connector_link.py names each).
    $classFlags=@{IgnoresStart='--class-ignores-start';IndexUncompacted='--class-index-uncompacted'
        PitchScaled='--class-pitch-scaled';InheritedInCurrent='--inherited-class-in-current'}
    if($PlanClassMutation){$extract+=$classFlags[$PlanClassMutation]}
    if($AdoptWithoutVrr){$extract+='--adopt-without-vrr'}
    if($AdoptWithoutSound){$extract+='--adopt-without-sound'}
    if($OfferWithoutFallback){$extract+='--offer-without-fallback'}
    if($OfferWithoutEnd){$extract+='--offer-without-end'}
    if($AuxOpenLeave){$extract+='--aux-open-leave'}
    if($OfferRetainsFailure){$extract+='--offer-retains-failure'}
    & python @extract
    if($LASTEXITCODE){throw 'Connector transaction extraction failed'}
    $vs=& "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe" -latest -products * -property installationPath
    if($MsvcToolsVersion){
        $msvc=Get-Item -LiteralPath "$vs/VC/Tools/MSVC/$MsvcToolsVersion"
    }else{
        $msvc=Get-ChildItem "$vs/VC/Tools/MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
    }
    $cl="$($msvc.FullName)/bin/Hostx64/x64/cl.exe"
    $sdk="$Kits/microsoft.windows.sdk.cpp/c/Include/10.0.26100.0"
    $lib="$Kits/microsoft.windows.sdk.cpp.x64/c"
    $extra=@()
    if($LabOnly -or $AdoptWithoutVrr){$extra+='/DAMDGPU_WDDM_LAB_FLAVOUR'}
    & $cl @extra /nologo /TC /W4 /WX /O2 /MT "/I$($msvc.FullName)/include" "/I$sdk/ucrt" "/I$repo/third_party/linux-amdgpu" "/I$Out" `
        "/Fo$Out/" "/Fe$Out/connector_link_test.exe" "$PSScriptRoot/connector_link_test.c" "$repo/driver/kmd/edid.c" "$PSScriptRoot/connector_dp_rules.c" "$repo/driver/shim/bc250_dp_cec.c" /link `
        "/LIBPATH:$($msvc.FullName)/lib/x64" "/LIBPATH:$lib/ucrt/x64" "/LIBPATH:$lib/um/x64"
    if($LASTEXITCODE){throw 'Connector transaction host build failed'}
    $result=& "$Out/connector_link_test.exe" 2>&1
    $code=$LASTEXITCODE
    $result | Set-Content -Encoding UTF8 "$Out/result.log"
    $result | Write-Output
    if($ExpectFailure) {
        if((!$OmitGeneration -and !$OmitOpenCleanup -and !$OmitColdRecovery -and !$OmitPrepareCleanup -and !$OmitFirstFailure -and !$NestedHdmiStop -and !$OmitDiagnosticReplay -and !$WriteRequestedValue -and !$WrongRecoveryTarget -and !$OmitSurfaceAdopt -and !$OmitDetachedMode -and !$DropOptcTerm -and !$OmitRateLimit -and !$OmitDtoCheck -and !$OmitInheritedTarget -and !$KeepResumeSuspended -and !$KeepDisableGeneration -and !$GateDpStreamBlank -and !$GateTxDisable -and !$AdoptWithoutVrr -and !$AdoptWithoutSound -and !$OfferWithoutFallback -and !$OfferWithoutEnd -and !$AuxOpenLeave -and !$OfferRetainsFailure -and !$PlanClassMutation) -or $code -ne 1 -or !($result -match '^FAIL line ')){throw 'Negative control did not execute an assertion failure'}
        Write-Output 'Connector transaction negative control: expected assertion failure'
    } elseif($code){throw 'Connector transaction assertions failed'}
    if(!$ExpectFailure -and !$LabOnly) {
        New-Item -ItemType Directory -Force "$Out/lab" | Out-Null
        & $cl /nologo /TC /W4 /WX /O2 /MT /DAMDGPU_WDDM_LAB_FLAVOUR "/I$($msvc.FullName)/include" "/I$sdk/ucrt" "/I$repo/third_party/linux-amdgpu" "/I$Out" `
            "/Fo$Out/lab/" "/Fe$Out/connector_link_test_lab.exe" "$PSScriptRoot/connector_link_test.c" "$repo/driver/kmd/edid.c" "$PSScriptRoot/connector_dp_rules.c" "$repo/driver/shim/bc250_dp_cec.c" /link `
            "/LIBPATH:$($msvc.FullName)/lib/x64" "/LIBPATH:$lib/ucrt/x64" "/LIBPATH:$lib/um/x64"
        if($LASTEXITCODE){throw 'Connector transaction lab host build failed'}
        $labResult=& "$Out/connector_link_test_lab.exe" 2>&1
        $labCode=$LASTEXITCODE
        $labResult | Write-Output
        if($labCode){throw 'Connector transaction lab assertions failed'}
    }
} finally {$env:TEMP=$oldTemp;$env:TMP=$oldTmp}
