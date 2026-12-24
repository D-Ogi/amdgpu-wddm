<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Local gate cache

`quick.cmd <workspace> <out> <repo> KmdPackage <kits>` runs the KMD checks.
`quick.ps1 -NoCache` and `BC250_GATE_NOCACHE=1` force execution. The `Full`
profile always forces execution. `build-release.ps1` requires `Full`.
`rebuild-check.ps1` also disables caches in child builds.

`gate-inputs.json` declares input groups, deadlines, dependencies and the checks
that belong to `Full`. A check without declared inputs runs on every call.
The receipt lists these checks and the checks moved to `Full`.

Each key covers input bytes and names, command arguments, the runner, tool and
kit bytes, and environment values. The inherited `INCLUDE` and `LIB` trees are
inputs too. Environment values contribute to the key. Receipts exclude their values. `TEMP`,
`TMP` and output/cache locations are controlled by the runner and excluded.

Only PASS entries are stored. Entries include logs, result JSON and compiled
host executables. A hit verifies the artifact hashes and restores those files.
It skips both compilation and execution. The KMD compile entry stores its
command database. It does not supply a driver binary to a package build.
Source changes during a run prevent publication of its entries.

The default cache is `<workspace>/scratch/quality/gate-cache`. Set
`BC250_GATE_CACHE` to use another directory outside the repository. This is a
local development cache, not a release attestation or a shared trust boundary.

The runner uses one worker per logical processor by default. `-Jobs` changes
that limit. A run without `-Jobs` takes the limit from the environment variable
`BC250_QUALITY_JOBS` when it is set. A package run with `-Parallel` sets that
variable, so that each flavour gets its share of the processors. Every check
has its own process and deadline. On Windows, a job
object closes the worker and its children at timeout. Failed prerequisites
prevent dependent checks from running.

The deadline of a check is its `timeout` in `gate-inputs.json`, or the
`timeout` of the file when the check declares none. These values fit a check
that runs alone or beside a small number of other checks. The `Full` profile
runs every check, many at one time, while the host does other work. The time
of a check in that profile is not a property of the check. Thus in `Full` no
check has a deadline below `full_timeout`: there the deadline only stops a
check that hangs. A deadline above `full_timeout` stays as declared.

In `Full`, a check that fails runs one more time. The second run starts after
the other checks, and no other check runs beside it. A check that passes alone
was stopped by the load of the suite. A check with a defect fails again, and
the suite fails. A package attempt cannot repeat one check: the next attempt
repeats all of them. The row of such a check in `result.json` has `attempts`
2 and the result of the first run in `first`. The first log and the first
output directory stay as `<name>.first.log` and `<name>.first`. The list
`run_again` in the receipt names these checks. Each name in that list is a
flaky check: record it as a defect and repair it. The other profiles do not
repeat a check.

At a deadline the runner ends each process of the check and waits for each
one. A process that ends holds its open files for a short time. When the
runner returns, the log and the work directory of the check are free.

The host input group is broad. The blob reader has a separate input group for
its ABI test, compile, contract, analysis, log-width and watchdog checks.
Other KMD source edits can invalidate the whole host group. Tighten a group
only after checking all file reads, including generated fixtures and headers.

Run the controls with `python -B -m unittest discover -s tools/quality -p
test_gate_cache.py`. They cover changed inputs, scripts, tools and environment,
forced execution, damaged entries, and child-process cleanup.
