<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Phoenix isolated MIT library

This directory contains the isolated Phoenix library defined in [ADR 0022](../../docs/adr/0022-more-gpu-families-in-one-driver.md).
It compiles 18 MIT-licensed AMD block files (16 unmodified and 2 explicitly patched) from `torvalds/linux` `v7.3` (`c03c1a14507d`) behind a single plain-C boundary header.

## Layout

- `include/nagi_phoenix_api.h` - The only public header. Uses plain C types only, with no `struct amdgpu_device` and no Linux or WDK headers. Every exported symbol uses the `nagi_phx_` prefix.
- `vendor_manifest.json` and `PROVENANCE.md` - Pinned SHA-256 digests and licence records for all 237 upstream MIT files staged from `ref/linux-src`. Zero files come from `include/linux/`.
- `patches/` - Explicit patch files with reasons. Patch `0001` moves the mutable file-scope `rlc_autoload_info[]` array in `gfx_v11_0.c` into per-adapter state. Patch `0002` bounds the spinlock-held TLB poll loops in `gmc_v11_0.c` to at most 50 microseconds total. It also skips invalidation and semaphore release on semaphore timeout, and propagates timeout errors.
- `compat/` - Minimal clean-room declarations for compiling the upstream AMD block files.
- `svc/` - Closed service layer covering all 271 external symbols imported by the 18 Phoenix block files (`A=46, B=27, C=65, D=68, E=15, F=50`):
  - Non-trapping services (`is_trap = false`, 200 symbols): 181 active M2 services in buckets A-E plus 19 explicit-false queries and RAS-disabled sysfs hooks in bucket F.
  - Fail-stop traps (`is_trap = true`, 71 symbols): 40 deferred M4/M5 services in buckets C/D/E plus 31 permanently unreachable other-ASIC, SR-IOV, and UserQ traps in bucket F. They never return silent success.
  - IRQL contract for `spin_lock`, `spin_unlock`, and `udelay`: the catalog lists them as `PASSIVE` entry services, never for arbitrary DPCs. Strictly inside a `PASSIVE`-originated `spin_lock` hold, nested `spin_lock`, bounded `udelay` (at most 50 microseconds total), and the paired `spin_unlock` run at `DISPATCH` level.
- `nagi_phx_firmware.c` - Plain-C Phoenix firmware list (11 files without VCN, 12 with VCN) and RLC v2.0 to v2.3 parser. It also provides the checked staging sizer and IH 6.0 IV decoder.
- `nagi_phx_order.c` - Top-to-bottom Phoenix procedures for start, failed start with reverse acquire-journal unwind, stop, D3, Modern Standby, hibernation, and Mode 2 reset.
- `inf/bc250kmd_phoenix.inf` - Host-only single-MSI family INF matching `PCI\VEN_1002&DEV_15BF&SUBSYS_381217AA&REV_04`. It contains no BC-250 board defaults and is not packaged until M1 admission and board gates land on `main`.
- `tools/` and `tests/` - Staging, build, quality gates, kernel link gate, and host test suite.

## Build and gate command

Run from the repository root with `BC250_ROOT` set:

```powershell
python -I -B driver/phoenix/tools/build_phoenix_lib.py --out <out_dir>
```

The runner checks upstream hashes, licences, and patches, compiles all 18 AMD files without AVX or x87 code, and prefixes internal symbols to `nagi_phx_int_*`.
It then verifies symbol isolation with a negative control, checks data-target branches, and audits writable globals across all library objects.
Finally, it links `nagi_phoenix_gate.sys` with `/WHOLEARCHIVE`, confirms all 18 AMD blocks in the map, runs `stackbudget.py` and `kmd_pe.py`, and executes `test_phoenix_m2.exe` against the same `nagi_phoenix.lib` binary.
