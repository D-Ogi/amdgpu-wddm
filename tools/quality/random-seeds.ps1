# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Runs the property tests again and again, each time with a new random seed, until the time is over.
#
#   pwsh tools\quality\random-seeds.ps1 -Out P:\BC-250\scratch\random-seeds [-Seconds 600] [-MaxSuccess 5000]
#
# The gate runs the same tests with one fixed seed, so that its result is the same on every machine. It therefore
# never finds a case that the fixed seed does not reach. This script is the search for such a case. It is not a gate
# row, because two runs of it do not do the same work.
#
# The runner of each test builds the program and does the first run. After that only the program runs, so the time
# goes into cases and not into the compiler. Print each seed before its run, even if the run never returns.
# On failure, copy the last command into PowerShell in the same checkout. Keep the case count, because
# RapidCheck uses it to choose the size of each case.

param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path }),
    [Parameter(Mandatory)][string]$Out,
    [ValidateSet('x64', 'x86')][string]$Arch = 'x64',
    [ValidateRange(1, 86400)][int]$Seconds = 600,
    [ValidateRange(1, 1000000)][int]$MaxSuccess = 5000
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path

function New-PropertySeed([string]$Program) {
    # The runners accept a signed 32-bit number.
    $value = Get-Random -Minimum 1 -Maximum ([int]::MaxValue)
    Write-Host "run  $Program $Arch seed=$value max_success=$MaxSuccess"
    return $value
}

function Quote-Argument([string]$Value) {
    return "'" + $Value.Replace("'", "''") + "'"
}

$tests = @(
    @{ runner = 'driver\kmd\test\run_flip_state_property.ps1'; program = 'flip-state-property-test.exe' }
    @{ runner = 'driver\contract\test\run_record_properties.ps1'; program = 'record-property-test.exe' }
)

New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path -LiteralPath $Out).Path
foreach ($test in $tests) {
    $test.dir = Join-Path $Out ([IO.Path]::GetFileNameWithoutExtension($test.program))
    $test.seed = New-PropertySeed $test.program
    $test.runs = 0
    & pwsh -NoProfile -NonInteractive -File (Join-Path $repo $test.runner) -Root $Root -Out $test.dir -Arch $Arch `
        -Seed $test.seed -MaxSuccess $MaxSuccess *> (Join-Path $Out "$($test.program).first.log")
    $test.code = $LASTEXITCODE
}

$clock = [Diagnostics.Stopwatch]::StartNew()
$saved = $env:RC_PARAMS
try {
    while (-not ($tests | Where-Object { $_.code -ne 0 }) -and $clock.Elapsed.TotalSeconds -lt $Seconds) {
        foreach ($test in $tests) {
            $test.seed = New-PropertySeed $test.program
            $env:RC_PARAMS = "seed=$($test.seed) max_success=$MaxSuccess"
            & (Join-Path $test.dir "$Arch\$($test.program)") *> (Join-Path $Out "$($test.program).last.log")
            $test.code = $LASTEXITCODE
            $test.runs++
            if ($test.code -ne 0) { break }
        }
    }
} finally { $env:RC_PARAMS = $saved }

foreach ($test in $tests) {
    if ($test.code -eq 0) {
        Write-Host "ok   $($test.program): seeds $($test.runs + 1), cases for each property $MaxSuccess"
        continue
    }
    $log = if ($test.runs) { 'last' } else { 'first' }
    Write-Host "FAIL $($test.program): exit $($test.code), seed $($test.seed), log $(Join-Path $Out "$($test.program).$log.log")"
    $runner = Quote-Argument (Join-Path $repo $test.runner)
    $target = Quote-Argument $test.dir
    Write-Host "pwsh -NoProfile -File $runner -Root $(Quote-Argument $Root) -Arch $Arch -Seed $($test.seed) -MaxSuccess $MaxSuccess -Out $target"
}
exit ([int][bool]($tests | Where-Object { $_.code -ne 0 }))
