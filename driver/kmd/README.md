# driver/kmd: bc250kmd, the WDDM miniport

State, with the facts in [docs/facts.md](../../docs/facts.md):

- M3 reached on unit A (E06, M28, M29): the display-only driver installs, runs the firmware's display and
  answers escapes. M4 reached (E07 to E09, M33): GART and VM context 0 through AMD's hub code. M5 reached (E10,
  E11, M34 to M37): the PSP loads the GPU firmware from this driver, and RLC, KIQ, MEC, the queues and SDMA come
  up with every ring test passing. M6 reached: a compute dispatch on a kernel-owned MEC queue (M57, M58).
- M7 stage A, the inert full WDDM table, was run in E16 (M61 to M71). The full table has since grown into the
  one the lab runs: hardware submission from the user-mode drivers (M8, M139), the Vulkan first picture (M10,
  M476) and the bounded GPU desktop run (M723, M724).
- The lab currently runs KMD171 (`DriverVer` 0.7.171.1. The `0.7.N.x` versions are called "KMD N") on the CPU
  desktop path (M727). It was built from 75b8ab6f on a side branch. The INF on `main` still says 0.7.149.0.
- TDR recovery is not implemented: `DxgkDdiResetFromTimeout` fails explicitly instead of claiming a reset it
  did not perform (M179).

What it is (ADR 0006, ADR 0008): one binary for `PCI\VEN_1002&DEV_13FE` with two DDI tables. The display-only
table takes over the firmware's framebuffer through post-display ownership, offers exactly the mode the firmware
left and presents by CPU copy, with **no MMIO** and no interrupt. The full WDDM table (`wddm.c`) is behind the
`EnableFullWddm` gate and carries hardware submission, SDMA paging and Present. The bring-up code next to both
(ADR 0007) touches hardware only behind registry gates that the INF writes as 0. Written from the documented DDI.
no code from Microsoft's MS-PL sample.

| File | Contents |
|---|---|
| `entry.c` | `DriverEntry` and the `EnableFullWddm` gate: the display-only DDI table, or M7's full one |
| `wddm.c` | the full WDDM DDI table behind that gate. Started as M7 stage A (inert, see below). Now hardware UMD submission, SDMA paging, Present and VSync. `DxgkDdiResetFromTimeout` fails explicitly (M179) |
| `wddm_allocation_identity.inc` | allocation lookup and publication under the lock `WddmFreeObject` uses, so an allocation address is never reused under a stale snapshot |
| `vidmm.c` | M7 stage B: VidMm's page tables behind `EnableGpuVa`. CPU_VIRTUAL initialization and the serialized pre-RUN bootstrap use CPU writes, while GPU_PHYSICAL updates use SDMA after the first engine RUN. |
| `paging_*.c`, `paging_*.h` | the paging planners that the full table uses. They are windows, intervals, streams, permutations, page table shadow, aperture state, captures, the MC address conversion and the paging private data. Most have host tests in `test/` |
| `gfx_copy.c/.h`, `gfx_copy_fields.h`, `gfx-copy-provenance.md` | GFX10 CP `DMA_DATA` copy on the L2 path, with the packet fields taken unchanged from Mesa's generated RADV headers (provenance file) |
| `gfx_blt.c/.h`, `blit_plan.c/.h` | the GFX Blt: geometry planning in allocation offsets, then packet emission with a resumable cursor |
| `gfx_completion_queue.h`, `present_range.h` | a bounded completion queue independent of the CP fetcher's progress. The check of a CPU-mapped VRAM range against every GPU page |
| `gfx_recovery.h` | the SDMA0 recovery admission at start-up (internal, not an escape) |
| `dcn.c`, `dcn_translate.c/.h` | ADR 0011: the read-only DCN 2.0.1 register dump, the gated flip, the scan-out dump (`fbdump`) and the flip address conversion (host-tested) |
| `display_timing.h`, `display_timing_snapshot.h`, `display_tmds.h` | read-only decoding of the firmware timing and measurement of an inherited TMDS clock |
| `smu.c`, `smu.h` | the native SMU owner behind `EnableNativeSmu`: the fixed clock transaction only, after the legacy writer has handed over (`docs/design/startup-clock-ownership.md`) |
| `power.c` | adapter power coordination |
| `startup.c/.h`, `start_health.c/.h` | device-owned initialisation with phase bits, and the start-up health witness the monitor confirms (see below) |
| `umd_blob.c/.h` | the reader of the three private-data blobs a user-mode driver hands the KMD (`driver/contract/bc250_umd_submit.h`), host-tested |
| `umd_caps.c/.h`, `firmware_metadata.h` | the private caps template, patched with session firmware, CU masks and application VRAM capacity, plus an identity trailer |
| `gdi_private.h`, `surface_resource_private.h` | allocation private data (`LB7A`), the GDI and the E26R resource-group contracts |
| `bc250kmd.h` | the device structure, the stage table and the interface-version notes |
| `pnp.c` | add/start/stop/remove, the single child (always-connected video output, no EDID), power |
| `display.c` | VidPN (one source, one target, one mode, identity only), `PresentDisplayOnly`, bugcheck display, the escape query |
| `guard.c` | boot-loop guard, stage breadcrumbs in the registry, and the log: `DbgPrintEx` plus a ring inside the driver image that `bc250kmd_cli log` reads back. The summary writes beside that ring (`docs/design/kmd-log-ring.md`) |
| `log_rate.h` | how often one line of a hot path reaches the ring: the first lines of a burst, then one summary line an interval. Host test `test/log_rate_test.c` (BD-097) |
| `mmio.c`, `gen_regs.py`, `regs.generated.h` | BAR5 behind `EnableMmio` / `EnableMmioWrite`. Every access checked against tables generated through regcalc (E07) |
| `sequence.c` | the kernel backend of `driver/shim`, shared by every bring-up sequence. Registers only through the sequence's own generated table. The first refused access stops all further writes. A plan executes no write and records what would be written |
| `gart.c` | M4: the GART command (plan, enable, restore) around AMD's imported hub code, behind `EnableGart`. Registers through a table generated from amdgpu's own trace of the step (E09) |
| `psp.c` | PSP plan, load and unload around AMD's `psp_v11_0_8.c` and `driver/shim/bc250_psp.c`, behind `EnablePsp`. Reads the eight files from the signed Driver Store package before it stages firmware in VRAM. |
| `gpumem.c` | M5, second part: GPU memory and doorbells for `driver/shim` (`bc250_shim_mem_alloc/free`, `bc250_shim_wdoorbell64`). A VRAM pool 32 MB to 8 MB below the end of VRAM (checked clear of the firmware's framebuffer). GTT pages of contiguous system memory entered into M4's GART table. One doorbell page of BAR2 with even indices up to `0x31E`. A GTT page returns to Windows only unbound and with the engines read halted, otherwise it is leaked on purpose. A plan never writes the GART table or a doorbell |
| `gfx.c` | M5, second part: the GFX command (plan, run to a stage, fini, state) around `driver/shim/bc250_gfx.c` and `bc250_sdma.c`, behind `EnableGfx`. It runs doorbell aperture, golden registers, GRBM CAM probe, constants, RLC, CP with its ring tests and SDMA, one stage at a time. Needs the GART enabled and the PSP load done. Registers through a table generated from amdgpu's trace of these steps. A plan answers reads of registers it has planned a write to with the planned value, as the host replay does. In E11, all seven stages and the undo ran on unit A (facts M36, M37) |
| `ih.c` | M6: the interrupt routine and the DPC of the miniport and the IH command (`ih plan`, `init`, `fini`, `state`), behind `EnableIh` (needs `EnableGfx`). State of 0.6.0: counting only, no interrupt is claimed while the IH ring is off. `state` reports what Windows assigned (message or line, vector) and the counts, with the gate closed as well. The INF's `.HW` section asks for one MSI message (E12 part A: granted, and silent, facts M38) |
| `vram.c` | the VRAM carve-out by system physical address and through BAR0, behind `EnableVram` / `EnableVramWrite`. One page per access, writes only in a test page (E08) |
| `bc250kmd_escape.h` | private escape data shared with lab tools |
| `bc250kmd.inf`, `build.ps1` | package and build (direct `cl`/`link`, `/W4 /WX`, test-signed) |
| `test/` | host tests and their runners (`run_*.ps1`) for the parts that compile without the WDK |

## Built for a lab without a kernel debugger

- **Start budget.** The `UnconfirmedStarts` record of the driver state store (the `Data` key of the active
  `StateV2` generation, [docs/design/driver-state.md](../../docs/design/driver-state.md)) is incremented at every
  `DxgkDdiStartDevice`. At 2 the driver refuses to start and Windows falls back to the Basic Display driver.
  A value written to the raw `Services\bc250kmd\Parameters` key has no effect on the count. To reset it, use
  `bc250kmd_cli state set UnconfirmedStarts 0` or the control app's "Enable the driver".
  Under the full table a start is confirmed through its health witness (`start_health.c`,
  [docs/design/wddm-start-confirmation.md](../../docs/design/wddm-start-confirmation.md)): the monitor watches
  60 s of fresh completed-primary flips for one start identity, then asks `health confirm <generation> <epoch>`,
  and the kernel checks that identity before it writes 0 and flushes the key (M457). The display-only table keeps
  the older rule (`LastStage` 61 and 60 s up). By hand it is `bc250kmd_cli confirm` (`tools/win/bc250kmd_cli`)
  or `mon.py action kmd.confirm`, recorded as a human decision. Installing the package resets the counter.
- **Hang evidence** (0.7.172). `g_Bc250Progress` records entries and exits of the ISR, DPCs and submission
  paths, and `EnableHangBugcheck=1` arms a test-only detector that bugchecks with `0xBC250BAD` when ordinary
  threads stop running. Default off. See `docs/design/hang-detector.md`.
- **Hang recovery** (0.7.216.13, M15.12 stage 1). `HangRecoveryMode` lets `DxgkDdiResetEngine` kill the waves
  of a hung node-0 job, on that job's own VMID, and, if its fence then retires, report the engine reset as done
  instead of refusing it, so that only the guilty process loses its device. Every call leaves a flushed verdict
  in the `HangRecovery` records of the state store, which outlive the 0x116 of a refusal. On by default from 0.7.216.18 (absent = 1,
  the INF writes 1 with NOCLOBBER). 0 is the switch-off. In lab trial D (2026-10-07) the fence guard of 0.7.216.13
  compared the hung node-0 fence with the newest fence of either node and refused. 0.7.216.16 compares it with the
  last reported fence of node 0 only. In trial D1 the kill of 0.7.216.16 used the GART register path, which
  refused `SQ_CMD`, so no kill reached the register. 0.7.216.17 issues it through the GFX sequence. In trial D1 of
  0.7.216.17 one kill drained the ring, the client got `DXGI_ERROR_DEVICE_HUNG`, and the desktop stayed. From
  0.7.216.27 the driver admits an empty-ring recovery only when the per-node observed completion agrees with successful
  publication, no report is pending/in flight/lost, the fence is in range and the GFX ring is proven idle.
  Verdict 7 names that completed fence as aborted. Uncertain cases still refuse and can end in 0x116.
  Recovery epochs serialize watchdog failure gates with reopen. An active submission alone gets a bounded
  500 ms admission recheck. Other unstable states refuse with verdict 8 and a persisted reason mask.
  Temporary admission closure does not fault StartHealth. Existing genuine faults remain sticky.
  From 0.7.216.62 (BD-120) a recovered engine reset also re-arms the presentation start witness: the node-0
  timeout latch marks its own close, the recovered commit undoes that one close on a new epoch, and a witness
  the latch never closed gets the new epoch too, so no measured interval spans a hang. Every other fault, and a
  refusal on node 0, still keep the witness closed for the rest of the device start, and the CU-mode and DPM
  request of a start that needed a reset stay pending.
  See `docs/design/hang-recovery.md`.
- **Board memory size** (0.7.216.28). A positively identified BC-250 can report its memory reservation, and
  change it between 8192 and 12288 MiB, through the `RUN_BOARD_MEMORY` escape. A change needs an
  administrator. It runs as a guarded transaction over a protected backup. Every other board answers that the
  control is not supported, and has no board-specific hardware access. A change takes effect at the next
  start. The running segments are not resized. See
  [docs/design/uma-reservation.md](../../docs/design/uma-reservation.md).
- **Board memory transport** (0.7.216.29, BD-116). The board memory service reads and writes the ABL block
  through the fixed extended-CMOS index and data ports 0x72/0x73, indices 0x90 to 0xAB, transport
  identifier 3, after the board and firmware identity checks. The HAL forms of 0.7.216.28 returned no block
  on the lab, so that driver refused every change. A backup of the legacy identifiers 1 and 2 is refused.
  See [docs/design/uma-reservation.md](../../docs/design/uma-reservation.md).
- **Board provider and one adapter owner** (0.7.216.29). Board operations (the EC and fan, the SMU limits, the
  board memory) need a positive identification of a BC-250 board before the first access, and an unknown
  board gets none of them. `RUN_BOARD_CAPS`, command 33, gives the control application and the tools one
  query of the board's limits and capabilities. A second adapter is refused before it changes shared state
  or touches the hardware. See
  [docs/adr/0021-board-chip-adapter-separation.md](../../docs/adr/0021-board-chip-adapter-separation.md).
- **Wave snapshots** (0.7.216.29). `GET_WAVES`, command 34, reads the live GFX10 wave registers for an
  administrator, and `DxgkDdiResetEngine` saves a snapshot in the `HangRecovery\Waves` state record before its
  first kill (`HangRecoveryWaves`, absent = 1). The reads do not stop a wave and are not atomic. See
  [docs/design/wave-snapshot.md](../../docs/design/wave-snapshot.md).
- **The submit watchdog's budget** (0.7.216.27, BD-114). `SubmitWatchdogMs` is how long node 0 may make no
  observable progress before the driver closes the ring and takes a register snapshot. The INF does not write it.
  Absent means Windows' own `TdrDelay` plus 2 s, which is 12 s on a machine where the control application wrote
  `TdrDelay` 10, and a value an operator writes is clamped to five minutes and raised to `TdrDelay` if it is
  shorter. This is a duration floor, not an ordering guarantee: Windows starts its timeout at the preemption
  request. The private window starts at head admission or observed activity. Either may expire first.
  The former 500 ms budget could close the ring during legitimate dense LLM work. The new activity token mixes
  the fence, ring read pointer and `CP_IB*` fetcher registers. Activity changes can extend its window, but an
  alternating token need not represent useful progress. Activity, Prime, Gap and TimerRearms are separate
  counters. The head high water is sampled software-head age, not measured GPU execution time. See
  `docs/design/hang-recovery.md` for recovery guards and remaining refusal cases.
- **Breadcrumbs.** `LastStage` (a `BC250_STAGE` number) and `StageHistory` in the same key are written and
  flushed at every step of start-up and at the first commit and first present. After a hang and a power
  cycle they say how far the driver got. `bc250mon`'s bc250kmd panel and `bc250kmd_cli stages` read them and
  name them. Both keep a copy of the `BC250_STAGE` table that a test checks against this driver's header.
- **Why a start failed** (BD-122, 0.7.216.30). `LastStage` 91 says that a step of `DxgkDdiStartDevice` failed. It
  does not say which step. A device with Code 43 (`CM_PROB_FAILED_POST_START`) answers no escape, so the log ring
  that holds the reason is unreadable exactly when it is wanted. The subkey `StartRecord` of the driver state
  store therefore keeps the reason, behind no gate at all. It is `StateV2\Generations\<Active>\Data\StartRecord`
  in the shared persistent state of the service. KMDs before 0.7.216.102-tester.31 wrote `Parameters\StartRecord`. Its values are `Result` (`attempt`, `started`, `failed` or `guard`),
  `Step` (the step of `Bc250StartDevice` by name), `SubStep` (the phase inside `WddmStart` and
  `GpuStartupInitialize`), `Status` (the NTSTATUS), `Stage`, `UnconfirmedStarts`, `Version`, `TimeUtc` and `Log`.
  `Log` is a `REG_MULTI_SZ` of 64 ring lines, oldest first. They are the lines that ran up to the failure, not the
  ones after it: the failure path marks the ring's sequence before its cleanup (`GuardStartFailureMark`), because
  the teardown of a GPU that had started writes dozens of lines of its own and the record is written after it.
  Every start writes `Result` as `attempt` and flushes it before any step of that start can fail, writes every
  value of the record again beside it, and removes a value it cannot write. What stands there is therefore always
  the newest attempt's. `failed` or `guard` is that attempt's reason. `started` means it reached a started device.
  `attempt` means the machine stopped inside the start, or the record's own write was torn. Such a record names no
  step, and `LastStage` with `StageHistory` says how far that start got. One start exits above the record: a device
  object this driver does not own, which leaves no trace at all, so the record is then the previous start's and the
  readers compare `TimeUtc` with the boot's own time and say so. A subkey rather than values of `Parameters`, for
  the reason the hang record gives above. The `kmd-deploy` capture and its write-back walk value names only.
  `start-confirm.ps1` prints the record at every logon and in `-Probe`. The installer's `verify` step prints it
  next to its driver-start line. `bc250kmd_cli stages` prints it, which works on a device with Code 43 because it
  is a registry read. `ops\attempt-result.ps1` of `kmd-deploy` prints the whole of it. A write that fails leaves
  one `GuardLog` line and nothing else. A start never fails because the registry did.
- **A readable log** (0.7.1). `GuardLog` writes to `DbgPrintEx`, which on this lab machine - headless, over SSH,
  no kernel debugger, no DebugView - reaches nobody. Every line therefore also goes into a ring of 1024 lines
  inside the driver image, each with a sequence number and the milliseconds since `DriverEntry`, and
  `bc250kmd_cli log` reads it back through an escape (administrators only). The first 256 lines of a load are
  never overwritten, because the order of a start-up is usually the evidence. The rest wrap, and the lines the
  wrap cost are counted rather than quietly dropped. Appending takes a spin lock, so a caller above
  `DISPATCH_LEVEL` is counted instead of logged, and the count is printed with the rest. The ring survives a
  device stop and start but not a driver unload, which makes it a reload detector as well: see "Running stage A".
  How long the ring holds, the three rules a line on a hot path must use (a gate, a count cap, or the rate limit
  of `log_rate.h`) and the summary that goes beside the ring are in
  [docs/design/kmd-log-ring.md](../../docs/design/kmd-log-ring.md) (BD-097).
- The service is `ErrorControl = 0`: a failed start never stops the boot.

## The DDI table gate (M7 stage A, ADR 0008)

`EnableFullWddm` is a `REG_DWORD` setting of the driver state catalog (`driver/state/catalog.json`). The INF
writes its factory value 2 under `Parameters\DefaultsV2`, so an installed driver runs the full table at every load.
An absent value reads as 0, the display-only table, which is the fail-safe for a store without its defaults. The
current lab deployment runs the full table (M727 reports health flags 15, of which flag 1 is full WDDM, see
`tools/win/bc250kmd_cli/README.md`):

| Value | `DriverEntry` calls | Table |
|---|---|---|
| 0, or no value | `DxgkInitializeDisplayOnlyDriver` | the display-only table of M3 |
| 1 | `DxgkInitialize` | `wddm.c`: the full graphics miniport table, for this load only (the driver writes 0 back before it hands over the table) |
| 2 (INF factory value) | `DxgkInitialize` | `wddm.c`: the full graphics miniport table, at every load |

The gate is read once, in `DriverEntry`, before the driver object is touched, so at 0 not a line of `wddm.c` runs.
Both paths are counted by the same start budget, because both can cost a boot.

**One binary, one interface version.** The whole driver is compiled at `DXGKDDI_INTERFACE_VERSION_WDDM2_9`
(`bc250kmd.h` says why, with the measurement behind it): the WDK headers change the *shape* of `DXGKRNL_INTERFACE`
and of most `DXGKARG_*` structures with that macro, and `BC250_DEVICE` embeds a `DXGKRNL_INTERFACE`, so two
translation units at two versions would disagree about the layout of this driver's own device structure. The
display-only table is unaffected: `KMDDOD_INITIALIZATION_DATA` and all 30 of its members are identical at both
versions, and so are every member of `DXGK_DRIVERCAPS`, `DXGKARG_QUERYADAPTERINFO` and `DXGKARG_ESCAPE` that
`display.c` reads or writes. `Version` inside each table is a run-time value and is unchanged in either path.
ADR 0019 stage B1 moved the interface version from 0x5023 to 0xE003 (WDDM 2.9), the newest public version below
the `DRIVER_INITIALIZATION_DATA.Version` 0xF002 rule that would require the aperture segment in every CpuVisible
non-primary allocation. 0x10004 (3.1) was built as KMD 186-189 and never deployed, because VidMm at that version
refuses the VRAM-only CpuVisible shadow. Stage B4 (BD-307) makes `DXGK_DRIVERCAPS.WDDMVersion` a value of the start:
the setting `WddmVersionCap` of the driver settings state store (`bc250kmd_cli state set WddmVersionCap 0x2900`, next
start) picks one of 2.0, 2.1, 2.2, 2.4 ... 2.9. The default is 2.0. `wddm_level.h` lowers a value above the interface
of the start (`DXGKRNL_INTERFACE.Version`) or under an OS build below 22621, and the log line `wddm: level` says the
level, its source (default, state or clamp) and the clamp. 2.3 is not in the set. Every DDI the
2.1-3.1 headers add stays NULL (`bc250kmd.h`, `wddm.c` `WddmCheckReserved`): a static reading of the lab's dxgkrnl
(22621.6199) and of 26100.9549 finds no load check at 2.1-2.9 that names one of them for a full adapter, and each one
is tested for NULL before use. Two answers come with the level: QueryAdapterInfo type 16 (display caps extension)
answers all bits zero at every level, because at 2.2 or later a refusal makes dxgkrnl set VirtualModeSupport, and the lab
flavour's MPO caps say one queued flip per plane. The WHCP requirements of 2.1-2.9 (SetTimingsFromVidPn, MPO3,
periodic frame notification, paravirtualization and others) are a separate list and are not met yet.

### What stage A is, and is not

This section and "Running stage A" are the record of E16 (M61 to M71). They describe the full table as it was
at stage A. What it does today is in the file table above.

Stage A is the smallest driver dxgkrnl will accept as a full graphics miniport. It exists to answer one question
that no public source answers: does the adapter start, and does the desktop survive, when a started full WDDM
adapter is the only one in the machine and nothing can render on it. So it is built to be inert:

- no register, no BAR mapping, no doorbell in any of the new DDIs - the memory segment's geometry comes from what
  `vram.c` already identified behind `EnableVram`, and the display DDIs leave the firmware's framebuffer, which
  `display.c` owns, exactly where it is.
- no submission: a packet is recorded when dxgkrnl hands it over and reported finished from a DPC of our own,
  after the submit DDI has returned.
- a **software VSync**: the driver claims `FlipOnVSyncMmIo`, and dxgkrnl retires a queued flip only when the
  driver reports `DXGK_INTERRUPT_CRTC_VSYNC`. Stage A may not read the display core, so a periodic timer at
  60 Hz stands in for the real one, running only while a source is visible and only reporting while
  `DxgkDdiControlInterrupt` has the VSync switched on. `DxgkDdiGetScanLine` answers from that timer's phase.
  Without this the second flip never leaves the queue and DWM stops - it is the difference between stage A
  meeting its exit criterion and not.
- no failure return from the DDIs whose failure is a bugcheck.
- every new DDI logs its first calls, because *which* DDIs dxgkrnl calls on an adapter nobody can render on, and
  in which order, is the evidence stage A is run for. Counting goes on after the logging stops: each DDI keeps a
  call count and the log line its first call landed on, `QueryAdapterInfo` keeps every information type it was
  asked for and `BuildPagingBuffer` every operation, and presents, flips, VSync ticks and VSync reports are
  counted separately. `bc250kmd_cli log summary` writes all of it into the log ring on demand, and the stop does
  it by itself. `DxgkDdiResetFromTimeout` and `DxgkDdiRestartFromTimeout` are the only DDIs that log **every**
  call: a TDR changes what the whole run means.

  **Reading the summary: a counted thing with no line spent the budget, and `first at N` is not its line.**
  The budget is `BC250_WDDM_LOG_CALLS` (8) calls per DDI, whatever they answered, plus - for
  `QueryAdapterInfo` only - every refusal among the first 256. So a *late refusal* still gets a line and a
  *late success* does not, and "it has no line because it succeeded" is the wrong rule: E16 run 004 logs 9
  `QueryAdapterInfo` lines but counts 12, the three missing ones being types 11 (twice) and 10, which
  succeeded after type 14 had spent the budget, while type 16's refusal came later still and was logged.
  Worse for a reader, `first at N` is the ring's sequence number at the moment that type was first *noted*,
  which for a type that was never logged is a line belonging to some other call: in run 004 the summary says
  `adapter info type 10 ... first at 29`, and line 29 is the type 16 refusal. `tools/runcompare` prints the
  counted-versus-logged difference and refuses to print `first at` for such a type.

  **A log line holds 159 characters of text, and the print truncates without a word.** `GuardLog` writes into
  `char line[BC250_LOG_TEXT]` (160 bytes, the terminator included) with `RtlStringCchVPrintfA`. A line that
  needs more loses its last fields, and the reader sees no sign of it. That is how 0.7.207.1 printed
  `wddm summary: scan-out ... format/geometry/pitch/size/segment/alignment/gated 0/0/` and lost every refusal
  count (BD-070). A summary line therefore carries the numbers a tool parses first, and a line that does not
  fit is split into two lines with the same prefix. The gate `guardlog-width` of `tools/quality/quick.ps1`
  measures every `GuardLog` format in `driver/kmd` at its widest printing and fails on a new line over the
  limit. It reads the `.c`, `.inc` and `.h` files of that directory, because `wddm.c` includes
  `wddm_allocation_identity.inc` and that file carries a `GuardLog` call of its own. The formats that were
  already over the limit when the gate landed are listed in `tools/quality/guardlog_width_baseline.txt`, with
  the width each had, and that list can only shrink.

  Two lines of a pair are two samples. `WddmSummary` also runs while the adapter runs, because the overlay
  polls it, so a counter can move between the two `GuardLog` calls. Where a reader adds numbers across the two
  lines - the scan-out admission counts against the requested count, the object pairs against the live count -
  the driver copies the counters into locals first and prints both lines from one sample. The other pairs hold
  no such sum, and they stay what the rest of this summary is: independently sampled counters.

### Running stage A

Everything below is under `HKLM\SYSTEM\CurrentControlSet\Services\bc250kmd\Parameters`, all `REG_DWORD`, and every
install writes every gate back to 0.

**1. The gates.** Open `EnableMmio`, `EnableVram` and `EnableFullWddm`, so that the memory segment reported to
VidMm is the real carve-out and not an empty list. With `EnableVram` closed the driver declares zero segments and
says so in the log. That is a second data point, not the main one. `EnableGart`, `EnablePsp`, `EnableGfx` and
`EnableIh` stay closed: stage A submits nothing and starts no engine.

```powershell
$p = 'HKLM:\SYSTEM\CurrentControlSet\Services\bc250kmd\Parameters'
Set-ItemProperty $p EnableMmio 1; Set-ItemProperty $p EnableVram 1; Set-ItemProperty $p EnableFullWddm 1
```

**2. The reload, and why it is not optional.** `EnableFullWddm` is read in `DriverEntry` (`entry.c:80`), not at
device start, so changing it does nothing until `DriverEntry` runs again. A device disable and enable in Device
Manager (`pnpdevprop`/`pnputil`, or `Disable-PnpDevice`/`Enable-PnpDevice` over SSH) tears the device down through
`DxgkDdiRemoveDevice` and, when it was the last device the driver object had, Windows unloads the image and calls
`DxgkDdiUnload` (`Bc250Unload` in `pnp.c`). Whether that really happens on this machine is **not** something the
code can promise - it is the PnP manager's decision, and a driver whose image stays referenced is enabled again
without a new `DriverEntry`.

So do not assume it: the log ring answers it by itself. The ring is a static array in the driver image, so an
unload wipes it and the sequence number starts at 0 again.

```powershell
bc250kmd_cli log 0 | Select-Object -First 3      # note the highest sequence number and the gate line
Disable-PnpDevice -InstanceId <id> -Confirm:$false; Enable-PnpDevice -InstanceId <id> -Confirm:$false
bc250kmd_cli log 0 | Select-Object -First 3
```

If the second `log` starts at sequence 0 with a fresh `gate: EnableFullWddm 1` line, the driver unloaded and
re-read the gate: the full table is live. If the sequence carries on counting from where it was, the image never
went away, the gate was never re-read, and the only way in is a **reboot** (`shutdown /r /t 0`).

**3. Reading the log.** Read it **before** closing the gate again, for the same reason: closing the gate needs
another reload, and the reload takes the ring with it.

```powershell
bc250kmd_cli log summary > stage-a.txt      # counters into the ring first, then the whole ring
```

The output is `sequence seconds.milliseconds text`. The header line says how many lines exist, how many the
wrapping tail overwrote and how many were dropped because a caller was above `DISPATCH_LEVEL`, and whether the
full table is live at all (`table FULL WDDM`). The first 256 lines of a load are never overwritten, so the
start-up order survives however long the run was. A gap between sequence 255 and the next line is the wrap, and
`lost` counts it. Ask for `log summary` **once, at the end**: each call appends a block of about 40 lines, and
in a run long enough to wrap, every such block evicts as many lines of the run's middle from the tail. Plain
`bc250kmd_cli log` reads without writing and can be run as often as wanted.

**4. If the desktop freezes but SSH still works.** Close the gate and reload:

```powershell
Set-ItemProperty $p EnableFullWddm 0
bc250kmd_cli log summary > stage-a-frozen.txt        # the evidence, before the reload destroys it
Disable-PnpDevice -InstanceId <id> -Confirm:$false; Enable-PnpDevice -InstanceId <id> -Confirm:$false
```

If SSH does not answer either, the way back is the power button, and the start budget below takes over.

**5. What the start budget does in full WDDM mode.** `GuardCheckAndCountStart()` is called from
`Bc250StartDevice` (`pnp.c`), and `WddmBuildTable`, which `DriverEntry` calls when the gate is open, puts
that same function into the full table (`Data->DxgkDdiStartDevice = Bc250StartDevice`), so the budget covers
both tables with one counter. Every start increments
`UnconfirmedStarts`. `bc250kmd_cli confirm` clears it once the desktop is up. At
`BC250_MAX_UNCONFIRMED_STARTS` (2, `bc250kmd.h`) the driver refuses to start and Windows falls back to Basic
Display - so a full WDDM table that kills the desktop costs two boots, not an endless loop, and the third boot
comes up on Basic Display with SSH and the registry reachable. At stage A the confirmation was manual, because
`bc250mon` then confirmed a start by itself only at stage 61 (the first display-only present). The full table
now has its own automatic confirmation through the health witness (see "Built for a lab without a kernel
debugger", M457).

**6. The two runs.** Measured since this section was written (E16 runs 001 to 003, facts M62 to M64): the first
of the two runs below **cannot start** on the lab's Windows. dxgkrnl refuses a full, non compute-only adapter whose
software key has no `UserModeDriverName`, right after the DRIVERCAPS query. Every gate-open run uses `package-umd`.
the plain `package` is for display-only use. The original plan is kept below because the build still produces both.

Stage A was planned to run **twice**, the difference being the `UserModeDriverName` block in
`bc250kmd.inf`, which ships commented out:

1. **without it** (`package`) - the adapter has no user-mode driver name at all, so Direct3D cannot even load one.
2. **with it** (`package-umd`), and `bc250umd.dll` from `driver/umd-stub` installed - the DLL loads and every
   `OpenAdapter` entry point returns `E_NOTIMPL`. Each one writes a line through `OutputDebugString` first, so
   which entry point the runtime asks for, and in which order, is visible to any debug-output viewer without the
   DLL keeping state.

Those are two different failures and the runtime may not treat them alike. Both packages come out of one
`build.ps1 -UmdStub` run (below) carrying the **same** `bc250kmd.sys`, which the build proves by printing both
copies' SHA256: the second run must differ from the first in the INF and the DLL only, or it measures two things
at once. The run 2 INF is generated from the repository's by the markers documented inside `bc250kmd.inf`
(`;@UMD` enables a line, `;@PLAIN-ONLY` disables one) and the build throws if they are missing, because a run 2
package quietly missing that block is byte for byte the run 1 experiment wearing the wrong name.

`UserModeDriverNameWow` is deliberately **not** written. Only a 64-bit stub is built, so a Wow value naming
`bc250umd.dll` would point 32-bit processes at a file that is not in SysWOW64, and "the runtime never asked for a
32-bit driver" and "it asked and the load failed" would look identical - which is the one distinction run 2
exists to make. Everything that renders in run 2 (DWM on this x64 build, and the Direct3D 11 attempt from the SSH
session) is 64-bit. The INF says what it would take to add it.

## VidPN source modes and DXGI display formats (0.7.201)

The miniport offers one geometry for the one source: the mode that the firmware left. It can offer this
geometry in more than one pixel format. `display_modes.h` gives the list. The list comes from the shared
surface format table (`driver/contract/amdgpu_wddm_surface_format.h`):

1. `A8R8G8B8`. This is the format of the firmware's plane, and it is always first.
2. `A8B8G8R8` and `A2B10G10R10`, when the flip of this start programs them. These are the composed rows
   that DXGI can name (`R8G8B8A8_UNORM`, `R10G10B10A2_UNORM`) and that the flip admission takes.

Each format of the list passes the format clause of the flip admission (`Bc250PlaneScanoutBytes`,
`plane_format.h`). The list and `Bc250ScanoutAdmit` call the same function. A committed source mode gives
its format to the primary of the source, and the first flip of that primary goes through the admission.
A mode in a format that the flip refuses is thus a mode whose flip fails (BD-407).

Step 2 has three conditions, and the list reads them through one function (`DisplaySourcePlanned`,
`display.c`):

- The full table, with `OfferComposedSourceModes` not 0.
- The start decoded the firmware's plane format (`wddm: plane formats on` in the log). It decodes the
  format only when the row of the display IP proves a 32-bit primary in another format (`dcn_caps.h`).
  A device with no row does not decode it, and a start that did not read its PCI identity has no row.
  The log then has `dcnflip: plane format: no display IP row ...` before `wddm: plane formats off`.
- The inherited pipe is not the fixed one. The static route by selection has the fixed pipe
  (`connector: inherited-only child` in the log, and `fixed 1` in the `inherited:` line of a scaled
  firmware mode).

The last two are the start inputs of the plane format rule of the flip (`Bc250PlaneFormatsOpen`,
`plane_format.h`). The flip and the scan-out caps trailer read that rule at the moment of the flip
(`DcnPlaneFormatsOpen`, `dcn.c`). The list reads it for each steady state of the start
(`Bc250PlaneFormatsOffered`). On a start that fails a condition, the list holds `A8R8G8B8` only. Before
this rule such a start offered the two other formats, and the flip refused them.

`A16B16G16R16F` (`R16G16B16A16_FLOAT`) has no source mode. From 0.7.201 until the fix of BD-407 the list
held it, and a full-screen swap chain of that format failed in `SetFullscreenState`. The UMDs present a
buffer of that format through composition, as before. The plan that gives the format a source mode again
is `docs/design/fp16-scanout.md`.

`CommitVidPn` and `IsSupportedVidPn` accept a pinned source mode only in a format of the list.
`CommitVidPn` writes one log line when the committed format changes:
`display: CommitVidPn source WxH format F stride S`.

Up to 0.7.200.1 the list held `A8R8G8B8` only. 3DMark Steel Nomad then stopped with "Display mode list not
found for given format" (lab session native-caps349). A start that fails a condition of step 2 has that
list again. `tools/win/dxgimodes` lists the KMT and DXGI mode
lists for each format. Use it to measure the change. To turn step 2 off, set the REG_DWORD
`OfferComposedSourceModes` to 0 under the service's `Parameters` key and restart the adapter. The INF does
not write this value, and the default is 1.

## Scan-out admission (M15.14, 0.7.207.1)

`SetVidPnSourceAddress` may program the plane with an application's own swap-chain buffer when the
buffer's creator asked for scan-out and described it. The rule is `scanout_admit.h`, the design note is
`docs/design/scanout-admission.md`, and the gates are `scanout-admit` and `vidpn-flip`.

To turn it off, set the REG_DWORD `EnableScanoutAdmit` to 0 under the service's `Parameters` key and
restart the adapter. A candidate that asks for scan-out is then refused with the status `gated`, every
other candidate keeps the checks it had in 0.7.205.1, and the start behaves as that revision did. The
INF does not write this value, and the default is 1. The flip gates `EnableMmio`, `EnableDcnWrite` and
`EnableVidPnFlip` are a different thing: they remove every hardware flip, DWM's own primary included.

## DirectFlip handshake (M15.14 increment 2, 0.7.213.1)

`EnableDirectFlipHandshake` decides whether this adapter start tells the compositor's user-mode driver
that a client scan-out flip will be admitted. It is a REG_DWORD under the service's `Parameters` key, and
from 0.7.213 **the default is 1: on,** written by the INF and by the release installer, with 0 as the one
switch that puts the trailer away again. The one process whose behaviour changes is the compositor, and a
wrong "yes" costs a copy the OS no longer makes, which is why the driver ANDs the value with every
start-latched fact the flip path needs before it publishes anything.

With the value at 1 the `DXGKQAITYPE_UMDRIVERPRIVATE` reply carries the `bc250_scanout_caps` trailer
(`driver/contract/bc250_scanout_caps.h`): 24 bytes at offset 1496, after the adapter identity trailer,
holding the `DIRECT_FLIP` flag and the POST geometry. A reader must query at least
`BC250_SCANOUT_CAPS_TOTAL` (1520) bytes. The driver writes the trailer only when the whole of it fits.
In 0.7.213.1 the readers that size their query that way are the two application shells
(`driver/umd/dxvk/adapter-identity.h`, `driver/umd/d3d12/adapter-contract.h`). The compositor's own
user-mode driver, the router front, does not query the trailer yet and still answers
`pfnCheckDirectFlipSupport` FALSE, so this value cannot change the desktop's DirectFlip answer in this
revision. What it changes is what the trailer says when a reader asks.

The value alone is not enough. `WddmStart` ANDs it with every start-latched fact the flip path needs -
`EnableScanoutAdmit`, `VidPnFlipEnabled` (that is `EnableMmio` and `EnableDcnWrite` and
`EnableVidPnFlip`), mapped MMIO, VRAM, page-aligned VRAM bases and a non-empty POST geometry - so a
closed kernel path can never leave the shell agreeing to a flip this driver would refuse. The start log
says which input closed it:

```
wddm: DirectFlip handshake off (no client flip offered)
wddm: DirectFlip handshake inputs: asked 1 gate 1 flip 0 vram 1 mmio 1 aligned 1 post 1
```

Rollback order, widest first: set `EnableDirectFlipHandshake` to 0 and restart the adapter. The trailer
is then absent and the start is byte for byte 0.7.208.1 at every buffer size. `EnableScanoutAdmit` 0 also
closes it, and additionally refuses every candidate that asks for scan-out. The flip gates below that
remove every hardware flip and are not a rollback of this feature.

The kernel driver's own admission never reads this switch: `SetVidPnSourceAddress` decides with
`scanout_admit.h` and `AddressAllowed` alone, so a stale or wrong "yes" in user mode cannot widen what
may be programmed into HUBP0.

## Plane pixel formats (M15.14, 0.7.216.20)

`EnableScanoutPlaneFormats` decides whether the driver changes the plane's pixel format at a flip. It is a
REG_DWORD under the service's `Parameters` key. The INF and the release installer write 1, and absent also
means 1. At 1 and with the VidPN flip path open, the start reads the firmware's three format registers
(`HUBP0_DCSURF_SURFACE_CONFIG`, `HUBPRET0_HUBPRET_CONTROL`, `CNVC_CFG0_CNVC_SURFACE_PIXEL_FORMAT`). If
they hold ARGB8888, the driver can flip RGBA8 and RGB10A2 surfaces as well as BGRA8. It then sets
`BC250_SCANOUT_CAPS_PLANE_FORMATS` in the scan-out caps trailer. The encodings are in `plane_format.h`, and
the design is in [scan-out admission](../../docs/design/scanout-admission.md#plane-pixel-formats-0721620).

The flag follows the flip path at the time of each query (`DcnPlaneFormatsOpen`, BD-197). A fixed inherited
pipe takes ARGB8888 only, so the flag is clear while it is on screen. An enabled connector that keeps its
inherited mode takes the other formats, and so does a runtime mode of the connector: its commit programs the
pipe for a 32-bit surface at the mode's pitch. While a commit or a detach has no valid runtime surface, the
flag is clear. From 0.7.216.62 to 0.7.216.103 the flag was clear for every enabled connector, so DWM composed
every RGBA8 and RGB10A2 chain on a DP screen.

The three format registers have more fields than the format. The driver writes them from the values of the
pipe's current owner. The firmware's capture gives every field, and after a connector commit the
`DET_BUF_PLANE1_BASE_ADDRESS` field comes from the commit's DML plan, because the commit writes that field
(`hubp201_program_requestor`). For a 32-bit surface the plan gives 0, as the firmware does on unit A. The
plane goes back to ARGB8888 at each connector commit, restore, stop, flip to the desktop surface, and
power-down of a connector or of a pipe with a smaller source mode. The inherited pipe at its native mode
keeps its last flip at D3 and at reset, address and format together. The CPU blit (`DcnScanoutMapping`) takes
ARGB8888 only.

At 0 the driver does not read the registers, the flag stays clear, and every flip uses ARGB8888, as in
0.7.216.18. This is the bisect switch of the feature. The start log says which way it went:

```
dcnflip: plane format: firmware argb8888 config 0x00000008 crossbar 0x00E40000 cnvc 0x00000008
wddm: plane formats on
```

The summary line `wddm summary: plane formats ...` counts the flips of each format, the format changes
and the refusals.

## Scaled plane 0 (BD-223, lab flavour)

`LabScaledPlane` is a REG_DWORD under the service's `Parameters` key, read once at `DriverEntry`. Only the lab
flavour reads it. It is not a catalog setting, so a lab arm can swap the KMD image over the installed package.
Absent means 0, and the installer does not write it. Bit 0 offers the multiplane-overlay caps
and the Check answer for one plane 0 that is smaller than the source mode and that DSCL0 scales up. Bit 1 reports
the VSync as the MPO type. Bit 2 says `MaxOverlayPlanes` 2. Bit 3 makes the two caps DDIs answer the stretch caps
(16.0 and 4.0). The start keeps only these four bits (mask 0xF). The switch is open only while the DirectFlip handshake
is on. The design is in [scaled-flip.md](../../docs/design/scaled-flip.md). The start log says which way it went:

```
lab: scaled plane selector read (read only; value 0x1, 0x00000000)
wddm: scaled plane 0x1 (LabScaledPlane 0x1, handshake 1)
```

## CPU view on demand (BD-210, BD-352)

VidMm gives every CpuVisible allocation a CPU view in the process that creates it, also when nothing maps the
allocation. A 32-bit process runs out of address space on such views. Some CpuVisible allocations therefore also get
`DXGK_ALLOCATIONINFOFLAGS_WDDM2_0.CpuVisibleOnDemand`. VidMm then makes the view at the first Lock2. `CpuVisible`
stays set, so a Lock2 works as before. The KMD maps allocations only by physical address, so no kernel path needs the
VidMm view.

One rule decides for every allocation (`Bc250CpuViewOnDemandAllowed`, cpu_view_policy.h). Its inputs are the record
class and the supported segment set. Only two classes get the flag:

- a UMD allocation from a version 2 blob that is CpuVisible and asks for no scan-out (`UmdBlobCpuViewClass`,
  umd_blob.c). BD-210 G1.
- a type-0 LB7A allocation whose E26R record (version 2 or 3) asks for none of CPU_READ, PRIMARY, SCANOUT and
  DISPLAYABLE (`Bc250CpuViewClassOfRecord`). This is a shared surface of a UMD, for example the D3D12 shell's
  shareable envelope. BD-352.

The CDD shadow and the BD-156 staging surface (CPU_READ records), the surfaces of the display path, a GPU-only record,
a version 1 blob or record and a standard GDI surface keep the view at the create.

The segment set must be the aperture segment alone: the GTT heap of a UMD blob (`UmdBlobPlacement`), or a shared
type-0 record (`WddmGdiRecordPolicy`). VidMm refuses the create of a CpuVisibleOnDemand allocation whose segment set
includes the local segment. On unit A (2026-11-10) a 32-bit DEVICE_LOCAL|HOST_VISIBLE `vkAllocateMemory` failed with
`VK_ERROR_OUT_OF_DEVICE_MEMORY` and `D3D11CreateDevice` failed with `E_OUTOFMEMORY` while the flag was on for
VRAM-heap allocations. The same KMD without the flag passed both.

The release flavour always sets the flag. In the lab flavour, `LabCpuVisibleOnDemand` (a REG_DWORD under the
service's `Parameters` key, read once at `DriverEntry`, not a catalog setting) = 0 turns it off, for an A/B run on one
KMD. Absent or any other value keeps it on. The start log and the summary say:

```
wddm: cpu view on demand on (VidMm maps a cpu-visible aperture allocation at its first Lock2: umd gtt, lb7a plain)
wddm summary: cpu view on demand (on): gtt <allocations> (<MiB> MiB), lb7a <allocations> (<MiB> MiB)
```

The `gtt` count is a part of the `cpu-visible` count of the line `wddm summary: umd cpu view`. The `lb7a` count is a
part of the `cpu-visible` count of the line `wddm summary: lb7a cpu view`. `cpu_view_policy_test.c` (run by
`run_umd_blob.ps1`) tests the rule with every record class and the placement that `WddmGdiRecordPolicy` gives it.
`driver/kmd/test/check_cpu_view_on_demand.py` (quick gate `cpu-view-on-demand`) checks the KMD side and its
negative controls.

After each DRIVERCAPS line comes `wddm: DRIVERCAPS mpo <SupportMultiPlaneOverlay> planes <MaxOverlayPlanes> misc
<MiscCaps.Value>`. Bit 0 of `misc` is `SupportContextlessPresent`, which the KMD sets from WDDM 2.4 (BD-403).
From WDDM 2.4 the `mm` field of the DRIVERCAPS line also has bit 4, `CrossAdapterResource` (tier 1 of the
cross-adapter resources, copy). dxgkrnl then admits a cross-adapter allocation and calls `DxgkDdiDescribeAllocation`
for it. The KMD answers a BC2A allocation without scan-out as a buffer: `Width` is the byte count, `Height` 1,
`Format` `D3DDDIFMT_UNKNOWN`. The summary line `wddm summary: describe allocation: surface <n>, cross-adapter buffer
<n>, refused <n>` counts the answers. The cross-adapter count stays 0 on the desktop and in games, because only an
application that asks for a cross-adapter heap makes one. `cross_adapter.h` gives the contract and its sources.
The log ring keeps the first 256 lines of a start, and the first DRIVERCAPS line comes after them, so a busy start
can lose it (BD-324). The KMD keeps the first reply of the start, and `bc250kmd_cli log summary` prints it:
`wddm summary: DRIVERCAPS first <size> bytes: wddm <version>/<source> ...` with the fields of the
`wddm: DRIVERCAPS into` line, then `wddm summary: DRIVERCAPS first mpo <0|1> planes <n>`. Before the first reply
the summary says `wddm summary: DRIVERCAPS first: no reply in this start yet`.

The summary lines `wddm summary: scaled plane ...`, `wddm summary: plane shape ...` and
`wddm summary: plane check <verdict> <count>` count the Check answers, the flips and the shape writes.

## VMID pool (0.7.214.1)

`EnableVmidPool` decides how many VMIDs the WDDM jobs use. It is a REG_DWORD under the service's
`Parameters` key. From 0.7.214 **the default is 1: on.** The INF and the release installer write it, and an
absent value is also on. The driver reads it once, when the adapter starts.

With the value at 1, each page-table root gets its own VMID from a pool. A root keeps its VMID while it
submits. A new root takes the VMID that was used least recently, but only if the last job of that VMID has
retired. When no VMID is free, the submission waits, as before. The driver never changes the root of a VMID
whose last job has not retired. The design and the host tests are in
`docs/design/gfx-submit-root-serialization.md`.

The pool is VMIDs 1 and 3 to 15. VMID 0 (the GART aperture) and VMID 2 (the paging node) are never in it.
Before the first job, the driver reads the page-table base of all 16 VMIDs. A VMID in 3 to 15 that is not
zero is excluded, and the start log says so:

```
gfx: VMID pool on (EnableVmidPool)
gfx: VMID bring-up read: non-zero 0x0005 unread 0x0000, pool 0xFFFA (14 VMIDs), excluded 0x0000
gfx: VMID 0 base 0x... at bring-up: GART aperture, reserved
```

The summary gives the counters. `rule refusals` must be 0:

```
wddm summary: VMID pool on, members 0xFFFA, excluded 0x0000
wddm summary: VMID pool: 812 claims, 40213 reuses, 3 busy, 0 rule refusals
wddm summary: VMID pool FLUSH_TLB: 4410 built, 61740 VMID invalidations
```

Rollback: set `EnableVmidPool` to 0 and restart the adapter. Every job then runs at VMID 1, and a job of
another root waits for the ring to drain, as in 0.7.213.1. A fault report and a timeout report name the
VMID and its tenants (`ih: GPU FAULT vector vmid N now: root ... pid ...`), because with the pool a VMID
alone no longer identifies the process.

## Scan-out witnesses in the summary

`bc250kmd_cli log summary` carries, besides the two scan-out admission lines:

- `type0 creates asked/not by record ...` and `type0 creates other ...`: every type-0 allocation this
  start placed, by the E26R resource record it arrived with. `none` is a create with no resource private
  data at all, which is what every standard allocation is - the compositor's own primary included - so
  this is the line that says what record DWM's output primaries carry and whether they even are a
  resource of our shell (`PRIMARY records`, `in a resource group`).
- `flip flags mode/immediate/shared-transition/independent ... redirected presents ...`: what the OS
  asked for, from `DXGK_SETVIDPNSOURCEADDRESS_FLAGS` of every accepted address call and from
  `DXGK_PRESENTFLAGS.RedirectedFlip`. `shared-transition` and `independent` are the kernel-side witness
  that the OS really entered DirectFlip and then independent flip. The driver reads these as bitfields,
  never as transcribed masks: the trailing comments in the WDK's `d3dkmddi.h` give `0x00000010` for both
  `FlipStereoTemporaryMono` and `FlipStereoPreferRight` and are shifted by one bit from there on, so a
  copied number would report a run that did enter independent flip as a run that never did.
- `DirectFlip handshake on|off`: the answer this start publishes, as a word. It is also in the start-time
  line, but the log ring holds minutes: a trial that reads the counters later must still be able to tell
  "no candidate reached the driver" from "nobody was ever offered the flip", which is the one distinction
  the handshake is about. `tools\win\d3d12queue\scanout-trial.ps1` reads all four lines and names the state
  in its verdict.
- `contextless presents (driver-wide) <calls>, redirected <n>, refused <n>`: the `DxgkDdiPresent` calls
  with `hContext` NULL (BD-403). From WDDM 2.4 the KMD sets `SupportContextlessPresent`, and dxgkrnl then
  sends every independent-flip token without a context. Thus these presents are not in `presents` or in
  `redirected presents` above. Such a call names no adapter, so the count is for the whole driver. `refused`
  counts the calls without a context that ask for a copy, a fill or a DMA buffer. The KMD cannot build them
  and returns `STATUS_ILLEGAL_INSTRUCTION`. `present_contextless.h` gives the contract and its sources.

## Memory sizes in the private caps (0.7.216.28)

`VramPatchCaps` replaces the captured local and CPU-visible VRAM totals with the application segment's size.
It uses the same `WddmMemoryLayout` calculation as `QUERYSEGMENT4`.
The POST framebuffer, reserved tail and page-table storage are excluded.
CPU-visible VRAM describes the same pool, so it adds no capacity.
If the segment layout or aperture admission is unavailable, both totals are zero.
No registry setting changes this calculation.

The historical GTT word in the template is not a current Windows memory measurement.
The winsys must use the capacity from `KMTQAITYPE_GETSEGMENTSIZE.SharedSystemMemorySize`.
An aperture window does not bound all system memory mapped through GPU page tables.
See the WDDM 2.0 [GPU segments contract](https://learn.microsoft.com/windows-hardware/drivers/display/gpu-segments).

This patch does not change the segment descriptors, DXGI memory totals or process budgets.
Those values come from VidMm and can include private table storage or shared system memory.
They need not equal the application's local heap.
RADV's separate APU heap policy and dynamic budget reporting need their own validation.

The VRAM geometry host suite extracts the production patch and layout functions.
It checks changing carve-outs and refuses the old unpatched capture as a negative control.
The caps suite checks byte offsets against the contract structures.

## Build

```powershell
pwsh driver\kmd\build.ps1 -Kits $env:BC250_ROOT\toolchain\nuget -Out $env:BC250_ROOT\scratch\build\bc250kmd
pwsh driver\umd-stub\build.ps1 -Kits $env:BC250_ROOT\toolchain\nuget -Out $env:BC250_ROOT\scratch\build\bc250umd
```

For stage A's second run, build the stub first and hand it to the driver build, which then writes both packages:

```powershell
pwsh driver\umd-stub\build.ps1 -Kits $env:BC250_ROOT\toolchain\nuget -Out $env:BC250_ROOT\scratch\build\bc250umd
pwsh driver\kmd\build.ps1 -Kits $env:BC250_ROOT\toolchain\nuget -Out $env:BC250_ROOT\scratch\build\bc250kmd `
                          -UmdStub $env:BC250_ROOT\scratch\build\bc250umd
```

`<Out>\package` is run 1 and `<Out>\package-umd` is run 2. Both are catalogued and test-signed, and the run 2
catalog covers `bc250umd.dll` as well. Without `-UmdStub` nothing about the plain package changes.

### The version resource (BD-166)

A driver built for a release takes that release's version:

```powershell
pwsh driver\kmd\build.ps1 -Kits ... -Out ... -PackageVersion 0.7.216.102-tester.31 [-Flavour lab]
```

`-Flavour` selects the compiler flags, version resource and byte check together. Its default is `release`.
The old `-Lab` switch is an alias for `-Flavour lab`, and `-Lab:$false` selects `release`.
If both parameters are explicit, they must agree. A conflict stops the build before tool discovery or output
cleanup. A lab package needs `-PackageVersion`. `-CompileOnly` and `-ExportCommandsOnly` may omit it, including
when called with the old `-Lab` alias.

The build then writes `<Out>\obj\version-stamp.h` with `tools\build\versionstamp.py rc-header`, compiles
`driver\kmd\bc250kmd.rc` against it with the kit's `rc.exe`, and gives the compiled `bc250kmd.res` to the link.
The driver reports `40.7.216.102` as its file version: the AMD-scheme number of the package version, mapped by
the same code that stamps every user-mode file of the package, so `versionstamp.py check` holds one expectation
for all of them. This is why the number is never written in the recipe or in the `.rc`, and why the mapping
refuses an already-mapped number (`versionstamp.py`, `package_version_arg`).

The kernel driver cannot be stamped after the link the way the user-mode files are: the release pins its
Authenticode digest, and a stamp after the signature would break it. Hence the compiled resource.

Without `-PackageVersion` the driver links as before and carries no version resource, which is right for a
gate or a bench build: it belongs to no release, and a number invented here would be a second source of it.
A file with no resource reports `0.0.0.0`, and a game may act on that (Counter-Strike 2 refuses its own
renderer on an AMD driver below `30.0.14023.1009`), so a driver that ships carries one.
`tools\build\test_kmd_version_rc.py` (quality gate `kmd-version-rc`) compiles the resource, reads the bytes
back and checks that this recipe still builds it in.

From a git worktree, set `BC250_ROOT` (or pass `-QualityWorkspace`). Without one of the two, this build and
the recipes under `tools\build\` take the workspace to be the repository's parent directory, which for a
worktree is the directory that holds the worktree: the kits, the Mesa sources and the quality gates are then
all missing, and `radv-contract` and `umd-contract` fail for a reason that has nothing to do with the change.

## What M3 had to prove on hardware (acceptance, mirrors E05)

The inherited TMDS path admits one enabled HDMI or single-link DVI encoder routed from OTG0.
It measures eight frames with QPC, checks both halves, and caches one pixel rate for this start.
The measurement stops after 0.5 seconds or 50,000 polls. A stalled counter or an uncertain result
fails the start with the saved timing record. The DP DTO path keeps its existing clock calculation.
TMDS offers only the firmware mode and skips DP AUX, scaling and DP audio. DDC, HDMI audio,
TMDS mode changes and switching between DP and HDMI while running are not implemented here.

Met in E06 (M28, M29). Kept as the record of the criteria.

1. Installs on the device, starts without a problem code, desktop stays visible at the firmware's mode.
2. `LastStage` reaches 61 (first present done).
3. A BAR5 sweep with `bc250rd` before and after finds no change caused by the driver.
4. Survives disable/enable and a reboot. Uninstall brings Basic Display back on the same framebuffer.
5. Measured, either way: does `D3DKMTEscape` reach a display-only driver (decides the control channel for M4).
