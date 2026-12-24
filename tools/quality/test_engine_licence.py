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

    def __init__(self, temp: str, *, with_pdb: bool = True, dxbc_line: str = "",
                 dxbc_tag: str = "MIT", one_architecture: bool = False):
        self.root = Path(temp)
        for name in ("engine12-x64-rel", "engine12-x86-rel", "engine11-x64-rel",
                     "engine11-x86-rel"):
            built = self.root / "artifacts" / name
            built.mkdir(parents=True)
            dll = el.ENGINE_DLL if name.startswith("engine12") else el.DXVK_DLL
            pdb = el.ENGINE_PDB if name.startswith("engine12") else el.DXVK_PDB
            (built / dll).write_bytes(b"MZ")
            if with_pdb:
                (built / pdb).write_bytes(b"PDB")
        self.trees = {}
        names = sorted(set(DATA["engine"]["repos"]) | set(DATA["engine"]["dxvk_repos"]))
        for name in names:
            files = {"src/main.cpp": f"// SPDX-License-Identifier: {POLYFORM}\n"}
            if name == "dxbc-spirv":
                files = {"ir/ir.h": "// Copyright (c) 2024 Another Author\n"
                                    f"// SPDX-License-Identifier: {dxbc_tag}\n"
                                    + (f"// {dxbc_line}\n" if dxbc_line else "")}
            self.trees[name] = a_tree(self.root / "trees" / name, files)
        # The engine reaches dxbc-spirv through the submodule of dxil-spirv, and dxil-spirv through
        # the submodule of vkd3d-proton, as the real forks do. The gate reads each file at the pin.
        add_submodule(self.trees["dxil-spirv"], self.trees["dxbc-spirv"], "subprojects/dxbc-spirv")
        add_submodule(self.trees["vkd3d-proton"], self.trees["dxil-spirv"], "subprojects/dxil-spirv")
        add_submodule(self.trees["dxvk"], self.trees["dxbc-spirv"], "subprojects/dxbc-spirv")
        self.heads = {name: head_of(tree) for name, tree in self.trees.items()}
        self.sources = self.root / "selection.json"
        files = [
            {"component": "d3d12-engine", "path": "payload/d3d12/" + el.ENGINE_DLL,
             "source": "artifacts/engine12-x64-rel/" + el.ENGINE_DLL,
             "built_from": {"repo": "vkd3d-proton", "commit": self.heads["vkd3d-proton"]}},
            {"component": "d3d12-engine", "path": "payload/wow64/d3d12/" + el.ENGINE_DLL,
             "source": "artifacts/engine12-x86-rel/" + el.ENGINE_DLL,
             "built_from": {"repo": "vkd3d-proton", "commit": self.heads["vkd3d-proton"]}},
            {"component": "d3d11-engine", "path": "payload/d3d11/" + el.DXVK_DLL,
             "source": "artifacts/engine11-x64-rel/" + el.DXVK_DLL,
             "built_from": {"repo": "dxvk", "commit": self.heads["dxvk"]}},
            {"component": "d3d11-engine", "path": "payload/wow64/d3d11/" + el.DXVK_DLL,
             "source": "artifacts/engine11-x86-rel/" + el.DXVK_DLL,
             "built_from": {"repo": "dxvk", "commit": self.heads["dxvk"]}},
        ]
        if one_architecture:
            files = [entry for entry in files if "wow64" not in entry["path"]]
        # The submodule map of a build record: which repository stands at which path of another.
        # The gate walks it from the commit of the build to the commit of each submodule.
        submodules = {
            "vkd3d-proton": {"subprojects/dxil-spirv": "dxil-spirv"},
            "dxil-spirv": {"subprojects/dxbc-spirv": "dxbc-spirv"},
            "dxvk": {"subprojects/dxbc-spirv": "dxbc-spirv"},
        }
        self.sources.write_text(json.dumps({
            "repositories": {name: {"checkouts": [f"trees/{name}"],
                                    "submodules": submodules.get(name, {})} for name in names},
            "files": files,
        }), encoding="utf-8")

    def run(self, lines: list[str] | dict[str, list[str]]) -> tuple[int, str]:
        """Run the gate on a given dump: one list for every PDB, or one for each built directory."""
        said = io.StringIO()
        kept = ps.dump
        if isinstance(lines, dict):
            ps.dump = lambda tool, pdb: lines.get(pdb.parent.name, [])
        else:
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


def a_dump() -> dict[str, list[str]]:
    """What the linker of each binary took, as `llvm-pdbutil dump -files` says it.

    The engine of Direct3D 12 reaches dxbc-spirv through dxil-spirv, and the engine of Direct3D 11
    reaches it directly, as the forks of this project do.
    """
    twelve = [source_line(r"X:\b\engine12-x64-rel\s\subprojects\dxil-spirv\subprojects"
                          r"\dxbc-spirv\ir\ir.h")]
    eleven = [source_line(r"X:\b\engine11-x64-rel\s\subprojects\dxbc-spirv\ir\ir.h")]
    return {"engine12-x64-rel": twelve, "engine12-x86-rel": twelve,
            "engine11-x64-rel": eleven, "engine11-x86-rel": eleven}


def head_of(tree: Path) -> str:
    return subprocess.run(("git", "-C", str(tree), "rev-parse", "HEAD"),
                          capture_output=True, text=True, check=True).stdout.strip()


class TheGate(unittest.TestCase):
    def test_a_file_with_a_change_line_of_ours_is_refused_by_name(self):
        """The engine boundary check (ADR 0023): our terms inside a binary under the GNU LGPL."""
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp, dxbc_line=DATA["repo"]["dxbc-spirv"]["mixed_line"])
            code, said = work.run(a_dump())
            self.assertEqual(code, 1)
            self.assertIn("ir/ir.h", said)
            self.assertIn("LGPL", said)

    def test_the_same_file_without_that_line_passes(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp)
            code, said = work.run(a_dump())
            self.assertEqual(code, 0, said)
            self.assertIn("none that holds", said)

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

    def test_a_submodule_path_that_the_commit_does_not_hold_is_refused(self):
        """Without the pin of the build, nothing says which bytes of that repository are inside."""
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp)
            record = json.loads(work.sources.read_text(encoding="utf-8"))
            record["repositories"]["vkd3d-proton"]["submodules"] = {
                "subprojects/elsewhere": "dxil-spirv"}
            work.sources.write_text(json.dumps(record), encoding="utf-8")
            code, said = work.run(a_dump())
            self.assertEqual(code, 1)
            self.assertIn("records no commit for subprojects/elsewhere", said)
            self.assertIn("dxil-spirv", said)


class BothArchitecturesAndTheCommitOfTheBuild(unittest.TestCase):
    """The gate answers for the bytes of each binary of the release, and for no other revision."""

    def test_one_architecture_alone_is_refused(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp, one_architecture=True)
            code, said = work.run(a_dump())
            self.assertEqual(code, 1)
            self.assertIn("x86", said)
            self.assertIn("a part of the release", said)

    def test_a_record_that_names_one_level_of_submodules_still_reaches_the_second(self):
        """The submodule of a submodule carries its path, and the path names the repository."""
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp)
            record = json.loads(work.sources.read_text(encoding="utf-8"))
            record["repositories"]["dxil-spirv"]["submodules"] = {}
            work.sources.write_text(json.dumps(record), encoding="utf-8")
            code, said = work.run(a_dump())
            self.assertEqual(code, 0, said)
            self.assertIn("dxbc-spirv", said)

    def test_a_build_record_without_a_commit_is_refused(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp)
            record = json.loads(work.sources.read_text(encoding="utf-8"))
            for entry in record["files"]:
                entry.pop("built_from", None)
            work.sources.write_text(json.dumps(record), encoding="utf-8")
            code, said = work.run(a_dump())
            self.assertEqual(code, 1)
            self.assertIn("which bytes the engine was built from", said)

    def test_two_commits_of_one_fork_in_one_package_are_refused(self):
        """Each architecture of the engine has its own record, and both name one commit.

        With two commits the inventory of the inputs would read the files of one of them and say
        nothing about the other, so the notice of the package would name sources that a part of it
        was not built from.
        """
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp)
            record = json.loads(work.sources.read_text(encoding="utf-8"))
            for entry in record["files"]:
                if "wow64" in entry["path"] and entry["path"].endswith(el.ENGINE_DLL):
                    entry["built_from"]["commit"] = "f" * 40
            work.sources.write_text(json.dumps(record), encoding="utf-8")
            code, said = work.run(a_dump())
            self.assertEqual(code, 1)
            self.assertIn("one package holds one commit of a fork", said)
            self.assertIn("wow64", said)

    def test_two_commits_of_the_engine_of_direct3d_11_are_refused(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp)
            record = json.loads(work.sources.read_text(encoding="utf-8"))
            for entry in record["files"]:
                if "wow64" in entry["path"] and entry["path"].endswith(el.DXVK_DLL):
                    entry["built_from"]["commit"] = "f" * 40
            work.sources.write_text(json.dumps(record), encoding="utf-8")
            code, said = work.run(a_dump())
            self.assertEqual(code, 1)
            self.assertIn("one package holds one commit of a fork", said)
            self.assertIn(el.DXVK_DLL, said)

    def test_a_checkout_that_does_not_hold_the_commit_of_the_build_is_refused(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp)
            record = json.loads(work.sources.read_text(encoding="utf-8"))
            for entry in record["files"]:
                if entry.get("built_from", {}).get("repo") == "vkd3d-proton":
                    entry["built_from"]["commit"] = "f" * 40
            work.sources.write_text(json.dumps(record), encoding="utf-8")
            code, said = work.run(a_dump())
            self.assertEqual(code, 1)
            self.assertIn("no checkout of it holds", said)

    def test_a_file_beside_the_sources_that_no_tree_answers_is_refused(self):
        """A name that a work tree answers says nothing about the file beside it.

        The path holds no name of a repository of ours, so the rule of the names passes over it,
        and the inventory of an LGPL binary would then leave out a file that the linker took.
        """
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp)
            lines = a_dump()
            lines["engine12-x64-rel"] = lines["engine12-x64-rel"] + [
                source_line(r"X:\b\engine12-x64-rel\s\src\forgot.cpp")]
            code, said = work.run(lines)
            self.assertEqual(code, 1)
            self.assertIn("forgot.cpp", said)
            self.assertIn("lies in the sources of this build", said)
            self.assertIn("engine12-x64-rel", said)

    def test_a_file_of_a_project_that_the_sources_bring_in_is_counted(self):
        """Such a file belongs to another project, and the walk of the chain answers for it."""
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp)
            lines = a_dump()
            lines["engine12-x64-rel"] = lines["engine12-x64-rel"] + [
                source_line(r"X:\b\engine12-x64-rel\s\subprojects\Vulkan-Headers\vulkan.h")]
            code, said = work.run(lines)
            self.assertEqual(code, 0, said)
            self.assertIn("left out", said)
            self.assertIn("that these sources bring in", said)

    def test_a_file_of_the_windows_kit_is_counted_and_not_refused(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp)
            lines = a_dump()
            lines["engine12-x64-rel"] = lines["engine12-x64-rel"] + [
                source_line(r"C:\Program Files\WindowsKits\um\windows.h")]
            code, said = work.run(lines)
            self.assertEqual(code, 0, said)
            self.assertIn("outside the sources of this build", said)

    def test_a_binary_whose_list_holds_no_file_of_ours_is_refused(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp)
            code, said = work.run([source_line(r"C:\Program Files\WindowsKits\um\windows.h")])
            self.assertEqual(code, 1)
            self.assertIn("says nothing about the binary", said)

    def test_a_path_of_ours_that_no_work_tree_answers_is_named(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp)
            lines = a_dump()
            lines["engine12-x64-rel"] = lines["engine12-x64-rel"] + [
                source_line(r"X:\b\s\dxil-spirv\opcodes\gone.cpp")]
            code, said = work.run(lines)
            self.assertEqual(code, 1)
            self.assertIn("no work tree of this run answers for it", said)

    def test_an_expression_that_holds_the_project_licence_beside_mit_is_refused(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp, dxbc_tag=f"MIT AND {POLYFORM}")
            code, said = work.run(a_dump())
            self.assertEqual(code, 1)
            self.assertIn("cannot go into an LGPL binary", said)

    def test_the_inventory_of_the_engine_of_direct3d_11_is_written(self):
        with tempfile.TemporaryDirectory() as temp:
            work = Workspace(temp)
            code, said = work.run(a_dump())
            self.assertEqual(code, 0, said)
            listing = work.root / "inputs-d3d11.json"
            self.assertTrue(listing.is_file(), said)
            records = json.loads(listing.read_text(encoding="utf-8"))
            self.assertTrue(records, "the inventory of the Direct3D 11 engine is empty")
            self.assertTrue(all(record["commit"] for record in records), records)
            self.assertIn(el.DXVK_DLL, said)


# The artifacts of a release set, the work trees of its forks and the commit that each engine was
# built from. The gate reads a binary at the commit of its build, so the commits are an input of
# this control and not a guess of the test.
@unittest.skipUnless(os.environ.get("BC250_ENGINE_SET") and os.environ.get("BC250_ENGINE_COMMITS"),
                     "BC250_ENGINE_SET names the artifacts of a finished release set, and "
                     "BC250_ENGINE_COMMITS the commit of each engine, as repo=commit;repo=commit")
class AFinishedReleaseSet(unittest.TestCase):
    """The positive control: the real PDBs of a release, read where they lie, nothing written there.

    Both engines and both architectures, each at the path of the package that it goes to and with
    the commit of its own build. One entry for two binaries would hide the second one, and the
    inventory of the engine of Direct3D 11 would not be read at all.
    """

    def entries(self, artifacts: Path, workspace: Path, commits: dict) -> list[dict]:
        """One record for each engine binary of the set that is there."""
        wanted = [
            ("d3d12-engine", el.ENGINE_DLL, "payload/d3d12/", "vkd3d-proton",
             ("engine12-x64-rel",)),
            ("d3d12-engine", el.ENGINE_DLL, "payload/wow64/d3d12/", "vkd3d-proton",
             ("engine12-x86-rel",)),
            ("d3d11-engine", el.DXVK_DLL, "payload/d3d11/", "dxvk",
             ("dxvk-x64-rel", "engine11-x64-rel")),
            ("d3d11-engine", el.DXVK_DLL, "payload/wow64/d3d11/", "dxvk",
             ("dxvk-x86-rel", "engine11-x86-rel")),
        ]
        files = []
        for component, dll, where, repo, names in wanted:
            for name in names:
                dll_path = artifacts / "release" / name / dll
                if not dll_path.is_file():
                    continue
                self.assertIn(repo, commits, f"BC250_ENGINE_COMMITS names no commit of {repo}")
                files.append({"component": component, "path": where + dll,
                              "source": dll_path.relative_to(workspace).as_posix(),
                              "built_from": {"repo": repo, "commit": commits[repo]}})
                break
        return files

    def test_the_engine_of_the_set_holds_no_file_under_the_project_licence_alone(self):
        artifacts = Path(os.environ["BC250_ENGINE_SET"]).resolve()
        workspace = Path(os.environ.get("BC250_ROOT") or REPO.parent).resolve()
        trees = os.environ.get("BC250_ENGINE_TREES", "")
        commits = dict(part.split("=", 1) for part in
                       os.environ["BC250_ENGINE_COMMITS"].split(";") if "=" in part)
        with tempfile.TemporaryDirectory() as temp:
            selection = Path(temp) / "selection.json"
            files = self.entries(artifacts, workspace, commits)
            self.assertEqual(len(files), 4, f"the set under {artifacts} holds {len(files)} of the "
                                            f"four engine binaries of a release")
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
            report = said.getvalue()
            self.assertIn(el.ENGINE_DLL, report)
            self.assertIn(el.DXVK_DLL, report)
            self.assertIn("x86", report)
            for name in ("inputs.json", "inputs-d3d11.json"):
                listing = Path(temp) / name
                self.assertTrue(listing.is_file(), report)
                records = json.loads(listing.read_text(encoding="utf-8"))
                self.assertTrue(records, f"{name} is empty")
                self.assertTrue(all(record["commit"] for record in records), name)


if __name__ == "__main__":
    unittest.main()
