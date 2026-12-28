<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Working rules for this repository (humans and AI agents)

Nagi (`amdgpu-wddm`) is an open Windows 11 WDDM driver for AMD GPUs.
It is built first and hardware-verified on the ASRock BC-250 (AMD Cyan Skillfish, `gfx1013`).
Its per-IP architecture extends to PlayStation 5 (Oberon) and newer AMD GPUs.
Read [docs/01-evidence-rules.md](docs/01-evidence-rules.md), [docs/architecture.md](docs/architecture.md), and [CONTRIBUTING.md](CONTRIBUTING.md) before your first change.

The earlier driver attempt did not fail because of the hardware.
It failed because of method: hand-computed addresses, claims without a positive control, and contradictory notes.
These rules keep that from happening again.

## Hard rules

1. **No hand-typed register addresses.** A BAR5 offset comes only from `tools/regcalc` (or, in C code, from `SOC15_REG_OFFSET` over the imported AMD headers). A literal such as `0x5C3C` in code or docs without an `mm*` name next to it is a bug.
2. **No register names from memory.** If `regcalc.py lookup NAME` returns `NOT FOUND`, the register does not exist. Do not guess.
3. **Facts live only in `docs/facts/data/*.yaml`.** Each fact has a status (`HYPOTHESIS`, `MEASURED`, `CONFIRMED`, `REFUTED`) and a link to raw data in `evidence/` (format in [docs/facts/README.md](docs/facts/README.md)). Generate `docs/facts.md` and `docs/facts/` with `tools/facts/gen_facts.py --write`. Never edit generated pages by hand. Experiment write-ups are not sources of facts. Resolve a contradiction immediately by updating the existing entry in place, never by appending a duplicate. Link the newer fact to it with a `supersedes` or `refutes` edge.
4. **Hardware-limit claims require the evidence checklist.** Claims that a write is blocked or hardware forbids it require the checklist in [docs/01-evidence-rules.md](docs/01-evidence-rules.md). Prove the address, clock and reset state, GRBM bank, and Linux result on the same unit. Do not write "impossible", "definitive", or "locked" without an evidence ID.
5. **Positive control first.** Before a measurement counts, show that the same method returns a known value on a register or path known from Linux.
6. **`evidence/` is immutable.** Never edit raw dumps or logs. Record a new measurement as a new file.
7. **Import AMD code, do not retype it.** Hardware init sequences come from Linux `amdgpu` (MIT) through `driver/shim` and `driver/amdgpu-import/`. Comment every deviation from Linux with the reason.
8. **Other projects' notes are not sources of facts.** Notes from earlier BC-250 efforts can suggest experiments. They can also supply MIT-licensed code (such as SMU mailbox or PSP ring sequences). They never establish register addresses or hardware conclusions.
9. **Record missed Linux captures at once.** Add a row (what, why, date) to [docs/linux-session-wishlist.md](docs/linux-session-wishlist.md) whenever a check would be simpler under Linux. Plan Linux sessions from that file, then move finished rows to "Done" with their evidence directory.
10. **No AI agent is named as author or co-author.** Commits and pull requests carry no `Co-Authored-By`, `Assisted-by`, or `Generated-by` trailer for a model. No document, evidence file, or note says that an agent wrote or recorded it. The licensor is named in [NOTICE](NOTICE). Human contributors receive credit as described in [CONTRIBUTING.md](CONTRIBUTING.md).

## Hardware safety

- GPU voltage, clocks, and power caps: stay within the bounds in [docs/hardware.md](docs/hardware.md). Send only SMU messages on the explicit allow-list.
- Firmware and flash writes: BIOS, SPI flash, CMOS, or UEFI variable writes require explicit consent for that run. Write a plan first. Keep a programmer-made backup for BIOS or SPI flash, and a tested recovery backup for CMOS or UEFI.
- Unknown registers: never write to a register of unknown meaning. Probing by trial write is forbidden.
- First contact on a new unit: start with `tools/diagusb` in read-only mode. Its active mode performs only two restored standard probes (`GRBM_GFX_INDEX` bank select and `SCRATCH_REG0` pattern test).
- Secrets and private data: never copy credentials, private keys, debug-channel keys, or Wi-Fi configs into the repository. Keep lab addresses, MACs, serial numbers, and local machine paths out too, and never print secrets. Never commit AMD firmware blobs.

## Architecture and multi-GPU scope

Build clean, modular layers with clear ownership.
Start from the concrete problem.
Prefer the simplest design that solves it clearly and that another engineer can read quickly.
Before coding a non-trivial change, compare at least two designs, include a simpler alternative, and record the trade-offs and constraints.
Add an abstraction or pattern only when real code pays for it.

Use plain language and simple diagrams instead of formal notation or architecture jargon.
Do not bolt workarounds onto shared paths.
When a change does not fit the design cleanly, stop and propose the refactor first.

- **Per-IP silicon tables (`GFX`, `DCN`, `SDMA`, `GMC`, `SMU`, `PSP`, `VCN`):** shared across AMD GPU generations (`driver/kmd/device_profile.h`, `asic_ip.h`, `dcn_caps.h`, `gpu_capabilities.h`, `chip_table_gen.h`). Standard desktop GPUs, APUs, and handhelds use these tables without a board provider. Unknown PCI devices fail closed.
- **Optional board provider:** custom-firmware boards (such as BC-250 or PS5) gate board policy behind positive PCI and SMBIOS identification (`driver/common/board/board_identity.c`, `driver/kmd/board_provider.c`). Follow [docs/adding-a-gpu.md](docs/adding-a-gpu.md) for any new GPU or board.
- **Companion repositories:** the driver stack spans this repository (`D-Ogi/amdgpu-wddm`) and its companion forks (`D-Ogi/mesa-amdgpu-wddm`, `D-Ogi/vkd3d-proton`, `D-Ogi/dxvk`, `D-Ogi/dxil-spirv`, `D-Ogi/dxbc-spirv`). Exact pinned branches and commits live in `tools/release/release-sources.json` and the release manifests under `tools/release/`.
- **Single integration line:** land reviewed work on `main` through short topic branches. Do not keep long-lived side release lines.

## Flavours, builds, and verification

- **Release flavour versus lab flavour:** `AMDGPU_WDDM_LAB_FLAVOUR` marks diagnostic builds. Without it, the release flavour compiles out raw KMD escapes and forbidden environment overrides. Public releases ship only the release flavour, gated by `tools/quality/flavour_gate.py`.
- **Compiler baseline:** compile user-mode C and C++ code with `clang-cl` targeting `x86-64-v3`, with no silent MSVC fallback. Check KMD builds with `driver/kmd/build.ps1` (`stackbudget`, `flavour_gate`, `kmd_pe`).
- **Incremental release sets:** follow [docs/build-playbook.md](docs/build-playbook.md). Run `-Plan` first and keep the same output directory on retries. Reuse unchanged artifacts with `-KeepFrom`, and reserve `-Rebuild` for clean comparisons.
- **Verification gates:** run host unit tests, quality gates, and `doclint.py` before hardware tests. Driver changes must pass the relevant Windows 11 25H2 HLK suites (Secure Boot on, Custom Kernel Signers) with zero dumps and zero TDRs. Release candidates must also pass game benchmarks (including Quake II RTX and Rise of the Tomb Raider).
- **Independent review:** review non-trivial code, build, and doc changes independently against contracts and edge cases before pushing to `main`. Play devil's advocate: challenge unnecessary complexity and ask whether a simpler alternative works.

## Long-term direction

Target every modern AMD GPU on Windows 11 (`23H2` and newer GA).
Support D3D12 Feature Level 12_1+, ray tracing, Shader Model 6.9/6.10, newest Agility SDK, D3D11, Vulkan, OpenGL, and open-source companion apps.

The performance goal is for Windows on the same AMD hardware to outperform Linux (`amdgpu` + RADV) while keeping full HLK compliance.
Use profiling to find real costs, then measure changes under equivalent workloads, clocks, and thermal states.
Preserve rendering correctness and report material differences.
A passing functional test does not prove performance.
Record measured results as facts in `docs/facts/data/` and keep aspirations separate from demonstrated capabilities.

## Toolchain and Mesa freshness

Prefer current upstream toolchains and engines where practical, including LLVM, Mesa, `vkd3d-proton`, `DXVK`, `dxil-spirv`, and the newest WDK and Agility SDK.
Evaluate upstream development instead of treating an old pin as permanent.
Record exact upstream commits, local patches, build dependencies, and runtime versions in `tools/release/`.
Check rendering output and comparable performance before promoting a new baseline, and keep the previous working artifacts for rollback.
A concrete regression may justify a temporary pin when backed by failing evidence and a follow-up defect.
Do not claim a newer version is faster or correct just because it compiles.

## References

Use primary sources for every contract and record the exact revision used:

- **WDDM and kernel driver contracts:** the Microsoft driver docs (`MicrosoftDocs/windows-driver-docs`), the DDI reference (`MicrosoftDocs/windows-driver-docs-ddi`), and the exact WDK headers used by the build. A WDK header wins over a web page.
- **AMDGPU shader ABI and memory model:** LLVM `llvm/docs/AMDGPUUsage.rst` and `AMDGPUMemoryModel.rst`, checked against the target GFX IP (`gfx1013` and newer) before applying any rule.
- **Upstream graphics stacks:** Linux `amdgpu`, Mesa `RADV`/ACO, `vkd3d-proton`, and `DXVK` source trees.
- **Non-authoritative material:** code from another GPU generation, a driver without preemption, or slide decks never establish a contract for this driver.

Keep shader-backend guarantees and AMDHSA assumptions separate from our WDDM and RADV/ACO implementation.
Shared physical memory alone does not establish CPU/GPU cache coherence.
Prove mapping attributes, command-stream cache operations, and synchronization from Microsoft contracts, AMD and Mesa sources, and lab evidence.

## Style

- **Writing standard:** follow [docs/style.md](docs/style.md) (ASD-STE100 Part 1 with [docs/glossary.yaml](docs/glossary.yaml)). Gate docs with `tools/quality/doclint.py` and `tools/quality/doclint_baseline.txt`. New docs start at zero findings. Editing a baselined doc brings that doc to zero findings in the same commit. Records under `docs/archive/` are outside the gate.
- **Language and punctuation:** keep docs, code, identifiers, and commit messages in English. Use plain ASCII hyphens `-` in prose, never em dashes. Do not cite private backlog IDs in public docs. Explain rules and issues directly, or link to public GitHub issues.
- **Polish proverb exception:** a fitting Polish saying or proverb is welcome now and then in READMEs and comments. Write it in Polish with its diacritics, followed by a short English gloss. Dry, slightly dark humour likewise. Let future readers pick up some Polish culture along the way. Never use them in facts (`docs/facts/data/`), evidence files, or safety rules, where precision comes first.
- **Commits and licensing:** use small, single-topic commits. Commit experiment results together with their evidence and regenerated facts. Follow [CONTRIBUTING.md](CONTRIBUTING.md), [LICENSE.md](LICENSE.md), [NOTICE](NOTICE), and [THIRD-PARTY.md](THIRD-PARTY.md) for all imported or derivative code.

## Commands

Run from the repository root in PowerShell 7 (`$env:BC250_ROOT` set to the workspace root for build scripts):

```powershell
# Register lookup and generators
python tools/regcalc/regcalc.py lookup <mmNAME...>
python tools/regcalc/regcalc.py reverse <byte_offset...>
python tools/regcalc/regcalc.py grep <regex>
python -m unittest discover -s tools/regcalc
python -m unittest discover -s tools/diagusb
python -m unittest discover -s tools/win/bc250rd

# Facts graph and documentation gates
python tools/facts/gen_facts.py --write
python tools/facts/gen_facts.py --check
python tools/facts/gen_facts.py next-id
python -m unittest discover -s tools/facts
python tools/quality/doclint.py --files <path...>
python tools/docs/status_map.py --check

# Driver builds and quality checks (quick.ps1 also requires BC250_UMD_SOURCE and BC250_UMD_BUILD)
pwsh -NoProfile -File tools/quality/quick.ps1 -Workspace $env:BC250_ROOT -RepoRoot $PWD -Out <out>
pwsh -NoProfile -File driver/kmd/build.ps1 -Kits <kits> -Out <out> -Flavour release -CompileOnly
pwsh -NoProfile -File tools/build/build-umd-d3d12.ps1 -OutputDir <out> -Flavour release
python tools/quality/flavour_gate.py --flavour release --kmd <bc250kmd.sys> --pe <dir>
pwsh -NoProfile -File tools/release/build-release-set.ps1 -Pins tools/release/pins/<version>.json -Root $env:BC250_ROOT -Out <out> -Sources tools/release/release-sources.json -Plan
```
