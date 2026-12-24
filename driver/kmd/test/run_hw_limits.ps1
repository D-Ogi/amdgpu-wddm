# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host test of hardware-format limits and family guards (ADR 0022):
#   - BAR5 register range (mmio.c HasRegisterRange + MmioFindRegisterBarEx)
#   - BAR2 doorbell range (gpumem.c FindDoorbellBar)
#   - RLC v2.0..v2.3 multi-part parser + checked PSP staging bytes (driver/shim/bc250_psp.c)
#   - PSP >16 internal command list with 16-slot escape mirror (driver/kmd/psp.c LayOut)
#   - KMD GFX-family submit guards (driver/kmd/umd_submit_guard.h + spliced driver/kmd/wddm.c call sites)
#
#   pwsh -NoProfile -File driver\kmd\test\run_hw_limits.ps1 -Root P:\BC-250 -Out <dir> [-Mutation <name>]
param(
    [Parameter(Mandatory = $true)][string]$Root,
    [Parameter(Mandatory = $true)][string]$Out,
    [ValidateSet('none', 'bar2', 'rlc-v24', 'staging-overflow', 'submit-family', 'wddm-guard', 'vram-cap', 'iommu-limit', 'caps-family')]
    [string]$Mutation = 'none'
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path "$PSScriptRoot/../../..").Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$env:TEMP = $Out; $env:TMP = $Out

function Body([string]$File, [string[]]$Names) {
    $source = (Get-Content -Raw $File).Replace("`r`n", "`n")
    foreach ($name in $Names) {
        $found = [regex]::Matches($source, '(?m)^[A-Za-z][^\r\n;{}]*\b' + $name + '\([^;{}]*\)\s*\{')
        if ($found.Count -ne 1) { throw "$File has $($found.Count) definitions of $name" }
        $end = $found[0].Index + $found[0].Length; $level = 1
        while ($level -gt 0 -and $end -lt $source.Length) {
            if ($source[$end] -eq '{') { $level++ } elseif ($source[$end] -eq '}') { $level-- }
            $end++
        }
        if ($level) { throw "$name does not end" }
        $source.Substring($found[0].Index, $end - $found[0].Index)
    }
}

function SliceBetween([string]$Text, [string]$StartMarker, [string]$EndMarker) {
    $a = $Text.IndexOf($StartMarker)
    if ($a -lt 0) { throw "Start marker not found: $StartMarker" }
    $b = $Text.IndexOf($EndMarker, $a)
    if ($b -lt 0) { throw "End marker not found: $EndMarker" }
    return $Text.Substring($a, $b - $a)
}

function Edit([string]$Text, [string]$Old, [string]$New) {
    if ($Text.Split(@($Old), [StringSplitOptions]::None).Count -ne 2) {
        throw "The mutation '$Mutation' does not find its line one time"
    }
    return $Text.Replace($Old, $New)
}

$mmioBar = (Body "$repo/driver/kmd/mmio.c" 'HasRegisterRange', 'MmioFindRegisterBarEx') -join "`n"
$doorbellBar = (Body "$repo/driver/kmd/gpumem.c" 'FindDoorbellBar') -join "`n"
$pspLayout = (Body "$repo/driver/kmd/psp.c" 'LayOut') -join "`n"
# Adapt LayOut for the 20-image synthetic test fixture without altering its logic.
$pspLayout = $pspLayout.Replace('BC250_PSP_FILES', 'SYNTH_PSP_FILES')
$pspLayout = $pspLayout.Replace('BC250_FW_COUNT', 'SYNTH_FW_COUNT')
$pspLayout = $pspLayout.Replace('BC250_FILE_COUNT', 'SYNTH_FW_COUNT')
$pspLayout = $pspLayout.Replace('bc250_fw_file_of(', 'SynthFileOf(')
$pspLayout = $pspLayout.Replace('bc250_fw_locate(', 'SynthFwLocate(')
$pspLayout = $pspLayout.Replace('bc250_fw_name(', 'SynthFwName(')
$pspLayout = $pspLayout.Replace('bc250_fw_file_name(', 'SynthFileName(')

# Splice the actual GC-family admission guard blocks from driver/kmd/wddm.c.
$createFn = @(Body "$repo/driver/kmd/wddm.c" 'Bc250WddmCreateContext')[0]
$submitFn = @(Body "$repo/driver/kmd/wddm.c" 'WddmSubmitUmdImpl')[0]
$virtFn = @(Body "$repo/driver/kmd/wddm.c" 'Bc250WddmSubmitCommandVirtualImpl')[0]

$createGuardBlock = SliceBetween $createFn '        ULONG gcVersion = (parent->Device->Profile != NULL)' '        umdStatus = UmdBlobParseContext('
$submitGuardBlock = SliceBetween $submitFn '    if (Device == NULL || Device->Profile == NULL || !Bc250UmdSubmitFamilySupported(' '    RtlZeroMemory(&ib, sizeof(ib));'
$stageCGateExpr = SliceBetween $virtFn '        device->Wddm != NULL && device->Profile != NULL &&' ' && KeGetCurrentIrql() <= APC_LEVEL'
$stageCGateExpr = $stageCGateExpr.Replace('device->Wddm != NULL && ', '')

$wddmGuards = @"
static NTSTATUS ProductionCreateContextGuard(const BC250_DEVICE* devIn, ULONG nodeOrdinal)
{
    struct parent_box { const BC250_DEVICE* Device; } parentBox = { devIn };
    struct parent_box* parent = &parentBox;
    struct ctx_box { ULONG NodeOrdinal; } ctxBox = { nodeOrdinal };
    struct ctx_box* pCreateContext = &ctxBox;
    BOOLEAN umd = FALSE;
    (void)umd; (void)pCreateContext;
$createGuardBlock
    return STATUS_SUCCESS;
}

static NTSTATUS ProductionSubmitUmdGuard(const BC250_DEVICE* Device, ULONG fenceId)
{
    struct sub_box { ULONG SubmissionFenceId; } subBox = { fenceId };
    struct sub_box* Submit = &subBox;
    (void)Submit;
$submitGuardBlock
    return STATUS_SUCCESS;
}

static int ProductionStageCFamilyGate(const BC250_DEVICE* device)
{
    return ($stageCGateExpr) ? 1 : 0;
}
"@

$pspShim = (Get-Content -Raw "$repo/driver/shim/bc250_psp.c").Replace("`r`n", "`n")
$guardHdr = (Get-Content -Raw "$repo/driver/kmd/umd_submit_guard.h").Replace("`r`n", "`n")
$memLimitsHdr = (Get-Content -Raw "$repo/driver/kmd/memory_limits.h").Replace("`r`n", "`n")
$capsDispatchHdr = (Get-Content -Raw "$repo/driver/kmd/umd_caps_dispatch.h").Replace("`r`n", "`n")

# Splice the actual VidMm system_limit selection from driver/kmd/vidmm.c.
$vidmmFn = @(Body "$repo/driver/kmd/vidmm.c" 'VidMmStartLayout')[0]
$vidmmSysLimitLine = SliceBetween $vidmmFn '    vm->Pte.system_limit = Device->DmaRemappingActive' '    // 64 KiB host pages'
$vidmmSysLimitFn = @"
static unsigned long long ProductionVidMmSystemLimit(int dmaRemappingActive, unsigned long long osLimit)
{
    struct { struct { unsigned long long system_limit; } Pte; } vmBox = { { 0ull } }, *vm = &vmBox;
    struct { int DmaRemappingActive; } devBox = { dmaRemappingActive }, *Device = &devBox;
    #define VidMmSystemLimit() (osLimit)
$vidmmSysLimitLine
    #undef VidMmSystemLimit
    return vm->Pte.system_limit;
}
"@

switch ($Mutation) {
    'bar2' { $doorbellBar = Edit $doorbellBar 'Bc250DoorbellLengthValid(d->u.Memory.Length)' '(d->u.Memory.Length == BC250_DOORBELL_LENGTH)' }
    'rlc-v24' {
        $pspShim = Edit $pspShim 'if (major != 2u || minor > 3u)' 'if (major != 2u || minor > 4u)'
        $pspShim = Edit $pspShim 'default: return -EINVAL;' 'default: min_header = (u32)sizeof(struct rlc_firmware_header_v2_3); break;'
    }
    'staging-overflow' { $pspShim = Edit $pspShim 'if (sz == 0u || sz > 0xFFFFF000u)' 'if (sz == 0u)' }
    'submit-family' { $guardHdr = Edit $guardHdr 'return gcVersion == BC250_IP_VERSION(10, 1, 3) ? 1 : 0;' 'return gcVersion != 0u ? 1 : 0;' }
    'wddm-guard' {
        $wddmGuards = Edit $wddmGuards 'if (!Bc250UmdContextAdmitted(gcVersion, 1))' 'if (0)'
        $wddmGuards = Edit $wddmGuards '!Bc250UmdSubmitFamilySupported(Device->Profile->GcVersion)' '0'
        $wddmGuards = Edit $wddmGuards 'Bc250UmdSubmitFamilySupported(device->Profile->GcVersion)' '1'
    }
    'vram-cap' { $memLimitsHdr = Edit $memLimitsHdr '#define BC250_VRAM_HW_ADDR_LIMIT  (1ull << 44)' '#define BC250_VRAM_HW_ADDR_LIMIT  (16ull << 30)' }
    'iommu-limit' {
        $memLimitsHdr = Edit $memLimitsHdr 'return dmaRemappingActive != 0 ? 0ull : osPhysicalLimit;' '(void)dmaRemappingActive; return osPhysicalLimit;'
        $vidmmSysLimitFn = Edit $vidmmSysLimitFn 'Device->DmaRemappingActive' '0'
    }
    'caps-family' { $capsDispatchHdr = Edit $capsDispatchHdr 'return BC250_UMD_CAPS_FAMILY_NONE;' 'return BC250_UMD_CAPS_FAMILY_GC_10_1_3;' }
}

$template = (Get-Content -Raw "$PSScriptRoot/hw_limits_test.c").Replace("`r`n", "`n")
$template = Edit $template '/* ACTUAL_MMIO_BAR */' $mmioBar
$template = Edit $template '/* ACTUAL_DOORBELL_BAR */' $doorbellBar
$template = Edit $template '/* ACTUAL_PSP_LAYOUT */' $pspLayout
$template = Edit $template '/* ACTUAL_WDDM_GUARDS */' $wddmGuards
$template = Edit $template '/* ACTUAL_VIDMM_SYSTEM_LIMIT */' $vidmmSysLimitFn

[IO.File]::WriteAllText("$Out/actual.c", $template)
[IO.File]::WriteAllText("$Out/bc250_psp.c", $pspShim)
[IO.File]::WriteAllText("$Out/umd_submit_guard.h", $guardHdr)
[IO.File]::WriteAllText("$Out/memory_limits.h", $memLimitsHdr)
[IO.File]::WriteAllText("$Out/umd_caps_dispatch.h", $capsDispatchHdr)

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk = "$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c"
$libs = "$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"
$env:INCLUDE = ''; $env:LIB = ''

$flags = '/nologo', '/TC', '/W4', '/WX', '/O2', '/MT', '/wd4201', '/wd4214'
if ($Mutation -ne 'none') { $flags += '/wd4189', '/wd4702', '/wd4101', '/wd4505' }
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" $flags `
    "/I$Out" "/I$repo\driver\kmd" "/I$repo\driver\contract" "/I$repo\driver\contract\third_party" "/I$repo\driver\contract\uapi-shim" "/I$repo\driver\shim\include" "/I$repo\driver\amdgpu-import" "/I$repo\third_party\linux-amdgpu" `
    "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/I$sdk\Include\10.0.26100.0\um" "/I$sdk\Include\10.0.26100.0\shared" `
    "/Fo$Out\" "/Fe$Out\hw_limits_test.exe" `
    "$Out\actual.c" "$Out\bc250_psp.c" "$repo\driver\shim\bc250_pte.c" "$repo\driver\shim\bc250_gart.c" "$repo\driver\kmd\umd_caps.c" `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" kernel32.lib
if ($LASTEXITCODE -ne 0) { throw 'hw_limits_test compile failed' }

$lines = @(& "$Out/hw_limits_test.exe")
$code = $LASTEXITCODE
$lines | Tee-Object "$Out/test.log"
if ($Mutation -eq 'none') { exit $code }
if ($code -eq 0 -or -not ($lines -match '^FAIL line')) { throw "The test passes without the rule '$Mutation'" }
"mutation ${Mutation}: caught"
exit 0
