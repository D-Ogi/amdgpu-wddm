<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Static checks of the driver

Eight gates of `tools/quality/quick.ps1` examine source code statically. Four of them read the compile
database that the `kmd-compile` gate writes (`<out>/kmd/compile_commands.json`). `kmd-tidy`, `kmd-complexity`
and `kmd-ism` read `driver/kmd` and `driver/shim` with clang: they replay the cl.exe commands of
`driver/kmd/build.ps1` with clang-cl (`tools/quality/kmd_clang.py`). `kmd-analysis` runs the cl.exe commands
of `umd_blob.c` and `wddm.c` with MSVC `/analyze`. `kmd-unreached` builds the driver two times and reads what
the linker dropped: the release flavour, and the lab flavour with the Phoenix part (`-PhoenixLib`), which is the
build that compiles the most code. A function is unreached only when no build of the two reaches it. The gate
makes the Phoenix library itself, so it needs `BC250_ROOT`.
`d3d12-unreached` does the same check for the D3D12 shell. `wddm-contract` reads `wddm.c`, the
INF file and `build.ps1` as text and needs no build. One rule reads all driver code. `code-duplication` scans
authored production sources across the repository without a compiler.

| Gate | Tool | What it reports | Baseline |
|---|---|---|---|
| `kmd-tidy` | `tools/quality/kmd_tidy.py` | clang-tidy findings of the checks in `driver/kmd/.clang-tidy` | `tools/quality/kmd_tidy_baseline.txt` |
| `kmd-complexity` | `tools/quality/kmd_complexity.py` | cognitive complexity and function size caps in `driver/kmd/.clang-tidy-complexity` | `tools/quality/kmd_complexity_baseline.txt` |
| `code-duplication` | `tools/quality/code_duplication.py` | token-normalized duplicate code blocks across authored production sources | `tools/quality/code_duplication_baseline.txt` |
| `kmd-ism` | `tools/quality/kmd_ism.py` | candidates for an implicit state machine | `tools/quality/kmd_ism_baseline.txt` |
| `kmd-analysis` | `tools/quality/msvc_analysis.py` | MSVC `/analyze` findings of `umd_blob.c` and `wddm.c` | `tools/quality/msvc_kmd_baseline.txt` |
| `kmd-unreached` | `tools/quality/kmd_unreached.py` | functions that nothing in the driver reaches | `tools/quality/kmd_unreached_baseline.txt` |
| `d3d12-unreached` | `tools/quality/d3d12_unreached.py` | functions that nothing in the D3D12 shell reaches | `tools/quality/d3d12_unreached_baseline.txt` |
| `wddm-contract` | `tools/wddm_contract_check/check.py` | start-up answers that break a rule of `rules.json` | none |

All gates of the table except `wddm-contract` are ratchets. The baseline records the findings of the day that each gate started. A
finding that is not in the baseline fails the gate. A finding in the baseline does not fail the gate. For
`kmd-complexity`, each baseline line holds the maximum allowed metric for one function. For `code-duplication`,
each line holds the maximum allowed covered duplicate tokens for one file pair. A lower value
passes and prints a prune note (`--prune` lowers the cap, `--accept` records intentional baseline updates). No key
contains a line number, so an edit above a finding does not move it out of its baseline line. The last column of a
baseline line says why the code is right as it stands. A line without that column is a finding of the day that
the gate started, which nobody has examined yet.

## Run a gate by hand

1. Write the compile database: `pwsh driver/kmd/build.ps1 -Kits <kits> -Out <dir> -ExportCommandsOnly`.
2. Run clang-tidy: `python tools/quality/kmd_tidy.py --database <dir>/compile_commands.json --out <report dir>`.
3. Run the detector: `python tools/quality/kmd_ism.py --database <dir>/compile_commands.json --out <report dir>`.
4. Run the MSVC analysis: `python tools/quality/msvc_analysis.py --database <dir>/compile_commands.json --match
   "/driver/kmd/(umd_blob|wddm)\.c$" --out <report dir> --msvc-baseline tools/quality/msvc_kmd_baseline.txt`.
5. Look for unreached functions: `python tools/quality/kmd_unreached.py --kits <kits> --out <build dir>`. This gate
   makes its own builds and does not read the compile database of step 1.
6. Check the start-up answers: `python tools/wddm_contract_check/check.py`. This gate needs none of the steps before.
7. Run the complexity gate: `python tools/quality/kmd_complexity.py --database <dir>/compile_commands.json --out <report dir>`.
8. Run the duplication gate: `python tools/quality/code_duplication.py --root . --out <report dir>`.

The `--jobs` option of `kmd_tidy.py`, `kmd_complexity.py` and `kmd_ism.py` sets the number of clang processes.
The default is 4.

## Read a kmd-tidy finding

The gate prints each new finding with its file, line, column, check name and message. The file `report.json` in
the output directory has the counts per check. The file `findings.json` has each finding.

`driver/kmd/.clang-tidy` lists the checks. It also gives the reason for each check that it disables. The checks
look for state defects. Examples are a value that nothing reads (`clang-analyzer-deadcode.DeadStores`), two
branches that do the same thing (`bugprone-branch-clone`), and a switch without a case for each enum value
(`clang-diagnostic-switch-enum`).

When clang cannot compile a translation unit, the gate fails and prints the clang error. A gate that cannot read
the code cannot judge it. `tools/quality/kmd_clang_prelude.h` removes one known WDK header problem for clang.

## Read a kmd-complexity finding

`kmd-complexity` runs `readability-function-cognitive-complexity` (threshold 25) and `readability-function-size`
(150 lines, 8 parameters, nesting depth 4) over `driver/kmd` and `driver/shim` sources (excluding `dml201/` and
`generated/`). Each baseline line records `<max_allowed>`, metric name, file path and function name. When a
refactor lowers a metric, the gate passes and prints a prune note (`--prune` lowers the cap).
`function-nesting` reports threshold exceedance at level 5 rather than peak depth.

## Read a code-duplication finding

`code-duplication` normalizes identifiers and literals (`$ID`, `$NUM`, `$STR`) across authored C, C++, C# and
PowerShell production sources. It finds repeated logic windows of at least 120 tokens and 12 lines. The gate
excludes generated files, imported third-party files, static data tables and plain struct field lists. Each
baseline line records the union of covered tokens for one sorted file pair. Editing inside a known duplicate
shrinks the covered token set and passes the gate (with a small edge tolerance of 12 tokens for existing pairs).
Adding duplication raises the covered count and fails the gate. When `--out` is set, `clones.json` records
per-pair covered line spans.

## Read a kmd-ism candidate

An implicit state machine is a state that no single type names. The file `report.txt` in the output directory
lists the candidates in five groups:

| Kind | The detector reports | What to examine |
|---|---|---|
| `cluster A B` | Two state fields that the same functions write, or that one function writes and one condition reads together. Two fields of different structs make a pair only along a call. | Do the two fields together make one phase? If yes, one enum can replace them. |
| `dead A` | A field that the driver writes and never reads. | Remove the field, or add the reader that the comments expect. |
| `sticky A` | A flag that the driver sets to a value that is not zero, and that only start or init functions clear. | Is a restart the only exit from this state? Is that the intent? |
| `int-state A` | An integer field that the driver writes with three or more constants and with nothing else. | Give the values an enum. |
| `switch F E` | A switch in function F over enum E without a case for each value. | Add the cases, or state why the default is right. |

The detector examines only the structs that hold lasting state. These are the device extension, each struct that
it has or points to, and each struct at file scope. Structs of the escape interface, journals and progress records
are out of scope for `dead`, because readers outside the driver read them.

Each candidate is a question for a person, not a defect. The tools find candidates. People judge them.

## Read a kmd-analysis finding

When a finding kind has more findings than its count in the baseline, the gate fails. It writes `new-findings.txt`
in the output directory. That file gives the code, the file and the key of each new kind, and the line and the
message of each of its findings.

The WDK and SDK headers come in with angle brackets. The gate reads each header that comes in with angle brackets
as an external header (`/external:anglebrackets`), so `/analyze` does not analyse it. Before this rule, a finding
in `wdm.h` stopped the analysis of `wddm.c` (BD-555). The rule also puts the AMD register headers that
`driver/shim` includes with angle brackets outside the analysis: `<navi10_enum.h>` and `<nbio_2_3_*.h>` of
`third_party/linux-amdgpu`, and `<oss/...>` of `driver/shim/include`. These headers hold only register offsets,
masks and enums, and no code that `/analyze` can examine (no function and no inline function on 2026-12-15).

A finding in a quoted header counts one time for all the units that include the header.

The key of a finding has the code, the quoted symbols of the message and the text of the source line. The key has
no message text, because the compiler translates its messages.

`kmd-analysis-control` (`tools/quality/kmd_analysis_control.py`) adds one NULL dereference to a copy of `wddm.c`.
The gate must refuse the copy with exactly that one new finding. If it does not, the gate cannot see a new finding
in `wddm.c`.

## Read a kmd-unreached finding

The gate builds the driver as release and as lab, without inlining. The linker drops each function that no code
reaches from `DriverEntry`. The gate reports a function when both builds drop it. A test that calls the function does
not count, because the driver does not contain the tests.

Such a function is code that no computer runs. When only a test calls it, the test checks something that the driver
does not do. Remove the function, or call it from the driver. Then let the test call the function that the driver
calls.

Accept a function into the baseline only when a planned change needs it, and give that plan as the reason. A function
that only a build with `-PhoenixLib` calls also needs a line, because the gate does not make that build.

The line tables in the object files name the source file of each function. The gate does not judge a function that
comes from a header, for example from the DML code of Linux. It prints their number. It cannot see a
`static __inline` function without a caller, because the compiler does not write one into an object file.

## Read a d3d12-unreached finding

This gate does the same for the D3D12 shell, from `OpenAdapter12`. Run it with
`python tools/quality/d3d12_unreached.py --root <workspace> --out <build dir>`. It compiles the source files that
`build-umd-d3d12.ps1` and `build-engine-ddi.ps1` list, with the headers of the pinned engine and Mesa commits. The
build has no optimization, because an optimizer can remove a call whose result it knows.

A function in a finding can show more than dead code. The check for an adapter that left the system had a function that
set its adapter, and only a test called that function. The test passed, and the shell never did the check. So ask first
who should call the function.

A counter or a setting that only host tests read can stay. Its baseline line says so. The gate does not judge
templates, operators and the functions that the compiler makes, and two overloads have one name.

The build also adds a function that nothing calls. If the linker keeps it, the gate fails, because such a build cannot
show an unreached function.

## Read a wddm-contract finding

`VIOLATION` names the rule, what the rule needs, what the driver has, and the source of the rule. First read the source
line of the rule and the code. When the driver breaks the rule, fix the driver. When the code changed its form and still
obeys the source, fix the rule in the same commit and add a test of the new form to `test_check.py`. `UNKNOWN` means
that the tool cannot read the code of a rule. It also fails, because a rule that nothing checks protects nothing.

`R58-QAI-OUTPUT-BUFFER` is a check of a name. Only `QueryOutput` in `driver/kmd/query_output.h` can name `pOutputData`,
the output buffer of `QueryAdapterInfo`, and that file holds nothing else. An answer calls `QueryOutput` with the number of bytes that it writes and gets
`NULL` when the buffer is smaller. The rule does not compare that number with the structure, so read the argument when
you review a new answer.

## Positive controls of kmd-ism

`tools/quality/kmd_ism_controls.txt` lists candidates that a person examined and found to be hidden state. The gate fails when
one of them is not in its report, because then the detector cannot see a known case. When a fix removes the hidden
state of a control, the same change moves its line below `## fixed`.

`tools/quality/test_kmd_ism.py` holds two more controls. `kmd_ism_fixtures/clean_state.c` is one explicit enum
state machine, and the detector must report nothing in it. `kmd_ism_fixtures/loose_flags.c` is the same machine
with loose fields, and the detector must report one candidate of each kind.

## Accept a finding into the baseline

Fix the code first. Accept a finding only when the code is right as it is.

1. Run the gate with `--accept` (`--msvc-accept` for `kmd-analysis`). The tool writes each finding of today into
   its baseline.
2. Read the difference of the baseline file in the change. Each new line must be a finding that you examined.
3. Write the reason in the last column of the line, after a tab. One line that says why the code is right as it
   stands. `--accept` and `--prune` keep that column, so the reason stays with its finding.
4. Write the reason in the commit message as well.

After a fix, run the gate with `--prune` (`--msvc-prune` for `kmd-analysis`). The tool removes the lines that the
code does not have any more. A baseline line that the code does not have is a note, not a failure.

## Findings that a person examined

Each baselined finding carries its reason in its own line. The table below holds the examinations that need more
than one line: the path the analyzer could not follow, the design document of a machine, or the removal of a
field.

| Finding | Result | Reason |
|---|---|---|
| `clang-analyzer-core.NullDereference` in `connector_link.c`, `Begin` from `ConnectorLinkPrepare` | Not a defect | Each `goto failed` path of `OpenContext` keeps an error status, and `OpenResult` returns that status. The analyzer does not follow `OpenResult`, so it assumes a success. |
| `clang-analyzer-core.NullDereference` in `wddm.c`, the `Pitch` writes of the shadow, staging and GDI surfaces | Not a defect | `Bc250StdAllocDecide` refuses a request whose union member is NULL (`gdi_admission.h`). The function returns before the `Pitch` writes. |
| `clang-analyzer-core.NullDereference` in `wddm.c`, `object->Allocation = *private` | Not a defect | `Bc250Lb7aAdmit` gives `BC250_LB7A_UNREAD` for a NULL blob. Only `BC250_LB7A_ADMITTED` gets to the copy. |
| `clang-analyzer-core.UndefinedBinaryOperatorResult` in `bc250_cu_mode.c`, `write_and_verify` | Not a defect | The start sets `sa_count` to `se_count * sh_per_se`. The caller fills each of those entries before the call. |
| `sticky _DCN_CURSOR.Stopped` | Intended | `Stopped` ends the cursor for one start. `DcnCursorRelease` frees the object, and the next `DcnCursorPrepare` makes a new object with all fields zero. |
| `cluster` of the writer fields of `_BC250_SOURCE_SCANOUT` (`WriterActive`, `WriterReady`, `WriterResumed`, `WriterDeposit`, `DesiredOwed`) | Explicit machine | `flip_state.h` holds the edge table, and `docs/design/vidpn-flip.md` section 7.2 holds the design. All fields change under the lock L. `WddmPrimaryExclusiveBegin` and `WddmPrimaryExclusiveEnd` set all of them together. |
| `cluster _BC250_SOURCE_SCANOUT.DesiredOwed _BC250_SOURCE_SCANOUT.RetireOwed` | Not one phase | Two debts that can be owed at the same time: `RetireOwed` holds an owed flip that `End` could not program, and `DesiredOwed` holds a newer next-VSync success. Each report clears only the debt whose address it carries (BD-407, `docs/design/vidpn-flip.md` section 7.2, the retirement rule). One enum cannot hold both. |
| `int-state _BC250_DEVICE.RetainedPowerPhase` | Named, kept | `power_phase.h` names the five phases and their edges. The field stays a `LONG`, because the driver reads and writes it with `Interlocked` calls, so the detector still reports it. `FAILED` is terminal until the next start (BD-293). |
| `int-state CONNECTOR_LINK.Phase` | Not state | `Phase` is a progress mark for the log and the failure record. No condition reads it. |
| `dead _BC250_DEVICE.RuntimePlaneBlank` | Removed | The driver wrote the field in eight places and read it in none. `DcnStop` reads the plane blank from `HUBP0_DCHUBP_CNTL`. |
| `dead BC250_HDMI_LINK.Restoring` | Removed | `Bc250HdmiLinkRestore` set and cleared the flag. No code read it. The restore writes go through `Io.Write`, not through the journal. |
| `dead _BC250_WDDM.PagingDeferredFence` and the clusters of `PagingDeferredValid` | Removed | `WddmCompleteSoftware` returns before it can set them, because node 1 sends its software fence through the paging FIFO. `PagingDeferredValid` was always FALSE, but the power-idle check still read it. |
| The clusters of `_BC250_WDDM.HwPending` with `SubmitTimerArmed`, of `ComputeHwPending` with `ComputeTimerArmed`, and of `DeferredValid` with `ComputeDeferredValid` | Removed | Node 0 and node 2 keep one `BC250_WDDM_RING` each. The pending flag is gone: `WddmRingPendingLocked` reads the completion queue, which is the state itself. The two deferred flags were one field of two instances, not one phase in two flags. |
