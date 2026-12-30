# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\phoenix-dcn314-m6a",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [string]$LinuxAsicReg = ''
)
# Host test suite for M6a Phoenix DCN 3.1.4 eDP bring-up (driver/kmd/phoenix_dcn314_regs.h):
#   - Compiles and runs phoenix_dcn314_m6a_test.c + ip_discovery.c under BOTH
#     MSVC cl.exe (/TC /std:c11 /W4 /WX) and clang-cl (/TC /std:c11 /W4 /WX
#     /clang:-Wall /clang:-Wextra), with -DPHX_CHECK_LINUX_HEADERS asserting
#     every offset, BASE_IDX, shift, and mask against Linux v7.3 asic_reg headers
#     and DP_AUX0_* parity with driver/kmd/regs.generated.h.
#   - Also compile-checks phoenix_dcn314_regs.h under isolated WDK /kernel /Zp8
#     flags (both MSVC cl.exe and clang-cl) in both include orders with bc250_gfx.h
#     and <stdbool.h>-first without /I driver\phoenix\include.
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP = Join-Path $Root 'scratch\tmp'
$env:TMP = $env:TEMP
$env:INCLUDE = ''
$env:LIB = ''
New-Item -ItemType Directory -Force $Out, $env:TEMP | Out-Null

if (-not $LinuxAsicReg) {
    $LinuxAsicReg = Join-Path $Root 'ref\linux-src\drivers\gpu\drm\amd\include\asic_reg'
}
$dcnOff = Join-Path $LinuxAsicReg 'dcn\dcn_3_1_4_offset.h'
$dcnSh  = Join-Path $LinuxAsicReg 'dcn\dcn_3_1_4_sh_mask.h'
$mpOff  = Join-Path $LinuxAsicReg 'mp\mp_13_0_5_offset.h'
foreach ($hdr in @($dcnOff, $dcnSh, $mpOff)) {
    if (-not (Test-Path $hdr)) {
        throw "Required Linux v7.3 header not found: $hdr"
    }
}

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$bin = Join-Path $msvc.FullName 'bin\Hostx64\x64'
$wdk = Join-Path $Kits 'microsoft.windows.wdk.x64\c'
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$libs = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'

$llvmDir = Get-ChildItem (Join-Path $Root 'toolchain') -Directory -Filter 'llvm-*-win64' -ErrorAction SilentlyContinue |
    Sort-Object Name | Select-Object -Last 1
if (-not $llvmDir) { throw 'clang-cl toolchain directory (llvm-*-win64) not found' }
$clang = Join-Path $llvmDir.FullName 'bin\clang-cl.exe'
if (-not (Test-Path $clang)) { throw "clang-cl.exe not found at $clang" }

# Compile the production register transactions with an in-memory register file.
# Verify TDR display-state preservation and writer-barrier wiring in phoenix_kmd.c and wddm.c.
$phxKmdText = (Get-Content -Raw -LiteralPath (Join-Path $repo 'driver\kmd\phoenix_kmd.c')).Replace("`r`n", "`n")
$wddmText = (Get-Content -Raw -LiteralPath (Join-Path $repo 'driver\kmd\wddm.c')).Replace("`r`n", "`n")
$phxResetAt = $phxKmdText.IndexOf('BOOLEAN PhoenixWddmResetFromTimeout(')
if ($phxResetAt -lt 0) { throw 'PhoenixWddmResetFromTimeout missing from phoenix_kmd.c' }
$phxResetBody = $phxKmdText.Substring($phxResetAt, $phxKmdText.IndexOf("`n}`n", $phxResetAt) - $phxResetAt)
$confirmAt = $phxResetBody.IndexOf('if (confirmRc == NAGI_PHX_OK) {')
$preserveAt = $phxResetBody.IndexOf('WddmTdrPreserveDisplayState(Device);')
$phxRetTrueAt = $phxResetBody.IndexOf('return TRUE;', $confirmAt)
if ($confirmAt -lt 0 -or $preserveAt -lt $confirmAt -or $phxRetTrueAt -lt $preserveAt) {
    throw 'phoenix_kmd.c PhoenixWddmResetFromTimeout must call WddmTdrPreserveDisplayState(Device) on confirmRc == NAGI_PHX_OK before returning TRUE'
}
$wddmResetAt = $wddmText.IndexOf('static NTSTATUS Bc250WddmResetFromTimeout(')
$wddmResetBody = $wddmText.Substring($wddmResetAt, $wddmText.IndexOf("`n}`n", $wddmResetAt) - $wddmResetAt)
$enterAt = $wddmResetBody.IndexOf('WddmTdrWriterBarrierEnter(device,')
$phxCallAt = $wddmResetBody.IndexOf('PhoenixWddmResetFromTimeout(device)')
$relFailAt = $wddmResetBody.IndexOf('WddmTdrWriterBarrierRelease(device)')
if ($enterAt -lt 0 -or $phxCallAt -lt $enterAt -or $relFailAt -lt $phxCallAt) {
    throw 'wddm.c Bc250WddmResetFromTimeout must enter TDR writer barrier before reset and release it on failure exit'
}
$wddmFinishAt = $wddmText.IndexOf('static void WddmAdapterResetFinish(')
$wddmFinishBody = $wddmText.Substring($wddmFinishAt, $wddmText.IndexOf("`n}`n", $wddmFinishAt) - $wddmFinishAt)
if ($wddmFinishBody.IndexOf('WddmTdrPreserveDisplayState(Device);') -lt 0) {
    throw 'wddm.c WddmAdapterResetFinish must call WddmTdrPreserveDisplayState(Device)'
}
$wddmRestartAt = $wddmText.IndexOf('static NTSTATUS Bc250WddmRestartFromTimeout(')
$wddmRestartBody = $wddmText.Substring($wddmRestartAt, $wddmText.IndexOf("`n}`n", $wddmRestartAt) - $wddmRestartAt)
if ($wddmRestartBody.IndexOf('WddmTdrWriterBarrierRelease(device);') -lt 0) {
    throw 'wddm.c Bc250WddmRestartFromTimeout must release TDR writer barrier on Phoenix recovery'
}
$wddmAdpRestartAt = $wddmText.IndexOf('static void WddmAdapterRestart(')
$wddmAdpRestartBody = $wddmText.Substring($wddmAdpRestartAt, $wddmText.IndexOf("`n}`n", $wddmAdpRestartAt) - $wddmAdpRestartAt)
if ($wddmAdpRestartBody.IndexOf('WddmTdrWriterBarrierRelease(Device);') -lt 0) {
    throw 'wddm.c WddmAdapterRestart must release TDR writer barrier after adapter restart'
}
# Select complete definitions only. Fail if a name is missing or ambiguous.
$dcnText = Get-Content -Raw -LiteralPath (Join-Path $repo 'driver\kmd\phoenix_dcn314.c')
$dcnHeader = Get-Content -Raw -LiteralPath (Join-Path $repo 'driver\kmd\phoenix_dcn314.h')
$refresh = [regex]::Matches($dcnHeader, '(?ms)^#define PHOENIX_DCN314_MAX_REFRESH_MODES [0-9]+u\s+typedef struct _PHOENIX_DCN314_REFRESH_MODE \{.*?^\} PHOENIX_DCN314_REFRESH_MODE;')
if ($refresh.Count -ne 1) { throw 'Expected the refresh mode definition and limit' }
[IO.File]::WriteAllText((Join-Path $Out 'phoenix_dcn314_refresh_actual.inc'), $refresh[0].Value + [Environment]::NewLine)
$pwmTypes = foreach ($name in 'PHX_DCN_PWM_PROFILE', 'PHX_DCN_PWM_WAKE', 'PHX_DCN_PWM_SOURCE', 'PHX_EXT_D0_RETRY_STEP') {
    $defs = [regex]::Matches($dcnHeader, "(?ms)^typedef enum _$name \{.*?^\} $name;")
    if ($defs.Count -ne 1) { throw "Expected one definition of $name" }
    $defs[0].Value
}
[IO.File]::WriteAllLines((Join-Path $Out 'phoenix_dcn314_pwm_actual.inc'), [string[]]$pwmTypes)
$dualHeader = Get-Content -Raw -LiteralPath (Join-Path $repo 'driver\kmd\phoenix_dcn314_dual.h')
$extStateDef = [regex]::Matches($dualHeader, '(?ms)^typedef enum _PHX_EXT_STATE \{.*?^\} PHX_EXT_STATE;')
if ($extStateDef.Count -ne 1) { throw 'Expected one definition of PHX_EXT_STATE' }
[IO.File]::WriteAllText((Join-Path $Out 'phoenix_dcn314_ext_state_actual.inc'), $extStateDef[0].Value + [Environment]::NewLine)
$dualKmdText = Get-Content -Raw -LiteralPath (Join-Path $repo 'driver\kmd\phoenix_dcn314_dual_kmd.c')
$dmubSvcText = Get-Content -Raw -LiteralPath (Join-Path $repo 'driver\phoenix\svc\nagi_phx_svc_dmub.c')
$probeActual = @(
    foreach ($def in [regex]::Matches($dualKmdText, '(?m)^#define (?:PHX_DMUB_CW4_OFFSET_MASK|PHX_PROBE_\w+)\b[^\r\n\\]*(?:\\\r?\n[^\r\n\\]*)*')) {
        $def.Value
    }
    $mcFn = [regex]::Matches($dmubSvcText, '(?ms)^uint64_t nagi_phx_dmub_inbox1_mc_addr\([^;{}]*\)\r?\n\{.*?^\}')
    if ($mcFn.Count -ne 1) { throw 'Expected one definition of nagi_phx_dmub_inbox1_mc_addr' }
    $mcFn[0].Value
    $computeMc = [regex]::Matches($dualKmdText, '(?ms)^static BOOLEAN\r?\nPhxDmubComputeInbox1Mc\([^;{}]*\)\r?\n\{.*?^\}')
    if ($computeMc.Count -ne 1) { throw 'Expected one definition of PhxDmubComputeInbox1Mc' }
    $computeMc[0].Value
    $probeRead = [regex]::Matches($dualKmdText, '(?ms)^static void\r?\nPhxProbeReadOne\([^;{}]*\)\r?\n\{.*?^\}')
    if ($probeRead.Count -eq 1) { $probeRead[0].Value }
    $noCable = [regex]::Matches($dualKmdText, '(?ms)^void\r?\nPhoenixDcn314LogNoCableProbe\([^;{}]*\)\r?\n\{.*?^\}')
    if ($noCable.Count -ne 1) { throw 'Expected one definition of PhoenixDcn314LogNoCableProbe' }
    $noCable[0].Value
)
[IO.File]::WriteAllLines((Join-Path $Out 'phoenix_dcn314_probe_actual.inc'), [string[]]$probeActual)
$actual = @(
    foreach ($limit in 'LOCK_STALL_MAX_US', 'PASSIVE_LOCK_MAX_US', 'DSCL_PWR_POLL_MAX_US',
                       'BL_LOCK_POLL_MAX_US', 'DPG_POLL_MAX_US', 'RESTORE_POLL_MAX_US', 'D0_RETRY_MAX',
                       'OTG_SAFE_WAIT_MAX_US', 'POLL_STEP_US', 'SMU_STEP_US', 'SMU_FAST_POLLS',
                       'SMU_POLL_MAX_STEPS') {
        $name = "PHX_DCN_$limit"
        $defs = [regex]::Matches($dcnText, "(?m)^#define $name\b[^\r\n]*")
        if ($defs.Count -ne 1) { throw "Expected one definition of $name" }
        $defs[0].Value
    }
    foreach ($name in 'PHX_DCN_HOTSWAP_SNAPSHOT', 'PHX_DCN_INITIAL_OTG', 'PHX_DCN_OTG_VTIMING_REGS', 'PHX_DCN_OTG_VTIMING_CTX',
                      'PHX_DCN_PWM_SCALE', 'PHX_DCN_PWM_WRITE', 'PHX_DCN_VSYNC_CHANGE',
                      'PHX_DCN_SMU_CTX') {
        $snap = [regex]::Matches($dcnText, "(?ms)^typedef struct _$name \{.*?^\} $name;")
        if ($snap.Count -ne 1) { throw "Expected one definition of $name" }
        $snap[0].Value
    }
    foreach ($name in 'FillRefreshSignal', 'SignalsMatch', 'ReadPipe', 'ReadOtg', 'ReadPipeU32', 'ReadInitialOtgWord',
                      'ReadInitialTiming', 'ReadInitialDisplay',
                      'MonitorOff', 'PwmModified', 'PwmStale',
                      'LogScanState', 'LogPanelState', 'WaitBacklightUpdate',
                      'MarkPwmWrite', 'WritePwmLocked', 'VerifyPwmReg', 'WriteBacklightReg',
                      'PanelPwmScale', 'ActivePwmDuty', 'LogicalBrightness', 'SelectPanelBrightness',
                      'ReadPanelPwm', 'CheckPanelOn',
                      'PreparePwmWrite', 'CheckInheritedPwm', 'CommitPwmLevel',
                      'ApplyBacklight', 'SetBacklightLevelHw', 'WakeVisiblePanelStatus', 'WakeVisiblePanel',
                      'MonitorBacklightStatus', 'MonitorBacklight', 'BeginGenericMonitorD0',
                      'ProgramDpg', 'SetVisibilityCore',
                      'SetMonitorBlankStatus', 'FinishVisibleMonitorWake',
                      'RestorePwmRegs', 'RestoreGopBacklight', 'ReportPwmError',
                      'ReadFlipControl', 'CheckDisplayReg', 'CheckOtgMasterIdle', 'WaitOtgMaster',
                      'ReadOtgGlobals', 'WriteOtgLockWord', 'RestoreOtgGlobals', 'RestoreOtgLockControls', 'AbortOtgStart',
                      'ClearOtgLockControls', 'ReleaseOtgMaster', 'ReleaseHotswapMaster', 'CheckOtgTiming',
                      'CheckOtgBeam', 'LockOtgMaster', 'WriteOtgTiming', 'ProgramOtgVTimingCore', 'ProgramOtgVTimingSynchronized',
                      'SetOtgWindow', 'WaitOtgSafeBeamWindowPassive', 'RestoreOtgSerialized',
                      'CommitOtgSynchronized', 'ProgramOtgVTiming', 'FlipWriteSequence',
                      'ReadDscl0Regs', 'CaptureHotswapPlane', 'CaptureHotswapSnapshot',
                      'AcquireOtg0LockPassive', 'WriteRqDlgTtuRegs',
                      'WaitDsclLatch', 'RestoreHotswapPlane', 'FinishHotswapUpdate',
                      'ClearUnderflow', 'WaitHotswapFrame', 'CheckRollbackWords', 'CheckRollbackScanout',
                      'RollbackHotswapSnapshot', 'RecoverHotswap',
                      'SetHotswapSurface', 'ResetScalerToNativeBypass', 'ReadNativePlane',
                      'ValidateBrightnessContext', 'PanelLevels', 'BrightnessGetPossible',
                      'SetBrightnessLocked', 'BrightnessSet', 'SamplePanelLevel',
                      'BrightnessGet', 'BrightnessGetCaps',
                      'BrightnessSetState', 'BrightnessSetOptimization', 'BrightnessGetReduction',
                      'Otg0Active', 'Target0CloneRunning', 'SourceVisible',
                      'VsyncOtgDpmsOff', 'VsyncWantOtg', 'VsyncResolveTarget', 'VsyncProgramOne',
                      'VsyncPublishArmed', 'VsyncHandleError',
                      'VsyncPrepareSynchronized', 'VsyncEnableSynchronized',
                      'DisableVsyncDirect', 'ChangeVsync',
                      'ConfirmPlane', 'PlaneReady', 'PlaneFailed',
                      'MonitorD0RetryReady', 'AttemptMonitorD0Once', 'PanelRetryMonitorD0',
                      'ExternalD0WantUnblank', 'ExternalD0RetryReady', 'PanelRetryExternalD0',
                      'RequeuePendingD0',
                      'SuspendMonitor', 'RestoreMonitorVsync', 'CanImmediateMonitorD0',
                      'RunImmediateMonitorD0', 'ResumeMonitor',
                      'ReadPrimaryMc', 'ReadEarliestInuseMc', 'ResumeHubpIfBlanked',
                      'WaitGopScanout', 'CheckGopPrimary', 'RestoreGopSurface', 'FirstError',
                      'RestoreGopTiming', 'RestoreCore', 'SetExternalPowerState',
                      'SmuIoRead', 'SmuIoWrite', 'SmuIoStall', 'InitSmuIo',
                      'MapSmuTxStatus', 'SendSmuClock') {
        $defs = [regex]::Matches($dcnText, "(?ms)^static (?:NTSTATUS|void|UCHAR|ULONG|BOOLEAN|int)\r?\nPhxDcn$name\([^;{}]*\)\r?\n\{.*?^\}")
        if ($defs.Count -ne 1) { throw "Expected one definition of PhxDcn$name" }
        $defs[0].Value
    }
    $query = [regex]::Matches($dcnText, "(?ms)^NTSTATUS\r?\nPhoenixDcn314QueryBrightnessInterface\([^;{}]*\)\r?\n\{.*?^\}")
    if ($query.Count -ne 1) { throw 'Expected one brightness query interface' }
    $query[0].Value
    foreach ($entry in 'PhoenixDcn314PlaneBlanked', 'PhoenixDcn314HubpDrained',
                       'PhoenixDcn314OtgRunning', 'PhoenixDcn314FaultBlank',
                       'PhoenixDcn314VsyncEnable', 'PhoenixDcn314VsyncReconcile',
                       'PhoenixDcn314SetPowerState', 'PhoenixDcn314SetSourceVisibility',
                       'PhoenixDcn314NotifySourceVisible',
                       'PhoenixDcn314SetVisibility', 'PhoenixDcn314CommitBlankLift', 'PhoenixDcn314PanelWake',
                       'PhoenixDcn314RestorePostDisplaySerialized', 'PhoenixDcn314Stop',
                       'PhoenixDcn314MarkAccessLost', 'PhoenixDcn314IsActive', 'PhoenixDcn314CommitRefreshMode',
                       'PhoenixDcn314SmuSetDispclkKhz', 'PhoenixDcn314SmuSetDppclkKhz',
                       'PhoenixDcn314SmuSetHardMinDcfclkKhz') {
        $body = [regex]::Matches($dcnText, "(?ms)^(?:NTSTATUS|BOOLEAN|void|int)\r?\n$entry\([^;{}]*\)\r?\n\{.*?^\}")
        if ($body.Count -ne 1) { throw "Expected one definition of $entry" }
        $body[0].Value
    }
    $resetExt = [regex]::Matches($dualKmdText, '(?ms)^static void\r?\nPhxDualKmdResetExternalD0Retry\([^;{}]*\)\r?\n\{.*?^\}')
    if ($resetExt.Count -ne 1) { throw 'Expected one definition of PhxDualKmdResetExternalD0Retry' }
    $resetExt[0].Value
    $applyExt = [regex]::Matches($dualKmdText, '(?ms)^NTSTATUS\r?\nPhoenixDcn314ApplyExternalPowerState\([^;{}]*\)\r?\n\{.*?^\}')
    if ($applyExt.Count -ne 1) { throw 'Expected one definition of PhoenixDcn314ApplyExternalPowerState' }
    $applyExt[0].Value
    $stepExt = [regex]::Matches($dualKmdText, '(?ms)^PHX_EXT_D0_RETRY_STEP\r?\nPhoenixDcn314ExternalD0RetryStep\([^;{}]*\)\r?\n\{.*?^\}')
    if ($stepExt.Count -ne 1) { throw 'Expected one definition of PhoenixDcn314ExternalD0RetryStep' }
    $stepExt[0].Value
    $wantPipe1 = [regex]::Matches($dualKmdText, '(?ms)^static BOOLEAN\r?\nPhxDualKmdWantPipe1Blank\([^;{}]*\)\r?\n\{.*?^\}')
    if ($wantPipe1.Count -ne 1) { throw 'Expected one definition of PhxDualKmdWantPipe1Blank' }
    $wantPipe1[0].Value
    $visForSrc = [regex]::Matches($dualKmdText, '(?ms)^NTSTATUS\r?\nPhoenixDcn314SetSourceVisibilityForSource\([^;{}]*\)\r?\n\{.*?^\}')
    if ($visForSrc.Count -ne 1) { throw 'Expected one definition of PhoenixDcn314SetSourceVisibilityForSource' }
    $visForSrc[0].Value
    $displayText = Get-Content -Raw -LiteralPath (Join-Path $repo 'driver\kmd\display.c')
    foreach ($entry in 'IsPostFormatSupported', 'DisplayUnmapFramebuffer',
                       'DisplaySetVisibilityPhoenix', 'DisplayUpdateSourceVisible',
                       'SystemDisplayRestorePost', 'Bc250SystemDisplayEnable', 'Bc250SystemDisplayWrite') {
        $body = [regex]::Matches($displayText, "(?ms)^(?:static BOOLEAN|static NTSTATUS|static void|NTSTATUS|void) $entry\([^;{}]*\)\r?\n\{.*?^\}")
        if ($body.Count -ne 1) { throw "Expected one definition of $entry" }
        $body[0].Value
    }
)
[IO.File]::WriteAllLines((Join-Path $Out 'phoenix_dcn314_handover_actual.inc'), [string[]]$actual)
$handoverTest = Join-Path $PSScriptRoot 'phoenix_dcn314_handover_test.c'

# 1. Build MSVC host test binary with Linux v7.3 _Static_assert parity enabled.
$incMsvc = @(
    "/I$repo\driver\kmd",
    "/I$repo\driver\phoenix\include",
    "/I$repo\third_party\linux-amdgpu",
    "/I$LinuxAsicReg",
    "/I$($msvc.FullName)\include",
    "/I$sdk\Include\$KitVersion\ucrt",
    "/I$sdk\Include\$KitVersion\um",
    "/I$sdk\Include\$KitVersion\shared"
)
& (Join-Path $bin 'cl.exe') /nologo /TC /std:c11 /W4 /WX /wd4201 /wd4127 /O2 /MT `
    /DPHX_CHECK_LINUX_HEADERS @incMsvc "/I$Out" `
    "/Fo$Out\" "/Fe$Out\phoenix_dcn314_m6a_test.exe" `
    "$PSScriptRoot\phoenix_dcn314_m6a_test.c" $handoverTest "$repo\driver\kmd\ip_discovery.c" `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 m6a MSVC host build failed' }

# 2. Build clang-cl host test binary with Linux v7.3 _Static_assert parity enabled.
$incClang = @(
    "/I$repo\driver\kmd",
    "/I$repo\driver\phoenix\include",
    "/I$repo\third_party\linux-amdgpu",
    "/I$LinuxAsicReg",
    "/imsvc$($msvc.FullName)\include",
    "/imsvc$sdk\Include\$KitVersion\ucrt",
    "/imsvc$sdk\Include\$KitVersion\um",
    "/imsvc$sdk\Include\$KitVersion\shared"
)
& $clang /nologo /TC /std:c11 /W4 /WX /clang:-Wall /clang:-Wextra /clang:-Wno-unused-function /O2 /MT `
    /DPHX_CHECK_LINUX_HEADERS @incClang `
    "/Fo$Out\phoenix_dcn314_m6a_test_clang.obj" /c "$PSScriptRoot\phoenix_dcn314_m6a_test.c"
if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 m6a clang-cl host test compile failed' }
& $clang /nologo /TC /std:c11 /W4 /WX /clang:-Wall /clang:-Wextra /clang:-Wno-unused-function /O2 /MT `
    @incClang "/I$Out" "/Fo$Out\phoenix_dcn314_handover_clang.obj" /c $handoverTest
if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 handover clang-cl host test compile failed' }
& $clang /nologo /TC /std:c11 /W4 /WX /clang:-Wall /clang:-Wextra /clang:-Wno-unused-function /O2 /MT `
    @incClang `
    "/Fo$Out\ip_discovery_clang.obj" /c "$repo\driver\kmd\ip_discovery.c"
if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 m6a clang-cl ip_discovery compile failed' }
& (Join-Path $bin 'link.exe') /nologo "/OUT:$Out\phoenix_dcn314_m6a_test_clang.exe" `
    "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" `
    "$Out\phoenix_dcn314_m6a_test_clang.obj" "$Out\phoenix_dcn314_handover_clang.obj" "$Out\ip_discovery_clang.obj"
if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 m6a clang-cl host link failed' }

# 3. Isolated WDK /kernel /Zp8 dual-order and <stdbool.h>-first header probes (MSVC + clang-cl).
$probeDir = Join-Path $Out 'kprobes'
New-Item -ItemType Directory -Force $probeDir | Out-Null

$incKern = @(
    "/I$repo\driver\kmd",
    "/I$repo\driver\shim\include",
    "/I$repo\driver\amdgpu-import",
    "/I$repo\third_party\linux-amdgpu",
    "/I$repo\driver\contract",
    "/I$repo\driver\contract\third_party",
    "/I$repo\driver\contract\uapi-shim",
    "/I$wdk\Include\$KitVersion\km",
    "/I$wdk\Include\$KitVersion\km\crt",
    "/I$wdk\Include\$KitVersion\shared",
    "/I$sdk\Include\$KitVersion\shared",
    "/I$sdk\Include\$KitVersion\um"
)
$kernFlags = @(
    '/nologo', '/c', '/TC', '/kernel', '/GS-', '/W4', '/WX', '/O2', '/Zp8', '/GF', '/Gy',
    '/wd4201', '/wd4214', '/we4013', '/we4020', '/we4024',
    '/DBC250_SHIM_KERNEL', '/DBC250_CONTRACT_KERNEL',
    '/D_AMD64_', '/DAMD64', '/D_WIN64', '/DWINNT=1', '/DNTDDI_VERSION=0x0A00000C',
    '/D_WIN32_WINNT=0x0A00', '/DNDEBUG'
)

$kernAfter = Join-Path $probeDir 'phoenix_dcn314_m6a_kernel_after_gfx.c'
@'
#include <ntddk.h>
#include "bc250_gfx.h"
#include "phoenix_dcn314_regs.h"

C_ASSERT(sizeof(bool) == 1 && sizeof(((NagiPhxInventory *)0)->is_apu) == 1);

int bc250_phx_m6a_probe_after(const BC250_IP_TABLE *tbl,
                              const BC250_PHX_DCN314_PREFLIGHT_IN *in,
                              uint64_t vramBase,
                              uint64_t vramLen,
                              BC250_PHX_DCN314_PREFLIGHT_OUT *out);
int bc250_phx_m6a_probe_after(const BC250_IP_TABLE *tbl,
                              const BC250_PHX_DCN314_PREFLIGHT_IN *in,
                              uint64_t vramBase,
                              uint64_t vramLen,
                              BC250_PHX_DCN314_PREFLIGHT_OUT *out)
{
    uint32_t dmu1 = 0u;
    uint32_t mp1 = 0u;
    if (!Bc250PhxDcn314ExtractDmuSeg1(tbl, &dmu1) ||
        !Bc250PhxDcn314ExtractMp1Seg0(tbl, &mp1)) {
        return 0;
    }
    return Bc250PhxDcn314DecodePreflight(in, vramBase, vramLen,
                                         BC250_PHX_DCN314_PREFLIGHT_STRICT_LINEAR, out);
}
'@ | Set-Content -Encoding ascii $kernAfter
& (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_dcn314_m6a_kernel_after_gfx.obj" $kernAfter
if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 m6a MSVC kernel compile-check (after bc250_gfx.h) failed' }

$kernBefore = Join-Path $probeDir 'phoenix_dcn314_m6a_kernel_before_gfx.c'
@'
#include "phoenix_dcn314_regs.h"
#include "bc250_gfx.h"

typedef char phx_m6a_before_bool_ok[(sizeof(bool) == 1 && ((bool)2 == 1) && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];

int bc250_phx_m6a_probe_before(const BC250_PHX_DCN314_OTG_REGS *regs,
                               BC250_PHX_DCN314_OTG_TIMING *out);
int bc250_phx_m6a_probe_before(const BC250_PHX_DCN314_OTG_REGS *regs,
                               BC250_PHX_DCN314_OTG_TIMING *out)
{
    return Bc250PhxDcn314DecodeOtgTiming(regs, out);
}
'@ | Set-Content -Encoding ascii $kernBefore
& (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_dcn314_m6a_kernel_before_gfx.obj" $kernBefore
if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 m6a MSVC kernel compile-check (before bc250_gfx.h) failed' }

$stdboolProbe = Join-Path $probeDir 'phoenix_dcn314_m6a_stdbool_first.c'
@'
#include <stdbool.h>
#include "phoenix_dcn314_regs.h"

typedef char phx_m6a_stdbool_ok[(sizeof(bool) == 1 && ((bool)2 == 1) && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];

bool bc250_phx_m6a_stdbool_probe(uint32_t c91, uint32_t c83);
bool bc250_phx_m6a_stdbool_probe(uint32_t c91, uint32_t c83)
{
    return Bc250PhxDcn314EvalSmuResponse(c91, c83) != 0;
}
'@ | Set-Content -Encoding ascii $stdboolProbe
$incUserProbe = @(
    "/I$repo\driver\kmd",
    "/I$($msvc.FullName)\include",
    "/I$sdk\Include\$KitVersion\ucrt",
    "/I$sdk\Include\$KitVersion\um",
    "/I$sdk\Include\$KitVersion\shared"
)
& (Join-Path $bin 'cl.exe') /nologo /c /TC /W4 /WX /wd4201 /wd4127 /O2 @incUserProbe `
    "/Fo$Out\phoenix_dcn314_m6a_stdbool_first_msvc.obj" $stdboolProbe
if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 m6a <stdbool.h>-first MSVC compile-check failed' }

$clangKernFlags = @(
    '/nologo', '/c', '/TC', '/kernel', '/GS-', '/W4', '/WX', '/O2', '/Zp8',
    '-Wno-unused-function', '-Wno-microsoft-anon-tag', '-Wno-pragma-pack',
    '/DBC250_SHIM_KERNEL', '/DBC250_CONTRACT_KERNEL',
    '/D_AMD64_', '/DAMD64', '/D_WIN64', '/DWINNT=1', '/DNTDDI_VERSION=0x0A00000C',
    '/D_WIN32_WINNT=0x0A00', '/DNDEBUG'
)
$incClangKern = @(
    "/I$repo\driver\kmd",
    "/I$repo\driver\shim\include",
    "/I$repo\driver\amdgpu-import",
    "/I$repo\third_party\linux-amdgpu",
    "/I$repo\driver\contract",
    "/I$repo\driver\contract\third_party",
    "/I$repo\driver\contract\uapi-shim",
    "/imsvc$wdk\Include\$KitVersion\km",
    "/imsvc$wdk\Include\$KitVersion\km\crt",
    "/imsvc$wdk\Include\$KitVersion\shared",
    "/imsvc$sdk\Include\$KitVersion\shared",
    "/imsvc$sdk\Include\$KitVersion\um"
)
& $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_dcn314_m6a_clang_after_gfx.obj" $kernAfter
if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 m6a clang-cl kernel compile-check (after bc250_gfx.h) failed' }
& $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_dcn314_m6a_clang_before_gfx.obj" $kernBefore
if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 m6a clang-cl kernel compile-check (before bc250_gfx.h) failed' }

$incClangUserProbe = @(
    "/I$repo\driver\kmd",
    "/imsvc$($msvc.FullName)\include",
    "/imsvc$sdk\Include\$KitVersion\ucrt",
    "/imsvc$sdk\Include\$KitVersion\um",
    "/imsvc$sdk\Include\$KitVersion\shared"
)
& $clang /nologo /c /TC /W4 /WX /clang:-Wall /clang:-Wextra /clang:-Wno-unused-function /O2 @incClangUserProbe `
    "/Fo$Out\phoenix_dcn314_m6a_stdbool_first_clang.obj" $stdboolProbe
if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 m6a <stdbool.h>-first clang-cl compile-check failed' }

# 4. Run both clang-cl and MSVC native test binaries via host_native.ps1.
. "$PSScriptRoot\host_native.ps1"
Invoke-NativeStep "$Out\phoenix_dcn314_m6a_test_clang.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Exit-NativeTest "$Out\phoenix_dcn314_m6a_test.exe"
