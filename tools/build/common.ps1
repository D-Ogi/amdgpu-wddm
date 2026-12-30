# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Shared helpers for build-llvm.ps1, build-mesa.ps1, build-dxvk.ps1 and build-vkd3d.ps1. Dot-sourced by them, not
# a command of its own.
#
# Only the build environment lives here: the workspace root, the Visual Studio developer environment, tool
# versions, source identity and the recipe.json record. The recipes themselves (options, targets) stay in the
# two scripts and in mesa-configs.json, so that one file answers "how was this built".

Set-StrictMode -Version 3.0

# BC250_ROOT when set, else the directory that holds the repository (docs/build.md, "Workspace layout").
function Get-Bc250Root([string]$Repo) {
    if ($env:BC250_ROOT) { return [IO.Path]::GetFullPath($env:BC250_ROOT) }
    return Split-Path -Parent $Repo
}

# The D3D12 header roots that the D3D12 shell and engine-ddi compile against when the caller names none:
# d3d12umddi.h of WDK 10.0.28000 (its um directory) and d3d12.h of Agility SDK 1.619.6, the two roots that the
# release recipes pass (tools/release/release-sources.json). The 26100 SDK and WDK headers stay on the include
# path for the shared headers only: since 0007195fc the sources use types that the 26100 headers do not have
# (byte-offset-view.h: D3D12_BUFFER_SRV_BYTE_OFFSET), so a build with them alone cannot compile.
function Get-Bc250D3D12HeaderRoots([string]$Root) {
    return [pscustomobject]@{
        Ddi = Join-Path $Root 'toolchain\nuget\wdk-28000.2526-um\c\Include\10.0.28000.0\um'
        Api = Join-Path $Root 'toolchain\nuget\microsoft.direct3d.d3d12.1.619.6\build\native\include'
    }
}

# The recipes change PATH, INCLUDE, TEMP and friends. Whoever runs one from an interactive session gets the
# session back unchanged, success or failure.
function Save-ProcessEnvironment {
    $saved = @{}
    foreach ($e in [Environment]::GetEnvironmentVariables('Process').GetEnumerator()) { $saved[[string]$e.Key] = [string]$e.Value }
    return $saved
}

function Restore-ProcessEnvironment([hashtable]$Saved) {
    foreach ($name in @([Environment]::GetEnvironmentVariables('Process').Keys)) {
        if (-not $Saved.ContainsKey([string]$name)) { [Environment]::SetEnvironmentVariable([string]$name, $null, 'Process') }
    }
    foreach ($name in $Saved.Keys) { [Environment]::SetEnvironmentVariable($name, $Saved[$name], 'Process') }
}

function Add-PathFront([string[]]$Directories) {
    $front = @($Directories | Where-Object { $_ })
    if ($front.Count) { $env:PATH = ($front + @($env:PATH)) -join ';' }
}

function Find-VsInstall([string]$VsInstall) {
    if ($VsInstall) {
        if (-not (Test-Path -LiteralPath (Join-Path $VsInstall 'VC\Auxiliary\Build\vcvars64.bat'))) {
            throw "-VsInstall $VsInstall has no VC\Auxiliary\Build\vcvars64.bat"
        }
        return [IO.Path]::GetFullPath($VsInstall)
    }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere)) {
        throw "vswhere.exe not found at ${vswhere}. Install Visual Studio 2022 or its Build Tools with the C++ workload, or pass -VsInstall"
    }
    $found = @(& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath)
    if ($LASTEXITCODE -ne 0 -or $found.Count -ne 1 -or -not $found[0]) { throw 'vswhere found no single Visual Studio instance with the x64 C++ tools' }
    return [IO.Path]::GetFullPath($found[0])
}

function Get-UniqueEnvironmentPaths([string]$Value, [string[]]$Without = @()) {
    $seen = @{}
    $paths = foreach ($entry in ($Value -split ';')) {
        $entry = $entry.Trim().Trim('"')
        if (-not $entry) { continue }
        if ([IO.Path]::IsPathRooted($entry)) { $entry = [IO.Path]::GetFullPath($entry) }
        $key = $entry.TrimEnd('\', '/')
        if ($seen.ContainsKey($key)) { continue }
        $seen[$key] = $true
        $owned = $false
        foreach ($prefix in $Without) {
            if ($key.Equals($prefix, [StringComparison]::OrdinalIgnoreCase) -or
                $key.StartsWith($prefix + '\', [StringComparison]::OrdinalIgnoreCase)) { $owned = $true; break }
        }
        if (-not $owned) { $entry }
    }
    return ($paths -join ';')
}

# Check the compiler selected by PATH and the headers/libraries it needs. A stale target variable or a stray
# cl.exe is not a developer environment. Recipes still choose their compiler explicitly; this prepares VS tools.
function Get-VsDevEnvironmentRefusal([string]$Install, [ValidateSet('x64', 'x86')][string]$Arch = 'x64') {
    if ($env:VSCMD_ARG_TGT_ARCH -ne $Arch -or $env:VSCMD_ARG_HOST_ARCH -ne 'x64' -or -not $env:VSCMD_VER) { return "missing or mismatched VS host/target markers (wanted x64/$Arch)" }
    if (-not $env:VSINSTALLDIR -or $env:VSINSTALLDIR.TrimEnd('\') -ine $Install.TrimEnd('\')) { return "VSINSTALLDIR does not name the selected installation $Install" }
    $versionFile = Join-Path $Install 'VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt'
    if (-not (Test-Path -LiteralPath $versionFile)) { return "missing VS tool-version file $versionFile" }
    $version = ([IO.File]::ReadAllText($versionFile)).Trim()
    $vc = Join-Path $Install "VC\Tools\MSVC\$version"
    if (-not $env:VCToolsInstallDir -or $env:VCToolsInstallDir.TrimEnd('\') -ine $vc) { return "VCToolsInstallDir does not name the selected tools $vc" }
    foreach ($name in 'cl.exe', 'link.exe') {
        $command = Get-Command $name -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
        if (-not $command -or $command.Source -ine (Join-Path $vc "bin\Hostx64\$Arch\$name")) { return "$name does not resolve to the selected Hostx64/$Arch tools" }
    }
    if (-not $env:WindowsSdkDir -or -not $env:WindowsSDKVersion) { return 'Windows SDK directory or version is missing' }
    $sdkVersion = $env:WindowsSDKVersion.TrimEnd('\')
    $includes = @($env:INCLUDE -split ';' | ForEach-Object { $_.Trim().Trim('"').TrimEnd('\') })
    $libs = @($env:LIB -split ';' | ForEach-Object { $_.Trim().Trim('"').TrimEnd('\') })
    foreach ($header in @(@((Join-Path $vc 'include'), 'vcruntime.h'),
            @((Join-Path $env:WindowsSdkDir "Include\$sdkVersion\shared"), 'sdkddkver.h'),
            @((Join-Path $env:WindowsSdkDir "Include\$sdkVersion\um"), 'Windows.h'),
            @((Join-Path $env:WindowsSdkDir "Include\$sdkVersion\ucrt"), 'stdio.h'))) {
        if ($includes -inotcontains $header[0] -or -not (Test-Path -LiteralPath (Join-Path $header[0] $header[1]))) { return "INCLUDE lacks usable $($header[0]) ($($header[1]))" }
    }
    foreach ($lib in @(@((Join-Path $vc "lib\$Arch"), 'vcruntime.lib'),
            @((Join-Path $env:WindowsSdkDir "Lib\$sdkVersion\um\$Arch"), 'kernel32.lib'),
            @((Join-Path $env:WindowsSdkDir "Lib\$sdkVersion\ucrt\$Arch"), 'ucrt.lib'))) {
        if ($libs -inotcontains $lib[0] -or -not (Test-Path -LiteralPath (Join-Path $lib[0] $lib[1]))) { return "LIB lacks usable $($lib[0]) ($($lib[1]))" }
    }
    $otherArch = if ($Arch -eq 'x64') { 'x86' } else { 'x64' }
    foreach ($entry in $libs) {
        if (($entry.StartsWith($vc + '\', [StringComparison]::OrdinalIgnoreCase) -or
             $entry.StartsWith($env:WindowsSdkDir.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) -and
            $entry -match "\\$otherArch$") { return "LIB still contains opposite-architecture path $entry" }
    }
    return $null
}

function Test-VsDevEnvironment([string]$Install, [ValidateSet('x64', 'x86')][string]$Arch = 'x64') {
    return $null -eq (Get-VsDevEnvironmentRefusal $Install $Arch)
}

function Set-VsArchitecturePolicy([string]$Arch) {
    $policy = '/external:W1 /we4229 /we4440'
    $flags = [string]$env:_CL_
    if ($env:BC250_VS_X86_POLICY -eq '1' -and $flags.EndsWith($policy, [StringComparison]::Ordinal)) {
        $flags = $flags.Substring(0, $flags.Length - $policy.Length).TrimEnd()
    }
    $env:BC250_VS_X86_POLICY = $null
    if ($Arch -eq 'x86' -and -not $flags.EndsWith($policy, [StringComparison]::Ordinal)) {
        $flags = (@($flags, $policy) | Where-Object { $_ }) -join ' '
        $env:BC250_VS_X86_POLICY = '1'
    }
    if ($flags.Length -gt 1024) { throw 'x86 compiler policy exceeds the MSVC _CL_ limit' }
    $env:_CL_ = if ($flags) { $flags } else { $null }
}

# The recorded builds ran from a cmd script that called vcvars64.bat first. This is the same thing for a
# PowerShell process: run vcvars64.bat in cmd, then copy the resulting environment into this process.
# -Arch x86 runs vcvarsamd64_x86.bat instead (x64-hosted compiler for 32-bit targets): the WoW64 user-mode drivers
# that 32-bit processes load. Meson takes the target from VSCMD_ARG_TGT_ARCH and treats it as a native x86 build.
function Import-VsDevEnvironment([string]$VsInstall, [string]$TempDir, [ValidateSet('x64', 'x86')][string]$Arch = 'x64') {
    $install = Find-VsInstall $VsInstall
    $vcvars = Join-Path $install ('VC\Auxiliary\Build\{0}' -f @{ x64 = 'vcvars64.bat'; x86 = 'vcvarsamd64_x86.bat' }[$Arch])
    $saved = Save-ProcessEnvironment
    $multipath = @('PATH', 'INCLUDE', 'LIB', 'LIBPATH', 'EXTERNAL_INCLUDE')
    $vsVariables = '^(VSCMD_|__VSCMD_|__VCVARSALL_|VS\d+COMNTOOLS$|VSINSTALLDIR$|VCINSTALLDIR$|VCTOOLS|WINDOWSSDK|WINDOWSLIBPATH$|UNIVERSALCRTSDKDIR$|UCRTVERSION$|NETFXSDKDIR$|FRAMEWORK(DIR|VERSION)|VISUALSTUDIOVERSION$|DEVENVDIR$)'
    $probe = $null
    try {
    foreach ($name in $multipath) { [Environment]::SetEnvironmentVariable($name, (Get-UniqueEnvironmentPaths ([Environment]::GetEnvironmentVariable($name))), 'Process') }
    if (Test-VsDevEnvironment $install $Arch) { Set-VsArchitecturePolicy $Arch; return $install }
    New-Item -ItemType Directory -Force $TempDir | Out-Null
    $probe = Join-Path $TempDir ('vsenv-{0}.cmd' -f [Guid]::NewGuid().ToString('N'))
    Set-Content -LiteralPath $probe -Encoding ascii -Value @(
        '@echo off',
        'set VSCMD_SKIP_SENDTELEMETRY=1',
        "call `"$vcvars`" >nul",
        'if errorlevel 1 exit /b 1',
        'set')
    # Run once from a clean child environment. Remove known VS contributions while preserving caller tools
    # (LLVM, portable utilities and custom include/library paths). Do not re-expand an inherited long PATH in cmd.
    $owned = [Collections.Generic.List[string]]::new()
    $owned.Add($install.TrimEnd('\'))
    if ($env:VSINSTALLDIR -and (Test-Path -LiteralPath (Join-Path $env:VSINSTALLDIR 'VC\Auxiliary\Build\vcvars64.bat'))) {
        $owned.Add($env:VSINSTALLDIR.TrimEnd('\'))
    }
    if ($env:WindowsSdkDir -and (Test-Path -LiteralPath (Join-Path $env:WindowsSdkDir 'Include')) -and
        (Test-Path -LiteralPath (Join-Path $env:WindowsSdkDir 'Lib'))) { $owned.Add($env:WindowsSdkDir.TrimEnd('\')) }
    foreach ($sdkRoot in 'Windows Kits', 'Microsoft SDKs\Windows') {
        $path = Join-Path ${env:ProgramFiles(x86)} $sdkRoot
        if (Test-Path -LiteralPath $path) { $owned.Add($path) }
    }
    foreach ($framework in 'Framework', 'Framework64') { $owned.Add((Join-Path $env:SystemRoot "Microsoft.NET\$framework")) }
    $psi = [Diagnostics.ProcessStartInfo]::new((Join-Path $env:SystemRoot 'System32\cmd.exe'))
    $psi.UseShellExecute = $false; $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true; $psi.RedirectStandardError = $true
    foreach ($argument in @('/d', '/c', $probe)) { $psi.ArgumentList.Add($argument) }
    foreach ($name in @($psi.Environment.Keys)) { if ($name -match $vsVariables) { [void]$psi.Environment.Remove($name) } }
    foreach ($name in $multipath) { $psi.Environment[$name] = Get-UniqueEnvironmentPaths ([Environment]::GetEnvironmentVariable($name)) $owned.ToArray() }
    $installer = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer'
    if (Test-Path -LiteralPath (Join-Path $installer 'vswhere.exe')) { $psi.Environment['PATH'] = Get-UniqueEnvironmentPaths "$installer;$($psi.Environment['PATH'])" }
    $p = [Diagnostics.Process]::Start($psi)
    $stdout = $p.StandardOutput.ReadToEndAsync(); $stderr = $p.StandardError.ReadToEndAsync()
    if (-not $p.WaitForExit(120000)) { $p.Kill($true); $p.WaitForExit(); throw 'Visual Studio initialization exceeded 120 seconds.' }
    $lines = $stdout.Result -split "`r?`n"
    if ($p.ExitCode -ne 0) { throw "$(Split-Path -Leaf $vcvars) failed ($($p.ExitCode)); PATH length $($psi.Environment['PATH'].Length). $($stderr.Result.Trim())" }
    # Remove stale VS variables too: copying only variables printed by `set` would retain values the new shell removed.
    foreach ($name in @([Environment]::GetEnvironmentVariables('Process').Keys)) { if ($name -match $vsVariables) { [Environment]::SetEnvironmentVariable($name, $null, 'Process') } }
    foreach ($line in $lines) {
        $eq = $line.IndexOf('=')
        if ($eq -gt 0) { [Environment]::SetEnvironmentVariable($line.Substring(0, $eq), $line.Substring($eq + 1), 'Process') }
    }
    foreach ($name in $multipath) { [Environment]::SetEnvironmentVariable($name, (Get-UniqueEnvironmentPaths ([Environment]::GetEnvironmentVariable($name))), 'Process') }
    $refusal = Get-VsDevEnvironmentRefusal $install $Arch
    if ($refusal) { throw "$vcvars did not produce a coherent $Arch compiler, header and library environment: $refusal" }
    # A calling-convention modifier on the wrong declarator can silently become cdecl
    # on x86. /WX alone is not a gate when a dependency selects /W0 or /WX-.
    # _CL_ is appended after command-line flags and also reaches nested builds.
    # External level 0 suppresses even /we; level 1 admits these two diagnostics.
    Set-VsArchitecturePolicy $Arch
    return $install
    } catch { Restore-ProcessEnvironment $saved; throw }
    finally { if ($probe) { Remove-Item -LiteralPath $probe -Force -ErrorAction SilentlyContinue } }
}

# Runs a native program with exact arguments and returns its exit code, stdout and stderr, without the
# PowerShell pipeline re-encoding anything or turning stderr into error records.
function Invoke-Capture([string]$Exe, [string[]]$Arguments = @()) {
    $psi = [Diagnostics.ProcessStartInfo]::new($Exe)
    foreach ($a in $Arguments) { $psi.ArgumentList.Add($a) }
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $p = [Diagnostics.Process]::Start($psi)
    $err = $p.StandardError.ReadToEndAsync()
    $out = $p.StandardOutput.ReadToEnd()
    $p.WaitForExit()
    return [pscustomobject]@{ Code = $p.ExitCode; Out = $out; Err = $err.Result }
}

# SHA-256 of a program's stdout, streamed (git diff of a large tree does not go through a string).
function Get-OutputSha256([string]$Exe, [string[]]$Arguments) {
    $psi = [Diagnostics.ProcessStartInfo]::new($Exe)
    foreach ($a in $Arguments) { $psi.ArgumentList.Add($a) }
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $p = [Diagnostics.Process]::Start($psi)
    $err = $p.StandardError.ReadToEndAsync()
    $sha = [Security.Cryptography.SHA256]::Create()
    try { $hash = $sha.ComputeHash($p.StandardOutput.BaseStream) } finally { $sha.Dispose() }
    $p.WaitForExit()
    $null = $err.Result
    if ($p.ExitCode -ne 0) { return $null }
    return [BitConverter]::ToString($hash).Replace('-', '')
}

# First non-empty line a tool prints for its version switch, or $null if it cannot be run.
function Get-ToolVersion([string]$Exe, [string[]]$Arguments = @('--version')) {
    if (-not $Exe) { return $null }
    try {
        $r = Invoke-Capture $Exe $Arguments
        $line = @(($r.Out + "`n" + $r.Err) -split "`r?`n" | Where-Object { $_.Trim() }) | Select-Object -First 1
        if ($line) { return $line.Trim() } else { return $null }
    } catch { return $null }
}

# cl prints its banner on stderr, localized; the version number is the part that is not.
function Get-ClVersion {
    $cl = Get-Command cl.exe -ErrorAction SilentlyContinue
    if (-not $cl) { return $null }
    $r = Invoke-Capture $cl.Source @()
    if ($r.Err -match '(\d+\.\d+\.\d+(\.\d+)?)') { return $Matches[1] }
    return $null
}

# link.exe prints its banner on stdout, localized like cl's.
function Get-LinkVersion {
    $link = Get-Command link.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $link) { return $null }
    $r = Invoke-Capture $link.Source @()
    if (($r.Out + $r.Err) -match '(\d+\.\d+\.\d+(\.\d+)?)') { return $Matches[1] }
    return $null
}

function Resolve-Tool([string]$Explicit, [string]$Name) {
    if ($Explicit) {
        if (-not (Test-Path -LiteralPath $Explicit)) { throw "$Name not found at $Explicit" }
        return (Resolve-Path -LiteralPath $Explicit).Path
    }
    $c = Get-Command $Name -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $c) { return $null }
    return $c.Source
}

function Get-FileSha256([string]$Path) {
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
}

# What source tree a build came from. A git checkout gives its commit plus a fingerprint of the working-tree
# changes (the lab's Mesa trees carry their patches as uncommitted changes); anything else gives VERSION only.
# --no-optional-locks: identifying a tree must not rewrite its index.
function Get-SourceIdentity([string]$Path) {
    $id = [ordered]@{
        path = $Path; git = $false; commit = $null; describe = $null
        modified_entries = $null; untracked_entries = $null; worktree_diff_sha256 = $null
        version_file = $null; note = $null
    }
    $versionFile = Join-Path $Path 'VERSION'
    if (Test-Path -LiteralPath $versionFile) { $id.version_file = (Get-Content -LiteralPath $versionFile -TotalCount 1).Trim() }
    $git = Get-Command git.exe -ErrorAction SilentlyContinue
    if ($git -and (Test-Path -LiteralPath (Join-Path $Path '.git'))) {
        $base = @('-C', $Path, '--no-optional-locks')
        $head = Invoke-Capture $git.Source ($base + @('rev-parse', 'HEAD'))
        if ($head.Code -eq 0) {
            $id.git = $true
            $id.commit = $head.Out.Trim()
            $d = Invoke-Capture $git.Source ($base + @('describe', '--tags', '--always'))
            if ($d.Code -eq 0) { $id.describe = $d.Out.Trim() }
            # --ignore-submodules=none: a submodule whose own tree is modified counts as a modified entry here,
            # because the engines carry their sources in submodules and a build from such a tree is a build from
            # no commit. The release gate refuses a record with a modified entry (provenance.py build_records_ok).
            $st = Invoke-Capture $git.Source ($base + @('status', '--porcelain', '--ignore-submodules=none'))
            if ($st.Code -eq 0) {
                $lines = @($st.Out -split "`n" | Where-Object { $_.Trim() })
                $id.untracked_entries = @($lines | Where-Object { $_.StartsWith('??') }).Count
                $id.modified_entries = $lines.Count - $id.untracked_entries
            }
            $id.worktree_diff_sha256 = Get-OutputSha256 $git.Source ($base + @('diff', '--binary', 'HEAD'))
            $id.note = 'worktree_diff_sha256 is the SHA-256 of "git diff --binary HEAD" (tracked files only)'
        }
    }
    if (-not $id.git) { $id.note = 'not a git checkout: identify it by the companion repository branch or the experiment source manifest' }
    return $id
}

# Which revision of the recipe produced a build: the repository commit plus the hashes of the recipe files
# themselves, because the working tree may differ from that commit.
function Get-RecipeIdentity([string]$Repo, [string[]]$Files) {
    $commit = $null
    $git = Get-Command git.exe -ErrorAction SilentlyContinue
    if ($git) {
        $r = Invoke-Capture $git.Source @('-C', $Repo, '--no-optional-locks', 'rev-parse', 'HEAD')
        if ($r.Code -eq 0) { $commit = $r.Out.Trim() }
    }
    $hashes = [ordered]@{}
    foreach ($f in $Files) { $hashes[(Split-Path -Leaf $f)] = Get-FileSha256 $f }
    return [ordered]@{ repository_commit = $commit; files_sha256 = $hashes }
}

# Arguments at the end of a meson option that holds a list of them (-Dc_args=...), or that option after the set when
# the set does not have it. A second -D for the same option would replace the first.
function Add-MesonArguments([Collections.Generic.List[string]]$Merged, [string]$Name, [string]$Words) {
    $i = 0
    while ($i -lt $Merged.Count -and -not $Merged[$i].StartsWith("-D$Name=")) { $i++ }
    if ($i -lt $Merged.Count) { $Merged[$i] = "$($Merged[$i]) $Words" } else { $Merged.Add("-D$Name=$Words") }
}

# One change of an option set: a variant, or the part of a variant or the 'compilers' entry for one compiler. Keys:
#   options          -Dname=value options. Each replaces the option of the same name in its place, or comes after
#                    the set when the set does not have it.
#   default_options  the same, for a name that the set does not have. A set that has the name keeps its value.
#   c_args           arguments at the end of -Dc_args and -Dcpp_args.
#   link_args        arguments at the end of -Dc_link_args and -Dcpp_link_args.
# Any other key, except 'description' and the names in $Skip, is an error: a misspelt key must not drop a change
# without a word. The argument options go in c_args and link_args only, because 'options' would replace them.
function Add-MesonOptionChange([string[]]$Options, $Change, [string]$What, [string[]]$Skip = @()) {
    $merged = [Collections.Generic.List[string]]::new()
    foreach ($o in $Options) { $merged.Add($o) }
    foreach ($p in $Change.PSObject.Properties) {
        if ($p.Name -eq 'description' -or $p.Name -in $Skip) { continue }
        if ($p.Name -notin 'options', 'default_options', 'c_args', 'link_args') { throw "${What}: unknown key '$($p.Name)'" }
    }
    foreach ($key in 'options', 'default_options') {
        if (-not $Change.PSObject.Properties[$key]) { continue }
        foreach ($o in @($Change.$key)) {
            if ($o -notmatch '^-D([^=]+)=') { throw "${What}: $key holds '$o', not a -Dname=value option" }
            $name = $Matches[1]
            if ($name -in 'c_args', 'cpp_args', 'c_link_args', 'cpp_link_args') { throw "${What}: $o goes in c_args or link_args" }
            $i = 0
            while ($i -lt $merged.Count -and -not $merged[$i].StartsWith("-D$name=")) { $i++ }
            if ($i -lt $merged.Count) { if ($key -eq 'options') { $merged[$i] = $o } } else { $merged.Add($o) }
        }
    }
    foreach ($key in 'c_args', 'link_args') {
        if (-not $Change.PSObject.Properties[$key]) { continue }
        $words = @($Change.$key) -join ' '
        if (-not $words) { continue }
        $names = if ($key -eq 'c_args') { 'c_args', 'cpp_args' } else { 'c_link_args', 'cpp_link_args' }
        foreach ($name in $names) { Add-MesonArguments $merged $name $words }
    }
    return @($merged)
}

# The compiler's own arguments and the named variants of a set, from the 'compilers' and 'variants' of a configs
# file: additions to a recorded set that leave the set as recorded. Variants apply in the order of the file, not of
# the command line, so that one choice of variants gives one option set. A variant holds the keys of
# Add-MesonOptionChange for every compiler, and the same keys under a compiler's name for that compiler only. A
# variant with an entry for some compilers and none for this one is an error: it would build something else than
# its name says.
function Add-MesonVariants([string[]]$Options, $ConfigsFile, [string]$Compiler, [string[]]$Variants = @()) {
    if (-not $ConfigsFile.PSObject.Properties['compilers'] -or -not $ConfigsFile.compilers.PSObject.Properties[$Compiler]) {
        throw "the configs file has no compilers entry for -Compiler $Compiler"
    }
    $compilerNames = @($ConfigsFile.compilers.PSObject.Properties.Name)
    $Options = Add-MesonOptionChange $Options $ConfigsFile.compilers.$Compiler "compilers.$Compiler"
    $Variants = @($Variants | Where-Object { $_ })
    if (-not $Variants.Count) { return @($Options) }
    $file = if ($ConfigsFile.PSObject.Properties['variants']) { $ConfigsFile.variants } else { [pscustomobject]@{} }
    $known = @($file.PSObject.Properties.Name)
    $unknown = @($Variants | Where-Object { $_ -notin $known })
    if ($unknown.Count) { throw "-Variant $($unknown -join ', '): no such variant (the configs file has: $($known -join ', '))" }
    $twice = @($Variants | Group-Object | Where-Object Count -gt 1 | ForEach-Object Name)
    if ($twice.Count) { throw "-Variant $($twice -join ', ') named more than once" }
    foreach ($name in $known) {
        if ($name -notin $Variants) { continue }
        $entry = $file.$name
        $Options = Add-MesonOptionChange $Options $entry "variants.$name" $compilerNames
        $own = @($entry.PSObject.Properties.Name | Where-Object { $_ -in $compilerNames })
        if (-not $own.Count) { continue }
        if ($own -notcontains $Compiler) { throw "variants.$name has no entry for -Compiler $Compiler (it has $($own -join ', '))" }
        $Options = Add-MesonOptionChange $Options $entry.$Compiler "variants.$name.$Compiler"
    }
    return @($Options)
}

# With /Brepro the two include forms of vulkan_core.h can give VkStructureType
# two CodeView file names even with -gline-tables-only. ThinLTO then imports
# two enum definitions and LLVM 23.1.4 can loop while it writes the PDB.
# Keep these maps after the general source map. The last matching prefix wins.
function Get-VulkanHeaderDebugMaps([string]$Source, [string]$Build) {
    $src = $Source.TrimEnd('\', '/')
    $relative = [IO.Path]::GetRelativePath($Build, $Source).TrimEnd('\', '/')
    foreach ($sub in 'include\vulkan', 'khronos\Vulkan-Headers\include\vulkan', 'include\vulkan\include\vulkan') {
        $header = Join-Path $src "$sub\vulkan_core.h"
        if (Test-Path -LiteralPath $header -PathType Leaf) {
            "/clang:-fdebug-prefix-map=$src\$sub/vulkan_core.h=$src\$sub\vulkan_core.h"
            if ($relative -ne $src) {
                "/clang:-fdebug-prefix-map=$relative\$sub/vulkan_core.h=$src\$sub\vulkan_core.h"
            }
        }
    }
}

# Check what Meson gave the compiler. A list of object names goes stale when
# Mesa adds a file. Check all Vulkan compile commands before Ninja starts.
function Test-RadvHeaderMaps([string]$Source, [string]$Build) {
    $maps = @(Get-VulkanHeaderDebugMaps $Source $Build)
    if (!$maps.Count) { throw 'No vulkan_core.h debug path map for RADV ThinLTO' }
    $relative = [IO.Path]::GetRelativePath($Build, $Source)
    if ($relative -ne $Source) { $maps = @("/clang:-fdebug-prefix-map=$relative=$Source") + $maps }
    $commands = Get-Content -LiteralPath (Join-Path $Build 'compile_commands.json') -Raw | ConvertFrom-Json
    $counts = [ordered]@{ radv = 0; vulkan = 0 }
    foreach ($c in $commands) {
        $path = $c.output.Replace('\', '/')
        if ($path.StartsWith('src/amd/vulkan/')) { $counts.radv++ }
        elseif ($path.StartsWith('src/vulkan/')) { $counts.vulkan++ }
        else { continue }
        $actual = @([regex]::Matches($c.command, '"[^"]*"|\S+') |
            ForEach-Object { $_.Value.Trim('"') } | Where-Object { $_ -clike '/clang:-fdebug-prefix-map=*' })
        if ($actual.Count -lt $maps.Count -or
                ($actual[-$maps.Count..-1] -join ' ') -cne ($maps -join ' ')) {
            throw "Missing or out-of-order vulkan_core.h debug path map for $path"
        }
    }
    if (!$counts.radv -or !$counts.vulkan) { throw 'Missing RADV or Vulkan compile commands for ThinLTO' }
    return [ordered]@{ maps = $maps; commands = $counts }
}

# The MSVC switches that make a meson build give the same bytes from the same commit in another directory
# (docs/archive/design/reproducible-builds.md). /Brepro: no clock in the objects and the image. /PDBALTPATH:%_PDB%: the
# CodeView record names the PDB file only. /FC with /d1trimfile: __FILE__ and the hash in the name of an anonymous
# namespace start below the source or the build directory, not at the drive. The switches go at the end of an option
# the set already has, because a second -D for the same option replaces the first. The configure gate then compares
# the Build Options line with the merged set.
#
# -Compiler clang-cl: clang-cl ignores /FC and has no /d1trimfile. Its __FILE__ is the path as the compile command
# spells it, which meson writes relative to the build directory (..\<source>\src\...), or absolute when that is not
# possible; -fmacro-prefix-map removes each of these prefixes. It changes __FILE__ only. With /Brepro, lld-link
# makes the PDB GUID, and with it the image time stamp, from a hash of the PDB, so the PDB must not name the build
# directory either: -fdebug-prefix-map writes it as the token X:\mesa-build, and maps the relative path of the source
# directory to the absolute one, so the PDB still names the real source files. -pdbsourcepath gives lld-link the same
# token as the base of the relative paths of the C runtime objects and of the module names. The bytes are the same
# only at the same relative path from the build to the source directory: ThinLTO hashes the source path of each
# module, as the compile command spells it, into the names of promoted locals (docs/build.md).
#
# -Compiler clang-cl -Arch x86 needs -ClangTarget i686-pc-windows-msvc: the recipe names that target in the compiler
# command itself (CC), so that meson detects an x86 host and every compile and link is i686. A recipe that does not
# name the target is refused here, because its clang-cl would compile x64 objects in the x86 environment. The x86
# calling-convention policy of clang-cl is not /we4229 /we4440, which clang-cl accepts and ignores. It is
# -Werror=ignored-attributes, which stops a calling convention that clang ignores (on data, for example), and
# -Werror=cast-calling-convention, which stops a cast of a function to a pointer of another convention (MSVC does not
# diagnose that cast). The two cases of the MSVC policy are not open in clang: a convention after the * of a function
# pointer applies to the function type (MSVC ignores it, C4229, and gives cdecl), and a typedef or a redeclaration
# that changes the convention is an error of its own (C4440 and C2373 in MSVC). test-x86-callconv.ps1 holds the
# controls of both compilers. The policy is a warning made an error, which /W0 or -w in a compile command, or a
# system include directory, would remove: the recipe checks the compile commands after configure
# (Test-ClangX86Policy, used by build-vkd3d.ps1, build-mesa.ps1 and build-dxvk.ps1).
function Add-ReproducibleMesonOptions([string[]]$Options, [string]$Source, [string]$Build, [ValidateSet('x64', 'x86')][string]$Arch = 'x64',
                                      [ValidateSet('msvc', 'clang-cl')][string]$Compiler = 'msvc', [string]$ClangTarget = '') {
    $token = 'X:\mesa-build'
    foreach ($dir in $Source, $Build) {
        if ($dir -match '\s') { throw "$dir contains white space: meson splits c_args at white space, so /d1trimfile cannot name it" }
    }
    if ($Compiler -eq 'clang-cl') {
        if ($Arch -eq 'x86' -and $ClangTarget -ne 'i686-pc-windows-msvc') {
            throw '-Compiler clang-cl -Arch x86 needs a recipe that names the i686-pc-windows-msvc target in its compiler command (-ClangTarget): this recipe builds clang-cl for x64 only'
        }
        $relative = [IO.Path]::GetRelativePath($Build, $Source)
        $prefixes = @($Source, $Build, $relative) | Select-Object -Unique
        $compile = '/Brepro' + (($prefixes | ForEach-Object { " /clang:-fmacro-prefix-map=$_=" }) -join '')
        $compile += " /clang:-fdebug-prefix-map=$Build=$token"
        if ($relative -ne $Source) { $compile += " /clang:-fdebug-prefix-map=$relative=$Source" }
        foreach ($map in (Get-VulkanHeaderDebugMaps $Source $Build)) { $compile += " $map" }
    } else {
        $compile = "/Brepro /FC /d1trimfile:$Source /d1trimfile:$Build"
    }
    if ($Arch -eq 'x86' -and $Compiler -eq 'clang-cl') { $compile += ' /clang:-Werror=ignored-attributes /clang:-Werror=cast-calling-convention' }
    elseif ($Arch -eq 'x86') { $compile += ' /external:W1 /we4229 /we4440' }
    # meson's compiler sanity check passes c_link_args to the compiler driver without /link. cl.exe ignores an
    # unknown option with D9002, but clang-cl reads an unknown /option as an input file and stops. lld-link takes
    # either spelling, and clang-cl only warns on an unknown -option.
    $link = if ($Compiler -eq 'clang-cl') { "/Brepro -pdbaltpath:%_PDB% -pdbsourcepath:$token" } else { '/Brepro /PDBALTPATH:%_PDB%' }
    $add = [ordered]@{ c_args = $compile; cpp_args = $compile; c_link_args = $link; cpp_link_args = $link }
    $merged = [Collections.Generic.List[string]]::new()
    foreach ($o in $Options) { $merged.Add($o) }
    foreach ($name in $add.Keys) { Add-MesonArguments $merged $name $add[$name] }
    return @($merged)
}

# The x86 calling-convention policy of clang-cl is two warnings made errors (Add-ReproducibleMesonOptions). A switch
# that turns all warnings off (/W0, -w) or these two off, in any compile command of the project or of a subproject,
# removes the policy from that file, where the MSVC policy (/we, through _CL_ after every other switch) would stay.
# clang also shows no warning in a system header, so a switch that makes a directory a system directory
# (/external:I, /imsvc, -isystem) removes the policy from the headers in it. -Wsystem-headers is no way out: the
# Windows SDK headers carry attributes that clang ignores (uuid on a forward declaration, dllimport on a typedef),
# which -Werror=ignored-attributes then stops. Every compile command of <Build>\compile_commands.json must name the
# target and the policy, and none may carry such a switch, with one exception: a system directory that the caller
# names in -SystemIncludes (absolute paths; a config's reviewed list, such as Mesa's DirectX-Headers subproject,
# which declares its include directory a system directory). The policy does not reach the headers of such a
# directory, and the record names each directory with its number of commands. The Windows SDK and C runtime headers
# (INCLUDE) stay system headers for clang; the MSVC x86 build checks them. Returns the gate record for recipe.json:
# the number of compile commands, the switches, the admitted system directories and one line per refused command.
# -TargetSwitch is the word that names the target in the recipe's compiler command (default --target=<target>).
function Test-ClangX86Policy([string]$Build, [string]$ClangTarget, [string[]]$SystemIncludes = @(), [string]$TargetSwitch = '') {
    if (-not $TargetSwitch) { $TargetSwitch = "--target=$ClangTarget" }
    $policy = @($TargetSwitch, '/clang:-Werror=ignored-attributes', '/clang:-Werror=cast-calling-convention')
    $off = '^(/clang:)?(-w|-Wno-everything|-Wno-(error=)?(ignored-attributes|cast-calling-convention))$|^/[Ww]0?$' +
           '|^(/clang:)?--system-header-prefix'
    # A system directory in one word: /external:I<dir>, -isystem<dir> or /clang:-isystem<dir>, /imsvc<dir>. Any other
    # /external: switch, and a switch whose directory is the next word, cannot be read here and is refused.
    $systemDir = '^(/external:I|(/clang:)?-isystem|[-/]imsvc)(?<dir>.+)$'
    $unread = '^/external:|^(/clang:)?-isystem$|^[-/]imsvc$'
    $allowed = @{}
    foreach ($s in $SystemIncludes) { $allowed[[IO.Path]::GetFullPath($s).TrimEnd('\').ToLowerInvariant()] = 0 }
    $path = Join-Path $Build 'compile_commands.json'
    $commands = if (Test-Path -LiteralPath $path) { @(Get-Content -LiteralPath $path -Raw | ConvertFrom-Json) } else { @() }
    $refused = @()
    foreach ($c in $commands) {
        $words = @([regex]::Matches($c.command, '"[^"]*"|\S+') | ForEach-Object { $_.Value.Trim('"') })
        $lacks = @($policy | Where-Object { $words -cnotcontains $_ })
        $drops = @()
        foreach ($w in $words) {
            $m = [regex]::Match($w, $systemDir)
            if ($m.Success) {
                $dir = [IO.Path]::GetFullPath([IO.Path]::Combine($c.directory, $m.Groups['dir'].Value)).TrimEnd('\').ToLowerInvariant()
                if ($allowed.ContainsKey($dir)) { $allowed[$dir]++ } else { $drops += $w }
            } elseif ($w -cmatch $off -or $w -cmatch $unread) { $drops += $w }
        }
        if ($lacks.Count -or $drops.Count) { $refused += "$($c.file): lacks [$($lacks -join ' ')] drops [$($drops -join ' ')]" }
    }
    $admitted = [ordered]@{}
    foreach ($k in ($allowed.Keys | Sort-Object)) { $admitted[$k] = $allowed[$k] }
    return [ordered]@{ compile_commands = $commands.Count; switches = $policy; system_includes = $admitted; refused = $refused }
}

# Stops the build when the gate record of Test-ClangX86Policy refuses: no compile command, or a command without the
# policy. Called after the record is in recipe.json, so that the refusal is kept.
function Assert-ClangX86Policy($Gate, [string]$Build) {
    if (-not $Gate.compile_commands) { throw "x86 policy gate: $Build\compile_commands.json has no compile command" }
    if ($Gate.refused.Count) {
        throw "x86 policy gate: $($Gate.refused.Count) compile command(s) without the clang-cl x86 policy:`n$($Gate.refused -join "`n")"
    }
    Write-Host "x86 policy gate: all $($Gate.compile_commands) compile commands name $($Gate.switches -join ' ') and drop no warning"
    foreach ($k in $Gate.system_includes.Keys) { Write-Host "x86 policy gate: admitted system directory $k in $($Gate.system_includes[$k]) command(s)" }
}

# BD-167: the flavour of a fork build, for recipe.json. A fork branch that carries the release series declares the
# meson option amdgpu-wddm-lab-flavour (default false), so it builds the release flavour unless -Lab passes true.
# A branch without the series has no flavour, and -Lab is refused there before meson rejects the unknown option.
function Get-AmdgpuWddmFlavour([string]$Source, [switch]$Lab) {
    $declared = @('meson.options', 'meson_options.txt' | ForEach-Object { Join-Path $Source $_ } | Where-Object {
            (Test-Path -LiteralPath $_) -and (Select-String -LiteralPath $_ -SimpleMatch "'amdgpu-wddm-lab-flavour'" -Quiet) }).Count -gt 0
    if ($Lab -and -not $declared) { throw "-Lab: $Source declares no amdgpu-wddm-lab-flavour option (no BD-167 series on this branch)" }
    if ($Lab) { return 'lab' }
    if ($declared) { return 'release' }
    return 'none (no amdgpu-wddm-lab-flavour option)'
}

function Write-Recipe([string]$Path, $Recipe) {
    $json = ($Recipe | ConvertTo-Json -Depth 10) -replace "`r`n", "`n"
    [IO.File]::WriteAllText($Path, $json + "`n", [Text.UTF8Encoding]::new($false))
}

# BD-166: the version resource of a shipped user-mode file is written by the build that produced it, as that build's
# last step, and never by the release: tools\release\build-release.ps1 reads the result back with
# `versionstamp.py check --signed` and rewrites no PE file, because a rewrite there would change a file that
# release-sources.json already pins. Each file this stamps is named under "built" in tools\build\versioninfo.json,
# which is where the release gate learns that it carries its resource from its own build.
#   -Files    the files to stamp, as this build wrote them. Unsigned: a stamp after a signature breaks it.
#   -Names    the name each file carries in the release, in the same order, when a build output is named otherwise
#             (Mesa writes d3d10umd.dll, the release ships bc250d3d.dll). Empty: each file's own name.
#   -Version  the package version, for example 0.7.216.102-tester.31. It has no default: the version belongs to the
#             release, which passes it to every component build it runs (tools\release\build-release.ps1 -Version),
#             and no file of this repository holds it - release-sources.json's kmd_version is the kernel driver's
#             own number, not the package's. Without it nothing is stamped and the build says so, because a host
#             build and a quality gate are not a release; the release itself reads every resource back
#             (versionstamp.py check --signed) and refuses a package whose files carry none.
#   -Flavour  'release' or 'lab': the two flavours of one source line carry different file descriptions.
# The stamp is reproducible: its bytes are a function of the file, the name, the version quad and the flavour, and
# of nothing on this machine or this clock.
#   -OnlyIfShipped  for a build that also produces files no release ships (the probe and test executables of the
#             tool builds): a name that versioninfo.json does not describe is left alone, and the build says so.
#             Without the switch such a name stops the build, which is what a shipped file wants.
function Set-Bc250VersionStamp([string]$Repo, [string[]]$Files, [string[]]$Names = @(), [string]$Version = '',
                               [ValidateSet('release', 'lab')][string]$Flavour = 'release', [string]$Python = '',
                               [switch]$OnlyIfShipped) {
    if (-not $Files -or $Files.Count -eq 0) { return }
    if ($OnlyIfShipped) {
        $table = Get-Content -LiteralPath (Join-Path $Repo 'tools\build\versioninfo.json') -Raw | ConvertFrom-Json
        $keep = @()
        for ($i = 0; $i -lt $Files.Count; $i++) {
            $name = if ($Names.Count) { $Names[$i] } else { Split-Path -Leaf $Files[$i] }
            if ($table.files.PSObject.Properties.Name -contains $name) { $keep += $i }
            else { Write-Host "version stamp: no release ships $name, so it carries no version resource" }
        }
        if ($keep.Count -eq 0) { return }
        $Files = @($keep | ForEach-Object { $Files[$_] })
        if ($Names.Count) { $Names = @($keep | ForEach-Object { $Names[$_] }) }
    }
    if ($Names.Count -and $Names.Count -ne $Files.Count) { throw 'Set-Bc250VersionStamp: one name per file, or none' }
    $tool = Join-Path $Repo 'tools\build\versionstamp.py'
    $inf = Join-Path $Repo 'driver\kmd\bc250kmd.inf'
    foreach ($p in @($tool, $inf)) { if (-not (Test-Path -LiteralPath $p)) { throw "version stamp: no $p in $Repo" } }
    if (-not $Version) {
        Write-Host ('version stamp: no -Version, so ' + (($Files | ForEach-Object { Split-Path -Leaf $_ }) -join ', ') +
                    ' carries no version resource. Only a release build stamps, and the release reads the result ' +
                    'back (versionstamp.py check --signed), which refuses a package of unstamped files.')
        return
    }
    $exe = Resolve-Tool $Python 'python.exe'
    if (-not $exe) { $exe = Resolve-Tool '' 'python' }
    if (-not $exe) { throw 'version stamp: python is not on PATH' }
    for ($i = 0; $i -lt $Files.Count; $i++) {
        $file = (Resolve-Path -LiteralPath $Files[$i]).Path
        $arguments = @($tool, 'stamp', '--version', $Version, '--inf', $inf, '--flavour', $Flavour)
        if ($Names.Count) { $arguments += @('--name', $Names[$i]) }
        Invoke-Checked $exe ($arguments + @($file))
    }
}

function Invoke-Checked([string]$Exe, [string[]]$Arguments) {
    Write-Host ('> {0} {1}' -f $Exe, ($Arguments -join ' '))
    & $Exe @Arguments | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "$(Split-Path -Leaf $Exe) failed with exit code $LASTEXITCODE" }
}

# Runs one host test of a recipe with a time bound. A test that waits for ever, for example for a lock that nobody
# gives back, ends the build with the name of the test. The test writes to the console of the recipe.
function Invoke-HostTest([string]$Exe, [string]$Name, [string[]]$Arguments = @(), [int]$Seconds = 300) {
    Write-Host "== $Name"
    $psi = [Diagnostics.ProcessStartInfo]::new((Resolve-Path -LiteralPath $Exe).ProviderPath)
    foreach ($a in $Arguments) { $psi.ArgumentList.Add($a) }
    $psi.UseShellExecute = $false
    $psi.WorkingDirectory = (Get-Location).ProviderPath
    $p = [Diagnostics.Process]::Start($psi)
    if (-not $p.WaitForExit($Seconds * 1000)) {
        $p.Kill($true); $p.WaitForExit()
        throw "$Name did not end in $Seconds s"
    }
    if ($p.ExitCode) { throw "$Name failed ($($p.ExitCode))" }
}

# Strictly offline, opt-in compiler cache wrapper (sccache or ccache) for clang-cl Meson builds.
# Off by default; enabled only by -CompilerCache or BC250_SCCACHE (1/auto/on/ccache or an explicit exe path).
# Clears every remote/cloud backend variable so no network access can occur, and falls back transparently if absent.
function Resolve-Bc250CompilerCache([string]$Root, [string]$CompilerCache = '',
                                     [ValidateSet('msvc', 'clang-cl')][string]$Compiler = 'clang-cl') {
    $raw = if ($CompilerCache) { $CompilerCache.Trim() }
           elseif ($env:BC250_SCCACHE) { $env:BC250_SCCACHE.Trim() }
           else { '' }
    if (-not $raw -or $raw.ToLowerInvariant() -in @('0', 'false', 'off', 'none')) {
        return [pscustomobject]@{ enabled = $false; kind = $null; exe = $null; dir = $null; version = $null; reason = 'disabled' }
    }
    if ($Compiler -ne 'clang-cl') {
        Write-Host "compiler cache: skipped for -Compiler $Compiler (offline cache wraps clang-cl only)"
        return [pscustomobject]@{ enabled = $false; kind = $null; exe = $null; dir = $null; version = $null; reason = 'unsupported-compiler' }
    }
    $lower = $raw.ToLowerInvariant()
    $exe = $null
    $defaultSccache = Join-Path $Root 'toolchain\sccache\sccache.exe'
    if ($lower -in @('1', 'true', 'on', 'auto', 'sccache')) {
        if (Test-Path -LiteralPath $defaultSccache -PathType Leaf) {
            $exe = [IO.Path]::GetFullPath($defaultSccache)
        } else {
            $cmd = Get-Command sccache.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($cmd) { $exe = $cmd.Source }
        }
        if (-not $exe) {
            Write-Host "compiler cache: requested but sccache.exe was not found at $defaultSccache or on PATH; continuing without compiler cache"
            return [pscustomobject]@{ enabled = $false; kind = $null; exe = $null; dir = $null; version = $null; reason = 'not-installed' }
        }
    } elseif ($lower -eq 'ccache') {
        $bundledCcache = Join-Path $Root 'toolchain\winlibs-15.2.0-r7\mingw64\bin\ccache.exe'
        if (Test-Path -LiteralPath $bundledCcache -PathType Leaf) {
            $exe = [IO.Path]::GetFullPath($bundledCcache)
        } else {
            $cmd = Get-Command ccache.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($cmd) { $exe = $cmd.Source }
        }
        if (-not $exe) {
            Write-Host "compiler cache: requested ccache but ccache.exe was not found at $bundledCcache or on PATH; continuing without compiler cache"
            return [pscustomobject]@{ enabled = $false; kind = $null; exe = $null; dir = $null; version = $null; reason = 'not-installed' }
        }
    } else {
        $candidate = [IO.Path]::GetFullPath($raw)
        if (-not (Test-Path -LiteralPath $candidate -PathType Leaf)) {
            Write-Host "compiler cache: $candidate does not exist; continuing without compiler cache"
            return [pscustomobject]@{ enabled = $false; kind = $null; exe = $null; dir = $null; version = $null; reason = 'not-installed' }
        }
        $exe = $candidate
    }
    if ($exe -match '\s') {
        Write-Host "compiler cache: $exe contains white space (meson splits CC at white space); continuing without compiler cache"
        return [pscustomobject]@{ enabled = $false; kind = $null; exe = $null; dir = $null; version = $null; reason = 'whitespace-in-path' }
    }
    $leaf = [IO.Path]::GetFileNameWithoutExtension($exe).ToLowerInvariant()
    $kind = if ($leaf -like 'ccache*') { 'ccache' } else { 'sccache' }
    if ($kind -eq 'sccache') {
        $cacheDir = if ($env:SCCACHE_DIR) { [IO.Path]::GetFullPath($env:SCCACHE_DIR) } else { Join-Path $Root 'scratch\sccache' }
        New-Item -ItemType Directory -Force $cacheDir | Out-Null
        $env:SCCACHE_DIR = $cacheDir
        if (-not $env:SCCACHE_CACHE_SIZE) { $env:SCCACHE_CACHE_SIZE = '20G' }
        foreach ($remoteVar in @(
            'SCCACHE_REDIS', 'SCCACHE_MEMCACHED', 'SCCACHE_BUCKET', 'SCCACHE_ENDPOINT',
            'SCCACHE_GCS_BUCKET', 'SCCACHE_AZURE_CONNECTION_STRING', 'SCCACHE_WEBDAV_ENDPOINT',
            'SCCACHE_S3_USE_SSL', 'SCCACHE_GHA_ENABLED', 'SCCACHE_DIST_URL',
            'SCCACHE_DIST_AUTH_TOKEN', 'SCCACHE_SCHEDULER_URL'
        )) {
            [Environment]::SetEnvironmentVariable($remoteVar, $null, 'Process')
        }
    } else {
        $cacheDir = if ($env:CCACHE_DIR) { [IO.Path]::GetFullPath($env:CCACHE_DIR) } else { Join-Path $Root 'scratch\ccache' }
        New-Item -ItemType Directory -Force $cacheDir | Out-Null
        $env:CCACHE_DIR = $cacheDir
        $env:CCACHE_REMOTE_STORAGE = $null
        $env:CCACHE_REMOTE_ONLY = 'false'
        $env:CCACHE_SLOPPINESS = ''
        $env:CCACHE_NOHASHDIR = 'false'
    }
    $ver = Get-ToolVersion $exe @('--version')
    Write-Host "compiler cache: $kind active ($exe, offline dir $cacheDir)"
    return [pscustomobject]@{ enabled = $true; kind = $kind; exe = $exe; dir = $cacheDir; version = $ver; reason = 'active' }
}

# The sources and include directories of the compute H.264 decoder (driver/umd/h264-decode) that the D3D11 shell
# links in its lab flavour: ddi-video-decode-compute.cpp is the only caller. Not the host test parts (tests/,
# reference/, gpu/d3d11_executor.cpp). Empty lists for the release flavour, so that shell does not contain the code.
function Get-Bc250H264DecodeSources([string]$Repo, [switch]$Lab) {
    if (-not $Lab) { return [pscustomobject]@{ Sources = @(); Includes = @() } }
    $decode = Join-Path $Repo 'driver\umd\h264-decode'
    $shared = Join-Path $Repo 'driver\umd\h264'
    $sources = @((Join-Path $shared 'h264_tables.cpp'), (Join-Path $shared 'cabac_tables.cpp')) +
        (@('syntax\bitreader.cpp', 'syntax\slice_header.cpp', 'syntax\cavlc.cpp', 'syntax\cavlc_reader.cpp',
           'syntax\cabac_reader.cpp', 'syntax\ref_lists.cpp', 'syntax\scaling.cpp', 'syntax\picture_decoder.cpp',
           'cpu\cpu_store.cpp', 'cpu\avx2_kernels.cpp', 'cpu\row_reconstructor.cpp', 'cpu\row_pipeline.cpp',
           'gpu\upload_export.cpp',
           'dxva\picture_params.cpp', 'dxva\frame_decoder.cpp') | ForEach-Object { Join-Path $decode $_ })
    [pscustomobject]@{ Sources = $sources; Includes = @("/I$decode\syntax", "/I$shared") }
}
