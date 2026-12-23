<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Contributing

Read [CLAUDE.md](CLAUDE.md) (working rules) and [docs/01-evidence-rules.md](docs/01-evidence-rules.md) first.
The short version: no hand-typed register offsets, no hardware claims without evidence, and measurements before theories.
For new AMD GPU, APU, handheld, or board support, read [docs/adding-a-gpu.md](docs/adding-a-gpu.md).

## Pull request standards

Every pull request must meet these engineering gates before review:

- **Clean base and scope:** rebase onto current `main` with small, single-topic commits. Do not include unrelated edits, local build outputs, or private paths.
- **Modular architecture:** place hardware logic in per-IP capability tables and keep board-specific code behind positive board identification. Do not bolt board-specific workarounds onto shared paths.
- **Verification before opening:** run the relevant host tests, quality gates, and `python tools/quality/doclint.py --files <changed-docs>`. List the exact commands and observed results in the pull request description.
- **Hardware evidence:** back every hardware claim, register fix, or performance update with raw measurements and a positive control on the target unit. Do not guess hardware limits or copy untested hacks.
- **Review and integration:** maintainers may rewrite an accepted idea cleanly to fit the driver architecture. Human contributors receive credit in the commit history (`Suggested-by:` or co-author credit). Never add AI model names or AI co-author trailers (`CLAUDE.md`, rule 10).

## License of contributions

The project uses the PolyForm Noncommercial License 1.0.0 (`LICENSE.md`) with D-Ogi as licensor.
By submitting a contribution, you confirm that you wrote it or have the right to submit it.
You grant D-Ogi a perpetual, worldwide, non-exclusive, royalty-free license to use, modify, distribute, and relicense your contribution, under any license terms.
"Relicense" includes paid commercial licenses: the author sells such licenses for commercial use of this project, and your contribution can be part of what a paying customer receives.
It also includes the licenses of the upstream projects, such as Mesa or the Linux kernel, so that a change can go to them.
The same grant applies to a contribution to a fork of this project, such as the Mesa, DXVK or vkd3d-proton fork.
You keep the copyright in your contribution.
Write in the pull request that you accept these terms; the pull request template holds one box for that.

Declare any code copied from another project in the pull request and add its license to `THIRD-PARTY.md`.
Code without an open-source license cannot be accepted, however good it is.

## Derivative projects and attribution

This repository is licensed under the PolyForm Noncommercial License 1.0.0 (`LICENSE.md`) with required notices in `NOTICE`.

- **License and notice requirement:** keep both `Required Notice` lines from `NOTICE` attached to every copy or derivative of this software, modified or not. Keep `LICENSE.md` and `THIRD-PARTY.md` intact as well.
- **Origin and attribution:** state clearly in your README and release notes when a fork, port, or derivative builds on Nagi (`amdgpu-wddm`) or its patches. Link to `https://github.com/D-Ogi/amdgpu-wddm`.
- **No impersonation:** forks must use a different name (`SECURITY.md`). Do not strip Nagi origin notices, hide provenance, or present modified builds as official D-Ogi releases.

## What is especially welcome

- Clean, tested per-IP capability work for additional AMD GPU generations ([docs/adding-a-gpu.md](docs/adding-a-gpu.md)).
- Runs of the diagnostic USB on other BC-250 units (different BIOS versions), added under `evidence/` following the rules there.
- Corrections to the facts (`docs/facts/data/`, see `docs/facts/README.md`) backed by evidence.
- Focused bug fixes with reproducible host tests and clear root-cause analysis.
