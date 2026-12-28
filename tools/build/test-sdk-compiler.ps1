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
# The faults of one recipe. It reads the words of the PowerShell syntax, so quotes, commas and comments do not matter.
# A statement that names '-x hip' must take the helper, or make graphics code only.
function Get-HipRecipeFault([string]$Code, [switch]$OwnsHelper) {
    $tokens = $errors = $null
    $ast = [Management.Automation.Language.Parser]::ParseInput($Code, [ref]$tokens, [ref]$errors)
    $words = @($tokens | Where-Object Kind -notin 'Comment', 'NewLine', 'LineContinuation', 'Comma' | ForEach-Object {
        [pscustomobject]@{ At = $_.Extent.StartOffset
            Text = if ($_ -is [Management.Automation.Language.StringToken]) { $_.Value } else { $_.Text } }
    })
    $blocks = @($ast.FindAll({ param($n) $n -is [Management.Automation.Language.StatementAst] -and
        ($n.Parent -is [Management.Automation.Language.NamedBlockAst] -or
         ($n.Parent -is [Management.Automation.Language.StatementBlockAst] -and
          $n.Parent.Parent -isnot [Management.Automation.Language.ArrayExpressionAst] -and
          $n.Parent.Parent -isnot [Management.Automation.Language.SubExpressionAst])) }, $true))
    $script:hipCompiles = 0
    for ($i = 0; $i -lt $words.Count; $i++) {
        $pair = $words[$i].Text -ceq '-x' -and $i + 1 -lt $words.Count -and $words[$i + 1].Text -match '^hip(\s|$)'
        if (-not $pair -and $words[$i].Text -cnotmatch '(^|\s)-x\s*hip(\s|$)') { continue }
        $script:hipCompiles++
        $at = $words[$i].At
        $statement = $blocks | Where-Object { $_.Extent.StartOffset -le $at -and $_.Extent.EndOffset -gt $at } | Select-Object -Last 1
        $own = @($words | Where-Object { $_.At -ge $statement.Extent.StartOffset -and $_.At -lt $statement.Extent.EndOffset }).Text
        if ('Get-Bc250HipHostFlags' -notin $own -and -not ($own -match '(^|\s)--offload-device-only(\s|$)')) {
            "line $($statement.Extent.StartLineNumber): a HIP compile without the CPU baseline"
        }
    }
    $all = @($words.Text)
    if (-not $script:hipCompiles -and $all -match '\.hip$' -and 'Get-Bc250HipProbeFlags' -notin $all) {
        'a HIP source, and no compile options for it'
    }
    if ($OwnsHelper) { return }
    if ($script:hipCompiles -and $all -match '(^|\s)-m(arch=|tune=|no-)') { 'its own CPU options beside the baseline' }
    if (@($ast.FindAll({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and
        $n.Name -match 'Get-Bc250(Cpu|HipHost|HipProbe)Flags$' }, $true)).Count) { 'its own copy of a baseline helper' }
}
$good = @(
    '$f = @(Get-Bc250HipHostFlags) + @(''-x'', ''hip'', ''-O2'')',
    '$f = @(Get-Bc250HipHostFlags)+@("-x","hip")',
    '& $clang -x hip --offload-arch=gfx1013 --offload-device-only a.hip',
    '# clang -x hip is only named here')
$bad = @(
    '& $clang -x hip --offload-arch=gfx1013 a.hip', '& $clang ''-x'' ''hip'' a.hip', '$f = @("-x", "hip", "-O2")',
    '$f = @(''-xhip'', ''-O2'')', '& $clang -O2 -o a.exe a.hip', 'Start-Process $clang -ArgumentList "-O2 -x hip a.hip"',
    '$f = @(Get-Bc250HipHostFlags) + @(''-x'', ''hip''); $f += @(''-Xarch_host'', ''-march=x86-64'')',
    'function Get-Bc250HipHostFlags { }; $f = @(Get-Bc250HipHostFlags) + @(''-x'', ''hip'')',
    '$f = @(''-x'', ''hip''); $g = @(Get-Bc250HipHostFlags)')
foreach ($code in $good) { if (@(Get-HipRecipeFault $code).Count) { throw "The HIP recipe check refuses: $code" } }
foreach ($code in $bad) { if (-not @(Get-HipRecipeFault $code).Count) { throw "The HIP recipe check admits: $code" } }

# Two files are not our host code: the CMake package gives options to projects of other people, and the script of the
# built-in values makes graphics code only. The recipe of the llama.cpp asset builds foreign code through CMake: its
# test holds a compile line as data.
# The check reads the recipes below compute, tools and driver. It leaves out evidence, whose scripts are the unchanged
# record of a measurement (one of them compiles a HIP source without the baseline), and experiments,
# from which no release takes a file.
$foreign = 'hip-config.cmake', 'test_builtin_values.py', 'test-pack-llama-asset.ps1'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$recipes = @(foreach ($file in Get-ChildItem (Join-Path $repo 'compute'), (Join-Path $repo 'tools'), (Join-Path $repo 'driver') -Recurse -File |
        Where-Object { $_.Extension -in '.ps1', '.psm1', '.cmd', '.bat', '.sh', '.py', '.cmake', '.ninja', '.mk' -or $_.Name -eq 'CMakeLists.txt' }) {
    if ($file.Name -in $foreign -or $file.FullName -eq $PSCommandPath) { continue }
    $code = [IO.File]::ReadAllText($file.FullName)
    if ($code -notmatch 'hip') { continue }
    if ($file.Extension -notin '.ps1', '.psm1') {
        if ($code -cmatch '-x["'',;\s]*hip\b') { throw "$($file.Name): a HIP compile outside a PowerShell recipe" }
        continue
    }
    $faults = @(Get-HipRecipeFault $code -OwnsHelper:($file.Name -eq 'umd-compiler.ps1'))
    if ($faults.Count) { throw "$($file.Name): $($faults -join '; ')" }
    if ($script:hipCompiles) { $file.Name }
})
foreach ($name in 'build-rebuilt-controls.ps1', 'build-hipblas.ps1', 'build-runtime.ps1', 'build.ps1', 'umd-compiler.ps1') {
    if ($name -notin $recipes) { throw "The HIP compile of $name was not found" }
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
"PASS: the CPU baseline reaches the host pass in all $($recipes.Count) files below compute, tools and driver that compile a HIP source"
'PASS: standalone SDK compiler boundaries, SDK includes, architectures and exit propagation'
'PASS: the SDK boundary control writes its MSVC object into -Out (BD-266)'
