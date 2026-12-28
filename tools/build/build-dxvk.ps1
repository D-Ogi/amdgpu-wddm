# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#Requires -Version 7.0
<#
.SYNOPSIS
Configures and builds DXVK with a recorded meson option set (dxvk-configs.json).

.DESCRIPTION
-Config picks the option set from dxvk-configs.json next to this script (the only copy of those options):

  per-app     upstream DXVK as application-local DLLs, the comparison path for the proposed M14 system D3D11
              driver (ADR 0017, D004 5 % bound)
  ddi-engine  amdgpu_wddm_dxvk.dll, the engine behind the M14 system D3D10/11 DDI UMD; needs a checkout of
              the amdgpu-wddm/ddi-engine DXVK branch (enable_ddi_engine does not exist upstream)

The build is a native Windows build in the Visual Studio developer environment, as the M12 E33 per-application
packages were: vcvars64.bat, meson from PYTHONPATH, ninja and glslangValidator on PATH. DXVK needs no WDK
headers. After configure the script compares the new log's "Build Options:" line with the option set and stops
on any difference. The set the script passes is the configured set plus the reproducible-build switches of
Add-ReproducibleMesonOptions (common.ps1): /Brepro, /FC, /d1trimfile and /PDBALTPATH:%_PDB%.

-Compiler has no default (no build falls back to cl.exe without a word). msvc builds with cl,
link and lib of the Visual Studio environment, as every engine up to tester.31v3 was built. clang-cl builds the
same set with clang-cl, lld-link and llvm-lib from -ClangToolchain (default LLVM 23.1.4), in the same Visual
Studio environment, and adds the arguments of its 'compilers' entry in dxvk-configs.json. Its PDB keeps the full
CodeView types (DXVK's /Z7), which dump analysis of the engine needs. The script prints the path and version of
the compiler and the linker, and stops when one of them is missing. clang-cl -Arch x86 names the
i686-pc-windows-msvc target in the compiler command (CC, CXX), so that meson detects an x86 host, and takes the
clang-cl form of the x86 calling-convention policy (Add-ReproducibleMesonOptions). After configure, every compile
command must carry the target and the policy and no switch that removes them (Test-ClangX86Policy).

The source tree must be a DXVK checkout with its submodules initialized (git submodule update --init
--recursive); this script patches nothing and fetches nothing.

.EXAMPLE
pwsh tools\build\build-dxvk.ps1 -Config per-app -Compiler msvc -Source P:\BC-250\scratch\m14\dxvk -Build P:\BC-250\scratch\m14\dxvk-per-app

.EXAMPLE
pwsh tools\build\build-dxvk.ps1 -Config ddi-engine -Compiler clang-cl -Source <DXVK fork tree> -Build <dir>
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('per-app', 'ddi-engine')][string]$Config,
    [Parameter(Mandatory)][string]$Source,
    [Parameter(Mandatory)][string]$Build,
    [switch]$ConfigureOnly,
    # Re-run meson on an already configured build directory (meson setup --reconfigure).
    [switch]$Reconfigure,
    # Parallel jobs for ninja; 0 leaves the choice to ninja.
    [int]$Jobs = 0,
    # Directory holding meson (and packaging) for PYTHONPATH (default <BC250_ROOT>\scratch\py).
    [string]$PythonPath,
    # python.exe that runs meson; default: python on PATH.
    [string]$Python,
    # Directory holding glslangValidator.exe (default <BC250_ROOT>\scratch\glslang\bin).
    [string]$Glslang,
    # ninja.exe; its directory goes in front of PATH. Default: whatever PATH gives.
    [string]$Ninja,
    [string]$VsInstall,
    # TEMP and TMP for the build (default <BC250_ROOT>\scratch\tmp).
    [string]$Temp,
    # Target architecture: x86 builds the 32-bit (WoW64) DLL with vcvarsamd64_x86.bat (common.ps1).
    [ValidateSet('x64', 'x86')][string]$Arch = 'x64',
    # BD-166: the version resource the shipped artifacts of this build carry, written by this build as its last
    # step. -Version is the package version, which the release passes to every component build it runs, and
    # -Flavour is that release's flavour. An artifact no release ships is not stamped, and without -Version
    # nothing is: a host build is not a release, and the release reads every resource back before it ships.
    [string]$Version = '',
    [ValidateSet('release', 'lab')][string]$Flavour = 'release',
    # BD-167: the lab flavour (-Damdgpu-wddm-lab-flavour=true). Without it the fork builds its release flavour,
    # which has no lookup of the override variables; the fork's own host test describes them.
    [switch]$Lab,
    # The C and C++ compiler, which every caller names: msvc (cl, link, lib) or clang-cl (clang-cl, lld-link,
    # llvm-lib of -ClangToolchain).
    [Parameter(Mandatory)][ValidateSet('msvc', 'clang-cl')][string]$Compiler,
    # -Compiler clang-cl: the LLVM Windows toolchain whose bin\ holds clang-cl.exe, lld-link.exe and llvm-lib.exe
    # (default <BC250_ROOT>\toolchain\llvm-23.1.4-win64).
    [string]$ClangToolchain,
    # Strictly offline opt-in compiler cache (sccache/ccache) for clang-cl; default off unless BC250_SCCACHE is set.
    [string]$CompilerCache = ''
)
# One flavour, two names: -Lab is BD-167's and -Flavour is BD-166's, and the release passes the one it knows.
# Without this line a caller that passes one knob alone ships a release-flavour binary stamped lab, or the reverse.
if ($Lab) { $Flavour = 'lab' } elseif ($Flavour -eq 'lab') { $Lab = $true }

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

$configsPath = Join-Path $PSScriptRoot 'dxvk-configs.json'
$configsFile = Get-Content -LiteralPath $configsPath -Raw | ConvertFrom-Json
$recipeConfig = $configsFile.configs.$Config
$options = @($recipeConfig.options)
if ($Lab) { $options += '-Damdgpu-wddm-lab-flavour=true' }
$targets = @($recipeConfig.targets)

$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$root = Get-Bc250Root $repo
if (-not $PythonPath) { $PythonPath = Join-Path $root 'scratch\py' }
if (-not $Glslang) { $Glslang = Join-Path $root 'scratch\glslang\bin' }
if (-not $Temp) { $Temp = Join-Path $root 'scratch\tmp' }
$Source = [IO.Path]::GetFullPath($Source)
$Build = [IO.Path]::GetFullPath($Build)
# BD-167: the release flavour of a fork that declares the flavour also takes the config's release_options:
# -Db_ndebug=true for ddi-engine, so that no assert is live in the shipped engine (DXVK's own release packages define
# NDEBUG too). Its lab flavour keeps the asserts. A tree without the flavour option builds exactly the recorded set.
$forkFlavour = Get-AmdgpuWddmFlavour $Source -Lab:$Lab
# A config without a release_options key is normal (nothing extra in its release flavour), but
# common.ps1 sets Set-StrictMode -Version 3.0, under which reading an absent property is an error,
# not $null - so the key is looked up before it is read.
if ($forkFlavour -eq 'release' -and $recipeConfig.PSObject.Properties['release_options']) {
  $options += @($recipeConfig.release_options | Where-Object { $_ })
}
# The compiler's own arguments: additions that leave the recorded set as it is.
$variants = @()
if ($Config -eq 'ddi-engine' -and $Arch -eq 'x64' -and $Compiler -eq 'clang-cl') {
    $variants += 'ddi-engine-x64'
}
$options = Add-MesonVariants $options $configsFile $Compiler -Variants $variants
# clang-cl for x86 is the i686 target, named in the compiler command below (CC, CXX), so that meson detects an x86
# host machine. common.ps1 then adds the clang-cl form of the x86 calling-convention policy.
$clangTarget = if ($Compiler -eq 'clang-cl' -and $Arch -eq 'x86') { 'i686-pc-windows-msvc' } else { '' }
$targetSwitch = if ($clangTarget) { "/clang:--target=$clangTarget" } else { '' }
$options = Add-ReproducibleMesonOptions $options $Source $Build -Arch $Arch -Compiler $Compiler -ClangTarget $clangTarget
# A static C runtime build must import no C or C++ runtime DLL (matching build-umd-dxvk.ps1 and build-vkd3d.ps1).
$staticCrt = $options -contains '-Db_vscrt=mt'
$clangTools = $null
if ($Compiler -eq 'clang-cl') {
    if (-not $ClangToolchain) { $ClangToolchain = Join-Path $root 'toolchain\llvm-23.1.4-win64' }
    $ClangToolchain = [IO.Path]::GetFullPath($ClangToolchain)
    if ($ClangToolchain -match '\s') { throw "-ClangToolchain $ClangToolchain contains white space: meson splits CC at white space" }
    $clangTools = [ordered]@{}
    foreach ($t in 'clang-cl', 'lld-link', 'llvm-lib') {
        $exe = Join-Path $ClangToolchain "bin\$t.exe"
        if (-not (Test-Path -LiteralPath $exe)) { throw "$exe does not exist: -ClangToolchain takes an LLVM Windows toolchain directory" }
        $clangTools[$t] = $exe
    }
}

if (-not (Test-Path -LiteralPath (Join-Path $Source 'src\dxvk\dxvk_device.h'))) { throw "$Source is not a DXVK source tree" }
# An uninitialized submodule is an empty directory; meson would fail much later with a less useful message.
foreach ($sub in 'include\vulkan\include', 'include\spirv\include', 'subprojects\dxbc-spirv\meson.build', 'subprojects\libdisplay-info\meson.build') {
    if (-not (Test-Path -LiteralPath (Join-Path $Source $sub))) {
        throw "$Source\$sub is missing: run git -C $Source submodule update --init --recursive"
    }
}
if (-not (Test-Path -LiteralPath (Join-Path $Glslang 'glslangValidator.exe'))) { throw "glslangValidator.exe not found in ${Glslang}: pass -Glslang" }
$configured = Test-Path -LiteralPath (Join-Path $Build 'meson-private\coredata.dat')
if ($configured -and -not $Reconfigure) { throw "$Build is already configured: pass -Reconfigure, or use a new build directory" }

function Get-MesonBuildOptions([string]$BuildDir) {
    $log = Join-Path $BuildDir 'meson-logs\meson-log.txt'
    $line = Get-Content -LiteralPath $log -TotalCount 40 | Where-Object { $_.StartsWith('Build Options: ') } | Select-Object -First 1
    if (-not $line) { throw "no 'Build Options:' line in $log" }
    return @([regex]::Matches($line.Substring('Build Options: '.Length), "'[^']*'|\S+") | ForEach-Object { $_.Value.Trim("'") })
}

# Submodule commits are part of the source identity: DXVK's shader compiler lives in dxbc-spirv.
function Get-SubmoduleStatus([string]$Tree) {
    $git = Get-Command git.exe -ErrorAction SilentlyContinue
    if (-not $git) { return $null }
    $r = Invoke-Capture $git.Source @('-C', $Tree, '--no-optional-locks', 'submodule', 'status', '--recursive')
    if ($r.Code -ne 0) { return $null }
    return @($r.Out -split "`r?`n" | Where-Object { $_.Trim() } | ForEach-Object { $_.Trim() })
}

$recipePath = Join-Path $Build 'recipe.json'
$savedEnv = Save-ProcessEnvironment
try {
    $vs = Import-VsDevEnvironment $VsInstall $Temp $Arch
    New-Item -ItemType Directory -Force $Temp, $Build | Out-Null
    $env:TEMP = $Temp
    $env:TMP = $Temp
    $pathFront = @($Glslang)
    if ($Ninja) { $pathFront += (Split-Path -Parent (Resolve-Tool $Ninja 'ninja')) }
    Add-PathFront $pathFront
    $env:PYTHONPATH = $PythonPath
    # meson takes the compilers, their linker and the static linker from these variables. Without them it would take
    # the first compiler it finds, and a missing cl.exe would give a build with another compiler. -Compiler msvc
    # names the tools of the Visual Studio environment as meson's own search finds them. -Compiler clang-cl names
    # the tools of -ClangToolchain, inside the same Visual Studio environment, whose INCLUDE and LIB clang-cl and
    # lld-link read, and whose rc.exe compiles DXVK's version resources. For x86 the compiler command names the i686
    # target: meson takes the host machine from the target that the compiler reports, and the x86 Visual Studio
    # environment does not change the target of clang-cl. The target is /clang:--target=<target>, as in
    # build-mesa.ps1: meson's resource compiler wrapper (rc.py) would give a word that starts with - to rc.exe. CL and
    # _CL_ go: clang-cl reads them, and the x86 environment puts the MSVC policy in _CL_, which clang-cl appends after
    # /link at a link, where lld-link reads each switch as a file.
    $compilerCacheInfo = Resolve-Bc250CompilerCache -Root $root -CompilerCache $CompilerCache -Compiler $Compiler
    if ($clangTools) {
        $ccParts = @()
        if ($compilerCacheInfo.enabled) { $ccParts += $compilerCacheInfo.exe }
        $ccParts += $clangTools['clang-cl']
        $env:CC = ($ccParts + @($targetSwitch | Where-Object { $_ })) -join ' '
        $env:CXX = $env:CC
        $env:CL = $null
        $env:_CL_ = $null
        $env:CC_LD = $clangTools['lld-link']
        $env:CXX_LD = $clangTools['lld-link']
        $env:AR = $clangTools['llvm-lib']
    } else {
        foreach ($t in 'cl', 'link', 'lib') {
            if (-not (Get-Command "$t.exe" -CommandType Application -ErrorAction SilentlyContinue)) {
                throw "-Compiler msvc: $t.exe is not on PATH after the Visual Studio environment ($vs)"
            }
        }
        $env:CC = 'cl'
        $env:CXX = 'cl'
        $env:CC_LD = 'link'
        $env:CXX_LD = 'link'
        $env:AR = 'lib'
    }

    $pythonExe = Resolve-Tool $Python 'python'
    if (-not $pythonExe) { throw 'python not found: put it on PATH or pass -Python' }
    $probe = Invoke-Capture $pythonExe @('-c', 'import mesonbuild.coredata as c; print(c.version)')
    if ($probe.Code -ne 0) {
        throw ("$pythonExe cannot import meson from PYTHONPATH=$PythonPath. " +
            "Install it there: python -m pip install --target $PythonPath meson==1.12.0`n$($probe.Err)")
    }
    $mesonVersion = $probe.Out.Trim()
    $ninjaExe = Resolve-Tool '' 'ninja'
    if (-not $ninjaExe) { throw 'ninja not found: put it on PATH or pass -Ninja' }

    $mesonArgs = @('-m', 'mesonbuild.mesonmain', 'setup')
    if ($configured) { $mesonArgs += '--reconfigure' }
    $mesonArgs += @($Build, $Source) + $options

    $glslangExe = Join-Path $Glslang 'glslangValidator.exe'
    $recipe = [ordered]@{
        recipe          = 'dxvk'
        schema          = 1
        config          = $Config
        description     = $recipeConfig.description
        utc             = [DateTime]::UtcNow.ToString('o')
        status          = 'configuring'
        recipe_identity = Get-RecipeIdentity $repo @($PSCommandPath, $configsPath, (Join-Path $PSScriptRoot 'common.ps1'))
        bc250_root      = $root
        source          = Get-SourceIdentity $Source
        submodules      = Get-SubmoduleStatus $Source
        build_dir       = $Build
        meson_options   = $options
        compiler        = $Compiler
        flavour         = $forkFlavour
        ninja_targets   = $targets
        environment     = [ordered]@{
            vs_install          = $vs
            arch                = $Arch
            vc_tools_version    = $env:VCToolsVersion
            windows_sdk_version = if ($env:WindowsSDKVersion) { $env:WindowsSDKVersion.TrimEnd('\') } else { $null }
            path_prepended      = $pathFront
            pythonpath          = $PythonPath
            temp                = $Temp
        }
        tools           = [ordered]@{
            python           = [ordered]@{ path = $pythonExe; version = Get-ToolVersion $pythonExe }
            meson            = $mesonVersion
            ninja            = [ordered]@{ path = $ninjaExe; version = Get-ToolVersion $ninjaExe }
            cl               = if ($clangTools) { $null } else { [ordered]@{ path = (Get-Command cl.exe).Source; version = Get-ClVersion } }
            link             = if ($clangTools) { $null } else { [ordered]@{ path = (Get-Command link.exe).Source; version = Get-LinkVersion } }
            clang_cl         = if ($clangTools) { [ordered]@{ path = $clangTools['clang-cl']; version = Get-ToolVersion $clangTools['clang-cl'] } } else { $null }
            lld_link         = if ($clangTools) { [ordered]@{ path = $clangTools['lld-link']; version = Get-ToolVersion $clangTools['lld-link'] } } else { $null }
            llvm_lib         = if ($clangTools) { [ordered]@{ path = $clangTools['llvm-lib'] } } else { $null }
            compiler_cache   = if ($compilerCacheInfo.enabled) { [ordered]@{ kind = $compilerCacheInfo.kind; path = $compilerCacheInfo.exe; dir = $compilerCacheInfo.dir; version = $compilerCacheInfo.version } } else { $null }
            glslangValidator = [ordered]@{ path = $glslangExe; version = Get-ToolVersion $glslangExe }
        }
        gate            = $null
    }
    Write-Recipe $recipePath $recipe
    if ($clangTools) {
        Write-Host "compiler: clang-cl, $($recipe.tools.clang_cl.version) ($($clangTools['clang-cl']))"
        Write-Host "linker: $($recipe.tools.lld_link.version) ($($clangTools['lld-link'])), archiver $($clangTools['llvm-lib'])"
    } else {
        Write-Host "compiler: msvc, cl $($recipe.tools.cl.version) ($($recipe.tools.cl.path))"
        Write-Host "linker: link $($recipe.tools.link.version) ($($recipe.tools.link.path))"
    }

    Invoke-Checked $pythonExe $mesonArgs

    $logged = Get-MesonBuildOptions $Build
    $missing = @($options | Where-Object { $logged -notcontains $_ })
    $extra = @($logged | Where-Object { $options -notcontains $_ })
    $recipe.gate = [ordered]@{
        logged_build_options = $logged
        same_set             = (-not $missing.Count -and -not $extra.Count)
        same_order           = (($logged -join "`n") -ceq ($options -join "`n"))
        missing              = $missing
        extra                = $extra
    }
    $recipe.status = if ($recipe.gate.same_set) { 'configured' } else { 'configure-gate-failed' }
    Write-Recipe $recipePath $recipe
    if (-not $recipe.gate.same_set) {
        throw "meson recorded different options. Missing: $($missing -join ' ') Extra: $($extra -join ' ')"
    }
    Write-Host "configure gate: the Build Options line matches the $Config option set ($($options.Count) options)"

    # Every compile command names the i686 target and the clang-cl x86 policy, and none removes the policy
    # (Test-ClangX86Policy, common.ps1).
    if ($clangTarget) {
        $recipe.gate['x86_policy'] = Test-ClangX86Policy $Build $clangTarget @() $targetSwitch
        Write-Recipe $recipePath $recipe
        Assert-ClangX86Policy $recipe.gate['x86_policy'] $Build
    }

    if ($ConfigureOnly) { Write-Host "configured only: $Build (recipe: $recipePath)"; return }

    $ninjaArgs = @('-C', $Build)
    if ($Jobs -gt 0) { $ninjaArgs += "-j$Jobs" }
    Invoke-Checked $ninjaExe ($ninjaArgs + $targets)

    # The DLLs each target imports, the delay-loaded ones too. With the static C runtime, an import of a runtime DLL
    # stops the build before anything is stamped: the engine runs inside every D3D11 process (including dwm.exe),
    # where a dynamic CRT dependency breaks processes without matching runtime DLLs or with older local copies.
    $imports = [ordered]@{}
    foreach ($t in $targets) {
        $f = Join-Path $Build ($t -replace '/', '\')
        if (-not (Test-Path -LiteralPath $f)) { throw "ninja succeeded but $f is missing" }
        $deps = @(& dumpbin.exe /nologo /dependents $f)
        if ($LASTEXITCODE -ne 0) { throw "dumpbin /dependents $f failed ($LASTEXITCODE)" }
        $imports[$t] = @($deps | Where-Object { $_ -match '^\s+\S+\.dll\s*$' } | ForEach-Object { $_.Trim() })
        $crt = @($imports[$t] | Where-Object { $_ -match '^(msvcp|vcruntime|concrt|ucrtbase|api-ms-win-crt-)' })
        if ($staticCrt -and $crt.Count) {
            throw "$t imports a C or C++ runtime DLL although -Config $Config links the static C runtime: $($crt -join ', ')"
        }
    }

    # BD-166: every artifact a release ships carries its version resource from this build, its last step before the
    # receipt; the release copies the file and rewrites none of it (tools\release\build-release.ps1). The option set
    # says which names a target ships as, because the resource names the file it belongs to.
    $stamped = [ordered]@{}
    foreach ($t in $targets) {
        $names = @()
        # A config without a ships map (per-app) stamps nothing. The key is looked up before it is read, as
        # release_options is: under Set-StrictMode -Version 3.0 reading an absent key is an error, not $null.
        if ($recipeConfig.PSObject.Properties['ships'] -and $recipeConfig.ships.PSObject.Properties.Name -contains $t) {
            $names = @($recipeConfig.ships.$t)
        }
        if ($names.Count -eq 0) { continue }
        $built = Join-Path $Build ($t -replace '/', '\')
        if (-not (Test-Path -LiteralPath $built)) { throw "ninja succeeded but $built is missing" }
        foreach ($name in $names) {
            $copy = Join-Path (Split-Path -Parent $built) $name
            if ($copy -ne $built) { Copy-Item -LiteralPath $built -Destination $copy -Force }
            Set-Bc250VersionStamp -Repo $repo -Files @($copy) -Names @($name) -Version $Version -Flavour $Flavour -Python $Python
            $stamped[((Split-Path -Parent $t) + '/' + $name)] = $copy
        }
    }

    $artifacts = [ordered]@{}
    foreach ($t in $targets) {
        $f = Join-Path $Build ($t -replace '/', '\')
        if (-not (Test-Path -LiteralPath $f)) { throw "ninja succeeded but $f is missing" }
        $artifacts[$t] = [ordered]@{ bytes = (Get-Item -LiteralPath $f).Length; sha256 = Get-FileSha256 $f; imports = $imports[$t] }
    }
    foreach ($rel in $stamped.Keys) {
        $f = $stamped[$rel]
        $artifacts[$rel] = [ordered]@{ bytes = (Get-Item -LiteralPath $f).Length; sha256 = Get-FileSha256 $f
                                       stamp = [ordered]@{ name = (Split-Path -Leaf $f); flavour = $Flavour } }
    }
    $recipe['artifacts'] = $artifacts
    if ($stamped.Count) { $recipe['stamp'] = [ordered]@{ version = $Version; flavour = $Flavour } }
    $recipe.status = 'built'
    Write-Recipe $recipePath $recipe
    foreach ($t in $artifacts.Keys) { '{0}  {1}' -f $artifacts[$t].sha256, $t }
} finally {
    Restore-ProcessEnvironment $savedEnv
}
