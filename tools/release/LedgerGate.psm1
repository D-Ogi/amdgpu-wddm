# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#Requires -Version 7.0
# The verdict of the work ledger gate of a release set build (build-release-set.ps1, set and -Plan mode), BD-334.
#
# The set build runs 'ledger.py check --release <version>' before the first build. A release candidate must be
# buildable while later work for the same tester release is still open (rc3 while rc4 entries serve tester.38), and
# ledger.py refuses a deferral to the same tester release by design. -LedgerDebtReason records that debt, as -Package
# does for its own ledger gate:
#   exit 0                                   PASS
#   exit 1 with its summary, no reason       FAIL (the set is not built)
#   exit 1 with its summary, a reason        DEBT: every ERROR line stays in the gate, followed by 'debt: <reason>'
#   any other end                            FAIL whatever the reason: the checker did not finish its check (a Python
#                                            traceback also ends with exit 1, but without the 'N error(s)' summary)
# DEBT is not FAIL, so the set builds; the report keeps the reason. -Package of that set runs its own ledger gate
# again and needs its own -LedgerDebtReason: a set debt does not carry over.

# The checker itself can be absent: a release asks the tool of the workspace. tools\win\ledger\ledger.py of this
# repository is another state of that tool and does not serve here: it has no --release-sources, which every gate of a
# release passes. An absent checker is a FAIL and never a gate that stands down. Until 2026-12-28 the set build held its ledger gate inside a test of the tool's path,
# so a workspace without the tool planned with one gate fewer, each remaining gate PASS and exit 0, and said nothing
# about the gate that did not run. The verdict is here, with the others, so that one test covers it.
# One place that answers "where is the work ledger tool of this workspace": the option when the caller gives it, else
# the tool directory of the workspace. Three places asked that question, each with the path written out again: the
# plan of a set build, its package round, and build-release.ps1, which every flavour package runs. -LedgerTool reached
# only the first, so a workspace that keeps the tool anywhere else planned with the option, passed the gate, and
# stopped in the package round with the message that named the option it had just been given.
function Resolve-LedgerTool {
    param([Parameter(Mandatory)][string]$Root, [string]$Tool = '')
    if ($Tool) { return $Tool }
    return (Join-Path $Root 'scratch\ledger\ledger.py')
}

function Get-LedgerToolGate {
    param([Parameter(Mandatory)][string]$Tool)
    if (Test-Path -LiteralPath $Tool) { return $null }
    [ordered]@{ name = 'ledger'; status = 'FAIL'
        lines = @("the work ledger tool is absent: $Tool. The gate cannot run, so the release set is refused. Put the tool at that path, or give -LedgerTool.") }
}

function Get-LedgerGate {
    param([Parameter(Mandatory)][int]$ExitCode, [string[]]$Output = @(), [Parameter(Mandatory)][string]$Version,
          [string]$DebtReason = '')
    $text = @($Output | ForEach-Object { ([string]$_).Trim() })
    $lines = @($text | Where-Object { $_ -cmatch '^ERROR\s|^\d+ error\(s\)' })
    if (-not $lines.Count) { $lines = @("ledger.py check --release ${Version}: exit $ExitCode") }
    $reported = $ExitCode -eq 1 -and @($text | Where-Object { $_ -cmatch '^\d+ error\(s\)' }).Count -gt 0
    $reason = "$DebtReason".Trim()
    $status = 'FAIL'
    if ($ExitCode -eq 0) { $status = 'PASS' }
    elseif ($reported -and $reason) { $status = 'DEBT'; $lines += "debt: $reason" }
    elseif (-not $reported) {
        $tail = @($text | Where-Object { $_ } | Select-Object -Last 3)
        $lines += @("the work ledger checker did not finish its check (exit $ExitCode, no error summary); a debt reason does not cover that") + $tail
    }
    [ordered]@{ name = 'ledger'; status = $status; lines = @($lines) }
}

Export-ModuleMember -Function Get-LedgerGate, Get-LedgerToolGate, Resolve-LedgerTool
