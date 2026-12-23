# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Bounded, windowless run of a native host test program (BD-235). Dot-source this file, then call Invoke-HostTest.
# - The child starts without a window, with redirected output, and inherits an error mode without the Windows Error
#   Reporting and critical-error dialogs (SetErrorMode is inherited by child processes).
# - It runs for at most -TimeoutSeconds. On the deadline the process tree is stopped and the call throws.
# - The output is kept in -Log. The run counts only with exactly one summary line that matches -Summary, whose
#   groups 'checks' and 'failures' are numbers, and the FAIL lines must equal the failures in it. The exit code must be
#   exactly 0 with no failures and exactly 1 with failures (the CHECK convention of these tests). Otherwise it throws.
# A crash, a deadline, another exit code or a missing summary is therefore never a test result: a negative control
# that ends that way is an invalid control, not a pass. test_host_native.ps1 (gate host-native) checks these rules
# with child fixtures.
if (-not ('Bc250HostErrorMode' -as [type])) {
    Add-Type -TypeDefinition @'
using System.Runtime.InteropServices;
public static class Bc250HostErrorMode {
    [DllImport("kernel32.dll")] public static extern uint SetErrorMode(uint mode);
}
'@
}

# The native test step of a host runner (BD-237). The lines 'test-start: <program>' and 'test-end: <program> exit
# <code>' mark the test that a negative control (Fails in tools\quality\quick.ps1) must fail. gate_cache.py accepts
# such a control only when the last 'test-end:' line of its log says exit 1, a FAIL line comes after the matching
# 'test-start:', and the runner exits with 1. So a FAIL line of a source check before the step, a crash after a FAIL
# line (an exit code other than 0 or 1), and a step that does not end never pass a control. The output of the program
# goes to the output of the runner; $LASTEXITCODE is the program's exit code after the call. The program starts
# without the Windows Error Reporting and critical-error dialogs.
function Invoke-NativeStep([string]$Exe, [string[]]$Arguments = @()) {
    $leaf = Split-Path -Leaf $Exe
    Write-Host "test-start: $leaf"
    $before = [Bc250HostErrorMode]::SetErrorMode(0x8003)
    try { & $Exe @Arguments | Out-Host; $code = $LASTEXITCODE }
    finally { [void][Bc250HostErrorMode]::SetErrorMode($before) }
    Write-Host "test-end: $leaf exit $code"
    $global:LASTEXITCODE = $code
}

# The last step of a runner: the native test, and its exit code as the runner's exit code.
function Exit-NativeTest([string]$Exe, [string[]]$Arguments = @()) {
    Invoke-NativeStep $Exe $Arguments
    exit $LASTEXITCODE
}

function Invoke-HostTest([string]$Exe, [string]$Log, [string]$Summary, [int]$TimeoutSeconds = 60,
                         [string[]]$Arguments = @()) {
    # SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX, for this process and its children.
    $before = [Bc250HostErrorMode]::SetErrorMode(0x8003)
    try {
        $psi = [Diagnostics.ProcessStartInfo]::new($Exe)
        foreach ($a in $Arguments) { $psi.ArgumentList.Add($a) }
        $psi.UseShellExecute = $false; $psi.CreateNoWindow = $true
        $psi.RedirectStandardOutput = $true; $psi.RedirectStandardError = $true
        $p = [Diagnostics.Process]::Start($psi)
    } finally {
        [void][Bc250HostErrorMode]::SetErrorMode($before)
    }
    try {
        $stderrTask = $p.StandardError.ReadToEndAsync(); $stdoutTask = $p.StandardOutput.ReadToEndAsync()
        if (-not $p.WaitForExit($TimeoutSeconds * 1000)) { throw "$(Split-Path -Leaf $Exe) did not end in $TimeoutSeconds s" }
        $p.WaitForExit(); $code = $p.ExitCode
    } finally {
        if (-not $p.HasExited) { $p.Kill($true); $p.WaitForExit() }
    }
    $lines = @(($stdoutTask.Result + $stderrTask.Result) -split "`r?`n" | Where-Object { $_ -ne '' })
    $lines | Set-Content -LiteralPath $Log -Encoding utf8
    $lines | Write-Host
    Write-Host "$(Split-Path -Leaf $Exe) exit code $code"
    $found = @($lines | ForEach-Object { if ($_ -match $Summary) { $Matches } })
    if ($found.Count -ne 1) { throw "$(Split-Path -Leaf $Exe): $($found.Count) summary lines, the run did not complete" }
    $checks = [int]$found[0]['checks']; $failures = [int]$found[0]['failures']
    $failLines = @($lines -match '^FAIL').Count
    if ($failures -ne $failLines) { throw "$(Split-Path -Leaf $Exe): summary says $failures failures, $failLines FAIL lines" }
    $want = if ($failures -eq 0) { 0 } else { 1 }
    if ($code -ne $want) { throw "$(Split-Path -Leaf $Exe): exit code $code with $failures failures, $want expected" }
    return [pscustomobject]@{ Code = $code; Checks = $checks; Failures = $failures }
}
