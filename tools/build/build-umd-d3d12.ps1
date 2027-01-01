# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# -Arch x86 builds the 32-bit shell for WoW64 processes (UserModeDriverNameWow) with vcvarsamd64_x86.bat (common.ps1),
# and runs every host gate below as an x86 program.
# -Lab builds the lab flavour (BD-167): the shell also reads AMDGPU_WDDM_D3D12_EXPERIMENT and AMDGPU_WDDM_DDI_TRACE
# from the environment, and its engine-ddi library (build-engine-ddi.ps1 -Lab) the trace and the entry path knobs
# BC250_ENTRY_*. Without it the shell is the release flavour, which has no lookup of those names (ddi-trace.h).
param([string]$OutputDir,[string]$VsInstall,[string]$MesaSource,[string]$VulkanInclude,[string]$EngineInclude,[ValidateSet('x64','x86')][string]$Arch='x64',
      # BD-166: the version resource this build writes into the file it ships, as its last step. -Version is the
      # package version (default: kmd_version of tools\release\release-sources.json), -Flavour the flavour of the
      # release this build is for. Without -Version nothing is stamped and the
      # build says so; the release reads every resource back before it ships.
      [string]$Version='',[ValidateSet('release','lab')][string]$Flavour='release',[switch]$Lab,
      [ValidateSet('clang-cl','msvc')][string]$Compiler='clang-cl',[string]$DdiInclude,[string]$ApiInclude, [string]$MsvcReason='',
    [ValidateRange(1, 256)][int]$Jobs = [Math]::Max(1, [Environment]::ProcessorCount - 4),
    # Keep compiler objects, test symbols and temporary libraries after a successful build.
    [switch]$KeepObjects)
# One flavour, two names: -Lab is BD-167's and -Flavour is BD-166's, and the release passes the one it knows.
# Without this line a caller that passes one knob alone ships a release-flavour binary stamped lab, or the reverse.
if ($Lab) { $Flavour = 'lab' } elseif ($Flavour -eq 'lab') { $Lab = $true }
$ErrorActionPreference='Stop'
. "$PSScriptRoot\common.ps1"
. "$PSScriptRoot\umd-compiler.ps1"
. "$PSScriptRoot\d3d12-build.ps1"
# Windows installer detection asks for elevation (a UAC prompt on the desktop of the build PC) before it starts a
# 32-bit exe without a manifest whose name holds "patch", "setup", "install" or "update". hosted-dispatch-test.exe
# below is one ("dis-patch"): the -Arch x86 build waited on two prompts on 2026-10-08. No host gate here needs
# elevation, so every child of this recipe starts as the invoker.
$env:__COMPAT_LAYER='RunAsInvoker'
$repo=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$root=Get-Bc250Root $repo
# Without -DdiInclude and -ApiInclude the shell and its engine-ddi library use the header roots of the release
# recipes (common.ps1, Get-Bc250D3D12HeaderRoots), so that both always compile against the same DDI headers.
$d3d12Headers=Get-Bc250D3D12HeaderRoots $root
if(!$DdiInclude){$DdiInclude=$d3d12Headers.Ddi}
if(!$ApiInclude){$ApiInclude=$d3d12Headers.Api}
# A release row gives every tree of the engine, Mesa and the Vulkan headers (-EngineInclude, -MesaSource and
# -VulkanInclude, from the row inputs). The defaults below are for a hand run, and each one names a tree the
# workspace really holds: the engine fork at the place engine-abi.json names first, its own Vulkan headers, and the
# Mesa fork checkout. Until 2026-12-28 two of them named trees that a cleanup had removed long before
# (scratch\m12\mesa-current-src, scratch\m15\vkd3d\khronos\...), and the engine one had a dead second choice.
if(!$EngineInclude -or !$VulkanInclude){
 $pin=Get-Content (Join-Path $repo 'driver\umd\d3d12\engine-ddi\engine-abi.json') -Raw|ConvertFrom-Json
 $places=@($pin.source_checkouts|ForEach-Object{Join-Path $root ("$_" -replace '/','\')})
 $engineCheckout=@($places|Where-Object{Test-Path -LiteralPath $_})|Select-Object -First 1
 if(!$engineCheckout){throw "no checkout of the engine fork in this workspace: $($places -join ', '); give -EngineInclude and -VulkanInclude"}
 if(!$EngineInclude){$EngineInclude=Join-Path $engineCheckout 'libs\ddi'}
 if(!$VulkanInclude){$VulkanInclude=Join-Path $engineCheckout ($pin.vulkan_headers_path -replace '/','\')}
}
if(!$MesaSource){$MesaSource=Join-Path $root 'mesa-wddm'}
if(!$OutputDir){$OutputDir=Join-Path $root 'scratch\build\d3d12-adapter'}
# Full paths: /d1trimfile below cuts each of these prefixes from the source paths the compiler sees.
$MesaSource=[IO.Path]::GetFullPath($MesaSource);$VulkanInclude=[IO.Path]::GetFullPath($VulkanInclude);$EngineInclude=[IO.Path]::GetFullPath($EngineInclude)
$OutputDir=[IO.Path]::GetFullPath($OutputDir)
$buildStarted=[DateTime]::UtcNow
New-Item -ItemType Directory -Force $OutputDir|Out-Null
$env:TEMP=$OutputDir;$env:TMP=$OutputDir
$engineSource=Split-Path -Parent (Split-Path -Parent $EngineInclude)
$engineBuild=Join-Path $OutputDir 'engine-ddi'
$engineArgs=@('-NoProfile','-File',"$PSScriptRoot\build-engine-ddi.ps1",'-OutputDir',$engineBuild,'-EngineSource',$engineSource,'-VulkanInclude',$VulkanInclude,'-Arch',$Arch)
# The library and the shell share one budget, including when -Jobs is one.
$engineJobs=[Math]::Max(1,[int][Math]::Floor(0.6*$Jobs))
$engineArgs+=@('-Compiler',$Compiler,'-Jobs',$engineJobs)
if (!$KeepObjects) { $engineArgs+='-ListObjects' }
if($DdiInclude){$engineArgs+=@('-DdiInclude',$DdiInclude)}
if($ApiInclude){$engineArgs+=@('-ApiInclude',$ApiInclude)}
if($MsvcReason){$engineArgs+=@('-MsvcReason',$MsvcReason)}
if($VsInstall){$engineArgs+=@('-VsInstall',$VsInstall)}
if($Lab){$engineArgs+='-Lab'}
$engineLib=Join-Path $engineBuild 'engine-ddi.lib'
$engine=[pscustomobject]@{Name='engine-ddi'; Exe='pwsh.exe'; Flags=$engineArgs; Jobs=$engineJobs}
$saved=Save-ProcessEnvironment
try {
 $env:TEMP=$OutputDir;$env:TMP=$OutputDir
 $null=Import-VsDevEnvironment -VsInstall $VsInstall -TempDir $OutputDir -Arch $Arch
  $compilerExe=Resolve-Bc250UmdCompiler $root $Compiler $MsvcReason $OutputDir $Arch
 $wdk=Join-Path $root 'toolchain\nuget\microsoft.windows.wdk.x64\c\Include\10.0.26100.0\um'
    # DDI-only headers may override the SDK/WDK while shared headers and tools stay pinned.
    if($DdiInclude){
        $DdiInclude=[IO.Path]::GetFullPath($DdiInclude)
        if(!(Test-Path -LiteralPath (Join-Path $DdiInclude 'd3d12umddi.h'))){throw 'DdiInclude lacks d3d12umddi.h'}
        Write-Host ("DDI header: "+$DdiInclude+" SHA256 "+(Get-FileHash (Join-Path $DdiInclude 'd3d12umddi.h')).Hash)
        if(Select-String -LiteralPath (Join-Path $DdiInclude 'd3d12umddi.h') -Pattern '^#define D3D12DDI_BUILD_VERSION_0119 ' -Quiet){
            & python -I "$PSScriptRoot\gen-ddi-ladder.py" --header (Join-Path $DdiInclude 'd3d12umddi.h') --check
            if($LASTEXITCODE){throw 'DDI member map differs from the selected header'}
        }
    }

 # /O2: the DLL and its host gates are optimised builds (until 2026-09-30 the line had no /O flag, so cl.exe
 # compiled at /Od; trial 164 attributed 4.3 ms/frame to scope bookkeeping alone).
 # /GL and /arch:AVX2 (the DLL links with /LTCG): restored 2026-10-10 by design decision, trial 171 corruption watched in the b29 lab acceptance.
 # /FC with /d1trimfile: __FILE__ and the anonymous-namespace names see the path below each tree only.
 $flags=@('/nologo','/std:c++20','/EHsc','/W4','/WX','/O2','/GL','/arch:AVX2',("/external:W" + $(if ($Arch -eq 'x86') { 1 } else { 0 })),'/MT','/DNOMINMAX','/Brepro','/Zi','/FC',"/d1trimfile:$repo","/d1trimfile:$MesaSource","/d1trimfile:$VulkanInclude","/d1trimfile:$EngineInclude","/external:I$VulkanInclude","/external:I$EngineInclude","/external:I$MesaSource\src","/external:I$MesaSource\src\util","/external:I$wdk","/external:I$wdk\..\shared", "/I$repo\driver\contract\third_party", "/I$repo\driver\contract\uapi-shim")
 if($Lab){$flags+='/DAMDGPU_WDDM_LAB_FLAVOUR=1'}
  if($DdiInclude){$flags=@("/external:I$DdiInclude")+$flags}
  if($ApiInclude){
      $ApiInclude=[IO.Path]::GetFullPath($ApiInclude)
      if(!(Test-Path -LiteralPath (Join-Path $ApiInclude 'd3d12.h'))){throw 'ApiInclude lacks d3d12.h'}
      Write-Host ("D3D12 API header: "+$ApiInclude+" SHA256 "+(Get-FileHash (Join-Path $ApiInclude 'd3d12.h')).Hash)
      $flags=@("/external:I$ApiInclude")+$flags
  }
  $dllFlags=$flags
  if($Compiler -eq 'clang-cl'){$dllFlags=ConvertTo-Bc250ClangFlags $flags $Arch @($repo,$MesaSource,$VulkanInclude,$EngineInclude)}
  $ltoLink=@(if($Compiler -eq 'msvc'){'/LTCG'})
 # BD-167: the release flavour compiles the shipped DLL with NDEBUG, so an assert() added to it later is gone from the
 # release and live in the lab build. Not in $flags: the host tests below check with assert() in both flavours.
 $shipped=@(if(-not $Lab){'/DNDEBUG'})
 Push-Location $OutputDir
 try {
  if($Compiler -eq 'clang-cl'){Test-Bc250ClangSdk $compilerExe $dllFlags $OutputDir}
  if(Test-Path amdgpu_wddm_d3d12.dll){
   $hash=(Get-FileHash amdgpu_wddm_d3d12.dll).Hash
   Copy-Item amdgpu_wddm_d3d12.dll "retained-$hash.dll"
  }
  $dllEntry=if($Arch -eq 'x86'){'Bc250UmdDllEntry@12'}else{'Bc250UmdDllEntry'}
  $adapter = New-Bc250AdapterBuild $compilerExe @dllFlags @shipped /LD /Fe:amdgpu_wddm_d3d12.dll "$repo\driver\umd\d3d12\adapter.cpp" "$repo\driver\umd\d3d12\adapter-caps.cpp" "$repo\driver\umd\d3d12\device-engine.cpp" "$repo\driver\umd\d3d12\hosted-dispatch.cpp" "$repo\driver\umd\d3d12\queue-engine.cpp" "$repo\driver\umd\d3d12\hosted-queue.cpp" "$repo\driver\umd\d3d12\heap-import.cpp" "$repo\driver\umd\d3d12\extended-features.cpp" "$repo\driver\umd\d3d12\native-queue-ddi.cpp" "$repo\driver\umd\d3d12\native-residency-ddi.cpp" "$repo\driver\umd\d3d12\native-tables.cpp" "$repo\driver\umd\common\umd-dll-entry.cpp" $engineLib /link /Brepro /DEBUG /OPT:REF /OPT:ICF '/PDBALTPATH:%_PDB%' @ltoLink /MAP:amdgpu_wddm_d3d12.map "/DEF:$repo\driver\umd\d3d12\amdgpu_wddm_d3d12.def" "/ENTRY:$dllEntry"
  # BD-332: the module line, the fault line and the handler's contract of process-witness.h (arm/remove, the line
  # bound, repeat suppression, the re-entrancy guard). The test opens a real sink through AMDGPU_WDDM_LOG, which
  # only the lab flavour reads directly, so it is built with that define when this build is the release flavour.
  $witnessFlags = @($dllFlags)
  if (-not $Lab) { $witnessFlags += '/DAMDGPU_WDDM_LAB_FLAVOUR=1' }
  $shell="$repo\driver\umd\d3d12"
  $countLookups="/FI$shell\lookup-test.h"
  # Compile the actual Present entry and its decision with host stand-ins for the engine.
  $tables=[IO.File]::ReadAllText("$shell\native-tables.cpp")
  $begin=$tables.IndexOf('HRESULT present_outputs(')
  $end=$tables.IndexOf('using Queue=D3D12DDI_COMMAND_QUEUE_FUNCS')
  if($begin -lt 0 -or $end -le $begin){throw 'Present entry boundaries changed'}
  $entry=$tables.Substring($begin,$end-$begin)
  if(!$entry.Contains('void APIENTRY present(')){throw 'Missing Present entry'}
  [IO.File]::WriteAllText("$OutputDir\present-body.inc",$entry)
  $modernDdi=$DdiInclude -and (Select-String -LiteralPath (Join-Path $DdiInclude 'd3d12umddi.h') -Pattern '^#define D3D12DDI_BUILD_VERSION_0119 ' -Quiet)
  $modernTests=@(@('modern-core-test','tests\modern-core-test.cpp'),@('ddi-modern-list-test','ddi-modern-list-test.cpp'))

  # Start the longest compile first. Run the tests in the original order once all builds pass.
  $tests = @(
   New-Bc250TestBuild $compilerExe @dllFlags /Fe:ddi-entry-test.exe "$repo\driver\umd\d3d12\ddi-entry-test.cpp"
   New-Bc250TestBuild $compilerExe @dllFlags /Fe:adapter-test.exe "$repo\driver\umd\d3d12\adapter-test.cpp"
   New-Bc250TestBuild cl.exe @flags /analyze /analyze:external- /Fe:memory-policy-test.exe "$repo\driver\umd\d3d12\memory-policy-test.cpp"
   New-Bc250TestBuild cl.exe @flags /analyze /analyze:external- /Fe:instance-policy-test.exe "$repo\driver\umd\d3d12\instance-policy-test.cpp"
   # FsrUpgrade: the escape the shell sends to the KMD (fsr-identity.h), against fake KMT entry points.
   New-Bc250TestBuild $compilerExe @dllFlags /Fe:fsr-identity-test.exe "$repo\driver\umd\d3d12\fsr-identity-test.cpp"
   New-Bc250TestBuild $compilerExe @witnessFlags /Fe:process-witness-test.exe "$repo\driver\umd\d3d12\process-witness-test.cpp"
   New-Bc250TestBuild $compilerExe @dllFlags /Fe:test-probe-adapter-select.exe "$repo\driver\umd\d3d12\test-probe-adapter-select.cpp" /link dxgi.lib
   New-Bc250TestBuild cl.exe @flags /Fe:instance-policy-probe.exe "$repo\driver\umd\d3d12\instance-policy-probe.cpp" /link dxgi.lib
   New-Bc250TestBuild cl.exe @flags /Fe:queue-context-test.exe "$repo\driver\umd\d3d12\queue-context-test.cpp"
   New-Bc250TestBuild cl.exe @flags "/I$repo\driver\contract\third_party" "/I$repo\driver\contract\uapi-shim" /Fe:queue-request-test.exe "$repo\driver\umd\d3d12\queue-request-test.cpp"
   New-Bc250TestBuild cl.exe @flags /Fe:fence-ddi-test.exe "$repo\driver\umd\d3d12\fence-ddi-test.cpp"
   New-Bc250TestBuild cl.exe @flags /Fe:allocation-test.exe "$repo\driver\umd\d3d12\allocation-test.cpp"
   # BD-075: the shared surface's two records as bytes on the wire. The contract header is the one reader and
   # writer for the kernel driver, both shells and the Mesa winsys, so its test takes no API header at all.
   New-Bc250TestBuild cl.exe @flags /analyze /analyze:external- /Fe:shared-surface-test.exe "$repo\driver\contract\test\shared-surface-test.cpp"
   New-Bc250TestBuild cl.exe @flags /Fe:allocation-request-test.exe "$repo\driver\umd\d3d12\allocation-request-test.cpp" "$repo\driver\kmd\umd_blob.c"
   New-Bc250TestBuild cl.exe @flags /Fe:paging-test.exe "$repo\driver\umd\d3d12\paging-test.cpp"
   New-Bc250TestBuild cl.exe @flags /Fe:ddi-experiment-test.exe "$repo\driver\umd\d3d12\ddi-experiment-test.cpp"
   New-Bc250TestBuild cl.exe @flags /Fe:replay-log-test.exe "$repo\driver\umd\d3d12\replay-log-test.cpp"
   New-Bc250TestBuild cl.exe @flags /Fe:residency-test.exe "$repo\driver\umd\d3d12\residency-test.cpp"
   New-Bc250TestBuild cl.exe @flags "/external:I$MesaSource\src\util" "/external:I$VulkanInclude" /Fe:adapter-query-scope-test.exe "$repo\driver\umd\d3d12\adapter-query-scope-test.cpp"
   New-Bc250TestBuild cl.exe @flags "/external:I$MesaSource\src\util" "/external:I$VulkanInclude" /Fe:host-contract-test.exe "$repo\driver\umd\d3d12\host-contract-test.cpp"
   New-Bc250TestBuild cl.exe @flags /Fe:hosted-instance-test.exe "$repo\driver\umd\d3d12\hosted-instance-test.cpp"
   New-Bc250TestBuild cl.exe @flags /Fe:hosted-dispatch-test.exe "$repo\driver\umd\d3d12\hosted-dispatch-test.cpp" "$repo\driver\umd\d3d12\hosted-dispatch.cpp"
   New-Bc250TestBuild cl.exe @flags /Fe:hosted-sparse-test.exe "$repo\driver\umd\d3d12\hosted-sparse-test.cpp" "$repo\driver\umd\d3d12\hosted-dispatch.cpp"
   New-Bc250TestBuild cl.exe @flags /analyze /analyze:external- /Fe:queue-engine-test.exe "$repo\driver\umd\d3d12\queue-engine-test.cpp" "$repo\driver\umd\d3d12\queue-engine.cpp" $engineLib
   # BD-133: the order of a copied Present against a dependency model of the GPU scheduler (no GPU).
   New-Bc250TestBuild cl.exe @flags /analyze /analyze:external- /Fe:present-copy-order-test.exe "$repo\driver\umd\d3d12\present-copy-order-test.cpp" "$repo\driver\umd\d3d12\queue-engine.cpp" $engineLib
   New-Bc250TestBuild cl.exe @flags /analyze /analyze:external- /Fe:hosted-queue-test.exe "$repo\driver\umd\d3d12\hosted-queue-test.cpp" "$repo\driver\umd\d3d12\hosted-queue.cpp" "$repo\driver\umd\d3d12\queue-engine.cpp" $engineLib
   # One device, several DDI threads at once: scopes, hosted callbacks and heap imports (no GPU).
   New-Bc250TestBuild cl.exe @flags /DAMDGPU_WDDM_D3D12_HOST_TEST /Fe:entry-concurrency-test.exe "$repo\driver\umd\d3d12\entry-concurrency-test.cpp" "$repo\driver\umd\d3d12\device-engine.cpp" "$repo\driver\umd\d3d12\adapter-caps.cpp" "$repo\driver\umd\d3d12\hosted-dispatch.cpp" "$repo\driver\umd\d3d12\hosted-queue.cpp" "$repo\driver\umd\d3d12\queue-engine.cpp" "$repo\driver\umd\d3d12\heap-import.cpp" $engineLib
   New-Bc250TestBuild cl.exe @flags $countLookups /Fe:heap-import-test.exe "$repo\driver\umd\d3d12\heap-import.cpp" "$repo\driver\umd\d3d12\heap-import-test.cpp"
   New-Bc250TestBuild cl.exe @flags /analyze /analyze:external- $countLookups /Fe:native-queue-ddi-test.exe "$repo\driver\umd\d3d12\extended-features.cpp" "$repo\driver\umd\d3d12\native-queue-ddi.cpp" "$repo\driver\umd\d3d12\native-queue-ddi-test.cpp" "$repo\driver\umd\d3d12\queue-engine.cpp" $engineLib
   New-Bc250TestBuild cl.exe @flags /analyze /analyze:external- /Fe:extended-features-test.exe "$repo\driver\umd\d3d12\extended-features.cpp" "$repo\driver\umd\d3d12\extended-features-test.cpp"
   New-Bc250TestBuild cl.exe @flags /analyze /analyze:external- /Fe:native-residency-ddi-test.exe "$repo\driver\umd\d3d12\native-residency-ddi.cpp" "$repo\driver\umd\d3d12\native-residency-ddi-test.cpp"
   if($modernDdi){
    foreach($test in $modernTests){
     New-Bc250TestBuild $compilerExe @dllFlags "/Fe:$($test[0]).exe" "$repo\driver\umd\d3d12\engine-ddi\$($test[1])"
    }
    # Application-specific driver state (CORE 0113): blob, identifier and the CreateDevice read (app-state-ddi.h).
    New-Bc250TestBuild $compilerExe @dllFlags /Fe:app-state-test.exe "$repo\driver\umd\d3d12\app-state-test.cpp"
   }
   New-Bc250TestBuild cl.exe @flags "/external:I$MesaSource\src\util" "/external:I$VulkanInclude" "/external:I$EngineInclude" /Fe:adapter-caps-probe.exe "$repo\driver\umd\d3d12\adapter-caps-probe.cpp" /link dxgi.lib
   New-Bc250TestBuild cl.exe @flags /analyze /analyze:external- /Fe:device-table-test.exe "$repo\driver\umd\d3d12\device-table-test.cpp" $engineLib
   New-Bc250TestBuild cl.exe @flags $countLookups "/I$OutputDir" /Fe:present-entry-test.exe "$shell\present-entry-test.cpp"
   New-Bc250TestBuild cl.exe @flags /analyze /analyze:external- /Fe:present-outputs-test.exe "$repo\driver\umd\d3d12\present-outputs-test.cpp"
   # The per-application MaxFrameLatency gate of Present: the ring, the poll loop and the counters.
   New-Bc250TestBuild cl.exe @flags /analyze /analyze:external- /Fe:frame-latency-test.exe "$repo\driver\umd\d3d12\frame-latency-test.cpp"
   New-Bc250TestBuild cl.exe @flags /analyze /analyze:external- /Fe:shell-core-ddi-test.exe "$repo\driver\umd\d3d12\shell-core-ddi-test.cpp"
   New-Bc250TestBuild cl.exe @flags /Fe:adapter-kmt-probe.exe "$repo\driver\umd\d3d12\adapter-kmt-probe.cpp" /link dxgi.lib gdi32.lib
  )
  # These compiles need only headers. Other tests link the engine library.
  $independent = @($tests | Where-Object { $_.Flags -notcontains $engineLib })
  $split = @($tests | Where-Object { $_.Flags -contains $engineLib } | ForEach-Object {
      Split-Bc250TestBuild $_ $engineLib
  })
  $units = @($adapter.Compile | Sort-Object { $_.Name -notlike '*\native-tables.cpp' } -Stable)
  $queue = @($units[0], $independent[0]) + $split.Compile + $units[1..($units.Count-1)] + $independent[1..($independent.Count-1)]
  Invoke-Bc250BuildBatch -Commands $queue -Jobs $Jobs -Producer $engine
  Invoke-Bc250BuildBatch -Commands $split.Link -Jobs $Jobs
  if(!(Test-Path -LiteralPath $engineLib)){throw 'Native engine-ddi library missing'}
  $linkArgs = $adapter.Link
  Invoke-Bc250UmdCompiler $compilerExe @linkArgs
  if($LASTEXITCODE){throw 'Adapter build failed'}
  # The runtime finds the shell by one export name, OpenAdapter12, on x64 and on x86 alike (the .def file keeps the
  # x86 stdcall decoration out of the name). The image's machine must be the one asked for.
  $exports=@(& dumpbin.exe /nologo /exports .\amdgpu_wddm_d3d12.dll|Where-Object{$_ -match '^\s+\d+\s+[0-9A-F]+\s+[0-9A-F]{8}\s+(\S+)'}|ForEach-Object{$Matches[1]})
  if(($exports -join ',') -ne 'OpenAdapter12'){throw "Shell exports '$($exports -join ',')', wanted exactly OpenAdapter12"}
  $machine=(& dumpbin.exe /nologo /headers .\amdgpu_wddm_d3d12.dll|Select-String 'machine \(') -join ' '
  $wantMachine=@{x64='8664 machine (x64)';x86='14C machine (x86)'}[$Arch]
  if(!$machine.Contains($wantMachine)){throw "Shell image is '$machine', wanted $wantMachine"}
  # Static C runtime, as the D3D11 shell's recipe checks it: a game's own older msvcp140.dll must not reach the shell.
  $crt=@(& dumpbin.exe /nologo /dependents .\amdgpu_wddm_d3d12.dll|Where-Object{$_ -match '^\s+(msvcp|vcruntime|concrt|ucrtbase|api-ms-win-crt-)\S*\.dll\s*$'})
  if($crt.Count){throw ('Shell imports a dynamic C/C++ runtime: '+(($crt|ForEach-Object{$_.Trim()}) -join ', '))}

  # The recent-launch record that the adapter's CreateDevice notes (gate G-RG).
  & "$PSScriptRoot\test-umd-recent-launch.ps1" -OutputDir (Join-Path $OutputDir 'quality\recent-launch') -VsInstall $VsInstall -Arch $Arch
  # The per-application graphics settings that CreateDevice and Present read.
  & "$PSScriptRoot\test-umd-app-settings.ps1" -OutputDir (Join-Path $OutputDir 'quality\app-settings') -VsInstall $VsInstall -Arch $Arch
  # The diagnostic sink of every shell and engine: the switch, the timed recording and its bounds (stdio-log.h).
  & "$PSScriptRoot\test-umd-stdio-log.ps1" -OutputDir (Join-Path $OutputDir 'quality\stdio-log') -VsInstall $VsInstall -Arch $Arch

  Invoke-HostTest .\adapter-test.exe 'Adapter tests' (Join-Path $OutputDir 'amdgpu_wddm_d3d12.dll')
  Invoke-HostTest .\memory-policy-test.exe 'Memory policy query tests'
  Invoke-HostTest .\instance-policy-test.exe 'Instance policy query tests'
  Invoke-HostTest .\fsr-identity-test.exe 'FSR identity tests'
  Invoke-HostTest .\process-witness-test.exe 'Process witness tests'
  Invoke-HostTest .\test-probe-adapter-select.exe 'Probe adapter selector tests'
  # Built only: the probe asks the adapter's software key and belongs on the target.
  & .\instance-policy-probe.exe --help
  if($LASTEXITCODE){throw 'Instance policy probe help failed'}
  Invoke-HostTest .\queue-context-test.exe 'Queue context tests'
  Invoke-HostTest .\queue-request-test.exe 'Queue request tests'
  Invoke-HostTest .\fence-ddi-test.exe 'Fence DDI tests'
  Invoke-HostTest .\allocation-test.exe 'Allocation ownership tests'
  Invoke-HostTest .\shared-surface-test.exe 'Shared surface contract tests'
  Invoke-HostTest .\allocation-request-test.exe 'Allocation request tests'
  Invoke-HostTest .\paging-test.exe 'Paging tests'
  Invoke-HostTest .\ddi-experiment-test.exe 'Experiment source tests'
  Invoke-HostTest .\replay-log-test.exe 'Replay log tests'
  Invoke-HostTest .\residency-test.exe 'Residency tests'
  Invoke-HostTest .\adapter-query-scope-test.exe 'Adapter query scope tests'
  Invoke-HostTest .\host-contract-test.exe 'Host contract tests'
  Invoke-HostTest .\hosted-instance-test.exe 'Hosted instance tests'
  Invoke-HostTest .\hosted-dispatch-test.exe 'Hosted dispatch tests'
  Invoke-HostTest .\hosted-sparse-test.exe 'Hosted sparse tests'
  Invoke-HostTest .\queue-engine-test.exe 'Queue engine tests'
  Invoke-HostTest .\present-copy-order-test.exe 'Present copy order tests'
  Invoke-HostTest .\hosted-queue-test.exe 'Hosted queue tests'
  Invoke-HostTest .\entry-concurrency-test.exe 'Entry concurrency tests'
  Invoke-HostTest .\heap-import-test.exe 'heap-import tests'
  Invoke-HostTest .\heap-import-test.exe 'heap-import with scan-out off' @('--scanout-off')
  Invoke-HostTest .\native-queue-ddi-test.exe 'native-queue-ddi tests'
  Invoke-HostTest .\extended-features-test.exe 'extended-features tests'
  Invoke-HostTest .\native-residency-ddi-test.exe 'native-residency-ddi tests'
  Invoke-HostTest .\ddi-entry-test.exe 'DDI entry scope tests'
  if($modernDdi){
   foreach($test in $modernTests){
    Invoke-HostTest ".\$($test[0]).exe" "Modern DDI adapter test: $($test[0])"
   }
   Invoke-HostTest .\app-state-test.exe 'Application-specific driver state tests'
  }
  & .\adapter-caps-probe.exe --help
  if($LASTEXITCODE){throw 'Adapter caps probe help failed'}
  Invoke-HostTest .\device-table-test.exe 'Device table composition tests'
  Invoke-HostTest .\present-entry-test.exe 'Present entry tests'
  Invoke-HostTest .\present-outputs-test.exe 'Present outputs tests'
  Invoke-HostTest .\frame-latency-test.exe 'Frame latency tests'
  Invoke-HostTest .\shell-core-ddi-test.exe 'Shell core DDI tests'
  & .\adapter-kmt-probe.exe --help
  if($LASTEXITCODE){throw 'Adapter KMT probe help failed'}
 } finally {Pop-Location}
} finally {Restore-ProcessEnvironment $saved}
# BD-166: the shipped file carries its version resource from this build, the step that knows what it produced.
Set-Bc250VersionStamp -Repo $repo -Files @((Join-Path $OutputDir 'amdgpu_wddm_d3d12.dll')) -Names @('amdgpu_wddm_d3d12.dll') `
    -Version $Version -Flavour $Flavour
& "$PSScriptRoot\test-umd-dll-entry.ps1" -UmdPath (Join-Path $OutputDir 'amdgpu_wddm_d3d12.dll') -ExportName 'OpenAdapter12' `
    -OutputDir (Join-Path $OutputDir 'quality\umd-dll-entry') -VsInstall $VsInstall -Arch $Arch -Compiler $Compiler -MsvcReason $MsvcReason -SmokeOnly
'{0}  amdgpu_wddm_d3d12.dll' -f (Get-FileHash -LiteralPath (Join-Path $OutputDir 'amdgpu_wddm_d3d12.dll')).Hash
# The library is still needed until the last link. Preserve the files of a failed
# build, including failures in the host checks or the version stamp.
if (!$KeepObjects) {
    $files = @(
        'amdgpu_wddm_d3d12.lib'
        if ($Compiler -eq 'clang-cl') { 'clang-sdk-probe.obj','umd-compiler-sdk-test.obj' }
        Get-Bc250BuildObjects $tests
        foreach ($unit in $adapter.Compile) {
            [IO.Path]::GetFileNameWithoutExtension($unit.Name) + '.obj'
        }
        foreach ($item in (Get-Content -LiteralPath (Join-Path $engineBuild 'engine-objects.txt'))) {
            "engine-ddi\$item"
        }
    )
    Remove-Bc250BuildObjects $OutputDir $files $buildStarted
}
Write-Host 'Adapter caps linked; functional device tables and deployment remain separate gates.'
