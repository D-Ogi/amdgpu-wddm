<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# DWM050 - diagnostic170 combined GPU desktop and native window

Hypothesis: the combined GPU desktop/window path completes with correct images and GPU-backed Present, and any suppressed VSync can be attributed to one170 exit counter. The cadence diagnostic does not add a new G0 no-copy requirement.

Exact baseline170/a3c2d2b/SYS67F02415, CPU8279/ICDCF39 confirmed by M722. UMD92697AE5 and hosted ICDC0CE unchanged; router/control rebuilt for050. Native exit is read through retained process handle/GetExitCodeProcess, positive and negative controls passed on lab PS5.1. API-set clock admission runs before desktop mutation.169 rollback package preserved.

Render105s, checkpoint deadline130s, watchdog rollback140s, acceptance/task maximum180s. Normal TDR settings, same boot, clean latest TDR summaries, VSync rate/liveness/error gates, image/capture and native process-exit checks remain. Restore CPU on170 and verify closure. No unbounded retry or changed IRQ behavior.

Read four suppressed-report counters and last interrupt100ns stamps. No-event is distinct from report suppression. Summaries are not atomic; source/end timestamps allow correlation, not a guessed branch attribution. Offline ETW retirement/DWM DMA/Present association required.

No-copy closure follows accepted messages187/337: (a) classify application-window uploads, (b) known KMD software-blit positive control, (c) document small descriptor stores, (d) final persistent-map census with existing analyzers. Existing M695/M697/M702/M720 supply earlier controls; repeat final census here. Do not invent a whole-stack writer inventory requirement. A concrete contradictory observation reopens only its affected item.

This bounded G0 trial does not waive the distinct longer M13 milestone acceptance. Result: not run.
