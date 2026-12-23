# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Builds and runs the host test of the identity of a volume (volume_test.c) with the address and undefined-behaviour
# sanitizers of the llvm-mingw clang of the workspace. The test reads the volumes of this computer and writes
# nothing on them.
#
#   pwsh driver\common\test\run.ps1
#   pwsh driver\common\test\run.ps1 -Out P:\BC-250\scratch\build\volume-test
#
# Everything is written under -Out, never into the repository.
param(
    [string]$Out = 'P:\BC-250\scratch\build\volume-test',
    [string]$Mingw = 'P:\BC-250\toolchain\llvm-mingw-20261020-ucrt-x86_64\bin'
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$common = (Resolve-Path (Join-Path $here '..')).Path
New-Item -ItemType Directory -Force $Out | Out-Null
$env:PATH = "$Mingw;$env:PATH"
$exe = Join-Path $Out 'volume_test.exe'
$flags = @('-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
    '-fno-sanitize-recover=undefined', '-fno-omit-frame-pointer', "-I$common")
& (Join-Path $Mingw 'x86_64-w64-mingw32-clang.exe') @flags (Join-Path $here 'volume_test.c') (Join-Path $common 'volume.c') `
    (Join-Path $common 'volume_win32.c') -o $exe
if ($LASTEXITCODE -ne 0) { throw "the build of volume_test failed ($LASTEXITCODE)" }
& $exe
exit $LASTEXITCODE
