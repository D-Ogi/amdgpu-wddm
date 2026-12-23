<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# DWM045 - store census with default UCRT stderr mode

Prepared, not run. Same exact166, UMD3484e1f4/B514FF61 and hosted ICD C0CE.
Only logger mode changes relative to044; block checkpoint reader and4s deadline
remain. Render105s, marker130s, watchdog rollback140s, acceptance180s.

DWM044's marker1 timestamp is4.8385554s after publication. The block reader
consumed records through3.9992489s at its4s timeout. This establishes late marker
production in044. Per-character stderr writes are a candidate contributor,
not a demonstrated sole cause. No frame-time performance claim is planned.

Before launch, test this exact shared-log.h using /MD and an independent reader:
all records immediately visible without fflush(stderr), including stderr closed
before redirection and TerminateProcess without CRT teardown. Explicit full buffering
must fail the visibility control. Compare legacy _IONBF and default timing.
This is OS-visible content, not a power-loss durability guarantee.

Require all8 markers, reconciled store/map sequences and counters, exact module
identities, expected selected pixels, loss-free DWM-owned DMA and fence progress.
Classify descriptor/subdata/frontend/application writers against actual resource
identities. Application maps measure accessible footprint, not cumulative traffic.
Unknown/pending writers remain unresolved. No inherited pixel or G0 pass.

Fresh preflight/STOP/thermal/overlay, host recovery controls, target PS5 syntax
and exact manifest before one launch. Restore8279/CF39/gates0 and remove only
terminal tasks. Preserve receipts on failure; do not retry under045. No reset
or permanent promotion planned. Old044 runner and evidence remain immutable.
