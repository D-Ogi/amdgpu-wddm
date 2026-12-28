<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Tester release package

The [DriverStore package contract](../../docs/design/driverstore-package.md) describes the installed graphics files, migration, submission CAB and signature checks.

Layout of the unpacked release: the top folder holds `setup.exe` and one folder, `files\`, which
holds everything else (`manifest.json`, `install.cmd`, `uninstall.cmd`, `verify.cmd`, `prepare-offline.cmd`,
`installer\`, `payload\`, `licenses\`, the documents). `files\` is therefore the package root that `manifest.json`
describes and that every installer script works from. `setup.exe` is the one file outside that list, and
`manifest.json` hashes it under `setup`. A kept repair set and a prepared folder are not unpacked by a tester: they
keep the package root as their own folder, with their copy of `setup.exe` in it (`common.ps1`,
`Get-PackageSetupExe`).

A release ships that folder as a zip **and** as one file: `amdgpu-wddm-setup-<version>.exe`, the setup window with
the whole package appended after the end of its program image. `make-setup-exe.ps1` writes it, `build-release.ps1` runs that tool and its
`-Check -ReleaseZip` gate for every release - every file of the payload against the file of the package and against
the entry of the published zip, byte for byte - and `tools\win\amdgpu_wddm_setup\src\Payload.cs` is the reader. The zip is
unchanged, and so is the `setup.exe` inside it: an exe with a `files\` folder beside it carries no payload.
The release signs the single file as a whole after it is written (BD-160). Up to tester.35, the single file carried
the signature of `setup.exe` in its middle, so Windows read it as not signed.

The package also carries Microsoft's own installer for the Visual C++ 2015-2022 runtime (x64) as
`payload\redist\vc_redist.x64.exe`. The llama.cpp extra, which the user can select, needs that runtime. The driver
set does not need it (BD-389). It is a `third_party` row
of `release-sources.json` with its SHA-256 and its size. The release never signs that file again, so its row carries
no `authenticode_sha256`. The packaged copy is then compared with the source byte for byte, which is the stricter
check. It is the one payload folder
that the install never copies anywhere. The install runs the file only for a chosen llama.cpp extra, when the
runtime is missing or older than 14.44 (the prerequisite table of `installer\components.ps1`), and Microsoft
installs its own files in `System32`. The rule "every payload image is x64" does not cover it, because
Microsoft builds that bootstrapper as a 32-bit program even in the x64 package (`test-wow64.ps1`).

The same folder carries LunarG's signed Vulkan Runtime installer, `payload\redist\VulkanRT-X64-<version>-Installer.exe`,
also a `third_party` row with its SHA-256 and its size and no second signature. `install.ps1` runs it (`/S`) when
`System32\vulkan-1.dll` or `SysWOW64\vulkan-1.dll` is missing or older than the version it carries, and LunarG puts
the x64 and the x86 Vulkan loader in place. A loader of the same or a newer version stays. The uninstall leaves the
loader, as it leaves the Visual C++ runtime. That installer is an x64 program (`test-wow64.ps1`).

Builds the folder and zip that external testers run on their own ASRock BC-250 (Windows 11 x64). The tester guide
is `docs/testing/INSTALL.md`. It is copied into the package as `INSTALL.md`. The package's own third-party list is
`docs/testing/THIRD-PARTY.md` (one row per bundled component with its exact commit), with the licence texts in
`docs/testing/licenses/`. When a bundled binary changes, its row changes in the same commit.

| File | Purpose |
|---|---|
| `new-release-cert.ps1` | Creates the release test-signing certificate once, in a private directory outside the repository (never in the repo or the package). Separate from the lab certificate. |
| `release-sources.json` | The registered lab artifacts that make up the release, with SHA256 and the origin of each file (see "Provenance" below). The build refuses any other byte. |
| `provenance.py` | Gate (build): every payload file names its commit, its recipe and its hash, and every commit that it names is on a published branch. See "Provenance" below. |
| `rebuild-check.ps1` | Builds payload files again from their commits in temporary work trees and compares the hashes. `build-release.ps1 -RebuildCheck` runs it. |
| `BuildTree.psm1` | The work trees, inputs and argument placeholders that `rebuild-check.ps1` and `build-release-set.ps1` share. |
| `JsonReceipt.psm1` | The receipt writer of `build-release-set.ps1`: a part file moved over the receipt, with a short retry while a reader holds the receipt. |
| `ReleasePreflight.psm1` | The checks of a release whose inputs are in place before the first step, with one implementation each. The release notes of the version. The flavour gate on the source pins of a flavour. The PE image identity of a signed EFI kit stage against the file that its row pins. The marker guard and the both-lines gate, which read this repository and the pinned commits only. `build-release.ps1`, a package round of `build-release-set.ps1` and its `-Register` step all call them. One more check is for the package round only. It reads `hardware-smoke.json` of the set directory. That file must have a passed test on a board for each user-mode API, with the driver files of this release. `-NoHardwareSmoke <reason>` skips it and puts the reason into `package-report.json`. Each check gives its failures back to the caller. The round can thus name every failure in one message, before its first step. Host test `test-release-preflight.ps1`, the `release-preflight` check of `tools\quality\quick.ps1`. |
| `test_provenance.py` | Host test of `provenance.py` in temporary repositories. It is the `release-provenance` check of `tools\quality\quick.ps1`. |
| `build-release-set.ps1`, `build_release_set.py` | Builds every component of a release set from the pins of a release, in parallel, after its gates, and writes the `release-sources.json` rows of the result. See "Release set builds" below. |
| `containment.py`, `test_build_containment.py` | Gate (release set plan). The `containment` list of the manifest names the commit of each defect row of the release. Each such commit must be an ancestor of every row commit of its repository that the entry names. A pinned input commit of that repository counts as a row commit. The name `@recipe` stands for `recipe_commit`. From tester.38 on, a manifest without the list fails. An empty list says that the release names no such commits. `python tools\release\containment.py <manifest>` runs the gate alone. |
| `release-manifest.schema.json`, `release-tester.32.json` | The contract of a release manifest, and the manifest of tester.32 as an example. |
| `release-recipe.json`, `pins\<version>.json`, `release-pins.schema.json` | The recipe of every release and the pins of one release. The recipe says how each component is built, tested and packed. The pins give the version and the commits. |
| `release_recipe.py`, `test_build_recipe.py` | Composes the release manifest from the recipe and the pins. It refuses pins that belong to another state of the recipe. |
| `test_build_release_set.py` | Host test of the release set build with stub recipes in temporary repositories. It is the `release-build-set` check of `tools\quality\quick.ps1`. |
| `build-release.ps1` | Copies the sources, re-signs the KMD (.sys signature, new catalog via Inf2Cat), writes `manifest.json`, zips. Gates: source hashes, signer, no key material, scripts parse under PowerShell 5.1, every licence file named in `THIRD-PARTY.md` present and none of them a web page. |
| `installer\` | What the tester runs: `install.cmd`, `uninstall.cmd`, `verify.cmd`, `prepare-offline.cmd` (package root) and the PowerShell 5.1 scripts. Also the setup window `setup.exe` in the unpacked release's top folder (`tools/win/amdgpu_wddm_setup`), the default entry of an ordinary user. `build-release.ps1` refuses to build without `-SetupApp` (from 0.7.216.100-tester.28 on). |
| `make-setup-exe.ps1` | Writes the single-file installer from an unpacked release: `[setup.exe][the package as a zip][the file list][padding to 8 bytes][a 120-byte trailer]`, deterministic (sorted entries, one constant timestamp). `-Check` reads the exe back and compares every file of the payload with the file of the package, byte for byte. `-ReleaseZip <zip>` compares it with the entries of the published archive as well. `build-release.ps1` always passes both. The program image is `setup.exe` without its own signature, because a certificate table is valid only at the end of a file (BD-160). `build-release.ps1` then signs the whole single file, and `-CheckSigned` proves that the signed file is the checked file plus one certificate table. |
| `user-mode-signing.ps1` | The signer of the files outside the driver package, of the single-file setup and of the submission CAB (BD-160). By default it is the test certificate. `-UserModeSignerThumbprint <thumbprint> -TimestampUrl <url>` on `build-release.ps1` selects a code-signing certificate of `CurrentUser\My` or `LocalMachine\My`, such as the EV certificate, with an RFC 3161 time stamp. The release flavour only. The driver package itself goes to Microsoft attestation, so this route never signs a file of it. Host test `test-user-mode-signing.ps1`, gate `release-user-mode-signing`. |
| `nagi_update.py` | The release side of self-update (`docs/design/self-update.md`). `identity` gives the update identity of each component kind, which `build-release.ps1` writes into `manifest.json` as `update_components`. `packs` writes the apps pack `nagi-apps-<version>.zip`. `manifest` writes `nagi-update.json`. For the release flavour, `build-release.ps1` runs all three and signs the manifest with the user-mode signer (`signtool /p7`). Then it checks the signature against the pinned list of `installer\nagi-update.ps1`. Host test `test_nagi_update.py`, gate `nagi-update-writer`. |
| `installer\nagi-update.ps1`, `installer\apply.ps1` | The installed side of self-update. It holds the manifest and signature checks, the apply plan, the atomic switch of the `control` folder and the data packs. It also holds the driver transaction and its rollback decision. `apply.ps1` is the engine of `setup.exe --apply`. Host tests `test-nagi-update.ps1` (gate `nagi-update-apply`), `test-nagi-update-apply.ps1` (gate `nagi-update-apply-e2e`) and `test-nagi-update-release.ps1` (gate `nagi-update-release`). |
| `test-setup-exe.ps1` | Gate, run by `tools\win\amdgpu_wddm_setup\build.ps1`. It packs a small package of its own. It reads that package back through the window's `--smoke-payload` mode and compares every unpacked file. Then it offers the reader seven exes it must refuse. Four of them are a changed payload byte, a changed list byte, a file replaced and a file removed. The other three are a broken magic, a payload length that does not fit, and a window with no payload. It also signs copies with a certificate that it makes in memory for the run. The signed files must read their payload and pass `-CheckSigned` and the pinned digest check. A payload byte changed after signing must fail all three. 49 checks, nothing installed, no certificate store opened. |
| `test-parse51.ps1` | Gate: every script parses under Windows PowerShell 5.1. |
| `test-cli-commands.ps1` | Gate (build and `test-dryrun.ps1`): the packaged `bc250kmd_cli.exe`, run without arguments, lists every form of `cli-commands.json` (what the installer and the lab kits call). It and both copies of `bc250control.dll` come from one control-app build folder. |
| `test-dryrun.ps1` | Host test on a PC without a BC-250: install and uninstall dry runs refuse cleanly and change nothing. `-DryRunIgnoreBoard` walks every phase. An install over an older release names the files of that release that this package does not install and removes nothing else. The uninstall takes every item of ours and ends with the list of what is left (BD-089). Never run the real install on a development PC. |
| `test-firmware.ps1` | Called by `test-dryrun.ps1` under 5.1, inside a scratch folder. Both download hosts answer. A real download of the 8 firmware files and `LICENSE.amdgpu`, with each SHA256 checked. The same from a folder (`-FirmwareDir`), and the refusal of a file whose SHA256 is not the pinned one. Installs nothing. |
| `test-registry-defaults.ps1` | Called by `test-dryrun.ps1` under 5.1. The upgrade rule for the registry defaults (new, unchanged, new default over a value the previous installer wrote, a tester's value kept, command line, installer-owned). The driver's own safety closures (BD-069). A repair reopens them and clears the record after the write, and another install keeps them and reports them. A reason the table does not name still counts in a durable record, and a value the tester set by hand stays kept. The `Release\AppliedDefaults` round trip, and a write and read-back in the scratch key `HKCU:\Software\amdgpu-wddm-installer-test`, removed at the end. |
| `test-session-checks.ps1` | Called by `test-dryrun.ps1` and by `tools/quality/quick.ps1` under 5.1 (BD-060). The driver-set staging call and restart receipt (BD-152), refusal of `Reboot` in new display INFs and reading of old rollback records. The pnputil outcomes 3010 / 0 / 259 (only what the exit code establishes, and no installer function for the KMD's BD-059 session marker). The install inputs that the argument-free run after a restart takes from the state. The cases are an offline fresh install, an upgrade and both resume phases. Also the resumed run's own arguments, another package version, the clear at completion and a tester.10 state. The `resume` action. The DWM baseline (`dwm-session.ps1`, files under `-WorkRoot` only): one whole record per boot, session and logon. A record with a missing or malformed field is ignored and replaced by the next recording. A replacement only when another instance than the recorded one runs, unknown history without a record, the upgrade's before/after observation. Also a read-only reading of this computer's own session. BD-080: the plan of the two logon tasks (`common.ps1` `Get-LogonTaskPlan`) against its rules (`Test-LogonTaskPlan`), with eleven negative controls. The installer's registration is read from the source. The two scripts behind the tasks hold one poll function for the headless and the windowed run. The window script touches neither the driver nor the registry. |
| `test-start-record.ps1` | Called by `test-dryrun.ps1` under 5.1 and by `tools/quality/quick.ps1`. It runs the readers of the KMD's start record (BD-122, `StartRecord` in the driver state store, `StateV2\Generations\<Active>\Data\StartRecord`) over its fixtures. Each fixture is written in an in-memory typed record store and read back through the reader that `start-confirm.ps1` and the installer use. Two fixtures are a step failure and the boot-loop guard's refusal. The others are a start that reached a started device after a failure, a record an earlier boot left, and one written now. One more is the record of the field report 20261011T222253Z. This boot's own start time must not disown it. The last two are a stop record of the same layout, and no record at all (a KMD before 0.7.216.30). The test also runs the extraction that the installer's `verify` step performs on the probe's output. Its last section holds both readers to their source rules. The driver's own half of BD-122 is `driver/kmd/test/run_start_record.ps1`. |
| `test-diagnostics.ps1` | Called by `test-dryrun.ps1` under 5.1 and by `tools/quality/quick.ps1`. It runs the installer's automatic diagnostics of a driver start that did not pass (`installer/diagnostics.ps1`). The field report 20261011T222253Z is the first fixture. Its readings must come out as "start failure, collect": problem code `CM_PROB_FAILED_POST_START`, status `Error`, the start record of that boot, no start-health reading, `LastStage` 79. A started driver must come out as no failure. Then every hard signal on its own. Then the `setupapi.dev.log` section picker, the driver's log folder, and the 20 s and 4 MiB bounds. Then the whole file, written from records in a scratch key of `HKCU` that the test removes again. The last section holds `install.ps1`, `engine.ps1` and the console route to their part of the contract. |
| `test-engine-units.ps1` | Called by `test-dryrun.ps1` under 5.1. The RunOnce command line, and the continuation closure and its command (setup window, or Windows PowerShell with `install.ps1 -HoldWindow`). The command is run for real from folders with spaces and cmd metacharacters. The kept repair set (each set against its own manifest's firmware). The running-release witness writer under the engine lock, the compatibility record, the restart-boundary decision, the mutation record and the job object's child closure. The removal plans of BD-089: where each file of a manifest lands. Also the files of the installed release that a new one does not install, and which of our driver-store packages an install removes. The Microsoft Visual C++ runtime step: the version decision over readings of the three `System32` files. The SHA-256 and signature check of Microsoft's own installer, with stand-in signature readings. A changed hash, a signature that is not Valid, an unsigned file and another signer are each refused. The meaning of every exit code with 1603, 1618, 5 and a crash as negative controls. |
| `test-driver-store-locale.ps1` | Tests driver inventory, removal and failed reads with synthetic responses in five cultures. Called by `test-dryrun.ps1`. |
| `test-driver-owner.ps1` | Called by `test-dryrun.ps1` and by `tools/quality/quick.ps1` under 5.1. It checks whose driver package an adapter uses (`installer\driver-owner.ps1`): ours, one of Windows, one of another program, or not known. The cases are in `test-driver-owner-cases.json`, which the test of the control application reads too. It runs the statements of the preflight, of the verification and of a rollback on made-up answers. Dry runs of `uninstall.ps1` leave a foreign driver, its service and its settings alone. They stop before the first step when a reading fails. |
| `test-boot-locale.ps1` | Tests numeric BCD and BitLocker queries and the boot change with fake providers in five cultures. The first part is the BitLocker plan the installer makes for itself. It suspends BitLocker for the restarts it needs. It does nothing when BitLocker is off or already suspended, and it proceeds when the state cannot be read. A suspension that cannot be verified must stop the run before the boot options are touched. The last part holds `install.ps1` to the rule that it asks no confirmation question at all. Called by `test-dryrun.ps1`. |
| `test-efi-stage.ps1` | Called by `test-dryrun.ps1` under 5.1, inside a scratch folder (`-WorkRoot`). It tests the EFI stage management of `installer\EfiStage.cs` and `installer\efi-stage.ps1`. The fakes are ESP folders, `bcdedit`, the UEFI variables, the TPM witness and the BitLocker state. The live stage signature verifier runs as `install.ps1` makes it, and only `Get-AuthenticodeSignature` is replaced. The fake `bcdedit` also writes the identifier label and the headings in other languages. A collaborator that throws must give a refusal and no write. In the phase-2 block of `install.ps1`, an exception of the EFI step must give a warning, and the install continues (BD-513). It does not touch the real ESP, the BCD store or the firmware variables. |
| `test-engine-events.ps1` | G-EVT and G-STAGE: plan and dry runs with `-Gui`, and every event line and the terminal result against the contract (`docs/gui/interfaces-setup.md`). Also the deadline and the child-process closure (section 10), and the footprint unchanged. |
| `test-offline.ps1` | G-OFF: `prepare-offline.ps1` builds a prepared folder. Install dry runs from it and from a kept repair set with every download failing as if offline. A missing or changed firmware file is refused before any change. |
| `test-wow64.ps1` | Called by `test-dryrun.ps1` under 5.1 (BD-064). Every image under `payload\wow64` and `payload\syswow64` is x86 and every other payload image x64, and the x86 entry points are exported undecorated. The `manifest.json` install paths. The 32-bit registration check of `verify` (`Test-WowRegistration`) against the scratch key `HKCU:\Software\amdgpu-wddm-installer-test-wow` and files under `-WorkRoot`, both removed at the end. |
| `test-opengl-icd.ps1` | Called by `test-dryrun.ps1` under 5.1 (BD-076). It checks the release switch `opengl_icd` of `manifest.json`. That includes the architecture list and the refusals of a malformed list. It checks the values the installer writes into the GPU software key. There are three per architecture of the list. For x64 they are `OpenGLDriverName`, `OpenGLVersion` and `OpenGLFlags`. For x86 they are the three `Wow` names. This release lists x64 alone, so the test holds both lists. It checks that an x64 list writes the three x64 values and no `Wow` value. It checks that a list of both writes all six. It checks the ICD file of each architecture of the list: the machine and the `Drv` entry points. It checks the restore plan of the uninstaller: restore, remove and keep. It checks the step of an install whose list is shorter than the registration on the computer. The scratch key `HKCU:\Software\amdgpu-wddm-installer-test-gl` and a folder under `%TEMP%` are removed at the end. With `-Package` it also checks the ICD files of that package. |
| `test-filesafe.ps1` | Called by `test-dryrun.ps1` under 5.1, inside a scratch folder. Cases: equal-SHA256 skip, replacement of a file in use by rename, a re-run over a partial install, and the failed-step message with its re-run hint. |
| `test-mesa-temp-cleanup-installer.ps1` | Called by `tools/quality/quick.ps1` under 5.1 (BD-211), inside a scratch folder. It checks which `MEMxxxx.TMP` files `installer\mesa-temp-cleanup.ps1` removes: the right name and older than a day. A file that is open or read-only stays. |
| `test-marker-guard.ps1`, `marker_guard.py`, `marker-guard-sources.json` | Gate (build): no fix lost its comment on the way into this release. See "Marker guard" below. |
| `test-winsys-lines.ps1`, `marker_guard.py lines`, `winsys-lines.json`, `test_winsys_lines.py` | Gate (build, quick): no fix marker is on one RADV WDDM line and not on the other (BD-204). See "Both lines" below. |
| `test-kmd-compile.ps1` | Gate (build): `driver\kmd\build.ps1 -CompileOnly` against the WDK in `<BC250_ROOT>\toolchain\nuget`, so a release is never cut from kernel sources that do not compile. The same compile is the `kmd-compile` check of `tools\quality\quick.ps1`, which until 0.7.213 only exported the compile commands. |

```
pwsh -File tools\release\new-release-cert.ps1                 # once
pwsh -File tools\win\amdgpu_wddm_setup\build.ps1 -Out <setup build folder>   # the setup window; its build is its gate
pwsh -File tools\release\build-release.ps1 -SetupApp <setup build folder> [-RebuildCheck]   # the control app comes from its release-sources.json rows
pwsh -File tools\release\test-dryrun.ps1 -Package <BC250_ROOT>\scratch\release\out\amdgpu-wddm-tester-<version>
```

The gates of `build-release.ps1` read this repository as it is on disk, and the package names its commit. So the
script refuses a tree with uncommitted or untracked files, and it stops when the tree changes before the quality
suite or while the suite runs (`TreeState.psm1`, BD-263). A lab candidate (`-NoProvenance`) can start from a dirty
tree, but that tree must not change either. `<Out>\quality-tree.json` records the commit and the uncommitted entries
that the gates read.

`-Package` of `test-dryrun.ps1`, `test-offline.ps1` and `test-engine-events.ps1` takes the folder the zip unpacks
to, as above, or the package root `files\` under it: each script takes the one that holds `manifest.json`. Their
scratch folder lands beside the unpacked release, never inside it.

v0 ships the binaries as they run on the lab. For tester.11 that is KMD 0.7.200.1 re-signed with the code unchanged, and INF DriverVer 0.7.200.100 plus the INF `Reboot` directive. That DriverVer outranks every lab build of 0.7.200 and makes the bound package identifiable. The desktop is on the GPU route with DwmForceCpu 0, gated by RequireKmdSwitches. A rebuild from
the exact commits with `/Brepro` is planned for v1. Install paths differ from the lab's: everything under
`%ProgramFiles%\amdgpu-wddm`. Legacy releases read firmware from `C:\BC250\firmware`.

BD-152 moves firmware into the signed Driver Store package. The public ZIP keeps
the INF and catalog but omits the binaries. Before staging, the installer checks
their sizes, hashes and catalog membership in a protected private directory.
Offline installs use `-FirmwareDir`. Old repair sets retain their old load path.

v1 items: reproducible rebuild of every component. The control application edits the D3D11 allowlist. The
.sys file version matches the INF DriverVer (the release re-stamps only the INF: 0.7.200.100 against the file's
0.7.200.1). Done for tester.11 (KMD 5116c058 = 0aec4c58 + the DPM warm zone, with the INF strings of 1fccb978). The adapter string is "BC-250 GPU (amdgpu-wddm)" (it was
"BC-250 GPU (bc250kmd, display-only, lab build)") and the INF Provider is "amdgpu-wddm" (it was "BC-250 lab (D-Ogi)").

Release identity of the driver package (BD-150). Windows names a driver package by its INF. If a new INF is byte for
byte the INF of an installed package, pnputil keeps the installed package and its bc250kmd.sys. If two packages have
the same DriverVer date and version, PnP keeps the installed one. 29v2 hit both cases and ran the old KMD, and its
`verify` passed on the version alone. The build now prevents this:

- `release-sources.json` gives the DriverVer date (`driver_date`) and the release it replaces (`supersedes`). The
  build stops when the new DriverVer does not rank above it: a later date, or a higher version on the same date.
- The packaged INF has one comment line under DriverVer with the release and the SHA256 of the signed bc250kmd.sys.
  So two different KMDs never have the same INF.
- After pnputil, the installer reads the disk. The driver store must have the bc250kmd.sys of the package, and the
  service image of the next start must be that file. If not, the install stops and gives the reason.
- `verify` has the check `driver image`: the loaded bc250kmd.sys against the SHA256 in the manifest.

Driver-store queries use `Get-WindowsDriver -Online` objects, including staged packages.
No removal decision uses translated `pnputil` labels (issue #35).
An unreadable inventory prevents removal. Failed deletion or an unverified empty store
keeps the driver files and service for a retry. Install cleanup keeps the bound and rollback packages.
BCD and BitLocker queries use Boolean or numeric provider fields. Unknown BitLocker protection requires
the recovery-key or suspension decision before a boot change. Suspension must read back as suspended.
The locale tests use en-US, pl-PL, es-ES, ja-JP and ko-KR synthetic inputs.
They do not replace acceptance on Windows installations with those languages.

No device restart and no DWM restart under a running desktop (BD-060): WinUI pointer-input loss after the desktop
compositor (DWM) is stopped and restarted reproduces on this Windows build (22631) also with Microsoft Basic
Display. Restarting Windows recovers (sign-out is not verified).
New packages use `DiInstallDriverW` with `DIIRFLAG_INSTALL_AS_SET` (BD-152). The build and installer refuse
`Reboot` in the display INF. The API stages the directory's single KMD package, then Windows activates it at
shutdown. The installer saves the INF hash and boot identity before its automatic restart. A continuation in
the same boot requests that restart. After a new boot it checks the service and Driver Store image hashes before
writing the GPU software key. A failed binding stops installation instead of restarting again.
Windows installs the activated set only on a device that it is the best match for, and `DIIRFLAG_FORCE_INF` has
no effect together with `DIIRFLAG_INSTALL_AS_SET`. Our packages have the same signer and hardware ID, so the
DriverVer date and then its version decide, and a tie keeps the installed package (BD-227). The preflight check
`driver package rank` (`driver-rank.*`) therefore refuses a package whose INF differs from the INF of the bound
package of ours and does not rank above it, before any change. Without this check, the state handoff freezes the
settings for a KMD that Windows does not install, and the old KMD does not start after the restart. `-Force` does
not skip this check. The installer does not force the binding: that changes the driver of a running display device
(BD-060). The remedy is `uninstall.cmd`, a restart, and the install again.

Another program can install its own build of this driver under our service name.
So the service name does not tell whose driver an adapter uses.
`installer\driver-owner.ps1` reads the original INF name and the provider of the package.
It gives one of four answers: ours, a driver of Windows or none, a foreign package, or not known.
A failed reading is never the same as "no driver".
The preflight check `driver in use` (`driver-owner.*`) gives a warning for a foreign package, because setup replaces it.
It refuses when the reading fails.
It also refuses when a foreign package came after a person saw the plan screen or started the installation.
A rollback to an older release replaces our own package only.
`uninstall.ps1` stops before its first change when the reading fails.
A file is ours when it is in the install root or in the driver store folder of a package that the uninstaller removes.
When the service starts another file, the uninstaller removes our packages and files.
It keeps the service, the settings of the driver, the firmware folder, the audio interrupt setting and test signing.
It does the same for our package of another board, which it does not remove.
It does not stop an adapter that keeps its driver, and it does not archive its state.

The current sequence requires two automatic restarts: driver activation, then configuration. Test signing adds
one when it is not active. The GUI plan and BitLocker suspension count these restarts. After each sign-in the
saved continuation resumes without another install decision. `-NoReboot` explicitly defers the restart. Dry runs
never request one. Migrating graphics registrations into the signed INF is separate work needed to remove the
configuration restart. The inputs (`-FirmwareDir`, `-DpmMaxMHz`, `-CuMode`, `-NoControlApp`, `-NoReboot`, `-Force`)
stay in the install state until configuration completes. The final `verify` also checks the loaded KMD image.
The transport follows [DiInstallDriverW](https://learn.microsoft.com/en-us/windows/win32/api/newdev/nf-newdev-diinstalldriverw)
and SDK 10.0.26100 `newdev.h`. API success alone does not establish which driver is bound.

A newer package started over an older one's unfinished phase 1 takes the installation over: the state
names it from then on (its inputs come back after its own restarts), test signing is still finished first, and the
run after the test-signing restart is the newer package's (RunOnce armed again). `-Repair` is one of the inputs that
come back, because a repair reopens the driver's own closures (below). The installer never changes the KMD's BD-059
session marker. The control application (INSTALL.md) or a repair install opens a closed GPU desktop path again.

The driver's own safety closures (BD-069): the KMD writes a release default away itself after a start it must not
repeat, and records that act next to the value (`InteropClosedReason` for `EnableGpuPresentBlit` and
`EnableCddDwmInterop`, `DpmClosedReason` 3, 4 or 8 for `DpmMode`, `CuModeClosedReason` for a `CuMode` back at 24).
`common.ps1` `$script:DriverClosures` holds the
value each closure writes, its record and its reason words. A value at the closure value with its record is the
driver's act: `install.cmd -Repair` writes the release default again and clears the record (decision `reopened`),
every other install keeps it and reports it with its remedy (decision `driver-closed`), and a value the tester set
by hand, with no record, stays `kept` as before. The write comes first and the clear after it, so a write that
fails leaves the record where it is and the next install still reads the closure. Only the `-Repair` switch reopens
a closure. The automatic `repair` action of an unfinished phase does not, because nobody asked for the closure to go
and the cause may still be there. The reason code stays in the installer's log. The window and the tester's report
get the act in plain words.

Only the driver writes a record of its own, so any reason in one is the driver's act (`any_reason` in the table), and
a reason the table does not name is reported by its number. A new reason in a later driver therefore stays a closure
instead of reading as a setting of the tester.

Both records outlive the boot that wrote them, so a closure is read as the driver's act at every later install until
somebody asks for the value back (`DpmClosedReason` from KMD 0.7.208.1). A driver
before 0.7.208.1 writes no `DpmClosedReason`, so `DpmMode` is read through `DpmLastReason` instead (`legacy_record`
in the table). That one is the reason of the last start, and a start that reads `DpmMode` 0 writes 1 (not-requested)
over it, so it names the fallback only inside the boot that wrote it. There only 3, 4 and 8 count as a closure, and
a durable record with nothing in it is read through the legacy one. One start later the installer keeps such a
driver's 0 and reports it as the tester's value. A repair clears no legacy record, because the next start writes it
again anyway (`docs/design/dpm.md`).

`CuMode` has no legacy record (KMD 0.7.216.62, BD-077). Its release default is 40 graphics cores, and the driver
writes 24 with `CuModeClosedReason` when a start with 40 is never confirmed or does not hold in the hardware, so an
unconfirmed start cannot hold a tester at 24 cores through every later upgrade. `CuModeLastReason` could not carry
that record: every start rewrites it, and the reasons of a fallback are not the driver's alone, because a tester's
own 24 start whose stock restore does not read back writes 9 (restore-failed) there as well. A driver that writes no
`CuModeClosedReason` therefore keeps its 24 as the tester's own value, which is the safe side here: reading it as a
closure would take a chosen 24 away, and a tester whose 24 came from an older driver's fallback gets 40 back with
`install.cmd -Repair` or on the Graphics page of the control application (`docs/design/cu-mode.md`).

A value named on the command line takes the record with it (`clear`), whichever number the tester chose. The
switch is their word about that very value, so the driver's record of its own fallback is stale. `CuMode` is the
only closure with a switch that can write the closed value: without this rule `install.cmd -CuMode 24` over a
closure left the record behind, and every install after it reported the tester's own 24 as a step back of the
driver and offered a repair that takes it away. The Graphics page of the control application does the same for
its own choice of "Standard (24)": it writes `CuMode = 24` and removes the record.

The KMD's own INF stays without `Reboot`, because the lab's deployment kits
restart the device in place. Uninstall still moves the GPU to Microsoft Basic Display Adapter at once and asks for a
restart. Install records the session's DWM (process ID and creation time) before the driver package, right after it
(before the restart-pending branch) and at the end of phase 2, each with its boot, in `dwm_observations` in
`state.json` (last 12). The device outcome after the package is a separate field: a device-loss event and a DWM
process restart are separate observations. The `start-confirm` task records the session's DWM once per logon in
`%ProgramData%\amdgpu-wddm\dwm-baseline.json` (boot, session and logon time. Last 16 records. A record with a missing
or malformed field does not count and the next recording replaces it. `installer/dwm-session.ps1`, also in
`payload\tools`). `verify.cmd` reports `DWM restarted in this session` as a
warning only when it sees another instance than the recorded one, passes when the recorded one runs, and says
`unknown history` without a record. No time heuristic. The warning helps to attribute a failure, never replaces a bug
report.

At the end of each run, the logon `start-confirm` task writes `%ProgramData%\amdgpu-wddm\start-confirm-run.json`: the
BootId of the boot (the same reading as the KMD records), the time, the exit code and the reason. The file is
replaced in one rename. While `verify.cmd` waits for the task of this boot, it compares the BootId in that file with
the BootId of this boot. The comparison counts only when both BootIds come from the shared page
(KUSER_SHARED_DATA). The registry copy can lag by one boot (BD-130), so a registry reading uses the wall-clock rule.
The file holds only the last run, so an earlier boot can match only if the new boot has the same BootId as that run.
The wall-clock rule (`LastRunTime` at or after `LastBootUpTime`) is the fallback when the file
is missing or names another boot, because a clock step after the boot can make the run of this boot look older than
the boot (BD-335). The file only ends the wait. The verdict still comes from the task result and the KMD readings. The
startup task does not write the file. Uninstall removes it.

Registry defaults: `installer/registry-defaults.json` is the one table. `install.ps1` applies it and
`build-release.ps1` copies its `defaults` object into `manifest.json`, where the control application's reset reads
it. An upgrade writes a default only where the value is absent or still equal to what the previous installer wrote
(`Release\AppliedDefaults`. `legacy_applied` for tester.1 to tester.7, which kept no record), so a tester's own
settings stay. Installer-owned and always written: the paths into the install root (`CpuUmdPath`, `GpuUmdPath` and the
x86 router's `CpuUmdPathWow`, `GpuUmdPathWow`), the graphics registration (`UserModeDriverName`, `VulkanDriverName`, the
Khronos entry, and their 32-bit counterparts `UserModeDriverNameWow`, `VulkanDriverNameWow`, the WOW6432Node Khronos entry), `UnconfirmedStarts` and the
`Release` key. When a default changes, edit `defaults` only. `legacy_applied` stays as tester.7 wrote it.

install.ps1 exit codes: 0 done (or already installed and verified, or a restart asked for), 2 refused (preflight, or
no administrator rights in a setup-window run), 3 verification failed, 4 not confirmed, 5 test signing not active,
6 a step failed (run again), 7 `verify` before the pending restart, 8 stopped at a safe point (cancelled, or past `-DeadlineUtc`),
9 another install action holds the engine lock, 10 handed to an elevated window.

Setup window and engine (`docs/gui/interfaces-setup.md`): the setup window runs `install.ps1` with `-Gui`
(events and a terminal result bound to its invocation id, cancel at safe points, no prompts) and `-Plan` (read only:
checks, decision, settings-impact plan). Restarts are planned, never forced: on the command line `install.ps1` asks
"Restart now?" and then asks Windows for a normal restart (ExitWindowsEx with a planned reason. Programs may keep
unsaved work). The setup window asks the same in its own words. Each install stages a continuation closure (the whole
package and its firmware folder) in the installer's state folder. RunOnce runs the closure's setup window with
`--continue`, or, for a command-line run, Windows PowerShell directly with the closure's `installer\install.ps1
-HoldWindow -LogonContinuation` (no cmd.exe, so a folder such as `C:\AMD&GPU` is safe). After completion the closure stays as the repair
set (this release and the previous one) and `Release\RepairSetup` names its setup window. `prepare-offline.cmd` makes a
folder with the package and the firmware for a BC-250 without internet. `build-release.ps1` writes `compatibility.json`
(engine contract, the INF `Reboot` directive, firmware list, settings table schema, the continuation) and refuses a
package whose record does not pass the check. It takes the release notes from `docs/testing/release-notes/<version>.md`
(sections New, Fixed, Known issues, Settings affected required) as `RELEASE-NOTES.md`. Lines written before the release
that carries them wait in `docs/testing/release-notes/pending/`, under those same four headings. Fold each file into
`<version>.md` and remove the file before a release build: nothing else reads that folder, so lines left there
reach no tester. `build-release.ps1` names every file still waiting. `verify` and the `start-confirm` task write the
running-release witness `%ProgramData%\amdgpu-wddm\installer\running-release.json` (the loaded KMD image, its reply
and the boot).

`build-release.ps1` and `test-dryrun.ps1` need PowerShell 7 (`headless.ps1` starts every child process without a
window, with stdin closed and a time bound). The installer itself is Windows PowerShell 5.1.

## Marker guard

A fix or an optimisation in this project leaves a comment with its id (`BD-075`, `C50`, `K184`, `M779`, `E52`, or a
`TODO`/`FIXME`). A train merge or a rebase can drop such a comment together with the code it explains, and the host
tests of the losing side go with it, so nothing else in the gate set notices. `marker_guard.py` takes every anchored
comment of every revision in `marker-guard-sources.json`, together with the code that follows it, and looks for it in
the release head:

| Finding | Meaning | Effect |
|---|---|---|
| `GONE` | an id occurs fewer times in a file of the head than in that file of a source, and the file did not just move. Thus a fix or its explanation was dropped (a merge took the other side, a rebase lost a hunk) | fails the gate and the release build |
| `REWORDED` | the anchored comment line is not in the head verbatim, but the id is still in the file as often as before. This is usually a rewrap or a deliberate update | printed |
| `CHANGED` | the comment is there, and the code right after it matches no source's version: a merge result nobody wrote | printed, and the release review reads it |

`marker-guard-sources.json` names each source by its commit, never by a branch: another workflow removes a branch and
would take the gate with it, and the commit is what was merged. A wagon gets its row in the commit that merges it into
the release set. An id the head drops on purpose goes into `marker-guard-accept.txt`, one line per decision
(`<id> <path> <reason>`). Without that file the gate runs with no exceptions. The fork repositories take the same run
with `--paths src`. One run over `driver` and `tools` takes about 15 s.

## Both lines

The release builds its Vulkan ICDs from more than one Mesa line. The system ICD (`vulkan_radeon.dll`) and the hosted
ICD of the D3D11 and D3D12 shells (`amdgpu_wddm_radv.dll`) have their own lines. A fix can reach one line and not
the other. The marker guard follows one line, so it does not see this (BD-204).

`marker_guard.py lines` reads the commit that `release-sources.json` pins for the payload path of each line in
`winsys-lines.json`. A marker is a BD id in a comment under the paths of the config. A BD id in the subject of a commit
since the merge base of the pair is also a marker, when that commit touches those paths. For each pair of lines,
the gate lists every marker that one line has and the other line does not have:

| Finding | Meaning | Effect |
|---|---|---|
| `FAIL` | no entry of `accept` matches the difference | fails the gate and the release build |
| `EQUIVALENT` | the other line has the fix under another name, and the entry names its commits | printed. A commit that is not in that line fails. |
| `EQUIVALENT` | the other line has the same fix with a different name. Each commit of the entry must be in that line. | printed, fails when a commit is missing |
| `OPEN` | the entry has the kind `open`: known drift that is not ported yet | printed on each run |
| `STALE` | an entry matches no difference now. The fix is on both lines, or the marker is gone. | fails until the entry is removed |

A named fix in `both_lines` must match its pattern under its path on each line. `test-winsys-lines.ps1` runs the
gate in `build-release.ps1` on the sources of the package. `quick.ps1` runs it as `winsys-lines` when the workspace
has `mesa-wddm`, and runs the controls of `test_winsys_lines.py` as `winsys-lines-controls`. The first config pairs
the system line and the hosted line. The wow64 and desktop lines are not paired yet.

## Provenance

Each `files` entry of `release-sources.json` records where its bytes come from. `provenance.py` reads that record,
and the release build fails when the record does not agree with the files. The reasons and the measurements are in
`docs/archive/design/reproducible-builds.md`.

| Field | Content |
|---|---|
| `built_from` with `recipe` | `repo`, `commit`, `recipe`, `args` and `output`: a build of that commit by that recipe of this repository at `recipe_commit` (default: `commit`). `inputs` names the other trees that the recipe reads. `unsigned_output` names the image before the signature. |
| `built_from` with `path` | `repo`, `commit` and `path`: a data file, the blob at that path as a checkout writes it. |
| `third_party` | `url`, `version` and `sha256`. A file from an archive also has `archive_sha256` and `archive_path`. |
| `sha256` | The hash of the source file. A file that the release signs again also has `unsigned_sha256` and `authenticode_sha256`. `unsigned_sha256` is the image before the signature. `authenticode_sha256` is the digest the packaged copy is compared by. A file that travels unchanged has neither, so its packaged copy is compared byte for byte. |
| `unverified` | Why no rebuild gave these bytes. The gate accepts this text in place of a matching rebuild and prints the count of such entries. |
| `release_edits` | What `build-release.ps1` changes in the packaged copy. Only the INF has it. |

`repositories` gives each repository name its URL, its local checkouts under `BC250_ROOT` and the repositories of
its submodules. `recipe_repository` is the name of this repository in that table. An argument of a recipe can hold
a placeholder: `{src}`, `{out}`, `{tmp}`, `{root}`, `{input:<name>}`, `{payload:<package path>}` or `{tool:<name>}`.
`{tmp}` is the temporary directory of the build (the `-Temp` of a recipe), so that parallel builds share no TEMP.

`build-release.ps1` runs `provenance.py check` two times. The check uses no network and builds nothing.

1. After the copy step, the check reads the sources. Every payload entry must have `built_from` or `third_party`.
   Every commit that an entry names must be in a local checkout. A remote-tracking branch of a remote with the URL of
   that repository must contain the commit (`git branch -r --contains`). The recipe must exist at its commit. Each
   source file must have its recorded hash. A data file must be its blob, byte for byte.
2. In the gates step, the check also reads the package (`--package`). Each packaged copy must be its source. A
   re-signed file must have the recorded Authenticode digest. Only an entry with `release_edits` can differ. With
   `--package-version`, a PE file must be its source with the version resource of that release, and an M14C record
   must be its source with the hashes of the stamped engine and ICD. The check makes each stamp again and compares
   the bytes, or the Authenticode digest when the release signed the file after the stamp (see "Version resources").

`-RebuildCheck` also runs `rebuild-check.ps1`, which is slow and therefore off by default. That script builds each
`built_from` entry again from its commit, in temporary work trees under `scratch\repro-builds\rb`. It compares the
hashes and writes `rebuild-check.json` into the output folder. When an entry does not match, its build directory
keeps the `build-*.log` files, so you can read the log path in the `FAIL` line. Run it alone like this:

```
pwsh -File tools\release\rebuild-check.ps1 -Plan                        # the builds and their arguments, no build
pwsh -File tools\release\rebuild-check.ps1 -Path payload/kmd/bc250kmd.sys
pwsh -File tools\release\rebuild-check.ps1 -Twice -IncludeUnverified    # two builds each: the determinism measurement
```

When a rebuild gives the bytes of an `unverified` entry, the script reports it. Remove the `unverified` field in
the same commit that records the result.

## Release set builds

`build-release-set.ps1` builds the components of a release set with one command. Its input is the pins of one release,
`pins\<version>.json`: the version, one commit for each repository, and each row that stays at another commit, with the
reason. All other facts are in `release-recipe.json`, the one recipe of every release. `release_recipe.py` composes the
release manifest from the two, one time for each run, into `<Out>\release-manifest.json`. The pins name the digest of
their recipe. When the recipe changes, the pins of an older release do not compose with it. Build an old release from
the checkout of its own time.

The contract of the manifest is `release-manifest.schema.json`. The manifest has one row for each component
build: the repository and the commit, the recipe of this repository and its arguments, the flavour, the
architecture, the compiler, and the files of the build with the package path of each. `build_release_set.py` reads the
manifest, makes the plan and runs the gates. The script runs the builds.

The gates run before the first build, and one failed gate stops the release set:

| Gate | Passes when |
|---|---|
| `commits` | Each commit is in a checkout: the commit of each build and recipe, of each pinned input, and of each submodule that `repositories` maps. Each path that an input takes is in its commit. |
| `published` | A remote-tracking branch of the repository URL holds each of these commits. `-AllowUnpushed` changes a failure to a warning, for a local dry run. |
| `attribution` | No commit names an AI agent or model as author, committer or co-author, or in its message. No message quotes the repository owner or gives a rule as the owner's with a date (the pattern of the push gate). Such a message in a commit that the fork already holds gives a warning only, because published history stays as it is. The scan starts after the `base` of the repository or row, which is the commit of the previous release, and ends at the pinned commit. A repository can name the `upstream` commit that its fork line merged, with the upstream URL. Then the scan does not read the commits that this commit reaches. They are the upstream project's history, with its own authors and trailers, and the push gate admits them the same way. The report gives their number. A remote of that URL must hold the commit, and the URL must not be the fork's own URL. The check reads the remotes and remote-tracking branches of the checkout, offline. It trusts the reviewed upstream URL and the release workflow, and it does not authenticate the remote. The upstream entry also names `fork_identities`, the reviewed list of the fork's own commit emails. The project sends no commit upstream. Thus a left-out commit with one of these emails as author or committer fails the gate. Some model names are also words: Opus, Sonnet, Haiku, Fable. In a message line, such a name is a hit only in an attribution context. A trailer line (`...-by:`) is such a context. A line that names the vendor or its product is one too, and so is a line with an authorship phrase (`written by`, `generated with` and similar phrases). In the author and committer fields, these names are always a hit. The gate checks these patterns. It does not find every way to state authorship in prose. |
| `compiler` | Each row names its compiler, and the policy allows it. User mode builds with clang-cl, or with msvc and a `compiler_reason`. The kernel driver builds with msvc. When the recipe has a `-Compiler` parameter, the arguments must give the same compiler. No argument has `-march=znver2`. |
| `size` | The size guard (`scratch\cleanup-250\size-guard.py`) reports the workspace under its warning lines. |
| `host` | Always passes. It gives a warning when the compiler processes of other builds run on this PC. |

The builds run in parallel, in their own processes. Each build takes one slot or more of `-MaxParallel` (default 3),
and its `{jobs}` is its slots multiplied by the logical processors divided by `-MaxParallel`. A build starts only when
its `disk_peak_gb` fits under the warning lines of the size guard. The script adds the peaks of the builds that run
to the last measurement, and it measures again when that measurement is older than `-GuardMaxAge`. Each build has its
own directory `<Work>\<row id>` (default `Work` is `scratch\repro-builds\bt`: short, for the deep paths of Mesa) and
its own TEMP. Its tree is a work tree of the commit, a clone (`tree: clone`, for a build that writes `git describe`
into its image), or one shared work tree of the commit (`tree: shared`). A shared work tree must be clean when the
build ends. When a build ends, its outputs and the PDB of each image go to `<Out>\artifacts\<flavour>\<row id>`,
its tree is removed, and its logs stay in `<Out>\logs\<row id>`. A failed build fails the release set. Then no new build
starts, unless `-KeepGoing` is given. A build that reads the outputs of a failed build never starts.
`-Keep` keeps the trees, and they stay registered as git work trees. Before its first tree, a run removes each
registration under its own `-Work` whose folder is gone. It does not remove a locked registration or the registration
of another folder, so the trees of other lanes stay. A kept shared tree is removed when it is clean, also with its
submodules (BD-264).

The `tests` of a row are its host tests. They run on the output of the build before its tree is removed. The numbers
of their summary lines go into the report.

The script writes these files into `-Out`:

| File | Content |
|---|---|
| `release-manifest.json`, `release-manifest-receipt.json` | The manifest of this run, and the SHA-256 of the recipe, of the pins and of the manifest. |
| `release-sources.rows.json` | A `release-sources.json` row for each output, and the PDB and the image digest of each output. |
| `release-sources.json` | Only with `-MergeInto <file>`: a copy of that file, with these rows in place of the old rows. Give it to `build-release.ps1`, with `-BuildRecords <Out>\artifacts`. |
| `release-report.json` | Each gate, build, test and time. |

```
pwsh -File tools\release\build-release-set.ps1 -Pins tools\release\pins\<version>.json -Out <dir> -Plan
pwsh -File tools\release\build-release-set.ps1 -Pins tools\release\pins\<version>.json -Out <dir> -Compare <release-sources.json>
pwsh -File tools\release\build-release-set.ps1 -Pins tools\release\pins\<version>.json -Out <dir> -Only hosted-*
```

`-Plan` prints the gates and each build with its command line, and builds nothing. `-Only` builds only the rows that
it names (ids or wildcards). The other rows keep the artifacts of the last run in `-Out`, if the manifest row did not
change. A row that changed only in its recipe commit keeps its artifact when the directory of its recipe is the same
at the two commits (`git diff`). The plan prints the two commits, and the rows give the commit that
built the artifact. A run that stops before a build starts writes a report that keeps the earlier builds: the kept
rows, and the earlier build of each row that it did not build (`carried`). Thus a failed gate does not make the next
run build every row again (BD-244). `-KeepFrom <dir>` takes the builds of another `-Out`, for example an earlier
round, for the rows that `-Only` does not name and that `-Out` has no build of. The same rules apply. The tool checks
the SHA-256 of each file at the source, copies the files into `<Out>\artifacts` and checks the copies before the
first build. `-Compare` compares the rows with a `release-sources.json`. Each output of a row that claims a deterministic
build must have the same bytes, or the same image without its signature. `-Out` must be under `BC250_ROOT`, because
a row names its source relative to that root.

### From the release set to the packages

A tester release has four steps. `build-release-set.ps1` does the first three, and `check-release-assets.ps1`
checks the fourth:

1. Build and register. `-Register` writes the rows into `tools\release\release-sources.json` of the tree that runs
   the tool. A D3D11 deployment record (`amdgpu_wddm_d3d11.config`) holds the SHA-256 of its engine and its ICD. When
   one of the two changed, the step writes a new record with the new hashes into `<Out>\configs`. The first 68 bytes
   (the header and the capability words) do not change, and the step does not measure them again.
2. Commit and push `tools\release\release-sources.json`.
3. Package. `-Package -From <Out>` refuses a tree that is not clean or not pushed. It also refuses a row of `<Out>`
   that the registered file does not hold with the same source and SHA-256. For each flavour it builds the setup
   window and copies the router inputs of the quality gates. Then it runs `build-release.ps1` with
   `-BuildRecords <Out>\artifacts`. The release flavour also writes the submission CAB. The packages go to
   `<Out>\package\<flavour>`, and their hashes go to `<Out>\package-report.json`.
   Each step refuses an output of an earlier round in `<Out>`. Before the first step, the tool names all of these
   outputs in one message: the setup window, the package and the submission CAB of each flavour, and with
   `-Parallel` the worktree of each flavour. `-SetAside <name>` moves them into `<Out>\rounds\<name>`. The tool
   records the SHA-256 of each file before and after the move in `set-aside.json` (BD-272). It does not move a
   worktree: remove it with `git worktree remove`.
   Then the host dry run of the installer (`test-dryrun.ps1`) runs on each package, and `flavour_bytes.py` checks
   the Mesa DLLs of both packages (BD-167): no lab-only string in a release DLL, and in each lab DLL every lab-only
   string that its Mesa tree holds.
4. Publish. The installer downloads each optional component from the release itself
   (`releases/download/v<release>/<asset name>`), so every pinned component zip must be an asset of the release.
   `check-release-assets.ps1` reads the `installer\components.json` of the package. Before the upload, `-LocalDir`
   checks that each pinned zip is in that folder with its pinned size and SHA-256. After the upload, the script
   without `-LocalDir` checks that each address answers 200 with the pinned size, and `-Download` also checks the
   SHA-256 of each downloaded zip. tester.31 to tester.34 pinned a llama.cpp zip that they did not carry, and each
   download of it got HTTP 404 (BD-278). The release flavour also carries the self-update assets (`nagi-update.json`,
   `nagi-update.json.p7s` and each component asset that the manifest names). `-Update <nagi-update.json>` checks
   them in the same two ways: before the upload in `-LocalDir`, after the upload at the download folder of the tag.
   The installed release checks the signature of the next manifest with its own list of pinned signers. Thus
   `-PinsFrom` names the `nagi-update.ps1` of the release published before this one, and the signature must pass
   the signature check of that file. A signer that the previous release does not pin strands every installed copy.
   Only the first release with the self-update (tester.37) uses `-FirstUpdate` in place of `-PinsFrom`.

```
pwsh -File tools\release\build-release-set.ps1 -Pins tools\release\pins\<version>.json -Out <dir> -Register
git commit --only -- tools/release/release-sources.json docs/testing/THIRD-PARTY.md   (then push)
pwsh -File tools\release\build-release-set.ps1 -Package -From <dir> -UmdSource <Mesa tree> -UmdBuild <its build>
git show v<previous release>:tools/release/installer/nagi-update.ps1 > <dir>\previous-nagi-update.ps1
pwsh -File tools\release\check-release-assets.ps1 -Package <dir>\package\release\<name> -LocalDir <component zips> -Update <dist>\nagi-update.json -PinsFrom <dir>\previous-nagi-update.ps1
pwsh -File tools\release\check-release-assets.ps1 -Package <dir>\package\release\<name> -Download -Update <dist>\nagi-update.json   (after the upload)
```

The package ships `files\RELEASE-NOTES.md` and its translations. The setup window displays them, and
`manifest.json` gives the SHA-256 and size of each. When the notes change after the gates ran on the package, a rebuild is not the
fix: it changes the KMD bytes and the gates must run again. `-RepackNotes -From <dir>` makes a notes-only repack
of each flavour in `<dir>\package-notes\<flavour>` with `repack-notes.ps1` (BD-265):

1. The old package must agree with its `manifest.json` and with its zip, file for file.
2. The repack takes the committed notes of `docs\testing\release-notes` by the rules of `build-release.ps1`. The set
   of notes files must stay the same.
3. `manifest.json` changes only in the sha256 and size of each notes entry. Every other file stays byte for byte.
4. The tool makes the zip and the single exe again, with `make-setup-exe.ps1 -Check -ReleaseZip`. It signs the
   single exe with the signer of the old single exe, and `-CheckSigned` reads the signed file back (BD-294). The
   signing inputs are those of `build-release.ps1`: `secrets\release`, or `-SigningSecrets <folder>`.
5. A release flavour package carries the self-update assets. `nagi-update.json` pins the zip and
   `files\manifest.json`, so the tool writes it again over the new zip with `nagi_update.py manifest`. Only these
   three values can change. The tool copies the apps pack and signs the manifest (`signtool /p7`). Then it checks
   the signature in Windows PowerShell 5.1 against the pinned list of the package's `installer\nagi-update.ps1`
   (BD-294).
6. Then the flavour gate and the installer dry run run on the new package.

`<dir>\repack-report.json` gives the new zip and exe hashes, the signer and the new update manifest. The new
`nagi-update.json`, its `.p7s` and the apps pack lie in `<dir>\package-notes\release`: publish them, not the old
ones. The driver hashes do not change, but a lab install of the new zip is still part of the release gates.

```
pwsh -File tools\release\build-release-set.ps1 -RepackNotes -From <dir> [-Flavours release,lab]
```

`-UmdSource` and `-UmdBuild` name the user-mode driver tree and its build database that the release gates of
`build-release.ps1` read (`umd-contract`, `umd-analysis`, `surface-control`). `-LedgerDebtReason` passes a recorded
reason for unlanded ledger work to `build-release.ps1 -AllowLedgerDebt`.

## Version resources

A game reads the user-mode driver version through DXGI `CheckInterfaceSupport`. The kernel takes that number from
the file version of the first `UserModeDriverName` entry that is not `<>`, which is the router. A DLL without a
version resource reads as 0.0.0.0 (BD-166). The release build therefore stamps every PE file of the package with one
version resource, from `tools\build\versionstamp.py`:

| Field | Value |
|---|---|
| `FILEVERSION`, `PRODUCTVERSION`, `FileVersion` | The AMD-scheme number of the package version: (a + 40).b.c.d, so 0.7.216.102 gives 40.7.216.102. Each field is at most 65534. |
| `ProductVersion` | The package version text, for example `0.7.216.102-tester.31`. |
| `CompanyName`, `ProductName` | The `Provider` string of `bc250kmd.inf`. |
| `FileDescription` | `tools\build\versioninfo.json`, by file name. |
| `InternalName`, `OriginalFilename` | The file name. |
| `FILEFLAGS`, `PrivateBuild` | Release flavour: 0 and no `PrivateBuild`. Lab flavour (`--flavour lab`): `VS_FF_PRIVATEBUILD` and `PrivateBuild` "lab", with the same numbers. The gate checks one flavour, so a file of the other flavour fails it. |

The stamp adds a resource section after the last section of the image. A .NET program already has a resource section
as its last section, and the stamp writes that section again with every other resource kept. The code, the data, the
debug directory and the PDB identity do not change, so symbols still match. The SizeOfImage changes, so a debugger
that loads the image from a symbol store needs the stamped file. The stamp of one source and one version gives the
same bytes each time.

The order of the steps is: stamp, then Inf2Cat, then signing. A stamp after the catalog or after a signature is a
defect, because the catalog hash and the signed digest then belong to other bytes. `build-release.ps1` runs the tool
in two places:

1. `versionstamp.py release --setup`, right after `setup.exe` is copied, when the PE files of the package are final
   and before Inf2Cat and the first signature. It stamps every PE file of the payload and `setup.exe`, except the
   `third_party` entries and the files that `versioninfo.json` lists under `built`. Then it writes the hashes of the
   stamped engine and ICD into each M14C record, after it has checked that the record pinned the unstamped pair.
   The capabilities in the record do not change.
2. `versionstamp.py check --signed` in the gates step, after the last Inf2Cat and signing. Each PE file of the
   unpacked release must carry the version resource of this release, read back through the Windows image loader
   and the version API. A new PE file that has no `FileDescription` in `versioninfo.json` stops the build, and so
   does a file without the resource. Each M14C record must pin its siblings. Each signature must still cover its
   file (`WinVerifyTrust` gives `TRUST_E_BAD_DIGEST` for a file changed after signing), and each catalog under the
   package must list the Authenticode hash of each of its members. With `--signed`, an unsigned PE file and a
   package without a catalog entry fail too, so the gate cannot pass when it runs before those steps.

The KMD is `built`: `release-sources.json` pins its Authenticode digest, so it gets its version resource from
`driver\kmd\bc250kmd.rc` when it is compiled, not from a stamp. The KMD build writes the `version-stamp.h` of that
resource with `versionstamp.py rc-header` (`--flavour lab`, or `--lab`, for the lab flavour), so the numbers and
strings are the ones the gate expects, and links the compiled resource. The gate checks the KMD like a stamped file.
The DirectX adapter record (`DXCACHE` `DriverVersion`) reads its number from the KMD.

A lab-flavour package passes `--flavour lab` to `release` and `check` and `--package-flavour lab` to the provenance
gate. The provenance gate with `--package-version` makes each stamp again from the source. When the release signs a
file after the stamp, the packaged copy must have the Authenticode digest of the stamped image.
`python -m unittest discover -s tools\build -p test_versionstamp.py` is the host test (the `version-stamp` check of
`tools\quality\quick.ps1`). It runs the order tests on a real signed driver package when `BC250_SIGNED_PACKAGE`
names the folder that holds `bc250kmd.sys` and `bc250kmd.cat`.

PROVENANCE: vulkaninfo.exe 1.4.335 from Khronos Vulkan-Tools (LunarG build), Apache-2.0.
PROVENANCE: linux-firmware `amdgpu/cyan_skillfish2_*.bin` at 2b8daaf611fbade74f26a5b58ec1defe6a02f5e0, redistributable per `LICENSE.amdgpu`. Not in the package and never committed: the installer downloads the files (kernel.org, GitLab mirror) or takes them from `-FirmwareDir`, checked against `tools/firmware/cyan_skillfish2.json`.
