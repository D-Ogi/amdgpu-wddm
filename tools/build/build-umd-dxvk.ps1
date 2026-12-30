# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# -Lab builds the lab flavour (BD-167): the shell also reads AMDGPU_WDDM_D3D11_EXPERIMENT from the environment.
# Without it the shell is the release flavour, which has no lookup of that name (ddi-experiment.h).
param([Parameter(Mandatory)][string]$DxvkSource, [string]$OutputDir, [string]$VsInstall, [ValidateSet('x64', 'x86')][string]$Arch = 'x64', [string]$EnginePath, [string]$IcdPath,
      # BD-166: the version resource this build writes into the file it ships, as its last step. -Version is the
      # package version (default: kmd_version of tools\release\release-sources.json), -Flavour the flavour of the
      # release this build is for. Without -Version nothing is stamped and the
      # build says so; the release reads every resource back before it ships.
      [string]$Version = '', [ValidateSet('release', 'lab')][string]$Flavour = 'release', [switch]$Lab,
      [ValidateSet('clang-cl','msvc')][string]$Compiler='clang-cl',[string]$MsvcReason='')
# One flavour, two names: -Lab is BD-167's and -Flavour is BD-166's, and the release passes the one it knows.
if ($Lab) { $Flavour = 'lab' } elseif ($Flavour -eq 'lab') { $Lab = $true }
# BD-167: the release flavour compiles the shell with NDEBUG, so an assert() added to it later is gone from the
# release and live in the lab build.
$flavourDefine=@(if ($Lab) { '/DAMDGPU_WDDM_LAB_FLAVOUR=1' } else { '/DNDEBUG' })
$ErrorActionPreference='Stop'
. "$PSScriptRoot\common.ps1"
. "$PSScriptRoot\umd-compiler.ps1"
$repo=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
# The compute H.264 decoder is in the lab flavour only (ddi-video-decode-compute.cpp), so the release shell does not
# contain the code that claims the profile.
$h264Decode=Get-Bc250H264DecodeSources $repo -Lab:$Lab
$root=Get-Bc250Root $repo
$DxvkSource=[IO.Path]::GetFullPath($DxvkSource)
if (-not $OutputDir) { $OutputDir=Join-Path $root 'scratch\build\umd-dxvk' }
$OutputDir=[IO.Path]::GetFullPath($OutputDir)
New-Item -ItemType Directory -Force $OutputDir | Out-Null
$env:TEMP=$OutputDir; $env:TMP=$OutputDir
if ([bool]$EnginePath -ne [bool]$IcdPath) { throw 'Supply both EnginePath and IcdPath for pair admission' }
if ($EnginePath) {
    & "$PSScriptRoot\test-umd-engine-pair.ps1" -DxvkSource $DxvkSource -OutputDir (Join-Path $OutputDir 'quality\engine-pair') -VsInstall $VsInstall -Arch $Arch -EnginePath $EnginePath -IcdPath $IcdPath
}

# The error contract of the DDI entries. A void-return entry that reports a status its reference page does
# not allow loses the device on purpose (BD-071), so this source gate runs before anything is built. The
# reference is named here, so the cross-check against the Microsoft pages cannot quietly drop out.
$ddiReference = Join-Path $root 'ref\ddi-display\d3d10umddi.md'
& python "$repo\tools\quality\ddi_error_policy.py" --sources "$repo\driver\umd\dxvk" --reference $ddiReference
if ($LASTEXITCODE -ne 0) { throw 'DDI error policy gate failed' }
# And the gate's own negative controls: each one reintroduces a defect it must refuse, BD-071 included.
& python "$repo\tools\quality\ddi_error_policy_mutants.py" --sources "$repo\driver\umd\dxvk" --reference $ddiReference
if ($LASTEXITCODE -ne 0) { throw 'DDI error policy mutation controls failed' }
# BD-099: the WDDM 2.2 and DXGI 1.6.1 tables are built by copying the table below them and replacing what
# changed. This gate reads the WDK headers and states that every other entry is inherited unchanged.
& python "$repo\tools\quality\ddi_table_versions.py" --sources "$repo\driver\umd\dxvk" --kits "$root\toolchain\nuget"
if ($LASTEXITCODE -ne 0) { throw 'DDI table version gate failed' }
# Deferred-error state and session cleanup must pass for this ABI1.4 shell.
& "$PSScriptRoot\test-umd-engine-session.ps1" -DxvkSource $DxvkSource -OutputDir (Join-Path $OutputDir 'quality\engine-session') -VsInstall $VsInstall -Arch $Arch
# Device-table ABI and capability behavior are promotion gates, not optional
# manual checks. Run before producing a deployable shell DLL.
& "$PSScriptRoot\test-umd-ddi-draw.ps1" -DxvkSource $DxvkSource -OutputDir (Join-Path $OutputDir 'quality\ddi-table') -VsInstall $VsInstall -Arch $Arch -Flavour $Flavour
# The host tests of the shell's parts against the DXVK source of this build (G1, 2026-11-25: no gate ran them). They
# take the build's own -DxvkSource, the pinned engine row: an older checkout does not have the engine ABI of the
# shell (test-umd-device-owner needs IBc250DxvkDevice5). Three of them take -Arch and build for both architectures;
# the other six compile x64 flags only (Get-Bc250HostTestFlags ... 'x64'), so they run once, with the x64 build.
# A runner reports a failure by a throw, which stops this build; it never exits with a code, so there is no
# $LASTEXITCODE to read here - the exit code after one of these calls is that of the last compiler or test the
# runner ran, and the runner already checked it.
# The arguments go through a hashtable splat, which carries the parameter names. An array splat passes its elements
# positionally, so @('-Arch',$Arch) bound the string '-Arch' to the first free positional parameter: for the
# runners that take -Arch that is -Arch itself, and its ValidateSet refused the call before the test ran.
# Every row states its arch flag. common.ps1 sets Set-StrictMode -Version 3.0, under which a row that left the flag
# out threw "the property arch cannot be found" instead of reading as false.
$dxvkHostTests=@(
    @{n='test-umd-engine-modules';arch=$true},        @{n='test-umd-engine-resource';arch=$true},
    @{n='test-umd-adapter-caps';arch=$false},         @{n='test-umd-image-memory';arch=$false},
    @{n='test-umd-surface-allocation';arch=$false},   @{n='test-umd-device-owner';arch=$false},
    @{n='test-umd-input-layout';arch=$false},         @{n='test-umd-hosted-instance';arch=$false},
    @{n='test-umd-vblank-pacer';arch=$true})
foreach ($t in $dxvkHostTests) {
    if (-not $t.arch -and $Arch -ne 'x64') { continue }
    $arguments=@{DxvkSource=$DxvkSource; OutputDir=(Join-Path $OutputDir "quality\$($t.n)"); VsInstall=$VsInstall}
    if ($t.arch) { $arguments.Arch=$Arch }
    & "$PSScriptRoot\$($t.n).ps1" @arguments
}
# The recent-launch record that the adapter's CreateDevice notes (gate G-RG).
& "$PSScriptRoot\test-umd-recent-launch.ps1" -OutputDir (Join-Path $OutputDir 'quality\recent-launch') -VsInstall $VsInstall -Arch $Arch
# The UMD logging provider: map, unmap and rundown events of the kernel allocation of each resource (BD-373).
& "$PSScriptRoot\test-umd-etw.ps1" -DxvkSource $DxvkSource -OutputDir (Join-Path $OutputDir 'quality\umd-etw') -VsInstall $VsInstall -Arch $Arch
# The per-application graphics settings that the adapter and the Present path read.
& "$PSScriptRoot\test-umd-app-settings.ps1" -OutputDir (Join-Path $OutputDir 'quality\app-settings') -VsInstall $VsInstall -Arch $Arch
$saved=Save-ProcessEnvironment
try {
    $env:TEMP=$OutputDir; $env:TMP=$OutputDir
    $null=Import-VsDevEnvironment -VsInstall $VsInstall -TempDir $OutputDir -Arch $Arch
    $compilerExe=Resolve-Bc250UmdCompiler $root $Compiler $MsvcReason $OutputDir $Arch
    $dllFlags=@('/nologo','/std:c++20','/EHsc','/W4','/WX','/O2','/GL','/arch:AVX2','/external:W0','/MT','/Brepro','/Zi','/FC',"/d1trimfile:$repo","/d1trimfile:$DxvkSource",'/DNOMINMAX','/DWIN32_LEAN_AND_MEAN','/DVK_USE_PLATFORM_WIN32_KHR')
    if($Compiler -eq 'clang-cl'){$dllFlags=ConvertTo-Bc250ClangFlags $dllFlags $Arch @($repo,$DxvkSource)}
    # BD-268: objects with fixed names in obj\, a copy of the .def file there, and the paths of the build out of the PDB
    # (Get-Bc250ReproducibleFlags). Without /Fo the objects were temporary files with random names, so every build of
    # one commit, in the same directory too, gave another PDB GUID and PE timestamp.
    $repro=Get-Bc250ReproducibleFlags $Compiler
    New-Item -ItemType Directory -Force (Join-Path $OutputDir 'obj') | Out-Null
    Copy-Item -LiteralPath "$repo\driver\umd\dxvk\amdgpu_wddm_d3d11.def" -Destination (Join-Path $OutputDir 'obj\amdgpu_wddm_d3d11.def') -Force
    $ltoLink=@(if($Compiler -eq 'msvc'){'/LTCG'})
    $wdk=Join-Path $root 'toolchain\nuget\microsoft.windows.wdk.x64\c\Include\10.0.26100.0\um'
    $includes=@("/external:I$wdk", "/external:I$wdk\..\shared", "/external:I$DxvkSource\src", "/external:I$DxvkSource\include\vulkan\include", "/external:I$DxvkSource\include\spirv\include", "/external:I$DxvkSource\subprojects\dxbc-spirv", "/external:I$repo\driver\contract\third_party", "/external:I$repo\driver\contract\uapi-shim")
    Push-Location $OutputDir
    try {
        if($Compiler -eq 'clang-cl'){Test-Bc250ClangSdk $compilerExe ($dllFlags+$includes) $OutputDir}
        # /Brepro on both the compiler and the linker. Without it the PE carries a build timestamp, and
        # then the SHA-256 of the shell names a build moment instead of the sources it came from: two
        # builds of one commit differ in four bytes. A release that identifies its payload by hash needs
        # the hash to follow the code (BD-071 review). /FC with /d1trimfile: the shell's __FILE__ strings
        # held the absolute path of the tree that built it, so two trees of one commit gave two images;
        # now they hold the path below the repository or below the DXVK tree only.
        # /Zi with /DEBUG below: the shipped shell gets a PDB, which the release archives beside the candidate
        # and the manifest names by GUID and age. Measured on the D3D12 shell: the code is not recompiled, the
        # debug directory grows by one CodeView record and the addresses after it move (BUILD-rc5.md).
        # /O2 /GL /arch:AVX2, with /LTCG at the link: the flags of the D3D12 shell. Until tester.31 the line had no
        # /O flag, so cl.exe compiled every DDI handler of the shell at /Od (tester.31rc4: 3.15 home-space spills of
        # the first argument per KiB of code, the D3D12 shell 0.09). The D3D12 shell had the same gap until
        # 2026-09-30, when trial 164 put 4.3 ms per frame on its scope bookkeeping alone.
        $dllEntry=if($Arch -eq 'x86'){'Bc250UmdDllEntry@12'}else{'Bc250UmdDllEntry'}
        Invoke-Bc250UmdCompiler $compilerExe @dllFlags @($repro.Compile) @flavourDefine @includes @($h264Decode.Includes) /LD /Foobj\ /Fe:amdgpu_wddm_d3d11.dll "$repo\driver\umd\dxvk\engine-session.cpp" "$repo\driver\umd\dxvk\engine-memory-log.cpp" "$repo\driver\umd\dxvk\engine-modules.cpp" "$repo\driver\umd\dxvk\ddi-adapter.cpp" "$repo\driver\umd\dxvk\hosted-instance.cpp" "$repo\driver\umd\dxvk\runtime-bridge.cpp" "$repo\driver\umd\dxvk\device-owner.cpp" "$repo\driver\umd\dxvk\runtime-surface.cpp" "$repo\driver\umd\dxvk\runtime-engine-resource.cpp" "$repo\driver\umd\dxvk\runtime-surface-allocation.cpp" "$repo\driver\umd\dxvk\runtime-texture.cpp" "$repo\driver\umd\dxvk\runtime-image-memory.cpp" "/Tp$repo\driver\kmd\dcn_translate.c" "$repo\driver\umd\dxvk\ddi-draw.cpp" "$repo\driver\umd\dxvk\ddi-raster.cpp" "$repo\driver\umd\dxvk\ddi-shader.cpp" "$repo\driver\umd\dxvk\ddi-sampler.cpp" "$repo\driver\umd\dxvk\ddi-fixed-state.cpp" "$repo\driver\umd\dxvk\ddi-blend.cpp" "$repo\driver\umd\dxvk\ddi-resource.cpp" "$repo\driver\umd\dxvk\ddi-buffer-binding.cpp" "$repo\driver\umd\dxvk\ddi-transfer.cpp" "$repo\driver\umd\dxvk\ddi-map.cpp" "$repo\driver\umd\dxvk\ddi-rtv.cpp" "$repo\driver\umd\dxvk\ddi-dsv.cpp" "$repo\driver\umd\dxvk\ddi-uav.cpp" "$repo\driver\umd\dxvk\ddi-output.cpp" "$repo\driver\umd\dxvk\ddi-srv.cpp" "$repo\driver\umd\dxvk\ddi-flush.cpp" "$repo\driver\umd\dxvk\ddi-table.cpp" "$repo\driver\umd\dxvk\ddi-wddm2.cpp" "$repo\driver\umd\dxvk\ddi-wddm22.cpp" "$repo\driver\umd\dxvk\ddi-wddm26.cpp" "$repo\driver\umd\dxvk\ddi-present.cpp" "$repo\driver\umd\dxvk\ddi-dxgi-resources.cpp" "$repo\driver\umd\dxvk\ddi-blt.cpp" "$repo\driver\umd\dxvk\ddi-clear-view.cpp" "$repo\driver\umd\dxvk\ddi-video.cpp" "$repo\driver\umd\dxvk\ddi-video-decode.cpp" "$repo\driver\umd\dxvk\ddi-video-decode-compute.cpp" "$repo\driver\umd\dxvk\ddi-device-create.cpp" "$repo\driver\umd\dxvk\ddi-query.cpp" "$repo\driver\umd\dxvk\ddi-lifecycle.cpp" "$repo\driver\umd\dxvk\ddi-format.cpp" "$repo\driver\umd\dxvk\ddi-resource-status.cpp" "$repo\driver\umd\dxvk\ddi-input-layout.cpp" "$repo\driver\umd\dxvk\input-layout.cpp" "$repo\driver\umd\dxvk\engine-input-layout.cpp" "$repo\driver\umd\dxvk\umd-etw.cpp" "$repo\driver\umd\dxvk\umd-entry.cpp" "$repo\driver\umd\common\umd-dll-entry.cpp" @($h264Decode.Sources) /link /Brepro /DEBUG /OPT:REF /OPT:ICF @ltoLink @($repro.Link) '/PDBALTPATH:%_PDB%' '/DEF:obj\amdgpu_wddm_d3d11.def' "/ENTRY:$dllEntry"
        if ($LASTEXITCODE -ne 0) { throw 'UMD compilation failed' }
        & dumpbin.exe /nologo /exports .\amdgpu_wddm_d3d11.dll
        if ($LASTEXITCODE -ne 0) { throw 'UMD export inspection failed' }
        # The UMD runs inside every game. A game that ships an older msvcp140.dll beside its exe hands that module to
        # each DLL importing it by name, and a std::mutex built by newer STL headers then faults in its _Mtx_lock
        # (Rise of the Tomb Raider's CreateDevice). The shell links the CRT statically, as the engines and the D3D12
        # shell do; this gate keeps it that way.
        $deps = & dumpbin.exe /nologo /dependents .\amdgpu_wddm_d3d11.dll
        if ($LASTEXITCODE -ne 0) { throw 'UMD dependency inspection failed' }
        $crt = @($deps | Where-Object { $_ -match '^\s+(msvcp|vcruntime|concrt|ucrtbase|api-ms-win-crt-)\S*\.dll\s*$' })
        if ($crt.Count) { throw ('UMD imports a dynamic C/C++ runtime: ' + (($crt | ForEach-Object { $_.Trim() }) -join ', ')) }
        Write-Host 'Build only: no configuration, engine or ICD is installed or selected.' 
    } finally { Pop-Location }
} finally { Restore-ProcessEnvironment $saved }
# BD-166: the shipped file carries its version resource from this build, the step that knows what it produced.
Set-Bc250VersionStamp -Repo $repo -Files @((Join-Path $OutputDir 'amdgpu_wddm_d3d11.dll')) -Names @('amdgpu_wddm_d3d11.dll') `
    -Version $Version -Flavour $Flavour
# The entry points of the file this build produced, on its final bytes (G1: no gate ran this runner). It runs after
# the version stamp, so it reads the bytes this build ships, not an intermediate file.
& "$PSScriptRoot\test-umd-entry.ps1" -DxvkSource $DxvkSource -UmdPath (Join-Path $OutputDir 'amdgpu_wddm_d3d11.dll') `
    -OutputDir (Join-Path $OutputDir 'quality\umd-entry') -VsInstall $VsInstall -Arch $Arch
& "$PSScriptRoot\test-umd-dll-entry.ps1" -UmdPath (Join-Path $OutputDir 'amdgpu_wddm_d3d11.dll') -ExportName 'OpenAdapter10_2' `
    -OutputDir (Join-Path $OutputDir 'quality\umd-dll-entry') -VsInstall $VsInstall -Arch $Arch -Compiler $Compiler -MsvcReason $MsvcReason
'{0}  amdgpu_wddm_d3d11.dll' -f (Get-FileHash -LiteralPath (Join-Path $OutputDir 'amdgpu_wddm_d3d11.dll')).Hash




