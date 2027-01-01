<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Hardware notes

Things marked TBD are filled in from the first diagnostic run (E01). Community knowledge below is `HYPOTHESIS` until we see it on our unit.

## The board

- ASRock BC-250: AMD "Cyan Skillfish" APU (6 Zen 2 cores usable of 8, RDNA-class GPU, GC 10.1.3), 16 GB GDDR6 shared (UMA), PCI `1002:13FE`. Sold as a 12-board mining blade. Ours is a single board.
- Related Oberon-family silicon (unverified on our hardware): PlayStation 5 (Oberon) and the AMD 4700S desktop kit share the same silicon lineage. Community reports describe the AMD 4700S as a headless variant without routed video output (`HYPOTHESIS`, no lab measurement or PCI ID admission yet).
- IP versions per Linux discovery: GC 10.1.3, NBIO 2.1.1, MMHUB 2.0.3, ATHUB 2.0.3, OSSSYS 5.0.1, HDP 5.0.1. The same discovery lists SDMA 5.0.1 (x2), MP0/MP1 11.0.8, THM 11.0.1, SMUIO 11.0.8, DCN 2.0.1 class display.
- Memory: the community specification gives 256-bit GDDR6 at 14 Gbps, about 448 GB/s of peak bandwidth, and 1750 MHz with `tCL` 24 ([M789](facts/hardware.md#m789), third-party). Our measured copy is 386-389 GB/s, about 86 % of that peak ([M776](facts/games.md#m776)). On that reading the `mclk and fclk 450 MHz` that amdgpu reports is a misreport of the same state and not a low memory state. One instrument has yet to read both sides (wishlist L39).
- Video block: VCN 2.0.3 is present (hardware id 12, instance 0, [M787](facts/hardware.md#m787), third-party). amdgpu adds no driver block for it on this family, so it offers no UVD, VCE or VCN ring ([M46](facts/linux.md#m46)). The community reports the island power- and clock-gated and the PSP refusing its firmware (`fw_type` 13, `ITEM_NOT_FOUND`). It also reports the first VCN MMIO access wedging the machine. **Never read or write the UVD0 window.** `tools/diagusb/gen_probes.py` and `tools/win/bc250rd/gen_allowlist.py` deny it by rule, each with a host test.
- Display: the DisplayPort reference clock is 600.000 MHz, read from `CLK4_0_CLK4_CLK2_CURRENT_CNT` ([M788](facts/display.md#m788)). Take the reference from that counter, never from a nominal constant, and do not trust the VBIOS downspread flag. The part has two timing generators against four pipes (`dcn_2_0_1_offset.h`, `num_timing_generator` 2 in `dcn201_resource.c`), so a two-screen limit follows from the timing generators.
- Shader ISA: what the silicon does, against what LLVM and Mesa say it does, is in
  [gfx1013-isa.md](gfx1013-isa.md). Two findings belong beside the IP versions above. No GFX10.1
  dot-product instruction computes a dot product on this part, and it reports no error when asked
  ([M865](facts/hardware.md#M865)). VOP2 opcodes 0x0d and 0x0e still hold the SI and CI legacy
  minimum and maximum, which GFX10 leaves empty and GFX10.1 reassigned on paper
  ([M866](facts/hardware.md#M866)).
- CPU: a Zen 2 core (family 17h, model 47h) with the x86-64-v3 feature set. It has AVX2, FMA3, BMI2, MOVBE and SSE4a,
  and no AVX-512, VAES or VPCLMULQDQ ([M906](facts/hardware.md#m906)). The floating-point unit of each core has two
  pipes, each 256 bits wide ([M910](facts/hardware.md#m910)). FMA and FMUL share one pipe, and FADD uses the other.
  Both pipes take `pshufb` and `vpaddd`. FMA, FADD and FMUL thus each issue once per cycle, at 256 bits as fast as at
  128 bits, and `pshufb` twice per cycle ([M907](facts/hardware.md#m907)). That is half the issue rate per core of
  desktop Zen 2, for which AMD documents two of each per cycle. For the six cores, the FP32 FMA peak at an equal
  clock is 6 x 16 / (8 x 32) = 37.5 % of an eight-core desktop Zen 2. This is the FMA peak, not general CPU
  performance. One thread reads memory at 17 GB/s and copies a frame at 14.9 GB/s with non-temporal stores. The C
  runtime `memcpy`, called for each row, reaches 8.7 GB/s ([M908](facts/hardware.md#m908)). A build for this CPU
  uses `-march=x86-64-v3 -mtune=znver2`. Do not use `-march=znver2`, because SSE4a is absent on Intel CPUs.
  `tools/win/cpubench` measures M906 to M908, and the evidence of M910 holds its own kernels.
- Unit A: BIOS P3.00 with SMU firmware 0.58.6.0 ([M965](facts/hardware.md#m965)). The BIOS flash is a
  Macronix MX25L12873F on header J4004 ([M966](facts/hardware.md#m966)). `tools/spiflash` reads it with a
  CH341A, and a programmer-made backup of unit A exists outside the repository. VRAM carve-out 8 GiB
  ([M14](facts/hardware.md#m14)). Board revision TBD.

## Platform setup (community consensus)

- BIOS: use only an image from ASRock. Many guides recommend a modified P3.00 image with the chipset menu. Nobody here verifies such an image, and it can contain malware. UMA frame buffer 512 MB (or larger), **IOMMU disabled** (the IOMMU path is reported broken on this board), UEFI boot, clear CMOS after flashing. P4.00 variants are reported as unstable for 3D. Flash only with a programmer-made backup at hand.
- PSU: the board takes 12 V through a PCIe 8-pin connector (NOT EPS: the keying is similar, the pinout is not). Our supply: Metalfish 300 W, adequate for stock settings, no headroom for aggressive overclocking.
- The M.2 slot uses PCIe 2.0 x2.
- Kernels: 6.18.18+ LTS or 6.12 LTS are reported good. 6.15.0-6.15.6 and 6.17.8-6.17.10 broken. No `amdgpu.sg_display=0` needed on current kernels. Never pass `amd_iommu=on`.

## Limits for our experiments

- GPU clock and voltage: only the points of the DPM table in `docs/design/dpm.md`. The table runs from 500 MHz / 820 mV, the idle point, to 2000 MHz / 1000 mV. That table is the written reason for going above 1500 MHz / 900 mV (decision of 2026-09-30). The base and start clock stays at 1000 MHz. The automatic clock range is 500-2000 MHz, with a default upper limit of 2000 MHz (decision of 2026-10-10). `DpmMaxMHz` can select a lower ceiling. Nothing above 1000 mV without an overclock tier (see "Overclock tiers" below). Thermal: from 70 C the DPM governor raises one level at most. The raise comes 1 s to 4 s after the last raise (thermal ramp, KMD 0.7.203, after session 367). At 87 C or more the DPM governor does not raise the clock or the voltage (warm zone, KMD 0.7.204, decision of 2026-10-04). In KMD 0.7.200-0.7.203 the limit was 85 C (after session 344). At 87 C the thermal cap steps down and the clock gate refuses a raise (decision of 2026-10-01, was 85 C). At 90 C the clock goes to the thermal floor, 800 MHz (`BC250_DPM_THERMAL_FLOOR_LEVEL`). That is the lowest point the thermal cap uses, and not the lowest point of the table. Only the thermal cap and the idle state may go below 1000 MHz, all at 820 mV. The cap goes to 900 and 800 MHz and never lower (KMD 0.7.205, decision of 2026-10-05). The clock the part ran at when it went hot does not change that bottom. The idle state goes to 500 MHz while the GPU has no work (KMD 0.7.207, decision of 2026-10-05). It leaves that point at the first tick with work. `DpmIdleMHz` 0 turns the idle state off. The load never asks below 1000 MHz. The firmware accepts the two sub-floor points. Session 402 held 800 MHz at VID 116 in 49 readbacks and 900 MHz at VID 116 in 4, with no refusal ([M785](facts/hardware.md#m785)). 1000 MHz is only the lowest `sclk` level the tables publish ([M47](facts/hardware.md#m47)) and the bound of the imported Linux path. It is not a measured hardware floor. The KMD still withdraws a sub-floor point or the idle point for the rest of a start if the SMU refuses it.
- GPU voltage band (KMD 0.7.213.1, the operator's V/F curve, decision of 2026-10-06): the voltage at a clock may
  go down to the table's line less 25 mV (`BC250_CURVE_UNDERVOLT_MV`), and never under 820 mV, which is the
  voltage the lab point has run at for weeks. `bc250_clock_floor_mv_ex(MHz, 0)` is that bound and every gate uses it.
  The band is one depth for the whole curve, so the deepest admitted undervolt at 2000 MHz is 975 mV, and 1000 mV
  stays the absolute ceiling. The curve cannot raise a voltage above the table's line at that clock.
  25 mV is about two VID steps of 6.25 mV. A deeper undervolt needs a measured lab result first: an unstable
  voltage appears as a hang or a TDR under load, not as a refusal, which is why the trial window reverts by itself.
- Over-current protection: the community reports a board-level lock band on 40-CU boards. It starts between about 1850 and 2200 MHz and catches every tested board at 2400 MHz. AC removal is the only exit ([M790](facts/hardware.md#m790), third-party, no log). Our hard ceiling of 2000 MHz lies inside that band. The release DPM upper limit is 2000 MHz since 2026-10-10. Keep the smart plug ready for runs near the reported lock band. Without an overclock tier, nothing above the 2000 MHz hard ceiling is admitted.
- Overclock tiers (a project decision, `docs/design/dpm.md` "Overclock tiers"). A positively identified BC-250 can
  run one of two higher envelopes when its owner chooses one in the control app. The app asks for the cooling type
  and tells the risks once first. The defaults do not change: 2000 MHz for the GPU and 3500 MHz for the CPU.

  | Tier | GPU ceiling | GPU voltage cap | CPU limit |
  |---|---|---|---|
  | none (the default) | 2000 MHz | 1000 mV | 3500 MHz |
  | air | 2200 MHz | 1050 mV | 3900 MHz |
  | liquid (AIO) | 2300 MHz | 1075 mV | 4100 MHz |

  The GPU points above 2000 MHz are 2100/1050, 2200/1050 and 2300/1075 (MHz/mV), from community reports and not
  measured on our unit. 1075 mV stays under the overdrive maximum of 1129 mV. Every tier lies inside the reported
  lock band of [M790](facts/hardware.md#m790), so the lock is the expected failure, not a hang or a TDR. The
  control app tells the person, in plain words, that a lock cuts the picture, that the buttons do nothing, and
  that only pulling the power cable recovers the board. The thermal rules, the 87 C and 90 C limits, the fan
  guard and the 300 W PSU limit are the same at every tier. A tier belongs to one board: a start on another board
  deletes it. A start after a stop above the floor without a clean stop also deletes it, because the lock looks
  exactly like that stop. A point that the SMU refuses goes for the rest of that start and does not count as an SMU
  error. Every other device gets "not supported" and no tier.
- SMU messages: the native KMD sends only `GetSmuVersion` (parameter 0),
  `GetGfxFrequency` (0), `GetGfxVid` (0), `RequestGfxclk` and `ForceGfxVid` through
  its serialized owner, with the argument ranges Linux uses. The setters follow the
  Cyan Skillfish clock policy and the clock/voltage limits above. Linux
  `cyan_skillfish_ppt.c` maps the version query and setters. AMD `smu_v11_8_ppsmc.h`
  names the two telemetry getters, checked on unit A in [M22 and M441](facts.md).
  Additional messages require named upstream semantics and a recorded experiment.
  Header presence alone does not authorize use. There is no raw user SMU interface.
  The private call graph enforces this operation set and `bc250_clock_message_allowed`
  carries the allowlist. The transport itself has ownership and timeout checks.
  From 0.7.215 a second list, `bc250_smu_metrics_message_allowed`, admits the three messages
  of the metrics table that amdgpu sends on unit A (E03, [M90](facts/linux.md#m90)):
  `SetDriverTableDramAddrHigh` (0x4) and `Low` (0x5) with the address of the driver's own
  page only, and `TransferTableSmu2Dram` (0x6) with table 6 only. `EnableSmuMetrics` 0
  sends none of them (`design/dpm.md`, "Power reading").
  The three registers of that transport are the firmware's own queue 0. A third-party
  static read of the firmware puts queue 0's command, argument and response mailboxes at
  the byte offsets `regcalc` computes for `C2PMSG_66`, `C2PMSG_82` and `C2PMSG_90`, in the
  same three roles. All five of our messages have a handler there
  ([M791](facts/hardware.md#m791)).
- Phoenix DCN 3.1.4 display-clock SMU messages (lab builds only): on Phoenix (MP1 13.0.4/13.0.5),
  the display-clock VBIOSSMC mailbox uses `MP1_SMN_C2PMSG_67` (message), `C2PMSG_83` (parameter
  and reply) and `C2PMSG_91` (status), serialized under the per-adapter `PASSIVE_LEVEL` `SmuLock`.
  `Bc250PhxDcn314SmuMsgAllowed` admits only the seven Linux `dcn314_smu.c` display-clock opcodes
  below and refuses every other opcode before any register access:

  | Message | Opcode | Semantics |
  |---|---|---|
  | `SetDispclkFreq` | `0x04` | set DISPCLK target in MHz (ceiling from kHz) |
  | `SetDppclkFreq` | `0x06` | set global DPPCLK target in MHz (100 MHz minimum floor, raise `DPPCLK0_DTO_PARAM` before lowering global DPPCLK while Pipe 0 eDP is active) |
  | `SetHardMinDcfclkByFreq` | `0x07` | set minimum DCFCLK target in MHz |
  | `SetDisplayIdleOptimizations` | `0x12` | set display idle optimization bitmask |
  | `GetDprefclkFreq` | `0x13` | read DPREFCLK in MHz |
  | `AllowZstatesEntry` | `0x15` | allow or disallow Z-states (parameter `0` disallows Z-state entry) |
  | `SetDtbClk` | `0x17` | enable or disable DTBCLK (`1` or `0`) |

  Opcodes `0x09` and `0x16` are not on this allowlist and are refused.
- The case fan: the board turns it, our driver reads it. A Nuvoton NCT6686D hardware monitor holds the fan
  curve, and the BIOS "Fan Setting" option selects which curve it uses. That option stays as it is
  (2026-10-05). The chip sits on the I/O window `0x0A20-0x0A2F` and publishes five tachometer channels, five
  duty outputs and three temperature channels, one of which reads the APU die over SB-TSI independently of
  the SMU ([M796](facts/hardware.md#m796)). KMD 0.7.213.1 reads it. The reader writes only the chip's address
  latch, and no driver code touches the Super I/O configuration ports `0x2E`/`0x2F`,
  which the DSDT drives under an ACPI mutex a kernel driver cannot take. `EnableHwmon` is 1 from 0.7.213, so
  the reader runs by default. `EnableHwmon` 0 takes every port access away again. The window has no arbiter,
  so a measured session needs the preflight check of
  [`design/fan.md`](archive/design/fan.md). `HwmonBasePort` admits exactly three values: `0x0A20` (the default, also
  selected by 0), `0x0A00` and `0x0A10`, the three windows the DSDT declares on this board. Every other value
  is refused before a port is touched, because this reader writes three latch bytes to read one register, and
  a mistyped base such as `0x0CF8` (the PCI configuration address port) or `0x0CD6` (the FCH power-management
  index pair `0x0CD6`/`0x0CD7`, which the stock DSDT declares) would take those writes.
- The case fan control (Part B of [`design/fan.md`](archive/design/fan.md), 2026-10-06). The driver takes fan
  index 1 from the BIOS curve while it runs and gives it back to the chip's automatic mode on every exit path.
  The BIOS "Fan Setting" stays unchanged. The driver writes three EC registers and no other: the configuration
  request `0x0A01`, bit 1 of the mode mask `0x0A00` and the duty target `0x0A29`, inside the handshake that
  [M803](facts/hardware.md#m803) measured. The give-back writes the recorded duty target (the M803 rest value
  128 when no board record exists) and clears bit 1 only. The duty stays at 20 to 100 %. A guard temperature (the hotter of Tctl and
  the EC's SB-TSI channel) at or above 87 C forces 100 % until it stays at or below 82 C for 10 s. A doubtful
  input also forces 100 %. A sustained heavy load also forces 100 %, before the curve gets there (the load
  feed-forward of [`design/fan.md`](archive/design/fan.md), which reads the governor's busy share, the GFX clock and the SMU
  socket power). `EnableFanControl` 1 is the default and 0 is the bisect switch. `FanLoadBoost` 1 is the
  default of the feed-forward and 0 leaves the duty to the curve alone. The quiet profile never gets the
  feed-forward.
- CPU clock, undervolt and cores (KMD 0.7.213.1, `driver/shim/include/bc250_cpu.h`, ADR 0020). These messages go to
  the firmware's **queue 3** (`C2PMSG_72`, `C2PMSG_98`, `C2PMSG_96`, the byte offsets `regcalc` computes,
  derived from the queue 0 constants and asserted at compile time), through the same owner lock as the GPU clock.
  The KMD stays the single SMU owner. Every range below is REPORTED by two community projects and measured by
  nobody on this part, so the driver sends no setter until this start's read stage has answered once:

  | Message | Queue | Direction | Admitted argument |
  |---|---|---|---|
  | `0x8F` SetMaxBoostMHz | 3 | write | 2800 to 4100 MHz (`BC250_CPU_MIN_MHZ`, `BC250_CPU_OC_MAX_MHZ`). The settings gate stops at 3500 MHz (`_MAX_MHZ`), at 4000 MHz in the lab build (`_MAX_MHZ_LAB`), and at the CPU limit of an overclock tier |
  | `0x50` SetCurveScale | 3 | write | 0, or a negative 16-bit value of at most 40 steps (`BC250_CPU_OC_UV_MAX_STEPS`). The settings gate stops at 16 steps (`BC250_CPU_UV_MAX_STEPS`) without an overclock tier. A positive scale raises the voltage and is refused here, not in the firmware |
  | `0x8B` SetTemperatureCapC | 3 | write | 85 to 100 C (`BC250_CPU_TEMP_MIN_C`, `_MAX_C`, and 100 is the firmware default) |
  | `0x36` `0x37` `0x3B` `0x40` `0x42` `0x43` | 3 | read | the voltages, a P-state clock (0 to 7) and the cap in force. It also reads a SoC DPM clock (0 to 19) and a core clock (0 to 7) |
  | `0x98` StoreFF | 3 | write | one argument only: SMN `0x0115A870` (`BC250_CPU_SMN_CORE_ENABLE_MASK`). The firmware stores `0xFF` there, and 8 cores run after the next warm restart (M961). No other address is admitted, and argument 0 never |
  | `0x0C` `0x3D` | 0 | read | a core's P-state (core 0 to 7) and the enabled feature bits |

  The two lists refuse each other's numbers, because queue 3's `0x37` and `0x3B` are queue 0's `GetGfxFrequency`
  and `ForceGfxVid`: the allowlist takes the queue as well as the message (`bc250_cpu_message_allowed`,
  host-tested in `driver/shim/test/cpu_test.c` and against the native owner in `smu_native_test.c`).
- CPU voltage: **1300 mV is a hard refusal line** (`BC250_CPU_REFUSE_MV`). A community board died permanently when
  its CPU clock was raised with the voltage left to scale freely. The reported ceiling of that part is 1.325 V.
  The driver lowers before it raises, reads `0x36` back after every change, and undoes the change at once above
  1300 mV. A readback outside 700 to 1600 mV is not a voltage we understand, and the driver treats it as a failed
  read and not as a safe value. There is no absolute CPU VID write on the allowlist and there will not be one.
- CPU clock above 3500 MHz (an overclock tier, or the lab build up to 4000 MHz). A higher limit lets the firmware
  pick a higher voltage, and the community reports a board that stopped working after 4000 MHz at about 1275 mV.
  The settings gate (`bc250_cpu_settings_check_ex`) therefore takes a limit above 3500 MHz only together with an
  undervolt of at least this depth:

  | CPU limit | 3600 | 3700 | 3800 | 3900 | 4000 | 4100 |
  |---|---|---|---|---|---|---|
  | least undervolt (steps) | 8 | 16 | 20 | 24 | 36 | 40 |

  The table is a proposal from community presets (third-party, not measured here). The 1300 mV refusal line and
  the readback after every change stay in force: the undervolt makes a refusal less probable, it does not replace
  it. The firmware's answer to 4100 MHz is not measured on our unit. A lab build without a tier keeps the old
  rule (4 steps or more above 3500 MHz).
- CPU gates: no CPU setter while the GPU is 50 % busy or more (`BC250_CPU_GPU_BUSY_PERMILLE`), no setter at 87 C or
  more (the GPU rule, read before **every** message and not once per sequence), one setter per 100 ms
  (`BC250_CPU_MESSAGE_GAP_MS`) with the owner lock released between them, and one CPU sequence at a time. A getter
  changes nothing: it waits `BC250_CPU_GETTER_GAP_MS` (10 ms) and the temperature does not refuse it, so a whole
  read stage of 19 messages takes a fifth of a second and not 1.9 s. The hot gate has one exception on the write
  side as well, the same one the GPU clock path carries: a step that lowers the dissipation, and the way back from
  a trial, go out at any temperature, because nothing else would take a trial out of the chip. A change runs as a
  trial: the kernel owns the deadline and reverts by itself, and nothing reaches the registry before a Keep. A
  revert the firmware refuses is owed, not forgotten: the driver repeats it every second
  (`BC250_CPU_REVERT_RETRY_MS`) and reports it as `BC250_CPU_FLAG_REVERT_OWED`. A core-mask change needs a Windows
  restart and carries the two-mark boot guard, so a mask the machine does not survive costs the mask.
- CPU baseline (KMD 0.7.216.24): a revert, a reset and the release of the joint arm's cap send the clock limit
  that the read stage of the start recorded. That limit is the highest clock the firmware answered itself, over the
  P-state table (`0x3B`) and the per-core clocks (`0x43`), each in the band 2800 to 4000 MHz, clamped to the release
  bound of 3500 MHz. On unit A the table gives 3200 MHz and the cores give 3500 MHz under load. Up to
  0.7.216.14 the table alone set the limit, and every restore capped the boost at 3200 MHz until a restart. The driver
  records the baseline only while it has sent nothing in the start. A later read stage of the same start can raise it
  and cannot lower it.
- Boot baseline (BD-295): the first start of a boot keeps its baseline in a volatile record, and every later start of
  that boot uses the record. A chip that still holds the settings of an earlier start gets the boot baseline back
  before anything else is sent. `docs/design/tuner.md` describes the record and the leftover mark.
- The boost probe (KMD 0.7.216.24, BD-094): `0x43` answers the clock of the moment, so an idle start reads 900 to
  1400 MHz, the band refuses those answers, and the baseline falls back to the table's 3200 MHz, which is under the
  boost. The allowlist above holds no message that answers the boost ceiling itself, so the full read stage makes
  the firmware answer it: it keeps one core busy for `BC250_CPU_BOOST_PROBE_MS` (25 ms) and reads the per-core
  clocks again, at most `BC250_CPU_BOOST_PROBE_ROUNDS` (2) times, and it stops at the first answer inside the band.
  The probe sends the getter `0x43` and no other message, it runs only while the driver has applied nothing, and it
  costs one core of six about a fifth of a second at worst, once per start. It does not run at or above 87 C
  (`BC250_CLOCK_HOT_MC`): the probe makes heat, and the only thing it buys is the clock control, which the start
  can refuse. The read stage of a later `readback` probes again when the part is cool.
- The clock limit is refused while the boost ceiling of the start is unknown (`BC250_CPU_ERROR_NO_CEILING`,
  `BC250_CPU_FLAG_BOOST_KNOWN`): the driver takes no control it could give back only as the P-state table's top.
  The undervolt and the temperature cap are not affected, the joint power arm takes no cap in that state, and a
  restart is the way out. A restore always goes out, because nothing else takes a change out of the chip. The
  stored settings of such a start go in without their clock limit, and keep their undervolt and their cap: one
  refused control must not cost the other two.
- Clock stretching: an unstable CPU undervolt appears first as the effective core clock (`0x43`) falling about
  200 MHz or more under the clock asked for (`BC250_CPU_STRETCH_MHZ`), before it appears as a hang. It counts only
  over a sample the caller marks as loaded, because an idle core sits under its limit for no bad reason. That is a
  failure sign of the guided search and not a measurement of this part yet.
- Design options that were examined and rejected, with the reason for each:
  [`design/rejected-options.md`](design/rejected-options.md). Read it before you propose
  an SMU message, an SMN path or a CU mask that is not in the list above.
- No writes to SPI flash, CMOS or UEFI variables from our code.

## Dev setup

- Dev PC: Windows 11, this repo on `<BC250_ROOT>\bc250-win` (`BC250_ROOT` is the workspace root, by default the parent directory of this repository).
- Target access: keyboard + monitor on the BC-250. Optional Wi-Fi through an ASUS USB-AC58 dongle (see `tools/diagusb`). Kernel debugging transport for Windows (KDNET over the onboard NIC, or USB3 debug): TBD in M2.
