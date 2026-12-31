# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM
# Builds tpmcored.exe, the user-mode TPM core service, and the host bridge test.
#
#   pwsh driver\tpm\core\build.ps1 -Libtpms <libtpms checkout> -OpenSsl <OpenSSL install with lib64\libcrypto.a> -Out <dir>
#
# libtpms (BSD-3-Clause) and OpenSSL (Apache-2.0) are not in this repository; PROVENANCE.md names the revisions.
# The compiler is llvm-mingw clang: libtpms needs a C library with POSIX-like headers that clang-cl does not give,
# and the posix\ stand-ins cover the rest. This is a recorded deviation from the clang-cl rule for user mode.
param(
    [Parameter(Mandatory)][string]$Libtpms,
    [Parameter(Mandatory)][string]$OpenSsl,
    [Parameter(Mandatory)][string]$Out,
    # Default: <root>\toolchain\llvm-mingw-20261020-ucrt-x86_64\bin\x86_64-w64-mingw32-clang.exe, with <root>
    # from BC250_ROOT or from the workspace that holds this repository.
    [string]$Clang = '',
    [ValidateSet('llvm-mingw')][string]$Compiler = 'llvm-mingw',
    [string]$Version = '',
    [ValidateSet('release', 'lab')][string]$Flavour = 'release',
    [string]$LibtpmsCommit = '',
    [int]$Jobs = 8
)
$ErrorActionPreference = 'Stop'
$Flavour = $Flavour.ToLowerInvariant()
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$tpm = Split-Path $here
$repo = (Resolve-Path (Join-Path $tpm '..\..')).Path
$callerPwd = $PWD.ProviderPath

function Slash([string]$path) { $path.Replace('\', '/') }
function Resolve-FullPath([string]$path) {
    if (-not $path) { return '' }
    return [IO.Path]::GetFullPath($path, $callerPwd)
}

$workspaceRoot = if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $repo '..')).Path }
if (-not $Clang) { $Clang = Join-Path $workspaceRoot 'toolchain\llvm-mingw-20261020-ucrt-x86_64\bin\x86_64-w64-mingw32-clang.exe' }
$Out = Resolve-FullPath $Out
$Libtpms = Resolve-FullPath $Libtpms
$OpenSsl = Resolve-FullPath $OpenSsl
$Clang = Resolve-FullPath $Clang

if ($LibtpmsCommit) {
    $wantLibtpms = $LibtpmsCommit.Trim().ToLowerInvariant()
    if ($wantLibtpms -notmatch '^[0-9a-f]{7,40}$') {
        throw "invalid -LibtpmsCommit '$LibtpmsCommit' (expected 7 to 40 hex characters)"
    }
    $rawHead = (& git -C $Libtpms rev-parse HEAD) -join "`n"
    if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($rawHead)) {
        throw "libtpms at $Libtpms failed git rev-parse HEAD (exit $LASTEXITCODE)"
    }
    $libtpmsHead = $rawHead.Trim()
    if ($libtpmsHead -notmatch '^[0-9a-f]{40}$') {
        throw "libtpms at $Libtpms has no valid 40-char HEAD commit: $libtpmsHead"
    }
    if ($wantLibtpms.Length -eq 40) {
        if ($libtpmsHead -cne $wantLibtpms) { throw "libtpms at $Libtpms is $libtpmsHead, not $wantLibtpms" }
    } elseif (-not $libtpmsHead.StartsWith($wantLibtpms, [StringComparison]::Ordinal)) {
        throw "libtpms at $Libtpms is $libtpmsHead, does not match $wantLibtpms"
    }
    if (& git -C $Libtpms status --porcelain) { throw "libtpms at $Libtpms has local changes" }
}

$savedEnv = @{}
foreach ($envName in @('SOURCE_DATE_EPOCH', 'TZ')) {
    if (Test-Path -LiteralPath "Env:$envName") {
        $savedEnv[$envName] = @{ Exists = $true; Value = [Environment]::GetEnvironmentVariable($envName, 'Process') }
    } else {
        $savedEnv[$envName] = @{ Exists = $false; Value = $null }
    }
}

try {
$env:SOURCE_DATE_EPOCH = '0'
$env:TZ = 'UTC'

$obj = Join-Path $Out 'obj'
if (Test-Path -LiteralPath $obj) { Remove-Item -Recurse -Force -LiteralPath $obj }
New-Item -ItemType Directory -Force $Out, $obj | Out-Null
@'
#define WITH_TPM2 1
#define USE_OPENSSL_CRYPTO_LIBRARY 1
'@ | Set-Content -Encoding ascii (Join-Path $Out 'config.h')

$prefixMaps = @(
    '-fdebug-compilation-dir=/bc250-repo',
    "-ffile-prefix-map=$Out=/bc250-out",
    "-ffile-prefix-map=$(Slash $Out)=/bc250-out",
    "-ffile-prefix-map=$repo=/bc250-repo",
    "-ffile-prefix-map=$(Slash $repo)=/bc250-repo",
    "-ffile-prefix-map=$Libtpms=/bc250-libtpms",
    "-ffile-prefix-map=$(Slash $Libtpms)=/bc250-libtpms",
    "-ffile-prefix-map=$OpenSsl=/bc250-openssl",
    "-ffile-prefix-map=$(Slash $OpenSsl)=/bc250-openssl"
)

$t = Join-Path $Libtpms 'src\tpm2'
# libtpms keeps include\libtpms\tpm_library.h out of its repository and makes it at configure time, so a clean
# checkout of the pinned commit does not hold it. src\tpm_library.c includes it. The header is made here, under
# -Out, and its directories go in front of the checkout's own: the checkout is read only, and an old working tree
# that still holds a copy does not decide the build.
$tpmsGen = Join-Path $Out 'libtpms-gen'
& (Join-Path $repo 'tools\efi\tpm\gen-libtpms-headers.ps1') -Libtpms $Libtpms -Out $tpmsGen
# The defines of the upstream build (src\Makefile.am: common_CFLAGS and libtpms_tpm2_la_CFLAGS), plus RADIX_BITS for
# x64 and __linux__, which selects the POSIX branches that the posix\ stand-ins satisfy.
# Release builds pass -DNDEBUG so neither libtpms nor our core imports CRT _assert (flavour gate).
$flavourDefines = if ($Flavour -eq 'release') { @('-DNDEBUG') } else { @() }
$defines = @('-include', 'tpm_library_conf.h', '-DTPM_LIBTPMS_CALLBACKS', '-DTPM_NV_DISK', '-D_POSIX_', '-DTPM_POSIX',
    '-DRADIX_BITS=64', '-D__linux__') + $flavourDefines
$libInc = @('-I.', "-I$here\posix", "-I$OpenSsl\include", "-I$tpmsGen", "-I$tpmsGen\libtpms",
    "-I$Libtpms\src", "-I$Libtpms\include", "-I$Libtpms\include\libtpms",
    "-I$t", "-I$t\crypto\openssl", "-I$t\TPMCmd\Platform\include", "-I$t\TPMCmd\Simulator\include",
    "-I$t\TPMCmd\Simulator\include\prototypes", "-I$t\TPMCmd\TpmConfiguration", "-I$t\TPMCmd\tpm\include",
    "-I$t\TPMCmd\tpm\include\private", "-I$t\TPMCmd\tpm\include\private\prototypes",
    "-I$t\TPMCmd\tpm\cryptolibs\common\include", "-I$t\TPMCmd\tpm\cryptolibs\TpmBigNum\include",
    "-I$t\TPMCmd\tpm\cryptolibs\TpmBigNum\include\TpmBigNum", "-I$t\TPMCmd\tpm\cryptolibs",
    "-I$t\TPMCmd\tpm\cryptolibs\Ossl", "-I$t\TPMCmd\tpm\cryptolibs\Ossl\include",
    "-I$t\TPMCmd\tpm\cryptolibs\Ossl\include\Ossl")
# Third-party code: its own warnings are not ours to fix, so -w; our files build with -Wall -Werror below.
$libFlags = @('-std=c11', '-O2', '-g', '-gcodeview', '-gno-codeview-command-line', '-w') + $prefixMaps + $defines + $libInc

# The TPM 2 sources of the upstream build (src\Makefile.am, TPM 2 part): every .c under src\tpm2, and the TPM 2
# interface files of src. The TPM 1.2 half is not built.
$sources = @(Get-ChildItem -Recurse -File -Filter *.c $t | Where-Object Name -ne 'TPMCmdp.c' | ForEach-Object FullName)
# TPMCmdp.c is the simulator's power and command signals over a TCP socket; posix\signals.c has its bodies without
# the socket.
$sources += Join-Path $here 'posix\signals.c'
$sources += @('disabled_interface.c', 'tpm_debug.c', 'tpm_library.c', 'tpm_memory.c', 'tpm_nvfile.c',
    'tpm_tpm2_interface.c', 'tpm_tpm2_tis.c') | ForEach-Object { Join-Path $Libtpms "src\$_" }
[Array]::Sort($sources, [StringComparer]::Ordinal)
Write-Host "compile libtpms ($($sources.Count) files, compiler $Compiler)"
$failed = $sources | ForEach-Object -ThrottleLimit $Jobs -Parallel {
    $o = 'obj\lib_' + [IO.Path]::GetFileNameWithoutExtension($_) + '.o'
    $extra = if ($_ -like '*tpm_library.c') { @('-include', "$using:here\posix\vdprintf.h") } else { @() }
    Push-Location $using:Out
    try {
        $err = & $using:Clang @using:libFlags @extra -c $_ -o $o 2>&1
    } finally {
        Pop-Location
    }
    if ($LASTEXITCODE -ne 0) { "FAIL $_ :: $(($err | Where-Object { $_ -match 'error:' } | Select-Object -First 1))" }
}
if ($failed) { $failed; throw 'libtpms compile failed' }

$ownFlags = @('-std=c11', '-O2', '-g', '-gcodeview', '-gno-codeview-command-line', '-Wall', '-Wextra', '-Werror', '-municode', '-DUNICODE', '-D_UNICODE') +
    $prefixMaps + $defines + $libInc
Write-Host 'compile the core'
Push-Location $Out
try {
    & $Clang @ownFlags -c (Join-Path $here 'posix\vdprintf.c') -o 'obj\own_vdprintf.o'; if ($LASTEXITCODE) { throw 'vdprintf.c' }
    & $Clang @ownFlags -c (Join-Path $here 'posix\clock_gettime.c') -o 'obj\own_clock_gettime.o'; if ($LASTEXITCODE) { throw 'clock_gettime.c' }
    & $Clang @ownFlags -c (Join-Path $here 'log_stream.c') -o 'obj\own_log_stream.o'; if ($LASTEXITCODE) { throw 'log_stream.c' }
    & $Clang @ownFlags -c (Join-Path $here 'state_store.c') -o 'obj\own_state_store.o'; if ($LASTEXITCODE) { throw 'state_store.c' }
    & $Clang @ownFlags -c (Join-Path $here 'tpmcore.c') -o 'obj\own_tpmcore.o'; if ($LASTEXITCODE) { throw 'tpmcore.c' }
    & $Clang @ownFlags -c (Join-Path $here 'tpmcored.c') -o 'obj\own_tpmcored.o'; if ($LASTEXITCODE) { throw 'tpmcored.c' }
    & $Clang @ownFlags -c (Join-Path $tpm 'handoff.c') -o 'obj\own_handoff.o'; if ($LASTEXITCODE) { throw 'handoff.c' }
    foreach ($s in @((Join-Path $tpm 'statefile.c'), (Join-Path $tpm 'gcm_openssl.c'), (Join-Path $here 'espstate.c'))) {
        & $Clang @ownFlags -c $s -o ('obj\own_' + [IO.Path]::GetFileNameWithoutExtension($s) + '.o'); if ($LASTEXITCODE) { throw $s }
    }
    & $Clang @ownFlags -c (Join-Path $tpm 'crb.c') -o 'obj\test_crb.o'; if ($LASTEXITCODE) { throw 'crb.c' }
    & $Clang @ownFlags -c (Join-Path $tpm 'test\crb_bridge_test.c') -o 'obj\test_bridge.o'; if ($LASTEXITCODE) { throw 'crb_bridge_test.c' }
} finally {
    Pop-Location
}

$lib = @(Get-ChildItem (Join-Path $obj 'lib_*.o') | ForEach-Object { "obj\$($_.Name)" })
[Array]::Sort($lib, [StringComparer]::Ordinal)
$sys = @((Join-Path $OpenSsl 'lib64\libcrypto.a'), '-lws2_32', '-lcrypt32', '-lbcrypt', '-lcfgmgr32', '-ladvapi32', '-lntdll', '-luser32')
# Static C runtime pieces: the lab has no llvm-mingw DLLs.
$linkCommon = @('-O2', '-static', '-Wl,--no-insert-timestamp')
$linkCore = $linkCommon + @('-municode', '-g', '-Wl,-s', '-Wl,--pdb=tpmcored.pdb', '-Wl,-Xlink=-pdbaltpath:%_PDB%', '-Wl,-Xlink=-pdbsourcepath:/bc250-out', '-Wl,-Xlink=-brepro')
Write-Host 'link'
$coreExe = Join-Path $Out 'tpmcored.exe'
Push-Location $Out
try {
    & $Clang @linkCore ($lib + @('obj\own_vdprintf.o', 'obj\own_clock_gettime.o', 'obj\own_log_stream.o', 'obj\own_state_store.o', 'obj\own_tpmcore.o', 'obj\own_tpmcored.o', 'obj\own_handoff.o', 'obj\own_statefile.o', 'obj\own_gcm_openssl.o', 'obj\own_espstate.o') + $sys + @('-o', 'tpmcored.exe'))
    if ($LASTEXITCODE) { throw 'link tpmcored.exe' }
    & $Clang @linkCommon ($lib + @('obj\own_vdprintf.o', 'obj\own_clock_gettime.o', 'obj\own_state_store.o', 'obj\own_tpmcore.o', 'obj\test_crb.o', 'obj\test_bridge.o') + $sys + @('-o', 'crb_bridge_test.exe'))
    if ($LASTEXITCODE) { throw 'link crb_bridge_test.exe' }
} finally {
    Pop-Location
}
# The writer of the state files, in a directory under -Out (never an EFI system partition).
& $Clang @ownFlags -c (Join-Path $tpm 'test\espstate_test.c') -o (Join-Path $obj 'test_espstate.o'); if ($LASTEXITCODE) { throw 'espstate_test.c' }
& $Clang @linkCommon -municode (@((Join-Path $obj 'test_espstate.o'), (Join-Path $obj 'own_espstate.o'), (Join-Path $obj 'own_statefile.o'), (Join-Path $obj 'own_gcm_openssl.o')) + $sys + @('-o', (Join-Path $Out 'espstate_test.exe')))
if ($LASTEXITCODE) { throw 'link espstate_test.exe' }
$espDir = Join-Path $Out 'espstate-test'
if (Test-Path $espDir) { Remove-Item -Recurse -Force $espDir }
New-Item -ItemType Directory -Force $espDir | Out-Null
& (Join-Path $Out 'espstate_test.exe') $espDir
if ($LASTEXITCODE) { throw 'espstate_test failed' }
# Synchronized log stream: post-close silence and concurrent writer vs close race.
& $Clang @ownFlags -c (Join-Path $tpm 'test\log_stream_test.c') -o (Join-Path $obj 'test_log_stream.o'); if ($LASTEXITCODE) { throw 'log_stream_test.c' }
& $Clang @linkCommon -municode @((Join-Path $obj 'test_log_stream.o'), (Join-Path $obj 'own_log_stream.o'), '-o', (Join-Path $Out 'log_stream_test.exe'))
if ($LASTEXITCODE) { throw 'link log_stream_test.exe' }
$logDir = Join-Path $Out 'log-stream-test'
if (Test-Path $logDir) { Remove-Item -Recurse -Force $logDir }
New-Item -ItemType Directory -Force $logDir | Out-Null
& (Join-Path $Out 'log_stream_test.exe') $logDir
if ($LASTEXITCODE) { throw 'log_stream_test failed' }
# The protected ProgramData namespace and handle-relative blob operations over an in-memory Windows file adapter.
& $Clang @ownFlags -c (Join-Path $tpm 'test\state_store_test.c') -o (Join-Path $obj 'test_state_store.o'); if ($LASTEXITCODE) { throw 'state_store_test.c' }
& $Clang @linkCommon @((Join-Path $obj 'test_state_store.o'), '-ladvapi32', '-o', (Join-Path $Out 'state_store_test.exe'))
if ($LASTEXITCODE) { throw 'link state_store_test.exe' }
& (Join-Path $Out 'state_store_test.exe')
if ($LASTEXITCODE) { throw 'state_store_test failed' }
if ($Version) {
    Write-Host 'version resource'
    & (Join-Path $repo 'tools\build\version-stamp.ps1') -Version $Version -Flavour $Flavour $coreExe
    if ($LASTEXITCODE -ne 0) { throw "version-stamp.ps1 failed ($LASTEXITCODE)" }
}
foreach ($f in 'tpmcored.exe', 'crb_bridge_test.exe') { '{0,9}  {1}  {2}' -f (Get-Item (Join-Path $Out $f)).Length, (Get-FileHash (Join-Path $Out $f)).Hash.Substring(0, 8), $f }
} finally {
    foreach ($envName in $savedEnv.Keys) {
        if ($savedEnv[$envName].Exists) {
            [Environment]::SetEnvironmentVariable($envName, $savedEnv[$envName].Value, 'Process')
        } else {
            Remove-Item -LiteralPath "Env:$envName" -ErrorAction SilentlyContinue
        }
    }
}
