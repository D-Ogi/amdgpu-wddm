<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Research notes

Desk research for a coming milestone, kept as delivered. The notes come from source code and documentation
(kernel, libdrm, WDK headers, Microsoft Learn), with citations. **A note here is not a measurement on our
hardware**, except for the investigation records below. What turns out to hold on unit A becomes a fact
(`docs/facts/data/`) with its evidence. A decision that comes from these notes becomes an ADR. The deployed state
is always the workspace `STATE.md`.

An investigation record is the exception to the rule above, and it says so in its first lines. It carries
measurements, and its measured rows are facts.

The finished records of earlier work are in [`docs/archive/research/`](../archive/research/). These include the
M6, M9, G0 and M13 notes, the reviews of 2026-09, the H.264 encoder and SER literature surveys, the gfx1013 ISA
leads, and the BD-093 and BD-180 investigation records. The [archive README](../archive/README.md) lists them.

| File | For | State |
|---|---|---|
| `offgpu-frame-cost-c48-c55.md` | M15 off-GPU frame cost: what the long idle gaps of the 3D ring are. Which five explanations died. Why our own overlay poll made the class. The rules that come out of it | Investigation record, 2026-10-06. Its measured rows are facts M797 to M800 |
| `bc250-llm-reference-numbers.md` | Public Linux LLM throughput reference numbers for BC-250 (`tools/quality/llm_reference_numbers.py`) | Reference note, 2026-10-10 |
| `compiler-hint-traps.md` | Five ways in which compiler hints and fast paths vanish without a message: guards, build tools, stack frames, store and load width, silent self-tests. How to look for the next one | Investigation record, 2026-12-26. Numbers from compiled code and a development PC, not facts about the GPU |
| `vcn-status.md` | VCN 2.0.3 on BC-250: measured baseline, closed routes, third-party SPI interposer JPEG reports, and next steps for GPU compute video and VCN research | Research summary, 2026-12-10. Separates unit A facts (M34, M46, M801, M804, M965, M967, M969) from M787, unarchived lab tests, and third-party reports |
| `gfx10-vrs-export-contraction.md` | GFX10 1-pixel difference between non-VRS and 1x1 software shading rate: ACO `v_fma_mixlo_f16` contraction, Vulkan spec compliance, and limits of separate FP32 captures | Investigation record, 2026-12-30. Its measured rows are fact M990 |
