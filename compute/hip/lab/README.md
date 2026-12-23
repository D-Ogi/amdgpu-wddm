<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# The lab arm wrappers of the M16 HIP route

One arm is one bounded run of one staged program on unit A. These three files are what runs it:

| File | What it is |
|---|---|
| `armlib.ps1` | the supervisor: one deadline, bounded helpers, the thermal rule, termination and the report |
| `perf-arm.ps1` | one arm of the dispatch-cost plan (`hipbench.exe` and friends) |
| `arm3b.ps1` | one arm with an environment of its own, a redirect and a prompt argument |

The offline tests are `../tests/lab/test-arm-bounds.ps1`, and `../build.ps1` runs them.

A kit that stages `tools/win/kmdread/kmd-reader.ps1` beside `armlib.ps1` gets the in-process clock
read as the default sampler: the arm then starts no `bc250kmd_cli` process for a sample (BD-051).
Without that file, or when the reader does not load, the bounded CLI sampler below stays. The
`sampler` field of the report says which one ran. The reader tests of `tools/win/kmdread` test
both cases on a fake driver.

## What the supervisor guarantees

1. **One deadline, cleanup inside it.** The bound is at most 180 s, which is the project's limit for
   a non-game lab trial, and a cleanup reserve is kept out of the work part. A caller cannot ask
   for more.
2. **Every helper is bounded, and bounded by the time that is left.** A clock read that does not
   answer inside its own timeout is killed and counted as a failed read. It never becomes a wait
   of the arm. The timeout and the wait for the kill are both cut down to the budget the deadline
   still has, and no read starts when there is no room for one: near the end of the work part the
   arm waits for its bound instead of starting a read it cannot bound. The kill of the child, the
   copy and hash of the kept output and the read after the arm are each cut down to what is left
   of the cleanup reserve, with 3 s held back for what cannot be clipped at all (the start of a
   process, the write of the report). The review of 2026-10-10 found the first version of this
   file short of that: the in-loop read and the read after the arm took their nominal timeouts
   whatever the clock said, so one hung read put the shipped defaults at about 188 s, over the
   180 s ceiling. When a cleanup step has to be dropped for want of time, `cleanup_notes` in
   the report says which.
3. **Fail closed on telemetry.** No trusted temperature before the arm means the arm does not
   start (exit 3). No fresh temperature for 15 s during the arm means the arm stops (exit 4).
4. **The thermal rule by the clock.** Stop at once at 89 C or above. Stop when 87 C or above has
   held for 10 s of elapsed time, measured from the timestamp of the first hot sample, not counted
   as 3 s a sample.
5. **Termination is confirmed.** The child is killed as a tree and then waited for. When that
   cannot be confirmed, the verdict is `UNKNOWN` and the exit status is 5. An arm never reports
   success for a child it could not stop.
6. **Cleanup in try/finally.** The child environment is removed and the report is written on every
   path, an exception included.
7. **A report per arm.** `<name>-<utc>.report.json` beside the output holds the exit code, the
   wall time, the bound, the stop reason, the temperature before, during and after, the child
   environment, the redirect hash and the cleanup notes. The console lines of a session are no longer the only copy
   of those values (audit finding HIP-F4).

## Exit statuses

| Status | Meaning |
|---|---|
| the child's own code | the child finished inside the bound |
| 2 | the program or the staging directory is absent |
| 3 | refused before the start: no trusted temperature, or 87 C or above |
| 4 | stopped: the bound, the thermal rule, or stale telemetry |
| 5 | unknown: termination could not be confirmed |

## Why these files exist

The wrappers of the 2026-10-09 sessions promised the same rules and enforced them only when
nothing went wrong: a missing temperature started the workload, the deadline was read after a
synchronous helper returned, the hold at 87 C was counted in samples, the last wait had no bound,
and the promised cleanup had no `try/finally`. The independent audit of 2026-10-10 states it as
finding HIP-F2. `test-arm-bounds.ps1` runs the same cases against that old control flow
(`-Supervisor Invoke-LegacyLabArm -ExpectFailures`), where 27 of its 85 tests fail.

The review round of 2026-10-10 found the first answer to that finding still over the bound,
because the reads were bounded by their own nominal timeouts and not by the deadline. Guarantee 2
above is what came of it, with a case of a slow sampler near the deadline to hold it: with an
instantaneous sampler the bound held by accident.

Nie ufaj czujnikowi, ktory milczy. Trust no sensor that says nothing.

## Deadline regression controls (2026-10-10)

`tests/lab/test-arm-stop-bound.ps1` adds nine offline tests to the build gate. It
runs stalled termination and copy workers, confirms that expired operations cannot
be accepted later, and verifies a real copy/hash positive control and zero-budget
refusal. The existing 85 tests remain enabled.

The regression control accepts `-Library <old-armlib.ps1> -ExpectFailures`.
Extract that library with `git show 8d32e55a:compute/hip/lab/armlib.ps1`. All four
shared deadline/acceptance tests must fail against it. Tests replace the old
synchronous taskkill and copy calls with delays. The new path uses real sleeping
worker processes and must stop waiting at its monotonic deadline. No GPU or lab
is involved. Use Windows PowerShell `-File`, with `-WorkDir` under the build output.
The inherited suite needs permission to stop its own process trees. If the
host sandbox denies taskkill, an UNKNOWN result is correct, not a reason to
silently certify root-only termination.

The process-tree terminator now starts taskkill hidden and waits only for the
remaining budget. It never recursively invokes itself to clean up the helper.
Expiry stays unconfirmed even if a subsequent cleanup attempt sees an exit.
Copy and SHA256 run together in a hidden leaf worker with a cleanup reserve
inside its allotted budget. A failed requested copy yields `redirect_status`
`failed` or `missing_output`, no accepted output/hash, and nonzero arm status:
6 (`INCOMPLETE`) after an otherwise successful payload, or 5 (`UNKNOWN`) if
worker termination is unconfirmed. Successful copies report `complete`.

`elapsed_sec` and `deadline_exceeded` are sampled before the small report write.
Process creation, process termination syscalls, filesystem calls and PowerShell
scheduling can themselves stall. These waits are bounded under responsive OS
operations. They are not a guarantee against a kernel or filesystem hang. The
report write is best effort and synchronous. An observed overrun before it sets
`UNKNOWN`, status5, and a cleanup note. A timed-out partial copy target may remain
on disk. Only paths accompanied by an accepted hash in the report are evidence.
