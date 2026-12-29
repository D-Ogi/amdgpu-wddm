# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = '',
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [switch]$Mutations
)
# Host mocked-MMIO simulation test & mutation runner for Phoenix DCN 3.1.4
# Pipe 1 / OTG 1 dual-display bring-up, rollback, teardown, and CP_IRQ safety.
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP = Join-Path $Root 'scratch\tmp'
$env:TMP = $env:TEMP
$env:INCLUDE = ''
$env:LIB = ''

$cleanup = $false
if (-not $Out) {
    $Out = Join-Path $env:TEMP ("phx-dual-" + [guid]::NewGuid().ToString('N').Substring(0, 8))
    $cleanup = $true
}
New-Item -ItemType Directory -Force $Out, $env:TEMP | Out-Null

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$bin = Join-Path $msvc.FullName 'bin\Hostx64\x64'
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$libs = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'
$llvmDir = Get-ChildItem (Join-Path $Root 'toolchain') -Directory -Filter 'llvm-*-win64' -ErrorAction SilentlyContinue |
    Sort-Object Name | Select-Object -Last 1
if (-not $llvmDir) { throw 'clang-cl toolchain directory (llvm-*-win64) not found' }
$clang = Join-Path $llvmDir.FullName 'bin\clang-cl.exe'

function Invoke-Checked {
    param([string]$Exe, [string[]]$ArgList, [string]$Label)
    & $Exe @ArgList
    if ($LASTEXITCODE -ne 0) { throw "$Label failed (exit $LASTEXITCODE)" }
}

try {
    $incClang = @(
        "/I$repo\driver\kmd",
        "/I$repo\driver\phoenix\include",
        "/I$repo\third_party\linux-amdgpu",
        "/imsvc$($msvc.FullName)\include",
        "/imsvc$sdk\Include\$KitVersion\ucrt",
        "/imsvc$sdk\Include\$KitVersion\um",
        "/imsvc$sdk\Include\$KitVersion\shared"
    )
    $incMsvc = @(
        "/I$repo\driver\kmd",
        "/I$repo\driver\phoenix\include",
        "/I$repo\third_party\linux-amdgpu",
        "/I$($msvc.FullName)\include",
        "/I$sdk\Include\$KitVersion\ucrt",
        "/I$sdk\Include\$KitVersion\um",
        "/I$sdk\Include\$KitVersion\shared"
    )
    $libPaths = @(
        "/LIBPATH:$($msvc.FullName)\lib\x64",
        "/LIBPATH:$libs\ucrt\x64",
        "/LIBPATH:$libs\um\x64"
    )
    $srcs = @(
        "$PSScriptRoot\phoenix_dual_pipe_test.c",
        "$repo\driver\kmd\phoenix_dcn314_dual.c",
        "$repo\driver\kmd\phoenix_dcn314_dp.c",
        "$repo\driver\kmd\dpaux.c",
        "$repo\driver\kmd\display_io.c",
        "$repo\driver\kmd\edid.c"
    )

    # 1. Build & run under clang-cl (/W4 /WX)
    $clangDir = Join-Path $Out 'clang'
    New-Item -ItemType Directory -Force -Path $clangDir | Out-Null
    $clangObjs = @()
    foreach ($s in $srcs) {
        $obj = Join-Path $clangDir (([IO.Path]::GetFileNameWithoutExtension($s)) + '.obj')
        Invoke-Checked $clang (@('/nologo', '/c', '/W4', '/WX', '/O2', '/D_CRT_SECURE_NO_WARNINGS', '/D_AMD64_') + $incClang + @("/Fo$obj", $s)) "clang-cl $([IO.Path]::GetFileName($s))"
        $clangObjs += $obj
    }
    $clangExe = Join-Path $Out 'phoenix_dual_pipe_clang.exe'
    Invoke-Checked (Join-Path $bin 'link.exe') (@('/nologo', "/OUT:$clangExe") + $libPaths + $clangObjs) 'link clang'
    Invoke-Checked $clangExe @() 'run clang'

    # 2. Build & run under MSVC (/W4 /WX)
    $msvcDir = Join-Path $Out 'msvc'
    New-Item -ItemType Directory -Force -Path $msvcDir | Out-Null
    $msvcObjs = @()
    foreach ($s in $srcs) {
        $obj = Join-Path $msvcDir (([IO.Path]::GetFileNameWithoutExtension($s)) + '.obj')
        Invoke-Checked (Join-Path $bin 'cl.exe') (@('/nologo', '/c', '/W4', '/WX', '/O2', '/D_CRT_SECURE_NO_WARNINGS', '/D_AMD64_') + $incMsvc + @("/Fo$obj", $s)) "cl $([IO.Path]::GetFileName($s))"
        $msvcObjs += $obj
    }
    $msvcExe = Join-Path $Out 'phoenix_dual_pipe_msvc.exe'
    Invoke-Checked (Join-Path $bin 'link.exe') (@('/nologo', "/OUT:$msvcExe") + $libPaths + $msvcObjs) 'link msvc'
    Invoke-Checked $msvcExe @() 'run msvc'

    if ($Mutations) {
        $dualOrig = (Get-Content -Raw -LiteralPath (Join-Path $repo 'driver\kmd\phoenix_dcn314_dual.c')).Replace("`r`n", "`n")
        $dpOrig = (Get-Content -Raw -LiteralPath (Join-Path $repo 'driver\kmd\phoenix_dcn314_dp.c')).Replace("`r`n", "`n")
        $baseObjs = @(
            (Join-Path $clangDir 'phoenix_dual_pipe_test.obj'),
            (Join-Path $clangDir 'dpaux.obj'),
            (Join-Path $clangDir 'display_io.obj'),
            (Join-Path $clangDir 'edid.obj')
        )

        $muts = @(
            @{
                Name = 'dual_skips_domain1_pg'
                Target = 'dual'
                Find = 'rc = phx_dual_power_on_domain1(Ops);'
                Replace = '(void)&phx_dual_power_on_domain1; rc = PHX_DUAL_OK;'
                ExpectFail = 'BRINGUP_DOMAIN1_POWERED_ON'
            },
            @{
                Name = 'dual_omits_domain1_forceon'
                Target = 'dual'
                Find = 'pgCfg = (pgCfg & ~BC250_PHX_DCN314_DOMAIN_PG_POWER_GATE_MASK) |' + "`n" + '            BC250_PHX_DCN314_DOMAIN_PG_POWER_FORCEON_MASK;'
                Replace = 'pgCfg = (pgCfg & ~BC250_PHX_DCN314_DOMAIN_PG_POWER_GATE_MASK);'
                ExpectFail = 'BRINGUP_DOMAIN1_POWERED_ON'
            },
            @{
                Name = 'dual_power_gates_domain1_on_teardown'
                Target = 'dual'
                Find = 'Pipe->ActiveStageMask &= ~PHX_DUAL_STAGE_DOMAIN1;'
                Replace = '(void)Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_DOMAIN0_PG_CONFIG + PHX_DUAL_PIPE1_IDX * BC250_PHX_DCN314_DOMAIN_PG_STRIDE, BC250_PHX_DCN314_DOMAIN_PG_POWER_GATE_MASK); Pipe->ActiveStageMask &= ~PHX_DUAL_STAGE_DOMAIN1;'
                ExpectFail = 'TEARDOWN_DOMAIN1_KEPT_POWERED_ON'
            },
            @{
                Name = 'dual_skips_pipe1_draining_check'
                Target = 'dual'
                Find = 'if (Pipe != NULL && Pipe->Pipe1Draining != 0u) {'
                Replace = 'if (0) {'
                ExpectFail = 'F1_C1_FLIP_BEFORE_POLL0_REJECTED_BUSY_AND_DRAIN_BITS_PRESERVED'
            },
            @{
                Name = 'dual_set_blank_ignores_draining'
                Target = 'dual'
                Find = 'if (Pipe->Pipe1Draining != 0u) {'
                Replace = 'if (0) {'
                ExpectFail = 'F4_C1_SET_BLANK_TRUE_AND_FLIP_RACE_PRESERVES_DRAIN_BITS'
            },
            @{
                Name = 'dual_delays_smu_stage_mark'
                Target = 'dual'
                Find = 'Pipe->ActiveStageMask |= PHX_DUAL_STAGE_SMU_CLOCKS;' + "`n" + '    rc = phx_dual_apply_smu_clocks(Ops, planOut.Dml.dispclk_khz, planOut.Dml.dcfclk_khz,' + "`n" + '                                   smuDppKhz, &actDisp, &actDcf, &actDpp);' + "`n" + '    if (rc != PHX_DUAL_OK) {' + "`n" + '        Pipe->FailedStep = 1u;' + "`n" + '        goto fail;' + "`n" + '    }'
                Replace = 'rc = phx_dual_apply_smu_clocks(Ops, planOut.Dml.dispclk_khz, planOut.Dml.dcfclk_khz, smuDppKhz, &actDisp, &actDcf, &actDpp); if (rc != PHX_DUAL_OK) { Pipe->FailedStep = 1u; goto fail; } Pipe->ActiveStageMask |= PHX_DUAL_STAGE_SMU_CLOCKS;'
                ExpectFail = 'G1_H3_PARTIAL_SMU_FAIL_RESTORES_BASELINE_CLOCKS'
            },
            @{
                Name = 'dual_delays_compbuf_stage_mark'
                Target = 'dual'
                Find = 'Pipe->ActiveStageMask |= PHX_DUAL_STAGE_COMPBUF;' + "`n" + '        rc = phx_dual_write_compbuf(Ops, maxComp);' + "`n" + '        if (rc != PHX_DUAL_OK) {' + "`n" + '            return rc;' + "`n" + '        }'
                Replace = 'rc = phx_dual_write_compbuf(Ops, maxComp); if (rc != PHX_DUAL_OK) { return rc; } Pipe->ActiveStageMask |= PHX_DUAL_STAGE_COMPBUF;'
                ExpectFail = 'G3_H3_COMPBUF_TIMEOUT_ROLLBACK_RESTORES_SAVED_SEGMENTS'
            },
            @{
                Name = 'dual_writes_pipe0_on_rollback'
                Target = 'dual'
                Find = 'if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL, 0u) != 0) {'
                Replace = '(void)Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL, 0u); if (Ops->WriteSeg2(Ops->Ctx, BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL, 0u) != 0) {'
                ExpectFail = 'TEARDOWN_ZERO_PIPE0_WRITES'
            },
            @{
                Name = 'dual_skips_compbuf_restore'
                Target = 'dual'
                Find = 'int cbRc = phx_dual_write_compbuf(Ops, Pipe->SavedCompbufSegments);'
                Replace = 'int cbRc = PHX_DUAL_OK; (void)Pipe;'
                ExpectFail = 'H3_TEARDOWN_COMPBUF_RESTORED_24'
            },
            @{
                Name = 'dual_skips_pipe0_compat'
                Target = 'dual'
                Find = 'return phx_dual_verify_pipe0_compat(Ops, Out);'
                Replace = '(void)&phx_dual_verify_pipe0_compat; return PHX_DUAL_OK;'
                ExpectFail = 'H4_REFUSE_INCOMPAT_PIPE0_REQ_CONFIG'
            },
            @{
                Name = 'dual_skips_mpcc1_seg3'
                Target = 'dual'
                Find = 'Ops->WriteSeg3(Ops->Ctx, BC250_PHX_DCN314_MPCC0_TOP_SEL + mOff, PHX_DUAL_PIPE1_IDX) != 0 ||'
                Replace = '0 ||'
                ExpectFail = 'BRINGUP_MPC1_SEG3_PROGRAMMED'
            },
            @{
                Name = 'dp_short_hpd_triggers_retrain_on_cp_irq'
                Target = 'dp'
                Find = 'OutEvent->Action = PHX_EXT_HPD_CP_IGNORED;'
                Replace = 'OutEvent->Action = PHX_EXT_HPD_RETRAIN_NEEDED;'
                ExpectFail = 'SHORT_HPD_CP_IRQ_IGNORED_NO_HDCP_NO_TEARDOWN'
            }
        )

        foreach ($m in $muts) {
            $md = Join-Path $Out ("mut_" + $m.Name)
            New-Item -ItemType Directory -Force -Path $md | Out-Null
            if ($m.Target -eq 'dual') {
                if ($dualOrig.IndexOf($m.Find) -lt 0) { throw "Mutation anchor not found: $($m.Name)" }
                $mutSrc = Join-Path $md 'phoenix_dcn314_dual.c'
                [IO.File]::WriteAllText($mutSrc, $dualOrig.Replace($m.Find, $m.Replace))
                $mutObj = Join-Path $md 'phoenix_dcn314_dual.obj'
                Invoke-Checked $clang (@('/nologo', '/c', '/W4', '/WX', '/O2', '/D_CRT_SECURE_NO_WARNINGS', '/D_AMD64_') + $incClang + @("/Fo$mutObj", $mutSrc)) "mut compile $($m.Name)"
                $mutObjs = $baseObjs + @($mutObj, (Join-Path $clangDir 'phoenix_dcn314_dp.obj'))
            } else {
                if ($dpOrig.IndexOf($m.Find) -lt 0) { throw "Mutation anchor not found: $($m.Name)" }
                $mutSrc = Join-Path $md 'phoenix_dcn314_dp.c'
                [IO.File]::WriteAllText($mutSrc, $dpOrig.Replace($m.Find, $m.Replace))
                $mutObj = Join-Path $md 'phoenix_dcn314_dp.obj'
                Invoke-Checked $clang (@('/nologo', '/c', '/W4', '/WX', '/O2', '/D_CRT_SECURE_NO_WARNINGS', '/D_AMD64_') + $incClang + @("/Fo$mutObj", $mutSrc)) "mut compile $($m.Name)"
                $mutObjs = $baseObjs + @((Join-Path $clangDir 'phoenix_dcn314_dual.obj'), $mutObj)
            }
            $mutExe = Join-Path $md 'mut.exe'
            Invoke-Checked (Join-Path $bin 'link.exe') (@('/nologo', "/OUT:$mutExe") + $libPaths + $mutObjs) "mut link $($m.Name)"
            $outText = (& $mutExe 2>&1 | Out-String)
            $rc = $LASTEXITCODE
            if ($rc -eq 0) { throw "Mutation $($m.Name) unexpectedly passed!" }
            if ($outText.IndexOf($m.ExpectFail) -lt 0) {
                throw "Mutation $($m.Name) failed without expected check $($m.ExpectFail): $outText"
            }
            Write-Host "MUTATION CAUGHT [$($m.Name)] -> rc=$rc ($($m.ExpectFail))"
        }
    }
} finally {
    if ($cleanup -and (Test-Path $Out)) {
        Remove-Item -Recurse -Force $Out -ErrorAction SilentlyContinue
    }
}
