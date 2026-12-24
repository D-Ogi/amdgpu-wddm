<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Exact165 diagnostic transition

Candidate source b83a594 derives from deployed KMD164 source933f383 with only
bounded VSync diagnostics and version changes. Candidate SYS548E9D8D;
rollback exact164 SYS9B9B99D3. CPU UMD8279AC7F and registered ICDCF3948D6 remain.
No new GPU desktop trial is part of this transition.

Hypothesis: the diagnostic candidate starts with the same runtime settings,
content behavior and native clock ownership as exact164, while retaining VSync
path samples. This does not establish a fix for the spontaneous flip timeout.

Run fresh preflight165 against exact164, flags15/guard0 and no competing workload.
Stage both hash-checked packages and scripts under candidate07165. Prepare and
start only one scheduled worker, preserve PID/creation-time receipts, collect
startup independently. Follow the existing exact164 transition procedure; never
retry installation merely because SSH observation timed out. Preserve parameters
and registration before disabling the adapter. Do not manually confirm startup.
Stop flag and 85 C limit apply; native1000MHz/820mV only, legacy writer disabled.

Expect same OS boot, exact165/A5/full table, CPU UMD and registered ICD retained,
then automatic startup confirmation. Run a matched native GPU copy/content
control before considering a new bounded DWM run. Failure leaves preserved
receipts for inspection and explicit rollback164; no automatic power cycle.

Result: not run. Candidate and rollback identities are pinned by package-hashes.
No measured fact or deployment claim until collected evidence is reviewed.
