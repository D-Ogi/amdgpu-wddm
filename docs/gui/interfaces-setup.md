<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# GUI phase 1: the setup window and the install engine

Plan: GUI-PLAN-v7 (A1, A2, A3, C7, C17, C20, F-INST, G-EVT, G-STAGE, G-OFF, G-VER). This file defines the formats
between the setup window (`tools/win/amdgpu_wddm_setup`) and the install engine (`tools/release/installer`). The
records that the control app reads are in `docs/gui/interfaces.md`: the engine writes the running-release witness
(section 1), the install-action fields of `state.json` (section 2) and the repair entry and recovery shortcut (section
4) exactly as defined there. Every reader treats a missing, damaged or unknown-schema record as "no record".

Rule for both sides: the window shows plain words chosen by ids (`message_id`, check `id`, `reason_id`). The
technical `detail` fields, KMD versions, fences and error codes go only to the log and the support report.

## 1. Invocation

The window starts `powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File
<package>\installer\install.ps1` hidden (CreateNoWindow), from its own elevated process, with:

| Argument | Meaning |
|---|---|
| `-Gui` | no prompt, no self-elevation, no restart. What is missing ends the run with a result that names it |
| `-InvocationId <guid>` | the window's id of this run. Echoed in every event and in the result |
| `-EventsFile <path>` | events, appended (section 2) |
| `-ResultFile <path>` | the terminal result, written once (section 3). A stale file is removed at the start |
| `-Plan` | checks and the decision only. Changes nothing |
| `-AcceptTestSigning`, `-BitLocker HaveKey\|Suspend` | passed by every run the window starts, and accepted from a script. The window asks nobody for them |
| `-StartMenuShortcut\|-NoStartMenuShortcut`, `-DesktopShortcut\|-NoDesktopShortcut` | the two places of the shortcut, one pair each. The window passes the switch of an answer it has. A run with no answer of its own passes neither switch, so the answer the first run saved stands. The continuation after a restart is such a run. |
| `-Wallpaper\|-NoWallpaper` | the Nagi wallpaper box, with the same rule as the shortcut pairs (`InstallFlow.WallpaperArguments`) |
| `-BootLogo\|-NoBootLogo` | the box for the picture on the start screen, with the same rule again (`InstallFlow.BootLogoArguments`). The answer is the driver setting `BootLogo` of the shared driver state, whose default is the absent override. A run with no answer of its own keeps the answer the installed driver carries |
| `-Repair`, `-FirmwareDir <dir>`, `-Verify` | as on the command line |
| `-DeadlineUtc <ISO 8601 UTC>` | stop at the first stop point after this time (section 10) |
| `-HoldWindow` | command line only (the RunOnce continuation, section 4): wait for Enter before the console window closes. Ignored with `-Gui` |
| `-LogonContinuation` | the installer's own RunOnce entry started the run at a logon (section 4). The window passes it on every `--continue` run (`InstallFlow.ContinuationArguments`), and the continuation of a command-line run has it too. An installation then replaces a driver of another program only when it is the one from the start of the installation. A verification gives a failed check one more attempt after 60 s. The report of the failed first attempt is `attempt-<utc>.json` with `final` false, so no reader takes it as the result. When the second attempt also fails, its report is a normal failed report and the phase stays `installed`. The update transaction gets `verify-failed` only when the `start-confirm` run of this boot had ended, else no record (BD-359) |
| `-SeenDriverOwner <64 hex digits>` | the driver that the plan screen showed: `driver_owner` of its `decision` event (`InstallFlow.SeenDriverArguments`). When another program installed its driver after that screen, the check `driver-owner.changed` refuses. On a `--continue` run, this answer replaces the one from the start of the installation, so "Try again" can go on after a refusal. An engine that reports no `driver_owner` gets no argument |

**Nothing is asked of the user**. The plan
screen carries no permission control, and its Install button is never off. Pressing it is
the decision. The boxes it does carry are choices between good outcomes, each with a default that needs no
attention: the optional Windows tuning and the two places of the shortcut. `InstallFlow.PlanOptionIds`
names them, and G-CONSENT refuses every other control. Every run the window starts therefore carries `-AcceptTestSigning`, and `-BitLocker Suspend` when
BitLocker protects the system volume, so an engine of an older repair set asks nothing either. `src\InstallFlow.cs`
holds those rules, the information lines of the plan screen and the ids no string table may carry again. The
render gate G-CONSENT refuses a screen that grows a permission control or a disabled primary action. A restart
happens by itself after a visible 15-second countdown, in the window and on the console. "Restart now" and "Later"
are offered, and neither is required. Every preflight refusal that protects the machine is unchanged.

**The Microsoft Visual C++ runtime is not a step of the driver**.
The driver set does not need the Microsoft Visual C++ 2015-2022 runtime (x64): no file of the package imports it
(BD-389). The llama.cpp extra needs it, and the window never chooses an extra. The engine therefore reports no
runtime check, the plan screen has no runtime line, and no string table carries `check.vcruntime.*` or
`plan.change.vcruntime`. The component manifest states the need (`"requires": ["vcruntime-x64"]` at llama.cpp).
The prerequisite table of `installer\components.ps1` is the one place that knows the runtime. A run that chooses
llama.cpp reads the file versions of `vcruntime140.dll`, `vcruntime140_1.dll` and `msvcp140.dll` in `System32` in
the extras stage (`Get-VcRuntimeState` in `installer\common.ps1`, minimum 14.44). When the PC needs the runtime and
the package does not carry `payload\redist\vc_redist.x64.exe`, or carries a changed copy, llama.cpp is refused, and
the line names the file. The components stage installs the runtime after the files of the driver and before the
files of llama.cpp (`Install-VcRuntime`). It checks the SHA-256 and a Valid Authenticode signature by Microsoft
Corporation again first. Exit 0 and 1638 are a success, and 3010 and 1641 are a success whose restart this install
makes anyway. Code 1638 with a file still missing starts one repair run. A failure skips llama.cpp with a warning, and
the driver installation completes. A dry run prints the step and runs nothing.

**Which Windows the driver is made for.** The policy is n-2: Windows 11 23H2 (22631),
24H2 (26100), 25H2 (26200) and the general builds after them. `Get-WindowsSupportFindings` in
`installer\common.ps1` holds it, and `Get-WindowsSupportState` reads the running PC for it. Windows 10 and older
(below build 22000) and a 32-bit Windows are refused, as before (`windows.too-old`, `windows.not-x64`). A Windows
11 below 22631 is one line that names the supported versions and advises an update
(`windows.below-supported`), and the installation continues. An
Insider build adds `windows.insider`. The channel comes from
`HKLM\SOFTWARE\Microsoft\WindowsSelfHost\Applicability`. A PC in the Insider programme gets that line on a build
outside the three tested ones. Any build at or above 27000 gets it as well. A PC enrolled on one of the three
tested builds, as Release Preview can be, runs the version this driver is tested on and reads no such line. Both lines are `warn`: information on the plan
screen, no question and no checkbox. A refused Windows gets its refusal alone. An LTSC edition gets no line of its
own. It changes the servicing and the inbox apps of Windows, and this driver uses neither. The line `windows.ok`
names the edition. The release tests run on other editions of the same builds.

**Smart App Control.** While Smart App Control is on, Windows blocks the test-signed setup exe before its window
opens, about 30 to 60 seconds after the start, with only "Okay" and "Get apps from the Store". Windows also refuses
our user-mode driver DLLs (`bc250d3d.dll`, `bc250d3d_zink.dll`) in every process, DWM included (Code Integrity
events 3033 and 3077). Both are measured on 26100 (2026-10-20). `powershell.exe` is allowed, so `install.cmd
-Console` reaches the preflight (BD-192 is the class: a refusal that the installer could read first).
`Read-SmartAppControlState` in `installer\common.ps1` reads `VerifiedAndReputablePolicyState` under
`HKLM\SYSTEM\CurrentControlSet\Control\CI\Policy`: 0 off, 1 on, 2 evaluation. Microsoft documents no API for the
value, so a Windows without it has no Smart App Control and reads as off. CiTool prints the state as translated text,
and the installer never reads it (GitHub #35). The check ids: `smartappcontrol.on` and `smartappcontrol.evaluation`
are `ok` since 2026-11-04: the installer turns Smart App Control off by itself, and the plan screen
states it as information with no box to tick and no other question, in the line `plan.change.smartappcontrol`:
"Smart App Control will be turned off. Windows can turn it back on only by a reset of the system." Install is the
consent. The run does it before its first program of ours (`Invoke-SmartAppControlOff` in `install.ps1`, before
phase 1, the state worker `amdgpu-state-installer.exe` and the INF staging. `uninstall.ps1` does the same before its
state worker): it writes `VerifiedAndReputablePolicyState` = 0 (DWORD), runs `CiTool.exe --refresh --json` and reads
the value back (`Disable-SmartAppControl` in `common.ps1`), and logs all three. Measured on 26300 and 26100: the
refresh gives `OperationResult` 0 and the value stays 0. When the write fails, CiTool fails (an exit or an
`OperationResult` other than 0) or the value does not read back 0, the run stops before any program of the driver
with `result.preflight-refused` and the check id `smartappcontrol.not-off`, and the detail names the steps by hand
and the INSTALL.md section. `smartappcontrol.unknown` (a read that failed, or a value other than 0, 1 or 2) is
`warn` and changes nothing. `smartappcontrol.off` is `ok`. The window shows a help card for `smartappcontrol.not-off`
and `smartappcontrol.unknown` (`src/HelpCards.cs`): the steps, the three pictures of Windows Security that the exe
embeds (the page, the question "Are you sure?" and the page with Off selected), and a button that opens Windows
Security on its Smart App Control page (`windowsdefender://smartapp`). The button opens a page and changes nothing.
`smartappcontrol.not-off` is not in `ResultView.RetryCannotFix`, because the user turns it off while the window
stays open, so Try again stays the default. A dry run takes `AMDGPU_WDDM_TEST_SAC` (`on`, `evaluation`, `off`,
`missing`, `change-not-held` or a number) in place of the registry value, for the host tests: with it, the turn-off
uses stand-ins that hold, and `change-not-held` reads on and then reads the value back as 1.

**Where to find the application afterwards**. The plan screen has a card with two boxes, the Start menu and the desktop,
both on. Neither holds the Install button back. A box opens on the answer the decision event reports
(`start_menu_shortcut`, `desktop_shortcut`). Both are on where the engine reports neither. A run with no answer
passes neither switch. The window states each answer it has on the command line
(`InstallFlow.ShortcutArguments`), the engine writes the shortcuts of that plan and removes a shortcut an earlier
install wrote in a place this one leaves out, and the uninstall removes every one of them. `interfaces.md` section
4 lists the three shortcuts. The render gate G-SHORTCUT refuses an install plan screen without the two boxes, a box
that is off when the screen opens and a box that is not a system option control.

The same card has a third box, "Set the Nagi wallpaper", on when the screen opens and opened on
the `wallpaper` answer of the decision event. It is an option, not a question. The engine only records the answer
(`interfaces.md` section 4), and G-SHORTCUT checks this box the same way as the two others.

**The window may carry the package inside itself.** A release ships `amdgpu-wddm-setup-<version>.exe`: the same
window with the package appended after the end of its program image (`src\Payload.cs`,
`tools\release\make-setup-exe.ps1`). Started with no `files\` folder beside it, it unpacks the release to
`%ProgramData%\amdgpu-wddm\setup\<version>\` - administrators and SYSTEM only, not inherited - checks every file
against the embedded list before anything uses it, and runs the install from there, including the continuation
after each restart. Its parent, the shared `%ProgramData%\amdgpu-wddm`, keeps the access rules it inherits (a
strict list on it refused every uninstall of 0.7.216.100-tester.28, BD-129) and is checked as a location instead: a
regular folder, no link, and an owner of SYSTEM, Administrators, TrustedInstaller or the account running setup.
Anything else ends the run with a message, because the owner of that folder could put another folder where the
checked files stand. One unpacking runs at a time (a `Global\` mutex): a second copy of the same file says setup is
already running, instead of resetting the folder the first one installs from. The folder goes when the run ends,
also after a failure, and stays only while a restart is pending. The window that ends the install removes it by
version name, because the phase after a restart runs from the continuation closure and carries no payload of its
own. `uninstall.ps1` removes what an interrupted run left there. With a `files\` folder beside it, or with
`--package <dir>`, the exe uses that folder and behaves exactly as the `setup.exe` of the unpacked zip.

`prepare-offline.ps1 -Destination <dir> [-FirmwareDir <dir>]` takes the same `-Gui`, `-InvocationId`, `-EventsFile`,
`-ResultFile` and `-DeadlineUtc`. The command-line installer (`install.cmd` without `-Gui`) keeps its behaviour, except that its
restart is now a planned one that starts by itself after the same visible countdown and then calls
`ExitWindowsEx(EWX_REBOOT)` with a planned reason, never `Restart-Computer -Force` (C17). `uninstall.cmd` does the
same, and asks nothing either: `Read-Confirmation` is gone from the engine, so no script of the installer can ask
for a typed answer, and `test-engine-units.ps1` holds that.

Cancel: the window creates `<EventsFile>.cancel`. The engine looks for it only at a safe point (`cancel` events say
when one is open) and then ends with outcome `cancelled`. One mutating engine runs at a time: a real run holds
`%ProgramData%\amdgpu-wddm\installer\engine.lock` (exclusive handle, released by Windows when the process ends). A
second one ends with `refused` / `result.busy`. Dry runs and plans take no lock.

A `-Gui` run that would change the system and cannot place itself in its own job object (section 10) ends with
`refused` / `result.preflight-error` before any change. The detail names why ("the engine cannot contain its child
processes"). A plan, a dry run and a `verify` still run without the job and record `children.closure` = `unknown`.

## 2. Events

One JSON object per line, UTF-8 without BOM, appended. The reader takes complete lines only. Common fields:
`schema` = `"amdgpu-wddm.engine-event/1"`, `invocation`, `seq` (1, 2, 3 ... per run), `utc`, `type`.

| `type` | Fields | When |
|---|---|---|
| `start` | `mode` (`plan`, `dry-run`, `run`, `verify`, `prepare-offline`), `gui`, `dry_run`, `package`, `contract`, `phase`, `deadline_utc`, `job` (`kill-on-close`, or `none: <reason>`) | first |
| `stage` | `id`, `text` | a stage starts: `preflight`, `test-signing`, `install`, `firmware`, `files`, `driver`, `settings`, `finish`, `verify`. prepare-offline: `prepare-check`, `firmware`, `components`, `copy`, `finish`. Two more come from a package that carries `installer/components.json`. `extras` asks the questions, after the preflight and before any change. `components` installs the chosen extras, after `settings`. A run that can choose no extra opens neither, which is every run with `-Gui` and no `-Components` |
| `check` | `id` (`<area>.<finding>`, for example `gpu.missing`, `firmware.folder-bad`), `result` (ok, warn, fail), `name`, `detail` | each preflight check |
| `decision` | `action` (`install`, `upgrade`, `resume`, `repair`, `verify`, `already`), `installed_version`, `package_version`, `phase`. `consents` (always empty: nothing is asked of the user), `consents_given`, `restarts` (0, 1, 2, 3). `firmware_source` (download, folder, package-folder), `firmware_dir`, `notes` (release-notes files in the package). `secure_boot`, `bitlocker`, `compatibility` (`ok`, `reasons`), `system_tuning`, `start_menu_shortcut`. `driver_owner` (64 hex digits that stand for the driver package in use, empty without an adapter). `desktop_shortcut` (the two shortcut answers this run would act on: its own command line, or the answer an earlier run of the same install saved). `wallpaper` (the Nagi wallpaper answer, the same way) | once, before any change |
| `settings-plan` | `summary` (`kept`, `updated`, `added`, `unchanged`, `command`, `reopened`, `driver_closed`). `rows` [`group`, `name`, `decision` (`set`, `same`, `update`, `kept`, `command`, `reopened`, `driver-closed`), `current`, `value`, `default`, `present`, `closure`]. `closure` is the driver's own act in plain words, null when there is none (BD-069) | after the decision, before the first `step` (WU-006, WU-044) |
| `cancel` | `available`, `where` | a safe point opens or closes |
| `deadline` | `passed`, `where`, `deadline_utc`, `action` (`finishing`) | the deadline has passed inside a part that cannot stop. The run stops at the next stop point (section 10) |
| `test-child` | `pid` | host tests only (`AMDGPU_WDDM_TEST_CHILD_SECONDS` in a dry run or plan) |
| `install-action` | `action`, `boot_id` | the first real change of a run (state.json `mutation_*` saved) |
| `step` | `description`, `dry_run` | each change (in a dry run: each change that would be made) |
| `restart-required` | `reason_id` (restart.test-signing, restart.driver-package, restart.complete), `continuation` | a restart is needed |
| `witness` | `written`, `reason` | `verify` tried to write the running-release witness |
| `diagnostics` | `collected`, `path`, `bytes`, `seconds`, `cut`, `reasons` | `verify` found a driver that did not start and collected one diagnostics file for this run |
| `pending-removals-cancelled` | `count` | setup cancelled queued deletions of files that this run installs, before copying them |
| `result` | `outcome`, `exit_code`, `message_id`, `mutated`, `stop` (`cancel`, `deadline` or null) | last |

## 3. Terminal result

`schema` = `"amdgpu-wddm.engine-result/1"`, written through a temporary file and a rename at the end of every run
that got past its start, also after a failed step. The window believes it only when `invocation` is the id it gave.
the exit code alone is never the outcome.

```json
{
  "schema": "amdgpu-wddm.engine-result/1",
  "invocation": "4f8f5a52-...",
  "engine": { "contract": "amdgpu-wddm.engine/1", "package_version": "0.7.199.100-tester.11" },
  "mode": "run", "dry_run": false,
  "started_utc": "...", "ended_utc": "...",
  "boot": { "boot_id": 41, "boot_utc": "..." },
  "action": "install",
  "outcome": "restart-required", "exit_code": 3010,
  "mutated": true, "nothing_changed": false,
  "phase_before": null, "phase_after": "testsigning-pending",
  "restart": { "required": true, "reason_id": "restart.test-signing", "boot_id": 41, "started": false,
               "continuation": { "kind": "continue", "exe": "...", "arguments": ["..."], "command": "...", "closure": "..." } },
  "consents_needed": [], "failed_checks": [],
  "message_id": "result.restart-test-signing", "step": null, "detail": "...", "log": "C:\\ProgramData\\...\\install-....log",
  "diagnostics": null,
  "deadline_utc": null,
  "stop": null,
  "children": { "job": "kill-on-close", "closure": "complete", "left_at_exit": 0, "ended": 0, "remaining": 0 }
}
```

| `outcome` | `exit_code` | `message_id` |
|---|---|---|
| `planned` | 0 | `result.planned` |
| `completed` | 0 | `result.dry-run-complete`, `result.dry-run-verify` |
| `already` | 0 | `result.already` |
| `restart-required` | 3010 (restart not started) or 1641 (the engine started it) | `result.restart-test-signing`, `result.restart-driver`, `result.installed-restart` |
| `restart-required` | 5 | `result.testsigning-not-active`, `result.testsigning-secureboot` |
| `restart-required` | 7 | `result.restart-still-pending`, `result.verify-before-restart` |
| `verified` | 0 | `result.verified`, `result.verified-with-warnings` |
| `refused` | 2 | `result.preflight-refused` (`failed_checks`), `result.preflight-error`, `result.needs-admin`, `result.package-damaged`, `result.firmware-folder-bad`, `result.firmware-unreachable`, `result.prepare-destination`, `result.install-unfinished` |
| `refused` | 9 | `result.busy` |
| `needs-consent` | 4 | `result.needs-consent` (`consents_needed`). No run can reach it any more (2026-10-12), and `consents_needed` is always empty |
| `verify-failed` | 3 | `result.verify-failed` |
| `failed` | 5, 6 | `result.testsigning-not-active`, `result.step-failed` (`step` names it) |
| `cancelled` | 8 | `result.cancelled`, `result.cancelled-after-changes` (`stop.by` cancel), `result.deadline`, `result.deadline-after-changes` (`stop.by` deadline) |
| `prepared` | 0 | `result.offline-prepared` |

A run that ends at a restart boundary never exits 0 (BD-093). After a driver change Windows must restart: a driver
that starts in the running session can leave the processor slow until the next restart. The codes are those of
Windows Installer. The engine gives 1641 when it started the restart itself (the countdown of a console run ended or
Enter was pressed). It gives 3010 in every other case: a `-Gui` run, "Later", a key during the countdown, `-NoReboot`,
or a restart that Windows refused. `restart.started` says the same.

`diagnostics` is the path of one text file the engine wrote next to its log, and `null` for every run that
did not write one. It exists only when `verify` found a driver that did not start (the
installer collects the logs itself when the install does not pass). The file holds the driver's start and
stop records, the device state with its problem code and name, this boot's entries of the `Display`, PnP and
service-control providers in the System log and of the DirectX kernel in its own two channels (that provider
writes nothing to the System log), the setup log sections of this device and the driver's own log files, under a
bound of 20 s and 4 MiB in total. The window adds the file to the support file as `run-<n>-diagnostics.txt`,
through the same redaction as every other entry, and the console route prints its path in its last lines. A
collection that fails in part or altogether writes its reason into the file and changes no `outcome`, no
`message_id` and no exit code.

The engine never restarts Windows in a `-Gui` run. The window offers "Restart now" or "Later". "Restart now" calls
`ExitWindowsEx(EWX_REBOOT, SHTDN_REASON_FLAG_PLANNED | MAJOR_APPLICATION | MINOR_RECONFIG)`, never `EWX_FORCE`.

Restart boundaries: a boundary advances only with positive evidence of a new boot. Every phase that waits for a
restart (`testsigning-pending`, `driver-pending-restart`, `installed`) is saved with `restart_boot_id`, the boot in
which the restart was asked for. One decision (`Get-PendingRestart`) serves the continuations (the same package at
`testsigning-pending` or `driver-pending-restart`) and an explicit `-Verify`. When the saved boot id is missing, the current boot id cannot be read, or both are equal, the run
keeps the phase, changes nothing and ends with `restart-required` / exit 7 (`result.verify-before-restart` for
`installed`, else `result.restart-still-pending`. `restart.reason_id` names the pending restart). A state saved
without `restart_boot_id` gets the current boot as its boundary, so the next boot continues. Only a readable current
boot id that differs from the saved one lets the run go on. An explicit `-Verify` of an install that has not reached
`installed` in a new boot changes nothing and ends with `refused` / `result.install-unfinished` (exit 2): run Setup
again to finish it. Another package version at `testsigning-pending` is not a continuation: it takes the
installation over (its own closure and inputs) and stops for the same test-signing restart. Test signing that is active after the restart
is the check.

## 4. Continuation closure and kept repair set (A1, WU-051, WU-058)

Before the first restart that an install asks for, every file that `manifest.json` lists, `manifest.json` itself
and, for an offline install, the firmware files are copied to
`%ProgramData%\amdgpu-wddm\installer\packages\<version>` and each SHA256 is checked there, `setup.exe` with them.
The closure and a prepared folder keep the package root as their own folder, so their copy of `setup.exe` sits in it,
not one level above as in the unpacked release (section 8). RunOnce
(`HKLM\...\RunOnce\amdgpu-wddm-installer`) then names that copy: `"<closure>\setup.exe" --continue`
for a run of the window (when the package has the window). Otherwise it starts Windows PowerShell directly, with no
`cmd.exe` in between:

```
"%windir%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "<closure>\installer\install.ps1" -HoldWindow -LogonContinuation
```

After phase 2 the same with `"<install root>\installer\install.ps1" -HoldWindow -Verify -LogonContinuation`.
After a legacy rollback the install root holds the engine of the legacy release,
which does not know `-LogonContinuation`, so its `verify` command does not have it.

Argument contract: the program and each argument are one command-line token each, built by `Format-CommandLine`
under the Windows argument rules (`CommandLineToArgvW`): a token with any character outside `A-Z a-z 0-9 _ . : \ / =
, + -` is quoted, inner quotes are escaped and backslashes before a quote are doubled. No shell parses the line, so a
folder such as `C:\AMD&GPU`, `a b (x) 100%PATH%^!y` or `semi;colon,comma=eq` reaches `install.ps1` unchanged. The
continuation passes no install inputs. They come from `state.json` (`firmware_source_dir`,
`command_line_parameters`, `install_switches`).

When phase 2 completes, the closure becomes the active repair set, completed with the installed firmware. The set
that was active before stays as the previous one, older sets are removed. Index:
`packages\index.json` = `{ "schema": "amdgpu-wddm.repair-sets/1", "updated_utc", "active": { "version", "dir",
"manifest_sha256", "firmware_complete", "setup" }, "previous": { ... } | null }`. `Release\RepairSetup` names the
active set's setup window. A rollback to the previous set is admitted only from Ph 3 (G-RB), by its compatibility
record (section 6), never by its version.

## 5. Prepared offline folder

`prepare-offline.ps1` (window: "Prepare an installation without internet") writes `<destination>.partial`, checks
everything there and renames it to `<destination>`. Layout: the package files as `manifest.json` lists them,
`firmware\` with the files of `manifest.json` `firmware`, and `offline-set.json` =
`{ "schema": "amdgpu-wddm.offline-set/1", "version", "name", "manifest_sha256", "prepared_utc", "firmware": {
"commit", "dir": "firmware", "source": "download" | "folder", "files": [ { "name", "sha256" } ] } }`. `install.cmd`
started from such a folder (or from a kept repair set) takes the firmware from its own `firmware\` folder and needs
no network. A missing or changed firmware file is refused by the preflight before any change. An existing prepared
folder is replaced as a whole. Another non-empty folder is refused.

## 6. Compatibility record (C7, used by G-RB from Ph 3)

`compatibility.json` at the package root, listed in `manifest.json`, written by `build-release.ps1` and verified by
`installer\compatibility.ps1` (`Test-CompatibilityRecord`):

```json
{
  "schema": "amdgpu-wddm.compatibility/1",
  "version": "0.7.199.100-tester.11",
  "engine": { "contract": "amdgpu-wddm.engine/1", "result_schema": "amdgpu-wddm.engine-result/1",
              "event_schema": "amdgpu-wddm.engine-event/1", "witness_schema": 1 },
  "no_live_rebind": { "inf": "payload/kmd/bc250kmd.inf", "inf_sha256": "...", "reboot_directive": true,
                      "install_sections": ["Bc250_Install"] },
  "firmware": { "commit": "...", "install_dir": "C:\\BC250\\firmware", "files": [ { "name": "...", "sha256": "..." } ] },
  "settings": { "table": "installer/registry-defaults.json", "table_schema": 1, "table_sha256": "...",
                "groups": ["parameters", "desktop_router", "app_router", "d3d12_applications"] },
  "kmd": { "build": "0.7.199.1", "abi": "0x000700C7", "driver_ver": "0.7.199.100", "sys_sha256": "..." },
  "continuation": { "closure": true, "setup_exe": "setup.exe" }
}
```

Refusal ids: `compat.package-damaged`, `compat.missing` (a package built before the record, tester.10 and
tester.11 included), `compat.unreadable`, `compat.unknown-schema`, `compat.other-package`, `compat.engine`,
`compat.live-rebind` (no Reboot directive in an install section of the INF, or the INF is not the recorded one),
`compat.firmware`, `compat.firmware-incomplete` (with a set's firmware folder), `compat.settings`, `compat.kmd`.

## 7. Release notes (WU-044, C16)

`RELEASE-NOTES.md` at the package root (`files\` of the unpacked release, section 8), English, from `docs/testing/release-notes/<version>.md`, with the sections
`## New`, `## Fixed`, `## Known issues`, `## Settings affected` (the build refuses notes without them). A
translation `RELEASE-NOTES.<lang>.md` is used when present. Otherwise the window shows the English text with an
"in English" label.

## 8. Setup window

The zip unpacks to one folder that holds `setup.exe` and one folder, `files\`. `files\` is the
package root: `manifest.json`, `install.cmd`, `uninstall.cmd`, `verify.cmd`, `prepare-offline.cmd`, `installer\`,
`payload\`, `licenses\` and the documents. `setup.exe` is the only file outside it, and `manifest.json` carries its
SHA256 and size under `setup` (a name, not a path), so the integrity check covers it wherever the copy sits.
The window takes `<its own folder>\files` as its package when that folder holds the manifest and
`installer\install.ps1`, else its own folder (the kept repair set). With neither, the welcome screen says to unpack
the whole zip (`welcome.files-missing`, six languages) and the check button stays off.

`<package>\..\setup.exe` (WinForms, .NET Framework 4.8, `asInvoker`. It relaunches itself elevated
with `runas` when it has to change the system). Arguments: none (welcome), `--continue` (from RunOnce),
`--repair` (from the control app's Help, section 4 of interfaces.md), `--prepare-offline` (no elevation. It only
copies), and the options `--package <dir>` (another package than the exe's own), `--run-root <dir>` (where each
engine run keeps its events, result and log. Default `%TEMP%\amdgpu-wddm-setup`, one `<utc>-<id8>` folder per run,
Administrators and SYSTEM only when elevated) and `--dry-run` (welcome or `--repair` only: the install run passes
`-DryRun` to the engine, so every screen is reached and nothing changes. Lab item L4). `--version` prints the
version. A tester clicks `setup.exe` in the unpacked folder, which is the window itself. The package root's
`install.cmd` also starts the window when it is given no argument, so an advanced user who opens `files\` reaches
the window and not a console: it looks for `setup.exe` in its own folder first and in the folder above it only when
its own folder is named `files`, the same order as `Get-PackageSetupExe` in `installer\common.ps1`. With any
argument, and with `-Console`, `install.cmd` runs the engine in its console as before. Three headless test entries
never show a window:

- `--smoke-render <dir> <scale> <lang> [--text-scale <f>] [--no-nagi] [--high-contrast] [--package <dir>]`: every
  screen from recorded engine output, drawn to `<dir>\<screen>.png` with its visible text, and `<dir>\layout.txt`
  starting with `ok: ` or listing overlaps, controls outside the window or the scroll range, G-A11Y, G-CHROME and
  G-NOINT findings and missing strings (`--high-contrast` draws the system palette on a PC that does not have high
  contrast on).
- `--smoke-engine <package> <out-dir> [--script <name>] [--cancel] [--plan] -- <engine args>`: one real engine run
  through the same client as the window, `<out-dir>\summary.txt` (model, result binding, chosen screen, the screen
  in each language checked for internals) and `<out-dir>\support.zip`.
- `--smoke-start-failure <out-dir>`: a plan, an install and a prepare run whose engine cannot start, each of which
  must end on the result screen.

Strings: `strings.<lang>.txt` (`en`, `pl`, `ja`, `ko`) embedded in the exe, the control app's format
(`id|status|hash8|text`, status `mt`, `mt-safe` or `rev`, hash of the English text a line translates. English is
the source. `stamp.ps1` refreshes the hashes). Every Polish line of both apps carries `rev`: a Polish speaker
read them all against one terminology, where one English term keeps one Polish word in the installer and in the
control app (2026-10-12). The window's language is the control app's choice
(`HKCU\Software\amdgpu-wddm\Control`, value `Language`), else the language of the Windows user interface (any `pt-*` gives `pt`,
any `es-*` gives `es`), else English. The title bar switches it: a globe with the current language's own name opens
the list of the six languages, each in its own script, under a label that keeps the English word ("Idioma /
Language"). A choice redraws the window at once and writes `Language`, so the control app opens in the same language.
The setup window writes no other value of that key. The tip panel follows the control app's guide setting: the guide character and her tip in a speech
bubble with her, the same tip text with a plain title without her.

The window draws its own frame (`FormBorderStyle.None`): a title bar with the mark, the product name, the language
choice and the minimise and close glyphs, with the rounded corners, the dark frame and the border colour that DWM
gives a window on Windows 11. The colours, radii, spacing, fonts and icon glyphs are the design tokens of
`tools/win/amdgpu_wddm_setup/src/Theme.cs`, which follow the accepted mockup of the control application. The icons
are Segoe Fluent Icons, with Segoe MDL2 Assets on Windows 10 and plain shapes without either font. Every control a
user can reach is a system button, option control or text box, so its role, its state and its default action are
Windows' own, and the first Tab of the window lands on the screen, never on a glyph of the title bar. The window is
never larger than the work area of the screen it opens on, because it cannot be resized or moved above the top of
the screen. The render gate checks the frame as well (G-CHROME: a caption of Windows, a missing or unnamed window
glyph, a glyph outside the bar, a language choice that is not one globe with every language by its own name, a
language choice that runs into the glyphs and a rail step wider than the rail all
fail the build).

## 9. Running-release witness and `verify` report: where each value comes from (writer side)

The format and the reader's rules are `docs/gui/interfaces.md` sections 1 and 2. The writer
(`installer\release-witness.ps1`, used by `verify` and by the `start-confirm` task) writes every field, never an empty
one. When the writer cannot get a value, it writes no witness and logs why.

| Field | Source |
|---|---|
| `boot_id` | `Get-BootIdentity` (release-witness.ps1), the one definition for the engine, `verify`, the task and the witness: `HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Memory Management\PrefetchParameters\BootId` read as an unsigned 32-bit number |
| `recorded_utc` | the writer's clock at the reading, ISO 8601 UTC |
| `boot_elapsed_ms` | `GetTickCount64`, milliseconds since Windows started, stored as a nonnegative integer |
| `recorded_by` | `verify` or `start-confirm` |
| `release`, `version` | `name` and `version` of `<install root>\manifest.json` |
| `manifest_sha256` | SHA256 of exactly that file, `<install root>\manifest.json` |
| `kmd_image_sha256` | SHA256 of the file at the path of the `bc250kmd.sys` module that Windows lists as loaded (`EnumDeviceDrivers`, `GetDeviceDriverFileName`). Must equal the manifest's `payload/kmd/bc250kmd.sys` hash |
| `kmd_build` | the manifest's `kmd_build`, four parts (`0.7.199.1`). Another shape gives no witness |
| `kmd_abi` | the manifest's `kmd_abi` (`0x` and 8 hex digits). Must equal the driver's reply (`bc250kmd_cli info`) |

The loaded-image evidence holds only while the file at the loaded path is the image of this boot. So there is no
witness when that file was created or written after the boot started (`LastBootUpTime`), or when `state.json`
records an install action in this boot (`mutation_boot_id` = this boot): the start after the next restart writes it.
The file gets Administrators as its owner (SYSTEM when the task wrote it). A file whose owner cannot be set is
removed again.

Lock: the writer holds `%ProgramData%\amdgpu-wddm\installer\engine.lock` (section 1) for its whole sequence of
reading and publishing, so no installer run can change the system between the reading and the file. The
`start-confirm` task opens the lock with a bounded wait (3 s, polled every 250 ms). When an installer run holds it, the
task writes no witness ("an installer run holds engine.lock: no witness until the next start") and does not wait for
the run. `verify` already holds the lock as an engine run and passes `-LockHeld`. The writer never takes the lock a
second time inside `verify`. Before it publishes, the writer reads `state.json` again: an install action of this boot
recorded during the reading gives no witness.

`verify` report: every `verify` run that reaches its checks writes
`%ProgramData%\amdgpu-wddm\installer\verify\verify-<yyyyMMddTHHmmssfffZ>-<unique-id>.json` through a temporary file, also when the
GPU is missing or a check throws (then with a failing `verify` result):

```json
{
  "schema": "amdgpu-wddm.verify-report/1",
  "utc": "2026-10-04T12:00:00.000Z", "invocation": "...", "boot_id": 1234, "boot_elapsed_ms": 120000, "dry_run": false,
  "release": "amdgpu-wddm-tester-0.7.199.100-tester.11", "package_version": "0.7.199.100-tester.11",
  "manifest_sha256": "64 hex digits of <install root>\\manifest.json", "manifest_source": "install-root",
  "kmd_abi": "0x000700C7", "install_root": "C:\\Program Files\\amdgpu-wddm",
  "outcome": "passed", "complete": true, "passed": 9, "failed": 0,
  "results": [ { "check": "driver bound", "pass": true, "detail": "..." } ]
}
```

`outcome` is `failed` when any result fails, the list is empty or the run stopped before its last check
(`complete` false). `results[]` keeps the existing fields (`check`, `pass`, `detail`, and `warning` or `info` on
results that do not fail). `manifest_source` is `package` only when the install root has no manifest (a `verify` of an
uninstalled package). Such a report does not bind an installed release.

BD-138: `boot_elapsed_ms` comes from `GetTickCount64`, not from UTC minus the boot time.
The same clock supplies `mutation_boot_elapsed_ms` in installer state and `boot_elapsed_ms` in the running-release witness.
These optional fields keep the existing schemas. The reader's ordering and legacy fallback are in `interfaces.md`, section 2.
The unique filename suffix prevents a clock change from overwriting an earlier report. Readers also accept the old filenames.
The setup reads its exact result path and checks the invocation ID. It does not select a result by UTC.
Its two-second wait for output pipes after process exit uses a stopwatch, so clock changes cannot extend that wait.

One manifest identity: `verify` reads `<install root>\manifest.json` once, hashes exactly those bytes and parses them.
The checks (expected files, hashes, KMD ABI), the report's `release`, `package_version`, `manifest_sha256`,
`manifest_source` and `kmd_abi` all use that one reading, also when the package that started `verify` is another
version than the installed one (`verify` always checks what is installed, never the invoking package). The witness
reads the same file under the same engine lock, so no installer run can replace it in between.

## 10. Cancel, deadline and child processes (lab kits and the setup window)

A caller (the setup window, or a lab kit through its scenario adapter) runs the engine with `-Gui` and stops it in
one of three ways. Only the first two end with a terminal result.

1. Cancel: create `<EventsFile>.cancel`.
2. Deadline: pass `-DeadlineUtc <ISO 8601 UTC>` (absolute, so the caller's clock and the engine's start time do not
   matter). An unreadable value counts as passed: the run stops at its first stop point, before any change.
3. Kill the engine process (`powershell.exe`, the process the caller started). This is the hard bound.

Stop points, where the engine acts on 1 and 2 (the cancel file is read only there, the deadline only there):

| Run | Stop points | Parts that do not stop (finished first) |
|---|---|---|
| plan, dry run, `verify` (`install.ps1 -Plan`, `-DryRun`, `-Verify`) | every stage boundary, plus `before-changes`, `after-staging`, `before-driver-install` | none. The wait of `verify` for the `start-confirm` task (up to 120 s) also ends at the deadline. A device that already reports a problem code is not waited for at all |
| install, repair, upgrade (real run) | `before-changes` (after preflight and the decision), `after-staging` (restore point and BitLocker done, closure staged, before test signing), `before-driver-install` (phase 1 done, before files, driver package and settings) | phase 1 from `after-staging` to its restart (test signing, the state, RunOnce). Phase 2 from `before-driver-install` to the end (files, `pnputil`, settings, task, finish) |
| prepare-offline | every stage boundary before `finish`, `before-copy`, `after-copy` (each removes `<destination>.partial`) | `finish` (the rename) |

Phase 1 of a real install runs in this order: `before-changes`, the `test-signing` stage (state, restore point,
BitLocker), the closure staged and checked, `after-staging`, then without a stop: test signing, the state and RunOnce,
the restart. A cancel at `after-staging` therefore ends with `result.cancelled-after-changes` (the restore point and a
BitLocker suspension may exist. Neither changes the driver).

Cancel availability: the engine withdraws Cancel (`cancel` event, `available` false) right after the last stop point
of a part that cannot stop, before its first non-stoppable change: `where` = `test-signing` after `after-staging` in
phase 1, `continuation` when a run re-arms a pending phase 1, `driver-install` after `before-driver-install`. A stage
boundary is a stop point only while the last `cancel` event says available, so the run never stops where it told the
window that Cancel cannot work. A dry run shows phase 2 as the new run after the restart: it offers Cancel again
(`where` = `phase-2`) until `driver-install`, as the real continuation does (its own `before-changes`).

At a stop point after the deadline the engine ends with outcome `cancelled`, exit code 8, `message_id`
`result.deadline` (nothing changed) or `result.deadline-after-changes`, and `stop` =
`{ "by": "deadline", "where": "<stop point>", "deadline_utc": "..." }` (a cancel: `"by": "cancel"`,
`result.cancelled` / `result.cancelled-after-changes`). When the deadline passes inside a part that does not stop, the
engine logs it and writes one `deadline` event per stage (`action` `finishing`), finishes that part and stops at the
next stop point. A real install's phase therefore ends either completed or at its restart. A caller that cannot wait
for that uses 3.

Child processes: a `-Gui` run creates a job object with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` and assigns itself to it
before it starts any process (`start` event `job`). Every process it starts afterwards (pnputil, bcdedit, the
probes, `powershell.exe` children, their own children) is in the job and cannot break away. The engine holds the only
handle, not inheritable: when the engine process ends for any reason, also when the caller kills it, Windows
closes the handle and ends every process still in the job. Work that a Windows service does for the engine (the PnP
service's driver installation in `drvinst.exe`, WMI providers) is not the engine's child and is not in the job.
Windows bounds it itself.

Closure at a normal end: `Exit-Engine` counts the job's active processes from the job's own accounting
(`JobObjectBasicAccountingInformation`), not from a process snapshot. While any process besides the engine is
active, it enumerates the job's members (`JobObjectBasicProcessIdList`, a growing buffer), opens each member by
handle, checks that the handle's process is still in the job (so a reused process id is never touched. The installer
scripts contain no `Stop-Process`, BD-060), ends it and waits on that handle. It repeats until the count is the
engine alone or 5 s have passed, because a child may start a grandchild meanwhile. The result records `children` =
`{ "job", "closure", "left_at_exit", "ended", "remaining" }`: `closure` is `complete` (only the engine is left),
`incomplete` (processes remained after 5 s. `remaining` counts them. The kill-on-close handle still ends them when
the engine exits) or `unknown` (no job, or the job could not be read: a failed enumeration is never taken for an
empty job). When the job cannot be created, `job` is `none: <reason>`, `closure` is `unknown`, and a run that would
change the system refuses before any change (section 1).

After 3 there is no terminal result: the caller treats the run as "changes unknown" (A3). The installer state shows
how far the run got, and running the same package again continues or repairs it (phase 2 is idempotent).

For a 180 s lab bound: start the engine with `-DeadlineUtc` = start time + 120 s or less, leaving room for the part in
progress, and kill the engine at 180 s if it has not exited. Then check that no process remains whose parent
was the engine. Durations of the parts that do not stop are not measured yet on unit A (lab items L4, L5).

Tests (`tools/release/test-engine-events.ps1`, G-STAGE): a passed deadline stops a dry run at `stage:preflight` with
`result.deadline` and no step. An unreadable deadline the same. A later deadline lets a plan complete and is named in
`start` and the result. prepare-offline after its deadline writes no folder. At a normal end the engine ends its
left-over test child and grandchild (`cmd.exe`, `ping.exe`) and records them. An engine killed by its caller
takes its child and grandchild with it. A cancel on each side of every stop point (before it: the run stops there.
after it: the run goes on to the next one, or finishes). A changing run without its job refuses before any change.
`tools/release/test-engine-units.ps1` checks the job accounting and the closure loop against a delayed grandchild.

Host test hooks: `AMDGPU_WDDM_TEST_CANCEL_AT` = `<stop point>:before|after` (dry run, plan, prepare-offline only)
creates the cancel file on that side of the stop point. `AMDGPU_WDDM_TEST_BOOT_ID=unreadable` (dry run only) makes
the current boot id unreadable. `AMDGPU_WDDM_TEST_CHILD_SECONDS` (dry run, plan) starts a test child (section 2).
`AMDGPU_WDDM_TEST_NO_JOB` makes job creation fail in any run, which can only lead to the refusal before any change.
