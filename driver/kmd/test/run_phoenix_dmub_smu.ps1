# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\phoenix-dmub-smu",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [string]$PhoenixLib = '',
    [string]$LinuxAsicReg = '',
    [switch]$Mutations
)
# Host test suite for Phoenix DCN 3.1.4 DMUB Inbox1 (CW4), MP1 VBIOSSMC
# display clock helpers, and multi-pipe register/IH definitions.
# Compiles and runs under BOTH clang-cl /W4 /WX and MSVC cl.exe /W4 /WX
# against real nagi_phoenix.lib, with optional -Mutations verifying 4 real
# negative controls against production code copies.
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
foreach ($hdr in @(
    (Join-Path $LinuxAsicReg 'dcn\dcn_3_1_4_offset.h'),
    (Join-Path $LinuxAsicReg 'dcn\dcn_3_1_4_sh_mask.h'),
    (Join-Path $LinuxAsicReg 'mp\mp_13_0_5_offset.h'),
    (Join-Path $LinuxAsicReg '..\ivsrcid\dcn\irqsrcs_dcn_1_0.h')
)) {
    if (-not (Test-Path $hdr)) { throw "Required Linux v7.3 header not found: $hdr" }
}

if (-not $PhoenixLib) {
    $phxBuildOut = Join-Path $Out 'phxlib'
    & python -I -B (Join-Path $repo 'driver\phoenix\tools\build_phoenix_lib.py') --root $Root --out $phxBuildOut
    if ($LASTEXITCODE -ne 0) { throw "build_phoenix_lib.py failed ($LASTEXITCODE)" }
    $PhoenixLib = Join-Path $phxBuildOut 'nagi_phoenix.lib'
}
if (-not (Test-Path $PhoenixLib)) { throw "nagi_phoenix.lib not found at $PhoenixLib" }

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$bin = Join-Path $msvc.FullName 'bin\Hostx64\x64'
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$libs = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'
$llvmDir = Get-ChildItem (Join-Path $Root 'toolchain') -Directory -Filter 'llvm-*-win64' -ErrorAction SilentlyContinue |
    Sort-Object Name | Select-Object -Last 1
if (-not $llvmDir) { throw 'clang-cl toolchain directory (llvm-*-win64) not found' }
$clang = Join-Path $llvmDir.FullName 'bin\clang-cl.exe'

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
$libPaths = @(
    "/LIBPATH:$($msvc.FullName)\lib\x64",
    "/LIBPATH:$libs\ucrt\x64",
    "/LIBPATH:$libs\um\x64"
)

# 1. Build & run clang-cl /W4 /WX binary against real nagi_phoenix.lib.
& $clang /nologo /TC /std:c11 /W4 /WX /clang:-Wall /clang:-Wextra /clang:-Wno-unused-function /O2 /MT `
    /DPHX_CHECK_LINUX_HEADERS @incClang `
    "/Fo$Out\phoenix_dmub_smu_test_clang.obj" /c "$PSScriptRoot\phoenix_dmub_smu_test.c"
if ($LASTEXITCODE -ne 0) { throw 'clang-cl compile failed' }
& (Join-Path $bin 'link.exe') /nologo "/OUT:$Out\phoenix_dmub_smu_test_clang.exe" @libPaths `
    "$Out\phoenix_dmub_smu_test_clang.obj" $PhoenixLib
if ($LASTEXITCODE -ne 0) { throw 'clang-cl link failed' }

# 2. Build & run MSVC cl.exe /W4 /WX binary against real nagi_phoenix.lib.
& (Join-Path $bin 'cl.exe') /nologo /TC /std:c11 /W4 /WX /wd4201 /wd4127 /O2 /MT `
    /DPHX_CHECK_LINUX_HEADERS @incMsvc `
    "/Fo$Out\phoenix_dmub_smu_test_msvc.obj" /c "$PSScriptRoot\phoenix_dmub_smu_test.c"
if ($LASTEXITCODE -ne 0) { throw 'MSVC compile failed' }
& (Join-Path $bin 'link.exe') /nologo "/OUT:$Out\phoenix_dmub_smu_test_msvc.exe" @libPaths `
    "$Out\phoenix_dmub_smu_test_msvc.obj" $PhoenixLib
if ($LASTEXITCODE -ne 0) { throw 'MSVC link failed' }

. "$PSScriptRoot\host_native.ps1"
Invoke-NativeStep "$Out\phoenix_dmub_smu_test_clang.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Invoke-NativeStep "$Out\phoenix_dmub_smu_test_msvc.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

# 3. Optional source-level negative/mutation controls (4 real mutations).
if ($Mutations) {
    $mutDir = Join-Path $Out 'mutations'
    New-Item -ItemType Directory -Force $mutDir | Out-Null
    $dmubSrcOrig = Get-Content -Raw -LiteralPath (Join-Path $repo 'driver\phoenix\svc\nagi_phx_svc_dmub.c')
    $regsOrig = Get-Content -Raw -LiteralPath (Join-Path $repo 'driver\kmd\phoenix_dcn314_regs.h')
    $phxDir = Join-Path $repo 'driver\phoenix'
    $staged = Join-Path (Split-Path -Parent $PhoenixLib) 'staged_linux73'
    if (-not (Test-Path $staged)) {
        throw "Mutations require staged_linux73 next to $PhoenixLib"
    }
    $amdRoot = Join-Path $staged 'drivers\gpu\drm\amd'
    $amdSubdirs = @(
        'include/asic_reg', 'include', 'amdgpu', 'pm/inc', 'pm/swsmu', 'pm/swsmu/inc',
        'pm/swsmu/inc/pmfw_if', 'pm/swsmu/smu13', 'pm/swsmu/smu14', 'acp/include',
        'display', 'display/include', 'display/modules/inc', 'display/dc',
        'display/dc/inc', 'display/dc/inc/hw', 'display/dc/dml', 'display/dc/dml/dcn314',
        'display/dc/dml/calcs', 'display/dc/dsc', 'display/dc/hwss', 'display/dc/sspl',
        'display/dc/dml2_0', 'display/dmub', 'display/dmub/inc',
        'display/amdgpu_dm', 'amdkfd', 'ras/ras_mgr', 'ras/rascore', 'ras/core',
        'pm/powerplay/inc', 'pm/powerplay/smumgr', 'pm/powerplay/hwmgr', 'pm/legacy-dpm'
    )
    $dmubIncs = @(
        "/I$phxDir\include",
        "/I$phxDir\svc",
        "/imsvc$phxDir\compat",
        "/imsvc$phxDir\compat\fwd",
        "/imsvc$staged\include"
    ) + ($amdSubdirs | ForEach-Object { "/imsvc$amdRoot\$($_ -replace '/', '\')" }) + @(
        "/imsvc$staged\include\uapi"
    )
    $objcopy = Join-Path $llvmDir.FullName 'bin\llvm-objcopy.exe'
    $redefMap = Join-Path (Split-Path -Parent $PhoenixLib) 'redefine_syms.txt'

    function Invoke-DmubMutation([string]$Name, [string]$MutatedDmubSrc, [string]$MutatedRegs, [string]$ExpectPattern, [switch]$ExpectCompileFail) {
        $d = Join-Path $mutDir $Name
        New-Item -ItemType Directory -Force $d | Out-Null
        if ($MutatedRegs) {
            [IO.File]::WriteAllText((Join-Path $d 'phoenix_dcn314_regs.h'), $MutatedRegs)
        }
        $testObj = Join-Path $d 'test.obj'
        $testExe = Join-Path $d 'test.exe'
        $compileArgs = @(
            '/nologo', '/TC', '/std:c11', '/W4', '/WX', '/clang:-Wno-unused-function', '/O2', '/MT',
            '/DPHX_CHECK_LINUX_HEADERS'
        )
        if ($MutatedRegs) { $compileArgs += "/I$d" }
        $compileArgs += $incClang
        $compileArgs += @("/Fo$testObj", '/c', "$PSScriptRoot\phoenix_dmub_smu_test.c")
        $cOut = (& $clang @compileArgs 2>&1) -join "`n"
        if ($ExpectCompileFail) {
            if ($LASTEXITCODE -eq 0) {
                throw "MUTATION FAILED ($Name): expected compile-time static_assert failure but compiled cleanly!"
            }
            if ($cOut -notmatch $ExpectPattern) {
                throw "MUTATION FAILED ($Name): compile failed for unexpected reason:`n$cOut"
            }
            Write-Host "  MUTATION PASS ($Name): caught at compile time ($ExpectPattern)"
            return
        }
        if ($LASTEXITCODE -ne 0) {
            throw "MUTATION SETUP ERROR ($Name): test compile failed unexpectedly:`n$cOut"
        }
        $linkInputs = @($testObj)
        if ($MutatedDmubSrc) {
            $mutC = Join-Path $d 'mut_dmub.c'
            [IO.File]::WriteAllText($mutC, $MutatedDmubSrc)
            $mutRawObj = Join-Path $d 'mut_dmub_raw.obj'
            $mutObj = Join-Path $d 'mut_dmub.obj'
            $mOut = (& $clang /nologo /c /TC /kernel /GS- /O2 /Zp8 /GF /Gy /Brepro `
                -mno-avx -mno-avx2 -mno-avx512f -mno-x87 -Wno-everything `
                /D__KERNEL__ /DLITTLEENDIAN_CPU /DCONFIG_DRM_AMD_DC /DCONFIG_DRM_AMD_DC_FP /DBUILD_FEATURE_TIMING_SYNC=0 `
                @dmubIncs "/Fo$mutRawObj" $mutC 2>&1) -join "`n"
            if ($LASTEXITCODE -ne 0) {
                throw "MUTATION SETUP ERROR ($Name): mutated DMUB compile failed unexpectedly:`n$mOut"
            }
            & $objcopy "--redefine-syms=$redefMap" $mutRawObj $mutObj
            if ($LASTEXITCODE -ne 0) { throw "Mutation $Name objcopy failed" }
            $linkInputs += $mutObj
        }
        $linkInputs += $PhoenixLib
        $lOut = (& (Join-Path $bin 'link.exe') /nologo /FORCE:MULTIPLE "/OUT:$testExe" @libPaths @linkInputs 2>&1) -join "`n"
        if ($LASTEXITCODE -ne 0) {
            throw "MUTATION SETUP ERROR ($Name): link failed unexpectedly:`n$lOut"
        }
        $rOut = (& $testExe 2>&1) -join "`n"
        if ($LASTEXITCODE -eq 0) {
            throw "MUTATION FAILED ($Name): suite passed despite injected defect!"
        }
        if ($rOut -notmatch $ExpectPattern) {
            throw "MUTATION FAILED ($Name): runtime failed without expected pattern '$ExpectPattern':`n$rOut"
        }
        Write-Host "  MUTATION PASS ($Name): caught at runtime (matched '$ExpectPattern', rc=$LASTEXITCODE)"
    }

    Write-Host '=== Running 4 source-level mutation checks ==='
    # Mutation 1: skip VRAM read-back flush before writing DMCUB_INBOX1_WPTR.
    $m1 = $dmubSrcOrig.Replace('rc = io->ring_read64(io->ctx, wptr, flush_buf);', 'rc = NAGI_PHX_OK;')
    if ($m1 -eq $dmubSrcOrig) { throw 'Mutation 1 anchor not found' }
    Invoke-DmubMutation 'skip_readback_flush' $m1 '' 'FAIL: DMUB_STRICT_ORDER_WRITE_FLUSH_WPTR_POLL'

    # Mutation 2: wrong VBIOS subtype on SET_PIXEL_CLOCK.
    $m2 = $dmubSrcOrig.Replace('cmd.set_pixel_clock.header.sub_type = DMUB_CMD__VBIOS_SET_PIXEL_CLOCK;',
                               'cmd.set_pixel_clock.header.sub_type = DMUB_CMD__VBIOS_DIGX_ENCODER_CONTROL;')
    if ($m2 -eq $dmubSrcOrig) { throw 'Mutation 2 anchor not found' }
    Invoke-DmubMutation 'wrong_vbios_subtype' $m2 '' 'FAIL: DMUB_ENC_SET_PCLK_SUBTYPE_2'

    # Mutation 3: wrong DIG multi-pipe stride (caught by compile-time static_assert).
    $m3 = $regsOrig.Replace('#define BC250_PHX_DCN314_DIG_STRIDE                        0x0100u',
                            '#define BC250_PHX_DCN314_DIG_STRIDE                        0x0104u')
    if ($m3 -eq $regsOrig) { throw 'Mutation 3 anchor not found' }
    Invoke-DmubMutation 'wrong_dig_stride' '' $m3 'dig_stride' -ExpectCompileFail

    # Mutation 4: ignore SMU timeout (return OK instead of ERR_TIMEOUT).
    $m4 = $regsOrig.Replace('return BC250_PHX_SMU_TX_ERR_TIMEOUT;',
                            '*OutResp91 = BC250_PHX_VBIOSSMC_RESULT_OK; return BC250_PHX_SMU_TX_OK;')
    if ($m4 -eq $regsOrig) { throw 'Mutation 4 anchor not found' }
    Invoke-DmubMutation 'ignore_smu_timeout' '' $m4 'FAIL: SMU_POSTWAIT_BOUNDED_TIMEOUT'
    Write-Host 'ALL 4 MUTATIONS CAUGHT!'
}

exit 0
