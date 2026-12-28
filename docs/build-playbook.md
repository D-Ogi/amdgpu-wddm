<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Build a release set

Use `tools/release/build-release-set.ps1` to build the components of a release.
The default is incremental: reuse eligible results in the same output
directory, build changed or missing components, and rebuild their consumers.
Start with `-Plan` so you can inspect the work before compilation starts.

The [build reference](build.md) covers prerequisites and individual recipes. This
playbook covers a complete set and how to continue it after a failure. Run the
commands from this repository in PowerShell 7.

For a code iteration, run the affected component tests first. Then build the
required components with this workflow. Create an installer package when a
candidate needs installation checks. Packaging after each source edit adds work.
Complete the component tests before packaging.

## 1. Select the inputs and output directory

Set `BC250_ROOT` to the workspace containing the repository, portable tools and
companion source repositories. Choose the pins of the release you are working on.
Keep its output directory for subsequent attempts.

```powershell
if (-not $env:BC250_ROOT) { throw 'Set BC250_ROOT to your workspace first.' }
$set = @{
    Pins = 'tools\release\pins\<version>.json'
    Root = $env:BC250_ROOT
    Out = Join-Path $env:BC250_ROOT 'scratch\release-set'
    Sources = 'tools\release\release-sources.json'
}
```

Two files in `tools/release` make a release. `release-recipe.json` is the one recipe
of every release: the arguments, outputs, host tests and required fixes of each
component. `pins/<version>.json` holds what one release chooses: its version, one
commit for each repository, and each row that stays at another commit, with the
reason. Update the pins when you change code. An edit of a checkout alone does not
change a pinned source.

The script composes the release manifest from the two files into the output
directory. The pins name the digest of their recipe. After a change of the recipe,
write the new digest into the pins of the release in work. The command
`release_recipe.py digest` prints it. The pins of a published release stay as they
are: build that release from the checkout of its own time.

`Sources` supplies payload inputs that the recipe does not build itself.

Declare external workspace files and directories in each row's `inputs` with the
`workspace` field. The planner checks their content before reuse and refuses missing
inputs. Do not hide new dependencies behind a recipe's default path.

## 2. Review the plan

```powershell
pwsh -NoProfile -File tools\release\build-release-set.ps1 @set -Plan
if ($LASTEXITCODE -ne 0) { throw 'Resolve the reported plan or gate failure first.' }
```

Inspect the selected builds, retained results and reasons for rebuilding. Check
that a changed producer also selects its consumers. The plan runs preflight checks
and writes `plan.json`. It does not compile the components. Resolve missing tools,
source revisions and disk-budget failures before starting the build.

Inspect `build-context.json` if the plan reports changed or unreadable tools.
The tool selects portable tools, SDK packages and reference inputs from the
checked-in `tools/release/build-context-inputs.json` declarations. These are bound
to audited recipe revisions and helper trees. Other portable installations are
not scanned. Selected inputs, detected build tools, environment paths and build
helpers are checked by content. An unreadable required input stops the command
before planning or preflight. An unknown recipe revision needs a declaration
review. A new source revision can use an existing declaration only when the recipe
and its recorded helpers have identical Git object IDs. The default command needs
no extra switches. Keep tools unchanged while a build runs.

This inventory does not trace every possible file access of a recipe. When a
recipe adds an implicit input, update its declaration with the code. Workspace
files passed through row `inputs` remain separately tracked. Overrides that move
a recipe's workspace through `-Root`, `-QualityWorkspace` or a derived `-Kits`
location require an input review before use.

An older result without this context record needs a new build. A changed recipe
commit also requires a build because its helper dependencies can change outside
the recipe directory. Read these reasons in `plan.json` before starting a large set.
Do not edit old receipts to make them qualify for reuse.

For a new output directory, supply a previous set with `-KeepFrom` if one exists:

```powershell
$set.KeepFrom = Join-Path $env:BC250_ROOT 'scratch\previous-release-set'
pwsh -NoProfile -File tools\release\build-release-set.ps1 @set -Plan
```

Eligible files are imported after their hashes are checked. The previous set stays
available. Rows that cannot be reused, and consumers whose inputs change, build in
the new directory. A version change can require rebuilding or restamping. Use the
plan's decision for each row.

## 3. Build and inspect the result

```powershell
pwsh -NoProfile -File tools\release\build-release-set.ps1 @set
if ($LASTEXITCODE -ne 0) { throw 'Build failed; inspect release-report.json and the failed row log.' }
$report = Get-Content (Join-Path $set.Out 'release-report.json') -Raw | ConvertFrom-Json
$report.builds | Select-Object id, status, log_dir
```

Each component's `log_dir` names its attempt logs, test output and result. Use that
path from the report: attempts have unique names. `release-sources.rows.json`
contains the output rows and hashes prepared for registration.

The scheduler checkpoints completed components as they finish. Before replacing a
component's old output, it records that the new attempt is running. An interrupted
attempt cannot qualify as a successful cached build. Previous attempt logs remain
available for diagnosis.

## 4. Continue after a failure

Read the failing row's error and logs, fix its cause, then repeat the same command
with the same output directory. Review `-Plan` again if pins or inputs changed.
Successful eligible components remain reusable. The failed component and affected
consumers build again. Do not delete the output directory merely to retry.

The tool refuses a second scheduler in the same output directory. After a hard
termination, it also checks for workers left by that scheduler. If a worker remains,
the error names its process and receipt. Wait for that worker to finish, then repeat
the command. Check its identity before stopping it and its children yourself.
A completed worker that had not yet been recorded by the scheduler may need to
build again. Old interrupted receipts without worker tracking require inspection
before retrying.

| Need | Command option | Consequence |
| --- | --- | --- |
| Continue the same set | Repeat the default command | Retains eligible completed work and selects affected rows. |
| Start a new directory from an earlier set | `-KeepFrom <previous-output>` | Imports eligible results and builds the rest. |
| Rebuild every component | `-Rebuild` | Ignores reusable results and takes the full build time. Cannot be combined with `-Only` or `-KeepFrom`. |
| Select rows manually for diagnosis | `-Only <row-id>` | Advanced selection. Inspect dependency errors and include required producers. Automatic selection is preferred for a complete set. |
| Restrict a dev build to one flavour | `-Flavour release` or `-Flavour lab` | Builds only one flavour and its upstream dependencies. Refuses `-Register` and official `-Package` runs. |
| Supply UMD gate trees explicitly | `-UmdSource <dir> -UmdBuild <dir>` | Sets `BC250_UMD_SOURCE` and `BC250_UMD_BUILD` for KMD quality gates. Missing trees fail fast before context hashing. |
| Supply the RADV gate trees | `-RadvSource <dir> -RadvBuild <dir>` | Each package step sets `BC250_RADV_SOURCE` and `BC250_RADV_BUILD` from these options: the Mesa fork at the commit of the desktop row, and that row's configured meson build. Without the options the step reads the trees the set recorded, which are on disk only after `-Keep`. The RADV gates `radv-contract` and `blob-abi-producer` read the two variables. Without them both gates refuse in the release profile, which every package runs, and both stand down in the KMD package profile. Give both options or neither. If you run `build-release.ps1` yourself, set the two variables first. |
| Enable offline compiler cache | `-CompilerCache` or `BC250_SCCACHE=1` | Wraps `clang-cl` in Mesa, DXVK and vkd3d recipes with local-disk `sccache` (`SCCACHE_DIR=<root>\scratch\sccache`, zero network). Place `sccache.exe` at `<root>\toolchain\sccache\sccache.exe` or on `PATH`. Falls back transparently when absent. |
| Reduce concurrent work | `-MaxParallel 1` | Reduces concurrent resource use. The complete set may take longer. |
| Continue independent rows after a failure | `-KeepGoing` | Builds unaffected rows while preserving the failure. The set still fails. |

Use `-Rebuild` for a deliberate clean comparison or when investigating reuse
itself. Delete `KeepFrom` from the parameter table before using it. Increasing
`-MaxParallel` or `-Jobs` does not establish a speedup. Inspect CPU use, disk limits
and measured build times before changing them.

## 5. Check release intent before packaging

Before you register or package a release candidate, check that the shipped defaults match the release intent:

1. Check every default-on and opt-in policy flag in the installer, control app, router and driver defaults against
   the release intent. Include EFI stage staging, Secure Boot (`sb.windows`), Custom Kernel Signers policy staging,
   desktop compositor selection (`DwmUseDxvk`) and experimental feature gates.
2. Confirm that any default-on change that changes OS prerequisites, boot flow or recovery steps is documented in
   `README.md`, `docs/testing/INSTALL.md` and the release notes before packaging.
3. On the lab unit, install the packaged candidate through the exact default route that users run. Check the live
   loaded kernel modules, user-mode libraries, services, Secure Boot and Code Integrity state against that default
   route before publication. Do not rely on an opt-in override or a prior lab state to stand in for the default route.

## 6. Register and package the completed set

When every required row and gate passes, register the rows:

```powershell
pwsh -NoProfile -File tools\release\build-release-set.ps1 @set -Register
if ($LASTEXITCODE -ne 0) { throw 'Registration failed; inspect the report.' }
```

This uses the same build selection and writes the repository's
`tools/release/release-sources.json`, including updated D3D11 deployment records
where needed. Review the changes and `register-receipt.json`. Packaging requires
the registered files to be committed and pushed through the project's normal
integration process, with a clean tree.

Before it writes anything, the step runs the flavour gate on the source pins of
both flavours. It reads them from a merged copy of the file it would write
(`register-preview-sources.json`). A pin that the flavour declaration
(`tools/quality/flavour_gate.json`) does not cover refuses the registration
here. Fix the declaration or the pin, then run the step again.

Before the package round, make a short test of the registered user-mode files on the lab unit. No host gate
creates a device on the hardware, and a package round takes approximately one hour. A driver that cannot create
a D3D12 device passed all the host gates one time.

1. Put the registered DLLs and the D3D11 deployment records in the place of the installed ones. Keep the originals.
2. Create one device and draw or compute with it, for each API: D3D12 (x64), D3D11 (x64 and x86) and Vulkan (x64
   and x86).
3. Make sure that each test process loaded the new file, by its hash.
4. Make sure that the system log has no GPU fault.
5. Write the result as `hardware-smoke.json` in the set directory. The comment of `Get-HardwareSmokeFailures` in
   `tools/release/ReleasePreflight.psm1` gives its form.
6. Put the originals back before you install the package.

The package round reads this file before its first long step. The round stops when an API has no device, when a
test process loaded another build of a driver file, or when there is no result. On a computer without a board, give
the reason with `-NoHardwareSmoke <reason>`. The reason goes into `package-report.json`.

Run the separate package entry point with the UMD source and build directories
required by its quality gates:

```powershell
pwsh -NoProfile -File tools\release\build-release-set.ps1 -Package -From $set.Out `
    -UmdSource $umdSource -UmdBuild $umdBuild
```

Set `$umdSource` and `$umdBuild` to the checked directories for this release
before running that command. Inspect `package-report.json` and the package gate
logs. If an earlier package round occupies the destination, use the reported
`-SetAside <round-name>` procedure to preserve it before retrying.

The round starts with the checks whose inputs are already in place: the release
notes of this version, the marker guard, the flavour gate on the source pins of
each flavour, the both-lines gate of each flavour, and the image identity of an
`-EfiKitDir` stage against the file that its row pins. One message names every
failure of all of them. Fix them together, then run the round again.

For changes limited to release notes in an existing gated package, use
`-RepackNotes -From $set.Out`. This preserves component bytes and runs the repack
checks. Use the full package path when component files or package contents change.

Reuse preserves the build preflight, registration and package gates. A
successful host build or package also does not establish lab acceptance. Run the
required release checks against the final packaged files before publication.
