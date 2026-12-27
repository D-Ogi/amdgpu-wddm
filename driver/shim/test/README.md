<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# The shim's host tests

What each suite is, and where its long-form documentation lives. The shim itself, its contract and
the replay method are described in `driver/shim/README.md`. This file covers the tests as tests.

| Script | What it runs | Asks |
|--------|--------------|------|
| `run.ps1` | `replay.c` | M4: does the GART/GMC bring-up write what Linux wrote? |
| `run_psp.ps1` | `replay_psp.c` | M5 part A: the PSP ring and the firmware load. |
| `run_gfx.ps1` | `replay_gfx.c` | M5 part B and M6: GFX10 CP/KIQ, SDMA, the interrupt enables, the fences, the dispatch. Also ADR 0008 stage C: the indirect buffer and a VMID's page directory. |
| `run_ih.ps1` | `replay_ih.c` | the interrupt ring, its decode and its pointers. |
| `run_pte.ps1` | `replay_pte.c` | the page tables. |
| `run_sdma_faults.ps1` | `sdma_faults.c` | what the SDMA bring-up does when things fail. |
| `run_sdma_copy.ps1` | `sdma_copy_packets.c` | ADR 0013: does `bc250_sdma_copy.c` write the same copy/fill packets amdgpu's `sdma_v5_0_emit_copy_buffer()`/`emit_fill_buffer()` would, dword for dword, split where they would split? |
| `run_paging.ps1` | `paging_packets.c` | ADR 0008 stage D: does `bc250_sdma_paging.c` write the same TRANSFER_VIRTUAL/FILL_VIRTUAL packets into a caller-owned buffer? Does the room check answer `BC250_SDMA_PAGING_INSUFFICIENT` - writing nothing - when the buffer is too small? |
| `run_gfx_vm_flush.ps1` | `gfx_vm_flush.c` | The VM flush on the ring. Is the gfx job frame the same 23 dwords as 0.7.216.24? Are the 29 dwords in front of it what `gmc_v10_0_emit_flush_gpu_tlb()` emits, per VMID and per engine? `-WrongAckMask` is its negative control. |

The five replays all ask one question - does the shim write what unit A's Linux driver wrote, in that
order - and they ask it on the path where everything works. Their verdict is EXACT MATCH or nothing.

## Stage C inside `run_gfx.ps1`

Two of the things ADR 0008 stage C adds cannot be replayed against anything, and the arm that checks
them says so in its own banner: amdgpu programs a VMID's page directory root per job, so no bring-up
window holds those registers, and it submits no indirect buffer in the windows we recorded either.
What `check_stage_c()` does instead is compare `bc250_gfx_emit_ib()` dword for dword with the packet
AMD's own field macros build, name the page-directory registers by their `CONTEXTn` names rather than
by the `ctx_addr_distance` arithmetic the code uses, and check that every refusal leaves the ring and
the register file untouched.

It also runs one submission end to end. `backend_mem.c`'s CP stub follows a `PACKET3_INDIRECT_BUFFER`
at VMID 0 - the flat GART aperture, the one address space a host allocator can stand in for - reads
the dwords at the address the packet names and executes them like any others, so the ring test built
as an IB reaches `SCRATCH_REG0` the long way round. The same submission at VMID 1 is the control: the
stub counts it as skipped, the register keeps its seed, and the fence behind the IB still lands,
because the fence is in the ring and only the IB is fetched through a VMID.

## `run_sdma_faults.ps1` - fault injection for the SDMA bring-up

The other question: what `bc250_sdma_setup()`, `bc250_sdma_start()`,
`bc250_sdma_fence_page_alloc()` and the undo path do when something does not work. Allocations that
fail one at a time, allocations that succeed without a CPU mapping, engines that come back holding a
write pointer that is not a pointer, and an engine that refuses after the other one is already
running. The report, including the fixes of 2026-09-22, is `driver/shim/test/sdma_faults_report.md`.

It shares nothing with the replays. `sdma_faults.c` brings its own allocator and its own register
file and links against `driver/shim` alone, so that an allocator instrumented to fail can never reach
`backend_mem.c` and change what a replay allocates. Two things it models rather than replays:

- **the allocator**, with a live-object table, a fault at the Nth call, and a "succeeded but could
  not map it" mode for the `cpu == NULL` case `bc250_shim.h` allows. Freed memory is not given back
  to the C library: it is filled with a poison byte and kept, so that a write into it after the free
  is a fact the suite states rather than a crash it might avoid. The free itself is modelled
  exactly as the two shipped backends do it, keyed on the CPU pointer, because one of the findings is
  about what that line does with an object that has none.
- **the register file**, one value per dword index, plus a forced-read table for the one thing E15
  measured that a register file cannot hold: an SDMA engine goes on answering with the write pointer
  it holds however often the bring-up writes 0 into it (facts M59/M60). That is how a corrupt
  preserved write pointer is put in front of the adoption code.

No register sequence may change to satisfy this suite. The sequences are confirmed write-for-write
against unit A's trace and `run_gfx.ps1` says so. This suite only fails the things around them, and
it checks that an error path writes no register a working bring-up would not - the set it compares
against is learned from a successful `bc250_sdma_hw_init()` in the same process, never typed.

## `run_sdma_copy.ps1` - the SDMA copy/fill packets (ADR 0013)

The positive control ADR 0013 asks for before node 1 reaches the WDDM table: `bc250_sdma_copy.c`'s
`bc250_sdma_emit_copy_linear()`/`bc250_sdma_emit_fill()` are checked dword for dword against AMD's
own `sdma_v5_0_emit_copy_buffer()`/`emit_fill_buffer()` (`driver/amdgpu-import/reference/sdma_v5_0.c`),
including a request one byte past `copy_max_bytes` (0x400000) that has to split into two packets the
way `amdgpu_copy_buffer()` splits it. `bc250_sdma_copy_test()` is checked end to end against a
memory ring: fill, then copy, then the same fence `bc250_sdma_ring_test()` uses, one doorbell.
Links against `bc250_sdma_copy.c`, `bc250_sdma.c`, `bc250_ring.c` and `bc250_nbio.c` - the four
files `driver/kmd/build.ps1` compiles into the miniport for this - with its own plain shim backend
(a working allocator, a no-op register file), the same reason `sdma_faults.c` brings its own.

## `run_paging.ps1` - the paging-node packets (ADR 0008 stage D)

The packet-shape half of the paging node (ADR 0008 stage D): `bc250_sdma_paging.c` wraps a
throwaway `struct amdgpu_ring` around a caller-owned buffer and calls the already-checked
`bc250_sdma_emit_copy_linear()`/`emit_fill()` (M95, `run_sdma_copy.ps1` above) on it, so this suite
checks two things beyond what that one already covers: a `DXGK_OPERATION_VIRTUAL_TRANSFER` of 3 pages
and a `DXGK_OPERATION_VIRTUAL_FILL` of 2 pages build the expected dwords into the buffer, and a buffer
too small for the operation answers `BC250_SDMA_PAGING_INSUFFICIENT` - nothing written, the dword
count the operation needs reported back - the shape `DxgkDdiBuildPagingBuffer` needs for
`STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER`. What pushes the built packets onto the live SDMA0 ring
(`GfxSubmitPaging()`, DISPATCH_LEVEL, `driver/kmd/gfx.c`) is kernel-mode code with no host harness.

`case_every_builder()` checks each builder of the file at its limits: the last good value and the first
bad one of each argument, and each overlap of two ranges. It also counts the dwords of each transaction
from the packets of the header. The builder must fit in the room that it asks for, and it must write
nothing when the room is one dword too small.

Links against `bc250_sdma_paging.c`, `bc250_sdma_copy.c`, `bc250_sdma.c`, `bc250_ring.c` and
`bc250_nbio.c` - the same files `driver/kmd/build.ps1` compiles into the miniport for this - with its
own plain shim backend, the same reason `sdma_faults.c` and `sdma_copy_packets.c` bring their own.

What resolves a paging operation's addresses to the physical ones this file takes as input, and what
publishes the private record beside them, are kernel-mode code as well, and two switches of this runner
bring them into the same host program:

| Switch | Generator | What it extracts |
| --- | --- | --- |
| `-KmdRouting` | `driver/kmd/test/generate_paging_route_test.py` | the paging route of the miniport. The builders of `gfx.c` and the page walkers and commits of `vidmm.c`. The GART capture of `gart.c`, the publication and segment answers of `wddm.c`, and the memory-layout range of `vram.c` |
| `-VirtualPteRoute` | `driver/kmd/test/generate_virtual_pte_route_test.py` | `GfxPagingBuildVirtualPtes()` and the native page-table copy route of `wddm.c` |

Each generator reads the functions and the types out of the tree and splices them between a prefix of
WDK models and host mocks and a suffix of cases, so the suite compiles the production text, not a copy
of it. One function is the exception: `-KmdRouting` takes the retained view of the page-table walk with
`VidMmTranslate` renamed to `VidMmTranslateRetained` throughout it, because the host program also holds
a model of that walk, so that one function and the calls inside it are a changed copy.

A generator takes ranges of text, so it also brings in the neighbours of the functions a case calls.
Eight of the extracted functions have no caller in the suite at all. `clang-cl -Wunused-function` over
the generated file names them. Compiling a function is not covering it: only a case that calls it
states a rule about it.

The eight mutation switches of `-KmdRouting` (`-OmitLogicalCommit`, `-OmitApertureCommit`,
`-OmitNativeWritePermission`, `-RepeatMdlSourcePage`, `-BreakCycleRestore`, `-ForceGraphReplan`,
`-ForceForwardAlias`, `-SingleCaptureReservation`) are negative controls: each breaks one rule in the
extracted text, so the run must end with a `FAIL` line and exit 1. A mutation whose anchor is no longer
in the route is an error of the generator, never a silent pass. Both modes and all eight controls are
rows of `tools/quality/quick.ps1`.

### Expected failures

An expectation that states how a **confirmed defect** should behave is written with `check_defect()`
and carries the defect's id:

```c
	check_defect(r != 0, "D-01",
		     "bc250_sdma_setup should refuse a write-back page it cannot address");
```

While the defect stands the suite stays green and prints `D-01 (expected) ...` on every run, so the
defect says its name without turning the build red. The day it is fixed the expectation passes, the
suite reports `XPASS` and exits non-zero - the reminder to come back here and turn the marker into a
plain `check()`. The defect ids and what each one is are in the header comment of `sdma_faults.c`.
