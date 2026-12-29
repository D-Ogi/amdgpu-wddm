# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Mutation controls for log_test.c (BD-054). Each mutant of bc250kmd_cli.c must make the test fail, or the test
# proves nothing. Builds under -Out, never in the tree it reads.
#
#   pwsh tools\win\bc250kmd_cli\mutate-log-test.ps1 -Out <BC250_ROOT>\scratch\build\log-test-mutants
#
# Recorded run: evidence/windows/2026-10-03-BD-054-log-poll-controls/mutate-log-test.txt.
param(
    [string]$Tree = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path,
    [Parameter(Mandatory)][string]$Out,
    [string]$Kits = '',
    [string]$KitVersion = '10.0.26100.0',
    [ValidateSet('clang-cl','msvc')][string]$Compiler = 'clang-cl',
    [string]$MsvcReason = '',
    [string]$VsInstall = ''
)
$ErrorActionPreference = 'Stop'
$Tree = (Resolve-Path $Tree).Path
if (-not $Kits) {
    if ($env:BC250_ROOT) {
        $Kits = Join-Path $env:BC250_ROOT 'toolchain\nuget'
    } else {
        $cur = $Tree
        while ($cur) {
            $cand = Join-Path $cur 'toolchain\nuget'
            if (Test-Path -LiteralPath $cand) { $Kits = $cand; break }
            $parent = Split-Path -Parent $cur
            if ($parent -eq $cur) { break }
            $cur = $parent
        }
    }
}
if (-not $Kits -or -not (Test-Path -LiteralPath $Kits)) {
    throw "NuGet Kits directory not found; pass -Kits or set BC250_ROOT"
}
$Kits = [IO.Path]::GetFullPath($Kits)
$workspace = Split-Path (Split-Path $Kits -Parent) -Parent
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$cliDir = Join-Path $Tree 'tools\win\bc250kmd_cli'
. (Join-Path $Tree 'tools\build\umd-compiler.ps1')
$tool = Set-Bc250ToolEnvironment $Kits 'x64' $KitVersion $VsInstall
$cc = Resolve-Bc250UmdCompiler $workspace $Compiler $MsvcReason $Out 'x64' $tool.Cl
if ($Compiler -eq 'clang-cl') { $env:CL = $null; $env:_CL_ = $null }
$repro = @('/Brepro', '/FC', "/d1trimfile:$Tree")
$link = @('/Brepro') + @((Get-Bc250ReproducibleFlags $Compiler).Link)
$stateFlags = @(Get-Bc250ToolFlags $Compiler ($repro + @('/O2', '/MT', '/Z7', '/D_CRT_SECURE_NO_WARNINGS')) 'x64' @($Tree))
$stateObjects = @(& (Join-Path $Tree 'tools\state\build-objects.ps1') -Compiler $cc -Out (Join-Path $Out 'state') -Flags $stateFlags)
$testFlags = @(Get-Bc250ToolFlags $Compiler ($repro + @('/nologo', '/W4', '/WX', '/Od', '/MT', '/D_CRT_SECURE_NO_WARNINGS')) 'x64' @($Tree))
$libs = @('gdi32.lib', 'setupapi.lib', 'advapi32.lib', 'onecore.lib', 'uuid.lib')

$source = Get-Content -LiteralPath (Join-Path $cliDir 'bc250kmd_cli.c') -Raw
# The CLI of KMD 196, the one the lab ran while BD-054 was open: every log page a HardwareAccess escape.
$original196 = (& git -C $Tree show 28b89a4c:tools/win/bc250kmd_cli/bc250kmd_cli.c) -join "`n"
$mutants = [ordered]@{
    'unchanged' = $source
    'cli196-original' = $original196
    'pages-hardware-access' = $source.Replace('SendReadEscape(BC250_DEFAULT_HWID, base->Command, &log, sizeof(log), &status)',
                                              'SendEscape(BC250_DEFAULT_HWID, &log, sizeof(log), &status)')
    'no-sentinel-fixup' = $source.Replace('if (from == BC250_LOG_FROM_SUMMARY) from = base->From;', '')
    'no-count-line' = $source.Replace('escapes: %lu without adapter synchronization, %lu with HardwareAccess\n', 'escapes: %lu, %lu\n')
    # BD-097: the block beside the ring is held one at a time. A tool that does not compare the block it pages
    # with the one the driver holds now prints a short block as if it were whole.
    'block-never-replaced' = $source.Replace('base->SummaryFrom >= BC250_LOG_SUMMARY_SEQ && base->SummaryFrom != block',
                                             'base->SummaryFrom >= BC250_LOG_SUMMARY_SEQ && base->SummaryFrom == block')
    'no-summary-truncated' = $source.Replace('PrintSummaryTruncation(summaryDropped, summaryCapacity);',
                                             'PrintSummaryTruncation(0, 0); (void)summaryDropped; (void)summaryCapacity;')
    'zero-summary-dropped' = $source.Replace('summaryDropped = log.SummaryDropped;',
                                             'summaryDropped = 0;')
}
$results = @()
foreach ($name in $mutants.Keys) {
    $dir = Join-Path $Out $name
    New-Item -ItemType Directory -Force $dir | Out-Null
    if ($name -ne 'unchanged' -and $mutants[$name] -eq $source) { throw "mutant $name did not change the source" }
    # Same relative include path as the tree: <dir>\tools\win\bc250kmd_cli with driver\ and third_party\ beside it.
    $mcli = Join-Path $dir 'tools\win\bc250kmd_cli'
    $mcliTest = Join-Path $mcli 'test'
    $mkmd = Join-Path $dir 'driver\kmd'
    $mcontract = Join-Path $dir 'driver\contract'
    $mstate = Join-Path $dir 'driver\state'
    $mthird = Join-Path $dir 'third_party\linux-amdgpu'
    New-Item -ItemType Directory -Force $mcli, $mcliTest, $mkmd, $mcontract, $mstate, $mthird | Out-Null
    Copy-Item -LiteralPath (Join-Path $Tree 'driver\kmd\bc250kmd_escape.h') -Destination $mkmd -Force
    Copy-Item -LiteralPath (Join-Path $Tree 'driver\kmd\regs.generated.h') -Destination $mkmd -Force
    Copy-Item -LiteralPath (Join-Path $Tree 'driver\kmd\wave_snapshot.h') -Destination $mkmd -Force
    Copy-Item -LiteralPath (Join-Path $Tree 'driver\contract\nagi_telemetry.h') -Destination $mcontract -Force
    Copy-Item -Path (Join-Path $Tree 'driver\state\*.h') -Destination $mstate -Force
    Copy-Item -LiteralPath (Join-Path $Tree 'third_party\linux-amdgpu\dcn_2_0_1_sh_mask.h') -Destination $mthird -Force
    Copy-Item -LiteralPath (Join-Path $Tree 'third_party\linux-amdgpu\gc_10_1_0_sh_mask.h') -Destination $mthird -Force
    Copy-Item -Path (Join-Path $cliDir '*.h') -Destination $mcli -Force
    Copy-Item -LiteralPath (Join-Path $cliDir 'test\adapter_fake.h') -Destination $mcliTest -Force
    Copy-Item -LiteralPath (Join-Path $cliDir 'log_test.c') -Destination $mcli -Force
    [IO.File]::WriteAllText((Join-Path $mcli 'bc250kmd_cli.c'), $mutants[$name])
    $mutantFlags = @($testFlags)
    if ($name -eq 'cli196-original' -and $Compiler -eq 'clang-cl') {
        $mutantFlags += '-Wno-error=unused-function'
    }
    $compileOut = Invoke-Bc250UmdCompiler $cc @mutantFlags "/Fo$dir\" "/Fe$dir\log_test.exe" `
        (Join-Path $mcli 'log_test.c') @stateObjects @('/link') @link @libs 2>&1
    if ($LASTEXITCODE -ne 0) {
        $results += "$name : does not compile"
        $compileOut | ForEach-Object { Write-Warning "[$name] $_" }
        continue
    }
    $text = & "$dir\log_test.exe" 2>&1 | Out-String
    $code = $LASTEXITCODE
    $summary = ($text -split "`r?`n" | Where-Object { $_ -match '^log_test:' }) -join ''
    $fails = @($text -split "`r?`n" | Where-Object { $_ -match '^FAIL ' }).Count
    $results += ('{0} : exit {1}, {2}, {3} FAIL lines' -f $name, $code, $summary, $fails)
}
$results
if (@($results | Where-Object { $_ -match ': does not compile$' })) {
    throw 'a mutant did not compile: a control that does not compile proves nothing'
}
if (@($results | Where-Object { $_ -notmatch '^unchanged ' -and $_ -match ', 0 failures, 0 FAIL lines$' })) {
    throw 'a mutant passed log_test: the test does not see the defect it is there to catch'
}
if ($results[0] -notmatch '^unchanged : exit 0, log_test: \d+ checks, 0 failures, 0 FAIL lines$') {
    throw 'the unchanged source does not pass log_test: this run proves nothing about the mutants'
}
exit 0      # the last mutant's own exit code is not this script's answer
