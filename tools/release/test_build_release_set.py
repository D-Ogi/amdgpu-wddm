"""Self-test of the release set build (tools/release/build-release-set.ps1 and build_release_set.py).

    python -m unittest discover -s tools/release -p test_build_release_set.py   # the 'release-build-set' gate of quick.ps1

Each test makes a throwaway workspace: a recipe repository with stub recipes and a bare "published" remote, a stub
size guard that reports the numbers the test gives it, and a release manifest. The unit tests run the schema, the plan
and the gates in process: the example manifest is valid, an unpushed commit, an AI agent named in a commit and an
implicit or refused compiler fail their gates, the names of the models this project runs on the GPU do not, and the
collection of a build's outputs takes the PDB that each image names, not another file of that name.
The end-to-end tests run build-release-set.ps1 (pwsh 7 on PATH; skipped without it): the scheduler keeps to -MaxParallel
and to the disk budget, -Plan builds nothing, the gates refuse an unpushed commit, an AI trailer and an implicit
compiler through the tool, and a failed build fails the release set and keeps its log while its tree goes. A tree
comes from the first checkout of its commit whose module stores hold every submodule commit, and -Plan fails the
commits gate when no checkout does (BD-285).
BC250_TEST_OUT, when set, holds the temporary trees (quick.ps1 keeps them off drive C:).
"""
import copy
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import unittest

import build_release_set
import build_context
from test_provenance import git, remove_tree
from test_symbols import msf_pdb_bytes, pe_bytes

OUT = os.environ.get("BC250_TEST_OUT") or None
# The fixture commits as test@example.com (test_provenance.git): that is the fork. A simulated upstream commit carries
# an identity of its own.
FORK_EMAIL = "test@example.com"
FORK_ID = f"test <{FORK_EMAIL}>"
UPSTREAM_ID = "Upstream Author <dev@upstream.example>"
HERE = Path(__file__).resolve().parent
TOOL = HERE / "build-release-set.ps1"
GB = 10 ** 9

# A recipe that sleeps, records when it ran, and writes one output. -Payload is a file of another row, whose hash
# goes into the output, so that the order of two builds shows in the bytes.
STUB = b"""param([string]$Out, [string]$Name, [double]$Sleep = 0, [switch]$Fail,
    [ValidateSet('clang-cl', 'msvc')][string]$Compiler, [string]$Events, [string]$Payload, [string]$Version)
"recipe $Name start, compiler $Compiler, version $Version"
if ($Events) { New-Item -ItemType Directory -Force $Events | Out-Null; [IO.File]::WriteAllText((Join-Path $Events "$Name.start"), [string][DateTime]::UtcNow.Ticks) }
Start-Sleep -Milliseconds ([int]($Sleep * 1000))
if ($Fail) { "recipe $Name fails on purpose"; exit 1 }
$text = "built $Name $Compiler $Version"
if ($Payload) { $text += ' from ' + (Get-FileHash -LiteralPath $Payload).Hash }
[IO.File]::WriteAllText((Join-Path $Out "$Name.bin"), $text)
if ($Events) { [IO.File]::WriteAllText((Join-Path $Events "$Name.end"), [string][DateTime]::UtcNow.Ticks) }
"""
# A recipe that writes a PE image and stamps the release version into it as its last step, as the real recipes do.
PESTUB = b"""param([string]$Out, [string]$Name, [ValidateSet('clang-cl', 'msvc')][string]$Compiler, [string]$Version,
    [string]$Image, [string]$Stamp, [string]$Inf, [string]$Python)
$dll = Join-Path $Out "$Name.dll"
Copy-Item -LiteralPath $Image $dll
& $Python -I $Stamp stamp --version $Version --inf $Inf --name amdgpu_wddm_d3d12.dll $dll
exit $LASTEXITCODE
"""
# A host test with two summary lines, as the RADV queue tests print them.
HOSTTEST = b"""param([string]$Build)
if (-not (Test-Path -LiteralPath $Build)) { "no build $Build"; exit 2 }
'case one: checks=3, failures=0, skipped=1'
'case two: checks=4, failures=0, skipped=0'
'PASSED: 0 failure(s)'
"""
# A recipe without -Compiler: its rows may name msvc (with a reason), never clang-cl.
PLAIN = b"""param([string]$Out)
[IO.File]::WriteAllText((Join-Path $Out 'plain.bin'), 'plain')
"""
GUARD = b"""import json, sys, time
from pathlib import Path
here = Path(__file__).resolve().parent
c = json.loads((here / 'config.json').read_text())
now = int(time.time())
(here / 'size-latest.json').write_text(json.dumps({
    'utc': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime(now)), 'epoch': now, 'counted_bytes': c['counted'],
    'warn_line_bytes': c['warn'], 'release_line_bytes': c['warn'], 'free_bytes': c['free'],
    'free_warn_bytes': c['free_warn'], 'free_floor_bytes': c['free_warn']}))
over = c['counted'] >= c['warn'] or c['free'] <= c['free_warn']
print('stub size %s: counted %d' % ('OVER' if over else 'ok', c['counted']))
sys.exit(1 if over else 0)
"""


class Workspace:
    def __init__(self, base):
        self.base = Path(base)
        self.root = self.base / "ws"
        self.remotes = self.base / "remotes"
        self.root.mkdir()
        self.remotes.mkdir()
        self.repo = self.root / "recipes"
        self.repo.mkdir()
        git(self.repo, "init", "-q")
        git(self.repo, "symbolic-ref", "HEAD", "refs/heads/main")
        git(self.repo, "config", "core.autocrlf", "false")
        (self.repo / "README.txt").write_bytes(b"recipes of a test release set\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "the previous release")
        self.base_commit = git(self.repo, "rev-parse", "HEAD")
        for name, data in (("stub.ps1", STUB), ("hosttest.ps1", HOSTTEST), ("plain.ps1", PLAIN)):
            (self.repo / name).write_bytes(data)
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "stub recipes")
        self.head = git(self.repo, "rev-parse", "HEAD")
        self.remote = self.remotes / "recipes.git"
        git(self.remotes, "init", "-q", "--bare", str(self.remote))
        git(self.repo, "remote", "add", "origin", str(self.remote))
        git(self.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
        git(self.repo, "fetch", "-q", "origin")
        self.guard_dir = self.base / "guard"
        self.guard_dir.mkdir()
        (self.guard_dir / "size-guard.py").write_bytes(GUARD)
        self.set_disk(counted=0, warn=1000 * GB, free=1000 * GB, free_warn=0)
        self.out = self.root / "out"
        self.work = self.base / "bt"
        self.events = self.root / "events"
        self.manifest_path = self.base / "release.json"

    def module_checkouts(self):
        """BD-285: one repository "mod" with a submodule "sub" that has a submodule "inner", in three checkouts of the
        same commit: mod-bare (a plain clone, no module store), mod-half (sub initialised, inner not) and mod-full
        (every module store). Returns the commit."""
        def repo(name, text):
            path = self.root / name
            path.mkdir()
            git(path, "init", "-q")
            git(path, "symbolic-ref", "HEAD", "refs/heads/main")
            (path / f"{name}.txt").write_text(text, encoding="utf-8")
            git(path, "add", "-A")
            git(path, "commit", "-q", "-m", text)
            return path
        repo("innersrc", "inner")
        sub = repo("subsrc", "sub")
        git(sub, "submodule", "add", "-q", str(self.root / "innersrc"), "inner")
        git(sub, "commit", "-q", "-m", "inner")
        full = repo("mod-full", "mod")
        git(full, "submodule", "add", "-q", str(sub), "sub")
        git(full, "submodule", "update", "-q", "--init", "--recursive")
        git(full, "commit", "-q", "-m", "sub")
        git(self.root, "clone", "-q", str(full), "mod-bare")
        git(self.root, "clone", "-q", str(full), "mod-half")
        git(self.root / "mod-half", "submodule", "update", "-q", "--init")
        return git(full, "rev-parse", "HEAD")

    def set_disk(self, **numbers):
        (self.guard_dir / "config.json").write_text(json.dumps(numbers), encoding="utf-8")

    def commit(self, message, name="change.txt"):
        (self.repo / name).write_text(message, encoding="utf-8")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", message)
        return git(self.repo, "rev-parse", "HEAD")

    def row(self, rid, sleep=2, peak=1, extra=(), commit=None, **fields):
        r = {"id": rid, "component": "stub", "flavour": "release", "arch": "x64", "repo": "recipes",
             "commit": commit or self.head, "recipe": "stub.ps1",
             "args": ["-Out", "{out}", "-Name", rid, "-Sleep", str(sleep), "-Compiler", "clang-cl",
                      "-Events", "{root}/events", "-Version", "{version}", *extra],
             "compiler": "clang-cl", "kind": "user", "deterministic": True, "tree": "shared", "disk_peak_gb": peak,
             "outputs": [{"file": f"{rid}.bin", "path": f"payload/{rid}.bin"}]}
        r.update(fields)
        return r

    def manifest(self, rows, recipe_commit=None):
        return {"schema": 1, "release": "t1", "version": "1.2.3.4-test.1", "recipe_repository": "recipes",
                "recipe_commit": recipe_commit or self.head,
                "repositories": {"recipes": {"url": str(self.remote), "checkouts": ["recipes"],
                                             "base": self.base_commit}},
                "rows": rows, "containment": []}

    def write(self, manifest):
        self.manifest_path.write_text(json.dumps(manifest, indent=1), encoding="utf-8")
        return self.manifest_path

    def plan(self, manifest, **kw):
        self.write(manifest)
        kw.setdefault('reuse_context', build_context.capture_context(self.root, HERE.parents[1], environ={},
                                                                     executables={}, discover_vs=False))
        return build_release_set.make_plan(self.manifest_path, self.root, HERE.parents[1], self.out, self.work, **kw)

    def child_environment(self):
        # These recipes write tiny text files. No VS/SDK scan or user tool configuration belongs to this fixture.
        excluded = set(build_context.ENVIRONMENT) - {'PATH', 'PATHEXT'}
        excluded.add('PROGRAMFILES(X86)')
        return {k: v for k, v in os.environ.items() if k.upper() not in excluded and not k.upper().startswith('BC250_TOOL_')}

    def context_inputs(self, manifest):
        """The audited-input declaration of every recipe the manifest names (build-release-set -ContextInputs, which
        refuses an undeclared recipe since c7fc36dd6). Every launcher of the tool in these tests passes it."""
        declarations = self.root / 'context-inputs.json'
        recipes = []
        for row in manifest['rows']:
            commit = row.get('recipe_commit') or (row['commit'] if row['repo'] == manifest['recipe_repository'] else manifest['recipe_commit'])
            recipes.append({'recipe': row['recipe'], 'commit': commit, 'inputs': [
                {'path': '{root}/toolchain', 'required': False}, {'path': '{root}/scratch/py', 'required': False}]})
        declarations.write_text(json.dumps({'schema': 1, 'recipes': recipes}), encoding='utf-8')
        return declarations

    def run(self, manifest, *extra, timeout=600):
        self.write(manifest)
        declarations = self.context_inputs(manifest)
        r = subprocess.run(["pwsh", "-NoProfile", "-File", str(TOOL), "-Manifest", str(self.manifest_path),
                            "-Out", str(self.out), "-Root", str(self.root), "-Work", str(self.work),
                            "-ContextInputs", str(declarations),
                            "-SizeGuard", str(self.guard_dir / "size-guard.py"), *extra],
                           capture_output=True, text=True, timeout=timeout, env=self.child_environment())
        return r.returncode, r.stdout + r.stderr

    def intervals(self):
        """id -> (start, end) in ticks, from the files the stub recipe wrote."""
        out = {}
        for start in self.events.glob("*.start"):
            end = start.with_suffix(".end")
            out[start.stem] = (int(start.read_text()), int(end.read_text()) if end.exists() else None)
        return out

    def report(self):
        return read_report(self.out / "release-report.json")


# BD-345: the tool writes release-report.json to a part file and moves it over the report (Write-Json in
# build-release-set.ps1). While Windows replaces the file, an open of it fails with a sharing violation, which Python
# raises as PermissionError. A test that polls the report while the scheduler runs (test_build_set_checkpoint) then
# failed with an error that says nothing about the tool. The reader tries again for a short bound; past the bound the
# last error goes to the caller, so a file that stays locked still fails the test. A FileNotFoundError and a partial
# document are not retried here: the callers decide about those.
REPORT_RETRY_SECONDS = 5.0
REPORT_RETRY_STEP = 0.05


def read_report(path, bound=REPORT_RETRY_SECONDS, step=REPORT_RETRY_STEP, on_refused=None):
    deadline = time.monotonic() + bound
    while True:
        try:
            return json.loads(Path(path).read_text(encoding="utf-8-sig"))
        except PermissionError:
            if time.monotonic() >= deadline:
                raise
            if on_refused:
                on_refused()
            time.sleep(step)


def most_at_once(intervals):
    points = sorted([(s, 1) for s, e in intervals.values()] + [(e, -1) for s, e in intervals.values()],
                    key=lambda p: (p[0], p[1]))
    now = best = 0
    for _, step in points:
        now += step
        best = max(best, now)
    return best


PARAMS = ["Out", "Name", "Sleep", "Fail", "Compiler", "Events", "Payload", "Version"]


# A commit message that attributes a rule to the repository owner with a date. The literal is split so that this
# file does not match the pattern it tests.
OWNER_QUOTE = "fix a thing\n\nThe driver sets the value (own" "er, 2026-10-08).\n"


class ReleaseSetPlanAndGates(unittest.TestCase):
    """build_release_set.py in process: no pwsh, no build."""

    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="release-set-", dir=OUT)
        self.ws = Workspace(self.tmp)

    def tearDown(self):
        remove_tree(self.tmp)

    def gates(self, manifest, allow_unpushed=False):
        plan, errors = self.ws.plan(manifest)
        self.assertEqual(errors, [])
        params = {f"{r['commit']}:{r['recipe']}": {"params": PARAMS if r["recipe"] == "stub.ps1" else ["Out"]}
                  for r in plan["recipes"]}
        result = build_release_set.run_gates(plan, params, allow_unpushed)
        return result, {g["name"]: g for g in result["gates"]}

    def test_the_recipe_checkout_expands_repo(self):
        # BD-326 (a): the release manifests name the recipe repository with the checkout "{repo}". recipe_checkout()
        # joined it to root, found nothing, and every row whose recipe commit moved was built again.
        ws = self.ws
        table = {"recipes": {"url": str(ws.remote), "checkouts": ["{repo}"]}}
        found = build_release_set.recipe_checkout(ws.root / "elsewhere", table, "recipes", ws.repo)
        self.assertEqual(found, ws.repo)
        c1 = ws.head
        c2 = ws.commit("a change outside the recipe directory")
        self.assertIsNone(build_release_set.recipe_difference(found, c1, c2, "sub/stub.ps1"))
        # Negative controls: a path under root still resolves, a missing one or an unknown repository does not, and
        # without a checkout the row keeps the old reason.
        self.assertEqual(build_release_set.recipe_checkout(ws.root, {"recipes": {"checkouts": ["recipes"]}},
                                                           "recipes", ws.root / "nothing"), ws.repo)
        self.assertIsNone(build_release_set.recipe_checkout(ws.root, {"recipes": {"checkouts": ["missing"]}},
                                                            "recipes", ws.repo))
        self.assertIsNone(build_release_set.recipe_checkout(ws.root, table, "other", ws.repo))
        self.assertEqual(build_release_set.recipe_difference(None, c1, c2, "sub/stub.ps1"),
                         "no checkout of the recipe repository")

    def test_the_ledger_gate_reads_the_manifest_pins(self):
        # BD-326 (b): before -Register the row pins are only in the manifest; the plan-mode ledger gate gets them.
        manifest = self.ws.manifest([self.ws.row("a", sleep=0), self.ws.row("b", sleep=0)])
        doc = build_release_set.ledger_pins(manifest)
        self.assertEqual(len(doc["files"]), 2)
        outputs = [(r, o) for r in manifest["rows"] for o in r.get("outputs") or []]
        self.assertEqual(len(doc["files"]), len(outputs))
        for f, (r, o) in zip(doc["files"], outputs):
            self.assertEqual(f["path"], o["path"])
            self.assertEqual(f["flavour"], r["flavour"])
            self.assertEqual(f["built_from"], {"repo": r["repo"], "commit": r["commit"], "row": r["id"]})
            self.assertNotIn("sha256", f)
        # Review finding 1: ledger.py reads the submodule gitlink pins from "repositories"; and a row's inputs go into
        # built_from as make_rows() writes them at -Register.
        self.assertEqual(doc["repositories"], manifest["repositories"])
        inputs = {"engine": {"repo": "recipes", "commit": self.ws.head, "paths": ["sub"]}}
        with_inputs = build_release_set.ledger_pins(self.ws.manifest([self.ws.row("c", sleep=0, inputs=inputs)]))
        self.assertEqual(with_inputs["files"][0]["built_from"]["inputs"], inputs)
        # The set script writes the file with this verb and gives exactly that file to the ledger check.
        src = (HERE / "build-release-set.ps1").read_text(encoding="utf-8")
        self.assertRegex(src, r"\$buildReleaseSet ledger-pins --manifest \$Manifest --write \$ledgerPins")
        self.assertRegex(src, r"\$ledgerTool --root \$Root check --release \$planData\.version --release-sources \$ledgerPins")
        out = Path(self.tmp) / "pins.json"
        done = subprocess.run([sys.executable, str(HERE / "build_release_set.py"), "ledger-pins", "--manifest",
                               str(self.ws.write(manifest)), "--write", str(out)], capture_output=True, text=True)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertEqual(json.loads(out.read_text(encoding="utf-8")), doc)

    def test_a_moved_recipe_commit_with_the_same_recipe_directory_keeps_the_row(self):
        # BD-326 (a), review: make_plan through the "{repo}" checkout. Row a reads its recipe from sub/; the recipe
        # commit moves over a change outside sub/, so a row that the selection leaves out keeps its earlier build.
        ws = self.ws
        (ws.repo / "sub").mkdir()
        (ws.repo / "sub" / "stub.ps1").write_bytes(STUB)
        c1 = ws.commit("the recipe in sub", name="sub/README.txt")
        c2 = ws.commit("a change outside the recipe directory")
        c3 = ws.commit("# a change of the recipe directory\n", name="sub/note.txt")
        context = build_context.capture_context(ws.root, HERE.parents[1], environ={}, executables={},
                                                discover_vs=False)
        # The recipe checkout is "{repo}", the tree that runs the tool: here the fixture's recipe repository.
        ws.plan = lambda m, **kw: build_release_set.make_plan(ws.write(m), ws.root, ws.repo, ws.out, ws.work,
                                                             reuse_context=context, **kw)

        def manifest(recipe_commit):
            m = ws.manifest([ws.row("a", commit=c1, recipe="sub/stub.ps1", recipe_commit=recipe_commit),
                             ws.row("b")])
            m["repositories"]["recipes"]["checkouts"] = ["{repo}"]
            return m
        self.seed_success(manifest(c1))
        plan, errors = ws.plan(manifest(c2), only=["b"])
        self.assertEqual(errors, [])
        self.assertEqual([b["id"] for b in plan["builds"]], ["b"])
        kept = next(k for k in plan["kept"] if k["id"] == "a")
        self.assertEqual(kept["definition"]["recipe_commit"], c1)
        self.assertEqual(kept["definition"]["recipe_equivalent"], {"manifest": c2, "built": c1, "paths": ["sub"]})
        # Negative control: a change inside sub/ between the two recipe commits keeps nothing.
        plan, errors = ws.plan(manifest(c3), only=["b"])
        self.assertFalse(plan and any(k["id"] == "a" for k in plan["kept"]), errors)

    def test_a_null_repository_entry_is_refused_before_the_recipe_checkout(self):
        # BD-326 (a), review: recipe_checkout() reads the table without a guard; check_manifest() refuses a null entry
        # and a null or empty "checkouts" first, and make_plan() stops on those errors.
        for table in ({"recipes": None}, {"recipes": {"url": "u", "checkouts": None}},
                      {"recipes": {"url": "u", "checkouts": []}}):
            m = self.ws.manifest([self.ws.row("a")])
            m["repositories"] = table
            self.assertNotEqual(build_release_set.check_manifest(m), [], table)
            plan, errors = self.ws.plan(m)
            self.assertIsNone(plan)
            self.assertNotEqual(errors, [])

    def test_the_example_manifest_is_valid(self):
        manifest = build_release_set.load_json(HERE / "release-tester.32.json")
        self.assertEqual(build_release_set.check_manifest(manifest), [])

    def _mesa_row(self, rid, config, arch, flavour, commit, outputs, extra_args=()):
        args = ["-Config", config, "-Source", "{src}", "-Build", "{out}", "-Arch", arch, "-Jobs", "{jobs}",
                "-Compiler", "clang-cl", "-Temp", "{tmp}", "-Flavour", flavour, "-Variant", "release,isa",
                "-Version", "{version}"]
        if flavour == "lab":
            args.append("-Lab")
        args.extend(extra_args)
        return {
            "id": rid,
            "component": "mesa",
            "flavour": flavour,
            "arch": arch,
            "repo": "mesa-amdgpu-wddm",
            "commit": commit,
            "recipe": "tools/build/build-mesa.ps1",
            "args": args,
            "compiler": "clang-cl",
            "kind": "user",
            "deterministic": True,
            "tree": "shared",
            "disk_peak_gb": 2.0,
            "outputs": outputs,
        }

    def _unified_mesa_manifest(self, commit):
        rows = []
        for arch in ("x64", "x86"):
            pfx = "" if arch == "x64" else "wow64/"
            for flavour in ("release", "lab"):
                tag = "rel" if flavour == "release" else "lab"
                radv_out = [
                    {"file": "src/amd/vulkan/vulkan_radeon.dll", "path": f"payload/{pfx}vulkan/vulkan_radeon.dll"},
                    {"file": "src/amd/vulkan/amdgpu_wddm_radv.dll", "path": f"payload/{pfx}d3d12/amdgpu_wddm_radv.dll"},
                ]
                rows.append(self._mesa_row(f"radv-{arch}-{tag}", "radv", arch, flavour, commit, radv_out))
                rows.append(self._mesa_row(
                    f"zink-{arch}-{tag}", "zink", arch, flavour, commit,
                    [{"file": "src/gallium/targets/wgl/bc250d3d_zink.dll",
                      "path": f"payload/{pfx}desktop/bc250d3d_zink.dll"}],
                ))
                rows.append(self._mesa_row(
                    f"llvmpipe-{arch}-{tag}", "llvmpipe-umd", arch, flavour, commit,
                    [{"file": "src/gallium/targets/d3d10umd/bc250d3d.dll",
                      "path": f"payload/{pfx}desktop/bc250d3d.dll"}],
                    extra_args=("-Llvm", "{tool:llvm}"),
                ))
        m = self.ws.manifest(rows)
        m["release"] = "tester.40"
        m["version"] = "0.7.216.123-tester.40"
        m["repositories"]["mesa-amdgpu-wddm"] = {
            "url": str(self.ws.remote), "checkouts": ["recipes"], "base": self.ws.base_commit
        }
        return m

    def test_unity_gate_accepts_unified_mesa_manifest(self):
        m = self._unified_mesa_manifest(self.ws.head)
        self.assertEqual(build_release_set.check_manifest(m, repo=HERE.parents[1]), [])
        plan, errors = self.ws.plan(m)
        self.assertEqual(errors, [])
        self.assertEqual(len(plan["builds"]), 12)
        params = {f"{r['commit']}:{r['recipe']}": {"params": ["Config", "Source", "Build", "Arch", "Jobs", "Compiler",
                                                              "Temp", "Flavour", "Lab", "Variant", "Version", "Llvm"]}
                  for r in plan["recipes"]}
        result = build_release_set.run_gates(plan, params, allow_unpushed=True)
        gates = {g["name"]: g for g in result["gates"]}
        self.assertEqual(gates["release-unity"]["status"], "PASS", gates["release-unity"])

    def test_unity_gate_rejects_duplicate_build_row_same_config(self):
        m = self._unified_mesa_manifest(self.ws.head)
        dup = self._mesa_row(
            "radv-x64-rel-dup", "radv", "x64", "release", self.ws.head,
            [{"file": "src/amd/vulkan/amdgpu_wddm_radv.dll", "path": "payload/desktop/amdgpu_wddm_radv.dll"}],
        )
        m["rows"].append(dup)
        errors = build_release_set.check_manifest(m, repo=HERE.parents[1])
        self.assertTrue(any("duplicate build row" in e and "radv-x64-rel-dup" in e for e in errors), errors)
        # Still rejected even when --only filters out the duplicate row!
        plan, plan_errors = self.ws.plan(m, only=["radv-x64-rel"])
        self.assertIsNone(plan)
        self.assertTrue(any("duplicate build row" in e for e in plan_errors), plan_errors)

    def test_unity_gate_rejects_duplicate_build_row_with_aliased_config(self):
        # Two different -Config names in mesa-configs.json that expand to identical Meson options (even reordered)
        # must be rejected as duplicate build rows.
        fake_repo = self.ws.base / "alias-repo"
        (fake_repo / "tools" / "build").mkdir(parents=True)
        cfg = json.loads((HERE.parents[1] / "tools" / "build" / "mesa-configs.json").read_text(encoding="utf-8"))
        alias = copy.deepcopy(cfg["configs"]["radv"])
        alias["options"] = list(reversed(alias["options"]))
        cfg["configs"]["radv-system"] = alias
        (fake_repo / "tools" / "build" / "mesa-configs.json").write_text(json.dumps(cfg, indent=2), encoding="utf-8")

        m = self._unified_mesa_manifest(self.ws.head)
        dup = self._mesa_row(
            "radv-system-x64-rel", "radv-system", "x64", "release", self.ws.head,
            [{"file": "src/amd/vulkan/amdgpu_wddm_radv.dll", "path": "payload/desktop/amdgpu_wddm_radv.dll"}],
        )
        m["rows"].append(dup)
        errors = build_release_set.check_manifest(m, repo=fake_repo)
        self.assertTrue(any("duplicate build row" in e and "radv-system-x64-rel" in e for e in errors), errors)

    def test_unity_gate_rejects_two_mesa_commits_even_with_only(self):
        second = self.ws.commit("second mesa commit", name="mesa2.txt")
        m = self._unified_mesa_manifest(self.ws.head)
        # Move one Zink row to a different Mesa commit
        next(r for r in m["rows"] if r["id"] == "zink-x64-rel")["commit"] = second
        errors = build_release_set.check_manifest(m, repo=HERE.parents[1])
        self.assertTrue(any("mesa-amdgpu-wddm must use one commit per release" in e for e in errors), errors)
        # Must fail even when --only selects only one RADV row or --flavour selects lab only!
        for kw in ({"only": ["radv-x64-rel"]}, {"flavour": "lab"}):
            plan, plan_errors = self.ws.plan(m, **kw)
            self.assertIsNone(plan)
            self.assertTrue(any("mesa-amdgpu-wddm must use one commit per release" in e for e in plan_errors), plan_errors)
        # Also catches a second Mesa commit referenced only via a row's inputs (e.g. d3d12 shell).
        m2 = self._unified_mesa_manifest(self.ws.head)
        m2["rows"].append(self.ws.row(
            "d3d12-shell-rel",
            inputs={"mesa": {"repo": "mesa-amdgpu-wddm", "commit": second, "paths": ["src/util"]}},
        ))
        errors2 = build_release_set.check_manifest(m2, repo=HERE.parents[1])
        self.assertTrue(any("mesa-amdgpu-wddm must use one commit per release" in e and "input mesa" in e
                            for e in errors2), errors2)

    def test_unity_gate_enforces_on_tester_39v11_and_exempts_39v10(self):
        self.assertTrue(build_release_set.is_legacy_release({"release": "tester.39v10"}))
        self.assertTrue(build_release_set.is_legacy_release({"release": "tester.39"}))
        self.assertTrue(build_release_set.is_legacy_release({"release": "tester.38"}))
        self.assertFalse(build_release_set.is_legacy_release({"release": "tester.39v11"}))
        self.assertFalse(build_release_set.is_legacy_release({"release": "tester.40"}))
        second = self.ws.commit("second mesa commit for 39v11", name="mesa39v11.txt")
        m = self._unified_mesa_manifest(self.ws.head)
        m["release"] = "tester.39v11"
        m["version"] = "0.7.216.123-tester.39v11"
        next(r for r in m["rows"] if r["id"] == "zink-x64-rel")["commit"] = second
        errors = build_release_set.check_manifest(m, repo=HERE.parents[1])
        self.assertTrue(any("mesa-amdgpu-wddm must use one commit per release" in e for e in errors), errors)

    def test_unity_gate_closes_flag_variant_case_and_repo_alias_bypasses(self):
        # 1. Reordered -Variant (isa,release vs release,isa), case-variant -Config/-Compiler, omitted default
        #    -Arch/-Flavour, and -Lab vs -Flavour lab must all collide as duplicates.
        m = self._unified_mesa_manifest(self.ws.head)
        dup_rel = self._mesa_row(
            "radv-x64-rel-tricky", "RADV", "x64", "release", self.ws.head,
            [{"file": "src/amd/vulkan/amdgpu_wddm_radv.dll", "path": "payload/desktop/amdgpu_wddm_radv.dll"}],
        )
        # Drop default -Arch x64 and -Flavour release, reverse -Variant order, uppercase -Compiler.
        dup_rel["args"] = [
            "-Config", "RADV", "-Source", "{src}", "-Build", "{out}", "-Jobs", "{jobs}",
            "-Compiler", "CLANG-CL", "-Temp", "{tmp}", "-Variant", "isa,release", "-Version", "{version}",
        ]
        m["rows"].append(dup_rel)
        errors = build_release_set.check_manifest(m, repo=HERE.parents[1])
        self.assertTrue(any("duplicate build row" in e and "radv-x64-rel-tricky" in e for e in errors), errors)

        # 2. Lab row using -Flavour lab without -Lab vs row with -Flavour lab -Lab must collide.
        m_lab = self._unified_mesa_manifest(self.ws.head)
        dup_lab = self._mesa_row(
            "radv-x64-lab-nolabflag", "radv", "x64", "lab", self.ws.head,
            [{"file": "src/amd/vulkan/amdgpu_wddm_radv.dll", "path": "payload/desktop/amdgpu_wddm_radv.dll"}],
        )
        dup_lab["args"] = [a for a in dup_lab["args"] if a != "-Lab"]
        m_lab["rows"].append(dup_lab)
        errors_lab = build_release_set.check_manifest(m_lab, repo=HERE.parents[1])
        self.assertTrue(any("duplicate build row" in e and "radv-x64-lab-nolabflag" in e for e in errors_lab), errors_lab)

        # 3. Inline -Dc_args/-Dcpp_args in a config alias must collide with c_args coming from -Variant.
        fake_repo = self.ws.base / "cargs-alias-repo"
        (fake_repo / "tools" / "build").mkdir(parents=True)
        cfg = json.loads((HERE.parents[1] / "tools" / "build" / "mesa-configs.json").read_text(encoding="utf-8"))
        isa_c = " ".join(cfg["variants"]["isa"]["clang-cl"]["c_args"])
        alias = copy.deepcopy(cfg["configs"]["radv"])
        alias["options"].extend([f"-Dc_args={isa_c}", f"-Dcpp_args={isa_c}"])
        cfg["configs"]["radv-inline-isa"] = alias
        (fake_repo / "tools" / "build" / "mesa-configs.json").write_text(json.dumps(cfg, indent=2), encoding="utf-8")
        m_cargs = self._unified_mesa_manifest(self.ws.head)
        dup_cargs = self._mesa_row(
            "radv-x64-rel-inline-isa", "radv-inline-isa", "x64", "release", self.ws.head,
            [{"file": "src/amd/vulkan/amdgpu_wddm_radv.dll", "path": "payload/desktop/amdgpu_wddm_radv.dll"}],
        )
        # Keep -Variant release only because isa c_args were inlined into the config options.
        idx = dup_cargs["args"].index("release,isa")
        dup_cargs["args"][idx] = "release"
        m_cargs["rows"].append(dup_cargs)
        errors_cargs = build_release_set.check_manifest(m_cargs, repo=fake_repo)
        self.assertTrue(any("duplicate build row" in e and "radv-x64-rel-inline-isa" in e for e in errors_cargs), errors_cargs)

        # 4. A Mesa repository alias key (e.g. mesa-alt pointing to .../mesa-amdgpu-wddm.git) must still be caught.
        second = self.ws.commit("second mesa commit alias", name="mesa-alias.txt")
        m_alias = self._unified_mesa_manifest(self.ws.head)
        m_alias["repositories"]["mesa-alt"] = {
            "url": "https://github.com/D-Ogi/mesa-amdgpu-wddm.git",
            "checkouts": ["recipes"],
            "base": self.ws.base_commit,
        }
        zink_row = next(r for r in m_alias["rows"] if r["id"] == "zink-x64-rel")
        zink_row["repo"] = "mesa-alt"
        zink_row["commit"] = second
        errors_alias = build_release_set.check_manifest(m_alias, repo=HERE.parents[1])
        self.assertTrue(any("mesa-amdgpu-wddm must use one commit per release" in e for e in errors_alias), errors_alias)

        # 5. Local Windows backslash path URL (e.g. P:\BC-250\mesa-wddm) and same-commit duplicate across repo alias.
        m_win = self._unified_mesa_manifest(self.ws.head)
        m_win["repositories"]["mesa-local"] = {
            "url": r"P:\BC-250\mesa-wddm",
            "checkouts": ["recipes"],
            "base": self.ws.base_commit,
        }
        zink_win = next(r for r in m_win["rows"] if r["id"] == "zink-x64-rel")
        zink_win["repo"] = "mesa-local"
        zink_win["commit"] = second
        errors_win = build_release_set.check_manifest(m_win, repo=HERE.parents[1])
        self.assertTrue(any("mesa-amdgpu-wddm must use one commit per release" in e for e in errors_win), errors_win)

        m_dup_alias = self._unified_mesa_manifest(self.ws.head)
        m_dup_alias["repositories"]["mesa-alt"] = {
            "url": "https://github.com/D-Ogi/mesa-amdgpu-wddm.git",
            "checkouts": ["recipes"],
            "base": self.ws.base_commit,
        }
        dup_alias = self._mesa_row(
            "radv-x64-rel-repo-alias", "radv", "x64", "release", self.ws.head,
            [{"file": "src/amd/vulkan/amdgpu_wddm_radv.dll", "path": "payload/desktop/amdgpu_wddm_radv.dll"}],
        )
        dup_alias["repo"] = "mesa-alt"
        m_dup_alias["rows"].append(dup_alias)
        errors_dup_alias = build_release_set.check_manifest(m_dup_alias, repo=HERE.parents[1])
        self.assertTrue(any("duplicate build row" in e and "radv-x64-rel-repo-alias" in e for e in errors_dup_alias),
                        errors_dup_alias)

    def seed_success(self, manifest, **options):
        """Seed explicit byte receipts for planner tests; no compiler is needed."""
        plan, errors = self.ws.plan(manifest, **options)
        self.assertEqual(errors, [])
        entries, digests = [], {}
        for b in plan['builds']:
            outputs = []
            for o in b['outputs']:
                path = Path(b['artifact']) / Path(o['file']).name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(('fixture ' + b['id'] + o['path']).encode())
                digest = build_release_set.sha256_file(path)
                outputs.append(dict(o, artifact=str(path), flavour=o.get('flavour', b['flavour']), sha256=digest,
                                    size=path.stat().st_size))
                digests[o['path']] = digest
            b['consumed_payload_sha256'] = {
                p: build_release_set.sha256_file(v['file']) if 'file' in v else digests[p]
                for p, v in b['payload_from'].items()}
            entries.append(dict(id=b['id'], status='ok', definition=b, outputs=outputs))
        build_release_set.write_json(self.ws.out / build_release_set.REPORT, {'builds': entries})
        return entries

    def test_default_reuses_unchanged_rows_and_rebuild_is_explicit(self):
        m = self.ws.manifest([self.ws.row('a'), self.ws.row('b', extra=['-Payload', '{payload:payload/a.bin}'])])
        self.seed_success(m)
        plan, errors = self.ws.plan(m)
        self.assertEqual(errors, [])
        self.assertEqual(plan['builds'], [])
        self.assertEqual(len(plan['kept']), 2)
        plan, errors = self.ws.plan(m, rebuild=True)
        self.assertEqual(errors, [])
        self.assertEqual([b['id'] for b in plan['builds']], ['a', 'b'])
        self.assertEqual(plan['kept'], [])
        for options in ({'only': ['a']}, {'keep_from': self.ws.out}):
            plan, errors = self.ws.plan(m, rebuild=True, **options)
            self.assertIsNone(plan)
            self.assertIn('cannot be combined', errors[0])

    def test_default_repairs_bad_artifact_and_consumers_but_keeps_unrelated_row(self):
        m = self.ws.manifest([self.ws.row('a'), self.ws.row('b', extra=['-Payload', '{payload:payload/a.bin}']),
                              self.ws.row('c')])
        entries = self.seed_success(m)
        path = Path(entries[0]['outputs'][0]['artifact'])
        for missing in (False, True):
            if missing:
                path.unlink()
            else:
                path.write_bytes(b'corrupt')
            plan, errors = self.ws.plan(m)
            self.assertEqual(errors, [])
            self.assertEqual([b['id'] for b in plan['builds']], ['a', 'b'])
            self.assertEqual([b['id'] for b in plan['kept']], ['c'])

    def test_default_checks_consumed_bytes_even_when_producer_receipt_is_valid(self):
        m = self.ws.manifest([self.ws.row('a'), self.ws.row('b', extra=['-Payload', '{payload:payload/a.bin}'])])
        entries = self.seed_success(m)
        o = entries[0]['outputs'][0]
        Path(o['artifact']).write_bytes(b'new producer from a separate partial build')
        o['sha256'] = build_release_set.sha256_file(o['artifact'])
        build_release_set.write_json(self.ws.out / build_release_set.REPORT, {'builds': entries})
        plan, errors = self.ws.plan(m)
        self.assertEqual(errors, [])
        self.assertEqual([b['id'] for b in plan['builds']], ['b'])
        self.assertIn('consumed payload', plan['changed']['b'])

    def test_default_requires_complete_outputs_and_test_identity(self):
        m = self.ws.manifest([self.ws.row('a', outputs=[{'file': 'a.bin', 'path': 'payload/a.bin'},
                                                       {'file': 'b.bin', 'path': 'payload/b.bin'}])])
        entries = self.seed_success(m)
        entries[0]['outputs'].pop()
        build_release_set.write_json(self.ws.out / build_release_set.REPORT, {'builds': entries})
        plan, errors = self.ws.plan(m)
        self.assertEqual(errors, [])
        self.assertIn('every declared output', plan['changed']['a'])
        self.seed_success(m)
        m['rows'][0]['tests'] = [{'name': 'new-check', 'run': '{recipe}/hosttest.ps1', 'args': []}]
        plan, errors = self.ws.plan(m)
        self.assertEqual(errors, [])
        self.assertIn('host test', plan['changed']['a'])

    def test_external_payload_identity_survives_repeated_reuse_and_detects_change(self):
        source = self.ws.root / 'external.bin'
        source.write_bytes(b'external first')
        sources = self.ws.root / 'sources.json'
        build_release_set.write_json(sources, {'files': [
            {'path': 'payload/ext.bin', 'flavour': 'release', 'source': 'external.bin'}]})
        m = self.ws.manifest([self.ws.row('a', extra=['-Payload', '{payload:payload/ext.bin}'])])
        self.seed_success(m, sources_path=sources)
        for _ in range(2):
            plan, errors = self.ws.plan(m, sources_path=sources)
            self.assertEqual(errors, [])
            self.assertEqual(plan['builds'], [])
            build_release_set.write_json(self.ws.out / build_release_set.REPORT, {'builds': plan['kept']})
        source.write_bytes(b'external second')
        plan, errors = self.ws.plan(m, sources_path=sources)
        self.assertEqual(errors, [])
        self.assertEqual([b['id'] for b in plan['builds']], ['a'])
        self.assertIn('external payload', plan['changed']['a'])

    def test_failed_and_running_rows_are_retried_while_successes_remain(self):
        m = self.ws.manifest([self.ws.row('a'), self.ws.row('b'), self.ws.row('c')])
        entries = self.seed_success(m)
        entries[1]['status'], entries[2]['status'] = 'failed', 'running'
        build_release_set.write_json(self.ws.out / build_release_set.REPORT, {'builds': entries})
        plan, errors = self.ws.plan(m)
        self.assertEqual(errors, [])
        self.assertEqual([b['id'] for b in plan['builds']], ['b', 'c'])
        self.assertEqual([b['id'] for b in plan['kept']], ['a'])

    def test_tool_bytes_change_or_missing_context_refuses_automatic_reuse(self):
        m = self.ws.manifest([self.ws.row('a')])
        tools = self.ws.root / 'toolchain'
        tools.mkdir()
        compiler = tools / 'compiler.bin'
        compiler.write_bytes(b'compiler one')
        entries = self.seed_success(m)
        compiler.write_bytes(b'compiler two')
        plan, errors = self.ws.plan(m)
        self.assertEqual(errors, [])
        self.assertIn('build tools', plan['changed']['a'])
        compiler.write_bytes(b'compiler one')
        del entries[0]['definition']['reuse_context']
        build_release_set.write_json(self.ws.out / build_release_set.REPORT, {'builds': entries})
        plan, errors = self.ws.plan(m)
        self.assertEqual(errors, [])
        self.assertIn('no recorded content identity', plan['changed']['a'])

    def test_default_tree_and_reused_rows_still_run_current_policy_gates(self):
        head = self.ws.commit('not published yet')
        row = self.ws.row('a', commit=head)
        del row['tree']
        m = self.ws.manifest([row], recipe_commit=head)
        self.seed_success(m)
        plan, errors = self.ws.plan(m)
        self.assertEqual(errors, [])
        self.assertEqual(plan['builds'], [])
        self.assertEqual(plan['kept'][0]['definition']['tree'], 'worktree')
        params = {f'{head}:stub.ps1': {'params': PARAMS}}
        result = build_release_set.run_gates(plan, params)
        gates = {g['name']: g for g in result['gates']}
        self.assertEqual(gates['published']['status'], 'FAIL')
        self.assertEqual(gates['compiler']['status'], 'PASS')
        # Compiler checks must also execute when no row needs compilation.
        result = build_release_set.run_gates(plan, {})
        self.assertEqual(next(g for g in result['gates'] if g['name'] == 'compiler')['status'], 'FAIL')

    def test_workspace_input_bytes_invalidate_reuse_and_missing_input_fails_plan(self):
        source = self.ws.root / 'headers/api.h'
        source.parent.mkdir()
        source.write_bytes(b'header first')
        m = self.ws.manifest([self.ws.row('a', inputs={'header': {'workspace': 'headers/api.h'}})])
        self.seed_success(m)
        plan, errors = self.ws.plan(m)
        self.assertEqual(errors, [])
        self.assertEqual(plan['builds'], [])
        source.write_bytes(b'header other')
        plan, errors = self.ws.plan(m)
        self.assertEqual(errors, [])
        self.assertIn('workspace input content', plan['changed']['a'])
        source.unlink()
        plan, errors = self.ws.plan(m)
        self.assertIsNone(plan)
        self.assertIn('workspace input header is absent', errors[0])

    def test_the_schema_refuses_an_unknown_field_and_a_missing_compiler(self):
        row = self.ws.row("a")
        row["colour"] = "red"
        del row["compiler"]
        errors = build_release_set.check_manifest(self.ws.manifest([row]))
        self.assertTrue(any("unknown field 'colour'" in e for e in errors), errors)
        self.assertTrue(any("needs 'compiler'" in e for e in errors), errors)

    def test_a_row_without_a_deterministic_build_says_why(self):
        errors = build_release_set.check_manifest(self.ws.manifest([self.ws.row("a", deterministic=False)]))
        self.assertTrue(any("says in 'unverified' why" in e for e in errors), errors)

    def test_internal_build_artifact_schema_ordering_reuse_and_rows(self):
        # Schema + check_manifest: internal: true requires internal/..., and internal/... requires internal: true.
        bad_payload = self.ws.row("bad1", outputs=[{"file": "a.lib", "path": "payload/a.lib", "internal": True}])
        self.assertTrue(any("internal" in e for e in build_release_set.check_manifest(self.ws.manifest([bad_payload]))))
        bad_internal = self.ws.row("bad2", outputs=[{"file": "a.lib", "path": "internal/tpm/a.lib"}])
        self.assertTrue(any("internal" in e for e in build_release_set.check_manifest(self.ws.manifest([bad_internal]))))
        bad_prefix = self.ws.row("bad3", outputs=[{"file": "a.lib", "path": "other/a.lib", "internal": True}])
        self.assertTrue(any("does not match" in e for e in build_release_set.check_manifest(self.ws.manifest([bad_prefix]))))

        # Topological ordering, consumed_payload_sha256 tracking, and make_rows() separation.
        producer = self.ws.row("tpm-engine", outputs=[{
            "file": "tpm_engine.lib", "path": "internal/tpm/tpm_engine.lib", "flavour": "shared", "internal": True}])
        consumer = self.ws.row("efi-stage", extra=["-Payload", "{payload:internal/tpm/tpm_engine.lib}"],
                               outputs=[{"file": "stage.efi", "path": "payload/efi/stage.efi", "flavour": "shared"}])
        m = self.ws.manifest([consumer, producer])
        self.assertEqual(build_release_set.check_manifest(m), [])
        plan, errors = self.ws.plan(m)
        self.assertEqual(errors, [])
        ids = [b["id"] for b in plan["builds"]]
        self.assertLess(ids.index("tpm-engine"), ids.index("efi-stage"))
        self.assertEqual(next(b for b in plan["builds"] if b["id"] == "efi-stage")["deps"], ["tpm-engine"])

        entries = self.seed_success(m)
        results = {e["id"]: e for e in entries}
        rows, build_artifacts, details, notes = build_release_set.make_rows(plan, results)
        self.assertEqual(notes, [])
        self.assertEqual([r["path"] for r in rows], ["payload/efi/stage.efi"])
        self.assertEqual([a["path"] for a in build_artifacts], ["internal/tpm/tpm_engine.lib"])
        self.assertEqual(len(details), 2)

        # Updating the internal artifact's bytes invalidates the consumer via consumed_payload_sha256.
        prod_out = next(e for e in entries if e["id"] == "tpm-engine")["outputs"][0]
        Path(prod_out["artifact"]).write_bytes(b"rebuilt internal library bytes")
        prod_out["sha256"] = build_release_set.sha256_file(prod_out["artifact"])
        build_release_set.write_json(self.ws.out / build_release_set.REPORT, {"builds": entries})
        plan2, errors2 = self.ws.plan(m)
        self.assertEqual(errors2, [])
        self.assertEqual([b["id"] for b in plan2["builds"]], ["efi-stage"])
        self.assertIn("consumed payload", plan2["changed"]["efi-stage"])

    def test_the_plan_orders_by_payload_and_divides_the_cores(self):
        rows = [self.ws.row("b", extra=["-Payload", "{payload:payload/a.bin}"]), self.ws.row("a"),
                self.ws.row("k", slots=9)]
        plan, errors = self.ws.plan(self.ws.manifest(rows), max_parallel=3, logical=24)
        self.assertEqual(errors, [])
        builds = {b["id"]: b for b in plan["builds"]}
        self.assertEqual([b["id"] for b in plan["builds"]].index("a") <
                         [b["id"] for b in plan["builds"]].index("b"), True)
        self.assertEqual(builds["b"]["deps"], ["a"])
        self.assertEqual(builds["a"]["jobs"], 8)
        self.assertEqual((builds["k"]["slots"], builds["k"]["jobs"]), (3, 24))
        self.assertEqual(len(plan["shared_trees"]), 1)

    def test_a_kept_row_keeps_the_jobs_it_was_built_with(self):
        rows = [self.ws.row("a", extra=["-Jobs", "{jobs}"]), self.ws.row("b")]
        manifest = self.ws.manifest(rows)
        first, errors = self.ws.plan(manifest, max_parallel=3, logical=24)
        self.assertEqual(errors, [])
        a = next(b for b in first["builds"] if b["id"] == "a")
        self.assertEqual(a["jobs"], 8)
        # An earlier run in the output directory built 'a' with 8 jobs.
        art = self.ws.out / "artifacts" / "release" / "a" / "a.bin"
        art.parent.mkdir(parents=True, exist_ok=True)
        art.write_bytes(b"built a")
        entry = {"id": "a", "status": "ok", "definition": a,
                 "outputs": [{"file": "a.bin", "path": "payload/a.bin", "flavour": "release", "artifact": str(art),
                              "sha256": build_release_set.sha256_file(art), "size": art.stat().st_size}]}
        (self.ws.out / build_release_set.REPORT).write_text(json.dumps({"builds": [entry]}), encoding="utf-8")
        plan, errors = self.ws.plan(manifest, only=["b"], max_parallel=1, logical=24)
        self.assertEqual(errors, [])
        self.assertEqual(next(b for b in plan["builds"] if b["id"] == "b")["jobs"], 24)
        kept = next(k for k in plan["kept"] if k["id"] == "a")
        self.assertEqual(kept["definition"]["jobs"], 8)
        args = build_release_set.literal_args(kept["definition"], plan["version"])
        self.assertEqual(args[args.index("-Jobs") + 1], "8")

    def test_only_needs_the_rows_it_reads(self):
        rows = [self.ws.row("a"), self.ws.row("b", extra=["-Payload", "{payload:payload/a.bin}"])]
        plan, errors = self.ws.plan(self.ws.manifest(rows), only=["b"])
        self.assertIsNone(plan)
        self.assertTrue(any("add a to --only" in e for e in errors), errors)

    def test_published_commits_pass_every_gate(self):
        result, gates = self.gates(self.ws.manifest([self.ws.row("a")]))
        self.assertEqual(result["status"], "PASS", json.dumps(result, indent=1))
        self.assertIn("1 commits, 0 hits", " ".join(gates["attribution"]["lines"]))

    def mod_manifest(self, commit, checkouts):
        manifest = self.ws.manifest([self.ws.row("a", inputs={"mod": {"repo": "mod", "commit": commit}})])
        manifest["repositories"]["mod"] = {"url": "https://example.invalid/mod", "checkouts": checkouts}
        return manifest

    def test_a_tree_comes_from_the_first_checkout_with_every_module_store(self):
        # BD-285: locate gave the first checkout of the commit, New-Tree then found no module store there and the row
        # failed, while a later checkout held every module.
        import provenance
        commit = self.ws.module_checkouts()
        table = {"mod": {"url": "https://example.invalid/mod", "checkouts": ["mod-bare", "mod-half", "mod-full"]}}
        repos = provenance.Repositories(table, self.ws.root, self.ws.repo)
        self.assertEqual(repos.find("mod", commit), self.ws.root / "mod-bare", "the old answer: the first checkout")
        found, refused = repos.find_tree("mod", commit)
        self.assertEqual(found, self.ws.root / "mod-full")
        self.assertEqual(len(refused), 2, refused)
        self.assertIn("mod-bare", refused[0])
        self.assertIn("submodule sub has no module store", refused[0])
        self.assertIn("mod-half", refused[1])
        self.assertIn("submodule sub/inner has no module store", refused[1])
        # No checkout qualifies: each one is named with what it lacks.
        table["mod"]["checkouts"] = ["mod-bare", "mod-half"]
        found, refused = provenance.Repositories(table, self.ws.root, self.ws.repo).find_tree("mod", commit)
        self.assertIsNone(found)
        self.assertEqual(len(refused), 2, refused)
        # A module store that exists but lacks the gitlink commit is refused as well.
        full = self.ws.root / "mod-full"
        (self.ws.root / "subsrc" / "more.txt").write_text("more", encoding="utf-8")
        git(self.ws.root / "subsrc", "add", "-A")
        git(self.ws.root / "subsrc", "commit", "-q", "-m", "more")
        git(full / "sub", "fetch", "-q", "origin")
        git(full / "sub", "checkout", "-q", "--detach", "origin/main")
        git(full, "add", "sub")
        git(full, "commit", "-q", "-m", "sub moves")
        newer = git(full, "rev-parse", "HEAD")
        # Without --no-recurse-submodules git fetches the new sub commit into the populated module store as well.
        git(self.ws.root / "mod-half", "fetch", "-q", "--no-recurse-submodules", "origin")
        table["mod"]["checkouts"] = ["mod-half", "mod-full"]
        found, refused = provenance.Repositories(table, self.ws.root, self.ws.repo).find_tree("mod", newer)
        self.assertEqual(found, full)
        self.assertRegex(refused[0], r"submodule sub: module store .* has no commit [0-9a-f]{8}")

    def test_the_plan_refuses_a_tree_that_no_checkout_can_make(self):
        commit = self.ws.module_checkouts()
        _, gates = self.gates(self.mod_manifest(commit, ["mod-bare", "mod-full"]), allow_unpushed=True)
        self.assertEqual(gates["commits"]["status"], "PASS", gates["commits"])
        _, gates = self.gates(self.mod_manifest(commit, ["mod-bare", "mod-half"]), allow_unpushed=True)
        self.assertEqual(gates["commits"]["status"], "FAIL", gates["commits"])
        text = " ".join(gates["commits"]["lines"])
        self.assertIn("no checkout can make its tree with every submodule", text)
        self.assertIn("a input mod", text)
        self.assertIn("mod-bare", text)
        self.assertIn("mod-half", text)

    def test_the_state_history_gate(self):
        # A row that builds the state worker: driver/state/history at its commit holds the catalog of the previous
        # tester tag (BD-262). The tester.33 catalog of this tree is the previous release; then its file goes.
        t33 = "55ac2dcef76b92b5c52faf145d4a38e3fd31a77ed43b366bab38e33f3d6d1bf9"
        src, state = HERE.parents[1] / "driver" / "state", self.ws.repo / "driver" / "state"
        (state / "history").mkdir(parents=True)
        shutil.copyfile(src / "history" / f"{t33}.json", state / "catalog.json")
        git(self.ws.repo, "add", "-A")
        git(self.ws.repo, "commit", "-q", "-m", "the previous release")
        git(self.ws.repo, "tag", "v1.2.3.3-tester.0")
        shutil.copyfile(src / "catalog.json", state / "catalog.json")
        for f in (src / "history").glob("*.json"):
            shutil.copyfile(f, state / "history" / f.name)

        def gate(message):
            git(self.ws.repo, "add", "-A")
            git(self.ws.repo, "commit", "-q", "-m", message)
            commit = git(self.ws.repo, "rev-parse", "HEAD")
            git(self.ws.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
            git(self.ws.repo, "fetch", "-q", "origin")
            row = self.ws.row("state-worker-rel", commit=commit, recipe="driver/state/installer-build.ps1")
            return self.gates(self.ws.manifest([row, self.ws.row("a")]))[1]["state-history"]

        g = gate("this release, with the history")
        self.assertEqual(g["status"], "PASS", g["lines"])
        self.assertIn("v1.2.3.3-tester.0: catalog 55ac2dce is in driver/state/history", " ".join(g["lines"]))
        (state / "history" / f"{t33}.json").unlink()
        g = gate("the tester.33 catalog removed")
        self.assertEqual(g["status"], "FAIL", g["lines"])
        self.assertIn(f"v1.2.3.3-tester.0: catalog {t33} is not in driver/state/history", " ".join(g["lines"]))
        _, gates = self.gates(self.ws.manifest([self.ws.row("a")]))
        self.assertEqual(gates["state-history"]["status"], "PASS")
        self.assertIn("no row builds the state worker", gates["state-history"]["lines"][0])

    def test_an_unpushed_commit_is_refused(self):
        commit = self.ws.commit("work that is not pushed")
        result, gates = self.gates(self.ws.manifest([self.ws.row("a", commit=commit)], recipe_commit=commit))
        self.assertEqual(gates["published"]["status"], "FAIL")
        self.assertEqual(result["status"], "FAIL")
        result, gates = self.gates(self.ws.manifest([self.ws.row("a", commit=commit)], recipe_commit=commit),
                                   allow_unpushed=True)
        self.assertEqual(gates["published"]["status"], "WARN")
        self.assertEqual(result["status"], "PASS")

    def test_an_ai_trailer_is_refused(self):
        commit = self.ws.commit("fix a thing\n\nCo-Authored-By: Claude <noreply@anthropic.com>\n")
        git(self.ws.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
        git(self.ws.repo, "fetch", "-q", "origin")
        result, gates = self.gates(self.ws.manifest([self.ws.row("a", commit=commit)], recipe_commit=commit))
        self.assertEqual(gates["attribution"]["status"], "FAIL")
        words = {h["word"] for h in gates["attribution"]["hits"]}
        self.assertTrue({"Co-Authored-By", "Claude", "Anthropic"} <= words, words)

    def test_the_tracked_claude_md_file_name_is_no_attribution(self):
        commit = self.ws.commit("docs: CLAUDE.md in STE\n\nCLAUDE.md has no doclint findings now.\n")
        git(self.ws.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
        git(self.ws.repo, "fetch", "-q", "origin")
        _, gates = self.gates(self.ws.manifest([self.ws.row("a", commit=commit)], recipe_commit=commit))
        self.assertEqual(gates["attribution"]["status"], "PASS", gates["attribution"])
        commit = self.ws.commit("docs: CLAUDE.md in STE\n\nClaude rewrote it.\n")
        git(self.ws.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
        git(self.ws.repo, "fetch", "-q", "origin")
        _, gates = self.gates(self.ws.manifest([self.ws.row("a", commit=commit)], recipe_commit=commit))
        self.assertEqual(gates["attribution"]["status"], "FAIL")
        self.assertIn("Claude", {h["word"] for h in gates["attribution"]["hits"]})

    def test_an_unpublished_owner_attribution_is_refused(self):
        commit = self.ws.commit(OWNER_QUOTE)
        _, gates = self.gates(self.ws.manifest([self.ws.row("a", commit=commit)], recipe_commit=commit),
                              allow_unpushed=True)
        self.assertEqual(gates["attribution"]["status"], "FAIL")
        self.assertIn("owner attribution", {h["word"] for h in gates["attribution"]["hits"]})

    def test_a_published_owner_attribution_is_reported_only(self):
        old = self.ws.commit(OWNER_QUOTE)
        git(self.ws.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
        git(self.ws.repo, "fetch", "-q", "origin")
        commit = self.ws.commit("a later fix\n")
        git(self.ws.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
        git(self.ws.repo, "fetch", "-q", "origin")
        _, gates = self.gates(self.ws.manifest([self.ws.row("a", commit=commit)], recipe_commit=commit))
        self.assertEqual(gates["attribution"]["status"], "WARN", gates["attribution"]["lines"])
        self.assertEqual(gates["attribution"]["hits"], [])
        self.assertEqual([h["commit"] for h in gates["attribution"]["published_owner_attributions"]], [old])

    def test_a_technical_owner_is_no_attribution(self):
        commit = self.ws.commit("kmd: the SMU owner keeps the owner lock across a reset\n")
        git(self.ws.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
        git(self.ws.repo, "fetch", "-q", "origin")
        _, gates = self.gates(self.ws.manifest([self.ws.row("a", commit=commit)], recipe_commit=commit))
        self.assertEqual(gates["attribution"]["status"], "PASS", gates["attribution"]["lines"])

    def test_the_models_under_test_are_no_authors(self):
        commit = self.ws.commit("llm: Qwen3-1.7B and Llama 3 through llama.cpp on the GPU, gpt-oss refused\n")
        git(self.ws.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
        git(self.ws.repo, "fetch", "-q", "origin")
        _, gates = self.gates(self.ws.manifest([self.ws.row("a", commit=commit)], recipe_commit=commit))
        # gpt-oss is a model name too: the gate names it, and the commit message has to say it some other way.
        self.assertEqual([h["word"] for h in gates["attribution"]["hits"]], ["GPT"])
        commit = self.ws.commit("llm: Qwen3-1.7B and Llama 3 through llama.cpp on the GPU\n")
        git(self.ws.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
        git(self.ws.repo, "fetch", "-q", "origin")
        row = self.ws.row("a", commit=commit, base=git(self.ws.repo, "rev-parse", "HEAD~1"))
        manifest = self.ws.manifest([row], recipe_commit=commit)
        manifest["repositories"]["recipes"]["base"] = git(self.ws.repo, "rev-parse", "HEAD~1")
        _, gates = self.gates(manifest)
        self.assertEqual(gates["attribution"]["status"], "PASS", gates["attribution"])
        # Disk partition table terms ("GPT partition GUID", "GPT and MBR", "GPT/MBR", "GPT node") are GUID Partition Table, not an LLM.
        commit = self.ws.commit("efi: read GPT partition GUID, GPT and MBR volume identity, GPT/MBR USB, GPT node\n")
        git(self.ws.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
        git(self.ws.repo, "fetch", "-q", "origin")
        row = self.ws.row("a", commit=commit, base=git(self.ws.repo, "rev-parse", "HEAD~1"))
        manifest = self.ws.manifest([row], recipe_commit=commit)
        manifest["repositories"]["recipes"]["base"] = git(self.ws.repo, "rev-parse", "HEAD~1")
        _, gates = self.gates(manifest)
        self.assertEqual(gates["attribution"]["status"], "PASS", gates["attribution"])

    def publish(self):
        git(self.ws.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
        git(self.ws.repo, "fetch", "-q", "origin")

    def commit_as(self, message, name="change.txt", author=UPSTREAM_ID, committer=UPSTREAM_ID):
        """A commit with the given 'Name <email>' author and committer (the fixture's git() is test@example.com)."""
        (self.ws.repo / name).write_text(f"{message}\n{author}\n{committer}\n", encoding="utf-8")
        git(self.ws.repo, "add", "-A")
        env = dict(os.environ)
        for role, ident in (("AUTHOR", author), ("COMMITTER", committer)):
            env[f"GIT_{role}_NAME"], env[f"GIT_{role}_EMAIL"] = ident.split(" <")[0], ident.split(" <")[1].rstrip(">")
        r = subprocess.run(["git", "-C", str(self.ws.repo), "-c", "core.autocrlf=false", "commit", "-q", "-m", message],
                           env=env, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return git(self.ws.repo, "rev-parse", "HEAD")

    def upstream_spec(self, up, url):
        return {"commit": up, "url": url, "fork_identities": [FORK_EMAIL, "alias@fork.example"]}

    def upstream_merge(self, message, author=UPSTREAM_ID, committer=UPSTREAM_ID, start=None):
        """A commit of an upstream project (published on its own remote, another URL, an upstream identity unless
        named) merged into main and pushed. Returns the upstream commit, the upstream URL and the merge."""
        remote = self.ws.remotes / "upstream.git"
        if not remote.exists():
            git(self.ws.remotes, "init", "-q", "--bare", str(remote))
            git(self.ws.repo, "remote", "add", "upstream", str(remote))
        git(self.ws.repo, "checkout", "-q", "-B", "up", start or self.ws.base_commit)
        up = self.commit_as(message, name="upstream.txt", author=author, committer=committer)
        git(self.ws.repo, "push", "-q", "upstream", "HEAD:refs/heads/main")
        git(self.ws.repo, "fetch", "-q", "upstream")
        git(self.ws.repo, "checkout", "-q", "main")
        git(self.ws.repo, "merge", "-q", "--no-ff", "-m", "merge the upstream project", "up")
        self.publish()
        return up, str(remote), git(self.ws.repo, "rev-parse", "HEAD")

    def test_an_upstream_trailer_is_left_out_and_counted(self):
        up, url, merge = self.upstream_merge("util: a faster path\n\nAssisted-by: Claude Code (Claude Opus 5.5)\n")
        manifest = self.ws.manifest([self.ws.row("a", commit=merge)], recipe_commit=merge)
        # Without the upstream commit, the trailer of the upstream author stops the release set.
        _, gates = self.gates(manifest)
        self.assertEqual(gates["attribution"]["status"], "FAIL")
        self.assertEqual({h["commit"] for h in gates["attribution"]["hits"]}, {up})
        manifest["repositories"]["recipes"]["upstream"] = self.upstream_spec(up, url)
        result, gates = self.gates(manifest)
        self.assertEqual(gates["attribution"]["status"], "PASS", gates["attribution"]["lines"])
        self.assertEqual(result["status"], "PASS")
        left = gates["attribution"]["upstream_left_out"]
        self.assertEqual([(x["upstream"], x["commits"], x["fork_identity_commits"]) for x in left], [(up, 1, [])])
        self.assertIn("1 commits of upstream", " ".join(gates["attribution"]["lines"]))

    def test_a_fork_trailer_fails_beside_an_upstream_merge(self):
        up, url, _ = self.upstream_merge("util: a faster path\n\nAssisted-by: Claude Code\n")
        fork = self.ws.commit("radv: a fix\n\nGenerated-by: Opus 5.5\n")
        self.publish()
        manifest = self.ws.manifest([self.ws.row("a", commit=fork)], recipe_commit=fork)
        manifest["repositories"]["recipes"]["upstream"] = self.upstream_spec(up, url)
        _, gates = self.gates(manifest)
        self.assertEqual(gates["attribution"]["status"], "FAIL", gates["attribution"]["lines"])
        self.assertEqual({(h["commit"], h["word"]) for h in gates["attribution"]["hits"]}, {(fork, "Opus")})
        # A fork commit named as the upstream hides nothing: the upstream remote does not hold it, and the fork's own
        # URL is no upstream URL.
        for spec in (self.upstream_spec(fork, url), self.upstream_spec(fork, str(self.ws.remote))):
            manifest["repositories"]["recipes"]["upstream"] = spec
            _, gates = self.gates(manifest)
            self.assertEqual(gates["attribution"]["status"], "FAIL", spec)
            self.assertEqual(gates["attribution"]["upstream_left_out"], [], spec)

    def test_a_model_name_that_is_also_a_word_needs_an_attribution_context(self):
        os_name = self.ws.commit("util: the condvar barrier that Windows, macOS and Haiku use\n\n"
                                 "The opus of this sonnet is no fable.\n")
        self.publish()
        _, gates = self.gates(self.ws.manifest([self.ws.row("a", commit=os_name)], recipe_commit=os_name))
        self.assertEqual(gates["attribution"]["status"], "PASS", gates["attribution"]["lines"])
        trailer = self.ws.commit("util: a fix\n\nAssisted-by: Haiku 4.5\n")
        self.publish()
        _, gates = self.gates(self.ws.manifest([self.ws.row("a", commit=trailer)], recipe_commit=trailer))
        self.assertEqual({(h["commit"], h["word"]) for h in gates["attribution"]["hits"]}, {(trailer, "Haiku")})

    def test_an_authorship_phrase_is_an_attribution_context(self):
        for text, word in (("Written by Opus", "Opus"), ("The tables were generated with Sonnet.", "Sonnet"),
                           ("authored by fable", "Fable"), ("Recorded by Haiku in the lab.", "Haiku"),
                           ("Assisted with Opus.", "Opus"), ("Created by Sonnet", "Sonnet")):
            commit = self.ws.commit(f"util: a fix\n\n{text}\n")
            self.publish()
            _, gates = self.gates(self.ws.manifest([self.ws.row("a", commit=commit)], recipe_commit=commit))
            self.assertEqual({(h["commit"], h["word"]) for h in gates["attribution"]["hits"]}, {(commit, word)}, text)
            self.ws.base_commit = commit  # the next case scans only its own commit
        # No authorship phrase: the operating system and the plain words stay no hit.
        commit = self.ws.commit("Haiku: fix the build\n\nThe file was written for Haiku by its port, "
                                "created on Windows.\n")
        self.publish()
        _, gates = self.gates(self.ws.manifest([self.ws.row("a", commit=commit)], recipe_commit=commit))
        self.assertEqual(gates["attribution"]["status"], "PASS", gates["attribution"]["lines"])

    def test_a_model_name_as_author_or_committer_is_always_a_hit(self):
        for word in ("Opus", "Sonnet", "Haiku", "Fable"):
            for field in ("author", "committer"):
                ident = f"{word} <model@example.invalid>"
                commit = self.commit_as(f"util: a fix of {field} {word}\n", author=ident if field == "author" else
                                        FORK_ID, committer=ident if field == "committer" else FORK_ID)
                self.publish()
                _, gates = self.gates(self.ws.manifest([self.ws.row("a", commit=commit)], recipe_commit=commit))
                self.assertEqual(gates["attribution"]["status"], "FAIL", (word, field))
                self.assertEqual({(h["commit"], h["field"], h["word"]) for h in gates["attribution"]["hits"]},
                                 {(commit, field, word)}, (word, field))
                self.ws.base_commit = commit  # the next case scans only its own commit

    def test_a_fork_identity_in_the_left_out_history_fails(self):
        # Author only, then committer only: an upstream-named commit with a fork identity is not left out quietly.
        for author, committer in ((FORK_ID, UPSTREAM_ID), (UPSTREAM_ID, "Alias <ALIAS@fork.example>")):
            up, url, merge = self.upstream_merge("util: a faster path\n", author=author, committer=committer)
            manifest = self.ws.manifest([self.ws.row("a", commit=merge)], recipe_commit=merge)
            manifest["repositories"]["recipes"]["upstream"] = self.upstream_spec(up, url)
            _, gates = self.gates(manifest)
            att = gates["attribution"]
            self.assertEqual(att["status"], "FAIL", att["lines"])
            field = "author" if author == FORK_ID else "committer"
            self.assertEqual([(m["commit"], m["field"]) for m in att["upstream_left_out"][0]["fork_identity_commits"]],
                             [(up, field)])
            self.assertIn("a fork identity", " ".join(att["lines"]))
            self.ws.base_commit = merge  # the next case starts after this one

    def test_a_fork_identity_before_the_release_range_is_not_read(self):
        # The upstream history holds a fork-identity commit that the previous release (the base) already reaches:
        # only (ancestors(commit) - ancestors(base)) & ancestors(upstream) is checked, so it is no finding.
        old, url, base = self.upstream_merge("util: an old path\n", author=FORK_ID)
        up, _, merge = self.upstream_merge("util: a faster path\n", start=old)
        manifest = self.ws.manifest([self.ws.row("a", commit=merge)], recipe_commit=merge)
        manifest["repositories"]["recipes"]["base"] = base
        manifest["repositories"]["recipes"]["upstream"] = self.upstream_spec(up, url)
        _, gates = self.gates(manifest)
        att = gates["attribution"]
        self.assertEqual(att["status"], "PASS", att["lines"])
        self.assertEqual([(x["commits"], x["fork_identity_commits"]) for x in att["upstream_left_out"]], [(1, [])])

    def test_an_upstream_entry_names_the_fork_identities(self):
        manifest = self.ws.manifest([self.ws.row("a")])
        manifest["repositories"]["recipes"]["upstream"] = {"commit": self.ws.head, "url": "https://example.org/u.git"}
        self.assertTrue(any("fork_identities" in e for e in build_release_set.check_manifest(manifest)))

    def test_collect_takes_the_pdb_of_the_image(self):
        # The KMD build leaves its image in package\ and bc250kmd.pdb elsewhere; a PDB of the same name from another
        # build must not pass for it.
        out, art = Path(self.tmp) / "o", Path(self.tmp) / "art"
        (out / "package").mkdir(parents=True)
        (out / "decoy").mkdir()
        mine, other = (0x01020304, 0x0506, 0x0708, bytes(8)), (0x0A0B0C0D, 0x0E0F, 0x1011, bytes(8))
        (out / "package" / "drv.sys").write_bytes(pe_bytes("C:\\build\\drv.pdb", guid=mine, age=3))
        (out / "drv.unsigned.sys").write_bytes(pe_bytes("C:\\build\\drv.pdb", guid=mine, age=3))
        (out / "decoy" / "drv.pdb").write_bytes(msf_pdb_bytes(guid=other, age=3))
        (out / "drv.pdb").write_bytes(msf_pdb_bytes(guid=mine, age=3))
        (out / "recipe.json").write_text("{}", encoding="utf-8")
        job = {"out": str(out), "artifact": str(art), "flavour": "release", "keep": [],
               "outputs": [{"file": "package/drv.sys", "path": "payload/kmd/drv.sys", "unsigned": "drv.unsigned.sys"}]}
        result, errors = build_release_set.collect(job)
        self.assertEqual(errors, [])
        entry = result["outputs"][0]
        self.assertEqual((entry["pdb"]["file"], entry["pdb"]["age"]), ("drv.pdb", 3))
        self.assertEqual((art / "drv.pdb").read_bytes(), (out / "drv.pdb").read_bytes())
        self.assertEqual(entry["authenticode_sha256"], entry["image_sha256"])
        self.assertEqual(entry["unsigned"]["sha256"], build_release_set.sha256_file(out / "drv.unsigned.sys"))
        self.assertEqual(result["records"], ["recipe.json"])
        (out / "drv.pdb").unlink()
        _, errors = build_release_set.collect(job)
        self.assertTrue(any("names the symbol file drv.pdb" in e for e in errors), errors)

    def test_an_implicit_or_refused_compiler_is_refused(self):
        implicit = self.ws.row("a")
        i = implicit["args"].index("-Compiler")
        del implicit["args"][i:i + 2]
        msvc = self.ws.row("b", compiler="msvc")
        msvc["args"][msvc["args"].index("clang-cl")] = "msvc"
        plain = self.ws.row("c", recipe="plain.ps1", args=["-Out", "{out}"],
                            outputs=[{"file": "plain.bin", "path": "payload/plain.bin"}])
        znver2 = self.ws.row("d", extra=["-Flags", "-march=znver2"])
        _, gates = self.gates(self.ws.manifest([implicit, msvc, plain, znver2]))
        text = "\n".join(gates["compiler"]["lines"])
        self.assertEqual(gates["compiler"]["status"], "FAIL")
        self.assertIn("a: stub.ps1 takes -Compiler and the row does not pass it", text)
        self.assertIn("b: a user-mode build with msvc needs 'compiler_reason'", text)
        self.assertIn("c: clang-cl must be named on the recipe's command line", text)
        self.assertIn("d: '-march=znver2'", text)
        reason = "the x86 meson build has no clang-cl route yet, see the lift work"
        ok = self.ws.row("b", compiler="msvc", compiler_reason=reason)
        ok["args"][ok["args"].index("clang-cl")] = "msvc"
        _, gates = self.gates(self.ws.manifest([ok]))
        self.assertEqual(gates["compiler"]["status"], "PASS", gates["compiler"])

    def test_llvm_mingw_in_user_mode_requires_compiler_reason(self):
        mingw_no_reason = self.ws.row("m", compiler="llvm-mingw")
        mingw_no_reason["args"][mingw_no_reason["args"].index("clang-cl")] = "llvm-mingw"
        mingw_plain = self.ws.row("mp", recipe="plain.ps1", args=["-Out", "{out}"],
                                  compiler="llvm-mingw",
                                  compiler_reason="libtpms requires POSIX headers that clang-cl does not provide",
                                  outputs=[{"file": "plain.bin", "path": "payload/plain.bin"}])
        _, gates = self.gates(self.ws.manifest([mingw_no_reason, mingw_plain]))
        text = "\n".join(gates["compiler"]["lines"])
        self.assertEqual(gates["compiler"]["status"], "FAIL")
        self.assertIn("m: a user-mode build with llvm-mingw needs 'compiler_reason'", text)
        self.assertIn("mp: llvm-mingw must be named on the recipe's command line", text)
        mingw_ok = self.ws.row("m", compiler="llvm-mingw",
                               compiler_reason="libtpms requires POSIX headers that clang-cl does not provide")
        mingw_ok["args"][mingw_ok["args"].index("clang-cl")] = "llvm-mingw"
        _, gates = self.gates(self.ws.manifest([mingw_ok]))
        self.assertEqual(gates["compiler"]["status"], "PASS", gates["compiler"])


@unittest.skipUnless(shutil.which("pwsh"), "pwsh 7 is not on PATH")
class ReleaseSetRegister(unittest.TestCase):
    """build_release_set.py register in process: the rows go in, and a D3D11 record follows its new engine."""

    CAPS = {"maximum_feature_level": 0xC100, "doubles": 1, "compute_raw_structured": 1, "logic_op": 1,
            "tile_based": 0, "pixel_min_precision": 2, "other_min_precision": 2, "tiled_resources_tier": 3,
            "typed_uav_loads": 1, "rovs": 1, "stencil_ref": 1, "conservative_tier": 3, "vp_rt_index_any_shader": 1,
            "carried_from": "measured"}

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="release-set-reg-", dir=OUT))
        self.encode = build_release_set.load_config_encoder(HERE.parents[1])

    def tearDown(self):
        remove_tree(self.tmp)

    def put(self, rel, data):
        path = self.tmp / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return {"source": rel, "sha256": build_release_set.sha256_file(path), "size": len(data)}

    def test_a_new_engine_rebinds_its_record_and_keeps_the_capability_words(self):
        engine = self.put("old/engine.dll", b"engine 1")
        icd = self.put("old/icd.dll", b"icd 1")
        caps = dict(self.CAPS, engine_sha256=engine["sha256"], icd_sha256=icd["sha256"])
        old = self.encode(caps, self.tmp / engine["source"], self.tmp / icd["source"])
        config = self.put("old/amdgpu_wddm_d3d11.config", old)
        rows = [dict(engine, component="d3d11-umd", path="payload/d3d11/amdgpu_wddm_dxvk.dll", flavour="release"),
                dict(icd, component="d3d11-umd", path="payload/d3d11/amdgpu_wddm_radv.dll", flavour="release"),
                dict(config, component="d3d11-umd", path="payload/d3d11/amdgpu_wddm_d3d11.config", flavour="release",
                     built_from={"inputs": {"caps": {"inline": caps}}})]
        sources = self.tmp / "release-sources.json"
        sources.write_text(json.dumps({"schema": 4, "files": rows}), encoding="utf-8")
        new_engine = self.put("new/engine.dll", b"engine 2")
        doc = {"version": "1.2.3.4-test.1", "files": [dict(new_engine, component="d3d11-umd", flavour="release",
                                                           path="payload/d3d11/amdgpu_wddm_dxvk.dll")]}
        data, receipts, errors = build_release_set.register(doc, sources, self.tmp, HERE.parents[1], doc["version"],
                                                            self.tmp / "configs")
        self.assertEqual(errors, [])
        self.assertEqual(len(receipts), 1)
        row = [f for f in data["files"] if f["path"].endswith(".config")][0]
        raw = (self.tmp / row["source"]).read_bytes()
        self.assertEqual(raw[:68], old[:68])
        self.assertEqual(raw[68:100].hex().upper(), new_engine["sha256"])
        self.assertEqual(raw[100:132].hex().upper(), icd["sha256"])
        self.assertIn("1.2.3.4-test.1", row["built_from"]["inputs"]["caps"]["inline"]["carried_from"])

    def test_an_unchanged_pair_keeps_its_record(self):
        engine = self.put("old/engine.dll", b"engine 1")
        icd = self.put("old/icd.dll", b"icd 1")
        caps = dict(self.CAPS, engine_sha256=engine["sha256"], icd_sha256=icd["sha256"])
        config = self.put("old/amdgpu_wddm_d3d11.config",
                          self.encode(caps, self.tmp / engine["source"], self.tmp / icd["source"]))
        rows = [dict(engine, component="d3d11-umd", path="payload/d3d11/amdgpu_wddm_dxvk.dll", flavour="release"),
                dict(icd, component="d3d11-umd", path="payload/d3d11/amdgpu_wddm_radv.dll", flavour="release"),
                dict(config, component="d3d11-umd", path="payload/d3d11/amdgpu_wddm_d3d11.config", flavour="release",
                     built_from={"inputs": {"caps": {"inline": caps}}})]
        sources = self.tmp / "release-sources.json"
        sources.write_text(json.dumps({"schema": 4, "files": rows}), encoding="utf-8")
        doc = {"version": "1.2.3.4-test.1", "files": [rows[0]]}
        data, receipts, errors = build_release_set.register(doc, sources, self.tmp, HERE.parents[1], doc["version"],
                                                            self.tmp / "configs")
        self.assertEqual((errors, receipts), ([], []))
        self.assertEqual([f for f in data["files"] if f["path"].endswith(".config")][0]["source"], config["source"])

    def _pair_sources(self, x64_commit, x86_commit, skew=None, release_edits=None):
        x64 = self.put("old/x64.dll", b"x64 bytes")
        x86 = self.put("old/x86.dll", b"x86 bytes")
        r64 = dict(x64, component="vulkan", path="payload/vulkan/vulkan_radeon.dll", flavour="release",
                   built_from={"repo": "mesa", "commit": x64_commit})
        r86 = dict(x86, component="vulkan", path="payload/wow64/vulkan/vulkan_radeon.dll", flavour="release",
                   built_from={"repo": "mesa", "commit": x86_commit})
        if skew is not None:
            r86["pair_skew"] = skew
        if release_edits is not None:
            r86["release_edits"] = release_edits
        sources = self.tmp / "release-sources.json"
        sources.write_text(json.dumps({"schema": 4, "files": [r64, r86]}), encoding="utf-8")
        return sources, r64, r86

    def test_register_preserves_pair_skew_and_release_edits_when_commit_unchanged(self):
        c64, c86 = "637837ba" + "0" * 32, "aad4b64a" + "0" * 32
        old_skew = f"x86 stays on {c86[:8]} while x64 moves to {c64[:8]} until the next 32-bit lift lands"
        sources, _, _ = self._pair_sources(c64, c86, skew=old_skew, release_edits="re-signed by release")
        rebuilt86 = self.put("new/x86.dll", b"x86 bytes rebuilt")
        doc = {"version": "1.2.3.4-test.1", "files": [
            dict(rebuilt86, component="vulkan", path="payload/wow64/vulkan/vulkan_radeon.dll", flavour="release",
                 built_from={"repo": "mesa", "commit": c86})]}
        data, _, errors = build_release_set.register(doc, sources, self.tmp, HERE.parents[1], doc["version"],
                                                     self.tmp / "configs")
        self.assertEqual(errors, [])
        row86 = next(f for f in data["files"] if f["path"].startswith("payload/wow64/"))
        self.assertEqual(row86.get("pair_skew"), old_skew)
        self.assertEqual(row86.get("release_edits"), "re-signed by release")

    def test_register_preserves_pair_skew_when_old_covers_pair_and_new_does_not(self):
        c64, c86 = "637837ba" + "0" * 32, "aad4b64a" + "0" * 32
        c86_old = "11111111" + "0" * 32
        old_skew = f"the pair intentionally spans {c86[:8]} for x86 and {c64[:8]} for x64 on the fork"
        sources, _, _ = self._pair_sources(c64, c86_old, skew=old_skew)
        rebuilt86 = self.put("new/x86.dll", b"x86 bytes moved")
        doc = {"version": "1.2.3.4-test.1", "files": [
            dict(rebuilt86, component="vulkan", path="payload/wow64/vulkan/vulkan_radeon.dll", flavour="release",
                 built_from={"repo": "mesa", "commit": c86},
                 pair_skew="generic note without commit ids that does not cover the diverged pair")]}
        data, _, errors = build_release_set.register(doc, sources, self.tmp, HERE.parents[1], doc["version"],
                                                     self.tmp / "configs")
        self.assertEqual(errors, [])
        row86 = next(f for f in data["files"] if f["path"].startswith("payload/wow64/"))
        self.assertEqual(row86.get("pair_skew"), old_skew)

    def test_register_prefers_new_pair_skew_when_it_covers_both_commits(self):
        c64, c86 = "637837ba" + "0" * 32, "aad4b64a" + "0" * 32
        old_skew = f"older note covering {c86[:8]} and {c64[:8]} from previous release train"
        new_skew = f"updated manifest note explaining {c86[:8]} against {c64[:8]} for this release"
        sources, _, _ = self._pair_sources(c64, c86, skew=old_skew)
        rebuilt86 = self.put("new/x86.dll", b"x86 bytes rebuilt")
        doc = {"version": "1.2.3.4-test.1", "files": [
            dict(rebuilt86, component="vulkan", path="payload/wow64/vulkan/vulkan_radeon.dll", flavour="release",
                 built_from={"repo": "mesa", "commit": c86}, pair_skew=new_skew)]}
        data, _, errors = build_release_set.register(doc, sources, self.tmp, HERE.parents[1], doc["version"],
                                                     self.tmp / "configs")
        self.assertEqual(errors, [])
        row86 = next(f for f in data["files"] if f["path"].startswith("payload/wow64/"))
        self.assertEqual(row86.get("pair_skew"), new_skew)

    def test_register_drops_stale_pair_skew_when_pair_commits_converge(self):
        c64, c86 = "637837ba" + "0" * 32, "aad4b64a" + "0" * 32
        old_skew = f"x86 stays on {c86[:8]} while x64 moves to {c64[:8]} until the next 32-bit lift lands"
        # Case 1: wow64 moves to match x64.
        sources, _, _ = self._pair_sources(c64, c86, skew=old_skew)
        rebuilt86 = self.put("new/x86.dll", b"x86 converged")
        doc = {"version": "1.2.3.4-test.1", "files": [
            dict(rebuilt86, component="vulkan", path="payload/wow64/vulkan/vulkan_radeon.dll", flavour="release",
                 built_from={"repo": "mesa", "commit": c64})]}
        data, _, errors = build_release_set.register(doc, sources, self.tmp, HERE.parents[1], doc["version"],
                                                     self.tmp / "configs")
        self.assertEqual(errors, [])
        row86 = next(f for f in data["files"] if f["path"].startswith("payload/wow64/"))
        self.assertNotIn("pair_skew", row86)
        # Case 2: x64 moves to match untouched wow64.
        sources2, _, _ = self._pair_sources(c64, c86, skew=old_skew)
        rebuilt64 = self.put("new/x64.dll", b"x64 converged")
        doc2 = {"version": "1.2.3.4-test.1", "files": [
            dict(rebuilt64, component="vulkan", path="payload/vulkan/vulkan_radeon.dll", flavour="release",
                 built_from={"repo": "mesa", "commit": c86})]}
        data2, _, errors2 = build_release_set.register(doc2, sources2, self.tmp, HERE.parents[1], doc2["version"],
                                                       self.tmp / "configs")
        self.assertEqual(errors2, [])
        row86_2 = next(f for f in data2["files"] if f["path"].startswith("payload/wow64/"))
        self.assertNotIn("pair_skew", row86_2)

    def test_register_merges_build_artifacts_and_preserves_unrebuilt_entries(self):
        keep_art = self.put("old/keep.lib", b"keep lib")
        old_tpm = self.put("old/tpm_engine.lib", b"tpm lib v1")
        new_tpm = self.put("new/tpm_engine.lib", b"tpm lib v2")
        payload_file = self.put("old/stage.efi", b"efi v1")
        sources = self.tmp / "release-sources.json"
        sources.write_text(json.dumps({
            "schema": 4,
            "files": [dict(payload_file, component="efi", path="payload/efi/stage.efi", flavour="shared")],
            "build_artifacts": [
                dict(keep_art, component="other", path="internal/other/keep.lib", flavour="shared"),
                dict(old_tpm, component="tpm", path="internal/tpm/tpm_engine.lib", flavour="shared"),
            ],
        }), encoding="utf-8")
        doc = {
            "version": "1.2.3.4-test.1",
            "files": [],
            "build_artifacts": [dict(new_tpm, component="tpm", path="internal/tpm/tpm_engine.lib", flavour="shared")],
        }
        data, _, errors = build_release_set.register(doc, sources, self.tmp, HERE.parents[1], doc["version"],
                                                     self.tmp / "configs")
        self.assertEqual(errors, [])
        self.assertEqual([f["path"] for f in data["files"]], ["payload/efi/stage.efi"])
        by_art = {a["path"]: a for a in data["build_artifacts"]}
        self.assertEqual(sorted(by_art), ["internal/other/keep.lib", "internal/tpm/tpm_engine.lib"])
        self.assertEqual(by_art["internal/other/keep.lib"]["sha256"], keep_art["sha256"])
        self.assertEqual(by_art["internal/tpm/tpm_engine.lib"]["sha256"], new_tpm["sha256"])

    def test_register_drops_stale_lag_pair_skew_when_x64_sibling_moves(self):
        c_a = "aaaaaaaa" + "0" * 32
        c_b = "bbbbbbbb" + "0" * 32
        c_c = "cccccccc" + "0" * 32
        lag_skew = "the 32-bit build lags behind x64 until the next release lift rebuilds wow64"
        # (a1) Both x64 (B -> C) and wow64 (stays A, no pair_skew) rebuilt: stale lag skew is NOT copied.
        sources, _, _ = self._pair_sources(c_b, c_a, skew=lag_skew)
        new_x64 = self.put("new/x64.dll", b"x64 at C")
        new_x86 = self.put("new/x86.dll", b"x86 at A")
        doc = {"version": "1.2.3.4-test.1", "files": [
            dict(new_x64, component="vulkan", path="payload/vulkan/vulkan_radeon.dll", flavour="release",
                 built_from={"repo": "mesa", "commit": c_c}),
            dict(new_x86, component="vulkan", path="payload/wow64/vulkan/vulkan_radeon.dll", flavour="release",
                 built_from={"repo": "mesa", "commit": c_a}),
        ]}
        data, _, errors = build_release_set.register(doc, sources, self.tmp, HERE.parents[1], doc["version"],
                                                     self.tmp / "configs")
        self.assertEqual(errors, [])
        row86 = next(f for f in data["files"] if f["path"].startswith("payload/wow64/"))
        self.assertNotIn("pair_skew", row86)
        # (a2) Only x64 moves B -> C while wow64 is untouched at A: stale lag skew is also dropped.
        sources2, _, _ = self._pair_sources(c_b, c_a, skew=lag_skew)
        doc2 = {"version": "1.2.3.4-test.1", "files": [
            dict(new_x64, component="vulkan", path="payload/vulkan/vulkan_radeon.dll", flavour="release",
                 built_from={"repo": "mesa", "commit": c_c}),
        ]}
        data2, _, errors2 = build_release_set.register(doc2, sources2, self.tmp, HERE.parents[1], doc2["version"],
                                                       self.tmp / "configs")
        self.assertEqual(errors2, [])
        row86_2 = next(f for f in data2["files"] if f["path"].startswith("payload/wow64/"))
        self.assertNotIn("pair_skew", row86_2)
        # (b) Both A and B unchanged: lag pair_skew IS preserved.
        sources3, _, _ = self._pair_sources(c_b, c_a, skew=lag_skew)
        doc3 = {"version": "1.2.3.4-test.1", "files": [
            dict(new_x86, component="vulkan", path="payload/wow64/vulkan/vulkan_radeon.dll", flavour="release",
                 built_from={"repo": "mesa", "commit": c_a}),
        ]}
        data3, _, errors3 = build_release_set.register(doc3, sources3, self.tmp, HERE.parents[1], doc3["version"],
                                                       self.tmp / "configs")
        self.assertEqual(errors3, [])
        row86_3 = next(f for f in data3["files"] if f["path"].startswith("payload/wow64/"))
        self.assertEqual(row86_3.get("pair_skew"), lag_skew)
        # (c) Full 40-char commit equality: two commits sharing an 8-char prefix do NOT falsely converge.
        c_p1 = "abcdef12" + "0" * 32
        c_p2 = "abcdef12" + "1" * 32
        sources4, _, _ = self._pair_sources(c_p1, c_p2, skew=lag_skew)
        doc4 = {"version": "1.2.3.4-test.1", "files": [
            dict(new_x86, component="vulkan", path="payload/wow64/vulkan/vulkan_radeon.dll", flavour="release",
                 built_from={"repo": "mesa", "commit": c_p2}),
        ]}
        data4, _, errors4 = build_release_set.register(doc4, sources4, self.tmp, HERE.parents[1], doc4["version"],
                                                       self.tmp / "configs")
        self.assertEqual(errors4, [])
        row86_4 = next(f for f in data4["files"] if f["path"].startswith("payload/wow64/"))
        self.assertEqual(row86_4.get("pair_skew"), lag_skew)

    def test_null_build_artifacts_handled_cleanly_in_source_rows_and_register(self):
        payload_file = self.put("old/stage.efi", b"efi v1")
        sources = self.tmp / "release-sources.json"
        sources.write_text(json.dumps({
            "schema": 4,
            "files": [dict(payload_file, component="efi", path="payload/efi/stage.efi", flavour="shared")],
            "build_artifacts": None,
        }), encoding="utf-8")
        loaded = build_release_set.source_rows(sources)
        self.assertIn(("payload/efi/stage.efi", "release"), loaded)
        # Register with no new build_artifacts must not crash on null.
        data, _, errors = build_release_set.register(
            {"version": "1.2.3.4-test.1", "files": []}, sources, self.tmp, HERE.parents[1], "1.2.3.4-test.1",
            self.tmp / "configs")
        self.assertEqual(errors, [])
        # Register with new build_artifacts replaces null with list cleanly.
        tpm = self.put("new/tpm_engine.lib", b"tpm lib")
        data2, _, errors2 = build_release_set.register(
            {"version": "1.2.3.4-test.1", "files": [],
             "build_artifacts": [dict(tpm, component="tpm", path="internal/tpm/tpm_engine.lib", flavour="shared")]},
            sources, self.tmp, HERE.parents[1], "1.2.3.4-test.1", self.tmp / "configs")
        self.assertEqual(errors2, [])
        self.assertEqual([a["path"] for a in data2["build_artifacts"]], ["internal/tpm/tpm_engine.lib"])

    def test_package_registration_checks_build_artifacts_and_complete_headless_enforces_timeout(self):
        # Minor note 1: build-release-set.ps1 checks $rowsDoc.build_artifacts against $registered.build_artifacts.
        script_text = (HERE / "build-release-set.ps1").read_text(encoding="utf-8")
        self.assertIn("if ($rowsDoc.build_artifacts)", script_text)
        self.assertIn("$registered.build_artifacts | Where-Object", script_text)
        # Minor note 2: Complete-Headless enforces Handle.timeout even when called directly without WaitForExit.
        cmd = (
            f". '{HERE / 'headless.ps1'}'; "
            "$h = Start-Headless -File 'pwsh' -Arguments @('-NoProfile', '-Command', 'Start-Sleep -Seconds 30') -TimeoutSeconds 1; "
            "try { [void](Complete-Headless -Handle $h); exit 2 } "
            "catch { if ($_.Exception.Message -match 'timeout after 1 s') { 'TIMEOUT_OK'; exit 0 }; throw }"
        )
        r = subprocess.run(["pwsh", "-NoProfile", "-Command", cmd], capture_output=True, text=True, timeout=30)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("TIMEOUT_OK", r.stdout)


class ReleaseSetSources(unittest.TestCase):
    """What a registered row changes beside itself: the 'sources' texts, and which edits keep an artifact."""

    OLD, NEW = "a" * 40, "b" * 40

    def test_register_moves_the_source_texts_to_the_new_build(self):
        data = {"kmd_version": "1.2.3.4", "sources": {
            "kmd": f"bc250-win {self.OLD} (old line): the old KMD",
            "d3d12_shell": f"Current old.1 payload sources. release payload/d3d12/x.dll: amdgpu-wddm {self.OLD}; "
                           f"lab payload/d3d12/x.dll: amdgpu-wddm {self.OLD}. Rows keep the rest.",
            "firmware": "linux-firmware 0123, downloaded by the installer"},
            "files": [{"path": "payload/kmd/bc250kmd.sys", "flavour": "release",
                       "built_from": {"repo": "amdgpu-wddm", "commit": self.NEW}},
                      {"path": "payload/d3d12/x.dll", "flavour": "release",
                       "built_from": {"repo": "amdgpu-wddm", "commit": self.NEW}},
                      {"path": "payload/d3d12/x.dll", "flavour": "lab",
                       "built_from": {"repo": "amdgpu-wddm", "commit": self.OLD}}]}
        changed = {("payload/kmd/bc250kmd.sys", "release"), ("payload/d3d12/x.dll", "release")}
        keys = build_release_set.refresh_sources(data, "1.2.3.4-new.2", changed)
        texts = data["sources"]
        self.assertEqual(sorted(keys), ["d3d12_shell", "kmd"])
        self.assertTrue(texts["kmd"].startswith(f"bc250-win {self.NEW} (KMD 1.2.3.4): the new.2 KMD"))
        self.assertEqual(texts["d3d12_shell"], f"Current new.2 payload sources. release payload/d3d12/x.dll: "
                                               f"amdgpu-wddm {self.NEW}; lab payload/d3d12/x.dll: amdgpu-wddm "
                                               f"{self.OLD}. Rows keep the rest.")
        self.assertEqual(texts["firmware"], "linux-firmware 0123, downloaded by the installer")

    def test_a_new_pair_skew_keeps_the_artifact_and_a_new_file_does_not(self):
        row = {"repo": "r", "commit": self.OLD, "outputs": [{"file": "a.dll", "path": "payload/a.dll"}]}
        noted = copy.deepcopy(row)
        noted["outputs"][0]["pair_skew"] = "a sentence that says why the two builds differ"
        moved = copy.deepcopy(row)
        moved["outputs"][0]["file"] = "b.dll"
        self.assertEqual(build_release_set.build_key(row), build_release_set.build_key(noted))
        self.assertNotEqual(build_release_set.build_key(row), build_release_set.build_key(moved))


class ReleaseSetRuns(unittest.TestCase):
    """build-release-set.ps1 end to end, on stub recipes."""

    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="release-set-", dir=OUT)
        self.ws = Workspace(self.tmp)

    def tearDown(self):
        remove_tree(self.tmp)

    def assertTreesGone(self):
        self.assertFalse(self.ws.work.exists() and any(self.ws.work.iterdir()), list(self.ws.work.glob("*")))
        self.assertEqual(len(git(self.ws.repo, "worktree", "list").splitlines()), 1)

    def test_the_scheduler_keeps_to_max_parallel(self):
        test = {"name": "unit", "run": "hosttest.ps1", "args": ["-Build", "{out}"],
                "summary": r"checks=(?<checks>\d+), failures=(?<failures>\d+), skipped=(?<skipped>\d+)",
                "pass": "^PASSED: 0 failure"}
        rows = [self.ws.row("a", tests=[test]), self.ws.row("b"), self.ws.row("c"),
                self.ws.row("d", extra=["-Payload", "{payload:payload/a.bin}"])]
        code, out = self.ws.run(self.ws.manifest(rows), "-MaxParallel", "2")
        self.assertEqual(code, 0, out)
        spans = self.ws.intervals()
        self.assertEqual(sorted(spans), ["a", "b", "c", "d"], out)
        self.assertEqual(most_at_once(spans), 2, (spans, out))
        self.assertGreaterEqual(spans["d"][0], spans["a"][1], "d reads the output of a, so it starts after a ends")
        report = self.ws.report()
        self.assertEqual(report["status"], "ok")
        a = next(b for b in report["builds"] if b["id"] == "a")
        self.assertEqual(a["tests"][0]["status"], "pass")
        self.assertEqual(a["tests"][0]["summary"], {"checks": 7, "failures": 0, "skipped": 1})
        rows_doc = json.loads((self.ws.out / "release-sources.rows.json").read_text(encoding="utf-8"))
        files = {f["path"]: f for f in rows_doc["files"]}
        self.assertEqual(sorted(files), ["payload/a.bin", "payload/b.bin", "payload/c.bin", "payload/d.bin"])
        art = self.ws.root / files["payload/d.bin"]["source"]
        self.assertEqual(build_release_set.sha256_file(art), files["payload/d.bin"]["sha256"])
        a_hash = files["payload/a.bin"]["sha256"]
        self.assertIn(a_hash, art.read_text())
        self.assertEqual(files["payload/a.bin"]["built_from"]["args"][-2:], ["-Version", "1.2.3.4-test.1"])
        self.assertIn("{payload:payload/a.bin}", files["payload/d.bin"]["built_from"]["args"])
        self.assertTreesGone()

    def test_the_scheduler_keeps_to_the_disk_budget(self):
        # Room for two builds of 1 GB under the warning line, with four slots.
        self.ws.set_disk(counted=int(490 * GB), warn=int(492.5 * GB), free=1000 * GB, free_warn=0)
        rows = [self.ws.row(x, sleep=3) for x in "abcd"]
        code, out = self.ws.run(self.ws.manifest(rows), "-MaxParallel", "4")
        self.assertEqual(code, 0, out)
        spans = self.ws.intervals()
        self.assertEqual(sorted(spans), ["a", "b", "c", "d"], out)
        self.assertEqual(most_at_once(spans), 2, (spans, out))
        # A build that can never fit fails the release set with the disk's own message, and nothing else starts.
        rows = [self.ws.row("big", peak=5), self.ws.row("e")]
        shutil.rmtree(self.ws.events)
        code, out = self.ws.run(self.ws.manifest(rows), "-MaxParallel", "4")
        self.assertEqual(code, 1, out)
        self.assertIn("FAIL disk: big needs 5.0 GB", out)
        self.assertFalse(self.ws.events.exists(), out)
        self.assertTreesGone()

    def test_incomplete_context_refuses_plan_and_build_without_dispatch(self):
        manifest = self.ws.manifest([self.ws.row('a', sleep=0)])
        missing = self.ws.root / 'missing-tool.exe'
        for mode in (('-Plan',), (), ('-Rebuild',)):
            with self.subTest(mode=mode):
                code, output = self.ws.run(manifest, '-Tool', f'custom={missing}', *mode)
                self.assertNotEqual(code, 0, output)
                self.assertIn('BUILD REFUSED', output)
                self.assertIn('before planning or preflight', output)
                self.assertIn('missing-tool.exe', output)
                self.assertFalse((self.ws.out/'plan.json').exists())
                self.assertFalse((self.ws.out/'recipe-params.json').exists())
                self.assertFalse((self.ws.out/'release-report.json').exists())
                receipt=json.loads((self.ws.out/'build-context.json').read_text())
                self.assertFalse(receipt['complete'])
                self.assertFalse(self.ws.intervals())

    def test_manual_reuse_warns_about_changed_tool_context_without_upgrading_it(self):
        manifest = self.ws.manifest([self.ws.row('a', sleep=0), self.ws.row('b', sleep=0)])
        code, output = self.ws.run(manifest)
        self.assertEqual(code, 0, output)
        old = next(b for b in self.ws.report()['builds'] if b['id'] == 'a')['definition']['reuse_context']
        tools = self.ws.root / 'toolchain'
        tools.mkdir()
        (tools / 'compiler.bin').write_bytes(b'changed tools')
        code, output = self.ws.run(manifest, '-Only', 'b')
        self.assertEqual(code, 0, output)
        self.assertIn('WARNING: manual reuse of a retains a different or missing tool context', output)
        kept = next(b for b in self.ws.report()['builds'] if b['id'] == 'a')
        self.assertTrue(kept['kept'])
        self.assertEqual(kept['definition']['reuse_context'], old)

    def test_plan_builds_nothing(self):
        rows = [self.ws.row("a"), self.ws.row("b", extra=["-Payload", "{payload:payload/a.bin}"])]
        code, out = self.ws.run(self.ws.manifest(rows), "-Plan")
        self.assertEqual(code, 0, out)
        self.assertIn("-Name a -Sleep 2 -Compiler clang-cl", out)
        self.assertIn(str(self.ws.out / "artifacts" / "release" / "a" / "a.bin"), out)
        self.assertIn("-> payload/b.bin (release)", out)
        self.assertIn("nothing built", out)
        self.assertFalse(self.ws.events.exists())
        self.assertFalse((self.ws.out / "artifacts").exists())
        self.assertFalse((self.ws.out / "logs").exists())
        self.assertFalse((self.ws.out / "release-report.json").exists())
        self.assertFalse(self.ws.work.exists())
        self.assertTreesGone()

    def test_the_gates_refuse_before_any_build(self):
        unpushed = self.ws.commit("work that is not pushed")
        code, out = self.ws.run(self.ws.manifest([self.ws.row("a", commit=unpushed)], recipe_commit=unpushed))
        self.assertEqual(code, 1, out)
        self.assertIn("gate published: FAIL", out)
        self.assertIn("nothing is built", out)
        self.assertFalse(self.ws.events.exists())
        self.assertEqual(self.ws.report()["status"], "gates-failed")
        code, out = self.ws.run(self.ws.manifest([self.ws.row("a", commit=unpushed)], recipe_commit=unpushed),
                                "-AllowUnpushed", "-Plan")
        self.assertEqual(code, 0, out)
        self.assertIn("gate published: WARN", out)
        trailer = self.ws.commit("a fix\n\nCo-Authored-By: GPT-5 <noreply@openai.com>\n")
        git(self.ws.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
        git(self.ws.repo, "fetch", "-q", "origin")
        implicit = self.ws.row("b", commit=trailer)
        i = implicit["args"].index("-Compiler")
        del implicit["args"][i:i + 2]
        code, out = self.ws.run(self.ws.manifest([implicit], recipe_commit=trailer), "-Plan")
        self.assertEqual(code, 1, out)
        self.assertIn("gate attribution: FAIL", out)
        self.assertIn("'Co-Authored-By'", out)
        self.assertIn("gate compiler: FAIL", out)
        self.assertIn("b: stub.ps1 takes -Compiler and the row does not pass it", out)
        self.assertFalse(self.ws.events.exists())
        self.assertTreesGone()

    def test_a_failed_build_fails_the_set_and_keeps_its_log(self):
        rows = [self.ws.row("a", sleep=0), self.ws.row("bad", sleep=0, extra=["-Fail"]), self.ws.row("c", sleep=0)]
        code, out = self.ws.run(self.ws.manifest(rows), "-MaxParallel", "1")
        self.assertEqual(code, 1, out)
        report = self.ws.report()
        status = {b["id"]: b["status"] for b in report["builds"]}
        self.assertEqual(status, {"a": "ok", "bad": "failed", "c": "not-started"}, out)
        self.assertEqual(report["status"], "failed")
        log = Path(next(b for b in report['builds'] if b['id'] == 'bad')['log_dir']) / 'build.log'
        self.assertIn("recipe bad fails on purpose", log.read_text(encoding="utf-8-sig", errors="replace"))
        self.assertIn("see " + str(log), next(b for b in report["builds"] if b["id"] == "bad")["error"])
        self.assertTrue((self.ws.out / "artifacts" / "release" / "a" / "a.bin").is_file())
        self.assertFalse((self.ws.out / "artifacts" / "release" / "bad").exists())
        rows_doc = json.loads((self.ws.out / "release-sources.rows.json").read_text(encoding="utf-8"))
        self.assertEqual([f["path"] for f in rows_doc["files"]], ["payload/a.bin"])
        self.assertTreesGone()
        # -Only rebuilds the failed row and keeps the artifact of the good one, whose row takes the note that the
        # manifest gave it since.
        rows[1] = self.ws.row("bad", sleep=0)
        rows[0]["outputs"][0]["pair_skew"] = "a sentence that the kept row takes from the manifest of this run"
        code, out = self.ws.run(self.ws.manifest(rows), "-Only", "bad,c")
        self.assertEqual(code, 0, out)
        report = self.ws.report()
        self.assertEqual({b["id"]: (b["status"], bool(b.get("kept"))) for b in report["builds"]},
                         {"a": ("ok", True), "bad": ("ok", False), "c": ("ok", False)})
        rows_doc = json.loads((self.ws.out / "release-sources.rows.json").read_text(encoding="utf-8"))
        a = next(f for f in rows_doc["files"] if f["path"] == "payload/a.bin")
        self.assertEqual(a.get("pair_skew"), rows[0]["outputs"][0]["pair_skew"])

    def test_a_deleted_work_folder_leaves_no_registration_that_stops_the_next_run(self):
        # BD-264: -Keep leaves <Work>\_<hash> registered; after the Work folder went as a folder, the next run
        # stopped at its start. A killed job leaves the registration of its row tree the same way.
        rows = [self.ws.row("a", sleep=0), self.ws.row("b", sleep=0, tree="worktree")]
        manifest = self.ws.manifest(rows)
        code, out = self.ws.run(manifest, "-Keep")
        self.assertEqual(code, 0, out)
        self.assertGreater(len(git(self.ws.repo, "worktree", "list").splitlines()), 1, "-Keep keeps the shared tree")
        shutil.rmtree(self.ws.work)
        git(self.ws.repo, "worktree", "add", "--detach", str(self.ws.work / "b" / "s"), "HEAD")
        other = self.ws.base / "other-lane" / "b" / "s"
        git(self.ws.repo, "worktree", "add", "--detach", str(other), "HEAD")
        shutil.rmtree(self.ws.work)
        shutil.rmtree(other)
        # Exercise worktree creation explicitly. The default correctly needs no tree for already built rows.
        code, out = self.ws.run(manifest, '-Rebuild')
        self.assertEqual(code, 0, out)
        self.assertIn("removed the registration of " + str(self.ws.work / "b" / "s"), out)
        listed = git(self.ws.repo, "worktree", "list", "--porcelain").replace("\\", "/")
        self.assertIn(str(other).replace("\\", "/"), listed, "another lane's registration stays")
        git(self.ws.repo, "worktree", "prune")
        self.assertTreesGone()

    def test_a_tree_input_comes_from_a_later_checkout_with_the_module_stores(self):
        # BD-285 end to end: the first checkout of the commit has no module store. The tree comes from the second,
        # with sub/inner checked out (the stub hashes a file of it into its output); with no checkout that has every
        # store, -Plan already fails the commits gate and nothing is built.
        commit = self.ws.module_checkouts()

        def manifest(checkouts):
            row = self.ws.row("a", sleep=0, extra=["-Payload", "{input:mod}/sub/inner/innersrc.txt"],
                              inputs={"mod": {"repo": "mod", "commit": commit}})
            m = self.ws.manifest([row])
            m["repositories"]["mod"] = {"url": "https://example.invalid/mod", "checkouts": checkouts}
            return m
        code, out = self.ws.run(manifest(["mod-bare", "mod-full"]), "-AllowUnpushed")
        self.assertEqual(code, 0, out)
        inner = build_release_set.sha256_file(self.ws.root / "innersrc" / "innersrc.txt")
        self.assertIn(inner, (self.ws.out / "artifacts" / "release" / "a" / "a.bin").read_text())
        self.assertEqual(len(git(self.ws.root / "mod-bare", "worktree", "list").splitlines()), 1)
        self.assertEqual(len(git(self.ws.root / "mod-full", "worktree", "list").splitlines()), 1)
        shutil.rmtree(self.ws.events)
        code, out = self.ws.run(manifest(["mod-bare", "mod-half"]), "-AllowUnpushed", "-Plan")
        self.assertEqual(code, 1, out)
        self.assertIn("gate commits: FAIL", out)
        self.assertIn("no checkout can make its tree with every submodule", out)
        self.assertFalse(self.ws.events.exists())

    def builds(self):
        return {b["id"]:(b["status"], bool(b.get("kept")), bool(b.get("carried"))) for b in self.ws.report()["builds"]}

    def test_a_gate_failed_run_keeps_the_earlier_builds(self):
        # BD-244: a run that stopped at the size gate wrote a report with no builds, and the next -Only run in the
        # same -Out had to build every row again.
        rows = [self.ws.row("a", sleep=0), self.ws.row("b", sleep=0, extra=["-Payload", "{payload:payload/a.bin}"]),
                self.ws.row("c", sleep=0)]
        manifest = self.ws.manifest(rows)
        code, out = self.ws.run(manifest)
        self.assertEqual(code, 0, out)
        self.ws.set_disk(counted=int(500 * GB), warn=int(490 * GB), free=1000 * GB, free_warn=0)
        code, out = self.ws.run(manifest, "-Only", "b", "-GuardMaxAge", "0")
        self.assertEqual(code, 1, out)
        self.assertIn("gate size: FAIL", out)
        self.assertEqual(self.ws.report()["status"], "gates-failed")
        self.assertEqual(self.builds(), {"a": ("ok", True, False), "c": ("ok", True, False),
                                         "b": ("ok", False, True)}, out)
        # The next plan of the same manifest keeps the same rows, and a run with another -Only still finds b.
        self.ws.set_disk(counted=0, warn=1000 * GB, free=1000 * GB, free_warn=0)
        plan, errors = self.ws.plan(manifest, only=["b"])
        self.assertEqual(errors, [])
        self.assertEqual(sorted(k["id"] for k in plan["kept"]), ["a", "c"])
        code, out = self.ws.run(manifest, "-Only", "c", "-GuardMaxAge", "0")
        self.assertEqual(code, 0, out)
        self.assertEqual(self.builds(), {"a": ("ok", True, False), "b": ("ok", True, False),
                                         "c": ("ok", False, False)}, out)
        rows_doc = json.loads((self.ws.out / "release-sources.rows.json").read_text(encoding="utf-8"))
        self.assertEqual(sorted(f["path"] for f in rows_doc["files"]), ["payload/a.bin", "payload/b.bin", "payload/c.bin"])
        self.assertTreesGone()

    def test_keep_from_imports_the_builds_of_an_earlier_round(self):
        # BD-244, second shape: a row built in an earlier round directory was unknown to the next round.
        rows = [self.ws.row("a", sleep=0), self.ws.row("b", sleep=0, extra=["-Payload", "{payload:payload/a.bin}"])]
        manifest = self.ws.manifest(rows)
        code, out = self.ws.run(manifest)
        self.assertEqual(code, 0, out)
        round1 = self.ws.root / "round1"
        self.ws.out.rename(round1)
        code, out = self.ws.run(manifest, "-Only", "b")
        self.assertEqual(code, 1, out)
        self.assertIn("needs the outputs of row a", out)
        code, out = self.ws.run(manifest, "-Only", "b", "-KeepFrom", str(round1))
        self.assertEqual(code, 0, out)
        self.assertIn("imported from", out)
        report = self.ws.report()
        a = next(b for b in report["builds"] if b["id"] == "a")
        self.assertTrue(a["kept"])
        self.assertEqual(a["imported_from"]["out"], str(round1))
        copied = Path(a["outputs"][0]["artifact"])
        self.assertTrue(copied.is_relative_to(self.ws.out / "artifacts"), copied)
        self.assertEqual(build_release_set.sha256_file(copied), a["outputs"][0]["sha256"])
        rows_doc = json.loads((self.ws.out / "release-sources.rows.json").read_text(encoding="utf-8"))
        files = {f["path"]: f for f in rows_doc["files"]}
        self.assertEqual(files["payload/a.bin"]["source"], copied.relative_to(self.ws.root).as_posix())
        self.assertIn(files["payload/a.bin"]["sha256"], (self.ws.root / files["payload/b.bin"]["source"]).read_text())
        # A changed file at the source is refused before any build.
        shutil.rmtree(self.ws.out)
        (round1 / "artifacts" / "release" / "a" / "a.bin").write_text("not the build", encoding="utf-8")
        shutil.rmtree(self.ws.events)
        code, out = self.ws.run(manifest, "-Only", "b", "-KeepFrom", str(round1))
        self.assertEqual(code, 1, out)
        self.assertIn("is gone or changed", out)
        self.assertFalse(self.ws.events.exists(), out)
        code, out = self.ws.run(manifest, "-KeepFrom", str(round1))
        self.assertEqual(code, 0, out)
        self.assertIn('an earlier artifact is missing or changed', out)
        self.assertEqual({b['id']: bool(b.get('kept')) for b in self.ws.report()['builds']}, {'a': False, 'b': False})
        rebuilt = next(b for b in self.ws.report()['builds'] if b['id'] == 'a')
        self.assertEqual(rebuilt['outputs'][0]['sha256'], a['outputs'][0]['sha256'])
        self.assertEqual((round1 / 'artifacts/release/a/a.bin').read_text(), 'not the build')
        self.assertTreesGone()

    def test_keep_from_without_only_builds_only_the_changed_rows(self):
        # tester.38 built all 60 rows for a change of 6. -KeepFrom alone imports every row whose earlier build
        # stands for it and builds the changed row and the rows that take its payload.
        rows = [self.ws.row("a", sleep=0), self.ws.row("b", sleep=0, extra=["-Payload", "{payload:payload/a.bin}"]),
                self.ws.row("c", sleep=0)]
        code, out = self.ws.run(self.ws.manifest(rows))
        self.assertEqual(code, 0, out)
        round1 = self.ws.root / "round1"
        self.ws.out.rename(round1)
        moved = self.ws.commit("a moves", name="a-moves.txt")
        git(self.ws.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
        rows[0] = self.ws.row("a", sleep=0, commit=moved)
        code, out = self.ws.run(self.ws.manifest(rows), "-KeepFrom", str(round1))
        self.assertEqual(code, 0, out)
        self.assertIn("build a: the manifest row changed", out)
        self.assertIn("build b: it takes a payload of a, which this run builds", out)
        report = self.ws.report()
        kept = {b["id"]: bool(b.get("kept")) for b in report["builds"]}
        self.assertEqual(kept, {"a": False, "b": False, "c": True}, out)
        c = next(b for b in report["builds"] if b["id"] == "c")
        self.assertEqual(c["imported_from"]["out"], str(round1))
        # Nothing changed: nothing is built.
        round2 = self.ws.root / "round2"
        self.ws.out.rename(round2)
        shutil.rmtree(self.ws.events, ignore_errors=True)
        code, out = self.ws.run(self.ws.manifest(rows), "-KeepFrom", str(round2))
        self.assertEqual(code, 0, out)
        self.assertNotIn("  build ", out)
        self.assertFalse(self.ws.events.exists(), out)
        self.assertTreesGone()

    def test_keep_from_stamps_an_earlier_release_build_with_the_new_version(self):
        # Every recipe stamps the release version into its files as its last step, so a new release version made
        # every row stand for nothing and the whole set was built again. The import now stamps the copy with the
        # new version: the bytes must be those that a build for the new version gives.
        import sys
        sys.path.insert(0, str(HERE.parents[1] / "tools" / "build"))
        import test_versionstamp
        image = self.ws.root / "fixture" / "image.dll"
        image.parent.mkdir(parents=True)
        image.write_bytes(test_versionstamp.make_pe())
        (self.ws.repo / "pestub.ps1").write_bytes(PESTUB)
        head = self.ws.commit("a recipe that stamps a PE image", name="pestub-note.txt")
        git(self.ws.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
        repo = HERE.parents[1]
        rows = [self.ws.row("p", commit=head, recipe="pestub.ps1",
                            args=["-Out", "{out}", "-Name", "p", "-Compiler", "clang-cl", "-Version", "{version}",
                                  "-Image", str(image), "-Stamp", str(repo / "tools/build/versionstamp.py"),
                                  "-Inf", str(repo / "driver/kmd/bc250kmd.inf"), "-Python", sys.executable],
                            outputs=[{"file": "p.dll", "path": "payload/d3d12/p.dll"}])]

        def manifest(version):
            m = self.ws.manifest(rows, recipe_commit=head)
            m["version"] = version
            return m

        code, out = self.ws.run(manifest("1.2.3.4-test.1"))
        self.assertEqual(code, 0, out)
        round1 = self.ws.root / "round1"
        self.ws.out.rename(round1)
        code, out = self.ws.run(manifest("1.2.3.5-test.2"), "-KeepFrom", str(round1))
        self.assertEqual(code, 0, out)
        self.assertNotIn("  build p", out)
        self.assertIn("restamped p: 1.2.3.4-test.1 -> 1.2.3.5-test.2", out)
        restamped = next(b for b in self.ws.report()["builds"] if b["id"] == "p")
        self.assertTrue(restamped["kept"])
        art = Path(restamped["outputs"][0]["artifact"])
        self.assertEqual(build_release_set.sha256_file(art), restamped["outputs"][0]["sha256"])
        self.assertNotEqual(restamped["outputs"][0]["restamped_from_sha256"], restamped["outputs"][0]["sha256"])
        rows_doc = json.loads((self.ws.out / "release-sources.rows.json").read_text(encoding="utf-8"))
        self.assertEqual(rows_doc["files"][0]["sha256"], restamped["outputs"][0]["sha256"])
        # A build for the new version gives the same bytes.
        stamped = self.ws.root / "restamped"
        self.ws.out.rename(stamped)
        code, out = self.ws.run(manifest("1.2.3.5-test.2"))
        self.assertEqual(code, 0, out)
        fresh = next(b for b in self.ws.report()["builds"] if b["id"] == "p")
        self.assertFalse(fresh.get("kept"))
        self.assertEqual(fresh["outputs"][0]["sha256"], restamped["outputs"][0]["sha256"])
        self.assertEqual(fresh["outputs"][0]["image_sha256"], restamped["outputs"][0]["image_sha256"])

    def test_a_moved_recipe_commit_keeps_the_build_when_the_recipe_is_the_same(self):
        # BD-244: the recipe commit of the manifest moved; a hand edit set the old one per row after an empty
        # git diff. The tool now makes that check itself and keeps the commit that built the row in its rows.
        (self.ws.repo / "sub").mkdir()
        (self.ws.repo / "sub" / "stub.ps1").write_bytes(STUB)
        c1 = self.ws.commit("a recipe in a directory of its own", name="sub/README.txt")
        git(self.ws.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
        git(self.ws.repo, "fetch", "-q", "origin")

        def rows(recipe_commit):
            return [self.ws.row("a", sleep=0, recipe="sub/stub.ps1", recipe_commit=recipe_commit),
                    self.ws.row("b", sleep=0, extra=["-Payload", "{payload:payload/a.bin}"])]
        code, out = self.ws.run(self.ws.manifest(rows(c1), recipe_commit=c1))
        self.assertEqual(code, 0, out)
        c2 = self.ws.commit("a change outside the recipe directory")
        git(self.ws.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
        git(self.ws.repo, "fetch", "-q", "origin")
        code, out = self.ws.run(self.ws.manifest(rows(c2), recipe_commit=c2), "-Only", "b")
        self.assertEqual(code, 0, out)
        self.assertIn(f"recipe commit {c2[:8]} in the manifest, {c1[:8]} built it", out)
        rows_doc = json.loads((self.ws.out / "release-sources.rows.json").read_text(encoding="utf-8"))
        a = next(f for f in rows_doc["files"] if f["path"] == "payload/a.bin")
        self.assertEqual(a["built_from"]["recipe_commit"], c1)
        c3 = self.ws.commit("# a change of the recipe\n", name="sub/stub.ps1")
        git(self.ws.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
        git(self.ws.repo, "fetch", "-q", "origin")
        code, out = self.ws.run(self.ws.manifest(rows(c3), recipe_commit=c3), "-Only", "b")
        self.assertEqual(code, 1, out)
        self.assertIn(f"sub differ between the recipe commits {c1[:8]} and {c3[:8]}", out)
        self.assertTreesGone()


@unittest.skipUnless(os.name == "nt", "a sharing violation is a Windows behaviour")
class ReportReaderRetry(unittest.TestCase):
    """BD-345: read_report retries an open that Windows refuses while the file is held, and only for its bound."""

    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="bc250-report-reader-", dir=OUT)
        self.path = Path(self.tmp) / "release-report.json"
        self.path.write_text(json.dumps({"status": "running"}), encoding="utf-8")

    def tearDown(self):
        remove_tree(self.tmp)

    def hold(self, seconds):
        """Open the report with no sharing (as a replace in progress does) for seconds, in a thread. Returns the
        thread after the handle is open."""
        import ctypes
        from ctypes import wintypes
        kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel32.CreateFileW.restype = wintypes.HANDLE
        kernel32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                                         wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
        kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
        opened = threading.Event()
        failure = []

        def run():
            handle = kernel32.CreateFileW(str(self.path), 0x80000000, 0, None, 3, 0x80, None)   # GENERIC_READ, share 0
            if handle in (None, wintypes.HANDLE(-1).value):
                failure.append(ctypes.get_last_error())
                opened.set()
                return
            opened.set()
            time.sleep(seconds)
            kernel32.CloseHandle(handle)

        thread = threading.Thread(target=run)
        thread.start()
        self.assertTrue(opened.wait(5))
        self.assertEqual(failure, [], "the fixture could not hold the file")
        return thread

    def test_a_refused_open_is_retried_until_the_file_is_free(self):
        refused = []
        thread = self.hold(0.4)
        try:
            report = read_report(self.path, bound=5, on_refused=lambda: refused.append(1))
        finally:
            thread.join()
        self.assertEqual(report, {"status": "running"})
        self.assertGreater(len(refused), 1, "the reader did not meet the held file")

    def test_without_a_retry_the_held_file_is_an_error(self):
        # Negative control: the reader before BD-345 (no bound) fails on the same held file.
        thread = self.hold(0.4)
        try:
            with self.assertRaises(PermissionError):
                read_report(self.path, bound=0)
        finally:
            thread.join()

    def test_a_file_held_past_the_bound_still_fails(self):
        thread = self.hold(1.5)
        try:
            start = time.monotonic()
            with self.assertRaises(PermissionError):
                read_report(self.path, bound=0.3)
            self.assertGreaterEqual(time.monotonic() - start, 0.3)
        finally:
            thread.join()

    def test_a_missing_file_is_not_retried(self):
        self.path.unlink()
        start = time.monotonic()
        with self.assertRaises(FileNotFoundError):
            read_report(self.path, bound=5)
        self.assertLess(time.monotonic() - start, 1)


@unittest.skipUnless(os.name == "nt", "a move over a held file is a Windows behaviour")
@unittest.skipUnless(shutil.which("pwsh"), "pwsh 7 is not on PATH")
class JsonReceiptMove(unittest.TestCase):
    """BD-345, the writer side: Write-Json of JsonReceipt.psm1 (the function build-release-set.ps1 imports) moves its
    part file over a receipt that a reader holds open without delete sharing. The move is retried until the reader
    closes the file, and only for its bound; a failed write leaves the preceding receipt and no part file."""

    MODULE = Path(__file__).resolve().parent / "JsonReceipt.psm1"

    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="bc250-receipt-move-", dir=OUT)
        self.path = Path(self.tmp) / "release-report.json"
        self.path.write_text(json.dumps({"status": "running"}), encoding="utf-8")

    def tearDown(self):
        remove_tree(self.tmp)

    def parts(self):
        return sorted(p.name for p in Path(self.tmp).glob("*.part"))

    def start_write(self, retry_seconds):
        command = ("$ErrorActionPreference = 'Stop'; Import-Module -Force $env:BC250_RECEIPT_MODULE;"
                   "try { Write-Json -Path $env:BC250_RECEIPT_PATH -Data @{ status = 'done' } "
                   "-RetrySeconds ([double]$env:BC250_RECEIPT_BOUND) -RetryStepMs 20; 'RECEIPT MOVED' } "
                   "catch { $e = $_.Exception; while ($e.InnerException) { $e = $e.InnerException }; "
                   "'RECEIPT FAILED 0x{0:X8}' -f $e.HResult; exit 3 }")
        env = dict(os.environ, BC250_RECEIPT_MODULE=str(self.MODULE), BC250_RECEIPT_PATH=str(self.path),
                   BC250_RECEIPT_BOUND=str(retry_seconds))
        return subprocess.Popen(["pwsh", "-NoProfile", "-NonInteractive", "-Command", command], env=env,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)

    def hold_while(self, process, release):
        """Hold the receipt open for read with read and write sharing but no delete sharing (as Python's open() and
        most readers do) until release() is true or process has ended. Returns the process output and whether the
        part file was seen while the receipt was held (the writer met the held receipt)."""
        met = False
        with open(self.path, "rb"):
            deadline = time.monotonic() + 60
            while process.poll() is None and time.monotonic() < deadline:
                met = met or bool(self.parts())
                if release(met):
                    break
                time.sleep(0.01)
        try:
            output, _ = process.communicate(timeout=60)
        except subprocess.TimeoutExpired:
            process.kill()
            raise
        return output, met

    def test_the_move_waits_for_the_reader_and_then_replaces_the_receipt(self):
        process = self.start_write(10)
        held_since = []

        def release(met):
            # Keep the receipt held 0.5 s after the writer has its part file, so that the move meets the held file.
            if met and not held_since:
                held_since.append(time.monotonic())
            return bool(held_since) and time.monotonic() - held_since[0] >= 0.5

        output, met = self.hold_while(process, release)
        self.assertTrue(met, "the writer did not reach its move while the receipt was held: " + output)
        self.assertEqual(process.returncode, 0, output)
        self.assertIn("RECEIPT MOVED", output)
        self.assertEqual(json.loads(self.path.read_text(encoding="utf-8")), {"status": "done"})
        self.assertEqual(self.parts(), [])

    def test_without_a_retry_the_held_receipt_fails_the_write(self):
        # Negative control: the writer before BD-345 (one move, no bound) fails on the same held receipt.
        process = self.start_write(0)
        output, _ = self.hold_while(process, lambda met: False)
        self.assertEqual(process.returncode, 3, output)
        self.assertRegex(output, r"RECEIPT FAILED 0x800700(05|20)")
        self.assertEqual(json.loads(self.path.read_text(encoding="utf-8")), {"status": "running"})
        self.assertEqual(self.parts(), [], "a failed write left its part file")

    def test_a_receipt_held_past_the_bound_fails_with_the_last_error(self):
        process = self.start_write(0.5)
        start = time.monotonic()
        output, met = self.hold_while(process, lambda met: False)
        self.assertTrue(met, output)
        self.assertEqual(process.returncode, 3, output)
        self.assertRegex(output, r"RECEIPT FAILED 0x800700(05|20)")
        self.assertGreaterEqual(time.monotonic() - start, 0.5)
        self.assertEqual(json.loads(self.path.read_text(encoding="utf-8")), {"status": "running"})
        self.assertEqual(self.parts(), [], "a failed write left its part file")

    def test_only_the_errors_of_a_held_receipt_are_retried(self):
        # The filter in the module's scope: access denied and the sharing violation, also when a method call wraps
        # them; no other error (a missing file, a full disk).
        command = ("Import-Module -Force $env:BC250_RECEIPT_MODULE; & (Get-Module JsonReceipt) { "
                   "function wrap($e) { [Management.Automation.MethodInvocationException]::new('move', $e) }; "
                   "function io($h) { $x = [IO.IOException]::new('io'); $x.HResult = $h; $x }; "
                   "@((Test-JsonReceiptRetryable (wrap ([UnauthorizedAccessException]::new()))), "
                   "(Test-JsonReceiptRetryable (wrap (io 0x80070020))), "
                   "(Test-JsonReceiptRetryable (wrap ([IO.FileNotFoundException]::new()))), "
                   "(Test-JsonReceiptRetryable (io 0x80070070))) -join ' ' }")
        env = dict(os.environ, BC250_RECEIPT_MODULE=str(self.MODULE))
        r = subprocess.run(["pwsh", "-NoProfile", "-NonInteractive", "-Command", command], env=env,
                           capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.strip(), "True True False False", r.stderr)


@unittest.skipUnless(shutil.which("pwsh"), "pwsh 7 is not on PATH")
class EfiKitDirForwardingAndValidation(unittest.TestCase):
    """-EfiKitDir forwarding in build-release-set.ps1 and completeness/signature/ordering invariants in build-release.ps1."""

    @classmethod
    def setUpClass(cls):
        cls.fixture_tmp = tempfile.mkdtemp(prefix="bc250-efikit-sig-", dir=OUT)
        make_fixtures = HERE.parents[1] / "tools" / "efi" / "secure-boot" / "test" / "make_fixtures.py"
        r = subprocess.run([sys.executable, str(make_fixtures), cls.fixture_tmp], capture_output=True, text=True, timeout=60)
        if r.returncode != 0:
            raise RuntimeError(f"make_fixtures.py failed: {r.stdout}\n{r.stderr}")
        cls.signed_efi = Path(cls.fixture_tmp) / "signed.efi"
        cls.unsigned_efi = Path(cls.fixture_tmp) / "unsigned.efi"
        cls.tampered_efi = Path(cls.fixture_tmp) / "signed_tampered.efi"
        # The tool that package-efi-kit.ps1 makes the .esl files of a kit with.
        spec = importlib.util.spec_from_file_location(
            "bc250_mkesl", HERE.parents[1] / "tools" / "efi" / "secure-boot" / "tools" / "mkesl.py")
        cls.mkesl = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.mkesl)

    @classmethod
    def tearDownClass(cls):
        remove_tree(cls.fixture_tmp)

    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="bc250-efikit-", dir=OUT)

    def tearDown(self):
        remove_tree(self.tmp)

    def make_complete_kit(self, name="kit", stage_src=None):
        d = Path(self.tmp) / name
        d.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(stage_src or self.signed_efi, d / "bc250-stage.efi")
        for fn in ("pk.esl", "kek.esl", "db.esl",
                   "{11111111-2222-3333-4444-555555555555}.cip", "bc250-stage.cfg"):
            (d / fn).write_bytes(b"fixture-" + fn.encode("ascii"))
        # build-release.ps1 refuses a dbx.esl without an entry (fewer than 76 bytes). The kit gets the dbx.esl that
        # package-efi-kit.ps1 stages: one list with one image digest of 32 zero bytes, which forbids nothing.
        (d / "dbx.esl").write_bytes(self.mkesl.forbids_nothing())
        return d

    def test_build_release_set_declares_and_forwards_efi_kit_dir(self):
        src = (HERE / "build-release-set.ps1").read_text(encoding="utf-8")
        self.assertRegex(src, r"\[Parameter\(ParameterSetName\s*=\s*'Package'\)\]\[string\]\$EfiKitDir\s*=\s*''")
        self.assertRegex(src, r"if\s*\(\$EfiKitDir\)\s*\{\s*\$childArgs\s*\+=\s*@\(\s*'-EfiKitDir',\s*\$EfiKitDir\s*\)\s*\}")
        self.assertRegex(src, r"if\s*\(\$EfiKitDir\)\s*\{\s*\$packageArgs\s*\+=\s*@\(\s*'-EfiKitDir',\s*\$EfiKitDir\s*\)\s*\}")

    def test_build_release_efi_kit_staging_order_and_no_name_clobber(self):
        src = (HERE / "build-release.ps1").read_text(encoding="utf-8")
        i_ident = src.index("Test-PackageIdentity ")
        i_prov = src.index("--package', $pkg, '--package-version'")
        i_stage = src.index("$efiKitRows = @()")
        i_comp = src.index("$components = @()")
        i_files = src.index("$files = @()")
        self.assertLess(i_ident, i_stage)
        self.assertLess(i_prov, i_stage)
        self.assertLess(i_stage, i_comp)
        self.assertLess(i_comp, i_files)
        # Ensure the EFI kit staging block never clobbers $name (package folder name).
        block = src[i_stage:i_comp]
        self.assertNotRegex(block, r"foreach\s*\(\s*\$name\b")
        self.assertIn("Get-EfiStageFailures -KitDir $EfiKitDir -PinnedStage $existingStage", block)

    def test_build_release_and_set_reject_unsigned_tampered_multi_cip_and_malformed_kits(self):
        build_release = HERE / "build-release.ps1"
        setup_dir = Path(self.tmp) / "setup"
        setup_dir.mkdir()
        (setup_dir / "amdgpu_wddm_setup.exe").write_bytes(b"stub")
        from_dir = Path(self.tmp) / "from"
        from_dir.mkdir()
        umd_dir = Path(self.tmp) / "umd"
        umd_dir.mkdir()

        def run_build_release(kit_path):
            cmd = [
                "pwsh", "-NoProfile", "-NonInteractive", "-File", str(build_release),
                "-SetupApp", str(setup_dir), "-Out", str(Path(self.tmp) / "out"),
                "-EfiKitDir", str(kit_path),
            ]
            r = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            return r.returncode, r.stdout + r.stderr

        def run_build_release_set_pkg(kit_path):
            cmd = [
                "pwsh", "-NoProfile", "-NonInteractive", "-File", str(TOOL),
                "-Package", "-From", str(from_dir),
                "-UmdSource", str(umd_dir), "-UmdBuild", str(umd_dir),
                "-EfiKitDir", str(kit_path),
            ]
            r = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            return r.returncode, r.stdout + r.stderr

        # Missing directory fails fast in both scripts.
        for runner in (run_build_release, run_build_release_set_pkg):
            code, out = runner(Path(self.tmp) / "does-not-exist")
            self.assertNotEqual(code, 0)
            self.assertIn("-EfiKitDir not found", out)

        # Private key material fails fast.
        kit_key = self.make_complete_kit("kit-key")
        (kit_key / "secret.pfx").write_bytes(b"key")
        code, out = run_build_release(kit_key)
        self.assertNotEqual(code, 0)
        self.assertIn("private-key material", out)

        # Removing any single required SB/CKS file fails loudly and names what is missing.
        for req, expect in (
            ("bc250-stage.efi", "bc250-stage.efi"),
            ("pk.esl", "pk.esl"),
            ("kek.esl", "kek.esl"),
            ("db.esl", "db.esl"),
            ("dbx.esl", "dbx.esl"),
            ("{11111111-2222-3333-4444-555555555555}.cip", "{PolicyID}.cip"),
        ):
            kit_half = self.make_complete_kit("kit-missing-" + req.replace("{", "").replace("}", ""))
            (kit_half / req).unlink()
            code, out = run_build_release(kit_half)
            self.assertNotEqual(code, 0, f"missing {req} should fail")
            self.assertIn("-EfiKitDir incomplete", out)
            self.assertIn(expect, out)

        # Multiple valid {GUID}.cip files (>1) fail fast in both scripts.
        kit_multi_cip = self.make_complete_kit("kit-multi-cip")
        (kit_multi_cip / "{22222222-3333-4444-5555-666666666666}.cip").write_bytes(b"second-policy")
        for runner in (run_build_release, run_build_release_set_pkg):
            code, out = runner(kit_multi_cip)
            self.assertNotEqual(code, 0)
            self.assertIn("must contain exactly 1 {GUID}.cip policy file", out)

        # Malformed {bad}.cip filename fails fast in both scripts.
        kit_bad_cip = self.make_complete_kit("kit-bad-cip")
        (kit_bad_cip / "{11111111-2222-3333-4444-555555555555}.cip").unlink()
        (kit_bad_cip / "{bad}.cip").write_bytes(b"bad-name")
        for runner in (run_build_release, run_build_release_set_pkg):
            code, out = runner(kit_bad_cip)
            self.assertNotEqual(code, 0)
            self.assertIn("malformed .cip filename", out)

        # A dbx.esl without an entry (the list header only, 28 bytes) fails fast in build-release.ps1. The
        # -Package path of build-release-set.ps1 has no such check, so only build-release.ps1 runs here.
        kit_empty_dbx = self.make_complete_kit("kit-empty-dbx")
        (kit_empty_dbx / "dbx.esl").write_bytes(self.mkesl.empty_list())
        code, out = run_build_release(kit_empty_dbx)
        self.assertNotEqual(code, 0)
        self.assertIn("dbx.esl is smaller than 76 bytes", out)
        self.assertIn("28 bytes", out)

        # Unsigned (NotSigned) bc250-stage.efi fails fast in both scripts.
        kit_unsigned = self.make_complete_kit("kit-unsigned", stage_src=self.unsigned_efi)
        for runner in (run_build_release, run_build_release_set_pkg):
            code, out = runner(kit_unsigned)
            self.assertNotEqual(code, 0)
            self.assertIn("must carry a sound Authenticode signature", out)
            self.assertIn("NotSigned", out)

        # Tampered (HashMismatch) bc250-stage.efi fails fast in both scripts.
        kit_tampered = self.make_complete_kit("kit-tampered", stage_src=self.tampered_efi)
        for runner in (run_build_release, run_build_release_set_pkg):
            code, out = runner(kit_tampered)
            self.assertNotEqual(code, 0)
            self.assertIn("must carry a sound Authenticode signature", out)
            self.assertIn("HashMismatch", out)

        # Complete kit with self-signed Authenticode bc250-stage.efi (UnknownError + SignerCertificate) and
        # exactly 1 valid {GUID}.cip passes Assert-EfiKitDir and returns the .cip FileInfo cleanly.
        kit_ok = self.make_complete_kit("kit-ok", stage_src=self.signed_efi)
        check_cmd = (
            "$ErrorActionPreference = 'Stop'; "
            "$src = [IO.File]::ReadAllText($env:BR_PATH); "
            "$ast = [Management.Automation.Language.Parser]::ParseInput($src, [ref]$null, [ref]$null); "
            "$fn = $ast.FindAll({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq 'Assert-EfiKitDir' }, $true) | Select-Object -First 1; "
            "Invoke-Expression $fn.Extent.Text; "
            "$cip = Assert-EfiKitDir $env:KIT_DIR; "
            "\"KIT_OK:$($cip.Name)\""
        )
        r = subprocess.run(
            ["pwsh", "-NoProfile", "-NonInteractive", "-Command", check_cmd],
            env=dict(os.environ, BR_PATH=str(build_release), KIT_DIR=str(kit_ok)),
            capture_output=True, text=True, timeout=60,
        )
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("KIT_OK:{11111111-2222-3333-4444-555555555555}.cip", r.stdout)


if __name__ == "__main__":
    unittest.main()
