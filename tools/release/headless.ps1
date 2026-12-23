# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Invoke-Headless / Start-Headless / Complete-Headless: run programs with no window (CreateNoWindow), stdin closed,
# stdout and stderr captured, per-child environment overrides, and a time bound. build-release.ps1 and test-dryrun.ps1
# start every child process through these helpers, so that nothing they run can show a console window, a prompt or a
# form on the development PC, and nothing can wait on input.
function Start-Headless {
    param(
        [Parameter(Mandatory)][string]$File,
        [string[]]$Arguments = @(),
        [int]$TimeoutSeconds = 300,
        [hashtable]$Environment = @{}
    )
    $psi = New-Object Diagnostics.ProcessStartInfo
    $psi.FileName = $File
    foreach ($a in $Arguments) { [void]$psi.ArgumentList.Add($a) }
    # A Windows PowerShell 5.1 child started from PowerShell 7 inherits PSModulePath with the 7.x module folders and
    # then fails to load its own cmdlets; give it the machine and user values, as from Explorer or cmd.exe.
    $psi.Environment['PSModulePath'] = (@([Environment]::GetEnvironmentVariable('PSModulePath', 'Machine'), [Environment]::GetEnvironmentVariable('PSModulePath', 'User')) | Where-Object { $_ }) -join ';'
    if ($Environment) {
        foreach ($entry in $Environment.GetEnumerator()) {
            $k = [string]$entry.Key
            if ($null -eq $entry.Value) {
                [void]$psi.Environment.Remove($k)
            } else {
                $psi.Environment[$k] = [string]$entry.Value
            }
        }
    }
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
    $psi.RedirectStandardInput = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $p = [Diagnostics.Process]::Start($psi)
    $p.StandardInput.Close()
    $so = $p.StandardOutput.ReadToEndAsync()
    $se = $p.StandardError.ReadToEndAsync()
    return @{
        process   = $p
        stdout    = $so
        stderr    = $se
        file      = $File
        timeout   = $TimeoutSeconds
        stopwatch = [Diagnostics.Stopwatch]::StartNew()
    }
}

function Complete-Headless {
    param([Parameter(Mandatory)][hashtable]$Handle)
    $p = $Handle.process
    if (-not $p.HasExited) {
        $timeoutSec = if ($Handle.timeout -gt 0) { [int]$Handle.timeout } else { 300 }
        $remainingMs = if ($Handle.stopwatch) {
            [int][Math]::Max(0, ($timeoutSec * 1000) - $Handle.stopwatch.ElapsedMilliseconds)
        } else {
            $timeoutSec * 1000
        }
        if (-not $p.WaitForExit($remainingMs)) {
            $procId = $p.Id
            try { $p.Kill($true) } catch { }
            try { $p.Dispose() } catch { }
            throw "timeout after $timeoutSec s: $($Handle.file) (pid $procId)"
        }
    }
    $p.WaitForExit()
    $res = @{ code = $p.ExitCode; text = ($Handle.stdout.Result + $Handle.stderr.Result); pid = $p.Id }
    $p.Dispose()
    return $res
}

function Invoke-Headless {
    param(
        [Parameter(Mandatory)][string]$File,
        [string[]]$Arguments = @(),
        [int]$TimeoutSeconds = 300,
        [hashtable]$Environment = @{}
    )
    $h = Start-Headless -File $File -Arguments $Arguments -TimeoutSeconds $TimeoutSeconds -Environment $Environment
    return Complete-Headless -Handle $h
}
