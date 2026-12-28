# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM
# Writes the libtpms headers that the upstream build generates, so that a clean checkout of libtpms is a complete
# build input.
#
#   pwsh tools\efi\tpm\gen-libtpms-headers.ps1 -Libtpms <checkout> -Out <directory>
#
# libtpms keeps include\libtpms\tpm_library.h out of its repository (its .gitignore) and makes it from
# include\libtpms\tpm_library.h.in at configure time. A checkout of the pinned commit therefore has the template and
# not the header, while a working tree that was configured once has both. Every TPM recipe compiles src\tpm_library.c
# and needs the header, so the recipe that reads a fresh checkout failed on a missing file. This script makes the
# header from the template, with the version of configure.ac, and writes it under -Out:
#
#   <Out>\libtpms\tpm_library.h
#
# The caller puts -Out and <Out>\libtpms in front of the checkout's own include directories, so the generated header
# wins over a copy that an old working tree may still hold. The checkout itself is never written to.
param(
    [Parameter(Mandatory)][string]$Libtpms,
    [Parameter(Mandatory)][string]$Out
)
$ErrorActionPreference = 'Stop'

$template = Join-Path $Libtpms 'include\libtpms\tpm_library.h.in'
if (-not (Test-Path -LiteralPath $template)) { throw "libtpms template not found: $template" }
$configure = Join-Path $Libtpms 'configure.ac'
if (-not (Test-Path -LiteralPath $configure)) { throw "libtpms configure.ac not found: $configure" }

# AC_INIT([libtpms],[0.11.0]) gives PACKAGE_VERSION, which configure.ac splits into the three version numbers.
$text = Get-Content -LiteralPath $configure -Raw
$m = [regex]::Match($text, 'AC_INIT\(\s*\[libtpms\]\s*,\s*\[(?<v>[0-9]+\.[0-9]+\.[0-9]+)\]')
if (-not $m.Success) { throw "configure.ac of $Libtpms does not hold an AC_INIT version for libtpms" }
$parts = $m.Groups['v'].Value.Split('.')

$header = (Get-Content -LiteralPath $template -Raw).
    Replace('@LIBTPMS_VER_MAJOR@', $parts[0]).
    Replace('@LIBTPMS_VER_MINOR@', $parts[1]).
    Replace('@LIBTPMS_VER_MICRO@', $parts[2])
if ($header -match '@LIBTPMS_VER_') { throw "the template of $Libtpms holds a substitution this script does not know" }

$dir = Join-Path $Out 'libtpms'
New-Item -ItemType Directory -Force $dir | Out-Null
$path = Join-Path $dir 'tpm_library.h'
# The upstream configure step runs sed on the template and writes LF, whatever the checkout holds: git on Windows
# gives the template CRLF (core.autocrlf), so the line endings are normalised here. The result is then byte for byte
# the header that the upstream build makes. Set-Content is not used: it would write CRLF.
$header = $header.Replace("`r`n", "`n")
[IO.File]::WriteAllText($path, $header, (New-Object Text.UTF8Encoding $false))
"generated $path (libtpms $($m.Groups['v'].Value))"
