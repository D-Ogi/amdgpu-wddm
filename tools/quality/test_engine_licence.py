# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Unit tests of the licence gate of the Direct3D 12 engine.

The tests need no llvm-pdbutil: they give the reader the lines that `llvm-pdbutil dump -files`
writes. One test reads a finished release set when `BC250_ENGINE_SET` names its artifacts, which is
the positive control on real bytes.
"""

import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import engine_licence as el  # noqa: E402
import licence_tags as lt  # noqa: E402
import pdb_sources as ps  # noqa: E402

REPO = Path(__file__).resolve().parent.parent.parent
DATA = lt.load_data(REPO / "tools" / "quality" / "licence_tags.toml")
POLYFORM = DATA["identifier"]["polyform"]


def a_tree(root: Path, files: dict[str, str]) -> Path:
    root.mkdir(parents=True, exist_ok=True)
    for name, text in files.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8", newline="\n")
    subprocess.run(("git", "-C", str(root), "init", "-q"), check=True)
    subprocess.run(("git", "-C", str(root), "add", "-A"), check=True, stdout=subprocess.DEVNULL)
    subprocess.run(("git", "-C", str(root), "-c", "user.name=Test", "-c",
                    "user.email=test@example.com", "-c", "commit.gpgsign=false",
                    "commit", "-q", "-m", "the version of the author"), check=True,
                   stdout=subprocess.DEVNULL)
    return root


def add_submodule(outer: Path, inner: Path, where: str) -> None:
    subprocess.run(("git", "-c", "protocol.file.allow=always", "-C", str(outer), "submodule",
                    "add", "-q", str(inner), where), check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(("git", "-C", str(outer), "add", "-A"), check=True, stdout=subprocess.DEVNULL)
    subprocess.run(("git", "-C", str(outer), "-c", "user.name=Test", "-c",
                    "user.email=test@example.com", "-c", "commit.gpgsign=false",
                    "commit", "-q", "-m", "add the submodule"), check=True,
                   stdout=subprocess.DEVNULL)


class Workspace:
    """A workspace with a sources record, a built engine and a work tree of each engine repository."""

    def __init__(self, temp: str, *, with_pdb: bool = True, dxbc_line: str = ""):
        self.root = Path(temp)
        built = self.root / "artifacts" / "engine12-x64-rel"
        built.mkdir(parents=True)
        (built / el.ENGINE_DLL).write_bytes(b"MZ")
        if with_pdb:
            (built / el.ENGINE_PDB).write_bytes(b"PDB")
        self.trees = {}
        for name in DATA["engine"]["repos"]:
            files = {"src/main.cpp": f"// SPDX-License-Identifier: {POLYFORM}\n"}
            if name == "dxbc-spirv":
                files = {"ir/ir.h": "// Copyright (c) 2024 Another Author\n"
                                    "// SPDX-License-Identifier: MIT\n"
                                    + (f"// {dxbc_line}\n" if dxbc_line else "")}
            self.trees[name] = a_tree(self.root / "trees" / name, files)
        # The engine reaches dxbc-spirv through the submodule of dxil-spirv, and dxil-spirv through
        # the submodule of vkd3d-proton, as the real forks do. The gate reads each file at the pin.
        add_submodule(self.trees["dxil-spirv"], self.trees["dxbc-spirv"], "subprojects/dxbc-spirv")
        add_submodule(self.trees["vkd3d-proton"], self.trees["dxil-spirv"], "subprojects/dxil-spirv")
        self.sources = self.root / "selection.json"
        self.sources.write_text(json.dumps({
            "repositories": {name: {"checkouts": [f"trees/{name}"]}
                             for name in DATA["engine"]["repos"]},
            "files": [{"component": "d3d12-engine",
                       "path": "payload/d3d12/" + el.ENGINE_DLL,
                       "source": "artifacts/engine12-x64-rel/" + el.ENGINE_DLL}],
        }), encoding="utf-8")

    def run(self, lines: list[str]) -> tuple[int, str]:
        said = io.StringIO()
        kept = ps.dump
        ps.dump = lambda tool, pdb: lines  # noqa: ARG005 - the test gives the dump
        try:
            with redirect_stdout(said):
                code = el.main(["--sources", str(self.sources), "--workspace", str(self.root),
                                "--repo", str(REPO), "--out", str(self.root / "inputs.json"),
                                "--pdbutil", "none"])
        finally:
            ps.dump = kept
        return code, said.getvalue()


def source_line(path: str) -> str:
    return f"- (SHA-256: AB12) {path}"


class TheGate(unittest.TestCase):
    def test_a_file_with_a_change_line_of_ours_is_refused_by_name(self):
        """The fault of P008 r3 check 3: our terms inside a binary under the GNU LGPL."""
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp, dxbc_line=DATA["repo"]["dxbc-spirv"]["mixed_line"])
            code, said = work.run([source_line(
                r"X:\b\engine12-x64-rel\s\subprojects\dxil-spirv\subprojects\dxbc-spirv\ir\ir.h")])
            self.assertEqual(code, 1)
            self.assertIn("ir/ir.h", said)
            self.assertIn("LGPL", said)

    def test_the_same_file_without_that_line_passes(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp)
            code, said = work.run([source_line(
                r"X:\b\engine12-x64-rel\s\subprojects\dxil-spirv\subprojects\dxbc-spirv\ir\ir.h")])
            self.assertEqual(code, 0, said)
            self.assertIn("none under", said)

    def test_a_missing_pdb_is_refused_by_name(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp, with_pdb=False)
            code, said = work.run([])
            self.assertEqual(code, 1)
            self.assertIn(el.ENGINE_PDB, said)
            self.assertIn("payload/d3d12/" + el.ENGINE_DLL, said)

    def test_a_repository_without_a_checkout_is_refused_by_name(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp)
            record = json.loads(work.sources.read_text(encoding="utf-8"))
            record["repositories"]["dxil-spirv"]["checkouts"] = []
            work.sources.write_text(json.dumps(record), encoding="utf-8")
            code, said = work.run([])
            self.assertEqual(code, 1)
            self.assertIn("dxil-spirv", said)

    def test_a_selection_without_the_engine_is_refused(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp)
            record = json.loads(work.sources.read_text(encoding="utf-8"))
            record["files"] = []
            work.sources.write_text(json.dumps(record), encoding="utf-8")
            code, said = work.run([])
            self.assertEqual(code, 1)
            self.assertIn("nothing to read", said)

    def test_an_input_of_a_submodule_without_a_pin_is_refused(self):
        """A path of a submodule that no work tree records: the bytes in the binary are unknown."""
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp)
            code, said = work.run([source_line(
                r"X:\b\engine12-x64-rel\s\subprojects\other\subprojects\dxbc-spirv\ir\ir.h")])
            self.assertEqual(code, 1)
            self.assertIn("unknown", said)


@unittest.skipUnless(os.environ.get("BC250_ENGINE_SET"),
                     "BC250_ENGINE_SET names the artifacts of a finished release set")
class AFinishedReleaseSet(unittest.TestCase):
    """The positive control: the real PDBs of a release, read where they lie, nothing written there."""

    def test_the_engine_of_the_set_holds_no_file_under_the_project_licence_alone(self):
        artifacts = Path(os.environ["BC250_ENGINE_SET"]).resolve()
        workspace = Path(os.environ.get("BC250_ROOT", "P:/BC-250")).resolve()
        trees = os.environ.get("BC250_ENGINE_TREES", "")
        with tempfile.TemporaryDirectory() as temp:
            selection = Path(temp) / "selection.json"
            files = []
            for name in ("engine12-x64-rel", "engine12-x86-rel"):
                dll = artifacts / "release" / name / el.ENGINE_DLL
                if dll.is_file():
                    files.append({"component": "d3d12-engine",
                                  "path": "payload/d3d12/" + el.ENGINE_DLL,
                                  "source": dll.relative_to(workspace).as_posix()})
            self.assertTrue(files, f"no engine binary under {artifacts}")
            checkouts = {}
            for part in trees.split(";"):
                if "=" in part:
                    name, where = part.split("=", 1)
                    checkouts[name] = {"checkouts": [Path(where).as_posix()]}
            selection.write_text(json.dumps({"repositories": checkouts, "files": files}),
                                 encoding="utf-8")
            said = io.StringIO()
            with redirect_stdout(said):
                code = el.main(["--sources", str(selection), "--workspace", str(workspace),
                                "--repo", str(REPO), "--out", str(Path(temp) / "inputs.json")])
            self.assertEqual(code, 0, said.getvalue())


if __name__ == "__main__":
    unittest.main()
