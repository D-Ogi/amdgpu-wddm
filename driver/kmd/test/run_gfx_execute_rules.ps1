# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The admission rules of the GFX escape (gfx_execute_rules_test.c). GFX_EXECUTE_RULES, GfxExecuteAdmitCall and
# GfxExecuteAdmitWork come out of gfx.c as a copy, with the operation numbers, the CP step numbers and the stage
# table they read, so a negative control changes the copy and never the tree. GfxExecuteRules, which fills that view
# from the device, is not in the copy: a wrong field there does not fail this test.
#  -Mutation suspended-state      a suspended device refuses the state as well.
#  -Mutation stage-zero           stage 0 is a stage.
#  -Mutation cpstep-order         a CP step may skip the step before it.
#  -Mutation cpstep-bootstrap     a CP step is admitted inside the TLB bootstrap.
#  -Mutation pending-step         a whole run is admitted while a CP step is still pending.
#  -Mutation not-ready            a missing engine object is a bad parameter.
#  -Mutation plan-touched         a plan is admitted on hardware this instance has set up.
#  -Mutation run-failed           a run is admitted after a failed stage.
#  -Mutation run-done             a run is admitted for a stage that is already done.
#  -Mutation run-no-ih            stage 8 is admitted without the IH ring.
#  -Mutation fini-empty           a fini needs both a stage and the memory.
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
      [string]$Out="$Root\scratch\build\gfx-execute-rules",
      [ValidateSet('','suspended-state','stage-zero','cpstep-order','cpstep-bootstrap','pending-step','not-ready',
                   'plan-touched','run-failed','run-done','run-no-ih','fini-empty')][string]$Mutation='')
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $Out | Out-Null
$gfx=(Get-Content "$repo\driver\kmd\gfx.c" -Raw).Replace("`r`n","`n")

function Get-Part([string]$Text,[string]$Start,[string]$File){
    $at=$Text.IndexOf($Start)
    if($at -lt 0 -or $Text.IndexOf($Start,$at+1) -ge 0){throw "$File does not have exactly one: $Start"}
    $end=$Text.IndexOf("`n}",$at)
    return $Text.Substring($at,$Text.IndexOf("`n",$end+1)+1-$at)
}

# The numbers the rules read, out of the headers that define them.
$parts=@([regex]::Matches((Get-Content "$repo\driver\kmd\bc250kmd_escape.h" -Raw),'(?m)^#define BC250_GFX_OP_\w+ .*$').Value)
if($parts.Count -ne 4){throw "bc250kmd_escape.h: $($parts.Count) operation numbers, 4 expected"}
$steps=Get-Part ((Get-Content "$repo\driver\shim\include\bc250_gfx.h" -Raw).Replace("`r`n","`n")) 'enum bc250_cp_step {' 'bc250_gfx.h'
$parts+=$steps.TrimEnd("`n")+';'
# The stage table and its boundaries. The stage functions are not called here, so their names become NULL.
$table=Get-Part $gfx 'static const struct { const char* Name; BC250_GFX_STAGE_FUNCTION Run; } g_Stages[] = {' 'gfx.c'
$table=[regex]::Replace($table,'(\{ *"[^"]*", *)[A-Za-z_][A-Za-z0-9_]*( *\})','$1NULL$2')
if(([regex]::Matches($table,'NULL \}')).Count -ne 9){throw 'gfx.c: the stage table lost an entry'}
$parts+=[regex]::Match($gfx,'(?m)^typedef int \(\*BC250_GFX_STAGE_FUNCTION\).*$').Value
$parts+=$table.TrimEnd("`n")
foreach($d in @('BC250_GFX_STAGE_COUNT','BC250_GFX_STAGE_CP','BC250_GFX_STAGE_SDMA','BC250_GFX_STAGE_INTERRUPTS')){
    $line=[regex]::Match($gfx,"(?m)^#define $d .*$").Value
    if(-not $line){throw "gfx.c has no $d"}
    $parts+=$line
}
# The rules themselves.
$view=Get-Part $gfx 'typedef struct _GFX_EXECUTE_RULES {' 'gfx.c'
# The sweep must vary each field of the view: a flag (BOOLEAN) is in the list of the flags, a number has its own loop.
$sweep=Get-Part ((Get-Content "$PSScriptRoot\gfx_execute_rules_test.c" -Raw).Replace("`r`n","`n")) "static void Sweep(void)`n" 'gfx_execute_rules_test.c'
$fields=@([regex]::Matches($view,'(?m)^    (BOOLEAN|ULONG) (\w+);') | ForEach-Object {@{Flag=$_.Groups[1].Value -eq 'BOOLEAN';Name=$_.Groups[2].Value}})
# Each semicolon outside a comment must be one field: a second field on a line, or another form, stops the runner.
if($fields.Count -ne ([regex]::Matches([regex]::Replace($view,'//.*',''),';')).Count-1){throw 'gfx.c: a field of GFX_EXECUTE_RULES has a form that the runner does not read'}
$loops=@()
foreach($f in $fields){
    $loop=[regex]::Match($sweep,"\br\.$($f.Name) = (\w+);").Groups[1].Value
    $varies=if($f.Flag){$sweep -cmatch "&r\.$($f.Name)\b"}else{$loops -cnotcontains $loop -and $sweep.Contains("for ($loop = 0;")}
    if(-not $varies){throw "the sweep does not vary GFX_EXECUTE_RULES.$($f.Name)"}
    $loops+=$loop
}
$parts+=$view
$parts+=Get-Part $gfx 'static NTSTATUS GfxExecuteAdmitCall(' 'gfx.c'
$parts+=Get-Part $gfx 'static NTSTATUS GfxExecuteAdmitWork(' 'gfx.c'
$code=($parts -join "`n")+"`n"

# Each control: the live text, how often the copy has it, and what replaces it.
$control=@{
    'suspended-state'  =@('    if (R->PowerSuspended && R->Op != BC250_GFX_OP_STATE) return STATUS_INVALID_DEVICE_STATE;',1,
                          '    if (R->PowerSuspended) return STATUS_INVALID_DEVICE_STATE;')
    'stage-zero'       =@('    if (R->Op <= BC250_GFX_OP_RUN && (R->LastStage == 0 || R->LastStage > BC250_GFX_STAGE_COUNT))',1,
                          '    if (R->Op <= BC250_GFX_OP_RUN && (R->LastStage > BC250_GFX_STAGE_COUNT))')
    'cpstep-order'     =@('R->CpStep > BC250_CP_COMPUTE_TEST || R->CpStep != R->CpStepDone + 1 ||',1,
                          'R->CpStep > BC250_CP_COMPUTE_TEST ||')
    'cpstep-bootstrap' =@('        (R->TlbBootstrap || R->Op != BC250_GFX_OP_RUN ||',1,
                          '        (R->Op != BC250_GFX_OP_RUN ||')
    'pending-step'     =@('    if (!R->CpStep && R->Op == BC250_GFX_OP_RUN &&',1,
                          '    if (R->CpStep && R->Op == BC250_GFX_OP_RUN &&')
    'not-ready'        =@('    if (!R->GfxPresent || !R->GpuMemPresent) return STATUS_DEVICE_NOT_READY;',1,
                          '    if (!R->GfxPresent || !R->GpuMemPresent) return STATUS_INVALID_PARAMETER;')
    'plan-touched'     =@('        return (R->StagesDone != 0 || R->SetUp) ? STATUS_INVALID_DEVICE_STATE : STATUS_SUCCESS;',1,
                          '        return (R->StagesDone != 0) ? STATUS_INVALID_DEVICE_STATE : STATUS_SUCCESS;')
    'run-failed'       =@('        return (!R->GartEnabled || !R->PspLoaded || R->Failed ||',1,
                          '        return (!R->GartEnabled || !R->PspLoaded ||')
    'run-done'         =@('                (!R->CpStep && R->LastStage <= R->StagesDone) ||',1,
                          '                (!R->CpStep && R->LastStage < R->StagesDone) ||')
    'run-no-ih'        =@('                (R->LastStage >= BC250_GFX_STAGE_INTERRUPTS && !R->IhActive))',1,
                          '                (R->LastStage > BC250_GFX_STAGE_INTERRUPTS && !R->IhActive))')
    'fini-empty'       =@('        return (R->StagesDone == 0 && !R->SetUp) ? STATUS_INVALID_DEVICE_STATE : STATUS_SUCCESS;',1,
                          '        return (R->StagesDone == 0 || !R->SetUp) ? STATUS_INVALID_DEVICE_STATE : STATUS_SUCCESS;')
}
if($Mutation){
    $live,$count,$broken=$control[$Mutation]
    if(([regex]::Matches($code,[regex]::Escape($live))).Count -ne $count){throw "negative control ${Mutation}: its line moved"}
    $code=$code.Replace($live,$broken)
}
[IO.File]::WriteAllText((Join-Path $Out 'gfx-execute-rules.inc'),$code)

$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c';$libs=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
$include=@($Out,"$($msvc.FullName)\include","$sdk\Include\10.0.26100.0\ucrt","$sdk\Include\10.0.26100.0\um","$sdk\Include\10.0.26100.0\shared") | ForEach-Object {"/I$_"}
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /O2 /MT @include "/Fo$Out\" "/Fe$Out\gfx_execute_rules_test.exe" "$PSScriptRoot\gfx_execute_rules_test.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'gfx execute rules host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\gfx_execute_rules_test.exe"
