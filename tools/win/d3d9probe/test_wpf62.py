# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Portable negative controls for the issue 62 lab runner."""
from pathlib import Path
import json
import tempfile
import unittest
from unittest.mock import patch
import subprocess
import types

import wpf62 as w


def trace(per_texture=0, leak=0, fragment=0):
    rows = [w.VA_ROUTE]
    for cycle, count, phase in w.SAMPLES:
        loss = (cycle - 1) * leak + (per_texture * count if phase == "peak" else 0)
        free = (1500 - loss) * w.MIB
        largest = (900 - loss - (fragment if phase == "peak" else 0)) * w.MIB
        rows.append(f"VA cycle={cycle} count={count} phase={phase} free={free} largest={largest}")
    return "\n".join(rows + ["VA_SHARED hr=0x00000000"])


def window(bits=32, white=False):
    if white:
        return "bits=32\nframe=0 size=384x261 picture=White"
    return "\n".join(f"bits={bits}\nframe={i} size={size} picture=Match"
                     for i, size in enumerate(("384x261", "384x261", "512x337")))


class Registry:
    KEY_WOW64_64KEY, KEY_READ, KEY_SET_VALUE, HKEY_LOCAL_MACHINE, REG_SZ = 256, 1, 2, 3, 4

    def __init__(self):
        self.keys = {}
        self.open_handles = set()

    def OpenKey(self, hive, path, reserved, access):
        if path not in self.keys:
            raise FileNotFoundError
        return w.contextlib.nullcontext(path)

    def CreateKeyEx(self, hive, path, reserved, access):
        assert access == self.KEY_SET_VALUE | self.KEY_WOW64_64KEY and path not in self.keys
        self.keys[path] = None
        self.open_handles.add(path)

        @w.contextlib.contextmanager
        def handle():
            try:
                yield path
            finally:
                self.open_handles.remove(path)

        return handle()

    def SetValueEx(self, key, name, reserved, kind, value):
        assert key in self.open_handles
        self.keys[key] = value

    def DeleteKeyEx(self, hive, path, view, reserved):
        assert view == self.KEY_WOW64_64KEY
        assert path not in self.open_handles, "CreateKeyEx handle must be closed before DeleteKeyEx"
        del self.keys[path]


class TestWindow(unittest.TestCase):
    def test_white_is_only_a_stock_control(self):
        w.check_window(32, window(white=True), 3, True)
        with self.assertRaises(ValueError):
            w.check_window(32, window(white=True), 3)
        with self.assertRaises(ValueError):
            w.check_window(32, window(), 0, True)

    def test_wrong_route_failed_worker_or_stale_image(self):
        for log, rc in ((window(64), 0), (window(), 2), (window().replace("frame=1", "frame=0"), 0),
                        (window().replace("512x337", "384x261"), 0), ("", 3)):
            with self.assertRaises(ValueError):
                w.check_window(32, log, rc)

    def test_invalid_va_data(self):
        good = trace()
        for bad in (good.replace("bits=32", "bits=64"), good.replace("cycle=1", "cycle=2"),
                    good.replace("VA_SHARED", "missing"), good.replace("count=32", "count=48"),
                    good.replace("largest=", "largest=999"), good.replace("phase=peak", "phase=unknown")):
            with self.assertRaises(ValueError):
                w.measure(bad)

    def test_noisy_and_insensitive_controls(self):
        linear = w.measure(trace())
        with self.assertRaisesRegex(ValueError, "Inconclusive"):
            w.compare([linear] * 3, linear, linear)
        with self.assertRaisesRegex(ValueError, "Unstable"):
            w.limits([linear, linear, w.measure(trace(1))])

    def test_va_regressions(self):
        linear, probe = w.measure(trace()), w.measure(trace(4))
        w.compare([linear] * 3, probe, linear)
        for sample in (probe, w.measure(trace(leak=8)), w.measure(trace(fragment=48))):
            with self.assertRaises(ValueError):
                w.compare([linear] * 3, probe, sample)
        with self.assertRaises(ValueError):
            w.compare([w.measure(trace(1))] * 3, probe, w.measure(trace(1)), [linear] * 3)

    def test_profiles_are_scoped_even_on_timeout(self):
        reg = Registry()
        with self.assertRaises(TimeoutError):
            with w.profile(reg, "test.exe", "private-tiled"):
                self.assertEqual(list(reg.keys.values()), ["private-tiled"])
                raise TimeoutError
        self.assertFalse(reg.keys)
        reg.keys[w.ROOT + "\\Applications\\test.exe"] = "untouched"
        with self.assertRaises(ValueError):
            with w.profile(reg, "test.exe", "private-tiled"):
                self.fail()
        self.assertEqual(list(reg.keys.values()), ["untouched"])

    def test_timeout_preserves_evidence(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            probe = out / "probe.exe"
            probe.touch()
            reg = Registry()
            args = types.SimpleNamespace(probe=probe, stock=False, out=out, baseline=None)
            timeout = subprocess.TimeoutExpired("probe", 180, output=b"last sample")
            with patch.object(w, "build_window", return_value=probe), patch.object(subprocess, "run", side_effect=timeout), \
                    patch("builtins.print"), self.assertRaisesRegex(ValueError, "timeout"):
                w.run(args, out, reg)
            self.assertFalse(reg.keys)
            self.assertEqual((out / "probe.log").read_bytes(), b"last sample")
            report = json.loads((out / "result.json").read_text())
            self.assertEqual(report["cases"]["probe"]["timeout_seconds"], 180)
            self.assertEqual(report["run"], "local comparison only")

    def test_stock_then_candidate(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            probe = root / "probe.exe"
            probe.touch()
            reg = Registry()
            names = set()

            def worker(argv, **kwargs):
                exe = argv[0]
                self.assertNotIn(exe.name, names)
                names.add(exe.name)
                setting = reg.keys.get(w.ROOT + "\\Applications\\" + exe.name)
                if "--va" in argv:
                    text = trace(4 if setting == "private-tiled" else 0)
                else:
                    bits = int(exe.read_text())
                    text = window(bits, stock and bits == 32 and argv[1] == "gpu" and not setting)
                return subprocess.CompletedProcess(argv, 3 if "White" in text else 0, text.encode())

            def build(work, bits):
                binary = work / str(bits)
                binary.write_text(str(bits))
                return binary

            for stock in (True, False):
                out = root / ("stock" if stock else "candidate")
                out.mkdir()
                args = types.SimpleNamespace(probe=probe, stock=stock, out=out,
                                             baseline=None if stock else root / "stock")
                with patch.object(w, "build_window", build), patch.object(subprocess, "run", worker), \
                        patch("builtins.print"):
                    w.run(args, root, reg)
                self.assertFalse(reg.keys)
                self.assertTrue((out / "result.json").is_file())
            self.assertEqual(len(names), 18)


if __name__ == "__main__":
    unittest.main()
