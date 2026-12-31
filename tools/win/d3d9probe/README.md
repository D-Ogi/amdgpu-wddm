<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Test the 32-bit WPF window in issue 62

Run these checks before a change to the shared texture policy or the windowed Present path.
Keep the existing offscreen test for Direct3D 9. Its default arguments and pixel checks still apply.

## Check the runner on any host

Run the following command at the repository root.

```sh
python -B -m unittest discover -s tools/win/d3d9probe -v
```

These tests use simulated processes and registry keys. They check the result rules and cleanup.

## Check the driver tests on a Windows build PC

Use a configured [build workspace](../../../docs/build-playbook.md). Run each command in PowerShell 7 from the repository root.

1. Run the host tests for both architectures. They need no GPU.

```powershell
foreach ($arch in 'x86','x64') {
    pwsh -NoProfile -File tools/build/build-umd-d3d12.ps1 -Arch $arch -OutputDir "$env:BC250_ROOT\scratch\wpf62\host-$arch"
    if ($LASTEXITCODE) { throw "Host tests failed for $arch" }
}
```

The heap test counts CPU views at the allocation callback. It checks release after the progress fence.
It cannot measure the address space of a Windows process.

2. Run the engine harness on a compatible GPU with the matching engine DLLs.

```powershell
foreach ($arch in 'x86','x64') {
    pwsh -NoProfile -File tools/build/build-engine-ddi.ps1 -Device -Arch $arch -OutputDir "$env:BC250_ROOT\scratch\wpf62\engine-$arch"
    if ($LASTEXITCODE) { throw "Engine tests failed for $arch" }
}
```

The harness runs with immediate and deferred recording. It supplies both allocation outcomes through the existing memory stub.
It opens the A8 destination and checks the selected source after two different clears.
It models kernel callbacks. Only the desktop test checks the final picture.

3. Build the x86 probe with the unpacked SDK packages.

```powershell
pwsh -NoProfile -File tools/win/d3d9probe/build.ps1 -Arch x86 -Kits "$env:BC250_ROOT\toolchain\nuget" -Out "$env:BC250_ROOT\scratch\wpf62\probe"
```

## Run the desktop tests on the BC-250

Use an unlocked Windows 11 desktop with SDR, .NET Framework 4.8, Python 3 and the GPU Engine performance counters.
Keep the test window visible. Avoid remote sessions and overlays.

1. Copy `wpf62.py`, `WpfWindow.cs` and the x86 `d3d9probe.exe` to one directory.
2. Open an elevated terminal in that directory.

The runner uses temporary executable names. It writes the per-program Experiment value in the 64-bit HKLM view for the forced controls.
It deletes those profiles on exit or a child timeout. A machine-wide override stops the run.
The default cases use no profile.

3. Run the stock control with tester.39v10 installed.

```powershell
python wpf62.py --probe .\d3d9probe.exe --stock --out stock
```

Only the default x86 GPU window must stay white on this run.
The x64 GPU window, x86 software window and x86 GPU window with `private-tiled` must pass.
A crash or a missing driver cannot satisfy the control.

4. Run the same files with the candidate driver on the same Windows build.

```powershell
python wpf62.py --probe .\d3d9probe.exe --baseline stock --out candidate
```

All four windows must show the expected RGB values at 384x261, after repaint and after resize to 512x337.
The GPU cases also require D3D9On12, the D3D12 driver and GPU activity during repaint.

Each run starts three Linear controls, one Probe control and one default process for the address space test.
Each process keeps 16, 32 and 64 private targets live in turn. It repeats the sequence three times.
The probe samples free virtual address space and the largest free region before allocation, at peak and after release.
It also opens a shared X8 texture after the measurements.

5. Keep each new output directory with the driver version and the Windows build.

Each directory contains the child logs and `result.json`. All address space values use bytes.
The test compares peak loss, growth from 16 to 64 targets, fragmentation and drift after release.
It allows the worst Linear loss plus twice the observed spread, with at least 8 MiB of margin.
A spread above 32 MiB invalidates calibration. A peak limit of 128 MiB or more also invalidates it.
Probe must exceed the local Linear peak limit. The candidate must meet both the local and stock limits.
These thresholds are test settings. Review the raw samples before changing them.

Omit `--baseline` for a local comparison only. Use both runs for release evidence.
