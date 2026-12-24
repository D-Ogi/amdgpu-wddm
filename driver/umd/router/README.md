<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# bc250d3d_router.dll - the D3D10/D3D11 UMD router

The registered D3D10/D3D11 user-mode driver of unit A (`UserModeDriverName` entries 1 and 2) is this router, not a
driver of its own. At every `OpenAdapter10` / `OpenAdapter10_2` call it picks one of three UMDs and forwards the call:

- `dwm.exe` (and any `HostedClients` entry) goes to the hosted GPU UMD `bc250d3d_zink.dll`, or to the CPU UMD by
  the kill switch `DwmForceCpu` or when the KMD's GPU DWM interop switches are off.
- every other process goes to the application GPU UMD (the DXVK-based shell `amdgpu_wddm_d3d11.dll`,
  `driver/umd/dxvk`) or to the CPU UMD, by the `AppRouter` policy (`cpu`, `allowlist`, `gpu-default`, with `Allow`
  and `Deny` lists). The sign-in, lock, consent and credential processes (`LogonUI.exe`, `LockApp.exe`,
  `consent.exe`, `CredentialUIBroker.exe`) take the GPU UMD only on a start that the kernel driver confirmed, with
  the desktop on the GPU route and a clear fault latch, and then follow the policy like any image. Each closed gate
  has its reason (`app-protected-desktop-cpu`, `-unconfirmed`, `-faulted`, `-reset`, `-unlatched`), the route line
  ends with `protected=`, and `AppRouter\ProtectedGpu` = 0 keeps all four on the CPU UMD (`app-protected`).
  `winlogon.exe` always stays on the CPU UMD.
  In `gpu-default` mode (the
  installer's default since 2026-10-04) Windows components - images below the Windows directory and packaged apps
  under `WindowsApps\Microsoft*` - take the GPU UMD like any other image since train b20. Until then they stayed on
  the CPU UMD, at FL 10_0 (BD-088), because Notepad, Calculator and Task Manager failed on the GPU UMD (BD-061, fixed
  by the shared A8, FP16 and RGB10A2 surfaces of the D3D11 shell and verified on b20). Image and Windows directory
  are compared as final resolved paths (`router-identity.h`), so `\\?\` prefixes, 8.3 names and junctions read as
  one form. The route line gives the result as `component=yes`, `no` or `unknown`. The route does not use it: an
  image or directory that cannot be resolved also takes the GPU UMD. Until 2026-11-02 such an image stayed on the
  CPU UMD (reason `app-component-unknown`). BD-088 removed that route.
- under `gpu-default` the router also carries a built-in default `Deny` list of its own (`IsCpuOnlyDialogHost` in
  `router-policy.h`, reason `app-dialog-host`): the images whose window the application GPU UMD was measured not
  to show. It holds `PickerHost.exe`, the File Picker UI Host, which serves the Windows firewall notification
  dialog and the modern file open and save dialogs. That firewall notification stayed an empty white window for
  two minutes on the GPU route (BD-126, 2026-10-12 on tester.28). `SecHealthUI.exe`, the Windows Security app,
  was on the list from tester.31v3 to tester.35, because opening it on the GPU route made DWM crash in a loop (BD-168
  class, 2026-10-20 on tester.31v2). With the BD-168 fix in the desktop zink it opened and painted on the GPU route
  with no DWM restart (2026-11-02), so it is off the list. The list also holds `SearchHost.exe`, the Start
  menu search: typing in it on the GPU route made DWM crash every 3 to 7 s, and with the image in `Deny` there was
  no crash (BD-168 class, GitHub #44, tester.32 on 26300). The function name and the reason name come
  from the first entry. It names one image per measured failure and never a
  class of images: the 2026-10-04 rule that sent every Windows component to the CPU UMD cost those processes
  FL 12_1 (BD-088), and BD-061, the defect that rule answered, is fixed since b20. An entry in `Allow` lifts the
  built-in list for that image, so the GPU route can be measured again without a new router build. `Deny`, the
  protected list, `RenderOnCpu` and the allowlist's own answer come first,
- a Direct3D 10.0 application takes the same application decision as a D3D11 one. The 10.0, 10.1 and 11 runtimes
  of Windows 11 all open the router through `OpenAdapter10_2` and create a device at a D3D11-family interface
  (BD-081, measured on x64 and x86 on 2026-10-07: `evidence/windows/2026-10-07-BD081-d3d10-entry-devpc`). The
  router's `OpenAdapter10` export stays, and still sends every application to the CPU UMD (reason
  `app-d3d10-entry`), because the application GPU UMD has no `OpenAdapter10`. No measured runtime calls it.
  `tools/win/d3d10probe --trace-entry` shows the entry and the interface for one process.
- a failed GPU load or GPU `OpenAdapter` falls back to the CPU UMD with the caller's arguments restored.

What the built-in default `Deny` list still owes, and how to repay it (BD-126). The entry changes the route, and
the host gate proves the route: no measurement yet shows the dialog painted on the CPU UMD, and the dialog's own
failure on the GPU UMD is not diagnosed, only routed around. Two risks ride with it until the lab answers: the
CPU UMD is `d3d10umd` on llvmpipe and gives FL 10_0 (BD-088), so content of that image that asks for FL 11_0 as
its minimum gets no device at all, and every window of the image moves with the entry, the modern file open and
save dialogs included. The repro needs no game: start a program that listens on a network port from a path that
has no firewall rule yet, and Windows starts `PickerHost.exe` for the notification window. Four measurements on
the next occurrence, all with the route log directory set: the notification window on the default route (the
reason reads `app-dialog-host`), a file open or save dialog on the same route, then the same window with the
image in `Allow` (the GPU route, the state this list leaves behind) and the application GPU UMD's own log of that
process, which needs a machine-wide `DXVK_LOG_PATH` because `svchost.exe` starts the dialog host. If the window
stays empty on the CPU route as well, the entry buys nothing and comes out. A fix in the D3D11 shell retires it.
The entry is one line, so it costs nothing to keep until then.

The release copies the router as a prebuilt binary (`tools/release/release-sources.json`, the rows of the
components `desktop-umd` and `desktop-umd-wow64`), so a policy change reaches a tester only when both
architectures are rebuilt from the merged commit with `tools/build/build-umd-router.ps1` and both rows are
repinned to that build.

In `dwm.exe`, the router also writes each desktop decision into the session's desktop-route record
(`driver/contract/bc250_desktop_route.h`, M15.14): `gpu`, `cpu-kill-switch`, `cpu-switches-off` or `cpu-fallback`.
The record is a named section, `Local\bc250-desktop-route`. Its owner is the compositor's account, and the record
ends when `dwm.exe` ends. The D3D12 and D3D11 shells read the record before they ask for a scan-out primary: the
CPU compositor cannot read a scan-out primary, and the fallback after a failed hosted open is visible nowhere
else. The desktop route line ends with `record=published`, `record=failed-<Win32 error>` (no record, so the shells
keep the composed primary) or `record=none` (a `HostedClients` entry, which writes nothing).

In `dwm.exe`, the router also reports each desktop decision to the kernel driver (BD-296 part (b),
`router-compositor.h`): the escape `BC250_ESCAPE_SET_DESKTOP_COMPOSITOR` with the same route word, on a CPU route
before the CPU UMD opens the adapter, on the GPU route after the hosted open. With a CPU route the kernel driver
gives new standard GDI textures a CPU view, so that the CPU UMD can show the window contents
(`docs/design/gdi-hw-accel.md`). The report never changes the route or its HRESULT. Its answer is the last
column of the route line, after `record=`: `kmd=cpu-<n>`, `kmd=gpu-<n>`, `kmd=cpu-noaperture-<n>`,
`kmd=refused-<reason>`, `kmd=identity-<hr>`, `kmd=open-<status>`, `kmd=escape-<status>` or `kmd=none`. The test builds
of the router (`BC250_ROUTER_STATE_FIXTURE`) send the report to an adapter double, so that no host test reaches a real
adapter. The `compositor` suite drives every answer of `ReportCompositor` with injected D3DKMT functions.

The registry interface (`HKLM\SOFTWARE\amdgpu-wddm\DesktopRouter`, `...\AppRouter` and the KMD's
`InteropLastState`) is documented value by value at the top of `router.cpp`. The decisions themselves are free of
I/O in `router-policy.h`, so the host tests drive them directly. The path resolution in `router-identity.h` is
tested on real files (the `identity` scenario: extended prefix, 8.3 alias, junction, `Windows2`/`Windows.old`).

The compiled default CPU UMD path, `C:\BC250\m15\desktop-umd173-007\bc250d3d.dll`, is the lab's deployment path
on unit A. The `DesktopRouter` value `CpuUmdPath` overrides it. It stays in the source because it is part of the
registered binary.

## Registered build

| Binary | SHA-256 | Built | Registered on unit A |
|---|---|---|---|
| `bc250d3d_router.dll` | `674AD261640B1A3A79150E41F39C2B8962F3AB7747E3E725C8C2F3E42FFCAED0` | 2026-10-01, from this source | since 2026-10-01T04:26Z |

It replaced the desktop-only router `5BBEB783`. The desktop decision and its route log line are unchanged from it.

## Build and host gate

```powershell
pwsh tools\build\build-umd-router.ps1 [-OutputDir <dir>] [-Arch x64|x86] [-Compiler clang-cl|msvc -MsvcReason <reason>]
pwsh tools\build\test-umd-router.ps1 -HostedUmd <bc250d3d_zink.dll> -CpuUmd <bc250d3d.dll> -AppPackage <dir> [-Build <dir>]
```

`-Compiler clang-cl` is the default. It builds the router, its doubles and its harness with clang-cl of LLVM 23.1.4
and links them with `lld-link` of the same LLVM, as the D3D11 and D3D12 shells do (`tools/build/umd-compiler.ps1`). The clang-cl
flags are the msvc flags in clang-cl form, with x86-64-v3, the system-header SDK and WDK, and
`-Werror=cast-calling-convention`. `-Compiler msvc` needs `-MsvcReason`. The msvc recipe is the recipe of
`674AD261`: Visual Studio 2022 `vcvars64` (MSVC 14.44.35207, cl
19.44.35221) with the WDK 10.0.26100.0 `um` and `shared` headers from `<BC250_ROOT>\toolchain\nuget` in front of
`INCLUDE`. `/O2 /MD /W4 /WX /Zi /LD`, linked `/DEBUG /OPT:REF /OPT:ICF /PDBALTPATH:%_PDB%`. Since BD-389 both
architectures link `/MT` in place of `/MD`: a clean Windows has no `VCRUNTIME140.dll`, and without it `dwm.exe`
did not start on the device. After the link the recipe refuses an image that imports a C or C++ runtime DLL. The
same run builds
five UMD doubles from `tests/fake-umd.cpp` and the harness `tests/test-router.cpp`. Output goes to
`<BC250_ROOT>\scratch\build\umd-router` unless `-OutputDir` says otherwise.

The router of a release carries the version resource of that release (BD-166). The router is the first entry of
`UserModeDriverName` that is not the empty D3D9 entry `<>`. The kernel reads the file version of that entry once for
each adapter start, and DXGI `CheckInterfaceSupport` gives this number to a game as the user-mode driver version.
Without a version resource, games read 0.0.0.0. This recipe builds the router without one. The release build stamps
the router and every other PE file of the package (`tools/build/versionstamp.py`).

`test-umd-router.ps1` lays out the router, the doubles and three real binaries (hosted UMD, CPU UMD, the DXVK shell
with its config) and runs `test-router.exe`: each scenario in its own process on a private application hive, so no
machine state is touched and no device is opened. The gate of `674AD261` ran 68 scenarios with 0 failures (hosted
UMD `E6B944CF`, CPU UMD `4176D1DF`, shell `E748418C` with config `A9B498ED`). The old router `5BBEB783` fails 26 of
them, the application-policy ones. The desktop-route scenarios run the harness as `<layout>\dwm\dwm.exe`. They
read the record with the harness's own account as the owner, and the shells' rule over it: `route-dwm-name` (GPU,
admitted), `route-dwm-name-kill` and `route-dwm-name-fallback` (the rule stands down on the record alone, with
its `DwmForceCpu` argument 0) and `desktop-dwm-unchanged` (the last of three decisions).

## Reproducing 674AD261

The link does not use `/Brepro`, so a rebuild differs from `674AD261` in exactly five places: the COFF header
`TimeDateStamp`, the `TimeDateStamp` of the three debug directory entries and the GUID of the CodeView (RSDS)
record. The DLL holds no build path (`/PDBALTPATH:%_PDB%` leaves the PDB's file name only).
`tools/build/pe_compare.py` confirms that nothing else differs:

```
python tools/build/pe_compare.py <674AD261 bc250d3d_router.dll> <rebuilt bc250d3d_router.dll>
```

Measured on the development PC on 2026-10-03: same size (21504 bytes), five differing ranges, all in those
fields, and the rebuilt image with the reference's timestamps and GUID copied in hashes to `674AD261...` again.
The doubles and `test-router.exe` (`CCB5EBE8`) compare the same way. A build with `/Brepro` would make the hash
itself reproducible, but it would not be `674AD261`.

The recipe now uses `/Brepro` on the compiler and the linker and `/FC /d1trimfile:<repo>` on the compiler
(`docs/archive/design/reproducible-builds.md`). Two builds of one commit in two directories give the same bytes. The
comparison above stays the method for `674AD261` and for the other routers that came before this change.
