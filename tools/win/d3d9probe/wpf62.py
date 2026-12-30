# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Run the issue 62 controls on an unlocked, interactive Windows desktop."""
import argparse
import contextlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import uuid

ROOT = r"SOFTWARE\amdgpu-wddm\D3D12"
MIB = 1024 * 1024
SAMPLES = [(cycle, count, phase) for cycle in (1, 2, 3) for count in (16, 32, 64)
           for phase in ("before", "peak", "after")]
VA_ROW = re.compile(r"VA cycle=(\d+) count=(\d+) phase=(\w+) free=(\d+) largest=(\d+)")
VA_ROUTE = "VA_ROUTE bits=32 on12=1 umd=amdgpu_wddm_d3d1232.dll"


def measure(text):
    """Measure losses relative to a fresh process, including any views retained between batches."""
    rows = {}
    if text.splitlines().count(VA_ROUTE) != 1:
        raise ValueError("Missing or ambiguous x86 driver route")
    if text.splitlines().count("VA_SHARED hr=0x00000000") != 1:
        raise ValueError("Missing or failed x86 shared-resource round trip")
    for line in text.splitlines():
        if not line.startswith("VA "):
            continue
        row = VA_ROW.fullmatch(line)
        if not row:
            raise ValueError("Invalid VA sample: " + line)
        cycle, count, phase, free, largest = row.groups()
        key = (int(cycle), int(count), phase)
        if key in rows or not 0 < int(largest) <= int(free) <= 2**32:
            raise ValueError("Duplicate or impossible VA sample: " + line)
        rows[key] = (int(free), int(largest))
    if list(rows) != SAMPLES:
        raise ValueError("Incomplete or reordered VA samples")

    def loss(index):
        start = rows[1, 16, "before"][index]
        return max(0, start - min(value[index] for value in rows.values()))

    def drift(index):
        return max(0, rows[1, 64, "after"][index] - rows[3, 64, "after"][index])

    return {"peak": loss(0), "fragmentation": loss(1), "drift": drift(0), "hole_drift": drift(1),
            "growth": max(0, rows[1, 16, "peak"][0] - rows[1, 64, "peak"][0])}


def limits(linear):
    # Three fresh Linear processes estimate noise. A noisy control cannot waive a large regression.
    if len(linear) < 3:
        raise ValueError("Need three fresh Linear controls")
    result = {}
    for key in ("peak", "fragmentation", "drift", "hole_drift", "growth"):
        values = [sample[key] for sample in linear]
        spread = max(values) - min(values)
        if spread > 32 * MIB:
            raise ValueError(f"Unstable Linear control for {key}, repeat on a quiet desktop")
        result[key] = max(values) + max(8 * MIB, 2 * spread)
    if result["peak"] >= 128 * MIB:
        raise ValueError("Linear control already consumes half the 256 MiB workload")
    return result


def compare(linear, probe, default, stock=None):
    bounds = limits(linear)
    local_peak = bounds["peak"]
    if stock is not None:
        previous = limits(stock)
        bounds = {key: min(value, previous[key]) for key, value in bounds.items()}
    if probe["peak"] <= local_peak:
        raise ValueError("Inconclusive VA control: forced Probe did not exceed the Linear range")
    over = [f"{key} {default[key]} > {limit}" for key, limit in bounds.items() if default[key] > limit]
    if over:
        raise ValueError("x86 default VA loss in bytes: " + ", ".join(over))
    return bounds


def check_window(bits, output, status, expect_white=False):
    sizes = ["384x261", "384x261", "512x337"]
    frames = [f"frame={i} size={size} picture=Match" for i, size in enumerate(sizes)]
    if expect_white:
        frames = ["frame=0 size=384x261 picture=White"]
    lines = output.splitlines()
    routes = [line.split()[0] for line in lines if line.startswith("bits=")]
    if (status != (3 if expect_white else 0) or routes != [f"bits={bits}"] * len(frames)
            or [line for line in lines if line.startswith("frame=")] != frames):
        raise ValueError(f"WPF exit {status}, expected {bits}-bit " +
                         ("stock white window" if expect_white else "three correct frames"))


@contextlib.contextmanager
def profile(reg, name, experiment):
    # The release shell reads the 64-bit HKLM view for both architectures. Use only a fresh test name.
    view = reg.KEY_WOW64_64KEY
    hive = reg.HKEY_LOCAL_MACHINE
    path = ROOT + "\\Applications\\" + name
    try:
        with reg.OpenKey(hive, path, 0, reg.KEY_READ | view):
            raise ValueError("Test profile already exists")
    except FileNotFoundError:
        pass
    if not experiment:
        yield
        return
    created = False
    try:
        with reg.CreateKeyEx(hive, path, 0, reg.KEY_SET_VALUE | view) as key:
            created = True
            reg.SetValueEx(key, "Experiment", 0, reg.REG_SZ, experiment)
        yield
    finally:
        if created:
            reg.DeleteKeyEx(hive, path, view, 0)


def build_window(work, bits):
    framework = Path(os.environ["SystemRoot"]) / "Microsoft.NET" / "Framework" / "v4.0.30319"
    arch = "x86" if bits == 32 else "x64"
    output = work / f"wpf-{arch}.exe"
    refs = [framework / "WPF" / (name + ".dll") for name in ("WindowsBase", "PresentationCore",
                                                              "PresentationFramework")]
    subprocess.run([framework / "csc.exe", "/nologo", "/target:exe", "/platform:" + arch, "/out:" + str(output),
                    "/reference:System.Xaml.dll,System.Drawing.dll,System.Management.dll",
                    *("/reference:" + str(ref) for ref in refs), Path(__file__).with_name("WpfWindow.cs")],
                   check=True, timeout=60)
    return output


def run(args, work, reg):
    # A machine list would be appended to each profile. Leave it intact and reject that comparison.
    try:
        with reg.OpenKey(reg.HKEY_LOCAL_MACHINE, ROOT, 0, reg.KEY_READ | reg.KEY_WOW64_64KEY) as key:
            if reg.QueryValueEx(key, "Experiment")[0] not in ("", "none"):
                raise ValueError("Machine-wide Experiment would contaminate the run")
    except FileNotFoundError:
        pass
    env = os.environ.copy()
    env.pop("AMDGPU_WDDM_D3D12_EXPERIMENT", None)
    windows = {bits: build_window(work, bits) for bits in (32, 64)}
    kind = "stock control" if args.stock else "candidate" if args.baseline else "local comparison only"
    report = {"run": kind, "stock_control": args.stock, "os": platform.version(), "cases": {}, "errors": []}

    def launch(label, binary, experiment, command, timeout):
        exe = work / ("wpf62-" + uuid.uuid4().hex + ".exe")
        if len(str(exe)) >= 260:
            raise ValueError("Temporary executable path exceeds the profile lookup limit")
        shutil.copyfile(binary, exe)
        print(f"{label} {exe.name} Experiment={experiment or '<unset>'}", flush=True)
        case = report["cases"][label] = {"executable": exe.name, "experiment": experiment}
        log = args.out / (label + ".log")
        with profile(reg, exe.name, experiment):
            try:
                child = subprocess.run([exe, *command], env=env, timeout=timeout, stdout=subprocess.PIPE,
                                       stderr=subprocess.STDOUT)
            except subprocess.TimeoutExpired as exc:
                log.write_bytes(exc.stdout or b"")
                case["timeout_seconds"] = timeout
                raise ValueError(f"timeout after {timeout} seconds") from exc
        output = child.stdout.decode("utf-8", errors="replace")
        log.write_bytes(child.stdout)
        case["exit"] = child.returncode
        return child.returncode, output

    for name, bits, mode, switch in (
        ("software", 32, "software", None), ("gpu64", 64, "gpu", None),
        ("probe32", 32, "gpu", "private-tiled"), ("default32", 32, "gpu", None)
    ):
        try:
            rc, output = launch(name, windows[bits], switch, [mode], 40)
            check_window(bits, output, rc, args.stock and name == "default32")
        except ValueError as exc:
            report["errors"].append(f"{name}: {exc}")

    samples = {}
    controls = ("linear1", "linear2", "linear3")
    for name, switch in [*((key, "private-tiled-off") for key in controls),
                         ("probe", "private-tiled"), ("default", None)]:
        try:
            rc, output = launch(name, args.probe, switch, ["--mode", "on12", "--va"], 180)
            if rc:
                raise ValueError(f"d3d9probe exit {rc}")
            samples[name] = measure(output)
        except ValueError as exc:
            report["errors"].append(f"{name}: {exc}")
    report["va_bytes"] = samples
    if len(samples) == 5:
        try:
            baseline = None
            if args.baseline:
                previous = json.loads((args.baseline / "result.json").read_text(encoding="utf-8"))
                if (previous.get("stock_control") is not True or previous.get("errors") != []
                        or previous.get("os") != report["os"] or "limits" not in previous):
                    raise ValueError("Need a passing stock control from the same Windows build")
                baseline = [measure((args.baseline / (key + ".log")).read_text(encoding="utf-8", errors="replace"))
                            for key in controls]
            report["limits"] = compare([samples[key] for key in controls], samples["probe"], samples["default"],
                                       baseline)
        except (ValueError, OSError) as exc:
            report["errors"].append(str(exc))
    (args.out / "result.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    if report["errors"]:
        raise ValueError("\n".join(report["errors"]))
    print("PASS " + kind)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probe", type=Path, required=True, help="x86 d3d9probe.exe from this tree")
    parser.add_argument("--out", type=Path, required=True, help="new directory for logs and verdict")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--stock", action="store_true", help="39v10 control, require a white x86 default")
    group.add_argument("--baseline", type=Path, help="also enforce the limits of this stock run")
    args = parser.parse_args()
    if sys.platform != "win32" or not args.probe.is_file():
        parser.error("Use Windows with the x86 probe built first")
    import winreg
    args.out.mkdir(parents=True, exist_ok=False)
    with tempfile.TemporaryDirectory(prefix="wpf62-") as tmp:
        run(args, Path(tmp), winreg)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f"FAIL {error}")
