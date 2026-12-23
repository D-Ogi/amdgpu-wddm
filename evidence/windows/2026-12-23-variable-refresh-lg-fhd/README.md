# Variable refresh and HDMI sound with an LG FHD monitor on unit A under Windows (2026-12-23)

Unit A, Windows 11 26200, Secure Boot and custom kernel signers on. The monitor is an LG FHD. The FreeSync block of
its EDID gives 48 to 100 Hz. It is on the DisplayPort output through a passive adapter, so the link is HDMI. The mode
is 1920x1080 at 100 Hz: 228.8 MHz, 2080 pixels for a line, 1100 lines for a frame.

`scripts/vrrtest.cpp` is a full-screen D3D11 program with a flip-model swap chain. It presents at a frame rate that it
sets itself, and a second thread writes down the time of each vertical blank (`IDXGIOutput::WaitForVBlank`). The first
half second of a step does not count. All runs used one build of the program, with SHA-256
`A55F45AE7DC2537A88DC69FB72E317A4E1FAA70DA4DF22D10FE7DB1A041475FD`. The other scripts ran over SSH with
`python tools/win/target.py ps <script>`.

The game is Rise of the Tomb Raider with D3D12 at 1920x1080. `game/` has thirteen traces of `Microsoft-Windows-DxgKrnl`,
each of about 12 s: ten with the driver `251C2626`, and three with the release `60D66315` as a control.

## Kernel drivers

| Image (SHA-256) | Driver |
|---|---|
| `60D66315BD201D548B8E614A6904DC34A969AB9609F431CFEC93363081A42BC3` | release `0.7.216.122-tester.39v10`, as installed. It does not arm variable refresh |
| `251C262685139A6812BB95F1E76B99AFFF31B287A8BF6A77B85AC30C8112BB14` | `main` at `8da326473` plus the change that this folder came with, lab flavour |
| `A7CA11389C10FC792C1AA072D1EDB88767DE46CFFDF6BC71E5E18FBBACB7B7BD` | the same source with one other line in `driver/kmd/vrr_policy.h`: `Bc250VrrFlipFrameTime` returns the `Duration` of Windows for each flip. This is the rule of the DDI reference. Lab flavour |
| `08C0139ACEF3AA9A8F051A7019D429710DA089FC166DC477651A3E52A80DF311` | the source of `251C2626`, release flavour |
| `2CBBFA2BEC92AD9DDE4608774AABF633BB106D4BF69043FC56ECC66E29D4D773` | an earlier build of the change, release flavour, with the same `connector_link.c` and `dpaudio.c` |
| `2B801153E614504337F036EE1ADE2B2307DD0EC69586F136DFF946A7588ADF09` | `main` at `8da326473`, lab flavour, before the change |

The images other than the release are test images with a signature for this unit.

## Runs with variable refresh

`tearing` is the flag `DXGI_PRESENT_ALLOW_TEARING`. In `r8` and `r9`, the Windows setting "Variable refresh rate" was on
for the user (`VRROptimizeEnable=1`). In the other runs it had no value. `r3` to `r7` are in one start of the driver, and
so are `r8` and `r9`.

| Run | UTC | Driver | Program | Steps |
|---|---|---|---|---|
| `r1` | 05:20:34 | `60D66315` | borderless, tearing, sync interval 0 | 6 of 6 s |
| `r2` | 05:22:24 | `A7CA1138` | borderless, tearing, sync interval 0 | 6 of 6 s |
| `r3` | 05:24:16 | `251C2626` | borderless, tearing, sync interval 0 | 6 of 6 s |
| `r4` | 05:25:40 | `251C2626` | borderless, no tearing, sync interval 0 | 2 of 5 s |
| `r5` | 05:26:20 | `251C2626` | borderless, no tearing, sync interval 1 | 2 of 5 s |
| `r6` | 05:26:56 | `251C2626` | exclusive full screen, sync interval 0 | 2 of 5 s |
| `r7` | 05:27:46 | `251C2626` | exclusive full screen, sync interval 1 | 2 of 5 s |
| `r8` | 05:38:41 | `251C2626` | as `r4`, with the Windows setting on | 2 of 5 s |
| `r9` | 05:39:16 | `251C2626` | as `r3`, with the Windows setting on | 2 of 5 s |

## Files

| File | Script | Content |
|---|---|---|
| `runs/rN.txt` | `scripts/vrr-run.ps1` | the output of the program: one line for each step |
| `runs/rN.csv` | `scripts/vrrtest.cpp` | the raw times of all vertical blanks and presents, in ms |
| `runs/rN.counters.txt` | `scripts/vrr-counters.ps1` | the counters of the kernel driver after the run |
| `runs/rN.before.txt` | `scripts/vrr-counters.ps1` | the same counters before the first run of a driver start |
| `runs/r3.verifier.txt` | `scripts/verifier-ro.ps1` | the state of Driver Verifier. The GPU driver was not under verification |
| `game/menu-N.csv` | `scripts/game-etw-task.ps1`, `scripts/game-etw.py` | five traces in the main menu of the game, 06:19:42 to 06:22:34 UTC: the times of all vertical blanks and flips, in ms |
| `game/benchmark-N.csv` | the same scripts | four traces during the benchmark of the game, 06:42:58 to 06:45:09 UTC |
| `game/closing.csv` | the same scripts | the fifth trace of the same run, 06:45:37 to 06:45:49 UTC, after the benchmark. The process of the game ended at 06:45:42 |
| `game/release-benchmark-N.csv` | the same scripts | two traces during the benchmark with the release `60D66315`, 10:18:24 to 10:19:16 UTC |
| `game/release-results.csv` | the same scripts | the third trace of that run, 10:19:43 to 10:19:55 UTC. The benchmark was at its end, and its results were on the screen |
| `game/menu.times.txt`, `game/benchmark.times.txt`, `game/release.times.txt` | `scripts/game-etw-task.ps1` | the start and the end of each trace. Trace 5 of the second file is `closing`, and trace 3 of the third file is `release-results` |
| `game/menu.counters.txt` | `scripts/vrr-counters.ps1` | the counters of the kernel driver at 06:18:47 UTC, with the game in its main menu |
| `game/benchmark.counters.txt` | `scripts/vrr-counters.ps1` | the same counters at 06:46:09 UTC, after the benchmark |
| `sound/s1` to `s5` | `scripts/sound-starts.ps1` | restarts of the driver alone, one line for each start |
| `modes/no-target-mode.txt` | `bc250kmd_cli log` | the lines about the display from the log of one start with `2B801153`, 01:41 UTC |
| none | `scripts/vrr-setting.ps1` | sets the Windows setting and puts it back |
| none | `scripts/from-csv.py` | counts the vertical blanks again from a CSV file in `runs/` |

`sound-starts.ps1` is without one line here. The line refused a start of the script on the development PC.

In `game/`, a flip is an event `MMIOFlipMultiPlaneOverlay3` and a blank is an event `VSyncDPCMultiPlane`. The columns
`input` and `output` are the fields `InputFlags` and `OutputFlags` of the event, and they are 0 in each line. The counters
of the kernel driver have the kind of the flips. `python scripts/game-etw.py game/menu-1.csv` counts the numbers of
result 7 again.

## Results

1. **With the change, the monitor follows the frame rate of the program (`r3`).** The table has the vertical blanks for
   each second. The mode has 100 of them.

   | Frames for each second | `r1` release | `r2` rule of the DDI | `r3` this change |
   |---|---|---|---|
   | 50 | 100.00 | 100.00 | 50.00 |
   | 60 | 100.00 | 100.00 | 60.00 |
   | 72 | 100.00 | 100.00 | 72.00 |
   | 85 | 100.00 | 100.00 | 85.00 |
   | 97 | 100.00 | 100.00 | 97.00 |
   | 70 on average, with a new time for each frame (55 to 95) | 100.00 | 100.00 | 70.00 |

   In `r3`, there is one vertical blank for one frame: 0.996 to 1.000. In `r2`, variable refresh was armed too
   (`VRR armed 1 lines 1100-2291`), but no flip opened the range.
2. **Exclusive full screen follows too, and a flip that waits for the vertical blank keeps 100 Hz.**

   | Run | At 60 frames/s | At 85 frames/s | Immediate flips |
   |---|---|---|---|
   | `r4` no tearing, sync interval 0 | 100.00 | 100.00 | 0 |
   | `r5` sync interval 1 | 100.00 | 100.00 | 0 |
   | `r6` exclusive full screen, sync interval 0 | 60.00 | 85.00 | 722 |
   | `r7` exclusive full screen, sync interval 1 | 100.00 | 100.00 | 0 |
   | `r8` as `r4`, setting on | 100.00 | 100.00 | 0 |
   | `r9` as `r3`, setting on | 60.00 | 85.00 | 722 |

3. **Windows gave no flip of the test program a frame time.** The counters of `r2`, `r7` and `r9` have all flips of the three driver starts:
   2785, 6401 and 1801. All of them came with `Duration` 0 (`fixed 0`, and `none given` equal to `variable`). None had
   the flag `FlipImmediateNoTearing`. Of the 725 frames in each of `r6` and `r9`, 722 were immediate flips. In `r3`,
   2601 of 2604 were.
4. **The Windows setting does not change the flips.** `r8` has no immediate flip, as `r4`.
5. **After a restart of the driver alone, the release sometimes has no sound on the HDMI monitor.**

   | File | Driver | Starts | Starts without sound | Starts with a measured clock of 228 800 000 Hz |
   |---|---|---|---|---|
   | `s1` | `60D66315` | 9 | 2 (starts 2 and 4) | 2 (starts 2 and 4) |
   | `s2` | `60D66315` | 11 | 2 (starts 8 and 10) | 2 (starts 8 and 10) |
   | `s3` | `2CBBFA2B` | 9 | 0 | 0 |
   | `s4` | `2CBBFA2B` | 14 | 0 | 5 (starts 2, 9, 10, 13 and 14) |
   | `s5` | `08C0139A` | 13 | 0 | 2 (starts 4 and 12) |

   The four silent starts are the ones where the measured clock is equal to the clock of the EDID mode. There the
   release keeps the picture and makes no mode set (`mode set none`). With the change, these starts have a mode set
   and sound.
6. **A minimum rate in the target mode gives the monitor no mode (`modes/no-target-mode.txt`).** `2B801153` wrote
   `MinimumVSyncFreq` and used the VidPN interface V2. The four calls of `DxgkDdiEnumVidPnCofuncModality` end with
   `0xC01E030A`. The images of the change do not write this field. In `r3`, the monitor has its mode
   (`attempts 1 completed 1 refused 0`).
7. **The monitor follows a game too.** The table has the flips of each trace. The range of the monitor is 10.0 to 20.8 ms.
   The last two columns count the flip intervals in this range. "One blank" is exactly one vertical blank between the
   two flips. "Same length" is a blank interval that is equal to the flip interval within 1 ms.

   | Trace | Flips/s | Blanks/s | Intervals in the range | Longer | Shorter | One blank | Same length |
   |---|---|---|---|---|---|---|---|
   | `menu-1` | 89.71 | 89.71 | 1096 of 1097 | 1 | 0 | 1096 | 1095 |
   | `menu-2` | 88.91 | 88.91 | 1087 of 1089 | 1 | 1 | 1087 | 1083 |
   | `menu-3` | 88.83 | 88.75 | 1088 of 1088 | 0 | 0 | 1088 | 1088 |
   | `menu-4` | 88.99 | 88.91 | 1091 of 1091 | 0 | 0 | 1091 | 1091 |
   | `menu-5` | 89.10 | 89.10 | 1085 of 1087 | 1 | 1 | 1085 | 1083 |
   | `benchmark-1` | 51.68 | 58.18 | 515 of 636 | 121 | 0 | 505 | 475 |
   | `benchmark-2` | 57.94 | 61.12 | 665 of 711 | 46 | 0 | 662 | 627 |
   | `benchmark-3` | 50.60 | 59.84 | 464 of 630 | 166 | 0 | 455 | 391 |
   | `benchmark-4` | 54.85 | 63.37 | 542 of 676 | 134 | 0 | 532 | 430 |
   | `closing` | 40.35 | 82.08 | 378 of 492 | 81 | 33 | 377 | 374 |

   A flip interval longer than 20.8 ms has more than one blank, because the monitor cannot wait longer. The driver has no
   function for this case, so the benchmark has more blanks than flips.
8. **Windows gave the immediate flips of the game the largest frame time.** All 5457 flips of the menu traces and all 2657
   flips of the benchmark traces have `Duration` 4294967295. In `closing`, the 347 flips of the first 5.0 s have it too.
   Then the process of the game ended, and the 146 flips after it have `Duration` 0. Between the two readings of the
   counters, the driver had 52 665 immediate flips. For none of them the `Duration` was 0 (`none given` stays at 1734),
   and no flip had another value (`fixed 0`). The 1734 flips are from before the first reading.
9. **With the release, the monitor keeps 100 Hz under the same game.** The columns are the ones of result 7.

   | Trace | Flips/s | Blanks/s | Intervals in the range | Longer | Shorter | One blank | Same length |
   |---|---|---|---|---|---|---|---|
   | `release-benchmark-1` | 77.45 | 99.93 | 890 of 937 | 8 | 39 | 628 | 0 |
   | `release-benchmark-2` | 76.03 | 99.89 | 918 of 918 | 0 | 0 | 629 | 0 |
   | `release-results` | 103.55 | 99.90 | 224 of 1248 | 0 | 1024 | 220 | 224 |

   In each of the three traces, the mean blank interval is 10.000 ms, and no interval is shorter than 9.865 or longer than
   10.121 ms. These numbers count all blanks of the files. The table counts only the blanks between the first flip and the
   last one. In `release-results`, the game is faster than 100 frames/s. None of its flip intervals is longer than
   10.54 ms, so the last column counts them at a fixed rate too. By its source (`driver/kmd/wddm.c` and
   `driver/kmd/dcn_caps.h`), the release does not tell Windows that the monitor has variable refresh. All 3106 flips of
   the three traces have `Duration` 0.

## Limits

- The column `followed` of the program accepts a difference of 0.4 ms. At 97 frames/s, a frame has 10.309 ms and the
  fixed time is 10.000 ms, so the column gives 70.5 and 72.3 % also at a fixed rate. Use the vertical blanks instead.
- In exclusive full screen, DXGI calls the frames `composed` (`r6`, `r7`). The counters of the driver have independent
  flips there.
- In `r6` and `r7`, the time limit stopped the program after its last step, because `SetFullscreenState(FALSE)` did not
  return. This page does not examine it.
- In `s1`, `s3` and `s4`, the column `endpoints in Windows` is 0 for each start, because the script looked for the name of
  the monitor. The Microsoft audio driver calls the endpoint `Digital Audio (HDMI)`. For `s2` and `s5`, the script looked
  for this name. There the endpoint is absent in the two silent starts only.
- The files have the times of the vertical blanks. They have no proof about the picture on the monitor.
- The end of the process of the game (`closing`) is from the log of the program that started it. That log is not here,
  because it has names of the unit.
- There is no run of the test program below 48 or above 100 frames/s.
- The runs of the game with the two drivers are from different starts of the computer, and `251C2626` is a lab flavour.
  So this page compares the vertical blanks, and not the frame rates of the game.
