# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host tests for display modes, stage A: the EDID parser and mode list (edid.c), the DP AUX engine sequence and
# EDID read (dpaux.c, display_io.c) and the scaler math and register sequence (dcn_scale.c), each compiled as the
# miniport compiles it and driven by its test (edid_test.c, dpaux_test.c, dcn_scale_test.c say what they prove).
# mode_admit_test.c runs field and lab timings through the real EDID gate, DP rate ladder, display plan and OPTC gate.
# The run first checks that driver\kmd\scl_filter_4tap_64p_upscale.inc is still the verbatim extraction of the
# reference file (driver\amdgpu-import\PROVENANCE.md).
#
#   pwsh driver\kmd\test\run_modeset.ps1
#   pwsh driver\kmd\test\run_modeset.ps1 -Out $env:BC250_ROOT\scratch\modeset
#
# The binaries go under -Out. Nothing is written to drive C:.

param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\modeset",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    # Negative control (Fails in quick.ps1): ModesetStop before ISM 26, which cleared PipeChanged and dropped the
    # status of the native-shape restore. Only modeset_stop_test runs, and it must fail by a check.
    [switch]$StopStatusDropped
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$kmd = Split-Path -Parent $here
$repo = Split-Path (Split-Path $kmd)
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$sdklib = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'

# Relative paths from the repository root: the generated banner records them (run_gfx.ps1 does the same).
Push-Location $repo
try {
    & python tools\import\extract_table.py --source driver/amdgpu-import/reference/dce_scl_filters.c `
        --array filter_4tap_64p_upscale --out driver/kmd/scl_filter_4tap_64p_upscale.inc `
        --kernel-path drivers/gpu/drm/amd/display/dc/dce/dce_scl_filters.c --check
    if ($LASTEXITCODE -ne 0) { throw 'scl_filter_4tap_64p_upscale.inc is not the extraction of its reference file' }
} finally { Pop-Location }

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory | Sort-Object Name | Select-Object -Last 1
$cl = Join-Path $msvc.FullName 'bin\Hostx64\x64\cl.exe'

$obj = Join-Path $Out 'obj'
New-Item -ItemType Directory -Force $Out, $obj | Out-Null
$env:TEMP = "$Root\scratch\tmp"; $env:TMP = $env:TEMP
$env:INCLUDE = ''; $env:LIB = ''

$tests = [ordered]@{
    'dcn_caps_test'   = @()
    'hdr_packet_test' = @('../shim/bc250_hdr_packet.c')
    'vrr_packet_test' = @('../shim/bc250_vrr_packet.c')
    'vrr_policy_test' = @('edid.c', '../shim/bc250_vrr_packet.c')
    'pcon_policy_test' = @('edid.c', '../shim/bc250_dp_train.c', '../shim/bc250_link_atom.c', '../shim/bc250_atom.c', '../shim/bc250_atom_image.c', '../shim/bc250_atom_preflight.c', '../shim/bc250_hdr_packet.c', '../shim/bc250_vrr_packet.c')
    'dp_pcon_test'    = @('../shim/bc250_dp_pcon.c', '../shim/bc250_dp_train.c', 'edid.c')
    'dp_cec_test'     = @('../shim/bc250_dp_cec.c', '../shim/bc250_dp_train.c')
    'dp_dsc_test'     = @('../shim/bc250_dp_dsc.c', 'edid.c')
    'dsc_pps_test'    = @('../shim/bc250_dsc_pps.c')
    'dsc_policy_test' = @('../shim/bc250_dp_dsc.c', '../shim/bc250_dsc_pps.c', '../shim/bc250_dp_train.c', 'edid.c')
    'edid_test'       = @('edid.c')
    'dpaux_test'      = @('dpaux.c', 'display_io.c', 'edid.c')
    'ddc_test'        = @('../shim/bc250_ddc.c', '../shim/bc250_dual_mode.c', 'display_io.c', 'edid.c')
    'hpd_test'        = @('../shim/bc250_hpd.c', 'display_io.c')
    'dp_train_test'   = @('../shim/bc250_dp_train.c')
    'dp_phy_test'     = @('../shim/bc250_dp_phy.c', 'display_io.c')
    'sink_test'       = @('../shim/bc250_sink.c', '../shim/bc250_dp_train.c', '../shim/bc250_dp_dsc.c', '../shim/bc250_dp_cec.c', 'edid.c')
    'optc_test'       = @('../shim/bc250_optc.c', 'display_io.c')
    'dp_stream_test'       = @('../shim/bc250_dp_stream.c', '../shim/bc250_hdr_packet.c', '../shim/bc250_optc.c', 'display_io.c')
    'dcn201_pipe_hdr_test' = @('../shim/bc250_dcn201_pipe.c', 'display_io.c')
    'hdr10_policy_test' = @('edid.c', '../shim/bc250_dp_train.c', '../shim/bc250_link_atom.c', '../shim/bc250_atom.c', '../shim/bc250_atom_image.c', '../shim/bc250_atom_preflight.c', '../shim/bc250_hdr_packet.c')
    'dcn_scale_test' = @('dcn_scale.c', '../shim/bc250_scaler_buffer.c', '../shim/bc250_scaler_filter.c', 'display_io.c', 'edid.c')
    'dcn_plane_test' = @('dcn_plane.c', 'dcn_scale.c', '../shim/bc250_scaler_buffer.c', '../shim/bc250_scaler_filter.c', 'display_io.c', 'edid.c', '../shim/bc250_dml201.c')
    'mode_admit_test' = @('../shim/bc250_dml201.c', '../shim/bc250_optc.c', '../shim/bc250_dp_train.c', 'display_io.c', 'edid.c')
}
# BD-139: the display plan builds as run_dml201.ps1 builds it, with its imported headers and strict floating point.
# BD-223: dcn_plane_test runs the scaled plane through the same plan.
$extra = @{
    'dcn201_pipe_hdr_test' = @("/I$repo\driver\shim\dml201")
    'mode_admit_test' = @('/fp:precise', "/I$repo\driver\shim\dml201")
    'dcn_plane_test'  = @('/fp:precise', "/I$repo\driver\shim\dml201")
    'modeset_stop_test' = @("/I$Out")
}
# ISM 26: ModesetStop (modeset.c) unchanged, for modeset_stop_test.c.
$tests['modeset_stop_test'] = @()
$modesetSource = [IO.File]::ReadAllText((Join-Path $kmd 'modeset.c'))
$stopMatches = [regex]::Matches($modesetSource, '(?ms)^NTSTATUS ModesetStop\(_Inout_ BC250_DEVICE\* Device\)\r?\n\{.*?^\}\r?\n')
if ($stopMatches.Count -ne 1) { throw "Expected one ModesetStop definition, found $($stopMatches.Count)" }
$stopBody = $stopMatches[0].Value
if ($StopStatusDropped) {
    $anchors = @('if (NT_SUCCESS(status)) m->PipeChanged = FALSE;', 'return status >= 0 ? STATUS_SUCCESS : (NTSTATUS)status;')
    foreach ($a in $anchors) {
        if (([regex]::Matches($stopBody, [regex]::Escape($a))).Count -ne 1) { throw 'ModesetStop mutation anchor changed' }
    }
    $stopBody = $stopBody.Replace($anchors[0], 'm->PipeChanged = FALSE; if (Device == NULL) {}').Replace($anchors[1],
        'return STATUS_SUCCESS;')
}
[IO.File]::WriteAllText((Join-Path $Out 'modeset_stop_actual.inc'), $stopBody)
if ($StopStatusDropped) {
    $tobj = Join-Path $obj 'modeset_stop_test'
    New-Item -ItemType Directory -Force $tobj | Out-Null
    & $cl /nologo /TC /W4 /WX /O2 /MT "/I$Out" "/I$($msvc.FullName)\include" "/I$sdk\Include\$KitVersion\ucrt" `
        "/Fo$tobj\" "/Fe$Out\modeset_stop_test.exe" (Join-Path $here 'modeset_stop_test.c') `
        /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$sdklib\ucrt\x64" "/LIBPATH:$sdklib\um\x64"
    if ($LASTEXITCODE -ne 0) { throw 'Host build of modeset_stop_test failed' }
    . (Join-Path $here 'host_native.ps1')
    Exit-NativeTest "$Out\modeset_stop_test.exe"
}
$failed = @()
& python (Join-Path $repo 'tools\import\extract_display.py') --check
if ($LASTEXITCODE -ne 0) { throw 'AMD display imports are stale' }
& python (Join-Path $repo 'tools\import\extract_target_modes.py') --check
if ($LASTEXITCODE -ne 0) { throw 'CTA target modes are stale' }
& python (Join-Path $repo 'tools\import\extract_connector.py') --check
if ($LASTEXITCODE -ne 0) { throw 'connector extracts are stale' }
& python (Join-Path $repo 'tools\import\extract_optc.py') --check
if ($LASTEXITCODE -ne 0) { throw 'OPTC extracts are stale' }
& python (Join-Path $repo 'tools\import\extract_dp_stream.py') --check
if ($LASTEXITCODE -ne 0) { throw 'DP stream extracts are stale' }
& python (Join-Path $repo 'tools\import\extract_dsc.py') --check
if ($LASTEXITCODE -ne 0) { throw 'DSC QP table extracts are stale' }
foreach ($t in $tests.Keys) {
    $tobj = Join-Path $obj $t
    New-Item -ItemType Directory -Force $tobj | Out-Null
    Remove-Item "$tobj\*.obj" -Force -ErrorAction SilentlyContinue
    $sources = @((Join-Path $here "$t.c")) + @($tests[$t] | ForEach-Object { Join-Path $kmd $_ })
    $clArgs = @('/nologo', '/TC', '/W4', '/WX', '/O2', '/MT',
        "/I$kmd", "/I$repo\third_party\linux-amdgpu", "/I$($msvc.FullName)\include",
        "/I$sdk\Include\$KitVersion\ucrt", "/Fo$tobj\", "/Fe$Out\$t.exe") + @($extra[$t] | Where-Object { $_ }) + $sources + @(
        '/link', "/LIBPATH:$($msvc.FullName)\lib\x64", "/LIBPATH:$sdklib\ucrt\x64", "/LIBPATH:$sdklib\um\x64")
    & $cl @clArgs
    if ($LASTEXITCODE -ne 0) { throw "Host build of $t failed" }
    & "$Out\$t.exe"
    if ($LASTEXITCODE -ne 0) { $failed += $t }
}
# Verify per-IP display promotion gates under AMDGPU_WDDM_LAB_FLAVOUR too.
$labObj = Join-Path $obj 'dcn_caps_test_lab'
New-Item -ItemType Directory -Force $labObj | Out-Null
Remove-Item "$labObj\*.obj" -Force -ErrorAction SilentlyContinue
& $cl /nologo /TC /W4 /WX /O2 /MT /DAMDGPU_WDDM_LAB_FLAVOUR `
    "/I$kmd" "/I$repo\third_party\linux-amdgpu" "/I$($msvc.FullName)\include" `
    "/I$sdk\Include\$KitVersion\ucrt" "/Fo$labObj\" "/Fe$Out\dcn_caps_test_lab.exe" `
    (Join-Path $here 'dcn_caps_test.c') `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$sdklib\ucrt\x64" "/LIBPATH:$sdklib\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'Host build of dcn_caps_test (lab) failed' }
& "$Out\dcn_caps_test_lab.exe"
if ($LASTEXITCODE -ne 0) { $failed += 'dcn_caps_test_lab' }
$hdrLabObj = Join-Path $obj 'hdr10_policy_test_lab'
New-Item -ItemType Directory -Force $hdrLabObj | Out-Null
Remove-Item "$hdrLabObj\*.obj" -Force -ErrorAction SilentlyContinue
$hdrSources = @((Join-Path $here 'hdr10_policy_test.c')) + @($tests['hdr10_policy_test'] | ForEach-Object { Join-Path $kmd $_ })
& $cl /nologo /TC /W4 /WX /O2 /MT /DAMDGPU_WDDM_LAB_FLAVOUR `
    "/I$kmd" "/I$repo\third_party\linux-amdgpu" "/I$($msvc.FullName)\include" `
    "/I$sdk\Include\$KitVersion\ucrt" "/Fo$hdrLabObj\" "/Fe$Out\hdr10_policy_test_lab.exe" `
    @hdrSources `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$sdklib\ucrt\x64" "/LIBPATH:$sdklib\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'Host build of hdr10_policy_test (lab) failed' }
& "$Out\hdr10_policy_test_lab.exe"
if ($LASTEXITCODE -ne 0) { $failed += 'hdr10_policy_test_lab' }
$dscLabObj = Join-Path $obj 'dsc_policy_test_lab'
New-Item -ItemType Directory -Force $dscLabObj | Out-Null
Remove-Item "$dscLabObj\*.obj" -Force -ErrorAction SilentlyContinue
$dscSources = @((Join-Path $here 'dsc_policy_test.c')) + @($tests['dsc_policy_test'] | ForEach-Object { Join-Path $kmd $_ })
& $cl /nologo /TC /W4 /WX /O2 /MT /DAMDGPU_WDDM_LAB_FLAVOUR `
    "/I$kmd" "/I$repo\third_party\linux-amdgpu" "/I$($msvc.FullName)\include" `
    "/I$sdk\Include\$KitVersion\ucrt" "/Fo$dscLabObj\" "/Fe$Out\dsc_policy_test_lab.exe" `
    @dscSources `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$sdklib\ucrt\x64" "/LIBPATH:$sdklib\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'Host build of dsc_policy_test (lab) failed' }
& "$Out\dsc_policy_test_lab.exe"
if ($LASTEXITCODE -ne 0) { $failed += 'dsc_policy_test_lab' }
if ($failed.Count) { Write-Host "modeset host tests failed: $($failed -join ', ')"; exit 1 }
Write-Host 'modeset host tests passed'
exit 0
