# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM
# Builds the TPM engine of the stage (tpm_engine.lib) and its host test, then runs the host test.
#
#   pwsh tools\efi\tpm\engine\build.ps1
#   pwsh tools\efi\tpm\engine\build.ps1 -Out <build dir> -SkipTest
#
# tpm_engine.lib is one static archive for the stage target (clang for x86_64-unknown-windows, freestanding, the
# flags of tools\efi\stage\build.ps1): libtpms (TPM 2 part), OpenSSL libcrypto, the C runtime (tpm\crt) and the
# engine (tpm\engine). The host test links the same archive into a Windows console program.
#
# libtpms (BSD-3-Clause) and OpenSSL (Apache-2.0) are build inputs, not in this repository (tools\efi\tpm\PROVENANCE.md
# names the revisions). OpenSSL is extracted from its release archive into -Out and configured there; the libtpms
# checkout is read only. Everything is written under -Out. Nothing here touches a lab machine or a boot entry.
#
# The heavy compile runs under the CPU slot of the workspace (scratch\host-slot\slot.py) when -Slot is given.

# Each path below that an empty value selects comes from the workspace root: BC250_ROOT, or the workspace that holds
# this repository. No default is an absolute path of one machine.
param(
    # Default: <root>\scratch\build\tpm-engine
    [string]$Out = '',
    # Default: <root>\toolchain\llvm-23.1.4-win64\bin
    [string]$Llvm = '',
    # Default: <root>\toolchain\llvm-mingw-20261020-ucrt-x86_64
    [string]$Mingw = '',
    # Default: <root>\src\libtpms (a checkout of the commit below; the build reads it and does not write to it)
    [string]$Libtpms = '',
    [string]$LibtpmsCommit = '165c303ccc4784fb3d8cadbb3d71205641ba380b',
    # Default: <root>\toolchain\dist\openssl-3.5.9.tar.gz
    [string]$OpenSslArchive = '',
    [string]$OpenSslSha256 = '603F5602E2EEF00D77FBD429D34DCD5822BB301757A1BC9CDB24C670F1EB859A',
    # The perl of Git for Windows. Its Params::Check needs Locale::Maketext::Simple, which it does not ship.
    [string]$Perl = 'C:\Program Files\Git\usr\bin\perl.exe',
    # Default: <root>\toolchain\perl-lib
    [string]$PerlLib = '',
    [ValidateSet('clang-cl')][string]$Compiler = 'clang-cl',
    [int]$Jobs = 8,
    [switch]$NoAsm,
    [switch]$SkipTest
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$workspaceRoot = if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $here '..\..\..\..\..')).Path }
if (-not $Out) { $Out = Join-Path $workspaceRoot 'scratch\build\tpm-engine' }
if (-not $Llvm) { $Llvm = Join-Path $workspaceRoot 'toolchain\llvm-23.1.4-win64\bin' }
if (-not $Mingw) { $Mingw = Join-Path $workspaceRoot 'toolchain\llvm-mingw-20261020-ucrt-x86_64' }
if (-not $Libtpms) { $Libtpms = Join-Path $workspaceRoot 'src\libtpms' }
if (-not $OpenSslArchive) { $OpenSslArchive = Join-Path $workspaceRoot 'toolchain\dist\openssl-3.5.9.tar.gz' }
if (-not $PerlLib) { $PerlLib = Join-Path $workspaceRoot 'toolchain\perl-lib' }
$tpmRoot = (Resolve-Path (Join-Path $here '..')).Path
$efiRoot = (Resolve-Path (Join-Path $here '..\..')).Path
$repo = (Resolve-Path (Join-Path $here '..\..\..\..')).Path
$crt = Join-Path $tpmRoot 'crt'
$posix = Join-Path $repo 'driver\tpm\core\posix'
$callerPwd = $PWD.ProviderPath

function Invoke-Tool([string]$exe, [string[]]$argv) {
    & $exe @argv
    if ($LASTEXITCODE -ne 0) { throw "$(Split-Path -Leaf $exe) failed ($LASTEXITCODE)" }
}
function Slash([string]$path) { $path.Replace('\', '/') }
function Resolve-FullPath([string]$path) {
    if (-not $path) { return '' }
    return [IO.Path]::GetFullPath($path, $callerPwd)
}
function ConvertTo-MsysPath([string]$path) {
    if (-not $path) { return '' }
    $normalized = $path.Replace('\', '/')
    if ($normalized -match '^/[A-Za-z](/|$)') { return $normalized }
    $full = Resolve-FullPath $path
    if ($full -match '^([A-Za-z]):[\\/](.*)$') {
        return '/' + $matches[1].ToLowerInvariant() + '/' + $matches[2].Replace('\', '/')
    }
    return $full.Replace('\', '/')
}

$wantLibtpms = if ($null -eq $LibtpmsCommit) { '' } else { $LibtpmsCommit.Trim().ToLowerInvariant() }
if ($wantLibtpms -notmatch '^[0-9a-f]{7,40}$') {
    throw "invalid -LibtpmsCommit '$LibtpmsCommit' (expected 7 to 40 hex characters)"
}

$Out = Resolve-FullPath $Out
$Llvm = Resolve-FullPath $Llvm
$Mingw = Resolve-FullPath $Mingw
$Libtpms = Resolve-FullPath $Libtpms
$OpenSslArchive = Resolve-FullPath $OpenSslArchive
$Perl = Resolve-FullPath $Perl

$clang = Join-Path $Llvm 'clang.exe'
$ar = Join-Path $Llvm 'llvm-ar.exe'
$nm = Join-Path $Llvm 'llvm-nm.exe'
$objdump = Join-Path $Llvm 'llvm-objdump.exe'
$lld = Join-Path $Llvm 'lld-link.exe'
$make = Join-Path $Mingw 'bin\mingw32-make.exe'

$savedEnv = @{}
foreach ($envName in @('TEMP', 'TMP', 'SOURCE_DATE_EPOCH', 'TZ', 'PERL5LIB', 'PATH')) {
    if (Test-Path -LiteralPath "Env:$envName") {
        $savedEnv[$envName] = @{ Exists = $true; Value = [Environment]::GetEnvironmentVariable($envName, 'Process') }
    } else {
        $savedEnv[$envName] = @{ Exists = $false; Value = $null }
    }
}
$exitCode = 0
try {
$objTpms = Join-Path $Out 'obj-libtpms'
$objOwn = Join-Path $Out 'obj-own'
$objTest = Join-Path $Out 'obj-test'
New-Item -ItemType Directory -Force $Out, $objTpms, $objOwn, $objTest | Out-Null
$env:TEMP = Join-Path $Out 'tmp'; $env:TMP = $env:TEMP
New-Item -ItemType Directory -Force $env:TEMP | Out-Null
$env:SOURCE_DATE_EPOCH = '0'
$env:TZ = 'UTC'

# The flags of the stage (tools\efi\stage\build.ps1), with one section for each function and datum so that /opt:ref
# of the stage link keeps only what the stage calls.
$stageFlags = @('--target=x86_64-unknown-windows', '-std=c11', '-O2', '-ffreestanding', '-fno-builtin', '-nostdlibinc',
    '-fno-stack-protector', '-mno-stack-arg-probe', '-mno-red-zone', '-mno-avx', '-mno-avx2', '-mno-fma',
    '-fno-ident', '-mno-incremental-linker-compatible', '-ffunction-sections', '-fdata-sections')
# The stage target is the Microsoft x64 ABI, so clang defines _WIN32, _WIN64 and _MSC_VER. OpenSSL and libtpms then
# take their Windows paths (windows.h, _ftime_s, _byteswap_*), which a freestanding image does not have. edk2
# CryptoPkg undefines the same three macros for OpenSSL. The ABI stays that of the target.
$noWindows = @('-U_WIN32', '-U_WIN64', '-U_MSC_VER')
# libtpms needs __GNUC__ or _MSC_VER (TPMCmd\tpm\include\tpm_public\CompilerDependencies.h). The Windows core builds
# it with llvm-mingw clang, which says GCC 4.2.1; the engine takes the same branch, so that the clock, the entropy
# and the byte order code are the same on both sides of the handoff.
$asGcc = @('-D__GNUC__=4', '-D__GNUC_MINOR__=2', '-D__GNUC_PATCHLEVEL__=1')
$platformHeader = Join-Path $here 'ossl_platform.h'
$sslPrefixMaps = @(
    "-ffile-prefix-map=$(Slash $Out)=/bc250-out",
    "-ffile-prefix-map=$(Slash $repo)=/bc250-repo"
)
$allPrefixMaps = @(
    "-ffile-prefix-map=$Out=/bc250-out",
    "-ffile-prefix-map=$(Slash $Out)=/bc250-out",
    "-ffile-prefix-map=$repo=/bc250-repo",
    "-ffile-prefix-map=$(Slash $repo)=/bc250-repo",
    "-ffile-prefix-map=$Libtpms=/bc250-libtpms",
    "-ffile-prefix-map=$(Slash $Libtpms)=/bc250-libtpms"
)

# ---- the inputs
$rawLibtpmsHead = (& git -C $Libtpms rev-parse HEAD) -join "`n"
if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($rawLibtpmsHead)) {
    throw "libtpms at $Libtpms failed git rev-parse HEAD (exit $LASTEXITCODE)"
}
$libtpmsHead = $rawLibtpmsHead.Trim()
if ($libtpmsHead -notmatch '^[0-9a-f]{40}$') {
    throw "libtpms at $Libtpms has no valid 40-char HEAD commit: $libtpmsHead"
}
if ($wantLibtpms.Length -eq 40) {
    if ($libtpmsHead -cne $wantLibtpms) { throw "libtpms at $Libtpms is $libtpmsHead, not $wantLibtpms" }
} elseif (-not $libtpmsHead.StartsWith($wantLibtpms, [StringComparison]::Ordinal)) {
    throw "libtpms at $Libtpms is $libtpmsHead, does not match $wantLibtpms"
}
if (& git -C $Libtpms status --porcelain) { throw "libtpms at $Libtpms has local changes" }
if ((Get-FileHash -Algorithm SHA256 $OpenSslArchive).Hash -ne $OpenSslSha256) { throw "$OpenSslArchive is not the pinned OpenSSL 3.5.9" }
$rawRepoHead = (& git -C $repo rev-parse HEAD) -join "`n"
if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($rawRepoHead)) {
    throw "repository at $repo failed git rev-parse HEAD (exit $LASTEXITCODE)"
}
$repoHead = $rawRepoHead.Trim()
if ($repoHead -notmatch '^[0-9a-f]{40}$') {
    throw "repository at $repo has no valid 40-char HEAD commit: $repoHead"
}

# ---- OpenSSL libcrypto
# The options follow edk2 CryptoPkg (OpensslLib) where they apply: no threads, no files, no sockets, no dynamic
# loading, no configuration file, no error strings, and the seed source of tpm\engine\ossl_seed.c. The algorithms
# that libtpms uses stay: RSA, ECC, AES, Camellia, TDES, SM4, the SHA families and the KDFs. The post-quantum
# algorithms are out: libtpms 165c303 does not use them.
$sslTarget = if ($NoAsm) { 'BC250-UEFI-x86_64-noasm' } else { 'BC250-UEFI-x86_64' }
$sslOptions = @('no-shared', 'no-pic', 'no-threads', 'no-tests', 'no-apps', 'no-docs', 'no-sock', 'no-dgram',
    'no-dso', 'no-engine', 'no-dynamic-engine', 'no-module', 'no-autoload-config', 'no-afalgeng', 'no-capieng',
    'no-padlockeng', 'no-devcryptoeng', 'no-loadereng', 'no-winstore', 'no-ktls', 'no-async', 'no-ui-console',
    'no-filenames', 'no-posix-io', 'no-secure-memory', 'no-stdio', 'no-err', 'no-atexit', 'no-makedepend', 'no-http',
    'no-ocsp', 'no-cmp', 'no-cms', 'no-ts', 'no-ct', 'no-srp', 'no-ssl', 'no-tls', 'no-dtls', 'no-quic', 'no-ml-kem',
    'no-ml-dsa', 'no-slh-dsa', '--with-rand-seed=none')
if ($NoAsm) { $sslOptions = @('no-asm') + $sslOptions }
$sslConf = Join-Path $here 'openssl\bc250-uefi.conf'
# Keep crypto/buildinf.h independent of host paths: build_generated receives canonical path-free CFLAGS,
# while libcrypto.a compiles with the repo include paths and -ffile-prefix-map.
$sslGenCflags = ($stageFlags + $noWindows + @('-w')) -join ' '
$sslCflags = ($stageFlags + $noWindows + $sslPrefixMaps + @('-w', "-I$(Slash "$crt\include")", '-include', (Slash $platformHeader))) -join ' '
$ssl = Join-Path $Out 'openssl-3.5.9'
$stamp = Join-Path $Out 'openssl.stamp'
$wanted = ($sslTarget, (Get-FileHash -Algorithm SHA256 $sslConf).Hash, ($sslOptions -join ' '), $sslGenCflags,
    (Get-FileHash -Algorithm SHA256 $platformHeader).Hash) -join "`n"
$buildPath = "$Llvm;$Mingw\bin;$(Split-Path -Parent $Perl);$env:PATH"
$perlLibMsys = ConvertTo-MsysPath $PerlLib
$env:PERL5LIB = $perlLibMsys
if (-not (Test-Path $stamp) -or (Get-Content -Raw $stamp) -ne $wanted -or -not (Test-Path (Join-Path $ssl 'configdata.pm'))) {
    # A changed configuration starts from the release archive: objects of another configuration must not stay.
    if (Test-Path $ssl) { Remove-Item -Recurse -Force $ssl }
    Remove-Item -Force $stamp -ErrorAction SilentlyContinue
    Write-Host 'extract OpenSSL 3.5.9'
    Invoke-Tool 'tar' @('-xzf', $OpenSslArchive, '-C', $Out)
    Write-Host "configure OpenSSL for $sslTarget"
    Copy-Item -LiteralPath $sslConf -Destination (Join-Path $ssl 'bc250-uefi.conf') -Force
    Push-Location $ssl
    try {
        $old = $env:PATH; $env:PATH = $buildPath
        & $Perl Configure '--config=bc250-uefi.conf' $sslTarget @sslOptions CC=clang.exe AR=llvm-ar.exe RANLIB=llvm-ranlib.exe 'CFLAGS=-O2' | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "OpenSSL Configure failed ($LASTEXITCODE)" }
    } finally { $env:PATH = $old; Pop-Location }
    Set-Content -NoNewline -Encoding ascii $stamp $wanted
}
Write-Host 'compile OpenSSL libcrypto'
Push-Location $ssl
try {
    $old = $env:PATH; $env:PATH = $buildPath
    $makeLog = Join-Path $Out 'openssl-make.log'
    # Regenerate buildinf.h with canonical path-free CFLAGS and SOURCE_DATE_EPOCH=0 before libcrypto.a.
    Remove-Item -Force (Join-Path $ssl 'crypto\buildinf.h') -ErrorAction SilentlyContinue
    & $make -j $Jobs "CFLAGS=$sslGenCflags" build_generated 'crypto/buildinf.h' *> $makeLog
    if ($LASTEXITCODE -ne 0) {
        Get-Content $makeLog | Where-Object { $_ -match 'error' } | Select-Object -First 20
        throw "OpenSSL make build_generated failed ($LASTEXITCODE), log $makeLog"
    }
    & $make -j $Jobs "CFLAGS=$sslCflags" 'ARFLAGS=qcD' libcrypto.a *> $makeLog
    if ($LASTEXITCODE -ne 0) {
        Get-Content $makeLog | Where-Object { $_ -match 'error' } | Select-Object -First 20
        throw "OpenSSL make libcrypto.a failed ($LASTEXITCODE), log $makeLog"
    }
} finally { $env:PATH = $old; Pop-Location }
$libcrypto = Join-Path $ssl 'libcrypto.a'

# ---- libtpms, TPM 2 part
@'
#define WITH_TPM2 1
#define USE_OPENSSL_CRYPTO_LIBRARY 1
'@ | Set-Content -Encoding ascii (Join-Path $Out 'config.h')
$t = Join-Path $Libtpms 'src\tpm2'
# libtpms keeps include\libtpms\tpm_library.h out of its repository and makes it at configure time, so a clean
# checkout of the pinned commit does not hold it. src\tpm_library.c includes it. The header is made here, under
# -Out, and its directories go in front of the checkout's own: the checkout is read only, and an old working tree
# that still holds a copy does not decide the build.
$tpmsGen = Join-Path $Out 'libtpms-gen'
& (Join-Path $PSScriptRoot '..\gen-libtpms-headers.ps1') -Libtpms $Libtpms -Out $tpmsGen
# The define set of the Windows core (driver\tpm\core\build.ps1): the upstream build (src\Makefile.am) with
# RADIX_BITS for x64 and the POSIX branches. The same set on both sides keeps the state blobs compatible.
$tpmsDefines = @('-include', 'tpm_library_conf.h', '-DTPM_LIBTPMS_CALLBACKS', '-DTPM_NV_DISK', '-D_POSIX_', '-DTPM_POSIX',
    '-DRADIX_BITS=64', '-D__linux__')
$sslInclude = @("-I$ssl\include")
$tpmsInclude = @("-I$Out", "-I$tpmsGen", "-I$tpmsGen\libtpms", "-I$Libtpms\src", "-I$Libtpms\include", "-I$Libtpms\include\libtpms",
    "-I$t", "-I$t\crypto\openssl", "-I$t\TPMCmd\Platform\include", "-I$t\TPMCmd\Simulator\include",
    "-I$t\TPMCmd\Simulator\include\prototypes", "-I$t\TPMCmd\TpmConfiguration", "-I$t\TPMCmd\tpm\include",
    "-I$t\TPMCmd\tpm\include\private", "-I$t\TPMCmd\tpm\include\private\prototypes",
    "-I$t\TPMCmd\tpm\cryptolibs\common\include", "-I$t\TPMCmd\tpm\cryptolibs\TpmBigNum\include",
    "-I$t\TPMCmd\tpm\cryptolibs\TpmBigNum\include\TpmBigNum", "-I$t\TPMCmd\tpm\cryptolibs",
    "-I$t\TPMCmd\tpm\cryptolibs\Ossl", "-I$t\TPMCmd\tpm\cryptolibs\Ossl\include",
    "-I$t\TPMCmd\tpm\cryptolibs\Ossl\include\Ossl")
# The C runtime first; then the POSIX stand-ins of the Windows core (regex.h, netinet\in.h), which both builds share.
# Some libtpms files use printf functions and get <stdio.h> only through the OpenSSL headers, which leave it out
# with no-stdio: -include stdio.h gives it back.
$tpmsFlags = $stageFlags + $noWindows + $asGcc + $allPrefixMaps + @('-w', '-include', $platformHeader, '-include', 'stdio.h', "-I$crt\include", "-I$posix") +
    $tpmsDefines + $sslInclude + $tpmsInclude
$tpmsSources = @(Get-ChildItem -Recurse -File -Filter *.c $t | Where-Object Name -ne 'TPMCmdp.c' | ForEach-Object FullName)
# TPMCmdp.c is the simulator's power and command signals over a TCP socket; posix\signals.c of the Windows core has
# the same bodies without the socket.
$tpmsSources += Join-Path $posix 'signals.c'
$tpmsSources += @('disabled_interface.c', 'tpm_debug.c', 'tpm_library.c', 'tpm_memory.c', 'tpm_nvfile.c',
    'tpm_tpm2_interface.c', 'tpm_tpm2_tis.c') | ForEach-Object { Join-Path $Libtpms "src\$_" }
[Array]::Sort($tpmsSources, [StringComparer]::Ordinal)
Remove-Item "$objTpms\*.o" -Force -ErrorAction SilentlyContinue
Write-Host "compile libtpms ($($tpmsSources.Count) files)"
$failed = $tpmsSources | ForEach-Object -ThrottleLimit $Jobs -Parallel {
    $o = Join-Path $using:objTpms ('tpms_' + [IO.Path]::GetFileNameWithoutExtension($_) + '.o')
    $err = & $using:clang @using:tpmsFlags -c $_ -o $o 2>&1
    if ($LASTEXITCODE -ne 0) { "FAIL $_ :: $(($err | Where-Object { $_ -match 'error' } | Select-Object -First 3) -join ' | ')" }
}
if ($failed) { $failed; throw 'libtpms compile failed' }

# ---- our code: the C runtime and the engine, with the warnings of the stage
$strict = @('-Wall', '-Wextra', '-Werror')
Remove-Item "$objOwn\*.o" -Force -ErrorAction SilentlyContinue
Write-Host 'compile the C runtime and the engine'
foreach ($source in @(Get-ChildItem "$crt\*.c" | Sort-Object Name)) {
    Invoke-Tool $clang ($stageFlags + $allPrefixMaps + $strict + @("-I$crt\include", "-I$crt", '-c', $source.FullName,
        '-o', (Join-Path $objOwn "crt_$($source.BaseName -replace '^crt_','').o")))
}
# The engine includes the headers of OpenSSL and libtpms: the same macro set as their objects, and -isystem so that
# their own warnings do not count as ours.
$engineFlags = $stageFlags + $noWindows + $allPrefixMaps + $strict + @('-include', $platformHeader, "-I$crt\include", "-I$crt", "-I$here",
    '-isystem', "$ssl\include", '-isystem', $tpmsGen, '-isystem', "$Libtpms\include")
foreach ($source in @(Get-ChildItem "$here\*.c" | Sort-Object Name)) {
    Invoke-Tool $clang ($engineFlags + @("-I$repo\driver\tpm", '-c', $source.FullName, '-o', (Join-Path $objOwn "engine_$($source.BaseName).o")))
}
# The AES-256-GCM of the state file: one source with the Windows core (driver\tpm\gcm_openssl.c).
Invoke-Tool $clang ($engineFlags + @("-I$repo\driver\tpm", '-c', (Join-Path $repo 'driver\tpm\gcm_openssl.c'), '-o', (Join-Path $objOwn 'engine_gcm_openssl.o')))

# ---- the archive
$lib = Join-Path $Out 'tpm_engine.lib'
Remove-Item $lib -Force -ErrorAction SilentlyContinue
$ownObjs = @(Get-ChildItem "$objOwn\*.o" | ForEach-Object FullName)
$tpmsObjs = @(Get-ChildItem "$objTpms\*.o" | ForEach-Object FullName)
[Array]::Sort($ownObjs, [StringComparer]::Ordinal)
[Array]::Sort($tpmsObjs, [StringComparer]::Ordinal)
$members = $ownObjs + $tpmsObjs
Invoke-Tool $ar (@('qcD', '--format=coff', $lib) + $members)
# The members of libcrypto.a go in as members (L), not as a nested archive.
Invoke-Tool $ar @('qcLD', '--format=coff', $lib, $libcrypto)
Invoke-Tool $ar @('sD', $lib)

# ---- the symbol check: every symbol that a member needs is defined in the archive, and no symbol is defined twice
Write-Host 'symbol check'
# Symbol names are case sensitive (d2i_ECPKPARAMETERS and d2i_ECPKParameters are two functions).
$defined = New-Object 'System.Collections.Generic.Dictionary[string,System.Collections.Generic.List[string]]' ([StringComparer]::Ordinal)
$undefined = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::Ordinal)
$member = ''
foreach ($line in (& $nm -A -g --no-sort $lib 2>$null)) {
    if ($line -notmatch '^.*\.lib:([^:]+):\s+(?:([0-9a-f]+)\s+)?([A-Za-z])\s+(\S+)$') { continue }
    $member = $matches[1]; $type = $matches[3]; $name = $matches[4]
    if ($type -eq 'U') { [void]$undefined.Add($name) }
    elseif ($type -cmatch '^[TDBRC]$') {
        if (-not $defined.ContainsKey($name)) { $defined[$name] = New-Object System.Collections.Generic.List[string] }
        $defined[$name].Add($member)
    }
}
$missing = @($undefined | Where-Object { -not $defined.ContainsKey($_) } | Sort-Object)
# The constants that clang puts in COMDAT sections with "any" selection (string literals ??_C@, vector and floating
# point constants __xmm@ and __real@) are in many members by design; the linker keeps one.
$twice = @($defined.Keys | Where-Object { $defined[$_].Count -gt 1 -and $_ -notmatch '^(\?\?_C@|__xmm@|__ymm@|__real@)' } | Sort-Object)
"members {0}, defined symbols {1}, undefined references {2}" -f $members.Count, $defined.Count, $undefined.Count
if ($missing) { "undefined in the archive: $($missing -join ' ')"; throw 'tpm_engine.lib has undefined symbols' }
if ($twice) { "defined twice: $(($twice | ForEach-Object { "$_ ($($defined[$_] -join ', '))" }) -join '; ')"; throw 'tpm_engine.lib defines symbols twice' }
'every symbol that a member needs is defined in tpm_engine.lib; none is defined twice'
"tpm_engine.lib {0} bytes" -f (Get-Item $lib).Length

# ---- UEFI ABI AVX/XCR0 safety gate
Write-Host 'UEFI AVX safety check'
if (-not (Test-Path -LiteralPath $objdump -PathType Leaf)) {
    throw "UEFI ABI gate failed: llvm-objdump.exe not found at $objdump"
}
$avxInsnPattern = '^\s*[0-9a-f]+:\s+(?:v[a-z0-9]+\b|.*%[yz]mm[0-9]+\b)'
function Find-AvxInObject([string]$path) {
    $dis = & $objdump -d --no-show-raw-insn $path
    if ($LASTEXITCODE -ne 0) { throw "llvm-objdump failed ($LASTEXITCODE) on $path" }
    $hits = New-Object System.Collections.Generic.List[string]
    foreach ($line in $dis) {
        $clean = ($line -replace '<[^>]*>', '') -replace '#.*$', ''
        if ($clean -match $avxInsnPattern) {
            $hits.Add($line.Trim())
            if ($hits.Count -ge 3) { break }
        }
    }
    return @($hits)
}

$avxBad = @()
foreach ($objFile in @(Get-ChildItem "$objOwn\*.o") + @(Get-ChildItem "$objTpms\*.o")) {
    $hit = Find-AvxInObject $objFile.FullName
    if ($hit.Count -gt 0) { $avxBad += "$($objFile.Name): $($hit -join ' ; ')" }
}
if ($avxBad.Count -gt 0) { throw "UEFI ABI gate failed: AVX/YMM/ZMM instructions in C objects:`n$($avxBad -join "`n")" }
if ($NoAsm) {
    $libDis = & $objdump -d --no-show-raw-insn $lib
    if ($LASTEXITCODE -ne 0) { throw "llvm-objdump failed ($LASTEXITCODE) on $lib" }
    $curMember = ''
    foreach ($line in $libDis) {
        if ($line -match '^(.+?):\s+file format\b') {
            $rawMember = $matches[1]
            if ($rawMember -match '\(([^)]+)\)$') { $curMember = [IO.Path]::GetFileName($matches[1]) }
            else { $curMember = [IO.Path]::GetFileName($rawMember) }
            continue
        }
        $clean = ($line -replace '<[^>]*>', '') -replace '#.*$', ''
        if ($clean -match $avxInsnPattern) {
            $avxBad += "${curMember}: $($line.Trim())"
            if ($avxBad.Count -ge 5) { break }
        }
    }
    if ($avxBad.Count -gt 0) { throw "UEFI ABI gate failed (-NoAsm): AVX/YMM/ZMM in tpm_engine.lib:`n$($avxBad -join "`n")" }
    'UEFI ABI check (-NoAsm): 0 AVX/YMM/ZMM instructions in CRT, libtpms, engine, and all members of tpm_engine.lib'
} else {
    if (-not $defined.ContainsKey('OPENSSL_cpuid_setup') -or -not $defined.ContainsKey('OPENSSL_ia32cap_P') -or
        -not $defined.ContainsKey('getenv')) {
        throw 'UEFI ASM gate failed: OPENSSL_cpuid_setup / OPENSSL_ia32cap_P / getenv missing from tpm_engine.lib'
    }
    # Match OpenSSL .o files against generated perlasm .s files by (directory, stem without lib*-lib- prefix).
    # Only perlasm .s objects may contain runtime-dispatched AVX paths that OPENSSL_ia32cap hard-masks out in
    # crt_stdlib.c; every C-compiled object and every non-perlasm member of tpm_engine.lib must have 0 AVX insns.
    $sslAsmKeys = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
    foreach ($sFile in Get-ChildItem -Recurse -File -Filter *.s $ssl) {
        [void]$sslAsmKeys.Add("$($sFile.DirectoryName)|$($sFile.BaseName)")
    }
    $sslAsmMemberNames = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
    $sslCObjCount = 0
    $sslAsmObjCount = 0
    foreach ($oFile in Get-ChildItem -Recurse -File -Filter *.o $ssl) {
        $stem = $oFile.BaseName -replace '^lib[a-z0-9_-]+-lib-', ''
        $key = "$($oFile.DirectoryName)|$stem"
        if ($sslAsmKeys.Contains($key)) {
            $sslAsmObjCount++
            [void]$sslAsmMemberNames.Add($oFile.Name)
            continue
        }
        $sslCObjCount++
        $hit = Find-AvxInObject $oFile.FullName
        if ($hit.Count -gt 0) { $avxBad += "$($oFile.Name): $($hit -join ' ; ')" }
    }
    if ($sslAsmObjCount -eq 0) { throw 'UEFI ASM gate failed: matched 0 perlasm .o files in OpenSSL build tree' }
    if ($avxBad.Count -gt 0) { throw "UEFI ABI gate failed: AVX/YMM/ZMM in OpenSSL C objects:`n$($avxBad -join "`n")" }

    # Also scan every non-perlasm .o member directly inside the final tpm_engine.lib archive.
    $libDis = & $objdump -d --no-show-raw-insn $lib
    if ($LASTEXITCODE -ne 0) { throw "llvm-objdump failed ($LASTEXITCODE) on $lib" }
    $curMember = ''
    $skipMember = $false
    $libScanned = 0
    $libSkipped = 0
    foreach ($line in $libDis) {
        if ($line -match '^(.+?):\s+file format\b') {
            $rawMember = $matches[1]
            if ($rawMember -match '\(([^)]+)\)$') { $curMember = [IO.Path]::GetFileName($matches[1]) }
            else { $curMember = [IO.Path]::GetFileName($rawMember) }
            $skipMember = $sslAsmMemberNames.Contains($curMember)
            if ($skipMember) { $libSkipped++ } else { $libScanned++ }
            continue
        }
        if ($skipMember) { continue }
        $clean = ($line -replace '<[^>]*>', '') -replace '#.*$', ''
        if ($clean -match $avxInsnPattern) {
            $avxBad += "${curMember}: $($line.Trim())"
            if ($avxBad.Count -ge 5) { break }
        }
    }
    if ($libScanned -eq 0 -or $libSkipped -eq 0) { throw "UEFI ASM gate failed: archive scan counts invalid (scanned=$libScanned skipped=$libSkipped)" }
    if ($avxBad.Count -gt 0) { throw "UEFI ABI gate failed: AVX/YMM/ZMM in non-perlasm tpm_engine.lib members:`n$($avxBad -join "`n")" }
    "UEFI ABI check (ASM): 0 AVX/YMM/ZMM across $sslCObjCount OpenSSL C objects and $libScanned non-perlasm tpm_engine.lib members ($libSkipped perlasm members skipped; $sslAsmObjCount mingw64 perlasm units)"
}

# ---- the size in a UEFI image: a probe application that calls each function of tpm_engine.h, linked as the stage is
# linked, with the efl_libc.o of the stage (so the six functions of crt_mem.c come from the stage, as they will).
Write-Host 'link the size probe (UEFI application)'
$efiLibc = Join-Path $objTest 'efl_libc.o'
Invoke-Tool $clang ($stageFlags + $strict + @("-I$efiRoot\lib\include", "-I$efiRoot\lib\include\libc", '-c',
    (Join-Path $efiRoot 'lib\efl_libc.c'), '-o', $efiLibc))
Invoke-Tool $clang ($stageFlags + $strict + @("-I$here", '-c', (Join-Path $here 'test\size_probe.c'), '-o', (Join-Path $objTest 'size_probe.o')))
$linkFlags = @('/nologo', '/nodefaultlib', '/machine:x64', '/opt:ref', '/Brepro', '/debug:none')
$probe = Join-Path $Out 'size_probe.efi'
$empty = Join-Path $Out 'size_probe_empty.efi'
Invoke-Tool $lld ($linkFlags + @('/entry:efi_main', '/subsystem:efi_application', "/out:$probe", (Join-Path $objTest 'size_probe.o'), $efiLibc, $lib))
Invoke-Tool $clang ($stageFlags + $strict + @('-DSIZE_PROBE_EMPTY', "-I$here", '-c', (Join-Path $here 'test\size_probe.c'), '-o', (Join-Path $objTest 'size_probe_empty.o')))
Invoke-Tool $lld ($linkFlags + @('/entry:efi_main', '/subsystem:efi_application', "/out:$empty", (Join-Path $objTest 'size_probe_empty.o'), $efiLibc))
# Every member at once (/wholearchive), without efl_libc.o: lld-link refuses a symbol that two members define and a
# symbol that no member defines. This is the link-level form of the symbol check above.
$whole = Join-Path $Out 'size_probe_whole.efi'
Invoke-Tool $lld ($linkFlags + @('/entry:efi_main', '/subsystem:efi_application', "/out:$whole", (Join-Path $objTest 'size_probe.o'), "/wholearchive:$lib"))
'all members of tpm_engine.lib link together into one UEFI image'
"the engine in a UEFI image: {0} bytes ({1} bytes with the engine, {2} without)" -f `
    ((Get-Item $probe).Length - (Get-Item $empty).Length), (Get-Item $probe).Length, (Get-Item $empty).Length

$libSha256 = (Get-FileHash -Algorithm SHA256 $lib).Hash
$libBytes = (Get-Item $lib).Length
$meta = [ordered]@{
    compiler          = $Compiler
    libtpms_commit    = $libtpmsHead
    no_asm            = [bool]$NoAsm
    openssl_sha256    = $OpenSslSha256.ToUpperInvariant()
    openssl_target    = $sslTarget
    repo_commit       = $repoHead
    tpm_engine_bytes  = $libBytes
    tpm_engine_sha256 = $libSha256
}
$metaJson = ($meta | ConvertTo-Json -Depth 4) + "`n"
[IO.File]::WriteAllText((Join-Path $Out 'tpm-engine-build.json'), $metaJson, [Text.UTF8Encoding]::new($false))
"$libSha256  tpm_engine.lib" | Set-Content -Encoding ascii (Join-Path $Out 'SHA256SUMS')
Write-Host "tpm_engine.lib $libBytes bytes, SHA256 $libSha256"

if (-not $SkipTest) {
    # ---- the host test: the same archive in a Windows console program, with a host binding (test\host_binding.c)
    Write-Host 'compile and link the host test'
    $hostSources = @('host_binding.c', 'engine_test.c', 'tpm_cmd.c')
    $hostTestDefines = if ($NoAsm) { @() } else { @('-DENGINE_TEST_ASM') }
    foreach ($name in $hostSources) {
        Invoke-Tool $clang ($stageFlags + $strict + $hostTestDefines + @("-I$crt\include", "-I$crt", "-I$here", "-I$here\test", '-c',
            (Join-Path $here "test\$name"), '-o', (Join-Path $objTest ([IO.Path]::ChangeExtension($name, '.o')))))
    }
    $test = Join-Path $Out 'engine_test.exe'
    $importLibs = @((Join-Path $Mingw 'x86_64-w64-mingw32\lib\libkernel32.a'), (Join-Path $Mingw 'x86_64-w64-mingw32\lib\libbcrypt.a'))
    Invoke-Tool $lld ($linkFlags + @('/entry:host_entry', '/subsystem:console', "/out:$test") +
        @($hostSources | ForEach-Object { Join-Path $objTest ([IO.Path]::ChangeExtension($_, '.o')) }) + @($lib) + $importLibs)

    Write-Host 'run the host test'
    & $test
    $code = $LASTEXITCODE
    Write-Host "engine host test exit code $code"
    if ($code -ne 0) {
        $exitCode = $code
    } else {
        # Each mutation breaks one check on purpose (engine_test.c). A mutation that passes means that its check proves
        # nothing, so the build fails.
        foreach ($mutation in @('pcr-after-resume', 'volatile-intact', 'gcm-tag')) {
            $lines = & $test "--mutate=$mutation"
            $mutationCode = $LASTEXITCODE
            $lines | Where-Object { $_ -match '^  FAIL |^(PASS|FAIL):' } | ForEach-Object { Write-Host "  $_" }
            if ($mutationCode -eq 0) { throw "the mutation $mutation passed: its check does not detect the fault" }
            Write-Host "mutation $mutation fails as required (exit code $mutationCode)"
        }
    }
}
} finally {
    foreach ($envName in $savedEnv.Keys) {
        if ($savedEnv[$envName].Exists) {
            [Environment]::SetEnvironmentVariable($envName, $savedEnv[$envName].Value, 'Process')
        } else {
            Remove-Item -LiteralPath "Env:$envName" -ErrorAction SilentlyContinue
        }
    }
}
exit $exitCode
