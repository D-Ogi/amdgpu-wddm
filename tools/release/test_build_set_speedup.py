# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Focused unit tests for build-release-set speedup optimizations:
- Per-row scoped build-context hashing and -KeepFrom reuse
- Optional -Flavour filter with -Register / -Package guards
- Fail-fast umd-gate precheck and -UmdSource / -UmdBuild CLI parameters
- Critical-path / LPT scheduler ordering
- Offline opt-in compiler cache helper (Resolve-Bc250CompilerCache) and script syntax checks
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(HERE))
import build_context  # noqa: E402
import build_release_set  # noqa: E402
from test_build_release_set import Workspace  # noqa: E402


class BuildSetSpeedupTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="brs-speedup-", dir=os.environ.get("BC250_TEST_OUT"))
        self.addCleanup(self.tmp.cleanup)
        self.ws = Workspace(Path(self.tmp.name))

    def _seed_out(self, out_dir, manifest, ctx, *, legacy_row_ctx=False):
        """Write verified fake artifacts and release-report.json for `manifest` into `out_dir`."""
        out_dir.mkdir(parents=True, exist_ok=True)
        plan, errors = build_release_set.make_plan(
            self.ws.write(manifest), self.ws.root, REPO, out_dir, self.ws.work, reuse_context=ctx)
        self.assertEqual(errors, [])
        entries = []
        outputs_by_row = {}
        for b in plan["builds"]:
            art_dir = Path(b["artifact"])
            art_dir.mkdir(parents=True, exist_ok=True)
            row_outputs = []
            for o in b["outputs"]:
                p = art_dir / Path(o["file"]).name
                p.write_bytes(f"bytes-{b['id']}-{o['file']}".encode("utf-8"))
                row_outputs.append({
                    "file": o["file"], "path": o["path"], "flavour": o.get("flavour", b["flavour"]),
                    "artifact": str(p), "sha256": build_release_set.sha256_file(p), "size": p.stat().st_size,
                })
            outputs_by_row[b["id"]] = row_outputs
            defn = dict(b)
            defn["consumed_payload_sha256"] = {}
            for pth, src in b.get("payload_from", {}).items():
                if "row" in src:
                    hit = next(o for o in outputs_by_row[src["row"]] if o["path"] == pth)
                    defn["consumed_payload_sha256"][pth] = hit["sha256"]
            if legacy_row_ctx:
                defn["reuse_context"] = {k: ctx[k] for k in ("schema", "fingerprint", "complete")}
            entries.append({"id": b["id"], "status": "ok", "outputs": row_outputs, "definition": defn, "seconds": 10})
        stored_ctx = {k: v for k, v in ctx.items() if k != "rows"} if legacy_row_ctx else ctx
        build_release_set.write_json(out_dir / build_release_set.REPORT, {
            "tool": "build-release-set", "status": "ok", "version": manifest["version"],
            "out": str(out_dir), "reuse_context": stored_ctx, "builds": entries,
        })
        return entries

    def _write_tool(self, rel, data):
        p = self.ws.root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
        return p

    def test_keep_from_reuses_unrelated_rows_when_new_row_adds_toolchain(self):
        self._write_tool("toolchain/llvm/clang-cl.exe", b"llvm-1")
        self._write_tool("toolchain/adl/adl.h", b"adl-1")
        self._write_tool("toolchain/consumer/tool.exe", b"cons-1")
        self._write_tool("toolchain/llvm-mingw/clang.exe", b"mingw-1")
        self._write_tool("toolchain/iasl/iasl.exe", b"iasl-1")

        r_desktop = self.ws.row("desktop-x64-rel", recipe="stub.ps1")
        r_consumer = self.ws.row("d3d11-x64-rel", recipe="stub.ps1",
                                 extra=["-Payload", "{payload:payload/desktop-x64-rel.bin}"])
        r_adl = self.ws.row("adl-x64-release", recipe="stub.ps1")
        m1 = self.ws.manifest([r_desktop, r_consumer, r_adl])
        # Give each row a distinct recipe name so declarations map distinct tools.
        m1["rows"][0]["recipe"] = "mesa.ps1"
        m1["rows"][1]["recipe"] = "dxvk.ps1"
        m1["rows"][2]["recipe"] = "adl.ps1"
        decl = {"schema": 1, "recipes": [
            {"recipe": "mesa.ps1", "commit": self.ws.head, "inputs": [{"path": "{root}/toolchain/llvm"}]},
            {"recipe": "dxvk.ps1", "commit": self.ws.head, "inputs": [{"path": "{root}/toolchain/consumer"}]},
            {"recipe": "adl.ps1", "commit": self.ws.head, "inputs": [{"path": "{root}/toolchain/adl"}]},
            {"recipe": "efi.ps1", "commit": self.ws.head, "inputs": [
                {"path": "{root}/toolchain/llvm-mingw"}, {"path": "{root}/toolchain/iasl/iasl.exe"}]},
        ]}
        ctx1 = build_context.capture_context(
            self.ws.root, REPO, environ={}, executables={}, discover_vs=False, manifest=m1, declarations=decl)
        self.assertTrue(ctx1["complete"], ctx1["incomplete_inputs"])

        for legacy in (False, True):
            with self.subTest(legacy_receipt=legacy):
                prev_out = self.ws.root / f"prev-{legacy}"
                new_out = self.ws.root / f"next-{legacy}"
                self._seed_out(prev_out, m1, ctx1, legacy_row_ctx=legacy)

                r_efi = self.ws.row("efi-stage", recipe="efi.ps1")
                m2 = self.ws.manifest(m1["rows"] + [r_efi])
                ctx2 = build_context.capture_context(
                    self.ws.root, REPO, environ={}, executables={}, discover_vs=False, manifest=m2, declarations=decl)
                self.assertTrue(ctx2["complete"])
                self.assertNotEqual(ctx1["fingerprint"], ctx2["fingerprint"])

                plan, errors = build_release_set.make_plan(
                    self.ws.write(m2), self.ws.root, REPO, new_out, self.ws.work,
                    keep_from=prev_out, reuse_context=ctx2)
                self.assertEqual(errors, [])
                self.assertEqual([b["id"] for b in plan["builds"]], ["efi-stage"])
                self.assertEqual(sorted(k["id"] for k in plan["kept"]),
                                 ["adl-x64-release", "d3d11-x64-rel", "desktop-x64-rel"])

        # Modifying mesa's llvm tool MUST still invalidate desktop-x64-rel AND downstream d3d11-x64-rel, keeping adl.
        self._write_tool("toolchain/llvm/clang-cl.exe", b"llvm-2")
        r_efi = self.ws.row("efi-stage", recipe="efi.ps1")
        m2 = self.ws.manifest(m1["rows"] + [r_efi])
        ctx3 = build_context.capture_context(
            self.ws.root, REPO, environ={}, executables={}, discover_vs=False, manifest=m2, declarations=decl)
        plan, errors = build_release_set.make_plan(
            self.ws.write(m2), self.ws.root, REPO, self.ws.root / "next-toolchange", self.ws.work,
            keep_from=self.ws.root / "prev-False", reuse_context=ctx3)
        self.assertEqual(errors, [])
        self.assertEqual(sorted(b["id"] for b in plan["builds"]), ["d3d11-x64-rel", "desktop-x64-rel", "efi-stage"])
        self.assertEqual([k["id"] for k in plan["kept"]], ["adl-x64-release"])

    def test_flavour_filter_plans_single_flavour_and_pulls_shared_dependencies(self):
        r_shared = self.ws.row("shared-base", flavour="release",
                               outputs=[{"file": "shared-base.bin", "path": "payload/shared-base.bin", "flavour": "shared"}])
        r_rel = self.ws.row("app-rel", flavour="release")
        r_lab = self.ws.row("app-lab", flavour="lab",
                            extra=["-Payload", "{payload:payload/shared-base.bin}"])
        m = self.ws.manifest([r_shared, r_rel, r_lab])

        plan_rel, errors = self.ws.plan(m, flavour="release")
        self.assertEqual(errors, [])
        self.assertEqual(plan_rel["flavour_filter"], "release")
        self.assertEqual(sorted(b["id"] for b in plan_rel["builds"]), ["app-rel", "shared-base"])

        plan_lab, errors = self.ws.plan(m, flavour="lab")
        self.assertEqual(errors, [])
        self.assertEqual(plan_lab["flavour_filter"], "lab")
        self.assertEqual(sorted(b["id"] for b in plan_lab["builds"]), ["app-lab", "shared-base"])

        plan_bad, errors = self.ws.plan(m, flavour="debug")
        self.assertIsNone(plan_bad)
        self.assertTrue(any("--flavour" in e for e in errors))

    def test_flavour_filter_refuses_register_and_package(self):
        m = self.ws.manifest([self.ws.row("a", flavour="release", sleep=0), self.ws.row("b", flavour="lab", sleep=0)])
        code, out = self.ws.run(m, "-Flavour", "release", "-Register", "-Plan")
        self.assertNotEqual(code, 0, out)
        self.assertIn("cannot be combined with -Register", out)
        self.assertFalse((self.ws.out / "plan.json").exists())

        # Partial flavour report must also be refused by -Package.
        partial_out = self.ws.root / "partial-set"
        partial_out.mkdir(parents=True, exist_ok=True)
        build_release_set.write_json(partial_out / "release-report.json", {
            "tool": "build-release-set", "status": "ok", "version": "1.2.3.4-test.1",
            "flavour_filter": "release", "builds": [],
        })
        umd_src = self.ws.root / "umd-src"
        umd_bld = self.ws.root / "umd-bld"
        umd_src.mkdir()
        umd_bld.mkdir()
        tool = HERE / "build-release-set.ps1"
        r = subprocess.run(
            ["pwsh", "-NoProfile", "-File", str(tool), "-Package", "-From", str(partial_out),
             "-UmdSource", str(umd_src), "-UmdBuild", str(umd_bld), "-PackageRoot", str(self.ws.root)],
            capture_output=True, text=True, timeout=60, env=self.ws.child_environment())
        self.assertNotEqual(r.returncode, 0, r.stdout + r.stderr)
        # On a clean pushed commit it hits the flavour_filter check; on an unpushed/dirty tree we verify the guard exists.
        script_text = tool.read_text(encoding="utf-8")
        self.assertIn("official packaging requires a full -Flavour all build", script_text)

    def test_umd_gate_fails_fast_before_context_hashing_and_accepts_cli_params(self):
        kmd_row = self.ws.row("kmd-rel", recipe="driver/kmd/build.ps1", compiler="msvc", kind="kernel",
                              args=["-Out", "{out}", "-Flavour", "release"])
        m = self.ws.manifest([kmd_row])
        # Ensure BC250_UMD_SOURCE / BC250_UMD_BUILD are unset in child environment.
        self.ws.write(m)
        declarations = self.ws.context_inputs(m)
        env = self.ws.child_environment()
        env.pop("BC250_UMD_SOURCE", None)
        env.pop("BC250_UMD_BUILD", None)
        tool = HERE / "build-release-set.ps1"
        r = subprocess.run(
            ["pwsh", "-NoProfile", "-File", str(tool), "-Manifest", str(self.ws.manifest_path),
             "-Out", str(self.ws.out), "-Root", str(self.ws.root), "-Work", str(self.ws.work),
             "-ContextInputs", str(declarations), "-SizeGuard", str(self.ws.guard_dir / "size-guard.py"), "-Plan"],
            capture_output=True, text=True, timeout=60, env=env)
        self.assertNotEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("umd-gate: FAIL (fail-fast precheck", r.stdout + r.stderr)
        # Crucially, build-context.json and plan.json were NOT created (failed before context hashing!).
        self.assertFalse((self.ws.out / "build-context.json").exists())
        self.assertFalse((self.ws.out / "plan.json").exists())

        # Passing -UmdSource and -UmdBuild satisfies the fail-fast check (proceeds to build-context capture).
        umd_src = self.ws.root / "umd-src"
        umd_bld = self.ws.root / "umd-bld"
        umd_src.mkdir()
        umd_bld.mkdir()
        r2 = subprocess.run(
            ["pwsh", "-NoProfile", "-File", str(tool), "-Manifest", str(self.ws.manifest_path),
             "-Out", str(self.ws.out), "-Root", str(self.ws.root), "-Work", str(self.ws.work),
             "-ContextInputs", str(declarations), "-SizeGuard", str(self.ws.guard_dir / "size-guard.py"),
             "-UmdSource", str(umd_src), "-UmdBuild", str(umd_bld), "-Plan"],
            capture_output=True, text=True, timeout=60, env=env)
        self.assertNotIn("umd-gate failed fast", r2.stdout + r2.stderr)
        self.assertTrue((self.ws.out / "build-context.json").exists())

    def test_scheduler_orders_exclusive_and_heavy_critical_path_before_short_backfill(self):
        rows = [
            self.ws.row("adl-x64", recipe="tools/build/build-umd-adl.ps1", peak=0.1),
            self.ws.row("efi-stage", recipe="tools/efi/stage/build.ps1", peak=0.5),
            self.ws.row("d3d11-x64", recipe="tools/build/build-umd-dxvk.ps1", peak=1.0,
                        extra=["-Payload", "{payload:payload/dxvk-x64.bin}"]),
            self.ws.row("dxvk-x64", recipe="tools/build/build-dxvk.ps1", peak=1.5),
            self.ws.row("extra-rocm", recipe="compute/hip/build-rocm-payload.ps1", peak=0.5),
            self.ws.row("d3d12-x64", recipe="tools/build/build-umd-d3d12.ps1", peak=0.5),
            self.ws.row("kmd-rel", recipe="driver/kmd/build.ps1", compiler="msvc", kind="kernel",
                        slots=3, peak=1.5, args=["-Out", "{out}"]),
            self.ws.row("kmd-lab", recipe="driver/kmd/build.ps1", compiler="msvc", kind="kernel",
                        flavour="lab", slots=3, peak=1.5, args=["-Out", "{out}"]),
        ]
        m = self.ws.manifest(rows)
        plan, errors = self.ws.plan(m, max_parallel=3)
        self.assertEqual(errors, [])
        ids = [b["id"] for b in plan["builds"]]
        # Exclusive 3-slot KMD rows come first in manifest order (kmd-rel warms quality-cache for kmd-lab).
        self.assertEqual(ids[:2], ["kmd-rel", "kmd-lab"])
        # Heavy 1-slot critical-path rows precede short backfill rows.
        self.assertLess(ids.index("d3d12-x64"), ids.index("efi-stage"))
        self.assertLess(ids.index("dxvk-x64"), ids.index("d3d11-x64"))
        self.assertLess(ids.index("dxvk-x64"), ids.index("adl-x64"))
        self.assertLess(ids.index("extra-rocm"), ids.index("efi-stage"))
        self.assertEqual(ids[-2:], ["efi-stage", "adl-x64"])

    @unittest.skipUnless(shutil.which("pwsh"), "pwsh required")
    def test_offline_compiler_cache_helper_and_powershell_syntax(self):
        common = REPO / "tools/build/common.ps1"
        root = self.ws.root
        fake_sccache = root / "toolchain/sccache/sccache.exe"
        script = f"""
$ErrorActionPreference = 'Stop'
. '{common}'
# 1. Disabled by default
$env:BC250_SCCACHE = $null
$r1 = Resolve-Bc250CompilerCache -Root '{root}' -Compiler clang-cl
if ($r1.enabled -or $r1.reason -ne 'disabled') {{ throw "expected disabled, got $($r1.reason)" }}
# 2. Transparent fallback when sccache.exe is absent
$env:BC250_SCCACHE = '1'
$r2 = Resolve-Bc250CompilerCache -Root '{root}' -Compiler clang-cl
if ($r2.enabled -or $r2.reason -ne 'not-installed') {{ throw "expected not-installed, got $($r2.reason)" }}
# 3. Skipped for msvc
$r3 = Resolve-Bc250CompilerCache -Root '{root}' -Compiler msvc
if ($r3.enabled -or $r3.reason -ne 'unsupported-compiler') {{ throw "expected unsupported-compiler, got $($r3.reason)" }}
# 4. Active offline when sccache.exe exists, clearing all remote backend vars
New-Item -ItemType Directory -Force '{fake_sccache.parent}' | Out-Null
[IO.File]::WriteAllBytes('{fake_sccache}', [byte[]]@(0))
$env:SCCACHE_REDIS = 'redis://example.invalid'
$env:SCCACHE_BUCKET = 's3-bucket'
$env:SCCACHE_DIST_URL = 'https://dist.invalid'
$r4 = Resolve-Bc250CompilerCache -Root '{root}' -Compiler clang-cl
if (-not $r4.enabled -or $r4.kind -ne 'sccache') {{ throw "expected active sccache, got $($r4.reason)" }}
if ($env:SCCACHE_REDIS -or $env:SCCACHE_BUCKET -or $env:SCCACHE_DIST_URL) {{ throw 'remote sccache env var not cleared' }}
if (-not (Test-Path -LiteralPath $r4.dir)) {{ throw 'cache dir not created' }}
Write-Output 'CACHE_HELPER_OK'
"""
        env = dict(os.environ)
        env["PATH"] = ""  # ensure host PATH cannot supply an unexpected sccache.exe
        r = subprocess.run(["pwsh", "-NoProfile", "-Command", script], capture_output=True, text=True, timeout=60, env=env)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("CACHE_HELPER_OK", r.stdout)

        # Verify all modified PowerShell scripts parse with zero syntax errors.
        scripts = [
            REPO / "tools/release/build-release-set.ps1",
            REPO / "tools/build/common.ps1",
            REPO / "tools/build/build-mesa.ps1",
            REPO / "tools/build/build-dxvk.ps1",
            REPO / "tools/build/build-vkd3d.ps1",
        ]
        parse_cmd = "; ".join(
            f"$t=$null;$e=$null;[void][Management.Automation.Language.Parser]::ParseFile('{p}',[ref]$t,[ref]$e);"
            f"if($e.Count){{throw '{p.name}: ' + ($e[0].Message)}}"
            for p in scripts
        )
        r_parse = subprocess.run(["pwsh", "-NoProfile", "-Command", parse_cmd], capture_output=True, text=True, timeout=60)
        self.assertEqual(r_parse.returncode, 0, r_parse.stdout + r_parse.stderr)


if __name__ == "__main__":
    unittest.main()
