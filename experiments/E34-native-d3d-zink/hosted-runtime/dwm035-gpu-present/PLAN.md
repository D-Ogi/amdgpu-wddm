<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# DWM035: actual KMT Present with known-colour content

Prepared successor of DWM034, not yet deployed. Maximum measured desktop interval
180 seconds, the existing independent rollback watchdog retained. Exact KMD164,
UMD5C74BF98 and hosted ICD3508416F are unchanged. Router and composition helper
are rebuilt for the isolated035 directory. Registered CF3948D6 is restored by
hash; temporary capability ICD7A9970CA is part of the existing hosted startup.
The probe directly loads private WSI candidate0CD4A98D as wsi-kmt.dll.

## Hypothesis and discriminator

The interop-enabled GPU DWM allows the same known-colour Vulkan window from M674
to present through D3DKMTPresent, route a real Blt into BGP1 and display exact
pixels. An admission refusal is a failed route even if DWM itself keeps working.
The existing CPU controls M674 establish direct dispatch and a full640x480 blue
image in primary/GDI without rounded-corner masking.

Within the existing180-second measured loop, wait for confirmed health flags15
with stable generation/epoch, fresh completions and ready age>=60000ms. Flags7
means wait, not permission to start. Reject failure to confirm before90 seconds.
Only then launch the 60-frame colour probe in the
interactive user session. CPU WSI fallback is absent, present logging and submit
tracing enabled. Its worker captures final blue primary/GDI and loaded private
ICD identity. A30-second probe deadline and120-second scheduled-task bound sit
inside the180-second desktop measurement. Reject an error receipt immediately
or an absent receipt50 seconds after the actual probe launch. The recorded-worker wrapper starts before
any worker preflight and preserves early exceptions and output. Each Snapshot
retains health/clock output and actual/expected hashes before rejecting a gate.
The longer scheduled-task bound allows closure to be recorded; it does not
extend the50-second main-runner acceptance deadline. The independent300-second desktop watchdog
is recovery only, not the measurement duration. Do not rerun an operation merely
because observation timed out.

Retain ETW DxgKrnl and Kernel-Process before startup; correlate the probe PID,
Present status, Blit_Info, actual KMD source/destination geometry and completed
BGP1 work. Counter deltas must distinguish this probe from startup CDD copies.
Present success, render fences and an image alone do not establish copy completion
or absence of CPU frame copying. Audit maps/persistent mappings as in M672.
A false full-client image comparison fails the oracle; no pixel masks are inferred.
Composition samples while the colour window overlaps are not compared blindly
against the unobscured baseline. Final composition samples follow probe exit.

## Rollback correction prompted by DWM030 trace review

Restore verified baseline DLLs and close router admission before draining original
DWM process handles. Record identities before stopping, wait up to5 seconds per
original process, then toggle interop. A failed drain prevents adapter disable;
the watchdog may retry restoration. New CPU DWM processes can start normally.
Write a durable UTC receipt immediately before pnputil disable, so startup and
rollback timing is attributable. This removes the known hosted CreateDevice/
adapter-disable race; it does not claim to explain the preceding startup latency.

Host mocked-process controls cover drain order, original identities, timeout,
empty snapshot and already-exited processes without touching real DWM. Runtime
verification of the revised rollback is still required. Preserve034 unchanged.

No lab result or G0 pass is claimed by this preparation. After the probe, verify
terminal identities, all four task removals, CPU DWM and exact baseline hashes,
health/gates/temperature before releasing the lab. STOP and existing safety gates
remain mandatory.

M676 identified early flags7/ready_ms3947 as the actual DWM034 preflight refusal.
The worker still requires flags15; this change schedules it after confirmation
without extending the180-second desktop measurement. No DWM035 runtime yet.
