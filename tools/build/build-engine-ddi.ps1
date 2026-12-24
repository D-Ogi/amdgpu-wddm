# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Builds and checks driver/umd/d3d12/engine-ddi on the development PC. Nothing here touches unit A.
#
#   0. Engine ABI pin: bc250_vkd3d_engine.h is included by path from the vkd3d-proton fork checkout (-EngineSource,
#      libs/ddi), and its SHA-256 must equal header_sha256 in engine-ddi/engine-abi.json. The Vulkan headers come from
#      the same checkout (khronos/Vulkan-Headers/include) unless -VulkanInclude says otherwise.
#   1. Header gate: engine-ddi-header-test.cpp (static layout checks of the boundary), built and run; and
#      tests\raytracing-tier12-header-test.cpp, the checks of raytracing-tier12.h against d3d12.h of Agility SDK
#      1.619.6 and d3d12umddi.h of WDK 10.0.28000 (toolchain\nuget), built and run for -Arch. Both are built with the
#      explicit compiler of the library (-Compiler, clang-cl 23.1.4 by default).
#   2. Native library engine-ddi.lib, as the shell's DLL links it: no harness macro, /analyze. Its symbols must contain
#      no harness_ entry point; native-policy-test.exe must see EnginePrivateTest refused and both tables filled,
#      caps-test.exe must pass the GetCaps checks against its stub engine, and pipeline-stream-test.exe,
#      release-gate-test.exe, borrowed-release-test.exe and replay-test.exe the pipeline subobject stream, the release
#      gate, the log line of a release of borrowed memory and the deferred command-list replay against fake engine
#      objects.
#   With -NativeOnly the script stops here, and it needs no engine DLL and no GPU.
#   3. Harness library (AMDGPU_WDDM_ENGINE_DDI_HARNESS) and engine-ddi-harness.exe, which plays the runtime and the
#      shell against the real engine DLL on this PC's GPU (Vulkan loader, first hardware adapter unless -Adapter).
#   4. Runs, unless -NoRun: the engine DLL's SHA-256 must equal the engine_dll_sha256 that engine-abi.json pins
#      for -Flavour (release or lab, BD-167; tools/build/engine_abi.py selects it, so neither flavour's DLL can
#      pass the other's run, and a flavour with no DLL pinned yet stops the run); caps-test.exe
#      --engine (query_adapter_caps on the real engine), then the harness, and the harness again with
#      --deferred-replay (every device context replays its lists' engine calls on workers); with -Vvl a further
#      harness run under the Khronos validation layer (toolchain\vvl) with synchronization validation, which must
#      report no message and must show the loader line that inserts the layer (the witness that "no message" is not
#      "no layer").
# D3D12 headers: -DdiInclude (d3d12umddi.h) and -ApiInclude (d3d12.h); without them, the roots of the release recipes
# (common.ps1, Get-Bc250D3D12HeaderRoots). The 26100 headers alone cannot compile the library.
# Any failed step fails the script. Output goes to <workspace>\scratch\build\d3d12-engine-ddi unless -OutputDir.
param(
    [string]$OutputDir,
    [string]$VsInstall,
    # The vkd3d-proton fork checkout at the commit engine-abi.json names (read only; nothing is built there);
    # default: source_checkout of engine-abi.json.
    [string]$EngineSource,
    # Vulkan-Headers include directory (vulkan/vulkan_core.h); default: the one in -EngineSource.
    [string]$VulkanInclude,
    # The engine DLL the runs load; default: engine_dll in engine_dll_dir of engine-abi.json.
    [string]$EngineDll,
    # Explicit ABI input for candidate validation; the default remains the tracked engine-abi.json.
    # Header and flavour-specific DLL hash checks apply to either input.
    [string]$EngineAbiPin,
    # Substring of the DXGI adapter description to run on.
    [string]$Adapter,
    [switch]$Vvl,
    # Build only.
    [switch]$NoRun,
    # Steps 0 to 2 only: the static library the shell links, and its host tests.
    [switch]$NativeOnly,
    # Target architecture: x86 builds the library of the 32-bit (WoW64) shell with vcvarsamd64_x86.bat (common.ps1).
    [ValidateSet('x64', 'x86')][string]$Arch = 'x64',
    # Which of the two engine DLLs of one source line the runs load (BD-167): the release flavour reads no
    # diagnostic variable and has no statistics, the lab flavour keeps both. engine-abi.json pins one DLL per
    # flavour and architecture (-Arch) and engine_abi.py selects it, so a lab DLL can never pass a release run.
    [ValidateSet('release', 'lab')][string]$Flavour = 'release',
    # The lab flavour (BD-167; build-umd-d3d12.ps1 -Lab passes it): the library also reads AMDGPU_WDDM_DDI_TRACE and
    # the entry path knobs (BC250_ENTRY_*). Without it, the release flavour, which has no lookup of those names.
    [switch]$Lab,
    [ValidateSet('clang-cl','msvc')][string]$Compiler='clang-cl',
    [string]$DdiInclude, [string]$ApiInclude, [string]$MsvcReason=''
)
# One flavour, two names: -Lab is BD-167's and -Flavour is BD-166's, and the release passes the one it knows.
# Without this line a caller that passes one knob alone ships a release-flavour binary stamped lab, or the reverse.
if ($Lab) { $Flavour = 'lab' } elseif ($Flavour -eq 'lab') { $Lab = $true }
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\common.ps1"
. "$PSScriptRoot\umd-compiler.ps1"
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$root = Get-Bc250Root $repo
$src = Join-Path $repo 'driver\umd\d3d12\engine-ddi'
$pinPath = if ($EngineAbiPin) { [IO.Path]::GetFullPath($EngineAbiPin) } else { Join-Path $src 'engine-abi.json' }
$pinSha = (Get-FileHash -Algorithm SHA256 -LiteralPath $pinPath).Hash
$selector = Join-Path $PSScriptRoot 'engine_abi.py'
$selected = & python -I $selector --pin $pinPath --flavour $Flavour --arch $Arch 2>&1
if ($LASTEXITCODE -ne 0) { throw "${pinPath}: no $Flavour pin ($selector): $($selected -join ' ')" }
$pin = $selected -join "`n" | ConvertFrom-Json
if (-not $OutputDir) { $OutputDir = Join-Path $root 'scratch\build\d3d12-engine-ddi' }
# Default locations under the workspace root, from the pin: the fork checkout and the engine DLL's build directory.
if (-not $EngineSource) { $EngineSource = Join-Path $root ($pin.source_checkout -replace '/', '\') }
if (-not $VulkanInclude) { $VulkanInclude = Join-Path $EngineSource ($pin.vulkan_headers_path -replace '/', '\') }
if (-not $EngineDll) { $EngineDll = Join-Path (Join-Path $root ($pin.engine_dll_dir -replace '/', '\')) $pin.engine_dll }
$OutputDir = [IO.Path]::GetFullPath($OutputDir)
# Full paths: /d1trimfile below cuts these prefixes from the source paths the compiler sees.
$EngineSource = [IO.Path]::GetFullPath($EngineSource); $VulkanInclude = [IO.Path]::GetFullPath($VulkanInclude)

# Step 0: the pinned engine header, included by path.
$engineHeader = Join-Path $EngineSource ($pin.header_path -replace '/', '\')
if (-not (Test-Path -LiteralPath $engineHeader)) { throw "engine header $engineHeader does not exist (-EngineSource)" }
$rawHeader = [IO.File]::ReadAllText($engineHeader, [Text.UTF8Encoding]::new($false)) -replace "`r`n", "`n"
$headerSha = ([BitConverter]::ToString([Security.Cryptography.SHA256]::HashData([Text.UTF8Encoding]::new($false).GetBytes($rawHeader))) -replace '-', '')
if ($headerSha -ne $pin.header_sha256) {
    throw "engine header $engineHeader has SHA-256 $headerSha; engine-abi.json pins $($pin.header_sha256) (ABI $($pin.abi_version) $($pin.header_revision), commit $($pin.commit))"
}
$EngineInclude = Split-Path -Parent $engineHeader
if (-not (Test-Path -LiteralPath (Join-Path $VulkanInclude 'vulkan\vulkan_core.h'))) { throw "$VulkanInclude has no vulkan\vulkan_core.h" }
Write-Host "engine ABI $($pin.abi_version) $($pin.header_revision): $engineHeader (SHA-256 $headerSha)"

# Object files are named after the source's leaf, so no two sources here may share one.
$libSources = @('context.cpp', 'caps.cpp', 'queue.cpp', 'commands.cpp', 'markers.cpp', 'resources.cpp', 'descriptors.cpp',
                'root-signature.cpp', 'pipelines.cpp', 'graphics.cpp', 'queries.cpp', 'tiles.cpp', 'state-objects.cpp', 'state-object-shell.cpp', 'generic-programs.cpp',
                'work-graphs.cpp', 'replay.cpp', 'pso-async.cpp', 'slab-pool.cpp', 'entry.cpp', 'shader-container\shader-container.cpp', 'shader-container\dxil-metadata.cpp',
                'shared-resource.cpp') | ForEach-Object { Join-Path $src $_ }
$harnessSources = @(Get-ChildItem -LiteralPath (Join-Path $src 'tests') -Filter '*.cpp' |
    Where-Object { $_.Name -like 'harness*.cpp' -or $_.Name -like 'test-*.cpp' } | ForEach-Object FullName)

New-Item -ItemType Directory -Force $OutputDir | Out-Null
[ordered]@{
    engine_abi_pin = $pinPath
    engine_abi_pin_sha256 = $pinSha
    engine_flavour = $Flavour
    selected_pin = $pin
} | ConvertTo-Json -Depth 16 | Set-Content (Join-Path $OutputDir 'engine-abi-selection.json')
$saved = Save-ProcessEnvironment
try {
    $env:TEMP = $OutputDir; $env:TMP = $OutputDir
    $null = Import-VsDevEnvironment -VsInstall $VsInstall -TempDir $OutputDir -Arch $Arch
    $compilerExe=Resolve-Bc250UmdCompiler $root $Compiler $MsvcReason $OutputDir $Arch
    $wdk = Join-Path $root 'toolchain\nuget\microsoft.windows.wdk.x64\c\Include\10.0.26100.0\um'
    # DDI-only headers may override the SDK/WDK while shared headers and tools stay pinned. Without -DdiInclude and
    # -ApiInclude the build uses the roots of the release recipes (common.ps1, Get-Bc250D3D12HeaderRoots).
    $d3d12Headers = Get-Bc250D3D12HeaderRoots $root
    if (-not $DdiInclude) { $DdiInclude = $d3d12Headers.Ddi }
    if (-not $ApiInclude) { $ApiInclude = $d3d12Headers.Api }
    if($DdiInclude){
        $DdiInclude=[IO.Path]::GetFullPath($DdiInclude)
        if(!(Test-Path -LiteralPath (Join-Path $DdiInclude 'd3d12umddi.h'))){throw 'DdiInclude lacks d3d12umddi.h'}
        Write-Host ("DDI header: "+$DdiInclude+" SHA256 "+(Get-FileHash (Join-Path $DdiInclude 'd3d12umddi.h')).Hash)
    }
    if($ApiInclude){
        $ApiInclude=[IO.Path]::GetFullPath($ApiInclude)
        if(!(Test-Path -LiteralPath (Join-Path $ApiInclude 'd3d12.h'))){throw 'ApiInclude lacks d3d12.h'}
        Write-Host ("D3D12 API header: "+$ApiInclude+" SHA256 "+(Get-FileHash (Join-Path $ApiInclude 'd3d12.h')).Hash)
    }

    # /O2: the library holds the hot per-draw DDIs (draw, submit, descriptor copy, barriers) and compiled at the
    # default /Od until now, while the shell around it was already optimised. No /GL here: the harness-symbol
    # gate below reads the library with dumpbin, which cannot read /GL objects. /FC with /d1trimfile: __FILE__ and
    # the anonymous-namespace names see the path below each tree only, so the place of a tree is not in the image.
    $flags = @('/nologo', '/std:c++20', '/EHsc', '/W4', '/WX', '/O2', ("/external:W" + $(if ($Arch -eq 'x86') { 1 } else { 0 })), '/MT', '/DNOMINMAX', '/Zi',
        '/Brepro', '/FC', "/d1trimfile:$repo", "/d1trimfile:$EngineSource", "/d1trimfile:$VulkanInclude",
               "/external:I$wdk", "/external:I$wdk\..\shared", "/external:I$VulkanInclude", "/external:I$EngineInclude",
               "/external:I$repo\driver\contract\third_party", "/external:I$repo\driver\contract\uapi-shim", "/I$src")
    if ($Lab) { $flags += '/DAMDGPU_WDDM_LAB_FLAVOUR=1' }
    # raytracing-tier12.h names values and layouts that the 26100 headers lack, and checks them against the headers
    # that have them only where those headers are on the include path. This step puts them there: d3d12.h of Agility
    # SDK 1.619.6 and d3d12umddi.h of WDK 10.0.28000 (its um directory; the 26100 shared headers serve both), the
    # roots of Get-Bc250D3D12HeaderRoots whatever -DdiInclude and -ApiInclude select. Both are required, so the checks
    # run in every build of the library.
    $rt12Api = $d3d12Headers.Api
    $rt12Ddi = $d3d12Headers.Ddi
    foreach ($h in @((Join-Path $rt12Api 'd3d12.h'), (Join-Path $rt12Ddi 'd3d12umddi.h'))) {
        if (-not (Test-Path -LiteralPath $h)) { throw "raytracing tier 1.2 header test: $h does not exist" }
    }
    $rt12Flags = @('/nologo', '/std:c++20', '/EHsc', '/W4', '/WX', '/MT', '/DNOMINMAX', '/Brepro', '/FC', "/d1trimfile:$repo",
                   '/external:W0', "/external:I$rt12Api", "/external:I$rt12Ddi", "/external:I$wdk\..\shared", "/I$src")
    $sm610Api = Join-Path $root 'toolchain\nuget\microsoft.direct3d.d3d12.1.621.0\build\native\include'
    foreach ($h in @((Join-Path $sm610Api 'd3d12.h'), (Join-Path $rt12Ddi 'd3d12umddi.h'))) {
        if (-not (Test-Path -LiteralPath $h)) { throw "sm610 agility 1.621 header test: $h does not exist" }
    }
    $sm610Flags = @('/nologo', '/std:c++20', '/EHsc', '/W4', '/WX', '/MT', '/DNOMINMAX', '/Brepro', '/FC', "/d1trimfile:$repo",
                    '/external:W0', "/external:I$sm610Api", "/external:I$rt12Ddi", "/external:I$wdk\..\shared", "/I$src")
    if($DdiInclude){$flags=@("/external:I$DdiInclude")+$flags}
    if($ApiInclude){$flags=@("/external:I$ApiInclude")+$flags}
    $nativeFlags=$flags
    if($Compiler -eq 'clang-cl'){$nativeFlags=ConvertTo-Bc250ClangFlags $flags $Arch @($repo,$EngineSource,$VulkanInclude)}
    # The test is user-mode code like the library, so the same explicit compiler builds it. /external:I comes before
    # the %INCLUDE% roots in the search order, so d3d12.h of the Agility SDK hides the one of the 26100 SDK.
    if($Compiler -eq 'clang-cl'){$rt12Flags=ConvertTo-Bc250ClangFlags $rt12Flags $Arch @($repo)}
    if($Compiler -eq 'clang-cl'){$sm610Flags=ConvertTo-Bc250ClangFlags $sm610Flags $Arch @($repo)}
    $harnessFlag = '/DAMDGPU_WDDM_ENGINE_DDI_HARNESS'

    # A native step's verdict is its exit code. Windows PowerShell 5.1 turns every stderr line of a native command
    # under 2>&1 into an ErrorRecord, and the script-wide 'Stop' made the first one terminating (NativeCommandError)
    # although the step had passed. 'Continue' is local to this function and the step's scriptblock. Native stderr
    # lines (a RemoteException, in 5.1 and pwsh alike) are printed as text in order with stdout; any other error
    # record, such as a command that does not exist, still fails the step.
    function Invoke-Step([string]$Name, [scriptblock]$Body) {
        Write-Host "== $Name"
        $ErrorActionPreference = 'Continue'
        $global:LASTEXITCODE = 0
        & $Body 2>&1 | ForEach-Object {
            if ($_ -isnot [Management.Automation.ErrorRecord]) { $_ }
            elseif ($_.Exception -is [Management.Automation.RemoteException]) { "$_" }
            else { throw "$Name failed: $_" }
        } | Out-Host
        $code = $global:LASTEXITCODE
        if ($code) { throw "$Name failed ($code)" }
    }

    Push-Location $OutputDir
    try {
        if($Compiler -eq 'clang-cl'){Test-Bc250ClangSdk $compilerExe $nativeFlags $OutputDir}
        foreach ($d in @('native', 'harness', 'analysis')) { New-Item -ItemType Directory -Force (Join-Path $OutputDir $d) | Out-Null }

        Invoke-Step 'header gate build' {
            Invoke-Bc250UmdCompiler $compilerExe @nativeFlags /Fo:native\ /Fd:native\ /Fe:engine-ddi-header-test.exe `
                (Join-Path $src 'engine-ddi-header-test.cpp')
        }
        Invoke-Step 'header gate' { & .\engine-ddi-header-test.exe }
        Invoke-Step 'Stream Output actual-source admission fixture' {
            & python (Join-Path $PSScriptRoot '..\quality\test_so_admission_source.py')
            if ($LASTEXITCODE) { throw 'Stream Output extraction controls failed' }
            & python -I (Join-Path $PSScriptRoot '..\quality\so_admission_source_test.py') `
                --source (Join-Path $src 'generic-programs.cpp') --output 'native\so-admission-test.cpp'
        }
        Invoke-Step 'Stream Output admission host test build' {
            Invoke-Bc250UmdCompiler $compilerExe @nativeFlags /Fo:native\ /Fd:native\ `
                /Fe:so-admission-test.exe 'native\so-admission-test.cpp'
        }
        Invoke-Step 'Stream Output admission host test' { & .\so-admission-test.exe }
        Invoke-Step 'raytracing tier 1.2 header test build' {
            Write-Host "Compiler: $compilerExe"
            if($Compiler -eq 'clang-cl'){Invoke-Bc250UmdCompiler $compilerExe @($rt12Flags -like '--target=*') `
                --version}
            Invoke-Bc250UmdCompiler $compilerExe @rt12Flags /Fo:native\ /Fd:native\ `
                /Fe:raytracing-tier12-header-test.exe (Join-Path $src 'tests\raytracing-tier12-header-test.cpp')
        }
        Invoke-Step 'raytracing tier 1.2 header test' { & .\raytracing-tier12-header-test.exe }
        Invoke-Step 'sm610 agility 1.621 header test build' {
            Invoke-Bc250UmdCompiler $compilerExe @sm610Flags /Fo:native\ /Fd:native\ `
                /Fe:sm610-agility621-header-test.exe (Join-Path $src 'tests\sm610-agility621-header-test.cpp')
        }
        Invoke-Step 'sm610 agility 1.621 header test' { & .\sm610-agility621-header-test.exe }

        Invoke-Step 'generic DXIL signature oracle' {
            & "$PSScriptRoot\build-generic-signature-test.ps1" -OutputDir (Join-Path $OutputDir 'generic-signatures') `
                -VsInstall $VsInstall -Arch $Arch -DdiInclude $DdiInclude
        }

        # Native build. /analyze runs with the same /WX, so a finding fails the build.
        # MSVC is a static-analysis control; its objects are never linked into the shipped library.
        Invoke-Step 'native library MSVC static-analysis control' { & cl.exe @flags /analyze /analyze:external- /c /Fo:analysis\ /Fd:analysis\engine-ddi.pdb @libSources }
        Invoke-Step 'native library explicit compiler' { Invoke-Bc250UmdCompiler $compilerExe @nativeFlags /c /Fo:native\ /Fd:native\engine-ddi.pdb @libSources }
        $nativeObjs = @($libSources | ForEach-Object { Join-Path 'native' ([IO.Path]::ChangeExtension((Split-Path -Leaf $_), '.obj')) })
        Invoke-Step 'native library link' { & lib.exe /nologo /Brepro /OUT:engine-ddi.lib @nativeObjs }
        $symbols = & dumpbin.exe /nologo /symbols engine-ddi.lib
        if ($LASTEXITCODE) { throw 'dumpbin failed' }
        $harnessSymbols = @($symbols | Select-String -Pattern 'harness_' -SimpleMatch)
        if ($harnessSymbols.Count) { throw "native engine-ddi.lib contains harness symbols: $($harnessSymbols[0].Line)" }
        Write-Host 'native engine-ddi.lib: no harness_ symbols'
        Invoke-Step 'native policy test build' { & cl.exe @flags /Fo:native\ /Fd:native\ /Fe:native-policy-test.exe (Join-Path $src 'tests\native-policy-test.cpp') engine-ddi.lib }
        Invoke-Step 'native policy test' { & .\native-policy-test.exe }
        Invoke-Step 'surface layout test build' { & cl.exe @flags /Fo:native\ /Fd:native\ /Fe:surface-layout-test.exe (Join-Path $src 'tests\surface-layout-test.cpp') }
        Invoke-Step 'surface layout test' { & .\surface-layout-test.exe }
        # The ENGINE LAYOUT adapter (shared-resource.h) has no engine call, so its host test needs no engine.
        Invoke-Step 'shared resource adapter test build' { Invoke-Bc250UmdCompiler $compilerExe @nativeFlags /Fo:native\ /Fd:native\ /Fe:shared-resource-test.exe (Join-Path $src 'tests\shared-resource-test.cpp') engine-ddi.lib }
        Invoke-Step 'shared resource adapter test' { & .\shared-resource-test.exe }
        Invoke-Step 'caps test build' { & cl.exe @flags /Fo:native\ /Fd:native\ /Fe:caps-test.exe (Join-Path $src 'tests\caps-test.cpp') engine-ddi.lib dxgi.lib }
        Invoke-Step 'caps test (stub engine)' { & .\caps-test.exe }
        Invoke-Step 'pipeline stream test build' { & cl.exe @flags /Fo:native\ /Fd:native\ /Fe:pipeline-stream-test.exe (Join-Path $src 'tests\pipeline-stream-test.cpp') engine-ddi.lib }
        Invoke-Step 'pipeline stream test' { & .\pipeline-stream-test.exe }
        Invoke-Step 'generic debug break test build' { & cl.exe @flags /Fo:native\ /Fd:native\ /Fe:generic-debug-break-test.exe (Join-Path $src 'tests\generic-debug-break-test.cpp') engine-ddi.lib }
        Invoke-Step 'generic debug break test' { & .\generic-debug-break-test.exe }
        Invoke-Step 'release gate test build' { & cl.exe @flags /Fo:native\ /Fd:native\ /Fe:release-gate-test.exe (Join-Path $src 'tests\release-gate-test.cpp') engine-ddi.lib }
        Invoke-Step 'release gate test' { & .\release-gate-test.exe }
        Invoke-Step 'slab pool test build' { & cl.exe @flags /analyze /analyze:external- /Fo:native\ /Fd:native\ /Fe:slab-pool-test.exe (Join-Path $src 'tests\slab-pool-test.cpp') engine-ddi.lib }
        Invoke-Step 'slab pool test' { & .\slab-pool-test.exe }
        Invoke-Step 'borrowed release line test build' { & cl.exe @flags /Fo:native\ /Fd:native\ /Fe:borrowed-release-test.exe (Join-Path $src 'tests\borrowed-release-test.cpp') engine-ddi.lib }
        Invoke-Step 'borrowed release line test' { & .\borrowed-release-test.exe }
        Invoke-Step 'diagnostic refusal line test build' { Invoke-Bc250UmdCompiler $compilerExe @nativeFlags /Fo:native\ /Fd:native\ /Fe:diag-refusal-test.exe (Join-Path $src 'tests\diag-refusal-test.cpp') engine-ddi.lib }
        Invoke-Step 'diagnostic refusal line test' { & .\diag-refusal-test.exe }
        Invoke-Step 'replay test build' { & cl.exe @flags /Fo:native\ /Fd:native\ /Fe:replay-test.exe (Join-Path $src 'tests\replay-test.cpp') engine-ddi.lib }
        Invoke-Step 'replay test' { & .\replay-test.exe }
        Invoke-Step 'markers test build' { Invoke-Bc250UmdCompiler $compilerExe @nativeFlags /Fo:native\ /Fd:native\ /Fe:markers-test.exe (Join-Path $src 'tests\markers-test.cpp') engine-ddi.lib }
        Invoke-Step 'markers test' { & .\markers-test.exe }

        if (-not $NativeOnly) {
            Invoke-Step 'harness library explicit compiler' { Invoke-Bc250UmdCompiler $compilerExe @nativeFlags $harnessFlag /c /Fo:harness\ /Fd:harness\engine-ddi.pdb @libSources }
            $harnessObjs = @($libSources | ForEach-Object { Join-Path 'harness' ([IO.Path]::ChangeExtension((Split-Path -Leaf $_), '.obj')) })
            Invoke-Step 'harness library link' { & lib.exe /nologo /Brepro /OUT:engine-ddi-harness.lib @harnessObjs }
            if (-not $harnessSources.Count) { throw 'no harness sources in engine-ddi\tests' }
            Invoke-Step 'harness executable explicit compiler' { Invoke-Bc250UmdCompiler $compilerExe @nativeFlags $harnessFlag /Fo:harness\ /Fd:harness\ /Fe:engine-ddi-harness.exe @harnessSources engine-ddi-harness.lib dxgi.lib }
        }
    } finally { Pop-Location }

    if ($NativeOnly) { Write-Host "native library and host tests passed (-NativeOnly): $(Join-Path $OutputDir 'engine-ddi.lib')"; return }
    if ($NoRun) { Write-Host 'build only (-NoRun)'; return }
    if (-not (Test-Path -LiteralPath $EngineDll)) { throw "engine DLL $EngineDll does not exist" }
    $engineSha = (Get-FileHash -Algorithm SHA256 -LiteralPath $EngineDll).Hash
    if ((Get-FileHash -Algorithm SHA256 -LiteralPath $pinPath).Hash -ne $pinSha) {
        throw "engine ABI pin changed during the build: $pinPath"
    }
    # The same selection decides the verdict (engine_abi.py check_engine_dll): the DLL is the one this
    # flavour pins, or the run stops here. A flavour with no DLL built yet (pending) also stops here.
    $verdict = & python -I $selector --pin $pinPath --flavour $Flavour --arch $Arch --engine-dll $EngineDll 2>&1
    if ($LASTEXITCODE -ne 0) { throw "engine DLL $EngineDll is not the $Flavour engine: $($verdict -join ' ')" }

    function Invoke-Run([string]$Tag, [string]$Exe, [bool]$WithVvl, [string[]]$Extra = @()) {
        $runDir = Join-Path $OutputDir "run-$Tag"
        if (Test-Path -LiteralPath $runDir) { Remove-Item -LiteralPath $runDir -Recurse -Force }
        New-Item -ItemType Directory -Force $runDir | Out-Null
        $envSaved = Save-ProcessEnvironment
        try {
            $env:VKD3D_DEBUG = 'warn'
            $env:AMDGPU_WDDM_LOG = 'stderr' # the UMD stack prints nothing on stdio without it (stdio-log.h)
            $artifactDir = Join-Path $runDir 'readback'
            New-Item -ItemType Directory -Path $artifactDir | Out-Null
            $env:AMDGPU_WDDM_HARNESS_ARTIFACT_DIR = $artifactDir
            if ($WithVvl) {
                $env:VK_LAYER_PATH = Join-Path $root 'toolchain\vvl\bin'
                $env:VK_INSTANCE_LAYERS = 'VK_LAYER_KHRONOS_validation'
                $env:VK_LOADER_LAYERS_ENABLE = '*validation'
                $env:VK_KHRONOS_VALIDATION_VALIDATE_SYNC = 'true'
                $env:VK_KHRONOS_VALIDATION_REPORT_FLAGS = 'error,warn,perf'
                $env:VK_LOADER_DEBUG = 'layer'
            }
            $argList = @('--engine', "`"$EngineDll`"")
            if ($Adapter) { $argList += '--adapter', "`"$Adapter`"" }
            $argList += $Extra
            $p = Start-Process -FilePath (Join-Path $OutputDir $Exe) -ArgumentList $argList `
                -WorkingDirectory $runDir -WindowStyle Hidden -PassThru `
                -RedirectStandardOutput "$runDir\stdout.txt" -RedirectStandardError "$runDir\stderr.txt"
            # Windows PowerShell 5.1: unless the process handle is opened while the process runs, ExitCode reads
            # $null after it exits, and a failed run would pass. A missing exit code fails the run below.
            $null = $p.Handle
            $timedOut = -not $p.WaitForExit(170000)
            if ($timedOut) { $p.Kill() }
            $p.WaitForExit()
            $exitCode = $p.ExitCode
        } finally { Restore-ProcessEnvironment $envSaved }
        $stdout = @(Get-Content "$runDir\stdout.txt")
        $stderr = @(Get-Content "$runDir\stderr.txt")
        $validation = @(($stdout + $stderr) | Select-String -Pattern '^Validation (Error|Warning|Performance)')
        $insert = @(($stderr + $stdout) | Select-String -Pattern 'Insert(ed)? instance layer.*VK_LAYER_KHRONOS_validation' |
            ForEach-Object Line | Select-Object -First 1)
        $summary = [ordered]@{
            utc               = [DateTime]::UtcNow.ToString('o')
            host              = 'development PC (not unit A)'
            executable        = $Exe
            vvl               = $WithVvl
            vvl_insert_line   = if ($WithVvl -and $insert.Count) { $insert[0] } else { $null }
            timed_out         = $timedOut
            exit_code         = $exitCode
            result            = ($stdout | Select-String -Pattern '^(PASSED|FAILED)' | Select-Object -Last 1).Line
            fail_lines        = @($stdout | Select-String -Pattern '^FAIL' | ForEach-Object Line)
            ok_count          = @($stdout | Select-String -Pattern '^ok  ' -CaseSensitive).Count
            skip_lines        = @($stdout | Select-String -Pattern '^SKIP' | ForEach-Object Line)
            validation_count  = $validation.Count
            validation_first  = @($validation | Select-Object -First 5 | ForEach-Object Line)
            adapter_line      = ($stdout | Select-String -Pattern '^adapter:' | Select-Object -First 1).Line
            engine_abi        = "$($pin.abi_version) $($pin.header_revision), commit $($pin.commit)"
            engine_abi_pin    = $pinPath
            engine_abi_pin_sha256 = $pinSha
            engine_flavour    = $Flavour
            engine_sha256     = $engineSha
            executable_sha256 = (Get-FileHash -Algorithm SHA256 (Join-Path $OutputDir $Exe)).Hash
        }
        $summary | ConvertTo-Json | Set-Content (Join-Path $runDir 'summary.json')
        Get-Content (Join-Path $runDir 'summary.json') | Write-Host
        if ($timedOut) { throw "$Exe ($Tag) timed out" }
        if ($null -eq $exitCode) { throw "$Exe ($Tag): exit code unavailable" }
        if ($exitCode -ne 0) { throw "$Exe ($Tag) failed with exit code $exitCode" }
        if ($summary.result -ne 'PASSED') { throw "$Exe ($Tag) exited 0 without its PASSED line" }
        if ($summary.fail_lines.Count) { throw "$Exe ($Tag) reported FAIL lines" }
        if ($WithVvl) {
            if (-not $insert.Count) { throw 'VVL run without the loader line that inserts VK_LAYER_KHRONOS_validation' }
            if ($validation.Count) { throw "VVL run reported $($validation.Count) validation messages" }
        }
    }

    Invoke-Run 'caps' 'caps-test.exe' $false
    Invoke-Run 'plain' 'engine-ddi-harness.exe' $false
    Invoke-Run 'replay' 'engine-ddi-harness.exe' $false @('--deferred-replay')
    if ($Vvl) { Invoke-Run 'vvl' 'engine-ddi-harness.exe' $true }
} finally { Restore-ProcessEnvironment $saved }
Write-Host 'engine-ddi: build and checks passed (development PC only)'
