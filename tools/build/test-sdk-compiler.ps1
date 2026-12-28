# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host-only argument boundary controls. No compiler or GPU work is started.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'umd-compiler.ps1')
function Invoke-Bc250UmdCompiler {
    $script:captured = @($args)
    $global:LASTEXITCODE = 19
}
$inputArgs = @('/c','/GL','/FC','/we4229','/we4440','/IP:\kits\microsoft.windows.sdk.cpp\c\Include\um',
    '/IP:\project\include','/link','/DEBUG','/LIBPATH:P:\lib','kernel32.lib')
Invoke-Bc250SdkCompiler -Exe 'clang-cl.exe' -Arguments $inputArgs -Arch x64 -Roots @('P:\project')
if ($LASTEXITCODE -ne 19) { throw 'Compiler failure exit was lost' }
$separator = [Array]::IndexOf($script:captured,'/link')
foreach ($expected in '/clang:-march=x86-64-v3', '/clang:-mtune=znver2') {
    $prefix = $expected.Split('=')[0] + '='
    $last = $script:captured[0..($separator - 1)] | Where-Object { $_.StartsWith($prefix) } | Select-Object -Last 1
    if ($last -cne $expected) { throw "Wrong x64 CPU option. Expected $expected, got $last" }
}
$tail = @($script:captured | Select-Object -Skip $separator)
if (($tail -join '|') -ne '/link|/DEBUG|/LIBPATH:P:\lib|kernel32.lib') { throw 'Linker tail changed' }
foreach($flag in @('/GL','/FC','/we4229','/we4440')) {
    if($flag -in $script:captured) { throw "MSVC-only compiler flag remains: $flag" }
}
foreach($flag in @('/IP:\project\include','/imsvcP:\kits\microsoft.windows.sdk.cpp\c\Include\um',
    '--target=x86_64-pc-windows-msvc','/clang:-Werror=ignored-attributes')) {
    $at=[Array]::IndexOf($script:captured,$flag)
    if($at -lt 0 -or $at -ge $separator) { throw "Compile flag missing or sent to linker: $flag" }
}
Invoke-Bc250SdkCompiler -Exe 'cl.exe' -Arguments $inputArgs
if(($script:captured -join '|') -ne ((@('cl.exe')+$inputArgs) -join '|')) { throw 'MSVC arguments changed' }
Invoke-Bc250SdkCompiler -Exe 'clang-cl.exe' -Arguments @('/c','file.cpp') -Arch x86
if('--target=i686-pc-windows-msvc' -notin $script:captured -or '/link' -in $script:captured) {
    throw 'Compile-only x86 invocation changed'
}
# The HIP modules have another compiler driver and leave no compilation database. Every recipe that compiles a HIP
# source must therefore take the baseline from the helper: the host pass gets the two options, the device pass none.
if ((@(Get-Bc250HipHostFlags) -join ' ') -cne '-Xarch_host -march=x86-64-v3 -Xarch_host -mtune=znver2') {
    throw 'Wrong CPU options for the host pass of a HIP module'
}
$compute = Join-Path $PSScriptRoot '../../compute'
$sources = @(Get-ChildItem $compute -Recurse -File -Filter *.ps1) + @(Get-Item (Join-Path $PSScriptRoot 'umd-compiler.ps1'))
$recipes = @($sources | ForEach-Object {
    $code = @(Get-Content -LiteralPath $_.FullName | Where-Object { $_ -notmatch '^\s*#' }) -join "`n"
    $lists = [regex]::Matches($code, "'-x',\s*'hip'").Count
    if ($lists) {
        $safe = [regex]::Matches($code, "@\(Get-Bc250HipHostFlags\) \+ @\('-x',\s*'hip'").Count
        if ($safe -ne $lists) { throw "$($_.Name): a HIP compile without the CPU baseline ($safe of $lists)" }
        $_.Name
    }
})
if ('build-rebuilt-controls.ps1' -notin $recipes -or 'build-hipblas.ps1' -notin $recipes -or 'umd-compiler.ps1' -notin $recipes) {
    throw 'The recipes of the shipped HIP modules, or the options of the probes, were not found'
}
if ((@(Get-Bc250HipProbeFlags 'X') -join ' ') -cne ('-Xarch_host -march=x86-64-v3 -Xarch_host -mtune=znver2 -x hip ' +
        '--offload-arch=gfx1013 --target=x86_64-pc-windows-msvc -nogpuinc -nogpulib -O2 -std=c++17 -Wall -Wextra -Werror -IX')) {
    throw 'Wrong options of a HIP probe'
}
# BD-266: the MSVC half of the SDK boundary control must write its object into -Out, not into the current
# directory, which the parallel rows of a release set share. The cl.exe stand-in records its arguments and stops
# the control before any program runs.
function Invoke-Bc250UmdCompiler { $global:LASTEXITCODE = 0 }
function cl.exe { $script:clArgs = @($args); throw 'BD266-STOP' }
$sdkOut = Join-Path $PSScriptRoot 'bd266-never-created'
$script:clArgs = @()
try { Test-Bc250ClangSdk -CompilerExe 'clang-cl.exe' -Flags @('/IP:\project\include') -Out $sdkOut }
catch { if ($_.Exception.Message -ne 'BD266-STOP') { throw } }
if (-not $script:clArgs.Count) { throw 'BD-266 control: the MSVC boundary build was not reached' }
$expectedFo = '/Fo' + (Join-Path $sdkOut 'umd-compiler-sdk-test.obj')
if ($expectedFo -notin $script:clArgs) {
    throw "BD-266: the MSVC boundary build has no $expectedFo; its object goes into the current directory"
}
if (@($script:clArgs | Where-Object { $_ -like '/Fo*' }).Count -ne 1) { throw 'BD-266: more than one /Fo' }
"PASS: the CPU baseline reaches the host pass in all $($recipes.Count) files that compile a HIP source"
'PASS: standalone SDK compiler boundaries, SDK includes, architectures and exit propagation'
'PASS: the SDK boundary control writes its MSVC object into -Out (BD-266)'
