<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# tools/win

Measurement tools that run on the BC-250 under Windows, and the scripts on the development PC that drive them.

| Tool | Purpose |
|---|---|
| `target.py` | One place that knows how to reach the lab target: address choice, ssh options, run a script, push, pull. Everything else that talks to the target goes through it |
| `bc250rd/` | Read-only register reader (kernel driver with an offset allow-list + CLI) for experiment E02. Its register list comes from the Linux reference sweep, so Linux and Windows results compare line by line |
| `bc250mon/` | Monitor and overlay on the BC-250's own screen: sensors, what the remote side is doing, results, log, a STOP brake and basic controls. Loopback HTTP API driven from the PC through SSH |
| `triage/` | Debugger-free first look at a kernel minidump: bugcheck, faulting module and offset, modules on the stack |
| `dxgimodes/` | Read-only probe: the display modes that dxgkrnl (`D3DKMTGetDisplayModeList`) and DXGI (`GetDisplayModeList1`) report for each output and format. No window |
| `kd/` | Kernel debugger (`kd.exe`) as a background server, a non-interactive command sender, and one-shot triage of a kernel dump. The dump triage runs on the lab, because a debugger on the development PC grows its nonpaged pool at hundreds of MB/s |
| `kmtprobe/` | Raw `D3DKMT*` driver of the full WDDM miniport: one allocation at a chosen GPU VA, residency, lock, optional PM4 submission (ADR 0008 stages B and C) |
| `d3d11mt/` | Multithreaded D3D11 client: deferred contexts, concurrent resource creation, integer-exact checksum equal across vendors, module witness (which UMD a routed application loaded) |
| `monfence/` | Positive control for a WDDM 2.0 monitored fence written by the GPU itself (RELEASE_MEM to `FenceValueGPUVirtualAddress`). It covers the CPU value, CPU-wait wake, GPU-wait release, four threads, and its latency against the kernel `SignalSynchronizationObjectFromGpu` path. `run-lab.ps1` adds the IH VM-fault and vidmm coherence readings. `--oversize-ib` with `run-oversize-ib.ps1`: the KMD refuses an IB too long for the gfx ring, for the sending device only, while a second client runs |
| `gpuload/` | Sustained, self-checking Vulkan compute load of configurable length. Batches stay in flight, sized in GPU time, and every batch is checked against a CPU reference. The tool reports a busy share from GPU timestamps and has an exit code contract. The load of the DPM trial's governor check |
| `hangclient/` | The deliberate GPU hang of M15.12: a native D3D12 compute dispatch that never retires. Its own ~300 ms completing dispatch is the positive control, and a WARP smoke mode runs on any machine. With it, a hang-recovery trial can be repeated instead of waited for |
| `tdrclient/` | A controlled TDR without a GPU hang: one `D3DKMT_ESCAPE_TDRDBGCTRL` escape to the BC-250 adapter, an adapter TDR (FORCETDR) or an engine TDR on one node (ENGINETDR). Dry run without `--yes`. It reads `TdrTestMode` and never writes it. The trigger of the TDR recovery trials |
| `redirblt-probe/` | The DWM redirected-blt handshake (dwmapi ordinal 100) and `D3DKMTPresent` variants from a non-runtime client. It includes an ETW decoder for the Present / Blit_Info / token / GDI-surface rows (ADR 0018 Path B) |
| `bd215-collector/` | BD-215: a bounded user-mode debugger that records the first access violation of one x86 process. It writes the native and WoW64 contexts, the selectors, the bytes at the fault and a full dump. It has a host self-test, and a patch and a lab wrapper for the BD-201 scratch client |
| `gdi-cpuwrite/` | What the processor pays to reach a CPU-visible surface. One run covers three memory classes: committed pages, a type-0 surface and a type-2 GDI staging surface. Three kinds of access, bounded, no window. The client of trial 5 of the GDI acceleration lab plan |
| `vkfillcheck/` | Content gate for the Vulkan buffer transfer commands. It runs `vkCmdFillBuffer` (also with `VK_WHOLE_SIZE`), `vkCmdUpdateBuffer` and `vkCmdCopyBuffer` over a matrix of sizes, destination and source offsets and memory placements. It compares byte by byte with guard bytes around every range. Builds an x64 and an x86 program, because the ICD is a pair and an x86 DLL needs a 32-bit process. Loads a private ICD DLL directly, as the D3D11 and D3D12 shells do, because an elevated session ignores `VK_DRIVER_FILES` |
| `vkace/` | The compute queue family of RADV on WDDM node 2, in six steps. The steps are the families, the same words on both families and a graphics-compute-graphics chain on one timeline semaphore. Then the overlap of the two queues, two threads on one timeline, and a negative control with no compute family. Every check compares words with a CPU oracle. Loads a private ICD DLL directly with `--icd` |
| `vkpresent/` | Present gate for the Vulkan WSI route. It presents frames through the registered ICD, each in a colour of its own. One row of every presented image is read back and compared with the colour asked for. The line reports the route asked for, the route taken, the surface usage mask, the longest frame and the ICD file. The route taken is witnessed by the modules the process loaded, and only on the board. It builds an x64 and an x86 program, because the release registers a 32-bit ICD for the WOW64 half. `--negative-control` asks for one colour and expects another, so a dead comparison fails as the failure it is |
| `conformance-clients/` | Native D3D12 conformance client with exact CPU oracles (M15.3, M15.5). Rasterizer ordered views, conservative rasterization with `SV_InnerCoverage`, and indirect `DispatchRays` with and without a count buffer. Offscreen, no window |
| `monitors/` | Development-PC watchers: the audible alarm at a game trial start, the key lines of a trial log, and a directory watcher. They read local files and play one sound. They open no connection to the target |
| `app-route/` | Which UMD an application's Direct3D 10/11 loads on the lab (M14.1). The steps: stage the package, swap the registered router file, write the `AppRouter` policy, read back what every process mapped, and run one bounded client. The application kill switch is `approute.py policy cpu`, which puts every application back on the CPU UMD at its next `OpenAdapter`. It does not move the desktop, which has its own switch |
| `lab-runner/` | One game session on the lab unit. The runtime starts the game, watches it and ends it. The directory also holds the per-game profiles and the interactive keyboard and mouse channel. It holds the full-resolution OCR that lets only text leave the lab. It holds the small session helpers. It carries two session rules. The first is the thermal stop at the levels of `lab-thermal/thermal-levels.json`. The second is no upscaler or dynamic resolution in a measured session |
| `lab-thermal/` | The one definition of the temperature levels of the lab tools, in `thermal-levels.json`. The tools that refuse a start or stop a run on temperature read it. A gate refuses a tool with a level of its own |
| `lab-runner/etw/` | The ETW capture inside a game trial. It is a bounded one-shot SYSTEM task with two windows on the trial's own deadline. It has `-GpuOnly` for frame-rate runs and cleanup in `finally`. The operator runs an independent closure receipt after every capture |
| `etw/` | Present mode and flip evidence per process, from one of those captures. It reports the flip model, the compositor's own DirectFlip answer, and the kernel's per-frame witness that a client packet became an independent flip. It reads the `.etl` through the xperf dumper and deletes the text dump again. It is the acceptance instrument of M15.14 and carries the named verdicts of increments 1 and 2. Its self-test needs no capture (`present-mode` in quick.ps1) |
| `frameloop/` | A native D3D12 client with a calibrated amount of GPU work per frame, for the per-frame idle gap and for multithreaded recording and batched submission. It reports where each frame went on the CPU and on the GPU. The client of the project rule to test multithreading with our own clients first. It found BD-056 |
| `ledger/` | The work ledger of this workspace: which branch, scratch directory or finished tool is still not in main, in a release or in the documentation. The gate refuses a name nobody filed, refuses to reset the debt clock of finished work, and never calls unplaced work abandoned. Its `LEDGER.json` stays in the workspace, outside every repository |
| `cpupower/` | Read-only CPU power probe: the active scheme's processor settings (`powercfg /qh ... SUB_PROCESSOR`) and the processor performance counters over a chosen number of seconds. Writes no setting (facts M786, E53) |
| `cts/` | Vulkan CTS harness over the pinned deqp-vk 1.4.6.2. It has the resumable lab runner with its 170 s bound, the 19078-case sparse list in 147 batches and the ray-tracing lists. It also has the host merge and compare tool, and the fault correlator that reads the kernel driver's log ring beside a batch. The binary, the package and the results stay in the workspace scratch directory |
| `capture-share/` | Capture and shared-surface witness for M15.13. It tests Desktop Duplication and Windows.Graphics.Capture. It also tests shared textures, keyed mutexes and fences across two processes and across D3D11 and D3D12. Each cell has an exact image oracle, a synchronisation gate and a negative control |
| `wsi-dxgi/` | The two headless harnesses behind E56 and the facts M792 to M794. They test what an application-local `dxgi.dll` shadows for the System32 modules a Vulkan WSI loads. They also test whether the DXGI composition present route survives beside DXVK and vkd3d-proton. They run on the development PC, never on the lab |
| `smartplug/` | Mains power for the lab unit over the local network: read the relay, switch it, and read wall current, power and voltage. The out-of-band reset for a hung unit, and the wall-power instrument for a power experiment. Identity and credentials stay outside this repository |
| `lab-emerg/` | The emergency channel to the lab unit when sshd stops answering (BD-051). A signed request reaches an `http.sys` listener on TCP 8722, local subnet only. The action list is closed: status, restart sshd, end a game, run a bounded script, move files, steer the boot stick, reboot. Use it before you ask for help at the lab and before you cycle the mains. The key stays outside this repository |
| `hostwatch/` | The black box and the kill switch of the **development PC**. Both are mandatory beside any kernel debugger here: one pool line every 10 s, and a watcher that kills `kd.exe` when the nonpaged pool runs away. A live `kd` leaked 0.87 GB/s and hung this PC in two minutes. `kd -z` on a 1 GB dump spiked 372 to 628 MB/s |
| `labcam/` | One cropped frame from the USB camera that sees the lab unit's monitor and case. It answers three questions: signal or black screen, a dark or hung machine, and the fire watch after a hot run. The crop is a rule, not a setting. The frames never enter a repository |
| `kmd-deploy/` | The standard kernel-driver promotion for the lab unit, and its automatic rollback. The steps are freeze from two package directories, stage, run in a bounded task, check start health, restore the detector, postflight, accept. It keeps every identity, signature, registration and health gate of the measured 173 promotion, with no version left in the scripts |
| `dev-swap/` | The development file swap. It puts the new shells, engines and ICDs of a rebuild into the active driver package of the lab, with no release set. It writes the D3D11 record of a new engine itself. It keeps the installed bytes on the lab, and its restore proves them by hash |
| `gpu-timeline/` | GPU time split at up to 5 kHz through `bc250rd`: idle, pipeline work, and command processor alone with the reason it waits. The only instrument that sees a command-processor wait while the GPU is busy. Reads only, and every register offset comes from `tools/regcalc` |
| `app-launch/` | The time from the start of the control application and of the single-file setup to their first window on the lab, cold and warm. Also the second-start checks of the control application. One command, 170 s. Also `measure-flash.ps1`: what DWM composes over the start window after logon, frame by frame, next to the poll of the start confirmation. One command, 170 s |
| `topmost-flip/` | BD-187: Task Manager's "Always on top" option on and off, over the desktop and over a D3D12 flip client. The flip counters are read after each step. One command, 170 s |
| `gui-trials/` | The six bounded lab trials of the control application. They cover the window, start and click, prepared state, upgrade and repair, the compute-unit choice, and repair with the network closed. The directory also has the host companion and a static check script. The review oracles stay outside this repository. The control application's README records where they lie |

## Reaching the target

The unit answers on two addresses at once, an Ethernet port and a USB Wi-Fi dongle. `target.py` takes the
first one that accepts TCP on port 22, wired first, and always passes `HostKeyAlias` so that the one pinned
host key covers both. Nothing else in the repository holds an address or an ssh option.

```
python tools/win/target.py info                     which address is in use, and the target's hostname
python tools/win/target.py addr                     just the address (exit code 1 if nothing answers)
python tools/win/target.py wait 600                 block until it answers again after a reboot
python tools/win/target.py boot --os linux --after-now --bound 900
                                                    wait for a boot of Windows or Linux: one line each
                                                    round, then BOOT UP, BOOT WRONG-OS or BOOT TIMEOUT
python tools/win/target.py ps script.ps1 [args]     copy a PowerShell script over and run it
python tools/win/target.py push a.exe b.sys --to C:\BC250\bc250rd
python tools/win/target.py pull C:\BC250\mon\log\2026-09-21.log $env:BC250_ROOT\scratch\
```

Inline PowerShell through Git Bash gets mangled (`$_`, quotes, backslashes): put anything with punctuation in
a `.ps1` file and use `ps`. There is no scp on the target, so `push` and `pull` pipe a tar through ssh.

A restart of the lab is normally back in under 180 s. A longer boot is acceptable up to 600 s, but it is not
normal: it can be a Windows Update, a slow POST or a hang. Thus `boot` marks a boot that goes past
`--slow-after` (180 s) as slow. It logs a `boot-wait SLOW` line and runs the hook command about every
`--slow-every` (120 s) and one time more at the bound. The verdict line then ends with a `[SLOW, ...]` note
that names the frames. The hook is a shell command line from `--slow-hook` or the `BC250_BOOT_SLOW_HOOK` environment variable,
and the last line of its output goes into the log. The workspace sets it to a command that takes one cropped
camera frame of the lab screen, so the log has a record of the screen. A hook that fails gives a note in the
log and does not stop the wait. Kits that wait for a restart use `--bound 600`.

`ps` exits with the exit code of the script, and `run` with the exit code of its command: 0 when the last
statement succeeds, else the last native exit code (1 for a failed cmdlet). The lab's sshd shell ends with 1 for
every failed native call, so both command lines end with `; exit $LASTEXITCODE` (BD-267). A tool that calls
`Target.ssh` with its own `powershell -File` line adds the same end.

### Configuration

The addresses and key paths are **not** in this repository. They come from a JSON file outside it, by default
`<BC250_ROOT>/secrets/client/target.json` (`BC250_TARGET_CONFIG` points elsewhere, and `BC250_ROOT` is the
workspace root, by default the parent directory of this repository). Importing `target.py` never
reads it. Only connecting does, so the tests and anything that just imports the module work without it.

```json
{
  "user": "bc250",
  "addresses": ["<wired address>", "<wi-fi address>"],
  "host_key_alias": "<the name the host key is pinned under in known_hosts>",
  "identity": "bc250diag_ed25519",
  "known_hosts": "known_hosts_win",
  "work_dir": "C:\\BC250",
  "tmp_dir": "C:\\BC250\\tmp"
}
```

`addresses` is tried in order and is the only required field. The rest fall back to the defaults above.
`identity` and `known_hosts` may be relative, in which case they resolve against the configuration file's own
directory. The optional fields are:

- `port` (22).
- `probe_timeout` (3 s for the port-22 probe).
- `address_cache_seconds` (300). A probe result is reused that long from `target-last-address.json` next to the configuration. OpenSSH 9.8+ penalises connections closed before authentication. It locked the operator PC out after ~20 probes a minute. `target.py forget` drops it.
- `connect_timeout` (15 s).
- `connection_attempts` (3, because the Wi-Fi dongle drops out).

`BC250_TARGET_ADDR` forces one address and skips the probe, for a port forward or a target that is up but
still slow to answer.
