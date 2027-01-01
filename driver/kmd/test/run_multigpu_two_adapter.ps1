# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host proof of concurrent two-adapter (BC-250 + Phoenix) KMD lifecycle and
# per-adapter state isolation, compiling spliced production KMD sources under
# both MSVC and clang-cl, plus 4 runtime negative controls.
#
#   pwsh -NoProfile -File driver\kmd\test\run_multigpu_two_adapter.ps1 -Root <workspace> -Out <dir> [-Mutation <name>]
param(
    [Parameter(Mandatory = $true)][string]$Root,
    [Parameter(Mandatory = $true)][string]$Out,
    [ValidateSet('none', 'smu-metrics-shared-refusal', 'amd-identity-shared-log', 'hang-stop-early', 'adapter-owner-single-lock')]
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

# 1. adapter_owner.c (strip #include lines)
$ownerRaw = (Get-Content -Raw "$repo/driver/kmd/adapter_owner.c").Replace("`r`n", "`n")
$ownerPart = ($ownerRaw -split "`n" | Where-Object { $_ -notmatch '^\s*#include\b' }) -join "`n"

# 2. fan.c unload list helpers + FanDriverUnload
$fanRaw = (Get-Content -Raw "$repo/driver/kmd/fan.c").Replace("`r`n", "`n")
$fanListPart = SliceBetween $fanRaw 'static LIST_ENTRY g_FanList;' 'static ULONG FanMsSince('
$fanUnloadPart = (Body "$repo/driver/kmd/fan.c" 'FanDriverUnload') -join "`n"
$fanPart = $fanListPart + "`n" + $fanUnloadPart

# 3. mmio.c accessors + MmioStart cyan gate block
$mmioAccessors = (Body "$repo/driver/kmd/mmio.c" 'InTable', 'MmioRead', 'MmioWrite', 'MmioDcnRead', 'MmioReadClockTsc') -join "`n"
$mmioStartFn = @(Body "$repo/driver/kmd/mmio.c" 'MmioStart')[0]
$mmioStartGateBlock = SliceBetween $mmioStartFn '        const BOOLEAN cyanMmio = Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)' '    // Independent of the Gart/Psp/Gfx/Ih chain above'
$mmioPart = @"
$mmioAccessors

static void ProductionMmioStartCyanGates(BC250_DEVICE* Device, ULONG regVal)
{
    #define GuardReadSetting(name, defVal) ((void)(name), (void)(defVal), regVal)
    {
$mmioStartGateBlock
    #undef GuardReadSetting
}
"@

# 4. smu_metrics.c (Initialize, Start, Stop, Sample)
$smuRaw = (Get-Content -Raw "$repo/driver/kmd/smu_metrics.c").Replace("`r`n", "`n")
$smuPart = SliceBetween $smuRaw '#define SMU_METRICS_SETTING' 'static BC250_SMU_METRICS_SNAP Snapshot('

# 5. amd_identity.c (lab flavour per-adapter log lines)
$amdIdRaw = (Get-Content -Raw "$repo/driver/kmd/amd_identity.c").Replace("`r`n", "`n")
$amdIdStart = $amdIdRaw.IndexOf('#ifdef AMDGPU_WDDM_LAB_FLAVOUR')
if ($amdIdStart -lt 0) { throw 'amd_identity.c lab block not found' }
$amdIdPart = $amdIdRaw.Substring($amdIdStart)

# 6. hang_lifecycle.h (copied locally so hang-stop-early mutation can edit it)
$hangHdr = (Get-Content -Raw "$repo/driver/kmd/hang_lifecycle.h").Replace("`r`n", "`n")

switch ($Mutation) {
    'smu-metrics-shared-refusal' {
        $smuPart = "static volatile LONG g_MutSmuRefused;`n" + $smuPart
        $smuPart = Edit $smuPart 'InterlockedCompareExchange(&m->Refused, 0, 0)' 'InterlockedCompareExchange(&g_MutSmuRefused, 0, 0)'
        $smuPart = Edit $smuPart 'InterlockedExchange(&m->Refused, 1)' 'InterlockedExchange(&g_MutSmuRefused, 1)'
    }
    'amd-identity-shared-log' {
        $amdIdPart = Edit $amdIdPart `
            "    if (LogLines == NULL || InterlockedCompareExchange(LogLines, 0, 0) >= AMD_IDENTITY_LOG_LINES)`n        return FALSE;`n    return Bc250LogFirst(InterlockedIncrement(LogLines), AMD_IDENTITY_LOG_LINES);" `
            "    static volatile LONG g_MutIdLines;`n    (void)LogLines;`n    return Bc250LogFirst(InterlockedIncrement(&g_MutIdLines), AMD_IDENTITY_LOG_LINES);"
    }
    'hang-stop-early' {
        $hangHdr = Edit $hangHdr 'if (lc->ActiveAdapters == 0u) {' 'if (lc->ActiveAdapters <= 1u) {'
    }
    'adapter-owner-single-lock' {
        $ownerPart = Edit $ownerPart 'if (clamped > BC250_ADAPTER_OWNER_SLOTS) clamped = BC250_ADAPTER_OWNER_SLOTS;' 'clamped = 1u;'
    }
}

[IO.File]::WriteAllText("$Out/hang_lifecycle.h", $hangHdr)
$prodInc = @"
/* Auto-generated spliced production KMD sources for multigpu_two_adapter_test.c */
$ownerPart

$fanPart

$mmioPart

$smuPart

$amdIdPart
"@
[IO.File]::WriteAllText("$Out/two_adapter_prod.inc", $prodInc)

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
if (-not $vs) { throw 'Visual Studio installation not found' }
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$cl = "$($msvc.FullName)\bin\Hostx64\x64\cl.exe"
$sdk = "$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c\Include\10.0.26100.0"
$lib = "$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"

$sources = @(
    "$PSScriptRoot\multigpu_two_adapter_test.c",
    "$repo\driver\kmd\amd_identity_policy.c",
    "$repo\driver\shim\bc250_pte.c",
    "$repo\driver\shim\bc250_gart.c",
    "$repo\driver\shim\bc250_cpu.c",
    "$repo\driver\shim\bc250_smu_metrics.c"
)

$incLocal = @(
    "/I$Out",
    "/I$repo\driver\kmd",
    "/I$repo\driver\contract",
    "/I$repo\driver\contract\third_party",
    "/I$repo\driver\contract\uapi-shim",
    "/I$repo\driver\shim\include",
    "/I$repo\driver\amdgpu-import",
    "/I$repo\third_party\linux-amdgpu"
)
$incSysMsvc = @(
    "/I$($msvc.FullName)\include",
    "/I$sdk\ucrt",
    "/I$sdk\shared",
    "/I$sdk\um"
)
$incSysClang = @(
    "/imsvc$($msvc.FullName)\include",
    "/imsvc$sdk\ucrt",
    "/imsvc$sdk\shared",
    "/imsvc$sdk\um"
)
$env:INCLUDE = ''; $env:LIB = ''

# 1. Build and run with MSVC (/W4 /WX)
$msvcFlags = '/nologo', '/TC', '/W4', '/WX', '/O2', '/MT', '/wd4201', '/wd4214', '/DAMDGPU_WDDM_LAB_FLAVOUR=1'
if ($Mutation -ne 'none') { $msvcFlags += '/wd4189', '/wd4702', '/wd4101', '/wd4505' }
& $cl $msvcFlags `
    @incLocal @incSysMsvc `
    "/Fo$Out\" "/Fe$Out\multigpu_two_adapter_msvc.exe" `
    @sources `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$lib\ucrt\x64" "/LIBPATH:$lib\um\x64" kernel32.lib
if ($LASTEXITCODE -ne 0) { throw 'MSVC build of multigpu_two_adapter_test failed' }

$lines = @(& "$Out\multigpu_two_adapter_msvc.exe")
$code = $LASTEXITCODE
$lines | Tee-Object "$Out/test-msvc.log"
if ($Mutation -ne 'none') {
    if ($code -eq 0 -or -not ($lines -match '^FAIL line')) {
        throw "The test passes without the rule '$Mutation'"
    }
    "mutation ${Mutation}: caught"
    exit 0
}
if ($code -ne 0) { exit $code }

# 2. Positive run also compiles and executes under clang-cl (-W4 -WX)
$clangCl = "$Root\toolchain\llvm-23.1.4-win64\bin\clang-cl.exe"
if (-not (Test-Path -LiteralPath $clangCl)) { throw "clang-cl not found at $clangCl" }
New-Item -ItemType Directory -Force "$Out\clang-obj" | Out-Null
& $clangCl /nologo --target=x86_64-pc-windows-msvc -fuse-ld=lld /TC /W4 /WX /O2 /MT /DAMDGPU_WDDM_LAB_FLAVOUR=1 `
    -Wno-unused-function -Wno-unused-parameter -Wno-missing-field-initializers `
    @incLocal @incSysClang `
    "/Fo$Out\clang-obj\" "/Fe$Out\multigpu_two_adapter_clang.exe" `
    @sources `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$lib\ucrt\x64" "/LIBPATH:$lib\um\x64" kernel32.lib
if ($LASTEXITCODE -ne 0) { throw 'clang-cl build of multigpu_two_adapter_test failed' }

$clangLines = @(& "$Out\multigpu_two_adapter_clang.exe")
$clangCode = $LASTEXITCODE
$clangLines | Tee-Object "$Out/test-clang.log"
exit $clangCode
