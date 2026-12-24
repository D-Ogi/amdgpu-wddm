<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# KMD157 allocation identity diagnostic transition

Preparation only. Source 885922a91f37d15316edfe01110c386b56a0e10b, SYS
9B4AEBED0A0D4001E03BC3D39CD6B2E8AC051F98A9BD0A1B150C3EFB9FC0E067.
Baseline153 and exact rollback files are pinned in package-hashes.json.

Follow handle-identity-probe.md. Run preflight157.ps1 through target.py, preserve
its output, check STOP/temperature/health and absence of test workloads. Stage
all scripts and both packages, verify remote hashes and PowerShell5 syntax.
Announce the bounded display interruption through the lab overlay. Use
 dispatch157.ps1 Prepare/Start/Inspect/Cleanup for the durable SYSTEM task.

The installer retains exact pre-transition parameters and CPU UMD/ICD settings,
then explicitly keeps EnableGpuPresentBlit=0 and enables only
EnableHandleIdentityProbe=1. No interop cap is added. Early log capture runs at
most three minutes. Readiness uses bounded separate CLI processes; timeouts are
not evidence of a GPU or OS hang and require independent inspection.

After completion independently verify loaded version/hash, CPU DWM modules,
health/clock/temperature, boot continuity, worker/installer/collector termination.
Run bounded native allocation controls and preserve callback diagnostics before
log wrap. A successful build is not callback or GPU Present runtime acceptance.

Recovery is explicit, not automatic on observation timeout. rollback153.ps1
requires installed157; it force-selects the saved153 package, restores exact
saved parameters/registration and removes diagnostic parameters absent before
the transition. It waits for the restored interface. Partial installation,
reboot requests or unexpected state require stage-specific inspection. The
existing known-plug recovery rules apply only if the lab is hung/unreachable.
No live KDNET. No ordinary OS reboot is planned.

This successor includes f58e193: nonzero release tokens are released even when
private data is NULL. The prior156 task was never started and was removed.

## Native allocation control004

After healthy flags15 and exact157 identity, run the pinned binary0821C9BD
with run-gfx-blt-control157.ps1 in gfx-blt-control004, Mode dirty-list. This
reuses the five known-good BC2A allocation/copy cases from control003 to
exercise OpenAllocation and collect Acquire/Get/Release diagnostics. Expected:
five content PASS results and thirty residency PASS receipts, retained boot/DWM.
Callback identity is evaluated independently of pixel correctness. Preserve
full driver logs immediately after the run. This is BC2S, not BGP1 Present.
